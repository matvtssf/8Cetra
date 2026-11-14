# 04 — Verification and Testing

> **Scope (2026-11-14).** The doctrine in this document applies to every input and output family. The
> four gates in §4.2 are **Phase 1's FF7/PSF gates**; later families carry their own gates and tests
> (for example docs/121 NDS, docs/132 N-SPC, docs/167 N64, docs/194 GameCube), and the rules in §4.5
> and §4.11 apply to all of them.

## 4.1 Why this document is the important one

In normal software, a bug is usually caught by using the product. In format-reverse-engineering,
**that does not happen**. A decoder that misreads one opcode's operand width still produces
plausible-looking notes; the piano roll looks right, the audio sounds right, and the corruption
only becomes undeniable months later when an export is rejected by every other player — or worse,
loads and plays something subtly wrong.

So the format work is built backwards from its oracles. Every claim is checked against something
that does not share our assumptions.

## 4.2 The four gates

These define Phase 1 completion (§1.8).

### G1 — Container round-trip

**Criterion:** For every file in the FF7 PSF set, load → resolve `_lib` chain → decompress →
re-emit, and the **decompressed program image is byte-identical**.

Two modes, and the distinction matters:

| Mode | Requirement |
|---|---|
| Ordinary re-emit | Decompressed program bytes identical |
| **Preserve-original-stream** | If the program is unchanged, the emitter copies the original compressed bytes and CRC verbatim, so the **whole output file is byte-identical to the input** |

Why the split: re-deflating will not generally reproduce the original compressed stream, because
the original used some unknown deflate implementation and level (§3.3). Requiring whole-file
identity from a fresh compressor would be requiring something impossible — a test that fails for
a reason unrelated to correctness, which is worse than no test.

Also asserted: `_lib` resolution is recursive, PC/SP come from the library EXE, overlays are
superimposed at the right addresses, and gaps are zero-filled, exactly per PSF spec v1.4 **[V]**.

### G2 — Codec round-trip

**Criterion:** For every song, decode the AKAO sequence to the canonical model and re-encode it;
the **sequence bytes are identical** to the original.

This is the gate that makes editing safe. Until G2 is green, no edit feature is trustworthy,
because a change in output cannot be attributed to the edit rather than to the codec.

### G3 — Render correctness

**Criterion:** Our render is compared against a reference renderer, and repeated renders of the
same input are **bit-identical** to each other.

Determinism is a hard requirement (NFR-2): identical input and identical settings must produce
identical output, with no wall-clock or uninitialized-memory influence. Verification of bit
equality against a third-party renderer depends on that renderer's configuration being pinned; we
record exactly which reference and which version produced the baseline (risk R-5).

### G4 — Export acceptance

**Criterion:** An exported PSF — **including an unmodified one** — loads and plays in a
third-party reference player, and its timeline matches the source.

G4 is the gate that proves we did not merely make a file our own loader accepts. A format that can
only be read by its own writer is not a format implementation.

## 4.3 The oracles

We deliberately have more than one, because each catches a different class of error.

| # | Oracle | Catches | Availability |
|---|---|---|---|
| O-1 | **The real driver under emulation** — run the original PSF in our own emulator and compare its SPU register writes to our native sequencer's events | Wrong opcode semantics, wrong timing, wrong note lengths, wrong pitch | Built at M3 |
| O-2 | **Independent reference renderer** — a third-party PSF player's rendered audio | Wrong SPU emulation, wrong mixing, wrong envelope behaviour | Off-the-shelf |
| O-3 | **Independent reference player** — loads *our exported* file | Container bugs, CRC bugs, tag bugs, bank/overlay bugs | Off-the-shelf |
| O-4 | **VGMTrans event comparison** — its AKAO decode vs ours | Wrong track/channel structure, missing events, wrong instrument mapping | Available now |

O-1 is the strongest and the most important. It is **per-event diffs**, not an audio comparison:
if the real driver keys on voice 3 at tick 1200 with pitch *p*, and our sequencer does not, the
diff localizes the bug to one opcode instead of to "the song sounds slightly off." Building the
emulator early (M3, before the codec is finished) is therefore not a detour — it is what makes the
codec provable.

## 4.4 The core verification loop

```
real PSF ──► emulator (M3) ──► SPU register write log ──┐
                                                        ├──► per-event diff
our decoder ──► native sequencer (M2) ──► event log ────┘
                                                        │
                                              disagreement ▼
                                        one opcode, one tick, one voice
```

Where our output and the real driver's output disagree, the driver is right by definition. Where
they agree across the entire FF7 set, the codec is very likely correct — and that confidence is
what G2 then formalizes.

## 4.5 Fixtures

**Never committed.** The FF7 PSF set and its `.psflib` contain copyrighted music and sample data
(D9). The repository contains:

- `testdata/` — git-ignored, populated by the user from their own files
- `testdata/README` — explains what is needed and how to place it
- A **manifest** of expected file names and content hashes, committed, so the harness can verify
  the user's fixture set is the expected one without containing it

**Updated 2026-10-25:** fixtures now live in per-game sets (`FF7PSF/`, `FF123NES/`, `FF4SNES/`, `FF5SNES/`,
`FF6SNES/`, `FF9PSF/`, `FFXPS2/`, …); `testdata/` and its README are retired, and `tests/goldens/` is generated
locally on demand (`.gitignore` ignores it).

Testing that cannot run without fixtures must **skip loudly**, not silently pass. A skipped
round-trip test that reports success is the most dangerous artifact this project could produce.

## 4.6 Golden masters

Golden artifacts split into two tiers, and the split is forced by decision D9.

| Tier | Artifact | Where it lives |
|---|---|---|
| **Committed** | A content digest per song — 90 lines of SHA-256 plus file name, ~9 KB | `tests/decode-digest.txt` |
| **Local only** | The full canonical event stream per song, as text | `tests/goldens/`, git-ignored |
| **Committed** | Fixture manifest: names, sizes, SHA-256 | `tests/fixtures.manifest` |

**Why the split.** The full event stream is a *transcription of the music*. All 90 songs produce
**21.8 MB** of note-level text — exactly the material D9 forbids us to redistribute, so it must
never be committed. The digest over that same text is ~9 KB, contains no musical content, and
still catches every decoding change.

This is the general rule for the project: **derived content that is a transcription or a sample
stays local; only hashes, counts and source code are committed.**

**Why digests still work.** The digest is taken over a canonical serialization — stable ordering,
integer formatting only, and no locale or floating-point influence — so any change in decoding
moves it. A mismatch names the exact song, after which:

```
psfinfo --golden FF7PSF tests/goldens     # regenerate locally, then diff two files
```

**Verified by falsification, not assumed.** Corrupting a single stored hash makes the gate fail
with `89 matched, 1 failed` and a non-zero exit. A gate that cannot fail is not a gate.

Storing a human-reviewable text form remains deliberate: when a digest moves, the diff is what
tells the reviewer whether the change was a fix or a regression — which is how a wrong operand
width gets noticed by a person rather than by a checksum.

## 4.7 Determinism rules

Enforced by test and by code review:

- Fixed sample rate; no dependence on the host device's configured rate for offline render.
- No wall-clock reads anywhere in `core/` — timing is ticks and samples only.
- No uninitialized memory; no iteration over unordered containers where order affects output.
- No floating-point accumulation whose result depends on vectorization or thread count.
- Offline render is single-threaded at first; if it is parallelized, the parallel result must be
  bit-identical to the single-threaded result, and that is a test.

## 4.8 Robustness

The parser will be handed malformed input. Required behaviour is **never crash** (NFR-4):

- Truncated header, truncated compressed stream, corrupt zlib, lying size fields
- `_lib` chains that recurse or cycle (the spec suggests a limit of 10) **[V]**
- Version bytes other than `0x01` — reject clearly, do not guess (§2.2)
- Non-`PS-X EXE` program payloads
- Oversized programs (the spec's 2,033,664-byte limit) **[V]**
- Tag text with null bytes, oversized tags, duplicate variables, broken multi-line values
- Fuzzing over the container, then over the sequence decoder

Every rejection path returns a structured, localized error — not an assert, not a silent
fallback.

**Status: green as of M1** (`tests/psf_robustness.cpp`, 23 checks, needs no fixtures).
Verified: empty and sub-header input; bad signature; version bytes `0x00` and `0x02`; lying
reserved-area and program-size fields; program size above the spec limit; CRC mismatch; data that
is not a zlib stream (*with a valid CRC*, so decompression is what fails); a truncated zlib
stream; non-`PS-X EXE` programs; wrong EXE magic; an EXE whose text section runs past its own
buffer; a `_lib` naming a missing file; a **`_lib` cycle**, which returns `LibDepthExceeded`
rather than recursing forever; and **5,000 deterministic fuzz mutants** (byte flips, truncations,
appended noise) handled without a crash.

Two lessons from writing it, both worth keeping:

1. **A test that cannot set up its own fixtures must fail loudly.** The first version swallowed
   directory-creation failures and then reported the resulting `cannot open` errors as though the
   *container* had misbehaved. A test-environment problem looked exactly like a product bug. This
   is the same hazard as a silently skipping gate (§4.5), and it is why fixture setup is now
   asserted rather than assumed.
2. **Do not assume the platform temp directory is writable.** A process spawned under a
   restricted build environment can be denied it even when the interactive shell is allowed.
   Scratch output goes to a relative directory, overridable via `argv[1]`.

## 4.9 Test pyramid

| Level | Scope | Examples |
|---|---|---|
| Unit | One function | zlib wrapper, CRC, tag parser, code page conversion, ADPCM block decode |
| Component | One layer, with fixtures | `_lib` resolution; overlay superimposition; opcode table walks |
| Integration | Layer pairs | decode → encode (G2); decode → sequencer → event log |
| Oracle | Cross-implementation | O-1 event diff; O-2 render compare; O-3 export acceptance |
| Property / fuzz | Robustness | Malformed containers; random sequence bytes |
| Regression | Full set | All of G1–G4 across every FF7 song |

## 4.10 Continuous integration

- Windows first (NFR-5 **[?]**).
- Build + unit + component tests always run, with no fixtures required.
- Fixture-dependent suites (G1–G4) run locally and on any machine where fixtures are present, and
  report as **skipped**, visibly, when absent.
- A CI guard fails the build if any file under `testdata/` or matching known sample-bank/PSF
  signatures is ever committed (D9) — see 06-risks §6.2.

## 4.11 Testing discipline for a marathon

The project is long (D1, and the user's framing of it as a marathon). Long projects lose
correctness in the middle, not at the start. Four habits:

1. **No format claim without a citation and a test.** An opcode is not "known" because it appeared
   to work once (§2.11).
2. **Gates are regressions.** Once G1 or G2 is green, it runs on every change and may never be
   skipped.
3. **A skipped test is not a passing test** (§4.5).
4. **Text goldens over binary goldens**, so regressions are reviewable by a human (§4.6).
