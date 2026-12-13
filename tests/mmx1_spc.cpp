// Akao Sequencer -- Mega Man X1 (Capcom SNES "V3") reader gate (docs/238).
//
// Two layers, the same shape as the MMX2 gate:
//   * a SYNTHETIC V3 image exercises the probe, the decode, the bank builder and the
//     bridge/laws without any game data;
//   * the cartridge fixture (`MMX1SNES/`, gitignored) must scan to 33 song blocks, locate
//     the packed 43-row bank, list the resident SFX blocks, and decode a music and an SFX
//     snapshot end to end. SKIPs (exit 3) when the ROM is absent.

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/mmx1_spc.h"
#include "akseq/codec/snes/snes_spc.h"
#include "akseq/edit/effect_lanes.h"
#include "akseq/play/akao_bank.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#ifndef AKSEQ_MMX1_DIR
#define AKSEQ_MMX1_DIR "MMX1SNES"
#endif

namespace fs = std::filesystem;

namespace {

int g_failures = 0;

void expect(bool ok, const char* what) {
  if (!ok) {
    std::printf("FAIL: %s\n", what);
    ++g_failures;
  }
}

constexpr std::size_t kAram = 0x100;
constexpr std::size_t kSpcSize = 0x10180;

std::vector<std::uint8_t> buildSyntheticSpc() {
  std::vector<std::uint8_t> spc(kSpcSize, 0);
  const char magic[] = "SNES-SPC700 Sound File Data v0.30";
  std::memcpy(spc.data(), magic, sizeof(magic) - 1);
  spc[0x21] = 0x1A;
  spc[0x22] = 0x1A;
  spc[0x23] = 0x1A;
  spc[0x24] = 0x1E;
  spc[0x25] = 0xC0;
  spc[0x26] = 0x02;  // PC $02C0 (the driver's reset entry)
  spc[0x27] = 0;
  spc[0x28] = 0;
  spc[0x29] = 0;
  spc[0x2A] = 0x02;
  spc[0x2B] = 0xEF;

  auto w8 = [&](std::size_t a, std::uint8_t v) { spc[kAram + a] = v; };
  auto w16 = [&](std::size_t a, std::uint16_t v) {
    spc[kAram + a] = static_cast<std::uint8_t>(v >> 8);
    spc[kAram + a + 1] = static_cast<std::uint8_t>(v & 0xFF);
  };
  // The S-DSP directory is LITTLE-endian (the engine reads a word pair); the sequence
  // header's track pointers are big-endian. Keeping both writers explicit is the point.
  auto w16le = [&](std::size_t a, std::uint16_t v) {
    spc[kAram + a] = static_cast<std::uint8_t>(v & 0xFF);
    spc[kAram + a + 1] = static_cast<std::uint8_t>(v >> 8);
  };

  // BGM-address anchor at $059F: the loader's `MOV $A0,#$AF` / `MOV $A1,#$0D` pair.
  const std::uint8_t bgm[16] = {0x6F, 0x3F, 0xEF, 0x06, 0x8F, 0x0D, 0xA1, 0x8F,
                                0xAF, 0xA0, 0x3F, 0x82, 0x05, 0x8D, 0x00, 0xDD};
  for (int i = 0; i < 16; ++i) w8(0x059F + i, bgm[i]);

  // DSP-init anchor at $0451: count 3; regs $0463/$0466, values $0466/$0469; DIR $5D = $47.
  const std::uint8_t dspInit[16] = {0x8D, 0x03, 0xF6, 0x63, 0x04, 0xC5, 0xF2, 0x00,
                                    0xF6, 0x66, 0x04, 0xC5, 0xF3, 0x00, 0xFE, 0xF2};
  for (int i = 0; i < 16; ++i) w8(0x0451 + i, dspInit[i]);
  w8(0x0463, 0x0A);
  w8(0x0464, 0x2D);
  w8(0x0465, 0x3D);
  w8(0x0466, 0x5D);
  w8(0x0467, 0x00);
  w8(0x0468, 0x00);
  w8(0x0469, 0x47);

  // Header at $0DB0: track 0 = $0DC0 (a looping note), track 1 = $0E20.
  w16(0x0DB0, 0x0DC0);
  w16(0x0DB2, 0x0E20);
  for (int t = 2; t < 8; ++t) w16(0x0DB0 + t * 2, 0x0000);

  // Track 0: tempo $0200, program 0, volume $40, duration $80, note $FF (keyIndex 31,
  // length 192), attributes octave 3, goto back to the note (THE loop point).
  {
    std::size_t a = 0x0DC0;
    w8(a++, 0x05); w8(a++, 0x02); w8(a++, 0x00);
    w8(a++, 0x08); w8(a++, 0x00);
    w8(a++, 0x07); w8(a++, 0x40);
    w8(a++, 0x06); w8(a++, 0x80);
    w8(a++, 0x04); w8(a++, 0x03);  // octave field 3 BEFORE the note it shapes
    const std::size_t noteAt = a;
    w8(a++, 0xFF);
    w8(a++, 0x16);
    w8(a++, static_cast<std::uint8_t>(noteAt >> 8));
    w8(a++, static_cast<std::uint8_t>(noteAt & 0xFF));
  }
  // Track 1: one note then end.
  {
    std::size_t a = 0x0E20;
    w8(a++, 0x3F);
    w8(a++, 0x17);
  }

  // Bank: DIR entry 0 = start $48AE / loop $48B7; instrument row 0 = srcn 0, ADSR 8F/E0,
  // gain B8, pitch $0400; two BRR blocks with the second carrying END|LOOP.
  w16le(0x4700, 0x48AE);
  w16le(0x4702, 0x48B7);
  const std::uint8_t row[6] = {0x00, 0x8F, 0xE0, 0xB8, 0x04, 0x00};
  for (int i = 0; i < 6; ++i) w8(0x47AC + i, row[i]);
  w8(0x48AE, 0x00);
  for (int i = 1; i < 9; ++i) w8(0x48AE + i, 0x00);
  w8(0x48B7, 0x03);
  for (int i = 1; i < 9; ++i) w8(0x48B7 + i, 0x00);

  // The DSP block the probe reads: DIR page $47, MVOL $70, echo on.
  const std::size_t dsp = kAram + 0x10000;
  spc[dsp + 0x5D] = 0x47;
  spc[dsp + 0x0C] = 0x70;
  spc[dsp + 0x1C] = 0x70;
  spc[dsp + 0x0D] = 0x3C;
  spc[dsp + 0x7D] = 0x02;
  return spc;
}

bool readFile(const fs::path& path, std::vector<std::uint8_t>& out) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return false;
  out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  return !out.empty();
}

void testSynthetic() {
  namespace snes = akseq::codec::snes;
  const std::vector<std::uint8_t> spc = buildSyntheticSpc();
  const auto parsed = snes::SpcSnapshot::fromBytes(spc);
  expect(parsed.ok(), "synthetic snapshot parses");

  const snes::Mmx1Probe probe = snes::probeMmx1Spc(parsed.value.aram(), parsed.value.dsp());
  expect(probe.isMmx1, "probe recognises $0DAF / $47AC / DIR $47");
  expect(probe.seqHeaderAram == 0x0DB0, "probe sequence header is $0DB0");
  expect(probe.instrTableAram == 0x47AC, "probe instrument table is $47AC");
  expect(probe.dirPage == 0x47, "probe DIR page is $47");

  const auto decoded = snes::decodeMmx1Spc(spc);
  expect(decoded.ok(), "synthetic snapshot decodes");
  if (decoded.ok()) {
    const snes::Mmx1Song& song = decoded.value;
    expect(song.sequence.noteCount >= 2, "two notes decoded");
    expect(song.loopStartTick == 0, "the goto back to the note is the loop point");
    expect(song.instruments.size() == 43, "43 instrument slots kept");
    expect(!song.instruments.empty() && song.instruments[0].valid, "row 0 valid");
    std::int32_t firstKey = -1;
    for (const auto& tr : song.sequence.tracks) {
      for (const auto& ev : tr.events) {
        if (ev.category == akseq::codec::akao::Category::Note && firstKey < 0) firstKey = ev.key;
      }
    }
    // keyIndex 31 + kKeyOffset[3] (36) = 67.
    expect(firstKey == 67, "note key 31 + octave-field 3 = 67");

    std::vector<std::int32_t> programMap;
    std::string detail;
    const auto bank = akseq::play::buildMmx2SpcBankForImport(spc, song, &programMap, &detail);
    expect(bank != nullptr && !bank->empty(),
           ("synthetic bank builds" + detail).c_str());
    expect(!programMap.empty() && programMap[0] >= 0, "program 0 maps to a bank row");

    const auto again = snes::decodeMmx1Spc(spc);
    expect(again.ok() && again.value.sequence.noteCount == song.sequence.noteCount &&
               again.value.loopStartTick == song.loopStartTick,
           "decode is deterministic");
  }
}

void testCartridge() {
  namespace snes = akseq::codec::snes;
  fs::path romPath;
  std::error_code ec;
  for (const auto& entry : fs::directory_iterator(AKSEQ_MMX1_DIR, ec)) {
    if (ec) break;
    if (!entry.is_regular_file()) continue;
    const std::string ext = entry.path().extension().string();
    if (ext == ".sfc" || ext == ".smc") {
      romPath = entry.path();
      break;
    }
  }
  if (romPath.empty()) {
    std::printf("SKIP: no cartridge image in %s\n", AKSEQ_MMX1_DIR);
    std::exit(3);
  }
  std::vector<std::uint8_t> rom;
  expect(readFile(romPath, rom), "cartridge reads");

  const auto songs = snes::scanMmx1RomSongs(rom);
  expect(songs.ok(), "cartridge song scan succeeds");
  if (songs.ok()) {
    std::printf("scan: %zu song blocks\n", songs.value.size());
    expect(songs.value.size() == 33, "33 music blocks (measured corpus)");
    expect(std::any_of(songs.value.begin(), songs.value.end(),
                            [](const snes::Mmx1RomSong& row) { return row.loops; }),
           "at least one block loops");
  }

  const snes::Mmx1RomBank bank = snes::locateMmx1RomBank(rom);
  expect(bank.found, "the packed 43-row bank is located");
  if (bank.found) {
    std::printf("bank: dir=%X rows=%X brr=%X bytes=%X\n", bank.dirRomOffset, bank.instrRomOffset,
                bank.brrRomOffset, bank.brrBytes);
    expect(bank.dirEntries == 43, "bank carries 43 DIR entries");
    expect(bank.brrBytes > 0x1000, "bank carries the BRR samples");
  }

  const auto sfx = snes::locateMmx1RomSfx(rom);
  expect(sfx.ok(), "resident SFX bank lists");
  if (sfx.ok()) {
    std::printf("sfx: %zu blocks\n", sfx.value.size());
    expect(sfx.value.size() >= 100, "at least 100 resident SFX blocks");
  }

  if (songs.ok() && !songs.value.empty()) {
    const auto image = snes::buildMmx1RomSongSpc(rom, songs.value[0].fileOffset);
    expect(image.ok(), "song snapshot synthesises");
    if (image.ok()) {
      const auto probe = snes::probeMmx1Spc(
          std::span<const std::uint8_t>(image.value).subspan(kAram, 0x10000),
          std::span<const std::uint8_t>(image.value).subspan(kAram + 0x10000, 0x80));
      expect(probe.isMmx1, "synthesised song snapshot carries the probe anchors");
      const auto decoded = snes::decodeMmx1Spc(image.value);
      expect(decoded.ok(), "synthesised song snapshot decodes");
      if (decoded.ok()) {
        std::printf("song 1: notes=%zu length=%zu\n", decoded.value.sequence.noteCount,
                    static_cast<std::size_t>(decoded.value.sequence.length));
        expect(decoded.value.sequence.noteCount > 0, "song 1 has notes");
        std::vector<std::int32_t> programMap;
        std::string detail;
        const auto songBank = akseq::play::buildMmx2SpcBankForImport(
            image.value, decoded.value, &programMap, &detail);
        expect(songBank != nullptr && !songBank->empty(), "song 1 bank builds");
      }
    }
  }

  // SPARK MANDRILL'S PER-SONG TAIL (the owner's "tom samples missing, playing a tone",
  // 2026-12-12). The shared packed bank's slots 30-35 are placeholders; this song uploads
  // real rows, DIR entries and samples at $C300-$E7DB. The ROM synthesis must reproduce them
  // byte-for-byte from the snapshot, or the toms play the placeholder row.
  if (songs.ok() && songs.value.size() > 8 && bank.found) {
    const auto image = snes::buildMmx1RomSongSpc(rom, songs.value[8].fileOffset, bank);
    expect(image.ok(), "Spark Mandrill snapshot synthesises");
    std::vector<std::uint8_t> sparkSpc;
    if (image.ok() && readFile(fs::path(AKSEQ_MMX1_DIR) / "14 Spark Mandrill.spc", sparkSpc)) {
      const auto parsed = snes::SpcSnapshot::fromBytes(sparkSpc);
      expect(parsed.ok(), "Spark Mandrill snapshot parses");
      if (parsed.ok()) {
        const auto romAram = std::span<const std::uint8_t>(image.value).subspan(kAram, 0x10000);
        const auto spcAram = parsed.value.aram();
        const auto sameRange = [&](std::size_t at, std::size_t n) {
          return std::equal(romAram.begin() + static_cast<std::ptrdiff_t>(at),
                            romAram.begin() + static_cast<std::ptrdiff_t>(at + n),
                            spcAram.begin() + static_cast<std::ptrdiff_t>(at));
        };
        const bool rows = sameRange(0x47AC + 30 * 6, 6 * 6);
        const bool dirs = sameRange(0x4700 + 30 * 4, 6 * 4);
        const bool samples = sameRange(0xC300, 0x122D) && sameRange(0xD530, 0x6DB) &&
                             sameRange(0xDC10, 0x69C) && sameRange(0xE3D0, 0x42F);
        std::printf("spark tail: rows=%d dir=%d samples=%d\n", rows, dirs, samples);
        expect(rows, "Spark Mandrill's per-song instrument rows 30-35 are carried");
        expect(dirs, "Spark Mandrill's per-song DIR entries 30-35 are carried");
        expect(samples, "Spark Mandrill's per-song tom samples are carried");
        // THE SNAPSHOT ROUTE TOO: the rip's own rows/DIR must map program 30 to $C300. The
        // report could have come from either route, so both are pinned.
        const auto decodedSpc = snes::decodeMmx1Spc(sparkSpc);
        expect(decodedSpc.ok(), "Spark Mandrill SPC decodes");
        if (decodedSpc.ok()) {
          std::vector<std::int32_t> spcMap;
          std::string spcDetail;
          const auto spcBank = akseq::play::buildMmx2SpcBankForImport(sparkSpc, decodedSpc.value,
                                                                     &spcMap, &spcDetail);
          expect(spcBank != nullptr && !spcBank->empty(), "Spark Mandrill SPC bank builds");
          if (spcBank != nullptr && spcMap.size() > 30 && spcMap[30] >= 0) {
            const auto& row = spcBank->articulations[static_cast<std::size_t>(spcMap[30])];
            std::printf("spark spc tom: program30 row=%d brrOffset=%X\n", spcMap[30], row.sourceBrrOffset);
            expect(row.sourceBrrOffset == 0x100u + 0xC300u,
                   "Spark Mandrill's SPC-route tom program resolves to the $C300 sample");
          } else {
            expect(false, "Spark Mandrill's SPC-route tom program 30 maps to a bank row");
          }
        }
        // THE TOM IS A SAMPLE, NOT A TONE: the bank builder must map program 30 to a row whose
        // BRR source is the per-song sample at ARAM $C300, not the shared placeholder.
        const auto decoded = snes::decodeMmx1Spc(image.value);
        expect(decoded.ok(), "Spark Mandrill ROM snapshot decodes");
        if (decoded.ok()) {
          std::vector<std::int32_t> programMap;
          std::string detail;
          const auto sparkBank =
              akseq::play::buildMmx2SpcBankForImport(image.value, decoded.value, &programMap, &detail);
          expect(sparkBank != nullptr && !sparkBank->empty(), "Spark Mandrill ROM bank builds");
          if (sparkBank != nullptr && programMap.size() > 30 && programMap[30] >= 0) {
            const auto& row = sparkBank->articulations[static_cast<std::size_t>(programMap[30])];
            std::printf("spark tom: program30 row=%d brrOffset=%X\n", programMap[30], row.sourceBrrOffset);
            expect(row.sourceBrrOffset == 0x100u + 0xC300u,
                   "Spark Mandrill's tom program resolves to the per-song $C300 sample");
          } else {
            expect(false, "Spark Mandrill's tom program 30 maps to a bank row");
          }
        }
      }
    }
  }

  if (sfx.ok() && !sfx.value.empty()) {
    const auto image = snes::buildMmx1RomSfxSpc(rom, sfx.value[0].aramBase);
    expect(image.ok(), "SFX snapshot synthesises");
    if (image.ok()) {
      const auto decoded = snes::decodeMmx1Spc(image.value);
      expect(decoded.ok(), "SFX snapshot decodes");
      if (decoded.ok()) {
        std::printf("sfx 1: notes=%zu length=%zu\n", decoded.value.sequence.noteCount,
                    static_cast<std::size_t>(decoded.value.sequence.length));
        expect(decoded.value.sequence.noteCount > 0, "SFX 1 has notes");
      }
    }
  }
}

// THE 35-SPC CORPUS. The rip beside the ROM is the strongest check available: every dump
// must probe as MMX1, decode, and carry one of the 33 scanned blocks' headers. For each
// distinct block the ROM-synthesised snapshot must then decode IDENTICALLY to the rip —
// same note count, same length, same loop point — which proves the cartridge bank/song
// synthesis (not just the static scan) is what the real snapshots carry.
void testSpcCorpus() {
  namespace snes = akseq::codec::snes;
  std::vector<fs::path> spcs;
  std::error_code ec;
  for (const auto& entry : fs::directory_iterator(AKSEQ_MMX1_DIR, ec)) {
    if (ec) break;
    if (entry.is_regular_file() && entry.path().extension() == ".spc") spcs.push_back(entry.path());
  }
  std::sort(spcs.begin(), spcs.end());
  if (spcs.empty()) {
    std::printf("SKIP: no .spc corpus in %s\n", AKSEQ_MMX1_DIR);
    return;
  }

  std::vector<std::uint8_t> rom;
  if (!readFile(fs::path(AKSEQ_MMX1_DIR) / fs::path("Mega Man X (USA) (Rev 1).sfc"), rom)) {
    std::printf("SKIP: cartridge missing for the SPC parity check\n");
    return;
  }
  const auto songs = snes::scanMmx1RomSongs(rom);
  const snes::Mmx1RomBank bank = snes::locateMmx1RomBank(rom);
  expect(songs.ok(), "corpus: cartridge scan succeeds");
  expect(bank.found, "corpus: cartridge bank located");

  int decoded = 0;
  int matched = 0;
  int parity = 0;
  std::set<std::uint32_t> built;
  for (const fs::path& path : spcs) {
    std::vector<std::uint8_t> bytes;
    expect(readFile(path, bytes), ("corpus: read " + path.filename().string()).c_str());
    const auto parsed = snes::SpcSnapshot::fromBytes(bytes);
    expect(parsed.ok(), ("corpus: parse " + path.filename().string()).c_str());
    if (!parsed.ok()) continue;
    const snes::Mmx1Probe probe = snes::probeMmx1Spc(parsed.value.aram(), parsed.value.dsp());
    expect(probe.isMmx1, ("corpus: probe " + path.filename().string()).c_str());
    const auto decodedSong = snes::decodeMmx1Spc(bytes);
    expect(decodedSong.ok(), ("corpus: decode " + path.filename().string()).c_str());
    if (!decodedSong.ok()) continue;
    ++decoded;
    expect(decodedSong.value.sequence.noteCount > 0,
           ("corpus: notes " + path.filename().string()).c_str());
    expect(decodedSong.value.instruments.size() == 43,
           ("corpus: 43 instrument rows " + path.filename().string()).c_str());
    expect(!decodedSong.value.songName.empty(),
           ("corpus: named " + path.filename().string()).c_str());

    if (!songs.ok()) continue;
    const std::uint8_t* header = parsed.value.aram().data() + 0x0DB0;
    std::uint32_t blockOffset = 0;
    for (const snes::Mmx1RomSong& row : songs.value) {
      if (std::equal(header, header + 16, rom.data() + row.fileOffset)) {
        blockOffset = row.fileOffset;
        break;
      }
    }
    expect(blockOffset != 0, ("corpus: header is a ROM block " + path.filename().string()).c_str());
    if (blockOffset == 0) continue;
    ++matched;
    if (!bank.found || built.count(blockOffset) != 0) continue;
    built.insert(blockOffset);
    const auto image = snes::buildMmx1RomSongSpc(rom, blockOffset, bank);
    expect(image.ok(), "corpus: ROM snapshot synthesises");
    if (!image.ok()) continue;
    const auto fromRom = snes::decodeMmx1Spc(image.value);
    expect(fromRom.ok(), "corpus: ROM snapshot decodes");
    if (!fromRom.ok()) continue;
    ++parity;
    expect(fromRom.value.sequence.noteCount == decodedSong.value.sequence.noteCount,
           ("corpus: note-count parity " + path.filename().string()).c_str());
    expect(fromRom.value.sequence.length == decodedSong.value.sequence.length,
           ("corpus: length parity " + path.filename().string()).c_str());
    expect(fromRom.value.loopStartTick == decodedSong.value.loopStartTick,
           ("corpus: loop parity " + path.filename().string()).c_str());
  }
  std::printf("corpus: %zu files, %d decoded, %d header-matched, %d ROM-parity\n", spcs.size(),
              decoded, matched, parity);
  expect(spcs.size() >= 35, "corpus: 35 snapshots present");
  expect(decoded == static_cast<int>(spcs.size()), "corpus: every snapshot decodes");
  expect(matched == static_cast<int>(spcs.size()), "corpus: every header is a ROM block");
  expect(parity == static_cast<int>(built.size()), "corpus: every distinct block has ROM parity");
}

// THE CAPCOM EFFECT TABS (2026-12-12, the owner's "LFO without a tab" report): the Capcom V3
// LFO is one `$1A` command (0/1 depth, 2 rate, 3 reset) and its `$0D` portamento time and
// `$0A/$0B` pitch commands had no tabs. `effectRack` must now offer LFO/Portamento/Pitch and
// `effectLanes` must have points for them — not an empty tab.
void testCapcomEffectTabs() {
  namespace snes = akseq::codec::snes;
  std::vector<std::uint8_t> rom;
  if (!readFile(fs::path(AKSEQ_MMX1_DIR) / "Mega Man X (USA) (Rev 1).sfc", rom)) {
    std::printf("SKIP: cartridge missing for the effect-tab check\n");
    return;
  }
  const auto sfx = snes::locateMmx1RomSfx(rom);
  expect(sfx.ok() && sfx.value.size() > 1, "SFX table has the LFO effect block");
  if (sfx.ok() && sfx.value.size() > 1) {
    const auto image = snes::buildMmx1RomSfxSpc(rom, sfx.value[1].aramBase);
    expect(image.ok(), "SFX 2 snapshot for the effect tabs");
    if (image.ok()) {
      const auto decoded = snes::decodeMmx1Spc(image.value);
      expect(decoded.ok(), "SFX 2 decodes for the effect tabs");
      if (decoded.ok()) {
        int lfoTrack = -1;
        for (int t = 0; t < static_cast<int>(decoded.value.sequence.tracks.size()); ++t) {
          for (const auto& ev : decoded.value.sequence.tracks[static_cast<std::size_t>(t)].events) {
            if (ev.mnemonic != nullptr && std::string_view(ev.mnemonic) == "Lfo") {
              lfoTrack = t;
              break;
            }
          }
          if (lfoTrack >= 0) break;
        }
        expect(lfoTrack >= 0, "SFX 2 carries an LFO event");
        if (lfoTrack >= 0) {
          const auto rack = akseq::edit::effectRack(
              decoded.value.sequence, static_cast<std::uint8_t>(lfoTrack), nullptr,
              akseq::edit::FilterCapability::Unsupported);
          bool lfoRow = false;
          bool vibratoRow = false;
          for (const auto& row : rack) {
            if (row.kind == akseq::edit::EffectKind::LfoRate) lfoRow = row.inUse;
            if (row.kind == akseq::edit::EffectKind::VibratoDepth) vibratoRow = row.inUse;
          }
          expect(lfoRow, "the LFO Rate tab is offered for the Capcom LFO");
          expect(vibratoRow, "the Vibrato tab is offered for the Capcom LFO depth");
          const auto lanes = akseq::edit::effectLanes(
              decoded.value.sequence, static_cast<std::uint8_t>(lfoTrack), nullptr);
          bool lfoLane = false;
          for (const auto& lane : lanes) {
            if (lane.kind == akseq::edit::EffectKind::LfoRate) lfoLane = !lane.points.empty();
          }
          expect(lfoLane, "the LFO Rate lane carries the $1A type-2 point");
          std::printf("effect tabs: SFX 2 LFO on track %d, LFO row=%d lane=%d\n", lfoTrack + 1,
                      lfoRow ? 1 : 0, lfoLane ? 1 : 0);
        }
      }
    }
  }

  // Portamento/Pitch: use the real Title Screen snapshot and find a track that carries the
  // driver's `$0D` time or a transpose command.
  std::vector<std::uint8_t> title;
  const fs::path titlePath = fs::path(AKSEQ_MMX1_DIR) / "01 Title Screen.spc";
  if (readFile(titlePath, title)) {
    const auto decoded = snes::decodeMmx1Spc(title);
    expect(decoded.ok(), "Title Screen decodes for Portamento/Pitch tabs");
    if (decoded.ok()) {
      int portTrack = -1;
      int pitchTrack = -1;
      for (int t = 0; t < static_cast<int>(decoded.value.sequence.tracks.size()); ++t) {
        for (const auto& ev : decoded.value.sequence.tracks[static_cast<std::size_t>(t)].events) {
          if (ev.mnemonic == nullptr) continue;
          const std::string_view m(ev.mnemonic);
          if (m == "PortamentoTime" && portTrack < 0) portTrack = t;
          if ((m == "Transpose" || m == "GlobalTranspose") && pitchTrack < 0) pitchTrack = t;
        }
      }
      std::printf("effect tabs: Title portamento track=%d pitch track=%d\n", portTrack + 1,
                  pitchTrack + 1);
      if (portTrack >= 0) {
        const auto rack = akseq::edit::effectRack(
            decoded.value.sequence, static_cast<std::uint8_t>(portTrack), nullptr,
            akseq::edit::FilterCapability::Unsupported);
        bool portRow = false;
        for (const auto& row : rack) {
          if (row.kind == akseq::edit::EffectKind::Portamento) portRow = row.inUse;
        }
        expect(portRow, "the Portamento tab is offered for the Capcom $0D command");
        const auto lanes = akseq::edit::effectLanes(
            decoded.value.sequence, static_cast<std::uint8_t>(portTrack), nullptr);
        bool portLane = false;
        for (const auto& lane : lanes) {
          if (lane.kind == akseq::edit::EffectKind::Portamento) portLane = !lane.points.empty();
        }
        expect(portLane, "the Portamento lane carries a $0D point");
      }
      if (pitchTrack >= 0) {
        const auto rack = akseq::edit::effectRack(
            decoded.value.sequence, static_cast<std::uint8_t>(pitchTrack), nullptr,
            akseq::edit::FilterCapability::Unsupported);
        bool pitchRow = false;
        for (const auto& row : rack) {
          if (row.kind == akseq::edit::EffectKind::PitchWheel) pitchRow = row.inUse;
        }
        expect(pitchRow, "the Pitch tab is offered for the Capcom transpose commands");
      }
    }
  }
}

}  // namespace

int main() {
  testSynthetic();
  testCartridge();
  testSpcCorpus();
  testCapcomEffectTabs();
  if (g_failures != 0) {
    std::printf("%d failure(s)\n", g_failures);
    return 1;
  }
  std::printf("mmx1_spc: all checks passed\n");
  return 0;
}
