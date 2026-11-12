# 176 — N64 input drivers: the six 2026-11-12 reports, measured and fixed

**Status: executed 2026-11-12.** The user's commission (verbatim, from the shipped 0.8.8 build —
`dist\8Cetra\8Cetra.exe`, built 2026-11-12 07:01 from HEAD `51e7b9dc`):

> 1. "the instrument lists are not actually from the N64 inputs, they're showing ff7 inputs"
> 2. "Sample loops are still broken, At keast for Zelda. they click."
> 3. "whem ;padomg a miniusf file the preview song lists loads? that's odd. It should just load the song I load."
> 4. "End Credts * are playing the wrong samples unless instruments are changed, my guess is that it's
>    playing the instruments from the song before it"
> 5. "The song list should populate with the song names attached to the song it's playing, not just the seq name"
> 6. "the release envelopes are too short compared the original game"

And: *"remember we have a usf MCP we can use as oracle. Please add it to the list of tools if it isn't
added already."*

Evidence tags as in docs/README.md. Every number below was measured on this machine; the commands and
artifacts are named. Scratch evidence (not committed, pruned by class): `scratch/n64/work/audit-2026-11-12/`.

---

## 176.0 The oracle is now a live tool (and the BEFORE binary is frozen)

**The USF MCP is registered.** `C:\Users\I'm Mat Man\.dsh\profiles\desktop\cordis.patch.yml` gained a
`mcp-usf-oracle` row (`@deepseek-ai/dsh-mcp-client`, stdio, `python`, the server under
`scratch/n64/oracle/mcp/`), the profile hot-reloaded, and the nine tools are live as
`mcp__usf-oracle__usf_load / _run / _state / _channels / _players / _notes / _commands / _render / _mem`.
docs/169 §7.2 is updated from "instructions; not registered" to registered. The server's own
`--self-test` is 11/11, `mcp/test_mcp_stdio.py` is the transport proof [M].

**A BEFORE binary is frozen** because the dev exe was locked by the user's own running window
(PID 30876, "8Cetra — 104 Anxious Heart.minipsf"; not killed - the file was renamed):
`build-ui\ui\akseq-qt-before.exe` and `scratch/n64/work/audit-2026-11-12/akseq-qt-before.exe`. Every
AFTER claim in this document was re-measured on a freshly linked binary, and finally on the repackaged
`dist\8Cetra\8Cetra.exe`.

---

## 176.1 Report 4 — "wrong samples unless instruments are changed": the set image carried no blob names

**Root cause [M][C].** The N64 import needs the game's **sequence-table id** to index the Zelda64
`gSequenceFontTable` (`n64_bank.cpp:2677-2725`: `resolveAudioTableEntry(tables.sequenceTable, id)` +
`tables.sequenceFonts[id]`). It got that id from the Sequence blob's NAME (`parseOotSequenceId`,
the `e71107bb` fix). But:

* `buildSetImage` serialises each blob as `{kind, offset, size, reserved}` and **no name**
  (`n64_set.cpp:396-408` [C]); `parseSetImage` reconstructs blobs with empty names.
* The registered `n64` driver imports through the BYTES overload
  (`builtin_inputs.cpp:328-338` -> `importN64Set(bytes.image, ...)` -> `parseSetImage`), so by the time
  the importer runs every blob name is gone.
* With no name, `bankSequenceId` fell back to `options.sequenceIndex`, the DENSE blob ordinal. The OoT
  ROM locator packs the 109 non-empty sequence-table entries and skips the size-0 pointer entry at table
  index 87 (`aliases=87->40`), so blob B <-> table id T: T = B for B <= 86, T = B + 1 for B >= 87.
  Every OoT sequence at table id >= 88 therefore read the NEXT sequence's font list.

**Measured, same ROM, same sequence, the two call routes disagreed [M]:**

| route | command | font list | program uses | articulations | samples | worst SNR |
|---|---|---|---|---|---|---|
| in-memory set (names intact) | `psfinfo --n64-import "<Zelda64N64 .n64>" 102` | [33] | **147/147** | 12 | 11 | 33.2 dB |
| shipping driver route (bytes) | `akseq-qt.exe --n64-rom "<Zelda64N64 .n64>" --n64-song 102` | [9] | **126/147** | 10 | 8 | 0 dB (sentinel) |

Blob 102 is named `seq_103.aseq` = OoT `NA_BGM_STAFF_1` = **End Credits A**; the oracle independently
identifies 82a as seq 103 / font [33] [M]. 21 program uses kept a previous program and the whole song
played a neighbouring sequence's soundfont — the user's report, and the reason changing the instrument
appeared to fix it.

**Fix (n64_import.cpp, n64-core).** `recoverZeldaBankSequenceId()` recovers the table id from the
AudioTables descriptor's `SequenceTable` rows: the nonzero-size rows, in order, are exactly the packed
Sequence blobs; sizes are corroborated and any disagreement is named. Order of precedence: blob name
(in-memory routes) -> descriptor recovery (bytes route) -> dense index (last resort, named). The report
says which one answered, e.g. `bank: sequence table id 103 recovered from the AudioTables descriptor's
non-empty rows and their sizes`.

**After [M]:** `--n64-rom <rom> --n64-song 102` reports `sequence table id 103 recovered …`, `font list
[33]`, **147/147** program uses resolved, 12 articulations, 11 samples, worst SNR 33 dB — identical to
the in-memory route. The user-visible song titles on that route now read "82a End Credits A" (176.4).
The oracle's per-note identity is the independent confirmation: every one of 82a's first 40 note-ons is
font-33 instrument 6/14; font 9 maps instrument 6 to different samples and has no slot 14 at all [M].

**Affected fixture rows** (table id >= 88, all fixed by the same change): 20 Kaepora Gaebora, 29 Mini
Game, 38 Dinosaur Boss Battle, 41 Potion Shop, 45 Open Door of Temple of Time, 62 Ice Cavern, 64 Water
Temple, 67 Shadow Temple, 68 Gerudo Valley, 71 Kotake & Koume, 74 Ganon's Castle Bridge, 75 Ganon's Castle
Underground, 77 Ganondorf Battle, 78 Escape from Ganon's Castle, 79 Last Battle, 80 Seal of Six Sages, 81
Ocarina of Time, 82a/82b/82c/82d End Credits A-D, plus the `LOZ57` file-select row at id 87.

## 176.2 Report 1 — the instrument list was the FF7 catalogue

**Cause [C][M].** `n64_bank.cpp:2292` clears `bank.articulationNames`, and the N64 driver leaves
`ImportedSong.instrumentModel` empty, so `InstrumentPanel::bankCarriesNames()` answered false and the
Instruments tab fell back to `instrumentNames_` — the FF7 name catalogue loaded once at startup.
Measured headless with `AKSEQ_INSTRUMENT_LIST_DUMP=1`: `instrument list: 128 row(s), names from the FF7
catalogue`, rows `000 Sine Wave Mid / 001 Bsine / 002 prophet / 003 moog` on an N64 document [M].

**Fix (ui/shell.cpp, ui/instrument_panel.*).** For `driverId_ == "n64"` the shell builds the document's
instrument model from the bank the import just built (`n64InstrumentModelFromBank`): one row per
`programMap` program — **"N64 program <n>"** melodic, **"Drum <percussionIndex>"** percussion, SOURCE
"N64 bank articulation a (SPU 0x…)". The panel takes it through `setSourceModel` and its heading states
the scheme ("· N64 SOURCE BANK"). Reset when a non-N64 document loads.

**After [M]:** `INSTRUMENTS (1) · N64 SOURCE BANK`, row `000 N64 program 0`, NAME `N64 program 0`,
SOURCE `N64 bank articulation 0 (SPU 0x2000)`; the ROM route shows `INSTRUMENTS (12)` (12 programs for
End Credits A). The dump's FINAL line is `1 row(s), names from the caller's model` — the leading
`128 row(s) … FF7 catalogue` blocks in the same log are mid-load pre-adoption rebuilds, and NOTES.md now
says so explicitly. **Regression [M]:** an FF7 PSF document still lists `INSTRUMENTS (128)` with
Sine Wave Mid/Bsine/prophet, and `--selftest-n64` asserts that.

## 176.3 Report 3 — one `.miniusf` opened the whole folder and the picker

**Cause [M].** `n64_preview.h`'s USF route treats a FILE and its parent folder identically
(`looksLikeUsfSource(path)` -> `loadUsfSource(folder)`), so picking `82a End Credits A.miniusf` opened all
108 extractable songs and `openN64Rom` raised `SongListDialog::Mode::N64`. Measured: `--n64-rom
"Zelda64N64\82a End Credits A.miniusf" --n64-song 82` reported `member 82 of 108`; with no `--n64-song`
the (hidden) run imported "04 Fairy Flying" — the wrong song [M].

**Fix (ui/n64_preview.h `loadUsfSingleSong` + shell.cpp `openN64Rom`).** A picked `.miniusf`/`.usf` FILE
builds the same companion-ROM table-aligned set (fallback: the file's own set) restricted to that one
song, with `N64LoadedSet::singleSong`; the shell imports it directly and raises no picker. Open > Folder
on a USF folder is unchanged (full list + picker).

**After [M]:** `--n64-rom "Zelda64N64\82a End Credits A.miniusf"` -> `member 0 of 1`, `member 0: 82a End
Credits A`, sequence 102, `28 tracks | 985 notes`; the Songs tab reads "1 songs in collection"; a
manually opened picker has 1 row. The no-companion-ROM branch was exercised too ("1 song '82a End Credits
A'", named bank degradation) [M].

## 176.4 Report 5 — the list showed `seq_<id>.aseq`, not the song's name

**Cause [M].** The USF-folder route already listed rip titles, but the ROM / extracted-set route names its
rows from the locator's blob names (`seq_0.aseq … seq_109.aseq`) because `fillN64Songs` takes
`blob.name`. Measured: the ROM route's Songs tab and picker were 109 `seq_*.aseq` rows and the loaded row
read "seq_103.aseq" [M].

**Fix (ui/n64_preview.h `attachCompanionUsfTitles` + song list surfaces).** When a USF rip sits beside the
ROM (it does in the fixtures), each row is titled from `UsfSongInfo` matched by `sequenceTableIndex == the
set's dense Sequence-blob ordinal` (no offset; verified 82a -> blob 102), the row order is unchanged, and
the blob name is kept as `N64SongEntry::sequenceName` and shown as SECONDARY text (Songs tab and picker
info column FILE row + tooltip). Non-N64 modes pass an empty subtitle list.

**After [M]:** 109 rows titled e.g. "82a End Credits A [Active]" with `seq_103.aseq` as the secondary
line; the Song Info tab and the window title use the song's name. `--selftest-n64` pins "Zelda64 ROM
titles: 105 of 109 row(s) named by the rip". (The four unnamed rows have no USF song.)

## 176.5 Report 2 — the Zelda sample-loop law, measured (and the click)

The oracle (§176.0) measured the loop law on 20 s HLE renders and byte-verified every header against the
OoT ROM's own `AdpcmLoop` records [M]:

* the RSP loops over exactly `end - start` SOURCE SAMPLES, `end` EXCLUSIVE, and start/end are NOT
  16-frame aligned (01 Title Theme: start 47434, end 55394, len 7960 samples = 248.75 ms);
* at each loop restart the engine reloads from frame `ceil(start/16)` using the 32-byte predictor state at
  the `SETLOOP2` operand; the resampler's 4 taps at the seam read `[end-4 .. end-1]` then
  `[start .. start+3]` — the loop body is CONCATENATED, not padded;
* **negative result:** there is NO extra interpolation block past `end` and NO duplicate of `start`
  belonging to the loop.

Our transcode already truncates to `loop.end` and sets `loopStart = header.start`, so the loop body
length is right. The two click mechanisms left were structural: (a) the "exact grid" route — the only one
that makes the loop an exact multiple of the PSX's 28-sample block — was gated to 32000 Hz sources, so
every OoT row (tunings 0.63/1.26/2.32 … -> source rates like 20158.7 Hz) took the block-grid snap with its
46-49-cent loop-length residual, and (b) that route hid the resulting seam with a crossfade toward
`input[startOut-28..startOut-1]`, which is PRE-LOOP intro material, not the N64 seam history.

**Fix (n64_bank.cpp, n64-core).** A new `planGeneralExactLoop` generalises the exact-grid rate law
to any source rate: for a loop body of `d` samples it stores at `R = 28·sourceRate/d` with `d` dividing
`gcd(start, total)`, extending the body by copies until an in-band `d` exists, and placing the loop start
on the period grid with at least one body copy before it — so the material physically preceding the loop
start in the encoded stream is the body's previous period and the encoder's predictor history at the
loop-start block matches the history the wrap will bring. Encoding is continuous across the seam; the
32000 Hz solver is unchanged and still tried first. Both bank models now report the route:
`loops: N looped use(s): E exact / G general / S snapped / D dropped`.

**Measured on the user's own OoT Rev A ROM [M]** (`psfinfo --n64-import`):

| song | snapped uses before -> after | worst snap residual before -> after |
|---|---|---|
| Title Theme (seq 30) | 33 -> **6** | 5 c -> **4 c** |
| End Credits A (seq 102) | 133 -> **13** | 28 c -> **4 c** |

Rows on the exact/general routes report **0 cents** loop-length error. Cost: Title 150,064 -> 234,576
encoded bytes (+56 %), 82a 328,960 -> 389,792 (+18.5 %); both fit the ARAM window (82a: 397,984 of
524,288 bytes including the 8 KiB base).

**The part that is NAMED OPEN, with numbers.** The seam metric is
`|first sample after the wrap - last sample before it|` normalised by the body's p99 sample step, measured
on our encoded stream decoded with the Player's carried ADPCM history, against the soundfont's own VADPCM
decoded under the oracle law [start,end):

| loop body (samples) | source seam | our seam before | our seam after |
|---|---|---|---|
| 9682..27693 (18011) | 0.91 | 1.2x | **0.1x** |
| 23626..31472 (7846) | 0.68 | 3.1x | **0.4x** |
| 19044..27578 (8534) | 0.59 | 3.0x | 2.6x |
| 5787..8456 (2669) | 0.61 | 9.7x | 3.1x |
| 9946..32149 (22203) | 0.01 | 7.1x | 4.7x |
| 16882..36435 (19553) | 0.43 | 6.2x | 7.0x |
| 19408..55209 (35801, 32000 exact route) | 0.40 | 4.7x | 4.1x |

2 of 7 payloads are now at or below the source's own seam; 5 remain above. The remaining discontinuity is
the N64 engine's own law the oracle measured: it **reloads the 32-byte ADPCM predictor state at every
loop restart**, while the PSX decoder carries the tail's history through the repeat address. A PSX stream
cannot express "reset ADPCM history at the repeat address" — a complete fix needs a bank-stored reset seed
and a `player.cpp` reload at the repeat address, which is outside this audit's file scope and is recorded
as open in §176.8. The guaranteed-periodic click — a loop whose length is not the musical period, so the
phase jumps at every wrap — is gone.

## 176.6 Report 6 — release envelopes too short: a level-scaling mismatch

**Cause [C].** The source release time is level-proportional
(`ootDecayIndexReleaseSeconds(decayIndex, level01) = level01 * scaleInv / 60`; SM64:
`ticks = level / (24*releaseRate)` with `level = effectiveLevel01 * kEnvelopeMax`). The PSX candidate
ladder in `choosePsxEnvelope` was built at FULL SCALE (`releaseFrom = kEnvelopeMax`) by the `e71107bb`
commit — i.e. it fitted a full-scale chip time against a level-scaled wanted time, so the chosen shift was
`level01` times too fast and the audible tail came out **`level01² · scaleInv/60`, short by the sustain
level** (a script holding at 0.125 released 8x short). That commit is new in 0.8.8, which is why the
complaint appeared now.

**Fix:** use ONE effective level for both sides (`>0.05 ? sustainLevel01 : 1.0`, the same stand-in the two
source-time functions use), so the fitted full-scale time is `scaleInv/60` and the audible tail from
`level01` is the wanted seconds. Both ABIs go through the one chooser.

**Oracle targets** (final monotone envelope descent to the last non-zero ENVMIXER2 volume, HLE ucode2 20 s)
[M]: 01 Title median 0.280 s (n=14); 06 Kokiri 0.263 s (n=222); 35 Lost Woods 0.193 s (n=316); 81
Ocarina 0.263 s (n=23); 82a End Credits A 0.682 s (n=33, range 0.035-0.700). Completed-note tail medians
(seconds): Title 2.922, Kokiri 0.402, Lost Woods 0.263, Ocarina 1.295, 82a 1.225. Caveat: Title Theme is
the one set where HLE and the real RSP differ (docs/169 §8.2, r=0.906), so Kokiri/82a are the primary A/B
targets.

**Measured, chosen release through the shipped chip model (`measurePsxEnvelope`, i.e. the Player's own
release field) [M]:**

| song | articulations changed by the fix | ours | oracle | ratio |
|---|---|---|---|---|
| 82a End Credits A | 4 of 12 (0.0406->0.0813 s, 0.1625->0.3251 s; the 0.65 s strings were already right at sustain 0.875) | **0.6502 s** | 0.700 / 0.682 s | **0.93-0.95x MATCHED** |
| 06 Kokiri Forest | 2 of 13 | 0.1625 s median | 0.263 s median | 0.62x, named open (§176.8) |
| others | Title 3/7, Lon Lon 4/9 | — | — | — |

The nuance worth recording: most OoT music envelopes hold at sustain 0.875, so the `l²` defect was only
0.875x for those rows; the audible misses were the low-sustain rows (0.0625-0.25), where release roughly
doubled. The Kokiri residual is partly the source law vs the PSX field: the release field quantises in 2x
steps (nearest expressible to the wanted ~0.2 s are 0.16 s and 0.37 s), so no field choice lands it — stated
per song rather than hidden. Release pins in `tests/n64_bank.cpp` were tightened from ">= 0.5x script" to
">= 0.85x": the old full-scale ladder measures 0.50-0.70x on the fixtures' half-level holds and FAILS, the
fixed code passes.

**Follow-up report (the user, after the fix): "release ADSR is too fast now in end credits C".** Measured
[M]: the oracle's 20 s render of `82c End Credits C` gives per-voice measurable releases n=14, **median
0.919 s, min 0.297 s, max 2.694 s**, and completed-note tails median 2.222 s; our seq-105 bank's chosen
release fields top out at 0.6502 s. 82c's decay indexes (117, 211, 235, 239, 242, 247, 248) overlap 82a's
except for 117 and 242, and 6 of its 18 envelope rows "decay to silence". That last class was the
mechanism: a script that fades to silence never took the near-silence fade-ramp path (it required a sustain
level above zero), so those rows held at the 0x800 floor and then released fast.

**Fix (n64_bank.cpp):** exactly-zero-sustain scripts now map to the same decelerating SPU sustain ramp the
near-silence rows already used, so the row fades at the script's own rate instead of holding a 6 % floor
and cutting. The import report now names it: `6 long fade(s) the decay field cannot express mapped to
decreasing-sustain ramps` (82c). Measured A/B of the full 60 s song, ours vs the oracle's own 60 s render
(32006 Hz, per-0.25 s RMS): median decay-slope difference **-0.29 dB/0.25 s** with 17 of 238 windows
(7.1 %) still fading more than 3 dB/0.25 s faster than the source; the level offset is the documented
-6 dB-ish Player unity gap (docs/171 §171.2d) and is not part of this round. Honest residue: the source's
measured 82c releases (0.30-2.69 s) are longer than any SPU release field our rows select, chiefly for the
low-sustain class; that mapping is stated in §176.8 rather than claimed closed.

## 176.6a Report on the report: "loading songs is very slow too"

The audit's own change made opening slower, and the user heard it before I did. Measured with a purpose-built
stage timer (`AKSEQ_N64_TIMING=1`, added to the shipping open route; it prints `load / adopt / import /
total` milliseconds) [M], same fixtures, BEFORE vs AFTER:

| open | BEFORE (0.8.8 binary) | AFTER, stage breakdown | verdict |
|---|---|---|---|
| ROM + 109-file USF sidecar, one song | 1.40 s wall | load 613 ms, adopt 2 ms, import 1221 ms | title scan removed from `load`; import dominates |
| single `.miniusf` (82a) | 1.79 s wall | load 82 ms, adopt 2 ms, import 1266 ms | folder expansion gone, import dominates |
| USF folder, Title Theme | 1.47 s wall | load 606 ms, adopt 1 ms, import 244 ms | import scales with the song's looped uses |

Two components, two different causes:

1. **The companion-USF title scan (+~0.5 s per ROM open on a sidecar folder).** `attachCompanionUsfTitles`
   re-scanned all 109 `.miniusf` files on every open. Fixed in `ui/n64_preview.h`: the scan now uses
   `UsfLoadOptions{validateByDecode=false, includeAudioTables=false}` (a title needs the tags and the
   save-state patch's sequence id, not the sequence decode or the descriptor) and is **cached per session**
   behind a cheap folder signature (the `.miniusf` count plus the newest write time), so a re-open of the
   same source costs a directory pass, and an edited rip is still re-read. Measured result: the `load`
   stage no longer carries the scan (613 ms is the ROM locator itself).
2. **The import stage, which scales with the number of looped uses:** End Credits A 147 looped uses ->
   1221 ms; Title Theme 41 -> 244 ms. Part of that is the report-4 fix doing more work by design: the
   pre-fix route built its bank from the WRONG font (10 articulations / 8 samples, 147,216 encoded bytes)
   while the correct route builds 12 / 11 and 389,792 bytes; the rest is the new general loop-rate law
   (body copies + resample) applying per use. The optimisation (plan once per distinct payload+rate rather
   than per use) is named in §176.8 with the measured attribution above.

## 176.7 Verification

**Which binary.** Every fix was developed against `build-ui\ui\akseq-qt.exe` and finally verified on the
repackaged `dist\8Cetra\8Cetra.exe` (the one the user runs). The pre-audit binary is frozen as
`build-ui\ui\akseq-qt-before.exe` for A/B.

**Build.** `tools/devbuild.ps1 -All` (the serialised wrapper: loads the VS toolchain, takes the
cross-process build mutex), exit 0, **zero warnings** (0 lines matching `warning` in
`scratch/n64/work/audit-2026-11-12/build-all-2.log` and `build-ecc-final.log`; `ui/` compiles under
`/W4 /permissive- /WX`).

**Tests.** Full `ctest --test-dir build-ui -j 4` with `AKSEQ_N64_DIR` set:
**242/243 pass, 1 fail — `driver_fit`**, the pre-existing SNES FF4 drum-export gate that docs/175 §1382-1439
root-caused by git-worktree bisect as NOT belonging to any N64 round. The N64 group is **15/15**
(`n64_abi`, `n64_seq`, `n64_vadpcm`, `n64_import`, `n64_rom`, `n64_set`, `n64_soundfont`, `n64_write`,
`n64_bank`, `n64_locate`, `n64_sfx`, `n64_output`, `n64_playback`, `n64_reverb`, `n64_usf`). Note for a
later reader: with `AKSEQ_N64_DIR` unset, five fixture tests report SKIP rather than failing — the fixture
gate is the environment variable, so a "green" run without it has not exercised them. One devbuild run also
reported `loc_catalog` red once; the test passes standalone (14,490 checks, 0 failed) and in the final full
run, so it was a transient of that run, not a reproducible failure.

**Selftests.** `--selftest-n64` exit 0, `n64 import self-test: PASS`, with the round's new lines (final
binary): `Single .miniusf: '82a End Credits A.miniusf' -> 1 song '82a End Credits A' (sequence 102), the
folder's catalogue is not built`; `...the open imports it directly ... and requests no picker`;
`Instruments: 12 row(s) from the N64 bank, first 'N64 program 0' (scheme 'N64 source bank'; no catalogue
name can appear)`; `Zelda64 ROM titles: 105 of 109 row(s) named by the rip, e.g. member 102 = '82a End
Credits A' (sequence 102, secondary 'seq_103.aseq')`; the FF7-folder regression line still holds.
`--ui-strings` resolves **344/344 in both `en` and `ja`**. `--selftest-convert`, `--selftest-transport` and
the other established selftests are untouched by this round's files.

**The six reports, re-checked on the final binary [M]:**

| report | check | result |
|---|---|---|
| 4 wrong samples | `--n64-rom <oot rom> --n64-song 102` | `sequence table id 103 recovered`, `font list [33]`, **147/147** uses resolved, 12 articulations / 11 samples |
| 1 FF7 instrument list | `AKSEQ_INSTRUMENT_LIST_DUMP=1 ... --rail 3` | final dump `1 row(s), names from the caller's model` / `000 N64 program 0`; FF7 PSF regression still 128 FF7 rows |
| 3 single miniusf | `--n64-rom "...82a End Credits A.miniusf"` | `member 0 of 1`, source sequence 102, no picker |
| 5 song names | same ROM route | row title `82a End Credits A`, secondary `seq_103.aseq` (screenshot in scratch evidence) |
| 2 loop clicks | bank report | End Credits A `loops: 147 looped use(s): … 13 snapped`, residual 4 c (was 133 / 28 c); Title Theme 6 snapped (was 33) |
| 6 releases | chosen fields vs oracle | End Credits A 0.6502 s vs oracle 0.700/0.682 s; End Credits C decay-to-silence rows now ramp 0.849/1.189 s vs oracle median 0.919 s |

**Extra measured evidence kept in scratch (not committed, pruned by class):**
`scratch/n64/work/audit-2026-11-12/` — `NOTES.md` (n64-core's full tables), `oracle/NOTES.md` (the USF
oracle's loop/release/sample-identity measurements with commands), `ui/NOTES.md` + `before/` + `after/`
screenshots, `ctest-final.log`, `ctest-run1.log`, `build-*.log`, the stage-timing logs, and the frozen
BEFORE binary.

## 176.8 Open (`[?]`)

1. **Loop seam predictor reset** (n64_bank/player boundary). The loop *length* is now exact at any source
   rate (0 c residual on the exact/general routes), but 5 of the 7 measured payloads still have a larger
   seam step than the source's own, because the N64 engine reloads its 32-byte ADPCM predictor state at
   every loop restart while a PSX stream carries the tail's history through the repeat address. Closing it
   needs a bank-stored reset seed plus a `player.cpp` reload at the repeat address — not attempted here.
   Per-payload numbers are in §176.5.
2. **Release-field quantisation.** Kokiri's chosen release is 0.1625 s against the oracle's 0.263 s
   (0.62x): the PSX release field quantises in 2x steps (nearest expressible 0.16/0.37 s) and the
   decay-index law itself is quoted from the decomp with a `[?]` on the rate table (docs/166). The 82c
   low-sustain class is now within 2-5 % of the source on its ramped rows, but the longest oracle releases
   (2.69 s) exceed any field this mapping selects. A measured rate table would settle both.
3. **Import time (the "loading songs is very slow" residue).** Stage timer: End Credits A import
   1178-1284 ms = bank build 1140-1200 ms, of which period autocorrelation 401 ms, `play::resamplePcm`
   545 ms (64-tap sinc kernel, three trig calls per tap) and PSX ADPCM encode 212 ms. No per-use
   duplication exists (`encodeRow` runs once per distinct slot: 11 rows for 147 uses); the two levers are
   outside this audit's files — cache the sinc kernel in `core/src/play/akao_bank.cpp` (545 -> ~30 ms) or
   parallelise the independent per-slot rows. Part of the increase versus 0.8.8 is the report-4 fix
   itself: the correct font builds 389,792 encoded bytes where the pre-fix wrong font built 147,216.
4. **Player volume unity** (-12.04 dB, docs/171 §171.2d) is untouched; the 82c 60 s comparison still
   shows a median -5.9 dB level offset against the oracle, which is the same defect seen through one song
   and is not this round's.
5. **Majora's Mask** remains structurally supported and fixture-less (untested).
6. **Five Zelda64 ROM rows** have no USF song naming them and keep their `seq_<n>.aseq` title (105 of 109
   are named).
