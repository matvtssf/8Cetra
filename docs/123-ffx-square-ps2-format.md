# 123 — FFX / Square PS2 format: the P0 research report

**Phase P0 of docs/122.** Research only: no product code changed. Evidence tags: **[M]** = measured
through the PSF-SPU-Player oracle (MCP `psf-spu-player` server / `psf_spu_trace.exe`, same emulator
core the GUI displays); **[C]** = confirmed in code (disassembly of `ffxpatch.irx` or container
parser) or in corpus data (all 92 fixtures); **[U]** = unresolved. Probes live under `scratch/ps2/`
(uncommitted, dossier rule); this document is the deliverable.

Method, per plan 122 §122.3: PSF2 unpack/repack → driver disassembly → corpus census → synthetic
BGM injection repacked into real containers and measured through the oracle → voice-allocation
traces over the whole corpus. The repack round-trip proof came first: rebuilding `109 Battle`
unmodified produced a **byte-identical 8694-line trace (0 differing lines)** vs the original, so
synthetic measurements run on a container the driver accepts as real.

## 123.1 Container (PSF2 / miniPSF2)

Both ends of the container were read from the oracle's own parser
(`audacious-plugins-master/src/psf/corlett.cc`, `eng_psf2.cc`) and verified against fixtures:

* Header, PSF-family: `"PSF"` + version byte (`0x02`), `R` (reserved size u32), `N` (compressed
  program size u32), CRC32 of program, then `R` bytes reserved, `N` bytes zlib program, optional
  `[TAG]` text (records separated by `0x0A` **or** `0x00`, `key=value`). For PSF2 the filesystem
  lives in the **reserved area**; `N = 0` for every fixture.
* Filesystem: `u32 count` at 0, then `count` × 48-byte dirents
  (`name[36] NUL-padded`, `u32 offs@36`, `u32 uncomp@40`, `u32 bsize@44`).
  `uncomp==0 && bsize==0` → subdirectory block; **all `offs` are relative to the FS root**
  (the recursive loader in `load_file_ex` never rebases `top`). File data at `offs`:
  `X = ceil(uncomp/bsize)` u32 zlib-block sizes, then the blocks. [C]
* miniPSF2 holds `music/data/musicNNN.bgm`, `wave/waveNNNN.wd`, `psf2.ini`; `_lib=ffx.psf2lib`
  in the tag area. `psf2.ini` = IRX load order, last line `ffx.irx NNN` = **music number to
  play** (matches BGM id at +4/+6). [C]
* `ffx.psf2lib` = 7 ELF32-MIPS IRX: `cdvdnul`, `fakesif`, `ffx` (1449 B shim), **`ffxpatch`
  (141 425 B = the sound driver)**, `libsd` (Sony), `myhost`, `psf2`. [C]
* `scratch/ps2/psf2tool.py` lists/extracts/repacks; round-trip proof above. Repack output
  recomputes layout; the driver accepts it (same trace).

## 123.2 BGM sequence format

Header (0x20 bytes), fields verified against all 92 files:

| off | size | field | evidence |
|---|---|---|---|
| +0 | 4 | `"BGM "` magic (word-compare `0x204D4742` in driver at `0xC45C`) | [C] |
| +4 | 2 | sequence id (u16) | [C] |
| +6 | 2 | associated WD id — **equals +4 and the WD header id, 92/92** | [C] |
| +8 | 1 | track count; corpus 2..37, median 12, 20 songs >16, 6 songs >24 (reproduces plan 122's measurement exactly) | [C] |
| +9..+B | 3 | constant `05 00 00` except The Prelude (`+B=0x28`); meaning [U] | [C] |
| +0xC | 2 | u16; **does NOT seed tempo** — songs with no `0x08` event never tick regardless of this value [M] | [M] |
| +0xE | 2 | PPQN = 48 (all fixtures) | [C] |
| +0x10 | 4 | score length = offset just past the last track, **92/92 == computed end**; files are zero-padded to 2 KB multiples beyond it | [C] |

Tracks at +0x20 are **sequential**, not an offset table: `u32 payloadSize` then payload, next
track repeats. Event stream inside a track: **varlen delta** (MIDI style: 7-bit groups MSB-first
with continuation bit) + opcode byte + operands. Track ends with opcode `0x00` (handler sets the
cursor NULL). **All 1105 tracks in all 92 songs parse to exact payload-boundary ends with a final
`0x00` using the operand widths in §123.3 — zero desyncs.** [C]

The driver rejects opcodes with bit 7 set (`andi 0x80` → error path, event skipped) — only
`0x00..0x7F` are valid. [C]

## 123.3 Opcode table (all 128)

Source of truth: the dispatcher at `ffxpatch.irx` `0x6314` (`lbu op, (cursor)`;
`sll ×4` + table at vaddr **`0x17500`**; `jalr`). Widths from per-handler cursor-advance
extraction (`scratch/ps2/handlers3.json`) with manual reads for varlen/indirect cases; counts
from the 92-song census (`scratch/ps2/census_zero.json`). "no-op" = handler `0x031b0` (shared
`jr ra`, no cursor advance). Semantic abbreviations: trk = track struct (a2), ctx = music ctx (a0).

### Used in the FFX corpus (31 + 2 unknowns)

| op | width | count | meaning | ev |
|---|---:|---:|---|---|
| 0x00 | 0 | 1105 | end of track (cursor ← NULL) | [C] |
| 0x02 | 0 | 84 | loop begin: sets ctx `+0x370` bit0, snapshots per-track cursor/delta state into ctx save slots; a special path (cursor == `ctx+0+0x13c`) reads a varlen **through a stack copy** — the real cursor is never advanced, so width 0 is exact. Loop-count law [U] | [C] |
| 0x03 | 0 | 79 | loop end: sets ctx `+0x370` bit1 | [C] |
| 0x08 | 1 | 433 | tempo: `ctx+0x358 ← byte<<12`, clears `+0x35c/+0x360`; drives tick advance. Mid-song changes apply (verified: rate halves immediately after a 60→120 event) [M]. 19/92 songs use >1 tempo value; Macalania ramps 30→87 in small steps (tempo glissando = many discrete 0x08) | [C][M] |
| 0x0A | 1 (signed) | 95 | sets `ctx+0x364 ← byte<<12`, clears `+0x368/+0x36c`. **Tick-inert**: alone it starts no ticks, and beside `0x08` it does not change the rate [M]. Always appears at tick 0 of track 1 (95/95) with BPM-like values 30..80. Exact role [U] (a second tempo layer / pending target) | [C][M] |
| 0x0C | 2 | 135 | time signature: byte0 → ctx `+0x18`, byte1 (0→1) → ctx `+0x1a`, ctx `+0x14 ← (0xC0/denom)*numer` = ticks per measure (the tick accumulator's wrap limit) | [C] |
| 0x0D | 1 | 11 | wave/bank slot: `b & 0x1F` selects a driver wave-table entry (table at `0x18BC0` + `0x18C40`); binds instrument table to tracks. Corpus operands {0×8, 1×1, 20×2}; never multi-valued per song. With a single WD container **every slot 0..31 sounds identically** and omitting 0x0D entirely still sounds — the loader auto-binds the one WD [M]. **No song references more than one WD** — plan 122's open bank question answered | [C][M] |
| 0x10 | 0 | 19234 | note-on, previous key+vel (→ shared note-on `0x2D50`) | [C] |
| 0x11 | 2 | 33073 | note-on key, vel (stored trk `+0x24/+0x25`) | [C] |
| 0x12 | 1 | 72858 | note-on key, previous vel | [C] |
| 0x13 | 1 | 21994 | note-on previous key, vel | [C] |
| 0x18 | 0 | 81845 | note-off previous key (→ shared `0x2E70`) | [C] |
| 0x1A | 1 | 65314 | note-off key (stored trk `+0x24`) | [C] |
| 0x20 | 1 | 1043 | program change: resolves regions from the **bound WD** (`trk+0x18` table: `+8` count, `+0x20+4·prog` offsets); caches prog at `trk+0x136`, sets `trk+0x135=0x10`, resets ADSR caches `+0xc4/+0xc8 ← -1`; unknown prog sets ctx `+0x384` bit0 (missing-instrument flag). **Different programs select different samples**: SSA 69632 / 108800 / 117120 and pitch 1625 / 3865 / 2433 for programs 0/1/2 on 109 Battle [M] | [C][M] |
| 0x22 | 1 (signed) | 5976 | volume → trk `+0x28 ← (byte>0 ? (byte<<19)+0x80000-0x1000 : byte<<19)`, clears `+0x2c/+0x30`, sets global flush flag. Scales VOLL/VOLR per §123.4 [M] | [C][M] |
| 0x24 | 1 (signed) | 30081 | expression: identical structure, trk `+0x34` (clears `+0x38/+0x3c`). Same `f()` law as 0x22 [M] | [C][M] |
| 0x26 | 1 (signed) | 1847 | pan → trk `+0x40 ← (byte+0x40)<<12`, clears `+0x44/+0x48`; if trk `+0xa4` (LFO2 shape) is 0 also clears `+0xbc`. Asymmetric law, §123.4 [M] | [C][M] |
| 0x28 | **varlen** | 4 | reads a varlen into trk `+0x104`. VGMTrans's "1 byte" is only accidentally right here: all 4 corpus occurrences are single-byte values (census boundaries exact) | [C] |
| 0x29 | 0 | 4 | clears trk `+0x104`, sets `+0x10c ← -1` (pair with 0x28). Zero-operand proven by both handler read and exact-boundary parse | [C] |
| 0x31 | 1 | 13 | ADSR parameter: byte cached trk `+0xc4`, merged into voice ADSR word bits 8–14 (mask `0x7F00`, `byte<<8`) for owner voices, pushed via libsd call `0x15D2C` with flag `0x300` | [C] |
| 0x34 | 1 | 13 | ADSR2 field: cached trk `+0xc7`, sets voice word bits 22–28 (mask `0xE03FFFFF`, `byte<<22`), libsd flag `0x400` | [C] |
| 0x35 | 1 | 33 | ADSR2 field: cached trk `+0xc8`, sets voice word bits 16–20 (mask `0xFFE0FFFF`, `byte<<16`), libsd flag `0x400` | [C] |
| 0x3C | 1 | 524 | sustain pedal: byte≠0 → trk `+0xe8` bit2 + bit2 on every owner voice's `voice+0x4c`; byte=0 clears both. **With sustain on, a note keeps sounding after note-off; with it off, it releases** [M] | [C][M] |
| 0x3E | 1 | 10 | trk `+0x26` bit5 set (byte≠0) / clear (byte=0) | [C] |
| 0x40 | 3 | 17 | LFO #1 setup: byte0<<12 → trk `+0x70` (depth); byte1 → rate divisor `0x10000/byte1` (0→256) at `+0x68`; byte2&0x0F → shape from 16-entry table at `0x174C0` → `+0x64`; clears `+0x7e/+0x7c`; pushed to owner voices. **Produces time-varying pitch (vibrato)** — trajectory oscillates under oracle [M] | [C][M] |
| 0x41 | 0 | 2 | `trk+0x64 ← 0` (clears LFO1 shape pointer) | [C] |
| 0x47 | 2 | 17 | byte0 → trk `+0x80` (u16), byte1 → trk `+0x82` (u16); both feed the LFO1 application amplitudes (voice push multiplies `+0x82` into voice `+4`) | [C] |
| 0x50 | 3 | 11 | LFO #2 setup: byte0<<12 → trk `+0xb0`, byte1 → rate `+0xa8`, byte2&0x0F → shape table → `+0xa4`; clears `+0xbc/+0xb8/+0xc2/+0xc0`. Pan (0x26) checks `+0xa4` | [C] |
| 0x5C | 2 | 2170 | pitch bend: `value = b0 + (b1<<7) - 0x2000` stored trk `+0x128`; scaled `(value × trk+0x133) >> 5` → `+0x126`; apply via `0x51DC`. Byte-pair equivalence proven: (128,71) ≡ (0,72) → same rewrite 1514 [M]. **Path note:** the `0x51DC` rewrite at zero bend writes 1493 where note-on wrote 1625 — two pitch paths differ by ~×0.919 [M]; reconciling them is P3 work (`0x13E4` callee) | [C][M] |
| 0x5D | 1 | 68 | bend sensitivity: signed byte → trk `+0x133`, rescales `+0x126` from current bend | [C] |
| 0x60 | 0 | 940 | trk `+0xe8` \|= `0x3C00`; global flush `0x1933C ← 1` | [C] |
| 0x61 | 0 | 44 | trk `+0xe8`: clear `0x3000`, set `0x0C00`; global flush | [C] |
| 0x7F | 0 | 359 | pure no-op (`jr ra; nop`) — "init padding" as VGMTrans guessed | [C] |

### Present in the driver but unused by FFX (widths from disassembly) [C]

| op | width | notes |
|---|---:|---|
| 0x01 | 0 | body unread [U] |
| 0x04 | 0 | push loop frame (4-deep ring at trk `+0x124`, saves cursor/delta) |
| 0x05 | 1 | repeat current frame `byte` times (0→256); restores saved cursor while counting |
| 0x06 | 0 | pop loop frame |
| 0x07, 0x0E, 0x0F, 0x14–0x17, 0x1C–0x1F, 0x2D, 0x3A, 0x3B, 0x57, 0x5E, 0x5F, 0x63, 0x66, 0x67, 0x6A, 0x6B, 0x6D–0x6F, 0x72–0x77, 0x7A–0x7E | 0 | shared no-op handler |
| 0x09 | 2 | tempo slide on the `0x358` group → `+0x35c/+0x360` via helper `0x2CC0` |
| 0x0B | 2 | slide on the `0x364` group: byte0 count (0→256), byte1 **signed** step → `+0x368/+0x36c` |
| 0x19 | 2 | unread body [U] (VGMTrans had it) |
| 0x1B | 1 | unread body [U] |
| 0x21 | 2 | unread body [U] |
| 0x23, 0x25, 0x27 | 1 + varlen-helper call | unread [U] |
| 0x2A, 0x2B, 0x2E–0x30 | 0 | unread [U] |
| 0x2C | 1 + varlen | unread [U] |
| 0x32, 0x33, 0x36–0x38 | 1 | unread [U] (family with 0x31/0x34/0x35 — likely more ADSR fields) |
| 0x39 | 2 | unread [U] |
| 0x3D, 0x3F | 1 | unread [U] |
| 0x42 | 1 | byte<<12 → trk `+0x70`, clears `+0x7e` (LFO1 depth re-set family) |
| 0x43, 0x45, 0x4B, 0x4D, 0x53, 0x55 | 1 + varlen | unread [U] |
| 0x44, 0x46, 0x4A, 0x4C, 0x4E | 1 | unread [U] |
| 0x48 | 3 | unread body [U] (VGMTrans had it) |
| 0x49 | 0 | unread [U] |
| 0x4F | 2 | unread [U] |
| 0x51 | 0 | unread [U] |
| 0x52, 0x54, 0x56 | 1 | unread [U] |
| 0x58 | 1 | unread [U] (VGMTrans had it) |
| 0x59, 0x5A | 1 | unread [U] |
| 0x5B | 1 + tail jump | unread [U] |
| 0x62 | 2 + tail jump | unread [U] |
| 0x64, 0x65, 0x68, 0x69 | 0 | unread [U] |
| 0x6C | 1 + tail jump | unread [U] |
| 0x70, 0x71 | 1 + tail jumps | unread [U] |
| 0x78 | 2 + tail jump | unread [U] |
| 0x79 | 0 | unread [U] |

VGMTrans's case list was the skeleton; every "no idea" op it listed that FFX actually uses
(`0x0A, 0x0D, 0x28, 0x31, 0x34, 0x35, 0x3E, 0x40, 0x47, 0x50, 0x5D, 0x60, 0x61, 0x7F`) now has a
width and a code-level effect above. Remaining [U] bodies are all FFX-unused (the importer will
never see them); they are listed for completeness of "all 128", not as blockers.

## 123.4 Measured effect laws (synthetic → oracle)

Setup: hand-built BGM injected into `109 Battle`'s container (its WD, ini, lib untouched),
traced through the MCP server. Voice values are SPU2 register units (VOLL/VOLR max 0x7FFF).

**The `f()` scalar.** Velocity (0x11 byte), volume (0x22), and expression (0x24) feed the *same*
function; measured points (all three agree exactly):

| input x | 0 | 1 | 16 | 32 | 64 | 96 | 127 |
|---:|---:|---:|---:|---:|---:|---:|---:|
| f(x) | 0 | 85 | 730 | 1419 | 2795 | 4171 | 5505 |

`f(x) ≈ 43.02x + 42` for x>0 (residual ≤2 LSB), `f(0)=0`. [M]

**Combination law:** `VOLL = f(vel) · f(vol) · f(expr) / f(127)²` — verified at
(vel64,vol64,expr127)→1419, (vel127,vol64,expr127)→2795, (vel64,vol127,expr127)→2795,
(vel127,vol127,expr127)→5505, (vel32,vol32,expr127)→365, (vel127,vol64,expr64)→1419,
(vel64,vol127,expr64)→1419. Region attenuation (WD byte +0x16, `127` on instrument 0 of
109) further scales this; with atten=127 the ceiling is 5505 here.
VOLR = VOLL when pan is center. [M]

**Pan (0x26, signed byte b, pan position `p=(b+64)<<12`), vel=vol=expr=127:**

| b | -64 | -32 | 0 | 32 | 63 | (no 0x26 event) |
|---:|---:|---:|---:|---:|---:|---:|
| VOLL | 0 | 5807 | 7743 | 6594 | 5505 | 5505 |
| VOLR | 0 | 0 | 0 | 2752 | 5505 | 5505 |

Asymmetric, **center is byte 63** (which equals the no-event default), VOLL can *exceed* the
un-panned level (7743 > 5505), and b=-64 mutes. The law is not constant-sum; exact curves for
b<63 and b>63 need a finer sweep — recorded as [M] points, formula [U]. Corpus pan-byte range
not yet swept. [M]

**Pitch.** `PITCH = 4096 · 2^((key − unity)/12 + cents/1200)`, where `unity = (0x3A −
region[+0x13]) mod 256` and `cents` = VGMTrans finetune-table formula (index 136 → 0 cents).
WD instrument 0 region 0 of 109 Battle: unity byte `0xEE` → unity **76**, finetune idx 136 →
0 cents. Predictions vs oracle: key48 → 812.7 / measured **811**; key60 → 1625.5 / **1625**;
key72 → 3251 / **3250**. Octave doubling exact. [M][C]

**Bend (0x5C).** `value = b0 + (b1<<7) − 8192`; scaled by sensitivity `trk+0x133` (`>>5`);
rewrite pitch for bend pairs (0,64)=value0 → **1493**, (0,72)=value1024 → **1514**,
(128,71)=value1024 → **1514**. The zero-bend rewrite (1493) differs from the note-on pitch
(1625) — the apply path (`0x51DC`→`0x13E4`) computes a different base; [U] until P3
parity work pins `0x13E4` down. [M]

**Sustain (0x3C).** With `0x3C 1`, voice 0 still active 1.0 s after a note-off at ~0.6 s;
with `0x3C 0`, silent. [M]

**Tempo (0x08).** 96-tick retrigger cycle: byte 60 → 1.912 s, byte 120 → 0.957 s (ratio exact;
absolute duration ≈0.956× the nominal 48-PPQN value — importer must replicate this tick→seconds
conversion for oracle parity). No 0x08 → only delta-0 events ever run (initial effective tempo
0; header +0xC irrelevant). Mid-song change applies immediately. 0x0A does not affect rate alone
or beside 0x08. [M]

**LFO (0x40).** With `(32, 16, 0)` the voice's pitch trajectory oscillates (209 points over
0.9 s, raw values moving 1493↔…) instead of staying flat — vibrato confirmed; rate/depth
transfer function [U] (needs a period measurement pass). [M]

**Program (0x20).** Per-program sample selection confirmed via SSA (§123.3). [M]

**Bank (0x0D).** Slots 0,1,15,16,31 and *omitted* all produce the identical voice
(pitch 1625, SSA 69632) on single-WD containers. [M]

## 123.5 WD bank / sample format

Header [C, VGMTrans `SquarePS2/WD.cpp` + verified on fixtures]:

| off | size | field |
|---|---|---|
| +0 | 2 | `"WD"` |
| +2 | 2 | WD id — equals BGM +4/+6, 92/92 |
| +4 | 4 | sample section size (corpus 324 240..1 003 904, median 498 064) |
| +8 | 4 | instrument count (1..25, median 8) |
| +0xC | 4 | region count (1..104, median 27.5) |
| +0x20 | 4·n | instrument pointers (relative to WD start; contiguous region runs; last instr ends at `ptr[0] + regions·0x20` = sample section start) |

Region = 0x20 bytes: `+0` stereo flag, `+1` first/last flags (bit0/bit1 → key ranges),
`+2` u16 unknown (bit0 used), `+4` u32 sample offset (**relative to the sample section**,
masked `& 0xFFFFFFF0`), `+8` u32 loop start, `+0xC` u16 ADSR1, `+0xE` u16 ADSR2,
`+0x10` u16 unknown (corpus value `0xD513` on 109), `+0x12` finetune index (VGMTrans table →
cents), `+0x13` unity byte (`0x3A − b mod 256`), `+0x14` key-high, `+0x15` unknown (127),
`+0x16` attenuation (0..127), `+0x17` pan, `+0x18..0x1F` zero. Verified against oracle:
ADSR 1/2 written by driver = region bytes (0x00FF/0x5FC8) exactly. [C][M]

Sample section = **raw SPU-ADPCM streams, no per-sample header**: each sample begins after
**16 zero bytes** (delimiter; VGMTrans `PSXSampColl` scan law), block = 16 bytes
(shift/filter byte1 flags byte — flags 0/2 continuation, bit0 end, bit1 loop). Loop start
comes from the region field, not from sample metadata. [C]

## 123.6 Voice / core allocation (full-corpus oracle traces, 4 s × 92 songs)

`scratch/ps2/voice_census.md` (+ `.json`): **this corrects plan 122's preliminary note.**

* **Core 1 IS used** — 3 songs: `110 Victory!` (max 6 simultaneous on core 1),
  `221 Ride ze Shoopuf` (4), `412 Darkness` (5). Core 1 control registers are written by
  many songs, but only these three key on core-1 voices. [M]
* Corpus-wide **max simultaneous on core 0 = 24** (`221`, `412` reach it exactly; `110` and
  `417` reach 24 distinct). Median per-song max-sim = 9, mean 9.5, p90 = 19. [M]
* 3 songs exceed 24 *total distinct* voices (only because of core 1): 110 (24 core-0
  distinct + core-1 voices), 221, 412. No song exceeds 24 distinct on core 0. [M]
* Implication for the profile/ff9 target: FFX *needs* the 48-voice profile for honest playback
  of 3 songs and for headroom on the two at-24 songs; the ff9 (24-voice) downsize touches
  those 3 songs plus zero-margin cases — a much smaller downsize problem than feared, but a
  real one.

## 123.7 Oracle work done in P0 (external tool, additive, not shipped)

The plan sanctioned local oracle fixes; four landed in
`C:\AI_Work\PSF-SPU-Player\tools\mcp_server.py` (Python post-processing only — no C rebuild):

1. **SPU2 register decoder** for `0xBF900xxx` writes (the plan's known gap): 0x400 per core,
   24 voices × 0x10 (VOLL/VOLR/PITCH/ADSR1/ADSR2 — data-verified), control pairs from
   +0x180 (MAINVOL…KON/KOFF/PMON/NON/EON, ENDX at +0x1A0). `register_writes`,
   `pitch_trajectory`, `writes_by_register` now work on PS2 songs.
2. **Core-merge fix**: voice snapshots were keyed by voice number alone, so core 1's idle
   rows masked core 0's sounding state (`snapshot_at` returned 0 active voices on sounding
   songs). Keys are now `(core, voice)`; rows carry `core`.
3. **Exposure of `voll/volr/ssa/lsa/nax`** in `snapshot_at` (the tracer always logged them;
   the server dropped them).
4. Guard: `tools/check_mcp.py` **15/15 green** after the changes (FF7 PSF1 path unaffected).

Remaining oracle gaps: [U] exact tempo fixed-point (measure a known-BPM reference in P3);
`0x13E4` pitch-callback semantics; `k="w"` rows still lack a `core` field (derivable from
address); the trace tool's own C-side decoder stays PS1-only by design.

## 123.8 Plan deltas vs docs/122 (costed P1–P4 update)

1. **VU meter (user spec, this session — supersedes 122 §122.2.6's "two rows of 24")**: when
   PS2 music is loaded, the VU meter gets **3 vertical buttons on its right edge** selecting
   **8-channel / 24-channel / 48-channel views**. P1 implements profile-aware rendering plus
   this button triplet (en+ja strings, screenshots as verification). Core 0/core 1 grouping
   remains the 48-view's structure (divider + labels), per 122.
2. **Track ceiling**: user: "up to 64" — unchanged from 122 (`kMaxModelTracks` 32→64,
   `trackBits`→`uint64_t`). FFX max is 37 tracks (Other World) — 64 gives headroom; no
   finding requires more.
3. **Voice census shrinks the ff9-downsize risk (P4)**: only 3 songs need cross-core
   merging/dropping for a 24-voice target; 2 more sit at exactly 24 on core 0 (no
   headroom, but legal). Budget P4 as small; the loss ledger will name 110/221/412 first.
4. **Bank numbers (122 §122.2.4) — resolved**: the format has **one WD per song** (92/92),
   associated by id (BGM +4 = +6 = WD +2). `0x0D` is a driver-side wave *slot*, values
   {0,1,20} in-corpus, audibly inert on single-WD containers. Model: `AkaoBank` gains an id
   (default 0; use the WD id as bank identity), program changes stay single-bank for FFX;
   the multi-WD machinery is unnecessary for FFX but the id still slots cleanly into FF9's
   `FE 14` mapping. No song references multiple banks [C].
5. **Effects (122 §122.2.5)**: the measurable effect set from FFX music is:
   sustain (0x3C), pitch bend + sensitivity (0x5C/0x5D), LFO/vibrato family
   (0x40/0x41/0x47, second LFO 0x50), ADSR field overrides (0x31/0x34/0x35), track-flag
   toggles (0x60/0x61), tempo map incl. stepped glissandi (0x08), pan/volume/expression
   scalars. P3 maps these into docs/114–116 lanes/nodes; each gets en+ja; anything
   approximated is named in the report. Loop internals (0x02 count, 0x04–0x06 frames) are
   modelled as loop markers (FFX never uses 0x04–0x06).
6. **Tempo fidelity (P2/P3)**: tick→seconds runs ≈×0.956 of the nominal 48-PPQN conversion
   [M]; the importer must use the driver's conversion, not textbook BPM, or every oracle
   parity test will drift. Pin the constant in P3 with a longer measurement.
7. **Pitch apply path**: note-on and bend-apply compute different bases (1625 vs 1493 at
   zero bend) [M]; P3 must reconcile `0x13E4` before claiming register parity.
8. **Phases P1/P2 sizing**: unchanged in shape; P0 findings reduce P4 and fill P0's exit
   (table + laws + census + voice findings + synthetic proofs). P2's import driver now has
   complete widths for every opcode FFX uses (incl. 0x28 varlen and the 0-operand pair
   0x29/0x41) — no import-blocking unknowns remain.
9. **OUTPUT DECISION REVERSED (the user, 2026-10-21, this session): PS2 IS an output
   target.** *"FF10 music importing should target its own FF10 output driver and we should be
   able to export to psf2."* Plan 122's D5/"no PS2 writer" is superseded (122 §122.0 decision
   block, §122.2.8 rewritten, P4 row updated). Concretely for costing:
   * **New `ffx` output driver (P4, size L)**: a **BGM encoder** over §123's 128-opcode table
     (every FFX-used op has width + measured law — the encoder's contract; varlen deltas,
     sequential sized tracks, `+0x10` length, header fields), a **WD encoder** (region records
     as §123.5; samples are SPU-ADPCM — a PS1 collection transcodes near-identity, 16-zero
     delimiters between samples), and a **PSF2 container writer** (the exact layout
     `scratch/ps2/psf2tool.py` already round-trip-proved byte-identical to the oracle).
   * **Driver binary stays user-supplied**: exporter resolves `ffx.psf2lib` beside the source
     fixtures / configured path (FF8's data-only pattern, docs/65) — never emitted, never
     committed (D9).
   * **Default output target of an FFX import becomes `ffx`** (was `ff9` per D5); ff9 remains
     the downsize target with its ledger.
   * **Verification bar for P4 gains**: exported PSF2 plays in the PSF-SPU-Player oracle,
     register/voice parity against the source song within stated tolerance (the P0 traces are
     the baseline), and re-import through our own P2 loader.

## 123.9 Open questions ([U])

1. Header `+0xC` semantics (not tempo; probably authoring metadata — unused by the driver at
   playback).
2. `0x0A` / second tempo-group purpose (always tick 0 track 1, never tick-affecting).
3. Exact loop-count mechanism for 0x02 (special-path varlen read via stack copy).
4. Pan curve formula beyond the measured points; corpus pan-byte distribution.
5. LFO transfer function (period vs byte1, depth vs byte0, shape table contents at 0x174C0).
6. `0x51DC`/`0x13E4` pitch-path divergence (also P3).
7. Body semantics of the FFX-unused [U] opcodes (not import-blocking).
8. WD `+0x10` u16 (corpus `0xD513`); region `+0x18..0x1F` tail (zeros on 109).
9. BGM `+9..+B` bytes (constant `05 00 00` except The Prelude).

## 123.10 Reproducing P0

```text
python scratch/ps2/psf2tool.py list "FFXPS2\109 Battle.minipsf2"
python scratch/ps2/psf2tool.py extract <song> <outdir>      # manifest.json
python scratch/ps2/census.py zero                           # 92 songs, 0 desync
python scratch/ps2/header_wd.py                             # header + WD laws
python scratch/ps2/handlers3.py                             # 128 widths -> handlers3.json
python scratch/ps2/operand_census.py                        # 0x0D / 0x0A corpus use
python scratch/ps2/synth.py all                             # synthetic laws via MCP
python scratch/ps2/laws2.py                                 # bend/tempo/bank/velvol/WD
python scratch/ps2/tempo_layer.py                           # tempo layering
python C:/AI_Work/PSF-SPU-Player/tools/check_mcp.py         # 15/15 after server patches
# voice census: scratch/ps2/voice_census.md (92 traces, voice_census.py)
```

Oracle: MCP server `C:/AI_Work/PSF-SPU-Player/tools/mcp_server.py` (stdio JSON-RPC; client in
`scratch/ps2/mcp_client.py`), tracer `source/build/mingw32-release/psf_spu_trace.exe` (MOTW
checked clean before first launch; GUI players never started).
