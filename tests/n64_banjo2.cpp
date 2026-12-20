// Akao Sequencer — tests/n64_banjo2.cpp: the Banjo-Tooie family gate (2026-11-29, docs/224).
//
// WHAT THIS PINS.
//   [1] bt_zip container (synthetic): {u16 BE blocks16, raw deflate (-15)} and its refusal paths.
//   [2] BanjoTooie32 sequence decode + maskBanjoTooieSequence (synthetic): 32-track header, FE back-ref,
//       FE FE literal, FF 2D 6-byte physical read, and tempo-track preservation when bit 0 is masked out.
//   [3] BanjoTooieFlat bank parse (synthetic) + banjoTooieFxParameters (8 sections, 0x1A40-sample line).
//   [4] THE REAL ROM (fixture-gated, `AKSEQ_N64_DIR`/banjo2n64):
//       - FST at 0x5180 (13,927 entries, 145 active 0x19 music tracks)
//       - Flat bank (119 instruments, 938 sounds: 695 SFX in inst[0], 243 music in inst[1..118], 22,050 Hz,
//         0 parse errors, +0 ADPCM frame phase, loopState seeding verified, no rail saturation)
//       - All 145/145 sequences inflate and decode cleanly (division 384, programs 1..118)
//       - Full set image (201 playable sequences across 145 entries + 69 area variations)
//       - Imports of An Evil Plan, Grunty's Lair, Spiral Mountain: Normal, Mayahem Temple: Normal, and
//         Isle o' Hags: Normal with full bank build and 0 unresolved notes
//       - Sound effect catalogue (695 rows) and decode of SFX #0 and #100.

#include "akseq/codec/n64/banjo_tooie.h"
#include "akseq/codec/n64/conker.h"
#include "akseq/codec/n64/conker_import.h"
#include "akseq/codec/n64/mml_abi.h"
#include "akseq/codec/n64/n64_set.h"
#include "akseq/codec/n64/n64_sfx.h"

#include <algorithm>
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

std::string fixtureRoot() {
  const std::string fromEnvironment = environmentText("AKSEQ_N64_DIR");
  if (!fromEnvironment.empty()) return fromEnvironment;
#ifdef AKSEQ_N64_DIR
  return std::string(AKSEQ_N64_DIR);
#else
  return {};
#endif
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

void putU16(std::vector<std::uint8_t>& out, std::size_t at, int value) {
  out[at] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
  out[at + 1] = static_cast<std::uint8_t>(value & 0xFF);
}

void putU32(std::vector<std::uint8_t>& out, std::size_t at, std::uint32_t value) {
  out[at] = static_cast<std::uint8_t>((value >> 24) & 0xFF);
  out[at + 1] = static_cast<std::uint8_t>((value >> 16) & 0xFF);
  out[at + 2] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
  out[at + 3] = static_cast<std::uint8_t>(value & 0xFF);
}

std::vector<std::uint8_t> deflateStored(const std::vector<std::uint8_t>& payload) {
  std::vector<std::uint8_t> out;
  out.push_back(0x01);
  const auto length = static_cast<std::uint16_t>(payload.size());
  const auto inverse = static_cast<std::uint16_t>(~length);
  out.push_back(static_cast<std::uint8_t>(length & 0xFF));
  out.push_back(static_cast<std::uint8_t>((length >> 8) & 0xFF));
  out.push_back(static_cast<std::uint8_t>(inverse & 0xFF));
  out.push_back(static_cast<std::uint8_t>((inverse >> 8) & 0xFF));
  out.insert(out.end(), payload.begin(), payload.end());
  return out;
}

std::vector<std::uint8_t> makeBtZip(const std::vector<std::uint8_t>& payload) {
  const auto blocks16 = static_cast<int>((payload.size() + 15u) / 16u);
  std::vector<std::uint8_t> chunk(2u);
  putU16(chunk, 0, blocks16);
  const std::vector<std::uint8_t> deflated = deflateStored(payload);
  chunk.insert(chunk.end(), deflated.begin(), deflated.end());
  return chunk;
}

std::vector<std::uint8_t> makeSyntheticBtSeq2Track() {
  // 2-track BanjoTooie32 sequence:
  // Track 0: tempo 0x07A120 (500,000 us/q = 120 BPM), end of track.
  // Track 1: program 1, note 60 vel 100 dur 48, FE FE test (vel 127? no, just normal), end of track.
  const std::vector<std::uint8_t> trk0 = {0x00, 0xFF, 0x51, 0x07, 0xA1, 0x20, 0x00, 0xFF, 0x2F};
  const std::vector<std::uint8_t> trk1 = {0x00, 0xC1, 0x01, 0x00, 0x91, 0x3C, 0x64, 0x30, 0x00, 0xFF, 0x2F};
  std::vector<std::uint8_t> seq(16u, 0u);
  putU32(seq, 0, 384u);
  putU32(seq, 4, 2u);
  putU32(seq, 8, 16u);
  putU32(seq, 12, static_cast<std::uint32_t>(16u + trk0.size()));
  seq.insert(seq.end(), trk0.begin(), trk0.end());
  seq.insert(seq.end(), trk1.begin(), trk1.end());
  return seq;
}

void testSyntheticBtZip() {
  std::printf("== [1] bt_zip container (synthetic)\n");
  const std::vector<std::uint8_t> payload = {0x00, 0x00, 0x01, 0x80, 0x00, 0x00, 0x00, 0x01};
  const std::vector<std::uint8_t> chunk = makeBtZip(payload);
  const auto inflated = n64::inflateBanjoTooieZip(chunk);
  check(inflated.ok() && inflated.value == payload, "1: valid bt_zip roundtrips");

  const auto tooSmall = n64::inflateBanjoTooieZip(std::vector<std::uint8_t>{0x00, 0x01});
  check(!tooSmall.ok() && tooSmall.error.code == Code::TooSmall, "1: < 3 bytes refused as TooSmall");

  std::vector<std::uint8_t> zeroBlocks = chunk;
  putU16(zeroBlocks, 0, 0);
  const auto badBlocks = n64::inflateBanjoTooieZip(zeroBlocks);
  check(!badBlocks.ok() && badBlocks.error.code == Code::CorruptHeader, "1: 0 blocks refused as CorruptHeader");
}

void testSyntheticSequenceAndMask() {
  std::printf("== [2] BanjoTooie32 decode & maskBanjoTooieSequence (synthetic)\n");
  const auto seq = makeSyntheticBtSeq2Track();
  const auto decoded = n64::decodeConkerSequence(seq, 100000, n64::ConkerSequenceLayout::BanjoTooie32);
  check(decoded.ok(), "2: 2-track BanjoTooie32 sequence decodes");
  if (decoded.ok()) {
    checkEq(decoded->division, 384, "2: division 384");
    checkEq(static_cast<long long>(decoded->tracks.size()), 2, "2: 2 tracks in vector");
    checkEq(decoded->tempos, 1, "2: 1 tempo event");
    checkEq(decoded->notes, 1, "2: 1 note event");
  }

  // Mask out track 0 (bit 0 = 0, bit 1 = 1): tempo must survive!
  const auto masked = n64::maskBanjoTooieSequence(seq, 0x00000002u);
  check(masked.ok(), "2: masking bit 0 out preserves valid sequence");
  if (masked.ok()) {
    const auto mdec = n64::decodeConkerSequence(*masked, 100000, n64::ConkerSequenceLayout::BanjoTooie32);
    check(mdec.ok(), "2: masked sequence decodes cleanly");
    if (mdec.ok()) {
      checkEq(mdec->tempos, 1, "2: masked sequence preserves track 0 tempo in appended host slot");
      checkEq(mdec->notes, 1, "2: masked sequence keeps track 1 note");
    }
  }
}

void testSyntheticFlatBankAndFx() {
  std::printf("== [3] BanjoTooieFlat bank & effects chain (synthetic)\n");
  // 2 instruments (inst 0: 1 sound, inst 1: 1 sound), 2 sounds x 216B, align4:
  // 8 + 2*18 = 44 (already 4-byte aligned) + 2*216 = 476 bytes control
  std::vector<std::uint8_t> ctl(476u, 0u);
  putU16(ctl, 0, 2);       // instCount
  putU16(ctl, 2, 0);       // pad
  putU32(ctl, 4, 22050u);  // sampleRate
  for (int i = 0; i < 2; ++i) {
    const std::size_t off = 8u + static_cast<std::size_t>(i) * 18u;
    ctl[off + 0] = 127;
    ctl[off + 1] = 64;
    ctl[off + 2] = 5;
    putU16(ctl, off + 12, 200);
    putU16(ctl, off + 14, 1);  // soundCount
    putU16(ctl, off + 16, i);  // firstSound
  }
  for (int s = 0; s < 2; ++s) {
    const std::size_t off = 44u + static_cast<std::size_t>(s) * 216u;
    putU32(ctl, off + 0x08, 20000u);  // releaseTime
    ctl[off + 0x0C] = 127;
    ctl[off + 0x0D] = 127;
    ctl[off + 0x10] = 0;
    ctl[off + 0x11] = 127;
    ctl[off + 0x12] = 0;
    ctl[off + 0x13] = 127;
    ctl[off + 0x14] = 60;
    putU32(ctl, off + 0x18, 0u);
    putU32(ctl, off + 0x1C, 9u);
    putU32(ctl, off + 0x4C, 2u);  // order = 2
    putU32(ctl, off + 0xD0, 4u);  // npred = 4
    ctl[off + 0xD4] = 64;
    ctl[off + 0xD5] = 127;
  }
  std::vector<std::uint8_t> smp(16u, 0u);
  const auto bank = n64::parseConkerBank(ctl, ctl, smp, n64::ConkerBankPointers::BanjoTooieFlat);
  check(bank.ok(), "3: synthetic BanjoTooieFlat bank parses");
  if (bank.ok()) {
    checkEq(static_cast<long long>(bank->instruments.size()), 2, "3: 2 instruments");
    checkEq(static_cast<long long>(bank->sounds.size()), 2, "3: 2 sounds");
    checkEq(bank->sampleRate, 22050, "3: 22050 Hz");
    checkEq(bank->parseErrors, 0, "3: 0 parse errors");
    check(bank->waves[0].seedLoopState, "3: seedLoopState true");
    checkEq(bank->waves[0].payloadOffset, 0, "3: payloadOffset == sampleOffset");
  }

  const auto fx = n64::banjoTooieFxParameters();
  checkEq(fx.bus[0].sectionCount, 8, "3: 8 FX sections");
  checkEq(fx.bus[0].lengthSamples, 0x1A40, "3: 0x1A40-sample delay line");
}

std::filesystem::path findBtRom() {
  const std::filesystem::path root = fixtureRoot();
  if (root.empty()) return {};
  const std::filesystem::path dir = root / "banjo2n64";
  std::error_code ec;
  if (!std::filesystem::is_directory(dir, ec)) return {};
  for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
    if (!entry.is_regular_file(ec)) continue;
    const std::string ext = entry.path().extension().string();
    if (ext == ".z64" || ext == ".n64" || ext == ".v64") return entry.path();
  }
  return {};
}

}  // namespace

int main() {
  testSyntheticBtZip();
  testSyntheticSequenceAndMask();
  testSyntheticFlatBankAndFx();

  const std::filesystem::path romPath = findBtRom();
  if (romPath.empty()) {
    std::printf("SKIP n64_banjo2: fixture section (set AKSEQ_N64_DIR to folder containing banjo2n64)\n");
    return gFailures == 0 ? 3 : 1;
  }

  std::printf("== [4] real Banjo-Tooie ROM: %s\n", romPath.string().c_str());
  const std::vector<std::uint8_t> rom = readWholeFile(romPath, 64ull * 1024ull * 1024ull);
  check(rom.size() == 32u * 1024u * 1024u, "4: US ROM is 32 MiB");

  const auto table = n64::locateBanjoTooieAssetTable(rom);
  check(table.ok(), "4: FST located" + (table.ok() ? "" : " (" + table.error.detail + ")"));
  if (!table.ok()) return 1;
  checkEq(table->tableOffset, 0x5180, "4: FST at 0x5180");
  checkEq(table->count, 13927, "4: FST has 13,927 entries");
  checkEq(table->activeMusicSlots, 145, "4: 145 active 0x19 music slots");

  const auto btBank = n64::locateBanjoTooieBank(rom, *table);
  check(btBank.ok(), "4: flat bank located" + (btBank.ok() ? "" : " (" + btBank.error.detail + ")"));
  if (btBank.ok()) {
    checkEq(btBank->instruments, 119, "4: 119 instruments");
    checkEq(btBank->sounds, 938, "4: 938 sounds");
    checkEq(btBank->sfxSounds, 695, "4: 695 SFX in inst[0]");
    checkEq(btBank->sampleRate, 22050, "4: 22,050 Hz");
    const auto ctlSpan = std::span<const std::uint8_t>(rom).subspan(btBank->controlOffset, btBank->controlBytes);
    const auto smpSpan = std::span<const std::uint8_t>(rom).subspan(btBank->sampleOffset, btBank->sampleBytes);
    const auto parsed = n64::parseConkerBank(ctlSpan, ctlSpan, smpSpan, n64::ConkerBankPointers::BanjoTooieFlat);
    check(parsed.ok(), "4: flat bank parses");
    if (parsed.ok()) {
      checkEq(parsed->parseErrors, 0, "4: 0 bank parse errors");
      bool allAtBase = true;
      for (const n64::ConkerWaveTable& w : parsed->waves) {
        if (w.payloadOffset != w.sampleOffset || !w.seedLoopState) {
          allAtBase = false;
          break;
        }
      }
      check(allAtBase, "4: all 938 waves use +0 frames and loopState seeding");
      n64::ConkerSoundImportOptions sopt;
      sopt.sound = 695;  // first music sound
      sopt.gateTicks = 48;
      sopt.songLabel = "bt music 695";
      const auto decSnd = n64::importConkerSound(*parsed, smpSpan, sopt);
      check(decSnd.ok() && !decSnd->nativeBank.samples.empty(), "4: music sound 695 decodes");
      if (decSnd.ok() && !decSnd->nativeBank.samples.empty()) {
        float peak = 0.0f;
        for (const std::int16_t s : decSnd->nativeBank.samples[0].pcm) {
          peak = std::max(peak, std::fabs(static_cast<float>(s)));
        }
        check(peak < 32700.0f, "4: decoded music sample is not rail-pegged (peak " + std::to_string(peak) + ")");
      }
    }
  }

  const auto entries = n64::listBanjoTooieMusicEntries(rom, *table);
  check(entries.ok() && entries->size() == 145u, "4: 145 active music entries listed");
  if (entries.ok()) {
    int decodeErrors = 0;
    int div384 = 0;
    int maxProg = 0;
    for (const auto& entry : *entries) {
      const auto inf = n64::inflateBanjoTooieMusic(rom, entry);
      if (!inf.ok()) {
        ++decodeErrors;
        continue;
      }
      const auto dec = n64::decodeConkerSequence(*inf, 100000, n64::ConkerSequenceLayout::BanjoTooie32);
      if (!dec.ok()) {
        ++decodeErrors;
        continue;
      }
      if (dec->division == 384) ++div384;
      for (const auto& trk : dec->tracks) {
        for (const auto& ev : trk.events) {
          if (ev.kind == n64::ConkerEventKind::ProgramChange) {
            maxProg = std::max(maxProg, ev.data1);
          }
        }
      }
    }
    checkEq(decodeErrors, 0, "4: all 145/145 sequences inflate and decode cleanly");
    checkEq(div384, 145, "4: all 145 sequences declare division 384");
    check(maxProg > 0 && maxProg < 119, "4: all program changes inside 1..118 (max " + std::to_string(maxProg) + ")");
  }

  const auto set = n64::buildBanjoTooieSet(rom);
  check(set.ok(), "4: buildBanjoTooieSet succeeds" + (set.ok() ? "" : " (" + set.error.detail + ")"));
  if (set.ok()) {
    checkEq(static_cast<long long>(set->abiHint), static_cast<long long>(n64::MmlAbiId::BanjoTooie),
            "4: set claims MmlAbiId::BanjoTooie");
    const std::size_t seqCount = set->blobCount(n64::N64BlobKind::Sequence);
    checkEq(static_cast<long long>(seqCount), 200, "4: 200 playable Sequence blobs (with variations)");

    int loopExpandErrors = 0;
    for (std::size_t i = 0; i < seqCount; ++i) {
      const auto exp = n64::expandConkerLoops(set->blob(n64::N64BlobKind::Sequence, static_cast<int>(i)), nullptr,
                                              n64::ConkerSequenceLayout::BanjoTooie32);
      if (!exp.ok()) ++loopExpandErrors;
    }
    checkEq(loopExpandErrors, 0, "4: all 200 sequences pass expandConkerLoops");

    const std::vector<std::string> mustImport = {
        "An Evil Plan",
        "Grunty's Lair",
        "Spiral Mountain: Normal",
        "Mayahem Temple: Normal",
        "Cloud Cuckooland: Normal",
        "Isle o' Hags: Normal",
    };
    bool sawVibratoArticulation = false;
    for (const std::string& targetTitle : mustImport) {
      int idx = -1;
      int seen = 0;
      for (const auto& b : set->blobs) {
        if (b.kind != n64::N64BlobKind::Sequence) continue;
        if (b.name == targetTitle) {
          idx = seen;
          break;
        }
        ++seen;
      }
      check(idx >= 0, "4: found '" + targetTitle + "' in set");
      if (idx >= 0) {
        n64::ConkerImportOptions opt;
        opt.family = &n64::kBanjoTooieFamily;
        opt.bankPointers = n64::ConkerBankPointers::BanjoTooieFlat;
        opt.sequenceLayout = n64::ConkerSequenceLayout::BanjoTooie32;
        opt.expandLoops = true;
        opt.sequenceIndex = idx;
        opt.songLabel = targetTitle;
        opt.bank.bankModelName = "banjo-tooie";
        const auto imp = n64::importConkerSequenceSet(*set, opt);
        check(imp.ok() && imp->hasBank && imp->stats.notes > 0 && imp->stats.unresolvedNotes == 0,
              "4: '" + targetTitle + "' imports cleanly with bank and 0 unresolved notes");
        // THE INSTRUMENT'S OWN VIBRATO (docs/246 §246.2): Banjo-Tooie instrument 55 is vibType 0x80,
        // vibRate 247, vibDepth 115, vibDelay 11. The compact bank builder must put the oscillator on the
        // articulation (rate 60/(259-247) Hz, 2*1.0309929847717^115 cents p-p, 11<<14 us) - that is what
        // the hub projection then carries to HubInstrument and the SdspEngine applies per note.
        if (imp.ok()) {
          for (const akseq::play::AkaoArticulation& art : imp->bank.articulations) {
            if (art.instrumentVibratoRateHz <= 0.0) continue;
            sawVibratoArticulation = true;
            std::printf("  vibrato articulation: '%s' rate %.4f Hz, depth %.3f cents p-p, delay %.6f s\n",
                        targetTitle.c_str(), art.instrumentVibratoRateHz, art.instrumentVibratoDepthCents,
                        art.instrumentVibratoDelaySeconds);
            check(std::abs(art.instrumentVibratoRateHz - 5.0) < 1e-9,
                  "4: the vibrato instrument's rate is 60/(259-247) = 5 Hz on the articulation");
            check(std::abs(art.instrumentVibratoDepthCents - 2.0 * std::pow(1.0309929847717, 115.0)) < 1e-6,
                  "4: the vibrato instrument's depth is 2*1.0309929847717^115 cents p-p on the articulation");
            check(std::abs(art.instrumentVibratoDelaySeconds - 11.0 * 0.016384) < 1e-9,
                  "4: the vibrato instrument's delay is vibDelay<<14 us = 0.180224 s on the articulation");
          }
        }
        if (imp.ok() && (targetTitle == "An Evil Plan" || targetTitle == "Cloud Cuckooland: Normal")) {
          bool hasTempoOnTrack0 = false;
          if (!imp->sequence.tracks.empty()) {
            for (const auto& ev : imp->sequence.tracks.front().events) {
              if (ev.category == akseq::codec::akao::Category::Tempo) {
                hasTempoOnTrack0 = true;
                break;
              }
            }
          }
          check(hasTempoOnTrack0, "4: '" + targetTitle + "' preserves note-less conductor track 0 tempo in model");
        }
      }
    }

    check(sawVibratoArticulation,
          "4: at least one imported Banjo-Tooie articulation carries the instrument vibrato");
    const auto sfx = n64::enumerateN64SoundEffects(*set);
    check(sfx.ok() && sfx->rows.size() == 695u, "4: enumerateN64SoundEffects returns 695 rows");
    if (sfx.ok() && sfx->rows.size() > 100u) {
      n64::N64SfxDecodeOptions dopt;
      const auto d0 = n64::decodeN64SoundEffect(*set, sfx->rows[0], dopt);
      const auto d100 = n64::decodeN64SoundEffect(*set, sfx->rows[100], dopt);
      check(d0.ok() && d0->hasBank && d0->stats.notes == 1, "4: SFX #0 decodes cleanly");
      check(d100.ok() && d100->hasBank && d100->stats.notes == 1, "4: SFX #100 decodes cleanly");
    }
  }

  std::printf("\nn64_banjo2: %d check(s), %d failure(s)\n", gChecks, gFailures);
  return gFailures == 0 ? 0 : 1;
}

