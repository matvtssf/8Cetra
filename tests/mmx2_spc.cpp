// Akao Sequencer -- Mega Man X2 (Capcom SNES "V3") reader/bridge/bank gate (docs/237).
//
// Two layers:
//   * a SYNTHETIC V3 image (no game data) that exercises the probe, the decode, the bridge
//     and the bank builder against hand-built bytes — runs everywhere;
//   * the fixture corpus (`MMX2SNES/`, gitignored): all 32 snapshots must decode with zero
//     unknown events — SKIPs (exit 3) when the directory is absent.

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/it/it_write.h"
#include "akseq/codec/snes/mmx2_spc.h"
#include "akseq/codec/snes/akao_snes_v1.h"
#include "akseq/codec/snes/mmx2_to_akao.h"
#include "akseq/driver/import_hub.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/loop_alignment.h"
#include "akseq/play/player.h"
#include "akseq/play/session_build.h"
#include "akseq/play/timeline_expand.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <vector>

#ifndef AKSEQ_MMX2_DIR
#define AKSEQ_MMX2_DIR "MMX2SNES"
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

// ---- the synthetic V3 image -------------------------------------------------
//
// ARAM layout (docs/237 section 237.2):
//   $05A5  the BGM-address anchor with the $0DCF constant embedded
//   $0460  the DSP-init anchor (count 3: MOD $2D, $3D, DIR $5D = $39)
//   $0DC0  padding ($FF), $0DD0 header (tracks 0/1 present)
//   $0DE0  track 0: tempo $0200, program 0, volume $40, duration $80, note, end
//   $0F00  track 1: rest, end
//   $3900  DIR: entry 0 = start $3B00 loop $3B0F
//   $39C8  one instrument row: srcn 0, ADSR FF/E0, gain B8, pitch $0400
//   $3B00  two BRR blocks; the second carries the END flag

constexpr std::size_t kAram = 0x100;
constexpr std::size_t kSpcSize = 0x10180;  // 66,048 snapshot + 128 DSP regs

std::vector<std::uint8_t> buildSyntheticSpc() {
  std::vector<std::uint8_t> spc(kSpcSize, 0);
  const char magic[] = "SNES-SPC700 Sound File Data v0.30";
  std::memcpy(spc.data(), magic, sizeof(magic) - 1);
  spc[0x21] = 0x1A;
  spc[0x22] = 0x1A;
  spc[0x23] = 0x1A;
  spc[0x24] = 0x1E;  // pc low, matches the loader idiom
  spc[0x25] = 0xC3;
  spc[0x26] = 0x16;

  const auto w8 = [&](std::size_t a, std::uint8_t v) { spc[kAram + a] = v; };
  const auto w16 = [&](std::size_t a, std::uint16_t v) {
    spc[kAram + a] = static_cast<std::uint8_t>(v >> 8);
    spc[kAram + a + 1] = static_cast<std::uint8_t>(v & 0xFF);
  };

  // BGM-address anchor at $05A5 (MMX2's exact bytes; the mask's wildcards differ).
  const std::uint8_t bgm[16] = {0x6F, 0x3F, 0xEF, 0x06, 0x8F, 0x0D, 0xA1, 0x8F,
                                0xCF, 0xA0, 0x3F, 0x82, 0x05, 0x8D, 0x00, 0xDD};
  for (int i = 0; i < 16; ++i) w8(0x05A5 + i, bgm[i]);

  // DSP-init anchor at $0460: count 3; reg list $0463 = $2D/$3D/$5D; val list $0466 = 0/0/$39.
  const std::uint8_t dspInit[16] = {0x8D, 0x03, 0xF6, 0x63, 0x04, 0xC5, 0xF2, 0x00,
                                    0xF6, 0x66, 0x04, 0xC5, 0xF3, 0x00, 0xFE, 0xF2};
  for (int i = 0; i < 16; ++i) w8(0x0460 + i, dspInit[i]);
  w8(0x0463, 0x2D);
  w8(0x0464, 0x3D);
  w8(0x0465, 0x5D);
  w8(0x0466, 0x00);
  w8(0x0467, 0x00);
  w8(0x0468, 0x39);

  // Header: track 0 = $0DE0, track 1 = $0F00, track 2 = $0F20 (the spin), the rest absent.
  w16(0x0DD0, 0x0DE0);
  w16(0x0DD2, 0x0F00);
  w16(0x0DD4, 0x0F20);
  for (int t = 3; t < 8; ++t) w16(0x0DD0 + t * 2, 0x0000);

  // Track 0: tempo, program, volume, duration, note, attributes (octave 3), a repeat-until
  // that jumps back to THE NOTE, end. The repeat body plays three times total and the second
  // pass sounds an octave higher ($04's octave field) — both facts the old cover-once reader
  // with its wrong attribute law got wrong.
  {
    std::size_t a = 0x0DE0;
    w8(a, 0x05); w8(a + 1, 0x02); w8(a + 2, 0x00); a += 3;   // tempo $0200 = 156.25 BPM
    w8(a, 0x08); w8(a + 1, 0x00); a += 2;                    // program 0
    w8(a, 0x07); w8(a + 1, 0x40); a += 2;                    // volume $40
    w8(a, 0x06); w8(a + 1, 0x80); a += 2;                    // duration rate $80
    const std::size_t noteAt = a;
    w8(a, 0xFF); ++a;                                        // note keyIndex 31 len 7 (192 ticks)
    w8(a, 0x04); w8(a + 1, 0x03); a += 2;                    // attrs: octave field 3
    w8(a, 0x0E); w8(a + 1, 0x02);                            // repeat-until 1, times 2 ...
    w8(a + 2, static_cast<std::uint8_t>(noteAt >> 8));
    w8(a + 3, static_cast<std::uint8_t>(noteAt & 0xFF));
    a += 4;
    w8(a, 0x17); ++a;                                        // end
  }
  // Track 1: the `$1E` nop (the dispatcher reads ONE operand byte) then end. The old reader
  // consumed none, so the operand byte decoded as a note.
  w8(0x0F00, 0x1E);
  w8(0x0F01, 0x77);
  w8(0x0F02, 0x17);
  // Track 2: THE SPIN — two repeat-until 1 commands share a slot and re-arm each other
  // forever (the Dust Devil / Base of Operations pattern). The decode must terminate and
  // report the truncation.
  {
    std::size_t a = 0x0F20;
    const std::size_t noteAt = a;
    w8(a, 0xFF); ++a;                                        // note, 192 ticks
    w8(a, 0x0E); w8(a + 1, 0x01);                            // repeat-until 1, times 1
    w8(a + 2, static_cast<std::uint8_t>(noteAt >> 8));
    w8(a + 3, static_cast<std::uint8_t>(noteAt & 0xFF));
    a += 4;
    w8(a, 0x0E); w8(a + 1, 0x03);                            // repeat-until 1 again, times 3
    w8(a + 2, static_cast<std::uint8_t>(noteAt >> 8));
    w8(a + 3, static_cast<std::uint8_t>(noteAt & 0xFF));
    a += 4;
    w8(a, 0x17); ++a;                                        // end (never reached)
  }

  // DIR page $39: entry 0 -> start $3B00, loop $3B09 (one BRR block later; the join must be a
  // multiple of 9 or the decode breaks the instrument scan — the corpus rows all are).
  // DIR ENTRIES ARE LITTLE-ENDIAN (lo, hi), unlike the sequence's BE track pointers.
  w8(0x3900, 0x00); w8(0x3901, 0x3B);  // start $3B00
  w8(0x3902, 0x09); w8(0x3903, 0x3B);  // loop  $3B09

  // Instrument table at $39C8: one row; then a TERMINATOR row that is NOT blank (the 0/FF
  // blank-slot rule would skip it) and whose DIR entry is empty, which ends the scan exactly
  // as the corpus's row 42 breaks against its own sample bytes; then $FF padding.
  w8(0x39C8, 0x00);  // srcn 0
  w8(0x39C9, 0xFF);  // adsr1
  w8(0x39CA, 0xE0);  // adsr2
  w8(0x39CB, 0xB8);  // gain
  w16(0x39CC, 0x0400);  // pitch
  w8(0x39CE, 0x20);  // terminator: non-blank row, DIR entry 32 is empty -> scan ends
  w8(0x39CF, 0x80);
  w8(0x39D0, 0xE0);
  w8(0x39D1, 0xB8);
  w16(0x39D2, 0x0400);

  // BRR at $3B00: four blocks of 9 bytes (64 samples); the last header carries END (bit 0).
  for (int b = 0; b < 4; ++b) {
    w8(0x3B00 + b * 9, b == 3 ? 0x01 : 0x00);  // header: shift 0, filter 0, END on block 4
    for (int k = 0; k < 8; ++k) {
      w8(0x3B01 + b * 9 + k, static_cast<std::uint8_t>((b * 8 + k) << 4));
    }
  }

  // DSP regs: DIR $39.
  spc[0x10100 + 0x5D] = 0x39;
  return spc;
}

bool testSynthetic() {
  using namespace akseq;
  const std::vector<std::uint8_t> spc = buildSyntheticSpc();

  const auto decoded = codec::snes::decodeMmx2Spc(spc);
  if (!decoded.ok()) {
    std::printf("FAIL: synthetic decode refused: %s\n", decoded.error.detail.c_str());
    ++g_failures;
    return false;
  }
  const codec::snes::Mmx2Song& song = decoded.value;
  expect(song.sequence.driver == codec::akao::SourceDriver::CapcomSnes, "driver is CapcomSnes");
  expect(song.probe.isMmx2, "probe recognised the synthetic driver");
  expect(song.probe.dirPage == 0x39, "DIR page $39");
  std::size_t validInstruments = 0;
  for (const auto& ins : song.instruments) {
    if (ins.valid) ++validInstruments;
  }
  expect(validInstruments == 1, "one valid instrument row (the other 47 slots keep their program rows)");
  expect(song.instruments[0].pitch == 0x0400, "instrument pitch $0400");
  expect(song.sequence.tracks.size() == 8, "eight track rows");
  // 4 prologue events + 3 passes of (note, attrs, repeat-command) + end = 14. The body
  // spans from the note through the repeat command, so every pass carries all three.
  expect(song.sequence.tracks[0].events.size() == 14,
         "track 0: 3 repeat passes of (note+attrs+command) over the 4-event prologue + end");
  expect(song.sequence.tracks[1].events.size() == 2, "track 1 has nop+end");

  // THE NOTE LAW, from the driver's own bytes (the loader leaves the attribute word at 0,
  // so the default octave field is 0). The live DSP registers prove the sounding key is
  // keyIndex, not keyIndex-1 (docs/237 §237.10d, the Title tick-24 pin):
  // key = keyIndex + kKeyOffset[attrs & $0F] + transposes. The old reader defaulted
  // octave 4 (key 78) — 48 semitones off the driver — and then subtracted one more.
  std::size_t track0Notes = 0;
  std::vector<int> track0Keys;
  for (const auto& ev : song.sequence.tracks[0].events) {
    if (ev.category != codec::akao::Category::Note) continue;
    ++track0Notes;
    track0Keys.push_back(ev.key);
    expect(ev.duration == 192, "note length = 192 ticks");
    expect(ev.raw[0] == 0x80, "raw carries durationRate");
    expect(ev.raw[1] == 0, "raw carries slurred=0");
    expect(ev.velocity == 127, "velocity fixed at 127");
  }
  expect(track0Notes == 3, "THE REPEAT UNFOLDS: the body plays 3 times (old: 1)");
  expect(track0Keys.size() == 3 && track0Keys[0] == 31,
         "note key = 31 + octave field 0 = 31 (the live-register law)");
  expect(track0Keys.size() == 3 && track0Keys[1] == 67 && track0Keys[2] == 67,
         "THE $04 ATTRS LAW: octave field 3 raises the repeat passes to 67 "
         "(the old law read $03 as oct-up/triplet/slur and baked nothing)");
  expect(song.sequence.tracks[0].endTick == 576, "track 0 endTick = 3 * 192");
  // Track 1: the $1E operand is consumed — no bogus note.
  for (const auto& ev : song.sequence.tracks[1].events) {
    expect(ev.category != codec::akao::Category::Note,
           "$1E consumes its operand byte (the old reader decoded $77 as a note)");
  }
  // Track 2: the spin terminates and is reported (the state-cycle guard, not the old
  // cover-once rule, is what bounds it — the old reader gave 1 note and no report).
  std::size_t track2Notes = 0;
  for (const auto& ev : song.sequence.tracks[2].events) {
    if (ev.category == codec::akao::Category::Note) ++track2Notes;
  }
  expect(track2Notes >= 1, "the spin's first pass decodes");
  bool spinReported = false;
  for (const std::string& line : song.report) {
    if (line.find("state repeats") != std::string::npos) spinReported = true;
  }
  expect(spinReported, "the spin truncation is named in the decode's report");

  // Head tempo: $0200 -> 156.25 BPM.
  expect(std::abs(song.headBpm - 156.25) < 0.01, "head BPM = 156.25");

  // THE BRIDGE.
  codec::snes::Mmx2TargetOptions options;
  options.programMap = {0};
  options.headTempoPeriod = codec::snes::mmx2TempoPeriodFor(0x0200);
  const codec::snes::Mmx2TargetSong bridged = codec::snes::mmx2ToAkao(song.sequence, options);
  expect(bridged.sequence.driver == codec::akao::SourceDriver::Akao, "bridge emits Akao driver");
  bool sawTempo = false;
  bool sawProgram = false;
  bool sawVolume = false;
  for (const auto& ev : bridged.sequence.tracks[0].events) {
    if (ev.opcode == 0xE8 && ev.category == codec::akao::Category::Tempo) sawTempo = true;
    if (ev.opcode == 0xA1) sawProgram = true;
    if (ev.opcode == 0xA3) sawVolume = true;
  }
  expect(sawTempo, "bridge emitted the 0xE8 head tempo");
  expect(sawProgram, "bridge emitted 0xA1 program");
  expect(sawVolume, "bridge emitted 0xA3 volume");
  // Volume $40 through the 17-point curve: index 8, frac $1F -> 0x66 + ((0x73-0x66)*$1F >> 8) = 103.
  for (const auto& ev : bridged.sequence.tracks[0].events) {
    if (ev.opcode == 0xA3) expect(ev.operand == 103, "volume scalar through the curve = 103");
  }

  // THE PLAYBACK CHAIN'S OWN SHAPE (the owner's "plays one chord and loops it"): the engine plans
  // from the BRIDGED document through buildSessionPlan, so the plan's length must cover the song.
  // The synthetic song is one note, so this only checks the chain runs; the corpus block below
  // measures the real Title Screen.
  {
    play::SessionPlanRequest planRequest;
    planRequest.document = &bridged.sequence;
    planRequest.sourceDriverId = "mmx2";
    const play::SessionPlan planned = play::buildSessionPlan(planRequest);
    if (!planned.refusal.empty()) {
      std::printf("plan refusal: %s\n", planned.refusal.c_str());
      ++g_failures;
    } else {
      std::printf("synthetic plan: tracks=%zu lengthTicks=%d\n", planned.plan.tracks.size(),
                  planned.plan.lengthTicks);
      expect(planned.plan.lengthTicks >= 192, "the synthetic plan covers the 192-tick note");
    }
  }

  // THE BANK.
  std::vector<std::int32_t> bankMap;
  std::string detail;
  const auto bank = play::buildMmx2SpcBankForImport(spc, song, &bankMap, &detail);
  if (bank == nullptr) {
    std::printf("bank detail: %s\n", detail.c_str());
  }
  expect(bank != nullptr, "bank builder produced a bank");
  if (bank != nullptr) {
    expect(bank->articulations.size() == 1, "bank has the one instrument row");
    expect(!bankMap.empty() && bankMap[0] == 0, "program 0 -> articulation 0");
    expect(bank->articulations[0].sourceDirSlot == 0, "DIR-slot join names srcn 0");
    expect(bank->articulations[0].driverReferenceKey == 96, "pitch reference key 96");
  }
  return true;
}

bool testRefusals() {
  using namespace akseq;
  std::vector<std::uint8_t> spc = buildSyntheticSpc();
  // Corrupt the anchor constant: the probe must refuse by name.
  spc[kAram + 0x05AA] ^= 0xFF;
  const auto refused = codec::snes::decodeMmx2Spc(spc);
  expect(!refused.ok(), "decode refuses a non-MMX2 V3 anchor");
  // Truncated container.
  const auto truncated = codec::snes::decodeMmx2Spc(std::span<const std::uint8_t>(spc).first(0x8000));
  expect(!truncated.ok(), "decode refuses a truncated snapshot");
  return true;
}

bool testCorpus() {
  using namespace akseq;
  const fs::path dir = AKSEQ_MMX2_DIR;
  if (!fs::exists(dir)) {
    std::printf("SKIP: MMX2SNES/ fixtures absent\n");
    return false;
  }
  std::vector<fs::path> spcs;
  for (const auto& entry : fs::directory_iterator(dir)) {
    if (entry.path().extension() == ".spc") spcs.push_back(entry.path());
  }
  std::sort(spcs.begin(), spcs.end());
  if (spcs.size() < 32) {
    std::printf("SKIP: expected >=32 MMX2 snapshots, found %zu\n", spcs.size());
    return false;
  }
  auto readFile = [](const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(in), {});
  };
  std::size_t decodedOk = 0;
  std::size_t unknownEvents = 0;
  std::size_t totalNotes = 0;
  for (const auto& p : spcs) {
    const std::vector<std::uint8_t> bytes = readFile(p);
    // THE SHELL'S PARSE PATH, not just the codec's: openSpcBytes hands loadSpc()'s SpcFile views
    // to probeMmx2Spc, so the gate must prove THAT route recognises every dump too. (The first
    // --spc run fell through to a generic reader; this check is how the routing bug gets caught
    // without an app launch.)
    const auto loaded = codec::snes::loadSpc(bytes);
    expect(loaded.ok(), "loadSpc accepts the snapshot");
    if (loaded.ok()) {
      const codec::snes::Mmx2Probe viaShell =
          codec::snes::probeMmx2Spc(loaded.value.aram, loaded.value.dsp);
      if (!viaShell.isMmx2) {
        std::printf("FAIL: %s: shell-route probe did not recognise the driver (%s)\n",
                    p.filename().string().c_str(), viaShell.reason.c_str());
        ++g_failures;
      }
    }
    const auto decoded = codec::snes::decodeMmx2Spc(bytes);
    if (!decoded.ok()) {
      std::printf("FAIL: %s refused: %s\n", p.filename().string().c_str(),
                  decoded.error.detail.c_str());
      ++g_failures;
      continue;
    }
    ++decodedOk;
    {
      int tremoloEvents = 0;
      for (const auto& tr : decoded.value.sequence.tracks) {
        for (const auto& ev : tr.events) {
          if (std::string(ev.mnemonic) == "Lfo" && ev.raw[0] == 1) ++tremoloEvents;
        }
      }
      if (tremoloEvents > 0) {
        std::printf("tremolo events: %s = %d\n", p.filename().string().c_str(), tremoloEvents);
        std::vector<std::int32_t> tremMap;
        std::string tremDetail;
        const auto tremBank = play::buildMmx2SpcBankForImport(bytes, decoded.value, &tremMap, &tremDetail);
        play::SessionPlanRequest tremRequest;
        tremRequest.document = &decoded.value.sequence;
        tremRequest.sourceDriverId = "mmx2";
        tremRequest.bank = tremBank.get();
        const play::SessionPlan tremPlan = play::buildSessionPlan(tremRequest);
        std::size_t tremLanes = 0;
        double tremDepth = 0.0;
        for (const auto& tr : tremPlan.plan.tracks) {
          tremLanes += tr.tremolos.size();
          for (const auto& trem : tr.tremolos) tremDepth = std::max(tremDepth, trem.depthDb);
        }
        std::printf("tremolo plan: %s -> %zu lane(s), max depth %.1f dB\n",
                    p.filename().string().c_str(), tremLanes, tremDepth);
        expect(tremLanes > 0, "the $1A type 1 tremolo reaches the plan");
      }
    }
    // ROUTE GROUND TRUTH: the app's --spc report once showed 24 tracks / 47 bank rows where the
    // format has 8 and 42. Print the decode's own shapes for the file the app opened, so a
    // divergence between the gate and the app is visible instead of inferred. The bridge + plan
    // measurements are the owner's "plays one chord and loops it" diagnostic: the engine plans
    // from the BRIDGED document, so whichever stage truncates names itself.
    if (p.filename().string().find("03 Title") != std::string::npos) {
      std::size_t noteCount = 0;
      std::int32_t landedMaxTick = 0;
      for (const auto& tr : decoded.value.sequence.tracks) {
        for (const auto& ev : tr.events) {
          if (ev.category == codec::akao::Category::Note) ++noteCount;
          landedMaxTick = std::max(landedMaxTick, ev.tick);
        }
      }
      for (int i = 40; i < 47 && static_cast<std::size_t>(i) < decoded.value.instruments.size(); ++i) {
        const auto& ins = decoded.value.instruments[static_cast<std::size_t>(i)];
        const std::size_t rawAt = 0x39C8u + static_cast<std::size_t>(i) * 6u;
        std::printf("title ins %d valid=%d srcn=%u raw=%02X%02X%02X%02X%02X%02X\n", i,
                    ins.valid ? 1 : 0, static_cast<unsigned>(ins.srcn), loaded.value.aram[rawAt],
                    loaded.value.aram[rawAt + 1], loaded.value.aram[rawAt + 2],
                    loaded.value.aram[rawAt + 3], loaded.value.aram[rawAt + 4],
                    loaded.value.aram[rawAt + 5]);
      }
      expect(decoded.value.sequence.snesEcho.routingMask == 0xFF,
             "music echo routes every voice (the snapshot EON is the boot zero)");
      expect(decoded.value.sequence.snesEcho.volume >= 88,
             "music echo has a return level (the snapshot EVOL is zero)");
      expect(decoded.value.sequence.snesEcho.volumeSplit &&
                 decoded.value.sequence.snesEcho.volumeLeft == -80 &&
                 decoded.value.sequence.snesEcho.volumeRight == 80,
             "music echo keeps EVOL L $B0 inverted and EVOL R $50 normal");
      std::printf("title-screen decode: tracks=%zu instruments=%zu notes=%zu maxTick=%d loopTick=%d\n",
                  decoded.value.sequence.tracks.size(), decoded.value.instruments.size(),
                  noteCount, landedMaxTick, decoded.value.loopStartTick);

      codec::snes::Mmx2TargetOptions bridgeOptions;
      bridgeOptions.programMap.clear();
      bridgeOptions.programMap.assign(decoded.value.instruments.size(), -1);
      bridgeOptions.headTempoPeriod =
          codec::snes::mmx2TempoPeriodFor(static_cast<std::uint16_t>(
              (decoded.value.headTempoFieldHi << 8) | decoded.value.headTempoFieldLo));
      const codec::snes::Mmx2TargetSong bridged =
          codec::snes::mmx2ToAkao(decoded.value.sequence, bridgeOptions);
      std::size_t bridgedNotes = 0;
      std::int32_t bridgedMaxTick = 0;
      for (const auto& tr : bridged.sequence.tracks) {
        for (const auto& ev : tr.events) {
          if (ev.category == codec::akao::Category::Note) ++bridgedNotes;
          bridgedMaxTick = std::max(bridgedMaxTick, ev.tick);
        }
      }
      std::printf("title-screen bridge: tracks=%zu notes=%zu maxTick=%d\n",
                  bridged.sequence.tracks.size(), bridgedNotes, bridgedMaxTick);

      // THE APP'S ENGINE ROUTE: buildSdspEngine plans from the LANDED source-byte document (the
      // bridge copy feeds only the PSX-fallback path), so the plan request must take the LANDED
      // sequence — a plan from the landed model is what the user actually hears.
      play::SessionPlanRequest planRequest;
      planRequest.document = &decoded.value.sequence;
      planRequest.sourceDriverId = "mmx2";
      // The bank the plan resolves its programs against: the same builder the app uses.
      std::vector<std::int32_t> titleBankMap;
      std::string titleBankDetail;
      const auto titleBank =
          play::buildMmx2SpcBankForImport(bytes, decoded.value, &titleBankMap, &titleBankDetail);
      planRequest.bank = titleBank.get();
      const play::SessionPlan planned = play::buildSessionPlan(planRequest);
      if (!planned.refusal.empty()) {
        std::printf("title-screen plan REFUSED: %s\n", planned.refusal.c_str());
        ++g_failures;
      } else {
        std::size_t planNotes = 0;
        for (const auto& t : planned.plan.tracks) planNotes += t.notes.size();
        std::printf("title-screen plan (landed): tracks=%zu notes=%zu lengthTicks=%d loop=%d..%d\n",
                    planned.plan.tracks.size(), planNotes, planned.plan.lengthTicks,
                    planned.plan.loop.startTick, planned.plan.loop.endTick);
        // THE TITLE PROGRAM -> ROW -> DIR SLOT MAP, for the owner's "tone instead of SC 2E".
        std::map<int, int> titlePrograms;
        for (const auto& t : planned.plan.tracks) {
          for (const auto& n : t.notes) ++titlePrograms[n.program];
        }
        for (std::size_t ti = 0; ti < planned.plan.tracks.size(); ++ti) {
          int p46 = 0;
          for (const auto& n : planned.plan.tracks[ti].notes) {
            if (n.program == 46) ++p46;
          }
          if (p46 > 0) std::printf("program 46 on plan track %zu: %d notes\n", ti, p46);
        }
        for (const auto& [program, count] : titlePrograms) {
          const int row = program >= 0 && static_cast<std::size_t>(program) < titleBankMap.size()
                              ? titleBankMap[static_cast<std::size_t>(program)] : -1;
          const int slot = row >= 0 && static_cast<std::size_t>(row) < titleBank->articulations.size()
                               ? static_cast<int>(titleBank->articulations[static_cast<std::size_t>(row)].sourceDirSlot)
                               : -1;
          std::printf("title program %d: notes=%d row=%d dirSlot=%d\n", program, count, row, slot);
          if (program == 46) {
            expect(slot == 0x2E, "Title program 46 resolves to SC 2E (synth strings, not SC 2F)");
          }
        }
        // THE OWNER'S DEFECT AS A PIN: the plan must span the song and carry its notes. It once
        // held one measure (192 ticks at 170 BPM = the 1.41 s chord the user heard looping)
        // because the decoder left every event at tick 0.
        expect(planned.plan.lengthTicks >= landedMaxTick / 2,
               "the plan spans the song, not its first measure");
        expect(planNotes >= noteCount / 2,
               "the plan carries the decoded notes, not just the first chord");
        expect(planned.plan.loop.endTick == 0,
               "a song with no loop point plans no loop (Title Screen has none)");
        // THE PITCH LAW AS A PIN (docs/237 §237.10b): the driver's measured register law puts
        // the register's unity at rootKey = 192 - 12*log2(pitchScale), so the plan's sounding
        // root for every row must land on it. The old model (VGMTrans's MMX1 transplant against
        // unity 96) is off by ~1 semitone on a $0400 row and up to 23 on the over-rate cymbal
        // rows - which is the owner's "cymbal an octave too high" / "notes off pitch".
        if (titleBank != nullptr) {
          // THE CYMBAL ROW IS THE OCTAVE PIN, BACK ON THE FORMULA. The Title voice 1 P=$1090 was
          // from a STOPPED voice (prog cell 0) and is stale; a corpus audit against every snapshot's
          // live PITCH registers shows root 81 is 3-4 octaves flat on the other songs' keys, while
          // the formula root 45.85 clamps to $3FD0 and matches the live clamped registers. The
          // Title key-82 spectrum difference is sample/loop content, not the root.
          static const double kMmx2RootConst =
              192.0 + 1.0 - 12.0 * std::log2(2143.0 / 2048.0);
          const double cymbalDriverSt = 96.0 - (kMmx2RootConst - 12.0 * std::log2(0x1210));
          double bestDelta = 1e9;
          double cymbalRoot = 0.0;
          bool cymbalFixed = false;
          for (const auto& art : titleBank->articulations) {
            const double delta = std::abs(art.driverPitchSemitones - cymbalDriverSt);
            if (delta < bestDelta) {
              bestDelta = delta;
              cymbalRoot = static_cast<double>(art.unityKey) +
                           play::rateTuningShift(static_cast<double>(art.storedRateHz)).semitones;
              cymbalFixed = art.fixedPitch;
            }
          }
          std::printf("cymbal row: stated driverSt=%.2f (found within %.2f), landedRoot=%.1f\n",
                      cymbalDriverSt, bestDelta, cymbalRoot);
          expect(bestDelta < 0.5, "the $1210 cymbal row is in the bank with the measured driver offset");
          expect(cymbalRoot > 44.0 && cymbalRoot < 48.0,
                 "the cymbal row lands on the measured hardware pitch law (192.215 - 12*log2(pitch))");
          expect(!cymbalFixed,
                 "the cymbal row uses linear tracking + 14-bit VxPITCH wraparound (no fixedPitch override)");
        }
        // THE SLUR GLIDE AS A PIN: Title Screen's continuations must produce pitch slides (the
        // corpus carries 2037 of them); the engine's slide lane consumes them.
        std::size_t glideCount = 0;
        for (const auto& t : planned.plan.tracks) glideCount += t.slides.size();
        // Diagnostic: what release-rate values does the song carry? (0x1D ReleaseRate)
        int releaseEvents = 0;
        for (const auto& t : decoded.value.sequence.tracks) {
          for (const auto& ev : t.events) {
            if (std::string(ev.mnemonic) == "ReleaseRate") ++releaseEvents;
          }
        }
        std::printf("title-screen release-rate events: %d\n", releaseEvents);
        if (decoded.value.sequence.tracks.size() > 6) {
          for (const auto& ev : decoded.value.sequence.tracks[6].events) {
            if (std::string(ev.mnemonic) == "ReleaseRate") {
              std::printf("track6 release rate: tick=%d operand=%d\n", ev.tick, ev.operand);
            }
          }
        }
        if (planned.plan.tracks.size() > 4) {
          const auto& t4 = planned.plan.tracks[4];
          std::printf("track 4 plan: notes=%zu slides=%zu\n", t4.notes.size(), t4.slides.size());
          for (std::size_t i = 0; i < t4.notes.size() && i < 12; ++i) {
            std::printf("  plan note %zu start=%d pitch=%.2f dur=%d\n", i, t4.notes[i].startTick,
                        t4.notes[i].pitch, t4.notes[i].durationTicks);
          }
          expect(t4.slides.size() > 0, "channel 4's slur run glides instead of one held note");
          if (planned.plan.tracks.size() > 2 && !planned.plan.tracks[2].notes.empty()) {
            const double bassPitch = planned.plan.tracks[2].notes.front().pitch;
            std::printf("track 2 first plan pitch: %.2f\n", bassPitch);
            expect(std::abs(bassPitch - 35.0) < 0.02,
                   "Title track 2 bass receives Track 0's +1 GlobalTranspose (key 35) with 0 middle-range stretch");
          }
          for (std::size_t i = 0; i < t4.slides.size() && i < 8; ++i) {
            std::printf("  plan slide %zu start=%d len=%d end=%.2f\n", i, t4.slides[i].tick,
                        t4.slides[i].durationTicks, t4.slides[i].endPitch);
          }
        }
        if (decoded.value.sequence.tracks.size() > 4) {
          std::printf("track 4 events (first 40 note/slur/portamento):\n");
          int shown = 0;
          for (const auto& ev : decoded.value.sequence.tracks[4].events) {
            const std::string mn(ev.mnemonic);
            if (!(ev.category == codec::akao::Category::Note || mn == "SlurToggle" ||
                  mn == "PortamentoTime" || mn == "Tie")) continue;
            std::printf("  tick=%d %s key=%d dur=%d raw=%02X/%02X/%02X op=%02X\n",
                        ev.tick, ev.mnemonic, ev.key, ev.duration, ev.raw[0], ev.raw[1],
                        ev.raw[2], ev.opcode);
            if (++shown >= 40) break;
          }
        }
        int lfoEvents = 0;
        for (const auto& t : decoded.value.sequence.tracks) {
          for (const auto& ev : t.events) {
            if (std::string(ev.mnemonic) == "Lfo") ++lfoEvents;
          }
        }
        std::printf("title-screen lfo events: %d\n", lfoEvents);
        double vibDepthCents = 0.0;
        double vibRateHz = 0.0;
        for (const auto& t : planned.plan.tracks) {
          for (const auto& vib : t.vibratos) {
            if (vib.depthCents > vibDepthCents) {
              vibDepthCents = vib.depthCents;
              vibRateHz = vib.rateHz;
            }
          }
        }
        std::printf("title-screen vibrato: depth=%.1f cents rate=%.2f Hz\n", vibDepthCents, vibRateHz);
        expect(vibDepthCents > 0.0, "Title's $1A vibrato reaches the plan");
        expect(vibRateHz > 5.5 && vibRateHz < 6.8,
               "the Capcom LFO rate is in the 62.5 Hz alternate-tick law (rate 100 -> 6.10 Hz)");
        double maxRelease = 0.0;
        for (const auto& t : planned.plan.tracks) {
          for (const auto& lane : t.envelopes) maxRelease = std::max(maxRelease, lane.releaseSeconds);
        }
        double minRelease = 1.0e9;
        int minTrack = -1;
        std::int32_t minTick = -1;
        for (const auto& t : planned.plan.tracks) {
          for (const auto& lane : t.envelopes) {
            if (lane.releaseSeconds < minRelease) {
              minRelease = lane.releaseSeconds;
              minTrack = t.id;
              minTick = lane.tick;
            }
          }
        }
        std::printf("min release lane: track=%d tick=%d\n", minTrack, minTick);
        std::printf("title-screen max envelope release: %.3f s, min %.3f s\n", maxRelease, minRelease);
        expect(minRelease > 0.02, "every Capcom lane has a GAIN release (no 8 ms ADSR note-off)");
        expect(maxRelease > 0.2, "the driver's $1D release reaches the envelope lanes");
        std::printf("title-screen plan: %zu glide(s)\n", glideCount);
        expect(glideCount > 0, "Title Screen's slur continuations produce pitch slides");
        // THE AUDIO PIN: the plan + the projected bank must actually SOUND through the engine
        // (the owner's report was about what they hear). Build the session engine from the same
        // snapshot + bank the app does, render two seconds and require a non-silent peak.
        if (loaded.ok() && titleBank != nullptr) {
          play::SdspSessionRequest sessionRequest;
          sessionRequest.plan = planRequest;
          sessionRequest.material.aram.assign(loaded.value.aram.begin(), loaded.value.aram.end());
          sessionRequest.material.directoryPage = decoded.value.probe.dirPage;
          sessionRequest.material.dspRegisters.assign(loaded.value.dsp.begin(),
                                                      loaded.value.dsp.end());
          sessionRequest.sampleRate = 44100.0;
          sessionRequest.targetDriverId = "mmx2";
          const play::SdspSessionBuild session = play::buildSdspSession(sessionRequest);
          if (session.renderer == nullptr) {
            std::printf("title-screen engine refused: %s\n", session.refusal.c_str());
            expect(false, "the engine builds for the Title Screen session");
          } else {
            std::string renderError;
            if (!session.renderer->configureFromPlan(session.plan, &renderError)) {
              std::printf("title-screen render refused: %s\n", renderError.c_str());
              expect(false, "the engine configures for the Title Screen plan");
            } else {
              constexpr std::size_t kFrames = 44100 * 2;
              std::vector<float> left(kFrames, 0.0f);
              std::vector<float> right(kFrames, 0.0f);
              session.renderer->render(left.data(), right.data(), kFrames);
              float peak = 0.0f;
              double energy = 0.0;
              for (std::size_t i = 0; i < kFrames; ++i) {
                peak = std::max(peak, std::max(std::abs(left[i]), std::abs(right[i])));
                energy += static_cast<double>(left[i]) * left[i];
              }
              const double rms = std::sqrt(energy / static_cast<double>(kFrames));
              std::printf("title-screen audio: peak=%.4f rms=%.5f notesWithSample=%zu\n", peak,
                          rms, session.planNotesWithSample);
              expect(session.planNotesWithSample > 0,
                     "the plan's notes resolve to bank samples (not silent placeholders)");
              expect(peak > 0.01f, "the Title Screen plan renders audible audio (not silence)");
            }
          }
        }
      }
    }
    // THE UNFOLD RECEIPT on a LOOPING song (the owner's "sequence data is very bad"):
    // Weather Wizard unfolds to ~1030 notes (the cover-once reader produced 780) and the
    // song's backward goto marks the hub loop. Both pins fail on the old reader.
    if (p.filename().string().find("08 Weather") != std::string::npos) {
      std::size_t noteCount = 0;
      for (const auto& tr : decoded.value.sequence.tracks) {
        for (const auto& ev : tr.events) {
          if (ev.category == codec::akao::Category::Note) ++noteCount;
        }
      }
      std::printf("weather-wizard decode: notes=%zu loop=%d..%d\n", noteCount,
                  decoded.value.loopStartTick, decoded.value.loopEndTick);
      for (const std::string& line : decoded.value.report) {
        std::printf("  report: %s\n", line.c_str());
      }
      expect(noteCount >= 950 && noteCount <= 1100,
             "Weather Wizard: the repeat bodies unfold (old cover-once count: 780)");
      expect(decoded.value.loopStartTick >= 0,
             "Weather Wizard: the song's loop point is marked");
      for (const auto& tr : decoded.value.sequence.tracks) {
        const bool carriesNotes = std::any_of(tr.events.begin(), tr.events.end(),
                                              [](const auto& ev) {
                                                return ev.category ==
                                                       codec::akao::Category::Note;
                                              });
        expect(tr.endTick > 0 || !carriesNotes,
               "Weather Wizard: every note-carrying track carries an endTick");
      }
    }
    // THE TWO PATHOLOGICAL SONGS terminate (they once hung the reference decoder; the
    // product reader must always terminate and report the truncation).
    if (p.filename().string().find("15 Dust Devil") != std::string::npos ||
        p.filename().string().find("21 Base of Operations") != std::string::npos) {
      bool spinReported = false;
      for (const std::string& line : decoded.value.report) {
        if (line.find("state repeats") != std::string::npos) spinReported = true;
      }
      expect(spinReported,
             (p.filename().string() + ": the shared-slot spin is bounded and named").c_str());
    }
    for (const auto& tr : decoded.value.sequence.tracks) {
      for (const auto& ev : tr.events) {
        if (ev.category == codec::akao::Category::Unknown) ++unknownEvents;
        if (ev.category == codec::akao::Category::Note) ++totalNotes;
      }
    }
  }
  expect(decodedOk == spcs.size(), "every snapshot decodes (S-IN-14: or fails by name)");
  expect(unknownEvents == 0, "zero unknown events corpus-wide (the census criterion)");
  expect(totalNotes > 10000, "corpus note count in the census range");
  std::printf("corpus: %zu/%zu decoded, notes=%zu unknown=%zu\n", decodedOk, spcs.size(),
              totalNotes, unknownEvents);
  return true;
}

// THE ROM ROUTE (docs/237 §237.8): the cartridge's song list and its packed sample bank.
//
// The owner's report was "ROM is not loading music files like other inputs". The listing comes
// from the reader's own scanner (every block's track 0 points at $0DE0), and a song opens by
// synthesising the snapshot `buildMmx2RomSongSpc` makes: the block at $0DC0 plus the located
// bank at the .spc geometry. This pin asserts the found bank offsets (the measured USA image:
// DIR 0x4A7C7, rows 0x4A873, BRR 0x4A973), the listing size and a full decode through the
// synthesised image. It is skipped when the gitignored ROM fixture is absent.
bool testRom() {
  using namespace akseq;
  const fs::path romPath = fs::path(AKSEQ_MMX2_DIR) / "Mega Man X2 (USA).sfc";
  if (!fs::exists(romPath)) {
    std::printf("SKIP: ROM fixture absent\n");
    return false;
  }
  std::ifstream in(romPath, std::ios::binary);
  const std::vector<std::uint8_t> rom(std::istreambuf_iterator<char>(in), {});
  const auto bank = codec::snes::locateMmx2RomBank(rom);
  expect(bank.found, "the ROM's packed bank is located");
  if (bank.found) {
    std::printf("rom bank: dir=0x%X rows=0x%X brr=0x%X bytes=%u\n", bank.dirRomOffset,
                bank.instrRomOffset, bank.brrRomOffset, bank.brrBytes);
    expect(bank.dirRomOffset == 0x4A7C7u, "the DIR window is at the measured offset");
    expect(bank.instrRomOffset == 0x4A873u, "the instrument rows are at the measured offset");
    expect(bank.brrRomOffset == 0x4A973u, "the BRR data is at the measured offset");
  }
  const auto songs = codec::snes::scanMmx2RomSongs(rom);
  expect(songs.ok(), "the cartridge's song blocks are listed");
  if (songs.ok()) {
    std::printf("rom songs: %zu block(s)\n", songs.value.size());
    // THE CARTRIDGE'S OWN COUNT: 32 snapshot entries, but two of them share one header
    // (14 Sinister Gleam / 20 Mentor's Gift) and a block must present at least 3 voices, which
    // leaves 30 distinct music blocks. One block per song the user can pick.
    expect(songs.value.size() >= 30, "the music blocks are listed (30 distinct blocks)");
    // The music blocks live in $8A/$8B; the $89 range carries the driver's constant blob and the
    // SFX cluster's pointer table (not yet decoded — see docs/237 §237.8).
    std::size_t music = 0;
    for (const auto& row : songs.value) {
      if (row.fileOffset >= 0x50000u) ++music;
    }
    expect(music >= 30, "the music blocks are listed");
    // A music block opens through the synthesised snapshot.
    if (!songs.value.empty()) {
      std::size_t picked = 0;
      for (std::size_t i = 0; i < songs.value.size(); ++i) {
        if (songs.value[i].fileOffset >= 0x50000u) {
          picked = i;
          break;
        }
      }
      const auto image = codec::snes::buildMmx2RomSongSpc(rom, songs.value[picked].fileOffset);
      expect(image.ok(), "the ROM song's snapshot is synthesised");
      if (image.ok()) {
        const auto decoded = codec::snes::decodeMmx2Spc(image.value);
        if (!decoded.ok()) {
          std::printf("rom snapshot refused: %s\n", decoded.error.detail.c_str());
        }
        expect(decoded.ok(), "the synthesised ROM snapshot decodes");
        if (decoded.ok()) {
          std::size_t notes = 0;
          for (const auto& tr : decoded.value.sequence.tracks) {
            for (const auto& ev : tr.events) {
              if (ev.category == codec::akao::Category::Note) ++notes;
            }
          }
          std::printf("rom song %zu: tracks=%zu instruments=%zu notes=%zu\n", picked,
                      decoded.value.sequence.tracks.size(),
                      decoded.value.instruments.size(), notes);
          expect(decoded.value.instruments.size() > 40,
                 "the ROM song carries the shared 42-row instrument table");
          expect(notes > 0, "the ROM song decodes to notes");
          expect(decoded.value.sequence.snesEcho.delay > 0,
                 "the ROM song's echo is the snapshot's (no flat boot state)");
        }
      }
      // A SONG THAT USES PROGRAMS 42-47 MUST CARRY THE PER-SONG TAIL. Weather Wizard's block is at
      // 0x51A24 and its snapshot has 47 rows; the shared cartridge table stops at 41. Before the tail
      // table this decoded with 41 rows and every program >= 42 resolved to nothing (measured: the
      // owner's "some samples are wrong" / thin ROM mix). The synth must write the six rows at $3AC4.
      const auto wizard = std::find_if(songs.value.begin(), songs.value.end(),
                                       [](const codec::snes::Mmx2RomSong& row) {
                                         return row.fileOffset == 0x51A24u;
                                       });
      if (wizard != songs.value.end()) {
        std::printf("wizard ROM index=%td\n",
                    std::distance(songs.value.begin(), wizard));
        const auto wizardImage = codec::snes::buildMmx2RomSongSpc(rom, wizard->fileOffset);
        expect(wizardImage.ok(), "Weather Wizard's snapshot is synthesised");
        if (wizardImage.ok()) {
          const auto loaded = codec::snes::loadSpc(wizardImage.value);
          expect(loaded.ok(), "Weather Wizard's snapshot loads");
          if (loaded.ok()) {
            std::printf("rom tail @3AC4:");
            for (int i = 0; i < 36; ++i) std::printf(" %02X", loaded.value.aram[0x3AC4 + i]);
            std::printf("\n");
            const bool tailWritten = loaded.value.aram[0x3AC4] == 0x2A &&
                                     loaded.value.aram[0x3ACA] == 0x2B &&
                                     loaded.value.aram[0x3AD0] == 0x2C;
            expect(tailWritten, "the per-song rows 42-47 reach the synthesised snapshot");
          }
          const auto tailDecoded = codec::snes::decodeMmx2Spc(wizardImage.value);
          expect(tailDecoded.ok(), "Weather Wizard's snapshot decodes");
          if (tailDecoded.ok()) {
            std::printf("rom wizard: instruments=%zu\n", tailDecoded.value.instruments.size());
            // THE PROGRAM 40 DIR JOIN. The cymbal row is `srcn $28`; if a skipped row shifted the
            // articulation order, program 40 would sound a different sample (the owner's "some
            // samples are wrong"). This pin names the slot the bank actually carries.
            std::string bankDetail;
            std::vector<std::int32_t> programMap;
            const auto wizardBank = play::buildMmx2SpcBankForImport(
                wizardImage.value, tailDecoded.value, &programMap, &bankDetail);
            if (wizardBank != nullptr && wizardBank->articulations.size() > 40) {
              const auto& art = wizardBank->articulations[40];
              std::printf("rom wizard art40: slot map=%d srcn=%u size=%zu\n",
                          programMap.size() > 40 ? programMap[40] : -2,
                          static_cast<unsigned>(art.sourceDirSlot),
                          wizardBank->articulations.size());
              expect(programMap.size() > 40 && programMap[40] == 40 &&
                         art.sourceDirSlot == 0x28,
                     "program 40 resolves to DIR slot $28 (the cymbal row)");
              if (wizardBank->articulations.size() > 42) {
                expect(wizardBank->articulations[42].sourceDirSlot == 0x2A,
                       "program 42 resolves to the per-song DIR slot $2A (ROM table)");
              }
            }
            // The six per-song ROWS are present, but their DIR entries 42-47 and BRR bytes are a
            // per-song upload the shared cartridge bank does not hold; the reader therefore keeps the
            // 42 shared rows and the sibling-snapshot route supplies the rest (see the shell's ROM
            // open path). What is pinned here is the row data itself reaching $3AC4, above.
            expect(tailDecoded.value.instruments.size() == 48,
                   "Weather Wizard's ROM decode carries all 48 rows (per-song table)");
          }
        }
      }
    }
  }
  // THE SFX CLUSTER: 96 one-shots at $89:$8C34 (table of BE u16 ARAM pointers, each block
  // [1-byte prio <= 0x7F][8 x u16 BE track pointers]). All 96 SFX must locate, verify headers,
  // decode cleanly against the shared 42-row bank, and render audible multi-track output.
  const auto sfx = codec::snes::locateMmx2RomSfx(rom);
  expect(sfx.ok(), "the SFX pointer table is located");
  if (sfx.ok()) {
    std::printf("rom sfx: %zu block(s), first ARAM $%04X rom 0x%X, last ARAM $%04X\n",
                sfx.value.size(), sfx.value.front().aramBase, sfx.value.front().romOffset,
                sfx.value.back().aramBase);
    expect(sfx.value.size() == 96, "all 96 SFX blocks are listed");
    {
      int endPointers = 0;
      int activePointers = 0;
      int badHeaders = 0;
      for (const auto& block : sfx.value) {
        const std::uint8_t prio = rom[block.romOffset];
        if (prio > 0x7F) ++badHeaders;
        for (int t = 0; t < 8; ++t) {
          const std::uint16_t ptr = static_cast<std::uint16_t>(
              (rom[block.romOffset + 1 + static_cast<std::uint32_t>(t) * 2] << 8) |
              rom[block.romOffset + 2 + static_cast<std::uint32_t>(t) * 2]);
          const std::int64_t at = static_cast<std::int64_t>(block.romOffset) +
                                  static_cast<std::int64_t>(ptr) -
                                  static_cast<std::int64_t>(block.aramBase);
          if (at < 0 || at >= static_cast<std::int64_t>(rom.size())) {
            ++badHeaders;
          } else if (rom[at] == 0x17) {
            ++endPointers;
          } else {
            ++activePointers;
          }
        }
      }
      std::printf("sfx headers: %zu blocks, %d END, %d active, %d bad\n", sfx.value.size(),
                  endPointers, activePointers, badHeaders);
      expect(badHeaders == 0 && activePointers >= 96,
             "every SFX block carries [prio][8 BE track ptrs] (END or active stream)");
    }
    // Verify ALL 96 SFX synthesize, decode with 0 unknown events, resolve all used programs in
    // the shared 42-row ROM bank, and all non-mute SFX (95/96; SFX 3 is a 0-volume silence command)
    // emit >= 1 note.
    int sfxOkCount = 0;
    int sfxNoteCount = 0;
    int sfxUnknown = 0;
    int sfxMissingProg = 0;
    const char* dumpSfxDir = std::getenv("AKSEQ_MMX2_DUMP_SFX_DIR");
    if (dumpSfxDir != nullptr && dumpSfxDir[0] != '\0') {
      fs::create_directories(dumpSfxDir);
    }
    for (std::size_t idx = 0; idx < sfx.value.size(); ++idx) {
      const auto img = codec::snes::buildMmx2RomSfxSpc(rom, sfx.value[idx].aramBase);
      if (!img.ok()) continue;
      if (dumpSfxDir != nullptr && dumpSfxDir[0] != '\0' &&
          (idx == 0 || idx == 1 || idx == 3 || idx == 4 || idx == 7 || idx == 9 ||
           idx == 14 || idx == 23 || idx == 24 || idx == 25 || idx == 26 || idx == 67 ||
           idx == 90 || idx == 94)) {
        const fs::path outPath =
            fs::path(dumpSfxDir) / ("sfx_" + std::to_string(idx + 1) + ".spc");
        std::ofstream dumpOut(outPath, std::ios::binary);
        dumpOut.write(reinterpret_cast<const char*>(img.value.data()),
                      static_cast<std::streamsize>(img.value.size()));
      }
      const auto dec = codec::snes::decodeMmx2Spc(img.value);
      if (!dec.ok()) continue;
      ++sfxOkCount;
      std::size_t notes = 0;
      std::set<int> usedProgs;
      for (const auto& tr : dec.value.sequence.tracks) {
        for (const auto& ev : tr.events) {
          if (ev.category == codec::akao::Category::Unknown) ++sfxUnknown;
          if (ev.category == codec::akao::Category::Note) ++notes;
          if (std::string(ev.mnemonic) == "ProgramChange" && ev.operandBytes >= 1) {
            usedProgs.insert(ev.raw[0]);
          }
        }
      }
      if (notes > 0) ++sfxNoteCount;
      std::vector<std::int32_t> map;
      std::string detail;
      const auto b = play::buildMmx2SpcBankForImport(img.value, dec.value, &map, &detail);
      if (b != nullptr) {
        for (int pr : usedProgs) {
          if (pr < 0 || static_cast<std::size_t>(pr) >= map.size() || map[pr] < 0) ++sfxMissingProg;
        }
      } else {
        ++sfxMissingProg;
      }
    }
    std::printf("sfx full audit: %d/%zu decoded (%d with notes), unknown=%d, missingProg=%d\n",
                sfxOkCount, sfx.value.size(), sfxNoteCount, sfxUnknown, sfxMissingProg);
    expect(sfxOkCount == 96, "all 96 SFX synthesize and decode cleanly");
    expect(sfxNoteCount >= 95, "95/96 SFX decode with >= 1 note (SFX 3 is volume-0 end)");
    expect(sfxUnknown == 0, "all 96 SFX decode with zero unknown events");
    expect(sfxMissingProg == 0, "all 96 SFX resolve every program in the shared ROM bank");

    // Multi-track & multi-tempo SFX checks (SFX 15 = 3 tracks/2 tempos; SFX 25 = 1-up 2-track arpeggio).
    for (const std::size_t checkIdx : {std::size_t{0}, std::size_t{14}, std::size_t{24}, std::size_t{26}}) {
      if (checkIdx >= sfx.value.size()) continue;
      const auto sfxImg = codec::snes::buildMmx2RomSfxSpc(rom, sfx.value[checkIdx].aramBase);
      expect(sfxImg.ok(), "SFX snapshot builds");
      if (!sfxImg.ok()) continue;
      // Boot stub header must set PC = $1800 so spcplay executes the hardware trigger stub.
      expect(sfxImg.value[0x25] == 0x00 && sfxImg.value[0x26] == 0x18,
             "SFX SPC carries PC=$1800 boot stub for oracle playback");
      const auto sfxDec = codec::snes::decodeMmx2Spc(sfxImg.value);
      expect(sfxDec.ok(), "SFX snapshot decodes");
      if (!sfxDec.ok()) continue;
      int activeTracks = 0;
      for (const auto& tr : sfxDec.value.sequence.tracks) {
        const bool hasNote = std::any_of(tr.events.begin(), tr.events.end(), [](const auto& ev) {
          return ev.category == codec::akao::Category::Note;
        });
        if (hasNote) ++activeTracks;
      }
      if (checkIdx == 14 || checkIdx == 24 || checkIdx == 26) {
        expect(activeTracks >= 2, "multi-track SFX preserves >= 2 active note tracks");
      }
      std::vector<std::int32_t> sfxMap;
      std::string sfxDetail;
      const auto sfxBank = play::buildMmx2SpcBankForImport(sfxImg.value, sfxDec.value, &sfxMap, &sfxDetail);
      const auto loadedSfx = codec::snes::loadSpc(sfxImg.value);
      if (sfxBank != nullptr && loadedSfx.ok()) {
        play::SdspSessionRequest req;
        req.plan.document = &sfxDec.value.sequence;
        req.plan.sourceDriverId = "mmx2";
        req.plan.bank = sfxBank.get();
        req.material.aram.assign(loadedSfx.value.aram.begin(), loadedSfx.value.aram.end());
        req.material.directoryPage = sfxDec.value.probe.dirPage;
        req.material.dspRegisters.assign(loadedSfx.value.dsp.begin(), loadedSfx.value.dsp.end());
        req.sampleRate = 44100.0;
        req.targetDriverId = "mmx2";
        const auto session = play::buildSdspSession(req);
        expect(session.renderer != nullptr, "SFX session builds");
        std::string err;
        if (session.renderer != nullptr && session.renderer->configureFromPlan(session.plan, &err)) {
          constexpr std::size_t kFrames = 44100;
          std::vector<float> l(kFrames, 0.0f), r(kFrames, 0.0f);
          session.renderer->render(l.data(), r.data(), kFrames);
          float peak = 0.0f;
          for (std::size_t i = 0; i < kFrames; ++i) peak = std::max(peak, std::abs(l[i]));
          std::printf("sfx %zu: activeTracks=%d audioPeak=%.4f notesWithSample=%zu\n",
                      checkIdx + 1, activeTracks, peak, session.planNotesWithSample);
          expect(peak > 0.005f, "SFX renders audible audio");
        }
      }
    }

    // Projection pins for SFX hardware portamento clock, chained/non-slurred glides, LFO $1A 03, and default GAIN release.
    auto buildSfxPlan = [&](std::size_t sfxIdx) -> std::optional<play::SessionPlan> {
      if (sfxIdx >= sfx.value.size()) return std::nullopt;
      const auto img = codec::snes::buildMmx2RomSfxSpc(rom, sfx.value[sfxIdx].aramBase);
      if (!img.ok()) return std::nullopt;
      const auto dec = codec::snes::decodeMmx2Spc(img.value);
      if (!dec.ok()) return std::nullopt;
      std::vector<std::int32_t> pmap;
      std::string det;
      const auto bnk = play::buildMmx2SpcBankForImport(img.value, dec.value, &pmap, &det);
      if (bnk == nullptr) return std::nullopt;
      play::SessionPlanRequest req;
      req.document = &dec.value.sequence;
      req.sourceDriverId = "mmx2";
      req.bank = bnk.get();
      return play::buildSessionPlan(req);
    };
    if (const auto s1 = buildSfxPlan(0)) {
      // SFX 1 tr7 has non-slurred notes after Porta($7F), so tr7 must emit non-slurred portamento slide(s),
      // and default MMX2 GAIN release rate 24 ($B8) -60 dB time is ~0.553 s (tau=80 ms, vs old 2.65 s at rate 17).
      bool sawNonSlurredSlide = false;
      bool sawRate24Release = false;
      for (const auto& tr : s1->plan.tracks) {
        if (tr.id == 7 && !tr.slides.empty()) sawNonSlurredSlide = true;
        for (const auto& env : tr.envelopes) {
          if (env.releaseSeconds > 0.45 && env.releaseSeconds < 0.65) sawRate24Release = true;
        }
      }
      expect(sawNonSlurredSlide, "SFX 1 emits non-slurred $0D portamento slide on track 7");
      expect(sawRate24Release, "MMX2 default GAIN release rate 24 is ~0.553 s (-60 dB)");
    }
    if (const auto s2 = buildSfxPlan(1)) {
      bool sawWallClockDur = false;
      for (const auto& tr : s2->plan.tracks) {
        for (const auto& sl : tr.slides) {
          if (sl.durationTicks >= 165 && sl.durationTicks <= 210) sawWallClockDur = true;
        }
      }
      expect(sawWallClockDur, "SFX 2 uses 62.5 Hz wall-clock portamento duration (~188 ticks)");
    }
    if (const auto s15 = buildSfxPlan(14)) {
      bool sawWallClockDur = false;
      for (const auto& tr : s15->plan.tracks) {
        for (const auto& sl : tr.slides) {
          if (sl.durationTicks >= 75 && sl.durationTicks <= 100) sawWallClockDur = true;
        }
      }
      expect(sawWallClockDur, "SFX 15 uses 62.5 Hz wall-clock portamento duration (~87 ticks)");
    }
    if (const auto s5 = buildSfxPlan(4)) {
      // SFX 5 tr7 starts at pitch ~53, slurs to ~54, then returns to ~53: the return slide must not be dropped.
      bool sawReturnSlide = false;
      for (const auto& tr : s5->plan.tracks) {
        if (tr.id != 7 || tr.notes.empty() || tr.slides.size() < 2) continue;
        const double startPitch = tr.notes.front().pitch;
        for (std::size_t si = 1; si < tr.slides.size(); ++si) {
          if (std::abs(tr.slides[si].endPitch - startPitch) < 0.25 &&
              std::abs(tr.slides[si - 1].endPitch - startPitch) > 0.5) {
            sawReturnSlide = true;
            break;
          }
        }
      }
      expect(sawReturnSlide, "SFX 5 chained slur returning to starting pitch emits return slide");
    }
    if (const auto s27 = buildSfxPlan(26)) {
      bool sawFreeRunning = false;
      for (const auto& tr : s27->plan.tracks) {
        if (tr.id != 7) continue;
        for (const auto& vib : tr.vibratos) {
          if (vib.freeRunning) sawFreeRunning = true;
        }
      }
      expect(sawFreeRunning, "SFX 27 track 7 $1A 03 00 sets vibrato freeRunning=true");
    }
    if (const auto s4 = buildSfxPlan(3)) {
      // SFX 4 has 29 fast 2-tick triplet notes at Tempo=$02AA; hardware 16ms step floor stretches
      // total active span to >= 70 ticks (~464 ms) instead of 57 ticks (~342 ms).
      expect(s4->plan.lengthTicks >= 70, "SFX 4 applies SPC700 16 ms sub-step floor (>= 70 ticks)");
    }
    if (const auto s8 = buildSfxPlan(7)) {
      bool sawEndCut = false;
      for (const auto& tr : s8->plan.tracks) {
        if (tr.id != 6) continue;
        for (const auto& ctrl : tr.controls) {
          if (ctrl.param == hub::HubLevelParam::Volume && ctrl.value <= 0.001 && ctrl.tick >= 20) {
            sawEndCut = true;
          }
        }
      }
      expect(sawEndCut, "SFX 8 track 6 emits Volume=0.0 cut at $17 End");
    }
  }
  return true;
}

}  // namespace

// THE LIVE PITCH REGISTERS (2026-12-09, the owner's "global pitch is like 2 semitones
// down"). The Title Screen snapshot is captured at tick 24; its DSP block carries the
// driver's PITCH registers for the notes still sounding from tick 0. Voice 6 (track 1,
// program 36, key 61 before the key-index fix) reads P=$1200; voice 5 (track 2, program
// 42, key 33) reads P=$0DF0. The app's law for the same row must land within 50 cents of
// those registers - this is the pin that would have caught the old (keyIndex-1) key and
// the -76c native tune (181c and 168c flat, then 76c more).
void testLivePitchRegisters() {
  using namespace akseq;
  const fs::path titlePath = fs::path(AKSEQ_MMX2_DIR) / "03 Title Screen.spc";
  if (!fs::exists(titlePath)) {
    std::printf("SKIP: Title Screen snapshot absent\n");
    return;
  }
  auto readSpc = [](const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(in), {});
  };
  const std::vector<std::uint8_t> bytes = readSpc(titlePath);
  const auto decoded = codec::snes::decodeMmx2Spc(bytes);
  expect(decoded.ok(), "the live-register snapshot decodes");
  if (!decoded.ok()) return;
  std::string detail;
  std::vector<std::int32_t> programMap;
  const auto bank = play::buildMmx2SpcBankForImport(bytes, decoded.value, &programMap, &detail);
  expect(bank != nullptr, "the live-register bank builds");
  const auto spc = codec::snes::loadSpc(bytes);
  expect(spc.ok(), "the live-register DSP block loads");
  if (bank == nullptr || !spc.ok()) return;

  play::SessionPlanRequest planReq;
  planReq.document = &decoded.value.sequence;
  planReq.sourceDriverId = "mmx2";
  planReq.bank = bank.get();
  const play::SessionPlan plan = play::buildSessionPlan(planReq);

  auto computeAppReg14 = [&](const hub::HubSample& smp, double notePitch) -> int {
    const double step32k = std::pow(2.0, (notePitch - static_cast<double>(smp.rootKey)) / 12.0 +
                                             static_cast<double>(smp.tuneCents) / 1200.0);
    const std::uint32_t rawReg =
        step32k > 0.0 ? static_cast<std::uint32_t>(std::floor(step32k * 4096.0 + 1e-6)) : 0u;
    return static_cast<int>(rawReg & 0x3FF0u);
  };

  struct Case {
    int voice;
    int track;
    int program;
    int expectedKey;  // key after Track 0's +1 GlobalTranspose
  };
  const Case cases[] = {{6, 1, 36, 63}, {5, 2, 42, 35}};
  for (const Case& c : cases) {
    expect(!plan.plan.tracks[c.track].notes.empty() &&
               std::abs(plan.plan.tracks[c.track].notes.front().durationTicks - 0) >= 0,
           "track has notes");
    const double notePitch = plan.plan.tracks[c.track].notes.front().pitch;
    expect(std::floor(notePitch + 0.01) == c.expectedKey,
           "Title track note carries Track 0's +1 GlobalTranspose");
    const std::int32_t row = programMap[c.program];
    const auto& smp = plan.plan.samples[static_cast<std::size_t>(row)];
    const int appReg = computeAppReg14(smp, notePitch);
    const std::uint8_t* dsp = spc.value.dsp.data();
    const int liveRegister =
        (static_cast<int>(dsp[c.voice * 0x10 + 2]) |
         (static_cast<int>(dsp[c.voice * 0x10 + 3]) << 8)) &
        0x3FFF;
    const double cents = 1200.0 * std::log2(static_cast<double>(appReg) / std::max(1, liveRegister));
    std::printf("live pitch voice %d: key=%.2f app=$%04X live=$%04X (%.1f c)\n", c.voice,
                notePitch, appReg, liveRegister, cents);
    expect(std::fabs(cents) < 25.0,
           "Title voice register matches hardware DSP PITCH within 25 cents (GlobalTranspose + exact root + tuneCents)");
  }

  // Verify Weather Wizard (+9 GlobalTranspose on Track 0 reaching Track 6 bass key 34),
  // Volcano's Fury (-8 GlobalTranspose reaching Track 3), Panzer cymbal ($8FB0 -> $0FB0 14-bit wrap),
  // Mavericks cymbal (key 90 -> $0B70 wrap), Title cymbal (key 82 -> $3FF0, not $0000),
  // and Sinister Gleam low bass ($0110 not clamped up to $0CA0).
  const auto verifySongVoice = [&](const char* filename, int trackIdx, int expectedFirstKey,
                                   int expectedProgram, int checkKey, int expectedReg14,
                                   const char* label) {
    const fs::path p = fs::path(AKSEQ_MMX2_DIR) / filename;
    if (!fs::exists(p)) return;
    const std::vector<std::uint8_t> sbytes = readSpc(p);
    const auto dec = codec::snes::decodeMmx2Spc(sbytes);
    expect(dec.ok(), label);
    if (!dec.ok()) return;
    std::vector<std::int32_t> pmap;
    std::string bdet;
    const auto bnk = play::buildMmx2SpcBankForImport(sbytes, dec.value, &pmap, &bdet);
    expect(bnk != nullptr, label);
    if (bnk == nullptr) return;
    play::SessionPlanRequest req;
    req.document = &dec.value.sequence;
    req.sourceDriverId = "mmx2";
    req.bank = bnk.get();
    const play::SessionPlan sp = play::buildSessionPlan(req);
    if (expectedFirstKey >= 0 && trackIdx >= 0 &&
        static_cast<std::size_t>(trackIdx) < sp.plan.tracks.size() &&
        !sp.plan.tracks[static_cast<std::size_t>(trackIdx)].notes.empty()) {
      const double fk = sp.plan.tracks[static_cast<std::size_t>(trackIdx)].notes.front().pitch;
      std::printf("  %s track %d first key: %.2f (expected ~%d)\n", filename, trackIdx, fk,
                  expectedFirstKey);
      expect(std::abs(fk - static_cast<double>(expectedFirstKey)) < 0.25, label);
    }
    if (expectedProgram >= 0 && static_cast<std::size_t>(expectedProgram) < pmap.size() &&
        pmap[expectedProgram] >= 0) {
      const int row = pmap[expectedProgram];
      const auto& smp = sp.plan.samples[static_cast<std::size_t>(row)];
      const int y = checkKey - 1;
      const double stretch =
          y >= 52 ? static_cast<double>(y - 52) / 256.0
                  : (y < 19 ? -static_cast<double>(2 * (19 - y)) / 256.0 : 0.0);
      const int gotReg = computeAppReg14(smp, static_cast<double>(checkKey) + stretch);
      const double errCents =
          1200.0 * std::log2(static_cast<double>(std::max(1, gotReg)) /
                             static_cast<double>(std::max(1, expectedReg14)));
      std::printf("  %s prog %d key %d: got=$%04X expected=$%04X (%.1f c)\n", filename,
                  expectedProgram, checkKey, gotReg, expectedReg14, errCents);
      expect(std::abs(errCents) < 25.0, label);
    }
  };
  verifySongVoice("08 Weather Wizard.spc", 1, 34, 42, 34, 0x0D50,
                  "Weather Wizard +9 GlobalTranspose reaches Track 1 (DSP v6) key 34");
  verifySongVoice("11 Volcano's Fury.spc", 3, -1, 45, 34, 0x0D50,
                  "Volcano's Fury -8 GlobalTranspose decodes cleanly");
  verifySongVoice("09 Panzer des Drachens.spc", -1, -1, 40, 84, 0x0FB0,
                  "Panzer cymbal $1210 key 84 wraps 14-bit to $0FB0");
  verifySongVoice("04 The Mavericks' Last Stand.spc", -1, -1, 40, 90, 0x0B70,
                  "Mavericks cymbal $1210 key 90 wraps 14-bit to $0B70");
  verifySongVoice("03 Title Screen.spc", -1, -1, 40, 82, 0x3FF0,
                  "Title cymbal $1210 key 82 stays at $3FF0 (not $0000)");
  verifySongVoice("14 Sinister Gleam.spc", -1, -1, 36, 15, 0x0110,
                  "Sinister Gleam low bass key 15 stays near $0110 (not clamped to $0CA0)");
}

// THE LOOP IS SHOWN, NOT UNROLLED (the owner's "29 Zero's Rebirth ... the song sequence is
// showing that it's repeating multiple times. It should only play once, and show loop
// points"). The bridge used to emit 0xC9 operand 0, which the timeline unroller reads as
// 256 passes, and it never set Track::loops/loopPoint/loopEnd — so the view spanned ~394k
// ticks for a 2,208-tick song and the Markers tab said there were no markers.
//
// WHAT A BROKEN BUILD DOES: without the operand-1/loop-field fix, the expanded timeline
// check fails for every looping song and the Player reports no loop range; without the
// markers, the Loop Start/End checks fail. Both are read from the decode -> bridge ->
// ExpandedTimeline/Player chain the app actually runs, not from the decoder alone.
bool testSongLoopShown() {
  using namespace akseq;
  const fs::path dir = AKSEQ_MMX2_DIR;
  if (!fs::exists(dir)) {
    std::printf("SKIP: MMX2SNES/ fixtures absent\n");
    return false;
  }
  std::vector<fs::path> spcs;
  for (const auto& entry : fs::directory_iterator(dir)) {
    if (entry.path().extension() == ".spc") spcs.push_back(entry.path());
  }
  std::sort(spcs.begin(), spcs.end());
  auto readSpc = [](const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(in), {});
  };

  // ---- ZERO'S REBIRTH: the reported song, field by field ----
  {
    const fs::path p = dir / "28 Zero's Rebirth.spc";
    if (fs::exists(p)) {
      const std::vector<std::uint8_t> bytes = readSpc(p);
      const auto decoded = codec::snes::decodeMmx2Spc(bytes);
      expect(decoded.ok(), "Zero's Rebirth decodes");
      if (decoded.ok()) {
        const codec::snes::Mmx2Song& song = decoded.value;
        expect(song.loopStartTick == 672 && song.loopEndTick == 2208,
               "Zero's Rebirth: loop is ticks 672..2208");
        bool sawLoopStart = false;
        bool sawLoopEnd = false;
        for (const auto& marker : song.sequence.markers) {
          if (marker.name == "Loop Start" && marker.tick == song.loopStartTick) sawLoopStart = true;
          if (marker.name == "Loop End" && marker.tick == song.loopEndTick) sawLoopEnd = true;
        }
        expect(sawLoopStart && sawLoopEnd,
               "Zero's Rebirth: the model carries Loop Start / Loop End markers");

        codec::snes::Mmx2TargetOptions options;
        options.programMap.assign(song.instruments.size(), -1);
        options.loopStartTick = song.loopStartTick;
        options.loopEndTick = song.loopEndTick;
        options.trackLoopStartTicks = song.trackLoopStartTick;
        options.trackLoopEndTicks = song.trackLoopEndTick;
        options.headTempoPeriod = codec::snes::mmx2TempoPeriodFor(
            static_cast<std::uint16_t>((song.headTempoFieldHi << 8) | song.headTempoFieldLo));
        const codec::snes::Mmx2TargetSong bridged =
            codec::snes::mmx2ToAkao(song.sequence, options);

        int loopedTracks = 0;
        int badOperand = 0;
        int badPair = 0;
        for (const auto& tr : bridged.sequence.tracks) {
          if (!tr.loops) continue;
          ++loopedTracks;
          bool sawC8 = false;
          bool sawC9 = false;
          for (const auto& ev : tr.events) {
            if (ev.opcode == 0xC8 && ev.category == codec::akao::Category::Loop) sawC8 = true;
            if (ev.opcode == 0xC9) {
              sawC9 = true;
              if (ev.operand != 1) ++badOperand;
            }
          }
          if (!sawC8 || !sawC9) ++badPair;
        }
        expect(loopedTracks == 5,
               "Zero's Rebirth: the five note tracks loop; the three end-only tracks do not");
        expect(badOperand == 0,
               "Zero's Rebirth: every LoopUntil carries ONE pass (0xC9 operand 1, not 256)");
        expect(badPair == 0,
               "Zero's Rebirth: every looping track has its LoopStart/LoopUntil pair");

        const play::ExpandedTimeline timeline = play::buildExpandedTimeline(bridged.sequence);
        std::printf("zero-rebirth timeline: lastTick=%d musicLastTick=%d (single pass 2208)\n",
                    timeline.lastTick, timeline.musicLastTick);
        expect(timeline.lastTick <= 2208 + 48,
               "Zero's Rebirth expands to ONE pass (the old operand 0 made ~394k ticks)");
        bool anyTruncated = false;
        for (const auto& track : timeline.tracks) {
          if (track.truncated) anyTruncated = true;
        }
        expect(!anyTruncated, "Zero's Rebirth: no track is truncated by the unroll guard");

        play::PlayerOptions playerOptions;
        playerOptions.sampleRate = 44100;
        playerOptions.loop = true;
        playerOptions.followSongLoops = true;
        play::Player player(bridged.sequence, playerOptions);
        expect(player.hasLoop(), "Zero's Rebirth: the Player reports a loop range");
        expect(player.loopStartTick() == 672,
               "Zero's Rebirth: the Player's loop starts at the goto destination (672)");
        expect(player.loopEndTick() >= 2208 && player.loopEndTick() <= 2209,
               "Zero's Rebirth: the Player's loop ends with the song (2208)");
        expect(player.looping(), "Zero's Rebirth: following the song's loop actually wraps");
      }
    }
  }

  // ---- CORPUS-WIDE: every MMX2 song bridges to one pass with loop fields ----
  int songs = 0;
  int overflowing = 0;
  int badOperand = 0;
  int missingMarkers = 0;
  for (const fs::path& p : spcs) {
    const std::vector<std::uint8_t> bytes = readSpc(p);
    const auto decoded = codec::snes::decodeMmx2Spc(bytes);
    if (!decoded.ok()) continue;
    ++songs;
    const codec::snes::Mmx2Song& song = decoded.value;
    codec::snes::Mmx2TargetOptions options;
    options.programMap.assign(song.instruments.size(), -1);
    options.loopStartTick = song.loopStartTick;
    options.loopEndTick = song.loopEndTick;
    options.trackLoopStartTicks = song.trackLoopStartTick;
    options.trackLoopEndTicks = song.trackLoopEndTick;
    const codec::snes::Mmx2TargetSong bridged =
        codec::snes::mmx2ToAkao(song.sequence, options);
    for (const auto& tr : bridged.sequence.tracks) {
      for (const auto& ev : tr.events) {
        if (ev.opcode == 0xC9 && ev.operand != 1) ++badOperand;
      }
    }
    std::int64_t singlePassEnd = 0;
    for (const auto& tr : song.sequence.tracks) {
      for (const auto& ev : tr.events) {
        const std::int64_t end = static_cast<std::int64_t>(ev.tick) + std::max(0, ev.duration);
        singlePassEnd = std::max(singlePassEnd, end);
      }
    }
    const play::ExpandedTimeline timeline = play::buildExpandedTimeline(bridged.sequence);
    if (static_cast<std::int64_t>(timeline.lastTick) > singlePassEnd * 2 + 48) {
      ++overflowing;
      std::printf("FAIL loop-unroll: %s expands to %d ticks (single pass %lld)\n",
                  p.filename().string().c_str(), timeline.lastTick,
                  static_cast<long long>(singlePassEnd));
    }
    if (song.loopStartTick >= 0 && song.loopEndTick > song.loopStartTick) {
      bool sawStart = false;
      bool sawEnd = false;
      for (const auto& marker : song.sequence.markers) {
        if (marker.name == "Loop Start" && marker.tick == song.loopStartTick) sawStart = true;
        if (marker.name == "Loop End" && marker.tick == song.loopEndTick) sawEnd = true;
      }
      if (!sawStart || !sawEnd) {
        ++missingMarkers;
        std::printf("FAIL loop-markers: %s has no Loop Start/End markers\n",
                    p.filename().string().c_str());
      }
    }
  }
  expect(songs >= 32, "the corpus loop test decoded the whole set");
  expect(overflowing == 0,
         "no MMX2 song's bridged timeline unrolls its loop (one pass each)");
  expect(badOperand == 0, "no bridged MMX2 LoopUntil uses operand 0 (256 passes)");
  expect(missingMarkers == 0, "every looping MMX2 song carries Loop Start/End markers");
  std::printf("loop corpus: %d songs, one pass each, markers complete\n", songs);
  return true;
}

// CAPCOM V3 -> IMPULSE TRACKER: the two register-level fixes this round.
//   * `$18` PAN is a SIGNED operand. The bridge used to add 128 to the unsigned byte, so every
//     negative operand (left of centre in the driver) clamped to hard right: the IT header pans
//     of Armored Armadillo were [32,63,32,63,33,44,49,63] instead of [32,19,32,30,33,44,49,27].
//   * The IT volume envelope must follow the hub's S-DSP/GAIN lane, not the PSX-field
//     approximation: the driver switches to GAIN on key-off (default rate 24, ~553 ms; `$1D`
//     overrides), and its self-terminating SR>0 rows release-through-GAIN after the note ends.
//     The old export wrote program 47 (the noise/snare row) with a 1-tick release node, which
//     cut snare hits to a click.
bool testCapcomItPanAndEnvelopes() {
  using namespace akseq;
  // A synthetic Capcom document exercises the bridge's pan law directly (no fixture needed).
  {
    codec::akao::Sequence landed;
    landed.driver = codec::akao::SourceDriver::CapcomSnes;
    landed.ppqn = 48;
    codec::akao::Track track;
    codec::akao::Event pan;
    pan.tick = 0;
    pan.opcode = 0x18;
    pan.category = codec::akao::Category::Control;
    pan.mnemonic = "Pan";
    pan.operandBytes = 1;
    pan.raw = {0xCE, 0, 0};  // signed -50: left of centre
    pan.operand = 0xCE;
    pan.offset = 0;
    track.events.push_back(pan);
    landed.tracks.push_back(std::move(track));
    const codec::snes::Mmx2TargetSong bridged =
        codec::snes::mmx2ToAkao(landed, codec::snes::Mmx2TargetOptions{});
    bool sawPan = false;
    for (const auto& ev : bridged.sequence.tracks[0].events) {
      if (ev.opcode != 0xAA) continue;
      sawPan = true;
      expect(ev.operand == 39,
             "bridge signed $18 -50 maps to AKAO pan 39 (NOT the old clamped 127)");
    }
    expect(sawPan, "the bridge emitted a 0xAA pan event");
  }

  const fs::path dir = AKSEQ_MMX2_DIR;
  if (!fs::exists(dir)) {
    std::printf("SKIP: MMX2SNES/ fixtures absent\n");
    return false;
  }
  auto checkExport = [&](const char* filename, bool needShortTail) {
    const fs::path p = dir / filename;
    if (!fs::exists(p)) {
      std::printf("SKIP: %s absent\n", filename);
      return;
    }
    std::ifstream in(p, std::ios::binary);
    const std::vector<std::uint8_t> bytes(std::istreambuf_iterator<char>(in), {});
    const auto decoded = codec::snes::decodeMmx2Spc(bytes);
    expect(decoded.ok(), (std::string(filename) + ": decodes").c_str());
    if (!decoded.ok()) return;
    const codec::snes::Mmx2Song& song = decoded.value;
    std::vector<std::int32_t> programMap;
    std::string bankDetail;
    const auto bank = play::buildMmx2SpcBankForImport(bytes, song, &programMap, &bankDetail);
    expect(bank != nullptr, (std::string(filename) + ": bank builds").c_str());
    if (bank == nullptr) return;
    codec::snes::Mmx2TargetOptions bridgeOptions;
    bridgeOptions.programMap = programMap;
    bridgeOptions.loopStartTick = song.loopStartTick;
    bridgeOptions.loopEndTick = song.loopEndTick;
    bridgeOptions.trackLoopStartTicks = song.trackLoopStartTick;
    bridgeOptions.trackLoopEndTicks = song.trackLoopEndTick;
    bridgeOptions.headTempoPeriod = codec::snes::mmx2TempoPeriodFor(
        static_cast<std::uint16_t>((song.headTempoFieldHi << 8) | song.headTempoFieldLo));
    const codec::snes::Mmx2TargetSong bridged = codec::snes::mmx2ToAkao(song.sequence, bridgeOptions);
    const std::optional<std::int32_t> loopStart =
        song.loopStartTick >= 0 ? std::optional<std::int32_t>(song.loopStartTick) : std::nullopt;
    const std::optional<std::int32_t> loopEnd =
        song.loopEndTick > song.loopStartTick ? std::optional<std::int32_t>(song.loopEndTick)
                                              : std::nullopt;
    const driver::HubCarrierResult hub =
        driver::projectToHub(song.sequence, bank.get(), "mmx2", filename, nullptr, loopStart, loopEnd);
    expect(hub.projected, (std::string(filename) + ": hub projection succeeds").c_str());
    codec::it::ExportReport report;
    const auto module =
        codec::it::moduleFromSong(bridged.sequence, *bank, nullptr, nullptr, {}, &report, &hub.score);
    expect(module.ok(), (std::string(filename) + ": IT module builds").c_str());
    if (!module.ok()) return;

    bool foundBase = false;
    bool foundShortTail = false;
    for (const auto& instrument : module.value.instruments) {
      const std::string& name = instrument.name;
      if (name != "Instrument 47" && name != "Instrument 47 short") continue;
      const codec::it::Envelope& env = instrument.volumeEnvelope;
      if (name == "Instrument 47") {
        foundBase = true;
        const int count = env.pointCount;
        const int lastTick =
            count > 0 ? env.points[static_cast<std::size_t>(count - 1)].tick : 0;
        const int lastValue =
            count > 0 ? env.points[static_cast<std::size_t>(count - 1)].value : -1;
        std::printf("%s: Instrument 47 envelope last node tick=%d value=%d\n", filename, lastTick,
                    lastValue);
        expect(env.enabled && count >= 2 && lastValue == 0 && lastTick >= 10,
               (std::string(filename) +
                ": program 47 envelope carries the GAIN key-off release (not a 1-tick cut)")
                   .c_str());
      }
      if (name == "Instrument 47 short" && needShortTail) {
        const int count = env.pointCount;
        const int lastTick =
            count > 0 ? env.points[static_cast<std::size_t>(count - 1)].tick : 0;
        const int lastValue =
            count > 0 ? env.points[static_cast<std::size_t>(count - 1)].value : -1;
        if (env.enabled && count >= 3 && lastValue == 0 && lastTick >= 10) foundShortTail = true;
      }
    }
    expect(foundBase,
           (std::string(filename) + ": the program 47 instrument is written").c_str());
    if (needShortTail) {
      expect(foundShortTail,
             (std::string(filename) +
              ": a self-terminating program 47 short copy keeps its GAIN release tail after the "
              "note end")
                 .c_str());
    }
  };
  checkExport("02 Plot of the X-Hunters.spc", false);
  checkExport("08 Weather Wizard.spc", true);
  return true;
}

int main() {
  testSynthetic();
  testRefusals();
  testCorpus();
  testRom();
  testLivePitchRegisters();
  testSongLoopShown();
  testCapcomItPanAndEnvelopes();
  if (g_failures != 0) {
    std::printf("mmx2_spc: %d failure(s)\n", g_failures);
    return 1;
  }
  std::printf("mmx2_spc: all checks passed\n");
  return 0;
}
