# 163 — The double-render regression: the song played at 2× and clicked

**Round: 2026-11-08**, immediately after [docs/162](162-edit-continuity.md). The user, on the build that
carried the edit handover:

> "everything is playing faster and clicking now.."

This is my defect, introduced by the handover change and caught by the user, not by the checks. This
document records it because the way it slipped through is the useful part.

---

## 163.1 The cause: one render call too many

Editing `Playback::renderForDevice` to add the handover branch left the **normal** render block in place
twice:

```cpp
    if (renderTarget_.player != nullptr) {
      scheduleMetronome(renderTarget_.player->positionFrames(), frames);
      renderTarget_.player->render(interleaved, frames);
    }
    // ...the same block again...
    if (renderTarget_.player != nullptr) {
      scheduleMetronome(renderTarget_.player->positionFrames(), frames);
      renderTarget_.player->render(interleaved, frames);
    }
```

The device advances by *consuming* the buffer; the Player advances by *rendering* it. Two renders per
callback therefore advanced the song by 1024 frames for every 512-frame buffer the device played:

* the music ran at **2× speed** — "everything is playing faster";
* the buffer that reached the device was the Player's second render, i.e. audio from 512 frames further
  on than the previous buffer's end, so **every buffer join was a 512-frame jump** — at a 512-frame period
  that is a click about 86 times a second — "clicking".

The same defect explains the "discontinuity at every device buffer boundary" that docs/162 §162.3 had
misattributed to recording contamination; the captures were honest, the product was not.

## 163.2 Why every check passed on the broken build

The seam checks are **shape** checks: they compare the stream against itself (step sizes, dip ratios,
energy after vs before the edit). A uniformly double-speed stream is self-consistent — the waveform inside
each buffer is continuous, the seam at the edit is locally smooth, the note density scales with the tempo —
so all of them stayed green while the song played at 2×.

The check *printed* the Player's tick advance (`tick 2025 -> 2094`) but nothing **asserted** it. That is the
lesson: a measurement that is merely reported is not a check. The reported numbers even showed the doubling
(81 ticks in ~0.6 s where the fixture's 81.49 BPM predicts ~40), and it was not noticed until the user
heard it.

## 163.3 The fix and the assertion that would have caught it

* the duplicated block is removed (`renderForDevice` renders exactly once per callback);
* `--selftest-edit-audio` now has a **speed** check, before the edit, included in the verdict:

  ```
  edit audio: playback speed 1.01x of the song's tempo (23 ticks in 400 ms, 23 expected at 71.30 bpm)
              (PASS: the clock is the music's)
  ```

  It reads the Player's own tick cursor twice around a 400 ms wall-clock interval, converts the tempo in
  force (`bpmAtPlayhead`, AKAO's 48 ticks per beat) to the ticks that interval should contain, and fails
  outside 0.75–1.33×. It is absolute timing, which is exactly what the shape checks cannot see.

## 163.4 Measured

| build | playback speed | verdict |
|---|---|---|
| the shipped regression (duplicate render) | **2.03×** | FAIL |
| corrected build, FF7 fixtures (Anxious Heart / The Prelude / Flowers) | 1.01 / 1.00 / 1.02 | PASS |
| corrected build, native FF4 SPC / FF7→FF4 target / PS2 FF12 / FF9 | 0.96 / 1.00 / 0.98 / 1.03 | PASS |

Continuity and seam on the corrected build: Anxious Heart worst 40 ms = 0.37 of pre-edit level (PASS: the
held notes kept sounding), The Prelude 0.92, Flowers 0.82, native FF4 0.46, FF7→FF4 0.99, PS2 0.39; seam
steps all below the music's own; 0 stopped stream; 0-frame gap.

**Falsification:** with the duplicated call put back deliberately, the check prints
`playback speed 2.03x ... (FAIL: the stream is not running at the song's speed)`, then
`FAIL: editing cuts, clicks or drops the music`, and exits 1. Removing it again prints 1.00–1.02 and exits 0.

The dynamic-allocation fallback is *not* fixed by this round: on the FF9 fixture the crossfade fallback
measures 0.00 on the continuity metric — the held-pad drop-out docs/162 §162.6 named is real, and the
earlier 0.68 "PASS" for that row was an artefact of the 2× build. It stays a named remainder.

## 163.5 Correction to docs/162

docs/162 §162.3 said the buffer-boundary discontinuities in its captures were "recording contamination —
a stale second renderer". That was wrong: it was this duplicated render call, present in the build whose
numbers docs/162 quotes. The correction is recorded in place in that section, and the handover's own
behaviour claims stand — only the absolute window values in that table came from a 2× run, and the
corrected values are in §163.4 above.

## 163.6 Files changed

| File | What changed |
|---|---|
| `ui/playback.cpp` | the duplicated normal render block removed from `renderForDevice` |
| `ui/shell.cpp` | `--selftest-edit-audio` measures and asserts the playback speed (ticks vs wall time vs tempo) |
| `docs/162-edit-continuity.md` | the two fallback rows corrected and the misattribution replaced with a pointer to this document |
