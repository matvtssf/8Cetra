# Factor 5 MusyX on N64 — Rogue Squadron input, effects and N64 output

Date: 2026-12-22. Source fixture: `RogueSquadronN64/Star Wars - Rogue Squadron (USA) (Rev 1).z64`.
The user supplied the cartridge and the selectable-text *MusyX Audio Tools for Nintendo 64 and
Game Boy* programming manual (Factor 5 / Nintendo, 1999; 404 PDF pages). Neither game bytes nor the
manual are committed.

## Credit and scope

The format work is credited to **MikeSemicolonD/RogueSquadron64Recomp**
(<https://github.com/MikeSemicolonD/RogueSquadron64Recomp>, GPL-3.0): its asset walk,
`tools/web/rs64-explorer/lib/audio.js`, `docs/reference/data-structures.md` and
`docs/reference/musyx-voice-mixing.md` established the element names, the ADPCM coefficient/frame
shape, SoundMacro/keymap/layer records, the `_SNG` container, the controller-record evaluator and
the menu reverb presets. The C++ here is a clean-room reader of the user's cartridge; it contains
no game data and does not link or copy that project's source. The manual was used to resolve the
parameter meanings of `$1C VIBRATO`, `$1D/$1E PITCHSWEEP`, `$50 SETUP_LFO`, `$0E PANNING`,
`$0F` volume ramp and the REE (Appendix 5).

The input driver is **`n64musyx`** (`core/src/codec/n64/musyx.cpp`, registered beside the EAD
`n64` input driver). It reads a raw cartridge, not an EAD `N64S` set. Both the Music and Sound
Effects tabs are populated by the driver's catalogue. There is no second output driver:
`n64musyx` targets the existing `n64` output driver. Its canonical hub/display model therefore
exports through the registered **N64 MML** writer, not a byte-exact MusyX `_SNG` re-compiler.

## Retail measurements (US Rev 1)

`tests/n64_musyx` with `AKSEQ_ROGUE_ROM` set measured:

| item | count / fact |
|---|---|
| ROM asset envelope | located structurally (not by file name or a hard-coded Rev 1 base); US v1.0 and Rev 1 layouts both accepted |
| `_SNG` assets | 97 |
| song rows with a valid ROM song-table name | 95 (two `_SNG` assets are unreferenced by that table) |
| SoundMacro pool | 330 macros, 46 ADSR records, 165 `sdir_SND` samples |
| `proj_SND` | 36 group sections, 98 song-id bindings, 128 SFX entries |
| referenced regions | 3,275 |
| region events | 50,717 (variable length: `{u16 deltaTicks, u8 a, u8 b}`, plus `u16 duration` only when a note; `a=b=FF` terminates) |
| note events | 46,045 |
| program / controller / other events | 139 / 3,983 / 550 |
| pitch-bend lane points / delta events | 543 / 493 |
| modulation-wheel lane points / delta events | 1,444 / 1,423 |

### The variable-length region-event correction

The recomp explorer reads region events from `region + 0x0C` in fixed 8-byte records. On this Rev 1
cartridge that produced impossible ticks such as `0xFFFF0005` and could not be a working song
(its JS renderer reports the same corrupted ticks). Reading the raw regions shows a **variable-
length** stream at `region + 0x0C`:

* every event begins with big-endian `u16 deltaTicks`, `u8 a`, `u8 b`;
* a note (`a < 0x80`) is followed by big-endian `u16 duration`; a program/controller event
  (`a >= 0x80`) has no duration;
* `a == b == 0xFF` terminates the list;
* the region-relative tick is the **cumulative sum of deltaTicks**.

For example, logo1 region 0 is four controller events (`a` 200/203/205/207, `b` 135) at ticks
1920, 2016, 2112 and 2208 with no duration fields; logo1 region 2 is a run of notes with 96-tick
deltas and durations. Our first attempt used a fixed six-byte
`{u16 tick,u16 a,u8 b,u16 duration}` order and then the right order but treated tick as absolute. Both
were wrong: the first threw away velocity/pitch fields on every record after the first, and the
second moved every note to its delta instead of its position. With the variable-length cumulative
layout all 3,275 referenced regions parse within their regions with no overrun; the corpus has
50,717 events, 46,045 of them notes, maximum 472 events in a region, and the same 50,717 total the
recomp explorer's own event count reports. This is a correction to the reusable published notes.

`c1l1_theme` (Rev 1 song id 7; header 120 BPM, loop tick 384, loop end 35,712) resolves 12 hub
tracks, 349 hub notes/sample segments, 131 instrument variants (from 17 unique SoundMacros) and 7
vibrato macro measurements after the SoundMacro VM pass. A 20 s native render is non-silent; the
retail-gated test checks planned == planned-with-sample == 349.

## LFO and modulation measurements (all 330 macros / all 97 `_SNG`)

The manual's command tables give the fields; the recomp docs give the arithmetic the shipped
engine actually applies. Both are recorded where they disagree.

| mechanism | opcode / carrier | retail count | measured range |
|---|---|---|---|
| Vibrato, pitch sine | SoundMacro `$1C` | 105 operations | 103 enabled periods: 2–64,000 ms, **0.015625–500 Hz**; 0–6,000 cents peak-to-peak |
| Pitch sweep 1 | SoundMacro `$1D` | 0 | not present in this cartridge |
| Pitch sweep 2 | SoundMacro `$1E` | 0 | not present in this cartridge |
| General sine LFO 0/1 | SoundMacro `$50 SETUP_LFO` | 16 operations | 200–470 ms; **2.1277–5 Hz** |
| Mod-wheel lane | `_SNG` region lane -> CC1 | 1,444 points | accumulated 14-bit deltas, clamped to 0..127; not a fixed-rate oscillator |
| Controller-record pushes | macro `$40..$46` | `$40` volume ×6, `$42` bend/rate ×53; no others | only these two records are fed by macros in the corpus |
| Pan sweeps | macro `$0E PANNING` | 3 | position + time + signed width |
| Volume ramps | macro `$0F` | 288 | target + time; linear in tick units |
| Instrument ADSR setup | macro `$0C` | 153 | 4 u16 little-endian: attack, decay, sustain, release (ms / 0..4096 / ms) |

Vibrato period distribution: 250 ms ×29, 64,000 ms ×26, 200 ms ×17, 190 ms ×5, 100 ms ×4,
4,000 ms ×4, 300 ms ×3, then singletons. Depth distribution: 30 cents p-p ×61, 20 cents ×7,
14 cents ×6, 1,000 cents ×4, 16 cents ×3; the widest are 4,000 and 6,000 cents p-p.

**Manual correction to the recomp JS:** the manual defines `$1C VIBRATO` as signed `Level` in
key-steps (b2), `Levelfine` in cents (b1), mod-wheel scaling, an ms/ticks flag and the period.
The public explorer notes treated b1 as a "fine blend percent" and b2 only as semitones. The
importer uses `depth = abs(s8(b2)) + b1/100` semitones (peak). The manual calls the waveform
triangular; the measured reference's CPU/RSP table path is the quarter-wave sine with ±4096
amplitude. The report names both. `SETUP_LFO` agrees with the manual: the high u16 is period in
milliseconds, and zero disables it.

`PITCHSWEEP` is implemented structurally in the report if present (`period = Times ticks`,
`step = Add-value Hz`, rising sawtooth, amplitude `step × period` in the engine's playback-rate
units), but this title uses none. `tests/n64_musyx` constructs a synthetic `$1C` site with
period 200 ms and 15 fine cents and asserts the hub receives 5 Hz / 30 cents peak-to-peak.

## Reverb / DSP effect rack

`N64ReverbSystem::MusyX` is a separate Factor 5 Reverb Effects Engine (REE), not an EAD AL preset.
The manual's Appendix 5 gives the signal path:

1. voices write their aux send into a circular delay buffer whose length is rounded up to a
   multiple of 192 samples (plus 192);
2. up to eight reflections read earlier offsets, each scaled by its own gain;
3. their sum is the wet return (mixed to both stereo channels here);
4. a 4-point FIR of that tap sum, scaled by the feedback-volume Q15 gain, is added to the new aux
   input written into the delay buffer.

The measured menu/model-viewer preset table carried in `musyx_info.h` uses one tap:
menu A/B = 155 ms delay, tap `0x7800`, FIR gain `0x4100`; menu C/model viewer = 160 ms delay, tap
`0x7800`, FIR gain `0x3200`; both have a 160 ms buffer and FIR `{0x051E,0x0F5C,0x1999,0x0800}`.
The importer reports these only for the measured song ids (US v1.0 ids 1/0x3B and 2/0x5E); all
other songs are reported dry, not assigned a made-up room. The manual allows eight taps at
runtime; the two shipped menu patterns above are one tap each.

Playback uses `play::MusyXReverb` inside `N64Renderer` when the song carries the MusyX system.
The N64 Reverb tab now lists **Factor 5 MusyX REE** and shows read-only MusyX rows (reverb on,
delay ms, tap/FIR gains, LFO record count, VIBRATO/SETUP_LFO counts, controller pushes, pan
sweeps, volume ramps, bend and mod-wheel event counts). The hub lanes also carry volume/pan/
reverb-send and the static macro vibrato so the editor's effect tabs can represent them.

## What the import does (and does not do)

* Resolves each `_SNG` note through `proj_SND` group -> channel setup -> program table
  (channel 9 uses the drum table) -> keymap/layer chain -> SoundMacro.
* Applies the macro's initial key operations before StartSample: `$18 ADDNOTE` (signed key steps
  and cents, original-key flag), `$19 SETNOTE` and `$1A LASTNOTE`. These are part of the pitch;
  for example, logo1 macro 150 opens with `$18 1 0 -19`, a 19-semitone drop that the first pass
  ignored. The note's `HubNote::pitch` is therefore final-key + cent detune, not the raw MIDI key.
* **Executes the SoundMacro VM** (see below): waits with tick/ms/keyoff/sample-end flags,
  call/return, conditional jumps, key-off traps, StartSample, ADSR/volume/pan ramps, note
  changes, vibrato/setup-LFO setup, age/priority and controller-record pushes. The straight-line
  helper remains as a conservative fallback, but the actual note path comes from the per-tick VM.
  This fixes, for example, logo1 track 13: its first note plays sample 77 for 120 ticks and then
  sample 34 for the sustained part, where the first importer repeated sample 77 for the whole
  note and sounded like a plucked instrument.
* **Flattens every StartSample into its own hub note segment.** A voice is not one HubNote: each
  sample start gets the VM's pitch/detune, start volume and a fitted native envelope; the
  following sample start closes the previous segment. `logo1` resolves 534 voices into **778**
  segments; 244 voices change sample (macros 37,112,173,212,213,216,218,221). Each
  `(macro, sample, envelope)` gets an instrument variant, and the hub program lane points at it;
  identical source samples share the cached encoded row but keep their own native envelope row.
* The decoded MusyX ADPCM sample is stored in `N64NativeBank` (source rate and root intact). The
  hub score states the same instrument regions and native sample ids (`n64musyx:smp:<row>`), so the
  N64 renderer sounds the central score, not a second decode of the sequence.
* **Volume/ADSR:** raw ADSR tables are used when no `$0F` volume ramp is active. For a ramped
  sample the VM measures the effective envelope (`ADSR × C[macro volume]/C[start volume]`). The
  initial attack/decay/sustain stays on the native ADSR; the **last hold plateau** before the
  final ramp becomes the note's hold duration and the ramp itself becomes a native linear release.
  The measured key-off fade is a fixed 20 ms (`$11`; the raw ADSR release word is a high-bit mode,
  not a 56-second fade), while a macro `$0F` fade can be longer (e.g. 1.45 s for sample 34).
  Fitting one decay across the whole trace was the "far too much release" bug: a 4.5 s string/pad
  note faded from tick 0 instead of holding for its 2.7 s key-off wait and releasing for 1.8 s.
  Segment velocity is `(volume/0x7F0000)^1.1`, so the hub's squared-velocity law matches the
  engine's `C[vol]` curve (~x^2.2). This is why low-velocity harp layers no longer drown the
  string layer.
* The canonical AKAO-shaped model carries notes, programs, volume and pan for display and the
  registered N64 MML output. It is not byte-faithful to `_SNG`.
* **Named limits, in the import report:** the VM runs control flow, sample starts, pitch and the
  effective volume envelope; controller-record values and LFO phases are tracked in VM state but
  are still not turned into time-varying per-voice hub lanes (only the static vibrato and
  CC7/10/91 lanes reach the rack). Region pitch-bend lanes are measured and reported but not yet
  applied as a hub pitch trajectory. The manual's unused opcodes (PIANOPAN, PITCHSWEEP1/2,
  SETPITCH, SENDFLAG, REV_LEVEL, AGE_CNTVEL, variable arithmetic and the other setup selectors)
  are flagged unsupported; none occurs in the 330 Rogue macros. The native MusyX `_SNG` writer is
  not present — output goes through the existing N64 MML writer.

## The SoundMacro VM (2026-12-22 continuation)

`runMusyxMacroVm` in `core/src/codec/n64/musyx.cpp` is a clean C++ reimplementation of the command
interpreter described by the manual and the recomp `musyx-voice-mixing.md`. It runs one voice at
the engine's 384-sample audio tick (22,050 Hz), with the song's tempo-map rate per tick (logo1 is
**not** a constant 104 BPM: its tempo entries are 135 at tick 0, 145 at 2304, 140 at 11520, 122 at
17664, 125 at 23808, which changes note and wait lengths).

All **28** opcodes that occur in Rogue's 330 SoundMacros are executed:

* flow/control: `$00` END/return, `$01` conditional return, `$03` conditional jump, `$04` WAIT_TICKS,
  `$06` PLAYMACRO/call, `$07` WAIT_MS, `$28` TRAP_KEYOFF;
* samples: `$10` STARTSAMPLE, `$11` KEYOFF/release, `$12` STOPSAMPLE;
* volume/pan/timing: `$0C` SETADSR, `$0D` SCALEVOLUME, `$0E` PANNING (with sweep), `$0F` ENVELOPE
  / volume ramp, `$30` ADDAGECOUNT, `$31` SETAGECOUNT, `$36` SETPRIORITY, `$37` ADDPRIORITY,
  `$38` AGECNTSPEED;
* pitch/note: `$17` RNDNOTE, `$18` ADDNOTE, `$19` SETNOTE, `$1A` LASTNOTE, `$1C` VIBRATO,
  `$33` PITCHWHEELR;
* controllers/LFO: `$40`/`$42` controller-record pushes, `$50` SETUP_LFO.

The VM implements the `startWait` flags from the engine: finite ticks/MS waits, infinite waits,
key-off release waits, sample-end waits, random waits with the per-voice seed, and key-off traps.
It resolves `SETADSR` from the pool's byte-swapped u16 table, `$0D` volume scaling, `$0E`/`$0F`
ramps, note/detune changes, vibrato state, age/priority state, controller records and the two
general LFO periods. A sample-end/loop tracker uses the sdir root/rate/loop fields so a one-shot
sample really ends while a looped sample keeps its voice alive.

Measured against the recomp JS VM for `logo1` (same parsed 534 voices, correct per-tick tempo):
the two implementations' `(track, sample-start tick, sample id)` multisets agree on **all 778**
events — **0 missing, 0 extra**. The public JS renderer uses the raw ADSR release word for its
tail, while the C++ renderer maps the measured hold plateau plus the fixed 20 ms key-off fade /
macro volume-ramp release; the sample-start agreement is independent of that envelope difference.
The retail test pins the concrete beat:

```
logo1 track 13, first voice: sample 77 at tick 96 (120 ticks, raw ADSR),
                              sample 34 at tick 216 (75 tick hold, 0.775 s energy-matched release), pitch 54.98
```

The test also checks `logo1` total 534 -> 778 segments and `fx.unresolvedOps == 0`. On the
fixture-free synthetic cartridge the macro explicitly executes ADDNOTE +2 semitones/+50 cents,
two StartSample calls around a 20 ms wait, a `$0F` ramp to zero over 100 ms and a `$11` release;
the expected 4 hub segments and the second variant's held-level plus release-tail envelope are
asserted.

### External logos-theme cross-check (not a gate)

The user supplied <https://www.youtube.com/watch?v=4BYYPLDouKI> (the 35.56 s *Logos* soundtrack
track). It was decoded locally to WAV only for measurement and is not committed and not an
oracle. The first-start-sample-only render scored high on coarse chroma (**0.930 at zero offset**,
0.963 at +0.2 s) but used the wrong instruments (the attack sample repeated over the sustain).
That is a warning not to use a coarse aggregate as the decision. After the VM flattening, the
render after the corrected hold/release shape has **RMS 0.122 vs 0.124** for the compressed
YouTube file, aligned envelope correlation **0.632**, and 12-bin chroma **0.958 at zero offset /
0.975 at +0.2 s** (the YouTube file has a
~0.25 s lead-in). The sample start events now agree with the reference VM as recorded above;
remaining perceptual differences are in the approximated per-voice volume/pan curves and
controller records, not in which sample starts when.

## Fixes (2026-12-22): offsets, vol2, CC7, energy-matched release, reverb wiring, caching

* **`$10 STARTSAMPLE` offsets:** all three modes (`b0=0` fixed, `b0=1` `(127 - vol>>16) * w1 / 127`,
  `b0=2` `(vol>>16) * w1 / 127`, clamped to `[0, frames - 1]`) are now preserved on `MusyxVmStart`,
  `ResolvedVoice` and `ArtVariant`, and sliced in `N64NativeSample::pcm` / `sourcePcm` (handling
  non-looped, pre-loop and in-loop rotation). Variable (`b0 != 0`) offsets are bucketed to 256
  samples to limit variant proliferation.
* **`$0D SCALEVOLUME` `vol2` flag:** when `(w1 >> 8) & 0xFF != 0`, base volume is the incoming
  `vol2` (`options.velocity << 16`), matching Rev 1 ROM `0x8008c2f8..0x8008c318`. Same-tick
  post-`STARTSAMPLE` scaling also updates the start segment volume.
* **`$18/$19/$1A ADDNOTE` signed clamping:** uses `std::clamp(base + sq(b2), 0, 127)` without
  unsigned `& 0xFF` wrapping.
* **`CC7` volume curve:** emitted into `ht.controls` through `pow(cb.value / 127.0, 2.2)` instead
  of linearly.
* **Energy-matched `$0F` release:** replaces raw full ramp duration (`totalEnd - fitHold`) with
  trapezoid-integrated energy over the post-hold envelope (`3 * E / y0^2`, clamped to
  `[0.020, totalEnd - fitHold]`), matching linear release energy to MusyX's `C[vol]` ramp decay.
  This shortens `logo1` sample 34 from `1.445 s` to `0.7754 s`.
* **Menu C reverb wiring:** moved `playback_.setN64ReverbParameters(params)` from the dead
  `loadGcImportedSong` block into `loadN64ImportedSong` in `ui/shell.cpp` (guarded by
  `imported.musyxFx != nullptr && imported.musyxFx->reverb.present`).
* **Startup latency:** added `CachedMusyxRom` (keyed by size + sampled FNV-1a fingerprint) caching
  the parsed manifest, inflated assets, `_SNG` bytes, decoded PCM and native-rate SPU ADPCM blocks
  (via `play::rateTuningShift(sd->rate)` instead of 44.1 kHz resampling). Removed `vmPeak` from
  `ArtKey` and bucketed attack/decay to 5 ms, sustain to 1%, release to 50 ms. `c1l1_theme` dropped
  from 131 to 50 instrument rows; `logo1` has 111 rows and imports in **10.7 ms** once cached.

## Verification

```
pwsh -File tools/devbuild.ps1 -Target n64_musyx,n64_reverb,driver_registry,loc_catalog `
  -Test "n64_musyx|n64_reverb|driver_registry|loc_catalog"
$env:AKSEQ_ROGUE_ROM = "<repo>/RogueSquadronN64/Star Wars - Rogue Squadron (USA) (Rev 1).z64"
build-ui\tests\n64_musyx.exe
```

`tests/n64_musyx` always runs its fixture-free synthetic cartridge (envelope detection,
`pool_SND`/`sdir_SND`/ADPCM, variable-length `_SNG` events, group program, SFX table, VIBRATO
fine-cents law, the two-StartSample plus `$0F` ramp macro with energy-matched release, and
`STARTSAMPLE` fixed/variable offset slicing + `SCALEVOLUME vol2`). With `AKSEQ_ROGUE_ROM` it
additionally checks the retail counts above (**61 checks, 0 failures**), that
every planned MusyX note has a native sample, and renders 20 s through the real `N64Renderer`.
`tests/n64_reverb` adds the Factor 5 REE impulse test (no wet before the 4-sample-aligned delay,
unity tap on both channels, reset clears the ring).
