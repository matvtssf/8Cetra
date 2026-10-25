# Hand-off: FF5 (SNES AKAO V3) import — two user-visible defects left
> **HISTORICAL (verified 2026-10-25): this hand-off was consumed. §4a was fixed by 098e1bc (listed in the doc's own §6), the FF5 wrong-sample map by docs/44 §7.3i/j, and the bank-reachability defect by docs/57 §8. §4b has no later fix naming it (UNVERIFIED). Do not start a round from this brief.**


You are taking over an in-progress task in an existing C++/Qt codebase. Read this whole brief before touching
anything. It contains measured facts, the exact location of the two remaining bugs, and a list of dead ends
that have already been ruled out — **do not re-derive those, and do not repeat the mistakes listed at the
end.**

---

## 1. The repository and how to work in it

- Root: `C:\AI_Work\Akao_Sequencer`. Product name is **8Cetra** (the 8 is an octave mark). Git repo, remote
  `origin/main`. There is a `AGENTS.md` at the root — read it; its rules are enforced by the user.
- Build: run `tools\devshell.ps1` first (it puts `cl`, `cmake`, `ninja`, `ctest` on PATH), then
  `ninja -C build-ui`. One build tree: `build-ui`.
- Run the app: prepend `C:\Qt\6.12.0\msvc2022_64\bin` to `PATH`, then
  `.\build-ui\ui\akseq-qt.exe <args>`. **Always pass `--exit-after <ms>`** — `--report` hangs without it.
- Tests: `ctest --test-dir build-ui` — currently **62/62 green**. Keep it that way. The bar is **zero
  warnings**, not zero errors.
- The binary the user actually runs is `dist\8Cetra\8Cetra.exe`, produced by
  `pwsh -File tools\package_dist.ps1 -BuildDir build-ui` (note `-BuildDir build-ui`; the script's default is
  a stale tree). It zips to `dist\8Cetra-<commit>-win64.zip`. It **rebuilds first and refuses to package if
  the sources change mid-build** — another agent edits this tree, so a refusal is expected sometimes; retry
  rather than working around it.
- **Stage explicit paths. Never `git add -A`.** Fixtures (`FF7PSF/`, `FF5SNES/`, `*.sfc`, `*.spc`, `*.minipsf`)
  are never committed. Another agent has in-flight work in `FF5SNES/instruments.json`, `instrument_model.*`,
  `midi_io.cpp`, `instrument_panel.*`, `locales/*` and `docs/11-open-work.md` — **do not stage those.**
- Never launch anything through a `.cmd`. Never launch a Windows binary carrying a Zone.Identifier
  (SmartScreen prompt needs a human). Never kill a process another agent started.
- No emoji in the product. One `Theme` — no colour literals outside `theme.cpp`/`theme.h`.

---

## 2. The goal (the user's own words)

FF5 ROM import must be correct **end to end**, to the same standard as the FF1–4 and FF7 imports:

1. Replace Soundbank must actually replace the FF7 samples in playback, proved by exporting the song to PSF
   and auditing it.
2. The mapping modal must list only samples the music uses, not the resident sound-effect samples.
3. The ARAM pane's used/limit must be arithmetically consistent with what is playing.
4. Fix the decoder walk truncation that makes sample lists and note data incomplete.
5. FF5 must follow the same import standards/patterns as FF1–4 and FF7.

**1, 2, 3 and 4 are done and verified.** What is left is the two defects in §4.

---

## 3. Domain background you need

- **FF5 is the SNES AKAO V3 driver.** It is *not* FF7's PlayStation driver. The app plays everything through
  an SPU (PSX) model, so an FF5 import is converted to an AKAO V1 (FF7) sequence plus a replacement bank.
- **`tools\vgmref\vgmref_akao.py`** is a Python port of VGMTrans's AKAO handling; the VGMTrans C++ source is
  at `C:\SEDIT\vgmtrans_akao_source`. Useful as an independent reference for opcode semantics.
- Key FF5 facts, all measured (`docs/44-ff5-snes-akao-reference.md` is the project's reference document):
  - `$EA` = ProgramChange, and **`program == sample slot`**.
  - Sample slots: `0..7` are the driver's resident **sound-effect** samples; `32..41` are the song's own.
  - The sample directory lives in ARAM at `$1B00`; `DSP $5D` (DIR) gives its page (`$1B`).
  - The driver's per-track state is an **interleaved 2-byte record per track at `dp $5C`**: byte 1 is the
    track's current **instrument** (a sample slot), byte 0 is an unidentified field.
  - `dp $7D` is the tempo divider. `$F3` is a tempo command. `$FA`/`$F9` are relative jumps whose base lives in
    `dp $06/$07` and **cannot be recovered from a snapshot** — a known open question (docs/44 Q-17).

### The one trap that wasted the most time — read this twice

**The synthesised ROM image's ARAM sample area is entirely ZERO.** `buildFf5SpcFromRom` copies the driver, the
sample directory and the song data, but **not** the samples — the bank copies those straight from the ROM. So
any probe that tries to identify a sample by reading ARAM in the *synthesised* image will see zeros and report
nonsense. Read samples from the **ROM** (`rom[libraryRow.romAddress …]`) or from a real `.spc` snapshot (where
ARAM *does* hold them). Additionally, in a snapshot a slot's sample often begins **9 bytes (one BRR block) after**
the directory's raw start address: `data_start = s + 9 if aram[s:s+9] == DELIM else s`, where
`DELIM = 02 00 00 00 00 00 00 00 00`. Two of my probes got this wrong and produced 15 false "WRONG ROW"
results. See `tools\make_ff5_sample_library.py:97`.

---

## 4. THE TWO OPEN DEFECTS

### 4a. The mapping modal's **INPUT preview buttons** play FF7's samples

The user, in three successive reports:

> "clav plays ff7's trombone, chh plays ff7's horn, conga plays ff7's 'snare'"
> "strings is not playing the strings sample. trumpet is not playing the trumpet sample."
> "the samples have not changed and are still the FF7 samples" — clarified: **"the input preview buttons I mean"**

The input column is supposed to audition the **FF5 source sample** for that row. Instead it plays an FF7
instrument whose program number equals the FF5 slot number (slot 33 → FF7 program 33 = "trombone", 36 → "horn",
40 → "snare" — this is the signature to look for).

Where to look, in `ui\io_dialogs.cpp`:

- **~line 1271** — the bank the column uses:
  `const auto& ownBank = output ? targetBank_ : banks_.ff4Bank;`
  (`ff4Bank` is the generic **SOURCE** bank slot; it is named for FF4 because FF4 came first.)
- **~line 1272-1274** — the fallback: if `ownBank == nullptr` then `borrowed = true` and the column uses
  `targetBank_` (the FF7 bank) instead. **This fallback is the reported symptom.**
- **~line 1286** — `int program = snesId;` then an override from `inputPrograms_` (empty for FF5, so
  `program = snesId`).
- **~line 1307** — `image = (output || borrowed) ? banks_.image : kNoImage;`
- **~line 1338** — `playback_->playAuditionFromBank(bank, image, program, key, 100, previewReverb, previewNoise);`
- **~line 710** — the constructor: `targetBank_ = banks_.ff7Bank; if (nullptr) targetBank_ = banks_.ff4Bank;`

Where the preview banks are filled, in `ui\shell.cpp`:

- The FF5 modal is in **`openSpcBytes`** (declared ~line 6585), at **~line 6876**:
  `InstrumentMappingDialog mapDlg(theme_, ids, ff5Names, {}, instrumentModel_, this, {}, preview);`
  Before it: `preview.ff7Bank = lockedFf7ProjectBank(flattened_, playback_, "FF5 import step");`
  `preview.image = flattened_;` and (added by me at ~6870)
  `preview.ff4Bank = akseq::play::akaoSnesBankForImport("ff5", romBytes_, bytes, previewTitle.c_str(), &detail);`
- The FF4 equivalent is at **~line 7764**: `preview.ff4Bank = akseq::play::buildFf4BankForImport(romBytes_, {}, nullptr);`
- **The FF5 ROM route does not call the FF4 modal.** `openSnesSong` (~line 7499) has `if (ff5RomMode_)` at
  ~7523 which **writes a temporary `.spc` and hands it to the `.spc` path** ("openSpc already handles an FF5
  snapshot end to end: probe, mapping modal, conversion, bank choice, playback, metadata"). So the fixed code
  *is* on the ROM path.

### 4b. The imported FF5 song does not sound in the app, although the engine renders it audibly

Same session, reported separately: *"when I click 'Replace soundbank', I see all of FF5's samples in the
timeline, but they are not actually playing."*

**What is already measured and is NOT the cause** (do not re-check these):

| check | tool | result |
| --- | --- | --- |
| Engine renders this song with its own FF5 bank | `scratch\ff5\tempo\probe_render2.cpp` | peak 0.50873, RMS 0.155658, sound in **87/87** blocks |
| …and with the flattened FF7 image the app passes | same probe | **identical** numbers |
| Bank bytes == what the cartridge loaded | `scratch\ff5\tempo\probe_bank_vs_song.py` | **15 of 15** slots byte-identical |
| Row label position == row sound position | `scratch\ff5\tempo\probe_label_vs_sound.cpp` | **0 mismatches** of 15 |
| Bank envelopes | `scratch\ff5\tempo\probe_adsr_bank.cpp` | now `00 0F 0F 7F 04 01 01 04`, not all-zero |
| App plays and voices run | `--rom … --snes-song 3 --replace-bank --play` | `playing=1`, `bpm=184.46`, `bank="FF5 sample bank (15 articulations)"`, `spuChannels lit=2/24` |

So: bank, sequence, envelope, image and the renderer are all correct, and the app reports active voices. What
has never been explained is why the user hears nothing. **Look at the app's audio-device path** —
`ui\playback.cpp` (`Playback::load`, the render callback, `startAudio`/`stopAudio`) — rather than at the bank.

---

## 5. Instrumentation that already exists — USE IT FIRST

Everything below is committed. Do not rebuild it.

- **`AKSEQ_NAMES_TRACE=1`** is the project's trace switch. With it set:
  - at **modal construction** it prints one line per INPUT row, which answers 4a without a click:
    ```
    map input row 32   -> bank=ff4(source)   borrowed=0 program=32 articulation=15 of 15 name='strings'
    map input row 32   -> bank=target(borrowed) borrowed=1 ...      <- this IS the bug, if you see it
    ```
  - on **every preview press** it prints `map preview: <input|output> row N -> bank=… borrowed=… program=…
    articulation=… name='…' peak=N`
  - it also traces track-row naming (`names: track N program M ff4names … overridden … driver …`).
- **`AKSEQ_MAP_PREVIEW_DEMO=1`** presses the first row's two buttons and dumps the same facts. **Caveat: it
  runs only from `setPlayback` and has NEVER fired under any headless check I tried** (`--snes-song`,
  `--selftest-snes-modal`). If you can make it fire, that is a real win.
- Useful flags: `--report <open|songlist|tempo|meter|reverb|map>`, `--play`, `--exit-after <ms>`,
  `--screenshot <path>`, `--selftest-snes-modal`, `--selftest-transport`, `--selftest-ui`, `--selftest-edit`,
  `--selftest-reverb-bank`, `--selftest-dividers`, `--nes-rom`.
- `build-ui\tools\psfinfo.exe` (`--disasm`, `--tempo`), `build-ui\tools\ff5tempo.exe`.
- `C:\AI_Work\PSF-SPU-Player\source\build\mingw32-release\psf_spu_trace.exe <file.psf> <out.jsonl> [secs]` —
  run with `C:\msys64\mingw32\bin;C:\msys64\usr\bin` on PATH. This is the render oracle that caught several
  defects; it reports every SPU register write, KEYON events, and voice snapshots.
- Scratch probes live in `scratch\ff5\tempo\` — read them before writing new ones. The valuable ones:
  `probe_render2.cpp` (audibility), `probe_bank_vs_song.py` (bank vs cartridge), `probe_label_vs_sound.cpp`
  (label vs sound), `probe_slotmap_snapshot.py`, `probe_aram_provenance.cpp`, `probe_adsr_bank.cpp`,
  `probe_tracks.cpp` (per-track walk census), `probe_ratio.cpp`, `sweep_conversions.py` (all 67 songs through
  the real import path).

---

## 6. What is already FIXED — do not redo, and do not regress

| commit | defect (each found by measurement, not inspection) |
| --- | --- |
| `a855419` | The synthesised ROM image carried **no DSP block**, so `DIR`=0 pointed the sample directory at ARAM `$0000`. `DIR=0x1B, ESA=0xD2, EDL=0x05, MVOL=0x7F` are measured boot constants — identical in all 68 snapshots. Only 3 of 10 song samples were loading. |
| `303ca07` | The AKAO header's **`id` was 0**, so the exported PSF's driver initialised and then idled (245 writes / 2 KEYON vs a working export's 2486 / 188). |
| `fe01949` | The mapper listed the **resident SFX slots**; and the ARAM budget came from the FF7 512 KiB on an SNES song. |
| `53d8eca` | A desynchronised walk read the **ARAM sample area as notes** (song 38: seven tracks with 0 commands and 20,000 phantom notes each; song 22: 93,905). Adopted a **2048-note per-track ceiling**, measured as twice the corpus's busiest real track (1,078). All 67 songs now convert (was 63), with both pinned decode digests unchanged. |
| `d3d9d01` | `buildFf5BankForImport` left `articulationNames` **empty**, so every FF5 row fell through to the FF7 catalogue whose program 0 is named **"Sine Wave Mid"**. `MainWindow::ff5BankWithNames` attaches FF5's vocabulary from `FF5SNES/names.json` via `kFf5SlotMap`. |
| `3278c2b` | The driver's **per-track instrument** was read as `dp $5C+t` / `$5D+t` when `$5C` is an interleaved 2-byte record per track. Measured **544/544 (100%)** for byte 1 of each record being a valid slot versus **142/544 (26%)** for byte 0. Now `srcnDp = aram[0x5C + 2t + 1]`, and the converter emits each track's starting instrument. |
| `14b1324` | The FF5 bank's ADSR was **all zero** — on the PSX SPU an attack rate of 0 means the envelope never opens, so the voice is silent however correct its sample address is. Now uses `ff4AdsrFields()`, the project's own neutral full-sustain envelope that the NES bank already used. |
| `f454ce2` | The ARAM pane must describe the **OUTPUT** driver (`runningDriver()`), not where the song came from. Reads `45 KiB of 512 KiB … driver 'ff7' (PSX)` now. |
| `098e1bc` | The FF5 modal never set **`preview.ff4Bank`** (the SOURCE bank), so the INPUT audition column borrowed the FF7 bank. |
| `b0e1405`, `720557f` | The traces described in §5. |

Latest package: `dist\8Cetra-720557f-win64.zip`.

---

## 7. Mistakes I made — please do not repeat them

1. **I reported "fixed" three times on §4a without it being fixed.** Verify against `dist\8Cetra\8Cetra.exe`
   (the binary the user runs), not `build-ui\ui\akseq-qt.exe`, and be able to say what your check would do if
   the change were absent. A check that passes before and after has verified nothing.
2. **I reasoned from code comments instead of measuring.** Two separate comments in this tree described the
   right intent while the code did the opposite (`articulationNames`, `preview.ff4Bank`). Read the code.
3. **I trusted a hypothesis that "worked".** A walk bound based on the song's data end converted all 67 songs
   and was still wrong — it cut real notes and cost a fixture its envelope commands. The pinned digests in
   `tests\ff5_decode.cpp` caught it. **If you change the decoder, both pinned digests must stay unchanged**;
   if one moves, prove the removed data was phantom before re-pinning, and say how.
4. **I spent hours on the PSF *export* path while the user's live symptom was in the *app*.** Prioritise what
   the user sees and hears.
5. **I built probes on an unverified assumption** (that the synthesised image's ARAM holds sample bytes) and
   got 15 false negatives out of it. State a probe's assumption and test it before trusting its output.
6. **A "stray: 8" test failure was a count, not a value** — I misread it and chased a phantom. Read test
   output carefully.

---

## 8. Deliverable expected from you

1. Find and fix §4a and §4b. For each: name the file and line, show the measurement that identifies the
   cause, make the edit, and show the measurement afterwards.
2. Keep `ctest` at 62/62 and warnings at zero.
3. Commit each verified increment to `origin/main` with **the evidence in the message body** — which binary
   you verified, which check you ran, and what that check would have done without your change. Stage explicit
   paths only.
4. Repackage with `pwsh -File tools\package_dist.ps1 -BuildDir build-ui` and tell the user the zip name.
5. If you cannot fix something, say so plainly and give the user the exact command that would produce the
   missing evidence — do not dress a diagnosis up as a fix.

Do not add GM numbers to FF5's instrument names: the user has said explicitly they will do that themselves,
and another agent is already on it.
