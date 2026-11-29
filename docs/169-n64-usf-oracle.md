# N64 USF oracle — a recompiled USF player with headless state dumps and an MCP server

**Status: reference (dev-only tool) + round record.** Round 2026-11-08. Owner: `n64-oracle`
(task-4). Everything this document describes lives in gitignored scratch space
(`scratch/n64/oracle/`), is built from source on this machine, and is **never committed and
never linked into 8Cetra**. It exists to answer measured questions about the N64 audio family
that docs/165 (SM64), docs/166 (OoT/MM), docs/167/168 (import design/plan) and docs/170
(extraction/census) reason about.

The user's note that commissioned it:

> "There is no USF MCP oracle to look from, so your first order of business is to find a USF
> player on github that we can recompile and add MCP support to giving you access to all the
> player values that will help us be successful."

Evidence tags follow docs/README.md; in this document:

| tag | meaning |
|---|---|
| **[M]** | measured on this machine, with the exact command in the text or an artifact under `scratch/n64/oracle/logs/` |
| **[C]** | read from source (path:line cited) |
| **[?]** | unresolved / heuristic, listed so it is not silently assumed |

---

## 1. What an oracle is here, and what it can and cannot see

An oracle is an independent implementation whose state and output we can measure, so a decoder
or a playback law in this repo can be checked against something other than our own code. For
SNES the project already has the Mesen recipe (docs/48); for N64 there is no comparable
emulator-trace workflow, so the oracle has to be **the USF player itself**.

A USF/miniusf set is a PSF container (version `0x21`) holding a sparse retail ROM plus a
Project64 v1.4 save state (`scratch/n64/usf_spec.txt:42-69`). The player loads the ROM pages and
the save state and then runs the game's **own N64 code** — including the game's own sequence
player — on an emulated R/4300i, while the RSP audio microcode is replaced by a high-level
emulation (HLE) audio plugin (`audio_hle_main.c`, `audio_ucode1/2/3.c`). The resulting AI PCM is
the soundtrack.

That split is the whole design of this oracle, because it puts "player values" into three
different layers:

| layer | where it lives | how the oracle exposes it |
|---|---|---|
| **(a) game sequence player** — tempo, tick, channel/layer priority, envelope/ADSR state, current sequence position | **CPU code + RDRAM**, written by the game's own code | raw RDRAM reads (`usf.mem`), PC histogram (`--pc-hist`); not first-class modelled |
| **(b) RSP synthesis state** — per-voice ADPCM history, resample pitch, dry/wet envelope mix, volume ramp targets | the HLE audio plugin's command stream + RDRAM state blocks | **instrumented directly**: `commands`, `adpcm_events`, `resample_events`, `envmixer_events`, `voices_*`, `loop_events`, `loadadpcm_events` |
| **(c) audio output** | the AI DMA buffers in RDRAM | captured PCM, per-buffer statistics, WAV dump, FNV-1a checksum |

So the oracle does **not** claim to expose the sequence language itself (that is docs/165/166's
subject); it exposes the exact byte-level interface between the game's sequence player and the
RSP, plus the RSP synthesis state (a network of facts nobody else in this repo can currently
measure), plus the output waveform. §6 states precisely what is and is not exposed.

---

## 2. Candidate survey

All four candidates are read-only clones under `scratch/n64/oracle/src/candidates/` (scratch
only; nothing committed). Licences were read from the trees themselves, not from memory.

| candidate | commit cloned | what it is | licence evidence | build | verdict |
|---|---|---|---|---|---|
| **`derselbst/lazyusf`** | `17a078d3a8bb7762a33f1db4465f250947bca67a` (2022-04-29) | standalone CLI fork of kode54's lazyusf; **includes the USF/SR64 loader, psftag and the mupen audio HLE** | no top-level LICENSE file; **42 files** carry the **Project64 non-commercial** header ("for non-commercial purposes … without fee", `cpu.c:7-24`); `audio_hle.h:1-28` states **GNU GPL v2+** (mupen64 HLE, Hacktarux) and `audio_ucode1/2/3` are that HLE's implementation; `usf.c`/`main.c`/`psftag.c` untagged | CMake, but Linux-targeted: POSIX `open()/write()`, `mmap`, `cpuid` asm, recompiler asm | **chosen** |
| `kode54/lazyusf` | `9b135577743a344304814901b8b4bd68e9523e9b` (2014-04-07) | the original **library**: public `usf.h` API (`usf_clear`/`usf_upload_section`/`usf_render`), full RSP emulation + `rsp_hle/` | `COPYING` = CC0, but `rsp_hle/LICENSES` = **GPL v2** (Mupen64Plus-rsp-hle); core files = Project64 non-commercial | Makefile + qmake `.pro` + `prj/msvc/lazyusf.vcxproj` | strong fallback, **not needed**: it has no PSF/SR64 container parser (README: "requires a separate PSF format parser, such as my C psflib"); we would have had to write the `_lib`-resolving loader ourselves |
| `lucashpandolfo/audacious-usf-plugin` | `f8b4c875c977d929b2b7291e2b3a5b652f7bdf4f` (2025-08-08) | Audacious input plugin wrapping its own lazyusf copy | framework `COPYING` = BSD-style (Audacious developers); bundled `audio_hle.h` = GPL v2+ | autotools against the Audacious SDK | rejected: GUI-plugin host, no headless library API |
| `WACUP/in_usf2` | `13b7735ea57b46e4e35b69f5027e9226a57a0e0c` (2026-10-22) | Winamp/WACUP input plugin (`in_usf2`) | `LICENSE` = **GPL v2** | MSVC, but against the Winamp input-plugin ABI | rejected: plugin ABI, not a library; useful only as an HLE reference |

Decision: `derselbst/lazyusf` because the one thing we wanted to avoid re-writing is exactly the
PSF/SR64/`_lib` loader, and that fork already contains a complete, standalone one. It was copied
into `src/lazyusf-oracle` and instrumented; the loader (`usf.c` `LoadUSF`) is used **unmodified**,
which is why the oracle honours `_lib` recursion, `_enablecompare` and `_enableFIFOfull`
(`scratch/n64/usf_spec.txt:74-101`). Its recompiler is not built (MSVC cannot compile its GCC
inline assembly), so the oracle runs the **CPU interpreter** and the **RSP interpreter/HLE** only.

Licence consequence, stated once: this tree is GPL v2+/Project64-non-commercial third-party
code. It is a local development instrument. Do not commit it, do not ship it, do not copy its
source into `core/`, `ui/`, `tools/` or a test. The only artifact that may be cited by product
documentation is a measured number.

---

## 3. What was built

```
scratch/n64/oracle/
  src/lazyusf/                 pristine clone of derselbst/lazyusf (read-only reference)
  src/lazyusf-oracle/          instrumented copy actually built (14 files patched + 1 added)
  src/lazyusf-repro/           fork recreated from the pristine clone by the tool, for the
                               reproducible-build check
  src/candidates/{lazyusf,audacious-usf-plugin,in_usf2}/   other candidates, read only
  patchset/                    the exact 15 files that differ from the pristine tree
  harness/oracle.h             instrumentation API called by the fork
  harness/oracle.cpp           accumulator, statistics, JSON report, WAV writer
  harness/main.cpp             CLI harness: load → run N seconds → dump JSON
  harness/oracle_stubs.c       link stubs for the excluded x86 recompiler
  harness/oracle_cpp_stubs.cpp C++ stubs (MP3 from audio_ucode3mp3.cpp, not built)
  mcp/usf_oracle_mcp.py        MCP stdio JSON-RPC server exposing the harness
  tools/make_oracle_fork.ps1   recreate src/lazyusf-oracle from src/lazyusf + patchset/
  tools/compare_pcm.py         HLE-vs-RSP-reference PCM correlation tool
  CMakeLists.txt               library + harness build (interpreter-only)
  build/, build-repro/, build-repro2/   MSVC build trees (build/ is the one in use)
  logs/                        every build log and measurement cited below
  out/                         rendered JSON/WAV/RDRAM outputs
```

The pristine tree is kept so the instrumented copy can be diffed: the full unified diff is
`logs/lazyusf-oracle.patch` (15 files, 31 KB) and the same set of files is stored verbatim in
`patchset/` for one-command reproduction (§4). `tools/make_oracle_fork.ps1` copies the pristine
tree and overwrites exactly those files — no scripted line-editing.

### 3.1 The 15 patched files, and why

| file | change | why |
|---|---|---|
| `audio.c` | **replaced** the POSIX `.au`/libao/libFLAC output path with `oracle_audio_buffer()` + stop-on-target; AI register bookkeeping kept identical to upstream | the oracle never plays or writes through the obsolete path; it captures every AI DMA buffer |
| `audio_hle_main.c` | one hook per audio task and one per dispatched HLE command; honours `--force-ucode` | this is the byte-exact game→RSP command stream |
| `audio_ucode1.c` | hooks in `SETVOL`, `ADPCM`, `RESAMPLE`, `ENVMIXER`, `SETLOOP`, `LOADADPCM` (SM64 ABI1) | typed operand decoding for ucode1 |
| `audio_ucode2.cpp` | hooks in `ADPCM2`, `RESAMPLE2`, `SETLOOP2`, `LOADADPCM2` (OoT/Banjo ABI2) | OoT sets select this ABI; `ENVMIXER2` has no per-voice address → **not** hooked (§9) |
| `audio_ucode3.cpp` | hooks in `SETVOL3`, `ADPCM3`, `RESAMPLE3`, `ENVMIXER3`, `SETLOOP3`, `LOADADPCM3` (zelda ABI3) | kept for research/forced-ABI experiments; **no fixture in this round uses it** (§9) |
| `cpu.c` | `Int3` → `__debugbreak`; x87 rounding via `<float.h>` | MSVC |
| `interpreter_cpu.c` | `ORACLE_OPCODE_TICK()` (wall-clock safety limit) and `ORACLE_PC_SAMPLE()` (opt-in PC histogram) | safety + locating the game's audio thread |
| `interpreter_memory.c` | drop `<sys/mman.h>` include (unused there) | MSVC |
| `interpreter_ops.c` | `<fpu_control.h>` → `<float.h>` shim | MSVC |
| `main.h` | `PATH_MAX` fallback instead of `<linux/limits.h>` | MSVC |
| `memory.c` | `mmap`/`munmap` → one `malloc` chunk (same layout) | MSVC; interpreter needs no executable pages |
| `psftag.c` | one-line fix: Win32 `truncate()` is `void`, not `int` | MSVC |
| `rsp.c` | no `cpuid` asm, no recompiler build under `ORACLE_INTERPRETER_ONLY` | MSVC x64 has no GCC inline asm |
| `usf.c` | drop `<unistd.h>`/`usleep` in the unused seek path | MSVC |
| `oracle_fpu.h` | **new**: x87 `_FPU_RC_*` constants mapped to MSVC `_RC_*` | MSVC |

`usf.c`'s `LoadUSF()` (PSF parsing, SR64 sparse chunks, `_lib` recursion, tags) is **not**
modified. The instrumented fork is a dev build of someone else's player with added
observability; it is not a reimplementation.

### 3.2 Instrumentation API (`harness/oracle.h`, [C])

The fork calls only C functions from `oracle.h`; the accumulator (`harness/oracle.cpp`, C++)
turns them into the JSON report. Hook families:

* audio path — `oracle_audio_buffer()`, `oracle_audio_dacrate()`, `oracle_target_reached()`
* HLE dispatch — `oracle_hook_audio_task()`, `oracle_hook_ucode_dispatch()`
* typed voice events — `oracle_hook_setvol/adpcm/resample/envmixer_{begin,end}/loop/loadadpcm()`
* CPU/PC — `ORACLE_OPCODE_TICK()`, `ORACLE_PC_SAMPLE()`, `oracle_hook_pc_page()`
* dump — `oracle_write_json()`, `oracle_write_rdram()`, `oracle_print_summary()`

The ucode ABI tables (`audio_ucode1.c:903`, `audio_ucode2.cpp:1098`,
`audio_ucode3.cpp:777`) are what the report's `commands[].name` field is labelled from.

---

## 4. Exact reproducible build

Toolchain on this machine **[M]**:

| tool | version / path |
|---|---|
| MSVC | 19.51.36260 for x64 — `C:\Program Files\Microsoft Visual Studio\18\Community\VC\Tools\MSVC\14.51.36231\bin\Hostx64\x64\cl.exe` |
| CMake | 4.3.1-msvc1 — `C:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe` |
| generator used | `Visual Studio 18 2026` / `-A x64` |
| git | 2.40.0.windows.1 |

No `.cmd`/`.bat` is used, no binary is downloaded, no emulator window is opened, nothing with a
Mark-of-the-Web is executed — every byte of the player is compiled here from the cloned sources.

```powershell
# 0. work area
$root = 'C:\AI_Work\Akao_Sequencer\scratch\n64\oracle'
Set-Location $root

# 1. pristine clone (only needed once)
git clone --depth 1 https://github.com/derselbst/lazyusf src\lazyusf
# verified HEAD 17a078d3a8bb7762a33f1db4465f250947bca67a

# 2. recreate the instrumented fork from the pristine clone + patchset/
powershell -NoProfile -ExecutionPolicy Bypass -File tools\make_oracle_fork.ps1
#  -> "recreated instrumented fork at ...\src\lazyusf-repro"
#     "overwritten files: audio.c, audio_hle_main.c, ... oracle_fpu.h, psftag.c, rsp.c, usf.c"

# 3. configure + build (Release, interpreter only)
$cmake = 'C:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
& $cmake -S $root -B "$root\build" -G "Visual Studio 18 2026" -A x64
& $cmake --build "$root\build" --config Release --parallel

# 4. smoke test
& "$root\build\Release\usf-oracle.exe" `
  'C:\AI_Work\Akao_Sequencer\Mario64N64\02 Title Theme.miniusf' `
  --seconds 1 --json "$root\out\smoke.json"
# observed: ucode=ucode1/mario sr=32006 frames=32240 dur=1007.3ms wall≈17ms
#           cmds=12664 tasks=58 voices=12 audio_fnv=a67e4c6b6ea53cbb   [M]
```

Observed build output **[M]** (`logs/build-9.log`, `logs/build-10.log`, and the from-scratch
reproduction runs):

```
  usf-oracle.vcxproj -> ...\scratch\n64\oracle\build\Release\usf-oracle.exe
```

Reproducibility check **[M]**: the whole recipe was re-run from the pristine clone into a fresh
tree (`src/lazyusf-repro`) and a fresh build tree (`build-repro2`):
`logs/fork-recreate.txt`, `logs/build-repro2-configure.log`, `logs/build-repro2.log`,
`logs/repro-smoke.txt`. The recreated build renders the same input to the **same**
`audio_fnv=a67e4c6b6ea53cbb`, which is also the value from the original `build/` binary
(`out/repro_smoke.json` vs `out/sm64_title_1s.json`) — the pipeline is deterministic **[M]**.

Also re-run completely clean into `build-repro/` (same source tree): `logs/build-repro.log`.

### 4.1 Why the build is interpreter-only

Upstream's CMakeLists targets GCC/Unix and builds an x86 CPU/RSP recompiler plus a POSIX output
path. MSVC cannot compile the recompiler's GCC inline assembly, and none of the POSIX I/O is
needed for a headless dumper. The oracle therefore builds the **interpreter** subset and stubs
the handful of recompiler symbols the core still references at link time
(`harness/oracle_stubs.c`, `harness/oracle_cpp_stubs.cpp`; `logs/build-{1..9}.log` record the
link-error-driven discovery of that symbol set). `ORACLE_INTERPRETER_ONLY` also removes the
`cpuid` asm from `rsp.c`. Performance is still 15–63× realtime (§8), so nothing was lost.

---

## 5. Harness CLI

`build/Release/usf-oracle.exe <file.miniusf> [options]` — loads a set (resolving `_lib`), runs
the emulated game, renders exactly the requested amount of AI audio, writes a JSON state report.

| option | meaning |
|---|---|
| `--seconds N` | seconds of AI audio to render (default 2.0) — stops after the AI has produced ≥ N seconds |
| `--samples N` | stop after N stereo sample frames (overrides `--seconds`) |
| `--json PATH` | report path (default `usf-oracle.json`) |
| `--wav PATH` | also write the captured PCM as 16-bit stereo WAV (rate = the game's actual AI rate, e.g. 32006 Hz) |
| `--rdram PATH` | also write the final RDRAM image (raw; 4 MiB for both fixture sets) |
| `--pc-hist` | sample the interpreter PC every 2048 instructions (histogram of `PROGRAM_COUNTER>>12` pages, top 64) |
| `--rsp-interp` | run the **real RSP microcode** instead of the HLE audio plugin — accurate reference path; no HLE state/commands |
| `--force-ucode N` | research aid: override the HLE ABI detection (1/2/3); no audio-ABI guessing |
| `--no-pcm` | statistics/checksum only (no PCM retained) |
| `--max-events N` | cap recorded HLE command events (default 250000) |
| `--wall-limit S` | abort a run after S seconds of wall clock (default 120; safety net) |
| `--quiet` | suppress the one-line summary |

Exit codes: `0` success, `2` usage, `3` load/allocate failure, `4` report write failure.
Input paths are ordinary filesystem paths; the fixtures are read-only user data and are never
written to.

The report (`oracle_write_json`, `harness/oracle.cpp`) is a single JSON object:

| key | contents |
|---|---|
| `usf` | path, all PSF tags (`title/game/artist/genre/year/copyright/length_ms/fade_ms`), `enablecompare`, `enableFIFOfull`, `rdram_size`, detected `ucode`/`ucode_id` |
| `run` | sample rate, target/produced sample frames, duration ms, wall ms, `speed_realtime`, AI buffer count, `stop_reason` (`sample-target`/`emulation-stopped`/`wall-limit`) |
| `audio` | per-run PCM totals: `checksum_fnv1a64` over all AI bytes, per-channel peaks, RMS, DC, zero crossings, clipped samples, `pcm_captured`, and a `frames` timeline — **one entry per AI DMA buffer** (`i`, sample offset `at`, `n` frames, RDRAM `addr`, buffer `fnv`, min/max, RMS, active voices at that point) |
| `tasks` | one entry per audio RSP task: sample offset, detected ucode id, `data_ptr`/`data_size` (the game's command list), `output_buff`, `ucode_data` |
| `commands` | one entry per dispatched HLE command pair: sample offset, ucode, opcode index, name, `inst1`/`inst2` (hex strings) |
| `setvol_events`, `adpcm_events`, `resample_events`, `envmixer_events`, `loop_events`, `loadadpcm_events` | **typed** events: decoded operands with sample offsets (§6) |
| `voices_mixer`, `voices_adpcm` | per-voice **state-block tables**: address, event count, last activity, and latest/aggregate synthesis state |
| `state_strides` | adjacent-address deltas between state blocks — a quick structure-inference aid |
| `pc_histogram` | optional sampled PC pages (top 64) |
| `oracle` | producer/version marker |

Example: 1 s of SM64 title theme produces `out/sm64_title_1s.json` (1.8 MB) and
`out/sm64_title_1s.wav` (129 KB); 5 s of OoT title theme produces a 6.7 MB JSON because the
event arrays grow linearly with note count.

---

## 6. What player values are exposed (and what is not)

### 6.1 Exposed, measured examples

The operand semantics are read out of the HLE handlers **[C]**: `audio_ucode1.c` (`SETVOL`,
`ADPCM`, `RESAMPLE`, `ENVMIXER`) and `audio_ucode2.cpp` (`ADPCM2`, `RESAMPLE2`). Examples from
SM64 Title Theme, first audio task at sample offset 320 (`out/sm64_title_hle_3s.json`) **[M]**:

* **command stream** — first ten HLE commands: `UNKNOWN 0x07000000/0x00000000`, `SETBUFF
  0x08000740/0x00000140`, `LOADBUFF 0x04000000/0x001D8E00`, … `MIXER 0x0C00AFFF/0x07400740`,
  `INTERLEAVE 0x0D000000/0x04C00600`. In 3 s: 42,064 commands (SETBUFF 19,441; LOADBUFF 4,337;
  SETVOL 3,015; ADPCM 2,901; RESAMPLE 2,901; ENVMIXER 2,901; LOADADPCM 2,191; SAVEBUFF 2,124;
  DMEMMOVE 688; MIXER 688).
* **notes / sample playback** — `ADPCM` events give the **RDRAM address of the 32-byte VADPCM
  header** and the decoded sample count: e.g. `(at=320, flags=0x01=A_INIT, sample_addr=1935296
  (0x1D87C0), count=352, out_dmem=384)`, then the same addresses with `flags=0x00` for the
  continue pass. First eight events pair (A_INIT, count 352/160/192/96) with
  (continue, 320/160/160/96).
* **pitch** — `RESAMPLE` events give the fixed-point pitch and the per-voice ADPCM state block:
  `(at=320, flags=0x01, pitch_fp16=77934 → ratio 1.189178, state_addr=1935328 (0x1D87E0))`, and
  0.530304 / 0.630646 / 0.315308 for the next three voices. `levels` above 1.0 are normal (the
  sequence plays a sample faster than its base rate).
* **envelope / volume / pan / reverb-send** — `ENVMIXER` events for ucode1 give the exact values
  the HLE is about to use for that voice: `wet` (reverb send), `dry`, source volumes, ramp
  targets and ramps, e.g. `(state_addr=0x1D8800, wet=0, dry=32767, trg_l=1024, trg_r=1024,
  ramp_l=30784, ramp_r=30784)`; a later voice shows `trg_l=2304, trg_r=1792, pan=-0.125`, and the
  full table in `voices_mixer` exposes `pan = (trg_r−trg_l)/(|trg_l|+|trg_r|)`.
* **per-voice state blocks** — SM64: 11 mixer blocks and 11 ADPCM blocks in 3 s, each with
  `events`, `last_at`, latest pitch range, dry/wet and ramp targets (`out/sm64_title_hle_3s.json`
  → `voices_*`; human-readable copy in `logs/evidence.md`). Measured structure **[M]**:
  adjacent mixer blocks are **400 bytes apart** (`state_strides`), the ADPCM state block for the
  same voice is exactly mixer−0x20, and for ucode1 the VADPCM header sits at ADPCM state−0x20 —
  i.e. per-voice state is `[32-byte VADPCM header][0x20 ADPCM state] … [mixer state]` inside a
  0x190-byte stride. The exact SM64 `Note` semantics of that stride belong to docs/165; the
  oracle supplies the measured addresses and deltas.
* **soundfont/codebook/loop** — `LOADADPCM` events expose the VADPCM codebook addresses and
  entry counts (OoT 5 s: 2,145 such loads; e.g. `table_addr=1861528/1862104, count=4`);
  `SETLOOP` events expose loop addresses (OoT 5 s: 9). SM64 title theme emits **0** `SETLOOP`
  commands in 3 s — how ABI1's engine expresses loop points in that set is **[?]** and a
  question for docs/165, not an oracle claim.
* **audio output** — per-AI-buffer timeline plus WAV: e.g. SM64 3 s, 173 AI buffers (171 of 560
  samples, two of 160 at start), 96,080 stereo frames, `audio_fnv= d759924ee5cf1ab5`, peak
  L[-15353,14183] R[-12577,13871], RMS 2675.6/2849.9.

### 6.2 Not first-class exposed (and how to reach it)

| not exposed | why | how to get at it |
|---|---|---|
| sequence tempo / tick / sequence position, channel priority, layer stack | these live in the **game's CPU code** (the real sequence player), which the HLE does not model; docs/165/166 decode them from the sequence data | `usf.mem` gives the emulated RDRAM after the run; `--pc-hist` finds the audio-thread PC pages; later increments can add a per-game structure decoder on top of `usf.mem` |
| game-side ADSR/envelope fields | same layer; the HLE only sees the **RSP-side** envelope mix (`Env_Dry`/`Env_Wet`/ramps) | `usf.mem`; docs/166's channel/layer/envelope model defines what to look for |
| OoT per-voice `ENVMIXER2` state | ucode2's `ENVMIXER2` mixes from the shared `env[8]` set by `ENVSETUP1/2`; it has **no per-voice state address**, so there is nothing to key a table on (`audio_ucode2.cpp:540-571`) | OoT sets do expose `ADPCM2` sample addresses and `RESAMPLE2` pitch/state blocks; to add envelope state, hook `ENVSETUP1`/`ENVSETUP2` in the fork (concrete next step in §10) |
| ucode3 (zelda) values on the local fixtures | both fixture sets select ABI2 (`ucode2/banjo`), never ABI3 — see §8.3; ucode3 hooks exist but are exercised only by `--force-ucode 3`, which is **wrong for these sets** | a set whose `ucode_data[0] != 1` would select ucode3; the hooks are ready |
| audio above the HLE (hardware-accurate RSP) | HLE is an approximation — measured in §8.2 | `--rsp-interp` renders the **real RSP microcode** as the reference (PCM only, no state tables) |
| N64 CPU registers / per-instruction trace | only a PC-page histogram is collected, and only with `--pc-hist` | add a register snapshot hook in `interpreter_cpu.c` if a later increment needs it |

---

## 7. MCP server

`mcp/usf_oracle_mcp.py` implements a minimal **MCP stdio JSON-RPC 2.0** server (one JSON object
per line, no Content-Length framing), answering `initialize`, `notifications/*`, `ping`,
`tools/list`, `tools/call`, and returning empty `resources/list`/`prompts/list`. Each tool call
runs the deterministic harness (caching per input+seconds+mode in-process) and answers from the
emitted JSON, so the MCP path is a thin, transparent wrapper over the measured artifact — not a
second implementation.

Tools (input schemas are generated in `tool_defs()`, `mcp/usf_oracle_mcp.py:250-380`; all take
`path`, optional `seconds`, optional `mode` ∈ `{"hle","rsp"}`):

| tool | what it answers |
|---|---|
| `usf.load` | metadata (title/game/length), detected `ucode`, AI sample rate |
| `usf.run` | run + audio summary: duration, speed, sample count, FNV checksum, peaks/RMS/DC, task/command/voice counts |
| `usf.state` | full snapshot: summary + per-voice mixer/ADPCM tables + AI frame timeline head/tail |
| `usf.channels` | per-channel: state-block addresses, dry/wet, L/R ramp targets, pan, pitch min/max/avg |
| `usf.players` | ucode, audio-task descriptors + command-list size histogram, command histogram, VADPCM codebook addresses, loop addresses, sample-address range, `state_strides` |
| `usf.notes` | note timeline: VADPCM sample address, decoded count, resample pitch ratio, ADPCM state address, A_INIT/loop/note-on flags (ordered ADPCM↔RESAMPLE pairing — heuristic) |
| `usf.commands` | raw command trace with timestamps, optional `name` substring filter |
| `usf.render` | writes a 16-bit stereo WAV and returns path + audio stats |
| `usf.mem` | raw RDRAM window after the render (`addr`, `len` ≤ 65536, `format` hex/u16/u32) — the route to the game's CPU-side player state |

Measured examples of answers are in `logs/evidence-mcp.md`; e.g. `usf.channels` on SM64 gives
`mixer_state_addr=0x1D84E0, adpcm_state_addr=0x1D84C0, trg_l=9472, trg_r=8192, pan=-0.0725`;
`usf.mem(addr=1934528, len=64, format=u16)` returns the same ADPCM state block that the
`RESAMPLE` instrumentation wrote.

### 7.1 Tested over stdio

`mcp/test_mcp_stdio.py` spawns the server exactly as an MCP client would, sends
`initialize` / `notifications/initialized` / `tools/list` / six `tools/call` requests, and
validates the responses **[M]** (`logs/mcp-stdio-test.txt`):

```
ok   initialize -> serverInfo.usf-oracle
ok   tools/list -> ['usf.load','usf.run','usf.state','usf.channels','usf.players',
                    'usf.notes','usf.commands','usf.render','usf.mem']
ok   usf.load -> Super Mario 64 / ucode1/mario
ok   usf.run -> 499.906 ms
ok   usf.channels -> 3 channels
ok   usf.mem -> 16 bytes @0x800
ok   second set -> The Legend of Zelda: Ocarina of Time (v1.0)
ok   usf.commands filter -> 2 ENVMIXER
stdio JSON-RPC test: PASS
```

`python mcp\usf_oracle_mcp.py --self-test` additionally exercises every tool through the same
in-process wrappers (11/11 checks pass; §8.4).

### 7.2 Registering it in DSH — **registered 2026-11-12**, and the exact snippet

**Status change.** The user's instruction of 2026-11-12 — *"remember we have a usf MCP we can use as
oracle. Please add it to the list of tools if it isn't added already"* — was carried out: the row below
was added to the desktop profile's `cordis.patch.yml`, the profile hot-reloaded, and the model now sees
the nine tools as `mcp__usf-oracle__usf_load`, `…_run`, `…_state`, `…_channels`, `…_players`,
`…_notes`, `…_commands`, `…_render`, `…_mem` (the runtime appends a short hash to each name). The
server's own `--self-test` is 11/11 and `mcp/test_mcp_stdio.py` is the transport proof. Nothing about the
licence/limits below changes: the server and the player it drives live in gitignored scratch and are
dev-only. On a tree where the oracle was never built the stdio probe simply fails and the rest of the
profile loads unchanged (no `failOnStartupError`). A restart of the harness is what re-reads the profile
on a clean start, so a session that predates the edit keeps its old tool list until it is restarted.

DSH plugins are configured in the profile's `cordis.patch.yml` (here:
`C:\Users\I'm Mat Man\.dsh\profiles\desktop\cordis.patch.yml`). Each MCP server is one
`@deepseek-ai/dsh-mcp-client` entry; the model then sees the tools as
`mcp__<serverName>__<rawName>` (e.g. `mcp__usf-oracle__usf_run`). Add:

```yaml
- id: mcp-usf-oracle
  name: '@deepseek-ai/dsh-mcp-client'
  config:
    serverName: usf-oracle
    transport: stdio
    command: python
    args: ['C:/AI_Work/Akao_Sequencer/scratch/n64/oracle/mcp/usf_oracle_mcp.py']
    cwd: 'C:/AI_Work/Akao_Sequencer/scratch/n64/oracle'
    toolCallTimeoutMs: 300000
```

(`transport` `stdio` and `serverName` are required; the accepted field set is
`@deepseek-ai/dsh-mcp-client`'s README, extracted to `logs/dsh-mcp-client-README.md`.
A stdio probe process is started first by the client; the server exits cleanly on EOF, so the
probe is harmless. Use `failOnStartupError: true` if a missing server should block startup.)

This round deliberately does **not** edit the profile: the deliverable is the working server and
the exact snippet. Registration is a five-line change when the Lead wants the oracle live.

---

## 7a. Wiring the server into another harness

The server is **one Python file with no dependencies beyond the standard library**, and it finds the harness by
its own path (`sys.path.insert(0, dirname(HERE))`), so a client can spawn it from **any working directory**. No key,
no network, no install step — the only prerequisite is the built harness (`build/oracle.exe`, §4).

### 7a.1 The one invariant

Every client below is just a different way of saying:

```
spawn:   python  <abs>/scratch/n64/oracle/mcp/usf_oracle_mcp.py
stdio:   newline-delimited JSON-RPC 2.0, one object per line, no Content-Length framing
stdout:  protocol only (the server writes nothing else there)
stderr:  free for diagnostics
lifetime: the server reads stdin until EOF and exits cleanly (a startup probe is harmless)
```

Use an **absolute path** to the script and to Python (`python` must resolve on the client's PATH; on Windows the
launcher is `python.exe`, on macOS/Linux `python3`). Because `cwd` is not required, a client whose config only
accepts `command`/`args` still works — the `cwd` line in the DSH snippet below is belt-and-braces.

### 7a.2 What the server answers

`initialize` → `protocolVersion "2024-11-05"`, `capabilities: {tools: {}}`, `serverInfo "usf-oracle" 2.0.0`.
Also implemented: `ping`, `tools/list`, `tools/call`, `resources/list` (empty), `prompts/list` (empty);
`notifications/*` are consumed and produce no reply.

Three tools (the audio-only rebuild; §7 lists the nine the instrumented build had):

| tool | arguments | returns |
|---|---|---|
| `usf.load` | `path` | the rip's tags (`title`, `game`, `_lib`, `length`, …), `variant`, `bytes`, `sections` |
| `usf.run` | `path`, `library?`, `seconds?` (5), `full_rom?` | the audio summary: `rate`, `channels`, `frames`, `peak`, `rms`, `dc`, `fnv1a`, `ok`, `log`; a silent render adds `note` |
| `usf.render` | the same, plus `out?` | as `run`, and keeps the WAV (`out`, default `out/mcp-<song>.wav`) |

A successful call returns one `content` block of `type: "text"` whose **text is a JSON string** — a client that
shows raw text will show JSON, not a table. A refused call returns `isError: true` with the reason in the same
shape (e.g. a missing harness, an unreadable rip, or lazyusf's "not generating any samples" for a Conker rip).

### 7a.3 A transcript to test any client with

```json
{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2024-11-05","capabilities":{},"clientInfo":{"name":"probe","version":"1"}}}
{"jsonrpc":"2.0","method":"notifications/initialized"}
{"jsonrpc":"2.0","id":2,"method":"tools/list","params":{}}
{"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"usf.run","arguments":{"path":"C:/AI_Work/Akao_Sequencer/goldeneye64/101 Dam.miniusf","library":"C:/AI_Work/Akao_Sequencer/goldeneye64/NUS-NGEE-USA.usflib","seconds":3}}}
```

```powershell
cd C:\AI_Work\Akao_Sequencer\scratch\n64\oracle
Get-Content probe.jsonl | python mcp/usf_oracle_mcp.py    # one JSON line out per reply
python mcp/test_mcp_stdio.py                              # its own 4-check self-test
```

### 7a.4 Ready-to-paste configs

**DSH** (`~/.dsh/profiles/<profile>/cordis.patch.yml`) — this repository's own client:

```yaml
- insert:
    - id: mcp-usf-oracle
      name: '@deepseek-ai/dsh-mcp-client'
      config:
        serverName: usf-oracle
        transport: stdio
        command: python
        args: ['C:/AI_Work/Akao_Sequencer/scratch/n64/oracle/mcp/usf_oracle_mcp.py']
        cwd: 'C:/AI_Work/Akao_Sequencer/scratch/n64/oracle'
        toolCallTimeoutMs: 300000
```

**Claude Code** — project-scoped `.mcp.json` in the repository root, or the CLI:

```json
{"mcpServers": {"usf-oracle": {"command": "python",
  "args": ["C:/AI_Work/Akao_Sequencer/scratch/n64/oracle/mcp/usf_oracle_mcp.py"]}}}
```

```bash
claude mcp add usf-oracle -- python "C:/AI_Work/Akao_Sequencer/scratch/n64/oracle/mcp/usf_oracle_mcp.py"
```

**Claude Desktop** (`claude_desktop_config.json`, `mcpServers` object) — same `command`/`args` pair as above.

**Cursor** (`.cursor/mcp.json`) and **Windsurf** — the same `mcpServers` object with `command`/`args`.

**VS Code / Copilot** (`.vscode/mcp.json`) — note the key is `servers`, and the entry states its transport:

```json
{"servers": {"usf-oracle": {"type": "stdio", "command": "python",
  "args": ["C:/AI_Work/Akao_Sequencer/scratch/n64/oracle/mcp/usf_oracle_mcp.py"]}}}
```

**Codex CLI** (`~/.codex/config.toml`):

```toml
[mcp_servers.usf-oracle]
command = "python"
args = ["C:/AI_Work/Akao_Sequencer/scratch/n64/oracle/mcp/usf_oracle_mcp.py"]
```

**Gemini CLI** (`~/.gemini/settings.json`):

```json
{"mcpServers": {"usf-oracle": {"command": "python",
  "args": ["C:/AI_Work/Akao_Sequencer/scratch/n64/oracle/mcp/usf_oracle_mcp.py"]}}}
```

**Continue** (`config.json`, a list under `mcpServers`) and **Cline** (`cline_mcp_settings.json`) — the same
`command`/`args` pair, as a named entry.

macOS or Linux: substitute `/Volumes/Akao_Sequencer/...` (or wherever the checkout lives) and `python3`. Keep the
JSON escaping in mind: a Windows path needs **forward slashes or doubled backslashes** inside JSON.

### 7a.5 Gotchas that cost a debugging session

* **`python` must exist on the client's PATH.** A GUI client launched from Finder/Explorer often has a shorter
  PATH than a shell; give its config the absolute interpreter path if the server "cannot start".
* **stdout is the protocol.** Anything the harness prints goes to the same pipe: `oracle.exe`'s chatter is
  captured by the CLI and returned inside the tool's `log` field, so it never corrupts the stream — but a
  `print()` added to `usf_oracle_mcp.py` would.
* **The harness is a separate artifact.** `usf.run` returns `ok:false` with a sentence naming
  `build/oracle.exe` when the §4 build has not been done on that machine. It does not need rebuilding per session.
* **Conker rips need compare mode, and now get it.** The harness used to run lazyusf's HLE audio path only, because
  it reads the PSF container itself and never looked at the `_enablecompare` tag; that is why the Conker rips were
  written off as unplayable. Compare (full RSP-microcode emulation) is now the default and they render — peak
  22,872 / 9,092 / 16,113 / 2,469 on four rips (docs/220 §6b's correction). `USF_ORACLE_HLE=1` forces the old path.
  Their save states still hold the player STOPPED, so whether the audio is the song or the game's other sources is
  an A/B question, not a settled one.
* **Banjo-Tooie rips needed a different CORE, and now have one.** The kode54 core starts no audio task for them in
  either mode, with or without the retail ROM wrapped as a base section (6 rips sampled, all 6 failed), and that
  verdict stood until 2026-11-29. **lazyusf2** — derselbst's converter built on mupen64plus-derived emulation —
  renders the same rips: `an evil plan.miniusf` gives real audio (peak 13,205, RMS 2,448 at 6 s; the raw dump's
  per-2-second RMS runs 0.065-0.085 from the first second). It is installed at
  `scratch/n64/oracle/lazyusf2/dumpresampled.exe` (built with the MSYS2 UCRT64 toolchain from
  `scratch/conker/ref/usf/lazyusf2`, DLLs beside it) and `usf_oracle.render()` **falls back to it automatically**
  whenever the primary harness reports "not generating any samples". The CLI, the GUI and the MCP server all get it,
  because they share `render()`; the summary names the backend, so a fallback is never invisible. GoldenEye still
  renders on the primary core (peak 13,008 at 4 s, unchanged) and Conker on it in compare mode (peak 22,872).
* **Renders are fast** (six seconds of GoldenEye audio in ~0.15 s), so a 5–10 s default `seconds` is cheap; a
  `toolCallTimeoutMs` of five minutes is generous, not necessary.
* **The six state/RDRAM tools are absent** (`usf.state`, `usf.channels`, `usf.players`, `usf.notes`,
  `usf.commands`, `usf.mem`): they need the instrumented lazyusf fork, which is not on disk (§10a). A client that
  lists the tools will see three.

### 7a.6 Adding a tool

Three edits in `mcp/usf_oracle_mcp.py` — no build, no protocol code: an entry in `tool_defs()` (name, description,
`inputSchema`), a branch in `call_tool()` returning a JSON-serializable dict, and — if it is a new capability —
the measurement behind it in `usf_oracle.py` so the CLI and the window can use it too. The framing, error
wrapping and `content` shape are handled once, by `main()`.

---

## 8. Validated runs [M]

All commands below were run from `scratch/n64/oracle` against the user's read-only fixtures
(`Mario64N64/`, `Zelda64N64/`). Every render is deterministic (§4) — re-running a command gives
the same checksum.

### 8.1 A working SM64 set and a working OoT set

```powershell
$exe = 'scratch\n64\oracle\build\Release\usf-oracle.exe'
& $exe 'Mario64N64\02 Title Theme.miniusf' --seconds 3 `
       --json out\sm64_title_hle_3s.json --wav out\sm64_title_hle_3s.wav
# ucode=ucode1/mario sr=32006 frames=96080 dur=3001.9ms wall=47.6ms speed=63.08x
# cmds=42064 tasks=172 state blocks: mixer=11 adpcm=11 audio_fnv=d759924ee5cf1ab5

& $exe 'Zelda64N64\01 Title Theme.miniusf' --seconds 5 `
       --json out\oot_title_hle_5s.json --wav out\oot_title_hle_5s.wav
# ucode=ucode2/banjo sr=32006 frames=160160 dur=5004.1ms wall=130.7ms speed=38.27x
# cmds=52646 tasks=286 adpcm state blocks=9 audio_fnv=32d413092a1340af
```

The OoT title theme is famously a long fade-in: at 1 s the peak is only 12 (silence floor), at
2 s peak 12, at 5 s peak 3,613 and RMS 581.2 — **the audio is present but the measurements only
become useful after ~2–3 s**, which is why MCP defaults to 2 s and OoT validation above uses 5 s.

12-set matrix (2 s each, HLE, `logs/matrix-1.txt`): every input exits 0 and produces the
requested duration — six SM64 sets all `ucode1/mario` (peaks 8,501–18,128; ADPCM state blocks 5–8), six OoT
sets all `ucode2/banjo` (peaks 12–18,264 except the faded-in title theme; ADPCM state blocks
2–20). Wall time 60–146 ms per 2 s render (14–33× realtime at 2 s).

### 8.2 HLE fidelity vs the real RSP microcode — measured, not assumed

`--rsp-interp` runs the *actual* RSP microcode through the interpreter instead of the HLE audio
plugin: the accurate reference, PCM only. `tools/compare_pcm.py` renders both and correlates the
left channel (zero-lag search ±400/500 samples) **[M]**:

| set | seconds | Pearson r | best lag | gain HLE/RSP | mean abs diff (int16) |
|---|---|---|---|---|---|
| SM64 Title Theme | 3 | **0.99701** | 0 samples | 1.0079 | 30.45 |
| OoT Enter Ganondorf | 5 | **0.99996** | 0 samples | 0.9998 | 9.78 |
| OoT Title Theme | 5 | **0.90614** | 0 samples | 0.7607 | 126.11 |

Logs: `logs/hle-vs-rsp-sm64.txt`, `logs/hle-vs-rsp-oot-ganon.txt`,
`logs/hle-vs-rsp-oot-title.txt`. This is the oracle's honesty guarantee for layer (b): for SM64
and for OoT's Ganondorf the HLE synthesis is within ~0.3–0.04 % of the real microcode; for the
OoT title theme the HLE is measurably **different** (correlation 0.906, 24 % low gain), which is
an HLE approximation/ucode-variant difference, not a capture bug (same PCM framing, same rate,
zero lag, and the same set renders at 0.99996 for another song). Any later increment that uses
an OoT envelope value should therefore quote the `--rsp-interp` reference as the ground truth
and treat the HLE value as approximate.

### 8.3 The HLE ABI actually used is ABI2 for OoT (not ABI3)

Both fixture sets report `ucode2/banjo`. That is what `audio_ucode_detect()` in
`audio_hle_main.c:8-40` selects from the task's `ucode_data` bytes **[C]**. Forcing the zelda
ABI3 on an OoT set proves the detection right **[M]**:

```powershell
& $exe 'Zelda64N64\01 Title Theme.miniusf' --seconds 5 --force-ucode 3 ...
# error: SW TLB: 30 ... error: Unkniown X86 Opcode. PC:80000000 Op:f048f0d6
# AddressError at 8000556c (17d75c4e) Vaddr=a4403c0e
# (2 s variant: runs to target but yields the silence frame checksum 76b2cc7d989be483)
```

Log: `logs/oot-force-ucode3-5s.txt`. A wrong ABI does not silently pass — this is exactly the
kind of "did my check actually detect the bug" evidence AGENTS.md §5 asks for.

### 8.4 MCP self-test

`python mcp\usf_oracle_mcp.py --self-test` → 11/11 checks: tools/list, usf.load, usf.run,
usf.state, usf.channels, usf.players, usf.notes, usf.commands, usf.mem, usf.render, second-set
run. The stdio JSON-RPC test in §7.1 is the transport-level proof (`logs/mcp-stdio-test.txt`).

### 8.5 What the state blocks revealed (first measured structure facts)

* SM64 (ABI1): per-voice mixer and ADPCM state blocks are **0x190 = 400 bytes apart**
  (`state_strides`), the ADPCM block is mixer−0x20, the 32-byte VADPCM header is ADPCM−0x20, and
  the sample header addresses come from `ADPCM.inst2 & 0xFFFFFF` **[M]**. Over 3 s the title
  theme cycles through 11 distinct per-voice blocks; the busiest block saw 547 `ENVMIXER`
  updates.
* OoT (ABI2): `ADPCM2` sample headers and `RESAMPLE2` state blocks again differ by **exactly
  0x20** (`sample_addr=1699232 (0x19EDA0) → state_addr=1699264 (0x19EDC0)`, next voice
  `0x1A09C0 → 0x1A09E0`) **[M]**; consecutive state addresses are
  *not* constant-stride in the title theme (they track the soundfont's sample headers, deltas
  480/960/1440…), while the ADPCM state blocks still form a stable set (9 blocks over 5 s, and
  `voices_adpcm` reports per-block pitch ranges, e.g. `0x19EDC0: 0.707092–0.773438`, which
  identifies a sustained voice).
* OoT task cadence: 286 audio tasks / 5 s = **57.2 tasks/s**, every AI buffer exactly 560
  samples; SM64 mixes 560-sample buffers with two 160-sample buffers at start (173 buffers /
  3 s). Both games' AI rate is **32006 Hz** (the DAC-rate-derived rate, not 44.1 kHz) — compare
  PCM at 32006 Hz, not 44.1 kHz.

These are **endpoints**, not sequence-language facts: docs/165/166 own the interpretation; the
oracle supplies the numbers that can falsify them.

---

## 9. Limits, caveats, and why this stays in scratch

1. **HLE fidelity is measured, not assumed.** The state tables are *HLE* state, not hardware
   state. §8.2 gives the error bars against the real RSP microcode: effectively exact for
   SM64/ucode1 and OoT Ganondorf, ~9 % RMS error for the OoT title theme. Any claim that uses an
   envelope/ramp value must say whether it is HLE or `--rsp-interp`.
2. **USF is not the cartridge.** A miniusf holds sparse ROM pages plus a save state captured by
   64th Note; the ROM bytes are retail (sample headers, sample data, loop data are real), but
   the CPU-visible state is mid-session (the game is already running its audio thread, and the
   save state was taken at the start of the track). "Boot the game fresh and log the sequence"
   is not what this oracle does; it resumes the captured session.
3. **The instrumentation only exists on the HLE path.** `--rsp-interp` intentionally produces
   zero command/voice events (`ucode=none`, empty `commands`) because the real microcode runs
   instead of the HLE. It is a PCM reference, not a state reference.
4. **ucode2 and ucode3 coverage is partial by design.** OoT (ucode2) gets ADPCM/RESAMPLE/loop/
   codebook events but **no per-voice envelope table** (`ENVMIXER2` has no per-voice address;
   `envmixer_events` and `voices_mixer` are empty for OoT — measured in
   `logs/evidence.md`). ucode3 hooks exist but no local fixture selects ABI3. §10 gives the
   concrete code location to close the ucode2 gap.
5. **Note pairing is a heuristic [?].** `usf.notes` zips ADPCM and RESAMPLE events in order
   within one task stream. For SM64 the counts are exactly equal (2,901/2,901 in 3 s); for OoT
   Enter Ganondorf they are not (9,109 ADPCM vs 8,490 RESAMPLE in 5 s), so pairing there is
   approximate and the field is labelled heuristic. The HLE command stream contains no explicit
   voice index — the game's note structure is the identity, reachable only through RDRAM.
6. **No game-side tempo/tick/ADSR** (layer (a)): see §6.2. This is the honest gap in "all the
   player values"; the tool gives the raw memory and PC histogram with which a later increment
   can add per-game decoders, not a ready-made sequence-player inspector.
7. **PC histogram is opt-in and sampled** (1 in 2048 instructions) — enough to rank code pages,
   not a full edge-count profile. MCP does not enable it; the CLI flag does.
8. **Performance/JSON size.** HLE: 14–63× realtime (2–5 s renders in 48–204 ms);
   `--rsp-interp`: ~15–18× realtime. Event arrays grow with note count — 5 s of OoT = 6.7 MB
   JSON; MCP caches one render per parameter set and defaults to 2 s. Use `--max-events` or
   `--no-pcm` for bulk sweeps.
9. **Deterministic but interpreter-timed.** Wall-clock speed varies with machine load; the
   produced PCM did not (same checksum across two independent builds and repeated runs) **[M]**.
   The wall-limit `--wall-limit` exists so a pathological set cannot hang a batch.
10. **Third-party code, dev-only.** The built tree is GPL v2+/Project64-non-commercial
    (`§2`), contains Nintendo-derived emulation code, and its outputs contain game audio from
    the user's own fixtures. All of it lives under gitignored `scratch/`; **nothing here is
    committed**, nothing is linked into 8Cetra, and the MCP server is not registered in the
    product profile this round. Do not copy `src/lazyusf*`, `patchset/`, `harness/` or
    `mcp/usf_oracle_mcp.py` into the product tree.
11. **Unverified against real hardware.** No N64 hardware capture was made; "accurate" here
    means "the real RSP microcode under lazyusf's interpreter", which is itself an emulation of
    the hardware. This is a cross-implementation check, not a hardware reference.

---

## 10. How later increments should use it

1. **SM64 format laws (docs/165).** The sequence disassembly predicts, for a given note, the
   VADPCM sample identity and the playback rate. The oracle gives both directly: `sample_addr`
   in `adpcm_events` (sample header base) and `pitch_fp16` in `resample_events` (0x10000 = 1.0×).
   A cross-check is: extract the sample headers from the ROM (docs/170 pipeline), predict
   `sample_rate * pitch_ratio` for a note from the MML pitch/freqScale, render 2–3 s with the
   oracle, and compare the measured `pitch_ratio` distribution — a mismatch localises the error
   to the decoder or to the player law. The measured `state_strides`/state-address relations
   (§8.5) also give the exact RDRAM geometry to check a decoder against.
2. **OoT/MM format laws (docs/166).** Same route via ucode2 (`ADPCM2` sample addresses,
   `RESAMPLE2` pitch and state addresses, `LOADADPCM2` codebooks, `SETLOOP2` loop points). The
   `usf.players` answer bundles exactly these, so a candidate extracted soundfont can be checked
   against the addresses the real player actually played: for the OoT title theme, the five
   soundfont codebooks loaded in 1 s are `table_addr ∈ {1861528, 1862104, …}` and the sample
   headers are at `0x19EDA0/0x1A09C0/…`-class addresses **[M]**.
3. **Volume/envelope laws.** For ucode1 (SM64) compare decoded channel volume/envelope terms
   against the measured `ENVMIXER` `dry/wet/trg_l/trg_r/ramp_l/ramp_r` per voice, and the
   `SETVOL` operand stream (`flags & A_AUX` = dry/wet, `flags & A_VOL` = source volume, else
   target+ramp). For ucode2 this needs the `ENVSETUP1/2` hook first (see 5).
4. **Loop/sample extraction validation (docs/170).** Measured `SETLOOP` addresses and `ADPCM`
   sample addresses are available for any set; they are the addresses a correct extractor must
   find in the ROM/soundbank. Conversely a mismatch is proof the extractor's table walk is
   wrong.
5. **Close the OoT envelope gap (next code step).** In `src/lazyusf-oracle/audio_ucode2.cpp`,
   hook `ENVSETUP1` (line ~540) and `ENVSETUP2` (line ~555) to record `env[0..5]`, `t3`, `s5`,
   `s6`, and hook `ENVMIXER2` (line ~571) to attach those values plus the buffer offsets; extend
   `oracle.h`/`oracle.cpp` with an `oracle_hook_envsetup()` event so `usf.channels` returns OoT
   envelope state too. This is the single highest-value extension.
6. **Add per-game sequence-player decoders on top of `usf.mem`.** Run with `--pc-hist` and
   `--rdram` on a fixture; the audio thread's code pages appear in the histogram, and the game's
   sequence-player globals (SM64 `gSequencePlayers`, OoT's audio player structures) are
   identifiable from the decompilation's symbol addresses, then read with `usf.mem`; a small
   per-game decoder in `mcp/` can turn those into the `tempo`, `tick`, `channel` and `layer`
   fields the format docs talk about. This is layer (a) and is explicitly left as a follow-up.
7. **HLE-vs-reference baseline.** `tools/compare_pcm.py` gives per-set error bars for free;
   before trusting any oracle-derived number, run the pair and quote r/gain/lag. A future
   increment could build a corpus baseline over all local sets.
8. **Cross-increment verification.** Add the oracle check to the acceptance criteria of
   docs/167/168's implementation phases: a format claim is [V] when it survives both the
   static extraction and an oracle render comparison. Keep the oracle itself dev-only; cite
   measured numbers and `logs/` artifacts, never the code.

---

## 10a. The window (2026-11-28, the user: "I know we have the USF oracle source and you DID make a GUI for it")

There was **no GUI in this tree and none in git history** (`git log --diff-filter=D -- '*oracle*' '*usf*'` finds only
an unrelated Lufia JSON), and the docs/169 build's "RDRAM window" was a memory range, not a window. The MCP tool
surface was the only UI the oracle ever had here — and six of its nine tools (§7: `usf.state`, `usf.channels`,
`usf.players`, `usf.notes`, `usf.commands`, `usf.mem`) went away with the instrumented fork: `tools/make_oracle_fork.ps1`,
`tools/compare_pcm.py`, the `patchset/` and the patched sources are not on disk, and nothing under `scratch/` defines
`oracle_write_json`/`oracle_write_rdram`. What survived is the audio-only rebuild: `usf.load`, `usf.run`, `usf.render`.

So the window was written, as the thin client §7 describes ("the MCP path is a thin, transparent wrapper over the
measured artifact - not a second implementation"):

    tools/usf_oracle_gui.py                  the window (tkinter; calls usf_oracle.read_psf()/render())
    tools/usf_oracle_gui.ps1                 the launcher (`pwsh -File tools/usf_oracle_gui.ps1`)

The window is COMMITTED (`tools/`) because it is this project's own code and the user runs the tree from GitHub;
only the oracle it drives stays under gitignored `scratch/`. The window imports `usf_oracle` from
`scratch/n64/oracle`, writes its renders beside the harness (`scratch/n64/oracle/out`), and names that path when
the oracle is not built on the machine it runs on. A copy also sits beside the harness for a machine-local run;
the two are the same file.

    pwsh -File tools/usf_oracle_gui.ps1                                   # opens on 101 Dam, GoldenEye
    pwsh -File tools/usf_oracle_gui.ps1 "goldeneye64\302 James Bond Theme.miniusf"
    pwsh -File tools/usf_oracle_gui.ps1 -Selftest                         # headless PASS/FAIL
    pwsh -File tools/usf_oracle_gui.ps1 -AutoRender -ExitAfter 4000       # scripted screenshot

What it shows: the rip's tags, the render summary (rate/frames/peak/RMS/DC/FNV-1a and the harness log), and the
waveform drawn from the rendered WAV; Play/Stop/Save WAV audition and keep the take. A silent render says so by name
(a Conker rip's save state holds the player stopped - docs/220 §6b), so an empty waveform is never mistaken for a
broken tool.

**Two measured defects found while building it, both fixed in the window:**
  * **DPI.** This desktop is 3840x2160 at 200%, and a DPI-UNAWARE Tk process is bitmap-stretched by the DWM: a
    window asked for 960x700 was shown 1920x1400 with the Browse buttons past the right edge. `enable_dpi_awareness()`
    (per-monitor v2) makes `winfo_screenwidth()` report the real 3840 and `tk scaling` the real 2.667, and the window
    is then sized as 58% x 80% of the true screen and centred. Screenshot: `scratch/n64/oracle/out/gui-shot5.png`.
  * **The `seconds` line.** `usf_oracle.render()` overwrites `stats["seconds"]` with the ASKED duration, so the window
    computes the audio length from `frames / rate` instead (4.000 s of audio for a 4.000 s ask, verified).

**The GoldenEye fixtures were here all along**: `goldeneye64/NUS-NGEE-USA.usflib` (608,828 bytes) plus **58**
`*.miniusf` rips (`101 Dam` ... `319 Frigate (beta)`), each a 290-byte pointer whose `_lib` tag names the library
beside it. Rendered on this machine: `101 Dam` -> 22047 Hz, peak 13008, RMS 3440.1 over 6 s. The
`scratch/n64/oracle/scratch/goldeneye/out` directory is an EMPTY leftover, which is why the set looked missing.

---

## 11. Reproduction of every number in this document

| claim | command | artifact |
|---|---|---|
| build works | §4 recipe | `logs/build-9.log`, `logs/build-repro2.log` |
| recipe reproduces from pristine | `tools/make_oracle_fork.ps1` + `-DLAZY=…\src\lazyusf-repro` | `logs/fork-recreate.txt`, `logs/repro-smoke.txt` |
| SM64/OoT renders | §8.1 commands | `out/sm64_title_hle_3s.json`, `out/oot_title_hle_5s.json`, `logs/evidence.md` |
| 12-set matrix | 2 s renders over 6+6 fixtures | `logs/matrix-1.txt` |
| HLE vs RSP fidelity | `python tools/compare_pcm.py <set> --seconds N --tag X` | `logs/hle-vs-rsp-*.txt` |
| OoT ABI2 not ABI3 | `--force-ucode 3` run | `logs/oot-force-ucode3-5s.txt` |
| MCP tools | `python mcp\usf_oracle_mcp.py --self-test` | §8.4 |
| MCP transport | `python mcp\test_mcp_stdio.py` | `logs/mcp-stdio-test.txt` |
| MCP answer examples | `mcp/usf_oracle_mcp.py` calls | `logs/evidence-mcp.md` |
| DSH MCP registration schema | extracted `@deepseek-ai/dsh-mcp-client` README | `logs/dsh-mcp-client-README.md` |

Fixture sets used: `Mario64N64/*.miniusf` + `NUS-NSME-USA.usflib`, `Zelda64N64/*.miniusf` +
`NUS-CZLE-USA.usflib` (user data, read-only, never modified or copied into the tree).

**Maintenance note for the Lead:** this document needs a row in `docs/README.md` under "Round
records and audits" (or "Cross-driver and product", depending on the index policy chosen for the
N64 round); the Lead owns that file and docs/165-170 this round, so it is intentionally not
edited here.
