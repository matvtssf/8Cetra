# 8Cetra — documentation index

**8Cetra** (the project began as *Akao Sequencer*) is a sequencer and sound-driver tool for game music
across several console and handheld families — PlayStation AKAO/PSF, Super Famicom AKAO and N-SPC, NES
2A03, Nintendo 64 Audioseq, NDS/Nitro, PS2/SPU2, GameCube/Wii JAudio input, and Impulse Tracker modules.
**AKAO is one format family it reads, not the product's identity, and the PlayStation SPU is one output
engine among several**: playback follows the selected output driver. The sections below are grouped by
format for reading; the order is not a default or a priority.

One folder, two kinds of truth: **facts** (format and hardware references, which do not rot) and
**state** (what is done and open, which does). This file is the taxonomy that tells them apart.
It lists every document once, with a status stamp. If a document is missing here, add it in the
same change that creates it — an index that lags is worse than no index, because it is trusted.

## Start here

- **[STATE.md](STATE.md)** — where the project is right now. Its first sections are the current
  state; `git log` is authoritative for the commit. **If a document disagrees with STATE.md about
  what is current, STATE.md wins. If it disagrees about a measurement, the measurement's own
  document wins.**
- **[driver-status.md](driver-status.md)** — the bilingual driver-status list the app shows in
  Help ▸ Driver Status. Editable data, not code: edit and restart, no rebuild.
- **[releases/](releases/)** — what each shipped version contains (0.8.0 … 0.8.9).
- **[158-hub-is-the-editor-decision.md](158-hub-is-the-editor-decision.md)**,
  **[159-phase2-hub-live-document-plan.md](159-phase2-hub-live-document-plan.md)** and
  **[189-central-format-playback-design-2026-11-13.md](189-central-format-playback-design-2026-11-13.md)** — the
  edit-model decision and the central-format/playback design of record: the neutral hub is the one central
  document, input drivers are adapters into it, and the selected output driver relays from it — playback to that
  driver's own playback engine, not to the PlayStation layer (docs/189). **SHIPPED 2026-11-15:** every input family
  projects into the hub (including Lufia/Lufia II, whose old named-refusal row is gone) and the hub plan is what sounds
  through each selected output driver's own engine — the six S-DSP families render natively, the PS1 native anchors are
  proven note-for-note equal to the plan, and the **NES 2A03 renderer is live** (a real NES import declares and runs
  `NES 2A03 APU` with `declared == running`). When a project's stored hub diverges from the document it is authoritative
  for BOTH engines. **The WRITER half consumes the hub too:** PS1 writers bake `hub::realizePsxSequence` (named
  approximations for what the target cannot express), and the **SD2, Suzuki (sd3/smrpg) and Lufia (lufia1/lufia2)
  re-encoders are live** for edited songs — all measured, all re-decoded in tests — while every unedited same-driver
  export keeps the **byte-exact native snapshot** (verbatim-first). The EDITOR half is live via hub-backed
  views/undo/rack but not every gesture is hub-first yet. **Named limits that remain:** each engine reports its own approximations (e.g. SPU2 core-1 voice
  routing, SPU2/N64 ADSR tables); no P5 engine is unbuilt - the N64 RSP engine is LIVE (docs/189 189.18: native
  VADPCM material, 16-voice pool, AL aux bus, gate-proven on a real SM64 import), the NATIVE SPU2 engine is LIVE
  (docs/189 189.20: bank material + the measured SPU2 reverb, gate-proven on a real FFX PSF2), the SOFTWARE MIXER is live for IT/NDS
  targets (docs/189 189.17), and the SNES native-S-DSP pitch defect found by the user on 2026-11-15 is fixed and audited
  per family against the preview Player timeline (docs/189 189.19); the Lufia adapter
  now projects the `$F6` detune and Lufia II vibrato LFO from measured laws (tremolo and the L1 buggy ADSR commands remain named); **the Song List preview now runs the same hub plan and renderer as the sequencer** for .spc rows (Lufia/N-SPC/Suzuki/SNES-AKAO; docs/189 189.23) and for N64/NES/IT/FFX rows, with the N-SPC sound-effect fixed tempo carried on the model (docs/189 189.24); the Player is limited to PS1/NDS sessions and the named no-tempo fallback, and SNES ROM-mode previews match their session (no SPC material on either side) (docs/189 §189.9/§189.14/§189.15/§189.17/§189.18/§189.19/§189.23 say exactly what is and is not).
- **[archive/](archive/)** — historical round logs, plans and resumes, plus the Phase 0 dossier,
  decision log and verification log that used to live in this file
  ([archive/README-pre-taxonomy-2026-11-07.md](archive/README-pre-taxonomy-2026-11-07.md)).
  Evidence of what was tried — never current state.
- **[../AGENTS.md](../AGENTS.md)** — workspace rules: how to verify, commit, search, what not to do.

## The trust rules

1. **A document's status sentences are true as of its own date**, not today. Every round doc
   carries its date; read it as history unless it is stamped otherwise below.
2. **Round records never update.** Corrections land in the reference doc they contradict, dated in
   place (docs/10 is the precedent). A round record stays exactly as it was written.
3. **"superseded by N" means read N instead**; the old doc remains as evidence of what was believed.
4. **New documents take the next free number** and get a row here in the same commit.
5. Status stamps: **reference** = format/hardware facts that stay true; **spec** = design of
   record for a shipped feature; **plan** = forward-looking, check STATE.md before acting;
   **round** = what one work round did (historical by nature); **audit** = point-in-time audit.

## Format and driver references — trust these

### AKAO PlayStation (PS1)
| Doc | What it is |
|---|---|
| [02](02-formats-psf-akao.md) | PSF container + AKAO sequence format knowledge base, opcode tables |
| [10](10-akao-driver.md) | FF7 AKAO driver behaviour, measured; corrections dated in place |
| [61](61-ff8-akao-driver-reference.md) / [62](62-ff8-bank-and-sample-format.md) / [63](63-ff8-sequence-opcodes-and-effects.md) / [64](64-ff8-driver-code-map.md) / [66](66-ff8-external-references.md) | FF8: driver reference, bank/sample format, opcodes + effects, code map, external citations |
| [69](69-ff9-psf-and-container.md) / [70](70-ff9-driver-code-map.md) / [71](71-ff9-sequence-format.md) / [72](72-ff9-instrument-and-bank-format.md) / [73](73-ff9-external-references.md) | FF9: PSF container/VMAs, driver code map, sequence language + corpus census, instruments/banks, external refs |
| [78](78-ff8-dynamic-channel-allocation.md) / [96](96-ff9-dynamic-channel-allocation.md) | The FF8 / FF9 voice allocators, decoded instruction-by-instruction |
| [79](79-ff8-drum-instrument-pan-reverb.md) | FF8 drum records: per-key attenuation, pan, reverb-on — the driver consumes all three |
| [109](109-v3-modulation-slide-slur.md) | FF9 VERSION_3_2 modulation, slide and slur, measured on the real driver |

### N-SPC (Super Nintendo SPC700, Nintendo family)
| Doc | What it is |
|---|---|
| [132](132-nsnes-input-output.md) | The N-SPC family (SMW / SMAS / ActRaiser): format, input decoder, output writer |

### AKAO SNES
| Doc | What it is |
|---|---|
| [24](24-ff4-snes-akao-reference.md) | AKAO SNES V1 (FF4/FF2) verified reference |
| [27](27-ff4-volume-envelopes.md) / [45](45-snes-ff4-gain-envelopes.md) | FF4 GAIN envelopes, and the S-DSP GAIN hardware law measured off Mesen |
| [44](44-ff5-snes-akao-reference.md) / [58](58-ff5-delays-pitch-speed-modulators-measured.md) | AKAO SNES V3 (FF5) reference; FF5 modulator timing laws measured off the cartridge |
| [46](46-snes-psx-adsr-conversion.md) | SNES vs PS1 ADSR specification and cross-platform conversion |
| [49](49-ff6-snes-akao-reference.md) / [50](50-ff6-effects-specification.md) / [55](55-ff6-slurs-versus-ff7-slurs.md) | AKAO SNES V4 (FF6) reference, effects census, slurs vs FF7 |
| [94](94-chrono-trigger-v4ct-driver.md) | Chrono Trigger's V4-CT variant, measured |
| [133](133-akao-snes-v3-sd2.md) / [134](134-suzukisnes.md) / [137](137-radical-dreamers.md) | SD2 (V3-SD2), the Suzuki family (SD3/SMRPG), Radical Dreamers (V4-BSGAME) |
| [128](128-snes-noise-clock.md) / [131](131-sfx-sample-loops.md) | SNES noise clock law; SFX sample loops, measured resident sets |
| [48](48-snes-oracle-trace.md) | The repeatable Mesen SNES oracle recipe and its trace traps |

### NES / 2A03
| Doc | What it is |
|---|---|
| [35](35-nes-2a03-apu-baseline.md) | 2A03 APU baseline in this repo's vocabulary |
| [36](36-ff1-nes-music-format.md) / [37](37-ff2-nes-music-format.md) / [38](38-ff3-nes-music-format.md) | FF1/FF2/FF3 NES engine formats and modulators, from disassembly |
| [39](39-ff-nes-to-akao-conversion.md) / [41](41-nes-song-names.md) | NES→AKAO conversion guide; evidence-based song names |

### PSX non-AKAO inputs (Sony SEQ+VAB, TOSE SNTp)
| Doc | What it is |
|---|---|
| [100](100-psx-ff5-sony-seq-vab.md) / [101](101-psx-ff1-ff2-origins.md) | FF5 PSX and FF Origins over the Sony SEQ+VAB corpora, measured |
| [102](102-psx-ff6-ct-tose-format.md) / [103](103-psx-ff6-ct-corpus-and-validation.md) | TOSE SNTp format; FF6/CT PSX corpus census + SPU-trace validation |
| [104](104-psx-to-ff9-conversion.md) / [110](110-psx-modulation-pitch-slur.md) / [113](113-tose-reverb-presets.md) | PSX→FF9 conversion mapping; PSX modulation/pitch/slur laws; TOSE reverb presets |
| [105](105-psx-external-references-and-coverage.md) / [106](106-psx-input-research-overview.md) | PSX external references + coverage; the four-corpora research overview |

### Other systems
| Doc | What it is |
|---|---|
| [118](118-smd-wds-fft-engine.md) / [119](119-xg-input-driver.md) | Xenogears' Square SMD/WDS engine; the XG input driver |
| [121](121-nds-nitro-2sf-format.md) | NDS / Nitro 2SF: container, SDAT, SSEQ, banks |
| [123](123-ffx-square-ps2-format.md) | The FFX / Square PS2 format research (the PS2 plan is docs/122, under Plans) |
| [138](138-impulse-tracker.md) / [139](139-it-container.md) / [140](140-it-import.md) / [141](141-it-export.md) / [142](142-it-bank.md) | Impulse Tracker: the driver, container, import, export, bank |

### Nintendo 64 (EAD MML / Audioseq)
| Doc | What it is |
|---|---|
| [165](165-n64-sm64-mml-format.md) | Super Mario 64 Audioseq/Music-Macro-Language reference: ROM locating, four script contexts, every opcode with operand widths, sound-bank ctl/tbl layouts, VADPCM decode + test vectors, opcode census. Dated corrections from the 2026-11-09 implementation round are in place at the claims they contradict: `gBankSetsData`'s payload is **160 B** in a 256-byte allocated span (96 B padding), and the `.ctl`/`.tbl` asset lengths include **64/16 trailing pad bytes** a record tiler must allow |
| [166](166-n64-oot-mm-mml-format.md) | Ocarina of Time / Majora's Mask Audioseq reference: AudioTable/Audiobank/Audiotable walk, every opcode + widths, enumerated OoT/MM/SM64 deltas, soundfont/samplebank layouts, VADPCM + test vectors, full OoT census. Dated corrections (2026-11-09): the §5-row vs §6.2 per-dialect command arithmetic (OoT 48+52+19=119, MM 49+61+21=131), the inline bit-packed **layer index >= 4 folds to layer 0**, **channel state persists across a restart**, and the three real soundfont laws (**inline pointer array**, **`loop == 0` = one-shot**, **ragged `Sample.size`**) |
| [170](170-n64-rom-extraction-and-census.md) | N64 ROM extraction route (both fixtures/versions), the opcode census of every SM64 and OoT sequence, bank/instrument/sample censuses, SFX inventory |

### Cross-driver and product
| Doc | What it is |
|---|---|
| [01](01-scope-and-requirements.md) / [03](03-architecture.md) / [04](04-verification-and-testing.md) / [06](06-risks-legal-and-open-questions.md) | Scope, architecture, verification doctrine, risks/legal |
| [08](08-playback-fidelity.md) | Measured census of what playback simulates vs the real player |
| [77](77-driver-effect-matrix.md) | Every sound command across the nine drivers it covers, every cell traced |
| [82](82-lfo-oracle.md) | Every AKAO modulator measured per driver: operands, waveforms, composition |
| [84](84-writing-a-driver.md) → superseded by the [driver kit](../library/drivers/README.md) / [20](20-diagnostic-tools.md) | The old contributor guide (kept for history); the oracle and tool inventory |
| [146](146-self-update.md) | The self-updater and how a new build installs over this one |
| [169](169-n64-usf-oracle.md) | The dev-only N64 USF oracle: a recompiled lazyusf player with headless JSON state dumps and a 9-tool MCP stdio server, its measured HLE-vs-RSP fidelity, licences and limits — scratch/GPL, never committed or linked into the product |

## Specs and design records — current
| Doc | What it is |
|---|---|
| [09](09-editor-ui.md) / [19](19-ui-spec.md) | Editor UI design of record; the user's own UI requirements (authoritative) |
| [12](12-instrument-sample-model.md) → superseded by [81](81-instrument-standard.md) | Instrument/sample model: read 81 (the FF8/FF9 standard + capability table) |
| [68](68-ff8-input-driver.md) / [104](104-psx-to-ff9-conversion.md) | FF8 input driver contract; the PSX→FF9 conversion mapping |
| [83](83-output-drivers-and-plugins.md) / [87](87-ff4-6-spc-output.md) | The output-driver plugin contract; the FF4/5/6 SPC output design |
| [89](89-hex-viewer.md) / [91](91-volume-tab-typed-level-nodes.md) / [93](93-effect-lane-typed-nodes-volume-modulation.md) | Hex viewer; volume-tab typed level nodes; the shared typed-node vocabulary |
| [14](14-mml-view.md) / [149](149-score-view-and-effect-notation.md) | The MML view; the Score view design and where effects go |
| [153](153-midi-import-optimizations.md) / [160](160-midi-patch-catalogue.md) / [155](155-project-file-8ct-v1-design.md) | MIDI import 2.0 decisions; the MIDI patch catalogue (GM programs resolved through the output driver's instrument list, the modal's Sound library row); the `.8CT` project file v1 design |
| [158](158-hub-is-the-editor-decision.md) / [159](159-phase2-hub-live-document-plan.md) / [120](120-universal-hub-project-and-batch-plan.md) | The hub-as-editor decision and Phase 2 plan; docs/120 is the original hub plan (edit model superseded by 158) |
| [drivers/](../library/drivers/README.md) | **The driver kit** — how to write an input or output driver for people and for LLMs: the pipeline, the integration checklist (catalogue row, adapter, locales, status, tests), the normative standards S-xx / S-IN-xx / S-OUT-xx each with the incident that taught it, the fact-sheet / research-protocol / conformance-receipt templates, and the library-linked instrument-catalogue format (`drivers/instruments.md`). Supersedes [84](84-writing-a-driver.md); [185](185-driver-kit.md) is its moved-from stub |
| [167](167-n64-import-design.md) | The N64 MML/Audioseq import design: canonical-model route, codec/n64 interfaces, exact insertion points, hub lane mapping with named gaps, bank transcode reusing the NDS/Play helpers, player gaps, SFX + ROM import, fixture strategy, honest export story |

## Plans — historical, check STATE.md before acting
| Doc | What it is |
|---|---|
| [05](05-roadmap-and-milestones.md) / [07](07-localization.md) | The original milestone plan (per-milestone status as recorded); the localization plan |
| [23](23-snes-akao-v1-reverse-engineering.md) | The closed FF4/FF2 reverse-engineering roadmap → superseded by [24](24-ff4-snes-akao-reference.md) |
| [40](40-ff-nes-import-plan.md) / [74](74-ff9-input-implementation-plan.md) | The NES import plan (executed); the FF9 input plan (executed) |
| [122](122-ps2-spu2-support-plan.md) | PS2/SPU2, executed through P5 (see also [144](144-ffx-ps2-support.md)) |
| [154](154-neutral-hub-h1-spike.md) / [156](156-hub-h2-planner-schedule.md) | Hub H1 spike (research); the H2+ schedule → superseded by [158](158-hub-is-the-editor-decision.md)/[159](159-phase2-hub-live-document-plan.md) |
| [168](168-n64-implementation-plan.md) | The N64 MML/Audioseq implementation plan: increments N0–N7 with files, LOC, rounds and falsifiable acceptance; OoT/MM/MusyX/output-to-N64 estimates; byte-exact re-encode not claimed. **N0–N7 are executed (2026-11-09); docs/171 records the following user-report round (USF sets, the 0xA1 bake, the loop fallback, the cleanroom engine reverb)**; the file/LOC/round estimates are the plan's |

## Round records and audits — historical evidence, never current state
| Doc | What it is |
|---|---|
| [161](161-edit-while-playing-seam.md) / [162](162-edit-continuity.md) / [163](163-double-render-regression.md) | The edit seam (2026-11-08): the click on every note/effect edit was the Player reload stopping the audio device; its follow-up — the rebuilt Player's silence until the next note, fixed by handing the live voices/reverb/modulation over at the edit; and 163 — the double-render regression that shipped inside 162's handover build (2x speed and clicking), why every seam check missed it, and the absolute speed assertion that now catches it |
| [164](164-driver-list-release-order.md) | The driver dropdowns are release-ordered and read "<system> - <game>" (2026-11-08, the user's request): `config::kDrivers` grouped NES → SFC/SNES → PSX → PS2 → NDS → PC and by first release inside each group, the dates it was derived from, the one `driverPickerLabel`/`outputWritersInCatalogueOrder` pair every picker uses, id-based preselection, the two new registry static asserts, and the `--selftest-ui` + popup-photo evidence |
| [171](171-n64-usf-and-reverb-round.md) | The 2026-11-10 N64 user-report round: a folder of miniUSFs is one source (USF sparse-ROM/save-state parser, tag titles, companion-ROM table-aligned set), the wrong-sample fixes (the missing 0xA1 ProgramChange bake and the loop-plan fallback that had dropped 39 of Title Theme's 82 uses), the N64 Songs-tab preview and list-surfacing fixes, and the cleanroom simulation of the SM64/Zelda64 engine reverb wired into playback; measured evidence, open items (the −12 dB Player volume-unity defect, drum attack character, Kokiri USF bytes) |
| [173](173-n64-driver-audit.md) | The 2026-11-10 N64 driver audit against the USF oracle (the 3:20AM round): every pitch bend was dropped on import (Lon Lon Ranch: 3,135 commands, oracle sweeps of 700–1400 cents) and now rides the Player's persistent 0xC0+0xD8 registers with an exact export round-trip; the corpus sweep found portamento is the dominant SFX pitch command (1,229 sites vs 6 bends — the real "bad sample rates" shape) and its glide-ins are carried by the decomp speed law; the envelope fit gained per-segment measured ratios, the silence-floor mapping and near-silence fade ramps, with the SPU's ramp-then-hold ceiling named; `psfinfo --n64-sfx` decodes and renders one catalogue row |
| [174](174-n64-sfx-gates-and-volume-scale.md) | The 2026-11-10 N64 round 2 (the user's "SFX still cut short, notation too short, Mario volumes too sensitive"): the oracle ruled OUT the velocity, gate and tempo laws (all proven equal to the decomp) and the real defects were the delay-0 note gates (the engine derives them from the sample; the mapper now takes the bank-resolved PCM length through the bake plan, and the Zelda SFX engine path builds its bank before the map) and the ignored third volume multiplicand (0xE0 volexp/setvolscale, value/128, now folded exactly); Lon Lon's intro -21..-30 dB -> -2.9..-13.5 dB; new audit seams `--n64-notes` and `--n64-render`'s solo track; SM64's flat dynamics (drum attack + release tails) is the measured next round |
| [176](176-n64-input-driver-audit-2026-11-12.md) | The 2026-11-12 N64 input-driver audit (the user's six ear reports): the End Credits "wrong samples" defect was the set image carrying NO blob names, so the driver route read the neighbouring sequence's soundfont (22 songs; fixed by recovering the table id from the AudioTables descriptor, 126/147 -> 147/147 uses on font [33]); the Instruments tab showed the FF7 catalogue over N64 songs (now the N64 bank's own program/drum rows); one `.miniusf` no longer opens the whole folder; ROM-route rows are titled by the USF rip with the seq name as secondary text; the PSX loop placement gained a general integer-block rate law (End Credits 133 -> 13 snapped uses, residual 47 -> 4 cents) with the ADPCM predictor-reset residue named open; the release ladder was fitted at the wrong level (short by the sustain level) and now matches the oracle on End Credits A at 0.65 s vs 0.68-0.70 s. Also records the USF-oracle MCP going live as a tool and the measured loading-speed regression and its fix |
| [177](177-io-driver-export-cache-2026-11-12.md) | The 2026-11-12 io-driver round (the user's export/cache commission): six output writers (actraiser/actraiser2/smw/sd2/sd3/smrpg) wrote NO file because the export dispatch asked the AKAO version family a writer question — the predicate `isSnesWriterDriverId` had drifted behind the catalogue (fixed; the N-SPC writers also needed the LANDED decode, not the bridged playback copy, with the Suzuki boundary measured); the FFX export was silently renamed `.minipsf2` -> `.psf`; the FF8 export copied the SONG beside itself as its `_lib` companion; every refused CLI run crash-exited 0xC0000409 (the MCP listener outlived main on early returns); and all fifteen load-cache stores now ASK (the local-library cache question, with the fuller-cache warning on a one-song load) |
| [178](178-n64-quality-mm-and-no-gates.md) | The 2026-11-12 N64 round 3 (the user's "The Last Battle has low quality samples", "Majora's Mask doesn't load", and "remove the gates: allow joeblow 64 if it supports the same music system"): the low-quality regression was docs/176's loop planner ranking by smallest output — the rate-band FLOOR, 0.70x source — compounded by a slot key that carried the tuning so one Last Battle sample was encoded 13 times and the ARAM ladder stored every row at 38%; fixed quality-first and ARAM-aware (Last Battle centroid 372 -> 674 Hz, oracle 707, pre-audit 677; stored rates 10/15 exactly source; ARAM 85% with no degradation). Majora's Mask now opens both ways: the MM dmadata's 17 zero-fill rows no longer abort the walk (1552 entries, 123 real sequences decode 123/123, playable bank built) and the MM USF selector is the save-state dword at 0x2004C4 (117/118 rows, the 118th a control stub refused by name). The ROM title gate is gone: both music systems are tried structurally, so a synthetic "JOEBLOW 64" cartridge of either system opens (35 / 109 rows) where the old build refused it; pinned by `tests/n64_dispatch` |
| [180](180-zelda-theme-psf-export-2026-11-12.md) | The 2026-11-12 Zelda's Theme PSF-export round (the user's "notation wrong, not using the samples from Zelda 64, sequence jumbled"): their exported .psf was the FF8 self-contained compose — measured on reopen it carries FF8's OWN library bank (37 samples/393232 bytes) while the FF9 target embeds the song's own converted collection (byte-identical to the N64 transcode); the USF-oracle A/B (onset matching 67/84) kept the phrase structure with the 254-gate ladder rounding named as the jumble; fixes: the ff9 engine store is now the user's own container (ff9.psf, with silent migration of the raw store) so FF9 exports compose with no base picker, FF8 foreign-source exports NAME the instrument trade (en+ja), and the no-base refusal says what to pick |
| [181](181-n64-sfx-voice-length-2026-11-12.md) | The 2026-11-12 N64 voice-length round (the user's "voice playback length is being truncated again" for Zelda 64 and Majora's Mask): docs/178's tuning dedupe changed `N64TranscodedSample::sourceRateHz` to the constant 32000 Hz storage base and folded the TunedSample tuning into the articulation, but both gate laws (the docs/171 font-SFX one-shot gate and the docs/174 delay-0 sample-length gate) still divided by it — so every tuned row's document was short by its tuning (OoT FONT_SFX_1_023: 2.17 s instead of 5.4794 s, 211 ticks instead of docs/171's 529; MM FONT_SFX_1_023: 65 instead of 127; OoT voice row 25 instead of 41). Fixed to divide by the articulation's key-39 playback rate (encoded rate x tuning) and to key the bake's sample-seconds map by the model program (a drum program is 128+, so it could never hit). Tests now compute the law independently and pin 529/127 with the storage-base reads 211/65 as falsifiers; `--selftest-n64` carries a shipped-path voice-length line. The same round's follow-ups: the Song Info pane badged an N64 session "PS1 SPU / PlayStation 1" (the badge branch knew SNES and PS2 only, so the registry's "N64" chip word fell through; now "N64 RSP / Nintendo 64", pinned by `gate_song_info`'s fixture-free N64 check) and the N64 open NEVER asked the local-library cache question because `adoptN64Source` tested `loaded.set.bytes` after `std::move` had emptied it (now asks with `n64Set_.bytes`; `--selftest-n64` prints the answer, and `AKSEQ_LIBRARY_DIR` lets a check verify the store in a scratch library instead of the user's cache) |
| [186](186-usf-picked-file-identity-2026-11-12.md) | The 2026-11-12 USF picked-file round (the user's `Load failed: … '06 Kokiri Forest' names sequence -1, which the companion ROM's set does not carry` and "why are the USFs relying on the N64 rom to play?"): the miniUSF's selector resolves the song's sequence id BEFORE the sparse-ROM carry check, but `inspectUsfSong`/`scanUsfFolder` dropped that identity on a missing-bytes refusal (a failed `Result` carries no value), so a picked `.miniusf` saw ordinal -1 and the message blamed the ROM. Fixed by extracting `resolveSongSelection` (selector → id → blob ordinal → ROM span) and keeping the resolved identity on refusal: Kokiri Forest now names id 60 / ordinal 60, a picked `.miniusf` opens as ONE song, Kokiri opens (its bytes are the companion ROM's copy, provenance NAMED), and the folder lists all 109 rows instead of silently skipping one. Also records the measured answer to the ROM question: sparse OoT USFs carry 108/109 songs' bytes and only a partial Audiobank, so the ROM is the sound LIBRARY (optional for opening — the no-ROM route plays with a named degraded bank), never the song's identity |
| [182](182-lufia-effect-tabs-2026-11-12.md) | The 2026-11-12 Lufia (Neverland SPC700) effect-tab round (the user's "There are FF7 tabs in this driver too, crossfade? Sample Offset? ... some misfiring opcodes"): a Lufia document's `Event::opcode` is the Neverland driver's own byte, so short notes (`0x80|note`, e.g. `0xC4`) read as `NoiseOn`, `$F2` pan as ProgramChangeNoAttack ("Sample Offset") and `$F4/$F5/$F6/$F7` as the overlay/crossfade opcodes. Adds a driver-aware Lufia dialect to `effectLanes`/`effectRack`/`effectEventOffsets` (Volume `$F1`, Pan `$F2`, Echo `$FF 03/04`, Pitch `$F6`, and L2's `$F0`/`$FF 15/16` vibrato/tremolo only; never Crossfade/SampleOffset/Slur/Legato/Sustaining/Sustain/Noise/Velocity/ADSR) and refuses the AKAO walks in the node/level/slur/loop consumers. Measured 15,061 FAIL lines before, PASS over 35 L1 + 63 L2 / 697 tracks after; the one remaining ui/ hole (lane drag on a source-byte document) is named |
| [183](183-lufia-oracle-2026-11-12.md) | The 2026-11-12 Lufia 1/2 driver oracle round (docs-only, spcplay-verified): the song-start echo-init law for both Neverland drivers (L1 `$1664-$16C2` + service `$1FAD`, EDL 4 / EFB 0x30 / EVOL 0x40 / MVOL 0x48 / FIR preset 3 / EON = 0xFF minus every bit-7 header entry; L2 `$42C4` owns header+`$19` EDL, ESA, FIR preset 0, MVOL 0x70, EON 0, per-tick EVOL from `$08C5/$08C6 × $08CA`), the percussion lookup's transposed-note law with an injected-transpose hardware A/B, the whole-corpus opcode census (no noise/NON/PMON subop anywhere), and the `27 Underground Market.spc` whole-driver −0x12 relocation; corrections to docs/179 listed in its §7 |
| [184](184-mapping-every-driver-2026-11-12.md) | The 2026-11-12 "EVERY input driver to EVERY output driver" round (the user's mapping commission, Impulse Tracker's output excepted): `targetBankForMapping` only built ff4/ff5/ff6 and answered "not a SNES writer" for the other fifteen writers, so a new `ui/target_library` resolver gives EVERY registered output driver its own target bank from the loaded document, the local library cache or the app's game-data folders (a NAMED refusal otherwise, never an FF7 listing); `buildFf8ResidentBank` makes the cached `ff8.psflib` yield its 30 resident global instruments (no song overlay needed); the modal is offered from every load tail and every driver change through one decision helper, with "Convert Original" shown only for the SNES writers; source rows fall back to the bridged playback model (N-SPC/Suzuki/Lufia landed models carry no `0xA1`) and the FF7 target gains its catalogue GM join. Evidence: `--selftest-mapping-matrix` — **456 pairs: 415 mapped, 18 same-system skips, 23 IT exceptions, 0 skipped, 0 failed**, across 24 input sources and all 19 writers; `tests/target_library` 138 checks, `tests/ff8_library` 299 checks; every `--selftest-*` row green |
| [186](186-lufia-echo-drums-2026-11-12.md) | The 2026-11-12 Lufia playback fixes (the user's "some drums are not playing / wrong samples on some crash cymbals", "echo is missing on Lufia 1", "Lufia 2 needs its driver settings"): the echo state is now decoded from the drivers' ARAM shadows instead of the `.spc`'s pre-service captured S-DSP registers (captured EON 0 in 30/35 L1 and EVOL 0 in 60+/63 L2 snapshots — that was the missing echo), the bridge carries EVOL L/R + MVOL scaling and clears the routing bit on `FF 04`, Lufia 1 percussion misses are silent as on hardware (39 stray-program hits removed from "Journey's End"), Lufia 2's EDL/EFB/FIR/MVOL/EVOL settings are carried, and `27 Underground Market.spc`'s −0x12 relocated tables are read correctly. Pins in `tests/lufia_spc.cpp`; echo law measured on spcplay (−10.9 dB full-vs-dry, our added return −8.6…−12.3 dB/s) |
| [187](187-n64-reverb-data-and-virtual-channels-2026-11-12.md) | The 2026-11-12 late N64 round (the user's three questions): the Song Info DSP Reverb card's N64 `—` rows are now the engine's real reverb data — the preset the Player runs (named, with the decompiled table as tooltip), its delay line (`96.0 ms / 3072 samples @ 32000 Hz` for the Zelda64 default unit), its stereo-16-bit ring buffer (`12.0 KiB`), and the algorithm facts plus what the SONG's own stream carries (per-channel sends; the stream has the sends, the game's session tables have the room); the open-preview note's "Playable. 16 hardware channels; AKAO N64 MML (AUDIOSEQ)" is fixed to "16 software channels over 2 hardware output channels; N64 MML (AUDIOSEQ)" (no AKAO prefix for non-AKAO generations; the N64/IT rows are software mixers per the registry's new `driverChannelsAreSoftware`); and the virtual-channel answer is recorded: 16 channels × 4 layers = 64 lanes per sequence player, with 3 players in SM64 (note pool 16) and 4 in OoT / 5 in MM (note pool 24), while the N64 writer's output ceiling is 16 tracks |
| [188](188-playback-psx-coupling-2026-11-12.md) | CONFIRMATION for the playback-architecture session (the user's 2026-11-12 direction, 2026-11-12 clarification on memory limits): the pre-2026-11-12 playback architecture that routed all playback through the PlayStation layer (docs/189 replaced it with per-output-driver engines; this file is kept as the dated defect confirmation) — M1 samples re-encoded to PSX ADPCM into SPU ARAM, M2 the PS1 24-voice mix model, M3 reverb as a per-SOURCE branch inside the Player, M4 one `budget` field serving both source capacity and playback limit (so the N64 card says "N64 SAMPLE MEMORY (ARAM)" over the PSX's 512 KiB), M5 no output-driver selection between canonical model and Player; the export side is already output-driver-selected (M6). The file records what the code does, where each assumption is encoded, what reads it, and what was/was not verified. It deliberately proposes no design: the rework session leads |
| [189](189-central-format-playback-design-2026-11-13.md) | **DESIGN OF RECORD + execution log** for the central-format/playback rework (the lead session's answer to docs/188, implementing docs/120 §120.3 + docs/158 §158.9): D189-1…D189-8 (the neutral hub is the one central model; playback is the OUTPUT driver's playback engine; one `play::Renderer` per engine; source sample encodings kept until an engine decodes them; two budgets with two owners; an unbuilt engine is a NAMED PSX fallback never a silent relabel; reverb/echo is an output stage; the native byte-exact anchor and fidelity laws do not move), plus the target architecture, the per-output-driver coverage matrix, phases P0–P6 with falsifiable acceptance, the docs/188 §188.3 non-regression ledger, and the running execution log §189.7 |
| [190](190-n64-it-virtual-voices-release-tails-2026-11-13.md) | The 2026-11-13 follow-up to docs/187 (the user's "we need to support it saying how many virtual voices can play at once" and "more than one sound (ie: the ADSR release) on the same channel"): the measured engine capability (N64 note pools 16 SM64 / 24 OoT+MM with release overlap proven in the decompiled seqplayer — a new note decays the previous one and allocates a further note from the pool; IT 64 channels / up to 256 virtual voices via NNA note-off), the target-driver note now stating `16-24 VIRTUAL VOICES (THE GAME'S NOTE POOL)` / `UP TO 256 VIRTUAL VOICES` (en+ja, pinned by `tests/n64_output.cpp`), and the requirement recorded for the active playback rework's P4/P5 renderers, where the release-tail playback lands (the in-app clicks today come from the PSX fallback's one-track/one-voice retrigger) |
| [192](192-convert-original-source-only-2026-11-13.md) | The 2026-11-13 "Convert Original missing for games without a writer" round (the user's "for games that support certain drivers but don't have a target output driver only allow for 'arrangements' ... so xenogear songs when loaded have FF9 samples"): one shared rule for which writer can carry a KEPT source bank (ff7 host-image splice / ff9 embedded collection / ffx WD bank / SNES BRR transcode; ff8, n64, `it` and the pending Lufia writers refuse by rule), `convertLoadedSongToTarget` widened to the PlayStation writers with the drum augmentation scoped to non-SNES sources, the mapping matrix's new Convert-Original arm (456 pairs, 323 convert passes, 0 failures), and the measured proof: an exported Xenogears→FF9 PSF reopens as "FF9 sample bank (21 channels, 13 programs)" — the XG bank's own samples, not FF9's library |
| [193](193-ff4-gain-tab.md) | The 2026-11-13 FF4 GAIN round (the user's "for the FF4 driver, since everything uses gain, can we get a gain tab and controls for it", corrected mid-round to "I feel like the gain is per instrument and not per note ... I just don't want to lock this in if it's not right"): **the decision and the evidence that FF4's GAIN rate is PER INSTRUMENT** — the driver writes the instrument's canonical GAIN rate at note-on (`$02E1`, docs/45 §3 measured all 22: strings/harp 3, guit/piano/cuica 17, flute/dbass/crash 13, bpianostr 10, the rest 0/hold), note-off is a fixed rate 17 unless `0xDD GainRelease` overrides it per track, and the per-note `driverExpressionDecays` the decoder records are the derived RESULT (with the docs/27 §2/§5 loader gap named). A per-note GAIN tab with editable decay nodes was built, rejected by the owner before commit, and is gone; what shipped is a **read-only per-instrument GAIN readout** in the Instruments pane: `AkaoArticulation::gainRate` filled by the FF4 bank builder, `ff4InstrumentGainRate` + the chip-law `ff4GainRateChipLawSilenceMs`, and `GAIN rate 17 · exponential decay · -60 dB about 2.65 s (fixed per instrument)` beside the instrument's fields, with the two measured-law tables' difference stated. Verification: `conversion_table` section [8] 718/0 (22 rates + readout↔ADSR grouping + law), on-screen readout on the real FF4 ROM, ui-strings en+ja; the loader gap is named as the path to real controls |
| [194](194-gamecube-jaudio-driver.md) | The 2026-11-14 GameCube/Wii JAudio research round (the user's "no better time like the present to begin supporting gamecube Zelda music", driver kit + input->Hub->Output): the measured container chain (RVZ/GCM, the headerless GameCube FST, Yaz0, RARC, and the TGC layout that embeds the Wind Waker demo - 120/120 magic probes and a byte-exact predicted end), the audio trees of Twilight Princess (168 BMS in `Audiores/Seqs/Z2SoundSeqs.arc`, 234 `.aw`, 127 streams), the Collector's Edition shells (BAA/IBNK/WSYS/ADPCM4 bank measured, sound-table rows named) and the Wind Waker demo (JaiSeq archive unpacked to 93 BMS in `gc/windwakerdemo/Seqs/`), the BMS wire model and the DECOMPILED command table (from dusklight `JASSeqParser`: note-id/gate lengths, 0x90-0x9F register-masked commands with mask-overridden widths, 0xF0/0xF1 waits, 0xFD comment labels, 0xE9/0xEC/0xDC widths), the loop-safe static-reachability census (168/168 TP documents decode with 96,015 notes, 2,713 shell notes, JAS v1 noted as its own round), the named PSX-fallback plan for the deferred DSP renderer, and s194.9's explicit statement that this family has no headless oracle so evidence is structure-before-semantics + corpus alignment, community references `[C]` only (libJAudio cross-check). |
| [195](195-gamecube-jaudio-facts.md) | The GameCube / Wii JAudio input driver's fact sheet (driver kit, docs/185 §185.5 step 2): identity (`AkaoVersion::JAudio = 47`, `InputKind::SetImage`, driver id `gc`), the hardware rows marked `[?]` where the AX voice/ARAM/track budgets are not measured (the catalogue row is `Current` since the GC DSP engine landed 2026-11-14; no surface prints a guessed number), the thirteen format-fact rows with their evidence tags (BMS bytecode, note/gate, tempo/timebase, loop back-edge, IBNK bank + ADPCM4 waves, sound-table names), the model mapping and the hub projection plan, the Part-D capability answers (source names, disc catalogue, BSC sound effects, per-note velocity, instrument model), the output/target policy (its own GC DSP engine since 2026-11-14, PS1 SPU still selectable), the synthetic-fixture and fixture-gated corpus test plan, the `Current` status decision, the named limits (envelope/reverb laws unmeasured, condition-gated opcodes, JAS v1, streams, export) and the write-scope table. |
| [196](196-wad-wiiware.md) | The 2026-11-14 WiiWare WAD increment (the user's "start supporting WAD files too please, I have just provided Mega Man 9 in the gc folder"): the installable WAD container parsed and measured on the 15,929,536-byte Mega Man 9 (USA) fixture (0x20 header, cert/ticket/TMD/content/footer at 0x40/0xA40/0xD00/0x1080/0xF1C1C0, the predicted end equal to the file size; title `00010001-57523945`, title version 1, 11 contents, boot index 10; the full 11-record content table with offsets/sizes, the DOL at content 10 and the five System-Menu shared contents, some carrying their own Home Button BRSARs); the U8 reader for the `.app` contents (148 nodes / 146 files in the main data); **MM9's audio identified structurally as Wii JAudio2, not GameCube JAudio** — `rockman9.brsar` inside that U8 (0x16CCA0, 0x3D1AC0, BRSAR 1.4: 232 SYMB symbols, 138 INFO files, 132 RSEQ sequences, 1 RBNK bank, 5 RWSD wave files, 6 RWAR wave archives, names `SEQ_STAGESELECT_S1` … `SEQ_OPENING3_NO`, `BANK_BGM`); AES-128-CBC content decryption with a CALLER-supplied common key (no key in the tree) verified 11/11 against the TMD SHA-1s, with `contentsEncrypted`/`sha1Verified` reporting instead of silent failure; the named-unsupported verdict (RSEQ/RBNK/RWSD decoders do not exist yet, so no GameCube set image is fabricated) and the next-increment order; tests: `tests/wad_codec.cpp` (known-answer AES/SHA-1, synthetic WAD/U8/BRSAR, the whole WAD→U8→BRSAR discovery chain, and the fixture-gated real-WAD table + census), `pwsh -File tools/devbuild.ps1 -Target wad_codec`, SKIP exit 3 without `AKSEQ_WAD_MM9` |
| [197](197-wii-jaudio2.md) | The 2026-11-14 Wii JAudio2 / Mega Man 9 round (the user's "ok let's try getting it to work" after ShowMiiWads decrypted the WAD): the RSEQ container and SSEQ-family decoder (132 documents, 33,071/33,845 note-exact against the user's SMF oracle, 100/110 note-set identical, 0 decode failures), the RBNK/RWAR/RWSD sample side (72-wave BGM archive, 70 PCM8 + 2 ADPCM4, 8-byte/14-sample frames, WAV oracle 8/8 exact, SF2 72/72 rates/counts), the BRSAR->HubScore/PCM importer and WJ2S envelope, the GC driver's Wii branch and the `.app`/extracted-folder Open route, with **no Wii common key** (the extracted `.app` files are already plaintext); `SEQ_STAGESELECT_S1` 117/117 notes resolve on the GC DSP engine, tests mm9_rseq/mm9_bank/mm9_import, and the named limits (RSEQ parameter commands, bank LFO/env/randomizer, velocity layers) |

| [198](198-snes-hub-pitch-law.md) | The 2026-11-14 all-SNES hub pitch-law round (the user's "ALL of the SNES drivers must be fixed. They're all broken in the same way" - Lufia, ActRaiser, SD3, SMRPG, FF4/5/6/CT): the MEASURED root cause (hub sample fields fold the PSX-ADPCM stored rate into the key for the Player's 44100-unity register while the native S-DSP engine sounds the ORIGINAL 32 kHz BRR, so every row played at S*S/(44100*32000) of the hardware register - 56000 Hz rows +11.45 st, 32000 Hz rows -4.56 st), the per-family fix (Lufia rows carry the exact driver law via new driverPitchSemitones/driverReferenceKey; the source-byte and AKAO-SNES projections declare 32000 and unfold rateTuningShift), the measured result (Departure melodic tracks +0.5..15 c from ~+1380 c; full-mix RMS within 0.2 dB of the oracle), the Lufia $F7 law (program = FIRST operand, NOT a note-grid delay - the decoded grid used to sit late; L2 flag bits above the 6-bit program; the second operand unresolved), the engine gaps (Expression lane never applied, mid-note level/pan moves, the vibrato lane now oscillating), the export validated end to end through spcplay (-2.2 c on the edited re-encode), and the open items (L2 ~6 dB quiet, Departure tr2 ~+13 st, ActRaiser/SD3/SMRPG per-family residuals) with the harness facts. |
| [11](11-open-work.md) | The open-work ledger, trimmed 2026-11-07 (completed items in archive/) |
| [11](11-open-work.md) | The open-work ledger, trimmed 2026-11-07 (completed items in archive/) |
| [21](21-akao-overlay-voice-research.md) | FF7 overlay-voice research (Anxious Heart) |
| [29](29-unconnected-signals.md) / [47](47-mcp-and-debugging.md) / [57](57-qt-612-and-ff5-vibrato.md) | Unconnected Qt signals; the MCP debugging server; Qt 6.12 runtime + FF5 vibrato |
| [31](31-ff4-per-channel-echo.md) / [32](32-master-modulation-table.md) | FF4 per-channel echo evidence; the unimplemented cross-system modulator schema |
| [43](43-nes-vibrato-specification.md) / [56](56-nes-pitch-slides.md) / [60](60-nes-high-samples-single-sample-drivers.md) / [67](67-nes-pulse-noise-volume-audit.md) | NES vibrato, pitch slides, baked high samples, volume audit |
| [51](51-ff6-multiple-loop-points.md) / [52](52-ff5-ff6-cross-driver-verification.md) / [54](54-driver-import-gates.md) / [59](59-generic-snes-sample-bank.md) | Dancing Mad loops (deferred); FF5/6 cross-verification; import-gate removal; generic SNES bank |
| [75](75-ff9-sound-library-and-sample-organization.md) / [76](76-ff9-input-driver.md) / [85](85-output-round-verification.md) / [86](86-output-targets-and-kept-tracks.md) / [88](88-driver-fidelity-and-export-fixes.md) / [90](90-ff7-to-snes-convert-and-sample-manifest.md) | FF9 sound library + input shipped; FF8/FF9 output verification; output targets; SPC fidelity fixes; FF7→SNES convert |
| [80](80-mapping-modal-output-audition.md) / [92](92-tempo-range-and-effect-switches.md) / [98](98-locale-audit.md) | Mapping-modal audition fix; tempo range + effect switches; the localization audit |
| [97](97-mcp-sfx-verification.md) / [111](111-psx-instrument-lists.md) / [112](112-psx-sntp-playback-fidelity.md) | CT SFX across two MCPs; PSX instrument lists; SNTp playback fixes |
| [107](107-psx-input-drivers-implementation.md) / [108](108-individual-spc-psf-files.md) | The four PSX input drivers shipped; individual SPC/PSF opening |
| [114](114-effect-tab-coverage.md) / [115](115-effect-tabs-adsr-pan-merge-zoom.md) / [116](116-effect-node-editing.md) / [117](117-instrument-catalog.md) | Effect-tab coverage audit; the ADSR/pan/zoom round; effect node editing; the instrument catalogue |
| [124](124-sound-effects-and-iso-collections.md) / [125](125-ff7-disc-images.md) / [126](126-nes-sound-effects.md) / [127](127-snes-sound-effects.md) | Music/SFX tabs + ISO sources; FF7 disc images; NES SFX; SNES SFX banks |
| [129](129-ff4-sfx-spc-export.md) / [130](130-chrono-trigger-sound-effects.md) / [135](135-chrono-trigger-sfx-audit.md) / [152](152-ct-sfx-audio-oracle-round.md) | FF4 SFX export; CT SFX bank; CT SFX capture audit; the whole-set CT audio oracle |
| [136](136-snes-echo-quality.md) | The SNES echo's host-rate conversion, band-limited in both modes |
| [143](143-midi-import.md) / [148](148-it-folder-preview.md) / [150](150-instrument-lists-from-every-input-driver.md) | The MIDI import overhaul; IT folder preview; instrument lists from every input driver |
| [144](144-ffx-ps2-support.md) / [157](157-open-consolidation.md) | FFX support execution; One Open consolidation |
| [145](145-flat-knobs-svg-icons-and-maestro-background.md) / [147](147-lfo-scope-performance-and-thinned-measure-numbers.md) / [151](151-sidebar-view-icons-and-white-active-tab.md) | Flat knobs + SVG icons; LFO scope paint perf; sidebar view icons |
| [179](179-lufia-snes-audio-drivers.md) | Lufia 1 (`SFC`) & Lufia II (`S2C`) SNES audio drivers — triangulated command-set research |

## Unnumbered
| Doc | What it is |
|---|---|
| [STATE.md](STATE.md) | Current state (see Start here) |
| [driver-status.md](driver-status.md) | The app's editable Help ▸ Driver Status list (data) |
| [handoff-deepseek-song-info.md](handoff-deepseek-song-info.md) | Cross-agent handoff (2026-11-07, Song Info/reverb round) — historical once consumed |

## Subfolders
- **[../library/drivers/](../library/drivers/README.md)** — the driver kit handed to a person or an LLM: entry README, standards,
  fact sheet, research protocol, conformance receipt, and the instrument-library JSON format. It lives
  in the portable library repository (`library/drivers/`, not `docs/`) because it is the contributors' folder.
- **[185](185-driver-kit.md)** — the kit's moved-from stub; keep it pointing at `../library/drivers/README.md`.
- **[audits/](audits/)** — point-in-time workspace and feature audits (frozen evidence; they name
  file states as they were when written).
- **[releases/](releases/)** — release notes for every shipped version.
- **[archive/](archive/)** — retired round logs, plans, resumes, handoffs, and the pre-taxonomy
  README (dossier + decision log + verification log).

## Numbering note (fixed 2026-11-07)
The three number collisions are resolved: `21-locale-audit` → `98-locale-audit.md`,
`82-ff9-dynamic-channel-allocation` → `96-ff9-dynamic-channel-allocation.md`,
`132-mcp-sfx-verification` → `97-mcp-sfx-verification.md`. The heavily-cited doc of each pair kept
its number (`21-akao-overlay-voice-research`, `82-lfo-oracle`, `132-nsnes-input-output`), so bare
`docs/21` / `docs/82` / `docs/132` citations in AGENTS.md, handoffs and memory stay correct.
Numbers 15, 17, 18, 22, 25, 26, 28, 30, 33, 34, 42, 53, 65 refer to documents in `archive/`; 13
and 16 are never used; 95-99 were assigned by this fix.

## Verification legend

Every factual claim in this dossier is tagged, because the difference between "the spec says" and
"I remember" is the difference between a working decoder and three weeks lost.

| Tag | Meaning |
|---|---|
| **[V]** | **Verified** against a primary source. The source is cited inline. |
| **[C]** | **Community claim** — from forums, wikis, or second-hand reports. Plausible, not authoritative. |
| **[?]** | **To verify** — an explicit open question, listed so that it is not silently assumed. |
