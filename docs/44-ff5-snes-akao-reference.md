# AKAO SNES V3 (Final Fantasy V) — verified reference

> **2026-12-20 capability audit:** this is an earlier round's record. Statements about a driver having no output writer (FF8/FF9, FF4-6/SNES, N64, GC, IT, FFX, ...) describe that round, not today: 22 output writers are registered (19 writable, 3 read-only). The current state is `docs/247-effects-destination-capability-audit.md`.

**Status: research round 1 complete for everything that does not need an executing driver.** Every claim
below is tagged with the evidence that supports it, and each section names the measurement that produced it.

**The one blocking dependency is named up front:** the `.spc` snapshots cannot carry the driver to playback,
because the driver's init waits on a handshake from the main CPU that a snapshot does not contain (§5.1).
**Four open items sit behind that single trace** — the modulation measurements, the duration-ordering test,
the tie-versus-rest question, and where `FA`/`F9` land. Everything else in this document is closed, and
§7.2 lists explicitly which claims nobody has attacked.

**The reference is the argument, not the conclusion.** Fourteen claims were corrected or refuted during this
round, six of them by the agent who made them, and each correction is recorded in place beside the fact it
replaced. §5A collects the eight checks that looked like proof and were not, because that list is the part
most likely to save a future round real time.

Companion documents, in the order they should be read:

| document | what it establishes |
|---|---|
| [24-ff4-snes-akao-reference.md](24-ff4-snes-akao-reference.md) | AKAO SNES **V1** (FF4/FF2us). The method this document follows, and the version FF5 must be compared against. |
| [27-ff4-volume-envelopes.md](27-ff4-volume-envelopes.md) | FF4's two envelope mechanisms — hardware GAIN and a software level-program table. |
| [31-ff4-per-channel-echo.md](31-ff4-per-channel-echo.md) | FF4's per-channel echo, and the converter defect a global echo boolean caused. |
| [32-master-modulation-table.md](32-master-modulation-table.md) | The cross-system modulator schema (17 fields, physical units). §5.1 records why the FF5 row is not yet measurable and exactly what would fill it. |
| [43-nes-vibrato-specification.md](43-nes-vibrato-specification.md) | The NES vibrato specification, for the pre-AKAO comparison. |

**Why FF5 and not FF6.** VGMTrans classifies the SNES AKAO drivers into four versions:
V1 = FF4, V2 = Romancing SaGa, **V3 = FF5**, V4 = Romancing SaGa 2 / FF6 / Chrono Trigger and others.
FF5 is therefore the last version *before* the one that added the features the user remembers from FF6,
which makes it the version that answers the question "what did the driver do before it could do that?".

---

## Contents

- [1. The fixture set](#1-the-fixture-set)
- [2. File and memory layout](#2-file-and-memory-layout)
- [3. Command set](#3-command-set)
- [4. The slur question — ANSWERED](#4-the-slur-question-answered)
- [5. Effects](#5-effects)
- [5A. Method lessons — checks that looked like proof and were not](#5a-method-lessons-checks-that-looked-like-proof-and-were-not)
- [6. Instruments, samples and song naming](#6-instruments-samples-and-song-naming)
- [7. How this was verified](#7-how-this-was-verified)
- [8. Open questions](#8-open-questions)
- [9. Round record — 2026-10-13 (accuracy round: tuning, loops, sequences)](#9-round-record-2026-10-13-accuracy-round-tuning-loops-sequences)
- [10. Round record — 2026-10-13/14 (loops measured and fixed; the whole game library; what is still open)](#10-round-record-2026-10-1314-loops-measured-and-fixed-the-whole-game-library-what-is-still-open)
- [11. Round record — 2026-10-13/14, round 2 (the defects the user names by song)](#11-round-record-2026-10-1314-round-2-the-defects-the-user-names-by-song)
- [12. Round record — 2026-10-14 (the loop-clicking complaint: the seam is real, and three of its rows were never loops)](#12-round-record-2026-10-14-the-loop-clicking-complaint-the-seam-is-real-and-three-of-its-rows-were-never-loops)
- [13. Round record — 2026-10-14/15 (FF5's reverb was DRY, and the reason was a split path)](#13-round-record-2026-10-1415-ff5s-reverb-was-dry-and-the-reason-was-a-split-path)
- [14. Round record — 2026-10-17 (the six song defects, and the jump base that was in the header all along)](#14-round-record-2026-10-17-the-six-song-defects-and-the-jump-base-that-was-in-the-header-all-along)

## 1. The fixture set

| what | file | size | identity |
|---|---|---|---|
| ROM | `FF5SNES/Final Fantasy V (Japan).sfc` | 2,097,152 B | SHA-1 `e937b54fff99838e2e853697e4f559359aa91fd6`, MD5 `d69b2115e17d1cf2cb3590d3f75febb9` |
| snapshots | `FF5SNES/*.spc` | 68 files | AKAO SNES V3, xid6-tagged |

**[V] The ROM has no copier header, and it is HiROM — not LoROM.** The file is exactly `0x200000`
bytes, its internal header sits at file offset `0xFFC0` and reads `FINAL FANTASY 5`, and its checksum pair
is `0x8382` / complement `0x8483` (a valid pair). The map-mode byte at `0xFFD5` is `$21`, which is HiROM;
an earlier draft of this document called the cart LoROM, which would have made the ROM→SNES formula wrong.
The correct conversion for a file offset is
`((f >> 16) & 0xFF) << 16 | (f & 0xFFFF)`. Because **file offset equals ROM offset**, no arithmetic should
ever subtract 512 from an address in this document. *(Measured on the file itself. An earlier draft claimed
a 512-byte header; that came from a directory listing that included the FF4 ROM, and the LoROM label was a
second, separate error in the same table.)*

**[V] The `.spc` files are SPC700 Sound File v0.30 snapshots** with an `xid6` metadata chunk appended
at the end of the file. Three size classes exist: **51 files at 66,156 bytes, 16 at 66,148, and one at
65,920.** The 8-byte difference lies inside the ID666 text tag and does not touch ARAM or the DSP
block. *(Independently derived by the verification task and reproduced here.)*

**[V] One fixture is not an FF5 song.** `ff6FierceBattle_ff5.spc` is an FF6 driver song dumped under an
FF5 filename: it is the only file with no ID666 tag, it is 236 bytes shorter than the rest, and its load
PC (`$0E37`) is not an FF5 entry point. **It is excluded from every FF5-wide claim in this document**,
and any count of "FF5 songs" here means **67**, not 68.

---

## 2. File and memory layout

### 2.1 `.spc` field offsets

| field | file offset | notes |
|---|---|---|
| ARAM (64 KiB) | `0x100` | the sequence, the samples, the driver |
| DSP registers (128 B) | `0x10100` | the driver's *actual* echo and volume configuration |
| `xid6` metadata | end of file | tagged; begins with `xid6` (`0x78696436`) |

**[V] The register block is one byte later than the layout usually published, and the reason is visible in
the file's own signature.** Bytes `0x1E`–`0x20` are literally `2E 33 30` = `".30"` (the `v0.30` of the
signature), `0x21`–`0x23` are `1A 1A 1A`, and **`0x24` is `$1E` in all 68 files — the version-minor byte,
not the ID666 flag.** That pushes the register block one byte along:

```
0x24  version minor ($1E)
0x25-0x26  PC, little-endian
0x27  A      0x28  X      0x29  Y      0x2A  PSW      0x2B  SP
0x2E  the song title
```

The corroboration does **not** depend on the PC: under this layout `SP` reads `$FF`, `$FD` or `$FB` —
which is what a stack pointer looks like — whereas under the published layout `SP` would be `$00` in all
68 files. Anyone reading `A` or `X` from `0x28` gets the wrong byte.

**[V] The program counter is therefore:**

```
pc = raw[0x25] | (raw[0x26] << 8)     ->  $02A1 in 61 of 68 files
```

Reading `LE16 @0x26` instead yields `0x8002`, `0x0202`, `0x4002` … — the PC's low byte leaked into the
high half — and **0 of 68** files read `$02A1` that way. *(Derived three times independently — by the
Lead, by the verification task, and by the bank task — which is why the layout above is stated with its
structural reason and not merely as an offset.)*

**[V] The ID666-present flag at `0x23` is `0x1A` in all 68 files, including the one with no tag.** Tag
presence is derivable only from the file size, not from that byte.

**[V] The seven files whose load PC is not `$02A1`:**

| file | PC | file | PC |
|---|---|---|---|
| 121 Royal Palace | `$0E63` | 227 Piano Lesson 2 | `$02DB` |
| 123 Run! | `$13D3` | 233 Piano Lesson 8 | `$038E` |
| 209 Waltz Suomi | `$13D3` | `ff6FierceBattle_ff5` | `$0E37` |
| 226 Piano Lesson 1 | `$0385` | | |

A decoder or tracer calibrated only on the common case will mis-handle these seven; they are the
natural trap for this fixture set and are listed so that a later reader can test against them.

### 2.2 Which ARAM is the driver, and which is the song

**[V] ARAM `$0200`–`$30FF` is byte-identical across all 68 files.** Everything that differs between two
snapshots lies outside it — but that coarse statement is not precise enough to be safe, and the precise
version is more useful. Comparing all 68 ARAM images byte by byte over the full 64 KiB:

> **42,672 bytes differ somewhere; 22,864 are identical in every song.**

The identical bytes form contiguous blocks, and the differing bytes form a different set of blocks. This
is the map that says where a driver table can be and where a song can be:

| ARAM range | status |
|---|---|
| `$0002`–`$001B`, `$0024`–`$002F`, `$003C`–`$004B`, `$0057`–`$006B`, `$0074`–`$007B`, `$0083`–`$008B`, `$00DA`–`$00ED`, `$010E`–`$011F`, `$012F`–`$013F`, `$014F`–`$01FE` | **varies** — the driver's zero page (variables) |
| `$01FF`–`$19EF` (6,129 bytes) | **CONSTANT** — the driver: code and static tables |
| `$19F0`–`$19FF` (16 bytes) | **varies** — see below |
| `$1A10`–`$1A52`, `$1A54`–`$1A7F`, `$1A90`–`$1ABF`, `$1ACD`–`$1AFF` | **varies** |
| `$1B20`–`$2FB8` (5,273 bytes) | **varies** — the largest non-sample block |
| `$2FC2`–`$30AD` (236 bytes) | **varies** |
| `$30AE`–`$4916` (6,249 bytes) | **CONSTANT** |
| `$4917`–`$D1FF` (35,049 bytes) | **varies** — sample / BRR data |
| `$D200`–`$FA00` (10,241 bytes) | **CONSTANT** |
| `$FA01`–`$FFFF` | **varies** — the SPC700 stack page |

*(73 isolated single-byte differences also exist, inside the zero page and the `$1A00`–`$1B00` and
`$FA00` areas. They are listed in `scratch/ff5/probe_diff.py`'s output rather than here.)*

**Two traps fall directly out of this table, and both cost time before they were caught:**

1. **A sub-range of a varying region can be constant, and that makes a wrong claim look confirmed.**
   `$2C00`–`$2C7F` is byte-identical across songs — but `$2C00` sits inside the *varying* range
   `$1B20`–`$2FB8`. Checking five songs and finding `$2C00` constant is not evidence that `$2C00` is a
   shared table; only the 68-file comparison is. An earlier draft of this document came close to
   publishing `$2C00` as the song header on five songs' evidence. **Do not generalise a constant
   sub-range to the region containing it.**
2. **`$19F0`–`$19FF` is per-song while the six kilobytes before it are not.** Sixteen per-song bytes
   immediately following the driver's static tables is exactly the shape of a per-song header — and
   sixteen bytes is eight little-endian `u16`, which is precisely FF4's header size. This is stated as a
   **hypothesis to be tested**, not a finding: if those eight words are track pointers they must land
   inside the sequence region and every track must decode to a terminator. §3 will confirm or kill it.

**[V] The ROM image is copied into ARAM in independent chunks, each with its own base.** Matching all
256 ARAM pages against the ROM:

| ARAM range | ROM source | what it is |
|---|---|---|
| `$0000`–`$18FF` | ROM `0x4044F + addr` | the driver: code and static tables |
| `$1900`–`$1BFF` | *(not in the ROM)* | runtime-built: the sample directory and the driver's working tables |
| `$1C00`–`$20FF` | ROM `0x5C9EA + addr` | per-song |
| `$2C00`–`$47FF` | ROM `0x3F397 + addr` | per-song |
| `$4A00`–`$72FF`, `$7300`–`$77FF`, `$7900`–`$7BFF`, `$7D00`–`$80FF` | four further independent chunks | sample / BRR data |

Two consequences worth stating plainly:

1. **The driver formula is `ROM offset = 0x4044F + ARAM address`**, verified page by page from
   `$0200` upward. It applies to the driver, not to song data.
2. **`$0000`–`$01FF` and `$1900`–`$1BFF` do not exist in the ROM at all.** They are built at runtime.
   A per-song preset table that the driver constructs at load time therefore cannot be found by
   searching the ROM, and a search that comes up empty is evidence about *where the table lives*, not
   evidence that the search was careless.

### 2.3 The sample directory at ARAM `$1B00`

**[V] DSP `DIR` (`$5D`) is `$1B` in all 68 files**, so the hardware's sample directory is at ARAM
`$1B00`. It is a table of 4-byte entries — `(start, loop)` as two little-endian `u16`s:

| entry | start | loop | | entry | start | loop |
|---|---|---|---|---|---|---|
| 0 | `$4800` | `$4800` | | 32 | `$A167` | `$A5F0` |
| 1 | `$4824` | `$4824` | | 33 | `$A734` | `$A986` |
| 2 | `$4848` | `$4848` | | 34 | `$A9AA` | `$ACF8` |
| 3 | `$486C` | `$4887` | | 35 | `$490E` | `$4D58` |
| 4 | `$48AB` | `$48C6` | | 36 | `$4E9C` | `$5793` |
| 5 | `$48D8` | `$48D8` | | 37 | `$8FD3` | `$A167` |
| 6 | `$48EA` | `$48EA` | | 38 | `$92EB` | `$A47F` |
| 7 | `$48FC` | `$48FC` | | 39 | `$7C6B` | `$86F7` |
| 8–31 | `$FFFF` | `$FFFF` (empty) | | 40 | `$AA4C` | `$BBE0` |
| | | | | 41 | `$C651` | `$CC0C` |

**Entries 32–41 are PER-SONG** (`218 The Silent Beyond`'s values above), and there are exactly ten of
them — one per instrument the song loads.

Three things follow, and all three are traps:

* Entries **0–7 are resident** (present in every song), **8–31 are empty**, and **32 onward are the
  per-song instruments**. A song's instrument `SRCN`s are therefore expected in the `$20`s, not `0`–`9`.
* `$1B80` is **not a second table** — it is entry 32 of this one (`$1B00 + 32 × 4`). Reading it as its
  own table is the same defect docs/24 §4.0 records for FF4, where reading one table at another
  table's stride shipped as a bug.
* Entry 0 is **used** in FF5, where FF4's was unused, and several entries have `loop == start`, which
  is how this format spells "this sample does not loop".

> **A correction is recorded here deliberately, and it had to be applied TWICE.** The first draft of this
> section listed the directory as `$4800 $4824 $486C $4887 $48AB $48C6 $48D8 $48EA $48FC` — it walked 4
> bytes but reported every other entry, silently dropping `$4848` and duplicating later entries. That was
> fixed **for entries 0–7 only**: the per-song half kept the same defect, listing `$490E $4B60 $4B84 …`,
> which is `[start32, loop32, start33, loop33, …]` read as if it were one entry per value. The table above
> now gives the measured `(start, loop)` **pairs** for both halves.
>
> **The general lesson, and it is the third time this exact shape has appeared: a column that "looks like
> a list of addresses" can be the interleaved fields of a record.** Any table of a 4-byte-stride structure
> must be printed as a table of *records*, not of fields.

### 2.4 The song header is the zero page — not a block, and not FF4's shape

**[V] FF5 does not use FF4's "eight u16 track pointers at ARAM `$2000`" layout.** Two independent
refutations:

* From the ARAM side, many songs are byte-identical across the whole eight-word sequence at `$2000` —
  107 The Battle / 108 Victory's Fanfare / 109 Requiem are word-identical, as are 104 / 105 / 111 /
  117 / 122 / 126 / 129 / 226 / 229 / 230. Songs cannot share a header.
* From the ROM side, a 128-byte window taken from ARAM `$2040` matched the **same** ROM offset
  (`0x67AA3`) for **eighteen** different songs. Only shared content can do that.

So `$2000` is common copied data — specifically it sits inside the **resident sample area** the driver
shares between songs. **Any decoder that assumes FF4's header shape here will produce garbage that looks
plausible**, which is why this negative result is stated at this length.

**[V] The actual header is the SPC700 zero page — but not at the addresses an earlier draft named.**
The track stream pointers are **`dp $0C + 2t` for `t = 0…7`**, proved by the command interpreter at ARAM
`$05A7`: `MOV A,$0C+X / MOV Y,$0D+X / MOVW $2C,YA`, with `X = 2t` (the tick loop does `INC X; INC X`).

**[V] All eight pointers resolve to ONE base per song**, which is the test that discriminates:

| song | the eight pointers (`dp $0C`, `$0E`, … `$1A`) | implied base |
|---|---|---|
| 101 Ahead on our Way | `$1C29 $1CC7 $1D4E $1E41 $1EC5 $1FA8 $1FD9 $2091` | **all eight → `0x5C9EA`** |
| 218 The Silent Beyond | `$1C2F $1D8B $1EB9 $1FF9 $2173 $221F $22E3 $235A` | **all eight → `0x10AC02`** |

Each song's sequence is therefore a **single copied ROM chunk**, and the pointer array is real.

> **Correction, recorded in place, and the falsification is the cleanest in this round because it needs
> no ROM at all.** An earlier draft said the header was `dp $5E`, `$60`, `$62`, `$64`, `$66`, `$68`, `$6A`
> and `dp $DC`, and that the pointers implied two ROM bases.
>
> **The shift test, on the values alone.** For song 218 those addresses are `$2207`, `$2209`, `$220A`,
> `$220D` — and the bytes at each are **one stream read at four offsets**:
>
> ```
> $2207: fe be f1 fa ec cd d2 32 d4 73 ea 24 eb 06 ee 09
> $2209:       f1 fa ec cd d2 32 d4 73 ea 24 eb 06 ee 09 d7 0c
> $220A:          fa ec cd d2 32 d4 73 ea 24 eb 06 ee 09 d7 0c 14
> $220D:                d2 32 d4 73 ea 24 eb 06 ee 09 d7 0c 14 c3 e2 f0
> ```
>
> **Four "track pointers" landing within 6 bytes of one another, reading one stream at four offsets,
> cannot be four track starts.** The second group (`$2411`/`$2415`/`$2419`/`$241D`) is the same shape, and
> the sorted gaps across both groups are `[2, 1, 3, 516, 4, 4, 4]` — **six gaps under 16 bytes.** That is
> arithmetic on the values; it needs nothing from the ROM.
>
> **The real header passes the same test.** `dp $0C + 2t` for `t = 0…7` gives, for song 218, `$1C2F`,
> `$1D8B`, `$1EB9`, `$1FF9`, `$2173`, `$221F`, `$22E3`, `$235A` — **minimum gap 119 bytes**, contents are
> real streams (`c3 c3 c3 c3…`, `d2 4b d4 6e f0 01…`, `f1 c3 c3 c3 c3 e4 06…`). Across all 68 songs with a
> 48-byte window: **33 of 68 songs have all eight pointers implying the same base, versus 1 of 68 for the
> old cluster.** And **four of the twelve values I originally found were right** — `dp $14`/`$16`/`$18`/`$1A`
> are exactly entries 4–7 of the real header — which is precisely why the mistake was convincing: the
> reasoning that produced it could not distinguish a real pointer from an interior address.
>
> **Why the base test could not have caught this** — and this correction is the verifier's own, against
> their own finding: **a window taken from *any* address inside a chunk copied from ROM matches at that
> chunk's base.** So the base test does not test pointer-ness at all; it tests "is this address inside a
> copied region", which is true for most of the song area. Their "two bases, one per voice group, two
> separately copied things" was built on the same false premise and is withdrawn: those are two interior
> regions of one song's data, not two pointer sets. See §5A.6.

**The first track pointer gives each song its own identity in the ROM**, which is the route to the ROM's
numbering (§6):

| song | dp `$14` | ROM address | | song | dp `$14` | ROM address |
|---|---|---|---|---|---|---|
| 101 Ahead on our Way | `$1EC5` | `0x5E8AF` | | 105 Lenna's Theme | `$1D3F` | `0x62703` |
| 102 A Presentiment | `$206E` | `0x5F624` | | 106 Fate in Haze | `$1F0C` | `0x60A5C` |
| 103 Four Valiant Hearts | `$1F60` | `0x67BC3` | | 107 The Battle | `$1F07` | `0x6C33B` |
| 104 Hurry! Hurry! | `$1ECE` | `0x6A773` | | 108 Victory's Fanfare | `$1DBF` | `0x62A3E` |

### 2.5 The ARAM layout, assembled

Combining §2.2, §2.3 and §2.4, every region of the 64 KiB now has a name and an evidence tag:

| ARAM range | what it is | evidence |
|---|---|---|
| `$0000`–`$00FF` | driver variables **and the per-track sequence pointers** | [V] pointers resolve to one ROM base |
| `$0100`–`$19EF` | driver code and static tables | [V] constant across all 68 files |
| `$1900`–`$190F` | 16 bytes of `(lo, hi)` pairs where `lo == -hi`; unidentified | [V] present; purpose [U] |
| `$190F`–`$192F` | four 8-byte FIR echo presets | [V] constant; sets 1–3 identical to FF4's |
| `$192F`–`$193D` | the note-duration table (§3.1) | [V] |
| `$1A00`–`$1A10` | the 8-entry tuning table, `E0 A0` ×4 then `00 00` then `E0 A0` ×3 | [V] **constant in all 68** |
| `$1A10`–`$1A40` | `$FF` fill | [V] |
| `$1A40`–`$1A58` | per-song populated block | [V] varies |
| `$1B00`–`$1B80` | resident sample directory, 4-byte `(start, loop)` entries | [V] |
| `$1B80`–`$1C00` | per-song sample directory entries | [V] e.g. song 218 entry 32 = `$A167`/`$A5F0` |
| `$1C00`–`$2400` (approx.) | **the sequence data**, copied from the ROM at a per-song base | [V] |
| `$2400`–`$2FB8` | further sequence data, a second ROM chunk | [V] |
| `$30AE`–`$4916` | constant; driver tables and the tail of the copied image | [V] |
| `$4917`–`$D1FF` | sample / BRR data | [V] varies per song |
| `$D200`–`$FA00` | constant | [V] |
| `$FA00`–`$FFFF` | the SPC700 stack page (the driver loads most snapshots with `SP = $FF`) | [V] |

The two `[U]` rows are honest gaps, not oversights: `$1900`'s pair table and `$1A00`'s value table were
both found by structure, and neither has been tied to a use yet.

---

## 3. Command set

**[V] The command set is established from the driver's own dispatch tables.** All 46 commands `$D2`–`$FF`
have a resolved handler inside `$0200`–`$18FF` and an operand width taken from the driver's own 46-byte
table; `$00`–`$D1` is note/rest/tie over the 15-entry duration table of §3.1. The mechanisms are §3.3
(dispatch), §3.4 (tempo), §3.5 (pitch) and §3.6 (the DSP mirror). The per-command semantics are recorded
against the effects they belong to in §4 and §5 rather than duplicated here.

Reference point for comparison: docs/24 §2 lists FF4 (V1). VGMTrans's V3 branch maps notes `$00`–`$D1` and
commands `$D2`–`$FF` at the same boundary as V1 but with a different assignment, and **the driver's own
tables confirm most of it while the note-index assignment is the notable difference** — §3.2.

### 3.1 The note-duration table, located and read

**[V] FF5's note-duration table is at ARAM `$192F`:**

```
$192F: C0 90 60 40 48 30 20 24 18 10 0C 08 06 04 03
     = 192 144 96 64 72 48 32 36 24 16 12 8 6 4 3   ticks at PPQN 48
```

It sits in the constant block `$0100`–`$19EF`, so it is driver data present in every snapshot, and it is
present verbatim and uniquely in the ROM at file offset `0x41D7E` (= `0x4044F + 0x192F`).

> **The base address here was wrong by one in an earlier draft, and the way it was caught is worth
> keeping.** The Lead read the table at `$1930` — where the bytes `C0 90 60 …` visibly begin — and verified
> it by matching the 15 values against a reference implementation, which passed. The disassembly then
> showed the driver fetching it with `MOV A,$192F+Y`, `Y = 0..14`, and `$192E` turned out to be `$EB`, the
> tail of the preceding `MOV Y,#$C0` instruction. **A value-level match can confirm a table's contents
> while leaving its base address wrong by one**, because the reference you are matching against also
> quotes values and not addresses. The address has to come from the code that indexes it.

**The address and the width are confirmed from the code, not from the values `[V]`:**

```
$03EA  68 D2      CMP A,#$D2        ; $D2-$FF is a command
$03EC  90 05      BCC $03F3         ; $00-$D1 is a note -> take the branch
$03F3  8D 00      MOV Y,#$00        ; Y := 0, so YA := the note opcode
$03F5  CD 0F      MOV X,#$0F        ; X := 15, the divisor
$03F7  9E         DIV YA,X          ; A := op/15 (note index), Y := op%15 (duration index)
$03F8  F8 05      MOV X,$05         ; X := dp[$05]   (restores the voice index)
$03FA  F6 2F 19   MOV A,!$192F+Y    ; <== THE TABLE, indexed by op%15
$03FD  D4 3C      MOV $3C+X,A       ; the note's duration, per voice
```

The address comes from the instruction operand; the width from the index range (`op % 15` → 0..14 → 15
entries → `$192F`–`$193D`). Two structural checks agree that `$192F` is the start and not a mid-table
offset: the 15 bytes form a run ending in 3, and they are immediately followed at `$193E` by a clean `u16`
pointer table (`$195E $1969 $1974 $1982 …`), a natural boundary — whereas the 15 bytes from `$1930` would
end at `$193E` on `$5E` = 94, which is not a note length.

**[?] An anomaly: FF5's ladder is not monotone, and the duration index mapping is therefore UNVERIFIED.**

```
FF4:  C0 90 60 48 40 30 24 20 18 …   = 192 144 96 72 64 48 36 32 24 …   monotone non-increasing
FF5:  C0 90 60 40 48 30 20 24 18 …   = 192 144 96 64 72 48 32 36 24 …   ASCENDS at 64→72 and 32→36
```

The two ladders differ at indices 3/4 and 6/7 — two adjacent pairs swapped — and the swap makes FF5's
ascend. A duration ladder that gets *longer* as the index rises is musically odd, so **the 15 entries
should not be assumed to be ordered by duration class.** What would settle it is a trace of one note's tick
span compared against `$192F[op % 15]`. Until then the mapping is flagged; note that the *values* are
measured, it is the *ordering assumption* that is not.

**It is not FF4's table, and that is now confirmed from FF4's own bytes rather than from a document.** The
Same arithmetic, same `durIndex`, same single-byte table read — **so the non-monotonicity is in the DATA,
not in the indexing**, which rules out the second alternative of "maybe FF5 indexes it differently". FF5
kept the index structure and reordered two pairs, so `durIndex` 4 is *longer* than 3 and 7 longer than 6.
**Either the composer worked with a deliberately reordered ladder, or the ladder is not ordered by duration
at all and the classes mean something else** — that is now the single live hypothesis, and the span trace
of one note's ticks against `$192F[op % 15]` would settle it. See Q-10.

### 3.2 Note, rest and tie — and the note-index assignment is inverted from FF4

**[V] The note decode** is at ARAM `$03F3`: `MOV Y,#$00 / MOV X,#$0F / DIV`, so
`noteIndex = opcode / 15` lands in `A` and `durIndex = opcode % 15` lands in **`Y`** (the SPC700's `DIV`
leaves the remainder in `Y`). The duration is then fetched with `MOV A,$192F+Y`.

**[V] The tie/rest assignment is the opposite of FF4's:**

| range | meaning | index |
|---|---|---|
| `$00`–`$B3` | notes | 0–11 |
| `$B4`–`$C2` | index 12 — **the class the `$00CF` bitmap marks**, i.e. the held note | 12 |
| `$C3`–`$D1` | index 13 — **returns with no note** | 13 |

**[V] The two ranges and their indices are certain** — `noteIndex = opcode / 15` puts `$B4`–`$C2` at 12 and
`$C3`–`$D1` at 13, and the split at ARAM `$0402` (`CMP $04,#$B4 / BCC …`, then `CMP $04,#$C3 / BCS …`,
else `JMP $04BF`) assigns them different paths. **[V] And that index 12 is the class the `$00CF` bitmap
marks** — the prescan's actual write value has been observed live (§5.1.2).

**[?] What is NOT certain is which WORD to attach to each range.** FF4 has these the other way round
(docs/24 §3 records rest at 12 and tie at 13 for V1), and VGMTrans's V3 constants say FF5 swapped them.
The working conclusion is **12 = TIE, 13 = REST**, on the structural argument in §4.1 — but it is a
conclusion, not an observation, and **the document deliberately does not tag it `[V]`.** An earlier
revision of this table did, which contradicted §4.1's `[?]` about the same fact; **this is the corrected,
single-answer version.** The implementation consequence is in §3.2.1.

**Carrying FF4's assignment into FF5 swaps every rest and tie in the score**, which is exactly the class of
defect docs/24 §7 was written to record — so whichever way the label falls, the two games must not share
one constant.

#### 3.2.1 One place, not two: how the implementation must carry this

**There must be exactly ONE named assumption in the codebase about which index is the tie.** The decoder
exposes it as a single documented constant (`kFf5Index12IsTie`), and the converter reads it rather than
deciding again. If the trace ever lands and flips the reading, **one line changes and nothing else does.**

Two consequences a caller must respect, because they are the difference between a working decoder and a
plausible-looking wrong one:

* **The verified behaviour is separate from the label.** What is `[V]` is that the class the bitmap marks
  **suppresses that voice's key-off** — `ff5SuppressesKeyOff()`. What is `[?]` is what to call it. A model
  can implement the behaviour with confidence while the naming stays provisional, and that is the right
  split: the behaviour is what the music does, the name is what we call it.
* **A `[V]`-tagged *mechanism* must not be read as a `[V]`-tagged *classification*.** That distinction is
  why §3.2 and §4.1 disagreed in an earlier revision, and it is the single most likely way for a wrong
  rest/tie split to ship again.

### 3.3 The dispatch mechanism

**[V] The command dispatch is the same shape as FF4's, at different addresses.**

| what | FF5 | FF4 (docs/24 §1.2) |
|---|---|---|
| handler table | ARAM `$182B`, 46 × `u16` | `$17ED`/`$17EE` |
| operand-length table | ARAM `$1887`, 46 bytes | `$1849`, 48 bytes |
| CPU-command table | ARAM `$181B`, 8 × `u16` (`$134D $133B $1323 $1305 $134D $134D $134D $135A`), dispatched at `$12DB` on `$F5 & 7` | — |
| dispatch code | ARAM `$0588` | ARAM `$0C71` |
| operand fetch | ARAM `$059C` | ARAM `$0C85` |

The dispatch at `$0588` is
`SBC A,#$D2 / ASL A / MOV Y,A / MOV A,$182C+Y / PUSH A / MOV A,$182B+Y / PUSH A / MOV A,Y / LSR A / MOV Y,A / MOV A,$1887+Y`
— that is, `index = cmd − $D2`, handler address pushed high-then-low, and the operand count read from the
length table. All 46 handler addresses resolve inside `$0200`–`$18FF`. **[V]**

Two independent checks make this more than a reading:

* **The length table is a byte-for-byte match for VGMTrans's `FF5_VCMD_LEN_TABLE`** (`AkaoSnesScanner.cpp`),
  and an exact search for those 46 bytes over `$0200`–`$30FF` returns **exactly one hit**. A 46-byte
  sequence matching by coincidence is not a realistic possibility, and the hit being unique rules out a
  second, similar table.
* **Every handler address lands inside the driver region**, which a wrong index base or a wrong stride
  would not survive.

**[V] The decode closes, and it is hash-comparable.** It is reached by `JMP $0FFE` from `$0D87`:

```
$0FFE  C8 F0     CMP X,#$F0
$1000  B0 04     BCS $1006        ; X >= $F0  -> dispatch
$1002  C8 90     CMP X,#$90
$1004  B0 0D     BCS $1013        ; $90 <= X < $F0  -> RET, NO dispatch
$1006  7D        MOV A,X
$1007  28 1F     AND A,#$1F       ; index = X & $1F   (32 values)
$1009  1C        ASL A            ; x2 -> the 2-byte stride
$100A  FD        MOV Y,A
$100B  F6 B6 18  MOV A,!$18B6+Y   ; HIGH byte  (the arrays are split)
$100E  2D        PUSH A
$100F  F6 B5 18  MOV A,!$18B5+Y   ; LOW byte
$1012  2D        PUSH A
$1013  6F        RET              ; RET into the pushed address = dispatch
```

**The index arithmetic is `Y = (X & $1F) << 1`, and the extent is now explained rather than asserted:
32 entries × 2 bytes = 64 bytes = `$18B5`–`$18F4`, ending exactly where the pitch table begins at `$18F5`**
— the byte the `AND #$1F` and `ASL` predict. There is also a real range guard: command values in
`[$90, $F0)` return **without** dispatching, so those are deliberately ignored.

**Where `X` comes from is the part that was missing:**

```
$0D70  BA F4     MOVW YA,$F4     ; read the IPL port pair ($F4/$F5)
$0D72  DA C1     MOVW $C1,YA
$0D74  C4 F4     MOV $F4,A       ; handshake
$0D76  64 F4     CMP A,$F4
$0D78  F0 FC     BEQ $0D76       ; spin until the other side answers
$0D7A  5D        MOV X,A         ; <== X := THE BYTE RECEIVED FROM THE CPU
$0D7B  10 0D     BPL $0D8A       ; bit 7 clear -> another path
$0D7D  C8 FE     CMP X,#$FE
$0D7F  D0 03     BNE $0D84
$0D81  5F DB 12  JMP !$12DB      ; $FE -> the $181B CPU-command table
$0D84  8F 00 F4  MOV $00,#$F4
$0D87  5F FE 0F  JMP !$0FFE      ; <== otherwise the $18B5 table
```

**So `$18B5` is indexed by a byte the CPU sends over the IPL ports — not by any value the driver sets.**
That is why no static index instruction could be found: **there isn't one.** It also explains the four
`$1327` repeats that never fitted a voice-group reading — the table maps *port-command values mod 32* to
handlers, so several distinct commands deliberately share a handler.

**And it names a dispatch route this document's model was missing.** There are at least **three** distinct
ways into the driver's command families: the sequence commands `$D2`–`$FF` (§3.3), the `$181B` CPU-command
table reached when the port byte is `$FE` (index `$F5 & 7`), and the `$18B5` port-command dispatcher for
everything else in `[$F0, $FF]` plus `$00`–`$1F`. **"The sequence drives everything" is incomplete.**

> **[?] What this does NOT give.** Because the index is a runtime port value, **static analysis cannot
> enumerate which of the 32 entries the game ever uses** — the same class of limit as the `dp $06`/`$07` base
> for `$FA`. Closing *"what indexes the table"* is complete; closing *"which commands the game actually
> sends"* needs a CPU-side or emulator trace of the port writes. Those are two different questions and this
> document keeps them apart. Walking `$0200`–`$181A` from the five root classes
(the `$D2`–`$FF` handler table at `$182B`, the `$181B` CPU-command table, the 32-entry table at `$18B5`, the
entry at `$0200`, and the snapshot PCs) produces **one contiguous instruction run of 2,695 instructions
across 5,659 code bytes, 0 gaps and 0 unresolved branch targets.** Only `$181B`–`$18FF` — the tables
themselves — is unreached.

The stream is **SHA-256 comparable**, which is what makes it checkable by someone else:

```
instructions 2695 · code bytes 5659 · reached $0200-$181A
gaps $181B-$18FF · unresolved targets 0 · handler table 46/46
DECODE SHA-256 78937cbeb535d6eae45aba3b51550004d748ad073111286983621194087700e5
```

The hash covers `addr:length:bytes` per instruction, ascending — deliberately, because **an instruction
*count* can agree while the instruction *split* differs**, which is exactly the class of bug that bit this
table. **Three independent passes now produce the identical hash:**

| check | what it proves | result |
|---|---|---|
| recursive walk from 70 roots | every instruction is **reachable** | 2,695 instructions, `$0200`–`$181A`, 0 unresolved targets |
| plain linear tiling of the region | there is **nothing between** them — no interleaved data, no hidden holes | 2,695 instructions, ends exactly at `$181B` |
| a decoder written independently from two published ISA listings | the instruction **split** is not an artefact of one implementation | identical SHA-256 |

**The two halves prove different things and must not be merged:** the walk proves reachability, the tiling
proves there is no gap. Together they mean `$0200`–`$181A` is code end to end, ending exactly where the four
tables (`$181B`, `$182B`, `$1887`, `$18B5`) begin. That also retro-explains the six "gaps" an earlier naive
walk reported: **they were never holes** — they were code reachable only through the push-hi/push-lo-then-
`RET` dispatchers, which no branch-following walk can reach.

> **And this is NOT evidence that the opcode table is correct.** A uniformly wrong table would tile just as
> cleanly, and two decoders that inherited the same wrong length for an opcode neither exercises would hash
> the same. The *table's* evidence is separate: the 46-byte length law matching VGMTrans uniquely, the four
> opcodes a previous round's disassembler got wrong being correct here, and the coverage-inclusive
> corruption test of §5A.7. **Region structure and table correctness are two claims; this section is only
> the first.** Keeping them apart matters because this round already carries §5A.1, the lesson that tiling
> must never be cited as evidence for a table.

### 3.4 The tempo law

**[V] FF5 runs off SPC700 timer 0, and the tick rate is set by the timer's target value.**

The main loop polls the timer: `$024A MOV $F1,#$F0 / MOV $FA,#$24 / MOV $FB,#$80 / MOV $F1,#$03`, then
`$028F MOV Y,$FD / BEQ $028C` — `$FD` is the timer-0 flag. SPC700 timers 0 and 1 count at **8 kHz**, so

```
tick rate = 8000 / (256 − target)  Hz
target $24 (36)  ->  36.3636 Hz, a 27.5 ms tick
```

The note countdown `$3C+X` is decremented **once per main-loop pass**, so **a duration-table entry is a
count of timer-0 ticks**.

The driver changes the target at runtime: `$0DAF` sets `$40` → 41.667 Hz, `$0DBE` restores `$24`, and
`$13A7` writes `$FA` from a variable. So the tick rate is per-song and can change mid-song.

**[?] The tempo operand is not a tick count**, and the operand→Hz constant is **not established**.
`$F3` puts its operand in `dp $7D` (integer) with `dp $7C` (fraction) as a 16-bit fixed-point value, and
`dp $7E` accumulates a per-tick increment derived from it at `$0304`. The formula needs `dp $9C`'s live
value, which the snapshot cannot supply — so this document records *the instrument and the storage*, not a
conversion constant. **What would settle it:** the driver dumps its own live state to ARAM `$FD80`–`$FD94`
at `$13DE`, including `$7C`/`$7D` (the 16-bit tempo) and `$81`/`$82`; reading that region from a running
song calibrates the constant without a breakpoint.

### 3.5 The pitch law

**[V] The pitch table is at ARAM `$18F5`, twelve little-endian `u16`s:**

```
0879  08FA  0983  0A14  0AAD  0B50  0BFC  0CB2  0D74  0E41  0F1A  1000
```

Read at `$0527`: `MOV X,#$0C / MOV Y,#$00 / DIV`, so `octave = note / 12` in `A` and `semitone = note % 12`
**in `Y`** (the SPC700's `DIV` leaves the remainder in `Y`). The table is then indexed by `semitone * 2`
(`MOV A,$18F5+Y` / `MOV A,$18F6+Y` at `$0533`/`$0538`).

**It is equal temperament to within measurement error.** The largest adjacent-ratio deviation from
`2^(1/12)` is 0.00023 in ratio terms (~0.4 cents), and `last / first = 1.888428` against `2^(11/12) =
1.887749`. `$1000` is the S-DSP's unity rate, so **B at octave 4 plays at the sample's recorded rate** —
which is the anchor that makes the table interpretable at all.

```
pitch = pitchTable[semitone] * (FB20 + FB40) * 2^(octave − 4)
```

with the multiply done as a `MUL` chain into `$08`/`$09` and the octave shift at `$056B`–`$0587` (`A`
counts from 4 up to the octave, `ASL`/`ROL` or `LSR`/`ROR` per step). `FB20`/`FB21` are the per-program
tuning loaded by `$EA` from the `$1A00` table (§6); `FB40` is the `$E9` addend. *The exact fixed-point
weights of `FB20`/`FB40` are `[C]`, not asserted.*

### 3.6 The DSP mirror tables, as bytes

**[V]** The driver does not write DSP registers directly; a per-frame loop copies a mirror in the zero page
to the chip. Since the byte `$4C` (KON) occurs **zero times** in `$0200`–`$18FF`, this indirection is the
only way key events reach the hardware, and any tool that searches driver code for register numbers will
find nothing.

```
$19DF (register numbers):  F2 4C 5C 2D 3D 4D 2C 3C 6C
$19E7 (dp pointers):       6C BC BD C7 C6 C5 B4 B4 C8
```

Walked with `Y = 8…1` (the `DBNZ` exits at `Y = 0`, so the `Y = 0` pair `$F2`/`$6C` is never processed):

| Y | register | source | meaning |
|---|---|---|---|
| 8 | `$6C` | `$C8` | `FLG` |
| 7 | `$3C` | `$B4` | `EVOL` (right) |
| 6 | `$2C` | `$B4` | `EVOL` (left) |
| 5 | `$4D` | `$C5` | **`EON`** |
| 4 | `$3D` | `$C6` | **`NON`** |
| 3 | `$2D` | `$C7` | **`PMON`** |
| 2 | `$5C` | `$BD` | **`KOFF`** |
| 1 | `$4C` | `$BC` | **`KON`** |

Three independent confirmations that the mapping is right: `$E2 EchoOn` (`$084E`) computes `$C5`,
`$DE NoiseOn` (`$0877`) computes `$C6`, and `$E0 PitchModOn` (`$08CC`) computes `$C7` — each handler writes
the shadow that this table sends to the register it names. That closes the loop from §5.2's per-track echo
verdict to the hardware `EON` register.

**[V] A ready-made state oracle exists.** `$13DE` copies the driver's live state to ARAM `$FD80`–`$FD94`:
`$80` (tempo-fade countdown), `$7E`, `$B7`, `$B8`, `$B9`, `$C9`, `$CB`, `$CD`, `$CF`, `$D1`, `$D2`, `$D4`,
`$D5`, `$06`/`$07`, **`$7C`/`$7D` (the 16-bit tempo)**, `$81`/`$82`, `$B3`. Any measurement of tempo,
fades or the echo bitmaps can read that region instead of instrumenting the driver.

---

## 4. The slur question — ANSWERED

**FF5 AKAO V3 has NO slur or legato opcode. All 46 commands `$D2`–`$FF` are accounted for and not one
sets a slur flag. But FF5 does have the slur *behaviour*, and it lives in the note stream as the TIE.**

The user's question, verbatim: *"I do not think it did [support slurs], there is only a couple songs in
FF5 that seemed to use an effect that resembled slurs … That song is The Silent Beyond (The strings near
the end is using slurs but I'm not sure if he's using the slur command or if it's a pitch bend technique
he's using)."*

**The answer to the second half is: the passage uses a `$D6` pitch-slide on a shared four-song ending —
not a slur command, and not the key-off gate either.**

The user's question, verbatim: *"I do not think it did [support slurs], there is only a couple songs in
FF5 that seemed to use an effect that resembled slurs … That song is The Silent Beyond (The strings near
the end is using slurs but I'm not sure if he's using the slur command or if it's a pitch bend technique
he's using)."*

Three things are true and they must not be collapsed:

| # | claim | status |
|---|---|---|
| 1 | **FF5 has no slur or legato opcode.** All 46 commands `$D2`–`$FF` are accounted for and not one sets a slur flag. | `[V]` |
| 2 | **FF5 can express a held note without a slur opcode.** A note byte in `$B4`–`$C2` (= noteIndex 12, the **tie**) suppresses that voice's key-off, so a legato/held-note mechanism exists. | `[V]` for the gate; working conclusion for 12 = tie, `[?]` pending one trace |
| 3 | **The Silent Beyond ending is a one-way +12-semitone glide** from the `$D6` command, on a phrase shared by four songs. | `[V]` |

So the honest answer to the user is: **there is no slur command to have used, and the effect he is hearing
at the end is a pitch bend — but "a couple of songs" is exactly right and it is literally four songs
sharing one phrase.** FF5 separately does have a held-note mechanism, which is a different construct and
is not what that ending uses.

### 4.1 The key-off gate, and the two mechanisms it separates

**The key-off gate — this is the measured fact, and it is the load-bearing one. `[V]`**

The key-off request is **conditional**: it is reached only if the duration counter is not yet at 2 **and**
this voice's bit is clear in the note-byte bitmap at `$00CF`/`$00D0`.

```
$0346  E8 02     MOV A,#$02
$0348  DE 3C 09  CBNE $3C+X,$0354     ; next=$034B, rel=+9  -> $0354
$034B  E4 CF     MOV A,$CF            ; the note-byte bitmap
$034D  24 BF     AND A,$BF            ; this voice's bit
$034F  D0 03     BNE $0354            ; next=$0351, rel=+3  -> $0354
$0351  09 BF BD  OR dp,dp $BD,$BF     ; <== the KEY-OFF REQUEST, gated by BOTH
```

Both conditions converge on `$0354`, so `$0351` is reached only when both fail. The branch arithmetic was
checked independently from the bytes rather than from the convention: `$D0` is 2 bytes, so the byte after
`$034F` is `$0351`, and `$0351 + 3 = $0354`.

**[V] `dp $BD` really is a key-off request bitmap, and `dp $BC` its key-on counterpart.** A linear sweep of
`$0200`–`$19FF` (not walk-based, so no site can be missed by an unreached path) finds `$00BD` **set** by
`TSET1` at `$0F57`, `$0FEB`, `$122A`, `$124F` and `$00BC` **cleared** by `TCLR1` at `$0F51`, `$0FEE`,
`$122D`, `$1252` — paired clear-one/set-the-other sites, which is exactly a key-on-to-key-off transition.
Three `OR`s merge request bitmaps into `$BF` (`OR $BF,$D6`, `OR $BF,$D7`, `OR $BF,$BC` at
`$04B3`/`$04B6`/`$04B9`, plus `OR $BF,$BD` at `$0351` and `$03CC`), and the driver selects DSP KOFF
(`$5C`) at exactly one site, `$0DAA MOV Y,#$5C`. *One link is not claimed as `[V]`: `$BF` reaching
`$0DAA` is `[D]` rather than traced continuously. It does not affect the verdict, because the gate is
upstream of `$BF` either way.*

**The bitmaps at `$00CF`/`$00D0` are written by exactly one routine** — the look-ahead prescan at
`$0628`–`$0654` — so the gate at `$034F` is driven solely by whether the next note byte lies in a
particular range:

```
$0632  AD C3 B0   CMP Y,#$C3
$0636  AD B4 90   CMP Y,#$B4
$063C  0E CF 00   TSET1 $00CF      ; set when $B4 <= note byte < $C3
$0648  4E CF 00   TCLR1 $00CF      ; clear otherwise
$0652  4E D0 00   TCLR1 $00D0      ; bank 1
```

A falsification attempt was made against this: the same `AND`/`BNE` idiom appears just above at
`$0340`–`$0344` gating on a **different** source byte (`$BB`), so the idiom is generic "is this voice
flagged in this bitmap" and not tie-specific — a fair objection, recorded rather than hidden. It does not
rescue the finding, because `$CF`/`$D0` are written **only** by the prescan that tests `$B4 <= Y < $C3`.

> **[V] The measured fact: a note byte in `$B4`–`$C2` suppresses this voice's key-off, and therefore a
> held-note / legato behaviour IS expressible in FF5 without any slur opcode.** That much is established
> from the bytes, whatever the range is called.
>
> **[V] And the tie mechanism fires in real playback, but the window does NOT demonstrate a tie — a
> negative result, recorded as one.** A live capture shows `dp $CF`, the tie bitmap, **changing during
> playback**:
>
> ```
> dp $CF : min 0, max 4, distinct [0, 4], first change at FRAME 2945
>          2 transitions: (2945, 0 -> 4), (3091, 4 -> 0)
> ```
>
> **`$04` is bit 2 — voice 2 — held set for 146 frames (≈2.4 s).** So the gate is not vestigial: it is set
> and cleared during a real song, where the snapshots' `dp $CF = $00` could never have shown it. **But the
> prediction failed on its decisive clause:**

| prediction for the `$CF` window | result |
|---|---|
| no `KOFF` on voice 2 | **holds** — 0 |
| no `KON` on voice 2 | **holds** — 0 |
| volume constant while sounding | **holds** — `(8,4)` in 72/72 samples |
| **the voice still sounding** | **FAILS — `ENDX` bit 2 is RAISED in 67 of the 72 samples** |

> **Voice 2's sample data had already ended, and its last `KOFF` was at frame 2845 — 100 frames *before*
> `$CF` was set.** There was no held note for the bit to sustain. A counterexample hunt found **0 cases** of
> a voice keying while its `$CF` bit was set, so the tie reading is neither confirmed nor refuted.
>
> **Q-14 therefore remains OPEN and now LEANS AGAINST the tie reading.** Three readings the data cannot
> separate, stated rather than resolved: (1) `$CF` prepares the *next* note rather than holding the current
> one, so the earlier `KOFF` is irrelevant; (2) `$CF` is not the tie bitmap at all — the gate at `$0346`
> tests it, but this song may use it for something else; (3) a voice whose sample has already ended cannot be
> tied in any meaningful sense, so the window is uninformative by construction. **What would decide it is the
> driver's note-on/note-off REQUEST stream** — writes to `dp $BD`/`$BF` correlated with `$CF` — not the
> resulting DSP state.
>
> Also moving live in the same trace: `dp $BD` (KOFF shadow) takes `[0,1,2,4,5,8,243]`, `dp $BF` (voice
> bits) uses **all eight bits**, `dp $BC` takes `[0,1,2,4,8,10,12]`, `dp $EA` 1–7. **And `dp $EB` stayed
> `$FF` for all 1,800 samples while music played** — so the `$028C`–`$0291` loop gated on `dp $EB` is **not**
> a parked path in a *playing* run.

**What is NOT established FROM THE BYTES ALONE is what to call that range.** Under the
`noteIndex = opcode / 15` law (§3.2), `$B4`–`$C2` is noteIndex **12**. docs/24 §3 records FF4's noteIndex
12 as the **REST** and 13 as the **TIE**, so the naive reading is that the flag marks *rests* — and "a rest
suppresses key-off" is backwards.

**And the driver's own split does not name its classes.** Reading `$03F3`–`$0410` byte by byte, the two
special classes are only *distinguished*, never *labelled*:

```
$03F3  8D 00      MOV Y,#$00          ; build the note opcode
$03F5  CD 0F      MOV X,#$0F
$03F7  9E         DIV YA,X            ; A = index = op/15,  Y = durIndex = op%15
$03FB  D4 3C      MOV $3C+X,A         ; start the duration counter
$03FD  3F A7 05   CALL $05A7          ; ...
$0402  78 B4 04   CMP $04,#$B4        ; low bound
$0405  90 09      BCC $0410           ; BELOW $B4  -> a real NOTE
$0407  78 C3 04   CMP $04,#$C3        ; high bound
$040A  B0 03      BCS $040F           ; AT/ABOVE $C3 -> the OTHER class
$040C  5F BF 04   JMP $04BF           ; the $B4-$C2 class -> the no-key-on path
$040F  6F        RET                 ; the $C3+ class -> returns, no note
```

**The class at `$040C` takes a distinct path; the class at `$040F` returns without a note.** Which of those
the driver's author considered the tie exists only in his head — the code distinguishes behaviourally and
never names. **So the label has to be earned empirically, by watching which class produces a sustain.**

> **[?] Two arguments for calling `$B4`–`$C2` the tie, and the strongest one is structural:**
>
> 1. **By idiom.** The string tracks `dp $14`/`$16`/`$18` open with four consecutive `$C3` bytes
>    (the *other* class), which reads naturally as ties extending a note, while `dp $1A` opens with
>    `$B4 $B4 $B4 $00` repeating, which reads naturally as a percussion pattern of rests. **This argument
>    points the opposite way to the conclusion** and is recorded because it is honest: if `$C3`+ is the
>    tie, then `$B4`–`$C2` is the rest, and the bitmap marks rests.
> 2. **Because the other reading inverts the engine's behaviour.** The bitmap at `$00CF` gates the
>    **key-off**. If `$B4`–`$C2` (the class the bitmap marks) were the rest, then a rest would suppress the
>    release of the note before it and the "tie" class would release normally. A driver where rests sustain
>    notes and ties do not is not a mechanism a shipped engine can have — which is the strongest single
>    reason to read the bitmap as marking ties.
>
> **So this document treats `$B4`–`$C2` as marking a held/tied note**, agreeing with VGMTrans's V3 constants
> (`NOTEINDEX_TIE = 12`, `NOTEINDEX_REST = 13`), and marks it `[?]` rather than `[V]`. **The one trace that
> closes it is a `$B4`–`$C2` byte watched producing a sustained sound on a voice** — and note that the live
> attempt already made failed to show one (§4.1: the test voice's sample had already ended 100 frames
> earlier), so this is not a formality.

**[V] The four string tracks do contain bytes in the `$B4`–`$C2` range.** Raw 1 KB windows from Silent
Beyond's zero-page track pointers contain, per track: `dp $14` → 53 occurrences of `$B4`–`$C2` against 93
of `$C3`–`$D1`; `dp $16` → 41 against 78; `dp $18` → 36 against 84; `dp $1A` → 36 against 85.
*Caveat, disclosed:* a byte search over a raw window is an **upper bound, not an opcode census** — operands
contain arbitrary bytes and the window runs past the track's end. So this shows the candidate bytes are
present, not that the tracks execute them as notes. A trustworthy count needs the width-aware walk of §3.3.

**`$D6` pitch slide — what the Silent Beyond ending actually uses. `[V]`**

**It is a per-note COMMAND, not a switched-on effect — and the command itself does not bend anything.**
`$D6`'s handler is at ARAM `$0778`, and its entire body writes **state** and returns:

```
$0778  BC        INC A
$0779  D5 C1 FA  MOV $FAC1+X,A   ; X=$0C at entry, so this stores parameter 1 into state
$077C  3F 9C 05  CALL $059C      ; fetch the next operand
$077F  D5 20 01  MOV $0120+X,A   ; and store parameter 2 into state
$0782  6F        RET
```

**No DSP register is written by the handler at all.** There is no `MOV Y,#reg / CALL $0655` in it, so `$D6`
cannot produce a bend by itself. Compare `$F7` (echo feedback + FIR) at `$078B`, which *does* write eight
DSP registers through `$0655` — the difference is unmistakable and it is what makes this reading safe.

**So the picture is: the sequence issues one `$D6` per bend, the handler parks a duration and an interval in
driver state, and a separate per-tick routine does the actual movement.** The per-tick stepper is at
`$0BE7`/`$0BF0`, which reads the parked state, computes the voice's pitch-register slot with
`XCN A / LSR A`, merges into the voice's pitch shadow via `E4 BF / 24 D6`, and falls through to the common
`$05F`-class writer. **The bend therefore runs for the note's duration on the driver's own tick clock; the
composer does not write per-tick pitch values.**

**Answering the question as asked:** *not* manual pitch bends — one command per bend, and the driver
interpolates — and *not* a switched-on effect either. There is **no** `$D6`-on/`$D6`-off pair the way there is
`$D7`/`$D8` for vibrato, `$D9`/`$DA` for tremolo, and `$DB`/`$DC` for the pan LFO. A slide is a property of
the note it is attached to, not a channel state that persists. That is the structural difference from the
three LFO effects, and it is why a converter should emit a **ramp on that note** rather than an effect lane.

> **[?] And an unresolved factor, stated rather than left as an arithmetic slip.** The phrase reads
> `$D6 06 0C` — parameter 1 = `$06`, parameter 2 = `$0C` = 12 — which a "semitones" reading makes **+12**,
> while the hardware measures **+5.02 semitones** six times, with zero segments ≥ 8 semitones in 150 s. The
> ratio is 2.39. Two things could explain it and this document does not yet know which: the interval operand
> is scaled somewhere in the stepper rather than used as a plain semitone count, or the slide does not run
> to completion within its `$06` length and stops partway. **Weighing against the second: the loop reading
> leaves `dp $EB` untouched, and a one-shot store would complete.** **What would settle it is a trace of the
> voice's pitch register across one slide with the parked state read alongside it** — which is the same
> executing-driver measurement that four other open items need.

**The ending phrase, and why it is probably NOT what the user is hearing — stated as the correction it is.**

Four songs contain the byte sequence `FA 35 19`, verified with a four-encoding search so a wrong opcode
number could not silently produce a wrong count:

| byte pattern searched | files found |
|---|---|
| `FA 35 19` | **4** — 217 The Last Battle, 218 The Silent Beyond, 219 Dear Friends, 220 Final Fantasy, once each, always at ARAM `$2604` |
| `F4 35 19` | 0 |
| `FA 19 35` | 0 |
| `F4 19 35` | 0 |

**Exactly four songs, not five** — an earlier report listed 221 A New Origin, which does not contain the
pattern in any encoding. The cause of the fifth was a raw two-byte search for `35 19`, which matched
operand bytes of an unrelated instruction rather than a `$FA` opcode; the author found and reported this
themselves.

**The operand of that event is RELATIVE, and that is now proved from the handler itself — but the
destination is still not pinned, so this section states what is known and no more.**

`$FA`'s handler, taken from the driver's own dispatch table at `$182B` (index = `cmd − $D2`), is at
ARAM `$0996`:

```
$0996  FD        MOV Y,A
$0997  3F 9C 05  CALL $059C        ; fetch the operand
$099A  C8 10     CMP X,#$10
$099C  B0 09     BCS $09A7         ; X >= $10 -> skip
$099E  DD        MOV A,Y
$099F  EB 04     MOV Y,$04         ; Y := the operand's high byte
$09A1  7A 06     ADDW YA,$06       ; <== YA := YA + dp $06/$07
$09A3  D4 0C     MOV $0C+X,A       ; store low  into the track pointer table
$09A5  DB 0D     MOV $0D+X,Y       ; store high
$09A7  6F        RET
```

**`ADDW YA,$06` is the point: the operand is added to a 16-bit base in `dp $06`/`$07`, and the sum is
written back into the track-pointer array at `dp $0C+X`.** So `FA`'s operand is not an address, and **any
walk that reads it as absolute computes the wrong destination** — which is exactly the class of error that
produces a "no track reaches the phrase" result.

> **Correction, and it cuts against my own previous claim as well.** The earlier draft of this section
> computed the destination as `operand + dp $06/$07` using the base values present **in the snapshot**, and
> concluded from four unrelated-looking results that the phrase was *not* reached. **That computation was
> wrong as evidence:** `dp $06`/`$07` is written inside the driver's own code (`$0E54`/`$0E59`/`$0E61`,
> `$15DA`), so its value in a snapshot is a *runtime* quantity, not a constant, and the stored value need
> not be the one in force when this event executes. Both the absolute reading **and my relative
> recalculation** are therefore void as arguments. **The destination of `FA 35 19` is not established, and
> this document no longer claims either answer.**

**What IS established about those four songs, and it is strong.** The `FA 35 19` at ARAM `$2604` sits inside
a **byte-identical 15-byte context in all four**:

```
$25FE: EA 28 E2 D4 82 8C  FA 35 19  D2 FA  D4 82 EA 23 E3
```

identical at the same ARAM address in 217 The Last Battle, 218 The Silent Beyond, 219 Dear Friends and 220
Final Fantasy — and **absent** in 221 A New Origin, whose bytes at that address are unrelated. Four songs
sharing a byte-identical ending script is not coincidence, and it is what a shared ending construct looks
like: a program change, a pan and a volume set, a jump, then a volume and pan set of its own.

**So the honest state of this question is:** there is a real, shared, four-song ending construct; its jump
operand is relative; and **which destination it lands on is a runtime measurement** — read `dp $06`/`$07` in
the driver, or trace it — not something a static reading of the operand can settle. One measurement closes
it, and it is listed as Q-17.

**What the strings in this song actually do, from the corrected walk, is separable from the above and
stands on its own.** Silent Beyond's 44 `$D6` events sit in **tracks 4 and 5** (`dp $14` → `$2173`,
`dp $16` → `$221F`), 22 each, **every one with length 0 and small alternating intervals** (+2, +1, +2, +2
then −2, −2, −1). The two tracks are near-identical in shape — a two-voice string pair playing one figure.
**That is a small repeated bend.** Whether the shared ending construct adds an octave glide on top is the
open question above, not a settled one.

**[V] On hardware, the Silent Beyond string passage is a CONTINUOUS PITCH SWEEP with no key events — a live
bend inside one note, not a re-trigger and not a tie.** Measured through the Mesen 2 MCP at 60.0988 Hz, one
sample per stepped frame, over 9,000 frames ≈ 150 s of music, on voice 3 with `SRCN` 35 (sample `$505E`, the
string):

| frames | pitch register | span | semitones | KON | KOFF |
|---|---|---|---|---|---|
| 14079–14097 | 3599 → 4809 | −501.8 c | **+5.02 st** | **0** | **0** |
| 14965–14983 | 3599 → 4809 | −501.8 c | +5.02 st | 0 | 0 |
| 16911–16937 | 7198 → 9619 | −501.9 c | +5.02 st | 0 | 0 |
| 17245–17269 | 5712 → 7629 | −501.0 c | +5.01 st | 0 | 0 |
| 17577–17601 | 7198 → 9619 | −501.9 c | +5.02 st | 0 | 0 |
| 17909–17933 | 5712 → 7629 | −501.0 c | +5.01 st | 0 | 0 |

Per-frame evidence from the first glide — no key events at all, and the envelope decaying monotonically
*through* the sweep:

```
f14079  pitch=3599  envx=107  KON=00  KOFF=00
f14083  pitch=3887  envx=101  KON=00  KOFF=00
f14087  pitch=4223  envx=95   KON=00  KOFF=00
f14093  pitch=4703  envx=88   KON=00  KOFF=F7   <- bit 3 CLEAR: voice 3 gets no KOFF
f14097  pitch=4809  envx=83   KON=00  KOFF=00
```

**Six sweeps, all the same shape, all ~5 semitones, and zero pitch segments of 8 semitones or more anywhere
in the 150-second window.** So the answer to the user's question is confirmed from hardware: **a pitch-bend
technique, not a slur command and not a re-trigger.**

**And re-triggering is separately real, which is what makes the distinction meaningful:** on ordinary note
boundaries the driver *does* re-trigger, with **74 `KOFF`→`KON` pairs on the same voice and a 1-frame gap**
(histogram `{1 frame: 74}`) — e.g. V3 `koff@f31` / `kon@f33`. **A 1-frame `KOFF`→`KON` is exactly what the
tie logic of §4.1 would suppress**, so the two mechanisms are cleanly distinguishable on hardware and the
strings test negative for re-triggering.

> **[V] The magnitude contradicts an earlier reading of this document, and the register's direction is worth
> stating because it is a trap.** An earlier draft expected ~12 semitones from the `$D6 06 0C` phrase. The
> hardware measures **5.02 semitones — a perfect fourth — six times**. And on the S-DSP the pitch register is
> a **period divider**, so a *larger* register value is a *lower* pitch: these sweeps go 3599 → 4809, i.e.
> the register rises ~33% and **the pitch descends by 502 cents**. So both the sign and the amount of the
> earlier expectation need re-checking, and **the six hardware measurements are now the reference to fit
> against** — most likely candidates being which of `$D6`'s operands is the length and which the interval,
> and whether the driver scales the interval or spreads it over a fixed tick count. **The $D6 semantics are
> therefore `[?]`, and the *mechanism* is `[V]`.**

**[?] The sampling limit, stated so no rate here is over-read.** One sample per stepped frame is 60.0988 Hz,
Nyquist 30.05 Hz. The six sweeps are 10–14 samples long with 35–88 cent steps, so their shape and endpoints
are real. **But the DSP registers are write-only and only their *current* contents are readable, so a value
written and overwritten between two samples is invisible** — every rate derived this way is a **lower bound**
on write activity. It cannot distinguish "the driver writes once per tick" from "several times within a tick".

**And the once-only registers agree between static snapshot and live emulation, all five exactly:** `DIR`
`$5D` `$1B`/`$1B`, `ESA` `$6D` `$D2`/`$D2`, `FLG` `$6C` `$10`/`$10`, `MVOL_L` `$0C` `$7F`/`$7F`, `MVOL_R` `$1C`
`$7F`/`$7F`. Across the whole trace `MVOL`, `EVOL` (`$2D`/`$2D`), `FLG` `$10`, `EFB` `$64`, `DIR`, `ESA` and
`EDL` `$05` are all constant, and `FLG` `$10` has bit 5 clear, consistent with §5.2. **`EON` stayed `$FF`
for all 9,000 samples** — this song neither pins it to zero nor toggles it, so the trace neither confirms nor
refutes per-track echo changes; that needs a song that actually changes `EON` mid-track.

### 4.2 Why this was hard: a static shared phrase that looks like a song's own bytes

The `$D6` in Silent Beyond sits at ARAM `$1962`, which is inside the **static** region — byte-identical in
all 68 snapshots. A walk that follows a `GOTO` into that region and keeps decoding will "find" notes and
commands that belong to no particular song, and will report them as that song's articulation. The census
hit exactly this: its first unbounded walk reported a `$D6` at `$1962` as Silent Beyond's own. The fix was
to **fail the walk on entering any address that is constant across all 68 snapshots** — 22,864 of the
65,536 ARAM addresses are static, 42,672 vary (§2.2).

That is the same trap class as §5A.2, in a different costume: shared driver data presenting itself as
song-specific content. A decoder must know which ARAM it is reading.

### 4.3 Two more things that made this hard, both recorded

**`$4C` (KON) does not occur once in the driver's code.** A search for the byte fails, because the driver
does not write KON as an immediate: it keeps a **DSP mirror table** in ARAM and writes registers from it.
The table is at `$19DF` (register numbers) and `$19E7` (one-byte dp pointers back into the mirror), and the
main loop at `$0295` walks `Y = 8…1` giving registers `$6C $3C $2C $4D $3D $2D $5C $4C` with values from
`dp $C8 $B4 $B4 $C5 $C6 $C7 $BD $BC`. **Therefore `dp $BC` is the KON shadow and `dp $BD` is the KOFF
shadow**, and the loop zeroes both after writing.

This is why a naive static search for key events finds nothing, and it is a warning for any tool that looks
for DSP register numbers in driver code: **the writes are indirect, so the register number appears only in
the mirror table, not at the write site.**

**Why 61 of 68 snapshots resume at PC `$02A1`.** That address is the `DBNZ Y,$0295` of that register-refresh
loop — the driver's idle point. **The snapshot PC is not a song entry point and not a song id**; it is where
the main loop happened to be idling when the dump was taken. This is a better explanation than "most songs
share an entry point", and it means a decoder must not read anything from the PC beyond "the dump is
mid-loop".

### 4.4 What this means for the product — the four mechanisms, kept apart

An importer must not collapse these:

| what the music does | what the driver does | how it must render |
|---|---|---|
| a held note (a tie) | `$B4`–`$C2`: the next note's key-on is suppressed and the **previous** note's key-off is suppressed | one sustained note, **no re-articulation** |
| a portamento / glide | `$D6`: **one command per note**, which parks a duration and an interval in state; a per-tick routine then moves the pitch for that note's length | a pitch ramp on that note, **not an effect lane** |
| a shake or trill on one pitch | repeated short `$D6` with alternating small deltas | alternating short bends, **not** new notes |
| vibrato / tremolo / pan LFO | `$D7`/`$D8`, `$D9`/`$DA`, `$DB`/`$DC` — genuine **on/off channel states** | an effect lane with a duration |

**The distinction that matters for the importer is the last column: `$D6` is the only one of these that is
NOT a channel state.** A slide belongs to a note; the three LFOs belong to the channel and persist until
switched off. Collapsing a slide into an effect lane would give it a lifetime the driver never gives it, and
collapsing an LFO into a per-note ramp would cut it off at every note boundary.

Rendering a tie as two neighbouring notes re-articulates the string, which is audibly wrong. Rendering a
`$D6` glide as a new note instead of a bend loses the slide entirely. The `$D6` operand is **not** a target
note, so a converter cannot simply "move the note" — it has to emit a ramp.

---

### 4.5 Should this be called "FF5's slur", and should an FF5 output target support it?

**Recommendation: call it a TIE, not a slur — and support it, but only after the confirming trace, because
everything about it is cheap once the mechanism is known and expensive if the mechanism is wrong.**

**On the name.** "Slur" carries two meanings in music and only one of them applies. In *articulation* a slur
means playing notes legato — connected, without re-articulation — and that is exactly what this mechanism
does. In *notation* a slur is a phrase mark spanning **notes of different pitches**, which this mechanism
does not do: it extends the same pitch. **A tie is the precise name for "hold this pitch through", and it is
also the name the rest of this document and docs/24 already use for the analogous construct in FF4.**

**Using "slur" would therefore create a bug, not just a loose term.** A slur export path naturally accepts
*several different pitches* under one mark; if the FF5 encoder then emits a tie per pitch it will produce a
series of re-articulations where the user drew one continuous phrase, and the musical result is wrong in a
way that is hard to see in a piano roll. **Tie is a narrower and safer contract: one pitch, one onset.**

**On support — three conditions, in order:**

1. **Confirm the semantics with one trace before writing the encoder path.** The gate is traced in code and
   its bitmap is driven by exactly one routine, but **the only live attempt to demonstrate a sustain failed**
   (§4.1 — the test voice's sample had already ended 100 frames before the bitmap was set). This round has
   produced sixteen refuted or corrected claims, several of them confident readings that fell to one
   measurement. **Do not build an output path on an unobserved behaviour.**
2. **Decide the classification from that same trace**, not from idiom: §4.1 records that the idiom argument
   actually points the *opposite* way to the working conclusion, and the label is the driver author's intent,
   which the code does not carry.
3. **Handle the off-by-one deliberately.** The bitmap is set by a **look-ahead prescan** that reads the
   *next* note, so a tie suppresses the key-off of the note **before** it. An encoder must therefore emit the
   tie *after* the note it extends and must not emit a note-off, which is the opposite of the naive
   "start-of-tie" model that a UI is likely to produce.

**Why it is worth the effort once those hold.** It is the **only** way to get a held note in FF5 without
re-articulation, and the round's census shows the class is used widely: ties are how the driver extends notes
across the whole soundtrack, and the effect the user asked about in *The Silent Beyond* is a *different*
mechanism (`$D6`) that happens to sit in the same part of the music. **So an FF5 importer that drops ties
will re-articulate held notes everywhere, not just in one passage** — which is precisely the symptom
docs/24 §7 records for the first FF4 decoder, where a ported note-index assignment keyed on at every tie.

**And keep the two apart in the model.** §4.4's table is the contract: a tie is a **note with no key-on and
no key-off**; a `$D6` slide is a **per-note pitch ramp**; the LFOs (`$D7`–`$DC`) are **channel states with a
lifetime**. Three different things that all sound like "expression", and collapsing any two of them is the
cheapest way to make an FF5 export sound subtly wrong.

## 5. Effects

### 5.1 Modulation — vibrato, tremolo, pan LFO, pitch modulation

**[?] The FF5 row of the docs/32 modulator schema is DELIVERED WITH ZERO `[M]` NUMBERS.** All 17 fields are
present per effect, every physical-unit field is marked `[U]` with the exact test that would settle it, and
each cell is split into "read from the code" versus "needs a trace". The task's status is recorded as
**`BLOCKED_ON_MEASUREMENT`** rather than presented as finished.

**The block is structural, and it is a property of the fixture set rather than a lack of effort: a `.spc`
snapshot contains no main-CPU commands, and FF5's driver cannot advance a song without them.** The evidence
is below, and it is the most important structural finding of this round.

**[V] The blocker is now diagnosed as an interpreter-fixable timer model, and the fixtures are not at
fault.** The driver waits on its **own Timer 1** — `$FE` is that timer's output, and the read clears it — so
the fix is inside the emulator's timer model, not in any external capture. See §5.1.1, where the bytes and
their meaning are given together, along with the testable prediction. §5.1.1 also records **two**
mis-diagnoses of this block, including the Lead's, because the reasoning that produced them is the reusable
part.

**And a hypothesis to the contrary, tested and refuted:** all 68 snapshots have **distinct ARAM hashes**, so
each carries a genuine per-song image. The uniform load PC is a dumper artefact, not an idle dump — which
means the instrument's 90-check validation was measuring real content.

**That also resolves a puzzle that looked like a contradiction.** A trace shows `dsp_writes = 0` while the
DSP register file reads `MVOL $7F`, `EVOL $19`, `DIR $1B` — populated registers with no writes. Those are
the **dump-time** values, not values the run set: the registers were already configured when the snapshot
was taken, and the run never gets far enough to write them.

**[V] The instrument itself is validated and fast.** An SPC700 interpreter with a DSP write trace was built
and checked by 90 assertions, all passing, plus four deliberate-break modes that each fail as they should
(so the suite cannot pass vacuously):

| check | result |
|---|---|
| opcode length histogram over all 256 opcodes | `{1: 75, 2: 99, 3: 82}` — matches the published ISA |
| the four lengths a previous round's disassembler got wrong | `$5E`=3, `$F8`=2, `$F9`=2, `$FC`=1 — now correct |
| static DSP anchors after running a real snapshot | `DIR $5D=$1B`, `ESA $6D=$D2`, `MVOL $0C/$1C=$7F` — **equal to the `.spc`'s own block** |
| falsifiability | `--break adc_nocarry` fails 8 checks; `--break table_f8` fails the histogram; `--break shift_no_carry` and `--break timer_rate` fail theirs; the suite exits non-zero if a break is injected and nothing fails |
| throughput | **5.3–5.5 emulated seconds per wall second** — 60 emulated seconds costs ~6–12 s |

**[V] Entering at `$0200` rather than the snapshot PC works, and it confirms the GAIN finding from the code
side.** The snapshot PC `$02A1` is the closing `DBNZ` of the driver's loader loop, so starting there stalls;
starting at `$0200` with `X = $FF` produces 16 real timestamped DSP writes, **including the per-voice GAIN
loop at `$0242` writing `$A0` to registers `$07 $17 $27 … $77`** — independently confirming §5.3's GAIN
result from the driver's actual execution rather than from a fixture check.

**What that trace is, and is not:** it is **initialisation, not music.** It ends at `$13D4` with zero
note-ons. A related diagnostic worth recording so it is not mistaken for playback: `121 Royal Palace.spc`
(load PC `$0E63`) produces **705 DSP writes in 3 emulated seconds** where most files produce 1 — but **704 of
them are `V0_VOLL = $00`**, a repeating per-frame loop writing silence to one voice, with the timers
disabled. That is the driver's silence path, not a song.

**[V] The timer configuration, read from the driver rather than assumed.** FF5 uses **timer 0**: `$FD` (its
output) is read at five sites (`$053C`, `$062E`, `$0DB8`, `$0DBA`, `$0EB5`), and the T0 target `$FA` is
written at `$13AA` (`$13A1` loads `#$24`, `$13A5` loads `#$01`). The snapshots carry `$FA = $24` with `$F1`
bit 0 set in all 68 files. Timer 1 is also enabled (target `$80`) and T2's target is `$FF`. The modelled
rates are **128 clocks per divider tick for T0/T1 and 16 for T2** — 8 kHz and 64 kHz respectively — which
gives the tick rate of §3.4.

**[V] And the snapshots cannot be driven to music at all — measured, at 5, 15 and 30 emulated seconds.**
The file that produces the most DSP activity (`121 Royal Palace`, load PC `$0E63`) gives:

| emulated seconds | instructions | DSP writes | **note-ons** | final PC | timers enabled |
|---|---|---|---|---|---|
| 5 | 753,152 | 1,176 | **0** | `$103D` | `[False, False, False]` |
| 15 | 2,258,944 | 3,528 | **0** | `$1041` | `[False, False, False]` |
| 30 | 4,517,632 | 7,059 | **0** | `$1047` | `[False, False, False]` |

**The write count scales linearly with time (≈235/s) — one voice's volume written on a fixed per-frame
cadence — and the timers are never enabled, so the driver is not taking ticks and cannot be advancing a
sequence.** `final_pc` stays inside a ~4-byte window, and the end state reads `KOFF = 255` with `KON = 0`:
**all eight voices keyed off.** This is an idle/silent park, not a song.

**[V] Point-instrumentation shows where the park is, and the cause is the interpreter's timer model, not the
fixtures.** Over 120,000 instructions:

| measurement | result |
|---|---|
| times the music loop `$028C` is entered | **0** |
| times `$0D68` (the routine it calls) is entered | **0** |
| reads of ports `$F4`–`$F7` | **0** |
| writes to `dp $EB`/`$EC` over 10 emulated seconds | **0** — reads `$FF` and never changes |
| hot PCs | `$02F1`–`$0300`, ~9,973 hits each |
| times the outer work loop at `$02D7` ran | 5 |

**And the block is a TIMER WAIT, not a CPU handshake.** This was mis-diagnosed twice — including by the
Lead — so the bytes and their meaning are recorded together:

```
$0267  E8 10      MOV A,#$10
$0269  EB FE      MOV Y,$FE        ; $FE is TIMER 1's OUTPUT, and the read CLEARS it
$026B  F0 FC      BEQ $0269        ; spin while it reads 0
$026D  BC         INC A
$026E  68 10      CMP A,#$10
$0270  D0 F7      BNE $0269
```

**`$FE` is not a CPU port in this build**: `Spc.cpp` maps it to `Timer1.GetOutput()`, and
`SpcTimer.h` implements `GetOutput()` as `{ uint8_t value = _output & 0x0F; _output = 0; return value; }` —
**it clears on read.** So the loop consumes one timer tick per read and waits for **sixteen ticks**. The
CPU ports are `$F4`–`$F7` (`CpuRegs[0..3]`). **There is no main-CPU participation in this block and no port
value to replay.**

**[V] The driver initialises its timer *shadows* immediately before that wait loop — and the hardware
timer register is written elsewhere.** Raw ARAM bytes, identical in all 68 snapshots:

```
$024A: 8F F0 F1   MOV dp $F0,#$F1   ; RAM shadow cell $F0 := $F1
$024D: 8F 24 FA   MOV dp $FA,#$24   ; RAM shadow cell $FA := $24   (Timer 0 target)
$0250: 8F 80 FB   MOV dp $FB,#$80   ; RAM shadow cell $FB := $80   (Timer 1 target)
$0253: 8F 03 F1   MOV dp $F1,#$03   ; RAM shadow cell $F1 := $03   (timer enable control)
$0256: 3F C8 13   CALL $13C8
$0259: E8 D2      MOV A,#$D2
$025B: 8D 6D      MOV Y,#$6D
$025D: 3F 55 06   CALL $0655        ; ESA := $D2   (a REAL hardware write)
$0260: E8 05      MOV A,#$05
$0262: 8D 7D      MOV Y,#$7D
$0264: 3F 55 06   CALL $0655        ; EDL := $05  (a REAL hardware write)
$0267: E8 00      MOV A,#$00
$0269: EB FE      MOV Y,$FE         ; Timer 1's output — CLEARED by this read
$026B: F0 FC      BEQ $0269         ; spin while it reads 0
$026D: BC         INC A
$026E: 68 10      CMP A,#$10
$0270: D0 F7      BNE $0269
```

**[V] Which of these are hardware writes is decided by `Y`, not by the opcode.** The DSP/port write routine
at `$0655` is `MOV $F2,Y / MOV $F3,A / RET` — **`Y` names the destination** — so a hardware write appears as
`MOV Y,#reg` followed by `CALL $0655`. A search for exactly that pattern in `$0200`–`$1900` finds:

| site | `Y` | destination | kind |
|---|---|---|---|
| `$0211` | `$0C` | `MVOL_L` | hardware |
| `$0216` | `$1C` | `MVOL_R` | hardware |
| `$025B` | `$6D` | `ESA` | hardware |
| `$0262` | `$7D` | `EDL` | hardware |
| `$0274` | `$0C` | `MVOL_L` | hardware |
| `$0279` | `$1C` | `MVOL_R` | hardware |

**`$FA`, `$FB` and `$F0` are not in that list, because they are not DSP registers — they are SPC I/O ports
written with `MOV $FA,#imm`, not through `$0655`.** And the hardware timer target *is* written, at
`$13AA`: `$13A1 E8 24` (`MOV A,#$24`) … `$13A9`/`$13AA` store it to the `$FA` port. So the `$024A` block
sets up **RAM shadows** that a later timer routine copies out.

> **This distinction cost three readings to get right, so the whole sequence is recorded.** (1) The Lead
> first read `8F F0 F1` as `MOV $F0,#$F0` and described the block as arming the timer hardware. (2) A
> later reading declared there were **no** `$FA`/`$FB` writes at all, from an ambiguous listing. (3) The
> correct reading is `MOV dp $FA,#$24` — **the bytes are `<dp> <imm>`, and the instruction stream is in the
> opposite order to the assembler source**, which is the SPC700's rule and is confirmed inside the driver
> itself: `$027E 8F FF BD` writes dp `$BD` := `$FF`, and `$0281 8F 07 EA` writes dp `$EA` := `$07`, both
> of which are pure RAM variables and nonsense under the other reading.
>
> **The listing bug that caused this is fixed**: the disassembler now prints `MOVDPIMP dp $F0,#$F1` with
> both roles spelled out, instead of an ambiguous `$F1F0`. **This is the third time in this round that a
> listing was trusted over the bytes** — and each time the bytes won.

**[V] And the actual park is a HALTED CPU, not a spin.** With timer interrupts modelled, a run stops after
**60,000 instructions at final PC `$0000` with interrupt 1 taken**; with interrupts disabled the same file
runs **236,544 instructions (4× further)** and ends at `$02FB` still executing.

| | IRQs modelled | `--no-irq` |
|---|---|---|
| instructions executed | **60,000** | 236,544 |
| emulated seconds | 0.508 | 2.002 |
| stop reason | **`stop`** | `stop_condition` |
| final PC | **`$0000`** | `$02FB` |
| interrupts taken | 1 | 0 |

**The interrupt vector at ARAM `$FFFE` is `$FFFF`, and the IPL ROM's byte at `$FFFF` is `$FF` = `STOP`.** So
the timer overflows, the interrupt is taken, the CPU reads a vector pointing at itself, executes `STOP`, and
**halts permanently.** That is the whole story of "60,000 instructions then nothing".

**[?] Why the vector is unset is not established, and three explanations remain:**
(a) the real game's loader installs the handler before starting the driver, and the snapshot was taken after
the driver's own init but does not carry that stub; (b) the handler is installed later than the first
overflow, so the emulated timing is too fast relative to init — testable by slowing the timer; or (c) these
snapshots are simply not interrupt-ready, and `--no-irq` is the working route.

**The cheap next test was `--no-irq` for 30 emulated seconds, and it has been run. [V] The answer is a
second, independent stall:**

| measurement | result |
|---|---|
| emulated seconds reached | 30.002 (3,544,832 instructions) |
| stop reason | time limit, **not** a halt |
| final PC / hot PCs | `$02FE`; `$02F1`–`$02FD` at ~590,778 hits each |
| `dsp_writes` / note-ons | **0 / 0** |
| timer overflows | `[58, 0, 0]` — timers still clock; only delivery is suppressed |
| reached `$028C` (music loop) | **0 times** |
| reached `$0D68` (command receiver) | **0 times** |
| reached `$0269` (the `$FE` wait) | **0 times**, and `$FE` read **0 times** |

**So the halt was masking a second blocker.** With interrupts off, the driver spins forever in a
five-instruction delay loop at `$02F1`–`$02FD` and **never reaches the music loop, the command receiver, or
even the `$FE` wait** — which also means the `$FE`/Timer-1 mechanism cannot be tested from this entry point,
because execution never arrives there. **Two independent blockers, both measured, neither a bug in the
instrument.**

**And a useful by-product: 58 timer overflows in 30.002 s is 1.93 Hz**, consistent with the divider
arithmetic rather than drifting — a second, independent confirmation of the timer model.

> **[?] The one thing unresolved in that loop, stated rather than asserted:** it is five instructions
> (`ASL dp $02` / `BCC` / `MOV dp,X` / `CALL $0B43` / `DECX` / `DECX` / `LSR dp $BF` / `BBC`) with no exit in
> 590,000 iterations. `dp $BF` reads `$00`, and `BBC $BF.3` on a zero byte would **fall through** to the
> `JMP $028C` at `$0301` — so either `$BF` is rewritten between the read and the branch, or the loop is
> re-entered from `$028C` each iteration and `$BF` is re-set to `$80` each time. **Which is not known, and
> the instrument's author explicitly declined to assert either.**

**[V] And the fixture set is viable — a hypothesis to the contrary was tested and refuted.** All 68 files
have **distinct ARAM hashes**, so every file carries a genuine per-song image rather than 68 dumps of one
idle state. **The uniform load PC `$02A1` is a property of the dumper tool stopping the SPC at a fixed point
in its idle loop, not evidence of an idle dump.** *(An earlier revision of this section inferred the
opposite from the PC histogram alone; the hash test kills it. The 90-check instrument validation was
measuring a real instrument.)*

**[?] And whether music follows is a SEPARATE question.** Once the timer loop exits, the driver reaches
`$028C` and calls `$0D68`, the main-CPU command receiver of §5.1.1, which returns immediately when the port
is empty. **So the timer fix gets the driver to the music loop; whether it then advances a song depends on
the command stream.** That is not prejudged here — this document has already been wrong once by asserting a
mechanism it had not tested.

### 5.1.1 Why the port trace is NECESSARY, not merely plausible

**[V] `$0D68` — the routine the music loop calls — is the main-CPU command receiver, and it is
idle-driven:**

```
$0D68  F8 F4      MOV X,dp $F4     ; read main-CPU byte 0
$0D6A  F0 3B      BEQ $0DA7        ; nothing there -> RETURN
$0D6C  BA F6      MOVW YA,dp $F6
$0D6E  DA C3      MOVW dp $C3,YA
$0D70  BA F4      MOVW YA,dp $F4
$0D72  DA C1      MOVW dp $C1,YA
$0D74  C4 F4      MOV dp $F4,A
$0D76  64 F4      CMP A,dp $F4
$0D78  F0 FC      BEQ $0D76        ; wait for the main CPU to ECHO the byte back
$0D7A  5D         MOV X,A
$0D7B  10 0D      BPL $0D8A        ; then dispatch on X: $12DB, $0FFE, $0EE2, ...
```

**With no port traffic the routine returns immediately at `$0D6A`. The driver cannot advance a song without
main-CPU traffic, by construction.** That settles the route: replaying the main CPU's APU port writes is
**the necessary unblock**, not one option among several — and it also argues *against* the mid-playback
snapshot I had favoured, because such a snapshot would start from an unknown song state with no way to learn
what command stream produced it.

> **This reverses the recommendation in the previous revision of this section**, which suggested a
> mid-playback snapshot might be the cheaper route. It was written before `$0D68` was decoded. The
> handshake here is not a boot-time nuisance — it is the driver's command interface, and a `.spc` snapshot
> by definition contains no commands.

**And `EON`'s write path is confirmed from this direction too.** `$0E1E`–`$0E22` is
`MOV A,#$00 / MOV Y,#$4D / CALL $0655` — **`EON` is written `$00` on the per-frame path**, and the branch at
`$0E1C` (`MOV dp $C0,A`) is what carries a non-zero mirror value into it. So the non-zero `EON` in the
snapshots comes from the **loader/init** path (§5.2), not from a per-frame rewrite of a shadow. That
independently confirms §5.2's loader-loop finding from a second reading of the code.

### 5.1.2 The spin is a HARDWARE INVARIANT in the fixtures, and this line of enquiry is closed

**[V] The spin at `$02F1` is not an interpreter bug, not a counter, and not resolvable by any entry
choice.** The loop is:

```
$02EB  E4 BA      MOV A,$BA
$02ED  04 BB      OR  A,#$BB     ; IMMEDIATE $BB — this is `OR A,#imm`, not `OR A,dp`
$02EF  C4 02      MOV $02,A
$02F1  0B 02      ASL $02
$02F3  90 05      BCC $02FA      ; carry clear -> skip the body
$02F5  D8 05      MOV $05,X
$02F7  3F 43 0B   CALL $0B43
$02FA  1D         DEC X
$02FB  1D         DEC X
$02FC  4B BF      LSR $BF
$02FE  73 BF F0   BBC $BF.3,$02F1   ; branch back while bit 3 is CLEAR
```

**The entry value of `dp $02` is `~dp $BA`** — because `$04 BB` is an *immediate* OR, not a direct-page one.
**All 68 fixtures have `dp $BA = $00`, so `dp $02 = $FF` in every one**, and:

| iteration | `dp $02` | carry | body runs? |
|---|---|---|---|
| 1 | `$FE` | 1 | no |
| 2 | `$FC` | 1 | no |
| … | … | 1 | no |
| 8 | `$00` | 1 | no |
| 9+ | `$00` | **1 forever** | **no, forever** |

**Once `dp $02` reaches `$00`, `ASL $02` clears the carry forever, so `BCC` skips the body forever, so
`dp $BF` is never touched again** — and the exit test is on `dp $BF` bit 3. The loop is a **fixed point**.
Measured: `$BF` walks `$10→$20→$40→$80→$00` then `$00` forever, `$02` walks `$FF→…→$0F→$00` then `$00`
forever, **64 of 68 fixtures hit this trap and 0 ever reach the music loop at `$028C`.**

**And an interrupt cannot break it.** The IRQ rate was measured at 1 per 259,840 cycles while `LSR $BF` runs
every 26 — four orders of magnitude apart — and four different planted ISR variants all left it spinning.

> **This is a snapshot-method consequence, not a driver defect, and it closes this line of enquiry.**
> `dp $BA`/`$BB` are the driver's voice-request state, set by the game when it starts a track; **a dumper
> that loads the driver and the song data but never triggers playback leaves them at zero.** So these 68
> snapshots are *pre-playback* states: the song data is present and real (the eight track pointers resolve,
> §2.4), but the driver has never been asked to allocate voices.
>
> **The practical conclusion for the product: parsing FF5 songs from these snapshots is sound — the
> sequence data is intact — but re-running the FF5 driver cannot be made to play from them, and no amount
> of interpreter work will change that.** A mid-playback snapshot or a main-CPU port capture would be
> needed *for execution only*. **The decoder does not depend on either.**

**[V] And the `$B4`–`$C2` classification gained its first OBSERVED evidence — half of it.** A live
single-step of the prescan at `$062F` shows it executing real driver code and **setting `$00CF` bit N for
`$B4`/`$BB`/`$C2` and clearing it for `$B3`/`$C3`, recording the actual write value** (`$03` for `$B4`).
**But the consumption side — `$034B MOV A,$CF / AND A,$BF / BNE` skipping the key-off — is still read, not
observed**: both single-stepper attempts had harness bugs, so **there is still no KOFF/KON/ENDX on a live
voice and Q-14 stays open.** The split in evidence strength is deliberate — **the class decision is now
observed; the consequence is still inferred.**

### 5.1.3 The modulation task's scope, stated honestly

**[?] The docs/32 FF5 row is delivered with ZERO `[M]` numbers.** All 17 fields are present per effect,
every physical-unit field is marked `[U]` with the exact test that would settle it, and each is split into
"read from the code" versus "needs the trace". The dossier records the status as
**`BLOCKED_ON_MEASUREMENT`** with the reason above rather than presenting the row as finished.

**[V] And a warning about the numbers that must NOT be quoted:** a raw byte-frequency scan over the song
region gives `$D7` = 816, `$D8` = 207, `$D9` = 175 across 68 songs — **those are not usage counts.** In a
variable-length command stream an operand byte is indistinguishable from an opcode byte, so a raw scan
counts both. **The parsed census's figures are the ones that mean something** (`$D9` tremolo at 14 events
in 5 songs, §5.4), and the raw numbers are recorded here only so a future reader recognises them as noise
rather than discovering them and believing them.

### 5.2 Echo

**[V] Echo is PER-TRACK in FF5 — the same model as FF4, and a global echo boolean is exactly as wrong
here as it was for FF4.** The `$E2`/`$E3` handlers set and clear this track's own bit in a 16-channel
bitmap (`dp $C9` low byte, `dp $CA` high byte), recompute the `EON` shadow at `dp $C5`, and the
per-frame mixer writes that to DSP `$4D`. The track's own bit mask is at `dp $BF`, set per track by the
engine. So a track's echo can change mid-song, and two tracks can disagree.

Driver bytes, quoted: the handler table is split into low and high byte arrays
(`low[$182C + 2i]`, `high[$182B + 2i]`, indexed by `op - $D2`), giving `$E2` → `$084E`, `$E3` → `$0867`.
`$084E` does `CMP X,#$10 / BCS … / OR dp,dp $BF,$C9` and `$0867` does `TCLR1 !$00C9` — i.e. set-bit and
clear-bit on a bitmap. The DSP write itself is `$0655: MOV $F2,Y / MOV $F3,A / RET`, and the per-frame
EON write is `$0E20: MOV Y,#$4D / CALL $0655`. **[D]**

This matters directly, because docs/31 records that our converter emitted a *global* echo boolean for
FF4 and the **last track in tick order won** — which is the user-visible defect "reverb is not
triggering for the channels that they're set to". FF5 would fail identically under the same model.

**Echo command operand layouts, read from the handlers [D]:**

| op | name | operands | semantics |
|---|---|---|---|
| `$E2` | EchoOn | 0 | per-track: sets this track's bit in `dp $C9`/`$CA` |
| `$E3` | EchoOff | 0 | per-track: clears it |
| `$F5` | EchoVolume | 1 | **one operand sets BOTH `EVOL_L` and `EVOL_R`**, and the driver halves it: `operand >> 1`. Tracks ≥ 8 are ignored (`CMP X,#$10 / BCS`). |
| `$F6` | EchoVolumeFade | 2 | `(fade_length, target_volume)` in that order; step is `(target − current) / length` computed with `DIV`, stored as a 16-bit signed step |
| `$F7` | EchoFeedbackFIR | 2 | `(feedback, fir_set)`; `EFB ← operand1`; operand 2 is **masked with `AND A,#$03`**, giving a set index 0–3, then scaled by 8 and 8 taps copied from ARAM `$190F` to DSP `$0F … $1F` |

Two notes that a decoder or editor needs:

* **`$F5` is a one-operand command that sets a two-register value.** Modelling it as "volume = operand"
  would make every echo twice as loud as the driver's.
* **`$F7`'s FIR index is masked to 0–3**, so a malformed operand cannot run off the preset table. FF4's
  equivalent multiplied the index by 8 with **no** mask; FF5 is the safer of the two.
* `EFB` and the FIR are **chip-global**, so as in FF4 the last `$F7` in tick order wins — but the `EON`
  mask is per-track. An importer must preserve that distinction.

### 5.2.1 The echo templates

**57 distinct templates across the 68 snapshots — 56 across the 67 real FF5 songs — of which 52 are audible
and 5 are silent.** The table is read from each snapshot's captured DSP register block, and the complete
machine-readable version is the echo task's `templates.json`.

**[V] What varies and what does not, which is the whole character of FF5's reverb:**

| parameter | across all 57 templates |
|---|---|
| `EDL` (`$7D`) | **`$05` = 80.0 ms in every single template** |
| `ESA` (`$6D`) | **`$D2` in every single template** |
| `EFB` (`$0D`) | `$64` (78%) ×43, `$3C` (47%) ×5, `$00` ×3, `$50` (63%) ×2, `$78`/`$5A`/`$46`/`$4B` ×1 each |
| `EVOL` L/R (`$2C`/`$3C`) | `$19` (19.5%) ×25, `$28` (31%) ×11, `$3C` (47%) ×6, `$14` ×4, `$00` ×3, `$32` ×3, `$25` ×2, `$2A`/`$23`/`$2D` ×1 each |
| **`EON`** (`$4D`) | **37 distinct masks** — this is what actually distinguishes the templates |
| `FLG` (`$6C`) | `$10` ×33, `$00` ×16, `$18` ×4, `$16` ×3, `$1A` ×1 (bit 5 **clear** in all) |
| **FIR set** | **set 0 ×56, and nothing else** |
| `EVOL_L == EVOL_R` | in every template — **FF5 never pans its reverb** |

**[V] Three findings that fall straight out of that table:**

1. **FF5 seals the echo delay at 80 ms everywhere.** `EDL` and `ESA` never change, so **tone and amount are
   the only echo parameters this soundtrack varies** — the "space" is fixed by the driver.
2. **The four FIR presets at `$190F` are defined but almost never used: set 0 (a plain 80 ms delay line,
   identity filter, gain +127/128) is selected 56 times out of 56.** Sets 1–3 exist and are byte-identical
   to FF4's own presets, and FF5's music does not use them. So the perceived difference between songs is
   **wet/dry balance and which voices are routed**, not filter colour.
3. **The 37 distinct `EON` masks are doing most of the work**, which is exactly why the per-track routing
   finding of §5.2 matters: in this soundtrack the echo is shaped chiefly by *which voices are sent to it*.

**[V] And 5 templates are silent, for two different reasons** — worth distinguishing, because a template
table that lists them as if audible would mislead:

| reason | templates | songs |
|---|---|---|
| `EON = $00` — nothing routed to the echo unit | 2 | 7 (the Piano Lessons and others) |
| `EVOL` L/R = `$00` — the wet path is silent | 3 | 4 |

**Songs that differ by a single byte are called out** rather than merged: templates 2 and 3 differ *only* in
`EON` (`$0B` vs `$1F`), and templates 44/45/46 differ *only* in `EVOL` at `EON = $FF`. That granularity is
the point of building the table from the registers instead of from a preset list.

**The largest single template covers 7 songs** (the Piano Lessons), and **the modal configuration is
`EON` routed to some voices, `EFB` `$64`, `EVOL` `$19`, identity FIR, 80 ms** — a subtle, long, unfiltered
slap. That is FF5's house reverb, and the deviations from it are what make the dramatic cues sound different.

**[V] The four FIR presets, from ARAM `$190F`** (driver data, present verbatim and uniquely in the ROM at
file offset `0x41D5E` = `0x4044F + 0x190F`):

| set | bytes | DC gain |
|---|---|---|
| 0 | `7F 00 00 00 00 00 00 00` | identity, +127/128 |
| 1 | `0C 21 2B 2B 13 FE F3 F9` | +128/128 |
| 2 | `58 BF DB F0 FE 07 0C 0C` | −1/128 |
| 3 | `34 33 00 D9 E5 01 FC EB` | +13/128 |

**Sets 1–3 are byte-identical to FF4's four presets at ARAM `$1891`.** Same engine, same filter bank —
which is a useful cross-check on this document's whole approach, since two independent games agreeing
byte-for-byte on a filter table is not something a misread could produce.

> **Why the command semantics here are `[D]` and not `[M]`.** They were read from the driver's bytes, with
> the disassembler validated by locating `$0655` (the single DSP-write routine, which occurs exactly once
> in the 64 KiB). They have **not** yet been confirmed by executing the driver, because the interpreter
> (task-2) was still being built when they were written.

**[V] The `EON` write path is now fully explained.** The driver has a **per-voice DSP register loader loop
at ARAM `$0293`–`$02A1`** that reads a register id from one table and a value pointer from a second:

```
$0295  F6 DF 19   MOV A,!$19DF+Y   ; the DSP REGISTER ID
$0298  C4 F2      MOV $F2,A
$029A  F6 E7 19   MOV A,!$19E7+Y   ; a POINTER into the mirror
$029D  BD         MOV X,A
$029E  E4 00      MOV A,(X)        ; A <- mem[X]
$02A0  C4 F3      MOV $F3,A
$02A1  FE F2      DBNZ Y,$0295     ; Y = 8,7,...,1
```

**`$02A1` — the load PC of 61 of the 68 snapshots — is this loop's closing `DBNZ`.** The driver *idles*
there, which is why a ripper catches it: **the snapshot PC is a property of the dump, not of the song**, and
the seven files with other PCs were simply dumped at other moments.

The hypothesis is falsifiable, so it was tested — eight predictions, all confirmed:

| prediction | result |
|---|---|
| `DSP $4D` (`EON`) == `mem[$C5]` | **68/68** |
| `DSP $6C` (`FLG`) == `mem[$C8]` | 68/68 |
| `DSP $3C`/`$2C` (`EVOL` R/L) == `mem[$B4]` | 68/68 |
| `DSP $3D` (`NON`) == `mem[$C6]`; `$2D` (`PMON`) == `mem[$C7]` | 68/68 |
| `DSP $5C` (`KOFF`) == `mem[$BD]` | 66/68 |
| `DSP $4C` (`KON`) == `mem[$BC]` | 65/68 |

**The two near-misses are precisely the two registers the engine rewrites during playback, so a clean 68/68
there would have been the suspicious result.** Both mirror tables are byte-identical in all 68 snapshots.

> **The earlier confusion is worth recording as a trap, because a careful reader walks straight into it.**
> The block at `$0E10` is a **mute with a save/restore pair** — it stashes `A` at `dp $C0`, then zeroes four
> echo registers (`EON`, `EFB`, `EVOL_L`, `EVOL_R`). A reader who starts disassembling slightly earlier and
> runs forward concludes that **`EON` is forced to 0 every frame**. That is exactly what produced this
> document's earlier "both explicit writes store zero" note and an earlier report's claim that the same block
> writes `KON` (it writes `$4D` = `EON`; `KON` is `$4C`). **The live values come from the loader loop above,
> not from this block** — and the general lesson is that in this driver *nothing writes a DSP register as a
> constant you can grep for*: the register id is data, read from a table.

**[V] The static evidence, read from the DSP register block of all 68 snapshots**, which is the raw
material the template table is built from:

| register | value(s) across the set |
|---|---|
| `DIR` `$5D` | `$1B` — every song |
| `ESA` `$6D` | `$D2` — every song |
| `MVOL` `$0C`/`$1C` | `$7F` — every song |
| `EFB` `$0D` | `100`, `60`, `80`, `75`, `90`, `120`, `0` |
| `EVOLL`/`EVOLR` `$2C`/`$3C` | `0`–`60` |
| `EON` `$4D` | many distinct masks (`$0F`, `$42`, `$1F`, `$5F`, `$7F`, `$C7`, `$BF`, `$EE`, `$F0`, `$FF`, `$E7`, …) |
| `FLG` `$6C` | `0`, `16`, `22`, `24`, `26` |
| `FIR` `$0F`–`$1F` | 8 bytes, different per song |

**[V] `FLG` bit 5 (`0x20`) is the echo-write-disable bit — and it is CLEAR in all 68 files.** Measured
`FLG` (`$6C`) values are `0x10` × 37, `0x00` × 23, `0x18` × 4, `0x16` × 3, `0x1A` × 1, so **no FF5 song
has echo disabled by that bit.** Bit 4 (`0x10`, set in 45 of the songs) is the noise clock select, not
a mute. *(An earlier draft of this section warned that some songs were "configured but muted" via
`FLG` bit 5. That was wrong and is corrected here: the inaudible-echo songs are the ones whose `EVOL` is
zero — 121 Royal Palace, 123 Run!, 209 Waltz Suomi — plus the 12 songs whose `EON` mask is `$00`.)*

**[V] `EFB` and `EVOL` figures, stated in hex so the units cannot drift.** `EFB` (`$0D`) is `0x64` × 53,
`0x3C` × 5, `0x00` × 4, `0x50` × 2, and `0x78`/`0x5A`/`0x4B`/`0x46` × 1 each. `EVOL`
(`$2C`/`$3C`) is `0x19` × 34, `0x28` × 12, `0x3C` × 6, `0x14` × 4, `0x00` × 4, `0x32` × 3, `0x25` × 2,
`0x2A`/`0x2D`/`0x23` × 1 each. So the house default is `EFB = 0x64` (78% feedback) with `EVOL = 0x19`
(19.5% wet) — a materially drier default than FF4's `0x46`/`0x23`. *(The first draft of this table
printed these as decimals ("100, 60, 80, 75, 90, 120") which reads as if the registers were
percentages. They are not; they are 0–127 chip values.)*

Because these bytes are a **mid-song snapshot**, they give a song's actual settings but not the order
the driver wrote them in and not whether a track changed echo mid-song. Claims of the second kind need
the driver's handlers (§3) or a trace, and are tagged accordingly.

### 5.3 Envelopes — ADSR and GAIN — ANSWERED

**The user's question, verbatim: *"I believe they used mostly ADSR for volume changes in the instruments in
this but it would be interesting to see if they used GAIN envelope."* The answer is a clean NO — FF5 uses
hardware ADSR, and GAIN mode is structurally impossible in this driver.**

**[V] ADSR1 is written at exactly one site (`$0945`) and ADSR2 at exactly one site (`$094C`)**, both from
the per-voice shadows `$FC80+X` / `$FC81+X`.

**[V] GAIN is written EXACTLY ONCE, at boot, to `$A0` for all eight voices — and never modified again.**
The evidence is the fixtures themselves and needs no driver code at all: the S-DSP's power-on value for a
voice's GAIN register is `$00`, yet **all eight GAIN registers hold `$A0` in 67 of the 68 snapshots**:

```
voices 0..7 ($07, $17, ... $77):
  67 files  A0 A0 A0 A0 A0 A0 A0 A0     <- not the boot value; something wrote it
   1 file   00 00 00 00 00 00 00 00     <- ff6FierceBattle_ff5.spc, the excluded foreign outlier
```

That is **544 observations**, and the code behind it is the boot block at `$023B`:

```
$023B  8D 07      MOV Y,#$07        ; literal low nibble 7 = voice 0's GAIN
$023D  CD A0      MOV X,#$A0
$023F  CB F2      MOV $F2,Y         ; direct port write
$0241  D8 F3      MOV $F3,X         ; write $A0
$0243  DD         MOV A,Y
$0244  60         CLRC
$0245  88 10      ADC A,#$10        ; next voice's register base
$0247  FD         MOV Y,A
$0248  10 F5      BPL $023F         ; loop while the byte stays positive
```

Traced, it writes `$07 $17 $27 $37 $47 $57 $67 $77` — all eight voices' GAIN — with `$A0`, terminating when
the register number reaches `$87`. **That matches the 67/68 snapshot pattern exactly, down to the value.**

> **Correction, and it is the most instructive near-miss in this round.** An earlier version of this
> section claimed **"GAIN is never written as a voice register"**. **That is false**, and it was closed *and
> then refuted* rather than left open. The enumeration behind it was sound on the three routes it checked —
> 18 `MOV Y,#imm` sites calling `$0655`, 13 direct `$F2` writes, and 2 occurrences of the computed
> `(v<<4)|n` idiom — and **the site hid at their intersection**: `$023F` is one of the direct `$F2` writes,
> but its `Y` is set by a **literal** `MOV Y,#$07` one instruction earlier, so the "literal" route assumed
> the "direct write" route covered it and vice versa. **Neither did.**
>
> **This is the third instance in this round of the same failure shape** — after the tiling audit that was
> worth 0.3%, and the EON search that could not see a computed register selector. **A claim closed by
> enumeration is only as good as the routes the enumeration imagined**, and this document now treats
> "enumerated, therefore closed" as a claim needing attack rather than a settled one.

**The user's actual question is still answered NO, and now with better evidence.** GAIN holds **one constant
value across all 68 songs and all 8 voices** — which is the *persistence* argument, and it is stronger than
the enumeration was: if the note path wrote GAIN per note, the registers would vary. **The envelope is ADSR,
not GAIN**, and the per-instrument envelope comes from `$EB`–`$EF` and the `$1A80` table.

**One caveat, and it is now SETTLED rather than open.** The S-DSP uses `GAIN` only when ADSR1 bit 7 is
**0**, and the driver forces that bit **1** at `$092A` for every program. So the `$A0` is **written and then
ignored** — the voice is in **ADSR mode**.

> **[V] And that was decided empirically, not from the datasheet.** A hardware trace was read first as
> "the voices run in GAIN mode, so the GAIN finding is confirmed on hardware" — and that reading was
> **withdrawn after challenge**, because the same trace showed `ADSR1 = $FF`. The question was then settled
> from data already on disk: **a fixed-gain setting would hold `ENVX` flat, and what is observed is a smooth
> multi-frame decay** —
>
> | voice | longest monotonic `ENVX` fall | slope |
> |---|---|---|
> | V0 | 57 frames (125 → 44) | 1.42 /frame |
> | V1 | 26 frames (121 → 0) | 4.65 /frame |
> | V2 | 26 frames (121 → 0) | 4.65 /frame |
> | V3 | 51 frames (125 → 27) | 1.92 /frame |
>
> **That is an ADSR envelope running.** `ADSR1` bit 7 is set in every voice of every file sampled
> (218: `FA,FF,FA,FA,F6,F6,F6,F6`; 129, 103 and 101: `$FF` ×8), with `GAIN = $A0` on all eight voices
> throughout. **So: `GAIN` is written exactly once at boot, is inert, and the envelope is ADSR** — which is
> the original conclusion, now reached by a route that can fail. Q-21 is closed.

**[V] The per-instrument ADSR record is exactly 2 bytes, with no GAIN byte:**

| table | address | stride | field 0 | field 1 |
|---|---|---|---|---|
| ADSR | ARAM `$1A80` | 2 bytes, indexed by `Y = 2 × program` | → `$FC80+X` → DSP **ADSR1** | → `$FC81+X` → DSP **ADSR2** |

Loaded by `$EF` (at `$0984`) and by `$EA ProgChange` (at `$08F5`). Field positions were re-derived from the
handler masks and match the S-DSP exactly: **ADSR1** = bit 7 ADSR-enable / bits 6–4 DR / bits 3–0 AR;
**ADSR2** = bits 7–5 SL / bits 4–0 SR.

**The `ADSR1` column is uniform after all, and getting there took two corrections in opposite directions.**
The table holds **42 real entries**; programs 42–63 are unused slots whose bytes read `00 00` in both parallel
tables. Over those 42 entries, measured directly:

```
ADSR1: $FF for all 42   —  a single value; ADSR1 carries no musical information in FF5
ADSR2: $E0 x13, $FF x24, $E1 x2, $EC/$F0/$F2 x1 each
```

> **Correction history, kept because the error was mine and it nearly shipped.** The first draft of this
> section said `ADSR1` is `$FF` for all 64 programs. That was written from a source marked `[?]` and
> promoted to `[V]` here — wrong. It was then "corrected" to "*NOT* uniform: `$FF` in 42 of 64, `$00` in 22",
> which was **also wrong**, because the 22 `$00` values are the unused slots 42–63, not records. Counting the
> table's real extent — 42 entries, which the parallel tuning table confirms by ending at program 8 — gives
> the original claim, now actually measured: **`ADSR1` is `$FF` throughout the real table.** The lesson is
> that "not uniform" and "uniform" can both be produced from the same bytes by choosing a different extent,
> so **the extent has to be established before the uniformity of a column means anything.**

| programs | `ADSR2` | meaning |
|---|---|---|
| 0–7 | `$E0` | SL 7, SR 0 — instant attack, full sustain, **no decay** |
| 8–31 | `$FF` | SR 31 |
| 32–33 | `$E1` | |
| 35 | `$EC` | |
| 40–63 reserved; 36–39, 40+ per song | `$E0`, `$FF`, `$F2`, `$E8`, `$EA`… | |

So for the resident instruments there is **no hardware decay**, and per-instrument envelope must come from
the `$EB`–`$EF` commands.

**[V] The tuning table at `$1A00` covers only the 8 resident programs and then stops.** Its first
**16 bytes are identical in all 68 files** — `E0 A0` ×4 then `00 00`, `E0 A0` ×3, `00 00` — i.e. programs
0–3 and 5–7 tuned to `$A0E0` with **program 4 reading `$0000`**, and `$1A10` is the first byte that differs
between snapshots. Programs 8 onwards read `$FFFF` or `$0000` and are **uninitialised memory, not records**:
they are exactly the bytes that differ between snapshots in only a handful of files, which is the signature
of driver scratch rather than a table.

**[V] There is no software volume-envelope program table.** ARAM `$F900`–`$F940` is **all zero** in the
snapshot, and the per-tick volume code at `$0A62` contains no table read — it is `ADDW YA` against a step.
**FF4's `$DC` has no FF5 analogue: `$D3`'s arithmetic ramp replaced it.**

> **A false positive worth recording, because it is exactly how "I found a pointer table" happens.** A naive
> scan finds twelve "ascending pointer runs" in the driver region. **Every one is a misaligned read of the
> handler table itself** — the word at `$182F` reads `$0730`/`$073C`/`$0778`/`$07B7`, which are the handlers
> for `$D4`/`$D5`/`$D6`/`$D7` read one byte off. Nothing is there.

### 5.3.1 Volume and expression: the `$D2` / `$D3` laws, with the FF7 mapping

**[V] `$D2 <v>` is a TRUE IMMEDIATE** — a per-voice volume stored at `$FA01` (integer; `$00` goes to the
fraction at `$FA00` and clears the fade counter at `$FA80`). Range 0–255. **Because it is immediate, it
cancels any running fade.** This is the command the user calls *expression*.

**[V] `$D3 <len> <target>` is a fade, and length 0 degenerates to `$D2`** (`BEQ $06A2`). The ramp is
**linear via a 16-bit signed fractional step**: the step `(target − current) / length` is computed **once**,
then accumulated into `$FA00`/`$FA01` each tick by the stepper at `$0A62` (`ADDW YA,dp $34`). One volume unit
therefore takes exactly `length` ticks.

> **CORRECTED 2026-10-14: THE `$06CA`/`$06CF` ADDRESSES IN THE SENTENCE ABOVE ARE NOT IN THE DRIVER IMAGE, SO
> THE STEP-COMPUTATION SITE IS NOT YET LOCATED.** The search that showed it, so it can be re-run rather than
> trusted: scan every `3F lo hi` (`CALL`) and `5F lo hi` (`JMP`) in ARAM `$0200`–`$1900` and count the
> references to the address. `$06CA` and `$06CF` have **zero**; so do `$06A2`, `$0690`, `$0680` and `$06B6`,
> which the paragraph quotes as the `$D3` handler region and the `BEQ` target — the bytes at `$06A0`+ are
> ordinary handler code, not that routine. **No replacement address is offered here on purpose**: an honest "the
> step site is not yet located" is worth more than a second unverified address, and this is the same class as
> the two readings this round withdrew (an address quoted from a draft and never re-checked against the image).
> What the same search DID establish is in §11.8: the stepper `$0A62` is called from `$0362` and `$03DD`, both
> inside the routine whose entry is `$0304` (the tempo arithmetic of §7.3g), whose only reference is a `CALL`
> from `$02C5` — so the stepper is on the TICK-side routine, and the "one unit per tick" reading is consistent
> with that. The carry gate (`$0350`–`$03E0`) is the one remaining check.

**[V] A fade that reaches its target — or reaches 0 — simply stops the counter. It does NOT key the note
off**, so a note can be left playing silently. That distinction matters for an importer: a fade to zero is
not a note end.

**The FF7 mapping** (names and operand counts taken from docs/10's FF7 table, not invented):

| FF5 | FF7 | note |
|---|---|---|
| `$D2 <v>` | `0xA8 Expression <v >> 1>` | |
| `$D3 <len> <target>` | `0xA9 ExpressionFade <len> <target >> 1>` | |
| `$D3 0 <target>` | `0xA8 Expression <target >> 1>` | the degenerate case |
| `$F8 <v>` | `0xA3 Volume <v >> 1>` | chip-global, not per-track |
| `$EB`/`$EC`/`$ED`/`$EE` | `0xAD`/`0xB0`/`0xAF`/`0xB1` Adsr… | |
| `$EF` | `0xB3 ResetAdsr` | |

**The converter MUST halve every volume**, because the mixer does `LSR A` at `$0C9A` before the DSP's 7-bit
volume registers. And docs/27 §7's direction trap applies identically: **emit an explicit starting `0xA8`
before the first `0xA9`**, or the fade runs from the wrong place.

### 5.4 The effect census — which effects FF5 actually uses

**[V] Corrected after the header fix of §2.4.** The first census ran on the wrong pointer array and its
counts were void; the corrected walk gives **45 of the 63 songs that had any walkable track, with four
further songs failing on all eight** — 111 Tenderness in the Air, 131 My Home Sweet Home, 209 Waltz Suomi
and 222 The Prelude. The arithmetic closes: 45 + 18 + 4 = **67 songs**, and 324 OK + 104 LOOPING + 108
FAILED = **536 tracks = 67 × 8**. `ff6FierceBattle_ff5.spc` is excluded.

**[V] All 108 failures share one cause — `desync: static $ADDR`.** The walk fails a track when it enters an
address that is byte-identical across all 68 snapshots, i.e. when it walks into the driver's static region.
That is a single, sound desync detector rather than a mixed bag of error conditions.

**[V] The static/varying split is double-sourced.** The census reports `static_addresses: 22864`, and the
verification task's independently written ground-truth harness measured **22,864 ARAM bytes identical across
all 68 files** by a completely different method. Two independent measurements, same number.

> **[?] THE EFFECT TOTALS BELOW ARE PROVISIONAL, and the reason is stated rather than buried.** Each opcode
> entry carries `occurrences`, `occurrences_song_owned` and `occurrences_shared`, and those sum exactly
> (12,339 / 12,339 / 0). But **there is no field separating the bytes consumed by failed tracks from clean
> ones**, so whether the 108 failed tracks' bytes are *inside* the 12,339 cannot be determined from the
> artefact. If they are included, every effect count is inflated by precisely the bytes the walk is known to
> be reading at the wrong alignment. **A `occurrences_walk_clean` field would make this checkable, and
> re-running the walk with the relative jump base applied (§4.1) may change the failure count and therefore
> the totals.** Until then these are counts, not measurements — and that distinction is the whole point of
> this document.

**[V] `occurrences_shared` sums to 0** — the walk carves out an exception for the shared phrase bank and the
exception never fires, so nothing is ever attributed to the bank.

> **The base-add was tried as the explanation for that, and it is NOT the fix — reported as a negative.**
> The `$FA` handler at `$0996` really does contain `ADDW YA,$06` and really does store the sum into the
> track-pointer table at `dp $0C+X`/`$0D+X`, so the operand is **not** a bare absolute address. But
> re-walking with `dest = dp[$06/$07] + operand` produces the **wrong signature**: clean terminations
> *fall* (213 → 134) while loop-backs *rise* (284 → 395), with failures falling 39 → 7. **A correct jump
> convention should produce more walks ending cleanly, not more that cycle** — that pattern is what a
> *randomised* destination looks like, since most 16-bit values land somewhere in the song region and the
> desync detector stops firing.
>
> **And `dp $06`/`$07` is not a plausible song base: it takes 65 distinct values over 67 songs**, ranging
> from `$14B0` to `$F63C` — the look of an ordinary runtime variable, not a copy base. **Reading it from a
> snapshot rather than at the instant the jump executes is exactly the trap this document warns about
> elsewhere**, and it was walked into here.
>
> **So the `$FA` operand is relative `[V]`, its destination is unknown `[?]`, and 0 tracks reach the shared
> bank under *either* convention.** The single-cause story — that the relative-operand bug explains the 108
> failures, task-5's withdrawal *and* `occurrences_shared == 0` — is **retracted**: it needed the correct
> base, the base is not obtainable statically, and **"the failure count moves" is therefore not evidence
> that the convention was the bug.** Settling it needs `dp $06`/`$07` read at the instant `$FA` executes —
> an interpreter or emulator measurement (Q-17), not another static walk.

**[V] The two walkers are now RECONCILED, and the census's figures are double-sourced.** An independently
written walker at first reported 39 failures against the census's 108 — a 2.8× disagreement — and instead of
leaving two unexplained numbers, the semantics were extracted and flipped one at a time:

| variant | OK | LOOPING | FAILED |
|---|---|---|---|
| **the census's semantics, re-implemented independently** | **324** | **104** | **108** |
| what the census actually reported | 324 | 104 | 108 |
| + a "any revisit = LOOPING" limit instead of six allowed revisits | 248 | 229 | 59 |
| + a "`$F1` ends the track" model instead of following the loop count | 210 | 283 | 43 |
| + a wrong `$F9` operand offset | 333 | 104 | 99 |
| + a range guard | 324 | 104 | 108 — **never fires, contributes nothing** |
| all four together (the second walker) | 213 | 284 | 39 |

**The second walker was the anomaly, not the census.** The direction is explained by a mechanism rather
than asserted: the census's semantics walk *further* — six permitted revisits and a followed loop count — and
walking further means more opportunities to step into a static address, which is exactly the direction the
gap ran. The arithmetic is **not additive** (those are four separate single flips from the baseline and they
interact), which is stated rather than smoothed into a clean decomposition.

**[V] And the criterion is not the source — measured, not assumed.** Both walkers test the identical
predicate (address byte-identical across all 68 snapshots, outside the shared bank) over the identical
22,864-byte set, recomputed independently:

| | FAILED | LOOPING | OK | total steps taken |
|---|---|---|---|---|
| the census's walker | 108 | 104 | 324 | **62,532** |
| the second walker | 39 | 284 | 213 | **30,356** |

**Same predicate, same set, same code path — the only difference is how far each walk travels.** The census's
travels **2.06× further** and fires **2.77× more often**; the failure count scales with trajectory length
exactly as the mechanism predicts. **So the second walker does not enter static addresses without firing,
and the census does not fire where the other would not — the second one simply stops earlier, before
reaching the predicate.** The census needs no re-walk.

**[V] `$F9`'s operand order is `count, dest_lo, dest_hi` — count FIRST — read from the driver's own handler**
at ARAM `$09A8`, not by analogy to FF4:

```
$09A8  C4 36     MOV $36,A        ; byte 1 -> dp $36  = the COUNT, fetched first
$09AA  3F 9C 05  CALL $059C
$09AD  C4 34     MOV $34,A        ; byte 2 -> dp $34  = address LOW
$09AF  3F 9C 05  CALL $059C
$09B2  C4 35     MOV $35,A        ; byte 3 -> dp $35  = address HIGH
$09C1  2E 36 08  CBNE $36,$09CC   ; compare the count
$09C4  BA 34     MOVW YA,$34
$09C6  7A 06     ADDW YA,$06      ; <== $F9 ALSO adds the base from dp $06/$07
```

This matches docs/24's FF4 record (`F5 count,dest`) and it was worth 9 tracks in the reconciliation.

**[V] The relative-operand behaviour is a FAMILY property, not a `$FA` quirk.** `$F9` contains
`ADDW YA,$06` too, so **both** members of the jump family add `dp $06`/`$07` to their operand. The operand
is therefore not a bare absolute address for either — while the *destination* stays unknown for both, for
the same reason (§4.1): the base is a runtime value. The census's `$F9` destinations are missing the
base-add exactly as its `$FA` destinations are, so this is one open question, not two.

| effect | occurrences / songs | | effect | occurrences / songs |
|---|---|---|---|---|
| `$E5` octave up | 2354 / 58 | | `$D4` pan | 648 / 35 |
| `$E6` octave down | 2321 / 56 | | `$D6` **pitch slide** | 563 / 13 |
| `$D2` volume | 1391 / 42 | | `$EA` prog change | 734 / 36 |
| `$F1` loop end | 1352 / 56 | | `$E4` octave | 724 / 57 |

*Provisional, per the caveat above.* **Rarest observed:** `$E7` 1/1, `$F7` 1/1, `$F8` 2/2, `$E8` 3/2,
`$D8` vibrato-off 4/3, `$F9` 6/5. **Tremolo is real but rare — `$D9` 14 occurrences in 5 songs** — so the
user's uncertainty about tremolo was well founded.

**[V] The echo commands are almost never used per-track: `$F5` EchoVolume never occurs in any song (0), and
`$F6` EchoVolumeFade never occurs (0).** `$F7` EchoFeedbackFIR occurs **once, in one song**. That is
stronger than a bare zero would be, because `$F7` surfaced only as the walk improved — the two that stayed
at zero did so while the walk got better, not worse. **This supports "echo is configured at boot, not driven
per track"** for the FF5 soundtrack, and it is why §5.2's template table is built from the snapshots'
captured echo registers rather than from sequence events.

**[V] Portamento is rare, as the user suspected:** `$D6` appears 563 times but in only **13 of 67 songs**.

**[?] A warning about the walk's remaining 108 failures, and a failed "improvement" worth recording.** An
attempt to decode *through* the static driver region — so that tracks ending in a shared phrase could
complete — reached 10,790 static addresses spanning `$001C`–`$FA0A`, i.e. it decoded roughly 22 KB of driver
**machine code as notes** and "observed" `$F5`/`$F6`/`$F7` purely out of code bytes. A zero-failure result
was an artefact of removing the walk's only falsifier. The attempt was abandoned and the strict walk kept.
**A separate hypothesis — that the failures would be dominated by tracks containing a relative `$FA` — was
tested and refuted: only 12 of the 108 failures have `$FA` anywhere in their consumed bytes, and none has
`$F9` without `$FA`.** That is a correlation rather than a cause, since a raw byte search cannot tell an
opcode from an operand; the causal test is to re-walk with the base applied.

---

## 5A. Method lessons — checks that looked like proof and were not

This section exists because **eight** separate checks in this round passed while proving nothing or less
than they appeared to, and each was caught only by attacking the check rather than the claim. They are
recorded here, not in a scratch file, because the next round on any Akao target will be tempted by the same
eight.

### 5A.1 A tiling or gap audit is nearly information-free on the SPC700

The SPC700 has **no illegal opcodes**: every one of the 256 byte values decodes as *something*. So a check
of the form "walk the region following operand widths and confirm the decode tiles it with no gaps and no
overlaps" can only fail at the far boundary — and it will usually land exactly on that boundary, because
the region genuinely ends where the driver ends.

**Measured, by null test:** tiling `$0200`–`$19FF` produced 2,964 instructions ending precisely at
`$1A00`, the driver's own boundary, which reads as strong corroboration. The author then corrupted one
opcode's length at a time — 2,773 corruptions — and re-ran the check. **It caught 0.3% of them.** A 2,964-
instruction tiling is therefore worth almost nothing as evidence for an opcode table.

**Consequence for docs/24:** §11 cites a gap/tiling audit as support for its 1,902-instruction walk over
the FF4 driver. That citation must not be read as proof of the decode. It is a necessary-but-weak
condition, and on this ISA it is close to vacuous.

**What does work** is the opposite shape of test: corrupt one table entry at a time and confirm a
*validator* that consumes the table notices. One task's Mesen-based validator was checked this way —
one in-memory table entry corrupted per run — and caught **15 of 15**; that is real evidence, and it is the
standard the rest of this round's tools are held to.

### 5A.2 A constant sub-range inside a varying region will fool you

`$2C00`–`$2C7F` is byte-identical across songs. That makes it look like a shared table, and a five-song
check "confirms" it. But `$2C00` sits inside the range `$1B20`–`$2FB8`, which **does** vary per song — and
only the full 68-file comparison exposes that. An early draft of this document came within one step of
publishing `$2C00` as the song header on five songs' evidence.

**The rule: never generalise a constant sub-range to the region containing it.** Only the whole-corpus
comparison counts, and the whole-corpus comparison has to be *computed*, not estimated from a sample.

### 5A.3 A sanity check whose pass rate is explained by a refuted hypothesis is not a check

A header check reported "48 of 68 headers valid". That reads like a result. It was not one: the 20
"failures" were an artefact of the very hypothesis (a fixed header block) that the same check was later
used to refute. A pass rate is only meaningful when the check's failure mode is independent of the claim
under test.

### 5A.4 A tool that returns plausible wrong numbers beats one that fails

The Mesen MCP `read_memory` call takes `memory_type` as an integer (§7.1). Passing the documented-looking
`"memoryType":"SpcRam"` string does not error — it silently falls back to the SNES CPU bus and returns
plausible bytes. Before that was caught it produced an all-zero DSP trace that would have been quoted as a
measurement. The general form: **when a tool has a silent fallback, test that the *right* data came back,
not merely that the call succeeded.**

### 5A.5 A correct observation can carry an incorrect headline

The sample directory's second field is a **loop address**. The finding was reported as "the second field is
the sample's **byte END**, not a loop point", and it was based on a real and correct observation: the field
does **not** give the sample's length, and for 408 entries it equals the start address without the sample
being zero length.

The observation was right; the headline was wrong; and the headline was the part everyone would act on.
Classifying all 1,221 entries showed **978 (80%) put the field strictly *below* the measured data end**,
where it cannot be an end at all — so an importer following the headline would have **discarded a correct
loop point for 966 entries**. The real rule, which the author's own §3.2 data already supported, is
"a loop address, not a length".

**The general lesson: separate "what this field does NOT mean" from "what this field DOES mean", and state
the positive claim with its own evidence.** A negative observation arrived at carefully is not evidence for
a positive claim arrived at by elimination.

### 5A.6 A test that passes for a large class of wrong inputs is not evidence

Three separate checks in this round passed while proving almost nothing, and they share one shape:

1. **A tiling audit on an ISA with no illegal opcodes** (§5A.1). Every byte decodes as something, so the
   check passes for almost any table. Measured: it catches **0.3%** of single-entry corruptions.
2. **A header sanity check whose "failures" were not failures** (§5A.3). The 48-of-68 pass rate was
   explained by the very hypothesis it was supposed to test.
3. **A ROM-base test used to argue that a value is a pointer.** A window taken from *any* address inside a
   chunk copied from ROM matches at that chunk's base — so the test answers "is this address inside a copied
   region", which is true for most of the song area, and **cannot distinguish a real pointer from an
   interior address.** That is why the wrong header survived it: four of the twelve values really were
   pointers, and the test treats both cases identically.

**The rule: before quoting a test, ask what class of wrong answers it also accepts.** If the answer is
"most of them", the test is a consistency check at best, and must not be reported as evidence.

The positive counterpart, which is what actually settled the header: **the shift test.** Four addresses
within 6 bytes of one another whose contents are the *same run of bytes at four offsets* cannot be four
track starts — and that is arithmetic on the values, requiring no ROM and no base. A test is worth quoting
when its failure mode is genuinely reachable.

### 5A.7 A claim closed by enumeration is only as good as the routes the enumeration imagined

**This is the third instance of one failure shape in this round**, and the instance that cost the most.

The claim was "GAIN is never written as a voice register". It was closed by an enumeration across **three
routes**: 18 `MOV Y,#imm` sites that call the DSP-write routine `$0655`, 13 direct `$F2` writes, and the 2
occurrences of the computed `(v << 4) | n` register idiom. The enumeration was sound on every route it
checked. **The site was at their intersection:** the boot block at `$023F` is one of the **direct `$F2`
writes**, but its `Y` is set by a **literal** `MOV Y,#$07` one instruction earlier — so the "literal
immediate" route assumed the "direct write" route covered it, and the "direct write" route assumed the
literal route did. Neither did.

**It was refuted by the fixtures alone, with no driver code:** the S-DSP's power-on GAIN value is `$00`, and
all eight GAIN registers read `$A0` in **67 of 68** snapshots. That is 544 observations pointing at a write,
and it is a one-command check that nobody ran because the claim looked closed.

The two earlier instances, for the pattern:

* **A tiling audit** (§5A.1) that samples a region it cannot fail in, because the ISA has no illegal opcodes.
* **The EON search** (§5.2) that looked for a **constant** register number in a driver that sets the
  register **indirectly** from a table.

**The rule: state a closure by enumeration as "the routes I imagined account for it", and name the routes.**
Then either attack it or leave it on the unendorsed list — because a claim that looks settled is exactly the
one nobody checks, and this one survived being *closed by its author* and read as settled until an
adversary happened to test the fixtures instead of the reasoning.

**Corollary, and it is the practical one: a claim's own author is the worst-placed person to decide it is
closed.** All three instances were closed by the person who did the work, in good faith, with a real
enumeration. The check that killed this one took one command and needed none of their code.

### 5A.8 Null-test the validator's COVERAGE, not just the validator

A validator was null-tested the right way — import the module, corrupt one table entry in memory, re-run,
confirm it is caught — and it passed **15 of 15**, which was reported (and repeated in this document) as the
strongest tool validation of the round.

**It was not enough, and the author of the validator found the hole themselves.** Those 15 corrupted entries
were chosen from opcodes whose encoding the validator *checks explicitly*, and **the table was actually
broken in a place it never looked**: all 32 `BBS`/`BBC` opcodes were one byte too long, which the validator
could not see because it derived those from a template pattern its coverage did not exercise. Every byte
still decoded as a plausible instruction, so nothing else noticed either.

**The rule: a passing null test tells you the validator works on the inputs it exercises. It does not tell
you which inputs those are.** State the coverage of a null test — how many entries, and chosen how — or the
pass rate means less than it appears to. "15/15" from a hand-picked set is a different claim from "256/256
exhaustive", and this round published the former as though it were the latter until the author caught it.

### 5A.9 An error that makes the numbers look better is the one that does not get questioned

**The single most useful lesson of the round, and it came out of a tally rather than a test.** Six arithmetic
errors were caught here. Recording who caught them, and **which direction each pushed**, produces a pattern
that is not random:

| # | the error | caught by | direction |
|---|---|---|---|
| 1 | BPM and ticks-per-second columns conflated | a second author | neutral (both looked wrong) |
| 2 | the driver's init value chosen as the tempo default | the author, on computing the magnitude | **reassuring** — a defensible-looking default |
| 3 | ceiling quoted as 45.45 where the operand is a byte (45.28) | **a proof harness, not a person** | neutral |
| 4 | a beat-unit conversion applied to a formula that had already done it | the Lead, on recomputation | **reassuring** — it made an impossible tempo law look correct |
| 5 | period/BPM direction inverted, so "too slow" read as "too fast" | a second author, by **running the shipped function** | **reassuring** — it argued the conversion was already in range |
| 6 | a numeric instruction from the Lead, refused and disproved by measurement | a second author | — |

**Three of the six were the Lead's, and two of those three pushed the numbers in the reassuring
direction.** Error 4 is the clearest: a wrong tempo law was declared "not broken at all" on the strength of
an invented factor of 4, and it took a recomputation from first principles to show the formula already
contained the conversion. Error 5 argued the converted output was fine when it was four times too slow.

**The rule: when an error makes the result look better — in range, plausible, in proportion, or
"already correct" — it is the error that survives review, because nothing downstream fails.**
Errors that make things look worse announce themselves: a suite goes red, a file will not play, a number is
obviously absurd. **An error that makes things look right has no symptom.** So the checks worth spending time
on are the ones that can contradict a *satisfying* answer, which is why the proof harness that caught error 3
— by asserting a magnitude a test could refute, rather than describing it in a comment — was worth more than
any amount of careful re-reading.

**And the process rule this round converged on, adopted by both authors before it ended: a numerical
disagreement is settled by compiling and running a few-line program against the shipped function, not by
argument.** Errors 5 and 6 were both resolved that way, in minutes, after paragraphs of reasoning had failed
to settle them. **The name of a quantity is not its definition** — "period" reads like a duration, and
reading it that way inverted a conclusion that a table two lines above had already stated correctly.

---

## 6. Instruments, samples and song naming

**[V] The sample directory has 42 entries, and its second field is a LOOP ADDRESS — not a byte end, and
not a length.** `DIR` (`$5D`) is `$1B` in all 67 FF5 snapshots. The table at ARAM `$1B00` is 4-byte
entries `(start, loop)`:

* **slots 0–7 are RESIDENT** — identical in every song: start addresses `$4800 $4824 $4848 $486C
  $48AB $48D8 $48EA $48FC`, and the BRR END flag of each lands exactly on the next slot's start
  (`$4800→$4824→$4848→$486C→$48AB→$48D8→$48EA→$48FC→$490E`). They correspond to the 8 resident samples.
* **slots 8–31 are EMPTY** — `$FFFF`, except in 123 Run! and 233 Piano Lesson 8, which zero-fill that
  range instead. Either way, zero usable samples there.
* **slots 32–41 are the song's own 10 samples** — every song loads exactly ten, and always in these
  slots. That is the per-song instrument set.
* slots 42–63 read `$0000` and 64–127 are sequence bytes: **uninitialised memory, not samples.**

**How the field's meaning was settled.** Every DIR entry of every snapshot was classified — 68 files × 42
slots = 1,221 non-empty entries — by walking 9-byte BRR blocks from each `start` and comparing the second
field against the address past the END-flagged block, and against where the LOOP flag occurs:

| case | count |
|---|---|
| second field **strictly inside** `(start, data_end)` | 570 |
| second field == `start` | 408 |
| second field == `data_end` | 153 |
| second field outside `[start, data_end]` | 90 *(see caveat)* |

**978 of 1,221 (80%) put the field strictly below the measured data end**, where it cannot be an end at
all — the block data continues past it and the final block carries the END flag. **966 entries have a LOOP
flag set and the field strictly inside the range**, which is exactly what a loop address predicts; while 40
entries have **no** loop flag anywhere and the field nowhere near a data end, where the end-reading fails
outright. The decisive counterexample is resident slot 7: its second field equals its own start while its
data runs on to `$490E`, so under the end-reading that sample would be **zero bytes long**.

*Caveat, disclosed rather than hidden:* the classification walk stops at the **first** END flag, so for
samples with an END before the last block (84 such cases) the measured `data_end` **understates** the real
extent. That accounts for the 90 "outside" entries, which are therefore claimed as evidence in neither
direction.

> **Correction, recorded in place.** An earlier draft of this document stated that the second field is "a
> byte END, not a loop point". **That was wrong and it is refuted by the table above.** What survives from
> the original finding — and it is the operationally important half — is that **`loop − start` is not the
> sample's length**: length has to come from the BRR block walk, because 408 entries have `loop == start`
> without being zero-length. An importer acting on the erroneous headline would have **discarded a correct
> loop point for 966 entries**. The correct statement is: **the field is a loop address; it is not a
> length.**
429 of 557 in-bank occurrences carry no END flag anywhere, and roughly 64% of FF5's samples are pure
loops, which is how a 10-sample budget fits sustained strings into ARAM.

**[V] The per-instrument records are two 2-byte-stride tables in ARAM, each exactly 8 entries:**

| table | address | entries | contents |
|---|---|---|---|
| tuning | `$1A00` — `$1A0F` | 8 | `u16` per patch — entry 0 is `E0 A0` = little-endian `$A0E0` |
| ADSR | `$1A80` — `$1A8F` | 8 | two bytes per patch: `ADSR1`, `ADSR2` |

The 8-entry extent is measured, not assumed: the identical-in-all-67 runs are exactly `$1A00`–`$1A0F` and
`$1A80`–`$1A8F`; the first differing byte is `$1A10` / `$1A90`, followed by `$FF` fill to `$1A3F` /
`$1ABF`. The bytes after the fill are non-zero but **only 2 of 67 snapshots differ from song 101 there**,
which identifies them as driver scratch caught mid-write rather than a table. The patch index is bounded to
8, matching the 8 resident samples. **No larger table hides after the fill** — that is an answer, not a gap.

The driver code that indexes them was verified byte-for-byte at ARAM `$08F7` **in all 68 snapshots**
(`1C FD F6 00 1A D5 20 FB F6 01 1A D5 21 FB F6 80 1A D5 80 FC F6 81 1A D5 81 FC 6F`); the `ASL A` is
what doubles the index into a 2-byte stride.

**This is the largest structural difference from FF4.** FF4 has a **1-byte** tuning table at ARAM `$FF00`
and **no** ADSR table at all (V1 hard-codes `$FF`/`$E0`); FF5 has a **2-byte** tuning table *and* a real
per-patch ADSR table. Entries 0–7 of both FF5 tables are populated, **identical in all 67 songs** (tuning
`$A0E0`; `ADSR1 = $FF`, `ADSR2 = $E0`, i.e. instant attack, full sustain) and belong to the 8 resident
samples. Entry 8 of the tuning table is `$0000`.

**[V] Nothing per-song lives in either table.** They are identical across all 67 songs, so **FF5's
per-instrument tuning and envelope are sequence-driven, not table-driven** — a song sets what it needs
with the `$E9` tuning and `$EB`–`$EF` ADSR commands. That is the direct answer to the question of how FF5
varies instruments between songs, and it means an importer must take per-song tuning and envelope from the
sequence, not from a bank record. The tables' extent beyond the 8 resident entries, and whether
`$1A00`/`$1A80` continue past `$1A40`/`$1AC0` with further real data, is **not established**. **[?]**

### 6.1 Every song loads exactly ten samples — and the shorter copies are truncations, not re-encodings

**[V] The "a song loads only what it needs" rule from docs/23 holds in FF5, and more strictly than in
FF4.**

* **It holds:** no FF5 song loads the whole bank. Every song loads exactly 10 per-song samples in slots
  32–41, costing 15,590–33,273 bytes of ARAM (median 22,167), out of a bank that occupies roughly 380 KB.
* **The same ROM sample is loaded at different lengths by different songs** — and the resolution matters
  for the importer:

| ROM sample | loaded by | at lengths |
|---|---|---|
| `$04BA8A` | 30 songs | 1242 / 1269 / 2295 bytes |
| `$04C7BD` | 53 songs | 2295 / 3033 bytes |
| `$04E73F` | 8 songs | 711 / 1530 bytes |

**[V] The shorter copy is an exact byte PREFIX of the longer one, in all 4 length-variant pairs, with 0
counterexamples.** The copies agree byte for byte on their shared prefix across all 30 / 53 / 8 uses (one
distinct variant each), the longest variant is byte-identical to the ROM at the address claimed, and the
block at each truncation point carries the LOOP flag (`$8A`, `$8A`, `$8A`, `$6A`).

**So FF5 does NOT re-encode or resample at load time — it loads a TRUNCATED PREFIX of the same encoding,
cutting the loop short.** **[V]** The instruction for an importer is therefore the opposite of what an
earlier draft of this document said: **caching one decode per ROM sample is SAFE.** The per-song difference
is only *where the sample ends and loops*, not how it is encoded.

> **Correction, recorded in place.** An earlier draft warned that "FF5 resamples at load time, so caching
> one decode per ROM sample will be WRONG", and called it the most important finding for the importer. That
> was **retracted by the original author after a prefix test**: it was inferred from the different lengths
> without checking whether the shorter copy was a prefix of the longer. It was, in every case. **The length
> difference was real and the explanation was wrong** — the same failure shape as §5A.5.

**[V] The bank is a global ROM bank spanning ROM `0x0446AC`–`0x05BF7E`, observed through 557 in-bank
(song, slot) occurrences; 580 of 670 samples byte-matched into it, with 23 further short matches outside
the bank flagged as spurious rather than counted. Usage is heavily skewed — 30 samples are used by exactly
one song, while five are used by 24 to 53 songs each.**

> **[V] CORRECTION: it is ~130 distinct samples, not 65.** Matching by the full loaded extent (below) gives
> **130 distinct ROM runs**, and the 670 `(song, slot)` samples collapse onto them — **53 of the 130 are
> shared by more than one song**. The original figure of 65 came from a probe that matched a **32-byte
> window and took the FIRST hit**, which silently collapsed distinct regions into one. That is the same
> failure shape as §5A.1's tiling audit: **a probe that stops at the first match cannot count distinct
> things**, and it reports a smaller number with no visible error.

**[V] And three quantities that were being conflated, which matters because they differ:**

| quantity | what it is | why it is not the others |
|---|---|---|
| END-walk length | bytes to the BRR block that ends the **loop** | **can stop early** — song 101 slot 34 ends at block 895 while its `loop` field is at block 255 |
| the `loop` field's delta | where the **looped tail** starts | a minority shape; equals the extent in only 99 of 603 |
| **the LOADED EXTENT** | this slot's `start` → the **next present slot's** `start` | the resident slots tile exactly, and so do the per-song slots |

**Conflating these is what made two independent probes disagree about the same slot (2295 bytes against
2673).** The measured shapes: **382 of 603** per-song samples carry the `loop` field strictly **inside** the
extent — an **attack one-shot followed by a looped tail**. **Zero** per-song samples have the field equal to
`start`.

> **[V] CORRECTION: "field == start means the whole sample loops" is the RESIDENT slots' shape, not the
> per-song ones'.** Stated in §2.3 as though it were general. It is not: it fits slots 0–7 and does not fit
> 32–41, which are the ones a song actually plays from.
>
> **[V] CORRECTION to §2.3's counts.** The figures there (978 of 1,221 strictly inside, 966 with a LOOP
> flag) came from a walk that "stops at the FIRST END flag" — so they measure the **loop terminus**, not the
> extent. **They are loop-shape statistics and must not be quoted as extent figures.** The §2.3 conclusion
> that the field is a *loop address rather than a length* survives and is strengthened: the field's delta
> equals the extent in only **99 of 603** samples, a minority, so it cannot be a length.

\**[V] 664 of 670 samples are a whole number of 9-byte BRR blocks.** The 6 exceptions are all exactly 2189
bytes = 243 blocks + 2, **unexplained and flagged as such** rather than rounded away.

#### 6.1.1 `program == slot` — the mapping the import rests on, and there is no table

**[V] An FF5 sequence's `$EA` program number IS the sample directory slot. No arithmetic, no mapping
table.** Established two independent ways:

* **From the driver.** The dispatcher at ARAM `$0588` decodes as `SBC A,#$D2 / ASL A / MOV Y,A /
  MOV A,$182C+Y / PUSH A / MOV A,$182B+Y / PUSH A / … / MOV A,$1887+Y`, so handler **low** bytes are at
  `$182B+2i` and **high** at `$182C+2i` (`i = opcode − $D2`). `$EA`'s handler is `$08F5`, whose first
  instruction is `MOV $5D+X,A` — the operand is stored **unchanged** as this track's sample number. **No
  arithmetic sits between operand and `SRCN`.**
* **From the corpus, which is what actually settles it.** **704 `$EA` operands across 36 songs; 698 are in
  an addressable slot and all 698 resolve to a LOADED sample (698/698); 697 of 704 are in 32–41.** If the
  mapping were arbitrary, operands would land on empty slots — and **slots 8–31 are loaded in 0 of 67
  songs.**

**So the "32" is a property of the DATA, not of the arithmetic:** the game loads its per-song instruments
into slots 32–41 and the sequence names those slots directly. **Every song populates exactly
`{0..7} ∪ {32..41}`** in the 64-entry tables, and that set *is* the evidence for the offset.

> **[V] And a self-correction worth keeping, because the failure mode is silent.** An earlier read of the
> dispatch table used `low = base + 2i, high = base + 2i + 1`, which takes the **next** entry's low byte as
> **this** entry's high byte. That produces a table with alternating valid and invalid rows and very nearly
> shipped as *"the `$08F5` handler belongs to `$FB`"*. **The base is named by the code itself: `$182B`.**

**[C] Two off-by-two items in the driver reference from the research round, both now corrected there:**

* the per-track sample array is at **`dp $5C + 2t`**, not `$5D+X`. Measured: `$5C+t` reads
  `0,4,8,12,16,20,24,28` while `$5D+2t` reads `33,34,34,34,34,34,34,34`. So the write is `MOV $5C+X,A`
  with `X = track × 2`.
* the handler-table base is **`$182B`/`$182C`**, not the pair previously written.

**[V] And the tuning table's slot 4 is a real anomaly, not noise.** It reads `$0000` in **all 67** songs
while its neighbours read `$A0E0`. It is **not averaged away**: `ff5TuningSemitones(0)` returns **unity**
rather than `log2(0)`, the byte order is pinned (`$A0E0` = −2.264 semitones), and a test fails if a
byte-order flip would produce +8.15. **The meaning of the `$0000` remains unexplained**, and the module
carries it as such.

### 6.2 Song identity

**[V] The filenames are a soundtrack order, not ROM ids, and the load-time `A` register is not a song id.**
Across the 67 FF5 snapshots the `A` register takes only 43 distinct values, and four songs each share
`A = $01`, four share `A = $02`, and four share `A = $80`. Any table of the form "song N is title T" must
therefore come from the ROM's own table, not from the `101`–`233` filename prefixes and not from `A`.
docs/41-nes-song-names.md records the general form of this trap for the NES games (album order is not ROM
order, and a listing must never drive a picker's ordering); it applies unchanged here.

#### 6.1.2 The `$EA` operand census, and a claimed desync that could not be reproduced

```
$EA operands seen                    : 863
  resolving to a PRESENT slot        : 862  (99.88%)
  NOT resolving                      : 1    (0.12%)
  distinct bad values                : [(42, 1)]
tracks stopped on an unresolved jump : 394
```

**This is the strongest single confirmation of §6.1.1's `program == slot` answer**, because it is a
different method reaching the same place: the driver's code says the operand is stored unchanged, and the
corpus says 99.88% of operands name a slot that actually exists. An arbitrary or offset mapping could not do
that.

> **[?] And it contradicts a cause stated elsewhere in the tree, so both readings are recorded.** The
> instrument-mapping module carries a comment saying *"the decoder's raw walker desyncs on some tracks …
> the corpus shows values like 138, 160, 209, 242, 244."* **No cluster in that range appears in the operands
> this walk reaches**, and the single failure is 42. Either:
>
> * **the decoder reaches operands this walk does not** — which would mean it is reading bytes from outside
>   the track, and that IS a real decoder defect worth fixing in the decoder rather than filtering at the
>   mapping layer; or
> * that comment was written from a sample rather than a corpus scan, and its stated cause needs replacing.
>
> **The filter itself is correct either way** — excluding non-instrument operands from a modal's row list is
> right regardless of the cause. **Only the stated reason is in question, and a wrong stated cause is the
> expensive part**, because it sends whoever debugs the desync next to the wrong place. Filed for the module's
> author to re-measure; the number above is what the corpus shows.

**[V] And 394 of the corpus's tracks stop on an unresolved jump** — most tracks, not the "3 of 8 on song
101" figure that first described it. This is Q-17's wall: the `$FA`/`$F9` operand is relative to the base in
`dp $06`/`$07`, and **solving for a base that makes every jump target land inside its own song yields ZERO
valid bases across 8 songs** (66 distinct `dp $06/$07` values over 68 snapshots). **So most tracks are
truncated at their first jump, and a consumer must read `stoppedOnUnresolvedJump` rather than assume a
complete walk.**

**[V] An FF5 sequence's `$EA` program number IS the sample directory slot. No arithmetic, no mapping
table.** Established two independent ways:

* **From the driver.** The dispatcher at ARAM `$0588` decodes as `SBC A,#$D2 / ASL A / MOV Y,A /
  MOV A,$182C+Y / PUSH A / MOV A,$182B+Y / PUSH A / … / MOV A,$1887+Y`, so handler **low** bytes are at
  `$182B+2i` and **high** at `$182C+2i` (`i = opcode − $D2`). `$EA`'s handler is `$08F5`, whose first
  instruction is `MOV $5D+X,A` — the operand is stored **unchanged** as this track's sample number. **No
  arithmetic sits between operand and `SRCN`.**
* **From the corpus, which is what actually settles it.** **704 `$EA` operands across 36 songs; 698 are in
  an addressable slot and all 698 resolve to a LOADED sample (698/698); 697 of 704 are in 32–41.** If the
  mapping were arbitrary, operands would land on empty slots — and **slots 8–31 are loaded in 0 of 67
  songs.**

**So the "32" is a property of the DATA, not of the arithmetic:** the game loads its per-song instruments
into slots 32–41 and the sequence names those slots directly. **Every song populates exactly
`{0..7} ∪ {32..41}`** in the 64-entry tables, and that set *is* the evidence for the offset.

> **[V] And a self-correction worth keeping, because the failure mode is silent.** An earlier read of the
> dispatch table used `low = base + 2i, high = base + 2i + 1`, which takes the **next** entry's low byte as
> **this** entry's high byte. That produces a table with alternating valid and invalid rows and very nearly
> shipped as *"the `$08F5` handler belongs to `$FB`"*. **The base is named by the code itself: `$182B`.**

**[C] Two off-by-two items in the driver reference from the research round, both now corrected there:**

* the per-track sample array is at **`dp $5C + 2t`**, not `$5D+X`. Measured: `$5C+t` reads
  `0,4,8,12,16,20,24,28` while `$5D+2t` reads `33,34,34,34,34,34,34,34`. So the write is `MOV $5C+X,A`
  with `X = track × 2`.
* the handler-table base is **`$182B`/`$182C`**, not the pair previously written.

**[V] And the tuning table's slot 4 is a real anomaly, not noise.** It reads `$0000` in **all 67** songs
while its neighbours read `$A0E0`. It is **not averaged away**: `ff5TuningSemitones(0)` returns **unity**
rather than `log2(0)`, the byte order is pinned (`$A0E0` = −2.264 semitones), and a test fails if a
byte-order flip would produce +8.15. **The meaning of the `$0000` remains unexplained**, and the module
carries it as such.

### 6.2 Song identity

**[V] The filenames are a soundtrack order, not ROM ids, and the load-time `A` register is not a song id.**
Across the 67 FF5 snapshots the `A` register takes only 43 distinct values, and four songs each share
`A = $01`, four share `A = $02`, and four share `A = $80`. Any table of the form "song N is title T" must
therefore come from the ROM's own table, not from the `101`–`233` filename prefixes and not from `A`.
docs/41-nes-song-names.md records the general form of this trap for the NES games (album order is not ROM
order, and a listing must never drive a picker's ordering); it applies unchanged here.

**[V] Each song's sequence data IS in the ROM and IS unique per song.** The 48 bytes at ARAM `$1C00`
match exactly one ROM location in 67 of 67 snapshots, and the song data spans ROM `0x05E5EA`–`0x10C802`.
The chunk delta for ARAM `$1C00`–`$20FF` is `ROM = 0x5C9EA + addr` (verified at `$1C00`, `$1D00`,
`$2000`, `$20FF`); `$0000`, `$1900` and `$1B00` do **not** match at that delta.

**Not found, and stated as a gap rather than forced:** the pointer table indexing those 67 offsets. It was
re-tested with the correct HiROM mapping and still negative — 24-bit HiROM pointers to a song address give
27 incidental hits with a longest consecutive run of **1**, and the LoROM form gives 7. Sixteen-bit
low-halves appear (65 of 67) but at 1–12 occurrences each, i.e. background. Two hard constraints make a
flat indexed table implausible: the 67 song offsets have **65 distinct gaps** between sorted neighbours,
so a `base + index × stride` layout is refuted; and **the ROM order is not the filename order — 31 of 66
adjacent filename pairs are order-inverted.** So FF5 is not laid out like FF4's 24-bit song table, and
**a ROM song id cannot currently be reported.** The per-song ROM offsets themselves *are* recorded, in the
bank task's `bank.json`/`tables.md`, so an importer has the data even without the numbering.

Nor is there a ROM-side sample directory: no 3-byte or 2-byte pointer run into the sample bank, and no
10-value per-song manifest matching any song's bank-id list (0 of 67). **A ROM-only FF5 importer is
therefore not possible from what is established**; the only enumeration of a song's samples is the live
ARAM directory.

**[V] The ROM order is not the filenames' order.** 31 of 66 adjacent filename pairs are order-inverted
against the ROM offsets. This is worth stating explicitly because the `101`–`233` filenames look like a
soundtrack ordering and are **not** the ROM's — the same trap docs/41-nes-song-names.md records for the NES
games, now measured rather than assumed.

---

## 7. How this was verified

### 7.0 The shape of the verification
An **independent adversarial task** ran alongside the research for the whole round, with its own SPC reader,
its own SPC700 disassembler and its own ground-truth harness, written **without reading the other agents'
code**. Its job was to attack claims, not to confirm them, and the standard it worked to is docs/24 §5 and
§7 — a check that would pass whether or not the claim were true has verified nothing.

**The result is the most useful part of this document.** Fourteen claims were corrected or refuted, and
**five of those were the verifier's own work**, each stated where it mattered rather than in a private file:

| refuted or corrected | by whom |
|---|---|
| The brief's "three files 8 bytes shorter" | verifier (it is 16 files; the gap is inside the ID666 tag) |
| The SPC PC field offset | verifier (derived `0x25`, with the version-minor byte as the structural reason) |
| A previous round's `mod_disasm.py`: four wrong opcode lengths | verifier (incl. `$F8` ×37 and `$FC` ×88 in the driver region) |
| task-2's interpreter inherits all four | verifier, reported with the fix |
| The Lead's "three pointers, one ROM base" | verifier |
| The Lead's header addresses `dp $5E`/`$60`/`$62`… | verifier — refuted by the **shift test**, no ROM needed |
| task-6's bit-op table (14 of 16 wrong from `$32`) | verifier, fixed and re-verified |
| task-8's "the DIR field is a byte END" | verifier — **978 of 1,221 entries contradict it** |
| task-8's "FF5 resamples at load time" | the author, on a prefix test |
| task-6's "ADSR1 = `$FF` for all 64 programs" | verifier on extent; then the Lead's *correction of it* was itself wrong |
| "the per-frame flush at `$0E20` writes KON" | verifier — `$4D` is `EON`, and the block is a mute |
| task-3's "45 of 63 songs" | verifier — consistent, but the missing four were all-eight-failed |
| The Lead's `$FA` base-add arithmetic | the Lead, then the verifier's controlled re-walk |
| The verifier's own 39-failure walk | the verifier — its own revisit limit, `$F1` model and `$F9` offset |

**And five hypotheses were tested and refuted by their own authors**, which is why the surviving claims are
quotable: the tiling audit (worth 0.3%), the two-base significance, the 15-opcode null test's coverage, the
`$FA`-dominance prediction (12 of 108), and the "one bug explains three symptoms" story.

### 7.1 What the verification confirmed

* **The driver decode has an identical SHA-256 across two independently written decoders** — 2,695
  instructions, 5,659 code bytes. §3.3.
* The `$192F` duration table and its address, **from the code that indexes it**, not from its values.
* The slur key-off gate and the branch arithmetic (`$034F D0 03` → `$0354`), computed from the bytes.
* The four-song `FA 35 19` count, by a four-encoding search.
* The handler-table byte pairing (`handler = mem[$182C+2i] << 8 | mem[$182B+2i]`), 8 of 8, with all 46
  handlers landing in `$0200`–`$18FF` under the correct pairing and **zero** under the wrong one.
* The EON loader loop, 8 of 8 predictions, verified independently. §5.2.
* The census's failure count, by an independent re-implementation agreeing **to the track** (324/104/108).
* The duration-ladder difference, settled against **67 FF4 snapshots** searching for *both* sequences.
* `static_addresses: 22864`, double-sourced from two unrelated methods.

### 7.2 What is NOT endorsed — claims nobody has attacked

This list exists so that nothing untested reads as tested. **Each of these is in this document on its
author's evidence alone**, and an adversarial review has explicitly declined to endorse it:

| claim | why it is unendorsed |
|---|---|
| ~~task-6's GAIN verdict~~ | **Attacked and corrected** — "GAIN is never written" was refuted; see §5.3. The ADSR conclusion survives on better evidence. |
| `$D2`/`$D3` semantics and the fractional accumulator | Read from the handlers; not traced. |
| The `$D2` → `0xA8` / `$D3` → `0xA9` FF7 mapping | Derived from the laws above, so it inherits their status. |
| The 57-template count and the ROM FIR-table uniqueness | Counted, not attacked. |
| task-8's revised sample-length finding and its negative ROM-song-table result | The negative is a search that found nothing; a second searcher might find it. |
| task-7's envelopes beyond the `$1A00`/`$1A80` extent | Not audited. |
| **All of task-4 (modulation measurement)** | The interpreter never produced a trace, so **the FF5 row of docs/32 is still empty.** |
| The `$192F` note-span test (whether `durIndex` orders the ladder) | Needs a trace. Q-10. |
| The `$18B5` voice-group table's indexing instruction | Not found. |
| task-6's EON *mechanism sentence* as first written | Superseded by the loader-loop finding, which **is** verified. |

**The GAIN row is kept in this table with its correction rather than deleted, because it makes the table's
point: a claim can be closed by its own author, read as settled, and still be wrong.** That claim was
enumerated across three routes and refuted by a one-line check of the fixtures that needed no driver code
at all. **Keeping a claim on this list is what gives it a chance to be attacked** — promoting it to
"settled" on the strength of an enumeration is how the error survived.

**Two further caveats that apply to the whole document:**

* **The census's effect totals are provisional** — no field separates failed-track bytes from clean ones,
  so whether the 108 failed tracks are inside the 12,339 counts is undeterminable from the artefact. §5.4.
* **The `12345` MCP port is single-client and this tree is shared.** A foreign `load_rom` silently replaces
  the loaded media, which is how one early trace came to read a different song's registers. Any measurement
  quoted here was taken with one launch and one load.

### 7.3 The three claims this document most wants checked next
1. **Q-10** — the duration ladder's ordering. It sits under every note length in the census, and the two
   alternatives are now reduced to one live hypothesis.
2. **Q-14** — noteIndex 12 as tie versus rest. The working conclusion rests on an argument (the alternative
   breaks the engine), not a measurement.
3. **Q-17** — where `$FA`/`$F9` actually land. The operand is relative for both; only the base is missing.

All three, plus task-4 in full, need **one executing driver** — the SPC700 interpreter at
`scratch/ff5/trace/`. That is the single blocking dependency of the whole round, and it is why the
interpreter's own self-check (asserting the driver's loader-loop predictions, which hold in 66–68 of 68 real
snapshots) matters more than any individual measurement it would produce.

### 7.3b What the decoder actually covers, measured over the corpus

Added 2026-10-12, after four separate FALSE ALARMS were all traced to the same cause: asserting on a
narrower input or output than the feature under test. Each is recorded because the numbers are the
ground truth and the mistakes are the reason to state them.

**The decoder's real coverage, all 67 snapshots:** 17,156 events and **45 distinct opcodes**. Opcode
counts for the ranges this document discusses: `$D2` 1804, `$D3` 104, `$D4` 688, `$D5` 102, `$D6` 617,
`$D7` 111, `$D8` 7, `$D9` 14, `$DA` 17, `$DB` 17, `$DC` 45, `$DD` 71, `$DE` 52, `$DF` 33, `$E0` 22,
`$E1` 27, `$E2` 200, `$E3` 128, `$E4` 845, `$E5` 4039, `$E6` 3995, `$E7` 3, `$E8` 7, `$E9` 11, `$EA` 776,
`$EB` 91, `$EC` 22, `$ED` 47, `$EE` 137, `$EF` 44, `$F0` 526, `$F1` 1654, `$F2` 125, `$F3` 177, `$F4` 23,
`$F5` 1, `$F7` 3, `$F8` 2, `$F9` 52. **52 of the 67 songs carry at least one ADSR-family event**
(`$E9`–`$EE`), and all 67 contain ADSR-family BYTES.

**A per-song opcode census is NOT a corpus fact.** "119 The Fierce Battle" decodes only EIGHT opcodes
(`$D2 $D3 $E4 $E5 $E6 $F0 $F1 $FA`) and zero ADSR — it simply does not use ADSR. A conclusion drawn
from it ("the converter's ADSR mapping is dead code") was false, and measuring the corpus refuted it.
**Check the input before reading a zero as a defect.**

**The converter emits FOUR envelope opcodes, not one:** `0xAD` (attack rate, from `$EB`), `0xB0`
(decay+sustain, from `$EC` merged with `$ED`), `0xB1` (sustain rate, from `$EE`), `0xB3` (reset, from
`$EF`). A check looking only for `0xB0` reports zero on a song that converts ADSR perfectly well through
`$EE`/`$EF`. `$ED` legitimately emits nothing when no `$EC` preceded it on the track — that is the
documented merge, not a loss.

**What the ROM path can and cannot do, measured.** The SPC700 driver executes inside ARAM and **cannot
read the cartridge**, so what plays a song is an ARAM state the SNES main CPU assembles. Consequences,
each measured rather than assumed:

* FF5's ROM holds **no song table** in any form tested at BOTH byte alignments: not the 67 known song
  offsets as 16-bit values; not an ordered table satisfying `stored[k] − offset[k] == constant`; not a
  dense run; not SNES CPU-address forms (bank:address, LoROM, HiROM, flat 24-bit); and no title string
  table — none of the English titles appear at all.
* Reading song bytes straight from the ROM decodes **20 of 67** correctly. The rest run away at note
  counts in the hundreds of thousands.
* **Ruled out as causes by experiment:** the driver workspace `$0100–$01FF` (splicing a snapshot's in
  changed the count by zero), the zero page (per-song zero pages changed nothing), and capture
  truncation (every failing song's pointers land inside the copied region).
* **The real requirement:** the decoder needs ARAM content up to about `$FF00` — 58,288 bytes per song,
  not the ~3 KB the song data occupies; copying the snapshot's region from `$1B00` reproduces the exact
  note count while any PREFIX of it does not.
* **So a table of ARAM states is not viable:** 3.7 MB raw for the per-song regions, and zlib reaches only
  2.35 MB, comparable to the 4.3 MB of `.spc` files themselves.

**Playback is UNVERIFIED and the harness cannot verify it.** `--play` leaves `playing=0` and reports
`audio="silent: no bank"` for an FF5 `.spc` — and for the established **FF4** `.spc` on the same run,
identically. So the player is not started in the headless harness for either game, and no conclusion about
FF5 audibility can be drawn from it. What IS verified is that an FF5 song loads and yields a complete
transport model (17,840 ticks, 8 tracks, 1,343 MML spans, a tempo) through the same `playback_.load` call
the FF4 path uses.

### 7.3c How a song reaches the driver: the port stream

Added 2026-10-12. This is the mechanism behind every negative result in this document's search for a ROM
song table, and it is why the 47 unverified ROM songs cannot be completed by looking at data.

**The main CPU hands the song over through the APU ports, not through a table.** The handshake in the
cartridge is at ROM `0x40081` (`CPU $C4:8081`):

```
LDA $C40014 / STA $2142      ; destination low
LDA $C40015 / STA $2143      ; destination high
LDA #$CC   / STA $2141       ; start
STA $2140
CMP $2140 / BNE              ; poll until the APU acknowledges
```

That is the standard SNES transfer: the destination goes to `$2142`/`$2143`, `$CC` to `$2141` starts it,
`$2140` echoes completion. The bytes that follow are pushed SEQUENTIALLY through the same ports — so the
cartridge stores no per-song offset list to find, and the driver ASSEMBLES each song in ARAM as it
arrives. Consistent with this, the 67 `.spc` snapshots hold DIFFERENT ARAM content at the same addresses
because each was captured with a different song loaded.

**The receiving end is in the driver itself**, and the driver is identical in every snapshot, so this is
checkable everywhere. Structural facts, each found by matching 2-byte encodings whose lengths are
unambiguous — `E4 nn` (`MOV A,dp`) and `C4 nn` (`MOV dp,A`) — so none of them depends on a full
instruction decode:

* **7 reads of the input ports** `$F4`–`$F7` at ARAM `$12DB`, `$1305`, `$130B`, `$1311`, `$1323`, `$1329`,
  `$133B` — the same seven addresses in all three snapshots examined;
* **3 writes to the ports** at `$02B0`, `$0D74` and `$12E1`;
* the reads at `$12DB`–`$133B` cluster in one routine, and `$12E1` writes back to a port from inside it,
  which is the shape of a byte-at-a-time receive-and-store loop.

**What is NOT claimed.** The loader's internal data flow is not established here, because that needs a
correct SPC700 instruction decode and my operand-size table for the 3-byte forms has been wrong twice. A
misaligned disassembly is confidently wrong, so nothing is asserted that depends on it. The `$12CE`–`$1370`
region should be disassembled with a verified decoder before any further conclusion is drawn from it — the
interpreter at `scratch/ff5/trace/spc700run.py` (109 checks, 0 failures) is the tool for that.

**The consequence for the ROM path, stated plainly:** reproducing the remaining songs means reproducing
this port stream, which requires executing the transfer rather than inspecting bytes. Until that is done,
`kFf5VerifiedRomSongs` (generated by `tools/make_ff5_verified.py` from a per-song comparison against the
snapshots) is what the app offers, and a song outside it is refused with a reason instead of opened wrong.

**One further measurement, and it closes a loophole I had been assuming.** The driver CODE is identical
across snapshots: comparing `$0200`–`$1AFF` between "101 Ahead on our Way" and "218 The Silent Beyond"
gives 0 differing bytes, and 16–18 for "119 The Fierce Battle" — a handful of runtime variables in a
7,000-byte region, not a per-song driver. So the low-region patches in the table are genuinely small, and
they are not the reason the other 47 songs run away.

### 7.3d The loop flag is the terminator, not a loop start — and what that means for a driver

**[M] A BRR stream's LOOP FLAG sits on the LAST block of every one of the library's 25 looped samples.**
Measured over `FF5SNES/sample_library.json` against the ROM: `directory loop offset == the first
loop-flagged block` holds for **0** rows, and `rows whose LAST block carries the loop flag` is **25 of 25**.
No row has the flag anywhere else, and no row lacks one.

**Why this matters, because the two are easy to conflate.** The S-DSP does not take a loop start address
from a register when a sample is uploaded: it finds the loop by scanning the BRR stream for the first block
whose bit 1 is set, and repeats from there. So a stream whose only flagged block is the last one repeats the
**entire sample**, not the sustain loop the directory names. Those are different loops, and this document
has already been wrong once by treating them as one thing.

**What the directory's second field is, then.** It is a **loop ADDRESS** (not a length — a `delta` of
`loop - start` is +27/+594/+1242/+2295 on real rows), and a delta of `0` means **no loop**. It is what the
driver writes to the DSP's LOOP register. The library keeps this field and reports it per sample with its
seam measurement (§7.3b's loop work), and it is the loop a driver should honour.

**The consequence for anyone playing this library — and it is now FIXED.** The S-DSP finds a loop by
scanning the BRR stream, so a driver that copies the cartridge's bytes verbatim gets the cartridge's
terminator flag and repeats the whole sample, ignoring any loop address it sets. That was true of this
project's own bank builder for one round, and is recorded because the reasoning is the reusable part: **a
copied stream carries the cartridge's flags, not the loop you intend.**

**What was done, and where.** `tools/make_ff5_sample_library.py` now relocates the flag where the WAVs and
the sample section are produced, so an audition and a driver hear the same loop: it clears bit 1 on the
terminating block and sets it on the block at the directory's loop offset. **24 of the 25 looped rows moved**
— the exception is `sfx5`, whose loop offset already names its only block, where the single `11` block
already means "loop from here forever". It is deliberately NOT relocated in the reader, because a fix that
reached only the driver would leave the audition and the hardware playing different loops.

**Measured after the change, structurally rather than by ear:**
* every one of the 25 looped rows has the LOOP flag on the block at its loop offset — **25 of 25**;
* no sample lost its END flag — **25 of 25** still terminate, and **0** would play forever;
* in the BUILT BANK, not merely in the header it came from: **25 of 25** looped articulations have the flag
  at their `spuLoop` inside the copied SPU section, and **0 of 40** copied runs lost an END flag;
* the audition WAVs agree: for the normal rows the rendered length is exactly `attack + 2 x loop`.

**CORRECTED 2026-10-12: the paragraph that stood here was WRONG, and it was wrong for several rounds.**
It said the headless player starts no audio device for any game, FF4 included, so a rendered loop could not
be heard here. **That was never tested and it is false.** Measured, with the same `akseq-qt.exe`:

```
--rom "FF5SNES/Final Fantasy V (Japan).sfc" --snes-song 0 --replace-bank --play --exit-after 5000
  playing=1 tick=21/8448  1.19s/519.84s  bpm=23.08  loop=1/1
  audio="WASAPI 48000 Hz stereo"  bank="FF5 sample bank (15 articulations)"

--rom "FF4SNES/Final Fantasy IV (Japan).sfc" --snes-song 1 --replace-bank --play --exit-after 5000
  playing=1 tick=58/3072  1.19s/61.68s   bpm=61.85  loop=1/1
  audio="WASAPI 48000 Hz stereo"  bank="FF4 sample bank (22 articulations)"
```

A real WASAPI device opens, the transport advances, and the correct per-game bank is loaded. So FF5
**playback through the application is verified**, which the previous text denied.

**What is still NOT claimed, and the distinction matters:** that the sound is CORRECT. The transport runs,
the bank loads and the note counts are measured; whether the timbre, the loop seam and the pitch match the
cartridge has not been judged by ear, and the four clicking loops listed above are known to be imperfect.
"Audio runs" is now evidence; "audio sounds right" is not.


### 7.3f The `$FA`/`$F9` jump model, and FOUR failed attempts at the remaining songs

**[V] A `$FA`/`$F9` destination is an APU address the driver computes as
`(romAddress - addrROMRelocBase) + addrAPURelocBase`** (VGMTrans `AkaoSnesSeq::getShortAddress`). The two
inputs this project decodes therefore need DIFFERENT arithmetic, and the bytes alone cannot say which they
are:

* in a **snapshot** the operand is already that APU address, so the ABSOLUTE reading is correct;
* in a **synthesised ROM image** the bytes were copied verbatim, so the operands are still ROM-side values
  the synthesis never relocated, and a reading relative to `dp $06/$07` reaches a real target.

**Measured, four ways, and every single-rule approach failed:**

| rule | ROM songs importing | snapshot |
| --- | --- | --- |
| relative-first | **63 of 67** | pinned digest moved, every ADSR event lost |
| absolute-first | 50 of 67 | byte-identical |
| tie-break on non-zero data | 47 of 67 | green |
| prefer whichever reading lands on data | 47 of 67 | green |

**[V] The input now declares itself.** `buildFf5SpcFromRom` writes PC 0 -- honest, since a ROM song has no
captured SPC700 PC -- and all 67 real snapshots have a non-zero PC, so PC 0 means "synthesised".
`Ff5DecodeOptions::jumpBaseFromZeroPage` selects the model. Result: **63 of 67 ROM songs AND the snapshot
decode byte-for-byte unchanged** (`tests/ff5_decode.cpp`'s pinned digest does not move).

**[V] THE RELOCATION IS NOT RECOVERABLE, and this is the important negative result.** `dp $06` is per-song
RUNTIME STATE, not the ROM relocation: measured, `(aramBase - dp$06)` takes **66 distinct values across 67
songs**. The correct relocation therefore cannot be derived from the zero page, and the relative reading that
decodes 63 songs is an approximation rather than the real formula.

**[V] AND FIXING THE RELOCATION DOES NOT FIX THE REMAINING FOUR.** Tried and measured: the ROM builder
recorded `aramBase` in the SPC header's spare bytes at `0x2A/0x2B`, and the decoder relocated as
`aramBase + operand` -- the mechanically correct form for verbatim bytes. Result **62 of 67**, WORSE: songs 22,
31, 38 and 42 still failed, and song 10 broke. `addrROMRelocBase` cancels only if the synthesis copies from
the block's true start, which the generator's own extent heuristics do not guarantee.

**So the remaining four songs (22 "Run!", 31 "Music Box", 38 "Critter Tripper Fritter!", 42 "Waltz Suomi")
are NOT explained by the jump model**, and the next attempt should start somewhere else:

* song 31's tracks 4-8 all point at ARAM `$52B0`, which the snapshot marks as real data (44 distinct byte
  values) while the synthesised image leaves `$00` there -- a BLOCK-EXTENT problem, not a jump problem;
* songs 22 and 42 escape at the END of their own data on a `$FA`, so their operand's target lies outside the
  copied extent.

Both of those point at what the generator COPIES rather than at how a jump is resolved, and the extent fix
that was written for it (`tools/make_ff5_table.py`, keeping the buffer to `max(live) + 0x400`) is measured as
a net regression and is deliberately NOT applied -- see the commit that records the two songs it fixed
against the two it broke.

### 7.3e The tempo scale is not the timer target -- measured
**[V] The driver writes timer-0 target $24 for its main path and $40 for one section.** Scanning the
driver's own ARAM for timer-target writes gives exactly three occurrences:

```
$024D: 8F 24 FA    MOV $FA,#$24      <- the value the tempo law was derived from
$0250: 8F 80 FB    MOV $FB,#$80
$0DB2: 8F 40 FA    MOV $FA,#$40      <- a second target
$0DC1: 8F 24 FA    MOV $FA,#$24
```

Two distinct targets: **$24 (36.36 Hz)** and **$40 (41.67 Hz)**. So the header's $24 is CONFIRMED rather
than mistaken, and the second target is only 1.15x faster -- it cannot account for the "factor of about
four" the tempo law has always carried. **The scale fault is somewhere else.**

Encoding note, because this project derived two wrong SPC700 operand-size tables by getting it backwards:
`MOV $FA,#imm` assembles as `8F imm FA` -- immediate FIRST, then the register address.

**[V] Three candidate causes are now eliminated**, each by measurement rather than argument: the law's
SHAPE is proportional and monotone and matches the reference implementation term for term; the timer TARGET
is measured above; and the PERIOD ENCODING was a separate real fault, fixed, where the period was written
with `ff7PeriodForBpm` and read with `bpmForPeriod`. **Those two are not inverses** -- the writer has
neither `ppqn` nor `65536` in it -- so a correct BPM was encoded as a period the reader misread.

**[?] What remains is a units question**: how many timer ticks the driver counts per beat. Every constant
in the chain has now been checked against the driver or the reference, so this needs a measurement (the
note timing observed on hardware, or the note-length table's own unit confirmed) rather than more
arithmetic. No corrective constant has been applied: a "factor of about four" chosen to make the numbers
look right would be invisible afterwards, with every song reading plausibly and nothing recording that the
scale was invented.

### 7.3g THE TEMPO SOURCE, measured — and the one remaining uncertainty

**[V] Only 19 of the 67 ROM songs yield an `$F3` the decoder can walk.** Measured with
`tools/ff5tempo` (`build-ui\tools\ff5tempo.exe`), which prints the operand the decoder resolved, the
source it came from, and the BPM/period the converter emits, per song. The other 48 songs therefore
had NO tempo of their own, and the converter's `kFf5TempoDefaultOperand` (130) gave every one of them
**141.06 BPM** whatever the cartridge did. That is the reported "FF5 tempo is inconsistent", and it
was a fallback showing through rather than a law being wrong.

**[V] `dp $7D` is per-song SONG STATE, and it is the missing tempo.** The driver's tempo arithmetic at
`$0304` (`MOV A,$9C / EOR #$80 / MOV Y,$7D / MUL`) reads `$7D` on **every** main-loop pass, so `$7D`
is the live divider rather than a variable only `$F3` touches. Measured over the 67 snapshots:

| measurement | value |
| --- | --- |
| distinct `dp $7D` values | **27**, in `1..170` |
| nonzero | 67 of 67 |
| holding 1 (the driver's own reset, `$0E10 MOV $7D,#$01`) | **3** |
| agreeing with the first `$F3` where the walk reaches one | 52 of 67 |

The values are musical tempos rather than leftovers — 48 of the 67 sit in 78..170 — and where both
exist the two agree. They disagree in exactly the way a tempo CHANGE looks: song 1 "A Presentiment"
holds `$7D` = 80 with a first `$F3` of 100. **A `$F3` outranks `$7D`**, because the sequence's write
is the later one; `$7D` is used only when the sequence supplies nothing.

**[V] Three songs emitted NO TEMPO EVENT AT ALL, and that was a second, separate defect.**
`Music Box` (31), `Critter Tripper Fritter!` (38) and `Waltz Suomi` (42) carry a tick-0 `$F3`; the
converter's prologue was gated on `!songHasTempoCommand` ("let the `$F3` supply it"), and their merge
walk stops on an unresolved jump before reaching it — so the gate suppressed the head tempo and the
command that was to replace it never ran. A converted sequence with no `0xE8` plays at whatever the
transport defaults to. The prologue now writes the head tempo **unconditionally** and a tick-0 `$F3`
is emitted as nothing (it is that same value); a later `$F3` is still emitted.

**[V] The result, per song.** After the fix, 66 of 67 songs carry their own tempo, 29 distinct
operands from 18 to 250, and every converted sequence has an `0xE8`. Spot values, from
`akseq-qt --rom ... --snes-song N`'s new `snes-tempo:` line:

```
 0 Ahead on our Way      141.06 BPM   (was 141.06 by DEFAULT, its own state is also 130)
 3 Hurry! Hurry!         184.46 BPM   (was 141.06)
 6 The Battle            162.76 BPM   (was 141.06)
36 Battle with Gilgamesh 179.04 BPM   (was 141.06)
55 The Prelude           92.23 BPM   (was 141.06)
```

**[?] The SCALE of the tempo law is still not settled, and this fix does not claim it is.** §7.3e's
"factor of about four" is a question about `kFf5Timer0Hz` (VGMTrans' `125 * 0x24` = 4500 Hz model),
not about the operand, and a uniform scale error would not have produced the reported inconsistency —
one wrong constant would have made every song wrong by the same factor. The correction constants were
**not** touched here: no invented constant was multiplied through to make a number look right.

Two hardware attempts were made and neither settled it, recorded so they are not repeated:

* a live read of the tempo accumulator `dp $7E` under the Mesen 2 MCP. The accumulator's increment
  per driver pass is measurable (21 per frame at `dp $9C` = $80, `dp $7D` = 130, rock-steady over
  40 consecutive samples), but converting it to ticks/second needs `dp $9C`'s value **at the instant
  the multiply runs** and the timer-0 rate, and the two did not reconcile: `$9C` reads 128 while the
  instruction at `$0310` appears to add `$7D` back in, and the SPC700 `MUL`'s operand/result
  convention leaves that ambiguous. **The reads are cheap; the interpretation is not.**
* reading timer 0's counter. ARAM `$FD` in a snapshot holds the counter (`0x65`), but the emulator's
  live ARAM reads **zero** there: the SPC700 timer counters are internal registers, so a debugger
  memory read does not see them. Any future attempt must read `$FD` through the SPC700, not through
  the debugger.

The honest next step for the scale is an end-to-end timing comparison — the cartridge's note onsets
against the converted sequence's — rather than more arithmetic on the increment. Everything needed
for it is in place: `tools/ff5tempo` prints the per-song operand, and `measure_live.py` /
`measure_onsets.py` under `scratch/ff5/tempo/` drive the emulator.

**[V] The four ROM songs that do not import are unchanged by this.** 22 "Run!", 31 "Music Box",
38 "Critter Tripper Fritter!" and 42 "Waltz Suomi" still fail, and their failure is the FF7 header's
16-bit size field, not the tempo: the converted sequence needs 94,492 / 100,637 / 140,067 / 160,726
bytes against a 65,535 maximum. Their extent/runaway cause is §7.3f's, and it is untouched here.

### 7.3h THE MAPPING MODAL AND REPLACE SOUNDBANK, measured against FF4's path

The user's second blocker is the mapping modal: an FF5 import raises it, and the FF5 choice has to be
usable. Measured by comparing the two import functions side by side and by driving the replaced path
through the shipped binary.

**[V] The FF5 modal is structurally FF4's, and both choices are present.** Photographed from the real
call (`akseq-qt --rom ... --snes-song 0 --shot-dialog map`): four rows on "Ahead on our Way" named
`#32 oboe`, `#35 ebass`, `#38 kick`, `#41 crash`, a transposition column, FF7 output suggestions, the
two audition columns, and **Replace Soundbank / Cancel / Apply Mapping** with Replace Soundbank as the
default. So "map the samples or replace the bank" is the same question FF4 asks, not an FF5-only step.

**[V] REPLACE SOUNDBANK WAS ONLY HALF-WIRED, and this is the defect that mattered.** The FF5 bank's
program map is keyed by the cartridge's own sample slot (`bank.programMap[slot]`, slot = the `$EA`
operand), so with the bank replaced the sequence MUST carry that slot. The converter's switch for it is
`Ff5ConvertOptions::useSampleIdsAsPrograms`, and **nothing set it** — the FF5 import read the modal's
`replaceSoundbank` and then converted as if mapping had been chosen. Measured on "Ahead on our Way"
with slot 32 mapped to FF7 program 47:

```
  useSampleIdsAsPrograms=false -> 10 ProgramChange(s); 1 carries program 47, 0 carry slot 32
  useSampleIdsAsPrograms=true  -> 10 ProgramChange(s); 0 carry program 47, 1 carries slot 32
```

The first line is what shipped: the FF5 bank was asked for program 47, has no entry for it, and
`articulationForProgram` falls back to `program % articulationCount` — a sample several slots away.
That is the same cross-wire docs/24 records for FF4 ("a guitar that should be a timpani"), and it is
why "replace the soundbank and just have FF5 music playing in FF7's driver" could not sound right.
`ui/shell.cpp` now sets `opts.useSampleIdsAsPrograms = replaceSnesBank_`, mirroring
`opts.replaceSoundbank = replaceSnesBank_` in the FF4 path.

**[V] The modal's row NAMES were read from another song's slot map on the `.spc` route.** The names
come from `kFf5SlotMap[song][program]`, and the song was taken from `activeSnesSongIndex_`, falling back
to 0. That index is set by `openSnesSong`, so the ROM route is right — but the Open modal's `.spc`
route runs the same `openSpcBytes` with that index **stale** (the previous ROM song, or -1), so an
independently opened snapshot was labelled out of song 0's slots. The ordinal is now derived from the
decoded song's own title (the identity the slot map was recorded against) and the active index is used
only after it has been checked to be the same song.

**[V] NOT every song asks the mapping question, and that is correct rather than a defect.** The modal's
rows are the programs the sequence SELECTS (`$EA` operands), so a song that selects none raises no
modal. Measured: **119 "The Fierce Battle"** and **218 "The Silent Beyond"** carry zero `$EA` events,
while 101 "Ahead on our Way" carries 10 and 107 "The Battle" carries 98. `buildFf5MappingSource`
already documents the "The Fierce Battle yields ZERO `$EA` operands" case and lists the song's loaded
slots instead. **A song with no `$EA` still converts** — asserted in `tests/ff5_convert.cpp`, so
"no modal" cannot quietly become "no sequence".

### 7.3i THE OFF-BY-ONE THAT MADE EVERY FF5 SAMPLES IMPORT PLAY THE WRONG SAMPLE

**[V] The reported symptom.** "Samples are still defaulting to FF7 samples when I click replace soundbank."
The 7.3h work made the sequence name the FF5 sample SLOT and the bank serve it, and the transport reported
`FF5 sample bank (14 articulations)` — every visible sign of success — while the sound was wrong.

**[V] The cause: the slot table stored a 1-BASED index where every consumer indexes a 0-BASED array.**
`tools/make_ff5_sample_library.py` emits its manifest with `for index, r in enumerate(rows, start=1)`, so
`sample_library.json`'s `index` field is `position + 1` — verified over all 40 rows. `make_ff5_slot_map.py`
looked a slot's sample up by CONTENT, got the array POSITION, and then stored the row's `index` field.
Every consumer indexes the generated ARRAY with it (`buildFf5BankForImport` copies
`kFf5LibrarySamples[row]`), so every slot resolved to the NEXT sample in the library.

Measured, on 101 / 107 / 110 / 111 / 218, matching each slot's loaded ARAM bytes against the library's ROM
windows over every alignment in a ±24-byte window:

| | before | after |
| --- | --- | --- |
| slots whose row holds the loaded sample | **0** | **all** |
| slot 32's row, "Ahead on our Way" | claimed 20 (content found 19) | claimed 19 (content found 19) |
| loop offsets agreeing with the cartridge | — | every looping sample |

**This is why it was hard to see.** The wrong row is still a real FF5 sample of a plausible length, so the
bank plays a complete, in-tune instrument rather than silence; the note counts, the tempo, the transport's
bank name and the "program map serves every slot" check are all unchanged. Only the SAMPLE is wrong.

**[V] The fix, in the generator rather than the table.** `make_ff5_slot_map.py` now stores the 0-based
POSITION, which is what the array is indexed by. Two callers need the name files' key instead, and they add
one explicitly: `ff5NameForRow` (`akao_snes_import_driver.cpp`) and the modal's name bridge in
`ui/shell.cpp`. The names were wrong by the same one all along — "Ahead on our Way" slot 32 read `ebass`
where the library's oboe is.

**[V] THE TRAP THAT MADE THE FIRST VERIFICATION SAY "39 OF 39 WRONG" ON A CORRECT MAP.** The ROM route
synthesises an `.spc` that carries the driver, the song bytes, the zero page and the sample DIRECTORY — but
**not the sample data**. Its ARAM reads zero wherever a sample should be, so `ff5ResolveProgram`'s "loaded
extent" is all zeros and any content comparison against it fails for every slot. Verified directly: slot
32's ARAM at `$490E` in the synthesised image is 36 zero bytes. **Any future sample verification must read a
real `FF5SNES/*.spc`, not `buildFf5SpcFromRom`.** (`entry.aramBytes` from the ROM image also feeds
`findInRom`, which is why a ROM-image manifest reports a romOffset in low-ROM padding.)

**[V] The guard.** `tests/ff5_slot_map.cpp` is a new ctest. It is fixture-free for the index space — a
1-based value reaches `libraryRows`, one past the last valid position, so "no entry is outside the array"
catches the old scheme — and, with the fixtures present, it compares every slot of five songs against the
snapshot's own ARAM. Proven to catch the defect: with the old table restored, **4 checks fail and 39 of 39
slots mismatch**; with the fix, 7 checks pass and 0 of 39 mismatch.

### 7.3j THE SAMPLE LIST WAS ONLY AS COMPLETE AS THE DECODER'S WALK

**[V] The reported symptom.** "when I load an FF5 song from the ROM, I see incorrect or incomplete sample
lists ... FF5 Battle theme only had 4 samples when I know it has more than that."

**[V] The cause.** `buildFf5MappingSource` built the modal's rows from `ff5SongProgramOperands` alone —
the `$EA` operands the DECODER's walk reaches — and §7.3f records that a large fraction of tracks stop
early (96 on an unresolved jump, 102 looping for ever, and some walks leave their own track). **CORRECTED
(§11.9): the unresolved-jump count is 54, not 96** — the Lead re-measured all 535 tracks and the figure that
belongs here is reachedEnd 105, loopsForever 376, budgetExhausted 0, empty 1, stoppedOnUnresolvedJump 54. The
argument is unchanged: the row list was exactly as complete as the least reliable part of the pipeline. The
fallback that listed the song's LOADED slots ran only when the operand list was **empty**, so a song with four
operands and eighteen loaded samples got four rows.

Measured over the 67 snapshots (`scratch/ff5/tempo/probe_sample_coverage.cpp`):

| song | loaded slots | slots the decode names |
| --- | --- | --- |
| The Battle | 18 | **4** |
| Lenna's Theme | 18 | **0** |
| The Fierce Battle | 18 | **0** |
| every one of the 67 | 18 | as few as 0 |

The 14 unlisted slots on "The Battle" could not be mapped at all, so they kept the FF7 default — the same
"samples are wrong" symptom by a second route, independent of §7.3i's wrong-sample bug.

**[V] The fix, and the rule it follows.** A modal row is a promise about what will be HEARD, and what is
heard is decided by the sample DIRECTORY: the driver plays whatever slot the sequence names, and every
LOADED slot is one the song can name. So the rows are the loaded slots, unioned with the operands the walk
did reach (a walk operand can name a slot the directory has since emptied, and must still be listable and
honest about resolving nothing). Measured result, the modal's INPUT column:

```
The Battle         #32 strings  #33 trumpet  #34 ebass   #35 crash  #36 chh   #37 ohh
                   #38 kick     #39 rsnare   #40 glock   #41 (none)
Ahead on our Way   #32 oboe     #33 trumpet  #34 strings #35 ebass  #36 chh   #37 ohh
                   #38 kick     #39 rsnare   #40 harp    #41 crash
```

**[V] VGMTrans AGREES with the slot reading, and is the right tool for the decode half.** Its V3 event map
gives `$EA` = `EVENT_PROGCHANGE`, whose handler is one line — `uint8_t newProg = readByte(curOffset++);
addProgramChange(...)` — so VGMTrans also treats the operand as the sample number, with no mapping table and
no percussion remap for V3. That is the same "program == slot" rule this tree's bank module established from
the driver's own `$08F5` handler.

**What VGMTrans would settle next, and has not yet been used for.** It is an independent DECODER of the same
bytes, so its natural job here is the opposite direction from this section: instead of "which slots are
loaded", "which programs does the walk produce" — the number that came out at 4 where 18 samples exist. The
tree already carries `tools/vgmref/vgmref_akao.py`, a VGMTrans-derived reference for AKAO **V1** ported for
FF7 (`AkaoTrack::readEvent`, `LoadEventMap`, `getTempoInBPM`) with a CLI path documented in its README and
never built; FF5 is V3, so the port needs V3's map and its `TIMER0_FREQUENCY` differences. Diffing its event
stream against `decodeFf5SpcSong` on the 67 snapshots is the measurement that would show WHERE the walk
stops and whether it should, rather than inferring it from the tracks that stop.

### 7.3k THE PSF EXPORT NOW PLAYS, AND THE ONE QUESTION THAT IS STILL OPEN

**[V] How the export was brought from silence to sounding.** Rendering it with `psf_spu_trace` (the
PSF-SPU player's own emulator core, headless) rather than trusting the file turned four separate defects
into measurements. The tool's own numbers, same host, same code path:

| export | register writes | KEYON | active voice snapshots |
| --- | --- | --- | --- |
| plain FF7 song (**control**) | 2486 | 188 | 1309 |
| FF5, song id **0** | 245 | 2 | **0** |
| FF5, song id **1** | 1774 | 172 | **951** |

The control is what makes the rest attributable: a plain FF7 export through this path reproduces its
source exactly, so the container and the export mechanism were never the fault.

1. **`flattened_` was empty on the FF5 route.** `openSnesSong` loads the FF7 host image explicitly; the
   FF5 path reaches `openSpcBytes` directly and never did. The encoder's overlay check compares the
   sequence's frame offset against that image, so it refused with *"the source frame holds 0 byte(s) with
   the sequence at 1835008"*. It also made `AkaoBank::find(flattened_)` find nothing — which is why the
   transport could say *"bank in use: NONE"* while the FF5 bank was loaded, and why
   `SongFacts::aramBankBytes` read 0. **That empty image was the real cause of the "12K out of 512".**
2. **The FF5 bank's program map was 256 entries where the FF7 driver's table is 128.** A ProgramChange
   operand is one byte, and `replaceBankInImage` writes one RECORD per program into a 128-record table,
   so the export died with *"256 records do not fit the host's 128-record table"* while the FF4 bank (128
   all along) exported fine.
3. **The AKAO header's `id` at 0x04 was 0**, and the driver initialises and then idles at 0. An FF7
   sequence's id is its index in the soundtrack (101 "The Prelude" reads 96). `Ff5ConvertOptions::songId`
   now comes from the song's own table ordinal.
4. **The synthesised ROM image carried no DSP block** (§7.3j's sibling): `DIR` = 0 pointed the sample
   directory at ARAM `$0000`. Measured 3 present song slots against the snapshot's 10; now 10, identical.

**[?] THE OPEN QUESTION: which articulation table does the FF7 driver read at runtime?**
With the export playing, the driver keys samples at **0x21A, 0x36B, 0xABB, 0xEAA** — and those are
exactly the FF5 bank's INTERNAL sample offsets (538 / 875 / 2747 / 3754), i.e. the values from BEFORE
`replaceBankInImage` shifted them into the host's section. The spliced table is present and correct: the
records at image `+0x156800` carry `spuStart` 0x1020 / 0x103B / 0x1056 and, for program 32, 0x55D7.
Searched: the observed values appear NOWHERE in the exported image as u32, nor as u16 in any of
`raw`, `<<1`, `<<3`, `<<4`, `>>1`, `>>3`, `>>4` — so the driver is not reading them from a table in this
file at all. `AkaoBank::find` reports **one** collection for the FF5 image and **two** for the FF7 control,
so a second table exists in the control that the replacement path never writes; whether the driver reads
that one, or builds its own from the executable's own data, is the question to answer.

**The next step is a disassembly, not more searching.** The FF7 driver's record-fetch is the thing to
read: find where it loads its table pointer and what it adds to a record's `spuStart` before writing the
SSA register, then make `replaceBankInImage` write whichever table it uses. Two probes are ready and
cheap: `scratch/ff5/tempo/find_driver_table.py` (encoding search) and
`scratch/ff5/tempo/which_table.py` (candidate tables), and `psf_spu_trace` gives the oracle — a correct
replacement must show the driver keying addresses from the spliced range (0x1020..0x9251 for this bank)
instead of 0x21A/0x36B/0xABB/0xEAA.

**[V] The in-app path is NOT blocked by this.** The application plays its own `AkaoBank` through
`Player::resolveProgram` -> `AkaoBank::articulationForProgram`, which uses `programMap` directly and never
touches the PSF container, so the replaced bank is what the sequencer sounds. This question is about the
EXPORTED file, which is the artifact the PSF-SPU tool audits.

### 7.3l WHY FOUR SONGS COULD NOT BE IMPORTED, AND THE THREE BOUNDS IT TOOK TO FIND THE RIGHT ONE

**[V] The defect.** `inSongRegion` bounds a track walk to `$1B00..$D200`. Every byte above the song's own
data is the ARAM **sample area**, and sample bytes are almost all below `$D2` — which the walk reads as
**NOTES**. Nothing stopped a track there, so a desynchronised walk manufactured music out of samples.

MEASURED (`scratch/ff5/tempo/probe_tracks`), on the ROM-synthesised images:

| song | tracks | notes |
| --- | --- | --- |
| 38 Critter Tripper Fritter! | 7 tracks × 0 commands | **20,000 notes each** (140,000) |
| 22 Run! | — | 93,905 |
| the corpus's busiest **real** track | — | **1,078** (A New Origin); nothing above 2,000 |

Those phantom notes made four songs need **94,492..160,726** bytes against the FF7 header's **65,535**-byte
ceiling, so they could not be imported at all — the user's "won't load" symptom, by a route nobody had
measured. Songs 22, 31, 38 and 42.

**[V] Three bounds were tried. TWO WERE REJECTED, and that is the part worth keeping.**

* **The song's data end** — the lowest non-resident sample-directory start, i.e. the first byte of the
  sample area. It took **all 67** songs to converting, which is why it was nearly adopted. **IT WAS WRONG.**
  `tests/ff5_decode.cpp`'s pinned digests caught it: it cut 13 notes from "The Silent Beyond" (track 6
  105→93, track 7 92→91) **and stopped seven tracks of "107 The Battle" while they were still in their own
  music**, costing that fixture its envelope commands and breaking `ff5_convert`'s ADSR check. The 13 notes
  *did* look phantom — the walk stopped at `$CF43`/`$CFCB`, inside slot 41's sample (`$C651..$CC0C`) — but a
  bound that also truncates real music is not justified by the phantom notes it happens to remove. **The pin
  was re-taken on that phantom evidence and then reverted** when the second symptom appeared; it is back to
  its original value, and the episode is recorded in the test file so the reasoning is not lost.
* **A byte span** (a track may not move more than N bytes from its start): never worked at any threshold.
  Song 42 still needed 66,401 bytes with a 16 KiB cap; an 8 KiB cap already cut 13 notes from a real track.
  Measured track extents run 13..49,044 bytes with a median of 101, so span cannot separate "long" from
  "runaway".
* **A notes-per-command ratio**: **no separation at all.** Over 534 tracks the highest ratio among tracks
  with 8+ commands is **24.2**, and that is a *real* track of "Four Valiant Hearts".

**[V] What was adopted: a per-track NOTE CEILING of 2048, and the value is measured, not chosen** — twice
the corpus's own maximum (1,078). A runaway (13,000–20,000) hits it at once; real music cannot. A track that
hits it is marked `stoppedOnUnresolvedJump` and named in the diagnostics.

MEASURED AFTER: `ctest` 61/61 with **both pinned digests unchanged** (`0x4839376AF9CC12FA`,
`0x632C3E4FBD999565`) — the check that would have caught the wrong bound, and did; `ff5_convert`'s ADSR check
passes (103 ADSR-family events in, 4 envelope commands out); and **all 67 ROM songs convert**, measured
through the shipped path (`scratch/ff5/tempo/sweep_conversions.py`, one process per song, parsing the report
`--snes-song N --replace-bank` prints).

**[?] What this does NOT do.** Songs 38 and 42 still carry 14,343 and 16,007 notes — the ceiling truncates
each runaway track at 2048 rather than finding its real end, so those two songs are **importable but not yet
correct**. Finding the true track end is the same open question as §7.3f's jump base (docs/44 Q-17): the
`$FA`/`$F9` destination needs `dp $06/$07` at the instant the jump executes, which a snapshot cannot supply.

### 7.4 The reproducibility probes

Every `[V]` claim above can be re-derived from the fixtures with a short script. The probes live in
`scratch/ff5/` (not committed — `scratch/` holds working notes, and the fixtures themselves are gitignored
under D9):

| probe | what it establishes |
|---|---|
| `probe_pc.py` | the PC-field layout, by testing candidate offsets against 61-of-68 agreement |
| `probe_diff.py` | the per-byte ARAM variability map of §2.2, and the 22,864/42,672 split |
| `probe_map.py` | the ARAM→ROM chunked copy map of §2.2 |
| `probe_header3.py`, `probe_base.py` | the zero-page track pointers and the ROM-base test |
| `probe_durtable.py`, `probe_f9.py` | the duration table at `$192F`; the `$F9`/`$FA` handlers |
| `probe_adsr.py` | the `$1A00`/`$1A80` extents and the `ADSR1` uniformity |
| `probe_eon.py`, `probe_eon2.py` | the `EON` writer search and the loader loop |
| `probe_stinger.py`, `probe_ending.py` | the four-song `FA 35 19` context and its reachability |
| `probe_spc.py`, `probe_spc2.py` | the DSP register census used in §5.2 |

The driver task's own listing is `scratch/ff5/driver/ff5_driver.asm` (2,695 instructions) with
`python scratch\ff5\driver\walk.py --verify` regenerating the decode hash, and the audit's verdict table is
`scratch/ff5/audit/audit.md`.

### 7.5 The Mesen 2 MCP interface, and the two silent traps in it

The emulator used for live confirmation is the **Mesen2 MCP-enabled fork** at
`F:\InfinityTester\SNES Version\mesen-mcp\bin\win-x64\Release\Mesen.exe`. It starts a native MCP server
on TCP `127.0.0.1:12345` unconditionally at process start (`Core/Shared/Emulator.cpp` line ~98:
`_mcpServer.reset(new McpServer(this, 12345)); _mcpServer->Start();`). It accepts a `.spc` directly —
`BaseCartridge.cpp` detects the `SNES-SPC700 Sound File Data` magic and calls `LoadSpc()` — which is far
more deterministic than driving the ROM's menus.

**[V] `read_memory` takes `memory_type` as an INTEGER, and the key is spelled with an underscore.**

```json
{"id":1,"method":"read_memory","address":0,"size":2048,"memory_type":1}
```

`McpServer.cpp` parses it with `ExtractInt(json, "memory_type", -1)`. A request that passes
`"memoryType":"SpcRam"` as a **string** is not an error: the key is never found, the value defaults to
`-1`, and the handler falls back to `GetCpuMemoryType(consoleType)` — returning **SNES CPU-bus bytes with
no error at all**.

**[V] And the index numbers are NOT the ones the header's enum ordinals suggest.** They were established by
**content matching** — comparing what came back against the `.spc` file's own bytes — not by reading
`MemoryType.h`:

| index | what it actually is | how it was identified |
|---|---|---|
| **1** | SPC ARAM (64 KiB) | 6 of 7 windows byte-identical to the `.spc` file |
| 22 | SPC IPL ROM | `CD EF BD E8 00 C6 1D D0` at offset 0, and correctly never changes |
| **23** | SPC DSP register file | `MVOL`/`DIR`/`FLG`/`ESA` match the `.spc` file exactly |
| 24 | **hard zeros** | **not** the DSP, despite `SpcDspRegisters` being ordinal 24 |

**This is the second silent wrong-answer trap in the same tool, and it bit twice.** Two early traces read
indices 22 and 24 for ARAM and DSP — the ordinal-looking values — and produced a "frozen DSP" and a "frozen
ARAM" that were pure artefacts of reading the IPL ROM and a zeroed buffer. **The general rule: identify a
memory region by matching its CONTENT against a known file, never by trusting an enum's ordinal.** The
correct indices for this round are **1 for ARAM and 23 for the DSP register file.**

This is recorded as a first-class trap for the same reason docs/24 §7 exists: it is a silent
wrong-answer generator. A tool that returns plausible zeros instead of failing is more dangerous than one
that fails.

**[V] Other operational hazards of this MCP build, all reproduced:**

* **A second `load_rom` against a live instance KILLS the process** (reproduced 4×; the socket resets and the
  last stdout line is the `load_rom` parse). **One launch, one load.**
* The port `12345` is hardcoded and single-client, so a foreign `load_rom` silently replaces the media.
* `step_frame` has a hard 1000 ms server-side timeout — chunks of ≤ 20 frames are safe.
* **A trace that shows no activity may be measuring nothing at all.** Connecting before the console is ready
  yields a *plausible, entirely empty* trace that reports success: one run produced 2,400 frames with zero
  KON/KOFF, a frozen `ENDX`, a frozen `dp $EB`, and **0 of 256 ARAM pages ever changing**, with
  `complete=True`. An identical rerun gave 41 KON events and 46 changing pages. The difference was **launch
  timing** — a controlled A/B with `SETTLE=0` versus `SETTLE=10` gave identical results, isolating it to
  *waiting for the listener to accept before connecting*, not to any settle delay.
  **This is the third silent-empty-result trap in this one tool**, after the string `memoryType` form and
  the wrong index numbers — and the generalisation is the same each time: **a tool that returns plausible
  emptiness instead of failing is more dangerous than one that fails.**

**[V] The emulator is a deterministic frame stepper, not a free-running poll.** `externalControl` is only
ever assigned `false` in this build, so the "MCP owns the clock" branch is dead code and the
`"mode":"external_controlled"` string in the `load_rom` response is a hardcoded label, not a flag. In
practice the first memory read parks the core emulation thread, and frames advance only when the client
calls `step_frame` — measured exactly (`frame_count` 3 → 14 on `step_frame(10)`, → 65 on
`step_frame(50)`, no advance between commands). That is a *better* instrument than a free-running
emulator, because a trace is reproducible. **One caveat:** `step_frame` has a hard 1000 ms response
timeout, so it must be called in chunks of roughly 30–50 frames (~1.5 ms per frame).

### 7.6 Launch discipline

Never launch through a `.cmd`/`.bat` file, and check for a Mark-of-the-Web stream before every launch:

```powershell
Get-Item <exe> -Stream Zone.Identifier   # if this returns a stream, DO NOT launch
```

The Mesen build above was checked and carries no `Zone.Identifier`, so it raises no SmartScreen prompt.
Run it as a managed background job so an unattended run cannot stall, and only ever kill your own
process — a kill from a second process is indistinguishable from a crash.

### 7.7 The reproducibility standard

Every `[V]` claim above can be re-derived from the fixtures with a short script. The probes that produced
them live in `scratch/ff5/` (not committed — `scratch/` holds working notes, and the fixtures themselves
are gitignored under D9):

| probe | what it establishes |
|---|---|
| `probe_pc.py` | the PC-field layout, by testing candidate offsets against 61-of-68 agreement |
| `probe_diff.py` | the exact per-byte ARAM variability map of §2.2 |
| `probe_map.py` | the ARAM→ROM copy map of §2.2 |
| `probe_header3.py` | the zero-page track pointers and the single-implied-ROM-base proof of §2.4 |
| `probe_spc.py`, `probe_spc2.py` | the DSP register census used in §5.2 |

---

## 8. Open questions

Answered questions are kept in place, struck through, because knowing what *was* open and how it closed is
what stops the next round re-opening it.

| # | question | status / what would settle it |
|---|---|---|
| Q-1 | Where is the real song header, if not at `$2000`? | **ANSWERED** — the zero page. §2.4. |
| Q-2 | Is "echo on" per-channel or global in FF5? | **ANSWERED** — per-track, FF4's model. §5.2. |
| Q-3 | Does FF5 use tremolo or pitch modulation at all? | **PARTLY ANSWERED** by the census: tremolo `$D9` is observed 5 times in 4 songs, pitch mod `$E0`/`$E1` likewise marginal. The **totals are understated** while the walk excludes failed tracks, so the census must be re-run through the static region before this is final. |
| Q-4 | Does FF5 use GAIN anywhere? | **ANSWERED — no, and now empirically.** `GAIN` is written exactly once at boot (`$A0` to all eight voices), is **inert** because `ADSR1` bit 7 is set everywhere, and `ENVX` decays per an ADSR envelope. §5.3. |
| Q-5 | What does the 16-byte block at ARAM `$19F0` mean? | **ANSWERED** — `$FF` fill in the samples examined. |
| Q-6 | Are the ROM sample chunks a global bank sliced per song, or per-song data? | **ANSWERED** — a global bank of 65 samples; each song loads a 10-sample subset which is a **truncated prefix** of the ROM encoding. §6.1. |
| Q-7 | ~~Which zero-page pointer cluster is which?~~ **ANSWERED** — there was only ever one: the track pointers are `dp $0C + 2t`, `t = 0…7`. What looked like a second cluster was the odd bytes of two interleaved **byte** arrays (loop level at `$5C+X`, `SRCN` at `$5D+X`). §2.4. |
| Q-8 | What are the `(lo, -lo)` pairs at ARAM `$1900`? | **ANSWERED** — there are none. `$1900` is inside the **pitch table**, which runs `$18F5`–`$190C`. §3.5. The `$1A00` values are the 8-entry tuning table (§6). |
| Q-9 | Is the sequence ROM-resident or copied to ARAM? | **ANSWERED** — copied, one chunk per song, all eight pointers implying a single base. §2.4. |
| Q-10 | **Does `durIndex` order the duration ladder by length?** FF5's ladder ascends at 64→72 and 32→36, so it is not monotone. | **OPEN, and the alternatives are now dead.** The two ladders genuinely differ (confirmed from 67 FF4 snapshots), and the index structure is identical, so the non-monotonicity is in the **data**, not the indexing. Remaining hypothesis: either the composer used a deliberately reordered ladder, or the classes do not mean duration at all. **One trace of a note's tick span against `$192F[op % 15]`** settles it. §3.1. |
| Q-11 | **Do the Silent Beyond string tracks use ties?** | **ANSWERED — no.** Hardware shows six **continuous pitch sweeps of +5.02 semitones** (10–14 frames each) with **zero KON and zero KOFF** on the gliding voice, against 74 ordinary one-frame `KOFF`→`KON` retriggers elsewhere in the same song. The strings bend; they do not tie. §4.1. |
| Q-14 | **Is noteIndex 12 the tie or the rest in FF5?** | **OPEN, and now LEANING AGAINST the tie reading.** The `$CF` gate fires live (bit 2 held 146 frames), but voice 2's `ENDX` bit was raised for 67 of those 72 samples and its last `KOFF` was 100 frames *before* the bitmap was set — there was no held note to sustain. 0 counterexamples of a voice keying while its bit was set. **What decides it is the note-on/note-off REQUEST stream** (`dp $BD`/`$BF` correlated with `$CF`), not the resulting DSP state. §4.1. |
| Q-15 | ~~What writes the live `EON` (`$4D`) value?~~ **ANSWERED** — the per-voice register loader loop at `$0293`–`$02A1`, which copies `mem[dp $C5]` into DSP `$4D`. Confirmed by `DSP $4D == dp $C5` in **68/68** snapshots, with 8 of 8 predictions holding. §5.2. | — |
| Q-16 | **The remaining 108 failed tracks** (of 536) in the corrected census. | **OPEN.** The narrow next step: diff the walk's operand widths against the authoritative table at `$1887`, then run one failing track (101 track 0 from `$1C29`) through the interpreter and show where the static walk and the driver diverge. |
| Q-17 | **Where does `FA 35 19` land?** | **ANSWERED (2026-10-17, section 14).** The jump base is `(h + 0x14) - readAramWord(h)` from the song's own relocation header, so it is not a runtime quantity at all: `123 Run!` and `209 Waltz Suomi` are the two snapshots whose `dp $06/$07` disagrees with their header, and both resolve correctly once the header's value is used. |
| Q-18 | **What does the shared four-song ending script at ARAM `$25FE` do?** | **ANSWERED as far as the jump is concerned (2026-10-17, section 14)** -- every `$FA`/`$F9` in a recovered song is now followed through the header-derived base, so the script is reached when the stream reaches it. What the script's last two commands (`D2 FA`, `D4 82`) MEAN musically is still a description, not a measurement. |
| Q-19 | **What is the main CPU's own driver doing during those 28 ms?** The main CPU streams commands to the SPC through ports `$2140`–`$2143`; knowing the call sites in the main program would explain why the `.spc` set was dumped where it was. | **OPEN, and genuinely outside this round's fixtures** — it requires disassembling the main program in `Final Fantasy V (Japan).sfc`, which is a different task from reverse-engineering the sound driver. Named so a future round can decide whether it is worth it. |
| Q-20 | **Is there a mid-playback `.spc` on this machine?** | **PARTLY ANSWERED, and the remaining difference is characterised but NOT explained.** The `.spc` path *does* run the driver in the emulator — 41 note-ons, 46 changing ARAM pages — while the ROM path boots to an uninitialised DSP. But **not every file runs:** `129 What?` changes **5,556 bytes of its own ARAM** (so the driver *is* executing) yet every DSP value is frozen — `KON` distinct `[0]`, `KOFF` `[0]`, `ENDX` a single value `$EF`. All 68 headers are byte-identical on every timer-relevant field, and the driver itself differs by only 55 of 6,656 bytes between the two files, so **the difference is in song data and state**. The concrete lead: **What?'s eight track pointers span only `$1C25`–`$1D62` (~320 bytes) against Silent Beyond's `$1C2F`–`$235A` (~1,830 bytes)** — six times more compact — but **no pointer is degenerate** (all targets hold non-zero bytes, none null or out of range), so the compression is **a hypothesis, not the cause**. §5.1. |
| Q-21 | ~~Is the boot-time `GAIN = $A0` active or inert?~~ **ANSWERED — inert; ADSR mode is active.** `ADSR1` bit 7 is set on every voice of every file sampled, and `ENVX` shows a smooth multi-frame decay (121 → 0 over 26 frames on V1/V2) where a fixed-gain setting would hold it flat. A hardware reading of "GAIN mode" was withdrawn after challenge. §5.3. | — |
| Q-22 | **Why does the change region for echo stop 44 pages in, where `EDL = $05` implies 81?** | **OPEN.** Most likely benign — 3.6 s may be too short for the ring to wrap that far — but that is a hypothesis. A longer capture on a sustained-echo song would show whether the region grows past `$EE00`. §5.1. |
| Q-18 | **What does the shared four-song ending script at ARAM `$25FE` do?** It is byte-identical in 217/218/219/220 and absent in 221. | **OPEN.** Same measurement as Q-17. Its last two commands are `D2 FA` (volume) and then `D4 82` (pan), so it is a short scripted outro rather than a jump into a phrase. §4.1. |
| Q-12 | Which opcodes does FF5 use, completely? | **OPEN.** The census's opcode totals exclude 152 tracks whose walk failed on entering the static region; `$F5`–`$F7` are currently unobserved across 43 of 46 mapped opcodes. Re-walking *through* the static region with events labelled `shared` is the fix, and the totals must be re-reported. |
| Q-13 | Is there a ROM song table? | **OPEN, and probably no.** Re-tested with the correct HiROM mapping: longest consecutive pointer run is 1; the 67 offsets have 65 distinct gaps, refuting a `base + index × stride`; and 31 of 66 adjacent filename pairs are ROM-order inverted. §6.2. |

## 9. Round record — 2026-10-13 (accuracy round: tuning, loops, sequences)

Probes for everything below live in `scratch/ff5/ab/` (gitignored); each number names the probe that produced it
so it can be re-run.

### 9.1 The base key is 69, and it is measured, not inherited

The open question was VGMTrans' 69 against the bank's old 72. It is settled by comparing the two players on the
same sample at the same key, both sides read as a 12.4 playback rate:

* `psfinfo --voice-trace` on a PSF that carries the FF5 bank gives every note's PITCH and the KEY it was keyed at.
* The cartridge gives the pitch register `$x2/$x3` and `$x4` (SRCN), read live through the Mesen 2 MCP
  (`capture_voices.py`).
* `pair_tracks.py` fits ONE transposition per track that explains the most emitted pitches, which needs no key on
  the cartridge side and cannot be fooled by the two captures covering different loop passes. Over the five
  multi-key tracks of "The Battle" the fit is -2.1, -0.1, +4.9, +2.9 and +0.1 cents -- **the tuning is already
  right to within a few cents**, and moving the base to 72 would move every one of them by +300.

Concretely, track 1 key 62 gives `$0A95` (2709) and the cartridge holds `$0A97` (2711) for the same sample: 1.3
cents. Track 1 key 64 gives `$0BE0` (3040) against `$0BE4` (3044): 2.3 cents.

**A SECOND SONG WAS TRIED AND IS INCONCLUSIVE, which is recorded rather than smoothed over.** For 104 "Hurry!
Hurry!" the capture has all eight voices with rich rate sets (SRCN 32, 33 x3, 34, 35 x2, 36), and the pairing is
anchored by SRCN == program rather than searched (`probe_pitch_pairs.py`, written because the search in
`pair_tracks.py` picked the richest voice for six different tracks -- over-fitting). The fits where they engage have
TIGHT residuals -- 0.1 to 0.3 cents -- but they explain only part of each emitted pitch set (5/5, 8/12, 1/1, 2/2),
and the three voices that all hold SRCN 33 disagree with each other on track 3 (-7.8, +1.2, +9.3 cents). A fit that
explains 3 to 8 of 12 pitches cannot support a tuning claim, and the cause is the window: our export's pass is
15.5 s while the cartridge capture is a different phase of a longer song, so the two pitch SETS barely overlap.
The Battle therefore remains the one song where pitch agreement is established (8 of 8 tracks, a few cents), and the
way to broaden it is a song, or a sample, whose notes are few enough that the sets must coincide.

**THE "CLAMPED ARTICULATION" WAS MEASURED ON THE WRONG BANK.** `art 32` reaching `$3FFF` came from a PSF exported
with `--spc`, and that export carries the **FF7 host bank byte for byte** -- `psfinfo --bank` on it and on a plain
FF7 export differ in **0 of 99 rows**. The FF5 bank is spliced only when `bankWasOverridden()` is true, which needs
the ROM route: `--rom "FF5SNES/Final Fantasy V (Japan).sfc" --snes-song 6 --replace-bank --export-psf <out>`. The
clamp was the FF5 sequence played through FF7's instruments. Any pitch, loop or envelope figure taken from a
`--spc` export before this round is a figure about the FF7 bank.

### 9.2 The tuning table, and the one place per-slot matters

`$1A00 + slot*2` for the slots a song uses (32..41) decodes under the table's own law to the rates the cartridge
plays: slot 38 is `$00C0` = 0.75 = -4.98 semitones, and the DSP holds `$0C00` (0.75 of unity) and nothing else;
slot 34 is `$A0FC` = -0.230 and the DSP holds `$0FC9/$0FCA` (0.985) beside a dominant `$1000`. Slots 0..7 are
`$A0E0` (-2.263) and slots 8..31 are the `$FFFF` sentinel.

The builder keys each articulation's tuning by the FIRST slot holding that sample. `probe_tuning_scope.py` over all
68 snapshots finds **6 songs where two slots hold the same sample at different tunings**, and only one is
material: 128 "The Day Will Come" holds sample `$6E6D` at slot 35 (`$A0FC`, -0.23) and slot 38 (`$B0E0`, -2.26), so
one of the two is two semitones out whichever slot wins. The rest are 3-23 cents. **OPEN**: making the tuning a
property of the slot rather than of the sample (one articulation per (sample, tuning) pair) is the fix, and it is
NOT a one-file change: `MainWindow::ff5BankWithNames` (ui/shell.cpp) joins names to articulations
**positionally** -- "the bank's articulations are one per COPIED sample in ASCENDING library-position order, so
the k-th articulation is the k-th wanted position". A clone for a second tuning breaks that order and would hand
the affected songs' instruments the neighbouring name. The two changes have to land together.

Also measured and clean, so the next round need not: no snapshot has a LOADED slot whose tuning word is the
`$FFFF` sentinel (0 of 68, `probe_sentinel_slots.py`), so the builder's default of unity key 72 for a skipped word
is never reached for a slot a song's directory names. If it were, the table's own law reads `$FFFF` as unity key
69 and the default would be three semitones sharp.

### 9.3 The three resident wavetables are loops (FIXED, commit 08f406e)

Every song loads three 27-byte wavetables into slots 0, 1, 2. Their directory entry is `start == loop` and a
9-byte delimiter block sits at `start`:

```
slot 0   DIR start $4800 loop $4800
  $4800  02 00 00 00 00 00 00 00 00   (delimiter; its own bit 1 is set)
  $481B  8B DC CB CC DC CC CC CC CD   END=1 LOOP=1
```

`tools/make_ff5_sample_library.py` measured the loop with `loop_field > data_start`, and `data_start` is the
post-delimiter address, so `loop_field` ($4800) was 9 bytes BELOW it, the test could not pass, and the library
recorded `hasLoop: 0` for all three. The bank emitted the most-used instruments in the game as one-shots: 48
samples of audio and then silence, where the S-DSP repeats the stream for ever because its END block says LOOP.

Over all 882 loaded slots of the 67 snapshots (`probe_loop_corpus.py`):

| | before | after |
|---|---|---|
| the library calls looped | 526 | 727 |
| "one-shot, but the cartridge END block LOOPS" | 201 | 0 |
| looped rows whose directory offset is the library's exactly | 0 | 201 |

(The other 517 match it plus the one-block delimiter, which `akao_bank.cpp` already documents.) At the SPU level
(`probe_ff5_flags.cpp`), "The Battle"'s bank goes from 7 looped / 7 one-shot to **10 looped / 4 one-shot**, and
each resident now encodes END|REPEAT (`$03`) on its last block with LOOP-START (`$04`) on the block its record's
`spuLoop` names -- the two flags that make a PSX voice repeat rather than stop.

`tests/ff5_bank` asserted `samples.size() % 9 != 0` as a "raw BRR got through" check. 4401 SPU-ADPCM blocks is
70416 bytes, a multiple of 16 **and** of 9, and the residents' repeats made the section exactly that size, so the
check fired on a correct bank. It is replaced by the invariant that actually separates the encodings: every
articulation's own extent is a whole number of 16-byte blocks.

**AND IT REACHES THE FILE THE USER RUNS.** `dist\8Cetra\8Cetra.exe` (the packaged binary, not the build tree)
exported `--rom ... --snes-song 6 --replace-bank` and its bank reads 10 looped / 4 one-shot, with records 0-2
looping at `spuStart + 0x20` over 2080-byte samples. The same command against the pre-fix binary gave 7 looped /
7 one-shot with records 0-2 reading `spuLoop == spuStart` and 48-byte samples.

### 9.4 Sequences: the cartridge-side note counter, and a retraction

The loop-point fix (d4aff18) is verified by note count and by every track ending at tick 3840. This section records
the cartridge-side counter that question needs -- including the round in which the first counter built here was
found to be wrong, because the number it gave was quoted before it was cross-checked.

**THE FRAME CLOCK.** `get_state` returns `frame_count`; it advances 0-1 per sample while paced reads are being made
and it **WRAPS AT 4096 FRAMES** (68.1 s of music) -- one capture recorded stray frames 0 and 4079 inside a
225..1037 window and another ran a 980..52 span, which is what identified the wrap. Any counter has to add 4096 on
a step back and DISCARD a step forward larger than a few frames per sample.

**COUNTER 1 (WRONG): THE DRIVER'S REQUEST BITMAPS.** `capture_requests.py` counted rising edges of `dp $BC`
(key-on request) and `dp $BD` (key-off), which docs section 4.1 establishes from TSET1/TCLR1 sites. It gave
**226 note-ons / 7.53 per second** on "The Battle" and 824 / 33.5 per second on "Hurry! Hurry!", and on those
figures this section previously claimed a 2.4x note-density defect. **THAT CLAIM IS RETRACTED.** `$BC` is cleared
at a KEY-OFF, so a percussive voice that is RETRIGGERED while its bit is still set produces one edge for a whole
run of hits -- and the tracks that "disagreed" were exactly the drum tracks.

**COUNTER 2: ENVX ATTACKS, AND IT AGREES WITH THE EXPORT.** A key-on with a fast attack resets the voice's
envelope, so `ENVX` ($x8) jumps back up at every hit; `capture_envx.py` counts those jumps per voice on the same
clock. Over **29.9 s of music** on "The Battle":

| counter | count | per second |
|---|---|---|
| `ENVX` attacks (any key-on) | 466 | 15.58 |
| `dp $BC` rising edges | 131 | 4.38 |
| `$x4C` KEYON latch edges | 77 | 2.57 |

So the bitmap saw **28 %** of the attacks and the register latch **17 %** -- and the latch's 4.096 ratio, on which a
division by four was once applied and then removed, is the same artifact seen from the other end. (The removal was
right; this is a second, independent reason it was.)

Against our export's 524 emitted note-ons over the 29.5 s pass = **17.8/s**, the attack counter's 15.58/s is
**within 14 %**, and the two SRCN-anchored pairs now read: voice 4 (only SRCN 34) **3.48 attacks/s against track
5's 4.27** and voice 5 (SRCN 38/39) **3.41 against track 6's 3.76** -- 10-23 % apart. `ENVX` is itself a floor (a
retrigger from an already-high envelope makes no jump), so the cartridge's true rate is at or above 15.58/s and our
17.8/s sits just above it, which is the agreement the note *density* question needed.

**THE RHYTHM ITSELF MATCHES.** Per-voice attack-interval MEDIANS on the cartridge are 0.183 s (three voices),
0.349 s (three voices) and 0.715 s -- ratios 1 : 1.91 : 3.91, which is the doubling structure our duration table
exists to express -- against our per-track medians of 0.184 s (two tracks) and 0.369 s (five). The fastest agrees
to **0.5 %** and the next to **5.7 %**. What differs is how many tracks carry the fast figure (three voices against
two) and the 14 % total-rate residual, which is inside the attack counter's own floor: a voice that HOLDS a note,
or is retriggered from an already-high envelope, produces no detectable attack. Cartridge voice 2 shows ONE attack
in 29.9 s while holding a sustained note, and our track 3 has 71 notes -- so the per-voice table is a floor in both
directions and the index pairing is not established for voices other than 4 and 5.

**THE ORDER QUESTION, FIRST MEASUREMENT: THE POINTERS DO NOT MATCH THE DECODED TRACKS.** The driver walks the same
ARAM the decoder reads, and section 2.4 puts the eight track pointers at `dp $0C + 2t`. `capture_pointers.py`
sampled them for 25 s on "The Battle" (9870 samples, 0 rejected frames) and the two sides were made comparable
first: `probe_snapshot_song.py` shows the snapshot's ARAM `$1B80..$24A2` is the ROM song blob's slice for song 107
**2338 of 2338 bytes identical**, so the fixture is the song the table names and the addresses are the same space.

| pointer slot | walked | decoded track(s) whose events lie in that range |
|---|---|---|
| 0 | `$1C48..$1C72` | track 0, 9/9 events (100 %) |
| 1 | `$1C95..$1CC0` | track 0, 11/11 (100 %) |
| 2 | `$1CE4..$1D0F` | track 1, 10/10 (100 %) |
| 3 | `$1D2A..$1DB5` | track 1 15/15 and track 2 10/10 (both 100 %) |
| 4,5,6 | `$1DD6..$1E49` | track 2, 17/17 (100 %) |
| 7 | `$1E6E..$1E7B` | no decoded event at all |

Every event address inside a walked range WAS visited, so the driver is reading exactly the bytes the decoder
attributes to those tracks -- but **two pointers walk what we call track 0 and four walk what we call track 2**,
while nothing walks our tracks 4-7.

**THE SHARED-PHRASE CANDIDATE IS REFUTED, AND THE ENTRY POINTERS AGREE EXACTLY.** Two checks were run before
drawing a conclusion, and both are negative results worth keeping:

* The decoder's own `Ff5Track::stoppedOnUnresolvedJump` is **false for all eight tracks** of "The Battle", so the
  mismatch is not "the decoder gave up at a jump". (Each track also reports a full `endTick`: 4224 for tracks 5 and
  6, 288 for track 7.)
* `Ff5Song::trackPointers`, the snapshot's OWN `dp $0C + 2t` values at dump time, are
  `$1C27 $1CDD $1D95 $1E4C $1F07 $1FFE $20C6 $20EE` -- **exactly the eight starts in the ROM song table**, so the
  table, the snapshot and the decoder agree at the entry. What disagrees is where the voices are LATER: the live
  capture's first sample is `$1C49 $1C96 $1CE5 $1D2E $1DD6 $1DF2 $1E17 $1E6E` and its last is
  `$1C71 $1CBF $1D0E $1DA0 $1DE2 $1DF2 $1E32 $1E77` -- the eight pointers have CONVERGED into a region roughly
  `$1C49..$1E77` rather than spreading over the eight table starts ($1C27..$20EE).

So the tracks start where the table says and the voices end up somewhere much narrower, while our decoder keeps each
track linearly in its own region. THE NEXT MEASUREMENT was what makes a pointer leave its region: Q-17 already
names the mechanism (a `$FA`/`$F9` destination is RELATIVE to a base in `dp $06`/`$07`, a runtime value the
snapshot cannot supply), so the base was read LIVE.

**THE JUMP BASE, MEASURED LIVE, AND THE RESTARTS IT EXPLAINS.** `capture_jumpbase.py` samples `dp $06`/`$07`, the
eight pointers and the frame clock in one window (7856 samples, 37.4 s of music, 0 rejected frames, and the 4096
wrap unwrapped):

* **`dp $06`/`$07` reads `$5BCC`** through the song -- the same figure the earlier round derived from five `$FA`
  branches ($5BDA $5BDA $5BD1 $5BD1 $5BCF, within 11 bytes) and it is now confirmed on the running driver rather
  than solved for. It is NOT constant: around the restart below it reads `$F381`, so a decoder that caches it once
  will be wrong at those moments.
* The pointer set starts ONE PER TABLE REGION -- at frame 2942 it is
  `$1CA4 $1D5B $1E1C $1EDF $1F83 $2081 $20D6 $212F`, i.e. regions 0,1,2,3,4,5,6,7 in order.
* Then three times the pointers jump BACKWARDS TOGETHER, which is what a loop event looks like:
  * frame 3789, slots 0-5 and 7: -90 to -218 bytes (the tracks' own inner phrase loops);
  * **frame 4097, all eight**: `$1C6E->$1C2B  $1D2A->$1C81  $1DDD->$1CCF  $1E9F->$1D19  $1F41->$1DBF
    $2037->$1DEF  $20CF->$1E01  $2114->$1E58` -- i.e. the eight tracks restart at
    **$1C2B $1C81 $1CCF $1D19 $1DBF $1DEF $1E01 $1E58**, a compact body inside $1C2B..$1E58;
  * frame 5163, slots 0-3 and 6: -42 to -139 bytes.
* AND THOSE ARE NOT THE DECODER'S LOOP POINTS. Our `Ff5Track::loopAddress` for the same song is $2014 (track 5),
  $20CB (track 6) and $20F2 (track 7) -- inside each track's own ENTRY region -- and after frame 4097 the eight
  live pointers are all in regions 0-3, which is exactly the state the earlier capture caught.

So the defect this pins down is not the note data (the identities matched at 100 % inside every walked range) but
**the loop structure**: the cartridge's tracks restart into a shared body at eight addresses our decoder does not
use, and the decoder loops each track back to a point inside its own entry region.

**THE TWO SETS, SIDE BY SIDE, WITH THE DECODER'S OWN JUMP BYTES.** `probe_track_events.exe` now prints each
track's backward `$FA` jump with its address and raw operand bytes, so the reconciliation has its inputs:

| track | decoder loopAddress | its backward jump | raw bytes |
|---|---|---|---|
| 0 | `$1C4A` | `$1CD0` | `7E C0` |
| 1 | `$1D06` | `$1D87` | `3A C1` |
| 2 | `$1DC9` | `$1E3E` | `FD C1` |
| 3 | `$1E86` | `$1EF9` | `BA C2` |
| 4 | `$1F19` | `$1FF6` | `4D C3` |
| 5 | `$2014` | `$20BB` | `48 C4` |
| 6 | `$20CB` | `$20E4` | `FF C4` |
| 7 | (none) | | |

against the cartridge's frame-4097 restarts `$1C2B $1C81 $1CCF $1D19 $1DBF $1DEF $1E01 $1E58`. The decoder's
offsets from its jump sites are -134, -129, -117, -115, -221, -167 and -25 bytes; the cartridge's are -165 and
then -712, -613, -567, -716, -739, -728 -- so it is not one wrong base or one wrong sign. Two readings remain, and
the next measurement separates them: either the driver's loop body is a COMPACT shared section whose eight
per-track starts are those addresses (in which case our decoder's per-track loop points are simply a different,
larger structure), or the frame-4097 event is a different kind of jump than the one the decoder records.

**AND IT IS NOT THE .SPC FILE RESTARTING IN MESEN**, which is the cheap explanation to rule out: a file restart
would reload the dump's ARAM and re-enter at the snapshot's own pointers, which are the table starts
`$1C27 $1CDD $1D95 $1E4C $1F07 $1FFE $20C6 $20EE` -- and the observed destinations are none of those.

**THE RESOLUTION LAW IS VERIFIED AGAINST THE LIVE BASE -- Q-17's base for this song is `$5BCC`, exactly.**
`probe_jump_law.py` takes the seven recorded backjumps with their raw operand bytes and the base measured live, and
computes `(0x5BCC + operandLE16) & 0xFFFF`:

| track | loopAddress | jump | operand | base + operand |
|---|---|---|---|---|
| 0 | `$1C4A` | `$1CD0` | `$C07E` | `$1C4A` MATCH |
| 1 | `$1D06` | `$1D87` | `$C13A` | `$1D06` MATCH |
| 2 | `$1DC9` | `$1E3E` | `$C1FD` | `$1DC9` MATCH |
| 3 | `$1E86` | `$1EF9` | `$C2BA` | `$1E86` MATCH |
| 4 | `$1F19` | `$1FF6` | `$C34D` | `$1F19` MATCH |
| 5 | `$2014` | `$20BB` | `$C448` | `$2014` MATCH |
| 6 | `$20CB` | `$20E4` | `$C4FF` | `$20CB` MATCH |

Seven of seven. The earlier derivation could only say "within 11 bytes"; the live base makes it exact, and it means
the decoder's arithmetic is not what is wrong.

**THE DRIVER'S OWN LOOP POINTS ARE OURS -- 8 OF 8, MEASURED, AND THIS CORRECTS THE PARAGRAPHS ABOVE.** A sampled
pointer is not a jump TARGET: between events the driver runs forward through every untimed command, so the value it
waits on is the target plus a short command run. Comparing the frame-3789 steps that way
(`probe_loop_targets.py`) gives:

| slot | observed | our loopAddress | ours + command run |
|---|---|---|---|
| 0 | `$1C58` | `$1C4A` | +14 MATCH |
| 1 | `$1D14` | `$1D06` | +14 MATCH |
| 2 | `$1DCE` | `$1DC9` | +5 MATCH |
| 3 | `$1E8B` | `$1E86` | +5 MATCH |
| 4 | `$1F1C` | `$1F19` | +3 MATCH |
| 5 | `$2017` | `$2014` | +3 MATCH |
| 6 | `$20CC` | `$20CB` | +1 MATCH |
| 7 | `$20F9` | `$20F2` | +7 MATCH (track 7 has no backjump; it advances to its end) |

**8 of 8.** So the per-track loop points our decoder records ARE the ones the driver loops to, and the law and base
above are what produce them. The two earlier paragraphs' reading -- that the cartridge "restarts into a compact body
our decoder does not loop to" -- is therefore WITHDRAWN as an account of the LOOP POINTS: what was compared there
were wait positions against targets.

**WHAT REMAINS, AND IT IS A SECOND MECHANISM RATHER THAN A WRONG LOOP POINT.** At frame 4097 (all eight) and frame
5163 (seven) the observed positions are 31-714 bytes BEFORE our loop targets -- values no forward command run can
produce -- and `probe_restart_site.py` finds **no byte pair in the whole song** encoding any of the eight frame-4097
destinations as `base + operand` (0 of 8; frame 5163 likewise 0 of 7). So those two events are not operand-encoded
jumps at all: something re-points the tracks backwards without an operand in the song data, which is what a
STATE-BASED re-point looks like (a section change or restart the driver performs from its own RAM state). After
frame 4097 the eight pointers sit in the compact `$1C2B..$1E6E` and loop there at 5163, which is consistent with
them having been moved into a shared section. Naming WHICH state the driver re-points from is the next measurement,
and it needs either a wider probe over the driver's opcode set or a watch the MCP does not provide (four commands,
no trace or breakpoints).









**WHAT THE DECODER ACTUALLY EMITS, recorded while the wrong claim was being chased** (and still worth having): our
track 6 is 121 one-byte note opcodes ($8C/$8F) at consecutive ARAM addresses $2002-$202B, every one at key 69,
alternating programs 38 and 39 -- a drum pattern, `Ff5Note::cls` = `note` on all 121, key-off-suppressed 0, so no
tie is being emitted as a note. Track 5's classes are note=121 too, with holds of 24 and 48 ticks.



**THE RE-POINT IS COMPUTED, NOT STORED -- AND THE FIRST ATTEMPT AT THAT WAS A FALSE NEGATIVE.** The first search
(`probe_repoint_state.py`) read all 64 KB of ARAM and reported "no re-point address appears anywhere in ARAM" from
84 attempts in a 42 s window. That window is the tell: 84 attempts at 3 s each is impossible, so almost every dump
had FAILED, and the conclusion was an inconclusive result dressed as a negative. `probe_repoint_state2.py` then
measured what the MCP endpoint actually serves:

| requested read | bytes returned |
|---|---|
| 16, 64, 256 | exact |
| **1024, 4096** | **256 -- the endpoint CAPS a read at 256 bytes** |

With 16-byte reads the eight frame-4097 addresses (`$1C2B $1C81 $1CCF $1D19 $1DBF $1DEF $1E01 $1E58`) were
searched for -- singly and as one consecutive block -- in the driver's low RAM (`$0000-$0200`), the
`$1A00-$1B80` pitch/ADSR/directory tables, and the song data area (`$1B80-$2600`), over 12 dumps that all
completed: **0 hits**. So within those regions the driver does not read those addresses; it computes them.

**AND THE POINTER TABLE LOOKS VOICE-INDEXED, NOT TRACK-INDEXED.** In that same run, at frame 462, the eight slots
held `$1C3A $1C67 $1C8F $1CB0 $1CD3 $1CF7 $1F9F $1F9F` -- six distinct positions inside the compact region with
the **last two slots sharing `$1F9F`**. Section 9.4's measurement had eight distinct positions spread one per
region. Both observations fit a table indexed by VOICE with tracks assigned to voices dynamically, where an idle or
doubled voice shares a value; neither fits "slot *t* always holds track *t*". That does not disturb the note data --
per-track notes, programs and loop points all match the cartridge, and SRCN == program still anchors the samples --
but it means a SLOT NUMBER IS NOT A TRACK NUMBER, which the next round should know before comparing them.

### 9.5 Two emitted opcodes had the WRONG OPERAND WIDTH, and the desync was visible in the file

Found by the FF6 round's audit (`scratch/ff6/audit_converter_opcodes.py`, which compares every `pushRaw` operand
count against the decoder's own table in `akao_seq.cpp`), reproduced here, and it is the "jumbled sequences" class
exactly: the decoder consumes operands by that table, so a command emitted one byte too wide makes the operand
after its last real one the NEXT OPCODE, and the track desyncs from that byte onward while still encoding and
still playing.

| site | was | table and docs say | now |
|---|---|---|---|
| `akao_snes_v3_convert.cpp` `$D6` -> `0xA4` PitchSlide | 3 operands `{length, a, b}` | 2: `(length, signed semitones)` (docs/02 section 4) | `{length, b}` |
| `akao_snes_v3_convert.cpp` `$DB` -> `0xBC` PanLfo | 3 operands `{a, 0, 0}` | 2: `(rate, shape)` (docs/02 section 4) | `{a, 0}` |

**THE SEMITONE IS FF5's SECOND OPERAND, and docs/44 section 4.1 is the witness**: its own example is `$D6 06 0C`
with "parameter 1 = `$06`, parameter 2 = `$0C` = 12", the +12-semitone Silent Beyond glide. Emitting `a` in that
slot -- which is what the old 3-byte form effectively did, since the decoder read the first two -- would have
glided by FF5's delay byte even after the width was corrected.

**BEFORE AND AFTER, on 218 "The Silent Beyond" (ROM index 51), exported through the ROM route:**

* BEFORE the fix, `psfinfo --voice-trace` on the exported PSF **refuses the file**:
  `error: UnknownOpcode: track 5: opcode 0xFF has no established meaning (VGMTrans maps it to EVENT_UNIMPLEMENTED)`
  -- the stream the converter wrote could not be walked at all.
* AFTER the fix the same export parses: 154 note-on(s) in the first 40 s, 71.6 BPM at 17.45 ms/tick.
* The audit reports **0 problems** for the file (and 0 for the FF6 converter too), `ctest` is **67 of 67** with
  zero warnings, and both `$D6`/`$DB` sites carry the table's width.

**WHAT LET THIS THROUGH, recorded because it will happen again**: the whole suite was green with these two rows
wrong, and so was playback. Nothing in this tree checked an emitted command's WIDTH against the table the decoder
reads. The audit script does, and the durable fix is an output-level check -- convert a corpus, re-walk the emitted
bytes with the table, and require a clean parse -- which is not written yet. docs/11 section 11.16 counts
`PitchSlide` at 164 events across 12 songs, so this was not a corner of the corpus.

**AND THE MISSING CHECK NOW EXISTS: `tests/ff5_opcode_widths.cpp`.** It converts the whole corpus and requires
every emitted command's operand count to equal `akao::opcodeInfo(opcode).operands` -- the same table the decoder
walks by -- at the OUTPUT level, so a wrong width is caught however it was produced. It runs both option sets (the
mapped path and the replace-soundbank path the user's FF5 import takes), skips the FF6-derived files that live in
`FF5SNES/` the way `ff5_bank` does, and exits 3 (CTest SKIP) on a tree without fixtures.

| | count |
|---|---|
| snapshots x option sets | 67 x 2 = 134 conversions |
| events walked | 132,396 |
| commands checked | 46,890 |
| width mismatches | **0** |
| opcodes missing from the table | **0** |

**AND IT IS PROVEN TO CATCH THE DEFECT, which is the part that makes it worth keeping**: restoring the two
3-operand forms makes it report **1,474 width mismatches** and name them --
`116 Harvest.spc track 0: 0xA4 PitchSlide emitted with 3 operand(s), the table says 2` -- and reverting the
temporary edit returns it to 0. A check that passes before and after the fix would have been worthless here, so
that was measured rather than assumed. The suite is 68 tests, all green, the FF6 converter's own analogue
(`ff6_opcode_widths`) having landed in the same round.

**AND THE FIX IS NOT A CORNER OF THE CORPUS** (`scratch/ff5/ab/probe_width_scope.cpp`, which decodes every snapshot
and counts the FF5 commands the two bad rows came from):

| | count |
|---|---|
| songs decoded | 67 |
| with a `$D6` pitch slide | 15 |
| with a `$DB` pan LFO | 3 |
| with either | **16 (24 %)** |
| commands | 729 pitch slide(s), 8 pan LFO(s) |

Every one of those 16 songs emitted at least one command one operand too wide before ce73e66, and its stream
desynced from that byte onward -- which is what the user's "sequences jumbled and all over the place" was on a
quarter of the corpus.



### 9.6 The standing "wrong octaves" report, measured on three songs

An octave error is 1200 cents, and the fit here cannot hide one: it searches a transposition over +/-1300 cents and
reports the value that explains the most emitted pitches, so a sample keyed an octave out would come back at +/-1200,
not at a few cents. Three songs measured, each by SRCN == program anchoring rather than by a "best voice" search:

| song | pairing | explained | transposition | residual spread |
|---|---|---|---|---|
| 107 The Battle | 5 multi-key tracks, 8 total | 8/8 tracks | -2.1 to +4.9 c | a few cents |
| 104 Hurry! Hurry! | anchored pairs, partial coverage | 5/5 .. 8/12 | -25 to +10 c | 0.1-0.3 c |
| **216 The Decisive Battle** | **track 1 (programs 32/33/3, keys 60-71) against voice 0 (SRCN 32/33/3)** | **29/31** | **+14.1 c** | **4.4 c** |
| 216, single-key tracks | 12 anchored pairs | 1/1 each | -0.1, -1.8, -4.0, -4.1, -8.1, -10.0, -12.0, -12.1, -14.0, -31.1, -33.3 c | 0.0 c |

The third song is the strongest of the three because its melody track has a twelve-key span AND the cartridge voice
it must be is identified by all three of the samples that track uses, so 29 of its 31 distinct emitted pitches
finding a cartridge rate within 10 cents at ONE transposition is not a coincidence of a search. **That
transposition is +14.1 cents, not +/-1200: there is no octave error on the widest-range material measured**, and the
same holds for The Battle (-2.1 to +4.9) and for every anchored pair on Hurry! Hurry!.

WHAT IS LEFT IS A SMALL DETUNE, and it is recorded rather than rounded to zero: the anchored rows scatter from -0.1
to -33 cents with both signs present (the melody track is +14, most single-key rows are negative), so it is not one
global offset either. Wrong octaves would now have to come from material none of these measurements covers -- a
sample whose note sets never overlap between the two captures, or a track none of the three songs exercises.

**THE PROGRAM-3 LEAD IS RETRACTED -- AND BOTH REASONS ARE MEASUREMENTS, NOT DOUBTS.** The per-program split below
is still worth having, because part of it is a real agreement:

| track | program | distinct pitches | median cents | spread | within 10 c |
|---|---|---|---|---|---|
| 1 | 32 (ROM sample) | 11 | **-0.4** | 0.7 | **11/11** |
| 1 | 33 | 11 | +1.6 | 74.0 | 6/11 |
| 1 | 3 | 9 | +398.1 | 309.2 | 1/9 |
| 2, 3 | 32 | 1 each | -1.4, -0.4 | 0.0 | 1/1 each |
| 4, 6, 8 | 34 | 1 each | +1.0, -199.1, +0.8 | 0.0 | 1/1, 0/1, 1/1 |
| 5 | 35 | 1 | +0.0 | 0.0 | 1/1 |
| 7 | 36 | 1 | +3.8 | 0.0 | 1/1 |

Program 32's 11 of 11 at -0.4 cents is a real agreement and the split itself is a better instrument than the
per-track fit (which had been matching a pitch against a rate belonging to a DIFFERENT sample of the same voice).
The program-3 row, however, does not mean what an earlier note in this section said it meant:

1. **THE SLOT -> SAMPLE MAPPING IS CORRECT.** `kFf5SlotMap[49][3] = 3` (`ff5_slot_map_generated.h`), i.e. slot 3
   resolves to `kFf5LibrarySamples[3]` = romAddress 270006, **54 BRR bytes (96 PCM frames), loopOffset 18 bytes =
   frame 32, hasLoop 1** -- the resident wavetable, and it matches this song's directory id 3 (start `$486C`,
   loop `$4887`, i.e. 27 bytes = the library's 18 plus the 9-byte delimiter). The builder's own comment already
   records that row: `slot 3 : library 18  directory 27`. So there is nothing wrong to fix here, and the claim that
   our bank plays a different sample was wrong.
2. **THE "80 BYTES" IS NOT A WHOLE-SAMPLE LOOP, IT IS THE SECOND COPY'S START.** 96 source frames with the loop at
   frame 32 give a 64-frame body; `chooseLoopRepeats` duplicates that body, and after the x441/320 resample
   `outLoop = round(96 x 1.378) = 132`, `loopBlock = (132+14)/28 = 5`, so the PSX loop sits 5 blocks = 80 bytes in
   -- by design, with `loopErrorCents` computed for exactly the period change it implies.
3. **A PITCH REGISTER IS NOT A PITCH, FOR A LOOPED WAVETABLE.** Audible pitch is register x rate / loop period, and
   our exporter quantises the period to whole PSX blocks on purpose, so comparing registers measures the period
   difference as if it were mistuning. Worse, the cartridge side was pooled per SRCN over 30 s of a voice that
   plays SEVERAL tracks -- the dynamic voice -> track assignment section 9.7 records -- so voice 0's SRCN-3 rates
   span 22 semitones while our track 1 uses program 3 across 11. Neither side of that comparison is like-for-like.

So there is NO established tuning defect at program 3, the round-7 note must not be acted on, and the measurement
that would settle pitch for a looped wavetable is a time-aligned one: identify the track each voice is playing at
each instant, then compare AUDIBLE pitch (register divided by the loop period, in the same units) -- not registers.

One dead end also kept: comparing the cartridge's `$1A00` scale table for slots 0-3 and 5-7 (it reads `$A0E0`
throughout, scale 0.87744, -2.264 semitones -- the value section 9.2 records) against our exported `unity`/`fine` is
APPLES TO ORANGES. Ours is an FF7-side table origin produced by `basePitchTableFor`, not the FF5 slot's scale, and
a first pass at that comparison produced a spurious "140 cents" that was not a defect at all.





### 9.7 Ops notes for the next round

* The MCP port takes many requests per connection; 9831 paced iterations of two calls each (2 ms sleep) ran clean
  for 25 s with 0 errors. A second instance cannot start while the first holds the port, and the fork outlives a
  capture -- stop the instance YOU launched, by pid, before relaunching (the launcher refuses rather than killing).
* A `--spc` PSF export is not an FF5 measurement. Use `--rom ... --snes-song <n> --replace-bank --export-psf`.
  Song index 6 is "The Battle" and index 3 is "Hurry! Hurry!" (`kFf5RomSongs`, 0-based); `dist\8Cetra\8Cetra.exe`
  is the packaged binary and exports the same bank as the build tree, which is how the shipped loop fix was
  verified without relinking.
* The cartridge-side counters are `capture_envx.py <seconds> [out.json]` (ENVX attacks per voice -- the one to
  use, plus `$BC`/`$x4C` edge counts for comparison) and `capture_requests.py` (the bitmaps alone, which
  UNDERCOUNT retriggers by ~3.5x on percussive voices and should not be quoted as note counts). The frame counter
  wraps at 4096; both scripts unwrap it. Read them with `probe_tempo_fit.py` and `probe_pair_intervals.py`. The
  decoder's own notes, with address, class and program, come from `probe_track_events.cpp`.
* `ninja -C build-ui` refuses `ui/akseq_qt.exe` with LNK1104 whenever any instance of the app is running -- it
  does not have to be yours, and `tools/package_dist.ps1 -BuildDir build-ui` refuses for the same reason. Retry;
  do not kill.
* DO NOT COMPARE PITCH REGISTERS BETWEEN PLAYERS FOR A LOOPED SAMPLE. Audible pitch is register x rate / loop
  period, and this exporter quantises the loop period to whole PSX blocks on purpose (`chooseLoopRepeats`,
  `loopBlock` rounding, `loopErrorCents`), so a register-vs-register difference also contains the period
  difference. And a cartridge rate set pooled per SRCN over tens of seconds mixes SEVERAL TRACKS, because the
  voice -> track assignment is dynamic (that is why voice 0 held SRCN 3 over 22 semitones while our track 1 uses
  program 3 over 11). Both mistakes together produced the retracted "program 3 is 400 cents flat" reading, so a
  pitch comparison needs the voice's track identified at each instant and the AUDIBLE pitch on both sides.
* THE MCP ENDPOINT CAPS A READ AT 256 BYTES: 16/64/256 come back exact, 1024 and 4096 come back as 256. A chunked
  reader that asks for more and treats the short answer as failure will report a confident negative from dumps that
  never happened -- which is exactly what the first re-point search did.

### 9.8 The standing FF4 dbass report, measured in the file a player reads

"FF4's dbass no longer looping properly" is verified at every layer this tree controls, without the GUI (which
another instance held open all round):

* the BANK (`probe_ff4_loops.cpp`): id 9 is looped, ROM loop point 2400 of 2688 source samples, 21 repeats,
  12040 SPU samples, loop length error -1.9 cents corrected by +2;
* the SPLICED FILE (`probe_ff4_export.cpp`: build the real flag-4 bank, `replaceBankInImage` it into
  `FF7PSF/101 The Prelude.minipsf`, read the records back out):

```
  sampleId artIndex   spuStart   spuLoop    loopOff  looped    flags at loop / last
  9        9          $0000B770 $0000BFB0  2112      yes      $04 / $03   <-- DBASS
```

`$04` is LOOP-START at the block the record's `spuLoop` names, `$03` is END|REPEAT on the sample's last block:
the two flags that make a PSX voice repeat rather than stop. 2112 bytes is the same figure the bank-level probe
measured, and every FF4 one-shot in the same image reads loopOff 0 with `$00 / $01`, so nothing was turned into a
loop. The audible result was not heard by an agent; if the report stands, the remaining candidates are the seam
(the generator reports 3 of 28 looped rows that will click) and pitch, not the loop's existence or position.

### 9.9 A NEW DEFECT CLASS, FOUND BY THE LITERAL READING OF "no note pins at $3FFF"

The objective's own wording turned out to be checkable, and it fails. The driver's pitch law is written out in
`basePitchTableFor` (`akao_bank.cpp`):

    PITCH(K) = table[K % 12] * 2^(floor(K/12) - 6),   table[c] = 4096 * 2^((72 + c - unity + fine/100) / 12)

and the PSX SPU clips a step above `0x3FFF` to `0x4000` (`spu_pitch.h`). `scratch/ff5/ab/probe_pitch_pins.cpp`
walks every converted song's notes, computes that step for the articulation its program maps to, and counts:

| | count |
|---|---|
| notes whose step exceeds `0x3FFF` | **1,447** |
| songs with at least one such note | **28 of 67 (42 %)** |
| articulations needing a whole-table downshift | 0 |
| most-pinned song | 120 "The Dragon Spreads it's Wings" -- **206 notes** |

> **SUPERSEDED BY §11.13 — READ THAT BEFORE ACTING ON THE TABLE ABOVE.** The cause was the decoder's ASSUMED
> octave origin, not the pitch path: the fixtures carry their own value at `dp $3D + 2t`, and reading it takes
> the corpus from **1,447 notes in 28 songs to 70 notes in 3 songs**, with Victory's top key from 103 to 86 and
> each of the remaining 70 attributed to the command that put it there (two of the three songs genuinely drive
> the register past `$3FFF`). The numbers above are the PRE-FIX measurement, kept as the record of what the
> defect looked like rather than as the current state.

**AND THE CARTRIDGE DOES NOT GO THERE.** `capture_voices.py` on that same song (25 s, 9,779 reads) plus
`probe_ceiling_rates.py` gives its highest pitch register as **`$326C` = 3.151 x 4096**, with **nothing at or above
`$3F00`** -- the driver kept every note inside the 14-bit range while our export puts 206 of them above the
ceiling. So our pins are NOT the hardware's own behaviour being reproduced: those notes play at the clipped 4x
rate in our export and at their intended pitch (<= 3.15x) on the cartridge, which is audibly the difference
between "the right note" and "a note an octave or more low". That is the shape of the standing report, "SOME notes
playing wrong octaves", for the first time with a measurement behind it.

CAVEATS, stated so the next round does not over-claim: the capture is a 25-second window of a song that is longer,
so "never reached the ceiling" is bounded to that window; and the census's pinned notes are not yet aligned
note-for-note with the cartridge's rates. The next measurement is therefore the key one: take the pinned song's
cartridge rates, convert them to the keys they imply through the same articulation, and compare that distribution
with the keys our decoder produces for those notes -- a systematic offset of a whole number of octaves names the
cause (keys decoded too high, or a unity too low for those samples).

**THAT MEASUREMENT HAS NOW BEEN TAKEN, AND IT POINTS AT THE ARTICULATIONS RATHER THAN AT THE KEYS.**
`probe_implied_keys.py`: through our own articulation (unity U, fine F) a cartridge rate R implies the key
`K = U - F/100 + 12*log2(R/4096)`; compare that with the keys we decode for the same program:

| program | unity/fine | our keys | implied keys | median |
|---|---|---|---|---|
| 32 | 70, +84 | 77..86 | 58.8..74.1 | **+8.0** |
| 33 | 65, +75 | 72..**105** | 36.0..70.1 | **+11.9** |
| 34 | 70, +76 | 74..74 | 42.2..74.0 | **+10.0** |
| 35 | 69, +1 | 63..88 | 51.0..76.0 | **+0.04 (agrees)** |
| 36 | 70, +99 | 81..81 | 58.8..70.8 | **+16.2** |
| 37 | 73, -98 | 69..69 | 69.0..74.0 | -2.5 |
| 38 | 70, +99 | 69..69 | 48.7..69.0 | **+15.3** |

Program 33's own registers in our export reach **`$3FFF` -- the pin** -- while the cartridge's rates for SRCN 33 top
out at `$1672`; and the one program that agrees (35, unity 69) is the one whose unity came out at 69 rather than
70-73. A positive median here means we play HIGHER than the cartridge for the same note, which is the sign a unity
that is too LOW produces.

NOT YET A CAUSE, for a reason worth keeping: those implied-key sets are pooled per SRCN across a whole voice, and
9.7 records that a voice plays SEVERAL tracks, so the sets mix key ranges from different parts of the song -- which
is exactly the confound that retracted the program-3 claim. What the table does establish is the SHAPE: most
programs of this song sit 8-16 semitones out while one is exact, which is not one global key error and not one
global tuning error either. Isolating it needs the same per-program comparison restricted to one voice playing one
track at a time.


TWO THINGS THIS ALSO SETTLES. First, the pitch comparisons that established the tuning were in the LINEAR region:
the three measured songs have max steps `$1FF1` (104), `$1F93` (107) and `$11FA` (216), all far below the ceiling,
so those fits were not contaminated by clipping. Second, a key above 127 is legitimate here and not an artifact:
FF7's note keys run to `191` (`kFf5Ff7KeyMax`), and the converter counts a clamp to it -- a first pass that
filtered keys at 127 wrongly discarded 81 real notes.

### 9.10 A UNIT DEFECT IN MY OWN FITTING PROBES, FOUND BEFORE IT COULD BE USED

Before the clean-run numbers from this round are read, the instrument that produced them has to be corrected, and
this is a defect in the probes rather than in the product.

Every pitch fit in `scratch/ff5/ab` (pair_tracks.py, probe_pitch_pairs.py, probe_pitch_per_program.py,
probe_clean_runs.py) is written as:

    for t10 in range(-13000, 13001, 10):    # the comment says "10-cent grid, +-13 semitones"
        t = t10 / 100.0
        want = p * (2.0 ** (t / 12.0))      # <-- t is treated as SEMITONES here

`t` therefore runs over [-130, +130] in steps of 0.1, and the shift actually applied to a pitch is `2^(t/12)`,
i.e. `t` SEMITONES -- while the code and every printed table label the number "c" (cents). So each reported
transposition is 100x the shift it names: a printed "-24.0 c" is a shift of -24 semitones (two octaves), and the
search covers +-130 semitones rather than the +-13 the comment claims. The matching criterion itself is sound
(`cents = 1200*log2(near/want)` against a 10-cent tolerance), so the FITS found real alignments; only the reported
quantity is mislabelled and the range is 10x wider than documented.

WHAT THIS INVALIDATES, and what it does not:

* INVALID until re-derived: every transposition printed by those four probes, including this document's earlier
  "within a few cents" tables. The Battle's hand-checked figures are NOT affected -- "track 1 key 62 gives `$0A95`
  against the cartridge's `$0A97`, 1.3 cents" is arithmetic on two register values, not a fit -- but any claim that
  rests on a fit's printed transposition must be re-derived.
* NOT AFFECTED: the implied-key medians in 9.9 (computed as plain key differences, in semitones), the pin census
  and the cartridge-side ceiling figure (plain arithmetic), and every loop, jump, opcode-width and timing finding
  in this document (none of them use a fit).

THE CLEAN-RUN INSTRUMENT BUILT THIS ROUND IS OTHERWISE SOUND, and it is what makes the correction urgent rather
than academic: `capture_series.py` stores the raw time series (50,203 voice samples over 73.6 s of music) and
`probe_clean_runs.py` splits it into 350 runs where ONE voice holds ONE SRCN, then fits each run against one of our
tracks. Those runs explain 13/14, 7/7, 6/6 and 5/6 of the track's distinct pitches at spreads of 0.1 to 0.8 cents
-- a match far too tight to be coincidence -- and the shifts they name are 12, 19, 24 and 24 in the probe's own
mislabelled units, i.e. whole semitones, which is the octave-class disagreement 9.9 found by a different route.

So the next step is one line and a re-run, before any of it is acted on: make the exponent `t / 1200` (t in cents)
or print the value as semitones, then re-derive the affected tables. `probe_unmatched_note.py` was run with a
transposition 100x too small for exactly this reason and its "11 of 14 unmatched" output is an artifact, not a
finding.

---

## 10. Round record — 2026-10-13/14 (loops measured and fixed; the whole game library; what is still open)

Probes for everything below live in `scratch/ff5/ab/` (gitignored) and every number names the probe that
produced it. Nothing in this section is inherited: each claim was re-measured this round.

### 10.1 THE LOOP-LENGTH PITCH CORRECTION HAD THE WRONG SIGN (FIXED)

A looped tone's pitch is `register / loop duration`, so a body that came out LONGER than the cartridge's plays
FLAT by exactly `loopErrorCents = 1200*log2(ideal/actual)`. That quantity is the sounding error, so the
correction that cancels it is its NEGATIVE -- which is what FF4's builder has always applied
(`row.loopPitchCorrectionCents = -round(row.loopLengthErrorCents)`, with the derivation in its own comment).
FF5's builder ADDED it, doubling the detune instead of removing it.

MEASURED, whole 40-row library (`scratch/ff5/ab/probe_loop_seam.cpp`, which computes the geometric error
independently of the builder and reads the built bank): the residual `geometric + applied` was exactly 2x the
geometric error on all 28 looped rows -- worst -11.8 cents (library row 0), -8.3 (28), -7.8 (19), -7.4 (4).
After the sign fix the residual is 0 to 2 cents on every row.

### 10.2 THE IDEAL LOOP LENGTH IS THE LOOP THAT WAS ENCODED, NOT THE EXTENSION'S INTENT (FIXED)

`loopErrorCents` was computed as `1200*log2(ideal/actual)` with `ideal = round(repeats * loopSource * ratio)`
-- the length the extension was BUILT to produce. The loop that is actually encoded can hold one or two fewer
whole periods, because the seam search below moves the start by whole blocks. The sounding pitch of a looped
tone is the harmonic series of `L / k`, where `L` is the encoded loop length and `k` the whole number of source
periods it contains, so the ideal must be recomputed as `round(actual / q) * q` with `q` ONE SOURCE PERIOD
scaled by the resample ratio (`loopCentsForBlock`, now shared with FF6).

MEASURED before the fix, with only the seam search in place: the resident wavetables came out -63.2 / -29.7 /
-29.8 cents wrong and rows 19 and 39 +33.5 / +36.9, because a -49-cent correction had been computed for 54
periods on a loop that held 52. After: the independent AUDIBLE residual (`sounding + register correction`,
with the intrinsic period measured off the bank's own PCM by autocorrelation SSD, sub-sample refined) is mean
+0.2 / worst +2.2 cents over 23 measurable looped rows.

### 10.3 THE LOOP SEAM: A CLICK IS OUR TRANSCODE, NOT THE MATERIAL -- AND WHAT IT COSTS TO REMOVE IT

**[M] The seam census, with the cartridge as the control.** A loop is played `[loopStart..N)` and wrapped, so
the waveform must be at the same point of its cycle at both ends; the measured quantity is the wrap step
against the waveform's own median step. Over the whole library, 28 looped rows:

| | our bank | the cartridge's own BRR, same metric |
|---|---|---|
| rows with wrap >= 4x the median step, before any fix | 10 of 28 | 2 of 25 |
| after the seam search, tier 1 (25-cent budget) | 5 of 28 | (unchanged) |
| after tier 2 (60 cents, click-removal only) | **3 of 28** | (unchanged) |

The two rows with a discontinuous CARTRIDGE source are not fixable by us and must not be counted against the
bank: row 0 wraps at 14.5x in the ROM (ours 2.5x), row 1 at 135.9x (ours 17.3x), row 2 at 320.8x (ours
75.8x) -- the resident wavetables, whose sawtooth reset IS the discontinuity. Our export reproduces all three
at a SMALLER step than the source. The one row left genuinely clicking is **row 21** (5.3x against a source of
2.2x, so 2.4x worse than the cartridge), and it is now named in the bank report rather than hidden.

**[M] The mechanism, and the block grid.** `loopBlock = (outLoop + 14) / 28` snapped the loop start to the
nearest 28-sample PSX block, up to +-14 output samples from the source's own loop phase, and the loop END is
the stream's last block -- so that offset IS the wrap step. `chooseLoopStartBlock` searches +-6 blocks for the
candidate with the smallest wrap step. FF6 measured the same defect and the same fix on its own builder
(21 clicking articulations -> 2).

**[M] The budget, and why it is two tiers.** Moving the start by whole blocks moves the encoded loop LENGTH,
which is the looped tone's period, so the correction `fineTuneCents` carries moves with it -- and that
correction goes to the PITCH REGISTER, which retunes the whole voice, attack included. So the shared helper
refuses any candidate whose correction is more than a quarter tone (`kLoopStartMaxCentsShift = 25`) away from
the old nearest-block snap, and tier 2 admits a candidate up to 60 cents away ONLY when the old splice was a
click (>= 4x the median step) and the candidate brings it under 2x. Per row, with the correction each choice
applies (`probe_loop_seam`, whole library):

| row | cartridge source | before (nearest block) | tier 1 | tier 2 | correction after tier 2 |
|---|---|---|---|---|---|
| 0 | 14.5x | 21.6x | 6.1x | 2.5x | +16 c |
| 1 | 135.9x | 44.8x | 28.1x | 17.3x | -3 c |
| 2 | 320.8x | 111.5x | 102.4x | 75.8x | -3 c |
| 8 | 1.1x | 3.8x | 2.8x | 2.8x | +22 c |
| 15 | 1.5x | 8.2x | 0.4x | 0.4x | -13 c |
| 18 | 5.4x | 4.2x | 2.7x | 0.5x | **-57 c** (tier 2) |
| 19 | 1.4x | 3.8x | 0.5x | 0.5x | -8 c |
| 21 | 2.2x | 5.3x | 5.3x | 5.3x | +1 c -- REJECTED, still clicks |
| 22 | 0.4x | 12.6x | 0.9x | 0.9x | +5 c |
| 26 | 0.1x | 9.3x | 9.0x | 0.1x | **-46 c** (tier 2) |
| 30 | 1.1x | 9.0x | 0.6x | 0.6x | -22 c |
| 39 | 1.9x | 3.0x | 3.0x | 3.0x | +1 c |

So two of the five worst seams are bought at 46 and 57 cents, and nothing else moves: the click-removal
condition cannot fire on a row that was already clean. The `before` column's corrections are deliberately not
tabulated -- they came from the superseded formula (wrong sign AND the pre-period ideal) and are not the same
quantity.

**[D] The literal two-tier rule is inert, and the implementation says so.** "Tier 2 fires when NO tier-1
candidate exists" can never happen: the nearest block is always admissible at a shift of 0. The code therefore
reaches tier 2 when tier 1's best is STILL a click, which is the condition the decision was made on (row 26);
the literal reading is named in the comment as the line to change back.

### 10.4 THE WHOLE GAME LIBRARY, PER SONG (THE USER'S "import the ENTIRE GAME's library")

`buildFf5BankForImport` used `wanted` -- the rows the opened song's directory loads -- as a FILTER, so an FF5
import carried **9-15 articulations / 34,128-78,864 bytes** against a 40-row library. It is now an ORDER: the
song's own rows first (ascending), then the rest of the library (ascending), so
`MainWindow::ff5BankWithNames`' positional join and the mapping modal's row names are unchanged. Every gate
that excludes a row COUNTS it and the bank's report line names all six (no data, past the ROM end, not whole
BRR blocks, under 32 PCM frames, no resample, no encoded blocks); on the real ROM all six are 0.

**[M] Measured, all 67 ROM songs** (`scratch/ff5/ab/probe_library_scope.exe`, and the Lead's
`tests/snes_library_scope.cpp` independently):

| | |
|---|---|
| whole-cartridge bank | 40 articulations, 236,336 bytes |
| songs identical to it | 61 |
| songs with per-slot tuning copies appended | 6 (indices 1, 4 twice, 14, 27, 62, 66) -> 41/42 articulations |
| songs SHORT of the library | **0** |
| songs with different sample bytes | **0** |

The six are the per-slot tuning copies section 9.2 requires (two slots holding one sample at different
tunings); a copy shares its `spuStart`, so the byte total is identical by construction -- verified for all 67.

**[M] The default unity for a row no slot of this song holds is 69, not 72.** 69 is what the tuning table's
own law gives a word of `$FFFF` (scale 1.0 -> 0 semitones), and the driver writes exactly that word for a slot
it does not tune; the old default of 72 was three semitones sharp (section 9.2 says so). It was unreachable
while `wanted` was a filter -- no loaded slot of any of the 68 snapshots holds the sentinel -- and became
reachable with the whole library, because those rows have no word at all.

**[M] The PROGRAM MAP is unchanged by the whole-library change, and that is what the ARAM pane's song-cost
meter reads** (`scratch/ff5/ab/probe_program_map.cpp`, all 67 songs, ROM route): **67 of 67 songs have a
non-empty map, 0 have none, and the map holds 10-15 entries of 128** -- the song's own loaded slots, exactly
as before. Every `$EA` operand the decoder's walk reaches RESOLVES except in two songs, and both exceptions are
already-documented decoder artifacts rather than map gaps:

* song 16 "Walking the Snowy Mountains": operand **42**, one past the last song slot (32..41), "out of range"
  -- the genuine `$EA`-shaped byte at `$1CA3` that the bank header records;
* song 26 "Musica Machina": operand **6**, a resident slot that IS loaded, whose `kFf5SlotMap` row is missing
  for that song -- the residents are byte-identical in every song, so this is a gap in the recorded slot map,
  not in the bank.

### 10.7 THE MAPPING MODAL, MEASURED AGAINST THE USER'S TWO COMPLAINTS

**[M] The OUTPUT suggestions DO come from the currently opened output driver, and the photograph is the
evidence.** `--rom "FF5SNES/Final Fantasy V (Japan).sfc" --snes-song 0 --shot-dialog map` on the shipped
`build-ui\ui\akseq-qt.exe` shows ten rows (`#32 oboe` .. `#41 crash`) with the TRANSPOSE column and an OUTPUT
dropdown per row, each carrying a real match from the loaded output project's instrument model --
`31: oboe2 (GM 68) - closest match`, `49: trumpet (GM 56)`, `42: strings (GM 48)`, `78: Ebass (GM 33)`,
`37: Chh (GM 118)`, `38: Ohh (GM 119)`, `64: kick (GM 116)`, `36: Rsnare (GM 118)`, `47: harp (GM 46)`,
`65: crash (GM 119)`. The model is `instrumentModel_`, which `refreshFromModel()` builds from the opened output
image (`flattened_`) and its target-driver manifest, and the FF4 path states the target set as "always the FF7
catalogue here" because that is what this application converts INTO. So a suggestion that did not follow the
opened output would have to come from somewhere else, and nothing in this path does. **No defect was found
here, and no edit was made**: a change whose check passes before and after is not a fix.

**[?] The modal's INPUT column auditions the FF5 bank, whose articulations already carry `ff5Tuning` per
unique sample (section 9.2), so the origin game's tuning IS what the input column plays.** What is NOT applied
anywhere is a per-SLOT tuning for a song whose two slots hold one sample at different tunings -- that is what
section 9.2's tuning copies in the bank are for, and they are in the whole-library bank as measured in 10.4.

**[V] ONE DOCUMENTED FIELD IS DEAD, AND ITS CLAIM IS WRONG.** `Ff5MappingSource::transposeSemitones` is
documented in `core/include/akseq/codec/snes/akao_snes_v5_bank.h` as "the SOURCE side of ... `transpose` ...
comes from the tuning table, which is what `transpose` wants", and it is filled by `buildFf5MappingSource` --
but NOTHING in `ui/` reads it (the modal's transpose column is seeded only from the caller's
`preferredTranspose`, which for FF5 is empty, so every row starts at 0). That is the right behaviour, because
the FF5 bank already applies the tuning to the articulation: seeding the transpose with it as well would
DOUBLE the detune. So the field should either be consumed with the duplication undone, or deleted and the
header corrected -- and neither edit is in this round. Recorded because the header currently promises a
behaviour the tree does not have.

### 10.5 THE OPCODE CENSUS: TWO NUMBERS THAT LOOKED LIKE DEFECTS AND ARE NOT (RECORDED)

The cross-driver census (`scratch/lead/opcode_census.cpp`) reports FF5 emitting `0xA3 Volume` ONCE over 67
songs while FF6 emits it 4,808 times, and `0xA5 Octave` 10,649 times. Both are accounted for by the source
census beside them, and neither is a defect:

* **Volume.** FF5's per-voice volume is `$D2`, and section 5.3.1's measured mapping sends it to `0xA8
  Expression` (1,865 emitted, 1,804 `$D2` in the source) because in the FF7 driver a voice's volume IS
  expression. `0xA3 Volume` is the CHIP-GLOBAL value, which FF5 writes with `$F8` -- and the source census
  counts **exactly one `$F8`** in the whole corpus. One in, one out. FF6's 4,808 comes from FF6's own command
  set using `$F8` 80 times plus its different volume path, not from an FF5 mapping error.
* **Octave.** The source carries `$E4` 845 + `$E5` 4,039 + `$E6` 3,995 = 8,879 octave commands; the converter
  emits 10,649, and the 1,770 difference is the per-track initial octave the converter states explicitly
  (`ensureOctave` before the first note of every track, 67 x 8 = 536) plus note-driven octave changes where a
  decoded key's octave differs from the last one emitted. An explicit octave is not a wrong octave; the
  emitted count being higher than the source's is expected, not evidence of a defect.

**NOT DONE, and it is the honest limit of this section:** an opcode-by-opcode FF5 census that checks each of
the 46 commands' BEHAVIOUR (fade in/out, tempo changes, ADSR, the LFOs) against the cartridge and against
FF4/FF7 is still open. What exists is the width/table gate (`tests/ff5_opcode_widths.cpp`, 0 mismatches over
46,890 commands) and the two counts above; "no width mismatch and two explained counts" is not the same claim.

### 10.6 RETRACTED: THE INSTANTANEOUS PITCH ORACLE DOES NOT EXIST FOR THESE FIXTURES

The standing "wrong octaves" item (section 9.9: 1,447 notes above the `$3FFF` ceiling in our export over 28
songs, against a cartridge that never exceeds `$326C`) still has no direct per-note comparison, and one
candidate instrument is now measured and WITHDRAWN rather than left looking merely unfinished:

**A `.spc` is a snapshot, but not of a sounding song.** `probe_snapshot_pitch.cpp` tried to read the answer
directly: the driver's per-track pointers are at `dp $0C + 2t`, the DSP holds each voice's live PITCH and
SRCN, and the driver's pitch law (section 3.5) plus the tuning law turn those into the note the voice is
playing -- so `cents = 1200*log2(cartPitch / ourPitch)` would be a per-note measurement with no fitting. Over
all 67 snapshots: **0 usable pairs**. Every track pointer sits AT its track's entry address, so no note has
been fetched yet, and the voices showing `ENVX > 0` are holding the PREVIOUS song's state -- the fixtures were
captured at a song transition. A first version of the probe reported 54 "pairs" and they were all artifacts of
a span test that let a neighbouring track claim the pointer (the decoder's walks stray outside their own
region, section 6.1.1's neighbour); the corrected version, which identifies the track by entry address and
requires the note to be strictly before the pointer, returns none.

So the octave/pin question needs a LIVE capture (a running song, `capture_series.py`'s route) with the voice
-> track assignment established by time, or a second decoder to diff against -- not a snapshot read. The
`probe_clean_runs.py` re-run that section 9.10 demanded WAS done (its unit fix is in the file) and it reports
whole-octave shifts (-1200, -2400, -1210, -2105, -1205, -5, -2040). **A width-of-fit control was then run on
those rows (`probe_clean_runs2.py`, added this round) and it splits them in two.** The band of shifts that
explains the SAME number of pitches is 5-25 cents for a few pairings (voice 0 / SRCN 32 / track 1 at -1210 c;
voice 7 / SRCN 37 / track 8 at -5 c) and 200-2050 cents for the rest -- but a 200-cent band is not an
alignment, and the pairing itself is still only `program == SRCN`, with the voice -> track assignment
unestablished (section 9.7). So the tight rows are the only ones that might be evidence, and even they need
the ownership question answered before they can be read as an octave defect. **They are not yet evidence, and
the pins are not fixed.**

### 10.8 SEQUENCE LOOPS: 91 CARTRIDGE-LOOPING TRACKS WERE EMITTED WITH NO LOOP (FIXED)

The user's *"looped sequences not looping and not treated like FF4 and FF7 treat them"* is measurable per track:
the decoder records a `loopAddress` for a track whose stream carries a backward `$FA`/`$F9` jump, and the
converter is supposed to turn that into an FF7 loop. `scratch/ff5/ab/probe_track_loops.cpp` compares the two
sides over all 67 snapshots:

| | cartridge | emitted, before | emitted, after |
|---|---|---|---|
| tracks that loop | **340** | 249 | **372** |
| songs with FEWER looping tracks than the cartridge | -- | **27 of 67** | **3 of 67** |
| tracks closed with `0xCA LoopAgain` | -- | 0 | 294 |

**[V] The cause.** Only the source's own `$F0` command emitted a `0xC8 LoopStart`. A track that loops by the
DRIVER's means -- a backward jump, which the decoder records as `loopsForever` plus a `loopAddress` -- was
trimmed to one pass and closed with `0xA0 End`, so it played its body once and stopped while the song looped
around it. Every track of "Tenderness in the Air", "Reminiscence", "My Home, Sweet Home" and "The Land
Unknown" was in that class (8 of 8 tracks each, 0 emitted loops) -- and "Tenderness in the Air" is one of the
songs the user names.

**[V] The fix, in `akao_snes_v3_convert.cpp`.** When the decoder says a track loops for ever, the converter now
emits `0xC8 LoopStart` at the tick the cartridge returns to and closes the track with `0xCA LoopAgain` -- the
driver's own for-ever back-edge (`akao_seq.cpp` case 0xCA, zero operands) -- instead of `End`. The pre-loop
COMMANDS stay (they carry the state the loop runs under; section 4.1's failed attempt dropped them) and the
pre-loop NOTES were already dropped by the existing trim.

**[V] AND AN INFINITE `$F0` LOOP IS EMITTABLE, WHICH THE CODE SAID IT WAS NOT.** The `$F1` handler wrote
`0xC9 1` for a count of 0, on the reading that "FF7's LoopUntil cannot express for ever" -- true of `0xC9`,
false of the driver, which has `0xCA LoopAgain` for exactly that. **MEASURED: 0 of the corpus's 498 `$F0`
commands carry a count of 0**, so that case never fires on this material; the fix is correct and inert here,
and it is recorded so the wrong claim in the comment is not left standing.

**[?] What remains.** Three songs are still short by one looping track: 106 "Fate in Haze" (8/7), 214 "The
Prelude of Empty Skies" (8/7), 218 "The Silent Beyond" (7/6). The emitted `LoopStart` count is now HIGHER than
the cartridge's tracked loops (372 vs 340) because a track may carry both a driver back-edge and its own nested
`$F0`/`$F1` loop. `ctest -R 'ff5_|ff4_import'` is 9/9 on the new bytes, including the opcode-width gate.

### 10.9 THE ENVELOPE WAS FF4'S NEUTRAL ONE FOR ALL 40 FF5 ARTICULATIONS (FIXED)

The user: *"The ADSR is not being assigned."* True, and the Lead measured it before the fix: **40 FF5
articulations, 1 distinct envelope** -- `attackRate 0, decayRate 15, sustainLevel 15, sustainRate 127,
releaseRate 4, modes 1/1/4`, i.e. `ff4AdsrFields()`. `$1A80` (the table the bank module read) is EIGHT
IDENTICAL `$FF/$E0` entries in all 68 fixtures, which is why the table that matters was missed: the envelope
the driver actually loads is per SONG SLOT, at `$1AC0`, ten entries for slots 32..41, and
`Ff5Song::instruments.slotAdsr` is the decoder's own read of it (its header records the measurement that ties
it to the hardware: "slot 1 is `$FF/$E1` where the live SRCN 32-34 voices are `$FF/$E1`, slot 2 is `$FF/$EC`
where SRCN 36 is `$FF/$EC`").

**The fix uses the CONVERTER'S OWN conversion**, not a second one: the `$EA` handler in
`akao_snes_v3_convert.cpp` already turns a slot's ADSR1/ADSR2 into FF7 fields through
`kFf5AttackRateToFf7` / `kFf5DecayRateToFf7` / `kFf5SustainRateToFf7` (docs/46 section 5's measured tables --
SNES AR 15 is fastest and PS1 AR 0 is, so a verbatim nibble copy INVERTS the envelope). The bank assigns each
articulation the envelope of the FIRST song slot that holds its sample (the same rule the tuning uses).

**CORRECTED 2026-10-14: FF5 USES NO FF4 ADSR MACHINERY AT ALL.** The first version of this fix kept FF4's
modes and its `0x04` release. The user corrected the conversion itself -- *"FF5 and FF6 should not be using FF4
ADSR. FF4's ADSR was used as a form of declicking and marcatoing since it faded before a note ended, but it
relied on GAIN envelope. FF5 and FF6 are straight sample ADSR."* -- and every field now names its docs/46 row,
**including the mode that table recommends**:

| field | source | value |
|---|---|---|
| attack rate | docs/46 **5.1**, the row's Recommended Mode -> the **exponential** column (`kFf5AttackRateToFf7Exp`, added this round) | mode `0x04`, except **AR 15**, which 5.1 calls "Linear (Instant)" (its exponential alternative is +81% out) -> rate 0, mode `0x00`. The driver's `$1A80` default is AR 15, so the default attack is instant and linear. |
| decay rate | docs/46 **5.3** | PS1 decay is exponential in hardware, so 5.3 has no mode column; its values are measured for that mode. |
| sustain | docs/46 **5.2** (level, exactly `(SL*2)+1`) and **5.4** (rate) | 5.4's PS1 column is measured for an exponential DECREASE -> mode **`0x06`**, except **SR 0**, which 5.4 calls "(Hold)" -> **`0x01`**. Before this, every FF5 instrument HELD its sustain instead of decaying it. |
| release | docs/46 **5.5** | **RR 6, Exponential** -- the measured PS1 equivalent of the SNES's hardwired KOFF: **7.94 ms against 8.00 ms, 0.8%**. FF4's `0x04` is FF4's GAIN declick envelope and is not used. |

**THE `$1A80`/`$1AC0` READ IS LEGITIMATE HERE FOR A REASON THAT DOES NOT TRANSFER TO FF6, and the distinction is
worth keeping.** FF5's envelope comes out of a **SNAPSHOT** -- live ARAM the driver has already initialised --
so the bytes ARE the driver's built state. FF6 has no snapshot path, read its equivalent table out of the
cartridge IMAGE, and got garbage that looked exactly like ADSR pairs (the table sits above the driver image's
end at `$19B6`); its decisive test is `ARAM == ROM + 0x050510` byte for byte, which three known static FF6
tables pass and that one fails. A snapshot is the driver's built state; a cartridge image is not.

**A row a song does not load converts the driver's OWN default**, `$1A80` = `$FF/$E0`, through the same tables
-> `{0, 8, 15, 127, 6, 0x00, 0x01, 0x04}`. The whole-cartridge bank (no song) therefore carries an FF5
envelope too, not FF4's.

**[V] Measured, per articulation** (`scratch/ff5/ab/probe_adsr.exe`, which prints the song's own `$1AC0` word
beside the eight fields and says which of the two sources each row came from):

| song | bank | distinct envelopes | from the song's own table | example |
|---|---|---|---|---|
| 0 "Ahead on our Way" | 40 articulations | **5** (was 1, and 6 before the mode/release correction) | 10 | slot 41 `$FF/$F0` -> `00 08 0F 36 06 00 06 04` (susR 54, exponential decrease); slot 33 `$FF/$E1` -> susR 74; slot 38 `$FF/$E0` -> susR 127, mode `0x01` (hold) |
| 6 "The Battle" | 40 articulations | **4** (was 1) | 9 | slot 34 `$FF/$EC` -> `00 08 0F 3B 06 00 06 04` (susR 59); slots 35/40 `$FF/$F0` -> susR 54; slot 33 `$FF/$E1` -> susR 74 |

The count fell from 6 to 5 (song 0) because a `$FF/$E0` slot now converts to EXACTLY the driver's default
fields -- correct, and the reason the two are indistinguishable by value, which is why the probe labels a row
by WHICH SLOT it came from rather than by comparing its bytes.

Rows the song does not load keep the FF5 driver default (no slot envelope to read), which is why the count is
4-5 rather than ten; the whole-cartridge bank (no song at all) reports ONE envelope, by construction, and that
is not the path a song plays through -- the song route is the one the user hears, and
it is fixed. `ctest -R 'ff5_|ff4_import'` 9/9, including `ff5_bank`'s envelope check.

---

## 11. Round record — 2026-10-13/14, round 2 (the defects the user names by song)

Probes for this section live in `scratch/ff5/ab/` and each number names the probe that produced it. Every claim
below was measured this round; nothing is inherited from section 10.

### 11.1 THE OUTPUT CLOCK WAS FROZEN ACROSS A TRACK'S HEADER, AND IT DROPPED EVERY MID-SONG TEMPO (FIXED)

**The user's "tempos are off", and the cause is not a constant.** The two laws were evaluated numerically rather
than read, and they are exact inverses of each other:

| law | expression | check |
|---|---|---|
| target (FF7/PSX), `docs/49`/`AkaoSeq::getTempoInBPM` | `bpm = period * 60*4233600/(48*65536*17361)` = `period * 0.00465120` | 16797 -> 78.12, 20996 -> 97.66, 30327 -> 141.06 |
| source (SNES V3), `AkaoSnesSeq::getTempoInBPM` | `bpm = 60000000/(48*(125*0x24)) * operand/256` | 72 -> 78.12, 90 -> 97.66, 130 -> 141.06 |

The converter's own pair (`ff5BpmForTempoOperand`, `ff5PeriodForTempoOperand`) round-trips to the same number at
every operand checked. **There is no wrong constant, and the round does not claim one.** What there is, is a
mechanism that threw the changes away.

**`build.tick` is the OUTPUT position; `Ff5Event::tick` is the decoder's ABSOLUTE source position.** They are the
same number only once the first note has been merged, and FF5 writes its opening commands BEFORE its first note.
So every command in a header block was emitted at output tick 0. Instrumenting the walk
(`scratch/ff5/ab/probe_tempo_events.cpp`) printed the tick it stood at when each `$F3` arrived:

```
"111 Tenderness in the Air", 9 source $F3 at ticks 0, 48, 96, 144, 1680, 1728, 1776, 1824, 1872
  walktick_before = 0 for ALL NINE
```

The `$F3` handler skips a command seen at tick 0 -- *"a tick-0 `$F3` is already the head tempo the prologue
wrote"* -- which is true of exactly ONE of those nine. **Eight were dropped**, and the song played its whole
length at its opening tempo. Restoring them takes one line.

**A command's own tick is a FLOOR on the output position, not an assignment.** `if (ev.tick > build.tick)
build.tick = ev.tick;` in the merge walk. `MAX` and not `=` because the note accumulator can legitimately be
AHEAD of the next command: the loop trim below drops notes, and a rest is emitted without a note, so moving the
clock backwards would duplicate every note between the two positions.

**MEASURED, whole corpus** (`scratch/ff5/ab/probe_tempo_corpus.cpp`, all 67 snapshots, source `$F3` counted
against emitted `0xE8`):

| | before | after |
|---|---|---|
| songs whose emitted count is short of the source's | 17 | **0** |
| source `$F3` sites | 172 (in 19 songs) | 174 (in 21 songs) |
| emitted `0xE8` events | 208 | **240** |

Every song now emits its source count plus the single head tempo the prologue writes (`$F3` 0 -> `0xE8` 1,
`$F3` 9 -> `0xE8` 9, `$F3` 57 -> `0xE8` 58). Exported file, through the shipped path:
`--rom "FF5SNES/Final Fantasy V (Japan).sfc" --snes-song 10 --replace-bank` now reports
`snes-tempo: 78.13 BPM (period 16797, 9 tempo event(s) in the sequence)` where it reported **1**; track 1's
emitted events go 120 -> 128, its loop target `+0xDA` -> `+0x8B`, and the note count is unchanged at 340.

**AND THE SAME FROZEN CLOCK COLLAPSED EVERY OTHER HEADER COMMAND INTO TICK 0** -- octave, program change,
volume, pan, ADSR and transpose -- so a track's whole opening state arrived at once instead of over its first
beat. That is recorded here rather than claimed as a fix for the reports it may lie behind: sections 11.4 and
11.5 are the places to look for those.

**Still open.** The law's SHAPE across the corpus's operand range (18..250) is the only tempo question left. The
cartridge bound measured this round: on "A New Origin" (operand 90 -> 78.1 ticks/s under the law) the fastest
voice keys on every **2-3 frames** (`capture_intro2.py` + `probe_cart_tick_rate.py`), which for 3-tick notes is
**90-135 ticks/s** -- within 1.15-1.7x of the law, i.e. the right order and not a factor of four. No corrective
constant is applied and none should be invented from that spread; the residual is the length of the note the
onset train actually carries, which the capture cannot name.

### 11.2 THE MAPPING MODAL'S OUTPUT SUGGESTIONS FOLLOW THE OUTPUT DRIVER, AND ONE PATH DID NOT (FIXED)

**The user's "output suggestions don't seem to always map to the currently opened output driver".** The
suggestions score the INPUT row's name and GM patch against `instrumentModel_`, and `InstrumentMappingDialog`
resolves its target bank from the caller's `targetBank` and reports `modelDescribesTarget_` when the model's
instrument count matches it.

**The measurement had no instrument, so one was added.** The session's driver is otherwise reachable only by
clicking through the Song Info pane's change dialog, so `--output-driver <id>` was added
(`ui/main.cpp`, `MainWindow::setOutputDriverForCheck`, and `onDriverChange`, which is the SAME write the accepted
dialog performs -- a check that set the id alone would pass whether or not the real path refreshed anything).
Two runs of the shipped headless path, the trace switch `AKSEQ_NAMES_TRACE`:

```
--rom "FF5SNES/Final Fantasy V (Japan).sfc" --snes-song 0 --shot-dialog map
  row 32 in '#32 oboe'    out '31: oboe2 (GM 68) - closest match'
  row 33 in '#33 trumpet' out '49: trumpet (GM 56) - closest match'
  row 34 in '#34 strings' out '42: strings (GM 48) - closest match'

... the same three rows with --output-driver ff5 in force
  row 32 in '#32 oboe'    out '31: oboe2 (GM 68) - closest match'
  row 33 in '#33 trumpet' out '49: trumpet (GM 56) - closest match'
  row 34 in '#34 strings' out '42: strings (GM 48) - closest match'
```

So the suggestions DO follow the output driver, and the driver is named as FF7 in the label's GM numbers because
FF7 is the only target this build produces (`drivers()` marks ff4/ff5/ff6 `Current` because they can be LOADED,
which is what `runningDriver()` feeds the ARAM budget; there is no SNES output writer).

**BUT THE SECOND DRIVER EXPOSED A REAL DEFECT, WHICH WAS THAT THE DRIVER CHANGE NEVER REBUILT THE MODEL.**
`onDriverChange` set `currentDriverId_` and called `refreshSongPanel()`, which fills the Song Info pane and never
touches `instrumentModel_`. So after a driver change the OUTPUT column kept the catalogue of the driver the
session was in BEFORE the change. And `targetInstrumentManifestPath()` returned **empty** for every driver but
ff7, which made four callers fall back to `instrumentManifestPath()` -- "instruments.json beside the SONG" -- and
for an FF5 ROM song that is `FF5SNES/instruments.json`: **398 rows of the SOURCE library's own sample names.**
Measured at the function, before the fix, `runningDriver().id == "ff5"` returned empty, and the fallback path
resolves to `FF5SNES/instruments.json`. That is the source bank's words applied to a target program, which is the
defect the function's own comment says it exists to prevent.

**The fix, in `ui/shell.cpp`:** the model construction that was copied into four load paths now lives in one
helper, `rebuildInstrumentModelFromTargetManifest()`, called by every load path AND by the driver change; and
`targetInstrumentManifestPath()` answers the project's own FF7 catalogue when the running driver has none of its
own, because this build produces exactly one target. Both copies of the model -- the shell's and the pane's --
are rebuilt, so an export and the screen cannot disagree.

**Before/after at the measurement above:** the FF5-driver run's label is `oboe2 (GM 68)`, a row of
`FF7PSF/instruments.json` (program 31, `gm_patch` 68), NOT `sfx3`/`Sample 42 (...)` from the source library.
The check that would have caught the absence: run the modal with `--output-driver ff5` and read the three rows --
with the old fallback the label is the source library's, whose entries carry names like
`Sample 42 (per-song slot 38, 352 samples, used by 1 songs)` and `gm_patch` 80/82/83 or 128 rather than a GM
melodic patch.

**AND THE OUTPUT DRIVER IS NOT THE ONLY THING TYING THE MODEL TO THE SESSION.** The rebuild now happens on every
load, which is what the previous behaviour did too; the change is that the DRIVER CHANGE is a path that refreshes
it, and that a driver with no catalogue of its own resolves to the one this build writes.

**Scope note for the Lead, because two files are outside this task's stated write scope:** `ui/main.cpp` gained
the `--output-driver` option and its application, and `ui/shell.h` gained the two declarations
(`setOutputDriverForCheck`, `onDriverChange`) plus `rebuildInstrumentModelFromTargetManifest`. They are the
measurement instrument the user's report could not be checked without.

### 11.3 THE EXPORTED PSF COULD NOT BE RE-WALKED FOR 25 OF 67 SONGS (MEASURED; CAUSE FOUND IN §11.4)

**The measurement.** `scratch/ff5/ab/walkable_all.ps1` exports every ROM song through the shipped path
(`--rom ... --snes-song N --replace-bank --export-psf`) and runs `psfinfo --disasm` on each file. The reader
refuses **25 of 67** with

```
error: UnknownOpcode: track 1: opcode 0xFF has no established meaning (VGMTrans maps it to EVENT_UNIMPLEMENTED)
       (at +0x1C0010)
```

failing tracks are 1, 2, 3, 5, 7 or 8 and the reported address is `+0x1C0010` in 24 of the 25 (song 17 reports
`+0x1C0006`, opcode `0xFC`). The songs: 12, 13, 15, 17, 18, 19, 21, 23, 27, 29, 30, 33, 34, 35, 37, 39, 40, 41,
43, 45, 46, 47, 49, 50, 55.

**A FIRST CENSUS WAS WRONG, AND THE WAY IT WAS WRONG IS THE POINT.** The first script ran the app from a Python
subprocess with no Qt on `PATH`, so every export silently wrote nothing -- and the script counted a missing file
as "walkable", reporting **"67 walkable, 0 failed"**. `scratch/ff5/ab/probe_export_walkable.py` now records
`NOT EXPORTED` separately and `walkable_all.ps1` asserts the file exists; an export that wrote no file is a
failure, not a pass.

**WHAT IS *NOT* THE CAUSE, each ruled out by measurement:**

* **Not an empty track.** `scratch/ff5/ab/probe_empty_tracks.cpp`, all 67 ROM songs: songs with an EMPTY emitted
  track = **0**. Every track carries at least one event.
* **Not the in-memory sequence.** `tests/ff5_walkable_export.cpp` (written this round, to be registered by the
  Lead as a ctest gate) converts all 67 songs, ENCODES each to bytes with the same encoder the export uses, and
  walks those bytes from the model's own `Track::offset`: **2 checks, 0 failures, 0 songs unwalkable.** The
  bytes the encoder produces are readable; the bytes the FILE carries are not, so the difference is in the export
  path rather than in the converter or the encoder.
* **Not the file's size or the sequence's placement in it.** Decompressing the body
  (`scratch/ff5/ab/probe_seq_header.py`, `probe_image_bytes.py`): the image is 1,968,128 bytes and the `AKAO`
  signature is at image **+0x1C0800** in BOTH a working export (song 7) and a failing one (song 19). The track
  pointer table is at `AKAO + 0x14` -- eight u16 whose values are `0x000E, 0x006A, 0x02E4, 0x0304, 0x035B,
  0x03A0, 0x03D7, 0x03E7` for song 19, all inside the sequence and matching `psfinfo`'s own track offsets
  (`track 1 offset +0x24` = `0x14 + 0x10`).
* **Not the region the reader reports.** Image `+0x1C0000` and `+0x1C0010` are **all zero** in the exported file,
  while the sequence starts 0x800 bytes later -- so `+0x1C0010`, the address the reader blames, is not where the
  track data is. The reader is reaching that address through the header, and the dump above is what a
  case-by-case comparison of the two headers has to start from.

### 11.4 THE CAUSE: 1,089 STRAY LOOP CLOSES, AND THE DECODER ROUND TRIP AT 31/67 -> 0/67 (FIXED)

**The gate found it, exactly as predicted.** `tests/ff5_walkable_export.cpp` was rewritten to call the DECODER on
the bytes the encoder produces -- `akao::decodeAt(image, seq.vma, seq.offset)` -- instead of walking them by hand.
A hand walk steps `1 + operands` and stops at `End`/`0xCA`, so it cannot see a stream whose LOOP NESTING is
broken: the decoder follows back-edges and a stray close moves the PC where the linear walk sails past. The
result, before the fix:

| | before | after |
|---|---|---|
| songs whose encoded bytes `akao::decodeAt` REFUSES | **31 of 67** | **0 of 67** |
| `0xC9`/`0xCA` closes emitted with NO open `0xC8` | **1,089** | **0** |
| `0xC8` left unclosed | 5 | **0** |
| exported FILES refused by the decoder (`probe_file_decode.cpp`, 67 files) | 31 | **0** |
| exported files refused by `psfinfo --disasm` (`walkable_all.ps1`) | 25 | **0** |
| `ctest` (whole suite) | 70/70 | **70/70** |

**The cause, named: a stray `$F1 LoopEnd` was emitted as a stray `0xC9 LoopUntil`.** The converter's `$F1`
handler fell back to `passes = 1` when its loop stack was empty and emitted `0xC9 1` anyway. The emitted
sequences therefore carried 1,089 closes with no open, and a `0xC9` with an empty loop stack is NOT inert in the
reader: the loop state goes inconsistent and the PC is moved by a back-edge the track should never have taken,
ending the walk inside the sequence header -- which is why every refusal reported the same byte, the header's
`0xFF` track-bits byte. The sources carry more `$F1` than `$F0` because a track's walk and its source stream are
not the same list: a walk that follows a backward `$FA` reads a shared loop body twice, and `$F1` sites inside
that body land in a track that never saw the matching `$F0`.

**AND THE SYMMETRIC LEAK, FIXED IN THE SAME CHANGE.** The `$F1` fix left 5 `0xC8 LoopStart`s open at their
track's End across the corpus (a `$F0` whose `$F1` the walk never reached). A leaked open is benign in today's
reader -- it falls through to `End` -- but the reader's loop stack is left holding an address that any later
close would silently spend, so the converter now closes every open it still holds at the track's end with
`0xCA LoopAgain`, which is what an FF5 `$F0` with no `$F1` means. Stray closes 1,089 -> **0**, leaked opens
5 -> **0**, decoder round-trip 31 -> **0**, and the whole suite **70/70**.

**The fix, in `akao_snes_v3_convert.cpp`'s `$F1` case:** a close with nothing open is DROPPED rather than guessed
at, with a tally naming it. The driver's own behaviour for a stray `$F1` is to fall through, and a dropped close
leaves the music exactly as the source plays it. `ctest -R 'ff5_|ff4_import|gate_'` **17/17**, zero warnings,
and the whole suite **70/70**.

**WHAT THE FIX COMMIT MUST SAY, because it is the assertion's anchor:** without it the decoder count returns to
31 of 67 and the loop-nesting count to 1,089. The gate prints the CURRENT numbers on every run — **0 of 67
refused, 0 stray closes, 0 leaked opens** — and the pre-fix pair is the anchor the assertion was flipped onto,
not something the gate reports today.

**AND THE TWO READINGS THAT WERE WRONG, RECORDED SO THEY ARE NOT RE-DERIVED.** Two of my own conclusions this
round were refuted by measurement and are withdrawn rather than left standing:

1. **"THE TRACK POINTERS ARE 2 BYTES TOO LARGE."** They are not. The writer stores `track.offset - (entry + 2)`
   and the reader computes `p + 2 + value`, so a stored `0x000E` resolves to `0x24`, which IS the track's first
   byte. My `0x22` came from omitting the reader's `+2`. The Lead refuted this from the code and from
   `scratch/lead/export_diff.exe`, and the fix is not in the pointer table.
2. **"THE EXPORT PATH DIFFERS FROM THE MODEL."** It does not: `export_diff.exe` diffs the file's sequence region
   against `akao::encode(converted)` and finds ONE difference in the whole stream -- the `id` u16 at `+0x04`,
   which is the song's table ordinal and correct. The bytes are wrong in the MODEL, and the file carries them.

Both wrong readings are kept because the thing that settled them is the thing this section exists for: the gate
had to call the actual walker. A hand-rolled walk that shares the encoder's assumptions cannot be the check on
the encoder.

### 11.5 THE LOOP TRIM, THE MISSING INTRO, AND ONE CIRCULAR TEST WITHDRAWN

**The question.** `convertFf5SongToFf7` starts a looping track at its loop point and drops the notes before it.
Measured over all 67 songs (`scratch/ff5/ab/probe_loop_trim.cpp`, 535 tracks): **7,841 decoded notes are dropped
before a loop point**, with `111 Tenderness in the Air` losing **158 of its 564** (track 0: 98 decoded, 48 dropped,
39 emitted; track 2: 186 decoded, 62 dropped, 122 emitted). That is the only mechanism in this converter that
removes an opening, and it is the shape of the user's "Tenderness in the Air is missing its intro".

**A test I ran and WITHDREW, because it cannot discriminate.** `probe_ptr_capture.cpp` compared
`kFf5RomSong::trackPointers` against the snapshot's live `dp $0C` and found them identical for **66 of 67** songs
(the exception is `219 Dear Friends` slot 7, `$0000` recorded against `$E1C5` live — the known stale register the
generator blanks). I first read that as "the snapshot was taken at the song's start". **IT IS NOT EVIDENCE OF
THAT AT ALL:** `tools/make_ff5_table.py`'s own header says the table is **DERIVED FROM THE SNAPSHOTS**, so the two
sides are the same number measured against itself, and they come out equal whether the capture was taken at the
start or mid-song. This is the same defect as the FF6 ADSR read (`ARAM == ROM` never held), the `$1A00` misread
and the raw-PSF `find` probe: a quantity compared with something that is not another measurement of it.

**The trim's actual evidence, re-measured and it STANDS** (`probe_pointer_floor.py`, from the capture on disk —
`scratch/ff5/ab/cart_pointers.json`, 9,870 samples over 25 s of "The Battle" playing, frames 278..1781 — and using
nothing from the table):

| slot | snapshot `dp $0C` | first seen | minimum reached | min − snapshot |
|---|---|---|---|---|
| 0 | `$1C27` | `$1C49` | `$1C48` | +33 |
| 1 | `$1CDD` | `$1C96` | `$1C95` | **−72** |
| 2 | `$1D95` | `$1CE5` | `$1CE4` | **−177** |
| 3 | `$1E4C` | `$1D2E` | `$1D2A` | **−290** |
| 4 | `$1F07` | `$1DD6` | `$1DD6` | **−305** |
| 5 | `$1FFE` | `$1DF2` | `$1DF2` | **−524** |
| 6 | `$20C6` | `$1E17` | `$1E17` | **−687** |
| 7 | `$20EE` | `$1E6E` | `$1E6E` | **−640** |

**7 of 8 slots reached an address DEEPER than the snapshot carries**, so the driver was somewhere the capture
did not contain and the bytes before the captured pointer ARE material it plays. **What that establishes: the
capture is mid-play. What it CANNOT distinguish: whether the pre-pointer bytes are an INTRO or a PASS TAIL.** The
next test that could separate them is a content one — the bytes immediately before the pointer against the bytes
immediately before the loop point; a pass tail must continue the loop body's pitch/duration run and an intro must
not — or a cartridge capture with the game driven to the song (the `.spc` does not auto-play in this Mesen fork;
measured, Victory silent 44 s, then all eight voices at once). Until then the loop trim keeps its documented
reason and the intro stays open.

**THE CONTRADICTION WITH §10.6, AND ITS RESOLUTION — the two claims are about DIFFERENT addresses, so both are
true.** §10.6 measures that *"every track pointer sits AT its track's entry address"*: the snapshot's live
`dp $0C` IS the address the decode begins from. That is a tautology about the pointer (the live value and the
entry are the same set of numbers), and it says nothing about whether the address is the song's FIRST byte or a
position inside a pass. The trim's claim is the second, narrower one: the address is a position the driver is
already at. **The three captures decide the second claim, and none of them uses the table:**

| song | snapshot entry (slot 0) | deepest address the LIVE pointer reached | direction |
|---|---|---|---|
| `107 The Battle` | `$1C27` | `$1C48` | +33 (deeper minima elsewhere: −72 … −687 on slots 1-7) |
| `108 Victory's Fanfare` | `$1C2B` | **`$1C14`** | **−23: BELOW the entry** |
| `111 Tenderness in the Air` | `$1C2B` | `$1C14` | **−23: BELOW the entry** |

A track that begins at its entry can never visit an address BELOW it, and Victory's own frame-4097 restart set
(`$1C14 $1CB7 $1D40 $1E33 $1EBB $1FA1 $1FCF $2085`) matches those minima exactly — the driver RETURNS to a lower
address than the snapshot's entry and keys the song from there. **So the entries in these fixtures are positions
inside a pass, §10.6 does not contradict that, and the trim's premise is measured rather than assumed.** What
stays open is only whether the pre-loop material is the song's intro or the tail of the previous pass, which is
the content test named above.

### 11.6 THE FF5 LFO LEDGER: A CORRECT MAPPING AND A MISSING ORACLE

**The asks were the worst emitted LFO rate error in cents, and whether the operand we treat as rate is the one
the driver masks.** Measured over all 67 songs (`scratch/ff5/ab/probe_lfo_ledger.cpp`):

| | value |
|---|---|
| `$D7 VibratoOn` sites in the corpus | **134** |
| `0xB4` / `0xB5` events emitted | **134 / 134** — one for one, nothing dropped |
| source operands | delay 4..64 (7 distinct), **rate 8..64 (6 distinct)**, **depth 195..255 (7 distinct)** |
| emitted | `0xB4` rate 8..64 (identical range), shape always `2`, `0xB5` depth 195..255 (identical) |
| most common site | rate 20 on 128 of 134, depth 195 on 97 |

**Roles are not swapped and nothing is masked.** `scratch/ff5/ab/probe_lfo_mask.py` searches the snapshot's
driver region for every X-indexed access to the two cells the `$D7` handler fills — `$0779 MOV $FAC1+X,A`
(parameter 1) and `$077F MOV $0120+X,A` (parameter 2) — and prints any `AND A,#imm` / `OR A,#imm` beside each:

* **`$0120`, the depth cell: 6 access sites and ZERO mask instructions.** Nothing turns operand 2 into a 5-bit
  field, so the `0b100000 -> 0` masking that would make a `64` mean "fastest" does NOT happen on FF5's depth.
* **`$FAC1`, parameter 1: 6 access sites and ONE mask in the whole set** — `$1673 AND A #$FE`, ten bytes after the
  load at `$1669`. `$FE` clears bit 0 only; it is not a range mask and it is not on the depth path.

**So FF6's `worstLfoErrorCents` defect class — an operand-role inversion — does NOT apply to FF5.** The mapping is
correct as written, and what is missing is the oracle: **no cents figure is derivable for FF5 and
`worstLfoErrorCents` must not be invented from the operand range.** docs/44 §5.1 records the modulation row as
`BLOCKED_ON_MEASUREMENT` because the driver's LFO routine is read from code and never traced, and FF6's calibrated
`f = increment * 124.0736 / 131072` came from a cartridge measurement FF5 does not have. A measured number and an
unmeasurable one must not be compared.

### 11.7 ARTICULATION UNITY vs KEYS, SETTLED ON "THE BATTLE" — AND IT IS NEITHER

The user's "Victory's track one has an octave problem" reduces to one of two shapes: a per-program ARTICULATION
UNITY error, or a global KEYS/notation error. Both were tested on `The Battle` (index 6), the corpus's named
two-program-per-track song, by the handed-over recipe: export `--rom ... --snes-song 6 --replace-bank
--export-psf` (8 tracks, 524 notes, 162.76 BPM, period 34993), capture the cartridge with `capture_series.py`
(**122,266 voice samples over 70.2 s** of music, 19,231 reads), and run the fixed discriminator
`probe_clean_runs3.py cart_series_battle.json r5_battle.trace.txt 12 0.6 50`.

**The discriminator's own question — is ONE track matched by TWO programs whose shifts differ by whole octaves?**

```
VERDICT INPUT: tracks carrying more than one program
  track 6: prog 38 -5.0 c, prog 39 -5.0 c
    prog 38 vs prog 39: +0.0 c = not a whole octave
```

Track 6 is matched by programs 38 (kick) and 39 (rsnare) and the shifts are **identical to 0.0 cents**. The rule
the brief states — a per-program shift differing between two programs of the SAME track in whole octaves is the
ARTICULATION UNITY — therefore does not fire: **UNITY IS NOT THE CAUSE**, and two different samples anchored at
the same transposition on one track is the strongest single result in the run.

**Per track, tight fits only (band <= 50 cents):**

| track | program | shift | pairings |
|---|---|---|---|
| 2 | 33 | +300.0 c | 2 |
| 3 | 32 | +855.0 c | 2 |
| 4 | 32 | −2.5 c | 2 |
| 5 | 34 | −5.0 c | 1 |
| 6 | 38 / 39 | −5.0 c / −5.0 c | 27 / 2 |
| 7 | 35 | −277.5 c | 2 |
| 8 | 36 | −5.0 c | 7 |

**Five of the eight tracks agree within 2.5 cents of one another and every tight single-pitch pairing lands at
exactly −5.0 c with a 10-cent band.** An octave error is 1200 cents and the fit searches ±2400 in 5-cent steps, so
an octave could not hide in this instrument. The two outliers (track 3 +855 c, track 2 +300 c) are not whole
octaves either and rest on one or two pairings of wide-range material, where the voice → track assignment is
still unestablished — the same confound that retracted the program-3 claim in §9.6.

**Conclusion: neither a global KEYS shift nor a per-program ARTICULATION UNITY error is present in the measured
material.** What is present is a small negative detune (~5 cents) and two thinly-covered outliers.

**Consequence for the pins.** Song 7's worst note needs unity **73.42** against its 69 — a **4.42-SEMITONE**
(442-cent) ask — while the measured per-track agreement is ~5 cents with one sample anchored through two
programs. So the pins are **not** explained by the articulation unity being wrong for those samples in general.
The remaining explanation is the KEY the notes decode to in that track, or a sample-specific unity on an
articulation this capture never exercised (the uncovered material §9.9 already flags). The next measurement is
therefore per-song: for song 7's track 1, convert the cartridge's own program-32 pitch values to implied keys
against articulation 9's unity and compare that set with the keys our decoder produces for the track — a
systematic offset names the keys, a match moves the question back to the articulation.

### 11.8 FADES: EVERY ONE IS EMITTED, AND THE OPEN QUESTION IS THE LENGTH OPERAND'S UNIT

The user lists "volume fade ins and outs" explicitly. `scratch/ff5/ab/probe_fade_census.cpp` counts every
fade-family command the 67 snapshots carry against every emit the converter makes:

| source command | sites | emitted |
|---|---|---|
| `$D2 Volume` | 1843 | 1865 `0xA8 Expression` (the extra 22 are the documented anchors) |
| `$D3 VolumeFade` | **104** | **104 `0xA9 ExpressionFade`** |
| `$D4 Pan` | 710 | 806 `0xAA Pan` |
| `$D5 PanFade` | **96** | **96 `0xAB PanFade`** |
| `$F4 TempoFade` | **6** | **6 `0xE9 TempoFade`** |
| `$F5 EchoVolume` | 1 | 1 `0xEA ReverbDepth` |
| `$F6 EchoVolumeFade` | **0 in the whole corpus** | — |

**NOTHING IS SILENTLY LOST.** Every fade the corpus carries is emitted one for one; the only fade command with
no FF7 equivalent is `$F6`, which no FF5 song uses, so even that is a recorded limitation with a zero count. The
converter's two fade-related drop sentences are both deliberate anchors (`$D5` emits a Pan anchor before the
fade; an expression fade with no preceding `$D2` is anchored at full 127).

**WHERE THE REMAINING QUESTION IS.** The fade LENGTH operand — FF5's first operand, carried verbatim into
`0xA9 (length, target)` — runs **24..196 for `$D3`** and **48..192 for `$D5`**, with **no length-0 (degenerate)
sites in the corpus**. FF5's driver stores that operand in per-track state and a per-frame routine decrements it,
i.e. it reads as driver FRAMES; the player implements the FF7 command as a ramp over `length` TICKS
(`player.cpp` case 0xA9/0xAB). At "The Battle"'s 162.76 BPM (7.68 ms/tick) a length of 192 is 1.47 s as ticks
and 3.20 s as 60 Hz frames — a **2.2x difference in fade rate**. No constant was applied, because the unit is
not established from a trace and choosing one would be inventing it; the measurement that settles it is the
`$D2`/`$D3` state cell sampled while a fade runs on the cartridge — the same missing oracle as the LFO row.

**THE UNIT QUESTION HAS NOW BEEN TESTED STRUCTURALLY, AND THE CALL SITE LANDS ON THE TICK SIDE.**
`scratch/ff5/ab/probe_fade_callsite.py` + `probe_fade_routine.py`, on the driver image every snapshot carries:

* **the fade stepper `$0A62` is called from exactly TWO sites — `$0362` and `$03DD`** (both `3F 62 0A`, with
  `3D 3D` immediately before);
* **both sites are inside the routine whose entry is `$0304`** — the tempo arithmetic of §7.3g
  (`MOV A,$9C / EOR #$80 / MOV Y,$7D / MUL`, then `ADC $7E` whose CARRY is a sequencer tick);
* **`$0304` has exactly ONE reference in the whole image: `CALL` from `$02C5`** — so the sequencer's clock and
  the fade stepper share one caller and one pass, and the per-frame structure (`$028C`, entered by `$0301 JMP`
  and `$0EB7 JMP`) is a different path.

**WHAT THAT SETTLES AND WHAT IT DOES NOT.** It settles that the fade stepper is reached from the TICK-side
routine rather than the per-frame mixer path, which is the discriminator §5.3.1's `[V]` line needs, and it means
**the converter's verbatim pass-through is not contradicted by the call site**. It does NOT settle whether
`$0362`/`$03DD` are gated by the tick CARRY — i.e. entered only on the pass that actually advances a tick — or
run on every pass of `$0304`. That last step needs a verified disassembly of `$0350`–`$03E0` (the branch feeding
those call sites) or one emulator watch on `$FA00`/`$FA01`, and `scratch/ff5/trace/spc700run.py` is the tool,
since its instruction-length table is the validated one. **So the length unit is: raised, tested structurally,
and pending ONE carry-gate check — not an open question about whether to scale by frames.**

**AND A CORRECTION TO §5.3.1 FROM THE SAME SEARCH.** That paragraph names `$06CA`/`$06CF` as where the fade step
is computed once; **those addresses have ZERO references anywhere in the driver image**, as do `$06A2`, `$0690`,
`$0680` and `$06B6` (the `$D3` handler region the paragraph quotes). A reader who follows those addresses lands
nowhere. It is the same class as the two readings this round already withdrew: an address quoted from a draft
and never re-checked against the image.

### 11.9 THE CURRENT TIE AND TRACK-STOP COUNTS (the Lead's, and §10.0's 96 IS STALE)

Two corpus-wide counts, measured by the Lead's probes (`scratch/lead/`), recorded here because they supersede
numbers this document carries elsewhere:

* **Ties and dangling holds** (`ff5_tie_census`, all 67): **136,352 notes / 2,991 ties / 52 dangling holds /
  9,534 rests**, where a "dangling hold" is a hold with nothing sounding that the converter emits as a rest.
  For the songs the user names — `Ahead on our Way`, `Tenderness in the Air`, `Victory's Fanfare`, `The Battle`
  — the dangling count is **0**. So the tie classification is not dropping those songs' notes.
* **Track stops** (`ff5_track_stops`, 535 tracks): **reachedEnd 105, loopsForever 376, budgetExhausted 0, empty 1,
  stoppedOnUnresolvedJump 54**. §10.0's "96 tracks stop on an unresolved jump" is therefore **stale** — the real
  limitation is smaller — and the named songs are at **0 unresolved / 0 truncated**, except `Tenderness in the
  Air` at **2 unresolved, both truncated**.

**So for `Ahead on our Way` the decode carries every note the driver played and the converter emits them.** The
remaining explanations are about what SOUNDS: a note whose program resolves to a row with no sample (silent), or
a hold class over-applied so a line that retriggers at a new pitch collapses into one tie. The discriminator for
the second is the cartridge's own per-voice pitch and key-on series against our note events for the same track —
a note-level truth test, not another static analysis — and it reuses the `capture_series.py` machinery.

**AND THE WRONG TURN THAT COST THIS ROUND AN HOUR, LEFT IN PLACE AS A WARNING.** I read the pointer table at
three candidate bases (`scratch/ff5/ab/ptrdump.py`) and compared `0x14 + ptr[t]` against the track offsets, got
`0x22` against `0x24`, and concluded the pointers were two bytes too large -- proposing a change to
`akao_encode.cpp`. **THAT IS WRONG AND MUST NOT BE ACTED ON.** The reader computes
`trackOffset = p + kTrackPointerSize + readLe16(&seq[p])` (the `+2`), and the writer stores
`track.offset - (entry + kTrackPointerSize)`, so `0x14 + 2 + 0x0E = 0x24`, which is exactly the track's first
byte. My `0x22` came from omitting the reader's `+2`. Nothing is wrong with the pointer table: the full byte diff
(`scratch/lead/export_diff.exe`) shows the file's sequence is the encoder's, all 1,122 bytes, with ONE difference
in the whole stream -- the `id` u16 at `+0x04`, which is the song's table ordinal and correct. The real cause is
section 11.4's stray loop closes, and the lesson is that a hand-rolled offset comparison is not a reading of the
reader.

**AND ONE FALSE LEAD OF MY OWN, RECORDED BEFORE IT COULD BE QUOTED.** I reported to the Lead that `--disasm`
behaves differently with and without a track cap, and it does not: song 19 fails all three ways (no cap, cap 40,
cap 900). What I had done was read `events 712 notes 340 ...` out of the *Tenderness* disassembly and attribute it
to the *dragon* file in the same round. A per-file check settled it in one command; the lesson is the section's
own, that a number is only a measurement if it names the file it came from.

**AND THE ERROR'S COORDINATE SYSTEM, PINNED SO THE NEXT READER DOES NOT HAVE TO RE-DERIVE IT.** The failure comes
from `akao_seq.cpp` line 328:

    return fail<Track>(Code::UnknownOpcode,
                       "track " + N + ": opcode 0x" + hex(op) +
                           " has no established meaning (VGMTrans maps it to EVENT_UNIMPLEMENTED)", cur);

so the printed `(at +0x...)` is `cur`, an index into the sequence the reader was handed, and the `+` is this
project's offset formatting rather than a claim about the image. `cur = 0x10` is sequence byte 0x10, the header's
`FF` track-bits byte -- and the mechanism that put it there is section 11.4's, not a mistyped pointer.

### 11.10 HOLD VS RETRIGGER ON "Ahead on our Way": THE MERGED CAPTURE, TWO INSTRUMENT FAULTS, AND A LEAN

**The merge.** `scratch/ff5/ab/capture_series.py` now records `[frame, voice, srcn, pitch, kon, envx]` — the first
four fields unchanged, so `probe_clean_runs*.py` still reads every older capture. The key-on bit is the `$4C`
latch, which is what makes "one sustained note" separable from "re-keyed at a new pitch". The static negatives
that bound this song (the Lead's, §11.9): **0 dangling holds, 0 unresolved-jump stops, and every one of its 8
programs selects a sample.**

**TWO INSTRUMENT FAULTS, SELF-CAUGHT, RECORDED WITH THEIR NUMBERS:**

1. **Counting SET BITS of the latch gave 1327 key-ons; the correct RISING-EDGE count is 284 — wrong by ~4.7x.**
   The latch's bit persists across samples, so one key-on reads as `4402 4402 4402 4402 ...` four to six times.
   A key-on is the transition from clear to set. (The §9.4 latch-undercount from the other side: there it saw
   28% of ENVX attacks; here it over-reports if you count bits instead of edges.)
2. **`spanSeconds` was NEGATIVE — -69.9 s on a 130 s capture.** It was computed as
   `series[-1][0] - series[0][0]`, but the frame counter **wraps at 4096** and rows are appended eight per
   sample, so the last row can sit a cycle before the first. The span is now the observed wall clock; the frame
   column's unwrapping is the reader's job. **The next person who reaches for that subtraction will find this.**

**The rates** (`probe_pair_rates.py`; capture **130 s** wall clock, our trace window **40 s**):

| voice | key-ons | /s | | track | note-ons | /s | program |
|---|---|---|---|---|---|---|---|
| 0 | 17 | 0.131 | | 1 | 48 | 1.200 | 32 |
| 1 | 42 | 0.323 | | 2 | 36 | 0.900 | 34 |
| 2 | 37 | 0.285 | | 3 | 169 | 4.225 | 34 |
| 3 | 37 | 0.285 | | 4 | 36 | 0.900 | 34 |
| 4 | 13 | 0.100 | | 5 | 82 | 2.050 | 35 |
| 5 | 25 | 0.192 | | 6 | 20 | 0.500 | 36 |
| 6 | 64 | 0.492 | | 7 | 32 | 0.800 | 38 |
| 7 | 49 | 0.377 | | | | | |

**NO PAIR IS LEGAL ON THIS CAPTURE, and that is the coverage answer.** Applying `program == SRCN` strictly — a
voice counts only if EVERY SRCN it holds during the window is one of the track's programs — leaves **all seven
tracks UNPAIRED**, because every voice switches SRCN (voice 1 holds 33 and 35; voice 6 holds 32, 36 and 38; six
voices hold SRCN 34). So the confound is stronger than "34 cannot separate tracks 2/3/4/7": **no voice is owned by
one track for the whole window** — the same ownership problem that retracted the program-3 claim in §9.6.

**What the unpaired rates still support, as an INEQUALITY rather than a ratio.** Granting every voice its own
track — the most generous pairing that could exist — the cartridge's fastest voice runs at **0.492 key-ons/s**
while our slowest track runs at **0.500/s** and our median at **0.900/s**; our melodic tracks run 2.4x, 4.2x and
**8.6x** those rates. **So our note-emission rate is at or above the cartridge's key-on rate for every pair that
could exist, and up to ~9x on the melodic tracks.** That leans toward "we retrigger where the cartridge
sustains" — the "missing strings notes" shape and a fix in the hold classification — **but it is not the
mechanical per-pair verdict the question asks for, and it is not written as one.**

**AND IT IS AN UPPER BOUND, because the sustained share came out at 99.7-100% for every voice.** A latch read
once per sample should not show a track that re-keys 36 times as almost entirely sustained, so the latch is
missing writes (the read is every ~2 ms; a key-on written and cleared between reads is invisible). **284 is a
FLOOR, so every ratio above is an upper bound on our over-retriggering.** The measurement that removes the
caveat uses the ENVX attacks the merged series already carries instead of the latch — a one-line change to the
rate probe — and it is the named next step for this item.

### 11.11 THE ENVX-ATTACK COMPARISON, SPLIT BY TRACK KIND: ONE TRACK OVER-RETRIGGERS AND TWO DO NOT

**The latch's 284 was a floor, and §9.4 predicted exactly how far under it was. Measured now: ENVX rises beat the
latch by 2-7x per voice** (`probe_envx_verdict.py`):

| voice | ENVX attacks | /s | latch edges | /s | longest one-pitch plateau (frames) |
|---|---|---|---|---|---|
| 0 | 116 | 0.892 | 17 | 0.131 | 7685 |
| 1 | 155 | 1.192 | 42 | 0.323 | 816 |
| 2 | 147 | 1.131 | 37 | 0.285 | 549 |
| 3 | 163 | 1.254 | 37 | 0.285 | 1448 |
| 4 | 47 | 0.362 | 13 | 0.100 | 1646 |
| 5 | 174 | 1.338 | 25 | 0.192 | 7685 |
| 6 | 160 | 1.231 | 64 | 0.492 | 6821 |
| 7 | 223 | 1.715 | 50 | 0.385 | 2140 |

**AND THE TRACK KIND MATTERS, so the comparison is split rather than pooled.** Our tracks 2, 4, 6 and 7 emit ONE
key 20-36 times; that is the shape docs/44 gives for a **percussion track**, which issues an `$EA` per hit and
takes its notes from `60 + noteIndex`, so per-hit retriggering there is CORRECT and its rate is not evidence
either way. The user's sentence is about the STRINGS, and those are tracks **1 (keys 60..71), 3 (55..77) and 5
(60..70)**, each with a longest same-key run of **2**.

**The verdict, per melodic track, against the cartridge's fastest voice (1.715 ENVX attacks/s):**

| our track | note-ons/s | ratio vs the fastest voice |
|---|---|---|
| 1 | 1.200 | **0.70 — below it** |
| 5 | 2.050 | **1.20 — within it** |
| 3 | 4.225 | **2.46 — ABOVE it** |

Every cartridge voice runs **0.362..1.715 attacks/s** and our melodic tracks run **1.200..4.225 note-ons/s**, so
the two ranges OVERLAP rather than one dominating: **tracks 1 and 5 are at or below the hardware's fastest voice,
and track 3 is 2.46x above it.** There is no legal voice-to-track pairing on this capture (§11.10), so this is
the inequality form — but it splits rather than generalising, and the honest sentence is: **if any melodic track
over-retriggers it is track 3, not the song.**

**AND NO LONG-HOLD-ACROSS-OUR-RUN was found, which removes the other candidate for this song.** The cartridge's
longest single-pitch plateaus (7685 frames ≈ 128 s on voices 0 and 5) belong to voices whose material contains no
place where our side emits 5-10 same-key notes; and our melodic tracks' longest same-key run is **2**. So the
"one attack followed by a long sustain across a run of our notes" shape does not appear in the material that pairs
with our melodic tracks, and **the hold/tie classification is not the defect for `Ahead on our Way`.**

**What that leaves for the user's sentence, stated as the next measurement rather than a conclusion:** the
attack RATE matches on two of three melodic tracks, so "missing strings notes" is not a note-emission rate
problem song-wide; it is either **track 3's 2.46x** (a fix in that track's hold/tie handling) or **the envelope
SHAPE** — a slow attack on the cartridge against a hard one on ours, which is what "like a legato" describes and
is an ADSR-shape change rather than a note-emission one. The ENVX series already carries what decides it: the
rise time from attack to peak per note on the cartridge against the 8 ms release/attack tables our converter
emits from docs/46.

### 11.12 THE INTRODUCTION WAS BEING DELETED: THE PRE-LOOP NOTE DROP IS REMOVED (FIXED)

**The question §11.5 left open.** The trim dropped every note before a track's loop point, on the reasoning that
a snapshot caught the driver mid-pass so those bytes are the tail of a pass already in progress. What decides it
is a CONTENT test with no addresses in it: take the pre-loop note sequence as (key, duration) pairs and ask
whether it appears as a **contiguous run of the loop body's own sequence**. A tail of the same material must
appear there; material the song otherwise never plays cannot.

**The measurement** (`scratch/ff5/ab/probe_intro_content.cpp`, all 67 snapshots, **135 looping tracks carry
pre-loop notes**):

| | tracks | notes |
|---|---|---|
| pre-loop material CONTINUES the body's own run — dropping them was right | **35** | 286 |
| pre-loop material DOES NOT appear in the body — this is an OPENING | **100** | **2,397** |
| restricted to SUBSTANTIAL pre-loops (>= 8 notes, where a match cannot be coincidence) | **64** | CONTINUES 10 / **DOES NOT 54** |

**54 of the 64 substantial pre-loops are material the loop body never plays.** All the songs the user named are
in that set: `Ahead on our Way` tracks 0/2/4/6 (14/64/16/20 notes), `The Battle` tracks 0/1/2/3/5
(21/28/36/43/10), `Tenderness in the Air` tracks 0/2 (48/62). So the answer is the third of three: **the trim was
right for some tracks and wrong for the substantial ones** — and the condition that separates them is this test.

**AND THE ADDRESS EVIDENCE DOES NOT CONTRADICT REMOVING IT, which is where §11.5's own paragraph had it wrong.**
The live driver moving BELOW the fixture's entry (§11.5) says the FIXTURE'S POSITION is mid-body; it does not say
the song begins there. The walk starts at the fixture's entry, and the material between that entry and the loop
target is the **first-pass content the driver plays before it ever wraps**. Keeping it and putting the `0xC8` at
the loop point is the FF7-model shape: everything before `0xC8` runs once, the loop repeats from it.

**The change.** One edit in `convertFf5SongToFf7`: the pre-loop note drop is gone. The `0xC8`'s placement, the
pre-loop COMMAND emission (which carries the state the loop runs under) and the `0xCA` tail are untouched.

**Consequence, measured through the shipped binary:**
* **`111 Tenderness in the Air`: 340 -> 456 notes** (`--rom ... --snes-song 10 --replace-bank`); `psfinfo
  --disasm` on the export reads **`events 896 notes 456`**, termination `2 at EVENT_END, 6 at a loop point, 0
  unresolved` — the loop is intact.
* Per track: track 0 **39 -> 80** emitted of 98 decoded, track 1 44 -> 51, track 2 **122 -> 183**, track 3 35 ->
  39, track 7 17 -> 26.
* `tests/ff5_walkable_export`: **0 of 67 refused, 0 stray closes, 0 leaked opens** — the decoder round-trip is
  unaffected. `ctest -R 'ff5_|ff4_import|gate_'` **17/17**, and `ff5_convert`/`ff5_decode`'s pinned digests did
  NOT move: they pin corpus properties that the pre-loop region is not part of. **If a digest that WOULD move is
  wanted, the right new pin is the per-song emitted note count** — the Tenderness line above is that number.
* The full ninja run failed once on `tests\snes_library_scope.exe` because another writer's `ctest` held it (the
  documented LNK1104); `akseq-qt.exe`, `akseq_core.lib` and `ff5_convert.exe` all relinked with the change.

**What is NOT claimed.** That all 100 "does not" tracks are openings — a short pre-loop can miss its match by
chance, which is why the >= 8-note cut is reported beside the full count (10 vs 54). And the 35 "continues"
tracks are the ones the old trim was right about, so the guard could be re-added **conditioned on this test**
rather than removed outright; that is a decision left open here rather than taken.

### 11.13 THE OCTAVE ORIGIN: THE FIELD IS LOCATED, THE FIXTURES CARRY IT, AND THE DECODER'S CONSTANT IS NEITHER

**The user's "Victory's Fanfare is the wrong octave", and the decoder's own admission.** `akao_snes_v3.cpp:850`
starts every track at `kFf5OctaveStartDefault`, and its diagnostic says the origin is *assumed*. Every note's key
is `octave * 12 + noteIndex + transpose`, so that constant shifts whole tracks in octave steps — and our song-7
track 0 reaches key **103** where the cartridge's material for that articulation tops out at **83**.

**The field is dp `$003D`, and the driver neither masks nor range-checks it** (`scratch/ff5/ab/probe_octave_driver.py`,
handler bytes read out of the dispatch table at `$182B`):

| command | handler | bytes | effect |
|---|---|---|---|
| `$E4` octave | `$084A` | `D5 3D 00 ... 6F` | `MOV $003D+X,A` — stores the operand |
| `$E5` octave up | `$0840` | `F5 3D 00 BC 2F 04 F5 3D 00 BC D5 3D 00 6F` | load, `INC A`, store |
| `$E6` octave down | `$0846` | `F5 3D 00 BC 2F 04 F5 3D 00 9C D5 3D 00 6F` | load, `DEC A`, store |

**No `AND #$07` and no clamp on that cell anywhere in `$0200`–`$18FF`**, so the hypothesis "the driver wraps or
clamps where our decoder keeps counting" is **refuted for this field** — the driver's arithmetic is the same
unbounded counting ours does.

**What the FIXTURES carry is the missing input, and it is not 6** (`probe_octave_zero.py`, dp `$3D` read out of
every snapshot):

| song | live dp `$3D` |
|---|---|
| `101 Ahead on our Way` | `$05` |
| `108 Victory's Fanfare` | `$04` |
| `111 Tenderness in the Air` | `$05` |
| `107 The Battle` | `$04` |
| **all 68 fixtures** | `$00 x2, $03 x1, $04 x15, $05 x30, $06 x17, $07 x2, $0D x1` |

**64 of 68 sit in 4..7, with 5 the mode and 6 on only 17** — and the state is per-track (`$3D`, `$3F`, ... are the
per-track cells). The decoder's constant 6 is the second most common value, not the representative one.

**The arithmetic, applied to song 7 track 0.** Our emitted keys are **76..103**. At origin 6 they are what we
ship; at the fixture's own value each octave step down moves them 12 semitones:
* origin **5**: 64..91 — one note class above the cartridge's 41..83.
* origin **4** (Victory's live value): **56..83** — and 83 is EXACTLY the cartridge's top for SRCN 32.
**Every candidate origin below 6 removes the `$3FFF` pins**, because the pins exist wherever our key drives the
register past the ceiling and key 94 at origin 4 becomes 82.

**AND ONE SUBTLETY THAT MUST BE HANDLED BEFORE THE CHANGE LANDS.** The live `$3D` is the value at SNAPSHOT time,
after the pass was already running, while the walk begins at the track's entry. So the entry origin is
`live − (net $E5/$E6 the source applies before its first note)` — for Victory track 0 that is `$04 + 1 = $05`,
not `$04`.

**THE CHANGE IS LANDED, and the per-track cell is `$3D + 2t`.** `decodeFf5SpcSong` now reads each track's own
cell — the same stride the file already uses for `srcnDp` at `$5C + 2t + 1` — and subtracts the net `$E5`/`$E6`
the source applies up to the first note. **Out-of-band cells are NOT guessed at:** the two `$00` fixtures and the
one `$0D` are outside the observed 3..7 band, so for those the constant stays and the song is NAMED in the
decode diagnostics; a `$0D` origin is not an octave the driver's own range uses and inventing one silently would
be the same class of error as assuming 6.

**THE ACCEPTANCE MEASUREMENTS, in the order the task set:**

| # | measure | before | after |
|---|---|---|---|
| 1 | **`108 Victory's Fanfare`, track 1's material vs the cartridge's 41..83** | top key **103**, `$3FFF` pins | top key **86**, **0 notes above the register ceiling** |
| 2 | **corpus notes whose register exceeds `$3FFF`** | **1,447** (the task's own count) | **70, in 3 songs** (`Royal Palace` 2, `Nostalgia` 20, `Intension of the Earth` 48) |
| 3 | pinned test digests | `218 The Silent Beyond` `0x4B2D264C23787154`, `101 Ahead on our Way` `0xD05D91AAC1F00E69` | **re-pinned**: `0x6578F9D3E9E3EEC4`, `0x6176AD1480A8C169` — both recorded in `tests/ff5_decode.cpp` with the reason, and the track-start addresses unchanged |
| 3b | note counts (must NOT move) | Tenderness 456, Victory 291 | **456 and 291, unchanged** — the octave does not leak into note emission |
| 4 | `tests/ff5_walkable_export` / full suite | — | **0 of 67 refused, 5 checks 0 failures**; `ctest --test-dir build-ui` **70/70** |
| 5 | the artifact the user plays: `--rom … --snes-song 7 --replace-bank --export-psf` | track-1 keys 53..96 | **`psfinfo --voice-trace` track-1 keys 53..63** (`events 536 notes 291`), i.e. the material moved into the register the hardware can actually play |

**What this does NOT claim.** That the remaining 70 above-ceiling notes in 3 songs are correct — they are now the
only ones left, they are a separate question from the origin, and they are the natural next measurement for this
line. And the origin is read from the fixture's live cell, so a song whose pass had advanced between the entry
and the capture is approximated by the subtraction rather than exactly reconstructed; the two `$00` songs and the
`$0D` song are named in the diagnostics for exactly that reason.

### 11.14 THE 70-NOTE RESIDUE: THREE CAUSES, AND TWO OF THEM ARE THE SONG

**The measurement** (`scratch/ff5/ab/probe_ceiling_residue.cpp`): for every note whose pitch register exceeds
`0x3FFF`, reconstruct the octave state from the source's own commands in stream order, attribute the note to the
last command before it, and report that command. The residue is **not one cause**:

| song | notes | track | the command that put the octave there |
|---|---|---|---|
| `20 Royal Palace` | 2 | 1 | **`$E4` operand 14 at tick 170** — an explicit absolute octave in the SOURCE; keys 169/173 follow |
| `23 Nostalgia` | 20 | 7 | **`$E5` bumps only, 36 before the first offending note**, no `$E4` at all — keys 94/94/97/94 |
| `46 Intension of the Earth` | 48 | 1 | **`$E5` bumps only, 22 before the first offending note** — keys 95, 98, 102, 107 |

**The verdict is a finding about the SONGS, not a decoder defect.** The driver's `$E5`/`$E6` handlers are
`INC`/`DEC` on the octave cell with **no mask and no range check** (§11.13), and these two songs issue dozens of
`$E5` bumps without an `$E4` to re-establish a base, so the octave the driver itself would hold at those notes is
8 or higher — above the eight classes the pitch path's `2^(octave−4)` shift and the register ceiling can express.
The register these keys need is 16384 and up where the S-DSP tops out at `0x3FFF`, so **the cartridge is asking
for a pitch the hardware cannot produce** — what an unchecked counter in the driver does, not something the
decoder misread. The keys are `octave * 12 + noteIndex + transpose`, so keys 169 and 173 are that arithmetic on
an `$E4` operand the source really contains.

**What is closed and what is not.** Closed: the octave-origin defect (§11.13), 1,447 notes down to 70, with each
of the 70 explained by the command that caused it. NOT closed at that point, and a separate item: whether the
converter should CLAMP those 70 keys before emitting.

**THE CEILING IS 191, DERIVED FROM THE FORMAT AND NOT FROM A CONVENTION — and a 127 clamp I briefly landed was
WRONG and is retracted here.** I had taken 127 from MIDI's range, and the `127` strings I matched in the sibling
driver are about **LFO depth** (`kFf6DepthFullScale = 128`), not note keys. The target's own decoder says
otherwise (`akao_seq.cpp`):
* a note key is spelled `octave * 12 + (op / 11)`;
* `case 0xA5: octave = e.operand & 0x0F;` (and `0xA6`/`0xA7` are `(octave ± 1) & 0x0F`) — the octave field is
  **four bits, 0..15**;
* the note opcodes top out at `0xD1`, i.e. `op / 11 = 13`.
So `15 * 12 + 13 = 193` is the largest faithful key and **191 is the practical ceiling** — the same number FF6's
converter clamps to (`kFf6Ff7KeyMax = 191`, `"note key clamped to FF7's 191 ceiling"`) and the same one
`akao_snes_v1.cpp` uses. **`Royal Palace`'s keys 169 and 173 ARE representable**, so folding them would have
discarded pitch the target can carry.

**MEASURED AT THE CORRECTED CEILING** (`scratch/ff5/ab/probe_clamp_effect.cpp`, the converter's own output):
* **corpus: 136,177 emitted notes, 0 folded, in 0 songs.**
* **`20 Royal Palace`: 60 emitted notes, max key 173** — the `$E4 14` pair is emitted at the source's own keys.
**So the guard is in place and fires on NOTHING in this corpus**, which is the better outcome: the source's
over-ceiling notes are still spellable, and the S-DSP's `0x3FFF` limit stays a PLAYBACK limit rather than
becoming a conversion fold. The residue's **70** (a register/playback limit) and this **0** (a spelling limit)
are different quantities, kept separate deliberately: **136,177 of 148,877 decoded notes reach the emitted
stream** (the difference is rests and the index-12/13 classes, which are not `Note` events), so the two counts
could never be the same number and are not presented as if they were.

**VERIFIED:** `ctest --test-dir build-ui` **70/70**, `tests/ff5_walkable_export` **0 of 67 refused, 5 checks 0
failures**. No digest moved at 191 — the clamp fires on nothing — and the `Royal Palace` line above is the
positive evidence that the ceiling is measured rather than assumed: at 127 the same probe reported 2 folded, at
191 it reports 0, so the probe distinguishes the two ceilings.

### 11.15 `$E9` TUNING: THE REASON IS STRUCTURAL, AND THE DETUNE IT LEAVES IS QUANTIFIED

**The handler, read from the dispatch table** (`scratch/ff5/ab/probe_tuning_addend.py`): `$E9`'s handler is
**`$0A42`** and its only store is **`MOV $FB40+X,A`** — a 2-byte per-track cell, the same stride `$EA` uses for
`$FB20`/`$FB21`. The pitch law (§6) is

```
pitch = pitchTable[semitone] * (FB20 + FB40) * 2^(octave − 4)
```

**WHY IT CANNOT BE A FIXED FF7 `0xD8` VALUE.** The addend is an ADDEND: it is summed with the per-program tuning
and the SUM multiplies the table, so one unit changes the multiplier by a ratio to the running total rather than
by a constant. FF6's `$DB` conversion is a measured **0.293 cents/unit**, a fixed weight, so the two are not the
same kind of quantity — and that contrast IS the finding. Two structural facts make it more than a formality:

* the tuning table at **`$1A00` is identical in all 68 fixtures** — `A0 E0` in entries 0–3 and 5–7, and **entry 4
  is zero** (the unpopulated slot §6 records);
* but **`$FB20`/`$FB21` is a RUNTIME cell** carrying whatever `$EA` set at snapshot time (`$60FC`, `$00FE`,
  `$90E0`, `$A0E0`, `$0000` ...), while **`$FB40`/`$FB41` is LOW-BYTE-ONLY in every observed sample**. The addend
  is a small integer added to a runtime-scaled tuning, which is exactly why its weight moves.

**WHAT THE DROP COSTS, MEASURED PER SITE** (`scratch/ff5/ab/probe_e9_sites.cpp`, the corpus's own `$E9` events
with each track's live `$FB20` from its fixture):

| song | sites | operands | detune left on the table |
|---|---|---|---|
| `102 A Presentiment` | 7 | 1, 2, 2, 0, 0, 3, 0, 0 | **+0.047 cents each** |
| `114 Cursed Earths` | 1 | 2 | +0.047 cents |
| `209 Waltz Suomi` | 4 | 56, 56, 56, 4 | +0.047 cents each |
| **`212 The Book of Sealings`** | 1 | 2 | **+701.955 cents** (`$FB20 = $0000`) |

**14 sites across 4 songs, +702.562 cents in total — and ONE site is 701.955 of it.** The near-unity figure is the
state where `$FB20 = $90E0` (37088) holds, which is every site's state in three of the four songs; the outlier is
`The Book of Sealings` track 4, where the per-program tuning is ZERO and the addend is consequently the entire
multiplier — a whole tritone of detune from an operand of **2**. **That single site is the strongest justification
for refusing a constant: a fixed weight taken from the common case (+0.047 cents/unit) would have encoded roughly
0.1 cents where the cartridge applies 702.** The site count here is the walk's, so it is **14** rather than the 10
the source-opcode census reported; the difference is stated rather than smoothed.

**THE DECISION, and the sentence to carry:** `$E9` stays **UNCONVERTED — not dropped for lack of a reason, but
because its weight is a function of a runtime tuning cell, and the corpus itself contains the disproof of any
constant** (the 702-cent site). A faithful conversion would need per-site evaluation of `$FB20` during the walk;
that is not built, and the cost of the omission is the table above.

**AND THE LARGE WEIGHT SITS ON A TRACK THAT IS NOT SOUNDING AT THE SNAPSHOT** (`probe_bookofsealings.py`, the
fixture's own DSP block at ARAM `$10100`, one byte along per §2.4):

* `212 The Book of Sealings` **voice 4** — the voice whose SRCN `$24` is track 4's `srcnDp` `$04` — holds
  **VOL_L `$1C` / VOL_R `$10`**, so it is not volume-muted, but **ENVX `$00`**: the envelope is at zero, i.e. the
  voice is not sounding at snapshot time. **Voice 5 is the only one with a non-zero ENVX (`$4B`)**; voices 0–4
  and 6–7 all read `$00`.
* its per-track octave cell reads **`$C0`**, outside the field's own 3..7 band, so it is a stale/garbage cell at
  this snapshot rather than a position the driver would play from.
* `$FB40`/`$FB41` = `$3200` for that track, `$FB20` = `$0000`.

**SO THE HONEST SENTENCE IS THE SHARPER ONE:** the only large weight in the corpus belongs to a track whose
tuning base is zero **and whose voice is not sounding in the fixture**, so **the audible loss from dropping `$E9`
is the 12 common sites at +0.047 cents each — about 0.56 cents in total.** The 702-cent figure remains the proof
that no constant can be justified (the arithmetic is real and the `$FB20 = $0000` state exists), but it is not
audible material at this snapshot, and both halves are stated rather than one being used to carry the argument.

### 11.16 THE "LEGATO" HALF: THE CARTRIDGE'S OWN RISE TIMES

**The user's phrase** — "bending the note a quarter note after it starts like a legato" — is what a SLOW ATTACK
sounds like, so this measures the cartridge's own attack shape from the merged DSP series' `envx` field
(`scratch/ff5/ab/probe_envx_rise.py`, capture `cart_series_ahead_kon.json`, 252,116 voice samples):

| | rise frames | in ms |
|---|---|---|
| all voices (n=46 rise runs) | min **21**, q25 **39**, median **40**, q75 **53**, max **12,210** | **349 .. 203,166 ms**, median **666 ms** |
| per voice, medians | v0 722, v1 405, v2 21, v3 21, v4 10,272, v5 177, v6 34, v7 39 | |

**The distribution is BIMODAL and the tight cluster is the interesting part: q25..q75 is 39..53 frames — about
649 to 882 ms — i.e. the cartridge's typical voice takes two thirds of a second to climb from its attack to its
envelope peak.** The long tail (10,272 and 12,210 frames) is a different effect: an ENVX that keeps rising for
minutes is a sustained envelope under modulation, not an attack, and it is reported rather than averaged away. So
the answer to "is this an ADSR shape" is: **the cartridge's typical attack is slow — of the order of 650 ms —
which is exactly what "like a legato" describes, and it is an ENVELOPE property rather than a note-stream one.**

**COVERAGE, and it is the confound that has bitten this line twice.** The capture exercised **SRCNs 32/33/34/36/39**
across the voices, and **no voice holds only one SRCN** (voice 0 holds 32, 34 and 39; voice 1 holds 33 and 36;
voice 2 holds 33 and 34), so **no voice-to-track pairing is legal on this capture** — the same §9.6/§11.10
ownership confound. **The rise-time distribution is therefore a property of the CARTRIDGE'S VOICES as a set, not
of a named melodic track**, and the melodic-track comparison (track 3's 2.46x over-retriggering, tracks 1 and 5
at or below the hardware) stays on the rate side where it was measured.

**WHAT THIS DOES AND DOES NOT SETTLE.** It establishes that the cartridge's attacks are slow (median ~40 frames /
666 ms) and that this is the envelope rather than the note stream, which is the shape of the user's complaint. It
does NOT yet compare that distribution against the ADSR values our converter emits through docs/46 — that
comparison needs the emitted ADSR read out of an export and paired to these voices, which the ownership confound
prevents on THIS capture. The measurement that closes it is a capture where one voice's material can be matched to
one track by count and contour, or an export-side read of the ADSR our converter writes for the song whose voice
this is; both are named here rather than assumed.

**CORRECTED: THE CARTRIDGE'S ATTACK IS INSTANT, AND THE ~666 ms CLIMB ABOVE IS NOT AN ATTACK.** The comparison was
then run export-side, and it retracts this section's own sentence (`probe_adsr_table.py`, `probe_adsr_rise.cpp`):

| what | value |
|---|---|
| `$1AC0`, the per-patch ADSR table (all 68 fixtures) | slots 0–8 = `ADSR1 $FF`, `ADSR2 $E0/$E1/$EC/$F2/$F0` → **AR 15 (INSTANT)**, DR 7, SL 7; slot 9 = `$0000` (unused) |
| `$1A80`, the driver's default envelope | `ADSR1 $FF ADSR2 $E0` → **AR 15 (INSTANT)** |
| what our converter emits (`--snes-song 0`) | `AdsrAttack op AD $41` — **`kFf5AttackRateToFf7[15] = 65`**, the table's own row for AR 15 — plus `B0 $08 $0F` and `B1 $7F/$4A/$2E` tracking each slot's SR |

**So the conversion is faithful and the cartridge's instrument envelopes are instantaneous by design.** A voice
with AR 15 cannot spend 666 ms climbing as part of its ATTACK, so the ENVX rises measured above are a
**modulation effect** (pitch modulation dragging the envelope reading, or the rising-edge rule catching a
modulated sustain), not the attack. **The corrected statement: the attack is instant, so "bending the note a
quarter note after it starts like a legato" is NOT the attack shape** — and no code changed, because nothing
measured here is wrong in the converter; only this section's sentence was.

**WHERE THE PHRASE POINTS NOW.** With the envelope excluded and the note stream measured (§11.11: track 3 the
only over-retriggerer at 2.46×, tracks 1 and 5 at or below the hardware), the remaining candidate is the
**pitch-modulation family**: `$D6 PitchSlide` (715 sites / 14 songs, emitted) and `$D7 VibratoOn` (134 sites,
delay operands 4..64, emitted verbatim). A vibrato delay of one quarter note at 141 BPM is ≈0.43 s ≈ 26 frames,
inside our emitted range — so whether ours ARRIVES at the right time under a different tempo is the measurable
question, and its unit is §11.17.

### 11.17 THE FADE LENGTH AND THE VIBRATO DELAY: ONE ROUTINE FAMILY, ONE OPEN UNIT

**The counters, from the handlers** (`probe_d7_site.py`; handler addresses resolved through the dispatch tables):

| command | handler | operands | counter cells it writes |
|---|---|---|---|
| `$D3` volume fade | `$06AE` | 2 (length, target) | `$0034`/`$0035` (the length), `$FA80+X` |
| `$D5` pan fade | `$073C` | 2 | `$0034`/`$0035`, `$FA81+X` |
| `$D6` pitch slide | `$0778` | 2 | `$FAC1+X`, `$0120+X`, `$FB61+X` |
| `$D7` vibrato | `$07B7` | 3 (delay, rate, depth) | `$0160+X` (delay), `$FAA0+X`/`$FAE0+X`, `$0121+X` |

**AND THEY SHARE A ROUTINE FAMILY.** The fade counter `$FA80` is read by the stepper at **`$0A62`** (the address
§11.8 and §5.3.1 name), whose call sites are `$0362`/`$03DD` inside the routine entered at **`$0304`** — the tempo
arithmetic of §7.3g, whose ONLY reference in the image is a `CALL` from `$02C5`. The vibrato delay `$0160` is read
at **`$045F`/`$1484`** and written at `$07B7`/`$1639`, the same per-track update family. **So both counters are
advanced on the tick-side routine, not on the per-frame mixer path** — the Lead's first question, answered from
the call sites rather than from a convention (and §11.8 already recorded the same conclusion for the fade stepper).

**WHAT IT STILL NEEDED — AND THE POLL HAS NOW BEEN RUN, PRODUCING A THIRD ANSWER.** The MCP has **no
write-watchpoint** (ff6 enumerated the verbs: `read_memory`, `write_memory`, `step_frame`, `get_state`,
`register_writes`, `list_voices`, `take_screenshot`), so the measurement was taken by POLLING at **3,148 Hz** —
52x the fastest hypothesis, so no decrement can hide (`scratch/ff5/ab/poll_fade_counter.py`, one connection, the
frame counter read every poll):

| fixture | frames/s measured | per-track pair `$003C`/`$003E` | handler's length cell `$0034`/`$0035` |
|---|---|---|---|
| `107 The Battle` (162 BPM) | 60.08 | **67.4 changes/s = 1.12/frame** | flips `0 -> operand -> 0` within ONE poll |
| `111 Tenderness` (78 BPM) | 60.08 | **92.2 changes/s = 1.54/frame** | 430/504 runs, **0 of them stepping 1 per poll** |

**CORRECTED: THE "FRAME RATE" CONCLUSION IS WITHDRAWN — the two rates below fit NEITHER hypothesis, as the Lead
caught.** My ticks-per-second figures came from the exported tempo (`BPM * 48 / 60`), not from the driver, and
that was the error: measuring the driver's own ticks directly changes the answer.

**THE TICK REFERENCE, MEASURED FROM THE DRIVER'S OWN `$7E` CARRIES** (`probe_tick_reference.py` over the same
captures; `$7E` is added to every pass and a carry IS a sequencer tick):

| fixture | per-track pair `$003C`/`$003E` | **`$7E` carries = ticks/s** | frames/s | "by the exported tempo" |
|---|---|---|---|---|
| `107 The Battle` | 67.4/s | **67.1/s** | 60.08 | 130.2/s |
| `111 Tenderness` | 92.2/s | **87.3/s** | 60.08 | 62.5/s |

**So the per-track counter is TICK-DRIVEN, not frame-driven: 67.4 against a measured 67.1 at The Battle (0.4%),
and 92.2 against a measured 87.3 at Tenderness (5.6%)** — and it is nowhere near the 60/s a frame counter would
give at either tempo. **The tick hypothesis is therefore CONFIRMED by the reference rate, not refuted**: the 130/s
I compared against was wrong because it assumed the exported tempo IS the driver's tick rate.

**AND THAT IS A FLAG, NOT A DEFECT — and the reason is the shape of the three ratios.** Add the third song:

| song | exported BPM | ticks/s the tempo implies | ticks/s MEASURED | ratio |
|---|---|---|---|---|
| `107 The Battle` | 162.76 | 130.2 | **67.1** | **0.52x** |
| `111 Tenderness` | 78.13 | 62.5 | **87.3** | **1.40x** |
| `106 Fate in Haze` | 113.9 | 91.1 | **99.2** | **1.09x** |

**Three ratios sharing no common factor is exactly what an UNCONFOUNDED comparison would not produce.** The
exported BPM comes from the sequence's tempo EVENTS while the measured rate comes from the driver's LIVE STATE at
snapshot time — two different points in time — so a song that changes tempo can give any ratio across that gap.
**The confound check itself was inconclusive because the CELLS WERE NOT ESTABLISHED:** reading `$9C`/`$9D` as a
16-bit period gave `$0080` = 128 -> 0.60 BPM -> a **208x** ratio, which is a wrong cell rather than a driver
behaviour (`$9C` is the constant being sign-flipped in `MOV A,$9C / EOR #$80 / MOV Y,$7D / MUL`). **So no tempo
claim is made, and the flag carries "the cells were not established".**

**THE CODE READ THAT CLOSES IT, and it is one site:** the tick arithmetic at **`$031D`** shows the accumulator's
update in the `LDA $7D / ADC A,$7E+X` family (`84 7E` / `C4 7E` at `$031D`/`$031F`), so the increment comes from
**`$7D`** — the live tempo operand, which held **`$73`** on `106 Fate in Haze`. The next step is to read what `X`
is at that site and compare **`256 / increment` passes-per-tick against the measured carry interval in passes**,
with no BPM arithmetic at all.

**WHAT THAT MEANS FOR THE RAISED UNITS: the fade length and the vibrato delay are in TICKS (the counter is
tick-driven and we emit both verbatim into tick-counted opcodes), so their EMISSION UNIT is right and is now
established by measurement rather than by convention.** The tempo flag above is separate, affects every song
equally, and is not specific to fades.


**AND THE LARGE-OPERAND TRACE GAVE THE THIRD ANSWER, SO NO CONVERSION IS BUILT.** On Tenderness, whose `$D3`
operands run to 196, the length cell's longest non-zero runs **hold a CONSTANT value** (`6 -> 6` for 51 polls,
`14 -> 14` for 49) or move with no per-poll step (`6 -> 4` over 107 polls, `6 -> 2` over 51): **0 of 430 runs step
once per poll.** So the fade length is **not decremented as a visible per-poll countdown at all**; the `$FA80`
target cells stayed static in both windows (no fade fired), and the decrementing counter in the region is the
per-track state pair at 1.12-1.54 steps per frame rather than 1.00.

**CONCLUSION, as the honest bound it is: the UNIT IS NOT ESTABLISHED and the frames->ticks conversion is NOT
built.** Established: (a) the counters advance at frame-rate rather than tick-rate, refuting the tick hypothesis;
(b) the fade length is not a simple decrementing counter, so the unit question is about a **step accumulator**
rather than a countdown — the same design §5.3.1 describes for the fade ramp, where the step is computed once and
accumulated; (c) a frames->ticks scaling would therefore be a change of the wrong SHAPE, and applying it would be
guessing at a mechanism this measurement shows is not there. **The fade `length` unit and the vibrato delay unit
stay RAISED with these numbers attached** — and the measurement that would close them without needing the unit is
the user-visible one: the fade's own DURATION in milliseconds in the exported artifact against the cartridge's,
since a duration is observable whether or not the counter is a countdown.

**THE DURATION TEST WAS THEN ATTEMPTED ON BOTH SIDES, AND THE CARTRIDGE SIDE CLOSES AS "NOT OBSERVABLE IN THESE
FIXTURES" WITH A MEASURED REASON.**

**File side, measured** (`probe_fade_duration.py` + the disassembly; `ms = length * 60000 / (BPM * 48)`,
`BPM = period * 0.0046512016`):

| export | fades | length | duration |
|---|---|---|---|
| `song003` (`104 Hurry! Hurry!`) | 24 `AB` | 96 | **180.0 ms** |
| `song005` (`106 Fate in Haze`) | 15 `A9` + 1 `AB` | 192 | **176.1 ms** |
| `song033` | 16 `AB` | 192 | **220.3 ms** |

and the factor that makes any length checkable: **1 tick = 7.6800 ms at 162.76 BPM and 15.9990 ms at 78.13 BPM —
a 2.08x difference for the same operand**, which is the tempo-dependence the complaint shows.

**The screen, and it corrected an earlier conclusion** (`screen_fade_reach.py`, all 67 exports, no cartridge
time): **24 exports carry fades and 22 have their FIRST fade at tick 0** — `song001/002/003/005/007/013/018/022/
028/034/040/044/045/049/051/054/055/056/057`, plus `song047` at 24 and `song026` at 48. Only `song033` (4416) and
`song036` (6144) are out of reach of the snapshot's pass. So the earlier "the fixture's loop does not reach the
fades" was **wrong for 22 songs**.

**AND THE INSTRUMENT FAULT THAT EARLIER NULL HID: a PAN fade moves `VOL_L` and `VOL_R` in OPPOSITE directions, so
it is INVISIBLE to a detector watching their SUM.** The first 70 s poll ran on `104 Hurry! Hurry!`, whose first
event is a **`PanFade` length 96**, and watched `VOL_L + VOL_R` — the one quantity a pan fade does not change. The
"no fade fired" bound was about the wrong AXIS, not about the cartridge. **The rule from here: trace `VOL_L` and
`VOL_R` separately; same direction = volume/expression fade, opposite = pan fade.**

**The cartridge side, five windows at ~4.2 kHz, 0 errors:**
```
107 The Battle   25 s  3,148 Hz   $FA80 static; no length countdown (constant holds 49-51 polls)
111 Tenderness   25 s  3,148 Hz   $FA80 static; 0 of 430 runs stepping once per poll
104 Hurry! Hurry! 30 s 4,210 Hz   modulation pairs only; $FA80 static
104 Hurry! Hurry! 40 s 4,104 Hz   same
106 Fate in Haze  35 s 4,387 Hz   $FA80 static; voice 4: 44->0 over 4061.8 ms, 0->33 over 216.9 ms,
                                  33->11 over 216.2 ms, 11->33 over 200.5 ms
106 Fate in Haze  35 s 4,155 Hz   EVERY per-channel ramp REVERSES: voice 7 VOL_L 38->22 over 365.2 ms and
                                  back, repeatedly, at 350-1066 ms
```
**VERDICT — the rule applied mechanically: a ramp that is same-channel, monotone and RESTS at its target is the
fade; a ramp that reverses is modulation. EVERY captured ramp reverses (none rests), and `$FA80` was static in all
five windows.** So:

> **The cartridge's fade duration is NOT OBSERVABLE in these fixtures, and the fade length unit stays RAISED.**

**The `216.9 ms` candidate is recorded as a COINCIDENCE with its numbers:** it is against our emitted **176.1 ms**
(ratio 1.23) — inside no tolerance defensible from one sample — and the same voice then reverses to 11 rather than
resting at a target, which a fade does not do. It is not the comparison; it is a one-sample coincidence logged so
nobody re-derives it.

**The vibrato delay keeps its own fixture gap:** `$0160` was unchanged in every window, so no `$D7` fired and its
arrival time is not available from this data.

**WHAT THIS LEAVES AS THE RECORD, so the next session starts from knowledge rather than a 70-second null:** the
file-side durations and the 2.08x tempo factor; the 22-of-24 reachable-fade screen; the pan/volume axis rule; the
frame-rate refutation of ticks (67.4/s measured against 130/s predicted at The Battle); the step-accumulator
finding (the length is not a countdown); the 216.9 ms coincidence; and the two closed-by-measurement halves of
§11.16.

### 11.18 FIXTURE KNOWLEDGE: THE DISJOINT SONG LIST, AND WHY `Ahead on our Way` KEEPS FAILING COVERAGE

**THE SCREEN** (`scratch/ff5/ab/probe_disjoint_screen.cpp`, all 67 songs; melodic = a track with more than two
distinct keys, percussion-class = the one-key repeated streams, compared by each track's `srcnDp`):

> **40 songs have BOTH classes, and 25 of them are DISJOINT** — the melodic and percussion program sets share
> nothing — so a cartridge voice holding only a melodic program can be told apart from a percussion voice.

Named members with their sets: `106 Fate in Haze` {32,33,34} / {36} · `108 Victory's Fanfare` {32,33,36} /
{34,35} · `107 The Battle` {32,33,34,35} / {36,37} · `103 Hurry! Hurry!` {32,33,39,40} / {36,38,41} ·
`119 The Dragon Spreads its Wings` {32,33,35} / {34,36,37} · `131 Music Box` {32} / {34,35} · `137 Unknown Lands`
{32,33,34,35,36} / {37} · `140 Beyond the Deep Blue Sea` {32,33,34} / {37} · `143 Go Go Boco!` {32,33,35,38} /
{36} · and 16 more. **This list is the certified set for any future melodic-versus-percussion comparison.**

**AND `101 Ahead on our Way` IS AN OVERLAP SONG — melodic programs {32, 34} and percussion uses 34 as well — WHICH
IS WHY THREE OF THIS ROUND'S MEASUREMENTS ON IT CAME OUT WITH COVERAGE PROBLEMS:**

1. §11.10's hold-vs-retrigger pairing found **no legal voice-to-track pair** (every voice switched SRCN);
2. §11.15's melodic-restricted note count returned **0 of 284 key-ons**, because every voice held SRCN 34 and that
   program is shared by both classes;
3. the fade-axis work found the same 8-of-8 disqualification on that fixture's voices.

**The rule for the next session: before running any melodic-versus-percussion comparison, check the song against
this list.** An overlap song cannot support the test, and running one there produces a vacuous result that looks
like a finding until its coverage is checked — the same ownership confound in its fifth form, and the first one the
screen PREDICTED rather than discovered after the fact.

### 11.19 THE PER-PROGRAM REDISTRIBUTION, AND THE INSTRUMENT THE PER-EVENT DIFF IS MISSING

**THE RATE RATIOS ARE THE FINDING, and they are the closest thing to a mechanism the user's "missing notes" has
produced** (`106 Fate in Haze`, a DISJOINT song per §11.18; cartridge key-ons in a KON-gated 30 s window —
**10,523 Hz**, 315,683 polls — against our export's notes over the same 30 s):

| program | cartridge key-ons (voices) | our notes in 30 s | ratio ours/cartridge |
|---|---|---|---|
| 32 | 144 (voices 2, 3) | 56 | **0.39** |
| 33 | 133 (voices 0, 1) | 407 -> **171 in the first 30 s** | **3.06 -> ~1.3 on the windowed count** |
| 34 | 128 (voice 4) | 75 (tracks 3+4+5+7) | **0.59** |
| melodic total | 405 = 13.50/s | 262 = 8.73/s | 0.65 |

**Our export is SHORT on programs 32 and 34 and LONG on 33 — a per-program REDISTRIBUTION, not a uniform loss.**
An export that dropped notes systemically would be short on every program; this one is not. **So "missing strings
notes" is a per-program statement, and the short programs (32, 34) are where it would be true if it is true
anywhere.** (The program-33 row carries two figures because the group rate uses the whole export while the
windowed count uses the first 30 s; both are shown rather than one being chosen.)

**THE PER-EVENT BUCKETS ARE INDICATIVE ONLY, and the bound is part of the result** (`probe_buckets.py`; voice 0's
66 onsets against our track 2 within 2 ticks, aligned at the offset that maximises matches):

```
best offset -800 ms, with only 21 of 66 cartridge onsets aligning at all
BUCKETS: matched 3 | cartridge-only 45 | OURS-ONLY 150 | pitch-mismatched 18
```

**The 150 must NOT be read as a defect count**: a best offset where only a third of the onsets align means the two
sides are **not on a shared grid**, so the buckets are indicative rather than definitive. **And the 18
pitch-mismatches are alignment artefacts, not a tuning finding** — they pair `$17C8` (key 76.6) against our key 58,
`$152E` (74.6) against 54, `$11D0` (71.6) against 46, scattering 12–25 semitones; a real tuning defect shows a
CONSTANT offset, so this is the nearest-in-time pairing grabbing the wrong onsets.

**THE HALF-TICK CORRECTION, which changes every millisecond figure derived from that grid: one tick at 113.93 BPM
is 10.972 ms, not 5.486.** The earlier figure was the half-tick; any ms value computed from it before this section
is a factor of two out.

**THE ONE OPEN THREAD, written as an instrument rather than a to-do: a SHARED-GRID comparison.** The fixtures'
snapshots begin MID-PASS while our exports begin at tick 0, so "gated on the first note" does NOT put the two sides
at the same musical point — which is exactly what the −800 ms offset and the 21/66 alignment measure. **Establishing
the passage offset by CONTENT — a distinctive pitch run, or a long sustained note matched between the two series —
is the instrument the per-event question is missing**, and until it exists any per-event diff is a weak alignment
wearing a count. Naming it is the deliverable here.

### 11.20 THE PLAYBACK-TEMPO THREAD: FINAL STATE

**THE MODEL, read from the driver rather than assumed.** The tick arithmetic is at **`$0304`**, whose only reference
is a `CALL` from **`$02C5`**, and the add itself is **`$0311` / `ADC A,$7D+X`** — a per-track add of the live tempo
operand `$7D` into the accumulator `$7E`. (An earlier report of `$031D` / `$7E` was wrong on BOTH the address and
the operand and stood for two turns; `$9C` is the sign-flip source in `MOV A,$9C / EOR #$80 / MOV Y,$7D / MUL`.)
The validated interpreter's table (`scratch/ff5/trace/spc700run.py`, 256-entry `OPCODE_TABLE`) decodes the loop:
**back-edge `$02E4` → `$02D7`, `INC X` twice (the 2-byte track stride), body calling the per-track routine
`$0B43`**, with the bound held in **state cells (`dp $BF` under `ASL`, `dp $02` under `LSR`/`BCC`) rather than a
counter** — so the iterations per pass are the ENABLED-TRACK MASK, not a constant.

**THE MEASUREMENTS** (all from RPC polling of ARAM, one connection per window; `$7E` carries were counted directly):

| song | window | `$7D` at carries | weighted popcount of `$BF` at carries | adds/carry `= 256/$7D` | carries/s | derived tick rate | our export implies | `D` |
|---|---|---|---|---|---|---|---|---|
| `107 The Battle` | 25 s | 44..78 | **0.98** | 5.23 | 42.4 | 226.6/s | 130.2/s | **0.57** |
| `106 Fate in Haze` | 25 s | 150 | **0.98** | 1.71 | 96.2 | 167.7/s | 91.1/s | **0.54** |
| `107 The Battle` | **90 s** | **78 dominant** | **0.98** | 3.28 | 60.3 | 201.9/s | 130.2/s | **0.64** |

**THE WEIGHTED POPCOUNT IS THE TERM THAT MATTERS, and taking it rather than the cell's mean killed a 7.5x span**:
`$BF` takes nine values in every window, but at the moment of a CARRY it is essentially one enabled track
(**0.98 in all three windows**), so the earlier 27.6-to-208 ticks/s range was an artifact of an unweighted mean.

**AND THE RESULT IS `D` = 0.57 / 0.54 / 0.64 — a shared factor near 0.55-0.65, i.e. within 5-18% rather than
exactly.** The spread tracks WHICH `$7D` section the window caught (`$7D` = **78 dominant over 90 s**, 44 over a 25 s
section of the same song, and 150 for Fate in Haze), which is the same-window requirement showing up as a
measurement rather than a caveat.

**A WITHDRAWAL, logged as the recurring error class: `carries/exported` = 0.326 (The Battle) vs 1.06 (Fate) was
read as a song-dependent disagreement and IS NOT.** It divides carries by exported ticks while omitting the
`256/$7D` term that the model says governs carries — comparing two quantities the model explicitly separates.
**That is the same class this section records at §11.4, §11.5, §11.10, §11.15 and §11.18: a ratio whose two sides
measure different things.** The model-aware reading (`D`) is the one that counts.

**THE LOOP-PERIOD DISCRIMINATOR AND ITS NULL.** To decide between the two candidates below without any driver model,
the captures' own series were autocorrelated (lags to 0.9 × window): the **90 s** `$7D`/`$BF`/`$7E` series on
The Battle, plus the 25 s ones. **Every series is dominated by a ~1 s timescale (correlations 0.72-0.80), which is
the system's own beat, not a musical pass.** `$BF` shows a peak at **31.98 s — within 3.4% of our 33.12 s pass — at
a correlation of 0.034, the same order as its noise peaks (0.034 at 1.40 s, 0.025 at 12.59 s).** **It is explicitly
NOT claimed**: a correlation indistinguishable from noise that happens to land near a prediction is the coincidence
this document has retracted twice (§11.5, §11.14). **So the loop period is NOT measurable from these captures.**

**THE TWO CANDIDATES, with NO DEFECT CLAIM:**
1. **our exports truly tick at ~0.55-0.65x the driver's rate — our FF5 songs play roughly 1.5-1.8x slower than the
   cartridge**; or
2. **the derivation is high by the same factor** — one measured term (adds/carry, the weighted popcount, or the
   "`$7E` advance is a music tick" assumption) is off in a way that cancels across songs.

**TWO INDEPENDENT LINES POINT THE SAME WAY WITHOUT SETTLING IT,** and they are consistent with our export being
**slower OR sparser**: the KON-gated note rate (**ours 8.97/s against the cartridge's 26.03/s** on Fate in Haze),
and the per-program table (§11.19: **32 at 0.15x, 33 at ~1.3x, 34 at 0.34x**).

**THE ONE MEASUREMENT THAT WOULD SETTLE IT:** a capture tied to a **MUSICAL signature** — a KON or pitch pattern
repeat, matched between the cartridge and our export — rather than to driver state. That is the **shared-grid
instrument** named in §11.19, and a duration comparison through it needs no driver model at all: our pass durations
are **71.45 s (Fate in Haze) and 33.12 s (The Battle)**, and the cartridge's own loop period is the number they
would be compared against.

**THE FINAL FORMULA, with the same-window requirement:** `derived tick rate = carries/s × (256/$7D) / popcount($BF)
at carries`, with **every term from ONE window**, `$7D` read per track, **`$46`** (ff6's independently confirmed
live global tempo candidate, taking BPM-like values 25..76 and changing 0.44x/s) read globally, and the popcount
taken **at the moments of the carries**.

**THREE DISCRIMINATORS WERE THEN RUN AGAINST THAT MODEL, AND ALL THREE RETURNED NULL — WITH ONE COMMON CAUSE.**

| discriminator | fixture / method | result |
|---|---|---|
| **autocorrelation** | 90 s of `$7D`/`$BF`/`$7E` on The Battle, lags to 0.9 × window | every series dominated by a **~1 s** timescale (0.72-0.80); `$BF`'s 31.98 s peak at **0.034**, i.e. noise level — **not claimed** |
| **stretch-and-correlate** | our onset train vs the cartridge's key-on train, scales 0.40-1.60, lags ±5 s | **5 hits of 284** (1.8%), best scale **0.46 at the search edge** — not a peak |
| **interval medians** | legal pair `voice 0 ↔ track 2` (program 33) | cartridge intervals **0.47-17.1 s** (median 1.847, skewed); ours **half exactly 0.213 s** — median ratio 0.115 **DISCARDED** because the shapes differ |

**THE COMMON CAUSE, and it is the deliverable of these three attempts: every one of them compared OUR NOTE TRAIN
against THE CARTRIDGE'S KEY-ON TRAIN, and those are not the same object.** Ours is a **sequencer grid — the trace
reports a uniform 8th-note grid at exactly 0.213 s for that track**, i.e. **that track plays a CONTINUOUS line
where the cartridge's matching voice keys sparsely** (16 key-ons in the window against our 35 onsets on a rigid
grid). The cartridge's series is per-voice RE-KEYING, including modulation and percussion. **So the nulls measure a
note-EMISSION difference, not a tempo one** — and that difference runs in the same direction as §11.19's
per-program table (32 at **0.15x**, 34 at **0.34x**, while 33 is LONG at ~**1.3x**), which is the redistribution
finding. **If those are one phenomenon, the tempo thread's nulls are explained by note emission and the user's
"missing notes" lead is the one to chase; if they are two, the evidence separating them is the note-count ratios
themselves — 32 and 34 short, 33 long — which the interval shapes cannot distinguish because our train is a grid.**

**THE THREAD'S CLOSING STATE, without softening:**
* **candidate 2 — the derivation is ~1.8x high — is the BETTER-SUPPORTED reading** (three independent estimators
  failed to find our tempo wrong, and the nulls have a named cause that is not tempo);
* **candidate 1 — our songs play ~1.5-1.8x slower — is UNRESOLVED, not dismissed.** `D` = 0.57 / 0.54 / 0.64 still
  stands as a shared factor within 5-18%, and nothing here rules it out;
* **the one instrument that would settle it is the SHARED-GRID CONTENT MATCH** (§11.19): establish the passage
  offset by a distinctive pitch run matched between the two series, and compare the SAME object on both sides —
  **a cartridge note train against our note train.** Both remaining attempts ASSUMED a comparable starting point and
  NEITHER established one, which is why they returned null.

## 12. Round record — 2026-10-14 (the loop-clicking complaint: the seam is real, and three of its rows were never loops)

### 12.1 THE COMPLAINT, AND THE RENDERED OUTPUT THAT FINALLY AGREED WITH IT

The user, twice: *"samples still don't loop without click click click"* and *"It needs to convert the sample loop
from SNES > extend the sample loop > get the loop perfectly correct."* Every bank-level census said the loops were
nearly clean (3 of 28 looped rows wrapping at or above 4x their own step), so the ear and the census disagreed.

**THE MEASUREMENT THAT BROKE THE TIE was the RENDERED PCM, not the bank.** `psfinfo --render` of `107 The Battle`
(12 s, 44.1 kHz, 16-bit stereo) then a step statistic (each |sample − previous| against the waveform's own LOCAL
median slope) found a **click train**:

```
render steps: median 226, 99.9th percentile 3453, MAX 8246   (16-bit units)
worst steps 106-112x their local median slope
the largest steps repeat at CONSTANT gaps of 67 samples (1.52 ms) x31 and 80 samples (1.81 ms) x18
AND they are in EACH CHANNEL ALONE (L: 67 x31, 80 x18 ; R: 67 x31, 80 x17), so not a stereo interleave artefact
```

### 12.2 THE VERDICT: THE CLICKS ARE THE CARTRIDGE'S OWN MATERIAL

`scratch/ff5/ab/probe_brr_seam.py` decodes the ROM's own BRR for the three rows whose seam search had been refused
(rows 0/1/2, 27 bytes each at `0x41E4A`/`0x41E4E`/`0x41E52`, 48 frames, looped from offset 0) with the S-DSP's own
ADPCM law and measures the same statistic:

| row | median step | max step | LOOP-SEAM step (last→first) |
|---|---|---|---|
| 0 sfx1 | 1662 | 3607 | **16227** (9.8x its median) |
| 1 sfx2 | 88 | 16518 | **24161** (274.6x) |
| 2 sfx3 | 0 | 32704 | **10917** |
| render (reference) | 226 | 8246 | — |

**The render's worst step (8,246) is SMALLER than the material's (up to 32,704).** The render is smoother than its
source: the clicks are inherited, not created. **There is no player bug.** That reconciles a census saying "nearly
clean" with an ear saying "clicking" for the first time.

**WHAT THE SEAM IS, in raw PCM — row 2, 48 frames:**
```
  0:   -112    96   112   -64   -64 ... (a DC-64 run)
 16: -32768 x16 (a full-scale negative block)
 32: -30720 -18688 -6240 5820 16762 25972 32767 32767
 40:  30719 26879 21599 15299 8436 1474 -5145 -11029
```
**Row 2 is a PULSE TRAIN, not a tone**, and its loop start (−112) and end (−11029) lie on opposite sides of the
pulse edge — the wrap step IS that edge. Row 0 is a smooth waveform (768 → 27,256 → −21,829) whose 16,227 wrap is a
**phase mismatch**: its body is not a whole number of periods.

### 12.3 THE SEAM REPAIR THE USER ASKED FOR CANNOT EXIST — THREE VARIANTS REFUTED BY MEASUREMENT

The user's decision was *"Repair the seam in the conversion."* It was tested before it was shipped, and it fails:

* **BOUNDARY BLEND / ENDPOINT TREND** (`probe_splice_correct.py`, windows 4..32 samples): rows 0-3 do not improve
  (row 0: 16227 → 15674; row 1: 24161 → 25837; row 2: 10917 → 11844; row 3: 42356 → 60472) and every changed sample
  moves by MORE than the body's own median step (`probe_repair_delta.py`: row 2 changes 8 samples by up to 6619
  against a median of 0). **The blend cannot fix what is not a blend problem.**
* **INTEGER-PERIOD RESHAPE** (`probe_integer_period.py`): autocorrelation finds the rows' period to be 2 samples
  with n = L/P already whole, so the nominal repair is a no-op (scale 1.00000) — and the loop start can only move in
  16-SAMPLE BLOCKS (`loopBlock * kSamplesPerBlock`, with `loopErrorCents` derived from `loopBlock`), so a
  phase-mismatched body cannot be landed on a matched phase without changing the loop length.
* **REPEAT / LENGTHEN** (`probe_repeat_geometry.py`, every count 1..64): **no repeat count helps any of the five
  short-loop rows** — the wrap step is unchanged for most counts (row 0: 16227 at R1, R2, R4..R8) because repeating
  a body repeats its endpoint mismatch. The five-cent early return in `chooseLoopRepeats` is NOT what blocked them
  either: the five rows sit **147-329 cents** from a whole-block fit, so the search ran and correctly found nothing.

**Verdict: the only edit that silences these seams replaces a pulse edge, i.e. changes the instrument.** That edit
was declined deliberately rather than shipped.

### 12.4 THE DEFECT THAT WAS FIXED: THREE OF THE "LOOPED" ROWS WERE NEVER LOOPS

The same investigation found a real, different defect. `FF5SNES/instruments.json` — the project's own file, and the
one that names the rows — records `hasLoop: false` and `loopIsClean: false` for **sfx1, sfx2 and sfx3**, while
`kFf5LibrarySamples` had `hasLoop = 1` for all three. **Three sound effects were therefore encoded as whole-sample
loops**, which wraps a 48-frame pulse train every 1.5 ms: a **~670 Hz buzz**, i.e. literally "click click click".

* **the library generator's loop detection reads the ARAM directory's END-block LOOP bit** (`end_block_loops`), and
  for these three that bit is set although the sample is an effect — so the flag came from the wrong authority;
* the fix is a FLAG, not an audible edit: `hasLoop` corrected **1 → 0** for rows 0/1/2, **no sample byte changed**,
  so nothing is re-voiced — the three rows play once, as their own file and the hardware say;
* it is applied in **both** the generated header and `tools/make_ff5_sample_library.py`, so a regeneration cannot
  restore the bug;
* **the bank moved from 28 looped rows / 12 one-shot to 25 / 15, and its encoded size from 236,336 to 230,240
  bytes** (the three 48-frame loops are gone), and the seam-refusal list dropped from four rows to one (row 21);
* rows 3 (sfx4) and 4 (sfx5) KEEP their loops — both files agree they loop, and the generator's own seam assessment
  records `loopSeamJump` 25679 and 3840 for them. Their seams are the cartridge's material (§12.5) and are recorded
  rather than edited;
* **this is the same defect class the FF6 workstream measured on its own library** (five sfx rows looped where the
  cartridge plays them once), so the two drivers had one bug each of the same shape.

**THE GATE** is in `tests/ff5_bank.cpp` and checks the library against the instruments file on exactly this point:
rows 0/1/2 must be one-shots, rows 3/4 must stay looped, and the library must hold **25** looped rows.
**It was shown to FAIL on the old tree** (rows 0/1/2 `hasLoop = 1`, looped count 28 — two failures) **and to pass
after** (looped count 25).

### 12.5 THE 40-ROW SEAM TABLE — which rows are clean, which carry a seam, and WHICH INSTRUMENT that is

From the ROM's BRR plus the generator's own assessment (`scratch/ff5/ab/probe_seam_table.py`; a seam is a wrap step
above 2x the body's own median). **18 of 40 rows carry a seam; the 25 looped rows are the ones that matter:**

| row | name | wrap | median | x median | generator loopSeamJump |
|---|---|---|---|---|---|
| 3 | sfx4 | 11628 | 703 | 16.5 | 25679 |
| 4 | sfx5 | 25218 | 5664 | 4.5 | 3840 |
| 8 | crash | 10718 | 3339 | 3.2 | 12683 |
| 14 | fm1 | 7860 | 2187 | 3.6 | 20061 |
| 17 | harp | 7612 | 1758 | 4.3 | 10074 |
| 18 | trumpet | 20616 | 2147 | 9.6 | 13818 |
| 19 | oboe | 10589 | 2394 | 4.4 | 237 |
| 20 | flute | 10836 | 1903 | 5.7 | 16958 |
| 21 | b3 | 23156 | 2951 | 7.8 | 14961 |
| 22 | dulcimer | 3448 | 1077 | 3.2 | 8037 |
| 23 | fm2 | 13589 | 3757 | 3.6 | 3792 |
| 24 | ebass | 11448 | 174 | 65.8 | 828 |
| 32 | horn | 5594 | 608 | 9.2 | 23154 |
| 33 | bouzouki | 2490 | 854 | 2.9 | 3733 |
| 34 | conga | 670 | 123 | 5.4 | 436 |

**These are the instruments the user should listen to in order to confirm or deny the complaint**, and the list is
the honest close for it: the seams are in the cartridge's own BRR, they are named, and the three rows that were
*not* seams but a flag error are fixed.

### 12.6 OUR CONVERTED BANK'S OWN LOOP SEAMS, MEASURED ON THE BUILT BANK (the user's instruction)

The user, twice, on where to look: *"you may need to isolate a single sample and analyze the sample loop, there
are clear signs of clicking in both FF5 and FF6"* and then, correcting the target: **"it's best not to test the
BRR samples, but the PSX converted extended sample looped samples."** That is the right target: the click the
user hears is produced by OUR bank — resampled 32000 → 44100 Hz, loop-extended by `chooseLoopRepeats`, loop start
snapped to a 28-sample PSX block and moved by `chooseLoopStartBlock` — not by the cartridge's BRR.

**The instrument already existed**: `scratch/ff5/ab/probe_loop_seam.cpp`, whose own header says it measures the
defect *"ON THE BUILT BANK RATHER THAN ON THE RECORD"*. **It had to be rebuilt first, and that mattered:** the
checked-in `probe_loop_seam.exe` reported **28 looped / 12 one-shot** with rows 0-2 looped, which is the
pre-`9682067` state — the SFX fix made it 25/15. A stale probe would have blamed three rows that are no longer
looped. Rebuilt against the current tree, it agrees with the tree:

```
FF5 bank: 40 articulation(s) (25 looped, 15 one-shot) from the WHOLE 40-row library;
230240 bytes of SPU-ADPCM encoded from the cartridge's own BRR, resampled 40 of 40 from 32000 Hz to 44100 Hz
1 looped row kept the old loop start because no candidate inside 25 cents brought the wrap under 2x the
waveform's own step: row 21.  2 took a clean wrap at up to 60 cents BECAUSE it removed a click.
```

**The seam columns are OUR wrap (`seamOurs`) against the cartridge's (`seamCart`), each as a multiple of the
waveform's own typical step — so 1.0x means "the wrap is no worse than the slope the material already has":**

```
art row  repeats  seamOurs  seamCart  ours/cart      art row  repeats  seamOurs  seamCart  ours/cart
 3   3      20      1.6 x     5.5 x     0.28         22  22      2       0.9 x     0.4 x     2.34
 4   4      64      0.6 x     2.5 x     0.24         25  25     14       3.5 x     2.2 x     1.58
 8   8       1      2.8 x     1.1 x     2.48         31  31      1       0.0 x     3.4 x     0.01
15  15       1      0.4 x     1.5 x     0.25         32  32     20       0.4 x     1.8 x     0.21
16  16       2      0.0 x     0.1 x     0.00         33  33     23       0.9 x     0.2 x     5.86
21  21       9      5.3 x     2.2 x     2.44         34  34      3       1.2 x     0.3 x     4.31
```

**WHAT THIS SETTLES AND WHAT IT NAMES:**

* **The bank is mostly CLEANER than the cartridge.** On most rows `seamOurs` is 0.0-1.6x, and where the source is
  discontinuous (row 2 320x, row 1 136x, row 0 14.5x, row 3 5.5x, row 31 3.4x) our search *removes* the seam —
  ours/cart of 0.28, 0.13, 0.17, 0.01. That is `chooseLoopStartBlock` and `chooseLoopRepeats` doing their job,
  and it is the opposite of the "our conversion introduced the clicks" hypothesis.
* **ONE row is a genuine residual defect: art 21, at 5.3x the waveform's own step — 2.44x worse than the
  cartridge's own 2.2x.** The builder says why, in its own words: *"the row(s) whose loop start the budget
  refused: 21"*. Its repeat count is 9, so the body was lengthened, and no candidate inside the 25-cent tuning
  budget brought the wrap under 2x. **This is the one row where a listener would hear our bank click and the
  cartridge not click as much**, and it is the concrete next fix: either admit a larger pitch shift for this row
  (the builder already has that mechanism — "2 took a clean wrap at up to 60 cents BECAUSE it removed a click")
  or find why its candidate set contains nothing better.
* **The rows that are worse than the cartridge but still small (art 33 0.9x, 34 1.2x, 22 0.9x, 8 2.8x, 25 3.5x)**
  are worth a second look only after 21, because a wrap step of 1-3x the local slope is at the edge of audible.

**FOR FF6 THE PROBE DID NOT EXIST, SO IT WAS WRITTEN** — `scratch/ff6/probe_ff6_loop_seam.cpp`, the same
measurement on FF6's built bank (it needs a song title, because FF6's program map is per song, so it walks all
77 song banks and reports the library's own rows). 44 looped articulations measured, and the result has the same
SHAPE as FF5's:

```
art  sample        body  seamOurs  %ofPeak     art  sample        body  seamOurs  %ofPeak
41   kick          5292    27.5x      8.3 %     12   cello        13160     3.0x     12.3 %
43   tbell         4984    12.4x    104.2 %     56   Relm          6720     2.2x     15.9 %
 7   epianotone    5824     5.9x     18.5 %      3   (row 3)       1764     2.1x      6.4 %
37   dguit         6048     3.3x     18.6 %     58   10276         367      2.0x     17.8 %
clean (<= 2x the body's own step): 2695 of 3388 rows ; >4x: 231 rows (3 unique articulations)
```

**`tbell` IS THE ONE TO LOOK AT: its wrap is a FULL-SCALE jump — 104.2 % of the body's own peak**, i.e. the loop
sends the waveform from one rail toward the other. That is a loud click, and it is in OUR bank, not the
cartridge's: the FF6 builder's own comment (akao_bank.cpp, above the call) records that rounding to the nearest
block put a discontinuity on **21 of these 44 rows where the cartridge's own BRR has one on 3**, and that the
search takes that to **2 UNCAPPED** — while an uncapped search moved the pitch correction by up to -107 cents,
which is the user's separate tuning complaint. So the two rows left are exactly the ones the quarter-tone budget
refuses.

**BOTH DRIVERS THEREFORE HAVE THE SAME ONE RESIDUAL DEFECT, NAMED:**

| driver | the row(s) | our seam | cartridge's | why |
| --- | --- | --- | --- | --- |
| FF5 | art 21 (`b3`) | 5.3x | 2.2x | builder: *"the row(s) whose loop start the budget refused: 21"* |
| FF6 | `tbell` (art 43) | 12.4x, **104 % of peak** | not in the cartridge's discontinuous set | the 2 rows the search leaves uncapped |

The FF5 builder already contains the escape hatch — *"2 took a clean wrap at up to 60 cents BECAUSE it removed a
click (>= 4x to < 2x the waveform's own step)"* — so the mechanism exists and is simply **not firing for these
rows**. That is the next fix, and it is now a named, measured target in both drivers rather than a symptom.

**THE FIX THAT CAME OUT OF THIS: THE SEAM SEARCH WAS ONLY LOOKING +-6 BLOCKS.** `kLoopSeamSearchBlocks` was 6,
so BOTH tiers (the 25-cent primary and the 60-cent click-removal allowance) could only consider blocks within
168 output samples of the ideal start. On a loop body hundreds of blocks long that is a search of the wrong
size: "no candidate removes the click" meant "none within 6 blocks", not "none". Widened to 64 and measured on
the built banks:

```
row                    before      after     cartridge's own
FF5  art 21 (b3)        5.3x   ->   1.0x         2.2x      <- now BETTER than the source
FF6  epianotone         5.9x   ->   1.9x         0.2x
FF6  kick              27.5x   ->   5.8x       218.2x      <- and only 1.8 % of peak now
FF5  every looped row  worst 5.3x -> worst 2.8x (25 rows):
     0.5 0.1 2.8 0.1 0.3 0.2 0.0 0.1 1.9 0.0 0.1 1.0 0.9 0.1 0.1 1.3 0.1 0.1 0.1 0.6 0.0 0.1 0.3 1.2 0.1
FF6  rows over 4x        3      ->   2
ctest 70/70, zero warnings
```

**Widening was safe by construction**: tier 1 still admits only within 25 cents and tier 2 only within 60 AND
only when it removes a click, so a wider window cannot buy tuning the budgets had not already allowed — it only
stops the search concluding "nothing better exists" from 12 candidates.

**TWO ROWS REMAIN, NAMED, AND `tbell` IS ONE WE BROKE:**

```
sample        cartridge's own wrap        our bank after widening
tbell         0.4x typ,  5.9 % of peak    12.4x, 104.2 % of peak   <- 31x worse; a full-scale jump
dguit         0.6x typ,  6.3 % of peak     3.3x,  18.6 % of peak   <- 5x worse
```

`tbell` is the loudest click left in either driver and it is not the cartridge's: the source wraps cleanly at
5.9 % of peak and our bank wraps at 104 %. `kick` shows the search works when the source is bad (218x -> 5.8x),
so `tbell` and `dguit` are cases where OUR resample-and-snap introduced a discontinuity the source does not have.
**That is the next target in this thread** — and it is the mirror image of §12.6's earlier conclusion, which is
why it is stated as a measurement rather than a verdict.

### 12.9 THE LOOP POINT IS CLEAN IN ALL THREE DRIVERS — measured on RENDERED AUDIO, which is the statistic that matches the ear

**The user's instruction that produced this: "the word is said. Continue, update the goal to focus on sample
looping. This needs to be done for FF4 5 and 6. FF1's looping sounds OK. FF7's looping sounds OK as well"** —
so FF1 (2A03) and FF7 (native PSX) are the accepted-good references and FF4/FF5/FF6 are the work.

**WHY A NEW STATISTIC WAS NEEDED.** Every previous loop number in this document is a SEAM: the step across the
wrap divided by the body's median step, measured on sample data. **That statistic reported 0.22x on a loop the
user could see clicking in a spectrogram**, which is the strongest possible evidence that it is the wrong
quantity. The replacement renders each articulation through the actual SPU voice — pitch counter, interpolator,
ADPCM block decode, loop wrap — and compares the step AT THE WRAP against the steps the body itself takes
(`scratch/ff6/probe_loop_render_sweep.cpp`). It is judged at **three pitches** (unity, 1.5x, 2x), because unity
reads exactly one sample per output sample and real playback resamples.

**THE RESULT, all three drivers, one command each:**

```
FF4  10 looped rows, 0 clicking   (every wrap ratio 0.7x - 1.5x)
FF5  25 looped rows, 0 clicking   (worst 3.08x at unity on art 32; everything else <= 2.1x)
FF6  44 looped rows, 0 clicking   (every wrap ratio 0.7x - 2.1x)
"clicking" = the wrap step is >= 4x the body's own median step
```

**AND THE SPECTROGRAM THAT STARTED THIS WAS THE LEAD'S OWN BAD EXPORT, not the bank.** The flute loop had been
exported once with a 20-sample loop-offset slip (2920 instead of 2940). Reconstructing that file and measuring it:

```
BAD  export (offset 2920): 167 steps > 8x median, most common gap 1560 samples = 28.3 Hz
GOOD export (offset 2940):   0 steps > 8x median
```

**28.3 Hz is the rate visible in the user's spectrogram**, and it is one click per loop iteration: exactly my
typo, caught and corrected within a minute of writing the file, but the broken copy is what got analysed. The
flute is therefore cleared three independent ways — a 0.22x seam, a 0-click exported loop, and a 0-click render
through the real voice.

**WHAT THIS MEANS FOR THE REMAINING SEARCH, stated plainly:** the loop POINT is not the defect in any of the
three drivers. So if clicking is still heard in the app, its mechanism is **not** the loop splice, and the
candidates left are the ones this probe deliberately does not exercise:

* the **envelope** — the probe renders with a HOLDING envelope so the loop is the only variable, which means an
  ADSR step at a note boundary is invisible to it;
* **note retrigger and volume changes** in the player, which are per-frame and have nothing to do with the loop;
* the **sample's attack region**, which is not looped at all.

**A hypothesis this thread has already refuted and must not resurrect**: that the seam ratio, the loop-start
search window or the repeat-extension count explains the audible clicks. The window was widened (5.3x -> 1.0x on
FF5's worst row) and the rendered sweep still shows no click at the loop point.

### 12.10 WHAT ROUND 19 REFUTED, AND THE HONEST STATE OF THIS THREAD

Three more hypotheses were tested and none survives, so they are written down rather than left to be
re-proposed:

**1. "The player seeds the repeat address differently from the probe, so the app loops somewhere else."**
REFUTED by reading the call sites: `player.cpp` sets `voice.loop.repeatAddress = art.spuLoop / 16u` at every
voice-setup site (lines 1871, 2052, 2092, 2181, 2697), which is exactly what the rendered sweep does. The app
and the probe loop at the same address.

**2. "The note ONSET clicks, because FF6's default envelope is an instant attack (`FF E0`) and a sample that
does not start at zero therefore steps to full level in one sample."** NOT ESTABLISHED, and the first test of it
was **confounded**: it asked whether the output reaches near-peak within 64 frames, but 64 frames at 1 kHz is
more than a whole cycle, so ANY sustained tone reaches near-peak there whatever the envelope did. It flagged 3
of 44 rows and the flag carries no information. To test this properly the measure has to be the level at the
FIRST FEW frames against the steady-state level (`out[0]`, `out[1]`, `out[2]`), not the peak within a window
that contains a cycle.

**3. "The seam ratio, the search window or the repeat count explains the audible clicks."** Already refuted in
§12.6-12.9 and must not be resurrected: the window was widened (FF5's worst row 5.3x -> 1.0x) and 79 looped rows
across FF4/FF5/FF6 render with **no** wrap step at or above 4x the body's own median at three pitches.

**THE STATE OF THE EVIDENCE, stated plainly because it matters more than any single number:**

* every loop statistic this document has produced says the three converted banks' loop points are clean;
* the ONE artifact the user supplied that showed a click train was **the Lead's own bad export** (28.3 Hz
  measured on it, matching the image exactly — §12.9), not the bank;
* no other reproduction of an audible click has been obtained.

**So the honest position is that the reported clicking is NOT YET REPRODUCED**, and inventing a fourth mechanism
without one would be the exact failure mode this thread has already had four times. What is needed is a
reproduction with a TIME: a song, and roughly when in it, so the passage can be rendered through the player and
the transient found. `psfinfo --render <file> [out.wav] [seconds] [noloop] [rateHz] [muteMaskHex]` renders
through the real player and takes a mute mask, so a single track can be isolated, and that is the instrument to
point at the reported passage once it is named.

### 12.7 BOTH DRIVERS' SOURCE MATERIAL, MEASURED IN THE SAME UNITS — the user's ear, confirmed

The user, after the FF5 loop work: *"you may need to isolate a single sample and analyze the sample loop, there
are clear signs of clicking in both FF5 and FF6"* and *"it'd be best to get a clean recording of a single note
with no reverb."* That is the right isolation, and this is it: **decode each sample's own BRR with the S-DSP's
ADPCM law and measure the step across the wrap** — the last sample of the loop body against the first sample of
the loop. No note, no reverb, no resampler, no bank: the material itself. A clean loop's wrap step is comparable
to the slope the waveform already takes; a click is a jump the waveform does not otherwise make.

*(The FF6 side is newly decoded — `scratch/lead/brr_loop_seam.py` — and it first came out as a +32767 DC rail
because the decoder was wrong: `(nib << shift) >> 1` instead of `(nib << shift)`, and a `>> 5` filter leak where
the S-DSP uses `>> 4`. It was corrected against the FF5 round's already-validated
`scratch/ff5/ab/probe_brr_seam.py` rather than debugged by guesswork. Worth recording: the wrong decoder had
produced a confident, plausible-looking seam table for all 44 rows.)*

**FF5 — 25 looped rows, `loopSeamJump` from `FF5SNES/instruments.json`, 16-bit PCM units:**

```
sfx4   25679      horn   23154      fm1    20061      flute  16958
b3     14961      trumpet 13818     crash  12683      harp   10074
rows with a NON-ZERO seam jump: 25 of 25
```

**FF6 — 44 looped rows, decoded from the cartridge just now:**

```
name        jump   xTypical  %ofPeak        name        jump   xTypical  %ofPeak
panflute   11917      2.2     36.4 %        celes       6083      2.4     19.6 %
organl      9108      2.6     34.0 %        crash       4096      1.0     20.0 %
flute       7486      4.9     28.6 %        7thpulse    3471      1.8     13.0 %
bagpipes    7460      1.7     24.8 %        ralse       3391      2.3     26.6 %
```

**THE COMPARISON MATTERS MORE THAN EITHER TABLE, and it splits the two drivers apart:**

* **FF5's seams are severe and general** — 25 of 25 looped rows have a non-zero jump and the worst are a
  quarter to three quarters of full scale. The FF5 round's verdict stands: that is the cartridge's own BRR and
  its splice is not repairable without deleting a pulse edge (§12.2-12.5, with the rows named there).
* **FF6's seams are much milder and mostly structural** — 1.0-2.6x the waveform's own typical step for most
  rows, i.e. the wrap is close to the slope the material already has. **`xTypical` near 1 means the loop is
  fine.** Only `flute` (4.9x) and `kick` (218x, but on a decaying tail whose typical step is 4) stand apart.

**So if FF6 clicks, the source material is the LESS likely cause — which points at OUR side**: the bank's loop
extension (`chooseLoopRepeats`, which lengthens the body by repeating it) and its loop-start search
(`chooseLoopStartBlock`), both shared with FF5. A seam of 1-2x the local slope is inaudible; a repeat of the body
that does not land on a period boundary, or a loop-start move that trades the pitch budget for the seam, is not.
**The next measurement is OUR BANK's own wrap step per row, not the cartridge's** — that is the quantity to
compare against the table above, and the FF5 builder already computes it: `AKSEQ_LOOPSEAM_TRACE=1` prints every
candidate it considered and `seamRejectedRows` names the rows it refused.

### 12.8 WHAT THIS ROUND OWED AND WHAT IT PROVED

* **the loop DECISION is right** — 28/12 became 25/15 and every exclusion counter in the bank census is 0;
* **the seam search is right** — its refusals are the rows whose material cannot be smoothed inside a 25-cent
  budget, and `AKSEQ_LOOPSEAM_TRACE=1` now prints every candidate it considered (block, wrap step, pitch cost,
  budget skip) so the refusal is a table rather than an assertion;
* **three plausible fixes were refuted by measurement before shipping** — tier-2 absolute-impulse admission (would
  detune up to 18 cents and still leave a 3,992-23,128 wrap), unlooping (the FF5 default envelope is FULL SUSTAIN,
  so a held note would be cut to a 1.5 ms blip), and the repeat/lengthen path (§12.3);
* **and one real defect was fixed with a gate that fails without it** (§12.4).

**STILL OPEN:** the rendered-output click train **did not change when the three one-shot flags were corrected** —
the same 8,246 max step at the same frames, with the song loop on and off. So the train measured in §12.1 is not
those three rows; on the current evidence it is the song's own note attacks and percussion transients (steps of
8,246 against local medians of 64-528 are transients in quiet windows, not a periodic loop defect). **A cartridge
S-DSP audio capture would settle it, and this rig cannot take one through the MCP endpoint** (it exposes memory
reads, not audio) — that is the bound, stated rather than worked around.

---

## 13. Round record — 2026-10-14/15 (FF5's reverb was DRY, and the reason was a split path)

### 13.1 THE COMPLAINT, AND WHY THE CARD WAS RIGHT WHILE THE EAR WAS RIGHT TOO

The user, after the FF6 reverb started working: *"Reverb is working for FF6 but not quite for FF5 yet"*, and then,
before that, plainly: *"FF5's reverb doesn't play."*

Both statements were true at once, which is what made this hard to see. The **card** read `Reverb Preset: Hall
(504.5 ms)` — the preset was derived correctly from the song's own EDL. The **audio** had no reverb at all,
because the preset is only half of what the engine needs: `player.cpp` keeps a per-track `reverbOnOfTrack_` mask,
`reverb_.setEnabled(...)` follows its any-of, and **the reverb is only processed while it is enabled**. That mask
is fed exclusively by `0xC2 ReverbOn` / `0xC3 ReverbOff` cues. The FF5 import was emitting neither, so the engine
never turned the effect on.

**THE IMPORT'S OWN DIAGNOSTIC SAID SO, and it was on screen in my own screenshot run before I read it:**

```
snes import: reverb cues (per track - the driver's 0xC2 sets that track's voice): none - every channel stays dry
```

### 13.2 THE MEASUREMENTS THAT MADE IT A DEFECT RATHER THAN A FAITHFUL SILENCE

`scratch/lead/ff5_echo_routing.py`, over all 68 snapshots:

```
EON != 0 (a voice routed into the echo) : 56 of 68
EVOL != 0 (the wet path non-silent)     : 64 of 68
BOTH                                    : 56 of 68
FLG bit 5 clear (echo enabled)          : 68 of 68
EDL = 5 (80 ms) in EVERY snapshot ; EFB = 100 of 127 in every snapshot
EVOL values seen : 20 25 35 37 40 42 45 50 60     EON values seen : 0,1,6,7,9,...,255 (a voice bitmask)
```

So the cartridge has echo in 56 of its 68 songs. Our import was dry in all of them. The user's own song,
**"107 The Battle", carries EON = 0x43 (voices 0, 1 and 6 into the echo unit), EVOL = 25, EDL = 5 → depth 2015 of
10240 = 19.7 % wet at 80 ms.**

### 13.3 THE ROOT CAUSE: A SPLIT PATH, NOT A MISSING DERIVATION

`decodeFf5SpcToFf7` reads the snapshot's DSP block (EON/EVOL/EDL) and sets `echoDelayMs` + `reverbDepth`. That
code was correct and had been for a round. **The shipped import never called it.**

`decodeFf5SpcToFf7` decodes *and* converts in one call, and the shell cannot use it: the mapping modal has to sit
between those two steps. So `openSpcBytes` — the function that BOTH the FF5 ROM import (through
`buildFf5SpcFromRom`) and the `.spc` open route run — calls `decodeFf5SpcSong` then `convertFf5SongToFf7` directly.
`Ff5ConvertOptions::reverbDepth` therefore kept its **struct default of -1**, and the converter, correctly, emits
no cue at all for -1.

**The lesson is about where a derivation lives.** A derivation that only one entry point calls is a derivation
that only one entry point gets; the second entry point does not fail loudly, it silently takes a default. See
§13.6 for the same shape in the depth scaling.

### 13.4 THE FIX

`ff5EchoStateFromSpc` (`akao_snes_v3_convert.h/.cpp`) is the derivation, exposed once and called by **both** the
shell's option builder and `decodeFf5SpcToFf7`, so they cannot drift again. It returns the routing (EON), the
amount (EVOL), the delay (EDL x 16 ms) and the scaled depth.

Two supporting defects were fixed in the same thread:

* **The per-track cues were being dropped.** `$E2 EchoOn` / `$E3 EchoOff` were counted and discarded ("FF7's
  `0xC2`/`0xC3` are GLOBAL"), which is why a song with echo of its own still routed nothing. They now emit
  `0xC2` / `0xC3` into the track being walked, exactly as FF4's `$EA`/`$EB` do (§3.4), because the FF7 driver's
  `0xC2` sets the ECHO SEND of *that track's voice*, not a song-wide flag.
* **The depth was 0.6 % wet.** Both FF5's `$F5 EchoVolume` and FF6's `$F2 EchoVolume` emitted `{a >> 1, 0}` — the
  raw byte shifted right, high byte zero — which peaks at 63 of the player's 10240 full-wet scale. FF4's `$D4`
  already scaled correctly (`EVOL 25/127 → 2016`), which is why this was invisible until an FF5 or FF6 song was
  listened to. Both now scale `EVOL * 10240 / 127` onto the player's range.

### 13.5 VERIFICATION

* **The import's own line changed**: `none - every channel stays dry` became
  `t0:ReverbOn@0 t4:ReverbOff@768 t6:ReverbOff@774 t7:ReverbOff@732 (4 track(s))` — the song-level cue at tick 0
  plus the three tracks whose own `$E3` turns echo off.
* **The exported PSF carries it** (`psfinfo --disasm`):
  ```
  +0x34    op C2  ReverbOn      tick 0
  +0x35    op EA  ReverbDepth   tick 0    depth 2580
  +0x350   op C3  ReverbOff     tick 768
  ```
* **`tests/ff5_convert.cpp` — 56 checks, 0 failed**, with a gated block on "107 The Battle" that asserts EON 0x43,
  EDL 5 → 80 ms, EVOL 25 → depth 2015, the song-level `0xC2` at tick 0, and the 0xEA depth of 2015 — **and that
  the OLD options (defaults) produce no tick-0 cue and no depth at all**, which is the half that lets the check
  fail. That second conversion is what makes the derived value the *cause* rather than a coincidence.
* `ctest --test-dir build-ui` — **70/70**.
* The user confirmed both FF5 and FF6 reverb by ear.

### 13.6 THE PER-SONG ECHO STATE, WHICH THE ROM PATH NOW CARRIES (fixed in the same round)

`buildFf5SpcFromRom` synthesises the `.spc` a ROM song would have had. It originally wrote **one hard-coded
corpus default** for the echo registers (`EDL 5`, `EVOL 0x20`, `EON 0xFF`, `EFB 100`), because `Ff5RomSong`
carried no echo state to write — so every ROM-imported FF5 song derived depth 2580 of 10240 (25.2 % wet)
whatever the cartridge did. The block's own comment justified the zeros by saying the echo registers are
per-song runtime state that must not be copied from another song. That is true, and the conclusion should have
been to **capture them per song** rather than to ship a constant.

**The spread that made it wrong**, over the 68 snapshots: EON is non-zero in 56 and zero in 12; EVOL takes the
values 20, 25, 35, 37, 40, 42, 45, 50, 60. One default cannot be right for that.

**The fix, in three parts:**

* `tools/make_ff5_table.py` already reads every snapshot for its song data; it now also reads that snapshot's
  **DSP register file** — a `.spc` is header, then ARAM, then the DSP's 128 registers, so EON `$4D`, EVOL
  `$2C`/`$3C` and EDL `$7D` sit at `0x10100 + offset` — and stores the three values per song;
* `Ff5RomSong` gains `echoOn` / `echoVolume` / `echoDelay`, and the generated table carries them;
* `buildFf5SpcFromRom` writes the song's own EON/EVOL/EDL into the synthesised image, so
  `ff5EchoStateFromSpc` derives that song's depth and preset.

**VERIFIED per song, in the exported PSF's own event stream (`psfinfo --disasm`):**

```
song 5  "106 Fate in Haze"   EVOL 60 ->  op EA  ReverbDepth  tick 0   depth 4837
song 6  "107 The Battle"     EVOL 25 ->  op EA  ReverbDepth  tick 0   depth 2015
(both were 2580 before this change -- the uniform default)
```

and the generated table agrees with the **live cartridge**: "The Battle" measures EON 0x43, EVOL 25, EDL 5 on
the running ROM, and its table row reads `67, 25, 5`. `ctest` 70/70, zero warnings.

### 13.7 A LIVE CAPTURE THAT REFUTED ITS OWN HYPOTHESIS, AND THEN REFUTED THE REPLACEMENT TOO

The Battle theme's pitch comparison was blocked on "per-sample base rates at `$FB20`". Taken live
(`scratch/lead/live_ff5_pitch.py`, Mesen headless, ARAM `memory_type=21`, FF5 ROM booting and playing — the same
route that unlocked FF6's tables):

```
$FB20 : 111 of 128 words NON-ZERO, 106 DISTINCT, and the values CHANGE between polls
        first16 = 90E0 7C00 7C00 7C00 A0FC 0000 00C0 0051 EE92 1450 9DB4 7ED0 C006 4F56 D53E 032C
$1A00 : first 16 bytes are the documented constant (A0E0 x7 then 0000) -> the tuning is uniform, as recorded
        BUT $1A10..$1A1F is NON-ZERO and varies: fa99e81a 7217683c 10871aa4 eabdd67d
$1AC0 : the per-slot envelope table, live and matching the decoder's fields:
        ffe1 ffe1 ffe0 ffec ffe0 ffe0 ffe0 ffe0 fff2 fff0
```

**`$FB20` IS REFUTED as a static per-sample base-rate table.** A table of ~40 sample rates is small, stable and
mostly distinct against a handful of values; this is 128 words of which 111 are non-zero, 106 of them distinct,
changing between polls — that is live scratch, not a table. Recording the refutation is the point: the address
should not be proposed as the base-rate source again without a different argument.

#### (a) AND THE REPLACEMENT HYPOTHESIS IS REFUTED TOO — `$F600+2v` IS THE ECHO RING, NOT PITCH

The first version of this section proposed `$F600 + 2v` as the driver's live per-voice pitch, on the evidence
that it holds eight u16 values which change with the music, with `F8FF` looking like an idle sentinel. **That was
wrong, and it is refuted by a test designed to fail** (`scratch/lead/ff5_voice_pitch.py`).

**The test needs no melody.** If the eight values are pitch registers, then when a voice moves between notes the
ratio of successive values must be a power of two to the twelfth, so the cents difference between consecutive
distinct values must cluster on multiples of 100. A pitch register gives nearly 100 %; an arbitrary
continuously-varying quantity gives the chance rate of about 24 % (12-cent windows cover 24 % of the semitone
grid). Sampled at maximum rate for 120 s — **2,013,191 samples**:

```
voice 0: 9444 moves, 2343 on a semitone multiple (24.8 %)
voice 1: 9418 moves, 2240 (23.8 %)      voice 2: 9421, 2282 (24.2 %)
voice 3: 9421, 2261 (24.0 %)            voice 4: 9425, 2376 (25.2 %)
voice 5: 9432, 2356 (25.0 %)            voice 6: 9422, 2323 (24.7 %)
voice 7: 9417, 2358 (25.0 %)
OVERALL: 18539 of 75400 moves (24.6 %)   <- chance
```

**And the values say what the region actually is.** They are near-zero-centred signed quantities changing at
every sample: `0274 FDEE 0274 FD46 01D2 FC9C 0132 FC4A`, then `FB52 F91C FC20 FA24 FCFC FBB2 FE34 FD5C`. That is
**digital audio**, and the address arithmetic confirms where: ESA is `$D2` (`$D200`) and EDL is 5, so the echo
delay line runs `$D200 + 5 x 0x800 = $D200..$FA00` — **`$F600` is inside the echo ring buffer.** The eight u16
"voices" are just successive samples of the ring read as words.

The `F8FF` sentinel was a coincidence of the audio data, not an idle marker. The lesson is the one this project
keeps relearning: a field's *shape* looking right is not evidence — test it against the law it must obey, and
design the test so it can fail.

#### (b) THE PITCH TRACE IS BOUNDED BY THE MCP'S VERB SET, MEASURED

The obvious remaining source is the S-DSP's own per-voice pitch registers. **They cannot be read with this
fork.** Probed directly against a running instance, while the cartridge played:

```
list_voices      -> {"ok":false,"error":"invalid command"}
register_writes  -> {"ok":false,"error":"invalid command"}
get_state        -> {"ok":true,"result":{"rom_loaded":true,"console_type":0,
                                          "mode":"free_running","frame_count":71062,"pc":8361054}}
```

So the verbs are `read_memory`, `write_memory`, `step_frame`, `get_state` and `take_screenshot`, plus the app's
own tools — **memory reads only, and ARAM is the only address space they reach.** A cartridge-accurate pitch
trace therefore needs either a driver-disassembly answer (which ARAM zero-page cell mirrors the per-voice pitch,
the way `dp $5C + 2t + 1` was identified as the per-track SRCN) or a different emulator build. That is the bound,
stated rather than worked around.

---

## 14. Round record — 2026-10-17 (the six song defects, and the jump base that was in the header all along)

**The user's list, in their words:** Victory's Fanfare "has a snare line that plays once but isn't repeating like
it should be"; "Pirates Ahoy's track is completely desync'd and broken"; "Good Night is odd, it sounds like it's
playing percussion in it when it shouldn't have any"; "Royal Palace is Royally Broken hard core"; "Run! is also
broken"; "Nostalgia has a crash cymbal playing when it shouldn't (and it sounds like it's using the rhythm of the
final dungeon theme)"; "The Prelude has a Panbrello on a harp playing from left to right, but when it's supposed to
go back right to left, it actually goes left to right again".

**The single largest finding: the relocation offset that `$FA`/`$F9` jump through is written in the song's own
header, so it never had to be guessed.** `§8`'s Q-17 and Q-18 were recorded as OPEN because `dp $06/$07` is
runtime state that need not match the moment of the snapshot -- sometimes it does not ([53]). But the driver's
arithmetic is `destination = operand + dp $06/$07`, the operand is a ROM address, and the header carries both
halves of the relocation: its first word is the ROM address of the data start, and the copy sits at ARAM
`h + 0x14`. Therefore

```
jumpBase = (h + 0x14) - readAramWord(h)
```

and the header is copied WITH the song, so it cannot be stale. MEASURED on five snapshots:

| song | header ROM base | ARAM data start | header-derived base | `dp $06/$07` | |
|---|---|---|---|---|---|
| 218 The Silent Beyond | `$C816` | `$1C14` | `$53FE` | `$53FE` | agree |
| 108 Victory's Fanfare | `$2893` | `$1C14` | `$F381` | `$F381` | agree |
| 121 Royal Palace | `$A7D4` | `$1C14` | `$7440` | `$7440` | agree |
| 123 Run! | `$9CF6` | `$1C14` | `$7F1E` | `$F101` | DISAGREE |
| 209 Waltz Suomi | `$365D` | `$1C14` | `$E5B7` | `$FC5F` | DISAGREE |

The two disagreements are the snapshots whose whole zero page belongs to another song state, which is also why
their live cursors are useless. For Run!, the jump operand `$9D49` maps to `$1C67` -- 0x53 bytes into track 0,
a real loop point -- with the header's base, while the absolute reading `$9D49` is sample data and the dp-$06
reading `$8E4A` is nothing. **Every jump in a recovered song is now followed**, and the old either-reading
fallback is kept only for a song whose header did not validate.

The header is also where the TRUE TRACK STARTS come from, which the previous round used for *The Silent Beyond*:

```
start[i] = h + 0x14 + ((ptr[i] - ptr[0]) & 0xFFFF)
```

The recovery now validates in two tiers: **tier 1** when the snapshot's own cursors confirm the header (a walk
from every start reaches that track's live cursor -- six of eight is the measured floor), and **tier 2** when the
cursors are stale, in which case the streams themselves are judged: every non-null start must begin with one of
the ten track-init opcodes the corpus's 513 starts actually use (`D2` x380, `F3` x65, `D4` x33, `C3` x11,
`E2` x8, `F0` x5, `F7` x5, `EA` x4, `E4` x1, `C8` x1) and must walk to an End or a wrap inside the song's own
extent. **68 of 68 fixtures now recover**, all at header `$1C00`, up from 58.

A track whose header pointer EQUALS the song's end marker is **absent**, not a track at address zero (VGMTrans
skips these too). Walking them decoded whatever song was still in ARAM, and that is two of the user's reports:

* `112 Good Night!` has five real tracks and three pointers at the end marker. The three phantom tracks carried
  one note each of percussion -- "it sounds like it's playing percussion in it when it shouldn't have any".
* `124 Nostalgia` has seven real tracks and an eighth pointer at the end marker. The phantom eighth track decoded
  **eighty notes** from leftover ARAM: "a crash cymbal playing when it shouldn't, using the rhythm of the final
  dungeon theme" -- the bytes were another song's, still resident.

An absent track keeps its `Ff5Track` placeholder so the converted sequence still has eight tracks, and the walk
loop skips it.

### 14.1 The six defects, each with its cause and its evidence

**Victory's Fanfare -- the snare played once.** Track 4 ends with `$1DE3 FA 50 2A`. The driver's `$FA` gives
`$2A50 + $F381 = $1DD1` (wrapping): the drum pattern's own loop start, and the track repeats there. The decoder
preferred the ABSOLUTE reading `$2A50` because it passed the old wide region test and held `$FF` (End) -- so the
snare stopped after one pass. The jump filter now asks the recovered song's exact extent, `$1C14..$1E7E`; `$2A50`
is outside it, `$1DD1` is inside. All eight of the song's tracks now report `loopsForever` with loop tick 456, AND the converter emits the `0xCA` for them: its "the source already carries the wrap" test used to pass when a counted `$F0` sat at the loop tick, which is true of the snare track (its `$F0` at 456 is a three-pass figure and its real wrap is the `$FA` at 648), so the loop was suppressed. The test now additionally requires that no `$FA`/`$F9` closes the pass at exactly `endTick`; the Silent Beyond flute case it was written for has no such jump, so both songs are right.

**Pirates Ahoy -- "completely desync'd".** Two causes. (a) The track pointers were live cursors (this song's
recovery now works, tier 1, 8 of 8). (b) Tracks 3 and 4 were classified PERCUSSION from an `$EA` in their INIT
BLOCK -- an opening instrument, not a drum kit -- and played at `60 + noteIndex`, an octave and a whole drum map
from the octave path the reference MIDI has (`6*12 + noteIndex`). The percussion flag now requires an `$EA` AFTER
the first note (the per-hit program change that Hurry! Hurry! actually uses) and no octave step between notes.
Against the reference MIDI, **all 1,130 notes of all eight tracks now match at shift 0 and octave 0**.

**Good Night -- percussion.** The three absent tracks, above. It is now 19 of 19 notes against the MIDI.

**Royal Palace -- "Royally Broken".** One of the snapshots whose cursors belong to another song state, so it
stayed in live-cursor mode and decoded **60 notes out of the MIDI's 800**, in eight tracks that each ended within
1400 ticks. With the header's starts and the header's jump base it decodes 800 notes ending at tick 3744, and the
reference MIDI agreement is **800 of 800**.

**Run! -- broken.** The same stale-cursor case, and the snapshot whose `dp $06/$07` disagrees with its header:
its jumps could not be followed until the header's base was used. It now decodes 2,760 ticks, eight looping
tracks, and **653 of 653** reference MIDI notes match.

**Nostalgia -- crash cymbal.** The absent eighth track, above; also 226 of 229 notes now match the MIDI (the
surplus three are transient attack notes the MIDI trims) and the eighth track carries 0 notes.

**The Prelude -- the Panbrello went the same way twice.** `$D5 PanFade` emitted `0xAA Pan(0)` -- HARD LEFT --
before EVERY fade, so each of the song's 32 fades started from the same place and the harp never came back. The
driver computes `(target - current) / length` (the same shape as `$D3`), so the anchor must be the CURRENT pan,
and one anchor is enough. Measured on track 0: one `0xAA` at tick 0 (pan 30, from the init `$D4`), then
`0xAB` alternation `95, 30, 95, 30, ...` -- fourteen reversals. A regression test pins both the anchor count and
the alternation.

### 14.2 Song length and the counted loop, carried over from the Silent Beyond round

* The model's one pass ends where the music ends; the transport reads the MUSIC's length (`musicLastTick`), not
  the padded expansion's maximum, which had been adding a note's overhang past the cut edge.
* A counted FF5 `$F0`/`$F1` is emitted with `0xC9` operand **1**, because the walker already UNROLLED the passes
  into the model; using the source count made the Player repeat the unrolled body again (Silent Beyond reached
  28,990 ticks / 417 s against its true 21,690 / 312.4 s). `track.loops` is still set, because a count-1 loop is
  still a loop for detection and for the editor.
* A long `$D6` (more than one tick) stays an `0xA4` glide under its tie; a one-tick `$D6` becomes a slur retune.
  The cartridge has no portamento opcode -- the long slide IS the portamento, which is why "the portamento on the
  bass at the end loop" had to stay a glide.

### 14.3 What is still not modelled, stated rather than hidden

* `$F4` tempo fades: the ramp is not applied (one tempo per song); every song that uses one is named in the
  diagnostics.
* The loop-START heuristic in `player.cpp` takes the maximum over looping tracks; where a song's tracks loop at
  different points it reports the latest, not the earliest common one.
* The pan LFO (`$DB`) rate conversion is an anchor, not a measurement (`docs/58` section D4).
* `$D6`'s ramp is linear in the pitch REGISTER on hardware and linear in semitones in FF7's `0xA4`; endpoints and
  duration match, the middle does not.
* Percussion classification is still a heuristic (program change after the first note + no octave step), not a
  hardware measurement of the drum mode.

### 14.4 Verification for this round

* `ctest --test-dir build-ui`: **89 of 89 pass**, including the FF5 decode/convert/bank/ROM/walkable gates.
* Reference-MIDI agreement, note-for-note at shift 0 and octave 0 (all eight tracks): Silent Beyond 1,751/2,000;
  Pirates Ahoy 1,130/1,130; Royal Palace 800/800; Run! 653/653; Waltz Suomi 754/754; Good Night 19/19;
  Nostalgia 226/229.
* The pan-fade regression test (`tests/ff5_convert.cpp`) counts the anchor and the direction reversals, so a
  build that reinstates the reset fails it.
* The PSF export remains 1:1 on (tick, opcode, key); the FF5 digests re-pinned where the decode changed, with the
  old values recorded in the test.

[53]: §2.4 and §8 Q-17: `dp $06/$07` is written by the driver at load time and takes different values per song;
`123 Run!` and `209 Waltz Suomi` are the two snapshots in the corpus where it disagrees with the header's own
relocation.

### 14.5 The ROM ROUTE had the same song, captured from the wrong place

**Found 2026-10-17 from the user's second listen:** "Pirates Ahoy is still broken", "Royal Palace
sequence sounds VERY VERY broken... like a smashed stained glass window", "Good Night... ADSR is not
landing", while "Run! actually plays properly now". That set is exactly the signature of the app's
**SNES-ROM Song List route**, which is a different input from an opened `.spc`:

| song | `.spc` route (already correct) | ROM route BEFORE this fix | ROM route now |
|---|---|---|---|
| 123 Run! | 653/653 MIDI notes | 653/653 (its captured block happened to include the header) | 653/653 |
| 110 Pirates Ahoy! | 1,130/1,130 | 185/176/86/... notes, live-cursor starts | **1,130/1,130** |
| 121 Royal Palace | 800/800 | **1..22 notes per track** | **800/800** |
| 112 Good Night! | 19/19 | 19/19 notes but on the FF7 bank | 19/19 on the FF5 bank |

The table the ROM route reads (`ff5_rom_songs_generated.h`) was captured from each snapshot starting at
its LOWEST LIVE CURSOR and walking back only to the first `$FF` byte. Two consequences:

* **`110 Pirates Ahoy!`**: the `$FF` sits at `$1C05`, INSIDE the relocation header, so the saved block
  began at `$1C06` -- missing the base word, `ptr[0]` and `ptr[1]`. The image had no header to recover
  true starts from, so the ROM route decoded from the mid-pass live cursors: 185/176/86 notes where the
  cartridge plays 134/126/54.
* **`121 Royal Palace`**: its live cursors are stale pointers into ANOTHER song's data (`$A7D4..$AC8E`),
  so the captured "song" was that other region entirely and the import decoded 1..22 notes per track --
  the smashed-window sound.

The generator now takes the region from the song's own relocation header (`h = $1C00`, validated by the
same structural test the decoder uses) and stores the TRUE track starts, so the ROM image carries both
the header and the right `dp $0C` values. Every song in the corpus validates, and the ROM route now
produces the same sequence as the `.spc` route -- measured by `tools/ff5/diagnostics/ff5_audit_rom.py`,
which runs the app with `--rom --snes-song N` and compares every track against the reference MIDI.

**And the bank.** A ROM import previously left the FF7 sample bank in place unless the user pressed
"Replace Soundbank": the per-game FF5 bank WAS built successfully but `replaceSnesBank_` was only set
for the ARAM *fallback* bank, so the sequence's converted ADSR shaped FF7 instruments instead of the
cartridge's own samples -- the user's "ADSR is not landing". The FF5 ROM route now defaults to the
game's own bank (the mapping modal's answer still overrides it), so a ROM song and the same song opened
as a `.spc` play through the same samples.
