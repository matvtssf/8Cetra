# 24 — The `0xF4` overlay voice: what is done, what is verified, and what is still broken

**Status: THE LAYERS FIRE, AND THEY FIRE ON THE WRONG CHANNELS.**

Anxious Heart now sounds ten voices, and the strip lights all ten - `--selftest-transport` reports
`spuChannels lit=10/24 mask=0x0F801F`, which is voices 0-4 (the five string primaries) plus 15-19 (the
five layers). Verified in the application.

**But 15-19 is the wrong place.** The user, who has the emulator: *"the channels that should be firing
are directly after the first 5 channels"* - i.e. **5-9**. The count is right and the positions are wrong,
and that is a structural fault, not a constant to tune. See section 3.

> Superseded text, kept because it was the state for several rounds: this file opened with "IMPLEMENTED,
> AND NOT WORKING IN THE APPLICATION", which was true until the cue-ordering bug in section 3.1 was
> found and fixed.

Written 2026-10-09. Read `docs/21` for the reverse engineering and `docs/22` item 2.1 / section 3.4 for
where this sits in the checklist.

---

## 1. The user's requirement, as they stated it

> "I basically want the sequencer to show how it's sequenced (ie: 5 string channels plays 5 notes), but
> I do want all 10 channels to play the notes with the crossfade effect like it would on playstation..
> and of course we would have an indicator in the sequencer that displays the notes are being duplicated
> on 2 different channels with 2 different samples"

So three separate things, deliberately different:

| layer | must show |
| --- | --- |
| the sequence model (editor, piano roll, track list) | **5** — faithful to the bytes, no phantom tracks |
| the player | **10 voices** — art 84 primary + art 83 secondary, crossfaded by `0xF6`/`0xF7` |
| the SPU strip | **10 lit of 24** — falls out for free, because it reads voices rather than tracks |

The user also confirmed the symptom directly, twice, from the application: *"I can definitely confirm
that anxious heart is not firing the extra channels yet"*.

---

## 2. What is implemented and verified by RUNNING

`tests/overlay_voice.cpp` — **13 checks, 0 failures**, in both `build-voice` and `build-ui`.

- `0xF4` opens exactly one layer per track; `0xF5` releases it; a song with no `0xF4` opens none, so
  the other 89 songs in the collection are untouched.
- The layer takes the lowest voice free in BOTH maps, preferring `voiceOfTrack_[t] + 1` so the pair is
  consecutive when it can be (which matters for the PMON pairing later).
- The 24-voice budget is real and a refusal is COUNTED: 15 tracks asking for 15 layers get 9 and are
  refused 6, because 15 primaries leave 9 voices. `overlayVoicesRefused()` is non-zero rather than the
  song going quietly silent.
- The cue kinds are **INSERTED** before `NoteOff`/`NoteOn` in `CueKind`, not appended. This is
  load-bearing and was checked against the source: `stable_sort` keys on `(frame, track, kind)` using
  enum order (`player.cpp`), and Anxious Heart sends `F4 84 83` at tick 0 on the same tick as its first
  chord. Appended, the opening chord would have come out single-layered.
- `resetToFrame` replays the overlay cues, so a seek into the song does not drop the layer. `/we4062`
  makes an unhandled enumerator an error, which is how this was caught.
- `CueKind` is switched on **nowhere outside `player.cpp`**, so the enum insertion cannot break another
  translation unit.

### Two real defects were found by running, not by reading

1. **`overlayLayersOpen()` counted reserved voices instead of open layers.** A voice is deliberately
   KEPT ALLOCATED across an `0xF5`/`0xF4` pair so a re-arm lands on the same channel instead of
   hopping - so reserved and sounding are different states, and the accessor answered the wrong one.
   Fixed in commit `f14a533`.
2. **The layer was keyed only when a bank was loaded.** With no bank it was ALLOCATED but never KEYED:
   `overlayLayersOpen()` said 1 while no extra channel lit. Fixed in `4d76d66` by keying on the preview
   path too (`tests/overlay_voice.cpp` section [6] read 3 channels before and 4 after).

**NEITHER OF THESE IS THE USER'S BUG** - see section 3.

---

## 3. THE OPEN FAULT: the layers fire on the WRONG CHANNELS

### 3.1 THE FAULT - 15-19 where 5-9 is correct

The user has the emulator and says the five overlay voices belong **directly after the first five
channels** - voices **5-9** - not 15-19. The mask proves the count; the emulator proves the placement.

**This is structural, not a constant.** `voiceOfTrack_[i] = i` is the STATIC identity mapping the player
has always used, and this work kept it and only added a pool for the layers. So at construction all
fifteen tracks reserve voices 0-14 in advance and the first free voice is 15.

The hardware reserves nothing in advance. At tick 0 only the five string tracks are keying, so their
primaries take 0-4 and their five overlay voices take the NEXT free voices - 5-9 - with tracks 6-15
picking up 10-19 when they eventually sound. **On-demand allocation is the only thing that produces the
right numbers**, which is what `docs/22` section 3.4.2 meant by "the genuinely invasive part".

**Why it matters beyond cosmetics:** the SPU pairs voice N with N+1 for PMON. An allocator that scatters
layers to the end of the voice space breaks PitchMod later even while the meter looks right.

**What it takes.** A voice must be taken when a NOTE first keys, not when a track is constructed - and
allocating at the Program cue is NOT equivalent, because all fifteen tracks carry a tick-0 program, so
that would reserve 0-14 exactly as the static table does. It follows that `Program`, `Volume` and `Pan`
cues must stop requiring a bound voice and become pure per-track state, with only `NoteOn` allocating.
`apply()` currently binds `voice` at the top and writes through it for those cues, so this is a real
restructure of the cue path - which is why it was NOT attempted in the round that ran out of context.

### 3.2 RESOLVED - the cue-ordering bug that stopped the layers firing at all

`OverlayOn` was ordered BEFORE `OverlayOff` in `CueKind`. Anxious Heart sends `F5` then `F4 84 83` **on
the same tick**, both landing on frame 0, and the cue sort is by `(frame, track, kind)` using enum
order - so the layer was armed and instantly disarmed, five voices sounded, and `overlayLayersOpen()`
still said 1.

It is the identical trap the enum already documents for notes: `NoteOff` sits before `NoteOn` so a
coincident pair does not start and immediately stop a note. The synthetic tests missed it because they
put the off at tick 24, which the song never does. `docs/21` had the event stream all along.

### 3.3 Superseded: the bank-path note, kept because it was believed for several rounds

The section below argued the fault was in the bank path and that the layer was never keyed. Both were
wrong once the ordering bug was fixed. It is kept only so the reasoning is not re-walked.

## 3b. THE (SUPERSEDED) BANK-PATH ARGUMENT

### The evidence, from the application itself

```
build-ui\ui\akseq-qt.exe "FF7PSF\104 Anxious Heart.minipsf" --selftest-transport --exit-after 9000
```

prints, mid-playback:

```
spuChannels      lit=5/24 mask=0x00001F
bank="FF7 sample bank"
```

`0x00001F` is voices **0-4** - the five string tracks' primaries and nothing else. The overlay layers
would land on voices **15-19**, and they are dark. A correct result is **`lit=10/24 mask=0x000F801F`**.

That single line is the acceptance test for this feature. It needs no synthetic bank, no screenshot, and
no listening - see section 5.

### What the mask rules OUT

The mask comes from `Voice::audible()`, which is `envelope.level != 0` - it does NOT consult gain. So:

- **Not a volume/balance fault.** A layer keyed with `secondaryGain == 0` would still light its cell.
- **Not an envelope fault.** A keyed voice with a bad ADSR still reaches `level != 0` on attack.

**The layer is simply never keyed.** Three candidates remain, all in the bank path:

1. `overlayOnOfTrack_[track]` is false - the `OverlayOn` cue is not applied for the real song.
2. `layered` is false on some other conjunct.
3. `secondaryArt < bank_->articulationCount()` fails, so the inner block never runs.

### The one-line discriminator, and why it is NOT done yet

`ui/shell.cpp` already prints `spuChannels lit=... mask=...`. Adding `overlays=<overlayLayersOpen()>`
to that same line separates 1-2 from 3 immediately:

- `overlays=5` -> the allocator worked, so the key-on block is at fault (candidate 3)
- `overlays=0` -> the `OverlayOn` cue never applied (candidates 1-2)

**It was deliberately NOT made this round**: `ui/shell.cpp` is another round's file with uncommitted
work in it, and writing into it mid-flight is exactly how an earlier `git stash` swept this work away.
Do it in a coordinated window, or reach the same number from the `--selftest-transport` C++ path.

---

## 4. Decisions the work made, which were open in `docs/22`

### O-4 - permanent per track, or allocated per note? -> **PERMANENT PER TRACK WHILE `0xF4` IS IN FORCE**

Of the two readings `docs/22` left open, this is the one the event stream supports: Anxious Heart sends
`0xF5` then `0xF4` ONCE, at tick 0, and never revisits it. A per-note policy would sound identical for
the only song that uses the feature, while putting an allocation decision in front of every note-on in
the collection.

**The voice is released but NOT freed on `0xF5`**, so a re-arm lands on the same channel rather than
hopping - which the 24-cell strip would otherwise show as a channel moving for no musical reason.

### O-3 - is the secondary scaled by the track's own `0xA3`/`0xA8`? -> **YES**, then by the balance

`overlayGains()` in `player.cpp` composes them: the track's gain is the PAIR's total, and the `0xF6`
balance splits it. One implementation, called by both the note-on path and the balance path, because
this file has been bitten before by the same gain arithmetic existing in two places.

### The one inferred quantity: the balance divisor is 127, not 256

VGMTrans gives `primary_percent = (127 - balance) * 100 / 256` and the same for the secondary. Its
RATIO is used; its DIVISOR is not. `127 - balance` and `balance` already sum to 127, so dividing by 127
makes the two layers sum to the track's own gain - while dividing by 256 makes them sum to 49.6% of it,
which would HALVE Anxious Heart's string section the moment the feature switched on. The 256 is a
percentage conversion inside a MIDI exporter, not a statement about an SPU volume register.

**This is the only inferred quantity in the feature and it is one constant to change** if the literal
VGMTrans reading sounds right by ear. Flagged to the user as such.

### Still open and NOT decided

- **Whether the LFO reaches the overlay voice.** `applyModulation` is per TRACK and the track owns one
  modulation state, so vibrato/tremolo currently drive the primary only. The hardware would bend both.
  Nothing in `docs/21` or `docs/22` settles it - recorded as a gap rather than guessed.

---

## 5. What the next round should do, in order

1. **Make `mask` read `0x000F801F`.** Run the probe in section 3, add the `overlays=` discriminator
   (coordinated, because of `ui/shell.cpp`), and fix whichever of the three candidates it names.
2. **Then verify the real thing**: `--selftest-transport` reading `0x000F801F` while Anxious Heart
   plays. That is the acceptance test. A screenshot is still wanted, but the mask is the hard evidence.
3. **Then the indicator** (requirement 4, not started): a track whose notes are duplicated onto a
   second channel with a different sample. `docs/21` section 6.3 and `docs/22` section 3.3 already
   decided its home - the paired sample in the instrument view, the per-track on/off in the effect rack
   row, the balance read from the events. It should describe the SEQUENCE fact and only claim live
   duplication once the voices actually exist.
4. `build-voice` still exists beside `build-ui` and **must be deleted** before this is reported done -
   AGENTS.md section 5 wants one build tree and one `akseq-qt.exe`.
5. The other round's `core/src/midi/midi_io.cpp:266` carries an unused-local warning (`C4189`). Not
   ours, but it is the only thing between this tree and a zero-warning build.

---

## 6. Commits, so nothing here needs re-deriving

| commit | |
| --- | --- |
| `48d1393` | the `0xF4` overlay voice, and the correction to `driver.h`'s now-false "one track to one voice" |
| `12c474b` | allocation + 24-voice budget test |
| `f14a533` | `overlayLayersOpen` counted reserved voices, not open layers |
| `f4cf2f9` | the sounding-test attempt, and why a synthetic bank cannot support it |
| `4d76d66` | key the layer on the preview path, not only with a bank |
