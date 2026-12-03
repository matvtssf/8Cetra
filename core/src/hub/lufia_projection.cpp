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
      if (event.operandBytes >= 2) {
        adsr1 = static_cast<std::uint8_t>((adsr1 & 0xF0) | (event.raw[1] & 0x0F));
        changed = true;
      }
    } else if (mnemonic == "adsr_dr") {
      if (event.operandBytes >= 2) {
        adsr1 = static_cast<std::uint8_t>(0x80 | ((event.raw[1] & 0x07) << 4) | (adsr1 & 0x0F));
        changed = true;
      }
    } else if (mnemonic == "adsr_sl") {
      if (isL2) {
        if (event.operandBytes >= 2) {
          adsr2 = static_cast<std::uint8_t>((adsr2 & 0x1F) | ((event.raw[1] & 0x07) << 5));
          changed = true;
        }
      } else {
        ++*buggySkips;  // L1 has no fixed $0A; an adsr_sl on L1 is the buggy handler
      }
    } else if (mnemonic == "adsr_sr") {
      if (isL2) {
        if (event.operandBytes >= 2) {
          adsr2 = static_cast<std::uint8_t>((adsr2 & 0xE0) | (event.raw[1] & 0x1F));
          changed = true;
        }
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
  std::size_t tieChains = 0;
  std::size_t l1RestsOverSoundingTotal = 0;
  std::size_t tempoPoints = 0;
  std::size_t programChanges = 0;
  std::size_t levelPoints = 0;
  std::size_t echoPoints = 0;
  std::size_t namedLfoPoints = 0;
  std::size_t envelopePoints = 0;
  std::size_t gainSkips = 0;
  std::size_t buggySkips = 0;
  std::size_t detunedNotes = 0;
  std::size_t midNoteBends = 0;
  std::size_t vibratoPoints = 0;
  std::size_t tremoloPoints = 0;
  // THE HEADER FACTS (docs/189 189.22): the initial tempo from the header's Timer-0 reload and the song percussion table's
  // matches/silences. These carry the same facts the bridge (lufia_to_akao.cpp) gives the Player, so the native plan and
  // the preview agree.
  std::size_t headerTempoPoints = 0;
  std::size_t percussionMatched = 0;
  std::size_t percussionSilent = 0;
  std::size_t percussionEnvelopeTotal = 0;
  std::size_t percussionDetuneNotes = 0;
  std::size_t percussionVelocityNotes = 0;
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
    // The hub carries absolute note pitches, so the offset is FOLDED INTO each following note's pitch, and a retune
    // that lands while the voice is still sounding is a PITCH SLIDE to `key + newDetune` (docs/209). `openNoteDetune`
    // beside the note state remembers the offset the open note was folded with, which is what a slide's target is
    // measured from - see the declaration in this function.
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
    // THE GATE/TIE LAW AS THE DRIVER'S OWN STATE MACHINE (re-read from both driver images 2026-11-15; docs/203
    // item 3 had the law right in its comment and wrong in its code).
    //
    // The law, per driver:
    //   L1 $1958-$1966 (note-begin path $18EE-$1945, tick counter $18A3-$18C4): the tie test compares
    //   `$0268` - a copy of the PREVIOUS LONG note's `dur`, written at $19C7 from `$0250` - against `$0270`,
    //   the same note's `gate` ($19D0 from `$0258`), and re-KONs when `dur >= gate`. Only when the previous
    //   note's gate was still unexpired does it compare the sounding pitch (`$0260`) with the new note
    //   (`$0240`) and skip the KON on a match ($1966 BEQ). The tick handler ($18AF/$18BB) counts `$38` = gate
    //   down to 0 and KOFFs, so "gate > dur" is exactly "the KOFF has not fired when the next note arrives".
    //   L2 $3704-$370E: `MOV A,$2D+X / BEQ attack` - `$2D` is the PREVIOUS note's gate countdown, loaded at
    //   $371E from `$0763` - then pitch equality. Same law, stated as elapsed time.
    //
    // THE DEFECT THIS REPLACES (measured 2026-11-15): the previous fold continued a chain only while the
    // NEXT segment was `gate > dur`, so a staccato segment inside a held chain was re-attacked even though the
    // segment before it still held the voice. On L1 35 "Journey's End" that re-attacked 47 segments on track 0,
    // 30 on track 1, 15 on tracks 2/3 and 47 on track 4 - 154 attacks the driver does not make - which is the
    // user's "notes are playing multiple times when they should either be fading out or ending". Its onset A/B
    // (scratch/lufia/research/onset_ab.py, oracle = spcplay channel 1, engine = this chain) counted 45 engine
    // onsets against 39 oracle onsets over 20 s, with extras at 2308/4964/5672/8852/12036/14868/17704 ms.
    //
    // WHAT THE STATE IS: a voice sounds from a KON until its KOFF, `gate` ticks later. A note that arrives
    // before that KOFF with the same pitch does not re-KON (it re-arms the KOFF from its own tick); a note that
    // arrives at/after the KOFF, or with a different pitch, is a new KON and ends the previous note there.
    bool noteOpen = false;      // the hub note being built (it can span a tie chain)
    bool voiceOn = false;       // the driver's voice has KON'd and not yet KOFF'd
    std::int32_t koffTick = 0;  // the tick the sounding voice's KOFF fires
    int soundingKey = -1;
    HubNote openNote{};
    std::size_t openSegments = 0;
    std::uint8_t openVel = 0x7F;
    // THE $F6 OFFSET THE OPEN NOTE'S PITCH WAS FOLDED WITH. A bend's target is the NOTE'S OWN KEY plus the new
    // detune, so the slide needs the offset the note started at - NOT `detuneSemitones`, which moves with every
    // step of the bend. Using the moving value made each step's target drift by the previous step's amount: on
    // Lufia 1 "12 Battle #1" the lead's 9-step sweep (-2.005 -> -0.411 semitones on track 0 at tick 192) kept
    // landing back near -2.0 after the first step instead of climbing, so the last slide asked for -1.879 where
    // the driver plays -0.411 (measured 2026-11-17 against spcplay: the engine held ~623 Hz while the oracle
    // swept 631 -> 678 Hz).
    double openNoteDetune = 0.0;
    std::size_t l1RestsOverSounding = 0;
    std::vector<HubAdsrLane> percussionEnvelopes;
    int lastDrumRow = -1;
    std::size_t percussionEnvelopesProjected = 0;
    const auto closeNote = [&](std::int32_t capTick) {
      if (!noteOpen) return;
      if (openSegments > 1) ++tieChains;
      std::int32_t end = koffTick;
      if (capTick >= 0) end = std::min(end, capTick);
      openNote.durationTicks = std::max<std::int32_t>(1, end - openNote.startTick);
      track.notes.push_back(openNote);
      ++notes;
      noteOpen = false;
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
              // A PERCUSSION MISS IS SILENT ON BOTH VERSIONS (re-measured from the driver image 2026-11-15).
              // L1 $199A-$19A2 searches $1F62 downward and RETURNS before the KON at $1E21. L2 $3726-$3753
              // searches $3C10 the same way (the $00 byte terminates) after the KOFF at $3721, and the KON
              // happens inside the instrument load at $420F - so a miss releases the voice and returns without
              // a note. docs/189 #189.22 kept an L2 miss because a bridge comment claimed "KON precedes the
              // scan"; the scan precedes every KON on both percussion paths, so the L2 branch is corrected to
              // silence and counted here. (The L2 corpus has no unmatched hit today, so nothing audible
              // changes; the law does.)
              ++percussionSilent;
              break;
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
              // EACH DRUM SOUNDS WITH ITS OWN KIT ENVELOPE. The driver's percussion path loads the kit
              // entry's instrument with `CALL $420F` (L2) / `CALL $1EC9` (L1) on EVERY hit, which writes that
              // row's ADSR1/ADSR2 to the voice; the track's own `$FF adsr_*` commands are not the drum's
              // envelope. Before this, a percussion track's single envelope lane was the MELODIC default
              // (program 0's row), so every kit piece decayed with the wrong instrument's rates - audible on
              // the long kit hits (101's 96-tick hits are ~1 s). Lane per ROW, not per hit: the kit pieces
              // repeat, and the engine applies the last lane at or before a note.
              if (bankAvailable(bank) &&
                  static_cast<std::size_t>(entry->articulation) < bank->articulations.size() &&
                  entry->articulation != lastDrumRow) {
                const play::AkaoArticulation& kitRow =
                    bank->articulations[static_cast<std::size_t>(entry->articulation)];
                HubAdsrLane kitLane;
                if (sdspRegistersToLane(kitRow.driverAdsr1, kitRow.driverAdsr2, kitLane)) {
                  kitLane.tick = event.tick;
                  percussionEnvelopes.push_back(kitLane);
                  lastDrumRow = entry->articulation;
                  ++percussionEnvelopesProjected;
                }
              }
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
            // LUFIA II APPLIES THE NOTE'S `vel` OPERAND TO A DRUM HIT; LUFIA I DOES NOT. L1's drum path jumps
            // around the velocity law ($1956 `BMI $1995` skips the $1E37 volume call), which docs/203 measured on
            // hardware and is why this field was hard-coded 1.0. The L2 percussion handler takes the instrument
            // load with the velocity cell already applied: measured on the oracle (2026-11-15), the first eight
            // hits of L2 108's drum roll are ~30 dB below the engine's flat-1.0 hits, and the user hears the
            // accents missing ("we're missing the volume commands on drums (is it velocity?)"). This is the
            // oracle + ear evidence for L2, not a byte-level disassembly of its percussion tail, so L2 is named as
            // the version that carries it and L1 keeps the proven 1.0.
            note.velocity = options.driverId == "lufia2"
                                ? static_cast<double>(std::min<std::uint8_t>(vel, 0x7F)) / 127.0
                                : 1.0;
            if (note.velocity < 1.0) ++percussionVelocityNotes;
            track.notes.push_back(note);
            ++notes;
            break;
          }
          const double noteVel = static_cast<double>(std::min<std::uint8_t>(vel, 0x7F)) / 127.0;
          if (noteVel < 1.0) ++velocityNotes;
          // THE TIE TEST IS ABOUT THE PREVIOUS SEGMENT (see the state-machine comment above): the voice ties
          // only while its KOFF has not fired and the pitch repeats. `gate > dur` is not consulted here - it
          // was the wrong segment's condition and it re-attacked held chains (154 measured on Journey's End).
          const bool tied = voiceOn && event.key == soundingKey && event.tick < koffTick;
          if (tied) {
            if (vel != openVel) ++chainVelChangeTotal;  // the hub keeps the chain's first velocity (named)
            ++ties;
            ++openSegments;
          } else {
            closeNote(event.tick);  // a new KON replaces the voice ($1E21) before its gate expires
            // A SLIDE AT THIS VERY TICK BELONGED TO THE VOICE THE KON JUST REPLACED. `$F6` is read before the
            // note in the stream, so when both share a tick the slide was appended for the note that ends
            // here; the KON supersedes that PITCH write. Left in, the engine's note-on reset (delta 0) is
            // followed by the dead slide's delta at this frame, detuning the NEW note until its next pitch
            // event. Six such pairs exist in the Lufia corpus (L2 32/113), so this is a named edge, not a
            // guess: every slide at or after this tick was created earlier in the stream.
            track.slides.erase(
                std::remove_if(track.slides.begin(), track.slides.end(),
                               [&event](const HubPitchSlide& slide) { return slide.tick >= event.tick; }),
                track.slides.end());
            HubNote note;
            note.startTick = event.tick;
            note.pitch = static_cast<double>(event.key) + detuneSemitones;
            note.velocity = noteVel;
            if (detuneSemitones != 0.0) ++trackDetunedNotes;
            openNote = note;
            openNoteDetune = detuneSemitones;
            openSegments = 1;
            noteOpen = true;
          }
          openVel = vel;
          koffTick = event.tick + std::max<std::int32_t>(1, gate);
          soundingKey = event.key;
          voiceOn = true;
          break;
        }
        case Category::Rest:
          // L2's `$F3` rest is a real KOFF ($3791: the handler releases and waits), so it ends a sounding
          // note. L1's `$F0` `delay` decodes as Rest but explicitly does NOT touch the note/gate state
          // (docs/179 §3.2), so it must not cut anything. L1's gate==0 note reaches `$194F MOV A,$38+X / BEQ`
          // and returns through the volume application WITHOUT a KOFF call - the disassembly has no release on
          // that path - so it does not stop the sounding voice either; it only re-applies the velocity cell.
          // Both L1 forms are therefore NOT cuts; a rest that lands inside a still-sounding gate is counted
          // (the driver zeroes its `$38` counter there, which delays that note's own KOFF; the note is kept to
          // its own gate rather than extended, and that approximation is named in the report).
          if (event.mnemonic != nullptr && std::string_view(event.mnemonic) == "delay") break;
          if (options.driverId == "lufia2") {
            closeNote(event.tick);
            voiceOn = false;
          } else if (voiceOn && event.tick < koffTick) {
            ++l1RestsOverSounding;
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
            const double newDetune =
                (detune == 0) ? 12.0 : 12.0 * std::log2(static_cast<double>(detune) / 128.0);
            // A RETUNE THAT LANDS WHILE THE VOICE IS STILL SOUNDING IS A BEND, NOT A NEXT-NOTE OFFSET.
            // MEASURED 2026-11-15 with a probe built from L1 01 Departure (scratch/lufia/research/
            // probe_detune_midnote.spc): `$F6 80` then a C4 with gate 192, then `$F6 90` at tick 24 while the
            // voice is tied. The spcplay oracle's f0 goes 252 Hz (ticks 0-24) -> 287 Hz (ticks 24-48) -> 258 Hz,
            // i.e. +204 cents exactly the detune's 12*log2(0x90/0x80) ratio and back - the driver rewrites the
            // sounding voice's PITCH at the command. Folding the offset into the NEXT note (the only expression
            // before this) left every in-note retune unheard: the user's "pitch bends are missing". The hub
            // expresses it as a pitch slide (the engine applies a per-note pitch delta and resets it at the next
            // note-on, which is exactly the driver's own scope for the bend).
            // A `$F6` that re-asserts the offset already in force rewrites the same PITCH value (measured on
            // L2 "113 Battle #2" track 1: `$F6 80` at tick 576 when the detune was already 1.0x). It is not a
            // bend, and emitting a zero-delta slide for it only inflates the bend count.
            if (newDetune != detuneSemitones && noteOpen && event.tick < koffTick) {
              HubPitchSlide slide;
              slide.tick = event.tick;
              slide.durationTicks = 1;  // the driver's next-tick PITCH update, not an interpolated glide
              // KEY + NEW DETUNE, written as the open note's folded pitch plus the difference from the offset
              // THAT NOTE started with (`openNoteDetune`). See the declaration: using the current
              // `detuneSemitones` here re-subtracted each earlier step and collapsed the whole sweep.
              slide.endPitch = openNote.pitch - openNoteDetune + newDetune;
              track.slides.push_back(slide);
              ++midNoteBends;
            }
            detuneSemitones = newDetune;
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
    l1RestsOverSoundingTotal += l1RestsOverSounding;
    // A note still sounding at the track's last event runs to its own KOFF. `$FE` would release it at the
    // halt tick; the decoder's loop expansion appends the repeated region's notes after this track's end, so a
    // looping track's seam is handled by the copies above (they arrive in tick order) rather than here.
    closeNote(-1);
    std::stable_sort(track.vibratos.begin(), track.vibratos.end(),
                     [](const HubVibrato& a, const HubVibrato& b) { return a.tick < b.tick; });
    std::stable_sort(track.slides.begin(), track.slides.end(),
                     [](const HubPitchSlide& a, const HubPitchSlide& b) { return a.tick < b.tick; });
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
    // THE KIT ENVELOPES FROM THE PERCUSSION PATH GO IN AFTER THE TRACK'S OWN LANE, so a hit's own row wins
    // at a shared tick instead of being overwritten by a melodic `$FF adsr_*` point that happens to land there.
    percussionEnvelopeTotal += percussionEnvelopesProjected;
    for (const HubAdsrLane& kitLane : percussionEnvelopes) {
      const auto same = std::find_if(track.envelopes.begin(), track.envelopes.end(),
                                     [&kitLane](const HubAdsrLane& lane) { return lane.tick == kitLane.tick; });
      if (same != track.envelopes.end()) {
        *same = kitLane;
      } else {
        track.envelopes.push_back(kitLane);
      }
    }
    std::stable_sort(track.envelopes.begin(), track.envelopes.end(),
                     [](const HubAdsrLane& a, const HubAdsrLane& b) { return a.tick < b.tick; });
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
  if (percussionMatched > 0 || percussionSilent > 0) {
    result.report.push_back(
        "lufia projection: percussion table: " + std::to_string(percussionMatched) +
        " note(s) matched to a bank row with the entry's pan and that row's own ADSR (" +
        std::to_string(percussionEnvelopeTotal) +
        " kit envelope lane point(s); the driver loads each hit's instrument from the kit table, not the track's "
        "$FF ADSR state); " + std::to_string(percussionSilent) +
        " unmatched note(s) projected as SILENCE on BOTH versions (the driver's scan precedes the KON: L1 $199A, "
        "L2 $3726) and " + std::to_string(percussionDetuneNotes) +
        " percussion note(s) ignore the $F6 detune fold");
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
                          "per halving; L1 drum hits keep 1.0 because the L1 drum path never reads the vel cell, while "
                          "L2 drum hits carry it - the oracle's own drum accents): " +
                          std::to_string(velocityNotes) + " note(s) below unity" +
                          (percussionVelocityNotes > 0
                               ? ", " + std::to_string(percussionVelocityNotes) +
                                     " of them a Lufia II drum hit"
                               : std::string()));
  result.report.push_back(
      "lufia projection: note lengths are the GATE operand (KOFF fires gate ticks after KON) and the tie test is the "
      "driver's own - a note ties only while the PREVIOUS segment's KOFF has not fired and its pitch repeats, never "
      "on the next segment's `gate > dur` (docs/203 folded with the wrong segment; measured 2026-11-15: 154 spurious "
      "re-attacks on L1 35 Journey's End alone) - " + std::to_string(ties) + " tie segment(s) folded into " +
      std::to_string(tieChains) + " chain(s), " + std::to_string(defaultVolumeSeeds) +
      " track(s) seeded with the driver's default $F1 volume (operand 0x60, the measured (95,95) boot register pair), " +
      std::to_string(chainVelChangeTotal) +
      " tied segment(s) whose velocity change is not representable in a single note (the chain keeps its first), and " +
      std::to_string(l1RestsOverSoundingTotal) +
      " L1 rest(s) that land under a still-sounding gate (the L1 release path has no KOFF for them, so they do not cut " +
      "the note; the driver's own zeroing of its gate counter there is not modelled and is named)");
  if (detunedNotes > 0) {
    result.report.push_back("lufia projection: " + std::to_string(detunedNotes) +
                            " note(s) carry the $F6 detune offset folded into their pitch (ratio = detune/0x80, "
                            "1200*log2(det/128) cents; detune 0x00 = +12 semitones)");
  }
  if (midNoteBends > 0) {
    result.report.push_back(
        "lufia projection: " + std::to_string(midNoteBends) +
        " $F6 retune(s) landed while the voice was still sounding and are projected as PITCH SLIDES (bends) to "
        "the note's key + detune/0x80 - measured 2026-11-15 on probe_detune_midnote.spc through spcplay: a tied C4 "
        "stepped 252 -> 287 Hz (+204 cents = 12*log2(0x90/0x80)) at the command and back, so the driver rewrites a "
        "sounding voice's PITCH; each step is one tick long (the driver's next-tick update), not an interpolated "
        "glide, and a multi-step sweep ('12 Battle #1') climbs step by step - docs/209");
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
