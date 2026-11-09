# N64 input family — The Legend of Zelda: Ocarina of Time / Majora's Mask Audioseq (Zelda64 MML) reference

**Status: reference (format facts).** Round 2026-11-08. Owner: `n64-zelda` (task-2). This is the
second N64-input document of the round; it covers the Nintendo EAD "Audioseq" / Zelda64 Music Macro
Language family — **Ocarina of Time** (fully mapped, incl. a census of the retail sequence corpus) and
the **Majora's Mask** deltas. The SGI `ALSeqPlayer`/`.seq` family and N64 Sound Tools/MusyX are out of
scope for this round (docs/165 is the SM64 EAD MML companion, not the SGI family);
`scratch/n64/01-nintendo-n64-sound-library.md` (SGI-family research) is used only for VADPCM
baseline/contrast.

Scope of evidence: everything below is either measured from the user's own Ocarina of Time (USA) (Rev A)
cartridge image, or read out of the zeldaret/oot and zeldaret/mm decompilations at
`scratch/n64/decomp/{oot,mm}` (read-only clones; commit oot `14759abf9abb4295de142cdc1452998630ea70fb`,
2026-10-18). MM has no local cartridge image, so **no MM census exists** — MM appears only as
enumerated deltas read from its decompilation. The two decomp checkouts ship **byte-identical**
`include/audio/aseq.h` and `tools/audio/extraction/disassemble_sequence.py`
(sha1 `b8f7a79316df47d25876650d9a51ade07288a973` and `d04a12720a246a23b07789e05912bbe9017162ef`, both
files) [V: `sha1sum` of the two trees, 2026-11-08]; the OoT/MM dialect split is selected by
`MML_VERSION` at build time (`oot/include/audio/aseq.h:59-64`), *not* by forked files.

Evidence tags (docs/README.md legend):

| tag | meaning here |
|---|---|
| **[V]** | verified: primary source cited as `decomp path:line`, or measured on the local fixture with the recipe in §2 |
| **[C]** | community/secondary: names or behaviours from seq64/community files, USF tooling, or reconstructed identifiers |
| **[?]** | open question, listed in §11 |

Path prefixes used below: `oot/…` and `mm/…` abbreviate `scratch/n64/decomp/oot/…` and
`scratch/n64/decomp/mm/…`; `local:…` abbreviates `scratch/n64/work/oot/…` (this task's scratch area,
containing the extracted binaries, table dumps, census JSON and helper scripts named in §2).

---

## 1. The data flow in one page

A Zelda64 game's music is data, not code. The cartridge holds four DMA segments that the audio thread
loads with the normal N64 DMA engine:

| segment | OoT role | contents |
|---|---|---|
| `code` | executable | the audio engine **and** the four small descriptor tables (AudioTables) |
| `Audioseq` | sequence data | every MML program (the song bytecode), concatenated |
| `Audiobank` | soundfont data | per-song soundfont files (instruments, drums, SFX lists, sample headers, ADPCM books/loops) |
| `Audiotable` | sample data | the VADPCM sample banks the soundfonts point into |

The three data tables live *inside the code segment* as read-only globals. Each is an **AudioTable**: a
16-byte header plus an array of 16-byte entries, each giving a byte offset/length inside one of the data
segments above (`oot/tools/audio/extraction/audio_tables.py:25-107`). The engine, at boot:

1. looks up a sequence id in `gSequenceTable` → (offset, size) in `Audioseq`;
2. looks up the soundfonts that sequence may use in `gSequenceFontTable` (per-sequence font id list, a
   *separate* flat table, not an AudioTable);
3. for each font id, looks up `gSoundFontTable` → (offset, size) in `Audiobank`, plus the two sample bank
   ids it uses;
4. for each sample bank id, looks up `gSampleBankTable` → (offset, size) in `Audiotable`;
5. runs the MML interpreter over the sequence bytes (sequence → channel → layer contexts, §4/§5).

The decomp mirrors this split: `oot/src/audio/tables/sequence_table.c`, `soundfont_table.c`,
`samplebank_table.c` build the descriptor tables from generated header files
(`assets/audio/sequence_table.h`, `assets/audio/soundfont_table.h`, `assets/audio/samplebank_table.h`),
and `oot/tools/extract_audio.py` is the extractor that produces those headers plus the disassembled MML
and the sample files. This document's §2 is how to get from the user's ROM to the same raw segments
without running the decomp's toolchain.

Two independent facts about the corpus are worth stating up front because they shape any importer:

* **All 109 real OoT sequences begin with command byte `0xD3` (`mutebhv`)** — measured, `local:seq/*.aseq`
  first-byte distribution `{0xD3: 109}` [V]. The same is true of **all 35** extracted SM64 sequences
  (seq 0 sound player + 34 music; measured on `scratch/n64/work/census/sm64/sequences/`, every file
  starts `D3 60 D5 …`) [V; docs/170 §5]; the "mute behaviour" prologue is a family convention, not an
  OoT quirk.
* **The 109 real table entries tile the Audioseq segment exactly**: their sizes sum to 325,264 =
  `0x4F690` = the whole segment [V local extractor]. So there is no hidden sequence data outside the
  table — if you have the table, you have all music.

---

## 2. Locating the audio data in the user's ROM (identical recipe for any Zelda64 ROM)

### 2.1 Identify the cartridge image

The local fixture is
`Zelda64N64\Legend of Zelda, The - Ocarina of Time (USA) (Rev A).n64`, 33,554,432 bytes (`0x2000000`)
[V: `local:prep_rom.py` output]. Its first four bytes are `37 80 40 12`, i.e. the **16-bit byteswapped
(.v64)** byte order, *not* `.z64`:

| first 4 bytes | byte order | conversion to big-endian `.z64` |
|---|---|---|
| `80 37 12 40` | `.z64` (big endian) | none |
| `37 80 40 12` | `.v64` (16-bit byteswapped) | swap every adjacent byte pair |
| `40 12 37 80` | `.n64` (little endian) | reverse every 4-byte word |

Conversion is done on a **copy** under scratch (`local:prep_rom.py` writes
`scratch/n64/work/oot/oot-us-reva.z64`; the user fixture is never modified) [V: `local:prep_rom.py`].
After conversion:

| value | measured |
|---|---|
| converted-file MD5 | `721fdcc6f5f34be55c43a807f2a16af4` |
| converted-file SHA1 | `d3ecb253776cd847a5aa63d859d8c89a2f37b364` |
| fixture-as-supplied MD5 / SHA1 | `a9a86a09677b0394f15c62ca60906fbd` / `18cd0eb65914a21d8fa08dfe71c29d865e9d728a` |
| header `0x3B..0x3E` game code | `CZLE` |
| header `0x3E` country | `0x45` (USA) |
| header `0x3F` version | `0x01` |

`721fdcc6f5f34be55c43a807f2a16af4` is the second MD5 listed for **ntsc-1.1** in the zeldaret/oot README
version table (`oot/README.md:30-33`), so this cartridge is **OoT NTSC 1.1 (USA Rev A)**; the decomp
supports it as `VERSION=ntsc-1.1` and even carries its baserom description in-tree
(`oot/baseroms/ntsc-1.1/{config.yml,segments.csv,checksum-US.md5,…}`) [V]. Identification rule for any
Zelda64 image: byteswap to `.z64`, MD5 it, and look the MD5 up in the corresponding decomp README
version table (`oot/README.md:30-47`, MM: `mm/README.md`) — do not trust the filename.

### 2.2 dmadata: the ROM's own file table

Zelda64 retail ROMs are a collection of **Yaz0-compressed** files described by a DMA table (`dmadata`).
The table's ROM offset is per-version: `0x7430` for OoT ntsc-1.1
(`oot/baseroms/ntsc-1.1/config.yml:4`; MM n64-us `0x1A500`, MM n64-jp-1.1 `0x1C050`,
`mm/baseroms/{n64-us,n64-jp-1.1}/config.yml:1`) [V]. Each entry is four big-endian `u32`
[V `oot/tools/dmadata.py:14-60`]:

```c
typedef struct {            // offset  size
    /* 0x00 */ uintptr_t vromStart;   // 4   offset in the DECOMPRESSED image ("VROM")
    /* 0x04 */ uintptr_t vromEnd;     // 4
    /* 0x08 */ uintptr_t romStart;    // 4   offset in the compressed ROM
    /* 0x0C */ uintptr_t romEnd;      // 4   != 0 => Yaz0 blob at [romStart, romEnd)
} DmaEntry;                          // 0x10
```

Rules used by `oot/tools/decompress_baserom.py:56-102` and by this task's `local:extract_oot.py` [V]:

* the entry list ends at the first all-zero entry (`oot/tools/dmadata.py:69-81`);
* `romStart == romEnd == 0xFFFFFFFF` marks a **SYMS** entry — a zero-filled region used only to record
  subfile boundaries inside a compressed archive (`oot/tools/dmadata.py:50-60`); OoT ntsc-1.1 contains
  **none** [V measured];
* if `romEnd != 0` the file at `[romStart, romEnd)` is a **Yaz0** stream that decompresses to
  `vromEnd - vromStart` bytes; otherwise the bytes are stored raw at `romStart`;
* write each file at its `vromStart` in a sparse image ("decompressed ROM", addressed by VROM offsets).

Yaz0 container [V `oot/tools/decompress_baserom.py:29-37` calling `crunch64.yaz0.decompress`; format
independently re-implemented at `local:extract_oot.py:yaz0_decompress`]:

```
0x00 magic "Yaz0"
0x04 u32 big-endian decoded size
0x08 8 reserved bytes (zero)
0x10 groups: control byte (bit 7 = first chunk), then 8 chunks:
       bit set   -> one literal byte
       bit clear -> 2 bytes b1,b2: dist = (((b1&0xF)<<8)|b2)+1,
                    len  = (b1>>4)+2 if (b1>>4)!=0 else next byte + 0x12
                    copy len bytes from output[-dist] (overlapping copy is legal and required)
```

**Measured OoT ntsc-1.1 dmadata result** [V `local:extract_oot.py`, `local:verify_rom.py`]: 1510 entries,
1456 of them Yaz0-compressed; the decompressed image is `0x347F000` = 55,046,144 bytes
(= `round_up(last.vromEnd, 12)`).

The decomp's published "decompressed baserom" MD5 is **not** just the sparse image: its
`update_crc()` re-computes the CIC-X105 boot checksum and patches ROM header `0x10..0x18`. Measured
without that patch the image MD5 is `51d96f45d4358c316ab6d19d02df7484`; **with** the patch it is exactly
the decomp's `baseroms/ntsc-1.1/checksum-US.md5`, `a11496a4abcd9f173f2f2a342a6370d2`
(header CRC goes `d43da81f021e1e19` → `9340c393676eec50`) [V: `local:verify_rom.py` reproduces the
decomp's MD5 with `crunch64.yaz0` + `ipl3checksum.CICKind.CIC_X105`; this also validates the independent
Yaz0 → dmadata implementation]. The patch only touches bytes `0x10..0x18`, i.e. inside `makerom`; every
audio segment below is byte-identical with or without it.

### 2.3 The four audio segments (measured)

`segments.csv` lists one name per dmadata entry, in dmadata order (`oot/baseroms/ntsc-1.1/segments.csv`;
1510 data rows) [V]. The audio-relevant rows for OoT ntsc-1.1 are:

| idx | name | VROM range in decompressed image | size | MD5 |
|---|---|---|---|---|
| 3 | `Audiobank` | `0x0000D390..0x00029DE0` | `0x1CA50` (117,328) | `339614255f179a1e308d954d8f7ffc0a` |
| 4 | `Audioseq` | `0x00029DE0..0x00079470` | `0x4F690` (325,264) | `dfae5aa88fd8a035c4ec7c452f314c83` |
| 5 | `Audiotable` | `0x00079470..0x004D9F40` | `0x460AD0` (4,590,288) | `765b86f0032a48906be188453cea40af` |
| 27 | `code` | `0x00A87000..0x00B8AEF0` | `0x103EF0` (1,064,688) | `1d3f89531a858d95a685a5dcf323ac97` |

This independently-written extractor's segment MD5s are identical to the ones produced by
zeldaret/oot's own `decompress_baserom.py → extract_baserom.py` route (checked by reproducing the
decomp's whole-image MD5 and by the n64-census teammate's separate extraction: its 109 extracted
sequence files are byte-identical to this document's, and its
`scratch/n64/work/census/oot/extract_manifest.json` independently reports
`crc_reproduced: true`, `rom_md5_decompressed = a11496a4…`) [V cross-check, 2026-11-08].

### 2.4 Where the four descriptor tables are: symbol addresses are version data

The tables are ordinary globals in the `code` segment. The decomp keeps their **VRAM addresses**
per-version, so no ROM scanning is needed — subtract the code segment's VRAM base:

```
code_vram = 0x800110A0                    (oot/baseroms/ntsc-1.1/segments.csv, row "code")
table_code_offset = symbol_vram - code_vram
```

OoT ntsc-1.1 (`oot/baseroms/ntsc-1.1/config.yml:47-55`) [V]:

| symbol | VRAM | `code+` | measured table |
|---|---|---|---|
| `gSoundFontTable` | `0x80113900` | `0x102860` | 38 entries |
| `gSequenceFontTable` | `0x80113B70` | `0x102AD0` | 448 raw bytes (`0x1C0`) |
| `gSequenceTable` | `0x80113D30` | `0x102C90` | 110 entries |
| `gSampleBankTable` | `0x80114420` | `0x103380` | 7 entries |

(`gSequenceFontTable` is **not** an AudioTable; its length is defined by the next symbol:
`seq_font_len = gSequenceTable - gSequenceFontTable = 0x1C0`, exactly as
`oot/tools/audio/extraction/audio_extract.py:335-340` computes it.) MM's equivalents, for a future MM
import — measured from the MM decomp's version files [V]:

| symbol | MM n64-us (`code_vram 0x800A5AC0`) | MM n64-jp-1.1 (`code_vram 0x800A75E0`) |
|---|---|---|
| `gSoundFontTable` | `0x801E1180` | `0x801DFA80` |
| `gSequenceFontTable` | `0x801E1420` | `0x801DFD10` |
| `gSequenceTable` | `0x801E1630` | `0x801DFF20` |
| `gSampleBankTable` | `0x801E1E40` | `0x801E0730` |
| dmadata start | `0x1A500` | `0x1C050` |

(`mm/baseroms/n64-us/config.yml:1-8`, `mm/baseroms/n64-jp-1.1/config.yml:1-8`,
`mm/baseroms/{n64-us,n64-jp-1.1}/segments.csv`.) The symbol table is therefore the ROM-version
fingerprint: same game, different version → same algorithm, different four numbers.

### 2.5 End-to-end recipe (what this document's data was produced with)

```
1. copy ROM -> scratch; byteswap if needed (§2.1)                     local:prep_rom.py
2. MD5 the .z64; identify version from decomp README table             md5 721fdc… => ntsc-1.1
3. read dmadata at 0x7430; walk entries                               oot/tools/dmadata.py
4. build the decompressed image: Yaz0-decompress compressed entries,
   copy raw entries, place at vromStart                                local:extract_oot.py
5. (verification only) patch CIC-X105 header CRC, compare MD5
   to baseroms/ntsc-1.1/checksum-US.md5 = a11496a4…                    local:verify_rom.py
6. slice segments by segments.csv order/name:
   code index 27, Audiobank index 3, Audioseq index 4, Audiotable index 5
7. code_seg[gXxxTable - 0x800110A0] is an AudioTable; walk it (§3)     local:extract_oot.py
   - sequence table entries: data = Audioseq[header.romAddr + entry.romAddr .. +entry.size]
   - soundfont entries:      Audiobank[header.romAddr + entry.romAddr …]
   - samplebank entries:     Audiotable[header.romAddr + entry.romAddr …]
   - zero-size entry = pointer: entry.romAddr is another entry index, not an offset
8. sequence-font table: raw bytes between gSequenceFontTable and gSequenceTable (§3.4)
```

Result artefacts (all under `scratch/`, gitignored, never committed): `local:oot-us-reva.z64`,
`local:segments/{code,Audiobank,Audioseq,Audiotable,sequence_font_table.bin}`,
`local:seq/seq_<n>[.prg].aseq` (109 files = 325,264 B), `local:tables/*.txt` (full table dumps),
`local:census_oot.json` + `local:opcode_table.md` + `local:census_summary.txt` (census, §10),
`local:vadpcm_test.py` (VADPCM vectors, §8). Here `local:` means `scratch/n64/work/oot/` **only**; the
n64-census team's authoritative artifacts (including `census_oot.json`) live under
`scratch/n64/work/census/` and are cited by full path in §10/§12 (see also docs/170 §10).

### 2.6 What the decomp ships vs. what it extracts

* **Ships in git** (documentation): the four hand-authorable MML programs as *source text* —
  `oot/assets/audio/sequences/seq_{0,1,2,109}.prg.seq` (670,674 / 97,694 / 9,415 / 49,065 bytes) — plus
  their font includes, and the table *builders* (`oot/src/audio/tables/*.c`). These are MML source
  (`#include "aseq.h"`, `.startseq Sequence_N`, byte-annotation comments `/* 0x… [..] */`), not ROM
  binaries [V: files begin with `#include "aseq.h"`]; `oot/tools/extract_audio.py:34-36` marks
  `handwritten_sequences = (0, 1, 2, 109)` and the extractor deliberately skips disassembling them.
* **Does not ship**: the ROM itself, the extracted assets (`assets/audio/{sequences,soundfonts,samplebanks}`
  are produced by `oot/tools/extract_audio.py … --write-xml` from a user-supplied baserom and are
  gitignored), or the raw sequence binaries for the other 105 sequences. Those are generated as MML
  `.seq` by `tools/audio/extraction/disassemble_sequence.py` from ROM bytes.
* The MM decomp ships only `assets/audio/sequences/seq_{0,1}.prg.seq` (handwritten = `(0, 1)`,
  `mm/tools/extract_audio.py:34-36`); MM's other 123 entries are extracted the same way [V].
* The user's `Zelda64N64/*.miniusf` + `NUS-CZLE-USA.usflib` set is **not** an extracted-asset set: per
  the USF specification a USF/miniUSF is a PSF-style container (`version 0x21`) whose reserved area holds
  a **sparse "SR64" ROM image** and/or a Project64 v1.4 savestate
  (`scratch/n64/usf_spec.txt:6-70`) [C: hcs64 USF spec v1.2]. Decoding it yields ROM bytes and RDRAM,
  i.e. it reproduces the cartridge view (useful as an oracle for §2.5), **not** sequence/soundfont files.
  The 8,192-byte difference between the user's 32 MiB `.n64` and a full cartridge is not an issue: the
  file is the complete 32 MiB image [V: size check].

---

## 3. AudioTable: the four descriptor tables

### 3.1 AudioTable header and entry (byte-exact)

From `oot/tools/audio/extraction/audio_tables.py:25-107` (struct definitions marked with their exact
field offsets and sizes; the same layout is used for all four tables and for the runtime parser in
`oot/include/audio.h`) [V]:

```c
typedef struct {                 // offset  size
    /* 0x00 */ s16 numEntries;        // 2   count of 0x10-byte entries following the header
    /* 0x02 */ s16 unkMediumParam;    // 2   always 0 in OoT (measured: all four tables)
    /* 0x04 */ u32 romAddr;           // 4   base added to every entry's romAddr; 0 in OoT (measured)
    /* 0x08 */ char pad[0x8];         // 8   all zero (asserted by the extractor)
} AudioTableHeader;                  // 0x10

typedef struct {                 // offset  size
    /* 0x00 */ u32 romAddr;           // 4   offset inside the target data segment (or target entry index)
    /* 0x04 */ u32 size;              // 4   byte length (0 => pointer entry, see §3.3)
    /* 0x08 */ s8  medium;            // 1   AudioStorageMedium (enum below)
    /* 0x09 */ s8  cachePolicy;       // 1   AudioCachePolicy (enum below)
    /* 0x0A */ s16 shortData1;        // 2   table-specific (see §3.2)
    /* 0x0C */ s16 shortData2;        // 2   table-specific
    /* 0x0E */ s16 shortData3;        // 2   table-specific (numSfx for soundfonts)
} AudioTableEntry;                   // 0x10
```

Total table size = `0x10 + 0x10 * numEntries`. All fields are **big-endian** (the ROM layout is N64
big-endian, and the extraction code uses `struct.unpack(">…")` throughout) [V].

`medium` values [V `oot/tools/audio/extraction/audio_tables.py:12-16`]:

| value | enum | meaning |
|---|---|---|
| 0 | `MEDIUM_RAM` | resident in RDRAM |
| 1 | `MEDIUM_UNK` | unused |
| 2 | `MEDIUM_CART` | **normal retail case** (all OoT entries measured = 2) |
| 3 | `MEDIUM_DISK_DRIVE` | 64DD only |

`cachePolicy` values [V `oot/tools/audio/extraction/audio_tables.py:18-23`, documented meaning in
`oot/include/audio.h:124-130`]:

| value | enum | load policy |
|---|---|---|
| 0 | `CACHE_LOAD_PERMANENT` | loaded once into the permanent pool |
| 1 | `CACHE_LOAD_PERSISTENT` | into the persistent cache |
| 2 | `CACHE_LOAD_TEMPORARY` | normal, evictable (most sequences) |
| 3 | `CACHE_LOAD_EITHER` | reusable from either cache |
| 4 | `CACHE_LOAD_EITHER_NOSYNC` | either cache, without synchronous load (all OoT sample banks) |

(Do not confuse `AudioCacheLoadType` (entry `cachePolicy`, 0..4 above) with `AudioCacheType`
(`oot/include/audio.h:117-122`) and `AudioLoadStatus` (`:132-139`), which are runtime states.)

### 3.2 `shortData1/2/3` are per-table unions, not padding

The same 6 bytes mean different things in the three tables [V `oot/tools/audio/extraction/audio_tables.py:44-60`
and the table builders]:

| table | `shortData1` (0x0A) | `shortData2` (0x0C) | `shortData3` (0x0E) |
|---|---|---|---|
| sequence | hi byte `sampleBank1`, lo byte `sampleBank2` — both 0 in the builder (`oot/src/audio/tables/sequence_table.c` writes literal 0,0,0) | unused | unused |
| soundfont | `(sampleBankNormalId << 8) \| sampleBankDDId` | `(numInstruments << 8) \| numDrums` | `numSfx` (s16) |
| samplebank | 0 | 0 | 0 |

The builders show the packing directly: `oot/src/audio/tables/soundfont_table.c` entry macro writes
`((sampleBankNormal) << 8) | (sampleBankDD)`, `((nInstruments) << 8) | nDrums`, `(nSfx)`; the
samplebank and sequence builders write zeros [V].

### 3.3 Zero-size entries are pointers (table aliases)

An entry with `size == 0` is not an empty file; `romAddr` is then an **index into the same table**, and
the real data is the pointed-to entry's [V `oot/tools/audio/extraction/audio_extract.py:229-243`
(sequence), `:64-69` (sample bank), `:283-299` (font-consistency check)]. OoT measured:

* sequence table: 110 entries, **109 real + 1 pointer**: index **87 = `NA_BGM_FILE_SELECT`** points to
  index **40 = `NA_BGM_GREAT_FAIRY`** [V `local:extract_oot.py`; matches
  `oot/include/tables/sequence_table.h:110` `DEFINE_SEQUENCE_PTR(NA_BGM_GREAT_FAIRY, NA_BGM_FILE_SELECT, …)`];
* sample bank table: entry **1** is a pointer to entry **0** (bank 0 is the huge "general" bank; bank 1
  is its DD/no-DD alias) [V `local:tables/samplebank_table.txt`].

When following a pointer the loader also uses the *target's* `medium`/`cachePolicy`; OoT's builders still
emit the stated policy on the pointer entry, and the extractor checks that the fonts reported for pointer
and target are identical (`audio_extract.py:283-299`) [V].

### 3.4 `gSequenceFontTable`: the per-sequence font list

Not an AudioTable. It is a flat blob addressed from a `u16` array, one `u16` per sequence table entry
[V `oot/tools/audio/extraction/audio_extract.py:212-232`]:

```
u16 offset[seqId]                       // big-endian, relative to start of gSequenceFontTable
at offset: u8 numFonts, then numFonts × u8 fontIds   // ids index gSoundFontTable
```

OoT ntsc-1.1: table length 448 B, 110 `u16` entries = 220 B of offsets, the rest font-id lists [V].
Measured examples: sequence 0 (GENERAL_SFX) lists fonts `[1, 0]`; sequence 1 (NATURE_AMBIENCE) `[2]`;
the shared field/dungeon sequences 2…~84 list font `[3]`, and later sequences carry per-sequence font
ids (e.g. 85 `[22]`, 86 `[19]`, 94 `[32]` — Appendix A has all 110 rows). The alias at 87 lists `[9]`,
which equals its target 40's list `[9]`, satisfying the extractor's pointer/target font-consistency check
(`oot/tools/audio/extraction/audio_extract.py:283-299`) [V `local:tables/sequence_table.txt`].
At runtime the engine maps a `font` command argument through
`gAudioCtx.sequenceFontTable[2*seqId]` (see `oot/src/audio/internal/seqplayer.c:1352-1356` and
`:1481-1485`, where the low bits of a channel `font`/`fontinstr` argument select the *nth* font id of the
list) [V].

### 3.5 The four OoT tables, measured

* **`gSequenceTable`** — 110 entries (109 real, 1 pointer), `unkMediumParam = 0`, header `romAddr = 0`,
  pad zero. Sizes sum to 325,264 B = the `Audioseq` segment size. Full 110-row dump:
  Appendix A of this document; machine dump `local:tables/sequence_table.txt` [V].
* **`gSoundFontTable`** — 38 entries, all real, `medium = 2`, cache 0/1/2; `sampleBankNormalId` ranges
  0..6, `sampleBankDDId = 0xFF` for every entry (no 64DD bank); instrument counts 2..92, drum counts
  0/1/4/64, SFX-list counts 0/41/136; sizes 0x100..0x3AA0 (sum 117,328 B = the `Audiobank` segment size
  [V: 38 rows sum exactly]). Full dump `local:tables/soundfont_table.txt` (reproduced in §7.6).
* **`gSampleBankTable`** — 7 entries, `medium = 2`, cache 4 (`CACHE_LOAD_EITHER_NOSYNC`), short data
  zero; entry 1 is a pointer to 0; the six real banks' sizes sum to 4,590,288 B = the `Audiotable`
  segment size [V]. Full dump reproduced in §7.7.
* **`gSequenceFontTable`** — 448 raw bytes (§3.4) [V].

A minimal walker in pseudocode (note `romAddr` of the *header* is a segment-relative base, and OoT has
it 0; the JSON-ish notation is from `local:extract_oot.py:load_tables`):

```
def audio_table(code, off):
    n, unk, base = be16(code, off), be16(code, off+2), be32(code, off+4)
    assert code[off+8:off+16] == zeros
    for i in range(n):
        e = code[off+16+16*i : off+32+16*i]
        yield Entry(rom  = be32(e,0), size = be32(e,4),
                    medium = s8(e,8), cache = s8(e,9),
                    short1 = be16(e,10), short2 = be16(e,12), short3 = be16(e,14))

seq_table  = audio_table(code_seg, 0x102C90)   # OoT ntsc-1.1
sf_table   = audio_table(code_seg, 0x102860)
sb_table   = audio_table(code_seg, 0x103380)
seq_fonts  = code_seg[0x102AD0 : 0x102AD0 + (0x102C90-0x102AD0)]

for i, e in seq_table:
    if e.size == 0: e = seq_table[e.rom]          # pointer entry
    seq_bytes = Audioseq[e.rom : e.rom + e.size]  # header.romAddr is 0, so no extra add
```

**Disambiguation that bites implementers:** the `romAddr` in the *header* is the base; the extractor
writes `entry.data(segment, header.romAddr)`, i.e. `incbin(segment, entry.romAddr + header.romAddr,
entry.size)` (`oot/tools/audio/extraction/audio_tables.py:64-65`, called as
`entry.data(audioseq_seg, sequence_table.rom_addr)` in `audio_extract.py:232`). For OoT all three headers
report `romAddr = 0`, so entry offsets are directly segment-relative. Verify the invariant "sum of real
entry sizes == segment size" after slicing; it caught nothing in OoT but is the cheapest extraction sanity
check there is.

---

## 4. Sequence container and execution model

### 4.1 Sections, contexts, call stack

A sequence file is a flat byte string interpreted in **three parallel execution contexts** plus five
data-only section kinds. The authoritative description is the assembler header itself
(`oot/include/audio/aseq.h:1-51`, quoted structure at `:8-19`) [V]:

| context/section | spawned by | parallel? | role |
|---|---|---|---|
| `.sequence` / SEQ | — (entry point at offset 0) | one per player | starts/stops channels, sets global tempo/volume/transposition, runs sequence-level control flow and MML arithmetic |
| `.channel` / CHAN | `ldchan`/`rldchan` (SEQ) | up to 16 | maps 1:1 to a MIDI channel; controls instrument/font, volume, pan, bend, vibrato, reverb, envelope, filters; owns up to 4 layers |
| `.layer` / LAYER | `ldlayer`/`rldlayers` (CHAN) | up to 4 per channel | emits notes (note commands live here) and per-layer transposition/pan/envelope/portamento |
| `.table` | `dyncall`/`dyntbl` references | — | u16 array of section offsets used by dynamic calls (a jump table) |
| `.array` | `ldseq`/`ldseqtoptr`/`ldshort*arr` references | — | arbitrary data read by sequence IO instructions |
| `.envelope` | `env` references | — | list of `s16 delay, s16 target` ADSR points |
| `.filter` | `ldfilter` references | — | 8 × s16 IIR filter coefficients |
| `.buffer` | no direct reference | — | arbitrary data (this is what §10's UNKNOWN bytes are) |

Execution starts at byte 0 in SEQ context with no channels/layers running (`aseq.h:21`). The MML
instruction pointer is one `SeqScriptState` per context (`oot/include/audio.h:320-326`):

```c
typedef struct SeqScriptState {
    /* 0x00 */ u8* pc;          // program counter
    /* 0x04 */ u8* stack[4];    // return addresses (calls and loops share the stack)
    /* 0x14 */ u8 remLoopIters[4];
    /* 0x18 */ u8 depth;
    /* 0x19 */ s8 value;        // "TR": the one arithmetic register
} SeqScriptState;               // 0x1C
```

Call/loop nesting is limited to **4**, shared by calls and loops (`aseq.h:32-36`; the runtime
`stack[4]`/`depth` enforcement is in `oot/src/audio/internal/seqplayer.c:194-262`); a `loop` pushes the
return address, `loopend` decrements and either jumps back or pops; `break` pops without jumping
(`seqplayer.c:214-230`). Control flow for all three contexts goes through the same handler, with
`cmd >= 0xF2` meaning "control-flow family" (`seqplayer.c:171-262`, called from the SEQ loop at
`:1879-1892`, the channel loop at `:1305-1318`, and the layer loop at `:719-728`).

The three contexts are *not* re-entrant: a channel that is currently executing its script has a
`delay` counter; a layer likewise. Per audio tick the engine runs: each enabled sequence player
(sequence script + channel scripts + layer scripts) then the note pool (`oot/src/audio/internal/
synthesis.c:167-178` runs that whole block `ticksPerUpdate` times per audio frame, see §4.3).

### 4.2 Byte encodings used by the language

All multi-byte values are **big-endian**. Four encodings occur [V]:

1. **Fixed** `u8`/`s8`/`u16`/`s16` as listed per opcode in §5.
2. **Bit-packed operands** — the low bits of the *opcode byte* itself carry the argument; the rest of
   the byte is the command id. Example: SEQ `testchan` is `0x00 | channel` (low 4 bits), LAYER note
   commands use the top 2 bits for the variant and the low 6 bits are the pitch
   (`aseq.h:858-890` `_wr_cmd_id`, and the per-op `_check_arg_bitwidth` macros).
3. **`var` (MIDI-style variable-length u16)** for delays: one byte if < 0x80, otherwise two bytes
   `(0x80 | hi7), lo8` (`aseq.h:789-803`). Decoder: `oot/src/audio/internal/seqplayer.c:587-598`
   (`AudioSeq_ScriptReadCompressedU16`); disassembler equivalent `disassemble_sequence.py:192-201`.
   `var` is only legal where the spec says so (delays, layer portamento time, layer `ldelay`), and the
   disassembler warns when a value < 128 unnecessarily uses the long form (measured: 10 such sites in
   the OoT corpus, 9 in seq 0 + 1 in seq 1 [V `local:census_summary.txt`]).
4. **Sample-bank/section offset** — a bare `u16` big-endian *byte offset into the current sequence data*
   (all pointers in this format are sequence-relative, not RAM addresses; the loader adds
   `SequencePlayer.seqData`, `seqplayer.c:211` etc.).

### 4.3 Tick and tempo law (implement this exactly)

There are two time bases: **audio frames** (60 Hz nominal, one AI buffer) and **sequence ticks**
(audio frames are split into `ticksPerUpdate` ticks). Each tick performs one pass of the script
interpreter; a `delay N` blocks for N ticks. Tempo decides how many tick-passes actually advance the
script.

Constants and per-version/region values [V]:

| quantity | value for OoT NTSC | source |
|---|---|---|
| `SEQTICKS_PER_BEAT` | **48** | `oot/include/audio.h:28` |
| `REFRESH_RATE_NTSC / DEVIATION` | 60 / `1.00278` | `oot/include/audio.h:13-21` |
| audio spec used (spec 0) | 32000 Hz, 1 tick-set, 24 notes, 4 players | `oot/src/audio/game/session_config.c:64-65` (`gAudioSpecs[18]`, first row; `gAudioSpecId = 0`) |
| `samplesPerFrameTarget` | `ALIGN16(32000/60)` = **544** | `oot/src/audio/internal/heap.c:970-971` |
| `ticksPerUpdate` | `((544+16)/0xD0)+1` = **3** | `heap.c:974-975` |
| `maxTempo` | `ticksPerUpdate * (60*1000*48) / 48 / (1000*1.00278/60)` = **10770** | `heap.c:997-1000`, integer-truncated; equals **224.375 BPM** |
| default tempo | 120 BPM ⇒ `tempo = 5760` | `seqplayer.c:2191-2193` |

The tempo interpreter (`oot/src/audio/internal/seqplayer.c:1854-1864`) [V]:

```
each tick-call:  tempoAcc += tempo + tempoChange          // both u16, signed add for change
                 if (tempoAcc <  maxTempo) return         // script does NOT advance this tick
                 tempoAcc -= maxTempo                     // script advances exactly one command-batch
```

`tempo`/`tempoChange` are set by the SEQ opcodes `tempo`/`tempochg`: `tempo = bpm_u8 * 48`
(clamped to `maxTempo`, minimum 1; `seqplayer.c:1923-1936`). Effective tick rate is therefore

```
script ticks per second = tickCallsPerSecond * (tempo + tempoChange) / maxTempo
tickCallsPerSecond      = ticksPerUpdate * audio-frame rate = 3 * ~60 = ~180
```

which by construction is `48` ticks per beat (i.e. `0.8 * BPM` ticks/second, tick = `1.25/BPM`
seconds); the `1.00278` deviation constant compensates NTSC/PAL refresh so the musical beat does not
drift. Max playable tempo = 224 BPM (larger `tempo` values clamp); a negative `tempoChange` can push
the sum negative and effectively stall the script — `0xDC tempochg` is signed (`seqplayer.c:1934-1936`).
A `delay N`/note duration of N ticks is `N * 60/(48*BPM)` seconds. Note that when the tempo gate above
fails the routine returns **before** the channel loop (`seqplayer.c:2141-2145`), so channel and layer
delays also advance only on tick-calls that pass the tempo gate — all three levels share one tick
clock, only their counters differ.

`delay`/note durations are stored in `u16` fields and saturate; `layer` note durations may be computed
from the sample (see note commands §5.3).

### 4.4 What the player keeps per context (structures to implement)

Offsets/sizes are from `oot/include/audio.h` [V]; a reader implementing a player needs at least these
fields (names as in the decompilation; "MO" = MIDI-ish mapping used in §9):

| struct | size | fields you must model |
|---|---|---|
| `SeqScriptState` | 0x1C | `pc`, `stack[4]`, `remLoopIters[4]`, `depth`, `value` (§4.1) |
| `SequencePlayer` | 0x160 | `tempo`, `tempoAcc`, `tempoChange`, `transposition`, `delay`, `fadeTimer`, `seqData`, `fadeVolume`, `fadeVolumeScale`, `muteVolumeScale`, `volume`, `bend`, `channels[16]`, `scriptState`, `shortNoteVelocityTable`, `shortNoteGateTimeTable`, `notePool`, `skipTicks`, `scriptCounter`, `seqScriptIO[8]` (`audio.h:328-369`) |
| `SequenceChannel` | ~0x? (≥0x80) | `largeNotes`, `muteBehavior`, `targetReverbVol`, `notePriority`, `fontId`, `reverbIndex`, `bookOffset`, `newPan`, `panChannelWeight`, `gain`, `velocityRandomVariance`, `gateTimeRandomVariance`, `vibratoRate*/Depth*` start/target/delay, `vibratoDelay`, `delay`, `transposition`, `volumeScale`, `volume`, `pan`, `appliedVolume`, `freqScale`, `dynTable`, `instrument`, `adsr`, `stereo`, `notePool`, `scriptState` (`audio.h:426-489`) |
| `SequenceLayer` | 0x80 | `continuousNotes`, `ignoreDrumPan`, `stereo`, `instOrWave`, `gateTime`, `semitone`, `portamentoTargetNote`, `pan`, `notePan`, `delay`, `gateDelay`, `delay2`, `portamentoTime`, `transposition`, `shortNoteDefaultDelay`, `lastDelay`, `adsr`, `portamento`, `note`, `freqScale`, `bend`, `velocitySquare`, `noteVelocity`, `noteFreqScale`, `instrument`, `tunedSample`, `channel`, `scriptState`, `listItem` (`audio.h:491-520`) |
| `AdsrSettings` / `AdsrState` | 0x8 / 0x20 | current envelope pointer + decay index / runtime envelope phase (§4.5) |
| `Portamento` | 0xC | `mode` (bit 7 = "special"), `cur`, `speed`, `extent` (`audio.h:176-181`) |

> **Correction (2026-11-09, implementation round N1; measured against the decomp's enable paths).** A
> sequence/player RESTART does **not** re-initialise channel state. Both SM64's `sequence_channel_enable`
> and OoT's `AudioSeq_SequenceChannelEnable` reset only enabled/finished/depth/pc/delay and free the
> channel's layers: the channel's `largeNotes`, transposition, instrument/font, volume, pan, reverb,
> vibrato and gate state PERSIST across the restart. Only the sequence's first `initchannels`/channel
> enable initialises them. A parser that resets them per restart decodes a restarted channel's layers in
> the wrong note mode and desynchronises the whole stream — the shipped walker keeps a once-initialised
> `ChannelRuntime` for exactly this (`mml_seq.cpp`, `walkChannelSpawn`'s `initialized` latch).

### 4.5 Envelopes, filters, tables and arrays

* **Envelope list** (`oot/include/audio.h:183-186`): a list of `s16 delay, s16 target` pairs terminated
  by a special delay value: `0` = disable/unused, `-1` = hang, `-2` = goto (target is an index? the
  disassembler prints `goto %d`), `-3` = restart (`oot/tools/audio/extraction/disassemble_sequence.py:
  1183-1201`; the constants are `ADSR_DISABLE/ADSR_HANG/ADSR_GOTO/ADSR_RESTART`, see
  `oot/include/audio/soundfont_file.h:9-14`). `env` points at such a list relative to the sequence start
  (channel `env`: `seqplayer.c:1426-1429`; layer `env`: `:822-828`, where the second operand byte is the
  decay/release rate).
* **Filter** (`aseq.h:596-604`, `oot/include/audio.h` filter fields): a buffer of 8 × s16 coefficients
  loaded with `ldfilter`, activated by `filter <lowpass:u4> <highpass:u4>` (nibbles packed in one byte),
  freed by `freefilter`. Channel `ldseqtoptr` and `ptradd`/`ptrtodyntbl` let sequences synthesize filter
  addresses at runtime.
* **Tables** (`.table`): u16 entries holding sequence-relative offsets of channel or layer sections, used
  by `dyncall <table>` (SEQ) and `ldseqtoptr`/`dyntbl` (CHAN). Because nothing distinguishes a table's
  extent from code, a disassembler needs external table locations — the decomp keeps them in
  `oot/tools/extract_audio.py:158-186` (`seq_disas_tables`), which is also where the four handwritten
  programs' tables are declared [V]. Sequences 0 (7 channel tables), 1 (7 layer tables), 2 (2 tables),
  109 (1 channel table) are the only ones with table metadata in OoT; measured TABLE fragment bytes:
  2,838 B total (§10).
* **Arrays** (`.array`/`.buffer`): raw data; `ldseq` (SEQ) loads a `u16` pointer into an IO port slot
  (§5.1), `ldseq <ptr>` (CHAN) loads the byte `SEQ[ptr + TR]` into TR, `ldshortvelarr`/
  `ldshortgatearr` install 16-entry velocity/gate tables for short-note mode, `ldseqtoptr` loads
  `SEQ[ptr + 2*TR]` into TP (`seqplayer.c:1524-1527`, `:1657-1660`, `:2005-2014`).
* **`short` / `noshort` mode** (CHAN 0xC3/0xC4): selects whether LAYER note commands carry their own
  duration/velocity (`largeNotes = true`, default after `noshort`) or use the channel's short-note
  default delay plus table values (`largeNotes = false`). **Measured: the entire OoT music corpus uses
  `noshort` (915 executions) and never executes `short` or any `shortdvg/shortdv/shortvg` layer
  command** [V §10] — but an OoT importer should still decode the short-note forms because the
  ASM data format allows them (e.g. SFX-driven sequences might in a mod).

### 4.6 Note timing, velocity and gate (layer)

Layer script processing per tick (`oot/src/audio/internal/seqplayer.c:596-639`) [V]:
`delay > 1` → decrement; if the layer is muted and `delay <= gateDelay` it decays the note. Otherwise:
decay previous note (unless `legato`), fetch next command; when a note command appears, step 3 reads its
operands (`:1072-1186`), step 4 selects instrument/sample and computes frequency/portamento
(`:861-1067`), step 5 allocates the note (`:661-697`).

* Large-note forms: `notedvg pitch, delay, velocity, gateTime`; `notedv pitch, delay, velocity`;
  `notevg pitch, velocity, gateTime` (delay = previous `lastDelay`). `pitch` is 6 bits in the opcode
  byte (`PITCH_A0 = 0 … PITCH_AF0 = 127`, `aseq.h:90-217`), then transposition from sequence + channel +
  layer is added (semitones) and must stay < 0x80 or the layer mutes (`seqplayer.c:936-943`).
  `velocitySquare = (velocity/127)^2` (`seqplayer.c:1113-1116`); `gateTime` is a percentage of the note
  duration: the note is released when `delay <= gateDelay` (`seqplayer.c:607-613`).
* `ldelay n`: sets `delay` = n ticks and mutes until then (`seqplayer.c:1081-1086`).
* If `delay == 0` on a note command, the duration is synthesized from the sample's loop end:
  `delay = (loop.header.end * tempo * unk_2870 / freqScale) + 1` clamped to `0x7FFE`
  (`seqplayer.c:1035-1049`; `unk_2870` is set in `heap.c:1002-1005`) — this is the only case where
  tempo changes the *space* between notes rather than their musical duration, so an importer that wants
  note timing to be tempo-independent should treat delay-0 notes carefully.
* Portamento (`portamento mode, target, time`): sets `layer->portamentoTargetNote = target + transposes`
  and computes a frequency ramp; modes 1..5 and the bit-7 "special" variant select direction/behaviour
  and speed formula (`seqplayer.c:951-1014`, `PORTAMENTO_*` constants). Special mode's `time` is a u8;
  otherwise it is a `var`. `noportamento` clears it. Measured 752 portamento commands in OoT music.
* `legato`/`nolegato` keep the same note across successive notes when the tuned sample is unchanged
  (`continuousNotes`; `seqplayer.c:751-760`, `:670-688`).
* `notepan` (0..127) and `nodrumpan` override drum-derived pan (`seqplayer.c:731-738`, `:830-832`).
* `bendfine` uses the fine (two-semitone) bend table, same table as channel `bendfine`
  (`seqplayer.c:838-841`, `:1402-1407`; tables `gBendPitchTwoSemitonesFrequencies`,
  `gBendPitchOneOctaveFrequencies` in `oot/src/audio/internal/data.c`).

### 4.7 Channel and sequence mixing laws

Channel opcode handlers are the single authority for these (`seqplayer.c:1320-1820`); the ones worth
spelling out for an implementer [V]:

* `vol`: 0..127 linear → `channel->volume = value/127` (`:1377-1381`, `:1252-1257`);
* `volexp`: 0..127 → `volumeScale = value/128` (expression, separate multiplicand) (`:1383-1387`);
* `gain`: UQ4.4 multiplicative gain (`audio.h:413-424` comment "Represented as a UQ4.4 number",
  `seqplayer.c:1632-1636`); `gain = 0` means no gain factor;
* `pan`: 0..127 stored in `newPan` (`:1409-1413`); `panweight` 0..127 blends channel pan against layer
  (drum) pan with the documented formula
  `finalPan = (weight * channelPan + (128 - weight) * layerPan) / 128`
  (`aseq.h:1311-1319`);
* `bend`: `value+0x80` indexes a 256-entry one-octave frequency table; `bendfine`: two-semitone table;
  both multiply the layer's `freqScale` (`:1395-1407`, `:1402-1407`);
* `freqscale`: signed s16 / 32768 multiplies pitch (`:1389-1393`);
* `transpose` (SEQ/CHAN/LAYER): signed semitones added at note creation (`:1421-1424`, `:1916-1921`);
  `rtranspose` (SEQ only) *adjusts* sequence transposition relative to current value
  (`:1916-1921` — `transpose` resets to 0 then falls through to add, `rtranspose` only adds);
* `reverb`/`reverbidx`: channel send amount and reverb preset index (`:1473-1476`, `:1561-1565`);
* `effects`/`stereo`: bit-packed stereo/headset config (`asoq` op 0xD0; bit layout documented at
  `aseq.h:1501-1515`, handler `:1541-1549`; layer variant `stereo`, `aseq.h:2294-2307`, handler
  `seqplayer.c:834-837`);
* vibrato: `vibfreq`→`rate = x*32`, `vibdepth`→`depth = x*8`, `vibdelay`→`delay = x*16`, and the
  "grad" forms ramp start→target over `x*16` (`:1436-1471`). These scale factors are the whole
  difference between the raw bytes and the internal units — do not skip them.
* `env`, `releaserate`, `sustain`: envelope pointer/decay index/sustain override (`:1426-1434`,
  `:1556-1560`).
* `notealloc`/`allocnotelist`/`freenotelist`: note-pool policy and pool size (`:1325-1333`,
  `:1551-1555`, `:1896-1914`); `notepri` packs two 4-bit priorities (`:1628-1631`).
* `font`/`instr`/`fontinstr`: soundfont+instrument selection; `font` and `fontinstr` map the argument
  through the per-sequence font table (see §3.4; handler `:1349-1367`, `:1478-1490`).
* Sequence-level: `initchan`/`freechan` (bitmask, 16 channels), `ldchan`/`rldchan` (start a channel at
  an absolute/relative section offset), `testchan` (TR = !enabled), `stopchan`, `mutebhv`,
  `mute`/`mutescale`, `vol`/`volmode`/`volscale` (fade engine), `tempo`/`tempochg`, `runseq`
  (cross-player start; special argument `0xFF` = current player), `ldio/stio/subio` (8-byte sequence IO
  area), `ldi/and/sub/rand/dyncall/stseq/ldseq` (arithmetic + self-modifying loads/stores)
  (`seqplayer.c:1894-2137`; self-modification semantics as `aseq.h:28-30` describes).

### 4.8 Tick-order summary (for a faithful player)

```
per audio frame (ticksPerUpdate = 3 times):
    for each enabled sequence player:
        tempo gate (§4.3)  -> if fail: return (no channel/layer advance this tick)
        advance SEQ script until a delay blocks it
        for ch in enabled channels: advance CHAN script until delay blocks
        (layers are advanced from channel processing; LAYER delay/gate as §4.6)
    process note envelopes / synthesis (Audio_ProcessNotes)
```

The per-player entry point is `AudioSeq_SequencePlayerProcessSequence` (`seqplayer.c:1821-2146`); the
outer loop is `AudioSeq_ProcessSequences` (`:2151-2166`); the `ticksPerUpdate` loop and per-tick sample
window are in `AudioSynth_Update` (`oot/src/audio/internal/synthesis.c:167-178`).

---

## 5. Opcode reference (every command, operand widths, legal sections, OoT census count)

**How to read the tables.** One row per (context, command byte). `Byte` is the opcode byte; `|lo Nb`
means the low N bits of that byte are the first operand (bit-packed, §4.2). `Operands` lists the bytes
that follow, in order, with widths from the *runtime* argument table
`oot/src/audio/internal/seqplayer.c:80-162` (`sSeqInstructionArgsTable`, index `cmd-0xB0`, bit 7/6/5 =
s16 for arg0/1/2, low 2 bits = arg count) and the assembler macros in `oot/include/audio/aseq.h`;
`var` = MIDI-style 1–2-byte value. `Count` is the **distinct instruction-start census** of the retail OoT ntsc-1.1 corpus (109 real
sequences; 134,263 instructions total) published in **docs/170 §6** (`docs/170-n64-rom-extraction-and-
census.md`; raw artifact `scratch/n64/work/census/census_oot.json`) and cross-checked in §10. A naively driven
decomp-disassembler run over the same bytes reports **140,505 visits** because loop/back-jump bodies are
decoded more than once (§10); distribution counts are from the distinct census. Handler line =
`oot/src/audio/internal/seqplayer.c`. Command ids are from
`oot/tools/audio/extraction/disassemble_sequence.py:414-605` (`CMD_SPEC`) - the `CMD_SPEC`/`aseq.h`
pair is the normative list; every byte value not listed in a context is an **invalid opcode** in that
context. `[MM]` marks commands that only exist when `MML_VERSION == MML_VERSION_MM`
(`aseq.h:265-268,311-321,335-341,411-414`).

### 5.1 SEQ context (`.sequence`) — 49 commands

| byte | mnemonic | operands (bytes) | semantics (handler) | count |
|---|---|---|---|---|
| `0x00`\|lo4 | `testchan` | lo4 = channel | TR = !channels[lo4].enabled (`seqplayer.c:2091-2093`) | 7 |
| `0x40`\|lo4 | `stopchan` | lo4 = channel | disable that channel (`:2110-2112`) | 0 |
| `0x50`\|lo3 | `subio` | lo3 = IO port | TR -= seqScriptIO[port] (`:2095-2097`) | 7 |
| `0x60`\|lo4 | `ldres` | pool:u8, id:u8 | load sequence-resource into IO port lo4 (`:2131-2136`, `AudioLoad_ScriptLoad`) | 0 |
| `0x70`\|lo3 | `stio` | lo3 = IO port | seqScriptIO[port] = TR (`:2099-2101`) | 55 |
| `0x80`\|lo3 | `ldio` | lo3 = IO port | TR = seqScriptIO[port]; ports 0/1 reset to NONE (`:2103-2108`) | 66 |
| `0x90`\|lo4 | `ldchan` | start:u16 | start channel lo4 at sequence offset start (`:2114-2117`) | 910 |
| `0xA0`\|lo4 | `rldchan` | rel:u16 | start channel lo4 at PC-relative offset (`:2119-2122`) | 165 |
| `0xB0`\|lo4 | `ldseq` | seqId:u8, ptr:u16 | load sequence `seqId` data at ptr into IO port lo4 asynchronously (`:2124-2129`) | 2 |
| `0xC3` | `mutechan` [MM] | s16 | MM-only; `aseq.h:1676-1679` macro, no OoT runtime case | 0 |
| `0xC4` | `runseq` | player:u8, seqId:u8 | start seqId on player (0xFF = this player) (`:2073-2083`) | 0 |
| `0xC5` | `scriptctr` | u16 | set scriptCounter (`:2064-2066`) | 0 |
| `0xC6` | `stop` | — | stop the sequence immediately (`:2060-2062`) | 0 |
| `0xC7` | `stseq` | imm:u8, ptr:u16 | `*(seqData+ptr) = TR + imm` — self-modifying store (`:2053-2058`) | 4 |
| `0xC8` | `sub` | imm:u8 | TR -= imm (`:2049-2051`) | 31 |
| `0xC9` | `and` | imm:u8 | TR &= imm (`:2045-2047`) | 15 |
| `0xCC` | `ldi` | imm:u8 | TR = imm (`:2041-2043`) | 49 |
| `0xCD` | `dyncall` | table:u16 | if TR != -1: push PC, PC = u16 at table + 2*TR (`:2029-2039`) | 2 |
| `0xCE` | `rand` | max:u8 | TR = random % max (0 => 0..255) using global audio RNG (`:2020-2027`) | 9 |
| `0xD0` | `notealloc` | policy:u8 | sequence note-allocation policy (`:2016-2018`) | 0 |
| `0xD1` | `ldshortgatearr` | ptr:u16 | install 16-byte short-note gate table at seqData+ptr (`:2005-2014`) | 0 |
| `0xD2` | `ldshortvelarr` | ptr:u16 | install 16-byte short-note velocity table (`:2005-2014`) | 0 |
| `0xD3` | `mutebhv` | flags:u8 | mute behaviour flags (`:2001-2003`) — **every OoT sequence starts with this** | 109 |
| `0xD4` | `mute` | — | `seqPlayer->muted = true` (`:1997-1999`) | 0 |
| `0xD5` | `mutescale` | scale:s8 | `muteVolumeScale = scale/127` (`:1993-1995`) | 109 |
| `0xD6` | `freechan` | mask:u16 | free channels in mask (`:1989-1991`, reads but does not disable - see note) | 57 |
| `0xD7` | `initchan` | mask:u16 | init channels in mask (`:1984-1987`) | 110 |
| `0xD9` | `volscale` | scale:s8 | `fadeVolumeScale = scale/127` (`:1980-1982`) | 0 |
| `0xDA` | `volmode` | mode:u8, timer:s16 | select fade mode 0/1/2 and time (`:1938-1956`) | 0 |
| `0xDB` | `vol` | vol:u8 | master sequence volume / fade target (`:1958-1978`) | 132 |
| `0xDC` | `tempochg` | delta:s8 | `tempoChange = delta * 48` (`:1934-1936`) | 0 |
| `0xDD` | `tempo` | bpm:u8 | `tempo = bpm * 48`, clamp to maxTempo (`:1923-1932`) | 730 |
| `0xDE` | `rtranspose` | semitones:s8 | `transposition += d` (`:1916-1921`) | 0 |
| `0xDF` | `transpose` | semitones:s8 | `transposition = 0` then `+= d` (`:1916-1921`) | 0 |
| `0xEF` | `unk_EF` | s16, u8 | read and discarded; no function (`:2068-2071`, `aseq.h:1093-1101`) | 0 |
| `0xF0` | `freenotelist` | — | clear sequence note pool (`:1912-1914`) | 0 |
| `0xF1` | `allocnotelist` | count:u8 | clear + fill sequence note pool (`:1896-1910`) | 0 |
| `0xF2` | `rbltz` | rel:s8 | branch if TR < 0, PC-relative (`:248-258`) | 10 |
| `0xF3` | `rbeqz` | rel:s8 | branch if TR == 0, PC-relative (`:248-258`) | 73 |
| `0xF4` | `rjump` | rel:s8 | unconditional PC-relative branch (`:248-258`) | 13 |
| `0xF5` | `bgez` | target:u16 | branch if TR >= 0 (`:232-246`) | 1 |
| `0xF6` | `break` | — | pop call/loop frame without jumping (`:228-230`) | 0 |
| `0xF7` | `loopend` | — | decrement loop counter, loop or pop (`:219-226`) | 0 |
| `0xF8` | `loop` | count:u8 | push return address, set loop count (`:214-217`) | 0 |
| `0xF9` | `bltz` | target:u16 | branch if TR < 0 (`:232-246`) | 0 |
| `0xFA` | `beqz` | target:u16 | branch if TR == 0 (`:232-246`) | 10 |
| `0xFB` | `jump` | target:u16 | unconditional branch (`:232-246`) | 53 |
| `0xFC` | `call` | target:u16 | push PC, jump (max depth 4) (`:209-212`) | 7 |
| `0xFD` | `delay` | var | block SEQ for N ticks (`:203-204`) — note: **not legal in LAYER context** per `CMD_SPEC`, although the shared handler would execute it | 795 |
| `0xFE` | `delay1` | — | block 1 tick (`:206-207`) | 3 |
| `0xFF` | `end` | — | pop frame or terminate sequence (`:196-201`) | 62 |

Note on `freechan`: the OoT runtime case at `seqplayer.c:1989-1991` only *reads* the u16 and does
nothing (the decomp marks `AudioSeq_SequencePlayerDisableChannels` UNUSED); a player that must match
retail audio may just consume the operand. `initchan` masks are 16-bit channel bits.

### 5.2 CHAN context (`.channel`) — 52 commands (+9 MM-only)

| byte | mnemonic | operands (bytes) | semantics (handler) | count |
|---|---|---|---|---|
| `0x00`\|lo4 | `cdelay` | lo4 = ticks? (see note) | add lo4 to channel delay / block for lo4 ticks (handler `:1765-1768`: `channel->delay = cmd & 0x0F` ... advanced like other delays); OoT uses it as the dominant channel delay command | 28712 |
| `0x10`\|lo3 | `ldsample` | lo3 = port | load instrument sample referenced by IO port (SFX mode) (`:1769-1781`) | 0 |
| `0x18`\|lo3 | `ldsample` | lo3 = port | load SFX sample referenced by IO port (`:1769-1781`) | 0 |
| `0x20`\|lo4 | `ldchan` | start:u16 | start channel lo4 at offset (`:1793-1797`) | 5 |
| `0x30`\|lo4 | `stcio` | lo4 = slot, port:u8 | channel IO[lo4] = ... (`:1798-1802`) | 0 |
| `0x40`\|lo4 | `ldcio` | lo4 = slot, port:u8 | read channel IO[lo4] (`:1803-1807`) | 0 |
| `0x50`\|lo3 | `subio` | lo3 = port | TR -= channel IO[port] (`:1789-1792`) | 6 |
| `0x60`\|lo3 | `ldio` | lo3 = port | TR = channel IO[port] (`:1782-1788`) | 97 |
| `0x70`\|lo3 | `stio` | lo3 = port | channel IO[port] = TR (`:1748-1751`) | 80 |
| `0x78`\|lo3 | `rldlayer` | lo3 = layer, rel:u16 | start layer at PC-relative offset (`:1752-1764`) | 328 |
| `0x80`\|lo3 | `testlayer` | lo3 = layer | TR = !layers[lo3].enabled (`:1721-1728`) | 10 |
| `0x88`\|lo3 | `ldlayer` | lo3 = layer, start:u16 | start layer at offset (`:1729-1735`) | 3104 |
| `0x90`\|lo3 | `dellayer` | lo3 = layer | free that layer (`:1736-1739`) | 49 |
| `0x98`\|lo3 | `dynldlayer` | lo3 = layer | dynamic layer start via DYNTBL (`:1740-1747`) | 0 |
| `0xA0` | `unk_A0` [MM] | s16 | MM-only (`aseq.h:1833-1836`) | 0 |
| `0xA1` | `unk_A1` [MM] | — | MM-only (`aseq.h:1824-1826`) | 0 |
| `0xA2` | `unk_A2` [MM] | s16 | MM-only (`aseq.h:1814-1817`) | 0 |
| `0xA3` | `unk_A3` [MM] | — | MM-only (`aseq.h:1805-1807`) | 0 |
| `0xA4` | `unk_A4` [MM] | u8 | MM-only (`aseq.h:1795-1798`) | 0 |
| `0xA5` | `unk_A5` [MM] | — | MM-only (`aseq.h:1786-1788`) | 0 |
| `0xA6` | `unk_A6` [MM] | u8, s16 | MM-only (`aseq.h:1775-1779`) | 0 |
| `0xA7` | `unk_A7` [MM] | u8 | MM-only (`aseq.h:1765-1768`) | 0 |
| `0xA8` | `randptr` [MM] | range:u16, offset:u16 | MM-only random TP (`aseq.h:1742-1746`) | 0 |
| `0xB0` | `ldfilter` | ptr:u16 | load 8×s16 filter from seqData+ptr (`:1637-1642`) | 27 |
| `0xB1` | `freefilter` | — | deactivate filter (`:1643-1646`) | 2 |
| `0xB2` | `ldseqtoptr` | ptr:u16 | TP = u16 at seqData + ptr + 2*TR (`:1657-1660`) | 7 |
| `0xB3` | `filter` | lowpass:u4, highpass:u4 | activate filter with cutoff nibbles (`:1647-1656`) | 137 |
| `0xB4` | `ptrtodyntbl` | — | DYNTBL = TP (`:1662-1665`) | 1 |
| `0xB5` | `dyntbltoptr` | — | TP = DYNTBL16[TR] (`:1666-1669`) | 0 |
| `0xB6` | `dyntblv` | — | TR = DYNTBL8[TR] (`:1670-1673`) | 2 |
| `0xB7` | `randtoptr` | max:u16 | TP = random % max (`:1674-1678`) | 0 |
| `0xB8` | `rand` | max:u8 | TR = random % max (`:1679-1683`) | 36 |
| `0xB9` | `randvel` | range:u8 | velocity random variance (`:1693-1696`) | 0 |
| `0xBA` | `randgate` | range:u8 | gate random variance (`:1697-1700`) | 0 |
| `0xBB` | `combfilter` | arg0:u8, arg1:u16 | comb filter (chorus): size + gain (`:1701-1705`, `aseq.h:1862-1872`) | 2385 |
| `0xBC` | `ptradd` | imm:s16 | TP += imm (`:1706-1708`) | 0 |
| `0xBD` | `randptr` | range:u16, offset:u16 | TP = random in [offset, offset+range) — **OoT variant** (`:1684-1692`, `aseq.h:1736-1746`) | 1 |
| `0xBE` | `unk_BE` [MM] | u8 | MM-only (`aseq.h:1728-1731`) | 0 |
| `0xC1` | `instr` | instId:u8 | select instrument from current font (`:1364-1367`) | 1052 |
| `0xC2` | `dyntbl` | ptr:u16 | DYNTBL = &seqData[ptr] (`:1335-1338`) | 14 |
| `0xC3` | `short` | — | `largeNotes = false` (short note encoding) (`:1369-1371`) | 0 |
| `0xC4` | `noshort` | — | `largeNotes = true` (`:1373-1375`) — the corpus default | 915 |
| `0xC5` | `dyntbllookup` | — | DYNTBL = (DYNTBL[0])[TR] unless TR == -1 (`:1340-1347`) | 0 |
| `0xC6` | `font` | fontId:u8 | select font (through per-sequence font list) (`:1478-1490`) | 11 |
| `0xC7` | `stseq` | imm:u8, ptr:u16 | `seqData[ptr] = TR + imm` (`:1492-1497`) | 118 |
| `0xC8` | `sub` | imm:u8 | TR -= imm (`:1499-1511`) | 44 |
| `0xC9` | `and` | imm:u8 | TR &= imm (`:1499-1511`) | 25 |
| `0xCA` | `mutebhv` | flags:u8 | per-channel mute behaviour (`:1518-1522`) | 9 |
| `0xCB` | `ldseq` | ptr:u16 | TR = seqData[ptr + TR] (read from sequence array) (`:1524-1527`) | 29 |
| `0xCC` | `ldi` | imm:s8 | TR = imm (`:1499-1511`) | 137 |
| `0xCD` | `stopchan` | channel:u8 | disable channel (index, not bit) (`:1513-1516`) | 0 |
| `0xCE` | `ldptr` | ptr:u16 | internal TP register = ptr (`:1529-1532`) | 65 |
| `0xCF` | `stptrtoseq` | ptr:u16 | write TP as u16 big-endian at seqData+ptr (`:1534-1539`) | 54 |
| `0xD0` | `effects` | bits:u8 | headset/stereo effects word (`:1541-1549`) | 10 |
| `0xD1` | `notealloc` | policy:u8 | channel note allocation policy (`:1551-1555`) | 4 |
| `0xD2` | `sustain` | value:u8 | ADSR sustain override (`:1556-1560`) | 0 |
| `0xD3` | `bend` | amount:s8 | pitch bend, top 0x80 offset indexes one-octave table (`:1395-1400`) | 2866 |
| `0xD4` | `reverb` | amount:u8 | reverb send (`:1473-1476`) | 715 |
| `0xD7` | `vibfreq` | rate:u8 | vibrato rate = rate*32, delay reset (`:1443-1448`) | 130 |
| `0xD8` | `vibdepth` | depth:u8 | vibrato depth = depth*8 (`:1436-1441`) | 2727 |
| `0xD9` | `releaserate` | rate:u8 | ADSR decay/release index (`:1431-1434`) | 39 |
| `0xDA` | `env` | ptr:u16 | channel envelope pointer (`:1426-1429`) | 112 |
| `0xDB` | `transpose` | semitones:s8 | channel transposition (`:1421-1424`) | 6 |
| `0xDC` | `panweight` | weight:u8 | channel-vs-layer pan weight (`:1415-1419`) | 92 |
| `0xDD` | `pan` | pan:u8 (0..127) | channel pan (`:1409-1413`) | 1279 |
| `0xDE` | `freqscale` | scale:s16 | `freqScale = scale/32768` (`:1389-1393`) | 0 |
| `0xDF` | `vol` | vol:u8 (0..127) | channel volume (`:1377-1381`) | 25539 |
| `0xE0` | `volexp` | expr:u8 | volume expression scale = expr/128 (`:1383-1387`) | 7 |
| `0xE1` | `vibfreqgrad` | start:u8, target:u8, delay:u8 | vibrato rate ramp; internal = each*32, delay*16 (`:1459-1466`) | 10 |
| `0xE2` | `vibdepthgrad` | start:u8, target:u8, delay:u8 | vibrato depth ramp; internal = each*8, delay*16 (`:1450-1457`) | 16 |
| `0xE3` | `vibdelay` | delay:u8 | vibrato onset delay = delay*16 (`:1468-1471`) | 1 |
| `0xE4` | `dyncall` | — | jump to DYNTBL16[TR], pushing PC (`:1566-1575`) | 8 |
| `0xE5` | `reverbidx` | index:u8 | reverb preset index (`:1561-1565`) | 18 |
| `0xE6` | `samplebook` | mode:u8 | sample-book offset (`:1576-1580`) | 0 |
| `0xE7` | `ldparams` | ptr:u16 | load the 8 "params" bytes from seqData+ptr (`:1581-1595`) | 0 |
| `0xE8` | `params` | muteBhv:u8, noteAllocPolicy:u8, priority:u8, transpose:s8, pan:s8, panWeight:u8, reverb:u8, reverbIndex:u8 | set 8 channel params at once (`:1596-1609`) | 0 |
| `0xE9` | `notepri` | lo4=p1, hi4=p2 | note priority / "some other" priority (`:1628-1631`) | 725 |
| `0xEA` | `stop` | — | stop channel script (`:1321-1324`) | 0 |
| `0xEB` | `fontinstr` | fontId:u8, instId:u8 | set font + instrument together (`:1349-1367`) | 0 |
| `0xEC` | `vibreset` | — | reset vibrato/filter/gain/sustain state (`:1610-1627`) | 0 |
| `0xED` | `gain` | gain:u8 (UQ4.4) | multiplicative channel gain (`:1632-1636`) | 106 |
| `0xEE` | `bendfine` | amount:s8 | fine bend (two-semitone table) (`:1402-1407`) | 1 |
| `0xF0` | `freenotelist` | — | clear channel note pool (`:1331-1334`) | 2 |
| `0xF1` | `allocnotelist` | count:u8 | refill channel note pool (`:1325-1330`) | 3 |
| `0xF2` | `rbltz` | rel:s8 | control flow, see §5.1 (`:248-258`) | 19 |
| `0xF3` | `rbeqz` | rel:s8 | control flow | 47 |
| `0xF4` | `rjump` | rel:s8 | control flow | 95 |
| `0xF5` | `bgez` | target:u16 | control flow | 6 |
| `0xF6` | `break` | — | control flow | 2 |
| `0xF7` | `loopend` | — | control flow | 1 |
| `0xF8` | `loop` | count:u8 | control flow | 2 |
| `0xF9` | `bltz` | target:u16 | control flow | 0 |
| `0xFA` | `beqz` | target:u16 | control flow | 4 |
| `0xFB` | `jump` | target:u16 | control flow | 71 |
| `0xFC` | `call` | target:u16 | control flow | 1294 |
| `0xFD` | `delay` | var | control flow: block channel N ticks (`:203-204`) | 4283 |
| `0xFE` | `delay1` | — | control flow | 27 |
| `0xFF` | `end` | — | control flow: pop frame / disable channel (`:196-201`) | 2328 |

`cdelay` detail: the operand is the channel delay in ticks (0..15). The extracted corpus uses it
28,712 times, i.e. it is the standard "wait" instruction at channel level; `delay` (0xFD) is used where
the wait is > 15. Both write `channel->delay`, which the channel loop decrements once per tick
(`seqplayer.c:1274-1277`) and which behaves identically once set. [V]

### 5.3 LAYER context (`.layer`) — 19 commands (+2 MM-only)

Note commands are the only place where pitch appears. Their top two bits select the variant; the low
six bits are the pitch (0 = A0 … 127 = A-flat0, see `aseq.h:90-217`). In "large note" mode (default,
`noshort`) the operand layouts use `var` for durations; in "short note" mode the same bytes are the
short-note forms (`shortdvg/shortdv/shortvg`) — decoded through the *same* opcode bytes, distinguished
by channel state (`disassemble_sequence.py:596-604`, `:774-781`).

| byte | mnemonic | operands (bytes) | semantics (handler) | count |
|---|---|---|---|---|
| `0x00`\|lo6 | `notedvg` | pitch\|lo6, delay:var, velocity:u8, gateTime:u8 | note with own duration + velocity + gate (`seqplayer.c:1092-1097`) | 15110 |
| `0x00`\|lo6 | `shortdvg` | pitch\|lo6, delay:var | short-note form of notedvg (`:1120-1124`) | 0 |
| `0x40`\|lo6 | `notedv` | pitch\|lo6, delay:var, velocity:u8 | note with duration + velocity, gate 0 (`:1099-1104`) | 5506 |
| `0x40`\|lo6 | `shortdv` | pitch\|lo6 | short-note form (`:1125-1128`) | 0 |
| `0x80`\|lo6 | `notevg` | pitch\|lo6, velocity:u8, gateTime:u8 | note reusing lastDelay (`:1106-1110`) | 17360 |
| `0x80`\|lo6 | `shortvg` | pitch\|lo6 | short-note form (`:1129-1132`) | 0 |
| `0xC0` | `ldelay` | delay:var | set layer delay and mute until it elapses (`:1081-1086`) | 1956 |
| `0xC1` | `shortvel` | velocity:u8 | short-note velocity (`:731-739`) | 0 |
| `0xC2` | `transpose` | semitones:s8 | layer transposition (`:741-748`) | 708 |
| `0xC3` | `shortdelay` | delay:var | default short-note duration (`:762-765`) | 0 |
| `0xC4` | `legato` | — | continuous notes on (`:751-760`) | 220 |
| `0xC5` | `nolegato` | — | continuous notes off (`:751-760`) | 16 |
| `0xC6` | `instr` | instId:u8 | layer instrument override (incl. SFX=126/drum=127/waves 128..136) (`:767-792`, `aseq.h:219-231`) | 765 |
| `0xC7` | `portamento` | mode:u8, target:u8, time:var or u8 if mode bit7 | pitch slide (`:794-816`; speed formulas `:993-1009`) | 627 |
| `0xC8` | `noportamento` | — | disable portamento (`:818-820`) | 4 |
| `0xC9` | `shortgate` | gateTime:u8 | short-note gate (`:741-749`) | 0 |
| `0xCA` | `notepan` | pan:u8 | per-note pan (`:731-738`) | 194 |
| `0xCB` | `env` | ptr:u16, decayRate:u8 | layer envelope + release rate (`:822-828`) | 318 |
| `0xCC` | `nodrumpan` | — | ignore drum pan (`:830-832`) | 0 |
| `0xCD` | `stereo` | bits:u8 | layer stereo/headset bits (`:834-837`, layout `aseq.h:2294-2307`) | 28 |
| `0xCE` | `bendfine` | amount:s8 | fine bend (`:838-841`) | 0 |
| `0xCF` | `releaserate` | rate:u8 | release rate (`:822-828`) | 72 |
| `0xD0`\|lo4 | `ldshortvel` | lo4 = table index | short-note velocity from sequence table (`:845-848`) | 0 |
| `0xE0`\|lo4 | `ldshortgate` | lo4 = table index | short-note gate from sequence table (`:850-853`) | 0 |
| `0xF0` | `unk_F0` [MM] | s16 | MM-only (`aseq.h:2330-2337`) | 0 |
| `0xF1` | `surroundeffect` [MM] | u8 | MM-only (`aseq.h:2340-2347`) | 0 |
| `0xF2` | `rbltz` | rel:s8 | control flow (`seqplayer.c:248-258`) | 0 |
| `0xF3` | `rbeqz` | rel:s8 | control flow | 0 |
| `0xF4` | `rjump` | rel:s8 | control flow | 316 |
| `0xF5` | `bgez` | target:u16 | control flow (`:232-246`) | 0 |
| `0xF6` | `break` | — | control flow | 0 |
| `0xF7` | `loopend` | — | control flow | 10 |
| `0xF8` | `loop` | count:u8 | control flow | 12 |
| `0xF9` | `bltz` | target:u16 | control flow | 0 |
| `0xFA` | `beqz` | target:u16 | control flow | 0 |
| `0xFB` | `jump` | target:u16 | control flow | 36 |
| `0xFC` | `call` | target:u16 | control flow | 3793 |
| `0xFE` | `delay1` | — | control flow | 0 |
| `0xFF` | `end` | — | control flow: pop frame / disable layer (`:196-201`) | 3559 |

Note `0xFD` (`delay`) is **not** a valid LAYER opcode in the decomp's `CMD_SPEC` (the table entry is
declared `sections=(SEQ, CHAN)`), even though the shared flow-control handler implements it; the layer
spelling is `ldelay` (0xC0). OoT `end` in layer arrives after `legato`-style phrases and pops calls.

---

## 6. OoT vs Majora's Mask vs SM64 — enumerated deltas

### 6.1 The ABI is shared; the dialect is a compile-time switch

`oot/include/audio/aseq.h` and `mm/include/audio/aseq.h` are **byte-identical**
(sha1 `b8f7a79316df47d25876650d9a51ade07288a973`), as are the two disassemblers
(sha1 `d04a12720a246a23b07789e05912bbe9017162ef`), and so are the extraction helpers
`audio_tables.py`/`audiobank_structs.py` [V: sha1 of both trees, 2026-11-08]. The *only* dialect selector
is a preprocessor define:

```c
#define MML_VERSION_OOT  0        // oot/include/audio/aseq.h:63
#define MML_VERSION_MM   1        // oot/include/audio/aseq.h:64
```

So an OoT parser is an MM parser with `MML_VERSION` switched: the container, AudioTables, soundfont/bank
layouts and 95 % of the opcode map are identical; MM adds commands and changes three table/version
numbers. The differences below are the complete source-visible delta.

### 6.2 MM opcode-set deltas (relative to OoT)

`MML_VERSION == MML_VERSION_MM` guards in `aseq.h` [V: `:265-268, :311-321, :335-341, :411-414`] and the
`version=` tags in `disassemble_sequence.py:414-605`:

| context | byte | OoT behaviour | MM behaviour | source |
|---|---|---|---|---|
| SEQ | `0xC2` | *invalid opcode* | reserved in `aseq.h` (`ASEQ_OP_SEQ_C2`), **no assembler macro and no `CMD_SPEC` entry** — unusable in practice; treat as invalid in both dialects | `aseq.h:265-268`; no matching `MMLCmd`, no `.macro` |
| SEQ | `0xC3` | invalid | `mutechan s16` (`CMD_SPEC:469`, `aseq.h:1676-1679`); no OoT runtime case exists, MM handler in MM's `lib/seqplayer.c` | `aseq.h:1673-1680` |
| CHAN | `0xA0..0xA7` | invalid | eight new channel commands, all documented only as `TODO DESCRIPTION` with mixed operand widths: `unk_A0 s16`, `unk_A1 —`, `unk_A2 s16`, `unk_A3 —`, `unk_A4 u8`, `unk_A5 —`, `unk_A6 u8,s16`, `unk_A7 u8` | `aseq.h:1755-1837`; `CMD_SPEC:548-555` |
| CHAN | `0xA8` | invalid | `randptr range:u16, offset:u16` | `aseq.h:1742-1746`; `CMD_SPEC:547` |
| CHAN | `0xBD` | `randptr range:u16, offset:u16` | **repurposed** to `samplestart u8` | `aseq.h:335-341`; `CMD_SPEC:532-533` |
| CHAN | `0xBE` | invalid | `unk_BE u8` | `aseq.h:1723-1731` |
| LAYER | `0xF0` | invalid | `unk_F0 s16` | `aseq.h:2330-2337` |
| LAYER | `0xF1` | invalid | `surroundeffect u8` | `aseq.h:2340-2347` |

Everything else in §5 is **OOT+MM** and byte-compatible. Net counts: OoT = 49 SEQ + 52 CHAN + 19 LAYER
= 120 legal (context, opcode) pairs; MM = 51 SEQ (+mutechan, +reserved-0xC2 not usable) + 61 CHAN
(52 + 9) + 21 LAYER (19 + 2) = ~133. The MM-only commands are used by MM's music/SFX (all
`TODO DESCRIPTION` in the decomp, semantics not documented) — an importer targeting MM must at least
*decode their operand lengths* (above) even if it ignores them; no MM corpus is available locally to
census them (§10) [V/? mix, flagged in §11].

> **Correction (2026-11-09, implementation round N1).** The tally above counts table ROWS as per-dialect
> commands and is arithmetically wrong twice. §5.1's 49 rows are the UNION: the MM-only `0xC3 mutechan` is
> one of them, so **OoT has 48 SEQ commands** (the shipped `mml_abi.cpp` table has 48; its header records
> this inconsistency). §6.2's "51 SEQ" then counts the reserved, unusable `0xC2` a second time — `0xC2` has
> no assembler macro and no `CMD_SPEC` entry, so it is a hole in both dialects, not a command. The figures
> that match the tables are **OoT = 48 SEQ + 52 CHAN + 19 LAYER = 119** and
> **MM = 49 SEQ + 61 CHAN + 21 LAYER = 131** implemented commands. No census number changes: docs/170's
> "0 unknown opcodes" is measured over the union rows, which hides the unused hole, not a missing command.

One **semantic** MM difference that is visible in the structs: MM's `Sample.codec` bitfield is 3 bits
with an extra `unk_0` bit, OoT's is 4 bits (`mm/include/audio/soundfont.h:55-65` vs
`oot/include/audio.h:214-223`). Both occupy bits 28..31 of the first word; codec values 0..5 decode
identically, but bit 31 is "codec bit 3" to an OoT reader and "unknown" to MM — do not sign-extend it.

### 6.3 MM container/table/version deltas (measured from decomp version data)

| item | OoT ntsc-1.1 | MM | source |
|---|---|---|---|
| sequence table entries | **110** (109 real + 1 alias/pointer) | **128** (123 real + **5** aliases) | measured tables (§3.5) vs `mm/include/tables/sequence_table.h`: 128 `DEFINE_SEQUENCE*`, pointers at lines 90, 100, 192, 212, 214 [V] |
| pointer aliases | idx 87 `NA_BGM_FILE_SELECT`→40 `NA_BGM_GREAT_FAIRY` | `NA_BGM_CLOCK_TOWN_DAY_2_PTR`→`NA_BGM_CLOCK_TOWN_DAY_2`; `NA_BGM_FAIRY_FOUNTAIN`→`NA_BGM_FILE_SELECT`; `NA_BGM_MILK_BAR_DUPLICATE`→`NA_BGM_MILK_BAR`; `NA_BGM_MAJORAS_LAIR`→`NA_BGM_FINAL_HOURS`; `NA_BGM_OCARINA_LULLABY_INTRO_PTR`→`NA_BGM_OCARINA_LULLABY_INTRO` | `mm/include/tables/sequence_table.h:90,100,192,212,214` [V] |
| handwritten MML programs | 4: seq 0, 1, 2, 109 (`.prg.seq` in git) | **2**: seq 0, 1 | `oot/tools/extract_audio.py:34-36`; `mm/tools/extract_audio.py:34-36` [V] |
| table symbol addresses | §2.4 (one supported N64 version: ntsc-1.0/1.1/1.2, pal-1.0/1.1) | §2.4 (two locally available: n64-us, n64-jp-1.1; plus gc versions) | `oot/baseroms/…/config.yml:47-55`; `mm/baseroms/…/config.yml:1-8` [V] |
| dmadata start | ntsc-1.1 `0x7430` | n64-us `0x1A500`, n64-jp-1.1 `0x1C050` | same files [V] |
| code segment VRAM | `0x800110A0` | n64-us `0x800A5AC0`, n64-jp-1.1 `0x800A75E0` | `segments.csv` [V] |
| sequence 0 disassembly tables | 7 CHAN tables at `0xE1/0xEE3/0x16D5/0x315E/0x5729/0x5EE5/0x5FF2`; plus the documented one-past-the-end `dyntbl` @bug | 12 tables, and they include **TABLE-section** tables (`0x011E, 0x23D8, 0x566E, 0xB2FE`, 8 entries each) mixed with CHAN/LAYER tables | `oot/tools/extract_audio.py:158-186`; `mm/tools/extract_audio.py:178-205` [V] |
| "handwritten" table set | SEQ 2: 2 tables; SEQ 109: 1 table | SEQ 1: 7 layer tables (same 20-entry shape as OoT seq 1) | same files [V] |
| bugged soundfont→samplebank mapping | default `{37: 2}` | version-dependent: n64-jp-1.0 `{37: 2}`, otherwise `{40: 2}` | `oot/tools/extract_audio.py:152-153`; `mm/tools/extract_audio.py:170-173` [V] |
| samplebank buffer-clear bug | bank **0** needs it | **none** | `oot/tools/extract_audio.py:155-156`; `mm/tools/extract_audio.py:175-176` [V] |
| MML enum-name style | `NA_BGM_*` (OoT names) | `NA_BGM_*` (MM names; list at `mm/tools/extract_audio.py:39-167`, 128 names) | [V] |

### 6.4 MM engine-source deltas (structure, not yet audible-behaviour-verified)

The MM decompilation is a later refactor of the same engine [V]:

* OoT splits the engine as `src/audio/{game,internal,tables}` with private headers under
  `src/audio/internal/` and a public `include/audio.h`; MM puts the engine in `src/audio/lib/`
  (`aisetnextbuf.c data.c dcache.c effects.c heap.c load.c playback.c seqplayer.c synthesis.c thread.c`)
  and exposes public headers `include/audio/{aseq,effects,heap,list,load,playback,reverb,seqplayer,
  soundfont,soundfont_file,synthesis}.h` [V: directory listings].
* MM adds game-side files `code_8019AF00.c`, `sfx_params.c`, `voice_external.c`, `voice_internal.c`
  where OoT has `game/{general,sequence,sfx,sfx_params,session_*}.c` — i.e. the MM engine's external
  voice/SFX interface is split out. **No line-by-line behaviour diff has been performed in this
  round** (no MM ROM to trace) — see §11 [?].
* Struct layouts that matter for parsing are identical in size and field order between OoT `audio.h` and
  MM `include/audio/soundfont.h` (`Sample` 0x10, `TunedSample` 0x8, `Instrument` 0x20, `Drum` 0x10,
  `SoundEffect` 0x8, `AdpcmLoopHeader` 0x10 with MM names `loopEnd`/`sampleEnd`, `AdpcmBook` 0x8+
  [V]); only names and the 3-vs-4-bit codec field differ.

### 6.5 SM64 (the same family, an earlier sequence language)

SM64 is not a Zelda game and does not use the AudioTable container, but it is the third member of the
"EAD music macro" family this round's input design has to distinguish. Facts [V: local SM64
decompilation `scratch/n64/decomp/sm64` and the census teammate's extraction of the local SM64 ROM]:

* **Container:** SM64 has no `Audioseq`/`Audiobank`/`Audiotable` AudioTable triple; its sound data is
  the familiar `sound_data.ctl`/`sound_data.tbl` pair (bank descriptors + sample table) plus a
  **sequence pointer table** (`sequences.bin` header) pointing at flat sequence blobs. The census
  team extracted **35 sequences** — seq 0 (`00_sound_player.bin`, 13,456 B, the sound player) plus 34
  music blobs (`01..22`, 134 B .. 14,313 B) — total **113,585 B**, **37,715 distinct instructions**,
  **unknown opcodes 0** (docs/170 §5; artifacts `scratch/n64/work/census/sm64/`) [V cross-check].
* **Entry convention:** all 35 extracted SM64 sequences (including seq 0) start with byte `0xD3`
  (`D3 60 D5 …`), SM64's `seq_setmutebhv` — exactly like all 109 OoT sequences (§1) [V measured both
  corpora; docs/170 §5].
* **Opcode map:** SM64's sequence language is defined by the decomp's generated
  `sm64/include/seq_macros.inc` (135 `.macro`s emitted by its `tools/seq_decoder.py`). Context-wise the
  byte map overlaps heavily but is not interchangeable with OoT's:
  * SEQ: identical byte meanings for the control-flow family `F5..FF`, `C8 sub`, `C9 and`, `CC setval`,
    `D0 notealloc`, `D1/D2 short-note tables`, `D3 mutebhv`, `D4 mute`, `D5 mutescale`, `D6/D7
    disable/init channels`, `DA..DF` (changevol/setvol/addtempo/settempo/transposerel/transpose) and
    `F0/F1` (SM64: unreserve/reserve notes; OoT: freenotelist/allocnotelist — same purpose, renamed).
    But SM64's `0x00/0x50/0x70/0x80/0x90` are `testchdisabled/subvariation/setvariation/getvariation/
    startchannel` where OoT has `testchan/subio/stio/ldio/ldchan`; SM64 has **no** OoT commands
    `0x40 stopchan`, `0x60 ldres`, `0xA0 rldchan`, `0xB0 ldseq`, `0xC4 runseq`, `0xC5 scriptctr`,
    `0xC6 stop`, `0xC7 stseq`, `0xCD dyncall`, `0xCE rand`, `0xEF unk_EF` [V `seq_macros.inc`].
  * CHAN: SM64's layer-management block sits at different numbers (`0x80 testlayerfinished`,
    `0x88 setlayer`, `0x90 freelayer`, `0xA0/A1` …) where OoT bit-packs the same functions at
    `0x78 rldlayer / 0x80 testlayer / 0x88 ldlayer / 0x90 dellayer / 0x98 dynldlayer`; SM64's
    `0x10/0x20` are start/disable channel (OoT: `0x10 ldsample`, `0x20 ldchan`); SM64 has
    `0xF3 chan_hang` (a "freeze channel" command absent from OoT's command list) [V].
  * LAYER: the four note variants and `C0 ldelay`, `C1 shortvel`, `C2 transpose`, `C4/C5
    legato/nolegato`, `C6 instr`, `C7/C8 portamento on/off`, `D0/E0 short-note-from-table`,
    `F7/F8/FB/FC/FF` (loopend/loop/jump/call/end) are at the same byte values as OoT; SM64 lacks
    OoT's `C9 shortgate`, `CA notepan`, `CB env`, `CC nodrumpan`, `CD stereo`, `CE bendfine`,
    `CF releaserate`, and OoT lacks SM64's "midi-note" aliases [V].
* **Player/data features:** SM64's player (single file `sm64/src/audio/seqplayer.c`) has no AudioTable
  layer, no soundfont concept of "SFX list per font" in the OoT sense, and no `noshort`/`short` mode
  switch — its sequences use the note commands directly. An OoT/MM importer must not be wired to SM64's
  byte map; docs/165 (the SM64 format reference, in progress at time of writing) maps SM64 in its own
  right, and docs/170 §5 carries the authoritative SM64 census numbers [V: file/struct survey; exact
  per-byte SM64 table is docs/165's deliverable].

Enumerated summary:

| | OoT | MM | SM64 |
|---|---|---|---|
| container | AudioTable triple in `code` + 3 data segments | same as OoT | `sound_data.ctl`/`.tbl` + `sequences.bin` pointer table |
| sequence language | Zelda64 MML, `MML_VERSION_OOT` | same file, `MML_VERSION_MM` (+8 CHAN, +2 LAYER, +1 SEQ opcodes, 1 repurposed) | earlier EAD MML (`seq_macros.inc`), different SEQ/CHAN numbering, no AudioTable/soundfont-SFX model |
| sequence entry | `0xD3 mutebhv` (109/109) | expected same (not measurable locally) | `0xD3 setmutebhv` (35/35, incl. seq 0) |
| corpus size | 109 real, 325,264 B | 123 real (no ROM ⇒ no census) | 35 sequences (seq 0 + 34 music), 113,585 B, 37,715 distinct instructions, 0 unknown (docs/170 §5) |
| soundfont layout | §7 (OoT) | §7 layout identical, names `mm/include/audio/soundfont.h` | `sound_data.ctl` bank records, not OoT soundfont files |

---

## 7. Soundfont / samplebank / Audiobank layout

### 7.1 Where things are

* `gSoundFontTable` entries point into the **Audiobank** segment; each file is one
  `SoundFont`-structured file (§7.2). OoT: 38 files, sizes 0x100..0x3AA0, sum = 117,328 B = segment size
  [V §3.5].
* `gSampleBankTable` entries point into the **Audiotable** segment; each file is a **raw sample blob**
  (§7.3). OoT: 7 entries (6 real + 1 alias), sizes sum = 4,590,288 B = segment size [V].
* Sequence→font binding is `gSequenceFontTable` (§3.4); instrument→sample binding is inside each
  soundfont file; sample→sample-bank binding is `Sample.sampleAddr` + `Sample.medium` (§7.2).
* Engine-side runtime structs are `SoundFont`, `Instrument*[]`, `Drum*[]`, `SoundEffect[]` at
  `oot/include/audio.h:230-265`; their **file** layout is the same but with 3×u32 offset fields where
  the runtime struct has pointers after relocation (see §7.2) [V].

### 7.2 Soundfont file format (Audiobank entry)

**File header (3 big-endian u32 offsets, relative to the file/entry start)** [V:
`oot/tools/audio/extraction/audiobank_file.py:261-333`]:

| offset | field | meaning |
|---|---|---|
| `0x00` | `drumsPtrListPtr` | offset of the drums pointer-list (`numDrums` × u32 offsets to `Drum` structs; `0` entries allowed) |
| `0x04` | `sfxListPtr` | offset of the SFX list (`numSfx` × `SoundFontSound` = 8 bytes each) |
| `0x08` | `instrumentsPtrListPtr` | offset of the instrument pointer-list (`numInstruments` × u32 offsets to `Instrument` structs) |

The three `num*` counts and the two sample bank ids come **from the AudioTable entry's short data**
(§3.2), not from the file: `numInstruments = shortData2>>8`, `numDrums = shortData2&0xFF`,
`numSfx = shortData3`, `sampleBankId1 = shortData1>>8`, `sampleBankId2 = shortData1&0xFF` [V
`audio_tables.py:44-50`; the runtime relocation fills the `SoundFont` struct in `audio.h:253-265`].

The file then contains (all offsets above are relative to the file start) [V]:

```c
typedef struct {                 // SoundFontSample / Sample — 0x10
    /* 0x00 */ u32 codec:4, medium:2, cached:1, isRelocated:1, size:24;  // see bit layout note
    /* 0x04 */ u32 sampleAddr;   // byte offset into the selected sample bank (medium selects which)
    /* 0x08 */ u32 loop;         // offset of AdpcmLoop (never 0)
    /* 0x0C */ u32 book;         // offset of AdpcmBook (never 0)
} Sample;

typedef struct {                 // TunedSample — 0x08
    /* 0x00 */ u32 sample;       // -> Sample offset
    /* 0x04 */ f32 tuning;       // frequency scale factor (e.g. 1.0 = base rate)
} TunedSample;

typedef struct {                 // Instrument — 0x20
    /* 0x00 */ u8 isRelocated;
    /* 0x01 */ u8 normalRangeLo;     // below this note use lowPitchTunedSample (0 = unused)
    /* 0x02 */ u8 normalRangeHi;     // above this note use highPitchTunedSample (127 = unused)
    /* 0x03 */ u8 adsrDecayIndex;
    /* 0x04 */ u32 envelope;         // -> EnvelopePoint list (s16 delay/target pairs)
    /* 0x08 */ TunedSample low;      // 0x08
    /* 0x10 */ TunedSample normal;   // 0x10 — piano/strings etc. live here for most instruments
    /* 0x18 */ TunedSample high;     // 0x18
} Instrument;                        // 0x20

typedef struct {                 // Drum — 0x10
    /* 0x00 */ u8 adsrDecayIndex;    // (OoT audio.h calls this releaseRate; see note)
    /* 0x01 */ u8 pan;               // 0..127 per-drum pan
    /* 0x02 */ u8 isRelocated;
    /* 0x04 */ TunedSample tunedSample;  // 0x04 (sample + tuning)
    /* 0x0C */ u32 envelope;             // -> EnvelopePoint list
} Drum;                              // 0x10

typedef struct {                 // SoundEffect — 0x08 (SFX list entry)
    /* 0x00 */ TunedSample tunedSample;
} SoundEffect;

typedef struct {                 // EnvelopePoint — 0x04
    /* 0x00 */ s16 delay;            // >0 = point, 0 disable, -1 hang, -2 goto, -3 restart
    /* 0x02 */ s16 target;           // volume (for goto: index)
} EnvelopePoint;

typedef struct {                 // AdpcmLoopHeader — 0x10
    /* 0x00 */ u32 start;            // loop start, in decoded samples (s16 units)
    /* 0x04 */ u32 end;              // loop end, in decoded samples
    /* 0x08 */ u32 count;            // 0 = no loop, 0xFFFFFFFF = infinite
    /* 0x0C */ u32 numFrames;        // total decoded samples in the clip (0 in some older data)
} AdpcmLoopHeader;               // then s16 state[16] iff count != 0  => AdpcmLoop = 0x30 or 0x10
                                 // (audio.h:188-198; MM names the same fields loopEnd/sampleEnd)
typedef struct {                 // AdpcmBookHeader — 0x08
    /* 0x00 */ s32 order;            // 1..8 (OoT typically 2)
    /* 0x04 */ s32 numPredictors;    // 1..8; book data = numPredictors * order * 8 * s16
} AdpcmBookHeader;               // + s16 book[...]  => size 8 + 16*order*np; 16-aligned, then 8 B pad
```

Bit layout of the first `Sample` word [V `oot/tools/audio/extraction/audiobank_structs.py:29-57`;
MM `mm/include/audio/soundfont.h:55-65`]:

```
bits 31..28 codec (OoT 4 bits; MM reads 3 bits at 30..28 + bit31 "unk_0")
bits 27..26 medium (AudioStorageMedium: 0 = use sampleBankId1, !=0 = use sampleBankId2)
bit  25     cached
bit  24     isRelocated (0 in ROM; set at runtime)
bits 23..0  size in bytes
```

Alignment/size rules observed by the extractor (and required by the game's relocation) [V
`audiobank_file.py:511-550`]:
`Sample` structs and `AdpcmBook`s are **16-byte aligned**; a book occupies `8 + 16*order*np` bytes and
is followed by **8 zero bytes of padding**; `AdpcmLoop` is `0x30` bytes when `count != 0` else `0x10`;
`Sample` headers may be shared by several instruments/SFX; `library` coverage is checked to be
contiguous ("no unreferenced data") by the extractor — that check is a good implementation self-test.

> **Correction (2026-11-09, implementation round N2).** Three measured laws this section does not state,
> all required by the real OoT Audiobank (each was found by the synthetic set fixture in `tests/n64_bank.cpp`):
> * **The instrument pointer array is INLINE.** The file's third u32 is the array's own base INSIDE this
>   same blob — the array (one u32 per instrument slot) follows it and is then zero-padded to a 16-byte
>   boundary. It is not an external reference; a reader must validate the padding and skip it (the shipped
>   `parseSoundfont` does). A font may have NULL slots: docs/170 §8's 528 slots / 393 real instruments means
>   the slot count is `shortData2>>8` while the real instrument count is the non-null entries — they are NOT
>   expected to be equal.
> * **A `Sample`'s `loop` field may be 0.** The struct note "never 0" above is wrong for real data:
>   0 means there is no `AdpcmLoop` record at all — a ONE-SHOT sample (and `AdpcmLoopHeader.count == 0`
>   likewise means "no loop"). Treating 0 as a missing/corrupt reference refuses real fonts.
> * **`Sample.size` is RAGGED.** §8.2's "`9*nFrames`" is a simplification; measured OoT sizes are arbitrary
>   byte counts (docs/170 §8: 4,544,790 B / 548,660 frames). A decoder consumes `floor(size/9)` whole
>   frames and ignores the trailing remainder, so a frame-aligned size must NOT be required
>   (`n64_soundfont.h`'s "ragged payload law").

**Two-bank soundfonts** [V `audiobank_file.py:576-579`]: for each `TunedSample`, the extractor selects
`bank1 if Sample.medium == 0 else bank2`; i.e. a sample's raw bytes live in the sample bank named by
`soundfont.shortData1` hi byte (normal) or lo byte (DD/disk-drive alternative). In OoT every one of the
38 soundfonts sets `sampleBankId2 = 0xFF` (no alternative bank) so only `sampleBankId1` is ever used
[V §3.5]; MM has one version quirks-map ("bugged soundfonts report the wrong samplebank": default
`{40: 2}`, `mm/tools/extract_audio.py:170-173`) [V]. Struct-size summary: `SoundFont` 0x14,
`Instrument` 0x20, `Drum` 0x10, `SoundEffect` 0x8, `TunedSample` 0x8, `Sample` 0x10,
`AdpcmLoopHeader` 0x10 (loop 0x30/0x10), `AdpcmBookHeader` 0x8 [V `oot/include/audio.h:188-265`].

**Instrument id space at play time** — the layer `instr` operand is not just an index into the font's
instrument list [V `seqplayer.c:767-792`]:

| operand | meaning |
|---|---|
| `0..0x7D` | instrument index into the current font (low/normal/high TunedSample selection by note) |
| `0x7E` (126) | `FONTANY_INSTR_SFX` — play the font's SFX list entries (`Instrument`-less `SoundEffect`) |
| `0x7F` (127) | `FONTANY_INSTR_DRUM` — play the font's drum list by semitone |
| `0x80..0x86` (128..134) | synthetic waves: sawtooth, triangle, sine, square, noise, bell, 8-pulse |
| `0x87` (135) / `0x88` (136) | 4-pulse / ASM noise (`aseq.h:219-231` lists the full set; handler `seqplayer.c:767-792`, wave dispatch `:895-1029`) |
| `0xFF` (255) | "no instrument in layer, use channel instrument" sentinel (`seqplayer.c:888-893, 945-949`) |

### 7.3 Samplebank file format (Audiotable entry)

A sample bank is **a flat blob of VADPCM sample data with no header or directory** [V
`oot/tools/audio/extraction/audiotable.py:378-451`: `AudioTableFile` never parses a directory; samples
are discovered from `SoundFontSample.sampleAddr` offsets in the soundfonts, and the file is validated
only by coverage]. Consequences:

* `Sample.sampleAddr` is a **byte offset** into the bank selected by `Sample.medium` (§7.2); reading
  `sample.size` bytes there yields the compressed frame stream.
* loops/books live in the **soundfont file**, not the sample bank; a sample bank cannot be decoded
  without at least one soundfont that references it (that is why `gSoundFontTable` is part of any
  bank-reading tool).
* OoT measured: bank 0 = `0x3FA9E0` B (the huge general bank: covers all music samples), bank 1 = alias
  of 0, banks 2..6 = `0x5CD0 / 0x1D0B0 / 0xA5D0 / 0xFAB0 / 0x292F0` B, cache policy 4
  (`CACHE_LOAD_EITHER_NOSYNC`) [V `local:tables/samplebank_table.txt`]. Sample data is 16-byte padded
  between samples; the extractor records "coverage" `[start, align16(end))` per sample and requires the
  union to cover the whole bank [V `audiotable.py:421-449`].
* **Sample codecs** (`Sample.codec`, `oot/include/audio.h:102-109`): `0 CODEC_ADPCM` (4-bit VADPCM,
  16 samples/9-byte frame), `1 CODEC_S8` (uncompressed 8-bit), `2 CODEC_S16_INMEMORY` (16-bit signed,
  must be RAM-resident — the play layer mutes such samples if not in RAM, `seqplayer.c:661-668`),
  `3 CODEC_SMALL_ADPCM` (2-bit VADPCM, 16 samples/5-byte frame), `4 CODEC_REVERB` (reverb IR sample),
  `5 CODEC_S16` (16-bit signed stream). OoT retail soundfont samples observed by the extractor are
  ADPCM/SMALL_ADPCM only (`audiobank_structs.py:53-57` asserts the sample headers it accepts are
  ADPCM or SMALL_ADPCM and `medium == RAM/CART`) [V].

### 7.4 Sequence → font → bank resolution order (the lookup an importer must implement)

```
seqId → gSequenceTable[seqId]  (follow zero-size pointer entries)
      → gSequenceFontTable[seqId] = [fontId0, fontId1, ...]
      → (channel) font command operands are *indices into that list*, mapped by the runtime:
            realFontId = list[numFonts - operand]     // seqplayer.c:1352-1356, 1481-1485
      → gSoundFontTable[realFontId] → Audiobank[offset..+size]
      → instrument/drum/SFX → Sample.sampleAddr + medium selects
            gSampleBankTable[sampleBankId{1,2}] → Audiotable[offset..+size]
```

The font operand mapping is worth restating because it is easy to get backwards: the runtime computes
`sequenceFontTable[u16 + numFonts - operand]`, i.e. the *last* entry of the list corresponds to operand
0, the second-to-last to operand 1, etc. (`seqplayer.c:1352-1356` and `:1481-1485`) [V].

---

## 8. VADPCM: the sample codec, byte-exact

### 8.1 Where the reference implementation is

`oot/tools/audio/sampleconv/src/codec/vadpcm.c` (also `mm/tools/audio/sampleconv/src/codec/vadpcm.c`,
identical tree) is a from-scratch, CC0 implementation of N64 VADPCM used by the decomp to decompress
samples; the decoder is `vdecodeframe` (`vadpcm.c:191-247`) with helpers `expand_codebook`
(`:29-71`), `inner_product` (`:178-189`), `clamp_bits` (`:166-176`) and the driver `vadpcm_dec`
(`:1193-…`, frame loop at `:1219-1253`). This section is a specification of exactly that behaviour;
the test vectors in §8.6 were produced by a line-by-line Python port (`local:vadpcm_test.py`) of those
functions and are the acceptance test for any re-implementation.

### 8.2 Frame geometry

| codec | bits/sample | frame bytes | samples/frame | frame layout |
|---|---|---|---|---|
| `CODEC_ADPCM` (0) | 4 | **9** | 16 | header byte + 8 bytes = 16 nibbles |
| `CODEC_SMALL_ADPCM` (3) | 2 | **5** | 16 | header byte + 4 bytes = 16 two-bit codes |

Frame header byte `H`: `scale = 1 << ((H >> 4) & 0xF)`, `predictor = H & 0xF` (must be `< npredictors`)
[V `vadpcm.c:194-196`]. Sample data is stored as whole frames: `Sample.size = 9 * nFrames` (4-bit) or
`5 * nFrames` (2-bit); the decoder rounds the loop length up to a multiple of 16 samples
(`vadpcm.c:1219`) [V].

### 8.3 Coefficient book expansion

`AdpcmBook` = `{s32 order; s32 npredictors; s16 book[8*order*np]}`, data in file order: for each
predictor page `p`, for each column `j < order`, for each row `k < 8`: one s16
[V `expand_codebook` `vadpcm.c:41-48`]. The decoder expands each page into an 8×(`order+8`) FIR matrix
[V `vadpcm.c:29-71`, with the order=2 shape documented at `:17-28`]:

```
row k, columns 0..order-1        := the book coefficients of row k (page p)
row 0, column order              := 1<<11          (1.0 in qs4.11)
row k>0, column order            := row k-1, column order-1
row k, columns order+1 .. order+7:= shifted-down copies of column order (zeros above the diagonal)
```

### 8.4 Decode algorithm (integer-exact)

Given the 16 sign-extended, scale-multiplied values `ix[0..15]` of one frame, the previous 16 output
samples `state[0..15]` and the expanded page `C` (row-major `C[row][col]`):

```
for j in 0,1:                                  # two passes of 8 samples
    vec[0..order-1] = state[(2-j)*8 - order + i]        # for j=0: last 'order' samples of prev frame
                                                        # for j=1: the samples just produced (indices 6,7
                                                        #          when order == 2)
    for i in 0..7:
        ind = j*8 + i
        vec[order+i] = ix[ind]
        # state[ind] = floor( sum_{k<order+i} C[i][k]*vec[k] / 2048 ) + ix[ind]
        sum = Σ C[i][k]*vec[k]  for k = 0 .. order+i-1
        doc = trunc_div(sum, 2048)                      # C division: toward zero
        state[ind] = doc - (1 if (sum - doc*2048) < 0 else 0) + ix[ind]
```

`inner_product` (`vadpcm.c:178-189`) computes exactly that floor-with-negative-remainder adjust; `doc` is
computed by C's truncating division then corrected to floor. The result `state` is the decoded output;
the stored PCM is `clamp_bits(state[i], 16)` (saturate to `-32768..32767`, `vadpcm.c:1251-1253`,
`:166-176`). The first decoded frame starts with `state[15-i] = 0` for `i < order` (the rest of the
state array is written before it is read — pass 0 writes `state[0..7]`, pass 1 reads `state[6..7]`)
[V `vadpcm.c:1225-1226`].

The loop state (`AdpcmLoop.state[16]`) is the previous frame's final `state[]`; each frame's decode uses
it exactly as above, so seeking to a loop point means decoding one frame from the loop's stored state.

> **Correction (2026-11-08, implementation round N2a).** The sentence above is contradicted by
> docs/165 §11.4's measurement over the SM64 corpus (135/135 looping samples): the stored
> `state[16]` equals the decoded output of the **frame that contains `loop.start`** — i.e. the state
> *after* that frame, not the state before it — and the frame containing `loop.start` must still be
> decoded from the linear first-play history. The N64 decoder (`core/src/codec/n64/vadpcm.cpp`,
> `docs/168` N2a) implements the measured law and treats a valid stored state as a bit-identical no-op
> for a seek primitive that seeds at `start/16 + 1`; seeding at `start/16` corrupts the frame
> containing the loop point on real data and is not done. This correction is dated in place per the
> docs/README trust rules; docs/165 §11.4 is the authority for the law.


### 8.5 Loop header semantics

`AdpcmLoopHeader {u32 start; u32 end; u32 count; u32 numFrames}` in **decoded sample (s16) units**;
`start`/`end` are loop points, `count = 0` means "no loop" (then the struct is 0x10 bytes), `count =
0xFFFFFFFF` means "play indefinitely" and the struct carries `s16 state[16]` (0x30 bytes)
[V `oot/include/audio.h:188-198`, `audiobank_structs.py:90-148`]; `numFrames` = total decoded sample
count (some data leaves it 0 — the extractor tolerates both, `audiobank_file.py:566-574`). The loop
state is what makes a VADPCM clip seekable; without it you must decode from the beginning.

### 8.6 Synthetic test vectors (acceptance tests)

Book `order=2, npredictors=1`; frames are raw bytes; output is the 16 decoded s16 samples after
clamping. These are hand-built (no game data) and were produced by the §8.4 algorithm
[V `local:vadpcm_test.py`, output 2026-11-08]:

**Vector A — zero book, scale 1.** Book = 16 × `0x0000`; initial state all zero; frame
`00 12 34 56 78 9A BC DE F0`; output s16:
`1, 2, 3, 4, 5, 6, 7, -8, -7, -6, -5, -4, -3, -2, -1, 0`
(`0001 0002 0003 0004 0005 0006 0007 fff8 fff9 fffa fffb fffc fffd fffe ffff 0000` in big-endian).
The 4-bit fold is visible: nibble `0x9` → `-7`, `0x8` → `-8`.

**Vector B — zero book, scale 4.** Header `0x20` (scale `1<<2`), same structure, state ignored by a
zero book: frame `20 01 23 45 67 89 AB CD EF`; output
`0, 4, 8, 12, 16, 20, 24, 28, -32, -28, -24, -20, -16, -12, -8, -4`.

**Vector C — a non-trivial book.** Book = `[0x0800]×8` (all `c_k = 2048`) followed by `[0]×8`
(all `d_k = 0`) — i.e. the order-2 "previous-previous sample" prediction; header `0x10` (scale 2); frame
`10 11 22 33 44 55 66 77 88`; output
`2, 2, 4, 4, 6, 6, 8, 8, 18, 18, 20, 20, 22, 22, -8, -8`
(`0002 0002 0004 0004 0006 0006 0008 0008 0012 0012 0014 0014 0016 0016 fff8 fff8`). This vector
exercises: page selection, the FIR shift (sample 8 = 8 (predictor from decoded 6,7) + ix 10 = 18),
negative values, and the rounding rule.

**Vector D — 2-bit "small ADPCM".** 5-byte frame `00 1B 93 6C F0`, zero book, scale 1; output
`0, 1, -2, -1, -2, 1, 0, -1, 1, -2, -1, 0, -1, -1, 0, 0` (packing: high bits first, 2-bit sign
extension: `≥2 → −4`).

Any implementation that agrees with A–D on these bytes, and handles the `inner_product` negative-remainder
floor rule (test C seed values do not distinguish trunc vs floor; add the loop-state vector from a real
sample for that), is compatible with the games' decoder for the two codecs above.

---

## 9. Mapping the format onto MIDI, layers, tracks and SFX

### 9.1 The structural mapping is explicit in the format itself

`aseq.h:10-14` states the model: *"up to 16 channels active… Channels map directly to MIDI channels,
control changes made in channels affect the notes in the layers spawned by the channel… up to 4 layers
per channel. These execute in parallel. The purpose of layers is to allow overlapping notes."*
[V `oot/include/audio/aseq.h:10-19`]. The decompilation confirms the SM64-family naming: a channel is
also a "SubTrack" and a layer a "sub-track member" (`oot/include/audio.h:426-427`, `:491-492` comments)
[V]. So the natural import mapping is:

```
sequence file  -> one MIDI sequence / song
channel (0..15) -> one MIDI track (channel n); percussion = whichever channel selects
                   instrument 0x7F (drums); optionally merge into one track for playback
layer (0..3)   -> voice lane inside the track (note-on/off pairs that may overlap)
```

### 9.2 Opcode -> MIDI/import correspondence

The middle column is the **import convention adopted for this project** (MIDI has no direct equivalent
of the game's per-call values); the right column is where the game's semantic is defined. Treat the
mapping as [C] (design mapping) built on [V] semantics.

| game control | engine opcode(s) | MIDI/import representation | engine source |
|---|---|---|---|
| note on/off + duration | LAYER `notedvg`/`notedv`/`notevg` (`0x00/0x40/0x80` + pitch) | note-on at tick, note-off after `delay`; velocity from `velocity` (engine squares it: `velocitySquare=(v/127)^2`); `gateTime` shortens the sounding part | `seqplayer.c:1072-1186`, `:607-613`, `:1113-1116` |
| channel volume | CHAN `vol` `0xDF` | CC7 (volume) — engine value 0..127 → `value/127` | `seqplayer.c:1377-1381`, `:1252-1257` |
| volume expression | CHAN `volexp` `0xE0` | CC11 (expression) — `value/128` separate multiplicand | `seqplayer.c:1383-1387` |
| pan | CHAN `pan` `0xDD`; LAYER `notepan` `0xCA`; CHAN `panweight` `0xDC` | CC10; layer (drum) pan per note; final pan = `(w*chanPan+(128-w)*layerPan)/128` | `seqplayer.c:1409-1419`, `:731-738`; `aseq.h:1311-1319` |
| reverb send / preset | CHAN `reverb` `0xD4`, `reverbidx` `0xE5` | CC91 (send level); reverb preset is engine state (not MIDI) | `seqplayer.c:1473-1476`, `:1561-1565` |
| sustain pedal | CHAN `sustain` `0xD2` | CC64 (sustain) — ADSR sustain override | `seqplayer.c:1556-1560` |
| pitch bend | CHAN `bend` `0xD3` (one-octave table), `bendfine` `0xEE` (two-semitone table); LAYER `bendfine` `0xCE` | pitch-bend events; `bend` is ±1 octave, `bendfine` ±2 semitones, both are frequency-table lookups (`gBendPitchOneOctaveFrequencies`, `gBendPitchTwoSemitonesFrequencies`) | `seqplayer.c:1395-1407`, `:838-841`, `data.c` tables |
| fine tuning | CHAN `freqscale` `0xDE` | fine-tune / detune (s16/32768 multiplier) | `seqplayer.c:1389-1393` |
| transpose | SEQ/CHAN/LAYER `transpose` (`0xDF/0xDB/0xC2`), SEQ `rtranspose` `0xDE` | transposition; `transpose` resets then adds, `rtranspose` accumulates | `seqplayer.c:1916-1924`, `:1421-1424`, `:741-748` |
| vibrato (LFO) | CHAN `vibfreq` `0xD7` (×32), `vibdepth` `0xD8` (×8), `vibdelay` `0xE3` (×16), `vibfreqgrad` `0xE1`, `vibdepthgrad` `0xE2` | CC1 (modulation) + LFO parameters; ramps are the "grad" opcodes (start→target over delay) | `seqplayer.c:1436-1471` |
| program change | CHAN `instr` `0xC1`, `font` `0xC6`, `fontinstr` `0xEB` | program-change (instrument) + bank-select (soundfont); program = instrument index in the current font, mapped through the per-sequence font list (§3.4/§7.4) | `seqplayer.c:1364-1367`, `:1478-1490`, `:1349-1367` |
| channel gain | CHAN `gain` `0xED` | channel gain (UQ4.4 → velocity scaler) | `seqplayer.c:1632-1636` |
| note priority | CHAN `notepri` `0xE9` | note-off priority / voice stealing hint (no MIDI) | `seqplayer.c:1628-1631` |
| channel enable/disable | SEQ `initchan`/`freechan` (`0xD7/0xD6`, masks), `ldchan`/`rldchan` (`0x90/0xA0` + u16), `stopchan` (`0x40`+ch), `testchan` (`0x00`+ch) | track on/off and track start offsets; `ldchan`/`rldchan` start a channel's script at a section offset = "track begins at tick t" | `seqplayer.c:2110-2137`, `:1984-1991` |
| tempo | SEQ `tempo` `0xDD` (BPM), `tempochg` `0xDC` (delta BPM) | MIDI Set Tempo = BPM directly (`tempo = bpm*48`); default 120 BPM before any `tempo` | `seqplayer.c:1923-1936`, `:2191-2193`; §4.3 |
| sequence/master volume, fades | SEQ `vol` `0xDB`, `volmode` `0xDA`, `volscale` `0xD9`, `mute`/`mutescale`/`mutebhv` (`0xD4/0xD5/0xD3`) | master-volume curve / SysEx or CC; fades are engine-side ramps (mode 0/1 = fade timer, mode 2 = fade velocity) | `seqplayer.c:1938-2003` |
| cross-player start | SEQ `runseq` `0xC4` | start another sequence/track set (fanfare/sfx); `0xFF` player arg = this player | `seqplayer.c:2073-2083` |
| sample/SFX trigger | CHAN `ldsample` `0x10`/`0x18` (`|lo3` port), `instr 126` SFX list, `instr 127` drums, waves 128..136 | non-MIDI: SFX program only (§9.4) — importers should mark these channels "SFX", not music | `seqplayer.c:1769-1781`, `:767-792`; `aseq.h:219-231` |
| drum notes | LAYER notes while channel instrument = 127 | MIDI channel-10-like percussion: drum index = (layer transposition<<6)+semitone, per-drum pan/envelope | `seqplayer.c:895-916`, `:918-933` |
| portamento / legato | LAYER `portamento` `0xC7` / `noportamento`, `legato`/`nolegato` (`0xC4/0xC5`) | pitch-slide event or pitch-bend ramp; legato = do not retrigger voice | `seqplayer.c:794-820`, `:751-760`, `:951-1014` |
| filter / chorus | CHAN `ldfilter`/`filter`/`freefilter` (`0xB0/0xB3/0xB1`), `combfilter` `0xBB` | engine-specific; import as no-ops (or NRPN), never as MIDI CC | `seqplayer.c:1637-1656`, `:1701-1705` |
| self-modifying code | SEQ/CHAN `stseq` (`0xC7/0xC7`), `ldseq`, `dyncall`, `ldptr/stptrtoseq`, `ldi/and/sub/rand` | not representable in MIDI; the importer must *execute* the arithmetic when it needs the resulting values (or evaluate statically for the fixed songs) | `seqplayer.c:2029-2071`, `:1492-1527`, `:1657-1708` |

### 9.3 Track formation (layer policy)

A practical importer derived from the measured corpus:

1. **One track per enabled channel** (up to 16), named from the sequence's `NA_BGM` enum; a channel is
   enabled by `initchan`/`ldchan`/`rldchan` and disabled by `stopchan`/`freechan` (masked) — model the
   mask per tick, as the engine does (`seqplayer.c:1984-1991`, `:2110-2117`).
2. **Layers are voice lanes, not tracks.** A channel may have 4 layers; two layers of the same channel
   can sound simultaneously (`aseq.h:13-14`). For MIDI output, merge a channel's layers into one note
   list sorted by time; when two notes of the same pitch overlap, they must become two distinct MIDI
   notes (do not coalesce) or use the game's own note pool semantics. `legato`/`nolegato` decide
   whether consecutive notes retrigger the voice (`continuousNotes`, `seqplayer.c:751-760`).

   > **Correction (2026-11-09, implementation round N1).** The bit-packed LAYER-management commands
   > (`0x70`-block: `ldlayer`/`rldlayer`/`dynldlayer`; §5.2 rows whose operand is "lo3/lo4 = layer") take
   > their layer index in the OPCODE's low bits, and **an inline index >= 4 folds back to layer 0** — the
   > channel's layer array holds exactly 4 entries and the engine's handler does
   > `if (lowBits >= 4) lowBits = 0;`. Reading §5.2's rows literally would create layers 4..7 that the
   > engine never has; a faithful importer must fold them (`mml_seq.cpp`'s `layerIndexFor`).
3. **Tempo/ticks.** Convert ticks to seconds with §4.3 (`tick = 60/(48*BPM)` s, mid-sequence tempo
   changes honoured; delay-0 notes derive their duration from the sample loop end and tempo — handle
   them as "until next event" rather than a fixed MIDI duration).
4. **Percussion tracks.** A channel whose active instrument is `0x7F` (drums) or which uses `0x7E`
   (SFX list) is not a melodic track; route it to percussion/SFX tracks. Drum pan/ADSR come from the
   font's `Drum` array (`§7.2`), and `notepan`/`nodrumpan` override them (`seqplayer.c:830-841`).
5. **SFX programs are excluded from music tracks** (kind = `sfx_program` in §10: sequences 0, 1, 2,
   109). They are the *routing programs* and effect beds; their channels are mostly `ldlayer`-driven
   one-shot voices and their data contains tables/buffers, not a song.
6. **Do not linearise `dyncall`/`ldseq` tables into code.** In OoT the only sequences with tables are
   0/1/2/109 (§3/§10); music sequences are table-free, so a "read all 109" workflow can treat
   `.table`/`.array` sections of those 4 as data.

### 9.4 SFX vs music, players, and the NA_BGM space

**Players.** The engine runs four sequence players (`gAudioSpecs[0].numSequencePlayers = 4`,
`session_config.c:64-65`); their ids are `SEQ_PLAYER_BGM_MAIN`, `SEQ_PLAYER_FANFARE`, `SEQ_PLAYER_SFX`,
`SEQ_PLAYER_BGM_SUB` (`oot/include/sequence.h:20-25`) [V]. OoT uses them as: main BGM, fanfare/jingle,
SFX program, and a secondary/ambience BGM respectively; the player id is the first argument of SEQ
`runseq` and of the game-side queue commands (`sequence.c:44-84`, `:90-409`) [V]. A sequence started on
the SFX player can overlap BGM; that is why seq 0/1/2/109 exist as separate programs.

**NA_BGM space.** The enum is generated from `sequence_table.h` (`sequence.h:7-11`) and adds
`NA_BGM_MAX` (= number of entries), `NA_BGM_NO_MUSIC = 0x7F`, `NA_BGM_NATURE_SFX_RAIN = 0x80`,
`NA_BGM_DISABLED = 0xFFFF` (`sequence.h:11-16`) [V]. The complete OoT index→name list is Appendix A;
MM's 128-entry name list is at `mm/tools/extract_audio.py:39-167` [V].

**Sequence table flags** (per-entry fourth argument; defined in `oot/src/audio/game/general.c:180-206`,
one bit each) [V]:

| bit | flag | meaning (from the decomp's own comments) |
|---|---|---|
| `1<<0` | `SEQ_FLAG_ENEMY` | allows enemy BGM to override this sequence |
| `1<<1` | `SEQ_FLAG_FANFARE` | one-shot fanfare/jingle (stops when done) |
| `1<<2` | `SEQ_FLAG_FANFARE_GANON` | fanfare that also triggers another fanfare (Ganon-specific) |
| `1<<3` | `SEQ_FLAG_RESTORE` | can be restored by `func_800F5B58` after `func_800F5ACC` |
| `1<<4` | `SEQ_FLAG_RESUME` | sequence can resume where it left off (only 5 sequences have it) |
| `1<<5` | `SEQ_FLAG_RESUME_PREV` | store the previous scene-sequence position for a RESUME sequence |
| `1<<6` | `SEQ_FLAG_SKIP_HARP_INTRO` | write 1 to seq IO port 7 (skips the harp intro) |
| `1<<7` | `SEQ_FLAG_NO_AMBIENCE` | no ambience while this plays |

`SEQ_FLAG_FANFARE`/`_GANON`/`_RESTORE`/`_RESUME`/`_RESUME_PREV`/`_SKIP_HARP_INTRO`/`_NO_AMBIENCE` are
also the mechanism by which the *game* (not the sequence) decides interruptions; an importer can ignore
them for note content but they explain why some sequences start/stop abruptly. One version conditional
exists: `SEQ_0_FLAGS` is `SEQ_FLAG_FANFARE` for NTSC and `FANFARE|ENEMY` for PAL
(`oot/include/tables/sequence_table.h:18-22`) [V] — an example of why flags are per-ROM-version data.

**Measured sequence-table policy distribution** (Appendix A): cache policy 0 = 1 entry (seq 0, the
always-resident SFX program), cache 2 = 84, cache 1 = 25 [V `local:tables/sequence_table.txt`]; all are
`MEDIUM_CART` (2) [V]. The four **SFX programs** are seq 0 = `NA_BGM_GENERAL_SFX`, seq 1 =
`NA_BGM_NATURE_AMBIENCE`, seq 2 = `NA_BGM_FIELD_LOGIC`, seq 109 = `NA_BGM_CUTSCENE_EFFECTS`; n64-census
classifies exactly those four as `sfx_program`, the other 105 as `music` [V artifact
`scratch/n64/work/census/census_oot.json` `sequences[*].kind`]. They are the four `handwritten_sequences`
(`oot/tools/extract_audio.py:34-36`), and their MML sources are in git (§2.6) — that is why the source
comments can be used to audit them (§10).

**How SFX are addressed.** SFX are not separate files: the game's SFX requests are sequence commands
queued onto the SFX player (`sequence.c:90-409`), and the general-SFX program (seq 0) decodes an SFX id
from its sequence IO ports — seq 0's MML source defines `IO_PORT_SFX_INDEX_LOBITS = IO_PORT_4` and
`IO_PORT_SFX_INDEX_HIBITS = IO_PORT_5` (`oot/assets/audio/sequences/seq_0.prg.seq:5-8`) and routes the
id through `dyncall` tables to per-bank channel/effect scripts [V; table specs
`oot/tools/extract_audio.py:159-169`]. The per-bank SFX inventory measured from the soundfont files is
**1,263 SFX ids in 7 banks**: `playerbank` 224, `itembank` 81, `environmentbank` 250, `enemybank` 500,
`systembank` 72, `ocarinabank` 8, `voicebank` 128 [V n64-census artifact `sfx_inventory`]. The mapping
id→(font, SFX list index) is fixed by the game code, not by the sequence; an importer that wants SFX
must reproduce the id→bank tables (seq 0's MML). For music import, channels using instrument 126/127
must be flagged as SFX/drum, not melodic instruments.

---

## 10. Census of the OoT ntsc-1.1 corpus

### 10.1 Method and independent implementations

Two independent parsers were run over the same 109 extracted sequences (byte-identical extraction, see
§2.5):

1. **This task's parser** (`local:census_oot.py`): drives zeldaret/oot's own `CMD_SPEC` disassembler
   (`oot/tools/audio/extraction/disassemble_sequence.py`) with the decomp's table specs for the four
   handwritten programs, plus one documented correction (below); it counts unique
   (section, instruction-start) pairs and records a conflict if the same start decodes to two different
   opcodes.
2. **n64-census's parser** — published as **docs/170 §4.2 (method), §4.3 (what is counted / byte
   accounting), §4.4 (decoder verification) and §6 (OoT census and byte table)**, raw artifact
   `scratch/n64/work/census/census_oot.json`: an independent implementation that also classifies bytes
   into code/data/padding and reconciles with the decomp output. **These are the authoritative numbers
   of this document, and docs/170 is their citation of record**; the JSON artifact is retained here as
   the raw evidence. The artifact reports `decomp_crosscheck_mismatches: []`.

The cross-check that makes the numbers trustworthy: the two parsers agree on every
(section, opcode) pair's presence (115 nonzero pairs), the extracted sequence binaries are
**byte-identical** (109/109 MD5s), and the distinct-instruction totals reconcile (see 10.2).

### 10.2 Instruction counts: distinct instructions vs disassembler visits

| quantity | value |
|---|---|
| **distinct instruction starts (authoritative)** | **134,263** = SEQ **3,596** / CHAN **80,057** / LAYER **50,610** |
| disassembler *visit* total when naively driven over all 109 sequences (this round's `CMD_SPEC` run) | **140,505** = SEQ 7,266 / CHAN 80,568 / LAYER 52,671 |
| difference (this round's visit total − this round's unique-instruction count) | 6,553 |
| n64-census's own decomp-driven visit total (artifact `decomp_visits_total`, table balancing differs) | 129,857 = SEQ 7,266 / CHAN 76,111 / LAYER 46,480 |

The visit counts are not errors: the decomp disassembler re-decodes a code region whenever a branch or
call target points into code that was already reached linearly, so a `loop` body or a shared subroutine
appears once per path that reaches it. The **distinct instruction-start count is the right corpus
statistic** (how many instructions exist), and it is what §5's `Count` column uses. In this round's own
run the unique-instruction count was 133,952 with **zero opcode conflicts** (no start decoded as two
different opcodes), and n64-census's 134,263 differs by 311 instructions attributable to the two
additional entry points it resolves (10.4); the authoritative figure is 134,263. docs/170 §11
(cross-check item 1) reconciles the visit and distinct definitions the same way.

### 10.3 Non-code bytes: why "unknown opcodes = 0" is not the same as "all bytes are code"

Authority: **docs/170 §6** (byte-accounting table) and §4.3 (definition of `gap_padding` vs `gap_data`);
raw artifact fields `bytes_by_section`, `gap_padding_total`, `gap_data_total`. Naming the
bytes is required, because a parser that reports "unknown bytes" without classifying them looks like an
unparsed-corpus defect. Total corpus = **325,264 B**, of which:

| class | bytes | what it is |
|---|---|---|
| SEQ code | 8,554 | sequence-context instructions |
| CHAN code | 139,657 | channel-context instructions |
| LAYER code | 160,941 | layer-context instructions |
| **TABLE** | **2,838** | `dyncall`/`dyntbl` u16 jump tables (seqs 0/1/2/109 only) |
| **ENVELOPE** | **1,436** | envelope point lists (359 points × 4 B) |
| **FILTER** | **336** | 8×s16 filter coefficient blocks |
| **ARRAY** | **32** | array/buffer data |
| **UNKNOWN** | **2** | exactly 2 bytes: the seq-0 out-of-bounds `dyntbl` reference (10.4) |
| **zero padding** | **9,975** | alignment/padding: 9,174 B of it is the tail of seq 2 (`NA_BGM_FIELD_LOGIC`), the rest is per-sequence alignment zeros |
| **data only** | **1,493** | non-code data with non-zero bytes: seq 0 653 B, seq 1 175 B, seq 109 456 B, plus 209 B of small alignment gaps across music sequences |
| **sum** | **325,264** | = Audioseq segment size |

So the acceptance line is: **unknown opcode count = 0** — the disassemblers assert on any command byte
that has no `CMD_SPEC` entry, and both implementations completed all 109 sequences with
`unknown_opcode_errors: 0` (`errors_total: 1` is the single documented seq-0 anomaly in 10.4, not an
opcode). What remains non-code is fully classified above: tables/envelopes/filters/arrays, alignment
padding, and 1,493 B of data payload — **none of it is an unparsed channel or layer**: every channel and
layer reachable from sequence code was decoded and counted.

### 10.4 The one real anomaly: seq 0's `dyntbl` @bug and the missing 96-entry table block

`seq_0.prg.seq` (the decomp's checked-in MML source) contains this instruction and comment at
`oot/assets/audio/sequences/seq_0.prg.seq:13995`:

```
/* 0x5FCD [0xC2 0x60 0xF2] */ dyntbl voicebank_table + 2 * 1 * 128 //! @bug this label points out of bounds of the table
```

The decomp's `seq_disas_tables` entry for seq 0 lists `voicebank_table` with 128 entries
(`oot/tools/extract_audio.py:159-169`), so `+2*1*128` points one whole table past its end (byte `0x60F2`),
which is *code* (`.channel CHAN_60F2` in the same source at line 14031). A retail player executes
`dyntbl` on that value and then `dyncall` on whatever u16 follows; the decomp marks it a bug and the
disassembler cannot assign a length. Our census handles it exactly as the source documents: the reference
is recorded as an anomaly (`dyntable_oob`, target `0x60F2`; 2 UNKNOWN bytes) and not turned into a
table.

The second anomaly is not a bug in the game but in the decomp's `seq_disas_tables` data:
`dyncall playerbank_table + 2*1*128` (`seq_0.prg.seq:162`, `:166`) addresses **block 1 of
`playerbank_table` at byte `0x1E1`, 96 entries (192 B)** — the player-bank table has 224 SFX ids
(application confirms: `playerbank` = 224 in the SFX inventory), i.e. 128 entries in block 0 + 96
entries in block 1. The decomp's spec lists only the first 128, so those 192 B (and the entry points
they reach) were omitted from the decomp-driven disassembly; n64-census resolves them
(`dyntable_block_extended` at byte 481 = `0x1E1`, 96 entries), which is exactly the +192 B TABLE
difference between the two byte tables and the +311 distinct instructions over this round's own run.
Both anomalies are documented in **docs/170 §4.2 and §6** (named-anomalies list).
**An OoT parser must treat `playerbank_table` as 224 entries** (0xE1, 128 + 0x1E1, 96) — the
`@bug` comment above applies to the *voice* bank reference only, not to this one.

### 10.5 Opcode distribution and corpus partitions

The full per-opcode distribution is §5 (sums to 134,263) and is also printed as docs/170 §6.2.
Highlights, all authoritative counts:
SEQ `tempo` 730, `ldchan` 910, `delay` 795, `mutebhv` 109, `mutescale` 109, `initchan` 110, `vol` 132;
CHAN `cdelay` 28,712, `vol` 25,539, `ldlayer` 3,104, `bend` 2,866, `vibdepth` 2,727, `pan` 1,279,
`instr` 1,052, `notepri` 725, `reverb` 715; LAYER `notevg` 17,360, `notedvg` 15,110, `notedv` 5,506,
`ldelay` 1,956, `call` 3,793, `end` 3,559, `transpose` 708, `portamento` 627, `legato` 220. Note the
`cdelay`/`delay` split: short waits (≤15 ticks) are the single-byte `cdelay`, longer waits use `delay`
(`var`) — both write the same channel delay.

Corpus partitions (useful for a parser's test matrix):

* **59 (context, opcode) pairs occur only in the four SFX programs** (n64-census reports the same
  split): SEQ `and,bgez,call,delay1,dyncall,ldseq,rand,rjump,stseq,subio,testchan`;
  CHAN `allocnotelist,and,bendfine,beqz,bgez,break,dellayer,dyncall,dyntbl,dyntblv,effects,font,
  freenotelist,gain,jump,ldchan,ldptr,ldseq,ldseqtoptr,loop,loopend,mutebhv,notealloc,ptrtodyntbl,
  rand,randptr,rbltz,stptrtoseq,subio,testlayer,transpose,vibdelay,vibdepthgrad,vibfreq,vibfreqgrad`;
  LAYER `env,instr,jump,legato,loop,loopend,nolegato,noportamento,notepan,portamento,releaserate,
  rjump,stereo`.
* **8 pairs occur only outside them** (music uses these, the SFX programs don't): CHAN
  `combfilter,freefilter,rldlayer`; LAYER `notevg`; SEQ `beqz,freechan,jump,rldchan`.
* **The remaining pairs are used by both.** Opcodes with count 0 in §5 are legal but unused by the OoT
  retail corpus (e.g. `ldsample`, `runseq`, `stop`, `volmode`, `volscale`, `tempochg`, `rtranspose`,
  `freqscale`, `sustain`, `samplebook`, `ldparams`, `params`, `dyntbllookup`, `randvel`, `randgate`,
  `randtoptr`, `ptradd`, SEQ `notealloc`/`ldshort*arr`/`freenotelist`/`allocnotelist`, and the entire
  LAYER short-note family) — decode them, but do not expect to test them on vanilla OoT music.

### 10.6 Independent checks recorded while censusing

* **Byte-identical extraction**: 109/109 sequence binaries equal n64-census's (MD5 set comparison,
  2026-11-08) [V; docs/170 §11].
* **Opcode-table transcription check**: n64-census parsed docs/166 §5's tables against its artifact:
  **0 count mismatches over 188 rows** (zero-aware), and every non-zero census count appears in those
  tables (docs/170 §11) [V].
* **Handwritten MML source audit**: the number of annotated instructions in the decomp's checked-in MML
  equals the census for the fully-mapped SFX programs: seq 1 = 1,375 = 1,375; seq 2 = 145 = 145. For
  seq 0 the source has 9,606 annotated instructions vs 9,492 statically reachable (114 are only
  reachable after the program's own `stseq` self-modification, or live in the `@bug` region); seq 109
  is 645 vs 637 (8 unreachable). This bounds the residual: **122 instructions of the 134,263
  (0.09 %) are source-annotated but not statically reachable**, all in the two self-modifying SFX
  programs [V: source comment count vs artifact `insns`].
* **Long `var` encodings**: 10 sites use the 2-byte encoding for a value < 128 (9 in seq 0, 1 in seq 1),
  matching the decomp disassembler's own warnings; a parser must accept both forms [V].
* **Unknown references inside seq 0**: the artifact records 7 unresolved `dyncall` targets and 17
  unresolved `ldseq` targets, i.e. array/table data the static analysis cannot size (the `@bug` block
  and hand-written data buffers); this is expected for the SFX bank and does not affect the opcode
  census.
* **Every sequence starts with `0xD3 mutebhv`**: 109/109 first bytes are `0xD3`, followed by `0xD5
  mutescale` in the same 109 sequences [V measured; §1]. No sequence starts at any other byte.

### 10.7 MM and SM64 censuses

* **MM: no census exists or can be produced locally.** The user has no Majora's Mask cartridge image;
  only `Zelda64N64/…Ocarina…` + its USF set exist. MM appears in this document only as the deltas in
  §6, which are source-level and complete for the opcode/table/version facts. An MM census would use
  `mm/baseroms/n64-us/config.yml` (§2.4) + `mm/tools/extract_audio.py` on an MM ROM, then the same
  census code with `MML_VERSION_MM`.
* **SM64** is censused separately and authoritatively in **docs/170 §5** (artifacts
  `scratch/n64/work/census/sm64/`, `census_sm64.json`): **35 sequences** (seq 0 sound player + 34 music),
  **113,585 B**, **37,715 distinct instructions**, **unknown opcodes 0**, all 35 starting `0xD3`. Its
  opcode map differs (§6.5) and is not folded into the OoT numbers; docs/165 (the SM64 format reference)
  is the companion for the per-opcode language.

---

## 11. Open questions

* **Resolved (was [?]) — docs/170 is published.** `docs/170-n64-rom-extraction-and-census.md`
  (2026-11-08) is the citation of record for every §10 number: §4.2/§4.3 for method and byte accounting,
  §4.4 for decoder verification, §6 for the OoT census and byte table, §11 for the independent
  cross-checks and the visit-vs-distinct reconciliation. Its artifact
  `scratch/n64/work/census/census_oot.json` remains the raw evidence. No disagreement: 109/109 sequence
  binaries byte-identical, `decomp_crosscheck_mismatches: []`, and docs/170 §11 records **0 count
  mismatches over 188 rows** against docs/166 §5.
* **[?] MM-only command semantics.** `CHAN 0xA0..0xA8`, `CHAN 0xBE`, `CHAN 0xBD samplestart` (MM),
  `LAYER 0xF0/0xF1` (MM) and `SEQ 0xC3 mutechan` (MM) are documented in the decomp only as
  `TODO DESCRIPTION`; operand widths are known (§5), behaviour is not, and no MM corpus is available to
  measure usage or effect. `SEQ 0xC2` is reserved in `aseq.h` with no assembler macro and no `CMD_SPEC`
  entry — treat as invalid in both dialects.
* **[?] Statically unreachable code in seq 0/109.** 122 source-annotated instructions are only
  reachable after the SFX program rewrites itself with `stseq` (or lie in the `@bug` region). The
  instruction count is static; live execution could reach more or less.
* **[?] The seq-0 `dyntbl + 2*1*128` @bug** cannot be resolved statically: the retail player reads one
  u16 past `voicebank_table` and then `dyncall`s on it. What actually plays/crashes on hardware or
  emulators is unmeasured; the decomp marks it `//! @bug`.
* **[?] `maxTempo` exact integer.** §4.3 derives `maxTempo = 10770` for spec 0/NTSC from the float
  formula (`heap.c:997-1000`); compiler float rounding/`osTvType` could shift the truncation by ±1.
  Validate against a live trace or the built ROM constant before relying on exact tick timing.
* **[?] Other OoT versions / PAL.** Only ntsc-1.1 is measured. PAL changes the refresh/tick law
  (`REFRESH_RATE_PAL 50`, deviation `1.001521`), and `SEQ_0_FLAGS` differs on PAL
  (`sequence_table.h:18-22`); OoT 1.0/1.2 and the GameCube ports may differ in table contents/counts.
  Use the version's `config.yml`/`segments.csv` (§2.4) and re-run the census.
* **[?] MM struct field semantics.** Layouts are identical to OoT, but the decomp names differ
  (`Drum.adsrDecayIndex` vs OoT `releaseRate`; MM `Sample` codec is 3 bits + `unk_0` bit). Whether the
  runtime meaning is identical is untested without an MM ROM.
* **[?] `freechan` runtime behaviour.** The OoT handler only reads its u16 and disables nothing
  (`seqplayer.c:1989-1991`); the authoritative census counts 57 uses of it. Why it is a no-op (and
  what the original intent was) is not documented.
* **[?] LAYER `0xFD delay`.** The shared flow-control handler implements it for layers, but `CMD_SPEC`
  declares `delay` SEQ/CHAN-only and no OoT layer uses it; MM/mods could. Decide permissively on decode,
  strictly on re-assembly.
* **[?] Runtime relocation.** This document defines the *file* layouts (offsets); how the loader
  relocates `soundfont`/`sample`/`book`/`loop` offsets into RAM pointers at load time is described in
  `oot/src/audio/internal/load.c` but has not been re-derived line-by-line here.
* **[?] Reverb/filter DSP details.** The engine's reverb presets (`sReverbSettings`,
  `session_config.c:10-62`), the 8-coefficient filter semantics and the `combfilter` parameters are
  named/measured but their DSP math is out of scope for this format reference (it is engine, not
  container, behaviour).
* **[?] USF fixture interpretation.** The user's `NUS-CZLE-USA.usflib`/`*.miniusf` set follows the USF
  spec (PSF-style container + sparse SR64 ROM + Project64 savestate, `scratch/n64/usf_spec.txt`); it
  was not decoded this round. It can serve as a ROM/state oracle later, not as extracted sequence data.
* **[?] SM64 per-opcode table** is docs/165's deliverable; §6.5 only enumerates the deltas relative to
  OoT that this round could source from `sm64/include/seq_macros.inc`.
* **[?] Why the sequence-table aliases exist** (OoT 87→40; MM five aliases) is game logic; the table
  walk must follow them, but the design rationale is not needed to parse.

---

## 12. Sources

### 12.1 Primary: zeldaret/oot decompilation (read-only clone; commit `14759abf9abb4295de142cdc1452998630ea70fb`)

Format/assembler definitions: `include/audio/aseq.h` (MML docs `:1-51`; version switch `:59-64`;
pitches `:87-217`; special instruments `:219-231`; opcode ids `:239-414`; assembler macros and their
documentation `:568-2518`). Runtime: `include/audio.h` (constants `:13-28`; enums `:88-139`; sample/
soundfont structs `:188-265`; script state `:320-326`; player/channel/layer structs `:328-520`);
`include/tables/sequence_table.h` (110 sequence definitions + flags); `include/sequence.h`
(NA_BGM/player ids/flags-adjacent enums); `include/soundfont_file.h` (envelope macros);
`src/audio/internal/seqplayer.c` (argument table `:80-162`; flow control `:171-262`; layer pipeline
`:596-1186`; channel pipeline `:1259-2146`; sequence pipeline `:1821-2146`); `src/audio/internal/
synthesis.c` (`:167-178` tick loop); `src/audio/internal/heap.c` (`:961-1015` audio spec/tick/maxTempo);
`src/audio/internal/load.c` (`:1299-1326` TV-type constants); `src/audio/internal/data.c` (default
envelopes/short-note tables/pitch tables); `src/audio/internal/playback.c` (pan/volume application);
`src/audio/game/session_config.c` (`gAudioSpecs`, reverb settings); `src/audio/game/general.c`
(SEQ_FLAG definitions `:180-206`, sequence lifecycle); `src/audio/game/sequence.c` (game-side queue
API `:44-409`); `src/audio/tables/{sequence,soundfont,samplebank}_table.c` (table builders).

Tooling: `tools/dmadata.py`; `tools/decompress_baserom.py`; `tools/extract_baserom.py`;
`tools/extract_audio.py` (per-version table offsets `:28-36`; handwritten list `:34-36`; enum names
`:39-150`; table specs `:158-186`); `tools/audio/extraction/audio_tables.py`; `audio_extract.py`;
`audiobank_file.py`; `audiobank_structs.py`; `audiotable.py`; `disassemble_sequence.py` (CMD_SPEC
`:414-605`; MML versions `:60-64`); `tools/audio/sampleconv/src/codec/vadpcm.c` (decode `:150-247`,
driver `:1193-1253`); `tools/audio/sampleconv/src/codec/vadpcm.h` (frame/book/loop sizes);
`baseroms/ntsc-1.1/{config.yml,segments.csv,checksum-US.md5}`; `README.md:30-33` (version MD5s);
`assets/audio/sequences/seq_{0,1,2,109}.prg.seq` (handwritten MML with byte annotations).

### 12.2 Primary: zeldaret/mm decompilation (read-only clone)

`include/audio/aseq.h` (byte-identical to OoT's, sha1 `b8f7a793…`);
`include/audio/soundfont.h` (MM struct names/layouts); `include/tables/sequence_table.h` (128 entries,
5 aliases); `tools/extract_audio.py` (version table offsets `:28-36`, handwritten `:34-36`, 128 enum
names `:39-167`, table specs `:178-205`); `baseroms/{n64-us,n64-jp-1.1}/{config.yml,segments.csv}`;
`src/audio/lib/*` + `src/audio/*` directory survey (engine refactor).

### 12.3 Primary: zeldaret/sm64 decompilation (read-only clone)

`include/seq_macros.inc` (135 generated assembler macros = the SM64 sequence language byte map);
`src/audio/seqplayer.c` (player), `src/audio/{load,heap,synthesis}.c`; used only for the §6.5 deltas.

### 12.4 Community/secondary [C]

* **seq64 ABI files** `scratch/n64/decomp/seq64/abi/4 - Zelda.xml` and
  `4b - Zelda community only.xml` (GPL-3; read for *corroboration only*, nothing copied). They
  independently confirm the command names/opcode numbers used in §5, e.g. `notedvg` cmd 0/`cmdend`
  63, `notedv` cmd 64, `cdelay` cmd 0/`cmdend` 15, `mutebhv` cmd 202 (channel), `testchan` cmd 0
  (`4 - Zelda.xml:4,11,106,251,399`). Where this document and the XML disagree, the decomp source wins
  by the evidence rules at the top of this file.
* **USF specification v1.2** (`scratch/n64/usf_spec.txt:6-101`; hcs64 USF format): PSF-style container
  v0x21, reserved area = sparse SR64 ROM image + Project64 v1.4 savestate; explains what the user's
  `.usflib`/`.miniusf` fixture is (a cartridge/state oracle, not extracted assets).
* N64 hardware baseline for the audio interface/refresh-rate framing (N64 Programming Manual / n64brew
  audio-interface pages cached under `scratch/n64/n64brew_Audio_Interface.html`) — used only for the
  "AI buffer = refresh-rate frame" framing in §4.3.

### 12.5 Measured local artefacts (scratch; gitignored, reproduced by §2.5)

`local:prep_rom.py` (byteswap + identify), `local:oot-us-reva.z64`,
`local:verify_rom.py` (Yaz0+dmadata+CIC-X105 → `a11496a4…` reproduction), `local:extract_oot.py`
(segments + AudioTable walk + 109 sequence binaries + table dumps), `local:seq/*.aseq`,
`local:tables/{sequence,soundfont,samplebank}_table.txt` + `sequence_font_table.bin`,
`local:census_oot.py` + `local:census_oot.json` (this round's own census),
`local:opcode_table.md`, `local:census_summary.txt`, `local:vadpcm_test.py` (test vectors),
`local:update_doc_counts_auth.py`/`repair_doc.py` (document generation tooling), and the n64-census
artifacts under `scratch/n64/work/census/` (`census_oot.json` (authoritative census), `census_sm64.json`,
`oot/extract_manifest.json`, `sm64/extract_manifest.json`, extracted sequence dirs). The published
write-up of those artifacts is **docs/170**; it defines its own `local:` prefix to mean
`scratch/n64/work/census/`, unlike this document's `local:` (= `scratch/n64/work/oot/`, §2.5).


---

## Appendix A — OoT ntsc-1.1 `gSequenceTable`, all 110 entries

Measured (§2.5): `gSequenceTable` at `code+0x102C90`, 110 entries; 109 real + entry 87 is a
pointer alias to entry 40 (§3.3). `kind` is n64-census's classification (§10): `sfx_program`
= the four handwritten programs (§9.4), `music` = everything else. `cachePolicy` values are
§3.1; `fonts` are the ids from `gSequenceFontTable` (§3.4). Machine-readable source:
`local:tables/sequence_table.txt`; sizes sum to 325,264 B = the whole Audioseq segment [V].

| idx | NA_BGM enum | kind | bytes | cachePolicy | fonts (gSequenceFontTable) |
|---|---|---|---|---|---|
| 0 | `NA_BGM_GENERAL_SFX` | sfx_program | 0x006A90 | 0 | 1, 0 |
| 1 | `NA_BGM_NATURE_AMBIENCE` | sfx_program | 0x001040 | 2 | 2 |
| 2 | `NA_BGM_FIELD_LOGIC` | sfx_program | 0x002500 | 2 | 3 |
| 3 | `NA_BGM_FIELD_INIT` | music | 0x000AB0 | 2 | 3 |
| 4 | `NA_BGM_FIELD_DEFAULT_1` | music | 0x000890 | 2 | 3 |
| 5 | `NA_BGM_FIELD_DEFAULT_2` | music | 0x000980 | 2 | 3 |
| 6 | `NA_BGM_FIELD_DEFAULT_3` | music | 0x000B80 | 2 | 3 |
| 7 | `NA_BGM_FIELD_DEFAULT_4` | music | 0x0007A0 | 2 | 3 |
| 8 | `NA_BGM_FIELD_DEFAULT_5` | music | 0x0005C0 | 2 | 3 |
| 9 | `NA_BGM_FIELD_DEFAULT_6` | music | 0x000730 | 2 | 3 |
| 10 | `NA_BGM_FIELD_DEFAULT_7` | music | 0x0006A0 | 2 | 3 |
| 11 | `NA_BGM_FIELD_DEFAULT_8` | music | 0x000740 | 2 | 3 |
| 12 | `NA_BGM_FIELD_DEFAULT_9` | music | 0x000900 | 2 | 3 |
| 13 | `NA_BGM_FIELD_DEFAULT_A` | music | 0x0006F0 | 2 | 3 |
| 14 | `NA_BGM_FIELD_DEFAULT_B` | music | 0x000820 | 2 | 3 |
| 15 | `NA_BGM_FIELD_ENEMY_INIT` | music | 0x0006B0 | 2 | 3 |
| 16 | `NA_BGM_FIELD_ENEMY_1` | music | 0x0007C0 | 2 | 3 |
| 17 | `NA_BGM_FIELD_ENEMY_2` | music | 0x000800 | 2 | 3 |
| 18 | `NA_BGM_FIELD_ENEMY_3` | music | 0x0009F0 | 2 | 3 |
| 19 | `NA_BGM_FIELD_ENEMY_4` | music | 0x000960 | 2 | 3 |
| 20 | `NA_BGM_FIELD_STILL_1` | music | 0x0005F0 | 2 | 3 |
| 21 | `NA_BGM_FIELD_STILL_2` | music | 0x000650 | 2 | 3 |
| 22 | `NA_BGM_FIELD_STILL_3` | music | 0x000580 | 2 | 3 |
| 23 | `NA_BGM_FIELD_STILL_4` | music | 0x000670 | 2 | 3 |
| 24 | `NA_BGM_DUNGEON` | music | 0x000170 | 2 | 11 |
| 25 | `NA_BGM_KAKARIKO_ADULT` | music | 0x001AB0 | 2 | 3 |
| 26 | `NA_BGM_ENEMY` | music | 0x0010F0 | 2 | 3 |
| 27 | `NA_BGM_BOSS` | music | 0x000F30 | 2 | 3 |
| 28 | `NA_BGM_INSIDE_DEKU_TREE` | music | 0x000310 | 2 | 4 |
| 29 | `NA_BGM_MARKET` | music | 0x000710 | 2 | 5 |
| 30 | `NA_BGM_TITLE` | music | 0x001100 | 2 | 6 |
| 31 | `NA_BGM_LINK_HOUSE` | music | 0x000570 | 2 | 3 |
| 32 | `NA_BGM_GAME_OVER` | music | 0x0001B0 | 1 | 35 |
| 33 | `NA_BGM_BOSS_CLEAR` | music | 0x000630 | 2 | 3 |
| 34 | `NA_BGM_ITEM_GET` | music | 0x000150 | 1 | 35 |
| 35 | `NA_BGM_OPENING_GANON` | music | 0x000560 | 2 | 3 |
| 36 | `NA_BGM_HEART_GET` | music | 0x000230 | 1 | 35 |
| 37 | `NA_BGM_OCA_LIGHT` | music | 0x0004C0 | 1 | 18 |
| 38 | `NA_BGM_JABU_JABU` | music | 0x0009A0 | 2 | 7 |
| 39 | `NA_BGM_KAKARIKO_KID` | music | 0x0028D0 | 2 | 8 |
| 40 | `NA_BGM_GREAT_FAIRY` | music | 0x0004D0 | 2 | 9 |
| 41 | `NA_BGM_ZELDA_THEME` | music | 0x000A00 | 2 | 9 |
| 42 | `NA_BGM_FIRE_TEMPLE` | music | 0x000E70 | 2 | 10 |
| 43 | `NA_BGM_OPEN_TRE_BOX` | music | 0x000450 | 1 | 3 |
| 44 | `NA_BGM_FOREST_TEMPLE` | music | 0x001720 | 2 | 12 |
| 45 | `NA_BGM_COURTYARD` | music | 0x0005A0 | 2 | 3 |
| 46 | `NA_BGM_GANON_TOWER` | music | 0x0012E0 | 2 | 30 |
| 47 | `NA_BGM_LONLON` | music | 0x0025A0 | 2 | 13 |
| 48 | `NA_BGM_GORON_CITY` | music | 0x000A20 | 2 | 14 |
| 49 | `NA_BGM_FIELD_MORNING` | music | 0x0011A0 | 2 | 3 |
| 50 | `NA_BGM_SPIRITUAL_STONE` | music | 0x000540 | 1 | 3 |
| 51 | `NA_BGM_OCA_BOLERO` | music | 0x000490 | 1 | 18 |
| 52 | `NA_BGM_OCA_MINUET` | music | 0x000510 | 1 | 18 |
| 53 | `NA_BGM_OCA_SERENADE` | music | 0x000790 | 1 | 18 |
| 54 | `NA_BGM_OCA_REQUIEM` | music | 0x000590 | 1 | 18 |
| 55 | `NA_BGM_OCA_NOCTURNE` | music | 0x0005B0 | 1 | 18 |
| 56 | `NA_BGM_MINI_BOSS` | music | 0x001310 | 2 | 3 |
| 57 | `NA_BGM_SMALL_ITEM_GET` | music | 0x0001C0 | 1 | 35 |
| 58 | `NA_BGM_TEMPLE_OF_TIME` | music | 0x000980 | 2 | 9 |
| 59 | `NA_BGM_EVENT_CLEAR` | music | 0x000390 | 1 | 3 |
| 60 | `NA_BGM_KOKIRI` | music | 0x000F90 | 2 | 15 |
| 61 | `NA_BGM_OCA_FAIRY_GET` | music | 0x0003E0 | 1 | 9 |
| 62 | `NA_BGM_SARIA_THEME` | music | 0x000960 | 2 | 5 |
| 63 | `NA_BGM_SPIRIT_TEMPLE` | music | 0x001A00 | 2 | 16 |
| 64 | `NA_BGM_HORSE` | music | 0x001A80 | 2 | 17 |
| 65 | `NA_BGM_HORSE_GOAL` | music | 0x000660 | 2 | 17 |
| 66 | `NA_BGM_INGO` | music | 0x001AD0 | 2 | 17 |
| 67 | `NA_BGM_MEDALLION_GET` | music | 0x0005B0 | 1 | 3 |
| 68 | `NA_BGM_OCA_SARIA` | music | 0x0000B0 | 1 | 0 |
| 69 | `NA_BGM_OCA_EPONA` | music | 0x000140 | 1 | 0 |
| 70 | `NA_BGM_OCA_ZELDA` | music | 0x000170 | 1 | 0 |
| 71 | `NA_BGM_OCA_SUNS` | music | 0x000080 | 1 | 0 |
| 72 | `NA_BGM_OCA_TIME` | music | 0x000130 | 1 | 0 |
| 73 | `NA_BGM_OCA_STORM` | music | 0x0000D0 | 1 | 0 |
| 74 | `NA_BGM_NAVI_OPENING` | music | 0x000480 | 2 | 3 |
| 75 | `NA_BGM_DEKU_TREE_CS` | music | 0x000410 | 2 | 9 |
| 76 | `NA_BGM_WINDMILL` | music | 0x001020 | 2 | 8 |
| 77 | `NA_BGM_HYRULE_CS` | music | 0x000B70 | 2 | 19 |
| 78 | `NA_BGM_MINI_GAME` | music | 0x000E10 | 2 | 20 |
| 79 | `NA_BGM_SHEIK` | music | 0x0004A0 | 2 | 9 |
| 80 | `NA_BGM_ZORA_DOMAIN` | music | 0x0011A0 | 2 | 21 |
| 81 | `NA_BGM_APPEAR` | music | 0x000210 | 1 | 3 |
| 82 | `NA_BGM_ADULT_LINK` | music | 0x000A30 | 2 | 3 |
| 83 | `NA_BGM_MASTER_SWORD` | music | 0x000300 | 2 | 3 |
| 84 | `NA_BGM_INTRO_GANON` | music | 0x000310 | 2 | 3 |
| 85 | `NA_BGM_SHOP` | music | 0x000EC0 | 2 | 22 |
| 86 | `NA_BGM_CHAMBER_OF_SAGES` | music | 0x000470 | 2 | 19 |
| 87 | `NA_BGM_FILE_SELECT` | pointer | pointer -> 40 | 2 | 9 |
| 88 | `NA_BGM_ICE_CAVERN` | music | 0x0003A0 | 2 | 23 |
| 89 | `NA_BGM_DOOR_OF_TIME` | music | 0x000220 | 1 | 18 |
| 90 | `NA_BGM_OWL` | music | 0x000720 | 1 | 36 |
| 91 | `NA_BGM_SHADOW_TEMPLE` | music | 0x001130 | 2 | 24 |
| 92 | `NA_BGM_WATER_TEMPLE` | music | 0x001890 | 2 | 25 |
| 93 | `NA_BGM_BRIDGE_TO_GANONS` | music | 0x000490 | 1 | 19 |
| 94 | `NA_BGM_SEAL_OF_SAGES` | music | 0x000160 | 2 | 32 |
| 95 | `NA_BGM_GERUDO_VALLEY` | music | 0x001DC0 | 2 | 27 |
| 96 | `NA_BGM_POTION_SHOP` | music | 0x000360 | 2 | 28 |
| 97 | `NA_BGM_KOTAKE_KOUME` | music | 0x000AC0 | 2 | 29 |
| 98 | `NA_BGM_ESCAPE` | music | 0x000CD0 | 2 | 3 |
| 99 | `NA_BGM_UNDERGROUND` | music | 0x000580 | 2 | 31 |
| 100 | `NA_BGM_GANONDORF_BOSS` | music | 0x001730 | 2 | 32 |
| 101 | `NA_BGM_GANON_BOSS` | music | 0x0011B0 | 2 | 32 |
| 102 | `NA_BGM_OCARINA_OF_TIME` | music | 0x000640 | 2 | 9 |
| 103 | `NA_BGM_STAFF_1` | music | 0x002610 | 2 | 33 |
| 104 | `NA_BGM_STAFF_2` | music | 0x0034A0 | 2 | 34 |
| 105 | `NA_BGM_STAFF_3` | music | 0x0018B0 | 2 | 33 |
| 106 | `NA_BGM_STAFF_4` | music | 0x0008A0 | 2 | 9 |
| 107 | `NA_BGM_FIRE_BOSS` | music | 0x001370 | 2 | 32 |
| 108 | `NA_BGM_TIMED_MINI_GAME` | music | 0x0008A0 | 2 | 3 |
| 109 | `NA_BGM_CUTSCENE_EFFECTS` | sfx_program | 0x000940 | 2 | 1, 0 |

---

## Appendix B — OoT ntsc-1.1 `gSoundFontTable` / `gSampleBankTable`

Measured (§2.5, §3.5, §7). `gSoundFontTable` at `code+0x102860` (38 entries; offsets are into
`Audiobank`); `gSampleBankTable` at `code+0x103380` (7 entries; offsets into `Audiotable`,
entry 1 is an alias of 0). The real soundfont sizes sum to 117,328 B and the real sample-bank
sizes to 4,590,288 B = the two segment sizes [V]. `sample banks (normal, DD)`: 0xFF = none
(OoT has no 64DD alternative bank). Machine-readable sources:
`local:tables/soundfont_table.txt`, `local:tables/samplebank_table.txt`.

### B.1 gSoundFontTable (38 entries)

| idx | Audiobank offset | bytes | cachePolicy | sample banks (normal, DD) | instr | drums | SFX |
|---|---|---|---|---|---|---|---|
| 0 | 0x00000000 | 0x003AA0 | 0 | (0, 255) | 92 | 4 | 136 |
| 1 | 0x00003AA0 | 0x0017B0 | 0 | (0, 255) | 51 | 1 | 41 |
| 2 | 0x00005250 | 0x000CE0 | 2 | (0, 255) | 21 | 0 | 0 |
| 3 | 0x00005F30 | 0x0015D0 | 2 | (1, 255) | 16 | 64 | 0 |
| 4 | 0x00007500 | 0x000100 | 2 | (2, 255) | 2 | 0 | 0 |
| 5 | 0x00007600 | 0x000B60 | 2 | (1, 255) | 13 | 64 | 0 |
| 6 | 0x00008160 | 0x000520 | 2 | (1, 255) | 15 | 0 | 0 |
| 7 | 0x00008680 | 0x000840 | 2 | (3, 255) | 10 | 64 | 0 |
| 8 | 0x00008EC0 | 0x000B20 | 2 | (1, 255) | 10 | 64 | 0 |
| 9 | 0x000099E0 | 0x000FC0 | 2 | (1, 255) | 13 | 64 | 0 |
| 10 | 0x0000A9A0 | 0x0009D0 | 2 | (1, 255) | 10 | 64 | 0 |
| 11 | 0x0000B370 | 0x000390 | 2 | (1, 255) | 4 | 0 | 0 |
| 12 | 0x0000B700 | 0x000320 | 2 | (1, 255) | 3 | 0 | 0 |
| 13 | 0x0000BA20 | 0x0006F0 | 2 | (1, 255) | 16 | 0 | 0 |
| 14 | 0x0000C110 | 0x000390 | 2 | (5, 255) | 5 | 0 | 0 |
| 15 | 0x0000C4A0 | 0x000B40 | 2 | (1, 255) | 16 | 0 | 0 |
| 16 | 0x0000CFE0 | 0x0009E0 | 2 | (6, 255) | 10 | 64 | 0 |
| 17 | 0x0000D9C0 | 0x000560 | 2 | (1, 255) | 15 | 0 | 0 |
| 18 | 0x0000DF20 | 0x000CC0 | 1 | (1, 255) | 13 | 64 | 0 |
| 19 | 0x0000EBE0 | 0x0003A0 | 2 | (1, 255) | 4 | 0 | 0 |
| 20 | 0x0000EF80 | 0x000AA0 | 2 | (1, 255) | 10 | 64 | 0 |
| 21 | 0x0000FA20 | 0x000A60 | 2 | (1, 255) | 10 | 64 | 0 |
| 22 | 0x00010480 | 0x000BF0 | 2 | (1, 255) | 11 | 64 | 0 |
| 23 | 0x00011070 | 0x0001F0 | 2 | (1, 255) | 4 | 0 | 0 |
| 24 | 0x00011260 | 0x000860 | 2 | (1, 255) | 9 | 0 | 0 |
| 25 | 0x00011AC0 | 0x0005B0 | 2 | (1, 255) | 8 | 0 | 0 |
| 26 | 0x00012070 | 0x000250 | 2 | (1, 255) | 15 | 0 | 0 |
| 27 | 0x000122C0 | 0x0004E0 | 2 | (1, 255) | 12 | 0 | 0 |
| 28 | 0x000127A0 | 0x0004C0 | 2 | (1, 255) | 5 | 0 | 0 |
| 29 | 0x00012C60 | 0x000C00 | 2 | (1, 255) | 12 | 64 | 0 |
| 30 | 0x00013860 | 0x000270 | 2 | (1, 255) | 5 | 0 | 0 |
| 31 | 0x00013AD0 | 0x000640 | 2 | (1, 255) | 8 | 0 | 0 |
| 32 | 0x00014110 | 0x001300 | 2 | (1, 255) | 16 | 64 | 0 |
| 33 | 0x00015410 | 0x0011A0 | 2 | (1, 255) | 16 | 64 | 0 |
| 34 | 0x000165B0 | 0x001720 | 2 | (1, 255) | 16 | 64 | 0 |
| 35 | 0x00017CD0 | 0x000DE0 | 1 | (1, 255) | 15 | 64 | 0 |
| 36 | 0x00018AB0 | 0x000660 | 1 | (1, 255) | 15 | 0 | 0 |
| 37 | 0x00019110 | 0x003940 | 2 | (0, 255) | 2 | 0 | 0 |

### B.2 gSampleBankTable (7 entries)

| idx | Audiotable offset | bytes | cachePolicy | note |
|---|---|---|---|---|
| 0 | 0x00000000 | 0x3FA9E0 | 4 | real bank |
| 1 | 0x00000000 | 0x000000 | 4 | pointer to bank 0 (alias) |
| 2 | 0x003FA9E0 | 0x005CD0 | 4 | real bank |
| 3 | 0x004006B0 | 0x01D0B0 | 4 | real bank |
| 4 | 0x0041D760 | 0x00A5D0 | 4 | real bank |
| 5 | 0x00427D30 | 0x00FAB0 | 4 | real bank |
| 6 | 0x004377E0 | 0x0292F0 | 4 | real bank |


