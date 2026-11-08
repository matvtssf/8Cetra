# 162 — The edit handover: an edit keeps the held notes sounding

**Round: 2026-11-08.** Follow-up to [docs/161](161-edit-while-playing-seam.md). The user, after
installing the click fix:

> "ok so there's no audio clicking but the entire playback stream goes silent until the next notes play.
> Even when I'm changing notes... That needs to not happen it needs to stay playing"

Docs/161 removed the click by never stopping the device and crossfading the incoming Player in. It did not
remove the *silence*: a rebuilt Player is silent by construction, so every note that was HELD at the edit
stopped there and stayed stopped until the next note-on. This round carries the outgoing Player's live
render state across the reload instead.

---

## 162.1 The cause, measured

`Player::applySeek` — which the incoming Player runs before it can render — does exactly what a seek must:
it silences every voice, replays the state cues before the target frame (`resetToFrame`), and places the
cue cursor. The notes are *scheduled* from that frame; nothing is *sounding*. Docs/161's crossfade then
blends the outgoing Player's last buffer into that silence: the click is gone, the level goes with it.

The check from docs/161 gained a continuity metric, and it reproduces the report exactly on a
sustained-strings song (`FF7PSF/104 Anxious Heart.minipsf`, edit at frame 15872):

| | pre-fix (docs/161 build) |
|---|---|
| RMS in the half second before the edit | **625** |
| worst 40 ms window in the 300 ms after the edit | **0** (silence until the next chord) |

A long-window average masks it, which is why the metric is the WORST short window: measured on the same
build, a 500 ms average read 1.4× because the next chord arrived inside the window. Dense material masks
it too — the harp arpeggio of `101 The Prelude` reads 0.70 — so the suite's fixture is now the sustained
song, not the arpeggio.

---

## 162.2 The fix: the incoming Player takes over the outgoing one's sounding state

The seam is no longer a blend. In the same device callback that would have crossfaded, an EDIT of the
playing song now hands the outgoing Player's live state to the incoming one and renders the incoming one
from it, so the stream continues **sample-for-sample**:

| state | how it moves | why |
|---|---|---|
| chip voices, sample RAM, output stage, noise | `std::swap` of the whole `ChipState` | this is what "sounding" means: sample position, pitch counter, envelope, loop state, reverb send. The RAM swap is O(1) because it swaps a `std::vector`, and it keeps the voices pointing at the same sample bytes |
| reverb tail (PS1) / echo tail (S-DSP) | `SpuReverb::adoptTailFrom` / `SnesEcho::adoptTailFrom`: swap the delay buffers, copy the fractional step/phase state, KEEP this Player's preset | an empty reverb at the handover is a step in the wet part of the mix. Keeping the incoming preset is deliberate: an edited reverb setting is heard at once and the old tail rings out through it |
| modulation phases (vibrato, tremolo, pitch slides, pan LFO), sustain pedal | swap | positional in absolute frames, so the outgoing trajectory is the correct continuation |
| elapsed clock, loop count, last keyed note | copy | an edit is not a restart |

The incoming Player is primed at the **exact frame** the outgoing one reached
(`Player::primeAtFrame(frame)`), not at the nearest tick, so the schedule and the waveform agree on where
the handover is. `Player::handoverSoundingStateFrom(donor, frame)` does the priming and the transfer; every
large member is swapped rather than copied, so the call is allocation-free on the device thread.

The device is still never stopped, the transport still keeps its position, and the edit still costs one
Player build on the UI thread (13–29 ms measured). Because the handover replaces the blend, the seam step
is now *below* the music's own step statistics (689 against 3028 on Anxious Heart; 3093 against 6397 on The
Prelude) — there is no crossfade window left in the edit path.

### When the handover refuses, the crossfade stays

`handoverSoundingStateFrom` returns false, and the callback falls back to docs/161's crossfade, when the
two Players are not the same performance layout:

* **dynamic-allocation sessions (FF8 / FF9)** — their voice→track assignment is allocator state, not a fixed
  map, so carrying voices without the allocator's grants would key the wrong note off;
* **polyphonic sessions (FFX)** — one source note is several voices;
* a different track count, reverb architecture, or echo presence — a different song rather than an edit;
* **every load that is not a model edit** (a driver change, an output-target change, a different song, a
  sample-bank replacement) passes `carrySoundingState = false`, so the new performance starts from its own
  state. A crossfade is still click-free; it is only held-note continuity that needs the handover.

---

## 162.3 Measured after the fix

Same check, same fixture family, `build-ui\ui\akseq-qt.exe`, 2026-11-08:

| session | worst 40 ms after the seam / pre-edit level | verdict |
|---|---|---|
| Anxious Heart (FF7), sustained strings | **242 / 625 = 0.39** | PASS: the held notes kept sounding |
| The Prelude (FF7), harp arpeggio | 1775 / 1657 = 1.07 | PASS |
| Flowers Blooming in the Church (FF7) | 704 / 1074 = 0.66 | PASS |
| native FF4 SPC (`FF4SNES/01 The Prelude.spc`) | 0.80 | PASS |
| FF7 → FF4 output target (baked) | 1.22 | PASS |
| PS2 FF12 | 1.72 | PASS |
| FF9 (dynamic allocation → crossfade fallback) | **0.00** | **FAIL** — the crossfade fallback really does drop the held pad; see §162.6 (this row read 0.68 when this table was first written, and docs/163 explains why: the build then had a duplicated render call that ran the song at 2x speed and distorted every window metric) |
| Anxious Heart on an ff9 target (crossfade fallback) | 0.00 | FAIL (same fallback; same correction as the row above) |

All runs also report 0 stops of the stream, a 0-frame gap, and a seam step within the music's own steps.

### Falsification, on the final check

With the handover forced off (`const bool mayCarry = false;`) and the same fixture:

```
edit audio: worst 40 ms after the seam rms=0 (0.00 of the 625 before the edit; edit at frame 15872)
              (FAIL: the music dropped out at the edit)
edit audio: FAIL: editing cuts, clicks or drops the music
edit audio self-test: FAIL                      (exit 1)
```

Restored, the same run prints `worst 40 ms ... 0.39 ... (PASS: the held notes kept sounding)` and exits 0.
This is AGENTS.md §5's question answered for the new defect: without the change the check fails, at the
moment the user described.

**CORRECTION (same day, docs/163).** The discontinuity at every device buffer boundary that this section
originally blamed on "recording contamination" was the PRODUCT: the handover build rendered every buffer
twice, so the song ran at 2x speed and each buffer started 512 frames ahead. Docs/163 records the defect,
its root cause (a duplicated render call in `renderForDevice`), why the seam metrics above did not catch it,
and the new speed assertion that does. The measurements in this section were taken on that 2x build; the
handover behaviour they describe is still correct, but the absolute window values are from a double-speed
run — the corrected build reads 0.37–0.92 on the same fixtures (docs/163 §163.4).

---

## 162.4 How to reproduce

```powershell
. .\tools\devshell.ps1
ninja -C build-ui
$env:QT_QPA_PLATFORM = "offscreen"
$env:QT_PLUGIN_PATH = "C:\Qt\6.12.0\win64_msvc2022_64\plugins"
$env:AKSEQ_EDIT_AUDIO_WAV = "scratch\edit-audio\anxious-heart.wav"   # optional PCM capture
.\build-ui\ui\akseq-qt.exe "FF7PSF\104 Anxious Heart.minipsf" --selftest-edit-audio
```

Expected: `worst 40 ms after the seam rms≈240 (0.39 of the ≈620 before the edit) (PASS: the held notes
kept sounding)`, `edit audio self-test: PASS`.

`tools/selftests_all.ps1` runs this flag with the Anxious Heart fixture (the sustained pad is what a
rebuilt Player drops; the arpeggio masks it).

---

## 162.5 Files changed

| File | What changed |
|---|---|
| `core/include/akseq/chip/spu_reverb.h` | `SpuReverb::adoptTailFrom` — swap the delay line and its fractional state, keep the preset |
| `core/include/akseq/chip/snes_echo.h` | `SnesEcho::adoptTailFrom` — the same for the S-DSP echo |
| `core/include/akseq/play/player.h` / `core/src/play/player.cpp` | `Player::primeAtFrame` (the seek body, frame-addressed) and `Player::handoverSoundingStateFrom` |
| `ui/playback.h` / `ui/playback.cpp` | `load(..., carrySoundingState)`; the handover branch in `renderForDevice` with the crossfade kept as the fallback; `pendingCarryState` published with the incoming Player |
| `ui/shell.cpp` | `applyModelChange` and undo/redo pass `carrySoundingState = true` (an edit is the same performance); the driver-change reload does not; the check's worst-40 ms continuity metric |
| `tools/selftests_all.ps1` | `selftest-edit-audio` now runs on Anxious Heart |

---

## 162.6 Named remainder

* **Dynamic-allocation sessions (FF8 / FF9) keep the crossfade fallback.** Their voice→track assignment is
  allocator state; carrying voices without it would key the wrong note off. The measured result on the FF9
  fixture passes the continuity bar (0.68) because its music is dense enough to recover quickly, but a
  sustained FF9 pad at an edit would still dip. Doing this properly means carrying the allocator's grants,
  per-track voice ownership and the FF9 reserved-voice cursor — a separate, testable increment.
* **An edit while PAUSED** still stops the device (docs/161 §161.6), so the ring-out tail can be cut; the
  handover is only used by the playing branch.
* **A sample-bank replacement does not carry voices** (by design: the samples themselves changed). An
  edit's notes are unaffected because the bank is rebuilt from the same image.
