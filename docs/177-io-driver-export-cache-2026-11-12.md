# 177 — Output-driver export formats and the local-library cache question

**Status: executed 2026-11-12.** The user's commission (verbatim):

> "Please ensure all output drivers work properly with their proper exportation abilities. All output
> drivers must output to their correct file formats, all input drivers should be asking the user if
> they want to save a local cache when a folder or ROM is loaded, and it should be warning that a more
> full cache would be be obtained if they loaded a full library instead of an individual song (it isn't
> doing that yet)"

Evidence tags as in docs/README.md. The BEFORE binary is the shipped 0.8.8
`dist\8Cetra\8Cetra.exe` (built 2026-11-12 07:01 from `51e7b9dc`); the AFTER binary is
`build-ui\ui\akseq-qt.exe` built from this round's tree. Scratch evidence:
`scratch/io_audit/` (the `export_matrix*.py` probes and `matrix*.log` outputs).

## 177.1 The method: one headless export per registered writer

The registry holds 17 output writers. `--output-driver <id> --export-psf <path> --exit-after` runs the
real export path for each; the written bytes are checked against the format the writer claims
(`PSF\x01` / `PSF\x02` / `SNES-SPC700` / `IMPM`). BEFORE, on the shipped 0.8.8 exe, **six writers
wrote no file at all**: actraiser, actraiser2, smw, sd2, sd3, smrpg exited 1 with
"psf export: FAIL - no driver-base document was chosen". Every other row exported, but two carried
hidden format defects (177.3/177.4).

## 177.2 The six misrouted writers — a version-family test answering a writer question

**Root cause [C][M].** The export dispatch asked
`akaoVersionFamily(driver->version()) == AkaoVersionFamily::Snes`. That predicate DELIBERATELY answers
`None` for `NinSpcSpc700`/`SuzukiSnes` (docs/132/134: they are not AKAO, so no AKAO capability check
may treat them as one) — so all six newer `.spc` writers fell through to the PSF writer path, whose
base hunt showed the PSF driver-base picker and then refused. The predicate that exists for exactly
this question — `config::isSnesWriterDriverId`, "the ids that own an SNES (.spc) output writer" —
still listed only the five AKAO ids; the drift its own comment predicts (it names the `ct` incident)
had happened three more times.

**Fix.** `isSnesWriterDriverId` widened to all eleven writer ids; the export dispatch, the export
modal's `driverWritesSpc` (the SPC tab label and save filter), the check probe and the channel-budget
figure now key on the writer id or on a new shared `isSdspHardwareVersion` (the S-DSP hardware
question the effect vocabulary also asks — the destinations table's actraiser/SMRPG rows said REVERB
where the driver keeps an ECHO). The playback path's own hardware switches already carried this set as
local lambdas (2026-10-25 and 2026-11-07 fixes); the shared predicate is the one they all meant.

**After [M]:** all six writers route into `exportSpcWithOutputDriver` and write `.spc` files.

## 177.3 Two model-dialect refusals behind the route fix

With the route corrected, the N-SPC/Suzuki writers failed for a SECOND reason: the export handed the
PLAYBACK copy, and playback carries the BRIDGED model — for an N-SPC document the AKAO-shaped
conversion (`ninspc_to_akao` sets `SourceDriver::Akao`), so the actraiser writer's `canEncode`
answered false for an unedited document, and SD2's verbatim fingerprint never matched. Fixes [M]:

* **actraiser / actraiser2 / smw**: a same-system export hands the LANDED decode (`seq_`), and the
  writer's own fingerprint decides verbatim vs the named edited refusal (docs/132 §1's contract). The
  three now export verbatim `.spc` snapshots.
* **MEASURED BOUNDARY**: the Suzuki writers (sd3/smrpg) REFUSE the landed decode — "the model must be
  this game's own conversion" — because their verbatim check compares the import's own converted
  model. They export verbatim through the playback copy and the rule deliberately excludes them.
* **sd2 stays an honest refusal**: "the song was EDITED after import, and this family's native
  re-encoder is PENDING (Phase C, docs/133 §5)" — the writer's documented answer for this corpus; the
  import's own bank plan (the docs/172 key-zone rows) changes the model, so the verbatim path cannot
  fire. OPEN, and now reported by the writer that owns the answer instead of the PSF path's nonsense.
* **smas → smw**: `SMW/101 Title.spc` decodes under the Smas profile, so its session id is "smas"
  while its target is the "smw" writer. The loaded-snapshot base match now also accepts the id the
  catalogue targets with it (`kSourceOutputTargets`), in both `exportSpcWithOutputDriver` and
  `ensureOutputDriverBase` — the SMW/04 row exports.

## 177.4 The FFX export was renamed `.minipsf2` → `.psf` (live-measured)

**Before [M]:** an FFX export asked for `X.minipsf2` and the file LANDED as `X.psf` (bytes `PSF\x02`
correct, name wrong): the export tail's extension correction predated the PSF2 form and knew only
Overlay ("a library-dependent file must not be called .psf") vs everything-else (".psf"). A PSF2
container named `.psf` breaks the convention players use to decide whether to look for a companion.

**Fix:** the correction keeps `.minipsf2`/`.psf2` for `Psf2Container`, `.minipsf` for `Overlay`, and
renames a self-contained `.minipsf` to `.psf` (the convention's other half). **After [M]:** the FFX
row keeps `ffx.minipsf2`, bytes `PSF\x02`.

## 177.5 The FF8 export copied the SONG beside itself as its "companion" (live-measured)

**Before [M]:** the companion copy took the driver-BASE document's filename. The normal FF8 route
composes around the opened song (the song IS a valid FF8 base), so the export wrote
`103 Blue Fields.psf` beside the overlay — while the overlay's `_lib` names `ff8.psflib`. The pair did
not play anywhere.

**Fix:** `PsfWriteResult::libraryName` now carries the `_lib` value the writer actually wrote, and the
copy looks for a file with THAT name — beside the base document, beside the song, then the locally
stored engine copy — and says so when none is found. **After [M]:** "copied companion ff8.psflib
into <dest> (from ff8.psflib)".

## 177.6 Every refused CLI run crash-exited (0xC0000409)

**Before [M]:** `--spc <refused image>` printed its refusal sentence and then crash-exited
FAST_FAIL_FATAL_APP_EXIT — the same signature the 2026-10-22 settings-driven crash below documents,
but a different trigger: the `aboutToQuit` connection fires only when `app.exec()` runs to a quit,
and an early `return 1` from main (any refused CLI load, any argument error) skips `exec()` entirely,
leaving the MCP listener thread alive into process teardown. MEASURED on the shipped 0.8.8 exe: a
refused `.spc` and the SMW/001 SFX-less row both died; every successful run exited 0.

**Fix:** an RAII stop-guard in `main` (`~McpStopOnAnyExit { akseq::mcp::stop(); }`) declared right
after the window is constructed — the listener can already be running there (the settings switch
starts it in the constructor). `stop()` is a no-op when nothing runs, so the guard and the
`aboutToQuit` connect are both unconditional and idempotent. **After [M]:** the same refused run
exits 1 with "[akseq-mcp] stopped" printed.

## 177.7 The local-library cache question (the input-driver half of the commission)

Every load that built a cache used to STORE SILENTLY: twelve `storeSoundBank` sites (the ROM, disc
and N64-set loads) plus three `storeDriverEngine` sites (the ff8.psflib / ffx.psf2lib / FF9-prefix
bundles an opened PSF song carries). The "Local Library: Cached" badge appeared without the user ever
choosing it.

**Fix:** `ui/library_cache_prompt.{h,cpp}` — one place that asks, with the catalogue game name and
two truthful variants (en+ja catalog keys `library.cache.*`):

* a full load (ROM / disc / whole set): "Save a local cache of {game} in the library? …";
* an individual-song cache that is genuinely thinner (the one-song `.miniusf` set, `singleSong`):
  the warning the user asked for — "This cache is built from one song. Loading the full library
  instead — the whole folder, ROM or disc rather than an individual song — gives a fuller cache.";
* a driver-engine store: the full wording, because the engine is the same bundle whether the song came
  from one file or the folder (warning there would describe a difference this cache does not have).

A check run (`suppressModals`, every `--selftest-*`/`--export-psf` run) keeps the silent store — no
headless run blocks on a modal nobody can click. An existing cache is left alone (the first cache
wins, as before). All fifteen call sites ask; the stores themselves are unchanged.

## 177.8 Verification

`devbuild akseq-qt` zero warnings; ctest full suite green (see the round's commit body for the
count); `--ui-strings en` and `ja` exit 0; the export matrix re-run on the fresh build writes the
correct format for **15 of 17 writers** end-to-end (ff7 ff8 ff9 ff4 ff5 ff6 ct rd ffx actraiser
actraiser2 smw sd3 smrpg it), with the two honest named refusals recorded above (sd2 Phase C; the
FF9 "Final Battle" row is the working fixture — a base-less song such as "101 The Place I'll Return
to Someday" is refused BY the measured docs/109 base-capability check, which is the writer working,
not failing). The N64 writer's own refusal for a 28-track song against the sm64 ABI's 16 channels is
recorded in docs/176 §176.8's domain.

## 177.9 Open

* **sd2 native re-encoder** — Phase C (docs/133 §5): the verbatim path cannot fire for this corpus
  because the import's own bank plan edits the model; the refusal sentence is the honest state.
* **The n64 writer's ABI/channel refusal** — a 28-track OoT song refuses against the sm64 ABI's 16
  channels; the n64 writer is docs/165-170's domain and was under another row's claim this round.
* **Interactive-prompt ergonomics** — the cache question is a stock `QMessageBox::question`; if the
  user wants it theme-styled like the frameless modals, that is a follow-up pass over
  `library_cache_prompt.cpp` only.
