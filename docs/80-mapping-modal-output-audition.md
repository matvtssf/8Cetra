# 80 — The mapping modal's OUTPUT audition plays what its dropdown lists

**The user's report (2026-10-18), verbatim:** *"when importing FF6 music and the mapping modal pops up, the
play button for the output samples doesn't play what's listed in the dropdown"*.

**STATUS: FIXED and verified on the packaged binary.** One root cause, two broken readers; the same defect
affects every caller of the shared modal (FF4, FF5, FF6, FF8, FF9 and the NES mapper), because they all build
their rows through one constructor.

## 1. The cause: the program was stored under a role nobody reads

The mapping modal's dropdowns were rebuilt behind a `QSortFilterProxyModel` when the instrument filter landed
(commits `54c37cf5`, `cc6d4a9f`, `6c6a1b5`). The rebuild copies each combo item into a `QStandardItem` and was
supposed to keep its program number under the data key the readers use:

```cpp
item->setData(ff7ProgValues[i]);              // STORED UNDER Qt::UserRole + 1 (QStandardItem's default)
combo->currentData();                         // READS Qt::UserRole
```

`QStandardItem::setData(const QVariant&, int role = Qt::UserRole + 1)` and
`QComboBox::currentData(int role = Qt::UserRole)` are one role apart, so `currentData()` came back **invalid**
for every rebuilt item. That fed two readers, and both failed silently:

| reader | what it does when the data is invalid | user-visible result |
|---|---|---|
| `startPreview`'s program pick | falls back to the row's **source** program (the FF6 sample number / FF4 id) | the OUTPUT play button renders the wrong sample |
| the accept buttons' readback (`collect`) | stores `result_.mapping[snesId] = snesId` | the mapping is an **identity map**: accepting the modal does nothing, for every driver |

**MEASURED on the pre-fix tree** (`build-ui\ui\akseq-qt.exe --rom FF6SNES\... --snes-song 0 --shot-dialog map`
with `AKSEQ_MAP_PREVIEW_DEMO=1 AKSEQ_NAMES_TRACE=1`):

```
map output row 32   input='#32 harp' suggested='47: harp (GM 46) - closest match'
map preview output row 32 #32 harp: ... program=32 ... art=32 name=''
map preview check: FAIL output row 32 #32 harp: text says program 47, data key says INVALID, the button
                    rendered program 32
... (all five rows the same shape)
map preview check: FAIL readback row 32: the mapping stores program 32, the dropdown lists 47
map preview check: output dropdown text vs data key vs rendered program on 5 row(s): 5 mismatch(es) -> FAIL
map preview check: accept-button readback carries the dropdown's choice on 5 row(s): 5 mismatch(es) -> FAIL
```

## 2. The fix

* **The role.** `item->setData(program, Qt::UserRole)` — the role `QComboBox::currentData()` and the readback
  both name, and the one that survives the filter proxy because it is DATA-keyed rather than row-keyed.
  (`ui/io_dialogs.cpp`, the model rebuild.)
* **ONE read, three readers.** `InstrumentMappingDialog::chosenProgramFor(int) const` returns
  `std::optional<int>` (nullopt = broken item model, -1 = the "no suggestion" placeholder). The OUTPUT
  preview and the accept buttons' readback both use it, so they cannot disagree about which program a row
  carries.
* **The readback became testable.** The read pass moved out of a constructor lambda into the member
  `collectResult()` the header already declared, and `mappingForCheck()` runs that SAME pass. A check can
  now ask what the buttons would return instead of re-deriving it.

## 3. The check, and it fails on the old code

`AKSEQ_MAP_PREVIEW_DEMO=1` now walks **every** OUTPUT row and compares three independent reads:
the dropdown's **text** (the `<program>: <name>` the user reads), the **data key** (`currentData()`), and the
**program the button actually rendered** (`lastPreviewProgram_` from the real audition). Then it runs
`mappingForCheck()` and compares the returned mapping against the text. Two summary lines, greppable:

```
map preview check: output dropdown text vs data key vs rendered program on N row(s): M mismatch(es) -> PASS/FAIL
map preview check: accept-button readback carries the dropdown's choice on N row(s): M mismatch(es) -> PASS/FAIL
```

**VERIFIED NON-VACUOUS the way this project asks for:** with the one-line role fix temporarily reverted and
everything else in place, the check printed the five `FAIL` lines quoted in §1 (10 mismatches over the two
lines); with the fix restored it prints `0 mismatch(es) -> PASS` on all three drivers measured through the
screenshot path:

| modal (shot path) | rows | pre-fix | post-fix |
|---|---|---|---|
| FF6 ROM (`--rom FF6SNES/... --snes-song 0 --shot-dialog map`) | 5 | 5 + 5 FAIL | **PASS / PASS** |
| FF4 ROM (`--rom FF4SNES/... --snes-song 10 --shot-dialog map`) | 22 | — | **PASS / PASS** |
| FF5 ROM (`--rom FF5SNES/... --snes-song 0 --shot-dialog map`) | 10 | — | **PASS / PASS** |

Example after the fix, row 32: `map preview output row 32 #32 harp: ... program=47 ... art=47`.

## 4. Verification

* `build-ui`: **ctest 95/95**; the FF6-relevant subset 5/5 after the final commit.
* `tools\selftests_all.ps1 -BuildDir build-ui`: **9 run, 0 failed, 0 skipped** (7 `--selftest-*` plus
  `--ui-strings` en and ja).
* `ui/` recompiled with `/W4`: **0 warnings**.
* **THE PACKAGED BINARY THE USER RUNS.** `tools\package_dist.ps1 -BuildDir build-ui` produced
  `dist\8Cetra-ca1fd98-win64.zip`; `dist\8Cetra\8Cetra.exe` is byte-identical to
  `build-ui\ui\akseq-qt.exe` (SHA-256 `BA79BC30…`), and running the PACKAGED exe with the FF6 ROM and the
  demo printed:

  ```
  map preview output row 32 #32 harp: ... program=47 ... art=47
  map preview check: output dropdown text vs data key vs rendered program on 5 row(s): 0 mismatch(es) -> PASS
  map preview check: accept-button readback carries the dropdown's choice on 5 row(s): 0 mismatch(es) -> PASS
  ```

## 5. The screenshot, looked at

`--shot-dialog map` with the FF6 ROM produced `scratch/map.png` (1080x878): five INPUT rows with names
(`#32 harp` … `#36 bassstr`), TRANSPOSE boxes, OUTPUT dropdowns each showing the suggestion
(`47: harp (GM 46) - closest match`, …), two square play buttons per row, the REVERB row and the three
action buttons. Nothing clipped, nothing blank, and the dropdown text is the program the button now renders.

## 6. Recorded observations, not fixed here

* The header still declares `layoutReportForCheck`, `runCancelCheck` and `printOutputRenderProof` with **no
  definitions and no callers** (pre-existing, from an earlier revision of this dialog). They are harmless
  while unused, but they are dead declarations and should be removed or re-implemented deliberately.
* The mapping modal's readback was an identity map for every driver between the filter commits and this fix;
  no test covered it. The check in §3 is the coverage that was missing, and it is the reason this is a
  measurement rather than a claim.
