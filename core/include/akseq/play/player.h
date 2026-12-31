// Akao Sequencer — playback: decoded AKAO events drive the SPU chip.
//
// This is the missing link between the decoder and the audio device. The AKAO events are already
// fully understood (`0xA1` ProgramChange, `0xA3` Volume, `0xAA` Pan, `0xE8` Tempo, `0xAD`-`0xB2`
// ADSR, and notes as bytes 0x00-0x99 with the octave from `0xA5`), and the SPU voice engine is
// complete and tested. What was missing was the thing in between.
//
// =============================================================================
// The one honest gap: the real instrument bank
// =============================================================================
//
// A note says "play key K on the current program", and ProgramChange selects an instrument number.
// Nothing in the sequence says *where in sound RAM that instrument lives*, or its envelope and
// tuning. On real hardware the AKAO driver resolves a program number through a table in the
// driver's own data — dossier unknown U-5, still unidentified.
//
// So this renders through the REAL SPU engine (ADPCM decode, ADSR, pitch, per-voice and main
// volume, saturation) driving a **synthetic preview bank**: six short looping waveforms written
// into sound RAM as genuine ADPCM blocks, with a program number each. That is a deliberate choice
// and not a shortcut around the DSP:
//
//   * the audio path is the real one, end to end — only the sample *data* is a placeholder;
//   * swapping in the FF7 sample bank later is a data change (a different `upload`), not a rewrite
//     of the engine or the scheduler;
//   * it makes the pipeline verifiable now: the claims "this produces audible, correctly-timed
//     audio" and "this reproduces FF7's exact timbres" are separate, and only the first is being
//     made here.
//
// The tuning is exact despite the placeholder samples, because the pitch register scales playback
// rate: `pitchFor` computes the register for any key from the sample's own cycle length, so a
// wrong-root sample still plays in tune across the keyboard.
//
// Only `chip::spu` is used; nothing here is platform-specific, so it is testable off-device.

#pragma once

#include "akseq/chip/snes_echo.h"
#include "akseq/chip/spu_reverb.h"
#include "akseq/chip/spu2_reverb.h"
#include "akseq/chip/spu_voice.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/config/driver.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/n64_reverb.h"
#include "akseq/play/timeline_expand.h"

#include <memory>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace akseq::play {

using codec::akao::Sequence;

// HOW FAITHFULLY A RENDER REPRODUCES THE HARDWARE.
//
// `Faithful` is the default and is what every existing test and file pins: the SPU's own 4-point
// Gaussian interpolation, its two-sample hold of the reverb's 22050 Hz output, and the chip's own
// saturation. It IS the sound of the original games, aliasing and all — that is the point of it.
//
// `High` is the quality a modern renderer can reach from the same data: a 48-tap windowed-sinc
// reconstruction for every voice (spu_sinc.h), the same kernel rebuilding the reverb's wet output at
// the exact fractional step position instead of holding it, and 4x oversampling with the sharp
// decimation filter that already exists. It is measurably cleaner — `test_spu_quality` compares both
// against an analytic signal and prints the figure — and it can render for ever without the accumulated
// hiss of a hardware-faithful pass. What it does NOT do is invent detail: the source is still 4-bit
// ADPCM at 44.1 kHz, and a High render is that data heard through a proper filter.
//
// THE S-DSP ECHO IS BAND-LIMITED IN BOTH MODES and is the one deliberate exception to the paragraph
// above: `chip::SnesEcho` converts its 32 kHz I/O with windowed-sinc kernels whichever quality is
// selected, because the user's ask (2026-10-24) was that the echo never alias in Normal or High. Its
// 32 kHz arithmetic is untouched; only the host-rate conversion is filtered (see snes_echo.h).
enum class RenderQuality { Faithful = 0, High = 1 };

// WHAT HAPPENS WHEN A NOTE ASKS FOR A PITCH REGISTER ABOVE THE CHIP'S 4x UNITY. The user's rule
// (2026-10-22): a SNES-target session must behave like the S-DSP (14-bit register, wrap), while a
// PSX/PS2-target session that has octave-up decimated sample copies uses `ExtendSamples`.
// `WrapPsx` matches the Square PSX software drivers (FF7/FF8/FF9/CC/PE/FFT/XG), which mask VxPitch with
// `andi ..., 0x3FFF` (modulo 0x4000) in native 44100 Hz register units before writing the SPU.
// `Clamp` is the historical default so every existing caller stays byte-identical.
enum class PitchRange {
  Clamp,
  WrapSnes,
  WrapPsx,
  ExtendSamples,
};

// THE S-DSP DRIVER'S PITCH-SLIDE SERIES (`$C8` -> `0xA4`), MEASURED FROM THE HARDWARE, NOT INFERRED.
//
// ct-sfx's Mesen trace of the CT driver (2026-10-23, evidence scratch/ctsfx/audit/slide_law.json) shows the
// glide is ADDITIVE IN THE 14-BIT PITCH REGISTER, not a linear ramp in semitones:
//
//     countdown = L + 1 ticks
//     target    = P0 * 2^(S/12)              (S = the slide's signed semitone operand)
//     step      = (target - P0) / (L + 1)
//     pitch(k)  = floor(P0 + k * step)       for k = 1 .. L+1
//
// so every tick adds the SAME register delta: the pitch rises/falls linearly in HERTZ ratio, i.e.
// geometrically in cents, which is what an exponential-in-time portamento sounds like. Four measured
// sites: (L=12, S=+24) step +1318 on P0=5712; (40,+12) +6.5 on 266; (255,-16) -10.0 on 4279;
// (20,+50) +492 on 607.
//
// This model carries a pitch offset in SIXTEENTHS OF A SEMITONE (see `Modulation::pitchSlide`, applied as
// `2^(units/16/12)`), so a hardware tick's register ratio has to be converted to that unit:
//
//     units(k) = round(192 * log2(1 + (2^(S/12) - 1) * k / (L+1)))
//
// Returns the series for k = 1 .. length+1, relative to the offset already in force; the caller adds the
// starting offset. It is a free inline function so the measured law has a testable, falsifiable form
// independent of the Player's event plumbing.
[[nodiscard]] inline std::vector<std::int32_t> snesAdditiveSlideSeries(int deltaSemitones, int lengthTicks) {
  // L+1 ticks, capped so a 256-tick operand still yields at most 256 cues (the Lead's rule).
  const int steps = std::clamp(lengthTicks, 1, 255) + 1;
  const double ratioTarget = std::pow(2.0, static_cast<double>(deltaSemitones) / 12.0);
  std::vector<std::int32_t> series(static_cast<std::size_t>(steps), 0);
  for (int k = 1; k <= steps; ++k) {
    const double fraction = static_cast<double>(k) / static_cast<double>(steps);
    const double ratio = 1.0 + (ratioTarget - 1.0) * fraction;
    series[static_cast<std::size_t>(k - 1)] =
        static_cast<std::int32_t>(std::lround(192.0 * std::log2(ratio)));
  }
  return series;
}

// A SOURCE DRIVER'S OWN REGISTER-SPACE SLIDE (see `akai::DriverPitchSlide` and docs/94 section 6C2).
//
// Some drivers compute a slide's TARGET through their own note table — per-program tuning and a 16-BIT
// SHIFT THAT WRAPS — so the target is not `P0 * 2^(S/12)` and cannot be expressed by the semitone operand at
// all (Lavos' `C8 0D 4E`, +78: the driver aims at 64,256 where the ratio model aims at ~457,600). The decoder
// records the driver's own `base`/`from`/`to` and this turns them into what the model knows: offsets in
// SIXTEENTHS OF A SEMITONE, ABSOLUTE relative to `base`, for k = 1 .. lengthTicks+1.
//
// The arithmetic is the driver's own, reproduced: `step = trunc((to - from) << 16 / (L+1))` (its three DIVs
// produce exactly that 24-bit fixed-point quotient, sign-corrected), the accumulator starts at `from << 8`
// and adds `step` per tick, and the position is `accumulator >> 8`. The audible PITCH register is that
// position MASKED to 14 bits — the Player's `writePitch` WrapSnes path applies that mask against
// `voice.stepLimit`, so nothing is clamped here.
[[nodiscard]] inline std::vector<std::int32_t> snesDriverSlideSeries(std::uint16_t base, std::uint16_t from,
                                                                    std::uint16_t to, int lengthTicks) {
  // The driver's countdown is `written length + 1` (a written 0 is ONE tick, not FF7's 256), capped so a
  // 255-tick operand still yields at most 256 cues.
  const int steps = lengthTicks <= 0 ? 1 : std::clamp(lengthTicks, 1, 255) + 1;
  std::vector<std::int32_t> series(static_cast<std::size_t>(steps), 0);
  if (base == 0) return series;
  const std::int64_t diff = static_cast<std::int64_t>(to) - static_cast<std::int64_t>(from);
  const std::int64_t sign = diff < 0 ? -1 : 1;
  const std::int64_t magnitude = diff < 0 ? -diff : diff;
  // The driver's three `DIV YA,X` calls produce `diff / countdown` as a 24-bit value in the accumulator's
  // own units (pitch position << 8): `step24 = trunc(diff << 8 / countdown)`. Verified against the capture:
  // slide A's first tick lands at 5056 + floor(59199/14 * 256)/256 = 9284, the measured value.
  const std::int64_t step24 = sign * ((magnitude << 8) / steps);
  std::int64_t accumulator = static_cast<std::int64_t>(from) << 8;
  for (int k = 1; k <= steps; ++k) {
    accumulator += step24;
    const std::int64_t position = accumulator >> 8;  // from, to and the step keep this non-negative
    const double ratio = static_cast<double>(position) / static_cast<double>(base);
    series[static_cast<std::size_t>(k - 1)] =
        static_cast<std::int32_t>(std::lround(192.0 * std::log2(ratio)));
  }
  return series;
}

struct PlayerOptions {
  // THE PLAYER IS STILL A PLAYSTATION MODEL, AND THE USER HAS ASKED FOR THAT TO CHANGE. Their 2026-11-12
  // words: "everything outputting through a playstation layer is bad … it should be using a central format
  // and then relaying to the output drivers which are not all playstation." The per-architecture switches
  // below (`useSpu2Reverb`, `useN64Reverb`, the S-DSP echo in the document) are part of the current coupling;
  // docs/188 confirms the mechanisms that route playback through this layer. The rework session leads.
  unsigned sampleRate = 44100;  // the SPU's native rate
  // WHICH OF THE TWO RENDERING PATHS THIS PLAYER USES. Faithful by default, so a caller that does not
  // ask keeps the byte-identical hardware behaviour; the app sets High from the Preferences quality
  // setting, for playback, auditions and WAV export alike.
  RenderQuality quality = RenderQuality::Faithful;
  double defaultBpm = 120.0;    // used until (and unless) a Tempo event gives a plausible value
  double masterGain = 1.0;      // applied to the SPU main volume, for a level trim
  // How loud the SPU reverb is, as a percentage of what the driver's own 0xEA depth asks for. 100 is
  // the shipped behaviour. This is a user setting because the absolute level is an inference - see
  // Settings::reverbWet and docs/08 8.12.
  int reverbWetPercent = 100;
  // The flattened program the sequence was decoded from. Needed to resolve DrumOn (0xEC), whose
  // operand is a relative offset to a drum kit living in the same overlay as the sequence — the
  // kit is not in the sample bank, so the bank alone cannot answer it.
  std::span<const std::uint8_t> image{};
  // HOW THIS SESSION ALLOCATES HARDWARE VOICES (docs/83 §3). The policy belongs to the OUTPUT driver
  // the user selected, not to where the song came from: FF8/FF9 are `LowestPriority` ("it doesn't map,
  // it just finds the lowest channel priority"), FF7 is `OneToOne`. The default keeps every existing
  // caller byte-identical.
  config::ChannelAllocation allocation = config::ChannelAllocation::OneToOne;
  // HOW MANY HARDWARE VOICES THE SELECTED DRIVER ACTUALLY HAS. 0 means the SESSION DEFAULT — the PS1
  // profile's 24 (since the chip grew to 48 voices for the two-core PS2 profile, falling through to
  // the chip's full count would have silently doubled every unset caller; a PS2 session passes its
  // profile's 48 explicitly).
  // THE USER'S 2026-10-18 REPORT: "In Final Fantasy IV, V, VI, and VII the VU meters should be 1:1 for
  // tracks to VU hardware meters. They're not. I'm seeing playback voices on channels higher than 8 for the
  // SNES music." The S-DSP has eight voices and the V1/V3/V4 drivers own one voice per track, so a SNES
  // target is played at eight — a 16-track converted FF7 song sounds its first eight tracks, exactly what the
  // exported `.spc` would contain (tracks 9-24 stay in the editor and stay red on the strip). A PlayStation
  // target leaves this 0 and keeps all 24.
  unsigned hardwareVoices = 0;
  // THE FF9 RESERVED-VOICE CURSOR (docs/82 §82.2.8), off by default so no FF7 session can see it. FF9's
  // allocator scans for a voice from a cursor (`FE 10 N` sets it, `FE 11` clears it) that ordinary tracks
  // may not scan below; the tracks a sequence marks with `FE 1D` (and un-marks with `FE 1E`) may scan from
  // voice 0 and use the reserved block. The events are decoded into the Sequence model, but whether they
  // MEAN this is a property of the OUTPUT driver the user selected - FF8's identically numbered opcodes
  // have 0 uses in its corpus and FF7's `0xFE` is the measure marker - so the flag is set by the app from
  // the chosen driver, never inferred from the song.
  bool reservedVoiceCursor = false;
  // THE OUTPUT DRIVER'S PITCH-RANGE POLICY (see PitchRange). The shell sets WrapSnes for an FF4/FF5/FF6/CT
  // target and ExtendSamples for a PSX/PS2 one; the default keeps the old clamp.
  PitchRange pitchRange = PitchRange::Clamp;
  // NINTENDO 64: its engine transposes far above any PSX pitch register, so the chip-model ceiling is
  // not the source's. When true, the voice and the bank take the widest 16-bit step instead of the PSX
  // 4x/row-rate ceiling - the high range the user hears as squeezed. Set for N64 sessions only; every
  // other source keeps the hardware behaviour byte-identically.
  bool unboundedPitch = false;
  // WHICH CHIP'S PITCH-MODULATION LAW (see ChipState::snesPitchModulation). A native S-DSP source
  // (FF4/FF5/FF6/CT) is written for the S-DSP: PMON modulates the 14-bit pitch register with the modulator
  // voice's post-envelope output, and the effective step may reach 0x7FFF (the interpolation position's
  // saturation) rather than the PSX 0x4000 clip. "The output of the previous voice" is the S-DSP's own rule,
  // so the depth is proportional to the carrier's pitch register - i.e. to its sample rate; that is the
  // "modulation depth based on samplerate" the user remembers, and why the same tuning is shared by every
  // S-DSP driver instead of being per song. Off keeps the PSX law byte-identically for non-SNES sources.
  bool snesPitchModulation = false;
  // The shared depth trim for that law, in percent. 100 is the hardware law exactly; measured against the
  // Mesen-recorded audio of `999 Voice of Lavos` when the synthesised streamed-noise modulator is louder
  // than the game's own stream (docs/94 6D4.6: the stream's character is the user's reference, not a byte
  // capture of the game's stream), so the one knob that tuning needs is here, next to the law.
  int snesPitchModulationScalePercent = 100;
  // THE S-DSP DRIVER'S ADDITIVE PITCH-SLIDE LAW for the converted `$C8` -> `0xA4` slides (see
  // `snesAdditiveSlideSeries` above). False keeps the historical linear-in-sixteenths ramp, which is what
  // every FF7/PSX sequence and every existing test was written against, so their output is byte-identical.
  // The shell sets this from the SOURCE family (an S-DSP-authored song's slides were produced by the
  // additive driver law). Field name for the ui seam: `PlayerOptions::snesAdditivePitchSlide`.
  bool snesAdditivePitchSlide = false;
  // THE FF5-CLASS DRIVER'S VIBRATO DEPTH RAMP (docs/175 WP-D, measured 2026-11-11 against the
  // spcplay oracle on Lenna's Theme + Sealed Away): after the raw-tick delay expires the V3
  // driver brings the depth up LINEARLY over ~2x(rate+1) raw ticks (the corpus's rate 20 ->
  // 40-45 ticks, 0.53-0.71 s) rather than swinging at full depth immediately. Our instant-depth
  // render reached the cartridge's full swing in roughly half the time — the user's "vibrato
  // delay 2x too fast" — while the DELAY itself already matched (docs/58 raw ticks verified in
  // the driver: ff5spc.asm $07b7 stores the operand, $0462 reloads it at note-on, $0355
  // decrements it once per tick beside the duration counter). The shell sets this from the
  // SOURCE family (AkaoVersion::SnesV3 = ff5/sd2 only); every other driver keeps the instant
  // depth until its own ramp is measured.
  bool ff5VibratoDepthRamp = false;
  // WHETHER THE MODEL'S OWN S-DSP ECHO STATE (`Sequence::snesEcho`) IS APPLIED AT ALL. True keeps
  // every existing caller byte-identical — a SNES target (ff4/ff5/ff6/ct/sd2) plays the snapshot's
  // echo, which IS that driver's effect. FALSE lets a PlayStation-family target (ff7/ff8/ff9) play
  // the PS1 reverb network instead, even when the imported model still carries the SNES echo state.
  // THE USER, 2026-10-23: "why there's echos playing in Final Fantasy VII driver mode when it's
  // supposed to have reverb?" — an FF5/SD2 import stamps snesEcho on the converted sequence, and
  // without this switch the player treated presence alone as the effect choice, so switching the
  // output driver to ff7 kept the S-DSP echo and DISABLED the PS1 reverb (player.cpp's
  // `if (!snesEcho_.present()) reverb_.setEnabled(...)`). The shell sets it from the TARGET
  // family in `applySourcePitchPolicy`.
  bool snesEchoFromModel = true;
  // WHETHER THE SELECTED OUTPUT DRIVER'S HARDWARE HAS A REVERB UNIT AT ALL (driver/driver.h's
  // `driverSupportsReverb`, set by the shell from the chosen driver). False makes the reverb cues
  // (`0xC2`/`0xC3`/`0xEA`) inert: the module driver (`it`) and the NDS rows have no reverb hardware,
  // so a song played under them must stay dry even when the model carries injected send events (the
  // ReverbDialog writes those for dry imports). True — the default — keeps every existing caller
  // byte-identical. Field name for the ui seam: `PlayerOptions::reverbSupported`.
  bool reverbSupported = true;
  // The PSF's own playback window, from its `length` and `fade` tags: play for `playbackSeconds` and
  // then fade to silence over `fadeSeconds`. All 90 songs in the FF7 fixture set declare a length and
  // 80 declare a fade, and a player that ignores them plays a looping song for ever instead of ending
  // the way the file says it should. Zero means "no window": play the sequence to its own end.
  double playbackSeconds = 0.0;
  double fadeSeconds = 0.0;
  // When true (the interactive sequencer/editor transport), looping suppresses the PSF `length` and
  // `fade` window so playback loops indefinitely at full volume instead of fading out and stopping
  // at the tag boundary. Default false preserves offline/WAV exports and timed window tests.
  bool ignoreWindowWhenLooping = false;
  // Apply the sequence's own ADSR events (0xAD..0xB2, 0xB7, 0xBB, 0xBF) over the articulation's
  // stored envelope, which is how the driver works: a program change loads the instrument's ADSR as
  // the default and the sequence then edits it field by field.
  //
  // Kept switchable because the *inference* is mine, not the reference implementation's: VGMTrans
  // only logs these events (MIDI has no envelope), so it confirms the operand semantics but not the
  // override behaviour. The evidence for it is in the data — all 93 FF7 instrument records carry
  // sustain level 15 and differ only in rates, i.e. they are a "hold at full" template, while the
  // sequence asks for sustain levels of 1..7. So the sequence is where the shaping lives. If it
  // sounds worse rather than better, this is the switch to flip.
  bool honourSequenceAdsr = true;
  // Loop the song's counted loop, when it has one. 62 of the 90 FF7 songs do, and FF7's own tracks
  // loop - but a sequencer user may want to hear a song through once, so it is a switch rather
  // than a hard-coded behaviour.
  bool loop = true;
  // ---- WHETHER PLAYBACK FOLLOWS THE IMPORTED SONG'S OWN LOOP-JUMP OPCODES (docs/175 WP-H) ----------
  //
  // THE USER'S REQUIREMENT: "parse and SHOW ALL loop points, but IGNORE them for playback by default
  // (play straight through the entire song), with loop control exposed as a Markers-tab setting that
  // simulates the game's own loop management."
  //
  // `loop` above is the "normal end-loop" switch: whether the Player wraps at the loop range it
  // derives from the model. This flag is the SOURCE's own loop management: an FF4/FF5/FF6/CT import is
  // converted from a driver whose tracks jump back for ever ($F6 Goto, a backward $FA, an infinite
  // $F0/$F1 or $E0/$F0, and AKAO's 0xEE Jump), and a sequencer user wants the SONG (one pass, ending
  // included) by default rather than the game's repeat. The shell sets it FALSE for an S-DSP import and
  // leaves it TRUE for every PlayStation source, so those sessions are byte-identical; the Markers tab
  // writes the same flag back, which is how the user asks for the game's loop.
  //
  // It is a separate field rather than a reuse of `loop` because the two answer different questions:
  // "wrap here?" versus "is this song's loop part of what is played at all?". A song with the flag
  // false still REPORTS its loop range (`hasLoop()`, `loopStartTick()`, `loopEndTick()`) so the
  // Markers tab can draw it; it simply never wraps.
  bool followSongLoops = true;

  // The real FF7 sample bank, when one could be located in the psflib image. Null means this
  // plays the synthetic preview bank instead, which is the honest fallback rather than a failure:
  // the timing is identical either way and the difference is purely which samples are heard.
  std::shared_ptr<const AkaoBank> bank;

  // SUPPRESS THE 0xF4 OVERLAY LAYER, for measurement only. Off in every real path.
  //
  // WHY IT EXISTS. The crossfade rides two layers of DIFFERENT TIMBRE against each other, so its effect
  // cannot be isolated from one render: brightness over time is dominated by the arrangement, and that
  // was measured rather than assumed - 101 The Prelude, which has no 0xF4 anywhere, swings its
  // high-frequency content 10x where Anxious Heart swings 2.3x. A single-song spectral measure therefore
  // attributes nothing.
  //
  // With this switch the same song renders twice, differing ONLY in the overlay, and the two files
  // subtract to leave the overlay's contribution alone - the arrangement cancels exactly. The difference
  // signal's envelope either carries the song's 384-tick breathing cycle or it does not, and no control
  // song is needed to interpret it.
  //
  // It suppresses the layer at the CUE, so the primary keeps the track's full gain exactly as it did
  // before the feature existed. That is the correct "before" state, not an approximation of it.
  bool disableOverlay = false;

  // When set, resolveProgram always returns this articulation index directly.
  // Used for auditioning specific articulations from the instrument/sample panels.
  std::optional<std::size_t> directArticulation;
  // FFX/SQUARE-PS2 (2026-10-23): a track may hold MULTIPLE simultaneous notes.
  // The piano theme has a seven-note chord on ONE track (oracle 102 peaks at 7
  // overlapping notes on a single track; the real driver allocates every one
  // of them from the 48-voice pool — corpus census, docs/123). PS1 AKAO is
  // monophonic per track, so the default stays false and PS1 output is
  // byte-identical. When true, dynamic allocation NEVER flushes the track's
  // previous voice on NoteOn — each NoteOn gets a fresh voice that rings
  // until its own NoteOff — and Volume/Pan fan out to every active voice of
  // the track.
  bool polyphonicTracks = false;
  // HONOUR THE SUSTAIN PEDAL (the model's 0xE0 SustainPedal event; the FFX driver's per-track 0x3C,
  // and MIDI CC64 when that import lands). True by default: a note-off that lands while the pedal is
  // down is released at the pedal-up tick when the cues are built - the timing the FFX import used to
  // bake into note durations. The pedal itself is EDITED in the effect rack's Sustain tab (the model's
  // 0xFB SustainPedal events); this flag is the player-side gate, on by default, and exists so a check
  // can prove OFF is the dry performance (source note lengths) rather than a mute.
  bool sustainEnabled = true;
  // PER-NOTE VELOCITY AS ITS OWN GAIN LANE (2026-10-24, user directive):
  // "Velocity should be limited to the Impulse Tracker and the FF10 output
  // drivers (all other drivers will merge it into the volume/expression
  // levels)." TWO TIERS, both implemented in the Player: every target applies
  // the note's f(vel)/f(127) at KEY-ON when the note carries a velocity —
  // that is the merge into the level the note starts at — and only when this
  // flag is true (ffx/it OUTPUT targets) is the factor stored per voice and
  // re-applied by later Volume/Pan writes, the oracle's persistent product
  // VOLL = f(vel)·f(vol)·f(expr)/f(127)² with the measured f() of docs/123
  // §123.4 (f(0)=0, f(127)=5505). A source note with no velocity (Cue::b<0)
  // is unchanged everywhere; PS1-family imports carry none, so their output
  // is byte-identical regardless of this flag.
  bool noteVelocityLane = false;
  // THE SESSION'S REVERB UNIT (item 5, 2026-10-24): false keeps the PS1 `SpuReverb`
  // (PSX presets from the sequence's reverbType); true selects the SPU2 per-core port
  // (chip/spu2_reverb.h — PCSX2's DoReverb algorithm with the FFX driver's MEASURED
  // area window and Studio Large coefficients). Session profile follows the SOURCE
  // (cec3e48), so playback.cpp sets this from the source driver id == "ffx". The PS1
  // path is untouched either way — the flag only routes the call sites.
  bool useSpu2Reverb = false;
  // THE N64 ENGINE'S OWN REVERB BUS (2026-11-10, docs/167 §167.5.9, docs/168 N3). An N64 import carries
  // the SOURCE engine's reverb: SM64's session presets and Zelda64's sReverbSettings rows are software
  // feedback-delay units fed by the same per-channel wet sends the model's 0xC2/0xEA carry. When true the
  // Player routes its wet-send bus through `play::N64Reverb` instead of the PSX/SPU2/S-DSP unit; every
  // other driver's session is byte-identical (this replaces nothing unless it is set). `n64ReverbSystem`
  // is `N64ReverbSystem` (0 SM64 / 1 Zelda64); `n64ReverbPreset` is the engine's own preset index, or -1
  // for the engine default (SM64 session preset 0 / Zelda64 default unit).
  bool useN64Reverb = false;
  int n64ReverbSystem = 0;
  int n64ReverbPreset = -1;
  std::optional<N64ReverbParameters> n64ReverbParams;
};

// One entry of the synthetic bank. Public so a test can assert the mapping rather than trust it.
struct PreviewInstrument {
  const char* name = "";
  std::uint32_t startBlock = 0;         // in 16-byte SPU blocks
  unsigned cycleSamples = 0;            // decoded samples in one loop
  chip::spu::EnvelopeRegister adsr{};
};

// Six waveforms, each a whole number of ADPCM blocks, looping.
[[nodiscard]] const std::vector<PreviewInstrument>& previewInstruments() noexcept;

// The SPU pitch register for `key` on `instrument`, so playback is in tune regardless of the
// sample's own length. Returns kPitchUnity for the instrument's reference point.
[[nodiscard]] std::uint16_t pitchFor(int key, const PreviewInstrument& instrument,
                                     unsigned sampleRate) noexcept;

// Write the preview bank into sound RAM as real ADPCM blocks (filter 0, so the decoded waveform is
// exactly the nibble pattern). Deterministic.
void uploadPreviewBank(chip::spu::Ram& ram) noexcept;

// The LFO frequency an AKAO vibrato RATE OPERAND asks for.
//
// 0xB4's second operand is a rate CODE, not a frequency. The user's two reference recordings of a real
// PSF SPU player - Tifa's Theme's flute and Barret's Theme's horn, both of which send `rate 1` -
// measure ~160 ms per cycle (6.25 Hz).
//
// DISASSEMBLED DRIVER TRUTH (routine 0x8002ED74, verified on PeOPS SPU core via BRR890 MCP server):
// The driver steps the LFO table once every `code` ticks via a countdown divisor register at 120($s0).
// Higher rate codes make the LFO SLOWER, not faster. The frequency is kAkaoVibratoRate1Hz / code.
inline constexpr double kAkaoVibratoRate1Hz = 6.25;  // 1/6.25 s = 160.0 ms, exact measured period

[[nodiscard]] constexpr double vibratoRateHzForCode(int code) noexcept {
  const int divisor = code <= 0 ? 1 : code;
  return kAkaoVibratoRate1Hz / static_cast<double>(divisor);
}

// In the FF7 SPU driver (0x8002EE44/0x8002EF14), the LFO table is advanced by 1 entry
// every `code` driver ticks (~243.75 Hz = kAkaoVibratoRate1Hz * 39).
// The LFO cycle frequency in Hz is therefore (kAkaoVibratoRate1Hz * 39.0) / (code * loopLength).
// For Shape 6 (dominant vibrato, loop length 39), this matches vibratoRateHzForCode exactly.
// For Shape 5 or 3 (2-step alternating square flutter), code 3 produces ~40.6 Hz flutter.
[[nodiscard]] double lfoRateHzForCode(int code, int shape) noexcept;

// The NAME of a `Player::CueRecord::kind`, for human output and for a test's assertion message. Lives here
// rather than in the application so the core's own tests can name a cue without duplicating the table — and
// so adding a CueKind without adding its name is a visible omission. An unknown value returns "Unknown".
[[nodiscard]] const char* cueKindName(std::uint8_t kind) noexcept;

// ---------------------------------------------------------------------------
// Player
// ---------------------------------------------------------------------------

// Interprets a decoded sequence into chip state and renders PCM.
//
// `render` is called on the device thread, so it allocates nothing and locks nothing: every cue is
// prepared in the constructor and the render path only indexes a preallocated array (dossier
// docs/03 section 3.5).
class Player {
 public:
  Player(const Sequence& sequence, const PlayerOptions& options);

  // Write exactly `frames` interleaved stereo int16 frames. Always fills the buffer, writing
  // silence past the end of the song, so a caller never has to handle a short write.
  void render(std::int16_t* interleaved, std::size_t frames) noexcept;

  [[nodiscard]] bool finished() const noexcept { return finished_.load(std::memory_order_relaxed); }
  // Muted tracks, as a bitmask (tracks 0..63; a song with more simply cannot mute the extra ones).
  //
  // ATOMIC, because the interface thread sets it and the audio thread reads it - the same discipline
  // as the seek and rewind requests, and for the same reason: toggling a mute must NOT rebuild the
  // Player, because rebuilding restarts the song from the beginning underneath the user's cursor.
  void setMutedTracks(std::uint64_t mask) noexcept {
    mutedTracks_.store(mask, std::memory_order_relaxed);
  }
  [[nodiscard]] std::uint64_t mutedTracks() const noexcept {
    return mutedTracks_.load(std::memory_order_relaxed);
  }
  // Takes the track index as the model gives it. An `int` parameter here produced conversion
  // warnings at every call site, because a track index is unsigned everywhere it comes from.
  [[nodiscard]] bool isTrackMuted(std::size_t track) const noexcept {
    return track < 64 && (mutedTracks() & (std::uint64_t{1} << track)) != 0;
  }

  // How much of the inferred modulation depth to apply, as a percentage. The depths are the one
  // inference in this file - the operands are documented but what the driver does with them is not -
  // so the one number that could be wrong is adjustable WITHOUT A REBUILD, which is the only way
  // anyone can settle it by listening. 0 disables modulation entirely and is a useful A/B.
  void setModulationScale(int percent) noexcept {
    modulationScale_.store(std::clamp(percent, 0, 400), std::memory_order_relaxed);
  }
  [[nodiscard]] int modulationScale() const noexcept {
    return modulationScale_.load(std::memory_order_relaxed);
  }

  // Per-track mixer overrides, -1 meaning "the song decides". Nothing changes until the user moves a
  // control, so a song's own volume and pan events are left alone by default.
  //
  // Atomic and lock-free, for the same reason as the mute mask: the interface thread writes these
  // while the audio thread reads them at every note-on, and a mixer move must not rebuild the Player,
  // because rebuilding restarts the song underneath the user's cursor.
  static constexpr int kMixerTracks = 64;
  void setTrackGain(int track, int gain) noexcept {
    if (track >= 0 && track < kMixerTracks) {
      gainOverride_[track].store(gain, std::memory_order_relaxed);
    }
  }
  void setTrackPan(int track, int pan) noexcept {
    if (track >= 0 && track < kMixerTracks) {
      panOverride_[track].store(pan, std::memory_order_relaxed);
    }
  }
  [[nodiscard]] int trackGain(int track) const noexcept {
    return (track >= 0 && track < kMixerTracks) ? gainOverride_[track].load(std::memory_order_relaxed)
                                                : -1;
  }
  [[nodiscard]] int trackPan(int track) const noexcept {
    return (track >= 0 && track < kMixerTracks) ? panOverride_[track].load(std::memory_order_relaxed)
                                                : -1;
  }

  [[nodiscard]] double totalSeconds() const noexcept {
    // The declared window when there is one, because that - not the sequence's own end - is how long
    // the file says the song should play. A transport showing the wrong total is a transport the user
    // cannot trust.
    if (windowLengthFrames_ > 0) {
      return static_cast<double>(windowLengthFrames_ + fadeFrames_) /
             static_cast<double>(sampleRate_);
    }
    return totalSeconds_;
  }

  // Position of the audio cursor, in output frames. Safe to read from the UI thread while the
  // device thread renders — this is what a playhead must follow, rather than a timer that drifts
  // away from what is actually being heard.
  [[nodiscard]] std::uint64_t positionFrames() const noexcept {
    return framesRendered_.load(std::memory_order_relaxed);
  }
  [[nodiscard]] double positionSeconds(unsigned sampleRate) const noexcept {
    return static_cast<double>(positionFrames()) / static_cast<double>(sampleRate);
  }
  [[nodiscard]] std::uint64_t totalFrames() const noexcept { return totalFrames_; }
  [[nodiscard]] std::uint64_t framesRendered() const noexcept { return framesRendered_; }
  // WHICH HARDWARE CHANNELS ARE SOUNDING, one bit per SPU voice (24 used on PS1, up to 48 on the
  // two-core PS2 profile). Written once per `render` from
  // `Voice::audible()` — the hardware's own test — so it reports the VOICES rather than the tracks: a track
  // whose note has been released still lights its channel while the envelope decays, and a voice stolen by
  // another track lights the channel that is actually sounding.
  //
  // Atomic because the render thread writes it and the interface thread reads it, the same reason
  // `framesRendered_` is.
  [[nodiscard]] std::uint64_t soundingVoices() const noexcept {
    return soundingVoices_.load(std::memory_order_relaxed);
  }
  // A VOICE'S ENVELOPE LEVEL, 0..32767. Published with the mask, one entry per SPU voice, so the transport's
  // oscillators can show HOW LOUD each channel is rather than merely on or off — a light tells you a channel is
  // in use, a meter tells you what it is doing. Relaxed ordering for the same reason as the mask: a meter one
  // frame stale is invisible, and the alternative is a lock on the audio path.
  [[nodiscard]] std::uint16_t voiceLevel(std::size_t voice) const noexcept {
    return voice < voiceLevels_.size() ? voiceLevels_[voice].load(std::memory_order_relaxed) : 0;
  }
  [[nodiscard]] std::uint16_t voiceVolLevel(std::size_t voice) const noexcept {
    return voice < voiceVolLevels_.size() ? voiceVolLevels_[voice].load(std::memory_order_relaxed) : 0;
  }
  [[nodiscard]] std::uint16_t voiceFullLevel(std::size_t voice) const noexcept {
    return voice < voiceFullLevels_.size() ? voiceFullLevels_[voice].load(std::memory_order_relaxed) : 0;
  }
  // A VOICE'S CURRENT PER-SIDE VOLUME as written into its volume registers, 0..kVolumeUnity.
  //
  // WHY THIS EXISTS. The 0xF6/0xF7 overlay balance is a VOLUME effect, not an envelope one: it rides the
  // two layers' volume registers against each other while both envelopes carry on unchanged. So
  // `voiceLevel` above cannot see it at all - it reports the ENVELOPE, which the crossfade never touches
  // - and without a read of the registers there was no way to tell "the crossfade is not running" from
  // "the crossfade is running and simply inaudible". The MCP server offers no volume trajectory either
  // (its tools are open_song, list_voices, top_sliding_voice and pitch_trajectory), so the measurement
  // had to come from this side. Added to measure the fault rather than argue about it.
  [[nodiscard]] std::uint16_t voiceVolume(std::size_t voice) const noexcept {
    if (voice >= chip_.voices.size()) return 0;
    return static_cast<std::uint16_t>(chip_.voices[voice].volumeLeft.level);
  }

  // ---- DYNAMIC CHANNEL ENGAGEMENT (docs/83 §3, §4) ----------------------------------------------
  // WHAT THE VU METERS READ IN DYNAMIC MODE, one record per voice: whether an allocator holds it, its
  // priority (the live envelope level — the same quantity the fallback rule compares), which track it
  // is serving, and how often it has been taken from another track since playback started. Published by
  // the render thread and read by the UI, so the same relaxed-ordering argument as `soundingVoices()`
  // applies: a meter one frame stale is invisible, and the alternative is a lock on the audio path.
  struct VoiceStatus {
    bool engaged = false;
    std::uint16_t level = 0;
    std::uint8_t track = 0xFF;  // 0xFF = not serving any track
    std::uint32_t steals = 0;
  };
  [[nodiscard]] VoiceStatus voiceStatus(std::size_t voice) const noexcept;
  // The voice the allocator currently gives `track`, or 0xFF when the track is sounding on none. In
  // OneToOne mode this is the fixed mapping; in LowestPriority it changes per note (that is the stagger).
  [[nodiscard]] std::uint8_t voiceOfTrack(std::size_t track) const noexcept;
  // Notes the allocator could not place (every voice busy and no stealable priority). Non-zero is
  // audible loss and the UI shows it; zero in every OneToOne session.
  [[nodiscard]] std::uint32_t dynamicDrops() const noexcept {
    return dynamicDrops_.load(std::memory_order_relaxed);
  }
  // How many note-offs the cue builder moved to the pedal-up tick because the sustain flag was ON.
  [[nodiscard]] std::uint32_t sustainDeferredOffs() const noexcept {
    return sustainDeferredOffs_;
  }
  // THE SUSTAIN GATE AT RENDER TIME. Held voices are tracked here, so turning this off releases the
  // notes the pedal was holding and every later note-off applies at its own frame. No rebuild involved.
  // The user-facing switch is the effect rack's Sustain page, whose ON/OFF nodes are the pedal events.
  void setSustainEnabled(bool enabled) noexcept { sustainEnabled_ = enabled; }
  // The policy this Player is running, so a caller can say which mode the meters reflect.
  [[nodiscard]] config::ChannelAllocation allocationPolicy() const noexcept { return allocationPolicy_; }
  // A CHECK SEAM: which effects this Player is running and whether they produced output. The Song List
  // preview sandbox is a Player the SHELL constructs, so "the preview plays no echo" can be a fact about the
  // model (state absent), about the render (present but never audible - no routing send, or zero volume) or
  // about the shell (a Player built without the model's state). The preview check reads this to tell them
  // apart; nothing in the render path branches on it.
  [[nodiscard]] std::string effectsDebugSummary() const;

  // WHICH CHIP VOICE A TRACK'S OVERLAY LAYER TOOK, or kNoOverlayVoice when it has none. The index is
  // allocated at runtime, so a caller - a test, or a future indicator - cannot know it in advance.
  [[nodiscard]] std::uint8_t overlayVoiceOf(std::size_t track) const noexcept {
    return track < overlayVoiceOfTrack_.size() ? overlayVoiceOfTrack_[track] : kNoOverlayVoice;
  }
  // WHICH ARTICULATION THE LAYER PLAYS, resolved against the bank. This is the one thing the isolation
  // test could NOT check: it fed both layers the SAME synthetic articulation, so it would have passed even
  // if the layer were reading the wrong operand entirely and playing art 84 twice. If it does, the
  // crossfade becomes a volume wobble between two identical samples instead of the timbre movement docs/21
  // describes - which would sound exactly like "the crossfade isn't playing".
  [[nodiscard]] std::uint8_t overlayArticulationOf(std::size_t track) const noexcept {
    return track < overlayProgramOfTrack_.size() ? overlayProgramOfTrack_[track] : 0;
  }

  // WHICH CHIP VOICE A TRACK'S ALTERNATE VOICE TOOK (0xF8), or kNoAlternateVoice when none.
  static constexpr std::uint8_t kNoAlternateVoice = 0xFF;
  [[nodiscard]] std::uint8_t alternateVoiceOf(std::size_t track) const noexcept {
    return track < alternateVoiceOfTrack_.size() ? alternateVoiceOfTrack_[track] : kNoAlternateVoice;
  }
  [[nodiscard]] bool isAlternateOn(std::size_t track) const noexcept {
    return track < alternateOnOfTrack_.size() ? alternateOnOfTrack_[track] : false;
  }
  [[nodiscard]] std::uint8_t primaryVoiceOf(std::size_t track) const noexcept {
    return track < voiceOfTrack_.size() ? voiceOfTrack_[track] : 0xFF;
  }

  // The total number of HELD (key-on, not yet released) notes across all
  // tracks — the polyphony the player is actually sustaining. Zero in
  // monophonic mode (PS1, where the track-to-voice mapping is one-to-one and
  // voiceOfTrack_ is the whole story). Used by the FFX import test to assert
  // that a seven-note chord really does hold seven voices: with the old
  // flush-the-previous-voice behaviour, this number stayed at 1 even while
  // the chord was "playing", because each new note key-off'd the last.
  [[nodiscard]] std::size_t heldNoteCount() const noexcept {
    std::size_t n = 0;
    for (const auto& notes : activeNotesOfTrack_) n += notes.size();
    return n;
  }

  // A VOICE'S PITCH, as the register value the chip is playing at.
  //
  // WHY THIS EXISTS. Pitch effects (portamento, 0xA4 slides, tuning) were only verifiable by estimating
  // pitch from rendered audio, and that was measured to be unreliable - a zero-crossing estimate could
  // not even see a known octave change (docs/22 3.1.1). A value the player reports directly is the
  // difference between "I think this sounds right" and an assertion.
  //
  // NOTE ON LAYERS: indexed by VOICE, not by track, exactly like voiceLevel(). Once a track can own more
  // than one voice (docs/22 3.4) a track-indexed accessor will be needed; today the track-to-voice
  // mapping is the identity, so `voice == track` holds.
  [[nodiscard]] std::uint16_t voicePitch(std::size_t voice) const noexcept {
    return voice < voicePitches_.size() ? voicePitches_[voice].load(std::memory_order_relaxed)
                                        : static_cast<std::uint16_t>(0);
  }
  // ---------------------------------------------------------------------------
  // THE CUE TRACE (docs/47): what this player emitted, frame-stamped
  // ---------------------------------------------------------------------------
  //
  // WHY IT EXISTS. Everything the transport shows is a CURRENT value — position, level, pitch — and none of
  // it can answer "this note cut off early", which is a question about the ORDER and TIMING of emissions.
  // The application's MCP server (`akseq_cue_log`, docs/47 §3.1) needs the emission history, and it needs it
  // without adding a branch, an allocation or a lock to the path that renders audio.
  //
  // THE CONTRACT, and it is deliberately narrow:
  //   * the ring is PREALLOCATED in the constructor, and recording is OFF until `startCueTrace()` is called;
  //   * `recordCue` is called from the RENDER thread only, and only while recording is on — it does an
  //     atomic load, a bounded index, plain stores into one slot, and a release store of the head. No
  //     allocation, no lock, no syscall. That is the whole audio-path cost of this feature;
  //   * `peekCues` is called from ANOTHER thread (the MCP server marshals it to the GUI thread) and copies
  //     out records that are already complete. It is safe because the writer only ever moves forward and the
  //     ring is far larger than the number of cues that can be emitted between two polls;
  //   * `kind` is the numeric value of `CueKind` — stable, and load-bearing: the MCP tool reports it and a
  //     test asserts on it. `cueKindName()` maps it for human output.
  //
  // A record's `frame` is the OUTPUT frame the cue was applied at, not the tick it was decoded from. Those
  // differ once a song changes tempo or repeats a counted loop, and the frame is the one that aligns with the
  // audio.
  struct CueRecord {
    std::uint64_t frame = 0;          // output frame the cue was applied at
    std::uint8_t kind = 0;            // numeric CueKind
    std::uint8_t track = 0;           // 0-based track
    std::uint8_t voice = 0xFF;        // the chip voice this track's cue landed on, 0xFF = none
    std::uint8_t flags = 0;           // bit 0: the cue was a slur (no re-key)
    std::int32_t a = 0;               // key / program / value — the cue's own `a`
    std::int32_t b = 0;               // the cue's own `b` (end frame for NoteOff, volume for Pan, ...)
    // THE VOICE'S REGISTERS AS THEY STOOD IMMEDIATELY AFTER THE CUE WAS APPLIED. This is what makes one log
    // serve both `akseq_cue_log` (intent) and `akseq_spu_log` (the hardware view) without a second funnel:
    // a divergence between `a`/`b` and these values is exactly the class of defect the two-view split exists
    // to expose.
    //
    // THE TWO ADSR HALF-WORDS, not a decoded struct and not a packed 32-bit word. The SPU takes ADSR as two
    // 16-bit writes (docs: `EnvelopeRegister`, core/include/akseq/chip/spu_adsr.h:82-100 — "Split the 32-bit
    // register word as the SPU does"), so reporting the two writes is reporting what was written. Decoding
    // them into shifts and steps would be this tool's interpretation, and a tool that interprets the value it
    // is supposed to observe cannot be the evidence for a disagreement about it.
    std::uint16_t adsrLow = 0;        // 1F801C08h + N*10h: attack/decay/sustain-level
    std::uint16_t adsrHigh = 0;       // 1F801C0Ah + N*10h: sustain/release
    std::uint16_t pitch = 0;          // the voice's pitch register
    std::int16_t volumeLeft = 0;      // the voice's left volume register level
    std::int16_t volumeRight = 0;     // the voice's right volume register level
    std::uint16_t envelopeLevel = 0;  // the envelope's level at this instant, 0..32767
  };

  static constexpr std::size_t kCueTraceCapacity = 8192;
  // How many records one `peekCues` call may return. A caller polls; it does not drag the whole ring.
  static constexpr std::size_t kCueTraceMaxRead = 4096;

  // Turn recording on, allocating the ring on first use. Called on the GUI thread, typically once, when the
  // MCP server is enabled.
  //
  // IDEMPOTENT, AND THAT IS LOAD-BEARING. It must NOT reset the counters when recording is already on,
  // because a caller's cursor is an absolute sequence number and a reset makes every previously returned
  // record eligible again — MEASURED as `akseq_cue_log` re-reporting its whole previous window: the second
  // read at `next_since` returned the first 20 records again, which at a poll boundary reads as "this note
  // plays twice". A reset is what `resetCueTrace()` is for, and only a new song may ask for one.
  void startCueTrace() {
    if (!cueTrace_) cueTrace_ = std::make_unique<std::array<CueRecord, kCueTraceCapacity>>();
    cueTraceOn_.store(true, std::memory_order_release);
  }
  // START OVER: drop every record and reset the sequence to zero. For a LOAD, where the old records belong
  // to a song that is no longer loaded. After this, a caller must also reset its cursor to 0 — which is why
  // the tool reports `total_recorded` beside `next_since`, so a caller can see that the sequence went
  // backwards rather than silently reading a stale window.
  void resetCueTrace() {
    if (!cueTrace_) cueTrace_ = std::make_unique<std::array<CueRecord, kCueTraceCapacity>>();
    cueTraceSeq_.store(0, std::memory_order_relaxed);
    cueTraceOn_.store(true, std::memory_order_release);
  }
  void stopCueTrace() noexcept { cueTraceOn_.store(false, std::memory_order_release); }
  [[nodiscard]] bool cueTracing() const noexcept {
    return cueTraceOn_.load(std::memory_order_acquire);
  }
  // Total cues recorded since `startCueTrace`, for a caller's cursor arithmetic.
  [[nodiscard]] std::uint64_t cueTraceSeq() const noexcept {
    return cueTraceSeq_.load(std::memory_order_acquire);
  }
  // Copy up to `max` records that have NOT yet been returned. `cursor` is an absolute sequence number: pass
  // 0 to start from the oldest record still retained (which sets `skipped` to what had already aged out),
  // then feed the returned `next` back in. Returns the number of records written to `out`.
  //
  // `skipped` — records that were in the ring's lifetime but are no longer retained — is an OUTPUT rather
  // than a silent gap: docs/47 §3.1 requires aged-out records to be reported, not dropped.
  std::size_t peekCues(std::uint64_t cursor, CueRecord* out, std::size_t max,
                       std::uint64_t* next, std::uint64_t* skipped) const noexcept;

  // ---------------------------------------------------------------------------
  // THE MODULATION TRAJECTORY
  // ---------------------------------------------------------------------------
  //
  // WHAT IT IS FOR. "The vibrato is wrong" is a question about a WAVEFORM OVER TIME, and neither the cue log
  // nor a snapshot can answer it: the cue says "vibrato armed, depth 10, shape 6" and the log then contains
  // nothing until the note ends. This is the missing middle — the pitch and volume registers as the
  // modulation actually moved them, one record per step.
  //
  // A SEPARATE RING FROM THE CUE TRACE, deliberately. A modulation step costs one record PER TRACK PER STEP
  // (five per second per sounding track), which is two orders of magnitude denser than the cue stream; sharing
  // one ring would let a vibrato flush every note-on out of the window a diagnosis needs.
  struct ModRecord {
    std::uint64_t frame = 0;
    std::uint16_t pitch = 0;          // the voice's pitch register after this step
    std::uint8_t track = 0;
    std::uint8_t voice = 0xFF;
    // WHICH MODULATORS ARE ACTUALLY MOVING THIS TRACK, so a caller can tell a vibrato from a tremolo from a
    // pitch slide without re-deriving it from the register values (which cannot distinguish a tremolo from a
    // fader move).
    bool vibrato = false;
    bool tremolo = false;
    bool pitchSlide = false;
    bool panLfo = false;
    std::int16_t volumeLeft = 0;
    std::int16_t volumeRight = 0;
  };

  static constexpr std::size_t kModTraceCapacity = 8192;

  // Same contract as `startCueTrace`: idempotent, with `resetModTrace` for the load case.
  void startModTrace() {
    if (!modTrace_) modTrace_ = std::make_unique<std::array<ModRecord, kModTraceCapacity>>();
    modTraceOn_.store(true, std::memory_order_release);
  }
  void resetModTrace() {
    if (!modTrace_) modTrace_ = std::make_unique<std::array<ModRecord, kModTraceCapacity>>();
    modTraceSeq_.store(0, std::memory_order_relaxed);
    modTraceOn_.store(true, std::memory_order_release);
  }
  void stopModTrace() noexcept { modTraceOn_.store(false, std::memory_order_release); }
  [[nodiscard]] bool modTracing() const noexcept {
    return modTraceOn_.load(std::memory_order_acquire);
  }
  // Same cursor contract as `peekCues`: absolute sequence numbers, aged-out records reported in `skipped`.
  std::size_t peekModulation(std::uint64_t cursor, ModRecord* out, std::size_t max,
                             std::uint64_t* next, std::uint64_t* skipped) const noexcept;
  // The modulation step, in output frames. `why_silent` and a pitch trace both need it: a value that moves
  // once per 64 frames is quantised, and a caller that assumed per-frame movement would read aliasing as
  // noise. Defined here because the render loop's `% kModulationStep` test is the authority.
  static constexpr std::uint64_t kModulationStepFrames = 64;

  [[nodiscard]] std::uint64_t notesTriggered() const noexcept { return notesTriggered_; }
  // How many note-offs the render applied. A SLUR IS ONE VOICE, so a slurred pair must end ONCE: the
  // note being bent away from has its note-off retargeted to the end of the chain rather than being left
  // to fire. Without this counter the difference is inaudible to a test that only counts note-ONS, which
  // is how the cut below shipped.
  [[nodiscard]] std::uint64_t notesEnded() const noexcept { return notesEnded_; }
  // Notes played through a drum kit rather than as a pitched instrument. Counted so "drums work"
  // can be checked rather than assumed - a drum path that silently falls through sounds plausible
  // and is wrong.
  [[nodiscard]] std::uint64_t drumNotesTriggered() const noexcept { return drumNotes_; }
  [[nodiscard]] std::size_t drumKitsFound() const noexcept { return drumKits_.size(); }
  [[nodiscard]] std::uint64_t cuesApplied() const noexcept { return cuesApplied_; }
  // HOW MANY TRACKS CURRENTLY SOUND ON TWO VOICES. "Twice the channels" as a number, and what the
  // overlay tests assert on rather than re-deriving the allocation for themselves.
  //
  // IT COUNTS LAYERS THAT ARE OPEN, NOT VOICES THAT ARE RESERVED, and the first version got that wrong.
  // It tested `overlayVoiceOfTrack_` alone, so a layer released by 0xF5 still counted - and the test's
  // section [5] reported "0xF5 released the layer: FAIL" for what turned out to be a fault in this
  // accessor rather than in the release. The two states are genuinely different, and the difference is
  // deliberate: the VOICE stays allocated across an 0xF5/0xF4 pair so that a re-arm lands on the SAME
  // channel instead of hopping, while the LAYER only sounds while 0xF4 is in force. This accessor
  // answers the audible question - how many are sounding - and `overlayVoiceOfTrack_` answers the
  // allocation question for anyone who needs that one instead.
  [[nodiscard]] std::size_t overlayLayersOpen() const noexcept {
    std::size_t n = 0;
    for (std::size_t i = 0; i < overlayVoiceOfTrack_.size() && i < overlayOnOfTrack_.size(); ++i) {
      if (overlayOnOfTrack_[i] && overlayVoiceOfTrack_[i] != kNoOverlayVoice) ++n;
    }
    return n;
  }
  // 0xF4 events that found no free voice. Non-zero means the song asked for more layers than the SPU's
  // 24 voices allow, which is a genuine hardware limit rather than a fault - but it has to be visible.
  [[nodiscard]] std::uint64_t overlayVoicesRefused() const noexcept { return overlayVoicesRefused_; }
  [[nodiscard]] double effectiveBpm() const noexcept { return bpm_; }

  // ---------------------------------------------------------------------------
  // The tempo map
  // ---------------------------------------------------------------------------
  //
  // 16 of the 90 FF7 songs change tempo mid-song, and the shapes are musical: 203 "Good Night, Until
  // Tomorrow!" is a ritardando (61.1 -> 51.9 BPM over ten steps), 204 "On That Day, 5 Years Ago" an
  // accelerando-decelerando swell, 201 "Main Theme" a four-step flourish. Playing those from the
  // first tempo alone is not a small error: every cue after the first change lands at the wrong time,
  // so the song drifts further out of time the longer it plays.
  //
  // A tick is therefore no longer convertible to a frame by multiplying. `frameAtTick` integrates the
  // map and `tickAtFrame` inverts it, and everything that schedules or reports a position uses those.
  struct TempoPoint {
    std::int32_t tick = 0;
    double secondsPerTick = 0.0;
    double bpm = 120.0;
    std::uint64_t startFrame = 0;
    double startSeconds = 0.0;
  };

  [[nodiscard]] const std::vector<TempoPoint>& tempoMap() const noexcept { return tempoMap_; }
  // THE EXPANDED TIMELINE: the song as this player actually renders it, with every counted
  // `0xC8`..`0xC9` loop unrolled. Published because the EDITOR has to draw the same axis the audio
  // plays on — the transport, `secondsAtTick` and every cue position are in this time, so a view that
  // drew `Track::events` directly put its playhead where the notes were not as soon as the song passed
  // its first repeat. It is the walk's own output rather than a recomputation, so the picture cannot
  // disagree with the sound about how many times a phrase plays.
  [[nodiscard]] const ExpandedTimeline& timeline() const noexcept { return timeline_; }
  [[nodiscard]] std::uint64_t frameAtTick(std::int32_t tick) const noexcept;
  [[nodiscard]] std::int32_t tickAtFrame(std::uint64_t frame) const noexcept;
  // THE PLAYHEAD'S SUB-TICK POSITION. `tickAtFrame` computes exactly this value and then truncates it
  // to a whole tick — right for scheduling a note, wrong for drawing a bar: at a working zoom one tick
  // is several pixels, so a bar fed whole ticks steps in visible jumps no matter how evenly it is
  // polled. Same tempo map, same segment search, without the truncation.
  [[nodiscard]] double tickAtFrameF(double frame) const noexcept;
  [[nodiscard]] double secondsAtTick(std::int32_t tick) const noexcept;
  // The tempo in force at a position, which is what a transport should show while playing.
  [[nodiscard]] double bpmAtTick(std::int32_t tick) const noexcept;
  // The loop range in ticks, so a front end can draw it and say whether looping is on.
  [[nodiscard]] bool hasLoop() const noexcept { return loopEndTick_ > loopStartTick_; }
  [[nodiscard]] std::int32_t loopStartTick() const noexcept { return loopStartTick_; }
  [[nodiscard]] std::int32_t loopEndTick() const noexcept { return loopEndTick_; }
  [[nodiscard]] bool looping() const noexcept { return loopEnabled_; }
  // The "normal end-loop" request, independent of the source's loop policy: `setLooping(false)` is the
  // transport's Loop toggle OFF, and it must stay OFF when the Markers tab later turns following back
  // on. Kept so the two switches compose instead of overwriting each other.
  void setLooping(bool on) noexcept {
    loopRequested_ = on;
    loopEnabled_ = loopRequested_ && followSongLoops_ && hasLoop();
  }
  // THE MARKERS-TAB POLICY (docs/175 WP-H): follow the imported song's own loop jumps.
  void setFollowSongLoops(bool on) noexcept {
    followSongLoops_ = on;
    loopEnabled_ = loopRequested_ && followSongLoops_ && hasLoop();
  }
  [[nodiscard]] bool followSongLoops() const noexcept { return followSongLoops_; }
  // How many times playback has wrapped onto the loop. Counted rather than inferred: two windows of
  // a repeating song correlate whether or not the loop ran, so audio similarity cannot prove this.
  [[nodiscard]] const std::optional<akseq::play::AkaoBank::PwmPulse>& pwmPulse() const noexcept {
    return pwmPulse_;
  }
  void setPwmPulseSettings(double dutyMin, double dutyMax, double lfoHz, double updateHz) noexcept {
    if (!pwmPulse_.has_value()) return;
    pwmPulse_->dutyMin = dutyMin;
    pwmPulse_->dutyMax = dutyMax;
    pwmPulse_->lfoHz = lfoHz;
    pwmPulse_->updateHz = updateHz;
  }
  [[nodiscard]] std::uint64_t loopCount() const noexcept { return loopCount_; }
  [[nodiscard]] std::size_t voiceCount() const noexcept { return tracks_; }
  // The articulation a track is currently using, which is what a front end needs to label a channel
  // row with the instrument's NAME rather than its number. Live rather than a first-program scan: a
  // song changes program mid-track (0xA1 fires 1635 times across the FF7 set) and the label should
  // follow what is sounding. Returns 0 for an unknown track.
  [[nodiscard]] std::uint8_t programOfTrack(std::size_t track) const noexcept {
    return track < programOfTrack_.size() ? programOfTrack_[track] : 0;
  }
  // The articulation the track DECLARES, from its first program change, for labelling a track list
  // before anything has played.
  //
  // This has to be a SEPARATE value rather than a seed for programOfTrack: that one drives the audio -
  // it selects the articulation, and its ADSR fields and sample are applied to the voice at note-on -
  // so filling it in for display would change what you hear before the song's own first 0xA1.
  // A track list wants to know what a track IS; the render wants to know what is SOUNDING.
  // WHAT THE TRACK IS CURRENTLY PLAYING, which is not what it declared.
  //
  // `declaredProgramOfTrack` above answers "what instrument IS this track", from its first program
  // change, and is deliberately stable. The user asked for the other question: "make the instrument
  // names in the track list dynamically change when the patch changes" - and 0xA1 fires 1635 times
  // across the FF7 set, so a track that changes instrument is the common case, not the odd one.
  //
  // This returns the program in force at the CURRENT playback position. Before the song starts it is
  // 0, because nothing has loaded yet; that is honest rather than a guess.
  [[nodiscard]] std::uint8_t soundingProgramOfTrack(std::size_t track) const noexcept {
    return track < programOfTrack_.size() ? programOfTrack_[track] : 0;
  }
  // THE BANK ROW a program resolves to, using the same programMap lookup the note-on path uses.
  // A bridged sequence names rows, while a source-dialect bank names programs; this accessor lets
  // the Song List preview check that its sandbox Player was handed the same bridged bank as the
  // session (the SNESMOD preview resolved its remapped kick program to the wrong sample without it).
  [[nodiscard]] std::size_t articulationRowForProgram(int program) const noexcept {
    return bank_ != nullptr ? bank_->articulationForProgram(program) : 0;
  }
  [[nodiscard]] int liveGainOfTrack(std::size_t track) const noexcept {
    if (track >= gainOfTrack_.size()) return 100;
    return std::clamp(static_cast<int>(gainOfTrack_[track] * 127 / 0x3FFF), 0, 127);
  }
  [[nodiscard]] int livePanOfTrack(std::size_t track) const noexcept {
    if (track >= panOfTrack_.size()) return 64;
    return std::clamp(static_cast<int>(panOfTrack_[track]), 0, 127);
  }

  [[nodiscard]] std::uint8_t declaredProgramOfTrack(std::size_t track) const noexcept {
    return track < declaredProgram_.size() ? declaredProgram_[track] : 0;
  }
  [[nodiscard]] bool isTrackNoAttack(std::size_t track) const noexcept {
    return track < noAttackOfTrack_.size() && noAttackOfTrack_[track];
  }
  // Which bank is in use, for a status line: "FF7" or "preview".
  [[nodiscard]] const char* bankName() const noexcept { return bank_ ? "FF7 sample bank" : "preview"; }
  // THE MODULATION THE RENDER HOLDS FOR A TRACK, in the units the render uses: rates in Hz, depths in
  // sixteenths of a semitone (vibrato) or of full scale (tremolo). `armed` is what is IN FORCE — a song
  // whose 0xB4 was followed by 0xB6 reports `vibrato = false`, which is the first question "the vibrato is
  // wrong" has to answer. Getters rather than the struct itself: `Modulation` is defined deep in the private
  // section with the reasoning for each field, and exposing the storage type would mean moving that comment
  // block or duplicating it — so the debug seam reads the six values it reports and nothing more.
  [[nodiscard]] double vibratoRateHzOf(std::size_t track) const noexcept {
    if (track >= modulation_.size()) return 0.0;
    return modulation_[track].vibrato ? modulation_[track].vibratoRateHz : 0.0;
  }
  [[nodiscard]] double vibratoDepthOf(std::size_t track) const noexcept {
    if (track >= modulation_.size()) return 0.0;
    return modulation_[track].vibrato ? modulation_[track].vibratoDepth : 0.0;
  }
  [[nodiscard]] bool vibratoArmedOf(std::size_t track) const noexcept {
    return track < modulation_.size() && modulation_[track].vibrato;
  }
  [[nodiscard]] double tremoloRateHzOf(std::size_t track) const noexcept {
    if (track >= modulation_.size()) return 0.0;
    return modulation_[track].tremolo ? modulation_[track].tremoloRateHz : 0.0;
  }
  [[nodiscard]] double tremoloDepthOf(std::size_t track) const noexcept {
    if (track >= modulation_.size()) return 0.0;
    return modulation_[track].tremolo ? modulation_[track].tremoloDepth : 0.0;
  }
  [[nodiscard]] bool tremoloArmedOf(std::size_t track) const noexcept {
    return track < modulation_.size() && modulation_[track].tremolo;
  }

  // ---- WHAT A DEBUG SEAM NEEDS AND THE TRANSPORT DOES NOT (docs/47 §3.1 `akseq_snapshot`) -----------
  //
  // `akseq_snapshot` reports per-track values the transport never shows: the vibrato a track has ARMED,
  // the key it last keyed, and the ADSR fields the sequence has edited. Each of these exists as a private
  // member already; these are read-only doors onto them, so the snapshot cannot invent a second state
  // model. All three are GUI-thread reads of render-thread-written fields, which is the same contract
  // every other accessor here has and the same one `liveGainOfTrack` documents.

  // THE KEY THIS TRACK LAST KEYED ON, or -1 when it has not keyed since the song started. The note NAME is
  // deliberately not computed here: naming a key needs the bank's articulation, so the caller that has the
  // bank does it.
  [[nodiscard]] int currentKeyOfTrack(std::size_t track) const noexcept {
    return track < lastNoteKeyOfTrack_.size() ? lastNoteKeyOfTrack_[track] : -1;
  }
  // The ADSR fields in force for a track, or nullptr for a track that does not exist. An ARRAY rather than
  // eight getters because the sequence edits these one field at a time (0xAD..0xB2) and a caller comparing
  // two snapshots wants the whole register, not eight round trips.
  [[nodiscard]] const std::array<std::uint8_t, 8>* adsrOfTrack(std::size_t track) const noexcept {
    return track < adsrOfTrack_.size() ? &adsrOfTrack_[track] : nullptr;
  }

  // Ask the player to restart from the beginning. Safe to call from the UI thread while the device
  // thread is rendering: the request is honoured by the render thread, so nothing is mutated
  // underneath a render in progress.
  void rewind() noexcept { rewindRequested_.store(true, std::memory_order_relaxed); }

  // LET THE SOUND FINISH INSTEAD OF CUTTING IT. Every voice is released - so its own ADSR release runs -
  // and the render is extended by `seconds` so the SPU reverb decays into those frames.
  //
  // This exists because stopping the audio device outright is a guillotine: the reverb has a tail
  // measured in hundreds of milliseconds and it was being truncated at zero, which is what made stop and
  // pause sound like a switch rather than an ending. A REQUEST, like rewind(): the render thread applies
  // it, because releasing voices from the UI thread would race the thread that owns them.
  void setReverbBypassed(bool bypassed) noexcept {
    reverbBypassed_.store(bypassed, std::memory_order_relaxed);
  }
  [[nodiscard]] bool reverbBypassed() const noexcept {
    return reverbBypassed_.load(std::memory_order_relaxed);
  }
  void setReverbSoloed(bool soloed) noexcept {
    reverbSoloed_.store(soloed, std::memory_order_relaxed);
  }
  [[nodiscard]] bool reverbSoloed() const noexcept {
    return reverbSoloed_.load(std::memory_order_relaxed);
  }
  // WHETHER THE SONG'S OWN REVERB IS ON, before bypass/solo - the state the music's `0xC2`/`0xC3` cues
  // set. Exposed for a headless check because this is the value that used to be decided by the LAST
  // reverb command in tick order across all tracks (the FF4 per-channel defect, docs/31): a check renders
  // a converted song past its final echo command and asserts this is true, which is what the old
  // conversion could not produce. The render thread owns the value; a check reads it single-threaded
  // after a render, which is the only way it may be read.
  [[nodiscard]] bool songReverbEnabled() const noexcept { return songReverbEnabled_; }
  // WHETHER A TRACK'S ECHO SEND IS ON, i.e. its own EON bit - the per-channel half of the reverb that
  // `songReverbEnabled` deliberately reduces to an OR. Exposed for the FF4 check that renders past The
  // Final Battle's EchoOffs: the four channels that sent `0xEB` must read false while the two that
  // never did must still read true, which no single global flag can report. Render thread owns the
  // value; a check reads it single-threaded after a render, like `songReverbEnabled` above.
  [[nodiscard]] bool trackReverbSend(std::size_t track) const noexcept {
    return track < reverbOnOfTrack_.size() && reverbOnOfTrack_[track];
  }
  // THE SESSION'S MATERIAL FLAGS, for a preview/self-test that must prove it built the SAME Player the
  // main load does. Both are derived from the SOURCE in the shell (a Square-PS2 import is polyphonic and
  // runs the SPU2 rooms; a PS1/SNES source does neither), and a preview that forgets them plays a
  // different song (measured: the FFX Song List preview played only the right channel with reverb
  // until the preview branch carried these flags; docs/144 §144.13).
  [[nodiscard]] bool polyphonicTracksEnabled() const noexcept { return polyphonicTracks_; }
  [[nodiscard]] bool spu2ReverbActive() const noexcept {
    return useSpu2Reverb_ && spu2Reverbs_ != nullptr;
  }
  // THE SPU2 ROOMS THIS SESSION RUNS (per-core reverb, item 5). Core 0 is voices 0..23, core 1 is
  // voices 24..47; each unit is configured from the FFX driver's own measured area window
  // (kFfxSpu2ReverbConfigs) and fed that core's wet send bus. Returns null under a PS1 session
  // (`useSpu2Reverb == false`), whose only room is the PS1 unit - so a caller can tell which
  // architecture the session is running rather than assuming.
  //
  // Verification and dialog access: `spu2ReverbConfig` is the configuration actually in force
  // (ESA/EEA/span, coefficients, EVOLL/EVOLR), and the wet energy is what the unit has emitted
  // since it was configured. Read single-threaded after a render, like the reverb getters above.
  [[nodiscard]] const chip::spu::Spu2ReverbConfig* spu2ReverbConfig(std::size_t core) const noexcept {
    return spu2Reverbs_ != nullptr && core < spu2Reverbs_->size() ? (*spu2Reverbs_)[core].config()
                                                                   : nullptr;
  }
  [[nodiscard]] double spu2ReverbWetEnergy(std::size_t core) const noexcept {
    return spu2Reverbs_ != nullptr && core < spu2Reverbs_->size() ? (*spu2Reverbs_)[core].wetEnergy()
                                                                  : 0.0;
  }

  void releaseAllVoices(double seconds) noexcept {
    ringOutSeconds_.store(seconds, std::memory_order_relaxed);
    ringOutRequested_.store(true, std::memory_order_relaxed);
  }
  [[nodiscard]] bool ringingOut() const noexcept { return ringOutActive_.load(std::memory_order_relaxed); }
  // THE RATE THIS PLAYER RENDERS AT, fixed at construction from `PlayerOptions::sampleRate`. A caller that
  // feeds these samples to a device must use the same rate, because the two cannot negotiate: a Player built
  // for 48000 whose PCM is consumed at 44100 plays 8.84 % slow and flat. Exposed so a check can assert that
  // a preview player agrees with the engine's output rate instead of trusting the call site that built it -
  // the Song List preview hard-coded 48000 and was audibly slow whenever the configured output was 44100.
  [[nodiscard]] unsigned sampleRate() const noexcept { return sampleRate_; }
  // How long this player will render for, which a ring-out extends. Distinct from totalSeconds(), which
  // is the SONG's length and does not change: the extra frames are tail, not music.
  [[nodiscard]] double renderSeconds() const noexcept {
    return sampleRate_ > 0 ? static_cast<double>(totalFrames_) / sampleRate_ : 0.0;
  }

  // Seek to a tick. A REQUEST, like rewind(): the render thread applies it. Doing it from the UI
  // thread would rewrite the cue cursor and the per-track state while the device callback is reading
  // them, which is a data race dressed up as a feature.
  void seekToTick(std::int32_t tick) noexcept {
    seekRequestTick_.store(tick, std::memory_order_relaxed);
    seekRequested_.store(true, std::memory_order_relaxed);
  }

  // ---- TAKING OVER A REBUILT PLAYER'S SOUNDING STATE ---------------------------------------------------
  //
  // WHY THESE EXIST. A model edit while a song is playing rebuilds the Player, and a freshly built Player is
  // silent by construction: its seek lays the note schedule out and re-triggers NOTHING, so every note that was
  // held at the edit dies there and the user hears nothing until the next note-on — "the entire playback stream
  // goes silent until the next notes play... it needs to stay playing" (2026-11-08). The two calls below hand
  // the live render state of the outgoing Player to its successor so the next buffer continues the waveform.

  // PRIME THIS PLAYER AT AN ABSOLUTE FRAME WITHOUT RENDERING. Everything a seek does — replay the state cues
  // before the frame, place the cue cursor, silence the voices so the cursor owns what sounds — except that the
  // frame is named directly instead of through the tempo map. Frame-based because a tick is coarser than a
  // buffer: a handover has to continue the EXACT frame the outgoing Player reached, not the nearest tick.
  // Call from the render thread: it mutates the cue cursor and the per-track state.
  void primeAtFrame(std::uint64_t frame) noexcept;

  // TAKE OVER THE SOUNDING STATE OF A PLAYER THAT HAS REACHED `frame`.
  //
  // Primes THIS Player's (edited) schedule at `frame` and then moves the outgoing Player's live render state
  // over: the chip (voices, sample RAM, output stage and noise), the reverb and echo TAILS (their presets stay
  // this Player's, so an edited reverb setting is heard rather than postponed), the modulation phases and the
  // sustained pedal. After this the next render continues the outgoing waveform sample-for-sample.
  //
  // EVERY LARGE MEMBER IS SWAPPED, NOT COPIED — SPU RAM, the reverb's delay line, the echo's — so the call is
  // allocation-free and safe on the device thread.
  //
  // Returns false, and the caller must keep its crossfade fallback, when the two Players do not describe the
  // same performance layout: a dynamic-allocation session (FF8/FF9) assigns voices at run time, so carrying the
  // voices without the allocator's grants would key the wrong note off; a polyphonic session (FFX) gives one
  // source note several voices; a different track count, reverb architecture or echo presence is a different
  // song rather than an edit of this one.
  [[nodiscard]] bool handoverSoundingStateFrom(Player& donor, std::uint64_t frame) noexcept;

  // (The old `loopTick()` accessor returned a member nothing ever assigned; the loop machinery uses
  // loopStartTick_/loopEndTick_. Removed rather than left as a getter that always answered 0 -- CORE-12.)

 private:
  // Order matters: cues that share a frame are applied in this order, so Adsr sits before NoteOn — an
  // envelope change on the same tick as a note must be in force for that note, not after it. Drum
  // likewise: 0xEC switches the track onto a drum kit before the notes that use it.
  //
  // NoteOff sits BEFORE NoteOn for the same kind of reason, and it was the other way round. A note's
  // hold is `delta - 2` so its off normally lands two ticks before the next on, but not always: where
  // they coincide, NoteOn-then-NoteOff starts the new note and immediately stops it, and the line goes
  // silent from that point on. Found by a synthetic sequence that did exactly that - the level was
  // fine for the first three tenths of a second and then zero.
  enum class CueKind : std::uint8_t {
    Program, Adsr, Drum,
    // THE SUSTAIN PEDAL (model 0xE0). Inserted BEFORE the note kinds so that on a shared frame the
    // pedal state is updated before a NoteOff is applied: a note-off landing on the pedal-down tick
    // must be held, and one landing on the pedal-up tick is released by the pedal anyway.
    SustainPedal,
    // 0xF4 OverlayVoiceOn, 0xF5 OverlayVoiceOff and 0xF6/0xF7 OverlayVolumeBalance(+Fade).
    //
    // INSERTED HERE RATHER THAN APPENDED, and that is the one place in this enum where the rule below
    // is deliberately broken. The reason is in the song: Anxious Heart sends `F4 84 83` at tick 0, on
    // the SAME tick as its first chord. Appended at the end, the enum's own within-frame order would key
    // the note on BEFORE arming the overlay - and the opening chord is the effect's whole point, so the
    // first thing anyone would hear is the one note that came out with a single layer. Sitting between
    // the other control cues (Program/Adsr/Drum) and the notes is where it has to be.
    //
    // `OverlayOn` carries the SECONDARY articulation in `a`. The primary is not repeated here: it goes
    // out in the Program cue the same 0xF4 already emits, so this cue only ever opens the second voice.
    // `OverlayBalance` carries the balance, 0..127.
    //
    // Off BEFORE On, and this is the whole reason the feature was still silent in the application after
    // everything else about it verified. Anxious Heart sends `F5` then `F4 84 83` ON THE SAME TICK - the
    // off is emitted first, immediately followed by the on - and both land on frame 0. With On ordered
    // first, the two applied in that order and the layer was armed and then INSTANTLY DISARMED, so the
    // song sounded five voices while `overlayLayersOpen()` still said 1 and every synthetic test passed.
    // It is the identical trap documented above for NoteOff/NoteOn: where the pair coincides, the "off"
    // must be applied first or the "on" is undone in the same frame. The synthetic tests missed it
    // because they put the F5 at tick 24, which is a case the song never exercises.
    OverlayOff, OverlayOn, OverlayBalance,
    AlternateVoiceOff, AlternateVoiceOn,
    // VOLUME AND PAN COME BEFORE THE NOTES, because a note-on LATCHES both of them from the track's
    // state (`apply()`'s NoteOn case reads `gainOfTrack_` and `panOfTrack_`). They used to sit after
    // `NoteOn`, which is a one-note-late every time a sequence writes the control on the same tick as
    // the note it applies to - and that is exactly how FF4 writes a pan. The user's report: "It doesn't
    // sound like the panning is taking effect before a note starts, so later in the song when it
    // bounces between the right and left speakers, it bounces out of order" (The Final Battle, whose
    // converted stream is `AA Pan 110`, `Note`, `AA Pan 17`, `Note`, ... on consecutive ticks). The
    // note attacks with the PREVIOUS pan and the new one is stored for the next note, so the L/R
    // alternation arrives shifted by one note. Volume had the same ordering but was inaudible because
    // its cue also rewrites the sounding voice in the same frame; Pan did not, so it was heard.
    //
    // `NoteOff` still precedes `NoteOn`, for the reason spelled out above.
    Volume, Pan, NoteOff, NoteOn, Tempo,
    // Modulation. Appended rather than inserted: the enum order IS the within-frame application
    // order, and the note ordering above it is deliberate and load-bearing.
    //
    // Vibrato and Tremolo carry the DELAY (folded into the cue's frame), the RATE and the SHAPE.
    // VibratoDepth and TremoloDepth carry the DEPTH, and are separate cues because they are separate
    // opcodes: 0xB4/0xB8 have three operands and 0xB5/0xB9 have one.
    //
    // This distinction was got wrong at first, and the census that settled it is in docs/10. In short:
    // 0xB4's third operand was being read as the depth, which both discarded the modulator shape and
    // let a shape index - 6, in 976 of 1077 vibrato events - overwrite the real depth of 10 that
    // arrives separately in 0xB5. The counts are what give it away: 0xB4 fires 1077 times and 0xB5
    // 1075 times, paired, and a third operand that were the depth would make 0xB5 redundant.
    Vibrato, VibratoOff, Tremolo, TremoloOff, VibratoDepth, TremoloDepth,
    // 0xC2 ReverbOn / 0xC3 ReverbOff, and 0xEA ReverbDepth. Appended for the same reason as the rest:
    // the enum order is the within-frame application order. `a` is 1 for on, 0 for off; `b` carries a
    // 16-bit depth, or -1 to leave the depth as it is.
    Reverb,
    // 0xA4 PitchSlide: `a` is a signed semitone offset in sixteenths, the target of a glide. Emitted
    // as a run of cues the same way the 0xA9/0xAB/0xDD/0xDE fades are.
    PitchSlide,
    // 0xBC PanLfo (rate, shape), 0xBD PanLfoDepth (depth) and 0xBE PanLfoOff. Appended for the same
    // reason as the rest: the enum order is the within-frame application order.
    PanLfo, PanLfoOff, PanLfoDepth,
    // 0xD8 Tuning: `a` is the offset in sixteenths of a semitone. Kept SEPARATE from PitchSlide, which
    // 0xC0 Transpose also drives: transpose and tuning are independent registers in the driver, and
    // folding them together would let a transpose reset wipe out a detune.
    Tuning,
    // THE PLAYSTATION HARDWARE FEATURES: 0xC4/0xC5 NoiseOn/Off, 0xC6/0xC7 PitchModOn/Off, and 0xAC
    // NoiseClock. Appended for the same reason as every other kind - the enum order is the within-frame
    // application order.
    //
    // NON and PMON are per-voice REGISTER BITS (1F801D94h/96h and 1F801D90h/92h) rather than note
    // properties, and the driver's `A`-side commands set them for the TRACK's voice. `a` carries the
    // noise clock for NoiseClock, which is the one that is NOT per-voice: it is a chip-wide register
    // (SPUCNT bits 8..13), so one track's 0xAC changes the generator for every noise voice.
    //
    // 0xCE/0xCF NoiseOnDelay/NoiseDelayToggle and 0xD2/0xD3 PitchModOnDelay/PitchModDelayToggle carry a
    // delay operand, and their exact toggle semantics are NOT established - VGMTrans reads the byte and
    // logs the event without acting on it. They are deliberately not wired rather than guessed at, and
    // no song in the FF7 set uses them (0 events): a guess would put a wrong behaviour behind a name
    // that looks authoritative.
    NoiseOn, NoiseOff, PitchModOn, PitchModOff, NoiseClock,
    // FF9's reserved-voice state: `FE 10 N` / `FE 11` move the scan cursor and `FE 1D` / `FE 1E` set or
    // clear a track's permission to use the reserved block (docs/82 §82.2.8). APPENDED rather than
    // inserted where it logically belongs, because `CueRecord::kind` is the numeric CueKind value and the
    // MCP tool reports it as a stable number — renumbering the kinds after the insertion point would
    // change what a caller's log says. `a` is the sub-opcode (0x10/0x11/0x1D/0x1E) and `b` its operand.
    ReservedVoices,
    // THE S-DSP SOFTWARE LFO'S $F0 FADE (the N-SPC family; measured 2026-10-25, docs/82 section 3).
    // APPENDED even though it belongs beside the vibrato kinds, because `CueRecord::kind` is the
    // numeric CueKind value and the MCP tool reports it as a stable number - the same rule the
    // reserved-voice block above documents. `a` is the fade LENGTH in ticks; the depth target is the
    // vibrato's own depth. Only the N-SPC bridge emits it, so no other driver's cue stream can
    // contain it; its position after every other kind also means it applies after the 0xB4/0xB5 arm
    // when both land on one frame.
    SdspVibratoFade
  };

  struct Cue {
    std::uint64_t frame = 0;
    CueKind kind = CueKind::Program;
    std::uint8_t track = 0;
    std::int32_t a = 0;  // key / program / value
    // End frame for NoteOff; NOTE VELOCITY for NoteOn (0..127, or −1 when the source note
    // carries none — only the ffx/it velocity lane reads it, see PlayerOptions).
    std::int32_t b = 0;
    // 0xCC SlurOn / 0xCD SlurOff were in force when this NoteOn was built. A slurred note does NOT
    // retrigger: the voice that is already sounding is bent to the new key instead, so the envelope,
    // the sample and the loop carry over - which is the entire audible point of a slur. Marked at BUILD
    // time rather than tracked during the render because the state belongs to the event stream, and a
    // seek replays cues rather than events.
    bool slur = false;
    // The 0xB4/0xB8 DELAY in frames, carried rather than folded into `frame`. The delay is now counted
    // from each key-on (see Modulation), so the cue has to fire AT THE OPCODE and still know how long
    // the delay is. `c` is also 0xB4's own "unused" field elsewhere, so it is documented here rather
    // than left for a reader to guess.
    std::int32_t c = 0;
    // PER-NOTE ARTICULATION: the program/articulation this ONE NoteOn must play, or -1 (the default,
    // meaning "the track's current program"). Filled by the cue builder ONLY when a `0xA1`
    // ProgramChange immediately precedes the note in the event stream at the SAME tick, so every
    // source whose notes have no such neighbour builds byte-identical cues to before.
    //
    // WHY IT MUST LIVE ON THE NOTE. The render applies same-frame cues grouped by kind, and
    // ProgramChange sorts BEFORE NoteOn (the enum order is the within-frame order). A same-tick chord
    // whose notes carry different articulations - FFX's stereo pairs, and the per-note `0xA1` the
    // Square-PS2 decoder emits immediately before each note (ac92a40) - therefore had every note of
    // the frame resolve to the LAST program of that frame: both halves of a stereo pair played the
    // right half's sample at its hard-right pan, and the chord-art model fix was inaudible. Attaching
    // the program to its own note makes the ordering irrelevant for those notes.
    //
    // The value is a PROGRAM operand (resolved through resolveProgram at key-on), not a raw
    // articulation index, so banks with a programMap keep working.
    std::int16_t art = -1;
  };

  void apply(const Cue& cue) noexcept;
  // ONE EMISSION, RECORDED. Called from the render thread only, right after a cue has been applied (or
  // skipped by a guard), and only while `cueTraceOn_`. Plain stores plus one release store — see the public
  // contract above for why this is allowed on the audio path.
  void recordCue(const Cue& cue, std::uint64_t frame) noexcept;
  // One modulation step's effect on one track, recorded on the render thread. Same rules as `recordCue`.
  void recordModulation(std::size_t track, std::size_t voice, std::uint64_t frame,
                        bool vibrato, bool tremolo, bool pitchSlide, bool panLfo) noexcept;
  // One implementation of the four modulation cues, shared by the live cue path and the seek/loop
  // state replay, so a seek cannot restore the instrument and the volume but forget the vibrato.
  void applyModulationCue(const Cue& cue) noexcept;
  // THE CHIP'S PHYSICAL STEP CEILING FOR A VOICE, set at every key-on. A session whose SOURCE is the
  // S-DSP gets 0x4000 * storedRateHz / outputRate (chip::spu::snesStepLimit - the S-DSP decodes at most
  // one four-sample BRR group per 32 kHz DSP sample); every other session keeps 0x4000, the PSX SPU's own
  // limit, so PSX output is byte-identical. `storedRateHz` is the articulation's stored sample rate, 0
  // when it is unknown (the S-DSP's 32000 Hz cartridge rate is then assumed - see snesStepLimit).
  void applyVoiceStepLimit(chip::spu::Voice& voice, std::uint32_t storedRateHz) noexcept;
  // Vibrato and tremolo, applied once per modulation step rather than once per chunk.
  void applyModulation(std::uint64_t frame) noexcept;
  // Write the PWM frame for the step starting at `elapsedFrames` into sound RAM. Real-time safe: one
  // precomputed frame copied into SPU RAM, no allocation, no lock.
  void applyPwmFrame(std::uint64_t elapsedFrames) noexcept;
  // THE STREAMED-SAMPLE ANIMATOR, the PWM animator's second case (see `AkaoBank::StreamedSample`): one
  // precomputed payload per row, copied into SPU RAM at the row's loop address, selected by the measured
  // update rate. Real-time safe for the same reason as `applyPwmFrame`: no allocation, no lock.
  void applyStreamedSampleFrame(std::uint64_t elapsedFrames) noexcept;
  void refreshModulationArmed() noexcept;
  void applyRewind() noexcept;
  // Re-enter the loop: silence the voices, restore the per-track state as of the loop point, and
  // point the cue cursor at it. Used by render() when the position reaches the loop end.
  void resetToLoopStart() noexcept;
  // WHETHER THE SONG IS OVER, asked in one place because it was asked in two and only one of them allowed for
  // a loop. `elapsedFrames_` is the monotonic played clock and a loop wrap does not rewind it, so testing it
  // alone stopped a looping song dead after its first pass -- the user's "certain sequences are not looping
  // when they should". A looping song has ended only when its declared window is used up.
  [[nodiscard]] bool songEnded() const noexcept;
  // The one implementation of "put the playhead here and restore the state as of that position". A
  // loop re-entry and a seek are the same operation, so they share it rather than each having a
  // version that can drift.
  void resetToFrame(std::uint64_t frame) noexcept;
  void applySeek(std::int32_t tick) noexcept;

  // A VERSION_1_0 drum kit: twelve 5-byte records mapping drum keys 24..35 onto articulations.
  // 0xEC's operand is a relative offset to one of these, and the kit lives in the sequence overlay
  // rather than the sample bank.
  struct DrumRecord {
    std::uint8_t articulation = 0;
    std::uint8_t relUnityKey = 0;   // the drum's own pitch, independent of the key played
    std::uint16_t attenuation = 0;  // 0..127*128, per the reference implementation
    std::uint8_t pan = 64;
    bool reverb = false;            // VERSION_2's sixth record byte; false for a five-byte kit
    bool used = false;              // an all-zero record is an unused key, not key 0
  };
  struct DrumKit {
    std::uint32_t target = 0;  // sequence-relative offset of the kit
    std::array<DrumRecord, 12> records{};
  };

  chip::spu::ChipState chip_{};
  std::shared_ptr<const AkaoBank> bank_;
  bool isOwa_ = false;
  [[nodiscard]] std::size_t resolveProgram(std::int32_t program) const noexcept;

  // THE ZONE ARTICULATION A NOTE-ON (or slur) ON THIS TRACK PLAYS, updating the track's zone state.
  // A note on a zoned noise row (AkaoBank::noiseKeySplits) plays the zone row its key falls in --
  // keys 0..44 the low row, 45..64 the mid row, 65 and up the base row -- which keeps the register
  // inside every target's ceiling and the low keys bright. The rows share their sample bytes, so this
  // is a unity-key change only. A non-noise articulation (or no bank) clears the state and returns
  // `artIndex` unchanged.
  std::size_t resolveNoiseZoneForNote(std::size_t track, std::size_t artIndex, int key) noexcept;
  // True when no track uses `voice` as its own and no track uses it as an overlay layer.
  [[nodiscard]] bool voiceIsFree(std::size_t voice) const noexcept;
  // ---- THE DYNAMIC (LOWEST-PRIORITY) ALLOCATOR, docs/83 §3 ----------------------------------------
  //
  // The measured rule of docs/78 §78.2.3-78.2.5 and docs/82 §82.2.3-82.2.5, run at every note onset:
  // flush the track's sounding voice, then the lowest free voice, else steal the strictly smallest live
  // envelope level < 0x7FFF (lowest index on ties), else drop. It lives in `apply`'s note path and uses
  // `voiceOfTrack_` as the driver's `track+F4`/`track+0x118`, so every existing cue path that reads the
  // track's current voice keeps working without a second model.
  [[nodiscard]] bool dynamicAllocation() const noexcept {
    return allocationPolicy_ == config::ChannelAllocation::LowestPriority;
  }
  // Grant a voice for `track`'s new note. Returns false when nothing was stealable (the drop). It flushes
  // and detaches the track's previous voice first, publishes the grant in `voiceTrack_`, and counts a
  // steal / a drop.
  [[nodiscard]] bool allocateDynamicVoice(std::size_t track) noexcept;
  // The detach of the measured allocators (`0x80016280` / `0x80058830`): the voice stops being any
  // track's, WITHOUT a key-off — the victim of a steal is cut, not released.
  void detachDynamicVoice(std::size_t voice) noexcept;
  // Drop every grant (a rewind / a seek rebuilds the allocation from the cues), and — on a rewind, which
  // restarts playback — the cumulative steal and drop counters.
  void resetDynamicVoiceState(bool resetCounters) noexcept;
  // A voice the dynamic allocator may never take for a primary: the 0xF4 overlay layer's second voice and
  // the 0xF8 alternate voice. They are allocated by their own mechanisms, and letting the primary pool
  // steal them is what "leaking into the primary pool" would mean.
  [[nodiscard]] bool voiceIsSecondary(std::size_t voice) const noexcept;
  // Where this track's free/steal scan starts: 0 for a track permitted by `FE 1D`, the `FE 10` cursor
  // otherwise. Always 0 unless the FF9 reserved-voice option is on.
  [[nodiscard]] std::size_t dynamicScanStart(std::size_t track) const noexcept;
  // Put the track's NON/PMON register bits on a voice it has just been granted: the driver keeps those
  // masks per TRACK and expands them onto whichever voice the track's note lands on, and a stolen voice
  // must not keep the previous owner's bits.
  void applyDynamicVoiceMasks(std::size_t track, std::size_t voice) noexcept;
  // THE TWO LAYERS' GAINS, from the track's own volume and the 0xF6 balance. One implementation, called
  // by both the note-on path and the balance path - the Volume cue's comment records what happened the
  // last time this arithmetic existed in two places.
  void overlayGains(std::size_t track, std::int32_t* primary, std::int32_t* secondary) const noexcept;
  // Write the current balance into the voices that are ALREADY sounding, so an 0xF7 fade is audible on a
  // held note rather than only from the next note-on.
  void applyOverlayBalance(std::size_t track) noexcept;

  // A TRACK THAT FEEDS A CARRIER'S PMON. The user's rule (2026-10-20, Voice of Lavos): "If a channel is
  // silent but is still a modulator wave, it should still be affecting the carrier wave." The hardware's
  // PMON reads the voice BELOW the carrier's output, which is pre-volume, so a modulator whose channel
  // volume is zero still modulates. The Player therefore keeps such a track KEYED and silences it by
  // zeroing its voice levels instead of keying it off; every other muted track keeps the old key-off path
  // (silence now, and the mute_solo tests' sample-exact expectation).
  [[nodiscard]] bool trackFeedsCarrier(std::size_t track) const noexcept;
  void silenceTrackLevels(std::size_t track) noexcept;
  void restoreTrackLevels(std::size_t track) noexcept;
  // PUT A TRACK'S ECHO-SEND STATE ONTO THE CHIP'S EON BITS. One implementation, called by the `0xC2`/
  // `0xC3` cue, by the note-on (a voice may be claimed after the cue), and by the seek/loop state replay,
  // so the register cannot be right in one path and stale in another. The voices a track owns are its
  // primary, its alternate (0xF8) and its overlay layer - all three belong to the same track.
  void applyTrackReverbSend(std::size_t track) noexcept;
  std::vector<Cue> cues_;
  std::size_t nextCue_ = 0;
  // ---- THE CUE TRACE RING (docs/47 §2.3) ---------------------------------------------------------
  //
  // ON THE HEAP, POINTED AT BY A unique_ptr, AND THAT IS NOT AN OPTIMISATION — it is a correctness
  // requirement MEASURED the hard way. These two rings are ~600 KB together and `Player` is constructed on
  // the STACK in several call sites (tests/ff4_import.cpp:223, tests/pause_resume.cpp:160 and others), so
  // inline arrays overflowed the 1 MB default stack: `pause_resume`, `ff4_import` and `playback_window` all
  // died with 0xC00000FD (STATUS_STACK_OVERFLOW) BEFORE THEIR FIRST PRINTF, which is what a pre-main-looking
  // crash really is here — a constructor frame larger than the stack. Holding the storage behind a pointer
  // keeps `sizeof(Player)` small enough for every existing call site, and a null ring means an ordinary run
  // allocates nothing at all.
  //
  // `cueTraceSeq_` is published with release AFTER the slot's plain stores, so a reader that has seen seq N
  // can read record N-1.
  std::unique_ptr<std::array<CueRecord, kCueTraceCapacity>> cueTrace_;
  std::atomic<std::uint64_t> cueTraceSeq_{0};  // total records written
  std::atomic<bool> cueTraceOn_{false};
  // The modulation trajectory, on the same pattern and for the same reason — including the heap allocation,
  // so `sizeof(Player)` stays small (see the cue ring above).
  std::unique_ptr<std::array<ModRecord, kModTraceCapacity>> modTrace_;
  std::atomic<std::uint64_t> modTraceSeq_{0};
  std::atomic<bool> modTraceOn_{false};
  std::size_t tracks_ = 0;
  // THE OUTPUT TARGET'S OWN VOICE COUNT, not the SPU's 24. `tracks_` is already clamped to it for a
  // OneToOne target; the SECOND voices must be clamped to the same number. The user's report (2026-10-18):
  // "For Final Fantasy IV, V, VI, and VII the VU meters should be 1:1 for tracks to VU hardware meters ...
  // I'm seeing playback voices on channels higher than 8 for the SNES music." A converted FF7 song under an
  // FF4/FF5/FF6 target was still allocating its 0xF8 alternate voices and 0xF4 overlay layers from the
  // PlayStation engine's 9th-24th voices, which an S-DSP does not have.
  std::size_t hardwareVoiceCeiling_ = chip::spu::kVoiceCount;
  std::vector<std::uint8_t> programOfTrack_;
  std::vector<bool> noAttackOfTrack_;
  // What each track's first program change selects. Read-only, and deliberately not what the render
  // uses - see declaredProgramOfTrack.
  std::vector<std::uint8_t> declaredProgram_;
  // Per-track ADSR fields, seeded from the articulation on a program change and then edited one
  // field at a time by the sequence's own ADSR events. The register is recomposed from these at
  // note-on, which is what applies them.
  std::vector<std::array<std::uint8_t, 8>> adsrOfTrack_;
  // WHETHER A SEQUENCE ADSR EVENT HAS EDITED THIS TRACK'S FIELDS SINCE THE LAST PROGRAM CHANGE. When it has,
  // note-on composes the register from `adsrOfTrack_` even with NO bank loaded -- the sequence is the
  // authority on its own envelope, and the bank (or the synthetic preview instrument) only supplies the
  // default. Cleared by a program change, which is where a fresh default comes from.
  std::vector<bool> adsrOverrideOfTrack_;
  std::vector<DrumKit> drumKits_;
  std::vector<int> drumKitOfTrack_;  // -1 when the track is not on a drum kit
  std::vector<std::uint8_t> voiceOfTrack_;
  // ---- POLYPHONIC TRACKS (FFX / SQUARE-PS2) -------------------------------------------------------
  //
  // When PlayerOptions::polyphonicTracks is set, each track may have MULTIPLE
  // notes sounding at once (the piano theme has a seven-note chord on one
  // track). The single voiceOfTrack_ slot keeps the NEWEST voice for control
  // cues, and this per-track list keeps every ringing voice with its key so
  // NoteOff can release the right one. Empty in monophonic mode (PS1).
  struct ActiveNote {
    std::uint8_t voice = 0xFF;  // the chip voice this note rings on
    std::uint8_t key = 0;       // the source key, matched by NoteOff
  };
  std::vector<std::vector<ActiveNote>> activeNotesOfTrack_;
  // Cached from PlayerOptions::polyphonicTracks in prepare(); the render path
  // reads this rather than re-reading the option so the monophonic branch is a
  // single bool test.
  bool polyphonicTracks_ = false;
  bool sustainEnabled_ = true;
  // Note-offs moved from their own tick to the pedal-up tick (or the track end) during cue building.
  // Published so the Sustain check can prove the flag changes the SCHEDULE, not merely a register.
  std::uint32_t sustainDeferredOffs_ = 0;
  // Per-track pedal state and the voices the pedal is holding (render-time, see setSustainEnabled).
  std::vector<bool> pedalDownOfTrack_;
  std::vector<std::vector<std::uint8_t>> pedalHeldVoices_;
  // THE VELOCITY FACTOR PER VOICE, as the raw 0..127 velocity the note keyed on
  // (127 = unity, the default and the value every non-lane voice keeps). The
  // factor must live per VOICE, not per track: a polyphonic track holds several
  // notes with different velocities ringing at once, and Volume/Pan writes have
  // to re-apply each voice's OWN f(vel)/f(127) — which is how the real driver's
  // product VOLL = f(vel)·f(vol)·f(expr)/f(127)² keeps velocity through a fade.
  // Set at key-on only; a voice whose lane is off, or a source note with no
  // velocity (cue.b < 0), stays 127 so existing output is unchanged.
  std::array<std::uint8_t, chip::spu::kVoiceCount> velocityOfVoice_{};
  bool noteVelocityLane_ = false;
  // ---- THE OVERLAY LAYER (0xF4) ------------------------------------------------------------------
  //
  // A track with 0xF4 in force sounds on TWO chip voices: its own, from `voiceOfTrack_`, and a second
  // one carrying the secondary articulation. `overlayVoiceOfTrack_` is that second voice, or
  // kNoOverlayVoice when the track has none open.
  //
  // THE SECOND VOICE IS ALLOCATED, NOT COMPUTED, and it has to be: the SPU has 24 voices and spending
  // more of them is the entire feature. `voiceOfTrack_[i] == i`, so Anxious Heart's 15 tracks occupy
  // 0..14 and its five overlay voices come from 15..23 - which they fit in, and that is the check
  // docs/21 section 7.1 recorded as "safe under every model". A track that cannot get a free voice
  // simply does not open the layer rather than stealing someone else's, and `overlayVoicesRefused_`
  // counts that so it is a number rather than a silence.
  //
  // "PERMANENT PER TRACK WHILE 0xF4 IS IN FORCE" is the reading taken here, of the two docs/22 O-4 left
  // open (permanent per track, or allocated per note). It is the one the event stream supports: Anxious
  // Heart sends 0xF5 then 0xF4 ONCE, at tick 0, and never revisits it. A per-note policy would sound
  // identical for the only song that uses the feature, while putting an allocation decision in front of
  // every note-on in the collection.
  static constexpr std::uint8_t kNoOverlayVoice = 0xFF;
  std::vector<std::uint8_t> overlayVoiceOfTrack_;
  std::vector<std::uint8_t> overlayProgramOfTrack_;  // the secondary articulation, resolved
  std::vector<bool> overlayOnOfTrack_;
  // The 0xF6/0xF7 balance, 0..127. 64 is the neutral point; the gains it produces are VGMTrans's own
  // arithmetic and are applied in `apply()`, where the reasoning for the /256 is written down.
  std::vector<std::int32_t> overlayBalanceOfTrack_;
  std::uint64_t overlayVoicesRefused_ = 0;
  // Set from PlayerOptions::disableOverlay. Suppresses the layer at the CUE so a differential render can
  // subtract it away; see the option's own comment for why that is the only measure that isolates it.
  bool overlayDisabled_ = false;
  // ---- ON-DEMAND PRIMARY VOICES, AND WHY THE MEASUREMENT FORCED IT -------------------------------
  //
  // MEASURED, not inferred, from PSF-SPU-Player's MCP (`tools/psf_mcp_client.py`), Anxious Heart's
  // opening chord: the five string tracks sound on voices 0,1,2,3,4 and their five overlay layers on
  // voices 5,6,7,8,9 - each layer sharing its primary's pitch (0/5 both 3305, 1/6 both 1965, 2/7 both
  // 1472, 3/8 both 982, 4/9 both 413), all ten first active at the same 0.2095 s.
  //
  // `voiceOfTrack_[i] = i` CANNOT produce that. It reserves 0..14 for all fifteen tracks up front, so
  // the first free voice is 15 and the layers land at 15..19 - the right count on the wrong channels.
  // The hardware reserves nothing: only the five string tracks are keying at tick 0, so their primaries
  // take 0..4, their layers take the next five free voices, and tracks 6-15 pick up 10..19 when they
  // eventually sound.
  //
  // `primaryAssigned_` marks a primary as genuinely TAKEN, which happens when the track's first note
  // keys - not when the track exists, and not at its Program cue (all fifteen tracks carry a tick-0
  // program, so allocating there reproduces 0..14 exactly). Until then `voiceOfTrack_` keeps its static
  // value purely so the reference at the top of `apply()` stays valid; the writes a Program cue makes to
  // that not-yet-claimed voice are harmless, because the note-on rebuilds the start block, envelope,
  // pitch and loop from the track's own state.
  std::vector<bool> primaryAssigned_;
  // A NOTE THAT NEEDS A LAYER REMEMBERS ITS KEY HERE. The layer cannot be keyed at the note-on itself,
  // because the cue sort is track-major - `(frame, track, kind)` - so track 0's Program, OverlayOn and
  // NoteOn all run before track 1's. Keying the layer inline would interleave with the notes and give
  // primaries 0,2,4,6,8 with layers 1,3,5,7,9, which is NOT what the hardware does and NOT what was
  // measured. Deferring the layer to a pass after the frame's cues keys all five primaries first, then
  // all five layers - the measured arrangement. -1 means "no note waiting".
  std::vector<std::int32_t> pendingLayerKey_;
  // The voice a pending layer took, so the flush does not have to search twice.
  std::vector<std::uint8_t> pendingLayerVoice_;
  // ---- THE ALTERNATE VOICE (0xF8 / 0xF9) ---------------------------------------------------------
  //
  // A track with 0xF8 in force designates an alternate voice to alternate successive notes so that
  // the previous note's release tail (specified by the 0xF8 operand) can ring out without being
  // cut off by the next note. In Tifa's Theme, Track 0 (flute) alternates between Voice 13 and Voice 0.
  std::vector<std::uint8_t> alternateVoiceOfTrack_;
  std::vector<bool> alternateOnOfTrack_;
  std::vector<bool> nextNoteUseAlternateOfTrack_;
  std::vector<std::uint8_t> alternateReleaseOfTrack_;
  std::vector<std::uint8_t> lastNoteVoiceOfTrack_;
  // THE KEY EACH TRACK LAST KEYED, -1 while it has not played one. A debug seam reads it
  // (`currentKeyOfTrack`); the audio path never does, which is why it is a plain vector written on the
  // note-on path and read only from the GUI thread.
  std::vector<std::int32_t> lastNoteKeyOfTrack_;
  // THE MULTI-ZONE NOISE INSTRUMENT STATE (AkaoBank::noiseKeySplits). The split a track's current
  // program selects (-1 = none) and the zone shift its note-on baked into `voiceBasePitch_` (0/18/36
  // semitones: the zone rows share the base row's bytes, so a zone is a unity-key change only).
  // applyModulation follows a slide across zone boundaries by multiplying in the ratio between the
  // baked shift and the shifted note's own zone.
  std::vector<std::int32_t> noiseSplitOfTrack_;
  std::vector<std::int32_t> noiseZoneShiftOfTrack_;
  std::vector<std::int32_t> gainOfTrack_;  // 0..0x3FFF, from Volume/Expression
  std::vector<std::int32_t> panOfTrack_;   // 0..127, 64 = centre
  double bpm_ = 120.0;
  unsigned sampleRate_ = 44100;
  double secondsPerTick_ = 0.0;
  std::vector<TempoPoint> tempoMap_;
  double totalSeconds_ = 0.0;
  // (loopTick_ removed with loopTick(): nothing assigned it -- CORE-12.)
  // The declared window, in frames. `windowLengthFrames_` is 0 when no window was given, which is why
  // the loop guard tests against it explicitly rather than treating 0 as "loop for no time".
  std::uint64_t windowLengthFrames_ = 0;
  std::uint64_t fadeFrames_ = 0;
  bool ignoreWindowWhenLooping_ = false;
  [[nodiscard]] bool windowSuppressedForLoop() const noexcept {
    return ignoreWindowWhenLooping_ && loopRequested_ && (loopEnabled_ || !hasLoop());
  }
  [[nodiscard]] std::uint64_t sequenceEndFrames() const noexcept {
    return static_cast<std::uint64_t>(totalSeconds_ * static_cast<double>(sampleRate_));
  }
  // TWO CLOCKS, and conflating them was a bug.
  //
  // `framesRendered_` is the position on the CUE TIMELINE: a loop rewinds it, because the notes after
  // a wrap are the ones at the loop point. `elapsedFrames_` is how much has been PLAYED and only ever
  // advances, because the file's declared length and fade are wall-clock properties of the song, not
  // of where the sequencer's cursor happens to be.
  //
  // The fade used the first one, so it moved whenever the song wrapped, and the exported audio
  // depended on the render chunk size - a difference at exactly the second the fade begins.
  std::uint64_t elapsedFrames_ = 0;
  // CHRONO TRIGGER'S PWM PULSE, when the loaded bank is a CT snapshot's (see AkaoBank::PwmPulse).
  // The Player is the ONLY place the duty is animated; a bank copied for export keeps the captured frame.
  std::optional<akseq::play::AkaoBank::PwmPulse> pwmPulse_;
  // THE STREAMED-SAMPLE ANIMATIONS, when the loaded bank has measured ones (see AkaoBank::StreamedSample).
  // Copied out of the bank at load, like `pwmPulse_`, so the render thread never touches the shared bank.
  std::vector<akseq::play::AkaoBank::StreamedSample> streamedSamples_;
  // Modulation, per track: 0xB4/0xB5/0xB6 vibrato and 0xB8/0xB9/0xBA tremolo.
  //
  // THE UNITS ARE AN INFERENCE, and the only part of this file that is. The opcodes' operands are
  // documented (VGMTrans names them delay, rate and depth, and the ranges are 1..20 and 1..12), but
  // what the driver does with them is not: VGMTrans converts to MIDI, where pitch bend and volume
  // are different quantities, so it confirms the operands and not the arithmetic. What is used here:
  //
  //   rate  - cycles per second. The operands run 1..20, which is the range a vibrato lives in.
  //   depth - sixteenths. 10, by far the most common VibratoDepth, is 0.63 of a semitone; 6, the
  //           most common Vibrato depth, is 0.38. Both are sizes a string section actually uses,
  //           and no other simple divisor puts the common values in a musical range.
  //   delay - ticks before the modulation starts, which the common value of 96 makes about 1.5 s.
  //
  // If it sounds wrong, kModulationDepth is the single number to change.
  struct Modulation {
    bool vibrato = false;
    bool tremolo = false;
    // Each modulator keeps its OWN rate, shape and start. They used to share `rateHz` and
    // `startSeconds`, and the render compounded that by choosing ONE wave for both - `isTremolo` was
    // `tremolo && !vibrato`, so a track with both armed took the vibrato's shape, rate and phase and
    // used them for the tremolo as well. The two were locked together, not merely sharing a number,
    // and 1043 of the 1114 modulation spans in the FF7 set never turn off, so an overlap is not rare.
    double vibratoRateHz = 5.0;
    double tremoloRateHz = 5.0;
    // Separate depths, because they arrive in separate opcodes - 0xB5 for vibrato and 0xB9 for
    // tremolo - and sharing one field meant whichever came last silenced the other. Tremolo is rare
    // in the FF7 set (25 spans against 1089) but it is still wrong to let it overwrite a vibrato
    // depth, and vice versa.
    double vibratoDepth = 0.0;  // in sixteenths of a semitone
    double tremoloDepth = 0.0;  // in sixteenths of full scale
    // THE LFO'S PHASE ZERO IS (THE LAST KEY-ON) + (THE DELAY), NOT THE 0xB4's OWN FRAME.
    //
    // The delay used to be folded into the 0xB4 cue's frame, so the LFO started once, `delay` after
    // the OPCODE, and then free-ran across every note on the track - every note after it had vibrato
    // from its own onset, and a note shorter than the delay had vibrato it should not have had.
    //
    // MEASURED, on the user's own recording of a real PSF SPU player playing Tifa's Theme's melody
    // (tifavibrato.wav, scratch/vib_align.py): the delay restarts at EVERY note. Note 1 (tick 0) is
    // dead flat to +-0.01 cents for 1.44 s and then the vibrato ramps in; note 2 (tick 192) is flat
    // again for its own first 1.47 s; the 46-tick note at tick 336 gets NO vibrato at all, because
    // 0.71 s is shorter than the delay. The 0xB4 is at tick 0 in that song, so a free-running LFO -
    // which is what this player did - is already oscillating at every one of those onsets.
    //
    // THE OTHER HALF OF THE USER'S DESCRIPTION ("some notes turn the vibrato on and keep it
    // playing") is the note that is NOT a new note: a tie (0x86/0x87/0x88) only moves a note-off and
    // a slur (0xCC/0xCD) retunes the sounding voice, so neither reaches the key-on path below and
    // the LFO carries on, which is what the reference shows for the 94-tick note tied to 46 more.
    double vibratoDelaySeconds = 0.0;
    double tremoloDelaySeconds = 0.0;
    // THE S-DSP SOFTWARE LFO (shape `kSdspSoftwareLfoShape`, the N-SPC family). That LFO is TICK-locked,
    // so the tick length in force when the vibrato was armed is carried beside the rate; and the
    // driver's $F0 fade is a PER-NOTE FADE-IN over `vibratoFadeTicks` ticks (0 = no fade command).
    double vibratoTickSeconds = 0.0;
    int vibratoFadeTicks = 0;
    // THE FF5-CLASS DRIVER'S DEPTH RAMP (docs/175 WP-D): seconds from the LFO's phase zero
    // (note-on + delay) to full depth, brought up LINEARLY — measured 0.53-0.71 s on the spcplay
    // oracle (rate 20 -> 2x21 raw ticks). 0 keeps every other driver's instant full depth, which
    // is what the whole corpus rendered before this field existed.
    double vibratoRampSeconds = 0.0;
    // The onset of this track's most recent key-on, or -1 while it has not played one. Shared by both
    // modulators because it is a fact about the track, not about either LFO, and reset with the rest
    // of the per-track state so a seek cannot inherit a position from before it.
    double noteOnSeconds = -1.0;
    // The modulator SHAPE, as the driver's 0xB4/0xB8 third operand. Carried rather than ignored: the
    // values actually used across the FF7 set are 6 (976 of 1077 vibrato events), then 1, 5, 0 and 10,
    // and what those select is not yet known - docs/10 records that as an open question rather than
    // a guess. Every shape currently renders as a sine.
    int vibratoShape = 6;
    int tremoloShape = 6;
    // 0xA4 PitchSlide, in SEMITONES, signed. It DISPLACES the note rather than modulating it, so it
    // applies even with no vibrato armed. 164 events across 12 of the 90 songs.
    double pitchSlide = 0.0;
    // 0xBC/0xBD/0xBE PanLfo. Given its OWN rate and start rather than sharing `rateHz` with the
    // vibrato and tremolo: those two already share one, which is a pre-existing defect, and copying it
    // into a third modulator would make a track that uses a pan LFO and a vibrato pick one rate for
    // both. `panDepth` is in pan units (0..127), the same units 0xAA uses - which is the only unit
    // this format measures pan in, and therefore the least invented choice. The reference documents
    // the operand as a bare "Depth" with no scale, so that mapping is an inference; the observed
    // depths are 5 and 8, so the effect is a slight swing either way.
    bool panLfo = false;
    double panRateHz = 5.0;
    double panDepth = 0.0;
    int panShape = 1;  // the shape 0xBC names in the FF7 set, against the vibrato's usual 6
    double panStartSeconds = 0.0;
    // Per-note linear fade-in duration from 0 to full pan LFO depth (0 = instant, the FF7 default).
    // Set from the optional second operand of 0xBD (in 10 ms units); XG 0xEB 48 -> 1.42 s.
    double panFadeSeconds = 0.0;
    // 0xD8 Tuning, in SEMITONES, signed and absolute. 59 events across 19 of the 90 songs.
    //
    // docs/11 11.18.3 dismissed this as "60 parts in 65536, about 0.09 cents" and therefore inaudible.
    // That assumed the byte fed the SPU's 16.16 pitch register. It does not: the reference records the
    // range as ONE OCTAVE, so the byte is divided by 128, and the 60 that occurs in 309 Wutai is about
    // FIVE AND A HALF SEMITONES. The earlier note was wrong by a factor of sixty, and wrong about the
    // unit rather than the arithmetic.
    double tuning = 0.0;
  };
  // The SPU reverb. Configured from the sequence header's reverb type whenever the player is built:
  // the preset is per-song data, so rebuilding for a song with a different type must not leave the
  // previous room in place. Off until a 0xC2 turns it on, which is what the songs do.
  chip::spu::SpuReverb reverb_;
  // THE SPU2 PER-CORE UNITS (item 5, P3 follow-up): a SPU2 has one reverb unit PER CORE, and the
  // chip's wet send is split the same way (voices 0..23 -> `(*spu2Reverbs_)[0]`, 24..47 ->
  // `(*spu2Reverbs_)[1]`; see chip/spu_voice.h's `reverbSendCore1`). Configured from
  // `kFfxSpu2ReverbConfigs` and fed each core's own send bus, then summed into the mix. The PS1
  // unit above stays configured as well (both architectures configured, one routed) so switching
  // modes never leaves a stale room, and so the PS1 render path is the exact code it always was.
  //
  // HEAP-ALLOCATED, AND ONLY FOR AN SPU2 SESSION. Two units are ~2.2 KB of object; held inline they
  // made every `play::Player` that much larger, and a 1 MB thread stack that already carried dozens of
  // Players in one frame (tests/playback_window.cpp) tipped into STATUS_STACK_OVERFLOW. A PS1 session
  // now pays one pointer, not two rooms it never runs; the SPU2 session allocates them in the
  // constructor and the pointer is never null on any path that reads it (`useSpu2Reverb_` gates all).
  std::unique_ptr<std::array<chip::spu::Spu2Reverb, chip::spu::kSpu2ReverbCores>> spu2Reverbs_;
  // The configuration each unit was built from: the song's measured room (Studio Large or Hall)
  // from `sequence.reverbType`, generated per core by spu2ReverbConfigForPreset. Stored here
  // because the unit holds the pointer; small enough to be inline (the units themselves are
  // heap-allocated for the stack reason above).
  std::array<chip::spu::Spu2ReverbConfig, chip::spu::kSpu2ReverbCores> spu2ReverbConfigs_{};
  bool useSpu2Reverb_ = false;
  // Routing helpers for the PS1 path, and for the song/UI enable in either architecture. A PS1
  // session's active unit is `reverb_`; an SPU2 session's are the two above. Written once (prepare)
  // and read on the render path; the bodies dispatch between two DIFFERENT types.
  void setReverbEnabled(bool on) noexcept {
    if (useSpu2Reverb_ && spu2Reverbs_ != nullptr) {
      for (auto& unit : *spu2Reverbs_) unit.setEnabled(on);
    } else {
      reverb_.setEnabled(on);
    }
  }
  [[nodiscard]] bool reverbUnitEnabled() const noexcept {
    if (!useSpu2Reverb_ || spu2Reverbs_ == nullptr) return reverb_.enabled();
    for (const auto& unit : *spu2Reverbs_) {
      if (unit.enabled()) return true;
    }
    return false;
  }
  void setReverbDepth(std::uint16_t depth) noexcept {
    // THE N64 BUS KEEPS THE SONG'S OWN SEND AMOUNT. The model carries a N64 channel's `reverbVol` as
    // the PSX-format depth (0..10240 full wet, the import's law), and the N64 render path scales its
    // wet-send bus by depth/full-wet. Stored before the unit split so both architectures see the value
    // in the same place the PSX unit would have received it.
    n64ReverbDepth_ = depth;
    if (useSpu2Reverb_ && spu2Reverbs_ != nullptr) {
      for (auto& unit : *spu2Reverbs_) unit.setDepth(depth);
    } else {
      reverb_.setDepth(depth);
    }
  }
  void processReverb(float inL, float inR, float* outL, float* outR) noexcept {
    reverb_.process(inL, inR, outL, outR);
  }
  // THE S-DSP ECHO, for a song whose model carries one (`Sequence::snesEcho`, i.e. every FF4/FF5/FF6
  // import). When it is PRESENT it replaces the PS1 reverb above entirely: the same per-voice send bus
  // feeds it (that bus is EON in the SNES drivers' terms), the dry signal is unchanged, and the PS1
  // presets are not touched at all. `present` is false for every PlayStation source, which is what keeps
  // every existing song's render byte-identical.
  chip::SnesEcho snesEcho_;
  // Whether the song's own echo is switched on (the snapshot's FLG write-enable, gated by the model's
  // `present`). The per-chunk bypass/solo and the per-track 0xC2/0xC3 sends are applied beside it.
  bool snesEchoModelEnabled_ = false;
  // PlayerOptions::snesEchoFromModel, cached: the TARGET family's permission for the echo path
  // (false under an ff7/ff8/ff9 target even when the model carries snesEcho). Every
  // `snesEcho_.present()` gate in the cue and render paths reads this instead, so a PlayStation
  // target falls through to the PS1 reverb exactly as a PSX-sourced song does.
  bool snesEchoAllowed_ = true;
  // The MODEL's echo presence, recorded even when the target forbids the path — the debug summary
  // says "present,not-allowed-by-target" rather than "absent", which would hide the model fact.
  bool snesEchoModelPresent_ = false;
  // NON (1F801D94h/96h) and PMON (1F801D90h/92h) as the driver set them: one bit per voice (64-bit
  // since the 48-voice PS2 profile). Kept here
  // rather than read back off the chip because a rewind and a seek REBUILD them from the cues up to the
  // target frame, and "which voices were switched on" is not recoverable from the register alone.
  std::uint64_t noiseMask_ = 0;
  std::uint64_t pitchModMask_ = 0;
  std::vector<Modulation> modulation_;
  // The unmodulated pitch and per-side volume of each track's current note, so modulation applies
  // to the note's own values instead of compounding on its own output each step.
  std::vector<std::uint16_t> voiceBasePitch_;
  std::vector<std::int32_t> voiceBaseLeft_;
  std::vector<std::int32_t> voiceBaseRight_;
  // AND THE SAME THREE FOR THE 0xF8 ALTERNATE VOICE. A track with the alternate armed sounds TWO
  // voices carrying DIFFERENT notes in alternation, so each voice bends from the note IT keyed on:
  // the Prelude's harp arpeggio (tracks 11-13) collapsed into "every pitch twice" when one shared
  // base served both. A base pitch of 0 means "this voice has not keyed yet" - the same sentinel
  // the primary's bases use.
  std::vector<std::uint16_t> altVoiceBasePitch_;
  std::vector<std::int32_t> altVoiceBaseLeft_;
  std::vector<std::int32_t> altVoiceBaseRight_;
  // True while any track is modulating, so the render loop knows it must take small steps. The
  // modulation is applied once per step, and a step of a whole cue-length chunk would be slower than
  // the vibrato it is meant to produce.
  std::atomic<bool> modulationArmed_{false};  std::atomic<int> modulationScale_{100};
  std::atomic<std::uint64_t> mutedTracks_{0};
  std::atomic<int> gainOverride_[kMixerTracks];
  std::atomic<int> panOverride_[kMixerTracks];
  // The song's loop range in ticks, when the sequence has a counted loop. 0/0 means "no loop".
  std::int32_t loopStartTick_ = 0;
  std::int32_t loopEndTick_ = 0;
  // The unrolled music, built once in `load` and then read-only. Kept because the editor draws this
  // axis and because the loop-point lookup below resolves byte offsets through it - see the comment
  // there for the 102a defect that a decoded-tick loop point caused.
  ExpandedTimeline timeline_;
  std::uint64_t loopStartFrame_ = 0;
  std::uint64_t loopEndFrame_ = 0;
  bool loopEnabled_ = true;
  // THE TWO SWITCHES THE LOOP POLICY COMPOSES FROM (docs/175 WP-H): the transport's end-loop request
  // and the Markers tab's "follow the imported song's own loop jumps". `loopEnabled_` is their product
  // with `hasLoop()`, so neither control can report a mode the audio is not in.
  bool loopRequested_ = true;
  bool followSongLoops_ = true;
  std::uint64_t loopCount_ = 0;
  // Written by the device thread, read by the UI thread. Relaxed ordering is enough: the UI only
  // needs a roughly-current position, and every other field is set before the first render.
  std::atomic<std::uint64_t> framesRendered_{0};
  // Which voices are producing output, one bit each, published for the transport's channel visualizer. See
  // `soundingVoices()`: written once per render from `Voice::audible()`.
  std::atomic<std::uint64_t> soundingVoices_{0};
  // DYNAMIC-ALLOCATION STATE (docs/83 §3): the policy this Player loaded with, the track each voice is
  // serving in dynamic mode (0xFF = none), how often each voice was stolen, and notes the allocator had
  // to drop. In OneToOne mode the track array stays 0xFF and the getters derive the fixed mapping.
  config::ChannelAllocation allocationPolicy_ = config::ChannelAllocation::OneToOne;
  PitchRange pitchRange_ = PitchRange::Clamp;
  // N64 sessions take the widest 16-bit pitch step (PlayerOptions::unboundedPitch); every other source
  // keeps the chip's own register ceiling.
  bool unboundedPitch_ = false;
  // THE S-DSP DRIVER'S ADDITIVE PITCH-SLIDE SHAPE (PlayerOptions::snesAdditivePitchSlide). False keeps the
  // historical linear-in-sixteenths ramp, so every FF7/PSX song and every existing test is byte-identical.
  bool snesAdditivePitchSlide_ = false;
  // THE FF5-CLASS DRIVER'S VIBRATO DEPTH RAMP (PlayerOptions::ff5VibratoDepthRamp, docs/175 WP-D).
  bool ff5VibratoDepthRamp_ = false;
  // THE REVERB-HARDWARE GATE (PlayerOptions::reverbSupported, driver.h's driverSupportsReverb). False
  // makes the reverb cues inert: the `it` module and the NDS rows have no reverb unit to enable.
  bool reverbSupported_ = true;
  std::array<std::atomic<std::uint8_t>, chip::spu::kVoiceCount> voiceTrack_{};
  std::array<std::atomic<std::uint32_t>, chip::spu::kVoiceCount> voiceSteals_{};
  std::atomic<std::uint32_t> dynamicDrops_{0};
  // THE VOICES GRANTED BY THE ALLOCATOR IN THE CURRENT CUE PASS. The measured allocators stamp a voice
  // `0x7FFF` when they grant it and the next ageing pass replaces that with its live ENVX; the stamp is
  // what stops a second note in the same tick from being handed a voice whose envelope is still 0 because
  // it was keyed on a moment ago. A member bitmask is the same thing at our cue granularity — cleared at
  // the start of each pass, set on every grant. A held voice is neither free nor stealable.
  std::uint64_t dynamicHeld_ = 0;
  // THE FF9 RESERVED-VOICE STATE (docs/82 §82.2.8). The cursor is `player+0x38` (`FE 10`/`FE 11`) and the
  // permission mask `player+0x08` (`FE 1D`/`FE 1E`), both per player and positional, so both are replayed
  // by a seek the same way the reverb and the modulation are. Inert unless `PlayerOptions::reservedVoiceCursor`
  // was set.
  bool reservedVoiceCursor_ = false;
  std::uint8_t reservedVoiceStart_ = 0;
  std::uint64_t reservedVoicePermission_ = 0;
  // Whether a track's 0xC4/0xC6 (NoiseOn/PitchModOn) is in force. The chip register is one bit per VOICE,
  // but the driver's command names a TRACK and the mask is rebuilt onto whatever voice the track lands on;
  // without the per-track record a voice granted after the cue would lose it, and a stolen voice would keep
  // the previous owner's. Only read/written in dynamic mode.
  std::vector<bool> noiseOfTrack_;
  std::vector<bool> pitchModOfTrack_;
  // WHICH TRACKS FEED A CARRIER'S PMON, from the cue stream (a 0xC6 names the CARRIER track; in the
  // driver's ordered pairing the modulator is the track below it). Known BEFORE any cue is applied,
  // so a muted modulator can be kept keyed from the very first note -- see trackFeedsCarrier().
  std::vector<bool> pmonSourceOfTrack_;
  // EACH VOICE'S CURRENT ENVELOPE LEVEL, published with the mask above for the transport's oscillators.
  std::array<std::atomic<std::uint16_t>, chip::spu::kVoiceCount> voiceLevels_{};
  std::array<std::atomic<std::uint16_t>, chip::spu::kVoiceCount> voiceVolLevels_{};
  std::array<std::atomic<std::uint16_t>, chip::spu::kVoiceCount> voiceFullLevels_{};
  // The pitch register each voice is playing at, published with the levels. See voicePitch().
  //
  // PLAIN, NOT ATOMIC, unlike voiceLevels_ beside it. A 16-bit pitch that is half-updated would be
  // "tearing" on a value the hardware also writes whole; reading a stale-but-whole pitch is correct and
  // reading a torn one is not, so the cheaper non-atomic store is the better trade here. It is written
  // in the same publish block as the levels, on the render thread.
  // CORE-18: the write happens on the render thread while `voicePitch()` is called from the UI/MCP
  // thread. A torn 16-bit read was argued to be acceptable in practice, but it is still a data race
  // under the C++ memory model; an atomic load/store costs nothing measurable at this rate.
  std::array<std::atomic<std::uint16_t>, chip::spu::kVoiceCount> voicePitches_{};
  std::uint64_t totalFrames_ = 0;
  std::uint64_t notesTriggered_ = 0;
  std::uint64_t notesEnded_ = 0;
  std::uint64_t drumNotes_ = 0;
  std::uint64_t cuesApplied_ = 0;
  std::atomic<bool> finished_{false};
  std::atomic<bool> rewindRequested_{false};
  // REVERB BYPASS, for the header button. A bypass is not the same as the song's own 0xC2/0xC3: those
  // are the music's instructions and the user's switch has to override them, so the render clears the
  // effect on every chunk while this is set rather than trying to out-order the cue stream.
  std::atomic<bool> reverbBypassed_{false};
  std::atomic<bool> reverbSoloed_{false};
  // THE SONG'S REVERB IS THE OR OF THESE. `0xC2`/`0xC3` name a track and the real driver sets that
  // track's voice's echo-send bit, so the per-track flags are what the sequence actually says; the
  // global effect this engine runs is on whenever any of them is. See the case in `applyModulationCue`.
  //
  // AND THE SEND ITSELF IS PER VOICE, not the union. The OR above only decides whether the reverb unit
  // runs at all; the WET INPUT is the chip's send bus, summed over the voices whose EON bit is set
  // (`chip::spu::Voice::reverbSend`, driven by these same cues). That distinction is the user's second
  // report - "it's not shutting off the reverb send in the sequencer": with the wet input taken from the
  // full dry mix, one channel's `0xC3` changed nothing audible while another channel still asked for
  // echo. The bus is in `ChipState::reverbSendMask` / the per-voice bit; `applyTrackReverbSend` is the
  // one place a track's flag becomes that bit.
  std::vector<bool> reverbOnOfTrack_;
  bool songReverbEnabled_ = false;
  // THE WET SEND BUS FOR ONE CHUNK, filled by `chip::spu::render`'s `reverbSend` out-parameter and
  // consumed by the reverb pass in the same iteration. `render()` caps a chunk at
  // `kReverbSendChunkFrames` to fit it.
  //
  // ON THE HEAP, like the cue-trace rings above and for the same measured reason: `Player` is constructed
  // on the STACK in several tests, and adding an inline array here for the same data is what made
  // `playback_window` die with 0xC00000FD (STATUS_STACK_OVERFLOW) before its first printf - a pre-main
  // looking crash that is really a constructor frame larger than the 1 MB default stack. Allocated once
  // in the constructor, so the audio path never allocates.
  static constexpr std::size_t kReverbSendChunkFrames = 4096;
  std::vector<std::int16_t> reverbSendBus_;
  // CORE 1'S WET SEND BUS, for the SPU2 profile: the chip fills it with the voices 24..47 send sum
  // only (chip/spu_voice.h), and `spu2Reverbs_[1]` processes it. Allocated and filled only for a
  // `useSpu2Reverb_` session; a PS1 render never passes it to `render`, so none of its cost (or its
  // decimator's state) exists on that path.
  std::vector<std::int16_t> reverbSendBusCore1_;
  // THE N64 ENGINE'S OWN REVERB UNIT (2026-11-10, docs/167 §167.5.9, docs/168 N3). Non-null exactly when
  // the session asked for it (PlayerOptions::useN64Reverb) and the preset/rate configured; the render path
  // then sends the wet-send bus through `n64Reverb_` instead of the PSX/SPU2/S-DSP units. The two scratch
  // buffers are the float send/mix chunk the module's process() takes; sized like the wet send bus and
  // allocated once in the constructor, so the audio path never allocates.
  std::unique_ptr<N64Reverb> n64Reverb_;
  std::vector<float> n64ReverbSend_;
  std::vector<float> n64ReverbMix_;
  // The song's own wet amount in the PSX depth scale the model carries (0xA3-style depth 0..10240 full
  // wet; see `setReverbDepth`). The N64 branch multiplies its send bus by depth/10240 so the source
  // channel's `reverbVol` is what drives the source engine's unit, not merely a binary on/off.
  int n64ReverbDepth_ = 10240;
  // The ring-out, written by the UI thread and applied by the device thread.
  std::atomic<bool> ringOutRequested_{false};
  std::atomic<bool> ringOutActive_{false};
  std::atomic<double> ringOutSeconds_{0.0};
  std::atomic<bool> seekRequested_{false};
  std::atomic<std::int32_t> seekRequestTick_{0};
  // The mute mask the render thread has already ACTED ON. Kept so a mask that arrives during a held
  // note can key off the voices that just became muted - see the block at the top of render(). Only the
  // audio thread touches this one, so it is a plain member rather than an atomic.
  std::uint64_t muteMaskApplied_ = 0;
  std::optional<std::size_t> directArticulation_;
};

// Render the whole song (or `maxSeconds`, whichever is shorter) to interleaved stereo PCM. For
// offline verification and for WAV export; the live path uses the Player directly.
[[nodiscard]] std::vector<std::int16_t> renderPcm(const Sequence& sequence,
                                                  const PlayerOptions& options,
                                                  double maxSeconds);

// Write interleaved stereo int16 PCM as a canonical 44-byte-header RIFF/WAVE file.
[[nodiscard]] bool writeWav(const std::string& path, const std::vector<std::int16_t>& pcm,
                            unsigned sampleRate);

}  // namespace akseq::play
