# 85 — The FF8/FF9 output round: what was built and how it was verified

This is the verification companion to `docs/83` (design) and `docs/84` (plugin guide), and the implementation
companion to `docs/78`/`docs/82` (the measured allocators) and `docs/81` (the instrument standard). It names
**which binary** and **which check** proves each claim, because a passing unit test and a shipped path are not
the same thing.

## 1. What the round delivers

| User request (verbatim intent) | What now does it |
|---|---|
| "start enabling FF8 and FF9 output drivers" | `ff8` and `ff9` `OutputDriver`s in `core/src/driver/builtin_outputs.cpp`, registered through the plugin registry; `driver::writePsf` writes the container; the Export dialog lists them and the PSF export dispatches on the choice. |
| "start using the dynamic channel priority output system" | `PlayerOptions::allocation == LowestPriority` (FF8/FF9), implemented in `core/src/play/player.cpp`: lowest free voice → steal smallest live `ENVX` → drop; a released voice is not freed until `ENVX` 0, which staggers assignment and lets ADSR tails ring. `OneToOne` (FF7) is unchanged. FF9's reserved-voice cursor (`FE 10/11/1D/1E`) is implemented behind `PlayerOptions::reservedVoiceCursor`, set from the selected output driver. |
| "VU meters need to show which dynamic channels are being engaged" | The 24-cell hardware strip is fed by `Playback::voiceStatus()`: in dynamic mode a cell's label is the **track the voice is serving**, and a relocated voice's label is accent-coloured (the earlier 2px left stripe was removed because it read as a thicker left border); in OneToOne the label stays the hardware channel. Both screenshots in §3. |
| "when FF8/FF9 output mode is enabled, all imported converted effects map to their FF8/9 equivalents" | `mapEffects()` (`core/src/codec/akao/akao_effect_map.cpp`): identity / relocated (`E8..F2,FD,FE` → `FE` space) / converted (tempo divisor, tuning law, explicit-length notes) / dropped-with-name classes. The live FF9 export reported **identity 4080, relocated 16, converted 1806, approximated 0, dropped 0** on 105 Vivi's Theme (§2). |
| "if the user is in FF9 output driver mode … that PSF needs to export with FF9's driver and not FF7's" | `MainWindow::exportPsfTo` dispatches on the output driver; `exportPsfWithOutputDriver` builds the request and calls `driver::writePsf`. FF8 → MiniPSF with `_lib=ff8.psflib`; FF9 → self-contained PSF: the user's own 0xF0000 driver prefix + the song's data blocks. The FF7 host-image path is untouched. |
| "keep input and output drivers modular … plugins" | `core/include/akseq/driver/` (contract + registry + PSF writer), `docs/84` (contributor guide), built-ins registered through the same API a plugin uses. Dynamic `.dll` loading is deliberately out of v1 and named as such. |

## 2. End-to-end evidence (the shipped path, not a unit test)

Both commands run the real application, headless, through the same code the Export dialog calls:

```
akseq-qt <song.psf> --output-driver ff9 --driver-base <song.psf> --export-psf out.psf
akseq-qt <song.psf> --output-driver ff8 --driver-base ff8.psflib --export-psf out.minipsf
```

`--output-driver` puts the selected driver in force through the same write the driver-change dialog performs
(the check seam additionally accepts a registered plugin driver while its catalogue row is still `Future`);
`--driver-base` names the user's own container; `--export-psf` then runs the dispatch.

**FF9 (105 Vivi's Theme.psf, 22 tracks / 1804 notes / 171.90 s):**

| | original | exported FF9 PSF, re-imported |
|---|---|---|
| tracks / notes | 22 / 1804 | **22 / 1804** |
| length at file tempo | 171.90 s | **171.90 s** |
| collection | 96 arts, 260,352 sample bytes | 40 arts (one per program — the converted model's shape), 260,352 sample bytes |
| programs | 40 | 32 |
| effect-map report | — | identity 4080, relocated 16, converted 1806, approximated 0, dropped 0 |
| container | self-contained | self-contained, 0xF0000-byte driver prefix from the user's own file + data tail |

**FF8 (102 Balamb Garden.psf):** original import 26 tracks / 956 notes / 196.25 s; exported **MiniPSF**
(`_lib=ff8.psflib`) re-imports as 24 tracks / 899 notes / **196.25 s** (24/899 is the converted model's own
shape — the importer already merged the 26 source tracks onto 24 channels; the exported file carries what the
model holds). Export/import duration equal to the last 0.01 s.

### 2.1 A timing defect found and fixed during integration (honest record)

The first end-to-end FF9 export re-imported as **62.13 s** with the same note count. Cause, measured by adding
a diagnostic to the encoder and separating the two mechanisms: an AKAO byte stream carries time only inside
note/tie/rest delta bytes, while a converted model expresses silence as **absolute-tick gaps**; the first encoder
wrote events back to back (collapsing gaps), and the second version padded gaps but advanced the clock by the
model's `deltaTime`/`duration` fields, which are **0** on converted notes, so the padding duplicated every note's
own duration (15,937 ticks written for an 11,696-tick model, +37 %). The fix derives the clock advance from **the
written byte itself** (the 11-entry delta table for `0x00..0x99`, the explicit length byte for `0xF0..0xFD`) and
fills every positive gap with explicit rests in ≤256-tick chunks. Post-fix: exact match in §2.

## 3. VU-meter evidence (screenshots, looked at)

* `scratch/shots/vu-ff9-dynamic.png` — session output driver **ff9**, `--play`: five voices engaged, and the numbers
  under the lit cells read **10, 11, 3, 6, 5** — the TRACKS being served, not the hardware channels. The
  assignment is visibly staggered rather than 1:1.
* `scratch/shots/vu-ff7-statica.png` — same song, default **ff7** session driver: the lit cells are labelled **7, 8, 9**,
  i.e. their hardware channel numbers, unchanged from before this round.

(`--report` with `--play` prints `spuChannels lit=5/24 mask=0x00001F` in ff9 mode and `mask=0x000F80` in ff7
mode for the same song/time — a machine-readable echo of the same fact.)

## 3a. The catalogue rows are Current now

core/include/akseq/config/driver.h marks f8 and f9 DriverStatus::Current. That is what makes them
selectable in the Song Info driver change and why the Export dialog's Output-driver list offers them (the list
is built from the plugin registry, but the session driver it is seeded with needs a selectable catalogue row).
The evidence for the flip is this document's section 2: both writers were exercised end to end on the user's
own containers and their output re-imported with matching notes/length. 	ests/driver_registry.cpp now asserts
**six** Current drivers (FF7, FF4, FF5, FF6, FF8, FF9) instead of four, and the comment there records why.

## 4. Test and build evidence

| Check | Result |
|---|---|
| `ctest -R plugin_registry` | 42 checks, 0 failures (registry contents, detection order, adapter vs direct importer, duplicate-id refusal) |
| `ctest -R psf_writer` | 25 checks, 0 failures (Overlay text at VMA 0x80100000 + `_lib`; TextImage base‖tail + no `_lib`; refusals) |
| `ctest -R akao_effect_map` | 148 checks, 0 failures (every class, exact tempo ratio 218453333/214998204, tuning law, drops) |
| `ctest -R v3_encode` | 105 checks, 0 failures (FF8/FF9 structural layouts + round trips through the real importers, fixture-backed on the user's own containers) |
| `ctest -R player_dynamic_alloc` | 205 checks, 0 failures (free-list order, steal choice/order, no KOFF on victim, stagger, reuse after ENVX 0, drops, FF9 cursor, OneToOne byte-equality digest `0x960877ABD4597653`) |
| `cmake -S . -B build-ui` / full build | configures; builds with zero new warnings |
| package | `tools/package_dist.ps1` (BuildDir named in the round report) |

## 5. Honest limits (see docs/83 §9 for the full list)

* The FF7-shaped model is the interchange. Effects it cannot express (overlay/alternate voices, `CD`/`D0`/`D1`
  no-ops) are **dropped and counted**, not silently approximated.
* Converted drums export as programs (the V3.x drum kit is a structure outside the sequence); `EC`/`ED` are
  reported as dropped for a native FF7 source.
* FF9's writer emits an instrument set whose contents are chosen by `V3InstrumentSetMode` (docs/83 §6): the
  **empty set** by default (non-zero `instrRel`, sixteen `0xFFFF` slots — our `looksLikeFf9Image` predicate
  requires a non-zero offset, so without it an exported FF9 PSF would fall through to the FF7 decoder on
  re-open), a caller-declared 16-slot set, or a per-program derivation. FF8 keeps zero offsets (six retail FF8
  songs have no set). **2026-10-20:** the PSX round added the declared/derived modes and verified them through
  the real FF9 driver; the default stayed byte-compatible (docs/107 §6.2).
* **2026-10-20, fixed:** the writer used to drop notes/ties/rests whose written span exceeded the explicit
  form's 256 ticks, and it did not emit the `0xA5` OCTAVE state command for models that carry absolute keys —
  both were measured on the real FF9 driver through the PSX conversion (22 dropped notes and a six-octave
  transposition on FF5 PSX `101`). Long spans now expand into chained `FC`/`FD` events and the octave is
  derived from `Event::key`; `tests/v3_encode.cpp` `[4c]` pins both (docs/83 §5).
* FF9's driver base was exercised with one real document (105); all 108 share the 0xF0000 geometry per docs/69
  §6, but only one was round-tripped here.
* The FF8 driver-base validation is marker-based (`looksLikeFf8Image`); a corrupt-but-marked psflib passes the
  check and would fail at play time instead.
* Imported FF9 songs do not yet carry `FE 10/11/1D/1E` through the importer (the import converter drops them),
  so the reserved-voice cursor is exercised by synthetic sequences and by the Player, not by a retail FF9 song.
* The catalogue rows stay `Future` until this round's binary is packaged and checked; the export seam accepts a
  registered plugin driver independently of the catalogue status so checks are not blocked by it.
* **The FF9 reader caps imported tracks at 24** (`akao_ff9_import.cpp`), so an exported song with 25–32 model
  tracks plays correctly on the FF9 driver but loses its extra tracks when re-opened through this project's own
  FF9 importer. Raised tracks come from the PSX importers' overlap lanes (FF1 up to 32; docs/107 §8) — a
  model-side limit to revisit, not a writer defect.
* **One FF6 document cannot fit a single V3 sequence block**: `315a Ending Theme (part 1)` converts to 410,958
  bytes and the writer refuses it by name (`u16` block size, docs/107 §8); a real FF9 container would need
  that song split across sequences.
