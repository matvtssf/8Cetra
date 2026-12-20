# 119 — The Xenogears (Square SMD/WDS) input driver, implemented

> **2026-12-20 capability audit:** this is an earlier round's record. Statements about a driver having no output writer (FF8/FF9, FF4-6/SNES, N64, GC, IT, FFX, ...) describe that round, not today: 22 output writers are registered (19 writable, 3 read-only). The current state is `docs/247-effects-destination-capability-audit.md`.

**Round:** 2026-10-21 (same day as the research round that produced
[118-smd-wds-fft-engine.md](118-smd-wds-fft-engine.md)). **Scope:** implement the driver's input and
output in the product — decoder, model conversion, sample bank, plugin registration, shell open path,
psfinfo surface, effect-lane nodes, output verification — and verify it on the real 46-document corpus.

The research round was documents-only by its own specification. This round is the code.

## 1. What ships

| layer | file(s) | what |
|---|---|---|
| decoder + converter | `core/include/akseq/codec/smd/smd_import.h`, `core/src/codec/smd/smd_import.cpp` | structural detection, SMD walk, WDS banks, PSX bank synthesis, effect conversion, report |
| driver registration | `core/src/driver/builtin_inputs.cpp` | `xgpsx` `InputDriver` adapter (detection is the decoder's predicate) |
| catalogue / config | `core/include/akseq/config/driver.h`, `core/src/config/instrument_standard.cpp`, `core/src/edit/tempo_range.cpp` | `AkaoVersion::SquareSmdWds`, `Current` row (`OneToOne`, PS1 budget, maxTracks 25), default target **ff9**, instrument profile |
| shell open path | `ui/shell.cpp`, `ui/song_list_dialog.cpp` | detect + import in `openSong` and the song-list preview; install the song's WDS bank; ff9 default target; hand the `(bank, program)` set + drum kit to the instrument tab |
| headless surface | `tools/psfinfo/main.cpp` | `--xg-import`, `--xg-render`, `--xg-tracks` |
| tests | `tests/xg_import.cpp` (295 checks), `tests/xg_to_ff9_conversion.cpp` (71 checks) | fixture-free synthetic image (incl. the octave-in-repeat regression) + 46-file census + corpus walk-key digest + laws + render; FF9 and FF7 output chains |
| effect nodes | `core/include/akseq/edit/effect_nodes.h`, `core/src/edit/effect_nodes.cpp` | five typed nodes (docs/118 §12.3), en+ja |
| output fix | `core/src/codec/akao/akao_encode.cpp`, `core/src/driver/builtin_outputs.cpp` | V1_0 octave state for absolute-key models + the 16-bit size fallback |

Commits: `cac0199` (input driver), `15653bf` (output side), `f28e180` (effect nodes), `ef1bf01` (reverb profile), `62d0968` (the oracle comparison). The research
document is `224cccb`.

## 2. The decode, in one pass

Detection is structural and cheap: a PSF1 text image with a valid `smds` bank at text `0xF0000` (or a
validated one found by scan), plus at least one **real** `wds ` bank. The driver's own template header
(bank 251, text `0x40940`) is skipped, which is the trap the research round recorded: an image with only
the template must not be claimed.

The SMD header is little-endian. Decoding follows the measured 128-entry dispatch table (62 opcodes with
no operand, 39 with one, 12 with two, 15 with three; `0x9E` is the only conditional one and is treated as
three). Notes are `status < 0x80` = velocity, next byte `d` → `key = octave*12 + d/19`,
`duration = deltaTable[d%19]` (an explicit byte follows when the table entry is 0); ties (`0x81`) extend
the previous note. The walk is **execution order**, matching the driver: finite `0x98`/`0x99` repeats are
unrolled with the driver's own loop-record state — `0x98` saves the octave base (`sb $a0, 2($v1)` in its
handler) and `0x99` restores it on every loop-back (see §8, the user-reported drift this fixed), `0x9A` breaks on the last pass, `0x91` marks the loop point and `0x90` ends the track (with the
loop when one was marked). Each stream is bounded by the SMD bank's declared length — **not** by the next
track pointer: in the driver-variant documents (901/903/904) the next pointer lands inside the previous
stream, and bounding by it lost events (measured: 903 imported 263 notes instead of 319 before the fix).

WDS banks are parsed from their 16-byte instrument records (`ptBody` in 8-byte units, `ptLoop` from the
sample start, fine/semitone tuning, ADSR rate word, mode word). Sample bodies are copied **verbatim** as
PSX ADPCM through the existing `codec::psx::buildPsxBank`, so the bank keeps the source's loop flags and
loop offsets. The shared bank (id 38) is resolved when a song's own bank does not hold the instrument
(percussion kits in particular). Percussion is the 5-byte record table: the kit is selected by the note's
**KEY** (`octave*12 + d/19`) matched against the record's `note` byte, and the records are baked as
programs (`A1`), including the shared-bank fallback.

**[Correction, 2026-11-13]** This paragraph said the kit was "selected by the note's velocity byte". That
was the docs/118 §7.10 misreading of a zeroed-slot trace (§7.10 now carries the correction and the
disassembly addresses: loader `0x8003B0AC` writes `runtime_table[record.note]`, note-on `0x8003CC84` reads
`runtime_table[key]`). The implemented importer had followed the wrong wording and used the status byte as
an ORDINAL into the record vector, so every drum hit clamped onto the last record — on
`119 Stage of Death` all 749 drum notes played bank 38 instrument 10 (record 4 of 4), the user's
2026-11-13 report "#6 bank 38 program 10 is playing for all the drums". The importer now matches the
record's `note` byte against the note KEY; a key with no record reads the driver's zeroed slot
(bank program 0 / pitch 0 / pan 0 with the status velocity, docs/242), counted and never clamped.

**[Correction, 2026-12-18 — docs/242]** The kit's **field order** was also wrong. The 5-byte record is
`[note, instrument, pitch key, level-unread, pan]`; the percussion note-on (`0x8003CC84`) loads
record+4 as **pan** (`T+0x74 << 8`) and leaves the note's status byte as velocity (`T+0x76`), while
record+3 is never read. The importer had used record+4 as velocity (`0xA8`) and record+3 as pan
metadata, so on `216 Awakening` (2,307 drum notes) every drum's level and pan came from the wrong
bytes; volume slides/ramps (`0xE2`/`0xF8`) were also mapped to `0xA9 ExpressionFade` instead of the
channel-volume lane (`0xA3`). Both are fixed and pinned in `tests/xg_import.cpp`; docs/242 records
the oracle register measurements.

## 3. What each source family becomes in the model

| SMD control | model carrier | note |
|---|---|---|
| channel volume `0xE0`/`0xE1` | `A3` (+`A8` velocity per note) | measured linear product; operands ≥ 0x80 are silence |
| volume slide/ramp `0xE2`, `0xF8` | tick-stepped `A3` (length frames→ticks, target) | 60 Hz frames, VOLUME lane (not `A9` ExpressionFade); a later volume command replaces the ramp |
| tremolo `0xE3`–`0xE7` | `B8`/`B9`/`BA` | rate/depth units converted by shape class |
| vibrato `0xD7`–`0xD9` | `B4`/`B5`/`B6` | as above |
| pan `0xE8`/`0xE9`, slide `0xEA` | `AA`/`AB` | linear law |
| pan LFO `0xEB`–`0xEF` | `BC`/`BD`/`BE` | |
| ADSR overrides `0xC0`–`0xCA` | `AD`–`B3`, `B7`/`BB`/`BF` | re-encoded field commands |
| reverb send `0xBA`/`0xBB` | `C2`/`C3`, header template 3 | per-voice EON send; the driver-wide preset is mapped to AKAO Studio Large (see §3.1) |
| slur `0xB0`/`0xB1` | `CC`/`CD` | |
| portamento `0xD4` | `A4` | duration in ticks, signed semitones |
| pitch bend `0xD0`–`0xD3` | note keys | 1/32-semitone source unit; residual counted |
| tempo `0xA0`/`0xA1`/`0xA2` | `E8`/`E9` | **BPM = 1.21923·operand** (oracle fit C=45212.5, docs/243; VGMTrans's formula is ~3.7 % low) |
| time signature `0x97` | `FD` | |
| program `0xAC`, bank `0xFE`/`0xFC` | flattened `A1` program map | bank identity kept in the report |
| loops `0x91`/`0x90` | `C8`/`CA` | finite repeats unrolled |
| percussion `0xAE`/`0xAF` | `A1` programs + per-hit `AA` pan + status-byte `A8` velocity | record+4 is pan; record+3 is unread; missing key = bank program 0 / pitch 0 / pan 0 |
| position `0xF9` | sequence markers | Markers tab |

Everything with no model representation is **counted and named in the import report**, never silently
dropped: game-side sequence-manager calls (`0xB8`, `0x9C`–`0x9E`), manual key on/off (`0xB2`/`0xB3`),
voice assignment (`0xAA`), the two writes with no consumer (`0xA9`, `0xAD`), master volume (`0xA6`/`0xA7`),
`0xD5`, `0xFD`/`0xFF`, and ADSR forms outside the field commands (`0xC1`/`0xC6`/`0xC7`). `0xD6`
SLIDETOKEY is now modelled (docs/243): the armed state becomes a per-note `0xC0` offset plus an
`0xA4` glide, and `D6 00` clears it.

### 3.1 The reverb profile — measured with PSF-SPU-Player, and how it reaches the output driver

Reverb is a good example of the user's rule "if this driver's reverb is similar to the TOSE reverb
profiles, note how it works but still adapt to the output driver's reverb abilities", so it was
measured rather than assumed.

**How the XG driver's reverb works** (all of it measured from the PSF-SPU-Player register trace of
`103 Bonds of Sea and Fire`, and identical across the 46 corpus images per docs/118 §7.7):

* **Per-voice send:** `0xBA`/`0xBB` are gated writes that set/clear the voice's bit in the SPU EON mask
  (`0x1F801D98/9A`). The trace shows the mask at `0xFDA0` throughout 103, changing at every key-on, and
  the model's `C2`/`C3` carry exactly one of these per event.
* **Driver-wide preset:** the init writes the full 32-word SPU preset block to
  `0x1F801DC0..0x1F801DFE`; the trace's 32 values are exactly the standard PSX **Studio Large** entry
  (`dAPF1 0x00E3, dAPF2 0x00A9, vIIR 0x6F60, vCOMB1 0x4FA8 … vLIN/vRIN 0x8000`).
* **Driver-wide return level:** `REVERB_VOL_L/R = 0x3C00/0x3C00` (`0x1F801D84/86`) — the wet return sits
  at 0x3C00 of 0x7FFF, i.e. the driver is about 47 % wet return, not full.
* The image also carries the whole standard seven-preset table (Room, Studio Small/Medium/Large, Hall,
  Space Echo, Half Echo), so **scanning for a preset block cannot identify the active entry**; the
  active entry comes from the init trace. The importer's `xgReverbProfile` therefore reports "the
  standard table is present" structurally and maps this driver revision to the measured Studio Large
  entry, instead of guessing from the first matching block (the first version of this probe wrongly
  reported Room for that reason, caught by the corpus test).

**How it adapts to the output driver's abilities:**

| XG reverb fact | model / FF9 target | status |
|---|---|---|
| per-voice EON send (0xBA/0xBB) | `C2`/`C3` per track (V3 writer carries them) | **carried** |
| Studio Large preset | `Sequence::reverbType = 3` → FF9 header's reverb template (the same standard preset set) | **carried, verified**: the conversion test re-imports the FF9 document and asserts the template is still 3 |
| driver-wide return level 0x3C00 | no AKAO opcode names a return level; the target's reverb type chooses the preset, not the wet mix | **not carriable** — named in the import report |
| the preset *block* itself | AKAO's vocabulary has no "load this preset block" command; the target's header selects one of its own templates | **not carriable** — the closest template is Studio Large |

This is the same shape as the TOSE profile treatment (`reverbTypeForSntpType` maps the SNTp driver's
own 0xA3 type onto the AKAO template set; the SNTp reverb *volume* 0xA2 becomes model `0xEA`
ReverbDepth), with one difference worth stating: a SNTp song can name its own type per document, while
XG has **one driver-wide preset** — so the XG importer's reverb mapping is a driver-level constant, not
a per-song field. The importer's report says exactly which preset was mapped and which parts went
container-side; the FF9 export is not left dry and not given a false claim of carrying the return mix.

## 4. Output: the default target is xgpsx (its own playback driver); FF9 remains the explicit export test

`config::kSourceOutputTargets` maps `xgpsx` → `xgpsx` and the registry registers an `xgpsx` output driver
(`builtin_outputs.cpp` `XgOutput`, playback-only like the GameCube row; a native XG PSF writer is a named
refusal). Before this, Xenogears had no output driver of its own and fell through to the FF9 conversion
target, which made the Player use FF9's `LowestPriority` dynamic allocator instead of the XG row's
`OneToOne` channel policy. The FF9 conversion chain is still tested end to end when FF9 is chosen
explicitly (`tests/xg_to_ff9_conversion.cpp`):

```
XGPSX document -> codec::smd import -> driver::OutputDriver "ff9" -> codec::akao::importFf9
```

with a zero `0xF0000`-byte driver base (the app passes the user's own FF9 container). Results, per-track
note identity against the import's own linearised first pass:

| document | source notes | FF9 notes | articulations | sample bytes | identity |
|---|---|---|---|---|---|
| 103 Bonds of Sea and Fire | 1,038 | 1,038 | 13 | 176,512 | PASS |
| 119 Stage of Death | 2,974 | 2,974 | 8 | 110,240 | PASS |
| 110 Back to Sleep (Short) | 24 | 24 | 1 | 5,712 | PASS (no-loop control) |

The looping version of each song also encodes and re-imports with at least one full pass, and every case
asserts key range, tempo presence and a non-empty converted sample collection.

### 4.1 The FF7 target needed a real fix, for every converted source

The FF7 (VERSION_1_0) writer writes note bytes identity: pitch class × 11 + duration index. The octave
lives in a track's `0xA5` state, and **every non-FF7 importer folds the octave into `Event::key` and emits
no `0xA5`** (the V3 writers derive it; the V1_0 writer could not). So an imported FF8/FF9/XG song exported
to an FF7 host played in the wrong octave — measured on the XG chain: key 76 decoded as 4, key 84 as 0.
Fixed in `layoutImageLessSequence`: it now derives the octave state from the absolute keys (respecting an
explicit `0xA5`, remapping Loop/Jump event indexes), and the `ff7` output driver lays out an image-less
model itself. `tests/ff7_export` (195 checks) + the FF7 half of `xg_to_ff9_conversion` prove the fix.

**The V1_0 size field is 16 bits.** FF8's `407 The Legendary Beast` lays out to 67,413 bytes with its
correct octave state and just under the ceiling without it. The layout is therefore measured: it runs with
the octave state, and if the result no longer fits the header it re-runs without it and says so in the
diagnostics ("this file's notes play in the wrong octave; the FF9 target carries octaves in its own
encoder"). The first version let `size` wrap (a header claiming 1,861 bytes over 67,413) and `ff7_export`
caught it — the fallback is a re-run of the identical pipeline, not an estimate.

## 5. Effect-lane nodes (docs/118 §12.3)

No new `EffectKind` and no new tab (case (c) count: 0). Five typed nodes close the last case-(b) gaps and
docs/114's standing rank-2 miss:

* Pan tab — `PanLfoSlide` (`0xDF` pan-LFO depth fade): two handles (start + landing, or a read-only CUT
  when another depth event interrupts it), same shape vocabulary as the pan ramp.
* Pitch tab — `TransposeSet` (`0xC0`), `TransposeAdd` (`0xC1`), `TuningSet` (`0xD8`, playback-rate
  multiplier, **not cents**), `TuningAdd` (`0xD9`): the persistent pitch state, with an export outcome of
  Native on PlayStation and Dropped on every SNES/NES target (no such register exists there).

Both catalogues (en + ja) carry the names and explanations; the tuning explanation names the target-law
difference. Tests: `effect_nodes` 209 checks, `volume_lane` 169 checks.

## 6. Verification (measured, 2026-10-21)

| check | result |
|---|---|
| `tests/xg_import` | **295 checks, 0 failures.** Fixture-free synthetic SMD+WDS image (detection incl. the template-251 trap, LE header, note byte, loop pair, ADSR words `0x00FF`/`0x5FEA`, tempo law within 0.5 BPM, velocity→`A8`, key 48), the 46-file census (892 tracks, 71,956 notes, per-file equality with the research round's Python oracle, including 901/903/904), the named songs, the law counts on 103, and a 2 s render (peak 3,320 — not silent). |
| `tests/xg_to_ff9_conversion` | **71 checks, 0 failures.** FF9 chain identity on 103/119/110, looped re-import, and the FF7-target identity for all three. |
| full `ctest --test-dir build-smd` | **142/142 passed.** |
| 46-file corpus vs the round's census | tracks and notes identical for **46/46** files (the two driver-variant documents only match once the track bound is the bank length — see §2). |
| app open path, through the MCP seam | opening `XGPSX/103 Bonds of Sea and Fire.psf` reported `tracks=21`, `bpm=83.2053` at the time; the corrected tempo law (docs/243) gives **82.909** and the same `meter=3/4` and loop `0..5473`. |
| `--selftest-psx` | `PASS psx xgpsx: driver=xgpsx tracks=21 notes=1038 bank=installed sourceBank=kept reverb=3/Studio Large target=xgpsx fileDefault=xgpsx/xgpsx session=xgpsx exportDefault=xgpsx`; all other rows still PASS. |
| `--ui-strings` | 77 of 77 resolved PASS (both catalogues). |
| PSF-SPU-Player sequence comparison | after removing the constant 60 ms driver-init latency, **103: 121/121 onsets (100 %)** and **119: 462/488 (94.67 %)** align within 30 ms with our model's notes; per-voice pitch intervals are preserved on every unambiguous onset (**17/17** and **10/10**). See §6.1. |
| PSF-SPU-Player oracle, reverb | the 103 trace's 32 preset writes equal the standard Studio Large entry and REVERB_VOL = 0x3C00/0x3C00 — the measurement the template mapping and its report sentence are based on. The image carries all seven standard presets, which is why the mapping uses the measured active entry (see §3.1). |
| screenshots | `scratch/smdwds/xg-rack-103.png`, `xg-rack-103b.png` — the document open in the shipping app: title, 21 tracks, 1,038 notes, 83.21 BPM, 3/4, the 13 flattened WDS programs, `#loop` markers, piano roll, Tempo/Volume/Pan lanes, Main…Reverb tabs. Looked at, not just captured. |

### 6.1 Comparing our sequence with the PSF's own output (PSF-SPU-Player MCP)

The round's oracle comparison, run through the PSF-SPU-Player MCP server (`tools/psf_mcp_client.py`,
which speaks the server's stdio JSON-RPC). The oracle's register trace gives the REAL driver's note
onsets: each `KEYON_LO`/`KEYON_HI` write, plus the `PITCH` in force for that voice at that instant.
Our side is the imported model's note onsets (the round's SMD decoder; the C++ importer matches its
census exactly, so the comparison is against the same sequence the app plays), converted with the
tempo law `BPM = 1.2236 · operand` at PPQN 48 used by that historical comparison; the corrected
constant is `BPM = 1.21923 · operand` (docs/243).

Two properties of the trace have to be handled or the comparison is meaningless, and both are stated
rather than hidden:

* **Startup latency.** The trace starts after the driver's init, so the oracle is late by a constant:
  found by maximising onset matches, it is **60 ms** on both songs. Without removing it every onset
  "mismatches" by the same 60 ms.
* **PITCH is not a note frequency.** The oracle's own `midi` assumes `0x1000 == 44100 Hz`, which holds
  only for a sample recorded at 44.1 kHz with root key 60; XG's samples have their own recording rates,
  so absolute MIDI is shifted by a constant per voice (measured root offsets: +72.02 st on 103's
  voice 8, +40.93/+52.17/+72.06 st on 119). Pitch is therefore compared as a per-voice **interval
  contour** after removing that constant, not as absolute MIDI.

| song | oracle key-ons | our notes (12 s) | onset times matched (30 ms) | unique-onset pitch intervals |
|---|---:|---:|---:|---:|
| 103 Bonds of Sea and Fire | 121 | 121 | **121/121 (100.00 %)** | **17/17 (100.00 %)** |
| 119 Stage of Death | 488 | 474 | **462/488 (94.67 %)** | **10/10 (100.00 %)** |

The per-second onset counts agree as well (103: PSF 10,10,9,9,9,10,9,11,8,12,12,12 vs ours
10,11,8,11,7,11,8,11,8,12,13,11). 119's 14 extra oracle key-ons are consistent with the driver
re-triggering a voice at a chord/drum onset and with window-boundary notes; the pitch-interval check
uses only onsets where exactly one key-on and one model note share the aligned time, so its 10/10 is
not an artefact of ambiguous pairing. This is the measured answer to "does our sequence play what the
PSF plays": the same notes at the same times, with per-voice pitch contours preserved.

The raw payloads are in `scratch/smdwds/oracle_103_*.json` / `oracle_119_*.json` and
`oracle_compare_result.json`; the scripts are `compare_with_psf_oracle.py` and
`compare_pitch_unambiguous.py`. (These are scratch measurement scripts, per AGENTS §6b — not product
tools; the product does not depend on the external oracle.)

**Teardown note, said honestly:** the selftest processes print their full PASS report and then exit
`0xC0000409`. This is the known pre-existing in-app MCP shutdown issue documented in docs/115 §"The
teardown exit code, said honestly" and docs/89 §4.1: the working directory's `akseq-settings.txt` has
`mcpActive=1`, and every akseq-qt binary in this checkout — including one built before this round —
shows the same code. It is not in any path this round touched.

## 7. Known limits and deliberate deviations

* **LFO rate/depth units.** The source's rate/depth operands are converted by shape class from the
  measured laws (docs/118 §7.12): tremolo fits 120/P Hz, the pan-LFO and vibrato rate laws are still open
  (docs/118 §13 U-2). The fixed-waveform LFO functions are zero-filled in all 46 images, so their wave is
  converted to the nearest measured AKAO form and the report says so.
* **Pitch bend** is baked into note keys (1/32-semitone source unit, quantised to the key it can carry);
  the residual is counted. This is a deliberate deviation from the research document's §12.2 sketch of
  "transpose + tuning residual": the five typed nodes now exist and can express that route for edited or
  FF7-native streams, but the importer's baked-key form is what the FF9 chain preserves note-for-note
  (§4), and it needs no new law for the tuning multiplier.
* **Slide durations** (`0xE2`/`0xEA`/`0xF8`) are musical ticks (docs/243); **ADSR fields** are
  re-encoded, not copied; **reverb** is mapped to the AKAO Studio Large template (type 3) with the
  per-track send carried and the driver-wide return level/preset block named as container-side in the
  report (§3.1); **drums** are baked as programs and the kit's per-key identity stays in the report;
  **bank identity** is flattened (a future slide-table writer mode can restore it).
* **FF7 target:** the 24-track ceiling and the V1_0 16-bit size field are format limits, not importer
  choices (see §4.1). The FF9 target is the lossless export one; playback defaults to the XG driver's own
  `xgpsx` target (docs/243).
* **Corpus range:** the 46 XGPSX documents are the measured set; the driver was not tested against a
  retail Xenogears disc image or another Square SMD game.
* A cosmetic note: with a self-contained PSF, the status bar's "enclosed samples only" hint also shows
  for an XG import (the file *is* self-contained; the second clause suggests opening a library that does
  not exist). The sentence is shared with the other PlayStation sources and was not changed here.

## 8. Post-report fix — the octave state inside counted repeats (user report, 2026-10-21)

The user's report: *"some songs cycle through octaves but don't reset back so octaves either
progressively get higher or lower."* It is exactly right, and it was a real importer bug.

**How the driver does it** (its own handlers, disassembly in `scratch/smdwds/opcodes/disasm/`):

* `0x98 REPBEGIN` (0x8003CEF0) pushes a 12-byte loop record whose byte +2 is the **octave base at the
  repeat** (`lbu $a0, 102($a2)` / `sb $a0, 2($v1)` at 0x8003CF2C-0x8003CF34).
* `0x99 REPEND` (0x8003CF38), on every loop-back, restores that base before jumping to the body
  (`lbu $v1, 2($a1)` / `sh $v1, 102($a2)` at 0x8003CF74-0x8003CF88). The final exit pass does **not**
  restore it (its pop path only decrements the depth) — so after a repeat finishes, the octave in force
  is the last pass's.
* `0x91`/`0x90` (the song loop) save/restore the same way into T+0x23 (0x8003CE04, and the 0x90 wrap
  path at 0x8003CDB4-0x8003CDC8), which is why a loop body can also step the octave without drifting
  across song iterations.
* The research round's Python decoder already implemented this (VGMTrans lineage) — the **C++ walk did
  not**, so the imported model carried the octave across repeat iterations.

**Impact, measured.** Writing the old and driver-faithful walks over the whole corpus: **38 of the 46
songs step the octave inside a counted repeat**, and the old walk changes up to 810 of a song's 3,088
note keys (104), with the worst single note 468 semitones away at 216 — a repeat body that steps one
octave per pass and is unrolled many times. This is the drift the user heard.

**Proof the fix is the driver's behaviour, not an interpretation.** A synthetic octave-repeat track was
patched into a real XG PSF with the round's own tools (`scratch/smdwds/effects/scripts/synth.py`):

```
AC 02  94 03  98 03  95  note(48)  99  note(48)  90
```

The **real driver** (PSF-SPU-Player MCP, `open_song` + `register_writes`) keys all four notes at the
same PITCH: four key-ons at 0.045/0.757/1.483/2.211 s, all PITCH raw **765** (one distinct value). The
fixed walk produces keys `[48,48,48,48]`; the shipped bug produced `[48,60,72,72]`.

**What changed**
* `walkTrack` (core/src/codec/smd/smd_import.cpp): the loop frame carries `savedOctave` (set at `0x98`)
  and `exitOctave` (the first pass's `0x99` value); every loop-back restores `savedOctave`, the final
  pass does not, and `0x9A` breaks to the loop end with `exitOctave` and pops the frame.
* `tests/xg_import.cpp`:
  * a fixture-free regression track in the synthetic image — `98 03 / 95 / note / 99 / note / 90` —
    asserts the three body passes and the post-loop note are all key 48 (the old walk gave 48, 60, 72,
    84 here and is what the user's ear caught);
  * a corpus-wide walk-key digest: all 71,956 walked note keys are hashed (FNV-1a 64) and compared with
    the value the round's reference walk emits (`0x5383B6155B6071DA`), so any future octave-state
    regression on any of the 46 songs fails one assertion.
* `xgSourceNoteKeys()` is exposed from the driver so the test hashes the **walk** (the model's keys are
  changed by percussion baking/transposition and are not a faithful probe of this state).

**Verified after the fix:** `tests/xg_import` 295 checks / 0 failures; full `ctest` 142/142; the
`--selftest-psx` xgpsx row still PASS; the real-driver synthetic trace above. Commits: this fix lands in
the commit that follows `624c5f0`.

## 9. Where the artifacts are

Untracked research artifacts (by design): `scratch/smdwds/` — the Python SMD/WDS/oracle parsers and
censuses (`census/census_final.json`, `opcodes/`, `wds/`, `effects/`), plus the implementation probes
(`check_xg_corpus.py`, `append_smd_import.py`, the wiring patches) and the verification screenshots.
Fixtures (`XGPSX/`, `FF7PSF/`, `FFAPSX/`, …) are never committed.
