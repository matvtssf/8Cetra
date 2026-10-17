# 62. FF8 (AKAO `VERSION_3_1`) song and sample bank format

**Scope.** This document describes, byte for byte, the data that the FF8 PlayStation sound driver
(`AKAO VERSION_3_1`, per the version enumeration in `02-formats-psf-akao.md` §2.12) reads when it
plays a song: the song-overlay object graph, the sequence header, the instrument sets, the drum
kits, the sample collections, the articulation table, the PSX ADPCM sample data, and how the shared
banks in `ff8.psflib` combine with the per-song banks. It is the bank/instrument companion to
`10-akao-driver.md` §10.1 and `21-akao-overlay-voice-research.md` (FF7 driver research), and it
extends the instrument model in `12-instrument-sample-model.md` to FF8's multi-sample reality.

**It is a research document.** Nothing in `core/`, `ui/`, `app/` or `tests/` was changed for it. All
of the evidence is reproducible from the scripts listed in §1.4.

**Revision note.** Revision 2 added the driver-side envelope composition and the drum-record indexing
rule, both read directly from the FF8 base image's disassembly (§9.3, §9.4), plus the resolved drum
table-length rule (Q5), the dormant art-id remap (Q6/§8.3) and two further fully worked examples
(104a, 106). **Revision 3 resolves the last two open items with measurements**: the ADSR2
sustain-rate override (Q3) and the direct-articulation path (Q11, §9.6). **Revision 4** adds the
corpus-wide use-set census (§9.6: per-song `region ∪ drum ∪ direct` union, referenced sample bytes,
direct-only dependence), reconciles the document-count wording with docs/63 (**83 distinct song
payloads**, not 84 - §11.1), and corrects the shared-collection usage summary (collection id 0 *is*
reachable through direct-art operands; collection id 5 is selected in 43 songs, present in 52).

**Evidence grades.** Every layout claim is tagged:

| Tag | Meaning |
|---|---|
| `[MEASURED]` | Parsed out of the FF8 fixtures by the scripts in §1.4 and counted over the whole corpus; the number is stated. |
| `[READ-FROM-DATA]` | Read directly out of one or more byte dumps; a worked example is given. |
| `[FROM-DRIVER-CODE]` | Confirmed by static disassembly of the FF8 driver by the driver-analysis track (docs/61). Cited by address; not independently re-derived here unless stated. |
| `[FROM-REFERENCE]` | Read from the VGMTrans Akao source (zlib licence) at `scratch/ff6/vgmtrans_src/`. Useful, but FF8-specific bugs are documented in §12. |
| `[INFERRED]` | A conclusion that is consistent with all available measurements but not directly proven. |
| `[UNVERIFIED]` | Not established. |

**Corrections to the working brief that this document establishes:**

1. The shared base collections are at VMA **`0x800C0000`** and **`0x800D0000`**, not `0x800C0800` /
   `0x800D0800`. The `0x800` is the PS-X EXE header again - the same coordinate-frame error recorded
   in `12-instrument-sample-model.md` §17.4. `[MEASURED]`
2. `desc[4]` is the sample collection's **total size**, not an offset to sample data. Sample data
   starts at `collection + 0x40 + 0x10 * nArts`. The bytes at `collection + 0x40` are the
   articulation table, not ADPCM. `[MEASURED]` (86/86)
3. `desc[4]` excludes trailing all-zero 16-byte blocks from the declared sample-section size; that is
   the entire explanation of the `0x10..0x30` residuals in the brief. `[MEASURED]` (86/86)
4. The articulation table is exactly where VGMTrans puts it for `VERSION_3_1`: `collection + 0x40`,
   0x10-byte records, sample section immediately after. What differs from FF7 is the *field content*
   (§7.2), not the table position. `[MEASURED]`
5. Every FF8 song collection uses the same SPU destination address `0x2B000`, the same starting
   articulation id `0x40`, and reverb type `4`. Only `nArts` (32 or 64) and the sizes vary.
   `[MEASURED]` (86/86)
6. FF8 music **never references articulation ids 0..31** (collection id 0). Collection id 5
   (articulations 32..63) is the shared global bank, and every song that uses it does so through
   instrument **slot 0** with exactly the same 12 key zones. This confirms the "global instruments"
   hypothesis for id 5, and rules it out for id 0. `[MEASURED]` (§9)

---

## 1. Method

### 1.1 Fixtures

`FF8PSF/` - 86 `.psf` documents (85 songs plus the four `.minipsf`/`917` re-cuts that duplicate an
existing payload; exact counts in §11.1), 1 `ff8.psflib` (the shared base image), and 82 `.minipsf`
re-encodings. Every `.psf` was decompressed and parsed *in memory* by the scripts below; the
already-decompressed copies under `scratch/ff8/exe/` were used only for spot checks.

### 1.2 What a `.psf` is here

`PSF1` = 16-byte header (`PSF\x01`, u32 compressed size, u32 uncompressed size, u32 CRC), then a
zlib stream, then an optional `[TAG]` block (`02-formats-psf-akao.md` §2). The zlib payload is a
**PS-X EXE**: a 0x800-byte header followed by the text. The header gives `text_vma` at +0x18 and
`text_size` at +0x1C, so `file offset = text_vma - payload_text_vma + 0x800` (`ff8lib.Image`).

| Object | text_vma | text_size | payload bytes | contents |
|---|---|---|---|---|
| `ff8.psflib` base | `0x80010000` | `0x190800` | 1,642,496 (`0x191000`) | FF8 main EXE + the two shared sample collections at VMA `0x800C0000` / `0x800D0000`; also the PSF patch boot code at `0x800B0088` |
| regular song overlay | `0x80100000` | `0x70800` | 462,848 (`0x71000`) | one song: descriptor + sequence + instruments + drums + one sample collection + zero padding |
| self-contained song | `0x80010000` | `0x1D0800` | 1,904,640 (`0x1D1000`) | base image and song already merged; the song's objects sit at VMA `0x80100000` (file `0xF0800 + ...`) |

`[MEASURED]` 82 of the 86 documents are regular overlays and 4 are self-contained (902, 903,
`FF8 917a`, `FF8 917b`).

### 1.3 Playback image and what the driver is handed

PSF layering patches the overlay's text bytes into the base image at the overlay's `text_vma`
(`0x80100000`). The FF8 patch boot code then, per the driver track `[FROM-DRIVER-CODE]`:

```
0x800B0088  PSF patch boot
   0x80012CC8  sound init
   0x80013A5C(0x800C0000, 1)      load shared collection id 0
   0x80013A5C(0x800D0000, 1)      load shared collection id 5
   0x80013A5C(0x80100000+desc[3], 1)   load this song's collection
   0x80012EAC(0x80100000+desc[1])      start the sequence
   0x800B0194  spin (idle loop)
```

So the object addresses a PSF consumer needs are all **overlay-base relative**, with the overlay base
being VMA `0x80100000` = payload file offset `0x800`:

```
overlay_base = payload_file(0x800)            /* = VMA 0x80100000 */
sequence     = overlay_base + desc[1]
collection   = overlay_base + desc[3]
```

`[MEASURED]` `desc[1]` is `0x14` in all 86 documents, so the sequence always starts immediately
after the 5-dword descriptor.

### 1.4 Oracles and scripts

Everything below is cross-checked with at least two independent oracles where possible.

| Oracle | What it establishes |
|---|---|
| **O1 parser** - `scratch/ff8/bank/*.py` | All layout facts; every table in this document is generated by these scripts. |
| **O2 driver code** - static RE by the driver track, `docs/61` | The boot order above, the collection copy loop (`0x800146F0`) that adds `spu_dest` to the first two art fields and copies arts to a global table at `0x80073E68 + artId*0x10`, the region/ADSR composition in the voice-setup path, and the art-id remap at `0x8001B400`. |
| **O3 dynamic trace** - `tools/psf_trace.ps1` -> `scratch/ff8/trace-102.jsonl` (12 s, song 102), `scratch/ff8/traces/104a-dont-be-afraid.jsonl` and `scratch/ff8/traces/106-find-your-way.jsonl` (30 s each) | `[MEASURED]` song 102: 3,991 active-voice snapshots, every `SSA`/`LSA` resolves to `(spu_dest+art.sample_offset)/8` and `(spu_dest+art.loop_offset)/8`; all three songs: observed ADSR1/ADSR2 reproduce the §9.3 composition or the sequence ADSR command override, and the direct-art set matches the `A1` operands (§9.6). |
| **O4 ADPCM decode** - `scratch/ff8/bank/wav_decode.py` | Decoded samples are smooth, correctly scaled audio; loop points land on block boundaries; each sample ends on an END block (§7.3, §7.5). |
| **O5 reference** - VGMTrans source | Cross-checks offsets and flag conventions; its FF8-specific discrepancies are listed in §12. |
| **O6 arithmetic** | `desc[4]`, the sequence block size, the collection layout formula, and the next-object offsets agree exactly across all 86 files. This is the strongest single check: it means the object graph is contiguous and no field is mis-sized. |

Scripts (all read-only, all under `scratch/ff8/bank/`):

| Script | Output |
|---|---|
| `ff8lib.py` | PSF/PS-X EXE loader, merged-image helper, u8/u16/u32/s16 helpers |
| `census.py` | `census.csv`, `census.json` (per-file structural census) |
| `bank_stats.py` | `bank.json`, `shared_banks.json`, `song_table.md`, `arts_102.json`, `arts_shared.json` |
| `use_set.py`, `use_set_addendum.py` | `ff8_use_set.csv`, `use_set.json`, `use_set_addendum.json` - the per-document `region ∪ drum ∪ direct` union, referenced sample bytes, direct-only dependence (§9.6.1); also the Celebration overlay-hash reconciliation (§2.3) |
| `adpcm_check.py`, `instr_probe2.py` | collection layout + block-flag verification |
| `wav_decode.py` | `wav/*.wav` decoded articulations |
| `trace_check2.py` | trace SSA/LSA cross-check |
| `drum_gap.py`, `drum_probe.py` | drum-kit table length and record semantics |
| `minipsf_map.py` | `minipsf_map.json` (document-count audit) |
| `anomaly_scan.py`, `final_details.py`, `aggregates.py`, `track_ptr_check.py` | the specific figures and anomaly resolutions quoted below |

---

## 2. Song overlay layout

### 2.1 The object graph

A regular song overlay is exactly this, in order, with no gaps:

```
overlay_base (file 0x800, VMA 0x80100000)
+0x00  5 x u32  song descriptor
+0x14  sequence block   (size desc[2]; sequence header 0x40 + track pointer table + track data
                         + instrument set + drum kit, packed by the sound bank generator)
+desc[3]  sample collection block (desc[4] bytes + trailing zero padding to the payload end)
```

`[MEASURED]` 82/82 regular overlays satisfy `seq + 4 + desc[2] == coll` exactly; the collection is
the last object and everything after `coll + desc[4]` (plus trailing zero blocks) is zero to the end
of the `0x71000`-byte payload.

### 2.2 The song descriptor (5 u32 at overlay_base)

| Offset | Field | 102 | Measured over 86 files |
|---|---|---|---|
| +0x00 | version / format id | `2` | always `2` `[MEASURED]` |
| +0x04 | sequence offset (overlay-relative) | `0x14` | always `0x14` `[MEASURED]` |
| +0x08 | sequence block size | `0xB90` | equals the sequence header's size at seq+0x06, 86/86 `[MEASURED]` |
| +0x0C | sample-collection offset (overlay-relative) | `0xBA8` | `0x14 + 4 + desc[2]` in all regular overlays `[MEASURED]` |
| +0x10 | sample-collection total size | `0x3FB40` | `0x40 + 0x10*nArts + sample_size - trailingZeroBlocks`, 86/86 `[MEASURED]` |

The last row is the resolution of the size residuals seen in the brief:

```
trailingZeroBlocks = 0, 0x10, 0x20 or 0x30   (a run of 16-byte all-zero blocks at the end of the
                                              declared sample section)
desc[4] = (0x40 + 0x10*nArts + sample_size) - trailingZeroBlocks
```

`[MEASURED]` residual distribution over the 86 documents: `0` in 19, `-0x10` in 15, `-0x20` in 23,
`-0x30` in 29; and `-residual == trailingZeroBlocks` in 86/86. This is the same trimming rule VGMTrans
implements at the end of `AkaoSampColl::parseSampleInfo()` `[FROM-REFERENCE]`.

### 2.3 The self-contained documents

The four "merged" documents are the base `ff8.psflib` payload with `text_size` extended from
`0x190800` to `0x1D0800` (an extra `0x40000` bytes) and the song's objects present at VMA
`0x80100000` (file `0xF0800`). Reading the descriptor at that address works identically: 902's
descriptor is `{2, 0x14, 0x30F8, 0x3110, 0x3F3E0}`, sequence at `0xF0814`, collection at `0xF3910`.
`[MEASURED]`

`[MEASURED]` 902 and `FF8 917a` are byte-identical full images; 903 and `FF8 917b` are
byte-identical full images; the two image pairs differ in exactly **three bytes** at payload offsets
`0xA0920`, `0xA0924`, `0xA0925` (`80, FE, 0F` versus `7F, 01, F0`). Those offsets are **below the
overlay start at file `0xF0800`**, i.e. in the *shared base image*, not in the song data: hashing the
overlay from `0xF0800` to the end gives the same digest for all four files, and so do the sequence and
collection ranges (seq `0xF0814`, collection `0xF3910`). The four merged Celebration documents are
therefore **one song payload** (one sequence + one collection, present four times), and docs/63's
count of **83 distinct sequence payloads** across the corpus is the correct document-level figure;
the "84 distinct" figure elsewhere counts distinct *full images*, of which there are 84 (`902`/`917a`
and `903`/`917b` are two image digests). The `info.txt` note ("917a and 917b were originally smooshed
in the same file and playing simultaneously, separated by CaitSith2") is consistent: the split
produced two of these four duplicates.

---

## 3. Sequence header (0x40 bytes at seq)

`[READ-FROM-DATA]` Balamb Garden (102), file 0x814:

```
000814  41 4b 41 4f 1b 00 90 0b 04 00 00 00 00 00 00 00  AKAO............
000824  7f 00 00 00 1d 00 00 00 00 00 00 00 00 00 00 00  ................
000834  ff ff ff 03 00 00 00 00 00 00 00 00 00 00 00 00  ................
000844  10 0a 00 00 00 00 00 00 00 00 00 00 00 00 00 00  ................
000854  34 00 a0 00 f1 00 35 01 ...                     4.....5.
```

| Offset | Type | Field | Measured values |
|---|---|---|---|
| +0x00 | 4 bytes | signature `AKAO` | 86/86 `[MEASURED]` |
| +0x04 | u16 | sequence id | 1..98 `[MEASURED]` |
| +0x06 | u16 | **sequence block size** | 0x248..0x39C0 `[MEASURED]` |
| +0x08 | u16 | reverb type / reverb preset id | **4 for all 86 documents** `[MEASURED]` |
| +0x0A | u16 | timestamp fields upstream (BCD date/time) - **zero in every FF8 song** | 0 `[MEASURED]` |
| +0x0C | u32 | 0 | 0 `[MEASURED]` |
| +0x10 | u32 | master/sequence volume, 0..127 | 70..127; 127 in 31 songs, 100 in 12, 94 in 7, ... `[MEASURED]` |
| +0x14 | u32 | associated sample-set id = the song collection's id | 0..186; matches the collection id 85/86 `[MEASURED]` |
| +0x18 | u32 | 0 | 0 `[MEASURED]` |
| +0x1C | u32 | 0 | 0 `[MEASURED]` |
| +0x20 | u32 | **track bitmask** | always `(1 << nTracks) - 1`; nTracks 1..32 `[MEASURED]` |
| +0x24 | u32 | flags word (see below) | 0 in 82; nonzero in 4 `[MEASURED]` |
| +0x28 | u32 | 0 | 0 `[MEASURED]` |
| +0x2C | u32 | 0 | 0 `[MEASURED]` |
| +0x30 | u32 | **instrument-set offset**, relative to the field's own address | e.g. `0xA10` for 102 `[MEASURED]` |
| +0x34 | u32 | **drum-set offset**, same rule; `0` = no drum kit | nonzero in 78 songs `[MEASURED]` |
| +0x38 | u32 | 0 | 0 `[MEASURED]` |
| +0x3C | u32 | 0 | 0 `[MEASURED]` |
| +0x40 | u16 × nTracks | track pointer table; `target = (seq + 0x40 + 2*i) + rel` | validated monotonic and inside the block, 82/82 overlays `[MEASURED]` |

**Size semantics.** The size at +0x06 counts from +0x04, i.e. the block ends at `seq + 4 + size`
and the next object (the collection) begins there. `[MEASURED]` this holds 82/82 for regular overlays.
It is the exact analogue of the FF7 collection art-record convention where a "length" counts from the
`id` field, not from the signature.

**Track pointers.** The table base is +0x40 (for `VERSION_3_x`; FF7's is +0x10, `[FROM-REFERENCE]`
`AkaoSeq::parseTrackPointers`), and each u16 is relative to the address of its own slot. `[MEASURED]`
for 102: 26 tracks, table ends at `0x888`, first target `0x888`, last `0x121D`, all targets
non-decreasing and inside the block. The last track's data runs to the end of the block, where the
instrument set begins. Full track decoding is the sequence track's scope (docs/63); the bank layout
only needs to know that the sequence block bounds the instruments.

**The +0x24 flags word.** `[MEASURED]` nonzero in only four songs: 104a `0x2000`, 113 `0x2000`,
108 `0x08000000`, 205 `0x80`. `[FROM-DRIVER-CODE]` this is the sequence's *driver-flags* word: it is
consulted by the art-id remap at `0x8001B400`, which tests bit `0x400` (never present in this corpus),
so for FF8 the remap is a **dormant format feature**, not an active playback rule (§8.3). The other
bits' meaning is `[UNVERIFIED]`; they do not correlate with drums, track count or collection shape.
The word is *not* the per-track slur/legato/effect flag word (that lives at `track+0x9A`).

---

## 4. Instrument sets

### 4.1 Structure

```
instr_set = seq + 0x30 + (u32 at seq+0x30)          /* 102: 0x814+0x30+0xA10 = 0x1254 */
+0x00  16 x u16  slot pointers (0xFFFF = unused)
+0x20  slot data;       instrument i's region list starts at instr_set + 0x20 + ptr[i]
```

`[READ-FROM-DATA]` 102 instrument set at file 0x1254:

```
001254  00 00 68 00 98 00 c0 00 d8 00 00 01 18 01 ff ff  ..h.............
001264  ff ff ff ff ff ff ff ff ff ff ff ff ff ff ff ff  ................
001274  20 00 2a 00 7f 03 0b 7f 21 2b 2f 00 7f 03 0b 7f   .*.....!+/.....
```

Slots: `[0]=0x0000, [1]=0x0068, [2]=0x0098, [3]=0x00C0, [4]=0x00D8, [5]=0x0100, [6]=0x0118`,
`[7..15]=0xFFFF`. Slot 0's pointer is `0`, which is valid and addresses `instr_set+0x20`; this is a
common trap because a naive "ptr == 0 means empty" test drops instrument 0. VGMTrans gets this right
(`i == 0` special case) `[FROM-REFERENCE]`.

`[MEASURED]` over the 80 files that have an instrument set: slots used 1..11 (distribution
1:15, 5:14, 2:11, 4:11, 7:10, 3:7, 8:5, 9:3, 6:3, 11:1); 1,631 regions in total. Six songs have
no instrument set at all (§11.4).

### 4.2 Region records (8 bytes, terminated by 8 zero bytes)

| Offset | Field | Meaning | Measured (1,631 regions) |
|---|---|---|---|
| +0 | u8 | articulation id in the global art table | 32..104 `[MEASURED]` |
| +1 | u8 | key low | 0..127; 3 malformed `keyLow > keyHigh` cases `[MEASURED]` |
| +2 | u8 | key high | 0..135 (values >127 occur; the driver's key compare is on the note) `[MEASURED]` |
| +3 | u8 | attack rate (7-bit, 0..127) | {0,24,43,44,48,51,52,53,58} `[MEASURED]` |
| +4 | u8 | sustain rate (7-bit) | 54..127 `[MEASURED]` |
| +5 | u8 | sustain mode | **only 3 or 7** `[MEASURED]` |
| +6 | u8 | release rate | 7..15 `[MEASURED]` |
| +7 | u8 | volume | 127 in 1,548/1,631; otherwise 0,55,70,75,86,88,90,95,100,... `[MEASURED]` |

The region list is a *key-split* multisample assignment: the note's key selects the first record with
`keyLow <= key <= keyHigh`, and that record's articulation id selects the sample and its base
envelope/pitch. `[FROM-DRIVER-CODE]` the voice-setup path composes the played voice's envelope from
the art-table base (`ADSR1`/`ADSR2`) and these region rates/modes, but **the art bytes are seeds held
in per-track state, not inputs recomputed every note**; the exact code is transcribed in §9.3.
`[MEASURED]` (trace) the observed per-voice `ADSR1` on song 102 is `0x00FF` when the region's attack
rate is 0 (all of 102's regions), and `0x20FF` on the tracks that early in the stream execute
`0xAD AdsrAttackRate` with operand 32. `ADSR2` is `0x4FCC`/`0x4FCD` (release 12/13) on tracks that
execute `0xB1 AdsrSustainRate` with operand 63 (17 of 102's tracks do), and `0x4F47` for art 80, a
direct-art voice that used the art bytes unchanged (§9.6). **The apparent region-vs-register
discrepancy is resolved in §9.3**: the region value is used when no ADSR command overrides it, and a
sequence ADSR command overrides it otherwise. `[MEASURED]`

`[READ-FROM-DATA]` 102's seven instruments:

| slot | regions | key coverage | articulation ids | notes |
|---|---|---|---|---|
| 0 | 12 | 0..179 | 32,33,34,35,36,37,38,39,40,41,42,43 | the shared global instrument (§9); all `ar=0, sr=0x7F, sm=3, rr=0x0B, vol=0x7F` |
| 1 | 5 | 24..120 | 64,65,66,67,68 | song samples; `rr=0x0C` |
| 2 | 4 | 8..135 | 69,70,71,72 | `rr=0x0D` |
| 3 | 2 | 40..117 | 73,74 | |
| 4 | 4 | 0..149 | 76,77,78,79 | |
| 5 | 2 | 8..120 | 82,83 | |
| 6 | 2 | 8..135 | 84,85 | |

The key ranges deliberately overlap the full MIDI range in some instruments (instrument 0 covers
0..179 through 12 zones; instrument 4 covers 0..149 through 4), so "which sample plays" is a
per-instrument key split, not a fixed mapping.

### 4.3 Malformed regions

Three regions have `keyLow > keyHigh` (203 instrument 1/art 67, 307 instrument 3/art 80,
312 instrument 0/art 65). VGMTrans clamps the first region's `keyLow` to 0 and the last region's
`keyHigh` to 0x7F and widens subsequent gaps `[FROM-REFERENCE]`. The FF8 corpus needs no repair
beyond not crashing on the comparison; the driver compares a key against the pair directly, so such a
region simply never matches `[INFERRED]`.

---

## 5. Drum kits

### 5.1 Structure

```
drum_set = seq + 0x34 + (u32 at seq+0x34)        /* 0 = no drum kit */
records: 8 bytes each, indexed by MIDI key 0..N-1
```

`[MEASURED]` 78 of the 86 documents carry a drum set; 8 do not (102, 103, 106, 114, 120, 208, 308,
901 - of these, 308 also has no instrument set, §11.4). The drum set immediately follows the
instrument set's region lists, and the **collection immediately follows the drum table**:

```
table_bytes = coll_fo - drum_fo - 4       /* the last 4 bytes before the collection are zero pad */
n_records   = table_bytes / 8
```

`[MEASURED]` this holds for all 78 kits; `n_records` ranges 50..92 (20 distinct values, most commonly
82); the last 4 bytes before the collection are `00 00 00 00` in 78/78; and the highest key that has
a record is always `n_records - 1` (so the generator wrote exactly `highest_used_key + 1` records,
then aligned).
The record count is *not* always 128, so a parser must bound the table by the collection offset (or,
equivalently, by the sequence block end) - a fixed 128-record read runs into the collection header
and turns `AKAO` into two junk records. VGMTrans reads 128 records with a zero-record skip and a
`0xFFFFFFFF` terminator `[FROM-REFERENCE]`, which happens to be harmless for FF8 because the junk
records address keys above the used range, but it is not the format's rule.

### 5.2 Record fields

| Offset | Field | Measured over all 423 used records |
|---|---|---|
| +0 | u8 associated articulation id | **64..86** in all 78 kits (song collection only; never a shared art) `[MEASURED]` |
| +1 | u8 relative unity key | 42..79, 28 distinct values (the driver uses it to derive the sample's played pitch) `[MEASURED]` |
| +2 | u8 attack rate | **always 0** `[MEASURED]` |
| +3 | u8 sustain rate | 32..127, 20 distinct values `[MEASURED]` |
| +4 | u8 sustain mode | **only 3 or 7**, same set as the melodic regions `[MEASURED]` |
| +5 | u8 release rate | 7..20, 11 distinct values `[MEASURED]` |
| +6 | u8 attenuation | 40..127 (127 = loudest, the most common value); larger = quieter (VGMTrans: volume = raw/128 at VERSION_3_x, i.e. 0 means full) `[MEASURED]`/`[FROM-REFERENCE]` |
| +7 | u8 pan and reverb | low 7 bits = pan (0..127, 37 distinct), bit 7 = reverb on/off (`[FROM-REFERENCE]`); reverb is ON in 389 of the 423 used records `[MEASURED]`; the most common byte is `0xC0` = centre pan + reverb on |

The key is the record index; a drum program ignores the melodic octave mapping `[FROM-REFERENCE]`.
`[MEASURED]` used keys in the corpus span 36..91, and a kit has 1..16 used keys (mean 5.4).
`[READ-FROM-DATA]` 104a `Don't Be Afraid` kit at 0x2804, 73 records: the used records are at keys 55
and 72 (the other keys up to 72 are zero records), e.g.

```
key 55 (note 79): 46 48 00 7f 03 0c 50 bc   art=70 relUnity=72 ar=0 sr=0x7F sm=3 rr=12 atten=80 panrev=0xBC
key 72 (note 96): 40 41 00 7f 07 0d 78 c0   art=64 relUnity=65 ar=0 sr=0x7F sm=7 rr=13 atten=120 panrev=0xC0
```

### 5.3 Drum kits and one-shot samples

Drum articulations are ordinary art-table records, but their samples are usually **one-shot**: their
loop offset equals their sample offset (`loop == samp`, e.g. 104a art 64 has both 0), and their final
ADPCM block carries END|MUTE (flag `0x01`) rather than END|REPEAT (`0x03`). `[MEASURED]` 104a: 17
unique samples, 13 end with `0x03` and 4 with `0x01`. Melodic samples in the same song are the looped
ones. This is the bank-side signal for "one-shot" and the internal model needs a `looped` flag from
`loop != samp` (or from the END flag) rather than assuming every articulation loops.

---

## 6. Sample collections

### 6.1 Header (0x40 bytes at collection)

`[READ-FROM-DATA]` 102 collection at file 0x13A8:

```
0013A8  41 4b 41 4f 1d 00 00 00 00 00 00 00 00 00 00 00  AKAO............
0013B8  00 b0 02 00 00 f7 03 00 40 00 00 00 40 00 00 00  ........@...@...
0013C8  00 00 00 00 00 00 00 00 ...                       (zeros to +0x3F)
```

| Offset | Type | Field | Measured |
|---|---|---|---|
| +0x00 | 4 | signature `AKAO` | 86/86 song collections + both shared collections `[MEASURED]` |
| +0x04 | u32 | collection id (= associated sample-set id) | song collections 10..186; shared collections 0 and 5 `[MEASURED]` |
| +0x08 | u32 | 0 | 0 in all 88 collections `[MEASURED]` |
| +0x0C | u32 | 0 | 0 `[MEASURED]` |
| +0x10 | u32 | **SPU destination address** | **0x2B000 for all 86 song collections** `[MEASURED]`; 0x3100 and 0xB000 for the shared ones |
| +0x14 | u32 | **sample-section size in bytes** | 0xA180..0x3FF80 `[MEASURED]` |
| +0x18 | u32 | **starting articulation id** | **0x40 for all 86 song collections** `[MEASURED]`; 0 and 0x20 for the shared ones |
| +0x1C | u32 | **number of articulations** | 32 (44 songs) or 64 (42 songs) `[MEASURED]` |
| +0x20..+0x3F | - | zero | 0 `[MEASURED]` |

Layout formulas:

```
arts           = collection + 0x40                     nArts * 0x10 bytes
sample section = collection + 0x40 + 0x10*nArts       sample_size bytes
collection end = sample section + sample_size
trailing zeros = (desc[4] excludes up to 3 of them)
```

`[MEASURED]` the sample offsets in the art table are all 16-byte aligned (86/86) and every loop
offset is 16-byte aligned and inside its sample span (86/86).

### 6.2 Articulation record (0x10 bytes)

| Offset | Type | Field | Measured |
|---|---|---|---|
| +0x00 | u32 | **sample start offset**, relative to the collection's SPU destination | 0 .. sample_size-16, 16-aligned `[MEASURED]` |
| +0x04 | u32 | **loop start offset**, relative to the SPU destination (**not** to the sample start) | `samp <= loop <= next sample start`, 16-aligned `[MEASURED]` |
| +0x08 | s16 | **pitch multiplier**, raw | -32768..11769; 1,229 of 4,096 arts nonzero `[MEASURED]` |
| +0x0A | u16 | **unity key** (MIDI note the sample is recorded at) | mostly multiples of 12: 72 x3343, 60 x328, 84 x182, 48 x121, 36 x36, 96 x18, ... `[MEASURED]` |
| +0x0C | u16 | **ADSR1 base** (raw PSX ADSR1) | 0x00FF x4019, 0x35FF x52, 0x00F0 x23, 0x29FF, 0x33FF `[MEASURED]` |
| +0x0E | u16 | **ADSR2 base** (raw PSX ADSR2) | 0x5FC7 x3739, 0x5FCC, 0x5FCE, 0x4F4C, 0x5007, ... `[MEASURED]` |

The pitch field is the one that most easily misleads. The driver computes a **frequency multiplier**
at `0x8001B690` `[FROM-DRIVER-CODE]`:

```c
double mult = (raw >= 0) ? 1.0 + raw / 32768.0
                         : (uint16_t)raw / 65536.0;
```

so raw `0` = 1.0 (= no detune), positive raw tunes *up* (up to +12 semitones at 32767), and negative
raw uses the two's-complement low-16 value over 65536 (so `-21874` = `43702/65536` = 0.6669, about
-700 cents). `[MEASURED]` the corpus's factors are 0.5..1.359 with median 0.785, so about half the
articulations are deliberately pitched *below* their unity key by a fractional amount - this is a
per-sample tuning correction, not a note transposition. It must be carried as the raw multiplier
(or as the raw s16), *not* folded into a cents integer and *not* folded into the unity key: VGMTrans
converts it to cents and subtracts the coarse part from `unityKey`, which throws away the fine part
in a way that cannot be inverted `[FROM-REFERENCE]` (see §12).

### 6.3 Filler / duplicate articulations

Every collection pads its art table so the *table* has a round count; the padding arts repeat the
last real sample. `[MEASURED]` `[INFERRED as intent]`:

| Collection | nArts | unique samples | duplicate arts |
|---|---|---|---|
| song 102 | 64 | 22 (arts 64..85) | arts 86..127 all repeat art 85's (sample, loop) |
| song 104a | 32 | 17 | arts 81..95 repeat art 80's |
| shared id 5 | 32 | 12 (arts 32..43) | arts 44..63 repeat art 43's |
| shared id 0 | 256 | 18 (arts 0..17) | arts 18..255 repeat art 17's |

Consequences: (a) "number of articulations" is not "number of samples", and the UI must not present
filler arts as samples; (b) the duplicate arts are perfectly valid to the driver (they alias the last
sample with the same tuning/envelope), which is why nothing breaks when a sequence references one;
(c) a per-song census must count unique sample starts, not art records. `[MEASURED]` unique samples
per song: 4..41, mean 17.0.

### 6.4 Sample data: PSX ADPCM and the block flags

The sample section is raw PSX SPU ADPCM: 16-byte blocks, each `[shift/filter][flags][14 data bytes]`,
28 samples per block. `[MEASURED]`

- Block header byte: high nibble shift (0..12 observed), low nibble filter (0..3 are the real
  hardware filters; the corpus also contains 4..8, which the SPU treats as no-filter/alias). The
  first 16 bytes of a sample may be a silent all-zero block.
- Flags byte: bit0 = END, bit1 = REPEAT, bit2 = LOOP START (the PSX SPU meaning, see
  `core/src/chip/spu_adpcm.cpp` for the project's measured FF7 evidence).
- FF8's actual usage `[MEASURED]`: exactly **one END|REPEAT block (`0x03`) at the last block of each
  looped sample**, END|MUTE (`0x01`) at the last block of a one-shot sample, and `0x02` (repeat bit
  only, no end) on all other blocks; **bit2 (loop start) is never set** in the whole corpus. The
  END-block count equals the unique-sample count in 85/86 files (the 86th, 213, is explained in
  §11.4: its "9th sample" is zero-length).
- Therefore FF8 loop playback is: the driver sets the voice's loop address from the art record
  (`spu_dest + art.loop`), and hardware loops when it reaches the END|REPEAT block. The art table,
  not the block flags, is the authority for *where* the loop begins - the same division of labour the
  project already measured for FF7 (`core/src/chip/spu_adpcm.cpp`, "the record's `spuLoop` is the
  authority"). `[MEASURED]` §8.2 confirms the loop addresses against the dynamic trace.

### 6.5 Worked example: 102 Balamb Garden

**Descriptor:** `{2, 0x14, 0xB90, 0xBA8, 0x3FB40}`.
`seq = 0x814`, `seq_end = 0x814+4+0xB90 = 0x13A8 = collection`. `nArts = 64`,
`sample_size = 0x3F700`, `spu_dest = 0x2B000`, `start_art = 0x40`, trailing zeros `0`,
`desc[4] = 0x40 + 0x400 + 0x3F700 = 0x3FB40` exact.

**Sequence:** id 27, size 0xB90, reverb 4, volume 127, sample-set id 29, track mask `0x03FFFFFF`
(26 tracks), instrument set at `0x814+0x30+0xA10 = 0x1254`, no drum set.

**Instrument set:** slots 0..6 (see §4.2), regions at `0x1274..0x13A4`, terminator before the
collection at `0x13A8`.

**Collection:** header `AKAO`, id 29, SPU dest 0x2B000, size 0x3F700, start art 0x40, nArts 0x40.
Arts at `0x13E8`, samples at `0x17E8`, samples end `0x40EE8`, zero to `0x71000`.

**Articulation table, the 22 real samples** `[READ-FROM-DATA]` (sample/loop relative to 0x2B000,
length = next sample start - this start, `mult` = driver multiplier):

| art | sample | loop | len | unity | pitch raw | mult | ADSR1 | ADSR2 |
|---|---|---|---|---|---|---|---|---|
| 64 (0x40) | 0x000000 | 0x0024D0 | 0x3AD0 | 60 | 0xAA8E (-21874) | 0.6669 | 0x00FF | 0x5FC7 |
| 65 | 0x003AD0 | 0x005240 | 0x1770 | 72 | 0 | 1.0000 | 0x00FF | 0x5FC7 |
| 66 | 0x0061E0 | 0x008110 | 0x1F30 | 72 | 0xAAEB | 0.6666 | 0x00FF | 0x5FC7 |
| 67 | 0x008D10 | 0x00B520 | 0x2810 | 84 | 0 | 1.0000 | 0x00FF | 0x5FC7 |
| 68 | 0x00BD60 | 0x00DD40 | 0x1FE0 | 84 | 0xBF2D | 0.7477 | 0x00FF | 0x5FC7 |
| 69 | 0x00E900 | 0x011AA0 | 0x31A0 | 36 | 0xCA00 | 0.7891 | 0x00FF | 0x5FC7 |
| 70 | 0x0122F0 | 0x014760 | 0x2470 | 60 | 0xEDEC | 0.9291 | 0x00FF | 0x5FC7 |
| 71 | 0x014920 | 0x017130 | 0x2810 | 60 | 0xAA01 | 0.6641 | 0x00FF | 0x5FC7 |
| 72 | 0x017530 | 0x019DE0 | 0x28B0 | 72 | 0xC829 | 0.7824 | 0x00FF | 0x5FC7 |
| 73 | 0x019FF0 | 0x01AF10 | 0x0F20 | 72 | 0xFF00 | 0.9961 | 0x00FF | 0x5FC7 |
| 74 | 0x01BD20 | 0x01D3F0 | 0x16D0 | 72 | 0xBF00 | 0.7461 | 0x00FF | 0x5FC7 |
| 75 | 0x01DBF0 | 0x01EAE0 | 0x0EF0 | 72 | 0x8F00 | 0.5586 | 0x00FF | 0x5FC7 |
| 76 | 0x01F510 | 0x0210E0 | 0x1BD0 | 60 | 0xF4E0 | 0.9563 | 0x00FF | 0x5FC7 |
| 77 | 0x021250 | 0x0229A0 | 0x1750 | 60 | 0x91EC | 0.5698 | 0x00FF | 0x5FC7 |
| 78 | 0x022CA0 | 0x0249D0 | 0x1D30 | 72 | 0xDAF7 | 0.8562 | 0x00FF | 0x5FC7 |
| 79 | 0x024D30 | 0x026120 | 0x13F0 | 72 | 0x9933 | 0.5989 | 0x00FF | 0x5FC7 |
| 80 | 0x0261B0 | 0x0284A0 | 0x22F0 | 72 | 0xFF69 | 0.9973 | 0x00FF | 0x4F47 |
| 81 | 0x028890 | 0x02C890 | 0x4000 | 72 | 0x0710 (1808) | 1.0552 | 0x00FF | 0x5007 |
| 82 | 0x02CF70 | 0x030090 | 0x3120 | 72 | 0xF7FF | 0.9687 | 0x00FF | 0x5FC7 |
| 83 | 0x0316A0 | 0x033600 | 0x1F60 | 84 | 0xE0FF | 0.8789 | 0x00FF | 0x5FC7 |
| 84 | 0x034300 | 0x037540 | 0x3240 | 72 | 0xF0FF | 0.9414 | 0x00FF | 0x5FC7 |
| 85 | 0x039CC0 | 0x03C8F0 | 0x2C30 | 84 | 0xEECB | 0.9330 | 0x00FF | 0x5FC7 |

Arts 86..127 repeat art 85's `(0x39CC0, 0x3C8F0, 0xEECB, 84, 0x00FF, 0x5FC7)`.
`[MEASURED]` END-block positions (sample-section-relative): `0x3AC0, 0x61D0, 0x8D00, 0xBD50, 0xE8F0,
0x122E0, 0x14910, 0x17520, 0x19FE0, 0x1BD10, 0x1DBE0, 0x1F500, 0x21240, 0x22C90, 0x24D20,
0x261A0, 0x28880, 0x2CF60, 0x31690, 0x342F0, 0x39CB0, 0x3F6F0` - each exactly 16 bytes before the
next sample start, all flags `0x03`.

**SPU placement:** `0x2B000` (art 64) .. `0x6A700` (art 85 end), 0x3F700 bytes.
`[MEASURED]` trace confirmation: voice `SSA` on song 102 takes exactly 10 values, all of the form
`(0x2B000 + art.sample)/8`: `0x5600` (art 64), `0x5D5A` (65), `0x67A2` (67), `0x6DAC` (68),
`0x7A5E` (70), `0x7F24` (71), `0x94A2` (76), `0x984A` (77), `0x9B94` (78), `0xA236` (80); the
corresponding `LSA` values are `(0x2B000 + art.loop)/8`. 3,991 of 3,991 active snapshots resolve;
0 unknowns. Note the arts the *melodic instrument regions* reference through shared id 5
(32..43) do **not** appear in this 12-second trace, i.e. slot 0 was not played in the captured
window of this song. `[MEASURED]`

### 6.6 Worked example: 104a `Don't Be Afraid` (drum-heavy battle song)

`[READ-FROM-DATA]` The battle theme is the canonical example of all three instrument mechanisms at
once: the shared global instrument, two song-specific melodic instruments, and a drum kit.

**Descriptor:** `{2, 0x14, 0x2238, 0x2250, 0x1DD10}`.
`seq = 0x814`, `seq_end = 0x814+4+0x2238 = 0x2A50 = collection`. `nArts = 32`,
`sample_size = 0x1DB00` (121,600 B = 17 unique samples), `spu_dest = 0x2B000`, `start_art = 0x40`.
`0x40 + 0x200 + 0x1DB00 = 0x1DD40`; trailing zero blocks `0x30`; `desc[4] = 0x1DD40 - 0x30 = 0x1DD10`
exact.

**Sequence:** id 6, block 0x2238, reverb 4, volume 92, sample-set id 15, track mask `0x1FFFF`
(17 tracks), instrument set `0x814+0x30+0x1F20 = 0x2764`, drum set `0x814+0x34+0x1FBC = 0x2804`.

**Instrument set:** two slots, both used, at `0x2784` and `0x27EC`:
- slot 0: 12 regions, arts 32..43, keys 0..42 / 43..47 / ... / 93..179 - the shared global patch,
  `rr=0x0A`.
- slot 1: 2 regions, art 82 keys 0..65, art 83 keys 66..179, `rr=0x07`, both song samples.

**Drum kit:** 73 records at 0x2804 (highest used key 72 + 1), 4 zero bytes of pad at 0x2A4C, then
the collection. Used records: key 55 (art 70, relUnity 72, sustainRate 127, sustainMode 3,
releaseRate 12, attenuation 80, pan/reverb `0xBC` = pan 0x3C + reverb on) and key 72 (art 64,
relUnity 65, sustainMode 7, releaseRate 13, attenuation 120, `0xC0` = centre + reverb).

**Collection:** id 15, 17 unique samples, `0x1DB00` bytes, arts 64..? used by the melodic slot and the
drums; 16 of the 17 samples are looped (`loop != samp`), art 64 and art 70 are one-shots (used only by
the drum kit). `[MEASURED]` the END blocks are 13 with `0x03` (END|REPEAT) and 4 with `0x01`
(END|MUTE) - the one-shots. Example rows:

| art | sample | loop | len | unity | mult | kind |
|---|---|---|---|---|---|---|
| 64 | 0x000000 | 0x000000 | 20928 | 72 | 1.0078 | one-shot (drum) |
| 65 | 0x0051C0 | 0x006440 | 7024 | 72 | 0.6367 | looped |
| 67 | 0x0079F0 | 0x0079F0 | 832 | 45 | 1.0000 | one-shot |
| 70 | 0x00AA60 | 0x00AA60 | 8416 | 72 | 1.0000 | one-shot (drum) |
| 82 | 0x01A4D0 | 0x01B390 | 5664 | 60 | 0.8918 | looped (melodic slot 1) |
| 83 | 0x01BAF0 | 0x01CA00 | 4880 | 60 | 0.5914 | looped (melodic slot 1) |

The SPU footprint is `0x2B000..0x48B00`; the sample upload overwrites the previous song's
`0x2B000` area, while the shared instruments 32..43 stay resident at `0xB000..0x2AF40`.

### 6.7 Worked example: 106 `Find Your Way` (global-bank-heavy song)

`[READ-FROM-DATA]` The extreme case of shared-bank use: the entire melodic layer is the global
instrument, and the song's own collection is carried but not referenced by any instrument region.

**Descriptor:** `{2, 0x14, 0xCD8, 0xCF0, 0x1F390}`. `seq = 0x814`,
`seq_end = 0x814+4+0xCD8 = 0x14F0 = collection`. `nArts = 32`, `sample_size = 0x1F180` (127,360 B,
10 unique samples), `spu_dest = 0x2B000`, `start_art = 0x40`;
`0x40+0x200+0x1F180 = 0x1F3C0`; trailing zeros `0x30`; `desc[4] = 0x1F390` exact.

**Sequence:** id 22, block 0xCD8, reverb 4, volume 114, sample-set id 21, 21 tracks,
instrument set `0x814+0x30+0xC20 = 0x1464`, **no drum set**.

**Instrument set:** exactly one slot used: slot 0, 12 regions, arts 32..43, `rr=0x0B`, covering
keys 0..179 - **the shared global patch is the song's only melodic instrument.** `[MEASURED]`

**Collection:** id 21, 32 arts but 10 unique samples under arts 64..73 (arts 74..95 are filler
aliases of art 73); 9 of the 10 are looped, art 71 is a one-shot. `[MEASURED]` **none of arts 64..73
is referenced by any of the 16 instrument slots, and there is no drum kit** - yet the collection is
what the song mostly plays. The 30 s trace shows every sounding art (64,65,66,67,68,69,70,72) with its
**raw art envelope** (`ADSR1 = 0x00FF`, `ADSR2 = 0x5FC7` etc., no region composition), and the
sequence's program-change operands are exactly 64..73. 106 therefore exercises the
**direct-articulation path** (§9.6): the `A1` operand selects an articulation id directly, bypassing
the 16-slot instrument set. `[MEASURED]` This is why "song collection present" does not by itself tell
an importer which samples a song uses - the union rule is in §9.6.
`901 The Landing (Demo)` has the same shape (one shared slot 0, no drum set, unreferenced own samples).

---

### 6.8 Decoded artifacts

`scratch/ff8/bank/wav_decode.py` decodes any articulation to PCM16 mono 44.1 kHz using the standard
PSX ADPCM predictors and writes `scratch/ff8/bank/wav/*.wav`:

```
102_art064_40_spu2B000.wav   26,348 samples, RMS 2746
102_art065_41_spu2EAD0.wav   17,500 samples, RMS 6037
102_art080_50_spu511B0.wav   17,416 samples, RMS 7441
104a_art064_40_spu2B000.wav  36,624 samples, RMS 16149
206_art064_40_spu2B000.wav    3,052 samples, RMS 9229
shared_id0_art000_spu03100.wav, shared_id0_art001_..., shared_id5_art032_... (arts 32..34)
```

`[MEASURED]` decoded RMS is in a musical range (2.7k..28k of 32767), the waveforms are smooth
(adjacent-sample-delta / RMS 0.14..0.34 versus 1.16 for white noise), and every decoded sample is an
integral number of 16-byte blocks. A correct decode is therefore independently audible; a wrong
header interpretation produces near-full-scale noise (RMS ~28k with clipped peaks; this was tested).

---

## 7. Address model and the SPU budget

### 7.1 Address model

```
SPU byte address of a sample  = collection.spu_dest + art.sample_offset
SPU byte address of its loop  = collection.spu_dest + art.loop_offset
SPU register value           = byte_address / 8     (the SPU register unit)
```

`[FROM-DRIVER-CODE]` the collection loader at `0x800146F0` adds `spu_dest` to the first two u32 of
every art record and stores the result in the driver's global art table
(`0x80073E68 + artId*0x10`), which is exactly this model. `[MEASURED]` confirmed against the dynamic
trace (§8.2/§6.5).

### 7.2 SPU memory map

With the base and one song collection resident, the FF8 address space is always:

| Region | SPU range | size | source |
|---|---|---|---|
| shared collection id 0 | 0x3100 .. 0xA080 | 0x6F80 (28.5 KiB) | `ff8.psflib` |
| shared collection id 5 | 0xB000 .. 0x2AF40 | 0x1FF40 (127.8 KiB) | `ff8.psflib` |
| song collection | 0x2B000 .. 0x2B000+sample_size | 0xA180..0x3FF80 | song overlay |
| highest sample end observed | **0x6AF80** (215 Wounded; next highest 201 at 0x6AB40, 118 at 0x6AB00, 102 at 0x6A700) | - | 215/201/118 |
| reverb work area | ~0x79000 class, ~28 KiB | - | driver + trace; class of address observed in the trace's transfer writes |

`[MEASURED]` peak sample usage is `0x6AF80 / 0x80000` = 83.5% of SPU RAM, leaving ~69 KiB for the
reverb work area and the driver's own scratch; the 512 KiB budget is not exceeded by any song.
`[MEASURED]` the trace's `TRANSFER_ADDR` writes show the driver's own DMA activity at `0x1000` and in
the `0x79000` class, but the bulk sample upload happens before the trace window; the sample image in
the PSF is the CPU-side copy the driver would DMA (block-for-block PSX ADPCM, §6.4).

### 7.3 Why the songs are 1:1 with a single collection load

`[FROM-DRIVER-CODE]` every song's collection has `spu_dest = 0x2B000`, so a new song simply overwrites
the previous song's sample area. Only the two shared collections are permanent residents. `[MEASURED]`
0x2B000 in 86/86 song collections; the base collections never move.

---

## 8. Shared banks versus per-song banks

### 8.1 The two base collections

| | id 0 | id 5 |
|---|---|---|
| VMA | `0x800C0000` | `0x800D0000` |
| file offset in `ff8.psflib` | `0xB0800` | `0xC0800` |
| SPU destination | `0x3100` | `0xB000` |
| sample-section size | `0x6F80` (28,544 B) | `0x1FF40` (130,880 B) |
| starting art id | `0` | `0x20` (32) |
| nArts | 256 | 32 |
| unique samples | 18 (arts 0..17) | 12 (arts 32..43) |
| duplicate arts | 18..255 repeat art 17 | 44..63 repeat art 43 |
| total size | `0x7FC0` | `0x20180` |
| unity keys | 60, 72 | 60 (arts 32..36), 72 (37..40), 96 (41..43) |
| ADSR1 / ADSR2 base | 0x00FF / 0x5FC7 | 0x00FF / 0x5FEA |

`[MEASURED]` both are loaded unconditionally by the PSF boot patch (§1.3) and are identical in every
song's playable image.

### 8.2 The global articulation-id space and the load order

The boot loads id 0, then id 5, then the song collection. Each collection writes its arts into the
driver's global table at `start_art_id + i` `[FROM-DRIVER-CODE]`, so **later loads overwrite earlier
ones**. The effective map for a song is therefore:

| art id | supplied by | how music reaches it `[MEASURED]` |
|---|---|---|
| 0 .. 31 | shared collection id 0 | **never** through an instrument region or drum record (0/86 songs); **yes** through direct `A1`/`FE 0A` operands in 3 documents: 114 (art 0x18), 308 (art 0x0D) and 315 (art 0x0B). In 308 this is the *only* thing that sounds. |
| 32 .. 63 | shared collection id 5 (32..43 real; 44..63 filler) | structurally present in **52 songs**, always as a complete 12-zone instrument in one slot; **actually selected via an `FE 14` slot program change in 43 songs** (the other 9 carry the slot but never program it - §9.6) |
| 64 .. 127 | song collection (start_art 0x40) | instrument regions, drums, and direct `A1`/`FE 0A` operands; per-song union in §9.6 |
| > 127 | nothing | never referenced `[MEASURED]` |

`[MEASURED]` the 52 shared-bank carriers reference the art ids 32..43 as a *complete set*: every one of
the 12 ids appears in each of those songs, in 12 key zones whose boundaries differ per song.
Instrument-region art-id usage in all 86 files: `32..104`; ids `105..127` are never referenced by
instrument regions (filler arts), though direct operands can select filler arts by number.

`[INFERRED]` collection id 5 is a single 12-zone **global instrument patch** (one multisample voice
spanning the keyboard, with the three unity-key groups 60/72/96), supplied to every song that wants
it through an instrument slot. This is the "strings/choir are global" claim, and it is true for id 5.
Collection id 0 (18 short samples, 28.5 KiB, lengths 80 B..~10 KiB, several with loop == sample) is
loaded by the same routine and **is** music-reachable, but only through direct-articulation operands:
3 documents name an art id in 0..31, and 308 `Odeka ke Chocobo` plays nothing else (its whole 20 s
trace is voices started on coll-0 art 13, 1,976 snapshots). It remains plausible that coll 0 is also
the default/SFX bank. `[MEASURED]` for the three users; `[INFERRED]` for the SFX role.

### 8.3 The art-id remap function

`[FROM-DRIVER-CODE]` Disassembling `0x8001B400` gives the whole function:

```asm
8001B400  andi  a0, a0, 0x400      ; driver flags bit 0x400
8001B404  beqz  a0, 8001B41C       ; off -> return art unchanged
8001B408  sltiu v0, a1, 0x40       ; art < 0x40 -> return unchanged
8001B40C  bnez  v0, 8001B41C
8001B410  sltiu v0, a1, 0x80       ; art >= 0x80 -> return unchanged
8001B414  bnez  v0, 8001B424
8001B418  addiu v0, a1, 0x20       ; 0x40 <= art < 0x80 -> art + 0x20
```

For FF8 this would move song-collection references (64..127) into 96..159, which no FF8 collection
covers, so it must be a mode for a different `VERSION_3_1` game (Chocobo Dungeon 2 / Chocobo Racing /
SaGa Frontier 2 / Racing Lagoon share the version). `[MEASURED]` no FF8 sequence header carries
`0x400` in its flags word (+0x24); the observed nonzero values are `0x80`, `0x2000`, `0x8000000`.
**For FF8 the remap is therefore dormant**, and the plan should not apply it. `[UNVERIFIED]` which
firmware/sequence condition enables it in the other games.

### 8.4 Per-song versus shared accounting

`[MEASURED]` over the 86 documents:

| quantity | bytes | MiB |
|---|---|---|
| sum of per-song sample-section sizes | 15,559,616 | 14.84 |
| sum of per-song collection totals (header + arts + samples) | 15,630,656 | 14.91 |
| shared collections (id 0 + id 5) | 164,160 | 0.16 |
| **nominal grand total** | **15,794,816** | **15.06** |
| **unique sample-section content** (77 distinct out of 86) | **13,487,360** | **12.86** |
| sum of per-song unique-sample bytes | 15,559,616 | 14.84 |

The **"about 13 MB of samples" claim is confirmed**: the distinct sample data across the whole FF8
PSF set is 12.86 MiB (13.49 MB decimal); the 14.84 MiB figure only double-counts the four pairs of
re-cuts (109a/b, 207a/b, 212a/b, 318a/b) and the four Celebration files.

---

## 9. Multi-sample behaviour and what the internal model must represent

### 9.1 The chain

```
program/instrument (16 slots, per sequence)
    -> key-split regions (8-byte records, ordered, keyLow/keyHigh)
       -> articulation id (global table 0..127)
          -> sample (start offset, loop offset within the song/shared collection)
             + unity key, pitch multiplier, ADSR1 base, ADSR2 base
          + region attackRate, sustainRate, sustainMode, releaseRate, volume
          -> SPU voice: pitch from note + unity + multiplier + region tuning,
             envelope composed from art base + region rates
drum program (per song drum kit)
    -> key-indexed record (art id, relative unity, rates, attenuation, pan|reverb)
```

This is why FF8 is **many-to-one** (many instruments/regions may share one articulation, many
articulations may reference one sample - the filler arts do exactly that), while FF7 `VERSION_1_0` is
**one sample per instrument** with the instrument's own art record (see docs/10 §10.1 and docs/12).
The `12-instrument-sample-model.md` model (Sample / Instrument / DrumKit with an assigned-samples
list) already has the right shape for FF8; §9.5 lists the fields it must add.

### 9.2 FF7 (`VERSION_1_0`) versus FF8 (`VERSION_3_1`)

| Aspect | FF7 `VERSION_1_0` | FF8 `VERSION_3_1` |
|---|---|---|
| sequence track-pointer offset | +0x10 | +0x40 |
| instrument set | 16 u16 slots at `seq+0x30+rel`, lists at `+0x20+ptr` | **same** |
| drum set | located in the sequence by the `0xEC` DrumOn operand (docs/12 §7.1) | **pointer in the sequence header at +0x34**, 8-byte key records |
| collection header | 0x10 bytes: `u32 SPU dest, u32 sample-size`, no `AKAO` signature needed; located by hard-coded `AkaoInstrDatLocation(instrAllOffset, instrDatOffset, startArt, nArts)` | **0x40 bytes with `AKAO` signature**, `id` at +4, `SPU dest +0x10`, `sample-size +0x14`, `start art +0x18`, `nArts +0x1C` |
| collection in memory | sample data at `instrAllOffset+0x10`, art table at `instrDatOffset` (data before arts) | **art table at `collection+0x40`, sample data after it** |
| articulation record | **0x40 bytes**: `u32 sampleStart` (absolute SPU addr), `u32 loopStart` (absolute), 8 one-byte ADSR fields at +8..+0xF, 12 u32 per-pitch-class base pitches at +0x10..+0x3F | **0x10 bytes**: `u32 sampleOffset` and `u32 loopOffset` **relative to the collection's SPU destination**, `s16 pitch multiplier`, `u16 unity key`, `u16 ADSR1`, `u16 ADSR2` |
| tuning model | 12-entry base-pitch table per articulation (`base_pitch / 4096` gives cents) | one fractional multiplier `1 + raw/32768` (or `u16/65536` for negatives) |
| ADSR | 8 byte fields, composed by the consumer | raw PSX `ADSR1`/`ADSR2` halves, then modified by the region's rates/modes |
| collection count per song | 1 (or 2 for One-Winged Angel's choir, loaded conditionally) | 3 resident: shared id 0, shared id 5, song collection (the song's art ids are 64..127 by construction) |
| start art / SPU dest | per-collection, vary | song collections: **always 0x40 / 0x2B000**; shared: 0 / 0x3100 and 0x20 / 0xB000 |
| sample data source | CPU image, uploaded once | CPU image, uploaded per song to 0x2B000 |

`[MEASURED]` for the FF8 column; `[FROM-REFERENCE]` plus docs/10 and docs/12 for the FF7 column.

### 9.3 Driver-side envelope composition (read from the disassembly)

`[FROM-DRIVER-CODE]` The art table's `ADSR1`/`ADSR2` are **seeds, not the final per-note values**.
Disassembling the melody voice-setup (`0x8001B42C`-`0x8001B68C`) and the drum voice-setup
(`0x8001B820`-`0x8001B9F0`) of the base image gives the path in full, and the code is identical in
both except that the drum path reads its region through `player->drum_set_ptr + (note << 3)` rather
than walking a key-split list (§9.4):

**At program change** (`0x8001C1A8`, called from `0x8001C1E0`; a second seed site at `0x8001CC30`):

```
track+0xFC  = art.sample_addr          (already spu_dest + sample_offset by the collection loader)
track+0x100 = art.loop_addr
track+0x106 = art.ADSR1                (state, 16-bit)
track+0x108 = art.ADSR2                (state, 16-bit)
```

**At each voice setup** (melody 0x8001B4F4-0x8001B688; `s1` = track, `s0` = selected 8-byte region,
`s2` = track+0x30 flags, `a0` = global art entry):

```
; art id, source address and loop address
art   = remapArt(driver_flags, region.artID)          ; 0x8001B400, dormant for FF8 (§8.3)
track+0x66  = art                                     ; current art id
track+0xFC  = art.sample_addr
track+0x100 = art.loop_addr
; ADSR1: attack bits
if (s2 & 0x100)  attack = track+0x106 & 0x7F00        ; keep what an opcode set
else             attack = region.attackRate << 8       ; region+3 melody / +2 drum
track+0x106 = attack | (art.ADSR1 & 0x80FF)
; ADSR2: sustain-rate bits
if (s2 & 0x800)  track+0x108 &= 0x3FDF                ; keep state, clear bit 5
else             track+0x108 = (track+0x108 & 0x201F) | (region.sustainRate << 6)
                                                       ; region+4 melody / +3 drum
; ADSR2: sustain direction
switch (region.sustainMode) { 3: state |= 0x4000; 5: state |= 0x8000; 7: state |= 0xC000; }
; ADSR2: release rate
if (!(s2 & 0x1000)) track+0x108 = (state & 0xFFE0) | region.releaseRate
                                                       ; region+6 melody / +5 drum
; ADSR2: the ART contributes only bit 5 here, not the whole word
track+0x108 |= (art.ADSR2 & 0x20)
track+0x10A  = region.volume                           ; region+7 / +6 drum
```

Three consequences that matter for the model and for anything that wants to reproduce the envelope:

1. **`art.ADSR2` is seeded once per program change and then edited in place.** It is *not*
   `(art.ADSR2 & 0x201F) | ...` per note. Per note only bit `0x20` of `art.ADSR2` is re-applied.
   Any model that recomputes ADSR2 from the art base every note will disagree with the driver after
   the first note on a track.
2. The three gates in `track+0x30` (`0x100` attack override, `0x800` sustain override, `0x1000`
   release override) make "the track's current state" win over the region bytes. `[UNVERIFIED]` which
   opcodes set them (the driver track's per-note ADSR commands are the candidates).
3. The drum path is the same composition with the record's fields at +2/+3/+4/+5
   (attack/sustain/sustainMode/release) and the index `note << 3` into the drum table.

**Trace comparison and resolution (three songs).** `[MEASURED]` The composition above is **exactly
right when no command overrides it**, and the sequence-side ADSR commands are what explained the
earlier one-bit discrepancy:

* 104a (drum-heavy): the sounding arts split cleanly into (a) instrument-region arts 82/83, observed
  `ADSR2 0x5FC7`, which is exactly `(art.ADSR2 & 0x201F) | (127<<6) | 0x4000 | release 7` using the
  stored region sustain rate; (b) drum arts 64/70, observed `0xDFCD` and `0x5FCC`, exactly the
  composition from the drum records' `sustainRate 127`, `sustainMode` 7 and 3, `releaseRate` 13 and
  12; (c) nine arts (66,67,68,69,71,73,74,75,79) whose observed `ADSR2` is the raw art base
  unchanged - direct-articulation voices (§9.6), with no region to compose.
* 106 (global-bank-heavy): every sounding art (64..70, 72) shows its raw art `ADSR2` and raw art
  `ADSR1`, and the program-change operands are 64..73: **all of 106's playback is
  direct-articulation of its own collection.**
* 102: observed `ADSR2` `0x4FCC`/`0x4FCD` and `ADSR1` `0x20FF` are the composition with the
  sustain-rate/attack fields overwritten by the stream. 102's tracks execute **`0xB1 AdsrSustainRate`
  with operand 63 (17 tracks)** and **`0xAD AdsrAttackRate` with operand 32 (5 tracks)**, matching
  `0x3F` and `0x20` exactly. This is what the three override gates exist for, and it closes Q3.

The earlier guess ("the field is reduced between the region byte and the SPU write") is withdrawn:
the file-side region rates are used as stored, and only the sequence ADSR commands change them.

**Direct articulation playback.** `[MEASURED]` one art that *sounds* on song 102, art id 80
(sample 0x261B0, SPU 0x511B0), is **not referenced by any of the 16 instrument slots**. Its observed
`ADSR2` is its own art base (`0x4F47`) with no region modification. FF8 therefore has a second way to
start a voice - select an articulation directly and use its envelope unchanged - in addition to
instrument/region selection. `[FROM-DRIVER-CODE]` the mechanism is the `A1`/`FE 0A` program-change
operand, which can carry an articulation id and seed the voice from the art table directly. It is
measured on 102 (art 80), 104a (nine direct arts) and 106 (its whole collection); see §9.6.

### 9.4 Drum record indexing

`[FROM-DRIVER-CODE]` The drum path at `0x8001B820` computes `record = player->drum_set_ptr +
(note << 3)` and reads art id at +0, relative unity at +1, attack at +2, sustain rate at +3, sustain
mode at +4, release at +5, attenuation at +6, pan/reverb at +7. It never reads a fixed 128 records,
which is exactly why the on-disk table only needs records up to the highest note the song uses
(§5.1), and why the 4 bytes before the collection are a zero pad rather than another record.


### 9.5 Additions the internal model needs

Against `12-instrument-sample-model.md` §2, FF8 requires:

1. `Sample.spuStart/spuLoop` must be **collection-relative offsets plus a collection identity**, or
   absolute addresses computed at load. The same `Sample` bytes are uploaded to 0x2B000 in every
   song; storing absolute SPU addresses alone loses which collection supplied them.
2. `Sample.pitchMultiplier` (double or raw s16) in addition to a cents field. The existing
   `fineTuneCents` is a lossy view of this field; keep the raw value.
3. `Sample.adsr1Base`/`adsr2Base` (raw u16) **and** the ability to show the composed envelope.
   The art table's AdSR is only a base; the instrument region modifies it.
4. `Instrument.samples` must be keyed by region: `(artId, keyLow, keyHigh, attackRate, sustainRate,
   sustainMode, releaseRate, volume)`, ordered, and malformed regions must be tolerated.
5. `Instrument.slot` (0..15) and `Program` mapping; slot 0 may be the shared global patch and is not
   the same instrument as another song's slot 0.
6. `DrumKit` records must carry `(key, artId, relUnityKey, attackRate, sustainRate, sustainMode,
   releaseRate, attenuation, pan, reverbOn)`; the kit has a real per-song record count (highest used
   key + 1), not a fixed 128.
7. `Sample.looped` derived from `loop != sample` / END flag; one-shot drum samples must not be
   treated as looped.
8. Provenance: each articulation id belongs to a specific collection (id 0 / 5 / song), and filler
   arts alias the last real sample. The UI must show one Sample per unique `(collection, sample
   offset)`, not one per art record.
9. The collection id (`sample-set id`) in the sequence header identifies the song collection; the two
   shared collections are implicit (always present in `ff8.psflib`).

### 9.6 Which samples a song actually uses (importer rule)

`[MEASURED]`/`[FROM-DRIVER-CODE]` A song's sounding articulations come from **three** independent
sources. An importer that wants the true sample-use set (for extraction, conversion, or the
instruments UI) must take the union:

```
used_arts(song) = { region.artID       for the regions of every instrument slot the song actually
                                        selects with an FE 14 key-split program change }
                | { drum_record.artID  for every used record of the song's drum kit }
                | { A1 / FE-0A operand  when the operand selects a direct articulation }
```

`[MEASURED]` "instrument slot the song actually selects" matters: 52 songs *carry* a shared-art
instrument structurally, but only 43 select it; in the other 9 the slot is present but never
programmed (so its regions do not contribute sound). The census below uses the selected-slot rule,
with a fallback to all slots for the six documents that have no `FE 14` events at all (308 and the
five chant songs; 308 has no slots anyway, and the chants have no instrument set).

`[FROM-DRIVER-CODE]`/`[MEASURED]` The opcode separation (docs/63 §63.5.6, `ff8_program_operands.csv`)
is exact in this corpus: **every direct art comes from `0xA1`** (`0xFE 0A` has zero events), its
operands are `0x0B..0x5F` (11..95), all below `0x80`, so both the `0x8001B400` and `0x8001C280`
remap branches are dormant and **the `A1` operand is the art id verbatim**. `0xFE 14` operands are
`0x00..0x0A` and index the 16-slot instrument bank, not the art table. There is no value-based
ambiguity: the opcode decides the meaning. "Direct-only" counts in this document therefore agree with
the census's `direct_only_arts` **after** the two data corrections noted below.

* **Instrument regions** (§4) - the melodic multi-sample path; the voice's envelope is the art base
  modified by the region bytes (§9.3). Example: 104a arts 82/83, 102 arts 64..85.
* **Drum records** (§5) - key-indexed; envelope = art base modified by the drum record bytes.
  Example: 104a arts 64/70.
* **Direct articulation** - the sequence's program-change operand is resolved through
  `0x8001B400` and can address an articulation id directly, which seeds the track from the art table
  with **no region composition at all**. The voice then sounds with the raw art envelope.
  `[MEASURED]` evidence:
  - 102: art 80 sounds (`SSA 0x511B0`) with raw `ADSR2 = 0x4F47`; the `A1` operands include 80 (and 81).
  - 104a: nine sounding arts (66,67,68,69,71,73,74,75,79) are not referenced by any region or drum
    record yet sound with raw art envelopes; the program-change operands are 66..76.
  - 106: every sounding art (64..70,72) has a raw art envelope and the operand set is 64..73; its
    `A1` operands *are* the art ids of its otherwise-unreferenced collection.

Consequences for the implementation plan (docs/65):

1. "Song collection present" is not "song collection used", and "art referenced by a region" is not
   "art the song plays". The census in §11 counts structure; the use-set rule above counts playback.
2. When importing, a direct-art voice is an **instrument with one region covering the keyboard and no
   region overrides** (art base envelope, art unity key, art pitch multiplier). It can be
   materialized in the internal model without inventing data.
3. When exporting, a song whose playback is mostly direct art can be re-expressed as one instrument
   per played art; nothing is lost because the art carries envelope, tuning and addresses.
4. The art id space is still the global one (§8.2): direct operands are remapped by the same
   `0x8001B400` function (dormant for FF8). `FE 14` operands select the 16-slot instrument set and
   `A1`/`FE 0A` operands are art ids (docs/63 §63.6/§63.11).

#### 9.6.1 Corpus use-set census (86 documents)

`[MEASURED]` The rule above was applied to every document by
`scratch/ff8/bank/use_set.py` (artifacts: `ff8_use_set.csv`, `use_set.json`,
`use_set_addendum.json`), using the instrument/drum structures in this document plus the
`A1`/`FE 0A`/`FE 14` operands decoded from the sequence streams:

| quantity | value |
|---|---|
| documents / distinct song payloads | 86 / 83 (see §11.1) |
| documents that name at least one direct art (`A1`; `FE 0A` has zero events) | **63 of 86** = **60 distinct payloads** |
| documents with **direct-only** arts (named directly, in no region/drum record) | **62 of 86** = **59 of the 83 distinct song payloads** (the four Celebration documents are one payload; §11.1) |
| direct-only art references (sum over documents) | **266** |
| sample bytes reachable **only** through direct arts | **2,187,408 B (2.09 MiB)** = 14.4% of referenced song-bank bytes |
| own-bank (song-collection) sample bytes actually referenced | **15,189,696 B** of 15,559,616 B structural = **97.6%** |
| own-bank bytes that no documented path reaches | 369,920 B (filler arts, zero-length placeholders, unreferenced samples) |
| documents with zero own-bank usage | 1 - 308 `Odeka ke Chocobo` (it plays coll-0 art 0x0D only) |
| songs that reach shared collection id 5's 12 samples | **43** (all 12 samples each; 52 carry the slot structurally) |
| songs that reach shared collection id 0 | **3** - 114 (art 0x18), 308 (art 0x0D), 315 (art 0x0B) |
| art-id references in the union (sum over documents) | 2007 |
| unique samples referenced (sum over documents, shared counted per song) | 1943 |
| of which own-bank samples | 1,424 of 1,464 structural (the rest are 12 shared per song x 43 + 3 coll-0) |

Two reconciliation notes for anyone comparing with `scratch/ff8/seq/ff8_articulation_usage.csv`:

* That CSV counts **59 of 83** direct-only songs and **236** direct-only art instances; this document
  counts **62 of 86 documents** (the same 59 distinct payloads plus their 3 duplicate documents) and
  **266** instances. The difference is the drum table: the census's `bank_art_ids` adds all 128
  *records* of a kit, but the on-disk table is only `highest_used_key + 1` records (§5.1), so its
  junk tail can "explain" a direct art by accident. This document uses the real table length.
* `A1` operands are identity art ids here (see above), so a direct art id may legitimately fall in the
  shared ranges (arts 11, 13, 24 in 114/308/315) or in the song collection's filler tail (e.g. id 90
  in 212a); the resolution is by art id through the global table (§8.2), not by bank slot.

Trace check of the three coll-0 users (60 s PSF-SPU-Player runs): **308 is confirmed** - its entire
voice population is coll-0 art 13 (1,976 active snapshots, no song-bank voice at all). For **315**
(operand 11) and **114** (operand 24) the `A1` event is present in the stream but no coll-0 voice was
observed in 60 s: every sounding voice is the song collection (315 arts 64..75, 114 arts 64..71), so
those program changes are on a track/branch not reached in the captured window. They are still part
of the conservative use-set (an importer must carry them; a player may never execute them).

Trace check of the three coll-0 users (60 s PSF-SPU-Player runs): **308 is confirmed** - its entire
voice population is coll-0 art 13 (1,976 active snapshots, no song-bank voice at all). For **315**
(operand 11) and **114** (operand 24) the `A1` event is present in the stream but no coll-0 voice was
observed in 60 s: every sounding voice is the song collection (315 arts 64..75, 114 arts 64..71), so
those program changes are on a track/branch not reached in the captured window. They are still part
of the conservative use-set (an importer must carry them; a player may never execute them).

The per-song table (columns: arts in the union from regions / drums / direct; the direct-only subset;
unique samples; own-bank bytes used against the structural size; bytes that only direct arts reach):

| # | song | region arts | drum arts | direct arts | direct-only | union | unique samples | own-bank bytes used / structural | direct-only bytes |
|---|---|---|---|---|---|---|---|---|---|
| 1 | 102 Balamb Garden | 31 | 0 | 2 | 2 | 33 | 33 | 253,408 / 259,840 | 28,096 |
| 2 | 103 Blue Fields | 20 | 0 | 0 | 0 | 20 | 19 | 129,856 / 129,856 | 0 |
| 3 | 104a Don't Be Afraid | 14 | 2 | 9 | 9 | 25 | 25 | 93,888 / 121,600 | 54,000 |
| 4 | 104b Don't Be Afraid (Extended Intro) | 16 | 2 | 10 | 10 | 28 | 28 | 128,064 / 128,064 | 62,400 |
| 5 | 105 The Winner | 12 | 5 | 10 | 10 | 27 | 27 | 125,568 / 125,568 | 79,952 |
| 6 | 106 Find Your Way | 12 | 0 | 10 | 10 | 22 | 22 | 127,360 / 127,360 | 127,360 |
| 7 | 107 SeeD | 6 | 2 | 3 | 3 | 11 | 11 | 217,376 / 238,848 | 47,744 |
| 8 | 108 The Landing | 22 | 4 | 7 | 7 | 33 | 33 | 128,704 / 128,704 | 54,096 |
| 9 | 109a Starting Up | 12 | 3 | 13 | 13 | 28 | 28 | 100,384 / 117,120 | 75,856 |
| 10 | 109b Starting Up (Looped) | 12 | 3 | 13 | 13 | 28 | 28 | 100,384 / 117,120 | 75,856 |
| 11 | 110 Force Your Way | 19 | 9 | 4 | 4 | 32 | 29 | 118,976 / 118,976 | 15,120 |
| 12 | 111 The Loser | 4 | 10 | 2 | 1 | 11 | 11 | 239,408 / 247,104 | 76,736 |
| 13 | 112 Never Look Back | 12 | 1 | 18 | 18 | 31 | 31 | 121,744 / 130,880 | 89,152 |
| 14 | 113 Dead End | 12 | 1 | 14 | 14 | 27 | 27 | 87,712 / 116,224 | 79,296 |
| 15 | 114 Breezy | 8 | 0 | 1 | 1 | 9 | 9 | 129,600 / 129,600 | 160 |
| 16 | 115 Shuffle or Boogie | 27 | 5 | 3 | 2 | 32 | 31 | 127,808 / 127,808 | 17,824 |
| 17 | 116 Waltz For the Moon | 35 | 1 | 3 | 3 | 39 | 38 | 217,120 / 248,256 | 25,600 |
| 18 | 117 Tell Me | 10 | 1 | 3 | 3 | 14 | 14 | 223,744 / 223,744 | 21,056 |
| 19 | 118 Fear | 13 | 4 | 1 | 1 | 18 | 17 | 260,864 / 260,864 | 6,048 |
| 20 | 119 The Man With the Machine Gun | 2 | 9 | 8 | 8 | 19 | 19 | 128,768 / 128,768 | 56,144 |
| 21 | 120 Julia | 9 | 0 | 0 | 0 | 9 | 9 | 254,976 / 254,976 | 0 |
| 22 | 121 Roses and Wine | 3 | 6 | 2 | 1 | 8 | 6 | 107,264 / 107,264 | 21,632 |
| 23 | 122 Junction | 7 | 6 | 0 | 0 | 9 | 7 | 109,312 / 109,312 | 0 |
| 24 | 123 Timber Owls | 22 | 7 | 0 | 0 | 29 | 28 | 234,800 / 244,544 | 0 |
| 25 | 201 My Mind | 20 | 2 | 0 | 0 | 20 | 20 | 260,928 / 260,928 | 0 |
| 26 | 202 The Mission | 15 | 10 | 4 | 4 | 29 | 26 | 130,752 / 130,752 | 12,880 |
| 27 | 203 Martial Law | 23 | 4 | 1 | 1 | 28 | 28 | 122,624 / 122,624 | 13,808 |
| 28 | 204 Cactus Jack (Galbadian Anthem) | 4 | 3 | 4 | 4 | 11 | 11 | 126,208 / 126,208 | 40,624 |
| 29 | 205 Only a Plank Between One and Perdition | 22 | 8 | 2 | 2 | 31 | 31 | 130,880 / 130,880 | 10,768 |
| 30 | 206 Succession of Witches | 15 | 7 | 7 | 7 | 29 | 28 | 131,072 / 131,072 | 28,368 |
| 31 | 207a Galbadia Garden | 30 | 4 | 1 | 1 | 34 | 34 | 256,896 / 261,568 | 11,776 |
| 32 | 207b Galbadia Garden (No Intro) | 30 | 4 | 1 | 1 | 34 | 34 | 256,896 / 261,568 | 11,776 |
| 33 | 208 Unrest | 21 | 0 | 0 | 0 | 21 | 21 | 98,560 / 98,560 | 0 |
| 34 | 209 Under Her Control | 11 | 4 | 1 | 1 | 16 | 16 | 131,072 / 131,072 | 9,776 |
| 35 | 210 The Stage is Set | 16 | 2 | 3 | 3 | 21 | 21 | 124,672 / 124,672 | 32,560 |
| 36 | 211 A Sacrifice | 19 | 2 | 5 | 5 | 26 | 26 | 130,048 / 130,048 | 43,312 |
| 37 | 212a Fithos Lusec Wecos Vinosec | 29 | 1 | 11 | 11 | 41 | 41 | 260,416 / 260,416 | 89,728 |
| 38 | 212b Fithos Lusec Wecos Vinosec (Variation) | 29 | 1 | 11 | 11 | 41 | 41 | 260,416 / 260,416 | 89,728 |
| 39 | 213 Intruders | 15 | 2 | 4 | 4 | 21 | 20 | 115,776 / 115,776 | 51,296 |
| 40 | 214 Premonition | 32 | 3 | 3 | 3 | 38 | 38 | 130,880 / 130,880 | 17,072 |
| 41 | 215 Wounded | 5 | 9 | 1 | 0 | 9 | 6 | 262,016 / 262,016 | 0 |
| 42 | 216 Fragments of Memories | 9 | 7 | 0 | 0 | 14 | 9 | 224,256 / 224,256 | 0 |
| 43 | 217 Jailed | 10 | 9 | 0 | 0 | 11 | 11 | 116,592 / 130,496 | 0 |
| 44 | 218 Rivals | 25 | 5 | 0 | 0 | 26 | 25 | 129,600 / 129,600 | 0 |
| 45 | 219 Ami | 22 | 5 | 1 | 1 | 28 | 22 | 223,552 / 223,552 | 26,480 |
| 46 | 301 The Spy | 17 | 6 | 1 | 1 | 24 | 23 | 122,304 / 122,304 | 5,616 |
| 47 | 302 Retaliation | 30 | 5 | 2 | 2 | 34 | 34 | 254,080 / 254,080 | 14,000 |
| 48 | 303 Movin' | 47 | 5 | 2 | 2 | 53 | 53 | 260,416 / 260,416 | 19,088 |
| 49 | 304 Blue Sky | 32 | 2 | 4 | 4 | 38 | 38 | 256,768 / 256,768 | 44,992 |
| 50 | 305 Drifting | 4 | 9 | 0 | 0 | 9 | 4 | 125,824 / 125,824 | 0 |
| 51 | 306 Heresy | 4 | 2 | 3 | 3 | 9 | 9 | 156,720 / 188,544 | 61,840 |
| 52 | 307 Fisherman's Horizon | 21 | 7 | 0 | 0 | 21 | 21 | 254,016 / 254,016 | 0 |
| 53 | 308 Odeka ke Chocobo | 0 | 0 | 1 | 1 | 1 | 1 | 0 / 41,344 | 48 |
| 54 | 309 Where I Belong | 12 | 10 | 0 | 0 | 14 | 12 | 214,784 / 214,784 | 0 |
| 55 | 310 The Oath | 18 | 5 | 0 | 0 | 22 | 19 | 118,272 / 118,272 | 0 |
| 56 | 311 Slide Show Part 1 | 8 | 3 | 0 | 0 | 10 | 9 | 206,848 / 206,848 | 0 |
| 57 | 312 Slide Show Part 2 | 9 | 4 | 0 | 0 | 12 | 11 | 161,728 / 161,728 | 0 |
| 58 | 313 Love Grows | 28 | 1 | 1 | 1 | 30 | 30 | 256,832 / 256,832 | 7,232 |
| 59 | 314 The Salt Flats | 8 | 3 | 3 | 3 | 14 | 13 | 120,064 / 128,256 | 25,584 |
| 60 | 315 Trust Me | 12 | 10 | 1 | 1 | 15 | 13 | 236,416 / 236,416 | 2,784 |
| 61 | 316 Silence and Motion | 28 | 6 | 4 | 4 | 38 | 38 | 128,064 / 128,064 | 53,344 |
| 62 | 317 Dance with the Balamb-Fish | 35 | 4 | 1 | 1 | 40 | 39 | 248,096 / 253,888 | 13,872 |
| 63 | 318a Tears of the Moon | 30 | 2 | 1 | 1 | 33 | 33 | 237,120 / 237,120 | 16,560 |
| 64 | 318b Tears of the Moon (Descent) | 30 | 2 | 1 | 1 | 33 | 33 | 237,120 / 237,120 | 16,560 |
| 65 | 319 Residents | 24 | 4 | 2 | 2 | 30 | 30 | 131,072 / 131,072 | 9,072 |
| 66 | 401 Mods de Chocobo | 8 | 6 | 0 | 0 | 14 | 14 | 239,296 / 239,296 | 0 |
| 67 | 402 Ride On | 25 | 5 | 4 | 4 | 34 | 34 | 173,696 / 185,152 | 35,040 |
| 68 | 403 Truth | 15 | 10 | 0 | 0 | 17 | 15 | 257,600 / 257,600 | 0 |
| 69 | 404 Lunatic Pandora | 10 | 4 | 3 | 3 | 17 | 14 | 125,824 / 125,824 | 30,368 |
| 70 | 405 Compression of Time | 7 | 5 | 2 | 2 | 14 | 9 | 128,192 / 128,192 | 66,832 |
| 71 | 406 The Castle | 19 | 5 | 1 | 1 | 24 | 24 | 112,256 / 112,256 | 5,152 |
| 72 | 407 The Legendary Beast | 25 | 7 | 3 | 3 | 34 | 34 | 129,024 / 129,024 | 23,488 |
| 73 | 408 Maybe I'm a Lion | 7 | 12 | 5 | 4 | 23 | 23 | 128,672 / 130,944 | 21,136 |
| 74 | 409 The Extreme | 22 | 5 | 7 | 7 | 34 | 34 | 130,816 / 130,816 | 54,016 |
| 75 | 410 The Successor | 11 | 5 | 0 | 0 | 16 | 11 | 256,384 / 256,384 | 0 |
| 76 | 412 Overture | 43 | 4 | 1 | 1 | 47 | 47 | 246,768 / 260,864 | 10,272 |
| 77 | 901 The Landing (Demo) | 12 | 0 | 18 | 18 | 30 | 30 | 107,776 / 107,776 | 107,776 |
| 78 | 902 Celebration (Irish Jig) | 24 | 1 | 1 | 1 | 26 | 26 | 243,888 / 257,984 | 9,664 |
| 79 | 903 Celebration (Rinoa's Theme) | 24 | 1 | 1 | 1 | 26 | 26 | 243,888 / 257,984 | 9,664 |
| 80 | 904 Bass Chant | 0 | 8 | 0 | 0 | 8 | 8 | 229,504 / 229,504 | 0 |
| 81 | 905 Male Chant | 0 | 8 | 0 | 0 | 8 | 8 | 229,504 / 229,504 | 0 |
| 82 | 906 Alto Chant | 0 | 8 | 0 | 0 | 8 | 8 | 192,576 / 192,576 | 0 |
| 83 | 907 Female Chant | 0 | 8 | 0 | 0 | 8 | 8 | 192,576 / 192,576 | 0 |
| 84 | 908 Choir Chant | 0 | 16 | 0 | 0 | 16 | 16 | 215,936 / 215,936 | 0 |
| 85 | FF8 917a Celebration Jig | 24 | 1 | 1 | 1 | 26 | 26 | 243,888 / 257,984 | 9,664 |
| 86 | FF8 917b Celebration Jig | 24 | 1 | 1 | 1 | 26 | 26 | 243,888 / 257,984 | 9,664 |



---

## 10. VGMTrans as a reference: what it gets right and wrong for FF8

`[FROM-REFERENCE]` (read-only, zlib licence; `AkaoInstr.cpp`, `AkaoSeq.cpp`, `AkaoScanner.cpp`).

Right for FF8: the sequence track-pointer table at +0x40 with a self-relative base for `VERSION_3_x`;
the 16-slot instrument pointer table with the `i == 0` and `0xFFFF` special cases; the 8-byte region
records and the first/last key fixup; the `VERSION_3_1` art record size 0x10 and field order; the art
table at `collection+0x40` and the sample section after it; the negative-raw pitch-multiplier branch
`u16/65536`; the practice of descending into the collection from the sequence's instrument/drum
offsets.

Incorrect or unsafe for FF8:

1. **`AkaoSampColl::isPossibleAkaoSampColl`** tests `readWord(offset+0x40)` (the first art's sample
   offset, normally 0) against `readWord(offset+0x10)` (the SPU destination). It only survives because
   FF8 art 0's sample offset is 0.
2. **`AkaoSampColl::guessVersion`** probes `offset + 0x10*i` for the unity-key high byte when the
   first word is zero, instead of `offset + 0x40 + 0x10*i`. With no album tag (FF8's tag is
   `game=Final Fantasy 8`; `determineVersionFromTag` looks at `album`) VGMTrans can mis-guess
   `VERSION_3_0` (0x40-byte arts) or `VERSION_3_2` and mis-parse every collection.
3. **`AkaoDrumKit::loadInstr`** reads the ADSR fields from `offset()+2..5` instead of
   `rgn_offset+2..5`, so every drum region inherits the first record's rates. It also reads a fixed
   128 records with only a zero/`0xFFFFFFFF` skip, which for FF8 runs past the real table into the
   collection header.
4. **Pitch conversion** turns the raw multiplier into cents and subtracts the coarse part from
   `unityKey`; the fine part is discarded, and the model cannot reproduce the driver's frequency
   exactly.
5. It does not implement the collection layering (`start_art_id` override) for FF8's three resident
   collections; it treats one sequence as pointing at one collection (FF7's model). FF8 needs
   id 0 + id 5 + song coll resolved in load order.

---

## 11. Census

### 11.1 Document counts

| quantity | count |
|---|---|
| `.psf` documents (excluding `ff8.psflib`) | **86** |
| distinct full-image payloads | **84** (902 ≡ `917a`, 903 ≡ `917b` as whole images) |
| **distinct song payloads (sequence + collection)** | **83** |
| duplicate song payload | the four merged Celebration documents (902, 903, 917a, 917b): identical overlay (from file `0xF0800`), differing only 3 bytes in the shared base image (§2.3) |
| `.minipsf` documents | 82 - all reproduce an existing `.psf` payload exactly |

`[MEASURED]` via `minipsf_map.py` and the overlay-hash check in `use_set.py`. This is the wording used
by docs/63 and docs/65: **86 files, 84 distinct images, 83 distinct song payloads**. The brief's
"96 songs" over-counts; so does "84 distinct songs" if it is read as distinct songs - that figure is
the number of distinct *images*. The full per-file tables are `scratch/ff8/bank/census.csv`,
`census.json`, `bank.json`; the markdown census below is generated by `bank_stats.py` into
`scratch/ff8/bank/song_table.md`.

### 11.2 Corpus totals

| quantity | value |
|---|---|
| song collections | 86, one per document |
| articulations (art records) | 4,096 (= 44 x 32 + 42 x 64) |
| unique samples | 1,464 |
| sample bytes (per document sum) | 15,559,616 (14.84 MiB) |
| unique sample bytes | 13,487,360 (12.86 MiB) |
| song-bank sample bytes actually referenced by playback | 15,189,696 (97.6% of the 15,559,616 structural bytes; §9.6.1) |
| bytes reachable only through direct-articulation operands | 2,187,408 (2.09 MiB; 14.4% of the referenced song-bank bytes) |
| sample length | min 0 (zero-length placeholder in 213), max 111,824 B, mean 10,628 B (~0.24 s) |
| instrument sets | 80 of 86 (6 songs have none) |
| instrument slots used | 1..11 (none uses all 16) |
| instrument region records | 1,631 total, 4..47 per song |
| drum kits | 78 of 86; used keys 1..16 per kit (mean 5.4); 36..91 key range |
| sequences | 86; 1..98 id, 1..32 tracks, block 0x248..0x39C0 |
| ARAM peak | sample end 0x6AF80 = 83.5% of 512 KiB |

### 11.3 Per-song census

Columns: seq id, reverb, sample-set id, tracks, instrument slots used, instrument regions, drum key
range, collection id, start art, nArts, unique samples, sample-section bytes, SPU range,
`desc[4]` residual. Generated from `bank.json`.

| # | song | seq id | rev | set id | trk | instr | rgn | drum keys | coll | start | nArts | uniq | samp bytes | SPU range | resid |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 102 Balamb Garden | 27 | 4 | 29 | 26 | 7 | 31 | - | 29 | 64 | 64 | 22 | 259840 | 0x2B000-0x6A700 | +0 |
| 2 | 103 Blue Fields | 42 | 4 | 47 | 15 | 9 | 28 | - | 47 | 64 | 32 | 19 | 129856 | 0x2B000-0x4AB40 | -16 |
| 3 | 104a Don't Be Afraid | 6 | 4 | 15 | 17 | 2 | 14 | 55-72 | 15 | 64 | 32 | 17 | 121600 | 0x2B000-0x48B00 | -48 |
| 4 | 104b Don't Be Afraid (Extended Intro) | 13 | 4 | 19 | 17 | 2 | 16 | 55-79 | 19 | 64 | 32 | 16 | 128064 | 0x2B000-0x4A440 | -48 |
| 5 | 105 The Winner | 2 | 4 | 12 | 24 | 1 | 12 | 36-72 | 12 | 64 | 32 | 15 | 125568 | 0x2B000-0x49A80 | +0 |
| 6 | 106 Find Your Way | 22 | 4 | 21 | 21 | 1 | 12 | - | 21 | 64 | 32 | 10 | 127360 | 0x2B000-0x4A180 | -48 |
| 7 | 107 SeeD | 25 | 4 | 25 | 11 | 3 | 18 | 36-55 | 25 | 64 | 64 | 12 | 238848 | 0x2B000-0x65500 | +0 |
| 8 | 108 The Landing | 18 | 4 | 60 | 30 | 7 | 31 | 36-57 | 60 | 64 | 32 | 21 | 128704 | 0x2B000-0x4A6C0 | +0 |
| 9 | 109a Starting Up | 9 | 4 | 16 | 22 | 1 | 12 | 42-49 | 16 | 64 | 32 | 19 | 117120 | 0x2B000-0x47980 | -48 |
| 10 | 109b Starting Up (Looped) | 54 | 4 | 16 | 22 | 1 | 12 | 42-49 | 16 | 64 | 32 | 19 | 117120 | 0x2B000-0x47980 | -48 |
| 11 | 110 Force Your Way | 14 | 4 | 39 | 27 | 4 | 21 | 36-51 | 39 | 64 | 64 | 17 | 118976 | 0x2B000-0x480C0 | +0 |
| 12 | 111 The Loser | 1 | 4 | 10 | 8 | 2 | 8 | 36-81 | 10 | 64 | 64 | 13 | 247104 | 0x2B000-0x67540 | -48 |
| 13 | 112 Never Look Back | 5 | 4 | 11 | 22 | 1 | 12 | 49-49 | 11 | 64 | 32 | 20 | 130880 | 0x2B000-0x4AF40 | -48 |
| 14 | 113 Dead End | 8 | 4 | 14 | 22 | 1 | 12 | 55-55 | 14 | 64 | 32 | 18 | 116224 | 0x2B000-0x47600 | -48 |
| 15 | 114 Breezy | 43 | 4 | 43 | 7 | 2 | 8 | - | 43 | 64 | 32 | 8 | 129600 | 0x2B000-0x4AA40 | -32 |
| 16 | 115 Shuffle or Boogie | 71 | 4 | 76 | 15 | 5 | 27 | 36-59 | 76 | 64 | 32 | 19 | 127808 | 0x2B000-0x4A340 | -48 |
| 17 | 116 Waltz For the Moon | 20 | 4 | 24 | 23 | 9 | 38 | 59-59 | 24 | 64 | 64 | 27 | 248256 | 0x2B000-0x679C0 | +0 |
| 18 | 117 Tell Me | 26 | 4 | 28 | 13 | 4 | 22 | 81-81 | 28 | 64 | 64 | 14 | 223744 | 0x2B000-0x61A00 | -48 |
| 19 | 118 Fear | 28 | 4 | 30 | 19 | 5 | 25 | 42-81 | 30 | 64 | 64 | 17 | 260864 | 0x2B000-0x6AB00 | -48 |
| 20 | 119 The Man With the Machine Gun | 63 | 4 | 68 | 24 | 2 | 5 | 36-80 | 68 | 64 | 32 | 19 | 128768 | 0x2B000-0x4A700 | -48 |
| 21 | 120 Julia | 23 | 4 | 22 | 14 | 2 | 21 | - | 22 | 64 | 64 | 9 | 254976 | 0x2B000-0x69400 | -32 |
| 22 | 121 Roses and Wine | 62 | 4 | 67 | 4 | 1 | 4 | 36-72 | 67 | 64 | 32 | 6 | 107264 | 0x2B000-0x45300 | -32 |
| 23 | 122 Junction | 61 | 4 | 66 | 6 | 1 | 7 | 36-72 | 66 | 64 | 32 | 7 | 109312 | 0x2B000-0x45B00 | -16 |
| 24 | 123 Timber Owls | 47 | 4 | 51 | 11 | 5 | 23 | 68-81 | 51 | 64 | 64 | 29 | 244544 | 0x2B000-0x66B40 | -16 |
| 25 | 201 My Mind | 52 | 4 | 56 | 14 | 5 | 20 | 38-57 | 56 | 64 | 64 | 20 | 260928 | 0x2B000-0x6AB40 | -48 |
| 26 | 202 The Mission | 36 | 4 | 41 | 24 | 2 | 15 | 36-81 | 41 | 64 | 32 | 14 | 130752 | 0x2B000-0x4AEC0 | +0 |
| 27 | 203 Martial Law | 58 | 4 | 63 | 32 | 5 | 23 | 36-69 | 63 | 64 | 32 | 16 | 122624 | 0x2B000-0x48F00 | -48 |
| 28 | 204 Cactus Jack (Galbadian Anthem) | 30 | 4 | 40 | 13 | 2 | 16 | 36-57 | 40 | 64 | 32 | 11 | 126208 | 0x2B000-0x49D00 | -48 |
| 29 | 205 Only a Plank Between One and Perdition | 60 | 4 | 65 | 14 | 3 | 22 | 36-72 | 65 | 64 | 32 | 19 | 130880 | 0x2B000-0x4AF40 | -16 |
| 30 | 206 Succession of Witches | 37 | 4 | 42 | 25 | 4 | 22 | 60-81 | 42 | 64 | 32 | 16 | 131072 | 0x2B000-0x4B000 | +0 |
| 31 | 207a Galbadia Garden | 57 | 4 | 62 | 24 | 5 | 31 | 45-69 | 62 | 64 | 64 | 23 | 261568 | 0x2B000-0x6ADC0 | +0 |
| 32 | 207b Galbadia Garden (No Intro) | 76 | 4 | 62 | 24 | 5 | 31 | 45-69 | 62 | 64 | 64 | 23 | 261568 | 0x2B000-0x6ADC0 | +0 |
| 33 | 208 Unrest | 16 | 4 | 38 | 18 | 3 | 21 | - | 38 | 64 | 32 | 9 | 98560 | 0x2B000-0x43100 | -16 |
| 34 | 209 Under Her Control | 59 | 4 | 64 | 15 | 4 | 11 | 36-69 | 64 | 64 | 32 | 16 | 131072 | 0x2B000-0x4B000 | -32 |
| 35 | 210 The Stage is Set | 17 | 4 | 37 | 18 | 4 | 18 | 38-57 | 37 | 64 | 32 | 9 | 124672 | 0x2B000-0x49700 | -16 |
| 36 | 211 A Sacrifice | 64 | 4 | 69 | 21 | 4 | 19 | 73-83 | 69 | 64 | 32 | 14 | 130048 | 0x2B000-0x4AC00 | +0 |
| 37 | 212a Fithos Lusec Wecos Vinosec | 24 | 4 | 23 | 23 | 4 | 29 | 60-60 | 23 | 64 | 64 | 29 | 260416 | 0x2B000-0x6A940 | -48 |
| 38 | 212b Fithos Lusec Wecos Vinosec (Variation) | 15 | 4 | 23 | 23 | 4 | 29 | 60-60 | 23 | 64 | 64 | 29 | 260416 | 0x2B000-0x6A940 | -48 |
| 39 | 213 Intruders | 10 | 4 | 17 | 16 | 2 | 15 | 80-81 | 17 | 64 | 32 | 9* | 115776 | 0x2B000-0x47440 | +0 |
| 40 | 214 Premonition | 74 | 4 | 79 | 26 | 8 | 32 | 38-59 | 79 | 64 | 32 | 26 | 130880 | 0x2B000-0x4AF40 | -48 |
| 41 | 215 Wounded | 67 | 4 | 72 | 17 | 1 | 5 | 36-80 | 72 | 64 | 64 | 6 | 262016 | 0x2B000-0x6AF80 | +0 |
| 42 | 216 Fragments of Memories | 48 | 4 | 52 | 5 | 1 | 9 | 68-81 | 52 | 64 | 64 | 9 | 224256 | 0x2B000-0x61C00 | -48 |
| 43 | 217 Jailed | 68 | 4 | 73 | 13 | 4 | 11 | 36-80 | 73 | 64 | 32 | 12 | 130496 | 0x2B000-0x4ADC0 | -16 |
| 44 | 218 Rivals | 72 | 4 | 77 | 9 | 6 | 25 | 36-59 | 77 | 64 | 32 | 13 | 129600 | 0x2B000-0x4AA40 | -48 |
| 45 | 219 Ami | 21 | 4 | 20 | 18 | 2 | 22 | 36-54 | 20 | 64 | 64 | 10 | 223552 | 0x2B000-0x61940 | -48 |
| 46 | 301 The Spy | 81 | 4 | 85 | 14 | 3 | 17 | 42-83 | 85 | 64 | 32 | 11 | 122304 | 0x2B000-0x48DC0 | -32 |
| 47 | 302 Retaliation | 69 | 4 | 74 | 24 | 6 | 30 | 36-59 | 74 | 64 | 64 | 22 | 254080 | 0x2B000-0x69080 | -32 |
| 48 | 303 Movin' | 79 | 4 | 83 | 31 | 9 | 47 | 36-75 | 83 | 64 | 64 | 41 | 260416 | 0x2B000-0x6A940 | -16 |
| 49 | 304 Blue Sky | 73 | 4 | 78 | 24 | 7 | 32 | 57-81 | 78 | 64 | 64 | 26 | 256768 | 0x2B000-0x69B00 | -16 |
| 50 | 305 Drifting | 66 | 4 | 71 | 3 | 1 | 4 | 36-80 | 71 | 64 | 32 | 4 | 125824 | 0x2B000-0x49B80 | -48 |
| 51 | 306 Heresy | 50 | 4 | 55 | 8 | 2 | 8 | 38-57 | 55 | 64 | 64 | 11 | 188544 | 0x2B000-0x59080 | -32 |
| 52 | 307 Fisherman's Horizon | 49 | 4 | 53 | 17 | 5 | 21 | 68-81 | 53 | 64 | 64 | 21 | 254016 | 0x2B000-0x69040 | -48 |
| 53 | 308 Odeka ke Chocobo | 65 | 4 | 0 | 4 | - | - | - | 70 | 64 | 32 | 4 | 41344 | 0x2B000-0x35180 | -48 |
| 54 | 309 Where I Belong | 53 | 4 | 57 | 16 | 3 | 24 | 36-81 | 57 | 64 | 64 | 12 | 214784 | 0x2B000-0x5F700 | -48 |
| 55 | 310 The Oath | 70 | 4 | 75 | 9 | 4 | 18 | 36-59 | 75 | 64 | 32 | 7 | 118272 | 0x2B000-0x47E00 | +0 |
| 56 | 311 Slide Show Part 1 | 92 | 4 | 182 | 7 | 1 | 8 | 36-57 | 182 | 64 | 64 | 9 | 206848 | 0x2B000-0x5D800 | +0 |
| 57 | 312 Slide Show Part 2 | 93 | 4 | 183 | 4 | 1 | 9 | 36-57 | 183 | 64 | 64 | 11 | 161728 | 0x2B000-0x527C0 | -32 |
| 58 | 313 Love Grows | 19 | 4 | 35 | 26 | 8 | 40 | 81-81 | 35 | 64 | 64 | 30 | 256832 | 0x2B000-0x69B40 | -32 |
| 59 | 314 The Salt Flats | 83 | 4 | 95 | 16 | 5 | 10 | 60-83 | 95 | 64 | 32 | 15 | 128256 | 0x2B000-0x4A500 | -32 |
| 60 | 315 Trust Me | 56 | 4 | 59 | 8 | 5 | 16 | 36-81 | 59 | 64 | 64 | 12 | 236416 | 0x2B000-0x64B80 | -16 |
| 61 | 316 Silence and Motion | 86 | 4 | 88 | 22 | 8 | 30 | 53-83 | 88 | 64 | 32 | 26 | 128064 | 0x2B000-0x4A440 | +0 |
| 62 | 317 Dance with the Balamb-Fish | 29 | 4 | 31 | 28 | 8 | 36 | 38-81 | 31 | 64 | 64 | 28 | 253888 | 0x2B000-0x68FC0 | -32 |
| 63 | 318a Tears of the Moon | 87 | 4 | 27 | 18 | 7 | 30 | 59-81 | 27 | 64 | 32 | 21 | 237120 | 0x2B000-0x64E40 | -32 |
| 64 | 318b Tears of the Moon (Descent) | 89 | 4 | 27 | 18 | 7 | 30 | 59-81 | 27 | 64 | 32 | 21 | 237120 | 0x2B000-0x64E40 | -32 |
| 65 | 319 Residents | 84 | 4 | 96 | 15 | 5 | 24 | 42-82 | 96 | 64 | 32 | 18 | 131072 | 0x2B000-0x4B000 | -32 |
| 66 | 401 Mods de Chocobo | 82 | 4 | 86 | 10 | 5 | 21 | 36-91 | 86 | 64 | 64 | 14 | 239296 | 0x2B000-0x656C0 | -32 |
| 67 | 402 Ride On | 90 | 4 | 180 | 27 | 6 | 25 | 36-81 | 180 | 64 | 64 | 23 | 185152 | 0x2B000-0x58340 | -48 |
| 68 | 403 Truth | 55 | 4 | 58 | 9 | 5 | 15 | 36-81 | 58 | 64 | 64 | 15 | 257600 | 0x2B000-0x69E40 | +0 |
| 69 | 404 Lunatic Pandora | 85 | 4 | 97 | 20 | 3 | 10 | 38-82 | 97 | 64 | 32 | 14 | 125824 | 0x2B000-0x49B80 | -32 |
| 70 | 405 Compression of Time | 98 | 4 | 186 | 7 | 3 | 7 | 36-54 | 186 | 64 | 32 | 9 | 128192 | 0x2B000-0x4A4C0 | +0 |
| 71 | 406 The Castle | 78 | 4 | 82 | 28 | 8 | 36 | 41-78 | 82 | 64 | 32 | 24 | 112256 | 0x2B000-0x46680 | +0 |
| 72 | 407 The Legendary Beast | 91 | 4 | 181 | 32 | 7 | 25 | 36-75 | 181 | 64 | 32 | 22 | 129024 | 0x2B000-0x4A800 | -32 |
| 73 | 408 Maybe I'm a Lion | 77 | 4 | 81 | 24 | 4 | 21 | 36-66 | 81 | 64 | 32 | 24 | 130944 | 0x2B000-0x4AF80 | -16 |
| 74 | 409 The Extreme | 94 | 4 | 184 | 28 | 5 | 22 | 36-54 | 184 | 64 | 32 | 22 | 130816 | 0x2B000-0x4AF00 | -48 |
| 75 | 410 The Successor | 97 | 4 | 185 | 10 | 1 | 11 | 36-54 | 185 | 64 | 64 | 11 | 256384 | 0x2B000-0x69980 | -32 |
| 76 | 412 Overture | 80 | 4 | 84 | 27 | 11 | 47 | 38-83 | 84 | 64 | 64 | 36 | 260864 | 0x2B000-0x6AB00 | -32 |
| 77 | 901 The Landing (Demo) | 3 | 4 | 13 | 24 | 1 | 12 | - | 13 | 64 | 32 | 18 | 107776 | 0x2B000-0x45500 | -48 |
| 78 | 902 Celebration (Irish Jig) | 44 | 4 | 48 | 23 | 7 | 25 | 56-57 | 48 | 64 | 64 | 27 | 257984 | 0x2B000-0x69FC0 | -32 |
| 79 | 903 Celebration (Rinoa's Theme) | 44 | 4 | 48 | 23 | 7 | 25 | 56-57 | 48 | 64 | 64 | 27 | 257984 | 0x2B000-0x69FC0 | -32 |
| 80 | 904 Bass Chant | 31 | 4 | 32 | 2 | - | - | 36-74 | 32 | 64 | 64 | 8 | 229504 | 0x2B000-0x63080 | -16 |
| 81 | 905 Male Chant | 32 | 4 | 32 | 1 | - | - | 36-74 | 32 | 64 | 64 | 8 | 229504 | 0x2B000-0x63080 | -16 |
| 82 | 906 Alto Chant | 33 | 4 | 33 | 1 | - | - | 36-74 | 33 | 64 | 64 | 8 | 192576 | 0x2B000-0x5A040 | -16 |
| 83 | 907 Female Chant | 34 | 4 | 33 | 1 | - | - | 36-74 | 33 | 64 | 64 | 8 | 192576 | 0x2B000-0x5A040 | -16 |
| 84 | 908 Choir Chant | 35 | 4 | 34 | 1 | - | - | 36-62 | 34 | 64 | 64 | 16 | 215936 | 0x2B000-0x5FB80 | -48 |
| 85 | FF8 917a Celebration Jig | 44 | 4 | 48 | 23 | 7 | 25 | 56-57 | 48 | 64 | 64 | 27 | 257984 | 0x2B000-0x69FC0 | -32 |
| 86 | FF8 917b Celebration Jig | 44 | 4 | 48 | 23 | 7 | 25 | 56-57 | 48 | 64 | 64 | 27 | 257984 | 0x2B000-0x69FC0 | -32 |

`*` 213's ninth unique sample start equals the section end (zero-length placeholder, §11.4).

### 11.4 Anomalies

| # | Finding | Status |
|---|---|---|
| A1 | **213 Intruders** has 8 END blocks but 9 "unique sample starts". Its ninth start is exactly `sample_size` (`0x1C440`), i.e. a zero-length placeholder articulation; the cut is 8 real samples each with an END block and the catalogue counts the placeholder as a start. No padding, no malformed data. | resolved `[MEASURED]` |
| A2 | **308 Odeka ke Chocobo** has **no instrument set and no drum set** (`instr_rel = drum_rel = 0`), 4 tracks, and a sequence block of only 0x248 bytes; its collection id is 70 but the sequence's sample-set id is 0. It is the only document whose `coll id != seq + 0x14`. The 4-track sequence begins at +0x40 and runs into the collection. How its notes resolve to samples is **not** explained by the instrument/drum structures - likely a sequence-side "individual arts"/special-mode path (VGMTrans has `bUsesIndividualArts`). | open §12/Q4 |
| A3 | **Four pairs of duplicate content**: 109a/b, 207a/b, 212a/b, 318a/b share a sample-section SHA-1 (they differ in sequence only); 904/905 and 906/907 likewise; the six Celebration documents are two payloads. | resolved `[MEASURED]` |
| A4 | **Six songs with no instrument set**: 308, 904, 905, 906, 907, 908. The five chant songs have one or two tracks and play their song-collection arts 64..79 through the **drum kit** (e.g. 908's kit references arts 64..79). So a drum-only song is possible, and the drum kit is its only instrument definition. | resolved `[MEASURED]` |
| A5 | **Four sequence-header +0x24 flags words are nonzero** (104a 0x2000, 113 0x2000, 108 0x08000000, 205 0x80); no correlation with bank shape found. | open §12/Q1 |
| A6 | **Three malformed melodic regions** with `keyLow > keyHigh` (203, 307, 312). | resolved (tolerate) |
| A7 | **Articulation ids 0..31** (shared collection id 0) are never referenced by an instrument region or drum record in any of the 86 documents, but they **are** reachable through direct `A1`/`FE 0A` operands: 114 (art 0x18), 308 (art 0x0D - its entire playback), 315 (art 0x0B). Ids 105..127 are never referenced by instrument regions, but direct operands can select filler arts by number. | updated `[MEASURED]`, §8.2/§9.6, Q2 |
| A8 | **No song exceeds 16 instruments** (max 11 used slots); **no song has more than 41 unique samples** (max 41, 303 Movin'); nothing needs a >128-entry art table. | resolved `[MEASURED]` |
| A9 | **The four self-contained documents extend the base EXE's text_size by 0x40000** (`0x190800` -> `0x1D0800`). The song objects are at VMA 0x80100000 as usual, so this extra region is not needed to read the bank. | noted `[MEASURED]`, cause open §12/Q7 |
| A10 | **`desc[4]` residual** is entirely trailing zero blocks (19/15/23/29 split). | resolved `[MEASURED]` |
| A11 | **Direct articulation playback**: art 80 of song 102 sounds although no instrument region references it, with its raw art envelope; 106's whole collection is played this way (all sounding arts match the program-change operands 64..73). Mechanism: the `A1` program-change operand is an articulation id - see §9.6. | resolved `[MEASURED]` |

---

## 12. Open questions

| # | Question | What is known | What would settle it |
|---|---|---|---|
| Q1 | Meaning of the sequence-header +0x24 flags word (nonzero in 4 songs: 0x80, 0x2000, 0x08000000). | Values measured; not correlated with bank shape. It is read only by the art-id remap 0x8001B400 (bit 0x400), which never occurs in the set - so for FF8 it is a **dormant format feature**, not an active playback rule. | Which `VERSION_3_1` game/firmware sets 0x400, and what the other bits mean. |
| Q2 | What else uses shared collection id 0 (18 samples, 28.5 KiB, loaded for every song)? | Art ids 0..31 are never referenced by instrument regions/drums, but they **are** music-reachable through direct `A1`/`FE 0A` operands in 3 documents: 114 (art 0x18, 160 B), 308 (art 0x0D, 48 B - the whole song), 315 (art 0x0B, 2,784 B). The boot code loads it unconditionally before coll5 and the song collection; it is probably also the default/SFX bank. | The driver's SFX path, or disassembly of the code that reads the global art table for ids < 0x20 outside the sequence player. |
| Q3 | ADSR2 sustain-rate provenance. | **Resolved** `[MEASURED]`: it is a sequence ADSR command override, not a load transform. Song 102's tracks execute `0xB1 AdsrSustainRate` operand 63 (17 tracks) and `0xAD AdsrAttackRate` operand 32 (5 tracks), which are exactly the observed `0x3F` sustain field and `0x20` attack bits; the composition itself (region bytes as stored) reproduces all other observed envelopes exactly in 104a and 106 (§9.3). | - |
| Q4 | 308 Odeka ke Chocobo: where are its instrument definitions? | No instrument set, no drum set, 4 tracks, 0x248-byte sequence, own collection with 4 unique samples. | Decode the sequence's program-change/individual-arts events (sequence track) and check the driver's fallback instrument set. |
| Q5 | Drum-table length rule. | **Resolved** `[FROM-DRIVER-CODE]`: the drum path indexes `player->drum_set_ptr + (note<<3)` and never reads 128 records, so the file only needs records up to the highest used note; the 4-byte pad before the collection is alignment. Matches the measured `n_records == highest_used_key + 1` and the 78/78 zero-pad observation. | - |
| Q6 | Art-id remap at 0x8001B400. | **Resolved for FF8**: the function is `(flags & 0x400) && 0x40 <= art < 0x80 ? art+0x20 : art`; no FF8 sequence carries 0x400, so it is inert. Which `VERSION_3_1` game activates it remains open. | Other VERSION_3_1 fixtures (Chocobo Dungeon 2 / SaGa Frontier 2). |
| Q7 | Why the four self-contained documents carry an extra 0x40000 text bytes. | The bank objects are readable without it. | Compare their full image against the base psflib byte ranges (the extra region may be the original game EXE's tail, or a different overlay layout for the demo). |
| Q8 | Reverb type is 4 for every FF8 song; is +0x08 really the reverb type or a preset id? | Constant in 86/86; the project's FF7 trace work shows reverb register writes that could identify the preset. | Trace the reverb registers on two FF8 songs; the constant value makes a per-song test impossible within FF8. |
| Q9 | Does the driver really interpret `loop == sample` as "one-shot"? | Drum samples with `loop == samp` end with END|MUTE (0x01); melodic samples end with END|REPEAT (0x03). | Driver voice-setup code: how it decides to set LSA / whether it uses the END|MUTE path. |
| Q10 | Collection id 0's 18 samples: what are they? | Decoded them (`shared_id0_art000..` WAVs); short, several one-shot-like. | Listen/compare against known FF8 SFX; or locate the game's SFX bank descriptors. |
| Q11 | How does a voice start an articulation **without** an instrument region? | **Resolved** `[MEASURED]`/`[FROM-DRIVER-CODE]`: the `A1`/`FE 0A` program-change operand can be an articulation id, which indexes the art table directly and seeds the voice without an instrument region. Confirmed on 102 (art 80), 104a (9 direct arts, raw envelopes), 106 (all playback; operands 64..73 vs sounding arts 64..70,72). See §9.6. | - |

---

## 13. Reference: parse pseudocode

```python
# PSF -> payload -> PS-X EXE
payload = zlib.decompress(psf[16:16+compressed_size])
text_vma  = u32(payload, 0x18)
text_size = u32(payload, 0x1C)
file_off  = lambda vma: vma - text_vma + 0x800

# overlay
overlay = 0x800                                  # file offset; VMA 0x80100000
desc = [u32(payload, overlay + 4*i) for i in range(5)]   # {2, 0x14, seqSize, collOff, collSize}
seq  = overlay + desc[1]
coll = overlay + desc[3]

# sequence
n_tracks   = popcount(u32(payload, seq + 0x20))
instr_set  = seq + 0x30 + u32(payload, seq + 0x30)
drum_set   = seq + 0x34 + u32(payload, seq + 0x34) if u32(payload, seq + 0x34) else None
track_i    = (seq + 0x40 + 2*i) + u16(payload, seq + 0x40 + 2*i)

# instrument set: 16 slots
for i in range(16):
    p = u16(payload, instr_set + 2*i)
    if p == 0xFFFF: continue
    o = instr_set + 0x20 + p
    while payload[o:o+8] != b"\0"*8:
        art, keylo, keyhi, ar, sr, sm, rr, vol = payload[o:o+8]; o += 8

# drum kit: records until coll - 4
o = drum_set
while o < coll - 4:
    art, rel_unity, ar, sr, sm, rr, atten, panrev = payload[o:o+8]
    key = (o - drum_set)//8
    o += 8

# collection
assert payload[coll:coll+4] == b"AKAO"
id_, spu_dest, sample_size, start_art, n_arts = (
    u32(payload, coll+4), u32(payload, coll+0x10), u32(payload, coll+0x14),
    u32(payload, coll+0x18), u32(payload, coll+0x1C))
arts_fo    = coll + 0x40
samples_fo = coll + 0x40 + 0x10*n_arts
for i in range(n_arts):
    a = arts_fo + 0x10*i
    artid    = start_art + i
    samp_off = u32(payload, a + 0x00)          # + spu_dest = SPU byte address
    loop_off = u32(payload, a + 0x04)          # + spu_dest = SPU loop address
    pitch    = s16(payload, a + 0x08)          # mult = 1+raw/32768 if raw>=0 else u16(raw)/65536
    unity    = u16(payload, a + 0x0A)
    adsr1    = u16(payload, a + 0x0C)
    adsr2    = u16(payload, a + 0x0E)
# sample data: samples_fo .. samples_fo + sample_size  (PSX ADPCM, 16-byte blocks)
# collection total size: 0x40 + 0x10*n_arts + sample_size   (desc[4] trims trailing zero blocks)
```

## 14. Related documents

- `02-formats-psf-akao.md` §2.12 - AKAO version enumeration (`VERSION_3_1` = FF8).
- `10-akao-driver.md` §10.1 - FF7 `VERSION_1_0` driver/container; `§10.11-10.13` shared bank.
- `12-instrument-sample-model.md` - the internal Sample/Instrument/DrumKit model and the FF7
  articulation/collection experience this document extends.
- `21-akao-overlay-voice-research.md` - FF7 overlay/voice research and the coordinate-frame pitfall
  that also bit this brief.
- `docs/61` (Lead master reference) - container, boot, sequence language/executor, track state,
  ADSR composition, effects. The voice-setup transcription in §9.3 and the track-field addresses
  agree with docs/61 §61.6.
- `docs/64` (driver-code map, driver track, in progress) - the annotated disassembly behind the
  `[FROM-DRIVER-CODE]` claims; this document deliberately leaves the opcode/tick semantics it does
  not need to it.
- `core/include/akseq/play/akao_bank.h`, `core/include/akseq/config/instrument_model.h` - the
  sequencer-side types the plan has to reconcile with §9.5.
