# 98 — PSX input → Final Fantasy IX AKAO VERSION_3_2: conversion-feasibility and mapping specification

**Status:** **specification written 2026-10-19/20; implemented and shipped 2026-10-20 — see §10 and docs/107.**
The header above is the round's own draft state; this document is kept as the mapping specification of record.

**Question this document answers.** The user's chosen default output target is the **FF9 AKAO
`VERSION_3_2` driver** (`config::MusicDriver{"ff9", V3_2, ...}`, `core/include/akseq/config/driver.h:304`;
output writer `core/src/driver/builtin_outputs.cpp` class `Ff9OutputDriver`). Two PSX input families have
to reach it:

| | Family | Games | Source shape |
|---|---|---|---|
| **A** | Sony PSY-Q `SEQ` + `VAB` (`libsnd`) | FF5 PSX (56 docs), FF1 Origins FF1 (36 docs) | MIDI-style 480-tpqn event stream, 16 interleaved channels, VAB program/tone/VAG bank |
| **B** | TOSE `SNTp` | FF6 PSX (85 docs), Chrono Trigger PSX (75 docs) | 32-bit-word events, 48 ppqn, SNTp descriptor + 16-byte bank records + shared sample payload |

**Evidence convention.** `[M]` = measured by this project (probe/document named), `[D]` = driver/document
evidence cited, `[U]`/OPEN = not established. The source references have now landed and are the **source
of truth for the input formats**: `docs/100-psx-ff5-sony-seq-vab.md` (FF5 PSX Sony SEQ+VAB, 820 lines,
every number measured under `scratch/psxresearch/sonyseq/`), `docs/102-psx-ff6-ct-tose-format.md` (the
complete TOSE `SNTp` decode, every opcode and bank field, probes under `scratch/psxresearch/tose/`),
`docs/103-psx-ff6-ct-corpus-and-validation.md` (independent FF6/CT census and oracle validation). This
document reconciles against them; where it still says **OPEN**, it is because docs/100/102/103 record it as
open, and the cell says which document would close it. `docs/101` (FF1/FF2 Origins) landed after the first
pass; its image model and per-song census are docs/101's, while every format law below is docs/100's and
family-wide. Target opcode cells cite `docs/71`/`docs/77` and the writer code.

---

## 1. What AKAO VERSION_3_2 can express (the target in one page)

### 1.1 Sequence vocabulary (all cells from `docs/71` §3–§4 and `docs/77` §2)

| Purpose | V3_2 opcode(s) | Width / operands | Conversion relevance |
|---|---|---|---|
| Note, length from the 11-entry delta table | `0x00..0x83`: `pitchClass = op/11`, `durationIndex = op%11`, table `{192,96,48,24,12,6,3,32,16,8,4}` ticks, **48 ticks/beat** | 1 | the target's normal note |
| Note, explicit length | `0xF0..0xFB` + 1 length byte (`0` = 256) | 2 | any length the table cannot express |
| Tie (extend previous note, no re-attack) | `0x84..0x8E`, `0xFC` + len | 1 / 2 | held notes longer than 256 ticks; joins without re-attack |
| Rest | `0x8F..0x99`, `0xFD` + len | 1 / 2 | explicit silence |
| Next-note length / fixed duration | `0xA2 <len>`, `0xDC <s8>` | 2 / 2 | bulk duration edits |
| Volume (track master) / expression | `0xA3 <0..127>`, `0xA8 <0..127>` | 2 | source CC7 and per-note velocity bakes |
| Volume/expression/pan slides | `0xA9 len,target`, `0xAB len,target` | 3 | ramps (not present in the PSX sources measured) |
| Pan | `0xAA <0..127>`, 64 = centre | 2 | family A: CC10 (64 centre); family B: `0x84` (source centre 0x41 = 65 — one-step mapping) |
| Octave absolute / up / down | `0xA5 <oct>`, `0xA6`, `0xA7` | 2/1/1 | pitch spelling of the emitted notes |
| Transpose absolute / relative | `0xC0 <s8>`, `0xC1 <s8>` | 2 | family B `0x88`/`0xC0` tuning (§4.3) |
| Tuning absolute / relative | `0xD8 <s8>`, `0xD9 <s8>` — **pitch multiplier, not cents** | 2 | fine tune; *not* a continuous bend (sets track state) |
| Pitch slide | `0xA4 <len> <s8 semitones>` | 3 | per-note sweep; the only "bend-like" command |
| Portamento on/off | `0xDA <speed>`, `0xDB` | 2/1 | glide between notes (semantics from FF8: speed byte, 0⇒0x100) |
| ADSR attack/decay/sustain/release + modes | `0xAD`,`0xAE`,`0xAF`,`0xB0`,`0xB1`,`0xB2`,`0xB7`,`0xBB`,`0xBF`, reset `0xB3` | 2–3 | per-note envelope overrides (the instrument bake uses these; neither PSX source sends them — the envelopes are in the instrument data) |
| Vibrato | `0xB4 delay,rate,form` + `0xB5 depth` (bit7 = ±700 vs ±50 cents) + `0xB6 off` | 4/2/1 | LFO with 16 driver wave forms; family B driver vibrato `0xD2/D3`, family A's streamed bends (§5) |
| Tremolo | `0xB8 delay,rate,form` + `0xB9 depth` + `0xBA off` | 4/2/1 | amplitude LFO; family B `0xD4/D5` |
| Pan LFO | `0xBC rate,form` + `0xBD depth` + `0xBE off` | 3/2/1 | auto-pan; family B `0xD0/D1` |
| LFO depth slides | `0xDD`/`0xDE`/`0xDF len,depth` | 3 | ramps of the above |
| Pitch modulation | `0xC6`/`0xC7` | 1 | FM on/off |
| Reverb send per track | `0xC2` on / `0xC3` off | 1 | family A: VAB tone `mode` bit; family B: record `+0xE` bit 2 and `0x89`/`0x8A` |
| Reverb depth | `FE 02 <u16>`; fade `FE 03` | 4 / 5 | family A's reverb type/depth is rip-host config (docs/100 §1.6 — not in the song data); family B has full reverb config `0xA0`/`0xA2`/`0xA3`/`0xA4` (docs/102 §6): its type index can be carried in the FF9 header, delay/volume approximated |
| Loops | `0xC8` start; `0xC9 <count>` until (`0`=256); `0xCA` forever; `FE 08`/`FE 09` branch/break; `FE 06` jump (s16, base = operand address) | 1–5 | source loop markers map to `C8` … `CA` |
| Conditional jump | `FE 07 <cond> <s16>` (34 corpus uses; converter consumes and falls through, `docs/71` §5) | 5 | not used by either PSX source |
| Tempo | `FE 00 <lo hi>`, **BPM = word / 218.453333** (`docs/70` §4: word `0x6666` = 120.0) | 4 | source tempo laws in §4.1 |
| Time signature / measure | `FE 15 <b1 b2>` (measured pairs `(48,4)`, `(48,3)`, `(24,7)`, `(24,6)`…), `FE 16 <b1 b2>` | 4/4 | header metadata, cosmetic |
| Program select | `A1 <absolute art id>` (direct articulation) **or** `FE 14 <slot 0..15>` (16-slot instrument set) | 2 | §4.5 |
| Drum mode | `FE 04` on / `FE 05` off + an 8-byte-record kit inside the block (73/108 songs carry one, `docs/72` §4) | 2/1 | **neither PSX family needs one**: A's drums are ordinary VAB key-split programs, B's percussion is ordinary instrument records (docs/100 §3.2, docs/102 §3.2) — see §4.5 |
| Reserved voices | `FE 10`, `FE 11`, `FE 1D`, `FE 1E`; allocator is dynamic 24-voice lowest-priority (`docs/83` §3) | 2/1 | inherited from the imported model; harmless |
| Track end | `0xA0` (102 FF9 tracks) / `0xFF` | 1 | §4.9 |
| V3_2-only rate fades | `0xE1`,`0xE2`,`0xE4`,`0xE5`,`0xE6` — widths in the table, **semantics unverified** (`docs/71` §10.3; only `E6` occurs, 9 events) | 2/1/3/3/3 | **do not emit**; no source needs them |

### 1.2 Instrument/bank capability (`docs/72`)

* **Collection** at VMA `0x80120000`: header (`AKAO`, id, `spuDest`, `sampleSize`, `startArt`, `nArts`),
  then `nArts × 0x10`-byte **art records** (`u32 sampleStart`, `u32 loopStart`, `s16 pitchMultiplier`,
  `u16 unityKey`, `u16 ADSR1`, `u16 ADSR2` — all sample/loop offsets relative to `spuDest`), then the
  **PSX ADPCM payload** verbatim. Art-id space = **256 absolute ids** (`startArt..startArt+nArts−1`);
  the corpus uses 96 records mostly, 32 in two documents.
* **Instrument set**: 16 slots, each a `u16` pointer (`0xFFFF` unused, `0` valid) to an **8-byte region
  list** `[art, keyLow, keyHigh, attack, sustainRate, sustainMode, releaseRate, volume]`, terminated by
  eight zero bytes. A note picks the **first** region whose `[keyLow,keyHigh]` contains its key — this is
  the target's **multisample/key-split** mechanism and the reason V3.x can play a VAB program faithfully
  (see §4.5).
* **Drum kit**: 8-byte records `[art, relUnity, attack, sustainRate, sustainMode, releaseRate,
  attenuation, pan/reverb]`, bounded by the sequence block; 285 `FE 04` events in the corpus.
* **ADSR composition** (`docs/72` §7, `core/include/akseq/config/instrument_standard.h:177-245`):
  for a melodic region, `ADSR1 = (region.attack<<8) | (art.ADSR1 & 0x80FF)`;
  `ADSR2 = (art.ADSR2 & 0x2000) | ((region.sustainRate & 0x7F)<<6) | sustainModeBits(region.sustainMode)
  | (region.releaseRate & 0x1F) | (art.ADSR2 & 0x20)`; a direct `A1` articulation plays the art's two
  words **unchanged**; a drum record composes with its own bytes 2–5. These laws are **invertible**
  (§4.5.3), which is what makes PSX ADSR bit-exact.
* **Pitch law**: a note sounds at `4096 · 2^((key − unityKey)/12) · multiplier`, where `multiplier` is the
  art's `s16` under `raw > 0 ? 1+raw/32768 : u16(raw)/65536` (`docs/72` §2, FF8's measured law carried
  over). The 24-voice SPU clips the register at `0x4000` (4×), i.e. a sample is usable for +24 semitones
  above its unity key.
* **Budget**: 512 KiB ARAM; the corpus's largest per-song sample set is 428.1 KiB (`docs/72` §8).

### 1.3 What the target cannot express (stated up front, because it shapes the verdict)

1. **Per-note velocity** — an AKAO note carries no velocity field. Any source velocity must be baked as
   `0xA3`/`0xA8` state before the note (§4.4).
2. **Continuous pitch bend** — there is no wheel. `0xA4` is a one-shot slide, `0xDA` portamento glides
   between notes, `0xD8` sets a per-track multiplier. §5 quantifies the cost.
3. **Arbitrary LFO waveforms** — `0xB4` names form 0–15 from a driver table that is not decoded
   (`docs/66` §3.3); periodic source modulation can be matched approximately, arbitrary step-sequences
   cannot.
4. **A song-wide master volume / echo parameters** — the PS1 reverb is a preset index in the header
   (+0x08, **4 in all 108 documents** [M, `probe_ff9_target.py`]) plus `FE 02` depth.
5. **More than 16 instrument slots per song** — 55/56 FF5 songs select ≤16 VAB programs, but
   `220 A New Origin` selects up to program 20 (docs/100 §2.6); its overflow must fall back to per-note
   art selection (§4.5.4). Family B's per-song record counts are ≤22 and may need the same fallback if
   the used-record count exceeds 16 (docs/102 §3.4, to be checked per song at conversion time).
6. **Patterns** (`FE 0E`/`FE 0F`): present in the width table, **0 corpus uses, widths [UNVERIFIED]**
   (`docs/71` §4, §10.1) — do not emit.
7. **`0xE1/E2/E4/E5/E6`** semantics unknown — do not emit.

### 1.4 Target behaviour measured this round (synthetic V3_2 test PSF)

The in-tree FF9 importer assumes FF7's "note sounds `delta − 2` ticks" law
(`akao_ff9_import.cpp:1095`), while the registry says V3.x has no cut for legato to suppress
(`config/driver.h:231-239`). To settle it, this round **built a synthetic FF9 document** (the user's own
`119 Fanfare` driver/sample collection with a 4-track test sequence at text `0xF0000`) and traced it with
the PSF-SPU-Player oracle. Measured (`build_test_psf.py`, `analyze_lawtest.py`):

| Test | Expectation if FF7's cut law held | **Measured on the FF9 driver** |
|---|---|---|
| 3 plain notes, each written 48 ticks (120 BPM; the oracle's own tick measured 423 frames, so a 2-tick cut would move a release ~847 frames earlier) | note-off 2 ticks *before* the next key-on | **the KEYOFF mask and the next KEYON mask are written in the SAME frame** (tracks 0–3 keyed at frame 3214; at frame 23534 `KEYOFF=0xB` for the notes that ended and `KEYON=0x30` for the next two in one frame; the same at 45063) ⇒ **no 2-tick cut**; the notes' releases coincide with the next onsets |
| Tie (`note 48` + `FC 30` + `note 48`) | voice stays up across the tie | the tied voice is **not** in the 23534 KEYOFF mask; it is released at the tick-96 boundary ⇒ tie extends the note |
| Slur (`note`, `CC`, `note`, `CD`, `note`) | second note retunes the sounding voice (no new key-on) | a **new KON is written for the slurred note**: `0xCC` did not suppress the re-attack **on this document's path** |
| Rest (`note`, rest 48, `note`) | second note starts after the rest | second key-on exactly at the tick-96 boundary |

**CORRECTED 2026-10-20 (docs/109 §2):** that slur row was measured in document 119, whose text is **pruned**
and does not carry the live slur path — so it tested nothing. Re-measured in `315 Slew of Love Letters`, which
uses `CC`/`CD`: slur is **real on V3_2** — a following note retunes the sounding voice with **no KEYOFF and no
KEYON** (`PITCH` write only), the flag persists across further notes, `CD` clears it (next boundary re-attacks),
a rest clears it, and the flag is latched at the note's onset (a `CC` written after the first note still lets the
first boundary re-attack). `0xCD` is therefore slur-off, not a no-op, and the writer now writes it as identity
(docs/109 §3). A source with no slur command (both PSX families, docs/110) still needs no `CC`: the full written
span + overlap lanes already reproduce the audible legato.

**Consequence for the user's main concern:** *on VERSION_3_2 an ordinary note already sounds its full
written span and abutting notes key on at the previous note's release frame.* A PSX source whose notes
abut (FF5: **68.9 %** of 63,517 notes end exactly at the next note's onset [M]) converts **structurally**:
write each note with its sounding length; no legato/slur command is needed to avoid the FF7 20 ms gap.
The 2-tick cut the model applies at import is a *model* approximation of the FF7 driver, not a V3 driver
law; see §9 open item 1. (The `0xCC`/`0xCD` handler semantics are no longer a caveat: docs/109 §2 measured them
in a document that carries the slur path — slur retunes in place, `CD` clears — and docs/109 §3 made `0xCD`
identity in the writer.)

**IMPLEMENTED 2026-10-20.** The implementation round finally acted on this measurement:
`akao_ff9_import.cpp` no longer applies the `delta − 2` cut — a V3_2 note sounds its full written span
and abutting notes release on the next onset's frame, as measured above. The measurement was repeated
with five sharper synthetic probes (plain 48-tick, 3-tick, tie, slur, rest); the 3-tick probe is the
discriminator (a `−2` cut would release ~847 oracle frames earlier), and reverting the code fails exactly
the new law checks. See `docs/107` §7.1 for the evidence chain and the test counts.

---

## 2. Family A — Sony PSY-Q `SEQ` + `VAB` (FF5 PSX, FF1 Origins)

**Source of truth: `docs/100-psx-ff5-sony-seq-vab.md`** (FF5 PSX, 820 lines, every number measured under
`scratch/psxresearch/sonyseq/`). This section summarises what the conversion needs and cites it; the
format reference itself is docs/100's.

### 2.1 Container (FF5) [docs/100 §1]

* Each FF5 document is a PSF1 whose decompressed body is a PS-X EXE overlay at text VMA `0x80100000`:
  descriptor `{u32 2, u32 0x0C, u32 0x502C}` (identical in 56/56), **VAB v7 at overlay +0x0C**
  (tables only, `0x5020` bytes), **SEQ v1 at overlay +0x502C**. Text sizes: `0xD00C` ×54,
  `0xCFDD` ×1 (901), `0x20000` ×1 (220). The last 12 bytes of the 54 standard overlays are an unused
  copy of the descriptor (zeroing them gives an identical oracle trace — docs/100 §1.1).
* **Sample bank is shared and lives in `ff5.psflib`**: raw PSX-ADPCM bodies at
  `0x80120000..0x80154AA0` = **215,712 bytes = sum of the 39 VAG sizes**, **no `VAGp` headers**, size
  order from the per-song VAB size table (docs/100 §1.3). The driver opens the VAB with SPU base
  `0x1010` (`0x800678F8(0x8010000C,-1,0x1010)`) and the oracle's SPU start addresses
  (SSA×8) land exactly on `0x1010 + cumulative VAG sizes` — validated for songs 101/104/109/219
  (docs/100 §1.3, §4.5).
* `ff5.psflib` is the **retail US FF5 executable image** (`SLUS_008.79`) with a PSF host stub and a
  marker string `Final Fantasy 5 psf driver v1.1`; the format semantics measured are the retail-lib-linked
  Sony `libsnd` semantics, while reverb type/depth and sequence volume are **rip-host config**, not song
  data (docs/100 §1.2, §1.6). The reverb caveat matters for conversion: the source songs carry no reverb
  type/depth value of their own (§4.4).
* **FF1 Origins** is the other family-A corpus (36 docs; full game images with the VAB+SEQ pair resident
  in high RAM). The format laws below are family-wide; docs/101 (FF1/FF2 Origins) is the source-specific
  reference. Measured in `probe_vab.py` this round: 34 of the 36 FF1 docs share one VAB header shape —
  version 7, 120 programs, 137 tones, 46 VAGs [M].

### 2.2 Sequence model and corpus census [docs/100 §2]

Header: `pQES` (LE of `SEQp`), version 1, **resolution 480 ticks/quarter** (56/56), tempo as
**3-byte big-endian microseconds per quarter note**, rhythm bytes, events at `+0x0F`.
The driver's own header parser computes `BPM = round(60,000,000 / tempo24)` as an **integer**
(disassembled at docs/100 §1.2), which is the tempo law the conversion must use (§4.1).

Events are SMF-style with running status (delta = 7-bit VLQ). Measured over all 56 songs, **150,951
events** (docs/100 §2.6, `probe_census_final.py`):

| Status | Count | Meaning / conversion note |
|---|---|---|
| `9n key vel>0` | **63,795** | note-on; 16 channels |
| `9n key 00` | **63,795** | note-off, expressed as note-on velocity 0 (the only note-off form; no `0x8x` in the corpus) |
| `Bn 07` (CC7) | 5,316 | channel volume; measured voice-volume law is **(v/127)²** (§4.2) |
| `Bn 0A` (CC10) | 1,048 | pan; measured **squared L/R split with hard centre** (§4.3) |
| `Bn 63` (CC99) | 108 | 54 loop-start (`=20`) + 54 loop-end (`=30`) |
| `Bn 06` (CC6) | 54 | loop count, always **127 = continuous** |
| `Bn 00` (CC0) | 2 | VAB bank switch; value 0 = current bank |
| `Cn` | 492 | program change → VAB program index (0–20 used) |
| `En` | **16,117** | pitch bend, **14-bit LSB first**, centre **8192 (0x2000)**, range per VAB tone `pbmin/pbmax` in semitones (§4.4) |
| `FF 51` | 168 | tempo, µs/quarter (47/56 songs have none and use the header tempo; 9 songs ramp: 103/104/109/110/111/201/218/219/220) |
| `FF 2F` | 56 | end of sequence |
| other statuses, `Ax`, `Dx`, other CCs, sysex | 0 | absent from the corpus |

**Two parser traps (both cost a desync if missed, docs/100 §2.3–2.4):** running status also covers
`0xFF` (songs 219/220 write tempo ramps that way); the loop markers are `CC99=20`, then `CC6=<count>`,
later `CC99=30` (not SMF NRPN). Running status is used by **26,153 / 150,951 = 17.3%** of events.

Notes: **63,795 note-ons / 63,795 note-offs**; **278 same-key re-triggers** without an intervening off
(with exactly 278 unmatched offs) — so a converter that pairs on/off intervals gets **63,517** lengths
(the difference from 63,795 is these 278 re-triggers, and the conversion must count them as overlap).
**10.33% of note-ons (6,590) start while another note is already sounding on the channel** (docs/100
§2.10) — genuine channel polyphony, no slur/legato command exists. Maximum simultaneous notes: 10
(docs/100), maximum note-ons at one tick: 8. Key range 21..119; velocity 1..127 with distinct
"levels" (100 dominant, then 120/75/127/90/…); note lengths are dominated by
120/240/480/160/110/960/80/60/320… ticks (all exact at 480 tpq).

A rip-specific caveat: the PSF-SPU-Player oracle plays this driver **~4% fast** relative to the nominal
tempo (0.9608× measured on synthetic 60/120/240 BPM packs, independent of resolution and rhythm bytes;
docs/100 §2.5). It is an oracle-environment property, not a format property — any A/B against the FF5
oracle must allow the factor, and the conversion model itself is the nominal tempo.

### 2.3 VAB v7 and what the songs use [docs/100 §1.4, §3]

* Header (56/56 identical): version 7, id 0, total size 236,224, reserved `0xEEEE`, **35 programs**,
  **43 declared tones (`ts`, stale — do not use)**, **39 VAGs**, master volume 127, master pan 64.
  The real per-song tone count is the sum of its programs' tone counts: **1–57 used tone records per
  song** (101:16, 220:52, 222:57). Program table fixed 128×16 B; **tone table = 16 slots × 32 B per
  program** (512 B/program); VAG size table 256×u16 at VAB+0x4E20 (entry 0 unused, value × 8 = bytes).
* Tone record fields: `prior` (0 in all 936 records), `mode` (0 = normal / **4 = reverb applied**, 661 of
  936 reverb), `vol`, `pan`, `center` (unity key), `shift` (0 or 127 seen), `min`/`max` (real key splits,
  e.g. 101 P5 = 0–50/51–60/61–71/71–120 all pointing at VAG 13), `vibW/vibT/porW/porT` **all 0**
  (no VAB-level vibrato/portamento anywhere), `pbmin`/`pbmax` (pitch-bend range, **units = semitones**
  per measurement; distribution `(0,0)` 615, `(2,2)` 238, `(12,12)` 36, `(6,6)` 12, `(31,31)` 10,
  `(1,1)` 8…), `adsr1`/`adsr2` (raw SPU registers, copied verbatim), `prog` parent (0 everywhere),
  `vag` (1..39).
* **615 of 936 tones have zero pitch-bend range** — most FF5 pitch-bend events are therefore no-ops for
  the tones they are sent to (docs/100 §4.4). This is important for the effects verdict (§5): the audible
  bend users hear is concentrated on the ~321 tones with a non-zero range.
* Per-song VAB subsets: all songs reference the shared 39-VAG bank but only **1–14 VAGs per song** are
  reachable from that song's tone tables; 55/56 songs select programs 0–10 and **220 A New Origin selects
  up to program 20** (docs/100 §2.6, §2.9). That one song exceeds the FF9 target's 16 instrument slots
  (§4.5.2) and needs the fallback.
* What the corpus actually uses (docs/100 §4.7): notes with velocity, program/tone key splits, CC7, CC10,
  per-tone pitch bend range in semitones, per-tone ADSR + reverb flag, VAB master volume/pan, and the
  host's reverb type/depth. It uses **no** expression (CC11), damper, ADSR/VAB-attribute NRPN, or
  streamed LFO — so the conversion surface is narrow.

---

## 3. Family B — TOSE `SNTp` (FF6 PSX, Chrono Trigger PSX)

**Source of truth: `docs/102-psx-ff6-ct-tose-format.md`** (complete driver decode; every opcode
`0x80..0xFF` accounted for) and **`docs/103-psx-ff6-ct-corpus-and-validation.md`** (independent census and
oracle validation). This section condenses what the conversion needs.

### 3.1 Container and sequence model [docs/102 §2, §4]

Overlay at VMA `0x80150000` (FF6 set) / `0x80170000` (CT set):
`+0x00 u32 descriptor version = 2`, `+0x04 u32 bank_off (=0x0C)`, `+0x08 u32 seq_off`;
SNTp bank at `+bank_off`, sequence at `+seq_off`, zero padding after the last track stop.

```
sequence: +0 u8 version (0x22: FF6 74, CT 60; 0x23: FF6 11, CT 15) | +1 u8 ppqn = 48 (all 160 docs)
          +2 u8 header tempo BPM (FF6 40..200 median 110; CT 56..220 median 112) | +3 u8 track count
          +4 .. track_count × u32 offsets;  track data = seq + 4 + track_count*4 + (offset & ~3)
track stream: 32-bit LE words: bits 31..22 delta (10b) | 21..14 opcode (8b) | 13..0 argument (14b)
          delta == 0x3FF ⇒ next word is the full Q14 time value
          opcode < 0x80 = NOTE-ON (pitch = opcode); opcode ≥ 0x80 = command (jump table 0x8003501C)
```

Measured structural facts (docs/102 §4.1–4.3, cross-checked by docs/103):
* `entry[0] = 0` in all 160 docs and `entry[1] = 4` in 159/160 (exception: FF6 `107`, 8) → **track 0
  is the one-word `0x80` stop track**; the first sounding track uses entry 1.
* **The delta is the wait AFTER the event** (added on processing, before dispatch; validated live,
  docs/102 §7.2): an event's **audible onset = the accumulated time before its own delta**. docs/103
  counts onsets with the event's own delta added (`docs/103 §6.2`); docs/102 §7.2 reconciles the two
  conventions and this document uses the **audible** one (it is the driver's own).
* Commands never consume extra words; only the two `0x3FF` escapes do (time, note duration). Every one
  of the 877 FF6 + 798 CT track streams decodes to a clean `0x80` stop or `0x85` jump with no desync.
* Event census: FF6 **206,649 events / 127,897 commands / 78,752 notes / 877 tracks**; CT
  **141,469 / 56,952 / 84,517 / 798** (docs/102 §9). Time escapes 645/0; duration escapes 10/0.
  Tempo: header BPM plus `0xA5` tempo-change events — **515 in 28/85 FF6 songs, 75 in 17/75 CT songs**
  (accelerando/ritardando ramps exist).
* Note word: `pitch = op8 + track+0x34 (coarse) + player+0x16 + trackstate[player,track]+0`;
  `velocity = (arg>>7)&0x78` (0..120 in 8-unit steps); `duration = arg & 0x3FF` (ticks; `0x3FF` ⇒ next
  word = full Q14); `fine pitch = track+0x36 + trackstate+2`. The velocity is an amplitude operand
  (16 levels), and the gate duration alone decides when the driver keys the voice off — there are
  **no note-off, tie, slur or rest events**: a rest is just a delta with no note event (docs/102 §7.1).

### 3.2 SNTp bank — every field resolved [docs/102 §3]

Header: `SNTp`, `+4 u32` original bank size (CD, not used by the PSF song path), `+8 u16` record count,
`+0xA u16` (low byte unused; **high byte `+0xB` is the per-bank global volume byte** used by the note
volume law), `+0xC u32 0`, then `count × 16-byte records`, then a **u16 sample-offset table**
(`table[sample_id]` = sample start offset **in 8-byte units** into the shared sample payload). Table
length is implicit: `(seq_off − bank_off − 0x10 − 16·count)/2` (FF6 76/78/80/82 entries, CT 70/72/74/76/78).

16-byte record (docs/102 §3.2):

| Off | Meaning |
|---|---|
| +0 | not read (0 in both corpora) |
| +1 | **sample id** → bank's u16 table → sample start |
| +2 | **instrument volume** 0..127 (feeds the note volume law) |
| +3 | **instrument pan** (0x40 = centre in data; law compares 0x41) |
| +4 | **base-note / tuning word** (to libsnd's note+fine pitch calculator; e.g. `0x4028`, `0x3D7C`, `0x4800`) |
| +6 | **transpose scaling for positive `0x88` arg** (0/2/12/24 seen; FF6 top: 0×504, 12×199, 2×142, 24×142) |
| +7 | **transpose scaling for negative `0x88` arg** |
| +8 | **ADSR1** (PS1 SPU encoding, e.g. `0x80FF`) |
| +0xA | **ADSR2** (e.g. `0x5FC6`) |
| +0xC, +0xD | not read by the driver (equal/zero; probably carried-over VAB-style fields) |
| +0xE | **flags**: bit `0x04` = reverb send (EON) for this instrument (FF6 641/987, CT 595/762) |
| +0xF | not read (0) |

Sample chain (measured + patch-confirmed, docs/102 §3.3): the lib image holds the global bank at
`0x801F8000` (FF6 count 28 / size `0x5B250`; CT count 38 / size `0x63820`) and the **payload at
`0x80180000`** (length = bank+4 size field); boot uploads it to **SPU byte address `0x1010`**
(transfer register `0x202`). Note-on addressing:
`SSA = 0x202 + table[sample_id]` (SSA in 8-byte register units), verified exactly for instrument 9 in
FF6 101a (`table[44]=0x5E48` → SSA 24650 in the oracle trace) and by three independent patch experiments.
The per-song bank carries a *copy* of the global table entries; its table is **not** an exact prefix of
the lib payload's table in all songs (FF6 18/85 and CT 13/75 are exact prefixes — docs/102 §3.3 OPEN).

### 3.3 Complete command set [docs/102 §6] — counts over all 160 documents

| Op | Meaning (docs/102, measured unless marked) | FF6 | CT |
|---|---|---|---|
| `0x80` | **track stop / end of stream** — releases the track's voices | 877 | 798 |
| `0x81` | **no-op marker**; argument carries the editor-side track index (driver ignores it) | 818 | 723 |
| `0x83` | **track volume** → `track+0x28` (1..128; clamp) | 1,360 | 3,411 |
| `0x84` | **track pan** → `track+0x2A`, `+0x44 = arg<<6`; **0x41 = centre** | 1,848 | 1,865 |
| `0x85` | **loop/call jump** to a slot target written by `0x90..0x97`; counter `0x7F = infinite`, `0x7E` = load count from global, else finite repeat | 780 | 645 |
| `0x86` | marker scan; **never occurs in either corpus** | — | — |
| `0x87` | **instrument change** → `track+0x30` (record index) | 1,394 | 910 |
| `0x88` | **transpose/detune**: `track+0x32 = signed 14-bit arg`; recomputes coarse/fine pitch (`+0x34/+0x36`) by multiplying the arg with the **instrument record's +6 (positive) or +7 (negative) scaling byte**; emitted ≈1.5× per note, i.e. the sequencer writes tuning before most notes | 117,404 | 45,723 |
| `0x89` / `0x8A` | **reverb send ON / OFF** for this track (`track+0x39`; note path uses it for EON) | 634/175 | 631/98 |
| `0x8B` | **external callback** (`gp+0x248`); no hook in the PSF host → silent | 14 | 3 |
| `0x8C` | bit 13 set ⇒ release all track voices; else note trigger/retrigger on an explicitly allocated voice | 16 | — |
| `0x90`..`0x97` | **set loop/call target slot 0..7**: `track+8+slot*4 = ptr_after_cmd+4`, counter `+0x3A+slot = arg`; `0x7F` also saves the player voice mask (song-loop start) | 613/103/35/13/9/3/2/1 | 570/45/14/6/5/3/2/— |
| `0xA0` | reverb work-area base (SPU CNT bits 8..13; called with 0 at song start) | 13 | — |
| `0xA1` | global audio mix/volume setup (fields INFERRED; no audible PSF effect) | 85 | 75 |
| `0xA2` | **reverb volume L/R** → SPU reverb volume registers | 88 | 75 |
| `0xA3` | **reverb type/characteristics** (0..35, 0 = off/room0) from the preset table | 3 | 71 |
| `0xA4` | **reverb delay/time** | 3 | 72 |
| `0xA5` | **tempo change** (BPM): `player+4 = arg`, recompute Q14 per-tick step | 515 | 75 |
| `0xB0`..`0xB8` | **packed per-target config field ops** (field N of a 32-bit config entry; field names INFERRED as voice/VAB-style config words) | ~154 | ~61 |
| `0xC0` | **per-track pitch offset**: coarse signed 6-bit + fine signed 7-bit into `trackstate` | 12 | 16 |
| `0xD0`/`0xD1` | **auto-pan** depth / low-high limits (triangle LFO in the per-tick engine) | 23/21 | 316/39 |
| `0xD2`/`0xD3` | **vibrato** depth / limits (triangle LFO) | 10/10 | 1/1 |
| `0xD4`/`0xD5` | **tremolo** rate / depth | 18/12 | — |
| `0xD6`..`0xDA` | **pitch slide** start/target/progress/curve — **not used in either corpus** | — | — |
| `0xFF` | **loop-body marker word** (`0x003FC000`), written after `0x90 0x7F`; the loop target's `+4` skips it; no harmonic effect | 806 | 678 |

Every other opcode (`0x82`, `0x8D`–`0x8F`, `0x98`–`0x9F`, `0xA6`–`0xAF`, `0xB9`–`0xBF`,
`0xC1`–`0xCF`, `0xDB`–`0xFE`) is a **no-op default handler** and does not occur in either corpus.

### 3.4 The `0x88` tuning stream [docs/102 §6, §7.1]

`0x88` is the dominant command (117,404 FF6 / 45,723 CT, ≈1.5 per note): it writes the track's
transpose state, which is then multiplied by the *current instrument record's* `+6` (positive args) or
`+7` (negative args) scaling byte to produce the coarse/fine pitch offsets added to every following
note. This is the engine's **per-note tuning** mechanism, not a driver LFO; its values are what make the
ports' pitch contours continuous. The scaling byte is measured (record fields resolved), the exact
arg→semitone divisor is not stated in docs/102 — so a converter should carry the driver-computed
coarse (`track+0x34`) / fine (`track+0x36`) offsets rather than re-derive them from the raw arg
[INFERRED arithmetic, measured field roles].

### 3.5 Legato — the audible convention [docs/102 §7.2]

There are no note-off/tie/slur events: each note's 10-bit gate duration decides when its voice is
keyed off, so the engine's legato is a **gate-vs-gap** property. Measured over consecutive same-track
note pairs with the audible onset convention (77,991 FF6 pairs / 83,740 CT pairs):

| | overlap (gate outlasts next onset; old voice still sounding) | exact butt joint (gate ends at next onset) | rest/staccato gap |
|---|---|---|---|
| **FF6** | **5,793 = 7.4%** | **46,646 = 59.8%** | **25,552 = 32.8%** |
| **CT** | **11,383 = 13.6%** | **39,523 = 47.2%** | **32,834 = 39.2%** |

Overlap sizes: median 12 ticks, p95 135/120, max 576/864 ticks. **This is the audibly correct picture
behind the user's "the ports sound mostly legato":** ~60% (FF6) / 47% (CT) of note changes have **no gap
at all** (the next gate begins exactly where the previous ends), and another 7% / 14% keep the old
voice ringing into the new note. The engine adds four more legato-making mechanisms (docs/102 §7.2):
ADSR release tails filling butt joints, reverb send on 65%/78% of instrument records, streamed
`0x88` tuning keeping pitch continuous, and `0xC0` pitch offsets.

**Reconciliation with docs/103 (same data, different onset convention):** docs/103 §6.2 reports 19.7%
(FF6) / 24.9% (CT) "duration overlaps next onset" — its parser adds the event's own delta before
recording the onset, so every onset is shifted forward by the wait that follows the note. docs/102 §7.2
reproduces those numbers exactly under that convention and derives the audible numbers above from the
driver code and a live trace; this document uses the **audible** convention (7.4% / 13.6%). A converter
implemented against docs/103's numbers would over-split tracks by ~2.7× on FF6 — use docs/102 §7.2's.

---

## 4. Mapping laws (source → FF9)

The project routes every source through the **FF7-shaped model** (`docs/83` §1), then
`mapEffects()` → `encodeV3Song()` to the target (`core/src/codec/akao/akao_effect_map.cpp`,
`akao_v3_encode.cpp`). The laws below are written as **source → FF9 event** — the composition of the
importer (source → model) and the effect map (model → V3). Where the current writer cannot carry
something it is called out (§4.5.4).

### 4.1 Timebase and tempo

| | Source (cited) | FF9 | Law | Verdict |
|---|---|---|---|---|
| A tick | 480/quarter (docs/100 §2.2) | 48/quarter | `ff9_tick = round(source_tick · 48 / 480)` on **absolute** ticks, `delta = ff9_tick − previous_ff9_tick` | ≤0.5 FF9 tick quantisation; 3.85% of events sit off the /10 grid [M]; inaudible, the only timing loss |
| A tempo | header/`FF 51` µs/quarter `MPQ`; **driver plays integer BPM = round(60,000,000/MPQ)** (docs/100 §1.2) | `FE 00 <word>`, BPM = word/218.453333 | `word = round(round(60,000,000/MPQ) · 218.453333)`; 168 events; e.g. 101 MPQ 424,929 → 141.22 → **141** → word 30,802 | exact to the source's own integer-BPM resolution (the source already quantises BPM) |
| A oracle caveat | the FF5 oracle plays ~4% fast (0.9608×) — oracle-environment, not format (docs/100 §2.5) | — | when A/B-ing converted output against the source trace, scale the FF5 key-on times by 1/0.9608 | not a conversion error |
| B tick | **48/quarter**, ppqn 48 in all 160 docs (docs/102 §4.1) | 48/quarter | **1:1, no rounding** | exact |
| B tempo | header BPM u8 + `0xA5` tempo events (515/75), each a new BPM | `FE 00 <word>` | `word = round(BPM · 218.453333)`; every header tempo and every 0xA5 change becomes an `FE 00` at the same tick; e.g. FF6 `102` 110 → 24,030 | exact to ≤0.0023 BPM |
| A time signature | rhythm bytes (byte@0xD/@0xE: `(1,4)`×44 etc.) — **measured not a trustworthy signature; no playback effect** (docs/100 §2.8) | `FE 15` | do not invent one; emit `FE 15` only from a real source signature, otherwise leave the target default | cosmetic / dropped-with-report |
| B time signature | none in the data | `FE 15` | default/omit | cosmetic |

FF9's own ppqn is the constant 48 in all 108 documents (`docs/71` §3); there is no per-song tick
resolution to write.

### 4.2 Notes, durations, ties, rests, legato, chords

**4.2.1 Family A note → FF9 note.** Note-on at absolute tick `t_on` (key `k`, velocity `v`), note-off
at `t_off` (`9n k 00`). Sounding length `L = (t_off − t_on)/10` FF9 ticks; gap `G` = next event on the
track. The solver (measured distribution: 68.9% exact butt / 6.7% sounding-past-next-onset / 24.4%
detached over the 63,517 pairable notes [M, `scratch/psxresearch/ff9map/probe_final_numbers.py`];
docs/100 measures overlap more broadly at 10.33% of note-ons, a different definition and the two agree):

* `L == G` (butt joint) → **one note with duration G**. The measured V3 driver has no 2-tick cut and
  keys the next note on at this note's release frame (§1.4), so this reproduces the PSX source exactly.
* `L < G` (detached) → note with duration `L` + **rest** for `G − L` (explicit `FD <ticks>` or a table
  rest). FF5's 110-tick articulations are 11 FF9 ticks (not in the delta table → explicit-length note
  `0xF0+pitchClass`, `0x0B`).
* `L > G` (sounding past the next onset, or the 278 same-key re-triggers) → polyphony/overlap: **chord
  split** (§4.2.4), or if the incoming note is the same key, cut the first at `G` and count it. A tie
  cannot change pitch; for *same-pitch* legato the correct target representation is note + tie (extends
  without re-attack — measured behaviour, §1.4) and `0x84..0x8E`/`0xFC` are available.
* **Control events inside a note's span** (a source CC7/CC10/bend between a note-on and its note-off):
  AKAO time only advances through note/tie/rest events, so the converter emits the note up to the
  control event's tick, then the control event, then a **tie** for the remainder — the tie keeps the
  same voice sounding without re-attack (the standard AKAO technique; the FF9 importer folds ties the
  same way).
* **Velocity** is baked as expression `A8` (FF9 notes have no velocity field). Because libsnd applies
  **velocity²** (docs/100 §4.2) and the FF9 volume/expression path is a **linear** multiplier
  (docs/79 §79.14: `G = E·V·master` → `12600 = (127·100·127)>>7`), the operand must be the squared
  law: `A8 operand = round(127·(v/127)²)`. The corpus has 12,028 velocity changes (18.9% of notes) [M];
  the bake is deduplicated per track (`InstrumentBakeState`).

**4.2.2 Family B note → FF9 note.** Both sides are 48 ppqn, so ticks map 1:1. With the audible onset
convention (docs/102 §7.2), for a source note at tick `T` with gate `D` ticks:
`gap = time from T to the next event on the track`. Then:
* `D == gap` (exact butt joint, 59.8%/47.2%) → **one FF9 note with duration `D`** — the target keys the
  next note on at this note's release frame (§1.4), reproducing the engine's butt joint with the ADSR
  release and baked reverb filling the seam;
* `D < gap` (rest/staccato, 32.8%/39.2%) → note `D` + rest `gap − D`;
* `D > gap` (overlap, 7.4%/13.6%) → the old voice must keep sounding while the next starts: **chord
  split** (the target track is monophonic; the engine itself is 24-voice polyphonic, docs/102 §5), or
  cut at `gap` and count it. Overlap is small (median 12 ticks), so one extra lane covers most cases;
* control events inside the gate: same tie-splitting rule as §4.2.1.
* **Velocity** `(arg>>7)&0x78` (0..120, 16 levels) feeds the engine's volume law (docs/102 §5:
  `base = (record+2+1)·(bank+0xB)·(track_vol_side+1)>>7 − 1`, with pan attenuation) — the track volume
  law is linear in `track+0x2C/0x2E`, and the velocity enters as an amplitude operand. Bake as `A8`
  scaled `v·127/120` (the record volume/pan are carried in the instrument, §4.5.5).
* **Instrument volume/pan** (record +2/+3) and the bank global volume (+0xB) belong to the instrument
  data, not the stream: they map to the FF9 art/region volume and pan, or are baked at program change
  (§4.4/§4.5.5).
* **Track volume/pan** (`0x83`/`0x84`) → `A3`/`AA`; `0x84` centre is **0x41** (65), so the target's
  centre 64 means a one-step mapping (32.. or identity with a note that the source centre is 65).

**4.2.3 Ties and rests.** Both sources express held notes with gate/off timing rather than ties, so ties
are *generated* by the converter only for (a) sounding spans that would exceed one 256-tick note byte
(`note + tie + tie …`), (b) same-pitch legato where the source re-articulates but the engine/target
should not, and (c) carrying a note across interleaved control events (§4.2.1).

**4.2.4 Chord splitting.** An FF9 track is a part, not a polyphonic channel: a new note re-uses/steals
the track's voice. One source part with `n` simultaneous gated notes needs `n` FF9 tracks.
Measured budgets: FF5 needs **≤20 FF9 tracks for one song** (16 source channels + splits; worst
`216 The Decisive Battle`) and its overlap is driven by channel polyphony (max 10 simultaneous notes,
docs/100); FF6/CT have ≤16 source tracks + overlap lanes (overlap ≤13.6% of pairs, median 12 ticks).
FF9's ceiling is **32 tracks** (`docs/71` §1.2, `kMaxModelTracks`), so both fit with margin.
Split rule: keep the source part's `n` most recent notes in `n` lanes; assign each onset to the lane
whose last gate has already expired, else the lowest free lane (same rule as the FF9 allocator); each
lane becomes one FF9 track with a copy of the source part's volume/expression/pan/reverb/tuning state.
The VU consequence is honest: a converted song can use more FF9 tracks than source parts
(101: 12 → 12; 216: 12 → 20; FF6/CT: +overlap lanes).

### 4.3 Pitch

**Family A.**
* `key` is the MIDI key; the VAB tone's `center` is the **unity key**; `art.unityKey = tone.center` and
  the demo driver computes `4096·2^((key−center)/12)·multiplier`. Validated against the oracle's SPU
  PITCH register: key 52/center 84 → **645** = `4096·2^(−32/12)`; key 55 → 767; key 67 → 1534;
  key 64 → 1290; key 60 → 1024 [M, `probe_pitch_law.py`]. Pitch is bit-faithful by construction.
* `shift` → art `pitchMultiplier`: `ratio = 2^(shift/(128·12))`; measured on `101` P0
  (`center=73`, `shift=127`) played at key 60 → SPU PITCH **2047** vs the up-branch prediction 2050
  and the down branch 1827, so shift is **up** [M]. FF9 art raw `= round((ratio−1)·32768)` for
  `ratio>1` (source shift 0..127, always positive; docs/72 §2 law); 127 → ratio 1.0589 → raw **1,930**.
* **Pitch bend** (docs/100 §4.4): data bytes are **LSB first**, 14-bit, centre **8192 (0x2000)**; the
  full-scale range is the tone's `pbmin` (down) / `pbmax` (up) **in semitones**, linear in semitones.
  Measured: `pbmax=2` → +2.0/−2.0 semitones; 6 → ±6; 12 → ±12 (full octave). The bend updates
  sounding voices (a bend before key-on does not affect the next note; whether it is stored for it is
  OPEN, docs/100 §4.4). **615/936 tones have zero range** — a bend on those tones is a no-op. The target
  has no continuous bend event: the conversion analyses each bend run (rate, depth, shape) and emits
  one FF9 LFO/slide (§5), with the per-tone semitone range applied to the depth.
* **Octave spelling**: AKAO's note opcode is `pitchClass + 11·durationIndex`, absolute key =
  `pitchClass + 12·octave` via `0xA5`/`0xA6`/`0xA7`; the converter emits `A5` on octave changes and
  `pitchClass = key mod 12`.
* **Transpose/tuning**: source has no transpose command in FF5; family A fine tune is the VAB `shift`
  only. (FF9 `0xD8` is a signed multiplier, not cents — `docs/64` §6.3 — so any future tuning byte is
  converted by ratio.)

**Family B** (docs/102 §4.2, §6).
* Note pitch = `op8 + track+0x34 + player+0x16 + trackstate+0`; fine pitch = `track+0x36 +
  trackstate+2`. `track+0x34/+0x36` are the **`0x88` transpose state** (§3.4) multiplied through the
  current instrument record's `+6`/`+7` scaling; `trackstate` comes from `0xC0` per-track pitch offset
  (6-bit coarse + 7-bit fine).
* Conversion: the driver-computed **course offset** is a semitone offset → bake it into the emitted
  FF9 key (or `0xC0`/`0xC1` transpose when it is a stable per-track state); the **fine offset** →
  FF9 `0xD8`/`0xD9` tuning, converted by ratio (the FF9 tuning law is a multiplier; docs/83 §5). The
  instrument record's `+4` base-note/tuning word feeds libsnd's note+fine pitch calculator and is the
  counterpart of the FF9 art `unityKey`/`pitchMultiplier` pair (§4.5.5); its exact encoding is resolved
  in docs/102 §3.2 as "base note/tuning word" but the bit split is [INFERRED] there.
* `0xC0` per-track pitch offset (12 FF6 / 16 CT events) → the same coarse/fine treatment.
* There is **no per-note pitch bend** in the TOSE engine (docs/102 §8), so the target loses nothing here.

### 4.4 Volume, expression, pan, reverb — the bake

The FF7 model has no instrument-level volume/pan/reverb, so — exactly as the FF8/FF9 importers bake
drum/region defaults (`docs/72` §11, `docs/79` §79.7.2 option A, `appendInstrumentEffectEvents`) — the
converter **bakes** these as sequence events before the note, deduplicated per track.

| Source fact (cited) | FF9 event | Law |
|---|---|---|
| A: note velocity 1..127, voice gain **(v/127)²** (docs/100 §4.2) | `A8 <v'>` | `v' = round(127·(v/127)²)` (target path is linear; docs/79 §79.14) — bake on change (18.9% of notes) |
| A: CC7 0..127, gain **(cc/127)²** (docs/100 §4.2) | `A3 <v'>` | `v' = round(127·(cc/127)²)`; 5,316 events |
| A: CC10 pan, **squared L/R split with hard centre** (docs/100 §4.3) | `AA <pan>` | source: L full for pan≤64, R = ((pan/64)²) and mirrored above centre; target AA centre is 64 vs source 64 — identity operand, but the **target's pan-split law is not measured for FF9**, so the curve is approximated (report) |
| A: VAB tone `mode` bit 2 = reverb (661/936 records) | `C2` on / `C3` off | bake at program/tone change; the only per-voice reverb routing the source has |
| A: VAB program `mvol`/`mpan` × tone `vol`/`pan` (docs/100 §3) | `A3`/`AA`/region volume | the libsnd note law multiplies tone volume × program volume × master (docs/100 §4.2); fold into the FF9 region/art volume (exact product law is [INFERRED] in docs/100; mark approximated) |
| A: ADSR | **art record** | copy `adsr1/adsr2` verbatim (§4.5.3) |
| A: reverb type/depth | **cannot be preserved** | they are rip-host config, not song data (docs/100 §1.6); use FF9 defaults (header type 4, default depth) and report |
| B: `0x83` track volume (1..128; clamp) | `A3` | operand identity after clamping 128→127 (target volume byte 0..127) |
| B: `0x84` track pan (**0x41 = centre**) | `AA` | map 0x41→64; the target's pan law is approximated as in A |
| B: note velocity 0..120 (8-unit levels) | `A8 <v·127/120>` | the engine's amplitude operand; target linear |
| B: record +2 volume / +3 pan / bank +0xB volume | art/region volume+pan, or `A3`/`AA` bake | engine law (docs/102 §5): `base = (rec+2+1)·bank+0xB·(track_side+1)>>7 − 1` with pan attenuation; fold into the instrument's FF9 volume/pan so the per-voice gain matches |
| B: record +0xE bit 2 = reverb send (641/987, 595/762) | `C2`/`C3` bake | at instrument change |
| B: `0x89`/`0x8A` per-track reverb ON/OFF | `C2`/`C3` | direct mapping; 634/175 FF6, 631/98 CT |
| B: reverb config `0xA0` work area, `0xA2` L/R volume, `0xA3` type, `0xA4` delay | `FE 02` depth + header reverb type | the PS1 reverb preset index is the same hardware preset family the FF9 header's `reverbType` selects; **carry `0xA3`'s type into the FF9 header reverb type** (FF9 corpus only ever writes 4, so a non-4 value is [UNVERIFIED] on the target) and map `0xA4`/`0xA2` approximately (target has depth only); report |
| B: `0xA5` tempo | `FE 00` | §4.1 |
| either: song master volume | none (target has no such command) | drop, count |

### 4.5 Instruments and banks

#### 4.5.1 Family A: VAB tone records → FF9 collection

One FF9 **art per used VAB tone record** of the song (measured **1–57 per song**, docs/100 §1.4 — not
"43": the shared bank has 39 VAG *bodies*, but tone records are per-song and per-program). Art fields:

| FF9 art field | Source |
|---|---|
| `sampleStart` | byte offset of VAG #`vag` in the copied shared payload (VAG-number order; from the 256-entry size table × 8) |
| `loopStart` | one-shots: `sampleStart`; looped: `sampleStart + 16` — the leading 16-byte ADPCM block is silent/zero (docs/100 §1.3: first non-zero byte at bank+0x10) and the driver's SPU LSA was measured at `SSA + 2` words (skip that block) [M]. Whether a given tone loops is not stored in the VAB: it is the sample's own ADPCM **repeat flag** in its final block (psx-spx), which the converter reads from the payload; the driver then plays it as a whole-sample loop |
| `pitchMultiplier` | from VAB `shift` (§4.3) |
| `unityKey` | VAB `center` |
| `ADSR1`, `ADSR2` | VAB tone `adsr1`/`adsr2` — **bit-exact** (same PSX register words; docs/100 §3.3) |

Payload: copy the **39 shared VAG bodies verbatim** (215,712 bytes of raw PSX ADPCM, no headers/no rate
fields — both sides are PSX ADPCM and neither format stores a sample rate separately: the pitch
references are relative, so a copy preserves playback). All 56 FF5 conversions can share one collection
(docs/100 §3.4: the bank is the correct sample source for every song); the per-song VAB's 1–14 reachable
VAGs are the subset its arts reference. Budget: 215,712 B payload + up to 57 arts·16 B ≈ 211 KiB —
well inside 512 KiB before the driver's own tables.

#### 4.5.2 Family A: VAB program → FF9 16-slot instrument set

A VAB program is the target's **key-split instrument**: program `mvol`/`mpan` + tone list with
`[min,max]`, `vol`, `pan`, `center`, `shift`, ADSR and VAG (docs/100 §3.2). FF9's region list
(`docs/72` §3) is the direct mapping:

* `FE 14 <slot>` for each source program change (`0xC0`), one slot per program used.
* Region `[art, keyLow, keyHigh] = [tone.art, tone.min, tone.max]` in source tone order (FF9's
  first-match rule reproduces VAB's range scan).
* Region `volume` = the folded program×tone volume (§4.4; the driver's exact product law is
  [INFERRED] in docs/100 — mark approximated until measured).
* Region `attack/sustainRate/sustainMode/releaseRate`: chosen so the driver's composition law
  reproduces the tone's `adsr1/adsr2` bit-for-bit — set `region.attack = adsr1>>8`, `art.adsr1 = adsr1`,
  `region.sustainRate = (adsr2>>6)&0x7F`, `region.sustainMode = sustainModeFromBits(adsr2)`,
  `region.releaseRate = adsr2&0x1F`, `art.adsr2 = adsr2` (`docs/72` §7 composition; the write-side
  inverse is `core/include/akseq/config/instrument_standard.h:177-245`). **ADSR is exact on this path.**
* **Slot budget:** 55/56 songs use ≤16 programs (fits exactly); **220 A New Origin selects up to
  program 20 (21 defined, 52 tone records)** — it needs the fallback of §4.5.4 for its overflow
  programs (e.g. 16 in the set + `A1` direct-art selection for the rest, or per-note `A1`).

#### 4.5.3 Family A: how a converted song gets the set — **writer gap**

**The current FF9 output writer emits no instrument set and no drum kit**: it writes a minimal empty
16×`0xFFFF` set (so the file re-detects as FF9) and uses direct `A1` arts only
(`core/include/akseq/codec/akao/akao_v3_encode.h:34-47`, `docs/83` §6). The faithful VAB path therefore
has two phases:

* **Phase 1 (no writer change)**: flatten each program to its dominant tone and bake key-split changes
  as `A1` art switches before the notes (`docs/60` §5's mechanism). Cost: multisampled programs play one
  sample across the range (101 P5's four tones collapse; 220/222's many-tone programs worst). This is the
  single biggest Phase-1 fidelity limit.
* **Phase 2 (writer increment, product work)**: emit the 16-slot set + region lists from the source
  program/tone tables; ADSR inversion above is proven; then the Phase-1 bake disappears.

#### 4.5.4 Fallback for >16 programs (220)

For a song using more than 16 programs: map the 16 most-used to slots and bake an `A1` direct-art
selection before each note of an overflow program (the standard one-sample-per-articulation workaround,
`docs/60` §5), or use `A1` for the whole song and bake the key split. Report the count.

#### 4.5.5 Family B: SNTp records → FF9 collection

One FF9 art per **used SNTp record** (≤22 per song, docs/102 §3.4), with every field now resolved:

| FF9 art field | SNTp source (docs/102 §3.2) |
|---|---|
| `sampleStart` | `8 · table[record[+1]]` in the shared payload (`0x80180000`) — the exact chain is `SSA = 0x202 + table[sid]`; sample bodies are raw PSX ADPCM |
| `loopStart` | the shared sample's loop/repeat convention: the payload is raw ADPCM and the engine loops by the sample's own repeat flag (no per-sample loop table beyond the offset table); a converted art writes the loop as the payload span's loop (whole sample / repeat flag), the same convention as family A. docs/102 §3.3 does not decode a per-sample loop table (the offset table gives starts only), so the FF9 loop metadata for a converted TOSE sample comes from the ADPCM repeat flag (measurable from the payload) — the converter carries it and reports any sample whose flag is ambiguous |
| `unityKey` / `pitchMultiplier` | record `+4` base-note/tuning word → libsnd's note+fine pitch calculator (bit split [INFERRED], docs/102 §3.2) |
| `ADSR1`, `ADSR2` | record `+8`, `+0xA` — **bit-exact** PS1 SPU register words |
| volume / pan / reverb | record `+2` / `+3` / `+0xE` bit 2, plus the bank volume `+0xB` (the note law above) — fold into the FF9 art/region/`A3`/`AA`/`C2` bake |

No drum kit: the TOSE engine has no key-indexed percussion table — its percussion is ordinary
instruments (records) like everything else; a converted TOSE song therefore needs **no `FE 04`**.
The sample payload: shared at `0x80180000` (FF6 373,328 B / CT 407,584 B in the lib images); copy only
the **used** samples into each converted collection (as `docs/72` §5/docked) so each song stays inside
the FF9 corpus's 428 KiB worst case; the per-song bank's sample-offset table is the reference. The
per-song-vs-global table divergence (docs/102 §3.3 OPEN) means the converter must read each song's own
table and payload available in the lib, and verify the resulting sample span lies inside the payload —
report any mismatch rather than clamping silently.

### 4.6 Loops

* **Family A** (docs/100 §2.9, §4.6): **54/56 songs have exactly one loop**, encoded as
  `CC99=20` (start tick) → `CC6=127` (continuous) → `CC99=30` (end tick); loop spans are in docs/100's
  per-song table (§2.9), e.g. 101 7790–84595, 216 84590–207475, 218 213230–228595. No nesting.
  `109 Requiem`, `901 Unknown 1` and `220 A New Origin` have no loop marks; measured, the PSF host then
  **restarts the whole sequence at `FF 2F`** (docs/100 §4.6) — so a converted loop-less song should
  either be one-shot (`A0`) or get a whole-song `C8`-at-start/`CA`-at-end pair to reproduce the source
  playback convention (choose per product policy, report).
  Conversion: per FF9 track, emit `C8` at the track's first event at/after the loop start tick and
  `CA` at the loop-end tick; intro events stay before the `C8`. This is *better* than the FF7 model's
  intro+2-passes unroll (`docs/71` §5) because V3 has native infinite/counted loops. Verify each track's
  `C8` has events after it (report degenerate tracks).
* **Family B** (docs/102 §6): loops are `0x90..0x97` (set loop/call target slot 0..7, counter at
  `+0x3A+slot`) + `0x85` (jump back; counter `0x7F` = infinite, `0x7E` = global count, else finite).
  **73/85 FF6 and 59/75 CT songs contain at least one infinite loop** (604/780 FF6 jumps are infinite);
  up to 8 nested slots are allowed by the driver. Mapping: infinite loop → `C8`/`CA` at the same ticks;
  finite repeat → `C8`/`C9 <count>`; **nesting deeper than the target's own loop stack** (C8/C9 nests
  4 deep, `kLoopStackDepth`, with `FE 08`/`FE 09` available) must be unrolled by the converter (repeat
  the inner body) and reported — the source allows 8 slots, the target's C8/C9 path is 4, and `FE 08`
  branches are a separate mechanism. `0x86` (marker scan) never occurs, so no other loop form.

### 4.7 Program changes

* A: `0xC0 p` → `FE 14 slot_of(p)` (Phase 2; 492 events) or `A1 art_of_dominant_tone(p)` (Phase 1).
  The effect map already rewrites `A1`/`FE 0A` through `bank.articulationForProgram`
  (`akao_effect_map.h` / `akao_v3_encode.h`); the input driver must fill that program map rather than
  leaving it to the FF7 modulo rule (`docs/84` §2's warning).
* B: `0x87 <record index>` → the FF9 slot for that SNTp record (1,394/910 events). The record index is
  the instrument; the bank's records are the per-song instrument set.

### 4.8 Control flow and non-musical commands

* A: no jumps/conditionals; only the loop marks (§4.6) and `FF 2F`.
* B: `0x85`/`0x90..0x97` loops map as §4.6; `0x8B` external callback has no hook in the PSF host and
  is audibly inert → count as dropped (0 audible effect); `0x8C` (bit 13 = release track voices, else a
  retrigger on an explicitly allocated voice; 16 FF6 / 0 CT events) has no direct FF9 equivalent — map
  the release case to a `C3`/short rest where it is audible, otherwise drop-with-count, since its
  musical use in the FF6 corpus is rare and not yet explained; `0xA1` mix/CD-volume setup and `0xB0`–
  `0xB8` packed config writes have [INFERRED] fields and no measured audible effect in PSF — drop with a
  report (they are configuration, not notes/effects the target can express).
* B: `0x81` is a no-op marker (editor track id) — drop; `0xFF` is the loop-body marker — drop.
* Target `FE 07` must not be emitted (FF9 converter falls through, `docs/71` §5).

### 4.9 Track end and song end

Families A and B both end with an explicit terminator (`FF 2F`, `0x80`), which become `A0` after the
last event. Family B's **track 0 is a one-word `0x80` stop track** (docs/102 §4.1) and the `0x81`
track-id markers are editor annotations — neither becomes an FF9 track; the converted FF9 track mask is
the set of *sounding* source tracks plus chord-split lanes. FF9's track mask is a u32 (up to 32 tracks)
and the writer sets it from the converted tracks.

---

## 5. Effects coverage — preserved / approximated / dropped, and what it sounds like

Legend: **P** preserved (byte/value exact), **A** approximated (audible difference, quantified),
**D** dropped (no target representation; counted and named in the export report).

| Effect | Family A (cited) | Family B (cited) | FF9 route | Verdict | Audible consequence |
|---|---|---|---|---|---|
| **Legato** (user's main concern) | explicit note-off; **68.9% exact butt / 6.7% sounding-past-next / 24.4% detached** of 63,517 pairs [M, `probe_final_numbers.py`]; 10.33% overlap by docs/100 §2.10's broader definition; no slur/legato command | gate duration only; **7.4% overlap / 59.8% butt / 32.8% gap (FF6), 13.6/47.2/39.2 (CT)** under the audible convention (docs/102 §7.2) | plain note of the sounding span (target has **no 2-tick cut**, measured §1.4); butt joints are exact; overlap → one extra lane | **P** for butt/detached; overlap needs chord-split lanes (P once split) or is cut (count) | none for A's butt joints; B's overlaps are genuine 24-voice polyphony — if not split, the new note cuts the old (a small loss on 7.4%/13.6% of note changes); the engine's ADSR-release/reverb smoothing is reproduced by baking the instrument reverb and keeping ADSR |
| Pitch bend / modulation | **16,117 `En` events**, 14-bit LSB-first, centre 8192, per-tone semitone range `pbmin/pbmax`; **615/936 tones have zero range** (bend = no-op there); corpus uses the full range (258 distinct values, 5,581 below / 7,395 above centre); no driver LFO in A (bend is the only modulation) [docs/100 §4.4] | **no note-level pitch bend** in the engine (docs/102 §8); tuning comes from `0x88` (§3.4) and `0xC0` | analyse each bend run in cents (semitones = (value−8192)/8192 · range) → one `B4/B5` vibrato (depth bit7 = ±700 vs ±50 cents) or `0xA4` slide for one-shots; `0x88`/`0xC0` → `C0`/`C1`/`D8`/`D9` or baked keys | **A** (A's bend shapes) / **P** (B has no bend to lose; its tuning is converted) | A: periodic vibrato becomes a driver LFO (rate/depth matched, phase/delay approximated); arbitrary stepped/full-range shapes (127 Musica Machina, 216's sweeps) flattened or dropped → the single largest audible loss, concentrated on the ~34% of tones with bend range and the 40 songs that use bends (three songs hold 37% of all bends [M]); B: tuning preserved |
| Vibrato (driver LFO) | none in the stream (VAB vibW/vibT all 0, no NRPN) [docs/100 §1.4/§4.7] | **driver triangle LFO** `0xD2` depth / `0xD3` limits — FF6 10/10, CT 1/1 events (rare but real) | `B4/B5` | **P/A** (rate from engine per-tick phase; depth converted) | FF6's few vibrato passages preserved approximately |
| Tremolo (driver LFO) | none | **`0xD4/D5`** — FF6 18/12, CT 0 | `B8/B9` | **P/A** | tiny |
| Auto-pan (driver LFO) | none | **`0xD0/D1`** (triangle pan LFO, depth+limits) — FF6 23/21, CT **316/39** (CT uses it) | `BC/BD/BE` | **P/A** (rate/limits mapped to FF9 rate/depth) | CT's auto-pan preserved approximately |
| Pitch slide | none (no source slide command) | `0xD6..0xDA` driver slide — **not used in either corpus** | `A4`/`DA/DB` | n/a | — |
| Pan | CC10 1,048: **squared L/R split, hard centre** (docs/100 §4.3) | `0x84` 1,848/1,865, 0x41 centre | `0xAA`; source/target split laws differ (target law unmeasured) | **P** operand / **A** curve | at most subtle level differences off-centre |
| Volume CC7 | 5,316: **gain (cc/127)²** (docs/100 §4.2) | `0x83` 1,360/3,411 track volume (linear) | `A3` with the squared correction (§4.4) | **P** after correction | none |
| Per-note velocity | 63,795 values 1..127, **gain (v/127)²**; 127 distinct levels [docs/100 §2.6] | 16 levels 0..120, amplitude operand; p50 80/88 [docs/102 §9] | `A8` bake with squared law (A) / scaled (B) | **P** | none; event count grows by the number of changes |
| Expression ramps / fades | none (CC11 absent) | none (no expression command) | `0xA9` available | n/a | — |
| Reverb send | VAB tone `mode` bit 2 (661/936 records reverb; docs/100 §1.4) | record `+0xE` bit 2 (641/987 FF6, 595/762 CT) + `0x89`/`0x8A` per track (634/175, 631/98) | `C2`/`C3` bake | **P** (routing) | exact routing; the *amount* differs (below) |
| Reverb type/depth | **not in the song data** — rip-host config (rtype=1, rdepth=127; docs/100 §1.2/§1.6) | `0xA0/A2/A3/A4` config (CT nearly every song sets A2/A3/A4; docs/102 §8) | FF9 header reverb type (4 in all FF9 docs) + `FE 02` depth; B's `0xA3` type can be carried as the header type (same PSX preset family, non-4 values unverified) | A: **D** (source value unknown) / B: **A** | A: converted songs get FF9's default reverb (report); B: type/delay approximated by the target's preset/depth |
| ADSR | VAB tone `adsr1/adsr2` verbatim (docs/100 §3.3); no per-note envelope commands | record `+8/+0xA` verbatim (docs/102 §3.2) | art words (and region inverse, §4.5.2) = **bit-exact** | **P** | none |
| Pitch transpose/tuning | none in A beyond VAB center/shift | **`0x88` (117,404/45,723) + `0xC0` (12/16)**: per-note transpose/fine pitch | `C0/C1`/`D8/D9` or baked keys (fine via ratio law) | **P/A** (coarse exact; fine unit [INFERRED]) | pitch contours preserved; ≤1/128 semitone-scale rounding |
| Instrument change | `0xC0` 492 (VAB program) | `0x87` 1,394/910 (record) | `FE 14` slot (Phase 2) / `A1` (Phase 1) | **P/A** | Phase 1 flattens multisamples |
| Loops | one per song (54/56): CC99=20/CC6=127/CC99=30, spans in docs/100 §2.9; 3 songs none (host restarts at FF2F) | `0x90..0x97`+`0x85`, infinite when 0x7F; **73/85 FF6, 59/75 CT songs loop**; up to 8 nested slots | `C8`/`CA`/`C9` (+`FE 08/09`); nesting >4 unrolled | **P** (single/nested ≤2); nesting depth >target reported | none for the common case |
| Tempo / tempo changes | 168 `FF 51` (9 songs ramp; driver integer BPM) | header + `0xA5` (515/75 events, 28/17 songs; ramps) | `FE 00` per change | **P** | ≤0.0023 BPM (+ source's own integer-BPM quantisation) |
| Time signature | rhythm bytes unreliable/no playback effect (docs/100 §2.8) | none | `FE 15` default | **D/A** (cosmetic) | ruler only |
| Drums | ordinary instrument programs with VAB key splits (no drum mode) | ordinary instruments (no kit); no FE 04 needed | program/slot with regions | **P** Phase 2 / **A** Phase 1 | Phase 1: drum key splits may select the wrong tone |
| Polyphony | channel polyphony max 10 notes, 24 libsnd voices (docs/100 §4.5) | 24 voices, flat allocation, **no stealing** (docs/102 §5) | chord split + FF9 24-voice `LowestPriority` allocator | **P** (structure) / **A** (allocation heuristics) | dense-passage voice choice may differ |
| Note retrigger / release | — | `0x8C` 16/0 | no direct; map release→`C3`+rest; else count | **A/D** | rare, unexplained musical use |
| External callback | — | `0x8B` 14/3, no PSF hook → silent | none | **D** (0 audible) | none in PSF |
| Packed config | — | `0xB0..0xB8` ~154/~61, fields INFERRED as voice/VAB config words | none measurable | **D** (report; no measured audible effect) | none measured |
| Reverb work area / mix | — | `0xA0` 13/0, `0xA1` 85/75 (CD-volume-style, INFERRED) | none | **A/D** | none measured in PSF |
| Song master volume | VAB master vol 127/pan 64 fixed (docs/100 §1.4) | bank `+0xB` volume byte (folded into instrument bake) | target has none | **D** | none (source has no per-song volume event) |

**Coverage estimate (docs/100 and docs/102 supersede the provisional numbers of the first draft).**

* **Family A**: of the **150,951** measured events, **89.3%** have an exact target — notes/note-offs
  (127,590), CC7/CC10 (6,364), program changes (492), tempo/end (224), loop markers (162) — and
  **10.7% (16,117 pitch-bend events)** are approximated by run shape (or dropped where no LFO fits).
  The audible loss is further reduced by docs/100's finding that **615/936 tones have zero bend range**
  (bend events on those tones are no-ops in the source too), so the *effective* approximated share is
  smaller than 10.7% of events; 40/56 songs use bends at all and 3 songs hold 37% of them [M].
* **Family B**: of **206,649 FF6 / 141,469 CT** events, notes are 38.1%/59.7% and commands 61.9%/40.3%.
  Every command now has a decoded meaning; the mapped-perfectly set is notes, `0x81/0x83/0x84/0x87/0x88/
  0x89/0x8A/0x90..0x97/0xA5/0x80/0xFF` (i.e. the vast majority of events), the **approximated** set is
  the effects with a different law (reverb config `0xA0`–`0xA4`, record↔art volume/pan folding,
  `0x8C`) and the **dropped-with-count** set is `0x8B` (silent by construction), `0xB0..0xB8` (fields
  INFERRED), `0xA1` (mix/CD volume) and `0x86` (unused). The one large behavioural risk is not an event
  class but the **7.4%/13.6% overlap** needing chord-split lanes, and the `0x88` fine-unit inference.

---

## 6. Conversion plan and feasibility verdict

### 6.1 Data flow

```
FF5/FF1 PSF ──(new Sony SEQ+VAB input, docs/100): overlay descriptor → SEQ events (absolute ticks)
                + VAB per-song tables + shared 39-VAG bank from ff5.psflib
                ──(this doc §4)── FF7-shaped Sequence + AkaoBank
FF6/CT PSF  ──(new SNTp input, docs/102): overlay → track words → note/cmd events (audible onset
                convention) + per-song SNTp records + shared bank 0x801F8000/payload 0x80180000
                ──(same §4)── model
model ──(existing akao_effect_map: identity/relocate/convert/drop)── V3_2 vocabulary
      ──(existing akao_v3_encode: sequence block + collection + FF9 text tail)── PSF1
```

The only *required* writer increment for full fidelity is instrument-set emission (§4.5.3 Phase 2).

### 6.2 Phases

| Phase | Content | Acceptance evidence |
|---|---|---|
| **P0 — source readers** | A: SEQ parser (running status incl. `0xFF`, `9n` vel-0 offs, CC7/CC10/CC99/CC6/CC0, `FF 51` ramps, CC-loop marks) + VAB parser (per-song programs/tones/VAG size table) + shared-bank extraction from ff5.psflib; B: overlay/sequence/bank parser with the audible onset convention + sample chain (`SSA = 0x202+table[sid]`). No conversion. | A: 56/56 FF5 docs / 150,951 events / 63,795 notes, 0 desyncs (docs/100 §2.6), and the FF1 corpus (docs/101) parses likewise; B: 85/85 + 75/75, 877+798 tracks, 0 desyncs (docs/102 §9) |
| **P1 — minimum faithful conversion** | A: notes with sounding span, chord split, velocity bake with the squared law, CC7/CC10, loop marks, tempo; VAB→collection (one art per used tone record, shared payload copied) + one-art-per-program (`A1`); reverb bake from tone mode. B: notes with gate/rest/butt/overlap split, `0x83/0x84/0x87` state, `0x88/0xC0` tuning bake, `0x89/0x8A` reverb bake, loops (`C8`/`CA`), tempo/`0xA5`, SNTp records→arts with the sample chain. | round-trip: import the converted FF9 PSF with the in-tree FF9 importer and compare notes (count/key/onset within 1 tick/duration) against the source model; A/B against the headless oracle using docs/100/96's caveats (FF5 oracle −4%; B: no timing caveat) |
| **P2 — bank fidelity** | FF9 writer emits the 16-slot set + region lists (ADSR inversion §4.5.2); A program changes → `FE 14` (220 overflow → §4.5.4); per-tone volume folded. B: record volume/pan/bank volume folded into arts/regions; reverb type carried from `0xA3` where the target accepts it. | 101: 10 slots / 16 regions from its 10 programs/16 tones; 220's 21 programs handled by the documented fallback; importer re-reads the same region map; A/B multisampled passage |
| **P3 — effects** | A: bend-run analyser → `B4/B5`/`A4` with per-tone semitone range; skip no-op bends (pb=0 tones). B: `D0..D5` LFOs → `BC/BD`, `B4/B5`, `B8/B9`; `0xB0..B8`/`0xA1`/`0x8B` dropped-with-count; loop nesting >4 unrolled. | the §5 matrix reproduced as counts in the export report; only the reported approximated classes differ audibly |
| **P4 — verification** | whole-corpus conversion; oracle comparison per family; loop-length check against PSF `length` tags; window §6.4 | all docs convert with an empty `dropped` list except the named classes; timing law ≤1 tick; loop spans exact |

### 6.3 Verdict

* **Family A (Sony SEQ+VAB) → FF9: HIGH feasibility.** Sibling formats: both are PSX ADPCM, both use
  PSX ADSR register words, 480→48 is an exact 10:1 timebase, and FF9's 16-slot key-split instrument set
  is a direct map of a VAB program. Preserved exactly: note timing/lengths (≤0.5-tick quantisation),
  pitch (center/shift, oracle-validated), ADSR (bit-exact, and the composition inverse proves the
  region path), CC7/CC10 operands (with the squared laws baked), reverb routing (per-tone flag → `C2`),
  per-tone bend *range*, loops (native `C8`/`CA`). Losses: bend *shapes* (10.7% of events, concentrated
  on ~34% of tones), multisample splits until the Phase-2 writer increment (plus 220's >16 programs
  fallback), and reverb type/depth (not song data). Timing caveat for verification only: the FF5 oracle
  runs ~4% fast (docs/100).
* **Family B (SNTp) → FF9: HIGH feasibility** (upgraded from "MEDIUM pending docs/102"). Every opcode and
  bank field is decoded; tick rate is identical (48 ppqn); the note/volume/pan/reverb/tuning/loop
  content maps with the §4 laws; the engine's 24-voice no-steal allocator is a close match for FF9's
  dynamic allocator. Residual risks: the 7.4%/13.6% overlap cases need chord-split lanes (or are cut),
  `0x88`'s fine-pitch unit is [INFERRED] where the converter must reproduce the driver-computed
  offsets, loop nesting beyond 4 must be unrolled, `0xB0..0xB8` fields are [INFERRED] (dropped, no
  measured audible effect), and the per-song-vs-global sample-table divergence in docs/102 §3.3 must be
  validated per song.

### 6.4 Verification method (concrete)

1. **Timing**: A: every converted note within 1 tick of `round(source_tick·48/480)`; B: equal ticks.
   For A compare against the FF5 oracle only after applying the measured 0.9608 scale (docs/100 §2.5).
2. **Legato**: A: abutting notes should show same-frame KEYOFF+KEYON in the converted trace (measured
   target law, §1.4); B: butt joints likewise; overlap lanes should show the old voice still sounding.
3. **Loops**: marker ticks equal the source loop ticks (A: docs/100 §2.9 spans; B: `0x90/0x85` positions);
   loop-less A songs: decide one-shot vs whole-song loop explicitly, and check the PSF `length` tag.
4. **Instruments**: A: SPU PITCH/SSA of a program's first note must match the source trace (the §4.3
   oracle method); B: SSA must equal `0x202 + table[sid]` (docs/102 §3.3's measured chain) for a
   converted sample.
5. **Effects**: the export report names every approximated/dropped class with counts; expected counts for
   `101` (A) and `102` (B) are asserted from this document's tables.

---

## 7. Worked examples

### 7.1 Family A — FF5 `101 Ahead on Our Way` [docs/100 §2.9 + `dump_worked_examples.py`]

SEQ header bytes `70 51 45 53 00 00 00 01 01 E0 06 7B E1 01 04` → `pQES`, version 1, **ppqn 480**,
tempo 424,929 µs/quarter → driver BPM `round(60e6/424929) = 141` (docs/100 §2.5), rhythm bytes (1,4)
(unreliable, docs/100 §2.8). VAB: 10 populated programs / **16 used tone records**, 39-VAG shared bank
(VAGs referenced: 1 2 3 4 6 7 11 13 14 15 20; docs/100 §2.9).

**Event-by-event translation of the first events** (offsets/bytes measured; note lengths are explicit
on/off pairs and the 480→48 tick law is ÷10):

| Source (offset, bytes) | Tick (src → FF9) | Source meaning | FF9 output |
|---|---|---|---|
| `0x0F 00 C0 00` | 0 → 0 | program ch0 = VAB P0 | `FE 14 <slot(P0)>` (Phase 2) / `A1 <dominant-tone art>` (Phase 1) |
| `0x12 … 0x30` | 0 → 0 | programs ch1..ch11 = P1,P2,P3,P4,P5,P6,P7,P5,P8,P5,P9 | same, one per FF9 part; channels 8/10/11 select P5/P5/P9 |
| `0x33 00 BA 0A 1E` | 0 → 0 | pan ch10 = 30 | `AA <mapped 30>` on the part's track |
| `0x37 00 BB 0A 1E` | 0 → 0 | pan ch11 = 30 | `AA` on that track |
| `0x3B 00 9A 34 3C` | 0 → 0 | **note ch10 key 52 vel 60** (program P5 tone split 51–60) | `A8 round(127·(60/127)²)=29`; note key 52, sounding = off−on = 480 src = **48 FF9 ticks** (delta-table index 2: opcode `pitchClass·11+2`, `pitchClass = 52 mod 12 = 4` → `0x2E`) |
| `0x3F 3C B8 0A 1E` | 60 → 6 | pan ch8 = 30 | `AA` (controls are zero-time events in FF9) |
| `0x43 00 98 37 3C` | 60 → 6 | note ch8 key 55 vel 60 | `A8 29`, key 55, duration 48 (off at 540 → 480 src) |
| `0x47 … 0x57` | 120 → 12 | pans ch2/3/4/5/7 (40/74/104/30/79) | `AA` each |
| `0x5B 00 92 43 41` | 120 → 12 | note ch2 key 67 vel 65 | `A8 round(127·(65/127)²)=33`; sounding 110 src = **11 FF9 ticks** (explicit-length note `F0+pitchClass`, `0x0B`); gap to next ch2 event 240 src = 24 ticks → **rest 13** (`FD 0D`) |
| `0x5F 00 93 40 46` | 120 → 12 | note ch3 key 64 vel 70 | `A8 38`, key 64, 11 + rest 13 |
| `0x63 00 94 3C 4B` | 120 → 12 | note ch4 key 60 vel 75 | `A8 44`, key 60, 11 + rest 13 |
| `0x67 00 95 3C 3C` | 120 → 12 | note ch5 key 60 vel 60 | `A8 29`, key 60, sounding 480 src = 48 (off at 600) |
| `0x6B 00 97 2A 46` | 120 → 12 | note ch7 key 42 vel 70 | `A8 38`, key 42 (P7 tone 0: `min=max=42`, `center=54` → art unity 54); off at 600 → 48 |
| `0x6F 6E 92 43 00` … | 230 → 23 | note-offs ch2/3/4 | consumed as the sounding lengths above (no FF9 event) |
| `0x7B 81 02 92 43 41` | 360 → 36 | running-status note ch2 (delta 130 src = 13 ticks → the FF9 tick of the next note) | note + rest as above |
| `0x94 0A 9A 34 00` | 480 → 48 | drum ch10 key 52 off | length of the first drum note (48 FF9 ticks) |
| `0x98 00 41 3C` | 480 → 48 | running-status note ch10 key 65 vel 60 | `A8 29`, key 65, duration = 480 src (next event at 960) |
| `0x5C8 00 B0 63 14` | 7,790 → 779 | `CC99=20` loop start | `C8` on every FF9 track at its first event ≥ tick 779 |
| `0x5D0 00 06 7F` | 7,795 → 780 (running status) | `CC6=127` continuous loop | (no event; `CA` at the loop end = forever) |
| `0x3871 00 B0 63 1E` | 84,595 → 8,460 | `CC99=30` loop end | `CA` on every track |
| `0x387D FF 2F` | 84,600 → 8,460 | end | `A0` after the `CA` |

Loop span for this song: **7790–84595** (docs/100 §2.9). Bank mapping: P0 T0 → art
`{unityKey=73, pitchMultiplier=1930 (shift 127), ADSR1=0x80DC, ADSR2=0x5143, reverb bit? (mode 4 →
`C2`), VAG 14}`; P5 → slot with four regions `(0..50, 51..60, 61..71, 71..120)` at tone volumes
127/127/115/100; P7/P8/P9 are the percussion key tables (`min=max` 42/46/36/37/38/57) — channel-10
drums are ordinary key-split instruments, **no `FE 04` kit**. The song's 443 bend events: tones with
`pbmax=0` (615/936 corpus-wide, e.g. most of 101's programs) are no-ops; the rest become approximated
LFO/slide events (§5).

What a listener notices: intro/chords/pan/volume identical; note lengths and the butt-joint legato
reproduce the source; instrument key splits right only in Phase 2; bend shapes approximated on the tones
that have a range.

### 7.2 Family B — FF6 `102 The Mines of Narshe` [docs/102 §2, §3, §4, §6]

Overlay: `seq_off=340`; sequence header `22 30 6E 0B 00 00 00 00 04 00 00 00 E4 00 00 00` → version
`0x22`, **ppqn 48**, **header tempo 110 BPM**, 11 tracks; `base = 4+11·4 = 0x30`; track-2 pointer
`0x30 + 0xE4 = 0x114` (track 0 is the one-word stop track, entry[1]=4). SNTp bank: 10 records
(records 0–2 are byte-identical in this song; track 2 selects record **1**); record 0
= `00 37 7F 40 28 40 00 00 FF B4 46 53 00 78 04 00` → decoded per docs/102 §3.2:
`+1 sample id = 0x37 (55)`, `+2 volume = 127`, `+3 pan = 0x40 (centre)`, `+4 base-note/tuning word =
0x4028`, `+6/+7 = 0/0`, `+8 ADSR1 = 0xB4FF`, `+10 ADSR2 = 0x5346`, `+0xE flags = 0x04 (reverb send ON)`.
Verified on the stream: `0x90 0x7F` occurs once (loop slot 0, infinite) and the track's last word is a
single `0x85 0` jump-back — so this track is a clean one-loop example.

**Track 2 (stream at `0x114`), words → FF9** — note the audible onset convention: the event's own
delta is the wait *after* it (docs/102 §4.2/§7.2), so the first note's onset is the accumulated 6 ticks
before its own 192-tick delta:

| Word (`off`) | Decoded (docs/102) | FF9 output |
|---|---|---|
| `0114 00224000` | `0x89` — reverb send ON | `C2` on the converted track |
| `0118 00204001` | `0x81` — no-op marker, editor track id 1 | drop (no event) |
| `011C 0061C001` | `0x87` instrument = record **1** | `FE 14 <slot(record 1)>` |
| `0120 0060C04C` | `0x83` track volume = 76 | `A3 76` |
| `0124 01210041` | `0x84` track pan = 0x41 (centre) | `AA 64` (source centre 0x41 → target 64) |
| `0128 300CA8C0` | delta 192, note **key 50, gate 192, velocity 80** | onset tick 6; `A8 round(80·127/120)=85`; **note key 50 + `0x88`-derived transpose/fine bake**, written span to next event = 192 ticks (butt joint) → plain note duration 192 (delta-table index 0) |
| `012C 300D68C0` | delta 192, note key 53 gate 192 vel 80 | onset 198; same: butt joint, duration 192 |
| `0130 600D6980` | delta 384, note key 53 gate 384 | onset 390; duration 384 > one byte → **note 192 + tie `FC C0` (192)** |
| `0134`… | same pattern (key 50/53, 192/384 gates) | same |
| `0140 0024007F` | `0x90 0x7F` — set loop/call target slot 0, **infinite** count | loop start point for `C8` |
| `0144 003FC000` | `0xFF` — loop-body marker word (skipped by the loop target's `+4`) | drop |
| `0148 140CA850` | delta 80, note key 50 gate 80 vel 80 | onset after the marker; gate 80 (not in the delta table) → explicit `F0..FB + 80`; the following `0x85 0` jump closes the loop → FF9 `CA` |

The `0x88` tuning before most notes is converted to the note's pitch (coarse → key; fine → `0xD8`/ratio,
§3.4/§4.3). The record's ADSR words go verbatim into the art (`0xB4FF`/`0x5346`); record volume/pan and
the bank volume `+0xB` fold into the instrument; `+0xE bit 2` bakes `C2` (also set by `0x89`). The
sample chain: `sid 55 → table[55]` in the per-song bank → `SSA = 0x202 + table[55]`, payload bytes from
the lib at `0x80180000`.

What a listener notices: identical tempo and tick grid; the melody's exact gates (butt joints included);
the instrument volume/pan/ADSR/reverb send from record 1; the same loop start/end. Overlap cases on this
track don't occur (all gates ≤ next gap), and the `0x88` contour is preserved.

### 7.3 Target-side verification example (synthetic V3_2 document)

`build_test_psf.py` writes `scratch/psxresearch/ff9map/ff9_lawtest.psf`: the user's `119 Fanfare` image
with its sequence block replaced by a four-track test song (plain / slur / tie / rest), tempo 120 BPM,
one `A1` art. The oracle trace (`trace_lawtest.jsonl`) measured §1.4's table: **ten note onsets in the
first pass (4+2+4)**, KEYOFF+KEYON co-timed at ticks 48 and 96, no `delta−2` release, the tie voice
surviving past tick 48, and a new key-on (not a retune) for the `0xCC` note. This is the experiment that
a future conversion's legato claims should be checked against; it is also the pattern for testing any
target law the importer's model merely assumes.

---

## 8. Reproduction

All probes are read-only and live in `scratch/psxresearch/ff9map/`; the Python is the project's bundled
interpreter (`C:\Users\I'm Mat Man\.dsh\dsh-runtimes\dsh-primary-runtime\dependencies\python\python.exe`).

```powershell
$py = "C:\Users\I'm Mat Man\.dsh\dsh-runtimes\dsh-primary-runtime\dependencies\python\python.exe"
cd C:\AI_Work\Akao_Sequencer

# Family A source measurements
& $py scratch\psxresearch\ff9map\probe_seq.py            # SEQ headers, event spelling, first events
& $py scratch\psxresearch\ff9map\probe_seq_census.py     # 56 docs: status/CC/notes/loop census
& $py scratch\psxresearch\ff9map\probe_bends_loops.py    # bend shapes, loop markers, track budget, /10 quantisation
& $py scratch\psxresearch\ff9map\probe_vab.py            # VAB header census (56/56 identical fields)
& $py scratch\psxresearch\ff9map\probe_vab2.py           # program/tone records, VAG sizes, shifts, ADSR
& $py scratch\psxresearch\ff9map\probe_vab_tones.py      # tone-attribute census
& $py scratch\psxresearch\ff9map\probe_pitch_law.py      # oracle: VAB center/shift -> SPU PITCH law
& $py scratch\psxresearch\ff9map\probe_samples.py        # VAG size table in the lib; FF1 VAGp check
& $py scratch\psxresearch\ff9map\probe_loop_context.py   # exact CC99/CC6 loop bytes
& $py scratch\psxresearch\ff9map\dump_worked_examples.py # the two worked-example event dumps

# Family B source measurements
& $py scratch\psxresearch\ff9map\probe_tose.py           # overlay/bank census, 85 FF6 + 75 CT docs
& $py scratch\psxresearch\ff9map\dump_tose.py            # real track event streams
& $py scratch\psxresearch\ff9map\dump_tose_raw.py        # raw words + escape word proof
& $py scratch\psxresearch\ff9map\probe_tose_88.py        # 0x88 density per document
& $py scratch\psxresearch\ff9map\probe_tose_88b.py       # 0x88 per-tick modulation proof
& $py scratch\psxresearch\ff9map\probe_tose_setup.py     # 0x81/0x83/0x84/0x87 per-track setup ranges
& $py scratch\psxresearch\ff9map\probe_convert_shape.py  # both families: articulation/volume/legato census
& $py scratch\psxresearch\ff9map\probe_final_numbers.py  # velocity/volume transitions, articulation buckets

# Target-side measurements
& $py scratch\psxresearch\ff9map\probe_ff9_target.py     # FF9 corpus: reverb type, FE15 pairs, tempo, FE14
& $py scratch\psxresearch\ff9map\build_test_psf.py       # writes ff9_lawtest.psf (synthetic V3_2 doc)
& "C:\AI_Work\PSF-SPU-Player\source\build\mingw32-release\psf_spu_trace.exe" `
    scratch\psxresearch\ff9map\ff9_lawtest.psf scratch\psxresearch\ff9map\trace_lawtest.jsonl 3
& $py scratch\psxresearch\ff9map\analyze_lawtest.py      # note cut / tie / slur / rest table (section 1.4)

# Source oracle (FF5) used for the pitch-bend and pitch-law evidence
& "C:\AI_Work\PSF-SPU-Player\source\build\mingw32-release\psf_spu_trace.exe" `
    "FFAPSX\FF5\101 Ahead on Our Way.psf" scratch\psxresearch\ff9map\trace_ff5_101.jsonl 3
```

Expected numbers, so a reproduction can be checked: FF5 56 docs / **150,951 events / 63,795 notes /
63,795 note-offs / 16,117 bends / 54 looped songs / 492 program changes / 17.3% running-status events**
(docs/100 §2.6); TOSE FF6 85 docs / **206,649 events / 78,752 notes / 877 tracks**, CT 75 docs /
**141,469 / 84,517 / 798**, plus the legato split 59.8/7.4/32.8 (FF6) and 47.2/13.6/39.2 (CT) under the
audible convention (docs/102 §7.2/§9); FF9 target 108 docs, reverb type 4 in all, FE 15 pairs headed by
`(48,4)` 150×; the law test's first pass has 4+2+4 key-ons and co-timed KEYOFF/KEYON at ticks 48 and 96.

### 8.1 The source-format references and their probes

The mapping laws in §2–§5 quote three companion documents; their own reproduction commands are the
authoritative ones for the numbers this spec consumes:

* **`docs/100-psx-ff5-sony-seq-vab.md`** (FF5 PSX SEQ+VAB) — probes under `scratch/psxresearch/sonyseq/`,
  principally `probe_census_final.py` (150,951 events / 63,795 notes), `probe_vab.py` (VAB tables/fields),
  `probe_bank_link.py` (shared bank at `0x80120000`, SSA→VAG validation), `probe_seqopen2.py`
  (tempo = `60,000,000/tempo24`, header parser), `probe_mixer.py` (velocity²/CC7²/pan-split laws),
  `probe_bend_after_note.py` (pitch bend 14-bit LSB-first / semitone range), `make_probe.py`
  (synthetic packs), `probe_validate2.py` (oracle note-onset validation, 0.9608 tempo scale).
* **`docs/102-psx-ff6-ct-tose-format.md`** (TOSE SNTp) — probes under `scratch/psxresearch/tose/`:
  `census.py` (all 160 docs; writes `census_report.txt`), `census.py`'s legato probe (the 7.4/59.8/32.8
  and 13.6/47.2/39.2 split), `dis_driver.txt` (every handler disassembled), the sample-chain patch
  experiments (`PCM dump` comparisons), and the oracle-model validation against the **real** `ct.psflib`
  (`scratch/psxresearch/externals/ct_joshw/ct.psflib` — never the hybrid scratch copy).
* **`docs/103-psx-ff6-ct-corpus-and-validation.md`** — independent census/oracle validation; note its §6.2
  uses the parser onset convention (its 19.7%/24.9% overlap), reconciled in docs/102 §7.2; this document
  uses docs/102's audible numbers.

The probe scripts in §8 above remain the *conversion-side* measurements (target laws, bend-run shapes,
per-tone pitch validation, the shared-art fallback sizes); where they disagree with docs/100/96 the
companion document wins, and the few such points are called out in §9.

---

## 9. Status against the request

**Reconciliation pass (docs/100/96/97 landed).** This document was first written while the source
references were still in progress. This pass replaced every provisional/OPEN cell with the companions'
final measurements: family A now cites `docs/100` throughout (container geometry, 150,951-event census,
running status 17.3%, driver tempo = `60,000,000/tempo24` integer BPM, velocity²/CC7² and squared-pan
laws, pitch bend 14-bit LSB-first with per-tone semitone range, VAB tables/pb ranges/mode bit, loop
protocol and spans, the 4% oracle caveat, and the 220 >16-program case); family B now cites `docs/102`
throughout (the complete 0x80–0xFF decode, resolved SNTp record fields, the sample chain
`SSA = 0x202 + table[sid]`, the audible onset convention, the gate/butt/overlap legato numbers, the
driver LFOs `0xD0`–`0xD5`, reverb config `0xA0`–`0xA4`, loops `0x90..0x97`/`0x85`), with `docs/103` as
the independent census/oracle check. The main numerical corrections are: family B's legato split changed
from the parser-convention 19.5%/24.8% to the **audible 7.4%/13.6% overlap (59.8%/47.2% butt,
32.8%/39.2% gap)**; family A's 63,517 pairable notes are now explained by the **278 same-key
re-triggers** (63,795 − 278); family A's volume/pan/pitch-bend operand laws are the measured squared/
LSB-first/semitone-range laws rather than identity assumptions; and family B's mapping moved from
"provisional command intent" to a complete opcode map.

**Measured and reconciled (documents named).** Target capability, tempo/time-signature/reverb constants
and program-path mix (`docs/71`, `docs/72`, `docs/77`, `docs/70`, FF9 corpus); **target note/tie/slur/rest
laws from a synthetic V3_2 document traced in the oracle** (§1.4 — no 2-tick cut, tie extends, `0xCC`
did not suppress re-attack on that path); family A's full source model (`docs/100`: container, shared
215,712-byte raw-ADPCM bank at `0x80120000`, 480 tpqn, event/status/CC/tempo/loop census, 936 VAB tone
records, pb range distribution, ADSR words, the driver effect laws, per-song loop spans); family B's full
source model (`docs/102`: container/sequence/bank/opcodes/note semantics/sample chain/legato/census,
`docs/103`: independent census and oracle validation); the conversion laws of §4 (timebase, tempo,
gate→note/rest/tie solver, chord splitting, velocity/volume/pan laws, pitch and bend range, VAB→art→
instrument-set composition inverse, SNTp record→art, loops, program change, track end); the phased plan,
worked examples, and the writer gap that blocks Phase-2 multisample splits.

**Inferred (stated as such, with the document that owns it).**
* VAB `shift` → FF9 art pitch multiplier: direction/magnitude validated against the oracle on one tone
  (`center=73 shift=127` → PITCH 2047, up branch 2050 vs down 1827); the linear extrapolation across
  shift values is this document's inference.
* VAB whole-sample loop convention (no loop offsets exist in a VAB — docs/100 §1.6 + psx-spx + the
  oracle's `LSA = SSA + 2` words); whether a specific sample loops is its ADPCM repeat flag.
* Program-volume × tone-volume product law (docs/100's note law multiplies them; the exact fold into FF9
  region volume is [INFERRED]).
* The FF9 pan-split and `A3`/`A8` amplitude laws are taken from `docs/79` §79.14 for the linear
  multiplier; the exact pan-split curve of the FF9 driver is not measured, so squared-source-pan is
  reported approximated.
* Family B `0x88`: record `+6/+7` scaling bytes are measured, the arg→semitone divisor is not stated in
  docs/102, so a converter must carry the driver-computed `track+0x34/+0x36` offsets (this document's
  instruction, not a measurement).
* Family B record `+4` base-note/tuning word bit-split ([INFERRED] in docs/102 §3.2); loop metadata for
  converted SNTp samples from ADPCM repeat flags (docs/102 did not decode a per-sample loop table).
* `0xA3` reverb preset index → FF9 header reverb type (same PSX preset family; FF9 corpus only ever
  uses 4, so non-4 on target is [UNVERIFIED]); `0xA2`/`0xA4` reverb volume/delay have only a
  depth-like FF9 representation.

**Open (and what would close it).**
1. **SETTLED 2026-10-20 (docs/109 §2).** The earlier "no re-attack suppression" result was measured in
   document 119, whose pruned text has no live slur path. Re-measured in `315 Slew of Love Letters` (a real
   `CC`/`CD` user): slur **is** real on V3_2 — the next note retunes the sounding voice with no KEYOFF/KEYON,
   the flag persists until `CD` (or a rest) clears it, and it is latched at the note's onset. The writer now
   carries `0xCD` as identity instead of dropping it (docs/109 §3); `akao_ff9_import.cpp` applies the full
   written span. Nothing remains open in this item.
2. **`docs/102`'s own open items that touch conversion** — `0xB0`–`0xB8` packed-config fields ([INFERRED];
   dropped with count), the per-song-vs-global sample-table divergence (§3.3 OPEN; validate each song's
   table/payload span at conversion time), `0x88`'s arg arithmetic (field roles measured, divisor not),
   the retail FF6 executable's identity (§1 OPEN), and the unused `0x86`.
3. **`docs/100`'s open items that touch conversion** — the pre-note bend question is **SETTLED 2026-10-20
   (docs/110 §3.3): no persistence; bends update sounding voices only**, so pre-note bends need no replay.
   Still open: the <1 ms "109/219 extra voice transitions" observation (not used), the program×tone volume
   exact law, and the 4%-fast oracle caveat (verification only).
4. **FF9 target-side laws still unmeasured** — the pan-split curve, the effect of non-4 header reverb
   types on the FF9 driver, and (from 2026-10-20) the export base's pruned per-document tables: docs/109
   measured the modulation/slide/slur laws and the base-capability hazard; the base capability rule is
   tracked there.
5. **Writer increment** — FF9 instrument-set emission (§4.5.3 Phase 2) is product work, not research;
   without it family A's multisample programs flatten to one art in Phase 1, and the same blocks the
   richest form of the family-B record→region mapping.
6. **FF1 Origins (`docs/101`)** — the family-A format laws are docs/100's and apply unchanged; the FF1
   image model (VAB+SEQ pair resident in high RAM), the per-document table and the per-song VAB/program/VAG
   census are docs/101's deliverable.

**Mapping coverage (final).**
* **Family A**: **89.3%** of the 150,951 measured events have an exact/identity target (127,590 notes/
  offs, 6,364 CCs, 492 program changes, 224 tempo/end, 162 loop marks); **10.7% (16,117 pitch bends)** are
  approximated as documented in docs/110 §3.5 — periodic runs become `B4/B5/B6` vibrato, one-shots become
  instant `A4` steps plus a `0xD8` residual on the Player's 6.25-cent grid, and the dropped class is now
  **zero** (docs/110 §3.5; docs/107's earlier counts of dropped bends are superseded). 615/936 tones have
  zero bend range (docs/100 §4.4), so a meaningful share of those events are no-ops in the source too;
  40/56 songs use bends, 16 do not, and 3 songs hold 37% of them. Structural losses: Phase-1 multisample
  flattening (until the writer increment, incl. 220's >16-program fallback) and reverb type/depth (not song
  data).
* **Family B**: **≈99.7% of FF6 and ≈99.4% of CT events fall into mapped classes** (notes + the
  documented commands: `0x80/0x81/0x83/0x84/0x85/0x87/0x88/0x89/0x8A/0x90..0x97/0xA5/0xFF`), with the
  remainder (≈0.3–0.6%) dropped/approximated (`0x8B` silent callback, `0xA0`–`0xA4` reverb
  config approximated, `0xB0`–`0xB8` INFERRED config dropped, `0x8C` rare retrigger/release). The
  residual family-B risk is **structural, not per-event**: the 7.4%/13.6% overlap pairs need chord-split
  lanes (or are cut), 8-slot loop nesting must be unrolled to the target's 4-deep C8/C9 stack, and the
  `0x88`/`+4` pitch arithmetic must be carried as driver state rather than re-derived.
* **Overall verdict: family A HIGH, family B HIGH** for conversion to the user's chosen FF9 `VERSION_3_2`
  target. Family A's remaining ceiling is the FF9 writer's instrument-set support (product work);
  family B's is verification of the inferred pitch/loop arithmetic and the chord-split lane budget — both
  are implementation-order items, not format blockers.

---

## 10. Implementation status (2026-10-20) — this specification is now shipped

The round `docs/107-psx-input-drivers-implementation.md` implements this document end to end. Where this
specification and the implementation differ, the implementation's measured notes are authoritative:

* **Both families import, convert and export to the FF9 writer by default.** Drivers `ff5psx`, `ff1psx`,
  `ff6psx`, `ctpsx`; `config::kSourceOutputTargets` names `ff9`; the four retail corpora open 56/56,
  36/36, 85/85 and 75/75 with the census figures of docs/100/101/103 reproduced exactly.
* **§9 open item 1 (the FF7 `delta−2` cut) is resolved**: the FF9 importer uses the full written span,
  re-measured with five oracle probes; see §1.4's implementation note.
* **§4.2's overlap lanes and the Phase-2 writer gaps are implemented.** Importers split a monophonic
  source channel into non-overlapping model tracks (FF5 max 20, FF6 max 25, CT max 22, FF1 up to 32 after
  deterministic packing) so no note is lost on the V3 target; the FF9 writer gained the 16-slot
  instrument set (`Empty` default / `Declared` / `DerivePerProgram`), the absolute-key octave derivation
  and the long-note/tie/rest expansion into chained explicit-length events (the old "over 256 ticks"
  drop class is gone). The PSX importers do not need a declared set because their key splits are baked as
  `A1` programs; a faithful VAB region set would need tone key ranges in `PsxArtSpec` (docs/107 §8).
* **Verified beyond the reader**: every family was exported through the product's own PSF exporter and
  run on the **real FF9 driver** via the PSF-SPU-Player MCP oracle: the exported text prefix is
  byte-identical to the user's FF9 document, the driver keys the expected notes, and every sample/loop
  address the driver writes is inside the converted collection (docs/107 §7.3).
* **Remaining named limits** (docs/107 §8): sub-semitone bend gestures dropped with counts; the CC10 ×
  tone-pan combination law unmeasured; FF1's 37% same-channel overlaps widen the model's track count;
  one FF6 document (315a) exceeds the V3 sequence block's u16 size and is refused by name; the FF9
  reader's 24-track import cap and its 400,000-tick analysis bound are source-independent model limits;
  CT needs the user's real `ct.psflib` beside its songs.
