# 57 — Qt 6.12.0 LTS, the runtime beside the executable, and FF5's vibrato depth

This round has two halves that turned out to be one job: the user could not run the in-app MCP server, and
the FF5 vibrato was making every note a siren. The first was a Qt deployment defect and a Qt version
question; the second was found by measuring the cartridge, and both are recorded here because both were
resolved by measurement rather than by inspection.

---

## 1. "Qt6Widgets.dll was not found" — the build tree shipped no Qt runtime at all

### The report

> "you've gotta fix the MCP server, for some reason it keeps erroring out like QT6widgets.dll was not
> found, QT6gui.dll was not found qt6core.dll not found.."

### What was actually true

MEASURED: `build-ui\ui\` contained **zero** `.dll` files. `akseq-qt.exe` links Qt shared, so it started only
when its caller happened to have `C:\Qt\<ver>\msvc2022_64\bin` on `PATH`:

| path | Qt runtime present | launched by |
|---|---|---|
| `C:\Qt\<ver>\msvc2022_64\bin` (via `tools/devshell.ps1`) | yes | a developer's shell, `ctest` |
| `build-ui\ui\` | **no** | `docs/47` §2's own MCP command line, a Python `subprocess`, a double-click |
| `dist\8Cetra\` | yes (`tools/package_dist.ps1` deploys it) | the packaged product |

So the failure was not intermittent: the **development** binary, which is the one `docs/47` tells a reader to
run, could not start from anything except a shell that had already sourced `devshell.ps1`. The comment in
`ui/CMakeLists.txt` claimed the opposite — "a plain `ctest` or a manual launch works without a system-wide
PATH change or a deploy step" — and it was false in exactly the case the user hit. `VS_DEBUGGER_ENVIRONMENT`
covers a launch from inside Visual Studio and nothing else.

### The fix

`CMakeLists.txt` now defines `akseq_deploy_qt_runtime(target)`, a `POST_BUILD` step that runs `windeployqt`
against the built executable with the same flags `tools/package_dist.ps1` already used (`--release
--no-compiler-runtime --no-system-d3d-compiler --no-opengl-sw --no-translations`), and both targets that link
Qt call it: `akseq-qt` and `tests/gate_mcp_transport`. `platforms\qwindows.dll` comes with it, which is the
plugin without which the process aborts before any of this is visible.

**Verified**: with **no Qt on `PATH` at all** (`$env:Path -match 'Qt'` → `False`),
`build-qt6120\ui\akseq-qt.exe --spc "FF5SNES/107 The Battle.spc" --exit-after 3000` printed its full song
report, and `python tools/akseq_mcp_client.py --exe build-qt6120/ui/akseq-qt.exe --list` reported
`[akseq-mcp] listening on http://127.0.0.1:…/mcp` and all 35 tools.

### A second, independent cause of the same complaint

While driving the MCP from Python, `spawn()` in `tools/akseq_mcp_client.py` timed out at 120 s with `--spc`
and worked immediately without it. The cause is in the client, not the server: it opens the application's
stdout as a **pipe** and reads only one line of it, while loading an FF5 song prints a per-articulation bank
report. The pipe fills, the application blocks in `printf` **before the MCP socket is opened**, and the
client waits for a readiness line that can never arrive. `tools/ff5/diagnostics/ff5_mcp.py` therefore sends stdout to
a file. This is recorded rather than fixed in place because the client's contract is "read the readiness
line", and the right fix (drain the pipe on a thread, or let the caller choose) is a change to a shipped
tool that nothing in this round's objective needs.

---

## 2. Qt 6.12.0 LTS, which is the newest open-source LTS release

- **Qt 6.12 is the current LTS** ([Qt 6.12 LTS Released!](https://www.qt.io/blog/qt-6.12-released), 2026-09-30).
- Its **first** patch release is available to open-source users; later LTS patch releases are commercial-only
  ([Qt Releases](https://doc.qt.io/qt-6/qt-releases.html)), which is why 6.12.0 — not a later 6.12.x — is what
  this project installs.
- The installed kit is `C:\Qt\6.12.0\win64_msvc2022_64`.

### Why `aqtinstall` could not install it

`aqtinstall` 3.3.0 (the newest on PyPI) builds the path `<repo>/qt6_6120/qt6_6120/Updates.xml` — the **legacy**
layout. Qt 6.12 publishes per architecture instead
(`<repo>/qt6_6120/qt6_6120_msvc2022_64/Updates.xml`). MEASURED: the legacy path is **404**, the per-arch one
is **200**. That is a layout change in the repository, not a network problem, and no released `aqtinstall`
handles it.

`tools/install_qt_6120.py` therefore reads the repository's **own** `Updates.xml` — the package list, the
archive names and the build tag are the vendor's, not a list written here — and extracts with `py7zr`. Two
details cost a round trip each and are recorded in the file:

- the **directory** drops the `win64_` prefix the **package name** keeps (`qt6_6120_msvc2022_64/` holds
  `qt.qt6.6120.win64_msvc2022_64`);
- every archive on disk is **prefixed with the package's `<Version>` build tag**
  (`6.12.0-0-202609280346qtbase-…7z`), so a path built from `DownloadableArchives` alone is a 404.

The base package bundles eight archives; this project needs four (`qtbase`, `qtsvg`, `qttools`,
`d3dcompiler_47`) and deliberately skips `qtdeclarative`, `qtdoc`, `qttranslations` and the 30 MB software
OpenGL fallback. **69.6 MB downloaded.** The `qtsvg` **addon** package is not published for this arch yet, so
Qt6Svg comes from the base bundle — which is where `tools/package_dist.ps1` expected it and found it.

### Verified

- configure: `-- akseq-ui: Qt 6.12.0 at C:/Qt/6.12.0/win64_msvc2022_64/lib/cmake/Qt6`
- build: **zero errors, zero warnings** in the touched targets
- **`ctest`: 100% tests passed, 0 tests failed out of 83** on the Qt 6.12.0 tree
- the deployed exe runs with no Qt on `PATH` (above), and the MCP server answers

All operational references moved with it: `tools/devshell.ps1`, `tools/package_dist.ps1`,
`tools/build_voice.ps1`, `tools/selftests_all.ps1`, `tools/akseq_mcp_probe.ps1`, `run-cetra.ps1`,
`README.md`, `README.ja.md`, `docs/20` and `docs/handoff-gemini-ff5-import.md`. The historical statements in
`docs/17` (Q0 "Qt 6.9.3 installed") are left as the record of what was true then.

---

## 3. FF5's vibrato: the depth was copied, and bit 7 of FF7's operand is a 13x wider range

### The report

> "there are many sequence issues with FF5, when notes play they automatically go to another pitch, as if
> slurring is on of some sort … The battle theme is an example."

### The mechanism, and it is FF6's bug again

`player.cpp` reads FF7's `0xB5 VibratoDepth` operand as a **bitfield**:

```
centsRange = (raw & 0x80) ? 840.0 : 65.1;      fraction = (raw & 0x7F) / 128.0;
```

so **bit 7 selects a 13x wider range**. FF6's converter records paying for exactly this ("comically deep",
833 cents peak-to-peak; the fix is a clamp with bit 7 clear). FF5's replace-soundbank path passed the byte
through raw:

```cpp
case 0xD7: build.pushRaw(0xB5, "VibratoDepth", {c});   // c is FF5's byte
```

and FF5's depth byte is **195 in 97 of the corpus's 134 `$D7` events** (all 67 snapshots,
`tools/ff5/diagnostics/ff5_lfo_census.cpp`; the remainder are 196/197/199/201/203 and one 255). **195 has bit 7 set**,
so 840 × 67/128 = **439.7 cents peak to peak** — a pitch bend by a quarter tone, up and down, on every
vibrato in the game. The mapped path was wrong too, more mildly: `c / 2` = 97 → 49.3 cents.

### What the cartridge does — measured, not assumed

A headless Mesen watch of `107 The Battle.spc`, sampling the S-DSP register file per voice
(`$x2/$x3`; `tools/ff5/diagnostics/ff5_oracle_pitch.py`), shows the vibrato swinging **13–18 register units** on
centres of 4,560–6,086 — **3.7 to 6.8 cents peak to peak**. That song's own command is `$D7 0C 14 C3`, so
the measurement belongs to depth 195, rate 20.

### Why a linear scale is the right shape

`$D7`'s handler (`$07B7`) stores the depth at `$0121+X`; the per-pass LFO routine (`sub_0B43`, ARAM
`$0B43`) multiplies that depth by the voice's **own pitch register** (`$FC60/$FC61`, written by the note-on
path at `$043E`) and by the waveform value into `$FC40/$FC41`; the pitch writer at `$0CBF` **adds** that
16-bit value to the register. So FF5's vibrato is a **fraction of the pitch**, linear in the depth operand —
the opposite shape from FF6's, whose depth is a *divisor*. A proportional mapping with one calibrated
constant is therefore the faithful one:

```
cents  = depth * (7.0 / 195)
raw    = clamp(round(cents / 1.017), 1, 127)      // 1.017 = 2 * 65.1 / 128, FF7's narrow branch
```

**The rate is an anchor and is labelled as one.** FF5's rate operand is a countdown reload (`$FAA0+X <-
rate+1`), so larger is slower — the same direction as FF7's `6.25 / code`. The corpus's rate is **20 in 128
of 134 events**, and copying it made FF7 read `6.25/20` = **0.31 Hz**: a three-second wobble, not a vibrato.
The mapping puts the corpus's standard onto FF7's own standard (code 1 = 6.25 Hz). **What is not established
is FF5's rate in Hz**; the audit for it is the same pitch-register trace over one long note sampled *with
timestamps*, and the comment says so rather than implying the number was derived.

Both paths (replace and mapped) now go through the same pair, so the two modes cannot drift, and `$D9`
tremolo uses the same conversion because the driver gives it the identical state shape.

### Verified, on the song the user named

Through the sequencer's own modulation log (`akseq_spu_log view=modulation`, The Battle track 0, 512
records), the largest **in-note** pitch swing:

| | cents peak to peak |
|---|---|
| before (`battle_mod0.json`) | **98.7**, 50.1, 20.2 |
| after (`battle_mod0_after.json`) | **7.2** |
| the cartridge (`tools/ff5/diagnostics/ff5_oracle_pitch.py`) | 3.7 – 6.8 |

`tests/ff5_convert.cpp` adds 12 checks: no emitted `0xB5`/`0xB9` depth may have bit 7 set, the corpus's
standard depth must land in FF7's narrow branch at 4–12 units, FF5's standard rate must map to FF7 code 1,
each in **both** modes — plus a **negative control** that the two replaced mappings (97 and 195) both fail
those assertions, so the check cannot pass vacuously. `ff5_convert`: **68 checks passed, 0 failed**.

---

## 5. Is the PSF export 1:1 with the sequencer? The SEQUENCE is; the container's tags are not

The user's last item: *"use 8cetra's MCP and export to PSF to ensure export is 1:1 with the sequencer."*
`tools/ff5/diagnostics/ff5_export_1to1.py` answers it with the application's own tools rather than by reading bytes:
export through `--export-psf` (the body the Export dialog's PSF entry drives), then start the app twice and
read the MCP's view of **A** the import and **B** the exported file loaded back through `akseq_load_song`,
comparing every track's event stream as `(tick, opcode, key)`.

**On `218 The Silent Beyond`:**

| comparison | result |
|---|---|
| musical identity `(tick, opcode, key)`, all 8 tracks | **identical** |
| event count and `end_tick`, all 8 tracks | **identical** (79/68/379/34/158/182/101/139; 3984/2040/17840/288/12768/12384/12480/12480) |
| advisory `duration` | differs on 158 events, **every one an opcode in 143–146 or 151 — the rest/tie family**, where the FF5 emitter writes the event's length and the FF7 decoder leaves 0 |
| `reached_end`, the loop flag and `loop_point` | differ (below) |
| declared playback window | **304.741 s** for the import against **268 s** for the export |

So **the sequence survives the round trip 1:1** — the export is a faithful re-encoding of what the sequencer
plays, and the byte-level differences are the encoder's, not the music's.

**Three divergences remain, all outside the note stream, and none of them are hidden:**

1. **The exported file's tags are the HOST's.** `psfinfo` on the export reports `title = The Prelude`,
   `length = 4:19`, `fade = 9`, `comment = Opening Credits` — the FF7 `101 The Prelude.minipsf` container's
   own metadata — so the exported Silent Beyond PSF declares the Prelude's playback window (**268 s**) rather
   than the window this application computes for the imported song (**304.741 s**). Anyone playing the export
   in a real PSF player gets the wrong title and the wrong length/fade. This is the one item in this section a
   user would notice without an instrument.
2. `reached_end` reads `true` on the import and `false` on the re-decoded export, on every track. That is a
   model-state flag, not music.
3. Track 2's `loops` flag (`true` → `false`) and track 3's `loop_point` (785 → 781) differ between the
   FF5-converted model and the FF7 decode. Track 2 is the track that **ends** with `$F2 End` and carries only
   counted `$F0`/`$F1` loops, so `false` is the correct reading and the converted model's `true` is the flag
   that is wrong — again informational, since both play the counted loops and then stop.

Also measured while building this, and worth recording because it cost a call each: `akseq_song_fingerprint`
**refuses a `.spc`** (`not a PSF … (BadSignature)`) and, called with no argument, fingerprints the loaded
song's **display name as though it were a path** (`no such file: [The Silent Beyond] The Silent Beyond`).
Both are tool-surface defects, not export defects, and the script works around them by passing an explicit
path.

---

## 6. What this round did NOT finish

Stated plainly so the next round starts where this one stopped, not from scratch:

0. **THE PITCH CEILING, WHICH IS PROBABLY THE REST OF "the notes go to another pitch".** An FF5 song opened
   from a `.spc` plays on the **FF7 sample bank** by default: `akseq_status` reports
   `"bank": "FF7 sample bank"`, and `--replace-bank` does not change that on the `.spc` path (it is documented
   as a `--snes-song` flag; the `.spc` open reaches the same switch only through the mapping modal). FF7's
   articulations 32–41 — which is what FF5's own slot numbers 32–41 resolve to when no mapping is applied —
   carry **unity keys around 37–40**, while the FF5 bank's are **69–74** (measured,
   `tools/ff5/diagnostics/ff5_tuning_dump.cpp`) and the driver's own law puts unity at key 69. A low unity
   key means a high note asks for a register the 14-bit field cannot hold, and the measurement is
   unambiguous: in The Battle's opening run the cue log reports

   | key | 56 | 59 | 62 | **65** | **68** | **71** | **74** | **77** | **80** | **83** | **86** |
   |---|---|---|---|---|---|---|---|---|---|---|---|
   | pitch register | 10425 | 12397 | 14743 | **16383** | **16383** | **16383** | **16383** | **16383** | **16383** | **16383** | **16383** |

   **Eight consecutive notes at one pitch** — the ascending figure flattens into a repeated note, which is
   what a listener would call "the notes go to another pitch". The cartridge's own fills for the same song
   never exceed `$1C51` (1.77x unity) anywhere (`tools/ff5/diagnostics/ff5_oracle_pitch.py`). The vibrato fix
   in §3 removes one cause of that report; this is the other. Whether an FF5 import should default to the FF5
   bank, or keep the mapping modal's workflow, is the user's call, so it is recorded rather than taken.
1. **The Silent Beyond's three items** — the harp channel's missing delay, the over-long string notes, and
   the flute's wrong notes at the loop-and-fade ending. Not fixed. What IS now known about that song: its 44
   `$D6` events are all `$D6 00 xx` (one-tick glides, fixed above), its loop structure is track 0 `$F0` at
   3840, tracks 4/5 `$F0` at 12480/12096, tracks 6/7 a `$FA` back-edge to 11712, and track 2 ends with `$F2`.
   Reading those three reports against that structure is the next step, and the oracle is the instrument.
   The reference MIDI **cannot** settle them: `tools/ff5/diagnostics/ff5_layer_match.py` scores our eight
   tracks against the MIDI's eight and the best pairing is 72 hits out of 643 notes, so that file is a hand
   arrangement rather than a transcription of this sequence.
2. **The exported PSF's tags** (§5.1) — the export should carry the imported song's title and its own
   length/fade instead of the host container's.
3. **FF5's `$DB` pan LFO** — three songs, eight events; the pan-low/pan-high operand split and the `$FB00`
   rate are still copied through a placeholder.
4. **The FF5 note-key arithmetic** — a per-track octave origin is still derived from the snapshot's
   `dp $3D + 2t` minus the track's net `$E5`/`$E6` count (`akao_snes_v3.cpp`). The driver's own law is
   `pitch = pitchTable[key%12] * tuning * 2^(key/12 − 4)` folded with its `SBC #$0A`, i.e. unity at **key
   69**, and the FF5 bank's unity keys are 69–74 (measured, `tools/ff5/diagnostics/ff5_tuning_dump.exe`) — so the bank
   and the driver agree, while an independent MIDI (`I:\Music Work\SPC\ff5\The Battle.mid`) has the intro's
   four voices 3 semitones below this decoder's. That is one note's worth of suspicion, not a finding, and it
   needs the oracle to close.
5. **`tools/akseq_mcp_client.py`'s stdout pipe** (§1) — worked around in a scratch script, not fixed.
6. **The doubled `0xC8`.** Tracks 0, 1, 4 and 5 each emit **two `LoopStart`s at the same tick** — one from
   the source's own `$F0` and one from the decoder's `loopsForever` fallback. The music is unaffected
   (measured in §5), but the nesting is not what the source says and the loop counters are then reported
   oddly.

Reproduction commands for every number above are in the sections that state them; the probes live in `tools/ff5/diagnostics/` (with their own README):
`tools/ff5/diagnostics/ff5_oracle_pitch.py`, `tools/ff5/diagnostics/ff5_lfo_census.cpp`, `tools/ff5/diagnostics/ff5_tuning_dump.cpp`,
`tools/ff5/diagnostics/ff5_mcp.py`, `tools/ff5/diagnostics/ff5_loops.py` and `tools/ff5/diagnostics/ff5_export_1to1.py`.
