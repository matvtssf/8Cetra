# 184 — The instrument mapping runs for EVERY input driver and EVERY output driver (Impulse Tracker excepted)

**Status: implemented and verified 2026-11-12.** The user's commission (verbatim):

> "OK this is gonna be a big one but I need you to make sure that when one input driver is used (ie: open
> Zelda 64) and another output driver is used (ie: FF7, or FF9, these are examples and not limited to) ..
> that the mapping function should happen with EVERY CACHED DRIVER AND SOUND LIBRARY. EVERY ONE. I do not
> know what happened in the past but it only works for a few cross FF drivers. So it NEEDS TO HAPPEN FOR
> EVERY INPUT DRIVER TO EVERY OUTPUT DRIVER.
>
> The obvious exception is Impulse Tracker's output because that isn't technically a game."

Evidence tags as in `docs/README.md`. The BEFORE binary is `build-map`/`build-ui` built from the previous
round's HEAD; the AFTER binary is this round's tree. All counts below are from the shipped open paths.

---

## 184.1 What was actually wrong (measured, before this round)

`MainWindow::targetBankForMapping` (2026-10-18) built a target library for exactly three output writers —
**ff4, ff5, ff6** — out of three fixture folders (`FF4SNES/`, `FF5SNES/`, `FF6SNES/`), refused `ct` by name
("Phase 2"), and answered **"the target '<id>' is not a SNES writer, so the FF7 catalogue is used"** for
every other registered writer. The offer gates in the shell were narrower still: `onDriverChange` asked only
when the target was a SNES writer AND the source was not, and the load tail only for the same shape.

So the modal's domain was the "few cross FF drivers" the user names: FF4/5/6 ↔ FF7 (and FF8/FF9 → FF7 via
their own legacy dialogs). A song from any other input driver (N64, NDS, PSP-family PSX, FFX, N-SPC,
Suzuki, Lufia, IT) either could not be mapped at all or was offered the FF7 catalogue under a non-FF7
heading — the defect docs/88 §9.3 fixed for ff4/5/6 and never generalized.

The other half of the gap was the DATA. A target library is the output driver's own playable bank, and
several families had no way to produce one from what the app had cached:

* **ff8** — the cached `library/drivers/ff8/ff8.psflib` is the driver base with **no song overlay**, and
  `importFf8` builds its bank from a song's program walk, so the cached driver could not yield a bank at all
  (measured: `Code::NoSequence`, "an FF8 image but its overlay/sequence did not parse").
* **ff9/ffx/n64** — their banks are produced as a side effect of importing a SONG; the cache holds only the
  driver (ff9's container is a song, ffx's psf2lib has no WD bank, an N64 set needs a sequence to name its
  instrument uses).
* **ct/rd/N-SPC/Suzuki/Lufia** — builders existed but were not wired into the mapping path.

## 184.2 The design: one resolver, one decision helper

### 184.2.1 `ui/target_library.{h,cpp}` — one target sound library per output driver

`akseq::ui::resolveTargetLibrary(targetDriverId, TargetLibrarySearch)` answers, for every registered output
driver except `it`:

* **the driver's own playable bank** (`std::shared_ptr<const AkaoBank>`),
* **one printable row name per articulation** (the mapping modal's OUTPUT column),
* **the catalogue title key**, a **provenance sentence**, whether it was built, and whether the modal should
  offer "Convert Original" beside the mapping (only the SNES AKAO writers have that source-sample path).

Resolution order, per driver: **the loaded document** (the FF7 host image `flattened_` for ff7; the loaded
song's own bank when it is the target's game) → **the local library cache** (`library/drivers/<id>/`,
`library/banks/<id>/` — the user's phrase "EVERY CACHED DRIVER AND SOUND LIBRARY") → **the app's game-data
folders** (`FF4SNES/`, `FF9PSF/`, `Zelda64N64/`, … under the app's roots and beside the opened song) →
**a NAMED refusal**. Never a silent FF7 listing.

Per-driver routes (all calls are the codec's already-tested builders):

| Driver | Route | Rows measured on this tree |
|---|---|---|
| `ff7` | `flattened_` → `AkaoBank::find`, else `FF7PSF/` host; rows named from the FF7 catalogue through the bank's program map | **99** |
| `ff8` | cached `ff8.psflib` → **new** `buildFf8ResidentBank` (the two RESIDENT AKAO collections, §184.2.2) | **30** |
| `ff9` | cached `ff9.psf` (the user's own container) → `loadChain`+`flatten` → `importFf9` | **19** |
| `ff4` | cartridge (cache or `FF4SNES/`) → `akaoSnesBankForImport` | **22** |
| `ff5` | cartridge → whole-library build; rows named from the sample library's names JSON | **42** |
| `ff6` | cartridge + first ROM song title (the program map is per song) → `akaoSnesBankForImport`; supplied export base as fallback | **19** |
| `ct` | CT cartridge → `buildSnesRomSlotBankForImport` over the recorded per-song plans; CT `.spc` → `buildSnesSpcSlotBankForImport` | **73** |
| `rd` | RD `.spc` → slot bank; cartridge → `buildSnesAutoBankForImport` | **12** |
| `ffx` | FFX song container (`.minipsf2` carrying a WD bank) → `importSquarePs2`; rows from the WD `instrumentLayout` | **20** |
| `actraiser` / `actraiser2` / `smw` | cache/cartridge → `probeNinSpcCart` → synthesised `.spc` → `buildNinSpcBankForImport`; snapshot fallback | **34 / 34 / 27** |
| `sd2` | SD2 snapshot → slot bank; cartridge → auto bank | **20** |
| `sd3` / `smrpg` | Suzuki snapshot → `decodeSuzukiSpc` + `buildSuzukiSpcBankForImport` | **9 / 26** |
| `lufia1` / `lufia2` | snapshot → `decodeLufiaSpc` + bank; cached cartridge → ROM route | **42 / 34** |
| `n64` | cached set image, or the `Zelda64N64/`+`Mario64N64/` fixtures → `loadN64SetFromPath` → `importN64Set` (the widest of up to 12 sequences); rows from the import's instrument rows | **22** |
| `it` | **refused by name** — "Impulse Tracker output is the exception: its sound library is the module's own samples, so there is no game library to map onto" | — |

### 184.2.2 The FF8 resident library (`core/src/codec/akao/akao_ff8_import.cpp`)

The driver loads two AKAO collections at BOOT (shared id 0 at `0x800C0000`, shared id 5 at `0x800D0000`),
so the cached base image ALONE holds a usable global instrument set. `buildFf8ResidentBank` copies those
collections' unique sample spans verbatim (already PSX-ADPCM), builds one articulation per real sample with
the canonical art's tuning/envelope/loop, and names the rows `"FF8 shared art N (global)"`. It also carries
the mapping contract: `programMap[row] = row` (the modal's OUTPUT audition plays a row index) and each
row's source art id maps to its row where that cannot collide (FF8's `A1` operand IS the art id).

Measured: **30 rows, 159,424 sample bytes** from the cached base; `tests/ff8_library.cpp` **299 checks**
(including a full FF8 PSF yielding the same resident rows, and refusals for a zero image, an empty image and
an out-of-range load address).

### 184.2.3 The shell: one decision helper, every pair

* `maybeOfferTargetLibraryMapping(reason, legacyImportAlreadyMapped)` is the ONE place that decides. It
  skips a same-system pair (the translation-controller rule the user asked for on 2026-10-18), skips the
  Impulse Tracker output (the stated exception), skips a load whose source's own legacy modal already asked
  for an **ff7** target (so the user is not asked twice for one load), and otherwise runs the modal path.
  It records its answer in `lastMappingModalDecision_`, printed by `--selftest-ui` and `--report`.
* It is called from `onDriverChange` (a target change is a new question) and from the END OF EVERY LOAD
  PATH: PSF (`openSong` tail), `.spc` (all seven subdivision routes through one `finish` lambda), SNES ROM,
  NES, N64, FF7 disc ISO, IT module.
* `mapLoadedSongIntoOutputTarget`'s old gates (`target == source || !isSnesWriterDriverId(target)`, and the
  ct refusal) are gone; its only remaining refusals are the same-system pair, the IT exception, a target
  whose library could not be built (named), and "the loaded sequence names no program" (now much rarer —
  see 184.2.4).
* The accepted mapping is applied exactly as before, and it is target-agnostic: a copy of the answered bank
  whose `programMap[source program] = chosen articulation`, handed to `Playback::load` as the bank
  override. Playback through every target was already generic (only ff4/5/6 have a target bake); this is
  the mapping's **playback** contract.
* "Convert Original" is hidden for every target without a source-sample conversion path (all non-SNES
  writers), so the modal never shows a button whose only outcome is a refusal. `targetBankOutput` mode now
  takes the resolver's per-row labels (`targetRowNames`), which is what lets an FF7 image bank show its
  catalogue vocabulary instead of "Sample N".

### 184.2.4 Source rows for every input driver

The modal's INPUT rows are the programs the loaded sequence changes to. Two source families needed work:

* The **landed model is not always the played model**: N-SPC, Suzuki and Lufia imports land their own
  dialect and let `Playback` bridge it to AKAO for playback; the bridge is what emits the `0xA1` program
  changes. `programsUsedBySequence()` now falls back to the playback sequence and caches the first
  non-empty answer per loaded song, so the second pair of a sweep reads the same rows.
* **FF7 targets** had a scoring join missing: the suggestion scorer matches a source row's GM patch against
  the TARGET model, and a bank carries no GM patch. The target model is now joined with the driver's own
  catalogue (`instrumentModelFromDriverCatalogue`, program-indexed for ff7; empty for the sample-id-keyed
  catalogues by contract), so FF7-target suggestions are real. Where a bank read from an image cannot accept
  an imported sample (its sections are at fixed SPU addresses — the FF7 target), a HEADLESS check applies the
  Player's own documented `program % articulationCount` rule and says so in its summary; the interactive
  modal is unchanged and still shows "no suggestion" for the user to choose.

### 184.2.5 The headless rule

A check run never auto-answers the mapping: `maybeOfferTargetLibraryMapping` returns early when
`suppressModals_` is set. This is deliberate product policy — the modal question is a user gesture, and a
check that wants the mapping asks for it by name (`mapLoadedSongIntoOutputTarget`, or the matrix below).
Measured reason: without the guard, the NES import's ff9-target selftest case replaced its 49-voice bank
with the 20-row FF9 library and failed a check that was green before.

## 184.3 The evidence: `--selftest-mapping-matrix`

A new headless flag drives the pairs through the real paths in one sweep:

* one representative fixture per input family, opened through the shipping open path (candidate lists per
  family, because a fixture folder's first file is not always a playable song — SMW's first `.spc` is an
  unreadable snapshot; a missing family is a named SKIP);
* then EVERY registered output driver is put in force and the SAME mapping call the modal's accept button
  runs is executed (headless auto-answer through the modal's own pass);
* PASS = modal built from the target's own library AND a mapping applied. The only named skips are the
  same-system pair and the Impulse Tracker exception; a target whose library cannot be built is a named
  "not offered", never a silent FF7 listing.

**Measured on `build-map` (this tree):**

```
mapping matrix: 456 pair(s): 415 mapped, 18 same-system skip(s), 23 IT exception(s),
                0 no-target-data skip(s), 0 failed, 0 source(s) skipped
mapping matrix: PASS
```

**24 input sources** were loaded and swept: ff7, ff8, ff9, ff5psx, ff6psx, ff1psx, xgpsx, ffx, ff4, ff5,
ff6, ct, rd, actraiser, actraiser2, smas, sd2, sd3, smrpg, lufia1, lufia2, n64, it, ff1 — i.e. every input
family this build ships, against all 19 registered output drivers. The flag is also a permanent row in
`tools/selftests_all.ps1` (with its own 300 s budget).

Target-library unit test (`tests/target_library`, core-only link): enumerates the registry and asserts every
non-IT driver builds a playable, named bank from this tree's cache/fixtures; a data-less driver is a named
refusal that never claims the FF7 catalogue. **138 checks, PASS.**

## 184.4 Verification

* `build-map` app build: zero warnings in `ui/` (only the tree's two pre-existing core warnings:
  `player.cpp` C4456, `snes_auto_bank.cpp` C4244).
* `tools/selftests_all.ps1 -BuildDir build-map`: **every row PASS**, including `--selftest-snes-modal`,
  `--selftest-convert` (FF7 song + each SNES writer), `--selftest-ui`, `--selftest-psx`, `--selftest-nes-import`,
  `--selftest-n64`, and the new `--selftest-mapping-matrix`; `--ui-strings` resolves in `en` and `ja`.
* The two red rows found on the first run and fixed in this round: `selftest-nes-import` (the headless
  auto-map guard, 184.2.5) and `selftest-n64` (its Zelda64 row/slot pin used a hard-coded row index; the
  fixture folder legitimately gains files — the Zelda's Theme PSF exports — so the check now finds the
  "Item Catch" row by TITLE and asserts the same divergence).
* Full `ctest` on `build-ui`: **249 tests, 247 pass.** The two reds are proven pre-existing, not this round:
  `driver_fit` is the documented known-red gate (docs/175 item 5, docs/STATE, docs/176/178/181/185), and
  `gate_ui` failed on this host's saved `audioDeviceId` (a valid pane state the check did not accept — fixed
  in `c2cd872a`, after which the package's own `--selftest-ui` passes; see 184.4.1).
* The two red rows found on the first selftest run and fixed in this round: `selftest-nes-import` (the
  headless auto-map guard, 184.2.5) and `selftest-n64` (its Zelda64 row/slot pin used a hard-coded row
  index; the fixture folder legitimately gained files, so the check now finds the "Item Catch" row by TITLE —
  independently landed as `5a4e46a6` by another session).

### 184.4.1 The packaged build — the binary the user runs

`tools/package_dist.ps1` packaged `dist\8Cetra` from a detached worktree at `c2cd872a` (the shared
`build-ui\ui\akseq-qt.exe` was held by another session's running window, so the docs/86 precedent was used:
build and package from a checked-out commit, never copy an exe over a busy link). The package script's own
isolation verification passed every stage:

```
[1] launch + screenshot: exit 0
[2] --selftest-edit on 901 The Special Pose!.minipsf: PASS
[3] --selftest-ui: PASS
[4] --locale en --ui-strings: 344 of 344 resolved PASS
[4] --locale ja --ui-strings: 344 of 344 resolved PASS
[5] instrument catalogue from the package: [0] 000  Sine Wave Mid
=== Writing README-FIRST.txt / third-party notices
=== Zipping -> dist\8Cetra-7d11d966-win64.zip  31.4 MB
    sha256 EFAD2026DF50002E1A1F0AB8AB5FBBA56CC775526176EC4D55EA5825A17397BD
```

And the SHIPPED `dist\8Cetra\8Cetra.exe` was then measured directly:

* `--selftest-mapping-matrix` on the packaged exe: **456 pairs, 415 mapped, 18 same-system skips, 23 IT
  exceptions, 0 no-target-data skips, 0 failed** -> `mapping matrix: PASS`;
* the packaged exe's N64 -> ff9 mapping-modal capture is **byte-identical** (sha256 `71d6e6ba…054418`) to the
  build-tree capture shown above, so the shipped binary's dialog is the dialog that was looked at.

The two `gate_ui`/`--selftest-ui` fixes are in this package. Environment note for the next round: the
`--selftest-ui` preferences check is sensitive to the machine's saved audio endpoint; the fixed check
accepts a saved explicit device (pane rows = devices) as well as the system-default choice (devices + 1).

![The mapping modal with an FF9 target: an N64 source's programs on the left, FINAL FANTASY IX's own collection in the OUTPUT column, and no "Convert Original" button for a target with no source-sample path](images/184-map-ff9-target.png)

## 184.5 Honest limits

* **Playback mapping is universal; EXPORT carries the mapping per writer.** Each writer's export rule is
  unchanged: the SPC writers translate program → articulation → directory slot (`sourceDirSlot`), the FF9
  writer embeds the bank's own collection, the FF8 writer composes around `ff8.psflib` (the named foreign-
  source trade in docs/180), and the N64 writer is a sequence writer that never reads `OutputRequest::bank`.
  A mapped bank therefore plays through the target everywhere; what a written file contains is the
  writer's documented behaviour.
* **Some target libraries are subsets of their game's whole library.** FF9/FFX/N64 banks are derived from a
  song container or a set's representative sequences (the games store per-song instrument sets; no engine
  API enumerates the full library without a song). The resolver's detail line says which container/sequence
  answered.
* **An image-backed bank cannot accept an imported sample.** "Import from input" refuses for the FF7 target
  ("the target bank was read from an image and its sample sections are at fixed SPU addresses"); the modal
  still lists the FF7 catalogue and maps onto it.
* **Same-system pairs still skip the modal** (the user's 2026-10-18 rule: "why is the mapping modal popping
  up when an input driver imports music for an output driver that matches? it shouldn't need to").
* **IT is excluded as OUTPUT only.** An IT *source* is a valid input and is swept by the matrix; the IT
  writer remains the module's own samples by definition.
* **Legacy per-source modals remain for ff7 targets** (FF8/FF9/SNES/NES map into the FF7 catalogue by their
  own code); the generic modal covers every other target, and a driver change to ff7 offers it too.

## 184.6 Where it lives

| File | Role |
|---|---|
| `ui/target_library.h` / `.cpp` (new) | the per-output-driver target-library resolver, the 18 routes and the IT refusal |
| `core/include/akseq/codec/akao/akao_ff8_import.h` / `.cpp` | `buildFf8ResidentBank` (the cached ff8.psflib's own library) |
| `ui/io_dialogs.h` / `.cpp` | per-target row labels; "Convert Original" offered only where the conversion path exists |
| `ui/shell.h` / `.cpp` | `targetBankForMapping` adapter + cache, `mapLoadedSongIntoOutputTarget` gates, `maybeOfferTargetLibraryMapping`, the wiring in every load tail and `onDriverChange`, `programsUsedBySequence` fallback, `--selftest-mapping-matrix` |
| `ui/command_line.cpp`, `ui/main.cpp` | the flag |
| `tests/ff8_library.cpp`, `tests/target_library.cpp` (new) | the two unit tests |
| `tools/selftests_all.ps1` | the matrix row + per-case timeout |
