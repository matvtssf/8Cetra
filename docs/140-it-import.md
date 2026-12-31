# 140 — Impulse Tracker import: `Module` → the canonical model

Status: implemented and verified (2026-10-24). This document is the import mapping ledger for the user's
Impulse Tracker request ([docs/138](138-impulse-tracker.md)): which IT feature becomes which canonical-model
event, what is baked, what is carried and what is dropped, with the source of every law. The other three
documents in the family are [139](139-it-container.md) (container reader), [141](141-it-export.md) (output
writer) and [142](142-it-bank.md) (samples/instruments → canonical bank + list model).

Files: `core/include/akseq/codec/it/it_import.h` (the contract), `core/src/codec/it/it_import.cpp` (the
implementation), `tests/it_import.cpp` (the suite). Verification command:

```
pwsh -File tools\devbuild.ps1 -Target it_import -Test "^it_import$"
```

---

## 1. What the import is, and its shape

`codec::it::importIt(const Module&, const ItImportOptions&) -> Result<ItImport>` maps the byte-level module
(`it_module.h`) into everything the rest of the project plays and edits:

| `ItImport` field | what it is |
|---|---|
| `sequence` | `codec::akao::Sequence` — one TRACK per sounding IT channel (up to 64), IT ticks as model ticks |
| `bank` | `play::AkaoBank` from `buildItBank` — one PSX-ADPCM articulation per module sample (the PSX/SPU target's row), plus the module's native PCM and exact loop points in `sourcePcm`, which is what the IT software mixer sounds AND what the `.it` export writes (`decodeArticulationRun` prefers it; docs/227, docs/233 §233.9) |
| `instrumentModel` | `config::InstrumentModel` from `buildItBank` — the Samples/Instruments tabs' lists |
| `velocities` | `edit::NoteVelocities` — the per-note Velocity tab, filled from the volume column |
| `stats` | `ItImportStats` — every class's count, for the report and docs |
| `diagnostics` | ordered English sentences; every dropped class and every approximation is named |
| `songName`, `versionText`, `bankLabel`, `hasBank` | provenance for the Song Info row and the lists |

The import is a PURE function of the `Module` (docs/83 §2): no file I/O, no UI, no globals. It is deterministic
— stable ordering, integer formatting in the report, a fixed pseudo-random sequence for IT's random LFO
waveforms — so the test can pin exact ticks and the corpus test can census it.

Two passes:

1. **The timeline walk** (`walkTimeline`): orders → rows → absolute ticks, exactly as the tracker plays them.
   It produces, per channel, the cells with their absolute tick, plus the tempo lane, the global-volume lane
   and the song-loop ticks.
2. **The channel simulation** (`simulateChannels`): one tick at a time, per channel. IT's note/instrument/
   volume-column interpretation, effect memories, per-tick effect updates, the three envelopes, the four LFO
   families, slides and glides. Values the model has no byte for are baked as events; notes learn their
   sounding span when they stop and are emitted afterwards as Note + Tie.

---

## 2. The timing law: 24 ticks per beat, one model tick = one IT tick

IT's tick is `2.5 / BPM` seconds and a beat (quarter note) is `60 / BPM` seconds — exactly **24 ticks per
beat**. The import therefore sets

```
sequence.ppqn = 24                                 // kItModelPpqn
one model tick = one IT tick
```

and the model's BPM equals the tracker's tempo. The Player's law is
`bpm = 60 / (ppqn * (65536 / period) * (kFreqV1 / kClockPer8))`; with `ppqn = 24` and
`period = edit::periodForBpm(bpm, 24)` it reproduces IT's tick wall-clock exactly (`player.cpp` tempo map), and
no event time is resampled. The tempo is carried as `0xE8` Tempo events:

* the header's initial tempo: one `0xE8` at tick 0;
* every `Txx` (set tempo): an `0xE8` at the row's tick (`periodForBpm(xx, 24)`);
* `T0x`/`T1x` (tempo slide by `x` every non-row frame): an `0xE8` at **every tick whose tempo changed**, which
  the model carries exactly because cues are tick-based and the Player keeps every tempo event;
* `Axx` changes ticks-per-row and therefore changes the WALK's row spacing — it emits no tempo event, because
  the BPM does not change. `A00` is a no-op (IT: `InitCommandA` ignores a zero parameter).

The timeline's wall-clock length is integrated through that tempo lane for the report only
(`ItImportStats::sequenceSeconds`), not used for playback.

---

## 3. The timeline walk

### 3.1 Orders and rows

`Header::orderCount` entries; `254` skips an order slot, `255` ends the song. A malformed entry that names a
pattern the module does not carry is **skipped and diagnosed**, not fatal: measured on `HISS.IT`, whose order
list is `[1, 0, 255]` with one pattern — ending the walk at order 0 silenced real music that order 1 plays.

Each order plays its pattern from row 0, one row at a time. The row's tick length is
`speed * (1 + SEx_rows) + S6x_ticks`, where `speed` is the `Axx`/header value in force.

### 3.2 The position commands

| IT | effect | how the walk represents it |
|---|---|---|
| `Bxx` | position jump | forward jumps continue at the target order/row; a BACKWARD jump is the song loop (§3.4) |
| `Cxx` | pattern break, row in **hex** (ITTECH.TXT "C is now in *HEX*", unlike S3M's BCD) | the current row is the last one; playback continues at the target row of the next order (or of `Bxx`'s order when both are present) |
| `S6x` | pattern delay `x` ticks | adds `x` to the row's tick span |
| `SEx` | pattern delay `x` rows | multiplies the row's span by `x + 1`; the note columns are applied once and IT's re-init of the effect columns on each delayed pass is NOT repeated — counted approximated, named in the diagnostics |
| `SB0`/`SBx` | pattern loop | `SB0` marks the row, `SBx` repeats from it `x` times; the expansion is capped (`kItPatternLoopCap = 1024` repeats) and the cap is reported if it binds |
| `SDx` | note delay | the cell's note/instrument/volume column is applied `x` ticks into the row (`RowSlot::dataDelay`); the effect itself starts at the row start |
| `SCx` | note cut after `x` ticks | the sounding note is ended at `rowStart + x` |

Tempo and global-volume changes are collected while walking (`TimelineWalk::tempoChanges`,
`globalVolumeChanges`); `Vxx`/`Wxy`/`Mxx`/`Nxy` are folded into the level bake (§5).

### 3.3 The caps

Every walk is bounded so that a malformed or pathological module cannot exhaust memory. Each cap is reported
in the diagnostics and `stats.capsBound` when it binds:

| cap | value |
|---|---|
| timeline ticks | `kItMaxTimelineTicks = 2,500,000` |
| rows walked | `kItMaxRowsWalked = 524,288` |
| order visits | `kItMaxOrderVisits = 4,096` |
| SBx repeats | `kItPatternLoopCap = 1,024` |
| per-track events | `kMaxEventsPerTrack = 200,000` (hard trim, End kept last) |

### 3.4 The song loop

A `Bxx` (or `Bxx`+`Cxx`) that jumps back to a position whose first-pass tick has already been collected is the
song's infinite loop. The walk emits the canonical model pair on every track that has music inside the body:

* `0xC8 LoopStart` (Category::Loop) at the loop-start tick;
* `0xCA LoopAgain` (Category::Loop) at the jump tick;
* `Track::loops = true`, `Track::loopPoint` / `loopEnd` = those events' byte offsets;
* the walk stops there — the Player loops it, and replaying the region is the Player's job, not a second pass's.

`0xC9 LoopUntil` is NOT used: the model's `0xC9` is a COUNTED repeat, and IT's song loop is uncounted. A loop
whose start and end are the same tick is emitted as a one-shot with a diagnostic rather than a degenerate loop.

### 3.5 Patternless and no-playable-order modules (the "play the pattern" files)

The user's corpus contains test/audition modules with no playable order:

* **No playable order, but a carried pattern** (`hihat.it`'s siblings, `fflbbass.it`, `hsnare.it`): the walk
  plays PATTERN 0 once and diagnoses it. `hsnare.it` imports 4 tracks/4 notes, `fflbbass.it` 1 track/2 notes.
* **No pattern cell at all, but samples** (`hihat.it` itself: no pattern data, one sample; the user's
  `hihat.wav` was written 45 s BEFORE `hihat.it` and is a sample audition): the import emits ONE audition note
  of the first reachable sample at C-5, held for the sample's natural length
  (`frames / c5Speed` seconds converted through the tempo lane), and diagnoses exactly what it did.
  `hihat.it` imports 1 track/1 note and the sample plays for its own duration.
* **A malformed order entry** is skipped, not fatal (§3.1).

Every zero-track import carries a printed reason (§11.4); the corpus test asserts that.

---

## 4. The LFOs — user item 4 ("all vibrato / tremolo LFOs / speeds / depths")

Four LFO families exist in IT.

> **SUPERSEDED 2026-10-24, by the user's ruling (verbatim): "vibrato should be mapping to its own effect not baking
> to the pitch wheel (tremolo and vibrato should be their own effects with their own tabs which we should be able
> to wire to)". The channel LFOs are NO LONGER baked:** H/U vibrato become the model's own `0xB4`/`0xB5`/`0xB6`,
> R tremolo becomes `0xB8`/`0xB9`/`0xBA`, and Y panbrello becomes `0xBC`/`0xBD`/`0xBE`, emitted at row boundaries
> by `syncNativeLfos`; the rack's Vibrato/Tremolo/Pan rows then exist and are editable, and playback uses the
> Player's AKAO LFO path. The one mapping (forward in the importer, inverse in the writer) is
> `core/include/akseq/codec/it/it_lfo_map.h`:
>
> | IT | model | mapping |
> |---|---|---|
> | `Hxy` speed 4x, depth 4y (Old Effects depth x2) | `0xB4` delay 0 + rate code + shape, `0xB5` depth | rate_Hz = x*BPM/160 (tick = 2.5/BPM s, 256-entry table); depth code ≈ 4y (peak cents / 1.586) |
> | `Uxy` speed 4x, depth y (Old Effects depth x2) | same `0xB4`/`0xB5` | same rate; depth code ≈ y (U is 4x finer than H) |
> | `Rxy` speed 4x, depth 2y | `0xB8` + `0xB9` | rate as H; swing depth code = 4y |
> | `Yxy` speed x on the 4x-larger table, depth 2y | `0xBC` + `0xBD` | rate_Hz = x*BPM/2560; pan depth code = 4y |
> | waveforms 0 sine, 1 ramp, 2 square, 3 random | shapes 6, 8, 1, 12 | nearest AKAO form (IT's square page is unipolar 64/0; AKAO form 1 is its square) |
> | a later row without the effect | `0xB6` / `0xBA` / `0xBE` off | IT's InitNoCommand clears the update flag, so the boundary row turns it off |
>
> DOCUMENTED APPROXIMATIONS (why the bake was chosen first, and still true): the PSX vibrato depth is asymmetric
> (+2x/-1x where IT's is symmetric), the driver's sine form (`kForm06`) ramps in over three cycles before its
> steady loop, its rate is a quantised divisor (`6.25/code` Hz), and Old Effects' phase inversion and slower
> cadence (Speed−1 advances per row) cannot be represented. The mapping matches RATE and PEAK DEPTH, not
> shape/phase; the sample autovibrato (a per-sample effect the corpus does not use) is still baked. The writer
> inverts the same mapping, so an `.it` round trip keeps the LFO family (a fine U returns as an H of equivalent
> audible depth because IT's H/U share one depth register). Pinned by `tests/it_import.cpp`:
> `testNativeLfoEffects` and `testVibratoBake`. The paragraphs below describe the SUPERSEDED bake rationale and are
> kept for the measurement history they record.
>
> **MEASURED PITCH-TRAJECTORY VERIFICATION (2026-10-24, audit round 2).** Onset comparison cannot see a wrong
> vibrato depth or rate (the notes still land on time), so the round added `tools/it_pitch_compare.py`: it tracks
> the fundamental frequency of two renderings of the same module (autocorrelation, 2048-sample frames, parabolic
> lag interpolation), removes each signal's own slow pitch trend, and reports the vibrato rate and depth of each
> plus the frame-by-frame agreement of the two modulation curves. On the user's own reference renders:
> `ff6_troian` - 620 same-note frames, median pitch ratio -3.85 cents, modulation correlation 0.65, rate 2.51 Hz
> (reference 2.10 Hz, the driver's 6.25/code quantisation), depth ratio 0.98; `smw_airship_2` - median ratio
> +25.06 cents, modulation correlation **0.93**, rate match 0.925, depth ratio 0.81. Both PASS the tool's bar
> (rate within 20 %, depth within 2x, ratio within 50 cents, correlation >= 0.25). The residual is the documented
> shape/phase approximation, not a missing law: the LFO now lands on the same beats, rate class and depth as the
> tracker render. `jp_title` (the sample-autovibrato module) also PASSES after the round-3 fix: 210 same-note
> frames, median ratio -18.62 cents, modulation correlation 0.49, rate match 0.90, depth ratio 1.18.
>
> **PACKAGED-BUILD VERIFICATION (2026-10-24).** The fixes were packaged from a clean checkout of commit 122e1f1
> (`dist/8Cetra-122e1f1-win64.zip`, SHA256 BDD23669F2B03321BF238B49FB3AA45031D0BC6BBE809B8F831CE4BAA7D66CAC,
> `dist/8Cetra/8Cetra.exe`) and the packaged binary itself was driven with a real IT module and
> `--selftest-ui`: `ff6_troian.it` track 1 reports rack tabs Main, Tempo, Markers, Volume, Pan, **Vibrato**, ADSR
> (the Vibrato page is the model's own 0xB4/0xB5 rows, not a bake), track 4 adds Slur and Pitch Wheel; `Ff7ad2.it`
> (the one corpus module with tremolo) reports a **Tremolo** page with its 32 depth nodes; track 8 of ff6_troian
> shows the Velocity tab. That is the user's "their own effects with their own tabs which we should be
> able to wire to", measured on the file the user runs rather than on the importer's model. Full ctest in
> build-ui: 170/170; `selftests_all.ps1`: 16 run, 0 failed (en and ja ui-strings resolve).
>
> **SAMPLE AUTOVIBRATO was also wrongly gated on a row cell:** it was baked inside `updateTick`, which only runs on
> non-row ticks of a row that HAS a cell, but IT's `UpdateVibrato` (IT_MUSIC.ASM 4275-4342) runs every tick while the
> note sounds. Measured effect: `jp_title`'s 1,430 autovibrato notes moved for one row and then froze. It now
> advances in the tick loop; `testEffectLawMatrix2` pins the baked pitch motion and the site count.
>
> The audit also added `testEffectLawMatrix` / `testEffectLawMatrix2`: D (slide and the immediate ±15 forms), EEx/EFx,
> G tone-portamento glide amount, J arpeggio cycle, K/L combos, N channel volume, O reported-drop, P directions and
> the both-nonzero no-op, Q retrigger, S3x waveform / S8x pan, T slide events, V, W fine-once, X, Old-Effects depth
> doubling and Amiga-mode period math - one assertion per law, all against the official source.

Four LFO families exist in IT; all four were **baked per tick** in the first implementation and counted. Arming the model's
`0xB4`/`0xB8`/`0xBC` was evaluated against the Player's measured laws and rejected at the time — the reasons are
measurements, not preference:

### 4.1 The sources and their exact laws (ITTECH.TXT + IT_M_EFF.INC)

| source | sites | law (from the official 1990s source) |
|---|---|---|
| `Hxy` vibrato | effect | speed = `x*4` per tick; depth = `y*4` (doubled with Old Effects); position advances on every tick |
| `Uxy` fine vibrato | effect | speed = `x*4`; depth = `y` (four times finer) |
| `Rxy` tremolo | effect | speed = `x*4`; depth = `y*2`; amplitude is added to the note volume (0..64) |
| `Yxy` panbrello | effect | speed = `x` per tick (the table is four times larger); depth = `y*2`; random waveform: `x` is the delay before a new random value |
| `S3x/S4x/S5x` | effect | waveform selector 0 sine, 1 ramp down, 2 square, 3 random |
| `Ixy` tremor | effect | volume ON for `x` ticks, OFF for `y` ticks (old effects adds one to each) |
| sample autovibrato | `Sample::vibrato*` | carrier position += speed; depth ramps in as the running sum of `sweep`/256, clamped at `depth`; waveform from the sample header (0 sine, 1 ramp down, 2 square, 3 random) |

The amplitude law all of them share (`CommandH`/`CommandR`/`CommandY`, `UpdateVibrato`):

```
delta = (wave * depth * 4 + 128) >> 8        wave in -64..64
```

with the waveform from IT's own 256-entry tables (ITTECH.TXT "Internal Tables"): sine `round(64*sin(2πi/256))`,
ramp down `64 - round(i/2)`, square 128 × +64 then 128 × 0, random a fresh value on every tick.

**ONE DOCUMENTATION CORRECTION, verified against the source:** IT's user manual lists `S3x` as
"0 sine, 1 square, 2 ramp down", but the table order in IT_M_EFF.INC (and the sample header's own `ViT`
byte, and ITTECH's internal-table listing) is **0 sine, 1 ramp down, 2 square**. The source is the
authority; the manual's S3x paragraph has the two middle entries swapped.

### 4.2 Why every site is baked, never armed (`lfo.armed == 0`)

The model's Player implements 0xB4/0xB8/0xBC exactly — as the **PSX driver** does. The measured driver laws do
not match tracker LFOs:

* **Depth is asymmetric by design.** `player.cpp` depth law:
  `offset = (depth16 * v) >> 16`, and a POSITIVE offset is doubled. Depth 48/127/0xFF match the traced FF7
  PITCH registers, and the recorded swing is `+2x/-1x`; IT's LFO is symmetric. An armed vibrato would wobble
  twice as far up as down.
* **The sine form ramps in.** `kForm06` (`play/lfo_forms.h`) is four amplitude-ramping cycles: its loop starts
  at entry 117 of 159, so arming it makes the depth grow over the first ~3 cycles (≈1 s at 3 Hz) — IT's vibrato
  has no ramp-in. The only steady-amplitude shapes are a triangle/square, not a sine.
* **The rate is a quantised divisor.** `lfoRateHzForCode` = `6.25/code` (form 6) — codes 1..127 only. IT's rate
  is continuous: `0.4 * tempo * x / 64` Hz. A code can be *near* the source's rate but not the rate.
* **Random and ramp-down have no equivalent form at all.**

Baking is strictly better: `0xD8` Tuning has 0.09375-semitone (9.375-cent) resolution and exact phase, rate and
waveform, so all four classes are counted `baked` and the diagnostic says why `armed` is zero. The counters are
per class (`ItImportStats::lfos`: sites / armed / baked / dropped) so the claim is a number, not an adjective.

### 4.3 What the bake emits

| LFO | baked as |
|---|---|
| vibrato, fine vibrato, sample autovibrato | `0xD8` Tuning per changed tick (plus `0xA4` for excursions beyond ±11.9 semitones, §6) |
| tremolo | `0xA3` Volume (delta added to the note volume, clamped 0..64) |
| panbrello | `0xAA` Pan (delta added to the 0..64 pan) |
| tremor | `0xA3` Volume gating (0 while off) |
| random waveforms | a documented deterministic xorshift sequence keyed by (track, tick, kind) — the same module always imports to the same bytes (IT seeds its own `Random` from the timer, which a deterministic importer cannot reproduce) |

---

## 5. Envelopes baked — user item 5 ("all volume/pitch envelopes should be baked into the sequence if possible")

### 5.1 The envelope evaluation (`EnvelopeRunner`, IT_MUSIC.ASM `UpdateEnvelope`)

* Up to 25 nodes with tick positions; the value is interpolated linearly between nodes, one node-tick per
  sequencer tick. The value is recomputed from the node values (not accumulated) so a 10,000-tick envelope
  cannot drift by a last bit and flip a level (a measured one-step error was fixed this way).
* **Sustain loop** holds while the note is keyed and releases on note-off; **normal loop** then applies.
* The loop's LAST node is held, not descended past: the segment from the loop's end node to the next node is not
  part of the loop. (Stepping through it made a sustained note sag to zero and jump back once per cycle, and
  played the release segment once per sustain cycle — fixed in the test.)
* Running off the last node without a loop turns the envelope off. For the volume envelope that is what starts
  the note fade (IT `UpdateInstruments` rule 3), and a key-off with a looped envelope starts the fade at once
  (rule 2).
* `Envelope::filter` (pitch envelope flag bit 7 = IT 2.14 FILTER envelope) is not pitch automation: reported
  once and not applied (the PSX SPU has no per-voice filter).
* The carry flag (`Envelope::carry`, flags bit 3) only matters when a note continues across a new note (NNA
  continue/fade), which this import does not model (§11), so it is not needed; it is reported by the parser.

### 5.2 The volume composition (ITTECH.TXT "Mathematics", instrument mode)

```
level = (Vol/64) * (sampleGvL/64) * (instrumentGbV/128) * (CV/64) * (GV/128) * (VEV/64) * (NFC/1024)
```

* `Vol` — the note volume: the volume column's Set Volume when present, otherwise the sample's default volume;
* `sampleGvL` — `Sample::globalVolume`; `instrumentGbV` — `Instrument::globalVolume`;
* `CV` — the channel volume (header, `Mxx`, `Nxy`); `GV` — the global volume (header, `Vxx`, `Wxy`);
* `VEV` — the baked volume-envelope value (0..64);
* `NFC` — the note-fade component (1024 while untouched, then `-= FadeOut` per tick once the fade starts).

A fade-out reaches silence after `1024 / FadeOut` ticks (IT's count); the note is ended when the level reaches
zero after its release. `level * 127` becomes the `0xA3` Volume operand; the events are emitted only when the
7-bit value CHANGES (a static note is one event, not one per tick) and the `0xA8` Expression stays 127.

### 5.3 Pan: the pan envelope and everything that moves pan

The final pan is: note pan (channel → instrument default → sample default), IT's pitch-pan separation
`(note - PPC) * PPS / 8`, pan slides (`Pxy`), panbrello, the pan envelope (value 0..64, centre 32, applied
with IT's folded-pan law), and the header's stereo separation
`pan = (pan - 32) * separation / 128 + 32`; the 0..64 result maps to the model's 0..127 (`phase * 127/64`) and
is emitted as `0xAA` when it changes. `S8x`/`Xxx` set the 0..64 pan exactly.

### 5.4 Pitch: baked with `0xD8` Tuning (fine) + `0xA4` (gross)

The model has two pitch controls: `0xA4` PitchSlide carries an **int8 operand in WHOLE semitones**, and `0xD8`
Tuning carries a **signed byte in 1/128 octave = 0.09375 semitone (9.375 cents)**, applied immediately at its
tick and surviving note-ons (the Player keeps `m.tuning`). The bake therefore uses:

* `0xA4 length=1, semitones=delta` only for excursions beyond ±11.9 semitones (a one-tick lag, irrelevant for a
  wide sweep), keeping the `0xA4` state inside the range `0xD8` cannot cover;
* `0xD8` for the residual, emitted when the quantised value changes — so a vibrato is a run of 9.375-cent
  steps, not a run of semitone jumps.

The pitch sources baked into that stream: linear/Amiga portamento (`Exx`/`Fxx`), tone portamento (`Gxx`),
volume-column pitch slides, arpeggio (`Jxy`), the pitch envelope (IT values are HALF semitones, interpolated
64×: `offset = value / 2`), vibrato and sample autovibrato. Amiga (period) slides are integrated in IT period
space (`period += 4*param` per tick; base period `1712 * 2^(-(note-60)/12)`) and converted back to semitones;
that conversion is an approximation to the model's event grid and is counted.

The vibrato/tremolo/panbrello phases advance on every tick after the row's first (IT: effects update on
non-row frames), and the LFO phase resets at every note-on (`InitCommandH2`).

### 5.5 The ADSR split with the bank (`it_bank.h` "THE ADSR SPLIT")

The bank derives each articulation's ADSR from the IT volume envelope as a bank-only fallback. When this import
bakes the curve as absolute `0xA3` events, it re-states `ItBankResult::transparentAdsrFields` immediately after
the `0xA1` program change (opcodes `0xAD 0xAE 0xAF 0xB1 0xB2 0xB7 0xBB 0xBF`) so the voice envelope does not
multiply with the baked curve (that would square the shape). When a note's envelope is NOT baked (no volume
envelope), the articulation's own derived ADSR is left in force. `ItImportStats::adsrResets` counts the
re-statements.

### 5.6 A new note starts at its own pitch (the user's 2026-10-24 follow-up)

The user, after the first round of testing, verbatim: *"pitch bends need to automatically reset back to 0 on a new
note"*. In IT every pitch modulation is per-note — the pitch envelope, vibrato/arpeggio, the `Exx`/`Fxx` slides and
the `Gxx` glide state all belong to the note that is sounding; a new note starts at its written period. `0xD8` is an
ABSOLUTE register in the model, so the bake has to state the reset itself. Two changes make that true:

* At a note start (`startNote`), if the previous note left a nonzero tuning in force, an explicit
  `0xD8` 0 event is emitted at the new note's tick, BEFORE its `Note` event (`eventRank`: baked control 3 < Note 4)
  and before the new note's own first pitch sample (a pitch envelope that starts off-centre emits its value later in
  the same tick and therefore wins).
* The note-off path no longer zeroes the bake's change detector without emitting anything. It writes only the
  `0xA3` 0 silence; the detector keeps describing what the render is actually holding, which is what lets the next
  note know a reset is needed.

Without this, a note following a released pitch-bent note keyed on detuned by the previous note's last envelope
value (the change detector read zero while the absolute register did not). Regression test:
`tests/it_import.cpp::testPitchResetsOnNewNote` builds note → note-cut → silence → note and asserts the second note's
tick carries `0xD8` 0 before its Note event; it fails if either half of the fix is removed. Full-corpus effect: the
measured change was `0xD8` events 705,490 → 715,219 (+9,729 resets); notes, `0xA3`/`0xAA` bakes and every other
count were unchanged at that point (§15.2). AFTER the 2026-10-24 native-LFO round the same census reads 541,037
`0xD8` events: vibrato/tremolo/panbrello are no longer baked at all (they are the model's own 0xB4/0xB8/0xBC
effects), so the fall is the expected one.

---

## 6. Notes, spans, and the note column's command bytes

IT's note column has three command bytes besides the pitches: `255` note-off (`===`), `254` note-cut (`^^^`),
`253`/128..252 note-fade (`~~~`; the parser normalises 128..252 to 253). Notes 120..127 occur in converted
modules and are outside IT's C-0..B-9 range: diagnosed and ignored (`stats.invalidNotes`).

The model has no note-off opcode: a note's span IS its duration plus the ties that follow it. So the import:

* learns each note's SOUNDING span while simulating: it ends at the next note on the channel (IT's NNA cut,
  §11), at a key-off's release tail / fade-to-zero (§5), at `SCx`'s cut tick, or at the song's end;
* writes it as ONE `Category::Note` event (`duration` = the largest delta-time-table entry ≤ the span, `key` =
  the model key) plus `Category::Tie` events for the remainder (the NDS import's scheme). A span shorter than
  the table's shortest entry is rounded up and counted approximated;
* `audibleTicksOfNote(track, noteIndex)` therefore equals `tick + the written span`, which is what the Player's
  cue builder schedules its NoteOff at (`player.cpp`: `e.tick + hold`, ties retarget it). The test asserts it.

Note key law: `model key = played IT note + 12` (IT C-5 = note 60 = model key 72 = the bank's unity key). The
bank's `emittedKey()` is the authoritative played note (it follows the instrument's 120-key map); the bank's
`programFor()` is the authoritative articulation.

**The note event's byte offset**: after each track's events are sorted by (tick, rank), `Event::offset` is the
event's INDEX in that track's event vector (the NDS import's convention; `Track::offset = 0`, `reachedEnd =
true`, a `0xA0` End event last). `NoteVelocities` is keyed by (track, note event offset) and is filled AFTER
the offsets are assigned.

### 6.1 The GFF slur rule (user's requirement, 2026-10-24)

The user, verbatim: *"put a detector in there that if a note uses the GFF (ie: full speed 'G' command) then
that should be a note slur."* Their FF remixes written/converted for IT use `GFF` as a slur marker.

* **Detector**: a NOTE cell (`Cell::note` in 0..119) whose effect column is `G` (raw effect byte 7) with
  parameter `0xFF`.
* **Model**: the canonical slur pair — `0xCC SlurOn` immediately before the note event, `0xCD SlurOff` at the
  tick the slurred note's span ends. The note event carries the TARGET pitch: the Player's slur path
  (`slurOfTrack` + `prevNoteEnd >= tick`, `player.cpp`) re-keys the sounding voice WITHOUT a new attack and
  retunes it to that key. No `0xA4` glide is emitted for the cell (the pair carries the retune) and no `0xA1`
  program change is emitted (IT tone portamento keeps the sounding sample, so the articulation must not change).
* A GFF cell with NO sounding note has nothing to retune: it becomes a normal note and is diagnosed
  (`stats.slurFallbacks`).
* The G effect class counts a GFF cell as CARRIED (represented); every other G parameter keeps the existing
  approximation — a sounding-note-preserving `0xA4`/`0xD8` glide — and counts approximated.
* `ItImportStats::slurNotes` counts the emitted slur notes.

Corpus evidence (the user's own files; the Lead measured the first two columns with the independent `pyIT`
parser):

| file | pyIT G cells | pyIT GFF (param FF) | our parser's stored GFF | our PLAYED G sites | our GFF slurs | GFF with no note | our other G |
|---|---:|---:|---:|---:|---:|---:|---:|
| `ff7_boss_redone.it` | 719 | 719 | 719 | 759 | 759 | 0 | 0 |
| `ff5p_atma.it` | 512 | 500 | 500 | 630 | 615 | 3 | 15 |
| `ff6_troian.it` | 33 | 33 | 33 | 36 | 36 | 0 | 0 |
| `turittl.it` | 237 | 9 | 9 | 8 | 8 | 0 | 0 |
| `smw_airship.it` | 0 | 0 | 0 | 0 | 0 | 0 | 0 |

**The stored-cell counts agree with pyIT EXACTLY on all five files** (719 / 500 / 33 / 9 / 0), which is the
strongest form the cross-check can take: two independent parsers see the same cells and the same GFF detector.
The counts then diverge only where the ORDER WALK differs from a whole-file scan — this import counts the cells
the ORDER WALK PLAYS, `pyIT` scans the CELLS THE FILE STORES. They agree when the order list plays each pattern
once (the detector itself is identical — every GFF in the FF remixes is on a note cell). They differ when:

* the order list REPEATS patterns — `ff7_boss_redone.it` plays 759 G cells against 719 stored, `ff6_troian.it`
  36 against 33;
* patterns exist OUTSIDE the order list — `turittl.it` stores 237 G cells but only 8 are played by its 24
  orders against 62 patterns, which is why its played count is small;
* the module is an AutoSave of the same song (`ff5p_atma`'s 630 played vs 512 stored).

`ff5p_atma.it`'s 3 no-note GFF cells are the fallback case: the cell carries a note but no voice is sounding
on its channel yet (a converted file's first note), so it is played as a normal note.

### 6.2 Retrigger, arpeggio, tremor, tremor of the note

* `Qxy` retrigger: baked as REPEATED note events at `y`-tick intervals, with the volume modifier (`x`) applied
  to the note volume each time (ITTECH's Q table). Counted `retriggersBaked`.  IT's retrigger counter is not
  per-row state: it persists across consecutive Q rows, is reinitialised by explicit note data, decrements on
  tick 0 when the Q row has no note column, and is cleared by a row without Q.  `LTTP_8.IT` was losing every
  row-boundary retrigger (Q03 with speed 3), so its Q-driven volume crescendo played one long note instead of
  repeated rising attacks; the synthetic `retrigger counter across rows` test pins ticks 0/3/6 and velocities
  24 -> 30 -> 36.
* `Jxy` arpeggio: baked as per-tick pitch offsets `0, +x, +y` (the canonical model has no arpeggio opcode).
* `Ixy` tremor: baked as volume gating (on for `x` ticks, silent for `y`), not a re-attack.
* `Kxx`/`Lxx` (dual commands): the vibrato/volume-slide halves are baked like `D`/`H`; `L`'s tone-portamento
  half is the approximated glide, so `L` counts approximated.

---

## 7. The volume column and the Velocity tab — user item 7

The IT volume column's byte space (ITTECH.TXT "Pattern data"):

| byte(s) | meaning | import |
|---|---|---|
| 0..64 | Set Volume | note volume; ALSO the per-note velocity source (§7.1) |
| 65..74 | fine volume up | applied once at the row start, baked into the level |
| 75..84 | fine volume down | same |
| 85..94 | volume slide up | per tick, baked into `0xA3` |
| 95..104 | volume slide down | same |
| 105..114 | pitch slide down | per tick, baked into the pitch stream (`x*4` units = `x/16` semitone) |
| 115..124 | pitch slide up | same |
| 128..192 | Set Panning (0..64) | `0xAA` |
| 193..202 | tone portamento, speed from IT's `SlideTable` | approximated glide (the model has no retune-without-attack except the slur) |
| 203..212 | vibrato depth (`4*x`) | baked into the vibrato stream |
| >212 | outside IT's space | diagnosed, ignored |

### 7.1 The Velocity law

`edit::NoteVelocities` is the model's per-note Velocity extension (a side table — AKAO has no velocity byte).
The import fills it from the volume column's Set Volume at each note row:

```
velocity = clamp(round(volume * 127 / 64), 1, 127)      // 0..64 -> 1..127
velocity = 127                                          // when the cell has no Set Volume
```

`NoteVelocities::set` stores 127 as "no entry" (the class's default), so a full-volume note leaves no row.
`ItImportStats::volumeColumn[SetVolume].seen` counts the sites (the corpus has 426,702 across the 469 modules),
and every note's entry is keyed by (track = channel index, offset = the note event's byte offset, §6).

**Open item O-2 (documented, not hidden):** `edit::expandVelocityForPlayback` applies the table by APPENDING
`0xA3`/`0xA8` at each note's tick. Because this import ALSO bakes the volume column into the `0xA3` level (the
model's own playback must sound right without any velocity extension), a shell that applies the expansion to an
imported track would multiply the volume-column contribution in twice (the loudness error is up to the
volume-column amount). The Velocity tab is still the user's editable view and the baked level is the
authoritative audio; the shell integration must either skip expansion for untouched imported tracks or decide
that a velocity edit REPLACES the baked level. This is the UI workstream's call, recorded here so it is not
found later as a loudness bug.

---

## 8. Instruments, samples and program changes — user item 6

* `buildItBank(module, options.bank)` builds the PSX bank and the `config::InstrumentModel` (every module
  sample → a bank articulation + a Sample row; every module instrument → an Instrument row with its 120-key map
  resolved to regions/drum records). The import moves both into the result (`ItImport::bank`,
  `ItImport::instrumentModel`) and copies the bank's census into the stats.
* **Program changes**: at every note, `ItBankResult::programFor(instrument, sample, writtenKey)` resolves the
  articulation (octave-copy aware); when it differs from the track's current program, a `0xA1 ProgramChange` is
  emitted immediately BEFORE the note event and the ADSR fields are re-stated (§5.5). The first note of a track
  always emits one (the session starts on program 0 — the measured "every track played program 0" defect was
  exactly a pre-assignment that made this comparison always equal).
* The note key is `ItBankResult::emittedKey(...)` — the keyboard map's played note + 12. Octave copies change
  the PROGRAM, never the key (the bank's law), so the two calls are always written together.
* The bank's transcode laws (storage-rate fold, loop forwarding, ping-pong approximation, sustain-loop
  resolution, stereo mix-down) are docs/142's subject, not this file's.
* `ItImportStats::programSwitches` counts the `0xA1` events; the corpus has 56,493 across 469 modules.

---

## 9. The effect ledger — every class, and where every cell went

Every cell with an effect column is counted in exactly one disposition class per occurrence:
`carried + approximated + dropped == seen` (the corpus test asserts the identity for every letter, every S
subcommand and every volume-column class). "Carried" means the audible result is represented exactly enough
that a listener would not call it wrong; "approximated" means represented with a named difference;
"dropped" means there is no representation and the diagnostics name it.

### 9.1 The effect column (A..Z)

| class | IT meaning | disposition | representation / reason |
|---|---|---|---|
| A | set speed (ticks/row) | carried | changes the walk's row spacing; no tempo event (the BPM is unchanged) |
| B | position jump | carried | timeline walk; a backward jump becomes the `0xC8`/`0xCA` loop pair |
| C | pattern break (hex row) | carried | timeline walk |
| D | volume slide / fine | carried | baked into `0xA3` level (IT's Dxy/Fx nibble rules, memory included) |
| E/F | portamento down/up | carried | baked into the `0xD8`/`0xA4` pitch stream (Amiga mode approximated to the event grid) |
| G | tone portamento | GFF carried (slur, §6.1); other params approximated | the sounding note is kept and glided; the model has no retune-without-attack except the slur |
| H/U | vibrato / fine vibrato | carried | baked (`0xD8`), §4 |
| I | tremor | carried | baked as volume gating |
| J | arpeggio | carried | baked as per-tick pitch offsets |
| K | vibrato + volume slide | carried | both halves baked |
| L | tone porta + volume slide | approximated | the slide half is baked; the tone-porta half is the approximated glide |
| M | channel volume | carried | folded into every channel's `0xA3` |
| N | channel volume slide | carried | same |
| O | sample offset | dropped | the bank exposes no per-note start offset; named |
| P | pan slide | carried | baked into `0xAA` |
| Q | retrigger | carried | baked as repeated note events + IT's volume modifiers |
| R | tremolo | carried | baked into `0xA3`, §4 |
| S | subcommands | per subcommand, §9.2 | |
| T | set tempo / tempo slide | carried | `0xE8` at the row tick / one per changed tick |
| U | fine vibrato | carried | baked, §4 |
| V | global volume | carried | folded into every channel's `0xA3` |
| W | global volume slide | carried | same |
| X | set pan | carried | `0xAA` |
| Y | panbrello | carried | baked into `0xAA`, §4 |
| Z | filter / MIDI macro | dropped | `Zxx` is IT's per-voice resonant filter: a signal-path feature no canonical-model opcode, bank field or chip voice carries (the PSX SPU and the S-DSP have no per-voice filter). The macro form drives the tracker's MIDI output, not the model's chip voices, so it has no sink either. Named per occurrence |

### 9.2 The S subcommands

| sub | meaning | disposition / reason |
|---|---|---|
| S0x, S1x, S2x | S3M leftovers (glissando, finetune) | dropped — IT's own `CommandSTable` no-ops them; named |
| S3x | set vibrato waveform | carried (0 sine, 1 ramp down, 2 square, 3 random — source order) |
| S4x | set tremolo waveform | carried |
| S5x | set panbrello waveform | carried |
| S6x | pattern delay, x ticks | carried (row span) |
| S7x | instrument controls | S70-72 past-note cut/off/fade: dropped (one-note-per-track cuts them anyway); S73-76 NNA set: approximated (the model is one note per track); S77/S78 volume-envelope off/on: carried; S79/S7A pan-envelope off/on: carried; S7B/S7C pitch-envelope off/on: carried |
| S8x | set pan | carried |
| S9x | surround / reverb switches | dropped — the model's pan is one 0..127 value with no SURROUND state (the PS1 SPU's surround is a hardware flag this model does not carry), and IT has no reverb unit (user item 8), so the switch has nothing to switch |
| SAx | high sample offset | dropped (as O) |
| SBx | pattern loop | carried (walk, capped/diagnosed) |
| SCx | note cut after x ticks | carried (note span ends there) |
| SDx | note delay x ticks | carried (cell data delayed; effect starts at the row) |
| SEx | pattern delay x rows | approximated — the row's span is extended by `x` rows; IT's re-init of the effect columns per delayed pass is not repeated |
| SFx | MIDI macro select | dropped — it picks one of the tracker's MIDI macros, which only affect the tracker's MIDI output; the canonical model has no MIDI sink (an imported song plays through the chip voices, not MIDI), so there is nothing to select |

### 9.3 What the corpus actually uses

Across the 469 modules the corpus test's full walk reports these classes: A, B, C, D, E, F, G, H, J, K, L, M,
N, O, P, Q, R, S, T, U, V, W, X, Y and Z. (I — tremor — and the S subcommands occur through S.) Every class is
in the ledger above; a class with `seen > 0` is printed with its carried/approximated/dropped split in the
report, and every dropped class names its reason (§13).

### 9.4 Undefined effect bytes (outside A..Z)

| class | disposition | reason |
|---|---|---|
| any effect-column byte outside 1..26 | dropped, per occurrence | it is not an IT command (ITTECH.TXT's valid range is 1..26 = A..Z), so there is nothing to map; the cell has no effect and the byte is NAMED in the diagnostics |

One corpus file, `ff7lb3-m.it`, carries 4 such bytes — the only file in the 469. They are NOT silently
swallowed: the diagnostics say "effect byte N is not an IT effect letter (1..26); the cell has no effect", and
the corpus test checks that sentence for every file with undefined bytes
(`AKSEQ_FULL_CORPUS=1`: "files with undefined effect bytes 1 (4 site(s), all named in the diagnostics)").
This row is the evidence that the class is real and handled, not theoretical.

---

## 10. Effects that change the TIMELINE or the GLOBAL level (where the bake sees them)

* `Axx`, `Bxx`, `Cxx`, `Txx`, `T0x`/`T1x`, `S6x`, `SEx`, `SBx` are consumed by the walk (§3) and never reach a
  track as per-channel state.
* `Vxx`, `Wxy` are global: the walk integrates them into a `(tick, value)` lane and the simulation applies the
  lane to every channel's level. `W` uses IT's D-style nibble rules with its own memory.
* `Mxx`, `Nxy` are per channel: folded into that channel's `CV` (with `N`'s slide shape and memory).
* `Xxx`, `Pxy`, `S8x`, `Yxy` and the pan envelope are all merged into one `0xAA` stream (§5.3).
* `SDx` delays the cell's note/instrument/volume data; the effect-column command still initialises at the row
  start (IT's "interpretation delay").

---

## 11. 64 tracks, one note per channel — user items 2 and 3

### 11.1 Tracks

* Up to `kMaxModelTracks = 64` tracks, one per IT channel that SOUNDS (has at least one note), in ascending
  channel order; `kMaxChannels = 64` is IT's own ceiling.
* Channels that carry data but no note are dropped and counted (`droppedTracks`); channels the module disables
  (header channel-muted bit) are counted (`channelsDroppedByMute`) and their effects are still walked for
  timing/global commands, exactly as IT does.
* `sequence.trackBits` names the kept tracks; every track ends with the canonical `0xA0 End`, `reachedEnd =
  true`; `Track::voiceKind` is `Percussion` only when the sample/instrument names it plays name themselves as
  drum/percussion material (the name heuristic is documented in `simulateChannels`), `Melodic` otherwise.
* The synthetic test imports a 64-channel module to 64 tracks (the corpus never reaches 64; its maximum is 34).

### 11.2 One note at a time

IT patterns carry at most one note per channel per row; the model's one-note-per-track rule is therefore
satisfied by construction. The tracker's New Note Actions are the exception and are named:

* NNA `cut` (ITS DEFAULT) and DCT/DCA actions are exactly the model's behaviour (a new note cuts the old one).
* NNA `continue` / `note off` / `note fade` keep the old note sounding ON THE SAME CHANNEL. The model is one
  note per track, so those past notes are cut at the new note and counted approximated; `S70`/`S71`/`S72`
  (past-note cut/off/fade) are dropped with that reason. The corpus's modules overwhelmingly use `cut`.

### 11.3 Muted channels

`Header::channelMuted[]` (bit 7 of the channel-pan byte) is used: a muted channel contributes no track and no
notes; its timeline/global commands were already applied by the walk (the "effects in muted channels still
run" rule). The count is reported.

### 11.4 Zero-track imports never happen silently

If no track was produced, the report carries a sentence naming the reason and the counts:

* `the module declares no samples, so nothing can sound` (BM.IT: 7 instruments, 0 samples);

* `no pattern cell carries data (an empty/sample-only module)`;
* `every channel that carries pattern data is disabled (muted) by the module` (the OpenMPT autosave
  `ff7opp.it.AutoSave.20180315.153918.it`: 15 instruments / 14 samples, all note channels muted);
* `no note cell resolved to a sample the module maps` (k1200_str.it: 11 samples and a broken instrument map,
  so no note resolves);
* `no pattern cell carries a playable note (an empty/sample-only module)`.

The corpus test asserts that EVERY 0-track import carries that sentence and that the count of 0-track imports
equals the number of files the diagnostics classify as no-playable-music.

---

## 12. No reverb — user item 8

Impulse Tracker has no reverb unit. The import sets `Sequence::reverbType = 0`, emits no `0xC2`/`0xC3` reverb
send events and leaves `Sequence::snesEcho` absent, so the Song/Effect rack reads the effect OFF rather than a
leftover preset. The report says so in one sentence.

---

## 13. Determinism, limits and what is reported

* **Deterministic output**: one fixed pseudo-random sequence (keyed by track/tick/kind) for the random LFO
  waveforms; all event ordering is `stable_sort` by (tick, rank); no floating-point formatting in the
  diagnostics. The same module always imports to the same bytes.
* **Caps** are in §3.3; the per-track event guard is enforced twice (the bake refuses to push past the cap, and
  the assembly trims Note/Tie tails to exactly `kMaxEventsPerTrack` keeping End last). `stats.tracksTruncated`
  and `stats.capsBound` report it; the synthetic 240k-tick test exercises the guard.
* **Every dropped class is named** in the diagnostics with its reason; every approximation is named; the
  zero-track reason is a sentence under all circumstances.
* **THE EDITOR'S BYTE-OFFSET BOUND.** An IT song loop becomes the canonical `0xC8`/`0xCA` pair on every track
  with music inside the loop body (§3), and the editor deliberately refuses edits that would reorder bytes on a
  branch/counted-loop-addressed stream (`edit/song_edit.h`'s refusal). So on an imported IT song, note drag and
  rack node delete are refused on such a track — the sequencer will not corrupt a byte-addressed stream. The
  Velocity tab is unaffected: it edits a side table keyed by event offset, never the event stream (docs/138
  §9.6). A track with no song loop in its body imports with no such marker and is editable like any other.

---

## 14. Tests

`tests/it_import.cpp` — a plain executable returning non-zero; `check(cond, msg)` style, zero fixtures.

Synthetic `Module` cases (always run):

| test | pins |
|---|---|
| basic mapping | ppqn 24, tracks, keys (IT 60 → model 72), durations, tempo period, dry reverb, End last |
| ties | a 204-tick note = 192 + a 12-tick tie; `audibleTicksOfNote` agrees |
| tempo | `Txx` → `0xE8` at the row tick with `periodForBpm`; the seconds integration |
| loop | `Bxx` back → `0xC8`/`0xCA`, `Track::loops`, `loopPoint`/`loopEnd` offsets |
| volume envelope | a 3-point curve's exact `0xA3` sequence (tick 0 = 127, tick 10 = 64, tick 21 = 0) |
| sustain envelope | the sustain loop holds 16/64 under the key; the release continues after note-off |
| pitch envelope | `0xD8` Tuning reaches 2 semitones as raw 21; no `0xA4` for a small curve |
| vibrato | every site is baked, none armed; the first non-row frame's exact tuning value |
| programs | `0xA1` before notes selects the bank programs; ADSR re-statement; bank lists non-empty |
| velocity | volume 32 → velocity 64; full/no volume → 127; offsets-keyed table |
| 64 tracks | a 64-channel module → 64 tracks, full `trackBits`, every track End |
| event cap | a 240k-tick vibrato track hits `kMaxEventsPerTrack` and reports it |
| effect census | carried+approximated+dropped == seen for every letter and S subcommand; dropped classes named |
| baked classes | arpeggio/retrigger/tremor are carried, not dropped |
| break/delay | `Cxx` reaches the hex row of the next order; `S6x` extends the row span |
| sample mode | the instrument column as a sample number, no instrument envelopes |
| empty orders | no playable order → pattern 0 once, diagnostic present, no loop |
| GFF slur | one `0xCC` before the target-pitch note, one `0xCD` at its span end, no `0xA4` between, no `0xA1` on the slurred note, `stats.slurNotes == 1`; a normal `G10` still takes the approximation path |

Corpus section: walks `AKSEQ_IT_DIR` ("I:/music work"), depth ≤ 2, deterministic 16-file spread by default;
`AKSEQ_FULL_CORPUS=1` walks all 469 and prints the aggregate census. It asserts per file: parses, imports,
ppqn 24, dry, ≤ 64 tracks, every effect class's disposition sum, no silent undefined bytes (each named), the
zero-track reason sentence when 0 tracks, and prints the census. It also runs the targeted checks
`hihat.it`/`hsnare.it`/`fflbbass.it` (pattern-0 fallback) and prints the GFF census for the FF remixes. It
exits 3 (SKIP) without the drive, and never copies a fixture into the tree.

Run: `pwsh -File tools\devbuild.ps1 -Target it_import -Test "^it_import$"`.

---

## 15. Verification record (2026-10-24)

### 15.1 The target

```
pwsh -File tools\devbuild.ps1 -Target it_import -Test "^it_import$"
=> 100% tests passed, 0 failed (1 test), warning-free under /W4 /permissive- /we4062
```

### 15.2 Corpus census — 469 modules

Command (the Lead's headless report; the independent walker):

```
build-ui\tools\ittool.exe --import --corpus "I:/music work"
```

```
census: 469 files, 469 parsed, 0 failed, 34 with parser diagnostics,
        469 imported, 0 import failures, max channels 62
```

The importer's own full-corpus walk (`AKSEQ_FULL_CORPUS=1 build-ui\tests\it_import.exe`) reports:

| measure | value |
|---|---:|
| files / parsed / imported / import failures | 469 / 469 / 469 / 0 |
| max source channels | 62 (the container's pattern span; the IT format allows 64) |
| max channels with simulatable data in one import | 34 (the corpus never reaches 64; the 64-track path is covered synthetically) |
| model tracks kept | 3,969 |
| channels dropped (no notes) | 85 |
| files with 0 tracks | 3, each with a reason sentence (§11.4) |
| note events / ties | 720,105 / 310,805 |
| `0xA1` program changes | 56,493 |
| baked `0xA3` level events | 3,926,722 |
| baked `0xAA` pan events | 474,267 |
| `0xD8` tuning / `0xA4` slide events | 541,037 / 15,545 |
| velocity (Set Volume) sites | 426,702 |
| notes with a baked volume envelope | 429,785 |
| GFF slur notes | 26,551 |
| LFO sites — vibrato / tremolo / panbrello / sample autovibrato | 267,110 / 456 / 0 / 29,861 (the first three are ARMED as 0xB4/0xB8/0xBC, the sample autovibrato is baked; §4) |
| loops emitted (0xC8/0xCA pairs) | 235 |
| largest single track | 13,818 events (under the 200,000 cap) |
| effect classes seen | A B C D E F G H J K L M N O P Q R S T U V W X Y Z |

The zero-track three are classified in §11.4 by name and reason (`BM.IT`, `k1200_str.it`, one OpenMPT
autosave), and the corpus test asserts the count equals the number classified; none is a silent drop. One file
(`ff7lb3-m.it`) has 4 undefined effect bytes, each named in its diagnostics.

### 15.3 The GFF census

§6.1's table; the detector's own corpus count is 26,551 slur notes across 469 modules, and the curated
per-file counts (`ff7_boss_redone` 759, `ff5p_atma` 615 + 3 no-note, `ff6_troian` 36, `turittl` 8,
`smw_airship` 0) are the evidence that the detector fires on exactly the user's remixes.

### 15.4 The audio oracle (independent render)

The user has reference WAV renders beside many modules. The Lead compared `ff6_troian.it`'s import against the
user's own `I:\music work\ff6_troian.wav`:

* full 55 s compared, global lag +0.0 ms;
* 945 of 995 reference onsets matched within 40 ms = **95.0%**, median error **15 ms**.

That validates the 24-tick timing law, the order walk and the note placement against an independent render, and
it is the only audio-level claim this import makes. The oracle is the USER's render, not a tracker emulator
(this machine has no IT player).

**The stale-oracle rule, measured:** a WAV is only an oracle when it was written with (or after) the module
it renders, and its lead-in matches. Two exceptions found in the corpus:

* `turittl.it`'s `.wav` was written the same night but BEFORE the module's last save, and has a 5.4 s lead-in
  the module's pattern 0 does not contain — do not treat its onset mismatch as an import defect;
* `hihat.wav` was written 45 s BEFORE `hihat.it`, and `hihat.it` has no pattern data at all — its reference is
  a SAMPLE AUDITION, which is exactly why the import's patternless fallback emits one audition note (§3.5).

**The fallback modules were rendered through the Player** (`ittool --render`; peak/RMS/non-silent are the
render's own audio, not a claim):

| module | tracks | render length | peak / RMS | non-silent |
|---|---:|---|---|---:|
| `hihat.it` | 1 | 0.480 s (the sample's own length) | 7073/32767, RMS 623.6 | 54.3% |
| `hsnare.it` | 4 | 7.700 s | 18725/32767, RMS 1382.5 | 5.0% |
| `fflbbass.it` | 1 | 2.696 s | 1500/32767, RMS 719.3 | 83.8% |
| `HISS.IT` | 1 | 5.764 s | 8237/32767, RMS 874.2 | 39.0% |

None is silent, which is the property the fallback exists for.

---

## 16. Open items

* **O-1 — NNA continue/fade past notes** are cut (one note per track, the user's item 3) and counted
  approximated; a future multi-voice track model could sound them.
* **O-2 — Velocity double-application** when the shell applies `expandVelocityForPlayback` to an imported
  track: the baked level already carries the volume column, so a render-time expansion multiplies it again
  (§7.1). The shell workstream must choose "skip expansion for untouched imports" or "a velocity edit replaces
  the baked level".
* **O-3 — No tracker-emulator audio oracle on this machine.** The user has WAV renders, not an IT player, so
  any claim beyond §15.4 would be unmeasured. A future round could compare more modules' onsets and, for a
  small set, the per-tick envelope/LFO shape.
* **O-4 — Amiga (period) slides** are integrated in period space and converted back to the model's
  9.375-cent pitch grid; they are exact at the tick scale a listener hears but not bit-exact to IT's integer
  period arithmetic. Counted approximated when the flag is off (`linearSlides == false`).
* **O-5 — `Oxx`/`SAx` sample offsets** are dropped (the bank has no per-note start offset). A future bank
  extension could expose a start-offset articulation per used offset.
* **O-6 — IT's `Zxx` filter/resonance** (and the pitch envelope flagged as a FILTER envelope) has no
  canonical-model sink; dropped and named. The PSX SPU and the S-DSP have no per-voice resonant filter.
* **O-7 — Patternless audition fallback** emits one synthetic note for a module with no pattern data at all
  (hihat.it). It is the only invented content in this import; it is named in the diagnostics, and the
  alternative was silence for a file the user's reference render plays.
* **O-8 — `pyIT`/our GFF counts** differ where the order list repeats patterns or leaves patterns unplayed
  (§6.1); the detector is identical, the count unit differs (stored cells vs played cells).
