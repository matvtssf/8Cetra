# 109 — VERSION_3_2 modulation, pitch slide and slur: measured on the real driver, and what the converter does with them

Measured 2026-10-20 on the user's own FF9 documents through the PSF-SPU-Player oracle
(`C:\AI_Work\PSF-SPU-Player\source\build\mingw32-release\psf_spu_trace.exe`, JSONL register/voice traces).
This is the round that answers "measure the LFOs, pitch shift/pitch slides/slurring" for the FF9 output
driver, and it corrects one earlier measurement that was invalid.

Research artefacts (scratch only):
`scratch/psxresearch/impl_ff9writer/` — `build_modprobes.py`, `build_commandprobes.py`,
`build_one_probe.py`, `analyze_modprobes.py`, `scan_ff9_commands.py`, the `mod_*.psf`/`solo_*.psf`
probes, their `trace_*.jsonl`, and the pipeline-export files `export_*.psf` + their traces.
The verification tool is `scratch/verify/ff9_pipeline_export.cpp` (importFf9 → mapEffects →
encodeV3Song → self-contained PSF) and `scratch/verify/ff9_mod_export_probe.cpp`.

## 1. Why each probe runs in a different document's image

An FF9 PSF document's text is PRUNED to the code paths and data its own song uses (docs/79 §79.14,
docs/70 §2.1). A synthetic sequence spliced into 119 Fanfare's image therefore reaches the *A1 direct-art*
path as no-ops, and a `B8`/`A4` handler only if that song itself uses `B8`/`A4`. Two consequences:

* The probe for a command must use a document whose song USES that command. `scan_ff9_commands.py`
  walks all 108 documents with the reconstructed union table (docs/71 §3) and reports the users:

  | command | users in the FF9 corpus | probe document chosen |
  |---|---|---|
  | `A4` pitch slide | **only `416 Final Battle`** (20 events) | 416 |
  | `B8`/`B9`/`BA` tremolo | **only `416 Final Battle`** (3/3/8) | 416 |
  | `B4`/`B5` vibrato | 60 documents | 119 (shape 6), 118 (shape 4) |
  | `CC`/`CD` slur | 10 documents, e.g. `315 Slew of Love Letters` (8/8), `121 Boss Battle` (7/5) | 315 |

  This also settles a previous error: **docs/104 §1.4 measured `0xCC` in 119 Fanfare's image, and 119 never
  uses CC (scan: 0 events), so its slur path was pruned and the "new KON, no re-attack suppression" result
  was a measurement of the wrong image.** The measurement below uses 315, which uses CC *and* CD.
* An LFO *form table* is likewise per-document state. A synthetic probe asking for a form the image does
  not carry renders **flat**: 119's image renders shape 0 flat (119 uses only shape 6); 118's image renders
  shape 5 flat (118 uses only shape 4). The form used by the song is present and works.

Probe stream shape: `FE 00 66 66` (120 BPM), `FE 14 00` (16-slot path, one full-range region), `A5 04`,
the command under test, one note + tie (384 ticks held), `A0`, all in one track; a real looped art of the
document so the voice setup is the document's own. The oracle ran 3 s (6 s for the long slides).

## 2. Vibrato — `B4 delay, rate, shape` + `B5 depth` (+ `B6` off)

Cadence: with the LFO running, PITCH is rewritten every **184 frames = 239.7 Hz** — the V3_2 effect clock
confirmed as ~240 Hz (docs/82 §2's 240.000 constant). The arming command itself does not write a register.

Rate (`B4` operand 2, larger = slower), shape 6, depth 0x40, delay 0. Measured period of the PITCH
pattern (`vib_rate1/2/4/8`):

| rate operand | 1 | 2 | 4 | 8 |
|---|---|---|---|---|
| pattern period (frames) | 736 | 1472 | 2944 | 5888 |
| ratio to rate 1 | 1 | 2 | 4 | 8 |

Rate is a `rate`-clock divisor, exactly as docs/82 measures for FF7/FF8: the *number of pattern steps per
cycle scales with the operand*. A 2-entry form (shape 4, in 118's image) at rate 4 gives 1472 frames =
2 entries x rate 4 x 184 frames, confirming **one table entry per `rate` effect clocks** (`lfoRateHz`).
The period for shape 6 above is the form's sub-cycle (its own table in 119's image), so it is reported as
measured; the byte semantics are what the converter carries.

Depth (`B5` operand), shape 6, rate 4, base voice pitch 1825 (`vib_depth10/40/7F/C0`):

| depth | PITCH range | peak-to-peak | notes |
|---|---|---|---|
| 0x10 | 1818..1838 | 18.94 cents | |
| 0x40 | 1798..1878 | 75.36 cents | |
| 0x7F | 1772..1930 | 147.87 cents | |
| 0xC0 | 743..16353 | ~5352 cents (measured extremes) | bit 7 = coarse range; the exact coarse formula is an open item |

The depth is relative to the voice's own PITCH and asymmetric (positive half doubled, negative not), i.e.
the same integer *shape* as the FF7 law in docs/82 §1.3. `B6` stops the modulation.

Delay (`vib_delay24`, delay 24 ticks, armed before the note): the LFO starts 24 ticks after the key-on —
678 PITCH rewrites in the 3 s trace instead of 733. **Armed mid-note** (`vib_midnote`: B4/B5 after a
96-tick note in front of a tie chain) the LFO starts at the arming tick (first non-base write at frame
45063 = key-on 3214 + 96 ticks) — so B4/B5 do not need to precede the note.

Corpus: `B4` shapes in the FF9 set are 1(4), 2(6), 4(32), 5(127), 6(5), 12(1), 0(2) events — **shape 5 is
the FF9 norm**, not FF7's shape 6. Delay 48/41 and rates 1..30 are the common operand pairs.

## 3. Tremolo — `B8 delay, rate, shape` + `B9 depth` (+ `BA` off)

416's image, shape 6, rate 4, note volume 6696 (`trem_depth10/40/7F`):

| depth | VOLL range | as a fraction of the base volume |
|---|---|---|
| 0x10 | 5860..7534 | 1 -/+ 16/128 (0.875x .. 1.125x) |
| 0x40 | 3348..10045 | 1 -/+ 0.5 (0.50x .. 1.50x) |
| 0x7F | 51..13342 | 1 -/+ 127/128 (~0.008x .. 1.99x) |

So tremolo is a **symmetric multiplicative swing of the note's own volume by ±depth/128**, which is exactly
what the model player already renders (`boost = ((depth & 0x7F)/128) * scale * wave`). Cadence 240 Hz,
`trem_rate1/4` periods 736/2944 frames = the same `rate`-clock law as vibrato (one-sided test: rate 24 is a
slow ramp). Depth 0x7F is full swing; there is no bit-7 coarse jump in the tremolo operand (0x7F is already
~100 %).

## 4. Pitch slide — `A4 length, signed semitones`

416's image. Base PITCH for the probe note is 684. `A4` interpolates the written PITCH in **equal
register-unit steps** from `base` to `base * 2^(semitones/12)`:

| A4 operands | writes (PITCH) | first -> last | step | duration measured |
|---|---|---|---|---|
| `04 0C` (length 4, +12) | 4 | 855 -> 1368 | +171 | 882 frames (~2 ticks) |
| `0C 0C` (12, +12) | 12 | 741 -> 1368 | +57 | 4464 frames (~10 ticks) |
| `2A 0C` (42, +12) | 42 | 700 -> 1367 | +16/17 | 17,617 frames (~40 ticks) |
| `78 0C` (120, +12) | 120 | 689 -> (ramp) | +6 | 51,771 frames (~118 ticks) |
| `04 F4` (4, -12) | 4 | 598 -> 342 | -85/86 | 882 frames |

`+12` ends at 1368 = 2 x 684 exactly; `-12` ends at 342 = 684/2 exactly; `length 4, semitones 0` writes
nothing (no slide). Duration is measured as about `length - 2` sequencer ticks; the *unit* is the sequencer
tick (length 42 ≈ 40 ticks, length 120 ≈ 118), which is the same unit the FF7 model and docs/11 §11.17
assign to the operand, so the **bytes map identity**. The step is linear in the PITCH register (not in
cents), one step per tick-ish for large lengths; small lengths drain one step per 240 Hz update, which is
why length 4 takes 2 ticks rather than 4.

## 5. Slur — `CC` (on) and `CD` (off) — the corrected measurement

315's image, tracks of abutting notes at 96 ticks each. With no slur command a note boundary writes
`KEYOFF`+`KEYON` at the same frame (release and re-attack; V3_2 has no early cut — docs/104 §1.4 already
fixed that, and these traces show the full written span again).

| probe | at the note boundary | meaning |
|---|---|---|
| `CC, note1, note2` (`slur_abut_on`) | just a **PITCH** write (retune 2549 -> 2861); no KEYOFF, no KEYON | the sounding voice is RETUNED into the next note |
| `note1, note2` (`slur_off_pair`) | KEYOFF + KEYON, PITCH pair | baseline re-attack |
| `CC, note1, note2, note3` (`slur_persist`) | each boundary = PITCH only | the flag persists across notes |
| `CC, note1, note2, CD, note3` (`slur_cd`) | boundary 1 = PITCH only; boundary 2 = **KEYOFF+KEYON** | **CD really clears the slur on V3_2** |
| `CC, note1, REST, note2` (`slur_rest`) | a rest releases the voice (KEYOFF) and note2 re-attacks | the flag is cleared by a rest as well |
| `note1, CC, note2` (`slur_between`) | boundary 1 = KEYOFF+KEYON | a CC placed between the notes does not slur that boundary: the flag has to be set when the note that will be retuned STARTS |

**This corrects two earlier statements.** `0xCD` was being DROPPED by the effect map as "a literal no-op in
the V3.x drivers" (from FF8's handler table, docs/64 §6.2); on VERSION_3_2 it is not a no-op — dropping it
let a converted slur run to the end of a track. It is now identity. And docs/104 §1.4's "0xCC does nothing"
came from 119's image, where the slur path is pruned; in a document that uses the command the retune is
plain in the trace.

Current rules the converter should consider: emit `CC` before the first note of a legato run (the flag is
latched at that note's onset), keep it on through the run, and emit `CD` (or a rest) after it. That is the
FF7-model player's own slur representation, so the two drivers agree byte for byte.

**Documentation this supersedes.** docs/104 §1.4's slur row and its §6 open item 1 ("V3 `0xCC` handler
semantics — the synthetic test shows no re-attack suppression... a trace on a retail FF9 song that uses
`0xCC` would settle the difference") are settled: 315 buys `CC` 8 times and the retune is real. docs/77 §2's
FF9 column for `0xCD` still says "no-op" and should be corrected to "clears the slur flag (measured); the
next note boundary re-attacks". The `nes_to_akao.h` fallback comment ("a target without legato falls back
to `0xCD SlurOff`") also assumed `CD` is the format's per-note cut; on V3_2 it is slur-off and there is no
cut to restore, so that comment's wording is stale (the emitted byte is still benign).

## 6. What the round changed in the product

* `core/src/codec/akao/akao_effect_map.cpp`: `0xCD` is **identity** (was dropped, with a diagnostic). The
  header documents the measured modulator/slide/slur laws. `A4`, `B4/B5/B6`, `B8/B9/BA`, `BC/BD/BE`, `CC`
  were already identity and are now pinned by tests.
* `core/include/akseq/codec/akao/akao_effect_map.h`: the measured law notes, and `0xCD` removed from the
  "cannot survive" list.
* `core/src/codec/akao/akao_ff9_import.cpp` / `akao_v3_encode.cpp`: no code change was needed for the
  modulator bytes (the importer already preserves every command 0xA3..0xE0 with its operands, and the
  writer emits opcode+operands for them); the tests below now prove it end to end.
* Tests (`build-ff9w`):
  * `tests/akao_effect_map.cpp` — `[3b]` asserts A4/B4/B5/B6/B8/B9/BA/BC/BD/BE/CC/CD are identity with
    their operands on both V3 targets and nothing is dropped; `[3]` moves CD to the identity class and
    uses `0xD0` (still dropped) for the branch-destination-retarget test. 184 checks, 0 failures.
  * `tests/v3_encode.cpp` — `[4d]` maps+encodes a model carrying all of them, asserts the exact V3_2
    stream byte for byte, re-imports it through `importFf9` and asserts every byte comes back (incl. the
    CC/CD pair and `droppedCommandEvents == 0`), and repeats the encode for the V3_1 overlay. 189 checks,
    0 failures.
  * `tests/ff9_import.cpp` — the fixture-free synthetic image's track now carries the same bytes and the
    importer is asserted to carry each into the model. 2437 checks, 0 failures.

## 7. Real-driver verification of the encoded file

`scratch/verify/ff9_pipeline_export.cpp` takes a source FF9 document through
**importFf9 -> mapEffects -> encodeV3Song**, lays the tail over a chosen document's 0xF0000-byte driver
prefix and writes a self-contained PSF. That file was traced, and compared with the source's own trace.

* **Slur + CD: exact.** `export_slurcd416.psf` (source `mod_slur_cd.psf`, base 416) reproduces the source
  event stream frame for frame: `PITCH 2549` at 3214 with KEYON, `PITCH 2861` at 45063 (retune), and
  `KEYOFF + PITCH 2549 + KEYON` at 87172 (CD clears). Same for source trace. That is the CD fix proven on
  the real driver, not just in a byte assertion.
* **Pitch slide: exact.** `export_slide.psf` (base 416): the 12-write ramp 741, 798, ..., 1368 at exactly
  the source's frames.
* **Tremolo: the same law.** `export_trem.psf` (base 416): 733 VOLL writes, swing 3341..10023 = ±50 % of
  the volume, same 240 Hz cadence as the source (3348..10045).
* **Vibrato: the same law, in cents.** `export_vib.psf` (base 119, which carries form 6): 733 PITCH writes,
  peak-to-peak 74.9 cents, same as the source's 75.4; the absolute PITCH is 4 octaves lower because the
  import->export bank re-bakes the art's pitch, which is an instrument-data matter, not a modulation one.

### Driver-base caveat (found while verifying)

The exported stream carries the importer's baked program-setup commands (`A3/AD/B7/B1/BB/B2`). Those are
legal V3_2 commands, but a base document's PRUNED runtime table may have a zero width entry for one it never
uses (measured copies: 105 has `AD=0`, `BB=0`; 315 has `AD/B1/B2/BB=0`; 416 has all of them). A probe with
`AD 05` spliced into 105's image changes the track's repeat timing (an extra pass at frame 10381 that the
plain probe does not have) — i.e. that image does not consume `AD` as a 2-byte command. Likewise LFO forms:
105's image carries only shape 5 (its song's), 119's only shape 6, 118's only shape 4, so exporting a shape
the base does not carry renders flat. **The FF9 output driver base must be a document whose image carries
the commands and LFO forms the exported stream uses** — section 8 measures this per document and section 9
turns it into the export rule (translate/drop/refuse; 416's unpruned image, docs/79 §79.14, remains the safe
base for verification traces and the rule's suggested base).

## 8. Per-document capability, measured on the real driver (the export bug the Lead hit)

An FF9 document's pruned image only executes/renders what its own song used (docs/70 §2.1, docs/79 §79.14).
The module probes measured this for all 108 corpus documents (built+trace by
`scratch/psxresearch/impl_ff9writer/build_capability_probes.py`, summarised by `capability_matrix.py`,
generated into `core/src/codec/akao/akao_v3_capability_table.inc` by `gen_capability_table.py`):

| capability | measured with | corpus result |
|---|---|---|
| usable LFO form ids | 16 tracks, one form each, depth 0x7F, at rate 1 **and** rate 12 (a form can be flat at rate 1 and full at rate 12, e.g. 105's form 5) | **60 of 108 documents** render at least one form — exactly the 60 documents whose songs use `B4` |
| LFO form classes | same-key 8-form probe on the unpruned 416 image | FF9 has **8 form ids** (8..15 alias 0..7): 0 one-sided up square, 1/2 4-sample sine, 3 flat, 4 square with amplitude ramp, 5/6 sine with amplitude ramp, 7 decay-to-flat |
| `A4` pitch slide | staggered 2-track probe (control note, then the slide 24 ticks later), ramp detection | **only `416 Final Battle`** runs the real slide handler — the corpus's only `A4` user |
| `CC`/`CD` slur | staggered 3-note probe, KEYON count (3 = live CC + CD, 4 = no CC) | **12 documents** — the corpus's CC users |
| `AD`/`B1`/`B2`/`B7`/`BB` | live length table (docs/70 §2.1): a zero entry cannot be consumed | per document, read from the base bytes at export time |

Per-document examples: `416 Final Battle` renders all 8 forms and runs A4/slur; `119 Fanfare` renders form
6 only (its own shape); `105 Vivi's Theme` renders form 5 only, no A4, no slur; `118 Battle` renders 0 and 4;
`315 Slew of Love Letters` renders form 5 and runs slur. `416 Final Battle` is the broadest measured base
(every family, every form), and the rule's suggestions name it.

## 9. The implemented export rule (named and testable)

`akao_v3_capabilities.h` + the FF9 output driver (`builtin_outputs.cpp`) now do this, only when the base
prefix carries a plausible live table (a zero-filled fixture base is left byte-identical) and only when the
caller passes the capability pointer:

1. **Translate, don't silence.** A model LFO form id (FF7/FF8 vocabulary) is mapped to its measured class
   (square / square-ramp / smooth / smooth-ramp / noise) and rewritten to a base form id of that class that
   the base actually renders. The exact id is kept when it already renders, so a base that carries the form
   keeps its bytes. `noise` has no V3_2 form and is dropped.
2. **Drop with a name.** If the base has no form of the required class (or cannot even consume the arm
   command), the vibrato/tremolo/pan-LFO arm and depth events are removed and a diagnostic names the base
   and the shapes; a silent modulator is never exported as a silent one.
3. **Refuse dead commands.** `A4` pitch slide, `CC`/`CD` slur, and the ADSR/volume setters (`AD`,`B1`,`B2`,
   `B7`,`BB`,`A3`) are refused when the base cannot execute them, with the command and base named and a
   measured base suggested; the data-driven live-length-table check also refuses any `0xA0..0xC8` command
   the base's own decoder cannot consume. (The writer's behaviour without a capability pointer — the
   default, and what every pre-existing test uses — is byte-for-byte unchanged, so the Empty instrument-set
   guarantee is untouched.)

Tests: `tests/v3_encode.cpp` `[4e]` (translation to the expected form id, named drop, refusal naming 0xA4 and
the base, unknown/synthetic base scanning, byte identity without capabilities): 219 checks, 0 failures.
`psx_to_ff9_conversion` (zero-filled fixture base) still passes.

## 10. Oracle before/after evidence

`scratch/verify/ff9_capability_export.cpp` builds a converted-PSX-style model (vibrato `B4/B5/B6`, `A4`
slide +12 semitones, `CC` slur pair, volume/expression) and exports it over a chosen base; the files were
traced with the PSF-SPU-Player oracle.

| case | file / trace | result |
|---|---|---|
| 105, **before** the rule (`--no-caps --vibrato-only`) | `cap_vib_105_before.psf`, `trace_cap_vib_105_before.jsonl` | vibrato voice PITCH constant 2048 over 191 writes — **0.0 cents: silent vibrato, the reported bug** |
| 105, **after** the rule (`--vibrato-only`) | `cap_vib_105_after.psf`, `trace_cap_vib_105_after.jsonl` | form 6 translated to form 5 → PITCH 2018..2106, **73.9 cents: audible** |
| 105, full converted song, with the rule | refused, message names `0xA4`, `0xCC`, `0xCD` and suggests `416 Final Battle.psf` | the honest outcome: 105 cannot carry these commands |
| 105, full song, **before** the rule | `cap_full_105_nocaps.psf`, `trace_cap_full_105_nocaps.jsonl` | vibrato voice constant 2048 (**0 cents**); the slide voice reads 128→2169→2048 (dead A4 garbage) |
| 416, full converted song, with the rule | `cap_full_416.psf`, `trace_cap_full_416.jsonl` | vibrato **75.5 cents**, slide ramp 2096→4095 (**+12 semitones**), slur retune as measured |

So: **the measured base must render the LFO form class the converted song asks for**. 105 can render a
translated sine-ramp vibrato but cannot execute slides or slurs; a song that has them must use a base that
does (the rule names 416), and the app now says so instead of exporting silence.

## 11. Real-document import -> export pitch: a real bug, named

The earlier synthetic-probe pitch offset was tested on a **real** document: `105 Vivi's Theme` was put
through `importFf9 -> mapEffects -> encodeV3Song -> export over its own base`
(`scratch/verify/ff9_pipeline_export.cpp`, output `real105_export.psf`,
traces `trace_real105_70s.jsonl` vs `trace_real105_export.jsonl`). The exported document's note PITCH writes
are **~26 where the source writes ~1564** (about 5.9 octaves low), so the import->export of a real FF9
document does **not** preserve playing pitch. This is not the synthetic-probe artifact: the exported
collection holds 40 synthesized arts in first-use order, so the bank's art identity/pitch data
(`articulation.unityKey`/`fineTuneCents` -> the written art record's pitch/unity fields) or the imported note
keys are being lost on the way back out. It is a real defect of the FF9 import->export bank path, distinct
from the modulation work; it is reported here and not fixed this round (it needs its own measurement round:
source art record vs exported art record for the *same* articulation, plus note-key comparison).

## 12. Open items after this round

* RESOLVED this round: the old "the writer cannot read which forms a base carries; needs a base check or a
  use-a-full-image rule" item is closed by sections 8-9 — the capability table is generated from all 108
  documents and the FF9 output driver translates/drops/refuses against it, suggesting `416 Final Battle`
  as the broadest measured base. The old "check real-document import->export pitch" item turned into the
  real bug of section 11 (named, not fixed).
* The FF9->FF9 import/export pitch bug of section 11 (named, not fixed).
* A converted song whose vibrato uses rate 1 on a base where a form is only full at rate >= 2 can still be
  quiet (105's form 5 measured 0.6 cents at rate 1, 143 cents at rate 4); the capability table records a
  form as usable if either measured rate renders it.
* The exact `B5`/`B9` bit-7 coarse law; rate-dependence of form 5 on 105; and a full per-`(form, rate)`
  capability matrix as a follow-up.