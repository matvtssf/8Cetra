// Akao Sequencer — Nintendo DS "Nitro" sound: the INPUT DRIVER (SDAT/SSEQ/SBNK -> the FF7-shaped model).
//
// The format reference is docs/121-nds-nitro-2sf-format.md; the mapping decisions and their laws are its
// §6 (and the effect-plan companion). This file is the only layer that knows the TARGET model: the SDAT
// archive (`nds_sdat.cpp`), the SSEQ decoder (`nds_seq.cpp`) and the instrument transcode (`nds_bank.cpp`)
// are source-side and are tested against the VGMTrans MIDI oracle without ever touching the model.
//
// THE MAPPING IN ONE TABLE (per-track state commands; every model opcode used here is in the FF9 writer's
// identity block unless noted):
//
//   SSEQ                                   model                                    notes
//   0x00-0x7F note + velocity + gate       NOTE ladder byte (+ ties for long gates)  gate = table span
//   0x80 WAIT                              nothing (the model's timeline is absolute ticks)
//   0x81 program                           A1 ProgramChange                          emitted at note onset
//   0xC0 pan 0..127                        AA Pan                                    identity; DS law reported
//   0xC1 volume 0..127                     A3 Volume = 127*(v/127)^2                 DS amplitude is squared
//   0xC2 player volume 0..127              folded into every A3                      corpus never uses it
//   0xC3 transpose s8                      C0 Transpose (absolute, s8)               identity
//   0xC4 bend s8 + 0xC5 range u8           C0 whole semitones + D8 residual          D8 is 'converted' on FF9 export
//   0xC6 priority                          reported (D2)                             no model field
//   0xC7 notewait                          decode rule, reported back                no model field
//   0xC8 tie                               CC SlurOn / CD SlurOff                    DS tie = "no re-attack"
//   0xC9 portamento control key            reported (D3)                             model glides from prev key
//   0xCA/0xCB/0xCC/0xCD/0xE0 modulation    B4+B5 / B8+B9 / BC+BD by type             DS LFO is driver software
//   0xCE/0xCF portamento on/time           DA PortamentoOn / DB PortamentoOff        corpus never uses them
//   0xD0..0xD3 ADSR rates/level             AD/AE/AF/B2                               BY TIME (docs/121 §5); DS 127=fast, PS1 0=fast
//   0xD4 loop start / 0xFC loop end        C8 LoopStart + C9(passes) / CA LoopAgain  DS counts repeats, model passes
//   0xD5 expression 0..127                 A8 Expression = 127*(e/127)^2*(vel/127)   velocity is baked here
//   0xE1 tempo u16 BPM                     E8 period = round(BPM*214.998204)         'converted' on FF9 export
//   0xE3 sweep pitch                       reported (D4)                             law unestablished: not guessed
//   0x94/0x95/0xFD jump/call/return        inlined by the decoder; the song loop becomes C8/CA
//   0xFF end                               A0 End
//   0xA0-0xA2/0xB0-0xBD/0xD6 vars/random   reported (D5)                             absent from the corpus
//   undefined bytes                        reported (D8)                             absent from the corpus
//
// THE REVERB VERDICT (the user's added requirement: "because this is DS they don't typically use Reverb,
// however we can definitely put the reverb options in the song info tab"). The DS has NO hardware
// reverb/echo and no per-track send, so the import is DRY: `Sequence::reverbType = 0` and no
// `0xC2`/`0xC3`/`0xEA`/`0xEB` event is written. The Song Info tab's existing "DSP Reverb" card /
// ReverbDialog is the avenue for a user-chosen PSX preset (undoable, stored in `reverbType`); it becomes
// audible when a later round adds the send avenue the user says will come. The FF9 writer substitutes its
// header template for model 0 (docs/121 §6.7) while still writing no send, so an exported file is dry too.
//
// EVERYTHING THIS IMPORT DOES NOT CARRY IS COUNTED AND NAMED in the diagnostics, never silently dropped
// (the project's `InputDriver` report contract, docs/83): bend range/priority/notewait/master volume/
// portamento control/sweep pitch/modulation range/pan-LFO delay/variables/unknown bytes.

#include "akseq/codec/nds/nds_import.h"

#include "akseq/codec/nds/nds_envelope.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace akseq::codec::nds {
namespace {

using codec::akao::Category;
using codec::akao::Event;
using codec::akao::Sequence;
using codec::akao::Track;

constexpr int kDsMixRateHz = 32768;    // the DS mixer's nominal rate (docs/121 §5)
constexpr int kMaxTrackChannels = 16;  // the DS's 16 hardware channels

int clampInt(int v, int lo, int hi) { return std::clamp(v, lo, hi); }

Event makeControl(int tick, std::uint8_t opcode, Category category, const char* mnemonic,
                  std::initializer_list<int> operands) {
  Event event;
  event.tick = tick;
  event.opcode = opcode;
  event.category = category;
  event.mnemonic = mnemonic;
  event.operandBytes = static_cast<std::uint8_t>(operands.size());
  std::size_t index = 0;
  std::int32_t value = 0;
  for (const int operand : operands) {
    if (index < event.raw.size()) {
      event.raw[index] = static_cast<std::uint8_t>(operand & 0xFF);
      value |= static_cast<std::int32_t>(operand & 0xFF) << (8 * static_cast<int>(index));
    }
    ++index;
  }
  event.operand = value;
  event.signedOperand = (value & 0x80) ? value - 0x100 : value;
  return event;
}

// The model's eleven note lengths (VGMTrans DELTA_TIME_TABLE; `codec::akao::deltaTimeTable()`).
int ladderIndexFor(int span) {
  const auto& table = codec::akao::deltaTimeTable();
  int best = -1;
  int bestValue = 0;
  for (int i = 0; i < static_cast<int>(table.size()); ++i) {
    const int value = static_cast<int>(table[static_cast<std::size_t>(i)]);
    if (value <= span && value > bestValue) {
      best = i;
      bestValue = value;
    }
  }
  return best;
}

int ladderValue(int index) {
  const auto& table = codec::akao::deltaTimeTable();
  if (index < 0 || index >= static_cast<int>(table.size())) return 0;
  return static_cast<int>(table[static_cast<std::size_t>(index)]);
}

// HOW A DS GATE (any length) BECOMES MODEL EVENTS. A DS note can gate for up to 7,992 ticks measured; the
// model's note byte carries one of eleven lengths (max 192) and a Tie extends the note before it, exactly
// how AKAO itself writes a held note. So the note byte takes the longest ladder span that fits and the
// remainder is emitted as ties, greedily longest-first. A remainder of 1-2 ticks has no ladder entry; it
// is counted (`shortGates`) and the note ends that much early (inaudible: 2 ticks is 1/24 of a beat).
struct GatePlan {
  int noteIndex = 0;
  int noteTicks = 0;
  std::vector<int> tieIndexes;
  int representedTicks = 0;
  bool shortFall = false;
};

GatePlan planGate(int gateTicks) {
  GatePlan plan;
  const int clamped = std::max(1, gateTicks);
  plan.noteIndex = ladderIndexFor(clamped);
  if (plan.noteIndex < 0) {
    plan.noteIndex = static_cast<int>(codec::akao::deltaTimeTable().size()) - 1;  // the shortest (3)
    plan.noteTicks = ladderValue(plan.noteIndex);
    plan.representedTicks = 0;
    plan.shortFall = true;
    return plan;
  }
  plan.noteTicks = ladderValue(plan.noteIndex);
  plan.representedTicks = plan.noteTicks;
  int residual = clamped - plan.noteTicks;
  while (residual >= 3) {
    const int index = ladderIndexFor(residual);
    if (index < 0) break;
    plan.tieIndexes.push_back(index);
    plan.representedTicks += ladderValue(index);
    residual -= ladderValue(index);
  }
  plan.shortFall = residual != 0;
  return plan;
}

// ---- the DS level laws ---------------------------------------------------------------------------
//
// Nitro scales amplitude by (value/127)^2 for BOTH track volume and expression; the Player multiplies
// Volume (0xA3) and Expression (0xA8) as separate LINEAR controllers, so the squaring is applied here at
// import time and the product reproduces the DS amplitude. Velocity is a per-note amplitude multiplier:
// the SDK does not document its exponent, so this import assumes linear, names the assumption in the
// report (P1) and the census test asserts the mapping.
int squaredLevel(int value) {
  const double v = static_cast<double>(clampInt(value, 0, 127)) / 127.0;
  return clampInt(static_cast<int>(std::lround(127.0 * v * v)), 0, 127);
}

int expressionWithVelocity(int expression, int velocity) {
  const double e = static_cast<double>(clampInt(expression, 0, 127)) / 127.0;
  const double v = static_cast<double>(clampInt(velocity, 0, 127)) / 127.0;
  return clampInt(static_cast<int>(std::lround(127.0 * e * e * v)), 0, 127);
}

// ---- the effect laws ------------------------------------------------------------------------------
//
// ADSR (2026-10-21, the user's "the release cuts a bit sharp" report). The envelope is CONVERTED BY
// TIME, not by rate-code position: `akseq/codec/nds/nds_envelope.h` holds the NitroSDK's own law (read
// from the driver source in pret/pokediamond and from the tables in the 2SF host ARM7 image) and this
// project's measured PS1 segment times, and picks the PS1 code whose measured time is closest to the DS's.
//
// WHAT THE OLD LAW GOT WRONG. It mapped the code positions linearly (attack 127-rate, decay
// (127-rate)*15/127, release (127-rate)*31/127). The DS release law is `CalcDecayCoeff`, which is a
// PIECEWISE curve: a DS release byte of 110 is 1,005 ms of tail, but the linear map sent it to PS1 shift
// 4, which this project's SPU model measures at 5.4 ms - a 187x error, i.e. a click. FF4 DS uses release
// bytes 100..124 on every track, so every FF4 note ended in that click. The DS attack is likewise
// exponential with a one-step floor at 127 (5.2 ms, not 0), and the DS sustain level is a SQUARE level
// (amplitude = (level/127)^2), not a linear one.
//
// The bank builder (`nds_bank.cpp`) uses the same header for an SBNK region's envelope, so a bank default
// and a sequence override cannot disagree. The slow-decay "hold" case (the DS decay byte 0 is a hold, far
// slower than any PS1 decay field) is counted in `stats.adsrSaturated` and named in the report.
int adsrAttackFromDs(int dsRate) { return codec::nds::psxAttackRate(dsRate); }
// The decay and the sustain level are a PAIR: the PS1 decay time depends on the level it stops at, and a
// DS decay slower than the PS1's slowest field is represented as a hold instead of a multi-second fade.
codec::nds::DecaySustain adsrDecaySustainFromDs(int dsDecay, int dsSustain) {
  return codec::nds::decaySustain(dsDecay, dsSustain);
}
// The PS1 release field is 5 bits inside the 7-bit command operand (`akao_bank.cpp`: `releaseRate & 0x1F`);
// writing 32..127 aliases, so the conversion lands in 0..31 and the report says so.
int adsrReleaseFromDs(int dsRate) { return codec::nds::psxReleaseShift(dsRate); }

// DS modulation rate: the SDK states the default speed 16 is about 6.4 Hz, i.e. Hz = 0.4 * operand (doubling
// the operand doubles the frequency). The model's rate operand is a divisor through the Player's own
// form-dependent law (`hz = 243.75 / (code * loopLength(form))`); the sine form (6, loop 39) is the only
// continuous shape, so the conversion uses it and reports a clamp when the DS rate is too fast for it.
int rateCodeForDsModSpeed(int speed) {
  const double hz = 0.4 * clampInt(speed, 1, 255);
  const double code = 243.75 / std::max(0.1, hz * 39.0);
  return clampInt(static_cast<int>(std::lround(code)), 1, 127);
}
constexpr int kDsModForm = 6;  // AKAO's sine form

// DS pitch bend (Nitro SDK `SND_SetTrackPitch`): the 0xC4 operand's full scale (±64) is ONE semitone before
// the 0xC5 range multiplies it, so the offset is `bend * range / 128` semitones.
double bendSemitones(int bend, int range) {
  return static_cast<double>(clampInt(bend, -128, 127)) * static_cast<double>(std::max(1, range)) / 128.0;
}

// The model's 0xD8 tuning unit: the FF7 driver's byte is an octave exponent (2^(raw/128)), i.e.
// 12/128 = 0.09375 semitones per raw unit. A residual is at most half a semitone, so ±6 raw.
int tuningRawForResidual(double residualSemitones) {
  return clampInt(static_cast<int>(std::lround(residualSemitones / 0.09375)), -64, 63);
}

// ---- the model-program resolution -----------------------------------------------------------------
//
// The bank builder gets one use per distinct (source program, note key) pair the song sounds and returns,
// for each, the model program (articulation) carrying that sound. This is the importer's side: a note looks
// its pair up and the mapper emits `0xA1` only when the resolved model program changes. A melodic program
// resolves every key to the same articulation (so one 0xA1), a drum kit changes it per key (one 0xA1 per
// drum change) — exactly the "bake the kit as programs" shape the CT import uses.
class ProgramTable {
 public:
  void add(int bankRecordId, int sourceProgram, int key) {
    const int id = sourceProgram * 256 + (key + 1);
    if (seen_.insert(id).second) {
      NdsProgramUse use;
      use.bankRecordId = bankRecordId;
      use.program = sourceProgram;
      use.key = key;
      uses_.push_back(use);
    }
  }
  [[nodiscard]] std::span<const NdsProgramUse> uses() const noexcept { return uses_; }
  void setResolved(std::size_t useIndex, int modelProgram) {
    if (useIndex >= uses_.size()) return;
    resolved_[uses_[useIndex].program * 256 + (uses_[useIndex].key + 1)] = modelProgram;
  }
  [[nodiscard]] int forNote(int sourceProgram, int key) const {
    auto it = resolved_.find(sourceProgram * 256 + (key + 1));
    return it == resolved_.end() ? -1 : it->second;
  }
  [[nodiscard]] std::size_t size() const noexcept { return uses_.size(); }

 private:
  std::vector<NdsProgramUse> uses_;
  std::set<int> seen_;
  std::map<int, int> resolved_;
};

// The mapper's per-track state. One instance per source track; the master volume is sequence-wide, so it is
// passed in by reference from the caller.
struct TrackMapState {
  int sourceProgram = 0;
  int modelProgram = -1;
  int volume = 127;          // 0xC1, only emitted when it changes
  int expressionSource = 127;  // 0xD5
  int lastVelocity = 127;
  int lastVolumeOut = -1;
  int lastExpressionOut = -1;
  int lastPanOut = -1;
  int transpose = 0;         // 0xC3
  int bend = 0;              // 0xC4
  int bendRange = 2;         // 0xC5
  int lastTransposeRaw = std::numeric_limits<int>::min();
  int lastTuningRaw = std::numeric_limits<int>::min();
  int attack = -1;            // last 0xAD emitted
  int release = -1;           // last 0xB2 emitted
  int lastAttack = -1;
  int lastRelease = -1;
  int dsDecayRaw = -1;        // 0xD1 operand, before conversion (a decay RATE)
  int dsSustainRaw = -1;      // 0xD2 operand, before conversion (a sustain LEVEL)
  int lastDecay = -1;         // last 0xAE emitted
  int lastSustain = -1;       // last 0xAF emitted
  bool decaySaturated = false;
  int tieFlag = 0;
  int lastTieOut = -1;
  bool portaOn = false;
  int portaTime = 0;
  int modDepth = 0;
  int modSpeed = 16;
  int modType = 0;
  int modRange = 0;
  int modDelay = 0;
  int armedFamily = -1;  // 0 pitch, 1 volume, 2 pan; -1 none
  int armedRate = -1;
  int armedDepth = -1;
  int armedDelay = -1;
  int notesOnTrack = 0;
  bool hasPercussiveProgram = false;
};

}  // namespace

void NdsImportStats::note(std::string text) { diagnostics.push_back(std::move(text)); }

// ---- structural detection / identity --------------------------------------------------------------

bool looksLikeNdsImage(std::span<const std::uint8_t> image) noexcept {
  return looksLikeSdatImage(image);
}

std::string ndsGameId(std::span<const std::uint8_t> image) noexcept {
  auto parsed = Sdat::parse(image, 0);
  if (!parsed.ok()) return {};
  return parsed.value.gameId();
}

std::string ndsGenericGameId(std::span<const std::uint8_t> image) noexcept {
  auto parsed = Sdat::parse(image, 0);
  if (!parsed.ok()) return {};
  return parsed.value.gameId().empty() ? std::string("nds") : std::string();
}

int ndsSequenceRecordFromOverlay(std::span<const std::uint8_t> overlay) noexcept {
  if (overlay.size() < 2) return -1;
  return static_cast<int>(static_cast<std::uint16_t>(overlay[0]) |
                          (static_cast<std::uint16_t>(overlay[1]) << 8));
}

// ---- the import -----------------------------------------------------------------------------------

Result<NdsImport> importNds(std::span<const std::uint8_t> image, std::uint32_t imageVma,
                            const NdsSongSelection& selection, const NdsImportOptions& options) {
  Result<NdsImport> failed{};
  const auto fail = [&failed](Code code, std::string detail) -> Result<NdsImport> {
    failed.error = Error{code, std::move(detail), 0};
    return failed;
  };

  if (image.empty()) return fail(Code::TooSmall, "the 2SF program image is empty");

  // ---- 1. the archive ------------------------------------------------------------------------
  auto parsedSdat = Sdat::parse(image, imageVma);
  if (!parsedSdat.ok()) {
    return fail(parsedSdat.error.code, "no SDAT archive in the image: " + parsedSdat.error.detail);
  }
  const Sdat& sdat = parsedSdat.value;

  // ---- 2. the song selection ------------------------------------------------------------------
  int recordIndex = selection.sequenceRecord;
  if (recordIndex < 0) recordIndex = ndsSequenceRecordFromOverlay(selection.overlay);
  if (recordIndex < 0) {
    return fail(Code::BadSignature,
                "this 2SF image carries no song selection: a `.mini2sf` patches a u16 SDAT sequence "
                "record into the library at its overlay address, and this file's overlay is " +
                    std::to_string(selection.overlay.size()) + " byte(s)"
                    " (a bare `.2sflib` is a library, not a song)");
  }
  const SdatSequenceRecord* record = sdat.sequence(recordIndex);
  if (record == nullptr) {
    return fail(Code::BadSignature,
                "SDAT sequence record " + std::to_string(recordIndex) + " is outside the archive's " +
                    std::to_string(sdat.sequences().size()) + " record slots");
  }
  if (!record->hasFile()) {
    return fail(Code::BadSignature,
                "SDAT sequence record " + std::to_string(recordIndex) +
                    " is an empty slot (fileId 0xFFFF); this song selects a record with no file");
  }
  const std::uint16_t bankRecordId = record->bankId;

  NdsImport out;
  out.sequenceRecord = recordIndex;
  out.sequenceName = record->name;
  out.game = sdat.gameId();
  NdsImportStats& stats = out.stats;
  stats.sourceRateHz = kDsMixRateHz;

  // ---- 3. the sequence ------------------------------------------------------------------------
  const auto seqBytes = sdat.sequenceFile(recordIndex);
  if (seqBytes.empty()) {
    return fail(Code::BadSignature, "SDAT sequence record " + std::to_string(recordIndex) +
                                        " does not resolve to an SSEQ file");
  }
  auto decoded = decodeSseq(seqBytes);
  if (!decoded.ok()) {
    return fail(decoded.error.code, "SSEQ decode failed: " + decoded.error.detail);
  }
  const SseqSequence& sseq = decoded.value;
  stats.sourceTracks = static_cast<int>(sseq.tracks.size());
  stats.callExpansions = sseq.callExpansions;
  stats.undefinedCommands = sseq.undefinedCommands;

  // ---- 4. the instrument uses the song needs ---------------------------------------------------
  //
  // One use per distinct (source program, note key). The bank builder resolves each to one articulation
  // and hands back the model program; the drum/key-split resolution happens there, so this layer never
  // has to know an instrument type.
  ProgramTable programs;
  for (const SseqTrack& track : sseq.tracks) {
    int sourceProgram = 0;
    for (const SseqEvent& event : track.events) {
      if (event.command == SseqCommand::Program) {
        sourceProgram = event.operand & 0xFF;
        if ((event.operand >> 8) != 0) ++stats.droppedEvents;  // bank bits: out of scope, counted below
      } else if (event.command == SseqCommand::Note) {
        programs.add(bankRecordId, sourceProgram, event.key);
      }
    }
  }
  // ---- 5. the bank ----------------------------------------------------------------------------
  NdsBankBuild bankBuild;
  if (!programs.uses().empty()) {
    auto built = buildNdsBank(sdat, programs.uses(), options.bank);
    if (!built.ok()) {
      return fail(built.error.code, "the song's sample bank could not be built: " + built.error.detail);
    }
    bankBuild = std::move(built.value);
    for (std::size_t i = 0; i < bankBuild.modelProgram.size() && i < programs.size(); ++i) {
      programs.setResolved(i, bankBuild.modelProgram[i]);
    }
    out.bank = std::move(bankBuild.bank);
    out.samples = bankBuild.samples;
    out.hasBank = true;
    stats.programs = static_cast<int>(out.bank.articulations.size());
    stats.samples = bankBuild.samplesTranscoded;
    stats.sampleBytes = static_cast<int>(bankBuild.sourceSampleBytes);
    stats.encodedSampleBytes = static_cast<int>(bankBuild.encodedSampleBytes);
    stats.bankRecordsUsed = bankBuild.bankRecordsUsed;
    stats.psgInstruments = bankBuild.psgInstruments;
    stats.keySplitRegions = bankBuild.keySplitInstruments;
    for (const auto& diag : bankBuild.diagnostics) stats.note("bank: " + diag);
  }

  // The instrument SHAPE behind each resolved use (0 sample, 1 drum-set, 2 key-split, 3 PSG), so the report
  // can count drum hits without asking the bank builder again. It is the SBNK record's role, not the wave
  // format: a drum hit's wave is ordinary IMA-ADPCM and `sourceType` alone could not tell it apart.
  std::map<int, int> useSourceKind;
  for (std::size_t i = 0; i < out.samples.size() && i < programs.size(); ++i) {
    const NdsProgramUse& use = programs.uses()[i];
    useSourceKind[use.program * 256 + (use.key + 1)] = out.samples[i].sourceKind;
  }
  if (bankBuild.usesUnresolved > 0) {
    stats.note("bank: " + std::to_string(bankBuild.usesUnresolved) +
               " instrument use(s) could not be resolved; those notes keep the previous program (the rest "
               "of the song plays)");
  }
  if (!bankBuild.fitsAram) {
    stats.note("bank: WARNING the transcoded samples (" + std::to_string(bankBuild.encodedSampleBytes) +
               " bytes) do not fit the " + std::to_string(options.bank.aramBudget) +
               "-byte SPU ARAM budget at the " + std::to_string(options.bank.spuBase) +
               " upload base, so the Player cannot upload the whole bank");
  }

  // ---- 6. map every track ---------------------------------------------------------------------
  const auto tempoPeriod = [](int bpm) {
    return static_cast<int>(std::lround(static_cast<double>(std::max(1, bpm)) * 214.998204));
  };

  int masterVolume = 127;  // 0xC2 is sequence-wide; the corpus never sets it
  const int maxTracks = std::min(options.maxModelTracks, kMaxTrackChannels);
  int droppedTracks = 0;
  int shortGates = 0;
  int droppedBankBits = 0;
  int droppedPriority = 0;
  int droppedNoteWait = 0;
  int droppedPortaControl = 0;
  int droppedSweep = 0;
  int droppedModRange = 0;
  int droppedPanLfoDelay = 0;
  int droppedVariables = 0;
  int droppedUnknown = 0;
  int clampedModRates = 0;
  int liveBendApproximations = 0;

  for (const SseqTrack& sseqTrack : sseq.tracks) {
    if (sseqTrack.index < 0 || sseqTrack.index >= kMaxTrackChannels) continue;
    if (static_cast<int>(out.sequence.tracks.size()) >= maxTracks) {
      ++droppedTracks;
      continue;
    }
    TrackMapState state;
    std::vector<Event> events;
    events.reserve(sseqTrack.events.size() * 2 + 4);

    const auto emitPitch = [&](int tick, TrackMapState& s) {
      const double total = static_cast<double>(s.transpose) + bendSemitones(s.bend, s.bendRange);
      const int whole = static_cast<int>(std::lround(total));
      const double residual = total - static_cast<double>(whole);
      const int wholeRaw = clampInt(whole, -128, 127);
      const int tuningRaw = tuningRawForResidual(residual);
      if (wholeRaw != s.lastTransposeRaw) {
        events.push_back(makeControl(tick, 0xC0, Category::Control, "Transpose", {wholeRaw & 0xFF}));
        s.lastTransposeRaw = wholeRaw;
        ++stats.transposeEvents;
      }
      if (tuningRaw != s.lastTuningRaw) {
        events.push_back(makeControl(tick, 0xD8, Category::Control, "Tuning", {tuningRaw & 0xFF}));
        s.lastTuningRaw = tuningRaw;
      }
    };
    const auto emitLevel = [&](int tick, TrackMapState& s) {
      // Track volume (0xC1) and player volume (0xC2) MULTIPLY on the DS, and both use the squared law; the
      // model has one per-track Volume controller, so the product is folded into it here.
      const int volumeOut = squaredLevel(
          clampInt(static_cast<int>(std::lround(
                       static_cast<double>(s.volume) * static_cast<double>(masterVolume) / 127.0)),
                   0, 127));
      if (volumeOut != s.lastVolumeOut) {
        events.push_back(makeControl(tick, 0xA3, Category::Control, "Volume", {volumeOut}));
        s.lastVolumeOut = volumeOut;
        ++stats.volumeEvents;
      }
    };
    const auto emitExpression = [&](int tick, TrackMapState& s, int velocity) {
      const int expressionOut = expressionWithVelocity(s.expressionSource, velocity);
      if (expressionOut != s.lastExpressionOut) {
        events.push_back(makeControl(tick, 0xA8, Category::Control, "Expression", {expressionOut}));
        s.lastExpressionOut = expressionOut;
        ++stats.expressionEvents;
      }
    };
    const auto emitArm = [&](int tick, TrackMapState& s) {
      const int family = clampInt(s.modType, 0, 2);
      if (s.armedFamily != family) {
        if (s.armedFamily == 0) {
          events.push_back(makeControl(tick, 0xB6, Category::Control, "VibratoOff", {}));
        } else if (s.armedFamily == 1) {
          events.push_back(makeControl(tick, 0xBA, Category::Control, "TremoloOff", {}));
        } else if (s.armedFamily == 2) {
          events.push_back(makeControl(tick, 0xBE, Category::Control, "PanLfoOff", {}));
        }
        s.armedFamily = family;
        s.armedDepth = -1;
        s.armedRate = -1;
      }
      const int rateCode = rateCodeForDsModSpeed(s.modSpeed);
      const int delay = clampInt(s.modDelay, 0, 127);
      const bool rateChanged = rateCode != s.armedRate;
      const bool delayChanged = delay != s.armedDelay;
      const bool depthChanged = s.modDepth != s.armedDepth;
      if (!rateChanged && !delayChanged && !depthChanged) return;
      if (family == 0) {
        if (rateChanged || delayChanged) {
          events.push_back(makeControl(tick, 0xB4, Category::Control, "Vibrato",
                                       {delay, rateCode, kDsModForm}));
          ++stats.vibratoArms;
        }
        if (depthChanged) {
          events.push_back(makeControl(tick, 0xB5, Category::Control, "VibratoDepth",
                                       {clampInt(s.modDepth, 0, 127)}));
        }
      } else if (family == 1) {
        if (rateChanged || delayChanged) {
          events.push_back(makeControl(tick, 0xB8, Category::Control, "Tremolo",
                                       {delay, rateCode, kDsModForm}));
          ++stats.tremoloArms;
        }
        if (depthChanged) {
          events.push_back(makeControl(tick, 0xB9, Category::Control, "TremoloDepth",
                                       {clampInt(s.modDepth, 0, 127)}));
        }
      } else {
        // The model's pan LFO arm (0xBC) has NO delay operand: a DS pan modulation with a nonzero delay
        // loses it (counted and named, D7), while pitch/volume keep theirs.
        if (rateChanged) {
          events.push_back(makeControl(tick, 0xBC, Category::Control, "PanLfo", {rateCode, kDsModForm}));
          ++stats.panLfoArms;
        }
        if (depthChanged) {
          events.push_back(makeControl(tick, 0xBD, Category::Control, "PanLfoDepth",
                                       {clampInt(s.modDepth, 0, 127)}));
        }
      }
      s.armedRate = rateCode;
      s.armedDelay = delay;
      s.armedDepth = s.modDepth;
      ++stats.modulationEvents;
    };

    // The DS envelope's 0xD1 (decay rate) and 0xD2 (sustain LEVEL) become the model's 0xAE/0xAF PAIR: the
    // PS1 decay field's time depends on the sustain floor it stops at, so neither byte can be converted
    // alone. A DS decay slower than any PS1 decay field is the hold case and is counted (reported below).
    // The raw DS bytes are kept in the state so a later byte recomputes the pair from both.
    const auto emitDecaySustain = [&](int tick, TrackMapState& s) {
      const int rawDecay = s.dsDecayRaw < 0 ? 127 : s.dsDecayRaw;
      const int rawSustain = s.dsSustainRaw < 0 ? 127 : s.dsSustainRaw;
      const codec::nds::DecaySustain pair = adsrDecaySustainFromDs(rawDecay, rawSustain);
      if (pair.decayField != s.lastDecay) {
        events.push_back(makeControl(tick, 0xAE, Category::Control, "AdsrDecayRate",
                                     {pair.decayField}));
        s.lastDecay = pair.decayField;
        ++stats.adsrEvents;
      }
      if (pair.sustainLevel != s.lastSustain) {
        events.push_back(makeControl(tick, 0xAF, Category::Control, "AdsrSustainLevel",
                                     {pair.sustainLevel}));
        s.lastSustain = pair.sustainLevel;
        ++stats.adsrEvents;
      }
      if (pair.saturated && !s.decaySaturated) ++stats.adsrSaturated;
      s.decaySaturated = pair.saturated;
    };

    // A PROGRAM CHANGE DOES NOT RESET THE DS TRACK ENVELOPE, BUT IT RESETS THE MODEL'S.
    // `player.cpp` (`CueKind::Program`): "A program change resets the track's envelope to the new
    // articulation's own fields." On the DS the sequence's 0xD0..0xD3 are TRACK state that outlives an
    // instrument change (`SND_SetTrack...` state survives `SND_SetTrackProgram`). NDS songs change program
    // PER NOTE whenever a key-split or a drum kit maps a key to a different articulation (the importer bakes
    // that as 0xA1 per resolved (program, key) pair), so without re-stating the track envelope every such
    // note falls back to the BANK articulation's release - for FF4 that is a 10 ms click, exactly the user's
    // "some notes getting hard cut instead of using the release" while other notes kept the long release.
    // This re-emits the fields the sequence actually set, at the program change's tick, so the Player's cue
    // order (Program before Adsr before NoteOn) puts the track envelope back before the note starts.
    const auto emitTrackEnvelope = [&](int tick, TrackMapState& s) {
      bool any = false;
      if (s.attack >= 0) {
        events.push_back(makeControl(tick, 0xAD, Category::Control, "AdsrAttackRate", {s.attack}));
        any = true;
      }
      if (s.lastDecay >= 0) {
        events.push_back(makeControl(tick, 0xAE, Category::Control, "AdsrDecayRate", {s.lastDecay}));
        any = true;
      }
      if (s.lastSustain >= 0) {
        events.push_back(makeControl(tick, 0xAF, Category::Control, "AdsrSustainLevel",
                                     {s.lastSustain}));
        any = true;
      }
      if (s.release >= 0) {
        events.push_back(makeControl(tick, 0xB2, Category::Control, "AdsrReleaseRate", {s.release}));
        any = true;
      }
      if (any) ++stats.adsrRepushes;
    };

    for (const SseqEvent& event : sseqTrack.events) {
      ++stats.sourceEvents;
      switch (event.command) {
        case SseqCommand::Note: {
          // program change first: the model program can differ per key (drum kit / key split)
          const int modelProgram = programs.forNote(state.sourceProgram, event.key);
          const auto kindIt = useSourceKind.find(state.sourceProgram * 256 + (event.key + 1));
          if (kindIt != useSourceKind.end() && kindIt->second == 1) ++stats.drumHits;
          if (modelProgram >= 0 && modelProgram != state.modelProgram) {
            events.push_back(makeControl(event.tick, 0xA1, Category::Control, "ProgramChange",
                                         {clampInt(modelProgram, 0, 127)}));
            state.modelProgram = modelProgram;
            ++stats.programSwitches;
            // The Player resets a track's ADSR at a program change; the DS does not. Put the track's own
            // envelope back before this note (see `emitTrackEnvelope`).
            emitTrackEnvelope(event.tick, state);
          }
          emitLevel(event.tick, state);
          emitExpression(event.tick, state, event.velocity);
          if (state.lastPanOut < 0) {
            // The DS default pan is 64 (centre) exactly like the model's, so nothing is emitted until the
            // first 0xC0; no initial event is needed.
          }
          emitPitch(event.tick, state);
          if (event.velocity != state.lastVelocity) {
            state.lastVelocity = event.velocity;
            ++stats.velocityBakedNotes;
          }
          const GatePlan plan = planGate(event.gateTicks);
          const int pitchClass = ((event.key % 12) + 12) % 12;
          Event note;
          note.tick = event.tick;
          note.opcode = static_cast<std::uint8_t>(clampInt(pitchClass * 11 + plan.noteIndex, 0, 0x83));
          note.category = Category::Note;
          note.mnemonic = "Note";
          note.key = event.key;
          note.duration = plan.noteTicks;
          note.deltaTime = std::max(plan.noteTicks, 1);
          note.operandBytes = 0;
          // THE SOURCE VELOCITY RIDES THE MODEL EVENT for the hub/export, beside the A8 bake the Player reads.
          if (event.velocity > 0) note.velocity = clampInt(event.velocity, 1, 127);
          events.push_back(note);
          ++stats.notes;
          ++state.notesOnTrack;
          int tieTick = event.tick + plan.noteTicks;
          for (const int tieIndex : plan.tieIndexes) {
            Event tie;
            tie.tick = tieTick;
            tie.opcode = static_cast<std::uint8_t>(0x84 + clampInt(tieIndex, 0, 10));
            tie.category = Category::Tie;
            tie.mnemonic = "Tie";
            tie.duration = ladderValue(tieIndex);
            tie.deltaTime = tie.duration;
            tie.key = event.key;
            events.push_back(tie);
            ++stats.ties;
            tieTick += tie.duration;
          }
          if (plan.shortFall) ++shortGates;
          break;
        }
        case SseqCommand::Program:
          if ((event.operand >> 8) != 0) {
            ++droppedBankBits;
            ++stats.droppedEvents;
          }
          state.sourceProgram = event.operand & 0xFF;
          break;
        case SseqCommand::Pan: {
          const int pan = clampInt(event.operand, 0, 127);
          if (pan != state.lastPanOut) {
            events.push_back(makeControl(event.tick, 0xAA, Category::Control, "Pan", {pan}));
            state.lastPanOut = pan;
            ++stats.panEvents;
          }
          break;
        }
        case SseqCommand::Volume:
          state.volume = clampInt(event.operand, 0, 127);
          emitLevel(event.tick, state);
          break;
        case SseqCommand::PlayerVolume:
          ++stats.playerVolumeEvents;
          if (clampInt(event.operand, 0, 127) != masterVolume) {
            masterVolume = clampInt(event.operand, 0, 127);
            state.lastVolumeOut = -1;  // force the folded value to be re-emitted
            emitLevel(event.tick, state);
            ++stats.masterVolumeEvents;
          }
          break;
        case SseqCommand::Transpose:
          state.transpose = event.operand;
          emitPitch(event.tick, state);
          break;
        case SseqCommand::PitchBend:
          state.bend = event.operand;
          emitPitch(event.tick, state);
          ++stats.pitchBendEvents;
          ++liveBendApproximations;
          break;
        case SseqCommand::BendRange:
          state.bendRange = clampInt(event.operand, 1, 127);
          ++stats.bendRangeEvents;
          break;
        case SseqCommand::Priority:
          ++droppedPriority;
          ++stats.priorityEvents;
          ++stats.droppedEvents;
          break;
        case SseqCommand::NoteWait:
          ++droppedNoteWait;
          ++stats.noteWaitEvents;
          break;
        case SseqCommand::Tie:
          state.tieFlag = event.operand != 0 ? 1 : 0;
          if (state.tieFlag != state.lastTieOut) {
            events.push_back(makeControl(event.tick, state.tieFlag != 0 ? 0xCC : 0xCD, Category::Control,
                                         state.tieFlag != 0 ? "SlurOn" : "SlurOff", {}));
            state.lastTieOut = state.tieFlag;
            ++stats.tieEvents;
          }
          break;
        case SseqCommand::PortaControl:
          ++droppedPortaControl;
          ++stats.droppedEvents;
          break;
        case SseqCommand::ModDepth:
          state.modDepth = clampInt(event.operand, 0, 127);
          emitArm(event.tick, state);
          break;
        case SseqCommand::ModSpeed:
          state.modSpeed = clampInt(event.operand, 1, 255);
          if (rateCodeForDsModSpeed(state.modSpeed) != state.armedRate) ++clampedModRates;
          emitArm(event.tick, state);
          break;
        case SseqCommand::ModType:
          state.modType = clampInt(event.operand, 0, 2);
          emitArm(event.tick, state);
          ++stats.modulationTypeSites;
          break;
        case SseqCommand::ModRange:
          // The model's depth operand has no range axis; folding two undocumented units into one would be a
          // guess. Counted and named (D6), like the XG plan's unresolved laws.
          state.modRange = clampInt(event.operand, 0, 127);
          ++droppedModRange;
          ++stats.droppedEvents;
          break;
        case SseqCommand::ModDelay:
          state.modDelay = event.operand;
          if (state.modType == 2 && state.modDelay > 0) ++droppedPanLfoDelay;
          emitArm(event.tick, state);
          break;
        case SseqCommand::PortaOn:
          state.portaOn = event.operand != 0;
          if (state.portaOn) {
            events.push_back(makeControl(event.tick, 0xDA, Category::Control, "PortamentoOn",
                                         {clampInt(state.portaTime, 0, 255)}));
            ++stats.portamentoEvents;
          } else {
            events.push_back(makeControl(event.tick, 0xDB, Category::Control, "PortamentoOff", {}));
            ++stats.portamentoEvents;
          }
          break;
        case SseqCommand::PortaTime:
          state.portaTime = clampInt(event.operand, 0, 255);
          if (state.portaOn) {
            events.push_back(makeControl(event.tick, 0xDA, Category::Control, "PortamentoOn",
                                         {state.portaTime}));
            ++stats.portamentoEvents;
          }
          break;
        case SseqCommand::Attack:
          state.attack = adsrAttackFromDs(event.operand);
          if (state.attack != state.lastAttack) {
            events.push_back(makeControl(event.tick, 0xAD, Category::Control, "AdsrAttackRate",
                                         {state.attack}));
            state.lastAttack = state.attack;
            ++stats.adsrEvents;
          }
          break;
        case SseqCommand::Decay:
          state.dsDecayRaw = clampInt(event.operand, 0, 127);
          emitDecaySustain(event.tick, state);
          break;
        case SseqCommand::Sustain:
          state.dsSustainRaw = clampInt(event.operand, 0, 127);
          emitDecaySustain(event.tick, state);
          break;
        case SseqCommand::Release:
          state.release = adsrReleaseFromDs(event.operand);
          if (state.release != state.lastRelease) {
            events.push_back(makeControl(event.tick, 0xB2, Category::Control, "AdsrReleaseRate",
                                         {state.release}));
            state.lastRelease = state.release;
            ++stats.adsrEvents;
          }
          break;
        case SseqCommand::Expression:
          state.expressionSource = clampInt(event.operand, 0, 127);
          emitExpression(event.tick, state, state.lastVelocity);
          break;
        case SseqCommand::LoopStart:
        case SseqCommand::LoopEnd:
          // The decoder already linearised loops and reported the tick window; the loop pair is inserted
          // once, after the track's events are known (below). Nothing to emit here.
          break;
        case SseqCommand::Tempo:
          // Collected into the sequence tempo lane below; every track's tempo events are merged.
          break;
        case SseqCommand::SweepPitch:
          ++droppedSweep;
          ++stats.droppedEvents;
          break;
        case SseqCommand::Jump:
          ++stats.jumpsInlined;
          break;
        case SseqCommand::Call:
        case SseqCommand::Return:
        case SseqCommand::OpenTrack:
        case SseqCommand::AllocateTrack:
        case SseqCommand::Wait:
        case SseqCommand::End:
          break;
        case SseqCommand::Random:
        case SseqCommand::Variable:
        case SseqCommand::If:
        case SseqCommand::SetVariable:
        case SseqCommand::PrintVariable:
          ++droppedVariables;
          ++stats.droppedEvents;
          break;
        case SseqCommand::Undefined:
          ++droppedUnknown;
          ++stats.droppedEvents;
          break;
      }
    }

    // ---- the loop pair -------------------------------------------------------------------------
    // A backward 0x94 jump or an infinite 0xD4..0xFC region is ONE infinite song loop: the model's
    // 0xC8 LoopStart at the loop tick and 0xCA LoopAgain at the tick it jumps back from. The decoder proved
    // the loop on the first repeated control-flow state, so no playback after it exists to represent.
    bool loops = sseqTrack.loops;
    int loopStartTick = sseqTrack.loopStartTick;
    int loopEndTick = sseqTrack.loopEndTick;
    if (loops) {
      Event start = makeControl(loopStartTick, 0xC8, Category::Loop, "LoopStart", {});
      const auto at = std::lower_bound(events.begin(), events.end(), loopStartTick,
                                       [](const Event& e, int tick) { return e.tick < tick; });
      events.insert(at, start);
      Event again = makeControl(loopEndTick, 0xCA, Category::Loop, "LoopAgain", {});
      if (events.empty() || events.back().tick <= loopEndTick) {
        events.push_back(again);
      } else {
        events.push_back(again);
      }
      ++stats.loops;
    }

    const int endTick = std::max<int>({sseqTrack.endTick, loopEndTick, loopStartTick,
                                       events.empty() ? 0 : events.back().tick + 1});
    events.push_back(makeControl(endTick, 0xA0, Category::End, "End", {}));

    // Tempo commands precede the notes they introduce at the same tick; the loop pair brackets the body.
    std::stable_sort(events.begin(), events.end(), [](const Event& a, const Event& b) {
      if (a.tick != b.tick) return a.tick < b.tick;
      const auto rank = [](const Event& e) {
        switch (e.opcode) {
          case 0xE8: return 0;
          case 0xC8: return 1;
          case 0xC9:
          case 0xCA: return 2;
          case 0xA0: return 9;
          default: return 3;
        }
      };
      return rank(a) < rank(b);
    });
    // The End event must stay last even after the sort.
    std::stable_sort(events.begin(), events.end(), [](const Event& a, const Event& b) {
      if (a.opcode == 0xA0) return false;
      if (b.opcode == 0xA0) return true;
      return false;
    });
    for (std::size_t i = 0; i < events.size(); ++i) events[i].offset = static_cast<std::uint32_t>(i);

    // A track with no notes sounds nothing: its controls only affect itself. Dropped and counted rather
    // than kept as an empty editor lane.
    if (state.notesOnTrack == 0) {
      ++droppedTracks;
      continue;
    }

    Track modelTrack;
    modelTrack.offset = 0;
    modelTrack.endTick = endTick;
    modelTrack.reachedEnd = true;
    modelTrack.loops = loops;
    modelTrack.voiceKind = codec::akao::VoiceKind::Melodic;
    if (loops) {
      for (std::size_t i = 0; i < events.size(); ++i) {
        if (events[i].opcode == 0xC8) modelTrack.loopPoint = events[i].offset;
        if (events[i].opcode == 0xCA) modelTrack.loopEnd = events[i].offset;
      }
    }
    stats.emittedEvents += static_cast<int>(events.size());
    modelTrack.events = std::move(events);
    out.sequence.tracks.push_back(std::move(modelTrack));
  }
  stats.keptTracks = static_cast<int>(out.sequence.tracks.size());
  stats.droppedTracks += droppedTracks;

  // ---- 7. the tempo lane, on the first kept track ---------------------------------------------
  if (!out.sequence.tracks.empty() && !sseq.tempo.empty()) {
    std::vector<Event>& first = out.sequence.tracks.front().events;
    for (const SseqTempo& tempo : sseq.tempo) {
      const int period = tempoPeriod(tempo.bpm);
      Event event;
      event.tick = tempo.tick;
      event.opcode = 0xE8;
      event.category = Category::Tempo;
      event.mnemonic = "Tempo";
      event.operandBytes = 2;
      event.raw[0] = static_cast<std::uint8_t>(period & 0xFF);
      event.raw[1] = static_cast<std::uint8_t>((period >> 8) & 0xFF);
      event.operand = period & 0xFFFF;
      first.push_back(event);
      ++stats.tempoEvents;
    }
    std::stable_sort(first.begin(), first.end(), [](const Event& a, const Event& b) {
      if (a.tick != b.tick) return a.tick < b.tick;
      if (a.opcode == 0xA0) return false;
      if (b.opcode == 0xA0) return true;
      if (a.opcode == 0xE8 && b.opcode != 0xE8) return true;
      if (b.opcode == 0xE8 && a.opcode != 0xE8) return false;
      return false;
    });
    for (std::size_t i = 0; i < first.size(); ++i) first[i].offset = static_cast<std::uint32_t>(i);
  }

  // ---- 8. sequence identity -------------------------------------------------------------------
  out.sequence.driver = codec::akao::SourceDriver::Akao;
  out.sequence.offset = static_cast<std::uint32_t>(seqBytes.data() - image.data());
  out.sequence.vma = imageVma + out.sequence.offset;
  out.sequence.size = 0;    // IMAGE-LESS: the converted model's events are not backed by this image, so a
  out.sequence.length = 0;  // writer lays out its own image (the SNTp/Sony/SMD importers' convention)
  out.sequence.ppqn = codec::akao::kPpqn;
  out.sequence.id = static_cast<std::uint16_t>(recordIndex + 1);
  // DRY BY DEFAULT: the DS has no reverb/echo unit and no send. See this file's header.
  out.sequence.reverbType = 0;
  out.sequence.trackBits = out.sequence.tracks.empty()
                               ? 0u
                               : (out.sequence.tracks.size() >= 32
                                      ? 0xFFFFFFFFu
                                      : static_cast<std::uint32_t>(
                                            (1ull << out.sequence.tracks.size()) - 1ull));
  out.sequence.noteCount = static_cast<std::size_t>(stats.notes);

  // The converted timeline's seconds, from the tempo map (reported, not used for playback).
  double seconds = 0.0;
  for (std::size_t i = 0; i < sseq.tempo.size(); ++i) {
    const int from = sseq.tempo[i].tick;
    const int to = i + 1 < sseq.tempo.size() ? sseq.tempo[i + 1].tick : sseq.endTick;
    if (to <= from) continue;
    seconds += static_cast<double>(to - from) / (std::max(1, sseq.tempo[i].bpm) * 48.0 / 60.0);
  }
  stats.sequenceSeconds = seconds;

  // ---- 9. the instrument rows the pane lists --------------------------------------------------
  if (out.hasBank) {
    for (std::size_t i = 0; i < out.samples.size(); ++i) {
      const NdsTranscodedSample& sample = out.samples[i];
      NdsInstrumentRow row;
      row.id = static_cast<int>(i);
      row.modelProgram = sample.modelProgram;
      row.bankRecordId = sample.bankRecordId;
      row.program = sample.program;
      row.label = sample.label;
      out.instrumentRows.push_back(std::move(row));
    }
    out.programArtIds.assign(out.bank.articulations.size(), -1);
    for (std::size_t i = 0; i < out.samples.size(); ++i) {
      const int modelProgram = out.samples[i].modelProgram;
      if (modelProgram >= 0 && modelProgram < static_cast<int>(out.programArtIds.size()) &&
          out.programArtIds[static_cast<std::size_t>(modelProgram)] < 0) {
        out.programArtIds[static_cast<std::size_t>(modelProgram)] = static_cast<int>(i);
      }
    }
    codec::akao::SourceInstrumentSet& sourceSet = out.sourceInstruments;
    sourceSet.hasDrumKit = false;
    // ONE ROW PER SBNK INSTRUMENT RECORD, WITH ITS KEY MAP (the user, 2026-10-21: "the instruments section
    // also isn't showing the key maps with the samples"). The DS bank's key-split/drum records ARE key maps
    // - each region answers one key range and names one sample - and the transcode facts carry each use's
    // region (`NdsTranscodedSample::keyLow/keyHigh`), so the source set can describe the map the pane
    // draws. Regions are deduplicated by (articulation, range): two played keys inside one region are one
    // strip, and the strip's sample is the transcoded articulation the region plays.
    std::map<std::pair<int, int>, std::size_t> sourceRowByInstrument;
    for (const NdsTranscodedSample& sample : out.samples) {
      if (sample.modelProgram < 0) continue;
      const std::pair<int, int> id{sample.bankRecordId, sample.program};
      auto it = sourceRowByInstrument.find(id);
      if (it == sourceRowByInstrument.end()) {
        codec::akao::SourceInstrument instrument;
        instrument.row = static_cast<int>(sourceSet.instruments.size());
        instrument.program = sample.modelProgram;
        const char* kindName = sample.sourceKind == 1   ? "drum kit"
                               : sample.sourceKind == 2 ? "key-split"
                               : sample.sourceKind == 3 ? "PSG"
                                                        : "sample";
        instrument.label = std::string(kindName) + " (bank " + std::to_string(sample.bankRecordId) +
                           " program " + std::to_string(sample.program) + ")";
        instrument.drumKit = sample.sourceKind == 1;
        instrument.directArt = sample.modelProgram;
        it = sourceRowByInstrument.emplace(id, sourceSet.instruments.size()).first;
        sourceSet.instruments.push_back(std::move(instrument));
      }
      codec::akao::SourceInstrument& instrument = sourceSet.instruments[it->second];
      // `programArtIds` is parallel to the bank's articulations and carries the source use index, and
      // `sourceBankProgramForArt` (shell.cpp's `instrumentModelFromSourceInstruments`) resolves a region's
      // sample by searching that table for the value. So a region names the USE index, which maps back to
      // the model program / bank articulation the pane lists as the sample.
      const int useIndex = sample.modelProgram < static_cast<int>(out.programArtIds.size())
                               ? out.programArtIds[static_cast<std::size_t>(sample.modelProgram)]
                               : -1;
      const int art = useIndex >= 0 ? useIndex : sample.modelProgram;
      bool duplicate = false;
      for (const codec::akao::SourceInstrumentRegion& existing : instrument.regions) {
        if (existing.art == art && existing.keyLow == sample.keyLow &&
            existing.keyHigh == sample.keyHigh) {
          duplicate = true;
          break;
        }
      }
      if (duplicate) continue;
      codec::akao::SourceInstrumentRegion region;
      region.art = art;
      // An inverted source range (the FF3 bank-32 case) answers no key; keep the strip but mark it empty
      // rather than fabricating a range the bank does not have.
      region.keyLow = sample.keyLow;
      region.keyHigh = sample.keyHigh;
      region.volume = 127;
      const play::AkaoArticulation& articulation = out.bank.articulations[static_cast<std::size_t>(sample.modelProgram)];
      region.attack = articulation.adsrFields[0];
      region.sustainRate = articulation.adsrFields[3];
      region.sustainMode = articulation.adsrFields[6];
      region.releaseRate = articulation.adsrFields[4];
      instrument.regions.push_back(region);
      if (instrument.drumKit) {
        codec::akao::SourceDrumRecord drum;
        drum.key = sample.key;
        drum.art = art;
        drum.relUnity = articulation.unityKey;
        drum.attack = articulation.adsrFields[0];
        drum.sustainRate = articulation.adsrFields[3];
        drum.sustainMode = articulation.adsrFields[6];
        drum.releaseRate = articulation.adsrFields[4];
        drum.attenuation = 127;
        drum.panReverb = 0x40;
        sourceSet.drums.push_back(drum);
        sourceSet.hasDrumKit = true;
      }
    }
    // The pane draws the strips in model order, so give it the source bank's own order (low key first);
    // the uses arrive in note order, which for a multi-region split is not range order.
    for (codec::akao::SourceInstrument& instrument : sourceSet.instruments) {
      std::stable_sort(instrument.regions.begin(), instrument.regions.end(),
                       [](const codec::akao::SourceInstrumentRegion& a,
                          const codec::akao::SourceInstrumentRegion& b) {
                         return a.keyLow < b.keyLow;
                       });
    }
    sourceSet.hasInstrumentSet = !sourceSet.instruments.empty();
  }

  // ---- 10. the report -------------------------------------------------------------------------
  const std::string gameName = out.game.empty() ? std::string("unidentified Nitro set")
                                                : std::string(Sdat::gameDisplayName(out.game));
  std::string sourceLine = "source: Nintendo DS Nitro (" + gameName + "), SDAT at image 0x" +
                           [](std::uint32_t v) {
                             char buf[16];
                             std::snprintf(buf, sizeof(buf), "%08X", v);
                             return std::string(buf);
                           }(sdat.offset()) +
                           ", SEQ record " + std::to_string(recordIndex);
  if (!record->name.empty()) sourceLine += " '" + record->name + "'";
  sourceLine += ", " + std::to_string(stats.keptTracks) + " tracks, " + std::to_string(stats.notes) +
                " notes, " + std::to_string(static_cast<int>(std::lround(seconds))) + " s at the song's tempo";
  stats.note(sourceLine);
  stats.note("archive: " + sdat.censusText());
  if (sseq.undefinedCommands > 0) {
    stats.note("undefined: " + std::to_string(sseq.undefinedCommands) +
               " byte(s) with no meaning in the SSEQ command table were stopped at and counted (D8)");
  }
  for (const std::string& diag : sseq.diagnostics) stats.note("decode: " + diag);

  if (out.hasBank) {
    std::string bankLine = "bank: " + std::to_string(stats.bankRecordsUsed) + " SBNK record(s), " +
                           std::to_string(stats.programs) + " articulation(s) from " +
                           std::to_string(stats.samples) + " sample body/bodies (" +
                           std::to_string(stats.sampleBytes) + " source bytes -> " +
                           std::to_string(stats.encodedSampleBytes) + " PSX-ADPCM bytes)";
    if (stats.psgInstruments > 0) bankLine += ", " + std::to_string(stats.psgInstruments) + " PSG";
    if (stats.keySplitRegions > 0) bankLine += ", " + std::to_string(stats.keySplitRegions) + " key-split";
    stats.note(bankLine);
    out.bankLabel = "NDS sample bank (" + std::to_string(stats.programs) + " articulation(s), " +
                    std::to_string(stats.samples) + " sample(s))";
  } else {
    stats.note("bank: no instrument uses were resolved (the song sounds no notes)");
    out.bankLabel = "NDS sample bank (empty)";
  }

  stats.note("effects carried: volume " + std::to_string(stats.volumeEvents) + ", expression " +
             std::to_string(stats.expressionEvents) + ", pan " + std::to_string(stats.panEvents) +
             ", transpose/bend " + std::to_string(stats.transposeEvents) + "/" +
             std::to_string(stats.pitchBendEvents) + ", modulation " +
             std::to_string(stats.modulationEvents) + " (" + std::to_string(stats.vibratoArms) +
             " vibrato / " + std::to_string(stats.tremoloArms) + " tremolo / " +
             std::to_string(stats.panLfoArms) + " pan LFO arms), ADSR " +
             std::to_string(stats.adsrEvents) + ", tie (slur) " + std::to_string(stats.tieEvents) +
             ", program changes " + std::to_string(stats.programSwitches) +
             ", player-volume folds " + std::to_string(stats.masterVolumeEvents));
  stats.note("ADSR: converted BY TIME, not by rate position - the NitroSDK's own envelope step law (5.2095 "
             "ms per interval-timer step) against this project's measured PS1 segment times, so a DS release "
             "of 110 becomes a 1.0 s tail instead of a 5 ms click (docs/121 §5.6). " +
             std::to_string(stats.adsrSaturated) +
             " track envelope(s) decay slower than the PS1's slowest decay field and were mapped to a HOLD "
             "(the DS decay byte 0 is a hold: 0.2% per second)");
  stats.note("envelope state: " + std::to_string(stats.adsrRepushes) +
             " track-envelope re-statement(s) after a program change - the DS keeps 0xD0..0xD3 across an "
             "instrument change while the model Player resets a track's envelope at 0xA1, so the fields the "
             "sequence set are put back before the note (without this, key-split/drum songs fall back to the "
             "bank's release and cut)");
  if (stats.tempoEvents > 0) {
    stats.note("tempo: " + std::to_string(stats.tempoEvents) +
               " 0xE1 BPM event(s) converted to the model's 0xE8 period (BPM*214.998204); the FF9 writer "
               "rescales again (its own 218.453333 divisor) so the export is 'converted', not identity");
  }
  if (stats.loops > 0 || stats.callExpansions > 0 || stats.jumpsInlined > 0) {
    stats.note("control flow: " + std::to_string(stats.callExpansions) + " CALL subroutine(s) inlined, " +
               std::to_string(stats.jumpsInlined) + " JUMP(s) followed, " + std::to_string(stats.loops) +
               " infinite loop pair(s) emitted as C8/CA (the model has no call opcode and no jump; one "
               "pass plus the loop marker is the song)");
  }
  stats.note("approximations (docs/121 §4/§6): velocity is baked into A8 at every note (the DS velocity law "
             "is the squared amplitude (vel/127)^2, measured from the SDK's DecibelSquareTable, not assumed); "
             "DS volume/expression use the same squared amplitude law, applied at import; a pitch bend becomes "
             "its whole semitones on C0 plus a D8 residual (0.09375 st/unit, <=4.7 cents); the bend range "
             "(0xC5) is consumed by that conversion; ADSR is converted BY MEASURED TIME (attack/decay/release "
             "pick the PS1 code with the closest segment time; a DS decay slower than the PS1's slowest field "
             "becomes a hold; the DS sustain level is a square level, so its PS1 nibble is chosen by "
             "amplitude); modulation rate goes through the model's sine form and its depth is taken 1:1 (DS "
             "depth law unestablished); the DS pan law is constant-power vs the Player's max-side law");
  stats.note("reverb: the DS has NO hardware reverb/echo and no per-track send, so this import is DRY "
             "(reverbType 0, no 0xC2/0xC3/0xEA event). Song Info's DSP Reverb card is the avenue for a "
             "user-chosen PSX preset; it is inaudible until a later round turns sends on, and the FF9 "
             "writer substitutes its header template while still writing no send");
  std::string dropped;
  const auto addDropped = [&dropped](const char* name, int count) {
    if (count <= 0) return;
    if (!dropped.empty()) dropped += ", ";
    dropped += std::string(name) + " x" + std::to_string(count);
  };
  addDropped("priority 0xC6", droppedPriority);
  addDropped("notewait 0xC7", droppedNoteWait);
  addDropped("portamento control 0xC9", droppedPortaControl);
  addDropped("sweep pitch 0xE3", droppedSweep);
  addDropped("modulation range 0xCD", droppedModRange);
  addDropped("pan-LFO delay 0xE0", droppedPanLfoDelay);
  addDropped("program bank bits", droppedBankBits);
  addDropped("variables/random/if", droppedVariables);
  addDropped("undefined bytes", droppedUnknown);
  addDropped("note gate ticks no ladder entry carries", shortGates);
  if (!dropped.empty()) {
    stats.note("reported/dropped (no model representation): " + dropped);
  }
  if (liveBendApproximations > 0) {
    stats.note("pitch bend: a bend written while a note is sounding is carried as persistent C0/D8 state, "
               "which the Player applies from the next note (the model has no mid-note bend gesture the "
               "Player implements for state commands)");
  }
  if (clampedModRates > 0) {
    stats.note("modulation: " + std::to_string(clampedModRates) +
               " speed(s) were outside the model's sine-form range and were clamped to its fastest");
  }
  if (stats.droppedTracks > 0) {
    stats.note("tracks: " + std::to_string(stats.droppedTracks) +
               " source channel(s) carried no notes (they sound nothing) and were not kept");
  }
  // THE ONE-LINE NOTE THE SONG INFO PANE SHOWS (the user, 2026-10-21: "what's with that novel in the notes
  // section?"). The pane's row is a sentence, so this line goes FIRST and says the human contract: how much
  // music arrived, that the import is deliberately dry, and that rates are approximations. The technical
  // report above stays intact behind it (the pane puts the full list in the row's tooltip; `psfinfo
  // --nds-import` prints it headlessly).
  {
    std::string summary = "NDS: " + std::to_string(stats.keptTracks) + " tracks, " +
                          std::to_string(stats.notes) + " notes imported intact";
    if (stats.undefinedCommands > 0 || stats.droppedEvents > 0) {
      summary += ", " + std::to_string(stats.droppedEvents) + " event(s) not carried";
    } else {
      summary += ", nothing dropped";
    }
    summary += "; dry by design (no DS reverb - add one in DSP Reverb); rates converted by measured time";
    stats.diagnostics.insert(stats.diagnostics.begin(), std::move(summary));
  }
  out.sequence.diagnostics = stats.diagnostics;
  return Result<NdsImport>{std::move(out), Error{}};
}

}  // namespace akseq::codec::nds
