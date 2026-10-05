# Akao Sequencer — Phase 0 Dossier

**Status: Phase 0 (design) approved. M1 (PSF container) and M2 (AKAO decode) complete — five gates green. M3 (reference emulator) in progress: the CPU runs the real driver; interrupt and event delivery next.**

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

## The one-paragraph summary

FF7's music is not MIDI. It is AKAO, a byte-opcode sequence format played by Square's own sound
driver, distributed as PSF files: a zlib-compressed PlayStation executable plus tag metadata.
The FF7 PSFs are MiniPSFs — the driver and sample bank live in a shared `.psflib`, and each song
is a small overlay placed at a fixed address. Because of that overlay mechanism, **no MIPS
compiler is needed to produce a valid PSF**; editing a song is a byte patch and a container
rewrite. The hard part is not the container — it is understanding AKAO well enough to decode it
losslessly, edit it safely, and re-encode it byte-for-byte. That understanding, and the test
apparatus that proves it, is Phase 1.
