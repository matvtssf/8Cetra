# Driver fidelity and the export/preview corrections

> **2026-12-20 capability audit:** this is an earlier round's record. Statements about a driver having no output writer (FF8/FF9, FF4-6/SNES, N64, GC, IT, FFX, ...) describe that round, not today: 22 output writers are registered (19 writable, 3 read-only). The current state is `docs/247-effects-destination-capability-audit.md`.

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
around trough/bar, the trough drawn as a **filled** 1-logical-px border (a stroke would straddle the
boundary again) with integer inner and outer rects, the bar an integer rect inside the cell with the level
mapping unchanged, the number clipped to its own integer label rect.

**Proof** (`scratch/shots/vu-pixels/leakmap.py` rebuilds the cell+label rects from the widget's constants and counts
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
* Verified in `build-t7` and since: `--export-psf-dialog out.spc --output-driver ff5` (no base flag) prints
  `export pickers answered, in order: save` and writes a 65,920-byte `.spc`; a loaded FF5 `.spc` gives
  `pickers: save` with "the loaded snapshot supplied the base"; the deliberately old-order build prints
  `save, base` and fails the check. The in-modal driver-base row and its OK gate were removed in the later
  pass (§9.4), so `--shot-dialog export` now shows the SPC tab and sentence with no base row and OK enabled;
  `--shot-dialog export:ff7` shows the unchanged PSF modal.

![The Export modal on an FF4 target, from the packaged binary: SPC tab and sentence, and no driver-base row - 8Cetra supplies the base silently, so Export leads to one Save As picker](images/export-spc-modal.png)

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
SNES song across the PlayStation engine's 24 voices, exactly the user's report. They are now `OneToOne`.
Measured before/after on the FF6 ROM song (`--selftest-ui`): `allocation=lowest player=lowest` →
`allocation=onetoone player=onetoone`.

**The 8-voice ceiling applies to every SNES target, converted songs included, and the music is kept by folding
it rather than by leaving it on channels above 8.** The first attempt clamped converted songs to eight tracks
and a 16-track FF7 song rendered peak 0: measured with `psfinfo --voice-trace`, 103 Mako Reactor's first three
seconds key every note on tracks 10, 13, 14 and 15, so dropping tracks 9+ removed all of it. The final rule
keeps the editor's full track width (tracks 9+ stay editable and red) and **folds the playback copy onto the
driver's eight voices with `consolidateTracks`** — the same merge the export modal offers — so the sequencer
sounds exactly eight channels, 1:1, without going silent. Measured on the shipped build, one frame each:

| session | `spuChannels` report | playback report | strip |
|---|---|---|---|
| FF6 ROM song, ff6 target | `lit=3/24 mask=0x0000E0` — every bit below 8 | native, no bake | cells 1-8 normal, 9-24 red |
| 15-track FF7 song (104 Anxious Heart), ff5 target | `lit=5/24 mask=0x00001F` — every bit below 8 | `target fold: 15 track(s) folded onto 8 hardware voice(s) ... 231 note(s) kept, 10 dropped` | cells 1-8 normal, 9-24 red |

![Native FF6 song: only channels 1-8 can sound; 9-24 are the S-DSP's missing voices, red](images/vu-ff6-native-target.png)

![A converted 15-track FF7 song under an ff5 target: the music is folded onto channels 1-8, and 9-24 are red](images/vu-ff7-under-ff5-target.png)

### 7.2 The target-driver bake contract

`core/include/akseq/play/target_bake.h` defines `bakeForTargetDriver(sequence, bank, targetDriverId,
sourceDriverId)`: a copy of the FF7-shaped editing model (plus a bank copy where envelopes are rewritten) in
which the selected driver's own rules hold, with a `TargetBakeReport` counting every conversion and naming
every loss. The model is never mutated; echo is not the bake's job (that is `reverbToEcho`, §2). Per-driver
rule files (`target_bake_ff4.cpp`, `_ff5.cpp`, `_ff6.cpp`) implement: drums as program-change + note pairs,
FF4's ADSR→GAIN/release-only rule, slur→pitch shift where the driver has no slur, legato dropped, tremolo→
volume where unsupported, and the per-command drop lists taken from the measured command tables.

It is wired into loaded playback and preview through `Playback::load`, which builds its Player from the baked
copy (the editing model stays unbaked) and runs the target's echo. Measured, same FF7 document switched to
ff5: `loaded playback target ff5: peak=5073 allocation=OneToOne voices=16 hardware=0
effects snesEcho[present,enabled,steps=15999,audible=13410,volume=127] psxReverb[disabled,songOn=1]
bake[target=ff5 source=ff7 baked=yes drums=0 drumUnmapped=0 adsr=0 releaseKept=0 slurToPitch=18
legatoDropped=0 tremoloToVolume=0 dropped=92 tracks=16] PASS`. The bake tests are `target_bake` 66 checks,
`target_bake_ff5` 62, `target_bake_ff6` 56.

### 7.3 Mapping into the target driver's bank

The mapping modal's OUTPUT column is target-aware: for an FF4/FF5/FF6 target it lists that game's own bank
(`buildFf4BankForImport` / `buildFf5BankForImport` / `buildFf6BankForImport`) instead of the FF7 catalogue,
and each row gains **Import from input** (`map.importFromInput`), which imports that source sample into the
target bank as a new instrument (`play::importArticulationFromBank`, 36-check fixture-free test). It is
reachable from the Song Info Change dialog and the load path for an FF7 song, not only for SNES-file imports;
the accepted answer becomes a playback bank whose program map points each source program at the chosen target
articulation. Measured on the real dialog, FF7 song with an ff4 target: OUTPUT · FINAL FANTASY IV, 22
articulations named from the cartridge (strings, guit, piano, harp, flute, rsnare, kick, …), the row for input
`#21 triS` pointed at the new articulation after one "Import from input"
(`program 21 -> articulation 22 (resolves to 22 of 23)`), and the check ended `target-bank mapping: PASS`.

![The instrument mapping modal with an ff4 target: the OUTPUT column is FINAL FANTASY IV's own bank](images/map-target-bank.png)

### 7.4 The sequencer runs the target's echo

With a SNES target, loaded playback and preview run the target's S-DSP echo (same-game snapshot echo, or
`reverbToEcho` for a foreign source) and never the PlayStation reverb, with the target's own hardcoded echo
registers (§2). Measured in the preview check (`--selftest-songlist-preview`, same FF7 document under three
targets): ff7 target `snesEcho[absent] psxReverb[enabled]`; ff5 target `allocation=OneToOne,
snesEcho[present,enabled,steps=63999,audible=61332,volume=127], psxReverb[disabled], peak=10535`; ff8 target
`allocation=LowestPriority, psxReverb[enabled]`. The live Song List combo case resolves the same way.

### 7.5 8Cetra supplies the driver base

The user: *"the user shouldn't have to 'supply their own base SPC' to grab its driver, why aren't we supplying
it for them?"* The repository already embedded the FF5 driver image; FF4 and FF6 did not, which is why the
export fell back to asking for a snapshot. A generator (`tools/make_snes_export_base.py`) extracts a complete
unedited base snapshot for each of FF4/FF5/FF6 from the reference fixtures (largest usable song region) into
committed generated headers; `suppliedSnesExportBase(driverId)` returns it, and the export precedence becomes
loaded snapshot > chosen/`--driver-base` file > supplied base. Export then always has a base and never opens a
picker for one; the modal row shows "the driver base supplied by 8Cetra" and Browse is an override. Measured
from a working directory containing **no fixture folders at all** (so nothing but the embedded base could
supply the driver), an FF7 song exported to each writer:

```
ff4: driver=ff4 form=spc written=...spc  (65,920 bytes)
     spc export: base supplied by 8Cetra (ff4) (65920 byte(s)) - the application's own reference image; a
     loaded snapshot, a chosen file or --driver-base overrides it
ff5: driver=ff5 form=spc written=...spc  (65,920 bytes)   same base line for ff5
ff6: driver=ff6 form=spc written=...spc  (65,920 bytes)   same base line for ff6
```

## 8. Verification

The merged tree, verified with a low-parallelism build to spare the machine (2026-10-18): zero warnings in
`ui/` and `core/`; `ctest --test-dir build-lead -j 2` **115/115 passed, 0 failed** (`reverb_to_echo`,
`target_bake`, `target_bake_ff5`, `target_bake_ff6` and `akao_bank_import` are among the new gates);
`tools/selftests_all.ps1` **10 run, 0 failed, 0 skipped**, including `--selftest-songlist-preview` (target echo,
bake and 1:1 width) and `--selftest-snes-modal` (target-bank mapping PASS in a PSF run, mapping latch PASS in a
ROM run; each half reports the other as "not measured" rather than failing on an absent fixture);
`--ui-strings` **73/73** in `en` and `ja`.

Honest limits, named rather than smoothed over: the PS1 SPU renders ADSR only, so an FF4 GAIN envelope is an
approximation built from the measured rate tables (docs/45) and every approximated instrument is named; an
imported "Import from input" sample can be played, but writing it into an exported SNES `.spc` additionally
needs BRR encoding and ARAM placement, which is staged behind a named limit at the exporter; a target game's
sample bank needs that game's data — supplied by the embedded bases for playback/exports, supplied from the
user's ROM where a ROM is available; a converted PlayStation song keeps its editor track width instead of the
S-DSP's eight (the voice-ceiling scoping of §7.1, with the export writing eight and reporting the rest); and no
emulator playback is launched (SmartScreen rule), so the claims are structural, measured audio, and re-import
based.

## 9. The "do it properly" re-run (2026-10-18, later the same evening)

The user re-sent the fidelity report and asked for it point by point. What changed in this second pass:

### 9.1 Eight voices, for real, and the music kept (Point 1)

The previous pass scoped the S-DSP voice ceiling to native SNES documents and left a converted song at the
editor's width; the user's re-report says the selected driver must govern playback ("I'm seeing playback
voices on channels higher than 8 for the SNES music"). A different approach keeps BOTH requirements: when a
song has more tracks than the target's voices, the PLAYBACK copy is folded onto the driver's channels with the
same merge the export modal offers (`codec::akao::consolidateTracks`), so the music stays audible and the
sequencer runs one voice per channel. The editor model is untouched (tracks 9+ still shown and red).

Measured: `--selftest-songlist-preview` on 104 Anxious Heart under an ff5 target: 15 tracks folded onto 8
voices (276 notes kept, 10 dropped), peak 10328, `voices=8`, `echo audible=61381`, `psxReverb[disabled]`;
loaded playback reports the same via the new report lines `target bake` / `target fold` (visible in `--report`).

![Native FF6 song: only channels 1-8 can sound; 9-24 red](images/vu-ff6-native-target.png)

![Converted 15-track FF7 song under an ff5 target: 15 tracks folded onto eight voices, 9-24 marked red](images/vu-ff7-under-ff5-target.png)

**The crash this exposed, and its real cause.** The first clamp crashed both checks. Bisecting by stage found
`refreshFromModel` → `InstrumentPanel::setBank`, and an AddressSanitizer build gave the exact defect: a
**heap-use-after-free**. `InstrumentPanel` keeps a raw `AkaoBank*`; a bank-changing `Playback::load` destroys
the old Player, and with it the previous bank, and `onDriverChange` then read the panel's dangling pointer
(`vector<AkaoArticulation>::size()` on freed memory). Both load sites now re-point the panel's bank immediately
after the load (`instruments_->setBank(playback_.bank(), instrumentNames_)`); ASan re-ran clean and the checks
pass.

### 9.2 A driver change during a preview changes the preview (Point 2)

The user: *"when I'm previewing an FF7 song and then change the music system driver manually, I expect the sound
system output to change and the reverb to turn into echo ... the settings FF5 uses ... FF4 uses."*
`onDriverChange` now rebuilds a running sandbox for the new target (`previewRow_` remembers the row), so the
target's own echo and bank are heard without pressing play again. A new check line asserts it in place:

```
songlist preview live driver change: before(ff7) peak=6879, after(ff5) peak=10328 voices=8
allocation=OneToOne effects snesEcho[present,enabled,steps=63999,audible=61381,volume=127]
psxReverb[disabled,songOn=1] -> PASS: the running preview followed the manual driver change to ff5's own echo
```

### 9.3 The mapping modal maps into the TARGET driver's samples (Point 3)

A SNES import whose resolved target is a different SNES writer now skips the legacy FF7 translation modal and
opens the TARGET-BANK modal after the import (`target-bank mapping`), where the OUTPUT column is that driver's
own bank. Measured: FF7 song + ff4 target `target-bank mapping: PASS` with FINAL FANTASY IV's articulation
names (no FF7 names) and one "Import from input"; FF6 music + ff4 target produced a mapped FF4 bank and the
bake reported the expected conversions in one line:

```
target bake target=ff4 source=ff6 baked=yes drums=0 drumUnmapped=0 adsr=113 releaseKept=15
slurToPitch=16 legatoDropped=42 tremoloToVolume=0 dropped=2 tracks=8
```

and `bank="mapped target sample bank"` (the FF4 bank), instead of the FF7 bank the user reported.

The modal's legacy "ECHO" preset row was still present in target-bank mode, showing "4: Hall" under the FINAL
FANTASY IV output column; for a SNES target the echo is the driver's hardwired S-DSP setting, so the row is now
hidden there (it still appears for PS1 targets, whose reverb the preset does describe). Re-photographed on the
packaged binary for the exact scenario, an FF6 song with an ff4 target: INPUT rows, TRANSPOSE and
`OUTPUT - FINAL FANTASY IV` with the FF4 bank's own names (`#36 Rsnare -> 11: rsnare`, `#32 bassoon -> 8: dbass`)
and no ECHO/Hall row (`docs/images/map-target-bank.png`).

The FF5 target's bank is named from the game's own sample library now (the same join the drum bake uses), so
its OUTPUT column speaks FF5's vocabulary rather than "Sample NN":

![The mapping modal for an ff5 target: OUTPUT is FINAL FANTASY V's own bank, named from its sample library](images/map-target-bank-ff5.png)

![The mapping modal with an ff4 target: FINAL FANTASY IV's own samples in the OUTPUT column](images/map-target-bank.png)

### 9.4 No SPC-injection UI in the Export modal (Point 4)

The user: *"Remove the SPC injection stuff in the export modal."* The "Driver base (.spc)" row, its Browse
button, the red required sentence and the OK gate are gone. 8Cetra supplies the base silently (a loaded
snapshot and `--driver-base` still win), so Export leads to exactly one Save As picker. Measured on the real
dialog and the button path: `export modal SPC injection: driver-base row absent, OK enabled`, `export pickers
answered, in order: save`, `driver=ff5 form=spc written=...` (65,920 bytes); the modal screenshot shows the SPC
tab, SPC sentence and no base row.

![The Export modal after removing the SPC-injection UI: SPC tab and no base row](images/export-spc-modal.png)

### 9.5 Testing FF4/FF5/FF6 outputs with the 999 Unused song (Point 5)

The user named *FF7 999 Unused* as the conversion fixture: few samples, few channels. Measured:

* 999 exported to each writer with the supplied base: **ff4 / ff5 / ff6 all write 65,920-byte `.spc` files**
  (`driver=ff4|ff5|ff6 form=spc`), the ff5 file re-imports through the FF5 path.
* The bake report under every SNES target shows the drum bake working once the target bank is bound:
  `drums=125 drumUnmapped=36 dropped=59` for ff4/ff5/ff6 (with the source's FF7 bank it was
  `drums=0 drumUnmapped=161`, which is exactly why binding the target bank matters).
* FF6 music -> ff4 target: `adsr=113 releaseKept=15 slurToPitch=16 legatoDropped=42` - the ADSR-to-GAIN fold,
  the release-only rule, slurs to pitch shifts and legato dropped, naming the transformations the user asked
  for.

### 9.6 Verification

On the merged tree: full build at `-j2` **zero warnings** for every target; `ctest` **115/115 passed**;
`tools/selftests_all.ps1` **10 run, 0 failed, 0 skipped**; `--ui-strings` resolves in `en` and `ja`.

The driver-fit gate is `tests/driver_fit.cpp` (CTest `driver_fit`). It bakes **FF7 999 Unused** for all three
targets, fails if the baked model retains an opcode that target's rule file documents as unconvertible, and
carries the end-to-end round trip the sequencer needs: bake -> fold onto the S-DSP's eight voices with the same
consolidation the shell uses -> encode with the real driver into 8Cetra's supplied snapshot -> **re-read with
that driver's own decoder**.

**The FF5/FF6 drum bake now works too.** The supplied game snapshots were already named "Sample NN" by the
generic auto-bank builder, so a bank that loaded kick/snare/crash rows reported no percussion rows and FF7
drum-mode hits could not be mapped. The builder now names every row it extracts from a supplied FF5/FF6 snapshot
using the game's own sample library (`kFf5SlotMap`/`kFf6SlotMap` joined to the embedded names from
`FF5SNES/sample_library.json` and `FF6SNES/sample_library.json`, generator `tools/make_snes_sample_names.py`).
Measured on the fixture (10 tracks, 1259 events, 2 drum-mode markers):

```
driver fit banks: ff4 22 articulation(s) / 10 percussion row(s); ff5 18 / 10; ff6 19 / 9
driver fit: ff4 kit is partial - 125 hit(s) baked onto the bank's 10 percussion row(s), 36 hit(s) beyond them reported unmapped
driver fit: ff5 kit is partial - 125 hit(s) baked onto the bank's 10 percussion row(s), 36 hit(s) beyond them reported unmapped
driver fit: ff6 kit is partial - 125 hit(s) baked onto the bank's  9 percussion row(s), 36 hit(s) beyond them reported unmapped
```

i.e. drums are baked as ProgramChange+Note pairs under all three targets; the 36 hits beyond the bank's row
count are counted unmapped and named (the source kit has up to twelve records, the supplied banks expose 9-10
named percussion rows), and no drum-mode marker survives anywhere. The same naming makes the mapping modal's
OUTPUT column speak the game's vocabulary for FF5/FF6, not just FF4.

The round trip is complete for all three (the FF5 key column normalises its own percussion key space - the
decoder writes 60 + kit record where the bake writes the articulation's unity key, the same hit - and says so):

```
driver fit round trip ff4: folded 10 -> 8 track(s), wrote 563 note(s)/65920 byte(s),
  re-decoded 563 note(s), keys matched 563/563 (100.0%); echo EDL 5 EFB 0x46 EVOL 127 -> PASS
driver fit round trip ff5: folded 10 -> 8 track(s), wrote 563 note(s)/65920 byte(s),
  re-decoded 563 note(s), keys matched 563/563 (100.0%); echo EDL 5 EFB 0x64 EVOL 127 -> PASS
driver fit round trip ff6: folded 10 -> 8 track(s), wrote 325 note(s)/65920 byte(s),
  re-decoded 784 note(s), keys matched 563/563 (100.0%); echo EDL 5 EFB 0x64 EVOL 127 -> PASS
```

Every note the folded model carries is found in the re-imported .spc, and the S-DSP echo in the exported
snapshot is the selected driver's hardwired setting (EDL 5 / 80 ms; EFB 0x46 for FF4, 0x64 for FF5/FF6, EVOL
full), not a PlayStation preset. The tick column is reported rather than hidden: the encoders rebuild time from
each driver's own note-length ladder, so median drift is 1-2 ticks. Suite: **116/116 tests passed** including
the gate; bar unchanged (zero-warning build, selftests 10/10, ui-strings en+ja).

Still named, not hidden: the 36 hits beyond each supplied bank's named percussion rows stay unmapped (the
source FF7 kit has twelve records; adding more rows means changing the supplied snapshot's sample set, not the
bake); the automatic (headless) target-bank binding remains off after it stalled even without the import
gesture - the binding runs through the user-facing Change dialog and a visible load, which are the paths the
checks drive; a full BRR transcode of an imported sample into the exported ARAM remains the staged exporter
half; and no emulator is launched, so the claims are measured audio, structural and re-import based.

## 10. The 2026-10-19 report on the 999 demo and the Final Battle re-export

Three bugs were reported from the shipped build (build-ui at `2bbb1b7`). Two of them were the same defect
wearing different hats: **the export path did not apply the codec the sequencer applies**, and **the FF4 writer
refused a song that only needed its sequence moved**.

### 10.1 Drums disappeared converting FF7 999 to FF5/FF6

Playback bakes a foreign model for the selected SNES driver (`Playback::load` -> `bakeForTargetDriver`), but the
export path handed the writer the *unbaked* editing model. The FF5/FF6 encoders cannot express drum-mode
markers, slurs or legato, so they dropped the drums on the way into the `.spc` even though playback had them.
`OutputRequest` now carries `sourceDriverId`, and `encodeSnesSnapshot` bakes a foreign model for the target
before writing - the same rules, retried against a target bank built from the supplied snapshot when the
caller's bank carries no percussion rows. The shell sets the field from the loaded document's driver.

Measured through the shipped export path on 999 Unused (10 tracks, 1259 events):

```
ff5 output: baked the model for this driver - 125 drum hit(s) as notes (36 unmapped), 0 slur(s)->pitch,
            0 legato dropped, 0 ADSR field(s) folded, 0 tremolo->volume, 59 event(s) dropped
FF5 output: 8 track(s) / 515 note(s) / 1130 event(s) written into 1422 byte(s) ...
ff4 and ff6 report the same 125 baked hits; all three write 65,920-byte snapshots
```

`driver_fit` gates the writer path (registry -> `OutputDriver::encode`): the bake report must be present, the
drum hits must be non-zero, and the file must be a full snapshot. The 36 hits beyond each bank's named
percussion rows stay counted unmapped - the source FF7 kit has up to twelve records, the supplied game banks
expose 9-10.

### 10.2 The FF4 re-export said "out of memory" although only the sequence changed

The FF4 writer required the whole track stream to fit the base's own game-song region - **4,080 bytes** in the
supplied snapshot - and refused otherwise, because the next byte is the first sample. A song imported from the
Final Battle ROM needs ~3,059 bytes unedited but can cross 4,080 after a few edits, and the refusal read as
"out of memory" even though no sample had to change.

The writer now fills the base's own song region first and spills remaining track streams into the base
snapshot's **free ARAM spans**: it reads the base's own DSP directory, walks each sample's BRR blocks to the
END flag, and uses only the spans no sample occupies (between samples, and between the sample bank and the echo
ring). Samples, driver image, tables, zero page and DSP registers stay byte-identical; only the eight track
pointers at `$2000` and the dead base-song bytes change. A song that genuinely cannot fit anywhere still fails,
and the message names both the song region and the free total.

New fixture-free test `tests/ff4_free_space.cpp` builds a song larger than 4,080 bytes and asserts: it exports
(with the free-ARAM diagnostic), 1,440 notes re-decode, **all 13 directory samples compare byte-for-byte equal
to the base**, the driver area below the song region is unchanged, and the DSP block is unchanged. This is the
user's rule - an edit must change the sequence, never the samples.

```
ff4 free space: PASS - long song written into the base song region and free ARAM with 13 sample(s)
                byte-identical, 1440 note(s) re-decoded
```

### 10.3 What is still open from this report

* **Bug 2 (FF7 -> FF4 "Convert" does an arrangement)** is reproducible only in the interactive flow and its
  wording admits two readings (tracks merged/folded vs instruments remapped onto FF4's bank). It needs one
  sentence from the user naming which observable is wrong before the button behaviour is changed.
* **The 96 KiB/64 KiB reading on an FF4 import** is not the SPC writer adding samples: the writers copy the
  base snapshot's sample bank untouched (now gated by `ff4_free_space`). The reading is the *import's playback
  bank*: the FF4 import re-encodes the whole 22-sample library as 44.1 kHz PSX ADPCM (150,208 bytes) and the
  ARAM pane counts the used subset of that inflated bank. The pane should instead quote the song's original
  **BRR** byte count from the source image; that plumb (source-image BRR sizes per used sample) is the next
  change, and it is measured, not guessed.
* The full-tree link and `dist` repackage for this commit were blocked by an unrelated, in-flight hex-viewer
  feature that another agent has in the shared working tree (`core/include/akseq/hexdoc/`, `ui/hex_view.h`,
  locale/theme/shell edits not part of this commit). This fix was verified in a clean detached worktree at
  `852732c` instead; packaging resumes once that feature lands.


### 10.4 The imported-song ARAM figure now reads in the unit the user asked for

Verified on the clean-HEAD build, FF4 Final Battle imported from the cartridge:

```
snes import: bank in use: FF4 sample bank (22 articulations), 22 articulation(s)
snes-aram: 39 KiB used of 64 KiB limit (songSamples 25 + opcodes 5 + driver 0 + echo 10)
snes-aram samples: this song uses 25317 byte(s) across 7 articulation(s) from 7 program(s)
```

Before the change the same import read `96 KiB used of 64 KiB` with `songsamples 82`, because the meter counted
the playback bank's 44.1 kHz PSX-ADPCM copies of the 150,208-byte library. It now quotes the song's original
BRR bytes (`AkaoArticulation::sourceBrrBytes`, populated by all four SNES bank builders); the writer was
already copying the base snapshot's sample bank untouched, and `ff4_free_space` gates that.


### 10.5 Bug 2: clicking Convert now CONVERTS - it no longer folds the song into an arrangement

The user, 2026-10-19: "going from FF7 to FF4 does an arrangement when I click convert." The cause was the
playback copy, not the button: `Playback::load` folded any song with more than eight tracks onto the S-DSP's
eight voices with `consolidateTracks`, which merges notes onto other channels and drops the ones that fit
nowhere. That kept more music audible but it is audibly an arrangement, and it contradicted the rule from the
same report: extra tracks "stay editable but do not sound and are red on the VU".

The fold is gone from both the loaded playback and the preview sandbox. The song is played exactly as written;
`OneToOne` allocation sounds tracks 1-8, leaves 9+ silent, and the VU strip shows them red. Folding remains
available only where the user asks for it: the export modal's explicit "consolidate the tracks" option.
Measured on 104 Anxious Heart (15 tracks) under an ff5 target:

```
spuChannels  lit=5/24 mask=0x00001F        (every sounding voice inside tracks 1-8; tracks 9-15 silent)
target bake  target=ff5 source=ff7 baked=yes ... tracks=15
(no "target fold" line: nothing was merged or dropped)
--selftest-songlist-preview: PASS, preview peak 6992, voices=8, echo audible
```

So Convert converts: the sequence is transposed to the target driver's vocabulary, the extra tracks remain in
the document and are marked red, and nothing is rearranged.

## 11. The 2026-10-19 conversion rules: source samples preserved, target bank for PS1, and the same-game ROM export

The user's clarification of what a conversion must do, verbatim:

> "Load an FF6 song and switch the output driver to FF4. EXPECTED: FF6 music playing with FF6 SAMPLES through
> the FF4 driver (FF4 GAIN envelopes, ADSR folded, slur->pitch, legato dropped, tremolo->volume, drums as
> program+note), and export of an FF4-driver .spc carrying the FF6 samples the song uses."
> "Load an FF4 song and switch the output driver to FF6. EXPECTED: FF4 music with FF4 SAMPLES through the FF6
> driver, and an FF6-driver .spc carrying the FF4 samples."
> "FF7 -> FF4: clicking Convert must CONVERT, not perform an arrangement (no track folding/merging; tracks
> beyond the driver's 8 voices stay editable, silent and red)."
> "remember to convert the ADSR to GAIN when converting from FF5 or higher to FF4. Also remember to convert
> from GAIN to ADSR when converting from FF4 to other drivers."

And the export rule it belongs to: "The SPC should only be encoding samples that are being used IN THE SONG
and not in the library. ... if the samples aren't modified, they shouldn't even be CHANGING the samples,
they should be using the same BRR samples before imported into the sequencer. Only unique new samples should
be used. we shouldn't have to decode BRR and re-encode to BRR."

### 11.1 Two conversion rules, one statement each

* **SNES -> a different SNES** (FF4 <-> FF5 <-> FF6): the SOURCE game's sample set is preserved. The import
  keeps the source bank (`replaceSnesBank_` for a SNES-writer target), the target-bank mapping modal is
  NOT offered (`isSnesWriterId` / `snesToSnes`, `ui/shell.cpp`), and `Playback::load` bakes the source model
  for the target driver with that source bank. The export carries the USED source samples' original BRR
  payloads into the target driver's snapshot (`play::snesSampleTransplant`, core), with the target's own
  DIR-slot edits and program re-addressing.
* **PS1 -> SNES** (FF7/8/9 -> ff4/5/6): the TARGET game's samples play (the user's earlier rule: "if I
  import an FF7 song into FF4, I expect the FF4 samples to be playing"). `Playback::load`, when no mapping
  answer is in force, builds the target game's bank from `codec::snes::suppliedSnesExportBase()` and bakes
  against it, so the percussion bake works and the transport names the target game instead of the PS1
  image's FF7 bank. The export translates the model's programs to the target snapshot's DIR slots
  (`AkaoArticulation::sourceDirSlot`), so the file addresses real samples instead of writing FF7 program
  numbers (the measured "ProgramChange operand(s) below 0x40 ... resident boot sample" defect).

### 11.2 Measured, on `build-lead\ui\akseq-qt.exe` (VS Release)

MCP `akseq_status.bank` / `akseq_snapshot` and the `--report` bake line, one run each:

| session | `akseq_status.bank` | bake line |
|---|---|---|
| FF6 Prelude (V4), ff4 target | `FF6 sample bank` | `target bake target=ff4 source=ff6 ... drums=0 adsr=113 releaseKept=15 slurToPitch=16 legatoDropped=42 tracks=8` |
| FF4 Final Battle (V1), ff6 target | `FF4 sample bank (22 articulations)` | `target bake target=ff6 source=ff4 ... dropped=18 tracks=8` |
| FF7 999 Unused, ff4 target | `FF4 sample bank (target)` | `target bake target=ff4 source=ff7 ... drums=69 drumUnmapped=92 tracks=10` |
| FF7 999 Unused, ff5 target | `FF5 sample bank (target)` | `target bake target=ff5 source=ff7 ... drums=125 drumUnmapped=36 tracks=10` |

The sounding programs in `akseq_snapshot` are the source bank's (FF6: program 34 -> articulation 34; FF4:
programs 5/0/8/13/15/4 as the FF4 bank's own sample ids), and the FF4-target FF7 song's bake converts the
drums to ProgramChange+Note pairs (69 hits onto the supplied base's percussion rows; 92 hits beyond them are
counted, not silent).

Exports (each a 65,920-byte target-driver `.spc`):

```
FF6 Prelude -> ff4: cross-SNES sample transplant: 5 source sample(s), 21060 byte(s) of ORIGINAL BRR copied
  verbatim (cartridge -> FF4 base at ARAM $3000..$CFFF), 5 program(s) re-addressed, 11 unused target slot(s)
  cleared ... no sample was decoded or re-encoded; 8 tracks / 657 notes.
FF4 Final Battle -> ff6: 7 source sample(s), 25317 byte(s) verbatim, 7 re-addressed; 8 tracks / 1054 notes
  written into 3573 of 9250 available byte(s); decoded back: 1897 -> 1897 notes, key 1897/1897,
  tick 1897/1897, all 7 slots hold the FF4 cartridge's original bytes.
FF6 Prelude -> ff4 decoded back: 657 -> 657 notes, key 657/657, tick 634/657, all 5 slots hold the FF6
  cartridge's original bytes, 0 hold the FF4 cartridge's.
FF4 Final Battle -> ff4 (same game): same-game ROM sample transplant: 7 source sample(s), 25317 byte(s)
  verbatim, slots 1,5,6,9,14,15,16 -> 64..70, NO "below 0x40" warning (was 227), 1897 notes.
FF6 Prelude -> ff6 (same game): 5 samples / 21060 bytes verbatim, decoded 657 -> 657 notes.
FF7 999 -> ff4/ff5/ff6: PS1 -> SNES program map: 7 program(s) translated to the target snapshot's
  sample-directory slots; no "below 0x40" diagnostic; ff5 file re-imports through the app's own --spc path
  as 8 tracks / 515 notes (68+68+179+50+56+69+1+24).
```

The same-game ROM transplant exists because the writers follow 8Cetra's supplied reference snapshot of the
target game, which is a DIFFERENT SONG's snapshot: before it, the FF4 Final Battle export carried the
reference base's bank (1 of its 7 samples present; 6 slots played the Prelude's samples). The snapshot route
(a same-game `.spc` import) still copies the loaded document byte-for-byte, which is why
`ff4_free_space`/`ff4_sample_bytes` stay green.

### 11.3 Both envelope directions

* **ADSR -> GAIN** (FF5/FF6 -> FF4): `target_bake_ff4.cpp` folds per-note ADSR field events into the bank's
  measured GAIN envelopes and keeps only the release (`$DD GainRelease`). Measured on FF6 Prelude -> ff4:
  `ADSR -> GAIN bake: 113 per-note ADSR field event(s) folded into the bank's GAIN envelopes (15 release
  override(s) kept ...)`.
* **GAIN -> ADSR** (FF4 -> FF5/FF6): `target_bake_ff5.cpp` / `target_bake_ff6.cpp` write the source bank
  articulation's measured GAIN->PSX-ADSR fields as the target's own ADSR commands after each program change
  (`$DD/$DE/$DF/$E0` on V4), because V3's `$EA` / V4's `$DC` regenerate the driver's table at the program
  change; the FF4 GAIN release has no V3/V4 operand and is named rather than invented. Measured on FF4
  Final Battle -> ff6: `GAIN -> ADSR bake: 227 FF4 instrument envelope(s) ... written as 908 explicit V4
  ADSR field command(s) after each $DC program change`; FF4 Prelude -> ff6: 10 envelopes / 40 commands. The
  file still fits the FF6 writer's song region (3573/9250 bytes on the Final Battle), and it re-imports with
  the ADSR commands present (tests/target_bake_gain_to_adsr).

### 11.4 Verification and the commits

| part | commit |
|---|---|
| UI rules (source bank preserved; PS1 target bank; export request fields) | `7011685` |
| same-game ROM export plumbing | `64f44ed` |
| core: same-game ROM transplant + deep-stack fix | `8782816` |
| core: PS1 -> SNES export program map (`sourceDirSlot`) | `bc0768e` |
| core: GAIN -> ADSR for an FF4 source | `89ca113` |

Core acceptance: `tests/snes_sample_transplant` **398 checks** (all four cross-SNES pairs through the driver
registry; same-game ROM exports; PS1 -> SNES for all three writers; app-path `.spc` files decoded),
`tests/target_bake_gain_to_adsr` **34 checks** with mutation control, and the related 12-test set green.
UI/suite acceptance on the final commit: zero warnings in `ui/`, full `ctest` and every `gate_` green,
`tools/selftests_all.ps1` all rows PASS, `--ui-strings` resolves in `en` and `ja`.

Still named, not hidden: the FF4 target addresses 16 song sample slots and refuses a >16-distinct-sample
song with byte/slot counts; cross-SNES sample space is the target snapshot's own bank region and a set that
cannot fit is refused with needed/available bytes (never a silent target-library substitution); an FF4
source opened from a `.spc` snapshot decodes with raw `0x40+k` operands and is refused by name (use the ROM
decode path); a PS1 -> SNES export without the target cartridge maps onto the supplied reference snapshot's
own DIR slots (measured: the supplied FF4 base's loaded set is its resident samples 0..6, so the FF7 song's
7 translated programs address those and the file plays FF4 samples - the full target library needs the
target cartridge/snapshot in the session); the transport's ARAM figure on a PS1 -> SNES target is that
target-budget estimate and can read over 64 KiB (measured 67/64 on the FF6 target) even though the export
keeps the base snapshot's unedited bank and the file is 65,920 bytes - it is the meter's docs/87 section 3
rule, not an export fit failure; the FF4 -> ff5/ff6 GAIN -> ADSR commands are asserted through the core
target decoders (`decodeFf5SpcToFf7` / `decodeFf6SpcToFf7`, 33 / 56 ADSR field commands in the test's
files), because the shipped CLI has no V4-sequence reader; and the Open card still supports FF5 `.spc`
snapshots only, so exported FF4/FF6 files are verified by their driver decoders rather than by re-opening
them in the app.
