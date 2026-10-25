# 138 — Impulse Tracker (.it): the input/output driver

Status: in flight (2026-10-24). This is the index for the workstream; the four codec files have their own
documents: [139](139-it-container.md) (container reader), [140](140-it-import.md) (import mapping),
[141](141-it-export.md) (output writer), [142](142-it-bank.md) (samples/instruments → PSX bank + list model).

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

### 4.6 The Velocity tab — the model's Materia extension, switched on for IT

The per-note velocity table already exists (`edit::NoteVelocities`, `EffectKind::Velocity`) and was
deliberately left unused: "this front end has no velocity extension" (`ui/effect_lanes_view.cpp`), and the
shell passed nullptr. IT is the first source that fills it: the volume column's Set Volume (0..64) at a
note row maps to the note's velocity (→1..127, 127 when absent), and the result travels in
`driver::ImportedSong::velocities`. The shell then (a) keeps the table in its document state and undo
snapshots, (b) passes it to `effectLanes`/`effectRack` so a **Velocity tab** appears, (c) applies it at
render time, and (d) edits it by dragging in that lane. The user's ruling is that this is IT-only for now;
imported MIDI velocity comes later after the semantics are refined.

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

Both paths act on a playback-only copy: nothing about velocity is exportable. 127 = unity is never
stamped, so an untouched note sounds bit-identically to a build without this path.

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

Known-in-flight at the time of writing (fixed before the round closes): the writer's remaining turittl −77
note class and GFF re-emission (docs/141), and the shell-side UI wiring (blocked on another agent's
`ui/shell.{h,cpp}` claim; docs/138 §9 is the plan and the view/playback halves are committed).

### 7.2 The bar for this round

1. the four IT test targets build warning-free (`/W4 /permissive-`) and pass, including their
   fixture-free spec cases;
2. the container reader accepts every readable module in the corpus (diagnosing rather than crashing), with
   the census recorded in docs/139;
3. the importer's corpus section imports a representative set with sane track/note/effect counts
   (docs/140);
4. write → read → import round trips preserve the semantic counts on real modules (docs/141);
5. the `it` input/output drivers are registered and resolvable through the plugin contract, and
   `outputTargetForSource("it")` answers `it` (never `ff7`);
6. the full `ctest` suite is green, `--ui-strings` resolves in both locales, and the app's own selftests
   still exit 0;
7. one packaged build (`tools/package_dist.ps1 -BuildDir build-ui`) so the user's binary carries it.

There is no Impulse Tracker emulator/MCP tester on this machine and the user has accepted that limitation
for this round. The reference-render onset comparison in row 5 is what replaces listening; a reference WAV
is usable only when it is not older than the module it renders (`turittl.it`'s 2018 `.wav` predates its
final save by two hours and has a 5.4 s lead-in the module does not contain — a **stale oracle**, not an
import defect).

## 8. Open items

Tracked in the four sub-documents; the cross-cutting ones are:

* **Audio reference.** The user has `.mp3`/`.wav` renders beside many modules in `I:\music work`; a future
  round could compare onset timing against those to pin the envelope/LFO bake against a tracker render.
* **Effect-column completeness.** IT's `Z` filter/resonance and NNA/DCT/DCA have no canonical-model
  equivalent; the importer names them as dropped rather than inventing behaviour (docs/140 §5).
* **IT 2.00-era instruments.** The pre-2.04 "old format" instrument header is decoded defensively; the
  corpus census in docs/139 records how many of the user's files use it.
* **Velocity semantics refinement** with imported MIDI (the user: "we'll support velocity in imported MIDI
  later but we need to refine it").
* **Cross-target timing.** An IT document's model is at `ppqn = 24` (its native grid). Exporting it to a
  PlayStation target that assumes the AKAO 48-ppqn grid is a conversion the bake layer has not been taught
  yet; until it is, an IT session's default target is its own writer (the same-id rule) and a manual target
  change should report the timing conversion rather than silently doubling the tempo. Named here so the
  next round does not read a silent conversion as support.

## 9. The UI plan (§9 is the Lead's own checklist; the codec files above are independent of it)

The core part of this workstream is headless (container/import/export + the four test targets). The two
user-facing surfaces are the **`.it` open path** and the **Velocity tab**, and both land in `ui/` after the
core adapters are registered. The exact insertion points, from reading the current shell:

### 9.1 Opening a module (shell + dialog)

1. `MainWindow::openSong` (`ui/shell.cpp` ~18662): it already dispatches by extension before the PSF chain
   (the `.spc` branch at ~18672). Add a sibling branch for `".it"` that calls a new
   `bool MainWindow::openItModule(std::vector<std::uint8_t>& bytes, QString* error, const QString& label)`.
2. `openItModule` — model it on `openNinSpcSpc` (~14697): read the bytes, then go through the DRIVER
   REGISTRY rather than a direct codec call (`driver::detectInputDriver` with
   `InputKind::ModuleFile`), so the plugin contract is what the app uses and a third-party module driver
   would work too. From the `ImportedSong`:
   * `seq_ = std::move(song.sequence)`, `bank = std::make_shared<const AkaoBank>(std::move(song.bank))`,
   * `driverId_ = song.sourceDriverId` ("it"), `applyOutputTarget(outputTargetForLoadedSong("it"))` → it,
   * `velocities_ = std::make_shared<edit::NoteVelocities>(std::move(song.velocities))`` (see 9.2),
   * `importedInstrumentModel_ = std::move(song.instrumentModel)` (see 9.3),
   * `playback_.load(seq_, flattened_, 0, 0, &error, bank, song.bankLabel)` (flattened_ may stay empty: an
     IT document has no host PSF image),
   * `undo_.reset(seq_, *velocities_)`, `songDisplayTitle_ = song.songName`, `songPath_`, `setLoadedDocument`,
     `refreshFromModel()`; the source format text (`song.versionText`, e.g. "IT 2.15") goes to the Song Info
     provenance row where the AKAO version badge is.
3. The Open modal's filter (`ui/shell.cpp` ~5577-5680 comment list + the dialog filter near ~5650) gains
   `*.it` with the catalogued description, and any drag-and-drop extension list gains the same. The shell
   claims `.it` by CONTENT (`looksLikeItFile`), not by suffix, in `openSong`.

### 9.2 The Velocity tab (the user's requirement 7)

The model side already exists and is tested (`edit::NoteVelocities`, `edit::effectLanes`,
`edit::effectRack`, `edit::expandVelocityForPlayback`; `tests/volume_lane.cpp`). The plumbing:

1. **Shell state.** Two members: `std::shared_ptr<akseq::edit::NoteVelocities> velocities_;` (null for
   every non-IT document) and `std::shared_ptr<const akseq::config::InstrumentModel>
   importedInstrumentModel_;`. `undo_` already accepts/returns the table (`UndoStack::reset/commit` third
   argument, `undo_.velocities()`), so every one of the shell's `undo_` calls passes `*velocities_` and a
   non-IT open resets `velocities_` to null. `isSongUnsaved` stays correct because edits commit through
   the same stack.
2. **Playback.** `Playback::setNoteVelocities(shared_ptr<const NoteVelocities>)` (ALREADY IMPLEMENTED in
   `ui/playback.{h,cpp}` by this round, commit `5381a4b`) stores the table. `Playback::load` then splits by
   the OUTPUT target exactly as §4.6 describes: ffx/it get the Player's per-note velocity LANE
   (`PlayerOptions::noteVelocityLane` + `stampNoteVelocityForLane` onto the playback copy's Note events,
   127/unity left unstamped) and every other target gets `edit::expandVelocityForPlayback`'s merge into the
   note's Volume/Expression level. Either way it happens in the one funnel the shell's ~40 `load` call sites
   already go through, and a null/empty table leaves the existing byte-identical paths untouched. The shell
   calls the setter whenever the table changes (open, velocity edit) — assigning the same shared_ptr is
   enough because `load` reads it fresh each time.
3. **Lanes.** `EffectLanesView::setNoteVelocities(const NoteVelocities*)` (ALREADY IMPLEMENTED in
   `ui/effect_lanes_view.{h,cpp}`) is called from `refreshFromModel` next to `lanes_->setSequence(...)`
   (~21127), and `EffectRackView` needs the same setter: its `LaneCanvas::rebuildLanes` calls
   `effectLanes`/`effectRack` with `nullptr` today (~1228/1241) and must pass the table through, so the
   Velocity lane/row exists on the page and in Main's summary exactly where the model says it does.
4. **The tab strip.** `MainWindow` builds the rack's tab list (~21350-21370: `rack_->setTabs({})` /
   `rack_->setTabs(kinds)` over `effectRack` rows). Add `EffectKind::Velocity` to that list only when the
   selected track has any non-default velocity (`velocities_->hasAny(track)`), in the model's stable
   order — a Velocity tab that is present on a song with no velocities would be the "empty lane means off"
   lie `edit/effect_lanes.h` warns about.
5. **Editing.** The Velocity page is per-note, not a breakpoint curve: dragging a bar sets the note's own
   value (`NoteVelocities::set(track, noteEventOffset, value)`). Add a signal from the rack's lane canvas
   (`velocityEditRequested(track, noteOffset, velocity)`), have the shell write the table, commit the undo
   entry and reload the Player; the lane's bars are the note events at their own ticks, so the bar a user
   drags and the note whose velocity changes are the same object. Right-click → "Reset to 127" removes the
   entry (`set(..., kDefault)` deletes it, which is the model's documented "untouched" state).
6. **Not in this round:** MIDI export's velocity column (~5468 still passes no table; the user's
   "we'll support velocity in imported MIDI later" is the follow-up) and persistence (there is no project
   file format yet).

### 9.3 Samples and Instruments lists

The panel's `instrumentModelFromSourceInstruments` path (~19962) is for the FF8/FF9 `SourceInstrumentSet`.
For IT the importer returns a ready `config::InstrumentModel` (docs/142), so `applyInstrumentPanelContext`
(~19950) uses `instruments_->setSourceModel(*importedInstrumentModel_)` when the member is set and falls
back to the existing bank-derived model otherwise. That is the whole change: the panel already renders
regions, names and the keyboard map, and the bank already carries all IT samples so the sample column and
the sample view work with no new code.

### 9.4 Exporting a module

`exportPsfWithOutputDriver` (~6195) is the funnel for every non-ff7 target. Before its driver-base hunt
(which would wrongly ask the user for a PSF base), add the `OutputForm::ModuleFile` branch: fill
`OutputRequest` (sequence, `playback_.sharedBank().get()`, plus the new `velocities` and `instrumentModel`
fields), call `encode()`, write `result.bytes` to the chosen path verbatim (the shell's existing SPC
pass-through write is the precedent), and suggest `.it` in the interactive picker. `driver::writePsf`
already refuses a ModuleFile by name, so a missed branch cannot wrap module bytes in a PSF header.

### 9.5 Verification of the UI part

* open each of the user's IT remixes (`ff5p_atma.it`, `ff6_troian.it`, `ff7_boss_redone.it`,
  `smw_airship.it`, `CTTHEME.IT`, …) and check: Song Info says IMPULSE TRACKER IT2; the Samples list
  holds the module's samples with their names; the Instruments list holds its instruments with key maps;
  the arrangement shows ≤64 tracks with notes; the Velocity tab appears and its bars are the volume
  column's values; playback is dry (no reverb);
* edit one velocity bar, confirm the undo entry and that the note's level changes on reload;
* export the open module to `.it`, reopen it, and compare the track/note/sample/instrument counts;
* screenshot the two panes (`--screenshot <path> --exit-after <ms>`) and LOOK at them (AGENTS §6).

