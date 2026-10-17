# 03 — UI/application layer audit (defects, localization, hotspots)

**Measured 2026-10-17 ~02:35–04:00 (America/Vancouver) against the working tree at commit `093c759` plus
in-flight edits in `core/` and `tests/` (those were not touched by this round). `ui/` and `app/` were clean
in `git status`.**

**Report only. Nothing here has been edited, built, or launched.** No `.exe` was started; the numbers below
come from reading the sources, one source-only tool that the repo already owns
(`tools/signal_audit.py`, which only prints), and inline Python key diffs of the two locale catalogs. No
scratch files were written except this one.

Scope as measured, not as assumed: `ui/` is **61 files / 36,969 lines** (the tree has grown since the "62
files, ~27k lines" brief), `app/` is **8 files / 12,057 lines**, and the catalogs are **608 keys each**.
`ui/playback.cpp` is 1,143 lines, not 1,045; `ui/io_dialogs.cpp` is 1,798, not 1,633.

---

## 1. Summary

| Severity | Count | One-line |
|---|---:|---|
| CRITICAL | 0 | — |
| HIGH | 5 | MCP queue never drains; 300 s GUI-thread waits; `Player::render` called from two threads; 8 s audition render under the audio mutex on key-up; undo/redo drop the replaced bank |
| MEDIUM | 13 | dead `saveRequested`; reverb bypass/solo desync on every edit; untranslated painted strings; `#ffffff` literals; settings-path logic duplicated; audio-thread non-atomics; "device invalidated" unreachable; modal close buttons with no accessible name |
| LOW | 9 | 6 unconnected signals; dispatcher leak on failed start; timed-out MCP jobs still execute; `main()` as one 900-line function; retired shell kept whole |

Confidence: every finding below rests on the function being read end to end. Two (UI-03, UI-13) are
**SUSPECTED** only for their *user-visible symptom*; the code-level hazard in both is confirmed. One
(UI-25) is **CONFIRMED** as a set of sites and **SUSPECTED** as a rendering consequence, because no layout
was rendered. Everything else is **CONFIRMED**.

The items the brief asked about that this audit checked and **did not** find defective — duplicate
connections, `Qt::DirectConnection`, timer lifetime, ring-buffer accounting, `QFile`/`QSettings` handling —
are listed in §8 with the reason, so nobody re-opens them on the strength of this document.

---

## 2. HIGH

### UI-01 — The MCP job queue is never drained: the 65th tool call is refused for the rest of the session

`ui/mcp/akseq_mcp.cpp:891-900` (push), `:880-881` (the only declarations), `:1936-1953` (the only pop).

```cpp
bool submitAndWait(const std::shared_ptr<Job>& job) {
  {
    std::lock_guard<std::mutex> lock(g_queueMutex);
    if (g_queue.size() >= kMaxPendingJobs) {          // kMaxPendingJobs = 64  (line 64)
      job->ok = false;
      job->error = "the MCP job queue is full (64 pending): the application is not draining it";
      return false;
    }
    g_queue.push_back(job);
  }
```

`g_queue.push_back` is the **only** insertion and `g_queue.pop_front()` exists in exactly one place:
`stop()`'s shutdown drain (`:1942`). `Dispatcher::customEvent` (`:859-874`) runs the job and publishes the
result but never removes it from `g_queue`. Every successful call therefore permanently occupies a slot.

Trigger: 64 MCP tool calls in one application session (a normal `gate_mcp_transport` run plus a handful of
probes). Call 65 returns `{"error":"the MCP job queue is full (64 pending)…"}` forever, and the seam cannot
be used again without restarting the app. The error text blames the application for not draining, which is
also misleading. Confidence **CONFIRMED**. Direction: erase the job from `g_queue` in
`Dispatcher::customEvent` under `g_queueMutex` (or drop the queue's role to a counter).

### UI-02 — Two MCP tools block the GUI thread for 180 s and 300 s, while their own deadline is 60 s

`ui/shell.cpp:13574-13580` and `:13621-13645`.

```cpp
QProcess process;
process.start(command);
if (!process.waitForFinished(180000)) { ... }      // akseq_oracle_trace
...
if (!process.waitForFinished(300000)) { ... }      // akseq_run_gate
```

Both run in `DebugSeam::invoke`, which `akseq_mcp.cpp` marshals onto the GUI thread. The job deadlines are
**60 s** for the slow tools (`kAnalysisTimeoutMs`, `:62-63`, `:1677-1688`) and **5 s** by default (`:62`) —
either way far below 300 s. So the constants contradict each other by construction: the client is told the
call failed, the event loop is still blocked for up to five minutes, and nothing can cancel the child. While
it blocks, every other queued tool waits and the window does not repaint.

Trigger: `tools/call` with `akseq_run_gate` for a gate slower than the job deadline (the 300 s cap exists
because gates can be slow), then click anywhere in the window. Confidence **CONFIRMED** for the block; the
user-visible freeze follows from `waitForFinished` semantics. Direction: start the process, return
immediately, and complete the job from `QProcess::finished` — or cap the wait below the job deadline.

### UI-03 — `Player::render` is called from the UI thread while the device thread is inside it

`ui/playback.cpp:970`, `:1006`, `:1025` (UI thread) against `:151` (device thread).

```cpp
// playback.cpp:1004-1007 (stopAt, on the UI thread)
player_->seekToTick(tick);
player_->render(nullptr, 0);  // no audio, no time moved: it only lets the seek take effect
```

```cpp
// playback.cpp:143-152 (renderForDevice, device thread)
if (pendingRewind_.exchange(false, std::memory_order_relaxed)) {
  renderTarget_.player->rewind();
}
renderTarget_.player->render(nullptr, 0);
```

`Player::render` is not thread-safe: it mutates `seekRequested_`/`rewindRequested_` consumption, the mute
mask application, `nextCue_` and the ring-out state (`core/src/play/player.cpp:2761-2860`). The class's own
design statement is that a seek is *"a REQUEST the render thread applies"* (`playback.cpp:977-979`), and then
three UI methods apply it themselves. The same pattern appears in `stop()` (`:968-971`).

Trigger: click the progress bar while the transport is stopped (the common case — the device is still
running, so the callback is also draining). Two threads enter `Player::render` concurrently. Confidence
**CONFIRMED** for the double entry, **SUSPECTED** for the observable symptom (a dropped or double-applied
seek is exactly the shape of the "seek didn't take" reports this code already carries comments about).
Direction: one owner for `render`; the UI should set the request and let the callback drain it, or hold a
render mutex that the callback takes with `try_lock`.

### UI-04 — `stopAudition()` renders 8 seconds of audio and allocates megabytes on the UI thread, holding the audio mutex

`ui/playback.cpp:522-579` (and the fallback at `:627-665`).

```cpp
void Playback::stopAudition() {
  std::lock_guard<std::mutex> lock(auditionMutex_);
  ...
  akseq::play::Player player(released, options);
  std::vector<std::int16_t> full(kAuditionFrames * 2, 0);   // 384000 frames × 2 ch = 1.5 MB
  player.render(full.data(), kAuditionFrames);              // whole 8 s slot, reverb on
  ...
  auditionPcm_ = std::move(full);
```

`kAuditionFrames = kSampleRate * 8` (`:28`). A `Player` construction plus an 8-second reverb render is on
the order of tens to hundreds of milliseconds on a desktop CPU, it is on the **GUI** thread, and it holds
`auditionMutex_` for the whole time — a mutex the device thread try-locks on every callback
(`:718-724`). So each key release on the on-screen keyboard both freezes the UI and makes the audition
mixer skip buffers. The dry fallback is worse in a different way: it steps the SPU envelope once per frame
already played (`for (std::size_t i = 0; i < pos; ++i) env.tick();`, `:633-635`), up to 384,000 iterations.

Trigger: hold a key on the keyboard pane for two seconds with reverb on, release. Confidence **CONFIRMED**.
Direction: keep the released render off the UI thread (the note is pre-rendered at key-down; the key-off
variant can be rendered there too, in the background, or the crossfade path at `:582` used instead).

### UI-05 — Undo and redo rebuild the Player without the bank override, so a replaced sample bank silently reverts

`ui/shell.cpp:5053` and `:5085`.

```cpp
std::string ignored;
playback_.load(seq_, flattened_, 0.0, 0.0, &ignored);   // undoEdit — no bankOverride
...
playback_.load(seq_, flattened_, 0.0, 0.0, &ignored);   // redoEdit  — same
```

`applyModelChange` does this correctly and explains why (`:4201-4210`):
`if (playback_.bankWasOverridden()) bankOverride = playback_.sharedBank();`. `Playback::load` with no
override does `bank_.reset()` and re-finds the FF7 bank in the image (`playback.cpp:801-819`), so the FF4 /
FF5 / FF6 / NES bank a user imported through Replace Soundbank is gone after one Ctrl+Z, while the
transport's name can still read from `lastOverrideLabel_` — the same "plays the FF7 bank and says it is
FF4" defect `playback.cpp:846-870` documents as measured.

Trigger: `--snes-song … --replace-bank`, edit a note, Ctrl+Z. Confidence **CONFIRMED**. Direction: give
undo/redo the same two lines `applyModelChange` already has (ideally one shared helper — see §7 O4).

---

## 3. MEDIUM

### UI-06 — `InstrumentPanel::saveRequested` is emitted and never connected; two comments claim it is

`ui/instrument_panel.cpp:946` (`emit saveRequested();` after a real name/source/patch commit) and
`ui/shell.cpp:2520-2525`:

> `// THE CONNECTION THAT WAS MISSING. The pane emits saveRequested when a field is committed, and nothing`
> `// was connected to it — so editing an instrument name or an origin and expecting it to persist wrote`
> `// NOTHING, anywhere.`
> `// Manifest export is performed explicitly via File menu, not triggered on field edits`
> `connect(instruments_, &InstrumentPanel::statusMessage, this, …);`

The connect block that follows wires `statusMessage`, `auditionRequested`, `auditionStopped`,
`sampleLoopStartEdited` — **not** `saveRequested`. `tools/signal_audit.py` (run this round) still lists it as
unconnected, and `shell.cpp:4732-4736` repeats the same claim in `onExportManifest`, which is a manual menu
action. Net behaviour: the pane shows `instrument.status.changed` and an unsaved marker, the edit lives only
in memory, and closing the app loses it. This is the exact defect class `docs/29` exists for — including the
contradictory comment. Trigger: edit an instrument name, quit. Confidence **CONFIRMED**. Direction: either
connect it to a save or delete the signal and both comments (docs/29's own doctrine).

### UI-07 — Reverb bypass / solo state desyncs from the audio on every model change

`ui/playback.cpp:887-891` resets both flags on every load:

```cpp
// Reverb bypass / solo does not persist across loads or sessions.
reverbBypassed_ = false;
reverbSoloed_ = false;
player_->setReverbBypassed(false);
player_->setReverbSoloed(false);
```

`applyModelChange` (`shell.cpp:4210-4214`) loads and then re-pushes only `applyMixer()` and
`applyMuteSolo()`; the shell's own `reverbBypassed_`/`reverbSoloed_` (`:1806-1807`) are neither re-applied to
the new Player nor cleared. So with Reverb bypassed, the first note edit (which rebuilds the Player)
starts playing wet audio while the transport button and the View menu still show bypass engaged. Every edit
repeats it. Trigger: enable Reverb bypass, drag a note. Confidence **CONFIRMED** (both sides read).
Direction: re-push reverb state beside `applyMixer()`, as mute/solo already do.

### UI-08 — Twelve user-visible English strings are absent from both catalogs

`ui/song_panel.cpp` sets them directly on labels:

| Line | Literal |
|---:|---|
| 804 | `Untitled` |
| 827 / 828 | `SNES S-DSP` / `Super Nintendo` |
| 830 / 831 | `PS1 SPU` / `PlayStation 1` |
| 834 | `MODIFIED` |
| 853 / 856 | `m:ss` / `BPM` |
| 886 | `OVER BUDGET` |
| 952 / 954 / 956 | `LOOPING ENABLED` / `Tick %1 .. %2` / `NO LOOP DEFINED` |

`ui/shell.cpp:3485` adds `showMessage("Session restored")`, and the effect rack **paints** its axis labels
and empty-state text from literals: `effect_rack_view.cpp:348-365` (`ON`, `OFF`, `+12st`, `0`, `-12st`,
`127`, `64` — also copied at `effect_lanes_view.cpp:230-246`), `:99-112` (`no tempo events`,
`no %1 lane on this track`), `:239-285` (`delay %1   rate %2 …`, `no values`, `On`/`Off`, drawn at `:662`).
`instrument.loop.none = NO LOOP` exists in both catalogs (en.txt:227) and is reached by nothing while
song_panel draws `NO LOOP DEFINED`.

Trigger: switch to Japanese and open the Songs tab or the effect rack. Confidence **CONFIRMED**.
Direction: catalog keys for the song-panel badges and the rack gutter labels; reuse `instrument.loop.none`.

### UI-09 — The PSF save picker is the one export that bypasses the catalog and the shared dialog helper

`ui/io_dialogs.cpp:1666-1672`:

```cpp
// Literal, not a catalog key, deliberately: a reconstruction must not invent a translation id.
return QFileDialog::getSaveFileName(parent, QStringLiteral("Export PSF"), suggested,
                                    QStringLiteral("PSF files (*.minipsf *.psf)"));
```

Every other exporter goes through `chooseSaveFile(parent, locText("io.title.exportPsf"), fileFilter(...))`
(`:291-306`, `:500-502`), which also preselects the filename. This path's title and filter are English in
Japanese, its filter has no "All files" tail, and it cannot preselect. The comment says the omission is
deliberate because the body was reconstructed after an accidental revert — the comment is honest, the
result is still a user-visible inconsistency. Confidence **CONFIRMED**. Direction: `chooseSaveFile` with
`io.title.exportPsf` / `io.filter.psf`.

### UI-10 — Ten `#ffffff` colour literals outside `theme.cpp` / `theme.h` (one-Theme rule)

Inside stylesheets: `instrument_panel.cpp:320, 321, 323, 327, 328`; `io_dialogs.cpp:243, 245`;
`sample_view_pane.cpp:284, 285`; `song_panel.cpp:713`.

```cpp
"QListWidget::item:hover { background: %4; color: #ffffff; }"
```

`theme.h:5-6` states the rule ("a paint routine may not contain a colour literal"), and the palette has no
`onAccent` token, which is why the literal was reached for. `theme.h:231-233` also says a light theme is
"a second factory, not a set of conditions scattered through the paint code" — these ten strings are
exactly the conditions that would have to be found first. Confidence **CONFIRMED**. Direction: add
`Theme::textOnAccent` and interpolate it.

### UI-11 — Two catalog keys used by the retired shell do not exist, so they render as `⟦key⟧`

`app/main.cpp:4149`, `:4182`, `:4188` use `keyboard.nodevice`; `app/main.cpp:7865` uses
`driver.change.hint`. Neither is in `en.txt` or `ja.txt`; `loc.h:51` says a missing key "renders as
`⟦key⟧`". Both are status/dialog strings on user-facing failure paths (no audio backend, a refused driver
change), i.e. the exact moments a user needs the sentence. The Qt shell does not use either key, which is
why no Qt-path check caught it. Severity is MEDIUM rather than HIGH only because `app/` is opt-in
(`CMakeLists.txt:201`). Confidence **CONFIRMED**. Direction: add both keys to both catalogs (or delete the
retired call sites with the shell).

### UI-12 — `setLanguage` re-implements settings-path resolution and can write a different file than the exit save

`ui/shell.cpp:3159-3171`:

```cpp
const std::vector<std::filesystem::path> candidates = settingsCandidates();
if (!candidates.empty()) {
  auto loaded = akseq::config::loadSettings(candidates.front());
  akseq::config::Settings settings = loaded.ok() ? loaded.value : akseq::config::Settings{};
  settings.locale = …;
  const auto written = akseq::config::saveSettings(candidates.front(), settings);
```

`activeSettingsPath()` (`:10354-10360`) exists precisely so the file written is the file read
(`settingsPath_`, else the newest existing candidate). `setLanguage` ignores it and always uses
`candidates.front()`, so on a machine where the preferred path is unwritable (the case the newest-wins code
at `:10328-10336` was added for) the language change is written to a *different* file from every other
setting. The failure is reported (good), the divergence is not. Confidence **CONFIRMED**. Direction: one
`writeSettings(settings)` helper used by both paths.

### UI-13 — Audio-thread state read by the UI is not atomic

`ui/playback.h:411` `int sandboxPeak_ = 0;` (written on the device thread at `playback.cpp:95`,
`if (peak > sandboxPeak_) sandboxPeak_ = peak;`, read by the public `sandboxPeak()` getter at `:250`).
`ui/playback.h:321` `std::uint64_t savedMuteMask_ = 0;` (written by `beginTail()` on the UI thread at
`playback.cpp:79`, read by the render thread at `:125`). `ui/playback.h:343` `RenderTarget renderTarget_;`
whose `player` field the UI writes at `:766`, `:833`, `:905` while the callback reads it at `:102`.

The class is otherwise careful (`playing_`, `tailActive_`, `tailFramesLeft_`, `pendingRewind_`,
`auditionActive_` are all atomics with stated reasons). These three are the exceptions. Torn reads of a
32-bit `int` are not the practical risk; the risk is that a compiler is entitled to cache them across the
callback's loop, and the project's own standard (ring_buffer.h:24-28) is explicit about publish ordering.
Confidence **CONFIRMED** (declarations) / **SUSPECTED** (symptom). Direction: `std::atomic<int>` /
`std::atomic<std::uint64_t>` / an `std::atomic<Player*>` beside the existing `render_`/`user_` pattern in
the WASAPI backend.

### UI-14 — Ten copy-pasted modal close buttons, nine with no accessible name and no tooltip

`driver_change_dialog.cpp:37`, `export_dialog.cpp:78`, `help_dialogs.cpp:34`, `insert_dialogs.cpp:106, 198`,
`io_dialogs.cpp:568`, `new_song_dialog.cpp:99`, `reverb_dialog.cpp:79` — all:

```cpp
auto* closeBtn = new QPushButton(QStringLiteral("\u2715"), this);
closeBtn->setObjectName(QStringLiteral("modalCloseButton"));
closeBtn->setFixedSize(24, 24);
closeBtn->setCursor(Qt::PointingHandCursor);
connect(closeBtn, &QPushButton::clicked, this, &QDialog::reject);
```

Only `io_dialogs.cpp:588` adds `closeBtn->setToolTip(locText("dialog.cancel"))`. The other nine announce
themselves to a screen reader as the glyph, have no tooltip, and have no `setAccessibleName`. The rail
buttons do this correctly (`shell.cpp:578-579`), so the precedent exists. Confidence **CONFIRMED**.
Direction: one `makeModalCloseButton()` helper that sets tooltip + accessible name from `dialog.cancel`.

### UI-15 — "Device invalidated" and the producer-fault abort can never fire

`app/audio/wasapi_output.cpp:319` declares `std::atomic<bool> renderFaulted_{false};`; `:875` resets it;
`:410` appends `" | device invalidated"` to `status()`; `:787` breaks the device loop on it:

```cpp
if (produced < framesAvailable && renderFaulted_.load(std::memory_order_relaxed)) { … break; }
```

There is **no store of `true`** anywhere in the tree (grep across `app/`, `ui/`, `core/`). The file header
claims (`:62-65`) that invalidation "records a status line"; device loss is in fact only detected on
`GetCurrentPadding`/`GetBuffer`/`ReleaseBuffer` failures. Dead defence with a false comment, and the far more
likely failure — the render callback itself faulting — is counted as an underrun and retried forever.
Confidence **CONFIRMED**. Direction: set it where the callback is invoked (or delete the branch and the
status words).

### UI-16 — View > "Ribbon rail" hides the rail; the next song load forces it back

`ui/shell.cpp:2995-2999`:

```cpp
auto* showRail = menuText(viewMenu, "menu.view.rail");
showRail->setCheckable(true);
showRail->setChecked(true);
connect(showRail, &QAction::toggled, this, [this](bool on) {
  if (rail_ != nullptr) rail_->setVisible(on);
```

`updateLoadedState()` (`:599-618`) then does `rail_->setVisible(true);  // never hidden, whatever the load
state` on every load. So the user's choice silently reverts on the next open, the checkbox stays checked,
and the menu contradicts the product convention in AGENTS.md §8 ("the sidebar/rail is always visible").
Confidence **CONFIRMED**. Direction: drop the rail toggle (keep transport/status ones) or make it persist
and stop forcing it.

### UI-17 — The resampling story in `wasapi_output.cpp` contradicts itself, and `resampler.h` is dead code

`app/audio/wasapi_output.cpp:564-581` says the 48 kHz shared-mode path is a *"MEASURED DEFECT IN THIS PATH,
NOT YET FIXED -- READ THIS BEFORE TRUSTING THE PITCH … playing 8.9% FAST … resampler.h … NOT yet wired in
or passing its test"*. Lines `:600-615` immediately below say the fix is passing our own format to
`Initialize`, and the code does exactly that:

```cpp
// CRITICAL: pass OUR format to Initialize, not the device's mix format.
hr = client_->Initialize(AUDCLNT_SHAREMODE_SHARED, convertedFlags, kRequestedBufferDuration, 0,
                         &want.Format, nullptr);
```

Two paragraphs give opposite instructions on a correctness-critical path, and the second is what shipped. Independently,
`resampler.h` is included by nothing but `test_resampler.cpp`, which is deliberately unbuilt and unregistered
(`app/audio/CMakeLists.txt:78-82`). Confidence **CONFIRMED**. Direction: delete the stale paragraph; either
wire the resampler in with its test or delete both files.

### UI-18 — `akseq_run_gate` hardcodes one machine's Visual Studio path

`ui/shell.cpp:13613-13620`:

```cpp
const std::filesystem::path ctest =
    "C:/Program Files/Microsoft Visual Studio/18/Community/Common7/IDE/CommonExtensions/Microsoft/"
    "CMake/CMake/bin/ctest.exe";
```

The comment three lines down says "THE TREE THE GATE LIVES IN, LOOKED FOR RATHER THAN NAMED" — the *tree*
is searched, the *ctest executable* is not. On any other edition, version, or install drive the tool answers
"ctest was not found" and the gate cannot be run through the seam. Confidence **CONFIRMED**. Direction:
locate ctest beside the running executable / via `PATH`, as the tree already is.

---

## 4. LOW

### UI-19 — Six declared-but-unconnected signals (audit run this round)

`python tools/signal_audit.py` prints:

```
declared signals: 57
connected somewhere in ui/: 48
internal, with the reason: 3
=== UNCONNECTED (6) ===
  bodyWidthChanged         declared in piano_roll_view.h
  saveRequested            declared in instrument_panel.h
  verticalZoomChanged      declared in arrangement_view.h
  zoomContinuousChanged    declared in cakewalk_zoom_widget.h
  zoomInClicked            declared in cakewalk_zoom_widget.h
  zoomOutClicked           declared in cakewalk_zoom_widget.h
```

Three are **superseded, not broken**: `CakewalkZoomWidget` uses `std::function` callbacks
(`cakewalk_zoom_widget.cpp:154-177`), so `triggerZoomIn()` calls `zoomStep_(true)` *and* emits into nothing;
the zoom works. `bodyWidthChanged` (`piano_roll_view.cpp:281`) and `verticalZoomChanged`
(`arrangement_view.cpp:568`) have no reader either — the shell uses `TimelineScale` instead. `saveRequested`
is UI-06. Confidence **CONFIRMED**. Direction: delete the three zoom signals (they duplicate the callbacks)
and either wire or delete the other two; `tools/signal_audit.py` would then report zero unconnected signals
for the first time, which is what `docs/29` says is needed before the gate can be made to fail on one.

### UI-20 — `start()` leaks a `Dispatcher` on every failed start after creation

`ui/mcp/akseq_mcp.cpp:1872` creates it, then four early returns (`:1878`, `:1899`, `:1907`, and the
`INVALID_SOCKET` path) leave without deleting it:

```cpp
g_dispatcher = new Dispatcher(&runJob);      // no parent, so nothing else owns it
…
if (bind(...) != 0) { … WSACleanup(); return false; }   // g_dispatcher still set, still leaked
```

Each retry against an occupied port leaks one `QObject` and, worse, leaves `g_dispatcher` non-null while
`g_seam` is null — so a later `handleRpcDocument` takes the queue path and runs jobs through a dispatcher
whose server never started. Confidence **CONFIRMED**. Direction: `delete g_dispatcher; g_dispatcher =
nullptr;` on every failure path (a small RAII guard).

### UI-21 — A job that times out still executes later; `postEvent` failure is ignored

`ui/mcp/akseq_mcp.cpp:911-922`:

```cpp
QCoreApplication::postEvent(dispatcher, new JobEvent(job));   // return value unused
std::unique_lock<std::mutex> lock(job->m);
if (!job->cv.wait_for(lock, std::chrono::milliseconds(job->timeoutMs), [&] { return job->done; })) {
  job->ok = false;
  … "the GUI thread did not answer within %d ms (busy or wedged); the job may still be queued"
```

The error text is honest, but the consequence is not bounded: the `JobEvent` is still in the GUI queue and
`customEvent` will run it (mutating the song, the Player, the transport) after the client has been told it
failed. `postEvent` returning `false` would leave the job to time out with no diagnostic at all. Confidence
**CONFIRMED**. Direction: a per-job `cancelled` flag checked at the top of `customEvent`.

### UI-22 — `main()` is a single ~900-line function holding 40 command-line options

`ui/main.cpp:27` opens `int main(int argc, char** argv) {` and it does not close until `:973`. The first
~280 lines are `QCommandLineOption` declarations with prose comments, then ~600 lines of independent
`if (parser.isSet(...))` blocks. `:502-514` repeats the same resize block verbatim. Everything that is not a
flag (window creation, locale, MCP start, exit paths) is interleaved with it. Maintainability only — the
behaviour is correct as far as this audit can see. Direction: an option table plus one function per
`--check` family, as `tests/` already does for gates.

### UI-23 — `onImportMidi`'s comment asserts a `Playback` behaviour the code does not have

`ui/shell.cpp:4300-4307`:

> `// This reload passes no override and no label, and Playback keeps the replaced bank across a rebuild --`
> `// so the bank stayed and its NAME fell back to a generic one. … Playback now remembers the last override`
> `// label itself, so this call needs no change`

`Playback::load` does **not** keep the bank: `bank_.reset();` then `AkaoBank::find(image_)`
(`playback.cpp:801-819`). Only the *name* survives (`lastOverrideLabel_`). On this path (a MIDI import that
deliberately leaves `flattened_` alone) the reload therefore re-finds whatever bank the previous PSF carried.
The comment is the kind that made the original "bank disappears on reverb change" report hard to believe.
Confidence **CONFIRMED**. Direction: correct the comment; decide deliberately which bank a MIDI import
should play.

### UI-24 — A hidden `EffectLanesView` is still constructed and fed a playhead tick every 16 ms

`ui/shell.cpp:2218` `lanes_ = new EffectLanesView(this);` (never added to a layout — `docs/33` "Open" item 2
confirms it is kept hidden), and `:2350`:

```cpp
if (arrangement_ != nullptr) arrangement_->setPlayheadTick(tick);
if (lanes_ != nullptr) lanes_->setPlayheadTick(tick);      // no isVisible() guard
```

The two panes below it in the same block *are* visibility-guarded (`mml_`, `instruments_`). 480 lines of
widget plus a per-tick call for something the rack replaced. Confidence **CONFIRMED**. Direction: delete it
and its two report lines (`:3738-3739`), as `docs/33` already suggests.

### UI-25 — Hardcoded font sizes and families in widget code and stylesheets

`ui/shell.cpp:924-926` `QFont small = label->font(); small.setPointSize(7);` (the File pane captions, at
7 pt — the smallest text in the product). Stylesheets then fix sizes directly:
`instrument_panel.cpp:316-328` (`13px`, `11px`, `12px`), `song_panel.cpp:671-718` (20 labels, `10px`–`22px`,
`font-family: monospace`), `song_list_pane.cpp:306-325`, `song_list_dialog.cpp:172-177`,
`sample_view_pane.cpp:278-285`, `io_dialogs.cpp:204, 242` (`font-size: 8px` for a step arrow). The theme
provides `uiFont(delta, bold)` precisely so one place decides type size; these bypass it, which means a
future font or scaling change has 60+ places to find. Report only — no overlap was measured. Confidence
**CONFIRMED** (the sites), **SUSPECTED** (the rendering consequence at other DPI). Direction: theme tokens
for the five sizes in use.

### UI-26 — 9,413 lines of retired Win32 shell remain in `app/`, unbuilt

`CMakeLists.txt:190-205` makes `app/` opt-in (`AKSEQ_BUILD_WIN32_SHELL` OFF), yet `app/main.cpp` holds
`drawApp` (2,289 lines, `:5019`) and `windowProc` (2,107 lines, `:7633`) plus ~5,000 lines of behaviour that
`ui/` has since re-implemented. The one live coupling is `app/audio/`, which is deliberately built from the
top level (`CMakeLists.txt:207-221`). This is maintenance surface, not a defect: two shells' worth of
comments describe the same bugs, and the retired one already contains two locale keys the catalogs lack
(UI-11). Direction: keep it as a reference but move it under `legacy/` (or a submodule-like directory) and
mark it in `docs/README.md`, so new work does not audit it as product code.

### UI-27 — `Resampler::compact()` clamps the position onto the only retained frame

`app/audio/resampler.h:137-161`. When `whole >= count_`, it keeps the last input frame and clamps
`pos_` into `[0, 1]`:

```cpp
count_ = 1;
pos_ -= static_cast<double>(whole);
if (pos_ < 0.0) pos_ = 0.0;
if (pos_ > 1.0) pos_ = 1.0;  // cannot look further than one frame past the end
```

With `count_ == 1`, every subsequent `process()` fails `index + 1 >= count_` and holds the last sample, so
after one overrun the resampler never interpolates again — it outputs a DC hold (`starved_` stays true). The
CMake note (`app/audio/CMakeLists.txt:78-82`) already says the continuity case and "one off-by-one" remain,
which is consistent with this. It is LOW only because nothing calls the class. Direction: retain two frames
(the fractional frame and its right neighbour) or refuse `feed` past the interpolation tail.

---

## 5. Locale key diff

Run this round, both files parsed as `key = value` with `#` comments skipped:

```
en keys 608   ja keys 608
missing in ja: 0
extra in ja:   0
duplicate keys: none in either file
empty values:   none in either file
placeholder mismatches: 0
values identical between en and ja: 27
```

The 27 identical values are all legitimately untranslatable — product/format names (`8Cetra`, `MML`,
`ADSR`, `GM`, `ARAM`, `PSF`, `WAV`, `MID / SF2`, `SNES ROM`, `NES ROM`, `English`, `日本語`), pure
punctuation/units (`+`, `-`, `#`, `{elapsed} / {total}`, `ms`, `KiB`, `M`, `S`, `MS`, `-`, `W`), and two
pure placeholders (`{version}`, `#{id}`). **No untranslated sentence** was found, and no key-set drift. The
`loc_catalog` test's contract (identical key sets, named placeholders) holds.

What the diff does **not** cover, and what this audit found instead:

| Defect | Where |
|---|---|
| 2 keys used by code but in neither catalog (`driver.change.hint`, `keyboard.nodevice`) | `app/main.cpp:4149, 4182, 4188, 7865` |
| 12+ user-visible literals never in any catalog | `song_panel.cpp`, `effect_rack_view.cpp`, `effect_lanes_view.cpp`, `shell.cpp:3485` (UI-08) |
| 1 catalog key with a near-duplicate literal (`instrument.loop.none`) | `song_panel.cpp:956` |
| 4 export dialogs translated, 1 not | `io_dialogs.cpp:1671` (UI-09) |

Keys reachable-from-code check: 249 distinct literal keys appear in `loc::tr(...)`/`locText(...)` calls
across `ui/`, `app/`, `core/`; 247 resolve, 2 do not (both above). Dynamically composed keys were checked
separately: `envelope_pane.cpp:89-94` (`envelope.field.*`) all resolve.

Glyph / emoji status: no emoji anywhere in `ui/`, `app/`, or the catalogs. Two non-ASCII symbols are used,
both correctly: U+2715 (multiplication X) as a close glyph in 10 dialogs (UI-14), and U+26A0 (warning sign)
**only inside comments** (7 sites, e.g. `shell.cpp:11307`) — never in a user-visible string, so the no-emoji
product rule is not broken. Note that U+26A0 is an emoji-presentation candidate on Windows; it is safe here
only because no comment string reaches the screen.

---

## 6. Hotspots

### 6.1 Largest files (lines)

| Lines | File | Note |
|---:|---|---|
| 13,031 | `ui/shell.cpp` | 735 KB; one class, ~120 methods, 1,246-line header |
| 9,413 | `app/main.cpp` | retired, unbuilt (UI-26) |
| 1,888 | `ui/mcp/akseq_mcp.cpp` | server + tool table + JSON parser in one TU |
| 1,820 | `ui/piano_roll_view.cpp` | |
| 1,798 | `ui/io_dialogs.cpp` | Open modal + mapping modal + 6 exporters |
| 1,246 | `ui/shell.h` | |
| 1,223 | `ui/arrangement_view.cpp` | |
| 1,194 | `ui/instrument_panel.cpp` | |
| 1,147 | `ui/effect_rack_view.cpp` | |
| 1,143 | `ui/playback.cpp` | |
| 973 | `ui/main.cpp` | one `main()` (UI-22) |
| 945 | `app/audio/wasapi_output.cpp` | |

`ui/shell.cpp` is 35% of the entire `ui/` line count.

### 6.2 Largest functions (brace-matched, ≥80 lines; 73 functions)

| Lines | Function | File:line |
|---:|---|---|
| 2,289 | `drawApp` | `app/main.cpp:5019` |
| 2,107 | `windowProc` | `app/main.cpp:7633` |
| 1,145 | `MainWindow::buildUi` | `ui/shell.cpp:2007` |
| 946 | `main` | `ui/main.cpp:27` |
| 634 | `MainWindow::openSnesSong` | `ui/shell.cpp:8424` |
| 464 | `SongPanel::build` | `ui/song_panel.cpp:195` |
| 416 | `EffectLanesView::paintEvent` | `ui/effect_lanes_view.cpp:118` |
| 340 | `LaneCanvas::paintLane` | `ui/effect_rack_view.cpp:288` |
| 322 | `MainWindow::dialogForCheck` | `ui/shell.cpp:6571` |
| 309 | `PianoRollView::ensureStaticCache` | `ui/piano_roll_view.cpp:929` |
| 301 | `ArrangementView::paintEvent` | `ui/arrangement_view.cpp:708` |
| 296 | `MainWindow::editSelfTest` | `ui/shell.cpp:6909` |
| 280 | `MainWindow::dividerSelfTest` | `ui/shell.cpp:10389` |
| 255 | `MainWindow::snesImportReport` | `ui/shell.cpp:9121` |
| 237 | `MainWindow::openNesSong` | `ui/shell.cpp:8104` |
| 231 | `MainWindow::geometryReport` | `ui/shell.cpp:3489` |
| 209 | `MainWindow::uiSelfTest` | `ui/shell.cpp:5544` |
| 204 | `SongPanel::refresh` | `ui/song_panel.cpp:766` |

Copy-paste worth naming, all confirmed by reading both copies:

* `undoEdit` / `redoEdit` (`shell.cpp:5034-5092`) — 30 identical lines each, including the note-count
  recount that `applyModelChange` also performs (`:4192-4198`); three copies of one computation, and the
  undo/redo copies are the ones missing the bank guard (UI-05).
* The modal close button (UI-14) — 10 copies.
* The effect-lane guide labels — `effect_rack_view.cpp:348-365` duplicated at
  `effect_lanes_view.cpp:230-246`.
* `refreshEffectRack` / `rebuildTabs` recreate every `LaneCanvas` (`effect_rack_view.cpp:1178-1199`).
* Settings read/write (UI-12) — two resolutions of one path.

---

## 7. Optimizations and maintainability (not defects)

**O1 — Piano-roll static cache allocates a full-viewport pixmap per invalidation.**
`piano_roll_view.cpp:960` `staticCache_ = QPixmap(w*dpr, h*dpr);` and the cache key (`:940-945`) includes
`cacheScrollX_`/`cacheScrollY_`, so every scroll pixel rebuilds the whole visible grid, every row, every
note. `paintEvent` (`:1829-1874`) then ends its painter, blits, and begins it again. The measured path is
28 ms per rebuild in the file's own comments. Direction: tile the static layer, or keep scroll outside the
key and blit with an offset plus one newly exposed strip.

**O2 — The 16 ms transport poll does per-frame model work.**
`shell.cpp:2338-2389`: on every tick change it calls `pushTrackInstrumentNames()`,
`updateInstrumentReadout()`, `pushLiveMix()`, and `instruments_->setSoundingFromSequence(&seq_, …)`. The last
one walks **every event in the selected track** and builds a `std::set<int>`
(`instrument_panel.cpp:983-992`) — 60 times a second, allocating, for a pane that also has the Player's own
live voice data available. Direction: use the Player's atomically published voice state (the transport
already does), or index notes by tick once per model change.

**O3 — The MCP HTTP server serves one request per connection with no keep-alive**
(`akseq_mcp.cpp:1793-1835`). Fine for a debug seam; worth knowing that every `tools/call` pays a TCP
handshake and a `closesocket`.

**O4 — `ui/shell.cpp` wants splitting by pane.** `buildUi` alone is 1,145 lines and constructs every pane,
the menu bar, the rail, the transport, the timers and the settings wiring in one scope, which is why
`applyModelChange` and `undoEdit` can disagree about the bank guard (UI-05) and why `setLanguage` can
re-implement the settings path (UI-12). A `buildXxxPane()` per rail entry plus one `rebuildPlayer(...)`
helper would have made all three defects impossible rather than merely visible.

**O5 — `ui/main.cpp`'s option table (UI-22).** 40 options × ~7 lines of comment each is most of the file.

**O6 — `wasapi_output.cpp`'s `stop()` spin-waits.** `:980-982` polls `threadFinished_` with `::Sleep(2)` up
to 5,000 ms on the caller's thread (the UI thread, via `Playback::load`). A `WaitForSingleObject` on an
"exited" event, or `std::condition_variable`, removes the polling and the 5 s worst case. Typical latency is
a few ms, so this is responsiveness, not correctness.

**O7 — `app/` housekeeping.** If the Win32 shell is kept (UI-26), `app/main.cpp`'s two 2,000-line functions
are the only place in the tree where a switch over 200+ `WM_` messages exists; nothing new should be added
there, and the file should be indexed as reference in `docs/README.md` so audits stop counting it as
product code (this one had to).

---

## 8. Checked and deliberately not reported

To keep the next reader from re-opening these:

* **Duplicate `connect` calls** — the eight apparent duplicates from a receiver/signal scan are the same
  variable name reused in different functions (`help_dialogs.cpp`, `insert_dialogs.cpp`, `io_dialogs.cpp`,
  `shell.cpp:580` vs `:913`). No real double connection found.
* **`Qt::DirectConnection` across threads** — zero occurrences in `ui/` or `app/`.
* **Timers outliving widgets** — every `QTimer::singleShot` in `ui/` passes a context object (`this`,
  `&window`, `&app`) except the `--check` chains in `ui/main.cpp:556-908`, which capture stack objects of
  `main()` and cannot outlive the event loop. `play_tick`/`parse` timers are parented.
* **Dialogs leaking** — all `QDialog`s are stack objects or parented to `this`; `dialogForCheck` creates
  parented dialogs that live until the window dies (bounded, one per check call).
* **Ring-buffer under/overrun handling** — `ring_buffer.h` publishes with release stores and counts both
  directions exactly; the WASAPI consumer always writes a complete buffer and pads with silence
  (`wasapi_output.cpp:806-814`). No defect.
* **`QFile` left open** — every `QFile` in `ui/` is closed explicitly or is a scope-local whose destructor
  closes it.
* **`QSettings` churn** — there is no `QSettings` in `ui/` at all; settings are one struct written on close
  (`shell.cpp:10916`) and after a language change (UI-12).
* **`--mml-spans` 1143 overlapping spans** — pre-existing and already recorded in `docs/33:140-142`; not
  re-derived here.
* **The `piano_roll_view` painter end/begin dance** (`:1864-1874`) — unusual but legal, and the comment
  explains the bug it fixed (two painters on one device). Not a defect.
