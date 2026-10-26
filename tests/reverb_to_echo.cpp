// Akao Sequencer — the PS1 reverb → the target SNES driver's hardcoded echo conversion (reverb_to_echo.h).
//
// WHAT THIS PROVES, and why it is its own test rather than a line in the per-driver ones.
//
// The user's request (2026-10-18): "When converting FF7, 8 or 9 music to say, FF4 or 5 or 6 output
// drivers, the reverb needs to convert to an equivalent echo setting. Each FF4/5/6 have hardcoded echo
// settings from what I remember, so just like there's a conversion from Echo to Reverb, so must there be
// a Reverb to Echo conversion (for each game)." The conversion rules live in
// `core/include/akseq/codec/snes/reverb_to_echo.h`; this file asserts each of them against something
// independent of the implementation:
//
//   [1] THE MODEL SIDE (fixture-free):
//       1a. a PS1-shaped model with `0xC2` on track 0 and `0xEA` depth 10240 routes voice 0, EVOL 127,
//           and each target's HARDCODED EDL/EFB/FIR from its measured corpus (docs/31 §2.3/§5.2 for
//           FF4, docs/44 §5.2.1 for FF5, docs/50 §9.2-§9.3 for FF6);
//       1b. a dry model (no reverb event) is left dry: present=false, enabled=false, EON 0, EVOL 0 —
//           "a dry PS1 song must not acquire echo"; an EchoOff-only model is dry too;
//       1c. the MAXIMUM depth over several `0xEA` cues is the one converted, with the arithmetic
//           `lround(depth * 127 / 10240)` pinned on values where round and truncate differ;
//       1d. every target's settings and fallback EVOL are asserted against the document table;
//       1e. the conversion is deterministic (same input twice, byte-for-byte same report/diagnostics);
//       1f. an unknown target is refused by name, and a model that already CARRIES an S-DSP state is
//           not overwritten (docs/87 §6.4(6));
//       1g. tracks beyond the S-DSP's eight voices are counted and not routed.
//   [2] THE EXPORT (fixture-gated; exits 3 / CTest SKIP without the fixture sets):
//       a synthetic PS1-shaped model exported onto a REAL user snapshot through `exportSnesSpc`, for
//       each of ff4/ff5/ff6, must write the CONVERTED echo registers into the exported S-DSP block
//       (proof it is not the base's unrelated registers: the base's own values are asserted to differ),
//       the report must name the conversion, and re-importing the exported bytes must show the
//       converted volume in the STREAM as the target's EchoVolume command (`$D4`/`$F5`/`$F2` all read
//       back as `0xEA ReverbDepth` 10240).
//
// FIXTURES. Section [2] needs FF4SNES/, FF5SNES/ and FF6SNES/. When none of them is visible the test
// prints that the fixture-backed section did not run and exits 3, which CTest records as SKIP — a
// skipped section must never read as a pass (docs/04 §4.5). The fixture-free section [1] always runs.
#include "akseq/codec/snes/reverb_to_echo.h"

#include "akseq/codec/snes/akao_snes_v1.h"         // decodeSpcToFf7 (FF4 snapshot importer)
#include "akseq/codec/snes/akao_snes_v4_convert.h"
#include "akseq/codec/snes/akao_snes_v3_convert.h"  // decodeFf5SpcToFf7 (FF5 snapshot importer)
#include "akseq/codec/snes/ff6_spc_encode.h"        // decodeFf6SpcToFf7 (FF6 snapshot importer)
#include "akseq/codec/snes/snes_spc.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

namespace {

namespace akao = akseq::codec::akao;
namespace snes = akseq::codec::snes;

#ifndef AKSEQ_FF4_DIR
#define AKSEQ_FF4_DIR "FF4SNES"
#endif
#ifndef AKSEQ_FF5_DIR
#define AKSEQ_FF5_DIR "FF5SNES"
#endif
#ifndef AKSEQ_FF6_DIR
#define AKSEQ_FF6_DIR "FF6SNES"
#endif

constexpr const char* kFf4Dir = AKSEQ_FF4_DIR;
constexpr const char* kFf5Dir = AKSEQ_FF5_DIR;
constexpr const char* kFf6Dir = AKSEQ_FF6_DIR;

int g_checks = 0;
int g_failures = 0;

void Check(bool ok, const std::string& what) {
  ++g_checks;
  if (ok) return;
  ++g_failures;
  std::printf("  FAIL  %s\n", what.c_str());
}

std::string describe(const snes::ReverbToEchoResult& result) {
  char buffer[640];
  std::snprintf(buffer, sizeof(buffer),
                "present=%d enabled=%d EON=0x%02X EVOL=%d EDL=%d EFB=0x%02X FIR0=0x%02X "
                "usedReverb=%d routed=%d maxDepth=%d volumeFromDepth=%d preset=%s",
                result.echo.present ? 1 : 0, result.echo.enabled ? 1 : 0,
                static_cast<unsigned>(result.echo.routingMask), static_cast<int>(result.echo.volume),
                static_cast<int>(result.echo.delay), static_cast<unsigned>(result.echo.feedback),
                static_cast<unsigned>(result.echo.fir[0]), result.report.songUsedReverb ? 1 : 0,
                result.report.tracksRouted, result.report.maxDepth,
                result.report.volumeFromDepth ? 1 : 0, result.report.chosenPreset.c_str());
  return std::string(buffer);
}

bool diagnosticsContain(const std::vector<std::string>& diagnostics, std::string_view wanted) {
  for (const std::string& line : diagnostics) {
    if (line.find(wanted) != std::string::npos) return true;
  }
  return false;
}

std::string diagnosticsText(const std::vector<std::string>& diagnostics) {
  std::string text;
  for (const std::string& line : diagnostics) {
    text += line;
    text += '\n';
  }
  return text;
}

bool firIsIdentity(const akao::SnesEchoState& echo) {
  static constexpr std::array<std::uint8_t, 8> kIdentity = {0x7F, 0, 0, 0, 0, 0, 0, 0};
  return echo.fir == kIdentity;
}

// --- the synthetic PS1-shaped models -------------------------------------------------------------
//
// EVERYTHING here is the model side, not a byte stream: the encoders read `Event::opcode`,
// `Event::raw`, `Event::tick`, `Event::deltaTime` and `Event::key`. The offsets are made unique because
// the FF6 encoder labels model offsets for branch destinations (a duplicate would silently collide).
int g_nextOffset = 0;

akao::Event makeControl(std::uint8_t opcode, std::int32_t tick,
                        std::initializer_list<std::uint8_t> raw) {
  akao::Event event;
  event.offset = static_cast<std::uint32_t>(g_nextOffset++);
  event.opcode = opcode;
  event.category = akao::Category::Control;
  event.mnemonic = "Control";
  event.tick = tick;
  event.operandBytes = static_cast<std::uint8_t>(raw.size());
  std::size_t index = 0;
  for (const std::uint8_t byte : raw) {
    if (index < event.raw.size()) event.raw[index] = byte;
    ++index;
  }
  return event;
}

akao::Event makeEnd(std::int32_t tick) {
  akao::Event event;
  event.offset = static_cast<std::uint32_t>(g_nextOffset++);
  event.opcode = 0xA0;
  event.category = akao::Category::End;
  event.mnemonic = "End";
  event.tick = tick;
  return event;
}

int ff7LengthIndexFor(int ticks) {
  const std::span<const std::uint16_t> table = akao::deltaTimeTable();
  for (std::size_t i = 0; i < table.size(); ++i) {
    if (static_cast<int>(table[i]) == ticks) return static_cast<int>(i);
  }
  return 0;
}

void addNote(akao::Track& track, std::int32_t tick, int key, int ticks) {
  akao::Event event;
  event.offset = static_cast<std::uint32_t>(g_nextOffset++);
  event.opcode = static_cast<std::uint8_t>((key % 12) * 11 + ff7LengthIndexFor(ticks));
  event.category = akao::Category::Note;
  event.mnemonic = "Note";
  event.tick = tick;
  event.deltaTime = ticks;
  event.duration = std::max(ticks - 2, 0);
  event.key = key;
  track.events.push_back(event);
  track.endTick = tick + ticks;
}

akao::Event makeReverbDepth(std::int32_t tick, int depth) {
  const std::uint8_t low = static_cast<std::uint8_t>(depth & 0xFF);
  const std::uint8_t high = static_cast<std::uint8_t>((depth >> 8) & 0xFF);
  return makeControl(0xEA, tick, {low, high});
}

akao::Sequence makeTracks(int trackCount) {
  akao::Sequence sequence;
  sequence.ppqn = 48;
  sequence.reverbType = 4;  // Hall, the preset this project's PS1 output emits (docs/31 §5)
  sequence.tracks.resize(static_cast<std::size_t>(std::max(trackCount, 1)));
  for (akao::Track& track : sequence.tracks) {
    addNote(track, 0, 60, 48);
    track.events.push_back(makeEnd(48));
  }
  return sequence;
}

// The user's scenario in one model: a PS1-shaped sequence whose track 0 asks for echo and writes the
// wet amount (`0xEA` 10240 = full wet, which is what every FF7 song's header-adjacent depth command
// does on the PS1 side, docs/77 §2: `0xEA` = ReverbDepth, u16). `depth` is a parameter so the export
// section can also pin the NON-full-scale arithmetic.
akao::Sequence makePs1EchoSequence(int depth = 10240) {
  akao::Sequence sequence = makeTracks(2);
  akao::Track& track = sequence.tracks[0];
  track.events.insert(track.events.begin(), makeReverbDepth(0, depth));
  track.events.insert(track.events.begin(), makeControl(0xC2, 0, {}));
  sequence.noteCount = 2;
  return sequence;
}

// --- the expected target table (the numbers the documents measure) ------------------------------
struct TargetExpectation {
  const char* id;
  const char* game;
  std::uint8_t feedback;
  std::uint8_t fallbackVolume;
  const char* docsToken;  // a string the chosen preset / source must cite
};

constexpr std::array<TargetExpectation, 3> kTargets = {{
    {"ff4", "FF4", 0x46, 0x23, "docs/31"},
    {"ff5", "FF5", 0x64, 0x19, "docs/44"},
    {"ff6", "FF6", 0x64, 0x19, "docs/50"},
}};

// =====================================================================================================
// SECTION [1] — the rules, fixture-free
// =====================================================================================================
void testRoutingAndHardcodedSettings() {
  std::printf("\n[1a] routing + volume + each target's hardcoded echo (docs/31, docs/44, docs/50)\n");
  const akao::Sequence sequence = makePs1EchoSequence();
  for (const TargetExpectation& target : kTargets) {
    const snes::ReverbToEchoResult result = snes::reverbToEcho(sequence, target.id);
    std::printf("  %s: %s\n", target.id, describe(result).c_str());
    Check(result.echo.present, std::string(target.id) + ": the conversion produced a state");
    Check(result.report.songUsedReverb, std::string(target.id) + ": the song is reported as using reverb");
    Check(result.echo.enabled, std::string(target.id) + ": the echo is enabled");
    Check(result.report.tracksRouted == 1 && result.echo.routingMask == 0x01,
          std::string(target.id) + ": only track 0 is routed (EON bit 0), got mask 0x" +
              std::to_string(static_cast<unsigned>(result.echo.routingMask)));
    Check(result.echo.volume == 127 && result.report.evol == 127,
          std::string(target.id) + ": 0xEA depth 10240 converts to EVOL 127, got " +
              std::to_string(static_cast<int>(result.echo.volume)));
    Check(result.report.volumeFromDepth, std::string(target.id) + ": the volume came from the depth cue");
    Check(result.echo.delay == 5,
          std::string(target.id) + ": EDL is the hardcoded 5 (80 ms), got " +
              std::to_string(static_cast<int>(result.echo.delay)));
    Check(result.echo.feedback == target.feedback,
          std::string(target.id) + ": EFB is the hardcoded 0x" + std::to_string(0) + " value");
    Check(firIsIdentity(result.echo), std::string(target.id) + ": FIR is the identity set 0 (7F 00 ...)");
    // FLG bit 5 is "disable echo writes": the state is enabled, so the encoder must clear it. (The
    // state object carries `enabled`; [2] asserts the exported FLG register itself.)
    Check(result.report.psxReverbType == sequence.reverbType,
          std::string(target.id) + ": the PS1 preset index is reported (4)");
    Check(result.report.chosenPreset.find(target.docsToken) != std::string::npos,
          std::string(target.id) + ": the chosen preset cites its document");
    Check(result.echo.source.rfind(std::string(target.game) + " echo conversion from PS1 reverb", 0) == 0,
          std::string(target.id) + ": the source string names the conversion (" + result.echo.source + ")");
    Check(diagnosticsContain(result.diagnostics, "reverb to echo (" + std::string(target.id) + ")"),
          std::string(target.id) + ": the diagnostics name the conversion");
    Check(diagnosticsContain(result.diagnostics, "PS1 reverb preset index is 4"),
          std::string(target.id) + ": the diagnostics report the PS1 preset index");
    Check(diagnosticsContain(result.diagnostics, "NOT mapped"),
          std::string(target.id) + ": the diagnostics say the preset index was not mapped");
  }
}

void testDrySongStaysDry() {
  std::printf("\n[1b] a dry PS1 song must not acquire an echo\n");
  // A song with notes and no reverb event at all.
  {
    const akao::Sequence sequence = makeTracks(2);
    for (const TargetExpectation& target : kTargets) {
      const snes::ReverbToEchoResult result = snes::reverbToEcho(sequence, target.id);
      Check(!result.echo.present, std::string(target.id) + ": dry model -> echo absent");
      Check(!result.echo.enabled, std::string(target.id) + ": dry model -> echo disabled");
      Check(result.echo.volume == 0, std::string(target.id) + ": dry model -> EVOL 0");
      Check(result.echo.routingMask == 0, std::string(target.id) + ": dry model -> EON 0");
      Check(!result.report.songUsedReverb, std::string(target.id) + ": dry model -> songUsedReverb false");
      Check(diagnosticsContain(result.diagnostics, "must not acquire an echo"),
            std::string(target.id) + ": the dry decision is named in the report");
    }
  }
  // An EchoOff-only model is dry too: `0xC3` never routes a voice on its own.
  {
    akao::Sequence sequence = makeTracks(1);
    sequence.tracks[0].events.insert(sequence.tracks[0].events.begin(), makeControl(0xC3, 0, {}));
    const snes::ReverbToEchoResult result = snes::reverbToEcho(sequence, "ff4");
    Check(!result.echo.present && !result.report.songUsedReverb,
          "ff4: a model carrying only ReverbOff is dry (C3 does not route a voice by itself)");
  }
}

void testMaximumDepthRule() {
  std::printf("\n[1c] the maximum depth over several 0xEA cues is converted\n");
  akao::Sequence sequence = makeTracks(3);
  sequence.tracks[0].events.insert(sequence.tracks[0].events.begin(), makeReverbDepth(0, 3000));
  sequence.tracks[1].events.insert(sequence.tracks[1].events.begin(), makeReverbDepth(10, 8062));
  sequence.tracks[2].events.insert(sequence.tracks[2].events.begin(), makeReverbDepth(20, 5000));
  const snes::ReverbToEchoResult result = snes::reverbToEcho(sequence, "ff5");
  std::printf("  three cues 3000/8062/5000 -> %s\n", describe(result).c_str());
  Check(result.report.maxDepth == 8062, "ff5: the loudest depth (8062) is the one converted");
  Check(result.report.tracksRouted == 3 && result.echo.routingMask == 0x07,
        "ff5: every track with a depth cue is routed (EON 0x07)");
  // lround(8062 * 127 / 10240) = lround(99.9877) = 100.
  Check(result.echo.volume == 100,
        "ff5: EVOL = lround(8062 * 127 / 10240) = 100, got " +
            std::to_string(static_cast<int>(result.echo.volume)));
  Check(diagnosticsContain(result.diagnostics, "MAXIMUM"),
        "ff5: the report explains why the maximum (not the last) depth is used");
}

void testVolumeArithmeticAndFallback() {
  std::printf("\n[1d] the EVOL arithmetic and each target's fallback\n");
  // lround is REQUIRED: 5120 * 127 / 10240 = 63.5 exactly, and truncation would give 63. The
  // converters' own full-scale mapping rounds, so the inverse has to round as well.
  struct Case {
    int depth;
    int evol;
    const char* why;
  };
  constexpr std::array<Case, 4> kCases = {{
      {10240, 127, "full wet"},
      {5120, 64, "exactly half wet: 63.5 rounds up to 64, truncation would say 63"},
      {8062, 100, "an FF7-style depth: 99.99 rounds to 100"},
      {1, 0, "one unit of 10240 rounds to 0"},
  }};
  for (const Case& test : kCases) {
    akao::Sequence sequence = makeTracks(1);
    sequence.tracks[0].events.insert(sequence.tracks[0].events.begin(),
                                     makeReverbDepth(0, test.depth));
    const snes::ReverbToEchoResult result = snes::reverbToEcho(sequence, "ff4");
    Check(result.echo.volume == test.evol,
          std::string("ff4: depth ") + std::to_string(test.depth) + " -> EVOL " +
              std::to_string(test.evol) + " (" + test.why + "), got " +
              std::to_string(static_cast<int>(result.echo.volume)));
  }
  // A depth cue of ZERO is an explicit "wet path silent", not "no information": no fallback may
  // replace it with the target's default.
  {
    akao::Sequence sequence = makeTracks(1);
    sequence.tracks[0].events.insert(sequence.tracks[0].events.begin(), makeControl(0xC2, 0, {}));
    sequence.tracks[0].events.insert(sequence.tracks[0].events.begin() + 1, makeReverbDepth(0, 0));
    const snes::ReverbToEchoResult result = snes::reverbToEcho(sequence, "ff6");
    Check(result.echo.volume == 0 && result.report.volumeFromDepth,
          "ff6: an explicit 0xEA depth 0 converts to EVOL 0, not the fallback");
  }
  // The fallback is used only when the song routes echo but never writes a depth: the target's
  // measured default EVOL (FF4 0x23 = 35, FF5/FF6 0x19 = 25; docs/31 §5.2, docs/44 §5.2.1, docs/50 §9.3).
  for (const TargetExpectation& target : kTargets) {
    akao::Sequence sequence = makeTracks(1);
    sequence.tracks[0].events.insert(sequence.tracks[0].events.begin(), makeControl(0xC2, 0, {}));
    const snes::ReverbToEchoResult result = snes::reverbToEcho(sequence, target.id);
    Check(result.echo.volume == target.fallbackVolume && !result.report.volumeFromDepth,
          std::string(target.id) + ": a C2 without a depth uses the target's fallback EVOL " +
              std::to_string(target.fallbackVolume) + ", got " +
              std::to_string(static_cast<int>(result.echo.volume)));
    Check(diagnosticsContain(result.diagnostics, "measured default EVOL"),
          std::string(target.id) + ": the fallback is named in the report");
  }
}

void testDeterminism() {
  std::printf("\n[1e] determinism\n");
  const akao::Sequence sequence = makePs1EchoSequence();
  for (const TargetExpectation& target : kTargets) {
    const snes::ReverbToEchoResult first = snes::reverbToEcho(sequence, target.id);
    const snes::ReverbToEchoResult second = snes::reverbToEcho(sequence, target.id);
    Check(first.echo.present == second.echo.present && first.echo.enabled == second.echo.enabled &&
              first.echo.delay == second.echo.delay && first.echo.feedback == second.echo.feedback &&
              first.echo.volume == second.echo.volume && first.echo.fir == second.echo.fir &&
              first.echo.routingMask == second.echo.routingMask &&
              first.echo.source == second.echo.source,
          std::string(target.id) + ": same sequence -> identical state");
    Check(first.report.songUsedReverb == second.report.songUsedReverb &&
              first.report.tracksRouted == second.report.tracksRouted &&
              first.report.routingMask == second.report.routingMask &&
              first.report.maxDepth == second.report.maxDepth &&
              first.report.evol == second.report.evol &&
              first.report.volumeFromDepth == second.report.volumeFromDepth &&
              first.report.psxReverbType == second.report.psxReverbType &&
              first.report.chosenPreset == second.report.chosenPreset,
          std::string(target.id) + ": same sequence -> identical report");
    Check(first.diagnostics == second.diagnostics,
          std::string(target.id) + ": same sequence -> identical diagnostics");
  }
}

void testRefusalsAndEdgeCases() {
  std::printf("\n[1f] the refusals: unknown target, and a model that already carries an S-DSP state\n");
  const akao::Sequence sequence = makePs1EchoSequence();
  {
    const snes::ReverbToEchoResult result = snes::reverbToEcho(sequence, "ff7");
    Check(!result.echo.present, "ff7: an output driver with no SNES echo table is refused");
    Check(diagnosticsContain(result.diagnostics, "known ids are ff4, ff5 and ff6"),
          "ff7: the refusal names the known ids");
  }
  {
    akao::Sequence carrying = sequence;
    carrying.snesEcho.present = true;
    carrying.snesEcho.source = "FF4 snapshot DSP registers (docs/31)";
    const snes::ReverbToEchoResult result = snes::reverbToEcho(carrying, "ff4");
    Check(!result.echo.present,
          "a model that already carries an S-DSP state is not overwritten by a conversion (docs/87 6.4(6))");
    Check(diagnosticsContain(result.diagnostics, "already carries an S-DSP echo state"),
          "the reason a carried state is left alone is reported");
  }

  std::printf("\n[1g] tracks beyond the S-DSP's eight voices are counted, not routed\n");
  {
    akao::Sequence wide = makeTracks(10);
    wide.tracks[0].events.insert(wide.tracks[0].events.begin(), makeControl(0xC2, 0, {}));
    wide.tracks[8].events.insert(wide.tracks[8].events.begin(), makeControl(0xC2, 0, {}));
    const snes::ReverbToEchoResult result = snes::reverbToEcho(wide, "ff4");
    Check(result.echo.routingMask == 0x01 && result.report.tracksRouted == 1,
          "a C2 on track 8 cannot set an EON bit; track 0 still routes (mask 0x01)");
    Check(diagnosticsContain(result.diagnostics, "beyond the S-DSP's eight voices"),
          "the un-routable track is named in the report");
  }
}

// =====================================================================================================
// SECTION [2] — the export: a PS1 model onto a real user snapshot (fixture-gated)
// =====================================================================================================
std::vector<std::uint8_t> readFile(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return {};
  return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(in)),
                                   std::istreambuf_iterator<char>());
}

bool hasReverbDepth(const akao::Sequence& sequence, int depth) {
  for (const akao::Track& track : sequence.tracks) {
    for (const akao::Event& event : track.events) {
      if (event.opcode != 0xEA) continue;
      const int found = static_cast<int>(event.raw[0]) | (static_cast<int>(event.raw[1]) << 8);
      if (found == depth) return true;
    }
  }
  return false;
}

// Re-import the exported file through the driver's own importer (the inverse of the encoder that wrote
// it). Returns false when the importer refuses, with the reason so a failure is diagnosable.
bool reimportExported(std::string_view id, const std::vector<std::uint8_t>& bytes, akao::Sequence* out,
                      std::string* why) {
  if (id == "ff4") {
    auto decoded = snes::decodeSpcToFf7(bytes, snes::SnesConvertOptions{});
    if (!decoded.ok()) {
      *why = decoded.error.detail;
      return false;
    }
    *out = std::move(decoded.value);
    return true;
  }
  if (id == "ff5") {
    auto decoded = snes::decodeFf5SpcToFf7(bytes, snes::Ff5ConvertOptions{});
    if (!decoded.ok()) {
      *why = decoded.error.detail;
      return false;
    }
    *out = std::move(decoded.value);
    return true;
  }
  auto parsed = snes::SpcSnapshot::fromBytes(bytes);
  if (!parsed.ok()) {
    *why = parsed.error.detail;
    return false;
  }
  auto decoded = snes::decodeFf6SpcToFf7(parsed.value, snes::Ff6ConvertOptions{});
  if (!decoded.ok()) {
    *why = decoded.error.detail;
    return false;
  }
  *out = std::move(decoded.value);
  return true;
}

void testExport(const char* id, const std::string& dir, const std::string& file,
                std::uint8_t expectedFeedback) {
  const std::string path = dir + "/" + file;
  const std::vector<std::uint8_t> baseBytes = readFile(path);
  if (baseBytes.empty()) {
    std::printf("  SKIP  %s: %s not present\n", id, path.c_str());
    return;
  }
  std::printf("\n[2] %s: a PS1 model exported onto %s\n", id, file.c_str());
  auto baseParsed = snes::SpcSnapshot::fromBytes(baseBytes);
  Check(baseParsed.ok(), std::string(id) + ": the base snapshot parses");
  if (!baseParsed.ok()) return;
  const snes::SpcSnapshot& base = baseParsed.value;

  const akao::Sequence model = makePs1EchoSequence();
  const auto exported = snes::exportSnesSpc(id, model, baseBytes, snes::SpcExportOptions{});
  Check(exported.ok(), std::string(id) + ": exportSnesSpc succeeds (" +
                           (exported.ok() ? std::string("ok") : exported.error.detail) + ")");
  if (!exported.ok()) return;
  Check(exported.value.spc.size() == snes::kSpcSnapshotSize,
        std::string(id) + ": the exported file is the 0x10200-byte container");

  auto outParsed = snes::SpcSnapshot::fromBytes(exported.value.spc);
  Check(outParsed.ok(), std::string(id) + ": the exported bytes parse as a .spc");
  if (!outParsed.ok()) return;
  const snes::SpcSnapshot& out = outParsed.value;

  // THE CONVERTED REGISTERS, not the base's unrelated ones. The base snapshot is from a real FF4/FF5/
  // FF6 song, so its echo block is some other song's settings; the export must replace them with the
  // conversion (docs/87 section 4).
  Check(out.dspReg(0x4D) == 0x01,
        std::string(id) + ": EON ($4D) is the converted mask 0x01, got 0x" +
            std::to_string(static_cast<unsigned>(out.dspReg(0x4D))));
  Check(out.dspReg(0x2C) == 127 && out.dspReg(0x3C) == 127,
        std::string(id) + ": EVOL L/R ($2C/$3C) are the converted 127 from the 0xEA depth");
  Check(out.dspReg(0x7D) == 5,
        std::string(id) + ": EDL ($7D) is the hardcoded 5 (80 ms), got " +
            std::to_string(static_cast<unsigned>(out.dspReg(0x7D))));
  Check(out.dspReg(0x0D) == expectedFeedback,
        std::string(id) + ": EFB ($0D) is the hardcoded target value, got " +
            std::to_string(static_cast<unsigned>(out.dspReg(0x0D))));
  Check(out.dspReg(0x0F) == 0x7F, std::string(id) + ": FIR tap 0 ($0F) is the identity 0x7F");
  bool otherTapsZero = true;
  for (int tap = 1; tap < 8; ++tap) {
    if (out.dspReg(static_cast<std::uint8_t>(0x0F + 0x10 * tap)) != 0) otherTapsZero = false;
  }
  Check(otherTapsZero, std::string(id) + ": FIR taps 1..7 are the identity's zeroes");
  Check((out.dspReg(0x6C) & 0x20u) == 0,
        std::string(id) + ": FLG bit 5 is cleared (the hardware's 'echo writes disabled' bit)");

  // The proof that the conversion replaced the base rather than re-writing it: the base's own echo
  // registers differ in at least one of the converted fields on every one of these fixtures.
  const bool baseDiffers = base.dspReg(0x4D) != 0x01 || base.dspReg(0x2C) != 127 ||
                           base.dspReg(0x0D) != expectedFeedback;
  Check(baseDiffers, std::string(id) +
                         ": the base snapshot's own echo registers really were different from the "
                         "converted ones (so this is not the unrelated block being kept)");

  // THE REPORT NAMES THE CONVERSION.
  const std::string text = diagnosticsText(exported.value.diagnostics);
  Check(text.find("reverb to echo (" + std::string(id) + ")") != std::string::npos,
        std::string(id) + ": the export report contains the conversion's own diagnostics");
  Check(text.find("PS1") != std::string::npos,
        std::string(id) + ": the export report says a PlayStation source was converted");
  Check(text.find("hardcoded") != std::string::npos,
        std::string(id) + ": the export report names the hardcoded target echo");

  // THE STREAM CARRIES THE CONVERTED VOLUME. Re-importing the exported file through each driver's own
  // importer must show a `0xEA ReverbDepth` of 10240: FF4's `$D4`, FF5's `$F5` and FF6's `$F2` are each
  // converted back into the model's depth by the very converter this writer inverts, so this asserts
  // both the command's presence and its scaled operand.
  akao::Sequence back;
  std::string why;
  const bool backOk = reimportExported(id, exported.value.spc, &back, &why);
  Check(backOk, std::string(id) + ": the exported bytes re-import through the driver's own importer" +
                    (backOk ? std::string() : " (" + why + ")"));
  if (backOk) {
    Check(hasReverbDepth(back, 10240),
          std::string(id) + ": the exported stream carries the converted volume (0xEA depth 10240)");
  }

  // A NON-FULL-SCALE depth pins the in-stream ARITHMETIC. 8062 * 127 / 10240 = 99.99, so the ROUNDED
  // operand is 100; each driver's decoder then reads it back through its own quantisation:
  //   ff4: lround(100 * 10240 / 127.0) = 8063 (`psxReverbFromEchoDelay` rounds)
  //   ff5/ff6: 100 * 10240 / 127 = 8062 (their converters truncate)
  // A truncating FF6 inverse (the pre-fix code wrote 99) or a truncating FF4 inverse would read back
  // 7983, so this fails on either regression.
  {
    akao::Sequence scaledModel = makePs1EchoSequence(8062);
    const auto scaledExport = snes::exportSnesSpc(id, scaledModel, baseBytes, snes::SpcExportOptions{});
    Check(scaledExport.ok(), std::string(id) + ": the non-full-scale depth model exports");
    if (scaledExport.ok()) {
      akao::Sequence scaledBack;
      std::string scaledWhy;
      const bool scaledOk = reimportExported(id, scaledExport.value.spc, &scaledBack, &scaledWhy);
      Check(scaledOk, std::string(id) + ": the non-full-scale export re-imports" +
                          (scaledOk ? std::string() : " (" + scaledWhy + ")"));
      if (scaledOk) {
        const int expectedDepth = std::string_view(id) == "ff4" ? 8063 : 8062;
        Check(hasReverbDepth(scaledBack, expectedDepth),
              std::string(id) + ": depth 8062 -> rounded operand 100 -> re-read as " +
                  std::to_string(expectedDepth) + " (the driver's own quantisation)");
      }
    }
  }
}

}  // namespace

int main() {
  std::printf("reverb_to_echo: PS1 reverb -> FF4/FF5/FF6 hardcoded echo conversion\n");

  testRoutingAndHardcodedSettings();
  testDrySongStaysDry();
  testMaximumDepthRule();
  testVolumeArithmeticAndFallback();
  testDeterminism();
  testRefusalsAndEdgeCases();

  // THE HOUSE-ECHO READOUT ACCESSOR (fixture-free): the ROM song list's ECHO dossier row states the
  // driver's measured geometry through this, so its values are pinned to the same numbers the
  // conversion bakes — the row used to print "EFB: 48 EVOL: 32", which matches no driver.
  {
    const snes::SnesHouseEcho ff4 = snes::snesHouseEchoFor("ff4");
    Check(ff4.present && ff4.delay == 5 && ff4.feedback == 0x46 && ff4.volume == 0x23,
          "ff4's house echo is EDL 5 (80ms), EFB 0x46, EVOL 0x23");
    const snes::SnesHouseEcho ff5 = snes::snesHouseEchoFor("ff5");
    Check(ff5.present && ff5.delay == 5 && ff5.feedback == 0x64 && ff5.volume == 0x19,
          "ff5's house echo is EDL 5 (80ms), EFB 0x64, EVOL 0x19");
    const snes::SnesHouseEcho ff6 = snes::snesHouseEchoFor("ff6");
    Check(ff6.present && ff6.delay == 5 && ff6.feedback == 0x64 && ff6.volume == 0x19,
          "ff6's house echo is EDL 5 (80ms), EFB 0x64, EVOL 0x19");
    Check(!snes::snesHouseEchoFor("ninspc").present,
          "a driver with no measured house echo reports present = false");
  }

  // The fixture-backed export section. Each driver is attempted when its fixture set is visible; the
  // test exits 3 (CTest SKIP) when NONE of them is, so a missing fixture is never reported as a pass.
  std::size_t fixturesUsed = 0;
  struct Fixture {
    const char* id;
    const char* dir;
    const char* file;
    std::uint8_t feedback;
  };
  const std::array<Fixture, 3> fixtures = {{
      {"ff4", kFf4Dir, "01 The Prelude.spc", 0x46},
      {"ff5", kFf5Dir, "101 Ahead on our Way.spc", 0x64},
      {"ff6", kFf6Dir, "ff6-316.spc", 0x64},
  }};
  for (const Fixture& fixture : fixtures) {
    if (!readFile(std::string(fixture.dir) + "/" + fixture.file).empty()) {
      ++fixturesUsed;
      testExport(fixture.id, fixture.dir, fixture.file, fixture.feedback);
    } else {
      std::printf("  SKIP  %s: no fixture (%s/%s)\n", fixture.id, fixture.dir, fixture.file);
    }
  }

  std::printf("\nreverb_to_echo: %d check(s), %d failure(s)\n", g_checks, g_failures);
  if (g_failures != 0) return 1;
  if (fixturesUsed == 0) {
    std::printf("reverb_to_echo: SKIP - no FF4/FF5/FF6 fixture set present; the export section did not run\n");
    return 3;
  }
  return 0;
}
