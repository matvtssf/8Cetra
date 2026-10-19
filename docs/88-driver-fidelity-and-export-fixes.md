# Driver fidelity and the export/preview corrections

Status: written 2026-10-18. §1–§6 are landed and verified. §7 is the driver-faithful playback round opened by
the user's follow-up report; it records the root cause already fixed and the work in flight, and is filled in
as each piece is measured.

The user's second review of the SPC-output round, verbatim:

> "The VU meter has leaking pixels in each mode."
> "When converting FF7, 8 or 9 music to say, FF4 or 5 or 6 output drivers, the reverb needs to convert to an
> equivalent echo setting. Each FF4/5/6 have hardcoded echo settings from what I remember, so just like
> there's a conversion from Echo to Reverb, so must there be a Reverb to Echo conversion (for each game)."
> "When previewing a song and I change the output driver, it doesn't actually sound like the other output
> drivers are changing."
> "The export modal needs to show 'SPC' instead of 'PSF' when exporting in FF4 5 or 6 drivers. It also is
> malfunctioning because when I export to SPC, it doesn't save a file it then reopens another file dialogue
> box and then tries to open a file."
> "I still opened FF4 music and it default targets to FF7. It needs to default target to its own output
> equivalent of the FF4 driver by default."

## 1. The VU meter's leaking pixels

**Cause, measured, not guessed.** `SpuChannelStrip::paintEvent` drew the trough as
`drawRoundedRect(cell, 2, 2)` with `QPen(colour, 1)`. A 1-pixel pen stroke is centred on the integer cell
boundary, so half of it (0.5 logical px) landed outside the 14x26 cell — one full device pixel at
devicePixelRatio 2, ringing every cell. It appeared "in each mode" because the trough is drawn before and
independently of the mode's bar; the bar fill itself never escaped. Measured on the before capture
(strip x=641 y=44 w=384 h=38): **3,648 non-background pixels outside the cell+label rects per frame**
(2,944 pure `theme_.border` #303848 plus antialiased blends), 152 px on each of the 24 cells; under the
FF5 8-channel target the same ring was 2,048 px of danger red (#E84242) outside cells 9–24; the 12x2 layout
leaked 88 px/cell (2,112 px/frame).

**Fix** (only `ui/shell.cpp`, `SpuChannelStrip::paintEvent`): integer cell rects, `setClipRect` per cell
around trough/bar/stripe, the trough drawn as a **filled** 1-logical-px border (a stroke would straddle the
boundary again) with integer inner and outer rects, the bar an integer rect inside the cell with the level
mapping unchanged, the number clipped to its own integer label rect.

**Proof** (`shots/vu-pixels/leakmap.py` rebuilds the cell+label rects from the widget's constants and counts
pixels outside them that differ from the pane surface; label rects are excluded so text cannot mask it):

| capture | before | after |
|---|---|---|
| 24x1 ADSR / VOL / FULL | 3,648 / 3,648 / 3,648 | 0 / 0 / 0 |
| 12x2 full width | 2,112 | 0 |
| real `--width 800`, visible region | 1,168 | 0 |
| FF5 8-channel target (danger red) | 2,048 | 0 |
| FF9 dynamic (5 voices) | 3,648 | 0 |

![VU leak map, before (magenta ring around every cell) and after (none)](images/vu-leakmap-before-after.png)

![The strip after the fix](images/vu-strip-after.png)

A build that removed the clip and the filled border rings every cell with a one-device-pixel row/column of
#303848 / #E84242 / #74AEFA; the after maps contain zero.

## 2. Reverb becomes each game's own echo

New module **`codec::snes::reverbToEcho`** (`core/include/akseq/codec/snes/reverb_to_echo.h`, implemented in
`core/src/codec/snes/reverb_to_echo.cpp`, tests in `tests/reverb_to_echo.cpp`: **154 checks**). It converts
the PlayStation reverb the model carries (`0xC2` on/off, `0xEA` depth 0..10240, `reverbType`) into the S-DSP
state the target game's driver uses:

* **Routing**: EON bit `t` for every track `t<8` with any `0xC2` or any `0xEA` depth>0 at any tick — a union
  over the song, which is how the per-frame EON bitmap works (docs/31 §3.3/§3.4, docs/44 §5.2).
* **Volume**: `EVOL = clamp(lround(maxDepth * 127 / 10240), 0, 127)` — the exact inverse of the converters'
  depth arithmetic; the loudest depth wins because the S-DSP EVOL is one chip-global register.
* **The games' hardcoded settings**: FF4 EDL 5 (80 ms), EFB `0x46`, fallback EVOL `0x23`; FF5 EDL 5, EFB
  `0x64`, fallback EVOL `0x19`; FF6 EDL 5, EFB `0x64`, fallback EVOL `0x19`; FIR set 0 (identity `7F 00…`) for
  all (docs/31 §2.3/§5.2, docs/44 §5.2.1, docs/50 §9.2–§9.3).
* A model that already carries a snapshot-derived S-DSP state is returned untouched — the real capture is
  the authority — and a dry PlayStation song gets `present=false`, EON 0, EVOL 0: it cannot acquire echo.
* The PS1 `reverbType` is **reported, never mapped**: it is PlayStation room character and the S-DSP has one
  delay line, a feedback and an 8-tap filter. FF4's four FIR sets are song data (set 0 in 65/67 snapshots),
  not derivable from a PS1 preset, and FF6 animates its FIR (105–325 vectors per song); the static identity is
  named as the honest fallback rather than presented as the cartridge's filter.

The three SPC encoders now write this state instead of keeping the base snapshot's unrelated DSP block for a
PlayStation source (snapshot-derived state is still written unchanged; a dry song still keeps the block).
Measured export diagnostics, FF7 `101 The Prelude` onto a real snapshot: FF4 `EON 0xFF; EVOL 127/127; EDL 5;
EFB 0x46; FIR set 0`, FF5 `EFB 0x64`, FF6 `EFB 0x64`. Two documentation conflicts were found and recorded in
the header and the diagnostics, with the decoder as the authority: the FF4 `$D4` and FF5 `$F5` operands are
documented as "halved 0..255" but the decoders read them as 0..127 EVOL, and the round-trip requires the
decoder's units.

The FF6 encoder also lost a tick-0 `0xEA` on track 0 unconditionally (it was treated as the FF6 importer's
PSX prologue). It is now dropped only when the model is SNES-derived, so a PlayStation source emits its
`$F2 EchoVolume` at its tick, with rounded operands (truncation lost one EVOL step) and the converted EON as
the stream's initial routing. Re-import verification: depth 10240 reads back 10240 on all three drivers;
depth 8062 reads back 8063/8062/8062 (each driver's own quantisation), a case the old FF6 truncation failed.

## 3. The preview sounds like the selected driver

The Song List modal's output-driver choice is now read by the preview at play time
(`previewOutputDriverFor`: live dialog combo → headless seam → session target, validated against
`DriverStatus::Current` with the ff7 fallback; it never writes `pendingOutputDriverId_`), and the preview
applies the target in all four branches (NES, SNES ROM, FF8/FF9 import, FF7):

* FF8/FF9 targets: the target's own dynamic allocator (`LowestPriority`), plus FF9's reserved-voice cursor.
* FF4/FF5/FF6 targets: the target's S-DSP echo instead of the PS1 reverb — `reverbToEcho` for a PlayStation
  source, the model's own snapshot echo for a same-game SNES document.
* FF7 target: unchanged (PS1 reverb).

Measured (`--selftest-songlist-preview`), the same FF7 document under three targets:

```
BEFORE (target ignored, every case the ff7 control):
  target {ff7,ff5,ff8}: allocation=OneToOne snesEcho[absent] psxReverb[enabled,songOn=1] peak=4591
AFTER:
  target ff7: allocation=OneToOne      snesEcho[absent]                            psxReverb[enabled,on=1] peak=4591
  target ff5: allocation=LowestPriority snesEcho[present,enabled,audible=61197,v=127] psxReverb[disabled]    peak=6594
  target ff8: allocation=LowestPriority snesEcho[absent]                            psxReverb[enabled,on=1] peak=4591
  target ff5 (dialog live combo): same as the ff5 case
```

The change is audible, not a label: peak 4591 → 6594 for dry music (the echo return adds energy) and the
PS1 reverb flips to disabled. A real `SongListDialog` is constructed, `ff5` selected in its real
`QComboBox`, and the shipped `previewPlaySong` is called for the live-combo case. Limits: the dialog is
constructed rather than `exec()`d; FF9's reserved cursor is set by the same two lines as `applyOutputTarget`
but is not directly asserted (no Player getter); a same-game SNES document keeps its own capture rather than
cross-converting echo between SNES games.

## 4. The Export modal says SPC, and SPC export is one dialog

* The format tab is retitled **SPC** and the header sentence becomes the SPC sentence when the selected
  output driver is an FF4/FF5/FF6 writer; PS1 writers keep **PSF**. The retitle is dynamic on the
  output-driver combo (`ExportDialog::formatTabText`, `selectOutputDriverForCheck`, `syncFormatLabels`).
  Locale keys `export.tab.spc`, `export.note.spc` (plus the driver-base keys below) are in `locales/en.txt`
  and `locales/ja.txt` key-for-key.
* The broken flow was **ordering**: the interactive route chose the save path, then `exportSpcWithOutputDriver`
  resolved the driver base and opened a second **OPEN** dialog for the `.spc`. The base is now resolved before
  the save picker (`ensureOutputDriverBase`), and the Export modal itself carries a "Driver base (.spc)" row
  (Browse, seeded from a loaded snapshot or a remembered/`--driver-base` file) whose OK gate makes the state
  explicit. The user sees: Export → maybe one base choice in the modal → **one Save As** → the `.spc` written.
  (The supplied-base round, §7.5, makes even that choice unnecessary.)
* Verified in `build-t7`: `--export-psf-dialog out.spc --output-driver ff5 --driver-base <snapshot>` prints
  `export pickers answered, in order: save` and writes a 65,920-byte `.spc`; a loaded FF5 `.spc` gives
  `pickers: save` with "the loaded snapshot supplied the base"; the deliberately old-order build prints
  `save, base` and fails the check. Modal photographs: `--shot-dialog export` shows the SPC tab and sentence
  with the driver-base row and OK disabled until a base; `--shot-dialog export:ff7` shows the unchanged PSF
  modal.

![The Export modal on an FF4 target: SPC tab, SPC sentence, driver-base row](images/export-spc-modal.png)

![The same modal on a PS1 writer: PSF tab and sentence unchanged](images/export-psf-modal.png)

## 5. A ROM's own writer is its default output target

The load path was already right — measured headless, `output target: source=ff4 rule=ff4 target=ff4
session=ff4`. The stale piece was the Song List modal's ROM branch, which hard-coded `suggestOutputDriver("ff7")`
with a comment saying FF4/FF5/FF6 have no output writer (true before the SPC round, false after it). It now
suggests `outputTargetForSource(romDriverId_)` — the same registry rule the shell applies on load — so FF4
music opens on FINAL FANTASY IV, FF5 on V, FF6 on VI, and only a game with no writer (NES) falls back to ff7.
An explicit choice in the dropdown still wins. Commit `cf9b870`; evidence:
`--rom "FF4SNES/Final Fantasy IV (Japan).sfc" --shot-dialog songlist` shows TARGET DRIVER "FINAL FANTASY IV".

![The Song List modal opened on the FF4 ROM now defaults to FINAL FANTASY IV](images/songlist-ff4-target.png)

## 6. FF7 → FF6 export could not express a looped song

`FF7 → FF6` refused every looped FF7 song: `a branch destination (model event offset 396) does not correspond
to an encoded event, so the V4 stream cannot express it`. Cause: the FF7-shaped model's loop is an
unconditional `0xEE Jump` to a byte offset; the FF6 encoder's counted-loop recompression collapsed runs of
identical events into `$E2`/`$E3` and skipped the later copies with their labels, so a jump back into a
repeated lead-in rest had no emitted byte. The repeat grouping is now destination-aware (a group may not
swallow the first walk-order occurrence of any branch destination), layout is translate→resolve→place→patch,
and a destination that names no emitted event degrades only that branch, named, instead of refusing the whole
song. New regression section in `tests/ff6_spc_export.cpp` (+37 checks, total 110). Measured on the full FF7
corpus of 90 songs onto one FF6 snapshot: **88 exported, 88/88 re-imported, 0 driver/sample byte mismatches**;
the two refusals are memory capacity with byte counts (One-Winged Angel 5554 and World Crisis 6118 against a
4060-byte song region). FF6-native corpus unchanged (38/71 fit, 316 still 1627 bytes, round trip exact).

## 7. The driver-faithful playback round (in progress)

The user's follow-up, verbatim, is the round's specification:

> "In Final Fantasy IV, V, VI, and VII the VU meters should be 1:1 for tracks to VU hardware meters. They're
> not. I'm seeing playback voices on channels higher than 8 for the SNES music. ... the sequencer is acting
> like a PlayStation driver rather than a Super Nintendo driver. ... If I am importing FF6 music, and choosing
> the FF4 driver, I am expecting: the drums to be baked as sequences; all samples that have ADSRs typically
> applied to them converted to GAIN envelope, and for the ADSR to be used as release like FF4 does it; no
> legato or slurring, but slurs converted to pitch shifts and legatos to be ignored; if there's tremolo and
> that's not supported by the driver, those baked as volume commands. ... ALL selected drivers must change the
> way the sequencer plays, disabling features that the specific selected driver does not use, and utilizing
> the quirks that the selected drivers utilize, including ... hardware channel playback features (echo only in
> preview and sequencer for FF4/5/6, but not just ANY echo settings, the echo settings THOSE DRIVERS USE).
> It needs to sound like those games!"

### 7.1 The root cause of "voices higher than 8": the driver rows said PlayStation

The rows for `ff4`, `ff5` and `ff6` in `core/include/akseq/config/driver.h` carried
`ChannelAllocation::LowestPriority` — the FF8/FF9 dynamic allocator — so the Player spread an eight-track
SNES song across the PlayStation engine's 24 voices, exactly the user's report. They are now `OneToOne`, and
`PlayerOptions::hardwareVoices` (set from the driver's `budget.channels`: 8 for the S-DSP, 24 for the
PlayStation) caps one-to-one playback, so a converted 16-track FF7 song under an FF4/FF5/FF6 target sounds
its first eight tracks — the same eight its exported `.spc` would carry. Measured before/after on the FF6 ROM
song (`--selftest-ui`): `allocation=lowest player=lowest` → `allocation=onetoone player=onetoone`.

### 7.2 The target-driver bake contract

`core/include/akseq/play/target_bake.h` defines `bakeForTargetDriver(sequence, bank, targetDriverId,
sourceDriverId)`: a copy of the FF7-shaped editing model (plus a bank copy where envelopes are rewritten) in
which the selected driver's own rules hold, with a `TargetBakeReport` counting every conversion and naming
every loss. The model is never mutated; echo is not the bake's job (that is `reverbToEcho`, §2). Per-driver
rule files (`target_bake_ff4.cpp`, `_ff5.cpp`, `_ff6.cpp`) implement: drums as sequences, FF4's
ADSR→GAIN/release-only rule, slur→pitch shift where the driver has no slur, legato dropped, tremolo→volume
where unsupported, and the per-command drop lists taken from the measured command tables.

### 7.3 Mapping into the target driver's bank

The mapping modal's OUTPUT column is being made target-aware: for an FF4/FF5/FF6 target it lists that game's
own bank (`buildFf4BankForImport` / `buildFf5BankForImport` / `buildFf6BankForImport`) instead of the FF7
catalogue, and each row gains **Import from input** (`map.importFromInput`), which imports that source sample
into the target bank as a new instrument (`importArticulationFromBank`). The entry point is being added for
the user's scenario (an FF7 song whose output target is changed to FF4), not only for SNES-file imports.

### 7.4 The sequencer runs the target's echo

With a SNES target, loaded playback and preview run the target's S-DSP echo (same-game snapshot echo, or
`reverbToEcho` for a foreign source) and never the PlayStation reverb, with the target's own hardcoded echo
registers (§2). The playback Player is built from the baked sequence/bank for the selected target; the
editing model stays unbaked.

### 7.5 8Cetra supplies the driver base

The user: *"the user shouldn't have to 'supply their own base SPC' to grab its driver, why aren't we supplying
it for them?"* The repository already embedded the FF5 driver image; FF4 and FF6 did not, which is why the
export fell back to asking for a snapshot. A generator (`tools/make_snes_export_base.py`) extracts a complete
unedited base snapshot for each of FF4/FF5/FF6 from the reference fixtures (largest usable song region) into
committed generated headers; `suppliedSnesExportBase(driverId)` returns it, and the export precedence becomes
loaded snapshot > chosen/`--driver-base` file > supplied base. Export then always has a base and never opens a
picker for one; the modal row shows "the driver base supplied by 8Cetra" and Browse is an override.

## 8. Verification

The state after §1–§6 on the shared tree: full `ctest` **111/111 passed** (the new `reverb_to_echo` test is
one of them; `ff6_spc_export` is 110 checks), `tools/selftests_all.ps1` **10/10**, `--ui-strings` 72/72 in
`en` and `ja`, zero warnings in `ui/`. §7 is verified increment by increment as it lands; its measurements are
recorded here when each piece is green.

Honest limits, named rather than smoothed over: the PS1 SPU renders ADSR only, so an FF4 GAIN envelope is an
approximation built from the measured rate tables (docs/45) and every approximated instrument is named; an
imported "Import from input" sample can be played, but writing it into an exported SNES `.spc` additionally
needs BRR encoding and ARAM placement, which is staged behind a named limit at the exporter; a target game's
sample bank needs that game's data — supplied by the embedded bases for playback/exports, supplied from the
user's ROM where a ROM is available; and no emulator playback is launched (SmartScreen rule), so the claims
are structural, measured audio, and re-import based.
