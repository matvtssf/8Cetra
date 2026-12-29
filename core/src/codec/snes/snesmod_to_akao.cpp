// Akao Sequencer -- SNESMOD -> AKAO-shaped playback bridge.
//
// The Player speaks AKAO events, so this bridge writes the tracker's notes, program changes,
// Volume/pan lanes and hardware ADSR changes as AKAO controls.  It is a playback approximation only:
// the source-byte Sequence stays the truth, and the hub projection (source_byte_projection.cpp) is what
// drives the native S-DSP path.  The CT-style PWM lives in the BANK (`AkaoBank::pwmPulse`), so this bridge
// only has to keep the program/note timing that selects it.
#include "akseq/codec/snes/snesmod_to_akao.h"

#include "akseq/codec/snes/akao_snes_v4_convert.h"  // ff6Ff7NoteOpcode / length helpers
#include "akseq/codec/snes/snesmod_spc.h"
#include "akseq/play/akao_bank.h"                  // akaoSnesEnvelopeFor

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <string>
#include <string_view>

namespace akseq::codec::snes {
namespace {

using akao::Category;
using akao::Event;
using akao::Sequence;
using akao::Track;

constexpr std::array<std::uint16_t, 11> kDelta = {192, 96, 48, 24, 12, 6, 3, 32, 16, 8, 4};

[[nodiscard]] int nearestIndex(int ticks) noexcept {
  int best = 0;
  int bestErr = 1 << 30;
  for (int i = 0; i < 11; ++i) {
    const int err = std::abs(static_cast<int>(kDelta[static_cast<std::size_t>(i)]) - ticks);
    if (err < bestErr) {
      bestErr = err;
      best = i;
    }
  }
  return best;
}

[[nodiscard]] Event makeEvent(std::int32_t tick, std::uint8_t opcode, Category category,
                              const char* mnemonic, std::initializer_list<std::uint8_t> raw) {
  Event e;
  e.tick = tick;
  e.opcode = opcode;
  e.category = category;
  e.mnemonic = mnemonic;
  e.operandBytes = static_cast<std::uint8_t>(std::min<std::size_t>(raw.size(), 3u));
  std::size_t i = 0;
  for (std::uint8_t v : raw) {
    if (i < 3u) e.raw[i++] = v;
  }
  if (e.operandBytes == 1u) e.operand = e.raw[0];
  else if (e.operandBytes >= 2u) e.operand = e.raw[0] | (static_cast<std::uint32_t>(e.raw[1]) << 8);
  return e;
}

// AKAO's 0xE8 period for a BPM at this PPQN (the same law as edit::periodForBpm: period is proportional
// to BPM because the FF-family driver advances its note counter by the period each tick).
[[nodiscard]] std::uint16_t akaoPeriodForBpm(double bpm, int ppqn) noexcept {
  if (!(bpm > 0.0) || ppqn <= 0) return 0;
  constexpr double kFreqV1 = 0x43D1;
  constexpr double kClockPer8 = 33868800.0 / 8.0;
  const double period = 65536.0 * static_cast<double>(ppqn) * (kFreqV1 / kClockPer8) * bpm / 60.0;
  if (!(period >= 1.0)) return 1;
  if (period > 65535.0) return 65535;
  return static_cast<std::uint16_t>(period + 0.5);
}

}  // namespace

SnesModTargetSong snesModToAkao(const Sequence& landed, const SnesModTargetOptions& options) {
  SnesModTargetSong result;
  if (landed.driver != akao::SourceDriver::SnesMod) {
    result.tally.push_back("REFUSED: not a SnesMod sequence");
    return result;
  }
  Sequence& out = result.sequence;
  out.driver = akao::SourceDriver::Akao;
  out.ppqn = landed.ppqn;
  out.snesEcho = landed.snesEcho;
  out.tracks.assign(landed.tracks.size(), Track{});

  std::size_t totalNotes = 0;
  std::size_t mappedPrograms = 0;
  std::size_t unmappedPrograms = 0;
  std::size_t volumeControls = 0;
  std::size_t panControls = 0;
  std::size_t tuningControls = 0;
  std::size_t adsrFields = 0;
  std::size_t echoRoutes = 0;
  std::size_t ignoredControls = 0;
  std::vector<std::string> ignoredNames;
  const std::uint32_t numerator = landed.snesModTickNumerator != 0u
                                      ? landed.snesModTickNumerator
                                      : kSnesModModifiedTickNumerator;

  for (std::size_t t = 0; t < landed.tracks.size(); ++t) {
    Track& trk = out.tracks[t];
    const Track& source = landed.tracks[t];
    int curProg = -1;
    int curExpr = -1;
    int curPan = -1;
    int curOctave = -1;
    int curAdsr1 = 0;
    int curAdsr2 = 0xE0;
    std::array<int, 8> curAdsrFields{};
    bool haveAdsrFields = false;
    int lastTuning16 = 0;
    std::int32_t endTick = std::max(0, source.endTick);

    const auto push = [&](Event e) {
      endTick = std::max(endTick, e.tick + std::max(0, e.deltaTime));
      trk.events.push_back(std::move(e));
    };
    const auto pushCue = [&](std::int32_t tick, std::uint8_t opcode, const char* mnemonic,
                             std::initializer_list<std::uint8_t> raw) {
      push(makeEvent(tick, opcode, Category::Control, mnemonic, raw));
    };
    const auto pushLengthCue = [&](std::int32_t tick, int span) {
      if (!ff6Ff7LengthIsDirect(span) && span <= 255) {
        pushCue(tick, 0xA2u, "NextNoteLength", {static_cast<std::uint8_t>(span)});
      }
    };
    // The Player takes the sounding span from Event::duration and the absolute Event::tick, so one note
    // event is enough even when the tracker span exceeds a single 255-tick NextNoteLength operand.  (Emit
    // the one-byte cue only when it can carry the whole span; an AKAO encoder re-grids the model later.)
    const auto pushNoteSpan = [&](std::int32_t tick, int key, int span) {
      const int clamped = std::max(1, span);
      if (clamped <= 255) pushLengthCue(tick, clamped);
      const int bi = ff6NearestFf7LengthIndex(std::min(clamped, 255));
      Event note;
      note.tick = tick;
      note.opcode = ff6Ff7NoteOpcode(key, bi);
      note.category = Category::Note;
      note.mnemonic = "Note";
      note.deltaTime = clamped;
      note.duration = clamped;
      note.key = key;
      push(std::move(note));
    };

    for (const Event& src : source.events) {
      const std::string_view mn =
          src.mnemonic != nullptr ? std::string_view(src.mnemonic) : std::string_view();
      if (src.category == Category::Note) {
        if (src.key < 0) continue;
        const int key = std::clamp(src.key, 0, 191);
        const int oct = key / 12;
        if (oct != curOctave) {
          pushCue(src.tick, 0xA5u, "Octave", {static_cast<std::uint8_t>(oct)});
          curOctave = oct;
        }
        pushNoteSpan(src.tick, key, std::max(1, src.deltaTime));
        ++totalNotes;
      } else if (src.category == Category::Tie) {
        const int span = std::max(1, src.deltaTime);
        pushLengthCue(src.tick, std::min(span, 255));
        const int bi = ff6NearestFf7LengthIndex(std::min(span, 255));
        Event tie;
        tie.tick = src.tick;
        tie.opcode = static_cast<std::uint8_t>(0x84 + bi);
        tie.category = Category::Tie;
        tie.mnemonic = "Tie";
        tie.deltaTime = span;
        tie.duration = span;
        push(std::move(tie));
      } else if (src.category == Category::Tempo && mn == "Tempo" && src.operandBytes >= 1) {
        const double bpm = snesModBpmFor(src.raw[0], numerator);
        const std::uint16_t period = akaoPeriodForBpm(bpm, landed.ppqn);
        if (period > 0) {
          Event tempo;
          tempo.tick = src.tick;
          tempo.opcode = 0xE8u;
          tempo.category = Category::Tempo;
          tempo.mnemonic = "Tempo";
          tempo.operandBytes = 2;
          tempo.raw[0] = static_cast<std::uint8_t>(period & 0xFFu);
          tempo.raw[1] = static_cast<std::uint8_t>(period >> 8);
          tempo.operand = period;
          push(std::move(tempo));
        }
      } else if (src.category == Category::Control) {
        if (mn == "ProgramChange" && src.operandBytes >= 1) {
          const std::size_t idx = src.raw[0];
          const int mapped = idx < options.programMap.size() ? options.programMap[idx] : -1;
          if (mapped >= 0 && mapped <= 127) {
            ++mappedPrograms;
            if (mapped != curProg) {
              pushCue(src.tick, 0xA1u, "ProgramChange", {static_cast<std::uint8_t>(mapped)});
              curProg = mapped;
            }
          } else {
            ++unmappedPrograms;
          }
        } else if (mn == "Volume" && src.operandBytes >= 1) {
          const int value = std::clamp<int>(src.raw[0], 0, 127);
          if (value != curExpr) {
            pushCue(src.tick, 0xA8u, "Expression", {static_cast<std::uint8_t>(value)});
            curExpr = value;
            ++volumeControls;
          }
        } else if (mn == "Pan" && src.operandBytes >= 1) {
          const int value = std::clamp<int>(src.raw[0], 0, 127);
          if (value != curPan) {
            pushCue(src.tick, 0xAAu, "Pan", {static_cast<std::uint8_t>(value)});
            curPan = value;
            ++panControls;
          }
        } else if (mn == "Tuning" && src.operandBytes >= 2) {
          const int tuning64 = static_cast<std::int16_t>(src.raw[0] | (src.raw[1] << 8));
          // AKAO's absolute 0xC0 takes whole semitones plus a fraction in 1/16 semitones.
          const int total16 = tuning64 >= 0 ? (tuning64 + 2) / 4 : -((-tuning64 + 2) / 4);
          if (total16 != lastTuning16) {
            int semis = total16 / 16;
            int frac = total16 - semis * 16;
            if (frac < 0) {
              frac += 16;
              --semis;
            }
            pushCue(src.tick, 0xC0u, "Tuning",
                    {static_cast<std::uint8_t>(semis & 0xFF), static_cast<std::uint8_t>(frac & 0x0F)});
            lastTuning16 = total16;
            ++tuningControls;
          }
        } else if (mn == "Adsr1" && src.operandBytes >= 1) {
          curAdsr1 = src.raw[0];
          curAdsr2 = 0xE0;
          const std::array<std::uint8_t, 8> fields =
              play::akaoSnesEnvelopeFor(static_cast<std::uint8_t>(curAdsr1),
                                        static_cast<std::uint8_t>(curAdsr2));
          constexpr std::array<std::uint8_t, 8> kOps = {0xADu, 0xAEu, 0xAFu, 0xB1u,
                                                        0xB2u, 0xB7u, 0xBBu, 0xBFu};
          for (std::size_t i = 0; i < kOps.size(); ++i) {
            if (haveAdsrFields && curAdsrFields[i] == fields[i]) continue;
            pushCue(src.tick, kOps[i], "AdsrField", {fields[i]});
            curAdsrFields[i] = fields[i];
            ++adsrFields;
            haveAdsrFields = true;
          }
        } else if (mn == "Adsr2" && src.operandBytes >= 1) {
          curAdsr2 = src.raw[0];
          if ((curAdsr1 & 0x80) != 0) {
            const std::array<std::uint8_t, 8> fields =
                play::akaoSnesEnvelopeFor(static_cast<std::uint8_t>(curAdsr1),
                                          static_cast<std::uint8_t>(curAdsr2));
            constexpr std::array<std::uint8_t, 8> kOps = {0xADu, 0xAEu, 0xAFu, 0xB1u,
                                                          0xB2u, 0xB7u, 0xBBu, 0xBFu};
            for (std::size_t i = 0; i < kOps.size(); ++i) {
              if (haveAdsrFields && curAdsrFields[i] == fields[i]) continue;
              pushCue(src.tick, kOps[i], "AdsrField", {fields[i]});
              curAdsrFields[i] = fields[i];
              ++adsrFields;
              haveAdsrFields = true;
            }
          }
        } else if (mn == "AdsrOff") {
          pushCue(src.tick, 0xB3u, "ResetAdsr", {});
          curAdsr1 = 0;
          curAdsr2 = 0xE0;
          haveAdsrFields = false;
        } else if (mn == "NoiseOn") {
          // Super SNESMOD S09 / effect-rack noise switch: the S-DSP NON bit for this track's voice.
          pushCue(src.tick, 0xC4u, "NoiseOn", {});
        } else if (mn == "NoiseOff") {
          pushCue(src.tick, 0xC5u, "NoiseOff", {});
        } else if (mn == "NoiseClock" && src.operandBytes >= 1) {
          // FLG.NCK: 0xAC carries the S-DSP NCK with bit 7 so the Player uses the S-DSP generator's rate
          // rather than reading the number as a PS1 SPUCNT clock.
          pushCue(src.tick, 0xACu, "NoiseClock",
                  {static_cast<std::uint8_t>(0x80u | (src.raw[0] & 0x1Fu))});
        } else if (mn == "PitchModOn") {
          pushCue(src.tick, 0xC6u, "PitchModOn", {});
        } else if (mn == "PitchModOff") {
          pushCue(src.tick, 0xC7u, "PitchModOff", {});
        } else if ((mn == "EchoOn" || mn == "EchoOff") && src.operandBytes >= 1) {
          const bool on = src.raw[0] != 0;
          pushCue(src.tick, on ? 0xC2u : 0xC3u, on ? "ReverbOn" : "ReverbOff", {});
          ++echoRoutes;
        } else if (mn == "NextNoteLength") {
          // A source command of the same name is not expected; keep it explicit rather than drop it.
          ++ignoredControls;
        } else if (!mn.empty()) {
          ++ignoredControls;
          if (ignoredNames.size() < 24 &&
              std::find(ignoredNames.begin(), ignoredNames.end(), std::string(mn)) == ignoredNames.end()) {
            ignoredNames.emplace_back(mn);
          }
        }
      }
    }

    Event end = makeEvent(endTick, 0xA0u, Category::End, "End", {});
    trk.events.push_back(std::move(end));
    trk.endTick = endTick;
    trk.reachedEnd = true;
    trk.loops = false;
    trk.voiceKind = source.voiceKind;
  }

  out.noteCount = static_cast<int>(totalNotes);
  result.tally.push_back("SNESMOD bridge: " + std::to_string(totalNotes) + " note(s), " +
                         std::to_string(mappedPrograms) + " mapped program change(s), " +
                         std::to_string(unmappedPrograms) + " unmapped, " +
                         std::to_string(volumeControls) + " Volume->Expression, " +
                         std::to_string(panControls) + " Pan, " + std::to_string(adsrFields) +
                         " ADSR field event(s), " + std::to_string(tuningControls) +
                         " pitch-slide tuning control(s) quantized to 1/16 semitone, " +
                         std::to_string(echoRoutes) + " echo route change(s)");
  if (ignoredControls > 0) {
    std::string names;
    for (std::size_t i = 0; i < ignoredNames.size(); ++i) {
      if (i != 0) names += ", ";
      names += ignoredNames[i];
    }
    result.tally.push_back("SNESMOD bridge: " + std::to_string(ignoredControls) +
                           " control(s) with no AKAO playback form are not projected" +
                           (names.empty() ? std::string() : " (" + names + ")"));
  }
  return result;
}

}  // namespace akseq::codec::snes
