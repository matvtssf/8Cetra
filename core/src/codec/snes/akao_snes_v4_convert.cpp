// Akao Sequencer - the AKAO SNES V4 (FF6) to FF7 converter. See the header for the rules this
// implements and for what Convert and Arrange each mean.

#include "akseq/chip/snes_noise.h"  // the S-DSP NCK table and rate law (one table for the codebase)
#include "akseq/codec/snes/akao_snes_v4_convert.h"
#include "akseq/chip/psx_reverb.h"
#include "akseq/chip/snes_echo.h"

#include "akseq/codec/snes/akao_snes_v1.h"  // kBpmPerPeriod: the FF7 player's own tempo conversion
// THE ADSR RATE TABLES ARE FF5'S, ON PURPOSE RATHER THAN DUPLICATED. `docs/46`'s SNES->PSX envelope
// conversion is a property of the S-DSP's field domains, which are IDENTICAL in V3 and V4: attack 4-bit,
// decay 3-bit, sustain rate 5-bit, sustain level 3-bit, at the same register bit positions. A second copy
// would be a second thing to keep in step, so this reads the one that exists. Nothing in FF5's converter is
// called -- the header is included for its `constexpr` tables.
#include "akseq/codec/snes/akao_snes_v3_convert.h"  // kFf5AttackRateToFf7 / DecayRateToFf7 / SustainRateToFf7
#include "akseq/codec/snes/ff6_slot_map_generated.h"  // ff6SlotAdsrFor: the cartridge's per-slot envelope

// THE DRIVER'S PITCH-TARGET ROUTINE (`$06BD`): a `$C8` slide's target is computed through it rather than
// through a semitone ratio. See docs/94 section 6C2 and `ff6AnnotateCtDriverPitchSlides` below.
#include "akseq/codec/snes/akao_snes_v4.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <set>

namespace akseq::codec::snes {
namespace {

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::Track;
using akseq::codec::akao::VoiceKind;

// THE V4 MINORS WHOSE `$FB`/`$FC` SWITCH A NOTE BYTE'S MEANING TO A KIT INDEX.
//
// Chrono Trigger's V4-CT and Radical Dreamers' V4-BSGAME both carry PercussionOn/PercussionOff as a
// zero-operand pair there. FF6's `$FB` is IgnoreMasterVolume and its `$FC` is CpuControlledJump, so FF6
// must NEVER take this path -- which is why this is a predicate and not `variant != FinalFantasy6` that a
// fourth variant would silently join. The converter's percussion emitter is one path (the CT-earned one):
// the RD driver's own kit table is not located, so BSGAME's kit MAPPING is a named approximation while the
// note re-keying (program 64+index, key 60+index) is the same mechanism CT proved.
constexpr bool ff6VariantHasPercussionMode(Ff6Variant variant) noexcept {
  return variant == Ff6Variant::ChronoTrigger || variant == Ff6Variant::BsGame;
}

// THE SONG'S OWN ECHO ROUTING, from the per-track `0xC2` events this converter emits for the source's
// `$D4`/`$D5` echo on/off commands. That is the S-DSP's EON bit in the FF7-shaped model's vocabulary; it
// is the routing mask the model carries when no snapshot's instantaneous EON is at hand.
std::uint8_t echoRoutingMaskFromTracks(const Sequence& seq) {
  std::uint8_t mask = 0;
  for (std::size_t track = 0; track < seq.tracks.size() && track < 8; ++track) {
    for (const Event& event : seq.tracks[track].events) {
      if (event.opcode == 0xC2) {
        mask = static_cast<std::uint8_t>(mask | (1u << track));
        break;
      }
    }
  }
  return mask;
}

template <class T>
base::Result<T> fail(base::Code code, std::string detail) {
  base::Result<T> r;
  r.error.code = code;
  r.error.detail = std::move(detail);
  return r;
}

// FF7's eleven note lengths, from `akao::deltaTimeTable()` in index order.
constexpr std::array<int, 11> kFf7Lengths = {192, 96, 48, 24, 12, 6, 3, 32, 16, 8, 4};

// FF6's ladder, in FF6's INDEX order (docs/49 section 5). The fallback copy; the decoder reads the
// driver's own table from the ROM.
constexpr std::array<std::uint8_t, 14> kFf6Ladder = {0xC0, 0x60, 0x40, 0x48, 0x30, 0x20,
                                                     0x24, 0x18, 0x10, 0x0C, 0x08, 0x06,
                                                     0x04, 0x03};

// Every drop, fold and clamp, counted rather than silent.
struct Tally {
  std::map<std::string, std::size_t> counts;
  void bump(const char* what) { ++counts[what]; }
};

enum class Kind { Note, Tie, Rest };

// One track under construction. Everything that varies as the walk proceeds lives here, so no state can
// leak from one track into the next.
struct Build {
  Track* ff7 = nullptr;
  std::int32_t tick = 0;
  int octave = 0;
  bool sawOctave = false;
  int expression = -1;
  bool anchoredExpression = false;
  // THE TWO VOLUME CELLS OF A CT TRACK. FF6 (and FF5) have ONE per-track volume code, `$C4`, plus a fade;
  // Chrono Trigger has that AND a second independent 7-bit level, `$FD VolumeAlt`, and the hardware
  // MULTIPLIES them (VGMTrans' map: `$C4` -> `addVol(vol >> 1)`, `$FD` -> `addExpression(vol & $7F)` -- two
  // MIDI controls that multiply). Our model has ONE expression cell, so the conversion writes their
  // PRODUCT. Without this the two writes fought over one cell and the LAST writer won: on
  // `105 Memories of Green` the sequenced delay tracks set `$FD 40` (-7.96 dB against the piano) and then
  // inherited the shared notation's `$C4 90`, which overwrote it -- so the delay played at the piano's own
  // level, which is the user's *"the echo'd piano track is too loud"* (and the "echo track" there is a
  // SEQUENCED DELAY track, not the S-DSP echo).
  int ctVolume = 127;
  int ctVolumeAlt = 127;
  bool haveSounding = false;
  bool echoed = false;   // has this track asked for echo (Rule E-1's per-track fact)
  // FF7's slur state as THIS track has it, so the `0xCC`/`0xCD` pair is emitted once per run rather than at
  // every note. Rule S-1: FF6's slur (`$E4`) and legato (`$E6`) are a KEY-ON SUPPRESSION, which is exactly
  // what `0xCC` means in the target, so the run becomes state and not a note length.
  bool slurEmitted = false;
  // `0xD0 LegatoOn` in force for this track: the FF6 flag's HOLD, which keeps a note uncut without removing
  // its attack. Distinct from `slurEmitted` because FF7 separates the two and the reference MIDI needs both.
  bool legatoEmitted = false;

  void pushRaw(std::uint8_t opcode, Category cat, const char* mnemonic,
               std::initializer_list<std::uint8_t> raw) {
    Event e;
    e.opcode = opcode;
    e.category = cat;
    e.mnemonic = mnemonic;
    e.tick = tick;
    e.operandBytes = static_cast<std::uint8_t>(raw.size());
    std::size_t i = 0;
    for (std::uint8_t value : raw) {
      if (i < e.raw.size()) e.raw[static_cast<std::size_t>(i++)] = value;
    }
    if (e.operandBytes == 1) {
      e.operand = e.raw[0];
      e.signedOperand = static_cast<std::int8_t>(e.raw[0]);
    } else if (e.operandBytes == 2) {
      const std::uint16_t v = static_cast<std::uint16_t>(e.raw[0] | (e.raw[1] << 8));
      e.operand = v;
      e.signedOperand = static_cast<std::int16_t>(v);
    }
    ff7->events.push_back(e);
  }

  // A note, tie or rest. FF7's tie carries no pitch of its own: it extends the note before it.
  //
  // `slurred` IS THE TARGET'S OWN LAW, not a preference: `akao_seq.cpp` applies the driver's two-tick
  // note-off cut only `if (!slur && !legato)`, so an event written while `0xCC`/`0xD0` is in force keeps its
  // FULL written span in the model. Emitting `ticks - 2` inside a slur run would leave the previous note
  // ending two ticks before the slurred note begins, and then neither `player.cpp` ("is a note still
  // sounding to bend from") nor `edit::slur_spans` would find the slur at all — the opcode would be there
  // and the slur would not. The state is the one in force WHEN THE EVENT IS REACHED, which is why the caller
  // passes the post-transition value.
  void pushNote(std::uint8_t opcode, Category cat, const char* mnemonic, int ticks, int key,
                bool slurred = false) {
    Event e;
    e.opcode = opcode;
    e.category = cat;
    e.mnemonic = mnemonic;
    e.tick = tick;
    e.deltaTime = ticks;
    e.duration = slurred ? std::max(ticks, 0) : std::max(ticks - 2, 0);
    e.key = key;
    e.operandBytes = 0;
    ff7->events.push_back(e);
    tick += ticks;
  }
};

// The octave register is written before the FIRST note of every track even when it is 0, because relying
// on the decoder's implicit initial octave leaves the stream ambiguous to a reader that asks "was this
// note emitted before its octave was known?".
void ensureOctave(Build& build, int octave) {
  if (build.sawOctave && build.octave == octave) return;
  build.pushRaw(0xA5, Category::Control, "Octave", {static_cast<std::uint8_t>(octave & 0xFF)});
  build.octave = octave;
  build.sawOctave = true;
}

// An expression fade with no stated starting point runs from whatever the player last held; this tree
// shipped that bug once, so the anchor is emitted explicitly.
void anchorExpression(Build& build, Tally& tally) {
  if (build.anchoredExpression) return;
  std::uint8_t value = 127;
  if (build.expression >= 0) {
    value = static_cast<std::uint8_t>(build.expression);
  } else {
    tally.bump("expression fade with no preceding Volume: anchored at full (127)");
  }
  build.pushRaw(0xA8, Category::Control, "Expression", {value});
  build.anchoredExpression = true;
}

// FF6's volume is 7-bit in the driver (`a & $7F`), and FF7's 0xA3 is 7-bit too, so this is a copy rather
// than a scale - unlike FF5, whose volume goes through an `LSR A` on the way to the register.
std::uint8_t volumeToFf7(std::uint8_t ff6Volume) noexcept { return ff6Volume & 0x7F; }

// THE PRODUCT OF A V4 TRACK'S TWO 7-BIT VOLUME CELLS, into the model's one expression cell.
//
// FF6/FF5 have `$C4` alone; a CT track has `$C4` AND `$FD VolumeAlt`, and the hardware multiplies them
// (VGMTrans: `$C4` -> `addVol(vol>>1)`, `$FD` -> `addExpression(vol&$7F)`). Both were being written to the
// single `0xA8 Expression` cell, so whichever came last won -- and on `105 Memories of Green` that is what
// made the sequenced delay tracks as loud as the piano (their `$FD 40` was overwritten by the shared
// notation's `$C4 90`). The product is rounded to the nearest unit; `ctVolumeAlt` stays 127 for every
// FF6/FF5 song, where the product is the `$C4` value unchanged.
void emitCombinedVolume(Build& build, const char* tallyText, Tally& tally) {
  const int product = (build.ctVolume * build.ctVolumeAlt + 63) / 127;
  build.expression = std::clamp(product, 0, 127);
  build.anchoredExpression = true;
  build.pushRaw(0xA8, Category::Control, "Expression", {static_cast<std::uint8_t>(build.expression)});
  tally.bump(tallyText);
}

// FF6's pan handler does `a << 1` into the accumulator, so the operand is a 7-bit value and FF7's pan is
// 7-bit as well.
std::uint8_t panToFf7(std::uint8_t ff6Pan) noexcept { return ff6Pan & 0x7F; }

// --- THE NOISE GENERATOR: S-DSP `FLG.NCK` -> PSX `SPUCNT` noise clock --------------------------------
//
// THE DEFECT THIS FIXES, in the user's words: "Noise generators aren't engaging properly on imported
// music/sound effects." The V4 converter DROPPED `$CF NoiseFreq` / `$D0 NoiseOn` / `$D1 NoiseOff` with the
// comment "FF6's noise generator has no FF7 equivalent", which was wrong: the player's chip has a noise
// generator (a shared LFSR, `akseq/chip/spu_noise.h`), the FF7 model has `0xAC NoiseClock` / `0xC4 NoiseOn` /
// `0xC5 NoiseOff`, and the sibling V3 (FF5) converter has emitted them for years
// (`akako_snes_v3_convert.cpp`: `$DD` -> `0xAC a & 0x3F`, `$DE` -> `0xC4`, `$DF` -> `0xC5`).
//
// THE OPERAND IS THE S-DSP NOISE CLOCK. FF6's handler (`docs/49` section 4: `$14CB`, "a & $1F -> dp $62/$63")
// and VGMTrans' `EVENT_NOISE_FREQ` ("newNCK = readByte() & 0x1f") agree: the operand's low five bits are
// FLG bits 0..4, and the hardware's step rate at clock `nck` is 32000 Hz / CounterRate[nck] (ares'
// `DSP::CounterRate`, whose values reproduce SnesLab's measured table: NCK 0x1F = 32 kHz, 0x1F-1 = 16 kHz,
// ... 0x0F = 400 Hz, 0x01 = 15.6 Hz).
//
// THE TARGET'S LAW is `chip/spu_noise.h`'s `stepRateHz() = 44100 * 2^((clock >> 2) - 15)`: only SIXTEEN real
// rates (the low two clock bits are a fractional counter), 44100 Hz down to 1.35 Hz. So the best a mapping
// can do is the nearest clock, and THE ERROR IS COUNTED in cents rather than hidden - Rule V-1's rule.
constexpr double kPsxNoiseTopHz = 44100.0;  // chip::spu::kSpuNativeRate
// The APU's own NCK -> samples-per-step table and rate law live in `akseq/chip/snes_noise.h`, shared with
// the Player (which now runs the generator at the exact APU rate) and with the writers (which write the
// driver's own operand back). There is one table, not two.

// One S-DSP NCK (already masked to 5 bits) as the nearest PSX noise clock. `nck == 0` is the hardware's
// "the LFSR never steps" setting; the target has no off, so it takes the slowest clock and says so.
//
// THE TARGET'S RATE GRID IS THE `clock >> 2` FIELD ONLY: the low two bits are a fractional counter, so the
// sixteen achievable rates are 44100 * 2^(q - 15) Hz for q = 0..15. The mapping therefore rounds in CENTS
// (one clock unit is 300 cents, but only every fourth unit changes the rate), not in raw clock units: a
// rounded clock of 58 would silently select q = 14 (22050 Hz) where 44100 Hz is the nearer rate.
int snesNoiseClockToPsx(std::uint8_t nck, double* errorCents) noexcept {
  const double sourceHz = chip::snesNoiseRateHz(nck);
  const std::uint32_t clock = chip::psxNoiseClockForSnesNck(nck);
  const double targetHz = chip::psxNoiseRateHz(clock);
  if (errorCents != nullptr) {
    *errorCents = (sourceHz > 0.0 && targetHz > 0.0) ? 1200.0 * std::log2(targetHz / sourceHz) : 0.0;
  }
  return static_cast<int>(clock);
}

// --- FF6's LFO amplitude -> FF7's depth, MEASURED ---------------------------------------------
//
// The measurement is in the header's LFO block and docs/82 section 3: FF6's `$C9` operand 3 (masked to
// 6 bits) sets a PITCH-RELATIVE p-p excursion of kFf6LfoAmpCentsPerStep cents per step - 0, 0, 1, 2, 6,
// 12, 17, 23, 34, 46 register units at C4 for operands 0, 1, 2, 4, 8, 16, 23, 32, 47, 63. The old code
// mapped the OTHER operand (which is the frequency knob) through an audio-A/B anchor; that anchor is
// superseded, and this direction is now a measured law with no free constant.
//
// FF7'S SIDE is the player's own integer depth law (`player.cpp` applyModulation, docs/82 section 1.3):
//
//     depth16 = (d & 0x7F) * ((pitch x 15) >> 8) / 128      (bit 7 clear: the narrow branch)
//     offset  = (depth16 x v) >> 16, POSITIVE OFFSETS DOUBLED
//
// where v is the shape's table value. Both smooth forms the converter emits (09 triangle, 0B sine) peak
// at +0x7FFF and trough at -0x8000, so their rendered p-p is the same for a given depth and the mapping
// can be done in cents at a reference pitch. `ff7LfoRenderedCentsPp` IS that law, written once; the
// converter searches it instead of carrying a second approximation of it.
constexpr int kFf7DepthMax = 127;  // bit 7 must stay clear: it selects FF7's 840-cent coarse branch

// The three public functions of this section (`ff7LfoRenderedCentsPp`, `ff6LfoDepthForAmplitude`,
// `ff6LfoAmplitudeForDepth`) are defined after this anonymous namespace closes - their declarations are
// the header's, and the exporter links against them.


// Emit one source note/rest/tie as one or more FF7 events. `kind` decides what the PARTS mean for a split:
// a split note is note + TIE(s), a split rest is rest(s), a split tie is tie(s). `slurred` is the target's
// slur state as of this event — see `Build::pushNote`, where it decides whether the two-tick cut applies.
//
// `overriddenTicks > 0` IS BSGAME'S `$E8` CASE, AND IT IS ONE EVENT, NOT A SPLIT. The model keeps the exact
// source span in `deltaTime` -- the canonical model is what every output driver inverts, and the native `rd`
// writer re-emits `$E8 <ticks>` from it byte-exactly. FF7 gets the exact span too: when the length is not one
// of its eleven duration values, an `0xA2 NextNoteLength <ticks>` cue precedes the event and the note byte's
// own index is the nearest legal length (the cue overrides it at read time). Nothing rounds. FF6/CT (and
// every ladder-length note) pass 0 and go through the exact two-part splitter unchanged.
void emitNoteLike(Build& build, int ff6Ticks, Kind kind, int key, bool slurred, Tally& tally,
                  int overriddenTicks = 0) {
  // One event, the span stated exactly. The single emission body below is shared with the splitter so the
  // note/rest/tie semantics cannot drift between the two paths. `firstPart` carries the rule a SPLIT note
  // needs: its first part is the Note and its tail parts are TIES (the same voice, no re-attack), which is
  // how FF6's 64/72/36 lengths have always been written; an `$E8`-overridden note is ONE part, so it is
  // always a Note.
  const auto emitOne = [&](int index, int ticks, bool firstPart) {
    if (kind == Kind::Note && firstPart) {
      const int clamped = std::clamp(key, 0, kFf6Ff7KeyMax);
      if (clamped != key) tally.bump("note key clamped to FF7's 191 ceiling");
      ensureOctave(build, clamped / 12);
      build.pushNote(ff6Ff7NoteOpcode(clamped, index), Category::Note, "Note", ticks, clamped, slurred);
      build.haveSounding = true;
    } else if (kind == Kind::Rest) {
      build.pushNote(ff6Ff7RestOpcode(index), Category::Rest, "Rest", ticks, -1, slurred);
      build.haveSounding = false;
    } else {
      // A tie extends the note before it. With nothing sounding it cannot, so it becomes a rest and is
      // counted - the same decision FF5's converter makes and for the same reason.
      if (!build.haveSounding) {
        tally.bump("a tie with no preceding sounding note became a rest");
        build.pushNote(ff6Ff7RestOpcode(index), Category::Rest, "Rest", ticks, -1, slurred);
      } else {
        build.pushNote(ff6Ff7TieOpcode(index), Category::Tie, "Tie", ticks, -1, slurred);
      }
    }
  };

  if (overriddenTicks > 0) {
    if (!ff6Ff7LengthIsDirect(overriddenTicks)) {
      build.pushRaw(0xA2, Category::Control, "NextNoteLength",
                    {static_cast<std::uint8_t>(overriddenTicks & 0xFF)});
      tally.bump("a BSGAME $E8-overridden length that is not one of FF7's duration values is carried by the "
                 "exact 0xA2 NextNoteLength cue (raw ticks, no rounding)");
    }
    emitOne(ff6NearestFf7LengthIndex(overriddenTicks), overriddenTicks, true);
    return;
  }

  const Ff6LengthSplit split = ff6SplitNoteLength(ff6Ticks);
  const int parts = split.parts > 0 ? split.parts : 1;
  if (split.parts <= 0) tally.bump("a duration the FF7 length table cannot express");
  for (int part = 0; part < parts; ++part) {
    const int index = split.parts > 0 ? split.index[part] : 0;
    const int ticks = split.parts > 0 ? split.ticks[part] : std::max(1, ff6Ticks);
    emitOne(index, ticks, part == 0);
  }
}

// How many ticks one FF7 length index carries. Used by the split below and by its test.
[[nodiscard]] int ff7TicksForIndex(std::size_t index) noexcept {
  return index < kFf7Lengths.size() ? kFf7Lengths[index] : 0;
}

}  // namespace

// --- the LFO's amplitude mapping (public; declared in the header's LFO block) --------------------
//
// FF6's `$C9` operand 3 (masked to 6 bits) sets a PITCH-RELATIVE p-p excursion of
// kFf6LfoAmpCentsPerStep cents per step: 0, 0, 1, 2, 6, 12, 17, 23, 34, 46 register units at C4
// (pitch register 1608) for operands 0, 1, 2, 4, 8, 16, 23, 32, 47, 63 - and 127 measures the SAME as
// 63, which is where the 6-bit mask is confirmed. FF7's side is the player's own integer depth law
// (`player.cpp` applyModulation, docs/82 section 1.3):
//
//     depth16 = (d & 0x7F) * ((pitch x 15) >> 8) / 128      (bit 7 clear: the narrow branch)
//     offset  = (depth16 x v) >> 16, POSITIVE OFFSETS DOUBLED
//
// Both smooth forms the converter emits (09 triangle, 0B sine) peak at +0x7FFF and trough at -0x8000, so
// their rendered p-p is the same for a given depth and the mapping can be done in cents at a reference
// pitch. `ff7LfoRenderedCentsPp` IS that law, written once; the converter searches it instead of
// carrying a second approximation of it.

double ff7LfoRenderedCentsPp(int ff7Depth) noexcept {
  const double base = kFf6LfoAmpReferencePitch;
  if (ff7Depth <= 0) return 0.0;
  const double depth = static_cast<double>(ff7Depth & 0x7F);
  const double depth16 = std::floor(depth * static_cast<double>(static_cast<int>(base * 15.0) >> 8) / 128.0);
  const double positive = 2.0 * std::floor(depth16 * 32767.0 / 65536.0);
  const double negative = std::floor(depth16 * (-32768.0) / 65536.0);
  if (base + negative <= 0.0) return 0.0;
  return 1200.0 * std::log2((base + positive) / (base + negative));
}

int ff6LfoDepthForAmplitude(int amplitudeOperand) noexcept {
  const int steps = amplitudeOperand & 0x3F;
  if (steps <= 0) return 0;  // the driver's own "no modulation" value; FF7 accepts depth 0 as no modulation
  const double wanted = ff6LfoAmplitudeCentsPp(steps);
  int best = 1;
  double bestError = 1.0e9;
  for (int depth = 1; depth <= kFf7DepthMax; ++depth) {
    const double error = std::fabs(ff7LfoRenderedCentsPp(depth) - wanted);
    if (error < bestError) {
      bestError = error;
      best = depth;
    }
  }
  return best;
}

int ff6LfoAmplitudeForDepth(int ff7Depth) noexcept {
  if (ff7Depth <= 0) return 0;
  const double cents = ff7LfoRenderedCentsPp(ff7Depth);
  int best = 0;
  double bestError = 1.0e9;
  for (int steps = 0; steps <= 0x3F; ++steps) {
    const double error = std::fabs(ff6LfoAmplitudeCentsPp(steps) - cents);
    if (error < bestError) {
      bestError = error;
      best = steps;
    }
  }
  return best;
}

std::span<const std::uint8_t> ff6DocumentedConvertNoteLengths() noexcept { return kFf6Ladder; }

Ff6LengthSplit ff6SplitNoteLength(int length) noexcept {
  Ff6LengthSplit out;
  if (length <= 0) return out;
  // ONE FF7 LENGTH, EXACT.
  for (std::size_t i = 0; i < kFf7Lengths.size(); ++i) {
    if (kFf7Lengths[i] == length) {
      out.parts = 1;
      out.ticks[0] = length;
      out.index[0] = static_cast<int>(i);
      return out;
    }
  }
  // TWO LENGTHS. The largest that fits, then the remainder when FF7 has it exactly. FF7's set is
  // {192,96,48,32,24,16,12,8,6,4,3}; FF6's is {192,96,64,72,48,32,36,24,16,12,8,6,4,3}. The four that are
  // absent from FF7 are 64, 72 and 36, and each is the exact sum of two FF7 lengths:
  //     64 = 48 + 16      72 = 48 + 24      36 = 32 + 4
  // so no length is rounded and the clock never drifts.
  int bestTicks = 0;
  std::size_t bestIndex = 0;
  for (std::size_t i = 0; i < kFf7Lengths.size(); ++i) {
    if (kFf7Lengths[i] <= length && kFf7Lengths[i] > bestTicks) {
      bestTicks = kFf7Lengths[i];
      bestIndex = i;
    }
  }
  const int remainder = length - bestTicks;
  for (std::size_t i = 0; i < kFf7Lengths.size(); ++i) {
    if (kFf7Lengths[i] == remainder) {
      out.parts = 2;
      out.ticks[0] = bestTicks;
      out.index[0] = static_cast<int>(bestIndex);
      out.ticks[1] = remainder;
      out.index[1] = static_cast<int>(i);
      return out;
    }
  }
  // NOT EXPRESSIBLE. Reported as a single part so the caller can count it rather than drop the note.
  out.parts = 1;
  out.ticks[0] = std::max(1, length);
  out.index[0] = 0;
  return out;
}

// --- ARBITRARY TICK COUNTS: BSGAME'S `$E8` AND FF7'S `0xA2 NextNoteLength` CUE ---------------------
//
// FF6/CT lengths come from the 14-value ladder and `ff6SplitNoteLength` writes all of them exactly. BSGAME'S
// `$E8 OnetimeDuration` overrides the next note-like byte's length with an ARBITRARY 1..255 operand
// (MEASURED: 363 sites over the 24 RDSNES snapshots, e.g. 5 and 7 ticks), and the canonical model must keep
// that span as the SOURCE asked for it: the model is what every output driver inverts, and the native `rd`
// writer re-emits `$E8 <ticks>` from the deltaTime byte-exactly. Splitting or rounding here would destroy
// information before any target could use it (the earlier version did: a 7-tick note greeds to 6+1, whose
// remainder 1 does not exist, and the old fallback then wrote a 192-tick byte -- MEASURED as 372 ticks of
// drift in song 01's FF7 PSF).
//
// FF7'S WAY TO WRITE AN ARBITRARY SPAN IS `0xA2 NextNoteLength`: one operand, a RAW TICK COUNT
// (`akao_seq.cpp`: `oneTimeDeltaTime = e.operand`) consumed by the NEXT note-like byte. When an overridden
// length is not itself one of FF7's eleven duration values the converter emits `0xA2 <ticks>` immediately
// before the note-like event, so the exact source span survives into the encoded bytes; the note byte's own
// index is then the NEAREST legal length (it is overridden at read time). No rounding happens anywhere.
//
// `ff6Ff7LengthIsDirect` decides whether the cue is needed; `ff6NearestFf7LengthIndex` picks the legal index.
bool ff6Ff7LengthIsDirect(int ticks) noexcept {
  for (const int length : kFf7Lengths) {
    if (length == ticks) return true;
  }
  return false;
}

int ff6NearestFf7LengthIndex(int ticks) noexcept {
  int bestIndex = 0;
  int bestDistance = -1;
  for (std::size_t i = 0; i < kFf7Lengths.size(); ++i) {
    const int distance = std::abs(kFf7Lengths[i] - ticks);
    // Ties prefer the LONGER length, so a cued byte never reads as a shorter span than the source.
    if (bestDistance < 0 || distance < bestDistance ||
        (distance == bestDistance && kFf7Lengths[i] > kFf7Lengths[bestIndex])) {
      bestDistance = distance;
      bestIndex = static_cast<int>(i);
    }
  }
  return bestIndex;
}

// --- the LFO (Rules V-1, V-2, V-3) -----------------------------------------------------------

// The target's per-shape rate grids, in the order the shape policy prefers them. FF7's driver advances
// ONE TABLE ENTRY per `rate` effects clocks, so a form's cycle frequency is
// kFf7LfoHzAtRate1 * 39 / (code * loopEntries) - THE LOOP LENGTH IS PART OF THE LAW (docs/82 1.1,
// measured). The ramped and plain variants of a waveform share their loop length (form 08 = form 09's
// 16, form 0A = form 0B's 20, form 00 = form 01's 2), so the ramp is a free choice on top of the rate.
struct Ff7LfoShape {
  int loopEntries;
  int plainShape;
  int rampedShape;
};
constexpr Ff7LfoShape kFf7LfoShapes[] = {
    {kFf6LfoShapeTriangleLoop, kFf6LfoShapeTriangle, kFf6LfoShapeTriangleRamp},
    {kFf6LfoShapeSineLoop, kFf6LfoShapeSine, kFf6LfoShapeSineRamp},
    {2, kFf6LfoShapeSquare, kFf6LfoShapeSquareRamp},
};
constexpr std::size_t kFf7LfoShapeCount = sizeof(kFf7LfoShapes) / sizeof(kFf7LfoShapes[0]);

// The nearest code on ONE shape's grid, measured in CENTS. Rounding the reciprocal is not the nearest
// frequency when the grid is coarse: on the triangle, round(243.75/(5.70 x 16)) = 3 lands 10.9 % low
// while code 2 is 33.7 % high, and cents is how a rate error is heard. The search checks the integer
// neighbourhood rather than trusting the reciprocal's rounding.
int nearestCodeOnShape(int loopEntries, double sourceHz, double* centsOut) noexcept {
  const double wanted = (kFf7LfoHzAtRate1 * 39.0) / (sourceHz * static_cast<double>(loopEntries));
  int seed = static_cast<int>(std::lround(wanted));
  if (seed < kFf7LfoMinRate) seed = kFf7LfoMinRate;
  if (seed > kFf7LfoMaxRate) seed = kFf7LfoMaxRate;
  int best = seed;
  double bestCents = 1.0e9;
  for (int candidate = std::max(kFf7LfoMinRate, seed - 2);
       candidate <= std::min(kFf7LfoMaxRate, seed + 2); ++candidate) {
    const double hz = (kFf7LfoHzAtRate1 * 39.0) /
                      (static_cast<double>(candidate) * static_cast<double>(loopEntries));
    const double cents = std::fabs(1200.0 * std::log2(hz / sourceHz));
    if (cents < bestCents) {
      bestCents = cents;
      best = candidate;
    }
  }
  if (centsOut != nullptr) *centsOut = bestCents;
  return best;
}

Ff6LfoConversion ff6ConvertLfoRate(int frequencyOperand, bool ramped) noexcept {
  Ff6LfoConversion out;
  if (frequencyOperand <= 0) return out;
  out.valid = true;
  out.ramped = ramped;
  // THE MEASURED LAW: f = kFf6LfoHalfClockHz / raw[1]. It is independent of raw[2] and of tempo (the
  // header's LFO block carries the sweep numbers). The old increment -> Hz decomposition is gone.
  out.sourceHz = kFf6LfoHalfClockHz / static_cast<double>(frequencyOperand);

  // THE SHAPE POLICY, measured: the cartridge waveform is a triangle, so the 16-entry triangle form is
  // preferred - but its grid is coarse at FF6's rates and the corpus's dominant 5.70 Hz lands 10.9 % low
  // on code 3. The sine (20-entry loop) takes over when the triangle cannot hold the rate within
  // kFf6LfoSmoothRateLimitCents, and the square (2-entry, fine grid, wrong waveform) is the last resort
  // for the fastest sites. Each waveform has a RAMPED variant (08/0A/00) for when the cartridge's onset
  // ramp is present: same loop, same rate code, only the first three cycles fade in.
  out.shape = ramped ? kFf6LfoShapeSquareRamp : kFf6LfoShapeSquare;
  out.smooth = false;
  out.targetRate = 1;
  int chosenLoop = 2;
  for (std::size_t i = 0; i < kFf7LfoShapeCount; ++i) {
    const Ff7LfoShape& shape = kFf7LfoShapes[i];
    double cents = 0.0;
    const int code = nearestCodeOnShape(shape.loopEntries, out.sourceHz, &cents);
    const bool lastResort = (i + 1 == kFf7LfoShapeCount);
    if (lastResort || cents <= kFf6LfoSmoothRateLimitCents) {
      out.shape = ramped ? shape.rampedShape : shape.plainShape;
      out.smooth = !lastResort;
      out.targetRate = code;
      chosenLoop = shape.loopEntries;
      break;
    }
  }
  out.targetHz = (kFf7LfoHzAtRate1 * 39.0) /
                 (static_cast<double>(out.targetRate) * static_cast<double>(chosenLoop));
  out.errorHz = out.targetHz - out.sourceHz;
  out.errorCents = out.sourceHz > 0.0 ? 1200.0 * std::log2(out.targetHz / out.sourceHz) : 0.0;
  // A rate code is a byte; clamping is reported rather than hidden. FF7's slowest code (255) on the
  // square is 0.24 Hz and FF6's slowest is 1.60 Hz, so the slow end fits; the fast end exceeds even the
  // square's top for nothing in the corpus (51.3 Hz is under 121.9 Hz).
  const double wanted = (kFf7LfoHzAtRate1 * 39.0) / (out.sourceHz * static_cast<double>(chosenLoop));
  out.clamped = wanted > static_cast<double>(kFf7LfoMaxRate) ||
                wanted < static_cast<double>(kFf7LfoMinRate);
  return out;
}

int ff6ConvertLfoDelay(int delayTicks, double targetTickHz) noexcept {
  if (delayTicks <= 0) return 0;
  if (targetTickHz <= 0.0) return delayTicks;  // no target rate: keep the code rather than invent one
  // Rule V-3: through SECONDS. The measurement confirms the delay operand counts MUSIC TICKS at the
  // same ~56.1 ticks/s the note lengths use at tempo operand 70 (24/48/96 -> 26/51/103 frames), and the
  // model's tick domain IS the FF6 tick domain, so the conversion is the identity here.
  const double seconds = static_cast<double>(delayTicks) / kFf6DelayTickHz;
  return static_cast<int>(std::lround(seconds * targetTickHz));
}

// --- the noise generator ---------------------------------------------------------------------

int ff6NoiseClockForSnesNck(int nck) noexcept {
  double unused = 0.0;
  return snesNoiseClockToPsx(static_cast<std::uint8_t>(nck & 0x1F), &unused);
}

// --- the tempo law ---------------------------------------------------------------------------

double ff6BpmForTempoOperand(int operand) noexcept {
  return ff6BpmForTempoOperand(operand, Ff6Variant::FinalFantasy6);
}

double ff6BpmForTempoOperand(int operand, Ff6Variant variant) noexcept {
  if (operand <= 0) return 0.0;
  // RADICAL DREAMERS' BSGAME MINOR: FF6'S LAW, STATED AS ITS OWN BRANCH RATHER THAN INHERITED.
  //
  // VGMTrans' `parseHeader` starts V4's timer 0 with `$27` for every minor version except RS2/LAL (`$24`)
  // and FM/CT (`$2A`), and its `EVENT_TEMPO` handler applies the +20/256 operand scale only to FM/CT -- so
  // BSGAME is timer `$27` with NO scale, i.e. exactly the FF6 expression below. MEASURED against
  // VGMTrans' own MIDI export of `RDSNES/01 Summer Day.spc`: its tick-0 tempo meta is 832000 us/quarter =
  // 72.1153846 BPM, which is `6e7/(48*125*$27) * (72/256)` for the song's `$F0` operand 0x48 = 72, and its
  // mid-song operands 64/60/50/40 give 936000/998400/1198080/1497600 us through the same expression.
  //
  // THE BRANCH EXISTS SO THE LAW IS DECLARED. Without it BSGAME would answer through the "not CT" fall-through
  // and be FF6's law by accident; a future V4 minor would then also borrow FF6's tempo silently. The test
  // pins that `ff6BpmForTempoOperand(operand, BsGame)` is EXACTLY the FF6 overload (and that CT's differs).
  if (variant == Ff6Variant::BsGame) {
    constexpr double kSeqPpqn = 48.0;          // VGMTrans SEQ_PPQN, shared by every AKAO generation
    constexpr double kTimer0Frequency = 0x27;  // BSGAME's timer target (VGMTrans' else branch)
    constexpr double kTimerOverflowsPerTick = 1.0;
    return 60000000.0 / (kSeqPpqn * (125.0 * kTimer0Frequency) * kTimerOverflowsPerTick) *
           (static_cast<double>(operand) / 256.0);
  }
  // Chrono Trigger: the operand the driver actually counts with is its in-driver scaled value, and its
  // timer target is `$2A` instead of FF6's `$27`. See `ff6CtScaledTempoOperand`'s comment for why the two
  // changes nearly cancel and why both must be applied.
  if (variant == Ff6Variant::ChronoTrigger) {
    const double scaled = static_cast<double>(ff6CtScaledTempoOperand(operand));
    constexpr double kSeqPpqn = 48.0;
    constexpr double kTimer0Frequency = 0x2A;  // CT's timer target (VGMTrans' TIMER0_FREQUENCY for CT)
    return 60000000.0 / (kSeqPpqn * (125.0 * kTimer0Frequency)) * (scaled / 256.0);
  }
  // VGMTRANS' LAW, UNMODIFIED, WITH FF6'S TIMER TARGET. This is FF5's expression exactly -- its final
  // line, after that file's long record of what was tried and withdrawn:
  //
  //     BPM = 60000000 / (SEQ_PPQN * (125 * TIMER0_FREQUENCY) * overflowsPerTick) * (operand / 256)
  //
  //     SEQ_PPQN = 48,  TIMER0_FREQUENCY = $27 for V4 ($24 for V1-V3),  overflowsPerTick = 1
  //
  // THREE WRONG ANSWERS WERE PRODUCED HERE BEFORE THIS ONE, and the sequence is worth recording because
  // each looked reasonable in isolation:
  //
  //   1. THE CLAMP, which is what the import report exposed: with a divisor of four, `316 The Prelude`'s
  //      operand 75 computed 446 BPM, `ff6PeriodForTempoOperand` saturated the FF7 header's 16-bit period
  //      at 65535, and the readback printed "304.82 BPM" for EVERY song regardless of operand. A clamped
  //      period is a silently wrong tempo that looks like a working import, which is why the corpus-wide
  //      evaluation in `tools/ff6census` now prints the law at every operand the corpus names and counts
  //      how many clamp -- that count is 27 of 30 before this fix and 0 after.
  //
  //   2. "THE TARGET BYTE IS THE SCALE, NOT A FREQUENCY" -- a reading of FF5's `kFf5Timer0Hz = 125 * 0x24`
  //      as though 4500 were a dimensionless scale. It is a frequency-like product; the misreading changed
  //      the result by a factor of a hundred in the other direction.
  //
  //   3. THE DIVISION OF FOUR, which is the subtle one and is FF5's own warning: that file carries a
  //      division by four, and then records that IT WAS REVERTED. The onset grid that "verified" it came
  //      from a detector sampling the DSP about twice per frame against a sequencer running sixty, so it
  //      undercounted by exactly the ratio it then "measured"; operand 28 gave SEVEN BPM and the user
  //      reported "tempos are broken". FF5's guard that pinned the four passed for the wrong side. **A
  //      number derived from its own assumption is not a measurement**, and reintroducing it here would
  //      have been copying a withdrawn guess because its comment read confidently.
  //
  // WHAT THIS LEAVES OPEN IS THE LAW'S SHAPE, NOT ITS SLOPE, and that is FF5's honest state too: FF6's
  // operands run 20..200, and at this scale they span 68 BPM to 681 BPM -- the top of which is not music.
  // A law linear in the operand cannot span that range, which is exactly what FF5's file records. So the
  // slope is VGMTrans' and the SHAPE is a known open question, not a claim.
  constexpr double kSeqPpqn = 48.0;             // VGMTrans SEQ_PPQN
  constexpr double kTimer0Frequency = 0x27;     // VGMTrans TIMER0_FREQUENCY for AKAO V4 (FF6)
  constexpr double kTimerOverflowsPerTick = 1.0;
  return 60000000.0 / (kSeqPpqn * (125.0 * kTimer0Frequency) * kTimerOverflowsPerTick) *
         (static_cast<double>(operand) / 256.0);
}

std::uint16_t ff6PeriodForTempoOperand(int operand) noexcept {
  return ff6PeriodForTempoOperand(operand, Ff6Variant::FinalFantasy6);
}

std::uint16_t ff6PeriodForTempoOperand(int operand, Ff6Variant variant) noexcept {
  const double bpm = ff6BpmForTempoOperand(operand, variant);
  if (bpm <= 0.0) return 0;
  // The INVERSE OF THE PLAYER'S OWN LAW, `bpm = period * kBpmPerPeriod`. Not `60000000 / (bpm * 48)`,
  // which `akao_snes_v1.h` records as wrong: it is not the inverse of the formula the player uses and it
  // puts a 120 BPM song about a semitone and a half's worth of speed away from where it belongs.
  const double period = bpm / akseq::codec::snes::kBpmPerPeriod;
  if (period <= 0.0) return 0;
  if (period > 65535.0) return 65535;
  return static_cast<std::uint16_t>(std::lround(period));
}

// --- the census ------------------------------------------------------------------------------

// =============================================================================================
// THE BSGAME (RADICAL DREAMERS) COMMAND MAP: ONE RULE PER OPCODE, AND THE LEDGER THAT PROVES IT
// =============================================================================================
//
// The table below is the whole of what the converter promises for Radical Dreamers: every command the
// BSGAME minor can carry ($C4..$FF, 60 opcodes) has exactly one class, and the header's BSGAME block
// records where each mapping comes from ([M] VGMTrans' BSGAME event map and the measured ARAM $1864
// length table; [C] a conclusion drawn from an existing measured conversion; [U] an unresolved fact that
// is REPORTED rather than guessed). The classes are deliberately coarse -- Mapped / Approximation /
// ReportOnly / End -- because that is the contract the report and the corpus gate speak.
//
// WHY IT IS A TABLE AND NOT A SWITCH. A switch answers "did I handle this opcode?" only for a reader who
// reads the whole switch, and the converter's switch has ~60 cases with variant branches inside four of
// them. The table is DATA: a test can enumerate all 60, a census can count them, and a future command
// added to BSGAME's map fails the "no Unmapped" gate before it can be dropped silently.
//
// The three $C4-$F3 entries that the EXISTING FF6 path already counts as drops are classed Approximation,
// not ReportOnly: they are musical commands whose effect the target cannot carry, and their drops are
// named per class in the conversion's own tallies. ReportOnly is reserved for the CPU/unknown commands,
// which have no musical effect and therefore no lane (docs/114-116's rule).
#define AKSEQ_BSGAME_RULE(op, cls, text) \
  Ff6BsGameCommandRule { static_cast<std::uint8_t>(op), Ff6BsGameCommandClass::cls, text }

constexpr Ff6BsGameCommandRule kFf6BsGameCommandRules[] = {
    AKSEQ_BSGAME_RULE(0xC4, Mapped, "$C4 Volume -> 0xA8 Expression (shared V4 path)"),
    AKSEQ_BSGAME_RULE(0xC5, Mapped, "$C5 VolumeFade -> 0xA9 ExpressionFade (length, target)"),
    AKSEQ_BSGAME_RULE(0xC6, Mapped, "$C6 Pan -> 0xAA Pan"),
    AKSEQ_BSGAME_RULE(0xC7, Mapped, "$C7 PanFade -> 0xAB PanFade (length, target)"),
    AKSEQ_BSGAME_RULE(0xC8, Mapped, "$C8 PitchSlide -> 0xA4 PitchSlide (length, semitones)"),
    AKSEQ_BSGAME_RULE(0xC9, Mapped, "$C9 VibratoOn -> 0xB4/0xB5 through the measured FF6 LFO law"),
    AKSEQ_BSGAME_RULE(0xCA, Mapped, "$CA VibratoOff -> 0xB6 VibratoOff"),
    AKSEQ_BSGAME_RULE(0xCB, Mapped,
                      "$CB TremoloOn -> 0xB8/0xB9; depth reuses the vibrato amplitude law (unmeasured unit)"),
    AKSEQ_BSGAME_RULE(0xCC, Mapped, "$CC TremoloOff -> 0xBA TremoloOff"),
    AKSEQ_BSGAME_RULE(0xCD, Mapped, "$CD PanLFO -> 0xBC/0xBD on the measured triangle form"),
    AKSEQ_BSGAME_RULE(0xCE, Mapped, "$CE PanLFOOff -> 0xBE PanLfoOff"),
    AKSEQ_BSGAME_RULE(0xCF, Mapped, "$CF NoiseFreq -> 0xAC carrying the S-DSP's own NCK"),
    AKSEQ_BSGAME_RULE(0xD0, Mapped, "$D0 NoiseOn -> 0xC4 NoiseOn"),
    AKSEQ_BSGAME_RULE(0xD1, Mapped, "$D1 NoiseOff -> 0xC5 NoiseOff"),
    AKSEQ_BSGAME_RULE(0xD2, Mapped, "$D2 PitchModOn -> 0xC6 PitchModOn (pair check named per site)"),
    AKSEQ_BSGAME_RULE(0xD3, Mapped, "$D3 PitchModOff -> 0xC7 PitchModOff"),
    AKSEQ_BSGAME_RULE(0xD4, Mapped, "$D4 EchoOn -> 0xC2 ReverbOn (per-voice source, global target: Rule E-1)"),
    AKSEQ_BSGAME_RULE(0xD5, Mapped, "$D5 EchoOff -> 0xC3 ReverbOff"),
    AKSEQ_BSGAME_RULE(0xD6, Mapped, "$D6 Octave -> 0xA5 Octave"),
    AKSEQ_BSGAME_RULE(0xD7, Mapped, "$D7 OctaveUp -> 0xA5 Octave"),
    AKSEQ_BSGAME_RULE(0xD8, Mapped, "$D8 OctaveDown -> 0xA5 Octave"),
    AKSEQ_BSGAME_RULE(0xD9, Mapped, "$D9 TransposeAbs folded into the absolute note keys (no 0xC0)"),
    AKSEQ_BSGAME_RULE(0xDA, Mapped, "$DA TransposeRel folded into the absolute note keys"),
    AKSEQ_BSGAME_RULE(0xDB, Mapped, "$DB Tuning -> 0xD8 Tuning through the register-addend law"),
    AKSEQ_BSGAME_RULE(0xDC, Mapped,
                      "$DC ProgramChange -> 0xA1 (+ the cartridge slot envelope when the table is known)"),
    AKSEQ_BSGAME_RULE(0xDD, Mapped, "$DD AdsrAR -> 0xAD AdsrAttackRate (docs/46 table)"),
    AKSEQ_BSGAME_RULE(0xDE, Mapped, "$DE AdsrDR -> 0xAE AdsrDecayRate"),
    AKSEQ_BSGAME_RULE(0xDF, Mapped, "$DF AdsrSL -> 0xAF AdsrSustainLevel"),
    AKSEQ_BSGAME_RULE(0xE0, Mapped, "$E0 AdsrSR -> 0xB1 AdsrSustainRate"),
    AKSEQ_BSGAME_RULE(0xE1, Approximation,
                      "$E1 AdsrDefault: the per-slot table is runtime state; dropped with a named reason"),
    AKSEQ_BSGAME_RULE(0xE2, Mapped, "$E2 LoopStart -> the track's loop point, marked by the layout"),
    AKSEQ_BSGAME_RULE(0xE3, Mapped, "$E3 LoopEnd -> the layout's loop close"),
    AKSEQ_BSGAME_RULE(0xE4, Mapped, "$E4 SlurOn -> FF7 0xCC SlurOn at the notes it covers"),
    AKSEQ_BSGAME_RULE(0xE5, Mapped, "$E5 SlurOff is a ret stub (Rule S-2): nothing to emit"),
    AKSEQ_BSGAME_RULE(0xE6, Mapped, "$E6 LegatoOn -> FF7 0xD0 LegatoOn at the notes it covers"),
    AKSEQ_BSGAME_RULE(0xE7, Mapped, "$E7 LegatoOff is a ret stub: nothing to emit"),
    AKSEQ_BSGAME_RULE(0xE8, Mapped,
                      "$E8 OnetimeDuration: the decoder APPLIES it to the next note-like's length for EVERY "
                      "V4 variant (Ff6Note::durationOverridden), so no command is dropped; the converter "
                      "writes that length through FF7's duration table (exact note+ties plan; 1/2/5 ticks "
                      "rounded and NAMED)"),
    AKSEQ_BSGAME_RULE(0xE9, Approximation, "$E9 JumpToSfxLo: no FF7 cue; counted"),
    AKSEQ_BSGAME_RULE(0xEA, Approximation, "$EA JumpToSfxHi: no FF7 cue; counted"),
    AKSEQ_BSGAME_RULE(0xEB, End, "BSGAME $EB is a terminator with one operand byte: the track ends here"),
    AKSEQ_BSGAME_RULE(0xEC, End, "$EC duplicated terminator (FF6-style)"),
    AKSEQ_BSGAME_RULE(0xED, End, "$ED duplicated terminator (FF6-style)"),
    AKSEQ_BSGAME_RULE(0xEE, End, "$EE duplicated terminator (FF6-style)"),
    AKSEQ_BSGAME_RULE(0xEF, End, "$EF duplicated terminator (FF6-style)"),
    AKSEQ_BSGAME_RULE(0xF0, Mapped, "$F0 Tempo -> 0xE8 Tempo through BSGAME's FF6 tempo law"),
    AKSEQ_BSGAME_RULE(0xF1, Mapped, "$F1 TempoFade -> 0xE9 TempoFade (length, period)"),
    AKSEQ_BSGAME_RULE(0xF2, Mapped, "$F2 EchoVolume -> 0xEA ReverbDepth (EVOL onto the player's wet range)"),
    AKSEQ_BSGAME_RULE(0xF3, Mapped, "$F3 PanFade (second form) -> 0xAB PanFade"),
    AKSEQ_BSGAME_RULE(0xF4, Mapped,
                      "BSGAME $F4 Volume(Alternate) -> 0xA8 Expression as the PRODUCT with the $C4 cell "
                      "(Chrono Trigger's measured $FD law)"),
    AKSEQ_BSGAME_RULE(0xF5, Approximation,
                      "BSGAME $F5 LoopBreak (count + destination) is a volta: dropped with the named "
                      "reason; the song's loop is the layout's (docs/51)"),
    AKSEQ_BSGAME_RULE(0xF6, Mapped, "$F6 Goto -> in-stream 0xC8 LoopStart / 0xCA LoopAgain"),
    AKSEQ_BSGAME_RULE(0xF7, Approximation,
                      "BSGAME $F7 EchoFeedback (EFB, absolute): FF7 has no echo feedback command; the value "
                      "is recorded on the model's SnesEchoState and the loss is named"),
    AKSEQ_BSGAME_RULE(0xF8, Approximation,
                      "BSGAME $F8 EchoFIR (filter-table index): the FIR table is not located, so the taps "
                      "cannot be recovered; the loss is named"),
    AKSEQ_BSGAME_RULE(0xF9, ReportOnly,
                      "BSGAME $F9 CpuControlledSetValue: game-CPU state, not music; counted and named"),
    AKSEQ_BSGAME_RULE(0xFA, ReportOnly,
                      "BSGAME $FA CpuControlledJumpV2: the branch condition is game-CPU state; not "
                      "followed; counted and named"),
    AKSEQ_BSGAME_RULE(0xFB, Approximation,
                      "BSGAME $FB PercussionOn -> the notes are re-keyed through Chrono Trigger's kit path "
                      "(program 64+index, key 60+index), but the driver's own kit table is NOT established, "
                      "so the kit mapping is a named approximation (the driver's instrument definition)"),
    AKSEQ_BSGAME_RULE(0xFC, Approximation,
                      "BSGAME $FC PercussionOff -> closes the kit and restores the melodic program; the kit "
                      "mapping itself is the same named approximation as $FB"),
    AKSEQ_BSGAME_RULE(0xFD, ReportOnly,
                      "BSGAME $FD Unknown1: no established semantics; counted and named"),
    AKSEQ_BSGAME_RULE(0xFE, ReportOnly,
                      "BSGAME $FE Unknown0: no established semantics; counted and named"),
    AKSEQ_BSGAME_RULE(0xFF, End, "$FF End: the track ends here"),
};

#undef AKSEQ_BSGAME_RULE

static_assert(sizeof(kFf6BsGameCommandRules) / sizeof(kFf6BsGameCommandRules[0]) == 0x3C,
              "the BSGAME map must cover exactly $C4..$FF (60 opcodes)");

std::span<const Ff6BsGameCommandRule> ff6BsGameCommandRules() noexcept {
  return std::span<const Ff6BsGameCommandRule>(kFf6BsGameCommandRules);
}

Ff6BsGameCommandClass ff6BsGameCommandClassFor(std::uint8_t opcode) noexcept {
  if (opcode < kFf6FirstCommand) return Ff6BsGameCommandClass::Unmapped;
  return kFf6BsGameCommandRules[opcode - kFf6FirstCommand].cls;
}

const char* ff6BsGameCommandClassName(Ff6BsGameCommandClass cls) noexcept {
  switch (cls) {
    case Ff6BsGameCommandClass::Mapped: return "Mapped";
    case Ff6BsGameCommandClass::Approximation: return "Approximation";
    case Ff6BsGameCommandClass::ReportOnly: return "ReportOnly";
    case Ff6BsGameCommandClass::End: return "End";
    case Ff6BsGameCommandClass::Unmapped: return "Unmapped";
  }
  return "Unmapped";
}

Ff6BsGameCommandLedger ff6BsGameCommandLedgerFor(const Ff6Song& song) {
  Ff6BsGameCommandLedger out;
  for (const Ff6Track& track : song.tracks) {
    for (const Ff6Event& event : track.events) {
      switch (ff6BsGameCommandClassFor(event.opcode)) {
        case Ff6BsGameCommandClass::Mapped: ++out.mapped; break;
        case Ff6BsGameCommandClass::Approximation:
          ++out.approximated;
          ++out.approximationByOpcode[static_cast<int>(event.opcode)];
          break;
        case Ff6BsGameCommandClass::ReportOnly:
          ++out.reportOnly;
          ++out.reportOnlyByOpcode[static_cast<int>(event.opcode)];
          break;
        case Ff6BsGameCommandClass::End: ++out.ends; break;
        case Ff6BsGameCommandClass::Unmapped: ++out.unmapped; break;
      }
    }
  }
  return out;
}

// Which waveform an emitted FF7 form carries: 0 = triangle (08/09), 1 = sine (0A/0B), 2 = square (00/01).
// The ramped and plain variants of a waveform share their rate grid, so this is the classification the
// census and the conversion report want; the ramp itself is counted through `Ff6LfoConversion::ramped`.
[[nodiscard]] int lfoShapeClass(int shape) noexcept {
  switch (shape) {
    case kFf6LfoShapeTriangle:
    case kFf6LfoShapeTriangleRamp: return 0;
    case kFf6LfoShapeSine:
    case kFf6LfoShapeSineRamp: return 1;
    default: return 2;
  }
}

Ff6ConvertCensus ff6CensusForConversion(const Ff6Song& song) {
  return ff6CensusForConversion(song, Ff6ConvertOptions{});
}

Ff6ConvertCensus ff6CensusForConversion(const Ff6Song& song, const Ff6ConvertOptions&) {
  Ff6ConvertCensus out;
  out.tracks = song.tracks.size();
  for (const Ff6Track& track : song.tracks) {
    if (track.end == Ff6TrackEnd::NotStarted) continue;
    switch (track.end) {
      case Ff6TrackEnd::End:
      case Ff6TrackEnd::GotoLoop:
      case Ff6TrackEnd::BreakCycle: ++out.reachedEnd; break;
      case Ff6TrackEnd::CpuJump: ++out.stoppedOnCpuJump; break;
      case Ff6TrackEnd::BudgetExhausted: ++out.budgetExhausted; break;
      default: break;
    }
    if (track.echoOn) ++out.tracksWithEcho; else ++out.tracksWithoutEcho;

    bool sounding = false;
    for (const Ff6Note& note : track.notes) {
      out.totalTicks += note.duration;
      switch (note.cls) {
        case Ff6NoteClass::Note: ++out.notes; break;
        case Ff6NoteClass::Index12:
          if (kFf6Index12IsTie) ++out.ties; else ++out.rests;
          break;
        case Ff6NoteClass::Index13:
          if (kFf6Index12IsTie) ++out.rests; else ++out.ties;
          break;
      }
      if (note.slur) ++out.notesUnderSlur;
      if (note.legato) ++out.notesUnderLegato;

      const bool isTie = (note.cls == Ff6NoteClass::Index12) == kFf6Index12IsTie;
      const bool isRest = (note.cls == Ff6NoteClass::Index13) == kFf6Index12IsTie;
      const Kind kind = isRest ? Kind::Rest : (isTie ? Kind::Tie : Kind::Note);
      if (kind == Kind::Tie && !sounding) ++out.tieWithNoPrecedingNote;

      const Ff6LengthSplit split = ff6SplitNoteLength(note.duration);
      if (split.parts <= 0) ++out.undecomposable;
      out.noteEvents += static_cast<std::size_t>(split.parts > 0 ? split.parts : 1);
      out.emittedTicks += split.parts > 0 ? (split.ticks[0] + split.ticks[1]) : std::max(1, note.duration);

      if (kind == Kind::Note) sounding = true;
      if (kind == Kind::Rest) sounding = false;
    }
    for (const Ff6Event& ev : track.events) {
      ++out.commandCounts[ev.opcode];
      if (ev.opcode == 0xDC) ++out.programOperands[ev.raw[0]];
    }
    for (const Ff6LfoSetting& lfo : track.vibrato) {
      ++out.vibratoConverted;
      const Ff6LfoConversion c = ff6ConvertLfoRate(lfo.frequencyOperand, lfo.delay != 0);
      if (c.valid) out.worstLfoErrorCents = std::max(out.worstLfoErrorCents, std::abs(c.errorCents));
      switch (lfoShapeClass(c.shape)) {
        case 0: ++out.lfoTriangleSites; break;
        case 1: ++out.lfoSineSites; break;
        default: ++out.lfoSquareSites; break;
      }
    }
    for (const Ff6LfoSetting& lfo : track.tremolo) {
      ++out.tremoloConverted;
      const Ff6LfoConversion c = ff6ConvertLfoRate(lfo.frequencyOperand, lfo.delay != 0);
      if (c.valid) out.worstLfoErrorCents = std::max(out.worstLfoErrorCents, std::abs(c.errorCents));
      switch (lfoShapeClass(c.shape)) {
        case 0: ++out.lfoTriangleSites; break;
        case 1: ++out.lfoSineSites; break;
        default: ++out.lfoSquareSites; break;
      }
    }
  }
  // THE BSGAME LOSS LEDGER, filled only for a BSGAME song (FF6/CT leave every field 0, so their census is
  // bit-identical to before). Every command site is counted by its classification; `unmapped` non-zero is
  // the "a command has no disposition" defect, and the corpus gate asserts it is 0 over all 24 RD snapshots.
  // The `$E8`-overridden lengths are counted here too: the model keeps each one EXACTLY, and a length that is
  // not directly one of FF7's eleven duration values is written through the exact `0xA2` cue (so even 1, 2
  // and 5 round nothing -- the FF7 target can express them).
  if (song.variant == Ff6Variant::BsGame) {
    out.bsGame = ff6BsGameCommandLedgerFor(song);
    for (const Ff6Track& track : song.tracks) {
      for (const Ff6Note& note : track.notes) {
        if (!note.durationOverridden) continue;
        ++out.bsGameOverriddenDurations;
        if (!ff6Ff7LengthIsDirect(note.duration)) ++out.bsGameA2CueLengths;
      }
    }
  }
  return out;
}

// --- the emitter -----------------------------------------------------------------------------

namespace {

// THE SONG'S OWN EVENTS AND NOTES, IN TICK ORDER, as one stream. The decoder keeps them in two lists
// because they answer different questions; the emitter needs the order they HAPPEN in, which is what a
// sequence is. Ties are broken by address, so the order is a property of the ROM rather than of which
// vector happened to be walked first.
struct MergeItem {
  std::int32_t tick = 0;
  std::uint32_t address = 0;
  std::uint32_t order = 0;  // execution order from the decoder; the sort key within a tick
  bool isNote = false;
  const Ff6Note* note = nullptr;
  const Ff6Event* event = nullptr;
};

std::vector<MergeItem> mergedTimeline(const Ff6Track& track) {
  std::vector<MergeItem> out;
  out.reserve(track.notes.size() + track.events.size());
  for (const Ff6Note& n : track.notes) {
    MergeItem item;
    item.tick = n.tick;
    item.address = n.address;
    item.order = n.order;
    item.isNote = true;
    item.note = &n;
    out.push_back(item);
  }
  for (const Ff6Event& e : track.events) {
    MergeItem item;
    item.tick = e.tick;
    item.address = e.address;
    item.order = e.order;
    item.isNote = false;
    item.event = &e;
    out.push_back(item);
  }
  // ORDERED BY EXECUTION, NOT BY ADDRESS. FF6 does not keep a track's notes and its commands in one
  // contiguous run -- `303 The Fierce Battle` track 5 has the notes of a phrase at 0x093DD8..0x093DDF and
  // the commands beside them at 0x093E08..0x093E0D -- so sorting same-tick items by address put a `$C7
  // PanFade` AFTER the note it precedes in the driver's own order. That, plus `pushNote`'s `tick += ticks`,
  // stamped the pan fade at the note's END: the note played in the old pan and the change landed on the next
  // one. The user's report, verbatim: "when a note plays, the pan plays for a few ticks in the original
  // panning position it was in before the note plays and changes the pan".
  std::stable_sort(out.begin(), out.end(), [](const MergeItem& a, const MergeItem& b) {
    if (a.tick != b.tick) return a.tick < b.tick;
    return a.order < b.order;
  });
  return out;
}

// Lay the converted tracks out so every byte of the event region is claimed by exactly one event and
// `akao::encode()` can reproduce the sequence from the model alone. The cursor arithmetic is v1's, because
// it is the encoder's contract rather than a preference: `encode()` refuses a byte that no event claims
// and refuses two events that claim the same one.
base::Result<bool> layOutSequence(Sequence& seq) {
  const std::size_t trackCount = seq.tracks.size();
  if (trackCount == 0 || trackCount > static_cast<std::size_t>(akseq::codec::akao::kMaxTracks)) {
    return fail<bool>(base::Code::CorruptHeader,
                      "the converted song has " + std::to_string(trackCount) +
                          " track(s), which the FF7 model cannot hold");
  }
  std::uint32_t cursor = akseq::codec::akao::kTrackPointerTable +
                         static_cast<std::uint32_t>(trackCount) *
                             static_cast<std::uint32_t>(akseq::codec::akao::kTrackPointerSize);
  for (Track& track : seq.tracks) {
    track.offset = cursor;
    for (Event& event : track.events) {
      event.offset = cursor;
      cursor += 1u + event.operandBytes;
    }
  }
  if (cursor > 0xFFFFu) {
    return fail<bool>(base::Code::EventLimit,
                      "the converted sequence needs " + std::to_string(cursor) +
                          " bytes, and the FF7 header's 16-bit size field cannot express more than 65535");
  }
  seq.length = cursor;
  seq.size = static_cast<std::uint16_t>(cursor - 0x10u);
  for (Track& track : seq.tracks) track.reachedEnd = true;
  base::Result<bool> out;
  out.value = true;
  return out;
}

// EMIT ONE CARTRIDGE SLOT ENVELOPE AS THE WHOLE FF7 ENVELOPE SET, through docs/46's tables.
//
// This is the ONE place an S-DSP (ADSR1, ADSR2) slot pair becomes PSX events, shared by the FF6 per-song
// table path and the Chrono Trigger per-program table path so the two cannot drift apart. The field order
// is the S-DSP's own (docs/46 section 2.1): AR = ADSR1 bits 3-0, DR = ADSR1 bits 6-4, SL = ADSR2 bits 7-5,
// SR = ADSR2 bits 4-0. The release is the hardware's fixed KOFF fall (docs/46 section 5.5: 8.00 ms on the
// S-DSP, PS1 RR 6 exponential, 7.94 ms measured), because in ADSR mode the S-DSP has no programmable
// release. The three mode bytes give the SNES shape: linear attack, exponential decreasing sustain (SR 0
// is the only hold), exponential release -- the encoding `adsrFromFields` reads as bit 2 = exponential and
// bit 1 (sustain only) = decreasing.
//
// THIS WAS THE BODY OF THE FF6 `$DC` HANDLER, hoisted unchanged: the FF6 per-song path and the CT
// per-program path must emit the same events for the same pair, and tests pin both.
void emitSnesSlotEnvelope(Build& build, std::uint8_t adsr1, std::uint8_t adsr2) {
  const std::uint8_t sustainLevel = static_cast<std::uint8_t>(((adsr2 >> 5) & 0x07) * 2 + 1);
  const std::uint8_t sustainRate = static_cast<std::uint8_t>(adsr2 & 0x1F);
  build.pushRaw(0xAD, Category::Control, "AdsrAttackRate", {kFf5AttackRateToFf7[adsr1 & 0x0F]});
  build.pushRaw(0xAE, Category::Control, "AdsrDecayRate", {kFf5DecayRateToFf7[(adsr1 >> 4) & 0x07]});
  build.pushRaw(0xAF, Category::Control, "AdsrSustainLevel", {sustainLevel});
  build.pushRaw(0xB1, Category::Control, "AdsrSustainRate", {kFf5SustainRateToFf7[sustainRate]});
  build.pushRaw(0xB2, Category::Control, "AdsrReleaseRate", {kFf5ReleaseRateFf7});
  build.pushRaw(0xB7, Category::Control, "AdsrAttackMode", {0});
  // THE MODE FOLLOWS THE RATE'S HARDWARE MEANING, not a constant: SR 0 is the one HOLD, SR 1..31 all
  // DECREASE (the comment below already said so; the constant 6 made a slot whose page holds at SR 0
  // decay anyway).
  //
  // THE EVENT ORDER IS PART OF THE BLOCK'S IDENTITY. `ff6SpcEncode`'s `isSlotEnvelopeBlock` recognises this
  // exact eight-event run (0xAD/0xAE/0xAF/0xB1/0xB2/0xB7/0xBB/0xBF at one tick after a ProgramChange) and
  // skips it on export, because the base snapshot's own ARAM envelope table is the driver's real source.
  // The 2026-10-28 sustain-mode fix first emitted 0xBB before 0xB1; that broke the recogniser, so every
  // imported song's envelope block was written back as song commands and CE/FF6 exports overflowed the
  // snapshot's track region (measured: `120 Fanfare 1` needed 977 bytes against 926). Mode value and
  // event order are therefore separate facts: the value is measured, the position is the block's contract.
  build.pushRaw(0xBB, Category::Control, "AdsrSustainMode",
                {sustainRate == 0 ? kFf5SustainModeHold : kFf5SustainModeDecrease});
  build.pushRaw(0xBF, Category::Control, "AdsrReleaseMode", {4});
}

}  // namespace

namespace {

// ONE PER-PROGRAM S-DSP ENVELOPE FILL, SHARED BY CHRONO TRIGGER'S `$1F80` PAGE AND BSGAME'S `$2380` PAGE.
//
// The pages have the same shape (one `(ADSR1, ADSR2)` pair per program at `table + 2*program`, an unused
// tail of `00/00`, `FF/FF` or the repeated `C2/1F` pointer filler), so the filler rules live in ONE body:
// a second copy is how CT's table and RD's table would drift apart, and `ff6CtSlotEnvelopePresent` is
// already the single statement of what "a real envelope" means. Returns how many slots carry one.
template <class ArrayType>
std::size_t fillSlotEnvelopesFromAram(std::span<const std::uint8_t> aram, std::uint16_t adsrTableAram,
                                      ArrayType& out) noexcept {
  if (adsrTableAram == 0) return 0;
  std::size_t filled = 0;
  for (std::size_t slot = 0; slot < out.size(); ++slot) {
    const std::size_t at = static_cast<std::size_t>(adsrTableAram) + 2u * slot;
    if (at + 2 > aram.size()) break;
    Ff6CtSlotEnvelope entry;
    const std::uint8_t adsr1 = aram[at];
    const std::uint8_t adsr2 = aram[at + 1];
    if (ff6CtSlotEnvelopePresent(adsr1, adsr2)) {
      entry.adsr1 = adsr1;
      entry.adsr2 = adsr2;
      entry.present = true;
      ++filled;
    }
    out[slot] = entry;
  }
  return filled;
}

}  // namespace

std::size_t ff6FillCtSlotEnvelopesFromAram(std::span<const std::uint8_t> aram,
                                          std::uint16_t adsrTableAram, Ff6ConvertOptions& options) noexcept {
  return fillSlotEnvelopesFromAram(aram, adsrTableAram, options.ctSlotEnvelopes);
}

std::size_t ff6FillBsGameSlotEnvelopesFromAram(std::span<const std::uint8_t> aram,
                                               std::uint16_t adsrTableAram,
                                               Ff6ConvertOptions& options) noexcept {
  const std::size_t filled =
      fillSlotEnvelopesFromAram(aram, adsrTableAram, options.bsGameSlotEnvelopes);
  // THE FLAG IS "A TABLE WAS SUPPLIED", not "the table happened to be entirely filler": a caller that
  // read the page has supplied it, and the per-program branch below then says per site whether the slot
  // carried an envelope. A page of filler is refused as a table by the zero return.
  options.haveBsGameSlotEnvelopes = filled > 0;
  return filled;
}

base::Result<Sequence> convertFf6SongToFf7(const Ff6Song& song, const Ff6ConvertOptions& options) {
  if (song.tracks.empty()) {
    return fail<Sequence>(base::Code::NoSequence, "the decoded FF6 song has no tracks");
  }
  if (song.tracks.size() > static_cast<std::size_t>(akseq::codec::akao::kMaxTracks)) {
    return fail<Sequence>(base::Code::CorruptHeader,
                          "the decoded song has " + std::to_string(song.tracks.size()) +
                              " tracks; FF7's trackBits cannot hold more than " +
                              std::to_string(akseq::codec::akao::kMaxTracks));
  }

  Sequence seq;
  // WHICH V4 DRIVER THE SONG CAME FROM. The decode records it on the song, so the converter cannot be
  // handed one law while the song was walked with another: the CT tempo law and the four CT command
  // meanings are selected here, once.
  const Ff6Variant variant = song.variant;
  seq.offset = 0;
  seq.vma = 0;
  seq.ppqn = akseq::codec::akao::kPpqn;
  seq.id = static_cast<std::uint16_t>(options.songId);
  seq.trackBits = (1u << song.tracks.size()) - 1u;
  if (options.deriveReverbFromEcho) {
    const chip::PsxReverbChoice echo = chip::psxReverbFromEchoDelay(0, options.echoDelayMs);
    seq.reverbType = static_cast<std::uint16_t>(echo.reverbType);
  } else {
    seq.reverbType = static_cast<std::uint16_t>(std::clamp(options.reverbType, 0, 65535));
  }
  if (variant == Ff6Variant::BsGame) {
    seq.diagnostics.push_back(
        options.arrange
            ? "ARRANGE: Radical Dreamers' LFO settings were discarded and FF7's default vibrato was used, "
              "which is what 'as if you were listening to it in FF7 itself' means"
            : "CONVERT: Radical Dreamers' LFO settings were carried across through the FF6-MEASURED cartridge "
              "laws (BSGAME shares V4's `$C9`/`$CB` LFO code: frequency = 102.63 / raw[1] Hz; amplitude = "
              "0.7276 x (raw[2] & $3F) units at C4, pitch-relative), re-quantised into FF7's shape-aware rate "
              "grid and depth law");
  } else {
    seq.diagnostics.push_back(options.arrange
                                  ? "ARRANGE: FF6's LFO settings were discarded and FF7's default vibrato "
                                    "was used, which is what 'as if you were listening to it in FF7 "
                                    "itself' means"
                                  : "CONVERT: FF6's LFO settings were carried across through the MEASURED "
                                    "cartridge laws (frequency = 102.63 / raw[1] Hz; amplitude = 0.7276 x "
                                    "(raw[2] & $3F) units at C4, pitch-relative), re-quantised into FF7's "
                                    "shape-aware rate grid and depth law");
  }
  if (variant == Ff6Variant::BsGame) {
    seq.diagnostics.push_back(
        "source driver: Radical Dreamers' AKAO SNES V4-BSGAME minor (driver at ARAM $0200; 60-byte "
        "DT/BSGAME command-length table at ARAM $1864, byte-identical to VGMTrans' BSGAME_VCMD_LEN_TABLE; "
        "note ladder $203B and pitch table $1FF5 shared with FF6; 36-byte song header at $2400 with the "
        "track region at $2424 and the instrument pages $2300/$2380). Its $C4-$F3 commands are FF6's "
        "unchanged; $F4 Volume(Alternate), $F7/$F8 absolute echo feedback/FIR, $F9/$FA CPU-controlled, "
        "$FB/$FC percussion on/off and $FD/$FE unknown are the BSGAME event map, and its tempo is VGMTrans' "
        "timer $27 law with no operand scale (== FF6's), measured against VGMTrans' MIDI for 01 Summer Day");
  } else {
    seq.diagnostics.push_back(
        variant == Ff6Variant::ChronoTrigger
            ? "source driver: Chrono Trigger's modified AKAO SNES V4 (CT command lengths at ARAM $15CC, "
              "CT meanings for $F9..$FD, timer 0 $2A with the +20/256 tempo scale); its `$C9`/`$CB` LFO rate "
              "and depth routines are FF6's CODE (measured: CT ARAM $18DE/$1908 vs FF6 $133C/$1366 differ only "
              "in scratch cells $98/$99 -> $9B/$9C and the output pointer $A2 -> $A5), so the FF6-measured law "
              "applies to CT unchanged; its `$CF`/`$D0`/`$D1` noise commands are the same opcodes as V4's"
            : "source driver: the AKAO SNES V4 (Final Fantasy VI) reference driver");
  }
  seq.tracks.resize(song.tracks.size());

  Tally tally;
  // ---- THE BSGAME `$E8` DURATION PLAN, FOR THE ONE CASE THE FF6 LADDER CANNOT DESCRIBE -----------
  //
  // FF6/CT (and every ladder-length BSGAME note) passes 0 and keeps the exact two-part splitter, so their
  // bytes are unchanged. A BSGAME note whose length came from `$E8` can be any 1..255 ticks, and the MODEL
  // keeps that span exactly: the emitter writes ONE event with `deltaTime` = the source ticks, and only the
  // FF7 byte gets an `0xA2 NextNoteLength` cue when the value is not directly a duration length. That is why
  // the tally line below says "cue", not "rounded" -- nothing is rounded.
  std::size_t bsGameOverriddenDurations = 0;
  std::size_t bsGameA2CueLengths = 0;
  const auto overriddenDurationFor = [variant, &bsGameOverriddenDurations, &bsGameA2CueLengths](
                                         const Ff6Note& note) -> int {
    if (variant != Ff6Variant::BsGame || !note.durationOverridden) return 0;
    ++bsGameOverriddenDurations;
    if (!ff6Ff7LengthIsDirect(note.duration)) ++bsGameA2CueLengths;
    return note.duration;
  };
  // HOW MANY TRACKS GOT AN IN-STREAM LOOP. Reported through the diagnostics (a `tally` line) so a
  // regression to metadata-only is visible in the conversion's own output rather than only in the probe.
  std::size_t loopsEmitted = 0;
  // ---- THE TEMPO IN FORCE AT EACH TICK, for the pan LFO's rate ------------------------------------
  //
  // THE DRIVER'S PAN-LFO TICK IS ONE SEQUENCER TICK (measured: 201 Ruined World's LFO half-periods are
  // 110/188/526/66 frames at 54 BPM = 43.2 ticks/s against a measured 43.6 ticks/s tick; 304 Corridors'
  // 260-frame half-periods at 111.61 BPM = 89.3 ticks/s against a measured 88.8). So a `$CD` site's
  // frequency in Hz is `tickHz / (2 * countdown)`, and `tickHz` depends on the tempo in force when the
  // site runs. Mid-song `$F0` changes are rare but real, so this builds a (tick -> operand) map up front
  // and the `$CD` case reads the last change at or before its own tick rather than assuming the head
  // tempo.
  std::vector<std::pair<std::int32_t, int>> tempoChanges;
  for (const Ff6Track& track : song.tracks) {
    for (const Ff6Event& event : track.events) {
      if (event.opcode == 0xF0) tempoChanges.emplace_back(event.tick, static_cast<int>(event.raw[0]));
    }
  }
  std::sort(tempoChanges.begin(), tempoChanges.end(),
            [](const auto& a, const auto& b) { return a.first < b.first; });
  const int headTempoOperand = song.tempoOperands.empty() ? 0 : song.tempoOperands.front();
  const auto bpmAtTick = [&](std::int32_t tick) {
    int operand = headTempoOperand;
    for (const auto& change : tempoChanges) {
      if (change.first > tick) break;
      operand = change.second;
    }
    return operand > 0 ? ff6BpmForTempoOperand(operand, variant) : 120.0;
  };
  // HOW MANY IN-STREAM TEMPO EVENTS WERE EMITTED. The source's `$F0` sites are the floor: every one
  // with a non-zero operand must become its own `0xE8`, so a shortfall is the dropped-change defect back.
  std::size_t tempoEventsEmitted = 0;
  // HOW MANY `$F1` TEMPO FADES WERE EMITTED. The source's `$F1` sites are the floor: 12 sites in 8 songs,
  // measured, so a shortfall is the dropped-tempo-fade defect returning.
  std::size_t tempoFadeEventsEmitted = 0;
  // HOW MANY FF7 ADSR EVENTS THE EXPLICIT `$DD`/`$DE`/`$DF`/`$E0` COMMANDS PRODUCED. Before this, the
  // answer was 0 for 739 source sites across 36 songs (they were dropped as one class).
  std::size_t adsrEventsEmitted = 0;
// AND THE ENVELOPES THAT CAME FROM THE CARTRIDGE'S PER-SLOT TABLE rather than from a command's operand.
// Counted apart because they answer a different question: `adsrEventsEmitted` is "did the sequence's ADSR
// commands survive", this is "did the slots' own envelopes reach the PSX side at all".
std::size_t adsrSlotEvents = 0;

  // ---- THE BSGAME ECHO STATE THE SONG ITSELF ASKS FOR -------------------------------------------
  //
  // BSGAME's `$F7 EchoFeedback` and `$F8 EchoFir` are ONE-byte absolute writes (FF6's `$F7`/`$F8` are
  // two-byte FADES). FF7 HAS NO ECHO FEEDBACK OR FIR COMMAND AT ALL: its reverb is a preset index plus a wet
  // depth, and docs/114 lists echo FIR/feedback as SNES-only, song-level state (`Sequence::snesEcho`) rather
  // than a lane. So these sites cannot become a sequence cue; what they CAN do is make the model's echo state
  // truthful instead of corpus-default. `bsGameLastEchoVolume` comes from `$F2 EchoVolume` (the S-DSP EVOL),
  // which the converter already maps to `0xEA` as well. Each site is counted in the conversion's loss ledger.
  int bsGameLastEchoVolume = -1;

  for (std::size_t t = 0; t < song.tracks.size(); ++t) {
    const Ff6Track& source = song.tracks[t];
    Build build;
    build.ff7 = &seq.tracks[t];
    build.octave = kFf6OctaveStartDefault;
    build.echoed = source.echoOn;
    // ---- THE CT/BSGAME PERCUSSION MODE, AS IT STANDS WHILE THE TRACK STREAM IS WALKED --------------
    //
    // `$FB PercussionOn` / `$FC PercussionOff` switch the note byte's meaning for the REST of the track, so
    // the state has to be tracked here rather than read from `Ff6Track::percussion` (which is only the value
    // at the track's END). In percussion mode a note is a DRUM INDEX: the DRIVER's own dispatcher (ARAM
    // $0507-$0542: `div ya,#14` -> noteIndex, copy to `$a5`, `call $0720`) passes the raw index to the
    // percussion routine, which replaces it with the table entry's key byte and the S-DSP pitch table turns
    // THAT into the pitch. The track's transpose/octave are never on that path -- and VGMTrans' CT model's
    // `noteIndex + 60 - transpose` would also move the note out of the drum kit's own key range, so it is not
    // copied. The emitted key is `60 + drumIndex`, and the bank row carries the entry's key. Radical
    // Dreamers' V4-BSGAME carries the same pair with the same zero-operand width, so it reuses this path;
    // its own kit TABLE is not located, which is the named approximation the report carries.
    bool ctPercussion = false;
  // THE TRACK TRANSPOSE AS IT STANDS, tracked for the percussion mode only. Melodic notes have it folded
  // into their absolute keys (decoder), but a DRUM NOTE's pitch comes from the kit row plus whatever pitch
  // offset the track carries: the CT output proof measured the base playing a drum a semitone ABOVE the
  // written file (kit key 67 vs 68, +99.6 cents) with the kit byte-identical, and the only remaining
  // difference is the source track's `$D9`. So inside a percussion section the transpose is expressed as a
  // model `0xC0` (the Player applies it to the drum key, and the `ct` writer writes it back as `$D9`),
  // and it is reset to 0 at `$FC` because the melodic keys after it are already absolute.
  int ctTransposePercussion = 0;
  bool ctPercussionOffsetEmitted = false;
    // THE PLAYER'S `0xC0` TRACK OFFSET IS NOT USED AT ALL ANY MORE (2026-10-20). `$D9`/`$DA` are folded into
    // the note keys by the decoder and no `0xC0`/`0xC1` is emitted (see the `$D9` case), so this track has no
    // separate transpose state to track: the previous `ctTranspose` variable existed only to clear/restore an
    // emitted offset, which was the DOUBLE-TRANSPOSE defect. The driver's own percussion path never applies a
    // transpose to a drum (measured at ARAM $0507-$0542), and with absolute keys neither do we.
    // The program the FF7 stream last emitted for this track, so a percussion program and the melodic
    // program on either side of a `$FB`/`$FC` pair can be restored without a spurious `0xA1`.
    int ctEmittedProgram = -1;
    int ctMelodicProgram = -1;
    // THE PROGRAM IN FORCE ON THE CARTRIDGE, as a `$DC` operand -- an S-DSP SRCN slot, NOT the mapped FF7
    // program. It is what a `$E1` AdsrDefault reloads the envelope for, and the SRCN slot is what keys the
    // CT per-program envelope table at ARAM `$1F80 + 2*program`.
    int ctSourceProgram = -1;
    if (source.echoOn) {
      build.pushRaw(0xC2, Category::Control, "ReverbOn", {});
    }
    // ---- THE DRIVER'S INITIAL SRCN, WHEN THE DECODE MEASURED ONE (CT EFFECTS) --------------------
    //
    // A V4-CT sound effect starts its voices with the S-DSP's SRCN at slot 2 and a stream only changes
    // it with `$DC`. Effects 0x00/0x4B/0x88/0xFE and the rest of the 17 no-`$DC` rows therefore sound
    // on slot 2 on hardware -- Mesen reads SRCN 2 for 0x4B voice 0 and 0xFE, while a `$DC`-carrying
    // effect keeps its own slot (0x41 = 4 and 3). The decode reports that initial program
    // (`Ff6Track::initialProgram`, from `Ff6DecodeOptions::initialProgram`); emitting it as the track's
    // first `0xA1` is what makes the resident bank play slot 2 instead of the bank default. Music never
    // sets it (-1 here), so every music sequence is byte-identical.
    if (source.initialProgram >= 0) {
      build.pushRaw(0xA1, Category::Control, "ProgramChange",
                    {static_cast<std::uint8_t>(source.initialProgram & 0x7F)});
      ctEmittedProgram = source.initialProgram & 0x7F;
      ctMelodicProgram = source.initialProgram & 0x7F;
      ctSourceProgram = source.initialProgram;
      tally.bump("the track's INITIAL program (the driver's SRCN before any $DC) emitted as 0xA1");
    }

    if (t == 0) {
      // THE METER AND TEMPO PROLOGUE. FF6's driver has no time-signature command, and tools that
      // identify a sequence as AKAO look for 0xFD/0xFE near the tempo; without the pair a converted file
      // renders but is not recognised.
      build.pushRaw(0xFD, Category::Meter, "TimeSignature", {48, 4});
      build.pushRaw(0xFE, Category::Meter, "Measure", {1, 0});
      if (options.reverbDepth >= 0) {
        build.pushRaw(0xEA, Category::Control, "ReverbDepth",
                      {static_cast<std::uint8_t>(options.reverbDepth & 0xFF),
                       static_cast<std::uint8_t>((options.reverbDepth >> 8) & 0xFF)});
      }
      // A HEAD TEMPO IS ONLY WRITTEN WHEN THE SOURCE HAS NO `$F0` AT TICK 0, AND THAT IS THE FIX FOR
      // R-7. FF7's `0xE8 Tempo` is an IN-STREAM command -- `akao_seq.cpp` gives it two operands and the
      // Player reads it wherever it appears -- so it can change the tempo mid-song, and the header period
      // is only the INITIAL value. This comment used to say "AKAO's tempo is SEQUENCER state - one tempo
      // for the whole song", and the `$F0` case below DROPPED every change on that belief.
      //
      // THE BELIEF WAS WRONG, and FF5's converter in this same tree disproves it: it emits **211 `0xE8`
      // Tempo events over its 67 songs** (FF4's V1 emits 135 over 66). MEASURED on FF6 before this fix:
      // **390 `$F0` sites across the 77 songs, 77 emitted, 312 dropped** -- so a song that changes tempo
      // played EVERY section at its final tempo. That is the user's "the tempos are off".
      //
      // `song.tempoOperands.front()` is the FIRST `$F0` in stream order, so the head tempo carries the
      // tempo the song opens with rather than the one it ends on, and the `$F0` case in the stream loop
      // emits every site (including this one, at its own tick) so nothing is written twice.
      const bool tempoAtTickZero = !song.tempoOperands.empty() && song.tracks[0].events.size() > 0 &&
                                   source.events.front().opcode == 0xF0 && source.events.front().tick == 0;
      const int headTempo = song.tempoOperands.empty() ? 0 : song.tempoOperands.front();
      if (headTempo > 0 && !tempoAtTickZero) {
        const std::uint16_t period = ff6PeriodForTempoOperand(headTempo, variant);
        build.pushRaw(0xE8, Category::Tempo, "Tempo",
                      {static_cast<std::uint8_t>(period & 0xFF),
                       static_cast<std::uint8_t>(period >> 8)});
        seq.diagnostics.push_back(
            std::string(variant == Ff6Variant::BsGame ? "head tempo: BSGAME $F0 operand "
                                                      : "head tempo: FF6 $F0 operand ") +
            std::to_string(headTempo) + " -> " +
            std::to_string(static_cast<long long>(ff6BpmForTempoOperand(headTempo, variant))) +
            " BPM, FF7 period " + std::to_string(period));
      } else if (headTempo == 0) {
        tally.bump("no $F0 in the stream: the FF7 header carries no tempo and the transport decides");
      }
      if (song.tempoChangeCount > 1) {
        tally.bump("a song with MORE THAN ONE $F0: EVERY one is now emitted as its own 0xE8 at its own "
                   "tick, so the tempo changes where the source changes it");
      }
      // Rule E-1: the echo decision is ONE global switch, and a song whose tracks disagree cannot be
      // represented by one. It says so rather than picking.
      if (options.echo == Ff6ConvertOptions::EchoPolicy::GlobalFromSong) {
        std::size_t withEcho = 0;
        std::size_t without = 0;
        for (const Ff6Track& tr : song.tracks) {
          if (tr.end == Ff6TrackEnd::NotStarted) continue;
          if (tr.echoOn) ++withEcho; else ++without;
        }
        if (withEcho > 0 && without > 0) {
          tally.bump("echo routing DISAGREES between tracks: FF7's 0xC2/0xC3 are global, so one switch "
                     "cannot represent it (Rule E-1)");
          seq.diagnostics.push_back(
              "echo: " + std::to_string(withEcho) + " track(s) ask for echo and " +
              std::to_string(without) +
              " do not. FF7's reverb send is GLOBAL and FF6's is per voice, so this song cannot be "
              "represented exactly; the global switch is on because more tracks ask for it than not.");
        }
      }
    }

    // ---- the track's own stream, in tick order -------------------------------------------------
    const std::vector<MergeItem> timeline = mergedTimeline(source);
    // THE LOOP'S EXISTENCE AND ITS TICK ARE TWO THINGS, and `loopTick > 0` conflated them until now: a
    // track whose `$F6` returns to its OWN FIRST BYTE has a loop point at tick 0, and the sentinel read
    // that as "this track does not loop", so the track was exported with loop metadata and no in-stream
    // `0xC8`/`0xCA` at all -- it played once and stopped. MEASURED (`tests/ff6_opcode_widths.cpp`, the
    // FF6 gate, after `akao_snes_v4.cpp` stopped stamping `loopTick` with the `$F6`'s own tick): 338 of
    // 458 looped tracks carried the pair, and the 120 missing were exactly the ones whose loop point is
    // tick 0. The tick was never the right flag; `Ff6TrackEnd::GotoLoop` is.
    const bool hasLoop = source.end == Ff6TrackEnd::GotoLoop || source.ctContinuationRomAddress != 0;
    const std::uint32_t loopTick =
        hasLoop ? static_cast<std::uint32_t>(std::max(0, source.loopTick)) : 0;
    // A CT CONTINUATION CLOSES THE LOOP AT THE GAME'S LOOP END WHEN IT ENDS AFTER THE CODA (e.g. CT 102
    // / CT 122, where `source.end == End`). When the continuation itself reaches a terminal `$F6` loop
    // (`source.end == GotoLoop`, e.g. CT 205 Lavos' Theme or FF6 Dancing Mad), the final loop spans up to
    // the track's own end so the entire multi-loop sequence plays cleanly before wrapping.
    const bool continuesAfterLoop =
        source.ctContinuationRomAddress != 0 && source.ctLoopEndTick >= 0 &&
        source.end != Ff6TrackEnd::GotoLoop;
    bool loopMarked = false;
    bool loopClosed = false;

    // ---- HOW AN FF6 FIGURE IS SPELLED IN FF7 ----------------------------------------------------------
    //
    // FF7 HAS TWO DIFFERENT OPCODES FOR THE TWO HALVES OF WHAT FF6'S FLAG DOES, and the user's reference
    // MIDI (`awakening_flute_whatitssupposedtobe.mid`, 28 notes) is the measurement that says so:
    //
    //   * the note an `$E4` arms ATTACKS but is not released, so its span still reaches the next note. That is
    //     `0xD0 LegatoOn` -- "do not cut the note", the envelope still restarts. (`akao_seq.cpp` already
    //     honours it for the span: the two-tick cut applies only `if (!slur && !legato)`.)
    //   * the notes after it are RETUNED into the voice that is still sounding. That is `0xCC`/`0xCD`, and
    //     `player.cpp` decides it with `slurOfTrack[t] && prevNoteEndOfTrack[t] >= e.tick`.
    //
    // Emitting only `0xCC` cannot say both: a note inside a slur window that follows a sounding note is
    // RETUNED, so an armed note placed inside one loses its attack -- which is why every earlier attempt
    // either attacked too much (fixed two-note windows) or slurred the whole line (sticky flag).
    //
    // The reference MIDI's articulation: attacks at ticks 0, 120, 144, 192, 240, 312, 384, 408, 432, 456,
    // 552, 576, 624, 672, 768 and retunes at 6, 168, 216, 264, 288, 360, 396, 420, 444, 582, 600, 648, 744 --
    // 15 attacks and 13 retunes over chains of 2-3 notes. The retunes are exactly the notes whose
    // predecessor's written end reaches their tick while the flag is set, and the attacks are the armed notes
    // plus every note whose predecessor has ended.
    const std::vector<Ff6Note>& notes = source.notes;
    const auto isRestByte = [](const Ff6Note& n) {
      return (n.cls == Ff6NoteClass::Index13) == kFf6Index12IsTie;
    };
    // `retune[i]`: this note retunes a voice that is still sounding instead of attacking it.
    //
    // A FIGURE BENDS EVERY NOTE IN IT, and the figure is what `$E4` .. `$E5` marks. Inside it a note retunes
    // when the note before it is still sounding (`>=`, the same comparison `player.cpp` uses); when the note
    // before it has ENDED the note RETRIGGERS even though the slur is still on -- the user's own description
    // of Gau's theme: "E4's a longer note and stops before the next note so the note retriggers ... because
    // note ends before next note plays, next note starts fresh with slur still on". The note a fresh `$E4`
    // introduces is the exception: it attacks, which is what the `$E4` is for.
    //
    // `$E6 LEGATOON IS A HOLD, NOT A BEND, AND THE USER'S EAR SETTLED IT: "In Kefka's theme the snare is
    // slurring when I think it actually uses legato, not slurring." Kefka's drum track is 38 `$E6` sites and
    // ZERO `$E4`, and it was emitting `0xCC SlurOn` in front of every abutting snare hit -- retuning a drum,
    // which is exactly what the user heard. So the retune set is `$E4`'s alone; `$E6` still emits the hold
    // (`0xD0`/`0xD1`, no two-tick cut) because that is what "legato" means in FF7's own vocabulary -- the
    // same split FF7 makes between `0xCC` (retune) and `0xD0` (do not cut).
    //
    // `slurRetune` (the one-shot gate's single note) is NOT what bounds this: the gate said which note the
    // driver's key-on decision touched, but the user hears the whole figure slide, and bounding it to one note
    // left the G#3 -> A3 bend out of Gau's theme.
    std::vector<char> retune(notes.size(), 0);
    for (std::size_t i = 0; i < notes.size(); ++i) {
      const Ff6Note& n = notes[i];
      if (n.cls != Ff6NoteClass::Note) continue;
      if (!n.slur) continue;    // only `$E4` bends; `$E6` holds and re-attacks
      if (n.slurArmed) continue;  // the note a fresh `$E4` introduced: it ATTACKS
      if (i == 0) continue;
      const Ff6Note& prev = notes[i - 1];
      if (isRestByte(prev)) continue;
      if (prev.tick + prev.duration < n.tick) continue;  // the previous note has ended: fresh attack
      retune[i] = 1;
    }
    // KEYED BY THE NOTE'S OWN ROM ADDRESS, not by pointer arithmetic into `source.notes`. The reviewer named
    // the hazard and it is real: `&n - notes.data()` is only right if the timeline holds pointers into exactly
    // this vector in this order, and a filtered or copied note list would silently index the wrong note -- a
    // slur figure drawn and sounded at the wrong place, with no error anywhere. Every note-class byte has its
    // own address, so the map cannot collide.
    std::map<std::uint32_t, char> retuneByAddress;
    for (std::size_t i = 0; i < notes.size(); ++i) {
      if (retune[i]) retuneByAddress[notes[i].address] = 1;
    }

    for (const MergeItem& item : timeline) {
      // Advance the build's clock to the item's tick. In a well-formed track this is exact: the notes
      // already carry their own cumulative ticks and the commands sit between them. A command that
      // arrives BEFORE the clock (which a loop can produce) is emitted at the clock rather than moving it
      // backwards, because a sequence cannot travel back in time within one pass.
      build.tick = std::max(build.tick, item.tick);

      // Mark where the loop returns to, using the tick the decoder recorded rather than a re-derivation.
      // The tick is widened rather than the comparison narrowed: a loop tick is a non-negative count of
      // ticks, and `item.tick` is signed only because the model carries -1 for "not a note".
      //
      // AND EMIT THE IN-STREAM LOOP, WHICH WAS THE MISSING HALF. `Track::loops`/`loopPoint`/`loopEnd` are
      // the EDITOR's and this engine's channel; an exported AKAO sequence loops only through a `0xC8
      // LoopStart` .. back-edge pair, and `akao_encode.cpp` writes loop bytes ONLY for events of
      // `Category::Loop`. MEASURED before this (`scratch/ff6/loop_export.exe`, all 77 songs): **61 songs
      // carried loop metadata on at least one track, 458 tracks in total, and 0 of them carried an
      // in-stream Loop event** -- so a PSF exported from any looping FF6 song played once and stopped,
      // while the app looped it correctly from the metadata. That is the user's "some looped sequences are
      // not looping and are not being treated like FF4 and FF7 treat them", and it is the same defect FF5's
      // converter fixed on its side (docs/51 section 11; `akao_snes_v3_convert.cpp` ~1327-1392).
      //
      // FF6's `$F6 Goto` is an unconditional back-edge the driver keeps taking, so the loop is INFINITE and
      // the matching back-edge is FF7's `0xCA LoopAgain` -- no operands, returns to the enclosing `0xC8` for
      // ever. `0xC9 LoopUntil` is the COUNTED close and is not what a `$F6` means; FF6's counted loops are
      // `$E2`/`$E3`, which this converter already represents as the track's loop point rather than as FF7
      // nesting.
      if (hasLoop && !loopMarked && static_cast<std::uint32_t>(std::max(0, item.tick)) >= loopTick) {
        build.pushRaw(0xC8, Category::Loop, "LoopStart", {});
        build.ff7->loops = true;
        loopMarked = true;
        ++loopsEmitted;
      }
      // THE BACK-EDGE GOES AT THE GAME'S LOOP END WHEN A CT CONTINUATION WAS DECODED. A `$F6` loop is
      // infinite, so its close is `0xCA LoopAgain`; for a continuation track that close must land where the
      // game's loop ends (`ctLoopEndTick`), NOT after the coda, or an exported file would loop over the
      // ending and the model's loop range would name the coda's last byte. The coda events follow it.
      if (hasLoop && loopMarked && !loopClosed && continuesAfterLoop &&
          static_cast<std::uint32_t>(std::max(0, item.tick)) >=
              static_cast<std::uint32_t>(source.ctLoopEndTick)) {
        build.pushRaw(0xCA, Category::Loop, "LoopAgain", {});
        loopClosed = true;
        tally.bump("a CT continuation track closes its 0xC8 loop at the game's loop end (0xCA LoopAgain) "
                   "and then plays the decoded coda -- the loop range keeps the game's end, not the ending's");
      }

      if (item.isNote) {
        const Ff6Note& note = *item.note;
        const bool isTie = (note.cls == Ff6NoteClass::Index12) == kFf6Index12IsTie;
        const bool isRest = (note.cls == Ff6NoteClass::Index13) == kFf6Index12IsTie;
        const Kind kind = isRest ? Kind::Rest : (isTie ? Kind::Tie : Kind::Note);

        // ---- CHRONO TRIGGER'S PERCUSSION MODE: THE NOTE IS A DRUM INDEX, NOT A PITCH -----------------
        //
        // The user's report: "Drum kits aren't supported correctly, they're blipping." Before this the
        // notes were kept at their melodic keys (`octave*12 + noteIndex + transpose`) and played through the
        // track's last program, so a drum hit was the WRONG SAMPLE several octaves away from its own key --
        // which is exactly what a blip is. While `$FB` is in force the note byte selects a table entry
        // instead, and VGMTrans' AKAOSNES_V4_CT model is the reference reading of the driver:
        //
        //     key     = noteIndex + 60 - transpose         (KEY_BIAS; transpose from `$D9`/`$DA`)
        //     program = the drum kit's program              (DRUMKIT_PROGRAM in VGMTrans; here the bank's
        //                                                    reserved range, one row per drum index)
        //
        // The bank row reached by that program carries the entry's own pitch (its unityKey is built from
        // `entry.key`) and its pan, so the note itself needs nothing else: the written duration, the tie and
        // the rest classes are the driver's own and stay on their normal path below.
        if (ff6VariantHasPercussionMode(variant) && ctPercussion && kind == Kind::Note) {
          const int drumIndex = note.noteIndex;  // 0..11: the only indices a note byte can name
          const int drumProgram = kFf6CtPercussionProgramBase + drumIndex;
          if (ctEmittedProgram != drumProgram) {
            build.pushRaw(0xA1, Category::Control, "ProgramChange",
                          {static_cast<std::uint8_t>(drumProgram & 0x7F)});
            ctEmittedProgram = drumProgram;
          }
          // KEY_BIAS 60 only; the track's transpose is NOT applied (the driver's percussion dispatcher
          // hands the routine the raw index -- see the block above).
          emitNoteLike(build, note.duration, kind, drumIndex + 60, false, tally,
                       overriddenDurationFor(note));
          tally.bump(variant == Ff6Variant::BsGame
                         ? "a BSGAME percussion-mode note emitted as the kit's PROGRAM 64+drumIndex at key "
                           "60+index (the same path CT proved; the BSGAME kit table itself is a NAMED GAP)"
                         : "a CT percussion-mode note emitted as the kit's PROGRAM 64+drumIndex at key 60+index");
          continue;
        }

        // ---- FF6's SLUR AND LEGATO, NOW ACTUALLY EMITTED (Rule S-1) --------------------------------
        //
        // The user's request: "FF6 does support slurring the same way as FF7 supports Slurring ... We need
        // to enable slurring in FF5 and 6 please."
        //
        // WHAT WAS WRONG. The decoder has carried the driver's flag onto every note it covers since the
        // FF6 round -- `Ff6Note::slur` / `Ff6Note::legato`, and docs/50 section 9 counts 9,415 `$E4` sites
        // in 45 of the 77 songs -- but the EMITTER used them for nothing at all. `note.slur` reached one
        // census counter and one tally line, and every slurred note came out as an ordinary note: a fresh
        // attack on every note of every slurred passage.
        //
        // WHY THE TARGET'S `0xCC` IS THE RIGHT COUNTERPART, from the two drivers rather than from the
        // similarity of the names (docs/49 section 8.4, docs/50 section 6):
        //
        //   * FF6's flag re-sets the held latch `$0059` on every note byte, so the key-off at `$034C` is
        //     skipped and the voice is never released; and after the first slurred note has consumed the
        //     one-shot gate `$005D`, the key-on is suppressed as well, so the envelope is not restarted.
        //   * FF7's `0xCC` makes the next note RETUNE the sounding voice instead of re-attacking it, and
        //     `player.cpp` retargets the previous note's own note-off to the end of the slurred note, so
        //     the voice is never released either. Its FIRST note after SlurOn has nothing to bend from and
        //     therefore sounds normally -- FF6's one-shot gate, reached by a different mechanism.
        //
        // THE LENGTH IS NOT TOUCHED, which is the whole of Rule S-1: VGMTrans models FF6's slur as
        // `dur = len` (no two-tick cut) and the driver's own slur path does not read the duration at all,
        // so this emits state and leaves every note's written length alone.
        //
        // THE STATE MACHINE IS DRIVEN BY THE NOTES, NOT BY THE `$E4`/`$E6` COMMANDS, because the flag is
        // the decoder's own reading of the driver: `$E5 SlurOff` and `$E7 LegatoOff` are four-byte `ret`
        // stubs (`$0FD3`) that clear nothing, and only a REST clears the flag (docs/49 section 8.4). So a
        // run ends where the decoder says it ends, and a `$E4` with no note after it emits nothing.
        //
        // EVERY NOTE-CLASS BYTE DECIDES, INCLUDING THE REST THAT ENDS THE RUN. The first version ran this
        // check on `Kind::Note` only, on the reasoning that "a tie or a rest is not a key-on, so the next
        // NOTE decides where the `0xCD` lands". That is what put a rest INSIDE the window: the decoder clears
        // both flags while it processes the rest byte (docs/49 section 8.1, `$04B0`/`$04B3`), so the rest is
        // where the run ends and it is not a slurred event itself -- and the user's words for it were "if a
        // stop happens on a note, it technically needs to stop before that note". Holding the run open across
        // the rest also MERGED two separate figures into one window whenever a `$E4`/`$E6` followed the rest,
        // which is the "strings are over slurring" report: the amber region and its arcs ran over silence and
        // into the next section.
        //
        // A TIE still cannot open or close anything by itself: the tie class does not touch the flags, so a
        // tie carries whatever state is in force and this comparison is a no-op for it.
        {
          // THE STRETCH IS FF7's LEGATO; THE RETUNE RUNS INSIDE IT ARE FF7's SLUR. See the block above the
          // timeline walk for why one opcode cannot say both: an armed note must ATTACK (so it cannot be
          // inside `0xCC`) while its span still has to reach the next note (so it cannot be cut either).
          const auto it = retuneByAddress.find(note.address);
          const bool wantRetune = it != retuneByAddress.end() && it->second != 0;
          const bool uncutFlag = note.slur || note.legato;
          // ---- `0xD0 LegatoOn` IS "UNCUT, ATTACKS KEPT" -- AND IT MUST NOT OVERLAP A SLUR WINDOW -------
          //
          // The user: "it seems legato is being turned on somewhere but never getting shut off before the
          // trumpet plays so the trumpet sounds bad." The hold used to be opened for `note.slur ||
          // note.legato` and left open while either flag was set, so on `303 The Fierce Battle` track 1 --
          // the track that plays the 7thpulse and then, from tick 3312, the trumpet -- FF7's LEGATO state
          // ran from the `$E4` at tick 48 to the end of the track with no `0xD1` before the trumpet.
          //
          // FF6's `$E4` is a SLUR, and the slur is already stated by `0xCC`/`0xCD` around this loop (the
          // retune figures). The hold is the OTHER half of Rule S-1 -- "do not cut the note; the envelope
          // still restarts" -- which an `$E4` figure's ARMED note needs, because it attacks and is still
          // uncut. So the hold is opened only for a flagged note that is NOT inside a slur window, and the
          // two states can no longer overlap (checked by `tests/ff6_slur_windows.cpp`, which is what caught
          // the first version of this fix dropping the hold altogether: the uncut span has to be stated by
          // SOMETHING, or the FF7 encoder's own `if (!slur && !legato) duration -= 2` cuts it on the way
          // back out, and ~1,000 of the corpus's armed notes became "full span with no state").
          if (wantRetune != build.slurEmitted) {
            build.pushRaw(wantRetune ? 0xCC : 0xCD, Category::Control, wantRetune ? "SlurOn" : "SlurOff", {});
            build.slurEmitted = wantRetune;
            if (wantRetune) {
              tally.bump("an FF6 retune run is emitted as FF7 0xCC SlurOn (Rule S-1)");
            }
          }
          const bool holdOn = uncutFlag && !build.slurEmitted;
          if (holdOn != build.legatoEmitted) {
            build.pushRaw(holdOn ? 0xD0 : 0xD1, Category::Control, holdOn ? "LegatoOn" : "LegatoOff", {});
            build.legatoEmitted = holdOn;
            if (holdOn) {
              tally.bump("an FF6 flagged note that ATTACKS is held with 0xD0 (uncut, outside a slur window)");
            }
          }
        }

        int key = note.key;
        // A per-sample transpose moves where the NOTE is named, not how the source sounds.
        if (!options.replaceSoundbank) {
          int program = note.program;
          if (program < 0) program = source.lastProgram;
          if (const auto it = options.instrumentTransposeSemitones.find(program);
              it != options.instrumentTransposeSemitones.end()) {
            key += it->second;
          }
        }
        // THE SPAN IS UNCUT UNDER EITHER STATE -- Rule S-1, and it is the FF6 FLAG's business, not the
        // emitted opcode's: an `$E4` slur and an `$E6` legato both mean the driver's `duration - 2` release
        // cut does not apply, in FF6 and in FF7 alike. So the note's own flags are passed as well as the
        // two emitted states, and splitting the `0xD0` emission above (which is legato-only now) does NOT
        // change one note's duration -- `tests/ff6_slur_windows.cpp` and the note counts per song hold.
        emitNoteLike(build, note.duration, kind, key,
                     note.slur || note.legato || build.slurEmitted, tally,
                     overriddenDurationFor(note));
        continue;
      }

      const Ff6Event& ev = *item.event;
      const std::uint8_t a = ev.raw[0];
      const std::uint8_t b = ev.raw[1];
      switch (ev.opcode) {
        case 0xC4:  // Volume
          // THE TRACK'S VOLUME CELL, AND ONE OF THE TWO CELLS A CT TRACK HAS. FF6's `$C4` and `$C5` share ONE
          // cell (the driver's per-track volume), exactly as FF5's `$D2`/`$D3` do -- so they must share one
          // FF7 cell too, and that is why this is `0xA8 Expression` rather than `0xA3 Volume`: the fade
          // opcode ramps EXPRESSION, so a `$C4` written into the volume cell would leave the fade with
          // nothing to start from. CT adds the second cell, `$FD VolumeAlt` (see the `$FD` case), which the
          // hardware multiplies with this one; `emitCombinedVolume` writes the product so neither write can
          // silently replace the other.
          build.ctVolume = static_cast<int>(volumeToFf7(a));
          emitCombinedVolume(build, "$C4 volume emitted as 0xA8 Expression (the product with a CT "
                                   "VolumeAlt when one is in force)",
                             tally);
          break;
        case 0xC5:  // VolumeFade: (fadeLength, targetVolume)
          // THE OPERANDS WERE THE WRONG WAY ROUND, AND THAT IS THE USER'S "the volume fade outs ... are
          // being missed". FF7's `0xA9` is `(length, target)` -- that is the order the decoder's table gives
          // it, the order `player.cpp` reads it and the order FF4's and FF5's converters emit it -- and this
          // case emitted `(target, length)`.
          //
          // WHAT IT COST, MEASURED on "118 Gau" (its nylon guitars are the parts that fade, and the user
          // named them): the source's `$C5 (C0, 00)` -- fade to silence over 192 ticks -- became
          // `0xA9 {00, C0}`, which the player reads as length 0 (its own "0 means 256" rule) and target
          // `C0 & 7F` = 64. A fade from the current expression to the value it already held: a NO-OP. Every
          // fade-OUT in every song was inaudible by construction, and the fades that survived were the wrong
          // shape -- `$C5 (C0, 14)` (192 ticks to volume 20) became a 20-tick drop to 64.
          if (options.convertSwellsToExpressionFade) {
            anchorExpression(build, tally);
            // THE TARGET IS THE PRODUCT TOO, for the same reason the absolute writes are (a CT track's
            // `$FD VolumeAlt` multiplies this cell's value). The fade ramps the model's one cell linearly
            // from the current product to this one; while a `$FD` is in force the intermediate levels are
            // therefore the linear ramp, not the exact product curve -- a second-order difference that is
            // named here rather than modelled with per-tick events.
            const int targetVolume = static_cast<int>(volumeToFf7(b));
            const int target =
                std::clamp((targetVolume * build.ctVolumeAlt + 63) / 127, 0, 127);
            build.pushRaw(0xA9, Category::Control, "ExpressionFade",
                          {static_cast<std::uint8_t>(a), static_cast<std::uint8_t>(target)});
            build.ctVolume = targetVolume;
            build.expression = target;
          } else {
            tally.bump("$C5 volume fade dropped (convertSwellsToExpressionFade is off)");
          }
          break;
        case 0xC6:  // Pan
          build.pushRaw(0xAA, Category::Control, "Pan", {panToFf7(a)});
          break;
        case 0xC7:  // PanFade: (fadeLength, targetPan)
          // The same swap as `$C5`, corrected the same way. FF7's `0xAB` is `(length, target)`.
          build.pushRaw(0xAB, Category::Control, "PanFade", {static_cast<std::uint8_t>(a), panToFf7(b)});
          break;
        case 0xC8: {  // PitchSlide / Portamento: (length, semitones)
          // ---- THE USER'S REPORT: "The Fierce Battle's pitch slides are broken." ----
          //
          // FF7 HAS THE RAMP COMMAND AND THIS EMITTED A TRANSPOSE INSTEAD. `0xA4 PitchSlide (length, signed
          // semitones)` is in the model's own table (akao_seq.cpp), the player glides to the target over
          // `length` ticks and clears the offset at the next note-on (player.cpp's 0xA4 case), and both the
          // piano roll's note bends and the effect lanes already read it. FF6's `$C8` carries exactly that
          // pair, and the sibling driver's converter has emitted `0xA4` for its own `$D6 PitchSlide` all along
          // (akao_snes_v3_convert.cpp) -- so this is the same command converted the same way, not a new idea.
          //
          // WHAT THE OLD EMISSION DID, measured on `303 The Fierce Battle` (song 44) AFTER the walk fix that
          // made both sites reachable: tracks 0 and 1 each carry `$C8 30 FA` at tick 2496 (six semitones
          // down) and `$C8 30 06` at tick 3264 (six up). Emitted as an immediate `0xC0 Transpose`, the first
          // left both tracks six semitones FLAT for the next 768 ticks and the second then left them six
          // semitones SHARP to the end of the song -- a persistent tritone, which is what the user heard. The
          // user's own reference (`fierce_example_repeat.mid`, and their words "a pitch bend down on the first
          // part, and up on the second") has each gesture RAMP over about half a beat and RESET at the next
          // note: that is what `0xA4` does and what `0xC0` cannot do at all.
          //
          // THE OPERANDS GO OUT RAW, like FF5's. `length` is the written operand; the handler stores
          // `length + 1` as a countdown, so a written 0 is ONE step, not FF7's "0 means 256". `semitones` is
          // the signed byte. WHETHER THE HARDWARE MOVES EXACTLY THAT MANY SEMITONES IS UNRESOLVED (docs/49
          // Q-9: the accumulator's scaling is unread) and NO SCALING FACTOR IS INVENTED HERE -- the same
          // position FF5's `$D6` takes, whose phrase-versus-hardware disagreement is recorded in its converter.
          const int semitones = static_cast<std::int8_t>(b);
          const std::uint8_t length = a == 0 ? 1 : a;
          // THE OPERANDS GO OUT RAW, as on FF6. Whether a `$C8` semitone byte can exceed the register is a
          // question for the CHIP, not for this converter: the S-DSP's PITCH register is 14 bits, so the
          // driver's computed value WRAPS (mask 0x3FFF) rather than clipping. Bounding the slide here was
          // tried and rejected on measurement: it flattened the very sweep the hardware trace shows (the
          // `999 Voice of Lavos` carrier register moves ~4,500 cents p-p). `PitchRange::WrapSnes` is what
          // reproduces that wrap in the Player, for every S-DSP source.
          build.pushRaw(0xA4, Category::Control, "PitchSlide",
                        {length, static_cast<std::uint8_t>(semitones & 0xFF)});
          tally.bump("$C8 portamento emitted as FF7's own 0xA4 PitchSlide ramp (length, signed semitones)");
          break;
        }
        case 0xC9: {  // VibratoOn: (delay, frequencyOperand, amplitudeOperand)
          // BOTH MODES carry the song's own vibrato through the MEASURED laws (docs/82 3.1). The 2026-10-18
          // arrange experiment (FF7's fixed 96/1/6 + depth 10 for every source) was measured against the
          // cartridge and was wrong twice over: FF6's corpus vibrato is 5.70 Hz, and a fixed 96-tick delay
          // at FF6's slower tick domain lands 2x late (the ending theme: 0.86 s native, 1.71 s arranged).
          // The arrangement changes the TIMBRE - the samples - not the song's expression.
          //
          // THE OPERAND ROLES ARE THE MEASURED ONES: `b` (raw[1]) is the FREQUENCY knob
          // (f = kFf6LfoHalfClockHz / b) and `ev.raw[2] & $3F` is the AMPLITUDE knob (pitch-relative p-p,
          // kFf6LfoAmpCentsPerStep cents per step). The old coupled reading is gone.
          //
          // THE SHAPE is the measured policy, on TWO axes (header's shape block): the waveform that best
          // fits the rate grid (16-entry triangle, else 20-entry sine, else the square) and the ONSET - the
          // cartridge ramps its vibrato in over the first four cycles when the `$C9` delay operand is
          // non-zero (337 of 340 corpus sites), and FF7's ramped forms 08/0A/00 reproduce exactly that, so
          // the emitted shape is the ramped variant whenever the delay operand is non-zero. See
          // `ff6ConvertLfoRate`.
          const bool ramped = a != 0;
          const Ff6LfoConversion conv = ff6ConvertLfoRate(b, ramped);
          const int depth = ff6LfoDepthForAmplitude(ev.raw[2] & 0x3F);
          build.pushRaw(0xB4, Category::Control, "Vibrato",
                        {static_cast<std::uint8_t>(ff6ConvertLfoDelay(a, kFf6DelayTickHz)),
                         static_cast<std::uint8_t>(conv.targetRate),
                         static_cast<std::uint8_t>(conv.shape)});
          build.pushRaw(0xB5, Category::Control, "VibratoDepth", {static_cast<std::uint8_t>(depth)});
          seq.diagnostics.push_back(
              "vibrato at tick " + std::to_string(ev.tick) + ": FF6 frequency operand " +
              std::to_string(b) + " (amplitude operand " + std::to_string(ev.raw[2] & 0x3F) + ", delay " +
              std::to_string(a) + (ramped ? ", ramped onset" : ", no onset ramp") + ") = " +
              std::to_string(conv.sourceHz) + " Hz -> FF7 shape " + std::to_string(conv.shape) +
              " code " + std::to_string(conv.targetRate) + " = " + std::to_string(conv.targetHz) +
              " Hz, rate error " + std::to_string(static_cast<long long>(conv.errorCents)) +
              " cents; depth " + std::to_string(depth) + " = " +
              std::to_string(ff7LfoRenderedCentsPp(depth)) + " cents p-p" +
              (conv.clamped ? " (CLAMPED to the target's range)" : ""));
          switch (lfoShapeClass(conv.shape)) {
            case 0:
              tally.bump(ramped ? "$C9 vibrato emitted as FF7's 16-entry triangle (the cartridge's waveform), "
                                 "with the cartridge's 3-cycle onset ramp"
                               : "$C9 vibrato emitted as FF7's 16-entry triangle (the cartridge's waveform)");
              break;
            case 1:
              tally.bump(ramped ? "$C9 vibrato emitted as FF7's 20-entry sine: the triangle's rate grid could "
                                 "not hold this frequency within 250 cents, with the 3-cycle onset ramp"
                               : "$C9 vibrato emitted as FF7's 20-entry sine: the triangle's rate grid could "
                                 "not hold this frequency within 250 cents");
              break;
            default:
              tally.bump("$C9 vibrato emitted as a square: its rate is above every smooth FF7 form");
              break;
          }
          break;
        }
        case 0xCA:  // VibratoOff
          build.pushRaw(0xB6, Category::Control, "VibratoOff", {});
          break;
        case 0xCB: {  // TremoloOn: the same measured operand roles as `$C9`
          // The rate is the same LFO clock as the vibrato (one driver routine feeds both, docs/50 2.2/3),
          // so it uses the same measured conversion and the same onset-ramp rule. THE DEPTH IS A STATED
          // STAND-IN: docs/50 2.2 leaves the tremolo output unit unestablished, so the conversion reuses
          // the vibrato's measured amplitude law (the driver's depth/phase routine is shared) and COUNTS
          // it rather than claiming a law.
          const Ff6LfoConversion conv = ff6ConvertLfoRate(b, a != 0);
          build.pushRaw(0xB8, Category::Control, "Tremolo",
                        {static_cast<std::uint8_t>(ff6ConvertLfoDelay(a, kFf6DelayTickHz)),
                         static_cast<std::uint8_t>(conv.targetRate),
                         static_cast<std::uint8_t>(conv.shape)});
          build.pushRaw(0xB9, Category::Control, "TremoloDepth",
                        {static_cast<std::uint8_t>(ff6LfoDepthForAmplitude(ev.raw[2] & 0x3F))});
          tally.bump("$CB tremolo converted through the measured LFO rate law; its DEPTH uses the vibrato "
                     "amplitude law because the tremolo output unit is unmeasured (docs/50 2.2)");
          if (conv.clamped) tally.bump("a tremolo rate clamped to the target's range");
          break;
        }
        case 0xCC:  // TremoloOff
          build.pushRaw(0xBA, Category::Control, "TremoloOff", {});
          break;
        case 0xCD: {  // the pan effect: a TRIANGLE PAN LFO, measured (docs/94 section 6H)
          // THE USER'S REPORT: "Ruined World's missing panbrello". This used to be dropped on the FF6
          // reading that `$CD` is a one-way slide, which docs/50 section 4 itself recorded as unresolved.
          // THE MESEN MEASUREMENT SETTLED IT (`scratch/ct/pan_operand_law.md`, from the driver's own state
          // cells at ARAM $1998/$083F and per-emulated-frame DSP traces):
          //   * countdown reload = (speed + 1) & $FE ticks; the tick IS one sequence tick;
          //   * the handler clears the accumulator, so the sweep starts at CENTRE and the pan is
          //     `128 + acc/256` (0..255, centre 128);
          //   * the target operand sets the HALF-DEPTH `panM` = target & $7F, mirrored (`^ $7F`) when bit 7
          //     is set; the extremes are `128 +/- panM` = `64 +/- panM/2` in 0..127 pan units;
          //   * half period = countdown ticks, so `f = tickHz / (2 * countdown)`, and `tickHz` is the
          //     tempo's tick rate -- 201 at 54 BPM gives 0.911 Hz for speed 24 (measured 0.9106), 304 at
          //     111.61 BPM gives 0.231 Hz for its speed-192 sites (measured 0.2311). The old "21.9/speed"
          //     constant was THIS song's tick rate/2, not a universal law.
          //
          // THE TARGET IS FF7'S REAL PAN LFO, which the Player already applies: `0xBD` depth (the model's
          // swing is `depth/128`, and the driver's is `panM/128`, so the operand IS `panM`), then `0xBC`
          // (rate code on the 16-entry TRIANGLE form -- the measured waveform -- and the form id).
          const int countdown = (static_cast<int>(a) + 1) & 0xFE;
          int panM = static_cast<int>(b & 0x7F);
          if ((b & 0x80) != 0) panM ^= 0x7F;  // the handler's `eor a,#$7F` mirror at ARAM $1413
          if (countdown <= 0) {
            tally.bump("$CD pan LFO dropped: its speed operand gives a zero-length driver period");
            break;
          }
          const double tickHz = bpmAtTick(ev.tick) * 48.0 / 60.0;  // the model's PPQN is 48
          const double sourceHz = tickHz / (2.0 * static_cast<double>(countdown));
          double cents = 0.0;
          const int rateCode = nearestCodeOnShape(kFf6LfoShapeTriangleLoop, sourceHz, &cents);
          const double targetHz = (kFf7LfoHzAtRate1 * 39.0) /
                                  (static_cast<double>(rateCode) * kFf6LfoShapeTriangleLoop);
          build.pushRaw(0xBD, Category::Control, "PanLfoDepth", {static_cast<std::uint8_t>(panM)});
          build.pushRaw(0xBC, Category::Control, "PanLfo",
                        {static_cast<std::uint8_t>(rateCode), static_cast<std::uint8_t>(kFf6LfoShapeTriangle)});
          seq.diagnostics.push_back(
              "pan LFO at tick " + std::to_string(ev.tick) + ": $CD speed " + std::to_string(a) +
              " target " + std::to_string(b) + " -> driver countdown " + std::to_string(countdown) +
              " ticks, half-depth " + std::to_string(panM) + "/127, " + std::to_string(sourceHz) +
              " Hz at " + std::to_string(static_cast<long long>(bpmAtTick(ev.tick))) + " BPM -> FF7 0xBD " +
              std::to_string(panM) + " + 0xBC rate " + std::to_string(rateCode) + " form " +
              std::to_string(kFf6LfoShapeTriangle) + " (" + std::to_string(targetHz) + " Hz, " +
              std::to_string(static_cast<long long>(cents)) + " cents error)");
          tally.bump("$CD pan effect emitted as FF7's real pan LFO (0xBD depth from the target operand, "
                     "0xBC rate on the measured triangle form) through the driver's own operand law");
          break;
        }
        case 0xCE:  // the pan effect off
          build.pushRaw(0xBE, Category::Control, "PanLfoOff", {});
          tally.bump("$CE pan effect emitted as FF7's 0xBE PanLfoOff");
          break;
        case 0xCF: {  // NoiseFreq: the S-DSP FLG noise clock, mapped onto the PSX generator's clock
          // THE OPERAND IS 5 BITS. `docs/49` section 4: the handler at ARAM $14CB stores `a & $1F` into the
          // per-half noise shadow (`dp $62`/`$63`), and VGMTrans masks the same way. The FF7 model's `0xAC`
          // operand is the PSX SPUCNT noise clock (6 bits, 16 real rates) and the Player applies it
          // chip-wide -- which is a real difference from the S-DSP's two per-half shadows, stated in the
          // diagnostic rather than glossed over: a song whose two halves asked for different clocks cannot
          // be represented by one chip register.
          const std::uint8_t nck = static_cast<std::uint8_t>(a & 0x1F);
          double errorCents = 0.0;
          const int clock = snesNoiseClockToPsx(nck, &errorCents);
          // THE MODEL CARRIES THE APU'S OWN CLOCK, NOT THE PSX ONE. Bit 7 marks it (see
          // `akseq/chip/snes_noise.h`): the Player runs the noise generator at the S-DSP's exact rate
          // (32000 / divider), which is what the noise MODULATOR in `999 Voice of Lavos` needs -- the
          // closest PSX clock to its 500 Hz is +555 cents away. The PSX clock is still reported, because
          // that is what the FF7 engine would have used and the error is a real one for a PSX target.
          build.pushRaw(0xAC, Category::Control, "NoiseClock",
                        {static_cast<std::uint8_t>(0x80u | nck)});
          seq.diagnostics.push_back(
              "noise at tick " + std::to_string(ev.tick) + ": S-DSP FLG.NCK " + std::to_string(nck) + " (" +
              std::to_string(chip::snesNoiseRateHz(nck)) +
              " Hz) carried as the APU's own clock in 0xAC (bit 7 set); the Player runs the generator at "
              "that exact rate. The nearest PSX clock would be " + std::to_string(clock) + " (" +
              std::to_string(chip::psxNoiseRateHz(static_cast<std::uint32_t>(clock))) +
              " Hz, " + std::to_string(static_cast<long long>(errorCents)) +
              " cents error), which is why the model does not quantise it");
          tally.bump("$CF noise frequency carried as the S-DSP's own NCK (0xAC bit 7), so the generator "
                     "runs at the APU's exact rate and the writer can write $CF back unchanged");
          break;
        }
        case 0xD0:  // NoiseOn
          build.pushRaw(0xC4, Category::Control, "NoiseOn", {});
          tally.bump("$D0 noise on emitted as FF7's 0xC4 NoiseOn: the chip's noise generator replaces this "
                     "track's voice sample, which is what the S-DSP NON bit does");
          break;
        case 0xD1:  // NoiseOff
          build.pushRaw(0xC5, Category::Control, "NoiseOff", {});
          tally.bump("$D1 noise off emitted as FF7's 0xC5 NoiseOff");
          break;
        case 0xD2:  // PitchModOn
          // THE CENSUS SEES THIS CLASS NOW. It was emitted with no tally, which is how it stayed invisible
          // in the corpus audit and in the report for the song the user named (`999 Voice of Lavos`). The
          // measured law (`docs/94` section 8, `scratch/ct/pm_report.md`): the S-DSP's PMON bit v makes
          // voice v pitch-modulated by voice v-1, and CT uses ADJACENT PAIRS with the EVEN voice as the
          // modulator -- masks 42 -> 10 -> 2 -> 0 while its three pairs release in order. The Player seeds
          // OneToOne voices (track t -> voice t), so a source whose tracks are ordered modulator, carrier
          // keeps the hardware pairing; the diagnostic prints which track asked, so a corpus census can
          // check that ordering rather than trusting it.
          build.pushRaw(0xC6, Category::Control, "PitchModOn", {});
          {
            // THE PAIR CHECK, stated per site so a corpus census can read it rather than trust it: the
            // source driver orders its tracks modulator-first, and the Player seeds OneToOne voices
            // (track t -> voice t), so the hardware pair is (t-1 -> t) and it needs t ODD and above 0.
            const bool hardwarePair = t > 0 && (t % 2) == 1;
            seq.diagnostics.push_back(
                "pitch modulation at tick " + std::to_string(ev.tick) + ": $D2 on track " +
                std::to_string(t) + " -> 0xC6 PitchModOn, " +
                (hardwarePair
                     ? "hardware pair (track " + std::to_string(t - 1) + " modulates track " +
                           std::to_string(t) + "): the S-DSP modulates voice v by voice v-1, and the "
                           "measured CT law is adjacent pairs with the even voice as the modulator"
                     : "WARNING: an even (or first) track has no voice below it, so the S-DSP would "
                       "modulate it by an unrelated track; the source's own pairing is not the hardware's"));
          }
          tally.bump("$D2 pitch modulation emitted as FF7's 0xC6 PitchModOn, through the measured S-DSP "
                     "pairing law (modulator = the voice below)");
          break;
        case 0xD3:  // PitchModOff
          build.pushRaw(0xC7, Category::Control, "PitchModOff", {});
          seq.diagnostics.push_back("pitch modulation off at tick " + std::to_string(ev.tick) +
                                    ": $D3 on track " + std::to_string(t) + " -> 0xC7 PitchModOff");
          tally.bump("$D3 pitch modulation off emitted as FF7's 0xC7 PitchModOff");
          break;
        case 0xD4:  // EchoOn - per VOICE in FF6, global in FF7 (Rule E-1)
          build.echoed = true;
          build.pushRaw(0xC2, Category::Control, "ReverbOn", {});
          tally.bump("$D4 echo on emitted as FF7's 0xC2 ReverbOn (per-voice in FF6, global in FF7, named "
                     "in the echo diagnostic)");
          break;
        case 0xD5:  // EchoOff
          build.echoed = false;
          build.pushRaw(0xC3, Category::Control, "ReverbOff", {});
          tally.bump("$D5 echo off emitted as FF7's 0xC3 ReverbOff");
          break;
        case 0xD6:  // Octave, ABSOLUTE
          ensureOctave(build, a);
          break;
        case 0xD7:  // OctaveUp
          ensureOctave(build, build.octave + 1);
          break;
        case 0xD8:  // OctaveDown
          ensureOctave(build, build.octave - 1);
          break;
        case 0xD9:  // TransposeAbs
          // THE TRANSPOSE IS FOLDED INTO THE NOTE KEYS, NOT EMITTED -- for MELODIC notes. The decoder
          // computes every melodic note's key as `octave*12 + noteIndex + transpose` (akao_snes_v4.cpp),
          // because the MODEL's keys are ABSOLUTE, and emitting `0xC0` on top of that applied the offset
          // TWICE (the Player treats `0xC0` as a pitch offset over the absolute key): 104 Peaceful Days'
          // `$D9 +2` played 736 notes a whole tone sharp, 217 Boss Battle 2 +200 cents. That is the user's
          // "Peaceful Days is playing in the wrong key?", measured at the pitch register. MEASURED over the
          // corpus: 17 of 92 captures issue `$D9`/`$DA` with a non-zero value.
          //
          // INSIDE CT'S PERCUSSION MODE IT MUST BE EXPRESSED, because a drum's pitch does NOT come from the
          // note key: the driver re-keys the note through the kit row. The CT output proof measured the
          // cartridge playing a drum +99.6 cents above the written file with the kit byte-identical (same
          // SRCN, same index, kit key 67), so the source track's transpose reaches the kit and a folded
          // key cannot carry it. A model `0xC0` does: the Player shifts the drum key (which the kit row's
          // law turns into kit key + transpose) and the `ct` writer writes it back as `$D9`.
          ctTransposePercussion = static_cast<int>(static_cast<std::int8_t>(a));
          if (ctPercussion) {
            build.pushRaw(0xC0, Category::Control, "Transpose",
                          {static_cast<std::uint8_t>(ctTransposePercussion & 0xFF)});
            ctPercussionOffsetEmitted = true;
            tally.bump(variant == Ff6Variant::BsGame
                           ? "a BSGAME transpose inside a percussion section emitted as 0xC0: the driver's "
                             "percussion path carries the track transpose, and the model's offset is what the "
                             "Player applies to the drum key"
                           : "a CT transpose inside a percussion section emitted as 0xC0: the driver's percussion "
                             "path carries the track transpose (measured: the cartridge plays the drum +99.6 "
                             "cents where the written file did not)");
          } else {
            tally.bump("$D9 transpose folded into the note keys (the model's keys are absolute), not "
                       "emitted as 0xC0 -- emitting it played the track a transposition sharp");
          }
          break;
        case 0xDA:  // TransposeRel
          ctTransposePercussion += static_cast<int>(static_cast<std::int8_t>(a));
          if (ctPercussion) {
            build.pushRaw(0xC0, Category::Control, "Transpose",
                          {static_cast<std::uint8_t>(ctTransposePercussion & 0xFF)});
            ctPercussionOffsetEmitted = true;
            tally.bump(variant == Ff6Variant::BsGame
                           ? "a BSGAME relative transpose inside a percussion section emitted as 0xC0 (the "
                             "drum pitch keeps the track transpose)"
                           : "a CT relative transpose inside a percussion section emitted as 0xC0 (the drum "
                             "pitch keeps the track transpose)");
          } else {
            tally.bump("$DA transpose folded into the note keys (the model's keys are absolute), not "
                       "emitted as 0xC1 -- emitting it played the track a transposition sharp");
          }
          break;
        case 0xDB: {  // Tuning: the per-voice addend on the pitch register's own tuning scale
          // ==========================================================================================
          // THE USER'S REPORT IS THIS COMMAND: "FF6 206 Spinach Rag missing detuned chorusing".
          // ==========================================================================================
          //
          // THE HANDLER is ARAM $174E and it is four bytes: `d5 60 f7` (`mov $F760+x,a`) then `6f` (`ret`).
          // ONE operand byte, written to the voice's note-tuning cell, and the value is ABSOLUTE (a later
          // `$DB` replaces it; nothing on the music path accumulates it).
          //
          // THE CONSUMER is the pitch routine at ARAM $0554. The line that decides the law is
          //     $056B  f5 40 f7   mov a !$f740+x     <- the PROGRAM tuning word's LOW byte
          //     $056E  60         clrc
          //     $056F  95 60 f7   adc a !$f760+x    <- plus this command's operand
          // and the products that follow are `pitchTable[semitone] x (that sum)`, so the addend is
          // **1/256 of the TUNING SCALE**, i.e.
          //
          //     T(n) = 256 + signed8(tuningWordLow + n)     cents = 1200 * log2( T(n) / T(0) )
          //
          // THE EARLIER READING WAS WRONG BY A FACTOR OF ~256 and the error was audible rather than
          // academic: it treated the operand as 1/65536 of the pitch register (0.293 cents/unit), so
          // `$DB 2` came out +0.05 cents, ROUNDED TO ZERO FF7 UNITS and was DROPPED. What that costs, on
          // the song the user named: tracks 4-7 of "206 Spinach Rag" are the doubled piano part, they
          // issue `$DB 2` right after `$DC 32`, and the cartridge's own captured state shows the result --
          // `$1A00+2*32` = $60B0, `$F760` low 0 on voices 0-3 vs 2 on voices 4-7, and pitch registers
          // 0x0B04 vs 0x0B24 for two voices on the SAME note ($F761 = $3B both): 1200*log2(2852/2820) =
          // **+19.53 cents**. Without it the two copies play in dead unison -- no chorus, just louder.
          //
          // THE PROGRAM'S WORD IS REQUIRED, so both routes supply it (`Ff6ConvertOptions::
          // ff6ProgramTuning`): the `.spc` route reads the snapshot's own ARAM $1A00 page, the ROM route
          // joins the per-song slot map to the measured per-sample word. When it is absent -- CT/BSGAME
          // in this build, or a bare `convertFf6SongToFf7` caller -- the superseded unity-entry model is
          // used and the loss is counted rather than silently changed.
          //
          // THE TARGET. FF7's `0xD8 Tuning` is a signed byte spanning ONE OCTAVE (`player.cpp` maps it as
          // raw/128*12 semitones), so one unit is 9.375 cents: `units = round(cents / 9.375)`. Spinach
          // Rag's +19.56 is 2 units = +18.75 cents, half a unit (0.8 c) low -- inside the target's own
          // resolution, and the beat period it produces is within ~5% of the oracle's.
          const bool haveWord = variant == Ff6Variant::FinalFantasy6 && options.haveFf6ProgramTuning;
          int programInForce = ctSourceProgram;
          if (haveWord && programInForce < 0) {
            // THE COMMAND CAN PRECEDE THE TRACK'S FIRST `$DC` (measured: `999 Rumbling` tracks 2/3,
            // `999 Blazing Fire` track 2, `210a` tracks 2/3). The byte still takes effect, because the
            // pitch routine reads it at NOTE-ON and by then the track's first `$DC` has loaded the word.
            // Use that program: the first one whose word will weight the addend.
            for (const Ff6Event& first : source.events) {
              if (first.opcode != 0xDC) continue;
              programInForce = first.raw[0];
              break;
            }
          }
          const std::uint16_t tuningWord =
              haveWord
                  ? (programInForce >= 0 && programInForce < static_cast<int>(kFf6CtSlotCount)
                         ? options.ff6ProgramTuning[static_cast<std::size_t>(programInForce)]
                         : static_cast<std::uint16_t>(0xFFFF))
                  : static_cast<std::uint16_t>(0xFFFF);
          const double cents =
              haveWord ? ff6TuningCentsForWord(a, tuningWord) : ff6TuningCentsAtUnity(a);
          const long units = std::lround(cents / kFf7TuningCentsPerUnit);
          const long clamped = std::clamp<long>(units, -128, 127);
          if (clamped != units) tally.bump("$DB tuning clamped to the target's signed-byte range");
          if (clamped != 0) {
            build.pushRaw(0xD8, Category::Control, "Tuning",
                          {static_cast<std::uint8_t>(static_cast<std::int8_t>(clamped))});
          }
          if (haveWord) {
            tally.bump("$DB tuning: the driver adds the operand to the pitch register's TUNING-WORD LOW "
                       "BYTE (1/256 of the scale), so the interval is register-proportional; converted "
                       "from the song's own per-program tuning word (ARAM $1A00 on the .spc route, the "
                       "slot map + per-sample word on the ROM route) into FF7's 1/16-semitone scale");
          } else {
            tally.bump(cents == 0.0
                           ? "$DB tuning: the operand asks for no pitch change and no event is emitted "
                             "(SUPERSEDED unity-entry model: this route supplied no tuning page)"
                           : "$DB tuning converted with the SUPERSEDED unity-entry model (0.293 c/unit) "
                             "because this route supplied no per-program tuning page; the driver's law is "
                             "register-proportional and this is a NAMED approximation");
          }
          break;
        }
        case 0xDC: {  // ProgramChange - the operand IS the sample number
          int program = a;
          if (options.replaceSoundbank) {
            // REPLACE SOUNDBANK: The FF6 bank's programMap maps FF6 sample numbers (slots) directly to
            // articulations. Keeping the operand as the FF6 sample number (a) ensures the FF6 bank
            // addresses the correct sample.
            program = a;
            tally.bump("REPLACE SOUNDBANK: the FF6 sample number was kept as the program");
          } else if (options.arrange && options.arrangeProgram >= 0) {
            // ARRANGE: map the whole song onto ONE FF7 program, which is what "re-maps the entire song
            // to FF7's samples ... as if you were listening to the song in FF7 itself" asks for when the
            // caller has chosen a target.
            program = options.arrangeProgram;
            tally.bump("ARRANGE: sample replaced by the chosen FF7 program");
          } else if (const auto it = options.instrumentMapping.find(a);
                     it != options.instrumentMapping.end()) {
            program = it->second;
          } else {
            // FF6 writes the operand STRAIGHT INTO SRCN, so leaving it alone gives a program number
            // whose meaning is the FF6 sample. That is honest only if the caller knows, so it is counted.
            tally.bump("program change with no mapping entry: the FF6 sample number was kept as the "
                       "program");
          }
          build.pushRaw(0xA1, Category::Control, "ProgramChange",
                        {static_cast<std::uint8_t>(program & 0x7F)});
          ctSourceProgram = a;
          // THE MELODIC PROGRAM, REMEMBERED FOR THE `$FB`/`$FC` PAIR. A CT percussion section changes the
          // note's meaning without changing the program, so when the mode switches back the FF7 stream must
          // re-state the track's melodic program -- a percussion program left in force would put a drum
          // sample on the next melodic note.
          ctMelodicProgram = program & 0x7F;
          ctEmittedProgram = program & 0x7F;
          // ---- AND THE CARTRIDGE'S OWN ENVELOPE FOR THIS SLOT ---------------------------------------
          //
          // THE DEFECT THIS FIXES, in the user's words: "some of the FF6 sample ADSRs are converting, and
          // some are not. Example is Kefka's theme, the pizz sample should be using an SNES SR of 15".
          // Exactly right, and the split is between the two envelope paths:
          //
          //   * the SEQUENCE's own `$DD`/`$DE`/`$DF`/`$E0` commands carry one field in the operand and were
          //     already converted (below) -- but only 36 of the 77 songs issue any of them;
          //   * the SAMPLE SLOT's envelope -- what the driver writes into $F900/$F901 from `$1A80 + 2*program`
          //     when the note starts -- was never read, so every other program, and every note of a song
          //     that issues no ADSR command, took the loaded bank's envelope instead of the cartridge's.
          //
          // Kefka's pizz is program 32 and its slot envelope is $FF/$F5: AR 15, DR 7, SL 7, sustain rate
          // $15 -- the "SR 15" the user read off the cartridge, and the snapshot's own live voice 0 holds
          // exactly that pair. 41 of the 77 songs never issue an ADSR command at all.
          //
          // THE TABLE IS ORACLE DATA, for the same reason the slot map above it is: those twenty bytes are
          // runtime state (measured: not in the ROM verbatim, not with a 2..8-byte stride, and not as an SR
          // list -- 0 hits each across three songs). See `ff6_slot_map_generated.h`, whose generator also
          // cross-checks the table against the live registers of every snapshot.
          //
          // CONVERTED THROUGH docs/46's TABLES, the same ones the explicit commands use: AR and SR by table
          // lookup, DR by table lookup, and SL by the exact identity `PS1_SL = SNES_SL * 2 + 1` (section
          // 5.2), which is why a full-sustain slot ($E0/$E5 and up) lands on 15. The commands below then
          // override individual fields at their own ticks, which is the cartridge's own order: the slot
          // envelope is written at note start, and a `$DF`/`$E0` later in the stream changes it.
          //
          // ---- AND THE SAME GESTURE FOR CHRONO TRIGGER, FROM ITS OWN TABLE -------------------------
          //
          // The FF6 branch below indexes FF6's per-song table, and `songOrdinal` is deliberately -1 for a
          // CT song (it would name FF6's slots for a CT song), so before this branch a CT `$DC` emitted
          // the program and NOTHING ELSE: every CT note kept the bank's neutral `$FF/$E0` -- sustain rate
          // 0, which the S-DSP's rate table defines as HOLD FOR EVER -- no matter what the cartridge's
          // table held. That is the reported "missing ADSR": the cartridge's sustain rate is the audible
          // decay, and it never reached the PSX side.
          //
          // THE CT TABLE IS THE DRIVER'S OWN: a pair per program at ARAM `$1F80 + 2*program`, read by the
          // instrument loader at `$1AD2` (`f6 80 1F` / `f6 81 1F`) into the voice cells at `$F540/$F541`,
          // which the snapshot's live DSP registers prove. The `.spc` route fills this from the loaded
          // snapshot's ARAM (`decodeFf6AramSongToFf7`); the ROM route fills it from the generated plan's
          // copy for that ROM song index.
          //
          // A PAIR IS EMITTED ONLY WHEN THE TABLE CARRIES ONE. Unused slots hold `00/00`, `FF/FF` or the
          // repeated `C2/1F` pointer filler; `ff6CtSlotEnvelopePresent` names all three rather than
          // writing a `$C2/$1F` "envelope" (sustain level 0 with sustain rate 31 = instant silence).
          if (options.songOrdinal < 0 && variant == Ff6Variant::ChronoTrigger) {
            const Ff6CtSlotEnvelope* slot = nullptr;
            if (a >= 0 && static_cast<std::size_t>(a) < options.ctSlotEnvelopes.size()) {
              slot = &options.ctSlotEnvelopes[static_cast<std::size_t>(a)];
            }
            if (slot != nullptr && slot->present) {
              emitSnesSlotEnvelope(build, slot->adsr1, slot->adsr2);
              ++adsrSlotEvents;
              tally.bump("$DC: Chrono Trigger's per-program envelope (ARAM $1F80 + 2*program) was emitted "
                         "as 0xAD/0xAE/0xAF/0xB1/0xB2 plus the three mode bytes through the docs/46 tables");
            } else {
              tally.bump("$DC: this Chrono Trigger program has no envelope in the snapshot's $1F80 table, so "
                         "the bank's own envelope stands");
            }
          }
          // ---- AND THE SAME GESTURE FOR RADICAL DREAMERS, FROM ITS OWN $2380 PAGE ---------------------
          //
          // BSGAME's instrument loader sits at ARAM $1D33 and reads the per-slot tuning page $2300 and the
          // per-slot envelope page $2380 (measured by the probe in 24/24 RDSNES snapshots). The page has the
          // same shape as CT's: one S-DSP (ADSR1, ADSR2) pair per program at `$2380 + 2*program`, filled by
          // `ff6FillBsGameSlotEnvelopesFromAram` -- a SEPARATE option field on purpose, so a CT table can
          // never be read as a BSGAME one. Without the page the bank's envelope stands and the loss is NAMED;
          // nothing here is invented.
          if (variant == Ff6Variant::BsGame) {
            const Ff6CtSlotEnvelope* slot = nullptr;
            if (options.haveBsGameSlotEnvelopes && a >= 0 &&
                static_cast<std::size_t>(a) < options.bsGameSlotEnvelopes.size()) {
              slot = &options.bsGameSlotEnvelopes[static_cast<std::size_t>(a)];
            }
            if (slot != nullptr && slot->present) {
              emitSnesSlotEnvelope(build, slot->adsr1, slot->adsr2);
              ++adsrSlotEvents;
              tally.bump("$DC: BSGAME's per-program envelope (ARAM $2380 + 2*program, RD's instrument "
                         "loader) was emitted as 0xAD/0xAE/0xAF/0xB1/0xB2 plus the mode bytes through the "
                         "docs/46 tables");
            } else {
              tally.bump("$DC: no BSGAME slot envelope was supplied for this program (the $2380 page was "
                         "not read, or the slot is filler), so the bank's own envelope stands - a NAMED gap");
            }
          }
          if (options.songOrdinal >= 0) {
            std::uint8_t adsr1 = 0;
            std::uint8_t adsr2 = 0;
            if (ff6SlotAdsrFor(options.songOrdinal, a, &adsr1, &adsr2)) {
              const std::uint8_t sustainLevel = static_cast<std::uint8_t>(((adsr2 >> 5) & 0x07) * 2 + 1);
              build.pushRaw(0xAD, Category::Control, "AdsrAttackRate",
                            {kFf5AttackRateToFf7[adsr1 & 0x0F]});
              build.pushRaw(0xAE, Category::Control, "AdsrDecayRate",
                            {kFf5DecayRateToFf7[(adsr1 >> 4) & 0x07]});
              build.pushRaw(0xAF, Category::Control, "AdsrSustainLevel", {sustainLevel});
              build.pushRaw(0xB1, Category::Control, "AdsrSustainRate",
                            {kFf5SustainRateToFf7[adsr2 & 0x1F]});
              // AND THE RELEASE, which FF6 has no way to specify and we were therefore never emitting.
              //
              // THE GAP THIS CLOSES, recorded in docs/53 and named by the user: "the crash ADSR ... is not
              // playing still". On the S-DSP the release in ADSR mode is NOT programmable -- key-off runs the
              // hardware's own exponential fall, 8.00 ms -- so the cartridge has ONE release for every voice of
              // every song, and docs/46 section 5.5 measures its PS1 equivalent as release rate 6
              // (`kFf5ReleaseRateFf7`, exponential, 7.94 ms). Without this event an imported crash kept the
              // loaded bank's release instead, which is nobody's release: too long and the cymbal rings past
              // its sample, too short and its tail is chopped. FF7 is different and this must not be applied
              // to it -- FF7's own songs carry a per-instrument `0xB2` and the player honours it.
              build.pushRaw(0xB2, Category::Control, "AdsrReleaseRate",
                            {kFf5ReleaseRateFf7});
              // ---- AND THE THREE MODE FIELDS, WITHOUT WHICH THE RATES ABOVE MEAN NOTHING ---------------
              //
              // THE USER'S SECOND REPORT IS WHAT FOUND THIS: "there's still no working ADSR that I can hear
              // ... the crash doesn't ring out, the pizz's are also playing flat". A RATE alone does not say
              // which way a phase moves or whether it is exponential: the PS1 register carries those in its
              // mode bits, and FF7 writes them with `0xB7` (attack), `0xBB` (sustain) and `0xBF` (release) --
              // `player.cpp`'s ADSR cue handler puts them in fields 5, 6 and 7. So our AR/DR/SL/SR values were
              // landing on WHATEVER DIRECTION the loaded envelope already had, which is why a pizz sustained
              // flat forever and a crash did not decay: the rates were right and the shape was not.
              //
              // THE SNES SHAPE, from docs/46 sections 2.6 and 2.7: the sustain phase is an EXPONENTIAL DECAY
              // (SR 0 is the only hold, and every other SR value decays), and the release is exponential as
              // well. Its attack is a linear rise. In the player's field encoding that is
              //   attack  = 0  (linear, increasing)
              //   sustain = 4 | 2  (exponential | decreasing)
              //   release = 4      (exponential)
              // -- `adsrFromFields` reads bit 2 of each mode as "exponential" and bit 1 of the sustain mode as
              // "decreasing", which is exactly this encoding. The S-DSP has no such bits of its own, so there
              // is no operand to convert: the shape is a property of the hardware being emulated.
              build.pushRaw(0xB7, Category::Control, "AdsrAttackMode", {0});
              build.pushRaw(0xBB, Category::Control, "AdsrSustainMode", {6});
              build.pushRaw(0xBF, Category::Control, "AdsrReleaseMode", {4});
              ++adsrSlotEvents;
              tally.bump("$DC: the cartridge's own slot envelope was emitted as 0xAD/0xAE/0xAF/0xB1 "
                         "through the docs/46 tables");
            } else {
              tally.bump("$DC: this slot holds no envelope in the snapshot's table (unused slot), so the "
                         "bank's own envelope stands");
            }
          }
          break;
        }
        // ---- FF6'S EXPLICIT ADSR COMMANDS, CONVERTED THROUGH THE SAME TABLES FF5 USES ----------------
        //
        // THE DEFECT THIS FIXES, measured: these four were dropped as ONE class with the reason "the
        // per-program table is runtime-built". That reason is true of `$E1` ONLY -- and the corpus never
        // issues `$E1` (**0 sites**). The four explicit commands carry their envelope field IN THE OPERAND
        // and the corpus issues **739 of them across 36 of the 77 songs**:
        //
        //     $DD AdsrAR  304 sites / 36 songs   -> never dropped again
        //     $DE AdsrDR    0 sites /  0 songs
        //     $DF           4 sites /  3 songs
        //     $E0           431 sites / 36 songs
        //     $E1 default   0 sites /  0 songs   -> still dropped, and NOW with an accurate reason
        //
        // THE MASKS ARE THE DRIVER'S, READ FROM THE HANDLER BYTES (ARAM == ROM + 0x050510, verified equal for
        // all four), AND THEY CORRECT docs/49's OPERAND TABLE. The handlers write the S-DSP register fields:
        //
        //     $DD @ $1538:  28 0f / c4 a2 / ... / 28 70 / 04 a2 / 08 80 / d5 00 f9
        //                   -> `and a,#$0f` then OR into ADSR1 ($F900) bits 3-0   = ATTACK RATE
        //     $DE @ $1568:  28 07 / 9f / c4 a2 / ... / 28 0f / 04 a2 / 08 80 / d5 00 f9
        //                   -> `and a,#$07`, `xcn` (swap nibbles) -> ADSR1 bits 6-4  = DECAY RATE
        //     $E0 @ $158d:  28 1f / c4 a2 / f5 01 f9 / 28 e0 / 04 a2 / d5 01 f9
        //                   -> `and a,#$1f`, then OR into ADSR2 ($F901) through `$e0` = bits 7-5
        //                                                                          = SUSTAIN LEVEL
        //     $DF @ $157b:  28 07 / 9f / 1c / c4 a2 / f5 01 f9 / 28 1f / 04 a2 / d5 01 f9
        //                   -> `and a,#$07`, `xcn`, `asl` -> ADSR2 bits 4-0         = SUSTAIN RATE
        //
        // So **docs/49's table has `$DF` and `$E0` SWAPPED AGAINST ITS OWN LABELS**, and so did this converter
        // until the cartridge settled which way round they go: **`$E0` is the sustain RATE (5 bits, 0..31) and
        // `$DF` the sustain LEVEL (3 bits, 0..7)**, which is what the hardware field widths say and what the
        // user measured on the SNES. See the block on the two cases below for the evidence; the earlier
        // reading here -- "`$E0` masks FIVE bits into the 7-5 field" -- is the one that was wrong, and it put
        // SL 1 on a cello that should hold at 15.
        //
        // THE CONVERSION IS FF5'S, through `docs/46`'s tables, because the SNES field domains are identical:
        // AR/DECAY/SUSTAIN-RATE/SUSTAIN-LEVEL are 4/3/5/3-bit in both games and sit at the same register
        // positions, so FF7's `0xAD`/`0xAE`/`0xAF`/`0xB1` are the same fields.
        //
        // **NO MERGE IS NEEDED HERE, AND THAT IS A DIFFERENCE FROM FF5'S CASE.** FF5 merges `$EC`+`$ED` into
        // FF7's two-operand `0xB0 AdsrDecaySustain` (width 2) because that is the shape its builder chose.
        // FF7 ALSO has the SEPARATE one-operand forms -- the project's own table gives `0xAE AdsrDecayRate`
        // (1) and `0xAF AdsrSustainLevel` (1), and `player.cpp`'s `CueKind::Adsr` applies each to its own
        // envelope field (`0xAE` -> fields[1], `0xAF` -> fields[2], `0xB0` -> both). So each FF6 command maps
        // to its own one-operand target and nothing has to be carried between commands. That is verified
        // against the table's widths, not assumed: `0xB0` is the only width-2 form of the four.
        case 0xDD:  // AdsrAR -> 0xAD AdsrAttackRate, 4-bit source field
          build.pushRaw(0xAD, Category::Control, "AdsrAttackRate",
                        {kFf5AttackRateToFf7[a & 0x0F]});
          ++adsrEventsEmitted;
          tally.bump("$DD attack rate emitted as FF7 0xAD through the docs/46 table");
          break;
        case 0xDE:  // AdsrDR -> 0xAE AdsrDecayRate (ONE operand, so no merge is needed)
          build.pushRaw(0xAE, Category::Control, "AdsrDecayRate",
                        {kFf5DecayRateToFf7[a & 0x07]});
          ++adsrEventsEmitted;
          tally.bump("$DE decay rate emitted as FF7 0xAE through the docs/46 table");
          break;
        // ---- `$E0` IS THE SUSTAIN **RATE** AND `$DF` IS THE SUSTAIN **LEVEL** ------------------------
        //
        // THE USER FOUND THIS BY READING THE REGISTERS, and it is the difference between a cello that sings
        // and one that fades to nothing: "On the playstation hardware, I see AR 00 DR 09 SL 01 SR 75 RR 06.
        // On SNES I see: A F D 7 S 7 SR 08 ... I believe that's the issue, we have a decay and sustain when
        // there shouldn't be one."
        //
        // `118 Gau`'s cello track (program 32) writes `$E0 8` at tick 0. THE CARTRIDGE KEEPS SL 7 (full) AND
        // TAKES SR 8 FROM THAT OPERAND -- the user's own SNES reading -- so `$E0` carries the sustain RATE.
        // That also matches the hardware fields, which are what docs/46 measures: SNES SL is THREE bits
        // (0..7) and SNES SR is FIVE (0..31). The previous round had them the other way round, having read
        // the driver's byte code as `$E0` masking five bits into the level; the widths decided it, and the
        // consequence was severe: `(8 & 0x1F) * 2 + 1` = 17 for a 4-bit PS1 field, which truncates to
        // SL = 1 -- a note that decays to a sixteenth of its level, which is exactly the quiet cello.
        case 0xE0: {  // AdsrSR -> 0xB1 AdsrSustainRate (FIVE-bit source field, the SNES SR domain 0..31)
          // AND THE SUSTAIN MODE, WHICH THE RATE ALONE CANNOT CARRY. The S-DSP's SR 0 is the one HOLD;
          // SR 1..31 all DECREASE (the S-DSP has no sustain increase -- that is the GAIN register's job).
          // Emitting only the rate left the mode at the bank row's default, so a hold ran as a ramp and a
          // decay held for ever -- measured on the CT effect oracle (docs/135, 2026-10-28: effect 03's
          // `FA/F4` voice decayed through its gate on hardware while our render held).
          const std::uint8_t sr = static_cast<std::uint8_t>(a & 0x1F);
          build.pushRaw(0xBB, Category::Control, "AdsrSustainMode",
                        {sr == 0 ? kFf5SustainModeHold : kFf5SustainModeDecrease});
          build.pushRaw(0xB1, Category::Control, "AdsrSustainRate",
                        {kFf5SustainRateToFf7[sr]});
          ++adsrEventsEmitted;
          tally.bump("$E0 sustain RATE emitted as FF7 0xB1 + 0xBB mode through the docs/46 table");
          break;
        }
        case 0xDF:  // AdsrSL -> 0xAF AdsrSustainLevel (THREE-bit source field, the SNES SL domain 0..7)
          if (options.ctEffectPlayer) {
            // THE CT EFFECT PLAYER NEVER LOWERED ITS SUSTAIN LEVEL: the oracle captures' key-on pairs
            // carry SL 7 in every voice while the streams run `$DF 02` (docs/152, Mesen from-t0 trace of
            // 03.spc: both key-ons landed FA/E0 and FF/F3 -- SL 7, with a `$DF 02` site upstream). So
            // `$DF` is not a sustain-level write there, and emitting SL 5/9 dragged the decay to a fifth
            // of the level the hardware holds. The level the hardware uses is the key-on default
            // (SL 7 = FF7's 15), which the resident bank rows already carry.
            tally.bump("$DF dropped for the CT effect player: the captures' key-on pairs keep SL 7 "
                       "with this site upstream, so it is not a sustain level there (docs/152)");
          } else {
            build.pushRaw(0xAF, Category::Control, "AdsrSustainLevel",
                          {static_cast<std::uint8_t>((a & 0x07) * 2 + 1)});
            ++adsrEventsEmitted;
            tally.bump("$DF sustain LEVEL emitted as FF7 0xAF through the docs/46 table");
          }
          break;
        case 0xE1:
          // `$E1` RELOADS THE CURRENT PROGRAM'S ENVELOPE PAIR. For FF6 that pair is runtime-built from the
          // `$1A80` page and the FF6 corpus issues the command **0 times in 77 songs**, so the drop stands
          // there -- but that zero was FF6's, and it was quoted as if it were the format's. For Chrono
          // Trigger the command is used (four sites in Peaceful Days alone) and the pair is READABLE: the
          // current program's entry in the same `$1F80` table the note-start loader reads, which the
          // `.spc` route supplies. Dropping it left those sites on whatever `$DD`/`$E0` had last written
          // instead of the cartridge's reload.
          if (variant == Ff6Variant::ChronoTrigger) {
            const Ff6CtSlotEnvelope* slot = nullptr;
            if (ctSourceProgram >= 0 &&
                static_cast<std::size_t>(ctSourceProgram) < options.ctSlotEnvelopes.size()) {
              slot = &options.ctSlotEnvelopes[static_cast<std::size_t>(ctSourceProgram)];
            }
            if (slot != nullptr && slot->present) {
              emitSnesSlotEnvelope(build, slot->adsr1, slot->adsr2);
              ++adsrSlotEvents;
              tally.bump("$E1 ADSR default reload: the current program's envelope was re-emitted from "
                         "Chrono Trigger's $1F80 table");
            } else {
              tally.bump("$E1 ADSR default reload dropped: no Chrono Trigger envelope was supplied for the "
                         "program in force");
            }
          } else if (variant == Ff6Variant::BsGame) {
            // BSGAME's `$E1` is the same reload, and RD's table IS readable from the snapshot ($2380). When
            // the page was supplied the cartridge's reload is reproduced exactly; when it was not, the site
            // is a NAMED approximation rather than a silent drop (the classification table classes $E1
            // Approximation because the no-table case is the conservative one).
            const Ff6CtSlotEnvelope* slot = nullptr;
            if (options.haveBsGameSlotEnvelopes && ctSourceProgram >= 0 &&
                static_cast<std::size_t>(ctSourceProgram) < options.bsGameSlotEnvelopes.size()) {
              slot = &options.bsGameSlotEnvelopes[static_cast<std::size_t>(ctSourceProgram)];
            }
            if (slot != nullptr && slot->present) {
              emitSnesSlotEnvelope(build, slot->adsr1, slot->adsr2);
              ++adsrSlotEvents;
              tally.bump("$E1 ADSR default reload: the current program's envelope was re-emitted from "
                         "Radical Dreamers' $2380 table");
            } else {
              tally.bump("$E1 ADSR default reload dropped for BSGAME: no $2380 envelope was supplied for the "
                         "program in force - a NAMED approximation");
            }
          } else {
            tally.bump("$E1 ADSR default reload: FF6's table is runtime-built and not in the image, and the "
                       "FF6 corpus issues this command 0 times");
          }
          break;
        case 0xE2:  // LoopStart - the sequence's own loop, which the layout below marks
          tally.bump("$E2 loop start: represented as the track's loop point rather than as an FF7 0xC8, "
                     "because AKAO's LoopStart opens a BODY and the loop here is the song's");
          break;
        case 0xE3:  // LoopEnd
          tally.bump("$E3 loop end: the loop is the track's, marked on the layout rather than closed");
          break;
        case 0xE4:  // SlurOn - Rule S-1: a key-on/off suppression, not a note length
          // THE COMMAND IS NOT EMITTED HERE; THE RUN IS. The decoder stamps `Ff6Note::slur` onto every note
          // the flag covers, and the note path above turns that flag into the `0xCC`/`0xCD` pair -- so the
          // state lands on the notes the driver actually held rather than at this byte's tick, which
          // matters when a `$E4` sits between a note and its tie. The tally line that used to stand here
          // said the notation layer "already models" the suppression, which was true of the MODEL and
          // false of this converter: it emitted nothing at all.
          break;
        case 0xE5:  // SlurOff - a `ret` stub (Rule S-2)
          break;
        case 0xE6:  // LegatoOn - the same treatment as the slur (Rule S-1: both gate the key-on)
          break;
        case 0xE7:  // LegatoOff - the same stub
          break;
        case 0xE8:  // OnetimeDuration
          // THE DECODER APPLIES THIS ONE FOR EVERY V4 VARIANT, SO THE CONVERTER LOSES NOTHING. RD's driver
          // really does use `$E8` to override the next note-like's length (MEASURED by rd-decode: 363 sites,
          // and without it `02 Under the Moonlight`'s max tick is 69,912 against VGMTrans' 9,022 -- with it,
          // 9,024). CT's measurement is the delayed-start fix: `118 Boss Battle 1`'s first notes are tick 2
          // in the VGMTrans MIDI, and ignoring the override delayed six tracks by 190 ticks. The decoder sets
          // `Ff6Note::durationOverridden` and the note carries the overridden length into the emitter, so the
          // command byte itself emits nothing and drops nothing -- `$E8` is MAPPED for every variant.
          tally.bump("an $E8 OnetimeDuration was APPLIED by the decoder (the next note-like's length is its "
                     "operand), so the converter emits nothing and loses nothing");
          break;
        case 0xE9: case 0xEA:
          tally.bump("an SFX jump: no song in the 77-song census uses one");
          break;
        case 0xEB: case 0xEC: case 0xED: case 0xEE: case 0xEF:
          // A terminator. The walk has already stopped, so reaching here means the terminator sat between
          // two notes; FF7 has no in-stream end, so it is dropped and counted. ($EB carries ONE operand byte
          // under BSGAME's length table and none under FF6's -- the decoder has already consumed it.)
          tally.bump("an in-stream end opcode dropped: FF7 has no equivalent");
          break;
        case 0xFE:
          if (variant == Ff6Variant::BsGame) {
            // BSGAME's `$FE` is Unknown0 -- NO operands, and NOT a terminator (FF6's is an End, VGMTrans
            // records BSGAME's as EVENT_UNKNOWN0 and continues the walk). No semantics are established, so
            // the site is REPORT-ONLY: counted and named, given no model event (no known musical effect means
            // no lane), and never treated as an end.
            tally.bump("a BSGAME $FE Unknown0 is REPORT-ONLY: no semantics are established (VGMTrans records "
                       "an unknown event and continues), so it is counted and named, not interpreted");
            break;
          }
          [[fallthrough]];
        case 0xFF:
          tally.bump("an in-stream end opcode dropped: FF7 has no equivalent");
          break;
        case 0xF0: {  // Tempo - EVERY site becomes its own 0xE8 at its own tick (R-7)
          // THE 312 DROPPED TEMPO CHANGES, FIXED. This used to skip a `$F0` at tick 0 and DROP every later
          // one, on the belief that AKAO holds a single tempo per song. FF7's `0xE8` is an in-stream
          // command, and FF5's converter emits 211 of them over 67 songs, so the belief was wrong for the
          // target as well as for the source. MEASURED: 390 `$F0` sites, 77 emitted, 312 dropped.
          //
          // The tempo goes through the SAME physical law as the head tempo (`ff6BpmForTempoOperand` ->
          // `ff6PeriodForTempoOperand`, VGMTrans' SNES law and the exact inverse of the target's own), so a
          // mid-song change lands on the period the source asks for rather than on a re-scaled one.
          const int operand = a;
          if (operand > 0) {
            const std::uint16_t period = ff6PeriodForTempoOperand(operand, variant);
            build.pushRaw(0xE8, Category::Tempo, "Tempo",
                          {static_cast<std::uint8_t>(period & 0xFF),
                           static_cast<std::uint8_t>(period >> 8)});
            ++tempoEventsEmitted;
            tally.bump("a $F0 tempo is emitted as an in-stream 0xE8 at its own tick");
          } else {
            tally.bump("a $F0 with operand 0 cannot be expressed as a period and is dropped");
          }
          break;
        }
        case 0xF1: {  // TempoFade: (fadeLength, newTempo) -- a TEMPO RAMP, and FF7 HAS an opcode for it
          // THE DROP HERE WAS ONE-LINE AND WRONG, and the sibling converter is the proof: FF5's `$F4` is
          // emitted as FF7's `0xE9 TempoFade(length, periodLo, periodHi)` by `akao_snes_v3_convert.cpp`, so
          // the target expresses a tempo ramp and "this model carries one tempo" was never the reason.
          //
          // THE HANDLER, read from the driver image at ARAM $11B8 (byte-identical to ROM 0x0516C8):
          //     11B8  c4 49      mov dp,a $49      ; OPERAND 1 -> dp $49, the fade LENGTH
          //     11BA  c4 8c      mov dp,a $8c      ; (stashed first: the fetch below clobbers A)
          //     11BC  3f c9 05   call $05C9        ; fetch OPERAND 2, the NEW TEMPO
          //     11BF  eb 8c      mov y,$8c
          //     11C1  f0 ec      beq $11AF         ; length 0 -> the PLAIN tempo path instead
          //     11C3  80         setc
          //     11C4  a4 46      sbc a $46         ; A = newTempo - CURRENT tempo ($46)
          //     11C6  f0 ed      beq $11B5         ; EQUAL -> no fade at all
          //     11C8  3f c5 0c   call $0CC5        ; the shared step calculator
          //     11CD  da 4a      movw dp,ya $4a    ; the fade STEP lands at dp $4A
          //
          // So the operands are `(length in ticks, target tempo)` and the target tempo is the SAME quantity
          // `$F0` carries -- the driver compares the two directly -- so it goes through the same physical law
          // and the same `ff6PeriodForTempoOperand` conversion the plain tempo uses. The length is a tick
          // count and is passed through, exactly as FF5's case does (`{a, periodLo, periodHi}`).
          //
          // MEASURED over the corpus (`scratch/ff6/f1_f4_sites.cpp`): **12 sites in 8 songs, lengths 96/144/
          // 192/216 and NONE with length 0**, so every site is a real ramp and none needs the driver's
          // plain-tempo branch. The target tempos convert to periods 4307..17227 (20.03..80.13 BPM), all
          // inside FF7's 16-bit period range.
          // The driver's "newTempo == current tempo -> no fade" branch cannot be evaluated here (the current
          // tempo is runtime state that a converter walking the stream does not carry), so it is not
          // reproduced; a site where the two happened to be equal would emit a fade to the tempo already in
          // force, which is a no-op the target performs harmlessly.
          const int fadeLength = a;
          const int newTempo = b;
          if (newTempo > 0) {
            const std::uint16_t period = ff6PeriodForTempoOperand(newTempo, variant);
            build.pushRaw(0xE9, Category::Tempo, "TempoFade",
                          {static_cast<std::uint8_t>(fadeLength),
                           static_cast<std::uint8_t>(period & 0xFF),
                           static_cast<std::uint8_t>(period >> 8)});
            ++tempoFadeEventsEmitted;
            tally.bump("a $F1 tempo fade is emitted as FF7 0xE9 TempoFade(length, period), the same law "
                       "the plain tempo uses");
          } else {
            tally.bump("a $F1 with new tempo 0 has no expressible period and is dropped");
          }
          break;
        }
        case 0xF2: {  // EchoVolume: FF6's EVOL 0..127 scaled ONTO the player's full-wet range, as FF4's
                      // $D4 does. The old `{a >> 1, 0}` peaked at 63 of 10240 = 0.6% wet, which is why the
                      // reverb flag was on and nothing was heard.
          // BSGAME's `$F2` is the same EchoVolume command; remembering its operand lets the model's
          // `SnesEchoState::volume` be the SONG's own EVOL rather than the corpus default (see the echo block
          // at the end). FF6/CT do not read this variable, so their output is unchanged.
          if (variant == Ff6Variant::BsGame) bsGameLastEchoVolume = static_cast<int>(a & 0x7F);
          // FF6'S DRIVER WRITES EVOL = OPERAND >> 1 (2026-11-09), the same law FF5's `$F5` has. MEASURED:
          // every FF6 snapshot checked runs EVOL 25 while its `$F2` operand is 50 (108 Kefka, 203 Techno de
          // Chocobo, 217 Mog, 314c Dancing Mad) -- the 1:1 mapping doubled the echo. SCOPED TO FF6: Chrono
          // Trigger and Radical Dreamers show no doubled cue in the same census, and their
          // cartridge/snapshot parity is pinned byte-identical, so their mapping is left as it was.
          const unsigned evol =
              variant == Ff6Variant::FinalFantasy6 ? (static_cast<unsigned>(a) >> 1u) : static_cast<unsigned>(a);
          const unsigned depth = evol * chip::kPsxReverbDepthFullWet / 127u;
          build.pushRaw(0xEA, Category::Control, "ReverbDepth",
                        {static_cast<std::uint8_t>(depth & 0xFF),
                         static_cast<std::uint8_t>((depth >> 8) & 0xFF)});
          break;
        }
        case 0xF3:  // PanFade (the second one)
          // `(length, target)`, the same order as `$C7` and the same order FF7's `0xAB` reads. This site had
          // the operands swapped too.
          build.pushRaw(0xAB, Category::Control, "PanFade", {static_cast<std::uint8_t>(a), panToFf7(b)});
          break;
        case 0xF4:
          // ---- BSGAME'S `$F4` IS NOT FF6'S MASTER VOLUME -------------------------------------------------
          //
          // The same opcode is the SECOND 7-BIT VOLUME CELL on Radical Dreamers: VGMTrans' BSGAME branch
          // maps `$F4` to `EVENT_VOLUME_ALT`, whose handler reads `vol & $7F` and calls `addExpression` --
          // the SAME command CT's `$FD VolumeAlt` is (the two games share one driver design, and VGMTrans'
          // CT branch maps `$FD` to the same `EVENT_VOLUME_ALT`). The hardware MULTIPLIES the two cells
          // (`$C4` volume x `$F4` volume-alt), and the FF7-shaped model has ONE expression cell, so the
          // conversion reuses the CT path verbatim: `emitCombinedVolume` writes their PRODUCT into
          // `0xA8 Expression`, so neither write can silently replace the other. The CT defect this fixes
          // (last-writer-wins flattening a sequenced delay track) is recorded on `emitCombinedVolume`.
          //
          // IT IS NOT `0xA3 Volume`: that opcode is the chip-GLOBAL master volume, while this cell is
          // per-track and multiplicative, so writing it there would change the wrong quantity.
          if (variant == Ff6Variant::BsGame) {
            build.ctVolumeAlt = a & 0x7F;
            emitCombinedVolume(build, "a BSGAME $F4 Volume(Alternate) multiplies the track volume, emitted "
                                      "as the product in 0xA8 Expression (VGMTrans' EVENT_VOLUME_ALT, the "
                                      "same cell CT's $FD is; the driver masks the operand to $7F)",
                               tally);
            break;
          }
          // MasterVolume: ONE operand to a CHIP-GLOBAL cell, so FF7's 0xA3 Volume is its neighbour
          // THE OLD REASON WAS WRONG. It said "FF7's master volume is not a sequence command" -- but
          // `0xA3 Volume` IS a sequence command and FF5's converter maps its own chip-global volume to it:
          // `akao_snes_v3_convert.cpp`'s `case 0xF8: build.pushRaw(0xA3, ..., {a >> 1})`. Bit-for-bit the
          // same shape as FF6's case in the driver image:
          //     ARAM $11D0  c4 51   mov dp,a $51     ; ONE operand to dp $51
          //                6f      ret
          // -- no voice indexing, no per-track state, so it is a chip-global master volume, which is the
          // concept `0xA3` carries.
          //
          // THE HALVING IS FF5'S, AND IT IS STATED RATHER THAN SILENT. `a >> 1` is what the sibling
          // converter does to put a 0..255 AKAO volume onto the target's 0..127 operand; FF6's own handler
          // does NOT halve (it stores the operand verbatim), so the halving here is the TARGET's scale, not
          // the source's arithmetic. It is the same conversion FF5's `$F8` has shipped with, which is why it
          // is used rather than invented -- but a reader should know it came from the sibling, not the driver.
          //
          // MEASURED over the corpus (`scratch/ff6/f1_f4_sites.cpp`): **38 sites in 38 songs**, each at tick
          // 0 with operands 174..248, i.e. every song sets its master volume once at the head and none sets 0.
          build.pushRaw(0xA3, Category::Control, "Volume", {static_cast<std::uint8_t>(a >> 1)});
          tally.bump("a $F4 master volume is emitted as 0xA3 Volume with FF5's /2 target scaling, because "
                     "the handler writes a chip-global cell and 0xA3 is a sequence command");
          break;
        case 0xF5:  // LoopBreak - a volta, which is SEQUENCE-driven and therefore representable in
                    // principle. Counted here because this round does not model it; the loop the song
                    // takes is the one the layout marks.
          tally.bump("$F5 loop break: a volta the FF7 model has no counterpart for (docs/51)");
          break;
        case 0xF6:  // Goto - the loop the layout marks
          tally.bump("$F6 goto: represented as the track's loop point");
          break;
        case 0xF7:  // FF6/CT: EchoFeedbackFade (two operands). BSGAME: EchoFeedback (ONE operand, absolute).
          if (variant == Ff6Variant::BsGame) {
            // ---- BSGAME'S `$F7` IS THE S-DSP EFB REGISTER, AND FF7 HAS NO EQUIVALENT -----------------
            //
            // VGMTrans' BSGAME map: `EVENT_ECHO_FEEDBACK`, one byte, the echo feedback coefficient the
            // hardware writes to its EFB register (read there as a SIGNED byte). FF7's reverb is ONE preset
            // index plus a wet depth (`Sequence::reverbType` + `0xEA`); there is no feedback coefficient in
            // its sequence vocabulary at all, and docs/114 lists echo FIR/feedback as SNES-only, SONG-LEVEL
            // state rather than a lane. So this is a NAMED APPROXIMATION, not a cue and not a silent drop:
            // the last value is carried on the model's `SnesEchoState::feedback` (the echo block at the end
            // of this function) so the state is truthful, and the loss is counted and named here. It is NOT
            // mapped onto `0xEA ReverbDepth`: depth is the AMOUNT of wet signal, feedback is its decay, and
            // trading one for the other would be a wrong sound rather than a loss.
            tally.bump("a BSGAME $F7 EchoFeedback is an APPROXIMATION: FF7's reverb has no feedback "
                       "parameter, so the value is carried on the model's song-level SnesEchoState instead "
                       "of a sequence cue, and the loss is named here (docs/114: echo EFB/FIR are SNES-only)");
          } else {
            tally.bump("$F7 echo feedback fade dropped: FF7 has no reverb feedback fade");
          }
          break;
        case 0xF8:  // FF6/CT: EchoFirFade (two operands). BSGAME: EchoFir (ONE operand, a filter INDEX).
          if (variant == Ff6Variant::BsGame) {
            // BSGAME's `$F8` is an INDEX into the driver's FIR filter table. That table is NOT located for
            // RD (FF6's is unfound too -- Rule E-2, docs/50 section 14 item 4), so the eight coefficients
            // cannot be recovered from the stream and the model's `SnesEchoState::fir` keeps the identity
            // vector instead of an invented filter. A NAMED APPROXIMATION, counted.
            tally.bump("a BSGAME $F8 EchoFIR is an APPROXIMATION: the operand is an index into a driver FIR "
                       "table that is not located, so the taps cannot be recovered and the model keeps the "
                       "identity filter; the loss is named here (Rule E-2)");
          } else {
            // Rule E-2, NOT implemented blindly: the FIR preset table's address is still unfound
            // (docs/50 section 14 item 4), so FF6's filter indices cannot be named and mapping them onto an
            // FF7 reverb type would be a guess. Counted rather than guessed.
            tally.bump("$F8 echo FIR fade dropped: FF6's filter indices cannot yet be named, so mapping "
                       "them onto an FF7 reverb type would be a guess (Rule E-2)");
          }
          break;
        case 0xF9:  // FF6: IncCpuSharedCounter. CT/BSGAME: CpuControlledSetValue (one operand).
          if (variant == Ff6Variant::BsGame) {
            // REPORT-ONLY: the value the GAME CPU compares in its conditional jump (`$FA`). It is not music,
            // the PSX sequence cannot carry it, and no branch is modelled; counted once per site and named.
            tally.bump("a BSGAME $F9 CpuControlledSetValue is REPORT-ONLY: it sets the value the game CPU's "
                       "conditional jump compares, which is runtime state the sequence cannot carry");
          } else if (variant == Ff6Variant::ChronoTrigger) {
            tally.bump("a CT $F9 CpuControlledSetValue is dropped: it sets the value the game CPU's "
                       "conditional jump compares, which is runtime state the sequence cannot carry");
          } else {
            tally.bump("a CPU-shared counter command: it exists so the GAME can change how a track loops "
                       "(docs/51), and nothing in the sequence can resolve it");
          }
          break;
        case 0xFA:  // FF6: ZeroCpuSharedCounter. CT/BSGAME: CpuControlledJumpV2 (selector + u16 destination).
          if (variant == Ff6Variant::BsGame) {
            // REPORT-ONLY: the decoder reports the site and continues linearly; whether it branches is a
            // value the GAME CPU writes. VGMTrans does not follow it either, so no model event is invented.
            tally.bump("a BSGAME $FA CpuControlledJumpV2 is REPORT-ONLY: the branch condition is game-CPU "
                       "state, so it is recorded/counted and the track continues linearly (VGMTrans' BSGAME "
                       "model does the same)");
          } else if (variant == Ff6Variant::ChronoTrigger) {
            tally.bump("a CT $FA CpuControlledJumpV2 is NOT followed -- whether it branches depends on "
                       "a value the GAME CPU writes -- so the track continues linearly, which is also "
                       "what VGMTrans' CT model does");
          } else {
            tally.bump("a CPU-shared counter command: it exists so the GAME can change how a track loops "
                       "(docs/51), and nothing in the sequence can resolve it");
          }
          break;
        case 0xFB:  // FF6: IgnoreMasterVolume. CT AND BSGAME: PercussionOn.
          if (ff6VariantHasPercussionMode(variant)) {
            // ---- THE DRUM MODE, from here to the matching `$FC` ------------------------------------------
            //
            // CT's V4-CT and RD's V4-BSGAME both switch a note byte's meaning here: the byte selects a kit
            // entry instead of a pitch (VGMTrans' CT/BSGAME maps both call it `EVENT_PERC_ON`, and the
            // decoder sets `Ff6Track::percussion`). Two things have to be closed/opened at the SWITCH, not
            // at the first drum note:
            //   * a slur or a legato hold the melodic path had open belongs to the melodic part; a drum hit
            //     is a plain cut note, and leaving the FF7 state open across the kit would retune or hold
            //     drum voices.
            //   * no program change is emitted here: the first percussion note states the drum program it
            //     needs, and the mode may contain no note at all.
            ctPercussion = true;
            // THE TRANSPOSE IN FORCE ENTERS THE KIT HERE. A `$D9`/`$DA` before this `$FB` is folded into the
            // MELODIC keys (which is why no offset is in force for them), but the drums that follow take
            // the track transpose through the kit, so it has to be stated for the drum keys now.
            ctPercussionOffsetEmitted = false;
            if (ctTransposePercussion != 0) {
              build.pushRaw(0xC0, Category::Control, "Transpose",
                            {static_cast<std::uint8_t>(ctTransposePercussion & 0xFF)});
              ctPercussionOffsetEmitted = true;
            }
            if (build.slurEmitted) {
              build.pushRaw(0xCD, Category::Control, "SlurOff", {});
              build.slurEmitted = false;
            }
            if (build.legatoEmitted) {
              build.pushRaw(0xD1, Category::Control, "LegatoOff", {});
              build.legatoEmitted = false;
            }
            tally.bump(variant == Ff6Variant::BsGame
                           ? "a BSGAME $FB PercussionOn: the notes that follow are re-keyed through Chrono "
                             "Trigger's proven percussion path (program 64+drum index, key 60+index); the "
                             "RD driver's own kit table is NOT established, so the kit mapping is a NAMED "
                             "APPROXIMATION"
                           : "a CT $FB PercussionOn: the notes that follow are re-keyed through the driver's "
                             "percussion table (program 64+drum index, key 60+index, the kit row's own pitch "
                             "and pan)");
          } else {
            tally.bump("$FB ignore master volume dropped");
          }
          break;
        case 0xFC:  // FF6: CpuControlledJump (the walk already stopped there). CT AND BSGAME: PercussionOff.
          if (ff6VariantHasPercussionMode(variant)) {
            ctPercussion = false;
            // THE KIT'S TRANSPOSE ENDS WITH THE KIT. The melodic notes after `$FC` carry their own absolute
            // keys (the decoder folded the transpose into them), so the model's offset must return to 0 or
            // the melodic part would be transposed twice.
            if (ctPercussionOffsetEmitted) {
              build.pushRaw(0xC0, Category::Control, "Transpose", {0});
              ctPercussionOffsetEmitted = false;
            }
            // Restore the melodic program if a drum program is the one in force: the driver never changed
            // its SRCN, so the notes after `$FC` play the track's own program again.
            if (ctEmittedProgram >= kFf6CtPercussionProgramBase && ctMelodicProgram >= 0 &&
                ctEmittedProgram != ctMelodicProgram) {
              build.pushRaw(0xA1, Category::Control, "ProgramChange",
                            {static_cast<std::uint8_t>(ctMelodicProgram & 0x7F)});
              ctEmittedProgram = ctMelodicProgram;
            }
            tally.bump(variant == Ff6Variant::BsGame
                           ? "a BSGAME $FC PercussionOff: the track returns to melodic interpretation (the "
                             "kit mapping itself is the same named approximation as $FB)"
                           : "a CT $FC PercussionOff: the track returns to melodic interpretation");
          } else {
            tally.bump("stopped at an $FC whose destination the game CPU writes: this track's music after "
                       "that point is NOT in the sequence");
          }
          break;
        case 0xFD:
          if (variant == Ff6Variant::BsGame) {
            // BSGAME's `$FD` is Unknown1 (ONE operand) -- not FF6's terminator and not CT's VolumeAlt. The
            // decoder records it and CONTINUES the walk (VGMTrans maps it to EVENT_UNKNOWN1), and no
            // semantics are established, so the site is REPORT-ONLY: counted and named, with no model event
            // (an unknown command has no known musical effect, so it gets no lane -- docs/114-116's rule).
            tally.bump("a BSGAME $FD Unknown1 is REPORT-ONLY: no semantics are established (VGMTrans records "
                       "an unknown event and continues), so it is counted and named, not interpreted");
          } else if (variant == Ff6Variant::ChronoTrigger) {
            // CT's VolumeAlt: one operand, which the driver masks to $7F. IT IS THE SECOND INDEPENDENT
            // VOLUME CELL, not an alias of `$C4`: the hardware multiplies the two (VGMTrans maps `$C4` to
            // `addVol` and `$FD` to `addExpression`), so the model's one expression cell gets their PRODUCT
            // through the same helper `$C4` uses. Writing `$FD` straight into the cell (the old code) lost
            // the distinction whenever a `$C4` followed -- which is exactly the sequenced delay tracks of
            // `105 Memories of Green`, whose `$FD 40` was replaced by the shared notation's `$C4 90` and
            // played at the piano's own level (the user's "the echo'd piano track is too loud").
            build.ctVolumeAlt = a & 0x7F;
            emitCombinedVolume(build, "a CT $FD VolumeAlt multiplies the track volume, emitted as the "
                                     "product in 0xA8 Expression (the driver masks the operand to $7F)",
                               tally);
          } else {
            tally.bump("an in-stream end opcode dropped: FF7 has no equivalent");
          }
          break;
        default:
          tally.bump("an unmapped command");
          break;
      }
    }

    // A RUN THAT REACHES THE END OF THE TRACK IS CLOSED, so the emitted state never dangles. This costs
    // one byte and buys a sequence a reader can walk without carrying slur state into the next track —
    // the same reason every other opened construct here is closed explicitly.
    // THE DRUM MODE AT THE END OF A TRACK (CT and BSGAME). A track whose `$FB`/`$FC` pair leaves percussion
    // ON at the end is a drum track. Its notes were RE-KEYED as they were emitted (see the note branch's
    // percussion block): the program selects the bank's drum row for that index and the key is the driver's
    // KEY_BIAS key, so the model's `VoiceKind::Percussion` here is a description of the track, not a promise
    // about its notes -- they are already the kit's. A kit row the bank does not hold (the kit's hole
    // indices, or a song whose .spc/cartridge kit is absent) plays the bank's silent row, which is how the
    // reference model treats a hole: no drum at that index. FOR BSGAME the kit table itself is the named gap,
    // which is why the conversion calls the kit mapping an approximation rather than a claim.
    if (ff6VariantHasPercussionMode(variant) && source.percussion) {
      build.ff7->voiceKind = VoiceKind::Percussion;
      tally.bump(variant == Ff6Variant::BsGame
                     ? "a BSGAME track ends in percussion mode: marked VoiceKind::Percussion; its notes were "
                       "re-keyed through the kit path (program 64+index, key 60+index) - the kit table is "
                       "the named approximation"
                     : "a CT track ends in percussion mode: marked VoiceKind::Percussion; its notes were "
                       "re-keyed through the cartridge/snapshot percussion kit (program 64+index, key "
                       "60+index)");
    }
    if (build.slurEmitted) {
      build.pushRaw(0xCD, Category::Control, "SlurOff", {});
      build.slurEmitted = false;
      tally.bump("a slur still in force at the end of a track is closed with 0xCD SlurOff");
    }
    if (build.legatoEmitted) {
      build.pushRaw(0xD1, Category::Control, "LegatoOff", {});
      build.legatoEmitted = false;
      tally.bump("a hold still in force at the end of a track is closed with 0xD1 LegatoOff");
    }

    // A track that never issued an octave still needs one before its first note, and a track with no
    // notes at all needs none. `ensureOctave` is called by the notes themselves, so this only covers the
    // case where a track HAS notes but the walk never saw an octave command - which cannot happen with
    // this decoder, and is asserted rather than assumed.
    //
    // A LOOPING TRACK IS CLOSED WITH THE BACK-EDGE, NOT WITH NOTHING. FF6's `$F6 Goto` keeps returning, so
    // the converted track ends at `0xCA LoopAgain` (which `akao_seq.cpp` implements as a return to the
    // enclosing `0xC8` for ever) instead of simply stopping. A track whose walk stopped at an `$FC` is NOT
    // looping and gets no back-edge -- its music after the gate is genuinely not in the sequence.
    if (loopMarked && !loopClosed) {
      build.pushRaw(0xCA, Category::Loop, "LoopAgain", {});
      tally.bump("a looped FF6 track is emitted with 0xC8 LoopStart / 0xCA LoopAgain, so an EXPORTED file "
                 "loops and not only the editor");
    } else if (!build.ff7->events.empty() && build.ff7->events.back().opcode != 0xA0) {
      // ---- A NON-LOOPING TRACK NEEDS ITS OWN TERMINATOR, OR THE READER WALKS OUT OF IT ----------------
      //
      // THE DEFECT THIS FIXES (docs/49 §14.5t). Every FF6 track that does not end in a back-edge used to
      // end on a note or rest byte, and the reader has NO terminator to stop at: `akao_seq.cpp`'s walk
      // only ends at byte `0xA0 End` (line 489) or when it revisits an address. So the walk ran off the
      // end of the track, through the NEXT track's stream, and out of the sequence:
      //
      //     TrackOutOfRange: track 1 ran past the sequence end at 331
      //
      // MEASURED: **17 of the 77 FF6 songs** exported to a file no reader could walk, and the failing
      // tracks' tails were all the same shape -- `... 0x8F 0x39 0x38 0x86`, no transfer -- while every
      // track of a PASSING song ended `0xC8 LoopStart / 0xCA LoopAgain`. `layoutImageLessSequence`
      // already appends exactly this `0xA0` for the image-less NES path (akao_encode.cpp:782-801), so
      // this is the FF6 builder doing what that path does for the reason that path records.
      //
      // THE BYTE, NOT A BACK-EDGE. `0xCA LoopAgain` would be a lie for a track that does not loop, and
      // `0xC8/0xCA` needs a matching pair. `0xA0 End` is the format's own "this track stops here", the
      // reader's documented terminator, and it is what the NES layout already emits.
      build.pushRaw(0xA0, Category::End, "End", {});
      tally.bump("a non-looping FF6 track is closed with 0xA0 End, so the exported file's walk stops at "
                 "the track instead of running out of the sequence (R-8)");
    }
    seq.tracks[t].endTick = build.tick;
    if (hasLoop) {
      seq.tracks[t].loops = true;
      seq.diagnostics.push_back(
          std::string("track ") + std::to_string(t) + " loops at tick " + std::to_string(source.loopTick) +
          (continuesAfterLoop ? " and continues into the game's ending after tick " +
                                    std::to_string(source.ctLoopEndTick) + " (CT $FA exit)"
                              : ""));
    }
    if (source.stoppedOnCpuJump) {
      seq.diagnostics.push_back(
          "track " + std::to_string(t) +
          " is TRUNCATED: its walk stopped at an $FC CpuControlledJump, so the music this track plays "
          "after that point is not in the sequence (docs/51)");
    }
  }

  if (song.cpuJumpSites > 0) {
    if (variant == Ff6Variant::BsGame) {
      // BSGAME's CPU-controlled branch is `$FA CpuControlledJumpV2`, the same command shape CT's is, and the
      // walk CONTINUES past it (VGMTrans' BSGAME model records the event and does not follow the branch).
      // The FF6 `$FC` wording would read as truncated tracks that were never truncated.
      seq.diagnostics.push_back(
          "song has " + std::to_string(song.cpuJumpSites) +
          " BSGAME $FA CpuControlledJumpV2 site(s) across tracks; they are NOT followed (their condition is "
          "a value the GAME CPU writes), so each track continues linearly - REPORT-ONLY, not music lost");
    } else if (variant == Ff6Variant::ChronoTrigger) {
      // CT's CPU-controlled branch is `$FA`, not FF6's `$FC`, and the walk CONTINUES past it. Saying
      // "$FC CpuControlledJump" here (the FF6 wording) read as eight truncated tracks in a CT song.
      seq.diagnostics.push_back(
          "song has " + std::to_string(song.cpuJumpSites) +
          " CT $FA CpuControlledJumpV2 site(s) across tracks; they are NOT followed (their condition is a "
          "value the GAME CPU writes), so each track continues linearly");
    } else {
      seq.diagnostics.push_back("song has " + std::to_string(song.cpuJumpSites) +
                                " $FC CpuControlledJump site(s) across tracks");
    }
    // THE FF6 TIER MARKERS ARE FF6 SONG KNOWLEDGE (Dancing Mad's three tiers, the Phantom Train's two
    // movements, the ending suites) keyed by the generated table's titles/ordinals. A CT song has neither,
    // so the block is skipped for that variant rather than emitting a generic "Section 1" marker.
    if (variant == Ff6Variant::FinalFantasy6) {
      using akseq::codec::akao::SequenceMarker;
      const std::vector<std::int32_t>* contTicks = nullptr;
      for (const Ff6Track& tr : song.tracks) {
        if (!tr.continuationTicks.empty()) {
          contTicks = &tr.continuationTicks;
          break;
        }
      }
      const auto tierTickAt = [&](std::size_t idx, std::int32_t fallback) -> std::int32_t {
        if (contTicks != nullptr && idx < contTicks->size()) return (*contTicks)[idx];
        return fallback;
      };
      if (song.title.find("Dancing Mad") != std::string::npos || options.songOrdinal == 52) {
        seq.markers.push_back(SequenceMarker{0, "Tier 1", "Allegro / Pipe Organ"});
        seq.markers.push_back(SequenceMarker{tierTickAt(0, 2688), "Tier 2", "Arpeggio / Drums"});
        seq.markers.push_back(SequenceMarker{tierTickAt(1, 7584), "Tier 3", "Solemn Choir"});
      } else if (song.title.find("Train") != std::string::npos) {
        seq.markers.push_back(SequenceMarker{0, "Movement 1", "Train Moving"});
        seq.markers.push_back(SequenceMarker{tierTickAt(0, 288), "Movement 2", "Train Stopped"});
      } else if (song.title.find("Ending") != std::string::npos) {
        seq.markers.push_back(SequenceMarker{0, "Movement 1", "Opening"});
        seq.markers.push_back(SequenceMarker{tierTickAt(0, 5184), "Movement 2", "Transition"});
      } else {
        seq.markers.push_back(SequenceMarker{0, "Section 1", "Opening"});
        seq.markers.push_back(SequenceMarker{tierTickAt(0, 2688), "Section 2", "Gate Branch"});
      }
    }
  }

  // ---- UNUSED TRACK SLOTS ARE REMOVED BEFORE THE LAYOUT, AND THAT ORDER IS REQUIRED -------------------
  //
  // `encode()` refuses the sequence outright when any byte of the event region is claimed by no event, and
  // a track the song never uses produces NO events — so the bytes its pointer slot reserves are claimed by
  // nobody. MEASURED, twice, in two different shapes: with the removal after the layout, "byte 0x000022 is
  // claimed by no decoded event" — that is the TRACK POINTER TABLE itself, because the layout had reserved
  // 2 bytes for a track that was then deleted. Padding does not help either, because a padding byte is by
  // definition owned by nobody.
  //
  // Dropping the track is the honest fix rather than relaxing the encoder: a track with no events plays
  // nothing, so removing it cannot change the music. `trackBits` is rebuilt for the same reason — a set bit
  // for a track that is not there is a lie about the sequence.
  std::vector<int> sourceIndexForTrack;
  {
    std::vector<Track> used;
    used.reserve(seq.tracks.size());
    sourceIndexForTrack.reserve(seq.tracks.size());
    for (std::size_t i = 0; i < seq.tracks.size(); ++i) {
      if (seq.tracks[i].events.empty()) continue;
      used.push_back(std::move(seq.tracks[i]));
      sourceIndexForTrack.push_back(static_cast<int>(i));
    }
    if (used.size() != seq.tracks.size()) {
      seq.diagnostics.push_back(std::to_string(seq.tracks.size() - used.size()) +
                                " unused track slot(s) removed: a track with no events produces no bytes, "
                                "and the encoder refuses a sequence whose event region holds a byte no "
                                "event claims");
    }
    seq.tracks = std::move(used);
    seq.trackBits = seq.tracks.empty() ? 0u : ((1u << seq.tracks.size()) - 1u);
  }
  if (seq.tracks.empty()) {
    return fail<Sequence>(base::Code::NoSequence,
                          "every track of the decoded FF6 song is empty, so there is nothing to encode");
  }

  auto laid = layOutSequence(seq);
  if (!laid.ok()) return fail<Sequence>(laid.error.code, laid.error.detail);

  // ---- the loop points, in BYTE offsets, now that the layout has run ----------------------------------
  //
  // `Track::loopPoint` is a BYTE offset, not a tick - a distinction the player got wrong once already,
  // and one that silently produces a nonsense loop point rather than an error. The decoder recorded the
  // loop as a TICK, so it is mapped through the event list here rather than computed twice.
  for (std::size_t t = 0; t < seq.tracks.size(); ++t) {
    const Ff6Track& source = song.tracks[static_cast<std::size_t>(sourceIndexForTrack[t])];
    Track& target = seq.tracks[t];
    if (source.end != Ff6TrackEnd::GotoLoop && source.ctContinuationRomAddress == 0) continue;
    target.loops = true;
    // ---- THE LOOP POINT IS THE `0xC8` THE TRACK HOLDS, BY CONSTRUCTION --------------------------
    //
    // It used to be recomputed as "the first event at or after the loop tick", which is the same rule
    // and a different answer whenever another event shares that tick: `tests/ff6_opcode_widths.cpp`
    // measures the two against each other over all 77 songs, and it found **379 of 458 looped tracks**
    // agreeing and 79 not -- the file looping at one byte while the model names the next. The event is
    // already in the list, so the offset is read rather than derived, and the two cannot disagree.
    //
    // The tick scan stays as the fallback for a track whose loop metadata was set without an in-stream
    // bracket; the tick-0 case is the whole track's loop, which is what an infinite `$E2 count=0` means.
    std::uint32_t point = target.events.empty() ? 0u : target.events.front().offset;
    for (const Event& e : target.events) {
      if (e.category == Category::Loop && e.opcode == 0xC8) {
        point = e.offset;
      }
    }
    target.loopPoint = point;
    target.loopEnd = target.events.empty() ? 0u : target.events.back().offset;
    for (const Event& e : target.events) {
      if (e.category == Category::Loop && e.opcode == 0xCA) {
        target.loopEnd = e.offset;
      }
    }
  }

  // ---- THE SONG'S LOOP AND BRANCH POINTS BECOME MODEL MARKERS (docs/175 WP-H) -------------------------
  //
  // THE USER'S REQUIREMENT, docs/175 WP-H: "the sequencer must parse and SHOW ALL loop points, but ignore
  // them for playback by default -- play straight through the entire song -- with the loop control exposed
  // as a Markers-tab setting that simulates the game's own loop management."
  //
  // BEFORE THIS BLOCK the converted model of every FF6/CT song carried an EMPTY `Sequence::markers`, so the
  // effect rack's Markers page said "No markers" for a stream that is full of them: `$E2 LoopStart`/`$E3
  // LoopEnd` brackets (the walk unrolls them, so the model only ever sees one pass of each), `$F5
  // LoopBreak` voltes, `$F6 Goto` back-edges and movement jumps, and Chrono Trigger's `$FA
  // CpuControlledJumpV2` exits -- the opcode that carries the GAME's own way out of a loop into the rest of
  // the song. Each marker carries the SOURCE OPCODE in its NAME (the tab lists the loop marker "with its
  // opcode") and the branch's resolved destination TICK in the description, because a tick is what every
  // view can draw against while a raw byte address means nothing to the editor. A destination the walk
  // never decoded (the music on the other side of a loop it stops at) is still named by its byte address,
  // which is the honest answer until that continuation itself is decoded.
  //
  // ONE MARKER PER SOURCE BYTE, not per execution: `$E3` is re-read once per pass, so a counted loop emits
  // the same close many times; grouping by the event's ADDRESS is what makes the list a list of POINTS.
  {
    using akseq::codec::akao::SequenceMarker;
    struct Site {
      const Ff6Track* source = nullptr;   // the SOURCE track this byte belongs to
      std::uint32_t address = 0;          // the source byte's address (the identity)
      std::uint8_t opcode = 0;
      std::int32_t firstTick = 0;
      std::int32_t lastTick = 0;
      std::size_t occurred = 0;
      std::size_t track = 0;              // the CONVERTED track index, for the description
      std::array<std::uint8_t, 3> raw{};
    };
    // The source byte a branch points at, resolved to a model tick when the walk decoded that byte.
    const auto tickAtAddress = [](const Ff6Track& track, std::uint32_t address,
                                  std::int32_t* tick) -> bool {
      for (const Ff6Event& event : track.events) {
        if (event.address == address) {
          *tick = event.tick;
          return true;
        }
      }
      for (const Ff6Note& note : track.notes) {
        if (note.address == address) {
          *tick = note.tick;
          return true;
        }
      }
      return false;
    };
    // A `$F6`/`$F5`/`$FC` destination is stored the way the track pointers are: a 16-bit offset from the
    // track region, `D + ((operand - D) mod 0x10000)` (docs/49 section 3) -- the same arithmetic
    // `akao_snes_v4.cpp`'s own walk uses, so the marker names the byte the driver would go to.
    const auto destinationAddress = [&song](const std::array<std::uint8_t, 3>& raw,
                                            std::size_t lo) -> std::uint32_t {
      const std::uint32_t operand = static_cast<std::uint32_t>(raw[lo]) |
                                    (static_cast<std::uint32_t>(raw[lo + 1]) << 8);
      return song.romTrackRegion + ((operand - song.trackRegionAddr) & 0xFFFFu);
    };
    const auto hex16Text = [](std::uint32_t value) -> std::string {
      char buf[16];
      std::snprintf(buf, sizeof buf, "0x%04X", static_cast<unsigned>(value & 0xFFFFu));
      return std::string(buf);
    };
    // WHICH OPCODES ARE LOOP/BRANCH POINTS, and which V4 variant owns them. FF6's `$FA` is a zero-operand
    // shared-counter command and its `$FC` is the CPU-controlled jump; CT's and BSGAME's are the mirror
    // (`$FA` CpuControlledJumpV2 with a selector + u16 destination, `$FC` PercussionOff with none), so a
    // marker for the wrong reading would name an operand that is not there.
    const bool ctFamily = song.variant != Ff6Variant::FinalFantasy6;
    std::vector<Site> sites;
    for (std::size_t t = 0; t < seq.tracks.size(); ++t) {
      const Ff6Track& source = song.tracks[static_cast<std::size_t>(sourceIndexForTrack[t])];
      for (const Ff6Event& event : source.events) {
        const std::uint8_t opcode = event.opcode;
        const bool isPoint = opcode == 0xE2 || opcode == 0xE3 || opcode == 0xF5 || opcode == 0xF6 ||
                             (opcode == 0xFA && ctFamily) || (opcode == 0xFC && !ctFamily);
        if (!isPoint) continue;
        auto existing = std::find_if(sites.begin(), sites.end(), [&](const Site& site) {
          return site.track == t && site.address == event.address && site.opcode == opcode;
        });
        if (existing == sites.end()) {
          Site site;
          site.source = &source;
          site.address = event.address;
          site.opcode = opcode;
          site.firstTick = event.tick;
          site.lastTick = event.tick;
          site.occurred = 1;
          site.track = t;
          site.raw = event.raw;
          sites.push_back(site);
        } else {
          ++existing->occurred;
          existing->lastTick = event.tick;
        }
      }
    }

    constexpr std::size_t kMaxSongLoopMarkers = 512;
    for (const Site& site : sites) {
      if (seq.markers.size() >= kMaxSongLoopMarkers) break;
      const char* name = nullptr;
      std::int32_t tick = site.firstTick;
      std::string description;
      const std::string trackText = "track " + std::to_string(site.track);
      switch (site.opcode) {
        case 0xE2: {
          name = "0xE2 LoopStart";
          // The V4 walk plays the body `operand + 1` times, and operand 0 is "for ever".
          if (site.raw[0] == 0) {
            description = trackText + ": counted loop start, for ever (operand 0)";
          } else {
            description = trackText + ": counted loop start, " +
                          std::to_string(static_cast<int>(site.raw[0]) + 1) + " pass(es)";
          }
          break;
        }
        case 0xE3: {
          name = "0xE3 LoopEnd";
          description = trackText + ": counted loop close";
          if (site.occurred > 1) {
            description += ", reached " + std::to_string(site.occurred) + "x";
          }
          break;
        }
        case 0xF5: {
          name = "0xF5 LoopBreak";
          const std::uint32_t destination = destinationAddress(site.raw, 1);
          std::int32_t destinationTick = -1;
          description = trackText + ": volta on pass " + std::to_string(site.raw[0]) +
                        ", destination " + hex16Text(destination);
          description += tickAtAddress(*site.source, destination, &destinationTick)
                             ? " (tick " + std::to_string(destinationTick) + ")"
                             : " (not decoded)";
          break;
        }
        case 0xF6: {
          name = "0xF6 Goto";
          const std::uint32_t destination = destinationAddress(site.raw, 0);
          std::int32_t destinationTick = -1;
          const bool resolved = tickAtAddress(*site.source, destination, &destinationTick);
          if (resolved) tick = destinationTick;  // the marker sits where the music continues
          description = trackText;
          if (resolved && destinationTick < site.firstTick) {
            description += ": loop back-edge from tick " + std::to_string(site.firstTick);
          } else {
            description += ": movement jump from tick " + std::to_string(site.firstTick);
            if (!resolved) description += " to byte " + hex16Text(destination);
          }
          break;
        }
        case 0xFA: {
          name = "0xFA CpuJump";
          const std::uint32_t destination = destinationAddress(site.raw, 1);
          std::int32_t destinationTick = -1;
          description = trackText + ": CPU-controlled exit (selector " +
                        std::to_string(static_cast<int>(site.raw[0]) & 0x0F) + ")";
          if (tickAtAddress(*site.source, destination, &destinationTick)) {
            description += ", destination tick " + std::to_string(destinationTick);
          } else {
            description += ", destination byte " + hex16Text(destination) + " (not decoded)";
          }
          break;
        }
        case 0xFC: {
          name = "0xFC CpuJump";
          const std::uint32_t destination = destinationAddress(site.raw, 0);
          std::int32_t destinationTick = -1;
          description = trackText + ": CPU-controlled jump";
          if (tickAtAddress(*site.source, destination, &destinationTick)) {
            description += ", destination tick " + std::to_string(destinationTick);
          } else {
            description += ", destination byte " + hex16Text(destination) + " (not decoded)";
          }
          break;
        }
        default:
          continue;
      }
      // A marker is a POINT: eight tracks that loop at the same tick produce one row, not eight.
      const bool duplicate =
          std::any_of(seq.markers.begin(), seq.markers.end(), [&](const SequenceMarker& marker) {
            return marker.tick == tick && name != nullptr && marker.name == name;
          });
      if (duplicate) continue;
      seq.markers.push_back(SequenceMarker{tick, name, description});
    }
    // Emit interior section-loop markers for multi-tier / multi-loop songs (e.g. Dancing Mad,
    // Phantom Train, Chrono Trigger Lavos' Theme) so every interior loop range is visible on the
    // Markers tab even when playback continues straight into the next section.
    for (std::size_t t = 0; t < seq.tracks.size(); ++t) {
      const Ff6Track& source = song.tracks[static_cast<std::size_t>(sourceIndexForTrack[t])];
      for (const Ff6SectionLoop& sl : source.sectionLoops) {
        if (!sl.continuedAfter) continue;
        const std::string desc = "track " + std::to_string(t) + ": interior loop " +
                                 std::to_string(sl.startTick) + ".." + std::to_string(sl.endTick);
        const bool dup =
            std::any_of(seq.markers.begin(), seq.markers.end(), [&](const SequenceMarker& m) {
              return m.tick == sl.startTick && m.name == "0xF6 Loop";
            });
        if (!dup) seq.markers.push_back(SequenceMarker{sl.startTick, "0xF6 Loop", desc});
      }
    }
    // Ordered by POSITION, which is the order every view draws and the Markers page lists in.
    std::stable_sort(seq.markers.begin(), seq.markers.end(),
                     [](const SequenceMarker& a, const SequenceMarker& b) { return a.tick < b.tick; });
  }

  seq.noteCount = 0;
  for (const Track& track : seq.tracks) {
    for (const Event& e : track.events) {
      if (e.category == Category::Note) ++seq.noteCount;
    }
  }

  // ---- EMPTY TRACKS ARE REMOVED, AND THAT IS A CORRECTNESS REQUIREMENT --------------------------------
  //
  // `encode()` refuses the sequence outright when any byte of the event region is claimed by no event, and
  // a track the song never uses produces NO events — so it starts at the region's end and claims nothing
  // there. MEASURED on `212 Johnny C. Bad`, whose seven tracks include one with a NULL pointer into an
  // unused slot: "byte 0x000A3B is claimed by no decoded event and covered by no overlay range". Padding
  // does not help, because a padding byte is by definition owned by nobody.
  for (const auto& [what, count] : tally.counts) {
    seq.diagnostics.push_back(std::to_string(count) + " x " + what);
  }
  // ---- THE BSGAME COMMAND LEDGER, ONE SUMMARY LINE PER SONG -------------------------------------------
  //
  // The report must NAME what each command class did, not only count it: that is the deliverable's
  // "every command -> exactly one of cue / named approximation / report-only" made checkable. The counts
  // come from the same classification the census and the test read (`ff6BsGameCommandLedgerFor`), so the
  // report, the census and the test cannot disagree about what happened. `unmapped` must be 0; if it is
  // not, the summary SAYS SO in the user's report rather than hiding a silently-dropped command.
  if (variant == Ff6Variant::BsGame) {
    const Ff6BsGameCommandLedger ledger = ff6BsGameCommandLedgerFor(song);
    const auto opcodeCount = [&](const std::map<int, std::size_t>& byOpcode, int opcode) {
      const auto it = byOpcode.find(opcode);
      return it == byOpcode.end() ? std::size_t{0} : it->second;
    };
    std::string line = "BSGAME command ledger: " + std::to_string(ledger.mapped) + " mapped (FF7 cue), " +
                       std::to_string(ledger.approximated) + " approximated (named), " +
                       std::to_string(ledger.reportOnly) + " report-only (non-musical), " +
                       std::to_string(ledger.ends) + " terminator site(s), " +
                       std::to_string(ledger.unmapped) + " UNMAPPED";
    if (!ledger.approximationByOpcode.empty()) {
      line += "; approximated:";
      for (const auto& [opcode, count] : ledger.approximationByOpcode) {
        char name[24];
        std::snprintf(name, sizeof name, " $%02X x%zu", opcode, count);
        line += name;
      }
    }
    if (!ledger.reportOnlyByOpcode.empty()) {
      line += "; report-only:";
      for (const auto& [opcode, count] : ledger.reportOnlyByOpcode) {
        char name[24];
        std::snprintf(name, sizeof name, " $%02X x%zu", opcode, count);
        line += name;
      }
    }
    seq.diagnostics.push_back(line);
    // THE ECHO CLASSES, NAMED WITH THE SONG'S OWN LAST VALUE. FF7 has no echo feedback/FIR command, so what
    // the conversion can honestly say is which sites were seen and what the model now carries (docs/114
    // lists these as SNES-only song-level state, not a lane).
    const std::size_t feedbackSites = opcodeCount(ledger.approximationByOpcode, 0xF7);
    const std::size_t firSites = opcodeCount(ledger.approximationByOpcode, 0xF8);
    if (feedbackSites != 0 || firSites != 0) {
      std::string echoLine = "BSGAME echo:";
      if (feedbackSites != 0) {
        echoLine += " $F7 EchoFeedback x" + std::to_string(feedbackSites) + " (last value " +
                    std::to_string(song.lastEchoFeedback) +
                    ", carried on the model's SnesEchoState::feedback)";
      }
      if (firSites != 0) {
        echoLine += std::string(feedbackSites != 0 ? ";" : "") + " $F8 EchoFIR x" + std::to_string(firSites) +
                    " (last index " + std::to_string(song.lastEchoFir) +
                    ", UNRESOLVED: RD's FIR table is not located, so the taps cannot be recovered and the "
                    "identity filter stands)";
      }
      echoLine += ". FF7 has no echo feedback/FIR command: these are NAMED approximations, not cues";
      seq.diagnostics.push_back(echoLine);
    }
    // ---- THE `$E8` DURATION LEDGER ------------------------------------------------------------
    //
    // `$E8` is lossless end to end. The BSGAME decoder applies it, the MODEL keeps the exact source span as
    // the note's `deltaTime` (which is what the native `rd` writer re-emits as `$E8 <ticks>`), and the FF7
    // target writes a span that is not directly one of its eleven duration values through the exact
    // `0xA2 NextNoteLength <ticks>` cue -- so even 1, 2 and 5 ticks, which no sum of FF7 lengths can make,
    // are written exactly. NOTHING is rounded; this line says how many sites used the cue so the mechanism
    // is visible in the report.
    if (bsGameOverriddenDurations != 0) {
      std::string durationLine = "BSGAME $E8 OnetimeDuration: " +
                                 std::to_string(bsGameOverriddenDurations) +
                                 " note-like byte(s) carry an overridden length, kept EXACTLY in the model; " +
                                 std::to_string(bsGameA2CueLengths) +
                                 " of them are not direct FF7 duration values and are written with the exact "
                                 "0xA2 NextNoteLength cue (raw ticks, no rounding)";
      seq.diagnostics.push_back(durationLine);
    }
  }
  // THE S-DSP ECHO STATE, FROM WHAT THIS PATH MEASURED. The FF6 import is ROM-side: `Ff6Song` is decoded
  // from the cartridge's own song data and carries no `.spc` register block, so the snapshot's EON/EFB/FIR
  // cannot be read here. What IS real is the caller's measured echo state in `options` (the shell's
  // per-song echo volume and delay) and the per-track `$D4`/`$D5` routing, which the emitter above has
  // already turned into one `0xC2` per echoed track. The rest are the MEASURED CORPUS figures from
  // docs/50 sections 9.2-9.3, named as such in `source`: EDL is $05 (80 ms) in every trace, EVOL is $19
  // (25) in most songs, EFB is $64 (100) in the majority of the measured templates. THE FIR IS THE ONE
  // VALUE THAT IS A FALLBACK rather than a song measurement -- FF6 animates its filter, with 105..325
  // distinct tap vectors per song (docs/50 section 9.3) -- so the identity set stands in and the source
  // string says exactly that. A caller that wants the cartridge's filter needs a `.spc` snapshot of the
  // song, which this path does not have.
  {
    akseq::codec::akao::SnesEchoState echo;
    echo.present = true;
    const double delayMs = options.echoDelayMs > 0.0 ? options.echoDelayMs : 80.0;
    echo.delay = static_cast<std::uint8_t>(std::clamp<long>(std::lround(delayMs / 16.0), 0L, 15L));
    echo.feedback = 0x64;
    echo.volume = options.reverbDepth >= 0
                      ? static_cast<std::uint8_t>(
                            std::clamp((options.reverbDepth * 127 + 5120) / 10240, 0, 127))
                      : static_cast<std::uint8_t>(0x19);
    echo.fir = {0x7F, 0, 0, 0, 0, 0, 0, 0};
    echo.routingMask = echoRoutingMaskFromTracks(seq);
    echo.enabled = true;
    if (variant == Ff6Variant::BsGame) {
      // BSGAME'S OWN ECHO STATE, FROM THE SONG'S OWN COMMANDS. `$F7` is the absolute EFB register (last
      // write wins, which is what the hardware holds once the stream has run) and `$F2` the EVOL; both are
      // per-song facts the ROM-side FF6 path does not have. FF7 cannot REPRODUCE them (no EFB/FIR command),
      // but the model can at least carry the truth, and the report names the two approximations. EDL has no
      // BSGAME command, so it stays the caller's measured/default value; the FIR INDEX is unresolved (the
      // table is not located), so the identity vector stands and the report says so.
      if (song.lastEchoFeedback >= 0) {
        echo.feedback = static_cast<std::uint8_t>(std::clamp(song.lastEchoFeedback, 0, 127));
      }
      if (bsGameLastEchoVolume >= 0) echo.volume = static_cast<std::uint8_t>(bsGameLastEchoVolume);
      echo.source =
          "Radical Dreamers BSGAME converter: EFB from the song's own last $F7 and EVOL from its last $F2; "
          "EDL from the import's echo state (BSGAME has no delay command); FIR identity because $F8 is an "
          "index into an unlocated driver table (named in the report). FF7 has no echo feedback/FIR command";
    } else if (variant == Ff6Variant::ChronoTrigger && options.haveCtRomEcho) {
      // CHRONO TRIGGER'S OWN ECHO SETTINGS, FROM THE SONG'S CANONICAL SNAPSHOT (2026-10-27). The ROM has
      // no register block; the capture does. Measured over the 92 captures EDL is 3..15 (only 24 at 5), so
      // the old corpus default of 80 ms was wrong for most songs -- the reported wrong echo delay. Every
      // value here is read from the capture's DSP registers, not approximated.
      const CtRomEchoState& state = options.ctRomEcho;
      echo.delay = state.edl;
      echo.feedback = state.feedback;
      echo.volume = state.volume;
      for (std::size_t tap = 0; tap < 8; ++tap) echo.fir[tap] = state.fir[tap];
      echo.routingMask = state.routingMask;
      echo.enabled = state.enabled != 0;
      echo.source =
          "Chrono Trigger ROM converter: EDL/EFB/EVOL/FIR/EON from the song's canonical snapshot's own DSP "
          "registers (ct_rom_echo_generated.h), the same capture the slot plan uses";
    } else {
      echo.source =
          "FF6 converter: EDL/EVOL from the import's measured echo state; EFB corpus default, FIR identity "
          "because FF6 animates its filter and a ROM import has no .spc snapshot (docs/50 9.2-9.3)";
    }
    seq.snesEcho = echo;
  }

  base::Result<Sequence> result;
  result.value = std::move(seq);
  return result;
}

std::size_t ff6AnnotateCtDriverPitchSlides(Sequence& sequence, const Ff6ConvertOptions& options) {
  // THE MEASURED LAW, APPLIED TO THE CONVERTED STREAM (docs/94 section 6C2). Every value below is in the
  // driver's own 16-bit pitch position; the model's `0xA4` offset is a ratio in 1/16 semitones relative to
  // the note's `base`, so the Player only needs `base`/`from`/`to` and the tick count to reproduce the
  // hardware's linear-in-register ramp across the driver's own command ticks.
  //
  // THE DRIVER'S ORDER IS `$C8` THEN NOTE, and that is load-bearing: Lavos track 1's `C8 0D 4E` comes
  // BEFORE the note it bends, so it arms a slide that the note's first tick then applies. The walk below
  // therefore looks ahead for the coming note when a `$C8` has no note yet, and carries the accumulated
  // virtual-note position THROUGH the note-on (the hardware's `$F3A1+X` cell keeps the value the armed slide
  // put there: measured 137 after slide A, 121 after `C8 84 F0`).
  if (!options.haveCtProgramTuning) return 0;
  const std::span<const std::uint16_t> table = ff6DocumentedPitchTable();
  std::size_t annotated = 0;
  for (std::size_t t = 0; t < sequence.tracks.size(); ++t) {
    const auto& events = sequence.tracks[t].events;
    int program = -1;
    int baseKey = -1;
    // The driver's virtual-note cell `$F3A1+X`, relative to the note's own key: every `$C8` operand applied
    // since the note-on, in the driver's note-index space (decoded key - 10; `SBC A,#$0A` at ARAM `$0552`).
    int accum = 0;
    bool haveNote = false;
    std::int32_t slideTick = -1;
    for (std::size_t i = 0; i < events.size(); ++i) {
      const Event& e = events[i];
      if (e.opcode == 0xA1 && e.operandBytes == 1) {
        program = e.operand;
        continue;
      }
      if (e.category == Category::Note && e.key >= 0) {
        // A new note re-establishes the virtual note at its own key -- except when a slide at this same tick
        // already established the note's key and accumulation.
        if (e.tick != slideTick) {
          baseKey = e.key;
          accum = 0;
          haveNote = true;
        }
        continue;
      }
      if (e.opcode != 0xA4 || e.operandBytes != 2) continue;
      if (program < 0 || program >= static_cast<int>(kFf6CtSlotCount)) continue;

      // Look ahead for a Note at the SAME tick: the driver's order is `$C8` THEN note, so when a note plays
      // with a slide, the slide event precedes the note event at the same tick. The new note resets the
      // virtual-note position to its own key, rather than carrying the previous note's accumulation or key.
      int sameTickNote = -1;
      for (std::size_t j = i + 1; j < events.size(); ++j) {
        if (events[j].tick != e.tick) break;
        if (events[j].category == Category::Note && events[j].key >= 0) {
          sameTickNote = events[j].key;
          break;
        }
      }

      int base = baseKey;
      if (sameTickNote >= 0) {
        baseKey = sameTickNote;
        base = baseKey;
        accum = 0;
        haveNote = true;
        slideTick = e.tick;
      } else if (!haveNote) {
        // The `$C8` before the track's first note: its slide bends the note that follows it.
        for (std::size_t j = i + 1; j < events.size(); ++j) {
          if (events[j].category == Category::Note && events[j].key >= 0) {
            baseKey = events[j].key;
            break;
          }
        }
        if (baseKey < 0) continue;
        base = baseKey;
        accum = 0;
        haveNote = true;
        slideTick = e.tick;
      }
      const int semitones = static_cast<int>(static_cast<std::int8_t>(e.raw[1]));
      accum += semitones;
      const std::uint16_t tuning = options.ctProgramTuning[static_cast<std::size_t>(program)];
      const std::uint8_t scaleLow = static_cast<std::uint8_t>(tuning & 0xFF);
      const std::uint8_t scaleHigh = static_cast<std::uint8_t>(tuning >> 8);
      const int baseVirtual = base - kFf6DriverNoteOffset;
      const std::uint16_t p0 = ff6PitchTargetRoutine(baseVirtual, scaleLow, scaleHigh, 0, table);
      if (p0 == 0) continue;  // the routine can return 0 for a shift past the word; there is no origin then
      const std::uint16_t target =
          ff6PitchTargetRoutine(baseVirtual + accum, scaleLow, scaleHigh, 0, table);
      // The accumulator at the arm: the note's own pitch for the first slide, or the previous slide's
      // target for a slide with no note between them (the driver keeps accumulating; Lavos' `C8 84 F0`
      // starts from the measured 64151, the first slide's end).
      const std::uint16_t from =
          accum == semitones
              ? p0
              : ff6PitchTargetRoutine(baseVirtual + accum - semitones, scaleLow, scaleHigh, 0, table);
      // A ZERO FROM/TO IS THE ROUTINE'S "PAST THE WORD", NOT A PITCH (2026-10-27, the user's "the bends are
      // kinda glitching out by pitch wrapping"). `ff6PitchTargetRoutine` masks the virtual note to 8 bits and
      // shifts by (octave-4); a slide that drives the accumulator below note 0 (Quiet Beach's big negative
      // ramps) or above 255 returns 0. Pushing that as a driver target gives `snesDriverSlideSeries` a ratio
      // whose log is absurd, so the Player wrapped the register to an unrelated pitch -- the glitch. The
      // additive `0xA4` model (smooth, ratio-based, no wrap) is the right fallback for a position the driver's
      // own routine cannot express; only slides with a real origin AND target are annotated.
      if (target == 0 || from == 0) continue;
      // NOT CLAMPED AT 0x3FFF, ON PURPOSE. A corpus scan (`ff6_spc_dump --slides` over the 92 CT snapshots,
      // 441 annotated slides) found exactly two songs whose driver target crosses the 14-bit register:
      // `314 Last Battle` and `999 Voice of Lavos`, both p0 5056 -> 64256 on a 13-tick slide and back. That
      // 64,256 target is a MEASURED hardware value (docs/94 6C2: a Mesen trace shows the register cycling
      // ~4,500 cents p-p), and tests/ct_snes pins 64256/50432 as the measured targets; clamping them to
      // 0x3FFF "fixes" the wrap by contradicting the measurement. So the wrap stays for those two songs
      // until the user says which song/gesture glitches -- the report is recorded in docs/94 6K.
      sequence.driverPitchSlides.push_back(akseq::codec::akao::DriverPitchSlide{
          e.tick, static_cast<std::uint8_t>(t), e.raw[0], p0, from, target});
      ++annotated;
    }
  }
  return annotated;
}

}  // namespace akseq::codec::snes


