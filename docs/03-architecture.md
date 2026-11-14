# 03 — Architecture

> **Scope note (2026-11-14).** This is the Phase 1 core architecture, written when AKAO/PSF was the
> only format. The layering principles below still govern, but the document model has since grown the
> neutral hub (`core/include/akseq/hub/`; docs/158, docs/189), `codec/` covers further families, and
> playback follows the selected output driver rather than one PlayStation Player.

## 3.1 Guiding principles

1. **The core is headless and knows nothing about the UI.** It builds and runs as a command-line
   tool before any window exists (D7). This is what makes the deferred UI decision (D6) safe.
2. **The core is chip-neutral and format-neutral.** Phase 1 implements one chip and one format,
   but the interfaces assume more (D5). A name like `akao::spu` is wrong the day SNES work starts.
3. **The document model is lossless, not idealized.** We never claim to have captured something
   we did not. What the model cannot express is preserved verbatim and tracked in a fidelity map.
4. **The audio thread is sacred.** No allocation, no locks, no I/O, ever (NFR-1).
5. **Every layer is testable without the layers above it.** Format work is verified against
   oracles, not against "it sounded right."

## 3.2 Layering

```
┌──────────────────────────────────────────────────────────────┐
│  UI shell  (Flutter+FFI, or JUCE — deferred to M8, D6)        │
│    piano roll · transport · mixer · settings · localization   │
└───────────────────────────┬──────────────────────────────────┘
                            │  flat C ABI — versioned POD structs only
┌───────────────────────────▼──────────────────────────────────┐
│  core/  (C++20, no UI dependency, no toolkit types)           │
│                                                               │
│   doc/      document model: canonical score + source blob     │
│             + format id + fidelity map                        │
│   codec/    format codecs, one per format, round-trip exact   │
│     akao/     PS1 AKAO: decode, encode, version dispatch      │
│     (snes/)   later — Square SNES drivers                     │
│   chip/     sound chip emulation, one per chip                │
│     spu/      24 voices, ADPCM, reverb, 512KB SPU RAM         │
│     (sdsp/)   later — 8 voices, BRR, gain/ADSR, FIR echo      │
│   seq/      platform-neutral sequencer: ticks → timestamped   │
│             events, seekable, deterministic                   │
│   tap/      register-write instrumentation → note events      │
│             (driver-agnostic analysis; feeds the piano roll   │
│              for drivers we have not reverse-engineered)      │
│   mix/      voice render, resampling, offline bounce          │
│   io/       audio device + file output (owned by core)        │
│   emu/      OPTIONAL reference emulation                       │
│     r3000/    CPU                                          │
│     bios/     HLE kernel surface per PSF spec §Emulation Notes│
│     (spc700/) later                                           │
│   i18n/     string catalog + tag code-page handling           │
│   cabi/     the extern "C" boundary                           │
└───────────────────────────┬──────────────────────────────────┘
                            │
                    tools/  CLI: decode · encode · render · diff · info
```

### Why `tap/` is a first-class layer

Instrumenting key-on/key-off register writes yields note events **for any driver, without
reverse-engineering it**. On PS1 that is the SPU key-on register; on SNES it is DSP register
`0x4C`. This is what makes the future SNES work (and unknown-driver analysis generally) tractable,
and it doubles as the strongest verification oracle we have (§4.4).

The limitation is equally important: a register tap gives **voice activations, not musical
intent**. It cannot tell you where in the driver's data the note came from, so it produces no
editable handle. `tap/` feeds analysis and verification; `codec/` is what makes editing possible.
Both are needed, for different jobs.

## 3.3 The document model

This is the design decision that makes surgical export possible (D8). A document is **four**
things, not one:

| Part | Purpose |
|---|---|
| **Canonical score** | The editable model: tracks, events, timing, instruments. What the piano roll edits. |
| **Source blob** | The original decompressed program image (and, for MiniPSF, the resolved library image). Never mutated. |
| **Format id** | Which codec and which version produced this document. Drives re-encoding. |
| **Fidelity map** | What the model captured, what it dropped, and where the captured parts came from in the blob. |

Without the fidelity map, you cannot round-trip, because you cannot tell "the model has no
representation for this" from "the song does not contain this."

### Two export strategies

| Strategy | When | Guarantee |
|---|---|---|
| **Surgical patch** | The document was loaded from a file and edited | Re-encode the changed regions and patch them into the source blob at recorded offsets. Everything the model does not understand survives untouched. |
| **Regeneration** | A new document created from scratch | Encode the whole score. Cannot promise preservation, because there is nothing to preserve. |

The UI must make clear which strategy a given document will use, because the guarantees differ.
For Phase 1, FF7 editing is essentially always surgical.

### Preserving the compressed stream

Compression is not reproducible by default: re-deflating a program image will not generally
reproduce the original file's compressed bytes, because the original used some specific deflate
implementation and level. Therefore:

- The **round-trip guarantee is on the decompressed program image**, not the whole file.
- To export a file that is **byte-identical to the original**, the exporter offers a
  *preserve-original-stream* mode: if the decompressed program is unchanged, copy the original
  compressed bytes and the original CRC verbatim instead of re-compressing.

This distinction is easy to get wrong and is called out again as gate G1 in
04-verification-and-testing.md.

## 3.4 Chip abstraction

The SPU (PS1) and S-DSP (SNES) share a **shape** but nothing else:

| Aspect | SPU (PS1) | S-DSP (SNES) |
|---|---|---|
| Voices | 24 | 8 |
| Sample codec | ADPCM | BRR |
| Envelope | ADSR | ADSR + gain modes |
| Effects | Reverb | 8-tap FIR echo |
| RAM | 512KB | 64KB |

So we abstract the shape — voice, sample codec, envelope, pitch, per-voice L/R volume, mix plus
effect — and keep the codecs and effect sections entirely separate. **Abstract the shape, not the
internals.** A `Chip` interface with a `Voice` concept, plus a `SampleCodec` sub-interface, is
the right grain.

Both chips are fully **deterministic** given identical state, which is what makes both savestate
seeking and golden-master testing possible.

## 3.5 Threading and the audio/UI boundary

Three threads, with hard rules:

| Thread | Does | Must never |
|---|---|---|
| **Audio** | Pulls events from the sequencer, renders voices, writes the device buffer | Allocate, lock, do I/O, call into UI |
| **UI** | Paints the piano roll, handles input | Touch audio state directly |
| **Worker** | File load/save, decode, offline render | Block the audio thread |

Communication:

- **Audio→UI events:** timestamped note events are pushed into a **lock-free ring buffer**. The
  UI drains it on its own schedule.
- **Playback position:** the UI derives the playhead from a published **sample counter**, not from
  a wall clock, so the piano roll stays sample-accurate (FR-7).
- **UI→Audio commands:** parameter changes and transport commands are enqueued as messages and
  applied at a buffer boundary.

### Seeking and the sequencer

`seq/` is a native sequencer over the canonical score with an explicit tick clock. Because it is
our own code over our own model, seeking is a state reset plus fast-forward — no emulation
required.

For the emulation path (`emu/`), seeking instead uses **savestate + re-simulation**: snapshot the
machine every N frames into a bounded ring, seek to the nearest snapshot, and re-run the
remainder. This is exact because both machines are deterministic. It is cheap on SNES (a 64KB
snapshot) and heavier on PS1 (~2.5MB: 2MB RAM + 512KB SPU RAM + registers), which is why coarse
granularity is used there. This mechanism is what makes the emulation path usable for anything
interactive rather than only for offline reference renders.

## 3.6 The C ABI boundary

- `extern "C"` only; no C++ types, no exceptions, no STL containers across the boundary.
- Versioned POD structs; the struct's first field is its size, so the boundary can evolve.
- The core never calls back into UI code except through explicitly registered function pointers.
- Strings cross as `const char*` with an explicit encoding and length; ownership is stated in the
  header.

This is what makes D6 (deferring the UI toolkit) actually reversible rather than nominal.

## 3.7 Localization architecture

Localization is a Phase 1 requirement (D3), and in this product it has a format-facing component
that is easy to miss.

**UI strings.** One catalog per locale (`en`, `ja`), one lookup API. No literals in UI code (L-1).
The catalog is keyed by stable identifiers, not by English text, so translations can be revised
without touching code. A test asserts that the `ja` catalog has no missing keys — the Japanese
build must not silently fall back to English (NFR-6).

**Fonts.** Latin fonts have no CJK coverage, so Japanese needs an explicitly chosen face (for
example a Noto Sans JP-family face) plus a declared fallback chain. Two consequences to plan for:
the font payload is large unless subsetted, and **many Japanese faces have no true italic** — the
UI must express emphasis without faux-italic, which looks broken to native readers.

**Layout.** Japanese is usually shorter than English in character count but wider and taller per
glyph, and it does not break on spaces. Every label and toolbar must be verified in both locales,
including the tight ones — a piano-roll toolbar is exactly where clipping appears.

**Text input.** Editing song titles and comments requires a real IME (L-4). IME quality on
desktop is a genuine differentiator between UI toolkits, and it is one of the measured criteria in
§3.8.

**Domain text.** Song titles and instrument names come from PSF tags, which are **not UTF-8**
(§2.5). So there is a decode layer between the format and the UI: read bytes in the correct code
page, hand the UI proper Unicode, and on export re-encode to the correct code page, defaulting to
preserving what was read (L-5, L-8). If decoding fails, the UI shows an explicit, visible
indication rather than mojibake (L-7).

**Locale-independent data.** Musical time — bars, beats, ticks — uses standard notation in both
locales (L-6). File sizes and dates are locale-formatted.

## 3.8 Deferring the UI decision, and how we will actually decide

D6 defers the toolkit choice to M8. That is only safe if the core stays UI-agnostic (§3.1, NFR-7),
and it is only *useful* if the decision is made on evidence. The criteria are measurable:

| Criterion | How it is measured at M8 | Why it matters here |
|---|---|---|
| **IME quality for Japanese** | Type Japanese into a text field in both candidates; verify composition, candidate selection, and commit behave correctly | L-4. This is the criterion most likely to eliminate a candidate outright |
| **Sustained low-latency audio** | Round-trip latency and dropout rate under a real render load, measured on the target machine | NFR-1. Audio must not be owned by the UI toolkit either way |
| **Piano-roll rendering cost** | Frame time with a dense score at large zoom, and at high scroll velocity | This is the app's dominant UI workload |
| **CJK typography and layout** | Both locales, at minimum window size | L-3 |
| **Plugin hosting (future)** | Whether VST3/CLAP hosting is available for free | Matters if the product later grows that way; not a Phase 1 requirement |
| **Licensing** | Terms for the intended distribution model | Interacts with OQ-3 |

Note that Flutter on its own does **not** satisfy the audio requirement regardless of outcome:
audio device management and the render callback are owned by `core/io` (D4, §3.5). The toolkit
decision is about UI, text, and typography — not about who owns the audio thread.

## 3.9 Repository layout

```
/docs              this dossier
/core              the C++ core (see §3.2)
/tools             CLI executables
/ui                the shell — created at M8, not before
/tests             oracles, golden masters, harnesses
/testdata          NOT COMMITTED — user-supplied fixtures, ignored (D9)
```

`testdata/` is ignored by version control and guarded in CI (see 06-risks §6.2).

## 3.10 Naming

The product is **8Cetra** (originally *Akao Sequencer*, which the folder and `akseq` namespace still
record). The namespace root is **`akseq`**, and component namespaces stay
format- and chip-neutral (`D5`): `akseq::psf`, and later `akseq::codec::akao`, `akseq::chip::spu`,
`akseq::emu::r3000` — never `akao::spu`. Renaming later is churn with no benefit, and the roadmap
reaches SNES.

Implemented as of M1: `akseq::psf`, in `core/include/akseq/psf/` and `core/src/psf/`.
