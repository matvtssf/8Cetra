# 153 — MIDI import 2.0: analyse, offer optimisations, use each driver's own effects

**Status: IN PROGRESS.** This document is the design and decision record for the MIDI import overhaul
approved by the user on 2026-11-03. It supersedes the target-aware section of [docs/143](143-midi-import.md)
where the two disagree; docs/143 remains the record of the previous round's parser hardening and target modes.

The user's request, verbatim:

> "expand the midi importing … have a modal that offers optimizations … someone may use gradual slides for
> volume, pitch, expression modulation, etc. So we would want to try to use the features of the drivers for
> each of these effects … detect modulation used in a track and then give the user the option to modify the
> delay for that modulation … set the delay to 0 so that the depth can be set by the midi controller … if a
> song uses a pitch slide that a parser could detect, would it choose the pitch slide effect of the driver
> instead of setting a pitch per tick to save memory (but give the user the option to select either) … for
> some drivers that allow repeating/loops of the channel itself, would we detect bars (not notes) of repeated
> sounds … Or utilizing the patches so that they match our instrument list … Or for import SF2 files and use
> them as sound libraries … I would need a robust list of other effects and how we could import them too"

Follow-up requests folded in:

* polyphonic MIDI: split notation onto tracks "in a logical manner", and handle overshooting the target's
  channel limit with consolidation / merge-down into tracks free at the time;
* the modal must calibrate pitch depth from the file's own NRPN/RPN settings (bend range, modulation depth
  range, fine tuning) instead of assuming GM defaults.

## 153.0 Decisions fixed by the user (2026-11-03)

1. **Order of work.** The MIDI import screen/overhaul happens **first**. The neutral internal model
   ([docs/120](120-universal-hub-project-and-batch-plan.md) Pillar A / H1 research spike) follows after this
   round; the `.8CT` project file comes after that.
2. **Project file content.** When the project file lands, a SoundFont's **full bank** is embedded in it
   (the [docs/120](120-universal-hub-project-and-batch-plan.md) D2 decision applied to SF2 libraries).
3. **Defaults that were left open** are taken as recommended: the target driver shown by the modal is the
   session's current playback target (changed through the existing driver dialog); SF2 v1 imports all presets
   with a budget report; native driver effects are the Recommended preset where supported; GM2 envelope
   mapping is off by default.

## 153.1 Where the code stands (measured 2026-11-03)

* The target-aware MIDI core exists (`core/src/midi/midi_import.cpp`, docs/143) but the product cannot reach
  it: `ui/io_dialogs.cpp` calls the compatibility shim `midi::importMidi` (`core/src/midi/midi_io.cpp`), which
  passes default `MidiImportOptions` — target id always empty, merged mode — and discards the conversion
  report, the per-note velocity table and the song name. No mapping or options modal follows an import.
* CC1 modulation and almost every controller beyond CC7/10/11/91/64/RPN0 are counted and dropped
  (docs/143 §8, `midi_import.cpp:729-731`).
* The canonical model already carries what most of the new work needs: `edit::EffectKind` covers the effect
  families; `edit::ModulationSpan`/`setModulation` model vibrato/tremolo delay/rate/shape/depth; counted loop
  events with `edit::loopRegions` (4-deep, 1..256 passes) are unrolled by `play::buildExpandedTimeline` and
  encoded by the ff7/ff8/ff9/ff6 writers; `Sequence::markers` exists; `NoteVelocities` is the velocity side
  table; `codec::akao::consolidateTracks` is the temporal packer with a drop ledger.
* There is no machine-readable target capability table. `OutputDriver` publishes only
  id/version/allocation/wantsDriverBase/canEncode; `config::MusicDriver` carries budgets and allocation but no
  effect data. [docs/77](77-driver-effect-matrix.md) is the human evidence table.
* Registered output targets: ff7, ff8, ff9, ff4, ff5, ff6, ct, rd, ffx, actraiser, actraiser2, smw, sd2, sd3,
  smrpg, it. NES (ff1/2/3) is input-only.
* Ceilings: model `kMaxModelTracks = 64`; format ceilings 24 (V1_0) and 32 (V3.x); voice budgets ff7 24,
  ff8/ff9 24 voices over a 32-track format, ffx 48, SNES/N-SPC/Suzuki 8, IT 64 file channels (24 in-app).
* SF2 exists only as an exporter; there is no reader. The exporter ignores `Instrument::regions` and
  `drumRecords`, writes one preset per drum piece despite its comment, mislabels generator 43 as
  `overridingRootKey` (43 = keyRange, 58 = overridingRootKey), and its drum inst/bag indices look
  inconsistent. The SF2 import round fixes these because its round-trip test uses the exporter as generator.

## 153.2 Architecture

**Two stages, one parse.** `midi::analyzeMidiFile(path, model, targetDriverId, MidiAnalysis&, error)` parses
and runs every detector without emitting; `midi::importMidiFile(path, model, options, out, error)` keeps its
current signature as a convenience wrapper, and a new overload consumes the already-parsed file plus
`MidiImportChoices`. Parsing lives in `core/src/midi/midi_smf.h` so both halves share it.

**Canonical first, capability-gated.** The converter emits model-native effects (B4/B5, A4, A9/AB, ADSR, C8/C9,
markers) whenever the model can express them, because playback and every writer already translate or bake
those. The target capability table gates only choices the target would silently destroy, and fills the
operand values from the target's own physical laws.

**The modal is additive.** Two presets: **Recommended** (native where supported) and **Match current
behaviour** (byte-identical to today's merged import for the same target). Every loss is named in the report
pane and in `MidiImportResult`.

### New core modules

| Module | Purpose |
|---|---|
| `core/include/akseq/config/target_effects.h`, `core/src/config/target_effects.cpp` | `MidiEffectFamily`, `EffectSupport` (Native / Translated / Baked / Dropped), per-target support rows, operand laws (LFO cents-per-unit, rate law, delay max, slide length/step, tuning grid, loop nesting/count), citations. This is the docs/120 H0 seed. |
| `core/src/midi/midi_smf.h` | the parsed SMF (`ParsedFile`, `RawEvent`, `TempoChange`, `parseSmf`), shared by analysis and conversion. |
| `core/src/midi/midi_analysis.cpp` | detectors and `MidiAnalysis`: per-channel facts, tempo/meter/marker maps, calibration state (RPN0/RPN5/RPN1/2, GM2 NRPN, sysex presence), level-stream statistics, bend gestures/slides, CC1 vibrato classification, sustain, aftertouch, repeated-bar candidates, loop markers, dropped-feature ledger. |
| `core/src/midi/midi_calibration.{h,cpp}` | source units (cents/Hz/ticks) and target operand derivation from the capability table. |
| `core/src/midi/midi_track_layout.{h,cpp}` | voice-leading polyphony splitter, per-target track/voice budget, consolidation via `consolidateTracks`, overflow policies and ledger. |
| `core/src/midi/midi_import.cpp` | emitters driven by analysis + choices (replaces the monolithic conversion). |
| `core/include/akseq/sf2/sf2_import.h`, `core/src/sf2/sf2_import.cpp` | SF2 reader → bank + `InstrumentModel` + report. |

New UI: `ui/midi_import_dialog.{h,cpp}` (the modal), an SF2 import section/entry, and the shell seams
(`dialogForCheck`, `uiStringsReport`, File menu).

## 153.3 Choices the importer offers

Per family, `MidiChoice = Native | Baked | Off` unless noted:

| Family | Native means | Baked means | Notes |
|---|---|---|---|
| Levels (CC7/CC11/pan/balance) | `0xA3`/`0xA8`/`0xAA` sets plus `0xA9`/`0xAB` fades from the run detector | stepped sets only, or single value sets | thresholds editable; fades >255 split |
| Pitch bend | `0xA4` instant gesture + `0xD8` residual | ignore tiny bends | <5 cents dropped as today |
| Pitch slide | one `0xA4` with the gesture's length (chained past 255) + residual | stepwise instant changes | ffx instant-only; IT drops A4 |
| Vibrato (CC1) | `0xB4` delay/rate/form + `0xB5` depth + `0xDD` depth slide; delay **detected / 0 / custom**; depth can follow CC1 | per-note depth steps (B5 at onsets) | the flagship case; rate from CC76 / detected oscillation / default; RPN5 scales depth |
| Depth slides | `0xDD/0xDE/0xDF` | depth steps | ff7/8/9 only |
| Tremolo | `0xB8/B9/BA` | volume zigzag / drop | needs CC92 or an LFO-shaped CC11 stream |
| Pan LFO | `0xBC/BD/BE` | pan steps | FF6 has no pan LFO |
| Sustain pedal | model `0xFB` event | note lengths | AKAO encoders bake by design |
| Legato/slur | `0xCC/0xCD` (or target equivalent) | leave note lengths | repeated same key is never a slur |
| ADSR (GM2 NRPN) | `AD/AE/AF/B1/B2` | ignore | off by default; log-time approximation reported |
| Tuning | `0xD8`/`0xC0` from RPN1/2 | ignore | channel tuning fans out to every track |
| Reverb | `C2`+`EA` depth from CC91 | default 10240 stamp / off | IT has no reverb by rule |
| Repeats | counted `0xC8`+`0xC9 count` fold (or whole-song `C8`/`CA`) | bake expanded | bar-exact only in v1; preview per candidate |
| Meter/markers | `0xFD` + `Sequence::markers`; loopStart/loopEnd/CC111/CC116-117 become the whole-song loop | report only | needed for the bar grid |
| Patches/library | instrument-list match (`instrumentForGm`) / SF2 library | raw programs / GM only | modal shows matched/unmatched counts |
| Track layout | voice-leading split, target budget | keep current per-channel allocation | polyphony preview, overflow policy, consolidation |

**No MIDI correspondence** (listed so the catalogue is honest): PMOD pairing, overlay/alternate voices, sample
offset, noise, driver echo/FIR parameters, FF6 `$FC` (must never be emitted), FF9 rate fades.

## 153.4 Pitch and modulation calibration

Source calibration, read per channel as a state timeline (mid-song changes honoured):

* RPN 0 pitch-bend range (already parsed; GM default 2 st);
* RPN 5 modulation depth range (new; GM default 50 cents) — converts CC1 to physical cents;
* RPN 1 fine tune / RPN 2 coarse tune (new), master tune/MTS sysex presence;
* GM2 NRPN 0x0108/0x0109/0x010A (vibrato rate/depth/delay), CC76/77/78 overrides;
* GM/GS/XG reset sysex resets the state instead of being ignored.

Conversion is two steps: source intent → physical units (cents p-p, Hz, ticks/seconds), then physical units →
target operands through the capability table's measured laws (PS1 AKAO B5 depth, rate code from Hz and form;
FF4 `$D8`/`$D7`; FF5 pitch multiplier; FF6 six-bit amplitude/frequency; FFX delay ticks and depth fade; IT
`Hxy/Uxy`). The modal shows "bend range 12 st (RPN 0)" / "modulation depth 200 c (RPN 5)" next to the GM
defaults, auto-fills the derived operands, and lets the user override; a requested value beyond the target's
maximum clamps with a named line.

## 153.5 Track layout and voice budget

Two ceilings stay distinct: the model's 64 tracks and the target's format track ceiling / voice count. The
splitter keeps one sounding note per track and minimises tracks by interval colouring (minimum = maximum
simultaneous notes), then chooses *which* free track by: same program/articulation first, voice-leading
(nearest previous pitch, penalise crossing), register role, hysteresis against mid-phrase hopping, drums as
dedicated lanes, and a unison rule (a duplicate may take a second lane; otherwise it is dropped and counted).
Span lengths include pedal holds, exactly as the current importer closes notes.

Over budget: **ff7 / SNES / N-SPC** (fixed one-voice-per-track) must consolidate or drop — the modal states
"31 voices needed, target holds 24" before Import; consolidation reuses `consolidateTracks` (temporal packing
into tracks free at the time, drop ledger). **ff8/ff9/ffx** (dynamic allocators) may keep notation tracks and
let the Player/writer pack them, with predicted steal counts shown. **IT** caps at 64. Nothing is truncated
silently.

## 153.6 Repeated bars and whole-song loops

Fold duplicate consecutive bar runs into counted `0xC8`/`0xC9` loops (passes 2..256, nesting ≤4), or bake
expanded. Bar grid comes from imported `0x58` meter (default 4/4) on the converted 48-PPQN model; per-track bar
signatures include controllers, program changes and the state vector at bar start/end; no fold across a
tempo/meter change, pickup or track end; all-rest spans rejected; exact match only in v1. Whole-song loops
prefer file markers (`loopStart`/`loopEnd` text/marker, RPG Maker CC111, EMIDI CC116/117) and otherwise a
structural periodic suffix, and are expressed as `0xC8`..`0xCA` on every track inside plus
`Sequence::markers`. Central test: `buildExpandedTimeline(folded)` equals the baked model.

## 153.7 SF2 as a sound library

`sf2::importSf2` parses RIFF/sfbk (INFO, sdta smpl/sm24, phdr/pbag/pmod/pgen/inst/ibag/imod/igen/shdr, global
zones), decodes 16-bit PCM, resamples and encodes into the project's canonical bank (its sample encoding is PSX
ADPCM; the SNES/IT/ffx writers already transcode from it). Presets map to
`generalMidiBank`/`generalMidiPatch`; sequential programs overflow
past 128 with a report; percussion presets become Drum-kind instruments with `drumNote`; key zones become
`Instrument::regions`; velocity layers keep the top layer or split into programs (reported); loops/tuning/rate
are preserved or quantised with named losses; the ARAM budget is enforced with every dropped sample named.
The MIDI modal gains a Sound library row (current document / SF2 file / GM only). The exporter defects found in
research are fixed first because the round-trip test uses the exporter as its generator.

## 153.8 Phases

| Phase | Content | Exit criteria |
|---|---|---|
| **M0** | this document; capability table; parser split; `analyzeMidiFile`; target/report plumbed through the shim | builds zero-warning; existing midi_import test unchanged; new target_effects + midi_analyze tests; defaults byte-identical |
| **M1** | MIDI import dialog shell (session target, file facts, report, existing families as choices, presets), shell wiring, i18n, screenshot seam | dialog screenshot looked at; `--ui-strings` en+ja; Match-current preset byte-identical |
| **M1.5** | calibration + track layout: RPN/NRPN parsing, physical-unit conversion, voice-leading splitter, budgets, consolidation, overflow policies, modal sections | splitter invariants; calibration tests per law; ff7 24-voice and SNES 8-voice cases; `gate_midi_track_layout` |
| **M2** | vibrato/tremolo/pan LFO native mapping (CC1 four cases, delay 0/detected/custom, depth from controller, depth slides, Rate/Delay CCs), target gating | native-vs-baked opcode assertions per target; delay median assertions; lanes show the spans |
| **M3** | pitch slide native + stepwise; tuning; sustain; legato; portamento; GM2 EG (off by default); aftertouch; reset sysex | per-choice opcode assertions; every dropped family reported |
| **M4** | meter/markers; repeated-bar folding preview; whole-song loop; per-target fallbacks | timeline equality; ff7 export→re-import multiset equal; ff6 `$E2 n`/ff5 `$F0 n`; marker paths |
| **M5** | SF2 import + sound library; exporter defect fixes; modal row; budget | synthetic round trip; real-SF2 SKIP; ch-10 kit plays from library |
| **M6** | per-channel overrides, "use these choices" persistence, docs (this file, docs/143 status, docs/77/150 links, README, STATE), locale audit, packaging | full AGENTS.md §7 bar; package + verify `dist\8Cetra\8Cetra.exe` |

Each phase is verified and committed/pushed separately (AGENTS.md §9); user-visible phases also repackage.

## 153.9 Verification

`tests/midi_import.cpp` extended (analysis emits nothing; every choice produces the named opcodes; both presets
pinned; determinism), new `tests/midi_analyze.cpp`, `tests/midi_track_layout.cpp` (split-equals-source
multiset, one-sounding-note invariant, min-track optimality on small interval cases, pack-never-overlaps,
determinism), `tests/target_effects.cpp` (every registered output id has a row; pinned cells),
`tests/sf2_import.cpp` (synthetic round trip; fixtures never committed). UI: `--shot-dialog midiimport`
screenshots looked at, `--ui-strings --locale en|ja`, zero warnings in `ui/`, every registered ctest and every
`gate_` green, every `--selftest-*` 0, then `tools/package_dist.ps1 -BuildDir build-ui` and verification against
the shipped `dist\8Cetra\8Cetra.exe`.

## 153.10 Follow-ons (not this round)

After this round, in the user's order: the docs/120 H1 neutral-hub research spike (no product code), then the
`.8CT` project file with full SF2 bank embedding, then the docs/120 planner/H2+ work. The capability table in
this round is the seed of docs/120's Pillar B; the splitter/calibration modules are intended to move to the hub
when it lands, not to be rewritten.

## 153.11 Implementation status (2026-11-03, this round)

Landed and pushed, each verified before its commit: **M0** (`76a6d6b` capability table, shared parse, analysis
pass, target/report plumbing), **M1.5a** (`0053caf` calibration laws), **M1.5b** (`0d84bdd` track-layout planner),
and **M1** (this commit: the modal, the wired choices, the i18n keys and the docs renumbering below).

Delivered in the tree now:
- `core/include/akseq/config/target_effects.h` + `.cpp` — support level per registered output target per
  `MidiEffectFamily`, operand laws (LFO cents-per-unit, rate law, delay/length maxima, tuning grid, loop
  nesting/count), citations, and a `midiImportNote` for targets that cannot be MIDI destinations yet. Budgets
  derive from `config::driverById`, so there is one source of truth. Reviewed by `tests/target_effects.cpp`
  (every registered output id has a cited row; pinned cells; budgets; unknown ids answer null).
- `core/src/midi/midi_smf.h` + the parser — the parse is shared by analysis and conversion and now keeps time
  signatures, markers/cues/text/lyrics, SysEx payloads, channel/poly aftertouch and meta counts, while staying
  strict about Format 2, SMPTE division and truncation.
- `core/src/midi/midi_analysis.cpp` — `analyzeMidiFile`: file/channel facts, GM-resolved programs, per-channel
  calibration (RPN 0/5, RPN 1/2, GM2 NRPN 0x0108/09/0A with the RPN-vs-NRPN data-entry target tracked), tempo,
  meter, markers, loop points (FF marker convention, CC 111, EMIDI CC 116/117), estimated length, the
  dropped-feature ledger and peak simultaneous notes. `tests/midi_analyze.cpp` pins all of it, including the
  RPN/NRPN routing bug the test caught.
- `core/include/akseq/midi/midi_calibration.h` + `.cpp` — bend value → cents via the file's RPN 0; CC1 → peak
  cents via RPN 5; target vibrato depth/rate/delay operands from each row's measured law (PlayStation bit-7
  range, FF6's six-bit 0.783 c/step, honest "not derivable" for the FF4/FF6/IT rate laws); the `0xA4` step +
  `0xD8` residual split; the 9.375-cent residual grid. `tests/midi_calibration.cpp`.
- `core/include/akseq/midi/midi_track_layout.h` + `.cpp` — one-sounding-note-per-track interval colouring with
  the ranked lane choice (same instrument, then nearest previous pitch; drums not voice-led), the old
  allocation kept as an explicit mode, peak-voice measurement, target track-ceiling consolidation
  ("merge into tracks free at the time"), and the KeepAndWarn/Steal policies with counted losses.
  `tests/midi_track_layout.cpp`.
- `ui/midi_import_dialog.{h,cpp}` — the frameless, theme-styled, catalogue-driven modal, wired into
  File > Import MIDI. It shows the file facts, the target and its budget against the file's peak polyphony,
  the analysis lines, per-channel calibration lines, two presets (Recommended / Match current behaviour) and
  the wired policies: the level law (ramp detector / one-to-one), reverb (from file / off) and marker import.
- Importer: the wired policies actually change the output and are named in `MidiImportResult::applied`; the
  convenience wrapper's defaults remain byte-for-byte the old import (markers off, ramp detector, CC 91
  carried), which `tests/midi_import.cpp` pins alongside the new choice behaviour.
- i18n: 21 new `midiimport.*` keys in en and ja, all listed in `uiStringsReport` and proven by
  `--ui-strings --locale en|ja`; `--shot-dialog midiimport` photographs the real dialog from a real analysis
  (default `test.mid`, or `midiimport:<path>`), and the capture was looked at (`shots/midiimport.png`).

Verification for this increment: `akseq-qt` and `akseq_core` build warning-free (`/WX`), full ctest
**195/195 passed** including every `gate_` test, selftests **16 run / 0 failed / 0 skipped**, `--ui-strings`
resolved in both locales for every new key, screenshot looked at.

NOT YET WIRED (controls appear here as their converters land, per §153.8): CC1 vibrato/tremolo/pan-LFO mapping,
native pitch slides vs stepwise, sustain pedal native/baked, tuning RPN 1/2, GM2 envelope mapping, legato and
portamento, repeated-bar loop folding and meter/marker model events, track-layout conversion (the planner is
built and tested; the converter still uses the old allocation), and SF2 import as a sound library.

**Doc numbering.** This document is **153**: 151 is the sidebar-icons record, written before this round. The
midi-import work initially used 151 in comments and commit messages; the source comments and this document were
renumbered in the M1 commit, and the earlier commit messages keep their historical spelling.
### 153.11a M2b landing — CC 1 vibrato mapped to the driver's LFO

The user's flagship case ("gradual vibrato … the music turns on delay and vibrato later … give the user the
option to modify the delay … or set the delay to 0 so that the depth can be set by the midi controller") is
now implemented end to end:

- `midi_modulation.{h,cpp}` — one detector shared by the analysis report and the converter, so the numbers the
  modal shows and the events written cannot disagree. It reports: `constant` (modulation already on at the
  first note), `delayTicks` (median onset offset across notes, with the spread), `rampCount` (monotone depth
  automation), and `rateHz`+`depthCents` only for a real oscillation (>= 4 reversals of >= 8 CC steps). A
  depth-automation stream is never claimed to be an LFO; controller noise never becomes one.
- Analysis: per-channel `vibratoDetected/constant/delayTicks/delaySpread/rateHz/depthCents/rampCount`, with a
  report line naming the shape.
- Conversion: when the choice is "driver vibrato", each track sounding on the channel gets a `0xB4` arm at its
  first note with the delay (detected / 0 / custom, clamped to the target's operand), the rate code derived
  from a detected oscillation through the target's own rate law (otherwise code 1 — the driver default, and
  the report says so) and the default sine shape 6. Depth either follows CC 1 as deduplicated `0xB5` events
  while the track sounds (the user's "let the controller set the depth") or is written once from the detected
  depth. RPN 5's modulation depth range now travels through the importer, so the cents are the file's own.
- Capability gating: a target whose row says vibrato is Dropped (ffx) refuses the native form with a named
  line instead of writing a command the writer discards; the choice is disabled with its reason in the modal.
- Modal: a Vibrato row (off / driver vibrato; disabled with the reason when the file has no CC 1 or the target
  has no LFO), a Start row (detected delay / delay 0 / custom delay with a 0..255 spin) and the
  "depth follows the controller" checkbox. The Recommended preset turns it on where supported; Match current
  behaviour leaves CC 1 dropped.
- Tests: `tests/midi_modulation.cpp` (constant, delayed, oscillating, ramp, noise, no-modulation shapes);
  `tests/midi_import.cpp` now pins default-off, detected delay 96 ticks written to `0xB4` raw[0]/raw[1]/raw[2],
  zero and custom delays, depth events following CC 1, and ffx refusing the native form;
  `tests/midi_analyze.cpp` pins the detected delay/depth/ramp in the analysis and the report line.
### 153.11b M3a landing — driver pitch slides, RPN 1/2 tuning

- `midi_pitch.{h,cpp}` — a shared gesture detector: a pitch-bend run is a SLIDE when the gaps are <= 48
  ticks, the direction does not reverse, it spans at least `minSlideTicks` and is at least
  `minSlideSemitones` tall; everything else stays an instant bend. A wobble followed by a slide does not
  swallow the slide (a non-qualifying run releases one point at a time).
- Analysis: `pitchSlideCount` per channel and a report line, so the modal's Pitch-slides row is offered only
  when the file actually has a gesture.
- Conversion: with "Use driver pitch slide" and a target whose capability row has a pitch slide (ff7/8/9
  native, SNES translated), each gesture becomes ONE length-carrying `0xA4` (length = gesture ticks, clamped
  to the 255-tick operand and counted when clamped; step = whole semitones) plus the `0xD8` residual; every
  other bend keeps the instant step form. The per-track emitted state is updated so the next note-on's reset
  still returns to zero. Targets without the command (ffx) keep instant steps and say so in `applied`.
- Tuning: RPN 2 (coarse) and RPN 1 (fine) are written as `0xC0` Transpose + `0xD8` residual (the
  9.375-cent grid) on every track the channel owns, and a track born after the change inherits the tuning.
- Modal: a Pitch-slides row (instant steps / driver slide), disabled with the reason when no gesture was
  detected or the target has no command; Recommended selects the driver slide where supported, Match current
  behaviour keeps instant steps.
- Tests: `tests/midi_pitch.cpp` (slide, downward slide, too-short, flat, gap, wobble-then-slide, caller
  thresholds); `tests/midi_import.cpp` pins the default per-event instant steps, the single 96-tick/12-
  semitone `0xA4`, the ffx fallback with its applied line, and the RPN 1/2 `0xC0`+`0xD8` output;
  `tests/midi_analyze.cpp` pins the detected slide gesture (and its bend census updated for the new corpus).
### 153.11c M3b landing — sustain pedal events, aftertouch, legato, GM/GS/XG reset handling

- Sustain pedal (CC 64): the "pedal events" choice writes the model's own `0xFB SustainPedal` (down/up) on
  every track of the channel, and a track born while the pedal is down inherits the down event. Note lengths
  stay baked because the AKAO writers drop `0xFB` by design, and the report says exactly that. The choice is
  offered only where the target's capability row keeps the pedal (ffx); elsewhere it states that the target
  bakes pedal-held lengths.
- Aftertouch: channel pressure can be mapped to `0xA8` expression on every track sounding on the channel
  (off by default; polyphonic pressure stays counted and dropped — no per-note route).
- Legato: CC 68 is mapped to `0xCC SlurOn` / `0xCD SlurOff` on targets whose row has the slur command, with a
  deduplicated per-track state and an inherited arm for tracks born while the switch is down. On targets that
  bake legato the applied line names that.
- Reset SysEx: GM (`F0 7E.. 09 01`), GS (`F0 41.. 42 12 40 00 7F 00`) and XG (`F0 43.. 4C 00 00 7E`) resets
  are now honoured at their tick — bend, RPN selection, pedal, slur and bank/program state return to the spec
  defaults (GM reset returns the channel to the piano) — instead of being ignored, with a report line. The
  recognition lives in one shared helper (`midi_smf.h`) used by analysis and conversion.
- Modal: rows for Sustain pedal, Aftertouch and Legato, each disabled with the detected-content/absent-command
  reason, with Recommended/Match-current-behaviour defaults; 14 new en+ja keys, all resolved by
  `--ui-strings`.
- Tests: `tests/midi_import.cpp` pins ffx pedal `0xFB` down/up plus its report line, pressure→expression 70
  plus its applied line, one `0xCC` + one `0xCD`, and a GM reset that returns the following note to program 0
  with a "reset SysEx: 1" report line.
### 153.11d M4 landing — repeated-bar folding and the file's own song loop

- `midi_structure.{h,cpp}` (internal) — one place for the loop conventions: the Final-Fantasy text/marker
  pair (`loopStart`/`loopEnd`, case/space/punctuation-insensitive), RPG Maker's CC 111 (open end), and the
  EMIDI CC 116/117 pair. `analyzeMidiFile` and `importMidiFile` now read the same helper, so the loop point
  the modal shows is the loop point the import writes.
- `midi_repeats.{h,cpp}` — the user's "detect bars (not notes) of repeated sounds" half: per track and per
  meter segment (a meter change starts a new bar and a new segment), exact bar-block signatures fold to one
  kept block plus a counted `0xC8 LoopStart` / `0xC9 LoopUntil` pair with the total pass count (0 means 256
  per the format). Greedy maximal fold, `minPasses`/`minBars` from the modal, empty blocks never folded, and
  stale loop events are ignored so a re-import can fold again. Pure, fixture-free unit tests in
  `tests/midi_repeats.cpp` (two/three copies, differing block, minPasses, minBars=2, stale pair).
- Conversion: when the target's row keeps counted/song loops, the file's loop markers win when the user keeps
  them ("Use the file's loop markers"): one `0xC8..0xCA` on every track with music inside plus `Loop Start`/
  `Loop End` editor markers. Otherwise repeated bars fold per track; a target whose row expands loops (ffx)
  keeps the notation written out and the applied lines say so. Every fold lands in the report with bar and
  pass counts and the removed-event count.
- Modal: "Repeated bars and loops" (bake expanded / fold counted loops), "Minimum repeats" (2..8) and "Use
  the file's loop markers for the song loop", disabled with the target/absence reason; Recommended selects
  folding where the target has either command. 6 new en+ja keys, resolved by `--ui-strings` in both locales.
- Tests: `tests/midi_repeats.cpp` unit suite; `tests/midi_import.cpp` pins the 0xC8/0xCA whole-song pair from
  markers plus editor markers and report line, the folded 0xC8/0xC9 pair with pass count 2 and halved note
  count, and the ffx fallback keeping all notes.
### 153.11e Audit round (Gemini Argon) — eleven confirmed defects

An external audit of the MIDI 2.0/SF2 code found eleven real bugs; each is fixed, with a regression test where
the defect was reachable headlessly.

1. **CC 7 fade mute.** A volume ramp emitted `0xA3 Volume` = ramp start (0 for a fade-in) plus
   `0xA9 ExpressionFade`; the model has no volume fade, so `0 * expression = 0` muted the track for the rest
   of the song and made later `CC 7` look redundant. CC 7 now never fades: its ramp points become stepped
   `0xA3` sets and the report says why. Test: `testRampDetector` (no `0xA9`, last ramp set is Volume 80,
   report line).
2. **Pitch prepass defaults.** The slide prepass started the GM bend range at 0 semitones and had no RPN/NRPN
   space routing or reset handling, so a file relying on the default 2 st found no slides while the analysis
   did. It now starts at 2, tracks `CC 98/99` vs `CC 100/101` (`dataEntryIsNrpn`), honours `CC 121` and the
   GM/GS/XG reset ticks exactly as the main walk does. Tests: `testAuditRegressions` (GM-default gesture → one
   2-semitone slide) and the extended `testTuningMapping` (an NRPN 0109 data entry no longer overwrites RPN 1
   fine tune).
3. **`Sequence::length` semantics.** It is the AKAO byte size (0 for an image-less sequence), not a tick
   count; the importer stored `maxEnd`, which made `exportSong` skip `layoutImageLessSequence` and fail
   `measure`. It is now 0 and the tick duration stays in `Track::endTick`. Test: `testAuditRegressions` (6).
4. **Analysis peak voices.** The old `out.peakNotes` was the maximum of per-channel peaks and ignored CC 64
   holds, so N monophonic channels reported 1. The analysis now holds pedal notes and sweeps every channel's
   spans globally (end before start at equal ticks). Test: `testPeakVoices` (two channels = 2; pedal-held note
   counted at the other channel's onset).
5. **Track-layout instrument mismatch on unused lanes.** `laneCost` charged the instrument-mismatch penalty to
   unused lanes (program -1), so all non-overlapping instruments packed onto Track 0. The penalty applies only
   to used lanes. Test: `tests/midi_track_layout.cpp` (two instruments, maxTracks 2 → exactly two
   instrument-consistent tracks).
6. **IT velocity table dropped by the UI.** `importMidiFile` fills `NoteVelocities` for the it target, but
   `ui::importMidi` passed nullptr and the shell cleared the table. The dialog now returns the table, and
   `onImportMidi` installs it into `velocities_`, Playback (`setNoteVelocities`), undo and the
   lanes/rack (through `refreshFromModel` → `applyVelocityExtensionToViews`), and `onExportMidiSf2` forwards
   it instead of nullptr. (Compile/self-test verified; the modal path has no headless harness.)
7. **CC 1 vibrato shapes.** "Constant" is now the LAST value at or before the first note (not any earlier
   value); a held one-shot CC 1 (set once before the notes) yields its value as depth instead of 0; depth is
   peak-to-peak for an oscillation and held-peak for a monotone/one-shot stream; the emission tracks the
   active value at every note onset, so pre-note values and between-note resets are written; and rows with no
   honest cents law (ff4 V1, ff5 V3: 0.0) use the canonical model's own vibrato law (the PSX AKAO `0xB5`
   operand law) instead of emitting 0. Tests: two new `midi_modulation` cases plus the ff4 case in
   `testAuditRegressions` (3).
8. **Native pitch slide accounting.** `emitNativeSlide` now writes the first point's state via `emitBend`,
   computes the landing from the LAST point (whole semitones in `0xA4`, the 9.375-cent residual in `0xD8` at
   the gesture end), chains relative `0xA4` segments for gestures longer than the 255-tick byte, and ends the
   per-track state at the final step so the next note-on reset is correct. Test: `testAuditRegressions` (2)
   plus the updated residual assertion in `testPitchSlideMapping`.
9. **Reverb / CC 11 / level law / tempo placement.** CC 91 is kept on the channel state so a track born after
   it inherits it (including explicit 0 = off), and the merged default stamp now applies only when the channel
   never set CC 91 (`lastReverbDepth < 0`) instead of overriding an explicit 0. The CC 11 post-pass resets its
   per-track comparison baseline so a tick-0 value is not skipped against the final note's velocity
   expression. `MidiLevelChoice`'s `rampGapTicks`/`rampMaxStep`/`rampMinEvents` are wired into `buildLevels`.
   Tempo events are attached to the first track that survives compaction, not to a possibly silent Channel 0.
   Test: `testAuditRegressions` (4, 5).
10. **SF2 exporter.** Generator 43 (`keyRange`) was written where `overridingRootKey` (58) belongs; the
    melodic `inst`/`ibag`/`igen` entries now precede the drum zones so every bag index is monotonic; and one
    "Drum Kit" preset (bank 128, program 0) with one preset zone per kit piece replaces the one-phdr-per-piece
    form, with the terminal phdr/pbag/pgen records carrying the exact zone and generator counts. Structural
    round-trip tests land with the M5 SF2 work (the audit sequenced them after M5's reader).
11. **Modal nits.** The aftertouch row uses a dedicated `midiimport.aftertouch.unavailable` key; N-SPC rows
    show their `midiImportNote` reason under the target/voice line (`midiimport.target.note`); and the
    detected pane no longer appends `calibrationSummary()` on top of the analysis's own RPN 0/5/tuning/NRPN
    lines (the duplication is gone). 2 new en+ja keys, both resolved by `--ui-strings`.
### 153.11f M5 landing — SF2 import as a sound library

- `sf2_import.{h,cpp}` — the RIFF/sfbk reader: pdta chunk walk (phdr/pbag/pmod/pgen/inst/ibag/imod/igen/
  shdr) with every index bounds-checked, terminal records excluded, PCM read from the sdta `smpl` chunk. A
  malformed file fails with one sentence. The parse keeps the samples (16-bit mono internally) in `Sf2File`,
  so the whole SoundFont can travel in the `.8CT` project later (the user's 2026-11-03 decision), and builds
  the editable `config::InstrumentModel` the Instruments tab and MIDI patch matching already consume:
  melodic presets become instruments with GM bank/patch and key-split regions, a bank-128 Drum Kit becomes
  one model instrument per keyed piece (the same shape the exporter writes and the importer resolves on
  channel 10).
- Named losses, not silent ones: stereo samples are averaged to mono and counted, out-of-range sample spans
  are clamped and counted, non-mono/stereo types are named, and the report says that SF2 PCM playback through
  the AKAO sample bank is not wired yet (the library is a catalog plus stored bank today).
- Budget reporting: one deterministic line with sample count, PCM KiB, preset/instrument/drum-piece counts;
  a second line names any instrument whose program index exceeds the AKAO byte's 127.
- Module: `File → Import SoundFont (sound library)…` parses the file, keeps it in `sf2Library_` and stores
  the report in `lastSf2ImportReport_`. While a library is loaded, the MIDI import's patch matching uses its
  editable catalog instead of the loaded engine's instrument list, and the modal shows a "Sound library: …"
  line so the user can see which catalog is in force (docs/153 §153.7).
- Exporter structure: the audit-round fixes are now pinned directly on the exported bytes in
  `tests/sf2_import.cpp` — generator 58 in the instrument zones (43 only in preset zones), monotonic
  inst/ibag indices with melodic entries before drum zones, exactly one "Drum Kit" preset, and terminal
  EOP/pbag gen indices equal to the exact preset-zone and preset-generator counts. The same file reads the
  bytes back through the new parser: sample names/PCM, preset resolution, GM patch matching
  (`instrumentForGm(0,0)`) and the two keyed drum pieces. 29 checks, plus malformed-file cases.
- i18n: `menu.file.importSoundFont`, `io.title.importSoundFont`, `io.sf2.import`, `io.sf2.loaded`,
  `midiimport.library` in en and ja, all resolved by `--ui-strings`. The modal's library row only appears
  with a loaded library, so the headless shot dialog (which has none) cannot photograph it; its copy is
  verified through `--ui-strings` and the reader through the core tests.
### 153.11g M6 landing — final MIDI-phase status, honest gaps, and packaging

WIRED AND TESTED (choice-gated, every loss named in the conversion report or the applied lines):

| Family | What the import does |
|---|---|
| Levels CC 7/10/11 | ramp detector (fades for expression/pan; volume ramps stepped because the model has no volume fade), one-to-one, single-set |
| Reverb CC 91 | C2/EA send from the file, inherited by tracks born later, explicit 0 respected, Off drops it and says so |
| Pitch bend | instant `0xA4`+`0xD8` steps (old behaviour) or one length-carrying `0xA4` per detected gesture, chained past 255 ticks |
| Tuning RPN 1/2 | `0xC0` transpose + `0xD8` residual, inherited by later tracks |
| CC 1 vibrato | driver `0xB4`/`0xB5` with detected/zero/custom delay, optional depth-follows-controller, canonical depth even on rows with no cents law |
| Sustain CC 64 | baked note lengths (always) plus model `0xFB` pedal events where the target keeps them |
| Aftertouch | channel pressure → expression (off by default); poly pressure counted/dropped |
| Legato CC 68 | `0xCC`/`0xCD` slur commands where the target has them |
| Portamento | not converted: the CCs are counted in the dropped ledger (named) |
| Repeated bars / loops | file loop markers → whole-song `0xC8`/`0xCA`; repeated exact bar blocks → counted `0xC8`/`0xC9`; targets that expand loops keep the notation and say so |
| Patches | GM bank/patch resolved through the instrument model (or through an imported SF2 sound library) |
| Tempo / markers / reset | `0xE8` tempo on the first surviving track, marker/text import when chosen, GM/GS/XG reset SysEx honoured |
| SF2 sound library | RIFF/sfbk reader → editable model + stored PCM + PSX-ADPCM/SPU budget line (docs/153 §153.11f) |

NOT CONVERTED, and named in the report rather than silently dropped: GM2 NRPN envelope/LFO values (the analysis
reports them; no conversion path yet), tremolo and pan LFO (MIDI has no reliable encoding — the analysis detects
what it can, the modal does not offer a family the converter cannot honour), portamento, the voice-leading
track-layout planner (built and unit-tested; since 2026-11-04 §153.11k the conversion walk enforces the planner's
two laws inline — program-immutable lanes and lanes split by (channel, source track) — but the planner function
itself is still not called by the walk), per-channel overrides, and MIDI-import preference persistence (not
implemented). **Update 2026-11-03:** meter /
time-signature changes are no longer dropped — the import writes the model's `0xFD TimeSignature` events
({ticks/beat, beats/measure}; 4/4 → {48,4}, 6/8 → {24,6}, ctest `midi_import`; docs/156 increment 1). SF2 PCM
playback through the AKAO sample bank is not wired;
the library is a catalog plus stored bank for the `.8CT` project.

PACKAGING: this round runs the full §7 gate and packages with `tools/package_dist.ps1 -BuildDir build-ui`, then
verifies the shipped `dist\8Cetra\8Cetra.exe` (the binary the user runs), because every UI/behaviour change in
this phase must reach that path, not just `build-ui\ui\akseq-qt.exe`.
### 153.11h The silent import: a bank lost across a model change, and a stale timeline over the new model

**The report (2026-11-03, user).** *"I did so after loading the FF7 prelude theme (because just using the FF7
driver when clicking new in a fresh session didn't actually load any samples) and when I imported
`i:\music work\psf\ff7\ff7ac_cloudsmiles.mid`, nothing plays or imports and the sequence screen looks like the
prelude theme again.. I'm seeing a lot of marker flags (likely because the midi file itself has a marker per
measure since the midi originated from a different source before). So part of the midi file is at least
importing."*

**The measured state of the running session** (8Cetra MCP on `127.0.0.1:64413`, `akseq_status`/`akseq_track`/
`akseq_screenshot`): 21 tracks, 1685 notes, the file's own 58 timeline markers in the effect rack's Markers
page, `audio_status = "silent: no bank"`, ARAM 10 KiB / 512 KiB (2 %), and — the tell — `last_tick = 10048`
with `loop = 3136..10048`: the PRELUDE's numbers over a MIDI model whose own last tick is 22268. So the model
WAS the MIDI; the Player and the views were wrong. The screenshot showed the prelude's 13 tracks in the
arrangement beside the MIDI's markers, and the red `Audio output is not running: no bank` under an otherwise
imported screen.

**The order that reproduces it.** The user's own workflow: a PSF loaded for its samples → New Song (fresh
session on the FF7 driver) → File > Import MIDI. It was reproduced end to end through the new headless seam
(command below), pre-fix:

| quantity | pre-fix | post-fix |
|---|---|---|
| cold session (`--new-song` first, no PSF ever) | bank `preview`, `silent: no bank`, timeline 0 | bank `FF7 sample bank`, WASAPI, timeline 384 |
| PSF → New Song → import | bank name stale `FF7 sample bank`, `silent: no bank`, `last_tick` **10048** vs model **22268** | bank `FF7 sample bank`, WASAPI, `last_tick` **22268** = model |
| expanded view timeline (`expanded_tracks`) | **13** (the prelude's unrolled tracks grafted over the MIDI model) | **21** (the imported model's own) |
| arrangement/roll/score content | the prelude's notes (the user's "looks like the prelude theme again") | the imported MIDI |

**Four defects, one screen.**

1. **`newSong()` threw the samples away.** It clears `flattened_` (deliberately: a new model has no source
   bytes), but then calls `Playback::load` with NO bank override — and a no-override load can only find a bank
   in `image`. So the load failed with "no Akao bank in this image" and the session lost the bank it had just
   been playing. The function's own comment already said "the bank stays whatever was parsed last"; nothing
   implemented it. (This is the user's parenthetical: *"just using the FF7 driver when clicking new in a fresh
   session didn't actually load any samples."*)
2. **The import only carried a REPLACED bank.** `adoptImportedMidi` passed `keepBank` only when
   `bankWasOverridden()` was true. A bank FOUND in a PSF image is not an override, and after a New Song the
   image is empty anyway, so an imported MIDI had no route to the session's samples at all.
3. **A failed `Playback::load` left the previous song's derived state behind.** `hasTimeline_`, the unrolled
   `ExpandedTimeline`, `loopStartTick_`/`loopEndTick_`, the bank's name and the model-change copies survived
   the early `return false`. `MainWindow::refreshFromModel` READS them: `refreshExpandedForViews` builds
   `expandedSeq_` from `Playback::musicTimeline()` and feeds it to the notation, piano roll, score and rack, so
   the failed import painted the PRELUDE's events over the MIDI model — the user's "the sequence screen looks
   like the prelude theme again". The status snapshot had the same stale numbers (`last_tick 10048`).
4. **A session with no samples at all had no source for one.** A cold FF7 session importing a MIDI stayed
   silent for ever, although every other import family (FF8/FF9/FFX/NDS) already falls back to the FF7 host
   image beside the song folder / the project's `FF7PSF` set.

**The fixes.**

- `Playback::load` clears the per-song derived state at the top (`hasTimeline_`, `musicTimeline_`, the loop
  bounds, `playbackSequence_`, the bake) and writes it again only at the end of a SUCCESSFUL load. A failed
  load additionally clears `bankName_`, because naming the previous song's bank over a load that found none is
  the same lie the replaced-bank naming rules exist to prevent (docs/audit UI-23).
- `newSong()` hands the session's own bank to `Playback::load` as the override (labelled with its current
  name), so a new song keeps the samples that were playing. A cold session still has nothing to keep and says
  so.
- `adoptImportedMidi` (the adoption body extracted from `onImportMidi` so the menu and the check share ONE
  implementation) hands the session's bank through when the image cannot supply one; when the session has no
  bank at all and the target is FF7, it takes the FF7 bank from the same host-image fallback the other imports
  use (`songFolder_/101 The Prelude.minipsf`, then `FF7PSF/101 The Prelude.minipsf`) and says so in the
  report. The import report and the Player now agree: if the load still fails, the status bar shows
  `status.playback.unavailable` with the Player's own sentence instead of leaving a red audio line under a
  screen that looks imported.
- The bank is deliberately an OVERRIDE after an import: an imported model has no image of its own, and the
  existing reload paths (`applyModelChange`, a reverb change, a driver change) already pass a replaced bank
  back. The gate pins that the first edit does not silence the song again.

**The seams this took.** The dialog half (native file picker + optimization modal) is unreachable headlessly,
so `--import-midi <file>` runs the same analyse → convert (the modal's Recommended choices) → adopt path and
prints the conversion report plus a `state:` block (driver, tracks, notes, bank, bank_overridden, audio,
has_timeline, last_tick, view_last_tick, expanded, expanded_tracks). `--new-song`'s timer fires at 700 ms and
the import's at 1600 ms, so the user's order — song, then New Song, then import — is reproducible in one
launch. It is also the regression vehicle below.

**The check that fails without the fix.** `tests/gate_midi_import.cpp` (ctest `gate_midi_import`, 39 checks)
builds the REAL shell, generates a small SMF in memory, and runs two scenarios: [A] a cold FF7 session
(`newSong` then import) must fall back to the host image's bank; [B] the user's order (prelude fixture →
`newSong` → import) must keep the bank and must leave the PLAYER's timeline equal to the MODEL's
(`last_tick == view_last_tick` — 10048 vs 384/22268 catches the stale prelude timeline by construction), with
the MCP seam agreeing on the numbers, and the first edit reloading the Player without losing the bank.
**Measured against the pre-fix sources** (playback reverted, `shell.cpp`'s two adhesion hunks reverted, seam
and gate kept): **13 of 39 checks FAIL** with exactly the user's numbers —
`silent: no bank`, `player 10048 vs model 384`, `New Song replaced the prelude timeline: 10048`, cold
`bank = preview`. With the fix: **39/39 PASS**, and the same three commands through the real binary print
`audio = WASAPI ...`, `bank = FF7 sample bank`, `last_tick = view_last_tick = 22268`, `expanded_tracks = 21`.

**Reproduce / verify (from the repository root).** The isolation variable keeps the user's own settings and
MCP port untouched:

```powershell
$env:AKSEQ_SETTINGS_FILE = "$pwd\scratch\repro-settings.txt"
build-ui\ui\akseq-qt.exe "FF7PSF\101 The Prelude.minipsf" --new-song ff7:16 `
  --import-midi "i:\music work\psf\ff7\ff7ac_cloudsmiles.mid" --shot-delay 4500 --screenshot scratch\repro.png
# expected: "import-midi: applied", state: bank=FF7 sample bank, audio=WASAPI..., last_tick=view_last_tick=22268
ctest --test-dir build-ui -R gate_midi_import --output-on-failure
```

**Not changed, and named:** the modal's own choice widgets and the native picker are still only reachable by
clicking (the check drives the same adoption body with the Recommended choices); `newSong` still cannot
CONJURE samples on a machine with no FF7 PSF set at all — it keeps what the session has; and a MIDI import
whose target is not FF7 keeps the session's bank whether or not it is the target game's (the same rule the
rest of the model-change paths follow).

### 153.11i The notes that cut off: a range `erase` in the sounding-note list

**The report (2026-11-04).** After importing `test.mid` the user heard *"notes that are cutting off quickly
when they shouldn't."* The live MCP was still up, so the session answered before any code was read:

- `akseq_status`: 5 tracks, last tick 2880, 75 BPM, FF7 bank loaded, audio healthy — the import itself had
  landed (the 2026-11-03 silent-import defect, §153.11h, is fixed).
- `akseq_track` over all five tracks: **209 notes, 53 of them at duration 0**, and 59 in total shorter than
  the file's own lengths. E.g. a 96-tick note became 0, a 72-tick note became 12. So the notes were being cut
  in the MODEL, not in the audio path.

**Reproduced without the GUI.** `test.mid` is SMF format 1, division 960, one 209-note channel, note lengths
0.25-5.5 beats, at most 5 notes sounding at once. Importing it through the headless `--import-midi` seam
(`--new-song ff7:16 --import-midi test.mid`, isolated `AKSEQ_SETTINGS_FILE`) produced the SAME duration
histogram as the user's live session, so the defect was in `core/src/midi/midi_import.cpp`, not in the modal,
the file picker, or the adoption step.

**Root cause: the two-iterator `std::vector::erase`.** The walk keeps one `SoundingNote` per sounding note in
`ChannelState::sounding`, in onset order. A note-off matched its entry, closed the model note, and then did:

```cpp
ch.sounding.erase(std::find_if(ch.sounding.begin(), ch.sounding.end(), ...match...),
                  ch.sounding.end());
```

That is the RANGE overload: it erases the matched note **and every sounding note after it in the list**. Those
notes' own note-offs then found no match at all (55 `OFF-NOMATCH` lines in a temporary trace), `closeNote` was
never called for them, and their model events kept the `duration = 0` they are created with. The later the
note in the list, the more likely it is deleted while still sounding — which is exactly the audible symptom: a
first note's release silences the longer notes that started after it. The trigger is ordinary polyphony whose
notes are released in onset order (FIFO); a LIFO release happened to work because the last note is the only
one after the matched entry. The voice-stealing branch had the same call shape (it mattered only when the
64-track model ceiling was reached).

**Fix.** Both sites now erase exactly one element: `find_if` into an iterator, then `erase(iterator)` if it is
not `end()`. Nothing else changed.

**Tests, and what they do without the fix.**

- `tests/midi_import.cpp`: new `testOverlappingNoteDurations` (FIFO chord C-E-G with 48/48/48 ticks, then a
  LIFO variant with 24/72/120), and `testPolyphonyAndStealing` now asserts each chord note's full 48-tick
  length instead of only the track count. **Pre-fix: 2 failures** ("every chord note keeps its full 48-tick
  length, got 1 of 3"). Post-fix: **118 checks, 0 failures**.
- `tests/gate_midi_import.cpp`: the generated MIDI now ends with a C4/E4/G4 chord (48/96/192 ticks in the
  model's 48 PPQN, released oldest first) and the gate reads the durations back through the REAL MCP seam.
  **Pre-fix: 4 of 45 checks fail** — `C4=ok E4=wrong G4=wrong` and `2 zero-length` notes. Post-fix:
  **45/45 PASS**.
- End to end on the user's file through the seam: the model's duration histogram is now exactly the file's own
  lengths — `{12:38, 24:48, 36:8, 48:64, 60:2, 72:18, 84:2, 96:15, 120:2, 144:7, 168:2, 192:2, 264:1}` —
  with **zero notes at duration 0** (it was `{0:53, 12:44, 24:40, ...}` before).

**Reproduce / verify (from the repository root).**

```powershell
$env:AKSEQ_SETTINGS_FILE = "$pwd\scratch\probe-settings.txt"
build-ui\ui\akseq-qt.exe --new-song ff7:16 --import-midi test.mid --mcp-port 8791
# in another shell: python tools\akseq_mcp_client.py --port 8791 --call akseq_track --args '{"track":0}'
ctest --test-dir build-ui -R "midi_import|gate_midi_import" --output-on-failure
```

The diagnostic trace (`[midi-dbg]` prints of every ON/OFF and every zero-length note) was temporary and is not
in the tree; the numbers above are what it measured.

**Not changed, and named:** a note whose MIDI length exceeds the model's own limits is still represented as
the importer already did (note + ties are a writer concern, not this reader's); the fix is only the
bookkeeping of which notes are still sounding.

### 153.11j Controller assignment per channel (the 2026-11-04 verification request)

The user: *"could you please verify that the CC's are assigned to their appropriate channels/tracks."* The model
has tracks and no channels, so the question is whether every controller event of MIDI channel N lands on the
track(s) that channel owns — and on nobody else's — after the importer's polyphony split. Two independent
checks, one at the model level (permanent regression) and one at runtime through the shipped binary.

**Model level — `tests/midi_import.cpp` `testControllerAssignmentPerChannel`.** A three-channel file whose
channels carry DISTINCT programs and distinct CC7/10/11/91 values at distinct ticks, with channel 2 polyphonic
(so it owns two tracks), plus a CC 121 reset on channel 0. Each track is identified by its program change, and
the test asserts the exact `(tick, operand)` sets the importer documents: CC7 → 0xA3 Volume, CC11 → 0xA8
Expression (checked as a subset, because expression also carries the baked note velocity), CC10 → 0xAA Pan,
CC91 → 0xC2 ReverbOn + 0xEA ReverbDepth, and CC121 → the MIDI defaults (100/127/64). It then asserts that no
track carries another channel's unique controller value at that channel's tick. **121 checks, 0 failures**,
including "channels 0/1 own one track and the polyphonic channel 2 owns two".

**Runtime — the shipped `dist\8Cetra\8Cetra.exe`, through its own MCP.** The same synthetic file is imported
with `--import-midi`, played for 2.8 s, and `akseq_snapshot` is read: the live per-track volume/pan is the
Player's gain after the CCs. Track → channel is read from `current_key` (each channel uses notes the others do
not). Measured: channel 0's track volume 100 / pan 64 (CC7 100, CC121 pan default), channel 1's track 10 / 30
(CC7 40 × the velocity-baked expression 32/127, pan 30), and channel 2's TWO tracks both 2 / 80 (CC7 10 ×
32/127, pan 80) — each channel's state on its own tracks and nowhere else.

The user's `test.mid` is single-channel and splits into 5 tracks; after 9 s of playback all five report the same
live volume `57` and pan `64` (CC7 100 × the note-velocity expression), i.e. the one channel's controller
reached every track that channel owns.

One seam limitation was found while doing this and is named rather than hidden: `akseq_cue_log` records nothing
after an IMPORT, because the MCP trace intent (`mcpTraceRequested_`) is re-applied when a song is loaded through
the seam's `akseq_load_song` but not when the Player is rebuilt by an import. The snapshot answers this
question without the trace, so the verification above does not depend on it; the trace gap is recorded here for
whichever round next touches the seam.

### 153.11k Cloud Smiles: per-source-track patches, program-immutable lanes, and inferring the slur

**The report (2026-11-04, user).** After importing `I:\music work\psf\ff7\ff7ac_cloudsmiles.mid`: *"patches don't
match their configured FF7 driver patches, notes 'desync'"*; then, following up: *"The strings / brass / winds
should all be using Slur, but the piano has chords and slurring wouldn't work for it so it should be split up..
and then the harp has overlapping notes but should not be slurred as well.. it will be hard for our converter to
know when to and when not to use slur."* The file is SMF format 1, 21 MTrks (track 0 conductor), 72 TPQ, 1685
notes, 15 MIDI channels; several single-patch source tracks share one channel and alternate (channel 0 carries
Flute Alt GM 73, Trumpet GM 56 and Harp GM 46).

**What was measured before this round** (kept here because every fix below was aimed by it): timing was already
tick-exact (1382/1382 distinct onsets at ±0, durations ±2, one never-closed note); the tempo map was faithful; the
303 repeated notes were the repeat folder's counted loops. The real defects were (1) `InstrumentModel::instrumentForGm`
is first-match-wins over a catalogue where six FF7 instruments claim GM 48, and the report line `patches: 22 of 22
resolved` named nothing; (2) the converter resolved bank/program on the MIDI CHANNEL, so one part's Program Change
was fanned onto every model track the channel owned and re-voiced another part's notes — imported tracks 21-24
each carried two ProgramChange events with a flip at model tick 16512 (the trumpet part's late bank-1 change); (3)
the greedy per-channel allocator fragmented the alternating parts into 35 lanes, many of 1-5 notes; (4) no slur was
ever inferred from the notes.

**Fix 1 — the patch report now names every resolution.** `InstrumentModel::claimantsForGm` / `describeGmResolution`
(core/src/config/instrument_model.cpp) expose the exact-tier and same-patch claimant sets beside the unchanged
`instrumentForGm`. The import report prints one line per source track's Program Change: *which part* (the MTrk name
is now parsed and carried), its `GM patch` and `bank`, the FF7 program it resolved to, and the instrument's name;
a late change is annotated `(after the part's last note at tick N: re-voiced nothing)`; and a patch claimed by
several instruments gets one named ambiguity line. Measured report on the user's file (headless `--import-midi`):

| source track | GM | bank | FF7 program |
|---|---|---|---|
| 1 Flute Alt, 2 Flute | 73 | 0 | 46 flute |
| 3 Oboe | 68 | 0 | 31 oboe2 |
| 4 Clarinet | 71 | 0 | 48 clarinet |
| 5 Bassoon | 70 | 0 | 32 bassoon |
| 6 Horn 1, 7 Horn 2 | 60 | 0 | 34 horn |
| 8 Trumpet | 56 | 0 | 49 trumpet; later GM 0 bank 1 -> 52 piano (after its last note, no notes re-voiced) |
| 9 Trombone | 57 | 0 | 33 trombone |
| 10 Tuba | 58 | 0 | 35 tuba |
| 11-15 Strings 1-5 | 48 | 0 | 42 strings |
| 16 Piano | 0 | 0 | 52 piano |
| 17 Bass Piano | 1 | 0 | 40 lpiano |
| 18 Chorused ePiano | 4 | 0 | 18 epiano |
| 19 Harp | 46 | 0 | 47 harp |
| 20 Acoustic Bass | 32 | 0 | 56 Abass |

and the named ambiguity: `patch ambiguity: GM 48 bank 0 -> program 42 "strings"; 6 instruments claim GM 48: 42
strings (bank 0), 60 gSTR (bank 1), 62 Jstr (bank 2), 67 Jstr (bank 3), 83 stringsN (bank 4), 84 stringsF (bank 5)`.
The file selects bank 0 on all five string parts, so program 42 is the correct GM resolution; the other five FF7
string sounds are reachable only through a bank select the file does not send, and the report says so instead of
silently picking the first claimant.

**Manifest preference — can the user's edited preference be honoured?** Checked, and the answer is **no, not
today**. The FF7 target catalogue is `instruments/ff7.instruments.json` resolved by `config::instrumentCatalogPath`;
the user-editable overlay is its sibling `instruments/ff7.manifest` (writeManifest/parseManifest key=value format),
loaded after the JSON. That format can express per-record name/source/kind/gm/bank/note/samples/region/drum fields
and nothing about priority or preference; the lookup stays first-exact-match in program order. The only file channel
that can change a resolution is therefore editing the catalogue's own `gm`/`bank` data, which rewrites the FF7
target set for every song — a catalogue edit, not a per-song preference. A minimal honest preference rule would be
one additive manifest key family (e.g. `prefer.<patch>=<program>`) plus a resolution helper that consults it; the
`--import-midi` modal's target pick remains the per-song answer today.

**Fix 2 — patches and lanes are per SOURCE TRACK, and a lane never changes program.** `detail::RawEvent` now carries
`sourceTrack` and `ParsedFile` carries the MTrk names; `ChannelState` keeps one `SourceTrackState` per part (its own
CC 0/32 and Program Change state). A note is voiced by ITS OWN part's patch, not the channel's last one, and the
Program Change is no longer fanned onto other lanes — each lane gets its program ONCE at birth. Lane pools are per
`(channel, source track, program)`: two parts that share a channel never share a lane, and a used lane whose program
differs is not a candidate at all (the same law `midi_track_layout.h` now states and tests; the planner remains the
unit-tested specification, the converter enforces the two laws inline because its walk builds the events). Measured:
**29 lanes for 20 parts**, every lane exactly one ProgramChange (no lane with two different programs), 0 program
changes forced a new lane on this file (each part is one patch).

**Fix 3 — the user's Slur request: infer it from the notes, refuse chords and overlaps.** A MIDI file has no slur
state, so the new planner `midi_slur.h`/`midi_slur.cpp` judges each source track: a track is ELIGIBLE only when it
is one sounding voice (no two notes on one tick, no note older than the immediate predecessor still sounding), and
within it a maximal run of touching/overlapping notes becomes a slur. The refusal is whole-track and named in the
report. On the user's file: **16 eligible parts (15 slurred, 1 with no run), 4 refused** — Piano (695 notes; 529
same-tick notes, chords up to 5), Bass Piano, Chorused ePiano (one 1-tick grace-note chord each) and Harp (held
voice under a moving line, up to 4 sounding). The slur emission itself is conservative: `0xCC` at the run's first
note tick, `0xCD` at the run's LAST note end (the player's own condition, player.cpp:1328-1358/1483-1498, and what
the repo's slur fixture writes); one-tick rescue gaps are CLOSED so the armed slur is a real retune rather than just
the driver's two-tick-cut suppression. A new `MidiImportChoices::autoSlur` (`Auto` default, `Off`) gates it, and a
channel that carries its own CC 68 legato is left to the existing CC 68 mapping (the file's own slur state wins).

Two supporting passes were needed for a real slur: (a) an eligible part written with small LEGATO OVERLAPS (measured:
every string/brass/wind part overlaps itself somewhere, up to 23 model ticks) would otherwise be polyphony-split
across lanes and no lane could carry a run, so the parts the planner certifies as one voice are MERGED onto one lane
each and each note is trimmed to its successor's onset — exactly what a slur's retune does; (b) the 72→48 rescale
leaves notes 1 tick apart rather than touching, so `maxGapTicks = 1` plus closing that gap. Measured end state:
**11 parts merged (11 lanes freed), 259 legato overlaps trimmed, 302 one-tick gaps closed, 74 slur runs covering
786 notes on 15 lanes**; Piano/Harp/ePiano/Bass Piano carry ZERO slur commands.

**Verification.** `build-ui` full ctest **213/213 passed**; the touched suites: `midi_import` **174 checks**
(new `testSourceTrackPatchesAndLaneImmutability`, `testGmAmbiguityReportNamesCandidates`, `testAutoSlurInference`,
including the one-voice-merge pin that a merged lane keeps exactly ONE Program Change),
`midi_track_layout` **72 checks** (program immutability + (channel, source-track) lanes + a KeepCurrentAllocation
regression pin), `midi_slur` **92 checks**, `instrument_model` **466 checks**. An independent verification round
re-derived everything outside the project code: an SMF parse gives the same 21 MTrks / 1685 note-ons / 22 Program
Changes; the model dumped through the app's own MCP has **29 tracks, 1685 notes, 0 overlapping note pairs, 0
zero-length notes**, and the sorted `(tick, key)` onset multiset is **exactly equal to the file's (1685 vs 1685, 0
missing / 0 extra)** — only 561 durations differ, which are exactly the slur pass's 259 legato trims + 302 closed
one-tick gaps; the model carries **74 SlurOn + 74 SlurOff on 15 tracks**, every SlurOn on a note onset and every
SlurOff at that run's last note end, and **zero slur opcodes on any refused part**; the old double-ProgramChange
lane (two PCs, flip at model tick 16512) is gone — no ProgramChange exists at that tick, and each merged lane now
keeps one PC after the merge pass de-duplicates the identical birth changes. The modal screenshot (real file)
saved at 925x919 logical with `wanted 925x854, got 925x919` (no `CLIPPED` line), all cards laid out, the new
`Slur` row enabled with its explanation, and each disabled row carrying its own reason (`no sustain events`, `no
aftertouch`, `no CC 68 legato`, `no CC 1 modulation`, `no pitch-bend slides`; the vibrato-delay row now inherits
the vibrato row's reason). Headless repro (from the repository root; QUOTE the path — Start-Process splits at
spaces):

```powershell
$env:AKSEQ_SETTINGS_FILE = "$pwd\scratch\repro-settings.txt"
build-ui\ui\akseq-qt.exe --new-song ff7:16 --import-midi "I:\music work\psf\ff7\ff7ac_cloudsmiles.mid" --exit-after 9000
# expected: patches 22/22 on 20 source tracks with every line naming its part/program/instrument; the GM 48
# ambiguity line; track layout 20 parts / 29 lanes + the 24-track ceiling callout; slur 74 runs / 786 notes,
# 4 parts refused with reasons; state: tracks=29, notes=1685
$env:AKSEQ_MIDI_GEO = "1"
build-ui\ui\akseq-qt.exe --shot-dialog midiimport:scratch/cloudsmiles.mid --shot-dialog-dir shots --exit-after 9000
# row-state dump + shots\midiimport-cloudsmiles.mid.png (checked by eye; wanted/got says not clipped)
```

**Packaged, and verified against the binary the user runs.** After the source commit (`824b9ed`),
`tools/package_dist.ps1 -BuildDir build-ui` reported *"build clean, zero warnings in ui/"*, verified the staged
package in isolation (launch + screenshot, `--selftest-edit`, `--selftest-ui`, `--ui-strings` en **and** ja
331/331, and the packaged instrument catalogue), and wrote `dist\8Cetra-824b9ed-win64.zip`
(SHA256 AE1250A7E24C51A922248D95AF9A5815CC251565701F4C622AACEC87D8A57B89; the older `8Cetra-c022f9f` zip was
pruned as designed). The shipped `dist\8Cetra\8Cetra.exe` was then run on the user's own file:
`import-midi: applied`, `state: tracks=29 / notes=1685`, 74 slur runs over 786 notes, the four refused parts named,
and the 24-track ceiling callout all match the `build-ui` run above; the saved session screenshot (2560x1600)
shows the imported Cloud Smiles model in the arrangement with its tempo automation, not the previous song.

**Drum routing / MIDI channel 16.** The file has NO note on MIDI channel 10, so nothing is routed as drums; its
695-note part is on MIDI channel 16 with GM 0 (piano) and is melodic. The report now says exactly that
(`drum routing: no note is on MIDI channel 10 ... (MIDI channel 16 carries 695 melodic note(s))`). Channel-10-only
drum routing is unchanged; treating channel 16 as drums would need a user decision and is not done here.

**Not changed, and named.** The imported model uses **29 tracks against the FF7 target's 24-track format
ceiling**; the FF7 Player's OneToOne clamp means the last 5 lanes do not sound on play until the export/consolidate
step merges them. The old import was over the budget too (35 lanes) and said nothing; this round prints the honest
line (`track layout: 29 lane(s) exceed the ff7 target's 24-track format ceiling; 5 lane(s) will not sound on play
until the export/consolidate step merges them`) and makes no silent cross-part merge — the user's request here was
that each source part keep its own lane. The planner itself is still not the conversion walk's allocator — the
converter enforces the planner's two laws inline; wiring the planner in remains a possible follow-up. `Bass
Piano`/`Chorused ePiano` are refused by the one-tick grace-note chord rule; dropping model spans ≤ 1 tick before the
slur pass would slur them too, and that is a law decision (two notes on one tick are a chord), not a tuning knob,
so it is reported rather than special-cased. The post-import track list can still label some lanes with the default
program-0 sample name until playback replays the lanes' Program Changes; that is the track-list label path, not the
imported patch data (the dumped model carries the right declared programs).

