# 72 — FF9 (VERSION_3_2) instruments, drum kits, sample collections and the ADPCM payload

**Status:** measured over all 108 documents. Every layout below was parsed across the whole corpus and
validated by an independent cross-check (art ids resolve; every region's art lies in its collection's
declared range; every drum key used lies inside the table's bounds).

Dependencies: the collection is at VMA `0x80120000` (`docs/69` §2); the voice/ADSR composition rules are
FF8's, carried over and re-checked (`docs/62` §9.3 is the FF8 derivation).

---

## 1. The collection header

`0x40` bytes at VMA `0x80120000`:

| Offset | Size | Meaning | Measured |
|---|---|---|---|
| `+0x00` | 4 | `AKAO` | all 108 |
| `+0x04` | u32 | collection id | 0 in 104; **45, 83, 62, 131** in four documents |
| `+0x10` | u32 | SPU destination address | `0x3100` in 106; **`0x4F100`** (`119 Fanfare`), **`0x43100`** (`209 Ukulele de Chocobo`) |
| `+0x14` | u32 | sample-data size in bytes | 81,792 … 438,400 |
| `+0x18` | u32 | **start art id** | 0 in 106; **192** (`119`), **96** (`209`) |
| `+0x1C` | u32 | number of art records | **96** in 106; **32** in `119`, `209` |
| `+0x40` | `0x10` × nArts | art records | see §2 |
| `+0x40 + 16*nArts` | sampleSize | PSX ADPCM payload | see §5 |

The collection id is **not consulted by the loader** (`docs/69` §4: the boot patch addresses the
collection by VMA). The four non-zero ids are recorded because a future output driver will need to choose
one that does not collide; the 32-art collections' ids (83, and 0 for Fanfare) are not a "second library"
signal.

## 2. The articulation (art) record — `0x10` bytes

| Offset | Size | Meaning |
|---|---|---|
| `+0x00` | u32 | sample start, relative to the collection's SPU destination |
| `+0x04` | u32 | loop start, relative to the SPU destination |
| `+0x08` | s16 | pitch multiplier (FF8 law: `raw > 0 ? 1 + raw/32768 : u16(raw)/65536`) |
| `+0x0A` | u16 | unity key |
| `+0x0C` | u16 | ADSR1 base |
| `+0x0E` | u16 | ADSR2 base |

This is **byte-for-byte FF8's V3_1 record** (`docs/62` §4). Measured on the corpus: 10,240 art records
across the 108 documents; first samples' sample offsets ascend and unity keys take ordinary values
(60/64/67/72 …); `ADSR1`/`ADSR2` take the ordinary PSX shapes (`0x00FF`/`0x5FC7`-like word pairs appear,
with per-art variation).

**The art-id space is absolute and 256 entries wide.** This is the one material difference from FF8, and
it is why the preliminary probe saw "collection id" confusion: a collection declares `startArt` and
`nArts`; its `nArts` records occupy absolute ids `startArt .. startArt+nArts-1`. So:

* 106 documents: `startArt = 0`, `nArts = 96` → ids 0..95;
* `119 Fanfare`: `startArt = 192`, `nArts = 32` → ids 192..223;
* `209 Ukulele de Chocobo`: `startArt = 96`, `nArts = 32` → ids 96..127.

Instrument regions and `A1` operands name **absolute** ids. Cross-check: **7,720/7,720** parsed region
records across the corpus resolve their art inside their collection's `[startArt, startArt+nArts)` range.
A parser that ignores `startArt` gets 87 "out-of-range" art references in exactly those two documents
(measured), which was the first sign of this rule.

## 3. Instrument sets (the 16-slot key-split bank)

At `seq + 0x30 + instrRel` (every one of the 108 documents has a set):

| Part | Layout |
|---|---|
| slot pointer table | 16 × `u16`; `0xFFFF` = unused, and a **`0` pointer is valid** (slot's region list at `+0x20`) |
| region lists | at `instr_base + 0x20 + ptr`, **8-byte** records, terminated by an all-zero 8-byte record |
| region record | `[art, keyLow, keyHigh, attack, sustainRate, sustainMode, releaseRate, volume]` |

Measured: **7,720 regions**; slot usage is 16 used slots in 55 songs, 15 in 52, 8 in one; 42 empty slots
(a used slot whose list is empty/terminator-immediate). Region key ranges are resolved against
`key = pitchClass + 12*octave` plus the track's transpose, exactly FF8's rule.

A note's articulation is chosen as the first region whose `[keyLow, keyHigh]` contains the note's key
(FF8's first-match rule, `docs/68` §6's known limitation is carried over).

## 4. Drum kits

At `seq + 0x34 + drumRel`, non-zero in **73** documents. Eight-byte records:

| Byte | Meaning |
|---|---|
| 0 | art id (absolute) |
| 1 | relative unity key |
| 2 | attack |
| 3 | sustain rate |
| 4 | sustain mode |
| 5 | release rate |
| 6 | attenuation |
| 7 | pan / reverb |

**Bounds are FF9's own, and they are not FF8's.** FF8's drum table ran to the song collection because
the collection followed it in the overlay; FF9's kit lives inside the sequence block, after the
instrument set. Measured rule: records run from `drum_base` to **`seq + 4 + blockSize - 4`** (a 4-byte
zero pad ends the block), i.e. `count = (limit - 4 - drum_base) / 8`. That gives **31 … 98 records** across
the corpus; the index is the note's absolute key (`pitchClass + 12*octave`, **no transpose**), and every
drum note the corpus plays (285 `FE 04` events) resolves inside that bound: **67/67 songs that play drum
notes**, checked with the per-key table. Example `106 Feel My Blade`: table 82 records (`0x1B68 …
0x1DFC-4`), keys 36/38/54/59/80/81 all present; the earlier "key 94" alarm was a probe bug (it applied
`op/11` to the explicit-length note `0xF9` instead of `op-0xF0`), and the corrected key is 81.

Songs with `drumRel == 0`, and songs with a kit pointer but no `FE 04` (6), are reported by the importer
rather than silently treated as drums.

## 5. The ADPCM payload

Sample data begins at `collection + 0x40 + 16*nArts` and is `sampleSize` bytes of PSX ADPCM. Measured
sizes: **81,792 … 438,400 bytes** (79.9 KiB … 428.1 KiB). The FF8 conventions carry over unchanged
(`docs/62` §5): the 16-byte blocks are 28 samples + header, loops are declared by the articulation's
loop offset and the driver's own repeat handling, and **the END/REPEAT flags are not the loop source**.
The converter copies used spans verbatim into its synthesized bank; it does not re-encode.

## 6. Is there a global/shared sample bank?

**No.** Evidence:

1. Each of the 108 images contains exactly two `AKAO` magics — the sequence block and the song
   collection (`docs/69` §2). FF8 had three resident collections in its base image and an overlay; FF9
   has one per song.
2. The 108 `0x0..0xF0000` driver regions are all distinct (108/108 SHA-256); no shared base carries a
   collection set.
3. Region and drum art ids all resolve inside each song's own collection range (7,720/7,720).

So the per-song bank is the whole bank. `docs/75` is the consequence: the *corpus* is 25.6 MiB of unique
samples and cannot be resident, so the product model is a per-song resident bank plus an on-disk
catalogue — exactly what the FF9 input round can support without a library browser.

## 7. ADSR composition and pitch (carried from FF8, verified to apply here)

The driver's voice setup composes the art's ADSR base words with the region's override bytes
(`docs/62` §9.3; the FF8 converter's `composeMelodicAdsr`/`composeDrumAdsr` implement it and are copied):

* melodic, from a region: `ADSR1 = (region.attack << 8) | (art.adsr1 & 0x80FF)`;
  `ADSR2 = (art.adsr2 & 0x2000) | ((region.sustainRate & 0x7F) << 6) | sustainModeBits(region.sustainMode)
  | (region.releaseRate & 0x1F) | (art.adsr2 & 0x20)`.
* melodic, direct art (`A1`, no region): `ADSR1 = art.adsr1`, same `ADSR2` sans region fields.
* drums: same as melodic-from-region using the drum record's bytes 2..5.

The FF9 corpus's region bytes are in the same ranges FF8's are (sustain modes 0/3/5/7, rates 0..0x7F), so
the same composition is used. The pitch field is the `s16` multiplier with FF8's exact law; the FF7
articulation exposes it only as a cents fine tune, which is the converter's single non-bit-exact step
(`docs/68` §6 and `docs/74` §5).

## 8. ARAM budget

The PS1 has **512 KiB** (0x80000 bytes) of sound RAM. Measured per-song sample loads: 81,792 …
438,400 bytes (mean ≈ 270 KiB). The largest document (`204b Song of Memories (Alternate)`, 428.1 KiB) is
**83.6 %** of ARAM — it fits, but only because nothing else is resident. The 24-voice driver also needs
its own tables and the SRAM-resident sequence(s), so a faithful FF9 output driver will need the same
budget discipline `docs/62` §8 measured for FF8. This round only *reads*; the budget is quoted so the
library design in `docs/75` is grounded in the hardware number, not an estimate.

## 9. The two 32-art documents and the 416 appendix

* `119 Fanfare` and `209 Ukulele de Chocobo` are the two documents whose collection is 32 arts at a
  non-zero `startArt` and a high `spuDest` (`0x4F100`, `0x43100`), and whose sequence ids are 1 and 73.
  They are ordinary FF9 documents under the `startArt` rule (§2); the preliminary probe's "32 arts in two
  songs" was right, and the "collection id" anomaly (0 and 83) is inert.
* `416 Final Battle`'s extra `0x400` text appendix is described in `docs/69` §3: inert, unreferenced, and
  not part of the bank. Its sequence (32 tracks) and its collection are ordinary.

## 10. Reproduction

```powershell
python scratch\ff9\probe_bank2.py       # slots, regions, region art histogram
python scratch\ff9\probe_final.py       # 7720/7720 art refs in range, per-collection spans
python scratch\ff9\census_sound_library.py  # arts/samples/unique payloads (docs/75)
python scratch\ff9\probe_combined.py    # drum songs, keys, tempo, header census
```

## 11. Open items

1. Region volume (byte 7), drum attenuation (byte 6) and pan/reverb (byte 7) were parsed but not mapped onto
   the FF7 model — same gap as FF8 (`docs/68` §6), counted in the import stats. **The driver semantics are
   now measured (docs/79 §79.14) and the converter now BAKES the values into the converted stream** as the
   FF7 driver's own `0xA3`/`0xAA`/`0xC2`-`0xC3` events before each note (docs/79 §79.7.2 option A,
   `docs/81`, `Ff9ImportStats::bakedVolumeEvents`/`bakedPanEvents`/`bakedReverbEvents`). The measured
   arithmetic: drum `+6` → attenuation sink `track+0x12E`, `+7` low 7 bits → pan `track+0xBE` in AA units,
   bit 7 → voice EON via `player+0x40`; melodic region `+7` → the same `track+0x12E` sink; 1013/1013 drum
   key-ons and 1607 melodic notes measured.
2. The drum kit's "no transpose" rule is proven for the corpus's drum notes; whether the driver clamps a
   key beyond the table is unverified (no corpus note exceeds its table).
3. The pitch multiplier's effect is approximated as cents (`docs/74` §5); an exact replayer is out of
   scope for this round.
