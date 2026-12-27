// Akao Sequencer — Donkey Kong 64 (Nintendo 64) format gate.
//
// WHAT THIS GATE IS. The DK64 round's contract (`codec/n64/dk64.h`):
//   [1] Synthetic BlastCorps LZB + GZIP containers (fixture-free): round-trips literals, ring back-references,
//       even-aligned byte consumption, and named error refusals (TooSmall, BadSignature, Inflate,
//       UnsupportedValue).
//   [2] Real DK64 US cartridge (fixture-gated, exit 3 when absent):
//       - Structural Master Pointer Table locator (no hardcoded 0x101C50): 175 entries in Table 0, 174
//         non-empty GZIP songs, 1 empty Silence slot.
//       - Structural LZB `B1` bank locator (no hardcoded 0x188AF20/0x1A97280): Music bank (95 instruments,
//         303 sounds, 22,050 Hz) + SFX bank (1 instrument, 1,126 sounds, 22,050 Hz).
//       - Full 174-song compact-MIDI decode + loop expansion + import census (`PlainOffsetsDirect`, 24-voice
//         pool, compact-sequence write-back equivalence).
//       - Looped wave continuity gate (`PlainOffsetsDirect` keeps loop-state seeding enabled and +0 ADPCM
//         frame offset, verifying 0 jumps > 6x median step at the loop-start frame boundary).
//       - 8-section `AL_FX_CUSTOM` reverb (`D_global_asm_807452D0`) impulse response tail + decay gate.

#include "akseq/codec/it/it_module.h"
#include "akseq/codec/it/it_write.h"
#include "akseq/codec/n64/conker.h"
#include "akseq/codec/n64/conker_import.h"
#include "akseq/codec/n64/dk64.h"
#include "akseq/codec/n64/n64_import.h"
#include "akseq/codec/n64/n64_set.h"
#include "akseq/codec/n64/n64_sfx.h"
#include "akseq/config/instrument_model.h"
#include "akseq/export/hub_export.h"
#include "akseq/hub/psx_projection.h"
#include "akseq/play/conker_aux_bus.h"
#include "akseq/play/session_build.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace n64 = akseq::codec::n64;
using akseq::base::Code;

namespace {

int gChecks = 0;
int gFailures = 0;

void check(bool condition, const std::string& what) {
  ++gChecks;
  if (!condition) {
    ++gFailures;
    std::printf("  FAIL: %s\n", what.c_str());
  }
}

void checkEq(long long got, long long want, const std::string& what) {
  ++gChecks;
  if (got == want) return;
  ++gFailures;
  std::printf("  FAIL: %s: expected %lld got %lld\n", what.c_str(), want, got);
}

std::string environmentText(const char* name) {
#ifdef _MSC_VER
  char* value = nullptr;
  std::size_t length = 0;
  if (_dupenv_s(&value, &length, name) != 0 || value == nullptr) return {};
  std::string text(value);
  std::free(value);
  return text;
#else
  const char* value = std::getenv(name);
  return value == nullptr ? std::string() : std::string(value);
#endif
}

std::filesystem::path locateDk64Rom() {
  const std::string envRoot = environmentText("AKSEQ_N64_DIR");
  if (!envRoot.empty()) {
    const std::filesystem::path candidate =
        std::filesystem::path(envRoot) / "donkeykong64" / "Donkey Kong 64 (USA).z64";
    if (std::filesystem::exists(candidate)) return candidate;
  }
#ifdef AKSEQ_N64_DIR
  {
    const std::filesystem::path candidate =
        std::filesystem::path(AKSEQ_N64_DIR) / "donkeykong64" / "Donkey Kong 64 (USA).z64";
    if (std::filesystem::exists(candidate)) return candidate;
  }
#endif
#ifdef AKSEQ_SOURCE_DIR
  {
    const std::filesystem::path candidate =
        std::filesystem::path(AKSEQ_SOURCE_DIR) / "donkeykong64" / "Donkey Kong 64 (USA).z64";
    if (std::filesystem::exists(candidate)) return candidate;
  }
#endif
  const std::filesystem::path cwdCandidate =
      std::filesystem::current_path() / "donkeykong64" / "Donkey Kong 64 (USA).z64";
  if (std::filesystem::exists(cwdCandidate)) return cwdCandidate;
  return {};
}

std::vector<std::uint8_t> readWholeFile(const std::filesystem::path& path, std::uint64_t maxBytes) {
  std::ifstream input(path, std::ios::binary | std::ios::ate);
  if (!input) return {};
  const std::streamoff size = input.tellg();
  if (size <= 0 || static_cast<std::uint64_t>(size) > maxBytes) return {};
  std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
  input.seekg(0);
  input.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size));
  return input ? bytes : std::vector<std::uint8_t>{};
}

// Encode a literal + ring back-reference LZB stream in memory for synthetic verification.
class LzbBitWriter {
 public:
  void writeBits(std::uint32_t value, int count) {
    for (int i = count - 1; i >= 0; --i) {
      cur_ = static_cast<std::uint8_t>((cur_ << 1) | ((value >> i) & 1u));
      ++bits_;
      if (bits_ == 8) {
        bytes_.push_back(cur_);
        cur_ = 0;
        bits_ = 0;
      }
    }
  }
  std::vector<std::uint8_t> finish() {
    if (bits_ > 0) {
      cur_ <<= (8 - bits_);
      bytes_.push_back(cur_);
      cur_ = 0;
      bits_ = 0;
    }
    if ((bytes_.size() & 1u) != 0u) bytes_.push_back(0);
    return bytes_;
  }

 private:
  std::vector<std::uint8_t> bytes_;
  std::uint8_t cur_ = 0;
  int bits_ = 0;
};

void runSyntheticContainerSection() {
  std::printf("== [1] synthetic LZB + GZIP containers\n");

  // Empty LZB -> TooSmall
  {
    auto r = n64::decompressDk64Lzb({});
    check(!r.ok() && r.error.code == Code::TooSmall, "1: empty LZB stream -> TooSmall");
  }

  // Valid LZB with literals ("B1\x00\x01") + back-reference copying "B1\x00" + stop token (offset 0)
  {
    LzbBitWriter w;
    for (const std::uint8_t b : {std::uint8_t{'B'}, std::uint8_t{'1'}, std::uint8_t{0x00}, std::uint8_t{0x01}}) {
      w.writeBits(1, 1);
      w.writeBits(b, 8);
    }
    // Ring holds B at 1, 1 at 2, 0x00 at 3, 0x01 at 4. Copy 4 bytes (v=1 -> 1+3=4) from offset 1.
    w.writeBits(0, 1);
    w.writeBits(1, 13);
    w.writeBits(1, 3);
    // Stop token: flag=0, offset=0 (13 bits)
    w.writeBits(0, 1);
    w.writeBits(0, 13);
    const std::vector<std::uint8_t> stream = w.finish();

    // First 3 bytes MUST match the A1 4C 60 signature that locates LZB B1 banks!
    check(stream.size() >= 3 && stream[0] == 0xA1 && stream[1] == 0x4C && stream[2] == 0x60,
          "1: LZB encoding of 'B1\\0' starts with A1 4C 60");

    std::size_t consumed = 0;
    auto dec = n64::decompressDk64Lzb(stream, &consumed);
    check(dec.ok(), "1: synthetic LZB stream decompresses");
    if (dec.ok()) {
      const std::vector<std::uint8_t> expected{'B', '1', 0x00, 0x01, 'B', '1', 0x00, 0x01};
      check(dec.value == expected, "1: LZB literal + ring copy round-trip is exact");
      checkEq(static_cast<long long>(consumed), static_cast<long long>(stream.size()),
              "1: LZB consumed byte count is even-aligned");
    }

    // Truncated LZB -> Inflate
    const auto trunc = std::span<const std::uint8_t>(stream).subspan(0, stream.size() - 2);
    auto rTrunc = n64::decompressDk64Lzb(trunc);
    check(!rTrunc.ok() && rTrunc.error.code == Code::Inflate, "1: truncated LZB -> Inflate");

    // Bound cap -> Inflate
    auto rCap = n64::decompressDk64Lzb(stream, nullptr, 4);
    check(!rCap.ok() && rCap.error.code == Code::Inflate, "1: LZB exceeding output bound -> Inflate");
  }

  // GZIP refusals
  {
    const std::vector<std::uint8_t> tiny{0x1F, 0x8B};
    auto rTiny = n64::inflateDk64Gzip(tiny);
    check(!rTiny.ok() && rTiny.error.code == Code::TooSmall, "1: short GZIP -> TooSmall");

    const std::vector<std::uint8_t> badSig(16, 0x55);
    auto rBad = n64::inflateDk64Gzip(badSig);
    check(!rBad.ok() && rBad.error.code == Code::BadSignature, "1: non-GZIP bytes -> BadSignature");
  }

  // Song name table sanity
  checkEq(static_cast<long long>(n64::dk64MusicNameCount()), 175, "1: 175 DK64 song names in table");
  check(std::string(n64::dk64MusicName(0)) == "Silence", "1: song 0 is Silence");
  check(std::string(n64::dk64MusicName(75)) == "DK Rap", "1: song 75 is DK Rap");
  check(std::string(n64::dk64MusicName(174)) == "Nintendo Logo", "1: song 174 is Nintendo Logo");

  // Reverb bus impulse test (8 sections, D_global_asm_807452D0)
  {
    akseq::play::ConkerAuxBus bus;
    check(bus.configure(n64::dk64FxParameters(), 22050.0), "1: DK64 aux bus configures from 8-section block");
    checkEq(bus.sectionCount(), 8, "1: DK64 aux bus has 8 sections");
    const std::size_t frames = 22050 * 4;
    std::vector<float> send(frames * 2, 0.0f);
    std::vector<float> out(frames * 2, 0.0f);
    send[0] = 0.5f;
    send[1] = 0.5f;
    bus.process(send.data(), out.data(), frames);
    const auto windowRms = [&out](std::size_t from, std::size_t to) {
      double energy = 0.0;
      for (std::size_t i = from; i < to; ++i) energy += static_cast<double>(out[i * 2]) * out[i * 2];
      return std::sqrt(energy / static_cast<double>(std::max<std::size_t>(1, to - from)));
    };
    const double first = windowRms(0, 441);     // 0..20 ms (includes section 1 tap at 392 samples = 17.8 ms)
    const double tail = windowRms(441, 1323);   // 20..60 ms
    const double late = windowRms(frames - 4410, frames);
    check(first > 0.001, "1: DK64 aux bus passes impulse");
    check(tail > 1e-3 && tail < first, "1: DK64 aux bus sustains decaying tail (" + std::to_string(tail) + ")");
    check(late < 1e-4, "1: DK64 aux bus decays cleanly within 4 s (late=" + std::to_string(late) + ")");
  }

  // Step A regression gate: pre-loop setup event (e.g. ProgramChange at tick 1) on a looping track when
  // another track already loops at tick 0 (introEnd = 0). Must survive clamped to tick 0 before steady-state notes.
  {
    std::vector<std::uint8_t> seq(68, 0);
    // division = 48
    seq[67] = 48;
    // Track 0 offset = 68:
    //   [68] 00, [69] FF 2E 00 00, [73] 60, [74] FF 2D FF FF 00 00 00 0B (back to 69: 82-11=71? wait: cur=82, backDist=82-73=9? wait: conker_format.cpp backDist is from AFTER the 8-byte FF 2D to AFTER FF 2E 00 00!)
    // Let's check exact backDist: after FF 2E 00 00 is offset 73; after FF 2D ... is offset 82 => 82 - 73 = 9!
    const std::uint32_t t0 = 68;
    seq[3] = static_cast<std::uint8_t>(t0);
    seq.insert(seq.end(), {0x00, 0xFF, 0x2E, 0x00, 0x00, 0x60, 0xFF, 0x2D, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x09, 0x00, 0xFF, 0x2F});
    // Track 1:
    //   [t1+0] 01, C0 21, 1F, FF 2E 00 00 (end at t1+8)
    //   [t1+8] 00, 90 3C 64 20, 20, FF 2D FF FF 00 00 00 0E (end at t1+22 => 22-8 = 14 = 0x0E), 00, FF 2F
    const std::uint32_t t1 = static_cast<std::uint32_t>(seq.size());
    seq[4] = static_cast<std::uint8_t>((t1 >> 24) & 0xFF);
    seq[5] = static_cast<std::uint8_t>((t1 >> 16) & 0xFF);
    seq[6] = static_cast<std::uint8_t>((t1 >> 8) & 0xFF);
    seq[7] = static_cast<std::uint8_t>(t1 & 0xFF);
    seq.insert(seq.end(), {0x01, 0xC0, 0x21, 0x1F, 0xFF, 0x2E, 0x00, 0x00, 0x00, 0x90, 0x3C, 0x64, 0x20, 0x20, 0xFF, 0x2D, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x0E, 0x00, 0xFF, 0x2F});
    auto exp = n64::expandConkerLoops(seq);
    check(exp.ok(), "1: pre-loop setup counterexample expands cleanly" +
                        (exp.ok() ? std::string() : " (" + exp.error.detail + ")"));
    if (exp.ok()) {
      bool sawPc33AtZero = false;
      for (const auto& ev : exp->tracks[1].events) {
        if (ev.kind == n64::ConkerEventKind::ProgramChange && ev.data1 == 33 && ev.tick == 0) {
          sawPc33AtZero = true;
        }
      }
      check(sawPc33AtZero, "1: pre-loop ProgramChange 33 at tick 1 survives clamped to introEnd=0");
    }
  }
}

void runRealRomSection(const std::filesystem::path& romPath) {
  std::printf("== [2] real DK64 US ROM (%s)\n", romPath.string().c_str());
  const std::vector<std::uint8_t> rom = readWholeFile(romPath, 64ull * 1024 * 1024);
  check(!rom.empty(), "2: read DK64 ROM");
  if (rom.empty()) return;

  // 1. Structural Music Table
  auto table = n64::locateDk64MusicTable(rom);
  check(table.ok(), "2: locateDk64MusicTable succeeds");
  if (!table.ok()) {
    std::printf("  detail: %s\n", table.error.detail.c_str());
    return;
  }
  checkEq(table->pointerTableOffset, 0x101C50, "2: structural pointer table at 0x101C50");
  checkEq(static_cast<long long>(table->entries.size()), 175, "2: Table 0 has 175 entries");
  checkEq(table->sequences, 174, "2: Table 0 has 174 non-empty songs");

  // 2. Structural LZB B1 Banks
  auto banks = n64::locateDk64Banks(rom);
  check(banks.ok(), "2: locateDk64Banks succeeds");
  if (!banks.ok()) {
    std::printf("  detail: %s\n", banks.error.detail.c_str());
    return;
  }
  checkEq(banks->music.controlOffset, 0x188AF20, "2: music LZB bank at 0x188AF20");
  checkEq(banks->music.sampleOffset, 0x1897860, "2: music sample table at 0x1897860");
  checkEq(banks->music.instruments, 95, "2: music bank has 95 instruments");
  checkEq(banks->music.sounds, 303, "2: music bank has 303 sounds");
  checkEq(banks->music.sampleRate, 22050, "2: music bank sample rate is 22050 Hz");

  checkEq(banks->sfx.controlOffset, 0x1A97280, "2: SFX LZB bank at 0x1A97280");
  checkEq(banks->sfx.sampleOffset, 0x1ABCBF0, "2: SFX sample table at 0x1ABCBF0");
  checkEq(banks->sfx.instruments, 1, "2: SFX bank has 1 instrument");
  checkEq(banks->sfx.sounds, 1126, "2: SFX bank has 1126 sounds");

  // 3. Parse music bank with PlainOffsetsDirect and build set image
  const std::span<const std::uint8_t> musicCtl(banks->music.ctlBytes);
  const std::span<const std::uint8_t> musicTbl(rom.data() + banks->music.sampleOffset, banks->music.sampleBytes);
  auto parsedMusicBank = n64::parseConkerBank(musicCtl, musicCtl, musicTbl, n64::ConkerBankPointers::PlainOffsetsDirect);
  check(parsedMusicBank.ok() && parsedMusicBank->parseErrors == 0,
        "2: music bank parses cleanly with PlainOffsetsDirect");

  std::string setDetail;
  auto set = n64::buildDk64Set(rom, &setDetail);
  check(set.ok(), "2: buildDk64Set builds complete N64SetImage");
  if (set.ok()) {
    checkEq(static_cast<long long>(set->blobCount(n64::N64BlobKind::ConkerControl)), 2,
            "2: set image carries 2 ConkerControl blobs (music + SFX)");
    checkEq(static_cast<long long>(set->blobCount(n64::N64BlobKind::SampleBank)), 2,
            "2: set image carries 2 SampleBank blobs (music + SFX)");
    checkEq(static_cast<long long>(set->blobCount(n64::N64BlobKind::Sequence)), 174,
            "2: set image carries 174 Sequence blobs");
  }

  // 4. Corpus decode, loop expansion, import, and writer round-trip over all 174 songs
  if (parsedMusicBank.ok() && set.ok()) {
    long long rawNotesTotal = 0;
    long long importedOk = 0;
    long long writerOk = 0;
    long long missingSounds = 0;
    n64::ConkerImportOptions impOpts;
    impOpts.family = &n64::kDk64Family;
    impOpts.bankPointers = n64::ConkerBankPointers::PlainOffsetsDirect;
    impOpts.expandLoops = true;
    impOpts.buildBank = false;
    impOpts.bank.bankModelName = "dk64";

    n64::ConkerWriteOptions writeOpts;
    for (int i = 0; i < 174; ++i) {
      const auto seqBytes = set->blob(n64::N64BlobKind::Sequence, i);
      auto expanded = n64::expandConkerLoops(seqBytes);
      if (!expanded.ok()) {
        check(false, "2: song " + std::to_string(i) + " expandConkerLoops failed: " + expanded.error.detail);
        continue;
      }
      auto linear = n64::decodeConkerSequence(seqBytes);
      if (linear.ok()) rawNotesTotal += linear->notes;

      impOpts.songLabel = n64::dk64MusicName(static_cast<std::size_t>(i + 1));
      auto imported = n64::importConkerSequence(*expanded, *parsedMusicBank, musicTbl, impOpts);
      if (!imported.ok()) {
        check(false, "2: song " + std::to_string(i) + " import failed: " + imported.error.detail);
        continue;
      }
      ++importedOk;
      missingSounds += imported->stats.unresolvedNotes;
      if (i == 0) {
        checkEq(imported->stats.notePoolSize, 24, "2: DK64 voice pool is 24 voices");
      }

      // Writer round-trip equivalence
      long long expectedNotes = 0;
      for (const auto& track : imported->sequence.tracks) {
        for (const auto& ev : track.events) {
          if (ev.category == akseq::codec::akao::Category::Note) ++expectedNotes;
        }
      }
      const auto* cmap = imported->fx.modelTrackChannel.empty() ? nullptr : &imported->fx.modelTrackChannel;
      auto written = n64::writeConkerSequence(imported->sequence, cmap, writeOpts);
      if (written.ok()) {
        auto rt = n64::decodeConkerSequence(written.value);
        if (rt.ok()) {
          long long rtNotes = 0;
          for (const auto& tr : rt->tracks) {
            for (const auto& ev : tr.events) {
              if (ev.kind == n64::ConkerEventKind::NoteOn) ++rtNotes;
            }
          }
          if (rtNotes == expectedNotes) ++writerOk;
        }
      }
    }
    checkEq(rawNotesTotal, 165562, "2: 174-song linear corpus note count is 165562");
    checkEq(importedOk, 174, "2: all 174 DK64 songs import");
    checkEq(missingSounds, 6, "2: exactly 6 out-of-range (program, key, velocity) notes across all 174 songs");
    checkEq(writerOk, 174, "2: all 174 DK64 songs round-trip through compact-sequence writer");

    // 5. Looped sample seam continuity gate (builds DK Rap bank with PlainOffsetsDirect loop-state seeding)
    {
      n64::ConkerImportOptions bankOpts = impOpts;
      bankOpts.buildBank = true;
      // Song index 74 in Sequence blobs corresponds to MUSIC_75_DK_RAP (since MUSIC_0_SILENCE is omitted).
      const auto dkRapBytes = set->blob(n64::N64BlobKind::Sequence, 74);
      auto dkRapExp = n64::expandConkerLoops(dkRapBytes);
      check(dkRapExp.ok(), "2: DK Rap expands for bank build");
      if (dkRapExp.ok()) {
        auto dkRapImp = n64::importConkerSequence(*dkRapExp, *parsedMusicBank, musicTbl, bankOpts);
        check(dkRapImp.ok() && dkRapImp->hasBank, "2: DK Rap builds its native VADPCM bank");
        if (dkRapImp.ok()) {
          int loopedSamples = 0;
          int jumped = 0;
          double worstRatio = 0.0;
          for (const n64::N64NativeSample& sample : dkRapImp->nativeBank.samples) {
            if (!sample.looped || sample.pcm.size() < 64 || sample.loopStartSamples < 16) continue;
            ++loopedSamples;
            std::vector<double> steps;
            steps.reserve(sample.pcm.size());
            for (std::size_t k = 1; k < sample.pcm.size(); ++k) {
              steps.push_back(std::fabs(static_cast<double>(sample.pcm[k]) -
                                        static_cast<double>(sample.pcm[k - 1])));
            }
            std::sort(steps.begin(), steps.end());
            const double median = std::max(1.0, steps[steps.size() / 2]);
            const std::size_t boundary =
                (static_cast<std::size_t>(sample.loopStartSamples) / 16u + 1u) * 16u;
            if (boundary == 0 || boundary >= sample.pcm.size()) continue;
            const double step = std::fabs(static_cast<double>(sample.pcm[boundary]) -
                                          static_cast<double>(sample.pcm[boundary - 1]));
            const double ratio = step / median;
            worstRatio = std::max(worstRatio, ratio);
            if (ratio > 6.0) ++jumped;
          }
          check(loopedSamples > 0, "2: DK Rap bank has looped samples (" + std::to_string(loopedSamples) + ")");
          checkEq(jumped, 0, "2: DK Rap looped samples have 0 seam jumps > 6x median step (worst=" +
                                 std::to_string(worstRatio) + "x)");
          // THE ARAM LIMIT MUST NOT TOUCH A TARGET THAT HAS NONE (2026-11-30: the user's "a lot of the
          // samples were downsampled and sound bad" on an exported DK Rap .it). The N64 renderer sounds the
          // native VADPCM decode and the .it writer has no sample-RAM window, so the PSX transcode must not be
          // fitted to that window. MEASURED before this check existed: 509,792 bytes, every row at 38 % of its
          // 22,050 Hz source rate (the ladder's 0.375 rung), and the exported module carried exactly that. At
          // the no-limit plan the same bank is 1,558,928 bytes (over the PS1 window) and is written whole.
          const auto& bankStats = dkRapImp->stats;
          check(bankStats.bankFitsAram, "2: DK Rap bank fits the N64 target's no-limit window");
          check(bankStats.bankEncodedSampleBytes > 512 * 1024,
                "2: DK Rap bank keeps its full-rate payload (" +
                    std::to_string(bankStats.bankEncodedSampleBytes) +
                    " bytes > the PS1 512 KiB window), not a downshifted one");
          bool downshiftReported = false;
          bool noLimitStated = false;
          for (const std::string& line : bankStats.diagnostics) {
            if (line.find("fitted at") != std::string::npos) downshiftReported = true;
            if (line.find("no ARAM downshift") != std::string::npos) noLimitStated = true;
          }
          check(noLimitStated && !downshiftReported,
                "2: DK Rap bank report states no ARAM downshift (the N64 target has no window)");
          int rateRows = 0;
          double worstRateRatio = 1.0;
          for (const n64::N64TranscodedSample& sample : dkRapImp->samples) {
            if (!(sample.sourceRateHz > 0.0) || sample.encodedRateHz <= 0) continue;
            ++rateRows;
            worstRateRatio =
                std::min(worstRateRatio, static_cast<double>(sample.encodedRateHz) / sample.sourceRateHz);
          }
          check(rateRows > 100 && worstRateRatio > 0.65,
                "2: no DK Rap row is stored below 65 % of its source rate (worst " +
                    std::to_string(static_cast<int>(std::lround(worstRateRatio * 100.0))) + "%)");
          // THE USER'S REPORT, END TO END: DK Rap -> .it. The writer copies each articulation's PSX-ADPCM run
          // as-is, so the module's total frame count is a direct measurement of the bank's stored rates.
          // MEASURED on the pre-fix bank: 115 samples / 892,136 frames (509,792 PSX bytes); at the source rate
          // the same song is 2,728,124 frames (1,558,928 PSX bytes). A module that carries the downshifted
          // bank cannot reach the 2,000,000-frame floor.
          if (!dkRapImp->nativeBank.samples.empty() && !dkRapImp->samples.empty()) {
            const n64::N64NativeSample& native0 = dkRapImp->nativeBank.samples.front();
            const n64::N64TranscodedSample& row0 = dkRapImp->samples.front();
            std::printf(
                "  DK Rap row 0: native %zu frame(s), loop %u..%u at %.0f Hz; bank %u PCM -> %zu encoded "
                "byte(s) at %d Hz (source %.0f Hz)\n",
                native0.pcm.size(), native0.loopStartSamples, native0.loopEndSamples,
                native0.sourceRateHz, row0.pcmSamples, row0.encodedBytes, row0.encodedRateHz,
                row0.sourceRateHz);
          }
          {
            akseq::codec::it::ExportReport itReport;
            const auto itBytes = akseq::codec::it::exportItFile(dkRapImp->sequence, dkRapImp->bank,
                                                               nullptr, nullptr, {}, &itReport);
            check(itBytes.ok(), "2: DK Rap exports to an .it module");
            if (itBytes.ok()) {
              const auto parsedIt = akseq::codec::it::readItFile(itBytes.value);
              check(parsedIt.ok(), "2: the exported DK Rap .it re-reads");
              if (parsedIt.ok()) {
                std::uint64_t frames = 0;
                for (const akseq::codec::it::Sample& sample : parsedIt.value.samples) {
                  frames += sample.lengthFrames;
                }
                checkEq(static_cast<int>(parsedIt.value.samples.size()), 115,
                        "2: the exported module carries the bank's 115 samples");
                check(frames > 2000000,
                      "2: the exported module carries full-rate sample frames (" + std::to_string(frames) +
                          ", not the 892,136-frame downshift)");
                std::printf("  DK Rap -> .it: %d sample(s), %llu frame(s) from the bank's %d encoded bytes\n",
                            static_cast<int>(parsedIt.value.samples.size()),
                            static_cast<unsigned long long>(frames), bankStats.bankEncodedSampleBytes);
                // THE 2026-12-25 REGRESSION: the 2026-12-15 grouping change made the IT writer pin every
                // drum-layout keyboard note to `drumUnityKey`. DK Rap's N64 tracks are melodic (the note key
                // is pitched relative to `unityKey`), so that removed the real -17-semitone kit transposition
                // from source key 36/unity 53 and played 101 samples near their 44.1 kHz natural rate instead
                // of the 16,519 Hz the old module and the hub use. The note must keep IT key 24 (model key 36)
                // and the grouped map must still send that key to the `kit key 36` sample.
                int kitSampleNumber = 0;
                for (std::size_t i = 0; i < parsedIt.value.samples.size(); ++i) {
                  if (parsedIt.value.samples[i].name.find("kit key 36") != std::string::npos) {
                    kitSampleNumber = static_cast<int>(i) + 1;
                    break;
                  }
                }
                check(kitSampleNumber > 0, "2: DK Rap .it carries the kit key 36 sample");
                int kitInstrument = 0;
                if (kitSampleNumber > 0) {
                  for (std::size_t i = 0; i < parsedIt.value.instruments.size(); ++i) {
                    if (parsedIt.value.instruments[i].keyboardSample[24] == kitSampleNumber) {
                      kitInstrument = static_cast<int>(i) + 1;
                      break;
                    }
                  }
                  check(kitInstrument > 0,
                        "2: DK Rap .it's key 24 selects the kit key 36 sample through its grouped instrument");
                  if (kitInstrument > 0) {
                    const akseq::codec::it::Instrument& instrument =
                        parsedIt.value.instruments[static_cast<std::size_t>(kitInstrument - 1)];
                    checkEq(instrument.keyboardNote[24], 24,
                            "2: DK Rap kit key 24 keeps the source's key-relative pitch (not unity IT 41)");
                    std::int64_t kitNotes = 0;
                    for (const akseq::codec::it::Pattern& pattern : parsedIt.value.patterns) {
                      for (const akseq::codec::it::Row& row : pattern.rowsData) {
                        for (const akseq::codec::it::Cell& cell : row.cells) {
                          if (cell.note == 24 && cell.instrument == kitInstrument) ++kitNotes;
                        }
                      }
                    }
                    check(kitNotes > 0,
                          "2: DK Rap patterns actually play the kit key 36 sample at key 24 (" +
                              std::to_string(kitNotes) + " note cell(s))");
                    std::printf("  DK Rap IT kit key: key 24 -> instrument %d -> sample %d, keyboardNote %d\n",
                                kitInstrument, kitSampleNumber, instrument.keyboardNote[24]);
                  }
                }
                // TWO NOTES WHERE THE STORED PROGRAM AND THE WRITTEN KEY DISAGREE. Pattern 11 rows 61/63
                // play the `kit key 70` program at source keys 57 and 56. Old per-articulation exports and
                // the hub play THAT program's sample; a grouped layout that lets the key override the
                // program selected kit key 69 and 68 instead. The writer must keep program authority on
                // this melodic track (with a per-articulation fallback where the key map disagrees).
                int kit70SampleNumber = 0;
                for (std::size_t i = 0; i < parsedIt.value.samples.size(); ++i) {
                  if (parsedIt.value.samples[i].name.find("kit key 70") != std::string::npos) {
                    kit70SampleNumber = static_cast<int>(i) + 1;
                    break;
                  }
                }
                check(kit70SampleNumber > 0, "2: DK Rap .it carries the kit key 70 sample");
                if (kit70SampleNumber > 0) {
                  int note56Kit70 = 0;
                  int note57Kit70 = 0;
                  for (const akseq::codec::it::Pattern& pattern : parsedIt.value.patterns) {
                    for (const akseq::codec::it::Row& row : pattern.rowsData) {
                      for (const akseq::codec::it::Cell& cell : row.cells) {
                        if (cell.instrument <= 0 || cell.note < 0 ||
                            static_cast<std::size_t>(cell.instrument) >
                                parsedIt.value.instruments.size()) {
                          continue;
                        }
                        const akseq::codec::it::Instrument& used =
                            parsedIt.value.instruments[static_cast<std::size_t>(cell.instrument - 1)];
                        if (used.keyboardSample[static_cast<std::size_t>(cell.note)] !=
                            kit70SampleNumber) {
                          continue;
                        }
                        if (cell.note == 56) ++note56Kit70;
                        if (cell.note == 57) ++note57Kit70;
                      }
                    }
                  }
                  check(note56Kit70 > 0 && note57Kit70 > 0,
                        "2: DK Rap pattern 11's kit-key-70 program still sounds sample 70 at keys 56/57 "
                        "(found " + std::to_string(note56Kit70) + "/" +
                            std::to_string(note57Kit70) + ")");
                }
              }
            }
          }
        }
      }
    }

    // THE MIDI/SF2 SIDE OF THE SAME DK RAP REPORT. The N64 hub projection publishes one psx:art:N per
    // articulation so the Player resolves programs through the bank. The MIDI/SF2 export then wrote one preset
    // and program per sample and restated a program number inside each phrase, although the bank declares twelve
    // source instruments (guitar phrases and pitched kit rows). Fold those groups back for the export: five
    // groups own >=2 sample regions, the seven one-region layouts already are one instrument, and art 35 stays
    // separate because two of its notes sit outside its layout key region.
    {
      n64::N64ImportOptions groupedImportOptions;
      groupedImportOptions.sequenceIndex = 74;
      auto dkRapForMidi = n64::importN64Set(*set, groupedImportOptions);
      check(dkRapForMidi.ok() && dkRapForMidi->hasBank, "2: DK Rap re-imports for the MIDI/SF2 grouping gate");
      if (!dkRapForMidi.ok()) return;
      akseq::hub::PsxProjectionOptions hubOptions;
      hubOptions.sourceDriver = "n64";
      hubOptions.sourceName = "DK Rap";
      akseq::hub::PsxProjectionResult hubProjection =
          akseq::hub::projectPsxSequence(dkRapForMidi->sequence, &dkRapForMidi->bank, hubOptions);
      checkEq(static_cast<long long>(hubProjection.score.instruments.size()), 115LL,
              "2: DK Rap hub projection initially exposes 115 per-articulation instruments");
      // Capture the sample the hub's own program selects for each note BEFORE grouping. The export plan must
      // still resolve every one of the 1856 notes to the same sample id after the bank key-map fold.
      std::vector<std::vector<std::string>> expectedSamples;
      for (const akseq::hub::HubTrack& track : hubProjection.score.tracks) {
        std::vector<const akseq::hub::HubProgramChange*> changes;
        for (const auto& change : track.programs) changes.push_back(&change);
        std::stable_sort(changes.begin(), changes.end(),
                         [](const auto* a, const auto* b) { return a->tick < b->tick; });
        std::vector<std::string> perNote;
        for (const akseq::hub::HubNote& note : track.notes) {
          const akseq::hub::HubProgramChange* inForce = nullptr;
          for (const auto* change : changes) {
            if (change->tick > note.startTick) break;
            inForce = change;
          }
          if (inForce == nullptr && !changes.empty()) inForce = changes.front();
          std::string sampleId;
          if (inForce != nullptr) {
            for (const auto& instrument : hubProjection.score.instruments) {
              if (instrument.id == inForce->instrumentId && !instrument.regions.empty()) {
                sampleId = instrument.regions.front().sample;
                break;
              }
            }
          }
          perNote.push_back(std::move(sampleId));
        }
        expectedSamples.push_back(std::move(perNote));
      }
      std::vector<std::string> groupingReport;
      const std::size_t groups = akseq::exporter::applyBankInstrumentLayoutForExport(
          &hubProjection.score, dkRapForMidi->bank, &groupingReport);
      checkEq(static_cast<long long>(groups), 5LL,
              "2: five N64 bank layout groups fold multiple samples into one export instrument");
      check(!groupingReport.empty(), "2: the export report names the restored bank instrument grouping");
      akseq::exporter::MidiSf2ExportOptions midiOptions;
      akseq::exporter::HubExportPlan midiPlan;
      std::string planError;
      check(akseq::exporter::buildHubExportPlan(hubProjection.score, midiOptions, &midiPlan, &planError),
            "2: the grouped DK Rap MIDI/SF2 plan builds: " + planError);
      std::size_t programPoints = 0;
      for (const auto& points : midiPlan.programs) programPoints += points.size();
      check(programPoints < 60,
            "2: source grouping collapses 479 per-note program restatements to " +
                std::to_string(programPoints) + " program point(s)");
      std::size_t wrongSampleNotes = 0;
      std::size_t noZoneNotes = 0;
      for (std::size_t t = 0; t < midiPlan.notes.size() && t < expectedSamples.size(); ++t) {
        for (std::size_t i = 0; i < midiPlan.notes[t].size() && i < expectedSamples[t].size(); ++i) {
          const auto& note = midiPlan.notes[t][i];
          if (expectedSamples[t][i].empty() || note.variant < 0 ||
              static_cast<std::size_t>(note.variant) >= midiPlan.variants.size()) {
            continue;
          }
          const int key = note.key >= 0 ? note.key
                                        : std::clamp(static_cast<int>(std::lround(note.pitch)), 0, 127);
          const auto& variant = midiPlan.variants[static_cast<std::size_t>(note.variant)];
          const akseq::exporter::HubExportZone* zone = nullptr;
          for (const auto& candidate : variant.zones) {
            if (key >= candidate.lowKey && key <= candidate.highKey) {
              zone = &candidate;
              break;
            }
          }
          if (zone == nullptr) {
            ++noZoneNotes;
          } else if (zone->sampleId != expectedSamples[t][i]) {
            ++wrongSampleNotes;
          }
        }
      }
      checkEq(static_cast<long long>(wrongSampleNotes), 0LL,
              "2: every DK Rap MIDI/SF2 note keeps the hub's sample after the bank grouping fold");
      checkEq(static_cast<long long>(noZoneNotes), 0LL,
              "2: every DK Rap MIDI/SF2 note finds its key-mapped export zone");
      const akseq::exporter::MidiSf2ExportOptions effectiveOptions =
          akseq::exporter::effectiveMidiSf2OptionsForGroupedSource(
              hubProjection.score, midiOptions, groups > 0);
      check(effectiveOptions.consolidation == akseq::exporter::ConsolidationMode::PackIdle,
            "2: grouped N64 tracks use PackIdle instead of 1,651 shared-channel program restatements");
      const akseq::exporter::MidiSf2ExportOptions explicitSame = [&]() {
        akseq::exporter::MidiSf2ExportOptions o = midiOptions;
        o.consolidation = akseq::exporter::ConsolidationMode::SameInstrument;
        return akseq::exporter::effectiveMidiSf2OptionsForGroupedSource(hubProjection.score, o, groups > 0);
      }();
      check(explicitSame.consolidation == akseq::exporter::ConsolidationMode::SameInstrument,
            "2: an explicitly chosen MIDI consolidation mode is left untouched");
      int drumVariant = -1;
      for (std::size_t v = 0; v < midiPlan.variants.size(); ++v) {
        if (midiPlan.variants[v].drum) drumVariant = static_cast<int>(v);
      }
      check(drumVariant < 0,
            "2: the pitched kit groups stay key-mapped melodic presets, not a truncated GM drum kit");
      std::size_t widestVariant = 0;
      for (const auto& variant : midiPlan.variants) {
        widestVariant = std::max(widestVariant, variant.zones.size());
      }
      check(widestVariant >= 80,
            "2: the exported kit holds >=80 key-mapped pieces in one preset (got " +
                std::to_string(widestVariant) + ")");
      for (const auto& variant : midiPlan.variants) {
        check(variant.zones.size() < 128, "2: no export preset is truncated by the GM drum key ceiling");
      }

      // Grouped drum-kit model regression: DK Rap's single-key kit instruments (79, 12, 81, 82)
      // must populate drumRecords alongside regions so the Instruments pane shows their drum map.
      const akseq::config::InstrumentModel groupedModel = akseq::config::modelFromBank(
          dkRapForMidi->bank.articulationCount(), akseq::config::InstrumentNames{}, 128,
          dkRapForMidi->bank.instrumentLayout);
      bool foundInst79 = false;
      for (const auto& inst : groupedModel.instruments) {
        if (inst.name == "Instrument 79") {
          foundInst79 = true;
          check(inst.kind == akseq::config::InstrumentKind::Drum,
                "2: DK Rap Instrument 79 is marked Drum");
          check(inst.drumRecords.size() == inst.regions.size() && inst.drumRecords.size() >= 80,
                "2: DK Rap Instrument 79 populates drumRecords matching its regions (got " +
                    std::to_string(inst.drumRecords.size()) + ")");
          bool allMatch = inst.drumRecords.size() == inst.regions.size();
          for (std::size_t r = 0; allMatch && r < inst.drumRecords.size(); ++r) {
            const auto& rec = inst.drumRecords[r];
            const auto& reg = inst.regions[r];
            allMatch = rec.key == reg.lowKey && rec.relUnityKey == reg.lowKey &&
                       rec.sample == reg.sample && rec.pan == reg.pan;
          }
          check(allMatch, "2: DK Rap Instrument 79 drumRecords match region key/sample/pan with relUnityKey == key");
        } else if (inst.name == "Instrument 12" || inst.name == "Instrument 81" ||
                   inst.name == "Instrument 82") {
          check(inst.kind == akseq::config::InstrumentKind::Drum && !inst.drumRecords.empty() &&
                    inst.drumRecords.size() == inst.regions.size(),
                "2: DK Rap " + inst.name + " populates drumRecords (" +
                    std::to_string(inst.drumRecords.size()) + "/" +
                    std::to_string(inst.regions.size()) + ")");
        }
      }
      check(foundInst79, "2: DK Rap grouped model contains Instrument 79");
    }

    // 6. N64 set dispatch + SFX catalogue + row decode (MmlAbiId::Dk64)
    {
      check(set->abiHint == n64::MmlAbiId::Dk64, "2: built DK64 set carries MmlAbiId::Dk64");
      n64::N64ImportOptions n64Opts;
      n64Opts.sequenceIndex = 74;  // MUSIC_75_DK_RAP
      auto n64Imp = n64::importN64Set(*set, n64Opts);
      check(n64Imp.ok() && n64Imp->abi == n64::MmlAbiId::Dk64 && n64Imp->hasBank && n64Imp->stats.notes > 0,
            "2: importN64Set imports DK Rap via MmlAbiId::Dk64 with transcoded bank");
      if (n64Imp.ok()) {
        akseq::play::SessionPlanRequest planReq;
        planReq.document = &n64Imp->sequence;
        planReq.bank = n64Imp->bank.empty() ? nullptr : &n64Imp->bank;
        planReq.sourceDriverId = "n64";
        const akseq::play::SessionPlan planned = akseq::play::buildSessionPlan(planReq);
        check(planned.refusal.empty() && planned.plan.tracks.size() > 15u,
              "2: DK Rap buildSessionPlan reaches Track 16 (tracks=" +
                  std::to_string(planned.plan.tracks.size()) + ")");
        if (planned.plan.tracks.size() > 15u) {
          const auto& tr16 = planned.plan.tracks[15];
          bool hasDiveStart = false;
          double maxBendPitch = 0.0;
          for (const auto& n : tr16.notes) {
            if (n.startTick == 7965 && std::abs(n.pitch - 47.0) < 0.01) hasDiveStart = true;
          }
          for (const auto& sl : tr16.slides) {
            if (sl.tick >= 7965 && sl.tick <= 8086) maxBendPitch = std::max(maxBendPitch, sl.endPitch);
          }
          check(hasDiveStart, "2: DK Rap Track 16 note at tick 7965 starts at 47.0 (-5 st from key 52)");
          check(maxBendPitch >= 51.8 && maxBendPitch <= 52.1,
                "2: DK Rap Track 16 mid-note 0xC0+0xD8 bend reaches ~52.0 (+5 st), got " +
                    std::to_string(maxBendPitch));
        }
      }
      n64::N64SfxOptions sfxOpts;
      auto sfx = n64::enumerateN64SoundEffects(*set, sfxOpts);
      check(sfx.ok() && sfx->rows.size() == 1126,
            "2: enumerateN64SoundEffects lists 1,126 DK64 SFX rows");
      if (sfx.ok() && !sfx->rows.empty()) {
        auto sfxImp = n64::decodeN64SoundEffect(*set, sfx->rows.front(), n64::N64SfxDecodeOptions{});
        check(sfxImp.ok() && sfxImp->stats.notes == 1,
              "2: decodeN64SoundEffect decodes DK64 SFX row 0");
      }
    }
  }
}

}  // namespace

int main() {
  std::printf("n64_dk64: Donkey Kong 64 (Nintendo 64) format gate\n");
  runSyntheticContainerSection();
  const std::filesystem::path romPath = locateDk64Rom();
  const bool fixturePresent = !romPath.empty();
  if (fixturePresent) {
    runRealRomSection(romPath);
  } else {
    std::printf("== [2] real DK64 ROM: SKIPPED (no Donkey Kong 64 (USA).z64 found)\n");
  }
  std::printf("\n%d check(s), %d failure(s)\n", gChecks, gFailures);
  if (gFailures != 0) return 1;
  if (!fixturePresent) return 3;
  return 0;
}
