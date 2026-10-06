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

Not started.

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

**Inline repeats are not unrolled.** If a `0xC8`/`0xC9` pair encloses a phrase that should play N times
before the music continues, this player does not do that — it loops the whole tail instead. The count is
`suspect: 0xC9's operand reads +0x0 in every song sampled`, which does not match its usual description
as a repeat-count byte. Until that is settled, **do not build the repeat-count UI**: showing counts the
player does not honour would document a bug rather than fix one.

## 11.3 Corrections made this round, recorded so they are not re-derived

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
