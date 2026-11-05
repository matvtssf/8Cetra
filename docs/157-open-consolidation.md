# 157 — One Open: Open Project and Import MIDI folded into the File card (2026-11-04)

The user's request: *"do you think it might be better to consolidate the Open Project, and Import MIDI
functions into the general Open dialogue box?"* — then, on the no-song wrinkle: *"just add to the midi
import modal the driver that the user will want to use."*

## 157.1 The problem

Three entry points answered "open a file", and they made the user know what KIND of file they were
holding before any picker ran:

* the Open modal's **File card** — one picker dispatching by extension (`.nes`, `.sfc/.smc`, `.spc`,
  disc images, the song families), but `.8ct` and `.mid` were not in the dispatch: either fell through
  to `openSong` and was refused by the magic check;
* `File > Open Project (.8ct)…` — a bare native picker, runnable with no song;
* `File > Import MIDI…` — gated on a loaded song, raising the options modal, whose own file picker ran
  *inside* `ui::importMidi`.

The same shape had already been consolidated once on the other side of the menu: four export entries
became one "Export" whose modal decides the format (docs/153 §153.2). Open had the identical shape.

## 157.2 What changed

* **The File card's dispatch grew two routes** (`ui/shell.cpp`, `onFileOpenRequested`): `.8ct` →
  `openProjectAt(path)` (exactly the post-picker body the old menu entry ran) and `.mid/.midi/.rmi` →
  `importMidiFromOpen(path)` (the options modal + the adoption body shared with `--import-midi`, with
  no second picker). Two filter rows joined `familyFilters` — `io.filter.project` and a MIDI row built
  on `io.filter.midi` — so the wildcards reach "All Supported" through the existing harvest.
* **The File menu keeps one "Open…"** (`menu.file.open`), raising the same `OpenChoiceDialog` the
  transport's Open button raises. `File > Import MIDI…` and `File > Open Project (.8ct)…` are gone;
  Import SoundFont stays its own entry (a library, not a session document), as does Save Project As.
* **The import modal's target is a PICKER** (`MidiImportDialog`, objectName `midiImportTargetDriver`):
  every registered output driver, seeded with the id the caller passed (the session's target, or the
  default on a bare launch). Changing it recomputes the capability flags, re-offers the rows
  (`refreshForTarget()`, the one place that state is applied), rebuilds the budget line and resets the
  preset to Recommended — a choice made for the previous target may not exist on the new one. The
  dialog exposes `targetDriverId()`; `ui::importMidi` converts for the selection and returns it, so the
  session adopts the machine the model was converted for. The analysis is NOT re-run: the detection is
  target-independent (only its trailing report line named the target, and the dialog now skips that
  line — the picker and the budget line carry the live fact).
* **A bare launch becomes a session from the import itself.** With no song, the modal's chosen driver
  names the fresh session (`driverId_`), `applyOutputTarget` runs before the adoption, and
  `adoptImportedMidi`'s existing bank logic hands the fresh session the target's own sample bank
  (docs/153 §153.11h). The headless seam learned the same order: `--import-midi` with no song now
  creates the `ff7:16` placeholder session `--new-song` used to be required for, instead of refusing.
* **The no-song self-test** (`--selftest-ui`) now asserts the always-runnable action is
  `menu.file.open`; every song operation must still be disabled without a song.
* Keys: `menu.file.open` added; `menu.file.importMidi`, `menu.file.openProject`, `io.title.importMidi`,
  `io.title.openProject` removed (en + ja, catalog test enforces parity); `open.file.desc` names MIDI
  files and `.8ct` projects. `io.filter.midi` / `io.filter.project` are reused unchanged.

## 157.3 Verification (2026-11-04, `build-ui`, this tree)

* Zero warnings across the whole `ui` target (`/W4`); `ninja akseq-qt` exit 0.
* ctest 212/212; `tools/selftests_all.ps1` 17/17 flags exit 0, `--ui-strings` en + ja resolve.
* The bare-launch order measured headlessly: `--import-midi test.mid` (no `--new-song`) exits 0 with
  `import-midi: applied`, `state: driver=ff7 tracks=5 notes=209`, the FF7 bank installed from the host
  image ("the session had no bank of its own"), timeline live — this run was a refusal before the
  change. The `--new-song ff7:16` + `--import-midi` order still applies.
* `--shot-dialog midiimport` screenshot inspected: "Output driver" is the picker showing FINAL FANTASY
  VII; the detected pane ends at the file's own facts with no stale `target` line. Without the change
  the same capture shows a static label plus the `target ff7: …` analysis line.
* The card dispatch itself (picker → route) is not headlessly drivable — the native picker has no seam,
  the same limit the `.nes`/`.spc` routes have always had; the route handlers are the covered bodies.

## 157.4 Deliberately unchanged

* Import SoundFont stays a menu entry: it loads a library that feeds the modal's patch matching, the
  same reason Export Manifest stayed out of the Export consolidation.
* The MIDI options modal is not flattened: consolidation is routing, not removal of capability.
* `importMidiForCheck` / `adoptImportedMidi` remain one shared adoption body for the card route and the
  headless seam.

## 157.5 The modal brought to the design standard, two columns (2026-11-04, later the same day)

The user's follow-ups: *"fancy up that midi import modal … modernize it and bring it up to design
standards similar to what the other modals"*, then *"prioritize making the layout a 2 column layout
and section off the options into their own areas … put the status text on the bottom"*.

* The modal now uses the other modals' idiom (`ui/export_dialog.cpp`'s `dialogCard` frame,
  `help_dialogs.cpp`'s right-aligned `QFormLayout`, `dialogNote` helper lines, a bold in-card section
  header, the muted `openCardDesc` sentence under the title): a muted description, then **two columns
  of sectioned cards** — left: Output driver (picker + full-width budget note), Presets and levels,
  Pedals and touch; right: Vibrato and pitch slides, Repeated bars and loops — then a **full-width
  status strip** ("Detected in the file" + the analysis pane + the GM-defaults footnote) at the
  bottom. New keys `midiimport.desc`, `midiimport.section.presets/touch/gestures` (en + ja).
* **A disabled input now LOOKS disabled** (`ui/theme.cpp`): there was no `:disabled` rule for
  `QComboBox`/`QLineEdit`/`QSpinBox`, so the modal's deliberately inert rows — the file has no such
  gesture, each says so in its tooltip — rendered identical to live ones and the user reported
  *"these dropdowns don't seem to be responding"*. Measured with an env-gated row dump
  (`AKSEQ_MIDI_GEO=1` prints each row's enabled state and tooltip): on a file without sustain /
  aftertouch / legato / CC 1 / slides those rows are `DISABLED` **by design** and the enabled rows
  respond. The theme now dims disabled inputs (`@textFaint` ink), the same treatment its disabled
  buttons, checkboxes and menu items already had.
* **The honest minimum** (`MidiImportDialog::showEvent`): the forms measure their rows before the
  stylesheet's fonts apply, so `minimumSizeHint()` understates the real need and the dialog opened
  squeezing its forms — measured as the four-row presets card's rows at 26px pitch under 32px combos,
  first seen as overlapping text. The card-order A/B (same card breaking at the top and at the bottom
  of the column) ruled out content, and the forced-height probe ruled out the capture: it is
  compression. Pinning `setMinimumSize(sizeHint())` on first show makes the window grow instead.
* The redundant file-summary line under the section header is gone (the pane's first line IS that
  sentence; carrying both made the page tall enough to squeeze). `midiimport.summary` stays in the
  catalogs, unreached, as with other retired keys.
* Verified on the probe link (the canonical `akseq-qt.exe` link is refused while the user's own app
  holds the file — LNK1104, to be retried for packaging): zero warnings in the touched TUs, ctest
  212/212, `--ui-strings` en + ja 331/331, `--selftest-ui` PASS, `--import-midi test.mid` bare-launch
  applied, and the modal screenshot inspected through every iteration above.
