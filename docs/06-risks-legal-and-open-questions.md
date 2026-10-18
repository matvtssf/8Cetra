# 06 — Risks, Legal Boundaries, and Open Questions

## 6.1 Technical risks

| # | Risk | Impact | Mitigation |
|---|---|---|---|
| **R-1** | **AKAO is undocumented; the opcode table has an unknown tail.** A single wrong operand width desyncs an entire song | High — it is the project's core | Oracle O-1 (real driver register taps) localises errors to one opcode and tick (§4.4). Tracing + termination checks catch desync immediately (M2). Sources triangulated, never trusted singly (§2.11) |
| ~~**R-2**~~ | ~~**CRC-32 semantics ambiguous.**~~ **Resolved in Phase 0.** The CRC covers the **compressed** program data, confirmed in VGMTrans `PSFFile.cpp`, which validates before decompressing | — | Discharged (§2.2). Consequence retained: recompute the CRC on every re-compression, and preserve-original-stream copies the compressed bytes and CRC together |
| **R-3** | **Tag code page.** Spec says "default system code page", not UTF-8. Japanese tags are historically Shift-JIS/CP932 | Medium — mojibake, and silent corruption of Japanese tags on round-trip | Explicit code-page layer (§3.7); export defaults to preserving the read code page; round-trip test on a Japanese-tagged file (L-8) |
| **R-4** | **Compression is not reproducible.** Re-deflating rarely reproduces the original stream | Medium — "byte-identical export" appears to fail for an unrelated reason | Round-trip guarantee is on decompressed program bytes; preserve-original-stream mode for whole-file identity (§3.3, G1) |
| **R-5** | **Reference renderers differ from each other.** Baselines depend on version and configuration | Medium — G3 becomes unfalsifiable | Record the exact reference and version that produced each baseline. Treat G3 as "pinned-reference-identical", not "objectively correct" |
| **R-6** | **Licence contamination from reference code.** *Downgraded in Phase 0: four references verified permissive* — VGMTrans **zlib**, `psflib` **MIT**, `openpsf` **MIT**, `vgmstream` **ISC-style**. Vendored or bundled sub-components may still differ | Low–Medium | Audit before copying; keep notices; mark altered files as altered (§2.7, §2.7.1). One file per derived component, so provenance stays traceable. Only Highly Experimental remains licence-**unchecked** |
| **R-7** | **Editing exceeds the format's expressive range.** A drag that has no legal AKAO encoding | Medium — silent corruption, or a redesign at M9 | Record per-opcode "legal to write back" at M2, not M9 (§5.5). Refuse unencodable edits explicitly |
| **R-8** | **FF7's driver validates sequence integrity.** A size or checksum field we miss makes patched songs fail | Medium — export works in our loader, fails elsewhere | Check for validation in M3 by patching under the emulator; gate G4 uses third-party players, not ours |
| **R-9** | **UI toolkit chosen too early for the wrong reason.** Flutter's desktop IME behaviour for Japanese is a specific concern | Medium — a late, expensive migration | D6 defers the choice to M8 with the IME test performed and recorded first (§3.8) |
| **R-10** | **Correctness erodes in the middle of a long project** | High over a marathon | Gates are regressions; skipped tests report as skipped, never pass (§4.5, §4.11) |
| **R-11** | **Single-point knowledge.** The AKAO understanding lives only in the code | High — stalls the project | The dossier is kept current: every format fact committed with its citation at the time it is learned (§5.7) |
| **R-12** | **Emulator scope creep.** A PS1 core can grow without limit | Medium — delays M4, the oracle everything depends on | Bound it to the spec's documented surface: CPU, interrupts/syscalls, RAM, scratchpad, SPU, DMA ch4, root counters, VBlank kernel. Explicitly **not** GTE, GPU, CDROM, SIO, other DMA (§2.6) |

## 6.2 Legal and licensing boundaries

### The principle

The line is **distribution of the sample data**, not contact with it. We build a tool that
operates on files the user already has. This is the same posture as vgmstream, VGMTrans,
Highly Experimental, and every PlayStation emulator — an ecosystem that has operated openly for
over twenty years.

### Engineering rules (enforced, not aspirational)

These turn the boundary into something the build can check (D9).

| Rule | Enforcement |
|---|---|
| No sample data, music data, or PSF/psflib files in the repository, the binary, or CI artifacts | `testdata/` is git-ignored; CI fails if such a file is committed |
| The app never bundles, downloads, or fetches a sample bank | No such code path exists. The user points at files they already have |
| The bank linker, when it eventually exists, operates only on user-selected paths | Phase 1 has no bank linker at all (D2) |
| User's source files are treated as read-only | The loader never writes to a source path |
| Derived artifacts are never distributed as "content" | Golden masters are hashes and text, not audio (§4.6) |

### Licensing position

- **VGMTrans: zlib [V].** Commercial and closed-source use permitted. Obligations: retain the
  notice, do not misrepresent origin, and **mark altered source versions as altered**. We will
  keep each derived file's provenance recorded in a header comment.
- **Other references** (Highly Experimental, vgmstream, emulator cores): licence **unchecked
  [?]**. Audit individually before copying anything. Do not assume permissive.
- **The PSF format itself** is publicly documented by Neill Corlett; implementing a documented
  format from that documentation is the intended use **[V]**.
- **The FF7 music and its sample bank are Square Enix intellectual property.** The project
  provides a tool; it does not provide the content.
- **Sample provenance.** Many of the original samples are themselves sourced from commercial
  sample libraries (Roland, Akai, Ensoniq and similar). This does not change our engineering
  rules — it **reinforces** them: the data must not be redistributed by us in any form,
  relabelled, or presented as original.

### What this project will not do

Recorded so the boundary is settled before effort is spent, rather than discovered at the end:

1. Produce or ship a redistributable sample bank.
2. Disguise sample provenance — no relabelling third-party library content as original or
   public-domain.
3. Bundle a "fetch the FF7 PSF set" convenience feature.
4. Circumvent a technical protection measure. (Note: PSF has no DRM or licence check, so this is
   not applicable here rather than merely disallowed.)

Item 4 is called out because "copyright issue" usually means anti-circumvention, and it is worth
being explicit that it is genuinely absent from this format.

> Not legal advice. The rules above are engineering constraints chosen to keep the project on the
> safe side of distribution while remaining a fully capable tool.

## 6.3 Open questions

| # | Question | Blocks | Owner |
|---|---|---|---|
| **OQ-1** | **Which UI toolkit?** Flutter+FFI or JUCE. Deferred to M8 by design (D6), decided on the measured criteria in §3.8 — with the Japanese IME test run first | M8 | User + measurement |
| ~~**OQ-2**~~ | ~~Windows first, and is cross-platform required?~~ **Resolved (D11)**: Windows first; the engine stays portable so other platforms can be contributed | — | User |
| ~~**OQ-3**~~ | ~~**Open source — but under which licence?**~~ **Resolved (user, 2026-10-18): the MIT Licence** — see the root `LICENSE` and the README's Licence section. All dependencies are compatible: zlib (zlib licence), the reference implementations (MIT/ISC), and Qt under the LGPL v3 as an unmodified, dynamically linked library | — | User |
| **OQ-4** | **Is SPC ever an export destination?** If import-only, Phase 3 is dramatically cheaper. Determines whether we ever need to write back into an unknown SNES driver | Phase 3 scope | User |
| **OQ-5** | **Bundled Japanese font, or system-font fallback?** Bundling is large (~10MB+ per weight) unless subsetted; fallback depends on the host OS having a suitable face | M9 | User + measurement |
| **OQ-6** | **Which reference player is authoritative for gate G4?** | M7 | Derived at M7 |
| ~~**OQ-7**~~ | ~~Is the fixture set complete?~~ **Resolved (D13)**: 90 MiniPSF plus one `.psflib`, and gate G1 is green over all 91 | — | User |
| **OQ-8** | **Default code page on export** when the source was detected as UTF-8 but a tag is edited — preserve UTF-8, or prefer CP932 for interoperability with Japanese players? | M7 | User |
| **OQ-9** | **Should the UI show a visible code-page indicator for tag text,** or is that noise for most users? | M8 | User |

## 6.4 The one risk to keep in view

Everything above is manageable except **R-1 plus R-11 together**: an undocumented format whose
understanding is not written down. That combination is what stalls a marathon project at month
four. The mitigations are cheap and are therefore mandatory:

- Every format fact is committed to 02-formats-psf-akao.md **with its citation, at the time it is
  learned** (§5.7).
- Every opcode has a test.
- The real driver under emulation is the arbiter, and it is built early (§5.3).
