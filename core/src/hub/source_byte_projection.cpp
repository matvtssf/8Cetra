// Akao Sequencer — the SOURCE-BYTE families -> neutral hub projection (docs/158 Phase 1).
//
// See the header for the contract and the named gaps. This file holds the shared N-SPC/Suzuki walk; the two
// families differ only in their tempo law and their report label, and keeping ONE walk means the hub cannot
// disagree with itself about what a note is between two dialects of the same engine family.

#include "akseq/hub/source_byte_projection.h"

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/nes/nes_bank.h"  // NesVoiceIndex/nesProgramNumber: the NES program contract
// `ninSpcRd1NoteCurve256`: the RD1 driver's own per-note pitch curve. It lives with the profile's
// other laws in the reader's header so this projection and the playback bridge read the same
// function (the native S-DSP path and the AKAO-shaped fallback must not disagree).
#include "akseq/codec/snes/ninspc_spc.h"
#include "akseq/codec/snes/konami_spc.h"
#include "akseq/codec/snes/konami_to_akao.h"
#include "akseq/codec/snes/mmx2_to_akao.h"  // mmx2VolumeScalarFor: the driver's own volume curve
#include "akseq/codec/snes/snesmod_spc.h"
#include "akseq/edit/effect_lanes.h"
#include "akseq/chip/snes_gain.h"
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
// docs/132 §9.8.6, measured on three headless Mesen captures: the N-SPC vibrato's PEAK-TO-PEAK swing is 0.778 x
// the depth operand, in cents (the driver's offset is ±(depth*index)>>8 pitch-word units and 256 units = 1
// semitone, which makes the swing constant in cents across octaves). Cents here are the hub's `depthCents`, which
// `HubVibrato` documents as peak-to-peak and the S-DSP engine swings at ±depthCents/2.
constexpr double kNinSpcVibratoPeakToPeakPerDepth = 0.778;

const char* familyLabel(SourceDriver driver) noexcept {
  switch (driver) {
    case SourceDriver::NinSnes: return "n-spc";
    case SourceDriver::SuzukiSnes: return "suzuki";
    case SourceDriver::LufiaSnes: return "lufia";
    case SourceDriver::CapcomSnes: return "mmx2";
    case SourceDriver::KonamiSnes: return "konamisnes";
    case SourceDriver::SnesMod: return "snesmod";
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
    case SourceDriver::CapcomSnes: return "mmx2";
    case SourceDriver::KonamiSnes: return "konamisnes";
    case SourceDriver::SnesMod: return "snesmod";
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
    case SourceDriver::CapcomSnes:
      // MMX2's `$05` carries a u16 BE field: BPM = 78.125 * (field/256)
      // (docs/237 section 237.6, T0 = 32768/field verified against the boot write).
      if (event.operandBytes >= 2) {
        const int field = (event.raw[0] << 8) | event.raw[1];
        return field == 0 ? 0.0 : 78.125 * (static_cast<double>(field) / 256.0);
      }
      return 0.0;
    case SourceDriver::KonamiSnes: {
      const auto ver = sequence.konamiVersion != 0
                           ? static_cast<codec::snes::KonamiSnesVersion>(sequence.konamiVersion)
                           : codec::snes::KonamiSnesVersion::V1;
      return codec::snes::konamiBpmFor(ver, event.raw[0]);
    }
    case SourceDriver::SnesMod:
      return codec::snes::snesModBpmFor(
          event.raw[0], sequence.snesModTickNumerator != 0u ? sequence.snesModTickNumerator
                                                            : codec::snes::kSnesModModifiedTickNumerator);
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
    region.volume = (driver == SourceDriver::KonamiSnes)
                        ? 1.0
                        : static_cast<double>(articulation.sourceVolume) / 127.0;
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
    // THE LOOP-GRID CORRECTION COMES OUT TOO (measured 2026-11-15, the SMRPG oracle A/B). `fineTuneCents`
    // folds the PSX transcode's loop-stretch compensation on top of the stored-rate shift; the engine
    // sounds the ORIGINAL BRR, whose loop is the hardware's own and never stretched, so a correction that
    // made the resampled row loop cleanly detuned the native row by exactly its own value (Flower Garden
    // 103's lead row carried +417.7c for its 44100 Hz store and played +417c sharp).
    sample.tuneCents =
        articulation.fineTuneCents - rateShift.cents - articulation.loopPitchCorrectionCents;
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
  // THE KEY MATCH IS THE PRIMARY ONE AND IT MUST NOT REQUIRE `percussionIndex` (2026-11-16, the user's "the snare
  // is too short"). N-SPC's kit rows carry `drumUnityKey` (48/36 + slot) and NO percussionIndex - that field is the
  // SUZUKI kit alias's index - so the old `percussionIndex < 0 -> continue` guard skipped every N-SPC drum row.
  // SMW's percussion then fell back to the track's melodic row and every hit took ITS envelope: the plan carried 24
  // identical lanes of 24 ms decay / 13% sustain / 12 ms release, and the rendered hits died in 25..45 ms where the
  // hardware's ring 245..330 ms (spcplay, SMW 08 percussion track solo).
  if (drumKey >= 0) {
    for (std::size_t i = 0; i < bank->articulations.size(); ++i) {
      if (bank->articulations[i].drumUnityKey == drumKey) {
        *row = i;
        return true;
      }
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
constexpr std::array<std::uint8_t, 16> kNinSpcVelocityTableEarlier = {
    0x08, 0x12, 0x1B, 0x24, 0x2C, 0x35, 0x3E, 0x47, 0x51, 0x5A, 0x62, 0x6B, 0x7D, 0x8F, 0xA1, 0xB3};
// SUPER METROID'S OWN VELOCITY TABLE: ARAM $5808 in every snapshot, named by the driver's note-param
// dispatch (the probe reads it, so this constant is the MEASURED table and not an assumption). It is
// what VGMTrans calls the "Intelli" set and it differs from the canonical Standard one at four
// indices by one or two units in 255.
constexpr std::array<std::uint8_t, 16> kNinSpcVelocityTableRd1 = {
    0x19, 0x32, 0x4C, 0x65, 0x72, 0x7F, 0x8C, 0x98, 0xA5, 0xB2, 0xBF, 0xCB, 0xD8, 0xE5, 0xF2, 0xFC};

// The bridge's expression cell for a velocity index, normalized to the 0..1 the engine multiplies.
double ninSpcVelocityGain(int velocityIndex, bool earlierTable = false, bool rd1Table = false) {
  const int index = std::clamp(velocityIndex, 0, 15);
  const auto& table = rd1Table ? kNinSpcVelocityTableRd1
                               : (earlierTable ? kNinSpcVelocityTableEarlier : kNinSpcVelocityTable);
  return static_cast<double>((table[static_cast<std::size_t>(index)] / 2) & 0x7f) / 127.0;
}

bool detectEarlierNinSpc(const codec::akao::Sequence& sequence,
                         const SourceByteProjectionOptions& options) noexcept {
  if (sequence.driver != SourceDriver::NinSnes) return false;
  if (options.sourceDriver == "smw") return true;
  for (const Track& track : sequence.tracks) {
    for (const codec::akao::Event& event : track.events) {
      const std::string_view mn = mnemonicOf(event);
      if ((mn == "ProgramChange" && event.opcode == 0xDA) ||
          (mn == "Pan" && event.opcode == 0xDB) ||
          (mn == "PanFade" && event.opcode == 0xDC) ||
          (mn == "PitchSlide" && event.opcode == 0xDD) ||
          (mn == "VibratoOn" && event.opcode == 0xDE) ||
          (mn == "VibratoOff" && event.opcode == 0xDF) ||
          (mn == "MasterVolume" && event.opcode == 0xE0) ||
          (mn == "MasterVolumeFade" && event.opcode == 0xE1) ||
          (mn == "Tempo" && event.opcode == 0xE2) ||
          (mn == "Volume" && event.opcode == 0xE7) ||
          (mn == "Rest" && event.opcode == 0xC7) ||
          (mn == "Percussion" && event.opcode >= 0xD0 && event.opcode <= 0xD9)) {
        return true;
      }
    }
  }
  return false;
}

void upsertAdsrLane(std::vector<HubAdsrLane>& envelopes, std::int32_t tick,
                    HubAdsrLane lane) {
  lane.tick = tick;
  for (HubAdsrLane& existing : envelopes) {
    if (existing.tick == tick) {
      existing = lane;
      return;
    }
  }
  envelopes.push_back(lane);
}

// Konami SNES (V2-V6) release GAIN byte conversion ($1C43..$1C5D in Dracula X ARAM):
//   >= 200 ($C8): exponential decrease ((arg - 200) & 0x1F) | 0xA0
//   100..199 ($64..$C7): linear decrease ((arg - 100) & 0x1F) | 0x80
//   < 100: disabled (normal 8 ms KOFF release)
[[nodiscard]] std::uint8_t convertKonamiReleaseGain(std::uint8_t raw) noexcept {
  if (raw >= 200u) return static_cast<std::uint8_t>(((raw - 200u) & 0x1Fu) | 0xA0u);
  if (raw >= 100u) return static_cast<std::uint8_t>(((raw - 100u) & 0x1Fu) | 0x80u);
  return 0u;
}

[[nodiscard]] HubAdsrLane hubAdsrLaneForKonamiState(std::uint8_t adsr1, std::uint8_t adsr2,
                                                    std::uint8_t releaseGain) noexcept {
  HubAdsrLane lane = (adsr1 & 0x80u) != 0u ? hub::envelopeLaneFromSdspRegisters(adsr1, adsr2)
                                           : hub::envelopeLaneFromSdspGain(adsr2);
  if ((releaseGain & 0x80u) != 0u) {
    const unsigned rate = static_cast<unsigned>(releaseGain & 0x1Fu);
    if ((releaseGain & 0xE0u) == 0xA0u) {
      const double ms = chip::snes::gainDecayToSilenceMs(rate);
      lane.releaseSeconds = std::isfinite(ms) ? (ms / 1000.0) : 120.0;
      lane.linearRelease = false;
    } else if ((releaseGain & 0xE0u) == 0x80u) {
      const std::uint16_t period = chip::snes::kGainPeriodSamples[std::min<unsigned>(rate, 31u)];
      lane.releaseSeconds =
          (rate == 0u || period == 0u) ? 60.0 : std::min(60.0, (64.0 * static_cast<double>(period)) / 32000.0);
      lane.linearRelease = true;
    }
  } else {
    lane.releaseSeconds = 0.008;
    lane.linearRelease = true;
  }
  return lane;
}

void upsertEnvelopeLane(std::vector<HubAdsrLane>& envelopes, std::int32_t tick,
                        const play::AkaoArticulation& articulation) {
  HubAdsrLane seeded = hub::envelopeLaneForArticulation(articulation);
  seeded.tick = tick;
  for (HubAdsrLane& lane : envelopes) {
    if (lane.tick == tick) {
      lane = seeded;
      return;
    }
  }
  envelopes.push_back(seeded);
}

// THE CAPCOM DEFAULT KEY-OFF GAIN. The driver switches the voice to GAIN on key-off even
// when the track carries no `$1D`; without this the bank row's 8 ms ADSR release stayed and
// some Title notes had no fade (the owner's "missing gain envelopes on some notes"). Use the
// driver's documented default rate 17 (~2.65 s); a later `$1D` still replaces it.
void upsertCapcomEnvelope(std::vector<HubAdsrLane>& envelopes, std::int32_t tick,
                          const play::AkaoArticulation& articulation, double releaseSeconds) {
  upsertEnvelopeLane(envelopes, tick, articulation);
  for (HubAdsrLane& lane : envelopes) {
    if (lane.tick == tick) lane.releaseSeconds = releaseSeconds;
  }
}

// THE DRIVER'S OWN RELEASE RATE (MMX2 $1D). The S-DSP's ADSR key-off is a fixed 8 ms, but the driver writes
// a GAIN release rate per track: Title carries 88 $1D events with operands 19-25, i.e. 0.44-1.77 s. The old
// projection dropped the command, so every released note snapped off in 8 ms - the owner's "there's supposed
// to be more release on the notes when they are released" and the 1-up's staccato. Seed the current row's lane
// at the command's tick with the GAIN rate's -60 dB time.
void upsertReleaseLane(std::vector<HubAdsrLane>& envelopes, std::int32_t tick,
                       const play::AkaoArticulation& articulation, double releaseSeconds) {
  HubAdsrLane seeded = hub::envelopeLaneForArticulation(articulation);
  seeded.tick = tick;
  seeded.releaseSeconds = releaseSeconds;
  for (HubAdsrLane& lane : envelopes) {
    if (lane.tick == tick) {
      lane = seeded;
      return;
    }
  }
  envelopes.push_back(seeded);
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

  if (driver != SourceDriver::NinSnes && driver != SourceDriver::SuzukiSnes &&
      driver != SourceDriver::CapcomSnes && driver != SourceDriver::KonamiSnes &&
      driver != SourceDriver::SnesMod) {
    result.report.push_back(label +
                            " projection: REFUSED - the source-byte adapter covers N-SPC, Suzuki and "
                            "Mega Man X2 documents; driver id " +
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
  int mmx2StalledSlurs = 0;
  int mmx2DefaultGlides = 0;    // a slur with no `$0D` rate: the driver's glide stalls on a downward target
  int vibratoPoints = 0;
  int projectedVibratoPoints = 0;  // the Control-event path's own vibrato, projected at the measured LFO law
  int tremoloPoints = 0;
  int pitchPoints = 0;
  int otherLanePoints = 0;
  int invertedEchoVolumes = 0;
  int drumHitsRouted = 0;
  int drumProgramRestores = 0;
  int drumHitsUnrouted = 0;
  int drumHitsSilent = 0;
  std::int32_t lengthTicks = 0;

  const bool isEarlierNinSpc = detectEarlierNinSpc(sequence, options);
  // SUPER METROID (the RD1 driver): its own velocity table and its per-note pitch curve. The flag on
  // the model is the authority - the decode sets it from the PROBED profile - and the route's id is
  // the fallback for a caller that built the model by hand.
  const bool isRd1NinSpc = sequence.ninspcNoteCurve != 0 || options.sourceDriver == "supermetroid";

  struct GlobalMasterVolPoint {
    std::int32_t tick = 0;
    double value = 1.0;
    std::int32_t fadeTicks = 0;
  };
  // N-SPC MasterVolume / MasterVolumeFade writes the song-global DP register ($57 SMW, $59 AR1/AR2)
  // rather than a per-voice cell. Collect every MasterVolume / MasterVolumeFade across tracks, sort
  // in tick order, apply any AR2 $E5 offset (`ninspcMasterVolSubtract`), and resolve active fades so
  // every N-SPC track receives the identical global Expression timeline.
  struct NinSpcRawRampCmd {
    std::int32_t tick = 0;
    std::size_t order = 0;
    bool isFade = false;
    std::int32_t duration = 0;
    double value = 1.0;
  };
  auto resolveNinSpcRamp = [](const std::vector<NinSpcRawRampCmd>& cmds, double initialValue,
                              std::vector<GlobalMasterVolPoint>* out) {
    out->clear();
    double current = initialValue;
    bool fadeActive = false;
    std::int32_t fadeStartTick = 0;
    std::int32_t fadeEndTick = 0;
    double fadeFrom = initialValue;
    double fadeTo = initialValue;
    auto evalActive = [&](std::int32_t atTick) noexcept {
      if (!fadeActive) return current;
      if (atTick >= fadeEndTick || fadeEndTick <= fadeStartTick) return fadeTo;
      if (atTick <= fadeStartTick) return fadeFrom;
      const double t = static_cast<double>(atTick - fadeStartTick) /
                       static_cast<double>(fadeEndTick - fadeStartTick);
      return fadeFrom + (fadeTo - fadeFrom) * t;
    };
    auto finishFadeAt = [&](std::int32_t cutTick) {
      if (!fadeActive) return;
      if (cutTick >= fadeEndTick) {
        out->push_back(GlobalMasterVolPoint{fadeEndTick, fadeTo, 0});
        current = fadeTo;
      } else {
        const double v = evalActive(cutTick);
        out->push_back(GlobalMasterVolPoint{cutTick, v, 0});
        current = v;
      }
      fadeActive = false;
    };
    const bool hasTickZeroSet =
        !cmds.empty() && cmds.front().tick == 0 && !cmds.front().isFade;
    if (!hasTickZeroSet) {
      out->push_back(GlobalMasterVolPoint{0, initialValue, 0});
    }
    for (const NinSpcRawRampCmd& c : cmds) {
      finishFadeAt(c.tick);
      if (!c.isFade || c.duration <= 0) {
        current = std::clamp(c.value, 0.0, 1.0);
        out->push_back(GlobalMasterVolPoint{c.tick, current, 0});
      } else {
        out->push_back(GlobalMasterVolPoint{c.tick, current, c.duration});
        fadeActive = true;
        fadeStartTick = c.tick;
        fadeEndTick = c.tick + c.duration;
        fadeFrom = current;
        fadeTo = std::clamp(c.value, 0.0, 1.0);
      }
    }
    if (fadeActive) {
      out->push_back(GlobalMasterVolPoint{fadeEndTick, fadeTo, 0});
    }
  };
  std::vector<GlobalMasterVolPoint> globalMasterVolume;
  if (driver == SourceDriver::NinSnes) {
    std::vector<NinSpcRawRampCmd> cmds;
    std::size_t order = 0;
    for (const Track& source : sequence.tracks) {
      for (const codec::akao::Event& event : source.events) {
        if (event.category != Category::Control) continue;
        const std::string_view mn = mnemonicOf(event);
        if (mn == "MasterVolume" && event.operandBytes >= 1) {
          const int adjusted =
              std::max(0, static_cast<int>(event.raw[0]) -
                              static_cast<int>(sequence.ninspcMasterVolSubtract));
          cmds.push_back(NinSpcRawRampCmd{event.tick, order++, false, 0,
                                          static_cast<double>(adjusted) / 255.0});
        } else if (mn == "MasterVolumeFade" && event.operandBytes >= 2) {
          cmds.push_back(NinSpcRawRampCmd{event.tick, order++, true,
                                          static_cast<std::int32_t>(event.raw[0]),
                                          static_cast<double>(event.raw[1]) / 255.0});
        }
      }
    }
    std::stable_sort(cmds.begin(), cmds.end(), [](const NinSpcRawRampCmd& a, const NinSpcRawRampCmd& b) {
      if (a.tick != b.tick) return a.tick < b.tick;
      return a.order < b.order;
    });
    // N-SPC init (`MOV $57/#$C0` in SMW, `MOV $59/#$C0` in ActRaiser): default master volume is 0xC0.
    resolveNinSpcRamp(cmds, 192.0 / 255.0, &globalMasterVolume);
  }
  std::vector<HubTempoPoint> preTempoMap;
  std::vector<std::pair<std::int32_t, std::uint8_t>> preKonamiTempoMap;
  for (const Track& source : sequence.tracks) {
    for (const codec::akao::Event& event : source.events) {
      if (event.category != Category::Tempo) continue;
      if (mnemonicOf(event) == "Tempo") {
        const double bpm = tempoBpmFor(sequence, event);
        if (bpm > 0.0) preTempoMap.push_back(HubTempoPoint{event.tick, bpm});
        if (driver == SourceDriver::KonamiSnes && event.operandBytes >= 1) {
          preKonamiTempoMap.emplace_back(event.tick, event.raw[0]);
        }
      }
    }
  }
  std::stable_sort(preTempoMap.begin(), preTempoMap.end(),
                   [](const HubTempoPoint& a, const HubTempoPoint& b) { return a.tick < b.tick; });
  std::stable_sort(preKonamiTempoMap.begin(), preKonamiTempoMap.end(),
                   [](const auto& a, const auto& b) { return a.first < b.first; });

  // SNESMOD's runtime echo state and its EVOL automation, folded from the decoder's own replayable
  // EchoVolume/Feedback/Delay/Routing controls below.  It starts from the model's echo state.
  codec::akao::SnesEchoState snesModEchoRuntime = sequence.snesEcho;
  std::vector<HubEchoVolumePoint> snesModEchoVolumePoints;

  // THE S-DSP NOISE ROUTING (docs/254).  The SNESMOD snapshots carry no live DSP registers, so the only
  // source of NON (which voices output the noise generator) and FLG.NCK (its one clock) is the decoded
  // command stream: S09/S0A arrive as NoiseOn / NoiseOff per voice, S0B/S0C as all-on / all-off (which
  // the decoder expands to every voice), S1x/S2x as NoiseClock with the S-DSP NCK in bit 7.  Build one
  // chip-level lane from every track; the fixed-slot S-DSP engine applies mask bits to the same-numbered
  // voice slots.  A source with no noise commands gets no lane.
  std::optional<hub::HubNoiseState> snesModNoise;
  std::optional<hub::HubPitchModState> snesModPitchMod;
  if (driver == SourceDriver::SnesMod) {
    struct NoiseCommand {
      std::int32_t tick = 0;
      int order = 0;
      int kind = 0;  // 0 = mask off, 1 = mask on, 2 = clock
      std::uint8_t value = 0;
    };
    std::vector<NoiseCommand> commands;
    struct PitchModCommand {
      std::int32_t tick = 0;
      int order = 0;
      int track = 0;
      int value = 0;  // 0 = mask off, 1 = mask on
    };
    std::vector<PitchModCommand> pitchModCommands;
    int order = 0;
    for (std::size_t trackIndex = 0; trackIndex < sequence.tracks.size(); ++trackIndex) {
      for (const codec::akao::Event& event : sequence.tracks[trackIndex].events) {
        if (event.category != Category::Control) continue;
        const std::string_view mn = mnemonicOf(event);
        if (mn == "NoiseOn" || mn == "NoiseOff") {
          commands.push_back(NoiseCommand{event.tick, order++, mn == "NoiseOn" ? 1 : 0,
                                          static_cast<std::uint8_t>(trackIndex & 0x7Fu)});
        } else if (mn == "NoiseClock" && event.operandBytes >= 1) {
          commands.push_back(NoiseCommand{event.tick, order++, 2,
                                          static_cast<std::uint8_t>(event.raw[0] & 0x1Fu)});
        } else if (mn == "PitchModOn" || mn == "PitchModOff") {
          pitchModCommands.push_back(PitchModCommand{
              event.tick, order++, static_cast<int>(trackIndex), mn == "PitchModOn" ? 1 : 0});
        }
      }
    }
    if (!commands.empty()) {
      std::stable_sort(commands.begin(), commands.end(),
                       [](const NoiseCommand& a, const NoiseCommand& b) {
                         if (a.tick != b.tick) return a.tick < b.tick;
                         return a.order < b.order;
                       });
      hub::HubNoiseState noise;
      std::uint8_t mask = 0;
      int clock = 0;
      for (const NoiseCommand& command : commands) {
        if (command.kind == 2) {
          const int nextClock = static_cast<int>(command.value) & 0x1F;
          if (nextClock != clock) {
            clock = nextClock;
            noise.clockPoints.push_back(hub::HubNoiseClockPoint{command.tick,
                                                                static_cast<std::uint8_t>(clock)});
          }
          continue;
        }
        if (command.value >= 8u) continue;  // the S-DSP has eight voices; nothing else can be audible
        const std::uint8_t bit = static_cast<std::uint8_t>(1u << command.value);
        const std::uint8_t nextMask =
            command.kind == 1 ? static_cast<std::uint8_t>(mask | bit)
                              : static_cast<std::uint8_t>(mask & ~bit);
        if (nextMask != mask) {
          mask = nextMask;
          noise.maskPoints.push_back(hub::HubNoiseMaskPoint{command.tick, mask});
        }
      }
      if (!noise.maskPoints.empty() || !noise.clockPoints.empty()) {
        snesModNoise = std::move(noise);
      }
    }
    if (!pitchModCommands.empty()) {
      std::stable_sort(pitchModCommands.begin(), pitchModCommands.end(),
                       [](const PitchModCommand& a, const PitchModCommand& b) {
                         if (a.tick != b.tick) return a.tick < b.tick;
                         return a.order < b.order;
                       });
      hub::HubPitchModState pmon;
      std::uint8_t mask = 0;
      for (const PitchModCommand& command : pitchModCommands) {
        if (command.track < 0 || command.track >= 8) continue;
        const std::uint8_t bit = static_cast<std::uint8_t>(1u << command.track);
        const std::uint8_t nextMask =
            command.value != 0 ? static_cast<std::uint8_t>(mask | bit)
                               : static_cast<std::uint8_t>(mask & ~bit);
        if (nextMask != mask) {
          mask = nextMask;
          pmon.maskPoints.push_back(hub::HubPitchModMaskPoint{command.tick, mask});
        }
      }
      if (!pmon.maskPoints.empty()) {
        snesModPitchMod = std::move(pmon);
      }
    }
  }

  for (std::size_t trackIndex = 0; trackIndex < sequence.tracks.size(); ++trackIndex) {
    const Track& source = sequence.tracks[trackIndex];
    HubTrack track;
    track.id = static_cast<int>(trackIndex);
    track.voiceKind = source.voiceKind == codec::akao::VoiceKind::Percussion ? "percussion" : "melodic";
    track.endTick = source.endTick;
    lengthTicks = std::max(lengthTicks, source.endTick);

    int velocityIndex = 15;
    int trackProgram = -1;
    bool drumProgramInForce = false;
    bool slurActive = false;
    int suzukiDurationRate = 0;
    int mmx2PortamentoTime = 0;  // the last `$0D`: portamento rate
    // THE CAPCOM LFO (docs/237 §237.4, VGMTrans CapcomSnesDefinitions.h): $1A type 0/1 set
    // vibrato/tremolo depth, type 2 sets the shared rate, type 3 toggles reset-on-note vs free-running.
    double mmx2LfoRateHz = 0.0;
    double mmx2VibratoDepth127 = 0.0;
    double mmx2TremoloDepth127 = 0.0;
    bool mmx2LfoFreeRunning = false;  // hardware $0508/$05DE inits $0100+X = $10 (reset-on-note)
    double mmx2CurrentPitch = 0.0;
    bool mmx2HasPrevPitch = false;
    bool mmx2SubStepActive = false;
    double mmx2HwRemTicks = 0.0;
    double mmx2HwTick = 0.0;
    // Hardware BGM ($05E1) and SFX ($050C) both init $0248+X = $B8 (GAIN exp release rate 24, ~553 ms -60 dB).
    double mmx2ReleaseSeconds = chip::snes::gainDecayToSilenceMs(24) / 1000.0;
    auto mmx2StretchFor = [](int key) -> double {
      const int y = key - 1;
      if (y >= 52) return static_cast<double>(y - 52) / 256.0;
      if (y < 19) return -static_cast<double>(2 * (19 - y)) / 256.0;
      return 0.0;
    };
    auto mmx2ActiveBpmAt = [&](std::int32_t atTick) -> double {
      double bpm = 120.0;
      for (const hub::HubTempoPoint& point : preTempoMap) {
        if (point.tick <= atTick && point.bpm > 0.0) bpm = point.bpm;
      }
      return bpm;
    };
    auto mmx2PortamentoDurationTicks = [&](double deltaSemitones, std::int32_t atTick) -> std::int32_t {
      // Hardware $075F CALL $0B77 runs at 62.5 Hz (16 ms) wall-clock: 2*time/256 = time/128 semitones
      // per 16 ms while sequencer ticks advance at bpm / 78.125 ticks per 16 ms.
      const double ticksPerStep = mmx2ActiveBpmAt(atTick) / 78.125;
      const double semitonesPerStep = static_cast<double>(mmx2PortamentoTime) / 128.0;
      return std::max<std::int32_t>(
          1, static_cast<std::int32_t>(std::lround((deltaSemitones / semitonesPerStep) * ticksPerStep)));
    };
    auto mmx2AdvanceSubStep = [&](std::int32_t nominalTick, std::int32_t nominalDelta) -> std::int32_t {
      // Hardware $0786..$07D3 processes at most one note/rest per 16 ms interrupt; sub-step notes
      // accumulate debt until absorbed by longer notes/rests (e.g. SFX 4/5 fast triplet arpeggios).
      const double stepTicks = mmx2ActiveBpmAt(nominalTick) / 78.125;
      const double nominalLen = static_cast<double>(std::max<std::int32_t>(0, nominalDelta));
      if (!mmx2SubStepActive && nominalLen > 0.0 && stepTicks > 0.0 && nominalLen < stepTicks) {
        mmx2SubStepActive = true;
        mmx2HwTick = static_cast<double>(nominalTick);
        mmx2HwRemTicks = 0.0;
      }
      if (!mmx2SubStepActive || nominalLen <= 0.0 || stepTicks <= 0.0) {
        return std::max<std::int32_t>(0, nominalDelta);
      }
      const double prevHwTick = mmx2HwTick;
      mmx2HwRemTicks += nominalLen;
      int steps = 0;
      do {
        mmx2HwRemTicks -= stepTicks;
        ++steps;
      } while (mmx2HwRemTicks > 0.0 && steps < 4096);
      mmx2HwTick += static_cast<double>(steps) * stepTicks;
      const std::int32_t hwSpan = std::max<std::int32_t>(
          1, static_cast<std::int32_t>(std::lround(mmx2HwTick - prevHwTick)));
      if (mmx2HwTick <= static_cast<double>(nominalTick + nominalDelta) + 0.5 &&
          mmx2HwRemTicks <= 0.0) {
        mmx2SubStepActive = false;
        mmx2HwRemTicks = 0.0;
      }
      return hwSpan;
    };
    double tuningSemitones = 0.0;
    // SNESMOD's Tuning events are per-tick pitch offsets relative to the sounding note (pitch slides,
    // vibrato, arpeggio, glissando).  They are the transient pitch lane; the note's own pitch stays
    // the pattern key, and this list becomes the hub's HubPitchSlide lane below.
    std::vector<std::pair<std::int32_t, double>> snesModTuningPoints;
    int lastGlobalTranspose = 0;
    double konamiSeqTuningSt = 0.0;
    double konamiLoopPitchSt = 0.0;
    int konamiLastTranspose = 0;
    int konamiPortamentoSpeed = 0;
    double konamiChanVol = 255.0;
    int konamiLastVel = 127;
    int konamiLastInsVol = 0;
    double konamiNoteBaseAmp = 1.0;
    bool konamiFadeActive = false;
    std::int32_t konamiFadeStartTick = 0;
    std::int32_t konamiFadeEndTick = 0;
    double konamiFadeStartVol = 255.0;
    double konamiFadeTargetVol = 255.0;
    std::uint8_t konamiTempoByte = 0x60u;
    std::uint8_t konamiAdsr1 = 0x8Fu;
    std::uint8_t konamiAdsr2 = 0xE0u;
    std::uint8_t konamiReleaseGain = 0u;
    bool konamiHasEnvState = false;
    bool snesModAdsrActive = false;
    std::uint8_t snesModAdsr1 = 0;
    std::uint8_t snesModAdsr2 = 0xE0u;
    const auto konamiTempoByteAt = [&](std::int32_t atTick) -> std::uint8_t {
      if (preKonamiTempoMap.empty()) return konamiTempoByte;
      bool found = false;
      std::uint8_t val = preKonamiTempoMap.front().second;
      for (const auto& entry : preKonamiTempoMap) {
        if (entry.first <= atTick) {
          val = entry.second;
          found = true;
        } else {
          break;
        }
      }
      return found ? val : preKonamiTempoMap.front().second;
    };
    const auto konamiVersion = sequence.konamiVersion != 0
                                   ? static_cast<codec::snes::KonamiSnesVersion>(sequence.konamiVersion)
                                   : codec::snes::KonamiSnesVersion::V1;
    const auto konamiAmpFor = [&](int vel, double chanVol, int insVol) -> double {
      if (konamiVersion == codec::snes::KonamiSnesVersion::V1) {
        return std::clamp((std::clamp(vel, 1, 127) / 127.0) * (std::clamp(chanVol, 0.0, 255.0) / 255.0) *
                              std::max(0.0, 1.0 - static_cast<double>(insVol) / 72.0),
                          0.0, 1.0);
      }
      const int idx = ((std::clamp(vel, 1, 127) *
                        std::clamp(static_cast<int>(std::lround(chanVol)), 0, 255)) >>
                       8) -
                      insVol;
      if (idx <= 0) return 0.0;
      return static_cast<double>(codec::snes::konamiSnesVolumeScalar(
                 konamiVersion, static_cast<std::uint8_t>(std::clamp(idx, 1, 127)))) /
             127.0;
    };
    const auto konamiAdvanceFadeTo = [&](std::int32_t targetTick, bool emitSteps) {
      if (!konamiFadeActive) return;
      const std::int32_t span = konamiFadeEndTick - konamiFadeStartTick;
      if (span <= 0 || targetTick >= konamiFadeEndTick) {
        konamiChanVol = konamiFadeTargetVol;
        if (emitSteps && konamiNoteBaseAmp > 0.0) {
          HubControlPoint pt;
          pt.tick = konamiFadeEndTick;
          pt.param = HubLevelParam::Volume;
          pt.value = std::clamp(konamiAmpFor(konamiLastVel, konamiChanVol, konamiLastInsVol) /
                                    konamiNoteBaseAmp,
                                0.0, 1.0);
          track.controls.push_back(pt);
          ++controlPoints;
        }
        konamiFadeActive = false;
        return;
      }
      if (targetTick <= konamiFadeStartTick) return;
      if (emitSteps && konamiNoteBaseAmp > 0.0) {
        const std::int32_t stepSpan = targetTick - konamiFadeStartTick;
        const int steps = std::clamp<int>(stepSpan / 4, 1, 16);
        for (int s = 1; s <= steps; ++s) {
          const std::int32_t stTick = konamiFadeStartTick + (stepSpan * s) / steps;
          const double frac = static_cast<double>(stTick - konamiFadeStartTick) / static_cast<double>(span);
          const double cv = konamiFadeStartVol + (konamiFadeTargetVol - konamiFadeStartVol) * frac;
          HubControlPoint pt;
          pt.tick = stTick;
          pt.param = HubLevelParam::Volume;
          pt.value = std::clamp(konamiAmpFor(konamiLastVel, cv, konamiLastInsVol) / konamiNoteBaseAmp,
                                0.0, 1.0);
          track.controls.push_back(pt);
          ++controlPoints;
        }
      }
      const double frac = static_cast<double>(targetTick - konamiFadeStartTick) / static_cast<double>(span);
      konamiChanVol = konamiFadeStartVol + (konamiFadeTargetVol - konamiFadeStartVol) * frac;
      konamiFadeStartTick = targetTick;
      konamiFadeStartVol = konamiChanVol;
    };
    int lastTrackTranspose = 0;
    int lastEffectiveTranspose = 0;
    std::int32_t lastNoteOrTieStartTick = -1;
    std::int32_t lastNoteOrTieEndTick = -1;

    for (std::size_t eventIndex = 0; eventIndex < source.events.size(); ++eventIndex) {
      const codec::akao::Event& event = source.events[eventIndex];
      const std::int32_t evTick =
          (driver == SourceDriver::CapcomSnes && mmx2SubStepActive)
              ? std::max(event.tick, static_cast<std::int32_t>(std::lround(mmx2HwTick)))
              : event.tick;
      lengthTicks = std::max(lengthTicks, evTick + std::max(0, event.duration));
      if (event.category == Category::Control && mnemonicOf(event) == "NoteParam" &&
          event.operandBytes >= 1) {
        velocityIndex = static_cast<int>(event.raw[0] & 0x0F);
        continue;
      }
      switch (event.category) {
        case Category::Note: {
          if (event.key < 0) break;
          lastNoteOrTieStartTick = evTick;
          lastNoteOrTieEndTick = evTick + std::max<std::int32_t>(0, event.deltaTime);
          std::int32_t dur = codec::akao::audibleTicksOfNote(source, eventIndex);
          // THE MMX2 GATE LAW (docs/237 §237.4, the driver's own note-off timer):
          // gate = len * durationRate >> 8 with VGMTrans's +$80 rounding; a slurred note
          // or rate 0 never keys off (full length). Without this the editor showed
          // full-length notes while the bridge played gated ones — the WYSIWYG split.
          if (driver == SourceDriver::CapcomSnes) {
            const std::int32_t hwSpan = mmx2AdvanceSubStep(event.tick, event.deltaTime);
            const std::uint8_t rate = event.raw.size() > 0 ? event.raw[0] : 0;
            const bool slurred = event.raw.size() > 1 && event.raw[1] != 0;
            const int len = std::max(0, std::max(event.duration, hwSpan));
            int gate = len;
            if (!slurred && rate != 0) {
              gate = std::min(len, std::max(1, (len * rate + 0x80) >> 8));
            }
            dur = std::max(0, gate);
            lengthTicks = std::max(lengthTicks, evTick + hwSpan);
          }
          if (driver == SourceDriver::SuzukiSnes && suzukiDurationRate > 0) {
            dur = suzukiDurationRate >= 15 ? std::max(1, dur - 1)
                                           : std::max(1, dur * suzukiDurationRate / 16 + 1);
          }
          // MMX2 SLUR = LEGATO GLIDE (docs/237 §237.10b): a note whose carry byte says the
          // PREVIOUS note was slurred does not re-key. The driver holds the sounding voice and
          // glides its pitch to the new key at the `$0D` portamento rate.
          if (driver == SourceDriver::CapcomSnes && event.raw.size() > 2 && event.raw[2] != 0 &&
              !track.notes.empty()) {
            const double targetPitch =
                static_cast<double>(event.key) + mmx2StretchFor(event.key) + tuningSemitones;
            HubNote& sounding = track.notes.back();
            sounding.durationTicks =
                std::max(sounding.durationTicks,
                         (evTick + std::max(0, dur)) - sounding.startTick);
            const double fromPitch = mmx2HasPrevPitch ? mmx2CurrentPitch : sounding.pitch;
            const double deltaSemitones = std::abs(targetPitch - fromPitch);
            mmx2CurrentPitch = targetPitch;
            mmx2HasPrevPitch = true;
            if (deltaSemitones > 1e-6) {
              HubPitchSlide slide;
              slide.tick = evTick;
              if (mmx2PortamentoTime > 0) {
                slide.durationTicks = mmx2PortamentoDurationTicks(deltaSemitones, event.tick);
              } else {
                // No `$0D` active: hardware $0807 switches immediately without re-keying (duration 0).
                slide.durationTicks = 0;
                ++mmx2DefaultGlides;
              }
              slide.endPitch = targetPitch;
              track.slides.push_back(slide);
            }
            ++ties;
            break;
          }

          // SUZUKI SLUR LAW: a note inside a SlurOn..SlurOff span at the previous note's key extends that
          // note instead of re-attacking (the bridge's tie rule).
          if (slurActive && !track.notes.empty() &&
              static_cast<int>(std::lround(track.notes.back().pitch - tuningSemitones)) == event.key) {
            track.notes.back().durationTicks =
                std::max(track.notes.back().durationTicks, (event.tick + dur) - track.notes.back().startTick);
            ++ties;
            break;
          }
          const bool isPercussionHit = mnemonicOf(event) == "Percussion";
          if (!isPercussionHit && driver == SourceDriver::NinSnes &&
              event.opcode >= 0x80 && event.opcode <= 0xC7) {
            lastEffectiveTranspose = event.key - (24 + (static_cast<int>(event.opcode) - 0x80));
          }
          HubNote note;
          note.startTick = evTick;
          note.durationTicks = dur;
          // THE DRIVER'S PER-NOTE PITCH CURVE (Super Metroid's `playNote`): it bends the driver's
          // note value before the pitch table, and the hub's pitch is the SOUNDING pitch, so it
          // belongs here. It applies to a drum note too - the driver's percussion note is 36 plus the
          // transposes and goes through the same `playNote` (the curve is 0 at note 36, so an
          // untransposed drum is unchanged).
          const double noteCurve =
              isRd1NinSpc ? static_cast<double>(codec::snes::ninSpcRd1NoteCurve256(event.key - 24)) / 256.0
                          : 0.0;
          note.pitch = static_cast<double>(event.key) +
                       ((isPercussionHit || driver == SourceDriver::SnesMod) ? 0.0 : tuningSemitones) +
                       noteCurve;
          // A FIXED-PITCH PERCUSSION ROW IGNORES THE NOTE KEY (MMX2's cymbal family, docs/237). The live
          // DSP PITCH stays at unity across keys 77-90; key-tracking it is what made the same cymbal sound
          // octaves apart in different songs. Play it at the row's unity root instead.
          bool fixedPitchNote = false;
          if (bank != nullptr && !isPercussionHit) {
            std::size_t fixedRow = 0;
            if (resolveBankRow(bank, trackProgram, &fixedRow) &&
                fixedRow < bank->articulations.size()) {
              const play::AkaoArticulation& fixedArt = bank->articulations[fixedRow];
              if (fixedArt.fixedPitch) {
                const play::RateTuningShift fixedShift =
                    play::rateTuningShift(static_cast<double>(fixedArt.storedRateHz));
                note.pitch = static_cast<double>(fixedArt.unityKey) + fixedShift.semitones;
                fixedPitchNote = true;
              }
            }
          }
          // THE DRIVER'S HARDWARE STRETCH CURVE ($0CE6..$0CFD in MMX2 ARAM, in 1/256-semitone units):
          //   y = note_int - 1;
          //   if y >= 52: w += (y - 52)        (+0.39 cents/semitone above y=52)
          //   elif y < 19: w -= 2 * (19 - y)   (-0.78 cents/semitone below y=19)
          //   else: zero stretch.
          if (driver == SourceDriver::CapcomSnes && !isPercussionHit) {
            note.pitch += mmx2StretchFor(event.key);
            // Non-slurred `$0D` portamento ($0807..$0838): when PortamentoTime != 0 and a prior note
            // sounded on this track at a different pitch, key on at prevTarget and glide to targetPitch.
            const double targetPitch = note.pitch;
            if (mmx2PortamentoTime > 0 && mmx2HasPrevPitch &&
                std::abs(targetPitch - mmx2CurrentPitch) > 1e-6) {
              const double deltaSemitones = std::abs(targetPitch - mmx2CurrentPitch);
              note.pitch = mmx2CurrentPitch;
              HubPitchSlide slide;
              slide.tick = evTick;
              slide.durationTicks = mmx2PortamentoDurationTicks(deltaSemitones, event.tick);
              slide.endPitch = targetPitch;
              track.slides.push_back(slide);
            }
            mmx2CurrentPitch = targetPitch;
            mmx2HasPrevPitch = true;
          }
          note.velocity = driver == SourceDriver::CapcomSnes
                              ? 1.0  // the driver has no velocity events: fixed 127
                              : (driver == SourceDriver::KonamiSnes
                                     ? 1.0  // computed below using full VOL_TABLE + chanVol + insVol
                                     : (driver == SourceDriver::SnesMod
                                            ? 1.0  // the Volume lane carries the whole tracker gain
                                            : ninSpcVelocityGain(velocityIndex, isEarlierNinSpc,
                                                                 isRd1NinSpc)));
          if (driver == SourceDriver::KonamiSnes) {
            konamiAdvanceFadeTo(evTick, /*emitSteps=*/!track.notes.empty());
            const int effVel = event.velocity > 0 ? event.velocity : 127;
            int insVol = 0;
            if (isPercussionHit && bank != nullptr) {
              std::size_t dr = 0;
              if (findPercussionRow(bank, event.key, event.key - 60, &dr) &&
                  dr < bank->articulations.size()) {
                insVol = std::clamp(127 - static_cast<int>(bank->articulations[dr].sourceVolume), 0, 127);
              }
            } else if (bank != nullptr) {
              std::size_t mr = 0;
              if (resolveBankRow(bank, trackProgram, &mr) && mr < bank->articulations.size()) {
                insVol = std::clamp(127 - static_cast<int>(bank->articulations[mr].sourceVolume), 0, 127);
              }
            }
            const double amp = konamiAmpFor(effVel, konamiChanVol, insVol);
            note.velocity = amp;
            konamiLastVel = effVel;
            konamiLastInsVol = insVol;
            konamiNoteBaseAmp = amp;
            HubControlPoint resetVol;
            resetVol.tick = evTick;
            resetVol.param = HubLevelParam::Volume;
            resetVol.value = 1.0;
            track.controls.push_back(resetVol);
            ++controlPoints;

            const bool isSlurredFromPrev = !isPercussionHit && event.raw.size() > 2 && event.raw[2] != 0;
            if (isSlurredFromPrev && !track.notes.empty()) {
              HubNote& prev = track.notes.back();
              if (prev.startTick < evTick) {
                prev.durationTicks = std::max(prev.durationTicks, evTick - prev.startTick);
              }
              note.slurred = true;
              if (konamiPortamentoSpeed > 0 && std::abs(note.pitch - prev.pitch) > 1e-6) {
                const std::int32_t slideLen =
                    std::clamp<std::int32_t>(std::max<std::int32_t>(1, dur / 2), 1, 24);
                track.slides.push_back(HubPitchSlide{evTick, slideLen, note.pitch});
              }
            }
          }
          if (velocityIndex != 15 && driver != SourceDriver::CapcomSnes) ++velocityNotes;
          if (isPercussionHit && bank != nullptr) {
            const int drumIndex = event.key - 60;
            std::size_t drumRow = 0;
            if (findPercussionRow(bank, event.key, drumIndex, &drumRow)) {
              HubProgramChange hit;
              hit.tick = event.tick;
              hit.program = static_cast<int>(drumRow & 0x7F);
              hit.instrumentId = instrumentNamespace + ":art:" + std::to_string(drumRow);
              track.programs.push_back(std::move(hit));
              if (drumRow < bank->articulations.size()) {
                if (driver == SourceDriver::CapcomSnes) {
                  upsertCapcomEnvelope(track.envelopes, event.tick, bank->articulations[drumRow],
                                       mmx2ReleaseSeconds);
                } else {
                  upsertEnvelopeLane(track.envelopes, event.tick, bank->articulations[drumRow]);
                }
              }
              drumProgramInForce = true;
              ++drumHitsRouted;
            } else {
              ++drumHitsUnrouted;
              // A SUZUKI KIT HIT WITH NO BANK ROW IS SILENT - IT NEVER SOUNDS THE TRACK'S INSTRUMENT (user report
              // 2026-11-15: "drums play as sawtooth notes"; measured 2026-11-15 on SMRPG's 103 snapshots).
              //
              // The driver's own percussion handler ($0FE9 on SMRPG, disassembled in scratch/smrpg/): it indexes
              // the zero-page kit table by the note byte (`MOV A,$09 / ASL A / ASL A / MOV X,A`), reads the entry's
              // PROGRAM (`MOV A,$6A+X`), loads THAT program (`CALL $1260`, which reads SRCN/volume/ADSR/tuning at
              // $4680/$4701/$4740/$4780), then writes the entry's pan, volume and pitch key. There is no path back to
              // the track's own instrument: the hit sounds the kit's sample or nothing at all. A kit slot whose
              // program this song never loaded has SRCN $FF in the driver's own table (measured: 717 such slots
              // across the corpus - they are STALE zero-page entries left by the previously loaded song, because the
              // loader copies the header block into slot[note] and does not clear the rest), so the driver has no
              // sample to sound. Projecting the track's melodic row there instead played that sample transposed by
              // the drum key - a pitched, buzzy tone, which is exactly the symptom this branch used to cause.
              //
              // The N-SPC path keeps its old behaviour deliberately: docs/189.25 measured its misses on ActRaiser
              // and SMW and this file has no byte-level law for that driver's miss yet, so the count (and the note)
              // stay as they were rather than silencing a family whose driver was not disassembled here.
              if (driver == SourceDriver::SuzukiSnes) {
                ++drumHitsSilent;
                ++percussionNotes;  // still a percussion note of the stream; it simply has no sample to sound
                break;              // a rest: the hit is counted and sounds nothing
              }
            }
          } else if (drumProgramInForce && trackProgram >= 0) {
            std::size_t melodicRow = 0;
            HubProgramChange restore;
            restore.tick = event.tick;
            restore.program = trackProgram;
            if (resolveBankRow(bank, trackProgram, &melodicRow)) {
              restore.instrumentId = instrumentNamespace + ":art:" + std::to_string(melodicRow);
              if (bank != nullptr && melodicRow < bank->articulations.size()) {
                if (driver == SourceDriver::CapcomSnes) {
                  upsertCapcomEnvelope(track.envelopes, event.tick, bank->articulations[melodicRow],
                                       mmx2ReleaseSeconds);
                } else if (driver == SourceDriver::KonamiSnes && konamiHasEnvState) {
                  upsertAdsrLane(track.envelopes, evTick,
                                 hubAdsrLaneForKonamiState(konamiAdsr1, konamiAdsr2,
                                                           konamiReleaseGain));
                } else {
                  upsertEnvelopeLane(track.envelopes, event.tick, bank->articulations[melodicRow]);
                }
              }
              ++drumProgramRestores;
            }
            track.programs.push_back(std::move(restore));
            drumProgramInForce = false;
          } else if (!isPercussionHit && trackProgram < 0 && track.envelopes.empty() &&
                     bank != nullptr && !bank->articulations.empty()) {
            if (driver == SourceDriver::CapcomSnes) {
              upsertCapcomEnvelope(track.envelopes, 0, bank->articulations[0], mmx2ReleaseSeconds);
            } else {
              upsertEnvelopeLane(track.envelopes, 0, bank->articulations[0]);
            }
          }
          track.notes.push_back(note);
          ++notes;
          if (isPercussionHit) ++percussionNotes;
          break;
        }
        case Category::Tie:
          lastNoteOrTieStartTick = event.tick;
          lastNoteOrTieEndTick = event.tick + std::max<std::int32_t>(0, event.deltaTime);
          ++ties;
          break;
        case Category::Rest:
          if (driver == SourceDriver::CapcomSnes) {
            const std::int32_t hwSpan = mmx2AdvanceSubStep(event.tick, event.deltaTime);
            lengthTicks = std::max(lengthTicks, evTick + hwSpan);
          }
          lastNoteOrTieStartTick = -1;
          lastNoteOrTieEndTick = -1;
          break;
        case Category::End:
          if (driver == SourceDriver::CapcomSnes) {
            // Hardware `$17` calls `$0443` (fast GAIN=$9E cut, ~2 ms) terminating any releasing voice.
            HubControlPoint muteAtEnd;
            muteAtEnd.tick = evTick;
            muteAtEnd.param = HubLevelParam::Volume;
            muteAtEnd.value = 0.0;
            track.controls.push_back(muteAtEnd);
            ++controlPoints;
            lengthTicks = std::max(lengthTicks, evTick);
          }
          lastNoteOrTieStartTick = -1;
          lastNoteOrTieEndTick = -1;
          break;
        case Category::Control: {
          const std::string_view mn = mnemonicOf(event);
          if (driver == SourceDriver::NinSnes && mn == "GlobalTranspose" && event.operandBytes >= 1) {
            lastGlobalTranspose = static_cast<int>(static_cast<std::int8_t>(event.raw[0]));
            lastEffectiveTranspose = lastGlobalTranspose + lastTrackTranspose;
            break;
          }
          if (driver == SourceDriver::NinSnes && mn == "Transpose" && event.operandBytes >= 1) {
            lastTrackTranspose = static_cast<int>(static_cast<std::int8_t>(event.raw[0]));
            lastEffectiveTranspose = lastGlobalTranspose + lastTrackTranspose;
            break;
          }
          if (mn == "SlurOn") {
            slurActive = true;
            break;
          }
          if (mn == "SlurOff") {
            slurActive = false;
            break;
          }
          if (driver == SourceDriver::SuzukiSnes && event.opcode == 0xDD && event.operandBytes >= 1) {
            suzukiDurationRate = static_cast<int>(event.raw[0]);
            break;
          }
          if (driver == SourceDriver::NinSnes && mn == "Tuning" && event.operandBytes >= 1) {
            tuningSemitones = static_cast<double>(event.raw[0]) / 256.0;
            break;
          }
          // THE MMX2 CONTROL COMMANDS (docs/237 §237.4/237.6). The editor's lanes were empty
          // because this walker only spoke N-SPC/Suzuki mnemonics; the volume lane ran through
          // the driver's own 17-point curve (the same scalar the bridge's 0xA3 operand uses),
          // pan is the biased byte's linear span, echo on/off is the reverb-send switch, and
          // tuning folds into the note pitch like the N-SPC law.
          if (driver == SourceDriver::KonamiSnes && mn == "Volume" && event.operandBytes >= 1) {
            konamiFadeActive = false;
            konamiChanVol = static_cast<double>(event.raw[0]);
            if (!track.notes.empty() && konamiNoteBaseAmp > 0.0) {
              HubControlPoint point;
              point.tick = evTick;
              point.param = HubLevelParam::Volume;
              point.value = std::clamp(
                  konamiAmpFor(konamiLastVel, konamiChanVol, konamiLastInsVol) / konamiNoteBaseAmp,
                  0.0, 1.0);
              track.controls.push_back(point);
              ++controlPoints;
            }
            break;
          }
          if (driver == SourceDriver::KonamiSnes && mn == "VolumeFade" && event.operandBytes >= 2) {
            konamiAdvanceFadeTo(evTick, /*emitSteps=*/!track.notes.empty());
            if (konamiVersion == codec::snes::KonamiSnesVersion::V5 ||
                konamiVersion == codec::snes::KonamiSnesVersion::V6) {
              const double targetVol = static_cast<double>(event.raw[0]);
              const double stepPerTick = static_cast<double>(static_cast<std::int8_t>(event.raw[1])) / 16.0;
              if (std::abs(stepPerTick) > 1e-6) {
                const int fadeTicks = std::clamp<int>(
                    static_cast<int>(std::ceil(std::abs(targetVol - konamiChanVol) / std::abs(stepPerTick))),
                    1, 512);
                konamiFadeActive = true;
                konamiFadeStartTick = evTick;
                konamiFadeEndTick = evTick + fadeTicks;
                konamiFadeStartVol = konamiChanVol;
                konamiFadeTargetVol = targetVol;
              } else {
                konamiChanVol = targetVol;
                konamiFadeActive = false;
              }
            } else {
              const int fadeTicks = std::max<int>(1, static_cast<int>(event.raw[0]));
              konamiFadeActive = true;
              konamiFadeStartTick = evTick;
              konamiFadeEndTick = evTick + fadeTicks;
              konamiFadeStartVol = konamiChanVol;
              konamiFadeTargetVol = static_cast<double>(event.raw[1]);
            }
            // Emit initial ramp point so tracks with sparse notes still reflect the fade curve.
            if (konamiFadeActive && !track.notes.empty() && konamiNoteBaseAmp > 0.0) {
              HubControlPoint pt;
              pt.tick = evTick;
              pt.param = HubLevelParam::Volume;
              pt.value = std::clamp(
                  konamiAmpFor(konamiLastVel, konamiChanVol, konamiLastInsVol) / konamiNoteBaseAmp,
                  0.0, 1.0);
              pt.fadeTicks = std::max(0, konamiFadeEndTick - evTick);
              track.controls.push_back(pt);
              ++controlPoints;
            }
            break;
          }
          if (driver == SourceDriver::KonamiSnes && mn == "Transpose" && event.operandBytes >= 1) {
            konamiLastTranspose = static_cast<int>(static_cast<std::int8_t>(event.raw[0]));
            break;
          }
          if (driver == SourceDriver::KonamiSnes && mn == "Portamento" && event.operandBytes >= 1) {
            konamiPortamentoSpeed = static_cast<int>(event.raw[0]);
            break;
          }
          if (driver == SourceDriver::KonamiSnes && mn == "Tuning" && event.operandBytes >= 1) {
            konamiSeqTuningSt = static_cast<double>(static_cast<std::int8_t>(event.raw[0])) * 4.0 / 256.0;
            tuningSemitones = konamiSeqTuningSt + konamiLoopPitchSt;
            break;
          }
          if (driver == SourceDriver::KonamiSnes && mn == "InstantTuning" && event.operandBytes >= 1) {
            int nibble = static_cast<int>(event.raw[0] & 0x0Fu);
            if (nibble > 8) nibble -= 16;
            konamiSeqTuningSt = static_cast<double>(nibble) * 4.0 / 256.0;
            tuningSemitones = konamiSeqTuningSt + konamiLoopPitchSt;
            break;
          }
          if (driver == SourceDriver::KonamiSnes && mn == "LoopPitchDelta" && event.operandBytes >= 2) {
            const std::uint16_t raw = static_cast<std::uint16_t>(event.raw[0]) |
                                      (static_cast<std::uint16_t>(event.raw[1]) << 8);
            konamiLoopPitchSt = static_cast<double>(static_cast<std::int16_t>(raw)) / 256.0;
            tuningSemitones = konamiSeqTuningSt + konamiLoopPitchSt;
            break;
          }
          if (driver == SourceDriver::KonamiSnes && mn == "AdsrGain" && event.operandBytes >= 3 &&
              konamiVersion >= codec::snes::KonamiSnesVersion::V4) {
            konamiAdsr1 = event.raw[0];
            konamiAdsr2 = event.raw[1];
            konamiReleaseGain = convertKonamiReleaseGain(event.raw[2]);
            konamiHasEnvState = true;
            upsertAdsrLane(track.envelopes, evTick,
                           hubAdsrLaneForKonamiState(konamiAdsr1, konamiAdsr2, konamiReleaseGain));
            ++envelopePoints;
            break;
          }
          if (driver == SourceDriver::KonamiSnes && mn == "Adsr1" && event.operandBytes >= 1 &&
              konamiVersion >= codec::snes::KonamiSnesVersion::V5) {
            if ((konamiAdsr1 & 0x80u) != 0u) {
              konamiAdsr1 = event.raw[0];
              konamiHasEnvState = true;
              upsertAdsrLane(track.envelopes, evTick,
                             hubAdsrLaneForKonamiState(konamiAdsr1, konamiAdsr2, konamiReleaseGain));
              ++envelopePoints;
            }
            break;
          }
          if (driver == SourceDriver::KonamiSnes && mn == "Adsr2" && event.operandBytes >= 1 &&
              konamiVersion >= codec::snes::KonamiSnesVersion::V4) {
            if ((konamiAdsr1 & 0x80u) != 0u) {
              konamiAdsr2 = event.raw[0];
              konamiHasEnvState = true;
              upsertAdsrLane(track.envelopes, evTick,
                             hubAdsrLaneForKonamiState(konamiAdsr1, konamiAdsr2, konamiReleaseGain));
              ++envelopePoints;
            }
            break;
          }
          if (driver == SourceDriver::KonamiSnes && mn == "Gain" && event.operandBytes >= 1 &&
              konamiVersion >= codec::snes::KonamiSnesVersion::V2) {
            konamiReleaseGain = convertKonamiReleaseGain(event.raw[0]);
            konamiHasEnvState = true;
            upsertAdsrLane(track.envelopes, evTick,
                           hubAdsrLaneForKonamiState(konamiAdsr1, konamiAdsr2, konamiReleaseGain));
            ++envelopePoints;
            break;
          }
          if (driver == SourceDriver::KonamiSnes && mn == "Vibrato" && event.operandBytes >= 3) {
            const int arg0 = static_cast<int>(event.raw[0]);
            const int rate = static_cast<int>(event.raw[1]);
            const int depth = static_cast<int>(event.raw[2]);
            const bool legacy = konamiVersion == codec::snes::KonamiSnesVersion::V1 ||
                                konamiVersion == codec::snes::KonamiSnesVersion::V2;
            if (depth == 0 || rate == 0) {
              HubVibrato off;
              off.tick = evTick;
              track.vibratos.push_back(off);
            } else {
              const double ppqn = score.timing.ticksPerQuarter > 0 ? score.timing.ticksPerQuarter : 48.0;
              double bpmAtEvent = 120.0;
              for (const hub::HubTempoPoint& point : preTempoMap) {
                if (point.tick <= evTick && point.bpm > 0.0) bpmAtEvent = point.bpm;
              }
              const double ticksPerSecond = bpmAtEvent / 60.0 * ppqn;
              HubVibrato vib;
              vib.tick = evTick;
              vib.fadeTicks = 0;
              if (legacy) {
                const double tSafe = std::max<double>(konamiTempoByteAt(evTick), 1.0);
                const int step = rate;
                const double rateHz = (250.0 / 65536.0) * step * tSafe;
                const double peakCents =
                    (depth < 0x80) ? (depth * 100.0 / 32.0) : (depth * 100.0 / 8.0);
                vib.delayTicks = arg0;
                vib.rateHz = std::clamp(rateHz, 0.1, 80.0);
                vib.depthCents = 2.0 * peakCents;
                vib.shape = 1;  // triangle wave ($13C5..$13F1)
              } else {
                const int delay = (arg0 >= 0xC8) ? 0 : arg0;
                const int step = (rate == 0xFF) ? 16 : (rate >= 0x80) ? 8 : (rate >= 0x40) ? 4 : (rate >= 0x20) ? 2 : 1;
                const double delaySec = (delay + 1.0) / 250.0;
                const double rateHz = (250.0 / 16384.0) * rate * step;
                const double peakCents =
                    (depth < 0x80) ? (depth * 100.0 / 128.0) : ((depth - 126.0) * 50.0);
                vib.delayTicks = std::max(0, static_cast<int>(std::llround(delaySec * ticksPerSecond)));
                vib.rateHz = std::clamp(rateHz, 0.1, 40.0);
                vib.depthCents = 2.0 * peakCents;
                vib.shape = 0;
              }
              track.vibratos.push_back(vib);
              ++projectedVibratoPoints;
            }
            break;
          }
          if (driver == SourceDriver::KonamiSnes && mn == "VibratoFade") {
            if (event.operandBytes >= 1 && !track.vibratos.empty() &&
                track.vibratos.back().depthCents > 0.0) {
              const int fadeTicks = static_cast<int>(event.raw[0]);
              if (track.vibratos.back().tick == evTick) {
                track.vibratos.back().fadeTicks = fadeTicks;
              } else {
                HubVibrato updated = track.vibratos.back();
                updated.tick = evTick;
                updated.fadeTicks = fadeTicks;
                track.vibratos.push_back(updated);
              }
            }
            break;
          }
          if (driver == SourceDriver::KonamiSnes && mn == "PitchSlide" && event.operandBytes >= 3) {
            const std::int32_t delay = static_cast<std::int32_t>(event.raw[0]);
            const std::int32_t len = static_cast<std::int32_t>(event.raw[1]);
            const int targetNote = static_cast<int>(event.raw[2] & 0x7Fu);
            if (len > 0) {
              const std::int32_t slideBaseTick =
                  (lastNoteOrTieStartTick >= 0 && evTick == lastNoteOrTieEndTick)
                      ? lastNoteOrTieStartTick
                      : evTick;
              const double targetPitch =
                  static_cast<double>(targetNote + konamiLastTranspose) + tuningSemitones;
              track.slides.push_back(HubPitchSlide{slideBaseTick + delay, len, targetPitch});
            }
            break;
          }
          if (driver == SourceDriver::KonamiSnes && mn == "PitchEnvelope" && event.operandBytes >= 3) {
            const std::int32_t delay = static_cast<std::int32_t>(event.raw[0]);
            const std::int32_t len = static_cast<std::int32_t>(event.raw[1]);
            if (len > 0) {
              const std::int32_t slideBaseTick =
                  (lastNoteOrTieStartTick >= 0 && evTick == lastNoteOrTieEndTick)
                      ? lastNoteOrTieStartTick
                      : evTick;
              const double basePitch = !track.notes.empty() ? track.notes.back().pitch : 60.0;
              const double offsetSt = -static_cast<double>(static_cast<std::int8_t>(event.raw[2]));
              if (std::abs(offsetSt) > 1e-6) {
                track.slides.push_back(HubPitchSlide{slideBaseTick + delay, len, basePitch + offsetSt});
              }
            }
            break;
          }
          if (driver == SourceDriver::KonamiSnes && mn == "Pan" && event.operandBytes >= 1) {
            const auto ver = sequence.konamiVersion != 0
                                 ? static_cast<codec::snes::KonamiSnesVersion>(sequence.konamiVersion)
                                 : codec::snes::KonamiSnesVersion::V1;
            const std::uint8_t midiPan = codec::snes::konamiSnesMidiPan(ver, event.raw[0]);
            HubControlPoint point;
            point.tick = evTick;
            point.param = HubLevelParam::Pan;
            point.value = std::clamp((static_cast<double>(midiPan) - 63.5) / 63.5, -1.0, 1.0);
            track.controls.push_back(point);
            ++controlPoints;
            break;
          }
          if (driver == SourceDriver::KonamiSnes && mn == "ProgramChangeVol" &&
              event.operandBytes >= 2) {
            konamiFadeActive = false;
            konamiChanVol = static_cast<double>(event.raw[0]);
            if (!track.notes.empty() && konamiNoteBaseAmp > 0.0) {
              HubControlPoint point;
              point.tick = evTick;
              point.param = HubLevelParam::Volume;
              point.value = std::clamp(
                  konamiAmpFor(konamiLastVel, konamiChanVol, konamiLastInsVol) / konamiNoteBaseAmp,
                  0.0, 1.0);
              track.controls.push_back(point);
              ++controlPoints;
            }
            const int prog = event.raw[1];
            trackProgram = prog;
            drumProgramInForce = false;
            HubProgramChange pc;
            pc.tick = evTick;
            pc.program = prog;
            std::size_t row = 0;
            const bool rowResolved = resolveBankRow(bank, prog, &row);
            if (rowResolved) {
              pc.instrumentId = instrumentNamespace + ":art:" + std::to_string(row);
              ++resolvedPrograms;
            } else {
              ++unresolvedPrograms;
            }
            track.programs.push_back(std::move(pc));
            ++programChanges;
            if (rowResolved && row < bank->articulations.size()) {
              const auto& art = bank->articulations[row];
              konamiAdsr1 = art.driverGain != 0 ? 0x00u : (art.driverAdsr1 != 0 ? art.driverAdsr1 : 0x8Fu);
              konamiAdsr2 = art.driverGain != 0 ? art.driverGain : art.driverAdsr2;
              konamiReleaseGain = 0u;
              konamiHasEnvState = true;
              upsertAdsrLane(track.envelopes, evTick,
                             hubAdsrLaneForKonamiState(konamiAdsr1, konamiAdsr2, konamiReleaseGain));
              ++envelopePoints;
            }
            break;
          }
          if (driver == SourceDriver::KonamiSnes && mn == "Echo" && event.operandBytes >= 1) {
            HubControlPoint point;
            point.tick = evTick;
            point.param = HubLevelParam::ReverbSend;
            point.value = (event.raw[0] != 0) ? 1.0 : 0.0;
            track.controls.push_back(point);
            ++controlPoints;
            break;
          }
          if (driver == SourceDriver::SnesMod) {
            if (mn == "Volume" && event.operandBytes >= 1) {
              // The decoder already multiplied the driver's whole V*CV*SV*GV*VEV*FADE chain into the
              // 7-bit GAIN value, so this is the full track level (velocity is fixed at 1.0).
              HubControlPoint point;
              point.tick = evTick;
              point.param = HubLevelParam::Volume;
              point.value = std::clamp(static_cast<double>(event.raw[0]) / 127.0, 0.0, 1.0);
              track.controls.push_back(point);
              ++controlPoints;
              break;
            }
            if (mn == "Pan" && event.operandBytes >= 1) {
              HubControlPoint point;
              point.tick = evTick;
              point.param = HubLevelParam::Pan;
              point.value =
                  std::clamp(static_cast<double>(event.raw[0]) / 127.0 * 2.0 - 1.0, -1.0, 1.0);
              track.controls.push_back(point);
              ++controlPoints;
              break;
            }
            if (mn == "Tuning" && event.operandBytes >= 2) {
              const int tuning64 = static_cast<std::int16_t>(event.raw[0] | (event.raw[1] << 8));
              tuningSemitones = static_cast<double>(tuning64) / 64.0;
              snesModTuningPoints.emplace_back(event.tick, tuningSemitones);
              break;
            }
            if (mn == "Adsr1" && event.operandBytes >= 1) {
              snesModAdsr1 = event.raw[0];
              snesModAdsrActive = (snesModAdsr1 & 0x80u) != 0u;
              if (snesModAdsrActive) {
                upsertAdsrLane(track.envelopes, evTick,
                               hub::envelopeLaneFromSdspRegisters(snesModAdsr1, snesModAdsr2));
                ++envelopePoints;
              }
              break;
            }
            if (mn == "Adsr2" && event.operandBytes >= 1) {
              snesModAdsr2 = event.raw[0];
              if (snesModAdsrActive) {
                upsertAdsrLane(track.envelopes, evTick,
                               hub::envelopeLaneFromSdspRegisters(snesModAdsr1, snesModAdsr2));
                ++envelopePoints;
              }
              break;
            }
            if (mn == "AdsrOff") {
              snesModAdsrActive = false;
              std::size_t row = 0;
              if (trackProgram >= 0 && resolveBankRow(bank, trackProgram, &row) &&
                  row < bank->articulations.size()) {
                upsertEnvelopeLane(track.envelopes, evTick, bank->articulations[row]);
              }
              break;
            }
            if ((mn == "EchoOn" || mn == "EchoOff") && event.operandBytes >= 1) {
              HubControlPoint point;
              point.tick = evTick;
              point.param = HubLevelParam::ReverbSend;
              point.value = event.raw[0] != 0 ? 1.0 : 0.0;
              track.controls.push_back(point);
              ++controlPoints;
              break;
            }
            if (mn == "EchoRouting" && event.operandBytes >= 1) {
              snesModEchoRuntime.routingMask = event.raw[0];
              break;
            }
            if (mn == "EchoEnable" && event.operandBytes >= 1) {
              snesModEchoRuntime.enabled = event.raw[0] != 0;
              break;
            }
            if (mn == "EchoVolume" && event.operandBytes >= 2) {
              const std::int8_t left = static_cast<std::int8_t>(event.raw[0]);
              const std::int8_t right = static_cast<std::int8_t>(event.raw[1]);
              snesModEchoRuntime.volumeLeft = left;
              snesModEchoRuntime.volumeRight = right;
              snesModEchoRuntime.volumeSplit = left != right;
              snesModEchoRuntime.volume = static_cast<std::uint8_t>(std::min<int>(
                  127, std::max(std::abs(static_cast<int>(left)), std::abs(static_cast<int>(right)))));
              snesModEchoVolumePoints.push_back(
                  HubEchoVolumePoint{evTick, static_cast<double>(snesModEchoRuntime.volume) / 127.0});
              break;
            }
            if (mn == "EchoFeedback" && event.operandBytes >= 1) {
              snesModEchoRuntime.feedback = event.raw[0];
              break;
            }
            if (mn == "EchoDelay" && event.operandBytes >= 1) {
              snesModEchoRuntime.delay = event.raw[0] & 0x0Fu;
              break;
            }
          }
          if (driver == SourceDriver::CapcomSnes && mn == "Volume" && event.operandBytes >= 1) {
            HubControlPoint point;
            point.tick = evTick;
            point.param = HubLevelParam::Volume;
            point.value = std::clamp(akseq::codec::snes::mmx2VolumeScalarFor(event.raw[0]) / 255.0, 0.0, 1.0);
            track.controls.push_back(point);
            ++controlPoints;
            break;
          }
          if (driver == SourceDriver::CapcomSnes && mn == "MasterVolume" &&
              event.operandBytes >= 1) {
            HubControlPoint point;
            point.tick = evTick;
            point.param = HubLevelParam::Expression;
            point.value = std::clamp(akseq::codec::snes::mmx2VolumeScalarFor(event.raw[0]) / 255.0, 0.0, 1.0);
            track.controls.push_back(point);
            ++controlPoints;
            break;
          }
          if (driver == SourceDriver::CapcomSnes && mn == "Pan" && event.operandBytes >= 1) {
            // THE DRIVER'S PAN LAW ($0A65): biased = operand + $80 ($00..$FF, $80 = centre,
            // hard left at biased $00, hard right at biased $FF). The operand is UNBIASED,
            // so the hub pan is operand/127.5 — the old (operand-128)/127 mirrored it, the
            // user's "panning seems to be opposite of what it should be".
            HubControlPoint point;
            point.tick = evTick;
            point.param = HubLevelParam::Pan;
            point.value =
                std::clamp(static_cast<double>(static_cast<std::int8_t>(event.raw[0])) / 127.5,
                           -1.0, 1.0);
            track.controls.push_back(point);
            ++controlPoints;
            break;
          }
          if (driver == SourceDriver::CapcomSnes && mn == "EchoOnOff" &&
              event.operandBytes >= 1) {
            HubControlPoint point;
            point.tick = evTick;
            point.param = HubLevelParam::ReverbSend;
            point.value = (event.raw[0] & 1) != 0 ? 1.0 : 0.0;
            track.controls.push_back(point);
            ++controlPoints;
            break;
          }
          if (driver == SourceDriver::CapcomSnes && mn == "PortamentoTime" &&
              event.operandBytes >= 1) {
            // `$0D`: the glide rate the slur/legato slide is measured from (2*time per tick in
            // 1/256-semitone units; the driver tick is the hub tick at 48 PPQN).
            mmx2PortamentoTime = static_cast<int>(event.raw[0]);
            break;
          }
          if (driver == SourceDriver::CapcomSnes && mn == "Tuning" && event.operandBytes >= 1) {
            tuningSemitones = static_cast<double>(static_cast<std::int8_t>(event.raw[0])) / 256.0;
            break;
          }
          if (driver == SourceDriver::CapcomSnes && mn == "Lfo" && event.operandBytes >= 2) {
            const int lfoType = event.raw[0];
            const int lfoAmount = event.raw[1];
            if (lfoType == 2) {
              // Main loop `$030F: ADC $B0, #$80` alternates sequencer/LFO updates every 8 ms Timer-0 tick -> 62.5 Hz (1024 phase units = 16.384s).
              mmx2LfoRateHz = static_cast<double>(lfoAmount) * (1000.0 / 16384.0);
            } else if (lfoType == 0) {
              mmx2VibratoDepth127 = static_cast<double>(std::min(lfoAmount, 127));
            } else if (lfoType == 1) {
              mmx2TremoloDepth127 = static_cast<double>(std::min(lfoAmount, 127));
            } else if (lfoType == 3) {
              // Type 3 bit 0 == 0 clears reset-on-note ($0100+X bit 4) -> free-running across notes.
              mmx2LfoFreeRunning = ((lfoAmount & 1) == 0);
            } else {
              break;
            }
            HubVibrato vib;
            vib.tick = evTick;
            vib.rateHz = mmx2LfoRateHz;
            // Hardware `$0CB1..$0CE0` triangle wave: +/- (255/256) * (24 * depth / 256) semitones; engine uses depthCents * 0.5.
            vib.depthCents = mmx2VibratoDepth127 * (255.0 / 256.0) * (4800.0 / 256.0);
            vib.shape = 1;  // triangle wave ($0CBC..$0CC0)
            vib.freeRunning = mmx2LfoFreeRunning;
            track.vibratos.push_back(vib);
            ++projectedVibratoPoints;
            if (lfoType == 1 || lfoType == 2 || lfoType == 3) {
              // TREMOLO DEPTH FROM THE DRIVER'S VOLUME CURVE (VGMTrans calculateTremoloScalarAtTroughV2).
              // Peak is nominal (250/255) and the trough attenuates by depthDb.
              const int depth = static_cast<int>(mmx2TremoloDepth127);
              double depthDb = 0.0;
              if (depth >= 127) {
                depthDb = 48.4;
              } else if (depth > 0) {
                static constexpr int kVolTable[17] = {0x00, 0x0C, 0x19, 0x26, 0x33, 0x40, 0x4C, 0x59,
                                                      0x66, 0x73, 0x80, 0x8C, 0x99, 0xB3, 0xCC, 0xE6, 0xFF};
                const int inverse = 0x7E81 - depth * 255;
                const int scaled = inverse >> 3;
                const int idx = scaled >> 8;
                const int frac = scaled & 0xFF;
                const int trough =
                    idx >= 16 ? 0xFF
                              : kVolTable[idx] + ((kVolTable[idx + 1] - kVolTable[idx]) * frac >> 8);
                if (trough > 0) {
                  depthDb = std::clamp(20.0 * std::log10(250.0 / trough), 0.0, 48.4);
                } else {
                  depthDb = 48.4;
                }
              }
              HubTremolo trem;
              trem.tick = evTick;
              trem.rateHz = mmx2LfoRateHz * 2.0;  // VGMTrans kTremoloBaseHz = 2 * kLfoStepHz
              trem.depthDb = depthDb;
              trem.shape = 1;  // hardware $0BC8 triangle starting at 0 dB peak -> trough -> 0 dB
              trem.freeRunning = mmx2LfoFreeRunning;
              track.tremolos.push_back(trem);
            }
            break;
          }
          if (driver == SourceDriver::CapcomSnes && mn == "ReleaseRate" && event.operandBytes >= 1) {
            const unsigned rate = static_cast<unsigned>(event.raw[0] & 0x1F);
            const double releaseSeconds = chip::snes::gainDecayToSilenceMs(rate) / 1000.0;
            if (bank != nullptr && std::isfinite(releaseSeconds)) {
              mmx2ReleaseSeconds = releaseSeconds;
              std::size_t releaseRow = 0;
              if (resolveBankRow(bank, trackProgram, &releaseRow) &&
                  releaseRow < bank->articulations.size()) {
                upsertReleaseLane(track.envelopes, event.tick, bank->articulations[releaseRow],
                                  releaseSeconds);
              }
            }
            break;
          }
          if (driver == SourceDriver::SuzukiSnes && event.opcode == 0xCF && event.operandBytes >= 1) {
            tuningSemitones = static_cast<double>(static_cast<std::int8_t>(event.raw[0])) / 16.0;
            break;
          }
          if (mn == "VibratoOn" && event.operandBytes >= 3) {
            const int delay = static_cast<int>(event.raw[0]);
            const int rate = static_cast<int>(event.raw[1]);
            const int depth = static_cast<int>(event.raw[2]);
            if (rate > 0 && depth > 0) {
              HubVibrato vib;
              vib.tick = event.tick;
              vib.delayTicks = delay;
              // THE MEASURED N-SPC LFO LAW (docs/132 §9.8.6, three headless Mesen captures):
              //   * the 8-bit phase accumulator adds `rate` per DRIVER TICK, so f = rate * ticks/s / 256. The driver
              //     tick rate is the song's own tempo (ticks/s = bpm/60 * PPQN), not a constant: the previous
              //     `rate * 0.15` assumed 38.4 ticks/s and played ActRaiser "04 Fillmoa"'s `$E3 20 30 100` at
              //     4.50 Hz where the hardware measures 5.464 (the song runs 58.59 BPM at 48 PPQN = 46.9 ticks/s).
              //   * the offset is ±(depth*index)>>8 driver pitch-word units, 256 units = 1 semitone, so the
              //     PEAK-TO-PEAK is 0.778 x depth cents (constant across octaves). This line used to publish
              //     depth/64 semitones x 200 = 3.125 x depth p-p - four times the hardware: ActRaiser's depth 100
              //     came out 312.5 cents p-p against the measured 75.6, which is the user's "ActRaiser 1 and some
              //     other N-SPC songs' vibrato are far too deep". `HubVibrato::depthCents` is peak-to-peak and the
              //     engine swings ±depthCents/2, so the measured law goes in as stated.
              const double ppqn = score.timing.ticksPerQuarter > 0 ? score.timing.ticksPerQuarter : 48.0;
              double bpmAtEvent = 0.0;
              for (const hub::HubTempoPoint& point : preTempoMap) {
                if (point.tick <= event.tick && point.bpm > 0.0) bpmAtEvent = point.bpm;
              }
              const double ticksPerSecond = bpmAtEvent > 0.0 ? bpmAtEvent / 60.0 * ppqn : 0.0;
              // N-SPC 8-bit phase accumulator wraps mod 256: rate > $80 aliases to (256 - rate).
              const int effRate = (rate <= 0x80) ? rate : (256 - rate);
              vib.rateHz = std::clamp(ticksPerSecond > 0.0 ? static_cast<double>(effRate) * ticksPerSecond / 256.0
                                                           : static_cast<double>(effRate) * 0.15,
                                      0.05, 20.0);
              const double depthSemitones = (depth >= 0xF1)
                                                ? static_cast<double>(depth & 0x0F)
                                                : static_cast<double>(depth) / 64.0;
              // Hardware $0FA0 compares `depth >= $F1` for whole-semitone nibble mode; $F0 is fractional.
              vib.depthCents = (depth >= 0xF1) ? depthSemitones * 200.0 : kNinSpcVibratoPeakToPeakPerDepth * depth;
              track.vibratos.push_back(vib);
              ++projectedVibratoPoints;
            } else {
              HubVibrato off;
              off.tick = event.tick;
              track.vibratos.push_back(off);
            }
            break;
          }
          if (mn == "VibratoOff") {
            HubVibrato off;
            off.tick = event.tick;
            track.vibratos.push_back(off);
            break;
          }
          const auto resolveBasePitchAt = [&](std::int32_t atTick) -> double {
            if (!track.notes.empty() &&
                track.notes.back().startTick + track.notes.back().durationTicks > event.tick) {
              return track.notes.back().pitch;
            }
            for (std::size_t nextIdx = eventIndex + 1; nextIdx < source.events.size(); ++nextIdx) {
              if (source.events[nextIdx].tick > atTick) break;
              if (source.events[nextIdx].category == Category::Note && source.events[nextIdx].key >= 0) {
                return static_cast<double>(source.events[nextIdx].key) + tuningSemitones;
              }
            }
            if (!track.notes.empty()) return track.notes.back().pitch;
            return 60.0;
          };
          if (driver == SourceDriver::NinSnes && mn == "PitchSlide" && event.operandBytes >= 3) {
            const std::int32_t delay = static_cast<std::int32_t>(event.raw[0]);
            const std::int32_t len = std::max<std::int32_t>(1, static_cast<std::int32_t>(event.raw[1]));
            // N-SPC `$F9`/`$DD` (PitchSlide) HARDWARE LAW:
            //   1. Readahead timing (SMK ARAM $0DB7: MOV A,[$30+X]; CMP A,#$F9; ActRaiser 1 Opening 0x174E:
            //      `30 7F AE F9 1E 12 BA 60 BA`): the driver peeks `$F9` immediately after keying the Note/Tie,
            //      so the bend starts at `noteOrTieStartTick + delay`, NOT `noteEndTick + delay`. If the stream
            //      landed PitchSlide after the Note/Tie's deltaTime, anchor it back to `lastNoteOrTieStartTick`.
            //   2. Note scale + transpose (ninspc_spc.cpp:727; SMK ARAM $0DCD-$0DD5: ADC A,$50; ADC A,$02F0+X):
            //      operand 2 is an N-SPC note byte ($80 = MIDI 24), NOT MIDI 0, and carries the same global +
            //      track transpose as the preceding Note (`lastEffectiveTranspose`).
            const std::int32_t slideBaseTick =
                (lastNoteOrTieStartTick >= 0 && event.tick == lastNoteOrTieEndTick)
                    ? lastNoteOrTieStartTick
                    : event.tick;
            const double basePitch =
                (!track.notes.empty() && track.notes.back().startTick <= slideBaseTick &&
                 (track.notes.back().startTick + track.notes.back().durationTicks > slideBaseTick ||
                  track.notes.back().startTick == lastNoteOrTieStartTick))
                    ? track.notes.back().pitch
                    : resolveBasePitchAt(slideBaseTick + delay);
            const int targetKey =
                event.key >= 0
                    ? event.key
                    : std::clamp(24 + (static_cast<int>(event.raw[2]) - 0x80) + lastEffectiveTranspose, 0,
                                 191);
            const double targetPitch = static_cast<double>(targetKey) + tuningSemitones;
            if (std::abs(targetPitch - basePitch) > 1e-6) {
              track.slides.push_back(HubPitchSlide{slideBaseTick + delay, len, targetPitch});
            }
            break;
          }
          if (driver == SourceDriver::NinSnes && mn == "PitchEnvelopeTo" && event.operandBytes >= 3) {
            const std::int32_t delay = static_cast<std::int32_t>(event.raw[0]);
            const std::int32_t len = std::max<std::int32_t>(1, static_cast<std::int32_t>(event.raw[1]));
            const double delta = static_cast<double>(static_cast<std::int8_t>(event.raw[2]));
            if (std::abs(delta) > 1e-6) {
              const double basePitch = resolveBasePitchAt(event.tick + delay);
              track.slides.push_back(HubPitchSlide{event.tick + delay, len, basePitch + delta});
            }
            break;
          }
          if (driver == SourceDriver::SuzukiSnes && mn == "PitchSlide" && event.operandBytes >= 2) {
            const std::int32_t len = std::max<std::int32_t>(1, static_cast<std::int32_t>(event.raw[0]));
            const double delta = static_cast<double>(static_cast<std::int8_t>(event.raw[1]));
            if (std::abs(delta) > 1e-6) {
              const double basePitch = resolveBasePitchAt(event.tick);
              track.slides.push_back(HubPitchSlide{event.tick, len, basePitch + delta});
            }
            break;
          }
          const bool isProgramChange = mn == "ProgramChange" || mn == "ProgChange";
          if (isProgramChange && event.operandBytes >= 1) {
            HubProgramChange change;
            change.tick = event.tick;
            change.program = event.raw[0];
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
            if (rowResolved && row < bank->articulations.size()) {
              if (driver == SourceDriver::CapcomSnes) {
                upsertCapcomEnvelope(track.envelopes, event.tick, bank->articulations[row], mmx2ReleaseSeconds);
              } else if (driver == SourceDriver::KonamiSnes) {
                const auto& art = bank->articulations[row];
                konamiAdsr1 = art.driverGain != 0 ? 0x00u : (art.driverAdsr1 != 0 ? art.driverAdsr1 : 0x8Fu);
                konamiAdsr2 = art.driverGain != 0 ? art.driverGain : art.driverAdsr2;
                konamiReleaseGain = 0u;
                konamiHasEnvState = true;
                upsertAdsrLane(track.envelopes, evTick,
                               hubAdsrLaneForKonamiState(konamiAdsr1, konamiAdsr2, konamiReleaseGain));
              } else if (driver == SourceDriver::SnesMod) {
                if (snesModAdsrActive) {
                  upsertAdsrLane(track.envelopes, evTick,
                                 hub::envelopeLaneFromSdspRegisters(snesModAdsr1, snesModAdsr2));
                } else {
                  upsertEnvelopeLane(track.envelopes, event.tick, bank->articulations[row]);
                }
              } else {
                upsertEnvelopeLane(track.envelopes, event.tick, bank->articulations[row]);
              }
              ++envelopePoints;
            }
          }
          break;
        }
        case Category::Tempo: {
          const std::string_view mnemonic = mnemonicOf(event);
          if (mnemonic == "Tempo") {
            if (driver == SourceDriver::KonamiSnes && event.operandBytes >= 1) {
              konamiTempoByte = event.raw[0];
            }
            const double bpm = tempoBpmFor(sequence, event);
            if (bpm > 0.0) {
              score.timing.tempoMap.push_back(HubTempoPoint{event.tick, bpm});
              ++tempoPoints;
            }
          } else if (mnemonic == "TempoFade" || mnemonic == "TempoRel") {
            const double targetBpm = tempoFadeTargetBpmFor(sequence, event);
            if (targetBpm > 0.0) {
              const int fadeTicks =
                  (mnemonic == "TempoFade" && event.operandBytes >= 2) ? static_cast<int>(event.raw[0]) : 0;
              double startBpm = 0.0;
              for (auto it = score.timing.tempoMap.rbegin(); it != score.timing.tempoMap.rend(); ++it) {
                if (it->tick <= event.tick && it->bpm > 0.0) {
                  startBpm = it->bpm;
                  break;
                }
              }
              if (fadeTicks > 0 && startBpm > 0.0 && sequence.driver == SourceDriver::NinSnes) {
                const int steps = std::min(fadeTicks, 8);
                for (int step = 1; step <= steps; ++step) {
                  const std::int32_t stepTick =
                      event.tick + (fadeTicks * step) / steps;
                  const double frac = static_cast<double>(step) / static_cast<double>(steps);
                  const double stepBpm = startBpm + (targetBpm - startBpm) * frac;
                  score.timing.tempoMap.push_back(HubTempoPoint{stepTick, stepBpm});
                  ++tempoPoints;
                }
              } else {
                score.timing.tempoMap.push_back(HubTempoPoint{event.tick, targetBpm});
                ++tempoPoints;
              }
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
        driver == SourceDriver::SnesMod
            ? std::vector<edit::EffectLane>{}
            : edit::effectLanes(sequence, static_cast<std::uint8_t>(trackIndex));
    for (const edit::EffectLane& lane : lanes) {
      switch (lane.kind) {
        case edit::EffectKind::Volume:
          if (driver == SourceDriver::NinSnes || driver == SourceDriver::KonamiSnes) {
            // NinSnes separates track Volume from global MasterVolume; KonamiSnes computes exact
            // VOL_TABLE[(vel*chanVol)>>8 - insVol] directly from source.events above.
            break;
          }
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
          if (driver == SourceDriver::KonamiSnes) break;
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
          if (driver == SourceDriver::KonamiSnes) break;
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
    if (driver == SourceDriver::NinSnes) {
      std::vector<NinSpcRawRampCmd> trackVolCmds;
      std::size_t volOrder = 0;
      for (const codec::akao::Event& event : source.events) {
        if (event.category != Category::Control) continue;
        const std::string_view mn = mnemonicOf(event);
        if (mn == "Volume" && event.operandBytes >= 1) {
          trackVolCmds.push_back(NinSpcRawRampCmd{event.tick, volOrder++, false, 0,
                                                  static_cast<double>(event.raw[0]) / 255.0});
        } else if (mn == "VolumeFade" && event.operandBytes >= 2) {
          trackVolCmds.push_back(NinSpcRawRampCmd{event.tick, volOrder++, true,
                                                  static_cast<std::int32_t>(event.raw[0]),
                                                  static_cast<double>(event.raw[1]) / 255.0});
        }
      }
      if (!trackVolCmds.empty()) {
        std::vector<GlobalMasterVolPoint> trackVolPoints;
        resolveNinSpcRamp(trackVolCmds, 1.0, &trackVolPoints);
        for (const GlobalMasterVolPoint& vp : trackVolPoints) {
          HubControlPoint control;
          control.tick = vp.tick;
          control.param = HubLevelParam::Volume;
          control.value = std::clamp(vp.value, 0.0, 1.0);
          control.fadeTicks = vp.fadeTicks;
          track.controls.push_back(control);
          ++controlPoints;
        }
      }
      for (const GlobalMasterVolPoint& mv : globalMasterVolume) {
        HubControlPoint control;
        control.tick = mv.tick;
        control.param = HubLevelParam::Expression;
        control.value = std::clamp(mv.value, 0.0, 1.0);
        control.fadeTicks = mv.fadeTicks;
        track.controls.push_back(control);
        ++controlPoints;
      }
    }
    // SNESMOD's per-tick tuning becomes the hub's pitch lane.  A one-tick ramp per point reproduces
    // the driver's step (each tick is ~16.7 ms); the engine resets the delta at every new note and
    // ramps to the next point, so vibrato, arpeggio and slides sound as the driver wrote them.
    if (driver == SourceDriver::SnesMod && !snesModTuningPoints.empty()) {
      std::stable_sort(snesModTuningPoints.begin(), snesModTuningPoints.end(),
                       [](const auto& a, const auto& b) { return a.first < b.first; });
      for (const auto& point : snesModTuningPoints) {
        const HubNote* active = nullptr;
        for (const HubNote& note : track.notes) {
          if (note.startTick > point.first) break;
          active = &note;
        }
        if (active == nullptr) continue;
        HubPitchSlide slide;
        slide.tick = point.first;
        slide.durationTicks = 1;
        slide.endPitch = active->pitch + point.second;
        track.slides.push_back(slide);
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
  // THE MODEL'S HEAD TEMPO (docs/189 189.24): `headTempoPeriod` carries either a boot/initial fallback
  // (used only when the stream has no tick-0 tempo, e.g. Super Metroid's $20 default) or an authoritative
  // override (`headTempoOverridesStream = true`, e.g. Quintet ActRaiser SFX whose `$E7` is SFX-gated).
  if (sequence.headTempoPeriod.has_value() && *sequence.headTempoPeriod > 0) {
    constexpr double kFreqV1 = 0x43D1;
    constexpr double kClockPer8 = 33868800.0 / 8.0;
    const std::int32_t ppqn = sequence.ppqn > 0 ? sequence.ppqn : 48;
    const double bpm = static_cast<double>(*sequence.headTempoPeriod) * 60.0 /
                       (static_cast<double>(ppqn) * 65536.0 * (kFreqV1 / kClockPer8));
    if (bpm > 0.0) {
      bool hasTickZero = false;
      for (HubTempoPoint& point : score.timing.tempoMap) {
        if (point.tick == 0) {
          if (sequence.headTempoOverridesStream) {
            point.bpm = bpm;
          }
          hasTickZero = true;
        }
      }
      if (!hasTickZero) {
        score.timing.tempoMap.push_back(HubTempoPoint{0, bpm});
        ++tempoPoints;
        // Re-sort after inserting tick 0 so streams whose first tempo lands after tick 0 stay monotonic.
        std::stable_sort(score.timing.tempoMap.begin(), score.timing.tempoMap.end(),
                         [](const HubTempoPoint& a, const HubTempoPoint& b) { return a.tick < b.tick; });
      } else if (sequence.headTempoOverridesStream) {
        ++tempoPoints;
      }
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
  const codec::akao::SnesEchoState& echoState =
      driver == SourceDriver::SnesMod ? snesModEchoRuntime : sequence.snesEcho;
  if (echoState.present) {
    HubEchoState echo;
    echo.enabled = echoState.enabled;
    echo.delayUnits16Ms = echoState.delay;
    echo.feedbackSigned = static_cast<int>(static_cast<std::int8_t>(echoState.feedback));
    // THE EVOL LEVEL IS A SIGNED REGISTER (echo_units.h): a raw `/127` published SD3's -36 as 1.732 and the engine
    // clamped it to full-scale wet. The magnitude is the hub's carrier; a negative register's wet-phase inversion
    // is counted and named below rather than lost silently.
    echo.volume = hubEchoVolumeFromEvol(echoState.volume);
    if (echoState.volumeSplit) {
      echo.volumeSplit = true;
      echo.volumeLeft = std::clamp(static_cast<double>(echoState.volumeLeft) / 127.0, -1.0, 1.0);
      echo.volumeRight = std::clamp(static_cast<double>(echoState.volumeRight) / 127.0, -1.0, 1.0);
    }
    if (hubEchoVolumeInverted(echoState.volume)) ++invertedEchoVolumes;
    for (std::size_t i = 0; i < echo.fir.size(); ++i) {
      echo.fir[i] = static_cast<int>(static_cast<std::int8_t>(echoState.fir[i]));
    }
    echo.routingMask = echoState.routingMask;
    echo.source = echoState.source;
    if (driver == SourceDriver::SnesMod) {
      std::stable_sort(snesModEchoVolumePoints.begin(), snesModEchoVolumePoints.end(),
                       [](const HubEchoVolumePoint& a, const HubEchoVolumePoint& b) {
                         return a.tick < b.tick;
                       });
      echo.volumePoints = snesModEchoVolumePoints;
    }
    if (!echo.enabled || echo.volume <= 0.0) {
      for (const Track& source : sequence.tracks) {
        for (const codec::akao::Event& event : source.events) {
          if (event.category != Category::Control) continue;
          const std::string_view mn = mnemonicOf(event);
          if (mn == "EchoOn") {
            echo.enabled = true;
            if (driver == SourceDriver::NinSnes && event.operandBytes >= 3) {
              if (event.raw[0] != 0) echo.routingMask = event.raw[0];
              const int maxEvol = std::max(std::abs(static_cast<int>(static_cast<std::int8_t>(event.raw[1]))),
                                           std::abs(static_cast<int>(static_cast<std::int8_t>(event.raw[2]))));
              if (echo.volume <= 0.0 && maxEvol > 0) {
                echo.volume = std::clamp(static_cast<double>(maxEvol) / 127.0, 0.0, 1.0);
              }
            }
          } else if (mn == "EchoVolumeFade" && driver == SourceDriver::NinSnes && event.operandBytes >= 3) {
            echo.enabled = true;
            const int maxEvol = std::max(std::abs(static_cast<int>(static_cast<std::int8_t>(event.raw[1]))),
                                         std::abs(static_cast<int>(static_cast<std::int8_t>(event.raw[2]))));
            if (echo.volume <= 0.0 && maxEvol > 0) {
              echo.volume = std::clamp(static_cast<double>(maxEvol) / 127.0, 0.0, 1.0);
            }
          } else if (mn == "EchoParam" && driver == SourceDriver::NinSnes && event.operandBytes >= 2) {
            echo.delayUnits16Ms = static_cast<int>(event.raw[0] & 0x0F);
            echo.feedbackSigned = static_cast<int>(static_cast<std::int8_t>(event.raw[1]));
          }
        }
      }
    }
    score.echo = echo;
  }
  if (snesModNoise.has_value()) {
    score.noise = std::move(*snesModNoise);
  }
  if (snesModPitchMod.has_value()) {
    score.pitchModulation = std::move(*snesModPitchMod);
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
  if (driver == SourceDriver::CapcomSnes) {
    std::size_t glideCount = 0;
    for (const HubTrack& t : score.tracks) glideCount += t.slides.size();
    result.report.push_back(
        label + " projection: " + std::to_string(glideCount) +
        " slur/legato glide(s) projected as pitch slides (rate from $0D: time/128 semitones per "
        "tick); " + std::to_string(mmx2StalledSlurs) +
        " slur(s) with no $0D rate left at the sounding pitch; " +
        std::to_string(mmx2DefaultGlides) + " with no $0D glided over the target note duration");
  }
  result.report.push_back(label + " projection: " + std::to_string(envelopePoints) +
                          " envelope point(s) seeded from the bank row each program change selects "
                          "(the row's own ADSR1/ADSR2 through the S-DSP time law)");
  if (driver == SourceDriver::CapcomSnes) {
    result.report.push_back(
        label + " projection: velocity is fixed at 1.0 (the driver has no velocity events, "
                "docs/237 section 237.4)");
    result.report.push_back(
        label + " projection: tempo uses the family law BPM = 78.125*(field/256), PPQN 48 "
                "(docs/237 section 237.6)");
  } else if (driver == SourceDriver::KonamiSnes) {
    result.report.push_back(
        label + " projection: velocity uses Konami V1 linear or V2-V6 VOL_TABLE "
                "(docs/252 section 252.4)");
    result.report.push_back(
        label + " projection: tempo uses BPM = 60e6/(48*125*timerFreq)*(tempo/256), "
                "timerFreq=32 (V1) or 64 (V2-V6)");
  } else if (driver == SourceDriver::SnesMod) {
    result.report.push_back(
        label + " projection: velocity is fixed at 1.0; the tracker's complete GAIN chain "
                "(channel volume, sample/instrument/module volume, software envelope and fade) lands as "
                "the Volume lane");
    result.report.push_back(
        label + " projection: tempo uses BPM = 2.5 * 8000 / max(1, floor(numerator/tempo)), numerator "
                "0x4E00 (extended SMCONV) or 0x5000 (upstream), PPQN 24");
    result.report.push_back(
        label + " projection: hardware ADSR commands M80-FF/Zxx land as HubAdsrLane points from the raw "
                "S-DSP ADSR1/ADSR2 registers; M7F/direct gain restores the bank row's constant-gain lane");
    result.report.push_back(
        label + " projection: echo routing is per-track ReverbSend (EON bit 0..7) plus the static "
                "HubEchoState; EVOL changes land as HubEchoVolumePoint ticks");
  } else {
    result.report.push_back(label + " projection: " + std::to_string(velocityNotes) +
                            " note(s) carry the note param's velocity nibble through the driver's 16-entry table "
                            "(gain = table[index]/2 over the cell scale); the rest keep the hub default 1.0");
    result.report.push_back(label +
                            (driver == SourceDriver::NinSnes
                                 ? " projection: tempo uses the family law BPM = 625*operand/256 (docs/132 §2.3)"
                                 : " projection: tempo uses the family law BPM = 10000/operand (docs/134 §5)"));
  }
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
    const int keepMelodic = drumHitsUnrouted - drumHitsSilent;
    result.report.push_back(label + " projection: " + std::to_string(percussionNotes) +
                            " percussion note(s) are projected at the driver's drum keys; " +
                            std::to_string(drumHitsRouted) +
                            " route to their own bank DRUM row (a program change at the hit's tick, so the "
                            "engine sounds the kit's sample, pan and pitch key), " +
                            std::to_string(keepMelodic) +
                            " keep the track's melodic program because this bank carries no row for them" +
                            (drumHitsSilent > 0
                                 ? "; " + std::to_string(drumHitsSilent) +
                                       " are SILENT because the snapshot's kit entry for that key names a "
                                       "program this song never loaded (its SRCN is $FF in the driver's own "
                                       "table, so the driver has no sample to sound - the hit is counted, not "
                                       "given the track's instrument)"
                                 : "") +
                            "; " +
                            std::to_string(drumProgramRestores) +
                            " later note(s) re-state the track's own instrument after a hit (a program change "
                            "is stateful, so a mixed track would otherwise inherit the drum row)");
  }
  // THE VIBRATO IS NO LONGER A NAMED GAP FOR N-SPC (2026-11-15, the user's "ActRaiser 1 ... vibrato far too deep"). The
  // Control-event path above projects `VibratoOn` at the measured law; the effect-lane reader also sees those same
  // commands as VibratoDepth points, so counting the lane as dropped while the plan carries the vibrato made the
  // report claim a gap the audio did not have. What is named below is only what is genuinely still dropped.
  if (projectedVibratoPoints > 0) {
    result.report.push_back(label + " projection: " + std::to_string(projectedVibratoPoints) +
                            " vibrato command(s) projected at the measured N-SPC LFO law - peak-to-peak = 0.778 x "
                            "depth cents and rate = operand x ticks/s / 256, ticks/s from the song's own tempo "
                            "(docs/132 §9.8.6, three Mesen captures); the driver's TRIANGLE is rendered as the "
                            "engine's sine at the same rate and swing (named approximation)");
  }
  const int vibratoNamedOnly = std::max(0, vibratoPoints - projectedVibratoPoints);
  if (vibratoNamedOnly > 0 || tremoloPoints > 0 || pitchPoints > 0 || otherLanePoints > 0) {
    result.report.push_back(
        label + " projection: NOT projected in this increment (no measured hub law yet, named rather than "
                "silently dropped): " +
        std::to_string(vibratoNamedOnly) + " vibrato depth point(s), " + std::to_string(tremoloPoints) +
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
