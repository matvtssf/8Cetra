# 121 — NDS / Nitro 2SF: container, SDAT, SSEQ, banks and the import plan

> **2026-12-20 capability audit:** this is an earlier round's record. Statements about a driver having no output writer (FF8/FF9, FF4-6/SNES, N64, GC, IT, FFX, ...) describe that round, not today: 22 output writers are registered (19 writable, 3 read-only). The current state is `docs/247-effects-destination-capability-audit.md`.

**Status:** Phase A of the NDS/Nitro round, 2026-10-21. This is the format-and-behaviour reference the
round's implementation follows; it is a research document, not an implementation record. The only product
code it describes as landed is the PSF-family container extension of §1.4 (landed earlier in this round)
and the registry/profile scaffolding of §7.1. Everything in §7 is a **plan**, and §8 is the Lead's
verification record (filled 2026-10-21, extended with the §8.6–8.9 follow-ups).

**Scope.** The three shipped 2SF sets — *Chrono Trigger DS* (JP), *Final Fantasy III DS* (US) and
*Final Fantasy IV DS* (US): 71 + 59 + 56 = **186 `.mini2sf` songs** and three `.2sflib` libraries. The
target is this project's canonical song model (AKAO/FF7-shaped at the time of writing), the default export is
the FF9 writer, and playback follows the **selected output driver's engine** — the shared PS1 SPU Player when
this round was written, and this family's own software mixer since docs/189 §189.17. Other 2SF rips, other NDS
engines and other DS games are out of scope except where a rule must stay total (a different DS game must be
refused by name, not mis-decoded).

**Document numbering.** The universal-hub plan already occupies
`docs/120-universal-hub-project-and-batch-plan.md`. This file's name is the one cited by
`core/include/akseq/codec/nds/nds_import.h`; the README index and the two 120 entries must be resolved by
the Lead in the commit that lands this document. The reference `docs/121` inside the research notes
(`scratch/nds/research/effects/`) means this document's §6; where that becomes a product citation it must
say `docs/121 §6`.

**Sources (read for every number here; paths relative to the repository root):**

| workstream | file(s) | what it establishes |
|---|---|---|
| Lead's measurements | `scratch/nds/lead/doc_notes.md`; probes `probe_core.py`, `probe2.py`, `probe3.py`; `tests/psf_2sf.cpp` (50 checks over all 189 files, run against `build-ui`) | container header/CRC/tags/merge facts, SDAT offsets, per-game censuses, mapping evidence, registry rows |
| 2SF container + mapping | `scratch/nds/research/container/container.md` (980 lines), `index_map.csv` (186 rows), `sequence_resolution.csv` (186), `measurements_*.json`; readers `2sf_probe.py`, `sdat_probe.py` | header/program/merge law, SDAT location by signature+validation, mapping law and hypothesis rejection |
| SSEQ decoder + census | `scratch/nds/research/sseq/sseq.md` (943 lines), `opcodes.csv` (256 rows), `sequences.csv` (724 rows), `census.json` | 724/724 decode, full command table, per-opcode counts, VGMTrans MIDI oracle, music facts, uncertainties |
| banks + transcode plan | `scratch/nds/research/bank/bank.md` (819 lines), `banks.csv` (686 rows), `songs.csv` (186), `bank_data.json`, `census.json`, probes `probe1.py`–`probe7.py` | SDAT re-verification, SBNK/SWAR/SWAV layouts, bank census, PSX-ADPCM transcode law and budget |
| effect plan | `scratch/nds/research/effects/effects_plan.md`, `model_opcodes.md`, `locale_keys.md` | (a)/(b)/(c)/(d) classification, model opcode encodings, B0 defect, diagnostic sentences, FF9 export classes |

## 0. Evidence, conventions and fixtures

### 0.1 Evidence tags

Every claim carries one of:

* **[M] measured** — produced by the script, probe or test named beside it. This document quotes those
  measurements; it did not re-run them (except where a code file is quoted, which is a direct read).
* **[C] code-read or reference-read** — read out of the tree (with a path and, where useful, a line) or out
  of a reference document/format spec that a research workstream cites.
* **[U] unresolved** — not established by any reference or measurement this round carries. An [U] is a
  named risk with a fallback, never a gap filled by guessing.
* **[D] decision** — a design choice taken for this round (with its reason), not a format fact.

The research notes use the same tags; where this document repeats a number, the tag is the source file's.

### 0.2 Coordinate conventions

Ambiguous offsets are the most expensive mistake in this round, so every offset in this document names
its base:

| name | base | example |
|---|---|---|
| **PSF file offset** | first byte of the `.mini2sf`/`.2sflib` file | the CRC covers `[16+reserved, 16+reserved+programSize)` |
| **program offset** | first byte of the **decompressed** PSF program (this includes the 2SF 8-byte `{loadAddress,dataSize}` prefix) | SDAT magic at program offset `0xE91A4` |
| **image offset** (flattened-image offset) | first byte of the 2SF program *payload*, i.e. `program - 8`; this is `psf::Program::image` | SDAT magic at image offset `0xE919C` |
| **SDAT offset** | first byte of the SDAT signature | `INFO + u32(INFO+0x08)` is SDAT-relative |
| **file offset** | first byte of a FAT file body (e.g. the `SSEQ` chunk) | track data at `file + 0x1C` |
| **tick** | SSEQ tick = 1/48 of a quarter note (PPQN 48). The model's own PPQN is also 48 (`codec::akao::kPpqn`, `core/include/akseq/codec/akao/akao_seq.h:37`), so ticks convert 1:1 | a `0x80 WAIT 48` advances one quarter note |

### 0.3 Fixtures

| set | folder | mini2sf | library | library payload (merged image) | SDAT size word | m3u |
|---|---|---:|---|---:|---:|---|
| Chrono Trigger DS (JP) | `DS/CT/` | 71 | `NTR-YQUJ-JPN.2sflib` | 20,439,932 | 0x12951E0 | `!playlist.m3u` |
| Final Fantasy III DS (US) | `DS/FF3/` | 59 | `NTR-AFFE-USA.2sflib` | 17,060,028 | 0xF5BF20 | `!playlist.m3u` |
| Final Fantasy IV DS (US) | `DS/FF4/` | 56 | `NTR-YF4E-USA.2sflib` | 16,074,844 | 0xE6B6C0 | `!playlist.m3u` |

[M: `container.md` §1.6, Lead's notes §1-2; `DS/` is fixture data and is not committed (`.gitignore`).]
The three sets are the three Square DS games; the shared `.2sflib` host image is the same rip template
(§1.5). All research runs were made against this corpus.

### 0.4 Corrections to the round brief

The round brief contained a set of claims inherited from an earlier fact sheet. The research corrected
them; the implementation must follow the measured column, not the brief. SDAT offset, the 2sflib program
header, the host-ROM finding and the "609 exports" meaning are the four the Lead called out; the SSEQ and
bank rows come from the two research workstreams.

| brief / previous fact | measured / corrected fact | evidence |
|---|---|---|
| "SDAT at image offset `0xE91A0`" | The SDAT magic is at **program offset `0xE91A4`** and **image (payload) offset `0xE919C` = 954,780** in all three libraries. `0xE91A0` is the same byte counted from `program[4:]` (the brief dropped the 4-byte load-address word and thereby omitted the 4-byte data-size word that follows it). The four bytes at program `0xE91A0` are zero padding before the appended SDAT. | [M] Lead's notes §2; `container.md` §1.6/§1.7; `bank.md` §1.1 coordinate warning; `tests/psf_2sf.cpp` asserts `kSdatImageOffset = 0xE919C` |
| "`.2sflib` program = 4-byte load address (0) + ARM7 image" | A `.2sflib` is a **PSF container** (`"PSF"` + version byte `0x24`, i.e. `PSF$`); its inflated program is `{u32 loadAddress = 0, u32 dataSize = imageSize, image[dataSize]}`. The image only exists after zlib inflation. | [M] `container.md` §1.1-1.2; `psf_file.cpp:375-401` |
| "the 2SF header version `0x24`" | The `0x24` is the **fourth byte of the magic** (`"PSF$"`); `u32 @+4` is the reserved-area size (0 in all 189 files), exactly PSF1's shape. | [M] `container.md` §1.1; `bank.md` §1.1; Lead's notes §1 |
| "the library is the game's ARM7 binary" | The first **954,780 bytes** of all three merged images are **byte-identical** (SHA-256 `8a9be88610dd8473a740858fa0ecd7d949ab64f2556ca19f8638309a1149662f`): a Nintendo DS ROM image, title `LEGACY OF YS`, game code `CYEE`, whose FNT/FAT contains one sound file, `ys2/sound_data2.sdat`; the game's SDAT is appended at the ROM file's start offset. The only game-specific data is that appended SDAT. FF4's `comment` tag names the host driver: "uses Legacy of Ys: Book II driver hacked by Caitsith2". | [M] `container.md` §2; Lead's notes §2 |
| "VGMTrans exports 609 Chrono Trigger songs" | 609 is the number of **valid INFO/SEQ records** (97 BGM + 512 SE) in CT's SDAT; VGMTrans's NDSScanner loops all records and never reads a mini2sf index. The shipped CT set is **71 mini2sf** covering **70 unique record indices** and **474 distinct SSEQ files**. | [M/C] `container.md` §1.7 item 4, §5.4; `sseq.md` §2.3 |
| "a SEQ file starts with `u16 0xFEFF, u16 version, u32 size`" | There is **no wrapper record**: the FAT pointer lands directly on the `SSEQ` chunk header (`"SSEQ"`, `u16 0xFEFF`, `u16 0x0100`, `u32 fileSize`, `u16 headerSize = 0x10`, `u16 numBlocks = 1`, then the `"DATA"` chunk). | [M] `sseq.md` §0 item 1, §2.2 |
| "sequence data begins with `u8 trackCount` + 8 bytes per track" | Multi-track sequences begin with `0xFE` + `u16` track bit mask + one **5-byte** `0x93 <track> <u24 offset>` entry per track except track 0, whose stream follows the table; single-track sequences start their stream directly at `file+0x1C`. The mask's popcount is `1 + entryCount` in every multi-track sequence of all three sets (CT 87/87, FF3 59/59, FF4 55/55). | [M] `sseq.md` §0 item 2, §2.4-2.5 |
| "a note is `velocity < 0x80` then a tie is `velocity >= 0x80`" | A note is `key(0..0x7F) + u8 velocity(0..127) + VL gate ticks`; there is **no tie encoding in the note byte**. Tie is command `0xC8` and is unused in all three corpora. | [M] `sseq.md` §0 item 3 |
| "tempo `0xE1` is a u8" | `0xE1` carries a **u16 little-endian BPM** (valid 1..240 per GBATEK); the corpus reaches 240 in CT and the high byte is always 0. | [M] `sseq.md` §0 item 4, §7.1 |
| "`0x93`/`0x94`/`0x95` offsets are relative to the track-data start" | They are relative to the **DATA data start**: `DATA + 0x0C = SSEQ + 0x1C`. The other base overlaps tracks in 63/46/49 multi-track sequences and collapses the MIDI oracle to 3/4/1 matches. | [M] `sseq.md` §2.6 |
| "sweep pitch is `0xE2`" (NitroStudio 2 tables) | Five references (GBATEK, loveemu, VGMTrans, GotaSequenceLib, NitroStudio 2's own reader) and the FF3 corpus use **`0xE3`**; `0xE2` is undefined. Recorded as [U] because the spec page and the readers disagree. | [M/C] `sseq.md` §0 item 6, §9 U7 |
| "`0xCF` portamento time is not known to VGMTrans" | VGMTrans handles `0xCF` with `addPortamentoTime`; it is `0xC9` (portamento control) that VGMTrans logs as unknown. | [C] `sseq.md` §5.4 |
| "SBNK: `u16` magic `0x4B4E`, `u8 numInstruments`, `u16` record per instrument" | The bank is ASCII `"SBNK"`; `numInstruments` is a **u32 at `+0x38`**; instrument records are **4 bytes at `+0x3C`** `{u8 type, u16 offsetAt+1 (misaligned), u8 reserved}`. Same header shape in SWAR. | [M/C] `bank.md` §1.5 |
| "SWAR: `u16` magic `"WA"`, `u8 numWaves`, `u32` offsets" | ASCII `"SWAR"` with the same 0x10-byte main header + `DATA` chunk; `u32 numWaves @0x38`, `u32` absolute wave offsets at `0x3C`. | [M/C] `bank.md` §1.6 |
| "SWAV: `u32 nonLoopLength` then data, loop part first then non-loop part" | The `u32 @+8` is the **looped part's length** (the hardware's LEN); the region is `[PNT words played once][LEN words repeated]`. Capsule bytes = `0x0C + 4·(loopOffset + soundLength)`; verified on all **3,258** SWAV records with 0 mismatches; every one-shot has `loopOffset = 1`. | [M/C] `bank.md` §1.6 |
| "SBNK sample instruments have no base note; VGMTrans uses unity key 60" | The region's `Note` byte **is** the sample's unity key and must be read: 28/69/46 distinct values in CT/FF3/FF4 single-note, drum and key-split regions; only the PSG forms are synthesised at a fixed key. | [M/C] `bank.md` §2.3 |
| "INFO bank record: `u8 numInstruments`, `u16 fileId`" | The BNK INFO record is **12 bytes**: `u16 fileId, u16 0, u16 waveArchiveId[4]` (WAR 0xFFFF = unused). | [M] `sseq.md` §2.2; `bank.md` §1.3 |
| "FAT entries are `u16 fileId, u16 size` with accumulated offsets" | `"FAT "` + u32 size + u32 fileCount, then 16-byte entries `{u32 offset (SDAT-relative), u32 size, 8 zero}` in these rips. The Nitro spec's entry is 8 bytes, so the stride is **derived** from `(fatBlockSize - 12) / fileCount` and validated. | [M] Lead's notes §2; `container.md` §4.4 |
| "PSG duty is 12.5/25/50/75 %" | The DS tone is an 8-step waveform: `HIGH = (N+1)·12.5 %`; measured in use: 12.5 %, 37.5 %, 50 %, 62.5 %, 75 %. | [M/C] `bank.md` §4.6 |
| "the mini2sf u16 is the FAT sequence ordinal" | It is the **zero-based INFO/SEQ record index**; the record's `fileId` selects the FAT file. The FAT-ordinal reading matches 1 of 56 FF4 SYMB titles against the tag titles, against 38 exact for the record-index reading. | [M] Lead's notes §3; `container.md` §5 |
| "a DS has per-track reverb sends / a hardware LFO" | The DS has **no reverb/echo unit and no hardware LFO**; the driver's envelope and LFO are software. The import is dry by default and carries modulation as the model's software LFO family. | [M/C] `effects_plan.md` §6.7, §6.9; `bank.md` §4.6 references; GBATEK DS channel registers |

Two consequences of the table above are worth stating before the details: the container cannot identify the
game (only the appended SDAT can, §2.7), and an offset must never be hardcoded (the `0xE919C` figure is a
property of one rip template, §1.5).

---

## 1. Container mechanics

### 1.1 The PSF-family header (version 0x24 = NDS2SF)

All 189 files (186 minis + 3 libraries) parse with the header below; all CRC-32s match; all programs
inflate. The reader follows VGMTrans's `PSFFile.cpp` ordering exactly [M/C: `container.md` §1.1-1.3].

| offset | size | field | measured |
|---|---|---|---|
| 0x00 | 3 | magic `"PSF"` | `50 53 46` in all 189 [M] |
| 0x03 | 1 | version byte | `0x24` in all 189 [M] — this is the `$` of `PSF$` |
| 0x04 | 4 | reserved-area size (LE u32) | **0** in all 189 [M] |
| 0x08 | 4 | compressed program size (LE u32) | minis 15–21; libraries 11,494,314 / 12,006,911 / 15,109,328 (FF3/FF4/CT) [M] |
| 0x0C | 4 | CRC-32 (LE u32) | covers the **compressed** program bytes [M for all 189; C: `PSFFile.cpp:53-54`; code: `psf_file.cpp:354-361`] |
| 0x10 | reserved | reserved area | absent (reserved size 0) [M] |
| 0x10+reserved | programSize | zlib stream | one stream per file, `zlib.decompress()` yields the program with no trailing bytes [M] |
| …+programSize | rest | `[TAG]` section | mini files only; libraries have **zero** trailing bytes [M] |

Consequences for the loader, all of which the landed code implements [C]: CRC is computed over the raw
compressed slice *before* inflating; the reserved area is skipped, not assumed absent; the tag section is
whatever follows the compressed program and is parsed only when it starts with `"[TAG]"`. VGMTrans throws
`"CRC32 mismatch, data is corrupt"` on a CRC failure; this tree returns `Code::CrcMismatch` with both
values (`psf_file.cpp:356-361`).

**Tags** [M: `container.md` §1.4]: CT and FF3 minis carry 11 keys
(`_lib, fade, length, title, artist, game, year, copyright, utf8, 2sfby, tagger`); FF4 carries 14 (same
minus `utf8`, plus `comment, track, replaygain_track_gain, replaygain_track_peak`). Every mini carries
exactly one `_lib`, `title`, `game`, `length`, `fade`, `artist` key; tag line order is not stable, so no
loader may key on order. The tag parser is VGMTrans's: start after the `[TAG]` signature, strip bytes
`<= 0x20` from both ends, repeat a key by appending `"\n"`, ignore a line without `=` [C: `PSFFile.cpp:76-136`].
The three libraries have no tag section at all [M].

### 1.2 The program: overlay records

The decompressed program is a list of overlay records, **not** a flat image:

```
program:  { u32 loadAddress, u32 dataSize, data[dataSize] }   repeated until the program ends
```

This is the layout the brief missed for the library. For all 189 fixtures the program contains **exactly
one** record and the second word equals `programSize - 8` [M: `container.md` §1.2]. The record's
`loadAddress` is where the payload is copied in a merged address space.

VGMTrans reads only the first record; quote from `scratch/ff6/vgmtrans_src/vgmtrans-master/src/main/formats/NDS/PSFLoader.cpp:23-34,100-121`
(as reproduced in `container.md` §1.5) [C]:

```cpp
constexpr int NDS2SF_VERSION = 0x24;
const std::unordered_map<int, size_t> data_offset = {{PSF1_VERSION, 0x800}, ...,
                                                     {NDS2SF_VERSION, 0x08}, ...};
...
if (!psf.exe().empty()) {
  uint32_t addr = psf.version() == PSF1_VERSION ? psf.getExe<uint32_t>(0x18)
                                               : psf.getExe<uint32_t>(0);
  size_t off = data_offset.at(psf.version());               // 8 for 0x24
  overlay(img, addr, (const u8*)psf.exe().data() + off, psf.exe().size() - off);
}
```

So for version 0x24 the rule is: `data_offset = 0x08`; **load address = `getExe<u32>(0)`**; overlay size
= `exe.size() - 8`; the bytes copied are `exe[8 : 8+dataSize]`. A robust reader should still parse the
record list (and fail loudly on a remainder that is not a whole record) rather than assuming `exe[8:]`;
the fixture identity `single_record_matches_psfloader = 189/189` is what makes the simplification safe
today [M: `2sf_probe.py --verify`].

Measured record table [M: `container.md` §1.2]:

| file kind | program size | record address | record length | record data |
|---|---:|---:|---:|---|
| `.mini2sf` (186/186) | 10 | `0x000D0FC0` (856,000) | 2 | u16 LE = the INFO/SEQ record index |
| `.2sflib` CT | 20,439,940 | 0 | 20,439,932 | the shared host image (host ROM + appended SDAT) |
| `.2sflib` FF3 | 17,060,036 | 0 | 17,060,028 | same, different SDAT |
| `.2sflib` FF4 | 16,074,852 | 0 | 16,074,844 | same, different SDAT |

The mini's 10-byte program is `c0 0f 0d 00 | 02 00 00 00 | NN 00` — address `0x000D0FC0`, length 2, then
the u16 index. Byte-identical across all 186 except `NN`; the CT pair in §2.4 shows the one duplicate
index. The library parse/CRC of all 3 libraries and the program-prefix assertions of all 186 minis are
pinned by `tests/psf_2sf.cpp` [M: Lead's run 50/50].

### 1.3 `_lib` resolution and merge semantics

The chain rule [C: `PSFLoader.cpp:68-122`; `psf_file.cpp:620-703`]:

1. Read `_lib` (and `_Lib`) from the song's tags; open that file **relative to the song's own directory**;
   recurse into its own library references (`_lib2`, `_lib3`, …); maximum depth 10 (the PSF spec's limit,
   `psf_file.h:159`). Every numbered library is additional and is merged too.
2. Merge into one address space: every library record first (deepest library first), then the song's
   records, **later overlays overwriting earlier bytes**. VGMTrans's `Image::overlay` widens the image when
   an overlay lands outside it and copies bytes in [C: `PSFLoader.cpp:46-66`]. This tree's `flatten2sf`
   implements the same rule with explicit bounds (`psf_file.cpp:707-784`): the flattened image starts at the
   minimum load address, and each part is copied at `address - loadVma`.
3. For these sets the merged image is exactly the library payload at address 0 with the mini's two bytes
   patched at image offset `0xD0FC0` [M]. The bytes at `0xD0FC0` are `00 00` in the library and `NN 00`
   after the overlay (e.g. `30 00` for CT index 0x0030) [M: `container.md` §1.5].

**Why the overlay address exists.** `0xD0FC0` lies inside ARM9 overlay file 2 of the host ROM (ROM file
offset `0x60B24`; the overlay loads at RAM `0x0205C000`), so the runtime variable would be
`0x020BCB24`. The ARM instruction immediately before it at image `0xD0FAC` is `E59F100C` = `LDR r1,
[pc, #0xC]`, whose target `0xD0FB4 + 8 + 0xC` is exactly `0xD0FC0`; two `BL` calls follow, then an
`EAFFFFFD` (`B .`) and the patched literal slot. The host driver reads the mini's value as a 32-bit
literal whose low 16 bits are the index and passes it to its sound calls [M/C: ARM encoding, `container.md`
§2]. The general 2SF ripping method — patch a `var_SongNumber` in a donor driver and have each mini2sf patch
that ROM offset — is loveemu's documented guide [C: `container.md` §2 citation].

**The merge is not needed to decode a song.** The SDAT lives in the library; the song's index is the
2-byte payload of its single record. The project's loader therefore carries the overlay out of the
container instead of asking a decoder to read two bytes nobody can address: `psf::Program` gained
`overlayVma` + `overlay` (the song member's own patch bytes and address) and `psf::Psf` gained
`isSongMember`, set by `loadChain` on the file the user opened. The reason is exact [C: `psf_file.h:263-272`]:
two bytes inside a 20 MB image are not a decodable header, and the song member is not always the last chain
member once numbered libraries exist (`psf_file.cpp:765-782`). `tests/psf_2sf.cpp` proves the carried bytes
are the ones actually present in the image [M].

### 1.4 What the project's PSF-family loader had to grow

The extension is landed (`core/include/akseq/psf/psf_file.h`,
`core/src/psf/psf_file.cpp`, `tests/psf_2sf.cpp`); each item below is [C] from those files.

| requirement | where | why it exists |
|---|---|---|
| accept version `0x24` alongside PSF1 `0x01`; refuse every other PSF-family version with `UnsupportedVersion` | `psf_file.cpp:316-324`, `psf_file.h:96-97` | before the round `parse` refused 0x24 outright |
| **per-version** program-size bound | `psf_file.h:102-108`, `psf_file.cpp:330-341` | PSF1's 2,033,664-byte limit would refuse every real DS library; 2SF takes `kMax2sfProgramSize = 64 MiB` and the merged image is bounded at `kMax2sfImageSize = 128 MiB` (a crafted load address must not ask for unbounded memory) |
| parse and validate the 2SF program prefix (`u32 loadAddress, u32 dataSize, data[dataSize]`) | `psf_file.cpp:375-401` | the prefix is the format's actual program header; the declared size is checked against the decompressed bytes |
| `flatten2sf`: deepest-first overlay merge with bounds | `psf_file.cpp:707-784` | the merge law of §1.3 |
| carry the song selection: `Program::overlayVma` + `Program::overlay` | `psf_file.h:266-272` | the driver reads the selection without knowing a per-game stub address |
| mark the user's file: `Psf::isSongMember`, set/cleared by the chain walk | `psf_file.h:134-139`, `psf_file.cpp:664-681` | a 2SF song is not always the chain's last member; a hand-built test vector falls back to the shallowest member carrying an overlay |
| refuse to write a 2SF: `serialize` and `makeSelfContained` return `UnsupportedVersion` | `psf_file.cpp:438-448`, `psf_file.cpp:866-873` | there is no caller and no test for a 2SF writer; this build reads DS sets and exports to the PlayStation FF9 target. Refusing by name beats writing a file whose version byte and body disagree |
| refuse a chain that mixes PSF1 and 2SF members | `psf_file.cpp:793-803`, `tests/psf_2sf.cpp` `[8]` | a mixed chain does not describe one program image |
| `_lib` resolution: strict and tolerant forms, sibling-first then bounded same-name search, `..` refused | `psf_file.h:198-240`, `psf_file.cpp:620-703` | the three sets are self-contained (library beside the songs), but the DS sets are also useful opened one level deeper; the tolerant form is what lets an individual `.mini2sf` load without its library and report the missing one |
| refuse a PSF2 (`0x02`) file, and a PSF1/2SF mixed chain | `psf_file.cpp:316-324`, `:793-803`; `tests/psf_2sf.cpp` | a PSF2 is a different container; these refusals are what keeps a wrong container from being decoded as a right one |

The test also asserts the measured layout constants directly: the mini overlay address, the library
payload sizes (20,439,932 / 17,060,028 / 16,074,844), the SDAT signature at flattened-image offset `0xE919C`
and each set's SDAT size word [M: `tests/psf_2sf.cpp` lines 105-123, 202-230]. Its header comment `[6]`
still says "ARM7 offset 0xE91A0 / image offset 0xE91A4", which reverses the two labels relative to the
constants it asserts and to §0.4; that comment is a fixed-cost documentation defect (listed in §7.4).

### 1.5 Where the SDAT is: signature plus validation, never a fixed offset

Measured for all three libraries [M: `container.md` §3; Lead's notes §2]:

| | CT | FF3 | FF4 |
|---|---:|---:|---:|
| merged image size | 20,439,932 | 17,060,028 | 16,074,844 |
| full `SDAT\xFF\xFE\x00\x01` candidates | **1** | **1** | **1** |
| SDAT signature, program offset | 0xE91A4 | 0xE91A4 | 0xE91A4 |
| SDAT signature, image offset | **0xE919C** (954,780) | 0xE919C | 0xE919C |
| SDAT size word (`+8`) | 19,485,152 (0x12951E0) | 16,105,248 (0xF5BF20) | 15,120,064 (0xE6B6C0) |
| `image offset + size` vs image end | equal (0 trailing bytes) | equal | equal |
| host prefix (`0xE919C` bytes) SHA-256 | identical in all three | identical | identical |
| first differing byte between any two libraries | `0xE91A4` (SDAT+8) | — | — |

The prefix is a Nintendo DS ROM image, and its file system contains exactly one named sound file:
`ys2/sound_data2.sdat`. The ROM FNT is at `0x70240` (dirs `ys2` → `files`, file `sound_data2.sdat`); the
ROM FAT's file 3 starts at `0xE919C` — exactly where the appended SDAT begins — but its *end* field is the
stale original ROM size (`0x7FE91AC`), so **the ROM FAT must not be used to size the SDAT**; the SDAT's own
size word is authoritative [M: `container.md` §2]. The image was truncated exactly at
`SDAT offset + SDAT size` in all three rips.

**Why a hardcoded `0xE919C` is unsafe.** It is a property of this one rip template (a shared "Legacy of Ys"
host ROM), not of NDS 2SF or of the SDAT format. A `.2sflib` built with a different donor ROM, with
`rom2sf` from the game's own patched ROM, or trimmed/optimised by `trim2sflib` has a different (or no)
prefix, so the SDAT offset changes; a full-ROM 2sf library may contain more than one SDAT and needs
candidate selection; a library with no SDAT is not decodable by this driver at all [M/C: `container.md`
§3]. Only these three fixtures are known to share `0xE919C` [U: whether other sets made with the same
Caitsith2 host do].

**The rule the loader implements** [C: `nds_sdat.h:110-117`; M/C: `container.md` §3]:

1. Scan the merged image for the 8-byte signature `SDAT FF FE 00 01`.
2. Validate each candidate: header size `0x40`; block count `4`; SYMB/INFO/FAT/FILE signatures present;
   all four `(offset,size)` block pairs inside the SDAT's own size; the SDAT size word non-zero and
   `offset + sizeWord <= imageLen`; `INFO` readable and its `SEQ` archive count plausible
   (`0 < n < 20000`); the FAT stride derivable and valid (§3.2).
3. Exactly one candidate validating → use it. Several → prefer one with `offset + size == imageLen`, else
   one whose start equals a ROM-FS `*.sdat` entry, else report all candidates as an error.
4. Keep `0xE919C` only as a guarded fast-path hint; never trust it without the full validation.

`nds_sdat.h`'s header comment reserves exactly this contract: `Sdat::parse` is the signature+validation
locator and `looksLikeSdatImage` is the cheap structural predicate a driver's `canRead` may call [C].
`tests/psf_2sf.cpp` currently asserts the template offset (as a fixture contract), not the validation path;
the corpus test of §7 must assert the locator over all three libraries without the constant.

### 1.6 Per-game container census

[M: `container.md` §1.6; Lead's notes §1]

| | CT | FF3 | FF4 |
|---|---:|---:|---:|
| mini2sf files | 71 | 59 | 56 |
| mini file size (bytes) | 220–254 | 265–292 | 381–426 |
| mini compressed-program size | 21 (all) | 15, 16, 18 | 16, 18 |
| mini program / overlay | 10 B; `{0x000D0FC0, 2, u16}` | same | same |
| mini tag-section size | 183–217 | 232–258 | 347–392 |
| mini CRC valid | 71/71 | 59/59 | 56/56 |
| library file size (bytes) | 15,109,344 | 11,494,330 | 12,006,927 |
| library compressed program | 15,109,328 | 11,494,314 | 12,006,911 |
| library decompressed program | 20,439,940 | 17,060,036 | 16,074,852 |
| library record | `{0, 20,439,932, image}` | `{0, 17,060,028, image}` | `{0, 16,074,844, image}` |
| merged image size | 20,439,932 | 17,060,028 | 16,074,844 |
| host prefix / SDAT | 954,780 / 19,485,152 | 954,780 / 16,105,248 | 954,780 / 15,120,064 |
| SDAT candidates in image | 1 | 1 | 1 |
| image end = SDAT end | exact, 0 trailing | exact | exact |

### 1.7 What the container implementation must not get wrong

1. **Offset base.** The SDAT is at image `0xE919C` = program `0xE91A4`. Any code that subtracts 8 twice or
   reads `0xE91A0` as an image offset will find a zero word and call a valid library corrupt (§0.4).
2. **CRC covers the compressed bytes.** Computing the CRC over the inflated program passes on no real
   file; computing it over the compressed slice is the only reading that matches all 189.
3. **The merge order is deepest library first.** Flipping it overlays the 20 MB library on top of the song's
   two bytes; `tests/psf_2sf.cpp` `[3]` exists for exactly that.
4. **The song selection is the mini's 2-byte payload, not the flattened image's bytes at `0xD0FC0`.** They
   agree for these files, but a decoder reading the image would need to know the per-rip stub address; the
   carried `Program::overlay` is the container-level law.
5. **A missing library is fatal only for SDAT discovery**, and the error must name the missing `_lib` value
   (the tolerant chain form reports it). Do not fall back to a hardcoded library.
6. **Never treat a `.2sflib` as a PS-X EXE.** It has no `PS-X EXE` header, no entry point fields; `flatten`
   refuses a mixed chain, and a 2SF program must never be handed to `parseExe`.

---

## 2. Song selection: the mini2sf index law

### 2.1 The mapping law

The law, in one block [M: `container.md` §5.1; Lead's notes §3]:

```
mini2sf program record data  (u16 LE)              = i
INFO/SEQ record  i                                 (i < INFO SEQ count, record non-null)
    fileId = SEQ[i].fileId
SDAT FAT[fileId] = (offset, size)                   (offset relative to the SDAT base)
SSEQ blob = image[SDAT + offset : SDAT + offset + size]
```

Properties the loader must rely on [M]:

* `i` is **zero-based**; FF3's record 0 is a valid song, FF4's record 0 is null and its smallest mini
  index is 1.
* `i` is the **INFO/SEQ record index**, not the FAT sequence ordinal. Under the record reading all 186
  fixtures resolve; under the ordinal reading FF4 indices 56..65 are unaddressable (only 56 SSEQ files
  exist) and every song is shifted by one.
* A **null record** (`fileId = 0xFFFF`, implemented as a zero record pointer) means "this sequence id is
  unused" — a diagnostic, never a crash. FF4's ten null records are exactly its ten missing mini indices.
* A record can share a FAT file with another record (CT's SE aliases and the `BGM_00` stub) and two minis
  can select the same record (CT index 13); neither is an error.
* The FAT entry's `fileId` must be validated against the FAT count, the file's type (`SSEQ`), and the
  file size against the SSEQ header's own size word (§3.2, §4.1).

No emulation and no ARM7/overlay handling is needed to select a song. The overlay/patch story of §1.3 is
only *why* the index means what it means: the host driver is the Nitro sound driver, and the value it
passes is the SDAT sequence number.

### 2.2 Verification across all three sets

Every one of the 186 minis resolves, with no exception [M: `container.md` §5.4; `index_map.csv` has all
186 rows; `sequence_resolution.csv` has the SYMB/FAT detail]:

| | CT | FF3 | FF4 |
|---|---:|---:|---:|
| INFO/SEQ record count | **612** | **59** | **66** |
| valid SEQ records | 609 | 59 | **56** |
| null SEQ records | 97, 98, 99 | none | 0, 27, 36, 50, 51, 52, 54, 55, 63, 64 |
| FAT file count / `SSEQ` files | 1439 / 474 | 393 / 59 | 159 / 56 |
| minis / unique indices | 71 / 70 | 59 / 59 | 56 / 56 |
| index range | 1..96 | **0..58** | 1..65 |
| index gaps | 27 slots missing in 0..96 | none | exactly the null records |
| duplicate index | 13 (two files) | none | none |
| resolved / unresolved | 71 / 0 | 59 / 0 | 56 / 0 |
| resolved track range | 2–16 | 2–14 | 1–15 |
| resolved note range | 2–1651 | 2–751 | 18–1170 |

The three shapes are explained:

* **FF3 is contiguous 0..58** because the game has exactly 59 BGM slots and all of them are ripped
  (`BGM00_MID` … `BGM58`), with no null records [M].
* **FF4 has 66 record slots but only 56 SSEQ files.** Ten records are null, and those ten indices are
  *exactly* the ten gaps in the mini set `{1..65} \ {0,27,36,50,51,52,54,55,63,64}`. VGMTrans exports 56
  MIDI files for the same reason (`NDSScanner.cpp:239-241` iterates records and skips `fileId = -1`)
  [M/C]. Mini index 65 is valid because record 65 holds FAT file 55 — under any ordinal/FAT reading it
  is unaddressable.
* **CT has 612 records** of which 609 are valid: 97 BGM records (0..96, all valid) and 512 valid SE
  records; the three null records 97–99 are the first three SE slots. The 71 minis cover 70 unique
  indices inside 1..96; no mini selects an SE record. The 27 missing BGM slots are listed in
  `container.md` Appendix C; they split into 8 alias slots and 17 sequences simply not ripped [M].

### 2.3 The hypotheses that failed, and why the failures are decisive

| hypothesis | verdict | evidence |
|---|---|---|
| **(a)** index = INFO/SEQ record index → `fileId` → FAT | **holds** | all 186 resolve; FF4 null-gap alignment exact; CT/FF3 resolve inside their BGM range |
| **(b)** index = FAT sequence ordinal | rejected | FF4 has 56 SSEQ files but indices up to 65; SYMB-title match 1/56 vs 38/56 for (a); duration Spearman 0.437 vs 0.9885 |
| **(c)** index = game BGM-ID resolved by a table in the ARM7 image | rejected | the three libraries share a byte-identical 954,780-byte host-ROM prefix, so no per-game table exists; the patch site is in host ARM9 overlay 2, not a game ARM7 binary; FF4 identity follows from SEQ-record order alone |
| **(d)** index + constant offset | rejected | only shift 0 gives ρ ≈ 0.97–0.99; ±1 collapses to 0.20–0.45; FF4's index gaps align only at offset 0 |

The two decisive quantitative checks [M: `container.md` §5.2, `measurements_mapping.json`]:

* **FF4 SYMB titles vs the tag titles.** Under the record reading, **38 of 56** tag titles match the
  resolved record's SYMB name by normalised containment; the other 18 are obvious renamings of the same
  track (`Bigchocobo` → "Fat Chocobo Appearance", `Cry` → "Theme of Sorrow", `Run` → "Escape", `Parom` →
  "Palom and Porom's Theme", `Sleep` → "Inn", …; the full list is `container.md` Appendix B). Under the
  FAT-ordinal reading the score is **1/56**, with names shifted by one chunk (`Prelude` would resolve to
  `Redwings`).
* **Duration rank correlation against the independent VGMTrans MIDI exports.** Every mini's resolved
  record has a SYMB name with a matching MIDI export (0 unmatched of 71/59/56). Spearman ρ(tag `length`,
  MIDI duration): **CT 0.9655, FF3 0.9808, FF4 0.9885** at shift 0; shifting the mapping by ±1 gives
  CT 0.200/0.203, FF3 0.400/0.348, FF4 0.437/0.450. MIDI durations are systematically shorter than the
  tag length (VGMTrans exports one static pass; the tag length comes from a 2SF player including loop and
  fade), so absolute differences are large — median 53.3 / 31.9 / 44.7 s — but the ranking is near-perfect.
  This is the check that validates CT and FF3, whose SYMB names are codes carrying no title to compare.

The shared host ROM also rules out (c) structurally: all three libraries begin with the same ROM image,
so the library cannot contain a per-game "BGM-ID → sequence" table. The only game-specific data is the
appended SDAT, and the patched variable is read by the same host driver code in all three sets.

### 2.4 The CT duplicate index 13

`205 Lavos' Theme.mini2sf` (228 bytes) and `407 Zeal Lavos.mini2sf` (226 bytes) both carry the program
`c0 0f 0d 00 02 00 00 00 0d 00` = `{address 0x000D0FC0, length 2, data 0x000D}`. Their headers and
programs are byte-identical; their tags differ only in `title` (`Lavos' Theme` vs `Zeal Lavos`) and in
tag line order; both say `length=4:53 fade=10`. Both resolve to SEQ record **13** = SYMB `BGM_0D` = FAT
file 13 = **10,920 bytes / 15 tracks / 625 notes**. `!playlist.m3u` lists both files [M: `container.md`
§5.5].

Conclusion: the set contains **the same audio twice under two album titles**. It is not a mapping failure
and not two sequences. The Song List should either show both (playlist-faithful) or deduplicate on the
resolved FAT file id with a diagnostic; it must not treat equal indices as an error. An import run over
one file at a time will naturally decode the same sequence twice; that is correct.

### 2.5 CT aliasing and "609 records" versus "474 files"

CT's 609 valid sequence records point at only **474 distinct SSEQ files**: 13 file ids are shared, and
most SE records are one-note jingles over shared data. The measured sharing is
`{0:8, 42:2, 89:2, 90:2, 101:13, 102:98, 183:2, 195:2, 226:2, 257:2, 266:8, 287:2, 473:5}` (fileId →
number of INFO records using it) [M: `sseq.md` §2.3]. Of CT's 97 BGM slots, only 89 distinct sequence
contents exist: `{0, 84, 86, 87, 88, 89, 90, 91}` all point at the same 48-byte stub (FAT file 0; SYMB
names `BGM_00` and `BGM_54..#5B`; 1 track, 1 note) and `{42, 85}` point at one file [M: `container.md`
§5.4].

Consequences:

* A consumer who wants to count **unique music** must deduplicate on `fileId` (or on the FAT file); a
  consumer who wants **sequence records** gets 609 for CT and 724 for the three sets together.
* VGMTrans itself exported one MIDI per INFO record (609 CT exports), which is why "609" appears in the
  fact sheet. It is a record count, not a song count and not a mini count.
* The import report should say the number of **distinct source sequences decoded** and the number of
  **records** separately; reporting 609 records as 609 songs would overstate CT's unique music by 28 %.

### 2.6 Playlists, titles and naming

`!playlist.m3u` files are plain CRLF file-name lists with no `#EXTINF`, no titles and no durations
[M: `container.md` §6.1]:

| | CT | FF3 | FF4 |
|---|---|---|---|
| bytes / lines | 2166 / 71 | 1797 / 60 | 1554 / 56 |
| entries that are not files on disk | none | `01 Memory of the Wind ~Legend of the Eternal Wind~.mp3` | none |
| order == sorted file names | yes | list[1:] yes | yes |

An m3u is therefore a **playlist-order** source (tolerate and skip missing entries), never a metadata
source. Titles live in the tags: all 186 minis carry a `title`; for 185/186 the file stem after the
numeric prefix equals it exactly (the exception is CT `114 Huh!.mini2sf`, tag title `Huh!?` — `?` is not
legal in a Windows file name). The numeric prefix is the game's own album/catalog number, **not** the
SDAT sequence index: FF3 `04 Battle 1` has index 55, CT `101 Presentiment` has index 48, FF4 `102
Prelude` has index 1 [M: `container.md` §6.1].

Naming rule for the app [M: `container.md` §6.2; `nds_sdat.h:150-158` for the structural game id]:

1. display name = tag `title`; else the file stem with `^\d+[a-z]?\s+` stripped; else the stem;
2. group = tag `game` (`Chrono Trigger` / `Final Fantasy III` / `Final Fantasy IV`), falling back to the
   `_lib` value;
3. artist/year/copyright/length from the tags (length display-only);
4. order by `!playlist.m3u` when present (skipping missing entries), else by file name;
5. never use the numeric prefix as a sequence id, never derive the title from the m3u.

### 2.7 Library identification and game identity

Measured [M: `container.md` §7]:

* every mini has exactly one `_lib`, naming the library beside it:
  `NTR-YQUJ-JPN.2sflib` → Chrono Trigger (JP), `NTR-AFFE-USA.2sflib` → Final Fantasy III (US),
  `NTR-YF4E-USA.2sflib` → Final Fantasy IV (US); no `_lib2` anywhere;
* every mini has a `game` tag with the display name (71/59/56);
* **the library image cannot identify the game**: its 954,780-byte prefix is identical in all three
  libraries (same SHA-256). Only the appended SDAT can, and only by its own content.

SDAT fingerprints that identify a game structurally, without file names or tags [M: `container.md` §7;
`nds_sdat.h:150-158`]:

| fingerprint | CT | FF3 | FF4 |
|---|---:|---:|---:|
| INFO/SEQ records / valid | 612 / 609 | 59 / 59 | 66 / 56 |
| FAT files / `SSEQ` files | 1439 / 474 | 393 / 59 | 159 / 56 |
| SYMB sequence-name style | `BGM_%02X` then `SE_%03X` | `BGM%02d` (`BGM00_MID`) | game titles (`Prelude`, `Redwings`, …) |
| songs in the shipped set | 71 BGM minis | 59 BGM minis | 56 BGM minis |

Rule [D]: detection is "PSF version `0x24` + a valid `[TAG]` + a **validated** SDAT in the merged image +
the selected record resolves to an SSEQ". The game for display comes from the mini's `game` tag, else the
`_lib` value, else the SDAT fingerprint. The implementation's `Sdat::gameId()` returns
`"ctds"/"ff3ds"/"ff4ds"` from the SYMB names and empty for anything else; `ndsGenericGameId()` returns
`"nds"` for a valid SDAT that is none of the three, and the three game rows answer only their own id so a
driver cannot claim a sibling's set [C: `nds_sdat.h:150-158`, `nds_import.h:159-166`]. The library
*files* themselves are never the identity source.

### 2.8 Edge cases the selector and the Song List must be total over

* index 0 valid (FF3) vs index 1 as the smallest (FF4);
* an index above the number of `SSEQ` files (FF4 65 > 56) — validate against **INFO count**, not FAT count;
* a null INFO record → diagnostic "sequence id unused", not a crash (no mini uses one in these sets, but
  the API must be total);
* shared FAT files (CT aliases) resolve to the same SSEQ bytes;
* two minis resolving to the same song (CT 13) — naming comes from tags, not index;
* a missing `_lib`: fatal for SDAT discovery, reported by name; a `.mini2sf` opened on its own still
  parses and still carries its overlay, but there is no SDAT to decode;
* a `.2sf` with a whole program instead of the two-byte patch: no overlay to read, so the import must
  report "this file does not say which song it is" rather than guess record 0 [C: `nds_import.h:45-56`].

---

## 3. SDAT, SBNK and SWAR

All offsets in this section are relative to the SDAT signature unless stated. Everything here is [M] from
the fixtures unless tagged otherwise, and matches VGMTrans's `NDSScanner` / `NDSInstrSet` code reads
[C]. The parser conventions (`Sdat`, `NdsBankBuild`) are in `nds_sdat.h` / `nds_bank.h`.

### 3.1 SDAT header and block table

```
+0x00 "SDAT"  0xFFFE 0x0100        (byte order, version)
+0x08 u32 total size               (the SDAT's own size, not the image size)
+0x0C u16 headerSize = 0x40         +0x0E u16 numBlocks = 4
+0x10 four x { u32 offset, u32 size }  relative to the SDAT base, block order SYMB, INFO, FAT, FILE
```

Measured block table [M: `container.md` §4.1; `sseq.md` §2.2]:

| SDAT block | CT off + size | FF3 off + size | FF4 off + size |
|---|---|---|---|
| whole SDAT | `0x0` + `0x12951E0` | `0x0` + `0xF5BF20` | `0x0` + `0xE6B6C0` |
| SYMB | `0x40` + `0x82A5` | `0x40` + `0x48E6` | `0x40` + `0xD95` |
| INFO | `0x82E8` + `0x7CBC` | `0x4928` + `0x2A10` | `0xDD8` + `0xCF4` |
| FAT | `0xFFA4` + `0x59FC` | `0x7338` + `0x189C` | `0x1ACC` + `0x9FC` |
| FILE | `0x159A0` + `0x127F840` | `0x8BD4` + `0xF5334C` | `0x24C8` + `0xE691F8` |

Validated in all three: `FILE.offset + FILE.size == SDAT size`, and `SDAT size == SDAT+0x08` matches the
image truncation [M: `bank.md` §1.2]. The FILE block's first file body is at `FILE+0x20` (CT) /
`FILE+0x0C` (FF3) / `FILE+0x18` (FF4) — the header pad differs, so the **FAT offsets are authoritative**
and no loader may compute a first-file position.

### 3.2 SYMB, INFO, FAT, FILE

**SYMB** [M: `container.md` §4.2]: `"SYMB"`, u32 size, then six u32 fields at `+0x08..+0x1F`; the three
the loader needs are name-table offsets relative to SYMB: `+0x08` sequence names, `+0x10` bank names,
`+0x14` wave-archive names. A name table is `{u32 count; u32 nameOffset[count]}` (offsets relative to
SYMB); a zero offset means "no name" (CT records 97–99 and FF4 record 0 return none). Measured counts:

| | CT | FF3 | FF4 |
|---|---:|---:|---:|
| seq name table count | 612 | 59 | 66 |
| bank name table count | 492 | 131 | 63 |
| wave-archive name table count | 492 | 133 | 63 |
| sequence names | `BGM_00`…`BGM_60`, `SE_000`… | `BGM00_MID`, `BGM01`…`BGM58` | titles (`Prelude`, `Redwings`, …) |

**INFO** [M: `sseq.md` §2.2; `bank.md` §1.3]: `"INFO"`, u32 size, then eight u32 words at `+0x08`
(measured CT `0x40, 0x2660, 0x2664, 0x4528, 0x548C, 0x5610, 0x7C14, 0x7C88`; FF3
`0x40, 0x3F4, 0x968, 0x119C, 0x15C8, 0x162C, 0x2A08, 0x2A0C`; FF4
`0x40, 0x3EC, 0x3F0, 0x754, 0x924, 0x940, 0xCEC, 0xCF0`). The three archives the loader needs are
`SEQ = INFO + u32(INFO+0x08)`, `BANK = INFO + u32(INFO+0x10)`, `WAVE-ARCH = INFO + u32(INFO+0x14)`; an
archive is `{u32 count; u32 recordOffset[count]}` with offsets relative to INFO. The other INFO words are
other archives (player/group/…) not decoded this round [U: their record contents].

Record layouts:

```
SEQ info record   12 B:  +0 u16 fileId   +2 u16 0   +4 u16 bankId   +6 u8 volume
                         +7 u8 channelPriority   +8 u8 playerPriority   +9 u8 player   +10 u16 0
                         fileId 0xFFFF = an unused sequence id (the record pointer is 0)
BNK info record   12 B:  +0 u16 fileId   +2 u16 0   +4 4 x u16 waveArchiveId (0xFFFF = unused)
WAR info record    4 B:  +0 u16 fileId   +2 u16 0
```

The `bankId` in the SEQ record is the sequence's bank (the SSEQ's own `0x81` can in principle change it;
measured: **no song in the three sets changes bank** — each song's bank id set has one element [M:
`bank.md` §3.1]). VGMTrans reads `fileId` at `+0` and `bankId` at `+4` [C: `NDSScanner.cpp:117-126`].

**FAT** [M: Lead's notes §2; `container.md` §4.4]: `"FAT "`, u32 size, u32 fileCount at `+0x08`, then
`fileCount` entries at `+0x0C`. **In these rips an entry is 16 bytes**:
`{u32 fileOffset (relative to the SDAT base), u32 fileSize, 8 zero bytes}`. The Nitro spec's entry is 8
bytes, so the parser must **derive the stride** and validate it:

```
stride = (fatBlockSize - 0x0C) / fileCount      // 16 in all three: CT 1439/0x59FC, FF3 393/0x189C, FF4 159/0x9FC
accept 8 and 16; once derived, require stride * fileCount + 0x0C == fatBlockSize exactly
```

A loader that hardcodes 16 will read a standard 8-byte SDAT out of bounds; one that hardcodes 8 reads
these files' entries half-shifted. `nds_sdat.h` names the derived-stride rule explicitly and the
`nds_sdat` census test must pin both layouts.

**FILE** [M: `container.md` §4.4]: `"FILE"`, u32 size, u32 fileCount (same count as FAT), a 0x0C..0x20
zero pad, then the file bodies at the FAT offsets. File-type census by magic:

| | CT | FF3 | FF4 |
|---|---:|---:|---:|
| FAT file count | 1439 | 393 | 159 |
| `SSEQ` | **474** | **59** | **56** |
| `SBNK` | 470 | 59 | 51 |
| `SWAR` | 471 | 59 | 51 |
| zero-filled / empty slots | 24 | 216 | 1 |

The zero-filled "files" are ordinary-size all-zero blobs (CT 108…109,364 B; FF3 60…1,064 B; FF4 60 B);
the extra INFO records point at them (FF3's 72 dummy bank ids, FF4's 12), and **no song in the sets
reaches one**, so the import ignores them after counting them [M: `bank.md` §1.4].

### 3.3 The sequence / bank / wave-archive census

[M: `sseq.md` §2.3; `bank.md` §2.1; Lead's notes §2]

| | CT | FF3 | FF4 |
|---|---:|---:|---:|
| INFO/SEQ records / valid | 612 / 609 | 59 / 59 | 66 / 56 |
| distinct SSEQ files used | 474 | 59 | 56 |
| BNK records / real SBNK files | 492 / 470 | 131 / 59 (72 dummy) | 63 / 51 (12 dummy) |
| WAR records / real SWAR files | 492 / 471 | 133 / 59 (74 dummy) | 63 / 51 (12 dummy) |
| bank records used by the songs | **69** of 492 | **59** of 59 | **51** of 51 |

The dummy BNK/WAR records point at zero-filled placeholders and carry bank ids no song in the set uses;
they are counted, not parsed. CT reuses 22 SBNK files under two bank ids; FF3's dummy bank ids are
59–130; FF4's are 0, 27, 36, 49–55, 60, 61 [M: `bank.md` §2.1].

### 3.4 SSEQ header and track table

Full detail is §4.1; the layout for the archive parser is [M: `sseq.md` §2.2, §2.4]:

```
SEQ file body (FAT points here): "SSEQ" u16 FEFF u16 0100 u32 fileSize u16 headerSize(0x10)
                                 u16 numBlocks(1) "DATA" u32 chunkSize u32 dataOffset(0x1C)
                                 then sequence data at file+0x1C
data begins with either 0xFE + u16 trackMask + (5-byte 0x93 track entries, one per track except 0)
                  or the single track 0 command stream
track N command stream = commands with 0x93/0x94/0x95 offsets relative to file+0x1C
```

The sequence's default bank is the SEQ record's `bankId`; the import resolves it through the INFO/BANK
archive and the BNK record's four wave-archive ids [C: `nds_sdat.h` `bankFile()`/`waveArchiveFile()`].

### 3.5 SBNK (instrument bank)

Measured layout [M/C: `bank.md` §1.5; matches GBATEK and `NDSInstrSet::parseInstrPointers`]:

```
+0x00 "SBNK"   +0x04 u16 0xFEFF   +0x06 u16 version 0x0100   +0x08 u32 total size
+0x0C u16 0x10   +0x0E u16 1
+0x10 "DATA"     +0x14 u32 (size - 0x10)
+0x18 0x20 reserved (zero)
+0x38 u32 numInstruments
+0x3C numInstruments x 4-byte record { u8 type, u16 offsetAtRecordPlus1, u8 reserved }
      the offset is absolute inside the SBNK file (VGMTrans reads the u32 and shifts; both give the same value)
```

Instrument record bodies, all re-measured [M: `bank.md` §1.5]:

| type | form | layout |
|---|---|---|
| 0x00 | empty | no body; regions name nothing (785 CT slots) |
| 0x01–0x0F | single note | **10 B**: `u16 SWAV, u16 SWAR, u8 Note, u8 Attack, u8 Decay, u8 Sustain, u8 Release, u8 Pan` |
| 0x02 | PSG tone | **10 B**, same size; `byte0 & 7` = duty (8 steps), bytes +1..+3 pad; `Note/ADSR/Pan` at +4..+9 |
| 0x03 | PSG noise | **10 B**, same as tone without a duty meaning (byte 0 measured 0) |
| 0x10 | drum set | **2 + 12·n B**: `u8 lowKey, u8 highKey`, then n = high−low+1 × **12 B** `{u16 (usually 1), u16 SWAV, u16 SWAR, u8 Note, u8 A, u8 D, u8 S, u8 R, u8 Pan}` |
| 0x11 | key split | **8 + 12·n B**: 8 × `u8 keyRangeEnd` (0 = no more), then n × the same 12-byte record (first starts at +8) |

**The `Note` byte is the sample's unity key** — the key that plays the sample at its recorded rate — not a
constant. VGMTrans sets it with `rgn->addUnityKey(readByte(offset))`; measured spreads are 28/69/46
distinct values for CT/FF3/FF4 key-split regions and up to 36 for CT drum regions, so it must be read
[M/C: `bank.md` §2.3]. The PSG forms are the exception: all 18 measured PSG records carry `Note = 60`, and
VGMTrans synthesises them at 440 Hz for key 69 (its own synthesis convention), so the transcode must
reconcile the two explicitly (§3.8).

`program number ⇔ instrument index`: SSEQ `0x81` carries program in bits 0–7 and bank in bits 8–14
(GBATEK); resolving every program all 186 songs use against `bank.instruments[program]` left **0
unresolved**, with the maximum program well inside the bank's slot count [M: `bank.md` §1.5].

### 3.6 SWAR and SWAV

Measured layout [M/C: `bank.md` §1.6; matches GBATEK's DS Sound section]:

```
SWAR: same 0x10-byte main header + "DATA" chunk as SBNK
      +0x38 u32 numWaves
      +0x3C numWaves x u32 wave offset (absolute in the SWAR); first wave starts at 0x3C + 4*numWaves

SWAV record:
      +0x00 u8  waveType     0 = PCM8, 1 = PCM16, 2 = IMA-ADPCM        (measured: 2 only, all 3,258 waves)
      +0x01 u8  loopFlag     0 = one-shot, 1 = looped
      +0x02 u16 rateField    nominal rate in Hz (informational; see the rate law below)
      +0x04 u16 timer        SOUNDxTMR reload: physical rate = 16,756,991 / timer
      +0x06 u16 loopOffset   PNT, in 4-byte words
      +0x08 u32 soundLength  LEN, in 4-byte words
      +0x0C ...              data: for IMA the first word is the 32-bit ADPCM header
                             (initial PCM + step index), then the payload at +0x10
```

**The PNT/LEN law** (the one field the previous fact sheet got wrong). GBATEK's hardware registers:
`SOUNDxPNT` is the loop start counted in 4-byte words; `SOUNDxLEN` is the looped part's length, and in
looped mode the sample is `[PNT words played once][LEN words repeated infinitely]`. Therefore:

```
total words   = loopOffset + soundLength         (uniform across wave types)
loopByteOff   = 4 * loopOffset                   (relative to the SWAV data start, +0x0C)
capsule bytes = 0x0C + 4*(loopOffset + soundLength)      (record start .. next record)
payload bytes = 4*(loopOffset + soundLength) - 4 (IMA only; the header word)
IMA samples   = 1 + 8*(loopOffset + soundLength - 1)
IMA loop sample = 8*loopOffset - 7              (PCM8: 4*loopOffset; PCM16: 2*loopOffset)
loop body     = samples - loop sample
```

Verified on **all 3,258 SWAV records of all three sets, 0 malformed**: the capsule formula matches every
record, the IMA decoded length is `1 + 8·(PNT+LEN−1)`, `payload + 0x10·waves + table` matches each SWAR's
size to the byte, and **all 586/290/290 one-shots have `loopOffset = 1`** (i.e. the loop point is the first
payload word), never 0 [M: `bank.md` §1.6, §2.4]. The IMA loop-seam median jump (as a share of
peak-to-peak) is 0.015/0.029/0.016, which is the sanity check on the `8·loopOffset−7` law: a one-word
error would move the comparison by a quarter period and make the median jump by an order of magnitude
[M: `bank.md` §4.2].

**Rate law.** Use the timer: `R = 16,756,991 / timer` (GBATEK `SOUNDxTMR`; VGMTrans uses exactly this and
ignores the stored Hz field). Measured range over the used samples: CT 12,004…192,609 Hz, FF3
22,020…44,214, FF4 16,364…44,331; the `rateField` agrees within median 2.64/1.90/1.59 cents but **seven CT
samples disagree by 2,366 cents** (timer 190 → 88,194.7 Hz while `rateField` says ≈22,500 Hz); those seven
are used by CT songs and are a listening-check item, not a reason to trust `rateField` [M/C: `bank.md`
§2.5]. The DS's own mixer rate is 32,768 Hz; the sets are not stored at one common rate, so the transcode
decision is per sample.

### 3.7 The bank census

[M: `bank.md` §2; all numbers are from `bank_probe.py` / `census.json`]

| | CT | FF3 | FF4 |
|---|---:|---:|---:|
| SBNK files / BNK records | 470 / 492 | 59 / 131 (72 dummy) | 51 / 63 (12 dummy) |
| instrument slots | 1,848 | 379 | 310 |
| … single-note | 527 | 37 | 0 |
| … drum set (0x10) | **112** | 0 | 0 |
| … key split (0x11) | 416 | 262 | **310** |
| … PSG tone (0x02) / noise (0x03) | 1 / 7 | 8 / 2 | 0 / 0 |
| … empty (type 0) | 785 | 70 | 0 |
| SWAR files / WAR records | 471 / 492 | 59 / 133 | 51 / 63 |
| SWAV records | **1,148** | **1,087** | **1,023** |
| … by wave type | IMA 1,148 | IMA 1,087 | IMA 1,023 |
| … looped / one-shot | 562 / 586 | 797 / 290 | 733 / 290 |
| sample payload bytes | 18,093,712 | 14,466,192 | 14,733,208 |
| decoded PCM samples | 36,188,572 | 28,933,471 | 29,467,439 |

Per-song scope [M: `bank.md` §3.2-3.3]:

| | CT | FF3 | FF4 |
|---|---:|---:|---:|
| songs using a drum set | **51** | 0 | 0 |
| songs using a key split | 67 | 54 | **56** |
| songs using PSG | 1 | 3 | 0 |
| programs per song (min/med/max) | 1 / 9 / 17 | 1 / 5 / 11 | 1 / 6 / 10 |
| distinct samples per song (min/q25/med/q75/max) | 1/8/9/11/16 | 2/11/17/23/40 | 7/13/17/22/30 |
| articulation rows the biggest song needs | 27 | 40 | 30 |
| distinct samples used by ≥1 song | **625** of 1,148 | **985** of 1,087 | **923** of 1,023 |
| highest program used | 26 | 13 | 9 |

The whole 186-song scope is **2,533 distinct samples, all IMA-ADPCM** — one decoder, no PCM8/PCM16 code
path is exercised (the types exist in the spec and must be refused by name rather than mis-decoded if a
future set uses them) [M: `bank.md` §0, §2.4]. PSG is needed by exactly four BGM songs: CT *224 Battle
With Magus* (bank 40, noise), FF3 *50 The Huge Battleship Invincible* (tone 37.5 % + noise), FF3 *56 The
Final Battle -3-* (tones 62.5/50/75/37.5/75 % + noise), FF3 *59 Ending Theme -3-* (tone 50 %) [M:
`bank.md` §3.2].

### 3.8 The transcode to PSX ADPCM

The target model is `play::AkaoArticulation` / `play::AkaoBank`
(`core/include/akseq/play/akao_bank.h`): `spuStart`/`spuLoop` (absolute SPU byte addresses = 16-byte
block addresses), `adsr` + `adsrFields[8]`, `unityKey` (the key that plays the sample at natural rate),
`fineTuneCents`, `drumUnityKey`/`percussionIndex`/`percussionPan`, `storedRateHz`, and
`programMap` (one articulation per program, `program % articulationCount` fallback) [C: `bank.md` §4.0].
The Player plays a voice at `pitch/0x1000 × 44100` source samples a second, so pitch ratio 1.0 = the
sample at its own 44.1 kHz rate; key = unityKey with fineTuneCents 0 = natural rate [C].

**Pipeline per used region** [C: `bank.md` §4.1]:

```
SWAV (IMA-ADPCM, R = 16,756,991/timer)
  -> decode_ima                                -> int16 PCM at R, length 1 + 8*(PNT+LEN-1)
  -> resamplePcm(PCM, R, 44100, loopSample, looped)
  -> encodeSpuAdpcm(PCM44, loopSample44)
  -> one AkaoArticulation row + one program number
```

No sample is ever copied: DS IMA and PSX ADPCM are different block formats, so this is a
decode → resample → re-encode, exactly the FF4/FF5 import path, not a byte copy [C]. The tools already
exist: `chip::spu::decodeBlock`/`play::decodeSpuAdpcm` (16-byte blocks → 28 samples), `encodeSpuAdpcm`
(searches 5 filters × 13 shifts for the lowest error measured through the decoder's own arithmetic,
zero-pads to a whole 28-sample block, rounds the loop start DOWN to a block, flags Loop-Start and
End|Repeat/End|Mute), `resamplePcm` (Blackman-windowed 16-tap sinc, loop-aware, pads to a block, carries
the loop start) [C].

**IMA decode** — the DS IMA variant, quoted from `NDSInstrSet.cpp:403-476` and implemented verbatim by the
probe [M/C: `bank.md` §4.2]:

```
header = u32 at dataStart-4;  pcm = (s16)(header & 0xFFFF);  index = (header >> 16) & 0x7F
out[0] = pcm
for each payload byte b:
    for nib in (b & 0x0F, b >> 4):
        step = AdpcmTable[index]                  # 89-entry table, NDSInstrSet.h:61-69
        diff = step>>3
        if nib & 1: diff += step>>2
        if nib & 2: diff += step>>1
        if nib & 4: diff += step
        if nib & 8: pcm = max(pcm - diff, -0x7FFF)   # nocash clamp (not -0x8000)
        else:       pcm = min(pcm + diff, +0x7FFF)
        index = clamp(index + IndexTable[nib & 7], 0, 88)   # IndexTable = {-1,-1,-1,-1,2,4,6,8}
```

The decode is exact (the games play the same reconstruction); the second lossy step is the PSX re-encode,
whose SNR must be **measured per row** the way the FF4 builder does (`snrDb = 10·log10(Σpcm² /
Σ(decoded−pcm)²)`); `AdpcmStream` itself does not report it [C/U: `bank.md` §4.2].

**Rate and base note** [M/C: `bank.md` §4.3]:

```
R = 16,756,991 / timer                       # physical rate; use it, not rateField
articulation.unityKey       = region.Note    # no shift when resampled to 44.1 kHz
articulation.fineTuneCents += loop correction (§below)
articulation.storedRateHz   = 44100
```

If the native-rate storage option is chosen instead, `storedRateHz = R` and the rate ratio is folded into
unity key/fine tune by `rateTuningShift(R)` exactly as `buildFf5BankForImport`/`buildFf6BankForImport`
do [C]. [U: that the DS driver really uses `(playedKey − Note)` semitones for **every** instrument form;
it is VGMTrans's reading and the only one consistent with 28–69 distinct per-sample Note values. A
listening check of one FF3 key-split song against a 2SF render is the cheap confirmation.]

**Loop mapping and the cents correction.** The DS loop point is arbitrary; a PSX repeat address is a
28-sample block. `encodeSpuAdpcm` floors the loop start and pads the end, so a naive snap has a measured
pitch error that is **not** negligible on this corpus [M: `bank.md` §4.4, `probe6.py`/`probe7.py`]:

| set | n (used looped) | naive snap: median | p90 | max | share >10 cents |
|---|---:|---:|---:|---:|---:|
| CT | 489 | **9.55 c** | 268.3 c | 1005.6 c | 236/489 |
| FF3 | 718 | 3.38 c | 8.98 c | 47.1 c | 56/718 |
| FF4 | 650 | 6.32 c | 49.4 c | 130.5 c | 261/650 |

The FF4/FF5/FF6 exact-loop route (move the storage rate so both ends land on the grid) does **not**
transfer: DS IMA geometry makes `loop_sample = 8·PNT−7` and `total = 8·(PNT+LEN)−7` both ≡ 1 (mod 8), and
`gcd(loop,total) = 1` on 450/489, 602/718, 531/650 of them; only 7/15/16 samples admit a grid-exact
storage rate within ±10 % of the source [M: `bank.md` §4.4]. The law to implement instead:

1. **lengthen the loop body by repeating it** — `chooseLoopRepeats` repeats the body `n` times in the
   source before encoding, choosing the `n` whose `n·body` is closest to a multiple of 28 (the FF4-era
   helper, `akao_bank.cpp:880`; it is namespace-local there, so the Lead either exports it or
   reimplements the ~40-line search);
2. **encode** with `encodeSpuAdpcm(pcm, loopStart = start of the repeated body)` — the encoder's start
   floor is then a harmless phase shift inside a periodic loop, and its tail zero-pad is never played;
3. **fold the residual** into the articulation: `fineTuneCents += 1200·log2(body_ideal/body_enc)` (int;
   ≤0.5 cent left). The model already has this mechanism (`loopPitchCorrectionCents` folded into
   `fineTuneCents` by the FF4 builder; `BrrEncodeResult::loopLengthErrorCents` reports the same quantity
   for BRR) [C].

Measured outcome [M: `bank.md` §4.4]:

| | residual median | p90 | max | >10 c | n chosen (1/2/3/4) | extra bytes |
|---|---:|---:|---:|---:|---|---:|
| CT | **0.84 c** | 6.36 c | 43.3 c | 33/489 | 258/91/66/74 | +496,192 |
| FF3 | **0.70 c** | 1.49 c | 10.4 c | 1/718 | 607/87/18/6 | +423,360 |
| FF4 | **0.69 c** | 3.20 c | 11.4 c | 1/650 | 423/102/61/64 | +577,936 |

The repeats cost 7.5 % / 2.0 % / 2.8 % of the 44.1 kHz budget and remove the pathological cases. The
seam's predictor history is a builder decision: the encoder carries the two-sample history across
blocks, so the loop-start block is encoded with the history of whatever precedes it; the tree's
exact-loop builders encode **one warm-up copy** of the body before the loop start (`akao_bank.cpp:2084-2099`),
which `encodeSpuAdpcm` does not do itself. The DS builder should measure the seam and add the same
warm-up copy when repeats are many (one loop-body of bytes; the difference between a click every loop
and none) [C]. Do **not** retrigger the sample at the loop point (changes every sustained note's
envelope and needs a timer the model lacks), and do **not** insert silence before the loop (a gap inside
the attack) [C: `bank.md` §4.4].

**One-shots.** `loopFlag = 0` → `encodeSpuAdpcm(pcm, -1)`: the final block carries End|Mute and
`spuLoop = spuStart`. Used counts 136/267/273 [M: `bank.md` §4.5].

**PSG synthesis.** Two forms, both with `Note = 60` on every record measured (18 records) [M: `bank.md`
§4.6]:

* **Tone (0x02)** — an 8-step rectangular waveform: duty `N = byte0 & 7`, `HIGH = (N+1)·12.5 %`; the
  frequency is 1/8 of the selected sample frequency. Plan, in the style of `nes_bank.cpp`'s pulse
  synthesis (band-limited, integer loop): one period at 44.1 kHz = **168 samples = 6 PSX blocks**
  (f = 262.5 Hz), `synth[i] = Σ_{h=1..84} a_h·cos(2π·h·i/168) + DC`, `a_h = 2/(hπ)·sin(hπ·duty)`,
  `DC = duty − 0.5`, loop body 168 samples from 0, looped, `unityKey = 60`, `fineTuneCents = −6`
  (261.626 Hz wanted vs 262.5 natural = −5.77 c).
* **Noise (0x03)** — the 15-bit LFSR: `value = 0x7FFF; carry = value & 1; value >>= 1; if carry { out =
  −0x7FFF; value ^= 0x6000 } else out = +0x7FFF`; noise frequency = sample frequency. Plan: one-shot
  28·k samples (k chosen to cover the longest noise note, ~0.7 s at 32767 samples) or a 28·k loop —
  [U] which sounds better; `unityKey = 60`, `fineTuneCents = 0`; the key transposes the noise colour
  the way the DS does.

Duty values actually present: CT `{0}`; FF3 `{0:1, 2:2, 3:1, 4:1, 5:3}` → 12.5 %, 37.5 %, 50 %, 62.5 %,
75 % [M]. Only four songs need PSG, so a first cut may support tone only and leave noise to a named
refusal; both are in scope for the round's stated fidelity bar (§3.9).

**Drums and key splits → rows and program numbers.** The model has **no key-range routing**
(`programMap` selects one articulation per program; a note's key only transposes it). The project's law
is `docs/81-instrument-standard.md` §81.2.3: "KeySplit is the multisample capability. A driver without
multisample support must bake it as program changes" — and the FF8/FF9 importers already do. So
[C: `bank.md` §4.8]:

* **single note** (one region) → one row, `programMap[dsProgram] = row`;
* **key split** → one row **per region actually used**; the sequence converter emits an `0xA1` program
  change whenever the note's key moves to a different region (`[keyRangeEnd[i-1]+1, keyRangeEnd[i]]`,
  `unityKey = region.Note`);
* **drum set** → one row **per kit key used**: `unityKey = region.Note` (the drum's pitch base),
  `drumUnityKey = kitKey` (the note the baked sequence carries), `percussionIndex = k`,
  `programMap[128 + k] = row` — the `buildSongDrumBank` convention (`kFirstDrumProgram = 128`); with
  `drumUnityKey = kitKey` the model plays `2^((kitKey − region.Note)/12)`, which is the DS law. A kit
  that reuses one sample across several keys with one `Note` still needs one row per key (CT's 2-key
  kits ×42, 5-key ×11, …);
* **program budget**: rows needed per song are CT max 27, FF3 max 40, FF4 max 30 — all ≤ 256 one-byte
  `0xA1` operands; the plan reserves 128..255 for the baked region/drum programs, enough for every song
  with margin [M/C]. The SEQ record's `bankId` is the song's bank; measured **no song changes bank**
  [M], so one bank build per song suffices (a future set that switches banks needs per-use bank ids,
  which `NdsProgramUse::bankRecordId` already carries).

**Sample storage and addresses.** The builder banks write `samples` at `spuDest` with
`spuStart = cursor`, 16-byte aligned, `spuLoop = spuStart + loopBlock·16` [C: `bank.md` §4.9]. The DS
transcode does the same: one section per song bank, `spuDest` wherever the app's upload places it,
`sourceBrrBytes = 0` (there is no original PSX/BRR byte count to report); the ARAM meter must use the
**encoded** size for an imported DS song — that is a product decision named in §5.5 [C].

**Envelope fields: a gap the bank builder must name.** Every region carries 4 DS envelope bytes (Attack,
Decay, Sustain, Release, 0..127) + Pan (0..127, 64 = centre). They are **not** the Akao/PSX 8-field
encoding: VGMTrans converts them to seconds through the DS player's 191.95 Hz control-rate law
(`INTR_FREQUENCY = 2728·64/33,513,982 s`, `DECIBEL_SQUARE_TABLE`, `getFallingRate`) and the DS attack is
exponential while PSX ADSR is a shift/step ramp. This tree has `adsrFromFields`/`fieldsFromRegister` but
**no "time in seconds → Akao 8 fields" helper**, so the bank builder needs one (or a first cut that
reuses the SNES importer's conversion if one exists). The row's `adsrFields[8]` + `adsr` are stored and
the sequence can override single fields, so an approximate conversion is visible and fixable [C/U:
`bank.md` §4.7]. The sequence-level `0xD0`–`0xD3` commands (§4.4) override the instrument fields; the
model's ADSR events are the same mechanism, so the import has one law per side and must not mix them.

### 3.9 Sample budget and ARAM

PSX ADPCM is exactly 16 bytes / 28 samples, so a sample costs `ceil(samples/28)·16`; a 44.1 kHz-stored set
costs `44100/R` times the native count before block rounding [M: `bank.md` §4.10]:

| | CT | FF3 | FF4 |
|---|---:|---:|---:|
| all used samples, @native rate | 6,788,928 | 15,273,648 | 15,450,160 |
| all used samples, @44.1 kHz | 6,639,456 (0.98×) | 21,580,672 (1.41×) | 20,903,488 (1.35×) |
| biggest song's bank, @native | 123,984 | 503,248 | 363,888 |
| biggest song's bank, @44.1 kHz | 256,736 | **761,776** | **576,688** |
| songs whose bank fits 512 KiB @native | 71/71 | 59/59 | 56/56 |
| songs whose bank fits 512 KiB @44.1 kHz | **71/71** | **57/59** | **52/56** |

The 512 KiB figure is the PSX SPU's whole sample RAM — what this build's Player actually has. A *song's*
bank is what has to be resident; the per-game used set is 12.7× / 41× / 40× ARAM, so "load the game's
bank" is not an option and the import must be per song (the SNES import path already works that way)
[M]. At 44.1 kHz **six songs of 186 do not fit**: FF3 `58 Ending Theme -2-` 761,776 B, FF3 `05 Victory`
623,792 B, FF4 `121 Fabul` 576,688 B, FF4 `221 Ending Theme 2` 574,048 B, FF4 `220 Ending Theme 1`
561,648 B, FF4 `124 Black-Armored Golbeza` 536,768 B; FF3 `07 Opening Theme` at 518,224 B is the largest
that still fits [M].

**Storage-rate decision.** Two defensible laws [C/U: `bank.md` §4.10]:

* **(A) resample to 44.1 kHz** — `storedRateHz = 44100`, `unityKey = Note`, no rate fold; the FF4/FF5
  import convention. Costs 1.35–1.41× on FF3/FF4 (their samples are 22–33 kHz) but **saves 2 % on CT**
  (its samples are mostly 44.2 kHz).
* **(B) store at the native rate** — no resample; `storedRateHz = R` and the rate ratio folded into
  unity key/fine tune by `rateTuningShift(R)` (the FF6 exact-loop convention). 26–30 % fewer bytes on
  FF3/FF4 and the same audio; the trade-off is that the loop search runs in the native domain and the
  row's `storedRateHz` is no longer 44100.

[D] Start with (A) because it matches the existing FF4/FF5 code path, tests and the "samples are at
44.1 kHz" invariant; keep (B) as the lever if 512 KiB per song must bind — it makes all 186 songs fit.
The expected budget is therefore the @44.1 kHz row of the table above, with the six over-budget songs
reported by name in the import diagnostics rather than silently truncated (the Player's ARAM upload will
refuse or drop the tail — the import must not pretend the song fits).

### 3.10 Open items in the bank plan

* [U] the DS note law (`pitch = 2^((playedKey − Note)/12)` for every instrument form) is VGMTrans's
  reading, not a driver disassembly; a listening check of one FF3 key-split song against a 2SF render is
  the cheap confirmation.
* [U] the seven CT samples with timer 190 (88.19 kHz) vs `rateField` ≈22.5 kHz (a 2,366-cent
  disagreement); they are used — listen before choosing.
* [U] the PSG noise loop policy; [C] the missing "time → Akao ADSR fields" helper.
* [C] the model has no key-range routing — the bake is a product-code decision and the data supports it
  (max 40 rows/song, 256 program values).
* [M] at native-rate storage all 186 songs fit 512 KiB; the six over-budget cases are a policy choice of
  the 44.1 kHz storage option, not a hard limit.

---

## 4. SSEQ effects: the sequence format

### 4.1 The decoder's law

The decoder (`nds_seq.h`, to be implemented in `nds_seq.cpp`) is proven against an independent oracle:
**724/724 sequence records decode cleanly and match VGMTrans's MIDI exports exactly** — note count, track
count, and the full per-track `(tick, key, velocity)` note-on multiset [M: `sseq.md` §0, §7]. The totals
are **2,586 tracks, 272,229 notes, 932,365 decoded events** over 724 records. The command-length table
needed **no guesses for any opcode the corpus uses** (section 4.2's lengths are fixed by the references
and independently confirmed by the oracle — any length error would desynchronise a track and destroy the
match).

The parts the importer cannot get wrong [M, with the oracle as the proof]:

* **PPQN is 48 ticks per quarter note.** One quarter note = 48 ticks; a tick = `60,000,000 / (BPM·48)` µs.
* **Only `0x80 WAIT` advances the track clock** when `0xC7 NOTEWAIT` is off. A note's operand duration is
  its **gate** (when it releases), not time. Every track in all three corpora begins `C7 00`, so the
  corpus never enables notewait; this is also the convention both reference converters implement
  (VGMTrans `if (noteWithDelta) addTime(dur)`; loveemu `if (track.noteWait) absTime += duration`) [M/C].
* **`0xE1` is a two-byte little-endian BPM value**, not a period and not a u8: 150 means 150 BPM. Tempo is
  per-sequence in meaning though it appears in a track stream; the decoder merges every track's tempo
  events into one tick-sorted list, one per tick.
* **A note is `key(0x00..0x7F) + u8 velocity(0..127) + VL gate ticks`.** No tie encoding exists in the
  note byte; tie is `0xC8` and is unused in the corpus.
* **`0x93`/`0x94`/`0x95` offsets are relative to `file + 0x1C`.** With the track-data-start base, tracks
  overlap in 63/46/49 multi-track sequences and the oracle collapses to 3/4/1 matches.
* **Multi-track form:** `0xFE`, then `u16` mask, then one 5-byte `0x93 <track> <u24 offset>` entry per
  track except track 0, whose stream starts immediately after the table. The mask's popcount is
  `1 + entryCount` in every multi-track sequence (CT 87/87, FF3 59/59, FF4 55/55 — zero mismatches).
* **Control flow:** the only jumps are **backward** (1,816 total: 833/510/473) and every one is an
  infinite song loop; no forward jumps and no conditional jumps exist. `0x95 CALL`/`0xFD RETURN` are
  perfectly balanced (16,368 pairs) with **maximum nesting 1**, so a single-level inline expansion is
  sufficient. The decoder stops at the first repeated `(pc, return-stack)` state and records the loop
  window; anything after an infinite loop cannot be heard.
* **`0xFE` as a stream command (ALLOC_TRACK) and in-stream `0x93` (dynamic OPEN_TRACK) never occur**
  (0 uses; `0x93` appears only in the header table). `0xA0`–`0xA2`, the `0xB0`–`0xBD` variable/compare
  family and `0xD6` are also never used.
* **The decoder is total**: a bounds failure, an undefined opcode, an empty return stack or a loop that
  never repeats is reported per track and counted, never thrown. The corpus census must assert those
  counts are zero over all 724 records (undefined opcodes encountered: **0**).

The SSEQ container layout is in §3.4. The sequence data must begin at `dataOffset = 0x1C`; all 724
records in the corpus have that value [M], and [U] a future set with another `dataOffset` would need a
base adjustment (GBATEK says "usually 0x1C").

### 4.2 The command table (0x00–0xFF)

Evidence tags: `GB` GBATEK, `NS` NitroStudio 2, `GS` GotaSequenceLib, `LE` loveemu `sseq2mid`, `VT`
VGMTrans `NDSSeq.cpp`, `SDK` the NITRO-SDK SND reference, `M` measured in the corpus census. `U` =
unresolved (§4.4). Counts are decoded occurrences in **one playback pass** (CALL subroutines expanded,
loops stopped at the first repeated state, header `0x93` entries excluded); `songs` counts records (of
724) containing the opcode. **The last column is the evidence tag read as "[C] from the named references"
followed by "[M]" when the corpus census measured the command** — e.g. `C(GB,NS,GS,LE,VT) M` is "[C] from
GBATEK/NitroStudio/GotaSequenceLib/loveemu/VGMTrans, [M] from this round's census"; `U (conflict)` is
[U]; `M=0` is [M] "measured, zero occurrences". For `0x00`–`0x7F` the table is one compact row; the
per-key counts are in `opcodes.csv` rows 0x00–0x7F.

| op | mnemonic | operands (total bytes) | meaning / law | CT | FF3 | FF4 | songs | model target | tag |
|---|---|---|---|---:|---:|---:|---:|---|---|
| `00`–`7F` | NOTE | `u8 velocity` + VL gate (1 + 1 + VL = 3..6 total) | key = opcode (0..127); gate = P2 ticks. Clock does **not** advance by the gate unless `0xC7` is on. | 151,877 | 53,192 | 67,160 | — (87/85/76 distinct keys) | note bytes `0x00`–`0x83`; velocity baked into `0xA8` (§4.6) | C(GB,NS,GS,LE,VT) M |
| `80` | WAIT | VL ticks (2..5) | advance the track clock by P1 ticks. The only command that advances time when NOTEWAIT is off. | 263,228 | 56,456 | 93,513 | 724 | rest `0x8F`–`0x99` (the written span) | C(GB,NS,GS,LE,VT) M |
| `81` | PRG | VL value (2..5) | program change: `program = P1 & 0x7F`, `bank = (P1 >> 8) & 0x7F`. Bank bits never non-zero in the corpora. | 1,776 | 573 | 535 | 724 | `0xA1` program change | C(GB,GS,LE,VT; NS omits) M |
| `82`–`92` | UNDEFINED | — | no meaning in any reference; never observed. | 0 | 0 | 0 | 0 | reject/stop the track | C(absent in GB,NS,GS,LE,VT) M |
| `93` | OPEN_TRACK | u8 track + u24 offset (5) | start another track at P2 (offset from `file+0x1C`). Header-table form only in the corpus (CT 869, FF3 498, FF4 495 entries); in-stream use = dynamic opening, 0 uses. | 0 | 0 | 0 | 0 | one model `Track` per source track; dynamic form unsupported | C(GB,NS,GS,LE,VT) M header-only |
| `94` | JUMP | u24 target (4) | unconditional jump; all 1,816 are **backward** infinite song loops, no forward jumps. | 833 | 510 | 473 | 219 | inlined; the loop becomes `0xC8`+`0xC9`/`0xCA` (§4.4) | C(GB,NS,GS,LE,VT) M |
| `95` | CALL | u24 target (4) | call subroutine; resumes at RETURN; max nesting 1. | 7,961 | 3,502 | 4,905 | 162 | **inlined** (bounded); no call/return in the model | C(GB,NS,GS,LE,VT) M |
| `96`–`9F` | UNDEFINED | — | never observed. | 0 | 0 | 0 | 0 | reject/stop | C(absent) M |
| `A0` | RANDOM | embedded command (last operand dropped) + s16 min + s16 max | execute the embedded command with its last operand randomised in [min,max]. | 0 | 0 | 0 | 0 | unsupported; one deterministic arm; report (D5) | C(NS,GS,LE,VT) M=0 |
| `A1` | VARIABLE | embedded command + u8 variable | execute the embedded command with its last operand = local variable. | 0 | 0 | 0 | 0 | unsupported; report (D5) | C(NS,GS,LE,VT) M=0 |
| `A2` | IF | embedded command (full) | execute the embedded command only if the track's conditional flag is set (set by `0xB8`–`0xBD`). | 0 | 0 | 0 | 0 | unsupported; report (D5) | C(NS,GS,LE,VT) M=0 |
| `A3`–`AF` | UNDEFINED | — | never observed. | 0 | 0 | 0 | 0 | reject/stop | C(absent) M |
| `B0`–`B6` | variable ops | u8 variable + s16 value (3) | set/add/sub/mul/div/shift/random variable. `0xB5` shift direction undocumented [U6]. | 0 | 0 | 0 | 0 | unsupported; report (D5) | C(NS,GS,LE,VT) M=0 |
| `B7` | UNDEFINED | — | never observed. | 0 | 0 | 0 | 0 | reject/stop | C(absent) M |
| `B8`–`BD` | compare ops | u8 variable + s16 value (3) | set the conditional flag for `0xA2` (eq/ge/gt/le/lt/ne). | 0 | 0 | 0 | 0 | unsupported; report (D5) | C(NS,GS,VT) M=0 |
| `BE`–`BF` | UNDEFINED | — | never observed. | 0 | 0 | 0 | 0 | reject/stop | C(absent) M |
| `C0` | PAN | u8 0..127 | track pan position: 0 hard left, 64 centre, 127 hard right (default 64). Absolute position. The DS law is constant-power (≈ −3 dB centre); the Player's is max-side. | 82,559 | 579 | 13,665 | 719 | `0xAA` identity + approximation line P4 | C(GB,NS,GS,LE,VT,SDK) M |
| `C1` | VOL | u8 0..127 | track volume; the DS scales amplitude as roughly `(v/127)^2` (NitroStudio conversion; the SDK runtime volume is 0.1 dB, −723..0 — a log parameter) [U: exact law L1]. | 53,969 | 6,894 | 536 | 724 | `0xA3` = `round(127·L1(C1)·Lm(C2))` | C(GB,NS,GS,LE,VT,SDK) M, law U |
| `C2` | MAINVOL | u8 0..127 (default 127) | player (song) volume. **Never used.** | 0 | 0 | 0 | 0 | folded into each track's `0xA3` when seen (P3) | C(GB,NS,GS,LE,VT,SDK) M=0 |
| `C3` | TRANSPOSE | s8 semitones (−64..63, default 0) | track transpose. **Never used.** | 0 | 0 | 0 | 0 | `0xC0` identity (pitch state; reached only after B0) | C(GB,NS,GS,VT) M=0 |
| `C4` | PITCHBEND | s8 (−128..127) | track pitch bend: `offset = bend/128 · bendRange` semitones (linear law L2). | 15,429 | 497 | 1,607 | 101 | `0xC0` whole semitones + `0xD8` residual (pair) | C(GB,NS,GS,LE,VT) M |
| `C5` | BENDRANGE | u8 semitones (default 2) | bend range: full-scale bend at 0xC4. Corpus uses 2, 6, 9, 12, 19, 20, 24. | 61 | 2 | 9 | 23 | **consumed** by the bend conversion; report D1 | C(NS,LE,VT) M |
| `C6` | PRIORITY | u8 0..127 (default 64) | note priority for voice stealing. | 2,065 | 1 | 64 | 623 | no model field; report D2 | C(GB,NS,GS,LE,VT,SDK) M |
| `C7` | NOTEWAIT | u8 flag | 1 = a note's gate also advances the clock; 0 = notes are pure gates. Corpus writes **0 only**, once at track start. GBATEK names the same field MONO/POLY [U2]. | 1,478 | 557 | 551 | 724 | decode rule only | C(NS,VT,LE; GB name differs) M |
| `C8` | TIE | u8 flag | tie: new notes change pitch/velocity of the sounding note instead of retriggering. **Never used.** | 0 | 0 | 0 | 0 | SlurOn/SlurOff (`0xCC`/`0xCD`) when seen | C(GB,NS,GS,LE,VT) M=0 |
| `C9` | PORTACTRL | u8 key | portamento control: start key for the next glide. **Never used.** | 0 | 0 | 0 | 0 | no model carrier; report D3 | C(NS,GS,LE,VT) M=0 |
| `CA` | MODDEPTH | u8 0..127 | driver LFO depth. For the default pitch type, 127 = one half-note (SDK). | 1,423 | 46 | 530 | 78 | LFO depth (`0xB5`/`0xB9`/`0xBD`) | C(GB,NS,GS,LE,VT,SDK) M |
| `CB` | MODSPEED | u8 | driver LFO speed; doubling doubles the frequency (SDK: default 16 ≈ 6.4 Hz). | 462 | 42 | 7 | 82 | LFO rate code (`0xB4`/`0xB8`/`0xBC`) | C(GB,NS,GS,LE,VT,SDK) M |
| `CC` | MODTYPE | u8: 0 = pitch, 1 = volume, 2 = pan | LFO destination. Corpus uses all three. | 205 | 42 | 2 | 74 | selects the model family (vibrato/tremolo/pan LFO) | C(GB,NS,GS,LE,VT) M |
| `CD` | MODRANGE | u8 | modulation range (amount around the modulated parameter). Corpus uses 1..3. | 3 | 42 | 7 | 16 | folded into depth; report D6 | C(GB,NS,GS,LE,VT) M |
| `CE` | PORTASW | u8 flag | portamento on/off. **Never used.** | 0 | 0 | 0 | 0 | PortamentoOn/Off (`0xDA`/`0xDB`) when seen | C(GB,NS,GS,LE,VT) M=0 |
| `CF` | PORTATIME | u8 | portamento time. **Never used.** | 0 | 0 | 0 | 0 | `0xDA` speed operand when seen | C(GB,NS,GS,LE,VT) M=0 |
| `D0` | ATTACK | u8 0..127 | envelope attack rate; **127 = fastest (one 5.2 ms step)**. | 0 | 0 | 541 | 56 | `0xAD` = measured-time rate (127→23, 0→66) (§5.6) | C(NS,GS,LE,VT,SDK) M |
| `D1` | DECAY | u8 0..127 | envelope decay rate; **127 = fastest**. | 0 | 0 | 534 | 56 | `0xAE`+`0xAF` chosen as a PAIR against the measured decay time (§5.6) | C(NS,GS,LE,VT,SDK) M |
| `D2` | SUSTAIN | u8 0..127 | envelope sustain **level** (amplitude = `(D2/127)²`); 127 = full. GBATEK's SSEQ page says "sustain rate" — the SDK source stores `envSustain` and uses it as the decay target, so the page's label is the outlier [C(NS,GS,LE,VT,SDK)]. | 0 | 0 | 534 | 56 | `0xAF` = square-level nibble (64→3, 127→15) | C(NS,GS,LE,VT,SDK) M |
| `D3` | RELEASE | u8 0..127 | envelope release rate; **127 = fastest (10.4 ms)**, not longest. | 0 | 0 | 543 | 56 | `0xB2` = shift anchored at the release's **-40 dB** time (110→12, 118→11, 127→5); re-stated after every `0xA1` because the track envelope outlives a DS program change (§5.6, §8.6) | C(NS,GS,LE,VT,SDK) M |
| `D4` | LOOPSTART | u8 count (0 = infinite) | set the track loop start; `0xFC` jumps back here. All 13 corpus uses are operand 0 (infinite). | 13 | 0 | 0 | 4 | `0xC8` LoopStart + the tick/loop point | C(GB,NS,GS,LE,VT) M |
| `D5` | EXPRESSION | u8 0..127 | second (expression) volume; combined percentage = `(VOL/127)^2 · (D5/127)^2` per NitroStudio; MIDI CC11 equivalent. | 750 | 0 | 20,672 | 94 | `0xA8` = `round(127·L2(D5)·L3(velocity))` | C(GB,NS,GS,LE,VT) M |
| `D6` | PRINTVAR | u8 variable | debug print of a local variable. **Never used.** | 0 | 0 | 0 | 0 | dropped (report only if seen) | C(GB,NS,GS,LE,VT) M=0 |
| `D7`–`DF` | UNDEFINED | — | never observed. | 0 | 0 | 0 | 0 | reject/stop | C(absent) M |
| `E0` | MODDELAY | s16 | LFO delay: time before modulation starts (unit undocumented [U8]). | 78 | 41 | 5 | 40 | delay operand of `0xB4`/`0xB8`; dropped on a pan LFO (D7) | C(GB,NS,GS,LE,VT) M |
| `E1` | TEMPO | s16 BPM (LE) | set tempo in BPM directly; valid 1..240; PPQN 48. High byte always 0 in the corpus; CT reaches 240. | 1,087 | 233 | 353 | 724 | `0xE8` period = `clamp(round(BPM·214.998204),1,65535)` | C(GB,NS,GS,LE,VT) M |
| `E2` | UNDEFINED | — | NitroStudio 2's spec lists "Sweep Pitch" here; every other reference and the corpus use `0xE3` [U7]. | 0 | 0 | 0 | 0 | rejected (kept as unknown until a corpus proves it) | U (conflict) |
| `E3` | SWEEPPITCH | s16 amount | pitch sweep amount; unit undocumented ([U8]; FF3 uses 1512). | 0 | 2 | 0 | 1 | none; report D4 | C(GB,GS,LE,VT; NS says 0xE2) M |
| `E4`–`FB` | UNDEFINED | — | never observed (this includes the DSE extensions some other engines use, §7.4 risk). | 0 | 0 | 0 | 0 | reject/stop; report D8 | C(absent in this corpus) M=0 |
| `FC` | LOOPEND | none | loop end: if the `0xD4` count is not exhausted, jump back; 0 = infinite. All 13 corpus uses are infinite. | 13 | 0 | 0 | 4 | `0xC9` LoopUntil or `0xCA` LoopAgain | C(GB,NS,GS,LE,VT) M |
| `FD` | RETURN | none | return from `0x95` CALL. | 7,961 | 3,502 | 4,905 | 162 | inlined with the call | C(GB,NS,GS,LE,VT) M |
| `FE` | ALLOC_TRACK | u16 mask | allocate tracks (bit mask); also the multi-track header marker at data start. Never used as a stream command. | 0 | 0 | 0 | 0 | header handled structurally; in-stream form unsupported | C(NS,GS,LE,VT) M header-only |
| `FF` | END | none | end of track. | 645 | 47 | 78 | 505 | `0xA0` End | C(GB,NS,GS,LE,VT) M |

Rows not listed are undefined in every reference carried by this project: `0x82`–`0x92`, `0x96`–`0x9F`,
`0xA3`–`0xAF`, `0xB7`, `0xBE`–`0xBF`, `0xD7`–`0xDF`, `0xE2`, `0xE4`–`0xFB`. None occurs. **Total
undefined-opcode occurrences in the 724 sequences: 0** — no decoder failure was ever caused by an unknown
command byte [M].

Operand-width rules used by the decoder, all oracle-confirmed [M/C: `sseq.md` §3.2]: note = `2 + VL`
(`VL` = variable-length, 1..4 bytes of big-endian 7-bit groups); `WAIT`/`PRG` = `1 + VL`; `0xC0`–`0xD6`
single u8 (with s8 for `C3`/`C4`); variable/compare ops = `u8 + s16`; `E0`/`E1`/`E3` = s16; `94`/`95` =
u24; `93` = u8 + u24; `FE` = u16; `FC`/`FD`/`FF` = none; `A0`/`A1`/`A2` = embedded command with its last
operand (or all operands) taken from the following bytes [U5: the embedded rule comes only from
NitroStudio 2/GotaSequenceLib and is not exercised by this corpus].

### 4.3 The corpus census

[M: `sseq.md` §5, §7, §8; `census.json`, `sequences.csv`, `opcodes.csv`]

| metric | CT | FF3 | FF4 | total |
|---|---:|---:|---:|---:|
| sequence records | 609 | 59 | 56 | **724** |
| decoded cleanly | 609 | 59 | 56 | 724 |
| tracks | 1,478 | 557 | 551 | **2,586** |
| notes | 151,877 | 53,192 | 67,160 | **272,229** |
| decoded events | 593,876 | 126,760 | 211,729 | **932,365** |
| distinct SEQ files | 474 | 59 | 56 | 589 |
| velocity-0 notes | 0 | 0 | 0 | 0 |
| MIDI oracle: exact note count | 609 | 59 | 56 | 724/724 |
| MIDI oracle: exact per-track note timing | 609 | 59 | 56 | 724/724 |
| MIDI oracle: track-count match | 609 | 59 | 56 | 724/724 |

The table's "sequence records" are **records**, not unique files: CT's 609 records share 474 files
(§2.5), so the three-set total is 724 records over 589 unique files. The oracle comparison is
`midi_oracle.py` reading the VGMTrans exports in `scratch/ds/vgm/{ct,ff3,ff4}`; sequences are matched by
SYMB name, and the exports' names are exactly the SYMB names (724 names, 724 files, no name misses)
[M: `sseq.md` §7]. The oracle's note-count convention is one MIDI note-on per NOTE command plus a note-off
after the gate; velocity is copied through; the exports contain **one pass** per track (loops are not
unrolled in the oracle files), which is why the importer emits one pass and declares the loop
[M: `sseq.md` §7.2].

**Musical facts by game** [M: `sseq.md` §8]:

| | CT | FF3 | FF4 |
|---|---|---|---|
| key range | 22..122 | 12..102 | 5..86 |
| velocity range | 1..127 | 28..127 | 8..127 |
| note gate ticks (min/median/max) | 1 / 11 / 7992 | 1 / 16 / 3071 | 1 / 21 / 1720 |
| distinct BPM values | 97 (46..240) | 71 (55..190) | 96 (32..192) |
| songs that loop, any track | 124 (123 via `0x94`) | 49 | 47 |
| songs with `0xD4`/`0xFC` loops | 4 | 0 | 0 |
| program values used | 25 distinct (0..127) | 13 (1..13) | 10 (0..9) |
| bank bits (8..14) non-zero | never | never | never |

Every sequence sets program at least once; the sequence-level bank field from INFO is therefore the only
bank selector in these sets (and no song changes bank, §3.2). The 0x94 loop fact is per **song**, not per
track: a looping track never reaches `0xFF` in a static pass, so the decoder records `loops`,
`loopStartTick`, `loopEndTick` per track and the song loop point from the outermost one [M].

### 4.4 Semantics and the conversion laws

This subsection states every law the import writes into the model, with its model opcode and evidence
tag. The model encodings themselves are in §6.8; the report ids D1–D8/P1–P11 are §6.6.

**Volume, expression, master volume, velocity.** Model: `0xA3` Volume and `0xA8` Expression (docs/91's
level nodes; `effective level = volume × expression / 127`). The importer keeps four sources — `C1` track
volume, `D5` expression, `C2` master volume (never used) and each note's velocity — and writes:

```
A3(t) = round(127 · Lm(C2) · L1(C1))          emitted when C1 or C2 changes
A8(t) = round(127 · L2(D5) · L3(velocity))    emitted at every note and when D5 changes
```

`L1` is the DS level law (the NitroStudio conversion equation is squared; the SDK runtime volume is a
0.1 dB log parameter; VGMTrans/sseq2mid pass the bytes through unconverted) — **[U] L1**, default
squared, one function, with approximation line P2 and the baked-velocity line P1. `L2`/`L3` are the
expression/velocity shapes and are part of the same [U]. The FF7 corpus itself carries 19k–38k `0xA8`
events per driver (docs/114 §3.3), so baking velocity into `0xA8` is the format's normal density, not
spam [C]. Master volume is folded into `0xA3` when seen, the FF5/FF6 precedent (docs/114 §5) [C/D].

**Pan.** `0xC0` 0..127 with 64 = centre → `0xAA` identity. The **position** is the same parameter on both
sides; the **law** is not — the DS pans constant-power (≈ −3 dB centre), the Player pans by max-side
amplitude (docs/93 §3; `effect_nodes.cpp` panSet explanation). A converted position is the honest carrier
and the stereo image differs: approximation line P4. There is no master-pan command in SSEQ (`0xC2` is
master volume) [C].

**Transpose and pitch bend.** Model: the standing-pitch state pair `0xC0` Transpose + `0xD8` Tuning (the
four typed nodes landed by `f28e180`; §6.4's B0 makes them reachable).

* `0xC3` transpose is s8 semitones, 0 = none; the model's `0xC0` is the same s8 semitone quantity →
  **identity** [C/D]. It is unseen in this corpus, so that path is only exercised by a synthetic test.
* `0xC4` bend is a fraction of the `0xC5` range: **`offsetSemitones = bend × range / 128`**. The law is
  **linear**, settled by the SDK's own unit ("±64 changes the pitch by exactly one half-note",
  `SND_SetTrackPitch`): at range 2, bend/64 semitones. The NitroStudio wiki's squared sentence is rejected
  by the SDK's unit; VGMTrans/sseq2mid agree with linear. [C, L2 settled; U3 is only the ±1 LSB rounding.]
* The model's tuning law: `0xD8` raw is an octave exponent, `2^(raw/128)` = `raw × 0.09375` semitones
  (`akao_effect_map.h:116-131`; the Player reads the same law).
* Emission rule (state machine; `0xC5` default 2 when the track never writes it):

  ```
  on 0xC3: dsTranspose = s8(P1)
  on 0xC5: bendRange = max(P1, 1)
  on 0xC4: bend = s8(P1)
  emit on any change:
    total = dsTranspose + bend*bendRange/128.0        // semitones
    whole = round(total)                              // s8 clamp -128..127
    0xC0 raw[0] = whole                               // TransposeSet
    residual = total - whole                          // (-0.5, 0.5] st
    0xD8 raw[0] = int8(clamp(round(residual*128.0/12.0), -128, 127))   // TuningSet
  ```

  The pair is emitted together because `0xD8` is absolute: skipping a zero-residual event would leave an
  older tuning in force. Quantisation error ≤ 0.5 × 0.09375 st = **4.7 cents**. The pair is a **live**
  pitch state: the Player re-pitches a sounding voice from the cue's frame, so a bend inside a held note
  is heard at the bend's tick. `0xC5` is consumed (the model has no bend-range register) and reported as
  D1. [C/D: `model_opcodes.md` §2; approximation line P5.]
* The four pitch node kinds are **unreachable/undrawn/mis-scaled today** — that is defect B0, §6.4.

**Modulation depth/speed/type/range/delay.** Model: the three existing software-LFO families —
`0xB4`+`0xB5` (vibrato: delay, rate code, form; depth), `0xB8`+`0xB9` (tremolo), `0xBC`+`0xBD` (pan LFO:
rate, form; depth, **no delay operand**). The DS model: `0xCC` type selects the destination (0 = pitch,
1 = volume, 2 = pan; GBATEK; loveemu's `typeStr[] = {"Pitch","Volume","Pan"}`), `0xCA` depth, `0xCB`
speed, `0xCD` range, `0xE0` delay are independent per-track registers. The SDK documents
`rateHz = 0.4 × speed` (default 16 ≈ 6.4 Hz, doubling doubles the frequency) [C: SND_SetTrackModSpeed],
and the depth law only for the default type ("depth 127 is exactly one half-note") [C]. Emission:

```
state: modDepth, modSpeed, modType, modRange, modDelay
on any of 0xCA..0xCD / 0xE0:
  if type changed: emit Off for the previous family (0xB6 / 0xBA / 0xBE) at this tick
  family = 0 -> vibrato (0xB4,0xB5) | 1 -> tremolo (0xB8,0xB9) | 2 -> pan (0xBC,0xBD)
  rateCode = rateCodeForSpeed(modSpeed, form)     // Hz = 0.4*speed, then invert the Player's own
                                                  // lfoRateHzForCode for the chosen form
  depth = depthForType(modDepth, modRange, type)  // L4
  emit arm: 0xB4/0xB8 {delay, rateCode, form} or 0xBC {rateCode, form}
  emit depth: 0xB5/0xB9/0xBD {depth}              // only when the depth changed
```

Form choice: sine-class form **6** (loop length 39) when the target Hz ≤ 6.25, else triangle form **9**
(loop length 16); `code = clamp(round(6.25·39/(Hz·loopLength)), 1, 127)`; speed 16 ≈ code 1 ≈ 6.25 Hz
(SDK 6.4 Hz, −2.3 %) [C/D: L3]. `0xCD` range has no model field (D6); `0xE0` delay with type = pan has
no model field (D7); waveform class is an approximation (P6). **No new node kinds**: the model genuinely
has no type or range field and the project's typing rule is canonical, not provenance (docs/93 §1) [C].

**Portamento `0xCE`/`0xCF` (and dropped control `0xC9`).** Model: `0xDA` PortamentoOn (operand = speed)
and `0xDB` PortamentoOff with the `PortamentoArm/Off` typed nodes. Rule: `0xCE` non-zero → `0xDA` with
the current `0xCF` time (clamped 1..255; 0 → 0x100); `0xCE` zero → `0xDB`; a `0xCF` while on re-emits
`0xDA` with the new speed. `0xCF`'s unit is unmeasured — [U] L6 — used 1:1 in ticks with approximation
line P9. `0xC9` portamento-control source key has no model carrier (the model glides from the previous
sounding key): report D3. Both `0xCE`/`0xCF`/`0xC9` are unseen in this corpus (counts 0), so the path is
only test-covered synthetically [C/D].

**ADSR `0xD0`–`0xD3` — converted BY TIME.** Model: the ADSR tab's field nodes (`0xAD` attack rate,
`0xAE` decay rate, `0xAF` sustain level, `0xB2` release rate; the DS command set has no sustain-rate and no
mode commands, so `0xB0`/`0xB1`/`0xB3`/`0xB7`/`0xBB`/`0xBF` are not emitted). `D0`–`D3` are the **SSEQ
player's own envelope bytes**, not hardware registers: the DS channel registers have no envelope at all
(GBATEK SOUNDxCNT is volume/pan/length only), so the envelope is advanced by the ARM7 sound library once
per interval-timer notification. The law is therefore readable from the SDK itself and was read + measured
in the 2026-10-21 follow-up (the user's "the release cuts a bit sharp"):

* **Step**: `SND_StartIntervalTimer` (NitroSDK `SND_main.c`) sets a periodic alarm of 2728 OS ticks at the
  ARM7 64-prescaled timer (33,513,982/64 Hz), i.e. **5.20954 ms** per envelope step — the same "one cycle"
  the SDAT spec describes for the sequencer.
* **Amplitude domain**: attenuation `0` = full, `-92544` = silence (`723·128`), stored as dB × 128.
* **Attack**: per step `a = -((-a * C) >> 8)`, with `C = 255 - rate` for rate < 109 and the SDK's 19-entry
  `sAttackCoeffTable` ({0,1,5,14,26,38,51,63,73,84,92,100,109,116,123,127,132,137,143}) for 109..127. Rate
  127 has `C = 0`: one step (5.2 ms), not an instant. Rate 0 is an 8.6 s swell. The table was found at
  program-relative `0xF280` in the host ARM7 image, byte-for-byte equal to VGMTrans's independent
  `ATTACK_TIME_TABLE`.
* **Decay / release**: `CalcDecayCoeff(rate)` per step — `127 → 0xFFFF`, `126 → 0x3C00`, `v < 50 → 2v+1`,
  else `0x1E00/(126-v)` — decaying from full scale to the sustain floor (decay) or to silence (release).
  This is a **piecewise curve**, not a linear rate scale: release 110 is a 1,005 ms tail, 127 is 10.4 ms,
  36 is 6.6 s.
* **Cross-check**: VGMTrans's `NDSInstrSet.cpp` independently states the same law — its `INTR_FREQUENCY`
  is `(2728·64)/33,513,982`, its `getFallingRate` is the same piecewise coefficient, its attack loop is the
  same recurrence. Its `DECIBEL_SQUARE_TABLE` is a *clamped* variant (levels 0..8 all ≈ -480) because it
  emits DLS instruments; the SDK source and the host ARM7 image both carry the full table the envelope law
  actually uses (`-32768, -722, -721, -651, ...`), which is what this conversion uses.
* **Sustain**: a LEVEL, and its amplitude is the **square** of the byte: the SDK's `SNDi_DecibelSquareTable`
  holds `400·log10(level/127)` in 0.1 dB units, i.e. amplitude `(level/127)²`. The sustain phase holds that
  level (there is no sustain-rate command — GBATEK's "SUSTAIN RATE" label on `D2` is wrong; the SDK stores
  `envSustain` and uses it as the decay target, and the SBNK record's third envelope byte is the same level).

The conversion therefore lives in `core/include/akseq/codec/nds/nds_envelope.h`, and it is **chosen by
measured time**, not by rate-code position: the DS law gives an intended time for each segment, and the PS1
code is the one whose segment time — measured through this project's own SPU model
(`scratch/nds/lead/psx_env_probe.cpp`, 44.1 kHz, raw output saved beside it) — is the closest ratio. Anchors
[M]:

| DS byte | DS segment | PS1 code | PS1 measured | note |
|---|---|---|---|---|
| attack 127 | 5.2 ms | `0xAD` 23 | 5.0 ms | one step |
| attack 64 | 187.5 ms | `0xAD` 44 | 185.7 ms | |
| attack 0 | 8.6 s | `0xAD` 66 | 8.3 s | |
| decay 127 / sustain 127 | 0 ms | `0xAE` 0, `0xAF` 15 | 0 ms | hold at full |
| decay 0 / sustain 0 | 482 s | `0xAE` 15, `0xAF` 15 | hold | DS decay 0 is a hold (0.2 %/s); the PS1 cannot express it, reported |
| release 118 | 505 ms full-scale, **279 ms to -40 dB** | `0xB2` 11 | 245 ms to -40 dB | |
| release 110 | 1,005 ms full-scale, **556 ms to -40 dB** | `0xB2` 12 | 490 ms to -40 dB | every FF4 track |
| release 100 | 1,636 ms, **905 ms to -40 dB** | `0xB2` 13 | 980 ms to -40 dB | |
| release 64 | 3,923 ms, **2,170 ms to -40 dB** | `0xB2` 14 | 1,960 ms to -40 dB | |
| release 36 | 6.6 s, **3.65 s to -40 dB** | `0xB2` 15 | 3,920 ms to -40 dB | FF4's slowest use |
| release 0 | 482 s, **267 s to -40 dB** | `0xB2` 21 | 251 s to -40 dB | |
| sustain 64 | amplitude 25 % | `0xAF` 3 | 25 % | square level |
| sustain 127 | full | `0xAF` 15 | full | |

**The release is anchored at -40 dB, not at "Off"** (the user's second follow-up, 2026-10-21: "the
release is just a bit too long"). The DS envelope runs linearly in dB over its whole 72.3 dB range, so its
-40 dB point is at 40/72.3 = 55% of its full-scale time. The PS1 release does not: it reaches -40 dB at
97% of its Off time (shift 13: -20 dB at 713 ms, -40 dB at 980 ms, Off at 1010 ms), because the last
20 dB of its exponential ramp pass in a few tens of ms. Mapping DS full-scale times onto PS1 Off times
therefore made every audible tail 1.4-1.8x too long (release 110: 980 ms to -40 dB where the DS takes
556 ms); anchoring both sides at -40 dB lands it at 490 ms and keeps the worst time ratio over all 128
release bytes at **1.41x**. The second measured table is `kPsxReleaseShiftDb40Ms` in
`nds_envelope.h` (`scratch/nds/lead/psx_release_db_probe.cpp` produced it); the Off-time table is kept
beside it as the record.

**The first version of this section got it wrong**, and it is kept here as the record: it mapped the code
positions linearly (`0xAD = 127-D0`, `0xAE = (127-D1)·15/127`, `0xB2 = (127-D3)·31/127`) and argued that
"the curves differ, only the order is preserved". That is not an approximation of this envelope, it is a
different envelope: for the FF4 corpus's release bytes (100..124) the linear map lands on PS1 shifts 1..4,
which this project's SPU model measures at 1.5..5.4 ms, while the DS's own law gives 0.4..1.6 s. That is a
~190x error at the release byte every FF4 track uses, and it is exactly the audible click the user
reported. The old text also said `D2` "is not inverted" — true, but beside the point: what matters is that
it is a square level, and that the decay rate and this level are one pair because the decay time depends on
the level it stops at.

What remains approximate, and is reported: a DS decay slower than the PS1's slowest field (3.3 s) is a
**hold at full** when it would take more than 4× that (the DS decay byte 0 is a hold; `stats.adsrSaturated`
counts these); a genuinely slow decay between 3.3 s and 13.2 s takes the slowest field and the real sustain
floor; and the release is matched at ONE dB point (-40 dB), so the last few dB of a tail taper slightly
faster than the DS's linear ramp (worst time ratio over all 128 release bytes: 1.41x — the anchor choice is
what the user's "a bit too long" report changed). Release width is still a trap: the model event's operand
is a 7-bit byte but the SPU field is 5 bits (`releaseRate & 0x1F`), so the conversion writes 0..31; 32..127
would alias (32 → 0, an instantaneous release) [C]. FF4 is the **only** corpus user of `D0`–`D3` (all 56
songs, ~540 events each), so this path is exercised by real data exactly once in the three sets — and it is
the set the user heard.

**A track envelope outlives a program change — the importer has to say so.** The DS keeps `0xD0`–`0xD3` as
TRACK state: `SND_SetTrackParam` survives `SND_SetTrackProgram`, and at note-on the driver applies the
instrument's own envelope first and then the track's overrides
(`SND_ExChannelMain`/`TrackPlayNote`). The model Player does the opposite: a `0xA1` cue **resets the track's
envelope to the new articulation's fields** (`player.cpp`, `CueKind::Program`: "A program change resets the
track's envelope to the new articulation's own fields"). NDS key-split and drum songs change program PER NOTE
(one `0xA1` per resolved `(program, key)` pair, §5.3), so without a correction every such note fell back to
the BANK articulation's release byte — for FF4 a 10.4 ms click — while notes whose track kept the sequence
envelope rang for the intended 0.4–1.6 s. That is precisely the user's "some notes getting hard cut instead
of using the release; if it's the same instrument I would assume it would use the same release". The
importer therefore re-states the sequence's envelope (the fields it has actually seen) immediately after
every `0xA1` it emits (`emitTrackEnvelope` in `nds_import.cpp`; counted as `stats.adsrRepushes`). FF4's
first song issues 752 such program changes, all 752 re-stated. The Player's within-frame cue order
(Program → Adsr → NoteOn) is what makes the restatement land before the note starts.

**Tempo `0xE1`.** The model's tempo operand is a period: `BPM = period/214.998204` (`akao_effect_map.h:98-114`;
`player.cpp:447-503`). So:

```
period = clamp(round(BPM * 214.998204), 1, 65535)
```

and the event is emitted at the `0xE1` tick (the Player accepts every tempo event; its plausibility window
is 20..400 BPM). The FF9 map rescales `0xE8` → `FE 00` (`akao_effect_map.cpp:552-566`; export class
`converted`), so an FF9 export applies its own divisor again: approximation line P8. The Tempo tab's range
strip shows the **running driver's** range, which for an NDS session is the model's 16-bit period ceiling
(20.0–304.8 BPM), not the DS operand's 1..240 — a decision recorded in `core/src/edit/tempo_range.cpp`
(the editor never edits the source operand) [C/D]. Emit one `0xE8` per distinct tempo change and dedupe
same-tick duplicates, so the tab draws one curve [D].

**Loops `0xD4`/`0xFC` and backward `0x94`.** Model: `0xC8` LoopStart (no operand), `0xC9` LoopUntil
(operand = number of **passes**; 0 means 256) or `0xCA` LoopAgain (infinite); `Track::loopPoint`/
`loopEnd` are event byte offsets (`akao_seq.h:143-157`). Representation, following the SNTP/Sony PSX
import precedent:

* DS `0xD4` P1 = number of **repeats** (0 = infinite); the model operand counts **passes** →
  `C9 operand = P1 + 1`; `P1 = 0` → `0xCA`; `P1 = 255` → operand 0 (which the model reads as 256);
* for every `0xD4`..`0xFC` region insert `0xC8` at the `0xD4` tick and `0xC9`/`0xCA` at the `0xFC` tick;
  for the outermost **infinite** loop set `track.loopPoint = first body event offset`,
  `track.loopEnd = closer offset`, `track.loops = true`;
* a backward `0x94` that closes the song becomes the same pair: `0xC8` at the jump target tick and
  `0xCA` at the jump's tick (all corpus jumps are infinite);
* nested regions: the DS driver keeps one loop point per track; a re-`0xD4` inside a loop is a sequential
  region in the model; unknown/odd counts are clamped and counted.

`0xD4`/`0xFC` is used by exactly 4 CT songs (`BGM_05`, `BGM_2F`, `BGM_40`, `BGM_52`; `BGM_40` uses only
this mechanism — 8 per-track loops, no jumps); all 13 operands are 0. [M: `sseq.md` §8.4; C/D: L7; the
count bridge is [C] from sseq2mid's decrement-per-loop-end and `timeline_expand.cpp:67-69`.]

**Notewait `0xC7`.** A decode rule, not a model event: when on, a note's gate advances the clock as well.
The corpus always writes 0 at track start, so the two candidate defaults (NitroStudio says on; VGMTrans
starts off) make **no difference here** — [U] L8; decode with the corpus's own value and record the mode
per track, and for a future file without `0xC7`, use the documented default (on) with a diagnostic.

**Tie `0xC8`.** Model: Slur switch `0xCC` (on) / `0xCD` (off) at the command's tick; DS tie mode means new
notes change pitch/velocity of the sounding note instead of retriggering, which is exactly the model's
Slur semantics (docs/114 §2; the Player retunes the sounding voice). **Unused in this corpus** — [U4] the
DS tie's exact behaviour — so the mapping is specified but only synthetic-test-covered; approximation
line P10.

**Priority `0xC6`.** No model field (voice allocation is a target decision, docs/114 §5). Report D2.
CT uses it in 607/609 songs (2,065 events; mostly 100); VGMTrans logs it but does not convert it.

**Open/allocate track (`0x93` header / `0xFE` header).** Container setup, not an effect: one model Track
per source track, `OneToOne` (the SSEQ track table is the channel assignment, §5.2). In-stream `0x93`
(dynamic opening) and stream `0xFE` never occur; if a future file uses them, report and stop the track
(same sentence shape as D8's call/return sibling) [C/D].

**Variables, random, conditionals (`0xA0`–`0xA2`, `0xB0`–`0xBD`, `0xD6`).** The model has no variable or
conditional opcode. The decoder follows one deterministic arm; the importer counts every such command and
reports D5. Zero occurrences in this corpus, so no material is lost — the path exists so a different DS
game fails by name rather than desynchronising.

**Sweep pitch `0xE3`.** No model opcode: the operand's law is unestablished (VGMTrans skips it, sseq2mid
maps it to an unrelated MIDI delay control, GotaSequenceLib types it s16 only), so representing it would
require guessing. Report D4. Two FF3 occurrences, one song.

**End `0xFF`.** `0xA0` End; the model's timeline ends there.

### 4.5 The DS hardware: no reverb, no hardware LFO

**No reverb/echo unit and no per-track send.** GBATEK's DS sound-channel registers have no effect send
and no reverb/echo register family (the only chip-wide effect register family is absent from SSEQ); the
"reverb-like" thing in the NDS sound hardware is nothing. Therefore an NDS song is **dry**, and the import
must say so rather than borrow an effect the source did not have [C/U: `effects_plan.md` §6.7; this is the
research verdict, not an inference from a missing command].

What the import sets [C/D: `effects_plan.md` §6.7.1]:

| field / event | value | why |
|---|---|---|
| `Sequence::reverbType` | **0** | the model's one song-level reverb field; 0 means "no preset" (`reverbPresetForType(0)` returns null; the Player configures no reverb unit) |
| `0xC2`/`0xC3` per-track send | **none emitted** | the Player enables reverb only when some track's `0xC2` sets its send; with no events playback is dry whatever the preset |
| `0xEA`/`0xEB` depth / depth fade | **none emitted** | a depth with no send is inaudible and would make the rack row claim the track uses reverb |
| `Sequence::snesEcho.present` | stays false | the S-DSP echo path is for SNES sources |

Report line **P11** (always once): "reverb: the NDS driver has no reverb unit or per-track send, so the
song is imported dry (reverb preset 0; no 0xC2/0xC3/0xEA events). Choose a PSX reverb preset in the Songs
tab's Reverb row; nothing sounds until a track's send can be switched on, which this build has no way to
do yet." (§6.7 has the full sentence and the UI path.)

**The Song Info tab already has the avenue** the user asked for: the "DSP Reverb" card with its `Reverb
Preset` row and `Configure…` button opens `ReverbDialog` (PSX presets 1–6, undoable, written to
`reverbType`; the row reads `None (Bypassed) • Configure...` while `reverbType = 0`). Choosing a preset
today changes `reverbType` (playback setup and the exported header) but is **inaudible** on an NDS
import, because no track has a send. That is the user's own "we don't have an avenue for turning on reverb
channels yet but that will come later": the avenue is the send `0xC2`/`0xC3`, not the preset. The later
round can reuse the NES import's `reverbType` + `reverbOnAllTracks` option seam without a new dialog.
[C: `ui/song_panel.cpp`, `ui/reverb_dialog.h`, `ui/shell.cpp` — quoted in `effects_plan.md` §6.7.2.]

**Export behaviour.** The FF9 writer (default target) writes the model's 0 as **Hall (4)** because the V3
header needs a template (`builtin_outputs.cpp:263`: `reverbType == 0 ? 4 : reverbType`); the exported song
is nevertheless dry because it carries no send. The FF7 writer would write the header byte as stored (0).
A later round that writes `0xC2` sends makes both the preset and the export audible; nothing in this plan
blocks it. [C: `effects_plan.md` §6.7.3.]

**No hardware LFO; modulation is driver software.** The DS channel registers have no LFO. `0xCA`–`0xCD`
and `0xE0` are the ARM7 driver's software LFO registers, which is why the research treats the rate/depth
laws as driver laws (SDK: 0.4 Hz per speed unit; depth 127 = a half-note for the default type) and why
the import carries modulation as the model's **software LFO family** (`0xB4`–`0xB6`, `0xB8`–`0xBA`,
`0xBC`–`0xBE`) — the same class of mechanism, so the approximation is a rate/depth conversion, not an
architecture change. The waveform/phase are unmeasured and approximated (P6) [C/U: L3, L4].

### 4.6 Velocity, and why it is baked

SSEQ notes carry a **u8 velocity 0..127** (measured ranges: CT 1..127, FF3 28..127, FF4 8..127; there
are **no velocity-0 notes** in any corpus, and a note ends at its gate, not at a velocity-0 note-off)
[M: `sseq.md` §8.2]. The AKAO model has **no per-note velocity**: per-note velocity in this project is a
editor extension (`NoteVelocities`, render-only), not an AKAO feature — docs/114 §5 and docs/93 §1 both
record it, and docs/114 §4.1 lists velocity as deliberately not a node [C].

The import therefore **bakes velocity into `0xA8` Expression at every note** (the same law as `D5`):
`A8 = round(127·L2(D5)·L3(velocity))`, emitted at the note's span start and whenever `D5` changes, with
the count reported as P1 ("baked N note velocities into 0xA8 expression events: the AKAO model has no
per-note velocity (docs/114 section 5)"). The alternatives are worse: a Velocity tab node would display a
field the export cannot carry (docs/93 §1's canonical-typing rule), and an instrument-only velocity map
would lose the within-song dynamics the source actually has. The model's density precedent is the FF7
corpus itself (tens of thousands of `0xA8` events, docs/114 §3.3) [C/D].

### 4.7 What the sequence implementation must not get wrong

1. **Clock law.** Time advances on WAIT only (unless NOTEWAIT); a note's operand is a gate. Advancing
   time by each note's duration would destroy every tick in the song and is the single most expensive
   timing mistake available here.
2. **Offset base `0x1C`.** Use `file + 0x1C`, not the track-data start.
3. **Tempo is BPM, not a period.** Converting directly to a period with the model's divisor is right;
   copying the BPM into the model's `0xE8` operand would make a 120 BPM song play at ~0.56 BPM.
4. **Loop count +1.** DS counts repeats, the model counts passes.
5. **Call expansion is bounded and single-level in this corpus, but must be bounded generally** (a
   recursive call is a real file; report, do not hang).
6. **ADSR is converted by time, not by rate-code position.** The DS envelope is the SSEQ player's own
   software envelope (5.2095 ms step, piecewise decay law, square sustain level); the PS1 fields are chosen
   against this project's MEASURED segment times. A linear code inversion produces a different envelope
   (a 5 ms click where the DS has a 1 s release). Release is written 0..31; see §5.6 and §8.6.
7. **No reverb sends.** Emitting a preset or a `0xEA` depth without a send creates a rack row that
   cannot sound and an export claim the source never made.
8. **CALL/JUMP are not emitted as model events.** They are inlined; the model has no call/return and no
   forward branch.
9. **The decoder must be total**: report unknown bytes with their width and stop that track rather than
   desynchronising the rest (VGMTrans's own behaviour); the corpus test asserts 0 undefined bytes over
   the 724 records.

---

## 5. Channels and mapping

### 5.1 From 16 DS channels to model tracks and PSX voices

The DS's ARM7 sound hardware has **16 channels**; an SSEQ's track table assigns them (the track number is
the channel, §5.2). The import shapes the model as one Track per source track (`OneToOne` allocation in the
registry rows), which the model can hold: the FF7-shaped model has `kMaxModelTracks = 32` and the PSX SPU
has **24 voices** (`core/include/akseq/codec/akao/akao_seq.h:50`). A DS song cannot sound more than 16
channels at once, so 16 tracks < 24 voices: no track merge is needed, and the FF9 target's 32-track model
holds every song whole. A merge option exists in `NdsImportOptions` (`mergeEmptyTracks`) for tidiness only
— the DS track count never forces it.

Measured track counts [M: `sseq.md` §8.1; `sequences.csv`]:

| | CT | FF3 | FF4 |
|---|---|---|---|
| tracks/song, all (min / median / max, mean) | 1 / 1 / 16 (mean 2) | 2 / 10 / 14 (mean 9) | 1 / 10 / 15 (mean 10) |
| tracks/song, BGM only (min / median / max, mean) | 1 / **11** / 16 (mean 10) | 2 / 10 / 14 (mean 9) | 1 / 10 / **15** (mean 10) |
| tracks/song, CT SE only | 1 / 1 / 1 | — | — |
| notes/song, BGM (min / median / max, mean) | 1 / 1363 / 6910 (1560) | 2 / 664 / 6849 (902) | 18 / 897 / 7470 (1199) |
| single-track sequences | **522** (512 SE + 10 short BGM) | 0 | **1** (`Cry2`) |
| max tracks, and how many songs | 16, 3 songs | 14, 3 songs | 15, 3 songs |

CT's median is 11 **within the BGMs**; the 522 single-track sequences are the 512 SE records plus ten
short BGM cues, so the all-songs median is 1 and is misleading. FF3 is all multi-track. For the displayed
Song List and the import report, quote the BGM figures separately from the SE figures [D].

Track-count histograms [M: `sseq.md` §8.1]:

```
CT:  1:522  2:5  3:3  4:1  5:2  6:3  8:6  9:4  10:8  11:7  12:8  13:9  14:17  15:11  16:3
FF3: 2:4  4:4  5:2  6:1  7:6  8:5  9:4  10:5  11:8  12:2  13:15  14:3
FF4: 1:1  2:2  6:3  7:6  8:4  9:4  10:12  11:6  12:9  13:5  14:1  15:3
```

### 5.2 The fixed track table (no dynamic allocation in this corpus)

Measured [M: `sseq.md` §2.4-2.5, §8.6]:

* header `0x93` track-table entries: **CT 869, FF3 498, FF4 495**; in-stream (dynamic) `0x93`: **0**;
  stream `0xFE` ALLOC_TRACK: **0**;
* the multi-track form is `0xFE` + u16 mask + one 5-byte `0x93` entry per track except track 0; the mask
  popcount equals `1 + entryCount` in every multi-track sequence (CT 87/87, FF3 59/59, FF4 55/55);
* no track is opened or allocated mid-stream, so the assignment is **static for the song**: track N is
  hardware channel N, and the model can mirror that 1:1. This is why the registry rows say
  `ChannelAllocation::OneToOne` [C: `core/include/akseq/config/driver.h:483-490`].

`0xC6 PRIORITY` is not a channel-allocation command in this model: the DS player uses it for voice
stealing inside its 16 channels, and the model's allocation is the target's decision (docs/114 §5), so it
is carried as a counted drop (D2), not as `ChannelAllocation` state. A DS song's declared player priority
(`INFO/SEQ +8`/`+9` fields) is likewise not a per-track model field; the import reads it for diagnostics
only [C].

### 5.3 Drums, key splits and PSG

Measured [M: `bank.md` §2-3]:

| | CT | FF3 | FF4 |
|---|---:|---:|---:|
| songs using a drum set | **51 of 71** | 0 | 0 |
| drum kits in the banks | 112 | 0 | 0 |
| songs using a key split | 67 | 54 | **56** |
| songs using PSG | 1 | 3 | 0 |
| articulation rows needed by the biggest song | 27 | 40 | 30 |

The model has no key-range routing, so §3.8's bake applies: one articulation per used region and an `0xA1`
program change whenever the sounding region changes; drum sets become one row per kit key at program
`128 + k` with `drumUnityKey = kitKey` (the `buildSongDrumBank` convention, `kFirstDrumProgram = 128`,
`core/src/play/song_drum_bank.cpp:40-42`) [C]. Consequences the importer must handle:

* **CT is the drum-heavy set**: 51 songs need the percussion bake or their drum parts play silence/wrong
  pitches; the kits are small (2–5 keys dominate, up to 29), and a region may reuse one sample across
  several keys with one `Note`, so rows are per **key**, not per sample.
* **Key splits are the critical path**: 177 of 186 songs use one (CT 67, FF3 54, FF4 56); the same bake
  machine handles drums and key splits. Program budget: max 40 rows/song, all ≤ 256 one-byte `0xA1`
  operands, with 128..255 reserved for baked programs [M/C].
* **PSG is four songs**: if it is skipped, those songs are audibly incomplete; tone is the first cut,
  noise is a named refusal until §3.8's policy is settled [D].
* The SEQ record's `bankId` resolves through INFO/BNK to the SBNK and its four wave-archive ids; the
  import's per-song bank build takes the union of (bank, program, key) the sequence actually sounds and
  transcodes only those samples (§3.9's budget assumes that per-song scope) [C: `nds_bank.h:76-85`].

### 5.4 Target decision: FF9 by default; what FF7 would cost; why not SNES

**Decision [D/C]:** every NDS source row targets **FF9 (`VERSION_3_2`)** by default. The registry already
does this: `config::kSourceOutputTargets` names `ctds`/`ff3ds`/`ff4ds` → `ff9`
(`core/include/akseq/config/driver.h:647-649`), with the same reasoning as the Sony/TOSE/XG source-only
rows above it: the imported song is the FF7-shaped model from the moment it lands, and the user's stated
conversion default is FF9. The test `tests/driver_registry.cpp` asserts all three (`:113-116`).

**What FF7 would cost** if the user forces it (`--output-driver ff7`):

* FF7's `VERSION_1_0` model has a **24-track format limit** (`kMaxTracks = 24`, the 24-bit mask,
  docs/86 §3.1) and the FF7 encoder refuses a track count above it rather than truncating; a DS song has
  at most 16 tracks, so the ceiling is not reached here — this is a non-cost for this corpus, but it is
  the structural reason the default is not FF7 for wider sources [C: docs/86 §3.1/§6].
* FF7's instrument rows are the **single-sample** side of `docs/81` §81.2.3: KeySplit is `BAKED 0xA1
  ProgramChange per region` on FF7, while FF8/FF9 store native region lists. The DS import already bakes
  key splits into program changes because **the model itself** has no key-range routing, so the bake is
  not extra loss for FF7 — but the exported FF7 bank is a single-sample-per-program bank, and a later
  re-import of that export cannot reconstruct the original regions. On FF9 the converted bank can be
  native multisample rows (§3.8), so FF9 is the target that keeps the most of what the transcode
  measured.
* The FF7 target also carries the project's `0xA5` octave state requirement for converted sources (the XG
  round recorded this in docs/119); the DS importer emits no octave command, so it would rely on the
  shared conversion path deriving it — an extra dependency the default target avoids.
* No reverb difference: with no sends either target is silent on reverb; the FF7 writer writes the
  header byte as stored (0), the FF9 writer substitutes its template (§4.5).

**Why not a SNES target (ff4/ff5/ff6 or ct).** The SNES S-DSP has **8 voices** and 64 KiB of ARAM. A DS
song has up to 16 fixed channels and its transcode is PSX ADPCM; a SNES export would need track merging
(16→8), a full PSX-ADPCM→BRR transcode, and its own echo/reverb substitutes — the exact loss classes
docs/121's universal-hub plan lists for "PS1 → SNES" (`docs/120-universal-hub-project-and-batch-plan.md`
§C's loss ledger row: "24→8 voices, PSX ADPCM→BRR, reverb→echo (preset/tail mapping), LFO grid, key
splits flattened"). The model permits it in principle; the round's fidelity bar does not, and the DS
source rows are `Current` sources with no SNES writer of their own. [C/D.]

### 5.5 The ARAM pane label

**A DS has no sound RAM of its own.** A DS voice streams a wave from the game's SDAT in main memory and
the hardware resamples it; there is no sample-RAM limit to report on the source side. But this build
**transcodes** the used samples into a PlayStation-ADPCM bank, and the Player uploads that bank into the
PSX SPU's 512 KiB ARAM. So the bytes the ARAM pane draws for an NDS song **are PlayStation bytes**, and
the pane's label must name the budget being drawn (PSX), not the console the song came from.

The decision is already implemented [C]:

* the three NDS registry rows carry `{16 channels, 512 KiB, 16 maxTracks}` —
  `core/include/akseq/config/driver.h:483-490` — with a comment explaining that the budget is the
  **playback** budget the pane is a picture of, while the source's SDAT sample bytes are reported by the
  import's diagnostics instead;
* `driverChipLabel` derives the label **from the budget**, not from an id list: `aramBytes >= 512 KiB` →
  `"PSX"` (`core/include/akseq/config/driver.h:520-522`), so a DS row cannot disagree with the numbers it
  shows;
* `tests/driver_registry.cpp` pins exactly this: the label set is exactly two strings, and **eleven**
  drivers take the PSX label (FF7/8/9 + the four non-AKAO sources + `xgpsx` + the three NDS rows),
  with the measured reason in the comment ("a DS has NO sound RAM … the bytes the pane draws for a DS
  song ARE PlayStation bytes") [C: `:179-190`].

The **source-side** budget is still reported, in the import diagnostics: SDAT sample bytes and the
transcoded PSX bytes are separate facts, and the ARAM meter uses the **encoded** size for an imported DS
song (§3.9). The album/import report should state both numbers so a reader can see the 1.35–1.41×
transcode growth and the six songs that exceed 512 KiB at 44.1 kHz [D].

What the pane does **not** do: it does not show a DS "sound RAM" figure (there is none) and does not
invent a third chip label (`tests/driver_registry.cpp:187-190` asserts only two labels exist).

---

## 6. Effect-lane and typed-node plan

This section is the target-side half: for every SSEQ control the import carries, where it lands in the
effect rack (`edit::EffectKind` tabs + typed nodes) and in the FF7-shaped model the Player plays and the
FF9 writer exports. It condenses `scratch/nds/research/effects/effects_plan.md` §6 and
`model_opcodes.md`; the plan's "docs/121" is this document.

### 6.1 The four cases and the measured verdict

The question for each control is which of four cases it is:

* **(a)** already represented by an existing tab / typed node / model opcode;
* **(b)** needs new typed nodes on an existing tab;
* **(c)** needs a new `EffectKind` tab;
* **(d)** reported (dropped or folded) rather than modelled, with an exact diagnostic sentence.

A fifth bucket, **n/e** (not an effect), covers note/timing/instrument/control-flow data consumed by the
decoder with no rack surface. The plan's verdict, measured against the corpus census of §4.3:

| case | count | what |
|---|---:|---|
| (a) already represented | **12** | volume, expression, master volume, pan, transpose, pitch bend (+bend range consumed), modulation (depth/speed/type/range/delay), portamento on/off/time, ADSR rates, tie, tempo, per-note velocity |
| (b) new typed nodes on an existing tab | **1 item, 0 new node kinds** | **B0**: the four Pitch-tab kinds (`TransposeSet`/`TransposeAdd`/`TuningSet`/`TuningAdd`, landed by `f28e180`) exist but cannot be reached or drawn for a track whose only pitch content is the standing state — exactly what an NDS import emits for `0xC3`/`0xC4` |
| (c) new `EffectKind` tab | **0** | every DS effect family maps onto an existing tab (§6.5) |
| (d) reported / dropped | **8** | bend range, priority, portamento control, sweep pitch, variables/random/conditional, modulation range, pan-LFO delay, unknown command bytes |
| n/e | 8 | notes/rests, program change/bank, open/allocate track, jump, call/return, loop start/end, notewait, end |

**No new `EffectKind`, no new `EffectNodeKind` and no new locale keys are needed.** The only locale work
is **two amended explanation strings** (en+ja) that currently name only Xenogears for the standing-pitch
nodes (§6.9, `locale_keys.md`).

### 6.2 Classification of every SSEQ effect control

Counts are the corpus totals of §4.3. The model carrier column is the opcode the import writes; the rack
column is the existing tab and typed node that reads it.

| SSEQ command | operands | case | model carrier | rack tab / node | note |
|---|---|---|---|---|---|
| note `0x00`–`0x7F` | velocity + gate | **(a)** velocity; n/e pitch/time | velocity baked into `0xA8` | Volume → ExpressionSet (docs/91) | velocity is the model's expression bake (§4.6); duration is a note span |
| rest `0x80` | gate | n/e | rest `0x8F`–`0x99` | — | advances the clock |
| program `0x81` | program+bank | n/e | `0xA1` | — | instrument data; bank identity is import metadata |
| open track `0x93` / alloc `0xFE` | track+offset / mask | n/e | one Track per DS track | — | container/multi-track setup (§5.2) |
| jump `0x94` | u24 | n/e | inlined; the song loop becomes `0xC8`/`0xC9`/`0xCA` | Main/timeline | §4.4 |
| call `0x95` / return `0xFD` | u24 / — | n/e | inlined (bounded) | — | no call/return in the model |
| random/variable/if `0xA0`–`0xA2`, var ops `0xB0`–`0xBD`, print `0xD6` | mixed | **(d) D5** | none | — | zero corpus usage; one deterministic arm |
| pan `0xC0` | u8 0..127 | **(a)** | `0xAA` identity | Pan → PanSet | DS law constant-power vs Player max-side → P4 |
| volume `0xC1` | u8 | **(a)** | `0xA3` = law(C1·C2) | Volume → VolumeSet | L1 [U]; P2 |
| master volume `0xC2` | u8 | **(a)** | folded into `0xA3` | Volume → VolumeSet | P3; zero corpus usage |
| transpose `0xC3` | s8 | **(a)** | `0xC0` identity | Pitch → TransposeSet | state; reached only after B0 |
| pitch bend `0xC4` | s8 | **(a)** | `0xC0` + `0xD8` pair | Pitch → TransposeSet + TuningSet | L2 linear; P5 |
| bend range `0xC5` | u8 | **(d) D1** | consumed by the bend | — | no bend-range register |
| priority `0xC6` | u8 | **(d) D2** | none | — | allocation is a target decision |
| notewait `0xC7` | bool | n/e | decode rule | — | L8 [U]; corpus always 0 |
| tie `0xC8` | bool | **(a)** | `0xCC`/`0xCD` | Slur switch | zero corpus usage; P10 |
| portamento control `0xC9` | u8 key | **(d) D3** | none | — | model glides from the previous key |
| mod depth/speed/type/range/delay `0xCA`–`0xCD`, `0xE0` | u8 ×4, s16 | **(a)** (D6/D7) | `0xB4`+`0xB5` / `0xB8`+`0xB9` / `0xBC`+`0xBD` | Vibrato / Tremolo / Pan → arm+depth nodes | type selects the family; range folded (D6); pan delay dropped (D7); L3/L4 |
| portamento on/time `0xCE`/`0xCF` | bool / u8 | **(a)** | `0xDA`/`0xDB` | Pitch → PortamentoArm/Off | L6 [U]; zero corpus usage; P9 |
| ADSR `0xD0`–`0xD3` | u8 ×4 | **(a)** | `0xAD`/`0xAE`/`0xAF`/`0xB2` | ADSR → four field nodes | converted BY TIME (§5.6, §8.6); sustain is a square level; slow decays become a hold; L5 resolved |
| loop start `0xD4` / loop end `0xFC` | u8 / — | n/e | `0xC8` + `0xC9`/`0xCA`; `Track::loopPoint/loopEnd` | Main/timeline | counts +1; L7 |
| expression `0xD5` | u8 | **(a)** | `0xA8` = law(D5·velocity) | Volume → ExpressionSet | velocity multiplies at every note |
| tempo `0xE1` | u16 BPM | **(a)** | `0xE8` period = `round(BPM·214.998204)` | Tempo (fixed tab) | exported as `FE 00` converted; P8 |
| sweep `0xE3` | s16 | **(d) D4** | none | — | law unestablished |
| end `0xFF` | — | n/e | `0xA0` End | — | — |
| unknown/extension bytes | width only | **(d) D8** | none | — | stop the track, count and report |

The model-side list of opcodes this plan writes is §6.8's table. The Player's cue build/apply
(`player.cpp:714-1123`, `:1559-1667`, `:3214-3259`) already implements every one of them; sequence ADSR
events are applied when `PlayerOptions::honourSequenceAdsr` (default true), which the FF9/PSX session
uses. **No Player change is required by this plan.** [C: `effects_plan.md` §6.1.3.]

### 6.3 Case (a): the twelve families already represented

The conversion laws are §4.4; this subsection is the classification and its precedent, because a reviewer
asking "why is that not a new tab?" must get an answer with a citation.

| # | family | carrier | existing surface | precedent / citation |
|---|---|---|---|---|
| A1 | track volume `0xC1` | `0xA3` | Volume tab level nodes | docs/91; docs/114 §3.4's TOSE/Sony imports bake source volume into `0xA3` |
| A2 | expression `0xD5` | `0xA8` | Volume tab level nodes | docs/91; docs/114 §3.4 (CC11 squared + velocity → `0xA8`) |
| A3 | master volume `0xC2` | folded into `0xA3` | Volume tab | docs/114 §5: FF5/FF6 master volume both fold into per-track `0xA3` |
| A4 | per-note velocity | baked into `0xA8` | Volume tab (ExpressionSet) | §4.6; docs/114 §4.1/§5 (velocity is an editor extension, not a node) |
| A5 | pan `0xC0` | `0xAA` identity | Pan tab, PanSet | docs/77 §1 Pan row; docs/93 §3 |
| A6 | transpose `0xC3` | `0xC0` identity | Pitch tab, TransposeSet | `f28e180`; docs/118 §12.2; reached only after B0 |
| A7 | pitch bend `0xC4` (+`0xC5` consumed) | `0xC0`+`0xD8` pair | Pitch tab, TransposeSet + TuningSet | docs/114 §4 rank 2; docs/118 §12.2 (bend → transpose + residual) |
| A8 | modulation `0xCA`–`0xCD`, `0xE0` | `0xB4/B5`, `0xB8/B9`, `0xBC/BD` | Vibrato / Tremolo / Pan tabs | docs/114 §2; docs/115 §1 (pan LFO merged into Pan) |
| A9 | portamento `0xCE`/`0xCF` | `0xDA`/`0xDB` | Pitch tab, PortamentoArm/Off | docs/114 §2/§4 rank 4; docs/118 §12.2 |
| A10 | ADSR `0xD0`–`0xD3` | `0xAD`/`0xAE`/`0xAF`/`0xB2` | ADSR tab, four field nodes | docs/115 §3; docs/46 §1; docs/114 rank 1 (tab landed) |
| A11 | tie `0xC8` | `0xCC`/`0xCD` | Slur switch | docs/114 §2 Slur row |
| A12 | tempo `0xE1` | `0xE8` | Tempo tab (fixed; driver range strip) | docs/92 §1; `akao_effect_map.cpp:552-566` |

The law register (§6.3.1) is the list of numbers inside these carriers that are not settled; the
classification does not change with a law.

#### 6.3.1 The law register (L1–L8)

| id | law | evidence | plan default | what settles it |
|---|---|---|---|---|
| **L1** | DS level law: `C1`/`D5`/velocity → amplitude | [C] NitroStudio's conversion equation uses `(Volume/127)²·(Volume2/127)²`; the SDK runtime volume is 0.1 dB, −723..0 (a log/curved parameter); VGMTrans/sseq2mid pass bytes into MIDI CC/velocity unconverted | **squared** (`127·(x/127)²`), one function, [U] | a DS driver trace or an audio comparison of a synthetic operand sweep |
| **L2** | pitch-bend law | [C] settled **linear**: `SND_SetTrackPitch` "±64 = one half-note" makes bend `bend·range/128` semitones; VGMTrans/sseq2mid agree; the NitroStudio wiki's squared sentence is rejected by the SDK's unit | **linear**, default range 2 | nothing; keep tests at range 2/12 (only ±1 LSB rounding is [U3]) |
| **L3** | DS modulation rate | [C] `SND_SetTrackModSpeed`: speed 0..255, default 16 ≈ 6.4 Hz, doubling doubles the frequency ⇒ `Hz = 0.4·speed`; the model side's law is the Player's `lfoRateHzForCode` (`player.cpp:1546-1557`) | `rateCode = f(0.4·speed)`, form 6 (sine) when ≤ 6.25 Hz else form 9 (triangle) | a DS trace of the LFO output; the SDK law is good enough for ±3 % at default |
| **L4** | DS modulation depth/range | [C] SDK: depth 127 = exactly one half-note for the default (pitch) type; volume/pan types unstated; range operand unstated. FF7 vibrato depth law measured at ~1.017 cents p-p per unit (docs/32 §3); the Player's own depth law is `player.cpp:1770-1799` — check the conversion against THAT function | pitch: `depthCentsPP = depth·200/127`, `modelDepth = round(depthCentsPP/1.017)` with the `0xB5` wide bit when >127; volume/pan: identity | a DS trace/audio measurement per type |
| **L5** | DS envelope law | **[M]** read from the NitroSDK source (`SND_exChannel.c`, `SND_main.c`) and the tables in the host ARM7 image: 5.2095 ms interval-timer step, exponential attack with a one-step floor at 127, `CalcDecayCoeff` piecewise decay/release, square sustain level (`DecibelSquareTable`), hold sustain phase; PS1 segment times **[M]** through this project's own SPU model. §5.6 and `nds_envelope.h`. | conversion BY MEASURED TIME (attack rate, decay-pair, release shift, sustain nibble); slow DS decays reported as a hold | nothing open: the remaining difference is the PS1's decay-time ceiling, reported as P7 |
| **L6** | portamento time unit `0xCF` | [U] no reference states it | 1:1 in ticks, approximation line P9 | a DS trace of a portamento over a known tick count |
| **L7** | loop count bridge (`D4` repeats vs `C9` passes) | [C] sseq2mid decrements P1 per loop end (`ref_sseq2mid.c:1033-1061`); the model's `C9` counts passes (`timeline_expand.cpp:67-69`) | `modelOperand = P1 + 1`; `0xCA` for P1 = 0; P1 = 255 → operand 0 (256 passes) | one looped corpus song's expanded length against its declared length |
| **L8** | notewait default `0xC7` | [C] conflict: NitroStudio says the default is **on**; VGMTrans starts `noteWithDelta = false` | decode with the corpus's own value; document "on" as the default for a future file and record the mode | a corpus decode sanity check (the 724/724 oracle already settles it for these sets) |

Two rows decide whether an (a) family is *identity* or *approximated* (L1 level, L5 envelope); the other
six are numbers inside one function each and none changes the tab/node/model decision [D].

### 6.4 Case (b): one item, zero new node kinds — the B0 fix

`f28e180` ("the five typed nodes docs/118 §12 specified") added `PanLfoSlide` plus `TransposeSet`,
`TransposeAdd`, `TuningSet`, `TuningAdd` to the registry and to `extractPitch`/`extractPan`. The NDS round
is the **first importer that emits those commands as a track's only pitch content**: the XG importer bakes
bend into note keys (docs/119 §3), so the nodes have never had to stand alone. Three existing-code gaps
make them invisible or illegible for an NDS import [C: `effects_plan.md` §6.4.1]:

1. **No tab.** `EffectRackView` only creates a per-effect tab for kinds in `effectRack`'s `inUse`
   (`ui/shell.cpp:18050-18054`), and `effectRack` sets `pitchWheelSeen` from `0xA4`/`0xDA` only
   (`core/src/edit/effect_lanes.cpp:832-842`, row at `:949-952`). A track whose pitch content is only
   `0xC0`/`0xC1`/`0xD8`/`0xD9` therefore gets **no Pitch tab at all**; the four nodes are unreachable.
2. **No lane.** The per-effect page looks its lane up by kind and draws nothing when it is missing
   (`ui/effect_rack_view.cpp:1002-1054`, early return at `:3390-3407`); `effectLanes` only builds the
   `PitchWheel` lane when it saw a gesture (`havePitchWheel`, `effect_lanes.cpp:220`, `:431-448`, `:604`).
   Even with the tab, `lanes_.empty()` prints "no values".
3. **Wrong glyph height.** `LaneCanvas::yForEffectNode` maps every node's `value` on the page's own scale
   (`ui/effect_rack_view.cpp:1717-1732`), which on the Pitch page is ±12 semitones. A `TuningSet` node's
   `value` is the **raw playback-rate byte** (0..255, read as int8): raw 110 = +10.3 semitones but raw 250
   (int8 −6) = −0.56 st; drawing the raw number puts a negative detune at the top of the graph. The pane
   prints the operand correctly; only the glyph lies.

**The fix (one small commit, same shape as `f28e180`).** No new `EffectNodeKind`; the four existing kinds
are the operands:

| node kind | opcode | operand / units | range for the NDS mapping | law badge | locale key |
|---|---|---|---|---|---|
| `TransposeSet` | `0xC0` | s8 semitones | −128..127 (DS `0xC3` is −64..63) | Measured | `effect.node.transposeSet` |
| `TransposeAdd` | `0xC1` | s8 semitones | −128..127 | Measured | `effect.node.transposeAdd` |
| `TuningSet` | `0xD8` | raw octave exponent; semitones = raw × 0.09375 | raw −128..127 | Measured | `effect.node.tuningSet` |
| `TuningAdd` | `0xD9` | same, relative | −128..127 | Measured | `effect.node.tuningAdd` |

Edits, file by file [C: `effects_plan.md` §6.4.1]:

* **`core/src/edit/effect_lanes.cpp`** — in `effectRack`'s event switch, add
  `case 0xC0: case 0xC1: case 0xD8: case 0xD9: pitchWheelSeen = true;` (leave `pitchWheelOn` to the
  gestures; the Pitch page is not a switch — `isSwitchEffect` excludes it). In `effectLanes`, after the
  walk: when `!havePitchWheel` and the track has any of those four opcodes, synthesise the `PitchWheel`
  lane exactly as docs/115 §1.2 synthesised the pan-LFO-only lane — one point per state command at its
  tick with `offset` = the event's offset, `value = clamp(round(transposeSemitones + tuningRaw·0.09375),
  −12, 12)`, and a tick-0 anchor point when the first command is later. The lane's points must agree with
  the nodes' lane values so glyphs sit on the line (`pitch_slide_semantics.cpp` already asserts node/lane
  agreement for the gesture nodes; extend it).
* **`ui/effect_rack_view.cpp`** — in `yForEffectNode`, for `TuningSet`/`TuningAdd` convert the raw byte
  through the model's own law (`int8 → ×0.09375` semitones) before the ±12 normalisation, and leave
  `TransposeSet/Add` as semitones. One helper, one switch, the same place docs/115 §2.2 made the single
  statement of the page geometry.
* **`locales/en.txt` + `locales/ja.txt`** — amend the two explanations that currently name only
  Xenogears (§6.9); the pane cannot know the source, so the wording becomes generic enough to be true on
  an NDS song ("a PlayStation pitch bend — Xenogears SMD `0xD0`–`0xD3`, or NDS SSEQ `0xC4`").
* **Tests** — `tests/effect_nodes.cpp` (a `0xC0`-only + a `0xD8`-only sequence →
  `effectRack(...).PitchWheel.inUse == true`, `effectLanes` returns one PitchWheel lane with the expected
  points, the four nodes still carry raw operands); `tests/pitch_slide_semantics.cpp` (the tuning glyph's
  y for raw 250 is below centre, raw 110 above); `tests/volume_lane.cpp` (the tab list gains Pitch for the
  standing-state track, and every existing fixture's tab list is unchanged). `effect_nodes` and
  `pitch_slide_semantics` are already `add_executable` + `add_test` in `tests/CMakeLists.txt`; no new
  target is needed for B0.

**Acceptance:** `--selftest-ui` line `effect rack pitch: standing pitch nodes=N` on an NDS document,
printing "not measured" for a track without the commands; a screenshot of the Pitch page with a
bend-converted NDS track looked at (transpose and tuning glyphs on the ±12 line, the pane naming the
opcode, the law badge and the export sentence); `tests/effect_nodes` green [C: `effects_plan.md` §6.4.1].

#### 6.4.1 Candidates rejected as (b), so a later round does not re-derive them

[C: `effects_plan.md` §6.4.2]

| candidate | why it is not a node |
|---|---|
| modulation **type** `0xCC` | a destination selector consumed by the importer; the model's three families *are* the destination. A node would type provenance (docs/93 §1 forbids it) and the model has nothing to write |
| modulation **range** `0xCD` | folded into the depth operand the model stores; no model field, no honest node |
| modulation **delay** on the pan LFO | the model's `0xBC` has no delay operand (docs/115 §1: "0xBC carries two operands"); a node would show a number the track does not have — reported D7 |
| bend **range** `0xC5` | a scale factor consumed by the bend conversion; the model has no register; a node would be a constant with no model event |
| **velocity** | the model has no per-note velocity; docs/114 §5 and docs/93 §1 record it as an editor extension. Bake into `0xA8`, do not create a node for a field the export cannot carry |
| **master volume** `0xC2` | song-level; docs/114 §5's rule is bake into per-track `0xA3` (VolumeSet already shows it). A song-level node on a per-track tab would be a lie |
| **priority/notewait/portamento-control/sweep** | no model field / no established law; (d) or n/e (D2/D3/D4) |

### 6.5 Case (c): zero — every DS family already has a tab

The proof is a mapping, not an assertion [C: `effects_plan.md` §6.5; docs/114 §2]:

| DS family | model opcode(s) written | `EffectKind` (tab) | docs/114 row that already covers it |
|---|---|---|---|
| volume `C1`, expression `D5`, master `C2`, velocity | `A3`, `A8` | `Volume` | §2 Volume; §3.3 Vol; §3.4 Vol |
| pan `C0` | `AA` | `Pan` | §2 Pan; §3.3 Pan |
| modulation type 0 (pitch) | `B4`,`B5`,`B6` | `VibratoDepth` | §2 Vibrato; §3.3 Vib |
| modulation type 1 (volume) | `B8`,`B9`,`BA` | `TremoloDepth` | §2 Tremolo; §3.3 Trem |
| modulation type 2 (pan) | `BC`,`BD`,`BE` | `Pan` (merged; docs/115 §1) | §2 Pan; §3.3 Pan LFO |
| ADSR `D0`–`D3` | `AD`,`AE`,`AF`,`B2` | `Adsr` | §2 ADSR; §3.5 rank 1 |
| tie `C8` | `CC`,`CD` | `Slur` | §2 Slur; §3.3 Slur |
| transpose/bend `C3`,`C4` | `C0`,`D8` | `PitchWheel` | §2 Pitch Wheel; §4 rank 2 — **after B0** |
| portamento `CE`,`CF` | `DA`,`DB` | `PitchWheel` | §2 Pitch Wheel; §4 rank 4 |
| tempo `E1` | `E8` | `Tempo` (fixed) | §2 Tempo |
| no DS reverb | — | `ReverbDepth` never appears | §2 Reverb; §6.7 |
| loops/markers | `C8`,`C9`,`CA` | Main / Markers (not an effect tab) | §5 control-flow row |

The rack's tab set is therefore complete before NDS lands. **The gate for future (c) decisions** is the
coverage test docs/114's audit already asked for ("a test that walks the model's opcode table and asserts
every audio-effect opcode family is either covered by an `EffectKind`/typed node or named in the
out-of-scope list", docs/114 §6). The plan specifies it as `tests/effect_coverage.cpp` (§6.9 E2): a table
of the model's audio-effect opcodes → `{tab, node kinds}` or `{named out-of-scope reason}`; the NDS
converter's emitted-opcode set is the first input. A future importer that emits an opcode with no row
fails that test instead of reaching the UI as a blank page.

### 6.6 Case (d): the eight drops and the approximation lines

Driver reports are English by contract (`core/include/akseq/driver/driver.h:76-82`: drivers emit English
diagnostic text), accumulated in `ImportedSong::report`, one line per class with its count, and never
silent (docs/83 §5's report rules; `akao_effect_map.cpp:23-53` is the existing tally pattern) [C]. The
exact sentences [C/D: `effects_plan.md` §6.6]:

**D1 · bend range `0xC5`** (consumed, not representable) — corpus 72 events / 23 songs:
> `dropped N x SSEQ bend-range (0xC5): the FF7 model has no bend-range register; the value was consumed when converting this track's pitch bends to transpose+tuning.`

**D2 · priority `0xC6`** — corpus 2,130 events / 623 songs:
> `dropped N x SSEQ track priority (0xC6): the FF7 model has no track-priority field; voice allocation is a target decision (docs/114 section 5).`

**D3 · portamento control `0xC9`** — 0 corpus events:
> `dropped N x SSEQ portamento-control source key (0xC9): the model's portamento glides from the previously sounding key and 0xDA/0xDB carry no source-key operand.`

**D4 · sweep pitch `0xE3`** — corpus 2 events / 1 song:
> `dropped N x SSEQ sweep-pitch (0xE3): its two-byte operand has no established law in any reference this project carries (VGMTrans skips it, sseq2mid maps it to a MIDI delay control, GotaSequenceLib types it s16 only), so no model opcode can represent it without guessing.`

**D5 · variables / random / conditionals (`0xA0`–`0xA2`, `0xB0`–`0xBD`, `0xD6`)** — 0 corpus events:
> `dropped N x SSEQ variable/random/conditional commands: the FF7 model has no variable or conditional opcode; the importer followed one deterministic arm and counted M command(s) it could not resolve.`

**D6 · modulation range `0xCD` (folded, unmeasured)** — corpus 52 events / 16 songs:
> `folded N x SSEQ modulation-range (0xCD) into the LFO depth: the model's 0xB4/0xB8/0xBC carry no range operand and the DS depth/range law is unmeasured.`

**D7 · modulation delay on a pan LFO (`0xE0` with type 2)** — a subset of the 124 `0xE0` events:
> `dropped N x SSEQ modulation-delay (0xE0) on a pan LFO: the model's 0xBC carries rate and waveform only; only the pitch and volume arms (0xB4/0xB8) have a delay operand.`

**D8 · unknown/extension command bytes** (including the DSE extensions GotaSequenceLib knows) — 0 corpus events:
> `dropped N unknown SSEQ command(s) (first 0xNN, operand width W): the byte has no established meaning in this project's references; the track was stopped at the first one.`

A call/return expansion that cannot be bounded gets its own line [C/D]:
> `dropped N x SSEQ subroutine call(s): the call could not be inlined within the expansion bound; the FF7 model has no call/return opcode.`

**Approximation lines** (not drops; the carried families whose law is not exact, each emitted once per
song with its count) [C/D]:

* **P1** `baked N note velocities into 0xA8 expression events: the AKAO model has no per-note velocity (docs/114 section 5).`
* **P2** `converted N x SSEQ volume/expression through the DS level law <linear|squared|dB>: the model's 0xA3/0xA8 multiply linearly and the DS driver's law is <measured|inferred|unmeasured>.`
* **P3** `folded the song's master volume (0xC2) into each track's channel volume (0xA3): the FF7 model has no song master volume.`
* **P4** `carried N pan positions 1:1; the DS pan law is constant-power (-3 dB centre) and the Player's is max-side, so the stereo image differs.`
* **P5** `converted N x SSEQ pitch bend to 0xC0+0xD8 pairs: offset = bend x bendRange / 128 semitones; the model's tuning step is 0.09375 semitone (at most 4.7 cents error), and the Player applies the pair to sounding voices from the event's frame on.`
* **P6** `converted N x SSEQ modulation changes to <vibrato|tremolo|pan LFO> arm/depth events: rate from the Nitro SDK law (0.4 Hz per speed unit), depth/waveform approximated (<law status>), and the model's arm event restarts the LFO where the DS driver keeps its phase.`
* **P7** `converted N x SSEQ envelope fields by MEASURED TIME: DS attack/decay/release pick the PS1 code whose measured segment time is closest (the NitroSDK's own 5.2095 ms step law), the DS sustain level is a square level, and a decay slower than the PS1's slowest field becomes a hold.`
* **P8** `converted N x SSEQ tempo values to the FF7 0xE8 law (period = BPM x 214.998204); an FF9 export rescales to its own divisor.`
* **P9** `converted N x SSEQ portamento time to 0xDA's speed operand: the DS time unit is unmeasured and was used 1:1 in ticks.`
* **P10** `converted the DS tie mode to 0xCC/0xCD SlurOn/SlurOff: the Slur tab shows it and the Player retunes the sounding voice at the next note boundary.`
* **P11** the reverb line: §4.5/§6.7 (always emitted once).

The measured corpus counts behind the drop classes are D1 72, D2 2,130, D4 2, D6 52; D3/D5/D8 are zero in
these three sets, and D7's count is the subset of the 124 `0xE0` events that occur while the modulation
type is pan — a subset the census did not separate, so the importer reports it at import time. No class is
silent. The classes with zero corpus usage are still implemented so that a different DS game reports
rather than mis-decodes [M for the counts: §4.3's table; D for the policy].

### 6.7 The reverb verdict (summary of §4.5)

The DS has **no reverb unit and no per-track send**, so the import is dry: `Sequence::reverbType = 0`,
no `0xC2`/`0xC3`, no `0xEA`/`0xEB`, `snesEcho.present = false`. The user's "choice of PSX reverb preset"
avenue already exists in the Song Info tab's **DSP Reverb** card (`Reverb Preset` → `Configure…` →
`ReverbDialog`, PSX presets 1–6, undoable, written to `reverbType`; the row reads
`None (Bypassed) • Configure...` while 0); a chosen preset changes playback setup and the exported
header but is inaudible on an NDS import until a track's send can be switched on — which the model's
`0xC2`/`0xC3` pair is, and which a later round can expose through the same `reverbType` +
`reverbOnAllTracks` option seam the NES import already uses. The FF9 writer substitutes **Hall (4)** for
a 0 header (a template requirement), while the exported stream is still dry because it has no send;
the FF7 writer writes the stored 0. No new UI, no new locale key is required now (the strings are in
`locale_keys.md` §5, deferred). [C/D: `effects_plan.md` §6.7.1-6.7.3.]

### 6.8 Model-opcode mapping table

Columns: SSEQ command → model encoding (`operandBytes`, `raw[]`, `operand`) → conversion law / decision →
rack → FF9 export class → import-report line → law status. The model event shape is
`core/include/akseq/codec/akao/akao_seq.h:101-124`; negative operands are written as two's-complement
bytes and the Player applies the model's signed law; the event's `offset` is an identity in an
image-less model (use the running index, as the SNTP import does), and loop points are byte offsets in
that space [C: `model_opcodes.md` §0-1].

| SSEQ | model encoding | law / decision | rack | FF9 | report | status |
|---|---|---|---|---|---|---|
| note `0x00`–`0x7F` (velocity + gate) | note `0x00`–`0x83`; rest `0x8F`–`0x99`; tie `0x84`–`0x8E` | key = absolute key; span = the written span; velocity baked into `A8` | Volume (ExpressionSet) | notes `identity` / `converted` (explicit-length forms) | P1 | — |
| program `0x81` | `0xA1` raw[0] = program | bank identity is import metadata | — | `identity` | — | — |
| open `0x93`, alloc `0xFE` | one `Track` each | track setup | — | — | — | — |
| jump `0x94`, call/ret `0x95`/`0xFD` | inlined; the loop becomes `0xC8`/`0xC9`/`0xCA` | decoder follows one arm | Main/timeline | `identity` | D8 only if un-inlinable | — |
| random/variable/if/var ops/print | none | one deterministic arm | — | — | D5 | — |
| pan `0xC0` | `0xAA` raw = operand | identity, 0..127/64 centre | Pan → PanSet | `identity` | P4 | — |
| volume `0xC1` | `0xA3` = `127·L1(C1)·Lm(C2)` (round) | L1: linear vs squared (default squared) | Volume → VolumeSet | `identity` | P2, P3 | L1 [U] |
| master volume `0xC2` | folded into `0xA3` | song-level multiplier | Volume → VolumeSet | `identity` | P3 | L1 |
| expression `0xD5` | `0xA8` = `127·L2(D5)·L3(vel)` | velocity multiplies at every note | Volume → ExpressionSet | `identity` | P1, P2 | L1 [U] |
| transpose `0xC3` | `0xC0` raw = int8(transpose + bend whole) | DS s8 semitones = model s8 semitones | Pitch → TransposeSet | `identity` | — | — |
| bend `0xC4` (+range `0xC5`) | `0xC0` int part + `0xD8` residual, pair | `offset = bend·range/128` st (L2 linear); `D8raw = round(residual·128/12)` (0.09375 st/raw; ≤4.7 cents) | Pitch → TransposeSet + TuningSet | `0xC0` identity; `0xD8` **converted** | P5, D1 | L2 settled [C] |
| priority `0xC6` | none | no model field | — | — | D2 | — |
| notewait `0xC7` | none (decode rule) | default on [U]; note gate advances the clock when on | — | — | — | L8 [U] |
| tie `0xC8` | `0xCC` / `0xCD` | mode → SlurOn/Off | Slur switch | `identity` | P10 | [U4] |
| portamento control `0xC9` | none | source key; glide from previous key | — | — | D3 | — |
| mod `0xCA`–`0xCD`, `0xE0` | type 0: `0xB4{delay,rate,form}` + `0xB5{depth}`; type 1: `0xB8`+`0xB9`; type 2: `0xBC{rate,form}`+`0xBD{depth}`; Off of the old family on a type change | rate `Hz = 0.4·speed` → form 6/9 and a code clamped 1..127 (L3); depth per type (L4); range folded (D6); pan delay dropped (D7); waveform approximated | Vibrato / Tremolo / Pan → arm+depth nodes | `identity` | P6, D6, D7 | L3 [C], L4 [U] |
| portamento on/time `0xCE`/`0xCF` | `0xDA{speed}` / `0xDB` | time used 1:1 in ticks | Pitch → PortamentoArm/Off | `identity` | P9 | L6 [U] |
| attack `0xD0` | `0xAD` = measured-time rate (127→23, 0→66) | exponential on both sides, matched by measured time | ADSR → AdsrAttackRate | `identity` | P7 | L5 [M] |
| decay `0xD1` | `0xAE` + `0xAF` chosen as a PAIR against the measured decay time | the PS1 decay time depends on the sustain floor it stops at | ADSR → AdsrDecayRate / AdsrSustainLevel | `identity` | P7 | L5 [M] |
| sustain `0xD2` | `0xAF` = square-level nibble (64→3, 127→15) | amplitude `(level/127)²` from the SDK's DecibelSquare table | ADSR → AdsrSustainLevel | `identity` | P7 | L5 [M] |
| release `0xD3` | `0xB2` = measured-time shift (110→13, 118→12, 127→5) | piecewise `CalcDecayCoeff` law; register field 5-bit | ADSR → AdsrReleaseRate | `identity` | P7 | L5 [M] |
| loop `0xD4`/`0xFC` | `0xC8` + `0xC9`(P1+1) / `0xCA`; `loopPoint`/`loopEnd` | DS count = repeats, model = passes | Main/timeline | `identity` | — | L7 [C] |
| tempo `0xE1` (u16 BPM) | `0xE8` = `round(BPM·214.998204)` | FF7 period law; FF9 rescales | Tempo map | **converted** → `FE 00` | P8 | — |
| sweep `0xE3` | none | law unestablished | — | — | D4 | open |
| end `0xFF` | `0xA0` End | — | — | `identity` | — | — |
| unknown/extension bytes | none | width table only; stop the track | — | — | D8 | risk §7.4 |

**Event ordering.** Append in decoded stream order and only then stable-sort by tick (the importers' house
rule; `tests/ff6_effect_order.cpp` records why a same-tick control must stay **before** a note: "a
pan/volume effect must be stamped at the tick the cartridge writes it, BEFORE a note at that tick").
Never insert in the middle — byte offsets are loop/branch addresses [C: `model_opcodes.md` §1].

**What "exports to FF9" means per class here** [C: `model_opcodes.md` §3]:

* `identity` — the shared block `0xA0`..`0xCB` passes byte-for-byte (`akao_effect_map.cpp:440-452`);
  `0xCC`/`0xCD` separately (`:454-482`); `0xDD`..`0xDF` (`:532-543`). Every opcode this plan writes in
  that block — `A3`, `A8`, `AA`, `AD`–`B2`, `B4`–`BE`, `C0`, `C8`/`C9`/`CA`, `CC`/`CD`, `DA`/`DB` — is
  identity.
* `converted` — `0xD8` tuning is rescaled by `tuningToV3` (FF7's byte is an octave exponent `2^(raw/128)`,
  V3.x's is a signed pitch multiplier) and counted converted with the "centre inferred" diagnostic
  (`akao_effect_map.cpp:506-530`); `0xE8` tempo is rescaled by the integer ratio 218453333/214998204 and
  written `FE 00` (`:552-566`).
* `relocated` — none of this plan's opcodes.
* `approximated` — the FF9 map stays at zero by design (`akao_effect_map.h:20-26`): the NDS import's
  approximations are the report lines P1–P11, not export classes.
* `dropped` — none of the NDS-mapped opcodes; the FF9 map's dropped classes are `0xD0`/`0xD1`, overlay
  `0xF4`–`0xF7`, alternate voice `0xF8`/`0xF9`, drum `0xEC`/`0xED`, `0xE0`–`0xE7`/`0xFA`–`0xFF` — none
  emitted by this plan (`akao_effect_map.h:54-61`).

For completeness, on the SNES targets (not the default) `TransposeSet`/`TuningSet` are Dropped (no S-DSP
register), ADSR is Baked on ff4/ff5/ff6 except `0xB2` (Dropped on ff5/ff6), vibrato/tremolo are Baked and
the pan LFO is Dropped on ff6; the default FF9 target avoids every one of those loss classes
[C: `effect_nodes.cpp:1091-1155`; docs/114 §5].

### 6.9 Implementation sequence and file-level scope for the effect half

The order follows docs/118 §12.5: **input decode → model events → Player support → effect
lanes/nodes/tabs + locale + tests → output mapping.** The Player needs **no new cue kind** — every opcode
this plan writes is already implemented (§6.2) [C]. The work is four increments; E0/E1 are small and can
land before the decoder, E2 after it, E3 is documentation that must land with the round.

**E0 — B0: the standing-pitch reachability/lane/scale fix** (small, independent). Files and edits are
§6.4. Acceptance: `tests/effect_nodes`, `tests/pitch_slide_semantics`, `tests/volume_lane` green;
`--selftest-ui` line `effect rack pitch: standing pitch nodes=N` (not measured when the selected track has
none); a looked-at screenshot of the Pitch page on a bend-converted track.

**E1 — the NDS effect conversion module** (lands with the importer, [U]-gated laws):

| file | content |
|---|---|
| `core/include/akseq/codec/nds/nds_effects.h` | one pure function per law/conversion so a law change is one edit: `ndsVolumeToModel(operand)`, `ndsBendOffsetSemitones(bend, range)`, `ndsBendToModelPair(...)`, `ndsModRateCode(speed, waveForm)`, `ndsModDepth(type, depth, range)`, `ndsEnvelopeToModelFields(d0..d3)`, `ndsTempoPeriod(bpm)`, `ndsLoopPasses(d4Count)`, and the report-line builders (English text, in core, like the other importers' diagnostics) |
| `core/src/codec/nds/nds_effects.cpp` | the formulas of §4.4 + the (d) sentences of §6.6 + the approximation tally; no I/O, no globals (driver contract, `driver.h:15-21`) |
| `core/src/codec/nds/nds_import.cpp` | calls the module at each SSEQ command site and writes the model events (`A3/A8/AA/AD/AE/AF/B2/B4/B5/B6/B8/B9/BA/BC/BD/BE/C0/C8/C9/CA/CC/CD/D8/DA/DB/E8`, notes/rests/`A0`); sets `reverbType = 0`; fills the report |

Acceptance: `tests/nds_effects.cpp` (fixture-free synthetic SSEQ-derived model streams): every
conversion's boundary values (0, 1, max), the bend pair's exact bytes for a table of
`(transpose, bend, range)`, the `0xD8` residual quantisation bound, the ADSR inversion table,
`ndsTempoPeriod(120) == 25800`, the loop pass bridge (0→`CA`, 1→operand 2, 255→operand 0, the 256-pass
wrap), the modulation rate codes at speeds 8/16/32/128, and every (d)/(P) sentence exactly as written in
§6.6; with the census fixture, the per-song report line counts.

**E2 — the coverage gate** (small; can land with E0): `tests/effect_coverage.cpp`, registered in
`tests/CMakeLists.txt` with the house pattern (`add_executable` + `target_link_libraries(... akseq_core)`
+ `/W4 /permissive-` or `-Wall -Wextra -Wpedantic` + `add_test`, exactly as the `effect_nodes` block).
It owns one table: model audio-effect opcode → `EffectKind` + node kinds, or a named out-of-scope
reason. It asserts: (i) every NDS-mapped opcode has a live tab/node; (ii) every opcode `effectRack` can
mark `inUse` is in the table; (iii) no row is covered only by a tab the model never opens (the
`tabHasEffectNodes` guard); (iv) the (d) list has a sentence for every opcode it names. This is the
"verification/test that would gate it" for (c): a future tab/new family cannot appear silently, and a
family cannot silently lose its tab.

**E3 — documentation** (must land with the round): `docs/114` gains **§3.6 NDS (SSEQ)** with the
per-effect matrix and the fine-tuning rank-2 MISS marked **CLOSED** by `f28e180` (docs/114's §3.3/§3.4/§4
are stale: they still call `0xD8`/`0xD9` a MISS); `docs/115` gains an **NDS addendum** (ADSR fed by a DS
software envelope with the ordering inversions and 5-bit release; the Pitch tab's standing-state
reachability; the dry-reverb rule); `docs/77` gains **§5.7 "SSEQ (DS/Nitro)"** as a raw command
vocabulary (do not add a tenth column; the §1 matrix is per-AKAO-driver and the DS row set differs; the
`0xE2` vs `0xE3` discrepancy is recorded). `docs/92`/`docs/91` need no change.

**E4 — acceptance checks for the whole effect half**: zero-warning build; `ctest` every test and every
`gate_` green (new/changed: `effect_nodes`, `pitch_slide_semantics`, `volume_lane`, `loc_catalog`,
`nds_effects`, `effect_coverage`); `locgen` prints `en and ja complete` and `--ui-strings` resolves in both
locales; `--selftest-ui` on an NDS document shows the tabs the commands justify and **no Reverb tab**;
the Pitch page's `standing pitch nodes=N` PASSes; an FF9 export's report `identity/converted/dropped`
counts match `model_opcodes.md` and add **zero** dropped events for the NDS-mapped families (only the (d)
classes are dropped, at import, before the writer), with tempo counted `converted`; a screenshot of the
rack is **looked at** (AGENTS §6), not just captured.

**Locale work.** No new keys. The two amended values, with the citation changed from the research note's
"docs/121" to this document [C/D: `locale_keys.md` §2]:

* `effect.node.transposeSet.explain`, en: `0xC0: a persistent pitch offset in semitones, applied from the
  next note on. A PlayStation pitch bend (Xenogears SMD 0xD0-0xD3, or NDS SSEQ 0xC4) converts to this plus
  a tuning residual (docs/118 section 7.4, docs/121 section 6.3).` — ja equivalent in `locale_keys.md`
  §2.1;
* `effect.node.tuningSet.explain`, en: `0xD8: a playback-rate multiplier (raw/128, not cents). The target
  driver's tuning law differs, and the export sentence names that conversion (docs/118 section 7.4,
  docs/114 section 6). An NDS pitch bend's sub-semitone part is stored here, in steps of 0.09375 semitone
  (docs/121 section 6.3).` — ja equivalent in `locale_keys.md` §2.2.

The optional pan-law sentence amendment (`effect.node.panSet.explain`, `locale_keys.md` §3) is
recommended but does not gate the round. The import-report sentences D1–D8/P1–P11 are English by
contract and must **not** be added to the catalogues.

### 6.10 Two implementation traps this plan exists to prevent

1. **ADSR direction.** DS `D0`/`D1`/`D3` are 0 = slow, 127 = fast; the PS1 register fields are 0 =
   fastest, high = slowest (docs/46 §1). Copying the bytes "identity" *inverts* every envelope — the same
   defect the FF5 ADSR conversion had to fix (`tests/ff5_adsr_conversion.cpp`: "a RAW COPY … inverts the
   musical envelope completely"). The inversion is in the formulas above, not in a comment.
2. **Release width.** `0xB2`'s operand is a 7-bit byte in the model but the SPU register field is 5 bits
   (`akao_bank.cpp:70`: `releaseRate & 0x1F`) — write 0..31. A value 32..127 aliases (32 → 0) and makes a
   slow release instantaneous. The ADSR node's `valueMax` stays 127 (it is the registry's *operand* range,
   `effect_nodes.cpp:129-131`); the importer simply never exceeds 31.

### 6.11 Verification for the effect half

`tests/nds_effects.cpp` covers the conversion laws and the report sentences; `tests/effect_nodes.cpp` /
`pitch_slide_semantics.cpp` / `volume_lane.cpp` cover B0; `tests/effect_coverage.cpp` is the gate; the
`--selftest-ui` line and the looked-at screenshots are the visible check; the export check compares the
FF9 report classes against §6.8. A deliberately broken build must make the coverage test or a boundary
value fail — a page that opens blank, or a node whose glyph sits at the wrong height, is the exact defect
this section is written against.

---

## 7. Implementation plan

**This section is a plan, not a result.** Nothing below is claimed to be implemented or measured unless
it says "landed". At the time of writing the four NDS codec translation units are stubs
(`core/src/codec/nds/*.cpp`: each returns `"… is not implemented yet"`), and the container extension, the
registry rows and the container test are landed. The implementation commits follow this document, and
the Lead commits this document first.

### 7.1 Landed before the implementation (verified by reading the tree)

| file / area | what it now provides | evidence |
|---|---|---|
| `core/include/akseq/psf/psf_file.h`, `core/src/psf/psf_file.cpp` | the PSF-family 2SF extension of §1.4 (version 0x24, program prefix, flatten, overlay carry, song-member flag, refusals, per-version bounds) | [C] quoted in §1.4 |
| `tests/psf_2sf.cpp` + registration in `tests/CMakeLists.txt:63-68` | 50 checks over all 186 minis + 3 libraries: parse, overlay prefix, `_lib` chain, flatten, SDAT offset/size, refusals | [M] Lead's run 50/50; [C] file |
| `core/include/akseq/config/driver.h` | `AkaoVersion::NdsSdat = 40` (`:130`); three rows `ctds`/`ff3ds`/`ff4ds` — `Current`, `OneToOne`, `{16 channels, 512 KiB, 16}`, no legato/multisample/priority flags (`:467-490`); `kSourceOutputTargets` names `ff9` for all three (`:647-649`) | [C] |
| `tests/driver_registry.cpp` | the three rows asserted by name/version/budget, the FF9 default, the two-label ARAM rule with the NDS rows on the PSX label (11 drivers) | [C] `:88-116`, `:160-190` |
| `core/src/config/instrument_standard.cpp` | NDS instrument profile: everything `Baked` because there is no DS writer; carrier text records the envelope inversion, the dry reverb and the software LFO (`:312-347`) | [C] |
| `core/src/edit/tempo_range.cpp` | `NdsSdat` takes the model's 16-bit-period ceiling (the editor never edits the DS operand) (`:47-61`) | [C] |
| `locales/en.txt`, `locales/ja.txt` | `driver.title.ctds/ff3ds/ff4ds` in both languages | [C] |
| `core/include/akseq/codec/nds/nds_sdat.h`, `nds_seq.h`, `nds_bank.h`, `nds_import.h` | the module contracts this plan implements (each file's header comment states what it parses and what an implementation must not get wrong) | [C] |
| `core/src/codec/nds/{nds_sdat,nds_seq,nds_bank,nds_import}.cpp` + `core/CMakeLists.txt:149-156` | **stubs** wired into `akseq_core`, so the build is green and the implementation has a landing place | [C] (each cpp says "STUB") |

`doc_notes.md` §4-5 lists the landed rows in the Lead's own words: `ctds`/`ff3ds`/`ff4ds` all `Current`,
`AkaoVersion::NdsSdat`, 16 channels/maxTracks, PSX-512KiB playback budget, default output target ff9,
locale titles en+ja, and `Sdat::gameId` as the structural game discriminator.

### 7.2 Scope to land

| file / area | change | acceptance |
|---|---|---|
| `core/src/codec/nds/nds_sdat.cpp` | implement `Sdat::parse` (signature + validation of §1.5, block table, derived FAT stride, INFO archives/records, SYMB names, game id/census text) and `looksLikeSdatImage` | `tests/nds_corpus` resolves all 186 minis of the three sets through the measured locator **without** the `0xE919C` constant; per-game record/FAT counts match §2.2/§3.3; a standard 8-byte FAT fixture parses |
| `core/src/codec/nds/nds_seq.cpp` | implement `decodeSseq` per §4.1/§4.2: header, track table, command decoder with the full width table, call/jump/loop handling, tempo merge, per-track `loops`/`loopStartTick`/`loopEndTick`, total error reporting | `tests/nds_corpus`: 724/724 records decode, zero undefined opcodes, per-track note counts and (tick,key,velocity) multisets match the VGMTrans exports 724/724 (the §4.1 oracle), track counts match 2,586 |
| `core/src/codec/nds/nds_bank.cpp` | implement SBNK/SWAR/SWAV parsing per §3.5-3.6, IMA decode, the §3.8 transcode (resample→encode, repeat-and-fold loop law, PSG tone/noise, drums/key-split program bake), `censusNdsBanks`, the two PSG synthesisers | `tests/nds_bank`: the §3.7 census numbers over the three sets; every used region resolves; loop-seam/pitch-correction bounds from §3.8; PSG period/duty/noise determinism; the six over-512-KiB songs are reported, not silently truncated |
| `core/src/codec/nds/nds_import.cpp` | implement `importNds`, `ndsSequenceRecordFromOverlay`, `looksLikeNdsImage`, `ndsGameId`, `ndsGenericGameId` per §2/§4.4/§6: model events, velocity bake, ADSR inversion, dry reverb, loop pairs, call expansion, per-song bank build, report tally | `tests/nds_import`: CT/FF3/FF4 end-to-end import of the 186 minis with notes/tracks/programs/samples/report counts; `reverbType == 0` and no `0xC2`/`0xC3` emitted; every (d) class counted; no undefined opcode |
| `core/src/driver/builtin_inputs.cpp` | register the NDS input driver so a `.mini2sf`/`.2sflib` pair reaches `importNds` (the file currently has no NDS row — verified) | `--selftest-nds` opens a DS song end to end; the Open path and the driver registry agree on `gameId` |
| UI open / Song List wiring (`ui/shell.cpp`, `ui/io_dialogs.*`, song-list scan) | accept `.mini2sf`/`.2sf` with a `_lib` companion; group by tag `game`; display tag `title`; order by `!playlist.m3u` (skip missing entries); a missing library is a dialog/diagnostic, not a crash; the ARAM pane label is PSX via `driverChipLabel` | screenshot of an opened DS song looked at (AGENTS §6): song list grouped by `game`, title from tags, 16-track song drawn, ARAM pane labelled PSX |
| tests: `nds_corpus`, `nds_bank`, `nds_import`, `nds_effects`, `effect_coverage` | the acceptance suites of §6.9/§7.2 plus the corpus census; fixture-gated (exit 3 = CTest SKIP when `DS/` is absent), registered in `tests/CMakeLists.txt` | every test listed by `ctest -N` passes; `gate_` tests green; the corpus tests skip cleanly without fixtures |
| `--selftest-nds` | the headless gate: opens an NDS set, prints per-game record/FAT counts, the import tally, `reverb=dry`, the effect-rack tab list, and a FAIL if any corpus file fails to resolve or decode | exits 0 on the three sets and prints the counts this document quotes; on a synthetic DSE-extension byte it fails by name |
| `docs/114`, `docs/115`, `docs/77` | the E3 documentation updates of §6.9 (NDS §3.6 matrix, NDS addendum, §5.7 raw command vocabulary; close the stale fine-tuning MISS) | doc diff reviewed; no claim that is not in this document |
| `docs/121` (this file) | committed **first**, before the implementation commits; §8 filled by the Lead afterwards | Lead review |

**Not in scope**, deliberately: a 2SF writer (the loader refuses by name, §1.4); a DS emulator/ARM7
driver; other DS games' engines (they must be refused by name through the generic `"nds"` id); export to
a SNES target; a batch/hub path (the universal-hub plan's phase H2 would pick this importer up).

### 7.3 Staged sequence (the order the commits should land in)

1. **This document** (Phase A) — reviewed and committed before any implementation commit, so the code has
   one reference to follow.
2. **Container + loader extension** (§1.4) — already landed; its test is the first gate.
3. **SDAT locator/parser and SSEQ decoder** (`nds_sdat.cpp`, `nds_seq.cpp`) with the corpus census/oracle
   tests — no model, no bank; the decoder is provable against the VGMTrans MIDI exports on its own.
4. **B0** (§6.4) — independent of the importer, small, and it makes the Pitch tab honest before any NDS
   song is imported.
5. **Bank transcode** (`nds_bank.cpp`) with the census and transcode tests — the expensive half; the
   per-song scope and the loop law are the two decisions.
6. **Importer + effect module** (`nds_import.cpp`, `nds_effects.*`) — model events, ADSR inversion, dry
   reverb, report tally; `nds_import`/`nds_effects` tests.
7. **Driver registration + UI + song list + `--selftest-nds`** — the user-visible path; screenshots looked
   at.
8. **Docs 114/115/77 + coverage gate + final ctest/selftest run** — the verification bar of AGENTS §7
   (zero warnings, every `ctest` test and every `gate_` green, every `--selftest-*` exits 0,
   `--ui-strings` in en and ja, one build tree, no stray processes).
9. **§8 verification record** appended by the Lead with the commit hashes and the measured counts.

### 7.4 Risks

| # | risk | why it matters | mitigation |
|---|---|---|---|
| R1 | **other DS engines' SDAT variants** (DSE extensions; a standard 8-byte FAT; PCM8/PCM16 waves; a different `DATA` dataOffset) | the three sets are one engine family; the format is a family, not a single game | §1.5/§3.2 derive and validate instead of hardcoding; unknown command bytes are consumed by a width table, counted and reported (D8), and the generic `"nds"` id refuses a game it cannot identify; a synthetic variant fixture in `tests/nds_corpus` |
| R2 | **FF4 is the only corpus user of D0–D3** | the ADSR inversion is exercised by exactly one game (~540 events per field, all 56 songs); a wrong inversion would be invisible on CT/FF3 | the inversion table is pinned in `tests/nds_effects` at boundaries and midpoints; FF4 import is the audible check; the same class of defect docs/88 recorded for FF5 |
| R3 | **no DS oracle** | the only independent oracle is VGMTrans's MIDI exports, which are **note-level** (note count/timing/pitch/velocity and tempo), not audio; the bank transcode, PSG, loop length, DS level law and envelope law have no rendered reference | treat the oracle as the timing proof only; for the rest use the measured laws and report every approximation (P1–P11); the bank plan's listening checks (§3.10) are the remaining verification; do not claim audio fidelity the corpus cannot prove |
| R4 | **ARAM budget** | 6 of 186 songs exceed 512 KiB at 44.1 kHz storage; the Player cannot hold the bank | import must compute the encoded size and report the over-budget songs by name; native-rate storage (option B) is the lever that makes all 186 fit, at the cost of the rate-fold complexity |
| R5 | **the FF9 writer's tempo rescale** | the model's `0xE8` period is converted a second time by the FF9 map's integer ratio `218453333/214998204` (×1.0161) and written as `FE 00`; if the import used the wrong divisor, a DS tempo would drift once in playback and again in the export | `ndsTempoPeriod(120) == 25800` is pinned in `tests/nds_effects`; the export test re-imports the FF9 file and compares BPM |
| R6 | **no reverb sends** | the import is dry by design; a preset chosen in Song Info is inaudible until sends exist; a reviewer may read that as a bug | the P11 report line says it; the docs record the decision; the later round enables `0xC2`/`0xC3` through the existing option seam |
| R7 | **the landed headers' SBNK/SWAR/SWAV comments are pre-research text** | `nds_bank.h`'s header comment describes the *old* guess: a `u16` magic `"NK"`/`"WA"`, a `u8 numInstruments`, a `u16` record per instrument with a `u16` SWAV index, "the loop part, then the non-loop part", and a `nonLoopLength` word. The measured layouts are §3.5/§3.6 of this document | the implementation commit must correct the header comment to §3.5/§3.6 before/with the parser; this is a documentation defect in a contract file, not a behaviour one |
| R8 | **three other stale comments in the landed scaffolding** | `tests/psf_2sf.cpp` comment `[6]` swaps "ARM7 offset 0xE91A0 / image offset 0xE91A4" against its own constants; `core/include/akseq/config/driver.h:481` says "the DS envelope is hardware ADSR per channel", while the research (GBATEK channel registers) says the envelope is driver software; `nds_import.h:8-11` maps this document's sections wrongly (§2 container / §3 SDAT / §4 SSEQ / §5 banks / §7 verification — the actual map is §1/§3/§4/§3/§8). Wrong comments mislead the next reader exactly as the old "no base note" fact did | fix in the implementation commit: `[6]` to §0.2's labels; `driver.h` to "driver-software ADSR per channel, no hardware envelope/sweep/LFO"; `nds_import.h`'s map to this document's real section numbers |
| R9 | **the document-numbering collision** | `docs/120-universal-hub-project-and-batch-plan.md` already exists; this file is the second 120 and the README index lists only the hub plan | the Lead resolves the index/number in the commit that lands this document (this file's name is what `nds_import.h` cites) |
| R10 | **`docs/121` references in the research notes** | `effects_plan.md`/`locale_keys.md` say docs/121, which does not exist; the proposed locale strings must cite the real document | when the locale amendments land, the strings cite `docs/121 section 6.3` (as spelled in §6.9) |
| R11 | **2sflib absence / directory layout** | a `.mini2sf` without its library cannot be decoded (no SDAT); a set unpacked one level deeper must still resolve | the tolerant chain form reports the missing `_lib` by name; the Open dialog explains that the whole set folder is the input, not the lone file |

### 7.5 Acceptance bar for the round (the plan's definition of done)

* The three sets import end to end: **186/186** minis resolve and decode; the per-game counts in §2.2/
  §4.3 are printed by `--selftest-nds` and asserted by the corpus test.
* Every model event the import writes lands on an existing tab/node (§6.5) and every control that cannot
  be represented is counted and named (§6.6); no silent drop.
* An FF9 export of an NDS song re-imports with its note count, track count and tempo map intact, and its
  export report has zero dropped events for the NDS-mapped families (§6.8).
* Zero-warning build; every test listed by `ctest -N` and every `gate_` green; every `--selftest-*` exits
  0; `--ui-strings` resolves in en and ja; one build tree; no stray processes (AGENTS §7).
* The user-visible check: screenshot of an NDS song opened in the app — song list grouped by the tag
  `game`, titles from tags, a 16-track song drawn, the effect rack showing the tabs the commands justify
  and **no Reverb tab**, the ARAM pane labelled PSX, the Pitch page with transpose/tuning glyphs on the
  ±12 line — **looked at**, not merely captured (AGENTS §6).
* This document's §8 records what was measured, with commit hashes and the exact test/selftest counts;
  anything that did not land is named there rather than implied.

---

## 8. Verification record

**Status:** the round's implementation record, filled 2026-10-21 after the code landed and the
verification bar (AGENTS §7) ran green. Everything below is a measurement on this checkout, not a plan.

### 8.1 Commits (main, pushed to `origin/main`)

| # | commit | contents |
|---|---|---|
| 1 | `e74fcc5` | this document (Phase A), committed first |
| 2 | `9eabd43` | the PSF-family 2SF container (version 0x24), the 2SF flatten/overlay, and the DS fixture ignore rules — §1.4 |
| 3 | `c9dd499` | the input family (`nds_sdat`/`nds_seq`/`nds_bank`/`nds_import`), the `ctds`/`ff3ds`/`ff4ds`/`nds` driver rows, `psfinfo --nds-import/--nds-tracks/--nds-render`, `tests/psf_2sf`, `tests/nds_import` — §3-§7 |
| 4 | `a7d65bb` | UI wiring: Open filter, folder list, `openSong`/`previewPlaySong` NDS branches, Song List dialog/pane rows, instrument-set guard, and the restored Song Info import-note lift — §5.4 |
| 5 | `c851182` | B0 (standing-pitch reachability/lane/glyph) plus the docs/114 §3.6 matrix, docs/115 NDS addendum and docs/77 §5.7 — §6.4 |
| 6 | this commit | §8 itself and the three screenshots |
| 7 | `991a2a0` | measured-time ADSR conversion (§5.6/§8.6): DS envelope law from the SDK and host ARM7 tables, shared header `nds_envelope.h`, end-to-end tail test — superseded for the release anchor by §8.8 |
| 8 | `02ed895` | bank builder uses the same measured-time conversion and reports slow-decay holds |
| 9 | `a74aa9a` | docs for the FF4 Baron follow-up (§5.6 -40 dB anchor + program-change paragraph, §8.6 superseded note, §8.8), committed first |
| 10 | `562d44f` | the three Baron fixes (release -40 dB anchor, track-envelope restatement after every `0xA1`, SBNK key-map regions + `psfinfo --nds-instruments`) and the Song Info note fix — §8.7/§8.8 |

### 8.2 The bar (AGENTS §7), measured on `build-ui` (Release/Ninja)

| claim | check | result |
|---|---|---|
| every listed test passes | `ctest --test-dir build-ui -j 4` | **144/144, 0 failed** (list: `ctest -N` = 144) |
| every `gate_` test is green | same run | **10/10** (`gate_g1_psf_container`, `gate_m2_akao_decode`, `gate_m2_golden_digest`, `gate_ui`, `gate_psf_robustness`, `gate_instrument_catalog`, `gate_signal_audit`, `gate_mcp_transport`, `gate_g2_akao_roundtrip`, `gate_decoder_coverage`) |
| every `--selftest-*` exits 0 | `tools/selftests_all.ps1 -BuildDir build-ui` | **15 run, 0 failed, 0 skipped** |
| UI strings resolve en + ja | `akseq-qt --ui-strings` / `--ui-strings --locale ja` | **77/77 PASS** in both, exit 0 |
| zero warnings in `ui/` | full `cmake --build build-ui` | 0 warnings from `ui/` (two pre-existing warnings remain outside it: `tests/volume_lane.cpp` C4456 and `tests/nes_ff3_diag.cpp` C4456) |
| one build tree, one exe, no stray processes | tree inspection | `build-ui` is the only tree used for the bar (the implementers' private `build-ndsseq`/`build-ndsbank` trees were removed after their probes); one `build-ui/ui/akseq-qt.exe`; no stray `akseq-qt` process |
| screenshots looked at | `--screenshot` / `--shot-dialog` | `docs/images/nds-ct-songlist.png` (Song List with the CT DS set: driver "CHRONO TRIGGER (NINTENDO DS)", "NDS SDAT/SSEQ", 16 tracks, 146.00 bpm, target FINAL FANTASY IX), `docs/images/nds-ct-playing.png` (`102 Chrono Trigger.mini2sf` playing: 15 tracks / 1,550 notes, 130.00 bpm, tick 465, ARAM 99K/512K, loop markers and the drum track), `docs/images/nds-pitch-tab-standing-state.png` (the Pitch tab B0 makes reachable, with its Transpose band) |

### 8.3 Corpus results re-measured on the imported path

**Gate tests.** `tests/psf_2sf` **50/50** over all 186 `.mini2sf` + the three `.2sflib` (header, CRC,
decompression, payload sizes, chain order, the carried overlay equal to the patched bytes, SDAT at program
0xE91A4 / image 0xE919C, refusals). `tests/nds_import` **150/150**: container identity per game (INFO
SEQ 612/59/66 with null sets 3/0/10, FAT 1439/393/159 with file types 474+470+471+24 / 59+59+59+216 /
56+51+51+1), the mapping law (all 186 resolve; FF4's empty records == its missing indices; CT's duplicate
index 13 has byte-identical overlays), the decode census below, the bank census below, the effect traps,
the ADSR law and its rendered release tail with the -40 dB anchor (§8.6/§8.8), the program-change envelope
restatement (measured both ways through the Player), the source key-map data contract, the Song Info note
as data, a real Player render and an FF9 round trip.

**Decode census** (every valid sequence of all three sets, one playback pass, CALLs expanded, loops
stopped at their first repeat):

| game | sequences | model tracks | notes | undefined command bytes |
|---|---:|---:|---:|---:|
| CT | 609 | 1,478 | 151,877 | 0 |
| FF3 | 59 | 557 | 53,192 | 0 |
| FF4 | 56 | 551 | 67,160 | 0 |
| **total** | **724** | **2,586** | **272,229** | **0** |

The independent VGMTrans MIDI oracle agrees **724/724** on note count, track count, pitch multiset,
velocity multiset and per-track note timing (docs/121 §4.5). Control flow: 16,368 CALL/RETURN pairs
(max nesting 1), 1,811 backward JUMPs followed, the 13 CT `0xD4`/`0xFC` infinite loops, 1,583 merged tempo
entries from 1,673 `0xE1` commands.

**Bank census** (`censusNdsBanks`, every bank/archive/SWAV capsule byte-checked):

| game | BNK records | instrument slots (single/drum/key-split/PSG tone/PSG noise/empty) | SWAR waves | looped | source bytes |
|---|---:|---|---:|---:|---:|
| CT | 492 | 1,848 (527/112/416/1/7/785) | 1,148 | 562 | 18,093,712 |
| FF3 | 131 | 379 (37/0/262/8/2/70) | 1,087 | 797 | 14,466,192 |
| FF4 | 63 | 310 (0/0/310/0/0/0) | 1,023 | 733 | 14,733,208 |

All 3,258 waves are IMA-ADPCM (zero PCM8/PCM16 in these sets); the capsule law `0x0C + 4*(PNT+LEN)`
holds on all 3,258 and the rate law `16,756,991 / timer` is what the transcoder uses.

**Imported-path census.** The bank builder built all **186/186** songs with **0 unresolved uses** (probe:
12,576 checks, 0 failures). Transcoded PSX bytes with the default budget policy: CT 7,993,504, FF3
16,996,016, FF4 18,369,328; the largest single song's bank is **507,616 bytes** ("222 Ending Theme 3",
FF4) against the 507,904-byte usable ARAM window, **0 songs over budget**, **2 songs storage-downshifted**
to 3/4 rate ("59 Ending Theme -3-" and "221 Ending Theme 2"), at worst 0.51 cents of pitch error after the
downshift. Sample songs on the shipped path (`psfinfo --nds-render`, 6 s at 44.1 kHz):

| song | model | bank | render |
|---|---|---|---|
| CT `102 Chrono Trigger` | record 24 `BGM_18`, 15 tracks, 1,550 notes, 44.81 s | 14 articulations / 9 samples, 91,728 B, 348 drum hits | peak 16,426, RMS 4,164.8 |
| FF3 `02 Prelude` | record 0 `BGM00_MID`, 10 tracks, 560 notes | 26 articulations / 26 samples, 392,240 B | peak 9,409, RMS 2,389.3 |
| FF4 `102 Prelude` | record 1 `Prelude`, 7 tracks, 1,740 notes | 21 articulations / 21 samples, 305,616 B | peak 9,420, RMS 2,751.0 |
| CT `112 Battle 1` | record 69 `BGM_45`, 15 tracks, 1,686 notes | 17 articulations / 12 samples, 79,584 B, 703 drum hits | peak 12,358, RMS 2,565.3 |

**Effect mapping.** ADSR is carried only by FF4 in this corpus; `tests/nds_import` asserts the inversion
and the field widths (decay/sustain ≤ 15, release ≤ 31, attack ≤ 127) on a real FF4 song, plus A8/A3/AA/A1
presence, the DRY reverb (`reverbType 0`, no `0xC2`/`0xEA`), playback of the C8/CA loop pair and CALL
expansion for FF3, and drum-kit songs whose hits are selected by baked `A1` program changes. `tests/
effect_nodes` 221/221, `tests/pitch_slide_semantics` 26/26 and `tests/volume_lane` 174/174 cover B0 (the
Pitch tab appears for a standing-state track, the synthesised lane's values, the tuning glyph's raw→semitone
law, and the unchanged tab list for every other track).

**FF9 export round trip.** `tests/nds_import` imports CT `102 Chrono Trigger`, encodes it through the
registered `ff9` output driver against a synthetic `0xF0000` driver base (the `psx_to_ff9_conversion`
method), re-imports the produced text image with `importFf9` and renders it: tracks and notes present,
render peak **16,433**. The NDS default target comes from `config::kSourceOutputTargets` (all four NDS rows
→ `ff9`), asserted by `tests/driver_registry` (120 checks).

**Song List preview.** --selftest-songlist-preview gained a conditional NDS case (the fixture is third-party data, so the case is absent on a checkout without DS/). It drives the shipped Songs-tab Preview button, and the CT row reports started=1 playing=1 peak=16426 rate=44100/44100 PASS: the preview produced audio at the output rate with the PSX reverb off (the import is dry) - i.e. browsing a DS row plays the same import the open path plays.

**B0 through the shipped UI.** On `DS/CT/102 Chrono Trigger.mini2sf`, `--track 1 --rack-tab 6` reports
`effectRack tabs=7 current=6 lanes=4 pages=7 track=1` and the page draws the Transpose band; every track
without standing-pitch content still reports 6 tabs (the tab list is unchanged there). `--selftest-ui`
PASS, exit 0, from a clean working directory (the cwd-local-settings shutdown fault noted in docs/89 is
avoided by that clean directory).

### 8.4 Deviations from the Phase A plan, and why

| # | deviation | reason | follow-up |
|---|---|---|---|
| D1 | The document was written as **docs/121**, not 120: another workstream had already committed `docs/120-universal-hub-project-and-batch-plan.md`. Every code/doc reference was renumbered. | numbering collision found when the doc was handed over | none |
| D2 | SSEQ corpus events are **932,137** here, not the 932,365 quoted in §4.3 (jumps 1,811 vs 1,816). | The four CT songs with `0xD4`/`0xFC` loops: the product decoder stops at the infinite `0xFC`, so a later `0x94` reachable only after the loop is not walked. Note/track counts and the 724/724 oracle are unaffected. | none |
| D3 | The per-song **sample-use sets are strict supersets** of the Phase A research scanner's on ~74% of songs, so its per-song byte budgets (§3.4) are floors. | That scanner abandons a whole track on re-entry into an already-visited CALL address; the product decoder re-expands CALLs (the hardware behaviour, proven by the 724/724 oracle). | none — the bank budget policy below covers the consequence |
| D4 | A per-song **ARAM budget policy** was added to the bank builder (§3.8 planned a fixed native-rate storage): repeat headroom first, then a storage-rate downshift from {3/4, 1/2, 3/8, 1/4} only when the flat plan does not fit; `NdsBankOptions::fitAram` (default true) can be turned off for an exact transcription. | With the correct (superset) use sets, 4 songs' flat banks exceed the 507,904-byte usable ARAM window (FF3 58 526,640 / 59 570,384; FF4 221 549,424 / 222 544,736). All 186 must play. | 2 songs take f=0.75 (bandwidth, not pitch, loss); named above |
| D5 | **Articulation identity is the resolved SOUND** (wave + Note + envelope + loop), not the SBNK instrument record; sample bytes are shared one slot per distinct wave; a drum/key-split key that selects no region becomes one shared silent 28-sample row (`sourceType = -1`). | The fixture banks contain near-duplicate instrument records (CT bank 63 has several) and an out-of-kit drum note; keying by record doubles CT banks past ARAM, and resolving that note as "unresolved" would silence the whole use. | none; counted in diagnostics |
| D6 | The planned `tests/nds_corpus` / `tests/nds_bank` / `tests/nds_effects` are one gate, **`tests/nds_import`**, with the research probes kept as scratch evidence (bank probe 12,576 checks, decode probe 218; both scratch-only, not product tests). | One fixture-gated corpus test keeps the imports, census and effect traps in one place; the probes are measurement instruments, not product gates (AGENTS §6b). | none |
| D7 | No `--selftest-nds` flag; the headless seam is **`psfinfo --nds-import / --nds-tracks / --nds-render`**. | The round's brief allowed either; the `psfinfo` form is the FF8/FF9/PSX convention and prints the corpus numbers the tests compare. | none |
| D8 | 14 CT waves' nominal Hz field disagrees with the timer-rate law by >100 cents (8,208 CT samples are 44.1 kHz in one field and 22.5 kHz in the other). The timer law wins and the disagreement is reported per song. | The hardware law is the timer (`16,756,991/timer`); the rateField is metadata. | [U], named in §5 |
| D9 | FF4 has 12 BNK/WAR records whose INFO pointer is at INFO+0, so their "fileId" reads as 0x4E49 ("IN"); FF3 has 72/74 records pointing at zero-filled files. Both are counted as placeholders, not parse failures. FF3 bank record 32 contains a non-monotonic key-split range, kept as an empty region (first-match wins, like VGMTrans). | measured on the real archives; refusing them would drop whole instruments/banks | none |
| D10 | **Sound effects are not imported** beyond what the BGM sequences' banks reference; the CT SE_* records (512 of the archive's 612) are decoded by the census but have no `.mini2sf` selection. DS reverb/echo sends and microphone features are out of scope as §1 states. | round scope | future |
| D11 | A pre-existing defect was fixed on the way: `SongFacts::importNote` was filled by no code path (a refactor kept the comment, dropped the assignment), so no importer's report reached the Song Info pane. Restored in `refreshSongPanel` (commit 4). | the NDS round's diagnostics are part of its deliverable and the lift was the existing mechanism | none |
| D12 | **The ADSR conversion was wrong in the first release and was replaced by a measured-time conversion (§8.6).** The original §5.6 law mapped the four rate bytes by inverting their code positions; the DS release law is the SDK's piecewise `CalcDecayCoeff`, so every FF4 note (release byte 100..124) came out at a 1.5–5.4 ms PS1 tail where the DS has 0.4–1.6 s. | The user heard it immediately ("the release cuts a bit sharp"). The DS envelope is driver software, so its law is readable from the NitroSDK source; the PS1 times are measurable through this project's own chip model. Matching segment TIMES is the only correct mapping. | none: `nds_envelope.h` owns the law, and the rendered-tail test (697 ms now vs 2 ms under the old map) cannot pass if it regresses |

### 8.5 Named limits

* **No DS audio oracle.** VGMTrans's decoder is note-level reference truth only: the pitch/velocity/timing
  decode is proven 724/724 against it, but there is no sample-accurate DS player in the house to compare
  rendered audio against. The render checks prove non-silence and plausible levels, not bit-exactness.
* **The two downshifted songs lose bandwidth** (0.75 × the wave rate) to stay inside ARAM; their pitch is
  preserved to 0.51 cents and the choice is in each import's diagnostics.
* **The modulation depth is [U]** and taken 1:1 from the DS operand (a report line, not a silent choice).
  The velocity law is no longer [U]: §8.6 measured it as the square amplitude `(vel/127)²` from the SDK's
  DecibelSquare table, and the import's `A8` bake uses it.
* **Loop pitch correction is report-only for multi-period loops** — their pitch is preserved, but a
  residual seam/short-loop detune stays in `fineTuneCents` by the FF4 law (measured residual ≤ 66 cents CT
  / 14 FF3 / 12 FF4 before folds; the fold cancels the pitch, not the seam).
* **PSG noise is one-shot** (the loop policy is [U]); PSG itself is needed by 4 songs only.
* **A `.2sf` with no overlay** (a bare library, or a container that is not the mini form) is refused by
  name: it cannot say which SDAT sequence it is.
* **Exported music is dry.** The FF9 writer substitutes its header template for model reverb 0 (the V3
  header needs one) but writes no track send, so a converted DS song exports without reverb until the
  send avenue the user plans exists.

### 8.6 The ADSR release correction (follow-up, 2026-10-21)

**What the user reported.** After the round shipped: "things sound like they're cutting a bit sharp" —
the release of the imported DS notes in the app. That is a real defect, not an opinion.

**What was wrong.** §5.6's first conversion mapped the four DS envelope bytes to the PS1 fields by
inverting their *code positions* (`release = round((127 - D3)·31/127)`) and assumed that matching the
order of the rates was enough. The DS release law is not linear in the code: `CalcDecayCoeff` makes DS
release 110 a **1,005 ms** tail and the linear map sent it to PS1 shift 4, which this project's own SPU
model measures at **5.4 ms** — a 187× error on every FF4 note, audible as a click. The same class of
error made the DS sustain level a linear interpolation of a **square** level and let a decay-to-silence
become a 3.3 s fade where the DS holds.

**How it was measured.** The DS envelope is the ARM7 sound library's own software envelope, so its law was
read from the NitroSDK source (pret/pokediamond `arm7/lib/src/SND_exChannel.c`, `SND_main.c`) and from the
tables in the 2SF host ARM7 image: the 2728-tick (5.20954 ms) interval-timer step; the attack recurrence
and its 19-entry coefficient table (found at `0xF280`, byte-identical to VGMTrans's independent
`ATTACK_TIME_TABLE`); the `CalcDecayCoeff` piecewise decay/release law; and the 128-entry
`SNDi_DecibelSquareTable` at `0xF06C` (byte-identical to the SDK source), which makes the sustain level's
amplitude the square of its byte. VGMTrans's `NDSInstrSet.cpp` independently states the same step law and
the same coefficient/attack recurrence (its Decibel table is a DLS-clamped variant, so it is not used).
The PS1 segment times are **measured through this project's own SPU model** for every rate code
(`scratch/nds/lead/psx_env_probe.cpp`; raw output `psx_env_measured.txt`), not taken from a table in a
document. The conversion then chooses, per segment, the PS1 code whose measured time is the closest ratio
to the DS's intended time. It lives in `core/include/akseq/codec/nds/nds_envelope.h` and is shared by the
sequence import and the bank builder (they already shared one conversion, so a bank default and a track
override cannot disagree).

**What the app does now** (FF4 `102 Prelude`, the song that was studied):

| | before | after |
|---|---|---|
| `0xB2` release for D3 = 110 (every track) | 4 | 13 |
| PS1 segment time of that code (measured, from full level to silence) | 5.4 ms | 1,009.7 ms (DS: 1,005.4 ms) |
| rendered tail of one note, note-off to -40 dB, through the Player and the song's own bank | 2 ms | **697 ms** |
| bank `0xAE`/`0xAF` for decay 0 / sustain 0 (most FF4 instruments) | field 15, level 0 (3.3 s fade to silence) | field 15, level 15 (**a hold**, which is what the DS does: 0.2 %/s) |
| attack for D0 = 127 | 0 ("instant") | 23 (5.0 ms, the DS's one-step 5.2 ms) |
| sustain level for D2 = 127 / 64 / 0 | 15 / 7 / 0 (linear) | 15 / 3 / 0 (square amplitude) |

The rendered-tail row is the one the user hears: `tests/nds_import` renders a note through the real
Player and the song's own transcoded bank, times the tail from the note-off to -40 dB, and asserts both
that the new mapping gives 400–1,500 ms **and** that the old mapping's shift 4 gives less than 60 ms — so
the check cannot pass if the conversion regresses to the click (131/131 checks pass).

**Evidence:** `tests/nds_import` 131/131 (13 of them the ADSR law + the end-to-end tail; the worst
time-ratio over all 128 release bytes is 1.40×), the full suite 144/144, `--ui-strings` 77/77 en+ja,
`--selftest-*` 15/15, and the FF9 export round trip still renders (the release fields are model values the
writer already carries). The bank builder's diagnostics and the importer's report now say the conversion is
by measured time and count the slow-decay holds (`stats.adsrSaturated`). Docs updated: `docs/77` §5.7
(vocabulary: `D2` is a square level), `docs/114` §3.6 (no new node kind; ADSR is time-converted), and the
old "inversion" text survives in §5.6 only as the record of what was wrong.

> **Superseded on the same day for the release anchor.** The Off-time matching in this section was measured
> and is kept, but matching at "Off" left the audible part of every tail 1.4–1.8× too long on real hardware
> (the user's next report). §8.8 replaces the release anchor with the -40 dB point; the measured tables and
> the falsifiable end-to-end tail test are still in `nds_envelope.h` / `tests/nds_import`.

### 8.7 The Song Info note is a sentence again (follow-up, 2026-10-21)

**What the user saw.** The round's Import Note row (the pane's "Music this file does not contain") had been
filled with the driver's ENTIRE diagnostics vector, which for an NDS import is ~18 technical lines (bank
ARAM budget, encoder SNR, loop grid, every effect tally). The user's words: "what's with that novel in the
notes section? :)". The row is one sentence by contract; the dump made it unreadable and pushed the page
around.

**Where the text comes from and how it is selected.** `SongFacts::importNote` carries the full driver report
(it is what `psfinfo --nds-import` prints). The pane now renders `compactImportNote()`
(`ui/song_panel.cpp`): one line, picked from the report by a three-tier vocabulary the drivers already use
for their user-facing sentences (docs/83):
1. the music itself is incomplete — `TRUNCATED`, `WARNING`, "not in the sequence", "does not contain",
   "cannot be played";
2. the mix cannot be reproduced exactly — "no reverb", `dry`, "cannot be represented", `approximated`,
   "not carried", `reported`;
3. tallies and conversions — `dropped`, "NOT followed", "will not", "does not".

The first line matching the strongest tier wins (so FF6's `$FC` truncation outranks its echo caveat, which
in turn outranks a conversion tally); a driver with none falls back to its first line. The sentence is
capped at 260 characters without splitting a word, and the COMPLETE report is the label's tooltip, so
nothing is lost and the row stays a row.

**The NDS importer's first line is the human contract.** It now prepends:

    NDS: 7 tracks, 1740 notes imported intact, nothing dropped; dry by design (no DS reverb - add one in
    DSP Reverb); rates converted by measured time

146 characters, and the sentence the row shows. The technical report follows unchanged (18 lines).

**Evidence.** Looks, not just tests: the Song Info page is captured for an NDS song (one 4-line note where
the row used to be a 25-line wall, the page's card now ends at "Channel Allocation Rule" instead of running
off the fold) and for FF6 `116 The Phantom Train` (the TRUNCATED sentence is the one shown, proving the
tiering). `tests/nds_import` 136/136, five of them pinning the note as data: the first diagnostic is the
one-line note, it says the import is dry, it is ≤340 chars, the full report is still behind it at 18 lines,
and the dry-by-design sentence is present for the pane's selector. No locale key changed, no new dialog.

### 8.8 Baron's theme: the tail taper, the per-note program change, and the key maps (follow-up 2, 2026-10-21)

The user listened to FF4 `104 Baron` and reported three things at once: the release is "just a bit too
long from what I can hear in the real hardware playback", "some notes getting hard cut instead of using the
release — if it's the same instrument I would assume it would use the same release", and the Instruments
section "isn't showing the key maps with the samples". They are three different defects and all three are
fixed here; the measurements are in `tests/nds_import` (now 150 checks) and the screenshots.

**(1) The release was anchored at the wrong end of the curve.** §8.6's measured-time conversion matched the
PS1 release's **Off** time to the DS's full-scale time. The DS envelope's amplitude ramp is linear in dB
over 72.3 dB, so its -40 dB point is at 40/72.3 = 55% of that time; the PS1 release reaches -40 dB at 97%
of its Off time (shift 13: -20 dB at 713 ms, -40 dB at 980 ms, Off at 1010 ms) and spends only tens of ms in
its last 20 dB. Matching Off times therefore stretched the audible part of every tail 1.4–1.8× — exactly
"just a bit too long". The conversion now anchors both sides at **-40 dB**
(`kPsxReleaseShiftDb40Ms` + `releaseDb40Ms` in `nds_envelope.h`, measured by
`scratch/nds/lead/psx_release_db_probe.cpp`): release 110 → PS1 shift 12 (490 ms to -40 dB against the DS's
556 ms), 118 → 11, 100 → 13, 127 → 5, 0 → 21. Baron's tracks use D3 = 100/110/115/120, so they now taper at
roughly 1.0 s, 0.5 s, 0.5 s and 0.25 s of audible tail instead of 2.0/1.0/1.0/0.5 s. Worst time ratio over
all 128 release bytes: 1.41×.

**(2) The per-note program change reset the track envelope.** A DS track's `0xD0`–`0xD3` are track state that
survive an instrument change, and at note-on the driver applies the instrument's envelope and then the
track's overrides. The model Player resets a track's envelope on a program change (`CueKind::Program`), and
NDS key-split/drum songs emit one `0xA1` per `(program, key)` pair, so most notes fell back to the BANK
articulation's release: for FF4's bank that is a 10.4 ms click on some instruments while others kept the
intended 1 s release — the "hard cut, same instrument should use the same release" inconsistency, heard as a
per-instrument lottery. The importer now re-states the sequence's envelope fields right after every `0xA1` it
emits (`emitTrackEnvelope`; counted `stats.adsrRepushes`, 752 for FF4's first song, and every one of the 752
has a `0xB2` at the same tick before its note). `tests/nds_import` renders BOTH cases through the real Player
and the song's own bank: without the restatement the tail is 5 ms, with it 440 ms — so the check cannot pass
if the importer stops re-stating.

**(3) The Instruments pane had no key map because the source set carried no regions.** `importNds` built one
`SourceInstrument` per `(bankRecordId, program)` with a label but no `regions`, and the pane's key-map
section therefore showed its "no key map: the assigned samples cover the whole keyboard" hint. The SBNK
region data already existed in the builder's transcode facts; `NdsTranscodedSample` now carries the resolved
region's `keyLow`/`keyHigh` and the importer fills `SourceInstrument::regions` (key range → transcode
sample id, ordered low key first) plus `SourceInstrumentSet::drums` for drum kits. The pane now draws the
strips with SAMPLE / LOW KEY / HIGH KEY, and the list names the kind ("key-split (bank 3 program 2)",
"drum kit (bank 69 program 10)").

**Independent check of the parse, not just of the product's own data.** `psfinfo --nds-instruments <file>`
prints exactly what the pane draws (instrument, regions, and each region's source wave type/WAR/wave/host
key). `scratch/nds/lead/crosscheck_keymaps.py` re-parses the raw SDAT/SBNK bytes for the song's bank record
and requires every imported region to be a real raw region with the same key range and SWAV index:
FF4 Baron **11/11 regions**, FF3 Prelude **26/26**, CT Battle 1 **17 of the 50 regions its banks hold**
(only regions the song actually plays are transcoded — an unplayed region has no sample to point at; that
is the named limit, printed as coverage). The sample→key routing is a baked per-note `0xA1`, so this check
also proves the FF9 export receives the right program per key: the round-trip test (§8.3) still renders.

**The visual evidence.** `scratch/nds/shots/instr-baron-keys.png` (FF4: 4 instruments, 2/1/4/4 strips,
SAMPLE 000/001, range 0..51 / 52..127 …), `instr-ff3-keys.png` (FF3: six strips 0..62, 63..64, 65..67,
68..69, 70..71, 72..127 matching the raw range table byte for byte) and `instr-ct-keys.png` (CT: sample,
drum-kit and key-split rows in one list).

**Verification.** `ctest --test-dir build-ui` 144/144 (nds_import 150/150, 27 of them ADSR/envelope/key-map
contracts with falsifiability checks on all three), full build zero warnings, `--ui-strings` 77/77 en+ja,
`--selftest-*` 15/15, FF9 export round trip still renders. Commits: (see §8.1).

**Named limit, measured rather than left implicit.** The model keeps ONE voice per track — the rule the
FF9/PS1 target driver itself uses — so a note whose release tail runs into the NEXT note on the same track
is cut by that note's key-on. On the DS every note gets its own channel and the tails compete for 16
channels instead. `scratch/nds/lead/overlap_measure.py` measures the difference for Baron: 749 of its 768
notes have a release tail that overlaps the next note on their own track, and keeping every tail would need
37 simultaneous voices at the peak against the DS driver's 16 — so real hardware steals as well, just less
often than one-voice-per-track does. The user's "hard cut" was the bank-envelope fallback (2) above, which
is fixed; per-note channel emulation or track splitting to preserve source tails is a separate feature and
is not claimed here.

### 8.9 The loop transcode defect and the exact-grid law (follow-up, 2026-10-24)

**The user's report:** "The DS importer seems to have some clicking and bad loops for its samples … I'm
noticing it more in FF3 and FF4 than CT."

**The defect, measured.** The original loop law (§5.5) repeated the loop body and folded the block-grid
residual into `fineTuneCents`, but two things were wrong with what actually landed in the SPU:

* **Encoder zero-padding INSIDE the loop.** `encodeSpuAdpcm` zero-pads the final 28-sample block, and the
  native-rate path handed it unpadded PCM. An NDS IMA wave's geometry makes that padding never empty: the
  predictor word counts, so the sample total is `1 + 8*(words-1)` — always `1 mod 8`, and `1 mod 8` can
  never be `0 mod 28`. Every looped sample carried 3..27 zeros at the tail of its loop, played on every
  wrap — the "falls off the value" defect `play/loop_alignment.h` records from the SNES round, re-introduced
  on the DS path because the native-rate path bypasses `resamplePcm` (whose loop padding is the loop's own
  continuation).
* **A snapped loop start and a folded pitch.** The loop start was rounded to a block (up to ±14 samples of
  phase at the wrap) and the loop's length was off the source's period by the snap + the tail padding,
  "corrected" by detuning the note (median ~0.8, worst 66 cents on the corpus sample).

The audit (`tests/nds_import.cpp` [8], added with this fix) decodes every looped articulation of a 12-song
sample per game back through the real decoder. Measured BEFORE the fix, with the loop's own median sample
step as the yardstick:

| set | looped rows | zero-padding tails (worst) | wraps over 2x yardstick (worst) | pitch folds |
|---|---|---|---|---|
| CT | 138 | 40 (27 samples) | 122 (73.6x) | 97 (66 cents) |
| FF3 | 151 | 44 (27 samples) | 123 (92.6x) | 107 (3 cents) |
| FF4 | 189 | 49 (27 samples) | 144 (102.3x) | 133 (12 cents) |

**The fix: the storage rate is SOLVED, not snapped.** A PSX repeat address is a 28-sample block and the SPU
repeats between it and the sample's end, so the builder now picks `R = sourceRate * 28k / (n*body)` for
integers k ≥ 1, n ≤ 8 (`solveLoopGrid` in `nds_bank.cpp`): the stored loop is exactly n whole body copies —
its LENGTH is exact in source time (no pitch fold, by construction), its tail is material (the resampler's
loop-aware reads and continuation padding), and the loop start's sub-block phase is minimised over the k
window plus a PERIOD MENU (the loop may start whole measured periods later — inaudible on sustained
material — which breaks the near-commensurate residue clusters the k window alone can freeze in). The
rounding the grid cannot absorb lands in the attack, never inside the loop. The ARAM downshift ladder
re-solves the same law at each smaller rate target, so the grid stays exact at every budget step, and the
solved rate stays within ±40 % of the target (measured: within half a percent of native for the corpus's
median ~10-13k-sample bodies). The byte leash keeps the copy count honest: extra copies may only refine
the seam on bodies whose own bytes are small.

**Why native rate could never work:** the loop start is `8*PNT - 7` (odd, the predictor word counts) and
the body is a multiple of 8, so no whole number of body copies lands on the 28-sample grid at ρ = 1 — an
exact-grid solution *requires* the small per-sample rate change, with pitch preserved by the storage-rate
fold (`rateTuningShift`) the ARAM policy already used.

**AFTER the fix** (same audit, same corpus sample): zero-padding tails 0, pitch folds 0, and every wrap is
within the source's own seam step plus the block-grid tolerance on all three sets (the remaining >2x rows
— 36/34/34 of CT/FF3/FF4 — are wraps the DS itself makes: looped bodies of evolving texture whose source
`|pcm[loop] - pcm[end-1]|` fails the yardstick before any transcode). The per-row source seam and body
median step are now carried on `NdsTranscodedSample` so the import report and future audits can grade
against what the game itself does.
`nds_import` gate: 163/163; the loop/bank test group: 12/12; isolated full-tree ctest 164/167 with the
three failures attributed (ffx_import/ffx_export: the FFX round's in-flight work; playback_window: segfaults
identically without this change in the isolated tree — environmental, not this diff).

**One honest correction from the round:** the first version of the audit indexed `bank.samples` by the
articulation's raw SPU address (base included) and measured the wrong slots — every early "defect" number
in this section's drafts was garbage until the address law was fixed. The numbers above are from the
corrected measurement, before and after.
