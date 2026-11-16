// Akao Sequencer — the Lufia (Neverland SPC700) hub projection implementation. See the header for the contract.

#include "akseq/hub/lufia_projection.h"

#include "akseq/chip/snes_gain.h"
#include "akseq/chip/snes_sdsp_envelope.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/lufia_to_akao.h"
#include "akseq/edit/effect_lanes.h"
#include "akseq/hub/echo_units.h"
#include "akseq/play/akao_bank.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <string>
#include <string_view>

namespace akseq::hub {
namespace {

using codec::akao::Category;
using codec::akao::Event;
using codec::akao::Sequence;
using codec::akao::SourceDriver;

bool bankAvailable(const play::AkaoBank* bank) noexcept { return bank != nullptr && !bank->empty(); }

// THE TEMPO LAW, copied from the AKAO projection (the bridge emits the Lufia timer reload through
// `lufiaTempoPeriodFor` as an AKAO period, so both adapters must read it the same way).
constexpr double kFreqV1 = 0x43D1;
constexpr double kClockPer8 = 33868800.0 / 8.0;
double bpmFromAkaoPeriod(std::uint16_t period, std::int32_t ppqn) {
  if (period == 0 || ppqn <= 0) return 0.0;
  const double periodUnits = static_cast<double>(ppqn) * 65536.0 * (kFreqV1 / kClockPer8);
  return static_cast<double>(period) * 60.0 / periodUnits;
}

std::string sampleIdOf(std::size_t index) { return "psx:smp:" + std::to_string(index); }

// The lane values are the editor's own (`edit::effectLanes`' Lufia branch), and the hub parameters follow the bridge:
// `$F1` becomes model 0xA8 Expression, `$F2` becomes model 0xAA Pan with 64 as the centre, and the per-track echo send
// is the press/release of the EON bit.
void projectLevelLanes(const Sequence& sequence, std::size_t trackIndex, HubTrack& track,
                       std::size_t* levelPoints, std::size_t* echoPoints, std::size_t* namedLfoPoints) {
  const std::vector<edit::EffectLane> lanes =
      edit::effectLanes(sequence, static_cast<std::uint8_t>(trackIndex));
  for (const edit::EffectLane& lane : lanes) {
    switch (lane.kind) {
      case edit::EffectKind::Volume:
        for (const edit::EffectPoint& point : lane.points) {
          HubControlPoint control;
          control.tick = point.tick;
          control.param = HubLevelParam::Expression;
          // THE LANE'S OWN UNIT: `value` is the expression cell the Player multiplies (the `$F1` operand
          // masked to seven bits, with L1's 0x7F overflow already folded to 0x7E); `rawValue` keeps the byte
          // the stream wrote, which can carry flag bits above 0x7F.
          control.value = std::clamp(static_cast<double>(point.value) / 127.0, 0.0, 1.0);
          track.controls.push_back(control);
          ++*levelPoints;
        }
        break;
      case edit::EffectKind::Pan:
        for (const edit::EffectPoint& point : lane.points) {
          HubControlPoint control;
          control.tick = point.tick;
          control.param = HubLevelParam::Pan;
          // THE LANE'S OWN UNIT (0..127, 64 centre), not the source byte: a Lufia `$F2` operand keeps flag
          // bits above 0x7F in `rawValue` (the Player masks them), so the raw read clamped toward the right.
          control.value = std::clamp((static_cast<double>(point.value) - 64.0) / 64.0, -1.0, 1.0);
          track.controls.push_back(control);
          ++*levelPoints;
        }
        break;
      case edit::EffectKind::VibratoDepth:
        // Projected from the raw L2 LFO commands with the MEASURED laws (see the vibrato report line); not a named gap.
        break;
      case edit::EffectKind::ReverbDepth:
        for (const edit::EffectPoint& point : lane.points) {
          HubControlPoint control;
          control.tick = point.tick;
          control.param = HubLevelParam::ReverbSend;
          control.value = point.rawValue != 0 ? 1.0 : 0.0;
          track.controls.push_back(control);
          ++*echoPoints;
        }
        break;
      default:
        // NAMED: every other lane (pitch detune, Lufia II vibrato/tremolo, ADSR) has no measured inverse into the hub
        // units here; counted so the report can say how many points were not carried.
        *namedLfoPoints += lane.points.size();
        break;
    }
  }
}

}  // namespace

// THE ENVELOPE LANE (docs/179 §3.3/§4.3, docs/189 189.10.2). The Neverland driver's `$FF` ADSR sub-opcodes edit the
// S-DSP's x5/x6 registers directly, and the L2 handler disassembly gives the exact masks:
//   adsr_ar: ADSR1 = (ADSR1 & 0xF0) | (arg & 0x0F)                 (attack rate, low nibble)
//   adsr_dr: ADSR1 = 0x80 | ((arg & 7) << 4) | (ADSR1 & 0x0F)      (decay rate, bits 6-4; sets ADSR enable)
//   adsr_sl: ADSR2 = (ADSR2 & 0x1F) | ((arg & 7) << 5)             (sustain level, bits 7-5)
//   adsr_sr: ADSR2 = (ADSR2 & 0xE0) | (arg & 0x1F)                 (sustain rate, bits 4-0)
// L1's `$0B`/`$0C` are the same AR/DR; L1 `$0D`/`$0E` are the documented buggy handlers (they write ADSR1) and are
// SKIPPED AND COUNTED. The base bytes come from the SAME bank the player uses (`AkaoArticulation::driverAdsr1/2`, filled
// by the Lufia bank builder from the instrument table). Hub seconds come from SIMULATING the measured S-DSP envelope
// (`chip::SdspEnvelope`, 32 kHz): attack/decay are the simulated segment lengths, sustain level is SL's fraction, and
// release is the hardware's fixed KOFF release (256 samples = 8 ms, docs/46 §2.7) - stated, not invented.
bool sdspRegistersToLane(std::uint8_t adsr1, std::uint8_t adsr2, HubAdsrLane& lane) {
  if ((adsr1 & 0x80) == 0) return false;  // GAIN mode: a different law (named, not guessed)
  chip::SdspEnvelope::Registers registers;
  registers.attackRate = adsr1 & 0x0F;
  registers.decayRate = (adsr1 >> 4) & 0x07;
  registers.sustainLevel = (adsr2 >> 5) & 0x07;
  registers.sustainRate = adsr2 & 0x1F;
  chip::SdspEnvelope envelope;
  envelope.configure(registers);
  constexpr std::uint32_t kCapSamples = 32000u * 20u;  // "hold" rates are effectively infinite; capped and named
  std::uint32_t attack = 0;
  while (envelope.stage() == chip::SdspEnvelopeStage::Attack && attack < kCapSamples) {
    envelope.step();
    ++attack;
  }
  std::uint32_t decay = 0;
  while (envelope.stage() == chip::SdspEnvelopeStage::Decay && decay < kCapSamples) {
    envelope.step();
    ++decay;
  }
  lane.attackSeconds = static_cast<double>(attack) / 32000.0;
  lane.decaySeconds = static_cast<double>(decay) / 32000.0;
  lane.sustainLevel = std::clamp((static_cast<double>(registers.sustainLevel) + 1.0) / 8.0, 0.0, 1.0);
  lane.sustainDecaySeconds =
      registers.sustainRate > 0
          ? chip::snes::gainDecayToSilenceMs(registers.sustainRate) / 1000.0
          : 0.0;
  lane.releaseSeconds = 256.0 / 32000.0;
  lane.exponentialAttack = false;
  return true;
}

void projectEnvelopeLane(const Sequence& sequence, std::size_t trackIndex, HubTrack& track,
                         const play::AkaoBank* bank, bool isL2, std::size_t* envelopePoints,
                         std::size_t* gainSkips, std::size_t* buggySkips) {
  const auto baseFor = [bank](int program, std::uint8_t& adsr1, std::uint8_t& adsr2) {
    adsr1 = 0x8F;
    adsr2 = 0xE0;
    if (!bankAvailable(bank)) return;
    const std::size_t row = bank->articulationForProgram(program);
    if (row >= bank->articulations.size()) return;
    const play::AkaoArticulation& art = bank->articulations[row];
    if (art.driverAdsr1 == 0) return;
    adsr1 = art.driverAdsr1;
    adsr2 = art.driverAdsr2;
  };
  const auto laneAt = [&track](std::int32_t tick) -> HubAdsrLane& {
    for (HubAdsrLane& lane : track.envelopes) {
      if (lane.tick == tick) return lane;
    }
    track.envelopes.push_back(HubAdsrLane{});
    track.envelopes.back().tick = tick;
    return track.envelopes.back();
  };
  int program = 0;
  std::uint8_t adsr1 = 0x8F;
  std::uint8_t adsr2 = 0xE0;
  baseFor(program, adsr1, adsr2);
  HubAdsrLane initial;
  if (sdspRegistersToLane(adsr1, adsr2, initial)) {
    initial.tick = 0;
    track.envelopes.push_back(initial);
    ++*envelopePoints;
  } else {
    ++*gainSkips;
  }
  for (const Event& event : sequence.tracks[trackIndex].events) {
    const std::string_view mnemonic(event.mnemonic != nullptr ? event.mnemonic : "");
    bool changed = false;
    if (mnemonic == "adsr_ar") {
      adsr1 = static_cast<std::uint8_t>((adsr1 & 0xF0) | (event.raw[0] & 0x0F));
      changed = true;
    } else if (mnemonic == "adsr_dr") {
      adsr1 = static_cast<std::uint8_t>(0x80 | ((event.raw[0] & 0x07) << 4) | (adsr1 & 0x0F));
      changed = true;
    } else if (mnemonic == "adsr_sl") {
      if (isL2) {
        adsr2 = static_cast<std::uint8_t>((adsr2 & 0x1F) | ((event.raw[0] & 0x07) << 5));
        changed = true;
      } else {
        ++*buggySkips;  // L1 has no fixed $0A; an adsr_sl on L1 is the buggy handler
      }
    } else if (mnemonic == "adsr_sr") {
      if (isL2) {
        adsr2 = static_cast<std::uint8_t>((adsr2 & 0xE0) | (event.raw[0] & 0x1F));
        changed = true;
      } else {
        ++*buggySkips;
      }
    } else if (mnemonic == "adsr_sl_buggy" || mnemonic == "adsr_sr_buggy") {
      ++*buggySkips;
    } else if (mnemonic == "prog") {
      program = static_cast<int>(event.raw[1] & 0x3Fu);
      baseFor(program, adsr1, adsr2);
      changed = true;
    }
    if (!changed) continue;
    HubAdsrLane lane;
    if (!sdspRegistersToLane(adsr1, adsr2, lane)) {
      ++*gainSkips;
      continue;
    }
    HubAdsrLane& point = laneAt(event.tick);
    point.attackSeconds = lane.attackSeconds;
    point.decaySeconds = lane.decaySeconds;
    point.sustainLevel = lane.sustainLevel;
    // THE SUSTAIN RATE MUST MOVE WITH THE PROGRAM TOO (measured 2026-11-15, the l1_vel probe): laneAt merges
    // every event landing on the same tick into one lane, and without this copy the lane kept the FIRST
    // writer's sustainDecaySeconds — the $F7 that changes the program at tick 0 left row 0's S-DSP SR (a
    // 5.3 s decay-to-silence on Departure) on every later instrument's lane, so every note faded mid-sustain
    // toward silence and the whole mix slowly sank. The engine reads this field as the Sustain-stage factor.
    point.sustainDecaySeconds = lane.sustainDecaySeconds;
    point.releaseSeconds = lane.releaseSeconds;
    point.exponentialAttack = lane.exponentialAttack;
    ++*envelopePoints;
  }
  std::stable_sort(track.envelopes.begin(), track.envelopes.end(),
                   [](const HubAdsrLane& a, const HubAdsrLane& b) { return a.tick < b.tick; });
}

LufiaProjectionResult projectLufiaSequence(const Sequence& sequence, const play::AkaoBank* bank,
                                           const LufiaProjectionOptions& options) {
  LufiaProjectionResult result;
  if (sequence.driver != SourceDriver::LufiaSnes) {
    result.reason = "not a Lufia (Neverland SPC700) document";
    return result;
  }
  HubScore score;
  score.provenance.sourceDriver = "lufia";
  score.provenance.sourceName = options.sourceName;
  score.provenance.sourceContainer = options.sourceContainer;
  score.provenance.decodedAt = options.decodedAt;
  score.provenance.nativeAnchor = options.nativeAnchor;
  score.timing.ticksPerQuarter = sequence.ppqn > 0 ? sequence.ppqn : codec::akao::kPpqn;

  std::size_t notes = 0;
  std::size_t ties = 0;
  std::size_t tempoPoints = 0;
  std::size_t programChanges = 0;
  std::size_t levelPoints = 0;
  std::size_t echoPoints = 0;
  std::size_t namedLfoPoints = 0;
  std::size_t envelopePoints = 0;
  std::size_t gainSkips = 0;
  std::size_t buggySkips = 0;
  std::size_t detunedNotes = 0;
  std::size_t vibratoPoints = 0;
  std::size_t tremoloPoints = 0;
  // THE HEADER FACTS (docs/189 189.22): the initial tempo from the header's Timer-0 reload and the song percussion table's
  // matches/silences. These carry the same facts the bridge (lufia_to_akao.cpp) gives the Player, so the native plan and
  // the preview agree.
  std::size_t headerTempoPoints = 0;
  std::size_t percussionMatched = 0;
  std::size_t percussionSilent = 0;
  std::size_t percussionUnmatchedKept = 0;
  std::size_t percussionDetuneNotes = 0;
  std::size_t defaultVolumeSeeds = 0;
  std::size_t chainVelChangeTotal = 0;
  std::size_t velocityNotes = 0;
  std::int32_t lengthTicks = 0;

  for (std::size_t trackIndex = 0; trackIndex < sequence.tracks.size(); ++trackIndex) {
    const codec::akao::Track& source = sequence.tracks[trackIndex];
    HubTrack track;
    track.id = static_cast<int>(trackIndex);
    track.voiceKind = source.voiceKind == codec::akao::VoiceKind::Percussion ? "percussion" : "melodic";
    track.endTick = source.endTick;
    lengthTicks = std::max(lengthTicks, source.endTick);
    // THE $F6 DETUNE OFFSET (docs/179 3.2; the law is the bridge's own, lufia_to_akao.cpp case 0xF6): the driver's pitch
    // multiplier is `detune/0x80` in ratio (1200*log2(det/128) cents), with detune==0 meaning +12 semitones (2.0x).
    // The hub carries absolute note pitches, so the offset is FOLDED INTO each following note's pitch. A mid-note retune
    // of a still-sustained voice is not representable this way and is named in the report.
    double detuneSemitones = 0.0;
    std::size_t trackDetunedNotes = 0;
    // THE LUFIA II LFO (docs/179 4.3; laws MEASURED with four controlled spcplay probes, see the report line): the
    // driver has a 64 Hz half-sine LFO; `$F0` is the master depth, `$FF 16/$FF 18` the vibrato depth/rate and
    // `$FF 15/$FF 17` the tremolo depth/rate. Measured: rateHz = rate/8 (16 -> 2.00 Hz, 8 -> 1.00 Hz); the pitch swing is
    // linear in master*depth (96x64 -> 302 cents pp, halving either -> 143.7 cents pp), fitted here as master*depth/20.9
    // (+-5%, stated). Tremolo has no hub volume-oscillation lane and is NAMED; the half-sine waveform is projected with
    // shape 0 and named.
    int lfoMasterDepth = 0;
    int vibratoDepth = 0;
    int vibratoRate = 0;
    std::size_t trackVibratoPoints = 0;
    const auto emitVibrato = [&](std::int32_t tick) {
      if (vibratoDepth <= 0 || vibratoRate <= 0) return;
      HubVibrato point;
      point.tick = tick;
      point.rateHz = static_cast<double>(vibratoRate) / 8.0;
      point.depthCents = static_cast<double>(lfoMasterDepth) * static_cast<double>(vibratoDepth) / 20.9;
      point.shape = 0;
      track.vibratos.push_back(point);
      ++trackVibratoPoints;
    };
    // THE GATE/TIE LAW (docs/179 §3.2, measured on l1_timing: KOFF fires `gate` ticks after KON, and a note
    // whose `gate > dur` ties into a following same-pitch note without re-KON — L1 $1958-$1966 re-KONs only
    // when `dur >= gate` or the pitch changes). The decode used to sound every note for `dur`, so staccato
    // notes (gate < dur) ran long and tied pads (gate > dur) were re-articulated/cut at every grid step —
    // the user's note-cut defect. The hub gets ONE note per tie chain: it starts at the chain's first note
    // and ends at the last segment's KOFF (lastTick + gate), capped at the first real KOFF — a rest or a
    // re-articulating KON, both of which stop the voice earlier than the gate would.
    bool chainOpen = false;
    std::int32_t chainKey = -1;
    std::int32_t chainLastDur = 0;
    std::int32_t chainLastTick = 0;
    std::int32_t chainGate = 0;
    std::uint8_t chainVel = 0x7F;
    std::size_t chainVelChanges = 0;
    HubNote chainNote{};
    const auto closeChain = [&](std::int32_t capTick) {
      if (!chainOpen) return;
      std::int32_t end = chainLastTick + std::max<std::int32_t>(1, chainGate);
      if (capTick >= 0) end = std::min(end, capTick);
      chainNote.durationTicks = std::max<std::int32_t>(1, end - chainNote.startTick);
      track.notes.push_back(chainNote);
      ++notes;
      chainOpen = false;
    };
    for (const Event& event : source.events) {
      lengthTicks = std::max(lengthTicks, event.tick + std::max(0, event.duration));
      switch (event.category) {
        case Category::Note: {
          if (event.key < 0) break;
          // A PERCUSSION TRACK'S NOTE IS A TABLE LOOKUP (docs/179; the bridge's law, lufia_to_akao.cpp): a matching entry
          // gives the bank row and the pan; an L1 MISS is SILENT for the note's whole duration (the driver returns before
          // KON), while L2 keeps the note. "Journey's End"'s 0x3C notes are the measured case - before this the plan gave
          // them no program and the native engine sounded a default instrument where the hardware is silent. The table's
          // own pitch is used, so a percussion note does NOT take the $F6 detune fold. The drum path ($1995-$19BB) also
          // never reads the note velocity cell ($1E37 sits behind the BMI that jumps to the table), so a drum note keeps
          // velocity 1.0 and its table's own level; the gate still cuts it (the KOFF timer is the shared note tail).
          const bool percussion = track.voiceKind == "percussion";
          if (percussion && !sequence.percussionMapping.empty()) {
            const auto entry =
                std::find_if(sequence.percussionMapping.begin(), sequence.percussionMapping.end(),
                             [&event](const Sequence::PercussionMapping& candidate) {
                               return candidate.note == static_cast<std::uint8_t>(event.key);
                             });
            if (entry == sequence.percussionMapping.end() || entry->articulation < 0) {
              if (options.driverId != "lufia2") {  // L1: the driver's silent miss
                ++percussionSilent;
                break;
              }
              ++percussionUnmatchedKept;  // L2: KON precedes its scan, so the note keeps its last program
            } else {
              HubProgramChange change;
              change.tick = event.tick;
              change.program = static_cast<int>(entry->articulation);
              change.instrumentId = "psx:art:" + std::to_string(entry->articulation);
              track.programs.push_back(std::move(change));
              HubControlPoint pan;
              pan.tick = event.tick;
              pan.param = HubLevelParam::Pan;
              pan.value = (static_cast<double>(entry->pan) - 64.0) / 64.0;
              track.controls.push_back(pan);
              ++percussionMatched;
            }
            if (detuneSemitones != 0.0) ++percussionDetuneNotes;
          }
          // THE NOTE OPERANDS (long notes decode `raw = {dur, gate, vel}`; short notes materialise the reused
          // cells the same way, lufia_spc.cpp): `dur` is the GRID advance, `gate` the KOFF length ($0258+X,
          // KOFF fires gate ticks after KON), `vel` the per-note level ($0248+X, applied on EVERY melodic note
          // via the $1E37 volume law — measured on l1_vel: RMS follows vel linearly, -5.1 dB per halving).
          const std::int32_t dur = event.duration;
          const std::int32_t gate =
              event.raw.size() >= 2 ? static_cast<std::int32_t>(event.raw[1]) : dur;
          const std::uint8_t vel = event.raw.size() >= 3 ? event.raw[2] : std::uint8_t{0x7F};
          if (percussion) {
            HubNote note;
            note.startTick = event.tick;
            note.durationTicks = std::max<std::int32_t>(1, gate);
            note.pitch = static_cast<double>(event.key);
            note.velocity = 1.0;
            track.notes.push_back(note);
            ++notes;
            break;
          }
          const double noteVel = static_cast<double>(std::min<std::uint8_t>(vel, 0x7F)) / 127.0;
          if (noteVel < 1.0) ++velocityNotes;
          const bool chainable = gate > dur;  // the driver's tie condition ($1958 CMP dur,gate / BCS re-KON)
          if (chainOpen && event.tick == chainLastTick + chainLastDur && event.key == chainKey) {
            if (chainable) {
              // TIED: the voice keeps sounding (no re-KON); the chain just runs to this segment's KOFF.
              if (vel != chainVel) ++chainVelChanges;  // the hub note keeps the chain's first velocity (named)
              chainLastDur = dur;
              chainLastTick = event.tick;
              chainGate = gate;
              ++ties;
              break;
            }
            closeChain(event.tick);  // same pitch but gate <= dur: the driver re-KONs here ($1968)
          } else {
            closeChain(event.tick);  // a new KON replaces the voice ($1E21 re-KON) before its gate expires
          }
          HubNote note;
          note.startTick = event.tick;
          note.pitch = static_cast<double>(event.key) + detuneSemitones;
          note.velocity = noteVel;
          if (detuneSemitones != 0.0) ++trackDetunedNotes;
          if (chainable) {
            chainOpen = true;
            chainKey = event.key;
            chainLastDur = dur;
            chainLastTick = event.tick;
            chainGate = gate;
            chainVel = vel;
            chainNote = note;
          } else {
            note.durationTicks = std::max<std::int32_t>(1, gate);
            track.notes.push_back(note);
            ++notes;
          }
          break;
        }
        case Category::Rest:
          // A REST IS A KOFF ($1A3B tail: gate == 0 -> KOFF + wait `dur`; L2's $F3 the same), so it cuts an open
          // tie chain early. L1's $F0 `delay` decodes as Rest too but explicitly does NOT touch the note/gate
          // state (docs/179 §3.2), so it must not cap the chain.
          if (chainOpen && event.mnemonic != nullptr && std::string_view(event.mnemonic) != "delay") {
            closeChain(event.tick);
          }
          break;
        case Category::Tie:
          ++ties;
          break;
        case Category::Tempo: {
          if (event.opcode == 0xF4 && event.raw[1] != 0) {
            const std::uint16_t period = codec::snes::lufiaTempoPeriodFor(event.raw[1]);
            const double bpm = bpmFromAkaoPeriod(period, score.timing.ticksPerQuarter);
            if (bpm > 0.0) {
              score.timing.tempoMap.push_back(HubTempoPoint{event.tick, bpm});
              ++tempoPoints;
            }
          }
          break;
        }
        case Category::Control: {
          if (event.mnemonic != nullptr && std::string(event.mnemonic) == "lfo_depth") {
            lfoMasterDepth = event.raw[1];
            emitVibrato(event.tick);
          } else if (event.mnemonic != nullptr && std::string(event.mnemonic) == "vib_depth") {
            vibratoDepth = event.raw[1];
            emitVibrato(event.tick);
          } else if (event.mnemonic != nullptr && std::string(event.mnemonic) == "vib_rate") {
            vibratoRate = event.raw[1];
            emitVibrato(event.tick);
          } else if (event.mnemonic != nullptr &&
                     (std::string(event.mnemonic) == "trem_depth" || std::string(event.mnemonic) == "trem_rate")) {
            ++tremoloPoints;
          } else if (event.mnemonic != nullptr && std::string(event.mnemonic) == "detune") {
            const std::uint8_t detune = event.raw[1];
            detuneSemitones = (detune == 0) ? 12.0 : 12.0 * std::log2(static_cast<double>(detune) / 128.0);
          } else if (event.mnemonic != nullptr && std::string(event.mnemonic) == "prog") {
            HubProgramChange change;
            change.tick = event.tick;
            // $F7 operand order on BOTH L1 ($1A3E) and L2 ($37BA): raw[0] is the tick wait counter, and
            // raw[1] & 0x3F is the 64-entry instrument/SRCN index (matching lufia_spc.cpp and lufia_to_akao.cpp).
            change.program = static_cast<int>(event.raw[1] & 0x3F);
            change.instrumentId =
                bankAvailable(bank)
                    ? "psx:art:" + std::to_string(bank->articulationForProgram(change.program))
                    : "psx:art:" + std::to_string(change.program);
            track.programs.push_back(std::move(change));
            ++programChanges;
          }
          break;
        }
        default:
          break;
      }
    }
    detunedNotes += trackDetunedNotes;
    vibratoPoints += trackVibratoPoints;
    chainVelChangeTotal += chainVelChanges;
    closeChain(-1);  // a chain still open at the track's end runs to its own gate ($FE KOFFs at once)
    std::stable_sort(track.vibratos.begin(), track.vibratos.end(),
                     [](const HubVibrato& a, const HubVibrato& b) { return a.tick < b.tick; });
    projectLevelLanes(sequence, trackIndex, track, &levelPoints, &echoPoints, &namedLfoPoints);
    // THE $F1 DEFAULT (l1_vol_pan, measured: the register pair is (95,95) at song start BEFORE any $F1 - the
    // driver's volume cell initialises to operand 0x60). A melodic track whose first $F1 sits after tick 0
    // plays its opening notes at that default, not at unity, so seed the lane when no tick-0 point exists.
    if (track.voiceKind != "percussion") {
      const bool hasTickZeroExpression =
          std::any_of(track.controls.begin(), track.controls.end(), [](const HubControlPoint& control) {
            return control.tick == 0 && control.param == HubLevelParam::Expression;
          });
      if (!hasTickZeroExpression && !track.notes.empty()) {
        HubControlPoint seed;
        seed.tick = 0;
        seed.param = HubLevelParam::Expression;
        seed.value = 96.0 / 127.0;
        track.controls.push_back(seed);
        ++levelPoints;
        ++defaultVolumeSeeds;
      }
    }
    projectEnvelopeLane(sequence, trackIndex, track, bank, options.driverId == "lufia2", &envelopePoints,
                        &gainSkips, &buggySkips);
    std::stable_sort(track.controls.begin(), track.controls.end(),
                     [](const HubControlPoint& a, const HubControlPoint& b) { return a.tick < b.tick; });
    score.tracks.push_back(std::move(track));
  }
  // THE HEADER'S INITIAL TEMPO (docs/179: Timer-0 reload; the bridge emits it at tick 0 for the Player). Without this a
  // plan whose stream carries no tempo command runs at the engine default - "Journey's End"'s plan said bpm 0.000000.
  if (sequence.headTempoPeriod.has_value() && *sequence.headTempoPeriod > 0) {
    const double bpm = bpmFromAkaoPeriod(*sequence.headTempoPeriod, score.timing.ticksPerQuarter);
    const bool hasTickZero = std::any_of(score.timing.tempoMap.begin(), score.timing.tempoMap.end(),
                                         [](const HubTempoPoint& point) { return point.tick == 0; });
    if (bpm > 0.0 && !hasTickZero) {
      score.timing.tempoMap.push_back(HubTempoPoint{0, bpm});
      ++headerTempoPoints;
    }
  }
  std::stable_sort(score.timing.tempoMap.begin(), score.timing.tempoMap.end(),
                   [](const HubTempoPoint& a, const HubTempoPoint& b) { return a.tick < b.tick; });
  score.timing.lengthTicks = lengthTicks;

  if (options.loopStartTick.has_value() && options.loopEndTick.has_value() &&
      *options.loopEndTick > *options.loopStartTick) {
    score.timing.loop.kind = options.loopKind;
    score.timing.loop.startTick = *options.loopStartTick;
    score.timing.loop.endTick = *options.loopEndTick;
    score.timing.loop.executions = std::max(1, options.loopExecutions);
  }

  // Resolve the effective S-DSP echo state using the same stream `$FF` updates as `lufiaToAkao` (so songs whose
  // pre-stream ARAM shadows hold initial zeroes — e.g. L2 103/113 opening with `FF 01 / 03 / 0D` — get the active
  // feedback, routing mask and EVOL in the hub score too).
  codec::akao::SnesEchoState resolvedEcho = sequence.snesEcho;
  std::uint8_t echoVolL = resolvedEcho.volume;
  std::uint8_t echoVolR = resolvedEcho.volume;
  const int echoMainVolume = resolvedEcho.mainVolume;
  const bool isL2Echo = (options.driverId == "lufia2");
  bool sawStreamEchoVol = false;
  for (std::size_t t = 0; t < sequence.tracks.size(); ++t) {
    for (const Event& event : sequence.tracks[t].events) {
      if (event.opcode != 0xFF || event.operandBytes < 2) continue;
      const std::uint8_t sub = event.raw[0];
      const std::uint8_t arg = event.raw[1];
      if (sub == 0x00) {
        resolvedEcho.present = true;
        resolvedEcho.delay = static_cast<std::uint8_t>(arg & 0x0Fu);
      } else if (sub == 0x01) {
        resolvedEcho.present = true;
        resolvedEcho.feedback = arg;
      } else if (sub == 0x02) {
        resolvedEcho.present = true;
        static constexpr std::array<std::array<std::uint8_t, 8>, 4> kL2FirPresets = {{
            {0x7F, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
            {0x0C, 0x21, 0x2B, 0x2B, 0x13, 0xFE, 0xF3, 0xF9},
            {0x58, 0xBF, 0xDB, 0xF0, 0xFE, 0x07, 0x0C, 0x0C},
            {0x34, 0x33, 0x00, 0xD9, 0xE5, 0x01, 0xFC, 0xEB},
        }};
        if (isL2Echo) resolvedEcho.fir = kL2FirPresets[arg & 0x03u];
      } else if (sub == 0x03 || sub == 0x04) {
        resolvedEcho.present = true;
        if (sub == 0x03) {
          resolvedEcho.enabled = true;
          if (t < 8) resolvedEcho.routingMask |= static_cast<std::uint8_t>(1u << t);
        } else if (t < 8) {
          resolvedEcho.routingMask &= static_cast<std::uint8_t>(~(1u << t));
        }
      } else if (isL2Echo ? (sub == 0x0D || sub == 0x0E || sub == 0x0F)
                          : (sub == 0x0F || sub == 0x10 || sub == 0x16)) {
        resolvedEcho.present = true;
        sawStreamEchoVol = true;
        if (isL2Echo) {
          const int signedArg = static_cast<int>(static_cast<std::int8_t>(arg));
          const int scaledSigned = (signedArg * echoMainVolume) >> 7;
          const std::uint8_t scaled =
              static_cast<std::uint8_t>(static_cast<std::int8_t>(std::clamp(scaledSigned, -128, 127)));
          if (sub == 0x0D) {
            echoVolL = scaled;
            echoVolR = scaled;
          } else if (sub == 0x0E) {
            echoVolL = scaled;
          } else {
            echoVolR = scaled;
          }
        } else if (sub == 0x16) {
          echoVolL = arg;
          echoVolR = arg;
        } else if (sub == 0x0F) {
          echoVolL = arg;
        } else {
          echoVolR = arg;
        }
      }
    }
  }
  if (resolvedEcho.present && sawStreamEchoVol) {
    const int absL = std::abs(static_cast<int>(static_cast<std::int8_t>(echoVolL)));
    const int absR = std::abs(static_cast<int>(static_cast<std::int8_t>(echoVolR)));
    resolvedEcho.volume = (absR > absL) ? echoVolR : echoVolL;
  }

  if (resolvedEcho.present) {
    HubEchoState echo;
    echo.enabled = resolvedEcho.enabled;
    echo.delayUnits16Ms = resolvedEcho.delay;
    echo.feedbackSigned = static_cast<int>(static_cast<std::int8_t>(resolvedEcho.feedback));
    echo.volume = hubEchoVolumeFromEvol(resolvedEcho.volume);
    for (std::size_t i = 0; i < echo.fir.size(); ++i) {
      echo.fir[i] = static_cast<int>(static_cast<std::int8_t>(resolvedEcho.fir[i]));
    }
    echo.routingMask = resolvedEcho.routingMask;
    echo.source = resolvedEcho.source;
    score.echo = echo;
  }

  // The bank, through the SAME articulation map the player uses.
  std::size_t projectedArticulations = 0;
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
        instrument.drumRecords.push_back(record);
      }
      score.instruments.push_back(std::move(instrument));

      HubSample sample;
      sample.id = sampleIdOf(i);
      if (i < bank->articulationNames.size()) sample.name = bank->articulationNames[i];
      sample.encoding = "brr";
      // THE ENGINE'S PITCH LAW IS THE DRIVER'S OWN, UNFOLDED (measured 2026-11-14, the corpus A/B). The Player's
      // unityKey/fineTuneCents fold the PSX-ADPCM stored rate (28000..56000, the exact-loop solver's choice) into
      // the key so a 44100-unity register plays the RESAMPLED bank sample at the hardware pitch; the engine
      // instead sounds the ORIGINAL 32 kHz BRR from the snapshot's ARAM, so consuming those fields played every
      // row at S*S/(44100*32000) of the hardware register - measured +11.45 semitones sharp on a 56000 Hz row
      // ("Lufia does not play correctly", the user's report this round closes). The engine-law fields are the
      // DRIVER's own register ratio: rate 32000 (the S-DSP cursor at unity) and key/cents such that
      // 2^((key-rootKey)/12) * 2^(cents/1200) = the driver's ratio at `driverReferenceKey`.
      if (articulation.driverReferenceKey >= 0) {
        sample.sampleRate = 32000;
        const int whole = static_cast<int>(std::lround(articulation.driverPitchSemitones));
        sample.rootKey =
            std::clamp(articulation.driverReferenceKey - whole, 0, 127);
        sample.tuneCents =
            static_cast<int>(std::lround((articulation.driverPitchSemitones - whole) * 100.0));
      } else {
        sample.sampleRate = articulation.storedRateHz;
        sample.rootKey = articulation.unityKey;
        sample.tuneCents = articulation.fineTuneCents;
      }
      score.samples.push_back(std::move(sample));
      ++projectedArticulations;
    }
  }

  result.score = std::move(score);
  result.projected = true;
  result.report.push_back("lufia projection: " + std::to_string(result.score.tracks.size()) + " track(s), " +
                          std::to_string(notes) + " note(s), " +
                          std::to_string(tempoPoints + headerTempoPoints) + " tempo point(s), " +
                          std::to_string(programChanges + percussionMatched) + " program change(s)");
  if (headerTempoPoints > 0) {
    result.report.push_back(
        "lufia projection: the song header's initial tempo (Timer-0 reload) is projected at tick 0 - the stream carries "
        "no tempo command for this song, so without it the native plan ran at the engine default");
  }
  if (percussionMatched > 0 || percussionSilent > 0 || percussionUnmatchedKept > 0) {
    result.report.push_back(
        "lufia projection: percussion table: " + std::to_string(percussionMatched) +
        " note(s) matched to a bank row with the entry's pan; " + std::to_string(percussionSilent) +
        " L1 unmatched note(s) projected as SILENCE (the driver returns before KON); " +
        std::to_string(percussionUnmatchedKept) + " L2 unmatched note(s) kept (KON precedes its scan); " +
        std::to_string(percussionDetuneNotes) + " percussion note(s) ignore the $F6 detune fold");
  }
  result.report.push_back("lufia projection: " + std::to_string(levelPoints) +
                          " level lane point(s) (Expression from $F1, Pan from $F2) and " +
                          std::to_string(echoPoints) + " echo-send point(s) projected; " +
                          std::to_string(projectedArticulations) + " bank articulation(s)");
  result.report.push_back("lufia projection: " + std::to_string(envelopePoints) +
                          " envelope lane point(s) reconstructed from the ADSR1/ADSR2 bytes and the $FF ADSR commands "
                          "(S-DSP envelope simulated at 32 kHz; release fixed 8 ms)");
  if (vibratoPoints > 0) {
    result.report.push_back(
        "lufia projection: " + std::to_string(vibratoPoints) +
        " vibrato lane point(s) from the L2 LFO ($F0 master depth, $FF16 depth, $FF18 rate): rate = operand/8 Hz "
        "(measured 16 -> 2.00 Hz, 8 -> 1.00 Hz) and peak-to-peak depth = master*depth/20.9 cents (linear product law "
        "fitted from four spcplay probes, +-5%); the driver's half-sine waveform is projected with shape 0");
  }
  if (ties > 0) {
    result.report.push_back("lufia projection: " + std::to_string(ties) +
                            " tie(s) folded into the preceding note's length");
  }
  result.report.push_back("lufia projection: per-note velocity carries the stream's vel operand (vel/127, applied by the "
                          "driver's $1E37 volume law on every melodic note - measured: RMS follows vel linearly, -5.1 dB "
                          "per halving; drum hits keep 1.0, the drum path never reads the vel cell): " +
                          std::to_string(velocityNotes) + " note(s) below unity");
  result.report.push_back(
      "lufia projection: note lengths are the GATE operand (KOFF fires gate ticks after KON) with `gate > dur` tie "
      "chains folded into one note to the last segment's KOFF - " + std::to_string(ties) + " tie segment(s) folded, " +
      std::to_string(defaultVolumeSeeds) + " track(s) seeded with the driver's default $F1 volume (operand 0x60, the "
      "measured (95,95) boot register pair), and " + std::to_string(chainVelChangeTotal) +
      " tied segment(s) whose velocity change is not representable in a single note (the chain keeps its first)");
  if (detunedNotes > 0) {
    result.report.push_back("lufia projection: " + std::to_string(detunedNotes) +
                            " note(s) carry the $F6 detune offset folded into their pitch (ratio = detune/0x80, "
                            "1200*log2(det/128) cents; detune 0x00 = +12 semitones); a mid-note retune of a still-"
                            "sustained voice is not represented by a note pitch and is named");
  }
  result.report.push_back(
      "lufia projection: NOT projected in this increment (named): " +
      std::to_string(tremoloPoints) +
      " Lufia II tremolo LFO point(s) (the hub has no volume-oscillation lane); " +
      std::to_string(buggySkips) + " L1 buggy ADSR command(s) and " + std::to_string(gainSkips) +
      " GAIN-mode envelope state(s) are skipped by name; the Lufia re-encoder writes edited exports from this "
      "projection's model (docs/189)");
  return result;
}

}  // namespace akseq::hub
