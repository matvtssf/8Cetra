# 20 — Diagnostic tools

This document has two halves.

**Part 1 (§20.1–20.5) — tools *outside* the repository.** Two oracles used to diagnose this project live
**outside the checkout**. They were moved out of `Akao_Sequencer\helper_sources\` so that they are not deleted
when scratch or build trees are cleaned, and so that more than one project can use them.

**Part 2 (§20.6–20.10) — the tools *inside* the repository.** The 8Cetra debug-tool inventory: every
`psfinfo` mode and every `akseq-qt.exe` flag that is useful for validating an import, with the exact command
line, what a correct result looks like, and the defaults that are easy to miss. Start there when the question
is "did this sequence import correctly?".

| Tool | Lives in |
|---|---|
| PSF SPU Player | `C:\AI_Tools\PSF-SPU-Player-v1.62-win32\` |
| AKAO MML Compiler source | `C:\AI_Work\helper_sources\AKAO_MML_Compiler_Source_v1.05\` |

The PSF SPU Player was originally in `C:\AI_Work\helper_sources\` and was moved to `C:\AI_Tools\` at the
user's request (2026 round). Both remain outside the checkout; §20.5 applies unchanged to both.

Neither is a dependency: nothing in the build, the tests or the packaging reads these paths. They are
**oracles** — independent implementations we compare against when our own output is wrong.

> **Nothing in this repository may hardcode these paths.** They are outside the checkout deliberately, so a
> build must never depend on them. The one place they are named is this document and the comments that cite
> them as the origin of a measurement.

## 20.1 PSF SPU Player — the playback oracle

| | |
|---|---|
| **Executable** | `C:\AI_Tools\PSF-SPU-Player-v1.62-win32\PSF SPU Player\PSF SPU Player.exe` |
| **Version** | Ver 1.62 (32-bit; runs natively or under WOW64 on 64-bit Windows) |
| **Source** | `…\PSF SPU Player\source\` — C and C++ with a `build.ps1` and `CMakeLists.txt` |
| **Readme** | `…\PSF SPU Player\README_EN.txt` (and `README_JP.txt`) — the authority on controls; read it before guessing |
| **Licence** | GPL-2.0-or-later. `licenses\` carries every third-party notice |
| **Provenance** | Authored by/for BRR890. Its own README says "created using AI" |

**Why it matters here.** It plays PSF/miniPSF while displaying **live SPU voice state** — per-voice ADSR
state and rate registers, envelope level, left/right volume, pitch, and flags for key-on, release, noise and
reverb. That is precisely the internal state our re-synthesiser (`akseq::spu`, `core/src/chip/`) computes and
that our own UI cannot show, because we are a sequencer rather than an emulator (docs/08 §8.1).

**It is already an oracle in this dossier.** Findings recorded as "measured from a real PSF SPU player"
(docs/13 §handover, the vibrato ~150 ms / ~6.6 Hz cycle and the 1.98 s melody note) come from this class of
tool. docs/12 §instrument-sample-model also compares against "the user's PSF SPU Player scan values".

### How to run a diagnosis

1. **Launch it and open the fixture directly** — File ▸ Open, or drag the `.minipsf` from `FF7PSF\`.
   Archive formats (`.zip`, `.7z`, `.rar`, `.lha`, `.lzh`) open too; every song inside is added to the
   playlist. Keep the `archive\` folder beside the exe or extraction silently does nothing.
2. **Open the SAME fixture in our shell** (`run-cetra.cmd`) and get to the same moment. Comparing two
   different songs is not a comparison — that mistake is recorded in docs/11 and it produced a wrong reverb
   diagnosis that took a round to unpick.
3. **Solo the voice or track under suspicion.** Click a **`Vo` number** to mute that voice; **Shift-click** to
   solo it. `0` clears all mutes, `1` mutes all. *This is the single most useful control here* — it turns a
   dense mix into one voice, which is the only way to hear a single envelope or pitch.
4. **Read the state, do not just listen.** See §20.2 below.
5. **Change one thing at a time.** `Settings ▸ Debug` unlocks editing of ADSR, pitch, volume, noise clock and
   reverb *from the display*. Changing a value there and hearing which difference it makes is how a
   suspected register is confirmed or eliminated.

### Controls that matter for diagnosis

| Key / control | Effect | Why it is useful |
|---|---|---|
| `P` | Pause / resume | Hold a moment to read the voice table |
| `M` / `R` | Main out / Reverb out on-off | **Isolates the reverb** without touching anything else — the direct test for a reverb diagnosis |
| `V` | Playback-only mode | Hides the display so the UI is not redrawing during a listen |
| `K` | Cycle PS1 display modes | Values/meters → values+keyboard → keyboard only |
| `1` / `0` | Mute all / clear all | Start from silence, then unmute one voice |
| `←` / `→` | Seek ∓5 s | Get to the same instant in both players; tempo/beat/bar keep updating during the seek |
| `+` / `-` | Playback speed 10–200% | Slow a fast passage down to hear an envelope's shape |
| `Numpad +/-` | Application volume | — |

`Settings ▸ Samples Scan` then double-clicking a sample row opens the **keyboard preview**, which shows
Attack/Decay/Sustain/Release, Pitch and Vol L/R for a single sample. That is the direct comparison for our
instrument and envelope panes.

### 20.2 How to read the display

The top line carries song-level facts; the voice rows carry per-voice facts.

```
Speed / Vol / active / A-D-S-R counts / reverb L,R / noise clock
tempo / time signature / beat / bar      <- ONLY for a detected PS1 AKAO or PS1 standard driver
```

That last group is itself a check: **if our decoder believes a fixture is an AKAO driver and this player does
not show tempo/beat/bar for it, the driver identification disagrees** and that is worth chasing before any
audio comparison.

Per-voice row:

| Column | Meaning |
|---|---|
| `Vo` | Voice number (0–23 on PS1) |
| `On` | `*` while the envelope is 0x0001 or higher — i.e. the voice is producing output |
| `ADSR` | Current envelope **state** |
| `Vol L/R` | Left/right volume |
| `Pitch` | Pitch value |
| `Env` | Envelope value, with a bar |
| Flags | `K` key-on pulse, `R` release, `N` noise, `P/F` PS2 pitch-mod or PS1 FM/PMOD, `Rv` = reverb on/off for the voice |
| `AR DR SL SR RR` | The five ADSR **rate/level registers** |

`Rv` per voice, next to the top line's `reverb L/R`, is what separates "reverb is enabled on this voice" from
"the reverb buffer is returning something" — two different faults that sound similar.

### 20.3 Limits, stated by its own README

Do not over-claim a result from this tool. Its README is explicit:

- Samples Scan and keyboard preview **"do not guarantee complete sample detection, classification, or exact
  reproduction of the original performance."** Samples may be missed or grouped incorrectly; timbre, pitch,
  ADSR or playback may differ.
- `Frame Advance` is **"for inspection and may sound different from normal playback."**
- Some songs may not open or may not play correctly.
- Windows may show a security warning on first launch.
- **No BIOS and no copyrighted data** are used or included. PSF files and game assets are not shipped with it.

So it is an oracle for **structure and state**, and a strong one. It is not a bit-exact reference for output
samples, and "the player does X" does not by itself prove "X is correct".

## 20.4 AKAO MML Compiler source — the MML dialect reference

| | |
|---|---|
| **Path** | `C:\AI_Work\helper_sources\AKAO_MML_Compiler_Source_v1.05\` |
| **Also** | `C:\AI_Work\helper_sources\AKAO_MML_Compiler_Source_v1.05_2026-10-07.zip` (the as-received archive) |
| **Provenance** | Donated by BRR890. `AKAO_MML_Compiler_Handover.txt` is its own handover note |

Contains `akao_mml.py`, `akao_late.py`, the GUI (`akao_mml_gui.py` / `.pyw`), command tables
(`ps1_e_commands.json`, `ps1_l_commands.json`, `rs3_commands.json`) and `test_tick_display.py`.

This is the authority for **the MML dialect** in docs/14 — it is where the `0xA3` vs `0xA8` reading, the
`0x83` tie boundary and the `_patch_address_commands` relocation behaviour were resolved. When our emitter
and this compiler disagree, its behaviour is the tie-breaker, and docs/14 §4 records each disagreement and
how it was settled.

## 20.5 What belongs in the repository, and what does not

**Vendor the finding, not the tool.** A measurement taken with either program goes into the docs as a tagged
claim (docs/README §"Verification legend"), with the fixture name, the moment, and the exact control used to
isolate it. The tool itself stays out of the checkout, and no test, build file or launcher may reference it.

**Do not copy these into the repo to make a test pass.** A test that asserts against a GPL binary we do not
ship is a test that cannot run anywhere else, and docs/06 §D9 already forbids shipping third-party sample
data. If a finding needs to be permanent, it becomes a fixture-based test or a documented constant — not a
call into `C:\AI_Work\`.

---

# Part 2 — the in-repository tools

Everything below is **built from this repository** and lives in the checkout. This is the inventory to reach
for when the question is "did this FF4 sequence import correctly?" rather than "what does the reference
player do?". Part 1 (§20.1–20.5) covers the two *external* oracles; nothing here replaces them.

**Verification legend for this part**

| Tag | Meaning |
|---|---|
| **[measured]** | Run during the FF4 round; the output quoted is real, from this machine. |
| **[source]** | Read out of the code at the cited line; not separately re-run. |

Commands are written for PowerShell and assume the canonical build tree:

```powershell
cd C:\AI_Work\Akao_Sequencer
. .\tools\devshell.ps1          # cl / cmake / ninja / ctest on PATH, no .cmd needed
ninja -C build-ui               # build-ui is the canonical tree
```

`psfinfo` is a console program and needs nothing extra. **`akseq-qt.exe` needs the Qt DLLs on `PATH`** — a
fresh shell will start it and it will exit silently having printed nothing:

```powershell
$env:Path = "C:\Qt\6.12.0\msvc2022_64\bin;$env:Path"
```

> **The `Start-Process` quoting trap.** `Start-Process -ArgumentList @($a,$b)` joins the array with spaces
> *without quoting*, so any path containing a space (`101 The Prelude.minipsf`, `I:\music work\…`) is split
> into several arguments. The tool then reports `no song` or `open failed (-2)` and **still exits 0**, which
> looks like a pass. Always build one pre-quoted string:
> `$argsStr = '"{0}" --mml-spans' -f $song`. `tools\psf_trace.ps1` does this internally for the same reason.

## 20.6 `psfinfo` — the decoder inspector

Built at `build-ui\tools\psfinfo.exe`. `--help` is the authority; it is reproduced faithfully in §20.6.1.
Exit codes are global and worth reading before trusting any output:

| Exit | Meaning |
|---|---|
| 0 | pass |
| 1 | **gate failure** — the run finished and the assertion failed |
| 2 | usage / IO error |
| 3 | fixtures absent (the run was skipped, not failed) |

> Exit 3 is the trap in CI: `--verify FF7PSF` on a machine without `FF7PSF\` **exits 3, not 0**, so a check
> that only tests `-eq 0` reports a clean machine as broken and a broken one as skipped. Treat 3 as "not
> applicable", never as a pass.

### 20.6.1 Inspect modes

Every command below takes `$pf = build-ui\tools\psfinfo.exe`.

| Mode | Exact command line | What a correct result looks like |
|---|---|---|
| Header / layout | `& $pf 'FF7PSF\101 The Prelude.minipsf'` | `image`, `sequence` (vma), `id / size`, `reverb type`, `timestamp`, `ppqn`, `track bits -> N track(s)`, `events … notes: …`, `termination: N at EVENT_END, N at a loop point, 0 unresolved`. **[measured]** Prelude: `ppqn 48`, `track bits 0x001FFF -> 13 track(s)`, `events 4535 notes: 2767`, `termination: 0 at EVENT_END, 13 at a loop point, 0 unresolved`. **A nonzero `unresolved` here is the defect**: at least one track neither reached END nor a loop point. |
| Event stream | `& $pf --disasm <file>` | Per-track header (`track N offset +0x… events N endTick N loops (returns to +0x…)`) then one line per event `+0x… op XX <Name> tick …`. **[measured]** Prelude with no cap: 4535 event lines (4570 lines including the headers), last event `op EE Jump tick 10048 target +0x116E`, exit 0. An explicit `[cap]` still truncates on purpose, but prints `TRUNCATED` and exits 4 — see §20.10.1. |
| Piano roll (visual) | `& $pf --pianoroll <file> out.svg` | An SVG whose note blocks start at the first tick and end at the track's `endTick`. **Look at it** — a roll that is blank, or that stops early, is a decode that stopped early. |
| Opcode census | `& $pf --histogram FF7PSF` | One row per opcode across the collection, with a count. An opcode that never appears anywhere is either unused or **undecoded**; cross-check against `--coverage`. |
| Unreached bytes | `& $pf --gaps <file>` | Bytes the single-path decoder never reaches. A handful is normal (data between sequences); a large run inside a track's extent is a decode that gave up. |
| Vibrato / modulation | `& $pf --vibrato FF7PSF` / `& $pf --modulation FF7PSF` | Operand censuses for `0xB4/0xB5/0xB6/0xDD` and for the spans where vibrato/tremolo is on. Compare with docs/21 §overlay-voice-research, which is where the operand semantics were pinned down. |
| Drum kits | `& $pf --drums FF7PSF` (census) / `& $pf --drums <one file>` (full) | Census for a directory; a single file prints every record of every kit **with the pitch the Player uses** — that pitch column is the point, not the raw operand. |
| Counted loops | `& $pf --loops FF7PSF` | A census of `0xC9` counted-loop sites. If a song's loop count disagrees with what you hear, this is the measurement. |
| Tempo map | `& $pf --tempo FF7PSF` | `song  period N -> BPM  seconds  N tempo event(s)` and, for a song whose tempo moves, `<-- CHANGES MID-SONG` plus the `tick -> period (BPM)` list. **[measured]** Prelude `period 17520 -> 81.49 BPM / 154.13 s / 1 tempo event`; `104 Anxious Heart` `15 tempo event(s) <-- CHANGES MID-SONG`. **A song that shows 1 tempo event when the music audibly accelerates is a tempo-map defect.** |

### 20.6.2 `--bank` and `--spu` — the two that decide an FF4 import

These are the modes to run against a **transcoded FF4 bank**, because they print the numbers the encoder
consumed rather than a summary of the song.

```powershell
& $pf --bank 'FF4SNES\<built>.psf'      # or any .minipsf whose bank you care about
& $pf --spu  'FF4SNES\<built>.psf'
```

`--bank` prints, for every articulation: **start, loop, size, unity key, fine tune, and all eight ADSR
fields.** What a correct result looks like:

- every articulation's `start`/`loop` fall inside the sample area `--spu` reports, and `loop < start+size`;
- the **unity key** is the FF4 articulation's own key, not a default — a bank where every unity key is 60 is
  a bank that was written without reading the source;
- the ADSR fields are the FF4 values, not zeros. All-zero ADSR on many articulations is the classic signature
  of a bank built from the wrong source table;
- **no articulation reports `start == loop == 0` with `size == 0`** — that is an empty slot, and if the FF4
  song references that program it will sound as silence with no error anywhere.

`--spu` gives the sample-bank and SPU state summary: total sample bytes, the ARAM address map and the SPU
registers. Use it to confirm the bank fits in ARAM (512 KiB) and that nothing overlaps.

### 20.6.3 Audio modes — hearing one thing at a time

```powershell
& $pf --render      <file> out.wav 30 noloop 44100
& $pf --audition    <file> outdir 0.5       # every articulation, ADSR + transposition honoured
& $pf --audition-raw <file> outdir          # every articulation, one pass, stopped at its end flag
```

- **`--render <file> [out.wav] [maxSeconds] [noloop] [rateHz] [muteMaskHex]`.** The `muteMaskHex` argument
  **solos**: bit *N* set MUTES track *N*, and tracks are 1-based. So `3FFD` silences every track except the
  first, and `FFFFFFFE` silences all but track 0. That is how you compare one instrument against a
  single-track reference instead of against the full mix — the mistake docs/11 records.
- **`--audition`** builds a one-note Sequence per articulation in memory, renders it, and writes `NNN.wav`
  plus a `manifest.tsv` with `index wav unityKey fineCents spuStart spuLoop adsr`. It reports
  **`*** SILENT ***`** for an articulation that produced nothing. **That string is the single most useful
  output in this whole inventory for an FF4 import**: it names exactly which articulation is dead, which is
  otherwise invisible until someone notices an instrument missing from the mix.
- **`--audition-raw`** is the *same articulations* but bypasses the Player: each decoded ONE PASS and stopped
  at its end flag — **no loop, no ADSR, no transposition, no rate conversion**, 44100 Hz, first stored sample
  first; `manifest.tsv` gains a `sampleCount` column. **This is the mode to compare an independent decoder
  against**, because every transformation that could differ has been switched off.

### 20.6.4 `--voice-trace` — what the Player actually keys on

```powershell
& $pf --voice-trace 'FF7PSF\101 The Prelude.minipsf' 0 12 200
```

Prints every note the Player keys on inside the window: track, tick, seconds, frame, program, the
**articulation index it selects**, that articulation's `spuStart`/`spuLoop`, key and hold. As the help text
puts it, this does not identify anything by name — it reports what the player plays, "which is the question a
name cannot answer".

A correct result for a working import: **every distinct program in the window resolves to an articulation
whose `spuStart`/`spuLoop` are inside the bank `--bank` printed**, and no row has an articulation index of
`-1` (which means the program was not found in the bank — the note will be silent).

### 20.6.5 The three gates

These are the modes that **exit 1 on failure**, so they are the ones a script may rely on:

```powershell
& $pf --verify        FF7PSF    # G1  container round-trip over every file
& $pf --decode        FF7PSF    # M2  AKAO decode over every .minipsf
& $pf --coverage-gate FF7PSF    #     decode coverage against the floor
```

| Gate | Correct result |
|---|---|
| `--verify` | Every file re-encodes to a byte-identical container. Any mismatch is printed with the file name. |
| `--decode` | Every track resolves at END or at a loop point. This is the same claim the header's `termination:` line makes for one file, applied to the collection. |
| `--coverage-gate` | 100 % of each sequence is explained by the model and**0 unknown reachable opcodes**. "[measured] 100% model coverage floor, 0 unknown reachable opcodes" is the documented floor in `scratch/arch-recon/REPORT.md` §D9. |

#### The ctest gates

`ctest` carries its own `gate_` tests. **The authoritative list is `ctest -N --test-dir <build tree>`, not this
table** — the table is a snapshot and the count moves. **[measured 2026-10-12 in `build-mcp`: 64 tests, 6 of
them `gate_`]** (`gate_g1_psf_container`, `gate_m2_akao_decode`, `gate_m2_golden_digest`, `gate_signal_audit`,
`gate_g2_akao_roundtrip`, `gate_decoder_coverage`) — it was 62 earlier the same round, which is why the list is
`ctest -N` and not this paragraph. Every one of them must be green.

| Test | What it runs | Correct result |
|---|---|---|
| `gate_signal_audit` | `tools/signal_audit.py`, via `tests/signal_audit.cmake` | Exits 0. **[measured]** it currently prints `declared signals: 48 / connected somewhere in ui/: 42 / internal, with the reason: 3 / === UNCONNECTED (3) ===` (`bodyWidthChanged`, `saveRequested`, `verticalZoomChanged`) and exits 0. **It cannot fail on an unconnected signal**: the tool has no `sys.exit()` at all. Its worth is narrower and real — ctest re-runs it and records a *passing* test's output in `Testing/Temporary/LastTest.log`, so the numbers are in the log on every run and a fourth unconnected signal is visible there even though the exit code does not move. See docs/29. |
| `gate_mcp_transport` | the in-app MCP transport seam (docs/47) | Landing with the MCP track. **Not in `ctest -N` at the time this table was written**, so it is named here as expected rather than measured. |
| `gate_midi_import` | File > Import MIDI's session adoption and note lengths, driven through the real `MainWindow` and read back through the MCP seam (docs/153 §153.11h–i) | Two scenarios (a cold FF7 session's import must find the host image's sample bank; the user's order PSF → New Song → import must keep the bank and leave the Player's timeline equal to the model's) plus a C4/E4/G4 chord released oldest-first whose written 48/96/192-tick lengths must survive — `SKIP` (exit 3) when the FF7 fixture is absent. **[measured]** 2026-11-03: 39/39 PASS fixed, **13 of 39 FAIL** pre-fix (`silent: no bank`, `player 10048 vs model 384`). 2026-11-04 (chord added): 45/45 PASS fixed, **4 of 45 FAIL** pre-fix (`C4=ok E4=wrong G4=wrong`, 2 zero-length notes), so the gate is not a green light wired to nothing. |

Two decisions in `tests/signal_audit.cmake` are deliberate and should not be "simplified" later:

* **No `SKIP_RETURN_CODE 3`.** The module *fails* when no Python interpreter can be found, rather than
  skipping. `3` in this repository means "fixtures absent — the run was skipped, never a pass" (this section,
  and `SKIP_RETURN_CODE 3` throughout `tests/CMakeLists.txt`), and a skipped verification reading as a green
  one is the failure mode this whole round exists to remove.
* **The interpreter is passed to the test explicitly** (`-DAKSEQ_SIGNAL_AUDIT_PYTHON=…`) and the tool is run
  with the repo root as its working directory, so the audit cannot silently resolve a different tree.

### 20.6.6 `--digest` and `--golden` — the regression detector

```powershell
& $pf --digest FF7PSF tests\decode-digest.txt      # compare against the committed reference
& $pf --digest FF7PSF                              # print digests only
& $pf --golden FF7PSF out\golden                   # per-song event-stream dumps
```

`--digest` computes **one SHA-256 per song over the canonical event stream** — the same stream `akao::toText`
renders — and compares against `tests/decode-digest.txt` when given. **A digest that changes is the signal
that a decoder edit altered output**, which no amount of "the tests still pass" will catch.

`--golden` writes the full per-song event dumps. The header of `akao_seq.h` explains why they are
**deliberately not committed**: with `includeEvents = true` the dump is a transcription of the music, i.e.
copyrighted content, and it must not enter the repository. Keep `--golden` output in `scratch\`.

### 20.6.7 Driver groundwork (M3)

```powershell
& $pf --mips <file> [n] [at]    # disassemble the driver
& $pf --bios <file>             # the BIOS syscalls the driver depends on
& $pf --run  <file> [n]         # run the driver on the reference MIPS machine
```

Use these when a decode disagreement cannot be settled by reading the sequence — they answer "what would the
original driver have done with these bytes".

### 20.6.8 Edit modes (they write a new container)

```powershell
& $pf --transpose   <in> <semitones> <out>
& $pf --set-meter   <in> <num> <den> <out>
& $pf --set-tempo   <in> <bpm> <out>
& $pf --edit-note   <in> <track> <event> add <key>   <out>
& $pf --edit-note   <in> <track> <event> del         <out>
& $pf --edit-note   <in> <track> <event> key <newKey> <out>
```

**Write `<out>` beside the source.** A MiniPSF's `_lib` must sit next to it, and a file that cannot find its
library does not load — the round-trip will look like a decoder bug when it is a path bug.

## 20.7 The application — `akseq-qt.exe`

The complete flag set is registered in `ui\main.cpp:32–137`. **Unlike `psfinfo`, these flags are not uniform
about exit codes** — that is the subject of §20.10.

Set `PATH` first (§20.6) and quote the song path.

### 20.7.1 Self-test and report flags

| Flag | Command | What a correct result looks like | Exit |
|---|---|---|---|
| `--selftest-ui` | `& $exe <song> --selftest-ui` | `ui self-test: PASS`, and every line `PASS: …`. It walks all five rail tabs and asserts the rail stays visible and the Songs list stays on its own tab. **[measured]** 20 checks, all PASS. | 0, or 1 if any line contains `FAIL` (`ui\main.cpp:359–370`) |
| `--selftest-edit` | `& $exe <song> --selftest-edit` | `edit self-test: PASS`. Exercises delete → undo → redo → transpose → mixer mute/solo → tempo → meter, each asserted against the live model. **[measured]** 20 checks, all PASS; `final: notes=2767 (expected 2767)`. | 0, or 1 if any line contains `FAIL` (`:371–382`) |
| `--selftest-transport` | `& $exe <song> --selftest-transport` | Drives play → pause → stop and asserts each. **[measured]** PASS. This flag exists because the transport was *reported* broken while every existing check passed (`ui\main.cpp:64–69`). | 0, or 1 if any line contains `FAIL` (`:279–289`) |
| `--ui-strings` | `& $exe --ui-strings --locale en` and `--locale ja` | Prints every resolved UI string. **A correct result contains no `UNRESOLVED` and no `FAIL`** — a string that failed to resolve prints its raw key, which is the whole point of the check (`ui\main.cpp:58–63`). Run **both** locales. **[measured]** `en` exit 0, `ja` exit 0. | 0, or 1 on `UNRESOLVED`/`FAIL` (`:291–303`) |
| `--mml-click` | `& $exe <song> --mml-click` | `mml click: headers=N resolved=N` and `PASS: every #track header resolves to a track`. **[measured]** Prelude: `headers=13 resolved=13 PASS`, `spans=4522`. A `NOTE:` line is not a failure. | 0, or 1 on `FAIL` (`:267–277`) |
| `--mml-spans` | `& $exe <song> --mml-spans` | `mml spans: total=… tracks=… textBytes=… maxEndTick=… negatives=0 outOfRange=0 nonPositiveRanges=0`, one line per track, then `mml span tiling: overlaps=0 gaps=0`. **Any nonzero `overlaps`, or `gaps`, or a `FAIL:` line, is a real defect.** **[measured]** Prelude: `overlaps=1143 gaps=0 FAIL: spans overlap within a track`. | **0 even when it prints FAIL — see §20.10** |
| `--report` | `& $exe <song> --report --exit-after 6000` | `paint N ms  cache=reused|REBUILT  notes=N` every 2 s, then the transport report. **`cache=` matters as much as the time**: a fast number with the cache off means the work moved, not that it was avoided (`ui\main.cpp:222–233`). | 0 |
| `--exit-after <ms>` | append to any flag that only *configures* the GUI | The process quits by itself. **Required for `--report`, `--rail` and `--track`** — without it they run until someone closes the window, which is why smoke tests used to hang (`ui\main.cpp:126–136`). | — |

### 20.7.2 Headless driving and screenshots

| Flag | Command | Notes |
|---|---|---|
| `--folder <dir>` | `& $exe --folder FF7PSF --exit-after 4000` | Folder of `.minipsf` songs to list. |
| `--play` | `& $exe <song> --play --report --exit-after 8000` | Starts playback after 800 ms. **An audio device cannot be verified from a screenshot** — this plus `--report` is the only way to see the playhead follow the Player rather than a clock of its own (`ui\main.cpp:235–240`). |
| `--track <n>` | `& $exe <song> --track 3 --exit-after 4000` | 1-based track selection. Needs `--exit-after`. |
| `--rail <n>` | `& $exe <song> --rail 4 --exit-after 4000` | 1 Songs, 2 Instruments, 3 Sequencer, 4 MML, 5 Samples. Needs `--exit-after`. |
| `--new-song <driver>:<tracks>` | `& $exe --new-song ff7:16 --exit-after 4000` | Creates a song without a file. |
| `--width <px>` / `--height <px>` | `& $exe <song> --width 1280 --height 800 --exit-after 4000` | Resize before measuring — for checks that depend on available room. |
| `--screenshot <path>` | `& $exe <song> --screenshot scratch\verify\shot.png --exit-after 6000` | The app screenshots **itself** with `QWidget::grab()` and exits; `1` if the save failed (`ui\main.cpp:305–319`). No window enumeration, no P/Invoke, no helper script, and the process is guaranteed to exit. **[measured]** wrote a 1600×1000 PNG. |
| `--shot-delay <ms>` | with `--screenshot` | Default 1500. **Do not go below ~500**: a capture too early shows a half-built window, and a review then reports that as a product defect (`ui\main.cpp:305–307`). |
| `--shot-dialog <open\|tempo\|meter>` + `--shot-dialog-dir <dir>` | `& $exe <song> --shot-dialog tempo --shot-dialog-dir scratch\verify --exit-after 8000` | Photographs a **modal dialog**, which is otherwise only reachable through menus. Grabs the *dialog*, not the parent — grabbing the parent returned byte-identical images for all three dialogs (`ui\main.cpp:321–354`). Exits 1 if the save failed. |

> **`--report` and `--rail` hang without `--exit-after`.** This is recorded in AGENTS.md and in
> `ui\main.cpp:126–136`, and it is the single most common way a check here stalls.

## 20.8 `tools\psf_trace.ps1` — measuring a PSF with the player's own emulator core

The 8Cetra app cannot tell you whether a **converted** `.minipsf` sounds right, because it re-synthesises
rather than emulates. This helper does: it drives PSF-SPU-Player's own `psf_spu_trace` target (built from
`C:\AI_Work\PSF-SPU-Player`, see that repo's `MCP-BUILD.md`) and writes a JSONL trace of every SPU register
write plus 60 Hz voice snapshots. **The NES/2A03 side has no equivalent in this repository** — the FF3 traces
that exist are untracked, and nothing re-derives them. See §20.11.

```powershell
& .\tools\psf_trace.ps1 -Psf 'FF7PSF\101 The Prelude.minipsf' `
    -Out scratch\verify\psf-prelude.jsonl `
    -McpJson scratch\verify\psf-prelude-summary.json `
    -Seconds 12 -RequireAkao
```

**Outputs.** `-Out` is the raw trace: `w` = register write (undecimated — *nothing the driver does is
missed*), `v` = voice snapshot, `c` = core snapshot, `s` = run summary (two of these: `open` and `close`).
`-McpJson` is a compact voice/pitch summary from the player's MCP server, via `tools\psf_mcp_client.py`.

**What it prints that matters.** The `SUMMARY open` line carries **`akaoDetected`** and **`driverType`** —
this is the independent confirmation that a converted file is recognised as an AKAO driver. The `VOICES` line
is added by this wrapper:

```
SUMMARY open: provider=audacious-psf-psf2-spu-core akaoDetected=1 driverType=1 tempo=17520 ticksPerBeat=48 beatsPerMeasure=4
SUMMARY close: renderedFrames=529200 renderedSeconds=12 writes=4776 voiceSnapshots=17280 renderFailed=0 sawPitchWrite=1
VOICES: max simultaneous active = 5; voices with nonzero ENVX = [10,11,12,13,14,15]; voices with PITCH writes = [0..23]; KEYON key-ons = 196; KEYOFF = 788
```

**[measured]** — `101 The Prelude` and `318 You Can Hear the Cry of the Planet`, both at 12 s:

| | 101 The Prelude | 318 Cry of the Planet |
|---|---|---|
| `akaoDetected` / `driverType` | 1 / 1 | 1 / 1 |
| `tempo` / `ticksPerBeat` / `beatsPerMeasure` | 17520 / 48 / 4 | 18177 / 24 / 6 |
| register writes | 4776 | 4784 |
| voice snapshots | 17280 | 17280 |
| `renderFailed` / `sawPitchWrite` | 0 / 1 | 0 / 1 |
| max simultaneous active voices | 5 | 5 |
| voices with nonzero ENVX | 10,11,12,13,14,15 | 1,2,7,13,14 |
| peak ENVX | 32760 | 32767 |
| KEYON / KEYOFF | 196 / 788 | 6 / 64 |
| PITCH writes | 218 | 4296 |

### What counts as "the music is playing", and what does not

**A screenshot of a title screen is not evidence of music.** The evidence block and the `-RequireAkao` gate
assert all of:

| Test | Why it is the right test |
|---|---|
| `voicesEnvxNonzero` | ENVX is the envelope height the DSP is *currently applying*. A nonzero value means a voice's envelope is running, which only a keyed-on voice does. |
| `voicesOutxNonzero` | OUTX is the signed sample the DSP just emitted. This is the SPU producing audio, not merely being configured. |
| `keyOnWrites` | KEYON held a nonzero bit at some sample — the driver actually keyed a voice on. |
| `pitchChanged` | Some voice's PITCH took more than one value, i.e. the music is moving rather than stuck on one note. |
| `aramChanged` | ARAM differed between the first and last snapshot: the SPC700/SPU driver is executing, not halted. |

**The honest limit.** These are register reads, not a capture of the sound card. They prove the emulated SPU
is generating samples; they do not prove the samples reached a speaker. Stated so it is not discovered later.

### Two corrections worth knowing before reading a trace

1. **This is the PlayStation SPU: 24 voices (0–23), not the SNES SPC700's 8.** Register names follow the PSX
   chip: `KEYON_HI`/`KEYON_LO`/`KEYOFF_HI`/`KEYOFF_LO`, not `KON`/`KOFF`. An analysis that assumes 8 voices
   silently discards two thirds of the trace. (This wrapper discovered the voice count from the trace itself
   after making exactly that mistake.)
2. **Every voice receives one PITCH write of `0x3FFF` at startup.** That is the power-on/reset value, not a
   note — which is why all 24 voices show a `pitch_writes` count of 1 in the Prelude. The MCP server excludes
   it by default (`exclude_power_on_value`); a hand-rolled analysis must too.

### Exit codes

`0` ok · `2` bad arguments · `3` trace tool missing/failed/**timed out**/wrote nothing · `4` pre-flight
failed (not a PSF, or a declared `_lib` is missing) · `5` MCP summary failed or timed out · `6`
`-RequireAkao` given and the trace did not report `akaoDetected=1`.

Every child process is launched through one bounded wrapper (`Invoke-Bounded`) with a wall-clock deadline, so
**the helper cannot hang**: a render or MCP call that exceeds `-TimeoutSeconds` is killed and reported.

### Pre-flight: a MiniPSF's bank may live outside the file

A MiniPSF carrying a **`_lib` tag is not self-contained** — the provider resolves that name beside the song,
and if it is missing the render fails with "library not found". The helper fails early with that message
rather than producing an empty trace. **[measured]** every song in `FF7PSF\` declares
`_lib = Final Fantasy 7.psflib`, so **the whole collection depends on that one 700 KiB file sitting in the
directory**. A converted FF4 file that is meant to be portable must have no `_lib` tag, and

```powershell
python .\tools\psf_selfcontained.py 'FF7PSF\Final Fantasy 7.psflib' in.minipsf out.minipsf
```

builds one — it reproduces, on disk, exactly what `eng_psf.cc` does in RAM (library text first, the song's
text patched over it, PS-X EXE header from the library) and drops the `_lib` tag so `corlett.cc` skips the
library load entirely. Verified during recon: a merged no-`_lib` file traces **byte-identically** to the
original lib+minipsf pair across all four channels.

`tools\psf_mcp_client.py` is the stdio MCP client the wrapper calls; it can also be used directly
(`--summary` / `--all`), and it defaults `AKSEQ_SPU_CACHE` to `scratch\verify\psf-cache` so a bare run does
not try to write into the (often read-only) player checkout. (The directory is created on demand; the previous
copy was removed in the 2026-10-25 cleanup.)

## 20.9 The ordered sequence for validating an FF4 import

Run these **in order**; each one narrows the fault domain of the next.

| # | Command | What it rules out |
|---|---|---|
| 1 | `& $pf '<built>.psf'` | Container/header damage. Read `unresolved` — it must be 0. |
| 2 | `& $pf --disasm '<built>.psf' 1000000` | Sequence damage. Compare track count and `endTick` against the FF4 source. **Always pass the big cap** (§20.10.1). |
| 3 | `& $pf --tempo FF4SNES` | Tempo-map damage. Tempo changes must survive the conversion. |
| 4 | `& $pf --bank '<built>.psf'` + `& $pf --spu '<built>.psf'` | Bank damage: every articulation non-empty, unity key from the source, ADSR non-zero, all offsets inside the sample area. |
| 5 | `& $pf --voice-trace '<built>.psf' 0 12 200` | Routing damage: every program resolves to an articulation (no `-1`). |
| 6 | `& $pf --audition '<built>.psf' scratch\verify\audition` | Dead articulations: grep the manifest for `*** SILENT ***`. |
| 7 | `& .\tools\psf_trace.ps1 -Psf '<built>.psf' -Out scratch\verify\<name>.jsonl -RequireAkao` | Whether it is still **recognised as AKAO** and whether voices actually sound (`akaoDetected=1`, nonzero ENVX/OUTX, KEYON writes, ARAM changing). |
| 8 | `& $exe '<built>.psf' --screenshot scratch\verify\<name>.png --exit-after 6000` | That 8Cetra itself opens and renders it. **Look at the PNG** — a green test suite has coexisted with a broken picture here before (AGENTS.md §4). |
| 9 | `& $pf --digest FF4SNES tests\decode-digest.txt` | Regression: the conversion did not change any *other* song's decode. |

## 20.10 Known defects found while writing this inventory

### 20.10.1 `--disasm` silently printed 13.8 % of a song by default — FIXED

**Was.** `--disasm <file>` took an optional `maxEventsPerTrack` that the `--help` text did not mention, and it
defaulted to **48**. **[measured]** on the pre-change `build-mcp\tools\psfinfo.exe`, `101 The Prelude`:

```powershell
& $pf --disasm 'FF7PSF\101 The Prelude.minipsf'            # 672 lines, ended "... 1074 more", exit 0
& $pf --disasm 'FF7PSF\101 The Prelude.minipsf' 48         # identical: 672 lines, exit 0
& $pf --disasm 'FF7PSF\101 The Prelude.minipsf' 1000000    # 4570 lines, exit 0
```

**624 of 4535 = 13.8 %.** The default run ended with `... 1074 more` and **returned 0**, so the truncation was
*detectable* but every partial dump looked like a complete one — the tool's own success code said the dump was
fine.

**Now.** **[measured against `build-mcp\tools\psfinfo.exe` after the fix:]**

| Command | Result |
|---|---|
| `& $pf --disasm <file>` | **every event** — Prelude 4535 event lines (4570 lines with the headers), last event `op EE Jump tick 10048 target +0x116E`, exit 0 |
| `& $pf --disasm <file> 48` | one `TRUNCATED   cap 48, shown 48, total N, hidden N` line per capped track, a summary naming cap / shown / total / hidden and how to see the rest, and **exit 4** |
| `& $pf --disasm <file> 1000000` | 4570 lines, exit 0 |

An explicit cap is still available for a deliberately bounded look; it is just no longer the default and no
longer silent. `--help` documents the optional `[cap]` and the exit code now.

**Why exit 4 and not 3.** `3` is this tool's tool-wide "fixtures absent — the run was skipped, never a pass"
code (§20.6) and is what `SKIP_RETURN_CODE 3` means in `tests/CMakeLists.txt`. Reusing it for "truncated"
would have made a partial dump read as a *skip*, which is the same defect as the original one moved one level
up into the exit code. `4` is therefore reserved for "output truncated by an explicit cap", and it is
documented in three places: the header comment of `tools\psfinfo\main.cpp`, its `--help`, and here.
**Do not fold it back to 3.**

### 20.10.2 `--mml-spans` printed `FAIL` and exited 0 — the exit-code half is FIXED

**The exit code is fixed; the invariant it reports is still genuinely violated.** The previous version of this
section said "this is a real defect and it is not fixed here". That is stale: it is half fixed, and which half
matters.

```powershell
$env:Path = "C:\Qt\6.12.0\msvc2022_64\bin;$env:Path"
& build-ui\ui\akseq-qt.exe 'FF7PSF\101 The Prelude.minipsf' --mml-spans --exit-after 4000
```

**[measured]** prints

```
mml spans: total=4522 tracks=13 textBytes=14150 maxEndTick=10049 negatives=0 outOfRange=0 nonPositiveRanges=0
  track  1: spans= 118 endTick=9984
  ...
mml span tiling: overlaps=1143 gaps=0 FAIL: spans overlap within a track
```

and the process used to **exit 0**. **[measured 2026-10-12 against `build-mcp\ui\akseq-qt.exe`: exit 1]** —
`ui\main.cpp` now accumulates `ok` over `window.mmlSpanReport()` and calls `quitCleanly(ok ? 0 : 1)` (the
`--mml-spans` block, `:570–576`), failing on any line containing `FAIL`. That is the same shape its siblings
`--mml-click`, `--selftest-transport` and `--ui-strings` already used, and the same shape every other report
flag in that file uses. **A script can see the failure now.** The line numbers this section used to quote
(`:259–265` for `app.exit(0)`, `:267–277`, `:279–289`, `:291–303` for the siblings) have moved; they were
stale, not wrong about the behaviour they described.

What is left, and it is the real one:

1. **The tiling invariant is genuinely violated** — `overlaps=1143` on the Prelude. The MML span model
   produces 1143 mutually overlapping spans within a track, which is a real defect in the MML layer, not a
   reporting artefact. It went unnoticed for exactly as long as the exit code was unconditional: the failure
   was always printed, and nothing could fail on it. The exit code is fixed; **the 1143 overlaps are not**,
   and they are now visible to any script instead of needing a human to read the text output by eye.

> Also note `--mml-spans`'s other output is not itself a pass: `negatives=0 outOfRange=0
> nonPositiveRanges=0` are the *only* invariants it currently checks, and `overlaps`/`gaps` are reported
> without being asserted.

## 20.11 The NES/2A03 side has no repeatable hardware trace

`tools\psf_trace.ps1` (§20.8) is the PS1 answer and it **is** committed: it drives PSF-SPU-Player's own core and
writes an undecimated JSONL of every SPU register write, so a later reader can replay what the driver actually
did. **There is no NES/2A03 equivalent, and that is an absence in the repository, not an oversight in this
document.**

**What exists is not in the repository.** The FF3 captures live under `scratch\nes\`:

| Path | Size | State |
|---|---|---|
| `scratch\nes\ff3_battle2_song.jsonl` | 31,944,130 bytes | untracked (gitignored) |
| `scratch\nes\ff3_battle2_regs.jsonl` | 993,484 bytes | untracked (gitignored) |
| `scratch\nes\ff3_song1_regs.jsonl` | 364,004 bytes | untracked (gitignored) |
| `scratch\nes\apu_trace.py`, `mesen_apu_trace.py`, `mesen_record.py` | the capture scripts | untracked (gitignored) |

**[measured]** `git check-ignore -v` resolves all of these to `.gitignore:79` (`/scratch/`), and
`git ls-files scratch` is **empty**: not one file under `scratch/` is committed. So the trace is *remembered* —
it exists on the machine this round ran on — and a fresh clone cannot re-derive it. `scratch\nes\RESUME.md`
records 939,619 APU writes for `ff3_battle2_song.jsonl`; that number is a note about a file that a clone does
not have, and there is no committed schema or digest, so a new capture could not be compared with the old one
even by hand.

**What recording it would take** — named here so the next round does not have to re-derive the shape:

1. A **headless** run with an APU-write hook — Mesen 2, or the `mesen-mcp` fork's native MCP endpoint, with no
   window and never a fresh download carrying a `Zone.Identifier` stream (AGENTS.md §7). Never windowed, and
   never a `.cmd` launcher.
2. A **committed schema** for the trace record (frame, cycle, register, value, PC), so a reader does not have
   to reverse-engineer the JSONL.
3. A **committed digest** over the canonicalised trace, the way `psfinfo --digest` does it for PS1 (§20.6.6),
   so a capture that changes becomes visible instead of being trusted.
4. Committing the schema and the digest, **not** the multi-megabyte trace: the dump is a transcription of the
   music, and the same reasoning that keeps `--golden` output out of the repository applies.

**Deliberately not done this round.** It needs a headless emulator path, which is its own piece of work, and
this round does not launch Mesen. It is recorded as an absence (docs/47 U-6) so that no later round reads the
FF1/FF2/FF3 format documents (docs/35–38) as though a hardware register trace backed them: they rest on the
ROMs' own disassembly and the drivers' own constants, not on a recorded APU stream.
