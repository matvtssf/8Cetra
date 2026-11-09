# N64 ROM extraction and opcode/bank census — Super Mario 64 (US) and Ocarina of Time (ntsc-1.1 US)

**Status: reference (measured facts).** Round 2026-11-08. Owner: `deepseek-flash:n64-census` (task-5).
This is the measurement backbone for the N64 input family: reproducible extraction of both games'
audio assets from the user's own cartridges, an opcode census over **every** sequence in both corpora,
and bank / instrument / sample / SFX inventories. docs/165 (SM64 format), docs/166 (OoT/MM format),
docs/167/168 (import design and plan) and docs/169 (USF oracle) cite the numbers here; this document
owns the measurement, those documents own the format semantics.

Provenance rule: every number below was produced on this machine by the scripts named in §10 from
the ROM fixtures in `Mario64N64/` and `Zelda64N64/` (read-only; copies only) plus the read-only decomp
clones `scratch/n64/decomp/{sm64,oot}`. Nothing was copied from another teammate's summary — the
independent cross-checks are listed in §11, including where they differ and why.

Evidence tags:

| tag | meaning in this document |
|---|---|
| **[V]** | verified against a cited primary source (decomp file:line, header, or the ROM bytes themselves) |
| **[M]** | measured on this machine by the named script/artifact in §10; reproducible from the recipes there |
| **[C]** | community/secondary claim or reconstructed identifier, not independently proven here |
| **[?]** | open question, collected in §12 |

Path prefixes: `sm64/…` = `scratch/n64/decomp/sm64/…`; `oot/…` = `scratch/n64/decomp/oot/…`;
`local:…` = `scratch/n64/work/census/…` (this task's gitignored work area).

---

## 1. Fixtures and version identification

Both fixtures are user data and were opened read-only. Every extraction writes a **copy** under
`local:`; nothing under `Mario64N64/` or `Zelda64N64/` was written, moved or deleted (§10).

| game | fixture file | bytes | first bytes | format |
|---|---|---|---|---|
| Super Mario 64 (USA) | `Mario64N64/Super Mario 64 (USA).z64` | 8,388,608 (0x800000) | `80 37 12 40` | big-endian `.z64` (magic 0x80371240) |
| Ocarina of Time (USA) (Rev A) | `Zelda64N64/Legend of Zelda, The - Ocarina of Time (USA) (Rev A).n64` | 33,554,432 (0x2000000) | `37 80 40 12` | 16-bit **byteswapped** `.n64` (magic of the z64 form: 0x80371240) |

**SM64 identification [V][M]:** sha1 of the fixture = `9bef1128717f958171a4afac3ed78ee2bb4e86ce`,
identical to `sm64/sm64.us.sha1`; md5 = `20b854b239203baf6c961b850a4a51a2`. This is the exact US
retail ROM the decompilation builds (`sm64/assets.json` offsets are valid against it directly, no
decompression step — see §2).

**OoT identification [V][M]:** a byte-pair swap of the fixture produces a z64 image with md5
`721fdcc6f5f34be55c43a807f2a16af4` = `oot/baseroms/ntsc-1.1/checksum-US-compressed.md5`; the decomp
README's version table lists that md5 for **ntsc-1.1 (US)** [V `oot/README.md` version table]. The
title's "Rev A" therefore *is* ntsc-1.1 (US); z64 sha1 = `d3ecb253776cd847a5aa63d859d8c89a2f37b364`.
So OoT extraction is fully supported by zeldaret/oot (no unsupported-version fallback was needed).

**OoT decompressed-image identity [V][M]:** after the pipeline of §3 the image has md5
`a11496a4abcd9f173f2f2a342a6370d2` = `oot/baseroms/ntsc-1.1/checksum-US.md5`. Reproducing that md5
requires one non-obvious step: `oot/tools/decompress_baserom.py` rewrites the **CIC-X105 header CRC**
at ROM offset 0x10 after decompression (`update_crc` → `ipl3checksum`), and the decomp's expected md5
is of that rewritten image. We ported the checksum from `oot/tools/n64chksum.c:13-85` (CIC-6105 seed
0xDF26F436, t1..t6 over 0x1000..0x101000) into `local:extract_oot.py`; with the CRC written the md5
matches exactly, which also closes the `[?]` flag left by the cross-checking teammate who had compared
only the pre-CRC image (51d96f45…). [V][M]

---

## 2. SM64 extraction route (reproducible)

SM64 does not use the Zelda64 AudioTable container. The ROM already contains the audio data
uncompressed at fixed absolute offsets described by the decomp's asset table, so extraction is a
straight slice (no mio0/decomp build needed).

| asset | ROM offset | size | verification |
|---|---|---|---|
| `sound_data.ctl` = `gSoundDataADSR` (`@sound ctl us`) | 0x57B720 (5,748,512) | 97,856 | assets.json size [V]; parsed as ctl v1 in §7 |
| `sound_data.tbl` = `gSoundDataRaw` (`@sound tbl us`) | 0x593560 (5,846,368) | 2,216,704 | assets.json size [V]; parsed as tbl v2 in §7 |
| `sequences.bin` (`gMusicData`) ALSeqFile header | 0x7B0860 | 0x120 | rev=3, seqCount=35, entry 1 offset/length match the first assets.json sequence [V] |
| seq 0 `00_sound_player` (first in filename order) | 0x7B0980 | 13,456 (0x3490) | table entry 0 (offset 0x120, len 0x3490) [V] |
| seq 1..0x22 (34 music sequences) | 0x7B3E10 .. 0x7CC619 | 100,129 total | every assets.json entry's offset+length matches the gMusicData table; 34/34 sizes OK [M] |
| `gBankSetsData` | 0x7CC620 | 256 | 35-entry offset table; 46 bank assignments; parsed in §7 [V] |

Sequence 0 has no `assets.json` entry: the decomp keeps it as checked-in assembly
(`sm64/sound/sequences/00_sound_player.s`, macro form in `sm64/include/seq_macros.inc`) that the build
assembles into `sequences.bin` first. We recover its bytes from the ROM's own **ALSeqFile header**
(`s16 revision; s16 seqCount; {u32 offset; s32 len} seqArray[seqCount]`, `sm64/include/PR/libaudio.h:33-47`),
which is strictly better than scanning: the table gives offset 0x120 and length 13,456 and the first
bytes are `D3 60 D5 00 DB 7F DD 78 D7 03 FF 90 00 2E …` = `seq_setmutebhv 0x60, seq_setmutescale 0,
seq_setvol 127, seq_settempo 120, seq_initchannels 0x3FF, seq_startchannel 0, .channel0 …` exactly as
the checked-in assembly begins [V].

Commands (PowerShell, from the repo root; Python 3.13 on PATH):

```
python scratch/n64/work/census/extract_sm64.py
# -> scratch/n64/work/census/sm64/{sound_data.ctl,sound_data.tbl,
#    sequences/{00_sound_player.bin,01..22*.m64},sequences.bin.header.bin,extract_manifest.json}
```

The script sha1-checks the fixture against `sm64/sm64.us.sha1` before writing, asserts every sliced
size against `assets.json`, and asserts every gMusicData table entry against the asset table; a failure
exits non-zero. Output is entirely under `scratch/` (gitignored). [M]

---

## 3. OoT extraction route (reproducible)

OoT is fully dmadata/Yaz0-compressed. The route is the decomp's documented pipeline
(`oot/tools/decompress_baserom.py` → `extract_baserom.py` → `extract_audio.py`), reimplemented as one
script so it needs no extra Python packages and writes only under `local:`.

1. **Byteswap a copy** (z64), check md5 = `721fdcc6…` (§1).
2. **DMA walk:** dmadata table at ROM 0x7430 (`oot/baseroms/ntsc-1.1/config.yml: dmadata_start`),
   1,510 entries; 1,456 are Yaz0 ('Yaz0' magic, decompressed in-script); segments are written at their
   VROM offsets. The output image is 55,046,144 bytes (0x347F000).
3. **Decomp post-processing:** rewrite every dmadata entry as `(vromStart,vromEnd,vromStart,0)` and
   rewrite the CIC-X105 header CRC at 0x10 (see §1). md5 must equal `checksum-US.md5`; it does.
4. **Slice named segments** in `oot/baseroms/ntsc-1.1/segments.csv` order (= dmadata order):

   | segment | VROM range | size | md5 |
   |---|---|---|---|
   | `code` | 0x00A87000..0x00B8AEF0 | 0x103EF0 (1,064,688) | `1d3f89531a858d95a685a5dcf323ac97` |
   | `Audiobank` | 0x0000D390..0x00029DE0 | 0x1CA50 (117,328) | `339614255f179a1e308d954d8f7ffc0a` |
   | `Audioseq` | 0x00029DE0..0x00079470 | 0x4F690 (325,264) | `dfae5aa88fd8a035c4ec7c452f314c83` |
   | `Audiotable` | 0x00079470..0x004D9F40 | 0x460AD0 (4,590,288) | `765b86f0032a48906be188453cea40af` |

5. **Four descriptor tables live inside `code`** at the version's symbol VRAM addresses minus the code
   segment base 0x800110A0 (`oot/baseroms/ntsc-1.1/config.yml: variables`) [V]:

   | table | code offset | VA | entries |
   |---|---|---|---|
   | `gSoundFontTable` | 0x102860 | 0x80113900 | 38 |
   | `gSequenceFontTable` | 0x102AD0 | 0x80113B70 | raw 448-byte per-sequence font-index table (not an AudioTable) |
   | `gSequenceTable` | 0x102C90 | 0x80113D30 | 110 |
   | `gSampleBankTable` | 0x103380 | 0x80114420 | 7 |

   Layout per `oot/tools/audio/extraction/audio_tables.py`: header `{s16 numEntries; s16 unk; u32 romAddr;
   u8 pad[8]}`, then entries `{u32 romAddr; u32 size; s8 medium; s8 cachePolicy; s16 shortData1..3}`.
   In the retail ROM the header `romAddr` fields are **0**; entry offsets are therefore *segment-relative*
   (Audiobank/Audioseq/Audiotable relative) — the same reading `audio_extract.py` uses. `shortData2/3`
   carry numInstruments/numDrums and numSfx for soundfonts; numSfx is 177 total.
6. **Slice the 109 real sequences** out of `Audioseq` ($base=0$, entry offset/size straight from the
   sequence table): 109 files, sizes sum to exactly 325,264 = the whole `Audioseq` segment [V]. The
   sequence table's one pointer entry is index 87 → 40 (`NA_BGM_CHAMBER_OF_SAGES` → `NA_BGM_GREAT_FAIRY`),
   so the table has 110 ids but 109 distinct binaries. Handwritten SFX programs keep their `.prg`
   marker: indices 0, 1, 2, 109 (= `NA_BGM_GENERAL_SFX`, `NA_BGM_NATURE_AMBIENCE`,
   `NA_BGM_FIELD_LOGIC`, `NA_BGM_CUTSCENE_EFFECTS`).

Commands (PowerShell, repo root):

```
python scratch/n64/work/census/extract_oot.py
# -> scratch/n64/work/census/oot/{oot-us-reva.z64,segments/{code,Audiobank,Audioseq,
#    Audiotable,sequence_font_table.bin},seq/seq_<n>[.prg].aseq,extract_manifest.json}
```

**Why not literally `oot/tools/extract_audio.py`?** That script needs the compiled `sampleconv`
binary (`audio_extract.py:413-414` asserts it exists) to decode VADPCM samples to WAV; no C compiler
is on this machine's PATH and the decomp clones are read-only, so the decomp's shipped script cannot
run end-to-end here. Its *audio-table and soundfont parsing classes* are reused verbatim instead
(`AudioCodeTable`, `AudioTableFile`, `AudiobankFile` from the same CC0 `tools/audio/extraction/`
tree): they walk the same tables and enforce the same coverage assertions, and this census parses
sequence slicing from the same table entries. The extraction therefore reproduces the decomp's table
walk and segment md5s, and the only skipped step is the sample→WAV decode, which no census number
below depends on. [M]

**Independent cross-check [M]:** all 109 extracted sequence binaries are md5-identical to the
independent extraction done by teammate `n64-zelda` (`scratch/n64/work/oot/seq/`), and the `code`
segment md5 is identical to theirs. The two implementations share no code (theirs is a separate
minimal extractor). The decompressed-image md5 (`a11496a4…`) and the CIC-X105 CRC step are also
reproduced, closing their only disconnect.

---

## 4. Census method (how the opcode counts were produced)

### 4.1 SM64

Opcode tables are transcribed from the decomp's **own generator**, `sm64/tools/seq_decoder.py`,
whose `--emit-asm-macros` output is the checked-in `sm64/include/seq_macros.inc` (the assembler's
authoritative list of every opcode the game's sequences contain) [V]. Runtime semantics cross-checked
against `sm64/src/audio/seqplayer.c` and the context model in `sm64/sound/README.md`. Four stream
contexts are walked: `seq`, `chan`, `layer_large` / `layer_small` (note-width state) plus
`envelope` (4-byte records) and seq 0's `soundref` pointer tables.

Rules implemented exactly as the decomp decoder does them [V]:

- work list is LIFO; `call`/`jump`/`beqz`/`bltz`/`bgez` push the target; a target position is decoded
  once (label/`output` guard) — so counts are **distinct instruction starts**, not visits;
- `loop`/`loopend`/`break` adjust a nesting counter; `jump`/`hang` terminate a sequential run;
- `largenoteson`/`largenotesoff` in a channel switch the layer command table for layers spawned after
  it; channel scripts spawned by `startchannel` always start in large-note mode (the decomp's
  `force_large_notes = True`, valid for SM64);
- `setlayer` spawns a layer in the current note mode; `setenvelope` spawns an envelope; `setdyntable`
  marks a table (the decomp does not statically decode dyntables and neither do we);
- seq 0 is **not** a normal sequence: it is the sound player. Its entry points are seeded from
  `seq_decoder.py` main()'s US tables — eight `soundref` blocks at 0x14C/0x8F6/0xBB4/0xF8E/0x1AF3/
  0x1E4E/0x2971/0x2B1D with 0x70/0x38/0x40/0x80/0x28/0x80/0x20/0x40 entries (624 SFX script pointers) and
  six hand-listed unused sections (0x216C/0x22F1/0x23CB layer, 0x2A6D chan, 0x339C/0x3478 envelope) [V].

### 4.2 OoT

Command table from `oot/tools/audio/extraction/disassemble_sequence.py` `CMD_SPEC` (id → mnemonic →
argument list → legal sections → branch/terminal flags) and `oot/include/audio/aseq.h` (operand
encodings, bit-packed low bits, section semantics) [V]. Contexts walked: `SEQ`, `CHAN`, `LAYER`, and
the non-code sections `TABLE`, `ARRAY`, `FILTER`, `ENVELOPE`; `UNKNOWN` references are labels only.

Rules [V]:

- work list is LIFO; `call`/`jump`/`beqz`/`bltz`/`bgez`/`rjump`/`rbeqz`/`rbltz` push targets; a target
  is decoded once, and this census additionally **de-duplicates by instruction start position** (the
  difference from the decomp decoder is discussed in §11; decomp counts re-visits of loop bodies twice);
  a branch into the middle of an already-decoded instruction is reported, not decoded;
- `ldchan`/`rldchan` spawn channels, `ldlayer`/`rldlayer` spawn layers, `env` spawns envelopes,
  `dyntbl`/`dyncall`/`ldseqtoptr` reference dyntables, `ldfilter`/`filter` reference filters,
  `ldshortvelarr`/`ldshortgatearr` reference arrays; `end`/`hang` are terminals, `jump`/`rjump` stop a
  sequential run;
- handwritten sequences (0/1/2/109) use the decomp's `seq_disas_tables` (extract_audio.py) for their
  dyntable boundaries, **plus** one measured extension: the large SFX dyntables are 128-entry blocks
  (the checked-in source writes `dyntbl playerbank_table + 2 * 1 * 128`), and `seq_disas_tables` lists only
  the first block of `playerbank_table`. We measure each table's true entry count from the data itself
  (a table ends at the first word that is 0 or outside the file — all entries are in-file pointers) and
  decode the referenced block with `min(128, remaining)` entries. This adds exactly 192 bytes (96
  entries) of real SFX channel scripts in seq 0. One block pointer has **no** remaining entries: it is
  a documented vanilla out-of-bounds bug (see §6); it is named, not decoded.

### 4.3 What is counted, and byte accounting

- `insns` = distinct decoded instructions; counts are keyed `(section, mnemonic)` and stored in
  `local:census_sm64.json` / `local:census_oot.json` (per sequence too);
- `envelope_lines` = envelope point records (4-byte data, not opcodes);
- `tables` = dyntable entries decoded (2-byte pointer data, not opcodes) — their **targets** are code and
  are decoded;
- `bytes_by_section` = every byte of every sequence classified once as SEQ/CHAN/LAYER code (the
  instruction whose start owns it), or TABLE/ENVELOPE/FILTER/ARRAY data, or uncovered; uncovered bytes
  are split into all-zero `gap_padding` and non-zero `gap_data` (statically unreachable data/dead code).
  Sum check: code + data + uncovered = total bytes for both corpora [M].

### 4.4 Decoder verification (the reason to trust the counts)

- **OoT, all 109 sequences:** this census's instruction set is compared against the decomp's own
  `SequenceDisassembler` (same `CMD_SPEC`, same `seq_disas_tables`) — **0 missing instruction starts**:
  every instruction the decomp decoder reaches is reached here, with the same section and same length
  [M]. (This decomp commit's `SequenceTableSpec` lacks the `.offset` attribute its own `analyze_table()`
  reads — `disassemble_sequence.py:865-880`, a latent bug that breaks disassembly of the four handwritten
  sequences; we worked around it with an equivalent spec object and did not modify the clone [V].) The
  decomp decoder stops at the named seq-0 vanilla `@bug`; our walk continues past it by naming the bug.
- **OoT, 109 vs independent extraction:** extraction md5s identical (§3) [M].
- **SM64, 34 music sequences:** running `sm64/tools/seq_decoder.py` on each extracted file gives
  *exactly* the same instruction count and the same uncovered-byte count as this census for **34/34**
  files (`local:sm64_decoder_xcheck.json`, all `match: true`; stderr empty for every file) [M].
  Example seq 01: 242 instructions both, `D3 60 …` prologue identical.
- **SM64, seq 0:** with the US sound-player entry lists (the decoder's own `main()` path when the file
  is addressed as `…/us/00_sound_player.m64`) `seq_decoder.py` emits 5,782 mnemonic lines. That is
  exactly our 5,634 instructions + 114 envelope points + the 34 unreachable-`end` markers that decoder
  synthesises post-hoc; its 8 uncovered bytes vs our 46 are the same bytes before its
  label/padding post-processing [M]. So seq 0 is fully walked, with unknown opcodes 0.

---

## 5. SM64 opcode census (35 sequences, unknown opcodes **0**)

Corpus: **35 sequences** (seq 0 sound player + 34 music), **113,585 bytes**,
**37,715 decoded instructions**, **unknown opcodes 0, errors
0**. Entry points: 35 sequence starts + 967 channel scripts + 1,825 layer scripts + 28 envelope scripts + 8 seq-0 soundref block starts. Byte accounting: 112,606 code B + 456 envelope B + 523 unreached B
(dyntable contents, envelope padding and 16-byte alignment padding — the decomp's own decoder leaves
exactly the same bytes uncovered; see §4.4) [M].

Per-context instruction totals (distinct instruction starts; `/` in opcode counts below is the
per-context total):

| context | instructions | distinct commands | note |
|---|---|---|---|
| SEQ | 826 | 13 | sequence script (35 scripts) |
| CHAN | 10457 | 40 | channel scripts |
| LAYER | 25808 | 16 | layer scripts (large-note table) |
| soundref | 624 | 1 | seq 0 SFX-script pointer tables |
| **total** | **37,715** | **70 (section,command) pairs** | |

Seq 0 (the sound player) is 13,456 B / 5,634 instructions / 114 envelope points and is the only sequence with a `soundref` context. It is also the SFX inventory's script
half: its eight pointer blocks hold 624 sound-script entries (112 + 56 + 64 + 128 + 40 + 128 + 32 + 64),
each pointing at a channel script; seq 0 declares 11 ctl banks in `gBankSetsData`, by far the most
of any sequence (next is sequence 0x0A with 2: bank ids 0x10 and 0x21). Music sequences (0x01..0x22) are 100,129 B / 32,081 instructions.

### 5.1 SM64 per-sequence census

| seq | file | bytes | insns | env lines | code B | unreached B | errors |
|---|---|---|---|---|---|---|---|
| 0x00 | 00_sound_player | 13456 | 5634 | 114 | 12954 | 46 | 0 |
| 0x01 | 01_cutscene_collect_star | 619 | 242 | 0 | 619 | 0 | 0 |
| 0x02 | 02_menu_title_screen | 8254 | 2832 | 0 | 8168 | 86 | 0 |
| 0x03 | 03_level_grass | 5122 | 1530 | 0 | 5118 | 4 | 0 |
| 0x04 | 04_level_inside_castle | 2494 | 766 | 0 | 2462 | 32 | 0 |
| 0x05 | 05_level_water | 4780 | 1332 | 0 | 4709 | 71 | 0 |
| 0x06 | 06_level_hot | 2451 | 841 | 0 | 2447 | 4 | 0 |
| 0x07 | 07_level_boss_koopa | 3418 | 1004 | 0 | 3414 | 4 | 0 |
| 0x08 | 08_level_snow | 8143 | 2528 | 0 | 8139 | 4 | 0 |
| 0x09 | 09_level_slide | 7432 | 2451 | 0 | 7428 | 4 | 0 |
| 0x0A | 0A_level_spooky | 5674 | 1561 | 0 | 5670 | 4 | 0 |
| 0x0B | 0B_event_piranha_plant | 1395 | 368 | 0 | 1348 | 47 | 0 |
| 0x0C | 0C_level_underground | 4887 | 1641 | 0 | 4798 | 89 | 0 |
| 0x0D | 0D_menu_star_select | 134 | 52 | 0 | 134 | 0 | 0 |
| 0x0E | 0E_event_powerup | 3129 | 977 | 0 | 3125 | 4 | 0 |
| 0x0F | 0F_event_metal_cap | 2770 | 1080 | 0 | 2723 | 47 | 0 |
| 0x10 | 10_event_koopa_message | 552 | 253 | 0 | 552 | 0 | 0 |
| 0x11 | 11_level_koopa_road | 4741 | 1486 | 0 | 4737 | 4 | 0 |
| 0x12 | 12_event_high_score | 271 | 105 | 0 | 271 | 0 | 0 |
| 0x13 | 13_event_merry_go_round | 1657 | 453 | 0 | 1628 | 29 | 0 |
| 0x14 | 14_event_race | 197 | 72 | 0 | 197 | 0 | 0 |
| 0x15 | 15_cutscene_star_spawn | 644 | 305 | 0 | 644 | 0 | 0 |
| 0x16 | 16_event_boss | 3435 | 1090 | 0 | 3431 | 4 | 0 |
| 0x17 | 17_cutscene_collect_key | 671 | 278 | 0 | 671 | 0 | 0 |
| 0x18 | 18_event_endless_stairs | 1777 | 711 | 0 | 1745 | 32 | 0 |
| 0x19 | 19_level_boss_koopa_final | 3515 | 1084 | 0 | 3511 | 4 | 0 |
| 0x1A | 1A_cutscene_credits | 14313 | 4345 | 0 | 14313 | 0 | 0 |
| 0x1B | 1B_event_solve_puzzle | 216 | 86 | 0 | 216 | 0 | 0 |
| 0x1C | 1C_event_toad_message | 208 | 82 | 0 | 208 | 0 | 0 |
| 0x1D | 1D_event_peach_message | 432 | 173 | 0 | 432 | 0 | 0 |
| 0x1E | 1E_cutscene_intro | 1764 | 578 | 0 | 1764 | 0 | 0 |
| 0x1F | 1F_cutscene_victory | 2058 | 827 | 0 | 2058 | 0 | 0 |
| 0x20 | 20_cutscene_ending | 1882 | 573 | 0 | 1882 | 0 | 0 |
| 0x21 | 21_menu_file_select | 781 | 239 | 0 | 777 | 4 | 0 |
| 0x22 | 22_cutscene_lakitu | 313 | 136 | 0 | 313 | 0 | 0 |

No sequence has an unknown opcode or any decoder error. `unreached B` is 0 for 15 sequences and
between 4 and 89 B for the other 20; those bytes are exactly the bytes the decomp's own
`seq_decoder.py` also leaves as `.byte` data (dyntable contents for `setdyntable` targets, envelope
padding, 16-byte alignment padding). No undecoded instruction byte exists in the corpus [M].

### 5.2 SM64 opcode counts (all contexts, corpus totals)

| context | opcode | mnemonic | count |
|---|---|---|---|
| chan | 0xFA | `beqz` | 7 |
| chan | 0xF5 | `bgez` | 1 |
| chan | 0xF9 | `bltz` | 6 |
| chan | 0xF6 | `break` | 2 |
| chan | 0xFC | `call` | 168 |
| chan | 0xFD | `delay` | 2703 |
| chan | 0xFE | `delay1` | 8 |
| chan | 0xE4 | `dyncall` | 3 |
| chan | 0xFF | `end` | 948 |
| chan | 0xA0 | `freelayer` | 18 |
| chan | 0x80 | `ioreadval` | 15 |
| chan | 0x70 | `iowriteval` | 17 |
| chan | 0xFB | `jump` | 25 |
| chan | 0xC4 | `largenoteson` | 230 |
| chan | 0xF8 | `loop` | 1 |
| chan | 0xF7 | `loopend` | 1 |
| chan | 0xD3 | `pitchbend` | 834 |
| chan | 0xCB | `readseq` | 2 |
| chan | 0xF2 | `reservenotes` | 4 |
| chan | 0xC6 | `setbank` | 514 |
| chan | 0xD9 | `setdecayrelease` | 26 |
| chan | 0xC2 | `setdyntable` | 8 |
| chan | 0xDA | `setenvelope` | 122 |
| chan | 0xC1 | `setinstr` | 753 |
| chan | 0x90 | `setlayer` | 1445 |
| chan | 0xCA | `setmutebhv` | 12 |
| chan | 0x60 | `setnotepriority` | 273 |
| chan | 0xDD | `setpan` | 463 |
| chan | 0xDC | `setpanmix` | 37 |
| chan | 0xD4 | `setreverb` | 187 |
| chan | 0xCC | `setval` | 163 |
| chan | 0xD8 | `setvibratoextent` | 102 |
| chan | 0xD7 | `setvibratorate` | 10 |
| chan | 0xDF | `setvol` | 1320 |
| chan | 0xE0 | `setvolscale` | 3 |
| chan | 0xD0 | `stereoheadseteffects` | 10 |
| chan | 0xC8 | `subtract` | 4 |
| chan | 0x00 | `testlayerfinished` | 2 |
| chan | 0xF1 | `unreservenotes` | 4 |
| chan | 0xC7 | `writeseq` | 6 |
| layer | 0xFC | `call` | 2229 |
| layer | 0xC0 | `delay` | 1056 |
| layer | 0xC8 | `disableportamento` | 3 |
| layer | 0xFF | `end` | 1676 |
| layer | 0xFB | `jump` | 89 |
| layer | 0xF8 | `loop` | 7 |
| layer | 0xF7 | `loopend` | 7 |
| layer | 0x00 | `note0` | 11797 |
| layer | 0x40 | `note1` | 1944 |
| layer | 0x80 | `note2` | 6287 |
| layer | 0xC7 | `portamento` | 230 |
| layer | 0xC6 | `setinstr` | 27 |
| layer | 0xCA | `setpan` | 56 |
| layer | 0xC5 | `somethingoff` | 1 |
| layer | 0xC4 | `somethingon` | 66 |
| layer | 0xC2 | `transpose` | 333 |
| seq | 0xF5 | `bgez` | 1 |
| seq | 0xF9 | `bltz` | 1 |
| seq | 0xFD | `delay` | 98 |
| seq | 0xD6 | `disablechannels` | 15 |
| seq | 0xFF | `end` | 15 |
| seq | 0x80 | `getvariation` | 2 |
| seq | 0xD7 | `initchannels` | 36 |
| seq | 0xFB | `jump` | 21 |
| seq | 0xD3 | `setmutebhv` | 35 |
| seq | 0xD5 | `setmutescale` | 3 |
| seq | 0xDD | `settempo` | 63 |
| seq | 0xDB | `setvol` | 36 |
| seq | 0x90 | `startchannel` | 500 |
| soundref | u16 table entry | `sound_ref` | 624 |

---

## 6. OoT opcode census (109 sequences, unknown opcodes **0**)

Corpus: **109 real sequence binaries** (105 music + 4 handwritten SFX programs),
**325,264 bytes** (= exactly the `Audioseq` segment: no sequence data exists outside the
table), **134,263 distinct instructions**, **unknown opcodes
0**, **115 distinct (section, command) pairs** [M].
Decoder structure: 7,422 distinct section/entry
targets (branch, call, table and spawn destinations; per-sequence counts and target sets in
`local:census_oot.json`), 5,949 `end`/`hang` terminals and
584 unconditional `jump`/`rjump` decoder stops;
no run ever read past EOF (0 truncated instructions).

| section | instructions | bytes |
|---|---|---|
| SEQ | 3,596 | 8,554 |
| CHAN | 80,057 | 139,657 |
| LAYER | 50,610 | 160,941 |
| **code total** | **134,263** | **309,152** |
| TABLE (data) | — | 2,838 |
| ENVELOPE (data) | — | 1,436 |
| FILTER (data) | — | 336 |
| ARRAY (data) | — | 32 |
| uncovered zero padding | — | 9,975 |
| uncovered non-zero data/dead bytes | — | 1,493 |
| **total** | | **325,264** |

Cross-checks and named anomalies:

- **unknown opcodes: 0.** Every byte reached as an instruction decodes against the OoT command table.
- **one named anomaly (seq 0, a vanilla bug):** at sequence offset 0x5FCD, `dyntbl (0xC2)` points to
  0x60F2, which is 128 entries (0x100 bytes) past `voicebank_table` (0x5FF2) and one word past the end
  of the file's known table set; the checked-in source itself annotates this line
  `//! @bug this label points out of bounds of the table` (`oot/assets/audio/sequences/seq_0.prg.seq:13995`)
  [V]. The file bytes at 0x60F2 are real channel code (`C7 00 61 32 …` = `stseq 0, 0x6132`), i.e. the
  game would index code bytes as a dyntable if that branch executed. Named here, not decoded.
- **one measured table extension (not an error):** seq 0's `playerbank_table` block-1 pointer
  (`dyntbl playerbank_table + 2*1*128` at 0x00BA) lies outside `seq_disas_tables`'s 128-entry block-0
  spec; it is a valid in-file table block (96 remaining entries) and is decoded (§4.2). This is the
  entire +192 B difference between this document's TABLE total (2,838 B) and the
  2,646 B figure produced by a decoder that does not extend the block.
- **unreachable non-zero bytes, 1,493 B:** not undecoded instruction bytes. Breakdown: seq 0 653 B
  (unused SFX table slots, envelope padding, junk behind unread entries), seq 1 175 B, seq 109 456 B,
  and 209 B across the 105 music sequences — the latter are 1–4-byte **dead code** blocks after
  unconditional jumps (e.g. seq 26 at 0x38: `D6 1E 88 FF` = unreachable `freechan 0x1E88; end`;
  seq 24 at 0x1D: `D6 00 0F FF`). They are valid opcodes but statically unreachable, so they are
  reported as data, not silently counted. The remaining uncovered bytes are all zero padding
  (9,975 B, of which seq 2 `NA_BGM_FIELD_LOGIC` alone has 9,174 B — that file is
  mostly a zero-filled buffer around a 145-instruction program).
- **statements that could not be resolved statically** (counted, not followed): `dyncall` 10,
  `ldseq` 31, `runseq` 0, `ldres` 0 across the corpus; per-sequence counts in the JSON.
- **unnecessary long `var` encodings: 10** — 9 in seq 0 and 1 in seq 1 [M], which is the exact number
  cited by docs/166 §4.2 from a different decoder, an independent agreement on a rare encoding quirk.
- **decoder stops:** terminals are `end`/`hang`, plus `jump`/`rjump` unconditional branches; every
  sequential run ends at one of those or at the end of a script. No run ever read past EOF
  (0 truncated instructions).

### 6.1 OoT per-sequence census

| idx | enum name | kind | bytes | insns | env pts | tables | unreached B |
|---|---|---|---|---|---|---|---|
| 0 | NA_BGM_GENERAL_SFX | sfx_program | 27280 | 9492 | 276 | 1259 | 689 |
| 1 | NA_BGM_NATURE_AMBIENCE | sfx_program | 4160 | 1375 | 12 | 140 | 182 |
| 2 | NA_BGM_FIELD_LOGIC | sfx_program | 9472 | 145 | 0 | 4 | 9174 |
| 3 | NA_BGM_FIELD_INIT | music | 2736 | 1134 | 0 | 0 | 9 |
| 4 | NA_BGM_FIELD_DEFAULT_1 | music | 2192 | 884 | 0 | 0 | 12 |
| 5 | NA_BGM_FIELD_DEFAULT_2 | music | 2432 | 896 | 0 | 0 | 0 |
| 6 | NA_BGM_FIELD_DEFAULT_3 | music | 2944 | 1153 | 0 | 0 | 7 |
| 7 | NA_BGM_FIELD_DEFAULT_4 | music | 1952 | 809 | 0 | 0 | 5 |
| 8 | NA_BGM_FIELD_DEFAULT_5 | music | 1472 | 581 | 0 | 0 | 8 |
| 9 | NA_BGM_FIELD_DEFAULT_6 | music | 1840 | 622 | 0 | 0 | 4 |
| 10 | NA_BGM_FIELD_DEFAULT_7 | music | 1696 | 638 | 0 | 0 | 5 |
| 11 | NA_BGM_FIELD_DEFAULT_8 | music | 1856 | 622 | 0 | 0 | 6 |
| 12 | NA_BGM_FIELD_DEFAULT_9 | music | 2304 | 831 | 0 | 0 | 6 |
| 13 | NA_BGM_FIELD_DEFAULT_A | music | 1776 | 583 | 0 | 0 | 13 |
| 14 | NA_BGM_FIELD_DEFAULT_B | music | 2080 | 904 | 0 | 0 | 13 |
| 15 | NA_BGM_FIELD_ENEMY_INIT | music | 1712 | 569 | 0 | 0 | 5 |
| 16 | NA_BGM_FIELD_ENEMY_1 | music | 1984 | 632 | 0 | 0 | 3 |
| 17 | NA_BGM_FIELD_ENEMY_2 | music | 2048 | 672 | 0 | 0 | 13 |
| 18 | NA_BGM_FIELD_ENEMY_3 | music | 2544 | 831 | 0 | 0 | 2 |
| 19 | NA_BGM_FIELD_ENEMY_4 | music | 2400 | 781 | 0 | 0 | 0 |
| 20 | NA_BGM_FIELD_STILL_1 | music | 1520 | 759 | 0 | 0 | 2 |
| 21 | NA_BGM_FIELD_STILL_2 | music | 1616 | 830 | 0 | 0 | 12 |
| 22 | NA_BGM_FIELD_STILL_3 | music | 1408 | 666 | 0 | 0 | 4 |
| 23 | NA_BGM_FIELD_STILL_4 | music | 1648 | 868 | 0 | 0 | 6 |
| 24 | NA_BGM_DUNGEON | music | 368 | 132 | 0 | 0 | 17 |
| 25 | NA_BGM_KAKARIKO_ADULT | music | 6832 | 3602 | 0 | 0 | 19 |
| 26 | NA_BGM_ENEMY | music | 4336 | 1729 | 0 | 0 | 4 |
| 27 | NA_BGM_BOSS | music | 3888 | 1366 | 0 | 0 | 8 |
| 28 | NA_BGM_INSIDE_DEKU_TREE | music | 784 | 305 | 0 | 0 | 18 |
| 29 | NA_BGM_MARKET | music | 1808 | 582 | 0 | 0 | 7 |
| 30 | NA_BGM_TITLE | music | 4352 | 2364 | 0 | 0 | 10 |
| 31 | NA_BGM_LINK_HOUSE | music | 1392 | 556 | 0 | 0 | 4 |
| 32 | NA_BGM_GAME_OVER | music | 432 | 214 | 0 | 0 | 6 |
| 33 | NA_BGM_BOSS_CLEAR | music | 1584 | 806 | 0 | 0 | 1 |
| 34 | NA_BGM_ITEM_GET | music | 336 | 150 | 0 | 0 | 1 |
| 35 | NA_BGM_OPENING_GANON | music | 1376 | 668 | 0 | 0 | 8 |
| 36 | NA_BGM_HEART_GET | music | 560 | 247 | 0 | 0 | 8 |
| 37 | NA_BGM_OCA_LIGHT | music | 1216 | 644 | 0 | 0 | 6 |
| 38 | NA_BGM_JABU_JABU | music | 2464 | 1371 | 0 | 0 | 16 |
| 39 | NA_BGM_KAKARIKO_KID | music | 10448 | 4882 | 0 | 0 | 7 |
| 40 | NA_BGM_GREAT_FAIRY | music | 1232 | 441 | 0 | 0 | 15 |
| 41 | NA_BGM_ZELDA_THEME | music | 2560 | 1225 | 0 | 0 | 9 |
| 42 | NA_BGM_FIRE_TEMPLE | music | 3696 | 1949 | 0 | 0 | 19 |
| 43 | NA_BGM_OPEN_TRE_BOX | music | 1104 | 406 | 0 | 0 | 9 |
| 44 | NA_BGM_FOREST_TEMPLE | music | 5920 | 3337 | 0 | 0 | 18 |
| 45 | NA_BGM_COURTYARD | music | 1440 | 532 | 0 | 0 | 15 |
| 46 | NA_BGM_GANON_TOWER | music | 4832 | 1810 | 0 | 0 | 7 |
| 47 | NA_BGM_LONLON | music | 9632 | 4943 | 5 | 0 | 7 |
| 48 | NA_BGM_GORON_CITY | music | 2592 | 871 | 0 | 0 | 11 |
| 49 | NA_BGM_FIELD_MORNING | music | 4512 | 2191 | 0 | 0 | 12 |
| 50 | NA_BGM_SPIRITUAL_STONE | music | 1344 | 632 | 0 | 0 | 4 |
| 51 | NA_BGM_OCA_BOLERO | music | 1168 | 458 | 0 | 0 | 10 |
| 52 | NA_BGM_OCA_MINUET | music | 1296 | 646 | 0 | 0 | 7 |
| 53 | NA_BGM_OCA_SERENADE | music | 1936 | 1110 | 0 | 0 | 0 |
| 54 | NA_BGM_OCA_REQUIEM | music | 1424 | 775 | 0 | 0 | 12 |
| 55 | NA_BGM_OCA_NOCTURNE | music | 1456 | 774 | 0 | 0 | 9 |
| 56 | NA_BGM_MINI_BOSS | music | 4880 | 2200 | 0 | 0 | 8 |
| 57 | NA_BGM_SMALL_ITEM_GET | music | 448 | 202 | 0 | 0 | 13 |
| 58 | NA_BGM_TEMPLE_OF_TIME | music | 2432 | 1304 | 0 | 0 | 15 |
| 59 | NA_BGM_EVENT_CLEAR | music | 912 | 433 | 0 | 0 | 2 |
| 60 | NA_BGM_KOKIRI | music | 3984 | 1786 | 0 | 0 | 19 |
| 61 | NA_BGM_OCA_FAIRY_GET | music | 992 | 553 | 0 | 0 | 2 |
| 62 | NA_BGM_SARIA_THEME | music | 2400 | 888 | 0 | 0 | 9 |
| 63 | NA_BGM_SPIRIT_TEMPLE | music | 6656 | 3143 | 0 | 0 | 13 |
| 64 | NA_BGM_HORSE | music | 6784 | 2857 | 0 | 0 | 4 |
| 65 | NA_BGM_HORSE_GOAL | music | 1632 | 716 | 0 | 0 | 13 |
| 66 | NA_BGM_INGO | music | 6864 | 2758 | 0 | 0 | 13 |
| 67 | NA_BGM_MEDALLION_GET | music | 1456 | 712 | 0 | 0 | 0 |
| 68 | NA_BGM_OCA_SARIA | music | 176 | 78 | 0 | 0 | 5 |
| 69 | NA_BGM_OCA_EPONA | music | 320 | 180 | 0 | 0 | 2 |
| 70 | NA_BGM_OCA_ZELDA | music | 368 | 200 | 0 | 0 | 8 |
| 71 | NA_BGM_OCA_SUNS | music | 128 | 45 | 0 | 0 | 5 |
| 72 | NA_BGM_OCA_TIME | music | 304 | 156 | 0 | 0 | 13 |
| 73 | NA_BGM_OCA_STORM | music | 208 | 102 | 0 | 0 | 13 |
| 74 | NA_BGM_NAVI_OPENING | music | 1152 | 508 | 0 | 0 | 17 |
| 75 | NA_BGM_DEKU_TREE_CS | music | 1040 | 543 | 0 | 0 | 14 |
| 76 | NA_BGM_WINDMILL | music | 4128 | 1947 | 0 | 0 | 13 |
| 77 | NA_BGM_HYRULE_CS | music | 2928 | 1388 | 0 | 0 | 12 |
| 78 | NA_BGM_MINI_GAME | music | 3600 | 1459 | 0 | 0 | 9 |
| 79 | NA_BGM_SHEIK | music | 1184 | 430 | 0 | 0 | 18 |
| 80 | NA_BGM_ZORA_DOMAIN | music | 4512 | 1520 | 0 | 0 | 14 |
| 81 | NA_BGM_APPEAR | music | 528 | 243 | 0 | 0 | 2 |
| 82 | NA_BGM_ADULT_LINK | music | 2608 | 1247 | 0 | 0 | 4 |
| 83 | NA_BGM_MASTER_SWORD | music | 768 | 402 | 0 | 0 | 12 |
| 84 | NA_BGM_INTRO_GANON | music | 784 | 382 | 0 | 0 | 15 |
| 85 | NA_BGM_SHOP | music | 3776 | 1325 | 0 | 0 | 5 |
| 86 | NA_BGM_CHAMBER_OF_SAGES | music | 1136 | 453 | 0 | 0 | 5 |
| 88 | NA_BGM_ICE_CAVERN | music | 928 | 319 | 0 | 0 | 17 |
| 89 | NA_BGM_DOOR_OF_TIME | music | 544 | 215 | 0 | 0 | 1 |
| 90 | NA_BGM_OWL | music | 1824 | 645 | 0 | 0 | 11 |
| 91 | NA_BGM_SHADOW_TEMPLE | music | 4400 | 2231 | 0 | 0 | 17 |
| 92 | NA_BGM_WATER_TEMPLE | music | 6288 | 2852 | 0 | 0 | 14 |
| 93 | NA_BGM_BRIDGE_TO_GANONS | music | 1168 | 510 | 0 | 0 | 3 |
| 94 | NA_BGM_SEAL_OF_SAGES | music | 352 | 197 | 0 | 0 | 9 |
| 95 | NA_BGM_GERUDO_VALLEY | music | 7616 | 2655 | 0 | 0 | 13 |
| 96 | NA_BGM_POTION_SHOP | music | 864 | 278 | 0 | 0 | 6 |
| 97 | NA_BGM_KOTAKE_KOUME | music | 2752 | 1077 | 0 | 0 | 4 |
| 98 | NA_BGM_ESCAPE | music | 3280 | 1367 | 0 | 0 | 14 |
| 99 | NA_BGM_UNDERGROUND | music | 1408 | 400 | 0 | 0 | 7 |
| 100 | NA_BGM_GANONDORF_BOSS | music | 5936 | 1994 | 0 | 0 | 11 |
| 101 | NA_BGM_GANON_BOSS | music | 4528 | 1683 | 0 | 0 | 12 |
| 102 | NA_BGM_OCARINA_OF_TIME | music | 1600 | 835 | 0 | 0 | 14 |
| 103 | NA_BGM_STAFF_1 | music | 9744 | 4659 | 0 | 0 | 5 |
| 104 | NA_BGM_STAFF_2 | music | 13472 | 5707 | 0 | 0 | 14 |
| 105 | NA_BGM_STAFF_3 | music | 6320 | 3237 | 0 | 0 | 4 |
| 106 | NA_BGM_STAFF_4 | music | 2208 | 1122 | 0 | 0 | 10 |
| 107 | NA_BGM_FIRE_BOSS | music | 4976 | 1711 | 0 | 0 | 7 |
| 108 | NA_BGM_TIMED_MINI_GAME | music | 2208 | 777 | 0 | 0 | 18 |
| 109 | NA_BGM_CUTSCENE_EFFECTS | sfx_program | 2368 | 637 | 70 | 16 | 476 |

### 6.2 OoT opcode counts (all sections, corpus totals)

| section | opcode | mnemonic | count |
|---|---|---|---|
| CHAN | 0xF1 | `allocnotelist` | 3 |
| CHAN | 0xC9 | `and` | 25 |
| CHAN | 0xD3 | `bend` | 2866 |
| CHAN | 0xEE | `bendfine` | 1 |
| CHAN | 0xFA | `beqz` | 4 |
| CHAN | 0xF5 | `bgez` | 6 |
| CHAN | 0xF6 | `break` | 2 |
| CHAN | 0xFC | `call` | 1294 |
| CHAN | 0x00 | `cdelay` | 28712 |
| CHAN | 0xBB | `combfilter` | 2385 |
| CHAN | 0xFD | `delay` | 4283 |
| CHAN | 0xFE | `delay1` | 27 |
| CHAN | 0x90 | `dellayer` | 49 |
| CHAN | 0xE4 | `dyncall` | 8 |
| CHAN | 0xC2 | `dyntbl` | 14 |
| CHAN | 0xB6 | `dyntblv` | 2 |
| CHAN | 0xD0 | `effects` | 10 |
| CHAN | 0xFF | `end` | 2328 |
| CHAN | 0xDA | `env` | 112 |
| CHAN | 0xB3 | `filter` | 137 |
| CHAN | 0xC6 | `font` | 11 |
| CHAN | 0xB1 | `freefilter` | 2 |
| CHAN | 0xF0 | `freenotelist` | 2 |
| CHAN | 0xED | `gain` | 106 |
| CHAN | 0xC1 | `instr` | 1052 |
| CHAN | 0xFB | `jump` | 71 |
| CHAN | 0x20 | `ldchan` | 5 |
| CHAN | 0xB0 | `ldfilter` | 27 |
| CHAN | 0xCC | `ldi` | 137 |
| CHAN | 0x60 | `ldio` | 97 |
| CHAN | 0x88 | `ldlayer` | 3104 |
| CHAN | 0xCE | `ldptr` | 65 |
| CHAN | 0xCB | `ldseq` | 29 |
| CHAN | 0xB2 | `ldseqtoptr` | 7 |
| CHAN | 0xF8 | `loop` | 2 |
| CHAN | 0xF7 | `loopend` | 1 |
| CHAN | 0xCA | `mutebhv` | 9 |
| CHAN | 0xC4 | `noshort` | 915 |
| CHAN | 0xD1 | `notealloc` | 4 |
| CHAN | 0xE9 | `notepri` | 725 |
| CHAN | 0xDD | `pan` | 1279 |
| CHAN | 0xDC | `panweight` | 92 |
| CHAN | 0xB4 | `ptrtodyntbl` | 1 |
| CHAN | 0xB8 | `rand` | 36 |
| CHAN | 0xBD | `randptr` | 1 |
| CHAN | 0xF3 | `rbeqz` | 47 |
| CHAN | 0xF2 | `rbltz` | 19 |
| CHAN | 0xD9 | `releaserate` | 39 |
| CHAN | 0xD4 | `reverb` | 715 |
| CHAN | 0xE5 | `reverbidx` | 18 |
| CHAN | 0xF4 | `rjump` | 95 |
| CHAN | 0x78 | `rldlayer` | 328 |
| CHAN | 0x70 | `stio` | 80 |
| CHAN | 0xCF | `stptrtoseq` | 54 |
| CHAN | 0xC7 | `stseq` | 118 |
| CHAN | 0xC8 | `sub` | 44 |
| CHAN | 0x50 | `subio` | 6 |
| CHAN | 0x80 | `testlayer` | 10 |
| CHAN | 0xDB | `transpose` | 6 |
| CHAN | 0xE3 | `vibdelay` | 1 |
| CHAN | 0xD8 | `vibdepth` | 2727 |
| CHAN | 0xE2 | `vibdepthgrad` | 16 |
| CHAN | 0xD7 | `vibfreq` | 130 |
| CHAN | 0xE1 | `vibfreqgrad` | 10 |
| CHAN | 0xDF | `vol` | 25539 |
| CHAN | 0xE0 | `volexp` | 7 |
| LAYER | 0xFC | `call` | 3793 |
| LAYER | 0xFF | `end` | 3559 |
| LAYER | 0xCB | `env` | 318 |
| LAYER | 0xC6 | `instr` | 765 |
| LAYER | 0xFB | `jump` | 36 |
| LAYER | 0xC0 | `ldelay` | 1956 |
| LAYER | 0xC4 | `legato` | 220 |
| LAYER | 0xF8 | `loop` | 12 |
| LAYER | 0xF7 | `loopend` | 10 |
| LAYER | 0xC5 | `nolegato` | 16 |
| LAYER | 0xC8 | `noportamento` | 4 |
| LAYER | 0x40 | `notedv` | 5506 |
| LAYER | 0x00 | `notedvg` | 15110 |
| LAYER | 0xCA | `notepan` | 194 |
| LAYER | 0x80 | `notevg` | 17360 |
| LAYER | 0xC7 | `portamento` | 627 |
| LAYER | 0xCF | `releaserate` | 72 |
| LAYER | 0xF4 | `rjump` | 316 |
| LAYER | 0xCD | `stereo` | 28 |
| LAYER | 0xC2 | `transpose` | 708 |
| SEQ | 0xC9 | `and` | 15 |
| SEQ | 0xFA | `beqz` | 10 |
| SEQ | 0xF5 | `bgez` | 1 |
| SEQ | 0xFC | `call` | 7 |
| SEQ | 0xFD | `delay` | 795 |
| SEQ | 0xFE | `delay1` | 3 |
| SEQ | 0xCD | `dyncall` | 2 |
| SEQ | 0xFF | `end` | 62 |
| SEQ | 0xD6 | `freechan` | 57 |
| SEQ | 0xD7 | `initchan` | 110 |
| SEQ | 0xFB | `jump` | 53 |
| SEQ | 0x90 | `ldchan` | 910 |
| SEQ | 0xCC | `ldi` | 49 |
| SEQ | 0x80 | `ldio` | 66 |
| SEQ | 0xB0 | `ldseq` | 2 |
| SEQ | 0xD3 | `mutebhv` | 109 |
| SEQ | 0xD5 | `mutescale` | 109 |
| SEQ | 0xCE | `rand` | 9 |
| SEQ | 0xF3 | `rbeqz` | 73 |
| SEQ | 0xF2 | `rbltz` | 10 |
| SEQ | 0xF4 | `rjump` | 13 |
| SEQ | 0xA0 | `rldchan` | 165 |
| SEQ | 0x70 | `stio` | 55 |
| SEQ | 0xC7 | `stseq` | 4 |
| SEQ | 0xC8 | `sub` | 31 |
| SEQ | 0x50 | `subio` | 7 |
| SEQ | 0xDD | `tempo` | 730 |
| SEQ | 0x00 | `testchan` | 7 |
| SEQ | 0xDB | `vol` | 132 |

---

## 7. SM64 bank / instrument / sample census

Parsed directly from the ROM's `gSoundDataADSR` (ctl, version word 1, 38 bank entries) and
`gSoundDataRaw` (tbl, version word 2, 14 distinct sample banks + 38 bank references), layouts from
`sm64/tools/disassemble_sound.py:142-427` and `sm64/src/audio/load.c:102-106,614-668` [V].

- **38 ctl banks** (0x00..0x25; BCD dates 1996-02-14 (banks 00-0A) and 1996-03-19 (0B-25)), **14 sample banks** (tbl entries;
  many ctl banks reference the same sample bank).
- **425 instrument slots, 333 real instruments** (a slot is
  null when a bank has a gap in its program table); **{smb['table_drum_slots']} drum slots, 832 real drum entries** (drum slots are 64 per bank where percussion is defined).
- **462 sample records** across the 38 banks (a record is a ctl-side
  `{addr,loop,book,size}` entry) pointing at **{sm['banks']['distinct_sample_data']} distinct sample data
  blocks** in the 14 sample banks, totalling 4,685,554 B.
- **VADPCM:** all samples are 4-bit ADPCM, 9-byte frames / 16 samples → **520,595
  frames = 8,329,520 PCM16 samples**; **421 distinct codebook data blobs referenced**
  (order 2, 2 predictors = 64 s16 coefficients each; 210 distinct loop structures). The 462 sample
  records reference 421 distinct book *blobs/locations*; by **byte-identical content** they collapse to
  **217 distinct books** — both figures are correct under their own definition (docs/165 §13.5 has the
  content-dedupe measurement; this document's 421 is the per-record distinct-blob count).
- **sample rates** are `32000 × tuning` (decomp `disassemble_sound.py:472-492`) and are stored as a float
  multiplier per sound. The distinct-sample distribution peaks at 16,000 Hz (102 samples), 32,000 Hz
  (43), 53,817 Hz (36), 101,594 Hz (17), 22,050 Hz (16), 40,317 Hz (13); full histogram below.

```
sample rate = 32000 * tuning   (Hz, rounded), distinct sample records
      2188: 3
      5657: 1
      6556: 6
      6945: 6
      8000: 27
      8009: 2
      8476: 2
      8980: 6
      8990: 7
      9514: 2
     11025: 3
     11326: 2
     12000: 9
     12699: 1
     16000: 102
     16951: 4
     17959: 1
     20159: 2
     22050: 16
     22627: 9
     23973: 2
     24000: 3
     25398: 4
     26909: 6
     27777: 1
     30204: 1
     30238: 1
     32000: 43
     33903: 2
     35919: 3
     35959: 4
     38055: 1
     38098: 2
     40317: 13
     50797: 3
     53817: 36
     57018: 1
     71838: 12
     76109: 3
     76195: 2
     95892: 8
     96000: 1
    101594: 17
    107635: 1
    132151: 2
     mixed: 79
```

### 7.1 SM64 ctl banks

| bank | date | samplebank | instr slots/real | drum slots/real | samples | VADPCM frames |
|---|---|---|---|---|---|---|
| 00 | 19960214 | 0 | 6/6 | 0/0 | 6 | 3228 |
| 01 | 19960214 | 1 | 9/8 | 0/0 | 8 | 1637 |
| 02 | 19960214 | 2 | 3/3 | 0/0 | 3 | 2956 |
| 03 | 19960214 | 3 | 10/10 | 0/0 | 10 | 5076 |
| 04 | 19960214 | 4 | 16/14 | 0/0 | 14 | 14376 |
| 05 | 19960214 | 4 | 16/16 | 0/0 | 16 | 11190 |
| 06 | 19960214 | 5 | 16/14 | 0/0 | 14 | 8056 |
| 07 | 19960214 | 6 | 15/14 | 0/0 | 14 | 7693 |
| 08 | 19960214 | 7 | 27/27 | 0/0 | 27 | 31515 |
| 09 | 19960214 | 8 | 7/7 | 0/0 | 7 | 4867 |
| 0A | 19960214 | 9 | 24/23 | 0/0 | 23 | 42659 |
| 0B | 19960319 | 10 | 12/7 | 0/0 | 8 | 13649 |
| 0C | 19960319 | 10 | 16/13 | 64/64 | 21 | 19657 |
| 0D | 19960319 | 10 | 13/10 | 64/64 | 20 | 20414 |
| 0E | 19960319 | 10 | 7/7 | 0/0 | 7 | 13395 |
| 0F | 19960319 | 10 | 4/4 | 0/0 | 6 | 10080 |
| 10 | 19960319 | 10 | 10/6 | 64/64 | 11 | 9978 |
| 11 | 19960319 | 10 | 14/12 | 64/64 | 25 | 22399 |
| 12 | 19960319 | 10 | 12/9 | 0/0 | 13 | 19269 |
| 13 | 19960319 | 10 | 16/7 | 64/64 | 17 | 19556 |
| 14 | 19960319 | 11 | 5/5 | 0/0 | 1 | 1664 |
| 15 | 19960319 | 10 | 10/9 | 64/64 | 16 | 12928 |
| 16 | 19960319 | 12 | 2/2 | 0/0 | 1 | 720 |
| 17 | 19960319 | 10 | 13/8 | 64/64 | 23 | 27682 |
| 18 | 19960319 | 10 | 15/8 | 64/64 | 20 | 14162 |
| 19 | 19960319 | 10 | 13/11 | 64/64 | 23 | 29182 |
| 1A | 19960319 | 10 | 13/9 | 0/0 | 12 | 22069 |
| 1B | 19960319 | 10 | 12/8 | 64/64 | 17 | 19914 |
| 1C | 19960319 | 10 | 7/6 | 0/0 | 3 | 6061 |
| 1D | 19960319 | 13 | 6/6 | 0/0 | 3 | 7923 |
| 1E | 19960319 | 10 | 4/4 | 0/0 | 4 | 8636 |
| 1F | 19960319 | 10 | 13/4 | 0/0 | 4 | 6226 |
| 20 | 19960319 | 10 | 9/3 | 0/0 | 4 | 7355 |
| 21 | 19960319 | 10 | 4/3 | 0/0 | 2 | 5238 |
| 22 | 19960319 | 10 | 12/6 | 64/64 | 16 | 15297 |
| 23 | 19960319 | 10 | 8/6 | 0/0 | 5 | 11848 |
| 24 | 19960319 | 10 | 10/4 | 64/64 | 12 | 12738 |
| 25 | 19960319 | 10 | 16/14 | 64/64 | 26 | 29302 |

### 7.2 `gBankSetsData` (sequence → sample banks)

ROM 0x7CC620, 35 sequence entries, 46 bank assignments (151 B). Format (`sm64/tools/assemble_sound.py` bank_sets output): a 35-entry u16 offset table, then per
sequence `{u8 count; u8 bankId × count}`. Multi-bank sequences: only seq 0 (11 banks — the SFX player)
and seq 0x0A (2 banks: bank ids 0x10 and 0x21). Every other sequence uses exactly one ctl bank, as `sm64/sound/sequences.json`
documents. The parsed table matches `sequences.json` (35 entries + comment) [V].

---

## 8. OoT bank / sample / SFX census

Parsed from `Audiobank` and `Audiotable` with the decomp's own CC0 extraction classes
(`oot/tools/audio/extraction/{audio_tables,audiotable,audiobank_file,audiobank_structs}.py`), which
perform full coverage assertions on each soundfont and sample bank; the ROM passes all of them [V][M].

- **38 soundfonts**; **6 real sample banks**
  (+1 alias entry in `gSampleBankTable`: index 1 is a size-0 pointer to index 0),
- **528 instrument slots / 393 real instruments**,
  **1029 drum slots / 1007 real drum entries**,
  **177 font SFX entries**, 190 envelopes,
  712 sample headers.
- **451 samples** in the sample banks, 4,544,790 B compressed,
  **548,660 VADPCM frames = 8,778,560 PCM16 samples**; codecs: 365 VADPCM-9B + 86 VADPCM-5B.
- **113 distinct codebooks** and **398 distinct loops**;
  codebook orders: 124 order-2/2-predictor and 327 order-2/4-predictor sample references.
- **sample-rate distribution** (Hz, distinct samples):

| rate Hz | samples |
|---|---|
| 4000 | 21 |
| 8000 | 2 |
| 11025 | 1 |
| 16000 | 193 |
| 20000 | 86 |
| 22000 | 1 |
| 22050 | 58 |
| 23220 | 1 |
| 24000 | 14 |
| 27777 | 1 |
| 32000 | 71 |
| 44100 | 1 |
| 45530 | 1 |

Sample banks (audiotable):

| bank | samples | bytes | VADPCM frames | segment size |
|---|---|---|---|---|
| 0 | 432 | 4,169,326 | 506,943 | 4,172,256 |
| 2 | 1 | 23,752 | 2,639 | 23,760 |
| 3 | 5 | 118,920 | 13,213 | 118,960 |
| 4 | 0 | 0 | 0 | 42,448 |
| 5 | 6 | 64,138 | 7,126 | 64,176 |
| 6 | 7 | 168,654 | 18,739 | 168,688 |

Bank 4 is referenced by no soundfont (it exists in `Audiotable` but has no sample headers pointing
into it); its 42,448 bytes are therefore unaccounted sample data in the decomp extractor's sense. No
sequence executes the `samplebook` command (0 occurrences in the corpus), so nothing else selects it
at runtime [M][?].

### 8.1 OoT soundfonts

| font | instr slots/real | drum slots/real | SFX | envs | sample headers | codebooks |
|---|---|---|---|---|---|---|
| 0 | 92/91 | 4/4 | 136 | 8 | 247 | 11 |
| 1 | 51/51 | 1/0 | 41 | 1 | 103 | 2 |
| 2 | 21/20 | 0/0 | 0 | 1 | 20 | 19 |
| 3 | 16/15 | 64/64 | 0 | 8 | 26 | 26 |
| 4 | 2/2 | 0/0 | 0 | 2 | 1 | 1 |
| 5 | 13/5 | 64/64 | 0 | 5 | 10 | 9 |
| 6 | 15/5 | 0/0 | 0 | 4 | 7 | 7 |
| 7 | 10/4 | 64/64 | 0 | 2 | 5 | 5 |
| 8 | 10/7 | 64/64 | 0 | 7 | 9 | 8 |
| 9 | 13/12 | 64/64 | 0 | 8 | 16 | 16 |
| 10 | 10/6 | 64/64 | 0 | 4 | 8 | 8 |
| 11 | 4/4 | 0/0 | 0 | 4 | 5 | 5 |
| 12 | 3/3 | 0/0 | 0 | 3 | 5 | 5 |
| 13 | 16/10 | 0/0 | 0 | 7 | 9 | 9 |
| 14 | 5/5 | 0/0 | 0 | 3 | 6 | 6 |
| 15 | 16/12 | 0/0 | 0 | 7 | 16 | 16 |
| 16 | 10/6 | 64/64 | 0 | 6 | 7 | 7 |
| 17 | 15/7 | 0/0 | 0 | 4 | 7 | 7 |
| 18 | 13/8 | 64/43 | 0 | 7 | 14 | 14 |
| 19 | 4/4 | 0/0 | 0 | 3 | 5 | 5 |
| 20 | 10/5 | 64/64 | 0 | 4 | 9 | 9 |
| 21 | 10/3 | 64/64 | 0 | 4 | 9 | 9 |
| 22 | 11/6 | 64/64 | 0 | 6 | 11 | 11 |
| 23 | 4/4 | 0/0 | 0 | 3 | 2 | 2 |
| 24 | 9/8 | 0/0 | 0 | 8 | 13 | 13 |
| 25 | 8/6 | 0/0 | 0 | 6 | 8 | 8 |
| 26 | 15/2 | 0/0 | 0 | 1 | 3 | 3 |
| 27 | 12/8 | 0/0 | 0 | 6 | 6 | 6 |
| 28 | 5/4 | 0/0 | 0 | 4 | 8 | 8 |
| 29 | 12/6 | 64/64 | 0 | 5 | 11 | 11 |
| 30 | 5/4 | 0/0 | 0 | 2 | 3 | 3 |
| 31 | 8/6 | 0/0 | 0 | 6 | 9 | 9 |
| 32 | 16/11 | 64/64 | 0 | 7 | 22 | 22 |
| 33 | 16/13 | 64/64 | 0 | 10 | 19 | 19 |
| 34 | 16/15 | 64/64 | 0 | 13 | 29 | 28 |
| 35 | 15/7 | 64/64 | 0 | 5 | 14 | 14 |
| 36 | 15/6 | 0/0 | 0 | 4 | 9 | 9 |
| 37 | 2/2 | 0/0 | 0 | 2 | 1 | 1 |

`codebooks` = distinct `AdpcmBook` blobs referenced by that font's sample headers. Per-font loop
counts are not tabulated: this decomp commit reads `AdpcmLoop` structures but never stores them in
`AudiobankFile.loops` (`audiobank_file.py:555-575`), so the field is empty; corpus-level distinct loop
counts (398) are measured from the samples' data instead.
Only soundfonts 0 and 1 carry SFX lists: font 0 = 136 entries, font 1 = 41 entries = **177 font SFX
entries** total, matching `gSoundFontTable`'s `shortData3` sum [V]. The four handwritten sequences
(0/1/2/109) are the SFX *programs*; the 177 font SFX entries are per-soundfont sample+envelope
descriptors those programs can trigger with `ldsample` (0x10 / 0x18).

### 8.2 OoT SFX-id inventory

`include/tables/sfx/*_table.h` defines the game's `NA_SE_*` sound ids and their bank placement
(primary source; each row is `DEFINE_SFX(channel, sfxId, priority, decay, rand, flags)`) [V]:

| bank table | sound ids |
|---|---|
| enemybank | 500 |
| environmentbank | 250 |
| itembank | 81 |
| ocarinabank | 8 |
| playerbank | 224 |
| systembank | 72 |
| voicebank | 128 |
| **total** | **1263** |

These ids are played through the four handwritten SFX sequences; seq 0 (general SFX) alone is
27,280 B / 9,492 instructions and contains the seven per-bank dyntables, seq 1 (nature ambience)
4,160 B, seq 2 (field logic)
9,472 B, seq 109 (cutscene effects)
2,368 B. The other 105 sequences are music
(fanfares, jingles and BGM) [V: sequence_table.h enum names + `handwritten_sequences = (0,1,2,109)` in
`oot/tools/extract_audio.py`] [M].

---

## 9. SFX vs music: classification evidence

| game | class | members | evidence |
|---|---|---|---|
| SM64 | SFX player | seq 0 `00_sound_player` | `sm64/sound/README.md` ("the main exception is sequence 0, which is responsible for sound effects") [V]; 8 soundref blocks / 624 script entries; 11 ctl banks via gBankSetsData vs 1 for every music sequence; `seq_ids.h` enum `SEQ_SOUND_PLAYER` [V] |
| SM64 | music | seqs 0x01..0x22 (34) | `sm64/sound/sequences.json` ids + names; `seq_ids.h` `SEQ_*` names; one sample bank each [V] |
| SM64 | sound ids | 483 `SOUND_*` defines | `sm64/include/sounds.h` (10 sound banks; each `SOUND_ARG_LOAD(bank,soundId,priority,flags)`) [V] |
| OoT | SFX programs | seqs 0, 1, 2, 109 | enum names `NA_BGM_GENERAL_SFX` / `NA_BGM_NATURE_AMBIENCE` / `NA_BGM_FIELD_LOGIC` / `NA_BGM_CUTSCENE_EFFECTS` (`oot/include/tables/sequence_table.h`) [V]; decomp `handwritten_sequences = (0,1,2,109)` [V]; they contain the 7 per-bank dyntables (player/item/env/enemy/system/ocarina/voice) |
| OoT | music | 105 sequences (idx 3..108 except pointer 87) | same table's `NA_BGM_*` music names; no dyntables; standard channel/layer scripts [V] |
| OoT | sound ids | 1,263 `NA_SE_*` ids | `oot/include/tables/sfx/*_table.h` (7 banks) [V] |

---

## 10. Artifacts and exact reproduction

All artifacts are under `scratch/n64/work/census/` (gitignored; **no game data is committed**):

| path | contents |
|---|---|
| `local:extract_sm64.py` | SM64 ROM → ctl/tbl/35 sequences + manifest; sha1 + size assertions [M] |
| `local:sm64/sound_data.{ctl,tbl}` | ROM slices (97,856 B / 2,216,704 B) |
| `local:sm64/sequences/*.m64`, `00_sound_player.bin` | 34 music blobs + seq 0 (13,456 B) |
| `local:sm64/extract_manifest.json` | ROM offsets/sizes, ALSeqFile table, ROM sha1 |
| `local:census_sm64.py` / `local:census_sm64.json` | SM64 opcode + bank census, per sequence + per bank |
| `local:extract_oot.py` | OoT fixture → byteswap → dmadata/Yaz0 → CIC-X105 → segments → sequences |
| `local:oot/oot-us-reva.z64` | byteswapped z64 copy (33,554,432 B), md5 721fdcc6… |
| `local:oot/segments/{code,Audiobank,Audioseq,Audiotable,sequence_font_table.bin}` | ROM segments (§3) |
| `local:oot/seq/seq_<n>[.prg].aseq` | 109 sequence binaries = 325,264 B |
| `local:oot/extract_manifest.json` | ROM md5s, segment md5s, four tables, per-id fonts, per-sequence size |
| `local:census_oot.py` / `local:census_oot.json` | OoT opcode + bank/SFX census |
| `local:census.json` | combined machine-readable census (both games + summary block), built by `make_summary.py` |
| `local:census_summary.txt`, `local:opcode_table.md`, `local:doc_tables.md` | compact derived tables |
| `local:sm64_decoder_xcheck.json`, `local:sm64_xcheck.py`, `local:sm64_seq0_xcheck2.py` | SM64 decomp-decoder cross-check (34/34 exact + seq 0 accounting) |
| `local:xcheck_166c.py` | docs/166 §5 opcode-table vs `census_oot.json` count cross-check (0 mismatches) |
| scratch probes `oot_probe.py`, `oot_seq0_probe*.py`, `oot_xcheck_probe*.py`, `sm64_seq01_probe.py`, `bank*_probe.py` … | verification/measurement probes kept for audit |

End-to-end reproduction (PowerShell, repo root, Python 3.13; ~2 min total on this machine):

```
python scratch/n64/work/census/extract_sm64.py   # sha1-checks the SM64 fixture first
python scratch/n64/work/census/census_sm64.py     # writes census_sm64.json
python scratch/n64/work/census/extract_oot.py     # md5 chain: 721fdcc6… -> a11496a4…
python scratch/n64/work/census/census_oot.py      # writes census_oot.json
python scratch/n64/work/census/make_tables.py     # regenerates doc_tables.md / this doc's tables
```

Requirements: Python 3.13 only (stdlib; `pyyaml` is present but the scripts do not need it). The OoT
segment extractor is self-contained (own Yaz0 + CIC-X105); the census reuses the decomp's read-only
Python extraction classes (CC0-licensed, `SPDX-License-Identifier: CC0-1.0`) for Audiobank/Audiotable
parsing, and only reads from `scratch/n64/decomp/oot`. No emulator, no decomp build, no network.

---

## 11. Independent cross-checks and known differences

| check | result |
|---|---|
| OoT decompressed-image md5 after decomp's CIC-X105 CRC rewrite | **matches** `checksum-US.md5` = `a11496a4…` [M] |
| OoT 109 extracted sequences vs teammate n64-zelda's independent extractor | **109/109 md5-identical**; `code` segment md5 identical [M] |
| OoT instruction set vs the decomp's own disassembler (all 109) | **0 missing** decomp-decoded instruction starts; identical sections/lengths [M] |
| OoT unnecessary long-`var` encodings | 10 (9 seq 0 + 1 seq 1) — same number docs/166 §4.2 cites from another decoder [M] |
| OoT sequence bytes vs `Audioseq` segment size | 325,264 = 0x4F690 exactly [V] |
| SM64 ROM sha1 | equals `sm64/sm64.us.sha1` [V] |
| SM64 34 sequence sizes vs `assets.json` and vs the gMusicData table | 34/34 both [M] |
| SM64 seq 0 first-byte/command shape vs `00_sound_player.s` | matches (`D3 60 D5 00 DB 7F DD 78 D7 03 FF …`) [V] |
| SM64 music corpus vs decomp `seq_decoder.py` mnemonic streams | identical (stderr empty, same counts e.g. seq 01 = 242 insns) [M] |
| docs/166 §5 opcode tables vs this census | **0 count mismatches** over the 188 rows parsed (zero-aware), and every non-zero count in `census_oot.json` appears in those tables — the doc transcribed this census faithfully [M] |
| docs/165 §13.5 (SM64 walker) vs this census | reconciled: both report **SEQ = 826**, **0 unknown opcodes, 0 errors**, the same 35 sequences / 113,585 B and the same seq-0 recovery + 8 soundref blocks; the 37,182-vs-37,715 difference is counting convention (envelope blocks, soundref table entries as items, and 14 seq-0 dead-region sites) — docs/165 §13.5 carries the arithmetic [M] |

Where the relayed independent numbers differ from this document, and why:

1. **OoT total instruction count: 140,505 vs 134,263.** The 140,505 figure is a **decoder-visit**
   count: every decoder that follows branches linearly re-enters loop bodies a second time after the
   back-jump target is pushed, so a looping SEQ/CHAN/LAYER script is counted twice. Running the
   decomp's own `SequenceDisassembler` (the implementation the independent count also used) visits
   SEQ 7,266 / CHAN 80,568 / LAYER 52,671 = 140,505 instructions over the complete corpus; our
   instrumented run of that same decoder over the 109 files yields 129,857 because this decomp commit
   cannot disassemble the four handwritten sequences (its `SequenceTableSpec.offset` bug) and stops at
   seq 0's vanilla `@bug` — the missing ~10.6k visits are seq 0's remaining channel/layer scripts. This document's
   **134,263 is the distinct-instruction count** (each byte decoded once), which is the number an
   importer needs; the visit count is useful only as a decoder-parity check. Section totals change with
   the definition: visits SEQ 7,266 / CHAN 80,568 / LAYER 52,671 vs distinct SEQ 3,596 / CHAN 80,057 /
   LAYER 50,610 (the SEQ figure is ~2× because every sequence's SEQ script ends with a jump back to
   its delay loop, so every SEQ script is walked twice).
2. **OoT TABLE bytes: 2,646 vs 2,838.** +192 B = the 96-entry `playerbank_table` block-1 that
   `seq_disas_tables` omits but the handwritten source's `dyntbl playerbank_table + 2 * 1 * 128`
   proves is real (§4.2/§6). This document's 2,838 is authoritative for the ROM content.
3. **OoT data-only/UNKNOWN bytes ~9,981 vs 11,468 uncovered (9,975 zero + 1,493 non-zero).** The
   earlier figure was produced with the un-extended table and without a zero-padding/non-zero split, so
   it is not directly comparable; this document itemises both categories and accounts for every byte
   with a sum check.
4. **SM64 decoded items vs this document's 37,715 instructions / 0 unknown.** An earlier SM64 walker
   reported 38,286 stream items with 15 unknowns; the 15 are all in seq 0 and appear only when the
   sound-player script tables are not seeded. With `seq_decoder.py`'s US entry lists (8 soundref
   blocks + 6 unused sections) seq 0 decodes with 0 unknowns and 0 errors, and all 34 music sequences
   agree with the decomp decoder. The two remaining counts are a **counting convention**, not a
   disagreement: docs/165 §13.5 decomposes 37,182 → 37,715 exactly (envelope points, soundref table
   entries counted as items, and the 14 seq-0 dead-region sites) [M].

---

## 12. Open questions

1. **[?] SM64 seq 0 item-count nuance:** the sound player is data-driven (the eight pointer tables)
   and some of its script entries are only reachable at runtime through `setdyntable`/`writeseq`; the
   5,634 instruction count covers every statically seeded entry, but runtime-only entry paths cannot be
   proven statically.
2. **[?] OoT sample bank 4:** present in `Audiotable` (42,448 B) but referenced by no soundfont and by
   no `samplebook` command in any sequence. Whether some code path loads it (e.g. via `ldres`) is not
   statically resolvable here; the decomp extractor emits it as unaccounted data.
3. **[?] OoT `dyncall`/`ldseq` targets:** 10 `dyncall` and 31 `ldseq` instructions remain closed-world
   references (dyntable index or sequence-resource ids resolved at runtime). No instruction bytes are
   lost because of them (they are 1–4-byte commands) but their callee scripts are reached dynamically.
4. **SM64 sample rates are stored as a float tuning multiplier, not Hz** — the ROM only holds the
   multiplier and the decomp's `sample_rate = 32000 × tuning` convention (`disassemble_sound.py:472-492`)
   is how the Hz histogram in §7 is derived [V]. An importer should carry the multiplier, not the Hz.
5. **[?] MM:** no Majora's Mask cartridge image is available locally, so no MM census exists (docs/166
   covers MM as enumerated deltas only).

---

## 13. Provenance

- Decomp clones (read-only, unmodified): `sm64` `9921382a68bb0c865e5e45eb594d9c64db59b1af`
  (2023-08-17, ique hotfix; `sm64.us.sha1` = `9bef1128717f958171a4afac3ed78ee2bb4e86ce`), `oot`
  `14759abf9abb4295de142cdc1452998630ea70fb` (2026-10-18, per docs/166), `mm`
  `3be2e24123f5e71fd13f939ecc0f9d7f73252639` (2026-11-04; read for the MM deltas that docs/166 covers,
  no MM ROM locally).
- Fixtures: the user's `Mario64N64/Super Mario 64 (USA).z64` and
  `Zelda64N64/Legend of Zelda, The - Ocarina of Time (USA) (Rev A).n64` — opened read-only; all
  conversion/extraction outputs are copies under `scratch/`.
- Scripts and JSON artifacts are listed in §10. Game data is never committed; `scratch/` is
  gitignored.
- This document was generated from `local:census_sm64.json` + `local:census_oot.json` by
  `local:make_doc170.py`, so its tables cannot drift from the measured JSON.

