#include "akseq/hub/psx_realize.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <utility>

#include "akseq/codec/akao/akao_effect_map.h"
#include "akseq/codec/akao/akao_seq.h"

namespace akseq::hub {
namespace {

using codec::akao::Category;
using codec::akao::Event;
using codec::akao::Sequence;
using codec::akao::Track;

Event makeControl(std::int32_t tick, std::uint8_t opcode, const char* mnemonic, std::uint8_t value) {
  Event event;
  event.category = Category::Control;
  event.opcode = opcode;
  event.mnemonic = mnemonic;
  event.tick = tick;
  event.operandBytes = 1;
  event.raw = {value, 0, 0};
  event.operand = value;
  return event;
}

// The hub's namespaced instrument id is "<namespace>:art:<N>"; the realized ProgramChange needs N. A non-numeric id is
// named by the caller rather than guessed.
bool articulationOf(const std::string& instrumentId, std::uint8_t* out) {
  const std::string prefix = ":art:";
  const std::size_t at = instrumentId.rfind(prefix);
  if (at == std::string::npos) return false;
  const std::string digits = instrumentId.substr(at + prefix.size());
  if (digits.empty()) return false;
  int value = 0;
  for (const char digit : digits) {
    if (digit < '0' || digit > '9') return false;
    value = value * 10 + (digit - '0');
    if (value > 255) return false;
  }
  *out = static_cast<std::uint8_t>(value);
  return true;
}

}  // namespace

PsxRealizeResult realizePsxSequence(const HubScore& score, const PsxRealizeOptions& options) {
  PsxRealizeResult result;
  Sequence& sequence = result.sequence;
  sequence.driver = codec::akao::SourceDriver::Akao;
  sequence.ppqn = std::max(1, score.timing.ticksPerQuarter);

  // ---- tempo (the FF7 law: BPM = tempo / 214.998204, so the operand is the inverse, clamped to its 16 bits) --------
  // The tempo events go on the FIRST realized track, not on a separate master track: a synthetic extra track would
  // change the track numbering a projection sees back.
  std::vector<Event> tempoEvents;
  for (const HubTempoPoint& point : score.timing.tempoMap) {
    if (!(point.bpm > 0.0)) continue;
    const double raw = point.bpm * codec::akao::kFf7TempoDivisor;
    const std::uint16_t operand =
        static_cast<std::uint16_t>(std::clamp<long long>(static_cast<long long>(std::llround(raw)), 1, 65535));
    Event event;
    event.category = Category::Tempo;
    event.opcode = 0xE8;
    event.mnemonic = "Tempo";
    event.tick = point.tick;
    event.operandBytes = 2;
    event.raw = {static_cast<std::uint8_t>(operand & 0xFF), static_cast<std::uint8_t>((operand >> 8) & 0xFF), 0};
    event.operand = operand;
    tempoEvents.push_back(event);
    ++result.tempoPoints;
  }
  if (score.timing.ticksPerQuarter != sequence.ppqn) {
    result.report.push_back("psx realize: the hub's ticks-per-quarter was clamped to " + std::to_string(sequence.ppqn));
  }

  std::size_t fractionalPitches = 0;
  bool loopRealizedAny = false;
  // ---- tracks: notes + program changes (control/effect lanes are COUNTED and NAMED, never invented) ---------------
  for (const HubTrack& hubTrack : score.tracks) {
    Track& track = sequence.tracks.emplace_back();
    track.voiceKind = hubTrack.voiceKind == "percussion" ? codec::akao::VoiceKind::Percussion
                                                         : codec::akao::VoiceKind::Melodic;
    std::uint8_t lastArticulation = 0;
    bool hasArticulation = false;
    std::size_t articulationDropped = 0;
    for (const HubProgramChange& change : hubTrack.programs) {
      std::uint8_t articulation = 0;
      if (!articulationOf(change.instrumentId, &articulation)) {
        ++articulationDropped;
        continue;
      }
      track.events.push_back(makeControl(change.tick, 0xA1, "ProgramChange", articulation));
      ++result.programChanges;
      lastArticulation = articulation;
      hasArticulation = true;
    }
    if (articulationDropped > 0) {
      result.report.push_back("psx realize: " + std::to_string(articulationDropped) +
                              " program change(s) dropped on track " + std::to_string(hubTrack.id) +
                              ": the hub instrument id was not in the 'psx:art:<N>' form");
    }
    // THE LEVEL LANES (docs/189 C/D): volume/expression/pan and their fades become the AKAO model's own level commands,
    // and the per-track reverb send becomes `0xC2`/`0xC3`. The operands are the model's units (volume/expression 0..127,
    // pan 0..127 with 64 centre). TYPED lanes have no measured inverse here and stay NAMED at the end.
    for (const HubControlPoint& control : hubTrack.controls) {
      Event event;
      event.category = Category::Control;
      event.tick = std::max<std::int32_t>(0, control.tick);
      const auto level = [](double value) {
        return static_cast<std::uint8_t>(
            std::clamp<long long>(static_cast<long long>(std::llround(value * 127.0)), 0, 127));
      };
      const auto pan = [](double value) {
        return static_cast<std::uint8_t>(std::clamp<long long>(
            static_cast<long long>(std::llround((std::clamp(value, -1.0, 1.0) + 1.0) * 63.5)), 0,
            127));
      };
      switch (control.param) {
        case HubLevelParam::Volume:
          event.opcode = control.fadeTicks > 0 ? 0xA9 : 0xA3;
          event.mnemonic = control.fadeTicks > 0 ? "VolumeFade" : "Volume";
          event.raw[0] = level(control.value);
          event.operand = event.raw[0];
          event.operandBytes = 1;
          if (control.fadeTicks > 0) {
            event.raw[1] = static_cast<std::uint8_t>(std::min(control.fadeTicks, 255));
            event.operandBytes = 2;
          }
          break;
        case HubLevelParam::Expression:
          event.opcode = 0xA8;
          event.mnemonic = "Expression";
          event.raw[0] = level(control.value);
          event.operand = event.raw[0];
          event.operandBytes = 1;
          break;
        case HubLevelParam::Pan:
          event.opcode = control.fadeTicks > 0 ? 0xAB : 0xAA;
          event.mnemonic = control.fadeTicks > 0 ? "PanFade" : "Pan";
          event.raw[0] = pan(control.value);
          event.operand = event.raw[0];
          event.operandBytes = 1;
          if (control.fadeTicks > 0) {
            event.raw[1] = static_cast<std::uint8_t>(std::min(control.fadeTicks, 255));
            event.operandBytes = 2;
          }
          break;
        case HubLevelParam::ReverbSend:
          event.opcode = control.value > 0.5 ? 0xC2 : 0xC3;
          event.mnemonic = control.value > 0.5 ? "ReverbOn" : "ReverbOff";
          event.operandBytes = 0;
          event.operand = 0;
          break;
      }
      track.events.push_back(event);
      ++result.controlPointsRealized;
    }
    // LOOP STRUCTURE (docs/189 C/D): a COUNTED loop is AKAO's `0xC8 LoopStart` .. `0xC9 LoopUntil(count)` pair, per
    // track; the operand is the repeat count (the decoder's own law, and the Player's: "LoopStart (0xC8) .. LoopUntil
    // (0xC9, count) repeats its body count times, PER TRACK"). An INFINITE loop is a whole-song loop the decoder
    // expresses as a jump back to a visited address - not an inline pair - so it stays NAMED as not realized.
    bool loopRealized = false;
    if (score.timing.loop.kind == HubLoopKind::Counted && score.timing.loop.endTick > score.timing.loop.startTick) {
      Event loopStart;
      loopStart.category = Category::Loop;
      loopStart.opcode = 0xC8;
      loopStart.mnemonic = "LoopStart";
      loopStart.tick = score.timing.loop.startTick;
      loopStart.operandBytes = 0;
      Event loopUntil;
      loopUntil.category = Category::Loop;
      loopUntil.opcode = 0xC9;
      loopUntil.mnemonic = "LoopUntil";
      loopUntil.tick = score.timing.loop.endTick;
      loopUntil.operandBytes = 1;
      const long long count = std::clamp<long long>(score.timing.loop.executions, 1, 255);
      loopUntil.raw[0] = static_cast<std::uint8_t>(count);
      loopUntil.operand = static_cast<std::uint8_t>(count);
      track.events.push_back(loopStart);
      track.events.push_back(loopUntil);
      loopRealized = true;
      loopRealizedAny = true;
    }
    // THE TYPED LANES, AS APPROXIMATIONS THAT NAME THEMSELVES (docs/189 C/D): vibrato becomes `0xB4` (delay, rate code,
    // shape) + `0xB5` (depth) at its tick. The rate code uses the measured law (`rateHz = 6.25 / code`, so
    // `code = round(6.25 / rateHz)`); the depth byte is the hub's cents as written, and the FF7 render law is
    // PITCH-RELATIVE, so the excursion is not exactly the hub's - the report says "approximated". A pitch slide becomes
    // `0xA4` (length, signed semitones) relative to the nearest preceding note's pitch; the byte carries no cents, so the
    // report says "approximated". The ADSR envelope lane stays NOT realized (no measured hub -> ADSR-byte inverse).
    std::int32_t referencePitchTick = -1;
    double referencePitch = 60.0;
    for (const HubNote& hubNote : hubTrack.notes) {
      if (referencePitchTick < 0 || hubNote.startTick <= referencePitchTick) {
        referencePitchTick = hubNote.startTick;
        referencePitch = hubNote.pitch;
      }
    }
    for (const HubVibrato& vibrato : hubTrack.vibratos) {
      Event arm;
      arm.category = Category::Control;
      arm.opcode = 0xB4;
      arm.mnemonic = "Vibrato";
      arm.tick = std::max<std::int32_t>(0, vibrato.tick);
      arm.operandBytes = 3;
      arm.raw[0] = static_cast<std::uint8_t>(std::clamp(vibrato.delayTicks, 0, 255));
      const long long rateCode =
          vibrato.rateHz > 0.0 ? std::llround(6.25 / vibrato.rateHz) : 1;  // Player::kAkaoVibratoRate1Hz = 6.25
      arm.raw[1] = static_cast<std::uint8_t>(std::clamp<long long>(rateCode, 1, 255));
      arm.raw[2] = static_cast<std::uint8_t>(std::clamp(vibrato.shape, 0, 255));
      arm.operand = arm.raw[0];
      track.events.push_back(arm);
      Event depth;
      depth.category = Category::Control;
      depth.opcode = 0xB5;
      depth.mnemonic = "VibratoDepth";
      depth.tick = arm.tick;
      depth.operandBytes = 1;
      depth.raw[0] = static_cast<std::uint8_t>(
          std::clamp<long long>(static_cast<long long>(std::llround(vibrato.depthCents)), 0, 255));
      depth.operand = depth.raw[0];
      track.events.push_back(depth);
      ++result.vibratoPointsApproximated;
    }
    for (const HubPitchSlide& slide : hubTrack.slides) {
      Event event;
      event.category = Category::Control;
      event.opcode = 0xA4;
      event.mnemonic = "PitchSlide";
      event.tick = std::max<std::int32_t>(0, slide.tick);
      event.operandBytes = 2;
      const long long length = slide.durationTicks == 256 ? 0 : std::clamp<long long>(slide.durationTicks, 1, 255);
      event.raw[0] = static_cast<std::uint8_t>(length);
      const long long semitones =
          std::clamp<long long>(static_cast<long long>(std::llround(slide.endPitch - referencePitch)), -128, 127);
      event.raw[1] = static_cast<std::uint8_t>(static_cast<std::uint8_t>(static_cast<std::int8_t>(semitones)));
      event.operand = event.raw[0];
      track.events.push_back(event);
      ++result.slidePointsApproximated;
    }
    for (const HubNote& hubNote : hubTrack.notes) {
      Event event;
      event.category = Category::Note;
      event.opcode = 0;  // the model's players read category/key/duration, not this byte
      event.mnemonic = "Note";
      event.tick = std::max<std::int32_t>(0, hubNote.startTick);
      event.key = static_cast<int>(std::lround(hubNote.pitch));
      if (static_cast<double>(event.key) != hubNote.pitch) ++fractionalPitches;
      event.duration = std::max<std::int32_t>(1, hubNote.durationTicks);
      event.deltaTime = event.duration;
      track.events.push_back(event);
      ++result.notes;
    }
    std::sort(track.events.begin(), track.events.end(),
              [](const Event& a, const Event& b) { return a.tick < b.tick; });
    track.endTick = static_cast<std::int32_t>(hubTrack.endTick);
    track.reachedEnd = true;
    Event end;
    end.category = Category::End;
    end.opcode = 0xFF;
    end.mnemonic = "End";
    end.tick = hubTrack.endTick;
    end.offset = 0;
    track.events.push_back(end);
    (void)lastArticulation;
    (void)hasArticulation;
    // THE ADSR ENVELOPE LANE has no measured hub -> ADSR-byte inverse yet: counted and named below.
    result.controlPointsDropped += hubTrack.envelopes.size();
  }
  if (sequence.tracks.empty()) sequence.tracks.emplace_back();  // a tempo-only score still needs a track
  {
    Track& first = sequence.tracks.front();
    first.events.insert(first.events.end(), tempoEvents.begin(), tempoEvents.end());
    std::sort(first.events.begin(), first.events.end(),
              [](const Event& a, const Event& b) { return a.tick < b.tick; });
  }
  sequence.noteCount = result.notes;

  // ---- named gaps ------------------------------------------------------------------------------------------------
  if (fractionalPitches > 0) {
    result.report.push_back(
        "psx realize: " + std::to_string(fractionalPitches) +
        " note pitch(es) carried cents and were quantized to the nearest key (the AKAO note byte is a key; the "
        "residual would have to ride in the articulation's fine tune)");
  }
  if (result.vibratoPointsApproximated > 0 || result.slidePointsApproximated > 0) {
    result.report.push_back(
        "psx realize: APPROXIMATED (named): " + std::to_string(result.vibratoPointsApproximated) +
        " vibrato point(s) (the FF7 depth law is pitch-relative, so the cents are not exact) and " +
        std::to_string(result.slidePointsApproximated) +
        " pitch-slide point(s) ('0xA4' carries integer semitones, not the hub's cents)");
  }
  if (result.controlPointsDropped > 0) {
    result.report.push_back("psx realize: " + std::to_string(result.controlPointsRealized) +
                            " level lane point(s) realized; " + std::to_string(result.controlPointsDropped) +
                            " envelope lane point(s) NOT realized (named): no measured hub -> ADSR-byte inverse");
  } else if (result.controlPointsRealized > 0) {
    result.report.push_back("psx realize: " + std::to_string(result.controlPointsRealized) +
                            " level lane point(s) realized; the envelope lane is empty");
  }
  if (score.echo.has_value()) {
    result.report.push_back("psx realize: NOT realized (named): the hub carries an S-DSP echo state; the PS1 model's "
                            "song-level effect is the SPU reverb preset, not this state");
  }
  if (score.timing.loop.kind == HubLoopKind::Counted && loopRealizedAny) {
    result.report.push_back("psx realize: the counted loop (" +
                            std::to_string(score.timing.loop.executions) + " execution(s), ticks " +
                            std::to_string(score.timing.loop.startTick) + ".." +
                            std::to_string(score.timing.loop.endTick) + ") is realized as 0xC8/0xC9 per track");
  } else if (score.timing.loop.kind != HubLoopKind::None) {
    result.report.push_back("psx realize: NOT realized (named): the hub's loop structure (kind " +
                            std::string(hubLoopKindName(score.timing.loop.kind)) + ", ticks " +
                            std::to_string(score.timing.loop.startTick) + ".." +
                            std::to_string(score.timing.loop.endTick) +
                            ") - an infinite loop is a jump the inline event model does not express");
  }
  result.report.push_back("psx realize: " + std::to_string(sequence.tracks.size()) + " track(s), " +
                          std::to_string(result.notes) + " note(s), " +
                          std::to_string(result.programChanges) + " program change(s), " +
                          std::to_string(result.tempoPoints) + " tempo point(s); the " +
                          std::to_string(options.sourceDriverId.size()) + "-byte source id is stamped for provenance");
  result.ok = !sequence.tracks.empty();
  return result;
}

}  // namespace akseq::hub
