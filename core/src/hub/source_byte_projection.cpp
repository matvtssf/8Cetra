// Akao Sequencer — the SOURCE-BYTE families -> neutral hub projection (docs/158 Phase 1).
//
// See the header for the contract and the named gaps. This file holds the shared N-SPC/Suzuki walk; the two
// families differ only in their tempo law and their report label, and keeping ONE walk means the hub cannot
// disagree with itself about what a note is between two dialects of the same engine family.

#include "akseq/hub/source_byte_projection.h"

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/nes/nes_bank.h"  // NesVoiceIndex/nesProgramNumber: the NES program contract
#include "akseq/edit/effect_lanes.h"
#include "akseq/hub/articulation_envelope.h"
#include "akseq/hub/echo_units.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/loop_alignment.h"  // RateTuningShift, rateTuningShift (the stored-rate fold)

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace akseq::hub {
namespace {

using codec::akao::Category;
using codec::akao::Sequence;
using codec::akao::SourceDriver;
using codec::akao::Track;

// docs/132 §2.3: BPM = 625 * operand / 256 at 48 PPQN.
constexpr double kNinSpcBpmNumerator = 625.0;
constexpr double kNinSpcBpmDenominator = 256.0;
// docs/134 §5: BPM = 10000 / tempo operand.
constexpr double kSuzukiBpmNumerator = 10000.0;

const char* familyLabel(SourceDriver driver) noexcept {
  switch (driver) {
    case SourceDriver::NinSnes: return "n-spc";
    case SourceDriver::SuzukiSnes: return "suzuki";
    case SourceDriver::LufiaSnes: return "lufia";
    case SourceDriver::Nes: return "nes";
    case SourceDriver::Akao: return "akao";
  }
  return "source";
}

// The namespace an adapter's instrument/sample ids carry (docs/154 D-hub-2).
const char* familyNamespace(SourceDriver driver) noexcept {
  switch (driver) {
    case SourceDriver::NinSnes: return "n-spc";
    case SourceDriver::SuzukiSnes: return "suzuki";
    case SourceDriver::LufiaSnes: return "lufia";
    case SourceDriver::Nes: return "nes";
    case SourceDriver::Akao: return "akao";
  }
  return "source";
}

std::string_view mnemonicOf(const codec::akao::Event& event) noexcept {
  return event.mnemonic != nullptr ? std::string_view(event.mnemonic) : std::string_view();
}

// The family's own tempo law, applied to the command's operand (the value the decoder stored in `raw[0]`).
double tempoBpmFor(const Sequence& sequence, const codec::akao::Event& event) noexcept {
  if (event.operandBytes < 1) return 0.0;
  switch (sequence.driver) {
    case SourceDriver::NinSnes:
      return kNinSpcBpmNumerator * static_cast<double>(event.raw[0]) / kNinSpcBpmDenominator;
    case SourceDriver::SuzukiSnes:
      return event.raw[0] == 0 ? 0.0 : kSuzukiBpmNumerator / static_cast<double>(event.raw[0]);
    case SourceDriver::LufiaSnes:
      if (event.operandBytes >= 2 && event.raw[1] != 0) {
        return 10000.0 / static_cast<double>(event.raw[1]);
      }
      return 0.0;
    default:
      return 0.0;
  }
}

// A TEMPO FADE'S TARGET, from the SECOND operand byte, in the same family laws. THE BRIDGE'S LAW IS ONE STEP, NOT A RAMP
// (ninspc_to_akao.cpp's TempoFade case: "approximated by one step to its target tempo" at the command's tick), so the
// plan reproduces exactly what the Player - the engine the user hears as correct - does. Projecting NOTHING kept the
// PRE-fade tempo for the rest of the song, which is the "some tempos are off" half of the report.
double tempoFadeTargetBpmFor(const Sequence& sequence, const codec::akao::Event& event) noexcept {
  if (event.operandBytes < 2) return 0.0;
  switch (sequence.driver) {
    case SourceDriver::NinSnes:
      return kNinSpcBpmNumerator * static_cast<double>(event.raw[1]) / kNinSpcBpmDenominator;
    case SourceDriver::SuzukiSnes:
      return event.raw[1] == 0 ? 0.0 : kSuzukiBpmNumerator / static_cast<double>(event.raw[1]);
    case SourceDriver::LufiaSnes:
      return event.raw[1] == 0 ? 0.0 : 10000.0 / static_cast<double>(event.raw[1]);
    default:
      return 0.0;
  }
}

// The transcoded bank, projected with the PS1 identities it actually carries (see the header's THE BANK).
void projectBank(const play::AkaoBank* bank, SourceDriver driver, HubScore* score,
                 std::vector<std::string>* report, std::size_t* projected) {
  const std::string ns = familyNamespace(driver);
  if (bank == nullptr || bank->articulations.empty()) {
    report->push_back(std::string(familyLabel(driver)) +
                      " projection: no source bank supplied; no instruments or samples projected");
    return;
  }
  for (std::size_t i = 0; i < bank->articulations.size(); ++i) {
    const play::AkaoArticulation& articulation = bank->articulations[i];
    const std::string sampleId = ns + ":smp:" + std::to_string(i);

    HubInstrument instrument;
    instrument.id = ns + ":art:" + std::to_string(i);
    if (i < bank->articulationNames.size()) instrument.name = bank->articulationNames[i];
    const bool drum = articulation.percussionIndex >= 0 || articulation.drumUnityKey >= 0;
    instrument.kind = drum ? HubInstrument::Kind::Drum : HubInstrument::Kind::Melodic;
    HubRegion region;
    region.lowKey = 0;
    region.highKey = 127;
    region.sample = sampleId;
    region.volume = 1.0;
    if (articulation.percussionPan >= 0) {
      region.pan = (static_cast<double>(articulation.percussionPan) - 64.0) / 64.0;
    }
    instrument.regions.push_back(region);
    if (drum) {
      HubDrumRecord record;
      record.key = articulation.drumUnityKey >= 0 ? articulation.drumUnityKey : 60;
      record.sample = sampleId;
      record.relUnityKey = record.key;
      record.volume = 100;
      if (articulation.percussionPan >= 0) {
        record.pan = (static_cast<double>(articulation.percussionPan) - 64.0) / 64.0;
      }
      instrument.drumRecords.push_back(record);
    }
    score->instruments.push_back(std::move(instrument));

    HubSample sample;
    sample.id = sampleId;
    if (i < bank->articulationNames.size()) sample.name = bank->articulationNames[i];
    // THE MATERIAL THE FAMILY'S OWN ENGINE SOUNDS IS THE SOURCE'S BRR AT ITS OWN RATE, not the PS1 transcode. The native
    // S-DSP renderer is fed the snapshot's BRR (Playback::sdspSampleSources) and derives pitch from sourceRate/hostRate;
    // declaring 44.1 kHz PSX-ADPCM here made every N-SPC/Suzuki note ~5.7 semitones sharp and played the samples at the
    // wrong rate (user report 2026-11-15: "wrong notes, wrong samples" while the Player-based preview was correct).
    //
    // THE KEY FIELDS MUST BE THE ENGINE'S LAW TOO (measured 2026-11-14, the Lufia corpus A/B: rows stored at the
    // exact-loop solver's 28000/44800/56000 sounded +2.2..+11.5 semitones off - the user's "all of the SNES drivers
    // are broken in the same way"). `unityKey`/`fineTuneCents` fold the PSX-ADPCM stored rate into the key so a
    // 44100-unity register plays the RESAMPLED bank sample at the hardware pitch (AkaoBank::pitchFor's law). The
    // engine instead sounds the ORIGINAL 32 kHz BRR from the snapshot's ARAM, so consuming those fields played
    // every row at S*S/(44100*32000) of the hardware register. Declaring the row at the S-DSP's own 32 kHz and
    // UNFOLDING the rate shift out of the key (`rateTuningShift(storedRate)` is exactly the fold the builders
    // applied) makes the engine's key ratio the raw driver law. The loop-grid residue that stays folded into
    // fineTuneCents is a PSX-grid compensation the engine's BRR loop does not need; it is small and named.
    const play::RateTuningShift rateShift = play::rateTuningShift(articulation.storedRateHz);
    sample.encoding = "brr";
    sample.sampleRate = 32000;
    sample.rootKey = articulation.unityKey + rateShift.semitones;
    sample.tuneCents = articulation.fineTuneCents - rateShift.cents;
    sample.encodedBytes = articulation.sourceBrrBytes;  // the recorded source size, or 0 = unknown
    const std::uint32_t loopOffset =
        articulation.spuLoop >= bank->spuDest ? articulation.spuLoop - bank->spuDest : 0;
    sample.loop.start = loopOffset;
    sample.loop.end = loopOffset;  // per-row length is not decoded; the report states this
    score->samples.push_back(std::move(sample));
    ++(*projected);
  }
}

// True when the lane's points are an echo/reverb send (a switch), which the hub carries as ReverbSend.
bool isEchoLane(edit::EffectKind kind) noexcept { return kind == edit::EffectKind::ReverbDepth; }

// WHICH BANK ROW A SOURCE PROGRAM NAMES, without ever guessing.
//
// THE DEFECT THIS ANSWERS (2026-11-15). Both source-byte adapters used `AkaoBank::articulationForProgram`,
// whose LAST RESORT is `program % articulationCount()`. That is the FF7 player's own rule for a bank with no
// program map, but for these families it silently mis-points: a Suzuki program past the built rows, or the
// auto-bank fallback (which has an EMPTY map - the audit's "every RD program resolves by modulo"), selected a
// different sample than the source asked for. The report meanwhile claimed the past-the-rows programs "stay
// unresolved", so the two disagreed.
//
// The rule here: the bank's OWN map answers first (the builders fill it with the family's real program->row
// law); a bank with NO map at all is the ordinal convention, so a program inside the row count is its own row;
// anything else is unresolved, and the caller counts it.
bool resolveBankRow(const play::AkaoBank* bank, int program, std::size_t* row) noexcept {
  if (bank == nullptr || bank->articulations.empty() || row == nullptr || program < 0) return false;
  const std::size_t index = static_cast<std::size_t>(program);
  if (index < bank->programMap.size()) {
    const std::int32_t mapped = bank->programMap[index];
    if (mapped >= 0 && static_cast<std::size_t>(mapped) < bank->articulations.size()) {
      *row = static_cast<std::size_t>(mapped);
      return true;
    }
    return false;  // the map knows this program and says it has no row: never fall through to modulo
  }
  if (bank->programMap.empty() && index < bank->articulations.size()) {
    *row = index;  // an ordinal bank: row i is program i
    return true;
  }
  return false;
}

// THE ROW A DRUM HIT ANSWERS. Two families, one identity: the bank row a percussion hit belongs to is the one whose
// `drumUnityKey` IS the hit's key. That is the 2A03-style "the drum key names the drum" law both builders write -
// N-SPC's row is `naturalKey = (48 or 36) + slot` and its decoder sends exactly that key; Suzuki's kit alias rows carry
// `60 + noteIndex`. A row without `drumUnityKey` is not a drum row. `percussionIndex` is the secondary match (the kit
// index a hit names), kept because a bank may carry it without the key. The FIRST match wins.
bool findPercussionRow(const play::AkaoBank* bank, int drumKey, int drumIndex, std::size_t* row) noexcept {
  if (bank == nullptr || row == nullptr) return false;
  for (std::size_t i = 0; i < bank->articulations.size(); ++i) {
    const play::AkaoArticulation& articulation = bank->articulations[i];
    if (articulation.percussionIndex < 0) continue;
    if (articulation.drumUnityKey == drumKey) {
      *row = i;
      return true;
    }
  }
  if (drumIndex < 0) return false;
  for (std::size_t i = 0; i < bank->articulations.size(); ++i) {
    if (bank->articulations[i].percussionIndex == drumIndex) {
      *row = i;
      return true;
    }
  }
  return false;
}

// THE N-SPC VELOCITY TABLE (docs/132 §2.3: the driver's own 16-entry table, byte-identical on every
// fixture, read out of the snapshot when the dispatch patterns resolve). A note param's LOW NIBBLE is its
// index and the table value is the note's gain: the bridge writes it into the model's expression cell as
// `table[index] / 2` (docs/132 §2.3, VGMTrans's volume/2 law), so the engine's 0..1 velocity is that cell
// over the cell's own full scale. WITHOUT THIS every N-SPC note played at the hub default 1.0 and the mix
// came out up to ~20 dB hot (the SMW "much louder than the hardware" measurement, docs/198 §6b).
constexpr std::array<std::uint8_t, 16> kNinSpcVelocityTable = {
    0x19, 0x33, 0x4C, 0x66, 0x72, 0x7F, 0x8C, 0x99, 0xA5, 0xB2, 0xBF, 0xCC, 0xD8, 0xE5, 0xF2, 0xFC};

// The bridge's expression cell for a velocity index, normalized to the 0..1 the engine multiplies.
double ninSpcVelocityGain(int velocityIndex) {
  const int index = std::clamp(velocityIndex, 0, 15);
  return static_cast<double>((kNinSpcVelocityTable[static_cast<std::size_t>(index)] / 2) & 0x7f) / 127.0;
}

}  // namespace

SourceByteProjectionResult projectSourceByteSequence(const codec::akao::Sequence& sequence,
                                                     const play::AkaoBank* bank,
                                                     const SourceByteProjectionOptions& options) {
  SourceByteProjectionResult result;
  HubScore& score = result.score;
  const SourceDriver driver = sequence.driver;
  const std::string label = familyLabel(driver);
  const std::string instrumentNamespace = familyNamespace(driver);

  score.provenance.sourceDriver = options.sourceDriver;
  score.provenance.sourceName = options.sourceName;
  score.provenance.sourceContainer = options.sourceContainer;
  score.provenance.decodedAt = options.decodedAt;
  score.provenance.nativeAnchor = options.nativeAnchor;

  if (driver != SourceDriver::NinSnes && driver != SourceDriver::SuzukiSnes) {
    result.report.push_back(label +
                            " projection: REFUSED - the source-byte adapter covers N-SPC and Suzuki documents; "
                            "driver id " +
                            std::to_string(static_cast<int>(driver)) +
                            " has its own adapter (Akao families use the PSX/SNES adapters)");
    return result;
  }

  score.timing.ticksPerQuarter = sequence.ppqn > 0 ? sequence.ppqn : 48;

  int notes = 0;
  int ties = 0;
  int velocityNotes = 0;
  int percussionNotes = 0;
  int tempoPoints = 0;
  int tempoUnprojected = 0;
  int tempoFades = 0;
  int controlPoints = 0;
  int envelopePoints = 0;
  int programChanges = 0;
  int resolvedPrograms = 0;    // a program inside the bank's rows, named by the row's own id
  int unresolvedPrograms = 0;  // a program past the bank's rows (named, never pointed at a wrong row)
  int vibratoPoints = 0;
  int tremoloPoints = 0;
  int pitchPoints = 0;
  int otherLanePoints = 0;
  int invertedEchoVolumes = 0;
  int drumHitsRouted = 0;
  int drumProgramRestores = 0;
  int drumHitsUnrouted = 0;
  std::int32_t lengthTicks = 0;

  for (std::size_t trackIndex = 0; trackIndex < sequence.tracks.size(); ++trackIndex) {
    const Track& source = sequence.tracks[trackIndex];
    HubTrack track;
    track.id = static_cast<int>(trackIndex);
    track.voiceKind = source.voiceKind == codec::akao::VoiceKind::Percussion ? "percussion" : "melodic";
    track.endTick = source.endTick;
    lengthTicks = std::max(lengthTicks, source.endTick);

    // THE NOTE PARAM'S VELOCITY NIBBLE, stateful like the driver's own variable (docs/132 §2.3). The
    // driver starts a track at the table's top (the note param is what lowers a voice), so a stream that
    // never writes one keeps the hub's full-velocity default.
    int velocityIndex = 15;
    // THE TRACK'S OWN INSTRUMENT, and whether a DRUM row is currently in force. A program change is STATEFUL:
    // `scheduleFromHub` applies the latest one at or before each note, so a drum-hit change would otherwise
    // reach every later melodic note of a mixed track (a different sample, with the kit's pitch cents and pan
    // folded in). The track's own select commands set `trackProgram`; the next MELODIC note after a hit
    // re-states it.
    int trackProgram = -1;
    bool drumProgramInForce = false;
    bool slurActive = false;

    for (std::size_t eventIndex = 0; eventIndex < source.events.size(); ++eventIndex) {
      const codec::akao::Event& event = source.events[eventIndex];
      lengthTicks = std::max(lengthTicks, event.tick + std::max(0, event.duration));
      if (event.category == Category::Control && mnemonicOf(event) == "NoteParam" &&
          event.raw.size() >= 1) {
        velocityIndex = static_cast<int>(event.raw[0] & 0x0F);
        continue;
      }
      switch (event.category) {
        case Category::Note: {
          if (event.key < 0) break;
          const std::int32_t dur = codec::akao::audibleTicksOfNote(source, eventIndex);
          // SUZUKI SLUR LAW: a note inside a SlurOn..SlurOff span at the previous note's key extends that
          // note instead of re-attacking (the bridge's tie rule).
          if (slurActive && !track.notes.empty() &&
              static_cast<int>(std::lround(track.notes.back().pitch)) == event.key) {
            track.notes.back().durationTicks =
                std::max(track.notes.back().durationTicks, (event.tick + dur) - track.notes.back().startTick);
            ++ties;
            break;
          }
          HubNote note;
          note.startTick = event.tick;
          note.durationTicks = dur;
          note.pitch = static_cast<double>(event.key);
          note.velocity = ninSpcVelocityGain(velocityIndex);
          if (velocityIndex != 15) ++velocityNotes;
          // THE DRUM'S OWN ROW, SELECTED PER HIT (user report 2026-11-15: "drums no longer play (they play as
          // sawtooth notes)"). A Suzuki percussion note's key is `60 + the kit note index` (the decoder's
          // KEY_BIAS law), and the Suzuki bank builder appends one alias row per kit entry carrying that index
          // (`percussionIndex`) plus the entry's pan and the kit's pitch key. Without this the hit resolved to
          // the TRACK's melodic instrument, so every drum was a pitched sample (the user's "sawtooth").
          //
          // The bank row is the identity: the projection emits a program change AT THE HIT'S TICK, before the
          // note, so `scheduleFromHub` gives this note the drum row.
          //
          // ONLY ON A PERCUSSION-KIND TRACK (2026-11-15, the audit that followed the drum change). A program change
          // is STATEFUL: `scheduleFromHub` applies the latest one at or before each note, so on a MIXED track (a
          // song that toggles `$FB`/`$FC` percussion mode) every melodic note after a hit would inherit the drum row -
          // a different sample with the kit's pitch cents and pan folded in. The decoder already draws this line:
          // `voiceKind` is Percussion only when the track had drums and NO melodic notes (`suzuki_spc.cpp`), so a
          // mixed track stays on its melodic program exactly as before and the drum hits it carries keep the old
          // timbre. That is the conservative read; a mixed-track kit needs a per-note instrument identity the hub
          // schema does not have yet.
          if (mnemonicOf(event) == "Percussion" && bank != nullptr) {
            const int drumIndex = event.key - 60;
            std::size_t drumRow = 0;
            if (findPercussionRow(bank, event.key, drumIndex, &drumRow)) {
              HubProgramChange hit;
              hit.tick = event.tick;
              hit.program = static_cast<int>(drumRow & 0x7F);
              hit.instrumentId = instrumentNamespace + ":art:" + std::to_string(drumRow);
              track.programs.push_back(std::move(hit));
              drumProgramInForce = true;
              ++drumHitsRouted;
            } else {
              ++drumHitsUnrouted;
            }
          } else if (drumProgramInForce && trackProgram >= 0) {
            // BACK TO THE TRACK'S OWN INSTRUMENT. Exactly the row the track's own select names; if the bank
            // cannot answer it the note keeps the drum row rather than inventing one (counted).
            std::size_t melodicRow = 0;
            HubProgramChange restore;
            restore.tick = event.tick;
            restore.program = trackProgram;
            if (resolveBankRow(bank, trackProgram, &melodicRow)) {
              restore.instrumentId = instrumentNamespace + ":art:" + std::to_string(melodicRow);
              ++drumProgramRestores;
            }
            track.programs.push_back(std::move(restore));
            drumProgramInForce = false;
          }
          track.notes.push_back(note);
          ++notes;
          if (mnemonicOf(event) == "Percussion") ++percussionNotes;
          break;
        }
        case Category::Tie:
          ++ties;
          break;
        case Category::Control: {
          const std::string_view mn = mnemonicOf(event);
          if (mn == "SlurOn") {
            slurActive = true;
            break;
          }
          if (mn == "SlurOff") {
            slurActive = false;
            break;
          }
          // PROGRAM TIMELINE (schema v1, docs/189 P2): these families DO carry an instrument-select command
          // (N-SPC's vcmd 0x00 is decoded as "ProgramChange"; the other families name their equivalent the
          // same way when the decoder models it), and its operand byte is the source's own program number.
          // THE BANK'S OWN ROW ORDER IS THE IDENTITY (2026-11-13, docs/189 P2b follow-up): the bank this
          // projection was handed is the one the family's bridge built, and its articulations are that bank's
          // rows in their build order (the N-SPC instrument table / the Suzuki SRCN order). A program number
          // inside the bank therefore names the row's OWN id — the row's id, not an invented mapping. A program
          // past the bank's rows stays unresolved and the report counts it, so a gap is visible rather than
          // silently pointing at the wrong articulation.
          // THE MNEMONIC IS PER FAMILY, not one word: the N-SPC decoder names 0x00 `ProgramChange`, the
          // Suzuki decoder names its own select `ProgChange` (suzuki_spc.cpp). Matching only the first word
          // dropped EVERY Suzuki program change, so no track resolved an instrument and the engine fell back
          // to sample 0 for every note - the user's "sawtooth waves / all the samples are wrong" on SMRPG and
          // SD3. Both spellings name the same event.
          const bool isProgramChange = mnemonicOf(event) == "ProgramChange" ||
                                       mnemonicOf(event) == "ProgChange";
          if (isProgramChange && event.operandBytes >= 1) {
            HubProgramChange change;
            change.tick = event.tick;
            change.program = event.raw[0];
            // THE ROW THE BANK ACTUALLY BUILT for this program, through the bank's OWN map (the builders record
            // it). A program the map does not answer stays UNRESOLVED and is counted, which is what the report
            // has always claimed; this used to call `articulationForProgram`, whose last resort is
            // `program % rowCount` - so a Suzuki program past the rows (or an auto-bank row with no map at all)
            // was silently pointed at a DIFFERENT sample, the "wrong samples" class of defect (see
            // `resolveBankRow` in this file).
            std::size_t row = 0;
            const bool rowResolved = resolveBankRow(bank, event.raw[0], &row);
            if (rowResolved) {
              change.instrumentId = instrumentNamespace + ":art:" + std::to_string(row);
              ++resolvedPrograms;
            } else {
              ++unresolvedPrograms;
            }
            track.programs.push_back(std::move(change));
            ++programChanges;
            trackProgram = event.raw[0];
            drumProgramInForce = false;
            // THE ROW'S OWN ENVELOPE, seeded where the program takes effect (articulation_envelope.h). The
            // N-SPC/Suzuki instrument tables carry (ADSR1, ADSR2) per row and the builders convert them into
            // `adsrFields`; without this the engine sounded every note with its own default envelope, so the
            // family's per-instrument attack/decay/sustain never reached the audio at all (docs/198 §6b).
            if (rowResolved && row < bank->articulations.size()) {
              HubAdsrLane seeded = hub::envelopeLaneFromArticulation(bank->articulations[row]);
              seeded.tick = event.tick;
              bool replaced = false;
              for (HubAdsrLane& lane : track.envelopes) {
                if (lane.tick == event.tick) {
                  lane = seeded;
                  replaced = true;
                  break;
                }
              }
              if (!replaced) track.envelopes.push_back(seeded);
              ++envelopePoints;
            }
          }
          break;
        }
        case Category::Tempo: {
          const std::string_view mnemonic = mnemonicOf(event);
          if (mnemonic == "Tempo") {
            const double bpm = tempoBpmFor(sequence, event);
            if (bpm > 0.0) {
              score.timing.tempoMap.push_back(HubTempoPoint{event.tick, bpm});
              ++tempoPoints;
            }
          } else if (mnemonic == "TempoFade" || mnemonic == "TempoRel") {
            // THE BRIDGE'S ONE-STEP LAW (see `tempoFadeTargetBpmFor`): the fade lands its target tempo at the command's
            // own tick, which is what the Player does. The RAMP itself is not modelled and is named in the report.
            const double targetBpm = tempoFadeTargetBpmFor(sequence, event);
            if (targetBpm > 0.0) {
              score.timing.tempoMap.push_back(HubTempoPoint{event.tick, targetBpm});
              ++tempoPoints;
              ++tempoFades;
            } else {
              ++tempoUnprojected;
            }
          }
          break;
        }
        default:
          break;
      }
    }

    // ---- THE EFFECT LANES, through the edit layer's driver-aware reader ----------------------
    //
    // `edit::effectLanes` already reads THIS dialect's own commands (deriveNinSpcLanes): volume as the
    // bridge's master x track product, pan in the bridge's 0..127 unit, echo as the per-track bit of the
    // snapshot's EON routing, vibrato/tremolo as the arm command's depth operand, pitch as the source's own
    // ramp. The hub gets the families whose units are established; the rest are counted and named below.
    const std::vector<edit::EffectLane> lanes =
        edit::effectLanes(sequence, static_cast<std::uint8_t>(trackIndex));
    for (const edit::EffectLane& lane : lanes) {
      switch (lane.kind) {
        case edit::EffectKind::Volume:
          for (std::size_t p = 0; p < lane.points.size(); ++p) {
            const edit::EffectPoint& point = lane.points[p];
            HubControlPoint control;
            control.tick = point.tick;
            control.param = HubLevelParam::Volume;
            // THE LANE'S OWN UNIT, not the source operand. `EffectPoint::value` for Volume is the level the
            // DRIVER multiplies - the N-SPC master x track product folded into 0..127 (`ninSpcVolumeProduct`)
            // - while `rawValue` keeps the operand byte (0..255, and for Suzuki the driver's own scale). Read
            // as rawValue/127 an operand of $41 became 0.51 instead of the product's 0.25, so every N-SPC and
            // Suzuki voice played ~6 dB hot (docs/198 §6b, measured on SD3 101 and SMW 02).
            control.value = std::clamp(static_cast<double>(point.value) / 127.0, 0.0, 1.0);
            if (point.fadeStart && p + 1 < lane.points.size()) {
              control.fadeTicks = std::max(0, lane.points[p + 1].tick - point.tick);
            }
            track.controls.push_back(control);
            ++controlPoints;
          }
          break;
        case edit::EffectKind::Pan:
          for (std::size_t p = 0; p < lane.points.size(); ++p) {
            const edit::EffectPoint& point = lane.points[p];
            HubControlPoint control;
            control.tick = point.tick;
            control.param = HubLevelParam::Pan;
            // THE LANE'S OWN UNIT, not the source operand (2026-11-14). `EffectPoint::value` is documented
            // as the pan position in 0..127 with 64 the centre (effect_lanes.h, EffectKind::Pan), and every
            // lane builder fills it with that value: the N-SPC read is `ninSpcPanValue`'s balance-table
            // output (0..127), the AKAO read is `operand & 0x7F`, the Lufia read is `operand & 0x7F`.
            // `rawValue` instead keeps the byte the stream wrote, which is NOT that unit: an N-SPC pan
            // operand is a 0..31 TABLE INDEX (plus flag bits 6/7), so centre `$0A` became
            // (10-64)/64 = -0.84 and every track played hard left (SMW/SMAS "all the music is out of the
            // left speaker"); Lufia's `$F2` raw byte can carry flag bits above 0x7F, which clamped right.
            control.value = std::clamp((static_cast<double>(point.value) - 64.0) / 64.0, -1.0, 1.0);
            if (point.fadeStart && p + 1 < lane.points.size()) {
              control.fadeTicks = std::max(0, lane.points[p + 1].tick - point.tick);
            }
            track.controls.push_back(control);
            ++controlPoints;
          }
          break;
        case edit::EffectKind::ReverbDepth:
          if (isEchoLane(lane.kind)) {
            for (const edit::EffectPoint& point : lane.points) {
              HubControlPoint control;
              control.tick = point.tick;
              control.param = HubLevelParam::ReverbSend;
              control.value = point.value != 0 ? 1.0 : 0.0;
              track.controls.push_back(control);
              ++controlPoints;
            }
          }
          break;
        case edit::EffectKind::VibratoDepth:
          vibratoPoints += static_cast<int>(lane.points.size());
          break;
        case edit::EffectKind::TremoloDepth:
          tremoloPoints += static_cast<int>(lane.points.size());
          break;
        case edit::EffectKind::PitchWheel:
          pitchPoints += static_cast<int>(lane.points.size());
          break;
        default:
          otherLanePoints += static_cast<int>(lane.points.size());
          break;
      }
    }
    std::stable_sort(track.controls.begin(), track.controls.end(),
                     [](const HubControlPoint& a, const HubControlPoint& b) { return a.tick < b.tick; });
    std::stable_sort(track.envelopes.begin(), track.envelopes.end(),
                     [](const HubAdsrLane& a, const HubAdsrLane& b) { return a.tick < b.tick; });
    score.tracks.push_back(std::move(track));
  }

  std::stable_sort(score.timing.tempoMap.begin(), score.timing.tempoMap.end(),
                   [](const HubTempoPoint& a, const HubTempoPoint& b) { return a.tick < b.tick; });
  // THE MODEL'S HEAD TEMPO (docs/189 189.24): the N-SPC sound-effect route advances on the driver's own SFX timer and its
  // `$E7` is SFX-gated, so the fixed period the bridge gives the Player is AUTHORITATIVE - it REPLACES a tick-0 stream tempo
  // (the SFX-gated composer default) and fills the gap when the stream has none. `headTempoPeriod` is that period in the
  // AKAO form; projecting it keeps the native plan at the same rate the Player preview/transport uses.
  if (sequence.headTempoPeriod.has_value() && *sequence.headTempoPeriod > 0) {
    constexpr double kFreqV1 = 0x43D1;
    constexpr double kClockPer8 = 33868800.0 / 8.0;
    const std::int32_t ppqn = sequence.ppqn > 0 ? sequence.ppqn : 48;
    const double bpm = static_cast<double>(*sequence.headTempoPeriod) * 60.0 /
                       (static_cast<double>(ppqn) * 65536.0 * (kFreqV1 / kClockPer8));
    if (bpm > 0.0) {
      bool replacedTickZero = false;
      for (HubTempoPoint& point : score.timing.tempoMap) {
        if (point.tick == 0) {
          point.bpm = bpm;
          replacedTickZero = true;
        }
      }
      if (!replacedTickZero) score.timing.tempoMap.push_back(HubTempoPoint{0, bpm});
      ++tempoPoints;
    }
  }
  score.timing.lengthTicks = lengthTicks;

  // ---- the loop, only when the caller supplied the playlist's ticks ---------------------------------
  if (options.loopKind != HubLoopKind::None && options.loopStartTick.has_value() &&
      options.loopEndTick.has_value()) {
    score.timing.loop.kind = options.loopKind;
    score.timing.loop.startTick = *options.loopStartTick;
    score.timing.loop.endTick = *options.loopEndTick;
    score.timing.loop.executions = options.loopKind == HubLoopKind::Counted ? options.loopExecutions : 1;
  }

  // ---- the captured S-DSP echo state ----------------------------------------------------------------
  if (sequence.snesEcho.present) {
    HubEchoState echo;
    echo.enabled = sequence.snesEcho.enabled;
    echo.delayUnits16Ms = sequence.snesEcho.delay;
    echo.feedbackSigned = static_cast<int>(static_cast<std::int8_t>(sequence.snesEcho.feedback));
    // THE EVOL LEVEL IS A SIGNED REGISTER (echo_units.h): a raw `/127` published SD3's -36 as 1.732 and the engine
    // clamped it to full-scale wet. The magnitude is the hub's carrier; a negative register's wet-phase inversion
    // is counted and named below rather than lost silently.
    echo.volume = hubEchoVolumeFromEvol(sequence.snesEcho.volume);
    if (hubEchoVolumeInverted(sequence.snesEcho.volume)) ++invertedEchoVolumes;
    for (std::size_t i = 0; i < echo.fir.size(); ++i) {
      echo.fir[i] = static_cast<int>(static_cast<std::int8_t>(sequence.snesEcho.fir[i]));
    }
    echo.routingMask = sequence.snesEcho.routingMask;
    echo.source = sequence.snesEcho.source;
    score.echo = echo;
  }

  // ---- the bank -------------------------------------------------------------------------------------
  std::size_t projected = 0;
  projectBank(bank, driver, &score, &result.report, &projected);

  // ---- the report: every projected fact and every named gap ----------------------------------------
  result.report.push_back(label + " projection: " + std::to_string(score.tracks.size()) + " track(s), " +
                          std::to_string(notes) + " note(s), " + std::to_string(tempoPoints) +
                          " tempo point(s), " + std::to_string(controlPoints) + " control point(s), " +
                          std::to_string(programChanges) + " program change(s)");
  if (ties > 0) {
    result.report.push_back(label + " projection: " + std::to_string(ties) +
                            " tie(s) are folded into the preceding note's audible length");
  }
  result.report.push_back(label + " projection: " + std::to_string(envelopePoints) +
                          " envelope point(s) seeded from the bank row each program change selects "
                          "(the row's own ADSR1/ADSR2 through the S-DSP time law)");
  result.report.push_back(label + " projection: " + std::to_string(velocityNotes) +
                          " note(s) carry the note param's velocity nibble through the driver's 16-entry table "
                          "(gain = table[index]/2 over the cell scale); the rest keep the hub default 1.0");
  result.report.push_back(label +
                          (driver == SourceDriver::NinSnes
                               ? " projection: tempo uses the family law BPM = 625*operand/256 (docs/132 §2.3)"
                               : " projection: tempo uses the family law BPM = 10000/operand (docs/134 §5)"));
  if (score.timing.loop.kind != HubLoopKind::None) {
    result.report.push_back(label + " projection: loop supplied by the caller from the source playlist: " +
                            std::to_string(score.timing.loop.startTick) + ".." +
                            std::to_string(score.timing.loop.endTick));
  } else {
    result.report.push_back(
        label +
        " projection: the landed model unrolls its pattern passes and does not carry the playlist loop; "
        "hub loop is None until the caller supplies it (never invented from repeated byte offsets)");
  }
  result.report.push_back(score.echo.has_value()
                              ? label + " projection: the captured S-DSP echo state is projected in hardware "
                                        "units (EDL 16 ms, signed EFB, EVOL as a signed level's 0..1 "
                                        "magnitude, signed FIR, EON routing)"
                              : label + " projection: the model carries no S-DSP echo state; echo is null");
  if (invertedEchoVolumes > 0) {
    result.report.push_back(label + " projection: " + std::to_string(invertedEchoVolumes) +
                            " echo level(s) are NEGATIVE EVOL registers (the hardware inverts the wet phase); "
                            "the hub carries the magnitude and the inversion is named here, not applied");
  }
  if (projected > 0) {
    result.report.push_back(label + " projection: " + std::to_string(projected) +
                            " bank articulation(s) projected as instruments/samples; the source BRR bytes are "
                            "transcoded to the PS1 ADPCM the bridge plays (psx_adpcm / 44.1 kHz), and "
                            "encodedBytes carries the recorded source BRR size (0 = unknown)");
  }
  if (programChanges > 0) {
    result.report.push_back(label + " projection: " + std::to_string(programChanges) + " program change(s): " +
                            std::to_string(resolvedPrograms) +
                            " resolve to the source bank's row-order articulation id, " +
                            std::to_string(unresolvedPrograms) +
                            " past the bank's rows stay unresolved (the bank's rows are the family's own "
                            "instrument/SRCN order, not an invented mapping)");
  }
  if (percussionNotes > 0) {
    result.report.push_back(label + " projection: " + std::to_string(percussionNotes) +
                            " percussion note(s) are projected at the driver's drum keys; " +
                            std::to_string(drumHitsRouted) +
                            " route to their own bank DRUM row (a program change at the hit's tick, so the "
                            "engine sounds the kit's sample, pan and pitch key), " +
                            std::to_string(drumHitsUnrouted) +
                            " keep the track's melodic program because this bank carries no row for them; " +
                            std::to_string(drumProgramRestores) +
                            " later note(s) re-state the track's own instrument after a hit (a program change "
                            "is stateful, so a mixed track would otherwise inherit the drum row)");
  }
  if (vibratoPoints > 0 || tremoloPoints > 0 || pitchPoints > 0 || otherLanePoints > 0) {
    result.report.push_back(
        label + " projection: NOT projected in this increment (no measured hub law yet, named rather than "
                "silently dropped): " +
        std::to_string(vibratoPoints) + " vibrato depth point(s), " + std::to_string(tremoloPoints) +
        " tremolo depth point(s), " + std::to_string(pitchPoints) + " pitch-lane point(s)" +
        (otherLanePoints > 0 ? ", " + std::to_string(otherLanePoints) + " other effect point(s)" : ""));
  }
  if (tempoFades > 0) {
    result.report.push_back(label + " projection: " + std::to_string(tempoFades) +
                            " tempo fade(s) land their TARGET tempo at the command's tick - the bridge's own one-step "
                            "law (ninspc_to_akao.cpp); the RAMP between the two tempos is not modelled and is named "
                            "rather than dropped");
  }
  if (tempoUnprojected > 0) {
    result.report.push_back(label + " projection: NOT projected in this increment: " +
                            std::to_string(tempoUnprojected) +
                            " tempo fade/relative-tempo command(s) with no readable target operand");
  }
  return result;
}

// ---------------------------------------------------------------------------
// NES (FF1/FF2/FF3) — docs/158 Phase 1c
// ---------------------------------------------------------------------------
//
// The NES model is the docs/40 landing: master ticks, canonical categories, per-channel tempo commands, and
// loops as edge pairs whose closing event's `target` is the LoopStart's event index. Its bank is the AkaoBank
// the NES route builds for the Player (the 2A03 voices transcoded to the PS1 ADPCM the bridge plays).
NesProjectionResult projectNesSequence(const codec::akao::Sequence& sequence, const play::AkaoBank* bank,
                                       const NesProjectionOptions& options) {
  NesProjectionResult result;
  HubScore& score = result.score;
  score.provenance.sourceDriver = options.sourceDriver;
  score.provenance.sourceName = options.sourceName;
  score.provenance.sourceContainer = options.sourceContainer;
  score.provenance.decodedAt = options.decodedAt;
  score.provenance.nativeAnchor = options.nativeAnchor;

  if (sequence.driver != SourceDriver::Nes) {
    result.report.push_back("nes projection: REFUSED - the sequence is not a NES landing (driver id " +
                            std::to_string(static_cast<int>(sequence.driver)) +
                            "); use the adapter for that family");
    return result;
  }

  score.timing.ticksPerQuarter = sequence.ppqn > 0 ? sequence.ppqn : 48;

  // One loop edge pair as the landing states it. The hub has ONE loop; the hardware has one per channel, so
  // the widest pair is projected and the rest are named (they are usually nested repeats or another channel's
  // independent loop).
  struct LoopCandidate {
    std::int32_t startTick = 0;
    std::int32_t endTick = 0;
    HubLoopKind kind = HubLoopKind::Counted;
    int executions = 1;
  };
  std::vector<LoopCandidate> loops;

  int notes = 0;
  int ties = 0;
  int keylessPercussionSkipped = 0;
  int tempoPoints = 0;
  int tempoTableCommands = 0;
  int levelEvents = 0;
  int otherControlEvents = 0;
  int pitchSlides = 0;
  int instrumentEvents = 0;
  int programChanges = 0;
  int resolvedPrograms = 0;
  int unresolvedPrograms = 0;
  std::int32_t lengthTicks = 0;

  for (std::size_t trackIndex = 0; trackIndex < sequence.tracks.size(); ++trackIndex) {
    const Track& source = sequence.tracks[trackIndex];
    HubTrack track;
    track.id = static_cast<int>(trackIndex);
    track.voiceKind = source.voiceKind == codec::akao::VoiceKind::Percussion ? "percussion" : "melodic";
    track.endTick = source.endTick;
    lengthTicks = std::max(lengthTicks, source.endTick);

    // Where each LoopStart landed in THIS track: the closing edge's target is this event index.
    std::vector<std::pair<std::size_t, std::int32_t>> loopStarts;
    for (std::size_t eventIndex = 0; eventIndex < source.events.size(); ++eventIndex) {
      const codec::akao::Event& event = source.events[eventIndex];
      const std::string_view mnemonic = mnemonicOf(event);
      lengthTicks = std::max(lengthTicks, event.tick + std::max(0, event.duration));

      if (event.category == Category::Loop && mnemonic == "LoopStart") {
        loopStarts.emplace_back(eventIndex, event.tick);
        continue;
      }
      switch (event.category) {
        case Category::Note: {
          if (event.key < 0) {
            // The FF3 kick's events have no pitch (the model says so); inventing one would be a fabrication.
            ++keylessPercussionSkipped;
            break;
          }
          HubNote note;
          note.startTick = event.tick;
          note.durationTicks = codec::akao::audibleTicksOfNote(source, eventIndex);
          note.pitch = static_cast<double>(event.key);
          note.velocity = 1.0;  // the 2A03 has no per-note velocity field; the hub default is stated
          track.notes.push_back(note);
          ++notes;
          break;
        }
        case Category::Tie:
          ++ties;
          break;
        case Category::Tempo:
          if (mnemonic == "TempoBpm") {
            const double bpm = static_cast<double>(event.operand);  // FF2/FF3 land the BPM itself
            if (bpm > 0.0) {
              score.timing.tempoMap.push_back(HubTempoPoint{event.tick, bpm});
              ++tempoPoints;
            }
          } else if (mnemonic == "TempoTable") {
            ++tempoTableCommands;
          }
          break;
        case Category::Control:
          if (mnemonic == "Volume") {
            // THE DRIVER'S OWN LEVEL PROGRAM, PROJECTED (2026-11-14). The NES decoders emit one Volume event
            // per master tick the APU level actually changes (FF1's envelope program, ff1EnvelopeVolumeAt;
            // the model's contract is the RAW 0..15 constant-volume nibble). This walk used to COUNT them and
            // emit nothing, and the 2A03 renderer writes a constant volume per note, so every NES note rang at
            // one level for its whole gate: no attack, no decay, no release. The hub's Volume lane carries
            // 0..1, so the nibble lands as value/15.
            HubControlPoint point;
            point.tick = event.tick;
            point.param = HubLevelParam::Volume;
            // FF3's Volume landing uses opcode 0 with pre-scaled 0..127 values (nes_to_akao.cpp:731); FF1/FF2 carry
            // raw 4-bit 0..15 nibbles on nonzero opcodes.
            point.value = event.opcode == 0
                              ? std::clamp(static_cast<double>(event.operand) / 127.0, 0.0, 1.0)
                              : std::clamp(static_cast<double>(event.operand & 0x0F) / 15.0, 0.0, 1.0);
            track.controls.push_back(point);
            ++levelEvents;
          } else if (mnemonic == "Instrument" || mnemonic == "EnvPattern" || mnemonic == "NoiseOn") {
            // THE NES INSTRUMENT TIMELINE (2026-11-15): WHICH 2A03 VOICE, AND WHICH DUTY/NOISE CODE.
            //
            // The landed NES model names its voice with a program number on three event kinds - FF1's
            // `$E0-$EF` envelope pattern and FF2/FF3's `$F5-$F7` timbre both land as `Instrument` /
            // `EnvPattern` carrying `nesProgramNumber(voice, index)` on `Event::operand`, and FF3's noise
            // period re-arm lands as `NoiseOn` carrying the note's period code. NONE of them was projected:
            // the walk counted them as "other control events" and every plan note reached the engine with
            // `program = -1`.
            //
            // The consequence was the whole NES report of 2026-11-15: `NesApuRenderer` assigns its four
            // voices by PLAN ORDER, so two pulse tracks always got pulse 1 and pulse 2 at a hard-coded 50 %
            // duty each ("the tones are no longer perfect 12.5/25/50/75 % square waves"), and FF3's five
            // channels - pulse 1, pulse 2, triangle, noise, kick - overflowed the three melodic voices, so
            // the NOISE track was dropped and the KICK took the noise channel ("noise doesn't sound correct
            // anymore", "the NES kick dpcm is not working"). With the program on every note the engine can
            // send each track to its own 2A03 voice and set the duty/period the source asked for.
            //
            // The number is the model's own (the bank's `programMap` contract, nes_bank.h), so the row it
            // names is resolved with `articulationForProgram` exactly as the source-byte adapter resolves
            // its own program changes.
            int program = event.operand & 0x7F;
            if (mnemonic == "NoiseOn") {
              // The noise channel's key IS its 2A03 period code (the decoder says so; docs/38 §2.1), and
              // bit 7 selects the periodic (93-step) tap. Both are their own voice block in the bank, so
              // the arming becomes a program change onto that code's row.
              const int code = event.operand & 0x0F;
              const codec::nes::NesVoiceIndex voice = (event.operand & 0x80) != 0
                                                          ? codec::nes::NesVoiceIndex::NoisePeriodic
                                                          : codec::nes::NesVoiceIndex::Noise;
              program = static_cast<int>(codec::nes::nesProgramNumber(voice, code));
            }
            HubProgramChange change;
            change.tick = event.tick;
            change.program = program;
            std::size_t row = 0;
            if (resolveBankRow(bank, program, &row)) {
              change.instrumentId = "nes:art:" + std::to_string(row);
              ++resolvedPrograms;
            } else {
              ++unresolvedPrograms;
            }
            track.programs.push_back(std::move(change));
            ++programChanges;
            ++instrumentEvents;
          } else if (mnemonic == "PitchSlide") {
            ++pitchSlides;
          } else {
            ++otherControlEvents;
          }
          break;
        case Category::Loop:
        case Category::Jump: {
          const bool counted = mnemonic == "LoopUntil";
          const bool forever = mnemonic == "LoopForever";
          if (!counted && !forever) break;
          for (const std::pair<std::size_t, std::int32_t>& start : loopStarts) {
            if (static_cast<std::size_t>(event.target) != start.first) continue;
            LoopCandidate candidate;
            candidate.startTick = start.second;
            candidate.endTick = event.tick;
            candidate.kind = counted ? HubLoopKind::Counted : HubLoopKind::Infinite;
            candidate.executions = counted ? std::max(1, event.operand) : 1;
            if (candidate.endTick >= candidate.startTick) loops.push_back(candidate);
            break;
          }
          break;
        }
        default:
          break;
      }
    }
    score.tracks.push_back(std::move(track));
  }

  std::stable_sort(score.timing.tempoMap.begin(), score.timing.tempoMap.end(),
                   [](const HubTempoPoint& a, const HubTempoPoint& b) { return a.tick < b.tick; });
  score.timing.lengthTicks = lengthTicks;

  // ---- the loop: the widest edge pair across the channels ------------------------------------------
  if (!loops.empty()) {
    std::stable_sort(loops.begin(), loops.end(), [](const LoopCandidate& a, const LoopCandidate& b) {
      return (a.endTick - a.startTick) > (b.endTick - b.startTick);
    });
    const LoopCandidate& widest = loops.front();
    score.timing.loop.kind = widest.kind;
    score.timing.loop.startTick = widest.startTick;
    score.timing.loop.endTick = widest.endTick;
    score.timing.loop.executions = widest.kind == HubLoopKind::Counted ? widest.executions : 1;
  }

  // ---- the bank ------------------------------------------------------------------------------------
  std::size_t projected = 0;
  projectBank(bank, SourceDriver::Nes, &score, &result.report, &projected);

  // ---- the report ----------------------------------------------------------------------------------
  result.report.push_back("nes projection: " + std::to_string(score.tracks.size()) + " track(s), " +
                          std::to_string(notes) + " note(s), " + std::to_string(tempoPoints) +
                          " tempo point(s)");
  if (instrumentEvents > 0) {
    result.report.push_back("nes projection: " + std::to_string(instrumentEvents) +
                            " instrument event(s) projected as program change(s) (" +
                            std::to_string(resolvedPrograms) + " resolve to the bank's own 2A03 voice row, " +
                            std::to_string(unresolvedPrograms) + " unresolved without a bank); the 2A03 engine "
                            "selects each note's own voice, duty and noise code from them");
  }
  if (ties > 0) {
    result.report.push_back("nes projection: " + std::to_string(ties) +
                            " tie(s) are folded into the preceding note's audible length");
  }
  result.report.push_back("nes projection: the 2A03 has no per-note velocity; every note carries the hub "
                          "default 1.0");
  if (!loops.empty()) {
    result.report.push_back("nes projection: loop projected from the widest edge pair: " +
                            std::to_string(score.timing.loop.startTick) + ".." +
                            std::to_string(score.timing.loop.endTick) + " (" +
                            (score.timing.loop.kind == HubLoopKind::Infinite ? "infinite" : "counted") + ")");
    if (loops.size() > 1) {
      result.report.push_back("nes projection: " + std::to_string(loops.size() - 1) +
                              " other loop edge pair(s) are NOT projected - the hub has one loop and the "
                              "hardware has one per channel (nested repeats/another channel's loop), named "
                              "rather than merged");
    }
  } else {
    result.report.push_back("nes projection: no loop edge pair in the landed model; hub loop is None");
  }
  result.report.push_back("nes projection: the NES family has no S-DSP echo; echo is null");
  if (projected > 0) {
    result.report.push_back("nes projection: " + std::to_string(projected) +
                            " bank articulation(s) projected as instruments/samples; the NES route's bank is "
                            "the 2A03 voices transcoded to the PS1 ADPCM the Player plays (psx_adpcm / 44.1 "
                            "kHz), with encodedBytes the recorded source size (0 = unknown)");
  }
  if (keylessPercussionSkipped > 0) {
    result.report.push_back("nes projection: " + std::to_string(keylessPercussionSkipped) +
                            " key-less percussion note(s) are not projected as pitches; the model gives them "
                            "no pitch (the FF3 kick is synthesised), so none was invented");
  }
  if (tempoTableCommands > 0) {
    result.report.push_back("nes projection: NOT projected in this increment: " +
                            std::to_string(tempoTableCommands) +
                            " FF1 TempoTable command(s) (the per-engine length-table law is not expressed in "
                            "hub BPM units yet)");
  }
  if (levelEvents > 0 || otherControlEvents > 0 || pitchSlides > 0) {
    result.report.push_back(
        "nes projection: " + std::to_string(levelEvents) +
        " APU level event(s) projected as the hub's Volume lane (the driver's own 0..15 envelope nibble, "
        "value/15); NOT projected in this increment (named rather than silently dropped): " +
        std::to_string(otherControlEvents) + " other control event(s), " + std::to_string(pitchSlides) +
        " pitch-slide event(s); the 2A03 duty/noise-tap identity rides the note's program (the bank voice "
        "row), and the landed slide is relative to its note");
  }
  return result;
}

}  // namespace akseq::hub