// Akao Sequencer — AKAO sequence decoder (Square PS1 sound driver, VERSION_1_0 / Final Fantasy 7).
//
// Reconstructed from VGMTrans `Akao/AkaoSeq.cpp` (zlib licence) and verified against the FF7
// fixture set. The byte -> event table and every operand width live in `akao_seq.cpp`, each
// carryng a citation. See docs/02-formats-psf-akao.md sections 2.12, 2.13 and 2.16.
//
// The decoder is a *tracing* disassembler. Correctness is checked by termination: a correct
// walk ends exactly at EVENT_END, or returns to an already-decoded address (which is what a
// song's infinite loop looks like). Anything else means an operand width is wrong. Desync is
// the detector (dossier 2.15).

#pragma once

#include "akseq/base/error.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::akao {

using base::Code;
using base::codeName;
using base::Error;

template <class T>
using Result = base::Result<T>;

// --- VERSION_1_0 layout constants (FF7) ------------------------------------
inline constexpr std::uint32_t kHeaderSize = 0x14;   // sig + ID + size + reverb + timestamp + bits
inline constexpr std::uint32_t kTrackBitsOffset = 0x10;
inline constexpr std::uint32_t kTrackPointerTable = 0x14;
inline constexpr std::uint32_t kMaxTrackBits = 0xFFFFFF;  // only 24 bits are meaningful
inline constexpr std::int32_t kPpqn = 48;                 // VGMTrans: setPPQN(0x30)
inline constexpr std::size_t kTrackPointerSize = 2;
inline constexpr int kMaxTracks = 24;
// THE MODEL'S TRACK CEILING, WHICH IS NOT THE V1_0 FORMAT'S. VERSION_1_0 (FF7) carries a 24-bit track
// mask and its driver sounds one channel per track, so `kMaxTracks` above is that format's real limit.
// VERSION_3_x (FF8/FF9) carries a 32-bit mask and a DYNAMIC allocator — a track does not own a voice, so
// the music may be written in up to 32 parts over the same 24 hardware voices (docs/78 §78.3.1,
// docs/82 §82.3.1: 14 of 84 FF8 and 14 of 108 FF9 documents exceed 24 tracks).
//
// The model therefore has to carry the larger number, and the player/encoders decide what each output
// driver can do with it: the dynamic allocator runs all 32 tracks over 24 voices, while a OneToOne
// session (FF7) clamps to 24 exactly as before. Keeping one 24 constant would have made "keep the
// tracks" impossible for the very driver whose format defines 32.
//
// 2026-10-21 (plan 122 / docs 123): 32 -> 64. The PS2/FFX input family reaches 37 tracks (Other World)
// and the user set the model ceiling at 64. AKAO FORMAT masks keep their own widths (24-bit V1_0,
// 32-bit V3_x) — those are format constraints, not model constraints; `Sequence::trackBits` widened to
// uint64_t with it. Every shift by track index must now be 1ull.
inline constexpr int kMaxModelTracks = 64;
// THE V3.x (FF8/FF9) WRITER'S TRACK CAP: its track mask is one u32 (docs/62 Section 3). This is the
// ceiling "keep everything the DYNAMIC target can take" means in shell/import options (docs/86) —
// distinct from kMaxModelTracks above, which the model can now exceed for sources whose export
// downsizes with a ledger (PS2/FFX, plan 122) or which have no >32-track writer at all.
inline constexpr int kV3MaxTracks = 32;
inline constexpr std::size_t kMaxEventsPerTrack = 200000;

enum class Category : std::uint8_t {
  Note,
  Tie,
  Rest,
  Control,   // parameter change: volume, pan, ADSR, LFO, reverb, ...
  Loop,      // loop start / until / again / branch / break
  Jump,      // unconditional or conditional branch
  End,       // EVENT_END, terminates the track
  Tempo,
  Meter,     // time signature / measure marker
  Unknown,   // recognised as an opcode, meaning not established
};

// ---- THE SUSTAIN PEDAL AS A MODEL EVENT (FFX / MIDI) ---------------------------------------------
//
// AKAO VERSION_1_0 has no sustain-pedal opcode, but two of this program's source formats do: the FFX
// driver's per-track `0x3C` (measured: 524 pedal sites over the 92-song corpus, a note-off while the
// pedal is down releases at the pedal-up tick, re-strikes key a second voice and all held voices
// release together) and MIDI's control change 64 - which the future MIDI import will map here.
//
// The MODEL therefore carries the pedal as its own control event: model opcode 0xFB (an AKAO byte the
// format does not define - the decoder keeps 0xFB VGMTrans-unimplemented, so a real AKAO file with 0xFB
// still errors; only the MODEL and its importers use the byte; 0xE0 is avoided because the shell's
// add-effect list already writes that byte for its Volume insert), operand 1 = down / 0 = up,
// Category::Control, mnemonic "SustainPedal". It is NOT an AKAO opcode: a byte 0x3C in an AKAO file is
// a note, so an AKAO encoder must drop this event by name rather than write it (the FFX writer, which
// can encode it, maps it back to the driver's own 0x3C).
//
// Playback honours it in `play::Player` (`PlayerOptions::sustainEnabled`, default true): a note-off
// that lands while the pedal is down is moved to the pedal-up tick when the cues are built, which is
// the same timing the import used to bake into note durations - now a per-song switch instead.
inline constexpr std::uint8_t kSustainPedalOpcode = 0xFB;

// ---- THE TRACKER FILTER AS MODEL EVENTS (Impulse Tracker; docs/221) -------------------------------
//
// AKAO has no per-voice filter, but an imported Impulse Tracker module does: IT's resonant low-pass is
// driven by the pattern's Zxx / SFx commands (cutoff, resonance, reset) and by each instrument's IFC/IFR
// defaults and cutoff envelope. The model therefore carries the two per-track COMMANDS as its own
// control events, exactly as the sustain pedal above:
//
//   * `kFilterCutoffOpcode` = 0xE1, operand = cutoff 0..127, mnemonic "FilterCutoff";
//   * `kFilterResonanceOpcode` = 0xE2, operand = resonance 0..127, mnemonic "FilterResonance".
//
// 0xE1/0xE2 are VGMTrans-unimplemented bytes in VERSION_1_0 (the decoder gives them Category::Unknown and
// no operand); 0xE0 is deliberately not used (the shell's old add-effect table wrote it for Volume), and
// 0xFB is the pedal. Only the MODEL and the IT importer/writer use these bytes: an AKAO encoder must drop
// them by name rather than write them, because a real AKAO file's 0xE1 is not a filter command.
//
// THE VALUES ARE THE TRACKER'S OWN, because that is what the effect rack edits and what the writer
// needs: cutoff 0 (lowest) .. 127 (open), resonance 0 (none) .. 127 (full). The IT writer maps them to
// `Zxx` (cutoff) and `Z(0x80+resonance)` (resonance) under a MIDI macro configuration it writes into
// the module, so the numbers round-trip without a unit conversion.
inline constexpr std::uint8_t kFilterCutoffOpcode = 0xE1;
inline constexpr std::uint8_t kFilterResonanceOpcode = 0xE2;
// Model-only tracker arpeggio command (IT Jxy). Operand byte packs (x << 4) | y semitones; 0x00 = off.
inline constexpr std::uint8_t kArpeggioOpcode = 0xE3;


// THE SOURCE TARGET'S PITCH-MODULATION ENVELOPE, ON THE EVENT THAT ARMED IT.
//
// The AKAO vocabulary has vibrato opcodes (0xB4/0xB5/0xB6) and this model has always been able to
// carry them — but an event list is the AKAO side, and the sources this project also reads (NES FF2's
// `$F6` and FF3's `$F5-$F7`) select vibrato from their OWN tables, indexed or address-addressed. The
// arm event is the only place in the model where that selection is visible, so the decoded shape
// travels with it.
//
// THE FIELDS ARE DELIBERATELY SOURCE-NEUTRAL. They say what the shape DOES (how long the note sits
// before the LFO starts, how many of the source's own pitch units the two extremes differ by, and
// whether the two extremes are the whole shape), not what the source's unit was: NES's unit is one
// 2A03 period count, and the model → AKAO codec is what turns that into AKAO's relative-cents depth.
// A model→Akao codec is the only consumer, so keeping the unit out of here costs nothing and stops
// `akao_seq.h` — which every file in the project includes — from depending on the NES codec.
struct VibratoShape {
  // How long the source holds the note's own pitch before the shape first moves, in MASTER TICKS.
  // The hub owns the conversion (its `nesFrameTicks` is the frame law) because a frame is a
  // tempo-dependent number of ticks and the hub is where the tempo is known. 0 = starts at once.
  std::int32_t delayTicks = 0;
  // The swing in the source's own pitch units: the largest offset after the delay, as a magnitude.
  int amplitude = 0;
  // How many DISTINCT offsets the shape visits after the delay. 1 is a slide, 2 is a two-level
  // square — which is what every NES vibrato is — and more is one of FF3's stepped figures, which
  // AKAO's symmetric bipolar LFO can only approximate. The codec tallies which it got.
  int levels = 0;
  // THE SHAPE'S OWN RATE, and it has to be carried rather than derived: the target's rate operand is
  // a divisor on a fixed base, so a conversion has to know the frequency it is trying to hit. The
  // source knows it exactly — an NES pitch envelope's period in frames IS its rate — and anything
  // downstream could only guess it back.
  double rateHz = 0.0;
  // False when the source's shape is a one-shot (a pitch slide that runs out), so a consumer knows
  // not to arm a looping LFO for it.
  bool loops = false;
};

struct Event {
  std::uint32_t offset = 0;        // index within the sequence
  std::uint8_t opcode = 0;
  std::uint8_t operandBytes = 0;

  // The operand bytes exactly as stored. This is the ground truth: several opcodes pack two or
  // three independent fields rather than one value, so interpretation belongs to the consumer
  // (see the per-opcode description in psfinfo, and the score layer later).
  std::array<std::uint8_t, 3> raw{};

  Category category = Category::Unknown;
  const char* mnemonic = "?";
  std::int32_t tick = 0;           // tick at which the event occurs
  std::int32_t deltaTime = 0;      // for notes/ties/rests
  std::int32_t duration = 0;       // note or tie length in ticks
  std::int32_t key = -1;           // absolute key for notes, -1 otherwise
  // THE NOTE'S VELOCITY, when the source states one. 0 means "the source stated none", which is NOT "silent": a
  // writer with no velocity table of its own (an IT export of a realized hub, AGENTS.md section 16) must then keep
  // the instrument's default instead of inventing a level. 1..127 otherwise (docs/233 §233.15).
  std::int32_t velocity = 0;
  std::int32_t operand = 0;        // convenience: first operand, or the little-endian pair
  std::int32_t signedOperand = 0;  // convenience: same, interpreted as signed
  std::uint32_t target = 0;        // destination index for branches
  // Set on an imported source's vibrato arm event (see `VibratoShape`); `hasVibrato` is false for
  // every AKAO event, so existing paths are untouched.
  VibratoShape vibrato{};
  bool hasVibrato = false;
  // IT instrument initial filter defaults (`IFC`/`IFR` bit 7 set), carried on the imported Note event
  // (-1 when unset so the channel's running filter state stays untouched). Kept on the Note event rather
  // than emitted as synthetic 0xE1/0xE2 so pattern `Zxx` columns remain untouched on `.it` export.
  std::int8_t initialFilterCutoff = -1;
  std::int8_t initialFilterResonance = -1;
};
// Whether an event is the model's sustain-pedal event.
[[nodiscard]] inline bool isSustainPedalEvent(const Event& event) noexcept {
  return event.opcode == kSustainPedalOpcode && event.category == Category::Control;
}
// Whether an event is one of the model's tracker-filter commands (`isFilterEvent`). DECLARED HERE, after
// `Event`, because the two constants above sit with the other opcode constants and a helper cannot take an
// (Event&) before the type exists.
[[nodiscard]] inline bool isFilterEvent(const Event& event) noexcept {
  return event.category == Category::Control &&
         (event.opcode == kFilterCutoffOpcode || event.opcode == kFilterResonanceOpcode);
}


// How deep counted `0xC8`..`0xC9` loops nest. The reference implementation keeps a fixed four-layer
// stack, and the player's unroller honours the same limit, so a fifth nested LoopStart is read as a
// plain event rather than opening a loop the hardware's own driver could not have represented. Named
// here because three separate walks depend on it: the player's unroller, `edit::loopRegions`, and the
// SVG/notation views. It was a bare `4` in each of them.
inline constexpr int kLoopStackDepth = 4;

// WHAT KIND OF VOICE A TRACK IS (docs/40 §3 item 1). A MELODIC track's notes carry pitch. A
// PERCUSSION track's notes are events: what they sound is the articulation's business (or, for
// FF3's kick, the synthesis model's), and their `key` is not a pitch. AKAO's own sources never need
// this — FF7's percussion is ordinary notes on percussion programs — but the FF3 kick is a voice
// whose sound has no sample pointer at all, so the distinction has to be sayable.
enum class VoiceKind : std::uint8_t {
  Melodic = 0,
  Percussion = 1,
};

struct Track {
  std::uint32_t offset = 0;        // index within the sequence
  std::vector<Event> events;
  std::int32_t endTick = 0;
  bool reachedEnd = false;         // terminated at EVENT_END
  bool loops = false;              // has a counted loop (0xC9 LoopUntil)
  // Melodic by default, so every existing path is unchanged.
  VoiceKind voiceKind = VoiceKind::Melodic;
  // Both are BYTE offsets within the sequence, not ticks - a distinction the player got wrong once
  // already, and one that silently produces a nonsense loop point rather than an error. Map them
  // through the event list to get ticks.
  std::uint32_t loopPoint = 0;     // the 0xC8 LoopStart the loop returns to
  std::uint32_t loopEnd = 0;       // the 0xC9 LoopUntil that closes it
  std::size_t notesBeforeOctave = 0;  // notes emitted before any OCTAVE event
};

// WHICH DRIVER'S OPCODES THE EVENTS CARRY. An AKAO sequence's `Event::opcode` is the AKAO opcode
// byte, and every consumer of this model may switch on it. A sequence imported from a DIFFERENT
// music system cannot do that: docs/40's first hub commitment is that a non-AKAO source lands in
// this model "never directly into target-driver opcodes", so an imported NES event's `opcode` is
// its SOURCE byte (the D8 source blob) and its `category` is the canonical classification. This
// field is what makes that distinction checkable instead of a convention in a comment — and it is
// exactly the kind of small, gated model extension docs/40 §3 says to land when an import needs it.
enum class SourceDriver : std::uint8_t {
  Akao = 0,  // an AKAO file: `opcode` is an AKAO opcode and `toText`/the encoder understand it
  Nes = 1,   // Final Fantasy 1/2/3 on the NES: `opcode` is the 2A03 stream byte (docs/36-38)
  // NINTENDO SPC700 "N-SPC" (docs/132, 2026-10-22): Super Mario World's Earlier generation and
  // Quintet's ActRaiser / ActRaiser 2. Same contract as Nes: `opcode` is the snapshot's OWN
  // status/vcmd byte and `category` is the canonical classification — the user's ruling is that
  // an N-SPC import is NOT mapped to FF7; its own output writer and the playback bridge
  // (`ninspc_to_akao.h`) are the only reinterpretations.
  NinSnes = 2,
  // SQUARE'S SPC700 "SUZUKI" DRIVER (docs/134, 2026-10-23): Seiken Densetsu 3 and Super Mario
  // RPG. Same contract as NinSnes: `Event::opcode` is the snapshot's OWN status byte and
  // `category` is the canonical classification; the playback bridge (`suzuki_to_akao.h`) is the
  // only reinterpretation.
  SuzukiSnes = 3,
  // NEVERLAND SNES DRIVER (docs/179, 2026-11-12): Lufia & the Fortress of Doom (SFC) and
  // Lufia II: Rise of the Sinistrals (S2C). Same contract: `Event::opcode` is the snapshot's
  // own status byte and `category` is the canonical classification; `lufiaToAkao` is the
  // playback bridge.
  LufiaSnes = 4,
  // CAPCOM SNES "V3" — MEGA MAN X2 (docs/237, 2026-12-07). Same contract: `Event::opcode` is
  // the sequence's own byte (notes `$20-$FF`, commands `$00-$1F`) and `category` is the
  // canonical classification; `mmx2ToAkao` is the playback bridge. A note event's
  // `raw = {durationRate, slurred}` carries the gate law's two inputs (gate = len*rate >> 8,
  // slurred = full length); transpose/octave are already baked into `key`.
  CapcomSnes = 5,
  // KONAMI SNES V1-V6 — Contra III (V1), Madara 2 (V2), Pop'n Twinbee (V3), Ganbare Goemon 2-4
  // (V4-V5), Castlevania: Dracula X / Animaniacs (V6). See docs/252-konami-snes-driver.md §252.4.
  // `Event::raw` on notes carries {durationRate, slurred, isTie, velocity7, isPercussion}.
  KonamiSnes = 6,
  // SNESMOD -- Impulse Tracker modules converted to a Super Famicom SPC700 program.  `Event::opcode`
  // is the module's own command byte (IT effect letter/number); categories and mnemonics classify the
  // decoded event for the hub and the playback bridge.
  SnesMod = 7,
};

struct SequenceMarker {
  std::int32_t tick = 0;
  std::string name;
  std::string description;
};

// A SOURCE DRIVER'S OWN PITCH-SLIDE TRAJECTORY, in the driver's PITCH-REGISTER units.
//
// Some drivers do not glide by a semitone ratio: they compute a target through their own note table (with
// per-program tuning and a 16-BIT SHIFT THAT WRAPS) and then advance a register-space accumulator toward it
// one command tick at a time. The AKAO SNES V4 `$C8` command is one of them (measured: docs/94 section 6C2;
// the routine is `ff6PitchTargetRoutine` in the codec). A converted `0xA4` slide carries only
// `(length, signed semitones)`, which cannot express a target that wrapped — `P0*2^(78/12)` is ~457k where
// the driver's target is 64,256 — so the decoder records the driver's own trajectory here and the Player
// plays THAT. The table is empty for every other kind of source.
//
// `base`/`from`/`to` are all in the driver's 16-bit pitch position: `base` is the note's own pitch (the
// origin the model's slide offset is relative to), `from` the accumulator when the slide is armed and `to`
// the target the driver computed. The ramp is linear in these units across `length + 1` command ticks, and
// the S-DSP's 14-bit register write masks the accumulated value.
struct DriverPitchSlide {
  std::int32_t tick = 0;      // the tick the converting command occurs at
  std::uint8_t track = 0;     // which track's slide this is
  std::uint8_t length = 0;    // the command's written length; the ramp has length+1 ticks
  std::uint16_t base = 0;     // P0: the note's pitch position (the offset origin)
  std::uint16_t from = 0;     // A0: the accumulator at the slide's start
  std::uint16_t to = 0;       // T: the target the driver computed (may exceed 14 bits)
};

// AN ABSOLUTE-PITCH BEND POINT captured from a driver that writes its pitch register directly.
// Unlike the AKAO 0xA4 control (a relative, signed WHOLE-semitone glide), these lane points keep
// fractional pitch and feed HubPitchSlide without exploding a continuous 60/72 Hz bend into
// thousands of retriggered notes. `endPitch` is the sounding MIDI pitch (note + cents).
struct SourcePitchSlide {
  std::int32_t tick = 0;
  std::int32_t durationTicks = 0;
  double endPitch = 60.0;
  std::uint8_t track = 0;
};

// THE S-DSP ECHO STATE, when a song came from a Super Famicom AKAO driver (FF4/FF5/FF6).
//
// The PS1 model's reverb is ONE preset index (`Sequence::reverbType`), because that is all its header
// carries. The SNES S-DSP's echo is a different object with eight parameters plus a per-voice routing
// mask, and this build now has to do two things with it: PLAY it in place of the PS1 reverb (the user,
// 2026-10-18: "We will have to start supporting SNES echo too in place of reverb") and WRITE it into an
// exported `.spc` so the file's echo follows the song. Neither is possible from a preset number, so the
// parameters travel on the model, filled by the importers that already read them out of the snapshot
// (docs/31, docs/44 Section 5.2, docs/50) and left `present = false` by every other source.
//
// The units are the S-DSP's own, not seconds or decibels, because both consumers want the register value:
//   * EDL `delay`: 16 ms units, 0..15 (the driver's own `$F5`/`$D4`-class operand carries this);
//   * EFB `feedback`: the RAW SIGNED 8-bit register, -128..127 (the S-DSP stores it signed; ActRaiser's
//     "01 Opening" hardware value is $A6 = -90, and masking it to 0..127 turned a decaying echo into a
//     growing one — the 2026-10-25 audit round's measured defect);
//   * EVOL `volume`: 0..127, the echo's output volume (both channels; FF4/FF5/FF6 write L == R);
//   * FIR: the eight signed coefficients, as the hardware's `$0F`..`$7F` FIR registers store them;
//   * EON `routingMask`: bit v set means voice v's output is fed to the echo;
//   * `enabled`: the FLG echo-enable state (FLG bit 5 SET means echo writes are DISABLED, so enabled is
//     the bit CLEAR), as measured at the time the state was captured and then updated by the song's own
//     $F5/$F6/$F7/$F8 commands where the source dialect has them.
struct SnesEchoState {
  bool present = false;
  std::uint8_t delay = 0;       // EDL, 16 ms units (0..15)
  std::uint8_t feedback = 0;    // EFB, raw signed 8-bit register ($A6 = -90)
  std::uint8_t volume = 0;      // EVOL magnitude, 0..127
  // SIGNED, INDEPENDENT EVOL L/R: a negative value phase-inverts that channel's wet return.
  std::int8_t volumeLeft = 0;
  std::int8_t volumeRight = 0;
  bool volumeSplit = false;
  std::array<std::uint8_t, 8> fir{};
  std::uint8_t routingMask = 0;  // EON: bit v = voice v sends to the echo
  bool enabled = false;          // FLG bit 5 SET = echo write DISABLED; enabled == bit clear
  // THE S-DSP MAIN VOLUME (MVOL, registers $0C/$1C), 0..127. This is NOT an echo register, but it is
  // the S-DSP's own output-stage gain and it decides the echo's PERCEIVED level: the hardware output
  // is `out = MVOL * voiceSum + echoReturn` -- the main volume scales the dry path only, while the
  // echo send is tapped from the voice sum BEFORE it (measured: docs/175 WP-G, 2026-11-11; an oracle
  // render of FF6 316 The Prelude needs MVOL 63/128 = -6.16 dB to match its echo/dry balance). A model
  // that applies no main volume therefore renders the echo 6.16 dB too quiet relative to the dry,
  // which is the "the echoes are the wrong level" class. 127 = unity, the FF5 default and the value
  // every model that does not come from an S-DSP snapshot keeps.
  std::uint8_t mainVolume = 127;
  // Where the state came from, for the report ("Ff5Song echo registers"). Untranslated diagnostic text.
  std::string source;
};

struct Sequence {
  std::uint32_t offset = 0;   // index of "AKAO" within the image
  std::uint32_t vma = 0;      // absolute address of that index
  std::uint16_t id = 0;
  std::uint16_t size = 0;     // "size excluding the first 16 bytes"
  std::uint16_t reverbType = 0;
  // Present in the AKAO V1_0/V3_x images as 24/32 bits (writers must mask to the format's width);
  // uint64_t since kMaxModelTracks became 64 for the PS2/FFX input family (docs/123).
  std::uint64_t trackBits = 0;
  std::uint8_t timestamp[6] = {};  // BCD: year, month, day, hour, minute, second
  std::uint32_t length = 0;        // 0x10 + size
  std::int32_t ppqn = kPpqn;
  // Which driver's bytes the events came from. AKAO by default, so every existing path is unchanged.
  SourceDriver driver = SourceDriver::Akao;
  // THE IT IMPORT'S OWN `^^^` NOTE-CUT ENCODING, and the reason it must be a FLAG rather than inferred.
  //
  // `it_import` writes a `0xB2 AdsrReleaseRate` control event with a 0/1 operand at a row that carried a
  // `^^^` NOTE CUT, because the canonical note event has no "ends with no release" field (the model's
  // instrument envelope is the release). A DIFFERENT writer reading that same opcode sees the SOURCE
  // driver's release-rate command, whose operand means whatever that driver's register means — on the
  // Nintendo 64 `adsrDecayIndex` 0 is "hold for ever" and 1 is a 22-second release (docs/214), the exact
  // opposite of a cut. Reading it as a cut is how a foreign song's long notes were truncated: measured
  // 2026-12-01 on Zelda 64 (72 notes), SMRPG (7,744) and Twilight Princess (760) as `^^^` cells, with the
  // instrument's own envelope already saying what the end should sound like.
  //
  // So the fact lives on the model, set only by the IT import (and by nothing else), and the IT writer is
  // the only reader. Every other driver's `0xB2` is what its driver says it is: an envelope statement.
  bool itNoteCutMarkers = false;
  // The S-DSP echo state when this model came from (or is destined for) the SNES family; `present` is
  // false for every PlayStation source, so nothing existing changes. See `SnesEchoState` above.
  SnesEchoState snesEcho;
  // SNESMOD's timer numerator (0x4E00 in the extended SMCONV build, 0x5000 upstream): the driver computes
  // timer target = floor(numerator / IT tempo).  Carried on the model so every tempo reader
  // (hub projection, editor tempo display, playback bridge) uses the same measured timer law.
  std::uint32_t snesModTickNumerator = 0;
  // ---- A SOURCE DRIVER'S REGISTER-SPACE PITCH-SLIDE TRAJECTORY, when the driver computes its own target
  // instead of gliding by a semitone ratio. Empty for every AKAO/PSX/NES source, so every existing path is
  // untouched. See `DriverPitchSlide` above.
  std::vector<DriverPitchSlide> driverPitchSlides;
  // ---- ABSOLUTE, FRACTIONAL PITCH-BEND POINTS from a source driver's pitch-register writes. Empty for
  // every source that does not fill it. Projected into HubTrack::slides so the editor and every engine
  // consume the same lane. See `SourcePitchSlide` above.
  std::vector<SourcePitchSlide> sourcePitchSlides;
  // ---- THE SOURCE DRIVER'S PER-NOTE VOLUME ENVELOPE, WHEN IT HAS ONE (FF4's 0xDC) -------------------
  //
  // FF4's 0xDC points a voice at a program of volume LEVELS (`$1D00` -> `$F900+`); the driver's key-on path
  // re-arms that program at EVERY note (`$0C3C`), and when the stepper reads the program's final 0x00 it
  // clears ADSR1 (`$11F7`) so the voice decays on its GAIN byte while the gate is still open. Songs
  // programmed `FF 00` - one flat step, then that end - therefore PLUCK on the cartridge and hold full
  // volume in a model that ignores it (Fight 2's "note that is sustaining when it should be cut quickly";
  // the Prelude's harps "louder than the original").
  //
  // IT IS MODEL DATA RATHER THAN STREAM BYTES for one measured reason: a same-tick control event placed
  // before a note makes the AKAO encoder's cursor correction push that note forward (Main Theme track 5
  // note 26 landed 45 ticks late, which `ff4_spc_export` caught), and the decay needs an event on every
  // note. The Player turns each entry into the same run of instant Volume cues an explicit 0xA9 produces,
  // which it already applies to a SOUNDING voice, so the shape is audible without touching the byte stream
  // `ff4_spc_export` verifies note for note.
  //
  // THE .spc EXPORTER IGNORES THIS ON PURPOSE: an exported FF4 container runs the CARTRIDGE'S OWN DRIVER,
  // whose $DC program performs this decay natively - writing it again would double the shape.
  struct DriverExpressionDecay {
    std::int32_t tick = 0;    // the note's own tick
    std::uint8_t track = 0;
    std::uint8_t from = 127;  // the program's first level, in the AKAO Expression scale (0..127)
    std::uint8_t to = 127;    // what the GAIN exponential has reached at the note's end
    std::uint16_t length = 0; // the note's sounding span, in ticks
  };
  std::vector<DriverExpressionDecay> driverExpressionDecays;

  // ---- LUFIA HEADER FACTS THE STREAM DOES NOT CARRY (docs/179 §3.2/§4.2; docs/189 189.22) ---------
  //
  // The Neverland header states the initial Timer-0 tempo and the 8 track-entry bytes; the SONG's percussion table maps a
  // percussion note to an instrument-table row and a pan. The Lufia bridge (lufia_to_akao.cpp) reads these from its
  // options and the Player sounds them; the hub projection gets only this Sequence + the bank, so the same facts must ride
  // here. `headTempoPeriod` is the bridge's AKAO period form (the initial tempo); `percussionMapping` is the table with
  // `articulation` already resolved to a BANK ROW index (the projection's identity) and the entry's pan.
  std::optional<std::uint16_t> headTempoPeriod;
  // Default false: `headTempoPeriod` is a boot/initial fallback used only when no tick-0 tempo
  // exists in the stream (e.g. Super Metroid's $20 default). True: authoritative override that
  // replaces tick-0 stream tempos (e.g. Quintet ActRaiser/ActRaiser 2 SFX clock).
  bool headTempoOverridesStream = false;
  struct PercussionMapping {
    std::uint8_t note = 0;
    std::int16_t articulation = -1;  // bank row, -1 = the table has no row for this note
    std::uint8_t pan = 64;           // the entry's pan (64 = centre)
  };
  std::vector<PercussionMapping> percussionMapping;

  // ---- VERSION_1_0 DRUM KITS, DECODED FROM THE OVERLAY ---------------------------------------------
  //
  // A 0xEC DrumOn's operand is a relative offset to a twelve-record kit that lives in the sequence's
  // own overlay, NOT in the sample bank. The Player decoded its private copy at construction
  // (player.cpp's drumKits_); only the Player saw it, so the IT writer played drum tracks through the
  // track's melodic program — wrong samples, and no per-drum cuts ("notes play indefinitely and not
  // using the alternate articulations", the user's 2026-11-07 report on Fighting/Crazy Motorcycle).
  // The kits are MODEL data now, decoded at import from the same five-byte records, so every consumer
  // sees the same answer. A track is ON a kit between its 0xEC and 0xED events; a kit record maps
  // drum key (note % 12) to an articulation with its own unity key, attenuation and pan.
  struct DrumRecord {
    std::uint8_t articulation = 0;
    std::uint8_t relUnityKey = 0;   // the drum's own pitch, independent of the key played
    std::uint16_t attenuation = 0;  // 0..127*128, per the reference implementation; 0 = none
    std::uint8_t pan = 64;
    // VERSION_2's SIXTH record byte (Parasite Eve): the kit's own reverb send for this hit. Absent from
    // a VERSION_1_0 five-byte record, so it stays false there and nothing changes.
    bool reverb = false;
    bool used = false;              // an all-zero record is an unused key, not key 0
  };
  struct DrumKit {
    std::uint32_t target = 0;  // sequence-relative offset of the kit (the 0xEC operand's target)
    std::array<DrumRecord, 12> records{};
  };
  std::vector<DrumKit> drumKits;
  // THE STRIDE OF ONE DRUM-KIT RECORD, in bytes. VERSION_1_0 writes five (articulation, relative unity
  // key, 16-bit attenuation, pan); VERSION_2 (Parasite Eve) writes six, the sixth being the record's own
  // reverb flag. The model's decode, the Player's own parse and the export-side bake all read this one
  // field, so a kit cannot be read three different ways.
  std::uint8_t drumKitRecordBytes = 5;
  // Decodes the kits the sequence's 0xEC events point at. `image` is the flattened overlay the
  // sequence was decoded from; empty leaves `drumKits` empty (a bank built by hand, tests).
  void decodeDrumKits(std::span<const std::uint8_t> image);
  // THE DECAY IS EXPONENTIAL, NOT LINEAR (sound-effect imports; false for every song, so song playback is
  // byte-identical). The hardware GAIN decrease subtracts 1/256 of the current level per period, i.e. the
  // AMPLITUDE falls exponentially; `DriverExpressionDecay::to` is the level the exponential reaches at the
  // note's end, so interpolating the cue values GEOMETRICALLY between `from` and `to` reproduces that
  // curve, while the song path's linear ramp (`from + (to-from)*s/steps`) is a straight line through the
  // same endpoints. Measured on the spcplay fixtures: the song-path linear ramp leaves effect 43 at 0.75
  // of its peak level where the fixture's exponential is at 0.49 (50 ms windows, 0.65 s in) and effect 16
  // at 0.75 against the fixture's 0.57.
  bool driverExpressionDecaysExponential = false;
  // ---- THE SOURCE'S EFFECT PLAYER APPLIES THE FIRST STEP OF A SLIDE AT KEY-ON ----
  //
  // True only for models decoded from Chrono Trigger's RESIDENT SOUND-EFFECT bank (ctDecodeRomSoundEffect);
  // false for every music decode and every other driver, so songs are untouched.
  //
  // MEASURED, not assumed. The oracle snapshot `I:\Music Work\SPC\CTSoundFX\00.spc` ("Cursor selection")
  // saves the S-DSP state at the trigger frame with KON=`0x80` PENDING on voice 7 and PITCH=`0x1B76` (7,030),
  // and the from-t0 capture (`scratch/ctsfx/audit/hw183/00.json`) says voice 7 is the only voice that sounds
  // and its first audible pitch is 7,030. The decoded note's pitch-table value is 5,716 (slot 2's measured
  // tuning word at key 77), and 7,030 - 5,716 = +1,314..1,318 = exactly ONE step of the effect's `$C8
  // (12,+24)` register slide. So the effect player has already advanced the slide once when it keys the note
  // on: the first audible pitch is step 1, not the note's own base. The USER's reference WAV agrees - it
  // starts at ~1,781 Hz (7,030 through the sample's rate law) and reaches the top in five ~10.4 ms steps -
  // while the app, starting at the base, was one step (≈3.6 semitones) flat for the first tick of a ~70 ms
  // effect, which is the "pitched downward" the user still heard after the stored-rate fold.
  //
  // THE PLAYER IMPLEMENTATION is in the 0xA4 additive branch: the series' first entry becomes the note-on's
  // pitch reset value and the remaining steps slide one tick earlier (see `snesSfxFirstSlideAtKeyOn` use in
  // player.cpp). Music keeps the measured `$C8`-then-note behaviour where the note starts at its own base.
  bool snesSfxFirstSlideAtKeyOn = false;
  // ActRaiser 2 (Quintet N-SPC) $E5 MasterVolume subtracts $1E from its operand (`SETC; SBC A,#$1E`
  // at driver $094B) while keeping raw source bytes intact for roundtrip. Zero for every other
  // N-SPC variant and every non-N-SPC source.
  std::uint8_t ninspcMasterVolSubtract = 0;
  // THE SOURCE DRIVER'S OWN PER-NOTE PITCH CURVE, when it has one. Super Metroid's `playNote`
  // bends the driver's note value BEFORE the pitch table: below note 19 by (note - 19) / 128
  // semitones, and from note 52 up by (note - 52) / 256. MEASURED in the engine's own source
  // (PJBoy/SM-SPC `vanilla/music.asm` + `engine.asm`): the low branch's 16-bit addend is
  // $FF00 + 2*(note-19), i.e. -2*(19-note)/256 - NOT the "-1 + ..." an off-by-256 reading of the
  // `dec y` suggests - so the whole curve spans -14.8 cents at note 0 to +7.4 cents at note 71.
  // 43% of the corpus's notes sit below 19, so it is not a corner case.
  //
  // 0 = no curve (every other N-SPC profile, and every non-N-SPC source), 1 = that law. Both the
  // hub projection (the native S-DSP path) and the playback bridge read it, so what the editor
  // plays and what an export sounds like agree (AGENTS.md section 16).
  std::uint8_t ninspcNoteCurve = 0;
  // Konami SNES driver generation (1..6 = KonamiSnesVersion::V1..V6; 0 = not KonamiSnes).
  std::uint8_t konamiVersion = 0;
  std::vector<Track> tracks;
  std::vector<std::string> diagnostics;
  std::size_t noteCount = 0;
  std::vector<SequenceMarker> markers;
};

// The mnemonic the decoder assigns to a control/loop/end opcode, or "?" for a byte this table does not name.
// Exposed for the `.8CT` project loader (docs/155): Event::mnemonic is a non-owning pointer to a static
// literal, so a loaded event gets the same literal the decoder would have given it rather than a saved string.
[[nodiscard]] const char* opcodeMnemonic(std::uint8_t opcode) noexcept;

// Every index in the image at which a plausible VERSION_1_0 header begins.
[[nodiscard]] std::vector<std::uint32_t> findSequences(std::span<const std::uint8_t> image);

// Decode the first plausible sequence in the image.
[[nodiscard]] Result<Sequence> decode(std::span<const std::uint8_t> image, std::uint32_t imageVma);

// Decode the sequence whose header starts at `offset` (an index into `image`).
[[nodiscard]] Result<Sequence> decodeAt(std::span<const std::uint8_t> image, std::uint32_t imageVma,
                                        std::uint32_t offset);

// "1996-12-18 22:46:34" from the BCD timestamp, or "unknown" if the fields are not valid BCD.
[[nodiscard]] std::string timestampText(const Sequence& seq);

// Deterministic, reviewable text rendering: stable ordering and integer formatting only, with no
// locale or floating-point dependence, so a content digest over it detects any change in decoding.
//
// With `includeEvents` false this is a compact per-track summary. With it true the output is a
// **transcription of the music** — which means it must never be committed (dossier D9). Only a
// digest of it may be.
[[nodiscard]] std::string toText(const Sequence& seq, bool includeEvents);

[[nodiscard]] const char* categoryName(Category category) noexcept;

// The eleven note-length values, indexed by `opcode % 11`. A note byte carries its pitch and its
// duration together, so this is the exact set of lengths a note can take — an editor should offer
// these rather than invent values the format cannot express. Exposed so there is one copy of the
// table (dossier 2.16, VGMTrans DELTA_TIME_TABLE) instead of a second one drifting alongside it.
[[nodiscard]] std::span<const std::uint16_t> deltaTimeTable() noexcept;

// THE SPAN THE FILE ENCODES, in ticks, with the ties that follow it included.
//
// `Event::duration` has the DRIVER's two-tick note-off cut already applied (`delta - 2`, unless 0xCC Slur or
// 0xD0 Legato was in force), while `Event::deltaTime` is the span as written: the note reaches exactly to the
// next note's tick. docs/10 §10.5 puts the split in one sentence — "the duration encodes the full span, and
// the two-tick cut is the driver's, not the file's" — and it is the FILE a notation view is a picture of. A
// view that drew the cut instead put a notch between every pair of notes, which the user reported as "notes
// stopping short before the next note starts".
[[nodiscard]] std::int32_t writtenTicksOfNote(std::span<const Event> events, std::size_t noteEventIndex) noexcept;
[[nodiscard]] std::int32_t writtenTicksOfNote(const Track& track, std::size_t noteEventIndex) noexcept;

// HOW LONG A NOTE ACTUALLY SOUNDS, in ticks, INCLUDING THE TIES THAT FOLLOW IT.
//
// A note event's `duration` is its own delta minus the driver's two-tick gap, and the sound would end there —
// except that a Tie has no sound of its own and extends the note before it. That is not a nicety: 0x86 (Tie)
// alone occurs 5,128 times across the FF7 set, and every held string and brass line is built from it. The
// Player has always honoured it (`Player`'s cue builder retargets the pending note-off on a Tie); the two
// VIEWS read `Event::duration` and therefore drew every tied note short, which is the user's report: "note
// lengths don't seem to match what note length is actually playing".
//
// The walk mirrors the player's rule — each following Tie extends the end — so the picture and the audio
// cannot disagree. Returns at least 1 tick, so a zero-duration note is still one.
[[nodiscard]] std::int32_t audibleTicksOfNote(std::span<const Event> events, std::size_t noteEventIndex) noexcept;
[[nodiscard]] std::int32_t audibleTicksOfNote(const Track& track, std::size_t noteEventIndex) noexcept;

// --- byte coverage ---------------------------------------------------------
//
// The walk in `decodeTrack` follows ONE arm of each conditional branch. That is the right model
// for "what this track plays", but it means the decoded model does NOT determine every byte of the
// image: code reachable only through a conditional destination — `0xEF` CpuConditionalJump,
// `0xF0` LoopBranch, `0xF1` LoopBreak — is never visited.
//
// That matters for two reasons. An encoder cannot reproduce those bytes from the model alone, and
// notes that only execute on a later loop iteration or an alternate branch are absent from the
// transcription.
//
// This measures both walks so the gap is a number rather than a belief:
//
//   tracedBytes    bytes the decoded model claims (union of each Event's opcode + operand extent)
//   reachableBytes bytes reachable when conditional branches are followed BOTH ways
//   structural     [kHeaderSize, first event byte) — the per-track index table is not a stream
struct CoverageReport {
  std::size_t length = 0;                // sequence length in bytes
  std::size_t eventFirst = 0;            // first byte that can be an event
  std::size_t structuralBytes = 0;       // index table between header and first event
  std::size_t tracedBytes = 0;           // claimed by the decoded model
  std::size_t reachableBytes = 0;        // claimed by a full multi-successor walk
  std::size_t unknownReachable = 0;      // reachable offsets whose opcode has no meaning
  std::uint32_t firstUnknownOffset = 0;  // 0 when there is none
  bool budgetExhausted = false;          // the reachability walk hit its step budget

  // Bytes reachable but not in the model: the part an encoder must preserve from the source.
  [[nodiscard]] std::size_t unmodelledBytes() const noexcept {
    return reachableBytes > tracedBytes ? reachableBytes - tracedBytes : 0;
  }
};

// --- what an opcode IS, asked rather than remembered -------------------------------------------
//
// WHY THIS EXISTS, AND IT IS A DEFECT REPORT RATHER THAN AN API. The FF6 converter emitted THIRTEEN
// wrong FF7 opcodes out of twenty-three, including two that were wrong by OPERAND WIDTH -- and a width
// error does not merely sound wrong, because the decoder consumes operands by this table's widths: the
// byte after the last real operand is then read as the NEXT OPCODE and the track desyncs from there on,
// while still encoding and still playing. Every one of those thirteen passed the full test suite, the
// PSF oracle's `akaoDetected` check, and playback.
//
// The table below has always been the single source of truth -- the decoder, the player and the encoder
// all read it -- but a CONVERTER could only reach it by knowing the numbers. Adding an opcode meant
// remembering two facts that live in different files, and getting either wrong failed silently. This
// accessor is what makes the check possible: a test can now ask the table what each emitted event claims
// to be and fail when the answer disagrees with what was written.
struct OpcodeInfo {
  bool known = false;      // false for a byte VGMTrans maps to EVENT_UNIMPLEMENTED
  std::uint8_t operands = 0;
  const char* mnemonic = "?";
};

// The operand width and mnemonic for an opcode byte, from the same table the decoder walks by.
// A byte below 0xA0 is a note/tie/rest and never reaches the table; `known` is false for it.
[[nodiscard]] OpcodeInfo opcodeInfo(std::uint8_t opcode) noexcept;

// Requires `seq` to have been decoded from `image` (seq.offset indexes into it).
[[nodiscard]] CoverageReport measureCoverage(std::span<const std::uint8_t> image,
                                            const Sequence& seq);

}  // namespace akseq::codec::akao
