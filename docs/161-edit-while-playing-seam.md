# 161 — The edit seam: changing a note or an effect no longer cuts the song

**Round: 2026-11-08.** The user's report, verbatim:

> "can you explain when a note or an effect is changed the entire song clicks? can you fix that?"

This document is the explanation and the measured evidence for the fix. It changes no format and no
model: the edit, the undo record, the views and the exported bytes are exactly the ones that shipped
before. What changed is **how the audio follows an edit**.

---

## 161.1 The cause: every edit stopped the audio device

Every model edit funnels through one place, `MainWindow::applyModelChange` (`ui/shell.cpp`): the note
delete/insert/transpose/edit paths, every effect-rack node edit, the tempo, the meter, the reverb preset,
the velocity table and undo/redo all end there. That funnel did the only thing it could with a Player that
owns the song's rendered state:

```cpp
playback_.load(seq_, flattened_, 0.0, 0.0, &playError, bankOverride);   // rebuilds the Player
...
if (resumeTick > 0) playback_.seekToTick(resumeTick);
if (wasPlaying) playback_.play();
```

and `Playback::load` had to stop the device before it could replace that Player, because the render
callback reads the Player on another thread:

```cpp
std::unique_ptr<akseq::play::Player> retired = std::move(player_);
stopAudio();                              // joins the device thread — mid-waveform
playing_.store(false, std::memory_order_relaxed);
...                                       // new Player, new bank
startAudio();                             // new stream
```

So a note edit, while a song was playing, did all of this once:

1. **Cut the stream mid-waveform.** `stopAudio()` is an immediate stop, not a fade. The last thing the
   DAC was told is whatever sample was in the device buffer; the next thing it gets is nothing. A
   waveform that stops at a non-zero value is a step — the click.
2. **Left a hole while it worked.** The new Player has to be built (bank upload, cue list, unrolled
   timeline, per-note velocity): measured 19–31 ms on the FF7 fixture in this round. Nothing renders
   during that window.
3. **Restarted the music with no voices.** The new Player is fresh; `play()` seeks to the held tick, and
   the notes were re-established from the cue cursor. Every sounding note at the edit point is gone, so
   the mix does not resume where it was cut — it resumes with a new phrase starting.

The user's "the entire song clicks" is exactly this: the whole mix, not one note, is cut and restarted on
every edit. And it happened on every kind of edit, because the funnel is shared.

---

## 161.2 The fix: a seamless reload inside one device buffer

`Playback::load` now keeps the device running when there is something worth preserving — a Player exists,
the transport is playing, and a device is running. It:

1. resolves the bank first (the one failure path, so a failed load cannot half-replace a playing song);
2. builds the incoming Player **while the outgoing one keeps rendering** — that construction is on the UI
   thread, the audio thread is untouched;
3. publishes the incoming Player and waits for the render thread to take it over.

The device callback does the handover (`Playback::renderForDevice`): it renders the outgoing Player into
the device buffer, places the incoming Player at the same tick (it applies a seek request at the top of its
first render), renders it into a preallocated scratch slot, and blends the two across exactly that buffer:

```
out[i] = old[i] * (1 - t) + new[i] * t,   t: 0 → 1 across the buffer
```

That is click-free **by construction**: the first sample of the blend is 100 % the outgoing song, so it
joins the previous buffer's waveform exactly; the last is 100 % the incoming one, so it joins the next
buffer's waveform exactly. The pointer swap lands at the buffer boundary, and only then is the edit's load
allowed to return. The device stream is never stopped, so there is no gap to click on, and the transport
keeps its position.

Two secondary pieces make the funnel agree with the reload:

* **The funnel must not undo it.** `applyModelChange` reads `Playback::lastLoadSeamless()`: when the reload
  kept the song playing, the old `seekToTick` + `play()` are skipped, because seeking a Player that is
  already playing would re-cut the seam the blend just healed. When the reload could not be seamless
  (paused/stopped transport, no device), the old path runs unchanged.
* **The shell's state is re-pushed.** `Playback::load` resets reverb bypass/solo, so the funnel now
  re-pushes them beside the mixer and mute/solo — audit **UI-07**, fixed here because this is the funnel
  every edit passes through and an edit was silently turning reverb bypass off in the audio while the
  transport still showed it engaged.

A device that never comes back for a buffer (suspended, lost, or a period larger than the blend slot) falls
back to the pre-fix behaviour after a bounded 250 ms wait: stop, swap, restart. It costs a gap in that rare
case, and it cannot hang an edit or free a Player the render thread is still using.

Undo and redo reload through the same call, so they inherit the same continuity. They previously stopped
the transport's audio on every Ctrl+Z while the song was playing.

---

## 161.3 How it was measured — and why a flag check could not have

The defect exists only in the PCM, so the check that verifies the fix has to measure PCM. AGENTS.md §5's
rule is that a check must fail on the build without the change. A flag-reading check passes both ways here:
`isPlaying()` is true, the tick still advances, the views redraw.

`--selftest-edit-audio` (`MainWindow::editAudioSelfTest`) therefore **stands in for the audio device**: it
stops the real stream, runs its own device callback at a real period (512 frames ≈ 11.6 ms at 44.1 kHz),
keeps every buffer, and drives a real note delete through the shipped funnel (`deleteSelectedNote` →
`applyModelChange`) while the song is playing. It reports the seam the way a listener experiences it —
frames of stream that stopped, the loudest sample cut, the largest sample-to-sample step within **two
device periods of the seam** against the music's own baseline — and then re-runs one edit against the
machine's own backend, **muted**, because a check that plays the user's speakers while they are working is
a surprise, not a verification.

Two honesty rules the check follows, both learned by running it:

* **A note delete can be refused by the session even when it is legal in the model.** With a different
  OUTPUT driver the shell resolves the selection against the player's unrolled/baked timeline, and a
  model-event index is not one of its indices (measured for `--output-driver ff4`: `deleteSelectedNote` did
  nothing while the core removed the same event on a copy). The seam is a property of the *reload*, so the
  check then falls back to `applyModelChange` with nothing changed, and its report says which kind ran.
* **The seam window is two device periods, not the half second after the edit.** Scanning 0.5 s counted the
  music's own note attacks as seam steps — on the FF7→FF4 conversion, whose post-reload content is much
  louder, a 4.5× "seam" was simply the next note. Two periods cover the blend and the boundary, and nothing
  else.

`AKSEQ_EDIT_AUDIO_WAV=<path>` writes the check's own PCM to a stereo 16-bit WAV before any analysis, so the
seam can be listened to as well as counted. It exists because the numbers can be right while the sound is
wrong, and this round needed to tell a seam artifact apart from a conversion's own character (see §161.3's
cross-driver note).

The seam API (`Playback::debugAttachSimulatedDevice` / `debugSimRenderBegin` / `debugSimRenderEnd`) is
documented in `ui/playback.h`; it makes `stopAudio()` wait for a pass to leave exactly as the real backend
joins its thread, because the lifetime contract being tested is the same one.

### Measured, FF7 fixture `FF7PSF/101 The Prelude.minipsf`, 2026-11-08

| measurement | before the fix | after the fix |
|---|---|---|
| transport stopped the stream during a note edit | **1** | **0** |
| stream frames with nothing to play (check's device) | **512 frames = 11.6 ms** | **0 frames** |
| loudest sample cut by the stop | **2463 / 32767** | none (the stream never stopped) |
| seam step vs the music's own baseline step | **1792–2344 vs 422–503 (4.2–5.6×)** | **633 vs 422–503 (1.3–1.5×)** |
| music continued after the edit | peak 4871 | peak 4972 |
| edit latency on the UI thread | 19–22 ms | 26–33 ms (one device period of the blend is part of it now) |
| one edit through the machine's own WASAPI backend (muted) | stop count 1 | stop count 0, still playing after the edit, 19–27 ms |

The pre-fix numbers are from the same check run against the same build before the fix landed, and the
seam-step line is why that is not a one-off: a scheduler window can hide the stopped window from a check's
render loop (measured: one baseline run recorded no stall at all), but the splice still shows up as the
4.2–5.6× step — so the verdict fails on **either** signature, and on the stopped-stream counter
independently.

The fixed build was run three times on the fixture: 0 stops, 0-frame gap, seam 633 vs 422–503 every time.

### Falsification, on the final check

The final version of the check was run against a build with the seamless branch forced off
(`const bool seamless = false;`) and against the restored build. The forced-off build:

```
edit audio: during the edit the transport stopped the stream 1 time(s) and the check's device saw it 0 time(s)
edit audio: seam step=2344 vs the music's own baseline 422 (FAIL: a step this music never makes)
edit audio: FAIL: the reload stopped the audio device 1 time(s); a seamless edit must not
edit audio: FAIL: editing cuts and clicks
edit audio real device: …, stops during the edit=1, playing after=1 (FAIL: the shipped backend is not taking the seamless path)
edit audio self-test: FAIL                       (exit 1)
```

The restored build prints `edit audio self-test: PASS` (exit 0). This is AGENTS.md §5's question answered
directly: without the change the check fails, on two independent signals.

### The check across the drivers

Same check, same fixture family, other output paths — all PASS (0 stops, 0-frame gap, music continues):

| session | seam step vs the music's own baseline |
|---|---|
| FF7 native (the suite's fixture) | 633 vs 422–503 |
| FF7 → FF4 output target (converted/baked) | 2161 vs 632 (3.4×; the conversion's own steps are simply larger — under the 4× click law) |
| native FF4 SPC (`FF4SNES/01 The Prelude.spc`) | 821 vs 821 |
| PS2 FF12 (`FF12PSF/104 The Prelude.psf`) | 154 vs 164 |
| FF9 (`FF9PSF/101 The Place I'll Return to Someday.psf`) | 310 vs 310 |

The FF7→FF4 run is also where the muted real-device leg mattered to a human: the user was at the machine
and heard the *conversion* (a burst described as "a bunch of sawtooth samples") during the unmuted leg. The
WAV dump showed the same character in the offline PCM, i.e. it was the FF7→FF4 conversion's own sound and
not the seam — and it is why the real leg no longer plays anything out loud.

---

## 161.4 How to reproduce the measurement

```powershell
. .\tools\devshell.ps1
ninja -C build-ui
$env:QT_QPA_PLATFORM = "offscreen"
$env:QT_PLUGIN_PATH = "C:\Qt\6.12.0\win64_msvc2022_64\plugins"
.\build-ui\ui\akseq-qt.exe "FF7PSF\101 The Prelude.minipsf" --selftest-edit-audio
```

Expected (`edit audio self-test: PASS`):

```
edit audio: during the edit the transport stopped the stream 0 time(s) and the check's device saw it 0 time(s)
edit audio: seam step=633 vs the music's own baseline 422 (PASS: within the music's own steps)
edit audio: stream gap at the edit=0 frames (0.0 ms), loudest sample before it=0 (PASS: the stream never stopped)
edit audio real device: WASAPI 44100 Hz stereo 16-bit …, stops during the edit=0, playing after=1 (PASS: … muted)
```

To keep a copy of the measured audio (stereo 16-bit WAV, written before the verdict):

```powershell
$env:AKSEQ_EDIT_AUDIO_WAV = "scratch\edit-audio\seam.wav"
```

`tools/selftests_all.ps1` runs it with the other self-tests.

---

## 161.5 Files changed

| File | What changed |
|---|---|
| `ui/playback.h` | `lastLoadSeamless()`, the blend/swap state, the simulated-device seam, the stop/refusal counters |
| `ui/playback.cpp` | seamless branch in `load` (bank first, then replace), crossfade handover in `renderForDevice`, `stopAudio`/`startAudio`/`deviceRunning` honour the simulated device, `play()` re-states the render pointer |
| `ui/shell.h` / `ui/shell.cpp` | `applyModelChange` reads `lastLoadSeamless()` and skips seek/restart; re-pushes reverb bypass/solo (UI-07); new `editAudioSelfTest` |
| `ui/command_line.h` / `ui/command_line.cpp` / `ui/main.cpp` | `--selftest-edit-audio` |
| `tools/selftests_all.ps1` | the new flag's row, with the FF7 fixture |

---

## 161.6 Named remainder

* **An edit while PAUSED still stops the device.** The paused path has nothing worth crossing over except
  the ring-out tail (a pause/stop leaves 1.2 s of reverb decaying), and the seamless handshake currently
  handles only the playing branch of `renderForDevice`. An edit inside that window can therefore still cut
  the tail. The measured, reported defect is the playing case, which is fixed; this one is left named rather
  than guessed at.
* **One buffer, not a resampled splice.** The blend is one device period, and the incoming Player is placed
  by a tick seek, so the two layers can be up to one tick (a few ms at the fixture's tempo) apart while they
  are blended. That is inaudible as a click and deliberately not sample-aligned: deriving an exact frame
  offset between two Players would be a new audio law with its own tests, and the weights already make the
  seam continuous.
* **The blend slot is 16384 frames** (`Playback::kCrossfadeScratchFrames`, 341 ms at 48 kHz). A device period
  larger than that falls back to the stop/swap/restart path; no backend this engine asks for comes close.
