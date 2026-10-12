# Akao Sequencer — Phase 0 Dossier

**Status: Phase 0 (design) approved; Phase 1 well under way. Gate suite 16/16 GREEN in BOTH Release
and Debug.** M1 (container), M2 (decode), M5 (encoder, G2), M6 (SPU DSP) are complete and verified.
The editing interface (docs/09 U1–U6, and U7's meter half) is built and running.

**The decoder is complete.** The previously recorded 78.8% coverage — and then 21.2% unmodelled — was
a single bug: `0xC9 LoopUntil` was treated as the end of a track rather than a counted loop, so
everything after a counted loop was never read. Fixed; the figures are now **0 unmodelled, 90/90 songs
fully modelled, 0 unknown reachable opcodes**, with the coverage floor raised to 100% so a regression
fails a gate. That bug is why 11 of One-Winged Angel's 16 tracks stopped after ~30 bytes, and it
accounted for **+20,488 notes** across the soundtrack (75,923 → **96,411**).

**There is a working application.** `akseq.exe` opens the FF7 set, lists the songs, draws a piano roll,
**plays through the Windows audio engine with FF7's real sample bank**, edits (transpose a note or a
whole song, change a duration, undo/redo), and **exports a PSF**. Playback is verified against a wall
clock at 0.998 of real time, and export is verified by reloading the written file and diffing: only the
intended bytes change.

**Playback fidelity** (docs/08) is complete for tempo — including **every mid-song tempo change**: 16 of
the 90 songs change tempo, and they were playing at the wrong speed after the first change until the
tempo map landed. Also complete: sample looping, ADSR, volume×expression, expression and pan fades,
**drum kits** and **song looping**. Outstanding: **vibrato** (its rate has no documented unit) and
**reverb** (no reverb engine). Both are blocked on the emulator oracle, which is
built and runs the driver cleanly but **cannot yet play a song** — a MiniPSF's own overlay is pure
data, and nothing calls the driver's "start sequence" entry. See docs/08 §8.2.1.

**The interface is the one the user specified** (docs/09): an upper pane of channel rows each carrying a
zoomed-out summary of its whole track, a lower pane showing the selected region's notation (shift+click
adds more), a movable divider, per-pane zoom and scrollbars, a measure ruler, and a **transport ribbon at
the top** showing the sequence's own tempo and time signature — and the meter is **editable**, proved to
the byte: 4/4 → 3/4 changes exactly one byte, 4/4 → 6/8 exactly two, both one the edit intended.

**Localization exists** (docs/07): `locales/en.txt` and `locales/ja.txt` are the source of truth,
`tools/locgen` transcribes them, and `tests/loc_catalog.cpp` **fails when Japanese is incomplete** —
never a silent English fallback. F2 switches language in the app. 371 assertions; it caught a real
placeholder bug the first time it ran.

**Still missing:** vibrato and reverb (both blocked on the emulator oracle rather than on effort),
IME text input (which is still why the toolkit question OQ-1 is open), and the remaining status strings
still being moved into the catalog. Settings, the interface language and the tag code page are persisted.

**Editing is now length-changing.** Note insertion and deletion subdivide and merge rather than
splice, so they preserve the timeline exactly and every other event keeps its tick — verified by
round trip, where insert-then-delete returns the sequence to a bit-identical digest. That required
shifting every offset, every track offset and every branch target together, keeping the export's
source image aligned with the sequence, and carrying the shift record through undo.

Gates: **16 of 16 passing in Release and Debug** — G1, M2 decode, M2 golden digest, G2 round-trip,
decoder coverage, robustness, unit known-answers, edit undo, song layout, loc catalog, the five SPU DSP
tests, and the audio ring buffer. `tools/verify_both.ps1` runs both configurations in one command,
because a gate green in Release alone once hid an out-of-bounds read for eight rounds.

This dossier is the written plan for an application that reads, edits, plays back, and exports
Final Fantasy VII music in its original PSF/AKAO form. It exists so that the expensive,
irreversible decisions — the format understanding and the core architecture — are settled and
reviewable before a line of product code is written.

The project is explicitly a **marathon, not a race**. The plan below is therefore weighted
toward *verifiability*: every format claim we make has to be backed by a test with an independent
oracle, because a format bug that goes unnoticed early is indistinguishable from a design bug
later.

---

## How to read this dossier

| File | Contents |
|---|---|
| [01-scope-and-requirements.md](01-scope-and-requirements.md) | What we are building, what we are explicitly **not** building, and the numbered requirements |
| [02-formats-psf-akao.md](02-formats-psf-akao.md) | Everything currently known about the PSF container and the AKAO format, with confidence levels |
| [03-architecture.md](03-architecture.md) | Core layering, the document model, audio/UI boundary, localization architecture |
| [04-verification-and-testing.md](04-verification-and-testing.md) | The oracles, the acceptance gates, and the fixture policy |
| [05-roadmap-and-milestones.md](05-roadmap-and-milestones.md) | M0–M9 with explicit exit criteria and effort sizing |
| [06-risks-legal-and-open-questions.md](06-risks-legal-and-open-questions.md) | Technical risks, licensing and copyright boundaries, unresolved decisions |
| [07-localization.md](07-localization.md) | The English/Japanese plan: catalogs, fonts, layout, IME, and the PSF tag code-page bridge |
| [08-playback-fidelity.md](08-playback-fidelity.md) | What playback simulates and what it does not: a measured census of every control event, what "complete" means, and why the emulator oracle cannot answer yet |
| [09-editor-ui.md](09-editor-ui.md) | The editing interface: two panes, region blocks, transport ribbon, meter and tempo, zoom and scroll, and the milestones that build it |
| [10-akao-driver.md](10-akao-driver.md) | The FF7 AKAO driver: everything established so far |
| [11-open-work.md](11-open-work.md) | Open work — requested, in progress, and known incomplete. The largest file here; the running record |
| [12-instrument-sample-model.md](12-instrument-sample-model.md) | The instrument / sample model |
| [14-mml-view.md](14-mml-view.md) | The MML view of the sequence model, and where BRR890's compiler disagreed with our decoder |
| [15-qt-port-inventory.md](15-qt-port-inventory.md) | Every visual function in the retired `app/main.cpp`, as the port's control |
| [17-qt-migration-plan.md](17-qt-migration-plan.md) | The Qt migration plan and the running log of what each round found |
| [18-qt-defect-ledger.md](18-qt-defect-ledger.md) | The 21 inventory defects: what the port did with each |
| [19-ui-spec.md](19-ui-spec.md) | The UI spec, in the user's own words. Authoritative over any pane that disagrees |
| [20-diagnostic-tools.md](20-diagnostic-tools.md) | The oracles that live OUTSIDE this checkout (`C:\AI_Tools\` for the PSF SPU Player, `C:\AI_Work\helper_sources\` for BRR890's MML compiler), how to use them, and what they cannot prove |
| [21-akao-overlay-voice-research.md](21-akao-overlay-voice-research.md) | **Research only, no code changed.** Why `104 Anxious Heart` sounds twice as many voices as any ripper shows: the `0xF4` overlay-voice opcode, the two string articulations it layers, and the measurements |
| [21-locale-audit.md](21-locale-audit.md) | **Localization coverage audit.** Part I audit of missing strings vs code, and Part II resolution and coverage verification |
| [22-playback-correction-checklist.md](22-playback-correction-checklist.md) | **The working list for what still plays wrong.** Derived from the code, not from the older gap tables — each item marked BLOCKED / READY / VERIFY, with a suggested order |
| [23-snes-akao-v1-reverse-engineering.md](23-snes-akao-v1-reverse-engineering.md) | **SNES AKAO V1 (FF4 / FF2us) reverse engineering and roadmap.** ROM layout, complete 22-instrument sample bank, table offsets, Mesen 2 MCP integration, and multi-phase conversion checklist |
| [24-ff4-snes-akao-reference.md](24-ff4-snes-akao-reference.md) | **The verified AKAO SNES V1 reference, and why the input is an SPC rather than a hacked ROM.** The command set with operand widths read from the driver's own table, the note arithmetic, the tempo formula, the loop semantics, the measured song-index↔title table, the per-song sample manifest, and a table of the ten specific guesses the first decoder made and the evidence that kills each. §6 records how it was checked — against an independent decade-old MIDI conversion, a human MML transcription, and a second decoder reading the ROM. **Read this before touching `core/src/codec/snes/`.** |
| [25-preview-build-and-repo-size.md](25-preview-build-and-repo-size.md) | **The preview EXE, and how 34.7 MB of Qt DLLs got into the repository.** What `tools/package_dist.ps1` ships and why it drops 21 MB of DLLs nothing loads, what `git add -A` did to `dist/` while two agents shared the tree, why a "stage then commit" step is not atomic with a shared index, and what cleaning the history would cost. **Read §2 before committing anything in this tree.** |
| [26-instrument-tuning-across-games.md](26-instrument-tuning-across-games.md) | **NOTES ONLY, nothing acted upon.** The user's observation that default octaves per sample differ between the AKAO games, the two mechanisms measured side by side (FF4: one tuning byte per sample, all 22 landing on unity key 69–71; FF7: twelve base pitches per articulation, read by this repository as 52…127 with 81 of 99 at 127), the proposal for a global GM default tuning with per-game transpose offsets, and the three things that must be settled first. **§6 answers "would resampling fix the short-sample detuning?" — no, and why** (the PSX repeat address is a block address, so the grid quantises the loop's duration in the output domain), with the measured cents per instrument, what loop extension buys, and the attack-detune caveat that probably explains what the user is hearing. |
| [26-sequencer-round-resume.md](26-sequencer-round-resume.md) | **Sequencer tab: round resume.** Verified items and open items for the sequencer view |
| [27-ff4-volume-envelopes.md](27-ff4-volume-envelopes.md) | **How FF4's volume envelopes are actually programmed, read out of the driver.** FF4 has TWO envelope mechanisms: a hardware GAIN byte written only at note-on (`$02E1`) and release (`$18C0[0xDD]`, exponential decrease), and a *software* program selected by `0xDC` (pointer table `$1D00` → level programs at `$F900+`, walked one byte per pass and multiplied into the voice's volume at `$0360+x`). Includes the fade-out answer (they are the same mechanism, and `0xF2` fade-outs already convert) and the mapping rule: software programs → `0xA9` expression fades, hardware GAIN → the articulation's ADSR decay/release with sustain level 0. **This discharges the "preset table is not established anywhere here" note in `akao_snes_v1.cpp`.** §17.9.56 corrects its §2 claim that a held note does not decay: the GAIN byte *is* the note's decay, which is why `0xDD` now emits a decay to sustain level 0 as well as a release. |
| [27-one-bar-one-scale.md](27-one-bar-one-scale.md) | **One bar, one scale: done.** Verification of single scale bar across all tracks, superseding previous section |
| [28-state-of-the-sequencer-tab.md](28-state-of-the-sequencer-tab.md) | **Where the sequencer tab stands.** State of piano roll, arrangement, scrollbars, selection, and verified features |
| [29-unconnected-signals.md](29-unconnected-signals.md) | **Three signals that were declared, emitted, and never connected.** Mechanical verification script (`tools/signal_audit.py`) and resolution |
| [30-notation-bugs-resume.md](30-notation-bugs-resume.md) | **Sequencer bugs resume.** Fixes for notation row height, loop rendering, and seek verified against dist package |
| [31-ff4-per-channel-echo.md](31-ff4-per-channel-echo.md) | **FF4's echo is per CHANNEL, and why the reverb disappears in the conversion.** EON is DSP `$4D` (NOT `$3D` - `$3D` is NON; the first version of docs/24 §10 had the register columns shifted and this document corrects it), and the `0xEA`/`0xEB` handlers set and clear a per-channel bitmap that the per-frame mixer writes out, so a track's echo can change mid-song. Our converter emits FF7's global `0xC2`/`0xC3` per track while the player's reverb is one boolean, so the LAST one in tick order wins - which is the user's "reverb is not triggering for the channels that they're set to". Per-track mapping for six songs, FF4's four FIR echo presets at `$1891`, the two candidate fixes (both NOT APPLIED), and six honest unknowns. |
| [32-master-modulation-table.md](32-master-modulation-table.md) | **The cross-system modulator schema, with both sides measured.** 17 canonical fields in physical units (rate Hz, depth cents/dB/pan, delay s, shape, POLARITY with its compensation rule, SCOPE, cadence, enable/disable, inverse law), and every field tagged [M] measured / [C] code reading / [D] driver reading / [U] unverified so an unevidenced field must say UNVERIFIED. FF4's row is from the Mesen measurements (docs/24 §12-13); the FF7 row is **measured too** through the headless PSX rig - `f = 6.53 ± 0.02 / code` Hz, so the player's 6.25 is nearly right and the whole 34x "no vibrato" error is the FF4→FF7 operand copy. Also records that FF7's LFO is NOT tick-locked, that FF7 depth is a relative cents wobble while FF4's is an absolute register offset, and the rate-grid loss the schema exists to surface (FF4's 4.28 Hz cannot be expressed within 24% by FF7's integer codes). **NOT IMPLEMENTED.** |
| [33-shell-round-resume.md](33-shell-round-resume.md) | **The layer `ui/shell.h` declared and `ui/shell.cpp` did not define** — the tree compiled and did not LINK, so every check flag in `main.cpp` was unreachable. What was rebuilt (the shared `TimelineScale` and its fit, view/window persistence, the playhead follow, the unrolled-timeline build, the effect rack, the playhead overlay, the region writes, the reverb preset, the MML edit actions and sixteen checks), the **five defects** finishing it exposed — a 3px name-over-level-bar overlap, a stale Songs panel, a fit that never resolved with a 100x30 overlay, an arrangement fed the unrolled sequence so its region blocks vanished, and a silent settings-write failure — each with the measurement that found it, the verification as measured, and the open items. |
| [34-song-info-overhaul.md](34-song-info-overhaul.md) | **The Song Info tab became a readout, and the file list became a modal.** The Songs tab lost the Open/New buttons (the ribbon owns them), the 220px file list and seven sentences of hardware prose; what remains is SONG / DRIVER / HARDWARE / TIMING, with the ARAM meter carrying the over-budget state in its own fill. `SongListDialog` (880×520, wider than tall) opens when a load happens — Open→Folder, `openRom`, a command-line minipsf — with a right-hand info column: PSF tags, driver, AKAO version, tracks, tempo for files; game title, offset and length for ROM songs, parse debounced 250 ms behind the selection. No song: all five tabs hide and a new empty-state page names the way in. |
| [35-nes-2a03-apu-baseline.md](35-nes-2a03-apu-baseline.md) | **The 2A03 (NES) APU as a music system** — the hardware baseline the three Final Fantasy NES format documents build on, in this repo's AKAO vocabulary: pulse duty/triangle/noise/DMC registers and laws (incl. the `$4003` phase-reset trap, the noise period table, the DMC ±2-step counter with retention and its triangle-ducking), what clocks a NES driver (60.0988 Hz NMI), and the NES↔SNES/PSX bridge table (mono output ⇒ **no panbrello can exist**; no hardware LFO ⇒ all NES vibrato/tremolo is driver software). Evidence-tagged [V]/[D]/[C]/[U]. |
| [36-ff1-nes-music-format.md](36-ff1-nes-music-format.md) | **Final Fantasy (NES, 1987) — the complete music engine**, from Disch's disassembly (bank `$0D`) cross-checked against GilGalad75's driver rebuild: the full command set (`kL` notes, triangle-only rests, `$D0`/`$D1–$D7` jump-counted loops where the body plays **n+1 times**), the 24-entry track table decoded from ROM, six tempo length-tables, the 16×32 volume-envelope patterns (incl. the tremolo zigzags `$EC–$EF`), **no vibrato of any kind**, fixed duties, and the "PROGRAMMED BY NASIR" authorship facts. |
| [37-ff2-nes-music-format.md](37-ff2-nes-music-format.md) | **Final Fantasy II (NES, 1988) — the complete music engine**, from Quantam's spec v1.0 cross-checked against the everything8215 disassembly: the full command set (address-addressed volume+pitch envelopes, the ctrl-1 timbre byte, odd-pass loop break, global end + resume-previous-track), the tempo accumulator (ticks/s = 60·tt/75), the frame-domain envelope clocks, the FF2 tremolo written **longhand** in its volume envelopes, the period-linear vibrato depth, and two disassembly-only importer traps (the sq1-pitch/tri-volume RAM alias and the sq2-stub-jumps-into-sq1 idiom). |
| [38-ff3-nes-music-format.md](38-ff3-nes-music-format.md) | **Final Fantasy III (NES, 1990) — the complete sound engine**, from Quantam's spec v1.0 plus the everything8215 disassembly: the 5-channel format (sq1/sq2/tri/noise/**kick**), full command table, the indexed 41-volume/16-pitch envelope banks with the sustain/release adjustment semantics verified at byte level, and **the kick mechanism settled: a full-scale `$FF`→`$00` `$4011` DAC pulse pair, gated by song volume ≥ 5 — there are NO DPCM samples anywhere in the ROM**, which is why the famous drums must be recorded, not ripped. |
| [39-ff-nes-to-akao-conversion.md](39-ff-nes-to-akao-conversion.md) | **The FF NES → AKAO SNES/PSX conversion guide** (documentation only, NOT IMPLEMENTED): channel→track map, the synthesized sample bank (duty/triangle/noise/kick), where each envelope field goes (incl. the docs/27 software-envelope rule and the "convert in sequence" cases), the docs/32 modulator rows for FF1/FF2/FF3, the kick recording recipe, the loop model (edges + counts, with the n+1 normalisation) and its FF4/FF7 mappings, the timing math (1 NES tick = 2 AKAO ticks), and the loss/tally table. |
| [40-ff-nes-import-plan.md](40-ff-nes-import-plan.md) | **The FF1/2/3 import plan for this application, grounded in the user's BPS Game Boy engine** (`C:\bps_engine\snes_engine`). Ten studied sample tactics — synthesized single-cycle duty samples, per-voice-class pitch tables + explicit freq→pitch laws, runtime-compiled mutable waves, the 16×16 noise map, per-song macro banks, GAIN-stepped envelopes, the declicking/ENVX-after-KON discipline, tuning gates over "obvious fixes", per-song banks, audition/preview exports — with what carries over and what deliberately does not (the SPC700 macro VM, PMON pairs). **Phase 0 decisions RESOLVED by the user (2026-10-10)**: hybrid bank, ROM input, **the master format as the hub** (§3 lists the eight fields FF NES forces it to grow — voice kinds, procedural articulations, per-track tempo, loop edges, period-linear modulator depth, whole source envelope programs, tick-domain timing, and **noise/pitch-mod flag events for new editor effects lanes**: noise imports as a placeholder program + the AKAO-native `EC`/`ED`+`DF` noise flag, not a sample), and **no recorded assets** — the FF3 kick is synthesized in-app through the APU mixer + 90/440 Hz/14 kHz filter model (docs/39 §5). Phases 1–3 are now implemented: the registry, the three decoders with pinned per-song digests, the document-model landing, the model→target codec, and the synthesized bank the player uploads. |
| [41-nes-song-names.md](41-nes-song-names.md) | **Where an FF1/FF2/FF3 song's NAME comes from, when neither the ROM nor the NSF stores one.** The problem stated exactly (a ROM's track table holds stream addresses and the NSF header only counts songs, so naming is an *assignment*), the sources and what each is worth, and the trap that decides it: **album order is not ROM order**, so a soundtrack listing must never drive a picker's ordering. FF3's complete 65-name table is recorded from the NSF's companion `.m3u` — the one source that states each name *with its song number* — with three independent facts showing that numbering is the ROM's (`$00`–`$40`): the count matches the five segment tables (25+18+12+4+6), the last six are the tail segment's five sound effects plus a jingle, and the channel-sharing multi-part pieces appear as exactly those groups. FF1's and FF2's ROM-order names already live in docs/36 §2.1 and docs/37 §1.1; the ROM's own code asking for music by track number is the third witness to spot-check against. |
| [42-mapping-modal-rebuild.md](42-mapping-modal-rebuild.md) | **The instrument-mapping modal: what a rewrite destroyed, and how to finish the rebuild.** Transpose column, audition columns with audible preview, preview engine restoration, and clean verification. |
| [43-nes-vibrato-specification.md](43-nes-vibrato-specification.md) | **NES Vibrato Specification (FF1, FF2, FF3) & AKAO Mapping.** Hardware measurements, pitch envelope address/index models, cadence, and translation laws. |

> **The index table is complete.** If a document is added or renamed, keep it in this
> table in the same change — an index that lags is worse than no index, because it is trusted.

## Verification legend

Every factual claim in this dossier is tagged, because the difference between "the spec says" and
"I remember" is the difference between a working decoder and three weeks lost.

| Tag | Meaning |
|---|---|
| **[V]** | **Verified** against a primary source. The source is cited inline. |
| **[C]** | **Community claim** — from forums, wikis, or second-hand reports. Plausible, not authoritative. Must be confirmed against a real file or reference implementation before it is relied upon. |
| **[?]** | **To verify** — an explicit open question, listed so that it is not silently assumed. |

## Decision log

Decisions already made. Each one is binding until the user changes it.

| # | Decision | Source |
|---|---|---|
| D1 | **Phase 1 targets FF7 only.** FF8/FF9 are a later phase (same AKAO family). SPC/SNES import is a future feature, not now. | User |
| D2 | **Reuse the user-supplied FF7 psflib sample bank.** No custom sample banks and no sample-bank linker in Phase 1; new notes may use the existing instruments only. | User |
| D3 | **English and Japanese localization is a Phase 1 requirement**, built in from the start rather than retrofitted. | User |
| D4 | **Editing requires a native AKAO codec.** Emulation alone cannot support an editable piano roll, because an emulated driver cannot be seeked and register taps give no editable handle. Emulation is retained for playback, analysis, and verification. | Derived |
| D5 | **The core is chip-neutral from day one**, even though only PS1/SPU is implemented in Phase 1, because the stated roadmap reaches SNES/S-DSP. | Derived |
| D6 | **The UI shell (Flutter vs JUCE vs other) is deliberately deferred** to milestone M8 and decided on measured evidence, not preference. See the decision criteria in 03-architecture.md. | Derived |
| D7 | **Headless-first.** No UI work until the core decodes, re-encodes byte-exactly, and renders audio from the command line. | Derived |
| D8 | **A document is the canonical score model + the original source blob + a fidelity map**, not just the score. This is what makes surgical export possible. | Derived |
| D9 | **No copyrighted sample data in the repository, the binary, or CI artifacts — ever.** Engineering rules in 06-risks-legal-and-open-questions.md. | User + derived |
| D10 | **Every format claim gets an oracle-backed test.** No claim is accepted on the basis of "it looked right." | Derived |
| D11 | **Windows is the first target platform, and `core/` stays portable.** Build with CMake; no Windows-only APIs in the engine, so other platforms can be contributed later. | User |
| D12 | **The project is open source.** All dependencies are permissively licensed (zlib, MIT, ISC), so any common permissive licence is compatible. The specific licence is still open — `OQ-3`. | User |
| D13 | **The fixture set is present and complete**: 90 MiniPSF plus one `.psflib` (91 files), supplied by the user under `FF7PSF/` and **never committed** — the repository ships `tests/fixtures.manifest` (names, sizes, SHA-256) instead. | User |

## Verification log

This dossier separates recalled detail from verified detail (see the legend above). The log
records what has actually been checked — in a marathon, the expensive failure is a confident
recollection that was never checked.

| When | Checked | Result |
|---|---|---|
| Phase 0 | PSF spec v1.4 read in full | Confirmed header layout, MiniPSF overlay algorithm, tag rules, and the emulation surface. The CRC field's wording flagged as ambiguous (risk R-2) |
| Phase 0 | VGMTrans `LICENSE` read | **zlib**, not GPL as initially assumed. Commercial and closed-source use permitted. Also asserted in every AKAO source header |
| Phase 0 | VGMTrans repository tree inspected at commit `33673176917c122627d4c317b69130c4ffbdffcc` | **Corrected a fabricated filename**: `AkaoColl` is a class in `AkaoFormat.h`, not a file. Found `AkaoFormatVersion.h`, `AkaoSnes/`, `PSFFile`, `SPCFile`, and a generic sequence model. See 02-formats §2.7 |
| Phase 0 | `AkaoFormatVersion.h` and `AkaoSnesFormat.h` read | **Corrected the roadmap in both directions**: FF8/FF9 sit five AKAO versions from FF7 (harder than assumed); FF4/FF5/FF6 SNES semantics already exist upstream (easier than assumed). See 05-roadmap §5.6 |

| Phase 0 | VGMTrans `components/PSFFile.cpp` read | **Resolved U-1 and discharged risk R-2**: the CRC-32 covers the *compressed* program data, so the spec's wording is correct. Also found that `PSFFile` implements neither the `_libN` chain nor the overlay superimposition — MiniPSF loading is ours to implement, not to port |
| Phase 0 | VGMTrans `Akao/AkaoSeq.h` read | Captured the AKAO event vocabulary (~110 types), the header/track-pointer structure, the **stateful delta-time model**, and 4-deep loop nesting. Also recorded the events VGMTrans itself has not identified — the frontier for our own M4 oracle. See 02-formats §2.13 |

| Phase 0 | Reference-implementation licences checked: `psflib`, `openpsf`, `vgmstream` | All permissive — **`psflib` MIT**, **`openpsf` MIT**, **`vgmstream` ISC-style**. `psflib` is a dedicated `_lib`-chain implementation, which **corrected the M1 plan again** (from "all ours to write" to "chain is use-or-port"). See 02-formats §2.7.1. Risk R-6 downgraded |

| M1 | Container implemented; gate G1 run against the real fixture set | **G1 GREEN: 272 assertions, 0 failures, over 91 files** (90 MiniPSF + one `.psflib`). Byte-exact re-emit and re-compress round-trip for every file; `_lib` chain resolves to two members; every overlay lands inside the library address range; initial PC/SP correctly taken from the deepest library (`0x800110C0`) |
| M1 | CRC claim re-tested on the user's own files | **91/91** stored CRC-32 values match the CRC computed over the *compressed* program. U-1 is now confirmed empirically, not only against a reference implementation |
| M1 | Tag encoding examined in real files | Every one of the 90 MiniPSFs carries a non-standard **`utf8=1`** tag, so tag-text encoding is *signalled* rather than guessed. Refines 07-localization §7.8 |
| M1 | Re-compression behaviour measured on real data | Re-deflating at level 6 yields *different* sizes (e.g. 1184 → 1195 bytes), confirming that byte-identical export requires preserve-original-stream mode. Gate G1's two-mode design is validated by data, not assumption |

| M1 | Robustness gate (malformed input, §4.8) | **23 checks green.** 17 malformed-input cases each return the correct structured error code; a `_lib` cycle returns `LibDepthExceeded` instead of recursing forever; 5,000 deterministic fuzz mutants handled without crashing. Needs no fixtures, so unlike G1 it runs on any machine. Two lessons recorded in §4.8: a test that cannot build its own fixtures must fail loudly, and the platform temp directory is not reliably writable to a spawned process |

| M2 | AKAO opcode table declared from source and verified by decoding | **Gate M2 green: all 90 songs, 1244 tracks, 193,608 events, 75,923 notes; zero unknown opcodes, zero desyncs.** The table came from VGMTrans `LoadEventMap()` plus `readEvent()` operand widths, and is recorded at 02-formats §2.16. Terminations: 119 tracks at `End`, 1125 at a loop point |
| M2 | Operand interpretation corrected after a spot check | The obvious shortcut — treating every two-byte operand as a little-endian word — is **wrong** for `Vibrato`, `Tremolo`, `PanLfo`, `TimeSignature` and several fades, which pack independent single-byte fields. Operand *widths* were right (so the walk was correct), but values were misreported. The decoder now hands over raw bytes and interpretation is per opcode. Confirmed by `TimeSignature` decoding to `ticksPerBeat 48, beatsPerMeasure 4` — 48 being exactly the PPQN, i.e. 4/4 |

| M2 | Golden regression net designed around D9 | The full event stream is a **transcription of the music** — 90 songs produce **21.8 MB** of note-level text, which must never be committed. What is committed instead is `tests/decode-digest.txt`: one SHA-256 per song over its canonical serialization, ~9 KB, no musical content. **Falsified deliberately** — corrupting one hash makes the gate fail `89 matched, 1 failed` with a non-zero exit, so it is not vacuous. See 04-verification §4.6 |
| M2 | SHA-256 primitive added and checked against published vectors | `akseq::base::Sha256` verified against all five FIPS 180-4 vectors, including the one-million-character case, plus chunked-versus-one-shot agreement (where buffering bugs actually live). See `tests/unit_checks.cpp` |

| M3 | Driver disassembled from its entry point | The entry is textbook Psy-Q `__start` — BSS zero-fill, `gp` setup, `fp = sp`, then a call. **400 consecutive instructions decoded with zero unexpected**, which a wrong decode could not survive. Exactly **one** idle self-branch site in the 1.9 MB image, at `0x801B81C8` |
| M3 | HLE kernel surface enumerated from the driver itself | **54 distinct kernel functions** (21 A0, 32 B0, 1 C0), found by scanning for the syscall-stub pattern. Also revealed the `jal` target is the stub table, so the HLE contract is concrete: intercept PC at `0xA0`/`0xB0`/`0xC0`, dispatch on `$t1`, return in `$v0`. Bounds risk R-12. See 02-formats §2.17 |

| M3 | R3000 core and HLE kernel execute the real driver | **5,000,000 instructions, 0 unmapped reads, 0 unmapped writes, 0 unknown opcodes**, identical output across runs. Reaches its init sequence — InitHeap, OpenEvent, EnableEvent, ChangeClearRCnt — and issues **182 SPU register writes across 167 registers**. Then spin-waits on a flag (`lhu $v0,196($gp)` / `bne`), which is the concrete reason interrupt delivery is next rather than a guess. Only **8 of the 54 linked-in kernel functions are ever called** — the enumeration was an upper bound. See 02-formats §2.18 |

| M5 | Encoder implemented; gate G2 run and its OUTPUT read, not just its exit code | **G2 GREEN: 90/90 songs byte-exact, 26 checks passed, 1244 tracks, 193,608 events.** 230,618 bytes (77.2%) re-encoded **from the model alone**; 63,890 (21.4%) preserved from source through an explicit `SourceOverlay`. The gate is falsifiable and was checked to be: a mutated operand and a mutated opcode are each caught at the right byte offset, 14 malformed-model cases are rejected with specific codes, and a synthetic 35-byte sequence round-trips from the model alone (so the encoder is real, not a copy of the source). `encode()` alone *fails* on a byte no event claims rather than inventing one |
| M2/M5 | Byte coverage measured by two independent implementations | The encoder's 230,618 model-determined bytes and `measureCoverage()`'s 230,618 agree **exactly**, from separately written code. `akao_seq.h` now walks each sequence twice — once from the model, once following **both** arms of every conditional branch. Over 90 songs: 230,618 model / 292,788 reachable / **62,170 gap (21.2%)**; **0 reachable bytes with no established opcode** — which is strong evidence for the opcode table, since one wrong operand width would desynchronise the walk immediately. 28/90 songs fully modelled; **416 One-Winged Angel only 27.3%**, so its transcription is materially incomplete. `gate_decoder_coverage` pins the floor at 78% and asserts a floor rather than zero, deliberately |
| M3 | `B0:0x19` identified, then **disproved** | An earlier round concluded `B0:0x19` was `HookEntryInt` installing an exception dispatcher, read a handler from `struct+4` and jumped to it — which faulted. The documented kernel table shows `B(0x19)` is **`SetCustomExitFromException`**, whose structure is a SaveState block and whose `+04` is the **exception stacktop**, not code; the `0x800514C4` there is a stack. Also `B(0x5B)` is `ChangeClearPAD`, so the second suspicious call was unrelated. The wrong fix and the machinery it motivated were reverted in full; the driver returned to a clean non-faulting run. **The mechanism that walks the driver's per-IRQ handler table (`0x800504B0`) remains unidentified** — nothing in the psflib reads it, and nothing in any of the 90 overlays does either. Recorded as a correction rather than quietly dropped |
| M3 | Emulator work timeboxed | Eleven rounds produced a driver that boots, initialises, registers kernel events, sets up the SPU and completes a real DMA channel-4 transfer, all fault-free and deterministic — but never reaches playback. M3 exists to be a *verification oracle*, not the product, and M4 (the event-diff oracle) is therefore **not reachable**. Stopping was a judgement call, recorded as one |
| M6 | SPU voice engine built; three tests now RED, and for a good reason | Library plus five test executables compile clean at `/W4`, and the suite is thorough — `test_spu_adsr` alone runs **297,534 checks**. `determinism` and `adpcm` pass; `adsr`, `pitch` and `mixer` fail on **hand-derived known-answer vectors**. That is the discipline working: it is the only thing that catches a subtle DSP error, and every failure names a sample index, a phase or a block boundary rather than merely going red. The `adpcm` failure was diagnosed by hand as a **vector** bug, not a decoder bug — the vector declared history `(32767, -32768)` while its own comment derived the expectation using `older = +32767`, contradicting its own inputs; with the declared value the prediction is `62462 + 30720 = 93182`, saturating to `32767`, exactly what the code returned. The workstream was told explicitly **not** to adjust the decoder to match a self-contradictory vector, and duly corrected the vector instead. The remaining three are genuine implementation bugs the tests exist to find |
| M5 | Why the G2 gate was silent for two rounds | Not a buffer overrun. The `/GS` fastfail (`0xC0000409`) came from `std::setvbuf(stdout, nullptr, _IOLBF, 0)`: the MSVC CRT routes a line-buffered stdout through a path that fail-fasts when the handle is redirected — exactly how CTest runs it. It died before printing a byte, which is why no output ever appeared and why the failure was undiagnosable from outside. Now unbuffered, with a flush per line. The earlier `0xC0000005` was a separate genuine bug (a source frame passed one byte short). **Lesson worth keeping: a gate that can die silently is worse than one that fails**, because a crash with no output is indistinguishable from a crash on the first item |
| M2/M5 | The two coverage percentages reconciled | 78.8% (the Lead's `measureCoverage`) and 77.2% (the encoder's own accounting) measure the same gap with different denominators: the former counts reachable *event* bytes, the latter all sequence bytes including header and pointer table. No contradiction, and both agree on the number that matters — **230,618 bytes determined by the model**. The two gates carry separate floors (78% and 70%) for the same reason |
| M6 | SPU DSP complete; every failure was triaged to a named cause | **Five suites green**: `adpcm` 66 checks, `adsr` 265,015, `pitch` 192, `mixer` 50, `determinism` 46 — 0 failures, all fixture-free. Three real defects were found by the hand-derived vectors: the exponential-increase branch quartered its step on *every* update above `0x6000`, which annihilated it and froze the attack at 27,353/32,767; a 15-bit signed volume field was cast through `int16_t`, which does not sign-extend a field whose sign bit is 14, so `0x4000` decoded as `+16384` instead of `-16384`; and `0x7FFF` turned out to be **near-silence (−2, phase-inverted)** rather than maximum, which four suites had assumed. **Pattern worth keeping: four of five suites had test-side errors too** — the "obvious" maximum register value was an attenuator. Five uncertainties (U-1..U-5, chiefly how `AdsrCycles` maps to a hardware counter, which can differ 2×) are recorded in `spu_adsr.h` rather than smoothed over. Gaussian interpolation, pitch modulation, noise and volume sweep are deliberately out of scope |
| M7 | **U-5 RESOLVED: the FF7 sample bank is found, and it plays** | The instrument→sample mapping was the last unknown standing between "correct notes" and "FF7". It was in the psflib all along. The format is documented by VGMTrans `Akao/AkaoInstr.cpp` (zlib), and the bank is located **structurally**, not by hard-coded offsets:<br>`instrAllOffset+0x00` u32 SPU destination (0x1010) · `+0x04` u32 sample section size (0x75F90 = 483,216 bytes) · `+0x10` the ADPCM sample section, uploaded to that SPU address · after the samples, **93 articulation records of 0x40 bytes**: `+0x00` absolute SPU start, `+0x04` absolute SPU loop, `+0x08` eight ADSR rate/mode bytes, `+0x10` twelve base pitches (C..B).<br>Three independent facts agree, which is why this is a finding and not a guess: `spuDest + sampleSize` lands **exactly** where the articulation table begins; the sample section's first 16 bytes are zero, which is what VGMTrans documents as a sample marker; and **articulation 0's start address is exactly `spuDest`**. The loop is not applied from the record — the ADPCM blocks carry their own loop flags and `applyLoopFlags` already honours them.<br>Verified by measurement: the rendered audio's **normalised correlation with the preview bank is 0.036** — an entirely different sound — and the dynamics change character accordingly (mean RMS 696 vs 5182, variation 161.7% vs 66.7%, which is what real enveloped samples give). Found for every song and every articulation, with the synthetic preview bank still available as an honest fallback |
| M7 | Playback timing, measured rather than asserted | `psfinfo --render` prints the audio cursor once per second: 96.000 ticks/s and a cursor advancing 96 → 192 → 288 → 384 → 480 across five seconds, with a steady 24 notes/s. This measurement caught a real bug — the app's transport read `1/ticksPerFrame` instead of `ticksPerFrame × sampleRate`, making it ~4.8× too fast |

| M8 | The application exists, and was verified by looking at it | `akseq.exe` — a Win32 window over the portable core: song list, song header, piano roll with pitch axis and bar grid, playhead, transport. Geometry comes from `akseq::view::buildPianoRollLayout`, the **same** code the SVG serializer uses, so a window and an SVG cannot drift apart. Verified by launching it and reading the captured window: `101 The Prelude`, 2,755 notes, 13 tracks, 10,046 ticks, and a mid-playback frame reading `PLAYING tick 155 / 10046 | 00:01.62`. All 90 songs render. The dossier's Flutter-vs-JUCE question (OQ-1) is about the *editing* UI and still needs the Japanese IME test, so it was **not** pre-empted; only `app/` is platform-specific |


| Integration | Both workstreams landed together and the suite run on the merged tree by the Lead | One coherent commit; **8/12 green**. Red tests are committed rather than hidden, because a gate that cannot fail is worth nothing. `AKSEQ_NO_CHIP` was added after a workstream's half-finished sources blocked everyone's build — which had prevented gate runs entirely for two rounds, and cost more time than any single defect |



FF7's music is not MIDI. It is AKAO, a byte-opcode sequence format played by Square's own sound
driver, distributed as PSF files: a zlib-compressed PlayStation executable plus tag metadata.
The FF7 PSFs are MiniPSFs — the driver and sample bank live in a shared `.psflib`, and each song
is a small overlay placed at a fixed address. Because of that overlay mechanism, **no MIPS
compiler is needed to produce a valid PSF**; editing a song is a byte patch and a container
rewrite. The hard part is not the container — it is understanding AKAO well enough to decode it
losslessly, edit it safely, and re-encode it byte-for-byte. That understanding, and the test
apparatus that proves it, is Phase 1.
