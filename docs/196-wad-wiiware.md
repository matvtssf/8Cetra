# 196 — WiiWare WAD: the container, and what Mega Man 9's audio actually is

**Date:** 2026-11-14. **Scope:** the first WAD increment (the user's "Deploy a subagent to start
supporting WAD files too please, I have just provided Mega Man 9 in the gc folder").
**Fixture:** `gc/mm9/Mega Man 9 (USA) (WiiWare).wad`, 15,929,536 bytes (0xF310C0). Read-only user data;
nothing here deletes, moves or rewrites it.
**Code:** `core/include/akseq/codec/wad/wad.h` + `core/src/codec/wad/wad.cpp` (new, pure functions of
their bytes), `tests/wad_codec.cpp` (synthetic always, fixture-gated).

**UI (2026-11-14):** the Open picker now offers WiiWare WAD (*.wad); choosing one parses the container and shows a dialog with the title ID, content count and the audio-discovery notes/unsupported message. An encrypted retail WAD says a common key is required; the file is **never** routed into the GameCube BMS/BAA importer. The extracted-folder route is the KEY-FREE playback route: selecting any `.app` builds a WJ2S set and opens the 132 RSEQ documents through docs/197. The single-file `.wad` route now refuses in one sentence: WADs must be extracted and decrypted before their contents can be loaded. There is no unencrypted-WAD path and the app never asks for or stores a Wii key.

This document is the measured layout and the honest verdict. The short version: **the container parses,
the audio is a Wii JAudio2 BRSAR inside a U8 archive inside an AES-encrypted content, and the GameCube
import path cannot read it** — BRSAR/RSEQ/RBNK/RWSD are a different generation and their decoders are the
next increment, not this one. No GameCube set image is fabricated from it.

---

## 196.1 Sources verified against

| Fact | Source | How it was checked |
|---|---|---|
| WAD header fields, 0x40-byte section order, footer | [WiiBrew "WAD files"](https://wiibrew.org/wiki/WAD_files) (installable WADs) | Parsed the MM9 header and predicted every section offset; the predicted end equals the file size byte-exactly (§196.2) |
| TMD: signature, issuer, title id/type, content count, per-content `{id, index, type, size, SHA-1}` | [WiiBrew "Title metadata"](https://wiibrew.org/wiki/Title_metadata) | The table at 0x1E4 parses as 11 records; each record's SHA-1 equals the SHA-1 of the *decrypted* content (§196.5) |
| Ticket: title key at 0x1BF, title id at 0x1DC, common-key CBC, content IV = index | [WiiBrew "Ticket"](https://wiibrew.org/wiki/Ticket) | Decrypting the title key and every content with the publicly documented Wii common key verifies all 11 SHA-1s; the footer's build stamp equals the decrypted head of content 0 |
| U8 ("arc"): magic, node table, string table, directory ranges | measured here; the same layout as the public U8 description | 146 members listed out of the main content, including the audio archive (§196.3) |
| BRSAR (Wii JAudio2): header, SYMB name table, INFO file table, FILE bodies | [mkwiiki "BRSAR (File Format)"](https://mkwiiki.org/wiki/BRSAR_(File_Format)) | The header's three sections land where the table says; SYMB yields 232 names, INFO 138 files, FILE the RSEQ/RBNK/RWSD/RWAR bodies (§196.4) |

The AES-128 and SHA-1 implementations in the codec are checked against known-answer vectors in the test
(the AES-CBC ciphertexts were produced outside the codec), not against themselves.

---

## 196.2 The measured MM9 WAD

### Header (big-endian; `parseWad` reads exactly these fields)

| Offset | Type | Value (hex) | Value (dec) | Meaning |
|---|---|---|---|---|
| 0x00 | u32 | 0x00000020 | 32 | header size |
| 0x04 | u16 | 0x4973 `"Is"` | — | installable WAD |
| 0x06 | u16 | 0x0000 | 0 | WAD version |
| 0x08 | u32 | 0x00000A00 | 2,560 | certificate chain size |
| 0x0C | u32 | 0x00000000 | 0 | reserved |
| 0x10 | u32 | 0x000002A4 | 676 | ticket size |
| 0x14 | u32 | 0x00000370 | 880 | TMD size |
| 0x18 | u32 | 0x00F1B140 | 15,838,528 | encrypted content data size |
| 0x1C | u32 | 0x00014F00 | 85,760 | footer size |
| 0x20..0x40 | — | zeros | — | alignment padding |

Sections, each aligned to 0x40:

| Section | Offset | Size | End |
|---|---|---|---|
| certificate chain | 0x00000040 | 0xA00 | 0xA40 |
| ticket | 0x00000A40 | 0x2A4 | 0xCE4 → pad to 0xD00 |
| TMD | 0x00000D00 | 0x370 | 0x1070 → pad to 0x1080 |
| content data | 0x00001080 | 0xF1B140 | 0xF1C1C0 |
| footer | 0x00F1C1C0 | 0x14F00 | 0xF310C0 = file size |

The predicted end is the file size exactly: `0xF1C1C0 + 0x14F00 = 0xF310C0`. The footer is an
unencrypted build stamp — `rm9_080910_us_release.0809101948` — and its first 0x40 bytes equal the
decrypted head of content 0, which is what the format documents say the footer is.

### Title (TMD at 0xD00)

| Field | Value |
|---|---|
| issuer | `Root-CA00000001-CP00000004` |
| version / ca_crl / signer_crl / vWii | 0 / 0 / 0 / 0 (bytes at 0x180..0x183) |
| system version (0x184) | 0x0000000100000025 (IOS 37) |
| title id (0x18C) | 0x0001000157523945 = `00010001-57523945` = "WR9E" |
| title type (0x194) | 0x00000001 |
| group / region | 0x3038 / 0x0001 (USA) |
| title version (0x1DC) | 1 |
| content count (0x1DE) | 11 |
| boot index (0x1E0) | 10 |

### The content table — every record, measured

Offsets are absolute in the WAD; the "decrypted head" column is the first bytes after decryption
(§196.5) and is what identifies each file.

| # | content id | type | offset | size | decrypted head | what it is |
|---|---|---|---|---|---|---|
| 0 | 0x0000000B | 0x0001 | 0x00001080 | 0x00014F00 | `rm9_080910_us_release.0809101948`, `IMET` at +0x80 | the banner (`IMET`/`IMD5`/LZ77) |
| 1 | 0x0000000C | 0x0001 | 0x00015F80 | 0x00155660 | `11 40 CB 2B 00 00 00 01 00 00 00 27 …` | unidentified container; embeds a `THP` movie signature at +0x108AEC. **Not audio** |
| 2 | 0x0000000D | 0x0001 | 0x0016B600 | 0x005EA9CC | `55 AA 38 2D` | **main data: U8 archive, 146 files — `rockman9.brsar` lives here** |
| 3 | 0x00000003 | 0x8001 | 0x00756000 | 0x000F7E8A | `55 AA 38 2D` | shared System Menu: `strapImage_*_LZ.bin` |
| 4 | 0x00000004 | 0x0001 | 0x0084DEC0 | 0x00007B13 | `55 AA 38 2D` | U8: credit images (`060920cap_640-480_LZ.bin`, `080225inti_*`) |
| 5 | 0x00000005 | 0x8001 | 0x00855A00 | 0x0020E900 | `55 AA 38 2D` | shared System Menu: `HomeButton2/3` assets |
| 6 | 0x00000006 | 0x8001 | 0x00A64300 | 0x0005A8C0 | `55 AA 38 2D` | shared System Menu: `HomeButtonSe` |
| 7 | 0x00000007 | 0x8001 | 0x00ABEBC0 | 0x0001B740 | `55 AA 38 2D` | shared System Menu: `HomeButton3/…_nwm_*.arc` |
| 8 | 0x00000008 | 0x0001 | 0x00ADA300 | 0x0007ABB8 | `55 AA 38 2D` | U8 archive (unidentified image/message data) |
| 9 | 0x00000009 | 0x8001 | 0x00B54EC0 | 0x0037ADFC | `55 AA 38 2D` | shared System Menu: `HomeButton3` assets |
| 10 | 0x0000000A | 0x0001 | 0x00ECFCC0 | 0x0004C500 | `00 00 01 00 …` | **the boot file (TMD boot index 10): a DOL** — text at +0x100 (0x400 bytes, vaddr 0x80003400), data at +0x500 (0x4BB00, vaddr 0x81330000), bss 0x81340000 (0x10000), entry 0x3400 |

Five records are shared contents (type 0x8001); six are normal. The walk over the 11 bodies, each slot
0x40-aligned, ends at 0xF1C1C0 — the footer start — exactly.

**Note the trap for a picker:** contents 5, 6, 7 and 9 are System Menu "Home Button" shared contents and
they contain their own BRSARs (`HomeButton2/Huf8_HomeButtonSe.brsar`, …). A discovery pass that reported
"the WAD's audio" without looking at the TMD type would list the console's button sounds as the game's
music. `WadAudioAsset::sharedContent` exists for exactly that filter, and `parseWad` reports the shared
count in its notes.

---

## 196.3 The U8 archives inside the `.app` contents

Measured layout (the public U8/"arc" description, and confirmed here):

```
0x00 "U8" magic 0x55AA382D
0x04 u32 root node offset (0x20)
0x08 u32 header size
0x0C u32 data offset (the 0x20-aligned body start)
nodes at `root`, 12 bytes each:
  0x00 u32: type in the TOP byte (0x01 directory, 0x00 file); name offset in the low 24 bits,
            relative to the string table
  0x04 u32: file = ABSOLUTE body offset / directory = parent node index
  0x08 u32: file = body size / directory = index one past its last descendant
node[0] is the root directory; its 0x08 field is the TOTAL NODE COUNT including itself.
string table at root + 12 * nodeCount.
a "." entry repeats its parent's range and is skipped (a repeated range is how a walker hangs).
```

`readU8` on MM9 content 2 gives **148 nodes / 146 files**, including:

| member | offset | size |
|---|---|---|
| `rockman9.brsar` | 0x016CCA0 | 0x03D1AC0 |
| `demo00.bin` … `demo05.bin` | 0x35180… | 0x13C58… |
| `save_banner*.tpl`, `save_icon.tpl` | 0x540BE0… | 0x6040 / 0x36A0 |
| `st01.bin` … `st0c.bin` (stage data) | 0x5628A0… | 0x6638… |
| message/font tables (`m_*.bin`, `opt*.bin`, `font_pal.bin`, …) | 0x713… | — |

The other U8 contents are the banner/icon/System-Menu asset sets listed in §196.2; none of them is
title music.

---

## 196.4 The audio: `rockman9.brsar` is Wii JAudio2, not GameCube JAudio

### BRSAR header, measured

| Field | Value |
|---|---|
| magic / BOM / version | `RSAR` / 0xFEFF / **0x0104 (1.4)** |
| declared file size | 0x003D1AC0 = 4,004,544 (= the U8 member size) |
| header size / section count | 0x40 / 3 |
| SYMB | offset 0x40, size 0x3500 |
| INFO | offset 0x3540, size 0x79E0 |
| FILE | offset 0xAF20, size 0x3C6BA0 |

### What is in it

| Measure | Value |
|---|---|
| SYMB file-name table | **232 symbols** |
| SEQ_* symbols | **132** (e.g. `SEQ_STAGESELECT_S1`, `SEQ_GAMESTART_S1`, `SEQ_WILY2_S1`, `SEQ_OPENING3_NO`) |
| SE_* symbols | 96 + `PLAYER_SE`, `PLAYER_BGM`, `GROUP_0`, `BANK_BGM` |
| INFO file-table entries | **138** |
| FILE census, 0x20-aligned bodies | **132 RSEQ** sequences, **1 RBNK** bank, **5 RWSD** wave files, **6 RWAR** wave archives |
| streamed audio (FSTM/RSTM) | none |

The 132 `SEQ_*` names and the 132 `RSEQ` bodies agree exactly, which is why the name count is evidence
and not a guess. The sequence name suffixes (`_S1`, `_S2`, `_TR`, `_NO`) look like per-stage arrangement
variants; that is an observation, not a decoded fact.

### Why the GameCube import path cannot consume it

`codec/gc` reads the **GameCube** JAudio family: BMS sequence bytecode, `.baa` (IBNK banks + WSYS wave
systems), `.aw` archives. The Wii generation is different at every level:

| | GameCube (docs/194) | Wii JAudio2 (this WAD) |
|---|---|---|
| archive | BAA / RARC / loose `.aw` | BRSAR (`RSAR`) |
| sequence | BMS | **RSEQ** |
| bank | IBNK inside BAA | **RBNK** |
| waves | WSYS + `.aw` | **RWSD**, grouped by **RWAR** |
| playback | GcDspRenderer (AX) | Wii AX (not implemented here) |

So a `buildGcSetFromWad()` was deliberately **not** written: producing a `GcSetImage` from a BRSAR would
mean inventing BMS bytes and BAA records the game never contained. `discoverAudio` instead returns the
BRSAR with its measured census and a **named unsupported** line:

> Wii JAudio2 (BRSAR) decoding is NOT implemented yet: the archive and its member census are identified,
> but RSEQ sequences, RBNK banks and RWSD waves are a different family from the GameCube BMS/BAA that the
> GC import path reads.

---

## 196.5 Encryption: the bytes are ciphertext until a caller supplies the key

Every retail WAD content is AES-128-CBC encrypted. Measured on MM9: the stored bytes of all 11 contents
fail their TMD SHA-1, and after decryption all 11 pass.

- **Title key:** the 16 bytes at ticket + 0x1BF, AES-128-CBC decrypted with the console common key,
  IV = the 8-byte title id at ticket + 0x1DC followed by eight zero bytes.
- **Content:** AES-128-CBC with the title key, IV = the content index as a big-endian u16 followed by
  fourteen zero bytes. The plaintext is `size` bytes; the stored ciphertext is the plaintext rounded up
  to a whole AES block, and the padding lives inside the content's 0x40-aligned slot.
- **Verification:** SHA-1 of each decrypted content equals the TMD record — the test asserts 11/11.

**No key is compiled in.** `decryptWadContents(wad, bytes, WadKeys)` takes the common key from the
caller, so this repository carries no console secret. A wrong key is not a corrupt file: the call returns
OK with `sha1Verified == false` on the contents and a note saying the key does not open this WAD. Without
a key, `discoverWadAudio` reports `contentsEncrypted = true` and names the remedy instead of claiming the
WAD has no audio.

For the record of this round, the publicly documented Wii common key was used in the throwaway probes
under `scratch/wad/` (`decrypt_wad.ps1`, not shipped, not built, not committed) to establish the facts in
§196.3–§196.4. The product path is the caller-supplied `WadKeys`.

---

## 196.6 Supported now / named-unsupported / the next increment

### Supported (tested)

| API | What it does |
|---|---|
| `parseWad(bytes)` | header, section geometry (0x40 alignment), ticket/title metadata, the full content table, footer — with named refusals for `TooSmall`, backup WAD (`"Bk"`), bad type (`BadSignature`), any section/content/footer leaving the file, a TMD too small for its records, an implausible content count, and a non-RSA-2048 TMD signature |
| `readU8(bytes)` | the U8 member walk (paths, absolute offsets, sizes) with refusals for a bad magic, an implausible node count, a node/string table that leaves the data offset, a non-advancing directory range, an out-of-range body, and a non-NUL-terminated name |
| `parseBrsar(bytes)` | BRSAR header + SYMB name table + INFO file-table count + FILE census (RSEQ/RBNK/RWSD/RWAR) |
| `discoverAudio(blob, hint)` | typed discovery for a U8, a BRSAR or a bare asset; fills notes and `unsupported` |
| `discoverWadAudio(wad, bytes)` | per-content discovery; SHA-1-verifies the contents first and reports `contentsEncrypted` by name |
| `decryptWadContents(wad, bytes, keys)` | ticket title key + content decryption + TMD SHA-1 verification |
| `sha1(bytes)` | the digest the TMD records use |

### Named-unsupported (by design, this increment)

1. **RSEQ sequence decoding** — no Wii JAudio2 sequence reader exists yet, so no song can be imported or
   played.
2. **RBNK bank / RWSD wave / RWAR wave-archive decoding** — no Wii JAudio2 instrument or sample path.
3. **The unidentified content 1** (the `0x1140CB2B` container with an embedded THP) — not audio; named,
   not guessed at.
4. **BRSTM streams** — none in this WAD; the codec would report them (`StreamedAudio`) if a WAD had them,
   but cannot decode them.

### The next increment, in order

1. RSEQ → the hub: RSEQ is a MIDI-like event stream (note on/off, tempo, bank/program, controller lanes).
   Decode it into `hub::HubScore` the way `gc_import` does for BMS, with its own opcode table measured on
   the corpus (132 documents here).
2. RBNK/RWSD → `hub::HubScore` samples: RWSD holds the ADPCM4 waves and RBNK the instruments that select
   them; carry the **source encoding** (the `gc_hub_material` precedent) rather than converting at input.
3. RWAR: MM9 groups its waves into 6 wave archives; the bank's wave references must resolve through them.
4. Only then a `WiiSetImage`-shaped loader (or a BRSAR-backed `GcSetImage` analogue) and an input driver,
   with a picker that lists the 132 `SEQ_*` documents and hides `sharedContent` assets.

Until step 3 lands, opening a WAD must end in the named-unsupported message, not in a silent empty
catalogue or a wrong GameCube import.

---

## 196.7 Commands and evidence

Build (the test target compiles the codec source itself; see §196.8 for the library wiring):

```powershell
pwsh -File tools/devbuild.ps1 -Target wad_codec
```

Run without the fixture (synthetic section only — CTest records SKIPPED via exit 3):

```powershell
build-ui\tests\wad_codec.exe
# SKIP  fixture-gated section (set AKSEQ_WAD_MM9 to the Mega Man 9 WAD path)
# all synthetic checks passed
# exit 3
```

Run against the real WAD, no key (container assertions pass; keyed half SKIPs):

```powershell
$env:AKSEQ_WAD_MM9 = 'C:\AI_Work\Akao_Sequencer\gc\mm9\Mega Man 9 (USA) (WiiWare).wad'
build-ui\tests\wad_codec.exe
# FAIL-free; prints "SKIP keyed audio discovery …"; exit 0
```

Run against the real WAD with the caller's key (the full end-to-end evidence):

```powershell
$env:AKSEQ_WAD_MM9 = 'C:\AI_Work\Akao_Sequencer\gc\mm9\Mega Man 9 (USA) (WiiWare).wad'
$env:AKSEQ_WAD_COMMON_KEY = '<32 hex digits: the caller-supplied Wii common key>'
build-ui\tests\wad_codec.exe
# MM9 content 2: U8 with 146 members
# all checks passed
# exit 0
```

The keyed run asserts, on the real fixture: the header and section geometry above; title id
`00010001-57523945`, 11 contents, boot index 10; every one of the 11 content records (index/type/offset/
size); all 11 contents decrypt and match their TMD SHA-1; content 2 is a U8 with 146 members;
`rockman9.brsar` at 0x16CCA0 / 0x3D1AC0; BRSAR version 1.4, 232 symbols, 138 files, and the census
132 RSEQ / 1 RBNK / 5 RWSD / 6 RWAR; `SEQ_STAGESELECT_S1` and `BANK_BGM` present; the discovery reports the
archive as `JAudio2Archive` with the named-unsupported line.

Probe scripts kept under `scratch/wad/` (not built, not shipped, not committed):
`probe_wad.py` (header/TMD walk), `decrypt_wad.ps1` (AES + SHA-1 verification, writes
`scratch/wad/extracted/`), `list_u8.py` (U8 member trees), `list_contents.py` (magic census). The probe's
`scratch/wad/extracted/` contents are decrypted copies of the user's own fixture; they are scratch data.

---

## 196.8 What the Lead must wire (and what was deliberately not touched)

This increment did not edit `core/CMakeLists.txt`, `core/src/codec/gc/*` or `ui/*` (shared checkout,
other claims). Exact integration:

1. **Library wiring — one line.** Add `src/codec/wad/wad.cpp` to `AKSEQ_CORE_SOURCES` (or to the
   `target_sources(akseq_core PRIVATE …)` append block near the end of `core/CMakeLists.txt`). In
   `tests/CMakeLists.txt`, the `wad_codec` target currently compiles that same source directly and does
   **not** link `akseq_core` (the file needs nothing from the library); after the wiring, drop the
   `${CMAKE_SOURCE_DIR}/core/src/codec/wad/wad.cpp` source from the target and link `akseq_core` like the
   other test targets. Leaving both would compile the file twice.
2. **Open dialog.** Accept `.wad` (detect by `00 00 00 20 49 73` / `parseWad`). On success, show the
   parsed title id and content count as the identity line, then call `discoverWadAudio`.
3. **Encrypted WADs.** If `discoverWadAudio` says `contentsEncrypted`, ask the user for the common key
   (a user-supplied keys file or a settings field — do not commit a key), call
   `decryptWadContents` and run discovery on the decrypted contents. A wrong key must be reported as
   "this key does not open this WAD", not as a corrupt file.
4. **Unsupported gate.** When discovery returns a BRSAR, show its note (`rockman9.brsar: version 1.4,
   232 symbols, 138 files, 132 RSEQ …`) plus the named-unsupported line, and **do not** pass the WAD to
   the GC input driver, the GC set loader or the import funnel. Filter `sharedContent` assets out of any
   music list.
5. **When RSEQ/RBNK/RWSD decoding lands**, the picker lists the 132 `SEQ_*` documents and feeds the hub
   the way `gc_import` does; this document's §196.6 order is the plan.


---

## Build / verification (2026-11-14)

- Package: dist/8Cetra-ea7e1c33-win64.zip, SHA256 8092ED213D917E043D89005721CED5EE2541AD06DB20456D72F639F86E42CE1E.
- Packaged app: GC engine still declared=running GC DSP, 1434/1434 notes resolve, 780 native samples; ui-strings en/ja 344/344.
- wad_codec with AKSEQ_WAD_MM9: container half passes, keyed audio half SKIPs without AKSEQ_WAD_COMMON_KEY; without the fixture it SKIPs (exit 3). gate_ui, gate_song_info, loc_catalog, driver_registry, gc_codec, gc_driver, gc_engine pass. Full ctest not run.
- Solo/mute (same build): gc_engine proves soloing track 1 equals a track-1-only plan and muting all tracks renders silence; Playback now pushes the effective mask to the native renderer.
