# SNESMOD: Impulse Tracker modules converted to S-DSP SPCs (docs/254)

## Scope and corpus

SNESMOD is the Impulse Tracker module format read on the Super Famicom by the `sm_spc.asm`
SPC700 program shipped with SMCONV.  The corpus used to derive this reader is the user's
`I:\music work\gen\boss` set: **49 `.spc` files** (4 root tests plus 45 completed songs under
`Completed/`), all produced by the extended converter embedded string
`SMCONV v0.1.6 (C) 2009-2017 Mukunda Johnson ... Modifications to conversion tool by Augustus Blackheart.`
Current upstream SMCONV is not the producer of these files.

Every corpus snapshot has:

* PC and driver code at ARAM `$0380`;
* the **module header at ARAM `$1AC1`** (upstream SMCONV places it at `$1A00`; both are probed);
* the timer code `MOV Y,#$4E / MOV A,#0 / DIV / MOV $FA,A` at ARAM `$0745` (upstream uses
  `#$50`).  The probe reads this signature and the module structure, never a filename or title;
* all-zero DSP snapshot registers (the snapshot was taken before the driver initialized the S-DSP).

The probe accepts a structurally valid module at the preferred known address or scans ARAM for one.
The packed pattern grammar is strong enough that random ARAM is not claimed.

## Timer law

The driver writes:

```
target = floor(numerator / tempo)       numerator $4E00 (extended) or $5000 (upstream)
```

The SPC700 timer target n has a period of n ticks of the 8 kHz input (target 0 is the 256-tick wrap),
so the driver tick rate is `8000 / (target ? target : 256)` Hz.  `Module_ChangeTempo` divides into
`YA = $4E00` (or `$5000` in an upstream driver) and writes **only A**, the low byte, to `SPC_TIMER0`:
`target = (numerator / tempo) & 0xFF`.  At the model's **PPQN 24**,
`BPM = 2.5 * tickRate = 20000 / target`.

Measured against the IT timing the converter was given:

| IT tempo | numerator $4E00 | target | tick rate | model BPM |
|---|---|---|---|---|
| 125 | 19968 | 159 | 50.31 Hz | 125.79 |
| 140 | 19968 | 142 | 56.34 Hz | 140.85 |
| 238 | 19968 | 83 | 96.39 Hz | 240.96 |

The tiny differences are the driver's integer division and 8-bit timer write.
The older `8000/(256-target)` reading of this driver family is not the law SNESMOD's own
`DIV` was written for.

`Txx` follows the driver's exact branches.  The real `Command_Tempo` image is read from the SPC.
The supplied SMConv source writes unsuffixed immediates in decimal, so its `cmp a,#80` is 80
(**`$50`**), not `#80h` (128); all 48 corpus drivers encode `$50`.  Reading the byte from the
driver keeps the decoder tied to the image's actual clamp.  It detects the literal `CMP A,#$20 /
CMP A,#floor / MOV A,#floor` sequence and carries `SnesModProbe::tempoFloor`; a `$80`-floor build is
also accepted.

* `T20..T(floor-1)` becomes exactly the floor (`$50` in the corpus);
* `T(floor)..TFF` sets the tempo byte directly (there is no `$C8` ceiling in the driver);
* `T10..T1F` adds the low nibble to the current tempo (8-bit arithmetic);
* `T01..T0F` subtracts with the same floor.  `T00` is in the down branch too, so it raises a tempo
  below the floor to the floor and otherwise leaves it alone.

Drowning's header tempo is `$63` and its `T63/T83/T94/TAA/TB5/T63` stream stays at 99.5 BPM for
`T63`; the old decoder treated the source's `#80` as `$80`, which made the early and final sections
run at 128 BPM instead of the driver's actual timing.

The decoder carries `Sequence::snesModTickNumerator`; the hub projection, the editor's
`findTempo`, and the playback bridge all call the one `snesModBpmFor()` law.

## Module header (offset from the module base)

| offset | bytes | meaning |
|---|---|---|
| `$00` | 1 | initial volume (`0..128`), driver's `mod_gvol` |
| `$01` | 1 | initial tempo byte |
| `$02` | 1 | initial speed (ticks per row) |
| `$03..$0A` | 8 | channel volume (`0..64`), driver's `ch_cvolume` |
| `$0B..$12` | 8 | channel pan (`0..64`; `65+` = surround bit, centre 32) |
| `$13` | 1 | echo volume left, signed EVOL |
| `$14` | 1 | echo volume right, signed EVOL |
| `$15` | 1 | echo delay EDL (`0..15`, 16 ms units; 0 disables echo writes) |
| `$16` | 1 | echo feedback EFB, signed |
| `$17..$1E` | 8 | FIR coefficients FIR0..7, signed |
| `$1F` | 1 | EON enable mask, bit per channel |
| `$20..$E7` | 200 | sequence positions (`0..253` pattern, `254` skip, `255` end/restart) |
| `$E8..$127` | 64 | pattern pointer low bytes |
| `$128..$167` | 64 | pattern pointer high bytes |
| `$168..$1A7` | 64 | instrument pointer low bytes |
| `$1A8..$1E7` | 64 | instrument pointer high bytes |
| `$1E8..$227` | 64 | sample pointer low bytes |
| `$228..$267` | 64 | sample pointer high bytes |

Pointers are absolute ARAM addresses; `$FFFF` means absent.  Instrument `+1 == $FF` is the
converter's "no sample" sentinel (measured on Sonic 1 Green Hill instrument 3): the row is valid
but selects no playable sample.

## Pattern rows

At a pattern pointer, byte 0 is `rows - 1` (rows 1..256).  Each row is:

* a **hint** byte (skipped by the driver);
* an **update bits** byte (bit per channel);
* for each set channel: a **maskvar** byte.

In maskvar the high nibble says which fields are newly read — `0x10` note, `0x20` instrument,
`0x40` volume column, `0x80` effect+parameter — and the low nibble says which fields are active
this row.  A low bit without its high bit reuses the channel's previous value.  The note byte is
the IT note index (`0..119` notes; `253` fade, `254` cut `^^^`, `255` off `===`).  The effect byte
is the IT letter as `1..26`.

The sequence runs one position at a time.  `Bxx` jumps to a sequence position at the end of the
row (the corpus uses this: Sandopolis pattern 7 row 63 jumps to position 2); `Cxx` breaks to the
next position only for operand 0, matching the driver.  A `255` sequence byte restarts at 0, and
`254` skips.  The decoder records the actual loop edges, so a song that jumps into position 2 loops
from that position's tick, not necessarily from tick 0.

## Instruments and samples

Instrument payload (`+0` fadeout, `+1` sample index, `+2` global volume, `+3` pan with bit 7 =
ignore, `+4` envelope byte length; when non-zero `+5` sustain offset, `+6` loop start, `+7` loop
end, then 4-byte nodes from `+8`: level `0..64`, duration ticks, signed interval delta in 8.8 fixed
point).  `$FF` in the sustain/loop bytes disables that edge.  The software envelope is stepped by
the driver; its level is part of the GAIN chain below.

Sample payload: `+0` default volume (`0..64`), `+1` global volume (`0..64`), `+2..3` **signed**
16-bit pitch base, little-endian (64 units per semitone relative to 8363 Hz at IT C-5), `+4` DIR entry index,
`+5` pan with bit 7 = ignore.

The sample directory is at `DIR << 8` (usually `$0200`); each four-byte entry is start/loop
absolute ARAM.  The bank builder walks BRR until its END block and passes it through the shared
`decodeBrr -> transcodeSnesBrrSample` path, recording the DIR slot, source BRR offset and loop for
the native engine and future SPC export.
The corpus snapshots were taken before the driver writes the DSP registers, so the snapshot's
`DIR` byte is zero.  The probe, the bank builder and both playback paths therefore use page 2
whenever the captured `DIR` is zero (the value the driver's `SETDSP(DSP_DIR, 2)` installs).

The row tuning is derived, not guessed:

```
c5 = 8363 * 2^(pitchBase / 768)          Hz at model key 72 (IT C-5)
baseUnityKey = 72 - 12*log2(c5 / 32000)  S-DSP unity is 32 kHz
unityKey = round(baseUnityKey) - rateTuningShift(storedRate).semitones
fineTuneCents = (round(baseUnityKey) - baseUnityKey) * 100
              + rateTuningShift(storedRate).cents + loopPitchCorrectionCents
```

`pitchBase` is `int16_t`, not an unsigned field.  A sample whose C5Speed is below 8363 Hz stores a
negative value (for example `0xFF4E = -178` on Act Clear); reading it unsigned makes the computed
C5 frequency astronomically large and gives the bank row a nonsense unity key, which is heard as an
arbitrary off-pitch instrument.

The cents residual goes **from the rounded key back to the exact key** (`round - exact`).  Writing
`exact - round` doubles the rounding error: a sample whose exact unity key is 70.44 gets key 70 plus
-44.7 cents, while the wrong sign gives +44.7 cents, leaving it about 89 cents sharp.  This affected
every sample whose unity key fell between semitones and was the remaining "some SPCs are out of
tune" defect after the signed-pitch fix.  The corpus sweep recomputes this law from each module
sample and checks all 481 bank rows.

The rows use direct-gain mode (`driverGain = $7F`): the software volume envelope is already baked
into the hub `Volume` lane, so the hardware row itself must not add a second envelope.  Hardware
ADSR commands replace that lane when present.

## Driver state and the measured GAIN law

The upstream `Channel_ProcessAudio` computes the 7-bit S-DSP GAIN value as the fixed-point product:

```
V (channel/sample default volume, 0..64) * CV (channel volume) * SV (sample global volume)
  * GV (instrument global volume) * VEV (software envelope, 0..255)
  * FADE (key-off fadeout, 0..255) * module volume (0..255)
```

Each factor is shifted as in the assembly (`<<2` for V/CV/SV, `<<1` for GV/module global volume), the
high byte of each unsigned MUL is carried into the next, and the final high byte is shifted right
once.  The decoder implements this chain and emits a `Volume` control whenever the result changes.
Key-on resets fade/env state; key-off starts the fade when no envelope (or a looped envelope) applies;
a held envelope node stops at the sustain offset.

The driver's volume column is per-tick state, not a note property:

* `00..40` sets the channel/sample volume on tick 0;
* `41..4A` fine volume up, `4B..54` fine volume down (tick 0 only);
* `55..5E` volume slide up, `5F..68` volume slide down (ticks > 0);
* `80..C0` sets panning.

The slide rates are `value - 0x41`, `value - 0x4B`, `value - 0x55`, `value - 0x5F`; the SPC700's
`CLRC` + `SBC` / carry-using `ADC` pairs account for the one-unit offsets.  The volume column is
only processed on rows whose update bit includes that channel.  In `sdrel.spc` the note's volume
slide runs through rows 3..7 and then stops at a nonzero value when later rows omit channel 4; a
decoder that keeps sliding on empty rows or uses the off-by-one rate fades the noise to silence.

## Pitch effects and glissando

The extended driver implements the tracker pitch commands on `t_pitch`, the transient copy of the
persistent `ch_pitch` made at the start of every tick:

* `Exy`/`Fxy` slide the persistent pitch down/up (normal `xx*4` on ticks > 0, `Fx` fine and `Ex`
  extra-fine on tick 0);
* `Gxx` on a note row updates `ch_note` to the target but **does not retrigger the note**: sample
  and persistent pitch stay where they are and ticks > 0 pull `ch_pitch` toward `target * 64` by
  `xx*4`.  The row still calls `Channel_ResetVolume`, so the software envelope restarts even though
  there is no new DSP key-on or sample start.  `Gxy` on a row without the note column targets the
  current `ch_note`;
  the packed pattern row's low nibble says which fields are active on that row while the high
  nibble says which are newly read, so a row can have an effect active with no new command bytes
  and reuse the previous G.  The decoder must therefore test that the current row's effect bit is
  set before treating a stored `patCmd == 7` as a glissando.  Testing the stored command alone
  turned every later note on that channel into a slur until another command appeared, dropping the
  effect-inactive attacks after Sandopolis's first Gxx; Sandopolis track 1 lost the attacks at
  ticks 198/204/210/228/384 and Mystic Cave lost 91 notes;
* `SCx` zeroes `t_volume`/`ch_volume` when `mod_tick == x`; it is not a key-off and the envelope and
  voice keep running.  `SDx` with `x > 0` suppresses `TF_START` until `mod_tick == x`: the previous
  note keeps sounding through the wait and the new note/key-on lands at tick `x`.  The old decoder
  emitted both an immediate and a second delayed note, which is what broke Sandopolis's short
  percussive rests and made notes double-attack;
* `Hxy`/`Kxy` vibrato, `Jxy` arpeggio and `S3x` waveform selection are tick LFOs.  They modify only
  the transient pitch and must not accumulate into the persistent pitch; `Hxy` uses the driver's
  128-entry fine-sine table and its history-byte quirks for the negative half and other waveforms;
* `E/F`, `G`, `H`, `J`, `K`, `N`, `P` and `S` parameters share the driver's command memory rules
  (single-parameter recall on a zero parameter, two nibbles remembered independently).

The decoder emits the persistent + transient pitch as a signed 1/64-semitone `Tuning` control on
every tick where it changes.  The hub projection keeps the pattern key as `HubNote::pitch` and turns
those points into one-tick `HubPitchSlide` events, so both the native S-DSP engine and the Player
path render bends, vibrato, arpeggio and glissando without re-defining the note.

A new note resets the sounding pitch to its own base in `Channel_StartNewNote`, so a tuning offset
still in force must be emitted again at that note's start even when its value equals the previous
note's last offset.  Continue Earned repeats `EF1` (-4/64 semitone, fine pitch-down 1) on its
tracks 4-7 note rows: without the re-emission the first note detunes and every later note loses the
offset.  The decoder now forces a `Tuning` event at each note start whenever the offset is nonzero.

## Effects and the extended Super SNESMOD commands

The extended driver adds M/Z and S commands beyond upstream `sm_spc.asm`.  Decoded state that lands
in the hub or bridge:

* `Mxx`: `$00..$40` sets channel volume (`ch_cvolume`); `$7F` selects direct GAIN; `$80..$FF`
  enables hardware ADSR and writes **ADSR1** (`%Adddaaaa`).
* `Zxx` with no ZMODE: writes **ADSR2** (`%rrrlllll`, sustain rate/level).
* `S96..S9F` set a per-channel ZMODE (`S99` master volume, `S9A` echo volume, `S9B` echo feedback,
  `S9C` echo delay and wavetable parameters, plus filter/noise-sweep modes).  `Zxx` then acts on
  that mode; the decoder preserves the command as an event and applies the model-visible changes.
* `S01/S02` toggle one channel's EON bit; `S03/S04` enable/disable all; `S0D..S0F` reset echo
  delay/volume/feedback; `S37/S38` disable/enable echo writes; `S39` resets echo/filter settings.
* `S48/S49` enable/disable the wavetable cycle.
* `S91/S92/S93` are channel surround, mute and unmute.  `S92/S93` alter `CF_MUTE`, which makes
  `Channel_ProcessAudio` write zero output for the channel without stopping its envelope.  The
  decoder folds this into the per-track `Volume` lane (0 while muted, the computed GAIN again on
  unmute), so both the native engine and the AKAO Player path honour it.
* `S05..S08` are PMON (pitch modulation): `S05` enables PMON on the current voice, `S06` disables
  the current voice, `S07` enables all voices and `S08` disables all.  `S09..S0C` are NON (noise):
  `S09` enables noise on the current voice, `S0A` disables the current voice, `S0B` enables all and
  `S0C` disables all.  The SPC700 dispatch does `CLRC` + `SBC #3` / `SBC #7`, which subtracts 4 / 8
  (borrow-in), landing on the driver's `enable_one` / `disable_one` / `enable_all` / `disable_all`.
  Early SNESMOD documentation had the S09/S0A polarity backwards; the source, the SPC binaries and
  the 186-second noise reference for `sdrel.spc` all agree that `S09` turns noise ON.
  A muted modulator voice (S92) still drives PMON: on the S-DSP the PMON input is the previous
  voice's envelope-stage output **before VxVOL/expression**.  The native engine therefore takes its
  PMON `outx` before `voice.volume`; feeding post-volume output made the S92+S05 combination silent.
  The PMON pitch register is 14-bit with unity at `0x1000`: `P = baseStep32k * 4096`, and PMON
  multiplies that register by its factor.  The engine had scaled this register by `16384` and
  clamped it at `0x3FFF`, so any carrier note above its sample's root key (base step > 1) collapsed
  to the root pitch.  That was Continue Earned's single-tone fault: every PMON carrier was folded
  onto C5.  Using `4096` restores the written melody while keeping PMON's 0..1.99 factor.  The
  final step is then capped at 4 source samples per 32 kHz tick on S-DSP hardware sessions (the
  chip decodes at most one BRR group per tick), so PMON cannot advance past the hardware ceiling;
  software mixers keep their own `maxPitchStep`.
* `S1x/S2x` set the shared noise clock to `x` / `x+16`; `S4A..S4F` and `S54..S5F` are noise sweeps.
* The upstream `S3x/S4x/S5x` waveform and swing commands are preserved as controls.

## Echo

The header's EDL/EFB/EVOL/FIR/EON is copied into `SnesEchoState` (`sequence.snesEcho`; the
decoder's `song.echo` is the initial header state).  `SetupEcho` writes `FLG=$20` (echo-write
disabled), clears EVOL, copies FIR/EFB/EON/EDL, and — when EDL is non-zero — enables echo and
writes EVOL scaled by MVOL.  The driver's boot MVOL is `$50` (80), which the model carries as
`mainVolume`.  Each `S0x`/Zxx echo command is emitted as a replayable control and also updates the
runtime state; `EchoVolume` changes land as `HubEchoVolumePoint` ticks in the hub projection.
`EchoOn`/`EchoOff` are per-track `ReverbSend` controls; the bridge translates them to AKAO
`0xC2/0xC3`.

## Pulse width modulation (treated like Chrono Trigger)

`S48` replaces sample 0 with the wavetable cycle; the corpus wavetable sample is a 32-sample pulse
at 16744 Hz and `pitchBase` about 769.  That is the same role as Chrono Trigger's driver-resident
pulse, so the SNESMOD bank calls the **same** `appendCtPwmPulseRow` model:

* 31 duty frames, duty `33/64 .. 63/64`;
* one update per emulated frame at `60.0988 Hz`;
* triangular LFO at `3.048 Hz`, period `19.716` frames;
* one silent attack block and a 112-sample loop (56 kHz stored-rate row, unity key/tuning folded
  exactly as CT's row).

The row is named `PWM pulse (wavetable sample 1)` and carries the module sample's own DIR slot.
Every instrument that names sample 0 maps to that row.  The bridge/Player path animates the bank's
`PwmPulse`; the native S-DSP engine has no animated-wavetable path yet, so S48 songs use the
bridged Player (the same route CT pulse songs use).  Non-S48 SNESMOD songs keep the native S-DSP
engine through the hub projection.

## Playback and hub projection

Source documents use `SourceDriver::SnesMod` with 8 tracks, PPQN 24 and raw tracker events:
`Note`, `ProgramChange`, `Volume` (full 7-bit GAIN), `Pan`, `Tuning` (signed 1/64 semitone),
`Adsr1/Adsr2/AdsrOff`, `EchoOn/Off/Routing/Enable/Volume/Feedback/Delay`, `WavetableCycle` and
descriptive controls for every other effect.  No target opcode is invented in the source model.

The hub projection (`projectSourceByteSequence`) maps:

* `Volume` to the per-track Volume lane; `Pan` to the Pan lane;
* hardware ADSR commands to `HubAdsrLane` via `envelopeLaneFromSdspRegisters`, with `AdsrOff`
  restoring the bank row's constant-gain envelope;
* echo routing to per-track ReverbSend and EVOL commands to `HubEchoVolumePoint`s;
* tempo to the measured timer law and the caller-supplied loop edges;
* `NoiseOn/Off` and `NoiseClock` to `HubNoiseState` (chip-wide NON mask and FLG.NCK);
* `PitchModOn/Off` to `HubPitchModState` (PMON mask);
* per-tick `Tuning` to `HubPitchSlide` events.

The AKAO playback bridge (`snesModToAkao`) emits `0xA1` ProgramChange (through `programMap`,
instrument index -> sample row), AKAO notes with exact `0xA2 NextNoteLength` cues where needed,
`0xA8 Expression` for the Volume lane, `0xAA Pan`, `0xC2/0xC3` echo routing, `0xE8` tempo periods,
raw ADSR field opcodes (`0xAD..0xBF`), `0xC0` for coarse pitch-slide tuning, `0xC4/0xC5` noise
on/off, `0xAC` noise clock, and `0xC6/0xC7` pitch-modulation on/off.

The native S-DSP engine applies both the 8-bit NON and PMON masks dynamically, with the snapshot's
captured values as the initial state when no hub lane is present.  They are separate from the
track-level noise switches: the mask is the actual register state and therefore survives moves of a
track's voice.

## Verification

`tests/snesmod_spc.cpp` (target `snesmod_spc`) checks:

* timer law values (125.79 / 246.91 BPM, 8-bit target wrap and `Txx` range mapping);
* `test.spc`, `firtest.spc` (EDL 5, EFB 80, EVOL 40/40, EON 3, S99 + ZMODE), `sdrel.spc`, Sandopolis
  (842 notes after delayed notes are emitted once and its 5 Qxy retriggers are included, loop
  768..3072, 17 instruments, 16 samples,
  32 envelope nodes, S48);
* bank building, every row's DIR slot, the 31-frame CT PWM law and instrument 16 -> PWM row;
* hub projection: 8 tracks, PPQN 24, timer BPM, loop, Volume controls, ProgramChanges, envelope
  lanes, echo state, noise and PMON mask lanes;
* bridge: 8 tracks, note count, ordered events, Program/Expression/Pan/Tempo, PWM row mapping;
* synthetic M80-FF/Zxx ADSR and EchoVolume/EchoOn projection;
* `sdrel.spc`'s S09 noise and S2x clock lane: the native render keeps sustained noise energy after
  the short note envelope (spcplay's reference runs noise for the full 186 s capture);
* Sonic Boom's S05/S06 PMON lane: a with/without-lane native render differs (RMS 0.073), proving
  the mask changes reach the voice loop;
* Continue Earned's S92-muted/S05-modulated voices: the with/without-PMON render differs (RMS
  0.030476), proving muted modulator voices still feed the carriers and the mute lanes are not
  ignored; its solo PMON carrier's second note (76, above sample root 72) has 659 Hz power
  0.012137 against 523 Hz 0.000044, and the full native render's melody matches the reference
  instead of clamping to one tone at C5;
* Continue Earned's repeated EF1 detune: all 40 note starts on tracks 4-7 carry the -4/64-semitone
  slide at the new note's tick, not only the first note;
* Drowning's `$50`-floor tempo stream: the projected map is checked at ticks
  0/128/256/384/512/640 and the app timing correlates at 0.965 with spcplay at a constant 0.60 s
  startup lag;
* Sandopolis: 44 SCx cut events all carry a zero-Volume lane point at the cut tick, all 57 SDx
  delays place their note event at the delayed tick, and the kick instrument maps to its audible
  Sample 15 row and renders through the bridged Player;
* signed sample tuning: Act Clear's negative `pitchBase` row has a playable unity key, and the
  corpus sweep finds 0 out-of-range unity keys across 481 bank rows;
* rounded-key cents sign: Star Light sample 6 must land at `unityKey=78, fineTuneCents=-29`
  (the old sign doubled the residual in the opposite direction); the corpus sweep recomputes the
  exact law from every module sample and checks all 481 bank rows;
* Gxy glissando: Drowning's Gxy rows produce 321 hub pitch-slide points with nonzero per-tick
  tuning;
* Mystic Cave carries Gxx slides, SDx delays and SCx cuts and projects 1547 hub pitch-slide points;
* the packed-row effect-activation fix: Sandopolis channel 1 emits the five effect-inactive attacks
  after its Gxx run (ticks 198/204/210/228/384) while the G-active rows 132..197 stay tuning-only
  slurs, taking the song from 815 to 837 note starts (842 with Qxy's later retriggers) and Mystic
  Cave from 1187 to 1278;
* **the newer SuperNoFX hint-free pattern layout**: a 2022 driver's `Module_ReadPattern` starts with
  `mov y, #0` and reads the row update byte at offset 0, while the classic driver starts with
  `mov y, #1` and skips a hint byte.  The decoder identifies the layout from the driver's own
  machine-code signature.  Before this, `b61hm6.spc` was parsed one byte out of phase: valid notes
  became garbage commands, it decoded as 292 notes/1264 ticks and glitched audibly.  It now decodes
  2045 notes, 6912 ticks and loop start 256; the spcplay MCP oracle (the same file plays correctly
  there) exposed the mismatch between the two driver generations;
* **the library SNESMOD header scan**: a false header eight bytes before the relocated module could
  satisfy the old loose pattern check.  Candidate headers are now scored by how many *referenced*
  patterns parse, with unassigned playlist slots allowed as empty patterns.  All 112 detected
  SNESMOD files in `I:/Music Work/spc` decode with 0 zero-note files, 0 decode failures and 0 bank
  failures (previously 38 decoded to zero notes);
* **Qxy retrigger**: both the SNESMOD decoder and IT importer now make the retrigger counter persist
  across rows, reinitialise it on explicit note data, decrement it on tick 0 for Q rows with no note,
  and clear it on a row without Q.  They apply the driver's exact volume table (including the
  integer `×170/256` and `×3/2` operations) and re-attack the note.  `lttp_8`'s Q03 + volume-column
  steps therefore produce repeated attacks rising 24 -> 30 -> 36 -> ...; `lttp_8.spc` goes from
  1345 to 1390 note starts and `LTTP_8.IT` gets the missing row-boundary retriggers;
* a **49/49 corpus sweep**: every `.spc` under the fixture directory probes, decodes and builds a
  bank (0 failures as of this document);
* Song List preview parity: the S48 Sandopolis audition resolves kick program 15 to row 15 and
  renders peak 8823, matching the opened session's Player;
* IT Qxy regression: a synthetic Q03 row followed by Q00 rows fires notes at ticks 0, 3 and 6 and
  raises the repeated note velocities from volume-column steps 24 -> 30 -> 36;
* refusals for zero-length and random ARAM.

The application was run on `33_BOSS_SonicK_Sandopolis_1.spc` (842 drawn notes, 8 tracks, engine
fallback named for the PWM row) and on `firtest.spc` (native S-DSP material resolved, 9 notes, no
engine refusal).  A real non-S48 song (`02_BOSS_Sonic1_Green_Hill.spc`) renders through the native
S-DSP session with peak 0.726, and Sandopolis's bridged Player renders with peak 8823; the live
app snapshot during Sandopolis playback shows nonzero sounding-voice masks.

After the tuning-residual fix, Star Light's SPC render and the `.it` original's software-mixer
render have matching spectral partials (for example the isolated track 4 notes at 1177.8, 1572.2,
3533.3, 4716.7, 5888.9 and 7861.1 Hz in both), where the old sign put every partial about 85
cents sharp.  The SPC's converter-adjusted looped samples (Star Light sample 4, Green Hill sample
12) retain SMConv's loop-padding pitch compensation; their loop repetition frequency matches the
IT loop, so those are not tuning errors in the decoder.

The Song List preview is wired through `previewSpcBytesCore` with the same decode/bank/native-engine
or bridge split as Open.  `--folder ... --preview-song` was verified for a normal SNESMOD row and
for the S48 Sandopolis row (preview playing, VU-strip feed PASS); the Song List driver detection
also reports `snesmod` instead of falling through to the V4/V5 probes.

For an S48 wavetable song both Open and the preview use the bridged AKAO Player, because the
animated PWM pulse belongs to the bank/Player model.  The bridge rewrites program numbers to bank
row numbers, so the preview must wrap the source-dialect bank with `bankForBridgedAkao` exactly as
`Playback::load` does.  The preview was instead handing the Player the unwrapped bank: Sandopolis's
remapped kick program 15 was then resolved through the source program map to row 10, so the
session played the kick while the Song List auditioned a different sample.  The preview now uses
the bridged bank and the session's render quality; `--selftest-songlist-preview` includes the
Sandopolis row and checks that its sandbox Player resolves program 15 to bank row 15.

## Known limits

* No `.spc` writer yet: `snesmod` is a pending native output target, like the other source-only
  SNES rows, so export refuses by name.
* Software envelope shapes are baked into the hub Volume lane at decoder tick resolution, not
  stored as a separate articulation envelope.
* The AKAO bridge quantizes `Tuning` to 1/16 semitone; the native S-DSP path keeps the decoder's
  1/64-semitone points.
* ZMODE filter sweeps and EON-style sweep automation are preserved as controls and reported, but
  their time-varying behaviour is not fully rendered by the native S-DSP engine.
* S48 songs fall back to the bridged Player because the native S-DSP engine does not yet animate
  the wavetable row; the bank itself carries the same CT `PwmPulse` model either way.
