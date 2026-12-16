# 240 — The held audition note must not end on its own

**Round 2026-12-15.** The owner's report:

> "when someone is pushing and holding the keyboard to preview a sample, instrument, or note in the piano
> roll, if the user holds the button down for a while the note stops..then when it's let go, it rings out.
> the note should be playing indefinitely"

## 240.1 Cause

The audition slot in `ui/playback.cpp` was a fixed pre-rendered buffer of **1.5 seconds** (`audioRate * 3 / 2`).
The one-note source used an 800-tick note (over 8 s at the audition tempo), but the slot ended after 1.5 s and
`mixAuditionPcm` deactivated the slot at the end of the buffer. A key held past that point stopped sounding;
the later key-up either found an already-ended slot or applied the release from the end of the buffer — the
reported "stops, then rings out when let go". The key-off re-render also allocated only `kMaxAuditionFrames`
(8 s at 96 kHz) from frame 0, so a hold longer than that could never reach its release point.

## 240.2 Fix

`ui/playback.{h,cpp}`:

* The source note now lasts `kAuditionHoldTicks` (480000 ticks, about 83 minutes at 120 BPM), with its End
  event at the same tick. The note is ended by key-up, not by the score.
* The initial slot is 3 seconds (was 1.5 s). `Playback::maintainAuditionHold()` is called from the existing
  8 ms UI poll (before its "no song loaded" early return, because a sample/instrument audition works with no
  song). When the slot is within 2 seconds of its end and the key is still down, it renders **8 more seconds**
  of the same source on an async worker.
* A pure `AuditionRenderFn` carries the engine (Player or N64 renderer) and its options for the key-on, hold
  extension and key-off renders, so all three use the same material/settings.
* The device thread adopts the extended buffer when ready; the prefix is deterministic, so the live cursor
  keeps its place. `auditionReleaseStarted_` stops an in-flight extension from overwriting a key-off buffer.
* The reverb key-off render now renders `pos + 8 s` frames instead of a fixed 8 s from frame 0, so a long hold
  still reaches its release/ring-out.

`ui/shell.cpp`: the play/transport poll calls `maintainAuditionHold()`. `auditionSelfTest` gained a held-note
check: it advances past the initial slot, lets the extension render, requires the slot still active after 6 s
and requires audio in the extended buffer at 4–5 s (using a looped, sustained articulation when the bank has
one; a one-shot sample is allowed to finish naturally).

## 240.3 Verification

* `--spc FF5SNES/101 Ahead on our Way.spc --selftest-ui`: **extension render adopted in 302 ms**, PASS for
  "extends past the initial slot (485100 frames at 44100 Hz)", PASS "still active after 6 s of key-down",
  PASS "extended buffer carries audio at 4–5 s (sample 3, energy 235996398)".
* `--n64-rom conkerN64/...z64 --n64-song 66 --selftest-ui`: extension adopted in **101 ms**, all three hold
  checks PASS (sample 20, energy 24439623), exercising the N64-native render path.
* The existing audition key-off checks still pass on both paths (the stop launches the off-thread release
  render and its tail is adopted).
* The unrelated UI selftest failures in those fixture runs (`effect rack node move`, `adsr knob write`,
  `real group drag`, etc.) predate this change and are not in the audition snapshot.

## 240.4 Note on the shared checkout

The claim `gemini-neon:lead` (`n64-vu-pool-priority`) overlaps `ui/playback.h/.cpp` and `ui/shell.cpp` and its
`conker_import` edits were in the same working tree during this round. This fix touches only the audition
paths described above; its diff does not stage the other claim's files.
