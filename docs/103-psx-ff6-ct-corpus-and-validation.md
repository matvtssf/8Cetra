# 97 — FF6 PSX / Chrono Trigger PSX (TOSE "SNTp") corpus census and oracle validation

**Status:** written 2026-10-19/20 by the corpus/validation track (task-4); revised the same night for the
**audible-onset convention** (§4.1 point 3, §6.2) after the independent validation in §7 caught the
delta-before/delta-after error, and reconciled cell-for-cell with docs/102 §7.1/§7.2. **Research only** — no
product code was touched (`core/`, `ui/`, `tests/`, `app/`, `CMakeLists*`, fixtures all unchanged);
everything new lives in `scratch/psxresearch/census/` and this document. docs/102 (the companion opcode/bank
semantics document) is now on disk; wherever this document names a semantic that docs/102 owns, it is
cross-referenced or marked **provisional (docs/102)**.

The job of this document is complementary and deliberately independent: a parser for **all 85 FFAPSX/FF6 and
all 75 CTPSX documents**, exact corpus census tables over the raw event bitfields and the banks, a measured
FF6-vs-CT identity check, loop/legato statistics, and a **note-level oracle validation** against the
PSF-SPU-Player's SPU register traces for 3 FF6 + 3 CT songs (5 FF6 songs in total are reported).

**Trust markers:** **[M]** measured this round against the fixtures (probe names in §9); **[D]** derived by
disassembling the driver binary in the psflib (also measured, but about code, not data); **[P]** provisional,
needs docs/102; **[O]** open.

---

## 0. Headline numbers

| Quantity | FF6 PSX (85 docs) | CT PSX (75 docs) |
|---|---|---|
| overlay text VMA | `0x80150000` (85/85) | `0x80170000` (75/75) |
| overlay text size | `0x7000` ×83, `0x30000` ×2 | `0x5000` ×70, `0xA000` ×5 |
| descriptor | `{u32 2, u32 0x0C, u32 seq_off}` (85/85) | same (75/75) |
| sequence version | `0x22` ×74, `0x23` ×11 | `0x22` ×60, `0x23` ×15 |
| ppqn | 48 (85/85) | 48 (75/75) |
| header tempo byte | 40..200, 30 distinct, median 110 | 56..220, 39 distinct, median 112 |
| track count | 2..15 (median 11) | 2..16 (median 11) |
| SNTp bank records | 1..22 (median 10), **987** total | 1..21 (median 11), **762** total |
| trailing u16 table entries | 76/78/80/82 (median 76) | 70/72/74/76/78 (median 72) |
| decoded events | **206,649** | **141,469** |
| note events (`op < 0x80`) | **78,752** | **84,517** |
| command events (`op ≥ 0x80`) | **127,897** | **56,952** |
| time-extension words (`top10 == 0x3FF`) | 718 (×850 raw words, §4) | 714 (×725) |
| duration-extension words (`arg & 0x3FF == 0x3FF`) | 10 | 42 |
| loop-start commands `0x90..0x97` | 779 in 73/85 docs | 645 in 59/75 docs |
| loop-jump commands `0x85` | 780 in 73/85 docs | 645 in 59/75 docs |
| legato: gate overlap / butt joint / rest gap (audible-onset convention, §6.2) | **7.4% / 59.8% / 32.8%** | **13.6% / 47.2% / 39.2%** |
| oracle validation (8 s window per song) | 5 songs, **570/570 decoded notes matched 1:1**, 0 missing, 0 extra | 3 songs, **289/289 matched**, 0 missing, 0 extra |
| oracle onset timing: samples/tick vs nominal 60 Hz law | **0.9591–0.9615** (7 usable songs; = 60/62.5, the oracle's tick-round clock) | same |
| oracle onset residual | median ≤0.9 ms, p95 ≤13.3 ms, max 13.3 ms over 860 matched notes | same |

The two corpora are structurally **the same format**: identical descriptor, identical SNTp bank geometry,
identical sequence header and track-pointer formula, identical event-word layout, and identical opcode
vocabulary. Every measured geometry equation in §2 holds for all 160 documents. The differences are
in the *values* (buffer address, text size, bank-count ranges, which commands each game's composer data
actually uses) — see §3.

---

## 1. Fixtures, method, and what is independent here

* `FFAPSX/FF6/` — 85 `.psf` + `ff6.psflib`; `CTPSX/` — 75 `.psf`, no lib in the set [M].
* The real `ct.psflib` used for CT playback/validation was downloaded by the external track:
  `scratch/psxresearch/externals/ct_joshw/ct.psflib`, 430,615 bytes, byte-identical to the Zophar copy
  (provenance, URLs and hashes: docs/105 §5.3). **Every CT number in this document that needs a player uses
  that real library**, copied unmodified to `scratch/psxresearch/census/player/ctreal/ct.psflib`.
* `ff6.psflib` is a re-host (Chrono Trigger executable code + FF6 payload + 4 song-buffer patches) — docs/105
  §5.3 proves this by byte reconstruction against the real lib. That does **not** weaken the format claim in
  this document: the claim here is about the *data layout of the two corpora*, which is measured directly from
  the 160 overlays and needs no lib. The outer/executable provenance is docs/105's subject.
* Parser: `scratch/psxresearch/census/sntp.py` (container/bank/sequence/event reader, `timed_events()`
  implements the measured delta-after-event semantics); census driver: `census.py`; independent checks:
  `diag_walk.py`, `anomalies.py`; oracle validation: `validate_oracle.py`, `validate_all.py`,
  `validate_timing.py`, `joint_rounds.py`, `span_ratio.py`, `clock_rate.py`; probe helpers:
  `note_timeline.py`, `compare_notes.py`, `extract_onsets.py`, `find_timer.py`, `jumptable.py`,
  `dis_probe.py`.
* Nothing in this track depends on docs/102: the event/walk semantics below were re-derived from the driver
  disassembly and then *validated against the real player* (§7). Semantic names in the tables are the only
  place docs/102 is referenced.

### 1.1 Parser summary (measured layout; details and driver addresses in §2/§4)

```
PSF1 minipsf body  = PS-X EXE image: +0x10 initial PC, +0x18 text VMA, +0x1C text size, text at +0x800
overlay text       = descriptor (u32 2, u32 bank_off, u32 seq_off) | SNTp bank | sequence
SNTp bank           = "SNTp", u32 original bank size, u16 record count, u16 table_len|volume<<8,
                      u32 0, count×16-byte records, table_len×u16 offsets
sequence            = u8 version, u8 ppqn, u8 tempo, u8 track_count,
                      track_count×u32 track entries, then track streams
track_ptr(i)        = seq + 4 + 4*track_count + (entries[i] & ~3)
event word (u32 LE) = bits31..22 time delta (10 bits; Q14 ticks = the gap AFTER this event, i.e. the
                      time to the next event on the track; 0x3FF = next word is the delta),
                      bits21..14 opcode/note (8 bits), bits13..0 argument (14 bits)
note event          = op<0x80: pitch=op, velocity=(arg>>7)&0x78, duration=arg&0x3FF (Q14 ticks;
                      0x3FF = next word is duration)
command event       = op>=0x80: dispatched through the 128-entry jump table at 0x8003501C;
                      op 0x80 ends the track
```

The parser accepts all 160 documents without an error path, and every one of the 1,675 track streams
(877 FF6 + 798 CT) terminates with op `0x80` inside its own region.

---

## 2. Container, bank and sequence geometry — exact corpus equations

All figures below are measured over the whole corpora (`census.py`, `diag_walk.py`) [M].

### 2.1 Overlay descriptor (160/160)

| check | FF6 | CT |
|---|---|---|
| `u32@0 == 2` | 85/85 | 75/75 |
| `u32@4 == 0x0C` (bank offset) | 85/85 | 75/75 |
| `u32@8 == seq_off`, `0x0C < seq_off < len(body)` | 85/85 | 75/75 |
| text VMA | `0x80150000` | `0x80170000` |
| overlay text size = 0x7000/0x5000 except | 315a, 315b = `0x30000` | 317 + 4 "To Far Away Times" alts = `0xA000` |

The two large FF6 overlays (the 1:55/2:0x Ending Theme halves) and the five large CT overlays (a 0x5000
overlay cannot hold those streams) are the only text-size exceptions; both still parse with the same code path.

### 2.2 SNTp bank geometry (160/160)

Starting at `body[bank_off]` and ending exactly at `body[seq_off]`:

* `+0 "SNTp"`, `+4 u32` original bank size, `+8 u16` record count `N`, `+10 u16 = (global_volume << 8) | table_len`,
  `+12 u32 0`, then `N × 16`-byte records, then `table_len × u16`.
* **Table length equation** (measured, 160/160):
  `table_len == (seq_off - bank_off - 0x10 - 16*N) / 2` — i.e. the overlay bank is *exactly* header+records+table
  with no padding and no sample bytes. FF6 85/85, CT 75/75.
* `table[0] == 0` in 160/160; table is non-decreasing in 160/160; byte length is even in 160/160.
* **`bank+0xA` low byte equals `table_len` in 160/160** (FF6 table lens {76:38, 78:3, 80:42, 82:2};
  CT {70:1, 72:68, 74:1, 76:4, 78:1}). The high byte (`bank+0xB`) is a per-bank global volume byte the
  note-on reads (`lbu 0xb(a1)` at 0x800460C4); FF6 is dominated by 0x1E (66/85 docs, range 0x16..0x64),
  CT is spread over 0x1E..0x5A (30..90).
* `bank.size - table[-1]*8` is 0 for 46/85 FF6 and 60/75 CT docs; the rest are ±96/112 (FF6: 96 ×35,
  112 ×1, 11568 ×3) and CT: 3328 ×9, 3760 ×1, 5552 ×4, 6944 ×1. The `size` field is therefore **not** a
  function of the overlay bank alone; the outliers are listed in §8. **Open** [O]: what the size field
  measures (provisional: the referenced sample-data span, docs/102).
* The `+0xB` volume byte and `+0xA` low byte are read at track init (0x80043E9C, `lbu 0xb(bank)`), which is
  why `+0xB` appears in the per-track setup.

### 2.3 Sequence header and track stream geometry (160/160)

* Header: `version` ∈ {0x22, 0x23} (parser at 0x80041B9C accepts only those: `(v-0x22) < 2`),
  `ppqn == 0x30` (48) in 160/160, header tempo byte as in §0, `track_count` = N.
* `entries[0] == 0` in 160/160; `entries[1] == 4` in 159/160. The one exception is FF6 107 (below).
  entries are strictly increasing from index 1 for 160/160; no duplicates anywhere.
* `base = seq + 4 + 4*N`; track pointer `ptr[i] = base + (entries[i] & ~3)` — the `& ~3` is in the driver
  (`addu v1,s4,v1; addu v1,v1,a0` at 0x80041ED4-0x80041EE0 with `a0 = (entry>>2)<<2`).
* **Contiguity check**: for every track except the last, `next_ptr - ptr == 4 * stream_words` — i.e. the
  tracks are laid out back-to-back with **no padding, no gaps, no overlapping streams**. FF6 792/792, CT
  723/723. (The 10 CT tracks that failed this check before the duration-escape fix were a parser bug, not a
  corpus property; after the fix they pass — see §4.3.)
* **Every track ends with op 0x80.** The last track's stream ends before `seq_end`; the remaining bytes are
  zero padding that fills the fixed-size overlay text: FF6 477,043/684,420 region words are zero (69.7%),
  CT 260,218/402,443 (64.7%). 84/85 FF6 and 75/75 CT docs have all-zero padding; the one exception (FF6 205)
  has a single extra `0x200000` word after the last track's end marker (§8).
* Track 0 is a **conductor/meta track**: `entries[0] == 0` gives it the region `[base, base+entries[1])`,
  normally one word `0x200000` (op 0x80 = end, i.e. empty). FF6 107 is the only doc where it has content —
  `0xA5` (tempo) with `arg = header tempo`, then `0x80`, and `entries[1] == 8` to make room. CT: all 75
  tracks 0 are the empty one-word form. This explains the "first two entries are 0 and 4" observation in
  FINDINGS: track 0 and track 1 are adjacent because track 0 is one word long, not because they are one track.

---

## 3. Structural identity check FF6 vs CT, and the differences that remain

Measured on all 160 docs: every geometry equation in §2 is identical, and the event vocabulary is shared.
Explicit equality checks that pass for **both** corpora:

| check | FF6 | CT |
|---|---|---|
| descriptor/table/sequence equations of §2 | all pass | all pass |
| track streams contiguous and op-0x80-terminated | 792/792 + 877/877 | 723/723 + 798/798 |
| entries strictly increasing | 85/85 | 75/75 |
| opcode set overlap | 121 distinct op8 | 127 distinct op8 |

Differences that are **real and measured** (not format differences — value/usage differences):

| difference | FF6 | CT |
|---|---|---|
| song-data buffer VMA (descriptor target) | `0x80150000` | `0x80170000` |
| toolchain stride of the PS-X EXE overlay | text `0x7000` (83), `0x30000` (2) | text `0x5000` (70), `0xA000` (5) |
| sequence version mix | 0x22 ×74 / 0x23 ×11 | 0x22 ×60 / 0x23 ×15 |
| bank+0xB global volume (byte) | mostly 0x1E (66 docs), max 0x64 | spread 0x1E..0x5A, most common 0x28 (11 docs) |
| bank sizes (u32@bank+4) | 10 distinct values, 298,992 ×35 dominates | 8 distinct, 327,984 ×43 dominates |
| trailing table length | 76/78/80/82 (even-looking) | 70/72/74/76/78 (mostly 72) |
| commands used per corpus | 0xA0 13, 0xA5 515, 0xD4/D5 present, no 0xB7 | 0xA0 0, 0xA5 75, 0xD0 316, 0xA3/A4 ~71 each |
| note key range | 0x07..0x58 | 0x04..0x66 |
| events / notes | 206,649 / 78,752 | 141,469 / 84,517 |
| notes with tie/long-hold duration | 10 | 42 |

No structural FF6-only or CT-only field was found. The `version` byte split correlates with nothing
structural we could measure — both values appear in both games and both parse identically; whether `0x23`
changes any command semantics is **open** [O] (docs/102). In FF6 the 0x23 docs are mostly the nine
"999 Unknown" files plus 305/313/316; in CT they are ordinary songs (101, 102, 201, 203, 210, 216, 218, 224,
301, 304, 306, 308, 311, 313, 314).

**Provenance caveat (from the externals track, cite docs/105):** the "shared engine" statement this document
supports is a *data-format* statement — the two games' `SNTp` containers, banks and sequences are
byte-layout-identical by measurement. `ff6.psflib` turns out to be CT executable code + FF6 payload + 4
song-buffer patches (docs/105 §5.3, byte reconstruction against the real `ct.psflib`), so the PSF sets cannot
prove the retail driver binaries were identical. Do not upgrade the claim. The container layout is also
independently implemented by the public `bin2seq` tool (docs/105 §4.1), which is external corroboration of
the magic/descriptor/`0x00200000` marker structure.

---

## 4. Event-word census

### 4.1 Walk semantics actually used by the parser

Derived from the driver (`0x80043180` event reader, `0x80043208` note path) and validated end-to-end in §7 [D]:

1. `top10 = word >> 22`; if `top10 == 0x3FF` the **next word** is the delta and is consumed (raw Q14,
   used as-is); else `delta_q14 = top10 << 14`.
2. `op = (word >> 14) & 0xFF`; `arg = word & 0x3FFF`.
3. **The delta is the gap that starts AFTER this event word** (i.e. the time from this event to the next
   event on the same track), not the gap before it. The driver adds the delta to the track accumulator when
   it consumes the word, and the next word is consumed when the accumulator has been charged back to ≤0.
   Therefore `onset(event k) = sum(delta of events 0..k-1)`; the first event of a track has onset 0 and its
   delta is the wait that follows it. This was the single most error-prone point of the format: assuming a
   "delta before the event" model (the initial assumption of this track) makes the oracle onset residuals
   ~100 ms and makes the fitted clock ratio wander by ±4%; the corrected model gives a **0.9606 ± 0.001**
   clock ratio and ≤0.6 ms median residual on every constant-tempo song (§7.3). [M] docs/102 §7.1 proves the
   same onset convention independently from a live 101a event-reader trace; §6.2 is now reconciled with
   docs/102 §7.2 cell-for-cell.
4. `op < 0x80` is a note: `pitch = op` (plus transpose fields at 0x43240-0x43258, provisional docs/102),
   `velocity = (arg >> 7) & 0x78` (16 classes 0x00..0x78), `dur = arg & 0x3FF` in Q14 ticks; if the low ten
   bits are `0x3FF` the **next word** is the duration and is consumed (raw Q14; this is the "tie/long-hold"
   case: measured values are 1,152…100,000 ticks). Duration is how long the note sounds from its onset; the
   word's own delta is the gap to the next event on the track, which is independent of the duration.
5. `op >= 0x80` is a command; **no command handler consumes operand words** (verified by scanning the whole
   0x800434F4..0x80043CB0 handler range for stream-pointer access: the only handlers that touch the stream
   pointer are 0x85's jump and the reader's own store-back). This is important: a linear one-word-per-event
   walk is exact for this format, and the oracle validation confirms it.
6. `op == 0x80` ends the track.

### 4.2 Raw bitfield census (all walk-consumed stream words, extension payloads included)

| statistic | FF6 | CT |
|---|---|---|
| stream words (incl. extension words) | 207,377 | 142,225 |
| raw region words (incl. zero padding) / padding share | 684,420 / 69.7% | 402,443 / 64.7% |
| distinct top10 buckets used (max 1023) | 275 | 263 |
| top10 == 0x3FF | 850 (0.41%) | 725 (0.51%) |
| distinct op8 values | 181 | 177 |
| op8 < 0x80 (note-shaped buckets) | 79,234 | 84,942 |
| op8 >= 0x80 (command-shaped buckets) | 128,143 | 57,283 |

Top time-delta buckets (top 8): FF6 `1:87378, 0:25619, 0x18:22723, 0x2:16054, 0xC:15228, 0x30:9821,
0x8:5452, 0x6:3775`; CT `1:29989, 0xC:25617, 0x18:22785, 0x2:17758, 0:10364, 0x30:6673, 0x60:3635,
0x10:3585`. Bucket 1 dominating is a direct consequence of §6's pitch-sweep command, which emits runs of
1-tick words.

The raw op8 counts include 728 (FF6) / 756 (CT) **extension payload words** (time- and duration-escape
values whose bits happen to look like opcodes). That is why the raw note-shaped total is 482 (FF6) / 425 (CT)
higher than the decoded note count. Use the semantic table (§4.3) for note/command counts; use this section
for the "raw bitfield" question the task asked.

### 4.3 Decoded event census — note opcodes (`op < 0x80`)

FF6 78,752 notes, CT 84,517 notes. Exact counts for every value that occurs (op FF6 CT, 3 per row):

```
04 0 4      05 0 12    07 1 18    08 19 0    09 46 16   0A 3 1
0B 6 12     0C 16 14   0D 21 2    0E 3 12    0F 11 8    10 37 16
11 4 45     12 7 18    13 5 24    14 10 33   15 9 124   16 8 41
17 4 73     18 18 64   19 22 51   1A 10 47   1B 18 118  1C 12 117
1D 23 274   1E 10 95   1F 23 341  20 23 222  21 104 260 22 25 373
23 34 249   24 952 282 25 170 268 26 494 279 27 311 413 28 495 273
29 502 1004 2A 542 493 2B 825 1080 2C 671 1140 2D 1290 829 2E 1107 845
2F 1102 685 30 2728 1300 31 2869 1159 32 2390 2242 33 1951 1872 34 2783 1842
35 12722 2606 36 3568 1840 37 3235 6880 38 2543 2200 39 3905 3573 3A 2957 2536
3B 2927 2494 3C 3972 11662 3D 2468 2888 3E 2683 3784 3F 1972 2517 40 2229 3216
41 1832 9369 42 1426 1562 43 1608 1695 44 1080 1247 45 1529 957 46 863 979
47 827 517  48 773 656  49 347 265  4A 516 437  4B 326 141  4C 236 187
4D 177 227  4E 74 98    4F 93 306   50 45 158   51 49 205   52 21 139
53 16 101   54 16 116   55 0 15     56 0 56     57 1 45     58 2 34
59 0 27     5A 0 44     5B 0 16     5C 0 8      5D 0 9      5E 0 4
5F 0 6      63 0 2      64 0 2      66 0 1
```

Notes: FF6 concentrates on `0x35` (12,722 = 16.2% of notes), CT on `0x3C` (11,662 = 13.8%) and `0x41`
(9,369). Keys 0x60..0x66 and a handful of low keys occur only in CT; 0x08 only in FF6. Highest used key
values (0x58 FF6 / 0x66 CT) are well inside the 0..127 range and consistent with semitone note numbers.

Velocity classes (16 values, 0x00..0x78 step 8): FF6 top classes `0x50:20434, 0x58:17001, 0x68:9407,
0x40:8112`; CT `0x78:20032, 0x50:15112, 0x60:12071, 0x58:10641`. Zero velocity is rare (FF6 5, CT 103).
Duration distribution (ticks, normal non-escaped values): FF6 top `12:19542, 24:15307, 48:7949, 6:6974,
8:6728, 96:3083, 16:2310, 11:2174, 192:1505, 4:1362`, 136 distinct; CT top `12:24375, 24:16500, 48:4593,
8:3896, 6:3069, 23:2931, 16:2823, 7:2654, 10:2573, 11:2526`, 197 distinct. Duration 0: 9 FF6 / 21 CT.

### 4.4 Decoded event census — command opcodes (`op >= 0x80`)

Exact counts (op FF6 CT):

```
80 877 798       81 818 723       83 1360 3411     84 1848 1865
85 780 645       87 1394 910      88 117404 45723  89 634 631
8A 175 98        8B 14 3          8C 16 0          90 613 570
91 103 45        92 35 14         93 13 6          94 9 5
95 3 3           96 2 2           97 1 0           A0 13 0
A1 85 75         A2 88 75         A3 3 71          A4 3 72
A5 515 75        B0 121 37        B1 1 0           B2 3 5
B3 3 5           B4 24 17         B5 1 0           B6 25 12
B7 0 5           B8 1 0           C0 12 16         D0 23 316
D1 21 39         D2 10 1          D3 10 1          D4 18 0
D5 12 0          FF 806 678
```

Provisional associations (semantic names follow docs/102 §6's complete opcode table; the counts here are
measured and independent):

* **`0x88` is the dominant command** (117,404 FF6 = 56.8% of all events; 45,723 CT = 32.3%), and it is a
  **signed-14 transpose/detune value re-applied on every event**, not a rare transpose: in the data it
  appears as long ramps of 1-tick words whose arguments walk up and down in a sine-like pattern and wrap
  through `+0x1CB → 0 → -0x98` (14-bit signed). Example, FF6 105 track 4: `0x98, 0xFE, 0x148, 0x17E,
  0x1A9, 0x1CB` then mirrored, then `0x3F68, 0x3F02, …` (= −152, −254 …); the handler scales the value by
  bank-record fields +6/+7. This is the format's vibrato/pitch-slide vehicle and explains the top10
  bucket-1 population. Semantic naming: docs/102 §6 (handler 0x800436E8); the ramp/count evidence is
  measured here.
* `0x80` = end of track (877 = number of FF6 tracks, 798 = number of CT tracks, exactly one per track).
* `0x85` + `0x90..0x97` = loop start/jump — **measured here** (§6).
* `0x81`/`0x83`/`0x87`/`0x84`/`0x89`/`0x8A`/`0xA1`/`0xA2` appear in the per-track setup prefix of almost
  every stream (see §8 for the setup-word signature); their exact meaning is docs/102's, not asserted here.
* `0xFF` (806/678) is the no-op/default-handler opcode (jump-table entry 0x80043CB0).
* `0x86` is **never used** by either corpus (0/0): the "loop/pattern construct scans 0x3F-tagged words" noted
  in FINDINGS never fires on FF6/CT data. Loops are done with `0x90..0x97` + `0x85` instead (§6).

---

## 5. Bank census

### 5.1 16-byte record fields (per corpus, distributions)

`census.py` counts every record of every overlay bank [M]. Fields: +0, +1 sample id, +2 volume, +3 pan,
+4 u16, +6 u16, +8 ADSR1, +10 ADSR2, +12 u16, +14 u16/flags. (Semantic names follow the note-on analysis
and docs/102 §3.2 — +1 sample id, +2 instrument volume, +3 pan, +4 tuning/base pitch, +8 ADSR1, +10 ADSR2,
+14 bit 0x04 = reverb send; the *distributions* are measured here and independent of those names.)

| field | FF6 (987 records, 85 banks) | CT (762 records, 75 banks) |
|---|---|---|
| +0 | 0x00 only (987/987) | 0x00 only (762/762) |
| +1 sample id | 76 distinct; top `0x37:180, 0x1B:62, 0x3E:52` | 68 distinct; top `0x34:148, 0x3A:49, 0x25:44` |
| +2 volume | 10 distinct; `0x7F:955` (96.8%) | 11 distinct; `0x7F:683` (89.6%) |
| +3 pan | 18 distinct; `0x40:919` | 3 distinct; `0x40:760` |
| +4 u16 | 113 distinct; `0x4028:178, 0x3C00:122, 0x4300:81, 0x406E:73` | 52 distinct; `0x3D7C:150, 0x4800:95, 0x3C00:90, 0x5400:88` |
| +6 u16 | 4 distinct: `0x0000:504, 0x0C0C:199, 0x0202:142, 0x1818:142` | 4: `0x0C0C:542, 0x0000:206, 0x1818:13, 0x0202:1` |
| +8 ADSR1 | 52 distinct; `0x80FF:633, 0x87FF:54, 0x91FF:53, 0xAAFF:27` | 36 distinct; `0x80FF:524, 0xAAFF:65, 0xA5FF:25` |
| +10 ADSR2 | 117 distinct; `0x5FC6:226, 0x5FC5:173, 0x5FC3:67` | 51 distinct; `0x5FC6:239, 0x5FC7:66, 0x5346:65` |
| +12 u16 | 30 distinct; `0x7800:758, 0x7F00:115` | 2: `0x7800:741, 0x7F00:21` |
| +14 flags | 2: `0x0004:641, 0x0000:346` | 2: `0x0004:595, 0x0000:167` |

Field +14 bit `0x04` is exactly the flag the note-on tests (`lbu v1,0xe(s0); andi v1,0x04`) and is therefore
the reverb-send flag in the Lead's naming; the measured distribution says 65% (FF6) / 78% (CT) of bank
records ask for it.

### 5.2 Where the records point — measured from the real library and a live trace

The overlay bank holds no samples (its bytes stop at the end of the u16 table, §2.2). The driver binds banks
at runtime into an 8-slot descriptor table at `0x8009B8B0`, stride 16, fields `+0 bank base, +4 sample-data
base, +8 u16 table pointer` (note-on 0x80046040 reads exactly those three). A 1-s store trace over that
table (`tose_trace.exe ... 8009B8A0 8009B900`, FF6 106 Fanfare) logs [M]:

1. boot: slot 0 ← `0x801F8000`, +8 ← `0x801F81D0`; slots 1, 2 ← `0x801F8800`, `0x801F9000` — the **shared
   SNTp bank(s) inside the psflib RAM image**;
2. then the song-start path registers the per-song overlay bank: slot 0 ← `0x8015000C`, +8 ← `0x801500AC`
   (= bank + 0x10 + 16*count), i.e. **the song bank replaces the shared bank entry for playback**;
3. `+4` is written by the bank-upload routine `0x80045BF4/0x80045D14` to `0x00001010` — an **SPU RAM
   address**, not a RAM pointer. So the sample-descriptor address used at note-on is
   `0x1010 + u16table[sample_id]*8` (provisional composition, docs/102; the `0x1010` write and the
   `+4 + table[id]*8` arithmetic in 0x80046184 are measured here).

The library image contains exactly one `SNTp` magic, at VMA `0x801F8000` [M]: a 28-record bank
(magic `SNTp`, size field 373,328, `+0xA = 0x3C58`, records at `0x801F8010`, sample ids 0x44..0x56, pan
0x40, ADSR1 mostly 0x80FF, ADSR2 mostly 0x5FC5/0x5FC6, +12 = 0x7F00). The overlay banks' `+0xA` low byte is
their own table length, not the shared bank's id; **which shared-bank payload each song's table indexes is
still open** [O] — the `bank.size - table_last*8` outlier groups (§8) are the first evidence that different
songs reference different sample spans.

---

## 6. Loop, legato and tie census (measured; audible-onset convention; agrees with docs/102 §7.2)

### 6.1 Loops — resolved in the data and in the driver

The loop mechanism is **not** `0x86` (which never occurs). It is:

* **`0x90..0x97` = loop-start slot n (n = op−0x90), arg = repeat count.** Handler 0x80043944:
  `slot target = track[stream_ptr + 4]` (the word after this command) stored at `track+8+4*n`, and
  `counter byte track+0x3A+n = arg`. `arg = 0x7F` is the special "repeat forever" value.
* **`0x85` = loop jump, arg = slot.** Handler 0x800434F4: decrements the slot counter; when it expires, sets
  the track stream pointer back to the slot's saved target and rewinds the time accumulator by the command's
  own delta. A jump to a slot that was never defined would dereference slot 0 (the parser zeroes it), so every
  jump should have a preceding definition — checked below.

Static census:

| | FF6 | CT |
|---|---|---|
| loop-start `0x90..0x97` count / docs | 779 / 73 of 85 | 645 / 59 of 75 |
| by slot | `0:613, 1:103, 2:35, 3:13, 4:9, 5:3, 6:2, 7:1` | `0:570, 1:45, 2:14, 3:6, 4:5, 5:3, 6:2` |
| repeat count = 0x7F ("forever") | 604 | 553 |
| repeat count finite | 175 (126×32, 1×73, 3×22, 7×17, 15×8, …) | 92 (126×24, 1×32, 3×10, 7×5, …) |
| loop jumps `0x85` count / docs | 780 / 73 | 645 / 59 |
| jumps with **no** earlier definition of that slot in the same track | **0** | **0** |

The near 1:1 relation (FF6 779 defs / 780 jumps; CT 645/645) means the song data itself contains the loop
body once plus its closing jump; the jump command is executed repeatedly at runtime.

Oracle confirmation: in an 8 s `tose_trace` over the track arena for FF6 "314e Dancing Mad (part 5)" the
driver executed the jump branch 35 times: stores at PC `0x8004356C` wrote the track stream pointer back to
`0x801526DC` (a loop target) and PC `0x80043570` rewound the accumulator by the command delta [M]. `0x90..0x97`
executions in the same window wrote the pointer slots (`track+8/+0xC`) and counters (`track+0x3A..`).
That is live-playback proof that the static loop census above is what the driver does.

Consequence for timing/loop modelling: an `arg = 0x7F` loop never terminates, so the corresponding track
runs forever; the PSF length tag is the game/rip-level playback length, not something encoded per track.

### 6.2 Legato / overlap / rest statistics (static, from decoded note durations)

**Onset convention (same as docs/102 §7.1):** the audible onset of an event is the accumulated time
**before** adding that event's own delta (the delta is the wait *after* the event; §4.1 point 3). This is
the convention used below. The first version of this document used the opposite (delta-before) convention
and reported 15,335 (19.7%) / 20,893 (24.9%) overlaps; that number is superseded. The two independent
probes now agree exactly — docs/102 §7.2's measured table and this table are identical cell-for-cell, from
the same 77,991/83,740 note pairs.

For consecutive note events on the same track: `gap = (next_onset − onset) − duration` in ticks, both
onsets under the audible convention. Escaped-duration ("tie"/long-hold) notes are excluded from the pairs
and counted separately.

| statistic | FF6 | CT |
|---|---|---|
| consecutive note pairs | 77,991 | 83,740 |
| **duration overlaps next onset (legato/slur candidate)** | **5,793 (7.4%)** | **11,383 (13.6%)** |
| exact butt joint (gap = 0) | 46,646 (59.8%) | 39,523 (47.2%) |
| rest/staccato gap (gap > 0) | 25,552 (32.8%) | 32,834 (39.2%) |
| overlap size, median / p95 / max (ticks) | 12 / 135 / 576 | 12 / 120 / 864 |
| docs with ≥1 overlap | 46/85 | 54/75 |
| notes with escaped (tie/long-hold) duration | 10 (≈1,152…100,000 ticks) | 42 (≈1,152…100,000 ticks) |

Interpretation: about one in thirteen FF6 and one in seven CT note-to-note transitions on a track asks
for a note to still be sounding when the next one begins, while the majority (60%/47%) are exact butt
joints — the previous note's encoded duration ends exactly on the next note's onset, and the remaining
third/fourth have a real rest. This is a legato-dense but precisely quantised style: most of the perceived
legato comes from notes *tiling* (gap = 0) plus the engine's ADSR/reverb tails, with a substantial minority
of true gate overlaps (CT about twice FF6, docs/102 §7.2). No separate tie opcode exists for normal notes;
only genuinely long holds use the duration-escape word. Whether the driver re-keys the same voice early or
lets the overlap sound is a note-on/voice-allocation question (docs/102 §7.2) — the *data* is measured here.
This table is the one to use for docs/103/98/99 legato numbers; the earlier 19.7%/24.9% figures came from
the superseded convention and should not be carried forward.

---

## 7. Oracle validation (PSF-SPU-Player, real fixtures)

### 7.1 Method

Two independent ground truths from the external headless player (never the GUI; no MOTW; commands in §9):

1. **Driver event-consumption trace** — `ff8_pc_trace.exe <psf> - 8 watch_reader.txt <side>` with
   `watch_reader.txt` = `80043180`. MODE B logs one line per SNTp event-reader call (a1 = track index),
   interleaved with one `MARK <samplePos> …` line per emulated video frame. This gives the driver's exact
   event order and, for each event, the frame window (sample positions) in which it was consumed.
2. **SPU register trace** — `psf_spu_trace.exe <psf> <out.jsonl> 8`: KEYON_LO/HI (note onsets with voice),
   PITCH, VOLL/VOLR, ADSR1/2. Onsets are matched in order into the frame windows of (1).

Validation per song: (a) every decoded note in the 8 s window matches exactly one KEYON in its frame
window, in order, with none missing and no extra keyons; (b) for consecutive matched notes on the same
track the **pitch-register ratio must equal 2^(Δkey/12)** (semitone error); (c) velocity class vs VOLL
Spearman correlation; (d) onset-time fit: least squares of KEYON sample position versus decoded tick time,
which measures both the clock ratio and the residuals.

**Fixture correction applied:** CT traces were first taken with `scratch/psxresearch/player/ct/ct.psflib`,
which is a hybrid (CT executable + FF6 sample/instrument payload + 3 extra patches). The externals track
showed it differs from the real library in 757/8449 register events on CT 101 (first difference at pos
25,518: `lsa` 33,268 real vs 512 hybrid — the FF6 bank's loop points). All CT results below were re-run
against the **real** `ct.psflib` (externals/ct_joshw). The driver-event traces are byte-identical between
the two libs (same code); the SPU-side note layer is also equivalent at the level tested, but the loop
points/instrument payload are not — do not quote the hybrid for fidelity claims.

### 7.2 Results

| corpus | song | reader calls | decoded notes | keyons | matched | missing | extra | pitch max abs err | velocity ρ | onset fit ratio | residual p95 |
|---|---|---|---|---|---|---|---|---|---|---|---|
| FF6 | 106 Fanfare | 422 | 188 | 188 | **188** | 0 | 0 | 0.003 st | 0.378 | 0.9606 | 8.3 ms |
| FF6 | 105 Battle Theme | 445 | 257 | 257 | **257** | 0 | 0 | 0.012 st | 0.607 | 0.9613 | 8.9 ms |
| FF6 | 102 The Mines of Narshe | 70 | 17 | 17 | **17** | 0 | 0 | 0.005 st | 0.549 | 0.9591 | 13.3 ms |
| FF6 | 110 Returners | 271 | 105 | 105 | **105** | 0 | 0 | 0.005 st | 0.775 | 0.9615 | 9.7 ms |
| FF6 | 101a Opening Theme (part 1) | 60 | 3 | 3 | **3** | 0 | 0 | – (no same-track pairs) | 1.000 | n/a (106 tempo cmds) | 2.4 ms |
| CT | 101 Presentiment | 107 | 40 | 40 | **40** | 0 | 0 | 0.002 st | 0.809 | 0.9605 | 10.7 ms |
| CT | 102 Chrono Trigger | 166 | 111 | 111 | **111** | 0 | 0 | 0.021 st | 0.950 | 0.9607 | 9.7 ms |
| CT | 112 Battle 1 | 234 | 138 | 138 | **138** | 0 | 0 | 0.004 st | 0.735 | 0.9609 | 9.5 ms |

"onset fit ratio" = fitted trace samples/tick divided by the nominal 60 Hz law `44100/(tempo*ppqn/60)`.
The seven non-degenerate songs give **0.9591–0.9615**, i.e. the oracle plays the driver's tick rounds at
62.52/s instead of 60/s (§7.3); residual p95 is the 95th percentile of the fitted onset residual in
milliseconds (median residual is within ±0.9 ms on every song; maximum over all songs is 13.3 ms ≈ one
frame). The fitted start offset is ~17,800 samples (0.404 s) on every song — the emulator's driver start-up.

Pitch agreement is effectively exact: 803 of 803 matched consecutive-track pairs have
`|semitone error| < 0.6`, and the worst case over all songs is **0.021 semitone**. That is a direct,
independent confirmation of the note-field decode (pitch = op byte, and the duration/velocity fields) and of
the event walk order. A one-event-off walk or a wrong escape rule would shift pitch by whole semitones and
fail this check.

Honest notes on the mismatches that were expected and found:

* **A wrong timing hypothesis was found and corrected during validation** (independently of docs/102, and
  later confirmed identical to docs/102 §7.1/§7.2). The first model treated the delta as the gap *before*
  an event; that produced ~100 ms median residuals and clock ratios wandering
  0.48–0.997 across songs. The driver's accumulator order (delta added on read, next word consumed when the
  per-frame charge brings the accumulator ≤0) shows the delta is the gap *after* the event. With that
  correction every song with a usable tempo model lands on 0.959–0.962 and residuals drop to ≤13 ms p95
  (§4.1 point 3, §7.3). This is why the validation was worth doing independently.
* **101a:** only 3 notes in the 8 s window, and only 60 event-reader calls. That is not a defect: 101a
  contains **106 `0xA5` tempo commands**, so its tempo is not constant and a single-slope onset fit is
  meaningless (2.95); the 3 notes that do occur still match exactly and pitch/velocity are consistent.
  102 (5 `0xA5`) and CT 102 (1 `0xA5`) are few enough that the single-slope fit still lands at 0.96, but a
  fully tempo-aware model would use the per-command tempo schedule (docs/102).
* **Velocity vs VOLL is a positive but not unit correlation (ρ 0.38…0.95).** VOLL is velocity × track/player
  volume × the bank record's pan/volume; the decoder only sees the velocity class, so a monotone-positive
  correlation is the correct expectation, not ρ=1. The lowest ρ (Fanfare 0.378) is the song where the same
  velocity class is used across very different tracks. **Open** [O]: a full volume model needs docs/102's
  note-on/volume path.
* Onset-window matching is frame-granular (≈16 ms nominal); §7.3 quantifies the clock and residuals.

### 7.3 Timing law (measured) and the oracle-clock caveat

The driver's tick law was measured by emulating the fixed-point routine at 0x80041CC0 and confirmed by
disassembly of the tempo command 0x80043A44 [D]:

```
charge(player+0xC) = floor(tempo * ppqn * 16384 / 3600) + 1    (Q14 tick units charged per video frame)
                   = floor(tempo * ppqn * 16384 / 3600) + 1
```

Measured example: FF6 106 (tempo 135, ppqn 48) → charge `0x7334 = 29492`, matching the value the driver
stores into the player object (store trace over the track arena). Each frame every live track is charged
this value; while its accumulator (initialised to the charge) is ≤0 one event word is consumed and its
`delta_q14` is added — where the delta is the gap *after* that event (§4.1 point 3). So nominal
`seconds_per_tick = 60/(tempo*ppqn)`.

The **oracle environment runs the driver's tick rounds faster than 60 Hz**. Counting the per-round charge
executions (`0x80042A14`, one per live track per round) in 8 s traces gives, for *each* of the eight
validated songs, **475 rounds over 7.598 s = 62.52 rounds/s** (e.g. FF6 106: 437 frames with 9 charges +
19 frames with 18 = 475 rounds; the same 62.5/s also appears as the "slices" field of the trace). Expected
effect: trace samples/tick = nominal × 60/62.5 = **0.96 × nominal**. Measured onset-fit ratios: **0.9606,
0.9613, 0.9591, 0.9615, 0.9605, 0.9607, 0.9609** (all songs with a usable tempo model) — a direct match to
the prediction, with median onset residual ≤0.9 ms and p95 ≤13.3 ms (≈1 frame) over 860 matched notes.
The fitted start offset is ~17,800 samples (0.404 s) on every song, which is the emulator's driver-start
delay, not part of the format.

So: **the format time law is measured and validated to sub-frame accuracy; the oracle's absolute clock is
62.5 rounds/s instead of the nominal 60 Hz, i.e. it plays ~4.2% fast.** That is an environment property of
the PSF-SPU-Player (this build calls the driver's tick routine ~62.5 times per audio second), not of the
song data; to compare a converted rendering against these traces, scale time by 60/62.5. 101a is the sole
degenerate case because it contains 106 tempo-change commands (see §7.2).

---

## 8. Anomalies, exceptions and honest oddities

Every item below is in the census output and is a real corpus property (not a parse error).

1. **FF6 107 "Edgar and Sabin"** — the only doc with `entries[1] == 8` and the only non-empty track 0:
   `0xA5` (arg = 0x5A = header tempo 90) then `0x80`. All other 159 docs have an empty one-word track 0.
2. **FF6 205 "Slam Shuffle"** — one extra `0x00200000` word after the last track's terminal `0x80`
   (otherwise the 25,032-byte tail is zero). Nothing else in either corpus has non-zero bytes after the last
   end marker. **Open** [O] whether this is a stray end-marker or a real per-sequence sentinel.
3. **Version split** — FF6 11/85 docs are sequence version `0x23` (305, 313, 316 + the eight 0x23
   "999 Unknown" files), CT 15/75. Both versions parse identically and appear in ordinary songs in both
   games; no structural difference was measurable. **Open** [O]: version-dependent command semantics.
4. **Big overlays** — FF6 315a/315b use text size `0x30000`; CT 317 and the four "To Far Away Times" alts use
   `0xA000`. Everything else uses the game's default (`0x7000` / `0x5000`). The parser keys nothing off the
   text size, so this is only a container observation.
5. **Nine FF6 "999 Unknown" docs** (1e, 20, 39, 3a, 3f, 40, 48, 49, 4a) have no `title`/`length` tags, weird
   track/bank shapes (e.g. Unknown 1e: 4 tracks, 16 bank records, 50 events; Unknown 39: 3 tracks, 55/60/24
   notes with 10,000/53,600-tick tie durations) and 8/9 are version 0x23. They look like non-song/jingle or
   debug data included in the set; they are parsed and counted like everything else but should not be used
   as representative corpus evidence.
6. **Bank-size outliers** (`bank.size − table[-1]*8`): FF6 202/203/Unknown20 = 11,568, 205 = 112;
   CT 110/114/117/202/209/220/301/303/310 = 3,328, 206 = 6,944, 211/222/305/312 = 5,552, 314 = 3,760.
   These are the docs where the `size` field is *not* `table[-1]*8` / `+96`; they are the first evidence of
   per-song shared-bank spans (§5.2). **Open** [O].
7. **Table length == bank+0xA low byte** is exact in all 160 overlay banks — but the shared `SNTp` bank in
   `ff6.psflib` does *not* follow it (28 records, `+0xA = 0x3C58`, i.e. low byte 0x58 = 88 while the bank
   slot is 0x800 bytes). Either the shared bank's table is only 88 entries and the rest of the 0x800 slot is
   something else, or the field means something subtly different there. **Open** [O]; this is the strongest
   hint that the in-lib "SNTp" bank is a different animal from the overlay banks, pending docs/102.
8. **`0x84` (1,848 FF6 / 1,865 CT) and `0x89`/`0x8A`** appear in nearly every track's setup prefix. They are
   not loops (0x84 calls the mix-update routine 0x80043CE0 and writes track+0x2A/+0x44; 0x89 sets a return
   flag; 0x8A is the default path). Their exact operand meanings are docs/102's. **P**
9. **`0x88` raw-word overlap with extension words**: count 117,407 raw vs 117,404 decoded — the extra three
   are escape-payload words whose bits decode as 0x88. Same effect for op8 0x00 etc. The semantic table
   (§4.4) is the authoritative per-opcode count.

---

## 9. Reproduction

All probes live in `scratch/psxresearch/census/`; Python is
`C:\Users\I'm Mat Man\.dsh\dsh-runtimes\dsh-primary-runtime\dependencies\python\python.exe`; run from that
directory (`cd scratch\psxresearch\census`). Fixtures are read-only; nothing outside `scratch/psxresearch/census/`
and this doc is written.

```powershell
# 1. full corpus census (prints every table in this document; --json dumps per-doc rows)
python census.py --json census.json            # ~10 s, all 160 docs   -> census_out.txt (saved copy)

# 2. independent parser checks
python diag_walk.py                            # walk/contiguity/escape checks   (85+75 docs)
python anomalies.py                            # §8 anomalies
python jumptable.py                            # 128-entry command jump table @0x8003501C
python dis_probe.py 80043944 800434f4 80043414 # loop/end handlers (capstone)
python find_timer.py ff6                       # timer search (0 sites; driver is vsync/tick-round driven)

# 3. note timeline for one song
python note_timeline.py FF6 "106 Fanfare.psf" 8

# 4. oracle traces (headless; NEVER the GUI; check Zone.Identifier first — all these exes are clean)
#    FF6: use FFAPSX\FF6\ff6.psflib next to the song copy
#    CT : use a copy of ONE of the real ct.psflib files (externals\ct_joshw or externals\ct_zophar)
$exe = 'C:\AI_Work\PSF-SPU-Player\source\build\mingw32-release\psf_spu_trace.exe'
$pc  = 'C:\AI_Work\PSF-SPU-Player\source\build\mingw32-release\ff8_pc_trace.exe'
& $exe "player\ff6\106 Fanfare.psf" "player\ff6\106.jsonl" 8
& $pc  "player\ff6\106 Fanfare.psf" "-" 8 "watch_reader.txt" "player\ff6\reader_106.txt"   # watch_reader.txt = 80043180
#    CT: songs + real ct.psflib are staged under scratch\psxresearch\census\player\ctreal\
& $exe "player\ctreal\101 Presentiment.psf" "player\ctreal\spu_101.jsonl" 8
& $pc  "player\ctreal\101 Presentiment.psf" "-" 8 "watch_reader.txt" "player\ctreal\reader_101.txt"

# 5. full validation suite used for §7 (8 songs: 5 FF6 + 3 CT)
python validate_all.py                          # -> validate_out.txt (saved copy)
#    one song at a time:
python validate_oracle.py FF6 "106 Fanfare.psf" player\ff6\reader_106.txt player\ff6\106.jsonl 8

# 6. loop-jump live evidence (§6.1): 8 s store trace over the track arena
& 'C:\AI_Work\Akao_Sequencer\scratch\psxresearch\tose_trace.exe' `
    "player\ff6\314e Dancing Mad (part 5).psf" "player\ff6\dm5_arena.txt" 8 801F5000 801F6000
#    expect stores at PC 0x8004356C (loop jump writing track+4) - 35 in 8 s for this song

# 7. bank binding evidence (§5.2): 1 s store trace over the bank-descriptor table
& 'C:\AI_Work\Akao_Sequencer\scratch\psxresearch\tose_trace.exe' `
    "player\ff6\106 Fanfare.psf" "player\ff6\fanfare_bankdesc.txt" 1 8009B8A0 8009B900

# 8. clock-rate / joint-rounds cross-checks (§7.3)
python clock_rate.py        # per-song tick-round rate from watch_charge.txt traces (all 62.52 rounds/s)
python span_ratio.py        # endpoint samples/tick ratio per validated song (0.959..0.962)
python joint_rounds.py FF6 "106 Fanfare.psf" player\ff6\reader_106.txt player\ff6\charge_106.txt 9
```

Expected counts, so a re-run can be checked: FF6 events 206,649 / notes 78,752 / commands 127,897 /
stream words 207,377 / banks 987 / loop defs 779; CT events 141,469 / notes 84,517 / commands 56,952 /
stream words 142,225 / banks 762 / loop defs 645; validation 570/570 FF6 note matches + 289/289 CT note
matches, 0 missing, 0 extra, max pitch error 0.021 semitone, onset-fit ratio 0.9591–0.9615, median onset
residual ≤0.9 ms, max 13.3 ms.

---

## 10. Status against the task (measured / inferred / open)

**Measured [M]:**
* Parser for descriptor + SNTp bank + sequence + per-track 32-bit event words over all 85+75 documents, no
  error paths; bank/table/sequence geometry equations of §2 hold for all 160.
* Full raw-bitfield and semantic opcode census per corpus (§4), note/velocity/duration distributions (§4.3),
  bank-record field distributions (§5.1).
* Structural identity FF6 vs CT: same layout everywhere; the differences are values/usage only (§3).
* Loops: `0x90..0x97` loop-start + `0x85` loop-jump semantics from the driver, static counts and slot/repeat
  distributions for both corpora, 0 orphan jumps, and live-loop-jump evidence from the arena store trace.
* Legato/tie census (audible-onset convention, identical to docs/102 §7.2): 7.4% (FF6) / 13.6% (CT) of
  within-track note transitions have a true duration overlap, 59.8% / 47.2% are exact butt joints, and
  32.8% / 39.2% have a rest gap; 10/42 long-hold tie notes. (The earlier 19.7%/24.9% figures from the
  superseded delta-before convention are retracted; see §6.2.)
* Oracle validation: 8 songs (5 FF6 + 3 CT, exceeding the 3+3 asked for), 859/859 decoded notes matched
  1:1 in order with 0 missing / 0 extra keyons, pitch ratio exact to ≤0.021 semitone, velocity/volume
  monotone-positive. CT validated against the **real** ct.psflib.
* Timing law: event delta = gap **after** the event (corrected mid-validation; §4.1 point 3);
  charge = `floor(tempo*ppqn*16384/3600)+1` Q14 per frame, verified against the value the driver stores.
  Onset timing against the oracle is sub-frame: samples/tick = 0.9591–0.9615 × nominal, median residual
  ≤0.9 ms, p95 ≤13.3 ms over 860 matched notes. The oracle environment runs tick rounds at 62.52/s rather
  than 60/s (measured), so absolute oracle time is ~4.2% fast — an environment property, documented.

**Inferred / provisional [P] (docs/102 owns the final semantics):**
* Names for `0x81/0x83/0x84/0x87/0x89/0x8A/0xA1/0xA2/A3/A4/A5/0xB0..`, the volume/pan/ADSR field semantics,
  and the "reverb-send" meaning of record +14 bit 2.
* `0x88` = continuous pitch/detune value (strongly supported by the ramp structure and count, but the
  handler-level proof is docs/102).
* Sample addressing `0x1010 + u16table[id]*8` (SPU address from the upload routine; the note-on arithmetic
  is measured, the SPU-geography claim is not).

**Open [O]:**
* What `bank.size` measures and which shared-bank span each song's table references (§5.2, §8.6).
* Whether sequence version 0x23 has any semantic difference from 0x22 (§3).
* How the driver's voice allocation interacts with the encoded legato overlaps (does it re-key the same
  voice early, or sound them together) — the data overlap is measured, the audible result is docs/102's.
* The shared in-lib SNTp bank's internal role and the meaning of its own +0xA low byte (§8.7).
* Whether the retail FF6 and CT drivers are the same binary (data-format identity is measured; binary
  identity is not, because `ff6.psflib` is a re-host — see docs/105 §5.3).
