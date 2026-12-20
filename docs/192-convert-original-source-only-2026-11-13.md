# 192 — Convert Original for games that have no writer of their own (Xenogears → FF9 keeps XG's samples)

> **2026-12-20 capability audit:** this is an earlier round's record. Statements about a driver having no output writer (FF8/FF9, FF4-6/SNES, N64, GC, IT, FFX, ...) describe that round, not today: 22 output writers are registered (19 writable, 3 read-only). The current state is `docs/247-effects-destination-capability-audit.md`.

**Status: executed and verified.** The user's 2026-11-13 report, verbatim:

> "ok well there's a slight issue, for games that support certain drivers but don't have a target output
> driver only allow for 'arrangements' in the mapping modal and doesn't have the 'Convert' button so
> xenogear songs when loaded have FF9 samples"

The 2026-11-12 round (docs/184) made the mapping modal happen for EVERY input driver → EVERY output driver,
but the "Convert Original" answer itself stayed SNES-only: `convertLoadedSongToTarget` refused any target
that was not a SNES writer, and the resolver offered the button only for the SNES families. A **source-only
game** — one with an input driver but no output writer of its own (Xenogears and the other PSX source-only
families, NDS, NES) — therefore fell back to the catalogue's default target (`ff9`, or `ff7` for the NES
family) and got an arrange-only modal. Arranging replaces the song's samples with the fallback game's
library; that is exactly the reported "xenogear songs when loaded have FF9 samples".

---

## 192.1 One shared rule: which writers can carry a KEPT source bank?

`ui/target_library.h/.cpp` now own the answer, and the modal, the resolver and the shell's convert path all
ask it (**`akseq::ui::targetCarriesConvertedSourceBank`**):

| Writer | Can carry a kept source bank? | How the file carries it |
|---|---|---|
| ff7 | **yes** | the bank's records and sample bytes are **spliced into the host FF7 image** (`psfBankRewrite`, via `playback_.bankWasOverridden()`) |
| ff9 | **yes** | the bank's own samples become the **PSF's collection** (`encodeV3Song(mapped.sequence, streamedPlan.bank)`) |
| ffx | **yes** | the bank is transcoded into the **WD bank** (`encodePsf2Container`) |
| the SNES writers whose catalogue row declares a real SPC output (`ff4/ff5/ff6/ct/rd/actraiser/actraiser2/smw/sd2/sd3/smrpg`) | **yes** | used samples transcoded to BRR into the `.spc` snapshot (`OutputRequest::transcodeSourceSamples`) |
| ff8 | no | its export composes around the user's `ff8.psflib` and cannot carry a foreign bank (docs/180) |
| n64 | no | a sequence-only writer that never reads a bank |
| `it` | no | the user's stated exception (no game library at all) |
| lufia1, lufia2 | no | PENDING writer stubs: their rows correctly leave `writesSpcSnapshot` false until they emit real bytes (docs/185 §185.7 G-1) |

`resolveTargetLibrary` sets every driver's `choice.offerConvertOriginal` from that one predicate, so the
modal's second button and the shell's convert gate can never disagree, and a new writer cannot silently
default to arrange-only or offer a button whose answer the shell would refuse.

## 192.2 The convert path, widened

`MainWindow::convertLoadedSongToTarget` was PS1 → SNES only. It now answers for the bank-carrying
PlayStation writers too, with three differences the writer families force:

* **The PlayStation targets take the source bank verbatim.** Every importer normalises its bank to
  PSX-ADPCM, so ff7's splice, ff9's collection and ffx's WD encoder carry it as-is (`request.bank` is the
  playback bank; `Playback::load` is still the one funnel that applies the target's playback rules).
* **The SNES drum augmentation is only a PS1/NES/NDS → SNES step.** `buildSongDrumBank` appends the song's
  kit records as named percussion rows because those source banks have none. A **SNES source bank already
  names its own percussion rows**, so a SNES → SNES cross conversion keeps the source bank untouched and
  lets the target bake translate it — appending again would duplicate the kit.
* **The summary names where the kept samples go in the file**, per writer (ff7 splice / ff9 collection /
  ffx WD / SNES BRR transcode), because the user's report is precisely the difference between a modal that
  does not say and a file that plays the fallback game's library.

**Central-format note (docs/189).** The convert reload is handed the session's hub carrier when one exists
(`Playback::setHubOverrideForNextLoad`), exactly like the edit funnel does, so an edited document is
converted from its hub state rather than a stale legacy projection. No writer/bank carrier and no
hub module was changed: when a writer starts consuming the planned score (docs/189 C/D), this conversion
step needs re-pointing at the hub plan — the *decision* layer (which button, which target, which writer can
carry the bank) is format-agnostic and stays.

## 192.3 Evidence

Every measurement below is from the shipping paths (`mapLoadedSongIntoOutputTarget` with the check flag,
`exportPsfWithOutputDriver`), not from a driver-internal probe.

* **Xenogears → ff9 Convert Original, playback** (`--output-driver ff9 --convert-original --report`):
  `converted (--convert-original): xgpsx -> ff9; the SOURCE bank is playing (13 articulation(s)) and the
  target game's library is NOT used ... the export embeds the kept bank's own samples as the target PSF's
  collection`; status bar `bank="converted xgpsx sample bank (ff9 driver)"`.
* **Xenogears → ff9, exported file** (`--export-psf`): `driver=ff9 form=self-contained`, 182,132 bytes.
  Reopened in the app: `bank="FF9 sample bank (21 channels, 13 programs)"` — the XG bank's own shape (source:
  `Xenogears WDS bank (2 banks) (21 tracks, 13 programs)`), **not** FF9's library (`8 channels, 19 programs`,
  measured in docs/184). This is the reported defect's own binary form: the file now carries the game's
  samples.
* **Xenogears → ff7, exported file**: `psf export: bank spliced: 13 record(s) at image +0x156000, 176512
  sample byte(s) at image +0xE0020 landing on SPU 0x01020; the sequence's baked programs span 13 (max A1
  12), the in-app bank held 13`.
* **Xenogears → ffx, exported file**: `driver=ffx form=self-contained`, 145,481-byte `.minipsf2`.
* **Xenogears → ff8**: `convert-original: FAILED` with the named sentence ("its writer cannot carry a kept
  source bank (ff8 composes around ff8.psflib; n64 writes the sequence only), so the arrangement is its
  answer") — the arrange-only trade stays honest where the file cannot carry it.
* **The mapping modal**: `docs/images/192-xg-convert-original.png` (looked at) — Xenogears source, FF9
  target: **Convert Original is the primary button**, "Arrange to Driver" secondary, subprompt "Transcode
  and use native input samples on current driver. Modulators such as vibrato and tremolo are affected."
* **`--selftest-mapping-matrix` grew a Convert-Original arm**: for every pair whose target writer can carry
  a kept bank it asks the same call the button makes and asserts the source bank is what the session then
  plays. Result: **456 pairs: 415 mapped, 18 same-system skips, 23 IT exceptions, 0 no-target-data skips,
  323 convert-original passes, 0 convert skips, 0 convert failures, 0 failed → PASS.**
* **`tests/target_library`** pins the predicate across the whole registry: 18 non-IT drivers build their
  library from this tree's data, 14 offer Convert Original, 5 refuse it by rule — **170 checks, 0 failed.**

Which binaries, and what a broken build would show:

* The measurement build was `.worktree-convert\build-convert` (a checked-out worktree with this round's
  files copied in), because the shared checkout was mid-write on another session's Suzuki encoder during
  the round; every number above comes from its exe.
* The canonical `build-ui` build then compiled the same sources clean (zero `ui/` warnings) and the SAME
  matrix reported identical counts (`456 pairs: ... 323 convert-original pass(es), 0 failed → PASS`).
* Full `ctest` on `build-ui`: **252 tests, 249 pass.** The three reds are outside this round:
  `hub_planner` and `hub_chunk` are the active central-format session's in-flight Lufia-adapter landing
  (their checks still expect the pre-adapter "refused by name" fixture; both link `akseq_core` only, so
  `ui/` changes cannot reach them), and `driver_fit` is the documented pre-existing red gate.
* `tools/selftests_all.ps1` on the verified build: **20 run, 0 failed, 0 skipped** (including the matrix
  with the Convert-Original arm, `--selftest-convert`, NES/N64 imports, and both `--ui-strings` locales).
* Without this round's code the modal for a Xenogears source with the FF9 target would have no Convert
  button (the arrange-only state the user reported), `--convert-original` would exit with "the target
  'ff9' is not a SNES writer", and the exported PSF would reopen with the FF9 library's own bank instead
  of the XG bank measured above.

**COORD note.** Commit `a476389d` (another session) swept this round's in-flight `ui/shell.cpp` and
`ui/shell.h` edits into its Suzuki commit. HEAD contains exactly the code measured here (verified
marker-by-marker) and the canonical build/ctest above ran with it, so the follow-up commit carries the
remaining files only.

### 192.3.1 The packaged build — the binary the user runs

`tools/package_dist.ps1` refused the shared `build-ui` tree correctly (another session edited the tree
during the build: "the exe in build-ui is a mixture of two source states"), so the package was built from
the **fixed pushed commit `7523d908`** in a checked-out worktree instead:

```
[1] launch + screenshot: exit 0
[2] --selftest-edit on 901 The Special Pose!.minipsf: PASS
[3] --selftest-ui: PASS
[4] --locale en/ja --ui-strings: 344 of 344 resolved PASS
[5] instrument catalogue from the package: [0] 000  Sine Wave Mid
=== Zipping -> dist\8Cetra-7523d908-win64.zip  31.5 MB
    SHA256 0027691E68EDE4B1AC0EF6DE29178122C8821641EF32505523C43897A09E25DE
```

And the SHIPPED `dist\8Cetra\8Cetra.exe` was measured directly:

* `--selftest-mapping-matrix`: **456 pairs, 415 mapped, 18 same-system, 23 IT exceptions, 0 no-target-data,
  323 convert-original passes, 0 convert failures, 0 failed → PASS**;
* Xenogears → ff9 `--convert-original --export-psf`: source bank playing, `driver=ff9
  form=self-contained`;
* that exported file, reopened on the packaged exe: `bank="FF9 sample bank (21 channels, 13 programs)"` —
  the XG bank's own samples, i.e. the reported "XG songs have FF9 samples" is measurably gone in the
  shipped binary;
* the packaged modal capture is **byte-identical** (sha256 `619d1779…f52f38`) to the screenshot above.

## 192.4 What this round does NOT claim

* Convert Original still keeps *playback + file* for the writers listed in 192.1. ff8, n64 and the pending
  Lufia writers stay arrange-only by rule, with the reason in the modal's own sentence.
* Export rules per writer are untouched: the section on what each writer carries is the same machinery
  docs/180/184 measured; this round only stopped refusing the target families that already carried a bank.
* No fixture, bank, writer or hub module was modified.

## Files

`ui/target_library.h`, `ui/target_library.cpp` (predicate + resolver offers), `ui/shell.cpp`
(`convertLoadedSongToTarget`, the two convert gates, the matrix convert arm), `ui/shell.h`,
`ui/io_dialogs.h` (comments), `tests/target_library.cpp` (predicate/offer checks),
`tools/selftests_all.ps1` (matrix budget for the extra arm), this record, `docs/README.md`,
`docs/images/192-xg-convert-original.png`.
