# Sound effects are one-shot in every driver (2026-11-17)

**The user:** *"make sound effects not loop for the lufia drivers. Actually come to think of it, it would be best
if they don't loop in any drivers."*

## The gap

The **open** path already had `applySoundEffectPlaybackPolicy()` (`setLooping(false)` +
`setFollowSongLoops(false)`) for NES, N64 and SNES effects. Two paths escaped it:

1. **The Song List Effects tab preview.** `previewPlaySong` builds its own sandbox Player or native engine for
   every branch, each with `loop = true`, and returns straight out of the dispatch — the policy that runs after
   opening a document never saw the preview. That is the loop the user heard while auditioning a Lufia effect.
2. **Disc-image effects.** `openIsoSong` (FF7 and SNTp rows) never applied the policy.

## Fix

* `previewPlaySong` is now a wrapper around `previewPlaySongImpl`: after ANY branch, if the pane's active kind
  is `SoundEffect`, it applies the one-shot policy. The preview's own player/engine is live by then, so the
  switches reach it (the engine wraps only while `sdspLoopRequested_` is on and the Player only while
  `loopEnabled_` is).
* `openIsoSong` is a wrapper around `openIsoSongImpl` and applies the same policy for a `SoundEffect` row.

No decoder, bank or engine change: an effect's loop marks stay visible in the Markers tab; playback simply never
wraps at them. Compile-checked through the `gate_song_info` target (it builds the real shell); no behavioural
test was run at the user's request (peak hours).

**Files:** `ui/shell.cpp`, `ui/shell.h`, this document.
