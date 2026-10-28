# 47 — MCP and debugging: making 8Cetra answerable by an LLM

**Status: P1 and P2 are IN and verified; P3 is not.** This section is the round's record — what shipped,
what the checks measured, and what is still open. The plan below (§2–§6) is kept as written before the code,
because it is the specification the implementation is answerable to; where reality differed, the difference
is recorded in §8 rather than edited out of the plan.

**The problem this exists for.** A user says one of five sentences — *"this note cuts off"*, *"the vibrato
is wrong"*, *"this track is silent"*, *"it clicks"*, *"the loop point is off"* — and today the honest answer
costs a round trip: build a fixture, write a probe script, guess which of the 40 CLI flags is the right one,
read a text dump, and hope the defect is inside the window that dump covers. The toolkit is genuinely good
(docs/20); what is missing is not measurement capability. It is that **none of it can be pointed at the live
process**, and none of it speaks a protocol an LLM can call.

This document specifies an MCP server hosted by the application, plus the diagnostics gaps that make
"comprehensive" not yet true. It is the plan and the reference; the recipes in §5 are the part that makes
this faster rather than merely better-equipped.

Evidence tags, as docs/32 §0 and docs/35 use them:

| tag | meaning |
|---|---|
| **[D]** | **Design decision** made here, with the reason stated. Reversible only on evidence. |
| **[M]** | **Measured** in this repository on this machine, with the command or file cited. |
| **[C]** | **Code reading** — a fact about the source at a named location. |
| **[B]** | **Borrowed** from the reference implementation `C:\BPS_Engine` (read-only), with the file cited. |
| **[U]** | **Unverified / open.** Named, with what would settle it. |

## 0.1 How to use it, in three commands

```powershell
# 1. The whole transport, out of process, over a real socket (inertness, transport advancing, cursor
#    contiguity, agreement with psfinfo). Exit 0 = pass, 1 = a check failed, 2 = the harness could not run.
pwsh -NoProfile -File tools\akseq_mcp_probe.ps1 -BuildDir build-ui

# 2. The same seam in process, as a ctest gate (round trip, transport advanced, refusals).
ctest --test-dir build-ui -R gate_mcp_transport --output-on-failure

# 3. Drive a live application by hand, and leave it running for an LLM to talk to.
build-ui\ui\akseq-qt.exe --mcp-port 8791
python tools\akseq_mcp_client.py --port 8791 --list
python tools\akseq_mcp_client.py --port 8791 --call akseq_cue_log --args '{"since":0,"limit":8}'
```

The server is **off** unless `--mcp-port N` (or `AKSEQ_MCP_PORT`) is given: no socket, no thread, no cost.

### 0.1.1 The other MCP servers this workspace uses, and where they live

Two servers are used together with `akseq-mcp`; both are LOCAL and must not be confused with each other.

| server | endpoint | what it answers |
|---|---|---|
| 8Cetra (`akseq-mcp`, this document) | `http://127.0.0.1:<port>/mcp`, opt-in per run | live sequencer state: `akseq_status`, `akseq_snapshot`, cue/SPU logs, UI geometry |
| Mesen 2 MCP | `127.0.0.1:12345`, newline-delimited JSON over one socket | the S-DSP of a headless emulator: `get_state`, `read_memory` (`SpcRam` = 21, `SpcDspRegisters` = 23) |

**Mesen 2 MCP's trusted build, as of the user's 2026-10-19 relocation:**

```
F:\InfinityTester\SNES Version\mesen-mcp\bin\win-x64\Release\Mesen.exe   (headless fork, MCP on port 12345)
DOTNET_ROOT = F:\InfinityTester\SNES Version\.dotnet
```

`C:\InfinityTester` was the former location and no longer exists. Start it through
`pwsh -File tools\mesen_launch.ps1 -Rom "<file>" -TimeoutSeconds <s> -NoAudio`, which is headless by
construction, refuses a Mark-of-the-Web binary, and stops only the process it started. It loads a **`.spc`**
directly (docs/48), which is how a written SPC is verified against real hardware rather than against our own
decoder: `python tools\spc_playback_probe.py --spc <file>` connects to the running emulator and asserts that
the file's directory and sample payloads are the ones the driver reads, and that voices sound. The two
server-specific traps recorded in docs/48 apply: never call Mesen's `load_rom` (it wedges the fork), and
discard roughly the first second of a trace (a `.spc` restores the APU while the SNES CPU keeps running).


---

## 0. What already exists, so this document does not rebuild it

The mission's inventory, re-verified rather than repeated [M, 2026-10-12]:

| thing | state | evidence |
|---|---|---|
| `psfinfo` modes | ~20, including `--disasm`, `--coverage`, `--bank`, `--spu`, `--voice-trace`, `--modulation`, `--vibrato`, `--tempo`, `--loops`, `--drums`, `--gaps`, `--histogram`, `--pianoroll`, `--render`, `--audition`, `--digest`, `--golden` | `build-ui\tools\psfinfo.exe --help` |
| three gates inside `psfinfo` | G1 verify, M2 decode, coverage | docs/20 §20.6.5 |
| `tools\psf_trace.ps1` | headless PSF trace through a third-party player's own emulator core, every SPU write, undecimated | docs/20 §20.8 |
| app CLI flags | ~40, including seven `--selftest-*`, `--report`, `--exit-after`, `--screenshot`, `--mml-spans`, `--ui-strings`, `--nes-notes` | `ui/main.cpp` |
| `ctest --test-dir build-mcp` | **62 tests**, 5 of them `gate_` | [M] `ctest -N`, 2026-10-12 |
| `tools\signal_audit.py` | finds signals declared/emitted but never connected; currently **3** unconnected, exit 0 | [M] `python tools\signal_audit.py` |
| our own MCP precedent | `tools\vgmref\mcp_server.py`, server name `akao-reference`, four `akao_*` tools, stdio, stdlib only; `tools\vgmref\mcp_check.py` asserts the MCP numbers equal the CLIs' | [C] `tools/vgmref/mcp_server.py:1-25`, `mcp_check.py:1-14` |
| a stdlib MCP *client* | `tools\psf_mcp_client.py` — spawn, `initialize`, `notifications/initialized`, `tools/call` | [C] `tools/psf_mcp_client.py:63-140` |

**What is absent, and is this document's subject:** an MCP server *hosted by the application* that can
see live state; a frame-stamped record of what the sequencer emitted; a way to drive the Qt UI
in-process; and a repeatable NES hardware trace.

---

## 1. What the reference implementation settles

`C:\BPS_Engine` already has a working in-app MCP server, and reading it removes most of the risk here.
The transferable content [B, `tracker_mcp.h`, `tracker_mcp.cpp`, `ui_debug_bridge.h`,
`.tmp/handoff_mcp_section.md`]:

| BPS pattern | what it settles | our equivalent |
|---|---|---|
| HTTP thread enqueues a job on a message-only window; the UI thread drains it in its message pump | the transport thread must never touch engine or GUI state; one hop, one owner | transport thread enqueues and `QCoreApplication::postEvent`s to a `QObject` on the GUI thread; `customEvent` drains |
| bounded wait per job (5 s); a wedged UI thread **errors** instead of hanging the client | a probe must never spin without a deadline | `std::condition_variable::wait_for` with a deadline, and an error naming the timeout |
| `register_log` / `events`: ring buffer, cursor `since` → `next_since`, `limit ≤ 512`, aged-out records explicitly skipped | cursor semantics that a caller can reason about | identical for `akseq_cue_log` and `akseq_spu_log` |
| big byte arrays returned as hashes | a tool result must not become a megabyte | hash sample banks, decoded arrays, whole sequences |
| every tool description states its own limits | the description is the contract | every tool below has a **cannot** note |
| `ui_hit` — "which element is really on top at a point" | geometry that reports success while painting nothing is a real, shipped failure mode | `akseq_ui_top_at`, plus `akseq_ui_geometry`'s clipped-by-parent flag |
| `--mcp-port N` / env var, loopback only, inert when absent | opt-in with zero cost when unused | `--mcp-port N` / `AKSEQ_MCP_PORT`, 127.0.0.1 only, **no socket and no thread** unless given |
| one process linking the exe (`.build.lock`) | two linkers of one exe is how false results are made | `tools\verify_both.ps1` already refuses to build under a running `akseq-qt`; **no second build tree is added** |

Not carried over: BPS hashes a *file* for `song_fingerprint` and returns FNV-1a-64. Our
`akseq_song_fingerprint` must also cover the **flattened image** and the **decode digest**, because for
this product the interesting comparison is "did the same source bytes decode to the same sequence",
and the source hash alone cannot answer it.

---

## 2. Architecture

### 2.1 Transport and lifecycle

- **Protocol.** JSON-RPC 2.0 over HTTP, `POST /mcp`. Methods: `initialize`, `tools/list`,
  `tools/call`, `ping`. `GET /` answers one plain-text line naming the server, for a human debugging a
  port. Flat `inputSchema` objects with `"additionalProperties": false`. [D]
- **Server name `akseq-mcp`; every tool name prefixed `akseq_`.** A host may be talking to Mesen's
  server and the PSF player's server at the same time; an unprefixed `status` would be ambiguous. [D]
- **Inert by default.** Nothing is created unless `--mcp-port N` (or `AKSEQ_MCP_PORT`) is given: no
  `WSAStartup`, no thread, no socket, no timer. `--mcp-port 0` means the same as absent. [D]
- **Loopback only.** Bind `127.0.0.1`; an accepted peer whose address is not loopback is closed
  without being served. [D]
- **Readiness on stdout.** Exactly one line, `[akseq-mcp] listening on http://127.0.0.1:<port>/mcp`,
  flushed — so a `.ps1` can wait on it the way `tools\mesen_launch.ps1` waits for Mesen. [B]
- **`akseq_status` reports MCP health too** (running, port, uptime, requests, jobs, clients active and
  total, last error), so one call answers "is the seam itself healthy" as well as "what is playing". [B]
- **No new runtime dependency.** Winsock (`ws2_32`) + `std::thread`. `QTcpServer` would add a Qt
  network DLL that `tools\package_dist.ps1` does not ship today, and a missing runtime DLL means the
  user's `dist\8Cetra\8Cetra.exe` will not start — the exact failure docs/25 exists for. [D]

### 2.2 Threading — the one piece that needs real care

Three threads exist already (docs/03 §3.5): audio, UI, worker. This adds a **transport** thread.

```
 client ──HTTP──▶ transport thread ──enqueue + postEvent──▶ GUI thread (customEvent)
                     │                                          │
                     └────────── wait_for(deadline) ◀───────────┘  (job finishes, notifies)
```

Rules, each with its reason:

1. **The transport thread never touches a `QWidget`, the `Player`, the `Playback`, or the sequence.**
   A `QWidget` may only be touched from the GUI thread; the `Player`'s mutable fields may only be
   touched from the thread that renders. The transport thread's whole job is parse, enqueue, wait,
   serialize. [C: docs/03 §3.5]
2. **Every engine or UI call is marshalled** to a `QObject` living on the GUI thread, via
   `QCoreApplication::postEvent` of a `QEvent::User` subclass; `customEvent` drains a queue. [B: the
   message-only-window pattern, translated]
3. **Bounded deadline.** A job that the GUI thread does not finish within its deadline returns a
   structured error naming the timeout; the job object is reference-counted so a late completion can
   never be a use-after-free. Default 5 s; the few genuinely long operations (§4, `render`, `analyze`,
   `ab_render`, `oracle_trace`, `run_gate`) get their own larger, *documented* deadline. [B]
4. **Nothing is allocated, locked, or blocked in the audio callback.** The server is not in the audio
   path at all; the trace data it reads is written by existing mechanisms (see below). [C: the
   `Player`'s render path allocates nothing and locks nothing by construction, `player.h:158-161`]
5. **The state read is through what exists.** The `Player` already publishes its live state as
   `std::atomic` scalars (`positionFrames`, `soundingVoices`, `voiceLevel`, `voicePitch`,
   `voiceVolume`, `framesRendered`) and its per-track state through const accessors
   (`programOfTrack`, `liveGainOfTrack`, `livePanOfTrack`, `adsrOfTrack` via the track dump,
   `isTrackMuted`, `overlayVoiceOfTrack`, `alternateVoiceOf`, `loopStartTick`/`loopEndTick`,
   `loopCount`, `effectiveBpm`, `tempoMap`), and `Playback` forwards them. Those are read from the GUI
   thread, which is where the shell already reads them for the transport. **No second state snapshot is
   invented.** [C: `core/include/akseq/play/player.h:225-500`, `ui/playback.h:83-163`]

### 2.3 The cue trace and the register trace

`akseq_cue_log` is the tool this whole document exists for, and it needs a genuinely new recording.
Two requirements shape it:

- a cue must be recorded **at the moment the sequencer emits it**, with the output frame, so intent and
  audio can be aligned [D];
- the audio callback must not allocate, lock, or block [C: docs/03 §3.1 principle 4].

Design: the `Player` gains a **preallocated, single-producer/single-consumer cue ring** plus a
`lastCue()` publication, both written by the render thread with plain stores and atomic
indices/counters. The ring is allocated at construction. Recording is **off by default** and turned on
by the application only when the MCP server is enabled, so an ordinary run pays nothing. The GUI thread
drains new records into the MCP server's own larger ring, which is where the cursor semantics live.

`akseq_spu_log` records the writes our model actually made through a parallel funnel at the register
boundary (`chip::spu`), with the same cursor semantics and the same off-by-default switch.

**Why two logs, not one.** A divergence between intent and hardware view is a *class* of defect this
project has already shipped: a cue can be correct and its register write wrong (a volume that is
computed and never written), or the writes can be right and the cues wrong (a note emitted twice). One
log cannot distinguish them; two, aligned on the same frame numbers, can.

### 2.4 Boundaries, for a repository several agents share

The MCP server file talks to the application **only** through one new seams header — BPS's
`tracker_gui_seams.h` pattern [B]. Concretely:

| file | role | who touches it |
|---|---|---|
| `ui\mcp\akseq_mcp.h` / `.cpp` | transport, JSON-RPC, job queue, tool table, serialization | this work; nothing else |
| `ui\mcp\akseq_debug_seams.h` | the entire application surface the server may call: **one interface, implemented by `MainWindow`** | this work |
| `ui\shell.cpp` (implementation of that interface) | resolve live state and drive the transport through the shell's own verbs | this work; **no widget internals are reached** |
| `ui\main.cpp` | `--mcp-port` flag, start/stop around the event loop | one small edit |
| `ui\CMakeLists.txt` | two source lines, `ws2_32` | one small edit |
| `core\include\akseq\play\player.h`, `core\src\play\player.cpp` | the cue ring | minimal and additive |

**Never touched:** `ui\io_dialogs.cpp` (2235 lines of hard-won modal work, per AGENTS.md §9), the
`ui\mcp\` server file is not allowed to `#include` any widget header except the seams header, and no
`.cmd` launcher is added (AGENTS.md §7).

---

## 3. Tool reference

Conventions that hold for every tool:

- A result is MCP-shaped: `content: [{type:"text", text:"<json>"}]`, with the payload JSON in that
  text. `isError` is true for a refused call, and the message names the reason. [B]
- Every tool's description in `tools/list` states **what it cannot do**; that text is normative. [B]
- `limit` is capped at **512** wherever it appears. [B]
- Byte arrays larger than 4 KiB are returned as `{size, sha256, preview}` rather than inline. [D]
- Any tool that could block longer than 5 s says so in its own description.

### 3.1 P1 — transport, state, trace

| tool | arguments | returns | cannot |
|---|---|---|---|
| `akseq_status` | — | playing/paused/stopped, song path + display name, format (**the driver registry's own generation name**: `VERSION_1_0` / `SNES AKAO V3` / `SNES AKAO V4` / `NES import` / `unknown`), tick, seconds, output frames, tempo (BPM + period), meter, loop state + loop ticks, master volume, mute/solo masks, bank name, audio-device status, MCP health (`running`, `port`, `uptime_s`, `requests`, `jobs`, `clients_active`, `clients_total`, `last_error`) | Not sample-accurate: the frame counter is read while the audio thread advances it, so two consecutive calls can report the same frame. It does not report *why* a transport is stopped. |
| `akseq_song_fingerprint` | `path` (optional; default the loaded song) | `path`, `size`, `sha256` of the source bytes, `sha256` of the flattened image, the decode digest, track count, `note_count` | A digest identifies a decode, not a sequence: two different byte images that decode identically share a decode digest. It says nothing about audio. |
| `akseq_snapshot` | `tracks` (optional list; default all) | transport block + per track: program (declared **and** sounding), articulation, volume/gain, pan, expression, transpose, tuning, current key, sounding voice indices with pitch and envelope level, active vibrato/tremolo depth + rate (Hz), mute/solo, ADSR fields, overlay/alternate voice, drum kit index | Per-track values are published **per rendered block**, so they can be up to one buffer behind the audio. It reports the track's *current* state, not a history — use `akseq_cue_log` for history. |
| `akseq_track` | `track`, `offset` (event index), `limit ≤ 512` | that track's decoded events, paged, each with byte offset, tick, opcode, mnemonic, category, key, duration, and the track's current state block | Reads the **decoded** sequence, not the live cursor: it cannot say which event the sequencer is about to apply. It is not a substitute for `--disasm` on a file (which reports termination and per-track endTick); use that for a whole-song verdict. |
| `akseq_load_song` | `path` | `ok`, resolved path, track count, title | Refuses non-existent paths and formats it does not know; refuses while a render is in flight. A successful load **replaces** the current song — there is no undo. |
| `akseq_play` / `akseq_pause` / `akseq_stop` | — | new transport state, tick, seconds | They use the same four verbs the transport buttons call (`transportPlayPause`, `transportStop`, …), so they cannot produce a state the UI cannot. `pause` does nothing when already stopped. |
| `akseq_seek` | exactly one of `tick`, `seconds` | landed tick/seconds | A seek is a **request the render thread applies** (`Player::seekToTick`); with no device rendering, the cursor does not move, and the tool reports that as `pending: true` rather than pretending it landed. Seconds are converted through the tempo map, so seeking past a tempo change is exact. It cannot seek past the song's declared window. |
| `akseq_set_loop` | `on` | loop state, loop start/end ticks | `on` is silently ineffective for a song with no counted loop (`Player::setLooping` refuses), and the tool reports the resulting state rather than the requested one. |
| `akseq_mute` / `akseq_solo` | `track`, `on` | resulting mute/solo masks | 64 tracks maximum (the mask is a `uint64_t`). A song with more simply cannot mute the extras. Solo is implemented by the shell's own mask logic, not by a second code path. |
| `akseq_panic` | — | songs stopped, voices released, reverb bypassed state | Not an undo: it stops playback and silences voices. It cannot restore a previous position. |
| **`akseq_cue_log`** | `since` (cursor), `limit ≤ 512`, `track` (optional) | `records[]` of `{frame, tick, track, kind: NoteOn\|NoteOff\|Volume\|Expression\|Pan\|Pitch\|Adsr\|Program\|Vibrato\|Tremolo\|Reverb\|Drum\|Overlay\|Alternate\|Noise\|PanLfo\|Tuning\|Tempo, voice, key, value, source_tick, source_opcode}`, plus `next_since`, `retained_from`, `aged_out`, `recording` | **This is what the sequencer intended**, not what the chip did (that is `akseq_spu_log`). Records older than the retained window are **skipped and counted in `aged_out`**, never silently dropped. Recording is only active while the server is enabled, so the log starts at enable time — a call cannot see cues from before the server started. On the very first call with no cursor, `aged_out` says how many already-retained records precede the returned window. |
| `akseq_spu_log` | `since`, `limit ≤ 512`, `voice` | `records[]` of `{frame, voice, kind: KeyOn\|KeyOff\|Pitch\|VolumeL\|VolumeR\|Adsr\|StartAddr\|LoopAddr\|Noise\|Reverb\|MainVolume\|...}` with the raw register values, plus the same cursor fields | No musical interpretation: a `Pitch` record carries the register value, which is exactly why it is trustworthy and exactly why it cannot be read without the bank's cycle length. It records writes our model made — a register the model never writes is absent, which is a finding, not a gap in the log. |
| **`akseq_why_silent`** | `track`, `from_seconds`, `to_seconds` | `verdict` (one of `no_note`, `note_ended`, `envelope_at_zero`, `voice_stolen`, `track_muted`, `release_finished`, `sample_missing`, `past_loop`, `silent_by_design`, `not_silent`) plus the evidence for it: the cue window, the voice's envelope levels over the window, the mute mask, the bank's articulation state | **A diagnostic, not a dump**: it reasons from the two logs plus the snapshot and only answers within the window asked about. It cannot say what the *intended* audio was — if the sequence itself contains no note, the verdict is `no_note` and that is the whole answer. It cannot distinguish "sample missing" from "sample present but all-zero" better than the bank reports. |
| `akseq_decode` | `path` | decoded track/event/note counts, per-track endTick and termination, id, ppqn, track bits | The same core decoder `psfinfo` uses, so the numbers **must** equal `psfinfo --disasm`'s summary (§7 keeps that honest). It does not print events — use `akseq_track` or the CLI. |
| `akseq_coverage` | `path` | model/reachable/gap bytes and the percentages | The measurement is the one `psfinfo --coverage` makes; this tool does not re-derive it and must not disagree with it. |
| `akseq_roundtrip` | `path` | encoded size, byte-exact verdict, first differing offset | Round-trips through the encoder, so it reports the encoder's behaviour, not the decoder's. A refusal names the event that could not be encoded. |
| `akseq_digest` | `path`, `expect` (optional) | the decode digest, and the comparison when `expect` is given | The digest's definition belongs to `psfinfo --digest`; this is the same function. It cannot tell *what* changed — only that the digest differs. |
| `akseq_bank` | `path` | per-articulation: start block, loop block, size, unity key, ADSR fields, and a hash of the sample bytes | Returns hashes rather than sample data, so it can prove two banks are identical and cannot show *how* they differ beyond the sizes and offsets. |

### 3.2 P2 — audio and UI

| tool | arguments | returns | cannot |
|---|---|---|---|
| `akseq_render` | `from_seconds`, `to_seconds`, `path` (out), `mute_mask`/`solo` | WAV path, frames, sample rate, per-window RMS, peak, and a pitch estimate | Renders offline through the same `Player`, so it is not "what the device played" — a device-only defect (underruns, resampling) is invisible to it. Deadline 60 s. |
| `akseq_analyze` | `path` (WAV) or `from/to` on the loaded song, `windows` | pitch trajectory (Hz + cents), RMS envelope, spectral centroid, onset frames, and the estimators' own confidence | Reuses the estimators in `tests/playback_window.cpp` and `tests/spu_frontend.cpp` — and those have **known limits**: docs/22 §3.1.1 records a zero-crossing pitch estimate that could not see a known octave change, which is why `Player::voicePitch` exists. An `analyze` pitch is evidence, not proof; when it disagrees with `akseq_snapshot`'s register pitch, the register wins. |
| `akseq_ab_render` | `patches[]` (byte patches: `{offset, bytes}`), `from_seconds`, `to_seconds` | both WAV paths, the structured diff: per-kind count deltas, first divergence frame, first divergence in each log | This is the method that settled slur-vs-legato by hand. It patches a **copy** and never the loaded song; it cannot patch the live sequence. `first_divergence` is the earliest frame at which the two logs differ, and a difference in *audio* without a difference in logs means the change was below the cue layer. |
| `akseq_oracle_trace` | `path` (a `.minipsf`/`.psf`), `require_akao` | key-on/key-off/pitch summary from the real driver: counts, first and last event per voice, detected AKAO version, and the raw JSONL path | Wraps `tools\psf_trace.ps1`; it therefore needs PowerShell and a PS1-format file. It returns **nothing usable for NES or SNES imports** — there is no equivalent repeatable hardware trace for those (§4.5 of the mission), and this tool says so rather than returning an empty success. It measures the game's driver, not our model; disagreement is a finding about us, not about the trace. |
| `akseq_screenshot` | `path` (optional), `crop` (optional x,y,w,h), `include_base64` | PNG path, pixel size, and optionally the bytes | A screenshot is evidence about *pixels*, not about state: it cannot prove a widget is interactive, unclipped, or on top. Use `akseq_ui_top_at` for that. |
| `akseq_ui_state` | — | selection (track, event), current tab and rail page, pane zoom/scroll, edit mode, dirty flag, undo depth, running driver, last status-bar string | Reads non-widget state only. It cannot report a value the shell does not hold. |
| `akseq_ui_geometry` | `object` (widget object name or a role name) | rect in window coordinates, visible, enablement, **clipped-by-parent** (parent rect vs own rect), and the widget class | Answers "is it drawn where it claims". Does not answer "is it painted": a widget can have a correct rect and paint nothing (AGENTS.md §6). `akseq_screenshot` is the other half. |
| `akseq_ui_top_at` | `x`, `y` | the object name and class of the widget that would receive a click there, plus the list of ancestors | The BPS `ui_hit` equivalent, for the class of defect this project has shipped: overlapping widgets with a green suite. It uses Qt's own hit-testing (`QApplication::widgetAt` / `childAt`), so it agrees with a real click by construction. |
| `akseq_ui_click` / `akseq_ui_key` / `akseq_ui_drag` / `akseq_ui_wheel` | target widget + coordinates/keys | what was sent, and **what changed**: the before/after of the state the widget owns | **In-process Qt events** (`QTest::mouseClick` / `QApplication::sendEvent`), not `PostMessage`. [M, docs/17 §17.9.21] `tools\smoke_app.ps1` drives the window with raw Win32 `PostMessage` at coordinates tuned for the *Win32* shell, so its clicks land on nothing and still report success — that is the false pass this tool exists to replace. These tools cannot prove the *user* could reach a control either: a disabled or covered control still receives a synthetic event. `akseq_ui_top_at` is the cross-check. |

### 3.3 P3 — bounded gates and declarative experiments

| tool | arguments | returns | cannot |
|---|---|---|---|
| `akseq_run_gate` | `name` (one of a fixed allow-list) | pass/fail, the failing assertion's own text, duration | Bounded to a named set of gates, because a tool that can run any process is not a debug seam. It cannot run a gate that needs a fixture the build did not have. |
| `akseq_experiment` | `patches[]`, `request` (a tool call to run on both sides) | both results and the diff | Generalizes `scratch\verify\patch_ops.py` into "patches + request → both sides + diff". It cannot change engine behaviour, only bytes. |

### 3.4 The client and the probe

- `tools\akseq_mcp_client.py` — **stdlib only** (the shape of `tools\psf_mcp_client.py`): spawn or
  connect, `initialize`, `tools/list`, `tools/call`, print JSON. It exists so a check, a script or a
  person can talk to the server without an MCP SDK. [D]
- `tools\akseq_mcp_probe.ps1` — the out-of-process acceptance check: start `akseq-qt.exe` with
  `--mcp-port <free port>`, wait for the readiness line, then run the transport round trip and exit
  non-zero on any failure. **No `.cmd`** (AGENTS.md §7). [D]

---

## 4. Deliberate limits, stated before the code exists

1. **The server never touches engine behaviour.** Tools observe. If a tool exposes a real defect, it
   is reported and fixed *as a defect*, with its own evidence — not by making the tool easier to write.
2. **Recording is off unless the server is on**, so an ordinary run is unchanged (the `--mcp-port 0`
   contract). The cost of the switch being on is one branch per cue and one per register write.
3. **The logs begin when the server starts.** A defect that happened before the tool was called is not
   in the log; the tools say so rather than implying a complete history.
4. **A wedged GUI thread produces an error, not a hang.** Every deadline names itself.
5. **The UI seam is one interface.** The server cannot reach widget internals, and the seam's
   implementation lives with the widgets it drives, not with the server. [B]
6. **Hash, don't ship.** Nothing returns a sample bank or a decoded array inline.
7. **No new shipped dependency.** If a Qt networking class is ever used instead of Winsock,
   `tools\package_dist.ps1` must ship the extra DLL in the same change. [D]

---

## 5. Diagnosis recipes

Each is a concrete call sequence an LLM (or a script) can run. "→" is a conclusion; if a step's
result does not match, the branch after it is where the diagnosis goes.

### 5.1 "This note cuts off early"

```
1. akseq_load_song {path}                      # know which revision you are diagnosing
2. akseq_song_fingerprint {}                   # record sha256 + decode digest for the report
3. akseq_play {};  sleep ~1 s
4. akseq_cue_log {since: 0, limit: 512}        # find the NoteOn for the frame in question
   → a NoteOff whose frame − NoteOn frame is less than the note's own duration
5a. akseq_snapshot {tracks: [T]}               # is another note starting on the same voice?
   → two tracks on one voice = a steal
5b. akseq_spu_log {since: <that frame>, voice: V}
   → a KeyOff earlier than the cue said, or a Volume/ADSR write at the same frame
6. If the cue says one thing and the register log another → the defect is in apply(), not the decoder.
   If the cue itself is early → the defect is in the cue timeline (hold arithmetic).
```
The count to watch is `Player::notesEnded` versus `notesTriggered` (`player.h:322-333`) — a slurred
pair must end once, and a test that only counts note-ons cannot see the difference.

### 5.2 "This track is silent"

```
1. akseq_status {}
2. akseq_why_silent {track: T, from_seconds: A, to_seconds: B}
   verdict tells you which of: no note in the window / note ended / envelope at zero /
   voice stolen / track muted / release finished / sample missing / past loop
3. If verdict == "track_muted": akseq_snapshot {}  (mute and solo masks)
4. If verdict == "no_note": akseq_track {track: T} — the decoded events are the evidence; the
   sequence contains no note, and no amount of playback will produce one.
5. If verdict == "sample_missing": akseq_bank {} — is the articulation's size zero?
6. Cross-check with akseq_cue_log {track: T}: a track with cues but no audio is a different defect
   from a track with no cues.
```

### 5.3 "The pitch is wrong by an octave"

```
1. akseq_snapshot {}                           # current key per track, and the register pitch of the voice
2. akseq_bank {}                               # the articulation's unity key and cycle length
3. akseq_analyze {from_seconds, to_seconds}    # measured Hz, plus the register pitch as the reference
   → register pitch says key K's rate, measured says half/double that = a rate or unity-key error
4. akseq_ab_render {patches: [{offset, bytes}]}  # if a byte patch in the sequence fixes it, the defect
                                                 # is in the decode, not the sample
```
`Player::voicePitch` exists precisely because a zero-crossing estimate could not see a known octave
change (docs/22 §3.1.1) — so when `analyze` and `snapshot` disagree, `snapshot` is the measurement.

### 5.4 "There is a click at note start"

```
1. akseq_cue_log {since: <frame>, limit: 64}   # what happens ON the note's frame?
   → Program/Volume/Adsr cues landing on the SAME frame as the NoteOn
2. akseq_spu_log {since: <frame>, voice: V}    # how many register writes in that one frame?
   → a VolumeL/R write not immediately preceded by a KeyOff/KeyOn pair = a step, not a declick
3. akseq_render {from_seconds: frame−0.05, to_seconds: frame+0.05, path} then akseq_analyze
   → a sample-level discontinuity (max |Δ| in the window) locates the click in time
4. akseq_ab_render with a patch that moves the Program cue one tick earlier:
   → if the click disappears, the defect is cue ordering within the frame
```
The cue order within a frame is load-bearing and documented in `player.h:499-575`; a click is the
audible form of getting it wrong.

### 5.5 "The loop repeats at the wrong place"

```
1. akseq_status {}                             # loop_start_tick / loop_end_tick / loop_count
2. akseq_play {}; wait past the loop point; akseq_cue_log {since: <last cursor>, limit: 512}
   → the frame of the first record after the wrap, and the tick it carries
3. akseq_snapshot {}                           # loop_count should have incremented exactly once per wrap
   → loop_count not incrementing = the wrap is being re-entered as a seek, not a loop
4. If the wrap tick is right but the audio is wrong, akseq_spu_log across the wrap:
   → voices are released and re-keyed on the same frame
```
`loopCount()` is counted rather than inferred for exactly this reason: two windows of a repeating song
correlate whether or not the loop ran, so audio similarity cannot prove it (`player.h:396-398`).

### 5.6 "Our render disagrees with the real driver"

```
1. akseq_oracle_trace {path, require_akao: true}   # the game's driver: key-ons, key-offs, pitches
2. akseq_cue_log {limit: 512}                      # ours, on the same song
3. Compare: first divergence in key-on COUNT, then in tick position, then in pitch register.
4. akseq_ab_render {} to test one hypothesis at a time — never two.
```
Both sides are needed and the oracle is the authority on what the game's driver did, not on what our
player should do: a disagreement is a finding about us (`tools\psf_trace.ps1`, docs/20 §20.8).

### 5.7 "The UI says one thing and does another"

```
1. akseq_ui_geometry {object: X}      # rect, visible, clipped-by-parent
2. akseq_ui_top_at {x, y}             # which widget would really receive this click
3. akseq_ui_click {object: X}         # in-process Qt event; returns what changed
4. akseq_ui_state {}                  # non-widget state after the click
5. akseq_screenshot {path}            # and LOOK AT IT (AGENTS.md §6)
```
This recipe exists because AGENTS.md records the failure it prevents: a control that reported correct
geometry while painting nothing, and a smoke test whose `PostMessage` clicks landed on nothing and
still reported success.

---

## 6. Phases and acceptance criteria

### Phase 0 — this document (deliverable before code)
Plan, tool reference, recipes. Committed first.

### Phase 1 — transport, state, trace
The P1 table above. Acceptance:

1. **`gate_mcp_transport`** (ctest): starts the app with `--mcp-port` on a free port, waits for the
   readiness line, round-trips `initialize`, `tools/list`, `akseq_status`; drives load → play → pause →
   seek → stop and asserts **the transport advanced** between two status calls; then asserts the server
   is **absent/inert without the flag** (nothing listening, no readiness line, and the process behaves
   identically). The check fails if the flag is ignored, if the server starts without it, or if the
   transport does not move.
   **The gate isolates itself from the machine's saved preferences.** It constructs the real
   `MainWindow`, and a user who switched the MCP seam on in Preferences has `mcpActive=1` saved — the
   window then starts a server *before* the "inert without the flag" assertions, and every
   `handleRpcForTest` call takes the dispatcher queue path and waits on the GUI thread that is blocked
   in the call. MEASURED 2026-10-28: that setting (`%APPDATA%\8Cetra\settings.txt`, `mcpActive=1`,
   `mcpPort=64413`) wedged the gate until its 45 s hard deadline. The test now sets
   `AKSEQ_SETTINGS_FILE` to a per-process file under `%TEMP%`; `settingsCandidates()` in `ui/shell.cpp`
   uses that one path for both read and write, so the gate measures the seam rather than the machine.
2. **`tools\akseq_mcp_probe.ps1` + `tools\akseq_mcp_client.py`** (stdlib only) run the same round trip
   from outside the process and exit non-zero on any failure.
3. **Cursor correctness**: a check that reads `akseq_cue_log` in two overlapping windows over a live
   run and asserts no duplicate and no missed record inside the retained ring, and that aged-out
   records are **reported** (`aged_out` non-zero) rather than silently dropped.
4. **Agreement**: the `akseq_decode` / `akseq_coverage` / `akseq_digest` numbers equal `psfinfo`'s on
   the same file — the discipline `tools\vgmref\mcp_check.py` already applies to its own surface.
5. Zero warnings under `/W4 /permissive-`, one build tree, no stray processes.

### Phase 2 — audio and UI
The P2 table. Acceptance: a click/drag/key through the seam changes the state it claims to change and
returns the difference; `akseq_ui_top_at` agrees with a real click; `akseq_ab_render`'s first
divergence frame is stable across two runs of the same inputs.

### Phase 3 — gates and experiments
`akseq_run_gate`, `akseq_experiment`. Acceptance: a deliberately failing gate returns its own failing
assertion, bounded in time.

### The §4 gap fixes (mission §4), each with a check that fails if reverted

| gap | check |
|---|---|
| `--disasm` silently printed 13.8 % of a song and exited 0 | `--disasm F` with no count prints every event and exits 0; `--disasm F 48` prints a `TRUNCATED` line and exits non-zero; reverted, case 2 exits 0 again |
| `--mml-spans` printed `FAIL` and exited 0 | [M] already fixed: the flag now exits 1 on a `FAIL` line (`ui/main.cpp:576`). The check is the exit code, and the underlying `overlaps=1143` remains a real defect, recorded as one |
| `signal_audit.py` not in ctest | `gate_signal_audit` runs the tool and fails with it |
| Qt ignores `PostMessage` clicks | `akseq_ui_click` injects **in-process** Qt events and reports what changed; the check asserts a state change that a `PostMessage` cannot produce |
| no repeatable NES hardware trace | recorded in docs/20 as an absence, with what recording it would take — deliberately not claimed as done |
| AGENTS.md's stale `ctest 55/55` | [M] 62 tests today; the rule is restated so it cannot go stale again, and `gate_mcp_transport` is added on top |

---

## 7. What is still unknown

| # | question | what would settle it |
|---|---|---|
| U-1 | Does `QTest::mouseClick` / `sendEvent` reach every control the way a real mouse does? It bypasses window-manager focus, so a control that only responds to a real click may appear healthy. | Drive the same control both ways (`akseq_ui_click` and a real click on a screenshot-verified coordinate) and compare the resulting state. |
| U-2 | Is `lastCue()` frame-accurate enough to align a cue with the audio, or does the block boundary lose up to one buffer of alignment? [C: the render thread applies cues in a chunk, so the published frame is the render's own frame counter, not the cue's scheduled frame] | Compare a cue's frame against the same event's position from `psfinfo --voice-trace` on the same song. |
| U-3 | Can the cue ring's publication be read safely by two clients at once? Two `akseq_cue_log` calls from different clients both advance the same cursor. | Decide whether the cursor is per-connection or global; per-connection needs a per-client ring view, which costs memory. Today: **global cursor with a reported `aged_out`**, which is honest and simple but means two clients interfere. |
| U-4 | `akseq_oracle_trace` needs `psf_trace.ps1`, which needs the third-party player checkout. Is that present on every machine that would run this? | [M] the tool lives outside the checkout by design (docs/20 §20.1); the tool must refuse with that sentence rather than fail obscurely. |
| U-5 | Does the register funnel cover **every** write the SPU model makes, or only the ones on the voice path? A missing funnel point would make `akseq_spu_log` quietly incomplete — the worst failure mode for this tool. | Diff the funnel's write count against a known-good render, and add an assertion that the count is non-zero for a song with notes. |
| U-6 | For NES/2A03 imports, is there any hardware-visible register trace we could record repeatably? | A headless Mesen 2 APU-write capture with a committed schema and digest. Not attempted this round; recorded as an absence in docs/20. |

Every claim of "done" in the round reports must name: which binary, which check, and what the check
would do if the change were absent (AGENTS.md §5).

---

## 8. What shipped, and what the checks measured

Written after the code, and kept separate from the plan above so the plan stays a specification rather than a
description. Every number here is a measurement, not an estimate.

### 8.1 Status against §6

| phase | state | evidence |
|---|---|---|
| Phase 0 — this document | **DONE** | committed `dddfcb0` before any code |
| Phase 1 — transport, state, trace | **DONE** | `ctest` **65/65** including `gate_mcp_transport` (**56 checks**); `tools\akseq_mcp_probe.ps1` **PASS (67 checks)**; zero warnings |
| Phase 2 — audio and UI | **DONE** | the ten P2 tools implemented in the shell seam; `akseq_render` on 101 The Prelude reports peak 6003, rms 2740 in its first window, i.e. audible |
| Phase 3 — `akseq_run_gate`, `akseq_experiment` | **PARTLY** | `akseq_run_gate` is IN (restricted to `gate_*` names so it cannot become an arbitrary command runner). `akseq_experiment` is **NOT implemented**: it is listed and refuses by name. |

### 8.2 The six §4 gaps

| gap | status | evidence |
|---|---|---|
| `--disasm` silently printed 13.8 % and exited 0 | **FIXED** | [M] `build-mcp\tools\psfinfo.exe`: no count → exit 0, 4570 lines, 0 TRUNCATED; `--disasm F 48` → **exit 4**, 14 TRUNCATED lines. Exit **4**, not 3: 3 already means "fixtures absent, run skipped" tree-wide, and overloading it would let a truncated dump read as a skip. |
| `--mml-spans` printed `FAIL` and exited 0 | **FIXED before this round** | [M] exits **1**. The underlying `overlaps=1143` is still genuinely violated and is recorded as a defect, not a pass. |
| `signal_audit.py` not in ctest | **FIXED** | `gate_signal_audit` (test #40) runs it. Its honest worth: the tool has no `sys.exit()`, so the gate cannot fail on an unconnected signal — it makes the audit RUN and puts the numbers in `LastTest.log`. It FAILS (not skips) when no interpreter is found. Measured: declared 48 / connected 42 / internal 3 / **unconnected 3**. The script also had a hardcoded absolute `ui` path, which made a moved checkout scan zero files and still exit 0; fixed. |
| Qt ignores `PostMessage` clicks | **FIXED** | `akseq_ui_click` / `_key` / `_drag` / `_wheel` inject **in-process** `QMouseEvent`/`QKeyEvent`/`QWheelEvent` through `QApplication::sendEvent`. Not Qt Test: linking it into the shipped exe would add a DLL `package_dist.ps1` does not ship. |
| no repeatable NES hardware trace | **DOCUMENTED** | docs/20 §20.11 records the absence, measured: `git ls-files scratch` is empty, so the FF3 JSONLs are remembered, not committed. |
| AGENTS.md's stale `ctest 55/55` | **FIXED** | AGENTS §7 is now a rule ("every test `ctest -N` lists, every `gate_` green") with a dated snapshot, because a count written in prose goes stale — it moved 62 → 64 → 65 within one round. |

### 8.3 Five defects the tools found in themselves

Recorded because each was invisible until a tool was exercised, and each looked like something else:

1. **`kvUint` emitted `"key"value` — no colon.** Every unsigned field was malformed JSON. A strict client
   dropped the whole `records` array while `next_since` (same emitter) still advanced, so the cursor moved
   and the records vanished. A whole class of fields silently lost.
2. **`akseq_stop` was the Space key's toggle.** Mapped onto `transportPlayStop`, stopping a *paused*
   transport STARTED it and reported success.
3. **Tracing was enabled before any Player existed**, so it was a no-op and a later load started with
   tracing off. The intent now lives on the window and is re-applied on load.
4. **The trace rings were inline `std::array` members** (~600 KB), and `Player` is constructed on the stack
   in several tests: `pause_resume`, `ff4_import` and `playback_window` all died with 0xC00000FD
   (STATUS_STACK_OVERFLOW) *before their first printf*. Now heap-allocated behind a `unique_ptr`, which also
   means an ordinary run allocates nothing.
5. **`akseq_render` produced silence** and `akseq_ab_render` reported "the image is 0 bytes":
   `MainWindow::flattened_` is the EDITOR's copy and is empty for a song that was merely opened. The seam
   now asks the file the shell opened.

### 8.4 New open questions

| # | question | what would settle it |
|---|---|---|
| U-7 | **`akseq_ui_click` on a `QAbstractButton` wedges the GUI thread permanently.** [M] The click returned only at the 60 s deadline, and every later tool call then timed out against a thread that never came back; clicks on a `QLineEdit` and a `QFrame` returned instantly, and `akseq_play` through the seam (the same underlying verb) is instant. So it is the button's `clicked` slot, not the audio path, and not the event synthesis. The tool now REFUSES a button unless the caller passes `"allow_buttons": true`, because a synthetic click is an action that runs a slot and a debug seam must not silently brick the application it is debugging. | A stack sample of the wedged GUI thread. Not taken this round, so the rail stands in place of the diagnosis. |
| U-8 | `akseq_run_gate` picks the first ctest tree it finds (`build-ui` before `build-mcp`), so on a machine with two configured trees it may run a gate built from older sources. | Pass the tree explicitly, or assert the tree's `CMakeCache.txt` mtime against the sources. |
| U-9 | The `%TEMP%` refusal (`Access is denied` creating a directory under it) is a property of this machine's profile path, not necessarily of another. The default output directory therefore lives beside the checkout, which assumes the checkout is writable. | Try `%LOCALAPPDATA%` as the first choice and fall back to the checkout. |

### 8.5 What an LLM should read first

§0.1 for the commands, §3 for the tool surface and each tool's **cannot** note, and §5 for the recipes.
§8.4 lists the things this document would otherwise imply are solved.

