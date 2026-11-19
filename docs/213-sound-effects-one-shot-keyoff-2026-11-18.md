# Sound effects are one-shot: the end is a key-off, not just "no loop" (2026-11-18)

**The user (after the 2026-11-17 preview/policy fix):** *"you said sound effects were oneshot but when I play
lufia sound effects it loops. I would like all sound effects to be one shot."*

## Why the previous fix was not enough

`applySoundEffectPlaybackPolicy` turned off both loop switches (`setLooping(false)`,
`setFollowSongLoops(false)`), and the Lufia effects carry **no loop marks**: a probe of all 37 Lufia 1 and 143
Lufia 2 effect images decodes `loop=[-1,-1]` and each used track ends with `end_track`. The sequence really does
stop at its last tick.

But an effect's instrument is usually a **looped BRR sample** (sustained cymbal/ambience). With no loop to wrap,
the sequence ends and the voice keeps sounding *for ever*, because the engine's "finished" test required
`soundingVoiceCount() == 0`. Measured on the open path (`--rom Lufia1.sfc --snes-sfx 0 --play`):

```
playing=1 tick=14/14  1.20s/0.11s   (and again at 3.20s)
```

That is the loop the user heard: one 0.11 s effect followed by an endless sustain of its looped sample.

## Fix

`Playback::setSoundEffectOneShot(true)` (set by `applySoundEffectPlaybackPolicy`, cleared by every `load`):

* the **engine path** (`renderSdspBlock`) keys every voice off (`releaseAll`) once the plan's end frame is
  reached, then finishes when the release tail ends, exactly as a stop does;
* the **sandbox preview** (Song List Effects tab, which renders through its own `Renderer`) does the same at its
  loop-end/length, so an effect auditioned from the list also plays once.

## Verification

`gate_song_info` gained section `[S]`: it opens Lufia 1 effect 0 through the shipping path, plays past its end
and reads the transport.

```
S sfx one-shot: sfx-oneshot: length=14 finished=1 tick=14
gate_song_info: PASS (150 checks)
```

On the old code the same measurement is `finished=0` (the `playing=1 tick=14/14` above). No music path change:
the one-shot flag is cleared by every load, and the gate's music sections still pass.

## Follow-up (same day): the Song List **modal** preview still looped

The user: *"are you sure? because I am still hearing looping sound effects when I preview sound effects in the
song list modal."* Three gaps remained, all in the preview path:

1. **The wrapper read the wrong tab.** `previewPlaySong` decided "is this an effect?" from
   `songListPane_->activeKind()` — the MAIN window's tab, which stays Music while the modal's Effects tab is
   being auditioned. It now reads `selectedCatalogSong()`, which asks `activeSongListDialog_` first, so the
   policy runs for a modal row.
2. **A preview with no loop marks skipped the key-off.** The sandbox branch was guarded by
   `sandboxRendererLoopEndTick_ >= 0`; a Lufia effect's plan has no loop (`HubLoop` start/end -1), so the exact
   case the user heard never reached `releaseAll`. It now falls back to the renderer's own length.
3. **The sandbox Player never got the loop switch.** `setLooping`/`setFollowSongLoops` forwarded only to the
   session `player_`, not to `sandboxPlayer_` (the Player fallback preview). Both now forward under the sandbox
   mutex.

`gate_song_info` still passes 150/150, including `[S]` (`finished=1 tick=14`). The modal preview itself cannot be
driven headlessly in the gate (the dialog runs modally), so the remaining evidence for this follow-up is the
three call-site facts above; if it still loops, the next measurement is the sandbox renderer's own end tick.

**Files:** `ui/playback.cpp`, `ui/playback.h`, `ui/shell.cpp`, `ui/shell.h`, `tests/gate_song_info.cpp`, this
document.
