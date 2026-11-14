# 01 — Scope and Requirements

## 1.1 Product statement

> **Current product, 2026-11-14.** 8Cetra reads many game sound families (PlayStation AKAO/PSF,
> Super Famicom AKAO and N-SPC, NES 2A03, Nintendo 64, NDS, PS2/SPU2, GameCube/Wii and Impulse
> Tracker) and plays each through the engine of the **selected output driver** — see `README.md` and
> `STATE.md`. This document is the original **Phase 1** scope. Final Fantasy VII was the first game
> supported, and the requirements below are what that phase was measured against; they are kept as
> written.

Phase 1 — the scope this document defines — targeted **Final Fantasy VII's original PlayStation
soundtrack**. It opened the user's own PSF/MiniPSF files and their `.psflib` sample library, decoded
the AKAO sequence into an editable score, presented that score as a piano-roll sequencer, played it
back through an emulated PlayStation SPU using the original sample bank, and exported the edited
result back to a valid PSF that other players can load.

The defining constraint is **fidelity**. This is not a converter that approximates the original
into MIDI and loses everything on the way back. Editing happens on a model that can be
re-encoded to the original bytes exactly, so an untouched song re-emits an identical program
image (and, under preserve-original-stream mode, an identical file — see 04-verification §4.2).

## 1.2 Target user

Phase 1's target user: someone who already owns the FF7 PSF set and its sample library, and wants
to hear, study, and modify that music in its native engine — not someone looking for a
general-purpose DAW.

## 1.3 In scope — Phase 1

| ID | Capability |
|---|---|
| S1 | Read PSF1 / MiniPSF / PSFLib files, including recursive `_lib` resolution |
| S2 | Locate and decode the AKAO sequence data into the canonical score model |
| S3 | Decode the instrument definitions and map them onto the sample bank in SPU RAM |
| S4 | Render audio through an emulated SPU at the original sample rate, to a device and offline to file |
| S5 | Display the score as a piano roll with sample-accurate playback synchronization |
| S6 | Edit notes and musically meaningful parameters, with undo/redo |
| S7 | Re-encode the edited score to AKAO and write a valid PSF that reference players accept |
| S8 | Full English and Japanese user interface |

## 1.4 Explicit non-goals for Phase 1

Stated so they cannot creep in silently. Each has a decision record (D1–D3) and a place in the
roadmap.

- **FF8 and FF9 support.** Same AKAO lineage, different versions. Deferred to Phase 2.
- **SPC / SNES import (FF4, FF5, FF6).** Deferred to a future phase. Note that this splits into
  two very different features — see 05-roadmap-and-milestones.md §5.6.
- **Custom sample banks / new instruments from imported audio.** No bank linker in Phase 1
  (D2). This is the single largest deferred feature, because it requires laying out new ADPCM
  in SPU RAM and rewriting the driver's instrument pointers.
- **PSF2 / SSF / DSF.** Out of scope entirely.
- **A MIPS toolchain.** We do not compile PlayStation executables. See 02-formats §2.4.
- **Plugin hosting, VST/CLAP, multi-track audio recording.** Not this product.

## 1.5 Functional requirements

| ID | Requirement | Acceptance criterion |
|---|---|---|
| FR-1 | Load a MiniPSF and its `.psflib` chain and reconstruct the flattened EXE image | The reconstructed image matches the algorithm in PSF spec v1.4 §"MiniPSF and PSFLib" step for step, and the initial PC/SP come from the library EXE **[V]** |
| FR-2 | Decode AKAO sequence data to the canonical score model | Every song in the FF7 set decodes with no desync and no unknown-opcode abort |
| FR-3 | Re-encode the canonical model to AKAO bytes | Byte-identical to the original sequence bytes for every unmodified song (gate G2, 04-verification) |
| FR-4 | Preserve what the model cannot express | Round-tripping an untouched document reproduces the original decompressed program bytes exactly (gate G1) |
| FR-5 | Render audio | Deterministic; bit-identical across repeated renders; compared against a reference renderer per gate G3 |
| FR-6 | Export a PSF loadable by third-party players | An exported, unmodified song loads and plays in a reference player (gate G4) |
| FR-7 | Sample-accurate playback position | Note events are emitted with sample timestamps and the piano roll playhead agrees with the audio within one audio buffer |
| FR-8 | Undo/redo | Every edit operation is reversible; undo depth is bounded but configurable |

## 1.6 Non-functional requirements

| ID | Requirement | Rationale |
|---|---|---|
| NFR-1 | The audio callback performs no allocation, no locking, and no I/O | Real-time safety. A dropout is a bug, not a glitch |
| NFR-2 | Rendering is deterministic and free of wall-clock dependence | Required for gate G3 and for reproducible golden masters |
| NFR-3 | Offline render must exceed realtime by a comfortable margin | Bounce and batch testing must not be painful |
| NFR-4 | The format parser must survive arbitrary malformed input without crashing | It will be fed fuzzed and truncated files |
| NFR-5 | Windows is the first target platform, and `core/` stays portable so other platforms can be contributed | Confirmed (D11). CMake build; no Windows-only APIs in the engine |
| NFR-6 | Two UI languages ship in Phase 1, fully translated — no untranslated fallback strings in the Japanese build | D3 |
| NFR-7 | Core is independent of the UI toolkit | Enables the deferred UI decision (D6) and headless testing (D7) |

## 1.7 Localization requirements

Localization is a first-class Phase 1 requirement (D3), not a cosmetic pass. For this product it
is more than translation, because the domain data itself is locale-sensitive.

| ID | Requirement |
|---|---|
| L-1 | Every user-facing string resolves through a string catalog. No literals in UI code. |
| L-2 | Ship `en` and `ja` catalogs; locale is auto-detected and user-overridable, and the choice persists. |
| L-3 | The UI must lay out correctly in Japanese: CJK glyph coverage, no faux-italic, no clipped labels where Japanese is taller than English. |
| L-4 | Japanese text entry (title, comment, tags) must support a real IME. This is a **selection criterion for the UI toolkit** — see OQ-1. |
| L-5 | PSF tag text is read and written in the correct code page, not assumed UTF-8. Japanese PSF tags are historically Shift-JIS/CP932. See 02-formats §2.5 and L-8. |
| L-6 | Musical time (bars, beats, ticks) is displayed in locale-independent notation; file sizes, dates, and counts are locale-formatted. |
| L-7 | Song titles and instrument names originating from PSF tags render without mojibake, with an explicit, visible strategy when decoding fails. |
| L-8 | The tag code-page used on export is selectable, and defaults to preserving what was read. Round-tripping a Japanese tag must not corrupt it. |
| L-9 | Every error surfaces a **stable, locale-independent machine-readable code** alongside its localized message. Tests assert on codes, never on translated text. |
| L-10 | Technical identifiers are **never translated**: opcode names, register names, hex values, file paths, `_lib` values, and note letter names. A bug report must match the documentation regardless of UI language. |
| L-11 | A **pseudo-locale** build exists and is used in testing to expose hardcoded literals and layout breakage before real translation begins. |
| L-12 | Translation catalogs are stored in a **toolkit-neutral source format**; the UI toolkit's native format is generated from it. This keeps decision D6 (deferred toolkit) from invalidating translation work. |
| L-13 | **IME composition is isolated from application keyboard shortcuts.** No shortcut may fire while composition is active. |

## 1.8 Success criteria for Phase 1

Phase 1 is complete when all four gates in 04-verification-and-testing.md pass for the entire
FF7 PSF set, and a user can open a song, move a note, hear the change, export a PSF, and have
another player load it — in either English or Japanese.

## 1.9 Open questions affecting scope

See 06-risks-legal-and-open-questions.md. The two that could still move scope are the UI toolkit
choice (deferred by design) and confirmation of the first target platform.
