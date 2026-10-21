# 112 — TOSE SNTp (FF6 PSX / CT PSX) playback fidelity: the eight reported defects

**Round opened 2026-10-20 evening by the user's list** ("Correct the FF6/CTpsx input driver, compare
sequence with the PSF SPU MCP") with eight named defects plus one documentation item (Tose reverb
presets, not implemented). Everything below is measured against the PSF-SPU-Player oracle
(`tools/psf_mcp_client.py`, the retail driver's own SPU register trace) and/or the app's own debug seam
(`ui/mcp`, `tools/akseq_mcp_client.py`). The input driver is `core/src/codec/psx/sntp_import.cpp`; the
one non-import fix is the shared SPU envelope in `core/src/chip/spu_adsr.cpp`.

## 1. THE BIG ONE: mid-note `0x88` is a pitch bend, and it was being discarded

The `0x88` handler recomputes the track's coarse/fine pitch, and the per-frame engine rewrites **every
voice owned by the track** from `note pitch + track coarse/fine`. So an `0x88` written while a note is
SOUNDING retunes that voice. The old import folded the whole `0x88` stream into the key of the *next*
note only, which is right before onsets and silently wrong inside a held note.

The oracle proves it: CT 114 "Huh!" keys 7 voices at tick 12 and six `0x88` writes at ticks 18..48 move
them 2, 3, 6, 9, 12, 15 semitones (`PITCH` 2475 → 5890 = 2.38x = +15.0 st on voice 0). FF6 118 "Gau"
writes a ±16-cent triangle into the tuning while the note holds (its vibrato); FF6 203 "Techno de
Chocobo" and FF6 205 "Slam Shuffle" write multi-semitone ramps. **There is no slur in SNTp** (docs/110
§4.4), so "Huh!"'s gesture is a pitch bend, not a slur — answering the user's own question.

Conversion (`sntp_import.cpp`, `PitchAutomation`): per lane note, the writes strictly after the note
event and inside its gate are a relative pitch curve.

* **periodic run** (>= 3 direction reversals, >= 2 cents swing, >= 6 points) → `B5` depth (solved
  through the Player's own asymmetric law) + `B4` (delay = first write's offset, rate from the measured
  period on the tempo map, shape 9 triangle) + `B6` when the run stops;
* **dense stream** (writes <= 3 ticks apart; a sampled ramp) → one linear `A4` per whole-semitone
  crossing, so the model ramp connects the crossings;
* **sparse stream** (an instant retune) → `A4 length 1` at each step: the first operand is the glide
  length in ticks, and `1` is the shortest the model has, i.e. one PITCH write one modulation frame
  later, effectively instantaneous. This was briefly set to 2 while probing the FF9 export; the app's
  own Player is the listening surface and the bend must land at the written tick.

Counters: `stats.pitchBendCommands` (A4 steps), `stats.pitchVibratoCommands` (B4/B5/B6 notes),
`stats.pitchAutomationQuantisations` (sub-semitone movement the A4 grid cannot express). Measured in
this round: Huh! 42 A4; Gau 36 A4 + 9 vibrato notes; Techno 410 A4 + 10 vibrato; Slam Shuffle 40 A4;
Ruined World's three sub-tracks 12+24+24 A4/vibrato sites.

**App-side verification** (the audible artefact, via the debug seam): loading CT 114 and reading the
modulation log gives pitch steps `+1, +4, +7, +10, +13` semitones with no intermediate values — instant,
matching the oracle's 8 PITCH writes per voice. (Before the round the same log was flat.)

## 2. Ruined World's sy77 attack: the port's envelope, not the ADSR bytes

CT's ADSR **is** the SPU hardware ADSR, and the importer copies `ADSR1`/`ADSR2` verbatim — the user was
right that no re-derivation is needed. The defect was in our envelope model:

* `ADSR1 = 0xB9FF` (attack shift 14, step 3, exponential). The oracle's ENVX trace rises from 0 at
  key-on 0.672 s to the ceiling at ~3.3 s. The hardware law gives 49,152 samples to `0x6000` and then
  the last stretch at the quarter interval: **114,664 samples = 2.60 s**.
* `chip::spu::Ramp` applied the exponential-attack quartering at `reset()` (a quadrupled interval for
  shift >= 10, a quartered step below), so the slow pad ran at the quarter rate from sample 0:
  **262,136 samples = 5.95 s** — the user's "far too slow".
* Fixed in `core/src/chip/spu_adsr.cpp`: the quartering is applied **dynamically in `tick()`**, on the
  level in force when the update is due (as [S1] states), never baked in at reset. `test_spu_adsr`
  pins the slow-pad case (114,000..116,000 samples) and the two fast-ramp cases (5 and 63 samples, was
  9/146 under the old model).

## 3. Chrono Trigger "People Who Threw Away the Will to Live": the "vibrato" is `0x88` too

The song issues no `0xD2`/`0xD3` at all (corpus: two vibrato commands in 75 CT songs, neither here).
What it has is a mid-note `0x88` gesture on tracks 5/7: a ±3 st up-and-back on each long note and a
7.8 st ramp on the final 192-tick note. The tuning writes are `0x88` at 1..2-tick spacing; the old
import kept only their end state for the next note, so the line was flat. Now carried: track 5's
10 mid-notes produce A4 steps, track 7's ramp becomes a per-semitone A4 chain. The large `0x84` pan
sweeps (76 writes per track) were already carried as `AA` state events and the Player applies `AA` to
sounding voices.

## 4. Per-instrument pan (`record +3`), measured and carried

The note-on volume/pan law (`0x800461E0`) applies the instrument record's `+3` pan on top of the
track's `0x84` pan. The old import reported this as unrepresentable; it is representable. Oracle
measurement, Slam Shuffle / Techno de Chocobo:

| record | pan | measured L/R | law |
|---|---|---|---|
| Techno rec 13 maracas | 94 (0x5E) | 388 / 732 = 0.530 | one side attenuated by (0x80−pan)/0x40 |
| Fanatics rec 5 jingles | 50 (0x32) | 627 / 788 = 0.796 | one side attenuated by (pan+1)/0x40 |
| centre records | 0x40 | 719 / 719 | full both sides |

The import now combines the track-pan and record-pan one-sided gains into a single `AA` operand plus an
`A8` expression scale, emitted at the note's own tick (and restored when a lane returns to a centred
record). Techno's maracas spread and Fanatics' jingle-line placement are the audible result; the
diagnostic says so and names the residual (a `0x84` inside such a note applies the track pan alone).

## 5. Slam Shuffle / Fanatics: the loops were nested wrong, which IS the "jumbled" sequence

A source track can end one section and begin the next **on the same tick**, and `0x85` executes before
the `0x90..0x97` definitions that follow it in the stream. The old code inserted each start with
`lower_bound(tick)` and each close with `upper_bound(tick)`, so every same-tick close landed *after*
the starts. The Player's expansion is a LIFO `C8..C9/CA` stack (docs/110/reference), so it closed the
wrong loop: Slam Shuffle's counted 390..582 intro was left open and the following loops nested under
it → the reported "goes way out of sync as the sequence is getting jumbled".

Fix: `LoopPair` records the stream indexes (`startSeq`/`endSeq`) and the marks are inserted in two
passes — **all closers at a tick first (stream order), then all starts (stream order)**, then the
ordinary events. The playback loop (`loopPoint`/`loopEnd`) is now the **outermost infinite** pair, not
"first C8 .. last closer" (which pointed the intro loop).

Verification, three independent ways:

1. **Source simulation.** A direct simulation of the driver's slot/counter execution on the decoded
   stream (`scratch/psxfix/source_sim.py`) gives Slam Shuffle **499 notes** in the first 3,736 ticks and
   Fanatics **404** in the first 1,200 ticks.
2. **The model's expanded timeline** (`play::buildExpandedTimeline`, the Player's own walk) gives
   **499** and **403** respectively — the repeats are now right.
3. **The oracle.** The retail driver plays **497 key-ons** in the first 40 s of Slam Shuffle (the two
   extra are boundary/voice-allocation detail); the previous code produced a different loop structure
   entirely. `tests/sntp_import.cpp` section [7] pins the same-tick order, the outermost-infinite
   loop point, the expanded counts and the first-40-s note rate.

## 6. The FF9 target's pitch slider: it does have a speed, and the export has a separate defect

`0xA4` is `length, signed semitones`; VERSION_3_2 interpolates the PITCH register in equal steps over
`length` (docs/109 §4: length 4 ≈ 2 ticks, 12 ≈ 10, 42 ≈ 40, 120 ≈ 118). Nothing is missing on the
input side.

Named target-side defect, not fixed here: the V3 writer's `fillTrackGaps` advances the byte clock by a
note's whole gate before writing the next event, so a model `A4`/`AA`/`B4` whose tick lies INSIDE that
gate is written after it. The app's own Player is correct (its expanded timeline carries the events at
their ticks), but an exported FF9 file places mid-note automation after the note, and the oracle trace
of that file shows the pitch never moving. This is a writer fix (split a long note into tied chunks
around the interleaved controls, or place the control between chunks) for its own round; it is
recorded here rather than hidden because all earlier oracle verification of PSX exports ran through
that writer.

## 7. Slam Shuffle's noise layer: implemented

The retail driver enables the chip's shared noise generator on voice 0 (`NON=1` at tick 6,
`ADSR1=0xBE0F`, `ADSR2=0`, `VOLL=VOLR=128`, SSA never set, `SPUCNT` bits 8..13 = 0x37) from the `0x8C`
explicit-voice trigger on the setup track (`8C 0500` at tick 6), with `0xA0 0x37` immediately before
it — so **`0xA0` is the noise clock, not a reverb work area** (the same operand lands in SPUCNT
bits 8..13, which is the generator rate per nocash; the corpus's 13 FF6 `0xA0` sites are all this).

Implemented mapping:

* `0xA0` → model **`0xAC NoiseClock`** (carried into the lane's state events; the synthetic track
  rewrites it too because the source's A0 sat on a note-less track);
* `0x8C` with bit 13 clear → a **synthetic noise track**: `A3=1, A8=63` (the measured 128/32767
  volume), `A1` to a dedicated articulation with the measured envelope (`ADSR1 0xBE0F`,
  `ADSR2 0` — the driver's own noise envelope, which is why the oracle's ENVX rises over ~4.5 s),
  `0xAC` clock, `0xC4 NoiseOn`, and one long note covering the song. The articulation is not a bank
  record: `stats.programs` still counts records (987/762), while `stats.noiseNotes` counts the
  synthetic note and the corpus test asserts `modelNotes == sourceNotes + noiseNotes`;
* the release-mask form of `0x8C` (bit 13 set) stays dropped and counted; no corpus song uses it.

Measured: importing Slam Shuffle now yields 10 model tracks and 517 events; the model render's
0.2–4 s window (before the music starts) has RMS rising 0.000054 → 0.000333 (the noise bed's slow
attack), where it was silent before. The expanded-timeline note count moved 888 → 908 (the synthetic
note plus the 96-tick tail it adds to the song's music length).

## 8. The Tose reverb presets are documented (no implementation)

`docs/113-tose-reverb-presets.md`: table `0x8005BF88`, stride `0x44`, 36 presets of 67 bytes, raw
table and usage counts, plus the current mapping's honest status. No code changed for it.

## 9. Still open

* **SEQ+VAB parity** for the instant bend steps: the Sony importer already emits `A4 length 1` + a
  `D8` residual (`sony_seq_import.cpp:1836`); the remaining work is the same end-to-end app-side
  check (pitch steps in the modulation log) promised to the user.
* **The FF9/V3 writer's mid-note control placement** (§6): model automation whose tick lies inside a
  note's gate is written after the note in an exported file. The app's Player is correct; the writer
  needs note splitting around interleaved controls.
* **The 0x8C trigger's retrigger form** and the noise track across a song loop wrap: the synthetic
  noise note covers one pass and does not restart at the transport's loop point; the source's noise
  generator keeps running through its loops.
