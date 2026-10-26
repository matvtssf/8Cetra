// Akao Sequencer — PlayStation reverb → the target SNES driver's hardcoded echo.
//
// The contract, the rules (routing / volume / hardcoded settings / the preset index) and the doc conflicts
// are stated with their citations in `reverb_to_echo.h`; this file is the implementation of exactly those
// rules. The numbers below are the same numbers the header's table cites, and each is commented with the
// measurement it comes from so the two cannot drift apart silently.
#include "akseq/codec/snes/reverb_to_echo.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <string>
#include <vector>

namespace akseq::codec::snes {
namespace {

using akseq::codec::akao::Sequence;
using akseq::codec::akao::Track;

// The model's full-wet depth (chip::kPsxReverbDepthFullWet, spu_reverb.h). Named here rather than
// included from `chip/` so this codec module stays free of a chip-layer link dependency; the value is
// pinned by the converters and by the tests that compare against them.
constexpr int kFullWetDepth = 10240;

// One target driver's HARDCODED echo, from the measured corpus. `fallbackVolume` is used only when the
// song routes echo but never writes a depth cue. `preset` and `citation` are report text.
struct TargetSetting {
  std::string_view id;
  std::uint8_t delay;           // EDL, 16 ms units
  std::uint8_t feedback;        // EFB, 1/128 units
  std::uint8_t fallbackVolume;  // EVOL, 0..127
  const char* game;             // "FF4" / "FF5" / "FF6"
  const char* preset;           // one-sentence description of the hardcoded echo
  const char* citation;         // the document and section the numbers come from
  const char* firNote;          // why the FIR is the target's set 0 / a static identity
  const char* operandConflict;  // the decoder-vs-docs note for this driver, or "" when there is none
};

// FF4: docs/31 §2.3 and §5.2 - EDL 5 in 67/67, EFB 0x46 in 61/67, EVOL 0x23 in 62/67, FIR identity in
// 65/67 (the four sets at ARAM $1891 are song data; set 1 is selected by two songs).
// FF5: docs/44 §5.2.1 - EDL 5 in every template, EFB 0x64 in 43/57 (the modal configuration), EVOL 0x19
// in 25/57, FIR set 0 in 56/56.
// FF6: docs/50 §9.2-§9.3 - EDL 5 constant across every measured trace, EFB 0x64 the modal template,
// EVOL 0x19 the modal value; the FIR is animated (105..325 tap vectors per song), so a static identity
// filter is the honest fallback and the diagnostic says so.
constexpr TargetSetting kTargets[] = {
    {kReverbToEchoFf4Id,
     5,
     0x46,
     0x23,
     "FF4",
     "FF4 hardcoded echo: EDL 5 (80 ms), EFB 0x46, EVOL fallback 0x23, FIR set 0 (identity); docs/31 2.3, 5.1, 5.2",
     "docs/31 2.3 and 5.2",
     "FF4's four FIR coefficient sets at ARAM $1891 are song data (set 0 = identity in 65/67 snapshots, "
     "set 1 in the two songs whose sequence selects it), not derivable from a PS1 preset, so set 0 is "
     "written (docs/31 5.1)",
     "docs/31 5.1 and its measured Prelude (D4 operand 0x46 = 70, EVOL register 0x23 = 35) read FF4's "
     "$D4 operand as 0..255 halved by the driver; the decoder (akao_snes_v1.cpp case 0xD4) reads it as "
     "a 0..127 EVOL. This conversion follows the decoder, so the in-stream $D4 operands stay in the "
     "decoder's units"},
    {kReverbToEchoFf5Id,
     5,
     0x64,
     0x19,
     "FF5",
     "FF5 hardcoded echo: EDL 5 (80 ms), EFB 0x64, EVOL fallback 0x19, FIR set 0 (identity); docs/44 5.2.1",
     "docs/44 5.2.1",
     "FF5's four FIR sets are byte-identical to FF4's and set 0 (identity) is selected in 56/56 songs, "
     "so set 0 is written (docs/44 5.2.1)",
     "docs/44 5.2 and docs/77 1 say FF5's $F5 operand is halved by the driver (0..255); the decoder "
     "(akao_snes_v3_convert.cpp case 0xF5) reads it as a 0..127 EVOL. This conversion follows the "
     "decoder, so the in-stream $F5 operands stay in the decoder's units"},
    {kReverbToEchoFf6Id,
     5,
     0x64,
     0x19,
     "FF6",
     "FF6 hardcoded echo: EDL 5 (80 ms), EFB 0x64, EVOL fallback 0x19, static identity FIR; docs/50 9.2-9.3",
     "docs/50 9.2 and 9.3",
     "FF6 has no fixed FIR sets: its filter is animated (105..325 distinct tap vectors per song, "
     "docs/50 9.3), which no single PS1 preset can reproduce, so a static identity FIR is the honest "
     "fallback (named here rather than presented as the cartridge's filter)",
     ""},
};

[[nodiscard]] const TargetSetting* targetFor(std::string_view id) {
  for (const TargetSetting& target : kTargets) {
    if (target.id == id) return &target;
  }
  return nullptr;
}

[[nodiscard]] std::string depthText(int depth) {
  char buffer[32];
  std::snprintf(buffer, sizeof(buffer), "%d", depth);
  return std::string(buffer);
}

[[nodiscard]] std::string hex2(std::uint8_t value) {
  char buffer[16];
  std::snprintf(buffer, sizeof(buffer), "0x%02X", static_cast<unsigned>(value));
  return std::string(buffer);
}

// EVOL from a full-wet depth, the EXACT inverse of the converters' `depth = operand * 10240 / 127`
// (FF5/FF6) and of `chip::psxReverbFromEchoDelay`'s `lround(volume * 10240 / 127)` (FF4).
[[nodiscard]] std::uint8_t evolFromDepth(int depth) {
  const int clamped = std::clamp(depth, 0, kFullWetDepth);
  const long scaled = std::lround(static_cast<double>(clamped) * 127.0 / static_cast<double>(kFullWetDepth));
  return static_cast<std::uint8_t>(std::clamp(scaled, 0L, 127L));
}

[[nodiscard]] akseq::codec::akao::SnesEchoState targetEcho(const TargetSetting& target) {
  akseq::codec::akao::SnesEchoState echo;
  echo.delay = target.delay;
  echo.feedback = target.feedback;
  echo.volume = target.fallbackVolume;
  echo.fir = {0x7F, 0, 0, 0, 0, 0, 0, 0};  // the target's set 0: identity, +127/128
  echo.routingMask = 0;
  echo.enabled = false;
  return echo;
}

}  // namespace

SnesHouseEcho snesHouseEchoFor(std::string_view targetDriverId) {
  SnesHouseEcho echo;
  const TargetSetting* target = targetFor(targetDriverId);
  if (target == nullptr) return echo;
  echo.present = true;
  echo.delay = target->delay;
  echo.feedback = target->feedback;
  echo.volume = target->fallbackVolume;
  return echo;
}

ReverbToEchoResult reverbToEcho(const Sequence& sequence, std::string_view targetDriverId) {
  ReverbToEchoResult result;
  result.report.psxReverbType = sequence.reverbType;
  result.report.targetDriverId = std::string(targetDriverId);

  const TargetSetting* target = targetFor(targetDriverId);
  if (target == nullptr) {
    result.diagnostics.push_back(
        "reverb to echo: the target driver \"" + std::string(targetDriverId) +
        "\" has no hardcoded S-DSP echo setting in this build; the known ids are ff4, ff5 and ff6. No "
        "state was produced");
    return result;
  }
  result.report.chosenPreset = target->preset;

  // A MODEL THAT ALREADY CARRIES AN S-DSP STATE IS NOT A PS1-REVERB SOURCE. That state came from a real
  // .spc capture or from a converter's measured corpus state; docs/87 section 6.4(6) makes it the
  // authority, and overwriting it with a conversion of the PS1 preset would be the defect this module
  // exists to avoid in the other direction.
  if (sequence.snesEcho.present) {
    result.diagnostics.push_back(
        "reverb to echo (" + std::string(targetDriverId) +
        "): the model already carries an S-DSP echo state (source: \"" +
        (sequence.snesEcho.source.empty() ? std::string("unstated") : sequence.snesEcho.source) +
        "\"); that state is the authority and no PS1-reverb conversion was applied (docs/87 6.4(6))");
    return result;
  }

  akseq::codec::akao::SnesEchoState echo = targetEcho(*target);

  // --- 1. the scan: routing (union over the song), the loudest depth, and the PS1 preset index ------
  bool anyReverbEvent = false;
  int tracksBeyondVoices = 0;
  int depthCues = 0;
  int maxDepth = 0;
  std::uint8_t routingMask = 0;
  int tracksRouted = 0;
  for (std::size_t trackIndex = 0; trackIndex < sequence.tracks.size(); ++trackIndex) {
    const Track& track = sequence.tracks[trackIndex];
    bool trackAsksForEcho = false;
    for (const akseq::codec::akao::Event& event : track.events) {
      if (event.opcode == 0xC2) {  // ReverbOn: this track's echo send
        anyReverbEvent = true;
        trackAsksForEcho = true;
      } else if (event.opcode == 0xEA) {  // ReverbDepth: the model's reverb amount (u16 operand)
        ++depthCues;
        anyReverbEvent = true;
        const int depth = static_cast<int>(event.raw[0]) | (static_cast<int>(event.raw[1]) << 8);
        if (depth > 0) trackAsksForEcho = true;
        maxDepth = std::max(maxDepth, depth);
      }
    }
    if (!trackAsksForEcho) continue;
    if (trackIndex < 8) {
      routingMask = static_cast<std::uint8_t>(routingMask | (1u << trackIndex));
      ++tracksRouted;
    } else {
      ++tracksBeyondVoices;
    }
  }
  result.report.songUsedReverb = anyReverbEvent;
  result.report.tracksRouted = tracksRouted;
  result.report.routingMask = routingMask;
  result.report.maxDepth = maxDepth;

  echo.routingMask = routingMask;
  echo.enabled = anyReverbEvent && routingMask != 0;

  // --- 2. a dry PS1 song stays dry ---------------------------------------------------------------
  if (!anyReverbEvent) {
    echo.present = false;
    echo.enabled = false;
    echo.volume = 0;
    echo.routingMask = 0;
    result.report.evol = 0;
    result.diagnostics.push_back(
        "reverb to echo (" + std::string(targetDriverId) +
        "): the song carries no reverb event (no 0xC2 ReverbOn and no 0xEA ReverbDepth greater than "
        "zero), so the conversion is dry: EON 0x00, EVOL 0, FLG echo writes disabled. A dry PS1 song "
        "must not acquire an echo");
    return result;
  }

  // --- 3. EVOL, full-wet depth on the S-DSP's 0..127 scale ----------------------------------------
  //
  // The fallback is used only when the song carries NO depth cue at all. A cue of zero is a real
  // statement that the wet path is to be silent, so it converts to EVOL 0 rather than being read as
  // "no volume information" and replaced by the target's default.
  if (depthCues > 0) {
    const std::uint8_t evol = evolFromDepth(maxDepth);
    echo.volume = evol;
    result.report.evol = evol;
    result.report.volumeFromDepth = true;
    std::string line =
        "reverb to echo (" + std::string(targetDriverId) + "): EVOL " + depthText(evol) +
        " of 127 from the loudest 0xEA depth " + depthText(maxDepth) + " of " + depthText(kFullWetDepth) +
        " (full wet): lround(" + depthText(maxDepth) + " * 127 / " + depthText(kFullWetDepth) + ") = " +
        depthText(evol) + "; " + depthText(depthCues) + " depth cue(s) seen";
    if (depthCues > 1) {
      line +=
          ". The MAXIMUM is used because the S-DSP's EVOL is one chip-global register while the PS1 "
          "song may vary the depth per track, so the maximum is the loudest the effect ever gets (the "
          "same union rule the EON mask uses)";
    }
    result.diagnostics.push_back(line);
  } else {
    echo.volume = target->fallbackVolume;
    result.report.evol = target->fallbackVolume;
    result.report.volumeFromDepth = false;
    result.diagnostics.push_back(
        "reverb to echo (" + std::string(targetDriverId) +
        "): the song routes the echo but carries no 0xEA depth cue, so " + std::string(target->game) +
        "'s measured default EVOL " + hex2(target->fallbackVolume) + " (" +
        depthText(target->fallbackVolume) + "/127) is used (" + target->citation + ")");
  }

  // --- 4. the state the caller writes ------------------------------------------------------------
  echo.present = true;
  echo.source = std::string(target->game) + " echo conversion from PS1 reverb (hardcoded " +
                target->game + " echo: EDL " + depthText(target->delay) + ", EFB " +
                hex2(target->feedback) + ", FIR set 0; " + target->citation + ")";
  if (routingMask == 0) {
    echo.enabled = false;
    result.diagnostics.push_back(
        "reverb to echo (" + std::string(targetDriverId) +
        "): the song has reverb events but no track they can route (every one of them is beyond the "
        "S-DSP's eight voices), so the state is disabled: EON 0x00, FLG echo writes disabled");
  }

  // --- 5. the preset index is reported, not mapped ----------------------------------------------
  result.diagnostics.push_back(
      "reverb to echo (" + std::string(targetDriverId) + "): the PS1 reverb preset index is " +
      depthText(static_cast<int>(sequence.reverbType)) +
      "; it is PS1 room character and was NOT mapped to an S-DSP setting (the S-DSP has one 80 ms delay "
      "line, a feedback and an 8-tap filter). " + target->firNote);

  // --- 6. the report's own sentences ----------------------------------------------------------
  {
    char line[640];
    std::snprintf(line, sizeof(line),
                  "reverb to echo (%s): %d track(s) routed to the echo (EON %s); EVOL %u/127; EDL %u "
                  "(16 ms units = 80 ms), EFB %s, FIR set 0 (identity 7F 00 ...), FLG echo writes %s; "
                  "hardcoded %s echo from %s",
                  std::string(targetDriverId).c_str(), tracksRouted, hex2(routingMask).c_str(),
                  static_cast<unsigned>(echo.volume), static_cast<unsigned>(echo.delay),
                  hex2(echo.feedback).c_str(), echo.enabled ? "enabled" : "disabled", target->game,
                  target->citation);
    result.diagnostics.push_back(line);
  }
  if (tracksBeyondVoices > 0) {
    result.diagnostics.push_back(
        "reverb to echo (" + std::string(targetDriverId) + "): " + depthText(tracksBeyondVoices) +
        " track(s) beyond the S-DSP's eight voices carried echo commands; they cannot have an EON bit "
        "and were not routed (the exporter writes the first eight tracks)");
  }
  // THE DOC CONFLICTS THIS CONVERSION DEPENDS ON, printed with the numbers so the arithmetic can be
  // checked from the report rather than from a comment. The decoder's reading is the one followed (see
  // the header), which is the project's standing rule for a docs-vs-decoder disagreement.
  if (target->operandConflict[0] != '\0') {
    result.diagnostics.push_back("reverb to echo (" + std::string(targetDriverId) +
                                 "): doc conflict, recorded: " + target->operandConflict);
  }
  // THE STATE IS THE RESULT. `echo` was built above (present at step 4, routing/volume at steps 1/3,
  // geometry/FIR from the target table); it is copied into the returned value HERE, at the single exit
  // for a produced state -- the early returns above (unknown target, a model that already carries an
  // S-DSP state, a dry song) deliberately return the default-constructed `result.echo`, whose
  // `present == false` is their correct answer.
  result.echo = echo;
  return result;
}

}  // namespace akseq::codec::snes
