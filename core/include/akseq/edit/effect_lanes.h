// Akao Sequencer — effect lanes: what each effect is doing, over time, per track.
//
// The volume lane in §12.6 proved the shape: a list of BREAKPOINTS, drawn as straight segments, where the
// value is one the AUDIO actually uses. This generalises it to every effect the format has, so the piano
// roll can stack lanes rather than showing one.
//
// WHY BREAKPOINTS AND NOT A PER-FRAME CURVE. The player emits a fade as a run of instant values at roughly
// 15 ms spacing. Reproducing that spacing here would be a second implementation of the same arithmetic
// with nothing keeping the two together, and this project has paid for that once already (the slur rule,
// docs/11 §11.54). Two points and a straight line between them is the same curve, stated once.
//
// WHAT IS NOT HERE. Whether the effect is APPLIED is not this model's business and must not be assumed -
// the volume lane was drawn for a round before §12.4 found that a fade never reached a held note. A lane
// is honest only when the value it draws is a value the audio uses.
//
// TWO THINGS IN THIS FILE ARE **NOT** AKAO, and both say so where they are defined:
//   * per-note velocity (an AKAO note byte has no velocity field at all - VGMTrans hard-codes 127);
//   * nothing else. Panbrello IS in the format (0xBC/0xBD/0xBE) and is modelled here as what it is: a
//     modulator of the pan lane, not a lane of its own.

#ifndef AKSEQ_EDIT_EFFECT_LANES_H
#define AKSEQ_EDIT_EFFECT_LANES_H

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/hub/hub_score.h"
#include "akseq/edit/song_edit.h"  // Shift: a length-changing edit's byte moves

namespace akseq::edit {

using akseq::codec::akao::Sequence;

enum class EffectKind : std::uint8_t {
  Volume,         // 0xA3 / 0xA8 combined - the level the player multiplies
  Pan,            // 0xAA / 0xAB, 0 = left, 64 = centre, 127 = right
                  //
                  // THE PAN LFO IS PART OF THIS TAB, NOT A KIND OF ITS OWN. 0xBC PanLfo / 0xBD
                  // PanLfoDepth / 0xBE PanLfoOff modulate PAN, and the user's ruling (2026-10-20) is
                  // one Pan tab: "we can amalgamate it into the Pan tab and then just update the node
                  // to show Pan LFO". The pan lane is marked banded by those events and the Pan tab's
                  // typed nodes are PanLfoArm/PanLfoDepth/PanLfoOff, so the tab appears whenever the
                  // track sets a pan position OR uses the pan LFO (effectRack's Pan row merges the two).
                  //
                  // A NOTE ON THE NODE SINK: `EffectNodeSink::PanLfo` still exists in effect_nodes.h.
                  // It groups the three opcodes by the MODULATOR they write, which is what the pane and
                  // the export sentence need; it is not a tab.
  VibratoDepth,   // 0xB5 / 0xDD
  TremoloDepth,   // 0xB9 / 0xDE
  // THE SONG-LEVEL EFFECT IS A SWITCH, and this enum member is its canonical on/off slot. It carries TWO
  // different hardware objects, one per console family - the PlayStation SPU's REVERB unit and the Super
  // Famicom S-DSP's ECHO unit - and the NAME the UI shows follows the machine the session is playing
  // through (see EffectNameFamily below). What the tab draws is the PER-TRACK SEND: canonical 0xC2 (on) /
  // 0xC3 (off), which is the S-DSP's EON bit in this model's vocabulary and the FF7 driver's per-voice
  // reverb send. The user, 2026-10-19: "The Echo tab needs to be an ON/OFF (where anything before the first
  // EON/EOFF would be a faint off line like the other tabs). Reverb would also be an ON/OFF as far as I
  // understand since I don't believe the PS1 can change the send settings per channel." The 0xEA/0xEB depth
  // events therefore no longer draw a curve; they only make the rack say the track touches the effect.
  ReverbDepth,
  // THE SEQUENCE'S OWN ENVELOPE EDITS: 0xAD attack rate, 0xAE decay rate, 0xAF sustain level,
  // 0xB0 decay+sustain packed, 0xB1 sustain rate, 0xB2 release rate, 0xB3 reset to the articulation's
  // fields, and the three mode selectors 0xB7 attack / 0xBB sustain / 0xBF release. These are real
  // per-track commands - the Player applies them field by field to the sounding articulation (player.cpp
  // `case CueKind::Adsr`) - and the SNES input drivers' converters already emit them (FF6/CT v4's
  // per-program envelope; FF5 v3 $EB-$EF; FF4 v1 emits only `0xDD` and bakes it into ADSR field commands
  // from the GAIN release, with no ADSR command of its own), so a song that changes its envelope has
  // commands here and nothing in the rack used to say so.
  //
  // THE LANE IS A COMMAND RAIL, NOT A CURVE. The eight fields are independent registers with different
  // ranges (0..127 rates, 0..15 levels, 0..7 modes): joining an attack rate to a sustain level with a line
  // would draw an interpolation between two different parameters. So this lane draws its points as
  // discrete typed nodes at their operand heights (see isDiscreteEffect below) and the pane names the
  // field, its range and the command's byte. The ABSOLUTE envelope is deliberately not synthesised: it
  // is the articulation's fields, which live in the bank this view does not hold, overridden one field at
  // a time by these commands.
  Adsr,
  // THE EDITOR'S PER-NOTE VELOCITY EXTENSION, NOT AN AKAO FEATURE.
  //
  // There is no per-note velocity in AKAO: a note is one byte carrying a pitch class and a duration, and
  // the reference implementation hard-codes NOTE_VELOCITY = 127. The SPU shapes level with the
  // articulation's envelope plus the track's own volume (0xA3) and expression (0xA8). So a velocity here
  // is something THIS EDITOR adds, and it lives in a side table (NoteVelocities) rather than in a byte,
  // because there is no byte to put it in. It is drawn as a lane because it is per-note and over time.
  //
  // It does round-trip within this app's model, and it is applied to playback by rewriting the track's
  // expression events in a RENDER-ONLY copy of the sequence (expandVelocityForPlayback). It is
  // deliberately NOT written into the sequence, because the sequence is what gets exported to a PSF and a
  // PSF must not gain events the format did not have.
  Velocity,
  // 0xF2 ProgramChangeNoAttack / sample offset: start sample from loop point instead of attack.
  SampleOffset,
  // 0xCC SlurOn / 0xCD SlurOff: suppress key-on re-attack and retune sounding voice
  Slur,
  // 0xD0 LegatoOn / 0xD1 LegatoOff: suppress note truncation without removing re-attack
  Legato,
  // 0xA4 PitchSlide / pitch bend / portamento: relative semitone pitch glide
  PitchWheel,
  // 0xF8 AlternateVoiceOn / 0xF9 AlternateVoiceOff: note alternates channels
  Sustaining,
  // 0xF4 OverlayVoiceOn / 0xF5 OverlayVoiceOff / 0xF6 / 0xF7: Anxious Heart dual-sample crossfade
  Crossfade,
  // 0xC6 PitchModOn / 0xC7 PitchModOff: the SPU's PMON bits (1F801D90h/92h), one per VOICE and set for the
  // TRACK's voice. A PMON voice is pitch-modulated by the voice BELOW it, which is why the PLAYER can only
  // make it audible when a voice below is sounding - the rack's job is to show and switch the bit, not to
  // allocate the pair. A SWITCH: the format has an on and an off and nothing in between.
  //
  // The tab says "PMOD", the user's own shorthand for it (2026-10-19: "Pitch Modulation (you can call it
  // PMOD)"), because fifteen full effect names do not fit the tab strip and this one is an identifier in
  // the format's own vocabulary.
  PitchMod,
  // THE SUSTAIN PEDAL (model 0xFB SustainPedal; the FFX driver's per-track 0x3C; MIDI CC64 when that
  // import lands). A SWITCH like the echo/reverb one: the model carries the pedal as its own event, one
  // operand (1 = down, 0 = up), and this is its canonical tab in the effect rack. The tab exists for a
  // track that touches the pedal at all; its lane is the ON/OFF step shape and its left pane is the
  // switch page with the pedal's own explanation. Until 2026-10-24 the pedal was baked into note lengths
  // by the FFX import, so there was nothing to show here.
  Sustain,
  // 0xC4 NoiseOn / 0xC5 NoiseOff: the SPU's NON bits (1F801D94h/96h), one per VOICE, set for the TRACK's
  // voice. Also a SWITCH, but one whose pitch is not a per-voice field: 0xAC NoiseClock writes the
  // chip-WIDE generator rate (SPUCNT bits 8..13), so a track turning noise on without a clock gets the
  // power-on rate - 1.35 Hz - which reads as SILENCE. That is why 0xAC counts as "this track uses noise"
  // for the rack even though the switch lane itself carries only the on/off commands.
  //
  // Noise is rare in music and common in sound effects; the rack lists it for the same reason every other
  // effect is listed, so an imported or authored sound effect can show and toggle it.
  Noise,
  // ==========================================================================================
  // THE TRACKER FILTER (Impulse Tracker; docs/221)
  // ==========================================================================================
  //
  // IT's resonant low-pass is not an AKAO effect: it is driven by each module's own pattern commands -
  // `Z00`-`Z7F` (the active parametered macro, cutoff by default), `Z80`-`ZFF` (the 128 fixed macros,
  // resonance `Z80`-`Z8F` by default) and `SF0`-`SFF` (which parametered macro is active) - and by each
  // instrument's `IFC`/`IFR` initial cutoff/resonance plus its optional cutoff envelope. The importer
  // resolves those commands through the module's OWN embedded MIDI macro configuration (or IT's default
  // one) and carries the results as the model's `0xE1`/`0xE2` control events (see `akao_seq.h`):
  //
  //   Cutoff     = the filter's cutoff, 0 (lowest) .. 127 (open)
  //   Resonance  = the filter's resonance, 0 (none) .. 127 (full)
  //
  // TWO TABS, because they are two parameters a tracker edits separately. The IT writer reads the events
  // back and writes the module's macro configuration itself, so the values round-trip without a unit
  // conversion. These lanes appear only on a document that carries the commands; no other engine is
  // shown a filter it does not have.
  Cutoff,
  Resonance,
  // ==========================================================================================
  // THE CAPCOM SNES V3 FAMILY (Mega Man X 1/2/3; docs/237/238)
  // ==========================================================================================
  //
  // The Capcom driver's LFO is ONE command, `$1A type amount`: type 0 sets vibrato depth, 1
  // tremolo depth, 2 the SHARED RATE, 3 the reset-on-note flag. The depth types are the existing
  // Vibrato/Tremolo tabs; the rate has no AKAO equivalent and had no tab at all, so an SFX whose
  // LFO was only the rate command showed an event with nowhere to read it. This is that tab.
  // Its unit is the driver's own rate byte, 0..255 (`amount * 1000/16384` Hz in the projection).
  LfoRate,
  // `$0D PortamentoTime`: the driver's glide rate for slurred/legato notes, 0..255. AKAO carries a
  // pitch slide (`0xA4`) instead, so the Capcom time command had no tab of its own; the existing
  // PitchWheel tab carries the transpose/tuning commands, not the glide time.
  Portamento,
  Count
};

// Whether an effect is a two-state switch (On/Off) rather than a continuous curve.
[[nodiscard]] constexpr bool isSwitchEffect(EffectKind kind) noexcept {
  return kind == EffectKind::Slur || kind == EffectKind::Legato ||
         kind == EffectKind::SampleOffset || kind == EffectKind::Sustaining ||
         kind == EffectKind::PitchMod || kind == EffectKind::Noise ||
         kind == EffectKind::ReverbDepth || kind == EffectKind::Sustain;
}

// Whether a lane carries DISCRETE COMMANDS rather than one continuous parameter, so a line joining two
// points would be a lie about an interpolation between different fields. Only the ADSR rail is like this:
// its points are the eight independent envelope registers, and the view draws them as typed nodes with no
// connecting curve.
[[nodiscard]] constexpr bool isDiscreteEffect(EffectKind kind) noexcept {
  return kind == EffectKind::Adsr;
}

// THE VALUE RANGE OF A LANE. Most effects use the AKAO 0..127 cell; the Capcom V3 rate and
// portamento commands are full bytes (0..255) and the pitch page has its own signed-semitone
// layout, which the rack view handles separately. Keeping the range next to the kind means the
// lane, the editor write-back and the rack cannot disagree about what "full scale" is.
[[nodiscard]] constexpr int effectValueMax(EffectKind kind) noexcept {
  return (kind == EffectKind::LfoRate || kind == EffectKind::Portamento) ? 255 : 127;
}

// WHICH MACHINE'S VOCABULARY THE EFFECT NAMES ARE READ IN.
//
// One EffectKind covers two hardware effects that are not the same object:
//   * the PlayStation SPU has a REVERB unit: a combination/all-pass network configured by a per-song
//     preset (docs/31);
//   * the Super Famicom's S-DSP has an ECHO unit: a delay line with an 8-tap FIR and feedback
//     (core/chip/snes_echo.h).
// The rack, the Songs tab and every other surface that names the effect must say whichever one the
// SESSION is playing through. The user, 2026-10-19: "When the sequencer is in PSX mode, the effect name
// is 'Reverb'. When the sequencer is in SNES mode, the effect name is 'Echo'." The previous round had
// renamed the word unconditionally to "Echo", which read as a lie on every PlayStation song.
//
// The family is the RUNNING DRIVER's (`akaoVersionFamily`), not the song's origin: an FF7 song played
// through an ff4 output target is in SNES mode and its effect is an echo. Callers convert from
// `akseq::config::AkaoVersionFamily`.
enum class EffectNameFamily : std::uint8_t {
  PlayStation,   // PS1 SPU: the effect is a REVERB
  SuperFamicom   // S-DSP: the effect is an ECHO
};

// The effect's name, for a lane label. Never null. The single-argument form uses the PlayStation
// vocabulary, which is the model's own home format; a caller that knows the session's hardware must use
// the two-argument form so a SNES session says Echo and a PSX session says Reverb.
[[nodiscard]] const char* effectKindName(EffectKind kind, EffectNameFamily family);
[[nodiscard]] const char* effectKindName(EffectKind kind);

// ---------------------------------------------------------------------------
// WHICH DRIVER'S OPCODES A DOCUMENT'S BYTES ARE (the 2026-10-25 audit round)
// ---------------------------------------------------------------------------
//
// THE DEFECT THIS EXISTS FOR. `effectLanes()` used to read `Event::opcode` in the AKAO/FF7 vocabulary
// unconditionally. An N-SPC document (`Sequence::driver == SourceDriver::NinSnes`, docs/132 §4) stores the
// SNAPSHOT'S OWN status/vcmd bytes, so the walk read them as FF7 commands: N-SPC `$F4` tuning became
// FF7's `$F4` OverlayVoiceOn and the rack offered a "Crossfade" tab on an ActRaiser song, `$C8/$C9`
// (tie/rest) looked like FF7 loop markers, and the N-SPC volume commands matched no FF7 opcode, so the
// Volume tab was missing. The user's audit, 2026-10-25: "Why is the FF7 Akao effect 'Crossfade' being
// detected? it should not be. There are also a number of effect tabs being shown that shouldn't be
// there. Are the opcodes wrong?"
//
// THE FIX IS A DRIVER-AWARE DERIVATION, NOT A RENUMBERING. `effectLanes`/`effectRack` read
// `Sequence::driver` (which every consumer already has, on the document itself) and for NinSnes derive
// lanes from THAT dialect's own commands. Nothing about the AKAO/FF7 path changes.
//
// THE TWO N-SPC DIALECTS. The NinSnes family has two vcmd maps (docs/132 §2.3 Standard, §2.6 Earlier):
//   * Standard (ActRaiser 1/2): vcmds from `$E0`;
//   * Earlier (Super Mario World / All-Stars): vcmds from `$DA`, with the slots SHIFTED.
// The profile is not stored on `Sequence`; the landed events carry the decoder's per-dialect mnemonic
// (`ninspc_spc.cpp` sets "EchoOn"/"Volume"/"Pan"/... for the profile it detected), so the dialect is
// readable from the document's own bytes. `ninSpcDialectOf` does that read: it is the sanctioned
// detection the UI and the audit gate use, and it never invents a profile (a document with no
// discriminating command at all reports Standard, the base family, which is the only case where the
// answer cannot matter because there is no command to interpret).
enum class NinSpcDialect : std::uint8_t {
  Standard,  // ActRaiser 1/2: vcmd base $E0
  Earlier    // Super Mario World / All-Stars: vcmd base $DA, slots shifted
};

// The dialect of an N-SPC document. Meaningful only for `SourceDriver::NinSnes`; every other driver
// answers Standard and must not use it.
[[nodiscard]] NinSpcDialect ninSpcDialectOf(const Sequence& sequence) noexcept;

// ---------------------------------------------------------------------------
// THE NEVERLAND / LUFIA DIALECT (Lufia & the Fortress of Doom, Lufia II — docs/179)
// ---------------------------------------------------------------------------
//
// THE SAME DEFECT, A DIFFERENT MACHINE. A Lufia document is a `Sequence` with
// `driver == SourceDriver::LufiaSnes` whose `Event::opcode` is the Neverland SPC700 driver's OWN stream
// byte, not an AKAO opcode: every short note is stored as `0x80 | note`, so a short note whose note is
// $44 (0xC4) reads as FF7 `NoiseOn` and 0xC8/0xC9 short notes read as FF7 loop markers; the driver's
// volume/pan/detune/program commands $F1/$F2/$F6/$F7 land on FF7's OverlayVoiceOn /
// ProgramChangeNoAttack family, which is the "Crossfade" and "Sample Offset" tabs the user reported on a
// Neverland song. The decoder has already named each command (`Event::mnemonic` — "vol", "pan",
// "detune", "prog", "eon_on", "tempo", ...: lufia_spc.cpp), so the walk below is keyed on the mnemonic and
// the operands are the source bytes in `Event::raw`, exactly like the N-SPC walk above.
//
// THE VALUES ARE THE ONES THE BRIDGE HANDS THE PLAYER (`lufia_to_akao.cpp`, the dialect's only
// reinterpreter; docs/179 §5):
//   * volume — `$F1` (dur, vol) becomes model `0xA8` Expression carrying the operand. No `0xA3` Volume is
//     emitted, so the Player's track volume stays 127 and the lane's level IS the expression. Lufia 1's
//     driver OVERFLOWS its own `DIV $7F` on 0x7F (docs/179 §3.2), so the bridge clamps L1's 0x7F to
//     0x7E; the lane applies the same law.
//   * pan — `$F2` (dur, pan) becomes model `0xAA` Pan with the operand; 0x40 is the driver's centre.
//   * echo (the SNES family's Reverb-kind tab, labelled "Echo") — the PER-TRACK EON send. The bridge
//     emits model `0xC2`/`0xC3` from the captured EON bit at tick 0 (a track already routed) and from the
//     stream's own `$FF 03` (on) / `$FF 04` (off). The song-level EDL/EFB/FIR (`$FF 00/01/02`) are not
//     per-track and deliberately do NOT appear on this lane.
//   * pitch — `$F6` (dur, detune) is a RATIO, not a semitone delta: 0x80 = 1.0x, the law is
//     `1200*log2(det/128)` cents, measured on hardware (0x88 = +107 cents, 0x40 = -1200: docs/179 §3.2).
//     The bridge converts it to the model's absolute `0xC0` Transpose as WHOLE SEMITONES plus a
//     1/16-semitone fractional byte, and the Player reads exactly that pair (`case 0xC0`). THIS LANE'S
//     UNIT IS SEMITONES (the AKAO Pitch page's own ±12 st scale), rounded to the lane's integer cell;
//     the point's `rawValue` keeps the exact 1/16-semitone value the model carries. A PERCUSSION track
//     gets no lane: the bridge drops `$F6` for it.
//   * vibrato/tremolo — Lufia II's 64 Hz LFO (docs/179 §4.3). `$F0` (master LFO depth), `$FF 16`
//     (vibrato depth) and `$FF 15` (tremolo depth) are modelled as depth steps, 0..127; a depth of 0 is
//     the driver's own "off" (the bridge emits `0xB6` VibratoOff for an `$F0` of 0), never an invented
//     shape. The rates (`$FF 17/18`) are NOT drawn: the model has no rate lane.
//     BRIDGE STATUS, measured this round: `lufiaToAkao` converts `$F0` but writes its depth into
//     `0xB4`'s SHAPE operand (player.cpp reads 0xB4 raw[2] as shape and 0xB5 as depth) and drops
//     `$FF 15/16/17/18`. Those two bridge defects are reported to the Lead; the lane draws the depth the
//     DRIVER commands, which is what the tab is titled.
//   * ADSR — NOT OFFERED. Lufia 1 `$FF 0B..0E` (0x0D/0x0E are the driver's own ADSR2 bug that writes
//     ADSR1: docs/179 §3.3) and Lufia 2 `$FF 08..0B` exist in the stream, but `lufiaToAkao` converts NONE
//     of them. With no audio use there is no value a lane could honestly draw, so neither the ADSR tab
//     nor an ADSR lane is ever returned for this driver. (Confirmed by reading the bridge's `$FF` switch:
//     only 0x00..0x04 and 0x0D..0x0F are emitted.)
//
// THE TWO GAMES' COMMAND TABLES DIFFER — `$F0` is a delay in Lufia 1 and an LFO depth in Lufia 2, `$F4`
// is a NOP in L1 and the tempo in L2, and the `$FF` subop numbers move (docs/179 §5). One lane value
// depends on the version (L1's 0x7F clamp) and so does the rack row set: Lufia 1 has no LFO commands at
// all, so its rack lists only the four effects its driver can express. The version is read off the
// document the same way `ninSpcDialectOf` reads its dialect: the decoder has already named the commands
// per version, so the first mnemonic only one version defines settles it (`tempo`/`lfo_depth`/
// `trem_depth`/`vib_depth`/`adsr_sl`/`adsr_sr`/`write_07d3` are L2-only; `delay`/`adsr_sl_buggy`/
// `adsr_sr_buggy` are L1-only), and a stream with no discriminating command falls back to the decode's
// own header base in `Sequence::offset` ($2800 L1, $4400 L2 — docs/179 §2). No model field is added.
//
// WHAT IS NEVER OFFERED FOR A NEVERLAND DOCUMENT: Crossfade, SampleOffset, Slur, Legato, Sustaining,
// Sustain, Noise, Velocity, Adsr — and the AKAO Volume/ADSR event walks are not looked for at all. A raw
// byte equal to an FF7 opcode means nothing in this dialect; matching them is exactly the misreading the
// user reported. The Noise commands the Neverland driver does have (`$FF 11` non-on / `$FF 12/15`
// non-off) are deliberately not offered either: `lufiaToAkao` drops them, so the audio does not use
// them, and the user's report says these songs do not use noise.

// Defined at the foot of this header, beside the "this is not AKAO" note it deserves. Declared here
// because a lane function takes it and a caller must be able to pass null for "no velocity extension".
class NoteVelocities;

struct EffectPoint {
  std::int32_t tick = 0;
  // A fade contributes TWO points, at its start and at its end. The lane draws the line between them.
  int value = 0;
  // WHICH EVENT THIS POINT CAME FROM, so an edit can be written back to the one thing that produced it.
  //
  // A byte offset rather than an index, because the expansion in the player COPIES events and an index
  // into the copy is not an index into the sequence. The offset is what survives that, and it is what
  // the branch opcodes already use as an address.
  std::uint32_t offset = 0xFFFFFFFFu;
  // The value the point was read from, before any combining. For Volume this differs from `value`, which
  // is volume x expression; the editor needs the number that goes back into the operand.
  int rawValue = 0;
  // True for the first point of a fade - the one where the ramp begins.
  bool fadeStart = false;
  // True for the second point of a fade - the one at the far end - because editing THAT means editing
  // the fade's target rather than its length.
  bool fadeEnd = false;
  // TRUE WHEN A FADE WAS INTERRUPTED BEFORE IT LANDED (docs/93 section 4). The point is then a CUT, not a
  // destination: its tick is the interrupting event's tick, its value is the interpolated value the audio was
  // inside at that tick, and there is no operand of its own to edit. This is the lane-model half of the
  // volume lane's in-flight-fade rule, applied to the modulation lanes; without it a pan ramp or a depth
  // slide that a later event cancelled was still drawn landing late.
  bool cut = false;
  // True for a combined Volume point, whose two operands (0xA3 and 0xA8) both exist and must be written
  // back together.
  bool combined = false;
  int secondaryRaw = 0;
  // The SECOND event's offset and operand, for a combined point. A 0xA3 Volume and a 0xA8 Expression
  // arriving on the same tick are ONE point on the lane and TWO events in the sequence, and editing the
  // point means writing both back - otherwise the lane and the audio stop agreeing, which is the failure
  // this project keeps finding.
  std::uint32_t secondaryOffset = 0xFFFFFFFFu;
  // PANBRELLO. When a pan LFO is in force the pan lane stops being a single line and becomes a BAND:
  // `value` is the CENTRE the pan events set, and these two are the excursion's edges - the same 0..127
  // units, so the width of the wobble and its centre are both visible at once.
  //
  // Equal to `value` when no LFO is in force, so a caller that ignores them draws exactly the line it
  // drew before this existed. That is deliberate: the band is an ADDITION to the lane, not a replacement
  // for it.
  bool banded = false;
  int bandLow = 0;
  int bandHigh = 0;
};

struct EffectLane {
  EffectKind kind = EffectKind::Volume;
  std::vector<EffectPoint> points;
  // True when at least one point carries an LFO excursion. A lane whose band is empty everywhere is
  // drawn as a line, which is what "this track has no panbrello" should look like.
  bool banded = false;
};

// One lane per effect this track touches, in a stable order. A track that never uses an effect gets NO
// lane for it rather than an empty one - an empty lane would be drawn as a flat line and read as "this
// effect is off", which is a different statement from "this effect never appears".
//
// `velocities` is optional and is the ONLY source of the Velocity lane: null means "this front end has no
// velocity extension", and then no velocity lane is reported at all rather than one at a fictional 127.
//
// DRIVER-AWARE. For a `SourceDriver::NinSnes` document the lanes come from the SNAPSHOT DIALECT's own
// commands (see NinSpcDialect above), not from the FF7 vocabulary: Volume from `$E5/$E6` master and
// `$ED/$EE` per-track, Pan from `$E1/$E2` (Standard) or `$DB/$DC` (Earlier), Vibrato `$E3/$E4/$F0` /
// `$DE/$DF/$EA`, Tremolo `$EB/$EC` / `$E5/$E6`, Echo (the SNES family's Reverb page, labelled "Echo") from
// `$F5-$F8` / `$EF-$F2`, Pitch from `$F9` + `$F1-$F3` (Standard) or `$DD` + `$EB/$EC` (Earlier) with the
// standing transpose/tuning registers `$E9/$EA/$F4` / `$E4/$EE`. The FF7-only kinds (Crossfade,
// Sustaining, SampleOffset, Slur, Legato, Noise, Sustain) can never appear for such a document, and the
// Volume/ADSR/... AKAO events are not looked for.
//
// For a `SourceDriver::LufiaSnes` document the lanes come from the NEVERLAND driver's own commands (see
// the Lufia section above): Volume from `$F1`, Pan from `$F2`, Echo from the per-track EON send
// (`$FF 03`/`$FF 04` plus the captured tick-0 routing), Pitch from `$F6` detune, and — Lufia II only —
// Vibrato from `$F0`/`$FF 16` and Tremolo from `$FF 15`. Crossfade/SampleOffset/Slur/Legato/
// Sustaining/Sustain/Noise/Velocity/Adsr can never appear for it.
//
// Every other driver keeps the AKAO walk byte for byte.
[[nodiscard]] std::vector<EffectLane> effectLanes(const Sequence& sequence, std::uint8_t track,
                                                  const NoteVelocities* velocities = nullptr);

// THE HUB-DRIVEN HALF (2026-11-19, docs/194 §194.21): a document whose playback is a hub::HubScore (the GameCube
// JAI driver) has no AKAO-shaped effect stream, so its rack reads the hub lanes instead. The unit conversion to the
// rack's dials happens once in the implementation (levels 0..127, pan 64 = centre, the wheel in semitones).
[[nodiscard]] std::vector<EffectLane> hubEffectLanes(const akseq::hub::HubTrack& track);

// ---------------------------------------------------------------------------
// Per-note velocity - the editor's extension (see EffectKind::Velocity)
// ---------------------------------------------------------------------------

// The per-note velocities the user has set, for the whole song.
//
// KEYED BY (track, the note event's byte offset), for the same reason EffectPoint carries an offset: the
// key has to survive an edit that moves the events around, and an INDEX into `Track::events` does not.
//
// 127 is the default and is NOT stored: setting a note back to 127 removes its entry, so "the user set
// this to full" and "nobody touched this" are one state rather than two that can disagree. That matters
// for the lane's honesty - a lane full of stored 127s would claim twenty deliberate edits where there
// were none.
class NoteVelocities {
 public:
  static constexpr int kDefault = 127;
  static constexpr int kMin = 1;  // 0 is not "silent", it is a note that does not sound; deletion is how
                                  // a note is removed, so 1 is the floor of a velocity that plays.
  static constexpr int kMax = 127;

  // 127 when nothing was set for this note.
  [[nodiscard]] int get(std::uint8_t track, std::uint32_t noteOffset) const noexcept;
  // Clamped to [kMin, kMax]. A value of kDefault REMOVES the entry.
  void set(std::uint8_t track, std::uint32_t noteOffset, int velocity);
  // True when this track has at least one note whose velocity is not the default.
  [[nodiscard]] bool hasAny(std::uint8_t track) const noexcept;
  // Forget every velocity set on `track` - the Velocity tab's delete. The sequence was never touched, so
  // there are no byte shifts to report.
  void clearTrack(std::uint8_t track);
  // EVERY LENGTH-CHANGING EDIT MOVES NOTE BYTES, SO THE TABLE HAS TO MOVE WITH THEM.
  //
  // An entry is keyed by the note's byte offset, and `edit::shiftFrom()` moves every offset at or after
  // `at` by `delta` across the whole sequence. Without the same shift here, every velocity entry after an
  // insert or delete is silently reattached to a different note (or to none), and the Velocity lane and the
  // audio disagree with what the user set. `delta > 0` inserts bytes at `at`; `delta < 0` deletes the range
  // `[at, at - delta)`, and an entry inside it belongs to the removed event and is dropped with it.
  void applyShift(std::uint32_t at, int delta);
  // The same for the list of shifts an edit reports (see `Shift` in song_edit.h). Applied IN ORDER: each
  // shift's `at` is an offset in the sequence as it stood when that shift was produced.
  void applyShifts(std::span<const Shift> shifts);
  [[nodiscard]] std::size_t size() const noexcept { return entries_.size(); }
  [[nodiscard]] bool empty() const noexcept { return entries_.empty(); }
  void clear() noexcept { entries_.clear(); }
  // A DETERMINISTIC FINGERPRINT OF EVERY STORED ENTRY, for the session hub carrier's change signature: a
  // velocity drag changes a value without changing the entry count, so a count alone would leave the hub
  // describing the pre-edit accents. FNV-1a over (track, offset, velocity) in the table's sorted order.
  [[nodiscard]] std::uint64_t contentHash() const noexcept;

 private:
  struct Entry {
    std::uint8_t track = 0;
    std::uint32_t offset = 0;
    std::uint8_t velocity = 0;
  };
  // Sorted by (track, offset). A vector rather than a map: the counts here are in the tens, and a sorted
  // vector is both the cache-friendlier and the more deterministic of the two.
  std::vector<Entry> entries_;
};

// A copy of `sequence` that the RENDERER can play with the velocities applied.
//
// HOW, AND WHY THIS WAY. The SPU has no per-note velocity, and the Player's only per-note hook is the
// track's gain, which is latched when a note starts and updated by every later Volume/Expression cue. So
// the velocity is applied by APPENDING, at every note's tick, the 0xA3 Volume and 0xA8 Expression that
// the note's own level and the user's velocity compose to:
//
//     gain = songVolume/127 x (songExpression x velocity / 127)/127
//
// BOTH OPERANDS, not just the expression: an appended 0xA8 alone is multiplied by the volume the Player's
// walk is in at that point, and because appended events are walked AFTER every original one, that is the
// volume at the END of the track. A song that fades to silence - which is how all 90 FF7 tracks end -
// would render every velocity-edited note silent.
//
// EVERY NOTE OF A TRACK THAT HAS ANY VELOCITY GETS THE PAIR, at velocity 127 where the user set none.
// Emitting it only for the edited notes would leave the notes after each edit inheriting the previous
// note's level.
//
// APPENDED, not inserted: an insertion moves every byte offset after it, and loop points and branch
// targets are byte offsets that the edit primitives do not maintain (see docs/11). Appending leaves every
// existing offset where it was. The Player sorts its cues by frame, so an appended event at an earlier
// tick still lands in the right place in time, and within a frame NoteOn is applied before Volume - which
// is exactly the order this needs, because the Volume cue is what updates the sounding voice.
//
// THE OFFSETS OF THE APPENDED EVENTS ARE SYNTHETIC (>= 0x00100000) and collide with nothing, because the
// only offsets anything looks up are loop points and branch targets, which are inside the sequence.
//
// THIS SEQUENCE IS FOR PLAYBACK ONLY. It is not encodable and must never be exported: the appended events
// are the editor's, not AKAO's. A track with no non-default velocity is copied through UNCHANGED, event for
// event, so a song nobody has touched renders exactly as it did before.
[[nodiscard]] Sequence expandVelocityForPlayback(const Sequence& sequence,
                                                 const NoteVelocities& velocities);

// ---------------------------------------------------------------------------
// The effect rack
// ---------------------------------------------------------------------------

// One row of the transport's effect rack: what the effect is, whether this track touches it at all, and
// whether it is still switched on at the END of the track.
//
// "on" is read from the events - 0xB4/0xB5 arm vibrato and 0xB6 switches it off, 0xC2/0xC3 do the same
// for reverb, 0xBC/0xBD arm the pan LFO and 0xBE switches it off - so a rack row and the audio cannot
// disagree about which effects are running.
struct EffectRackEntry {
  EffectKind kind = EffectKind::Volume;
  bool inUse = false;  // the track uses this effect at all
  bool on = false;     // and it is still in force at the end of the track
};

// The rows a rack should draw for `track`, in a fixed order. One row per EFFECT, always - a rack that
// only listed the effects already in use could not be used to add one.
//
// DRIVER-AWARE, like effectLanes: an N-SPC document gets the SIX effects its dialect can express -
// Volume, Pan, Vibrato, Tremolo, ReverbDepth (shown as "Echo" on the SNES family) and PitchWheel - and
// never the FF7-only rows (Crossfade, Sustaining, SampleOffset, Slur, Legato, Noise, Sustain), because a
// row for a command the source cannot carry is a tab that cannot be true.
//
// A NEVERLAND/Lufia document gets the effects ITS driver can express, which depends on the game: Lufia 1's
// four (Volume, Pan, Echo, PitchWheel) and Lufia II's six (the same four plus Vibrato and Tremolo). There is
// no ADSR row for either: its commands exist in the stream but the playback bridge drops them, and a tab
// whose value the audio never uses is the fiction this file exists to prevent. Every other driver keeps
// the AKAO rows byte for byte.
// WHICH DRIVERS CAN CARRY THE TRACKER FILTER (2026-11-28). This file's own rule is that a row a source cannot
// express is "a tab that cannot be true", and the user's ruling was: "I don't think any other music systems that
// we support use cutoff or resonance so they should probably be truncated. ... The PS2 drivers might support it."
// MEASURED: the PS2 SPU2 has no per-voice filter - this build's SPU2 model has no filter stage and the hardware
// register set has none either - so the two capable families are Impulse Tracker (Zxx / IFC-IFR) and Conker's N64
// compact-sequence driver (CC33/CC34, emitted as `0xE1`/`0xE2`). Everything else TRUNCATES the two rows: no tab,
// nothing offered in the add-effect dialog, and no event for a target writer to emit by accident.
enum class FilterCapability : std::uint8_t {
  Unsupported = 0,      // the default: a caller that forgets must NOT advertise a filter
  Tracker = 1,          // Impulse Tracker: `Zxx` cutoff, the resonance macro, IFC/IFR
  N64CompactSequence = 2,  // Conker's naudio driver: CC34 cutoff (key-tracked), CC33 amount
};
[[nodiscard]] const char* filterCapabilityName(FilterCapability capability) noexcept;
[[nodiscard]] std::vector<EffectRackEntry> effectRack(const Sequence& sequence, std::uint8_t track,
                                                      const NoteVelocities* velocities = nullptr,
                                                      FilterCapability filterCapability =
                                                          FilterCapability::Unsupported);
// The same rows from a hub score (see hubEffectLanes above; docs/194 §194.21).
[[nodiscard]] std::vector<EffectRackEntry> hubEffectRack(const akseq::hub::HubTrack& track);

// The control events that switch an effect ON or OFF, with the operands to write, so the rack does not
// carry a second copy of the opcode table. `count` is 0 for an event with no operands (0xC3 ReverbOff).
//
// An effect this format cannot switch on or off with a single- or two-operand control event yields an
// EMPTY list rather than a guess: 0xB4 Vibrato and 0xB8 Tremolo carry THREE operands (delay, rate,
// shape), and inserting them is a different job from writing one byte.
struct EffectEvent {
  std::uint8_t opcode = 0;
  std::uint8_t operands[3] = {0, 0, 0};
  std::uint8_t count = 0;
  const char* mnemonic = "Control";
};

// The articulation a track has in force at `tick`: the operand of the LAST 0xA1/0xF2 at or before it
// (0xF4 OverlayVoiceOn's primary program counts too), or 0 when nothing precedes it - which is the
// program the Player itself starts a track on.
//
// THIS EXISTS BECAUSE ONE "EFFECT" IS EXPRESSED AS A PROGRAM CHANGE. 0xF2 ProgramChangeNoAttack takes
// the articulation as its operand, so a rack that inserted it with a literal 0 would not be "start at
// the loop point": it would be "switch this track to articulation 0", a different edit with an audible
// result. Whatever writes 0xF2 has to say WHICH program it is re-asserting, and this is that answer.
[[nodiscard]] std::uint8_t programInForce(const Sequence& sequence, std::uint8_t track, std::int32_t tick);

// `program` is read ONLY by EffectKind::SampleOffset, whose on/off events (0xF2 / 0xA1) carry the
// articulation; every other effect's operands are fixed values. It is an `int` with a NEGATIVE default
// so that "the caller did not say" is a different state from "the caller said articulation 0": a caller
// that has not looked up the program in force gets an EMPTY list rather than a 0xF2 that would silently
// switch the track to articulation 0. Pass `programInForce` above.
[[nodiscard]] std::vector<EffectEvent> effectOnEvents(EffectKind kind, int program = -1);
[[nodiscard]] std::vector<EffectEvent> effectOffEvents(EffectKind kind, int program = -1);

// ---------------------------------------------------------------------------
// THE RACK'S THREE PATHS MUST SPEAK ONE VOCABULARY (the 2026-11-06 note-tools audit)
// ---------------------------------------------------------------------------
//
// THE DEFECT THESE FUNCTIONS EXIST FOR. The rack's "+ Add Effect" (`ui/shell.cpp`), the per-effect page's
// insert gesture (`ui/effect_rack_view.cpp`) and the tab delete (`ui/shell.cpp` again) each carried its OWN
// opcode table. Two of the three did not speak AKAO VERSION_1_0 at all: the add path wrote 0xE0 for Volume
// (a byte the decoder does not implement, so the exported stream desyncs), 0xC2 for Slur (0xC2 IS ReverbOn),
// 0xC4 for Legato (NoiseOn), 0xBE for Sustaining (PanLfoOff) and 0xDD for the ADSR attack rate
// (VibratoDepthFade); the delete path removed other effects' events. The user's two reports are that exact
// split: "when I delete an effects tab, it doesn't actually go away", and "if I create a tab or a reverb
// effect is turned on, it sometimes doesn't actually apply the effect to that channel."
//
// The table that was always right is `effectOnEvents`/`effectOffEvents` above, built for the switch pages.
// These three functions are the rest of that table, so a fix in one place reaches every path.

// The events that make an effect EXIST on a track - what "+ Add Effect", the quick-add tiles and the
// switch pages' insert gesture write.
//
// `program` is read only by the events that carry an articulation (SampleOffset's 0xF2 and Crossfade's
// 0xF4); a caller that has not looked the program up passes the default -1 and gets the empty-list refusal
// for those two, exactly as `effectOnEvents` does.
//
// WHAT IS DELIBERATELY EMPTY:
//   * Adsr - the eight envelope fields are independent absolute values; there is no "switch the envelope
//     on" command, and inventing a whole envelope here would be a musical choice this layer must not make;
//   * Velocity - the editor's own side table, not an event;
//   * Sustain - the model's 0xFB pedal event is NOT an AKAO VERSION_1_0 byte (the decoder keeps 0xFB
//     unimplemented), so it is returned here for the model's completeness but a caller writing to an AKAO
//     document must test `opcodeInfo().known` and refuse it.
[[nodiscard]] std::vector<EffectEvent> effectInsertEvents(EffectKind kind, int program = -1);

// The ONE event a continuous effect's lane carries at a point, for the value a click or a drag resolves to.
// `value` is the lane's own unit (0..127 for Volume/Pan/VibratoDepth/TremoloDepth; signed semitones for
// PitchWheel, whose 0xA4 event also carries the slide length in ticks). Returns false and leaves `*out`
// alone for a kind with no single-value event - the switch effects, Adsr and Velocity.
[[nodiscard]] bool effectValueEvent(EffectKind kind, int value, int slideTicks, EffectEvent* out);

// The byte offsets of the events that make `kind` "in use" on `track`, by the SAME rules `effectRack()`
// reports `inUse` with. Deleting an effect tab must remove exactly these: the old shell table matched other
// effects' opcodes for six of the sixteen kinds (0xC2/0xC3 for Slur is Reverb), so the tab either stayed
// after the delete or a different effect was silently removed.
//
// EMPTY FOR AN N-SPC OR NEVERLAND DOCUMENT. `SourceDriver::NinSnes` documents carry the SNAPSHOT driver's
// own bytes, not AKAO's, so AKAO opcode numbers do not mean the same thing in them; the rack's N-SPC rows
// are derived from that dialect. `SourceDriver::LufiaSnes` documents are the same class for the Neverland
// driver — a Lufia short note IS a byte like 0xC4 (FF7 NoiseOn) and its `$F2` pan is FF7's
// ProgramChangeNoAttack — so matching AKAO opcodes against them would delete another command or nothing.
// A caller must refuse the delete for such a document rather than remove bytes that happen to collide -
// and must say why rather than appear to do nothing.
[[nodiscard]] // Whether an opcode belongs to the model events a given effect tab is made of. One predicate for both the tab
// in-use derivation and the delete path, so a tab cannot name one command family and delete another.
[[nodiscard]] bool effectOpcodeMatches(EffectKind kind, std::uint8_t opcode) noexcept;
std::vector<std::uint32_t> effectEventOffsets(const Sequence& sequence, std::uint8_t track,
                                                            EffectKind kind);

}  // namespace akseq::edit

#endif  // AKSEQ_EDIT_EFFECT_LANES_H
