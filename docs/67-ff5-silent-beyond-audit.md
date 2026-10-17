# 67 — *The Silent Beyond*: a full sequence/effects audit, and the starting-offset defect under it

**The user's request (2026-10-17).** "Do an absolute full audit of the sequence and effects (DO NOT touch
samples)… (1) FF5's slurs treated like FF6/FF7's — notes overlap, the pitch bends instantly to the new note;
(2) pay extra attention to sequences where the starting offset is ignored (*The Silent Beyond* has a lot of
offset notes because it's sustaining a harp sound in the intro); (3) song length must match the original,
with looping enabled."

**The result, in one line: the "starting offset" was not a note-timing rule at all — it was the SNAPSHOT'S
MID-SONG CURSOR. Every FF5 `.spc` is dumped while its song plays, so `dp $0C+2t` holds where each track had
got to, not where it starts. Decoding from those cursors began all eight tracks mid-pass: it dropped each
track's init block (volume, pan, program, echo, ADSR, vibrato, master volume and Silent Beyond's OPENING
TEMPO) and, on four tracks, 7,680 ticks of counted-rest intro. With the song's real starts recovered from the
relocation header the game copies into ARAM, the converted sequence now ends at 21,696 ticks against the
VGMTrans reference MIDI's 21,694, and the transport reports 312.43 s against the reference's 312.40 s.**

All numbers below are measured on the shipped tree; the commands are in §7. The samples were not touched.

---

## 1. The starting offset — the root cause, and how the real starts are recovered

### 1.1 The measurement

`FF5SNES/218 The Silent Beyond.spc` carries live cursors

```
dp $0C: 1C2F 1D8B 1EB9 1FF9 2173 221F 22E3 235A
```

The VGMTrans reference MIDI names the same song's eight tracks

```
"Track: 0x1C14" 0x1D7B 0x1EB1 0x1FF3 0x2161 0x220D 0x22D1 0x2348
```

and the ARAM bytes at those addresses are init blocks (`D2` volume, `D4` pan, `EA` program, `E2` echo,
`EB/EE` ADSR, `D7` vibrato, `E4` octave, and the song's `F3 44` opening tempo), not mid-phrase bytes. The
difference is the snapshot: the emulator capture was taken after the song had been playing, so every live
cursor is *inside* its track.

### 1.2 The header the game copies into ARAM

The game copies each song into ARAM with the song's own relocation header in front of it:

```
h+0x00  u16      the song's data base, as a 16-bit ROM address
h+0x02  u16 x8   the eight track starts, as 16-bit ROM addresses
h+0x12  u16      the song's end, as a 16-bit ROM address
h+0x14           track 0's stream begins here
```

Only the DIFFERENCES between those words are needed:

```
start[i] = h + 0x14 + ((ptr[i] - ptr[0]) & 0xFFFF)
```

so the ROM is not required — and the formula reproduces the VGMTrans addresses exactly for Silent Beyond,
plus the byte-level confirmation that each start begins a real init block.

### 1.3 The decoder change (`akao_snes_v3.cpp`)

`decodeFf5SpcSong` now scans ARAM for that header when `Ff5DecodeOptions::recoverTrueTrackStarts` is on
(the default), and **accepts a candidate only when the song itself confirms it**:

* the structural test (`base == ptr[0]`, end within ARAM, every derived start inside the song region);
* the snapshot evidence: a live cursor is later in the same track, so `start[i] <= live[i]` for every live
  cursor inside the candidate's own region;
* a walk from every derived start must actually VISIT that track's live cursor.

MEASURED over the 68 fixtures: **58 songs recover**; the ten that do not keep the live-cursor decode and say
so in their diagnostics (stale/out-of-region cursors, or — on `123 Run!` and `209 Waltz Suomi` — a live cursor
EARLIER than its own derived start, which no pass can produce). The recovery is exposed on the result
(`Ff5Song::trueTrackStarts`, `trueTrackStartsRecovered`, `songHeaderAddress`) and the live values stay in
`trackPointers` untouched, because the export writes those back.

### 1.4 What the recovery exposed

* **The init blocks are real music state.** Silent Beyond's eight tracks now decode their `$EA` programs, their
  `$EB/$$EE` envelopes, their `$D7` vibrato and `$E2` echo routing, and the song's opening `F3 44` (tempo 68,
  73.79 BPM) — the last of which the old decode could only guess from `dp $7D`.
* **A percussion rule was a workaround for this defect.** The rule "a track is percussion if it issues `$EA`
  and does not step the octave" was validated in Mesen on "104 Hurry! Hurry!", whose drum tracks played key 69
  where the old decode produced 81. With their init `E4 05` decoded, the octave path itself gives 69 — the
  rule had been compensating for the missing init octave. The rule is kept (the corpus still has 34 percussion
  tracks) but an octave command now only marks a track melodic when it runs BETWEEN notes
  (`Ff5Track::movesOctaveBetweenNotes`); an init-block octave is a header byte, not a melodic step.
* **A `$DB` pan-LFO census was contaminated.** `207 Beyond the Deep Blue Sea` was recorded with six pan-LFO
  events; two of them were sample-data garbage read after the mis-started walk followed a `$FA` whose absolute
  reading lands at `$5E55`. The true count is four (`tests/ff5_convert.cpp`).

---

## 2. Item 1 — FF5's slur, as FF6/FF7 write it

### 2.1 What FF5 does, and why a tie that follows a slide is a slur

`$D6 (length-1, interval)` retunes the sounding voice (`$FB41 += interval`, then the pitch register is
recomputed) and the sequence holds the voice with a TIE, which suppresses both key-on and key-off. docs/44 §4.3
is unambiguous that there is no slur/legato OPCODE in V3; the FIGURE is `note, $D6, tie, $D6, tie, …`. FF6's and
FF7's slurs are the same mechanism (docs/55): one held voice, retuned at each note boundary.

The converter therefore turns a `$D6` + tie into an FF7 `0xCC SlurOn … 0xCD SlurOff` span whose interior notes are
the retuned keys. Four defects were found and fixed in the shipped model:

1. **The interval was applied TWICE.** The `0xA4` slide was emitted as well as the retuned note's key, so the
   Player bent the voice again one tick after the retune. On the long held string note that left the whole note
   two semitones sharp — the user's "half pitch bend, half slur". The slide is now BUFFERED
   (`Build::pendingSlides`) and DROPPED when the next note-like event is the slur retune.
2. **The span opened on the retune instead of on the note being bent.** The Player's rule is
   `prevNoteEnd >= e.tick`, and a note decoded outside a span has the two-tick release cut, so the FIRST retune
   re-attacked. The `0xCC` is now INSERTED BEFORE the attack note, exactly as FF7 writes it; the Player treats
   the first note inside the span as an attack (nothing to bend from) and every later note retunes.
3. **The notes did not overlap.** Even inside a span, the model wrote `delta - 2` durations, so
   `prevNoteEnd >= e.tick` was false by two ticks. Slurred notes now keep their FULL written length, and the
   note being bent into is held to the retune's tick (`holdPreviousNoteUntil`). That is docs/55's "the notes
   slightly overlap".
4. **A long slide was being flattened into an instant retune.** Silent Beyond's track 3 carries `$D6 18 05` — a
   25-tick glide of +5 semitones, twice on the ending loop — and the cartridge plays that as a slide (there is
   no portamento opcode in V3; the long `$D6` IS the portamento). A slide longer than one tick now stays an FF7
   `0xA4` glide UNDER its tie, and the sounding-key accumulator moves with it so a later slur still retunes from
   the right pitch.

### 2.2 Measured

| | Silent Beyond |
|---|---|
| source `$D6` executions in the decoded walk | **116** |
| → one-tick slides turned into slur RETUNES | **112**, inside **36** `0xCC` spans |
| → long slides kept as `0xA4` glides | **4**, each length **25 ticks** (= operand `0x18` + 1) |
| check | 112 + 4 = 116, the invariant `tests/ff5_convert.cpp` pins |
| editor `edit::slurSpans` output | **116 spans** (the piano roll draws from this same call) |

The Player's own voice trace of the exported PSF, on the string passage at 227 s:

```
tick 14760  key 69  hold 6   (attack, inside the span)
tick 14766  key 71  hold 6   (slur: retunes the sounding voice)   pitch 0x132C
tick 14772  key 72  hold 6   (slur: …)                            pitch 0x1450
tick 14778  key 74  hold 6   (slur: …)                            pitch 0x16CC
tick 14784  key 76  hold 96  (slur: …)                            pitch 0x1997
```

Register ratios: 0x132C/0x1114 = **+2.00 semitones**, 0x1450/0x132C = **+1.00**, 0x16CC/0x1450 = **+2.00**,
0x1997/0x16CC = **+2.00** — the cascade 69→71→72→74→76 with no extra bend. That is the figure the MIDI cannot
show (VGMTrans writes no bends for FF5 at all).

---

## 3. Item 2 — "sequences where the starting offset is ignored"

The starting-offset defect is §1: a `.spc` starts every track at its LIVE cursor. Silent Beyond is the extreme
case because its intro is *built* out of long counted rests (tracks 4-7 open with `$F0 27` around one 192-tick
rest = 40 passes = 7,680 ticks), so the old decode began them ~6,500 ticks early, and because four tracks'
init blocks carry the song's only tempo change and its vibrato/echo state.

The other half of the same defect is the revisit cap. A **counted** `$F0` always terminates — the driver's own
`$F1` decrements the count and falls through at zero — so it is no longer subject to `kMaxRevisits`; only
infinite loops are. That is what makes the 40-pass intro decode instead of being "closed and resumed" after six
passes.

**Acceptance evidence: our decode against the reference MIDI.** Reading every event through the app's MCP
(paging, not the first 512) and matching (tick, key) with ±1 tick (VGMTrans starts its clock at tick 1):

| our track | MIDI track | ours | MIDI | matched |
|---|---|---|---|---|
| 0 | 1 | 226 | 223 | 218 (97.8 %) |
| 1 | 2 | 515 | 643 | 515 (80.1 %) |
| 2 | 3 | 275 | 275 | **275 (100 %)** |
| 3 | 4 | 504 | 514 | 456 (88.7 %) |
| 4 | 5 | 138 | 102 | 86 (84.3 %) |
| 5 | 6 | 137 | 109 | 85 (78.0 %) |
| 6 | 7 | 70 | 74 | 70 (94.6 %) |
| 7 | 8 | 46 | 60 | 46 (76.7 %) |
| **total** | | | **2000** | **1751 (87.5 %)** |

Every track matches at shift 0 and octave 0 (before this round the layer matcher found NO track with a
non-weak match). The gaps are expected shapes: tracks 4/5 have MORE notes than the MIDI because our model
writes the slur RETUNES as notes where the MIDI extends one note, and tracks 1/3/7 have fewer where the MIDI
holds repeated notes through rests.

---

## 4. Item 3 — song length and looping

* **The model's one pass ends at 21,696 ticks.** The reference MIDI ends at 21,694; the tempo map now agrees
  event-for-event (ours 0/3840/8352/8448/11712/14784/17760/17808/17856 against the MIDI's
  1/3841/8353/8449/11713/14785/17761/17809/17857 — the constant +1 is VGMTrans' own clock offset).
* **The transport reports 312.429 s against the MIDI's 312.400 s (0.01 %).** That required one further fix:
  the declared length is the MUSIC's length (`timeline_.musicLastTick`), not the padded expanded maximum. For a
  song with an infinite track loop the expansion pads and then cuts at an event boundary, so a note starting
  just before the cut extended 94 ticks past the music; the transport was reporting 313.78 s because of that
  cut edge (`player.cpp`).
* **Looping is enabled**: `has_loop = true`, loop range `20544..21696` (the song's ending section, which is
  where seven of its eight tracks loop forever and where the tempo settles).
* **A loop was being played TWICE.** The FF5 walker unrolls counted loops into the model, and the converter
  ALSO wrote each one as `0xC8 … 0xC9 <count>`; the Player then repeated the unrolled body again. The model's
  last tick was 21,696 (right) while the Player's expanded timeline reached 28,990 (417 s). A counted bracket's
  `0xC9` operand is now written as **1** — the model already contains the passes, so the bracket is an
  annotation and not a repeat. `track.loops` is still set (the decoder now flags a count-1 loop too), so loop
  detection and the editor's regions behave.

---

## 5. The audit: every FF5 command Silent Beyond executes, and where it goes

The song's decoded source census (walks from the true starts):

```
D2 x14 volume   D3 x9 fade    D4 x6 pan      D6 x88 slides   D7 x2 vibrato
E2 x2 echo-on   E4 x33 octave E5 x135 up     E6 x189 down    EA x2 program
EB x4 attack    EE x2 decay   F0 x30 loop    F1 x123 loop-end FA x6 goto
F2 x1 end       F3 x14 tempo  F9 x1 break
```

Conversion, per command family (the converter's own tally, and `tests/ff5_convert.cpp`'s checks):

| source | destination | audit note |
|---|---|---|
| `$D2`/`$D3` | `0xA8` Expression / `0xA9` ExpressionFade | `$D3` with length 0 degenerates to `$D2` in the driver and is converted as an immediate |
| `$D4` | `0xAA` Pan | through the driver's 0..255 → FF7 pan law |
| `$D6` | `0xCC` slur span, or `0xA4` glide | §2; 88 source events → 116 walk executions → 36 spans + 4 long glides |
| `$D7` | `0xB4`/`0xB5` vibrato | rate and depth CONVERTED (docs/57 §5, docs/58); the corpus's standard depth 195 lands at 7.2 cents vs the cartridge's 3.7-6.8 |
| `$E2` | `0xC2` ReverbOn | per-track echo send, FF4's model |
| `$E4`/`$E5`/`$E6` | `0xA5` Octave | the init block's `E4` is why four "percussion" tracks were never percussion (§1.4) |
| `$EA` | `0xA1` ProgramChange + the slot's own envelope | the song's only `$EA`s are the two init blocks; without the true starts the replace-bank path played `sfx1` |
| `$EB`/`$EE` | `0xAD`/`0xB0`/`0xB1` ADSR | converted nibbles, not copied (docs/46) |
| `$F0`/`$F1` | `0xC8`/`0xC9`, counted → operand 1 | §4; an infinite loop stays `0xCA` |
| `$F3` | `0xE8` tempo | 14 events; the tick-0 one is the prologue's head tempo, the ramp-downs at 3648.. and 17760.. reach the map |
| `$FA`/`$F9` | the driver's own loop/jump structure | resolved against `dp $06/$07`; the Silent Beyond jumps are relative (`operand + $FE53`-style) |
| `$F2` (End) | `0xA0` End | — |

**Effects still NOT modelled, stated rather than hidden:** `$F4` tempo fades are emitted as `0xE9 TempoFade`
but the Player's tempo map reads only `0xE8`, so a fade's ramp is not applied (Silent Beyond happens to use
`$F3` steps, which ARE applied — see the tempo map); `$D8`/`$D9`/`$DB` (tremolo/pan LFO) are converted but the
song has none; and the loop-START heuristic (`player.cpp`'s max-over-tracks rule) picks 20,544, which is the
ending section rather than the earliest common loop point. Those are named here as the next round's items.

---

## 6. Verification

* `ctest --test-dir build-ui`: **88/88 passed**, including the FF5 decode/convert/bank/ROM/walkable gates,
  `vibrato_note_delay` and the FF6/FF7 suites.
* PSF export round trip: **every track's (tick, opcode, key) identity is 1:1** with the sequencer
  (`tools/ff5/diagnostics/ff5_export_1to1.py`), with the advisory durations reported separately.
* The Player's own voice trace on the exported PSF marks the slur retunes and shows the +2/+1/+2/+2 register
  cascade (§2.2); the editor's `akseq::edit::slurSpans` returns 116 spans.
* App status for `218 The Silent Beyond.spc`: `bpm 73.7867`, `total_seconds 312.429`, `has_loop true`,
  `loop 20544..21696`, eight tracks, model last tick 21,696.
* Digests re-pinned in `tests/ff5_decode.cpp` for Silent Beyond and "Ahead on our Way", with the old values and
  the reason recorded in the file. The track-START address pins did not move, which is what distinguishes a
  change in what the walk READ from one in where it went.

---

## 7. Reproduction

```powershell
# the app's own view (MCP): tempo, length, loop, per-track events
python scratch\sb_status.py
# full note-by-note comparison against the VGMTrans MIDI (paging every track)
python scratch\sb_compare_full.py
# the player's own note key-ons and slur retunes for the exported sequence
.\build-ui\ui\akseq-qt.exe --spc "FF5SNES\218 The Silent Beyond.spc" --export-psf scratch\sb.psf
.\build-ui\tools\psfinfo.exe --voice-trace scratch\sb.psf 224 240 3000
# the conversion's own invariants
.\build-ui\tests\ff5_convert.exe
# true starts and per-track stats, live vs recovered
.\scratch\ff5_song_probe.exe "FF5SNES\218 The Silent Beyond.spc"     # tools/ff5/diagnostics/ff5_song_probe.cpp
.\scratch\ff5_slur_spans.exe "FF5SNES\218 The Silent Beyond.spc"     # tools/ff5/diagnostics/ff5_slur_spans_probe.cpp
```

Build the two probes with the recipe in `tools/ff5/diagnostics/README.md` (§ "Building the C++ probes").
