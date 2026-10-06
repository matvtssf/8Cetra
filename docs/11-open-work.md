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

**Asked for directly, and it is primarily a PLAYBACK complaint**: *"a lot of songs aren't playing
correctly right now because certain notes are supposed to repeat play, but currently they don't and it
goes to the next session, so some music doesn't play correctly because the sequence goes out of sync."*
The suggestion for the UI is separated region blocks with a small **repeat indicator number** in the
corner showing how many times the block repeats.

### How far the diagnosis got, and where it stopped

Counted loops are **large and common**. `psfinfo --loops` over the FF7 set:

```
101 The Prelude        loop   3072 ..   6144 of  10049 ticks  (31%)
102a Opening           loop   2160 ..  20238 of  22081 ticks  (82%)
102b Bombing Mission   loop     32 ..  14286 of  16129 ticks  (88%)
103 Mako Reactor       loop    384 ..   2736 of   6529 ticks  (36%)
106 Barret's Theme     loop      0 ..   4032 of   5761 ticks  (70%)  [from the start]
```

The decoder already handles them: `Track::loops`, `Track::loopPoint` and `Track::loopEnd` are byte
offsets, mapped through the event list to ticks, and the player reads them to set the song loop. The
decoder carries a long comment about a past bug here, where the walk "stopped dead at the LoopUntil and
never decoded anything after it" — so the *material after* a `LoopUntil` is real music, not padding.

**Two things are now known and one is not:**

1. `0xC9 LoopUntil`'s operand reads as **+0x0** in every song sampled, so the common description of it
   as a repeat-count byte does not match what is in these files. It may be an until-condition rather
   than a count. **This is not settled.**
2. `101 The Prelude` contains **four** `0xC8 LoopStart` markers at tick 3072, while `--loops` reports a
   single range. So the census is summarising something more complex than one loop per song.
3. Therefore the likely defect — that the player treats a counted inline repeat as an infinite song
   loop, so the material after the loop is played once and then skipped — is **a hypothesis, not a
   finding**. It is consistent with the symptom and with the arithmetic (The Prelude decodes to 10049
   ticks ≈ 154 s, while its `length` tag says 4:19 = 259 s, so roughly one more loop's worth of music is
   missing), but it has not been demonstrated.

**Do not implement the UI half before the playback half.** Showing repeat counts that the player does
not honour would document a bug rather than fix one.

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
