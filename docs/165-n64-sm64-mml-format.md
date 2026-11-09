# 165 — Super Mario 64 (Nintendo 64): Audioseq / Music Macro Language format reference

**Status:** reference (format facts). **Date:** 2026-11-08. **Scope:** Nintendo EAD's N64
`Audioseq`/Music-Macro-Language family, specifically the **Super Mario 64 US (NSME) ABI** —
sequence container, MML opcode language, sound banks, VADPCM sample data, and how all of it is
located in a retail ROM.

**Out of scope, deliberately:** the SGI `libaudio`/`ALSeqPlayer` family and the N64 Sound
Tools/`n_audio`/`MusyX` systems (different sound systems; nothing here applies to them). Zelda 64's
Audioseq family is the companion document `docs/166`. Where this doc names those systems it is only to
say "do not apply this doc to them".

**How this document was produced (method, so it can be re-run):**

* Primary source: Nintendo EAD/SM64's own code, via the matching decompilation
  `scratch/n64/decomp/sm64/` (gitignored shallow clone of `n64decomp/sm64`). Line citations in
  this doc are against the checkout at commit `9921382` ("ique hotfix"). The decomp builds a
  byte-identical US ROM (the repo pins `sm64.us.sha1`).
* Measured source: the user's read-only fixture `Mario64N64/Super Mario 64 (USA).z64`
  (8,388,608 bytes, sha1 `9bef1128717f958171a4afac3ed78ee2bb4e86ce`, which equals
  `scratch/n64/decomp/sm64/sm64.us.sha1` [V]).
* All census/validation numbers in this doc were produced by four scripts written for this round,
  checked into `scratch/n64/work/sm64/` (gitignored, read-only inputs):
  `census.py` (sequence walker/census), `bankparse.py` (ctl/tbl/VADPCM parser+validator),
  `asmcheck.py` (assembles the checked-in disassembly of sequence 0 and compares it to the ROM),
  `validate.py` (runs the decomp's own `tools/seq_decoder.py` over the corpus and builds the
  VADPCM test vectors).
* Community corroboration, marked [C]: the seq64 project's SM64 ABI XML
  `scratch/n64/decomp/seq64/abi/1 - SM64.xml` (GPL-3; cited for *names and cross-checks only*,
  nothing copied into this doc or into 8Cetra) and the decomp's `tools/seq_decoder.py` mnemonic
  set, which is itself derived from the same engine code.

**Evidence tags** follow `docs/README.md`: **[V]** = verified against a primary source or measured
locally, with the exact location cited; **[C]** = community/reconstructed claim, plausible but not
authoritative; **[?]** = to verify — listed in §15 rather than silently assumed.

---

## 0. Reader's summary — the 20 facts you need before writing a parser

1. The US ROM stores three independent sound blobs back-to-back: **`.ctl` (bank control data)** at
   ROM `0x57B720` (97,856 B), **`.tbl` (raw VADPCM sample data)** at `0x593560` (2,216,704 B), and
   **`gMusicData` (all 35 sequences)** at `0x7B0860` (114,112 B) [V, §2].
2. All three blobs start with the same `ALSeqFile` header: `s16 magic; s16 count;
   {s32 offset; u32 len}[count]`, header padded to 16 bytes, `offset` relative to the blob start
   [V, §2.3]. Magic is 1 for `.ctl`, 2 for `.tbl`, 3 for `gMusicData` [V].
3. A *sequence* is a byte stream interpreted in four nested contexts: **sequence → channel →
   layer**, plus **envelope** data blocks. The engine plays only one sequence per "player"; SM64
   uses three players (0 = level BGM, 1 = misc/jingle, 2 = sound effects) [V, §3.1].
4. Sequence 0 is the **SFX program** (a dispatch program that every sound ID jumps through);
   sequences 1–0x22 are music/cutscene music [V, §3.2, §12].
5. Script bytes are opcodes with variable-length operands. Delays, loop counts, note lengths, gate
   lengths and a few other operands use the **compressed u16** ("var") encoding: 1 byte if
   < 0x80, else 2 bytes with bit 7 of the first byte set. Addresses are always **big-endian u16
   byte offsets from the start of the sequence** [V, §5].
6. The engine advances once per **audio update**; `gAudioUpdatesPerFrame = 4` and there are 60
   video frames per second, so the script tick rate is nominally 240 Hz
   (comment `src/audio/seqplayer.c:2737`) [V]. A `delay 1` = one tick.
7. Tempo is `seq_settempo` in **beats per minute**, stored internally as `BPM * 48`
   (`TATUMS_PER_BEAT = 48`) [V]. The comparator is `gTempoInternalToExternal = 14360` on US, so
   one tick lasts `14360/(240·48·BPM)` s = **1246.5/BPM ms** (10.39 ms at 120 BPM) [V, §9].
8. Notes: the *layer* note opcodes are `0x00/ph`, `0x40/ph`, `0x80/ph`, where `ph` is the low 6
   bits of the opcode byte = the note number 0–63; the full pitch adds sequence + channel + layer
   transposition [V, §6.3].
9. Instruments: byte `0x00–0x7E` = index into the bank's `instrument_list`;
   `0x7F` = percussion (drum index = note + transpositions); `0x80–0x83` = synthetic
   sawtooth/triangle/sine/square wave; `0xFF` has special release semantics [V, §7.4].
10. Channels have 4 layers used as independent monophonic note streams; a layer's delay/running
    length is the note's length in ticks, and its `gate` byte scales the sounding duration
    (`duration = gate*length/256` ticks) [V, §7.2].
11. `.ctl` = everything about a bank **except** sample bytes: 38 bank records, each with a
    16-byte header `{u32 numInstruments; u32 numDrums; u32 sharedSampleBankFlag; u32 BCD date}`,
    then an instrument offset table, drum offset table, and the actual sample/instrument/drum/
    envelope/codebook/loop structs, all addressed by **offsets relative to the 16-byte-block
    start** except `sampleAddr`, which is an offset into the `.tbl` sample-bank blob [V, §10].
12. `.tbl` = 38 entries, one per bank id, each pointing at that bank's **sample-bank blob**; 14
    distinct blobs are shared by the 38 banks. A sample's ROM address =
    `0x593560 + tbl_entry_offset(bank) + sampleAddr` [V, §10.3].
13. Samples are **VADPCM**: 9-byte frames = 1 header byte (high nibble = scale exponent, low nibble
    = predictor) + 8 bytes = 16 signed 4-bit codes; 16 samples per frame; a bank stores a
    codebook (`order`, `npredictors`, `npredictors*order*8` s16 coefficients) and a loop record
    (`start`, `end`, `count`, `pad`, then 16 s16 state words when looping) [V, §11].
14. The decode is an order-N all-pole predictor over 8-sample groups with a derived
    position-dependent coefficient table; the exact algorithm is in §11.3 and is validated below
    with a hand-built vector plus 135/135 real loop-state matches [V].
15. The 16-bit `soundref` dispatch tables in sequence 0 are indexed by sound ID and hold
    sequence-relative u16 offsets of channel scripts; `chan_dyncall` jumps through them
    [V, §12].
16. `gBankSetsData` is a 256-byte blob directly after `gMusicData` at ROM `0x7CC620`: a u16 offset
    per sequence id, then `{u8 count; u8 bankIds…}` with the ids in **reverse** order of the
    `sequences.json` bank list, so `chan_setbank 0` selects the *first* listed bank [V, §10.7].
    > **Correction (2026-11-09, implementation round N5).** The PAYLOAD is **160 bytes**, not 256:
    > 35 u16 offsets (70 B) + 35 `{u8 count; u8 bankIds[]}` records (81 B) = 151 B, zero-padded to 160.
    > The 256 figure is the allocated SPAN between `gMusicData`'s end (`0x7CC620`) and the next aligned
    > position (`0x7CC720`) — payload + 96 B of linker padding — so a consumer must bound the blob by its
    > own records (`n64_locate.h`'s `maxBankSetsBytes` is an upper bound, never a size) and must not read
    > the padding. The two chain gaps §2.3's contiguity paragraph has to allow are **inside** the asset
    > lengths: `.ctl`'s last bank record ends **64 B** before the `.tbl` start and `.tbl`'s last sample-bank
    > entry ends **16 B** before `gMusicData` (the shipped locator's `maxBlobPadding` exists for exactly
    > those pads). `ctl_start + ctl_size == tbl_start` and `tbl_start + tbl_size == gMusicData` still hold.
17. Static census of all 35 sequences (113,585 bytes): **0 unknown opcodes, 0 decoder errors**;
    37,182 decoded instruction sites (seq 826 / chan 10,452 / layer 25,799 / envelope 105)
    [V, §13].
18. Everything in this doc is for the **US** version. EU/Shindou/CN move several opcodes and add
    commands; the US values must not be applied to those versions [V, §14].
19. Anything not stored in the ROM (absolute MIDI-note calibration, synthetic-wave parity with GM,
    RSP loop-seam sample accounting) is listed in §15 rather than guessed [?].
20. This doc is self-contained: a reader with the ROM and no N64 knowledge can implement the
    parser from §2 (locate), §5–§8 (decode), §9 (timing), §10–§11 (instruments/samples).

---

## 1. The SM64 audio system in one screen

**Architecture** (all [V], `src/audio/`):

* `sound_init()` loads the three sound blobs (`load.c:1028-1066`) and initialises the three
  sequence players (`seqplayer.c:2798-2850`).
* Every audio update, `process_sequences()` (`seqplayer.c:2738-2755`) runs each enabled sequence
  player: it advances the *sequence* script, then every *channel* script of that player, then
  every *layer* script of every channel; finally `process_notes()` updates every sounding note's
  envelope/playback state.
* A sequence script is a tiny virtual machine: it starts channels; a channel script configures
  volume/pan/instrument/bank and starts up to 4 layers; a layer script is a monophonic note
  stream. Each context has its own program counter, call stack (depth ≤ 4) and loop counters
  (`struct M64ScriptState`, `src/audio/internal.h:231-236`). All three scripts run on the same
  tick, each with its own delay.
* Notes are synthesised by the N64 RSP audio microcode from sample data in the `.tbl`; the
  sequence engine only computes note parameters (freqScale, velocity, pan, envelope pointer,
  ADSR settings) and hands them to the note pool.

**Sound is not one flat mixer.** Three fixed players exist (`src/audio/external.h:17-19`):

| Player | Id | Used for | Notes |
|---|---|---|---|
| `SEQ_PLAYER_LEVEL` | 0 | level background music | fades/priority handled by `external.c` |
| `SEQ_PLAYER_ENV` | 1 | misc music (e.g. puzzle jingle) | |
| `SEQ_PLAYER_SFX` | 2 | sound effects (sequence 0) | channels driven by `soundScriptIO` |

`load.h:17-21` repeats the same assignment in a comment [V]. The number of simultaneous
sequence players is `SEQUENCE_PLAYERS = 3` on US (`internal.h:8-13`) [V].

**Sound-specific constants that matter to a parser** (`src/audio/internal.h`):

| Name | Value | Meaning | Cite |
|---|---|---|---|
| `CHANNELS_MAX` | 16 | channels per sequence player | `internal.h:23` |
| `LAYERS_MAX` | 4 | layers per channel | `internal.h:22` |
| `TATUMS_PER_BEAT` | 48 | tempo internal unit; 1 tick = 1 tatum | `internal.h:42` |
| `TEMPO_SCALE` | `TATUMS_PER_BEAT` (US/JP) | `seq_settempo` byte is multiplied by this | `internal.h:49-53` |
| `SEQUENCE_CHANNELS` / `SEQUENCE_LAYERS` | 32 / 52 on US | global pool sizes | `internal.h:13-19` |
| `MUTE_BEHAVIOR_*` | 0x80 stop script, 0x40 stop notes, 0x20 soften | mute behaviour bits | `internal.h:27-29` |
| `NOTE_PRIORITY_*` | 0 disabled, 1 stopping, 2 min, 3 default | voice stealing priority | `internal.h:37-40` |
| `ATTACK / portamento modes` | 1…5, bit 0x80 = "special" | `PORTAMENTO_IS_SPECIAL` | `seqplayer.c:10-16` |

---

## 2. Locating the bytes in a retail US ROM

### 2.1 The fixture and its identity

`Mario64N64/Super Mario 64 (USA).z64` is a **big-endian z64** image: 8,388,608 bytes and magic
`80 37 12 40` at offset 0 (the z64 magic `0x80371240`; a `.n64` little-endian v64 image would be
`40 12 37 80`, a `.rom` "native" image `37 12 40 80` — none of that applies here). Its sha1 is
`9bef1128717f958171a4afac3ed78ee2bb4e86ce`, byte-identical to `scratch/n64/decomp/sm64/sm64.us.sha1`
[V, measured]. Every offset in this doc is an **absolute file offset into that image**; there is
no copier header, no decompression, no interleaving.

### 2.2 The asset table: `assets.json`

The decomp's `scratch/n64/decomp/sm64/assets.json` is the authoritative map from source filename to
(size, per-version offset). Its sound entries are:

```json
"@sound ctl us":  [97856,   {"us": [5748512]}],
"@sound tbl us":  [2216704, {"us": [5846368]}],
"sound/sequences/us/01_cutscene_collect_star.m64": [619, {"us": [8076816]}],
...
```

* The first element of the array is the asset **size in bytes**; the per-version array's last
  element is the **absolute ROM offset** [V, `assets.json:4155-4174` for samples,
  `assets.json:1096-1129` for the 34 music sequences].
* `@sound ctl us` is **`gSoundDataADSR`** (bank control) — `sound/sound_data.c:1-3` includes
  `sound_data.ctl.inc.c` into that symbol; `@sound tbl us` is **`gSoundDataRaw`**
  (`sound/sound_data.c:5-7`) [V].
* There is no `assets.json` entry for sequence 0, because sequence 0 is checked in as assembly
  (`sound/sequences/00_sound_player.s`) and assembled into `gMusicData`; its bytes are therefore
  located through the `gMusicData` header instead (§2.3) [V].

### 2.3 The four blobs, their headers and the contiguous chain

All three sound blobs begin with the same header, `ALSeqFile` (`include/PR/libaudio.h:6-47`):

```c
typedef struct { u8 *offset; s32 len; } ALSeqData;          // 8 bytes on the 32-bit target
typedef struct { s16 revision; s16 seqCount; ALSeqData seqArray[1]; } ALSeqFile;
void alSeqFileNew(ALSeqFile *f, u8 *base);                  // offset += base, in place
```

* `alSeqFileNew` simply adds the blob base to every stored offset
  (`lib/src/alBnkfNew.c:6-11`) [V]; i.e. **stored offsets are relative to the blob start**.
* The producer pads the header to a 16-byte boundary before the first data entry:
  header size = `align16(4 + 8*count)` bytes (`tools/assemble_sound.py:727-742`) [V]. For 38
  banks this is `align16(4+304) = 320`; for 35 sequences `align16(4+280) = 288`.
* The `revision` field is used as a **type magic**: 1 = `.ctl`, 2 = `.tbl`, 3 = `gMusicData`
  (`assemble_sound.py:10-12`, `727-728`; and the parser below measures exactly those values) [V].
  (The number is not a version number; do not interpret it as one.)

**Measured chain in the US ROM** [V, `census.py` output `out/census.json`]:

| Blob | ROM offset | Size | End | Next blob starts exactly at end? |
|---|---|---|---|---|
| `@sound ctl us` = `gSoundDataADSR` | `0x57B720` (5,748,512) | 97,856 (`0x17E40`) | `0x593560` | yes — equals `.tbl` offset |
| `@sound tbl us` = `gSoundDataRaw` | `0x593560` (5,846,368) | 2,216,704 (`0x21D300`) | `0x7B0860` | yes — equals `gMusicData` offset |
| `gMusicData` (sequences.bin) | `0x7B0860` (8,063,072) | 114,112 (`0x1BDC0`) | `0x7CC620` | yes — `gBankSetsData` follows |
| `gBankSetsData` | `0x7CC620` (8,177,184) | 256 (`0x100`) span, **160 B payload** (see §2.4 correction) | `0x7CC720` | then padding to ROM end |

> **Correction (2026-11-09, implementation round N5).** The size column above is the assets.json ALLOCATED
> SPAN, not the array: the payload is 160 B and the remaining 96 B are padding. The same is true of the two
> record assets: the `.ctl`'s 97,856 B and `.tbl`'s 2,216,704 B include a trailing pad — the last bank
> record ends **64 B** before the `.tbl` and the last sample-bank entry ends **16 B** before `gMusicData`
> (measured by the shipped locator: `ctlPadding == 64`, `tblPadding == 16` on the US build). A record tiler
> must tolerate those pads; requiring its records to sum to the asset length refuses the real ROM.

The first two fits are not luck: `.ctl` + `.tbl` + `gMusicData` + `gBankSetsData` are the four
arrays of `sound/sound_data.c` and the linker places them consecutively. They give a parser two
independent cross-checks: `ctl+ctl_size == tbl` and `tbl+tbl_size == gMusicData` must both hold.

**`gMusicData` header, measured** [V]:

```
offset 0x7B0860: 00 03  00 23   -> revision(magic)=3, seqCount=35
+4:  35 × { s32 offset (from 0x7B0860); u32 stored length (16-aligned) }
      header ends at 0x7B0980 (288 bytes after 0x7B0860)
      entry[0]  = { 288,  13456 }  -> sequence 0 at 0x7B0980, len 13456
      entry[1]  = { 13744, 624 }   -> sequence 1 at 0x7B3E10 (8076816), stored 624
      ...                            (raw size 619, hence 16-aligned to 624)
      entry[34] = { 113792, 320 }  -> sequence 0x22 at 0x7CC4E0
```

* The **stored length is the 16-byte-aligned length**; `assets.json` gives the *raw* (unpadded)
  length. Both appear in this doc's tables; use the stored length to advance, the raw length to
  validate [V: `assemble_sound.py:856-865` + measured].
* Entry `n>0` offsets/lengths must reproduce the `assets.json` slices for
  `sound/sequences/us/NN_*.m64` exactly — verified for all 34 entries [V].
* **Sequence 0 ends the ambiguity**: because `gMusicData` starts at `tbl_end`, a parser can find
  it without scanning: `gMusicData = 0x593560 + 0x21D300`. Then sequence 0 = header + entry[0].
  The first 16 bytes of sequence 0 are
  `D3 60 D5 00 DB 7F DD 78 D7 03 FF 90 00 02 2F 90`:
  `seq_setmutebhv 0x60, seq_setmutescale 0, seq_setvol 127, seq_settempo 120,
  seq_initchannels 0x3FF, seq_startchannel 0, 0x022F, seq_startchannel 1, …` [V, checked
  against `sound/sequences/00_sound_player.s:6-19`].

### 2.4 `gBankSetsData` (the sequence→bank-set map)

160 bytes of payload at `0x7CC620` (a 256-byte allocated span; see the §2.3 correction) [V, measured;
produced by `assemble_sound.py:867-877`]:

```c
// for sequence id s in 0..34:  u16 off[s]        (byte offset into this blob)
// at off[s]:                   u8 count; u8 bankIds[count]   // bank ids in REVERSE json order
```

* 35 sequence records, 46 bank assignments total: 33 one-bank sequences, sequence 0x00 with 11
  banks, sequence **0x0A** with 2 (banks 0x10 and 0x21) — verified byte-for-byte against
  `sound/sequences.json` [V] (docs/170 reports the 2-bank sequence as id 0x10; that is the bank
  *name* `10`, not the sequence id — see §13.5).
* The C consumer indexes it as `bank = gAlBankSets[offset + count - n]`
  (`seqplayer.c:1844`, `1846-1848`), which is why `chan_setbank 0` means "first bank in the JSON
  list": the list is stored reversed and the indexing counts from the back. `sequences.json`'s
  own comment says the same (`sound/sequences.json:2`) [V].

### 2.5 Recipe: extract every sound byte from the ROM (independently re-verified)

```
1. sha1(ROM) == 9bef1128717f958171a4afac3ed78ee2bb4e86ce        # else stop
2. assert ROM[0:4] == 80 37 12 40
3. read assets.json; slice:
     ctl  = ROM[5748512 : 5748512+97856]
     tbl  = ROM[5846368 : 5846368+2216704]
     for each key sound/sequences/us/NN_name.m64:
         seq[id] = ROM[offset : offset+size]                   # 34 files, sizes 134..14313
4. gmusic = tbl_end = 5846368+2216704 = 8063072
5. parse gmusic's ALSeqFile header: magic==3, count==35
     seq0 = ROM[8063072+288 : 8063072+288+13456]
     for id 1..34: assert 8063072+headerEntry[id].offset == assets offset of seq[id]
                   assert headerEntry[id].len == align16(assets size)
6. bank_sets = ROM[gmusic_start + max(entry.offset+entry.len) : +0x100]   # 0x7CC620
7. parse ctl/tbl headers (magic 1 and 2, both count 38), then §10/§11.
```

Every assertion above has been run and passes on the fixture; the counts/offsets printed by the
scripts are in `scratch/n64/work/sm64/out/census.json`, `banks.json` and `summary.txt`.

### 2.6 What the decompilation ships vs what is re-derived

This distinction matters when choosing "read the ROM" vs "read the repo":

| Data | In the ROM? | Decomp source-of-record | Can be extracted directly? |
|---|---|---|---|
| `.ctl` bank control (instruments, drums, envelopes, ADSR, codebooks, loops) | yes, `gSoundDataADSR` @0x57B720 | rebuilt from `sound/sound_banks/*.json` + AIFC by `tools/assemble_sound.py` (`Makefile:628-630`) | yes (this doc's parser does) |
| `.tbl` raw VADPCM sample bytes | yes, `gSoundDataRaw` @0x593560 | rebuilt from `sound/samples/**/*.aiff` via `aifc`/`vadpcm_enc` | yes |
| 34 music sequences | yes, extracted from ROM by the decomp (`assets.json`) | `sound/sequences/us/*.m64` are *generated by extraction*, not checked in | yes |
| sequence 0 | yes, inside `gMusicData` | checked in as `sound/sequences/00_sound_player.s` (hand-disassembled source) | yes, via the `gMusicData` header (§2.3) |
| `gBankSetsData` | yes @0x7CC620 | generated from `sound/sequences.json` at build (`Makefile:641-644`) | yes, but the JSON is easier and equivalent |
| sound bank JSON | no (it is build-time source) | `sound/sound_banks/*.json` | n/a — authoring format, see §10.8 |

[V] for the table above: `sound/sound_data.c:1-17`, `Makefile:501-505/628-651`,
`sound/README.md:1-47`, `sound/sound_banks/` (38 files), `sound/sequences.json`.

---

## 3. Sequence container and dispatch

### 3.1 Sequence ids, names and banks

`include/seq_ids.h:11-48` enumerates the 35 US sequence ids. Ids are used as `seqId & 0x7F`;
bit `0x80` (`SEQ_VARIATION`) marks a *variation* of the same sequence (`seq_ids.h:5-9`) [V].
The game's `seq_player_play_sequence` does:

```c
gSequencePlayers[player].seqVariation = seqId & SEQ_VARIATION;   // 0x00 or 0x80
load_sequence(player, seqId & SEQ_BASE_ID, 0);                   // 0x7F mask
```

(`src/audio/external.c:1725-1765`, US branch at 1750-1763). A sequence reads that bit through
`seq_getvariation`/`seq_subvariation` and picks an alternative channel set with `seq_bgez`
(measured example: `02_menu_title_screen.m64`: `seq_delay 1; seq_getvariation; seq_bgez .seq_76`
— normal play has variation 0 and takes the branch; the alternate arm starts a different set of
channels). The corpus has 2 `seq_getvariation` and a single `seq_bgez`/`seq_bltz` pair [V, §13].

Sequence → bank-set mapping (`sound/sequences.json:1-38`) [V]:

| Id | File (decomp) / name | BGM use (from `seq_ids.h`) | Banks |
|---|---|---|---|
| 0x00 | `00_sound_player` | SFX program (not music) | `00,01_terrain,02_water,03,04,05,06,07,08_mario,09,0A_mario_peach` (11) |
| 0x01 | `01_cutscene_collect_star` | star collect cutscene | `22` |
| 0x02 | `02_menu_title_screen` | title screen (also game-over variation) | `11` |
| 0x03 | `03_level_grass` | grass levels | `22` |
| 0x04 | `04_level_inside_castle` | inside castle | `0E` |
| 0x05 | `05_level_water` | water levels | `13` |
| 0x06 | `06_level_hot` | hot levels | `0F` |
| 0x07 | `07_level_boss_koopa` | Bowser levels | `12` |
| 0x08 | `08_level_snow` | snow levels | `0B` |
| 0x09 | `09_level_slide` | slide levels | `0D` |
| 0x0A | `0A_level_spooky` | spooky levels | **`10`, `21`** (2) |
| 0x0B | `0B_event_piranha_plant` | piranha-plant sleep music | `14_piranha_music_box` |
| 0x0C | `0C_level_underground` | underground | `15` |
| 0x0D | `0D_menu_star_select` | star select | `16_course_start` |
| 0x0E | `0E_event_powerup` | powerup | `17` |
| 0x0F | `0F_event_metal_cap` | metal cap | `18` |
| 0x10 | `10_event_koopa_message` | Koopa message | `12` |
| 0x11 | `11_level_koopa_road` | Koopa road | `19` |
| 0x12 | `12_event_high_score` | high score | `1F` |
| 0x13 | `13_event_merry_go_round` | merry-go-round | `21` |
| 0x14 | `14_event_race` | race fanfare | `1A` |
| 0x15 | `15_cutscene_star_spawn` | star spawn | `0E` |
| 0x16 | `16_event_boss` | stage boss | `1B` |
| 0x17 | `17_cutscene_collect_key` | key collect | `1A` |
| 0x18 | `18_event_endless_stairs` | endless stairs | `1C_endless_stairs` |
| 0x19 | `19_level_boss_koopa_final` | final Bowser | `1D_bowser_organ` |
| 0x1A | `1A_cutscene_credits` | credits | `25` |
| 0x1B | `1B_event_solve_puzzle` | puzzle solved | `14_piranha_music_box` |
| 0x1C | `1C_event_toad_message` | Toad message | `20` |
| 0x1D | `1D_event_peach_message` | Peach message | `1E` |
| 0x1E | `1E_cutscene_intro` | intro | `1B` |
| 0x1F | `1F_cutscene_victory` | victory | `1A` |
| 0x20 | `20_cutscene_ending` | ending | `23` |
| 0x21 | `21_menu_file_select` | file select | `24` |
| 0x22 | `22_cutscene_lakitu` | Lakitu cutscene (not in JP ROM) | `1B` |

Bank names above are `sound_banks/<name>.json` basenames = bank ids 0x00…0x25 (§10). The full
compact table with raw sizes, aligned lengths and measured ROM offsets is §13.2.

### 3.2 Sequence 0 = the SFX program; sequences 1–0x22 = music

Sequence 0 is not music. It is the program that turns a **sound id** into a short channel script:

1. `sound_init()` loads sequence 0 on the SFX player:
   `seq_player_play_sequence(SEQ_PLAYER_SFX, SEQ_SOUND_PLAYER, 0)`
   (`external.c:2722`; `SEQ_SOUND_PLAYER` = 0, `seq_ids.h:12`) [V].
2. Its sequence script starts 10 channels (0–9) and then loops forever with `seq_delay 20000;
   seq_jump` (`00_sound_player.s:6-28`) [V].
3. To play a sound, the game writes the sound id into the target channel's I/O slot 4 and a
   trigger into slot 0 (`external.c:1383-1384`, `soundScriptIO[4] = soundId; soundScriptIO[0] = 1`)
   [V].
4. The channel script polls slot 0 (`chan_ioreadval 0`; slots 0–3 auto-clear when read,
   `seqplayer.c:2140-2146`), then does `chan_setval 0; chan_ioreadval 4; chan_dyncall`
   (`00_sound_player.s:75-100`) [V]. `chan_dyncall` indexes the channel's dynamic table
   (`chan_setdyntable`) with the sound id and jumps to the u16 offset stored there
   (`seqplayer.c:1938-1960`) [V].
5. The 8 dynamic tables of sequence 0 are the `soundref` tables: they hold 624 u16
   sequence offsets in total (112+56+64+128+40+128+32+64) [V, §12].

So a music importer must treat sequence 0 as an **instrument/SFX definition table**, not as a
song; the SFX inventory itself is in `include/sounds.h`: **483 `#define SOUND_*` lines = 477
unique names** (counted by grep `^#define\s+SOUND_\w+`; the same definition docs/170 uses)
[V].

### 3.3 Players, preload and fades

* `load_sequence(player, seqId, async)` (`load.c:833-841`) allocates a `gSeqLoadedPool` slot of
  `align16(len)` bytes and DMAs the sequence (`load.c:670-723`; sequences ≤ 0x40 bytes are loaded
  synchronously) [V].
* Loading a sequence also loads its bank-set's banks immediately
  (`load_banks_immediate`, `load.c:766-799`) and records the last bank as the player's
  `defaultBank[0]`; channels inherit that bank at init (`seqplayer.c:230`) [V].
* Fade/mute state is per player: `seqPlayer->fadeVolume`, `fadeVelocity`, `fadeRemainingFrames`,
  `muted`, `muteBehavior`, `muteVolumeScale` (`internal.h:239-315`, `effects.c:84-145`,
  `seqplayer.c:2556-2581`) [V]. A sequence can drive its own volume with `seq_setvol` /
  `seq_changevol`, and the game can dim a player without touching the sequence.

---

## 4. Script structure (the four contexts)

### 4.1 Contexts and how they are entered

| Context | Entry point | Created by | Ends when |
|---|---|---|---|
| sequence | offset 0 of the loaded sequence | `load_sequence` (script state `pc=seqData`, `depth=0`) | `seq_end` at depth 0 |
| channel | any offset in the same sequence | `seq_startchannel` / `chan_startchannel` | `chan_end` at depth 0, or a `chan_end` pop when called; `chan_hang` freezes it |
| layer | any offset in the same sequence | `chan_setlayer` / `chan_dynsetlayer` | `layer_end` at depth 0 (also generated `layer_end`-free streams stop at EOF) |
| envelope | any offset in the same sequence | `chan_setenvelope` | a terminating entry (delay 0, −1, −2, −3) |

All four address spaces use the same **sequence-relative u16 offset** convention [V,
`seqplayer.c:274-304` (`sequence_channel_enable` sets `pc` from the address operand),
`seq_channel_set_layer` (layer `pc`), `chan_setenvelope` (envelope pointer),
`seqplayer.c:1867-1869`, `1664-1666`]. Envelope "addresses" are raw pointers used by the ADSR
state machine, not code addresses — see §8.

### 4.2 The script state (`struct M64ScriptState`)

```c
struct M64ScriptState {
    u8 *pc;              /* current instruction pointer, sequence-relative after alSeqFileNew */
    u8 *stack[4];        /* call/loop return addresses; depth <= 4 (no runtime guard on US)   */
    u8 remLoopIters[4];  /* per-depth loop counters; a loop count of 0 means 256               */
    u8 depth;            /* current call/loop nesting depth                                    */
};  // size 0x1C
```

[V, `src/audio/internal.h:231-236`; the "0 means 256" comes from the `u8` decrement in
`seq_loopend`/`chan_loopend`/`layer_loopend`.]

Sequence, channel and layer each keep one `M64ScriptState` (`SequencePlayer`, `SequenceChannel`,
`SequenceChannelLayer` structs, `internal.h:239-570`). Layer state additionally holds the note
controller: `delay`, `duration`, `noteDuration`, `playPercentage`, `velocitySquare`,
`freqScale`, `sound`, `instrument`, `adsr`, `pan`, `portamento` (`internal.h:484-560`) [V].

### 4.3 Tick model, delays, and the one-instruction-at-a-time rule

`process_sequences()` is called once per audio update; the source comment says "This runs 240
times per second" (`seqplayer.c:2737`) with 4 updates per 60 Hz frame (`gAudioUpdatesPerFrame`,
`load.h:53`) [V].

Per update, for each enabled sequence player (`seqplayer.c:2738-2755`):

1. `sequence_player_process_sequence` (`seqplayer.c:2232-2735`):
   `tempoAcc += tempo; if (tempoAcc < gTempoInternalToExternal) return; tempoAcc -= …;` — i.e. a
   player only *ticks* when its tempo accumulator crosses the threshold (§9).
   Then, if `delay == 0`, it executes sequence commands in a `for(;;)` loop until a command that
   ends the tick (`seq_delay`, `seq_delay1`), until `seq_end` at depth 0, or until a `seq_jump`.
   Otherwise it decrements the delay by 1 [V, `seqplayer.c:2343-2721`].
2. Then every valid channel of the player is processed (`seqplayer.c:2724-2734` →
   `sequence_channel_process_script`, `seqplayer.c:1488-2230`): if its `delay != 0` it is
   decremented and the script is only executed when the delay reaches 0
   (`seqplayer.c:1518-1523`); `chan_delay1` ends the tick; `chan_delay` sets the delay and ends
   the tick; `chan_hang` sets `stopScript` permanently [V].
3. At the end of channel processing, every started layer is processed
   (`seqplayer.c:2225-2229` → `seq_channel_layer_process_script`, EU-readable copy
   `seqplayer.c:460-965`, US build uses the copt-inlined copy
   `src/audio/copt/seq_channel_layer_process_script_copt.inc.c`, included at
   `seqplayer.c:972-975`). If `layer->delay > 1` it decrements and returns; when the remaining
   delay drops to `layer->duration` the note is released (gate ends)
   (`seqplayer.c:500-507`) [V].

Consequences a parser must reproduce:

* **Several commands run in the same tick** until a delay/end/jump; one tick can execute a dozen
  commands.
* `delay 1` still costs one tick (the delay path always ends the tick).
* A note command itself sets `layer->delay` and ends the tick's script advance for that layer.
* `value` (see §4.6) lives only inside one context's tick-exit processing, not in the saved script
  state.

### 4.4 Loops, calls, branches, break, hang

* `loop N` (`0xF8`): pushes return address at current depth, sets `remLoopIters[depth] = N`, depth++.
  N=0 means 256 iterations [V, `seqplayer.c:552-558/1590-1600/2406-2416`].
* `loopend` (`0xF7`): `if (--remLoopIters[depth-1] != 0) pc = stack[depth-1]; else depth--;`
  [V, `seqplayer.c:560-566/1602-1609/2418-2425`].
* `call addr` (`0xFC`): push return address, `pc = seqData + addr`, depth++ [V].
* `end` (`0xFF`): if depth==0 the context is disabled/finished; else `pc = stack[--depth]`
  (return from call) [V].
* `jump addr` (`0xFB`): `pc = seqData + addr` (no stack interaction) [V].
* `beqz/bltz/bgez` (seq 0xFA/0xF9/0xF5, chan same values): read u16 addr; condition on the
  `value` scratch; jump if the condition holds, otherwise fall through [V, `seqplayer.c:1615-1630`,
  `2427-2442`].
* `break` (`0xF6`, channel only): `depth--` and then *fall through to the next instruction*, i.e.
  "cancel the innermost loop/call frame without jumping" [V, `seqplayer.c:1611-1613`].
* `hang` (`0xF3`, channel only): sets `seqChannel->stopScript = TRUE`; the channel stops executing
  its own script forever but its layer scripts keep running (`seqplayer.c:1504-1511`,
  `1541-1544`) [V].
* Stack overflow is not guarded in the retail code (the guard expressions are `if (0 && …)`,
  e.g. `seqplayer.c:544`, `1578`, `2395`) — a malformed sequence crashes/overwrites; a decoder
  should bound depth itself [V].

### 4.5 Addresses, references and static decoding

For a *static* (never-executed) parse — the only way to census bytes — the decoder should follow
the same reference graph a disassembler uses:

1. Start each sequence at offset 0 in context `seq`.
2. For each instruction, record/recurse into: `seq_startchannel`/`chan_startchannel` → a channel
   script; `chan_setlayer`/`chan_dynsetlayer` → a layer script; `chan_setenvelope` → an envelope
   block; `call`/`jump`/conditional branches → continuation in the same context;
   `chan_setdyntable` → a u16 table whose entries are channel-script offsets (only sequence 0 uses
   this, with the 8 known tables of §12).
3. Do not treat `chan_readseq`/`chan_writeseq` targets as code (they read/patch *data* bytes), nor
   the `setshortnote*table` targets (16-byte u8 tables).
4. Stop a stream at `end` at depth 0, at `jump`, at `hang`; maintain loop depth for `end`
   semantics; never recurse twice into the same (context, offset).
5. Everything not reached is **data/unused**. In the retail US corpus that is 592 bytes
   (0.52 %), e.g. `03_level_grass.m64 +0x7E = D6 0F C1 FF` — a dead four-byte fragment
   [V, §13.4]. A loader does not need to execute them.

This method yields exactly one opcode interpretation per (context, offset) and is the method used
for this doc's census (§13). `tools/seq_decoder.py` (the decomp's own disassembler) uses the same
graph, with one difference: it also decodes a handful of hand-listed "unused" regions in sequence 0
(`seq_decoder.py:589-662`, US list) whose instructions jump back into live code [V].

### 4.6 The `value` scratch register

Sequence- and channel-context scripts have a 32-bit scratch value in the engine's stack frame
(`s32 value`/`sp38`, `seqplayer.c:1495-1497`, `2239-2240`). It is written by `setval` and by the
test commands (`testchdisabled`, `testlayerfinished`, `ioreadval`, `readseq`, `getvariation`,
`dynTable` lookups) and read by `subtract`, `bitand`, `beq/blt/bgez`, `dyncall`, `writeseq`,
`dynsetdyntable`, `dynsetlayer`, `readseq`, `iowriteval*`, `ioreadval*`. It is **not part of
`M64ScriptState`**: it does not survive a call, and in the retail binary it is an uninitialised
stack slot whose contents between ticks are whatever the previous call left there. Well-formed
scripts set it in the same tick in which they test it (observed patterns in sequence 0:
`chan_setval 0; chan_ioreadval 0; chan_beqz …`). Treat it as per-tick/undefined across ticks
[?] — listed in §15.

### 4.7 Large-notes vs short-notes mode

A channel starts in **short-notes mode** (`seqChannel->largeNotes = FALSE`,
`seqplayer.c:40`). `chan_largenoteson` (`0xC4`) selects **large-notes mode**; the two modes give the
three layer note opcodes *different operand layouts* (§6.3). Every SM64 music sequence and sequence
0 enables large notes before starting layers (230 `chan_largenoteson` in the corpus; e.g.
`03_level_grass.m64` channel script `C4 90 02 AC …`) [V]. `chan_largenotesoff` (`0xC3`) exists but
never occurs in the US corpus [V]. The decomp's disassembler forces large mode
(`tools/seq_decoder.py:334-336`) [V, C].

### 4.8 Envelope blocks

An envelope is not an instruction stream; it is an array of 4-byte big-endian records
`{ s16 delay; s16 arg; }` (`struct AdsrEnvelope`, `internal.h:150-153`) terminated by a
`delay` in `{0, -1, -2, -3}` (`ADSR_DISABLE/HANG/GOTO/RESTART`, `effects.h:23-26`). Details in
§8.1. `chan_setenvelope` stores a pointer to the first record; the ADSR state machine walks the
records one per tick per active note (`effects.c:402-448`) [V].

---

## 5. Byte-level encoding rules

### 5.1 Opcode matching with a masked low nibble/bits field

Some opcode families put an argument in the **low bits of the opcode byte itself**. In the
decompiler's own table (`tools/seq_decoder.py:4-140`) these are written as `'bits:N'`; the
disassembly macros emit the byte as `base + argument` (`include/seq_macros.inc`). The general
matching rule, which a decoder must implement, is:

```
byte b
for nbits in 0..8:
    if (b & ~((1<<nbits)-1)) is a known opcode base:
        if that opcode's declared bit-width == nbits: match (low nbits are the argument)
    clear bit nbits of b and try the next larger nbits
```

(or, equivalently, "check the longest suffix mask that resolves"). The families are:

| Context | Masked opcodes | Low-bit meaning |
|---|---|---|
| sequence | `0x00+` testchdisabled, `0x50+` subvariation, `0x70+` setvariation, `0x80+` getvariation (all `bits:4`), `0x90+` startchannel (`bits:4`) | channel/variation number 0–15 |
| channel | `0x00+` testlayerfinished, `0x10+` startchannel, `0x20+` disablechannel, `0x30+` iowriteval2, `0x40+` ioreadval2, `0x50+` ioreadvalsub, `0x60+` setnotepriority, `0x70+` iowriteval, `0x80+` ioreadval, `0x90+` setlayer, `0xA0+` freelayer, `0xB0+` dynsetlayer (all `bits:4`) | layer index 0–3, channel index 0–15, I/O slot 0–15 or note priority 1–15, per command |
| layer | `0x00+` notedvg, `0x40+` notedv, `0x80+` notevg (`bits:6`), `0xD0+` shorttablevel, `0xE0+` shorttablegate (`bits:4`) | note number 0–63; short-note table index 0–15 |

Masked opcodes have **no extra operand byte for the masked field**; the remaining operands follow
[V, `include/seq_macros.inc` macro bodies and `src/audio/seqplayer.c` handlers; the same convention
appears in `tools/seq_decoder.py:37-41/93-105/126-134`].

### 5.2 `var` — compressed u16

Used by delays, note lengths, gate defaults, and `chan_setdyntable`-adjacent values:

```c
u16 read_var(u8 **pc) {
    u16 v = *(*pc)++;
    if (v & 0x80) { v = (u16)((v << 8) & 0x7F00); v = *(*pc)++ | v; }
    return v;
}
```

[V, `src/audio/seqplayer.c:415-422` (`m64_read_compressed_u16`); macro form
`include/seq_macros.inc:689-701`.]

| Encoded value | Bytes | Notes |
|---|---|---|
| 0x00–0x7F | `xx` | one byte |
| 0x80–0x7FFF | `8x xx` where `x` carries bits 8–14 | two bytes; e.g. 0x180 = `81 80`, 0x200 = `82 00`, 0x7FFF = `FF FF` |
| > 0x7FFF | cannot be encoded | parser must reject |

The value `0x80` therefore encodes as `80 80` (not `80 00`). This is the single most common
byte-level mistake in SM64 sequence parsers.

### 5.3 Addresses

All address operands are **u16 big-endian byte offsets from the start of the same sequence**, never
from the current instruction, and never bank-relative. This includes startchannel/startlayer,
call/jump/branch targets, `setdyntable`, `setenvelope`, `readseq`, `writeseq`,
`setshortnotevelocitytable`, `setshortnotedurationtable` [V, all handlers in
`src/audio/seqplayer.c` compute `seqPlayer->seqData + operand`]. The bank load stored the sequence
contents in a pool block; nothing is relocated inside the sequence, so the offsets are valid as
stored [V, `load.c:670-723`].

### 5.4 Operand order and widths

Operands are always read **in the order they are listed in the macro bodies**; multi-byte
operands are big-endian (`u16` = high byte first). There is no alignment padding inside scripts;
instruction boundaries can be odd addresses. Two commands have data-dependent operand layout:

* layer `portamento` (`0xC7`): `u8 mode`, `u8 target`, then **`u8 time` if bit 0x80 is set in
  `mode`, otherwise `var` time** [V, `seqplayer.c:649-670`;
  `include/seq_macros.inc:451-458` and `tools/seq_decoder.py:116`].
* layer note opcodes: the first operand of `0x00+`/`0x40+` in large mode is `var`; in short mode
  `0x40+`/`0x80+` have no operands at all (§6.3).

### 5.5 What a strict parser should do with an unknown opcode

The retail engine silently ignores an unknown opcode byte in sequence/chan/layer context (its
`default:` branches just print and continue with **no operand consumption**, e.g.
`seqplayer.c:688-700` for layers, `2658-2661` for the sequence player), which desynchronises the
stream. A parser should therefore treat any byte that does not match an opcode as a **hard error**
and report the (context, offset, byte), not attempt to continue. In the US corpus that never
happens: this doc's walker and the decomp's disassembler both report 0 unknowns over all 35
sequences, and the decomp's disassembler additionally reports 0 errors/references
(§13.3) [V].

---

## 6. Opcode reference

Legend for the tables:

* **byte** = the opcode byte; for masked families the displayed byte is the base, and `+n`/`bits`
  says how the low bits carry the argument.
* **operands** lists the bytes after the opcode, in order. `u8`, `s8`, `u16`, `var` (§5.2),
  `addr` (=u16 sequence offset). "—" = none.
* **semantics** is what the engine does; variable names match the decomp's field names
  (`internal.h`) so code citations can be followed.
* **n** = number of occurrences in all 35 US sequences (0 = present in the format/engine but unused
  in this corpus); `s0` = occurrences in sequence 0 alone. Full per-sequence totals are §13.2.
* Citations are to the US semantics in `src/audio/seqplayer.c`; the layer handler's readable
  equivalent is the EU branch at `seqplayer.c:460-965`, the US build inline at `972-975`. Where
  the two differ, US-specific behaviour is noted.

### 6.1 Sequence-context opcodes

| byte | mnemonic (`seq_macros`/seq64) | operands | semantics | n | s0 |
|---|---|---|---|---|---|
| `FF` | `seq_end` | — | depth 0: disable the player (`sequence_player_disable`); depth>0: return from call | 15 | 0 |
| `FE` | `seq_delay1` | — | set player delay = 1 tick, end tick | 0 | 0 |
| `FD` | `seq_delay` | var | set player delay = D ticks, end tick | 98 | 1 |
| `FC` | `seq_call` | addr | push return, jump to addr (depth++) | 0 | 0 |
| `FB` | `seq_jump` | addr | pc = addr, no stack change | 21 | 1 |
| `FA` | `seq_beqz` | addr | if `value == 0` jump | 0 | 0 |
| `F9` | `seq_bltz` | addr | if `value < 0` jump | 1 | 0 |
| `F8` | `seq_loop` | u8 N | push return, set loop counter (0 ⇒ 256), depth++ | 0 | 0 |
| `F7` | `seq_loopend` | — | loop counter--; repeat or pop | 0 | 0 |
| `F5` | `seq_bgez` | addr | if `value >= 0` jump | 1 | 0 |
| `F2` | `seq_reservenotes` | u8 N | clear player note pool, fill with N notes | 0 | 0 |
| `F1` | `seq_unreservenotes` | — | clear player note pool | 0 | 0 |
| `DF` | `seq_transpose` | s8 | `transposition = 0` then `transposition += arg` | 0 | 0 |
| `DE` | `seq_transposerel` | s8 | `transposition += arg` | 0 | 0 |
| `DD` | `seq_settempo` | u8 bpm | `tempo = bpm * 48` (clamp: ≤ `gTempoInternalToExternal`, ≥1) | 63 | 1 |
| `DC` | `seq_addtempo` | s8 | `tempo += arg * 48` (US/JP; SH reuses it as tempo-add) | 0 | 0 |
| `DB` | `seq_setvol` | u8 v | player volume state machine; state 0: `fadeVolume = v/127` | 36 | 1 |
| `DA` | `seq_changevol` | s8 d | `fadeVolume += d/127` (US/JP; EU/SH reuses it as fade state) | 0 | 0 |
| `D7` | `seq_initchannels` | u16 bits | for each of 16 bits: disable old channel object and allocate/init a fresh one | 36 | 1 |
| `D6` | `seq_disablechannels` | u16 bits | disable the channels whose bits are set | 15 | 0 |
| `D5` | `seq_setmutescale` | s8 | `muteVolumeScale = arg/127` | 3 | 1 |
| `D4` | `seq_mute` | — | `muted = TRUE` | 0 | 0 |
| `D3` | `seq_setmutebhv` | u8 | player `muteBehavior` bits (0x80 stop script, 0x40 stop notes, 0x20 soften) | 35 | 1 |
| `D2` | `seq_setshortnotevelocitytable` | addr | u8×16 table address for short-note velocities (defaults `data.c:162-165`) | 0 | 0 |
| `D1` | `seq_setshortnotedurationtable` | addr | u8×16 table address for short-note gates (defaults `data.c:167-170`) | 0 | 0 |
| `D0` | `seq_setnoteallocationpolicy` | u8 | player note-allocation policy | 0 | 0 |
| `CC` | `seq_setval` | u8 | `value = arg` | 0 | 0 |
| `C9` | `seq_bitand` | u8 | `value &= arg` | 0 | 0 |
| `C8` | `seq_subtract` | u8 | `value -= arg` | 0 | 0 |
| `D8`,`D9` | (none) | — | **US/JP no-ops** (cases exist in the switch, no operands) | 0 | 0 |
| `90+bits` | `seq_startchannel` | addr | `sequence_channel_enable(player, bits, addr)` — start/restart channel | 500 | 10 |
| `80+bits` | `seq_getvariation` | — | `value = player->seqVariation` (0 or 0x80) | 2 | 0 |
| `70+bits` | `seq_setvariation` | — | `player->seqVariation = value` | 0 | 0 |
| `50+bits` | `seq_subvariation` | — | `value -= player->seqVariation` | 0 | 0 |
| `00+bits` | `seq_testchdisabled` | — | `value = channels[bits]->finished` | 0 | 0 |

Engine evidence: `seqplayer.c:2232-2735` (all cases), tempo clamp at `2484-2508`,
`sequence_player_init_channels`/`disable_channels` at `210-272`, note-pool calls at `2459-2474`,
`seqVariation` at `2680-2702` [V]. EU/SH relocate `reservenotes`/`unreservenotes`
(`seq_macros.inc:158-195`, `seqplayer.c:1647-1662`) and change `DA/DC` semantics — see §14.

### 6.2 Channel-context opcodes

| byte | mnemonic | operands | semantics | n | s0 |
|---|---|---|---|---|---|
| `FF` | `chan_end` | — | depth 0: disable channel (+free layers); depth>0: return from call | 947 | 457 |
| `FE` | `chan_delay1` | — | end this tick's script advance (delay stays 0 ⇒ next tick continues) | 8 | 8 |
| `FD` | `chan_delay` | var | set channel delay = D ticks, end tick | 2703 | 4 |
| `FC` | `chan_call` | addr | push return, jump, depth++ | 168 | 168 |
| `FB` | `chan_jump` | addr | pc = addr | 25 | 25 |
| `FA` | `chan_beqz` | addr | if `value == 0` jump | 7 | 7 |
| `F9` | `chan_bltz` | addr | if `value < 0` jump | 6 | 6 |
| `F8` | `chan_loop` | u8 N | push return, loop counter (0 ⇒ 256), depth++ | 1 | 1 |
| `F7` | `chan_loopend` | — | loop counter--; repeat or pop | 1 | 1 |
| `F6` | `chan_break` | — | cancel innermost loop/call frame (depth--), continue linearly | 2 | 2 |
| `F5` | `chan_bgez` | addr | if `value >= 0` jump | 1 | 1 |
| `F3` | `chan_hang` | — | freeze this channel script forever (`stopScript`) | 0 | 0 |
| `F2` | `chan_reservenotes` | u8 N | clear channel note pool, fill N | 4 | 4 |
| `F1` | `chan_unreservenotes` | — | clear channel note pool | 4 | 4 |
| `E4` | `chan_dyncall` | — | if `value != -1`: push return, `pc = seqData + dynTable[value]` | 3 | 3 |
| `E3` | `chan_setvibratodelay` | u8 v | `vibratoDelay = v*16` ticks | 0 | 0 |
| `E2` | `chan_setvibratoextentlinear` | u8 start, u8 target, u8 delay | extents ×8, change time ×16 ticks | 0 | 0 |
| `E1` | `chan_setvibratoratelinear` | u8 start, u8 target, u8 delay | rates ×32, change time ×16 ticks | 0 | 0 |
| `E0` | `chan_setvolscale` | u8 v | `volumeScale = v/128` | 3 | 3 |
| `DF` | `chan_setvol` | u8 v | `volume = v/127` | 1320 | 0 |
| `DE` | `chan_freqscale` | u16 N | `freqScale = N/32768` (0x8000 = 1.0) | 0 | 0 |
| `DD` | `chan_setpan` | u8 p | `pan = p/128` (64 = centre, see §8.4) | 463 | 1 |
| `DC` | `chan_setpanmix` | u8 w | `panChannelWeight = w/128` (1.0 = all pan from channel) | 37 | 22 |
| `DB` | `chan_transpose` | s8 | `transposition = arg` (semitones, added to every note) | 0 | 0 |
| `DA` | `chan_setenvelope` | addr | pointer to an `AdsrEnvelope` block (§4.8) | 121 | 121 |
| `D9` | `chan_setdecayrelease` | u8 r | `adsr.releaseRate = r` (fade per tick, §8.2) | 26 | 26 |
| `D8` | `chan_setvibratoextent` | u8 v | `vibratoExtentTarget = v*8; start=0; changeDelay=0` | 102 | 21 |
| `D7` | `chan_setvibratorate` | u8 v | `vibratoRateStart = vibratoRateTarget = v*32` | 10 | 10 |
| `D6` | `chan_setupdatesperframe_unimplemented` | u8 | stores `updatesPerFrameUnused`; never read (US/JP only) | 0 | 0 |
| `D4` | `chan_setreverb` | u8 v | `reverbVol = v` (0–127) | 187 | 4 |
| `D3` | `chan_pitchbend` | s8 v | `freqScale = gPitchBendFrequencyScale[v + 127]` = 2^(v/127) (`data.c:100-139`) | 834 | 0 |
| `D2` | `chan_setsustain` | u8 v | `adsr.sustain = v << 8` (US; 0 ⇒ no sustain plateau) | 0 | 0 |
| `D1` | `chan_setnoteallocationpolicy` | u8 | channel note-allocation policy | 0 | 0 |
| `D0` | `chan_stereoheadseteffects` | u8 | stereo/headset effect flag passed to every note | 10 | 10 |
| `CC` | `chan_setval` | u8 | `value = arg` | 163 | 163 |
| `CB` | `chan_readseq` | addr | `value = seqData[addr + value]` (read a data byte) | 2 | 2 |
| `CA` | `chan_setmutebhv` | u8 | channel `muteBehavior` bits | 12 | 12 |
| `C9` | `chan_bitand` | u8 | `value &= arg` | 0 | 0 |
| `C8` | `chan_subtract` | u8 | `value -= arg` | 4 | 4 |
| `C7` | `chan_writeseq` | u8 val, addr | `seqData[addr] = (u8)value + val` (self-modifying data write) | 6 | 6 |
| `C6` | `chan_setbank` | u8 n | select bank n from this sequence's bank set (§10.7) | 513 | 513 |
| `C5` | `chan_dynsetdyntable` | — | if `value != -1`: `dynTable = seqData + dynTable[value]` (table of tables) | 0 | 0 |
| `C4` | `chan_largenoteson` | — | large-notes mode on (§4.7) | 230 | 8 |
| `C3` | `chan_largenotesoff` | — | large-notes mode off | 0 | 0 |
| `C2` | `chan_setdyntable` | addr | `dynTable = (u16*)(seqData + addr)` | 8 | 8 |
| `C1` | `chan_setinstr` | u8 id | instrument/drum/wave selection (§7.4) | 752 | 517 |
| `B0+bits` | `chan_dynsetlayer` | — | if `value != -1`: start layer `bits` at `dynTable[value]` | 0 | 0 |
| `A0+bits` | `chan_freelayer` | — | free/stop layer `bits` | 18 | 18 |
| `90+bits` | `chan_setlayer` | addr | start (or restart) layer `bits` at addr, depth 0 | 1444 | 578 |
| `80+bits` | `chan_ioreadval` | — | `value = soundScriptIO[bits]`; slots 0–3 are then cleared to -1 | 15 | 15 |
| `70+bits` | `chan_iowriteval` | — | `soundScriptIO[bits] = value` | 17 | 17 |
| `60+bits` | `chan_setnotepriority` | — | `notePriority = bits` (US/JP form; values 1–15; ≥2 = playable) | 273 | 30 |
| `50+bits` | `chan_ioreadvalsub` | — | `value -= soundScriptIO[bits]` | 0 | 0 |
| `40+bits` | `chan_ioreadval2` | u8 slot | `value = channels[bits]->soundScriptIO[slot]` | 0 | 0 |
| `30+bits` | `chan_iowriteval2` | u8 slot | `channels[bits]->soundScriptIO[slot] = value` | 0 | 0 |
| `20+bits` | `chan_disablechannel` | — | disable channel number `bits` | 0 | 0 |
| `10+bits` | `chan_startchannel` | addr | start channel number `bits` at addr | 0 | 0 |
| `00+bits` | `chan_testlayerfinished` | — | `value = layers[bits]->finished` (or -1 for no layer) | 2 | 2 |

Engine evidence: `seqplayer.c:1488-2230` (channel handler), channel sound/volume mapping
`effects.c:59-82`, mute behavior `internal.h:27-29`, dyncall `1938-1960`, dyntable `1664-1680`,
I/O slots `2120-2214`, note priority `258-262` (`NOTE_PRIORITY_*`), instrument selection
`1460-1482`+`1404-1458`, envelope/release `1784-1791`, vibrato `1793-1819` [V]. The `bits:4`
families are `seq_macros.inc:199-228/381-438`; `chan_setnotepriority` is `0x60+bits` on US/JP and
`0xE9` on EU/SH (`seq_macros.inc:465-548`, `seqplayer.c:2183-2187` vs `2003-2017`) [V].

### 6.3 Layer-context opcodes

The layer context has **two encodings** selected by the channel's `largeNotes` flag. Values below
are for **large-notes mode**, which is what all SM64 sequence data uses (§4.7). The short-notes
layout is given afterwards for completeness and is not exercised by the corpus [?].

| byte | mnemonic (seq64 `notedvg`/`notedv`/`notevg`) | operands (large mode) | semantics | n | s0 |
|---|---|---|---|---|---|
| `00+p` (`bits:6`) | `layer_note0` | var delay, u8 velocity, u8 gate | play note `p`; layer delay = var; note duration = gate*delay/256 ticks; velocity² = vel² | 11797 | 93 |
| `40+p` (`bits:6`) | `layer_note1` | var delay, u8 velocity | play note `p`; layer delay = var; gate duration = 0 (full length, release when the next command runs) | 1941 | 908 |
| `80+p` (`bits:6`) | `layer_note2` | u8 velocity, u8 gate | play note `p`; layer delay = delay of the *previous* note command; duration = gate*delay/256 | 6287 | 0 |
| `C0` | `layer_delay` | var D | layer delay = D ticks, no note; releases the current note | 1056 | 99 |
| `C1` | `layer_setshortnotevelocity` | u8 v | `velocitySquare = v` | 0 | 0 |
| `C2` | `layer_transpose` | s8 | `layer.transposition = arg` (semitones) | 331 | 153 |
| `C3` | `layer_setshortnotedefaultplaypercentage` | var D | default length for short-note mode | 0 | 0 |
| `C4` | `layer_somethingon` | — | `continuousNotes = TRUE` (legato: envelope not restarted for the next note) | 65 | 65 |
| `C5` | `layer_somethingoff` | — | `continuousNotes = FALSE` | 1 | 1 |
| `C6` | `layer_setinstr` | u8 id | layer-level instrument selection (§7.4) | 27 | 27 |
| `C7` | `layer_portamento` | u8 mode, u8 target, (u8 if mode&0x80 else var) time | portamento (§8.5) | 229 | 229 |
| `C8` | `layer_disableportamento` | — | `portamento.mode = 0` | 3 | 3 |
| `C9` | `layer_setshortnoteduration` | u8 g | `noteDuration = g` (default 0x80; gate fraction = g/256) | 0 | 0 |
| `CA` | `layer_setpan` | u8 p | `layer.pan = p/128` (only audible as far as `setpanmix` lets it, §8.4) | 56 | 56 |
| `D0+i` (`bits:4`) | `layer_setshortnotevelocityfromtable` | — | `velocitySquare = (shortNoteVelocityTable[i])²` | 0 | 0 |
| `E0+i` (`bits:4`) | `layer_setshortnotedurationfromtable` | — | `noteDuration = shortNoteDurationTable[i]` | 0 | 0 |
| `F7` | `layer_loopend` | — | loop counter--; repeat or pop | 7 | 7 |
| `F8` | `layer_loop` | u8 N | push return, loop counter (0 ⇒ 256), depth++ | 7 | 7 |
| `FB` | `layer_jump` | addr | pc = addr | 88 | 88 |
| `FC` | `layer_call` | addr | push return, jump, depth++ | 2229 | 40 |
| `FF` | `layer_end` | — | depth 0: disable/finish layer; depth>0: return from call | 1675 | 401 |

**Short-notes mode** (default until `chan_largenoteson`): `00+p` takes only `var delay`;
`40+p` and `80+p` have **no operands** and use the short-note tables for velocity/gate; `C1`,
`C3`, `C9`, `D0+i`, `E0+i` configure those defaults [V, `seqplayer.c:740-758` and
`690-696`; `seq_macros.inc:554-626` has both forms, `tools/seq_decoder.py:130-140`] [?]: no US
corpus data exercises this mode because every channel turns large notes on first.

**Note field details** [V, `seqplayer.c:704-927` (EU branch, identical US logic in the copt
inline)]:

* `p` (low 6 bits of the opcode) is the note number 0–63 **before transposition**.
  `finalPitch = p + layer.transposition + channel.transposition + player.transposition`; if the
  result is ≥ 0x80 the note is suppressed (`layer->stopSomething = TRUE`,
  `seqplayer.c:823-826`). Notes below 0 are not explicitly clamped — the corpus does not produce
  them (observed minimum final pitch is 7, §13.5) [?].
* `layer->delay = delay operand`; `layer->duration = noteDuration * delay / 256` (`seqplayer.c:760-765`).
  The sounding (gate) length is `duration` ticks of the `delay` ticks; with the default
  `noteDuration = 0x80` a note sounds for half its length. `note1` (`40+p`) sets duration 0,
  meaning the note is released when the next script command runs (next tick after the delay
  expires, because the layer's first act when the delay ends is to decay the previous note unless
  legato: `seqplayer.c:509-511`).
* `velocity`: `layer->velocitySquare = vel * vel` (integer; used as the mixing velocity together
  with channel volume, `effects.c:59-82`).
* `layer->playPercentage` is just the saved delay of the last `00+p`/`40+p` note; `80+p` reuses it.

Engine evidence for the note command's note-on/off: `seqplayer.c:704-765`, `925-960`
(`alloc_note`), player release path `playback.c:1131-1213`, `742-806` [V].

### 6.4 Envelope blocks (not a stream)

| record | bytes | meaning |
|---|---|---|
| line | `s16 delay`, `s16 arg` | ramp volume from current to `arg` over `delay` ticks (arg = Q1.15 volume 0…32767; US stores it raw, EU squares it, `effects.c:422-444`) |
| `00 00 00 00` | delay=0 | ADSR disable: envelope stops (note decays via release path) |
| `FF FF xx xx` | delay=-1 | ADSR hang: hold current level forever |
| `FF FE xx xx` | delay=-2, arg=index | ADSR goto: jump to *record index* `arg` (not a byte offset) |
| `FF FD xx xx` | delay=-3 | ADSR restart: restart the envelope from record 0 |
| end of data | — | a block must be terminated by one of the special delays; parsers should stop there |

[V, `effects.c:402-448`, `effects.h:23-26`, `include/seq_macros.inc:662-687`; all 26 envelope blocks
in the corpus terminate with `envelope_goto`, measured §13.]

The default envelope every channel starts with is
`{ {4, 32000}, {1000, 32000}, {ADSR_HANG, 0} }` — a 4-tick attack to full, 1000 ticks at full,
then hang (`data.c:172-181`) [V].

### 6.5 Command families that do **not** exist in the SM64 US ABI

Several commands a reader may know from the SGI `ALSeqPlayer`/OoT family (docs/166) are absent
here, and a SM64 parser must not decode their byte values as such:

* **`rjump` / relative jumps**: SM64 US has no relative-branch opcode. All sequence/channel
  branches are absolute `u16` targets (`beqz`/`bltz`/`bgez`). The byte `0xF4`, which is the
  relative-jump family in EU/Shindou builds (`seqplayer.c:2444-2457`, `1632-1645`), is **not a
  valid US opcode** and does not appear in the corpus (§13.6) [V].
* **`ldseq` / `stseq` (sequence load/store inside a sequence)**: SM64 sequences cannot load other
  sequences. Loading and starting a sequence is a game-side action
  (`seq_player_play_sequence` → `load_sequence`, `external.c:1725-1765`, `load.c:833-901`); one
  player can hold exactly one loaded sequence. The nearest in-sequence commands are
  `chan_readseq`/`chan_writeseq` (read/patch a *byte* of sequence data, used only in sequence 0)
  [V].
* **`font` / separate soundfont selection**: SM64 has no second-level "font" command. A *bank*
  (`.ctl` record) **is** the soundfont (instrument list + drums + envelopes + codebooks), and
  `chan_setbank` switches between the banks of the sequence's bank set (§10.7). Instrument
  selection is `chan_setinstr`/`layer_setinstr`; there is nothing else to select [V].
* **`program` / `bank` in the MIDI sense**: no GM program numbers are stored anywhere; see §8.3.
* **`mute`/`volume` opcodes in layer context**: layers have no volume/pan commands other than
  `layer_setpan`; volume is channel/player state (§7.2) [V].

## 7. Notes, instruments, envelopes and effects (the layer/channel state machine)

Everything in this section is the parameter computation the engine performs when a layer script
executes a note command; the RSP does the actual synthesis from the resulting note parameters.
Citations are to the US build's inlined layer handler
(`src/audio/copt/seq_channel_layer_process_script_copt.inc.c`, included at `seqplayer.c:972-975`);
the readable EU copy with identical structure is `seqplayer.c:460-965`.

### 7.1 Pitch law

```c
// data.c:141-159 (US table, big-endian floats in ROM; values are compile-time constants)
// n = 0..116 : gNoteFrequencies[n] = 2^((n-39)/12)
// n = 117..127: gNoteFrequencies[n] = 0.5 * 2^((n-39)/12)   // deliberate halving
// gNoteFrequencies[39] == 1.0, [51] == 2.0, [63] == 4.0 ... [+12] doubles the ratio
```

The decomp comment on the table states the reference: "The 39 in the formula refers to piano key
40 (middle C, at 256 Hz) being the reference frequency, which is assigned value 1"
(`data.c:141-145`) [V].

A note's playback ratio is

```
finalPitch      = (opcode & 0x3F) + layer.transposition
                                   + channel.transposition + player.transposition
layer.freqScale = gNoteFrequencies[finalPitch] * sound->tuning        (f32)
noteFreqScale   = layer.freqScale * channel.freqScale                 (f32, 1.0 default)
                  * portamentoFreqScale * vibratoFreqScale            (per-tick modulators)
```

* `sound->tuning` is the per-sample frequency factor stored in the bank (`AudioBankSound.tuning`,
  f32). The bank compiler sets it to `sample_rate / 32000` by default, and allows an explicit
  override in the JSON (`assemble_sound.py:604-613`) [V]. So a sample recorded at 32 kHz has
  tuning 1.0, one at 16 kHz 0.5, etc. (measured histogram: 32000 Hz ×43 records, 16000 Hz ×102,
  53817 Hz ×36, 101594 Hz ×17, 179 shared-sample mixed — see §13.5) [V].
* `channel.freqScale` is set by `chan_freqscale` (`N/32768`) or `chan_pitchbend`
  (`2^(v/127)`, `data.c:100-139`) [V].
* Note numbers 117–127 sound **one octave lower** than the formula would give (the table's
  deliberate halving). The corpus' highest opcode pitch is 62 plus transpositions, so this quirk
  is not normally heard [V, §13.5].

**Absolute pitch / MIDI note.** The sequence grid is equal-tempered, 1 opcode unit = 1 semitone,
but the *absolute* reference pitch of "note 39" depends on the recorded content of each sample: the
ROM stores only the sample rate ratio (tuning), not the sample's pitch. A converter must therefore
calibrate per instrument (the oracle route is `docs/169`) or adopt a global convention; this doc
does **not** claim note 39 = MIDI 60, because that is a property of the sample set, not the format
[?] (§15).

### 7.2 Note arithmetic (length, gate, velocity, pan)

For one note command:

```
L      = delay operand (var)                        # ticks until the layer's next command
G      = noteDuration (default 0x80 = 128)          # gate byte for notedvg/notevg;
                                                    #   0 for notedv
dur    = G * L / 256                                # ticks the note is held (integer division)
velocitySquare = vel * vel                          # vel is the u8 operand (0..127)
```

[V, `seqplayer.c:704-765`; `noteDuration` default set per layer in `seq_channel_set_layer`
(`seqplayer.c:131`), `C9`/`E0+i` change it.]

At synthesis time (`sequence_channel_process_sound`, `effects.c:59-82` for US):

```
channelVolume = channel.volume * channel.volumeScale * player.fadeVolume
                (* player.muteVolumeScale if muted with MUTE_BEHAVIOR_SOFTEN)
noteVelocity  = velocitySquare * channelVolume
channel.pan   = channel.pan * channel.panChannelWeight          // e.g. 0.5 * 1.0 = 0.5
notePan       = layer.pan * (1.0 - channel.panChannelWeight) + channel.pan
```

with US stores: `channel.volume = setvol/127`, `channel.volumeScale = setvolscale/128`,
`layer.pan = layer setpan/128`, `channel.pan = chan_setpan/128`,
`panChannelWeight = setpanmix/128`, `player.fadeVolume = seq_setvol/127` in the normal player
state. Defaults: volume 1.0, volumeScale 1.0, pan 0.5, panChannelWeight 1.0, so **pan is centred
and layer pan is inaudible until `chan_setpanmix` lowers the weight** — this is why music
sequences always emit `chan_setpanmix` (39 occurrences) together with `chan_setpan` (465) and
layer `setpan` (82) [V, `internal.h` initial values in `sequence_channel_init`/`seq_channel_set_layer`].

### 7.3 Instrument selection and resolution

| selector | value | effect |
|---|---|---|
| `chan_setinstr` | `0x00–0x7E` | instrument index in the current bank's `instrument_list`; `get_instrument` clamps an out-of-range index to the last slot and then searches downward while the slot is NULL (`seqplayer.c:1420-1439`) [V] |
| `chan_setinstr` | `0x7F` | **percussion mode**: `instOrWave = 0`, `instrument = (void*)1`; notes index the bank's drum table (`set_instrument`, `seqplayer.c:1460-1482`) [V] |
| `chan_setinstr` | `0x80–0xFF` | **synthetic wave**: `instOrWave = value`; valid US ids are `0x80..0x83` = sawtooth, triangle, sine, square (`gWaveSamples[4]`, `data.c:340-379`, `playback.c:856-909`) [V]; other ids index out of bounds (no guard) [?] |
| `layer_setinstr` | `0x00–0x7E` | layer-level instrument override (same `get_instrument` clamping) |
| `layer_setinstr` | `≥ 0x7F` | ignored on US (`if (cmdSemitone < 127)`, copt inc `case 0xc6`) [V] |

Resolution when a note is played: if the channel is in percussion mode (`instOrWave == 0`), the
note uses the drum table; otherwise the layer's instrument if set, else the channel's instrument
(`seqplayer.c:780-840` US path) [V]. The instrument provides three sounds keyed by the *final
pitch*: `pitch < normalRangeLo` → `lowNotesSound`; `pitch <= normalRangeHi` → `normalNotesSound`;
otherwise `highNotesSound` (`seqplayer.c:908-922`) [V]. The JSON's `sound`/`sound_lo`/`sound_hi`
write those three records (§10.8). Each sound record carries the sample pointer + tuning; the
instrument also carries an `AdsrEnvelope*` and a `releaseRate` byte.

If no instrument/sample is active the layer has `sound == NULL` and the engine tries to build a
synthetic wave from `channel.instOrWave` (`playback.c:1186-1188`, `856-909`); there is no bounds
check, so a sequence must select an instrument before playing a note [?] (§15).

Percussion detail (`seqplayer.c:783-817` US): the drum index is the *finalPitch*; if
`index >= numDrums` it is clamped to `numDrums-1` (and if `numDrums==0` the note is suppressed);
the drum record supplies sound+tuning, envelope pointer, release rate and **pan** (overriding the
layer pan).

### 7.4 Envelopes, release rate, sustain (US units)

* The envelope pointer comes from `chan_setenvelope` (0xDA) or from the selected instrument/drum
  (`Instrument.envelope`, `Drum.envelope`); the layer keeps its own copy of `AdsrSettings`
  (`{envelope, releaseRate, sustain}`) initialised from the channel when the layer starts, then
  overwritten by instrument selection (`seqplayer.c:116-117`, `622-647`, `806-815`) [V].
* The ADSR state machine runs **once per audio update per active note** (`effects.c:365-543`,
  called from `process_notes` → `playback.c:600`) — the same tick as the scripts.
* A normal record `{delay, arg}` ramps `current` (0…32767) toward `arg` over `delay` ticks, then
  the next record; a `hang` record holds; `goto` sets `envIndex = arg`; `restart` restarts; a
  `disable` record disables the envelope [V, `effects.c:402-448`].
* On note release (`seq_channel_layer_note_decay`, `playback.c:742-806`): the state machine enters
  DECAY with
  `fadeOutVel = (layer.adsr.releaseRate ? layer.adsr.releaseRate : channel.adsr.releaseRate) * 24`
  for US (a per-tick decrement of the 0…32767 envelope value, so `32768/(r*24)` ticks to silence),
  and
  `sustain = current * channel.adsr.sustain / 0x10000`; while decaying, if current drops below
  `sustain` and sustain ≠ 0 the note holds at that level for `sustain/16` ticks before continuing
  to release (`playback.c:469-505`) [V].
  `chan_setdecayrelease` (0xD9) sets the channel release rate; instrument/drum swaps in their own.
* A layer that is freed/disabled performs a fast release using `0x8000/gAudioUpdatesPerFrame`
  per tick (`playback.c:1199-1213`, `seqplayer.c:155-161`) [V].

### 7.5 Vibrato law (US)

Channel parameters: `vibratoRateTarget/Start` (setvibratorate: `v*32`; linear: also `v*32`),
`vibratoExtentTarget/Start` (setvibratoextent: `v*8`; linear: `v*8`), `vibratoRateChangeDelay` /
`vibratoExtentChangeDelay` (`v*16` ticks), `vibratoDelay` (`v*16` ticks)
(`seqplayer.c:1793-1819`) [V]. Per note per tick (`effects.c:176-262`, US path):

```
if (vibratoDelay) { vibratoDelay--; return 1.0; }
// rate and extent ramp linearly toward their targets over the change delays
time += rate; index = (time >> 10) & 0x3F
pitchChange = ±gVibratoCurve[0..15] triangular mirror   // gVibratoCurve[k]=k*8, data.c:172-175
extent = vib.extent / 4096.0
ratio  = 1.0 + extent * (gPitchBendFrequencyScale[pitchChange + 127] - 1.0)
```

so one full vibrato cycle takes `1024/rate_param` ticks and the maximum depth at parameter
`E` is `E*8/4096 * 0.925` in octave units (≈2.34 semitones at E=80). The corpus' observed ranges:
rate 1–70, extent 0–115 [V, §13.5].

### 7.6 Portamento law

`layer_portamento {u8 mode; u8 target; u8|var time}` (`seqplayer.c:649-670`). `mode & 0x7F` in
1…5 selects the sweep direction/semantics; `mode & 0x80` selects a fixed **sweep time** (u8)
instead of a **sweep rate** (var) (`PORTAMENTO_IS_SPECIAL`, `seqplayer.c:10-16`). Target note =
`(operand + channel.transposition + layer.transposition + player.transposition)`, clamped to 0
if ≥ 0x80. At note start the engine computes an `extent` between the two pitches and a per-tick
`speed`; every tick it advances `cur`, clamps at 127, and multiplies the frequency by
`1 + extent * (gPitchBendFrequencyScale[v+127] - 1)`
(`seqplayer.c:841-907`, `effects.c:147-174`) [V]. All 274 portamentos in the corpus are in
sequence 0; music sequences do not use it [V, §13].

### 7.7 Reverb, headset, mute and priority

* `chan_setreverb v` stores `reverbVol` (0…127) used as the note's wet send
  (`internal.h` `SequenceChannel.reverbVol`, `effects.c:59-82`, `playback.c:743-750`) [V]. In the
  SFX program the *game* additionally computes a reverb value from the sound's distance and writes
  it into I/O slot 5, which sequence 0's `.set_reverb` script copies with
  `chan_writeseq`/`chan_setreverb` (`00_sound_player.s:237-243`; `external.c:1310-1312`) [V].
* `chan_stereoheadseteffects` flag is passed to every note
  (`SequenceChannel.stereoHeadsetEffects` → `Note.stereoHeadsetEffects`,
  `seqplayer.c:1918-1920`, `playback.c:1179-1180`) [V].
* Mute: the game may set the player `muted` and a `muteBehavior` bitmask (0x80 skip script, 0x40
  drop notes, 0x20 scale volume). The sequence can also set these itself (`seq_setmutebhv`,
  `chan_setmutebhv`, `seq_mute`, `seq_setmutescale`) — sequence 0 starts with
  `seq_setmutebhv 0x60; seq_setmutescale 0` (`00_sound_player.s:6-7`) [V].
* Voice allocation: each note gets `priority = channel.notePriority` (default 3; US opcode
  `0x60+bits`, values ≥2 playable). When the note pool is empty the engine steals the
  lowest-priority note, and may refuse if the candidate's priority is not below the request
  (`playback.c:1097-1129`) [V]. `noteAllocPolicy` (seq/chan `setnoteallocationpolicy`) is passed
  through to the note pool selection [V, but its exact policy semantics are not decoded here [?]].

---

## 8. Channel → MIDI / 8Cetra mapping (for importers)

This section is guidance for converting SM64 sequences into the 8Cetra hub/MIDI model; it is a
mapping, not format fact, and is tagged [C] where it is a convention rather than a measurement.

### 8.1 Structural mapping

| SM64 concept | 8Cetra/MIDI equivalent | Notes |
|---|---|---|
| one sequence player + sequence id | **one song** (one MIDI file) | sequences 0x00 and the 0x80|base variations are separate "songs" or alternate takes; sequence 0 is *not* a song (§8.4) |
| sequence script | song conductor (tempo, global volume/transpose, channel enable, variation) | no notes live in the sequence script |
| channel 0–15 | MIDI channel 0–15 | channel index maps 1:1 [C]; percussion is *not* MIDI channel 10 (it is a per-channel program 0x7F, §8.3) |
| channel script | MIDI channel state (program, volume, pan, expression, pitch-bend range, reverb) | commands run on the SM64 tick grid (§9) |
| 4 layers of a channel | up to 4 simultaneous monophonic note streams on that MIDI channel | layers have independent delays/loops; merge notes into the channel, using gate length for note-off |
| instrument id | MIDI program (bank instrument_list index) | 0x7F = drum kit, 0x80–0x83 = synth waves have no GM equivalent (§8.3) |
| note opcode pitch | MIDI note = opcode pitch + transpositions + calibration offset | one unit = one semitone; absolute offset calibration is [?] (§7.1) |
| velocity byte | MIDI note velocity | engine uses vel² for loudness, so a linear MIDI export is *not* amplitude-linear [C] |
| gate byte / note duration | note-off time = `gate*length/256` ticks | §7.2 |
| `chan_delay` / `seq_delay` / `layer_delay` | rest/delay in ticks | §9 |
| loops/calls/branches | flatten by unrolling once, or keep loop markers | SM64 loops are code loops (`loop`/`loopend`), not a loop-point field; a MIDI export should mark the natural loop from the sequence's `seq_jump` to the top |
| variation bit | separate take | `seq_getvariation` chooses alternate channel sets |
| SFX program (seq 0) | **not a song**; export as an SFX bank, not MIDI | §8.4 |

### 8.2 Control mapping

| SM64 command | value range | 8Cetra/MIDI mapping |
|---|---|---|
| `seq_settempo` | u8 BPM | MIDI tempo; use the engine law of §9 (`µs/quarter = 60e6/BPM * 0.99721` if tick-exact timing matters) |
| `seq_setvol` | 0–127 | song/track volume (fadeVolume = v/127) |
| `chan_setvol` (0xDF) | 0–127 | CC7 (channel volume, v/127) |
| `chan_setvolscale` (0xE0) | 0–128 | CC11 (expression, v/128) |
| `chan_setpan` (0xDD) | 0–128 | CC10: MIDI pan ≈ round(pan/128*127) (64 = centre in SM64) |
| `chan_setpanmix` (0xDC) | 0–128 | no MIDI equivalent; use it to compute the effective note pan (§7.2) and quantise |
| `layer_setpan` (0xCA) | 0–128 | as above, only effective when panmix < 128 |
| `chan_pitchbend` (0xD3) | s8, 2^(v/127) | pitch bend: ratio 2^(v/127); MIDI 14-bit bend = round(v/127 * 8192) with ±1 octave range (RPN 0,0) |
| `chan_freqscale` (0xDE) | u16/32768 | pitch bend (fine), fold into the same bend |
| `chan_transpose`/`layer_transpose`/`seq_transpose` | semitones | MIDI transpose: add to note numbers |
| `chan_setreverb` (0xD4) | 0–127 | CC91 (reverb send); in SM64 it is a per-note wet volume |
| `chan_setvibrato*`, `layer_portamento` | see §7.5/7.6 | approximate with CC1 (mod) / pitch-bend LFO or bake the modulation into pitch automation; there is no exact MIDI encoding |
| `chan_setenvelope` + release-rate | ADSR records (§7.4) | approximate with volume automation; instrument envelopes are in the bank JSON |
| `seq_setmutescale` / mute behaviour | | ignore for conversion (game-driven) |
| `chan_setnotepriority` | 1–15 | voice priority; ignore (or use for voice-stealing on export) |
| `chan_*ioreadval*` / `writeseq` / `readseq` | I/O slots | not musical; sequence 0 uses them for SFX dispatch; music sequences do not use I/O at all [V, §13] |

### 8.3 Instruments, percussion, synthetic waves

* Bank instrument `n` ↔ MIDI program: the hub's "Sound library" needs a per-bank instrument list;
  the ctl file provides the mapping (§10.8). GM instrument numbers are *not* stored; the hint is
  only the sample filename in the decomp (`sound/samples/instruments/00_banjo_D2.aiff` etc.) [C].
* `0x7F` = percussion: the drum record supplies sample, envelope, release-rate, pan per note
  (§7.3). A GM drum channel is a reasonable export target, but the mapping of SM64's drum index
  (note number) to GM note numbers is not stored [C].
* `0x80–0x83` = synthetic waves (sawtooth, triangle, sine, square; `data.c:340-379`). The corpus
  references instrument 0x80 (and only 0x80) [V, §13.5]. GM has square/sawtooth/triangle/sine
  programs (80/81/82), but the SM64 waves are single-cycle tables at the note frequency, not
  samples — an exported MIDI should use a synth lead program [C].

### 8.4 Sequence 0 (SFX) is not a song

Sequence 0 is the sound driver's dispatch program (§3.2). Its "notes" are short SFX scripts
indexed by game sound id; playing the sequence standalone produces nothing musical (the main
sequence script only starts 10 channels and loops on `seq_delay 20000`). An importer should either
skip it or export its 624-entry sound table as an SFX-bank index (§12). Music detection heuristic:
sequence id ≥ 1 and ≤ 0x22, or "the sequence is not 0" [V].

---

## 9. Tick and tempo law

### 9.1 The law as coded

Constants (US): `TATUMS_PER_BEAT = 48`, `TEMPO_SCALE = 48` (`internal.h:42,49-53`),
`gAudioUpdatesPerFrame = 4` (computed, §9.2), `gTempoInternalToExternal = 14360`
(`heap.c:1255-1265`; the source comment says "In practice this is 300 on JP and 14360 on US")
[V].

```c
// once per audio update, per enabled player (seqplayer.c:2343-2351):
seqPlayer->tempoAcc += seqPlayer->tempo;              // tempo = BPM * 48
if (seqPlayer->tempoAcc < gTempoInternalToExternal) return;   // not a tick yet
seqPlayer->tempoAcc -= (u16) gTempoInternalToExternal;
// ... execute one tick of sequence + channels + layers ...
```

`seq_settempo bpm` writes `tempo = bpm * 48`; it is clamped to at most
`gTempoInternalToExternal` (so the highest usable BPM is `14360/48 = 299.17`) and at least 1
(`seqplayer.c:2484-2508`) [V].

### 9.2 Where the numbers come from (worked, so you can recompute them)

```c
// heap.c:1185-1266 (US branch, default audio preset data.c:63: frequency 32000, 16 notes)
frequency = 32000;                       // osAiSetFrequency target
gSamplesPerFrameTarget = ALIGN16(frequency / 60);     // ALIGN16(533) = 544 samples
updatesPerFrame = gSamplesPerFrameTarget / 160 + 1;   // 544/160+1 = 4
gAudioUpdatesPerFrame = 4;
gTempoInternalToExternal = (u32)(updatesPerFrame * 2880000.0f / TATUMS_PER_BEAT / 16.713f);
                         = (u32)(4 * 2880000 / 48 / 16.713) = 14360
```

The 16.713 constant is an emulation of the AI sample clock; it is why the tick rate is not exactly
`updatesPerFrame*60 = 240` ticks/second [V, `heap.c:1258-1265`].

### 9.3 Formula, and the 0.28 % "fast" factor

At `tempo = BPM * 48` internal units and `gTempoInternalToExternal = 14360`:

```
ticks per update   = BPM * 48 / 14360
updates per second = 240                    (4 per 60 Hz frame; the nominal design rate)
ticks per second   = 240 * 48 * BPM / 14360 = 0.80223 * BPM
tick duration      = 14360 / (240*48*BPM) s = 1.2465 / BPM s = 1246.5 / BPM ms
one beat (48 ticks) = 48 * 1.2465 / BPM s   = 59.83 / BPM s
```

The design intent is 60/BPM seconds per beat, i.e. the engine runs **0.28 % fast** relative to the
notated BPM (14400 vs 14360). If a replayer drives its own clock at exactly 240 ticks/s it is
tick-exact with the hardware model used by the decomp; if it wants wall-clock-exact BPM, scale the
tempo by `14360/14400 = 0.99722` [V, derived from the two cited constants].

**A tick is one `delay 1`,** and it is also one ADSR-envelope step (`effects.c:365-543` runs once
per update) and one vibrato step (`effects.c:176-262`) [V].

### 9.4 Worked examples

| `seq_settempo` | ms per tick | ms per beat (48 ticks) | ms per `delay 0x180` (384) | ms per `delay 0x600` (1536) |
|---|---|---|---|---|
| 50 | 24.93 | 1196.6 | 9572 | 38284 |
| 60 | 20.78 | 997.2 | 7978 | 31910 |
| 90 | 13.85 | 664.8 | 5318 | 21274 |
| 100 | 12.47 | 598.3 | 4787 | 19146 |
| 120 | 10.39 | 498.6 | 3989 | 15955 |
| 133 | 9.37 | 449.9 | 3599 | 14396 |
| 180 | 6.93 | 332.4 | 2659 | 10637 |
| 211 (corpus maximum) | 5.91 | 283.6 | 2269 | 9076 |

(tick ms = 1246.5/BPM; values rounded; corpus tempo range measured as 50…211 in §13.5 [V]).
Note the "musical" durations: a `delay 0x180` is 384 ticks = 8 beats at 48 ticks/beat, and at
120 BPM 8 beats ≈ 3.99 s — the engine's beat is 498.6 ms instead of 500 ms.

### 9.5 Timing consequences for a replayer

* Scripts never run on wall-clock seconds; always convert through the tick law. A `seq_delay`/
  `chan_delay`/`layer_delay`/note length of D is D ticks of the *current* tempo; tempo changes
  mid-song apply from the next tick.
* An ADSR record's `delay` is also in ticks on US (no scaling; EU multiplies by updatesPerFrame,
  `effects.c:423-430`) [V].
* A `note2` note inherits the previous length operand (which was itself a tick count), so tempo
  changes do not change it in absolute terms — only tick length changes.
* Only the sequence script may change tempo (`seq_settempo`/`seq_addtempo`); channels and layers
  cannot.

## 10. Sound banks: `.ctl` (control) and `.tbl` (raw samples)

### 10.1 Files, headers, and what the two blobs contain

Both bank files use the `ALSeqFile` header of §2.3 (magic 1 = `.ctl`, 2 = `.tbl`) with **38
entries**, one per bank id 0x00…0x25 [V, measured]. Entry `i` describes bank id `i`:

* `.ctl` entry `i` = the complete *control data* of bank `i`: `align16(len) - 16` bytes copied to
  RAM and patched (`load.c:582-612`) [V]. There are **38 distinct ctl records, one per bank**
  (ctl entries do not repeat; sizes 256…5712 bytes).
* `.tbl` entry `i` = the *sample-bank blob* that bank `i` uses. These repeat: **14 distinct
  sample-bank blobs** are shared by the 38 banks (e.g. banks 0x04 and 0x05 both point to
  `(tbl+0x1C770, 218928)`, and ten banks point at the big `(tbl+0x1225A0, 934608)` "instruments"
  bank) [V, §10.9 table].
* The `.tbl` header is followed by 16-aligned raw VADPCM sample bytes; there are **no structs in
  `.tbl`** — only sample data (§11) [V, `assemble_sound.py:666-679`].

Header sizes: `align16(4 + 8*38) = 320` (0x140) → first `.ctl` entry begins at offset 0x140,
first `.tbl` data at 0x140 [V, measured]; the 16-byte hole between the header end and 0x140 is
zero.

### 10.2 Per-bank `.ctl` layout (exact, in the order the assembler writes it)

Let **B** = start of the bank's ctl entry data (i.e. `ctl_base = ctl_file_start + entry.offset`,
then the bank's 16-byte header at `ctl_base`, and **B = ctl_base + 16**). All offsets stored inside
the bank data are **relative to B**, except `sampleAddr`, which is relative to the bank's `.tbl`
sample-bank blob (§10.3) [V, `assemble_sound.py:504-663`; consumed by `bank_load_immediate` +
`patch_audio_bank`, `load.c:479-612`].

```
ctl_base + 0x00:  u32 numInstruments        // == bank JSON instrument_list length
ctl_base + 0x04:  u32 numDrums              // == bank JSON percussion length (0 if none)
ctl_base + 0x08:  u32 sharedSampleBankFlag  // 1 if the sample bank is used by >1 bank, else 0
ctl_base + 0x0C:  u32 bcdDate               // e.g. 0x19960214 = 1996-02-14
B + 0x00:         u32 drumTableOffset       // 0 if no drums, else offset (rel. B) of u32[numDrums]
B + 0x04:         u32 instrumentTable[numInstruments]   // 0 = empty slot, else rel-B offset
--------------------------------------------------------------------------
then, in this order (each block 16-byte aligned where the assembler says so):
  per unique sample used by this bank (in first-use order):
      AudioBankSample (0x14 bytes)      # aligned to 16; see §10.4
      AdpcmBook                         # aligned to 16; size 8 + 16*order*npredictors
      AdpcmLoop                         # aligned to 16; size 0x30 (0x10 if not looping)
  per envelope (JSON order):
      AdsrEnvelope records              # 4 bytes each, big-endian, special-delay terminated;
                                        #   each envelope starts 16-byte aligned
  per instrument (JSON declaration order; the instrument_list only fills the pointer table):
      Instrument (0x20 bytes)           # contiguous; see §10.4
  per drum (JSON percussion order):
      Drum (0x10 bytes)                 # contiguous
  after all drums: u32 drumOffsets[numDrums]   # the pointer table; starts 16-byte aligned
```

* Every offset is turned into a RAM pointer at load time by adding **B**; `sampleAddr` is turned
  into a ROM pointer by adding the `.tbl` entry base (`load.c:414-580`) [V].
* The instrument/drum pointer tables may contain 0 for a JSON `null` slot
  (`assemble_sound.py:638-642`); `get_instrument` handles the NULL slot by searching downward
  (§7.3) [V].
* Envelope byte order is always big-endian even though the rest of the ctl is assembled with the
  host endianness — the same bytes can be embedded in sequences (`assemble_sound.py:599-601`)
  [V].

Worked example, bank 0x00 (measured, `bankparse.py`):

| field | value | ROM address |
|---|---|---|
| `.ctl` entry | offset 0x140, len 1056 | `0x57B720+0x140 = 0x57B860` |
| 16-byte header | 6 instruments, 0 drums, flag 0, date 0x19960214 | `0x57B860` |
| B | `0x57B870` | |
| drum table offset | 0 | `B+0` |
| instrument table | `0x350, 0x370, 0x390, 0x3B0, 0x3D0, 0x3F0` | `B+4` |
| first sample struct | sampleAddr 0, book 0x40, loop 0x90, size 1774 | `B+0x20` |
| book | order 2, npredictors 2 → 72 bytes | `B+0x40` |
| loop | start 0, end 3153, count 0 | `B+0x90` |
| first instrument | lo/hi/release = 0/127/208, sounds at 0x08/0x10/0x18 | `B+0x350` |

### 10.3 `.tbl` sample banks and address resolution

* For bank id `b`: `tbl_entry = .tbl header entries[b]` → `(offset, len)`; the sample-bank blob is
  `tbl_file_start + offset`, length `len` [V].
* A sample record's `sampleAddr` is an offset inside **that blob**. So the absolute ROM address of
  the first VADPCM frame is:

```
rom_addr = 0x593560 + entries[b].offset + AudioBankSample.sampleAddr
```

* `sampleSize` is the sample's byte length rounded up to 2 (`align(len,2)`); VADPCM frames are 9
  bytes, so `frames = sampleSize // 9` (verified for all 462 sample records; e.g. bank 0 sample 0:
  size 1774 → 197 frames) [V, `assemble_sound.py:559-565`].
* Samples are **16-byte aligned** inside the blob (`serialize_tbl`, `assemble_sound.py:666-679`);
  two samples' data never overlap. Measured: 219 distinct sample data records in the ROM; the same
  sample can be referenced by several banks, because 14 sample banks are shared.

### 10.4 Struct byte layouts (US build; sizes/offsets match the engine's structs)

All multi-byte integers are big-endian in the ROM. `loaded`/`isPatched` bytes are zero in the ROM
and filled in by the loader; a ROM parser must ignore them.

**`AudioBankSample` — 0x14 bytes** (`internal.h:169-186`; writer `assemble_sound.py:555-565`)

| off | type | field | meaning |
|---|---|---|---|
| 0x00 | u8 | unused | 0 |
| 0x01 | u8 | loaded | 0 in ROM; loader sets 1 |
| 0x02 | u8[2] | pad | 0 |
| 0x04 | u32 | sampleAddr | offset of VADPCM data inside the bank's `.tbl` blob |
| 0x08 | u32 | loop | offset (rel. B) of the `AdpcmLoop` |
| 0x0C | u32 | book | offset (rel. B) of the `AdpcmBook` |
| 0x10 | u32 | sampleSize | bytes, `align(unpadded_length, 2)` |

**`AdpcmBook` — 8 + 16·order·npredictors bytes** (`internal.h:163-167`;
`assemble_sound.py:566-572`)

| off | type | field |
|---|---|---|
| 0x00 | s32 | order (1…8; SM64 corpus uses 1 or 2) |
| 0x04 | s32 | npredictors |
| 0x08 | s16[] | `npredictors·order·8` coefficients, layout `for predictor: for j<order: for k<8` (see §11.2) |

**`AdpcmLoop` — 0x30 bytes if looping, 0x10 if not** (`internal.h:155-161`;
`assemble_sound.py:574-585`)

| off | type | field | meaning |
|---|---|---|---|
| 0x00 | u32 | start | loop restart position, in decoded samples |
| 0x04 | u32 | end | playback end position, in decoded samples |
| 0x08 | u32 | count | `0` = non-looping; non-zero = looping (engine only tests non-zero; measured value 0xFFFFFFFF = −1 for every looping sample) |
| 0x0C | u32 | pad | 0 |
| 0x10 | s16[16] | state | decoder history to prime the ADPCM decoder at loop time; only present when count≠0 (§11.4) |

**`AudioBankSound` — 0x08 bytes** (`internal.h:188-191`): `u32 sample` (offset rel. B of the
`AudioBankSample`) + `f32 tuning` (frequency factor; bank compiler default `sample_rate/32000`,
`assemble_sound.py:604-613`).

**`Instrument` — 0x20 bytes** (`internal.h:193-202`; writer `assemble_sound.py:617-636`)

| off | type | field |
|---|---|---|
| 0x00 | u8 | loaded (0 in ROM) |
| 0x01 | u8 | normalRangeLo |
| 0x02 | u8 | normalRangeHi |
| 0x03 | u8 | releaseRate (0…255; fade per tick = r·24, §7.4) |
| 0x04 | u32 | envelope (offset rel. B) |
| 0x08 | AudioBankSound | lowNotesSound |
| 0x10 | AudioBankSound | normalNotesSound |
| 0x18 | AudioBankSound | highNotesSound |

**`Drum` — 0x10 bytes** (`internal.h:204-210`; writer `assemble_sound.py:644-651`)

| off | type | field |
|---|---|---|
| 0x00 | u8 | releaseRate |
| 0x01 | u8 | pan (0…128) |
| 0x02 | u8 | loaded (0 in ROM) |
| 0x03 | u8 | pad |
| 0x04 | AudioBankSound | sound |
| 0x0C | u32 | envelope (offset rel. B) |

**`AdsrEnvelope` — 4 bytes per record** (`internal.h:150-153`; semantics §6.4/§7.4):
`{ s16 delay; s16 arg; }` big-endian, terminated by `delay ∈ {0,-1,-2,-3}`.

Machine (RAM) structs these are patched into — `AudioBank` = `{ Drum **drums; Instrument
*instruments[]; }` (`internal.h:212-215`), `CtlEntry` = `{ numInstruments, numDrums, Instrument**,
Drum** }` (`217-229`) — are useful if you reimplement the loader; a ROM parser only needs the
on-disk layout above.

### 10.5 Loading and runtime lookup (what a byte-exact replayer must replicate)

1. `bank_load_immediate(bankId)` (`load.c:582-612`): read the 16-byte bank header from `.ctl`,
   allocate `align16(entry.len)-16`, DMA `entry.data`, then patch:
   * `AudioBank.drums = B + drums_off`; each `Drum* = B + off`, then inside each drum patch
     `sound.sample = B + sample_off`, `drum.envelope = B + env_off`, and the sample's
     `loop/book = B + off`, `sampleAddr = tbl_blob_base + off` [V, `load.c:414-580`].
   * `AudioBank.instruments[i] = B + inst_table[i]`; inside each instrument patch the same.
   * The per-bank `CtlEntry` caches `numInstruments`, `numDrums`, pointers to the two tables.
2. Instrument lookup (`get_instrument`, `seqplayer.c:1404-1458`): clamp `instId >= numInstruments`
   to `numInstruments-1` (if `numInstruments==0` → no instrument); if the slot is NULL, walk
   `instId` downward; then require the pointer to lie inside the loaded bank pool (otherwise set
   `gAudioErrorFlags` and return NULL). On success, copy `envelope`/`releaseRate` into the layer's
   `AdsrSettings` and return `instId+1` as the "is instrument selected" marker.
3. Drum lookup (`seqplayer.c:783-817`): `index = finalPitch`; if `index >= numDrums` clamp to
   `numDrums-1`; `drum = drums[index]`; NULL drum ⇒ suppress note.
4. Sample loading to RSP: the note synthesis DMAs 9-byte frames from `sampleAddr`
   (`synthesis.c:756-914`), priming with `loop->state` on loop restarts
   (`synthesis.c:871-883`, `aSetLoop`) [V].

### 10.6 Bank data census (measured from the ROM)

* `.ctl` file: 97,856 bytes = 320-byte header + 38 bank records; bank records 256…5712 bytes.
* `.tbl` file: 2,216,704 bytes = 320-byte header + 14 sample-bank blobs; 219 distinct samples,
  4,685,554 bytes counted per bank-reference record (2,214,882 bytes of distinct sample bytes),
  520,595 VADPCM frames = 8,329,520 decoded PCM16 samples across bank references [V].
* 425 instrument slots of which **333 are non-NULL** (`instrument_list` entries that are not
  `null`); 832 drum slots, **all 832 non-NULL** [V].
* 462 sample records (one per sample per bank), 135 looping, 462 codebook records with **217
  byte-identical codebook contents**, 462 loop records with **210 byte-identical loop contents**
  [V]; docs/170's 421 counts distinct codebook *targets/data blobs referenced* under its
definition (docs/170 §7) — both figures are correct under their definitions, see §13.5.
* Per-bank inventory (38 rows) [V, `out/banks.json`; `ctl` sizes exclude the 16-byte header]:

| bank | inst | drums | sample recs | ctl bytes | tbl offset | tbl len |
|---|---|---|---|---|---|---|
| 0x00 | 6 | 0 | 6 | 1056 | 0x140 | 29088 |
| 0x01 | 9 | 0 | 8 | 1376 | 0x72E0 | 14800 |
| 0x02 | 3 | 0 | 3 | 560 | 0xACB0 | 26640 |
| 0x03 | 10 | 0 | 10 | 2000 | 0x114C0 | 45744 |
| 0x04 | 16 | 0 | 14 | 2560 | 0x1C770 | 218928 |
| 0x05 | 16 | 0 | 16 | 2912 | 0x1C770 | 218928 |
| 0x06 | 16 | 0 | 14 | 2592 | 0x51EA0 | 72608 |
| 0x07 | 15 | 0 | 14 | 2480 | 0x63A40 | 69360 |
| 0x08 | 27 | 0 | 27 | 4464 | 0x74930 | 283840 |
| 0x09 | 7 | 0 | 7 | 1328 | 0xB9DF0 | 43856 |
| 0x0A | 24 | 0 | 23 | 3824 | 0xC4940 | 384096 |
| 0x0B | 12 | 0 | 8 | 1568 | 0x1225A0 | 934608 |
| 0x0C | 16 | 64 | 21 | 4864 | 0x1225A0 | 934608 |
| 0x0D | 13 | 64 | 20 | 4608 | 0x1225A0 | 934608 |
| 0x0E | 7 | 0 | 7 | 1440 | 0x1225A0 | 934608 |
| 0x0F | 4 | 0 | 6 | 1104 | 0x1225A0 | 934608 |
| 0x10 | 10 | 64 | 11 | 3088 | 0x1225A0 | 934608 |
| 0x11 | 14 | 64 | 25 | 5312 | 0x1225A0 | 934608 |
| 0x12 | 12 | 0 | 13 | 2368 | 0x1225A0 | 934608 |
| 0x13 | 16 | 64 | 17 | 4064 | 0x1225A0 | 934608 |
| 0x14 | 5 | 0 | 1 | 416 | 0x206870 | 14976 |
| 0x15 | 10 | 64 | 16 | 3968 | 0x1225A0 | 934608 |
| 0x16 | 2 | 0 | 1 | 256 | 0x20A2F0 | 6480 |
| 0x17 | 13 | 64 | 23 | 4928 | 0x1225A0 | 934608 |
| 0x18 | 15 | 64 | 20 | 4416 | 0x1225A0 | 934608 |
| 0x19 | 13 | 64 | 23 | 5040 | 0x1225A0 | 934608 |
| 0x1A | 13 | 0 | 12 | 2272 | 0x1225A0 | 934608 |
| 0x1B | 12 | 64 | 17 | 4064 | 0x1225A0 | 934608 |
| 0x1C | 7 | 0 | 3 | 784 | 0x1225A0 | 934608 |
| 0x1D | 6 | 0 | 3 | 816 | 0x20BC40 | 71344 |
| 0x1E | 4 | 0 | 4 | 880 | 0x1225A0 | 934608 |
| 0x1F | 13 | 0 | 4 | 816 | 0x1225A0 | 934608 |
| 0x20 | 9 | 0 | 4 | 848 | 0x1225A0 | 934608 |
| 0x21 | 4 | 0 | 2 | 512 | 0x1225A0 | 934608 |
| 0x22 | 12 | 64 | 16 | 3808 | 0x1225A0 | 934608 |
| 0x23 | 8 | 0 | 5 | 1152 | 0x1225A0 | 934608 |
| 0x24 | 10 | 64 | 12 | 3216 | 0x1225A0 | 934608 |
| 0x25 | 16 | 64 | 26 | 5712 | 0x1225A0 | 934608 |

("ctl bytes" is the `.ctl` entry length including the 16-byte bank header; instruments/drums are
the JSON-length values from that header; "sample recs" = distinct sample records used by that
bank, so 27 in bank 0x08 does not mean 27 ROM samples are new — they can be shared through the
sample bank.)

### 10.7 Bank switching within a sequence

`chan_setbank n` (`0xC6`) consults the sequence's bank set (§2.4): with
`off = u16 gBankSetsData[seqId]`, `count = gBankSetsData[off]`, the new bank id is
`gBankSetsData[off + count - n]`; `n = 0` therefore selects the **first** bank listed in
`sound/sequences.json` (the default bank), and the runtime refuses the switch if that bank is not
loaded (`get_bank_or_seq(&gBankLoadedPool, 2, cmd) == NULL` → prints "BANK NOT CACHED" and keeps
the old bank) [V, `seqplayer.c:1835-1860`]. Only sequence 0 (513 switches) uses this command in
the corpus; music sequences rely on their single default bank, except sequence 0x0A whose set
contains two banks (0x10, 0x21) [V, §13.2].

### 10.8 `sound_banks/*.json` — the authoring schema that produces `.ctl`

The decomp does not extract banks from the ROM; it compiles them from JSON + AIFC samples
(`Makefile:628-651`). The schema, and how each bit maps to `.ctl`, is [V,
`tools/assemble_sound.py:274-663`; `sound/README.md:14-27`]:

```json
{
  "date": "1996-02-14",                 // -> bank header word 3 (BCD)
  "sample_bank": "sfx_1",              // -> which .tbl sample-bank blob the bank uses
  "envelopes": {                       // -> AdsrEnvelope blocks (one per name)
    "envelope0": [[2, 32700], [1, 32700], [32700, 29430], "hang"]
  },
  "instruments": {                     // -> Instrument structs (only values in instrument_list)
    "inst0": {
      "release_rate": 208,             // -> Instrument.releaseRate (or Drum.releaseRate)
      "envelope": "envelope0",         // -> Instrument.envelope
      "normal_range_lo": 0,            // -> low/normal sound selection bounds
      "normal_range_hi": 127,
      "sound":    "00_twirl",          // -> normalNotesSound {sample, tuning}
      "sound_lo": "..", "sound_hi": ".."   // optional lowNotesSound / highNotesSound
    },
    "percussion": [                    // -> Drum structs; instrument id 0x7F
      { "release_rate": 208, "pan": 64, "envelope": "envelope0", "sound": "07_rimshot" }
    ]
  },
  "instrument_list": ["inst0", "inst1", null, ...]   // index = chan/layer setinstr byte
}
```

* `sound` may be `{"sample": "name", "tuning": 1.5}`; `tuning` defaults to
  `aifc_sample_rate/32000` (`assemble_sound.py:604-613`).
* The `percussion` array length is the bank's `numDrums`; drum index = note number.
* `instrument_list` may contain `null` slots (`assemble_sound.py:638-642`), which become a 0 entry
  in the ctl instrument pointer table.
* C-style comments and `#if` version filtering are supported in the JSON
  (`assemble_sound.py:68-70/454-483`).
* The `.tbl` sample bank for a bank is built from `sound/samples/<sample_bank>/*.aiff` in filename
  sort order, 16-byte aligned (`assemble_sound.py:666-679`); the sample names in the JSON are
  files in that directory. The ROM maps `sample_bank` name → one of the 14 blobs.
* The `date` field is metadata only (BCD in the bank header); the runtime never reads it.

### 10.9 `gBankSetsData` (recap)

Format in §2.4; **160 B of payload** in a 256-byte allocated span at ROM `0x7CC620` (corrected 2026-11-09 —
the other 96 B are padding, §2.3/§2.4); 35 sequence records; 46 bank ids total; values
verified equal to `sound/sequences.json` for all 35 sequences [V].

---

## 11. VADPCM sample data

### 11.1 Frame layout

Sample data is a sequence of **9-byte frames**, each decoding to **16 s16 PCM samples** (16:1
compression from 16-bit). [V, `include/PR/abi.h:320-346` ("ADPCM decompression works on a block of
16 (uncompressed) samples. The previous 2 samples and 9 bytes of input are decompressed to 16 new
samples"); `synthesis.c:858-914` computes `temp = (samplePosInt - s2 + 0x10)/16; sampleAddr +
temp*9`.]

```
frame byte 0:  high nibble = e, scale = 1 << e      (e 0..15 → scale 1..32768)
               low  nibble = p, predictor index     (p < npredictors of the sample's book)
frame bytes 1..8: 16 signed 4-bit codes, high nibble first:
   code[i] = (i even) ? byte[1+i/2] >> 4 : byte[1+i/2] & 0xF
   sign-extend: if code >= 8 then code -= 16
   dequantised: q[i] = code[i] * scale
```

### 11.2 Codebook layout and expansion

A sample's book is `{ s32 order; s32 npredictors; s16 table[] }`; the table is read as

```
for predictor in 0..npredictors-1:
    for j in 0..order-1:
        for k in 0..7:
            table[predictor][j][k] = next_s16()      # npredictors*order*8 values total
```

(the 8 is because one predictor's coefficients are stored once per sample position in an 8-sample
half-frame; total byte size 8 + 16·order·npredictors) [V, `tools/aifc_decode.c:158-201`;
consistency check `synthesis.c:783-788` loads `order*npredictors*16` bytes into the RSP].

Before decoding, each predictor's table is expanded into an 8-row × (order+8) coefficient matrix
[V, `aifc_decode.c:172-199`, reproduced here as behaviour, not copied code]:

```
row[k][j]      = table[pred][j][k]                  for k=0..7, j=0..order-1
row[k][order]  = row[k-1][order-1]                  for k=1..7
row[0][order]  = 2048                               (= 1.0 in Q11)
for k=1..7:
    for j=0..k-1:   row[j][order+k] = 0
    for j=k..7:     row[j][order+k] = row[j-k][order]
```

### 11.3 Decode algorithm (complete, per frame)

State is `s16 state[16]`, initially all zeros for the first frame of a sample (and for a loop
restart it is replaced by the stored loop state — §11.4). For each frame:

```
for j in 0..1:                                   # two 8-sample groups
    in_vec[0..order-1] = (j == 0) ? state[16-order .. 15] : state[8-order .. 7]
    for i in 0..7:
        idx = j*8 + i
        in_vec[order + i] = q[idx]
        pred = floor( ( sum_{t=0..order+i-1} row[i][t] * in_vec[t] ) / 2048 )
        state[idx] = pred + q[idx]
output = state[0..15]                            # 16 s16 samples of this frame
```

`floor` is exact: the reference implementation divides by 2048 with truncation toward zero and
then subtracts 1 if the remainder was negative (`aifc_decode.c:218-229`), i.e. floor division; for
negative sums truncation toward zero would be wrong. `order` is the book's order; note that each
output sample in a group uses `order+i` taps, i.e. the dequantised codes of the samples already
decoded in the same group are fed back as additional taps.

[V: this is exactly the algorithm of `tools/aifc_decode.c:231-268`, which the decomp uses to decode
the retail AIFC files; independently validated against 135/135 loop records in the ROM, §11.6.]

### 11.4 Loop record and loop state (measured law)

* `loop.end` is the number of decoded samples to play (the player stops/restarts when
  `samplePosInt >= loop.end`, `synthesis.c:762-843`). `loop.start` is the restart sample.
* `loop.count == 0` means **no loop**; non-zero means **loop** (the engine only tests for zero,
  `synthesis.c:839-844`). In the US corpus every looping sample stores `count = 0xFFFFFFFF`
  (measured 135/135) [V].
* On restart the RSP loads the 16 s16 words of `loop.state` as its ADPCM history (via `aSetLoop`,
  `synthesis.c:871-883`; ABI note `abi.h:320-346`) [V].
* **Measured law for the stored state:** `loop.state[16]` equals the decoded samples
  `[16*floor(loop.start/16), 16*floor(loop.start/16)+16)` — the 16-sample frame that contains
  `loop.start`, not the 16 samples immediately preceding it. Verified for all **135/135** looping
  samples in the ROM (exact integer equality) [V, `bankparse.py`]. The exact RSP sample-accounting
  at the seam (whether these 16 primed samples are also re-output) is [?] (§15); a normal software
  replayer can simply decode the whole sample once and loop `[start, end)` — audibly identical for
  non-bit-exact purposes.
* `loop.end` can exceed the 16-aligned frame payload by 1 sample because the decomp's
  non-looping formula uses the *unpadded* byte length:
  `end = 16*(len//9) + (len%2) + (len%9)`; the stored `sampleSize = align(len,2)`
  (`assemble_sound.py:576-579`) [V]. A parser should use the stored `loop.end` (not recompute it)
  and decode `ceil(end/16)` frames; the last frame may read up to 9 bytes past `sampleSize`
  (16-aligned so it stays inside the sample bank) [?].

### 11.5 Hand-built decode test vector (no game data needed)

Choose `order = 2`, `npredictors = 1`, coefficient rows `coef[k][0] = 2048`, `coef[k][1] = 0`
for k=0..7. The book record is therefore (big-endian):

```
order = 2                      -> 00 00 00 02
npredictors = 1                -> 00 00 00 01
table: 8 × 0800 then 8 × 0000  -> 08 00 08 00 08 00 08 00 08 00 08 00 08 00 08 00
                                  00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
total book size 8 + 16*2*1 = 40 bytes
```

Frame (9 bytes): `30 12 34 56 78 9A BC DE F0`

* header `0x30` → scale exponent 3 ⇒ scale 8; predictor 0.
* codes: `1,2,3,4,5,6,7,8, 9,A,B,C,D,E,F,0` → sign-extended
  `1,2,3,4,5,6,7,-8, -7,-6,-5,-4,-3,-2,-1,0` → ×8 =
  `8,16,24,32,40,48,56,-64, -56,-48,-40,-32,-24,-16,-8,0`.
* prediction: with this book every row's only non-zero tap is `row[i][0] = 2048`, and
  `in_vec[0]` is the history sample 14 (0 for the first frame), so each prediction is
  `2048*0/2048 = 0` in group 0 and `2048*56/2048 = 56` in group 1 (history samples 6/7 = 56/−64).
* expected output, 16 s16:

```
[ 8, 16, 24, 32, 40, 48, 56, -64, 0, 8, 16, 24, 32, 40, 48, 56 ]
```

(Hand-verified; also produced by the implementation in `scratch/n64/work/sm64/bankparse.py`
`decode_sample`, which is the code validated in §11.6.)

### 11.6 Measured vector from the retail ROM (regression test)

First frame of the first sample of bank 0x00 (a real `sfx_1` sample), from ROM address `0x5936A0`
[V, `out/vadpcm_vector.json`]:

```
order = 2, npredictors = 2, book = 72 bytes
book table (32 s16):
  [-1181,-1744,-1894,-1791,-1552,-1259,-964,-698,
    3024, 3284, 3105, 2692, 2184, 1672, 1210, 822,
   -1827,-3370,-4589,-5459,-5979,-6162,-6034,-5637,
    3778, 5144, 6120, 6703, 6908, 6765, 6319, 5624]
frame = 00 02 00 26 00 00 01 40 00
expected 16 s16 (zero history):
  [0, 2, 2, 3, 5, 11, 14, 14, 12, 10, 8, 7, 9, 10, 9, 8]
```

### 11.7 Validation results (what proves the algorithm)

* All 462 sample records parsed, decoded and bounds-checked: 0 problems [V, `bankparse.py`].
* All **135/135** looping samples' `loop.state[16]` matched the decoded samples exactly under the
  law of §11.4 — an end-to-end check of frame layout, codebook layout/expansion, predictor
  selection, scale extraction, sign extension and the floor rounding [V].
* The book sizes satisfy `8 + 16*order*npredictors` for every record; sample data does not overlap
  (16-byte-aligned sample starts); `frames = sampleSize//9` for all records [V].

### 11.8 Replayer recipes: decode order, loop priming, pitch

1. For each `AudioBankSample`: read `book` → `order`, `npredictors`, table; read `loop` → start/end/
   count/state; read `sampleSize`; decode `ceil(end/16)` frames from `sampleAddr`; keep the PCM16
   array. For non-looping samples `end` is the playable length (watch the +1 quirk of §11.4).
2. Playback of note `n` (final pitch) with `tuning t`: read the PCM at rate
   `32000 * 2^((n-39)/12) * t` samples/s (or equivalently resample by
   `2^((n-39)/12)*t`); since the sample's own data is at its native rate, this reproduces the
   recorded pitch of the sample at `n = 39` and shifts 1 semitone per note number (§7.1).
3. Loop by wrapping the read position from `end` to `start` (optionally priming the decoder with
   `state` for an RSP-exact emulation; not needed for a PCM-cache replayer).
4. Apply envelope/volume/pan computed by the note engine (§7.4), and the mix law (§7.2).

---

## 12. Sequence 0 — the SFX program in detail

**Structure** [V, `sound/sequences/00_sound_player.s` and the ROM slice at `0x7B0980`]:

```
sequence_start:                       # offset 0x000
  seq_setmutebhv 0x60                 # D3 60
  seq_setmutescale 0                  # D5 00
  seq_setvol 127                      # DB 7F
  seq_settempo 120                    # DD 78
  seq_initchannels 0x3FF              # D7 03 FF   (channels 0..9)
  seq_startchannel 0..9               # 10 × (90+ch, u16 target) = 0x022F, 0x0298, 0x0240, …
  .seq_loop: seq_delay 20000          # FD 4E 20
             seq_jump .seq_loop       # FB xx xx
```

Each channel script does `chan_largenoteson; chan_setinstr 0; chan_setpanmix 127;
chan_setnotepriority 14; chan_setval 0; chan_iowriteval 5; chan_stereoheadseteffects 1;
chan_setdyntable <table>; chan_jump <main_loop>` (`00_sound_player.s:30-73`), i.e. all SFX
channels share the same structure and differ only in their dynamic table and their main loop.

The main loop (`00_sound_player.s:75-100`):

```
main_loop: chan_ioreadval 0          # poll trigger (slot 0; cleared by the read)
           chan_beqz …               # value 0 => nothing to do
           chan_setval 0
           chan_ioreadval 4          # read sound id (slot 4)
           chan_dyncall              # jump to table[soundId]
           … (force-stop handling)
```

**The 8 sound tables** (`chan_setdyntable` targets; u16 sequence offsets indexed by sound id)
[V, ROM-measured; the US active sizes are also confirmed by assembling the checked-in .s with
`asmcheck.py`, §13.3]:

| table (label in `.s`) | sequence offset | entries |
|---|---|---|
| `.channel0_table` | 0x14C | 112 |
| `.channel1_table` | 0x8F6 | 56 |
| `.channel2_table` | 0xBB4 | 64 |
| `.channel38_table` (channels 3 and 8) | 0xF8E | 128 |
| `.channel4_table` | 0x1AF3 | 40 |
| `.channel59_table` (channels 5 and 9) | 0x1E4E | 128 |
| `.channel6_table` | 0x2971 | 32 |
| `.channel7_table` | 0x2B1D | 64 |
| **total** | | **624** |

Note: the checked-in `.s` also contains larger tables (115/56/80/138/40/128/32/77 = 666
`sound_ref` lines) — those extra lines are inside **non-US `#if` branches**; for VERSION_US the
active count is 624. This was proven by assembling the source under `-DVERSION_US` and comparing
with the ROM byte-for-byte (`asmcheck.py`, §13.3), so use 624, not 666 [V]. (The
decomp's `tools/seq_decoder.py:597-609` hardcodes exactly 112,56,64,128,40,128,32,64 for US.)

**Channel script targets in sequence 0** (each table entry points at a *channel script*, not a
layer): the entry scripts follow the pattern
`chan_setbank n; chan_setinstr m; chan_setlayer 0, <layer>; … chan_end`; sequence 0 contains 513
`chan_setbank`, 517 `setinstr`, 121 `chan_setenvelope`, 26 `setdecayrelease`, 578 `setlayer`
instruction sites — it is by far the most code-heavy sequence (13,456 B) [V, §13].

**Game-side driving** [V]:

* `play_sound(soundBits)` (and the continuous-sound update loop) pick the bank/channel, write
  `soundScriptIO[4] = soundId` and `soundScriptIO[0] = 1`, and set the channel's volume, pan,
  freqScale and reverb directly from the game state (`external.c:1341-1530`; sound id is extracted
  from `soundBits` with `SOUNDARGS_SHIFT_SOUNDID`).
* The SFX programs read the trigger with `chan_ioreadval 0` (slots 0–3 auto-clear after read,
  `seqplayer.c:2140-2146`), so a sound stays "triggered" for exactly one tick.
* Reverb in sequence 0 comes from slot 5: the game computes a distance-dependent value and writes
  it to `soundScriptIO[5]`; the shared `.set_reverb` script copies it to a temporary byte with
  `chan_writeseq_nextinstr 0, 1` and then to `chan_setreverb` (`00_sound_player.s:215-243`,
  `external.c:1308-1312`) [V].
* `chan_setbank` inside the SFX scripts selects one of sequence 0's 11 banks
  (`sequences.json` line 3) depending on the sound category; this is the only place bank switching
  is used in the whole corpus [V, §10.7].

**Sound ID inventory:** `include/sounds.h` defines the ids — **483 `#define SOUND_*` lines,
477 unique names** (the same count as docs/170); the game's sound table maps them to
sequences/channels/banks. An SFX importer should read `sounds.h` + the 624-entry table; the table
itself only says where each id's script lives, not what the sound is called [V, C].

## 13. Opcode census over all US sequences

### 13.1 Method (re-runnable, stated so the numbers can be audited)

`scratch/n64/work/sm64/census.py`:

1. Load `Mario64N64/Super Mario 64 (USA).z64`, verify sha1 and z64 magic.
2. Read `scratch/n64/decomp/sm64/assets.json`; slice `.ctl` (`@sound ctl us`), `.tbl`
   (`@sound tbl us`) and the 34 `sound/sequences/us/*.m64` entries (§2.5).
3. Locate `gMusicData` by the contiguous-blob law (`tbl_end`) and parse its `ALSeqFile`; slice
   sequence 0 (13,456 B); verify all 34 sequence entries against the assets.json slices.
4. Walk every sequence as a **graph of scripts** (§4.5): start in `seq` context at offset 0; follow
   startchannel/setlayer/setenvelope/call/jump/branch references; seed sequence 0's 8 dynamic
   tables with the US entry counts of §12; mark `readseq`/`writeseq`/short-note-table targets as
   data. Count each **distinct (context, instruction offset)** once (a site reachable from several
   entry points is not double counted). Any byte that does not match the opcode table in its
   context is recorded as an unknown.
5. Report per-sequence totals, per-context/per-opcode counts, masked-operand distributions, and
   bytes neither decoded nor marked as reference data ("unreached").

The opcode table used is exactly `include/seq_macros.inc` (US branch) + the semantics of
`src/audio/seqplayer.c`; it is transcribed in `census.py` and matches the decomp's own decoder
tables (`tools/seq_decoder.py:4-140`, whose only US differences are the seq-0 table seeding and
`force_large_notes`, `seq_decoder.py:334-336/597-609`) [V].

### 13.2 Corpus totals

* sequences: **35** (seq 0 + 34 music); total bytes **113,585** = seq0 13,456 + music 100,129.
* decoded instruction sites: **37,182** = sequence 826 + channel 10,452 + layer 25,799 +
  envelope 105.
* **There are zero unknown opcodes in the corpus.** Decoder errors / out-of-range references: 0
  as well. (The acceptance rule allows each unknown to be named with file/offset/context instead;
  with 0 there is nothing to name. The 15 unknowns seen in an earlier variant of this run came
  from seeding sequence 0's tables with non-US entry counts — see §13.5.)
* unreached bytes: **592** of 113,585 (0.52 %), all dead data in retail files (§13.4).
* stream start points per sequence are listed below (channel scripts + layer scripts);
  envelope blocks: 26, all in sequence 0.

Per sequence:

| id | file | ROM offset | size | items | unreached | chan starts | layer starts |
|---|---|---|---|---|---|---|---|
| 0x00 | 00_sound_player | 0x7B0980 | 13456 | 5101 | 115 | 494 | 603 |
| 0x01 | 01_cutscene_collect_star | 0x7B3E10 | 619 | 242 | 0 | 7 | 12 |
| 0x02 | 02_menu_title_screen | 0x7B4080 | 8254 | 2832 | 86 | 48 | 101 |
| 0x03 | 03_level_grass | 0x7B60C0 | 5122 | 1530 | 4 | 33 | 83 |
| 0x04 | 04_level_inside_castle | 0x7B74D0 | 2494 | 766 | 32 | 25 | 48 |
| 0x05 | 05_level_water | 0x7B7E90 | 4780 | 1332 | 71 | 16 | 39 |
| 0x06 | 06_level_hot | 0x7B9140 | 2451 | 841 | 4 | 8 | 36 |
| 0x07 | 07_level_boss_koopa | 0x7B9AE0 | 3418 | 1004 | 4 | 12 | 66 |
| 0x08 | 08_level_snow | 0x7BA840 | 8143 | 2528 | 4 | 27 | 83 |
| 0x09 | 09_level_slide | 0x7BC810 | 7432 | 2451 | 4 | 51 | 140 |
| 0x0A | 0A_level_spooky | 0x7BE520 | 5674 | 1561 | 4 | 21 | 51 |
| 0x0B | 0B_event_piranha_plant | 0x7BFB50 | 1395 | 368 | 47 | 10 | 14 |
| 0x0C | 0C_level_underground | 0x7C00D0 | 4887 | 1641 | 89 | 31 | 88 |
| 0x0D | 0D_menu_star_select | 0x7C13F0 | 134 | 52 | 0 | 2 | 3 |
| 0x0E | 0E_event_powerup | 0x7C1480 | 3129 | 977 | 4 | 15 | 52 |
| 0x0F | 0F_event_metal_cap | 0x7C20C0 | 2770 | 1080 | 47 | 26 | 42 |
| 0x10 | 10_event_koopa_message | 0x7C2BA0 | 552 | 253 | 0 | 6 | 10 |
| 0x11 | 11_level_koopa_road | 0x7C2DD0 | 4741 | 1486 | 4 | 34 | 71 |
| 0x12 | 12_event_high_score | 0x7C4060 | 271 | 105 | 0 | 4 | 5 |
| 0x13 | 13_event_merry_go_round | 0x7C4170 | 1657 | 453 | 29 | 6 | 8 |
| 0x14 | 14_event_race | 0x7C47F0 | 197 | 72 | 0 | 3 | 3 |
| 0x15 | 15_cutscene_star_spawn | 0x7C48C0 | 644 | 305 | 0 | 5 | 11 |
| 0x16 | 16_event_boss | 0x7C4B50 | 3435 | 1090 | 4 | 18 | 48 |
| 0x17 | 17_cutscene_collect_key | 0x7C58C0 | 671 | 278 | 0 | 6 | 11 |
| 0x18 | 18_event_endless_stairs | 0x7C5B60 | 1777 | 711 | 32 | 12 | 9 |
| 0x19 | 19_level_boss_koopa_final | 0x7C6260 | 3515 | 1084 | 4 | 11 | 34 |
| 0x1A | 1A_cutscene_credits | 0x7C7020 | 14313 | 4345 | 0 | 15 | 117 |
| 0x1B | 1B_event_solve_puzzle | 0x7CA810 | 216 | 86 | 0 | 3 | 7 |
| 0x1C | 1C_event_toad_message | 0x7CA8F0 | 208 | 82 | 0 | 3 | 8 |
| 0x1D | 1D_event_peach_message | 0x7CA9C0 | 432 | 173 | 0 | 4 | 11 |
| 0x1E | 1E_cutscene_intro | 0x7CAB70 | 1764 | 578 | 0 | 6 | 12 |
| 0x1F | 1F_cutscene_victory | 0x7CB260 | 2058 | 827 | 0 | 8 | 18 |
| 0x20 | 20_cutscene_ending | 0x7CBA70 | 1882 | 573 | 0 | 5 | 17 |
| 0x21 | 21_menu_file_select | 0x7CC1D0 | 781 | 239 | 4 | 5 | 10 |
| 0x22 | 22_cutscene_lakitu | 0x7CC4E0 | 313 | 136 | 0 | 4 | 6 |

("chan starts"/"layer starts" are distinct script entry points discovered, i.e. channel scripts and
layer scripts; seq 0 has many because all 624 sound-table entries are channel-script starts.)

### 13.3 Independent validations (why the census can be trusted)

1. **Decomp disassembler agreement**: `scratch/n64/decomp/sm64/tools/seq_decoder.py` was run on the
   ROM slices of all 35 sequences (sequence 0 placed in a `…/us/00_sound_player.m64` path so the
   tool applies its US seq-0 handling). Result: **0 files with any stderr** — no "unrecognized
   instruction", no "reference to oob label", no "mid-instruction label", no EOF anomalies
   [V, `validate.py`]. This is a *second, independent* implementation of the opcode tables.
2. **Checked-in assembly equals the ROM**: `sound/sequences/00_sound_player.s` (the decomp's
   hand-maintained disassembly of sequence 0) was assembled with `asmcheck.py` (a macro assembler
   for `include/seq_macros.inc` + the file's `.set`/`#if` usage). Result: **13,452 assembled bytes
   are byte-identical to ROM sequence 0**; the ROM's header length is 13,456, the last 4 bytes are
   zero padding [V]. This proves (a) the .s is the authoritative statement of sequence 0's bytes,
   (b) the active US dynamic-table sizes are 112/56/64/128/40/128/32/64 = 624 (the larger counts
   in the source are inside non-US `#if` branches), and (c) this doc's decode of sequence 0 is not
   missing instructions that the disassembler knows about.
3. **Cross-check with docs/170**: see §13.5.

### 13.4 Unreached bytes

592 bytes are not reached by the reference graph and are not table/envelope data:

* sequence 0: 115 bytes — includes the four regions `0x216C` (11 B), `0x22F1` (2 B), `0x23CB`
  (2 B), `0x2A6D` (21 B) that the decomp's disassembler lists as hand-decoded "unused" regions
  (`seq_decoder.py:610-617`), plus envelope-unused regions and tail/padding. Decoding the three
  layer regions as layer scripts adds 4+1+1 = 6 new layer instruction sites and the channel region
  adds 8 new channel sites before they jump into already-decoded live code (the two unused
  envelope regions add 4+5 envelope entries); docs/170 decodes these regions too, which is the
  +14 in the reconciliation of §13.5.
* music sequences: mostly 4-byte dead fragments; the largest are `0C_level_underground` 89 B,
  `02_menu_title_screen` 82 B, `05_level_water` 71 B, `0B_event_piranha_plant` 47 B,
  `0F_event_metal_cap` 47 B. Example: `03_level_grass.m64 +0x7E = D6 0F C1 FF` (a stray
  `seq_disablechannels 0x000F` + two bytes that are not a valid instruction start in context).
* These bytes must **not** be executed by a loader and can be ignored by a parser
  [V, `census.py` gap report].

### 13.5 Reconciliation with docs/170 (n64-census)

docs/170's independent parser reports, for the same fixture:
`35 sequences / 113,585 bytes / 37,715 instructions = SEQ 826 + CHAN 10,457 + LAYER 25,808 +
soundref 624; unknown opcodes 0, errors 0`. The exact reconciliation is:

```
this doc's census                                    37,182
  - envelope entries (docs/170 has no envelope ctx)    -105
  + seq 0's four unreferenced regions, which docs/170
    additionally decodes as scripts (my classifier
    counts 6 layer + 8 chan; docs/170 splits 9/5
    because those regions jump into shared code)       +14
  + u16 soundref table entries counted as items
    (this doc counts them as data, 624)                +624
                                                   = 37,715  == docs/170
```

Agreements: both report **SEQ = 826 exactly**, both report **0 unknown opcodes and 0 errors**, and
both recover sequence 0 from `gMusicData` and seed the 8 sound tables with the same US entry lists
(112+56+64+128+40+128+32+64 = 624). The counts differ only in (a) whether envelope blocks count as
instructions, (b) whether table entries count as instructions, and (c) the 14 instruction sites in
sequence 0's dead regions.

Bank cross-check with docs/170 — agreements: 38 ctl banks; 14 distinct sample banks; 425
instrument slots / 333 non-NULL; 832 drum slots, all non-NULL; 462 sample records / 219 distinct
sample-data records; 4,685,554 B of sample data (as referenced by bank records); 520,595 VADPCM
frames = 8,329,520 decoded PCM16 samples; 210 distinct loop records; `gBankSetsData` @ ROM
`0x7CC620`, 35 sequence records, 46 bank assignments [V]. The three differences visible between
earlier drafts have been reconciled as counting-definition differences (docs/170 §7 and §11 now
carry the corrected definitions; both docs use these definitions):

1. **Codebooks**: 462 codebook records; **421 distinct codebook *locations/data blobs referenced***
   (docs/170 §7) vs **217 distinct *byte-identical contents*** (this doc; key
   `order, npredictors, table bytes`). Both correct, different dedupe scope.
2. **`SOUND_*` ids**: **483 `#define SOUND_*` lines = 477 unique names** in `include/sounds.h`
   (both docs now use this definition; an anchored grep of `^#define\s+SOUND_\w+`).
3. **Multi-bank sequence**: the only two multi-bank sequences are **0x00** (11 banks) and
   **0x0A `0A_level_spooky`** (banks `10` and `21`; docs/170's "seq 0x10" was a typo, corrected in
   docs/170 §5/§7). This doc's read of ROM `gBankSetsData` agrees byte-for-byte with
   `sound/sequences.json` for all 35 records [V].

**The earlier "15 unknowns"** in sequence 0 is reproducibly caused by seeding the 8 tables with
the *non-US* entry counts visible in the `.s` source (115/56/80/138/40/128/32/77 = 666 entries):
the extra entries then point into code/data and produce 15 unknown bytes. With the US counts
(624 entries) the unknown count is **0** [V, measured both ways]. This is why §12 states the
US-active table sizes explicitly.

### 13.6 Per-opcode counts (all 35 sequences; distinct instruction sites; `s0` = sequence 0)

Because the walker de-duplicates by (context, offset), a site reachable from several scripts is
counted once; these are corpus **sites**, not execution-path counts. Contexts: sequence 826,
channel 10,452, layer 25,799, envelope 105.

**Sequence context (826):**

| opcode | total | s0 | in music |
|---|---|---|---|
| startchannel | 500 | 10 | 490 |
| delay | 98 | 1 | 97 |
| settempo | 63 | 1 | 62 |
| initchannels | 36 | 1 | 35 |
| setvol | 36 | 1 | 35 |
| setmutebhv | 35 | 1 | 34 |
| jump | 21 | 1 | 20 |
| disablechannels | 15 | 0 | 15 |
| end | 15 | 0 | 15 |
| setmutescale | 3 | 1 | 2 |
| getvariation | 2 | 0 | 2 |
| bgez | 1 | 0 | 1 |
| bltz | 1 | 0 | 1 |

Every other sequence opcode has **0** sites in the corpus: `testchdisabled`, `subvariation`,
`setvariation`, `reservenotes`, `unreservenotes`, `transpose`, `transposerel`, `addtempo`,
`changevol`, `mute`, `setshortnotevelocitytable`, `setshortnotedurationtable`,
`setnoteallocationpolicy`, `setval`, `bitand`, `subtract`, `call`, `loop`, `loopend`, `delay1`,
`beqz`.

**Channel context (10,452):**

| opcode | total | s0 | in music |
|---|---|---|---|
| delay | 2703 | 4 | 2699 |
| setlayer | 1444 | 578 | 866 |
| setvol | 1320 | 0 | 1320 |
| end | 947 | 457 | 490 |
| pitchbend | 834 | 0 | 834 |
| setinstr | 752 | 517 | 235 |
| setbank | 513 | 513 | 0 |
| setpan | 463 | 1 | 462 |
| setnotepriority | 273 | 30 | 243 |
| largenoteson | 230 | 8 | 222 |
| setreverb | 187 | 4 | 183 |
| call | 168 | 168 | 0 |
| setval | 163 | 163 | 0 |
| setenvelope | 121 | 121 | 0 |
| setvibratoextent | 102 | 21 | 81 |
| setpanmix | 37 | 22 | 15 |
| setdecayrelease | 26 | 26 | 0 |
| jump | 25 | 25 | 0 |
| freelayer | 18 | 18 | 0 |
| iowriteval | 17 | 17 | 0 |
| ioreadval | 15 | 15 | 0 |
| setmutebhv | 12 | 12 | 0 |
| setvibratorate | 10 | 10 | 0 |
| stereoheadseteffects | 10 | 10 | 0 |
| delay1 | 8 | 8 | 0 |
| setdyntable | 8 | 8 | 0 |
| beqz | 7 | 7 | 0 |
| bltz | 6 | 6 | 0 |
| writeseq | 6 | 6 | 0 |
| reservenotes | 4 | 4 | 0 |
| subtract | 4 | 4 | 0 |
| unreservenotes | 4 | 4 | 0 |
| dyncall | 3 | 3 | 0 |
| setvolscale | 3 | 3 | 0 |
| break | 2 | 2 | 0 |
| readseq | 2 | 2 | 0 |
| testlayerfinished | 2 | 2 | 0 |
| bgez | 1 | 1 | 0 |
| loop | 1 | 1 | 0 |
| loopend | 1 | 1 | 0 |

Zero-site channel opcodes: `freqscale`, `transpose`, `hang`, `dynsetdyntable`, `dynsetlayer`,
`largenotesoff`, `iowriteval2`, `ioreadval2`, `ioreadvalsub`, `disablechannel`,
`startchannel` (channel-context form), `setnoteallocationpolicy`, `setsustain`,
`setvibratorate linear`/`setvibratoextent linear`, `setvibratodelay`,
`setupdatesperframe_unimplemented`.

**Layer context (25,799):**

| opcode | total | s0 | in music |
|---|---|---|---|
| notedvg (`0x00+p`) | 11797 | 93 | 11704 |
| notevg (`0x80+p`) | 6287 | 0 | 6287 |
| notedv (`0x40+p`) | 1941 | 908 | 1033 |
| call (`0xFC`) | 2229 | 40 | 2189 |
| end (`0xFF`) | 1675 | 401 | 1274 |
| delay (`0xC0`) | 1056 | 99 | 957 |
| transpose (`0xC2`) | 331 | 153 | 178 |
| portamento (`0xC7`) | 229 | 229 | 0 |
| jump (`0xFB`) | 88 | 88 | 0 |
| legatoon (`0xC4`) | 65 | 65 | 0 |
| setpan (`0xCA`) | 56 | 56 | 0 |
| setinstr (`0xC6`) | 27 | 27 | 0 |
| loop / loopend | 7 / 7 | 7 / 7 | 0 |
| portamentooff (`0xC8`) | 3 | 3 | 0 |
| legatooff (`0xC5`) | 1 | 1 | 0 |

Zero-site layer opcodes: the short-note commands (`0xC1`, `0xC3`, `0xC9`, `0xD0+i`, `0xE0+i`) and
the short-note note forms are never selected in this corpus (§4.7).

**Envelope context (105):** `envelope_line` 79 + `envelope_goto` 26, all in sequence 0; 26
envelope blocks, none uses `disable`/`hang`/`restart`.

**Masked-operand distributions (whole corpus)** [V, `out/census.json`]:

* `chan_setlayer` layer index: 0→868, 1→398, 2→125, 3→53.
* `seq_startchannel` channel: 0→67, 1→60, 2→55, 3→41, 4→34, 5→26, 6→34, 7→22, 8→21, 9→38,
  10→34, 11→33, 12→19, 13→7, 14→6, 15→3.
* layer note pitches (low 6 bits): notedvg 53 distinct values 7…62 (most common 34×1001, 39×766,
  46×599); notedv 58 distinct 0…62 (39×217); notevg 54 distinct 7…62 (17×381). All opcode pitches
  stay within 0–63; higher absolute pitches come only from transposition.
* I/O slots: `chan_ioreadval` uses 0 (8×), 4 (5×), 1, 7; `chan_iowriteval` uses 5 (12×), 0 (2×),
  7 (2×), 1 — slots 0/4/5 are the SFX trigger / sound-id / reverb convention (§12).
* `chan_setnotepriority`: values 2…14 (no 0/1/15).
* operand ranges observed: `settempo` 50…211; `setvol` 0…127; `setpan` 0…127; `setpanmix` 0 or
  127; `setreverb` 0…60; `pitchbend` −124…23; `setvibratorate` 1…70; `setvibratoextent` 0…115;
  `setdecayrelease` 3…220; `chan_setinstr` includes 0x7F (percussion, 14 sites in 14 music
  sequences) and 0x80 (sawtooth, 1 site in sequence 0); `chan_setbank` 0…10;
  `setmutebhv` values 0/32/96/128; `setmutescale` 0/40; `setvolscale` 127 only.

### 13.7 What is *not* in the corpus

These opcodes exist in the engine/format but have zero occurrences in the US sequences, so their
documented semantics are from the code only (marked [?] where a corpus test would matter): all
`reservenotes`/`unreservenotes` variants in sequence context, `seq_call`/`seq_loop`/`seq_end`
usage sites, `seq_transpose`/`seq_transposerel`/`seq_addtempo`/`seq_changevol`/`seq_mute`/
`seq_setmutebhv` variants not listed above, `chan_hang`, `chan_freqscale`, `chan_transpose`,
`chan_dynsetdyntable`, `chan_dynsetlayer`, `chan_ioreadval2`/`iowriteval2`/`ioreadvalsub`,
`chan_disablechannel`, `chan_startchannel` (channel-context variants), `chan_largenotesoff`,
`chan_setupdatesperframe`, `chan_setnoteallocationpolicy`, `chan_setsustain`,
`chan_setvibrato*linear`, `chan_setvibratodelay`, `chan_setvol` in sequence 0; all short-note layer
opcodes; envelope `disable`/`hang`/`restart`. A strict decoder must still accept them.

---

## 14. Version scope, and what this doc must not be used for

This document is **US (NSME) only**. The same engine family in other SM64 releases (JP, EU,
Shindou, iQue CN) and in other Nintendo EAD N64 games moves opcode values around. Concrete deltas
visible in the decompilation's version guards (read these before reusing any table on another
release):

* `seq`/`chan` `reservenotes`/`unreservenotes`: `0xF1/0xF2` on US/JP, `0xF0/0xF1` on EU/SH/CN
  (`include/seq_macros.inc:158-195`, `seqplayer.c:1647-1662`) [V].
* `chan_setnotepriority`: `0x60+bits` on US/JP; `0xE9` with a full u8 on EU/SH/CN
  (`seq_macros.inc:465-548`, `seqplayer.c:2183-2187` vs `2003-2017`) [V].
* EU/SH add relative branches (`0xF2/0xF3/0xF4`), `chan_setbankandinstr` (0xEB),
  `chan_setenvelope`-like layer opcodes, `chan_setnotepriority` as an exact command, SH chan
  layout changes (0x88 setlayer/3 bits, 0x80 testlayerfinished/3 bits), and re-purpose `seq`/`chan`
  `0xDA/0xDC` for the fade state machine (`seqplayer.c` version branches; `seq_decoder.py:142-147`
  `sh_chan_overrides`) [V].
* JP uses a different tempo unit (`TEMPO_SCALE = 1`, `gTempoInternalToExternal = 300`, so JP
  `seq_settempo` values behave like US BPM*48 on a different comparator) and some float codegen
  differs (`internal.h:49-53`, `heap.c:1261-1265`) [V].
* Sequence files themselves are version-specific (the ROM offsets and even sizes differ; compare
  `assets.json` eu/jp/sh entries). Do not mix a US parser with EU data.
* The SGI `ALSeqPlayer`/`ALBankFile` family (Zelda 64, N64 Sound Tools) is a **different format
  with similar-looking concepts** (different file magic, different opcode tables, ALBank/ALWaveTable
  structs); docs/166 covers OoT/MM. Nothing here should be applied to those formats.

---

## 15. Open questions [?]

1. **Absolute MIDI-note calibration.** The format stores semitone ratios and per-sample tuning, not
   the sample's recorded pitch, so "note 39 = C4/MIDI 60" is a sample-set convention, not a format
   fact. Needs the audio oracle (`docs/169`) or measurement of sample fundamentals: measure a few
   instrument samples' fundamental frequency, then verify note 39's absolute pitch per instrument.
2. **RSP loop-seam sample accounting.** `loop.state` is the decoded frame containing `loop.start`
   (measured, §11.4), and the ABI says the primed 16 samples are copied to the output. Whether a
   cycle therefore re-plays a frame at the seam, and exactly how `samplePosInt`/`smp2` masking
   skips it, is not resolved bit-exactly here. A PCM-cache replayer that loops `[start,end)`
   audibly matches; a bit-exact RSP emulator should verify against the oracle.
3. **`loop.end` +1 quirk.** Non-looping samples can have `end = 16*frames+1`; the RSP decode of the
   extra frame reads 9 bytes past `sampleSize` (16-aligned, so inside the bank). Inaudible?
   Needs an oracle capture.
4. **`value` scratch across ticks.** In C it is an uninitialised stack local (`seqplayer.c:1495`,
   `2239`); the retail binary reuses the same stack slot, so it *appears* persistent across ticks.
   Whether any retail sequence actually relies on persistence was not proven; a decoder should
   treat it as per-tick.
5. **Short-notes mode** (`chan_largenotesoff`) has a different layer operand layout (§6.3). No US
   data exercises it; the layout is from code only.
6. **Synthetic wave ids 0x81–0x83** are valid by table (`gWaveSamples[4]`, `data.c:340-379`) but
   the corpus only uses 0x80; whether other SM64 sequences use 0x81–0x83 or how ids ≥ 0x84 fail is
   unverified (code indexes without a bound check).
7. **Note allocation policy** (`setnoteallocationpolicy`) values are stored/passed through; the
   actual note-pool selection policy is not decoded here.
8. **US `chan_testlayerfinished` when the layer is NULL**: US code leaves `value` unchanged (EU sets
   -1, `seqplayer.py`/`seqplayer.c:2120-2129`); scripts should not rely on that.
9. **`playPercentage` naming**: the decomp field holds the note's *delay* operand, not a percentage
   (§7.2). Confirm with the original source-of-truth when available; the engine output is
   unambiguous (`layer->delay = sp3A`).
10. **docs/170 cross-checks**: the three apparent count differences (codebooks, `SOUND_*` ids,
    two-bank sequence id) are resolved as counting-definition differences — see §13.5; both docs
    now state the definition used. No open question remains there.
11. **EU/JP/SH/CN opcode deltas** (§14) are documented here only as warnings; the other releases
    need their own opcode tables if 8Cetra ever supports them.
12. **Which sequence plays when** (game-side selection) is out of scope: the mapping from game
    events to sequence ids is in `src/game/` and not part of the sound format.

---

## 16. Sources

### 16.1 Primary (engine and decompilation)

All paths are relative to `scratch/n64/decomp/sm64/` unless stated; commit `9921382`.

| Source | What it establishes |
|---|---|
| `sound/sequences/00_sound_player.s` | full checked-in disassembly of sequence 0 (assembles byte-identically to ROM, §13.3) |
| `sound/sequences.json` | sequence id ↔ name ↔ bank list |
| `include/seq_macros.inc` | canonical byte encodings of every sequence/channel/layer/envelope command (US branch) |
| `include/seq_ids.h` | sequence ids, `SEQ_BASE_ID`/`SEQ_VARIATION` |
| `include/sounds.h` | SFX sound-id constants |
| `src/audio/seqplayer.c` | the script interpreter: every opcode's implementation (channel 1488-2230, sequence 2232-2735, layer EU copy 460-965, state structs 231-570) |
| `src/audio/copt/seq_channel_layer_process_script_copt.inc.c` | US inlined layer interpreter (operand order/semantics) |
| `src/audio/internal.h` | struct layouts, constants (`TATUMS_PER_BEAT`, `TEMPO_SCALE`, `MUTE_BEHAVIOR_*`, `NOTE_PRIORITY_*`, `M64ScriptState`, bank structs) |
| `src/audio/load.h`, `src/audio/load.c` | sequence/bank load, `ALSeqFile` headers, `patch_audio_bank` pointer patching, bank sets |
| `src/audio/effects.c` | mixing law (14-82), portamento (147-174), vibrato (176-262), ADSR state machine (345-543) |
| `src/audio/playback.c` | note init/alloc, synthetic waves (855-909), release (742-813) |
| `src/audio/heap.c` | audio buffer parameters and `gTempoInternalToExternal` (1185-1266) |
| `src/audio/data.c` | note-frequency table (141-159), pitch-bend table (100-139), default tables/envelope (162-181), waves (340-379), audio presets (52-82) |
| `src/audio/external.c/.h` | players, sequence play/fade, SFX driving (1341-1530), I/O slots |
| `src/audio/synthesis.c` | ADPCM decode setup, loop/state use, `aLoadADPCM` (756-914) |
| `include/PR/libaudio.h`, `lib/src/alBnkfNew.c` | `ALSeqFile`/`ALSeqData`, offset→pointer patching |
| `include/PR/abi.h` | RSP audio ABI, ADPCM block/loop semantics (320-346) |
| `assets.json` | ROM offsets for `.ctl`, `.tbl`, 34 music sequences |
| `tools/assemble_sound.py` | `.ctl`/`.tbl`/`gMusicData`/`gBankSetsData` writers: exact layout (§10, §2.3) |
| `tools/aifc_decode.c` | VADPCM decoder reference (codebook expansion 158-201, frame decode 231-268) |
| `tools/seq_decoder.py` | decomp's independent opcode tables and seq-0 table seeding (US: 597-609) |
| `sm64.us.sha1` | expected ROM hash |

### 16.2 Community / corroboration [C]

| Source | Use |
|---|---|
| `scratch/n64/decomp/seq64/abi/1 - SM64.xml` (seq64 project, GPL-3) | independent mnemonic names (`notedvg`/`notedv`/`notevg`, `ldelay`, `shortvel`, …) and operand order corroboration; nothing was copied from it |
| seq64 source tree `scratch/n64/decomp/seq64/` | corroboration of note/short-note grammar; not needed to implement |
| decomp repository `n64decomp/sm64` (the checkout cited above) | the decompilation itself |

### 16.3 This round's measurement artefacts (scratch, gitignored)

| Artefact | Contents |
|---|---|
| `scratch/n64/work/sm64/census.py` + `out/census.json`, `out/summary.txt`, `out/sequences/*.m64`, `out/seq0.m64`, `out/banksets.bin` | ROM locating, sequence census, extracted sequences, bank sets |
| `scratch/n64/work/sm64/bankparse.py` + `out/banks.json`, `out/vadpcm_report.txt`, `out/vadpcm_vector.json` | ctl/tbl parsing, struct layouts, VADPCM decode+validation |
| `scratch/n64/work/sm64/asmcheck.py` + `out/seq0_assembled.bin` | mini-assembler proving seq 0 source == ROM |
| `scratch/n64/work/sm64/validate.py` + `out/seqcheck/us/00_sound_player.m64` | decomp-disassembler cross-check, VADPCM vector generation |
| `scratch/n64/work/sm64/report.py` + `out/doc_numbers.md` | every number quoted in this doc |

Re-run on this checkout (PowerShell; all writes stay under `scratch/n64/work/sm64/`):

```powershell
$py = "C:\Users\I'm Mat Man\.dsh\dsh-runtimes\dsh-primary-runtime\dependencies\python\python.exe"
& $py scratch\n64\work\sm64\census.py
& "C:\Users\I'm Mat Man\.dsh\dsh-runtimes\dsh-primary-runtime\dependencies\python\python.exe" scratch\n64\work\sm64\bankparse.py
& "C:\Users\I'm Mat Man\.dsh\dsh-runtimes\dsh-primary-runtime\dependencies\python\python.exe" scratch\n64\work\sm64\asmcheck.py
& "C:\Users\I'm Mat Man\.dsh\dsh-runtimes\dsh-primary-runtime\dependencies\python\python.exe" scratch\n64\work\sm64\validate.py
& "C:\Users\I'm Mat Man\.dsh\dsh-runtimes\dsh-primary-runtime\dependencies\python\python.exe" scratch\n64\work\sm64\report.py
```

### 16.4 What this doc does not contain

No extracted game data beyond the small structural/regression vectors in §11.5/§11.6 (a 40-byte
synthetic codebook, a 9-byte frame, and one 9-byte frame + 72-byte codebook from the ROM as a
regression vector), no binaries, no emulator work. The user's ROM and the decomp are read-only
inputs; nothing in 8Cetra's product code was changed for this document.

---

*End of docs/165.*

