# 05 — Roadmap and Milestones

> **Historical plan (Phase 0/1, 2026-10).** The milestone statuses and "future feature" statements below
> are that plan's record. Input and/or output support for SNES, NES, N64, NDS, PS2/SPU2 and Impulse
> Tracker has since shipped; `STATE.md` is the current state.

## 5.1 The organising principle: headless first

Every milestone through M7 produces a **command-line tool and a test result**. No window is
created until the format work is proven (D7). This is not asceticism — it is what keeps the UI
toolkit decision (D6) reversible and keeps effort pointed at the actual risk.

The risk in this project is not "can we build a piano roll." It is "can we decode AKAO
losslessly." A piano roll drawn over an unproven decoder is a very expensive way to look at wrong
data.

## 5.2 Milestone sequence

Note the deliberate ordering: **the emulator (M3) is built before the encoder (M5)**, because the
emulator is the oracle that proves the decoder. Doing it the other way round means encoding
against an unverified understanding.

| # | Milestone | Exit criteria |
|---|---|---|
| **M0** | **Dossier approved** | User approves this dossier. **Nothing is built before this.** |
| **M1** | **PSF container** | Read PSF1/MiniPSF/PSFLib; recursive `_lib` resolution; overlay superimposition per spec; decompress; re-emit; **gate G1 green**. CRC semantics (U-1) were already resolved in Phase 0 (§2.2), so no empirical work remains there. **Scope note (revised twice in Phase 0):** VGMTrans' PSF component implements neither the `_libN` chain nor the overlay, but **`psflib` (MIT) does implement the chain** (02-formats §2.7.1). So chain resolution is a use-or-port task; the PS-X EXE header parse and the overlay superimposition remain ours. Robust to malformed input (§4.8). **Status: COMPLETE — G1 green (272 assertions over 91 files) and the robustness gate green (23 checks, no fixtures needed).** |
| **M2** | **AKAO decode** | Establish the **byte encoding**: the opcode table with a citation per opcode. The event *vocabulary* is already known from Phase 0 (§2.13). Tracing disassembler; **every FF7 song decodes to termination with no desync and no unknown opcode**. **Status: COMPLETE — all 90 songs decode (1244 tracks, 193,608 events, 75,923 notes), zero unknown opcodes, zero desyncs. Table recorded in 02-formats §2.16; the regression net is a committed per-song content digest (04-verification §4.6).** |
| **M3** | **Reference emulator** | R3000 + SPU + HLE kernel surface (spec §Emulation Notes **[V]**); runs original PSFs; savestate + re-simulation seeking works; SPU register write log emitted. Audio validated against an independent reference renderer. **Status: IN PROGRESS.** Reference machine runs the real driver: **5,000,000 instructions with zero faults**, 0 unmapped accesses, 0 unknown opcodes, deterministic across runs. It reaches its init sequence (InitHeap, OpenEvent, EnableEvent, ChangeClearRCnt) and issues 182 SPU register writes, then spin-waits on a flag — because **interrupt and event delivery is not written yet**, which is the next piece. See 02-formats §2.18. |
| **M4** | **Event diff oracle (O-1)** | Real-driver register taps vs native sequencer events, diffed per event across the whole FF7 set. Disagreements resolved in favour of the driver. |
| **M5** | **AKAO encode** | Re-encode the canonical model. **Gate G2 green: byte-identical sequence bytes for every song.** |
| **M6** | **Renderer** | SPU emulation validated; **gate G3 green** (deterministic, bit-identical repeat renders, comparable to reference). Offline bounce. |
| **M7** | **Export** | Surgical patch export; **gate G4 green** — exported files load and play in a third-party player; an unmodified export is byte-identical to its source under preserve-original-stream. |
| **M8** | **UI toolkit decision + read-only piano roll** | Toolkit chosen on the measured criteria in 03-architecture §3.8, with the IME test performed and recorded. Read-only piano roll renders the score with sample-accurate playback. |
| **M9** | **Editing + localization** | Note editing, undo/redo, transport; `en` and `ja` catalogs complete with no missing keys; layout verified in both locales. **Phase 1 complete.** |

## 5.3 Why M3 precedes M5

Stated separately because it is the least obvious ordering decision in the plan.

The emulator is not a nice-to-have reference player. It is the **only oracle that can localize an
AKAO bug to a single opcode at a single tick** (§4.4). Without it, the encoder in M5 would be
written against an unverified decoder, and G2 failures would be ambiguous between decode and
encode errors. With it, M5 is a mechanical step against known-correct event data.

## 5.4 Effort sizing (relative)

Deliberately relative, not in calendar time: this is a marathon and the estimate's job is to show
where the weight sits, not to promise a date.

| Milestone | Relative weight | Note |
|---|---|---|
| M1 container | ▓ | Small — the spec is complete and verified |
| M2 decode | ▓▓▓▓ | **Large** — the reverse-engineering core |
| M3 emulator | ▓▓▓ | Medium-large — bounded by the documented surface, but still a CPU + SPU |
| M4 event diff | ▓▓ | Medium — the harness, plus the long tail of disagreements |
| M5 encode | ▓▓ | Medium — mechanical once M2–M4 are right |
| M6 renderer | ▓▓ | Medium — SPU fidelity, validated against a reference |
| M7 export | ▓ | Small — the mechanism is understood (§2.4) |
| M8 UI decision + piano roll | ▓▓▓ | Large — but conventional work, not research |
| M9 editing + i18n | ▓▓▓ | Large — editing semantics bounded by the opcode set (§5.5) |

**M2 is the project.** Everything else is engineering; M2 is research with an unknown tail.

## 5.5 A constraint that lands at M9, worth planning for at M2

The piano roll can only express what AKAO can encode. Dragging a note to an arbitrary position
requires a delay/duration encoding that the format supports, within its operand limits, and loop
and jump structures impose additional constraints. So M2 must record, per opcode, not just "what
does this mean" but **"what can be legally written back."**

Practically: the edit model should be built on operations that are provably encodable, and the UI
should refuse (clearly, localized) an edit that has no legal encoding rather than silently
approximating it. Discovering this at M9 would be a redesign.

## 5.6 Phase 2 and Phase 3 (not Phase 1)

**Phase 2 — FF8 and FF9. Revised upward after verification.** An earlier revision of this dossier
called Phase 2 "incremental." That understated it. The verified version table (02-formats §2.12)
makes the distance concrete:

| Game | AKAO version | Distance from FF7 |
|---|---|---|
| Final Fantasy 7 | `VERSION_1_0` | — |
| Final Fantasy 8 | `VERSION_3_1` | Five versions later |
| Final Fantasy 9 | `VERSION_3_2` | Five versions later, plus breaking opcode-mapping changes |

Between them sit **two different header sizes** (`0x20` at `VERSION_2`, `0x40` from `VERSION_3_0`)
and **at least two sample/instrument layout changes**. So Phase 2 touches the sequence codec *and*
the instrument and sample layer, and the version seam must cover both.

The mitigating factor: VGMTrans already implements all seven versions, so this is porting and
validating rather than original research. But it is **not** "the same codec with a flag," and it
should not be budgeted as though it were.

**Phase 3 — SPC / SNES (FF4, FF5, FF6). Revised downward after verification.** This is still
**two features with very different costs**, and conflating them remains a planning risk — but the
second is substantially cheaper than an earlier revision of this dossier implied.

An SPC file is a **complete machine snapshot**: a `0x100` header, 64KB of SPC700 RAM, ~128 bytes
of DSP registers, and CPU registers. It is not a sequence format — it is a savestate of a running
sound subsystem **[C]**.

| Feature | Cost | Why |
|---|---|---|
| **Import for playback/analysis** | Low | Emulate SPC700 + S-DSP. Small, well-documented, fully self-contained in 64KB. Register taps (§3.2) give note events **without reverse-engineering any driver** |
| **Import as an editable score** | **Medium**, not very high | See the find below |

**The find that changed this estimate.** VGMTrans implements **Square's SNES AKAO**
(`src/main/formats/AkaoSnes/`), and its version enumeration names exactly the games in question:
`AKAOSNES_V1` = **Final Fantasy 4**; `AKAOSNES_V3` = **Final Fantasy 5**, Hanjuku Hero, Seiken
Densetsu 2, FF Mystic Quest; `AKAOSNES_V4` = Romancing SaGa 2, Live A Live, **Final Fantasy 6**,
Front Mission, Chrono Trigger, Romancing SaGa 3, Gun Hazard, BS games. **[V]**

So the SNES opcode and instrument semantics for FF4, FF5 and FF6 are **already reverse-engineered
upstream, under the same zlib licence**. The earlier claim that this would be "three separate
efforts, each approaching FF7-scale" was too pessimistic and is **withdrawn**.

**What remains — and it is not nothing.** `AkaoSnes` is built to locate AKAO data inside a **ROM
image**; the source notes that it uses a scanner and a filegroup matcher. Our input is an **SPC
RAM snapshot** of an already-running driver. So we inherit the hard part — the format semantics —
but still need an SPC-RAM locator to find the sequence and instrument structures inside a 64KB
dump. That is real, bounded work against a known format, not open research.

The user's position is that SPC is **import, and a future feature** (D1). The open question that
would determine Phase 3's size — whether SPC is ever an export *destination* — is OQ-4. If SPC is
import-only, we never have to solve writing back into an unknown SNES driver, and Phase 3 is
dramatically cheaper.

**Phase 4 and beyond — custom sample banks.** The bank linker (D2, §2.9), which requires laying
out new ADPCM in SPU RAM and rewriting instrument pointers. Deferred, and the largest deferred
feature.

**Executed later (2026-10-25 note):** this §5.6 text is the 2026-10-04 plan, kept as the milestone record.
SPC import *and* export shipped (docs/87, docs/108), and the sample-bank builders exist (docs/81, 118, 142).

## 5.7 Standing practice for the whole marathon

- Gates G1–G4, once green, run on every change and are never skipped (§4.11).
- Every format fact learned in M2 is committed to 02-formats-psf-akao.md **with its citation**,
  at the time it is learned, not reconstructed later.
- Fixtures stay out of the repository (D9).
- The UI toolkit decision is made once, at M8, on evidence (§3.8) — not incrementally by accident.
