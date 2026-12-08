# 235 — Parasite Eve (AKAO PS1 VERSION_2) input driver

Parasite Eve (Square, 1998) uses Square's AKAO sound driver, in its **second generation**: the family
FFRTT calls "2nd Generation" and VGMTrans enumerates as `AkaoPs1Version::VERSION_2`. FF7 is
`VERSION_1_0`, FF8 `VERSION_3_1`, FF9 `VERSION_3_2`. `docs/02-formats-psf-akao.md` §2.12 already
listed the version; this document records what was MEASURED on the rip set and what the importer does
with it.

The importer is `core/include/akseq/codec/akao/akao_pe_import.h` +
`core/src/codec/akao/akao_pe_import.cpp`, registered as the input driver id **`pe`** ahead of `ff7`
(`core/src/driver/builtin_inputs.cpp`), proven by `tests/pe_import.cpp`.

## 235.1 What the rips contain

`PE_PSF/*.psf` (38 documents, ripper `zoopd`, tags `game=Parasite Eve`) are SELF-CONTAINED PSF1 files:
a 16-byte header, one zlib program section, and a `[TAG]` tail. The flattened PS-X EXE text carries

| structure | where (flattened image) | shape |
|---|---|---|
| sequence | `0x0F0000` in every song | 0x20-byte `AKAO` header, 24-bit track mask at `0x10`, track-pointer table at `0x20` |
| sample collection | right after the sequence | 0x40-byte `AKAO` header (`AKAO` + a ZERO size field), `spuDest` @0x10, section size @0x14, first/last articulation id @0x18/@0x1C, then 0x40-byte articulation records, then the ADPCM section |

A collection's articulations are numbered from `startArt` (32 in every rip) and the sequence's `0xA1`
operand is an ARTICULATION ID, not a bank slot — so the importer's bank rows are indexed by
articulation id, which is also what the Player's drum path indexes directly.

## 235.2 How VERSION_2 differs from VERSION_1_0 (all measured on the 38 songs)

1. **Header and pointer table.** 0x20 bytes and a table at `0x20`; FF7 uses 0x14/0x14. A track's start
   is `slot + 2 + readLe16(slot)`, the same rule as FF7.
2. **`0xFC` is an escape, not an opcode.** Tempo, tempo fade, reverb depth, drum on/off, jumps, loops,
   program-change-no-attack, volume fade, the KEY-SPLIT program change, time signature and measure all
   live behind `0xFC <sub>`. `0xE0` is an unknown one-byte command the reference walks past; every
   other byte from `0xE1` up stops the track.
3. **A drum-kit record is SIX bytes** (articulation, relative unity key, u16 attenuation, pan, reverb
   flag); FF7's is five. `Sequence::drumKitRecordBytes` carries the stride so the model's decode, the
   Player's parse and the export-side bake cannot disagree.
4. **Instruments are not a bank table.** `0xFC 0x14 <rel>` names a key-split instrument in the overlay
   (8-byte regions: articulation, key low, key high, attack rate, sustain rate, sustain mode, release
   rate, volume), and the note's key picks the region.

Census over the corpus (`scratch/pe_census.py`): every track of every song decodes with this map — 48
tracks end at `0xA0` and 516 loop; no unknown opcode, no undefined `0x9A..0x9F`. The opcodes actually
used are a small subset (0xA1/0xA2/0xA3/0xA5..0xA9/0xAA/0xAB/0xAD..0xAF/0xB1/0xB2/0xB8/0xB9/0xBC..0xBE/
0xC0/0xC2/0xC3/0xC8/0xC9/0xCC/0xCD/0xD8 and the 0xFC sub-opcodes 0x00/0x01/0x02/0x04/0x05/0x06/0x07/
0x0A/0x12/0x14/0x15/0x16). There is no vibrato, no portamento and no legato in the set.

## 235.3 The measured driver behaviour the bank is built from

Measured through the PSF-SPU oracle (`120 Under the Progress`, 20 s, and `205 Across the View`, 180 s):

* **Sample addressing.** The driver writes `SSA = articulation.start / 8` and `LSAX` from the record's
  loop address, so the bank keeps the driver's own absolute SPU addresses (no re-addressing).
* **Envelope.** The register a voice is keyed with is `play::adsrFromFields` of the ARTICULATION's
  eight fields — except where a key-split region's own attack rate / sustain rate / sustain mode /
  release rate override them. Measured: art 51's record composes 0x80FF/0x5FC8, its region composes
  0x80FF/0x4F08, and the driver writes 0x4F08. Every other sampled art matched its record exactly.
* **Pitch.** The driver's PITCH register is the reference's unity-key fold of the articulation's base
  pitch for C (`unityKey = 72 - coarse`, `fineTune = residual cents`): every sampled register lands on
  an integer key with at most the fine tune's cents of residual.
* **Drums.** A drum note plays at the RECORD's relative unity key (60 in the sampled kit), with the
  record's attenuation and pan, and its reverb flag drives the voice's send.

## 235.4 Two-pass true execution and aligned song loops

The first version of this importer either left raw per-track back-edges (`0xEE`) or fell through
`0xC8..0xC9` without executing counted loops while unrolling `0xFC 0x06`. Both broke multi-track sync:
counted loops inside `0xFC 0x06` bodies exploded when re-expanded, tracks without `0xFC 0x00`
evaluated their budget at 80 BPM, and `maxExecutions = 64` cut short ostinatos early.

The importer now runs two passes in true execution order (`0xC8..0xC9` executed faithfully, `0xFC 0x06`
followed, global tempo map built across all tracks, `0xFC 0x01` TempoFade and `0xFC 0x12` VolumeFade
expanded monotonically, and `0xFC 0x07` holding-loop breakout detected for `209 UB.psf`):

1. **Commensurate looping songs (33 of 36 looping songs):** Every looping track is aligned onto one
   shared song loop `[L_start, L_start + lcm(periods)]` (`L_start = max(loopStartTick)`), splitting any
   straddling event at `L_start` and emitting a single `0xC8` + state snapshot at `L_start` and `0xCA`
   at `L_end`. All tracks stay phase-locked across infinite repeats without overflowing or desyncing.
2. **Non-commensurate drifting songs (`106`, `111`, `201`):** Tracks are unrolled in lockstep using the
   global tempo map to `PeImportOptions::maxSeconds` (default 180 s).
3. **Linear songs (`102`, `104`):** Tracks run once to `0xA0` with no loop markers.
4. **Dynamic allocation & preview-bank silence:** Parasite Eve sessions use `LowestPriority` dynamic
   voice allocation (matching hardware release-tail staggering), and `Player` writes silent looping ADPCM
   blocks at `0x0000`/`0x1000` whenever a real bank is loaded so unpopulated rows (`0..31`) or unused
   drum slots never fall through into the synthetic preview sine wave.

## 235.5 What the importer does NOT do

* A program change naming an articulation the collection does not carry is SKIPPED and counted (the
  driver has no row for it either — the sampled songs never key a voice at a non-collection address).
* A key-split region's own VOLUME byte is read but not applied: all 126 regions in the rip set state 0,
  which the reference reads as unity, so there is no measured law for a non-zero value.
* `0xFC 0x12` volume fades (8 in the whole set) are expanded into `0xA3` steps, because the FF7-shaped
  model has no volume-fade opcode.
* **The pan law is the Player's FF7 law, not Parasite Eve's.** The driver measured L/R ratios of 0.0932
  at pan 119 and 9.46 at pan 9, where the FF7 law gives 0.127 and 7.11. Hard-panned material is
  therefore slightly narrower/wider than the original. Recorded, not silently accepted.
* The drum record's attenuation is applied by the Player's own law (`attenuation / (127 * 128)`), which
  is the reference's; the resulting level was not A/B'd against the driver.
* There is no `pe` OUTPUT driver: an imported song defaults to the `ff9` output target via
  `kSourceOutputTargets` (the closest existing PS1 dynamic-allocation output driver), with
  `reservedVoiceCursor` kept off for `pe` sources so `0xFE` Measure events are not parsed as FF9
  reserved-voice cues.

## 235.6 How it is verified

`tests/pe_import.cpp` (CTest `pe_import`, exits 3 without `PE_PSF/`):

1. a synthetic in-memory VERSION_2 image pins the header, the pointer table, the tempo rescale
   (`0xFC 0x00` → the model's `0xE8` through the 214.998204/218.453333 divisor pair), the direct
   articulation program change, the drum key rule, the six-byte kit decode and a real render;
2. every fixture document must be claimed by `pe` (and by nothing else), import, name only rows the
   bank has, and render audio;
3. for `120 Under the Progress` the measured driver sample starts and ADSR register pairs must all be
   rows the bank built.
