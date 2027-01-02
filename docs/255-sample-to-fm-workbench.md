# 255 — Sample-to-FM workbench and YM2612 sample destinations

Status: **core and modal landed in the working tree**. This document records what is
implemented, how it is verified, and what remains deliberately open.

## 255.1 One native engine, two jobs

`akseq::codec::genesis` now has a UI-free native C++ converter in
`core/include/akseq/codec/genesis/sample_to_fm.h` and
`core/src/codec/genesis/sample_to_fm.cpp`.

* **DAC Copy** resamples the whole source to a chip destination and returns
  usable PCM plus rate/root/loop metadata:
  * YM2612 channel-6 DAC — 44.1 kHz grid, 8-bit two's-complement representation
    stored on the 16-bit `SourcePcm` scale (multiples of 256, matching the VGM
    writer);
  * Sega CD RF5C164 — 32,552 Hz base rate, 8-bit quantization, one terminating
    byte accounted for;
  * 32X PWM — 22,020 Hz, 12-bit level quantization, stereo-stream byte estimate.
* **FM Rebuild** analyses the sample and fits all selected YM2612 algorithms
  (0–7) to a four-operator `config::FmPatch`:
  * pitch/root-key handling, including automatic autocorrelation pitch when a
    source has no root key;
  * 24-point RMS envelope, harmonic spectrum, attack estimate and harmonic/noise
    classification;
  * deterministic weighted objective across harmonics, waveform, envelope and
    attack;
  * per-algorithm seeded search.  The search uses a compact C++ YM2612 voice
    that mirrors the renderer's topology, operator table, feedback, detune and
    envelope rate law, so thousands of candidates stay interactive;
  * every surviving candidate is re-rendered and rescored through the real
    `GenesisRenderer`; the preview PCM and every score shown to the user come
    from that pass.

The fitter runs on a worker thread and accepts an atomic cancellation flag.
`analyzeSampleToFm` and `convertSampleToYmDac` are cheap enough to run
synchronously from the modal.  A synthetic eight-algorithm test with 300+
evaluations completes in about 0.2 s on the development machine.

The objective weights are exposed as Harmonics / Envelope / Attack focus
controls.  Quality is Fast / Balanced / Thorough; Balanced uses 16 seeds per
algorithm, one refinement round and 20 mutations per survivor, and fits the
real Green Hill DAC sample in about 0.4 s in the capture build.

## 255.2 Target profiles

The conversion modal exposes the four product profiles:

| Profile | FM | YM DAC | Sega CD RF5C164 | 32X PWM |
|---|---|---|---|---|
| Mega Drive | 6 | channel 6 (shared with FM6) | — | — |
| Mega Drive + Sega CD PCM | 6 | shared | 8 channels / 64 KiB | — |
| Mega Drive + 32X PWM | 6 | shared | — | 2 channels |
| Mega Drive + Sega CD PCM + 32X PWM | 6 | shared | 8 channels / 64 KiB | 2 channels |

The capability matrix is one value type (`sampleToFmTargetCapabilities`); the
destination picker disables chips the selected profile does not contain, and
the core refuses an unavailable destination by name.  These are conversion
profile gates, not a claim that a game ROM driver exists.

`applySampleToFmResultToBank` updates one existing bank row in memory:
FM rebuild replaces its voice with the chosen patch (`kind=Fm`, `hasFm=true`);
DAC copy replaces `sourcePcm` and marks the row `Dac`, `Rf5c164` or `Pwm` with
the converted rate, root key and loops.  The original source sample is never
destroyed on disk; the caller owns the bank copy.

## 255.3 VGM coverage

No game driver was adapted for VGM export.  VGM is a timed register-write
container, not a 68k or Z80 program.  The existing VGM writer in
`core/src/codec/genesis/genesis_export.cpp` already writes YM2612 FM/DAC,
SN76489, RF5C164 and 32X PWM, so a conversion result becomes normal hub/bank
material and no parallel export path is needed.

The sample-to-FM work added one concrete writer fix: a single-row converted
32X PWM instrument (a mono-compatible source row) now feeds both halves of the
stereo PWM stream instead of being skipped for lacking a paired left/right
row.  The converter test writes a PWM VGM and parses it back, checks the
YM2612/SN76489/PWM declaration and checks the Sega CD RF5C164 VGM clock.

The Genesis-family output drivers (`genesis`, `segacd`, `genesis32x`) are now
writable writers.  Their `OutputDriver::encode` builds a hub schedule (from
`OutputRequest::hub`, or by projecting the model through the normal hub carrier
for direct callers) and calls `exportGenesisVgm`.  The result is a complete
`OutputForm::VgmFile`; the Export dialog shows a **VGM** native tab with the
system row only, and the save picker uses `.vgm`.  `exportPsfWithOutputDriver`
has an early VGM branch so it never asks for the PSF/SPC driver-base picker that
the VGM writer does not need.  A headless export of Green Hill's imported
Genesis session produced an 8.67 MB VGM 1.71 file with YM2612 clock 7,670,454,
SN76489 clock 3,579,545 and valid sample/loop fields.

Still open for the VGM compiler (not hidden by this landing):

* mid-note pitch/volume/pan/feedback/operator automation for arbitrary patches;
* a true PWM note mixer with per-note timing and loop-aware stream restarts
  (the current VGM writer emits one generated stereo stream from the first PWM
  row);
* RF5C164 channel/sample-RAM packing under a full song budget;
* a profile-aware end-to-end export planner that accounts for the YM2612
  channel-6/FM6 sharing over time.

## 255.4 The modal

`ui/sample_to_fm_dialog.cpp` replaces the placeholder:

* source list with names, bank row numbers, lengths and rates;
  a search field above the list filters by sample name, padded bank number or
  plain row number, and each row has a **DAC** checkbox that makes that sample
  a DAC sample instead of an FM rebuild (the conversion-mode combo and the
  checkbox follow the selected row in both directions);
* analysis strip with key, harmonic share, attack and a recommendation;
* mode switch: DAC Copy or FM Rebuild; destination picker for DAC Copy;
* DAC controls: normalise, 8-bit DAC, deterministic jitter and amount, keep
  loop; jitter is reproducible from a seed and is baked into the result;
* FM controls: fit key, search quality, three focus sliders, per-algorithm
  checkboxes for all eight algorithms;
* linked Waveform / Envelope / Harmonics charts overlaying source and result;
* eight algorithm candidates with Match and H\ /\ E\ /\ A\ /\ W scores;
* full operator editor (MUL, DT, TL, RS, AR, DR, SR, RR, SL, SSG-EG, AM),
  algorithm, feedback, LFO enable/rate, AMS and PMS.  Manual edits are
  re-rendered and rescored against the same target through
  `evaluateSampleToFmPatch`; they are not a silent local change;
* Preview Source, Preview FM / Preview DAC Copy and Stop.  Each preview builds
  a one-row Genesis-family bank (`makeSampleToFmAuditionBank`) and plays it
  through `GenesisRenderer`, not through the PSX SPU sample path: a source
  preview carries the exact selected PCM/rate/root/loop, and an FM preview
  carries the exact four-operator patch currently shown in the editor.  A
  pending operator edit is flushed synchronously before Preview or Apply, so
  the sound and the committed row are the patch the user sees;
* **Auto Convert All** snapshots every decodable PCM source row and converts
  them in a background worker: rows checked **DAC** use DAC Copy, all others
  use FM Rebuild (with the same target/quality/weights/editor options).  The
  progress bar carries its status text inside itself (stage, current row and
  percentage), so updates no longer move a label beside it; the action can be
  cancelled from the same button;
* Create FM Instrument / Create DAC Sample returns the selected result and
  the original bank row; the shell commit path replaces that bank row in the
  session, reloads playback, and carries the chosen FM patch into matching
  editable-model instruments.

## 255.5 Trigger and session commit

The modal opens from **Options → Convert Samples to FM…** in every session.  It
also opens automatically when a **non-Genesis sample-based song** is converted
to one of the three Mega Drive-family output drivers (`genesis`, `segacd`,
`genesis32x`) and the loaded bank exposes at least one sample row
(`sampleToFmSourceCount`).  Switching between Mega Drive, Sega CD and 32X does
not re-open it because that is a chip-profile change, not sample-to-FM
conversion; nor does a check run or a bank with no sample sources.

`MainWindow::openSampleToFmDialog` passes the target profile, shares the main
`Playback` audition slot (Preview Source, Preview FM / DAC Copy, Stop), and on
accept copies the bank, calls `applySampleToFmResultToBank`, installs the new
source bank, updates matching `InstrumentModel` rows, reloads playback with the
converted bank, resets the hub cache, and refreshes the song/instrument panes.
For a non-Genesis output target the converted bank is stored and the status
makes clear that a Mega Drive-family target is needed to hear it.

The batch path returns `SampleToFmBatchEntry` rows (mode, patch or converted
DAC data) and the shell applies them through `applySampleToFmBatchToBank`,
which validates/applies on a copy and swaps only on success.  Playback and the
session model are then refreshed once, exactly like a single result, so the
auto-converted bank cannot be half-committed.

The visible session model and the mapping target are separate.
`instrumentModel_` (and the Instruments tab) describes the loaded game's
instruments, names, samples and FM voices; `conversionTargetModel_` is the
catalogue the mapping modal converts into.  FF7's `instruments.json` is applied
only when the loaded game itself is FF7.  `alignModelInstrumentsToBank` and
`copyBankGenesisPatchesToModel` in `core/src/play/bank_instrument_model.cpp`
make sparse `programMap` assignments (FF4, FF6 and mapped banks) and committed
FM patches agree with what the Player resolves.  The Samples list marks every
articulation the loaded sequence actually plays (an asterisk, bold accent
text, and a tooltip), computed from the sequence's note-bearing programs and
the playing bank's program map.

The source list uses `sourcePcm` when present and falls back to the SF2
exporter's `decodeBankArticulationPcm` for image-backed PS1-family rows, so an
FF7/FF8/FF9/PE bank does not appear empty merely because it has no `sourcePcm`.
For SPC sessions it also decodes SNES BRR rows through `decodeBrr`, using the
session's original snapshot bytes (`sourceSpcBytes_`) and each row's
`sourceBrrOffset`/`sourceBrrBytes`; this is the same image the cross-SNES
transplant exports from.  The automatic trigger's source count receives the same
image, so an FF6 SPC switched to Mega Drive opens the workbench with real
samples instead of an empty list.

Visual verification was done with three captures of the real dialog:
`samples-to-fm` with the FM page, `dac-segacd` and `dac-32x`.  The capture seam
is inert unless `AKSEQ_SMP2FM_UI_STATE` / `AKSEQ_SMP2FM_UI_REPORT` is set.
The most recent captures are in `scratch/smp2fm-shots/`.

## 255.6 Checks

`sample_to_fm` is a fixture-free CTest executable covering:

* target-profile capability/availability/rate matrix;
* analysis of a pitched three-partial tone (root key, harmonic ordering,
  attack, recommendation) and automatic pitch detection;
* DAC quantization, normalisation, loop preservation, seed-deterministic
  jitter, Sega CD and 32X destinations and target-profile refusals;
* full FM rebuild, candidate sorting, score ranges, real-renderer preview,
  deterministic reruns, algorithm masking, cancellation, manual patch
  re-evaluation and bank-row application;
* single-row PWM and RF5C164 VGM writes with header/data-block declarations.
* `driver_repository`, `driver_capabilities` and `gate_export_dialog` updated
  for the three writable VGM drivers and their VGM export tab/rows;

`bank_instrument_model` is a second fixture-free CTest executable covering:

* sparse program-map alignment, including the exact FM patch copied to the
  matching model program and cleared when a row becomes DAC;
* used-program and used-sample-row calculation from note events, including the
  implicit initial program and a ProgramChange after the last note;
* exact audition-bank contents for selected PCM and FM requests, plus a
  `GenesisRenderer` render proving both previews are non-silent.
* atomic mixed FM + DAC `applySampleToFmBatchToBank` application, including a
  refused out-of-range batch leaving the caller's bank unchanged;

The modal's UI diagnostic report (driver-thread fit, candidate selection,
operator field readback, both preview callbacks, DAC Sega CD / 32X rates) was
also read from the shipping dialog path using the alternate-harness switch.
The automatic trigger was exercised through `--driver-change genesis` on the
FF7 Prelude fixture with the dialog's auto-accept capture seam: the modal ran,
fitted in the worker, was accepted, the shell reloaded playback, and the app
exited cleanly.  The same path on an FF6 SPC (`102 The Mines of Narshe.spc`)
decoded the snapshot's BRR rows, fitted all eight algorithms and accepted
(88.2% best match in the capture run).  The FF6 preload reported source model
`sfx1` beside the separate FF7 target model `Sine Wave Mid`; after acceptance
the Instruments tab showed algorithm 2 / OP1 MUL 4 / TL 46, exactly the preview
voice (preview peaks 13,775 for source and 12,414 for FM on the capture run).
The Samples tab marked the seven rows the song plays (`usedRows=7
usedMarked=7`).  FF7 Prelude and row 0 versus row 8 source previews produced
different PCM hashes, frame counts, root keys and non-zero peaks.  `loc_catalog`,
`bank_instrument_model`, `sample_to_fm`, and both
`--ui-strings --locale en|ja` reports pass (497/497 strings resolved).
The headless `--export-psf` path on Green Hill's `.vgz` session wrote and
header-validated the VGM described above.  After auto-accepting the FM
conversion on FF7's Prelude, the same export path wrote a 306,257-byte VGM 1.71
with 2,821 FM notes from the converted session bank.

The search/DAC/batch UI was exercised on FF7's Prelude with the search text
`Sample 2` and DAC checks on bank rows 8 and 21: the source list showed 11 of
99 rows, and Auto Convert All reported `converted=96 fm=94 dac=2 skipped=3`.
The progress capture while that batch was running showed
`Auto 8/99: Sample 8 - Refining operator ratios and envelopes 7%` inside the
bar, with no separate progress label; the workbench screenshot is
`scratch/smp2fm-shots/samples-to-fm.png`.

Open follow-ups:

1. time-varying attack macros and hybrid FM+DAC layers (see the design notes
   in the conversation; not yet in this engine);
2. macro-instrument abstraction for future chip targets;
3. full PWM mixer/looper and mid-note VGM automation;
4. undo for a committed sample-to-FM bank replacement;
5. auto-trigger and source decoding for native-only N64/GameCube sample sets
   (SPC BRR and PS1 image/`SourcePcm` banks are covered).
