# 160 — The MIDI patch catalogue: resolve GM programs through the output driver's instrument list

> **2026-11-13 folder correction:** the per-game instrument catalogue moved from the top-level `instruments/`
> into `library/banks/` (inside the portable library repository). The `instruments/ff7.instruments.json` paths
> quoted in the measured output below are what the loaded build printed at the time; the catalogue itself is
> now `library/banks/ff7.instruments.json`.

**Round: 2026-11-07.** The user's report, verbatim:

> "cam we improve midi importation please? the midi patches don't seem to match the instrument GM patch
> numbers used in the output drivers"

then, asked which reading they meant:

> "FF7's driver has hard coded General MIDI instrument patch numbers in its instruments json correct? The
> imported MIDI should be trying to use those if they exist"

and a second request folded in:

> "also, the import soundfont library option should be in the MIDI open modal shouldn't it?"

This document is the decision record and the measured evidence for both halves. The GIFs change no format:
the imported model stays the FF7-shaped canonical `Sequence`, and the numbers a `0xA1 ProgramChange` writes
stay the OUTPUT driver's own, exactly as docs/143 §6 and docs/153 §153.11k established them.

---

## 160.1 The defect, measured on the binary the user was running

The user's build was `build-ui\ui\akseq-qt.exe`, launched BARE (no auto-load: `lastSong=-1` in the saved
settings — the previous round's session left it at the default). A bare launch never runs
`MainWindow::refreshFromModel()` (it runs at the end of every load path), so at import time:

* `instrumentModel_` is **EMPTY** — the shell's copy only exists after a song loads;
* `importMidiFromOpen` hands that empty model to `ui::importMidi` (analysis + conversion).

Measured with `--shot-dialog midiimport:scratch/cloudsmiles.mid` on a bare launch — the modal's "Detected
in the file" pane, before any fix:

```
channel 0: 76 note(s), program 0
channel 1: 100 note(s), program 57
channel 2: 96 note(s), program 58
channel 3: 27 note(s), program 71
```

`program 57` is the FILE's General MIDI patch number written as if it were a program: there was no
catalogue in force to resolve it, so `analyzeMidiFile`/`importMidiFile` took the documented fallback
(`program = patch`). With the FF7 catalogue in force the same channels read:

| file channel | GM patch | should resolve to |
|---|---|---|
| 0 | 0 | FF7 program 52 "piano" |
| 1 | 57 | FF7 program 33 "trombone" |
| 2 | 58 | FF7 program 35 "tuba" |
| 3 | 71 | FF7 program 48 "clarinet" |

So the mismatch was not a scoring error and not a catalogue edit: **the catalogue was never consulted on a
bare-launch import**, and raw GM numbers (which mean something else entirely in the FF7 program space —
FF7 program 57 is its "banjo", GM patch 105) were written into the song.

The same empty-model hole existed in `--import-midi`: `importMidiForCheck` masked it by calling
`newSong("ff7",16)` first, which builds the model. The real UI route never does that — it is the first
thing a bare launch can do (`Open` → `.mid`).

### 160.1.1 What the FF7 catalogue actually declares

`library/banks/ff7.instruments.json`, read through the same loader the shell uses
(`config::instrumentModelFromDriverCatalogue("ff7")`, measured):

* **128 programs**, every one carrying a name, GM patch, GM bank and drum flag;
* **99 programs declare a GM patch** (0..127 — the other 29 are `-1`, "not assigned");
* those 99 instruments cover **55 distinct GM patches**, because one GM family is deliberately spread
  across several FF7 banks (the six GM-48 strings of docs/153 §153.11k).

55 of GM's 128 programs therefore have an FF7 instrument. The other 73 do not, and there is no
catalogue-faithful resolution for them: the report names each one and says the GM number was written
instead. Nothing invents a "closest" instrument — a family guess into this catalogue is not safe (FF7's
own assignments are idiosyncratic: its program 0, "Sine Wave Mid", declares GM 80), and docs/117's rule
that a miss is a miss rather than another list's answer applies here too.

---

## 160.2 The law this round implements

**The patch catalogue is resolved for the OUTPUT DRIVER and for the IMPORT, not for whatever the session
happened to have loaded.** One helper decides it, in this order:

1. a **loaded SoundFont library** (docs/153 §153.7) — its editable preset catalogue, which is also what the
   `Import a SoundFont library…` row adds to the modal;
2. the **output driver's own instrument catalogue** when it is program-indexed —
   `config::instrumentModelFromDriverCatalogue(target)`. Today that is the FF7 catalogue: its keys ARE the
   program numbers a `ProgramChange` writes, and its `gm_patch` values are the hard-coded GM numbers the
   user is asking about;
3. the **session instrument list** when it declares any GM patch (a loaded song's manifest overlay);
4. the **standard General MIDI numbering** (`config::standardGeneralMidiModel()`, program N == GM patch N)
   — the honest fallback: the file's own GM numbers are written, and the report says that is what happened.

**PROGRAM-INDEXED CATALOGUES ONLY.** A catalogue may be consulted as a program table only when its keys are
program numbers. `ff7` qualifies. `ff4` is keyed by the ROM's sample id and `ff5` by library index; writing
those keys as programs would address a different sound, so those drivers answer empty at step 2 and the
chain falls through with a reason. The alternative — pretending an FF5 library index is a program — is the
"patches don't match" defect wearing a different driver's name.

The catalogue in force is **named in the conversion report and in the modal**, and the report now counts the
program changes that found no instrument, so "resolved" can no longer be read as "all of them matched".

---

## 160.3 The Sound library row (the user's second request)

The modal gains a **Sound library** card under the Output driver:

| entry | what it means |
|---|---|
| **Current instrument list** | the catalogue the import would have used anyway — on a normal session that is now the FF7 catalogue, labelled with its GM coverage |
| **Import a SoundFont library…** | opens the `.sf2` picker (the existing `io.filter.soundfont`) inside the modal, parses it with the core SF2 reader (docs/153 §153.11f), and uses its presets as the patch catalogue; the imported library is handed back to the shell so the session adopts it exactly like `File → Import SoundFont (sound library)…` |
| **General MIDI numbers (no instrument list)** | the standard GM numbering: the file's GM numbers are written unchanged, which is what an IT/SF2-oriented output wants and what makes the Impulse Tracker instrument header's MIDI-program field agree with the file |

A note under the row says which catalogue is in force and how many of its programs declare a GM patch; a
catalogue with none is named as unusable instead of being used silently. Changing the row **re-runs the
analysis** with the new catalogue, so the "Detected in the file" pane and the conversion cannot disagree
about the program a channel resolves to.

This makes `MidiPatchChoice` (declared in docs/153 §153.3, never read by the converter) real: the caller
resolves the source into a model and fills `catalogLabel`, and the converter prints that label. The importer
still receives one `InstrumentModel` — the dialog is the only thing that knows about files.

---

## 160.4 What changes, file by file

* `core/include/akseq/config/instrument_model.h` + `core/src/config/instrument_model.cpp` —
  `summarizeGmCatalogue`, `instrumentModelFromDriverCatalogue`, `standardGeneralMidiModel`, the standard
  GM program and percussion name tables.
* `core/include/akseq/midi/midi_import.h` — `MidiPatchChoice::catalogLabel`; the caller-resolves-the-source
  contract stated on the struct.
* `core/src/midi/midi_import.cpp` — the patch report names the catalogue (`... resolved through <label>`),
  per-change lines are catalogue-agnostic, an unresolved count is printed, and `applied` states the
  catalogue. Resolution semantics are unchanged.
* `ui/midi_import_dialog.h/.cpp` — the Sound library card, the SF2 picker, the re-analysis on change, the
  effective patch model handed to the caller.
* `ui/io_dialogs.h/.cpp` — `importMidi` converts with the dialog's effective catalogue and returns an SF2
  library imported from inside the modal for the session to adopt.
* `ui/shell.h/.cpp` — `midiPatchCatalogueModel()` (the chain above), used by the Open-card route, the
  `--import-midi` check and the `--shot-dialog midiimport:` seam; the check measures the real bare-launch
  path (no synthetic `newSong` first) and reports `state: patch_catalogue=`.
* `tests/gate_midi_import.cpp` — scenario [C]: a window whose FIRST action is the import, asserting the
  FF7 catalogue resolves the file and the adopted session plays.
* `tests/midi_import.cpp`, `tests/instrument_model.cpp` — the core pins (empty model ⇒ unresolved count and
  the GM number kept; catalogue model ⇒ the driver's program; GM numbering ⇒ program == patch).
* `locales/en.txt` + `locales/ja.txt` — the new modal strings (both languages; `--ui-strings` is the gate).

## 160.5 What this round does NOT claim

* **No family/nearest-patch guess.** A GM patch with no instrument in the catalogue keeps the GM number and
  is named. An instrument the catalogue does not have cannot be invented.
* **No per-driver program tables for FF4/FF5.** Their catalogues are not program-indexed (160.2); a future
  round that builds a program table for them would extend `instrumentModelFromDriverCatalogue`, not this
  round's call sites.
* **The SF2 library still does not play.** Its catalogue resolves patches (docs/153 §153.11f) and a track's
  samples are the session bank's; SF2 PCM playback through the AKAO bank remains the open item it was.

## 160.6 Verification

**The binary measured.** `build-ui\ui\akseq-qt.exe` (Release/Ninja, rebuilt after every edit; the user's
running instance was closed, so the canonical link and the package could both be made) and the packaged
`dist\8Cetra\8Cetra.exe` (see the package paragraph below). This is the development build the round's
user had been running and the deployed binary respectively.

**The defect, on the exact flow the user ran — a BARE LAUNCH, then the import** (no `--new-song`,
`AKSEQ_SETTINGS_FILE` pointed at a private file):

```
build-ui\ui\akseq-qt.exe --import-midi scratch\cloudsmiles.mid --exit-after 9000
```

BEFORE this round the conversion that ran without a built instrument list — the modal's own analysis on a
bare launch, and the falsification run below — took the raw GM number as the program: the same modal read
`channel 1: program 57` where it now reads `program 33 (trombone)` (docs/160 §160.1). AFTER:

```
import-midi: applied
  patches: 22 program change(s) on 20 source track(s), 22 resolved through the FF7 instrument catalogue (instruments/ff7.instruments.json)
  patch: source track 1 "Flute Alt": GM 73 bank 0 -> program 46 "flute"
  ...
  patch: source track 16 "Piano": GM 0 bank 0 -> program 52 "piano"
  patches: catalogue = the FF7 instrument catalogue (instruments/ff7.instruments.json)
  state: patch_catalogue=the FF7 instrument catalogue (instruments/ff7.instruments.json)
  state: tracks=29
  state: notes=1685
  state: bank=FF7 sample bank
```

**The modal, photographed on a bare launch** (`--shot-dialog midiimport:cloudsmiles.mid`, image saved to
`shots\midiimport-cloudsmiles.mid.png` and looked at):

* the Sound library card is present with `Patch matching: Current instrument list` and the note
  *"Patch matching uses the FF7 instrument catalogue (instruments/ff7.instruments.json): 99 of 128 programs
  declare a GM patch"*;
* the detected pane reads `channel 0: 76 note(s), program 52 (piano)`, `channel 1: ... program 33
  (trombone)`, `channel 2: ... program 35 (tuba)`, `channel 3: ... program 48 (clarinet)` — the FF7
  catalogue's own answers, where before it read the raw `program 0 / 57 / 58 / 71`;
* the dialog measures 941 x 961 logical px against a 941 x 892 minimum (no `CLIPPED` line), after the
  Pedals-and-touch card moved into the right-hand gestures column to make room for the new one.

**The gate** — `tests\gate_midi_import.exe` (real `MainWindow` + real `MidiImportDialog`), **PASS 94 checks**,
scenario [C] being the bare-launch path that cannot pass without the fix, [D] the modal row (three entries,
the effective catalogue, both locales' notes, and the row actually rewiring the conversion: selecting the GM
numbering swaps in the program==patch catalogue, the converter's `patches` choice, the report label and a
freshly re-analysed detected pane), [E] the `--ui-strings` report headlessly in both locales.

**Falsification — the check was watched failing.** With the temporary `AKSEQ_FALSIFY_PATCH_CATALOGUE`
branch returning the pre-fix `instrumentModel_` (empty on a bare launch), the same gate reported:

```
[FAIL] C: GM 0 resolves to FF7 program 52 through the driver's catalogue: ... no instrument declares this GM patch (the GM number is used as the program)
[FAIL] C: the patch line is a resolution, not the unresolved fallback: ...
[FAIL] C: the catalogue in force is the FF7 instrument catalogue: the session instrument list
gate_midi_import: FAIL (3 of 89 checks failed)
```

That is the user's symptom reproduced exactly, so scenario [C] measures the fix rather than the code's
shape. The temporary branch was removed and the gate re-run green.

**The rest of the bar.**

| check | result |
|---|---|
| full build (`tools/devbuild.ps1 -All`, 933 targets) | exit 0; touched files force-recompiled — **zero warnings** |
| `ctest --test-dir build-ui -j 4` | **222/222 passed, 0 failed** (124.85 s) |
| `--ui-strings` (both locales, canonical exe) | **343 of 343 resolved PASS**, exit 0, `en` and `ja` |
| `tools/selftests_all.ps1 -BuildDir build-ui` | **17 run, 0 failed, 0 skipped** |
| core tests | `midi_import` **193 checks**, `instrument_model` **488 checks**, both 0 failures |
| the FF7 catalogue numbers | 128 programs, **99** declare a GM patch, **55** distinct patches (asserted in `tests/instrument_model.cpp`, not quoted from a comment) |
| package (`tools/package_dist.ps1 -BuildDir build-ui`, after the source commit `1756f07`) | **OK** — `dist\8Cetra\8Cetra.exe`, 42 files / 44.2 MB; archive `dist\8Cetra-1756f07-win64.zip`, sha256 `C7EAEFFE…B1E3` (19.4 MB). The script's own isolated re-check ran `--ui-strings` 343/343 in both locales and loaded the instrument catalogue from the package (`[0] Sine Wave Mid`), and its launch screenshot passed (151,554 bytes) |
| packaged `dist\8Cetra\8Cetra.exe` re-checked | bare-launch `--import-midi scratch\cloudsmiles.mid`: `patches: 22 program change(s) on 20 source track(s), 22 resolved through the FF7 instrument catalogue (instruments/ff7.instruments.json)`, `state: patch_catalogue=…`, 29 tracks / 1685 notes / FF7 sample bank; `--shot-dialog midiimport:` prints the same catalogue and the `library=Current instrument list` summary; `--ui-strings` **343/343** in `en` and `ja` |

**What is not measured, and why.** The SoundFont file picker inside the modal raises a native Qt dialog, so
no headless check can answer it; the SF2 *catalogue* path is exercised end to end by the SF2 reader's own
tests (docs/153 §153.11f) and the modal's row-wiring checks, but a real `.sf2` picked through that dialog is
a human gesture. The `--shot-dialog midiimport:` seam is the shipped modal's own construction path, so the
picture above is the product's dialog rather than a drawing of it.
