# 11. Open work — requested, in progress, and known incomplete

Nothing here is a claim that something works. This file exists so that a request made in conversation
cannot be lost between rounds, and so that a half-finished diagnosis is written down as half-finished.

---

## 11.1 Requested: modulation indicators on the track list, with a modal

**Asked for directly.** On the **track list view** (not the piano roll), each track needs indicators
showing where a vibrato or tremolo has been **turned on** and where it has been **turned off**. Clicking
one opens a **modal** showing:

- a **visual image of the modulator shape** in use, and
- the modulator's **stats, editable** (delay, rate, depth, shape).

What already exists to build on: `Sequence::reverbType`-style state is decoded per event, the
modulation opcodes are `0xB4`/`0xB5`/`0xB6`, `0xB8`/`0xB9`/`0xBA` and `0xBC`/`0xBD`/`0xBE`, and as of
round 68 the actual **shapes are carried in code** (`core/include/akseq/play/lfo_forms.h`, generated
from the driver's own tables). So the modal's picture can be drawn from `LfoForm::value()` directly
rather than from an illustration.

### Progress

| part | state |
|---|---|
| spans: where modulation is on, per track | **done** — `edit::modulationSpans`, validated against all 90 songs by `psfinfo --modulation` |
| badges on the arrangement rows | **done and seen on screen** — green for vibrato, grey notches for off |
| badge click | **done** — opens the modal |
| editable settings | **done** — `edit::setModulation` rewrites the operands in place |
| **the modal window** | **done and seen on screen** |

The modal is drawn as an **overlay in the main window**, not as a second `HWND`. It has to block the
arrangement pane's own clicks to be modal at all, and consuming them in the existing mouse handler is
both less code and harder to get wrong than a nested message loop. While it is open it owns the mouse
and the keyboard; Escape or the Close button dismisses it.

**The curve is the driver's own waveform, not an illustration of one.** `LfoForm::value()` reads the
table the FF7 driver ships, so what is plotted is what will be played — and the difference is visible.
Pressing `shape` + on a span using shape 6 redraws it as shape 7, and the picture goes from a sine that
**grows from small to full amplitude** to a **constant full sine**. That is exactly what the two forms
are, and it is visible rather than asserted.

Each setting has a decrement and an increment. A change goes through `setModulation` and then
`applyModelChange`, so it joins the undo stack and the badges follow it like every other edit. It is not
a length-changing edit: the operands are inline, so no byte moves and no shift is needed.

**Deliberately done in this order.** The editable half came before the window because writing a setting
back is the part that can be wrong in a way no window would reveal. `setModulation` returns false and
changes **nothing** when the span's event indices are missing or point at the wrong opcode, because
writing operands over whatever event happened to sit at an index would corrupt a stream that still
encodes and still plays — the worst kind of wrong.

Still open on this request: nothing. The badges, the click, the modal, the picture and the editing are
all in and seen working.

## 11.2 Requested: repeated regions shown as blocks with a repeat count

**Asked for directly.** The suggestion for the UI is separated region blocks with a small **repeat
indicator number** in the corner showing how many times the block repeats.

### The playback half is FIXED — the report was a truncation, not a missing repeat

The complaint was *"a lot of songs aren't playing correctly right now because certain notes are supposed
to repeat play, but currently they don't and it goes to the next session, so some music doesn't play
correctly because the sequence goes out of sync."*

**It was not a repeat that was missing. It was music being thrown away.** The player closed a song loop
at the tick of the `0xC9 LoopUntil`, and every looping track in the FF7 set carries music *past* that
point. `psfinfo --loops` now reports this directly:

```
before the fix
101 The Prelude      loop 3072 ..  6144 of 10049 ticks  (31%)  [13/13 loop, 13 past the loop end]
102a Opening         loop 2160 .. 20238 of 22081 ticks  (82%)  [16/16 loop,  7 past the loop end]
111 Fanfare          loop  432 ..  1008 of  2401 ticks  (24%)  [16/16 loop, 16 past the loop end]

songs                             : 90
with a counted loop               : 62
  spanning to the end             :  2
  DISCARDS music past the loop end: 60
```

**60 of the 62 songs with a counted loop were discarding music** — 39% of The Prelude, never played
more than once and then skipped on every repeat. That is what "goes out of sync" sounds like.

The decoder's own comment settled which reading was right: *"the code after the LoopUntil **IS the rest
of the music**"*. A file does not carry 39% unreachable content on purpose. The loop is now taken from
the repeat point **to the end of the sequence**, which is also the standard PSF model:

```
after the fix
101 The Prelude      loop 3072 .. 10049 of 10049 ticks  (69%)  [13/13 loop, 0 past the loop end]
102b Bombing Mission loop   32 .. 16129 of 16129 ticks (100%)  [16/16 loop, 0 past the loop end]

  spanning to the end             : 62
  DISCARDS music past the loop end:  0   (must be 0)
```

`tests/playback_window.cpp` now carries the invariant as a check, and `psfinfo --loops` prints the same
number with `(must be 0)` beside it so a regression is visible rather than inferred.

### What is still open here

**The `0xC9` count is SETTLED, and the answer is uncomfortable.** Measured across the whole set:

```
0xC9 LoopUntil events: 387
  operand 0x0: 387        every single one
```

The decoder reads `operand == 0 ? 256 : operand`, and the MML convention is that a repeat bracket with
**no number** means "loop forever". So `0` is not a count of zero and not a count of 256: it is **no
count given**, i.e. the body repeats indefinitely and the music after the `LoopUntil` is reached only
after the loop is abandoned.

**That means the tail is normally unreachable in the driver**, and this project's loop model is a
deliberate divergence from it:

| | first pass | then repeats |
|---|---|---|
| strict driver model | intro, body forever — the tail is never reached | body |
| **this project** | **the whole sequence, tail included** | body, from the `LoopStart` |

The divergence is deliberate and the reasoning is on the record: the user reported that *"some music
doesn't play correctly because the sequence goes out of sync"*, and the original code rewound at the
`LoopUntil` tick **on the first pass**, so everything after it was never heard at all. Playing the whole
sequence once and then looping from the `LoopStart` skips nothing. A strict driver model would skip the
tail by design.

**If a listener ever says a song has a section the game never plays, this is why, and this is where to
change it.** The alternative is to rewind at the `LoopUntil` tick on every pass including the first,
which is what the code did before round 69.

**Inline repeats are still not unrolled.** If a `0xC8`/`0xC9` pair encloses a phrase that should play N
times before the music continues, the player loops from the repeat point instead. With the count
measured as "no count given" everywhere, no FF7 song asks for a finite N — so this is not currently a
defect, but it would be for any game that does. **Do not build the repeat-count UI**: there is no count
to show.

## 11.3 A song that renders 200 times slower than the others — OPEN

`102a Opening ~ Bombing Mission` takes **11 seconds of CPU to render 20 seconds of audio**. Every other
song measured takes about **0.1 s** for the same work. Measured with `psfinfo --render` and a stopwatch:

```
   0.07 s   101 The Prelude
  10.97 s   102a Opening ~ Bombing Mission     <-- 150x the others
   0.06 s   102b Bombing Mission
   0.08 s   103 Mako Reactor
   0.07 s   104 Anxious Heart
   0.08 s   105 Tifa's Theme
   0.09 s   106 Barret's Theme
   0.07 s   107 Hurry!
```

**The audio is CORRECT — this is a speed defect, not a fidelity one.** But at 0.55x real time the song
would stutter during playback, so it matters.

**What was ruled out, each by measurement rather than by reading:**

| ruled out | how |
|---|---|
| **the reverb** | stubbing `SpuReverb::process()` to return immediately changed the time from 76.89 s to 78.52 s — i.e. not at all. The comparison that first implicated it was confounded: 102a has 16 tracks and the song it was compared against has fewer. |
| **the counted loop** | `loop wraps: 0` during a 20 s render, and 102a's loop end is at tick 22080 of a 342-second window, so it does not wrap that early. |
| **the filename** | copying the song to `plain.minipsf`, with no `~` anywhere, is equally slow (10.95 s). |
| **the event count** | `--coverage` reports 6805 events for 102a against 5042 for 102b, which is fast. Not an order of magnitude. |
| **the tempo map** | 102a has **one** tempo event. The most in the set is 15. |
| **render length** | 16 s and 20 s both take ~11 s, and 14 s takes 0.05 s. The cost is a single event between 14 and 16 seconds of audio, and it does not grow with the render. |

**What is known about the shape of it**: the cost is **fixed**, appears at a **specific point** in the
audio (~15 s), and does not scale with anything measured. That is the signature of one expensive
operation reaching a threshold, not of per-sample work.

**What would localise it**: printing wall-clock time at each second of rendered audio inside
`Player::render`, which would name the operation by naming the moment. Failing that, a sampling
profiler. **Done — see 11.3.1.**

### 11.3.1 Localised to one second of audio, and to two notes

`psfinfo --render` now prints the wall time for each second of audio, and the column is flat and then
spikes. The whole cost sits in a single slice:

```
  audio-pos   ticks     cues   notes      ms
   14.000s    1118.0     540     14      2.8
   15.000s    1197.9     571     16  11051.4     <-- 11 seconds, inside one second of audio
   16.000s    1277.7     605     20      3.5
```

Every other second is 1.5–4 ms. So this is **not** per-sample work and not a slow build-up: it is one
operation, once.

**The counters say what triggers it.** Across that slice the cue count rises by 31 — ordinary — while
the **note count rises by only 2**. Two notes cost 5.5 seconds each.

The `ticks` column puts the slice at ticks 1118–1197, and the events at tick 1152 are:

```
+0x63    op A9  ExpressionFade   tick 1152  length 192  target 34
+0x66    op 84  Tie              tick 1152  dur 190 d 192
+0x1844  op 21  Note             tick 1152  key 87  dur 190 d 192
+0x1966  op 18  Note             tick 1152  key 26  dur 46  d 48
```

**This measurement also rules out**, by evidence rather than by reading:

- **the constructor**, including `uploadPreviewBank` — it runs once at construction, and a 14-second
  render is fast. Whatever this is, it happens *during* the render.
- **ExpressionFade** — its cue builder clamps to at most 64 steps (`std::clamp(length, 1, 64)`), and the
  cue count over the slice rises by 31, which is consistent with that and nothing larger.
- **the tempo map** — one entry, so `frameOf` is not scanning.

**What is left** is the NoteOn path for one of those two notes: `key 87` for 190 ticks, or `key 26` for
46. The next step is a test that builds a sequence containing exactly one of them and times it, which
separates "this note" from "this song". That is small and has not been done.

**The timing column stays.** It turned a three-round dead end into a one-second answer and costs one
`std::chrono` call per second of audio.

## 11.4 Corrections made this round, recorded so they are not re-derived

- **The reverb diagnosis in `docs/08` §8.12.1 was wrong** and has been replaced. The comb taps are
  read-only by design and *are* loaded from the preset; the silence came from the **buffer wrap** and
  the **two-half L/R layout**, which psx-spx states explicitly. §8.12.1 now carries the correct model.
- **`0xB4`'s third operand is the modulator SHAPE, not the depth.** The depth is `0xB5`. This was
  established by the operand census (`0xB4` 1077 events against `0xB5` 1075, paired) and confirmed
  independently by vgmtrans' decoder and by the driver decompilation.
- **The vibrato depth rule is documented, not guessed**: bit 7 of the depth byte selects the range
  (±50 cents or ±700 cents) and the low seven bits scale within it. This project previously read it as
  sixteenths of a semitone, which made it about **sixteen times too deep**.
- **`0xDD`/`0xDE` are contested**: akao2mml's FF7 section calls them **LFO effective time**; vgmtrans
  calls them **depth fade**. Unresolved, and recorded as unresolved.
