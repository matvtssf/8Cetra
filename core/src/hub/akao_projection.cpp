// Akao Sequencer — the shared AKAO-model -> hub projection, with the PSX and SNES adapters on top
// (docs/156 increments 4 and 5).
//
// The timing/note/track walk is identical for both families because the decoded model is: the differences are
// the sample encoding/rate the bank rows describe, the S-DSP echo state (SNES only), and the driver-specific
// lanes that are named as not projected. Keeping one walk means the two adapters cannot drift on what a note
// is, which is exactly the class of bug the hub exists to prevent.

#include "akseq/hub/psx_projection.h"
#include "akseq/hub/adsr_time_law.h"
#include "akseq/hub/articulation_envelope.h"
#include "akseq/hub/echo_units.h"

#include <map>
#include "akseq/hub/snes_projection.h"

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/edit/effect_lanes.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/lfo_forms.h"
#include "akseq/play/loop_alignment.h"  // RateTuningShift, rateTuningShift (the stored-rate fold)
#include "akseq/play/resonant_filter.h"
#include "akseq/play/timeline_expand.h"

#include <algorithm>
#include <cstdint>
#include <set>
#include <string>
#include <vector>

namespace akseq::hub {
namespace {

// DOES THE BANK'S OWN MAP ANSWER THIS PROGRAM? `AkaoBank::articulationForProgram` falls back to
// `program % articulationCount`, so "it returned a row" says nothing about whether the map knows the program.
bool programCoveredByBank(const play::AkaoBank& bank, int program) noexcept {
  if (program < 0) return false;
  const std::size_t index = static_cast<std::size_t>(program);
  if (index < bank.programMap.size()) {
    const std::int32_t mapped = bank.programMap[index];
    return mapped >= 0 && static_cast<std::size_t>(mapped) < bank.articulations.size();
  }
  // A bank with NO map is the ordinal convention (a hand-built or auto bank): row i is program i.
  return bank.programMap.empty() && index < bank.articulations.size();
}


constexpr double kFreqV1 = 0x43D1;
constexpr double kClockPer8 = 33868800.0 / 8.0;

double bpmFromAkaoPeriod(std::uint16_t period, std::int32_t ppqn) {
  if (period == 0 || ppqn <= 0) return 0.0;
  const double periodUnits = static_cast<double>(ppqn) * 65536.0 * (kFreqV1 / kClockPer8);
  return static_cast<double>(period) * 60.0 / periodUnits;
}

bool bankAvailable(const play::AkaoBank* bank) {
  return bank != nullptr && !bank->articulations.empty();
}

std::string sampleIdOf(std::size_t articulation) {
  return "psx:smp:" + std::to_string(articulation);
}

struct FamilyProfile {
  const char* label = "psx";
  bool snes = false;
};

std::string articulationSampleEncoding(const play::AkaoArticulation& articulation,
                                       const FamilyProfile& profile) {
  if (!profile.snes) return "psx_adpcm";
  return articulation.sourceBrrBytes > 0 ? "brr" : "psx_adpcm";
}

std::uint32_t articulationSampleRate(const play::AkaoArticulation& articulation,
                                     const FamilyProfile& profile) {
  // The S-DSP runs at 32 kHz and its BRR rows are stored at that rate; a non-BRR row in an SNES bank was
  // converted by the bank builder, so its PSX ADPCM form is 44.1 kHz.
  if (profile.snes) return articulation.sourceBrrBytes > 0 ? 32000 : 44100;
  return 44100;
}

double measureSustainDecaySeconds(std::uint8_t sustainLevelNibble,
                                  std::uint8_t sustainRate,
                                  std::uint8_t sustainMode) {
  const std::array<std::uint8_t, 8> probeFields{
      0x00u,
      0x0Fu,
      static_cast<std::uint8_t>(sustainLevelNibble & 0x0Fu),
      sustainRate,
      0x06u,
      0x00u,
      sustainMode,
      0x04u};
  return play::measurePsxEnvelope(probeFields).sustainDecaySeconds;
}

double measureReleaseSeconds(std::uint8_t sustainLevelNibble,
                             std::uint8_t releaseRate,
                             std::uint8_t releaseMode) {
  const std::array<std::uint8_t, 8> probeFields{
      0x00u,
      0x00u,
      static_cast<std::uint8_t>(sustainLevelNibble & 0x0Fu),
      0x7Fu,
      static_cast<std::uint8_t>(releaseRate & 0x1Fu),
      0x00u,
      0x00u,
      releaseMode};
  return play::measurePsxEnvelope(probeFields).releaseSeconds;
}

bool needsPerTrackExpansion(const codec::akao::Sequence& sequence) noexcept {
  bool hasAnyInfinite = false;
  bool hasLoopSig = false;
  std::int32_t globalC8 = -1;
  std::int32_t globalC9 = -1;
  int globalCount = -1;
  std::int32_t maxNonLoopEndTick = 0;
  for (const codec::akao::Track& track : sequence.tracks) {
    int c9Count = 0;
    bool trackHasInfinite = false;
    std::vector<std::int32_t> stackC8;
    std::int32_t trackLastC9 = -1;
    for (const codec::akao::Event& event : track.events) {
      if (event.category == codec::akao::Category::Note ||
          event.category == codec::akao::Category::Control ||
          event.category == codec::akao::Category::Tempo) {
        maxNonLoopEndTick = std::max(maxNonLoopEndTick, event.tick + std::max(0, event.duration));
        if (trackLastC9 >= 0 && event.tick >= trackLastC9) return true;
      }
      if (event.opcode == 0xF0) return true;
      if (event.opcode == 0xC8) {
        stackC8.push_back(event.tick);
      } else if (event.opcode == 0xC9) {
        ++c9Count;
        if (c9Count > 1) return true;
        const std::int32_t start = stackC8.empty() ? 0 : stackC8.back();
        if (!stackC8.empty()) stackC8.pop_back();
        const int count = (event.operand & 0xFF) == 0 ? 256 : (event.operand & 0xFF);
        if (!hasLoopSig) {
          hasLoopSig = true;
          globalC8 = start;
          globalC9 = event.tick;
          globalCount = count;
        } else if (start != globalC8 || event.tick != globalC9 || count != globalCount) {
          return true;
        }
        trackLastC9 = event.tick;
      } else if (event.opcode == 0xCA) {
        trackHasInfinite = true;
        hasAnyInfinite = true;
        if (!stackC8.empty()) stackC8.pop_back();
      }
    }
    if (c9Count > 0 && trackHasInfinite) return true;
  }
  if (hasLoopSig && maxNonLoopEndTick > globalC9) return true;
  if (hasAnyInfinite) {
    for (const codec::akao::Track& track : sequence.tracks) {
      std::int32_t caTick = -1;
      for (const codec::akao::Event& event : track.events) {
        if (event.opcode == 0xCA) caTick = event.tick;
      }
      if (caTick >= 0 && caTick < maxNonLoopEndTick) return true;
    }
  }
  return false;
}

double akaoLfoRateHzForProjection(int code, int shape) noexcept {
  const play::LfoForm* form = play::lfoForm(static_cast<unsigned>(shape));
  const double loopLength =
      (form != nullptr && form->count > 3 && form->count - 3 > form->loopStart)
          ? static_cast<double>(form->count - 3 - form->loopStart)
          : 39.0;
  return (6.25 * 39.0) / (static_cast<double>(code <= 0 ? 1 : code) * loopLength);
}

// ---- THE N64 (EAD AudioSeq) VIBRATO LAW (docs/245) -----------------------------------------
//
// An `n64` source's 0xB4/0xB5 events carry the SOURCE's own bytes (vibdelay/vibfreq/vibdepth operands),
// not the FF7 clock/table the same opcodes mean for an AKAO document. The two families' law, from the
// decompilations (OoT/MM: zeldaret/oot src/audio/internal/effects.c Audio_GetVibratoFreqScale; SM64:
// n64decomp/sm64 src/audio/effects.c get_vibrato_freq_scale):
//
//   per Audio_ProcessNotes call:  time += rate_internal;  index = (time >> 10) & 0x3F
//     OoT/MM: pitchChange = 64-entry sine, multiplier bounded by d and 1/d, d = 1 + depth_internal/4096
//             depth_internal = vibdepth*8  ->  a sine of +/-1200*log2(d) cents:
//             peak-to-peak = 2400*log2(1 + vibdepth/512)
//     SM64:   pitchChange = the folded gVibratoCurve triangle in -120..120,
//             ratio = 1 + (depth_internal/4096) * (2^(p/127) - 1), depth_internal = vibdepth*8
//   rate_internal = vibfreq*32 (channel default 0x800 = vibfreq 64)
//   the update clock is fixed in real time (independent of tempo):
//     OoT/MM ticksPerUpdate 3 at the NTSC frame, the tempo law's own maxTempo 10770/60 = 179.5 calls/s
//     SM64 4 updates per 60 Hz frame = 240 calls/s (docs/165 §9; docs/166 §4.3)
//
// The model's `shape` operand doubles as the family selector for an n64 source: 0 = the OoT/MM sine,
// 1 = the SM64 folded triangle. (For every other source shape stays the AKAO LFO form index.)
constexpr double kN64OotVibratoCallsPerSecond = 179.5;   // maxTempo 10770 / 60
constexpr double kN64Sm64VibratoCallsPerSecond = 240.0;  // 4 updates per 60 Hz frame

double n64VibratoRateHz(int rateOperand, int shape) noexcept {
  const double calls = shape == 1 ? kN64Sm64VibratoCallsPerSecond : kN64OotVibratoCallsPerSecond;
  return static_cast<double>(rateOperand) * 32.0 * calls / 65536.0;
}

// Peak-to-peak cents for a vibdepth byte.
double n64VibratoDepthCents(int depthByte, int shape) noexcept {
  if (depthByte <= 0) return 0.0;
  if (shape == 1) {
    const double extent = static_cast<double>(depthByte) / 512.0;  // depth_internal/4096, *8
    const double hi = 1.0 + extent * (std::pow(2.0, 120.0 / 127.0) - 1.0);
    const double lo = 1.0 + extent * (std::pow(2.0, -120.0 / 127.0) - 1.0);
    return 1200.0 * std::log2(hi / lo);
  }
  return 2400.0 * std::log2(1.0 + static_cast<double>(depthByte) / 512.0);
}

// The common walk. `echo` is filled only for the SNES profile when the model carries S-DSP state.
HubScore projectCommon(const codec::akao::Sequence& sequence, const play::AkaoBank* bank,
                       const FamilyProfile& profile, const std::string& sourceDriver,
                       const std::string& sourceName, const std::string& sourceContainer,
                       const std::string& decodedAt, bool nativeAnchor,
                       std::vector<std::string>& report, std::size_t* projectedArticulations,
                       int* driverLanesNamed, const akseq::edit::NoteVelocities* velocities) {
  HubScore score;
  score.provenance.sourceDriver = sourceDriver;
  score.provenance.sourceName = sourceName;
  score.provenance.sourceContainer = sourceContainer;
  score.provenance.decodedAt = decodedAt;
  score.provenance.nativeAnchor = nativeAnchor;
  score.timing.ticksPerQuarter = sequence.ppqn > 0 ? sequence.ppqn : codec::akao::kPpqn;

  int notes = 0;
  int ties = 0;
  int controls = 0;
  int pitchEvents = 0;
  int vibratoEvents = 0;
  int adsrEvents = 0;
  int pitchSlides = 0;
  int expressionDecays = 0;
  int programChanges = 0;
  int programsUncovered = 0;
  int noAttackProgramChanges = 0;
  int projectedLevelPoints = 0;
  int projectedVibratos = 0;
  int filterCutoffPoints = 0;
  int filterResonancePoints = 0;
  int projectedSlides = 0;
  int projectedEnvelopes = 0;
  int projectedTypedPoints = 0;
  // THE DRUM KITS the walk resolves (0xEC). One hub instrument per kit table, appended after the bank's own
  // instruments; the tracks' program timelines name them, which is what makes a drum track exportable at all.
  int drumNotesProjected = 0;
  int drumKeysUnused = 0;
  int transposeEvents = 0;
  int velocityNotes = 0;
  std::vector<std::pair<std::uint32_t, std::string>> drumKitInstruments;
  std::set<std::size_t> noAttackArticulations;
  std::int32_t lengthTicks = 0;
  // The SNES drivers' `$F2 EchoVolume` (model 0xEA): the song rewrites the global EVOL register mid-song.
  std::vector<HubEchoVolumePoint> echoVolumePoints;

  const bool expandPerTrack = needsPerTrackExpansion(sequence);
  play::ExpandedTimeline expanded;
  std::int32_t maxTrackEndTick = 0;
  for (const codec::akao::Track& t : sequence.tracks) {
    maxTrackEndTick = std::max(maxTrackEndTick, t.endTick);
    for (const codec::akao::Event& ev : t.events) {
      maxTrackEndTick = std::max(maxTrackEndTick, ev.tick + std::max(0, ev.duration));
    }
  }
  if (expandPerTrack) expanded = play::buildExpandedTimeline(sequence);

  for (std::size_t trackIndex = 0; trackIndex < sequence.tracks.size(); ++trackIndex) {
    codec::akao::Track expandedTrack;
    if (expandPerTrack && trackIndex < expanded.tracks.size()) {
      expandedTrack = sequence.tracks[trackIndex];
      expandedTrack.events = expanded.tracks[trackIndex].events;
      for (const codec::akao::Event& ev : expandedTrack.events) {
        expandedTrack.endTick = std::max(expandedTrack.endTick, ev.tick + std::max(0, ev.duration));
      }
      // When a track ends with a single 1-pass `0xC8..0xC9(1)` loop whose body is shorter than the song's
      // shared `maxTrackEndTick` (e.g. an endless track left at 1 pass by `nesToAkao`'s intro guard when a
      // sibling track has an intro), repeat the loop body up to `maxTrackEndTick` so the shorter track does
      // not fall silent after its first pass.
      int c8Count = 0;
      int c9Count = 0;
      std::int32_t c8Tick = 0;
      std::int32_t c9Tick = -1;
      int c9Passes = 0;
      for (const codec::akao::Event& ev : sequence.tracks[trackIndex].events) {
        if (ev.opcode == 0xC8) {
          ++c8Count;
          c8Tick = ev.tick;
        } else if (ev.opcode == 0xC9) {
          ++c9Count;
          c9Tick = ev.tick;
          c9Passes = (ev.operand & 0xFF) == 0 ? 256 : (ev.operand & 0xFF);
        } else if (ev.opcode == 0xCA) {
          c9Count = 99;
        }
      }
      const std::int32_t bodyTicks = c9Tick - c8Tick;
      if (c8Count <= 1 && c9Count == 1 && c9Passes == 1 && c8Tick == 0 && bodyTicks > 0 &&
          c9Tick < maxTrackEndTick) {
        std::vector<codec::akao::Event> bodyEvents;
        for (const codec::akao::Event& ev : expandedTrack.events) {
          if (ev.tick >= c8Tick && ev.tick < c9Tick) bodyEvents.push_back(ev);
        }
        for (std::int32_t offset = bodyTicks; c8Tick + offset < maxTrackEndTick; offset += bodyTicks) {
          for (codec::akao::Event copy : bodyEvents) {
            copy.tick += offset;
            if (copy.tick >= maxTrackEndTick) continue;
            if (copy.category == codec::akao::Category::Note &&
                copy.tick + copy.duration > maxTrackEndTick) {
              copy.duration = maxTrackEndTick - copy.tick;
            }
            expandedTrack.events.push_back(copy);
            expandedTrack.endTick =
                std::max(expandedTrack.endTick, copy.tick + std::max(0, copy.duration));
          }
        }
      }
    }
    const codec::akao::Track& source =
        (expandPerTrack && trackIndex < expanded.tracks.size()) ? expandedTrack : sequence.tracks[trackIndex];
    // THE N64 VELOCITY IS CARRIED TWICE (docs/200 §200.5.1). The N64 import bakes each note's source velocity
    // into a synthetic 0xA8 Expression AND stores the same velocity in the note's own `velocity` field. The
    // projector copies both into the hub (HubNote::velocity and an Expression control point), so the Player and
    // every MIDI/SF2 target applied `(v/127)^2 * (v/127)` - a cubic attenuation that measured -20..-49 dB. When
    // this track's expression lane is ONLY that bake (every note states a velocity and no 0xA9 fade exists), the
    // note velocity is the one carrier and the synthetic 0xA8 points are redundant. A driver/author's own
    // expression lane (no per-note velocity, or an explicit fade) keeps its points.
    bool n64VelocityOnlyExpression = false;
    if (sourceDriver == "n64") {
      bool hasVelocityNote = false;
      bool hasExpressionFade = false;
      for (const codec::akao::Event& candidate : source.events) {
        if (candidate.category == codec::akao::Category::Note && candidate.velocity > 0) {
          hasVelocityNote = true;
        } else if (candidate.opcode == 0xA9) {
          hasExpressionFade = true;
        }
      }
      n64VelocityOnlyExpression = hasVelocityNote && !hasExpressionFade;
    }
    HubTrack track;
    track.id = static_cast<int>(trackIndex);
    track.voiceKind = source.voiceKind == codec::akao::VoiceKind::Percussion ? "percussion" : "melodic";
    track.endTick = source.endTick;
    lengthTicks = std::max(lengthTicks, source.endTick);
    double lastNotePitch = 60.0;
    double lastNoteTranspose = 0.0;
    double pitchSlideOffset = 0.0;
    // THE 0xD8 TUNING REGISTER (docs/221 follow-up): IT's E/F and volume-column pitch bends are baked as
    // 0xD8 events (the model's persistent tuning byte, raw/128 octave), and this walk used to ignore them, so
    // the hub/engine heard none of those bends while the Player path did. `tuningSemitones` is the value in
    // force; a note is emitted with a zero-duration pitch slide when it is non-zero because the engine resets
    // its pitch delta at every note-on, and a 0xD8 change emits one for the sounding note.
    double tuningSemitones = 0.0;
    std::map<std::int32_t, std::uint8_t> attackRates;
    std::map<std::int32_t, std::uint8_t> decayShifts;
    std::map<std::int32_t, std::uint8_t> releaseRates;
    std::uint8_t sustainLevelNibble = 0x0Fu;
    std::uint8_t sustainRateInForce = 0x7Fu;
    std::uint8_t sustainModeInForce = 0x01u;
    bool sustainModeExplicit = false;
    std::uint8_t releaseRateInForce = 0x06u;
    std::uint8_t releaseModeInForce = 0x00u;
    // SLUR STATE (HubNote::slurred): 0xCC opens a slur/legato span and 0xCD closes it. The decoder already used
    // this flag to keep the note's full written length (no two-tick cut), so the only thing the hub was missing
    // was the connection itself - and without it an export has to guess whether two notes are one voice.
    bool slurActive = false;
    bool legatoActive = false;
    bool legatoOnSeen = false;
    // THE DRUM KIT IN FORCE (0xEC/0xED) and the melodic program to restore at 0xED. The model carries the kits
    // (Sequence::drumKits, decoded at import); the hub had no representation, so a drum track projected as
    // notes with NO instrument - and every hub-driven engine and every MIDI/SF2 export played a piano there.
    int activeKit = -1;
    std::string lastMelodicInstrumentId;
    int lastMelodicProgram = -1;
    std::size_t activeMelodicArticulation = 0;
    bool hasMelodicArticulation = false;
    bool sawDrumNote = false;
    // THE TRANSPOSE IN FORCE (0xC0). The Player keeps it as a per-track offset and every later note sounds at
    // key + transpose (player.cpp: `transposeOfTrack`, applied through the render pitch). The hub's pitch IS the
    // SOUNDING pitch, so it has to be folded into the notes here - otherwise every hub target - the engines and
    // both export files - plays the untransposed key, which is the "octaves are off" class of report. The
    // fraction is Lufia's sixteenth-of-a-semitone second operand; every AKAO source states whole semitones.
    int transposeSemitones = 0;
    int transposeSixteenths = 0;
    const auto currentTranspose = [&]() {
      return static_cast<double>(transposeSemitones) + static_cast<double>(transposeSixteenths) / 16.0;
    };
    // Emit an instant pitch update for the sounding voice, coalescing consecutive 0-duration updates at the same
    // tick so simultaneous 0xC0 Transpose + 0xD8 Tuning writes (N64 pitch-bend carry) land as a single step.
    const auto emitInstantPitchSlide = [&](std::int32_t tick, double endPitch) {
      if (!track.slides.empty() && track.slides.back().tick == tick && track.slides.back().durationTicks == 0) {
        track.slides.back().endPitch = endPitch;
        return;
      }
      HubPitchSlide slide;
      slide.tick = tick;
      slide.durationTicks = 0;
      slide.endPitch = endPitch;
      track.slides.push_back(slide);
      ++projectedSlides;
      ++projectedTypedPoints;
    };
    bool reverbOn = false;
    double reverbDepth = 1.0;
    // THE FILTER'S CHANNEL ENABLE (docs/220 §6d). Conker's CC33 is BOTH the enable and the resonance amount
    // (`n_cspctrl.c`: a voice filters only while the amount is non-zero), so a key-tracked lane has to carry
    // that state: without it a CC33=0 passage still filtered at the last corner.
    bool filterOn = false;
    std::int32_t lastFilterCutoffEventTick = -1;
    std::int32_t lastFilterResonanceEventTick = -1;
    // A LANE POINT STATES THE WHOLE ENVELOPE (articulation_envelope.h). A stream writes ONE field at a time
    // (0xAD attack rate, 0xAE decay, 0xAF sustain level, 0xB2 release), so a point must start as the envelope
    // already in force - not as a default-constructed lane, whose `sustainLevel = 0` made every one of those
    // commands project "decay to silence" and rendered the family 20-30 dB under the hardware.
    const auto envelopeAt = [&track](std::int32_t tick) -> HubAdsrLane& {
      for (HubAdsrLane& lane : track.envelopes) {
        if (lane.tick == tick) return lane;
      }
      HubAdsrLane carried = hub::envelopeLaneInForce(track.envelopes, tick);
      carried.tick = tick;
      track.envelopes.push_back(carried);
      return track.envelopes.back();
    };
    for (std::size_t eventIndex = 0; eventIndex < source.events.size(); ++eventIndex) {
      const codec::akao::Event& event = source.events[eventIndex];
      lengthTicks = std::max(lengthTicks, event.tick + std::max(0, event.duration));
      switch (event.category) {
        case codec::akao::Category::Note: {
          if (event.key < 0) break;
          HubNote note;
          note.startTick = event.tick;
          note.durationTicks = codec::akao::audibleTicksOfNote(source, eventIndex);
          note.pitch = static_cast<double>(event.key);
          double noteTranspose = 0.0;
          if (activeKit < 0 || static_cast<std::size_t>(activeKit) >= sequence.drumKits.size() ||
              !bankAvailable(bank)) {
            noteTranspose = currentTranspose();
            note.pitch += noteTranspose;
          }
          note.velocity = (event.operandBytes >= 1 && event.operand > 0)
                              ? std::clamp(static_cast<double>(event.operand) / 127.0, 0.0, 1.0)
                              : 1.0;
          // THE SOURCE'S OWN VELOCITY FIELD. The N64/NDS/MIDI importers keep the source accent here because
          // the canonical model has no velocity byte of its own and the Player reads its note velocity from
          // the operand instead, so this field is free to carry the source fact for the hub and the exports.
          if (event.velocity > 0) {
            note.velocity = std::clamp(static_cast<double>(event.velocity) / 127.0, 0.0, 1.0);
            ++velocityNotes;
          }
          // THE DRIVER'S PER-NOTE VELOCITY SIDE TABLE WINS (IT/MIDI/N64/NDS). The AKAO model has no
          // velocity byte, so those families keep it in a table keyed by this same event offset; applying it
          // here - while the source event is still in hand - is what makes the hub (and therefore both
          // exports) carry the source's real accents instead of a flat 127.
          if (velocities != nullptr && velocities->hasAny(static_cast<std::uint8_t>(trackIndex))) {
            const int velocity = velocities->get(static_cast<std::uint8_t>(trackIndex), event.offset);
            if (velocity != akseq::edit::NoteVelocities::kDefault) {
              note.velocity = std::clamp(
                  static_cast<double>(velocity) / static_cast<double>(akseq::edit::NoteVelocities::kMax),
                  0.0, 1.0);
              if (event.velocity <= 0) ++velocityNotes;
            }
          }
          note.slurred = slurActive;
          if (activeKit >= 0 && static_cast<std::size_t>(activeKit) < sequence.drumKits.size() &&
              bankAvailable(bank)) {
            // A DRUM NOTE IS NOT A PITCH (player.cpp): the octave is ignored and the note's position within its
            // octave selects one of the kit's twelve records. The hub states the SELECTOR KEY (24 + record), which
            // is the key the engine's key-selected-drum path reads; an unused record is silence, never a melodic
            // fallback, and it stays a note with no matching region rather than inventing a sound.
            const int drumKey = ((event.key % 12) + 12) % 12;
            note.pitch = static_cast<double>(24 + drumKey);
            const codec::akao::Sequence::DrumRecord& record =
                sequence.drumKits[static_cast<std::size_t>(activeKit)]
                    .records[static_cast<std::size_t>(drumKey)];
            if (!record.used) ++drumKeysUnused;
            sawDrumNote = true;
            ++drumNotesProjected;
          }
          lastNotePitch = note.pitch;
          lastNoteTranspose = noteTranspose;
          pitchSlideOffset = 0.0;
          // Any 0xC0/0xD8 update that arrived earlier at `note.startTick` (before this note-on) already takes
          // effect on `note.pitch` and the `tuningSemitones` slide below, rather than applying a stale slide
          // computed relative to the previous note.
          while (!track.slides.empty() && track.slides.back().tick == note.startTick &&
                 track.slides.back().durationTicks == 0) {
            track.slides.pop_back();
            --projectedSlides;
            --projectedTypedPoints;
          }
          // THE NOTE INHERITS THE TUNING REGISTER. The engine zeroes its per-track pitch delta at each
          // note-on, so a non-zero 0xD8 in force needs its own zero-duration slide on this note; otherwise
          // every note after a bend would key on at the untuned pitch.
          if (tuningSemitones != 0.0 && (activeKit < 0 || !bankAvailable(bank))) {
            HubPitchSlide tuned;
            tuned.tick = note.startTick;
            tuned.durationTicks = 0;
            tuned.endPitch = note.pitch + tuningSemitones;
            track.slides.push_back(tuned);
            ++projectedSlides;
            ++projectedTypedPoints;
          }
          track.notes.push_back(note);
          ++notes;
          // Instrument initial filter defaults (IT `IFC`/`IFR` bit 7 set): applied at non-slurred note-on
          // before any pattern `Zxx` on the same tick (`lastFilter*EventTick` ensures a same-tick pattern
          // command still wins even though `eventRank` orders 0xE1/0xE2 ahead of Category::Note).
          if (!note.slurred &&
              (event.initialFilterCutoff >= 0 || event.initialFilterResonance >= 0)) {
            const double itMaxCutoff = play::ResonantFilter::itCutoffHzForValue(127.0);
            const bool hasPrev = !track.filters.empty();
            const double prevCutoffHz = hasPrev ? track.filters.back().cutoffHz : itMaxCutoff;
            const double prevResonance = hasPrev ? track.filters.back().resonance : 0.0;
            const bool prevEnabled = hasPrev ? track.filters.back().enabled : false;
            double nextCutoffHz = prevCutoffHz;
            double nextResonance = prevResonance;
            if (event.initialFilterCutoff >= 0 && lastFilterCutoffEventTick != note.startTick) {
              nextCutoffHz = play::ResonantFilter::itCutoffHzForValue(
                  std::clamp(static_cast<double>(event.initialFilterCutoff), 0.0, 127.0));
            }
            if (event.initialFilterResonance >= 0 && lastFilterResonanceEventTick != note.startTick) {
              nextResonance = std::clamp(static_cast<double>(event.initialFilterResonance) / 127.0, 0.0, 1.0);
            }
            const bool nextEnabled = !(nextCutoffHz >= itMaxCutoff - 0.5 && nextResonance <= 0.0);
            const bool changed = !hasPrev ? nextEnabled
                                          : (std::abs(nextCutoffHz - prevCutoffHz) > 0.01 ||
                                             std::abs(nextResonance - prevResonance) > 1e-6 ||
                                             nextEnabled != prevEnabled);
            if (changed) {
              HubFilterPoint point;
              point.tick = note.startTick;
              point.cutoffHz = nextCutoffHz;
              point.resonance = nextResonance;
              point.enabled = nextEnabled;
              if (!track.filters.empty() && track.filters.back().tick == note.startTick) {
                track.filters.back() = point;
              } else {
                track.filters.push_back(point);
                ++projectedTypedPoints;
              }
            }
          }
          break;
        }
        case codec::akao::Category::Tie:
          ++ties;
          break;
        case codec::akao::Category::Tempo: {
          if (event.opcode == 0xE8) {
            const std::uint16_t period = static_cast<std::uint16_t>(event.operand & 0xFFFF);
            const double bpm = bpmFromAkaoPeriod(period, score.timing.ticksPerQuarter);
            if (bpm > 0.0) score.timing.tempoMap.push_back(HubTempoPoint{event.tick, bpm});
          }
          break;
        }
        case codec::akao::Category::Meter: {
          if (event.opcode == 0xFD && event.raw[0] > 0 && event.raw[1] > 0) {
            const int denominator = (score.timing.ticksPerQuarter * 4) / event.raw[0];
            score.timing.meterMap.push_back(
                HubMeterPoint{event.tick, event.raw[1], denominator > 0 ? denominator : 4});
          }
          break;
        }
        case codec::akao::Category::Control: {
          ++controls;
          // THE SLUR SPAN (HubNote::slurred): these two bytes are the driver's own legato switch, not a level.
          if (event.opcode == 0xCC) slurActive = true;
          else if (event.opcode == 0xCD) slurActive = false;
          // AKAO full-length-note mode (0xD0 LegatoOn / 0xD1 LegatoOff).
          if (event.opcode == 0xD0) {
            legatoActive = true;
            legatoOnSeen = true;
          } else if (event.opcode == 0xD1) {
            legatoActive = false;
          }
          // DRUM KIT ON (0xEC) / OFF (0xED): the operand is a sequence-relative offset to a kit table in the
          // overlay, decoded into `sequence.drumKits` at import. The hub states the kit as a PROGRAM CHANGE whose
          // instrument id names the kit, so the program timeline answers "which instrument is sounding" for every
          // drum note; 0xED restores the melodic program that was in force.
          if (event.opcode == 0xEC) {
            const auto relative = static_cast<std::int16_t>(event.raw[0] | (event.raw[1] << 8));
            const std::int64_t target = static_cast<std::int64_t>(event.offset) + 3 + relative;
            int kitIndex = -1;
            for (std::size_t k = 0; k < sequence.drumKits.size(); ++k) {
              if (target >= 0 && sequence.drumKits[k].target == static_cast<std::uint32_t>(target)) {
                kitIndex = static_cast<int>(k);
                break;
              }
            }
            if (kitIndex >= 0) {
              activeKit = kitIndex;
              const auto kitTarget = static_cast<std::uint32_t>(target);
              const std::string kitId = "psx:kit:" + std::to_string(kitTarget);
              bool known = false;
              for (const auto& [existingTarget, existingId] : drumKitInstruments) {
                (void)existingId;
                if (existingTarget == kitTarget) known = true;
              }
              if (!known) drumKitInstruments.emplace_back(kitTarget, kitId);
              HubProgramChange change;
              change.tick = event.tick;
              change.program = -1;
              change.instrumentId = kitId;
              track.programs.push_back(std::move(change));
              ++programChanges;
            }
          } else if (event.opcode == 0xED) {
            activeKit = -1;
            if (!lastMelodicInstrumentId.empty()) {
              HubProgramChange change;
              change.tick = event.tick;
              change.program = lastMelodicProgram;
              change.instrumentId = lastMelodicInstrumentId;
              track.programs.push_back(std::move(change));
              ++programChanges;
            }
          }
          if (event.opcode == 0xC0) {
            // TRANSPOSE: the Player keeps it as a per-track offset and every later note sounds at key +
            // transpose, and also applies it immediately to any currently sounding voice (used by N64's
            // 0xC0+0xD8 multi-semitone pitch-bend carry). The hub's pitch is the SOUNDING pitch, so the
            // offset is folded into future notes AND emitted as a slide relative to the sounding note's own
            // `lastNoteTranspose` (and clears `pitchSlideOffset` because 0xC0 is absolute).
            transposeSemitones = static_cast<int>(static_cast<std::int8_t>(event.raw[0]));
            transposeSixteenths = event.operandBytes >= 2 ? static_cast<int>(event.raw[1] & 0x0F) : 0;
            pitchSlideOffset = 0.0;
            ++transposeEvents;
            if (!track.notes.empty() &&
                (activeKit < 0 || static_cast<std::size_t>(activeKit) >= sequence.drumKits.size() ||
                 !bankAvailable(bank))) {
              emitInstantPitchSlide(event.tick,
                                    lastNotePitch + (currentTranspose() - lastNoteTranspose) + tuningSemitones);
            }
          }
          // PROGRAM ASSIGNMENT (schema v1, docs/189 P2): 0xA1's single operand byte is the
          // articulation/program number, and the id matches the instrument namespace this projection builds
          // below. 0xF2 (ProgramChangeNoAttack) selects a trimmed no-attack instrument (pre-loop trimmed).
          if (event.opcode == 0xA1 || event.opcode == 0xF2) {
            const bool noAttack = event.opcode == 0xF2;
            if (noAttack) ++noAttackProgramChanges;
            HubProgramChange change;
            change.tick = event.tick;
            change.program = (event.operandBytes == 0 && event.operand > 0) ? event.operand : static_cast<int>(event.raw[0]);
            if (bank != nullptr && !bank->empty()) {
              const std::size_t row = bank->articulationForProgram(change.program, sequence.id);
              const bool hasPreLoop =
                  noAttack && row < bank->articulations.size() &&
                  bank->articulations[row].spuLoop > bank->articulations[row].spuStart;
              if (hasPreLoop) {
                noAttackArticulations.insert(row);
                change.instrumentId = "psx:art:noatk:" + std::to_string(row);
              } else {
                change.instrumentId = "psx:art:" + std::to_string(row);
              }
              const bool owaOverride =
                  sequence.id == 82 && bank->programMap.empty() && change.program >= 53 &&
                  change.program <= 58 && bank->articulations.size() >= 99;
              if (!programCoveredByBank(*bank, change.program) && !owaOverride) ++programsUncovered;
            } else {
              change.instrumentId = "psx:art:" + std::to_string(change.program);
            }
            const std::string melodicInstrumentId = change.instrumentId;
            const int melodicProgram = change.program;
            track.programs.push_back(std::move(change));
            ++programChanges;
            // What 0xED restores: the melodic program in force before the track went onto a kit.
            lastMelodicInstrumentId = melodicInstrumentId;
            lastMelodicProgram = melodicProgram;
            // THE ROW'S OWN ENVELOPE, seeded where the program takes effect (articulation_envelope.h): the
            // bank's articulation carries the S-DSP pair the cartridge's table holds, and without it the
            // engine sounds every note with whatever partial commands the stream happened to write.
            if (bank != nullptr && !bank->empty()) {
              const std::size_t row = bank->articulationForProgram(melodicProgram, sequence.id);
              if (row < bank->articulations.size()) {
                activeMelodicArticulation = row;
                hasMelodicArticulation = true;
                const play::AkaoArticulation& art = bank->articulations[row];
                sustainLevelNibble = static_cast<std::uint8_t>(art.adsrFields[2] & 0x0Fu);
                sustainRateInForce = art.adsrFields[3];
                sustainModeInForce = art.adsrFields[6];
                sustainModeExplicit = false;
                releaseRateInForce = static_cast<std::uint8_t>(art.adsrFields[4] & 0x1Fu);
                releaseModeInForce = art.adsrFields[7];
                HubAdsrLane seeded = hub::envelopeLaneFromArticulation(art);
                seeded.tick = event.tick;
                // A lane point already at this tick (a command that arrived first) keeps its own statement.
                bool alreadyPresent = false;
                for (const HubAdsrLane& lane : track.envelopes) {
                  if (lane.tick == event.tick) {
                    alreadyPresent = true;
                    break;
                  }
                }
                if (!alreadyPresent) track.envelopes.push_back(seeded);
                ++projectedEnvelopes;
              }
            }
          }
          // THE LEVEL LANES ARE PROJECTED (docs/189 P2b): the AKAO model's own level commands become hub control
          // points, in the same units the realization writes back - volume/expression 0..127, pan 0..127 with 64 as the
          // centre, and a fade's target plus its length from 0xA9/0xAB. The typed lanes stay NAMED below.
          {
            const auto pushLevel = [&](HubLevelParam param, double value, std::int32_t fadeTicks) {
              HubControlPoint point;
              point.tick = event.tick;
              point.param = param;
              point.value = value;
              point.fadeTicks = fadeTicks;
              track.controls.push_back(point);
              ++projectedLevelPoints;
            };
            const auto unit = [](std::uint8_t raw) {
              return std::clamp(static_cast<double>(raw) / 127.0, 0.0, 1.0);
            };
            // THE REALIZATION'S OWN PAN LAW, INVERTED: realize writes round((value+1)*63.5), so raw/63.5 - 1 is the
            // exact inverse (centre 64 -> ~0.00787, which rounds straight back to 64). A symmetric /64 centre made
            // raw 127 round-trip as 126, which made an unedited hub bake look edited.
            const auto panUnit = [](std::uint8_t raw) {
              return std::clamp(static_cast<double>(raw) / 63.5 - 1.0, -1.0, 1.0);
            };
            switch (event.opcode) {
              case 0xA3: pushLevel(HubLevelParam::Volume, unit(event.raw[0]), 0); break;
              case 0xA8:
                if (!n64VelocityOnlyExpression) {
                  pushLevel(HubLevelParam::Expression, unit(event.raw[0]), 0);
                } else {
                  // THE N64 IMPORT BAKES EACH NOTE'S VELOCITY INTO A SAME-TICK 0xA8 AS WELL AS
                  // `HubNote::velocity`; THAT copy is redundant and dropping it prevents a cubic gain.
                  // ONLY DROP IT WHILE IT STILL MATCHES ITS NOTE'S VELOCITY. A point the user edited in
                  // the Volume tab (for example 100 -> 20 while the note stays 100) must survive; the old
                  // track-wide flag discarded every 0xA8 on the track, so the edit changed nothing audible.
                  bool redundantImportBake = false;
                  for (const codec::akao::Event& noteEvent : source.events) {
                    if (noteEvent.category != codec::akao::Category::Note) continue;
                    if (noteEvent.tick != event.tick || noteEvent.velocity <= 0) continue;
                    // THE N64 BAKE IS SQUARED (`round(127*(v/127)^2)`, n64_import.cpp bakedExpression): compare
                    // the 0xA8 byte with the VALUE THE IMPORT WOULD HAVE WRITTEN, not only the raw velocity.
                    // The old single comparison matched only v=127, so every other note kept both carriers
                    // and the Player applied the square twice (the [11g] pin in tests/n64_import.cpp).
                    const double normalised = static_cast<double>(noteEvent.velocity) / 127.0;
                    const int baked = static_cast<int>(std::lround(127.0 * normalised * normalised));
                    if (static_cast<int>(event.raw[0]) == noteEvent.velocity ||
                        static_cast<int>(event.raw[0]) == baked) {
                      redundantImportBake = true;
                      break;
                    }
                  }
                  if (!redundantImportBake) {
                    pushLevel(HubLevelParam::Expression, unit(event.raw[0]), 0);
                  }
                }
                break;
              case 0xAA: pushLevel(HubLevelParam::Pan, panUnit(event.raw[0]), 0); break;
              // 0xA9 ExpressionFade / 0xAB PanFade carry raw[0] = LENGTH and raw[1] = TARGET (the Player's own
              // operand order); the fade length goes to the hub point's fadeTicks and the target to its value. AKAO has
              // no volume fade, so a 0xA9 point projects as Expression (the closest level path).
              case 0xA9:
                pushLevel(HubLevelParam::Expression, unit(event.raw[1]),
                          event.raw[0] == 0 ? 256 : static_cast<std::int32_t>(event.raw[0]));
                break;
              case 0xAB:
                pushLevel(HubLevelParam::Pan, panUnit(event.raw[1]),
                          event.raw[0] == 0 ? 256 : static_cast<std::int32_t>(event.raw[0]));
                break;
              case 0xC2:
                reverbOn = true;
                pushLevel(HubLevelParam::ReverbSend, reverbDepth, 0);
                break;
              case 0xC3:
                reverbOn = false;
                pushLevel(HubLevelParam::ReverbSend, 0.0, 0);
                break;
              case 0xEA:
                if (event.operandBytes >= 2) {
                  const int depth = static_cast<int>(event.raw[0]) | (static_cast<int>(event.raw[1]) << 8);
                  reverbDepth = std::clamp(static_cast<double>(depth) / 10240.0, 0.0, 1.0);
                  if (profile.snes) {
                    echoVolumePoints.push_back(HubEchoVolumePoint{event.tick, reverbDepth});
                  }
                  if (reverbOn) {
                    if (!track.controls.empty() &&
                        track.controls.back().param == HubLevelParam::ReverbSend &&
                        track.controls.back().tick == event.tick) {
                      track.controls.back().value = reverbDepth;
                    } else {
                      pushLevel(HubLevelParam::ReverbSend, reverbDepth, 0);
                    }
                  }
                }
                break;
              default: break;
            }
          }
          // THE TYPED LANES ARE PROJECTED TOO (docs/189 P2b): the measured AKAO commands become hub vibrato/slide/
          // envelope points. The inverse laws are the realization's own: the vibrato RATE code maps through the measured
          // 6.25/Hz law, a slide's signed semitones are applied to the last projected note's pitch, and the envelope
          // rate fields map to seconds through `adsr_time_law` (the chip Ramp simulation). Tremolo has no hub lane in
          // schema v1 and the mode commands are not carried - both stay NAMED in the report.
          switch (event.opcode) {
            // THE RESONANT LOW-PASS (2026-11-28): the model's tracker-filter commands become the hub's filter
            // lane, which is what makes the lane CENTRAL - an Impulse Tracker module and Conker's own driver reach
            // the same statement, and the engine that sounds it needs to know nothing about either format.
            //
            // 0xE1 carries the tracker's cutoff 0..127 (0 = lowest, 127 = fully open). The tracker's own table is
            // not linear in Hz, so the projection states a documented geometric curve (100 Hz .. ~20 kHz over
            // 0..127, i.e. 7.64 octaves) and the hub point keeps `cutoffHz`, never the raw byte: a target that
            // states its own curve converts from Hz, not from another format's numbering.
            case akseq::codec::akao::kFilterCutoffOpcode: {
              lastFilterCutoffEventTick = event.tick;
              HubFilterPoint point;
              point.tick = event.tick;
              const double value = std::clamp(static_cast<double>(event.raw[0]), 0.0, 127.0);
              const bool isIt = sourceDriver == "it";
              // A KEY-TRACKED SOURCE STATES NO FREQUENCY (docs/220 §6d). Conker's CC34 is an offset in
              // semitones from 64 at the sounding sample's base key: `440 * 2^((key - keyBase + CC34 - 64)/12)`
              // Hz. The hub's key-tracked form is exactly that - `cutoffHz` zero, `cutoffSemitones` the offset -
              // so the engine resolves it per voice, the same way the N64 renderer does. The old 100 Hz..20 kHz
              // curve here invented a frequency the source never stated and could not follow the note.
              const bool keyTracked = sourceDriver == "n64";
              point.cutoffHz = isIt ? play::ResonantFilter::itCutoffHzForValue(value)
                                    : (keyTracked ? 0.0
                                                  : 100.0 * std::pow(2.0, value / 127.0 * 7.6438561897747247));
              if (keyTracked) point.cutoffSemitones = value - 64.0;
              // A RESONANCE MOVE AT THE SAME TICK has already pushed its point: carry the value over.
              if (!track.filters.empty() && track.filters.back().tick == point.tick) {
                point.resonance = track.filters.back().resonance;
              } else if (!track.filters.empty()) {
                // AND A CUTOFF MOVE STATES ONLY THE CUTOFF. Resonance is channel state in IT: a Zxx sweep that
                // follows a Z8x command keeps that resonance until another resonance command changes it. Left
                // at zero, every cutoff cell reset the resonance and the resonance never landed on an ordinary
                // module (the owner's report: "the cutoff is working" but "it still sounds like the resonance
                // isn't landing"). The mirror of the resonance branch's cutoff carry, and the reason both
                // fields are carried forward on a partial move.
                point.resonance = track.filters.back().resonance;
              }
              // In IT (WAV.MIX), cutoff=127 with resonance=0 is bypassed; any cutoff<127 or resonance>0 filters.
              // A key-tracked source's enable is its own channel state (CC33), not a property of the cutoff.
              point.enabled =
                  isIt ? !(value >= 127.0 && point.resonance <= 0.0) : (keyTracked ? filterOn : true);
              if (!track.filters.empty() && track.filters.back().tick == point.tick) {
                track.filters.back() = point;
              } else {
                track.filters.push_back(point);
                ++projectedTypedPoints;
              }
              ++filterCutoffPoints;
              break;
            }
            case akseq::codec::akao::kFilterResonanceOpcode: {
              lastFilterResonanceEventTick = event.tick;
              const bool isIt = sourceDriver == "it";
              const bool keyTracked = sourceDriver == "n64";
              const int rawAmount = static_cast<int>(event.raw[0]);
              if (keyTracked) filterOn = rawAmount > 0;  // CC33: the enable AND the amount
              const double itMaxCutoff = play::ResonantFilter::itCutoffHzForValue(127.0);
              const double resonance =
                  std::clamp(static_cast<double>(rawAmount) / 127.0, 0.0, 1.0);
              if (!track.filters.empty() && track.filters.back().tick == event.tick) {
                track.filters.back().resonance = resonance;
                track.filters.back().enabled =
                    isIt ? !(resonance <= 0.0 && track.filters.back().cutoffHz >= itMaxCutoff - 0.5)
                         : (keyTracked ? filterOn : true);
              } else {
                HubFilterPoint point;
                point.tick = event.tick;
                point.resonance = resonance;
                // A RESONANCE MOVE STATES ONLY THE RESONANCE. The cutoff it applies to is the one already in
                // force, so the point must carry that cutoff forward. Leaving `cutoffHz`/`cutoffSemitones` at
                // zero made the engine read the key-tracked form (0 semitones = the note's own pitch), i.e. a
                // Z8x resonance change RETUNED the filter to the note instead of adding resonance to the
                // current corner. Measured before this fix: a cutoff at 1,444 Hz followed by a resonance move
                // produced a second point with cutoff 0.
                if (!track.filters.empty()) {
                  point.cutoffHz = track.filters.back().cutoffHz;
                  point.cutoffSemitones = track.filters.back().cutoffSemitones;
                  point.enabled =
                      isIt ? !(resonance <= 0.0 && point.cutoffHz >= itMaxCutoff - 0.5)
                           : (keyTracked ? filterOn : (track.filters.back().enabled || resonance > 0.0));
                } else {
                  // IT's filter starts fully open (cutoff 127, the bypass value when resonance == 0); a
                  // resonance command with no cutoff yet states the open corner, and only non-zero resonance
                  // switches it on. A key-tracked source starts at its own channel default instead: CC34 0,
                  // i.e. 64 semitones below the sample's base key.
                  point.cutoffHz = isIt ? itMaxCutoff : (keyTracked ? 0.0 : 20000.0);
                  point.cutoffSemitones = keyTracked ? -64.0 : 0.0;
                  point.enabled = keyTracked ? filterOn : (resonance > 0.0);
                }
                track.filters.push_back(point);
                ++projectedTypedPoints;
              }
              ++filterResonancePoints;
              break;
            }
            case 0xB4: {
              // AN n64 SOURCE'S 0xB4 CARRIES ITS OWN BYTES, not the AKAO clock: rate = vibfreq*32 at the
              // fixed tick-call rate, delay = the vibdelay operand in tick-calls (converted to model ticks
              // through the tempo in force), shape = 0 (OoT/MM sine) or 1 (SM64 triangle).
              double rateHz =
                  akaoLfoRateHzForProjection(event.raw[1] <= 0 ? 1 : event.raw[1], event.raw[2]);
              double delayTicks = static_cast<double>(event.raw[0]);
              if (sourceDriver == "n64musyx") {
                // The MusyX input carries its measured native rate in hundredths of a Hz and its
                // peak-to-peak cents in a 0..127 display code (the same 0xB4/0xB5 vocabulary the
                // Effect Rack edits). Keep that direct law instead of the AKAO table divisor.
                rateHz = static_cast<double>(event.raw[1] | (event.raw[2] << 8)) * 0.01;
              } else if (sourceDriver == "n64") {
                rateHz = n64VibratoRateHz(event.raw[1], event.raw[2]);
                double bpm = 120.0;
                std::int32_t bestTick = -1;
                for (const HubTempoPoint& point : score.timing.tempoMap) {
                  if (point.tick <= event.tick && point.tick > bestTick && point.bpm > 0.0) {
                    bestTick = point.tick;
                    bpm = point.bpm;
                  }
                }
                const double calls = static_cast<double>(event.raw[0]) * 16.0;  // vibratoDelay = v*16 calls
                const double callsPerSecond =
                    event.raw[2] == 1 ? kN64Sm64VibratoCallsPerSecond : kN64OotVibratoCallsPerSecond;
                delayTicks = static_cast<double>(std::llround(calls * 0.8 * bpm / callsPerSecond));
              }
              if (!track.vibratos.empty() && track.vibratos.back().tick == event.tick) {
                HubVibrato& existing = track.vibratos.back();
                existing.delayTicks = static_cast<int>(delayTicks);
                existing.shape = event.raw[2];
                existing.rateHz = rateHz;
              } else {
                HubVibrato vibrato;
                vibrato.tick = event.tick;
                vibrato.delayTicks = static_cast<int>(delayTicks);
                vibrato.shape = event.raw[2];
                vibrato.rateHz = rateHz;
                track.vibratos.push_back(vibrato);
                ++projectedTypedPoints;
              }
              ++projectedVibratos;
              break;
            }
            case 0xB5: {
              // For an n64 source the byte is the vibdepth operand: the N64 law turns it into cents.
              const double depthCents =
                  sourceDriver == "n64musyx"
                      ? static_cast<double>(event.raw[0])
                  : sourceDriver == "n64"
                      ? n64VibratoDepthCents(event.raw[0],
                                             !track.vibratos.empty() && track.vibratos.back().shape == 1 ? 1 : 0)
                      : static_cast<double>(event.raw[0]);
              if (!track.vibratos.empty() && track.vibratos.back().tick == event.tick) {
                track.vibratos.back().depthCents = depthCents;
              } else if (!track.vibratos.empty() && track.vibratos.back().tick < event.tick) {
                HubVibrato next = track.vibratos.back();
                next.tick = event.tick;
                next.depthCents = depthCents;
                track.vibratos.push_back(next);
                ++projectedTypedPoints;
              } else {
                HubVibrato vibrato;
                vibrato.tick = event.tick;
                vibrato.depthCents = depthCents;
                track.vibratos.push_back(vibrato);
                ++projectedTypedPoints;
              }
              break;
            }
            case 0xB6: {
              HubVibrato off;
              off.tick = event.tick;
              off.delayTicks = 0;
              off.rateHz = 0.0;
              off.depthCents = 0.0;
              off.shape = 0;
              track.vibratos.push_back(off);
              ++projectedTypedPoints;
              break;
            }
            case 0xBC: {
              HubPanLfo panLfo;
              if (!track.panLfos.empty() && track.panLfos.back().tick <= event.tick) {
                panLfo.depth = track.panLfos.back().depth;
              }
              panLfo.tick = event.tick;
              const int code = event.raw[0] <= 0 ? 1 : event.raw[0];
              panLfo.shape = event.raw[1];
              panLfo.rateHz = akaoLfoRateHzForProjection(code, panLfo.shape);
              if (!track.panLfos.empty() && track.panLfos.back().tick == event.tick) {
                track.panLfos.back() = panLfo;
              } else {
                track.panLfos.push_back(panLfo);
              }
              ++projectedTypedPoints;
              break;
            }
            case 0xBD: {
              const double depth = static_cast<double>(event.raw[0]) / 128.0;
              if (!track.panLfos.empty() && track.panLfos.back().tick == event.tick) {
                track.panLfos.back().depth = depth;
              } else if (!track.panLfos.empty() && track.panLfos.back().tick < event.tick) {
                HubPanLfo next = track.panLfos.back();
                next.tick = event.tick;
                next.depth = depth;
                track.panLfos.push_back(next);
                ++projectedTypedPoints;
              } else {
                HubPanLfo panLfo;
                panLfo.tick = event.tick;
                panLfo.depth = depth;
                track.panLfos.push_back(panLfo);
                ++projectedTypedPoints;
              }
              break;
            }
            case 0xBE: {
              HubPanLfo off;
              off.tick = event.tick;
              off.rateHz = 0.0;
              off.depth = 0.0;
              off.shape = 0;
              track.panLfos.push_back(off);
              ++projectedTypedPoints;
              break;
            }
            case 0xA4: {
              HubPitchSlide slide;
              slide.tick = event.tick;
              slide.durationTicks = event.raw[0] == 0 ? 256 : static_cast<std::int32_t>(event.raw[0]);
              pitchSlideOffset += static_cast<double>(static_cast<std::int8_t>(event.raw[1]));
              // The slide's end is the note's pitch plus any 0xC0 change since the note started, the slide
              // offset, AND the tuning register in force: IT's 0xD8 persists through E/F slides.
              slide.endPitch = lastNotePitch + (currentTranspose() - lastNoteTranspose) + pitchSlideOffset +
                               tuningSemitones;
              track.slides.push_back(slide);
              ++projectedSlides;
              ++projectedTypedPoints;
              break;
            }
            case 0xD8: {
              // 0xD8 TUNING: a SIGNED byte spanning one octave (raw/128 octave; the Player's own unit). It is
              // ABSOLUTE, so the event states the register's new value. A sounding note is bent to it with a
              // zero-duration slide (relative to `lastNoteTranspose` + current `0xC0` transpose); a later note
              // inherits it through the note-start slide above.
              tuningSemitones = static_cast<double>(static_cast<std::int8_t>(event.raw[0])) / 128.0 * 12.0;
              if (!track.notes.empty() &&
                  (activeKit < 0 || static_cast<std::size_t>(activeKit) >= sequence.drumKits.size() ||
                   !bankAvailable(bank))) {
                emitInstantPitchSlide(event.tick, lastNotePitch + (currentTranspose() - lastNoteTranspose) +
                                                      pitchSlideOffset + tuningSemitones);
              }
              break;
            }
            case 0xAD: {
              attackRates[event.tick] = event.raw[0];
              HubAdsrLane& lane = envelopeAt(event.tick);
              lane.attackSeconds = spuAttackSeconds(event.raw[0], lane.exponentialAttack);
              ++projectedEnvelopes;
              ++projectedTypedPoints;
              break;
            }
            case 0xB7: {  // attack mode: only the exponential/linear bit is carried by schema v1
              HubAdsrLane& lane = envelopeAt(event.tick);
              lane.exponentialAttack = event.raw[0] != 0;
              const auto rate = attackRates.find(event.tick);
              if (rate != attackRates.end()) {
                lane.attackSeconds = spuAttackSeconds(rate->second, lane.exponentialAttack);
              }
              break;
            }
            case 0xAE: {
              decayShifts[event.tick] = event.raw[0];
              HubAdsrLane& lane = envelopeAt(event.tick);
              lane.decaySeconds = spuDecaySeconds(event.raw[0], sustainLevelNibble);
              ++projectedEnvelopes;
              ++projectedTypedPoints;
              break;
            }
            case 0xAF: {
              HubAdsrLane& lane = envelopeAt(event.tick);
              const auto nibble = static_cast<std::uint8_t>(event.raw[0] & 0x0Fu);
              sustainLevelNibble = nibble;
              lane.sustainLevel = (static_cast<double>(nibble) + 1.0) / 16.0;
              const auto shift = decayShifts.find(event.tick);
              if (shift != decayShifts.end()) lane.decaySeconds = spuDecaySeconds(shift->second, nibble);
              const auto rel = releaseRates.find(event.tick);
              if (rel != releaseRates.end()) {
                lane.releaseSeconds = measureReleaseSeconds(nibble, rel->second, releaseModeInForce);
              }
              lane.sustainDecaySeconds =
                  measureSustainDecaySeconds(sustainLevelNibble, sustainRateInForce, sustainModeInForce);
              ++projectedEnvelopes;
              ++projectedTypedPoints;
              break;
            }
            case 0xB0: {
              decayShifts[event.tick] = event.raw[0];
              const auto nibble = static_cast<std::uint8_t>(event.raw[1] & 0x0Fu);
              sustainLevelNibble = nibble;
              HubAdsrLane& lane = envelopeAt(event.tick);
              lane.sustainLevel = (static_cast<double>(nibble) + 1.0) / 16.0;
              lane.decaySeconds = spuDecaySeconds(event.raw[0], nibble);
              const auto rel = releaseRates.find(event.tick);
              if (rel != releaseRates.end()) {
                lane.releaseSeconds = measureReleaseSeconds(nibble, rel->second, releaseModeInForce);
              }
              lane.sustainDecaySeconds =
                  measureSustainDecaySeconds(sustainLevelNibble, sustainRateInForce, sustainModeInForce);
              ++projectedEnvelopes;
              ++projectedTypedPoints;
              break;
            }
            case 0xB1: {
              sustainRateInForce = event.raw[0];
              if (profile.snes && !sustainModeExplicit) {
                sustainModeInForce = sustainRateInForce < 0x7Fu ? 0x06u : 0x01u;
              }
              HubAdsrLane& lane = envelopeAt(event.tick);
              lane.sustainDecaySeconds =
                  measureSustainDecaySeconds(sustainLevelNibble, sustainRateInForce, sustainModeInForce);
              ++projectedEnvelopes;
              ++projectedTypedPoints;
              break;
            }
            case 0xBB: {
              sustainModeInForce = event.raw[0];
              sustainModeExplicit = true;
              HubAdsrLane& lane = envelopeAt(event.tick);
              lane.sustainDecaySeconds =
                  measureSustainDecaySeconds(sustainLevelNibble, sustainRateInForce, sustainModeInForce);
              ++projectedEnvelopes;
              ++projectedTypedPoints;
              break;
            }
            case 0xB2: {
              releaseRateInForce = static_cast<std::uint8_t>(event.raw[0] & 0x1Fu);
              releaseRates[event.tick] = releaseRateInForce;
              HubAdsrLane& lane = envelopeAt(event.tick);
              lane.releaseSeconds =
                  measureReleaseSeconds(sustainLevelNibble, releaseRateInForce, releaseModeInForce);
              ++projectedEnvelopes;
              ++projectedTypedPoints;
              break;
            }
            case 0xBF: {
              releaseModeInForce = event.raw[0];
              HubAdsrLane& lane = envelopeAt(event.tick);
              const auto rel = releaseRates.find(event.tick);
              const std::uint8_t rate = rel != releaseRates.end() ? rel->second : releaseRateInForce;
              lane.releaseSeconds =
                  measureReleaseSeconds(sustainLevelNibble, rate, releaseModeInForce);
              ++projectedEnvelopes;
              ++projectedTypedPoints;
              break;
            }
            case 0xB3: {
              if (bank != nullptr && hasMelodicArticulation &&
                  activeMelodicArticulation < bank->articulations.size()) {
                const play::AkaoArticulation& art = bank->articulations[activeMelodicArticulation];
                sustainLevelNibble = static_cast<std::uint8_t>(art.adsrFields[2] & 0x0Fu);
                sustainRateInForce = art.adsrFields[3];
                sustainModeInForce = art.adsrFields[6];
                sustainModeExplicit = false;
                releaseRateInForce = static_cast<std::uint8_t>(art.adsrFields[4] & 0x1Fu);
                releaseModeInForce = art.adsrFields[7];
                HubAdsrLane resetLane = hub::envelopeLaneFromArticulation(art);
                resetLane.tick = event.tick;
                bool replaced = false;
                for (HubAdsrLane& existing : track.envelopes) {
                  if (existing.tick == event.tick) {
                    existing = resetLane;
                    replaced = true;
                    break;
                  }
                }
                if (!replaced) track.envelopes.push_back(resetLane);
                ++projectedEnvelopes;
                ++projectedTypedPoints;
              }
              break;
            }
            default: break;
          }
          const std::string name = event.mnemonic != nullptr ? event.mnemonic : "";
          if (name.rfind("Vibrato", 0) == 0 || name.rfind("Tremolo", 0) == 0) ++vibratoEvents;
          if (name.rfind("Pitch", 0) == 0 || name.rfind("Slide", 0) == 0) ++pitchEvents;
          if (name.rfind("Adsr", 0) == 0 || name.rfind("ADSR", 0) == 0) ++adsrEvents;
          break;
        }
        case codec::akao::Category::Loop: {
          if (event.opcode == 0xC8) {
            score.timing.loop.startTick = event.tick;
            if (score.timing.loop.kind == HubLoopKind::None) score.timing.loop.kind = HubLoopKind::Infinite;
          } else if (event.opcode == 0xC9) {
            score.timing.loop.kind = HubLoopKind::Counted;
            const int count = event.operand & 0xFF;
            score.timing.loop.executions = count == 0 ? 256 : count;
            score.timing.loop.endTick = event.tick;
          } else if (event.opcode == 0xCA) {
            // 0xCA LoopAgain is the model's whole-song forever close: it makes the loop INFINITE and ends it at this
            // event's tick (the Player's own `closesForever` reading).
            score.timing.loop.kind = HubLoopKind::Infinite;
            score.timing.loop.endTick = event.tick;
          }
          break;
        }
        default:
          break;
      }
    }
    // THE LANE POINTS MUST BE IN TICK ORDER: the engine reads "the last point at or before this note", and a
    // seeding pass and a command can arrive in either order across a stream.
    std::stable_sort(track.envelopes.begin(), track.envelopes.end(),
                     [](const HubAdsrLane& a, const HubAdsrLane& b) { return a.tick < b.tick; });
    // IT'S NOTE-OFFS ARE CUTS UNLESS THE INSTRUMENT'S ENVELOPE RELEASES. A zero release ends the voice at the
    // note-off sample, which is a step to silence for a soft sample and was audible as a click with no filter
    // on the channel. Five milliseconds is short enough to keep staccato and long enough to remove the step.
    if (sourceDriver == "it") {
      for (HubAdsrLane& lane : track.envelopes) {
        lane.releaseSeconds = std::max(lane.releaseSeconds, 0.005);
      }
    }
    for (const codec::akao::SourcePitchSlide& sourceSlide : sequence.sourcePitchSlides) {
      if (sourceSlide.track != static_cast<std::uint8_t>(trackIndex)) continue;
      HubPitchSlide slide;
      slide.tick = sourceSlide.tick;
      slide.durationTicks = sourceSlide.durationTicks;
      slide.endPitch = sourceSlide.endPitch;
      track.slides.push_back(slide);
      ++projectedSlides;
      ++projectedTypedPoints;
    }
    std::stable_sort(track.slides.begin(), track.slides.end(),
                     [](const HubPitchSlide& a, const HubPitchSlide& b) { return a.tick < b.tick; });
    if (sawDrumNote) track.voiceKind = "percussion";
    track.legatoMode = legatoActive || legatoOnSeen;
    score.tracks.push_back(std::move(track));
  }
  if (profile.snes) {
    pitchSlides = static_cast<int>(sequence.driverPitchSlides.size());
    expressionDecays = static_cast<int>(sequence.driverExpressionDecays.size());
  }
  std::stable_sort(score.timing.tempoMap.begin(), score.timing.tempoMap.end(),
                   [](const HubTempoPoint& a, const HubTempoPoint& b) { return a.tick < b.tick; });
  std::stable_sort(score.timing.meterMap.begin(), score.timing.meterMap.end(),
                   [](const HubMeterPoint& a, const HubMeterPoint& b) { return a.tick < b.tick; });
  // ---- THE FF4 GAIN-DECAY ENVELOPES (docs/46 §5; docs/189 189.21) ------------------------------------------------
  // AKAO V1 (FF4) does not run an ADSR on its notes: the `$DC` program steps the S-DSP's GAIN register and the driver's
  // expression decays record the amplitude that GAIN exponential has reached by the note's end. The Player applies those
  // cues; the hub only COUNTED them, so the native S-DSP engine lost FF4's per-note decay and its note-off shape (the
  // user's "not using the gain envelope ... ADSR on note offs" report, 2026-11-15). Each cue becomes a per-note envelope
  // lane: instant attack, decay from full to the level the decay reached, over the note's span in SECONDS at the tempo in
  // force. The decoder's song path records `from` = the program's first level (full in practice); a non-full start is
  // folded to full and named in the report.
  int projectedExpressionDecays = 0;
  if (profile.snes) {
    const std::int32_t ppqn = score.timing.ticksPerQuarter > 0 ? score.timing.ticksPerQuarter : 48;
    const auto bpmAtTick = [&score](std::int32_t tick) {
      double bpm = 120.0;
      for (const HubTempoPoint& point : score.timing.tempoMap) {
        if (point.tick > tick) break;
        if (point.bpm > 0.0) bpm = point.bpm;
      }
      return bpm;
    };
    for (const codec::akao::Sequence::DriverExpressionDecay& decay : sequence.driverExpressionDecays) {
      if (decay.track >= score.tracks.size() || decay.length == 0) continue;
      if (decay.from == 0 || decay.to >= decay.from) continue;  // a hold: the decoder records nothing for these
      HubTrack& track = score.tracks[decay.track];
      HubAdsrLane lane;
      lane.tick = decay.tick;
      lane.attackSeconds = 0.0;
      lane.decaySeconds = 0.0;
      // FF4's driver does not run an ADSR decay: at the end of a 0xDC program it clears ADSR1 and the
      // voice falls on the S-DSP's GAIN EXPONENTIAL decrease. The old projection wrote a linear ADSR
      // decay from full to `to/from` over the note span, which made a crash cymbal (rate 13) stay far
      // louder than the cartridge for most of the note — the user's "drums sound like an ADSR".
      // The recorded endpoints ARE the exponential ratio over the span (recordNoteEnvelope now keeps the
      // continuous GAIN level, not a snapped program step), so the time constant is span / ln(from/to)
      // and the engine's exponential sustain stage is the shape: full level, then exp(-t/tau), for the
      // note's own span. `to` is the level reached at the span's end (the -60 dB form of the same
      // constant is tau * ln 1000).
      const double spanSeconds =
          static_cast<double>(decay.length) * 60.0 / (bpmAtTick(decay.tick) * static_cast<double>(ppqn));
      const double ratio = std::log(static_cast<double>(decay.from) / static_cast<double>(decay.to));
      lane.sustainLevel = 1.0;
      lane.sustainDecaySeconds = ratio > 1e-9 ? spanSeconds * std::log(1000.0) / ratio : 0.0;
      // The S-DSP's GAIN note-off (`$B1`, rate 17) used to be projected as a fixed key-off 8 ms cut;
      // keep the lane's gate release short and state it, because the recorded GAIN decay is what
      // shapes the held note and `envelopeFromArticulation` carries the release for undecayed notes.
      lane.releaseSeconds = 256.0 / 32000.0;
      lane.exponentialAttack = false;
      track.envelopes.push_back(lane);
      ++projectedExpressionDecays;
    }
    for (HubTrack& envelopeTrack : score.tracks) {
      std::stable_sort(envelopeTrack.envelopes.begin(), envelopeTrack.envelopes.end(),
                       [](const HubAdsrLane& a, const HubAdsrLane& b) { return a.tick < b.tick; });
    }
  }
  score.timing.lengthTicks = lengthTicks;
  if (score.timing.loop.kind == HubLoopKind::Infinite && score.timing.loop.endTick == 0) {
    score.timing.loop.endTick = lengthTicks;
  }

  // ---- the bank ------------------------------------------------------------------------------
  std::size_t projected = 0;
  if (bankAvailable(bank)) {
    for (std::size_t i = 0; i < bank->articulations.size(); ++i) {
      const play::AkaoArticulation& articulation = bank->articulations[i];
      HubInstrument instrument;
      instrument.id = "psx:art:" + std::to_string(i);
      if (i < bank->articulationNames.size()) instrument.name = bank->articulationNames[i];
      const bool drum = articulation.percussionIndex >= 0 || articulation.drumUnityKey >= 0;
      instrument.kind = drum ? HubInstrument::Kind::Drum : HubInstrument::Kind::Melodic;
      HubRegion region;
      region.lowKey = 0;
      region.highKey = 127;
      region.sample = sampleIdOf(i);
      region.volume = 1.0;
      if (articulation.percussionPan >= 0) {
        region.pan = (static_cast<double>(articulation.percussionPan) - 64.0) / 64.0;
      }
      instrument.regions.push_back(region);
      if (drum) {
        HubDrumRecord record;
        record.key = articulation.drumUnityKey >= 0 ? articulation.drumUnityKey : 60;
        record.sample = sampleIdOf(i);
        record.relUnityKey = record.key;
        record.volume = 100;
        if (articulation.percussionPan >= 0) {
          record.pan = (static_cast<double>(articulation.percussionPan) - 64.0) / 64.0;
        }
        instrument.drumRecords.push_back(record);
      }
      // THE INSTRUMENT'S OWN PITCH-LFO (docs/246 §246.2): the compact-sequence families' ALInstrument
      // vibrato oscillator travels on the articulation; copy it onto the hub instrument, where the engines
      // read it per note. Every other family's articulation defaults to zero (no instrument vibrato).
      instrument.vibratoRateHz = articulation.instrumentVibratoRateHz;
      instrument.vibratoDepthCents = articulation.instrumentVibratoDepthCents;
      instrument.vibratoDelaySeconds = articulation.instrumentVibratoDelaySeconds;
      score.instruments.push_back(std::move(instrument));

      HubSample sample;
      sample.id = sampleIdOf(i);
      if (i < bank->articulationNames.size()) sample.name = bank->articulationNames[i];
      sample.encoding = articulationSampleEncoding(articulation, profile);
      // THE KEY FIELDS MUST BE THE ENGINE'S LAW (measured 2026-11-14, the Lufia corpus A/B - the user's
      // "all of the SNES drivers are broken in the same way"). The engine sounds the ORIGINAL 32 kHz BRR from
      // the snapshot's ARAM while `unityKey`/`fineTuneCents` fold the PSX-ADPCM stored rate into the key for
      // the Player's 44100-unity register, so the engine played every BRR row at S/44100 of the hardware
      // register (-4.56 semitones for the common 32000 Hz rows). Declaring the row at 32 kHz (as
      // articulationSampleRate already does for BRR) and UNFOLDING the rate shift out of the key
      // (`rateTuningShift(storedRate)` is exactly the fold the builders applied) makes the engine's key ratio
      // the raw driver law. A PSX-ADPCM row (the software mixer / SPU2 engines' material) is stored at 44100
      // by construction, so its shift is zero and the Player-law fields stand.
      const play::RateTuningShift rateShift = play::rateTuningShift(
          articulation.storedRateHz > 0 ? static_cast<double>(articulation.storedRateHz) : 44100.0);
      if (articulation.sourceBrrBytes > 0) {
        sample.sampleRate = 32000;
        sample.rootKey = articulation.unityKey + rateShift.semitones;
        // The loop-grid correction rides `fineTuneCents` for the Player's transcode law; the engine's
        // native-BRR law strips it along with the rate shift (the SMRPG measurement, 2026-11-15).
        sample.tuneCents =
            articulation.fineTuneCents - rateShift.cents - articulation.loopPitchCorrectionCents;
      } else {
        sample.sampleRate = articulationSampleRate(articulation, profile);
        sample.rootKey = articulation.unityKey;
        sample.tuneCents = articulation.fineTuneCents;
        sample.storedRateHz = articulation.storedRateHz;
      }
      // A cartridge bank row states its original BRR size; a bank built by hand states nothing (0 = unknown).
      sample.encodedBytes = articulation.sourceBrrBytes;
      const std::uint32_t loopOffset =
          articulation.spuLoop >= bank->spuDest ? articulation.spuLoop - bank->spuDest : 0;
      sample.loop.start = loopOffset;
      sample.loop.end = loopOffset;  // per-row length is not decoded; the report states this
      score.samples.push_back(std::move(sample));
      ++projected;
    }
    for (const std::size_t row : noAttackArticulations) {
      if (row >= score.instruments.size() || row >= score.samples.size()) continue;
      HubInstrument noAtkInst = score.instruments[row];
      noAtkInst.id = "psx:art:noatk:" + std::to_string(row);
      if (!noAtkInst.name.empty()) noAtkInst.name += " (no atk)";
      for (HubRegion& region : noAtkInst.regions) {
        region.sample = "psx:smp:noatk:" + std::to_string(row);
      }
      score.instruments.push_back(std::move(noAtkInst));

      HubSample noAtkSample = score.samples[row];
      noAtkSample.id = "psx:smp:noatk:" + std::to_string(row);
      if (!noAtkSample.name.empty()) noAtkSample.name += " (no atk)";
      noAtkSample.loop.start = 0;
      noAtkSample.loop.end = 0;
      score.samples.push_back(std::move(noAtkSample));
    }
    // THE KIT INSTRUMENTS, after the bank's own rows (the samples above are what their regions name). One
    // instrument per kit table a track switched onto, one zone per USED record: the selector key (24 + record
    // index), the articulation's sample, the record's attenuation and pan, and the record's own sounding pitch
    // expressed as a region ratio so the engine's unity drum path sounds `relUnityKey` whatever key was played.
    for (const auto& [kitTarget, kitId] : drumKitInstruments) {
      const codec::akao::Sequence::DrumKit* sourceKit = nullptr;
      for (const codec::akao::Sequence::DrumKit& candidate : sequence.drumKits) {
        if (candidate.target == kitTarget) {
          sourceKit = &candidate;
          break;
        }
      }
      if (sourceKit == nullptr) continue;
      HubInstrument instrument;
      instrument.id = kitId;
      instrument.name = "drum kit " + std::to_string(kitTarget);
      instrument.kind = HubInstrument::Kind::Drum;
      for (int drumKey = 0; drumKey < 12; ++drumKey) {
        const codec::akao::Sequence::DrumRecord& record =
            sourceKit->records[static_cast<std::size_t>(drumKey)];
        if (!record.used || record.articulation >= bank->articulationCount()) continue;
        const play::AkaoArticulation& articulation = bank->articulations[record.articulation];
        const int soundingKey = record.relUnityKey != 0 ? record.relUnityKey : 60;
        HubRegion region;
        region.lowKey = 24 + drumKey;
        region.highKey = 24 + drumKey;
        region.sample = sampleIdOf(record.articulation);
        // Attenuation is 0..127*128 in the record; 0 means no attenuation rather than silence (player.cpp).
        region.volume = record.attenuation == 0
                            ? 1.0
                            : std::clamp(static_cast<double>(record.attenuation) / (127.0 * 128.0), 0.0, 1.0);
        region.pan = std::clamp((static_cast<double>(record.pan) - 64.0) / 63.5, -1.0, 1.0);
        region.pitchRatio = std::pow(2.0, static_cast<double>(soundingKey - articulation.unityKey) / 12.0);
        instrument.regions.push_back(std::move(region));
        HubDrumRecord drum;
        drum.key = 24 + drumKey;
        drum.sample = sampleIdOf(record.articulation);
        drum.relUnityKey = soundingKey;
        drum.volume = static_cast<int>(std::lround(std::clamp(
            record.attenuation == 0 ? 1.0 : static_cast<double>(record.attenuation) / (127.0 * 128.0), 0.0, 1.0) *
            127.0));
        drum.pan = std::clamp((static_cast<double>(record.pan) - 64.0) / 63.5, -1.0, 1.0);
        instrument.drumRecords.push_back(std::move(drum));
      }
      if (!instrument.regions.empty()) score.instruments.push_back(std::move(instrument));
    }
  }

  // ---- the S-DSP echo, SNES only ---------------------------------------------------------------
  if (profile.snes && sequence.snesEcho.present) {
    HubEchoState echo;
    echo.enabled = sequence.snesEcho.enabled;
    echo.delayUnits16Ms = sequence.snesEcho.delay;
    echo.feedbackSigned = static_cast<int>(static_cast<std::int8_t>(sequence.snesEcho.feedback));
    // THE EVOL LEVEL IS A SIGNED REGISTER (echo_units.h). The V4/BSGAME path stores the driver's own byte here
    // (`bsGameLastEchoVolume`, akako_snes_v4_convert.cpp), so a raw `/127` could publish a level above 1.0 and the
    // engine would clamp it to full-scale wet. The hub carries the magnitude; the inversion is named.
    echo.volume = hubEchoVolumeFromEvol(sequence.snesEcho.volume);
    for (std::size_t i = 0; i < echo.fir.size(); ++i) {
      echo.fir[i] = static_cast<int>(static_cast<std::int8_t>(sequence.snesEcho.fir[i]));
    }
    echo.routingMask = sequence.snesEcho.routingMask;
    echo.source = sequence.snesEcho.source;
    if (!echoVolumePoints.empty()) {
      std::stable_sort(echoVolumePoints.begin(), echoVolumePoints.end(),
                       [](const HubEchoVolumePoint& a, const HubEchoVolumePoint& b) { return a.tick < b.tick; });
      echo.volumePoints = std::move(echoVolumePoints);
    }
    score.echo = echo;
  }

  // ---- report ---------------------------------------------------------------------------------
  report.push_back(std::string(profile.label) + " projection: " + std::to_string(score.tracks.size()) +
                   " track(s), " + std::to_string(notes) + " note(s), " +
                   std::to_string(score.timing.tempoMap.size()) + " tempo point(s), " +
                   std::to_string(score.timing.meterMap.size()) + " meter point(s), " +
                   std::to_string(programChanges) + " program change(s)");
  if (programsUncovered > 0) {
    report.push_back(std::string(profile.label) + " projection: " + std::to_string(programsUncovered) +
                     " program change(s) name a program the bank's map does NOT answer, so the row follows the "
                     "Player's `program % rows` fallback and may not be the sample the source means - named, not "
                     "hidden (a bank that builds the program's row removes this line)");
  }
  if (ties > 0) {
    report.push_back(std::string(profile.label) + " projection: " + std::to_string(ties) +
                     " tie(s) are folded into the preceding note's audible length");
  }
  if (velocityNotes > 0) {
    report.push_back(std::string(profile.label) + " projection: " + std::to_string(velocityNotes) +
                     " note(s) carry a real per-note velocity from the input source (0..1 of 127)");
  } else {
    report.push_back(std::string(profile.label) +
                     " projection: the AKAO source has no per-note velocity; every note carries the hub "
                     "default 1.0");
  }
  if (noAttackProgramChanges > 0) {
    report.push_back(std::string(profile.label) + " projection: " + std::to_string(noAttackProgramChanges) +
                     " 0xF2 ProgramChangeNoAttack event(s) projected as trimmed no-attack instrument(s)");
  }
  report.push_back(std::string(profile.label) + " projection: " + std::to_string(projected) +
                   " bank articulation(s) projected as instruments/samples");
  if (projected > 0) {
    report.push_back(std::string(profile.label) +
                     " projection: per-articulation sample lengths are not decoded; each sample's loop end "
                     "equals its start, so a target must not treat the loop range as known");
  }
  if (profile.snes) {
    report.push_back(score.echo.has_value()
                         ? std::string("snes projection: the S-DSP echo state is projected in hardware units "
                                       "(EDL 16 ms, signed EFB, EVOL/127, signed FIR, EON routing)")
                         : std::string("snes projection: the model carries no S-DSP echo state; echo is null"));
    if (pitchSlides > 0) {
      report.push_back(std::string("snes projection: NOT projected in this increment (no hub mapping yet, "
                                   "named rather than silently dropped): ") +
                       std::to_string(pitchSlides) + " driver pitch-slide trajectory(ies)");
    }
    if (score.echo.has_value() && !score.echo->volumePoints.empty()) {
      report.push_back("snes projection: " + std::to_string(score.echo->volumePoints.size()) +
                       " echo volume point(s) (EVOL automation from the song's ReverbDepth events) carried on "
                       "the hub echo state");
    }
    if (projectedExpressionDecays > 0) {
      report.push_back(std::string("snes projection: ") + std::to_string(projectedExpressionDecays) +
                       " driver expression-decay envelope(s) projected as per-note envelope lanes (the FF4 GAIN "
                       "decay over the note's span at the tempo in force; a decay starting below full is folded to "
                       "full and named here)");
    }
  }
  if (projectedLevelPoints == 0 && projectedTypedPoints == 0) {
    report.push_back(std::string(profile.label) +
                     " projection: NOT projected in this increment (no hub mapping yet, named rather than "
                     "silently dropped): control/effect lanes; this document carries " +
                     std::to_string(controls) + " control event(s), of which " +
                     std::to_string(pitchEvents) + " pitch/slide, " + std::to_string(vibratoEvents) +
                     " vibrato/tremolo and " + std::to_string(adsrEvents) + " ADSR");
  } else {
    report.push_back(std::string(profile.label) + " projection: LEVEL lanes projected (" +
                     std::to_string(projectedLevelPoints) +
                     " point(s): volume/expression/pan with fade lengths, per-track reverb send) and TYPED lanes "
                     "projected (" + std::to_string(projectedVibratos) + " vibrato, " +
                     std::to_string(projectedSlides) + " pitch-slide, " +
                     std::to_string(projectedEnvelopes) + " envelope point(s)); NOT projected in this increment "
                     "(named): tremolo (no hub lane in schema v1), the typed mode commands and a slide's "
                     "sub-semitone part");
  }
  if (drumNotesProjected > 0 || !drumKitInstruments.empty()) {
    report.push_back(std::string(profile.label) + " projection: " + std::to_string(drumNotesProjected) +
                     " drum hit(s) projected through " + std::to_string(drumKitInstruments.size()) +
                     " kit(s) (0xEC), one zone per used record at the record's own unity key" +
                     (drumKeysUnused == 0 ? std::string()
                                          : "; " + std::to_string(drumKeysUnused) +
                                                " hit(s) landed on an unused record and stay silent, as the Player "
                                                "plays them"));
  }
  if (!bankAvailable(bank)) {
    report.push_back(std::string(profile.label) +
                     " projection: no bank supplied; no instruments or samples projected");
  }
  if (transposeEvents > 0) {
    report.push_back(std::string(profile.label) + " projection: " + std::to_string(transposeEvents) +
                     " transpose event(s) (0xC0) folded into the notes' sounding pitch, as the Player reads "
                     "them");
  }
  *projectedArticulations = projected;
  *driverLanesNamed = pitchSlides + std::max(0, expressionDecays - projectedExpressionDecays);
  return score;
}

}  // namespace

PsxProjectionResult projectPsxSequence(const codec::akao::Sequence& sequence,
                                       const play::AkaoBank* bank,
                                       const PsxProjectionOptions& options) {
  PsxProjectionResult result;
  std::size_t projected = 0;
  int ignored = 0;
  result.score = projectCommon(sequence, bank, FamilyProfile{"psx", false}, options.sourceDriver,
                               options.sourceName, options.sourceContainer, options.decodedAt,
                               options.nativeAnchor, result.report, &projected, &ignored,
                               options.velocities);
  return result;
}

SnesProjectionResult projectSnesSequence(const codec::akao::Sequence& sequence,
                                         const play::AkaoBank* bank,
                                         const SnesProjectionOptions& options) {
  SnesProjectionResult result;
  std::size_t projected = 0;
  int ignored = 0;
  result.score = projectCommon(sequence, bank, FamilyProfile{"snes", true}, options.sourceDriver,
                               options.sourceName, options.sourceContainer, options.decodedAt,
                               options.nativeAnchor, result.report, &projected, &ignored,
                               options.velocities);
  return result;
}

}  // namespace akseq::hub
