# 172 — FF5 Musica Machina: what the cartridge's noise instrument actually does, and the sample the Player now plays

**Status: implemented and measured, 2026-11-11/12.** The user's request, verbatim:

> "I NEED that full sample sound playing in the sequencer. IT IS INTEGRAL to proper music / sound
> effect playback for certain games... AND IF ALL ELSE FAILS JUST USE NOISE2.WAV."

> "1. No it doesn't, it sounds like garbled tones. IT sounds nothing like noise2.wav 2. Track 4's sample
> is still wrong"

> (this round) "I am wanting the sample that is akin to noise2.wav. If we cannot do it then we will need
> to use noise2.wav in the wave folder."

The two defects were `FF5SNES/127 Musica Machina.spc` channel 3 (SRCN 4, the resident noise instrument) and
channel 4 (SRCN 3, the instrument the UI calls Track 4).

---

## 1. What the live cartridge does (the measurement this round added)

The oracle for this instrument is the **live game**, not a `.spc` playback: the user's windowed Mesen 2 has the
song playing in Lonka Ruins, so the emulator's own recorded output and S-DSP register file are the cartridge.
Tools used (all committed): `tools/snes_dsp_capture.py` (`start_recording`/`stop_recording` + 128-byte DSP
polls) and the scratch probes `scratch/ff5_stream/live_capture.py`, `live_solo.py`, `live_dsp_probe.py`.

1. **The payload is byte-static. Nothing streams here.** 136,446 polls over 1,502 emulated frames (25 s): DIR
   page `$1B00` constant, voice 2 (SRCN 4) playing the 45-byte / 80-sample resident seed, `PMON $2D = 0`,
   `NON $3D = 0`, `FLG $6C = 0`, `EON $4D = 0xFF` — not one write to any of them, and one distinct payload
   state. This confirms the earlier 104,191-poll live run. The user's "streaming noise" is **not** an ARAM
   stream in this song; the perceived long sound is the 1 ms seed re-read under the driver's pitch sequence,
   which includes a **63-semitone chromatic descent (keys 84 → 21) over ~5.2 s** — the audible sweep.
2. **spcplay is NOT a neutral spectral oracle.** The previous round compared our renders against `spcplay`
   WAVs and concluded channel 3 "matched" at flatness 0.697 vs 0.752. Measured now, spcplay's whole mix is
   heavily low-passed relative to the cartridge: octave-band energy 20-100/100-300/300-900/900-2700/2700-8100/
   8100+ Hz of the SAME 12.5 s of the song:

   | source | 20-100 | 100-300 | 300-900 | 900-2.7k | 2.7k-8.1k | 8.1k+ |
   |---|---|---|---|---|---|---|
   | live Mesen mix (48 kHz, `start_recording`) | 15.0 % | 38.3 % | 29.7 % | 12.6 % | 4.2 % | 0.4 % |
   | spcplay mix (32 kHz) | 19.0 % | 55.9 % | 18.8 % | 5.9 % | 0.3 % | 0.0 % |
   | our render, before this round | 19.9 % | 49.2 % | 24.5 % | 5.9 % | 0.5 % | 0.0 % |

   So a spcplay-relative flatness match was measuring our output against a low-passed copy of the truth. From
   here on, **the live Mesen recording is the oracle for audibility questions**, and `spcplay -s N` stays useful
   only for register/pitch-sequence comparisons (its f0 trajectory is exact).

## 2. Why the seed cannot be made faithful on the PSX target

`core/src/play/loop_alignment.cpp` explains why FF5's resident noise row is stored at 56,000 Hz: `planExactLoop`
moves the storage rate so the game's recorded loop lands on the PSX's 28-sample block grid, and the only rate
below 60 kHz that does it for the 48/80 geometry is 56,000. Measured through the real encoder with the new
probe `snes_spc_route_audit geom ff5 <spc> <slot>` (it decodes the cartridge's BRR with `decodeBrr`, resamples
to each candidate rate, encodes with `encodeSpuAdpcm`, decodes and correlates):

| storage geometry | blocks | peak | median adjacent step | loop-region error / signal RMS | correlation |
|---|---|---|---|---|---|
| 56,000 Hz (the shipped choice) | 5 | 28,672 (clipped; seed peaks 32,386) | 12,288 | **7.2 %** | 0.9974 |
| 112,000 Hz (divisor 8, needs the 24-60 kHz band widened) | 10 | 32,767 | 7,127 | 3.2 % | 0.9995 |
| 224,000 Hz | 20 | 32,767 | 3,417 | 1.4 % | 0.9999 |
| 32,000 Hz route A with 8 body copies | 12 | 28,672 | 36,864 | 2.2 % | 0.9987 |

The correlation is high because the loud low-frequency swing dominates it; the 4-bit step size is the audible
part, and at the shipped 56 kHz the seed's positive peaks clip and the error is a gritty high band the
cartridge does not have. **This is the "garbled tones" mechanism** — the seed itself is a near-Nyquist
waveform that the PSX's 4-bit ADPCM cannot carry at the rate the loop grid forces.

The previous round's second mechanism was worse: the bank attached a 64-frame animation that wrote 1 ms cuts
of `wave/noise2.wav` into that 1 ms loop at 60.0988 Hz. The cartridge streams nothing in this song, so that
animation could only ever corrupt the row (measured: our channel-3 energy above 900 Hz falls from 74.4 % with
the seed to 18.9 % with the animation, and the 900 Hz texture is the animation's own loop rate).

## 3. What changed

1. **`core/src/play/snes_auto_bank.cpp`, the slot bank's noise attach:** for the FF5/SD2 route (any snapshot
   that is not the V4/CT probe), the payload-joined resident noise row is replaced by the user's own
   `wave/noise2.wav` as **ONE long looping sample** — `replaceStreamedRowWithReferenceLoop`: 1,484 PSX-ADPCM
   blocks = 23,744 bytes appended past the existing rows, loop at sample 0, loop length 41,552 samples =
   0.942 s at 44.1 kHz. The row's `sourceBrr*` fields are cleared (the row no longer carries the seed), and the
   per-frame animation is removed for it. This is the user's named fallback, and the same trade the CT noise
   path already takes. The seed's own bytes stay in the bank for a SNES export, whose unmodified driver owns
   that side of the trade. CT/RD keep their own SRCN-7 path unchanged.
2. **`core/src/play/streamed_sample_animation.cpp`, `replaceStreamedRowWithReferenceLoop`:** the row's
   `unityKey`/`fineTuneCents` carry the stored-rate fold the transcoder applied, and the Player's pitch law
   reads only those (`AkaoBank::pitchFor`; `storedRateHz` enters the register ceiling, not the pitch). Setting
   `storedRateHz = 44100` without undoing the fold left the row **+413.58 cents sharp** (4.13 semitones =
   12·log2(56000/44100)). Fixed: `unityKey += shift.semitones`, `fineTuneCents -= shift.cents`; a row already
   at 44.1 kHz is unchanged. Measured on the built bank: FF5 slot 4 row went from `unity 65 / fine +14` to
   `unity 69 / fine 0` (correct for 44.1 kHz, base key 69). This affects the CT SRCN-7 path too, which had the
   same latent detune.
3. `core/src/play/loop_alignment.cpp`: the long comment that proposed 112 kHz oversampling as the fix now
   records that the shipped answer is the reference loop, and that 112 kHz needs the caller's band widened
   (the `geom` numbers above are the evidence either way).
4. Probe extensions in `tests/snes_spc_route_audit.cpp`: `dump ff5 <spc> <track>` (every decoded V3 event and
   every converted event of one track, plus the bank's rows and streamed attaches), `geom ff5 <spc> <slot>`
   (the storage-geometry table above), and `AKSEQ_NO_STREAM=1` (render the bank without its per-frame
   animations) — the three measurements the previous round lacked.

### Verified on the built tree (2026-11-12)

* bank: `18 rows, 0 streamed samples, 62,240 sample bytes` (was `18 rows, 1 streamed, 38,496`); slot-4 row
  `srcBytes 0`, `spu 46688/46688` (loop at start), `rate 44100 unity 69 fine +0`;
* renders (20 s, 44.1 kHz, `snes_spc_route_audit wav ff5`): channel 3 and channel 4 solos plus the full mix in
  `scratch/ff5_stream/for_user/`; the ROM-route render carries the same row (graft: `FIX rom-route ch3
  cen 138` vs `spc-route ch3 cen 133`);
* **channel 4 (the Track 4 defect) now matches the cartridge**: aligned per-0.5 s spectral correlation to
  `spcplay -s 4` is 0.85-0.90 across the whole 20 s (0.60 mean against the low-passed reference, and every
  window after 5.9 s is ≥ 0.73); band profile 21.9/48.6/28.3/1.3 % against the oracle's 19.8/56.1/23.6/0.5 %.
  The cause was the `06af628c` tick-0 `$EA` prologue fix (the track's first `$EA` is at tick 384, program 3, and
  the stale `srcnDp` had selected another sample);
* `ctest --test-dir build-ui`: 9/9 affected suites green (streamed_samples, ct_snes, snes_auto_bank, ff5_bank,
  spc_slot_bank_completeness, ff6_spc_slot_envelopes, snes_library_scope, gate_snes_spc_route_audit,
  ff5_decode) and the full 238-test suite green (log: `scratch/ff5_stream/ctest_full.log`).

## 4. THE PITCH-RANGE CONSTRAINT: why the reference cannot simply be "played as recorded"

The reference recording replaces the seed, but the music's pitch data still applies to it, and that data is
LOW: on FF5 Musica Machina's noise track the duration-weighted mean note is key 38 and the median key 36 (the
63-note chromatic descent plus the 24/36 arpeggios), i.e. **~2.6 octaves below the sample's unity key of 69**.
So a reference row at the game's own tuning plays the recording about 2.6 octaves down, which is what the
shipped render does (`unity 69`: 40.1 % of its energy in 20-100 Hz).

Lowering the row's unity to put the recording back in its own register is **not available**: the PSX/S-DSP
register tops out at 4x unity (+24 semitones), and for a 44.1 kHz-stored row the ceiling is 0x4000, so unity
must stay above (highest note key 84 - 24) = **61** or key 84 wraps (the app plays SNES targets with
`PitchRange::WrapSnes`, the hardware's 14-bit wrap). Measured band-profile cosine against `noise2.wav`'s own
octave bands (7.7/15.4/36.4/40.4/0.2/0.0 %), same 13.5 s window, for the reference row at candidate tunings:

| reference row unity | 20-100 | 100-300 | 300-900 | 900-2.7k | 2.7-8.1k | 8.1k+ | cosine vs noise2 |
|---|---|---|---|---|---|---|---|
| 36 (below the ceiling; key 84 wraps) | 7.8 % | 13.3 % | 32.4 % | 29.5 % | 15.1 % | 1.9 % | **0.946** |
| 48 (below the ceiling; key 84 wraps) | 15.0 % | 19.5 % | 35.0 % | 19.7 % | 9.2 % | 1.8 % | 0.908 |
| 61 (the lowest legal unity for this note range) | 29.9 % | 29.1 % | 21.2 % | 9.9 % | 8.6 % | 1.3 % | 0.667 |
| **69 (shipped: the cartridge's own tuning)** | 40.1 % | 26.6 % | 17.9 % | 8.8 % | 6.6 % | 0.0 % | 0.576 |

So "sounds exactly like `noise2.wav`" and "keeps the cartridge's pitch data" are mutually exclusive by tuning
alone. **IMPLEMENTED ANSWER (2026-11-12): pre-transpose the STORED recording by +19 semitones** —
`replaceStreamedRowWithReferenceLoop(..., contentShiftSemitones = 19)` resamples the leveled recording x3.0
(length 41,552 -> 13,832 samples = 0.314 s, 494 PSX blocks = 7,904 bytes) and leaves every note's register
untouched (unity stays 69; the highest note's register is still 15,466 < 0x4000, so nothing wraps). +19 is the
alias-safe maximum for this note range (recording content 99.8 % below 2.7 kHz; 2.7k x 3.0 x 2.38 = 19.3 kHz <
22.05 kHz) and cancels 19 of the ~31-semitone offset. Measured on the built tree (`snes_spc_route_audit wav
ff5 <spc> 2 <dir> 20`, 13.5 s window): rendered channel-3 centroid **130 Hz -> 403 Hz**, band profile
40.1/26.6/17.9/8.8/6.6 % -> **17.8/22.9/30.0/15.1/9.2 %**, cosine against the recording's own octave bands
**0.576 -> 0.843**, RMS 588 -> 557 (not quieter; the old version's energy was sub-bass). The residual ~1 octave
below the recording is the honest limit of the +19 trade, and going to +21 would put the top note at 21.6 kHz
(Nyquist 22.05 kHz) for ~2 semitones — not shipped.

## 6. THE USER'S RULING (2026-11-12): THE CARTRIDGE SEED *IS* THE SAMPLE

The user isolated the instrument themselves: they used the editor to make **`FF5SNES/ff5noise.spc`** — one
held note (key 73, duration 48 ticks, program 4) on the noise instrument — the first ISOLATED cartridge render
this project has had. Measured on it (`spcplay -s 3`, full mix identical to the solo, so it is clean):

* the sample payload is the AKAO resident noise seed itself: 45 bytes, sha256 `88e538cc...` — the exact
  payload `kStreamedNoiseInstruments` keys on, i.e. the cartridge sample, not an 8Cetra re-encode;
* its sustained sound is a **BRIGHT hiss**: spectral centroid ~5.5 kHz, 61 % of the energy above 2.7 kHz
  (octave bands 1.1/2.2/10.0/21.5/38.1/27.1 %), with the ADSR tail the user noted (silence -> rises to 355
  over ~1.4 s -> stops).

The user's ruling: *"ok well for what it's worth this is the sample we need for FF5 / 6 / CT"*. That retires
`wave/noise2.wav` as the FF5 target: noise2 is a different, much darker sound (centroid 862 Hz, 99.8 % of its
energy below 2.7 kHz), so every round that A/B'd against it was chasing the wrong instrument.

**CHANGED:** on the FF5/SD2 route the payload-joined resident noise row now plays **the driver's own static
seed**, with NO per-frame reference animation and NO reference-loop substitution (the animation wrote 1 ms
noise2 cuts into the 1 ms seed loop at 60.0988 Hz — not what the cartridge does, and audible garble on top).
Verified on the built tree (`dump ff5 FF5SNES/127 Musica Machina.spc 2`): bank `18 rows, 0 streamed samples,
38,496 sample bytes`; slot-4 row `srcBytes 45`, `srcLoop 27`, `spu 8496/8544`, `rate 56000`, `unity 65`,
`fine +14`. Rendered channel-3 solo (20 s): RMS 540, centroid 1,870 Hz, bands 6.2/4.9/14.2/48.7/15.3/10.7 %
(the bright instrument; the earlier noise2-loop build measured 17.4/22.6/30.5/15.7/9.0/4.8 % and centroid
413 Hz). `tests/streamed_samples.cpp` now pins the seed row and the absence of both the animation and any
reference row; `tests/ff5_bank.cpp`'s corpus digest was re-pinned for the added fixture
(`0x27A464D9816BA7BE -> 0x1B4EE7966D76ACD4`, no resolver change).

**REMAINING AND MEASURED, NOT YET DONE:** the PSX re-encode the loop grid forces onto this row is the only
timbre cost left — 7.2 % loop-region error / signal RMS at the shipped 56,000 Hz storage (positive peaks clip
at 28,672 against the seed's 32,386 decode peak), 3.2 % at 112,000 Hz and 1.4 % at 224,000 Hz (docs section 2).
Widening the short-source rate band for this row is the next lever; it is not in this increment. FF6 and CT
still run their existing reference-animation path (the same seed is the instrument there too); they were left
untouched pending the user's word.

The noise2-era WAVs remain in `scratch/ff5_stream/for_user/` for comparison, but they are no longer what the
build plays.

**SUPERSEDED:** the earlier "which sound does the user mean" question (noise2 long loop vs the cartridge
seed) is answered by the ruling above. `wave/noise2.wav` is retired for the FF5 target. The reference-loop
machinery stays in the code for the CT SRCN-7 trade and for PS1/PS2 exports, where the target has no driver
side; it is not used by the FF5/SD2 playback route any more.

## 7. VERIFICATION OF THE 112 kHz CANDIDATE AND SAMPLE/TONE FIXES ACROSS FF5, FF6, AND CT (2026-11-10)

1. **Why the 112,000 Hz widening for FF5 slot 4 ("sfx4") was reverted in favor of 56,000 Hz**:
   - At `112,000 Hz` storage, the rate-tuning fold (`12 * log2(112000 / 44100) = +16.14 st`) shifts slot 4's
     `unityKey` down from `65` (at 56 kHz) to `53` (`fine +14`).
   - On `127 Musica Machina` Track 2 (channel 3), the track plays **key 84** eight times (`ticks 528..1872`)
     and begins its 63-semitone descending sweep (`key 84 -> 21`) at **key 84** (`tick 1920`).
   - At `unityKey = 53, fine +14`, key 84 requests a PSX pitch register of **24,719 (`0x608F`)**, which exceeds
     `kPitchMax = 0x4000` (`16,384`) by +6.1 semitones! Whenever `pitchRange_` is `Clamp` OR on any slurred note
     (`Player::advance` on `cue.slur` in `core/src/play/player.cpp` previously called `bank_->pitchFor` without
     forwarding `pitchRange_ == PitchRange::WrapSnes, unboundedPitch_`), key 84 clamped to `16,383` (6.1 semitones
     flat).
   - At `56,000 Hz` storage (`unityKey = 65, fine +14`), key 84 requests register **12,175 < 16,384**, so every
     note on Track 2 stays inside the 14-bit SPU pitch ceiling without clamping or wrapping. `Player::advance`
     now also forwards `pitchRange_ == PitchRange::WrapSnes, unboundedPitch_` on slurred notes.

2. **Why the FF5 ROM route played wrong tones/loops on resident samples (`sfx4`, `sfx5`, `sfx6`)**:
   - `buildFf5BankForImport` (`core/src/play/akao_bank.cpp`) had two remaining defects on the ROM route:
     - It still attached the 64-frame `wave/noise2.wav` reference animation to library row 4 (`sfx5`, DIR slot 4),
       overwriting the cartridge's 45-byte seed with dark `415 Hz` cuts (`97.1 % < 0.9 kHz`). Removed.
     - It prepended the driver's 9-byte silent header block (`0x02`) to resident rows (`usedBySongs >= 67`) so
       their length matched ARAM (`36 -> 45` bytes for slot 4, `54 -> 63` bytes for slot 3), but forgot to add `+9`
       to `s.loopOffset` (`18 -> 27`). That caused the ROM route to loop slot 3 and slot 4 across **two blocks
       (32 samples)** instead of **one block (16 samples)**, playing one octave too low on the ROM route. Fixed
       (`loopBlock = (s.loopOffset + (residentRow ? 9u : 0u)) / 9u`).
     - Resident slots `5..7` (`$48D8, $48EA, $48FC`) had `programMap[5..7] == -1` on pure ROM imports (when no
       `.spc` snapshot is supplied), causing `$EA 06` (Track 3 of `127 Musica Machina` at tick 1920) to fall back
       to `6 % articulationCount` (a melodic instrument). Unmapped slots `5..7` now point to resident pulse rows
       `0..2`, and V3 resident slots `< 32` in `buildSnesSpcSlotBankForImport` use the V3 family default envelope
       (`$FF/$E0` via `akaoSnesEnvelopeFor`) instead of FF4's GAIN-declick release.
   - In `akao_snes_v3_convert.cpp`, when a track's `firstProgramChange` overrides a stale snapshot `srcnDp` at
     tick 0 (e.g. Track 3 of `127 Musica Machina`), the prologue now looks up the `$1AC0` envelope using
     `rawProgram` rather than the stale `source.srcnDp` and emits `0xBB AdsrSustainMode`.

3. **Why Song List previews and FF6 / Chrono Trigger ROM imports played wrong samples or lacked streamed noise**:
   - `MainWindow::previewPlaySong` (`ui/shell.cpp`) left `opts.replaceSoundbank = false` (and
     `snesOptions.replaceSoundbank = false` on SNTp ISO SNES rows) when decoding a SNES ROM song for preview,
     which mapped instruments to FF7 General MIDI program numbers while playing through the native SNES bank.
     Fixed by setting `replaceSoundbank = true`.
   - `buildFf6BankForImport` (`core/src/play/akao_bank.cpp`) and `buildSnesRomSlotBankForImport`
     (`core/src/play/snes_auto_bank.cpp`) did not attach `buildStreamedNoiseAnimation` to the 45-byte resident
     noise seed (`kStreamedNoiseInstruments`, row 4 / slot 4) on the ROM route, so FF6 and CT ROM songs that
     select program 4 lacked the streamed noise animation that `.spc` imports had. Both ROM bank builders now
     attach the streamed noise animation to that row.


---

## 10. Exported FF5 `.spc` files fade in for ~8 s, and the file's "centre" pan is the driver's hard right (2026-11-10)

Both are properties of the **start state the export writes**, not of the note data, and both were measured
through the SPCPlay MCP (`spc_oracle_mcp.py` on port 8799, `spc_render`; every figure below is from a fresh
render, never a stale WAV).

**10.1 The fade is the driver's start-song routine.** With the note as the first event, the rendered envelope
climbs `79, 348, 654, 964, 1257, 1568, 1878, 2187, 2294 ...` (1 s windows) and only reaches its plateau after
~8 s. Properties: audio-time (identical at tempo operands `$50` and `$A0`), global (a note entered later starts
at the ramp's then-current level; a rest between two notes shows the second note resuming the ramp, not
attacking from 0), and it scales with `$F8` (master: `$FE`→2293, `$80`→1109, `$40`→517) and `$D2` (expression).
It is NOT the ADSR (`$EB/$EC/$ED/$EE`, `$EF` all render bit-identically to no command), NOT echo
(`$F5/$F6/$F7`, `$E2` likewise), NOT the tempo, and NOT re-baseable away: re-exporting the same model on
`suppliedSnesExportBase("ff5")` ramps identically. Decisive test: a real in-game capture (`127 Musica
Machina.spc`, which plays at full volume because it resumes mid-song) fades in too when **only its SPC program
counter is moved to the start entry `$0DA8`**. So the fade belongs to the start path, not to the file's
contents. Ruled out as causes by direct patch: the two init calls at `$0DAC`/`$0DC7`/`$0E34`, the init
zero-block's value (`MOV A,#0` at `$0DD2`), `$B8=$FF`, the saved state (zeropage, `$FA00` page, DSP block and
echo buffer are byte-identical to a real capture) and the DSP block itself (the driver rewrites DSP registers
every tick from its own state). **The command-receiver path is the untested hypothesis** for why real songs do
not fade: in-game a song is started by a play command from the SNES side, a path a bare exported `.spc`
bypasses. `scratch/ff5/trace/spc700run.py` cannot yet trace it: it halts on these snapshots because `$FFFE` is
`$FFFF`, and it does not reproduce the main-CPU handshake (note_ons 0, timers disabled on every variant tried).

**10.2 The pan law mismatch makes the fade right-only.** Sweeping `$D4` through the MCP: `0x80`/`0x7F` = hard
right, `0x40` mostly right, `0x30`/`0x20` right of centre, `0x10` balanced (`L 253 / R 263`), `0x00` left. So the
driver's centre is about **`$D4 0x0F`**, while the writer emits `$D4 = FF7 pan << 1` (`0x80` for centre); the
exported "centre" is therefore the driver's right extreme, which is why the start fade is heard only in the
right speaker. 8Cetra's own decoder halves the operand, so `0x80` is centre in the app — which is why the app's
playback is flat and centred while a cartridge player fades in on the right.

**10.3 Workaround used, and what it costs.** Prepending three tie bytes (`$B4`) before the note makes the
driver sound the voice outside the start ramp: measured onset `1,670 -> 2,296` in 0.1 s and a flat 2,293 RMS
for 19 s, both channels balanced with `$D4 0x0F`. Cost: three ties are 570 ticks — about four bars — and
8Cetra's decoder reads those same ties as **Rests**, so in the app the KON lands on the note at tick 576.
Deliverables: `scratch/ff5_stream/for_user/ff5noise_ONE_NOTE_no_fade.spc` (SPC side) and
`scratch/ff5_stream/for_user/ff5noise_ONE_NOTE_full_volume.spc` (app side: flat and centred from 0 s in 8Cetra,
fades in a cartridge player).

**10.4 What a proper fix needs.** Not note data: the export's start state. Either (a) locate the fade length /
target in the driver's start path and emit the state that skips it (the `$C1`/`$C2` start flags the writer
already forces are the neighbouring mechanism), or (b) make the app's decoder's pan mapping match the driver's
law, and emit the driver-centre pan so an exported file is centred in both. The trace tool is the instrument for
(a) once its snapshot blocker is solved; the probe `tests/snes_spc_route_audit.cpp` (`onenote`, `rebase`) is the
instrument for (b).
