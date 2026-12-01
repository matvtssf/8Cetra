// The model → target codec for an imported NES song — see nes_to_akao.h for the opcode vocabulary
// and for why this exists (docs/40 §3, docs/39 §6.3 and §7).

#include "akseq/base/debug_env.h"
#include "akseq/codec/nes/nes_to_akao.h"
// `kPitchSlideMnemonic`: the landed `PitchSlide` event's name, declared once beside the landing contract
// it belongs to (nes_hub.h), so the producer and this consumer cannot drift apart.
#include "akseq/codec/nes/nes_hub.h"

// kNesCpuHz: the 2A03's CPU clock, the APU's own time base (docs/35 1.1), declared with the bank's voice
// laws because this table is the same fact applied to the noise channel.
#include "akseq/codec/nes/nes_bank.h"
#include "akseq/chip/spu_reverb.h"  // reverbPresetForType: the preset name a reverbType stands for

#include <algorithm>
#include <cmath>
#include <numeric>

namespace akseq::codec::nes {
namespace {

using akseq::codec::akao::Category;
using akseq::codec::akao::deltaTimeTable;
using akseq::codec::akao::Event;
using akseq::codec::akao::SourceDriver;
using akseq::codec::akao::Track;
using akseq::codec::akao::VoiceKind;

// The AKAO VERSION_1_0 opcodes this codec emits (akao_seq.cpp's own table is the authority).
constexpr std::uint8_t kOpEnd = 0xA0;
constexpr std::uint8_t kOpProgramChange = 0xA1;
constexpr std::uint8_t kOpVolume = 0xA3;
constexpr std::uint8_t kOpOctave = 0xA5;
constexpr std::uint8_t kOpNoiseClock = 0xAC;
constexpr std::uint8_t kOpNoiseOn = 0xC4;
// `0xC2 ReverbOn`: one halfword in the sequence header selects the PRESET, and this opcode is what lets a track
// into the reverb — the two together are "reverb on for this track", which is what the player requires.
constexpr std::uint8_t kOpReverbOn = 0xC2;
// `0xEA ReverbDepth`: the WORD that decides how much of a voice feeds the effect. `0xC2` only lets a track IN,
// and a voice at depth 0 is switched on and contributes nothing — the user's *"their reverb do not play"*. The
// value is the driver's own: FF7PSF/101 The Prelude.minipsf writes this opcode as `depth 10240` (docs/11 44.8),
// and this import wrote it nowhere.
constexpr std::uint8_t kOpReverbDepth = 0xEA;
constexpr std::int32_t kReverbDepthValue = 10240;
// `0xA8 Expression`: the per-voice SCALE the driver bends. The driver's own files use it on most tracks (values
// 16..66 in the control, docs/11 44.8) and this import wrote it nowhere while stamping `0xA3 Volume` per note -
// 150 times on the busiest track, where the driver's own files set volume ONCE per track. A NES volume macro is a
// level over time, which is what expression is for; `0xA3` is the track's own volume and belongs at its head.
constexpr std::uint8_t kOpExpression = 0xA8;
// `0xA9 ExpressionFade`: a RAMP from the level in force to a new one over N ticks. This is the idiom the driver's
// own files use for a curve - 5-6 `A8` plus 8-44 `A9` per track (docs/11 44.15) - where this import stamped up to
// 150 instant `A8` sets on a single track. `raw[0]` is the duration in ticks and `raw[1]` the target level.
constexpr std::uint8_t kOpExpressionFade = 0xA9;
constexpr std::uint8_t kOpNoiseOff = 0xC5;
constexpr std::uint8_t kOpLoopStart = 0xC8;
constexpr std::uint8_t kOpLoopUntil = 0xC9;
// `0xA4 PitchSlide`: `raw[0]` is the length in ticks (0 means 256) and `raw[1]` the SIGNED semitones the
// glide lands on. The NES sources' slides land here — a pitch envelope whose offsets do not average out
// over its cycle, and FF3's `$F8` hardware sweep (nes_hub.cpp's `pitchSlidesForNote` and
// `landSweepSlide` carry the laws). It is the same opcode FF6's `$C8` converts to and the one the
// player's `PitchSlide` cue, the piano roll's note bends and the Pitch Wheel effect lane all read.
constexpr std::uint8_t kOpPitchSlide = 0xA4;
constexpr std::uint8_t kOpVibrato = 0xB4;
constexpr std::uint8_t kOpVibratoDepth = 0xB5;
constexpr std::uint8_t kOpVibratoOff = 0xB6;
constexpr double kAkaoVibratoRate1Hz = 6.25;
constexpr std::uint8_t kOpSlurOn = 0xCC;
constexpr std::uint8_t kOpSlurOff = 0xCD;
// LEGATO, NOT SLUR — the switch this codec opens every NES track with when the target has it. See
// `NesTargetOptions::legatoMode` (nes_to_akao.h) and config/driver.h's `legatoMode` for the evidence:
// legato suppresses the driver's per-note cut and still re-attacks; slur suppresses the cut by never
// re-attacking, which is what made the NES volume macros inaudible when this codec used it.
constexpr std::uint8_t kOpLegatoOn = 0xD0;
constexpr std::uint8_t kOpLegatoOff = 0xD1;
constexpr std::uint8_t kOpTempo = 0xE8;

// The note/rest/tie byte ranges: a note is `pitchClass * 11 + deltaIndex`, and the tie and rest
// families repeat that delta index (akao_seq.cpp's `op >= 0x84` / `op >= 0x8F` split).
constexpr std::uint8_t kTieBase = 0x84;
constexpr std::uint8_t kRestBase = 0x8F;

// `0xA2 NextNoteLength`: ONE operand, and it is the delta of the NEXT note-like byte - a note, a tie or
// a rest - whatever length code that byte carries (akao_seq.cpp: `useOneTime` -> `delta = oneTimeDeltaTime`).
constexpr std::uint8_t kOpNextNoteLength = 0xA2;

// The FF7 drum rule's base: on a percussion track the note byte selects a record in octave 2
// (`kDrumOctave * 12 + op / 11`). WHICH record is the per-song instrument map's decision (Phase 2),
// so this codec names the first one and tallies that the choice is outstanding.
constexpr int kDrumKey = 24;

// WHETHER A SPAN IS A SUM OF DELTA-TABLE ENTRIES. The table is {192,96,48,24,12,6,3,32,16,8,4}, and 3 and
// 4 between them make every value from 6 upwards, so the spans NO sum reaches are exactly 1, 2 and 5.
bool spanIsTableSum(std::int32_t ticks) noexcept {
  return ticks == 3 || ticks == 4 || ticks >= 6;
}

// THE TABLE ENTRIES THAT SUM TO `ticks`, in the order they are written - EMPTY when no sum exists.
//
// NOT "the largest entry that still fits". That greedy is wrong exactly where it matters: 18 takes 16
// and is left holding 2, which is no entry at all, so the span came out two ticks short and the remainder
// went to `ticksNotRepresentable` - although 18 is 12 + 6. Measured over the three ROMs before this
// function existed: 2,522 ticks in 28 songs, the very first notes of FF1's Prelude among them (18 written,
// 16 played, in both of its tracks). Each piece is now chosen so that what it LEAVES is itself writable,
// and the same rule finishes the rest: 18 = 12 + 6, 14 = 8 + 6, 10 = 6 + 4, 22 = 16 + 6.
std::vector<int> deltaIndicesFor(std::int32_t ticks) {
  std::vector<int> indices;
  const auto table = deltaTimeTable();
  std::int32_t remaining = ticks;
  while (remaining > 0) {
    int chosen = -1;
    std::int32_t chosenTicks = 0;
    for (std::size_t i = 0; i < table.size(); ++i) {
      const std::int32_t entry = static_cast<std::int32_t>(table[i]);
      if (entry > remaining || entry <= chosenTicks) continue;
      const std::int32_t left = remaining - entry;
      if (left != 0 && !spanIsTableSum(left)) continue;
      chosen = static_cast<int>(i);
      chosenTicks = entry;
    }
    if (chosen < 0) {
      // 1, 2 or 5: the caller writes the span through `0xA2` instead.
      return {};
    }
    indices.push_back(chosen);
    remaining -= chosenTicks;
  }
  return indices;
}

// THE LENGTH CODE A CUED BYTE CARRIES. The cue's operand is the delta the driver plays, so the byte's own
// code is never read; it is still kept as close to the truth as the table allows - the longest entry that
// does not exceed the span, or the shortest one when the span is below them all - so that a reader which
// ignores `0xA2` is one tick out rather than a whole note out.
int nearestDeltaIndexFor(std::int32_t ticks) {
  const auto table = deltaTimeTable();
  int below = -1;
  std::int32_t belowTicks = 0;
  std::size_t smallest = 0;
  for (std::size_t i = 0; i < table.size(); ++i) {
    const std::int32_t entry = static_cast<std::int32_t>(table[i]);
    if (entry <= ticks && entry > belowTicks) {
      below = static_cast<int>(i);
      belowTicks = entry;
    }
    if (entry < static_cast<std::int32_t>(table[smallest])) smallest = i;
  }
  return below >= 0 ? below : static_cast<int>(smallest);
}

Event controlEvent(std::uint8_t opcode, const char* mnemonic, std::int32_t tick,
                   std::int32_t operand, std::uint8_t operandBytes, std::uint8_t operand1 = 0,
                   std::uint8_t operand2 = 0, std::uint8_t operand3 = 0) {
  Event event;
  event.opcode = opcode;
  event.category = Category::Control;
  event.mnemonic = mnemonic;
  event.tick = tick;
  event.operand = operand;
  event.operandBytes = operandBytes;
  event.raw[0] = operand1;
  event.raw[1] = operand2;
  event.raw[2] = operand3;
  return event;
}

// =============================================================================================
// THE ONE-FRAME NOTE, WRITTEN AS THE NOTE IT IS
// =============================================================================================
//
// A NES tick is two master ticks, so a note the ROM wrote with length code $F - ONE frame, a sixteenth of
// a beat - is a two-tick note, and the delta table has no entry below three. `emitSpan` used to give up on
// such a span and count it, which SILENCED a gesture these engines lean on: FF3's grace notes - "Elia, the
// Maiden of Water" writes `rest 3 | rest 2 | G 1 | F 12`, a G one frame long slurring into the F after it,
// in both squares - and FF2's one-frame arpeggio in "Sound Effect 5" (52 of them back to back). The user's
// report was exactly that: "a little trill slur at the beginning of some notes, however our interpretation
// of it seems to have it missing". Measured before the cue: 129 notes in 11 songs (FF2 60, FF3 69), every
// one absent from the target the app plays and from the exported bytes.
//
// THE FORMAT WRITES THE SPAN, and writes it exactly. `0xA2 NextNoteLength` followed by the note byte sets
// that byte's delta to the operand: the decoder resolves it (`useOneTime`), the encoder's own filler has
// used the same pair for a 1-, 2- or 5-tick gap since the decay round (akao_encode.cpp's `pushFiller`),
// and the real FF7 corpus carries 15,307 of them. So nothing is approximated, borrowed from a neighbour or
// moved to a coarser grid here (docs/126 §2.4 doubles the SFX grid because that path was written before
// this cue): the grace note lands on its own tick with its own two ticks, and every note after it is where
// the ROM put it.
//
// THE NOTE'S ATTACK IS STILL THE NOTE'S. The hub writes a note's level on the note's own tick (nes_hub.cpp),
// the cue is pushed on that tick immediately before the byte, and the codec's cursor is still there - so
// the expression set, the cue and the note are one same-tick cluster, in that order.

// The cue for a byte of `ticks` on `tick`.
Event nextNoteLengthCue(std::int32_t tick, std::int32_t ticks) {
  return controlEvent(kOpNextNoteLength, "NextNoteLength", tick, ticks, 1,
                      static_cast<std::uint8_t>(ticks));
}

// THE BYTE THAT CARRIES A SPAN NO SUM REACHES (1, 2 or 5 ticks): the cue, then the family's byte with the
// nearest length code. Returns how many events were added, always two.
int emitCuedSpan(std::vector<Event>& out, std::int32_t tick, int ticks, int family, Category category,
                 const char* mnemonic, NesTargetTally& tally) {
  Event event;
  event.tick = tick;
  event.operandBytes = 0;
  event.opcode = static_cast<std::uint8_t>(family + nearestDeltaIndexFor(ticks));
  event.category = category;
  event.mnemonic = mnemonic;
  event.deltaTime = ticks;
  event.duration = ticks;
  out.push_back(nextNoteLengthCue(tick, ticks));
  out.push_back(event);
  ++tally.nextNoteLengthCues;
  return 2;
}

// Emit a span of `ticks` as TIES ONLY, with no note and no rest: the bytes that EXTEND a note which is
// already sounding. This is what an FF1 square channel's rest becomes (`nes_hub.cpp`'s rest branch):
// docs/36 §2.4, a rest cannot silence a square - `Music_ApplyLength_Rest` does not reset the envelope
// position, so the hardware keeps the tone and its volume macro running through it. AKAO's tie byte is
// the same instruction: same voice, no re-attack, clock advanced. Returns the number of tie bytes.
int emitTieSpan(std::vector<Event>& out, std::int32_t tick, int ticks, NesTargetTally& tally) {
  if (ticks <= 0) return 0;
  const std::vector<int> indices = deltaIndicesFor(ticks);
  if (indices.empty()) {
    emitCuedSpan(out, tick, ticks, kTieBase, Category::Tie, "Tie", tally);
    ++tally.ties;
    return 1;
  }
  std::int32_t at = tick;
  for (const int index : indices) {
    const std::int32_t used = static_cast<std::int32_t>(deltaTimeTable()[static_cast<std::size_t>(index)]);
    Event event;
    event.tick = at;
    event.operandBytes = 0;
    event.opcode = static_cast<std::uint8_t>(kTieBase + index);
    event.category = Category::Tie;
    event.mnemonic = "Tie";
    event.deltaTime = used;
    event.duration = used;
    out.push_back(event);
    ++tally.ties;
    at += used;
  }
  return static_cast<int>(indices.size());
}

// Emit a span of `ticks` as one note (or rest) plus as many ties as the delta table needs. Returns
// the number of tie bytes emitted. Every span is written in full: a sum of table entries, or - for the
// three the table cannot sum - a `0xA2` cue (see `emitCuedSpan`).
int emitSpan(std::vector<Event>& out, std::int32_t tick, int ticks, int pitchClass, int key,
             bool isRest, std::uint32_t sourceBinding, NesTargetTally& tally) {
  if (ticks <= 0) return 0;
  const std::vector<int> indices = deltaIndicesFor(ticks);
  if (indices.empty()) {
    if (isRest) {
      emitCuedSpan(out, tick, ticks, kRestBase, Category::Rest, "Rest", tally);
      ++tally.rests;
    } else {
      // The cue goes first, on the note's own tick; the byte that follows is the note.
      Event event;
      event.tick = tick;
      event.operandBytes = 0;
      event.opcode = static_cast<std::uint8_t>(pitchClass * 11 + nearestDeltaIndexFor(ticks));
      event.category = Category::Note;
      event.mnemonic = "Note";
      event.key = key;
      event.duration = ticks;
      event.target = sourceBinding;  // the landed model event, for the note tools' binding
      event.deltaTime = ticks;
      out.push_back(nextNoteLengthCue(tick, ticks));
      out.push_back(event);
      ++tally.notes;
      ++tally.nextNoteLengthCues;
    }
    return 0;
  }
  std::int32_t at = tick;
  bool first = true;
  for (const int index : indices) {
    const std::int32_t used = static_cast<std::int32_t>(deltaTimeTable()[static_cast<std::size_t>(index)]);
    Event event;
    event.tick = at;
    event.operandBytes = 0;
    if (isRest) {
      // A rest longer than the largest delta entry is TWO rests, never a rest plus a tie: a tie
      // extends the sounding NOTE, and there is no note in a rest.
      event.opcode = static_cast<std::uint8_t>(kRestBase + index);
      event.category = Category::Rest;
      event.mnemonic = "Rest";
      ++tally.rests;
    } else if (first) {
      event.opcode = static_cast<std::uint8_t>(pitchClass * 11 + index);
      event.category = Category::Note;
      event.mnemonic = "Note";
      event.key = key;
      event.duration = used;
      event.target = sourceBinding;  // the landed model event, for the note tools' binding
      ++tally.notes;
    } else {
      event.opcode = static_cast<std::uint8_t>(kTieBase + index);
      event.category = Category::Tie;
      event.mnemonic = "Tie";
      event.duration = used;
      ++tally.ties;
    }
    event.deltaTime = used;
    // AKAO's delta IS the written span (the driver's own -2 cut is the player's), so a slur keeps
    // the note sounding for all of it.
    out.push_back(event);
    at += used;
    first = false;
  }
  return static_cast<int>(indices.size()) - 1;
}

// THE 2A03's SIXTEEN NOISE PERIODS, in CPU cycles per LFSR step, and the SPU clock nearest each.
//
// This replaces `clamp(periodCode / 3, 0, 4)` — five LINEAR buckets — which was the noise-pitch bug the
// user reported: "our synthesized noise doesn't match the pitch of the NES noise pitch ... the noise pitch
// needs to be calibrated to the 2A03 when these import". Measured against the true rates, that mapping is
// out by 20425 cents on code 0 and never better than ~300 anywhere, because the NES's periods are not
// linear and the SPU's rates are not linear either.
//
// What the SPU offers (spu_noise.h): the clock is SPUCNT bits 8..13 and the rate is
// kSpuNativeRate * 2^((clock >> 2) - 15), so only SIXTEEN rates exist and they are an OCTAVE apart. The
// 2A03's sixteen periods are not octave-spaced, so an exact match for all of them is impossible through
// the shared generator: this picks the nearest reachable rate in log frequency and the caller records the
// residual. Two codes are genuinely unreachable in the other direction — the NES's fastest noise is
// 178977 Hz and the SPU's fastest is 44100 Hz — and those clamp to the SPU's maximum.
constexpr int kNesNoisePeriods[16] = {4,   8,   16,  32,   64,   96,   128,  160,
                                      202, 254, 380, 508,  762,  1016, 2034, 4068};
constexpr double kSpuNoiseMaxHz = 44100.0;  // kSpuNativeRate: the rate at clock 60..63

// FF1's tempo is a LENGTH-TABLE selector (`$F9-$FE`), not a BPM, and its tick is a video frame with
// no divider (docs/36 §3). The import's tick scale is two master ticks per frame, so the target's
// tempo is a CONSTANT and every change of speed rides in the emitted durations — which is exactly
// what the length tables already carry. This is that constant: a frame is 1/120.1976 s of master
// tick, and PPQN 48 makes that 150.25 BPM.
constexpr int kNesFrameLawBpm = 150;

// THE TEMPO OPERAND'S LAW, and it is the PLAYER'S rather than a document's (player.cpp, the tempo-map
// comment): an AKAO tempo operand is a 16-bit period, and
//
//     bpm = 60 / (ppqn * (65536 / tempo) * (freq / clock))     ->  at ppqn 48,  bpm = tempo * 0.0046512
//
// so the operand for a wanted BPM is `bpm / 0.0046512`, about `bpm * 215`. THIS WAS WRONG ONCE: the
// codec used `60000000 / (bpm * 48)` from docs/24 §5, which is 4x too slow — every imported NES song
// played at a quarter of its speed. The player's own comment records that the same mistake was made
// and fixed for the FF7 songs ("Songs with a tempo event played at the wrong speed entirely"), which
// is why the law is quoted from there and not from the doc.
constexpr double kTempoOperandPerBpm = 1.0 / 0.0046512;

// The operand a wanted BPM needs, clamped to the 16-bit field the opcode carries.
std::uint16_t tempoOperandFor(int bpm) {
  const double operand = static_cast<double>(std::max(1, bpm)) * kTempoOperandPerBpm;
  const long rounded = std::lround(operand);
  return static_cast<std::uint16_t>(std::clamp<long>(rounded, 1, 65535));
}

}  // namespace

// WHICH PROGRAM A NOTE MUST BE PLAYED ON, for a driver with one sample per instrument (docs/60).
// No copy (-1) means the track's own program is right; otherwise the copy's program, chosen as the first
// whose register reach covers the key. A key above every copy's reach still gets the highest copy — the
// caller tallies that it will pin, because ship-and-forget would hide the residue.
[[nodiscard]] NesHighChoice nesHighChoiceForKey(const NesHighPrograms& high, int voice,
                                               int key) noexcept {
  NesHighChoice choice;
  if (voice < 0 || voice >= static_cast<int>(high.copies.size())) return choice;
  const std::vector<NesHighCopy>& copies = high.copies[static_cast<std::size_t>(voice)];
  if (copies.empty()) return choice;
  const int base = high.baseCeiling[static_cast<std::size_t>(voice)];
  if (base < 0 || key <= base) return choice;
  for (const NesHighCopy& copy : copies) {
    if (key <= copy.lastKey) {
      choice.program = copy.program;
      return choice;
    }
  }
  choice.program = copies.back().program;
  choice.aboveAllCopies = true;
  return choice;
}

[[nodiscard]] double nesNoiseHz(int periodCode) {
  const int clamped = std::clamp(periodCode, 0, 15);
  return kNesCpuHz / (2.0 * (static_cast<double>(kNesNoisePeriods[clamped]) + 1.0));
}

// The SPUCNT clock field that comes closest to a period code's rate, in log frequency.
[[nodiscard]] std::uint8_t spuNoiseClockFor(int periodCode) {
  const double hz = nesNoiseHz(periodCode);
  const double steps = 15.0 + std::log2(hz / kSpuNoiseMaxHz);
  const int octave = std::clamp(static_cast<int>(std::lround(steps)), 0, 15);
  return static_cast<std::uint8_t>(octave * 4);  // clock 0, 4, .. 60; the low two bits stay zero
}

// How far the reachable rate is from the one the 2A03 makes, in cents. The caller tallies it so the
// narrowing is visible rather than assumed away.
[[nodiscard]] double spuNoiseErrorCents(int periodCode) {
  const double rate = kSpuNoiseMaxHz * std::pow(2.0, static_cast<double>(spuNoiseClockFor(periodCode)) / 4.0 - 15.0);
  return 1200.0 * std::log2(rate / nesNoiseHz(periodCode));
}

NesTargetSong nesToAkao(const akseq::codec::akao::Sequence& nesSequence,
                        const NesNoiseKeys& keys, const NesTargetOptions& options) {
  NesTargetSong out;
  NesTargetTally& tally = out.tally;
  akseq::codec::akao::Sequence& target = out.sequence;

  target = nesSequence;  // keep the sequence's own header, diagnostics and track count
  target.driver = SourceDriver::Akao;
  target.noteCount = 0;

  if (nesSequence.driver != SourceDriver::Nes) {
    target.diagnostics.push_back(
        "nesToAkao was handed a sequence that is not an imported NES one; its events were left "
        "alone, because converting an AKAO sequence with this codec would corrupt it");
    return out;
  }
  if (options.legatoMode) {
    target.diagnostics.push_back(
        "converted from the NES import's model to AKAO VERSION_1_0 (docs/40 3): a NES note is a channel "
        "write that restarts the envelope and sounds its whole written span, so each track opens with "
        "LegatoOn (0xD0) - the driver keeps the note for the full delta and still re-attacks it, which "
        "is what carries the volume macros");
  } else {
    target.diagnostics.push_back(
        "converted from the NES import's model to an AKAO target whose format has NO legato command "
        "(config/driver.h's legatoMode is false for it): each track opens with SlurOff (0xCD) and every "
        "note loses the driver's 2-tick cut, because slur would keep the span by never re-attacking and "
        "the NES volume macros arrive at the re-attack");
    tally.losses.push_back(
        "the output driver has no legato command (0xD0), so every note sounds 2 ticks shorter than its "
        "written span; slur was not used instead because it removes the re-attack that applies the "
        "volume macros");
  }

  // THE ENDLESS CYCLES, COLLECTED SO THE SHARED WINDOW CAN BE COMPUTED ONCE. A NES channel loops on its
  // own; the transport loops the whole song at one window, so a track whose cycle is a fraction of that
  // window needs its `0xC9` operand FILLED with the repeats that fit — see `the shared window` after the
  // track loop, which is where the counts are decided and where the reason is written out.
  struct EndlessCycle {
    std::size_t track = 0;
    std::size_t event = 0;   // the LoopUntil that closes it, filled in after every track has landed
    std::int32_t length = 0; // master ticks, LoopStart to the close
  };
  std::vector<EndlessCycle> endlessCycles;

  for (std::size_t trackIndex = 0; trackIndex < nesSequence.tracks.size(); ++trackIndex) {
    const Track& source = nesSequence.tracks[trackIndex];
    Track& track = target.tracks[trackIndex];
    const bool percussion = source.voiceKind == VoiceKind::Percussion;
    const bool isNoiseTrack = std::any_of(source.events.begin(), source.events.end(), [](const Event& e) {
      return (e.mnemonic != nullptr && std::string_view(e.mnemonic) == "NoiseOn") || e.opcode == kOpNoiseOn;
    });
    int volumeTrace = 0;
    // The tick this track's cycle opens at, so its length can be measured when it closes.
    std::int32_t loopStartTick = -1;
    track.events.clear();
    track.loops = false;
    track.loopPoint = 0;
    track.loopEnd = 0;
    track.reachedEnd = false;
    ++tally.tracks;

    if (source.events.empty()) {
      track.endTick = 0;
      continue;
    }

    std::int32_t tick = 0;
    int currentOctave = -1;
    // THE TRACK'S CURRENT NES PROGRAM, which is what the transpose column is keyed by: a transpose belongs to
    // the VOICE, and a track can change voice (FF1's channels switch duty mid-song), so the value is carried
    // beside the octave register rather than read once. -1 means no program has been sent yet, and a note
    // before any program is left where the source put it.
    int currentProgram = -1;
    // WHAT THE EMITTED STREAM IS CURRENTLY PLAYING. `currentProgram` is the LOGICAL NES voice (it decides
    // the transpose and the scope of a high note); this is the number the last `0xA1` actually wrote, which
    // is an octave copy while a high run lasts. The two differ only when the high-note fan-out is active
    // (docs/60), and keeping them apart is what lets the codec restore the voice's own program when the
    // line comes back down instead of writing a redundant change on every note.
    int emittedProgram = -1;
    // THE SLIDE OFFSET THE `0xA4` DELTAS HAVE ACCUMULATED TO, cleared at every note-on. The hub lands
    // ABSOLUTE offsets; the file and the driver are cumulative (docs/21 §17.1), so each emission is the
    // difference — and a note-on restarts it, because a note-on clears the driver's offset.
    int slideSemitonesInForce = 0;
    // THE LAST LEVEL THIS TRACK WAS TOLD, so a repeat can be skipped. The driver's own files set a track's volume
    // ONCE and bend expression a handful of times; this import emitted up to 150 control events on the busiest
    // track (docs/11 44.8), which the user's question names exactly: *"is it the excessive volume commands that is
    // causing the issue?"* A level equal to the one already in force says nothing, so it is not written.
    int lastExpression = -1;
    // THE TICK THE LAST LEVEL WAS SET AT, so the next one can be a RAMP from it rather than an instant jump.
    std::int32_t lastExpressionTick = 0;
    bool lastExpressionTickSet = false;
    // Every note starts with an attack (an instant 0xA8 Expression set), unless mid-note steps bend the level.
    bool needNoteAttack = true;
    // LEGATO, NOT SLUR — AND THE ONE TIME SLUR WAS RIGHT IS RECORDED HERE SO IT IS NOT RE-LEARNED.
    //
    // An earlier round opened every track with `0xCC SlurOn` so a note would sound its whole written
    // span rather than AKAO's per-note -2 cut. That is the wrong switch for this hardware: the NES
    // driver WRITES the channel's registers per note ($4000 duty+volume, $4002/$4003 period), which
    // restarts the channel's envelope and applies the volume the macro asks for at that instant. A
    // slurred voice is never re-triggered, so its envelope never restarts and a `0xA3 Volume` arriving
    // at a note start is not applied — which is the user's pair of reports exactly: "ADSRs seem to have
    // notes releasing when release should be instant" and "I'm not hearing any volume expression set
    // for the macros". The fix then was SlurOff, which restored the re-attack and gave up the span.
    //
    // LEGATO GIVES BOTH, and it is the switch the user asked for (2026-10-11): "all 2A03 imports should
    // have legato (not slur) mode enabled if the output driver supports it". Measured on this driver by
    // A/B (docs/10 §10.5.3): legato off keys on exactly as many times and writes 330 more key-offs on
    // `205 Farm Boy` — "legato = do not cut", the attack untouched. So the track asks for the full
    // written span as well as the per-note envelope.
    //
    // AND ONLY WHEN THE TARGET HAS THE COMMAND. `options.legatoMode` is the output driver's own answer
    // (config/driver.h); a driver without `0xD0` gets the old `0xCD SlurOff` and the tally says what
    // that costs, because writing an opcode a driver does not know is not harmless TO THE DRIVER —
    // docs/10 §10.5.3's method note measured twelve slur bytes rewritten as `0xF3` turning Tango of
    // Tears' 93 key-ons into 22.
    if (options.legatoMode) {
      track.events.push_back(controlEvent(kOpLegatoOn, "LegatoOn", 0, 0, 0));
      ++tally.legatoTracks;
    } else {
      track.events.push_back(controlEvent(kOpSlurOff, "SlurOff", 0, 0, 0));
    }
    akseq::codec::akao::VibratoShape currentVibrato{};
    bool hasCurrentVibrato = false;
    // The mode's own closing byte, at the tick the track reaches: LegatoOff when the target was asked
    // for legato, SlurOff when it was not. A driver register is per track, so this is ceremony — but a
    // reader of the stream should not have to know that, and now it lands BEFORE the terminator (see
    // the End branch) instead of after it.
    const auto closeMode = [&track, &options, &hasCurrentVibrato, &tally](std::int32_t at) {
      if (hasCurrentVibrato) {
        track.events.push_back(controlEvent(kOpVibratoOff, "VibratoOff", at, 0, 0));
        hasCurrentVibrato = false;
        ++tally.vibratoOffs;
      }
      track.events.push_back(options.legatoMode ? controlEvent(kOpLegatoOff, "LegatoOff", at, 0, 0)
                                                : controlEvent(kOpSlurOff, "SlurOff", at, 0, 0));
    };
    if (percussion) {
      tally.percussionNotes += static_cast<int>(std::count_if(
          source.events.begin(), source.events.end(),
          [](const Event& e) { return e.category == Category::Note; }));
      tally.losses.push_back(
          "percussion: the kick's drum RECORD is the per-song instrument map's choice (Phase 2); "
          "the notes were emitted on record 0 of octave 2");
    }

    // THE TICKS A CONTROL EVENT NEEDS TO LAND ON, so a note can be broken there. AKAO is a delta
    // stream and this codec advances its own cursor by each note's span, so a `Volume` (or any other
    // control) whose model tick falls INSIDE a sounding note cannot simply be emitted after it: it
    // would be stamped onto the note's END. Instead the note is emitted in pieces that MEET at those
    // ticks (a piece is a note byte plus its ties, exactly the bytes the whole note would have cost),
    // and the control event then lands on the boundary with `tick` already equal to its own tick.
    // This is what makes the NES volume MACROS audible: FF1's `$E0-$EF` curve and FF2's `$F6`
    // envelope both change volume inside a note, and a change stamped onto the note's end is not a
    // curve at all — for a decaying pattern it silences the NEXT note.
    std::vector<std::int32_t> controlTicks;
    for (const Event& candidate : source.events) {
      if (candidate.category == Category::Control && candidate.mnemonic != nullptr &&
          std::string_view(candidate.mnemonic) == "Volume") {
        if (controlTicks.empty() || candidate.tick > controlTicks.back()) {
          controlTicks.push_back(candidate.tick);
        }
      }
    }

    for (std::size_t sourceIndex = 0; sourceIndex < source.events.size(); ++sourceIndex) {
      const Event& event = source.events[sourceIndex];
      const std::uint32_t sourceBinding = static_cast<std::uint32_t>(sourceIndex) + 1;
      const std::string mnemonic = event.mnemonic != nullptr ? event.mnemonic : "";
      if (event.category == Category::Note) {
        const int span = event.deltaTime != 0 ? event.deltaTime : event.duration;
        if (percussion) {
          // THE KICK'S KEY IS THE ONE THE FF7 DRIVER PLAYS AT THE DRUM'S OWN RATE. The app's player
          // treats a Percussion note as pitchless, so any key sounds right there - but the exported
          // sequence goes to the driver, which transposes by `table[key % 12] >> (6 - key / 12)`.
          // Measured on the exported bank's own kick record (`tests/nes_export_diag.exe`): key 24 gives
          // the driver 0x0800, one octave LOW (a 56 ms thump), and key 36 gives 0x1000, unity - the
          // 28 ms recording at its own rate, which is what the app plays.
          constexpr int kKickKey = kNesDrumPlayKey;
          // THE TRANSPOSE APPLIES HERE TOO, and this branch is why the kick looked untransposed after the
          // table asked for +24: it emits its own octave and `continue`s, so the melodic path's transpose below
          // never sees these notes. The key is a CARRIER key rather than a pitch, but the driver still
          // transposes it (`table[key % 12] >> (6 - key / 12)`), which is exactly what the user's +24 is for.
          int kickKey = kKickKey;
          if (!options.transpose.empty() && currentProgram >= 0) {
            const auto want = options.transpose.find(currentProgram);
            if (want != options.transpose.end() && want->second != 0) {
              const int moved = kickKey + want->second;
              kickKey = std::clamp(moved, 0, 191);
              if (kickKey != moved) ++tally.transposesClamped;
              ++tally.transposedNotes;
            }
          }
          emitSpan(track.events, tick, span, kickKey % 12, kickKey, false, sourceBinding, tally);
          if (currentOctave != kickKey / 12) {
            track.events.insert(track.events.end() - 1,
                                controlEvent(kOpOctave, "Octave", tick, kickKey / 12, 1,
                                             static_cast<std::uint8_t>(kickKey / 12)));
            ++tally.octaveChanges;
            currentOctave = kickKey / 12;
          }
          tick += span;
          needNoteAttack = true;
          continue;
        }
        int key = event.key;
        if (key < 0) {
          tally.losses.push_back("a note with no pitch (the FF1 bugged octave) was dropped");
          tick += span;
          continue;
        }
        // A NOISE NOTE'S MODEL KEY IS A `$400E` PERIOD CODE, NOT A PITCH: 0..15 for the white-noise
        // rows and 128..143 for the periodic rows (`nes_ff3.cpp`'s table has bit 7 set there). AKAO's
        // note bytes only run 0x00..0x83 — the byte is `pitchClass * 11 + length`, so pitch class 11
        // puts a period-code key's CONTINUATION bytes (0x84..0x8E) in the TIE family and the note
        // disappears from the sequencer. The user's report was exactly that: "the track shows notes in
        // the timeline but none of the notes display in the sequencer" — the arrangement view
        // normalises any key, while the piano roll pins its axis to 21..108, so a period code drawn at
        // key 0..15 sits far below the visible pane and one at 128..143 far above it.
        //
        // Every NES melodic channel is C2..B7 = MIDI 36..107 (`kFf2BaseMidiKey` / `kFf3BaseMidiKey`),
        // so ANY key outside that window on this path is a period code. The key the TARGET plays is a
        // carrier key, not a pitch — the voice is the noise generator (`spu_voice.h`: `noise ?
        // noiseSample : interpolated()`) — so it is emitted on the drum record, where a note byte
        // exists and the axis can draw it, while the raw code travels in the `NoiseClock` operand.
        if (key < 36 || key > 127) {
          // WHICH CODE, from the flag the model raised just before this note: the hub stamps the code on
          // both `NoiseOn` and `NoiseClock`, and that is the only place it survives - on this path the
          // note's own key is the raw `$400E` byte (or `| 0x80` for the periodic rows).
          int code = key & 0x0F;
          for (auto it = track.events.rbegin(); it != track.events.rend(); ++it) {
            if (it->category != Category::Control || it->mnemonic == nullptr) continue;
            const std::string_view flagName(it->mnemonic);
            if (flagName == "NoiseOn" || flagName == "NoiseClock") {
              code = it->operand & 0x0F;
              break;
            }
          }
          // THE KEY THE FF7 DRIVER PLAYS THE CODE'S VOICE AT UNITY, supplied by the caller that built the
          // bank (`AkaoBank::driverKeyFor`). This is the user's "the noise clock in the exported PSF
          // doesn't match what's playing in the player": the app plays the per-code PCM voice at the
          // sample's own rate, while the driver applies its own `table[key % 12] >> (6 - key / 12)` to a
          // record whose table is normalized, so the carrier key 24+code gave 0x0800 - HALF rate, a
          // 120 ms burst stretched to 240 ms and an octave down. Measured on the app's real bank: the key
          // is `36 + code` for codes 0..10, `35` for 11, `36..39` for 12..15.
          const int measured = keys.noiseKey[static_cast<std::size_t>(code & 0x0F)];
          const int carrier = measured >= 36 ? measured : kDrumKey + 12 + code;
          tally.losses.push_back("a noise period code is emitted on the noise voice's own record at the "
                                 "key the FF7 driver plays it at unity (code " +
                                 std::to_string(code) + ", key " + std::to_string(carrier) + ")");
          key = carrier;
        }
        // THE MAPPER'S TRANSPOSE COLUMN, applied to the NOTATION. The user's screenshot settled the defaults
        // (-12 on pulses 25/50/75, -24 on the triangle, 0 elsewhere) and asked for them "ONLY FOR FF123": an
        // empty map is this codec's behaviour before the column existed, so the FF4 path is untouched. Keyed by
        // the NES program the track currently has, because the transpose belongs to the VOICE, and applied
        // before the octave register is resolved so a transposed line keeps its own `0xA5 Octave` events.
        if (!options.transpose.empty() && currentProgram >= 0) {
          const auto want = options.transpose.find(currentProgram);
          if (want != options.transpose.end() && want->second != 0) {
            const int moved = key + want->second;
            // A TRANSPOSE THAT LEAVES THE KEY SPACE IS COUNTED, not silently clamped: 0xA5 Octave and the note
            // byte's own key field only reach so far, and a partially applied transpose used to look applied.
            key = std::clamp(moved, 0, 191);
            if (key != moved) ++tally.transposesClamped;
            ++tally.transposedNotes;
          }
        }
        // ===================== THE HIGH-NOTE FAN-OUT (docs/60) =====================
        //
        // A note above the voice's articulation reach (unity key +24 semitones, where the pitch register
        // clips) cannot be played by the base sample: it would pin at 4x and sound flat. For a ONE-SAMPLE
        // driver the fix is a `0xA1 ProgramChange` onto the bank's higher-rooted copy of the same voice,
        // written BEFORE the note and undone as soon as a note fits the base again. For a MULTISAMPLE
        // driver (FF8/FF9, VERSION_3_x) nothing is written: the instrument spans several samples and the
        // driver picks the region itself — the same census is still counted, so the two paths are
        // comparable and docs/60 §5 has the number it starts from.
        //
        // THE KEY HERE IS THE FINAL ONE: the mapper's transpose has already been applied above, so a
        // transposed line folds on its SOUNDING keys, exactly as it plays. A `0xA4` pitch slide can push
        // the sounding pitch past even the chosen copy's reach after this point; that residue is not
        // modelled (no source slide in the three games goes up — docs/56 measures them all), and
        // `highNotesAboveCopies` reports the notes whose own key is already out of reach.
        if (currentProgram >= 0 && !options.highPrograms.empty()) {
          const int voice = static_cast<int>(nesVoiceOfProgram(currentProgram));
          const NesHighChoice choice = nesHighChoiceForKey(options.highPrograms, voice, key);
          if (choice.program >= 0) {
            if (options.multisample) {
              ++tally.highNotesLeftToMultisample;
            } else {
              ++tally.highNotesFolded;
              if (choice.aboveAllCopies) ++tally.highNotesAboveCopies;
            }
          }
          const int desired = (options.multisample || choice.program < 0) ? currentProgram
                                                                          : choice.program;
          if (!options.multisample && desired >= 0 && desired != emittedProgram) {
            track.events.push_back(controlEvent(kOpProgramChange, "ProgramChange", tick, desired, 1,
                                                static_cast<std::uint8_t>(desired)));
            emittedProgram = desired;
            ++tally.highProgramChanges;
          }
        }
        const int octave = key / 12;
        const int pitchClass = key % 12;
        if (octave != currentOctave) {
          track.events.push_back(controlEvent(kOpOctave, "Octave", tick, octave, 1,
                                              static_cast<std::uint8_t>(octave)));
          ++tally.octaveChanges;
          currentOctave = octave;
        }
        // ONE NOTE PER WRITTEN NOTE. This used to emit the note in pieces that met at every control
        // event falling inside it, so that each volume-macro step landed inside a note. That made the
        // macro audible but it RE-ARTICULATED the note: FF1's `$E0-$EF` curve advances every few ticks
        // (`8 / ff1EnvSpeeds()[index]`), so a single sustained note became a run of 4- and 8-tick notes.
        // Measured on FF1 songs 1 and 3 - the two square tracks had 171/206 and 122 notes with median
        // durations of 4 and 8 ticks and 149 and 115 same-key repeats, while the TRIANGLE track, whose
        // channel has no envelope at all (nes_ff1.cpp:319), had ZERO <=4-tick notes. The user's report is
        // exactly that: "rapid-fire repeating notation when it shouldn't be".
        //
        // The volume changes do not need the split: they are emitted at their own ticks as `0xA3 Volume`
        // control events, and a control event arriving while a note still sounds applies to that voice.
        if (hasCurrentVibrato && currentVibrato.amplitude > 0) {
          // HALF THE PEAK-TO-PEAK: THE NES VIBRATO IS UNIPOLAR (docs/38 §4.1, "offsets are relative and
          // cumulative"). Every two-level NES vibrato runs the period between base and base-1, so it swings
          // HALF a peak-to-peak either side of its centre - `currentVibrato.amplitude` is that peak-to-peak
          // now, and AKAO's `0xB5` is a symmetric bipolar depth. Taking the full swing put a 2x-wide wobble
          // on every FF3 song with a vibrato (measured on "Resting at the Inn": depth 8 = 8.1 cents a side
          // where one period unit at C5 is 4).
          //
          // MAPPED mode plays FF7's corpus depth (10) instead: the per-note law is a REPLACE-mode
          // fidelity feature, and arranged playback should hear FF7's idiom (docs/82 section 6).
          if (options.programMap.empty()) {
            int depth = nesPitchDepthForNote(key, currentVibrato.amplitude) / 2;
            depth = std::clamp(depth, 1, 127);
            track.events.push_back(controlEvent(kOpVibratoDepth, "VibratoDepth", tick, depth, 1,
                                                static_cast<std::uint8_t>(depth)));
          } else {
            track.events.push_back(controlEvent(kOpVibratoDepth, "VibratoDepth", tick, 10, 1, 10u));
          }
        }
        emitSpan(track.events, tick, span, pitchClass, key, false, sourceBinding, tally);
        // A NOTE RESTARTS THE SLIDE ACCUMULATOR. `0xA4`'s operand is a DELTA (see the PitchSlide case),
        // and the driver's pitch offset is cleared at a note-on, so the first slide on a new note is
        // measured from the note's own pitch.
        slideSemitonesInForce = 0;
        tick += span;
        needNoteAttack = true;
        continue;
      }

      if (event.category == Category::Rest) {
        const int span = event.deltaTime != 0 ? event.deltaTime : event.duration;
        emitSpan(track.events, tick, span, 0, -1, true, sourceBinding, tally);
        tick += span;
        needNoteAttack = true;
        continue;
      }

      // A TIE THE HUB ASKED FOR IN THE MODEL: the model's own vocabulary has ties, so the codec has to
      // write one (tie bytes extend the note already sounding - same voice, no re-attack - and the
      // expression is NOT re-armed, because no note started). The FF1 rest landing reaches the same
      // effect by EXTENDING the note instead (see `nes_hub.cpp`'s rest branch and docs/67 §12.5), so a
      // Tie event is not what an FF1 square's rest produces today; this branch is what makes a Tie a
      // first-class event for any landing that does emit one.
      if (event.category == Category::Tie) {
        const int span = event.deltaTime != 0 ? event.deltaTime : event.duration;
        emitTieSpan(track.events, tick, span, tally);
        tick += span;
        continue;
      }

      if (event.category == Category::Tempo) {
        // FF1's `TempoTable` is a length-table selector, not a BPM (see kNesFrameLawBpm); FF2/FF3's
        // `TempoBpm` carries the BPM the source asked for. Either way the target wants the operand
        // `tempoOperandFor` computes from the player's own law.
        const int bpm = mnemonic == "TempoTable" ? kNesFrameLawBpm : std::max(1, event.operand);
        const int period = static_cast<int>(tempoOperandFor(bpm));
        Event tempo = controlEvent(kOpTempo, "Tempo", tick, period, 2,
                                   static_cast<std::uint8_t>(period & 0xFF),
                                   static_cast<std::uint8_t>((period >> 8) & 0xFF));
        tempo.category = Category::Tempo;
        track.events.push_back(tempo);
        ++tally.tempoEvents;
        continue;
      }

      if (mnemonic == kPitchSlideMnemonic) {
        // A NES SLIDE, AS THE DELTA `0xA4` ACTUALLY CARRIES.
        //
        // The hub does the musical work: the source's period-unit step becomes signed semitones at the
        // note's own period, and a COARSE staircase becomes a RUN of these events, one per source step
        // (`nes_hub.cpp`'s `pitchSlidesForNote`). What it lands is an ABSOLUTE offset from the note's own
        // key — the model's vocabulary, and what the piano roll draws.
        //
        // THE FILE'S OPERAND IS A DELTA, AND THAT IS MEASURED RATHER THAN ASSUMED. docs/21 §17.1 traces
        // the FF7 driver's own siren (`318`, operands `+7 +5 -4 ...`) and the pitch register lands at
        // +7.00, then +12.00, then +8.00 semitones: each slide ADDS to the offset already in force, and a
        // note-on clears it. So an absolute sequence written straight out walks the pitch away from the
        // note — which is the user's *"the notes after the bends in battle 2 in FF3 are an octave
        // lower"*: FF3's `$F8` sweeps reach -24 semitones, and the driver kept every one of them.
        //
        // Converting here keeps the two consumers in step: the app plays this same sequence through the
        // player, which accumulates as the driver does, so its audio is unchanged (delta + accumulate is
        // the absolute target the hub asked for), and the exported PSF now matches it.
        const int length = event.raw[0] == 0 ? 256 : static_cast<int>(event.raw[0]);
        const int absolute = static_cast<int>(static_cast<std::int8_t>(event.raw[1]));
        const int delta = absolute - slideSemitonesInForce;
        const std::int32_t at = std::max(tick, event.tick);
        if (delta == 0) continue;  // the glide is already where it should be
        slideSemitonesInForce = absolute;
        Event slide = controlEvent(kOpPitchSlide, kPitchSlideMnemonic, at, delta, 2,
                                   static_cast<std::uint8_t>(length & 0xFF),
                                   static_cast<std::uint8_t>(delta & 0xFF));
        slide.signedOperand = delta;
        track.events.push_back(slide);
        ++tally.pitchSlides;
        continue;
      }
      if (mnemonic == "Volume") {
        // THE OPERAND'S RANGE SAYS WHICH DOMAIN THE LANDING LEFT IT IN, because the landings disagree:
        // FF3's already scales the driver's 4-bit level by the channel volume into the target's domain
        // (`(level * channelVolume * 8) / 15`, giving 0..127), while FF1's carries the RAW 0..15 level.
        //
        // Treating them the same is what broke the decay: the target clamped FF3's 0..127 operands to
        // 0..15 and scaled them AGAIN (`level * 127 / 15`), so every operand above 15 - i.e. every level
        // at any real channel volume - collapsed to 127 and the curve vanished at the last step.
        // Measured on FF3 song 42 with `AKSEQ_NES_ENV_DEBUG=1`: the landing emits 104, 104, 97, 97, 90
        // and the target emitted 127 for every one of them.
        //
        // WHICH DOMAIN THE OPERAND IS IN IS SAID BY THE EVENT'S OPCODE, NOT BY ITS VALUE.
        //
        // The landings disagree, and their OPCODES are the model's own statement of that:
        //
        //   * FF1's `$E0-$EF` envelope level and FF2's envelope level land as `0xA3` with the RAW 4-bit
        //     level (0..15);
        //   * FF2/FF3's `$E1-$EE` channel-volume write lands with its own source opcode, also raw 0..15;
        //   * FF3's envelope level lands with opcode **0** and has ALREADY been scaled into 0..127 by
        //     `(level * channelVolume * 127) / 225` (`landFf3Track`).
        //
        // THE OLD TEST WAS `operand <= 15`, which is ambiguous the moment FF3's scaled value lands in
        // 1..15 — and it does for 60 of the 224 (level, channelVolume) pairs. Those were multiplied by
        // 127/15 a SECOND time: up to +112 units = +18.5 dB, an 8.4x amplitude error, always too loud.
        // Measured by `tests/nes_volume_audit.exe --corpus`: 13,839 of 369,330 FF3 pulse ticks (3.75%),
        // 35 of 65 FF3 songs, **Lute of Noah's pulse2 on 71% of its ticks** and FF3 song 18's pulse2 on
        // 94% — the user's "FF3's Lute of Noah is especially bad" and "the volumes still aren't 100%".
        // A round-trip test cannot see it: the wrong scale is applied BEFORE the model it compares.
        const int operand = std::clamp(event.operand, 0, 127);
        const bool rawNesLevel = event.opcode != 0;
        // ROUNDED, not floored: `level*127/15` truncated loses up to 0.93 units, always downwards
        // (levels 1 and 2 are 0.49 dB quiet). Rounding halves that to 0.055 of a NES step.
        int volume = rawNesLevel ? (operand * 127 + 7) / 15 : operand;
        if (isNoiseTrack) {
          volume = (volume + 1) / 2;
        }
        // The noise track's master volume used to be halved here as well (`0xA3 64`), on top of the
        // expression halving above. Both multiply, so the noise channel rendered 6 dB quieter than a
        // full-level pulse where the measured loudness parity is 0.72 dB (`nes_volume_audit --noise`:
        // A3 64 + A8 64 renders -6.68 dB, A3 64 + A8 127 renders -0.72 dB). ONE compensation, applied
        // ONCE, is kept - the expression halving - and the master volume stays 127 here; the preview
        // path (`playAuditionFromBank`, `0xA3 64` and no expression write) applies the same single
        // 0.5, so a previewed noise row and the same row inside the song now agree.
        const std::int32_t at = std::max(tick, event.tick);
        if (akseq::base::debugEnvSet("AKSEQ_NES_ENV_DEBUG") && volumeTrace < 14) {
          std::printf("vol-trace srcTick=%d cursor=%d at=%d vol=%d%s\n", event.tick, tick, at, volume,
                      rawNesLevel ? "" : " (already scaled)");
          ++volumeTrace;
        }
        // `0xA8 Expression`, NOT `0xA3 Volume`. A NES volume macro is a LEVEL OVER TIME, and that is exactly what
        // the driver's expression is for: its own files use `A8` on most tracks (values 16..66, docs/11 44.8)
        // while setting `A3 Volume` ONCE per track. This import wrote no expression at all and stamped `A3` 150
        // times on the busiest track, which is why the pulses' volume played differently after export than in the
        // sequencer - the same events, a different contract. THIS IS NOT A TIMING FIX: 44.12 measured the file's
        // onsets as beat-locked, so the delay I once attributed to this was my own misreading of `first_active`.
        // COALESCE REPEATS. Measured against the driver's own files (docs/11 44.8): they write `A3 Volume` once
        // per track and `A8 Expression` a handful of times (1..6), while this import wrote a control event for
        // every volume landing - 150 of them on FF2 Chocobo's busiest track. A NES volume macro is a sparse curve,
        // so most of those repeats were noise: the driver had to read 150 events to reproduce 20-odd levels.
        if (volume == lastExpression) {
          ++tally.volumeRepeatsSkipped;
          // A NOTE'S ATTACK IS SATISFIED BY A LEVEL ALREADY IN FORCE, and the flag has to be cleared
          // anyway: leaving it set would turn this note's first *change* into an instant set instead
          // of the ramp it is. The level a note keys on with is the expression in force, so an equal
          // value needs no write — but the attack is consumed.
          needNoteAttack = false;
          continue;
        }
        lastExpression = volume;
        const std::int32_t since = lastExpressionTick > 0 || lastExpressionTickSet ? at - lastExpressionTick : 0;
        const int fadeTicks = std::clamp<std::int32_t>(since, 1, 255);
        // A LEVEL THAT CHANGES IN THE NOTE'S FIRST TWO TICKS IS A FADE STARTING ON THE NOTE'S OWN TICK.
        //
        // AKAO's delta stream cannot place a control 1 or 2 ticks after a note's start: the note byte's
        // own length must be a delta-table entry and the smallest is 3, so the encoder has to push such
        // a control to tick+3 (the one move the format forces, `regridTrackToWritableTicks`). For a
        // PERCUSSIVE FF3 envelope - level 14 on the note, 2 on the next frame - that push holds the
        // attack level for 25 ms and then snaps, and `tests/nes_volume.cpp --sweep` measured it as the
        // corpus's worst remaining defect: FF3 song 18, peak 102 of 127 units in exactly that window.
        //
        // THE FADE IS THE SAME RAMP, PLACED WHERE IT CAN BE WRITTEN. `0xA9 len target` at tick T ramps
        // from the level in force at T to `target` over `len` ticks, so starting it ON the note's tick
        // with the length of the shift reaches the intended level at the intended tick - without an
        // event in the unrepresentable window at all. Same curve, encodable position.
        const std::int32_t noteStart = tick;
        // DISTANCES 1, 2 AND 3, not just 1 and 2. The delta table has no 3-tick entry either - a note byte's
        // span must be 4 or more before 3 becomes writable - so a level change three ticks after a note's
        // start was the one written in place and then pushed to +4 by the re-grid, holding the old level for
        // an extra tick. docs/67 §12.4 #6 measured it as 40.5 % of the round trip's remaining error and
        // proposed exactly this widening; FF3 Battle 1 track 1 then read peak 10 units at tick 147, in the
        // window where its 2-tick decay steps begin.
        const bool nearNoteStart = !needNoteAttack && at > noteStart && at - noteStart < 4 &&
                                   lastExpressionTick == noteStart;
        const std::int32_t fadeAt = nearNoteStart ? noteStart : at;
        const int fadeLength = nearNoteStart ? static_cast<int>(at - noteStart) : fadeTicks;
        if (!lastExpressionTickSet || needNoteAttack) {
          track.events.push_back(
              controlEvent(kOpExpression, "Expression", at, volume, 1, static_cast<std::uint8_t>(volume)));
          needNoteAttack = false;
        } else {
          Event fade;
          fade.offset = 0;
          fade.opcode = kOpExpressionFade;
          fade.operandBytes = 2;
          fade.raw[0] = static_cast<std::uint8_t>(std::clamp(fadeLength, 1, 255));
          fade.raw[1] = static_cast<std::uint8_t>(volume);
          fade.category = akseq::codec::akao::Category::Control;
          fade.mnemonic = "ExpressionFade";
          fade.tick = fadeAt;
          fade.operand = volume;
          track.events.push_back(fade);
        }
        lastExpressionTick = at;
        lastExpressionTickSet = true;
        ++tally.volumeEvents;
        continue;
      }
      if (mnemonic == "Instrument" || mnemonic == "EnvPattern") {
        // The NES instrument is (duty, envelopes) and becomes a program; the NUMBER is the source's
        // own instrument index, which is the contract the bank builder mirrors (Phase 2).
        //
        // AND THE MAPPER TURNS IT INTO THE OUTPUT DRIVER'S OWN PROGRAM. The number the hub emits is a NES BANK
        // program — (voice, instrument) in the bank's own space — which is exactly right for replace mode and
        // meaningless to the running driver's bank. A non-empty `programMap` says "this import is MAPPED", and
        // then every program is translated: pulse 12.5 to moog, triangle to triS, and so on, per the table in
        // `nes_mapping.h`. An unmapped number keeps the NES number, which is the replace path.
        const int program = std::clamp(event.operand, 0, 127);
        currentProgram = program;  // the transpose follows the voice, so the note path needs this
        const auto mapped = options.programMap.find(program);
        const int targetProgram = mapped != options.programMap.end() ? mapped->second : program;
        if (mapped != options.programMap.end() && targetProgram != program) ++tally.mappedPrograms;
        track.events.push_back(controlEvent(kOpProgramChange, "ProgramChange", tick, targetProgram, 1,
                                            static_cast<std::uint8_t>(targetProgram)));
        // The stream now carries this program, so the high-note restore must not think an octave copy
        // is still in force (docs/60).
        emittedProgram = targetProgram;
        ++tally.programChanges;

        if (event.hasVibrato) {
          int code = 1;
          std::uint8_t shape = 1u;
          {
            // BOTH MODES carry the song's own vibrato through the measured laws. The 2026-10-18
            // arrange experiment (FF7's fixed 96/1/6 + depth 10) was reverted the same day - the
            // FF6 audit measured the fixed delay landing 2x late in slower tick domains (docs/82).
            // Shape 1 (bipolar square, LFO_FORM_01) matches the original 2-level square vibrato.
            // THE LOOP IS PART OF THE RATE LAW (docs/82 section 1.1, measured): one table entry per
            // `rate` effects clocks at 243.858 Hz, and shape 1 loops over TWO entries, so the
            // audible rate is 243.858/(code x 2). NES's 5.008 Hz and 7.511 Hz land on codes
            // 24 (5.08 Hz, +1.4%) and 16 (7.62 Hz, +1.5%).
            shape = 1u;
            if (event.vibrato.rateHz > 0.0) {
              constexpr double kFf7LfoStepHz = 243.858;
              constexpr int kShape1LoopEntries = 2;
              code = std::clamp(
                  static_cast<int>(std::round(kFf7LfoStepHz /
                                              (event.vibrato.rateHz * kShape1LoopEntries))),
                  1, 127);
              const double audible = kFf7LfoStepHz / (code * kShape1LoopEntries);
              const double error =
                  std::fabs(audible - event.vibrato.rateHz) / event.vibrato.rateHz * 100.0;
              tally.vibratoRateErrorPercent = std::max(tally.vibratoRateErrorPercent, error);
            }
          }
          const int delay = std::clamp(event.vibrato.delayTicks, 0, 255);
          track.events.push_back(controlEvent(kOpVibrato, "Vibrato", tick, delay, 3,
                                              static_cast<std::uint8_t>(delay),
                                              static_cast<std::uint8_t>(code),
                                              shape));
          currentVibrato = event.vibrato;
          hasCurrentVibrato = true;
          ++tally.vibratoArms;
        } else if (hasCurrentVibrato) {
          track.events.push_back(controlEvent(kOpVibratoOff, "VibratoOff", tick, 0, 0));
          hasCurrentVibrato = false;
          ++tally.vibratoOffs;
        }
        continue;
      }
      if (mnemonic == "NoiseOn") {
        // BIT 7 IS THE TAP: the FF3 noise table marks its periodic (93-step) rows that way, so the same
        // code in a different mode is a different voice. Masking it away here is what made every periodic
        // note select the white articulation with the right pitch and the wrong timbre.
        const bool periodicTap = (event.operand & 0x80) != 0;
        const int code = std::clamp(event.operand & 0x0F, 0, 15);
        // THE CODE SELECTS ITS OWN VOICE. Each of the sixteen 2A03 period codes is its own articulation of
        // the NOISE voice in the bank (nes_bank.cpp's program map), so asking for code `c` by program is
        // what gives the imported noise the hardware's pitch rather than the nearest shared SPU clock. If
        // the bank carries no code voices the map falls back to the placeholder - the old behaviour.
        const int noiseProgram = nesProgramNumber(
            periodicTap ? NesVoiceIndex::NoisePeriodic : NesVoiceIndex::Noise, code);
        // ...AND THE MAPPER OWNS THE PROGRAM HERE TOO, or a mapped import would keep the NES noise bank for
        // its percussion while every other voice moved to the output driver's samples.
        const auto mappedNoise = options.programMap.find(noiseProgram);
        const int targetNoise =
            mappedNoise != options.programMap.end() ? mappedNoise->second : noiseProgram;
        if (mappedNoise != options.programMap.end() && targetNoise != noiseProgram) ++tally.mappedPrograms;
        track.events.push_back(controlEvent(kOpProgramChange, "ProgramChange", tick, targetNoise, 1,
                                            static_cast<std::uint8_t>(targetNoise)));
        emittedProgram = targetNoise;
        ++tally.programChanges;
        // THE MAPPER'S "NOISE" CHECKBOX, HONOURED HERE. Checked — the default — the two events that make the
        // SPU generate noise are emitted as they always were. Unchecked, they are dropped, so the instrument
        // the user mapped this row to plays as an ordinary tone; the loss is counted because "the noise went
        // away" is the kind of change that should be findable rather than inferred.
        if (!options.keepNoiseFlag) {
          ++tally.noiseFlagsDropped;
          continue;
        }
        track.events.push_back(controlEvent(kOpNoiseOn, "NoiseOn", tick, 0, 0));
        track.events.push_back(controlEvent(kOpNoiseClock, "NoiseClock", tick, spuNoiseClockFor(code), 1,
                                            static_cast<std::uint8_t>(spuNoiseClockFor(code))));
        // The narrowing is TALLIED, not assumed away: a code whose nearest reachable rate is more than
        // half a semitone out is one the shared generator cannot reproduce, and the count says how many
        // of the sixteen that is for this song.
        if (std::abs(spuNoiseErrorCents(code)) > 50.0) ++tally.noiseClockNarrowed;
        ++tally.noiseOn;
        continue;
      }
      if (mnemonic == "NoiseOff") {
        track.events.push_back(controlEvent(kOpNoiseOff, "NoiseOff", tick, 0, 0));
        ++tally.noiseOff;
        continue;
      }
      if (mnemonic == "Octave" || mnemonic == "OctaveBugged") {
        // Folded: every emitted note carries its own octave, so the source's register write has
        // already done its work. Counting it keeps the tally honest about what was absorbed.
        continue;
      }
      if (event.category == Category::Loop && mnemonic == "LoopStart") {
        track.events.push_back(controlEvent(kOpLoopStart, "LoopStart", tick, 0, 0));
        track.loops = true;
        loopStartTick = tick;
        // THE BODY'S FIRST EVENT, NOT THE LoopStart ITSELF. The player pairs a loop by looking up the
        // first event at or after `loopPoint` in the EXPANDED timeline (player.cpp), and the expansion
        // CONSUMES the 0xC8 rather than emitting it — so pointing at the 0xC8 found nothing, left the
        // loop start at tick 0 and looped nothing (or everything). `size()` here is the event that is
        // about to be pushed, which is exactly the body this LoopStart opens.
        track.loopPoint = static_cast<std::uint32_t>(track.events.size());
        ++tally.loopStarts;
        continue;
      }
      if (event.category == Category::Loop && mnemonic == "LoopUntil") {
        // AKAO's operand is the repeat count and 0 means 256.
        const int plays = std::clamp(static_cast<int>(event.operand), 0, 255);
        track.events.push_back(controlEvent(kOpLoopUntil, "LoopUntil", tick, plays, 1,
                                            static_cast<std::uint8_t>(plays)));
        track.loopEnd = static_cast<std::uint32_t>(track.events.size() - 1);
        ++tally.loopUntils;
        continue;
      }
      if (event.category == Category::Jump && mnemonic == "LoopForever") {
        // ONE PASS IS THE PLACEHOLDER; THE COUNT IS DECIDED AFTER EVERY TRACK HAS LANDED. `0xC9 00` is
        // AKAO's "256 passes" (the format's own counter convention, which `timeline_expand` implements),
        // and emitting it for a song's endless cycle made the expanded timeline 256 times too long:
        // measured on FF2 song 4, 3,144 ticks became ~800,000 — a 157-minute transport. But one pass for
        // EVERY track is the other error, and it is the one the user heard on FF2's Chocobo: the NES
        // channels loop at their own rates, so a track whose cycle is a quarter of the song's window is
        // silent for three quarters of every pass. The post-pass below fills each track's operand with the
        // repeats that fit the shared window; this line keeps a valid `0xC9 1` for the single-track case.
        track.events.push_back(controlEvent(kOpLoopUntil, "LoopUntil", tick, 1, 1, 1));
        track.loopEnd = static_cast<std::uint32_t>(track.events.size() - 1);
        ++tally.loopUntils;
        ++tally.infiniteLoopsAs256;
        if (loopStartTick >= 0 && tick > loopStartTick) {
          endlessCycles.push_back({trackIndex, track.events.size() - 1, tick - loopStartTick});
        }
        continue;
      }
      if (event.category == Category::Loop && mnemonic == "LoopBreak") {
        // AN ODD-BREAK STILL ENDS THE LOOP — AND DROPPING IT IS WHAT MADE FF2'S BATTLE THEME NEVER
        // LEAVE ITS PHRASE. FF2/FF3's `$FD` ends the loop and jumps when the pass counter is odd
        // (docs/37 §2); this codec used to throw the terminator away as "no AKAO counterpart", which
        // left the loop running with nothing to close it: the user's "FF2's battle theme has looped
        // sequences that are supposed to be interrupted but they are not being interpreted". The
        // landing already records the count the source armed and the loop it belongs to, so the fix is
        // to emit the same bounded `0xC9` a plain loop end gets — playback then leaves the phrase on
        // the pass the source armed. What AKAO still cannot express is the PARITY rule itself (an odd
        // pass breaking a pass early), and that stays tallied rather than hidden.
        const int plays = std::clamp(static_cast<int>(event.operand), 0, 255);
        track.events.push_back(controlEvent(kOpLoopUntil, "LoopUntil", tick, plays, 1,
                                            static_cast<std::uint8_t>(plays)));
        track.loopEnd = static_cast<std::uint32_t>(track.events.size() - 1);
        ++tally.loopUntils;
        tally.losses.push_back(
            "an odd-pass LoopBreak ends the loop on the pass the source armed; AKAO can bound the loop "
            "but cannot express the parity rule (docs/37 2, docs/39 6.3)");
        continue;
      }
      if (event.category == Category::Jump) {
        tally.losses.push_back(
            "a branch (Goto) needs an ENCODED destination offset, which the encoder - not this "
            "codec - produces; it was dropped rather than emitted pointing at the wrong byte");
        continue;
      }
      if (event.category == Category::End) {
        // THE MODE CLOSES BEFORE THE TERMINATOR, NOT AFTER IT. The flag used to be pushed after this
        // loop, i.e. after the `0xA0 End` written here, which left a track's LAST event a control byte —
        // and `layoutImageLessSequence` appends a terminator to any track that does not end on one, so
        // the export carried a SECOND End plus a byte no reader ever reaches.
        closeMode(tick);
        Event end = controlEvent(kOpEnd, "End", tick, 0, 0);
        end.category = Category::End;
        track.events.push_back(end);
        track.reachedEnd = true;
        break;
      }
      // Anything else the model carried (the NES NOPs, the presets that only set state, the
      // envelope-speed writes) has no AKAO emission of its own: it is state the bank's articulation
      // absorbs, and it is counted so the tally says so.
      ++tally.foldedStateEvents;
    }

    // A track whose walk stopped at the song's own cycle never sees `$FF`, so it has no End branch to
    // close the mode in; close it here. A track that reached End already closed it above.
    if (!track.reachedEnd) closeMode(tick);

    // THE MODEL'S `offset` IS WHAT A LOOP START AND ITS END ARE PAIRED BY. player.cpp treats
    // `track.loopPoint`/`track.loopEnd` as byte offsets and compares them against `Event::offset`; the
    // codec left every offset at 0 while storing EVENT INDICES in the loop fields, so the player's
    // probe matched nothing, its `loopStartTick_` stayed 0, and the whole song looped from the first
    // tick — the "it loops forever when it should play through once" defect. A monotonic index
    // satisfies the contract completely (order and equality are all it is used for) because this
    // sequence has no byte image, and it makes the indices already in `loopPoint`/`loopEnd` exactly the
    // offsets the player reads.
    // =============================================================================================
    // THE TRACK IS EMITTED IN TICK ORDER — and until this pass existed, FF1/FF2/FF3 exports did not.
    // =============================================================================================
    //
    // AKAO IS A DELTA STREAM, so the encoder walks an event list with a cursor: an event whose tick is
    // BEHIND the cursor cannot be written at all (a delta stream has no negative wait). The encoder's
    // repair — `regridTrackToWritableTicks` pass 1 — pushes such an event forward to the cursor, and
    // `insertTimingFiller` refuses the track outright if it still cannot be reached.
    //
    // THE NES LANDING EMITS A NOTE'S OWN CURVE BEFORE THE NOTE. That order is right for the model's
    // readers (`nes_hub.cpp`: "the level that belongs at the note's own tick now PRECEDES the note",
    // because the player's cue order inside a frame is NoteOff, NoteOn, Volume) — but it is wrong for a
    // delta stream, where the note's bytes leave the cursor at the note's END and every curve step before
    // it is behind. MEASURED on FF3 song 42 before this pass: track 0 had 138 events out of tick order
    // with a worst backward jump of 103 ticks and track 1 had 256 with 46, and the exported file's own
    // two tracks ended 103 and 42 ticks after the model's 6156 while their three siblings stayed at
    // 6156 — the user's "the sequences fall out of sync", and the reason every note of the exported song
    // landed 22 ticks late and drifting.
    //
    // A STABLE sort by tick is the whole repair: same-tick order is the model's own (the level before
    // the note it keys on, the noise flag before the note it applies to), and every consumer that reads
    // same-frame order keeps reading it. `loopPoint`/`loopEnd` are EVENT INDICES, so they are re-found by
    // name after the sort — the two `0xC8`/`0xC9` events are the only ones the player pairs through them.
    std::stable_sort(track.events.begin(), track.events.end(),
                     [](const Event& a, const Event& b) { return a.tick < b.tick; });
    for (std::size_t i = 0; i < track.events.size(); ++i) {
      const Event& event = track.events[i];
      if (event.mnemonic == nullptr) continue;
      const std::string_view name(event.mnemonic);
      // THE BODY'S FIRST EVENT, NOT THE `LoopStart` ITSELF — the same contract the walk sets, and the
      // player's own pairing depends on it (player.cpp looks up the first event at or after `loopPoint`).
      if (name == "LoopStart") track.loopPoint = static_cast<std::uint32_t>(i + 1);
      if (name == "LoopUntil") track.loopEnd = static_cast<std::uint32_t>(i);
    }
    for (std::size_t i = 0; i < track.events.size(); ++i) {
      track.events[i].offset = static_cast<std::uint32_t>(i);
    }
    track.endTick = tick;
    target.noteCount += static_cast<std::size_t>(std::count_if(
        track.events.begin(), track.events.end(),
        [](const Event& e) { return e.category == Category::Note; }));
  }

  // =============================================================================================
  // THE SHARED LOOP WINDOW, AND WHY EVERY ENDLESS TRACK NEEDS A COUNT
  // =============================================================================================
  //
  // The NES loops every channel INDEPENDENTLY. Our transport loops the whole song at ONE window -
  // `min(loopPoint)` to the end of the sequence (`player.cpp`) - and wraps the render there. With one pass
  // per track, a channel whose cycle is a fraction of that window sounds once per window instead of at its
  // own rate. MEASURED on FF2 Chocobo in the USA prototype ROM (`scratch/nes/ff2_song3_walk.py`, pointed
  // at the same bank image the import decodes): its three channels cycle at 768, 192 and 192 master ticks,
  // so tracks 2 and 3 were held to one pass per 768-tick window instead of four - the user's "a problem
  // with the sequence looping in track 2 and 3", and the reason their MML showed `]1` on every track.
  //
  // `0xC9`'s operand is exactly the remedy: it is how many times the DRIVER repeats the body. Filling it
  // with `window / cycle` makes the model, the player's expansion, the exported PSF, the notation and the
  // MML's `]N` all agree with the hardware. The window is the LEAST COMMON MULTIPLE of the cycle lengths -
  // the first tick at which every channel is back where it started, which is also the only tick where a
  // single-window loop can be phase-correct.
  //
  // THE LCM IS CAPPED, because two coprime cycles (1001 and 1000) would ask for a timeline thousands of
  // passes long. When the cap bites, every track keeps one pass - the old behaviour - and the loss is
  // recorded rather than hidden, since that song is now known to be beyond what one window can express.
  if (endlessCycles.size() >= 2) {
    constexpr std::int64_t kMaxEndlessWindowFactor = 16;
    std::int64_t window = 0;
    for (const EndlessCycle& cycle : endlessCycles) {
      window = std::max<std::int64_t>(window, std::max(cycle.length, 0));
    }
    const std::int64_t cap = window * kMaxEndlessWindowFactor;
    bool capped = false;
    for (const EndlessCycle& cycle : endlessCycles) {
      if (cycle.length <= 0) continue;
      const std::int64_t next = std::lcm<std::int64_t>(window, cycle.length);
      if (next > cap || next <= 0) {
        capped = true;
        break;
      }
      window = next;
    }
    if (capped) {
      window = 0;
      for (const EndlessCycle& cycle : endlessCycles) {
        window = std::max<std::int64_t>(window, std::max(cycle.length, 0));
      }
    }
    // ALL OR NOTHING, AND THE TEST IS WHY. The window is SHARED by every track, so if one cycle cannot tile it,
    // no track is filled. The first version of this guard decided per cycle and the pinned test caught it
    // immediately: track A (12-tick intro) kept one pass while track B (body-only) was still filled to two, so
    // A played 204 and B played 2 x 96 = 192 - the same drift this rule exists to prevent, reached another way.
    // A guard that fills one track and refuses its neighbour is the bug, not the fix.
    bool songTiles = !capped;
    for (const EndlessCycle& cycle : endlessCycles) {
      if (!songTiles || cycle.length <= 0) {
        songTiles = false;
        break;
      }
      const std::int32_t trackEnd = cycle.track < target.tracks.size()
                                        ? target.tracks[cycle.track].endTick
                                        : cycle.length;
      // `cycle.length` is measured FROM the LoopStart while `endTick` is measured from tick 0, so a track with
      // an INTRO before its loop point plays `intro + count x body` where the fill solves `count x body = window`.
      // FF2 Chocobo track 1 is exactly that (endTick 780, body 768 - twelve master ticks of intro), and it sat
      // twelve ticks out of step with the channels that have none: the user's "the song breaks apart".
      const std::int32_t intro = std::max<std::int32_t>(0, trackEnd - cycle.length);
      if (intro != 0 || window % cycle.length != 0 || window / cycle.length > 255) {
        songTiles = false;
        break;
      }
    }
    int filled = 0;
    for (const EndlessCycle& cycle : endlessCycles) {
      if (cycle.track >= target.tracks.size()) continue;
      std::vector<Event>& events = target.tracks[cycle.track].events;
      if (cycle.event >= events.size()) continue;
      // THE PER-CYCLE NUMBERS STAY, but they no longer decide on their own: `songTiles` already answered for the
      // whole song, and a cycle that would divide the window is only filled when every other cycle does too.
      const std::int64_t playsNow =
          songTiles && cycle.length > 0 ? std::max<std::int64_t>(1, window / cycle.length) : 1;
      Event& loop = events[cycle.event];
      loop.operand = static_cast<std::int32_t>(playsNow);
      loop.raw[0] = static_cast<std::uint8_t>(playsNow);
      if (playsNow > 1) ++filled;
    }
    if (filled > 0) {
      target.diagnostics.push_back(
          "the NES channels loop independently, so each endless track carries the repeats that fill the "
          "song's shared window (" + std::to_string(window) +
          " master ticks, the least common multiple of the cycle lengths): " + std::to_string(filled) +
          " track(s) repeat inside it, which is what the transport's single loop window needs");
      tally.endlessLoopsFilled = filled;
    }
    if (capped) {
      tally.losses.push_back(
          "the endless cycles share no small common window, so every track was left with one pass and the "
          "transport loops the longest one; a target with a per-track loop would not need this collapse");
    }
  }

  // ===================== THE REVERB =====================
  //
  // The user: *"please turn on the reverb for all 5 tracks and make the default reverb for FF123 reverb template
  // setting 2 (Studio Medium)"*. Two separate things and both are needed: `reverbType` in the sequence header
  // selects the PRESET (2 is Studio Medium in spu_reverb.h's table — the driver's own vocabulary), and `0xC2
  // ReverbOn` on a TRACK is what lets that track into the reverb at all (`player.cpp`'s `reverbOnOfTrack_`,
  // whose any-of is the song-wide switch). A NES import had neither: no header preset and no per-track on.
  //
  // The values come from `nes_mapping.h`'s per-driver entry, and the defaults here leave both untouched — so a
  // driver with no entry, and every caller that passes none, convert exactly as they did before.
  if (options.reverbType >= 0) {
    target.reverbType = static_cast<std::uint16_t>(options.reverbType);
    const chip::spu::ReverbPreset* preset =
        chip::spu::reverbPresetForType(static_cast<unsigned>(options.reverbType));
    target.diagnostics.push_back(
        std::string("the import asks for reverb preset ") + std::to_string(options.reverbType) +
        (preset != nullptr ? std::string(" (") + preset->name + ")" : std::string(" (not a preset this build carries)")));
    if (preset != nullptr) tally.reverbPresetName = preset->name;
  }
  if (options.reverbOnAllTracks) {
    // AT THE FRONT OF EACH TRACK, so the switch is on before the first note: the player reads the cue in order,
    // and a ReverbOn arriving after a note would leave that note dry.
    for (akseq::codec::akao::Track& track : target.tracks) {
      // THE TRACK'S OWN VOLUME, ONCE, BEFORE ANYTHING ELSE — which this import never wrote at all. Measured
      // against the driver's own file: EVERY stock track sets `A3 Volume` exactly once (docs/11 44.15), while
      // our export set none, so the driver's default applied and the imported song's level was not what the
      // model asked for - the user's *"the volume is not playing"*. One event per track is also what the driver's
      // files do, against the 150 `A8` events this import used to stamp on its busiest track.
      // EVERY TRACK GETS FULL MASTER VOLUME. The noise track used to get 64 here as well as the
      // expression halving in the Volume branch, and the two multiplied - see the note there. The
      // single 0.5 now lives in the expression, where it also matches the preview path.
      const int initialVol = 127;
      Event volumeHead;
      volumeHead.offset = 0;
      volumeHead.opcode = kOpVolume;
      volumeHead.operandBytes = 1;
      volumeHead.raw[0] = static_cast<std::uint8_t>(initialVol);
      volumeHead.category = akseq::codec::akao::Category::Control;
      volumeHead.mnemonic = "Volume";
      volumeHead.tick = 0;
      volumeHead.operand = initialVol;
      track.events.insert(track.events.begin(), volumeHead);
      ++tally.volumeEvents;
      // THE KICK STAYS DRY. FF3's kick is the only PERCUSSION track these imports produce (the hub sets
      // `Track::voiceKind` for it and for nothing else), and it is a single full-scale DAC slam: no pitch,
      // no envelope, and nothing a reverb tail can belong to. `0xC2 ReverbOn` is the per-track register
      // that decides whether the voice is sent to the reverb at all, so leaving it off IS "the kick is
      // not reverberated" - no `0xC3 ReverbOff` is needed, and the voice keeps the `A3 Volume` head above.
      if (track.voiceKind == VoiceKind::Percussion) {
        ++tally.reverbPercussionExcluded;
        continue;
      }
      track.events.insert(track.events.begin() + 1, controlEvent(kOpReverbOn, "ReverbOn", 0, 0, 0));
      // ...AND THE DEPTH BESIDE IT, because ReverbOn alone is a track that is allowed into a reverb that receives
      // nothing from it. Emitted as a WORD, which is the shape the driver's own file uses.
      Event depth;
      depth.offset = 0;
      depth.opcode = kOpReverbDepth;
      depth.operandBytes = 2;
      depth.raw[0] = static_cast<std::uint8_t>(kReverbDepthValue & 0xFF);
      depth.raw[1] = static_cast<std::uint8_t>((kReverbDepthValue >> 8) & 0xFF);
      depth.category = akseq::codec::akao::Category::Control;
      depth.mnemonic = "ReverbDepth";
      depth.tick = 0;
      depth.operand = kReverbDepthValue;
      track.events.insert(track.events.begin() + 1, depth);
      ++tally.reverbTracks;
    }
    target.diagnostics.push_back(
        "reverb is switched on for every track (" + std::to_string(tally.reverbTracks) +
        " track(s)), which is what the user asked for on a FF123 import");
    if (tally.reverbPercussionExcluded > 0) {
      target.diagnostics.push_back(
          "the percussion (kick) track is left DRY (" +
          std::to_string(tally.reverbPercussionExcluded) +
          " track(s) with no ReverbOn): a DAC slam has no pitch and nothing for a reverb tail to sit "
          "on, and the user asked for the kick to be out of the reverb");
    }
  }

  // ===================== THE HIGH NOTES, IN THE DIAGNOSTICS =====================
  //
  // What the import did about the register ceiling is a fact the UI and the tests can read rather than a
  // thing the reader has to assume (docs/60). A song with no note above its voices' reach says nothing.
  if (!options.highPrograms.empty()) {
    if (options.multisample) {
      target.diagnostics.push_back(
          "the target driver is MULTISAMPLE (AKAO VERSION_3_x, FF8/FF9): " +
          std::to_string(tally.highNotesLeftToMultisample) +
          " note(s) above their voice's single-sample register reach were left as notes for the driver's "
          "own sample regions; nothing was baked into the sequence (docs/60 5)");
    } else if (tally.highNotesFolded > 0) {
      target.diagnostics.push_back(
          "single-sample target: " + std::to_string(tally.highNotesFolded) +
          " note(s) above their voice's +24-semitone register reach were re-homed onto the bank's "
          "higher-rooted copies with " + std::to_string(tally.highProgramChanges) +
          " 0xA1 ProgramChange(s); the note keys themselves are unchanged (docs/60)");
    }
    if (tally.highNotesAboveCopies > 0) {
      tally.losses.push_back(
          std::to_string(tally.highNotesAboveCopies) +
          " note(s) are above even the highest octave copy's register reach and will still pin at 4x; "
          "a further copy needs a program number the 7-bit field does not have (docs/60 3)");
    }
  }

  // THE SAME-TICK PAIR IS REORDERED, NOT DELETED. 44.16 measured the defect: on the tick a note starts, the stream
  // carried the previous note's decay tail and then the attack level, one event later -
  //
  //     A9 tick 4  length 4  target 118      the tail
  //     A9 tick 4  length 1  target 127      the attack
  //
  // - so the level was back at maximum before the decay could sound, the driver's envelope never left full scale
  // (the SPU trace's ENVX is only ever 32767), and the model's 17.4 dB per-note sweep rendered as +2.1 dB.
  //
  // The first repair tried was to DROP the cancelled events; it shifted every offset after each deletion, broke 19
  // index-pinned assertions, and barely moved the audio (rms 1675.1 -> 1648.6). This one rewrites the same SLOTS in
  // DESCENDING order of target, so the attack comes first and the decay steps follow it: the event count and every
  // offset are unchanged, and the curve the model asked for is the curve the driver applies.
  for (akseq::codec::akao::Track& track : target.tracks) {
    std::size_t i = 0;
    while (i < track.events.size()) {
      const std::int32_t tick = track.events[i].tick;
      std::size_t j = i;
      std::vector<std::size_t> slots;
      while (j < track.events.size() && track.events[j].tick == tick) {
        const Event& event = track.events[j];
        if (event.category == Category::Control && event.mnemonic != nullptr) {
          const std::string_view name(event.mnemonic);
          if (name == "Expression" || name == "ExpressionFade") slots.push_back(j);
        }
        ++j;
      }
      if (slots.size() > 1) {
        std::vector<Event> picked;
        picked.reserve(slots.size());
        for (const std::size_t slot : slots) picked.push_back(track.events[slot]);
        std::stable_sort(picked.begin(), picked.end(),
                         [](const Event& a, const Event& b) { return a.operand > b.operand; });
        bool changed = false;
        for (std::size_t k = 0; k < slots.size(); ++k) {
          if (track.events[slots[k]].operand != picked[k].operand) changed = true;
          track.events[slots[k]] = picked[k];
        }
        if (changed) ++tally.expressionTicksReordered;
      }
      i = j;
    }
  }

  return out;
}

}  // namespace akseq::codec::nes
