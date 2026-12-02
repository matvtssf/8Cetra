# 138 — Impulse Tracker (.it): the input/output driver

Status: **landed 2026-10-24** (commits `786a1f8`, `c309be4`, `122e1f1`, `6d2ab4e`, `a72b249`). This is the
index for the workstream; the four codec files have their own documents: [139](139-it-container.md) (container
reader), [140](140-it-import.md) (import mapping), [141](141-it-export.md) (output writer),
[142](142-it-bank.md) (samples/instruments → canonical bank + list model).

---

## 1. The user's request, verbatim

> Okay we need to start supporting impulse tracker files. This is gonna be a tough one.
> https://github.com/herrnst/impulsetracker The official 1990s source code for impulse tracker.
> This is going to be interesting. So.. we have to figure out how we're going to do this.
>
> 1. It will be an input / output driver.
> 2. It supports 64 tracks. I believe we support that now.
> 3. 1 note per channel/track
> 4. We need to translate and support all vibrato / tremolo LFOs / speeds / depths
> 5. All volume/pitch envelopes should be baked into the sequence if possible
> 6. all samples should be imported into the sample list, all instruments that use those samples and mapped
>    should be shown in the instrument list
> 7. We don't currently support note Velocity tabs. We should start supporting that but only use it for
>    Impulse Tracker for now (we'll support velocity in imported MIDI later but we need to refine it)
> 8. No reverb is used in Impulse Tracker.

And the follow-up that makes verification concrete:

> There are plenty of Final Fantasy style remixes in I:\music work\spc and I:\music work\sources such to test.
> We don't have an impulse tracker MCP tester app so it's fine we'll just do what we can for now.

That last sentence sets the verification bar for this round: **the user's own 469-module corpus is the
oracle**, plus independent implementations as cross-checks. There is no IT player in this repository to
compare against sample-by-sample, so nothing in this workstream may claim audio-parity that was not
measured; what IS measured is container fidelity, import census, and write→read→import round trips.

## 2. What Impulse Tracker is, for this project's purposes

A PC tracker by Jeffrey Lim (1995–1999), the last and most capable of the DOS-era trackers. Its file is a
module, not a console program: **orders** name **patterns**; a pattern is rows × channels; a cell has a
note, an instrument, a volume-column command and an effect-column command; **instruments** carry a
120-key map to **samples** plus three multi-point envelopes (volume, panning, pitch) and autovibrato;
samples are 8/16-bit mono/stereo PCM with forward/ping-pong loops and two compression schemes (2.14 and
2.15). The mixer is software: 64 channels, 32/64 voice mixing in the original, no fixed sample RAM.

That is the whole reason this is a different kind of driver from every console source in this build:

| | console source (FF/SNES/DS/…) | Impulse Tracker |
|---|---|---|
| where the music lives | a program image for fixed hardware | a data file for a software mixer |
| channels | the hardware's voice count | 64, always |
| envelope | the driver's own per-note ADSR fields | arbitrary multi-point envelopes, baked per note |
| LFOs | a few fixed driver laws | per-instrument autovibrato + per-cell effect columns |
| velocity | absent (AKAO hard-codes 127) | the volume column's Set Volume is the per-note level |

## 3. Architecture

Four codec files, one family, the Nintendo-DS split (`codec/nds/`: `nds_seq` → `nds_bank` → `nds_import`):

```
                        core/include/akseq/codec/it/it_module.h
                        ┌───────────────────────────────────────────────┐
 .it bytes ───────────► │ it_module.cpp : readItFile / looksLikeItFile  │  container only:
                        │   header, orders, patterns, instruments,      │  no canonical model
                        │   samples with decoded PCM                    │
                        └──────────────┬────────────────────────────────┘
                                       │ codec::it::Module
                   ┌───────────────────┴────────────────────┐
                   ▼                                        ▼
   it_bank.cpp : buildItBank                  it_write.cpp : writeItFile
   samples → PSX ADPCM, instrumentModel       canonical model → Module → .it bytes
                   │                                        ▲
                   ▼                                        │
   it_import.cpp : importIt(Module) ──► Sequence + AkaoBank + InstrumentModel + NoteVelocities
                   │
                   ▼
   driver::ItInputDriver / driver::ItOutputDriver (core/src/driver/builtin_*.cpp)
```

Why the split matters here rather than being ceremony:

* the **container** can be tested against ITTECH.TXT and the local independent implementers without a
  player, a bank or a target model;
* the **bank** can be tested from synthesized `Module` values (sine PCM, known loops) without a parser;
* the **importer** is the only file that knows the canonical model, so when a target-vocabulary decision
  changes there is one place to change;
* the **writer** produces `Module` values and serializes them, so write tests can assert on a data
  structure rather than on byte offsets.

The two driver adapters are thin, by the plugin contract (`core/include/akseq/driver/driver.h`,
`docs/83`, `docs/84`): a driver is a pure function of its bytes plus options, `id()` is stable and
persisted, capabilities are published rather than sniffed.

## 4. Decisions (and the reasons)

### 4.1 64 tracks — an existing model capability, now used

`codec::akao::kMaxModelTracks` is already 64 (it was raised for the PS2/FFX family, `akao_seq.h`), so the
model can carry IT's 64 channels without widening anything. The driver row states 64 hardware channels
and 64 tracks; playback uses the Player's dynamic allocator (`ChannelAllocation::LowestPriority`) because
64 written tracks sound over the emulated SPU's 24 voices, exactly as the PS2 rows do over 48.

### 4.2 1 note per channel/track — inherent, and checked

IT patterns carry at most one note per channel per row; the model's one-note-per-track-per-tick rule is
therefore satisfied by construction. The importer asserts it (two notes on one channel at one tick is a
malformed pattern, and is diagnosed rather than silently keeping the last).

### 4.3 "All vibrato / tremolo LFOs / speeds / depths"

The model's LFO vocabulary (`0xB4/0xB5/0xB6` vibrato, `0xB8/0xB9/0xBDE` tremolo, `0xBC/0xBD/0xBE` pan LFO)
is not a superset of IT's: the tracker's LFOs have their own speed/depth units, a per-instrument sweep,
four waveforms (sine, ramp-down, square, random) selectable per cell, and per-effect depth overrides. So
the importer does both, per site:

* **arm** the canonical LFO event when the shape/rate/depth convert exactly (the common sine case);
* **bake** the LFO into per-tick events when it cannot be expressed — pitch modulation as `0xA4` pitch
  slides, tremolo as `0xA3`/`0xA8` volume events, panbrello as `0xAA`/`0xAB` pan events — so the sound is
  right even where the vocabulary is not;
* **count** every class and report the split, so "supported" is a number rather than an adjective.

### 4.4 "Envelopes baked into the sequence"

A PSX voice's ADSR register cannot express a 25-point arbitrary envelope, so the volume/pitch/panning
envelopes are evaluated per tick at import time and written as `0xA3` Volume, `0xA8` Expression, `0xAA`
Pan and `0xA4` pitch-slide events on the track (sustain/loop semantics and the carry flag applied). The
bank's articulation ADSR is derived from the envelope's first segments so the voice envelope does not
fight the baked curve. Cross-check for the future: `edit::effectLanes` reads those same events, so the
baked automation shows up as the Volume/Pan/PitchMod lanes.

### 4.5 Samples and instruments in their lists

Every module sample becomes a bank articulation (transcoded to PSX ADPCM so the existing Player can sound
it) AND a `config::Sample`; every module instrument becomes a `config::Instrument` whose `regions` are its
120-key map resolved to bank programs (names included). That is what the Samples and Instruments tabs read
— the user's "all samples … sample list, all instruments that use those samples … instrument list".
Full details in docs/142.

### 4.6 The Velocity tab — the editor's per-note velocity extension, switched on for IT

The per-note velocity table already exists (`edit::NoteVelocities`, `EffectKind::Velocity`) and was
deliberately left unused: "this front end has no velocity extension" (`ui/effect_lanes_view.cpp`), and the
shell passed nullptr. IT is the first source that fills it: the volume column's Set Volume (0..64) at a
note row maps to the note's velocity (→1..127, 127 when absent), and the result travels in
`driver::ImportedSong::velocities`. The shell then (a) keeps the table in its document state and undo
snapshots, (b) passes it to `effectLanes`/`effectRack` so a **Velocity tab** appears, (c) applies it at
render time, and (d) edits it by dragging in that lane. The user's ruling is that this is IT-only for now;
imported MIDI velocity comes later after the semantics are refined.

The tab was labelled **`Velocity (Materia)`** until 2026-11-11, after the application's old name. The owner
removed the suffix: *"it's just confusing. If I have to ask what it is then a general user would have more of
an issue with it"* — the extension is the editor's, and the tab says only what the user edits.

**How the velocity reaches the audio (the user's directive of 2026-10-24, quoted by the driver round:
"Velocity should be limited to the Impulse Tracker and the FF10 output drivers (all other drivers will
merge it into the volume/expression levels)").** There are two render paths in `Playback::load`, split by
the OUTPUT target:

* **ffx / it target — the velocity LANE.** `PlayerOptions::noteVelocityLane` keeps the note's
  `f(velocity)/f(127)` factor as its own per-voice gain, re-applied by every later Volume/Pan write, so a
  baked envelope fade does not erase the note's velocity. The Player reads the factor from a NoteOn cue
  built from `Event::operand` when `operandBytes > 0` (the FFX decoder's convention), so the playback copy
  stamps each note's table value there (`stampNoteVelocityForLane`, in `ui/playback.cpp`). The DOCUMENT is
  untouched — the model never gains bytes a format did not have, which is the whole reason the velocity is
  a side table.
* **every other target — the MERGE.** `edit::expandVelocityForPlayback` folds the factor into the note's
  Volume/Expression level on the render copy, exactly the directive's "merge it into the
  volume/expression levels" half.

Both paths act on a playback-only copy, so the DOCUMENT never gains a velocity byte. The side table is also
never written as a format field — but an EXPORT does carry the result: the writer receives the model prepared
for the writer that will actually run (`MainWindow::exportSequenceForOutputTarget`, 2026-11-11): `it` takes the
table, `ffx` the lane-stamped copy, and every AKAO-shaped writer the MERGED Volume/Expression levels — the
"summed to the volume when converted to an AKAO driver" half of the directive. (The earlier sentence here,
"nothing about velocity is exportable", was true only of the table's own representation and is superseded.)
127 = unity is never stamped, so an untouched note sounds bit-identically to a build without this path.

### 4.7 No reverb

IT has no reverb unit. The imported `Sequence` sets `reverbType = 0`, emits no `0xC2` reverb-send events
and carries no `SnesEchoState`; the export writes no reverb controls. (The model's song-level effect tab
therefore reads OFF for an IT song rather than showing a leftover preset.)

### 4.8 Timing: IT's native 24 ticks per beat

IT's tick is `2.5/BPM` seconds and a beat is `60/BPM` seconds — **24 ticks per beat**, exactly. The import
sets `sequence.ppqn = 24` and one model tick = one IT tick, so the model's BPM equals the tracker's BPM
(the Player's tempo law then reproduces IT's tick wall-clock exactly) and no resampling of event times is
needed. The export inverts the same law: `IT_tempo = 2.5 · ppqn · modelBpm / 60` (docs/140 §2, docs/141
§2). Every other importer in this build uses ppqn 48; 24 is not a deviation from a law, it is the source's
own grid, stated once in the importer and once in the writer.

### 4.9 The output direction

The user asked for an output driver, and the same-id target rule (`config::kSourceOutputTargets`,
`driver::outputTargetForSource`) makes an IT session target `it`. The writer builds a `Module` from the
canonical sequence + bank and serializes it (uncompressed samples, S3M-style pattern cell packing, tempo/
speed derived from the model, loops via a `Bxx` jump). Fidelity is documented honestly in docs/141: the
model is FF7-shaped, so an IT→IT round trip preserves notes/orders/loops/tempo and samples/loops to the
documented tolerance, while an arbitrary PlayStation song exported to `.it` is a conversion, not a
reconstruction.

### 4.10 `GFF` is a note slur — the user's 2026-10-24 rule

The user's follow-up, verbatim:

> put a detector in there that if a note uses the GFF (ie: full speed "G" command) then that should be a
> note slur

`Gxx` is IT's tone portamento: it glides the sounding voice to the note column's pitch without re-attacking
it. `GFF` is that command at full speed, which in practice means "arrive immediately, do not re-attack" —
a **slur**, and the user's remix corpus uses it as exactly that marker. Measured with the independent pyIT
reader over the FF remixes:

| file | `G` cells | `GFF` (param FF) | GFF with a note | GFF effect-only |
|---|---|---|---|---|
| `ff7_boss_redone.it` | 719 | 719 | 719 | 0 |
| `ff5p_atma.it` | 512 | 500 | 500 | 0 |
| `ff6_troian.it` | 33 | 33 | 33 | 0 |
| `turittl.it` | 237 | 9 | 9 | 0 |

So the detector is precise: **a note cell whose effect is `G` with param `0xFF`** (never effect-only).
The import represents it with the canonical model's slur pair: `0xCC SlurOn` immediately before the note
(the Player retunes the sounding voice instead of keying it on) and `0xCD SlurOff` at the end of that
note's span; the note is NOT also approximated as a `0xA4` glide, and it does not emit a program change
(IT's tone portamento keeps the sounding sample). Non-`FF` `G` params keep the existing tone-portamento
approximation. The class is counted (`stats.slurNotes`) and named in docs/140 §5; the writer re-emits a
`GFF` cell for a model `0xCC`/`0xCD` pair when it can (docs/141), so an IT→IT round trip preserves the
marker.

## 5. Where the code lives

| path | what |
|---|---|
| `core/include/akseq/codec/it/it_module.h`, `core/src/codec/it/it_module.cpp` | container reader (docs/139) |
| `core/include/akseq/codec/it/it_bank.h`, `core/src/codec/it/it_bank.cpp` | samples/instruments → bank + list model (docs/142) |
| `core/include/akseq/codec/it/it_import.h`, `core/src/codec/it/it_import.cpp` | module → canonical model (docs/140) |
| `core/include/akseq/codec/it/it_write.h`, `core/src/codec/it/it_write.cpp` | canonical model → module (docs/141) |
| `core/src/driver/builtin_inputs.cpp`, `builtin_outputs.cpp` | the `it` input/output driver adapters |
| `core/include/akseq/config/driver.h` | `AkaoVersion::ImpulseTracker`, the `it` row, the `{"it","it"}` target |
| `core/include/akseq/driver/driver.h` | `InputKind::ModuleFile`, `OutputForm::ModuleFile`, `ImportedSong`'s `instrumentModel`/`velocities`/`versionText`/`songName` |
| `tests/it_module.cpp`, `tests/it_bank.cpp`, `tests/it_import.cpp`, `tests/it_write.cpp` | the four test targets |
| `tools/ittool.cpp` | headless container/import/export report over a corpus file |
| `ui/` (shell + effect rack) | the Velocity tab and the `.it` open path |

## 6. The corpus and the reference implementations

* **Corpus** (read-only, never committed): `I:\music work` — 469 `.it` files at depth ≤ 2, including the
  user's Final Fantasy remixes (`ff5p_atma.it`, `ff6_troian.it`, `ff7_boss_redone.it`, `ff7_judgement.it`,
  `CTTHEME.IT`, `ff3end-a.it`, `ff4dead.it`, …), OpenMPT autosaves, IT 2.00-era files and sample-mode
  modules; plus `.its` sample files, `.mptm` OpenMPT modules and one `.s3m`.
* **Reference readers** (read, never copied): ITTECH.TXT (format authority), the user's link
  `https://github.com/herrnst/impulsetracker` (the 1990s source — the authority for per-tick effect
  semantics), `I:\music work\spc\it2amk\pyIT.py` + `pyitcompress.py` (an independent Python reader/writer
  and the compression reference), and the OpenMPT/Schism/Furnace binaries under
  `I:\music work\Trackers`.

Fixtures are never committed (dossier D9): every corpus section in the four test targets exits 3 (CTest
SKIP) when the drive is absent, and the synthetic spec-derived cases always run.

## 7. Verification record

### 7.1 Measured so far (2026-10-24, in the order the work landed)

Every figure below is a command output from this tree, not a claim. "Corpus" is `I:\music work` (the
user's drive, read-only, never committed).

| # | What | Command | Result |
|---|---|---|---|
| 1 | container reader, spec suite | `pwsh -File tools\devbuild.ps1 -Target it_module -Test "^it_module$"` | build exit 0, zero warnings, 1/1 passed, **326 checks / 0 failed**; 150-file corpus sweep 150/150 parsed, 0 structural failures (docs/139 §8) |
| 2 | whole corpus, parse + import | `build-ui\tools\ittool.exe --corpus "I:\music work"` (and the test target's `AKSEQ_FULL_CORPUS=1` walk) | **469 files: 469 parsed, 0 failed, 469 imported, 0 import failures**; 34 files with parser diagnostics; max source channels 62, max model tracks 34; **720,105 notes + 310,805 ties**; 56,493 `0xA1` program changes; baked 3,926,576 `0xA3`, 474,143 `0xAA`, 705,490 `0xD8`, 16,548 `0xA4`; 426,702 volume-column Set Volume sites; 429,785 volume-envelope notes; LFO sites vibrato 267,110 / tremolo 456 / panbrello 0 / autovibrato 0 (all baked, armed 0); 235 loops; largest track 13,818 events (< 200k cap); 83,457,354 PCM frames. Only **3 files produce 0 tracks after the fallbacks** and each carries a named reason (`BM.IT` declares no samples; `k1200_str.it` has no note resolving through its broken instrument map; `ff7opp.it.AutoSave…` has every note channel muted by the module) — docs/140 §11.4. |
| 3 | driver registration + target policy | `pwsh -File tools\devbuild.ps1 -Target plugin_registry -Test "^plugin_registry$"` | green (126 checks): `it` input/output discoverable, `InputKind::ModuleFile`, `outputTargetForSource("it") == it` (never ff7), fixture-free minimal module written by `writeItFile` is detected by the registry, a PSF-kind span is NOT claimed by the `it` driver, and a minimal canonical song encoded by the registered `it` output driver is parsed and re-read by the registered `it` input driver (the input→output→input driver loop) |
| 4 | audio, real module | `ittool.exe --render "I:\music work\ff6_troian.it" …` | 8 tracks, 58.885 s rendered, peak 17016/32767, RMS 2548, 99.3 % non-silent — the bank, program selection and envelope bake make sound. The pattern-test modules now import and render too: `hihat.it` 1 track/1 note (a sample audition, matching its reference WAV), `hsnare.it` 4/4, `fflbbass.it` 1/2, `HISS.IT` 1/7 (docs/140 §11.4). |
| 5 | **timing vs the user's own reference renders** (the strongest evidence this round) | `python tools\it_onset_compare.py "<reference.wav>" <our render> --seconds 45…55` | **FOUR independent PASSes** (window compared / onsets in the reference / matched within 40 ms / median error / global lag): `ff6_troian` 55 s, 995, **945 = 95.0 %**, 15 ms, **+0.0 ms**; `smw_airship_2` 60 s, 1084, **1048 = 96.7 %**, 10 ms, **+0.0 ms**; `ff6ff4battleplanet` 45 s, 886, **855 = 96.5 %**, 10 ms, **+10 ms**; `ff7surr` 45 s, 839, **760 = 90.6 %**, 10 ms, **−15 ms**. Plus the pattern-test modules (docs/140 §11.4): `hsnare` 7/7 = 100 %, `fflbbass` 87.5 %. That is the 24-ppqn timing law, the order walk (`Axx` speed changes, `Bxx` jmp, loop pair) and note placement verified against six of the user's own tracker renders. |
| 5a | reference renders that are NOT usable as oracles (recorded so a later round does not read them as failures) | the same tool | `turittl` — the 2018 `.wav` predates the `.it`'s final save by two hours and has a 5.4 s lead-in the module does not contain (stale). `hihat` — the `.wav` is 45 s older than its module (stale); its valid sibling `hsnare` passes 100 %. `FF5P2` — content matches (97.5 % at zero lag on the first 45 s; a time-scale fit gives α≈1.03) but the reference is a 96 s **looped** render of a 67.7 s song, so a single-pass window comparison reports a −1.465 s lag; classified as a render-window mismatch, not an import defect. |
| 6 | writer, semantic round trip | `ittool.exe --roundtrip <module>` on ccchime/ff6_troian/smw_airship/turittl + the `it_write` corpus pass-through | every file re-parses and re-imports; velocity tables now **stable** (ff6_troian 312 → 312 after the velocity/volume split fix), and the loop-end duplicate note class is fixed. docs/141 records the remaining honest residual (a source instrument's transposing keyboard map cannot be fully inverted from the canonical model) and the cell-exact parsed-module pass-through (5 corpus modules). |
| 7 | GFF slur convention (the user's 2026-10-24 rule) | pyIT walk (stored cells) + the import's own census (played cells) | pyIT: `ff7_boss_redone` 719 GFF cells, `ff5p_atma` 500, `ff6_troian` 33, `turittl` 9 — **all on note cells, none effect-only**. Import (played orders): boss 759, atma 615, troian 36, turittl 8; the differences are order-list repeats/unplayed patterns, documented in docs/140 §15.3. **Corpus-wide: 26,551 slur notes**, each imported as a `0xCC SlurOn`/`0xCD SlurOff` pair (docs/140 §6, §15.3). |
| 8 | full suite | `pwsh -File tools\devbuild.ps1 -TestOnly -Test "."` | **163/163 built tests pass**; the only "failures" in the run were four `rd_*` targets that had not been compiled in this tree yet (`Not Run`, not test failures) — they are built in the final verification pass and the suite is re-run. The four IT targets are inside the green set (`it_module` 0.24 s, `it_bank` 72.4 s, `it_import` 4.0 s, `it_write` 0.43 s). |

Both in-flight items named at the top of this section are now in the tree: the writer's remaining turittl
-77 note class and GFF re-emission landed in commit 245f71f (docs/141), and the shell-side UI wiring is
implemented in `ui/shell.{h,cpp}` and `ui/export_dialog.cpp` this round. Section 9 is no longer a plan: it is
the record of what was built and verified end to end.

## 9. The UI part — implemented and verified end to end (2026-10-24)

The codec side (Sections 3-8, docs/139-142) is a pure function of the module bytes. This section is the
shell side: the paths a user actually takes to open, play, edit, inspect and export an `.it` module. It is
implemented in `ui/shell.{h,cpp}` and `ui/export_dialog.cpp`, with the locale keys in `locales/en.txt` and
`locales/ja.txt`; the view halves were committed earlier (`ui/effect_rack_view.*`, `ui/effect_lanes_view.*`,
`ui/playback.*`). The exact verification evidence is in 9.5.

### 9.1 Opening a module

`MainWindow::openSong` already dispatches by extension for `.spc`, `.nes`, `.sfc/.smc`, `.iso/.bin/.cue/.img`.
A `.it` branch joins that dispatch (no chain, no `_lib`, no host image): the bytes are read, and
`MainWindow::openItModule` hands them to the driver registry as `InputKind::ModuleFile` — the `it` input
driver claims the file with its own structural predicate and imports it through the plugin contract, so a
third-party module driver would take exactly the same path. The module then goes through the same session
boot every source shares: `applyOutputTarget(outputTargetForLoadedSong("it"))` (same-id rule: an IT session
targets the IT writer), the module's own PSX-ADPCM bank as a Player override, `setLoadedDocument(..., "it")`,
`undo_.reset(seq_, *velocities_)`, the one `refreshFromModel()`.

The Open modal's filter gains `*.it` in the augmented song-family list and gets its own family row whose
description is the driver catalogue's localized title (`driver.title.it`), so no new locale key is invented
for the filter and the row cannot drift from the driver's name. `.it` is listed in the same place the other
openable song families are, so "All Supported" harvests it automatically.

### 9.2 The Velocity tab (the user's requirement 7)

The model is a SIDE TABLE, not sequence bytes: AKAO has no velocity byte, so the document must not gain one.
Shell state is two members — `std::shared_ptr<edit::NoteVelocities> velocities_` and
`std::shared_ptr<const config::InstrumentModel> importedInstrumentModel_` — non-null only while an IT module
is open; `clearVelocityExtension()` runs in every other open path and in New Song, so a table can never
survive into an FF7/SNES/NES document (verified: a PSF document reports "this document carries no per-note
velocity table" and shows no Velocity tab).

* **Tab presence and drawing.** `refreshExpandedForViews` pushes the table into both lane views after the
  model (`setNoteVelocities`), because a lane is rebuilt from the model and pushing the table first would be
  erased. `refreshEffectRack` passes the table to `edit::effectRack`, whose Velocity row is in use exactly
  when `hasAny(track)`; the rack then builds the "Velocity" page, one bar per note, and its Main
  summary lists it like any other in-use tab.
* **Editing.** `EffectRackView::setVelocityEditHandler` is wired in `buildUi` to
  `MainWindow::commitVelocityEdit(track, noteEventOffset, velocity)`, which writes the table entry, then
  calls `applyModelChange("Velocity")` — the same funnel every event edit uses: snapshot the sequence AND
  the table into undo, rebuild the Player (which re-reads the table through `Playback::setNoteVelocities`),
  refresh every view. A drag therefore draws, undoes and sounds from one state.
* **Playback.** `Playback::load` splits by OUTPUT target per the user's 2026-10-24 directive: ffx/it keep
  velocity as the Player's own per-voice lane (`PlayerOptions::noteVelocityLane` +
  `stampNoteVelocityForLane` on the playback copy; 127/unity is not stamped); every other target merges it
  into Volume/Expression with `edit::expandVelocityForPlayback`. The table is never a format field and the
  model stays byte-clean; the merged result is what an AKAO-shaped export writer receives (§4.6, and
  `MainWindow::exportSequenceForOutputTarget`, 2026-11-11).
* **Undo/redo.** `undoEdit`/`redoEdit` restore the table together with the sequence (`undo_.velocities()`),
  so undoing a velocity edit brings back the value it replaced.
* **Not in this round:** MIDI export's velocity column (the shell still passes no table to it; the user's
  "we'll support velocity in imported MIDI later" is the follow-up) and persistence (there is no project
  file format yet). Velocity editing is enabled for IT only, per the user's ruling.

### 9.3 Samples and Instruments lists

The importer returns a ready `config::InstrumentModel` (docs/142). `applyInstrumentPanelContext` uses
`instruments_->setSourceModel(*importedInstrumentModel_)` when the member is set and the running driver is
`it`, and falls back to the existing bank-derived/source-instrument model otherwise. That is the whole
change: the panel already renders names, key-range regions, the keyboard map and the sample view, and the
bank already carries every module sample.

Measured on `ff6_troian.it`: `instruments=6 samples=6`, headings `INSTRUMENTS (6)` and `SAMPLES (6)`, output
driver `it`, and "mapping modal: not applicable (a it source has no instrument-translation step)".

### 9.4 Exporting a module

`exportPsfWithOutputDriver` is the funnel for every non-ff7 target. Before its driver-base hunt (which would
wrongly ask for a PSF base) it routes the `it` writer to `MainWindow::exportItModule`: fill `OutputRequest`
with the sequence, the export bank, the session hub, the velocity table and the instrument model, call `encode()`,
write `result.bytes` verbatim — a module is `OutputForm::ModuleFile`; its bytes ARE the file, the same
precedent as the SPC snapshot route — and report the writer's diagnostics through `psfExportDetail_`, the
channel the Export dialog already shows. *(CORRECTED 2026-12-01: `request.bank` now comes from
`hubMaterialBankForExport` — the hub score plus its native material, through `bakeHubMaterialToAkaoBank` — and
`playback_.sharedBank()` is only the fallback when the session has no hub material, with the reason named;
`request.hub` carries the central document itself, which the writer reads for an instrument's envelope where the
bank's register is a bake's TRANSPARENT pair — docs/229 §229.5; AGENTS.md §16.)* The interactive picker suggests
`<song>_edited.it` with the module filter. `driver::writePsf` refuses a ModuleFile by name, so a missed branch
cannot wrap module bytes in a PSF header.

### 9.5 Verification record (2026-10-24)

The shell-interaction checks below were run against a build of the exact patch (`akseq-qt.exe`), on the
user's own modules, with `--screenshot`/`--exit-after` (offscreen) as AGENTS section 6 requires. The
screenshots were looked at.

* **Open + layout.** `ff6_troian.it`: the window shows 8 tracks in the arrangement, each track's per-tick
  baked automation lanes (blue/pink/green/yellow/violet curves — the envelope and LFO bake of Section 5),
  a dense piano roll, loop on. Song Info reads `driver=it currentDriver=it tracks=8 notes=843 channels=8/64
  aramKiB=36/512 reverbType=0 lengthSeconds=58.88 bpm=159.00 title="FF6: Troian Beauty Unr"` — the module's
  own title, the IT driver in force, and reverb type 0 (the user's "No reverb is used in Impulse Tracker").
* **Samples/Instruments.** `instruments=6 samples=6` with both headings populated (9.3).
* **Velocity tab.** On the track that carries the volume column's values (track 8, 0-based 7; the importer
  reports 312 entries there) the rack shows tab `Velocity`, one lane, `values='313 notes velocity
  24..111'`. The shell's own check drives the handler a drag calls: entry 111 -> 32, one undo entry
  (0 -> 1), undo restores 111. Tracks with no velocity entries show no Velocity tab (the model's rule).
  A PSF document reports no table and no tab.
* **Export + reopen.** `--export-psf out.it` on the open module wrote 137,841 bytes, reporting `driver=it
  form=module`, `identity=1650 converted=0 approximated=0 dropped=13` (the dropped class is the four
  ADSR-mode/rate control events, docs/141). Re-importing that file: 8 tracks, 843 notes, 312 velocity
  entries on track 7, 6 instruments / 6 samples, 6 articulations — the same song, through the shell's own
  export path.
* **Non-IT regression.** The same checks on a PSF fixture: no velocity table, no Velocity tab, the
  instrument panel behaves as before, and the rest of the suite is unchanged.

### 9.6 What this section does NOT claim

* **Editing an IT-imported song's events is bounded by the model's byte addressing.** An IT track whose music
  sits inside the song loop carries the canonical `0xC8`/`0xCA` pair (`docs/140` §13), and the editor refuses
  edits that would reorder bytes on a branch/counted-loop-addressed stream — so note drag and rack node
  delete are refused on such a track (the rack's own delete check reports "not measured" for an IT document
  for exactly this reason). The Velocity tab is NOT affected: it edits a side table keyed by event offset,
  never the event stream. This is the same rule native FF7 songs with loop markers already live under, and
  is recorded here rather than discovered by a user.
* **The output target's timing conversion when the song is re-targeted by hand.** The IT session's default
  target is the IT writer (same-id rule); switching the output target to FF7/SNES is allowed but the 24-ppqn
  IT model and those writers' timing laws differ (docs/138 §8). No claim is made that a hand-switched export
  reproduces IT timings; the round's export is the IT writer.
