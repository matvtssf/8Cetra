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
`README.md`, `README.ja.md`, `docs/20` and `docs/archive/handoff-gemini-ff5-import.md`. The historical statements in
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

## 4. FF5's `$D6` pitch slide lasts `operand1 + 1` ticks — the length was invented

The user: *"I believe pitch slides might be working just not accurately."* They were not accurate because the
**length** was a guess. The converter said so itself, tagged `[C]`:

> "FF5 has no length operand: the handler stores only the incremented delay and the target … so the length is
> the note's sounding duration."

The driver has a length, and the stepper spends it:

```
$0778  BC        INC A            ; A = operand 1 on entry (the dispatcher fetches it at $059C)
$0779  D5 C1 FA  MOV $FAC1+X,A    ; the glide's tick counter = operand1 + 1
$077C  3F 9C 05  CALL $059C       ; operand 2
$077F  D5 20 01  MOV $0120+X,A    ; the interval, as a signed SEMITONE offset
```

and at `$0AB8` the per-tick stepper loads the step from `$FB80/$FB81`, **decrements `$FAC1+X`** at `$0AC6`
and clears the step when it reaches zero. The setup at `$04BF` does `$FB41+X += operand2` — `$FB41` is the
note number the pitch routine at `$0527` consumes — recomputes the register and stores
`(new − old) / (operand1 + 1)` as the step. So the glide is **`operand1 + 1` ticks**, and operand 2 is a
signed semitone count, which is what FF7's `0xA4` second operand already is.

**Measured on the songs that use it:** `218 The Silent Beyond` is `$D6 00 xx` on all 44 of its events, so the
driver's glide is **one tick** while the notes it precedes sound for tens; `216 The Decisive Battle` is
`$D6 60 xx`, so 97 ticks. The old mapping used the note's duration — 10 to 100× too long.

The `nextSounding` parameter is **deleted rather than left unused**, so the next reader cannot reach for it
again. `tests/ff5_convert.cpp` gains 4 checks: every source slide reaches the output, FF7's length equals
`operand1 + 1` for every event, Silent Beyond's 44 glides are one tick each, and a negative control that the
old mapping cannot satisfy them.

**Still not modelled, and stated rather than papered over:** the driver's ramp is **linear in the pitch
register** (a period) while FF7's `0xA4` interpolates in semitones. The two share their endpoints and their
duration and differ in the middle, and no FF7 opcode can express a register-linear glide — so one `0xA4`
with the driver's own length and interval is the faithful conversion the target can carry.

---

## 5. Is the PSF export 1:1 with the sequencer? Now yes — sequence, tags and window

The user's last item: *"use 8cetra's MCP and export to PSF to ensure export is 1:1 with the sequencer."*
`tools/ff5/diagnostics/ff5_export_1to1.py` answers it with the application's own tools rather than by reading bytes:
export through `--export-psf` (the body the Export dialog's PSF entry drives), then start the app twice and
read the MCP's view of **A** the import and **B** the exported file loaded back through `akseq_load_song`,
comparing every track's event stream as `(tick, opcode, key)`.

**On `218 The Silent Beyond`:**

| comparison | result |
|---|---|
| musical identity `(tick, opcode, key)`, all 8 tracks | **identical** |
| event count and `end_tick`, all 8 tracks | **identical** (78/67/379/33/157/181/101/139; 3984/2040/17840/288/12768/12384/12480/12480) |
| advisory `duration` | differs on 158 events, **every one an opcode in 143–146 or 151 — the rest/tie family**, where the FF5 emitter writes the event's length and the FF7 decoder leaves 0 |
| `reached_end`, the loop flag and `loop_point` | differ (informational, below) |
| declared playback window | **304.741 s** import against **305 s** export — the same window, to the `m:ss` the tag format allows |

So **the sequence survives the round trip 1:1** — the export is a faithful re-encoding of what the sequencer
plays, and the byte-level differences are the encoder's, not the music's.

### 5.1 The tags WERE the host's, and are now the song's

MEASURED before the fix: `psfinfo` on the export reported `title = The Prelude`, `length = 4:19`, `fade = 9`,
`comment = Opening Credits` — the FF7 `101 The Prelude.minipsf` HOST container's own metadata — so the
exported Silent Beyond PSF declared the Prelude's **268-second** window against the **304.741 s** this
application computes for the imported song. Anyone playing the export in a real PSF player got the wrong
title and the wrong length.

**The Export dialog already collected the right values** — its PSF tab is prefilled from the song ("song
length, and fadeout time (automatically filled in based on song data again)") and its `title`/`artist`/
`comment` fields exist — and **nothing passed them to the writer**. `akseq::edit::exportSong` now takes an
`ExportTagOverrides`, `exportPsfTo` fills it from the dialog (or, for a menu-driven export, from the song's
own facts), and it is applied **only for an import**: for an FF7 song the source container IS the song, so
forcing our tags on would overwrite a comment the file owns.

**The trap that cost a round trip, recorded because it will be met again**: `psf::serialize` writes
`psf.tagSection` **verbatim** and never reads `psf.tags`, so the first version — which edited `tags` — wrote
the file with the host's tags and looked exactly like "the parameter was never passed". The section is built
in one place now (`psf::rebuildTagSection`, which `makeSelfContained` also calls), `exportSong` calls it after
applying the overrides, and `tests/psf_robustness.cpp` asserts **both halves**: that editing `tags` alone
does NOT reach the file, and that after the rebuild every override — and an untouched tag — survives a round
trip.

**Verified**: the export now reports `title = The Silent Beyond`, `length = 5:05`, `fade = 0:00`, and the
1:1 check's two windows agree.

**AND `psf_robustness` WAS NOT A CTEST TEST AT ALL.** `docs/04` §4.8 and the docs index both call it a gate
("Robustness gate (malformed input, §4.8) — 23 checks green"), the binary was built, and nothing in the suite
ran it. It is registered now as `gate_psf_robustness`; it is fixture-free by design, which is what makes that
safe. The suite is **84/84**.

**The two divergences that remain are informational, and none of them are hidden:**

1. `reached_end` reads `true` on the import and `false` on the re-decoded export, on every track. That is a
   model-state flag, not music.
2. Track 2's `loops` flag (`true` → `false`) and track 3's `loop_point` (785 → 781) differ between the
   FF5-converted model and the FF7 decode. Track 2 is the track that **ends** with `$F2 End` and carries only
   counted `$F0`/`$F1` loops, so `false` is the correct reading and the converted model's `true` is the flag
   that is wrong — again informational, since both play the counted loops and then stop.

Also measured while building this, and worth recording because it cost a call each: `akseq_song_fingerprint`
**refuses a `.spc`** (`not a PSF … (BadSignature)`) and, called with no argument, fingerprints the loaded
song's **display name as though it were a path** (`no such file: [The Silent Beyond] The Silent Beyond`).
Both are tool-surface defects, not export defects, and the script works around them by passing an explicit
path.

---

## 6. The flute's stuck loop: a counted `$F0` was also given the driver's for-ever back-edge

The user: *"The flute gets stuck in a loop (while the ending does loop and fade out, the flute plays different
notes than it currently is)."*

**The layer map came first, because the reports name instruments and the decoder numbers tracks.**
`FF5SNES/names.json` through the generated slot map, for `218 The Silent Beyond` (ordinal 51): slot **32 =
flute**, 33 = oboe, **34 = harp**, 35 = ebass, **36 = strings**, 37 = timpani. The song issues **no `$EA` at
all**, so the instruments come from the driver's per-track cells `dp $5D + 2t`, which for this snapshot read
`[32, 34, 34, 34, 36, 36, 36, 36]` — flute on track 0, harp on 1–3, strings on 4–7. That is what makes the
three reports checkable at all.

**The flute is track 0, and its stream ends with a COUNTED loop**: `$F0 07` at tick 3840 followed by seven
`$F1`s. The decoder also reports `loopsForever`, because its walk wrapped on that `$F1` — and the converter
emitted **both**: the counted loop as `0xC8`/`0xC9`, *and* the driver-wrap fallback `0xC8` at the same tick
closed by `0xCA LoopAgain`. Measured through `akseq_track`, track 0 came out

```
LoopStart(3840), LoopStart(3840), LoopUntil(3864), LoopAgain(3984)
```

so the flute repeated a **24-tick fragment for ever**, on top of the string ending that the transport
actually loops at (measured: `loop_start_tick 12480`, `loop_end_tick 17840`).

**The fix is one condition, and the condition is the tick.** The fallback exists for tracks that loop by the
driver's own means — a backward `$FA`/`$F9`, which the decoder reports as `loopsForever` + `loopAddress`. It
must not fire when the source's own `$F0` already sits **exactly at the tick the cartridge returns to**.
"Has an `$F0` somewhere" is not enough, and `107 The Battle` is why: its track 0 carries an `$F0` at 3840 but
its wrap is an `$FA Goto` back to tick **472**, so 3840 ≠ 472 and that song's for-ever loop is the driver's.
Silent Beyond's flute has `$F0` at 3840 against a wrap to **3840** — equal, so the source carries it.

**Verified on both songs**, through the application's own tools:

| | before | after |
|---|---|---|
| `218` track 0 (flute) | `LoopStart(3840) ×2, LoopUntil(3864), LoopAgain(3984)` | `LoopStart(3840), LoopUntil(3864)` + `End` |
| `218` tracks 1/4/5 | two `LoopStart`s at one tick | one, counted |
| `218` tracks 6/7 (the `$FA` strings) | `LoopStart(11712), LoopAgain(12480)` | **unchanged** |
| `218` song loop | 12480…17840 | **unchanged** (12480…17840) |
| `107` tracks 0–6 (the `$FA` wrap) | for ever | **unchanged** (for ever) |
| `107` track 0's wrap tick | 472 via `$FA` | **unchanged** |

`tests/ff5_convert.cpp` gains **6 checks** spanning both songs — no track may open two loops at one tick, the
flute in `218` must not repeat for ever, `218` must keep its two real for-ever tracks, and `107` must keep
its seven — so a future change cannot fix one song by breaking the other. `ff5_convert`: **78 checks passed,
0 failed**; the whole suite is **83/83**.

**What this does NOT fix in the same report**: the flute's *notes* in the ending are still whatever the decode
produces; the loop structure is now right, which is the part that was demonstrably wrong. The harp and
strings reports are untouched — see §7.

---

## 7. FF5's pan LFO ran at 24–82 Hz, because FF5's delay byte is not a frequency

The user's item 3 asks for "any extra effects like Tremolo or pitch slides" as well as the vibrato, and the
pan LFO was the last one still copied through a placeholder.

**FF5's `$DB PanLfoOn` has two operands and no separate rate byte — but it does have a rate.** The handler at
`$07E3`:

```
$07E4  BC        INC A            ; A = operand 1 on entry
$07E5  D5 C0 FA  MOV $FAC0+X,A    ; the LFO's tick counter = operand1 + 1
$07EB  7C        ROR A            ; A = (operand1 + 1) >> 1, the carry folded in
$07EF  D5 00 FB  MOV $FB00+X,A    ; ...and that IS the rate: $FB00 = (operand1 + 1) / 2
$07F3  3F 9C 05  CALL $059C       ; operand 2 = the depth
```

**And FF7's `0xBC` rate operand is HERTZ**, not a divider — `player.cpp` reads `m.panRateHz = cue.a` and then
computes `panWave = std::sin(2*pi*panRateHz*panSince)`. The old code put FF5's delay byte straight into that
slot, so the corpus's delays — 24, 36, 42, 44, 46, 48, 80 and 82, eight events over three songs
(`134 The Evil Lord Exdeath`, `207 Beyond the Deep Blue Sea`, `213 Intension of the Earth`) — became **24 to
82 Hz of pan oscillation**: a buzz, heard as a static image rather than a move.

**Two fixes, both from the driver rather than invented:**

1. **The rate** comes from `(operand1 + 1) / 2` — the driver's own `$FB00` — mapped onto FF7's grid by the
   **same anchor the vibrato uses** (the corpus's standard setting lands on the 6.25 Hz the vibrato anchor
   implies, scaling inversely, which is the direction both counters run). FF5's LFO speed in Hz is not
   established for either LFO, and the code says so.
2. **The depth is clamped to 127.** `panSwing = (panDepth / 128) * panWave * scale`, so past 127 it
   over-swings — and **two of the corpus's eight depths are 208 and 240**.

**Verified on the two songs that exercise it most:**

| song | source `$DB` | emitted rate | emitted depth |
|---|---|---|---|
| `207 Beyond the Deep Blue Sea` | delays 44/42/46/82/48/36, depths 20/20/20/**240**/20/**208** | **3, 4, 3, 2, 3, 4 Hz** | 20, 20, 20, **127**, 20, **127** |
| `134 The Evil Lord Exdeath` | delay 80, depth 40 | **2 Hz** | 40 |
| `213 Intension of the Earth` | delay 24, depth 20 | 6 Hz (the corpus standard) | 20 |

`tests/ff5_convert.cpp` gains **19 checks**: every emitted pan rate must be a musical frequency (1–20 Hz),
every emitted depth must stay inside FF7's full swing, every source `$DB` must reach the output, and a
negative control that the replaced mappings (82 Hz, depth 240) fail both assertions. `ff5_convert`:
**97 passed, 0 failed**; the suite is **84/84**.

---

## 8. "When notes play they automatically go to another pitch" — measured, and it is the BANK

This is the user's first and largest complaint, and it now has a number rather than a hypothesis.

**The measurement.** `107 The Battle`, its opening, 14 seconds of playback, every `NoteOn` cue's pitch
register read through `akseq_cue_log`:

| bank in play | NoteOn cues | at the **16383** ceiling | highest pitch |
|---|---|---|---|
| **FF7 sample bank** (what every FF5 import ran on) | 158 | **89** | 16383 |
| **FF5 sample bank** | 158 | **0** | 9908 |

**Eighty-nine of a hundred and fifty-eight notes were pinned at one pitch.** The FF7 bank's articulations
have unity keys around 37–40 against the FF5 bank's 69–74, so an FF5 note at key 65+ asks the pitch register
for more than its 14 bits hold and it saturates — the ascending figure flattens into a repeated note, which is
exactly what "the notes go to another pitch" describes. On the FF5 bank the same passage spans 655…9908 and
nothing clamps.

**Why the FF5 bank was not reachable, which is the actual defect.** `--replace-bank` was parsed in
`main.cpp` and passed **only** to `openSnesSongForCheck`, the FF4 ROM path. The FF5 `.spc` route had no
parameter for it at all, and the FF5 import's own `snesForceReplaceBank_` consumer was therefore reading a
flag nothing on that route ever set. MEASURED before the fix: `--spc … --replace-bank` reported
`"bank": "FF7 sample bank"`, i.e. the flag was accepted and ignored. Adding the parameter is the fix, and it
also made `--rom <ff5.sfc> --snes-song N --replace-bank` work, which it did not either:

```
before:  snes import: soundbank left as the FF7 bank
after:   snes import: soundbank REPLACED with the source game's own bank
         snes import: bank in use: FF5 sample bank (40 articulations)
```

**And one trap of my own, fixed in the same change and worth recording because the first version caused it.**
`openSpcBytes` now takes the flag, but the FF5 ROM route reaches it *through* `openSnesSong`, which has
already set `snesForceReplaceBank_` from its own argument — so an assignment in `openSpcBytes` CLEARED it and
the ROM route went back to "soundbank left as the FF7 bank". It is OR-ed for that reason.

**The program mode now follows the bank that actually exists, not the request.** A bare `.spc` carries no
samples — they live in the cartridge — so for a `.spc` opened without a ROM the FF5 bank cannot be built and
playback correctly falls back to the FF7 bank. The converter's `useSampleIdsAsPrograms` is therefore gated on
`bankOverride != nullptr`: without that gate, `--replace-bank` on a bare `.spc` made the sequence name FF5
**sample ids** while the FF7 bank sounded them, i.e. every instrument wrong and looking exactly like success.
The bank is now built *before* the conversion so the switch can follow it.

**Nothing about the interactive flow changed.** The mapping modal already offers both choices, with
"Convert Original" — the FF5 bank — as the default, bold, Enter-key button; "Arrange to Driver" maps to FF7
and discards the source's own modulators. What was broken was the scripted and auto-mapped route, which had
no way to reach the FF5 bank at all.

---

## 9. The FF5 tempo law, read off the driver and verified on the cartridge at two points

docs/44 §5.1 left this open ("a uniform, unresolved factor of about four", later retracted), and §7 above
recorded a tempo reading that turned out to rest on a wrong tick correspondence. Both are now settled, from
the driver's own code.

**The law is `sub_0304`:**

```
$0304  E4 9C     MOV A,$9C       ; A = dp $9C, the per-song scale byte
$0306  48 80     EOR #$80
$0308  EB 7D     MOV Y,$7D       ; Y = dp $7D, the tempo operand
$030A  CF        MUL             ; YA = A * Y
$030B  DD        MOV A,Y         ; A = the product's high byte
$030C  F3 9C 0A  BBC $9C.7,$0319 ; two branches on $9C's top bit
...
$031D  84 7E     ADC $7E         ; $7E += delta        <- an 8-BIT ACCUMULATOR
$031F  C4 7E     MOV $7E,A
$0325  90 5C     BCC $0383       ; no carry -> no tick
$0327  CD 00     MOV X,#$00      ; CARRY -> one musical tick
```

**`dp $9C` is `$80` in 68 of 68 snapshots** (`FF5SNES/*.spc`), so `$9C ^ $80` is zero, the product is zero,
the `$9C.7` branch adds the operand, and **`delta` IS the tempo operand**. That is exactly what this
converter already implements — what was missing was the proof that the operand is the whole of it. `$9C` is
now checked rather than assumed: `tests/ff5_convert.cpp` walks the fixtures and **fails the day one arrives
with another scale**, because with any other `$9C` the delta is `($9C ^ $80) * $7D / 256` and our tempo would
be silently wrong for that song.

**The constant is a SUB-tick rate, not the timer's.** The timer runs at `8000/(256 - dp $FA)` Hz — 36.36 Hz at
the corpus's `$FA = $24` — and `delta/256` of the sub-ticks are musical ticks, so the 222.22 Hz this file uses
is the rate the accumulator is clocked at. That is the whole of the "missing division by four":
222.22/36.36 = **6.11 sub-ticks per timer period**, a chain count rather than a division.

**Two cartridge verifications, both on the emulated frame clock:**

| song | operand | law predicts | cartridge measured |
|---|---|---|---|
| `218 The Silent Beyond` | 68 | 59.03 ticks/s → a **24-tick** harp note is **0.4066 s** | voice 1's onsets, **0.3993–0.4160 s** apart — within **2 %** |
| `107 The Battle` | 150 | 130.2 ticks/s = **162.8 BPM** | the reported BPM, which the independent MIDI agrees with |

The check is pinned in `tests/ff5_convert.cpp` (3 new checks): `$9C` uniform across the fixtures, and operand
68 predicting a 24-tick note inside 3 % of the measured window. **Measured: 0.4065 s.** `ff5_convert`:
**100 passed, 0 failed**.

**What that does to the remaining Silent Beyond question.** With a confirmed clock, the strings' onsets —
**0.9152 s** apart on the cartridge — are **54.0 ticks**, where our track 4 emits **96-tick** notes, and the
source bytes really do say 96 (`$21BF` `0x6B`, `$21C0` `0x5C`, `$21C1` `0x20`, every one duration index 2 →
`0x60`). So the mismatch is not a tempo error and not a dropped tempo change; it is either a different voice
being measured or a duration rule that does not apply to that passage, and it is the first item of the next
round.

---

## 10. The Silent Beyond's bend-slur is now an FF7 slur, because a tie has no pitch and a slur does

The user's second half of item 1: *"The Silent Beyond uses pitch bends near the end that simulate the
slurring. It'd be nice to have a special case here where we treat it like FF6 and FF7 slurring."*

**The figure.** The driver's `$D6` retunes the SOUNDING voice (`$FB41 += operand2`, then the pitch register is
recomputed — §4) and the sequence then holds that voice with a TIE, so the stream reads
`note, $D6, tie, $D6, tie, ...`: **one voice, one attack, repeatedly retuned**. The Silent Beyond's strings do
exactly this, 44 slides across the song.

**What FF6 and FF7 call that.** docs/55 measured both: the voice is held, the key-off is skipped, and the
next note RETUNES the sounding voice instead of re-attacking it. FF7 writes it as `0xCC SlurOn` ... `0xCD
SlurOff` **with the retuned keys as real notes inside the span** — and FF6's converter already turns FF6's
slur-flag run into exactly that span (`akao_snes_v4_convert.cpp`, Rule S-1). **A tie has no pitch of its own
and a slur does**, which is why a tie was the wrong event for this figure: the pitch the driver actually plays
was only in the `0xA4` operand, not in the note stream.

**The conversion.** The FF5 walk now accumulates a `$D6`'s interval in the already-decoded signed semitones
and, when the next hold arrives, emits

* `0xCC SlurOn` once per run,
* **a NOTE at `soundingKey + accumulatedBend`** instead of the tie,
* and `0xCD SlurOff` at the next new attack or rest — with a track-end close as well, so an open span cannot
  leak past the track's own `End` (the same rule the loop stack already follows).

A new attack or a rest ends the span because the voice is released there; the accumulated bend carries
forward across a run, because a phrase bends repeatedly without re-attacking.

**Measured, and the negative control matters more than the positive one:**

| song | `$D6` in the source | `SlurOn` emitted |
|---|---|---|
| `218 The Silent Beyond` | **44** | **14** |
| `213 Intension of the Earth` | 280 | 60 |
| `216 The Decisive Battle` | 6 | 6 |
| **`107 The Battle`** | **0** | **0** |

`107 The Battle` — the user's own example of the *other* complaint — carries no `$D6` at all, so it comes
through this change untouched; that is the negative control, and `SlurOn` can never outnumber `$D6` for any
song, because a span is only ever opened by a slide that retuned a held voice.

`tests/ff5_convert.cpp` gains **7 checks**: Silent Beyond's spans exist, every `SlurOn` is closed, **no span
still holds a tie**, no span is empty, every slurred note is a bend within an octave of the key it retunes,
and the two controls above. `ff5_convert`: **114 passed, 0 failed**; the suite is **84/84**. The PSF export
still round-trips — `ff5_export_1to1.py` reports **"every track's musical identity (tick, opcode, key)
identical: True"** with the spans in place, so the new opcodes survive the container.

---

## 12. The walk ended Tracks at a long counted loop, so Silent Beyond never reached its own tempo

This is the fix the whole Silent Beyond string item was waiting for, and it is §11's cause made real.

**The defect.** `kMaxRevisits` is 6 and it existed to stop a walk that circles for ever — for which ending
the track is right. But it applied to a **counted** loop as well, and a counted loop is merely *long*.
Measured on `218 The Silent Beyond`, track 0 opens `$F0 07` at `$1C65` and that loop needs eight visits, so
the walk hit the cap in the loop's sixth pass and **ended the track there** — discarding `$1C6A`..`$1D78`,
which is most of the track and which contains, three bytes past the loop, `F3 78`: the tempo operand **120**
the cartridge runs those sections at.

**The fix, and its two measured limits.** The cap now CLOSES a counted loop it cannot finish and resumes past
its `$F1`, losing only the loop's unspent passes:

* **Top-level loops only.** Resuming from *inside* a nest leaves the enclosing loops open and the converter
  then closes them at whatever tick the resume landed on, which produced a `$0xC8`/`0xCA` pair on one tick
  and, on track 3 of this same song, a stream the export could not round-trip — the import's track 3 ended at
  tick 480 and the re-decoded export at 288, turning a 1:1 check that had been green DIVERGENT. Track 0's
  `$F0 07` IS top-level, so the case that matters is covered and the case that broke the round trip is not.
* **An infinity still stops the track**, exactly as before.

**Recovered, measured through the application's own tools:**

| | before | after |
|---|---|---|
| track 0 commands | 17 | **85** (reaches `$1D78`'s `$FA Goto`) |
| tempo events | 8, none of them 120 | 8, **including period 27995** at ticks 4464 and 10800 |
| the song's running tempo | 68 (59.03 ticks/s) throughout | **120 (104.2 ticks/s)** in the string passages |
| the song's playback window | 304.741 s | **251.481 s** |

**And the arithmetic closes the user's report exactly.** A 96-tick string note lasts:

```
operand  68 ->  59.03 ticks/s -> 1.6264 s
operand 120 -> 104.17 ticks/s -> 0.9216 s
cartridge measured string onsets         0.9152 s
```

**0.9216 against 0.9152 is 0.7 % apart.** "The string notes play longer than they should" was never a note
length: the notes were right and the tempo was 1.77× too slow.

**Two more fixes that the recovery forced, both found by the export check rather than by inspection:**

1. **An `End` emitted after a `0xCA` is unreachable and the export drops it**, so a track whose unclosed loops
   were just closed with `0xCA` ends there. The test is the *stream's* last opcode, not a flag: the first
   version keyed on "did this code just close a loop", and the cleanup below can then delete that `0xCA` and
   leave the track with no terminator at all.
2. **A loop that opens and closes on one tick expresses nothing**, so it is not emitted. That pair was the
   one thing the export did not round-trip.

`tests/ff5_decode.cpp` re-pins two digests (with the old values recorded and the growth explained),
`tests/ff5_convert.cpp` replaces four checks that pinned the *truncated* decode with five that assert the
recovery, and `tests/ff5_walkable_export.cpp` re-pins `Victory's Fanfare` 291 → 304. **84/84 ctest green,
`ff5_convert` 120 checks 0 failed, and `ff5_export_1to1.py` reports "every track's musical identity
(tick, opcode, key) identical: True" — RESULT: the SEQUENCE is 1:1 with the sequencer.**

---

## 13. What this round did NOT finish

Stated plainly so the next round starts where this one stopped, not from scratch:

0. ~~THE PITCH CEILING.~~ **FIXED AND MEASURED in section 8** -- 89 of 158 NoteOn cues saturated at 16383 on the FF7 bank and 0 do on the FF5 bank, which is now reachable from both routes. The text below is the original reading, kept because the numbers it quotes are the ones section 8 confirms. An FF5 song opened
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
1. ~~The Silent Beyond's harp and string items.~~ **BOTH CLOSED.** The harp's timing matches the cartridge
   exactly (two instruments, section 11). The string notes were never too long -- the TEMPO was 1.77x too slow
   because the walk ended the track at a long counted loop before reaching F3 78; section 12 fixes that, and
   the recovered tempo puts a 96-tick string note at 0.9216 s against the cartridge's measured 0.9152 s.

   Original text follows. **The harp item is closed; the string item now has an instrument that can settle it and one
   unreproduced reading.** Everything below is measured.

   **THE INSTRUMENT, and why the old one could not do this.** `tools/ff5/diagnostics/ff5_oracle_counters.py`
   reads the driver's OWN note spacing instead of inferring it from pitch. The note byte handler does

   ```
   $03F5  CD 0F     MOV X,#$0F
   $03F7  9E        DIV             ; A = op / 15 (the note index), Y = op % 15 (the duration index)
   $03F8  F8 05     MOV X,$05       ; X = this voice's counter offset
   $03FA  F6 2F 19  MOV A,$192F+Y   ; FF5's duration table lives at ARAM $192F
   $03FD  D4 3C     MOV $3C+X,A     ; ...into THIS VOICE's counter at $3C + 2*voice
   ```

   and the per-tick routine decrements that counter once per musical tick. So the counter's **reload value is
   the written length and the gap between reloads is the spacing the cartridge plays** -- both in ticks, with
   no tempo and no onset model involved. The tool refuses to run unless the table at `$192F` matches FF5's
   byte for byte, which also proves the emulator is running the same song the snapshot holds (it does).

   **WHAT IT MEASURED, and it corroborates three separate things at once:**
   * **THE TEMPO LAW IS NOW CONFIRMED DIRECTLY.** Voice 4's 192-value notes are spaced **191.5 ticks** at the
     law's 59.03/s, and voice 1's 24-value notes **23.6 ticks** -- the gaps quantise to exactly the counter's
     own value, which is §9's law being read back off the hardware rather than inferred from onsets.
   * **THE DURATION INDEX IS THE REMAINDER**, from the driver's `DIV` above, and the table's live bytes are
     `C0 90 60 40 48 30 20 24 18 10 0C 08 06 04 03` -- so `0x6B` (107) is index 7, duration index 2, `0x60` =
     **96 ticks**, exactly as this converter emits.
   * **THE COUNTER RUNS TO EXPIRY.** Reloads happen from value **1** (181 of 189), not from a reset part-way:
     the driver processes the next note byte when the counter reaches zero.

   **THE CAUSE IS FOUND, AND IT IS A TEMPO THE WALK NEVER REACHED — not a note length at all.**
   The one reading that would not reconcile was voice 4's 96-value notes: the counter **descends its full
   value (median 95 steps over 114 complete traces)** and yet they are spaced **54 ticks** apart at the
   opening tempo. Those two facts are only compatible if the *tempo there is not the opening tempo*, so the
   next measurement was the tempo itself — `dp $7D`, read live beside the counters:

   | reload value (the note) | live `dp $7D` | implied rate | 
   |---|---|---|
   | 24 (the harp) | **68** | 222.22 x 68/256 = **59.03 ticks/s** |
   | 192, 191 | **120** | 222.22 x 120/256 = **104.2 ticks/s** — **1.77x** |

   So the strings play under a tempo operand of **120** while the song opens at 68, and a 96-tick note at
   104.2 ticks/s lasts **54.3 ticks at the opening rate — exactly the 0.9152 s the cartridge was measured
   at**, and exactly the number three rounds could not reconcile with the sequence's own 96. The notes were
   right all along; the tempo was wrong.

   **And the command IS in the snapshot**: `F3 78` (Tempo, operand 120) sits at ARAM **`$1C85`** and
   **`$1CDD`** — and this decode's walk never reaches either. It reports **NO `$F3` at all** for that song
   (`decoder: no '$F3' in this song's stream; took dp $7D = 68 from the SONG STATE`), so the conversion
   carries the opening tempo for the whole song while the cartridge runs those sections 1.77x faster.

   **A DETECTOR, because a miss like this was silent for three rounds.** `akao_snes_v3.cpp` now scans the
   region a decode actually walked for `$F3` bytes that no walked event claimed, and reports them as
   CANDIDATES with their addresses and operands. On `218 The Silent Beyond` it names `$1C82` (operand 65),
   **`$1C85` (120)**, `$1CB7` (68) and **`$1CDD` (120)**. It is a candidate rather than a fact -- an `F3`
   byte can occur in note data -- but it is the instrument the fix needs, and it is pinned by 4 checks in
   `tests/ff5_convert.cpp` (three on Silent Beyond, including that operand 120 and its address are named,
   and one control that `107 The Battle` does not claim a miss at that address).

   **THE WALK FIX ITSELF IS NOT DONE**, and it is now the single named blocker for this item: the song's
   tempo commands live in stream regions the walk jumps away from before reaching them, which is the same
   class as the unresolved-jump truncation docs/48 already records. What the next round has is the cause,
   the address of every missed command, the tempo the cartridge actually runs, and a detector that reports
   the miss instead of hiding it.

   **SO THE NEXT MEASUREMENT IS THAT TARGETED RUN, not another onsets pass.** Every pitch-based number in this
   section is suspect in both directions -- a bend or a tie holds one pitch across several notes (so several
   notes read as one long "note", which is why the strings showed a 6.99 s maximum span), and a repeated pitch
   reads as two notes that never started.

   **AND THE HARP ITEM IS CLOSED.** Voices 1 and 2 start together and their onsets are 0.399-0.416 s apart
   against our 24-tick notes at 0.4066 s -- and the counter probe now shows voice 1's 24-value notes spaced
   **23.6 ticks**, which is the same fact measured twice by different instruments. The three harp channels are
   not staggered on the cartridge either, and nothing about their timing is missing.

   **The other two things learned on the way, kept because they cost the most:**
   * **The headless fork runs at ~675 fps -- 11.24x real time** (measured: `frame_count` 4757 -> 8134 in
     5.00 s of wall clock). Every wall-clock timestamp is compressed by that factor, and it is why an earlier
     90-second capture "never reached the harp": it had played ~17 minutes of music and the song was long past
     it. `ff5_oracle_onsets.py` now clocks on `get_state`'s `frame_count`. **Any wall-clock timing taken from
     this emulator before that change should be re-measured**; the frame-based numbers in docs/44 §4.1 are
     unaffected.
   * **Voice <-> track is 1:1**, and the counter's own layout confirms it a third way: the counters sit at
     `$3C + 2*voice`, and the values each one holds match that voice's part in the decoded sequence.
   * **A tool bug, recorded because it produced a confident wrong answer**: `ff5_dump.cpp` read its optional
     positional fields without skipping `--spc`, so `src 51 --spc file` became `track = atoi("--spc") = 0`
     and reported **track 0 only**. The conclusion drawn from it — "this song has no `$F3` at all" — was an
     artefact of that filter. The positional parse stops at `--spc` now.

   The reference MIDI CANNOT stand in: `tools/ff5/diagnostics/ff5_layer_match.py` scores our eight tracks
   against the MIDI's eight and the best pairing is 72 hits out of 643 notes, so that file is a hand
   arrangement, not a transcription.
2. ~~The exported PSF's tags.~~ **Fixed in section 5.1** -- an import's export now carries the song's own
   title, its own playback window and no inherited comment; an FF7 export is deliberately untouched.
3. ~~FF5's `$DB` pan LFO.~~ **Fixed in section 7** -- the rate now comes from the driver's own `(operand1 + 1) / 2` and is emitted in Hz, and the depth is clamped to FF7's full swing.
4. **The FF5 note-key arithmetic** -- a per-track octave origin is still derived from the snapshot's
   `dp $3D + 2t` minus the track's net `$E5`/`$E6` count (`akao_snes_v3.cpp`). The driver's own law is
   `pitch = pitchTable[key%12] * tuning * 2^(key/12 - 4)` folded with its `SBC #$0A`, i.e. unity at key 69,
   and the FF5 bank's unity keys are 69-74 -- so the bank and the driver agree, while an independent MIDI
   (`I:\Music Work\SPC\ff5\The Battle.mid`) has the intro's four voices 3 semitones below this decoder's.
   **A new datum sharpens this**: the octave cells the heuristic reads are `[4, 4, 3, 3, 5, 3, 4, 5]` on
   `107 The Battle` (plausible live octaves) but `[0, 5, 0, 1, 0, 1, 5, 5]` on `218 The Silent Beyond` --
   five of eight outside the 3..7 band the decoder requires, so on that song the origin is the CONSTANT 6
   wherever the heuristic refuses. The values are still consistent with the address the driver's `$E4`
   handler writes, so the suspicion is about WHEN the snapshot was taken, not about the address.
5. **`tools/akseq_mcp_client.py`'s stdout pipe** (section 1) -- worked around in a scratch script, not fixed.
6. ~~The doubled `0xC8`.~~ **Fixed in section 6** -- it was the flute's stuck loop, not a cosmetic nesting
   artefact.
Reproduction commands for every number above are in the sections that state them; the probes live in `tools/ff5/diagnostics/` (with their own README):
`tools/ff5/diagnostics/ff5_oracle_pitch.py`, `tools/ff5/diagnostics/ff5_lfo_census.cpp`, `tools/ff5/diagnostics/ff5_tuning_dump.cpp`,
`tools/ff5/diagnostics/ff5_mcp.py`, `tools/ff5/diagnostics/ff5_loops.py` and `tools/ff5/diagnostics/ff5_export_1to1.py`.
## 15. FF5's sample loops now use FF6's exact schema, and FF6's builder was not touched

The user's report was "FF5's samples don't loop correctly", and the instruction was explicit: *"update the FF5
samples to follow FF6's schema ... just copy FF6's implementation of the sample conversion"*, *"I asked you to
fix FF5's samples not change FF6's"*.

### 15.1 What was wrong with FF5's loops

FF5's builder resampled every row to 44100 Hz and then chose the loop start by a **seam search**
(`chooseLoopStartBlock`) within a tuning budget. The loop length was therefore almost never a whole number of
source periods, and the builder PAID FOR THAT with a cents correction on the articulation — up to 57 cents
uncapped and 22 under the budget. A wrap that is not a whole period is a discontinuity, and a pitch correction
that hides the length error is an admission of it.

### 15.2 What FF6 does (docs/49 sections 15–17), and what FF5 does now

FF6 solves the loop EXACTLY and lets the RATE be the dependent variable:

* both ends must land on the PSX grid — a repeat address is a 16-byte block and the encoder stores 28 samples
  per block, so the start AND the sample end have to be multiples of 28;
* route A keeps the cartridge's 32000 Hz when the grid already allows it (no resampling at all, no pitch
  offset); route B picks `R = 896000 / g`, which puts both ends on the grid by construction;
* whole copies of the loop body are appended so the loop can be a whole number of periods;
* the wrap is then a splice of the same phase, so the cents correction has nothing left to say;
* the stored rate is folded into the articulation — whole semitones into `unityKey`, the remainder into
  `fineTuneCents` — because the SPU pitch register's 0x1000 means "the recorded rate" only for 44100 Hz.

FF5 now uses the same `ExactLoopPlan`, the same encoder and the same rate-fold law. MEASURED on The Battle's
bank: **40 articulations, 25 looped, 2 on route A (32000 Hz), 23 rate-moved onto the grid, 175 loop-body copies
appended, and no looped row carries a loop pitch correction any more.**

### 15.3 The one place FF5 cannot simply copy FF6: the gcd is not the only legal divisor

FF6's `planExactLoop` uses `g = gcd(length, start)` and nothing else. For FF6's library that is enough, because
its gcds are 16 or 32 (giving 56000 and 28000 Hz). Measured over FF5's 25 looped rows, that rule **fails
eleven**:

| rows | gcd | rate FF6's rule would force |
| --- | --- | --- |
| 17, 18, 30, 34 | 48 | 18666 Hz |
| 14, 21, 33, 40 | 64 | 14000 Hz |
| 22, 31 | 144 | 6222 Hz |
| 26 | 288 | 3111 Hz |

FF6's builder REFUSES the whole bank when a row cannot be placed. For FF5 that would refuse The Battle and six
other songs. **Every divisor of the gcd is also a legal alignment** — `d | start` and `d | length` both follow
from `d | gcd` — so FF5 searches divisors instead of only the gcd, and then prefers the rate closest to the
cartridge's own 32000 Hz. All 25 rows solve exactly, at 28000–56000 Hz (`scratch/lead/ff5_rates2.py` recomputes
the table from the library header). `d = 28` is route A and falls out of the same search rather than being
special-cased. That search is FF5's own function, `ff5PlanExactLoop`.

### 15.4 FF6 is untouched, and that is verified

The working file's FF6 builder, from `buildFf6BankForImport(` to EOF, is **byte-identical to HEAD** (compared
line by line, and `git diff` contains no changed line mentioning any FF6 identifier). An earlier attempt in this
round factored three of FF6's constants out to share them with FF5, and the user's reaction was unambiguous;
that attempt was reverted in full. FF5's bounds (`kFf5LoopRateMin/Max`, `kFf5LoopMaxCopies`) are deliberately
DUPLICATED copies of FF6's values, with a comment saying so, precisely so FF6's code can stay read-only.

### 15.5 The defect the test found: per-slot tuning copies lost the rate fold

The bank's per-slot tuning copies re-set `unityKey` from the slot's own tuning word, which no longer carries the
stored-rate fold. MEASURED before the fix: the tuning check reported a worst deviation of **801 cents** — about
the 28000 Hz fold — on the nine slots that carry a tuning word. The copy path now re-derives the fold from the
articulation's own `storedRateHz`; the same measurement is **1 cent**.

Two expectations in `tests/ff5_bank.cpp` changed with the schema, because the articulation's fields now mean
what they mean for FF6: the "reconstructs 69 - t" check and the 63..75 unity-key band check both remove the
stored-rate fold first. FF6's own `tests/ff6_tuning.cpp` restates the same law for the same reason — not calling
the builder's helper, so the check cannot agree with a bug in it.

### 15.6 Verification

* `ctest`: **84/84**, 100%. Zero warnings.
* `ff5_bank`: **110 checks, 0 failures**.
* In the shipped path: `akseq-qt.exe --rom <FF5> --snes-song 6 --replace-bank --selftest-reverb-bank` prints
  "FF5 bank: 40 articulation(s) (25 looped, 15 one-shot) ... 2 kept 32000 Hz (route A), 23 had their rate MOVED
  onto the 28-sample grid (route B), 175 whole loop-body copies ... no looped row needs a pitch correction",
  "bank in use: FF5 sample bank (40 articulations)", and the self-test PASSES.

### 15.7 What is still open

* The loop extension multiplies sample length for short-bodied rows (row 18 needed 30 copies). The bank is
  256,192 bytes of SPU-ADPCM, which fits the SPU's 512 KB, but a listener should confirm the extended rows do not
  dull or click — the wrap is now phase-exact, which is the part that was wrong.
* `storedRateHz` is now a field FF5's bank depends on; a future change that resamples without folding the rate
  would be silent except for the tuning check, which is why it removes the fold explicitly.

## 16. FF4's sample loops now use the same exact schema, with its warm-up copy kept

The user, after FF5 improved: *"We need to do FF4 too, by the way, just to make sure its samples are still fully
superior."* FF4 was the last builder on the OLD scheme, and it was the worst case of it: `chooseLoopRepeats`
lengthened a short loop until the 28-sample block grid's error was small, and the residual was paid as a cents
correction on the articulation. Measured on that scheme: the **flute and guitar -417.5 cents (four semitones)**,
the bass wavetable -97.5, the trumpet +80.5.

### 16.1 What changed

FF4 now uses the same schema as FF5 (`docs/57` section 15) and FF6: both loop ends land exactly on the PSX grid
with the RATE as the dependent variable, whole body copies are appended as the grid requires, and the stored
rate is folded into the articulation's `unityKey`/`fineTuneCents`. There is no length error left to correct.

**Measured after: all 22 FF4 articulations are stored off 44100 Hz, 0 rows carry a loop pitch correction, and the
bank is 150,208 bytes of SPU-ADPCM** (inside the existing 160 KB ceiling; the pre-extension bank was 104 KB).

### 16.2 FF4 keeps its warm-up copy, and the plan accounts for it

The encoder carries the ADPCM predictor's two-sample history from block to block, so the block at the loop start
would otherwise be encoded with the history the ATTACK left, while the player arrives at the wrap with the
loop's own history -- a click every loop, which is what "the flute is still not looping correctly" was. FF4's
builder already put a warm-up copy at the front and started the loop one copy in.

That is GEOMETRY, not a detail, so `ff4PlanExactLoop` solves for a loop that begins `attack + 1 body` and ends at
`attack + (repeats + 1) bodies`. `repeats == 1` is the ROM's own loop content, unchanged.

### 16.3 Shared, not copied

The divisor-grid search that makes FF4 and FF5 solvable was extracted to `chooseDivisorGridRate`, and FF5's
planner was refactored onto it. FF4 has its own geometry-aware planner on top. FF6's builder remains
byte-identical to HEAD: the helpers are new code placed ABOVE both old builders rather than edits to FF6.

### 16.4 Tests: four expectations changed because the schema changed them

Each one was rewritten to the new invariant, not relaxed to make a change pass:

* `flute.loopRepeats > 1` became an EXACTNESS assertion. The flute now needs no extension at all -- the rate
  alone lands its two-block loop on the grid -- and its length error and correction are both 0.
* The "long loops are never repeated" pin became "no looped row carries a correction, and every stored rate is
  in the band". Extension is now a property of the loop's gcd, not of its length, so the old invariant was
  describing the old chooser.
* The dbass periodicity formula now uses the row's own stored rate instead of a hard-coded 44100/32000.
* The articulation-tuning pin now includes the rate fold, restated independently as `ff6_tuning.cpp` does.

Results: `ff4_import` **1250 checks, 0 failures**; `akao_bank_collections` **649 checks, 0 failures**, including
"from RAM: 22/22 articulation(s) decode back above 18 dB" (the reference is now resampled to each row's stored
rate, so the SNR means what it claims); `ctest` **85/85**; zero warnings.

### 16.5 Still open

* FF4's bank relies on `storedRateHz` exactly as FF5's and FF6's do. A future change that resamples without
  folding the rate would be caught by `akao_bank_collections`' register check (register = 0x1000 * R / 44100 at
  the row's key) and by the tuning pins.
* `dist` repackaging after this commit is pending: a running `akseq-qt.exe` from another job holds the link
  (`LNK1104`), and that process is not mine to kill. The source, the tests and the `build-ui` binary are at this
  commit; the packaged copy lags by one relink.
