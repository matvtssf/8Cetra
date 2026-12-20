# 118 — Square SMD/WDS ("FFT engine") PlayStation music: the Xenogears input driver, output-target translation and the effect-lane plan

> **2026-12-20 capability audit:** this is an earlier round's record. Statements about a driver having no output writer or defaulting to FF9 describe that round, not today: Xenogears now targets its own `xgpsx` playback driver, and 22 output writers are registered (19 writable, 3 read-only). The current state is `docs/247-effects-destination-capability-audit.md`.

**Status: research round, 2026-10-21 (03:00–… Pacific).** This document is the deliverable of the 3AM
round specified in `scratch/smdwds/3am-smd-wds-research-prompt.md`. It characterises Xenogears' SMD
sequence + WDS sample-bank engine from the 46 self-contained PSFs in `XGPSX/`, designs the future input
driver, answers what carries to our FF7/FF8/FF9 writers, and names the effect-lane and typed-node work the
model would need. It changes no product code.

**Evidence tags** (used the same way as docs/47 and docs/110):

| tag | meaning |
|---|---|
| **[M]** | measured on this machine in this round, with the file/command cited |
| **[C]** | code-read: a fact about a named source location (our tree or the VGMTrans reference) |
| **[D]** | design decision of this round, with its reason stated |
| **[U]** | unverified/open, with what would settle it |

All artefacts live under `scratch/smdwds/` (untracked): probes in the root, per-workstream findings in
`opcodes/`, `wds/`, `effects/`, `census/`. The reproduction commands are in §15.

---

## 0. The short version

* **Xenogears uses one engine for everything.** A PS-X EXE driver reads a **128-entry command
  dispatch table** at VMA `0x80050624` (index `status − 0x80`), keeps a 0x158-byte struct per track,
  and is fed by two data blocks in every PSF: an **SMD sequence bank** (ASCII `smds`, always at text
  offset `0xF0000`, VMA `0x80100000`) and **WDS sample banks** (ASCII `wds `). The sequencer core —
  dispatch table, handlers, static tables — is **byte-identical in all 46 files**; the images are
  partial per-song RAM snapshots whose module population varies (23 hash groups), never the opcode
  behaviour [M].
* **The note encoding is decoded and oracle-checked.** A status byte `< 0x80` is velocity; the next
  byte `d` carries `key = octave·12 + d/19` and `duration = delta_time_table[d % 19]` (explicit
  delta byte when the table gives 0). Our decoder's **every note onset matches VGMTrans's MIDI
  exactly in all 46 songs**; note totals are identical in 36, and the 10 differences are VGMTrans
  replaying one extra infinite-loop iteration at the tail (our stream is the exact prefix) [M].
* **The corpus:** 46 songs, **71,956 notes**, 203,676 decoded events, **7–25 tracks (median 21)**,
  892 track endings (113 end-of-track, 779 loop-forever), 23 songs with a percussion table,
  **73 real WDS banks** (995 instrument records, 605 looped / 371 one-shot samples, 24,998,848
  decoded samples), plus 31 copies of the byte-identical shared bank 38 and 46 driver-internal
  template headers [M].
* **VGMTrans's FFT profile is a misleading skeleton, not the format.** Its *operand widths* are
  right for every opcode this corpus uses, which is why its MIDI is a valid note oracle — but its
  *labels* are wrong across 0xA0–0xF0: `0xD7/D8` are the pitch-LFO pair (not "detune"), `0xD1` is
  BENDADD, `0xBA` is a gated per-voice reverb send, and dozens of opcodes it calls unknown or
  absent are real commands (BENDADD, PITCHLFO, VOLRAMP, BANKPROG, …). 56 of the 128 occur in
  this corpus and 72 never do. The full table is §6.2 [M]/[C].
* **The effects are measured, not guessed.** A synthetic test track inside a real PSF (round-trip
  proof: all 1,063 register writes reproduce byte-for-byte) gives the laws: three clocks (musical
  tick C=45212.5/tempo; slides count musical ticks, corrected in docs/243; 240 Hz for LFOs),
  volume/velocity as a linear product (`VOLL=floor(0.69759·v·vel)` at centre), **linear pan with a
  −3 dB centre**, the exact pitch law, exact ADSR register deltas, EON-mask reverb, and
  **BPM = 1.21923·operand** (VGMTrans's 1.1743 is ~3.7% low) [M].
* **What translates where.** Free/direct: volume+expression, pan, pan slides, reverb send, slur
  (FF7/FF9), tempo (after rescale), time signature, loops, program change, noise. Lossy but carried:
  the three LFO families (rate/depth/form units + a depth envelope AKAO lacks), pitch bend
  (1/32-semitone quantisation), key-slide, ADSR re-encode, tempo slide, drum bake, bank flattening.
  Cannot carry: the container's reverb preset, the game-side ops, explicit key-on/off and voice
  assignment, song master volume — all either unused by the corpus or musically empty. §11 is the
  per-effect matrix.
* **Default output target for XG: FF9 (VERSION_3_2)** — 32 dynamic tracks keep all 46 songs whole
  (FF7's 24 clips the two 25-track songs), `0xCD` slur-off is real, the `FE` space carries
  tempo/reverb/drums/bank slots, and its writer is the most complete in the tree. The documented
  FF9 **export-base capability rule** (docs/109 §8–§9) applies: an FF9 document's pruned image may
  not execute a command or LFO form the converted song needs, so the exporter translates/drops/refuses
  by name. §11/§14.
* **The effect-lane answer is small and precise:** **no new `EffectKind` tab is needed.** Five new
  typed nodes on two existing tabs carry the only model controls with no surface today: four Pitch
  nodes (transpose set/add, tuning set/add — which also closes docs/114's rank-2 fine-tuning MISS)
  and one Pan node (pan-LFO depth slide, for the LFO depth envelope). Everything else maps to
  existing kinds/nodes; the game-side/no-consumer controls are reported with named diagnostics. §12.

---

## 1. What this round is, and what it is not

**In scope:** the container and both data banks, the driver's command vocabulary and laws, the sample
bank/instrument/percussion model, the input-driver design, the FF7/FF8/FF9 translation answer, and the
effect-lane/typed-node plan. **Out of scope:** product code, tests, fixtures, and the Chrono Cross note
in §16.

**Fixture set:** `XGPSX/` — 46 PSF1 files, 173,480–341,755 bytes compressed, 2,018,304–2,031,040 bytes
decompressed each [M]. The set is self-contained: each file embeds the driver, the song's sequence, and
its sample bank(s). PSF `[TAG]` metadata names the game (`game=Xenogears` in all 46), the title, the
artist, and the rip author; detection must not depend on it (a renamed file is still Xenogears) [M].

**Measurement instruments:**

| instrument | what it measures | where |
|---|---|---|
| `build-ui\tools\psfinfo.exe --mips <psf> [n] [at]` | disassembles the embedded PS-X EXE, mapping text to VMA `0x80010000` | this tree |
| `C:\AI_Work\PSF-SPU-Player\source\build\mingw32-release\psf_spu_trace.exe <psf> <out.jsonl> [s]` | the driver's actual SPU register writes and voice snapshots, headless, from the player's own emulator core | external checkout |
| PSF-SPU-Player MCP (`tools/psf_mcp_client.py` → `C:\AI_Work\PSF-SPU-Player\tools\mcp_server.py`) | the same core through its MCP tools (`register_writes`, `pitch_trajectory`, `snapshot_at`, …) | external checkout |
| `scratch\vgmtrans-build\src\ui\cli\Release\vgmtrans-cli.exe <psf> -o <dir>` | VGMTrans v1.3's FFT scanner: note-level MIDI/SF2/DLS | this tree (scratch) |
| `scratch/smdwds/smd_parse.py` | our own decoder/census (this round's probe) | this round |
| `scratch/smdwds/midi_parse.py`, `compare_vgmtrans.py`, `compare_all_vgmtrans.py` | the note-level oracle comparison | this round |
| 8Cetra's own MCP seam (`tools/akseq_mcp_client.py` → `build-ui/ui/akseq-qt.exe --mcp-port`) | what the product actually does with an XG file: `akseq_decode` answers **"decode failed: no AKAO sequence header found in the image"**, i.e. the app decodes none of it [M] | this tree |

Both external executables were checked with `Get-Item <exe> -Stream Zone.Identifier` before every launch
and carried no MOTW stream; no windowed program, emulator, or `.cmd` was used [M]. The app-side MCP
call was a headless spawn of the existing build (the client opens the seam, queries, and closes the
process); it is the round's product-side control: the application cannot load an XG file, which is
exactly the gap this document's input driver closes.

---

## 2. The container: PSF1 → PS-X EXE → RAM image

**PSF1 layout, verified on all 46 files [M]:**

| offset | field | measured |
|---|---|---|
| 0x00 | `PSF` + version byte | `50 53 46 01` in all 46 |
| 0x04 | reserved u32 | 0 |
| 0x08 | compressed size (u32) | 0x50868… varies; `0x10 + csize` is the start of the trailing `[TAG]` section |
| 0x0C | **CRC32 of the compressed program bytes** | verified: `crc32(raw[0x10:0x10+programSize])` equals this field in **46/46** files. The player *enforces* it — a PSF whose image was recompressed without recomputing 0x0C fails to open (`psf_start failed / open failed (-2)`), which is the trap any patched-PSF experiment hits [M] |
| 0x10 | zlib stream | decompresses to the PS-X EXE payload; `decompressobj.eof` true, no unconsumed tail |
| 0x10+programSize | `[TAG]` UTF-8 section | `title`, `artist`, `game`, `copyright=Squaresoft`, `year`, `genre`, `length`, `fade`, `volume`, `psfby`, `comment` |

The 0x0C CRC is the one container fact this round had to *correct* twice: it is not the
uncompressed size (as a naive PSF1 reader assumes) and it is not optional. The effect workstream's
patched-PSF method depends on recomputing it; any future PSF writer (including an XG import that
edited its own image) must maintain it [M].

**PS-X EXE payload, verified on all 46 [M]:** magic `PS-X EXE`; initial PC `0x80019524`; text address
`0x80010000`; text size `0x1EC400 … 0x1EF5C0` (14 distinct values, all 0x800-byte aligned); the payload
is exactly `0x800 + textSize` bytes, and the RAM image is `payload[0x800:]` mapped at `0x80010000`. The
stack pointer is set to `0x80200000` by the init stub at `0x80019548`, i.e. the driver runs from the
2 MB PS1 RAM image the PSF supplies, and the data that matters is *inside the text segment*: the SMD
bank at text offset `0xF0000` and the WDS banks at `0xA0000`/`0x170000` are all inside the mapped text.

**Robust detection predicate (proposed, §10):** PSF magic + `PSF` version 1 + a zlib stream at 0x10 that
decompresses to a payload beginning `PS-X EXE` + a `smds` signature at payload offset `0xF0800` whose
little-endian header validates (track count 1..32, every track pointer inside the declared length) +
at least one `wds ` header whose sizes validate (VGMTrans's own scanner checks are a start:
`szSampColl ≤ 0x100000` and sixteen zero bytes at `+szHeader1`). That accepts all 46 fixtures and no
other PSF in the repository's corpus (the FF7/FF8/FF9 PSFs do not carry `smds`). [M]/[D]

---

## 3. The sequence bank: `smds`

**Location:** text offset `0xF0000` in all 46 files (payload offset `0xF0800`), VMA `0x80100000` [M].
The 46-file scan is unambiguous: exactly **one** `smds` occurrence per file, except **903 Sewer**, which
also contains the ASCII bytes `smds` at text offset 0 (inside the executable's own init data — a false
positive a scanner must reject by the header validity test) [M].

**Header (little-endian — verified; VGMTrans's `readShort` is little-endian in this build) [M]:**

| offset | type | meaning | measured |
|---|---|---|---|
| +0x00 | char[4] | `smds` | — |
| +0x04 | u16 | unknown (varies per song) | e.g. 0x58BA |
| +0x08 | u16 | declared bank length in bytes | e.g. 0x0AB4 (103) … |
| +0x0A | u16 | 0 — VGMTrans's scanner accepts when either +0x0A or +0x10 is 0 | 0 in all 46 |
| +0x0C | u16 | 0x0100 or 0x0101 (2 files' worth of variants) | constant per file |
| +0x10 | u16 | 0 | 0 in all 46 |
| +0x12 | u16 | 0x0102 | constant |
| +0x14 | u8 | **track count** | 7..25, median 21 |
| +0x15 | u8 | **percussion table record count** | 0 in 23 songs, 2..13 in 23 |
| +0x16 | u16 | **associated (default) WDS bank id** | matches a real bank in the file in 46/46 |
| +0x18 | u16 | unknown, varies 0x12..0x4C | 28 distinct values |
| +0x1A | u16 | unknown, varies 0x1404..0x3C04 | 21 distinct values |
| +0x1E | u16 | title string pointer (bank-relative) | = end of track-pointer table + 2 |
| +0x20 | u16 | percussion-table pointer (bank-relative) | = title pointer + title length (the table starts right after the ASCIIZ title) |
| +0x22 | u16[trackCount] | track start offsets, bank-relative | first ≈ 0x22 + 2·n + title length; 2 pad bytes then the title |
| title | ASCIIZ | internal short name | "balto", "battle1", "sleeps", "maria2", "yama"… |
| percussion | 5-byte records × count | drum table (VGMTrans never parses it; its commented-out `count*5` was right) | e.g. 104: `34 16 3C 78 78` |

The title is the SMD's internal name and is sometimes a song code, not the track title ("balto",
"battle1"); the PSF `[TAG]` `title` is the display name. A driver should use the tag for display and the
SMD title only as a fallback/identity hint [M].

**Track streams are a linear bytecode**, not a tick-indexed table: each track pointer starts a stream of
commands with no header, and each track ends at `0x90` (end-of-track, or an infinite loop if a `0x91`
loop point was set earlier). Tracks are contiguous, so a track's data ends where the next track's pointer
begins; the last track ends at the SMD's declared length [M].

**The note encoding, decoded from the driver and verified against VGMTrans [C]/[M]:**

```
status byte s < 0x80:  velocity = s
next byte d:           key      = octave * 12 + d / 19
                       duration = delta_time_table[d % 19]
                       if duration == 0: read one explicit delta byte
delta_time_table = {0,192,144,96,72,64,48,36,32,24,18,16,12,9,8,6,4,3,2}
```

The driver implements the division and modulo as two flattened tables in its static data: a 256-entry
`d/19` table at VMA `0x80050A94` and a 12×19-repeated duration table at `0x800509B0` [C]. The note's
duration is also the delta to the next event (the "addTime" convention), so note spans and inter-event
timing are the same number; a tie (`0x81`) extends the current note by its operand [C]/[M].

**Loop and control-flow commands** are as VGMTrans's skeleton describes them, and this round's driver
read confirms the semantics at the instruction level: `0x90` end/infinite-loop (jump to the saved point
or stop and key-off), `0x91` set infinite loop point, `0x98 n` repeat begin (**the body plays exactly n
times**), `0x99` repeat end, `0x9A` break on the last pass [C]/[M]. The rest of VGMTrans's opcode table
is wrong for this engine (§6.2); these five it got right, which is why its MIDI note stream is a usable
oracle (§9).

---

## 4. The driver: one binary, one command table, one event fetch

**Identity across the corpus [M]:** the 128-entry dispatch table at `0x80050624`, the handler/helper
region `0x8003C000–0x8003F500`, and the static tables `0x80050000–0x80051000` are **byte-identical in
all 46 files** (SHA-1 of each region is one value across the set). The whole *image* differs: 23 distinct
hash groups over the first `0xF0000` bytes, because the PSFs are partial per-song RAM snapshots of
driver-module variants rather than one EXE. The variants are visible as module presence, not as opcode
behaviour: e.g. `0x8003A14C` (the `0x9D` stop-bank callee) is real code in 16 files and zero-filled in
the other 30, and the two fixed LFO waveform functions `0x8004F240`/`0x8004F2A0` are zero in all 46.
The sequencer core is one program: **one opcode table, one law set, no per-file behaviour variants** [M].

**The event fetch** (disassembled from 103, addresses VMA) [C]:

```
0x8003C750  s1 = T+0x14                        ; per-track event cursor
0x8003C75C  a2 = lbu [s1]                      ; status byte
0x8003C764  slti a2, 0x80                      ; note path if < 0x80
0x8003C768  beq  -> 0x8003C8A0                 ; else dispatch
...
0x8003C8A0  a0 = s1 (cursor after status)
0x8003C8A8  v0 = (a2 - 0x80) * 4
0x8003C8B4  at = 0x80050000
0x8003C8BC  v0 = lw [at + 0x624 + v0]          ; table[status-0x80]
0x8003C8C4  jalr v0
0x8003C8C8  addu a2, s2, $zero                 ; delay slot: a2 = TRACK struct
```

so a handler's arguments are **a0 = cursor after the status byte, a1 = sequence struct, a2 = track
struct (stride 0x158)** — the status byte is a2 only for the index computation, and the `jalr` delay slot
overwrites it with the track pointer. The handler consumes its own operands and returns the advanced
cursor in `$v0`. That is why the operand widths in §6 are a property of each handler, and why a wrong
width desynchronises the track (our first parse attempt got track 2 of 103 at `0xE801` because the header
is little-endian).

**The track struct** is 0x158 (344) bytes (`addiu $s0,$s0,344` at `0x8003C908`). The per-tick updater
and the per-frame mixer operate on **C = T+2**, so their offsets are two less than the handlers'. The
fields the driver design and the effect work need [C, full map in `scratch/smdwds/opcodes/opcode_table.md`]:
`T+0x00` status flags (bit4 percussion, bit5 voice-skip, 0x100 tie, 0x400 rest, 0x800 slur, 0x8000
instrument loaded); `T+0x02` recompute flags (0x100 volume, 0x200 pitch); `T+0x04` slide flags (1 pitch,
2 freeze, 8 volume, 0x10 pan, 0x20 velocity, 0x100 ramp); `T+0x14` cursor; `T+0x18` loop cursor;
`T+0x20` loop count; `T+0x23` saved octave; `T+0x25` bank; `T+0x26` program; `T+0x27` voice;
`T+0x2C` bank pointer; `T+0x5C` ticks left; `T+0x63`/`T+0x65` current key; `T+0x66` octave base;
`T+0x68` pitch 16.16 (1/256 semitone units); `T+0x6C` instrument tune; `T+0x6E` bend; `T+0x74` pan;
`T+0x76` velocity<<8; `T+0x78` channel volume 16.16; `T+0x84`/`+0x88`/`+0x90` slide steps;
`T+0x94`/`+0x96`/`+0x98` slide counts; `T+0x9C` 12-byte loop records; `T+0xCE` LFO activation mask;
`T+0xD0`/`+0xD2`/`+0xD4` LFO accumulators (pitch/volume/pan); `T+0xD8 + 0x20·i` the four LFO layers;
`T+0x30` the per-voice state flushed to the SPU by `0x8003E900`.

**Register I/O:** the driver never writes SPU registers directly from a handler. Voice state lives in
the per-track `V` block (`V = T+0x30`), and two functions own the hardware: `0x8003E900` flushes the
dirty voices (volume L/R, pitch, start/loop address, ADSR1/ADSR2, key-on/noise/reverb masks), and
`0x8003EB5C` performs key-off (forcing ADSR2 release rate 6). The mixer `0x8003EBF0` computes the
volume/pan/pitch values per frame. §7's measured laws are the confirmation that these are what the SPU
actually receives [C]/[M].

---

## 5. The WDS sample banks

**Topology measured over all 46 files [M]:**

| site (text offset) | VMA | present | bank id | meaning |
|---|---|---|---|---|
| `0x40940` | `0x80050940` | 46/46 | 251 | **driver-internal template**, not a song bank: 1 dummy instrument (`ptBody=0`), `szHeader1=0x40`, sample collection 0x30 zeros; sits 0x70 bytes before the static tables. VGMTrans's scanner loads it as a bank; a correct driver must ignore it (bank 251, one null instrument) |
| `0xA0000` | `0x800B0000` | 27/46 | **38** | **shared common bank**: byte-identical in all 27 files that carry it (SHA-256 `c3b2ceee…`, 155,120 bytes), 13 instruments |
| `0x170000` | `0x80180000` | 46/46 | per song (3,4,32–69) | **the song's own bank**; its id always equals the SMD header's `+0x16` associated id in 46/46 |

73 real banks in total (27 files have two, 19 have one). This corrects the starting brief's "2–3 banks
per file": one of the three signature hits is the driver's template (§5.1), and the two real sites are
one shared bank plus one per-song bank. **Bank 38 appears in 31 files in total**: 27 embed it as the
shared bank at `0xA0000`, and 4 more (107, 110, 119, 212) use bank 38 as their *own* song bank, so those
files have exactly one bank. It is byte-identical in all 31.

**Header (little-endian), verified against the files and VGMTrans's `WdsHdr` [M]:**

| offset | field | measured |
|---|---|---|
| +0x00 | `wds ` (also `dwds` in the format; none in this corpus) | — |
| +0x08 | instrset size (header+instruments+samples) | e.g. 0x1ECF0 (per-song bank) |
| +0x10 | `szHeader1` = size of header + instrument records | **= 0x30 + (lastInstr+1)·0x10** in every bank |
| +0x14 | sample-collection size (ADPCM bytes) | 0x30 (template) … 0x2E880 (per-song) |
| +0x18 | `szHeader2` | = `szHeader1` in every bank |
| +0x1C | index of the **last** instrument (count−1) | 5..24 across banks |
| +0x20 | **bank id** | 3,4,32–69; 251 (template) |
| +0x24 | unused | 0 |
| **+0x28** | **SPU RAM byte address the sample collection is uploaded to** | 0x12000 in all 31 bank-38 copies; 0x12000/0x38000 for song banks; the driver's record loader uses `bank[0x28] + ptBody*8` |
| +0x2C | next-bank link | 0 in the file; patched at load time to the next bank in the list [C `0x800383ec`] |

**Instrument record (0x10 bytes, from +0x30), verified per bank [M]:**

| offset | field | notes |
|---|---|---|
| +0x00 | `ptBody` u32 | sample offset in 8-byte units **relative to the sample-collection start** (`bank + szHeader1`); `sampOffset*8` in VGMTrans's terms |
| +0x04 | `ptLoop` u16 | loop offset in 8-byte units **from the sample start**; `LSA = SSA + ptLoop` (measured 27/27 traced voices), and the pointed block carries the loop-start flag on all 605 looped samples |
| +0x06 | fine tune u8 | 0..255 = 0..100 cents (VGMTrans maps `iFineTune*100/256`) |
| +0x07 | semi-tone tune i8 | unity key = `0x3C − value` |
| +0x08..+0x0B | ADSR rate word u32 | `Ar=bits0-6`, `Dr=bits8-11`, `Sl=bits12-15`, `Sr=bits16-22`, `Rr=bits24-28`; loaded by `0x8003e5bc` |
| +0x0C..+0x0D | ADSR mode word u16 | `Am=bits0-2`, `Sm=bits4-6`, `Rm=bits8-10`; packed by `0x8003e900` |
| +0x0E..+0x0F | constants | `0x7F`, `0x00` in all 976 non-empty records |

Bank 50 record 0 is the worked example: `ptBody=0` (SSA 0x7000), `ptLoop=0x03BE` (loop at 7664 B), fine
`0x01`, semi `0xF8` (−8 → unity key 68), rate `0x0A7FFF00`, mode **`0x0731`** → **ADSR1 `0x00FF`,
ADSR2 `0x5FEA`** (trace-confirmed; the starting brief's `0x0331` was a misread). VGMTrans's
`composePSXADSR` is correct and its WDS field order is confirmed; every bank's records are decoded in
§6.3 [M]/[C].

**PSX ADPCM sample bodies** are the standard 16-byte blocks (1 header byte, 28 samples, flags END/
REPEAT/LOOP-START in byte 1, matching `core/src/chip/spu_adpcm.h`'s convention). Each sample begins
with a 16-byte all-zero marker block, then audio; looped samples flag the loop-start block 0x06 and the
last block 0x03, one-shots carry a harmless 0x04 on the first audio block. The driver loops by
`ptLoop`, not by the block flags [M; §6.3].

**Bank selection (`0xFE`) and program change (`0xAC`) [M]/[C]:**

* `0xAC` takes one operand, the program number; the current bank is the last `0xFE` selection or the
  SMD's associated bank. In this corpus `0xAC` is the second-most-common control (5,819 events), and
  `0xFE` occurs 293 times in 14 songs.
* **Every `0xFE` operand observed in the corpus is a bank id present in that song** (the song's own id or
  the shared bank's 38), except **one `0xFE 00` in 216 Awakening**: the handler looks the id up in the
  loaded-bank list and, when the lookup fails, falls back to the **list head**. The driver registers
  the shared bank at 0x800B0000 before the song bank, so the list head is **shared bank 38**, not the
  song's default bank (docs/243 corrects the earlier "default bank" wording). When the PSF container
  omits the shared bank bytes (216 is one of the 15), the shared instruments are recovered by
  fingerprinting their duplicate sample bodies in the embedded bank.
* This is a real model requirement absent from our current `Sequence`: the *instrument bank* can change
  mid-song, and the same program number means a different instrument before and after.

**Percussion:** the SMD header's `+0x15` count and `+0x20` pointer describe a table of drum records that
the note-on path consults when percussion mode is on (`0xAE`/`0xAF`). 23 of 46 songs have a non-empty
table (2..13 records). The table's record structure and the note→drum mapping are decoded in §6.3; the
format is bank-level (it lives outside the WDS banks), which is why VGMTrans never found it.

---

## 6. Opcode semantics 0x80..0xFF

*(§6.1 dispatch table, §6.2 per-opcode semantics, §6.3 WDS/percussion details — filled from the
opcode/WDS workstreams; see §15 for their artefacts.)*

### 6.1 The dispatch table (measured, all 46 files identical)

128 little-endian handler addresses at VMA `0x80050624`. `0x8003CD00` is the shared default/no-op
handler. The full table, with the operand widths and semantics resolved from each handler, is
`scratch/smdwds/opcodes/opcode_table.md` and is reproduced in §6.2; this is the measured mapping:

```
80 CD08  81 CD30  82 CD00  83 CD00  84 CD00  85 CD00  86 CD00  87 CD00
88 CD00  89 CD00  8A CD4C  8B CD00  8C CD00  8D CD54  8E CD7C  8F CD84
90 CD8C  91 CE04  92 CD00  93 CD00  94 CE18  95 CE38  96 CE50  97 CE68
98 CEF0  99 CF38  9A CFA4  9B CD00  9C CFF0  9D D034  9E D070  9F CD00
A0 D0E8  A1 D110  A2 D13C  A3 CD00  A4 CEC0  A5 CED4  A6 D17C  A7 D1BC
A8 CD00  A9 D208  AA D21C  AB CD00  AC D298  AD D2D0  AE D300  AF D328
B0 D340  B1 D358  B2 D370  B3 D3A4  B4 D3D8  B5 D438  B6 D4A4  B7 D4C4
B8 D4E4  B9 CD00  BA D53C  BB D59C  BC D5BC  BD D5C4  BE D5CC  BF CD00
C0 D5D4  C1 D60C  C2 D640  C3 D65C  C4 D678  C5 D694  C6 D6B4  C7 D6D0
C8 D6F8  C9 D714  CA D730  CB CD00  CC CD00  CD CD00  CE CD00  CF CD00
D0 D74C  D1 D770  D2 D79C  D3 D7C8  D4 D7FC  D5 D854  D6 D884  D7 DAB0
D8 D8B8  D9 D9A4  DA DAEC  DB DB0C  DC D86C  DD CD00  DE CD00  DF CD00
E0 DB2C  E1 DB58  E2 DB98  E3 DE18  E4 DC50  E5 DD24  E6 DE54  E7 DE74
E8 DE94  E9 DEB4  EA DEE4  EB DF3C  EC DF78  ED E04C  EE E140  EF E160
F0 E180  F1 E1F8  F2 E308  F3 CD00  F4 CD00  F5 E358  F6 E360  F7 E40C
F8 DBE4  F9 CE9C  FA CD00  FB CD00  FC E44C  FD E4BC  FE E4F0  FF E54C
```

(addresses are `0x8003XXXX`; the last 4 hex digits are shown)

### 6.2 Per-opcode table (all 128)

`handler` is the disassembly address of the handler body (the evidence for the row); `used` is
the static corpus occurrence count over the 46 files (blank = never occurs). Handler, operand
width, meaning and law are **[C]** code-read at the cited address; `used`/`files` are **[M]**.
The full per-opcode state-write list, disassembly excerpts and the support-function map are in
`scratch/smdwds/opcodes/opcode_table.md`/`.json` (85 KB + 92 KB of evidence; untracked).

| op | mnemonic | operands | handler | used | files | meaning |
|---|---|---|---|---|---|---|

| `0x80` | REST | 1 | `0x8003CD08` | 26724 | 46 | rest + note-off; operand = duration in ticks |
| `0x81` | TIE | 1 | `0x8003CD30` | 7275 | 46 | hold/sustain; operand = duration in ticks |
| `0x82` | NOP | 0 | `0x8003CD00` | — | — | no operation (default handler) |
| `0x83` | NOP | 0 | `0x8003CD00` | — | — | no operation (default handler) |
| `0x84` | NOP | 0 | `0x8003CD00` | — | — | no operation (default handler) |
| `0x85` | NOP | 0 | `0x8003CD00` | — | — | no operation (default handler) |
| `0x86` | NOP | 0 | `0x8003CD00` | — | — | no operation (default handler) |
| `0x87` | NOP | 0 | `0x8003CD00` | — | — | no operation (default handler) |
| `0x88` | NOP | 0 | `0x8003CD00` | — | — | no operation (default handler) |
| `0x89` | NOP | 0 | `0x8003CD00` | — | — | no operation (default handler) |
| `0x8A` | NOP | 0 | `0x8003CD4C` | — | — | no operation (explicit empty handler) |
| `0x8B` | NOP | 0 | `0x8003CD00` | — | — | no operation (default handler) |
| `0x8C` | NOP | 0 | `0x8003CD00` | — | — | no operation (default handler) |
| `0x8D` | RPT_IF | 1 | `0x8003CD54` | — | — | conditional repeat point: if op == S+0x1B set the loop point |
| `0x8E` | NOP3 | 3 | `0x8003CD7C` | — | — | consumes 3 operand bytes and does nothing |
| `0x8F` | NOP | 0 | `0x8003CD84` | — | — | no operation (explicit empty handler) |
| `0x90` | ENDLOOP | 0 | `0x8003CD8C` | 887 | 46 | end of track; if a loop point is set jump to it, else stop the track |
| `0x91` | RPT | 0 | `0x8003CE04` | 774 | 42 | repeat point: save cursor as loop destination |
| `0x92` | NOP | 0 | `0x8003CD00` | — | — | no operation (default handler) |
| `0x93` | NOP | 0 | `0x8003CD00` | — | — | no operation (default handler) |
| `0x94` | OCT | 1 | `0x8003CE18` | 1088 | 46 | set octave: base key = op*12 |
| `0x95` | OCTUP | 0 | `0x8003CE38` | 3352 | 41 | octave up: base key += 12 |
| `0x96` | OCTDN | 0 | `0x8003CE50` | 3256 | 40 | octave down: base key -= 12 |
| `0x97` | TIMESIG | 2 | `0x8003CE68` | 72 | 46 | time signature / clock division |
| `0x98` | REPBEGIN | 1 | `0x8003CEF0` | 4755 | 43 | loop begin: push a 12-byte loop record and set repeat count |
| `0x99` | REPEND | 0 | `0x8003CF38` | 4755 | 43 | loop end: decrement/repeat or pop |
| `0x9A` | REPBREAK | 0 | `0x8003CFA4` | 11 | 5 | loop break on last iteration |
| `0x9B` | NOP | 0 | `0x8003CD00` | — | — | no operation (default handler) |
| `0x9C` | LOADBANK | 3 | `0x8003CFF0` | — | — | call into the bank/sequence attach path with a 16-bit id + byte |
| `0x9D` | STOPBANK | 2 | `0x8003D034` | — | — | call the 'stop sequence bank / release its voices' routine with a 16-bit id |
| `0x9E` | XBANKJUMP | 3 | `0x8003D070` | — | — | conditional jump of the event cursor into a loaded bank node |
| `0x9F` | NOP | 0 | `0x8003CD00` | — | — | no operation (default handler) |
| `0xA0` | TEMPO | 1 | `0x8003D0E8` | 485 | 46 | set tempo |
| `0xA1` | TEMPOADD | 1 | `0x8003D110` | — | — | relative tempo |
| `0xA2` | TEMPOSLIDE | 2 | `0x8003D13C` | 15 | 3 | tempo slide over op0 frames to integer BPM op1 |
| `0xA3` | NOP | 0 | `0x8003CD00` | — | — | no operation (default handler) |
| `0xA4` | TRANSPOSE | 1 | `0x8003CEC0` | — | — | set global transpose |
| `0xA5` | TRANSPOSEADD | 1 | `0x8003CED4` | — | — | relative global transpose |
| `0xA6` | MASTERVOL | 1 | `0x8003D17C` | — | — | set sequence master volume |
| `0xA7` | MASTERVOLSLIDE | 2 | `0x8003D1BC` | — | — | slide sequence master volume over op0*32 frames to op1 |
| `0xA8` | NOP | 0 | `0x8003CD00` | — | — | no operation (default handler) |
| `0xA9` | SET62 | 1 | `0x8003D208` | 10 | 3 | store operand into the un-identified track byte T+0x62 |
| `0xAA` | VOICE | 1 | `0x8003D21C` | — | — | assign SPU voice number |
| `0xAB` | NOP | 0 | `0x8003CD00` | — | — | no operation (default handler) |
| `0xAC` | PROG | 1 | `0x8003D298` | 4204 | 44 | program change: load the WDS instrument record of op from the selected bank |
| `0xAD` | DETUNE | 1 | `0x8003D2D0` | 64 | 2 | set/clear a per-track byte T+0x60 |
| `0xAE` | PERCON | 0 | `0x8003D300` | 165 | 23 | percussion mode on (requires a loaded instrument bank) |
| `0xAF` | PERCOFF | 0 | `0x8003D328` | 47 | 14 | percussion mode off |
| `0xB0` | SLURON | 0 | `0x8003D340` | 37 | 6 | slur/legato on |
| `0xB1` | SLUROFF | 0 | `0x8003D358` | 33 | 5 | slur/legato off |
| `0xB2` | KEYON | 0 | `0x8003D370` | 4 | 1 | manual key-on request (gated on T+0x27 bit 0) |
| `0xB3` | KEYOFF | 0 | `0x8003D3A4` | — | — | manual key-off request (gated on T+0x27 bit 0) |
| `0xB4` | NOISEFREQ | 1 | `0x8003D3D8` | — | — | set SPU noise-generator frequency and enable noise on this voice |
| `0xB5` | NOISEFREQADD | 1 | `0x8003D438` | — | — | relative noise frequency |
| `0xB6` | NOISEON | 0 | `0x8003D4A4` | — | — | enable noise on this voice |
| `0xB7` | NOISEOFF | 0 | `0x8003D4C4` | — | — | disable noise on this voice |
| `0xB8` | SEVOLPAN | 3 | `0x8003D4E4` | 3 | 2 | write three sequence bytes and call the game-side sequence/SE manager |
| `0xB9` | NOP | 0 | `0x8003CD00` | — | — | no operation (default handler) |
| `0xBA` | REVERBON | 0 | `0x8003D53C` | 876 | 46 | reverb on for this voice |
| `0xBB` | REVERBOFF | 0 | `0x8003D59C` | 4 | 2 | reverb off for this voice |
| `0xBC` | NOP3 | 3 | `0x8003D5BC` | — | — | consumes 3 operand bytes and does nothing |
| `0xBD` | NOP | 0 | `0x8003D5C4` | — | — | no operation (explicit empty handler) |
| `0xBE` | NOP | 0 | `0x8003D5CC` | — | — | no operation (explicit empty handler) |
| `0xBF` | NOP | 0 | `0x8003CD00` | — | — | no operation (default handler) |
| `0xC0` | ADSRRESET | 0 | `0x8003D5D4` | 137 | 15 | reload the current program's ADSR fields from the instrument bank |
| `0xC1` | ADSRSET | 3 | `0x8003D60C` | — | — | set the three ADSR low nibbles at once |
| `0xC2` | ADSR_AR | 1 | `0x8003D640` | 38 | 6 | attack rate byte |
| `0xC3` | ADSR_DR | 1 | `0x8003D65C` | — | — | decay rate byte |
| `0xC4` | ADSR_SR | 1 | `0x8003D678` | 198 | 21 | sustain rate byte |
| `0xC5` | ADSR_RR | 1 | `0x8003D694` | 154 | 13 | release rate byte |
| `0xC6` | ADSR_RR4 | 1 | `0x8003D6B4` | — | — | release-rate low nibble |
| `0xC7` | ADSR_DRRR | 2 | `0x8003D6D0` | — | — | decay + release nibbles |
| `0xC8` | ADSR_SL | 1 | `0x8003D6F8` | — | — | sustain level |
| `0xC9` | ADSR_AM | 1 | `0x8003D714` | 142 | 15 | amplitude/attack mode nibble |
| `0xCA` | ADSR_U | 1 | `0x8003D730` | 144 | 9 | unidentified ADSR byte (WDS record +0xD) |
| `0xCB` | NOP | 0 | `0x8003CD00` | — | — | no operation (default handler) |
| `0xCC` | NOP | 0 | `0x8003CD00` | — | — | no operation (default handler) |
| `0xCD` | NOP | 0 | `0x8003CD00` | — | — | no operation (default handler) |
| `0xCE` | NOP | 0 | `0x8003CD00` | — | — | no operation (default handler) |
| `0xCF` | NOP | 0 | `0x8003CD00` | — | — | no operation (default handler) |
| `0xD0` | BEND | 1 | `0x8003D74C` | 48 | 6 | pitch bend set |
| `0xD1` | BENDADD | 1 | `0x8003D770` | 44 | 4 | pitch bend relative |
| `0xD2` | BENDFINE | 1 | `0x8003D79C` | 21 | 3 | pitch bend fine relative |
| `0xD3` | BEND16 | 2 | `0x8003D7C8` | — | — | pitch bend 2-byte relative |
| `0xD4` | PORTAMENTO | 2 | `0x8003D7FC` | 221 | 12 | pitch slide: op0 ticks to shift by op1 semitones |
| `0xD5` | HOLDSLIDE | 0 | `0x8003D854` | — | — | toggle 'slide countdown frozen' flag |
| `0xD6` | SLIDETOKEY | 1 | `0x8003D884` | 5 | 3 | set up a pitch slide to a target key over op ticks |
| `0xD7` | PITCHLFODEPTH | 1 | `0x8003DAB0` | 66 | 20 | pitch-LFO (slot 0) depth |
| `0xD8` | PITCHLFO | 3 | `0x8003D8B8` | 70 | 21 | pitch-LFO (slot 0) with internal waveform function 0x8004F2A0 |
| `0xD9` | PITCHLFOWAVE | 3 | `0x8003D9A4` | 33 | 5 | pitch-LFO (slot 0) with a selectable waveform from table 0x800508A4 |
| `0xDA` | PITCHLFOON | 0 | `0x8003DAEC` | — | — | activate pitch-LFO slot 0 |
| `0xDB` | PITCHLFOOFF | 0 | `0x8003DB0C` | 55 | 12 | deactivate pitch-LFO slot 0 |
| `0xDC` | CANCELPORTAMENTO | 0 | `0x8003D86C` | — | — | cancel the running pitch slide |
| `0xDD` | NOP | 0 | `0x8003CD00` | — | — | no operation (default handler) |
| `0xDE` | NOP | 0 | `0x8003CD00` | — | — | no operation (default handler) |
| `0xDF` | NOP | 0 | `0x8003CD00` | — | — | no operation (default handler) |
| `0xE0` | VOL | 1 | `0x8003DB2C` | 2141 | 46 | set channel volume |
| `0xE1` | VOLADD | 1 | `0x8003DB58` | 1 | 1 | relative channel volume |
| `0xE2` | VOLSLIDE | 2 | `0x8003DB98` | 1083 | 22 | volume slide over op0 ticks to op1 |
| `0xE3` | VOLLFODEPTH | 1 | `0x8003DE18` | 2 | 1 | volume-LFO (slot 1) depth |
| `0xE4` | VOLLFO | 3 | `0x8003DC50` | 2 | 1 | volume-LFO (slot 1) with fixed waveform function 0x8004F240 |
| `0xE5` | VOLLFOWAVE | 3 | `0x8003DD24` | 15 | 4 | volume-LFO (slot 1) selectable waveform |
| `0xE6` | VOLLFOON | 0 | `0x8003DE54` | — | — | activate volume-LFO slot 1 |
| `0xE7` | VOLLFOOFF | 0 | `0x8003DE74` | 8 | 1 | deactivate volume-LFO slot 1 |
| `0xE8` | PAN | 1 | `0x8003DE94` | 1928 | 43 | set pan position |
| `0xE9` | PANADD | 1 | `0x8003DEB4` | — | — | relative pan position |
| `0xEA` | PANSLIDE | 2 | `0x8003DEE4` | 22 | 4 | pan slide over op0 ticks to pan op1 |
| `0xEB` | PANLFODEPTH | 1 | `0x8003DF3C` | 12 | 3 | pan-LFO (slot 2) depth |
| `0xEC` | PANLFO | 3 | `0x8003DF78` | 19 | 5 | pan-LFO (slot 2) with waveform function 0x8004F2A0 |
| `0xED` | PANLFOWAVE | 3 | `0x8003E04C` | 44 | 8 | pan-LFO (slot 2) selectable waveform |
| `0xEE` | PANLFOON | 0 | `0x8003E140` | — | — | activate pan-LFO slot 2 |
| `0xEF` | PANLFOOFF | 0 | `0x8003E160` | 39 | 7 | deactivate pan-LFO slot 2 |
| `0xF0` | LFO_SETUP | 3 | `0x8003E180` | — | — | configure one of four LFO layers |
| `0xF1` | LFO_SET | 3 | `0x8003E1F8` | — | — | set rate/amplitude of the layer selected by 0xF0 |
| `0xF2` | LFO_PERIOD | 2 | `0x8003E308` | — | — | set period/rate of the layer selected by 0xF0 |
| `0xF3` | NOP | 0 | `0x8003CD00` | — | — | no operation (default handler) |
| `0xF4` | NOP | 0 | `0x8003CD00` | — | — | no operation (default handler) |
| `0xF5` | NOP | 0 | `0x8003E358` | — | — | no operation (explicit empty handler) |
| `0xF6` | LFOON | 1 | `0x8003E360` | — | — | enable LFO layer op |
| `0xF7` | LFOOFF | 1 | `0x8003E40C` | — | — | disable LFO layer op |
| `0xF8` | VOLRAMP | 3 | `0x8003DBE4` | 218 | 22 | volume ramp: start volume, duration, target volume |
| `0xF9` | POSITION | 2 | `0x8003CE9C` | 5 | 5 | set song position counters |
| `0xFA` | NOP | 0 | `0x8003CD00` | — | — | no operation (default handler) |
| `0xFB` | NOP | 0 | `0x8003CD00` | — | — | no operation (default handler) |
| `0xFC` | BANKPROG | 2 | `0x8003E44C` | 42 | 4 | select instrument bank then program change |
| `0xFD` | RATE | 1 | `0x8003E4BC` | — | — | set a rate/tempo scalar |
| `0xFE` | BANKSEL | 1 | `0x8003E4F0` | 273 | 14 | select instrument bank |
| `0xFF` | STOPGATE | 0 | `0x8003E54C` | — | — | end of track: release the voice and stop once the envelope is silent |

Notes that the table alone hides (all [C], addresses in the round artefact):

* **`0x9E` is the only conditional-width opcode** — 3 bytes normally, but 0 when a bank-node
  lookup fails (it may also move the cursor into another loaded bank node). Never used in this
  corpus; a driver can treat it as 3 bytes and log it if it ever appears.
* **`0x8E` and `0xBC` consume 3 operand bytes and do nothing**; `0x8A`, `0x8F`, `0xBD`, `0xBE`,
  `0xF5` are explicit empty handlers. The rest of the 62 zero-operand opcodes use the default
  handler at `0x8003CD00`. That is 62 NOPs out of 128 — over half the byte space is unused by
  this build, and 72 opcodes never occur in the corpus at all.
* **The three LFO families write the same four 0x20-byte layer slots** at `T+0xD8 + 0x20*i`
  (`T+0xCE` activation mask; slot+0x1C output target: 0 pitch, 1 volume, 2 pan), and their
  per-frame mixer is `0x8003EFE4`. `0xD8/0xD9` arm the pitch layer, `0xE4/0xE5` volume,
  `0xEC/0xED` pan; each has a depth opcode (`0xD7`/`0xE3`/`0xEB`, law `0x400/(4*(op+1))`,
  0xFF = no-op), an on/off pair, and a fixed-vs-selectable waveform operand. The selectable-wave
  table is at `0x800508A4` with eight shapes: one-shot, square, triangle, ramp-with-doubling-
  period, saw/accumulate, pseudo-random, pseudo-random-bipolar, and a no-op for indices 8..15.
  The two *fixed* waveform functions (`0x8004F2A0` for `0xD8`/`0xEC`, `0x8004F240` for `0xE4`)
  are **zero-filled in every one of the 46 PSF images**, so those two commands' exact waveform
  is the round's one structural gap [U].
* **The ADSR family** (`0xC0`–`0xCA`) writes the same per-track envelope field block that the
  instrument loader `0x8003E5BC` fills from the WDS record: `0xC2` Ar, `0xC3` Dr, `0xC4` Sr,
  `0xC5` Rr, `0xC8` Sl, `0xC9` Am (attack mode), `0xCA` the release-mode byte, `0xC6`/`0xC7`
  the low nibbles, `0xC0` re-load from the bank, `0xC1` set three low nibbles at once. `0x8003E900`
  flushes them to SPU ADSR1/ADSR2; `0x8003EB5C` forces release rate 6 on key-off.
* **Pitch commands are state, not effects**: `0xD0`–`0xD3` write a persistent bend offset
  (`T+0x6E`, 256 units = 1 semitone; D0 unit = 1/8 st, D2 = 1/32 st), which the note path adds
  to every subsequent note's key. `0xD4` is a per-tick portamento ramp (`op0` ticks, `op1`
  semitones), `0xD6` slides to a target key, `0xDC` cancels. `0xA4`/`0xA5` are *global*
  transpose (sequence-level, unused by the corpus).
* **Volume is two multipliers plus velocity**: `0xE0`/`0xE1` set/offset the 16.16 channel
  volume (`T+0x78`), `0xE2` slides it, `0xF8` ramps it (`T+0x7C..0x82`), `0xE4` adds an LFO term;
  velocity is the note status byte `<<8` (`T+0x76`); the sequence master volume is `0xA6`/`0xA7`
  (`S+0x70`); the mixer law is §7's. **Pan** is the same shape (`0xE8`/`0xE9`/`0xEA`/`0xEB`+
  LFO, 0..0x7F00 with 0x4000 centre).
* **Bank/program**: `0xAC` loads program `op` from the track's current WDS bank; `0xFE` switches
  that bank by id (`T+0x25`/`T+0x2C`); `0xFC` does both (2 bytes); the default bank comes from the
  SMD header. `0x9C`/`0x9D`/`0x9E` are game-side bank load/stop/cross-jump (resident game module,
  zero-filled in many images; unused by the corpus).
* **Percussion** `0xAE`/`0xAF` toggle `T+0x00` bit 4; in percussion mode the note's **KEY**
  (`octave*12 + d/19`, the value the note handler passes the voice path in `$a2`) indexes the 4-byte drum
  entry table (`S+0x0C`), whose entry is `[program, pitch key, pan/?, volume]` (§6.3, §7.10 — the status
  byte is a plain velocity and is NOT the selector; a key with no kit entry reads a zeroed slot: bank
  program 0, pitch 0, pan 0 with the status velocity — not silent; docs/242). `0xB2`/`0xB3` manual
  key-on/off; `0xFF` waits for ENVX to reach zero before stopping.

### 6.3 WDS sample banks, instruments, samples and percussion

Corpus decode over all 46 files [M, `scratch/smdwds/wds/`]: **73 real banks** (27 files carry
two, 19 carry one) plus the 46 driver-template headers; **995 instrument records** (976 non-empty,
19 all-zero), **605 looped / 371 one-shot samples**, **892,816 ADPCM blocks = 24,998,848 samples**,
**14,290,896 bytes** of declared sample collections (instrument bodies 14,207,072 B). Unique
`(bank, body)` pairs dedupe to 8,681,600 B (39% redundancy — bank 38's 403 records are 13 unique
bodies). Bank ids across the corpus: 3, 4, 32–39, 41–66, 68, 69; bank 38 is the shared bank, present
in 31 files (27 embed it at `0x800B0000`; 4 more use it as their own song bank at `0x80180000`).

**Header** (u32le, all 73 banks [M]): `+00` `wds `; `+08` instrset size (= hdr1);
`+10` szHeader1 = `0x30 + (lastInstr+1)·0x10`; `+14` sample-collection size;
`+18` szHeader2 (= hdr1); `+1C` **last instrument index**; `+20` **bank id**;
`+24` 0; **`+28` the SPU RAM byte address the sample collection is uploaded to**
(0x12000 in all 31 bank-38 copies; 0x12000/0x38000 for song banks); `+2C` 0 in file, patched at
load time to the next-bank link [C `0x800383ec`]. The collection lives at `bank + hdr1`; its SPU
address is `+0x28`, so sample start = `bank[0x28] + ptBody*8` in SPU bytes.

**Instrument record** (0x10 B at `bank + 0x30 + i*0x10`) [M]/[C]: `+00` ptBody u32 — sample
offset in the collection in **8-byte units**; `+04` ptLoop u16 — loop offset in 8-byte units
**from the sample start** (SSA = (base + ptBody·8)/8, LSA = SSA + ptLoop; measured 27/27 on
traced voices); `+06` fine tune u8 (0..255 = 0..100 cents); `+07` semitone tune i8 (unity key
`0x3C − value`); `+08` u32 envelope rate word (`Ar` b0–6, `Dr` b8–11, `Sl` b12–15, `Sr` b16–22,
`Rr` b24–28); `+0C` u16 mode word (`Am` b0–2, `Sm` b4–6, `Rm` b8–10); `+0E` = 0x7F, `+0F` = 0 in
all 976. **This is the VGMTrans WDS field order and its `composePSXADSR` is correct** — confirmed
against the driver (`0x8003e5bc` loads, `0x8003e900` flushes): `ADSR1 = Am_bit15 | Ar<<8 | Dr<<4 |
Sl`, `ADSR2 = Sm_bits14-15 | Sr<<6 | Rm_bit5 | Rr`. Worked example, bank 50 record 0:
`ptBody 0` (SSA 0x7000), `ptLoop 958` → loop at 7664 B, fine 1, semi −8 (unity key 68), rate
`0x0A7FFF00`, mode `0x0731` → **ADSR1 0x00FF, ADSR2 0x5FEA** (trace-confirmed; the round brief's
`0x0331` was a misread). Dominant corpus envelope is `0x00FF`/`0x5FCA`–`0x5FEE`.

**Sample bodies** [M]: PSX ADPCM, 16-byte blocks, 28 samples/block; **each sample starts with a
16-byte all-zero marker block**, then audio. Flags in block byte 1: END 0x01, REPEAT 0x02,
LOOP-START 0x04. Looped samples mark ordinary blocks 0x02, the loop-start block 0x06 and the last
block 0x03; one-shots use 0x00, carry a harmless 0x04 on the first audio block, end 0x01 and are
followed by one 0x07 block inside the gap. Length is taken from the next instrument's ptBody
(no overlaps observed). The driver never reads the block flags for looping — it uses `ptLoop`
from the record (all 605 looped samples' even `ptLoop` lands on the flag-matching block) [C]/[M].

**Program and bank semantics** [C]/[M]: `0xAC` = program index **inside the current bank**
(0..lastInstr; no bank bits — VGMTrans's `/128` split is not driver behaviour). `0xFE` = bank id
looked up in the loaded-bank list (`0x800383ec`), stored per track; `0xFC` = bank+program in one
command; the per-track default = `lookup(SMD+0x16)`; a track can therefore play bank 38 and its
own bank in one song (measured: 209 and 125 play both; 103/104 use one). Traces show "2 banks
embedded" does **not** mean 2 banks played — 103 (banks 38+50) plays only 50 in 20 s [M].

**Percussion table** [M]/[C]: 23 files, 147 records; count at SMD `+0x15`, pointer at `+0x20`,
5-byte records, track data begins at `ptr + count*5`. Record = `[note answered, instrument
index, pitch/key byte (60 = unity), pan (0x78 in all 147), volume 0..127]`; the driver's loader
(`0x8003b0ac`) packs bytes 1–4 into a u32 at `runtime_table + record.note*4`, and the percussion note-on
(`0x8003cc84`) reads instrument, pitch-key and volume from `runtime_table + key*4`, where `key` is the
note's KEY (`octave*12 + d/19`, computed at `0x8003c79c-0x8003c7d0`) — the status byte is stored as
velocity and is not the index; a key with no record reads the zeroed slot (instrument 0, volume 0, a silent
key-on) (**the pan byte is not read in note-on**). Kit notes span 44..60; **kits may reference bank-38
articulations regardless of the track's default bank** (measured in 114, 125, 209), so a model must keep
the kit→bank association.

**Flattening for the model** [D]: keep the source identity `(bank id, instrument index)` with a
per-track bank-state cell (this is exactly what `0xAC`/`0xFE`/`0xFC` update); build one model
articulation per `(bank, program)` actually referenced (dedupe by ADPCM-body hash — 39% redundant
in this corpus), copied verbatim (PSX ADPCM on both sides); and build the **model program map**
`modelProgram -> (bank, program)` in the docs/90 §3 manner, never copying source operand numbers.
FF9 V3.2 is the natural target (two-level identity: `FE 14` instrument-slot bank + `A1` art id;
drum kit outside the sequence via `FE 04/05`); FF7 V1.0 takes a flat `A1` set plus its `0xEC` kit
and loses the two-bank identity unless the model keeps it. Store the composed ADSR1/ADSR2 as the
articulation default and the sequence's `0xC2`–`0xCA` events as overrides.

## 7. Measured effect laws

**Method** [M, `scratch/smdwds/effects/findings.md` §1]. The driver allocates SPU voices
dynamically from a pool, so a retail song's register writes are hard to attribute to a track.
The round therefore built a **synthetic song inside a real PSF**: keep file 103's SMD header,
replace every track with a conductor track plus one sounding test track (one voice → always
SPU voice 0) and a keep-alive loop, recompress with the correct PSF1 CRC (§2), and sweep one
operand per trace. The technique is validated by a round-trip proof: an unmodified recompressed
103 reproduces **all 1,063 register writes exactly** (position, address, register, voice, value)
[`scripts/roundtrip.py`]. It was run through the headless PSF-SPU tracer and cross-checked
through the project's PSF SPU MCP (`tools/psf_mcp_client.py`, `AKSEQ_FF7PSF=XGPSX`, the
`open_song`/`list_voices`/`pitch_trajectory`/`register_writes`/`snapshot_at` tools agree with the
raw tracer) [M].

### 7.0 The three clocks (the unit trap)

| clock | period | drives | evidence |
|---|---|---|---|
| musical tick | `C / tempo` samples, **C ≈ 45,212.5** (oracle onset fit, docs/243) | note durations, tempo, sequence timing | oracle onset slopes on 216 (operand 138) and 103 (operand 68) |
| VSync update | **735 samples = 60.0 Hz** | volume/pan→SPU conversion, key handling | the slide counters themselves are per-tick (0x8003C4C4) |
| LFO timer | **184 samples ≈ 240 Hz** | tremolo / pan-LFO / vibrato output | 121 tremolo writes every 184 samples [M] |

**Conversion fact (corrected 2026-12-18, docs/243):** the 0xE2/0xEA/0xF8 slide counters are
decremented in the per-TICK updater (0x8003C4C4 is called inside the tick loop at 0x8003C2D0),
so their operands are **musical ticks**, like 0xD4 portamento. The old "60 Hz VSync frames"
claim was a misread and made slide/ramp lengths BPM-dependent by `BPM·48/60`.

### 7.1 Volume `0xE0`/`0xE1` and velocity

Mixer law (`0x8003EBF0`, exact):

```
vol_hi = (s16)(v << 8)                          ; v = 0..127 (0x80.. = negative → silence)
volred = clamp(vol_hi - ((vol_hi * VOL_LFO) >> 15), 0, 0x7FFF)
G      = 0x7F00
amp    = (G * ((vel << 8) * volred >> 15)) >> 16
VOLL   = (Lgain * amp) >> 15 ; VOLR = (Rgain * amp) >> 15
```

Measured with pan 64 and velocity 127: **`VOLL = floor(0.69759 · v · vel)`** — v = 1 → 88,
2 → 177, 16 → 1,417, 64 → 5,670, 127 → 11,251 [M]. `0xE0` sets, `0xE1` offsets the 8.24 channel
volume; **velocity is a pure linear multiplier** (it never touches ADSR/SSA/PITCH — measured) [M].
The mixer loads the high **signed** halfword of the 8.24 volume (`(s16)(v << 8)` at 0x8003EC58), so
`0xE0`/ramp operands **0x80..0xFF are negative and clamp to silence**, not to 127; the `0xE1`
handler ANDs `0x7FFFFFFF` (`0x8003DB70`), so the effective byte is `(volume + s8) & 0x7F`.

* **AKAO conversion:** `0xA3`/`0xA8` direct (the model's volume×expression is the same product);
  the source note's status byte is its velocity and is carried as `0xA8 Expression`. Error ≤ 0.5/127
  volume unit (~0.6%).
* `0xA6`/`0xA7` are the *sequence* master volume (S+0x70) — song-level, never used by the corpus.

### 7.2 Volume slide `0xE2`

`step = ((s8 target << 24) − current) / dur` in 8.24; applied **once per VSync frame**.
Measured `e0 127, e2 20 10`: VOLL 8,859 at the onset, then −242 per 735 samples for 32 updates [M].

* **AKAO:** a tick-stepped run of `0xA3 Volume` events on the **volume** lane (NOT `0xA9`
  ExpressionFade, which changes `0xA8 Expression`/velocity and left `0xA3` stale); `frames → ticks`
  via `round(dur·BPM/75)` (≤ 0.5 tick error). Approximate because the target steps per tick, not per
  60 Hz frame. A later `0xE0`/`0xE1`/`0xE2`/`0xF8` **replaces** the running step state, so a
  converter must not pre-emit a whole ramp past the next source event (Awakening track 2's four
  0xE2 slides overlap that way).
* `0xF8` (3-op volume ramp) arms the same step machinery from a start value; the start and target
  are both channel volume (`0xA3`), with the same tick-stepped conversion.

### 7.3 Tremolo `0xE3` (depth) / `0xE4` (length) / `0xE5` (form-select)

Sine LFO accumulated into the volume-LFO term at 240 Hz. Depth operand `d` → `256/(d+1)`;
period field `P = byte0 + byte0²/64`; cycle = `2P` LFO updates → **rate = 120/P Hz**; E5 selects a
waveform slot (same table as D9/ED). Measured on song 121 (`e4 10 18 18`, `e3 30`): **6.0 Hz,
VOLL 2,946 ↔ 2,394 (−18.7%)**, depth envelope reaching full in ≈0.83 s [M]/[C].

* **AKAO:** `0xB8`/`0xB9`/`0xBA`; rate/depth units and the waveform class need translation
  (form mapping by shape class, docs/109 §9's approach). Approximate.
* The **depth ramp** (`slot+0x18 += slot+0x1A` per frame) is a linear attack/decay of the LFO
  depth with no AKAO equivalent; the model's `0xDD`/`0xDE`/`0xDF` depth-slide ops can approximate
  it as one or two ramps.

### 7.4 Pan `0xE8` / pan slide `0xEA` / pan LFO `0xEB`/`0xEC`/`0xED`

Pan is a **linear crossfade with a ~−3 dB centre** (centre = 0.7087 of the extreme — close to
√2/2 but not equal-power):

```
p = clamp(pan + pan_lfo + global_pan, 0, 0x7F00)      ; 0 = left, 0x4000 = centre, 0x7F00 = right
a0 = p<<8
if a0 <= 0x4000: Lgain = 0x7F00 - 37*a0/64 ; Rgain = 45*a0/32
else:            b = 0x8000 - a0 ; Lgain = 45*b/32 ; Rgain = 0x7F00 - 37*b/64
```

Measured (v=127, vel=127): p=0 → 15,876/0; 16 → 14,720/2,812; 32 → 13,564/5,625; 48 →
12,407/8,438; **64 → 11,251/11,251**; 96 → 5,625/13,564; 127 → 175/15,804 [M].

Pan slide: `step = ((s8 target − pan) << 8) / dur`, once per VSync frame; measured `e8 00, ea 20
7F` gives −226/+549 per update [M].

Pan LFO: triangle at 240 Hz; measured on 207 (`ec 16 3C 00`, `eb 18`): **full period ≈ 114
updates = 2.1 Hz**, VOL 301..6,680 [M]. The pan/vibrato rate formula is *not* the tremolo
`120/P` (open, §13).

* **AKAO:** `0xAA` pan (parameter identity 0..127; the target's own pan law is the approximation),
  `0xAB` pan slide (frames→ticks), `0xBC`/`0xBD`/`0xBE` pan LFO (law/units approximated).

### 7.5 Pitch: key/octave, bend, portamento, key-slide, vibrato

**Note pitch** (`0x8003EEA0`): `PITCH = round(B · 2^((key + fine/256 − 60)/12}))` where B is the
instrument's own pitch for key 60 and `fine` the record's fine tune, then masked with
`andi v0, 0x3FFF` (modulo `0x4000`) at `0x8003EE04` before storing to the voice pitch register
(`0x8003EE08`; same mask in FFT at `0x80017364` and Square AKAO PSX drivers FF7/FF8/FF9/CC/PE,
docs/243 §6). Values above `0x3FFF` wrap instead of clamping (`PitchRange::WrapPsx`). Measured for
103 program 2: key 36 → 382, 48 → 765, 60 → 1,530, 72 → 3,061, 84 → 6,122, 96 → 12,244 (max deviation 0.04%);
octave up/down `0x95`/`0x96` are exact ±12 [M]. **Implementation note (docs/119 §8, 2026-10-21): the
octave base is part of the DRIVER'S LOOP RECORD — `0x98` stores it in record byte +2 and `0x99` restores
it on every loop-back (handler bodies 0x8003CF2C-0x8003CF34 / 0x8003CF74-0x8003CF88), and the song loop
(`0x91`/`0x90`) saves/restores it at T+0x23. A walker that carries the octave across counted repeats
drifts by one octave per pass; 38 of the 46 corpus songs exercise this.** **AKAO:** octave `0xA5`/`0xA6`/`0xA7` direct; the
instrument unity key must fold into `A1`/transpose.

**Bend `0xD0`/`0xD1`/`0xD2`/`0xD3`** — a *persistent* pitch offset added at subsequent note-ons,
never a glide: `0xD2` operand is **1/32 semitone** (s8), `0xD0/D1` 1/8 semitone, `0xD3` = semitone
byte + 1/256-semitone byte. Measured `d2 40` → next note 1,530 → 1,717 (+2.000 semitones), `d2 C0`
→ back to 1,530 [M]. **AKAO:** `0xC0`/`0xC1` transpose (rounded semitones) + `0xD8`/`0xD9` tuning
for the residual. Approximate: 1/32-semitone quantisation, and the target applies transpose as a
state as well.

**Portamento `0xD4`** — `step = (s8 target << 24)/dur` per **musical tick**, PITCH rewritten each
tick. Measured `d4 20 0C` → 1,530→3,061 (+12 st) over 32 ticks; `d4 10 F4` → 1,530→765 (−12 st)
over 16 [M]. **AKAO:** `0xA4` pitch slide (+`0xDA`/`0xDB` portamento arm if needed). Good
approximation; the AKAO length unit is ~2 ticks shorter than the operand (docs/109 §4).

**Key-slide `0xD6`** (the opcode table's SLIDETOKEY; *not* detune — corrected after a second
experiment) — the PITCH **does** sweep over the following ticks: `d6 40` then a 96-tick note key 60
gives PITCH 12,208 at key-on then 152, 4,712, 9,536, 14,624, 3,616 … (fast sweep wrapping mod
0x4000); `d6 30` gives a slow smooth ramp to 1,530 over the note [M]. **Solved 2026-12-18
(docs/243):** the operand is the glide length in ticks; `0x8003D884` stores it at `T+0x70` and
sets `T+0x04` bit 2, and the note handler (`0x8003CB34`-`0x8003CBA4`) starts PITCH at the previous
key, computes `(newKey-oldKey)/ticks`, and steps once per tick to the new key while still keying
the note on. The importer carries the armed state as a per-note absolute offset (`0xC0`) plus
`0xA4` glide, and clears the offset on `D6 00`; Awakening track 13's `D6 02` is the measure-31
slur.

**Vibrato `0xD7`/`0xD8`/`0xD9`** — same 240 Hz LFO engine as tremolo, sine, target = pitch
accumulator; depth `256/(d+1)`, period `P = b0 + b0²/64`, wave-select D9. Real-song measurement
on 105 (`d8 0B 0A 26`, `d7 18`): multi-semitone oscillation, period ≈ 50 LFO updates; the exact
rate law is unresolved (120/P predicts 10 Hz where ≈4.8 Hz was measured) [M]/[U]. **AKAO:**
`0xB4`/`0xB5`/`0xB6` (form by shape class, rate/depth in AKAO units) — approximate.

### 7.6 ADSR overrides `0xC0`–`0xCA`

Measured **exact register deltas** (synthetic sweeps; `0xC0` reloads the instrument defaults —
ADSR1 `0x00FF`, ADSR2 `0x5FEA` for program 2 of 103) [M]:

| opcode | measured SPU effect |
|---|---|
| `0xC2` Ar | `ADSR1 = (ADSR1 & 0x00FF) OR ((x & 0x7F) << 8)` |
| `0xC4` Sr | `ADSR2 = 0x402A + (x << 6)` |
| `0xC5` Rr | `ADSR2 = 0x5FE0 + x` |
| `0xC9` Am | `ADSR2 = (ADSR2 & 0x3F) OR (SR << 6) OR ((x >> 1) << 14)` |
| `0xCA` | `ADSR2 = 0x5FEA + (((x >> 2) − 1) << 5)` |
| `0xC6` | `ADSR1 = (ADSR1 & 0xFFF0) + x` |
| `0xC0` | reload the current program's record fields |

`0xC1`, `0xC7`, `0xC8`, `0xC3` never occur in the corpus. The musical meaning of `0xC9`/`0xCA`
is open [U]. **AKAO:** `0xAD`–`0xB3`, `0xB7`, `0xBB`, `0xBF`; the target's envelope fields are
the same hardware registers, so the conversion re-encodes the field values (approximate only in
the field→AKAO-operand mapping).

### 7.7 Reverb `0xBA`/`0xBB`

Per-voice reverb is enabled through the **EON mask** (`0x1F801D98/9A`), **not** via VOLL/VOLR
bit 15 (all measured VOL values are plain positive amplitudes). `0xBA` sets the track flag and
the voice flush ORs its bit into EON; `0xBB` clears it. Measured: after a `bb` note EON = 0, after
`ba` EON = 1; real song 103's EON is `0xFDA0` and updates at every key-on [M].

The driver's init writes the container reverb setup, identical in all 46 files: MAINVOL
0x3FFF/0x3FFF, REVERB_VOL 0x3C00/0x3C00, mBASE ← 0xFFFE then 0xF204, and the **full 32-word SPU
reverb preset** at `0x1F801DC0..0x1F801DFE` (captured verbatim in `findings.md` §8) [M].

* **AKAO:** per-track send `0xC2`/`0xC3` direct. The **preset itself cannot be carried** through
  the AKAO op vocabulary — it is container configuration (docs/77). The output driver must set
  the target container's reverb configuration; mark it a named limitation.

**Implementation note (docs/119, 2026-10-21):** the 32-word block was identified. It is the standard
PSX **Studio Large** preset — byte-for-byte the entry AKAO's own driver table carries at index 3 — and
the PSF-SPU-Player trace confirms the driver's init writes exactly those words. The image also carries
the whole seven-preset standard table, so the active entry is a measured driver constant rather than
something a block scan can infer (a scan for the first matching preset wrongly says Room). The
implementation maps it to `reverbType = 3`, carries `0xBA`/`0xBB` as `C2`/`C3`, and reports the
driver-wide return level `0x3C00/0x7FFF` as container-side. docs/119 §3.1 has the full mapping table.

### 7.8 Tempo `0xA0` and tempo slide `0xA2`

**`BPM = 1.21923 · t`**, because `frames_per_tick = C/t` with **C = 45212.5 samples**
(oracle onset fit on 216 Awakening and 103: 168.254 and 82.909 BPM). The earlier C≈45,050
estimate was 0.36% fast; docs/243 records the fit. VGMTrans's `BPM = t·256/218 = 1.1743·t`
is still ~3.7% low: 103's `a0 44` is ≈82.9 BPM, not 79.9.

* **AKAO:** `0xE8` with `value = round(BPM·214.998204) = round(t·263.1)` (quantisation < 0.5
  AKAO unit); the FF9 writer then rescales to `FE 00` (BPM·218.453333). Approximate.
* `0xA2` ramps the 32-bit tick increment linearly over `dur` **ticks** (tick-rate domain, not
  BPM); measured `a0 44, a2 30 60`: 12-tick groups 7,955 → 7,771 → 7,036 → … → ≈5,600 samples
  [M]. **AKAO:** `0xE9` tempo slide — approximate (fade unit conversion).

### 7.9 Slur `0xB0`/`0xB1`

A flag only (`track+0x02` bit 0x0800). Measured with identical notes: **no slur** → KEYON 1,981,
KEYOFF 8,596, KEYON 9,515; **slur on** → KEYON 1,981, then the second note changes PITCH
(1,530→1,717) with **no new KEYON and no KEYOFF**; `b1` restores the re-attack [M]. This is the
same mechanism as AKAO's slur (`0xCC`/`0xCD`), so the conversion is direct for FF7/FF9; FF8's
`0xCD` is a no-op (slur-off would be lost — docs/83 maps it to `CC` with a diagnostic).

### 7.10 Percussion `0xAE`/`0xAF`

In percussion mode the note's **KEY** (`octave*12 + d/19`) indexes the drum table and the note's program is
ignored; the **status byte is a plain velocity** and is not the selector: the note handler stores it as
velocity (`T+0x76`, `0x8003C780`) and hands the computed KEY in `$a2` to the percussion note-on
(`0x8003CC84`), which masks it and indexes `runtime_table + key*4`; the loader (`0x8003B0AC`) wrote each
record at `runtime_table + record.note*4`.

**The 5-byte record's fields (corrected 2026-12-18 from the driver code and the oracle):**

```
record +0 note answered by (MIDI key)
record +1 instrument index        -> runtime entry byte 0, loaded at 0x8003CCA4/0x8003E5BC
record +2 pitch key (60 = unity)  -> runtime entry byte 1, added at 0x8003CCB0
record +3 level byte              -> runtime entry byte 2, NEVER READ (0x78 in all 147 corpus records)
record +4 pan                     -> runtime entry byte 3, written to T+0x74 (pan) << 8 at 0x8003CCD4/CCDC
```

The note-on does **not** write velocity: the note's status byte stays its velocity at `T+0x76`, and
record+4 is a **pan** (0..127), not a volume/velocity. A key with no record reads the zeroed runtime
entry: instrument 0 (of the track's current bank), pitch key 0, pan 0 — with the note's status byte
still its velocity. It is therefore a **bank-program-0 key-on at pitch 0 / pan 0**, not a silent one
(see docs/242).

**[Correction, 2026-11-13]** This section previously claimed the *status byte* selects the drum, citing the
measurement quoted below. That measurement used synthetic percussion notes whose KEYS were 60..67, which
119's four-entry kit (records at notes 50/52/53/55) does not contain: every one of them read the same
zeroed slot, so the constant **SSA 9216, PITCH 5424** output is evidence of the zeroed slot, not of
velocity selection. Re-measured on the corpus: **749/749** of 119's percussion notes have a KEY equal to a
kit record's note byte (50×121, 52×561, 53×56, 55×11), and matching by status byte instead coincides with a
record in only 56/749; across all 23 kits the key match is complete except one note each in 108a/108b (key
76, no record — the zeroed slot, which the 2026-12-18 audit shows selects bank program 0 / pitch 0 /
pan 0 with the note's status velocity, not silence). Consequence for the importer: select the record
whose `note` equals the note's KEY; a key with no record reads the zeroed slot (counted, never clamped
onto another record).

**AKAO:** `0xEC`/`0xED` or `FE 04/05` cannot carry a per-key kit from another engine; bake drums as `A1`
programs (audibly correct) and report the drum-mode events.

### 7.11 Loops and control flow

`0x98 n` plays the body exactly **n** times (measured: a synthetic body's KEYON pattern repeats
3× then the post-loop note plays); `0x99` closes; `0x9A` breaks on the last pass; `0x91` sets the
infinite loop point and `0x90` jumps to it or stops the track [M]. **AKAO:** `0xC8`/`0xC9`/`0xCA`
(counts direct; `0x9A` loop-break is approximated by `0xF1` break-on-Nth-repeat) and `0x90`-stop
by `0xA0` end.

### 7.12 Not measured, and why

`0xD6`'s duration/step law; the pan-LFO/vibrato rate formula (tremolo matches 120/P, the other two
do not — needs a dedicated long synthetic sweep); the musical meaning of `0xC9`/`0xCA`; the
`E5`/`D9`/`ED` waveform-form audible semantics; the reverb preset's identity (values captured);
`0xA9`/`0xAD`/`0xB2`/`0xB8`/`0xE1`/`0xC7`/`0xF5`–`0xF7`/`0xFF` (identified in code, not exercised
by the corpus or by a probe); and the two fixed LFO waveform functions, zero-filled in every PSF
(§6.2). Each is marked [U] where it matters.

---

## 8. Corpus census

**Method:** `scratch/smdwds/smd_parse.py --census` decodes every file with the width table of §6.2 (the
numbers below are the v1 run; the final run after the width table landed is in the committed
`scratch/smdwds/census/census.json` and the counts quoted in §6.2). The decoder walks each track,
unrolls counted repeats once (VGMTrans's convention), and stops at the first infinite-loop wrap.

### 8.1 Per-file summary (measured decode, all 46 files)

```
file                                           trk  notes events maxtick perc wds effects
103 Bonds of Sea and Fire                       21   1038   3902    5472    0  50 volume,pan,pitch,pitch_lfo,adsr,reverb,tempo,program,loop,timing,unknown
104 My Village is Number One                    21   3088   7977   15168    8  33 volume,pan,pitch_lfo,adsr,reverb,slur,tempo,program,percussion,loop,timing
105 The Valley Where Wind is Born               17   1175   3615    5952    0  35 volume,pan,pan_lfo,pitch_lfo,adsr,reverb,tempo,program,loop,timing
106 Faraway Promise                             17    250   1562    8064    0  41 volume,pan,reverb,tempo,program,loop,timing
107 Steel Giant                                 21   1933   5907    8352    3  38 volume,pan,pitch,adsr,reverb,tempo,program,percussion,loop,timing,game_side
108a Forest of the Black Moon                   25   1421   6153   11232    3  34 volume,volume_lfo,pan,pan_lfo,pitch,pitch_lfo,adsr,reverb,tempo,program,percussion,loop,timing,unknown
108b Forest of the Black Moon (No Ambience)     23   1224   5152   11232    3  34 volume,pan,pitch_lfo,adsr,reverb,tempo,program,percussion,loop,timing
109 Shattering Egg of Dreams                    21    539   2772    7504    0  45 volume,pan,adsr,reverb,tempo,program,loop,timing
110 Back to Sleep (Short)                       18     24    208     600    0  38 volume,pan,reverb,tempo,program,loop,timing
111 Dazil ~ City of Burning Sands               17   2290   4431    7712   12  51 volume,pan,pitch,pitch_lfo,adsr,reverb,slur,tempo,program,percussion,loop,timing
112 Emotions                                    19   1367   3504    7752    2  46 volume,pan,pitch,pitch_lfo,adsr,reverb,tempo,program,percussion,loop,timing
113 Grahf ~ Emperor of Darkness                 21   2352   6491    7968    4  64 volume,pan,pitch,reverb,tempo,program,percussion,loop,timing
114 Fuse                                        25   2488   6558   10560    9  56 volume,pan,reverb,tempo,program,percussion,loop,timing
115a Leftovers from the Dreams of the Strong    22   5067  12060   19008    6  43 volume,pan,reverb,tempo,program,percussion,loop,timing
115b Yggdrasil                                  22   2217   6078    9408    6  43 volume,pan,pitch_lfo,reverb,tempo,program,percussion,loop,timing
116 The Treasure Which Cannot Be Stolen         18    550   2133    5952    0  55 volume,pan,pitch_lfo,adsr,reverb,tempo,program,loop,timing
117 Aveh ~ The Ancient Dance                    19   2076   4336    5952    5  48 volume,pan,pitch,reverb,tempo,program,percussion,loop,timing
118 Invasion                                    18   1912   3817    8066   13  60 volume,pan,pan_lfo,pitch,pitch_lfo,reverb,tempo,program,percussion,loop,timing
119 Stage of Death                              21   2974   7733    9168    4  38 volume,pan,reverb,tempo,program,percussion,loop,timing
120 In a Dark Sleep                             19     79    514    1056    0  38 volume,pan,adsr,reverb,tempo,program,loop,timing
121 Singing of the Gentle Wind                  19   1170   3566   12288    0  32 volume,volume_lfo,pan,pitch_lfo,adsr,reverb,tempo,program,loop,timing
122 The Wounded Shall Advance into the Light    14    237   1173    6768    0  37 volume,pan,reverb,tempo,program,loop,timing
123 Lost... Broken Shards                       21    333   2014    5664    0  49 volume,pan,pitch_lfo,adsr,reverb,slur,tempo,program,loop,timing
124 Thames ~ The Man of the Sea                 21   2596   6488   10776   13  54 volume,pan,pitch,pitch_lfo,reverb,slur,tempo,program,percussion,loop,timing
125 The Blue Traveler                           24   3674   8683    9288    5  63 volume,pan,reverb,tempo,program,percussion,loop,timing
201 Ship of Regret and Sleep                    18    325   2113    7200    0  59 volume,pan,adsr,reverb,tempo,program,loop,timing
202 The Jaws of Ice                             23    293   2039    4896    2  61 volume,pan,reverb,tempo,program,percussion,loop,timing
203 Knight of Fire                              24   2493   6415    7897    0  42 volume,pan,pan_lfo,pitch,reverb,slur,tempo,program,loop,timing,game_side
204 June Mermaid                                17    892   2298    6048    0  44 volume,pan,pan_lfo,pitch_lfo,adsr,reverb,tempo,program,loop,timing
205 Shevat ~ The Wind is Calling                23   2683   5508   12096    9  66 volume,pan,pan_lfo,reverb,tempo,program,percussion,loop,timing
206 The Sky, Clouds, and You                    13    773   2877    5760    0  39 volume,pan,pitch_lfo,reverb,tempo,program,loop,timing
207 Gathering Stars in the Night Sky            16    589   1694    5184    0  52 volume,pan,pan_lfo,pitch_lfo,adsr,reverb,tempo,program,loop,timing
208 Tears of the Stars, Hearts of the People    21    494   1892    5400    0  47 volume,pan,pitch_lfo,reverb,tempo,program,loop,timing
209 Flight                                      21   4922  11958   18432    4  53 volume,pan,reverb,tempo,program,percussion,loop,timing
210 Wings                                       23   2358   6807    7104    3  46 volume,pan,adsr,reverb,tempo,program,percussion,loop,timing
211 Solaris ~ Eden of Heaven                    21   2684   6530    8064    7  69 volume,pan,reverb,tempo,program,percussion,loop,timing
212 Back to Sleep (Long)                        20     55    440     912    0  38 volume,pan,pitch_lfo,adsr,reverb,tempo,program,loop,timing
213 The One Who is Torn Apart                   18    682   3679   11712    0  62 volume,pan,pan_lfo,pitch,pitch_lfo,reverb,tempo,program,loop,timing
214 Pray for the People's Joy                   19    472   1661    6720    0  57 volume,pan,pitch,reverb,tempo,program,loop,timing
215 Omen                                        22   1312   4338   10368    9  58 volume,pan,pitch_lfo,adsr,reverb,tempo,program,percussion,loop,timing
216 Awakening                                   23   3494   8364   16608   10  68 volume,pan,pan_lfo,pitch,adsr,reverb,tempo,program,percussion,loop,timing
217 One Who Bares Fangs at God                  22   4457  13676   20736    7  65 volume,pan,pitch_lfo,reverb,tempo,program,percussion,loop,timing
901 Nature                                       9    162   1782   17784    0   4 volume,volume_lfo,pan,pan_lfo,pitch,pitch_lfo,adsr,reverb,tempo,program,loop,timing
902 Night                                        7    413   1451    8464    0  36 volume,volume_lfo,pan_lfo,pitch,pitch_lfo,adsr,reverb,tempo,program,loop,timing
903 Sewer                                       17    319    918    2720    0   3 volume,volume_lfo,pan_lfo,pitch,pitch_lfo,adsr,reverb,slur,tempo,program,loop,timing,unknown
904 Strong Wind                                 11     10    409    3800    0   4 volume,volume_lfo,pan_lfo,pitch,pitch_lfo,adsr,reverb,tempo,program,keygate,loop,timing
```

Totals: **71,956 notes**, **203,676 decoded events**, max timeline 20,736 ticks (217 One Who
Bares Fangs at God), **892 tracks** in 46 files. Track counts 7..25, median 21 (7:1, 9:1, 11:1,
13:1, 14:1, 16:1, 17:5, 18:5, 19:5, 20:1, 21:11, 22:4, 23:5, 24:2, 25:2). 23 songs carry a
percussion table; per-song WDS ids are 3, 4, 32..69; bank 38 appears in 31 files.

Two different counts exist and must not be conflated: these are **executed** events — the
decoder walks each track, unrolls counted repeats (`0x98`/`0x99`) and stops at the first
infinite-loop wrap (`0x90` with a loop point). A **static** walk over the same bytes (each byte
once, no repeat unrolling) gives **40,545 note events** and 56 distinct opcodes in the same
892 tracks [M, `scratch/smdwds/opcodes/census.py`]. The model needs the executed stream (it is
what the driver plays); the static numbers are the corpus's vocabulary census.

### 8.2 Opcode histogram (executed events, measured semantics)

```text
note 71956 | rest 50218 | repend 29504 | tie 13141 | repbegin 6493 | prog 5819
octdn 5487 | octup 5283 | oct 3137 | vol 2648 | pan 2269 | volslide 1118
reverbon 902 | endloop 892 | rpt 779 | tempo 526 | portamento 362 | bendadd 326
banksel 293 | adsr_sr 283 | volramp 229 | detune 197 | adsrreset 182 | adsr_am 168
percon 167 | adsr_rr 155 | adsr_u 145 | adsr_ar 111 | timesig 84 | pitchlfo 70
pitchlfodepth 66 | bend 60 | bankprog 55 | pitchlfooff 55 | panlfowave 45
sluron 43 | pitchlfowave 41 | panlfooff 39 | panslide 38 | sluroff 37
repbreak 34 | set62 27 | reverboff 26 | bendfine 21 | panlfo 19 | vollfowave 18
panlfodepth 12 | vollfooff 8 | slidetokey 5 | position 5 | keyon 5 | voladd 4
sevolpan 3 | vollfo 2 | vollfodepth 2
```

Every name above is the measured semantics of §6.2, not VGMTrans's label. The skeleton
happened to be right that `0xE0`/`0xE8` are volume/pan and `0xE2` a slide, but it called `0xD7`/`0xD8`
"detune" when they are the pitch-LFO depth/length pair, `0xD1` "unknown" when it is BENDADD (326
executed events), and `0xBA` reverb-on where the driver has a gated per-voice reverb *send* (still the
right AKAO target). It also had 30 real opcodes as "unknown/default" (§6.1).

56 of the 128 opcodes occur in the corpus at all; 72 never do (their handlers are real, §6.2).
The most-used behavioural opcodes are `0xAC` PROG (4,204 static / 5,819 executed), `0x95`/`0x96`
OCTUP/OCTDN, `0xE0` VOL, `0xE8` PAN, `0xE2` VOLSLIDE, `0xBA` REVERBON, `0xA0` TEMPO, `0xD1`
BENDADD, `0xFE` BANKSEL, `0xC4` ADSR_SR, `0xF8` VOLRAMP.

### 8.3 Effect families used (executed events)

volume 3,999 (VOL 2,648 + VOLSLIDE 1,118 + VOLRAMP 229 + VOLADD 4), pan 2,307 (PAN 2,269 +
PANSLIDE 38), pan LFO 115, pitch 971 (BENDADD 326 + PORTAMENTO 362 + BEND 60 + BENDFINE 21 +
SLIDETOKEY 5 + DETUNE 197), pitch LFO 232, volume LFO 30, ADSR 1,044, reverb 928, slur 80,
tempo 541, program/bank 6,167, percussion 214, key-gate 5, noise 0 (B4/B5/B6/B7 unused in this
corpus), game-side `0xB8` 3, unknown `0xA9` 27, loops 37,702, timing 89.

The LFO families are concentrated in ~20 songs; 106/109/110/119/122 etc. are volume/pan/
program/loop songs with no modulator. The corpus never uses: noise control (B4–B7), explicit
voice assignment (0xAA), master volume (0xA6/A7), transpose (0xA4/A5), bank load/stop/jump
(0x9C–0x9E), key-off (0xB3), the generic LFO-setup family (F0–F2/F6/F7), VOLADD (one event),
and 0xFF STOPGATE.

## 9. The note-level oracle: VGMTrans cross-check

VGMTrans v1.3's FFT scanner exported MIDI/SF2/DLS for five named songs (MOTW-checked, headless). Its
MIDI is a per-track note-level oracle at PPQN 48 (the format's own PPQN) [M]:

| song | our notes | VGMTrans notes | per-track onset ticks identical |
|---|---|---|---|
| 103 Bonds of Sea and Fire (`balto.mid`) | 1,038 | 1,038 | **20/20 note tracks** |
| 110 Back to Sleep (Short) (`sleeps.mid`) | 24 | 24 | **17/17** |
| 119 Stage of Death (`battle1.mid`) | 2,974 | 2,974 | **20/20** |
| 209 Flight (`maria2.mid`) | 4,922 | 4,922 | **20/20** |
| 901 Nature (`yama.mid`) | 162 | 267 | 1/8 — see below |

For the first four, **every note onset tick matches exactly**, which validates the note encoding, the
operand widths used, the tempo/PPQN treatment, and the finite-repeat unrolling for those songs [M]. The
901 difference is a **loop-replay convention**: our walk stops at the first infinite-loop wrap, VGMTrans
emits one extra iteration (MIDI track 1 has the same first nine onsets, then two more after our last
tick), so our notes are an exact prefix and the disagreement is one iteration of an infinite loop, not a
decode error [M]/[C].

**Extended to the whole corpus (46/46 exports, 46/46 MIDI files produced)** [M, `compare_all_vgmtrans.py`]:
**every compared note onset tick is identical in all 46 songs** — our note stream is an exact prefix of
VGMTrans's per track everywhere. Note *totals* are identical for 36 of 46 songs; the 10 differences are
confined to the loop tail of loop-form tracks (VGMTrans replays one additional infinite-loop iteration
while this decoder stops at the first wrap — 901 +105, 902 +274, 903 +535, 108a +73, 203 +11, 207 +3,
111 +1, 118 +1, 124 +1). One case goes the other way: **202 track 1 has one note more than VGMTrans**
(ours ends tick 4896 vs its 3972; our onsets contain its tail as a prefix), i.e. our walk continues one
short repeat further at the loop boundary — recorded as the one unexplained edge in §13 [U]. Corpus
totals: 71,956 decoded notes vs 72,959 VGMTrans notes (Δ +1,003, all loop-tail replay except the 202
case) [M]. This is the note-level oracle the round asked for: VGMTrans is note truth and our decoder
agrees with it over the entire set, not just a sample.

The MIDI/SF2/DLS exports are kept under `scratch/smdwds/census/vgmtrans/<song>/` (untracked); the
machine-readable comparison is `scratch/smdwds/census/vgmtrans_compare.json`.

---

## 10. Input-driver design

### 10.1 Identity and detection

* **Driver id `xgpsx`**, title "XENOGEARS (PLAYSTATION)", version label **"SQUARE SMD/WDS"**. The registry
  gets a new *source* `config::AkaoVersion::SquareSmdWds` whose `akaoVersionFamily()` is `None`, exactly
  as `SonySeqVab`/`ToseSntp` do (docs/107 §5): no AKAO capability predicate may leak from a non-AKAO
  source. Default output target: **`xgpsx`**, its own registered playback-only output driver (docs/243);
  the FF9 conversion target remains available explicitly for export, the routing the PSX non-AKAO round
  established for the Sony/TOSE sources.
* **Structural detection, never by name** [D]. Accept a PSF when all of these hold, in order of cost:
  1. PSF1 magic + version 1 and a zlib stream at `0x10` that decompresses to a payload beginning
     `PS-X EXE` (rejects PSF2 and non-EXE packs);
  2. a `smds` at payload offset `0xF0800` (text `0xF0000`) whose little-endian header validates:
     `1 ≤ trackCount ≤ 32`, `declaredLength` inside the text, every track pointer `< declaredLength`,
     and each track walk terminates at a `0x90` within a bounded walk;
  3. at least one validated `wds ` header (VGMTrans's checks: `szSampColl ≤ 0x100000`, sixteen zero
     bytes at `+szHeader1`, `szHeader1 = 0x30 + (lastInstr+1)·0x10`, bank id ≠ 251) [M].
  The predicate must be tested against the repository's other PSF sets (FF7/FF8/FF9/CC, Sony, TOSE) and
  must claim 46/46 XGPSX files and none of the others. The `[TAG]` `game=Xenogears` is a display hint
  only (all 46 carry it, but a renamed/re-tagged file must still detect) [M].

### 10.2 Parse plan (phases, each independently testable)

1. **Container** (§2): PSF1 → EXE payload → text image at `0x80010000`; expose a bounded VMA `Image`
   view like the PSX round's `psx_common.h` (docs/107 §2).
2. **Sequence bank** (§3): SMD header → per-track cursor; decode with the §6.2 width table; verify each
   track ends at `0x90`/loop and never runs past the declared length; count unknown opcodes and, when
   one occurs, stop that track with a byte offset in the report (never silently continue on a guess).
3. **WDS banks** (§5): scan validated headers; classify `bank 251` (driver template) → ignore; `bank 38`
   (shared) and the per-song bank → decode instruments. Only the banks the sequence actually references
   (associated id and every `0xFE` operand) need to enter the model; the rest are reported.
4. **Percussion table** (§6.3): count/pointer from the SMD header; decode records; the note-on path uses
   it only while percussion mode is on (`0xAE`/`0xAF`).
5. **Conversion** (§10.3): emit the canonical `Sequence` + `AkaoBank` + instrument rows + report.

### 10.3 Model mapping

* **One model track per SMD track** — the engine's channel struct is per track (§4), and a track's notes
  are monophonic in the driver's own model, so no overlap lanes are needed (contrast the Sony/TOSE
  sources, docs/107 §6.1). Track count 7..25: **FF9's 32-track model holds every song**; an FF7 target
  clamps to 24, so the two 25-track songs (108a Forest of the Black Moon, 114 Fuse) would need a
  merge/drop that must be reported by name. (How the driver itself maps two songs' 25 channels onto the
  SPU's 24 voices is an open question, §13; it does not affect the model, whose tracks are not voices.)
* **Notes**: absolute key `octave·12 + d/19` (the `0x94`/`0x95`/`0x96` octave state is folded into the
  key, like every other non-FF7 importer); duration from the 19-entry table or the explicit delta byte;
  a tie (`0x81`) extends the sounding span. Velocity (the status byte) goes into the model's
  `NoteVelocities` side table and into the volume bake according to the measured velocity law (§7).
* **Effects**: each SMD effect opcode maps to the AKAO-shaped model opcode family of §11; the exact
  operand conversion (units, ranges, rounding) is §7's law table. Effects with no AKAO representation
  (the LFO decay envelope, for instance) are either carried as a new model command *if* the lane plan
  (§12) says the model needs it, or approximated with a named diagnostic — never silently dropped.
* **Loops**: finite `0x98`/`0x99` repeats are unrolled to a bounded count (deterministic; cap and count
  reported), which is what makes the note totals match VGMTrans's oracle (§9). The infinite loop
  (`0x91` … `0x90`) becomes the model's loop pair: `0xC8` at the loop point and `0xCA` (forever) at the
  song end, with the post-loop tail (if any) preserved after the end marker — the same convention the
  Sony/TOSE importers use (docs/107 §4.2). Nested infinite loops are reported, not guessed.
* **Tempo and meter**: `0xA0 b` is **BPM = 1.21923·b** (oracle fit: `frames_per_tick = 45212.5/b`,
  §7.8 — VGMTrans's `b·256/218 = 1.1743·b` is ~3.7% low). The model stores `0xE8` whose operand is
  `round(BPM·214.998204) = round(b·263.1)`, and the FF9 writer rescales again to `FE 00` (docs/83 §5).
  `0x97` (numerator, denominator) becomes `0xFD`/`FE 15`.
* **Instruments and banks**: build the `AkaoBank` from the WDS banks — sample bodies copied verbatim
  (both sides are PSX ADPCM, exactly like the Sony/TOSE importers), one articulation per
  `(bank, program)` with **`SSA = bank[+0x28] + ptBody·8`** (the header's SPU RAM base, §5) and
  **`LSA = SSA + ptLoop`**, unity key `0x3C − iSemiToneTune`, fine tune in cents, and ADSR1/ADSR2
  composed from the record's rate/mode words (§6.3's worked example).
  **Bank switching is flattened**: enumerate the `(bank, program)` pairs the song uses and emit one
  `0xA1` per pair with a global program index (the docs/107 §6.1 approach). The alternative — a real
  V3 instrument-set slot table (`FE 14`, docs/83 §6) — is a later increment; it is the only way to
  preserve "program 5 in bank 38" as a bank slot rather than a flat program number.
* **Percussion**: while `0xAE` is on, the note path resolves through the percussion table instead of the
  program's articulation. For v1 the drums are baked as `A1` programs (one articulation per drum key),
  the same policy as every other importer (docs/114 §5's "drum mode is instrument selection"); FF7's
  `0xEC` 12-record kit and FF9's `FE 04` drum kit are *not* written, and the report says so.
* **State that persists across notes**: bend `0xD0`–`0xD3`, tuning/transpose and the LFO slot state are
  per-track state that the driver applies at the *next* note-on. The importer resolves that state at
  each note and emits the model's per-note events (transpose/tuning/slide/LFO arm), which is why those
  translations are marked approximate in §11 — the source's mid-note changes are quantised to note
  boundaries, exactly as the driver itself applies them.
* **Diagnostics**: a per-song report with counts for every approximated/dropped class (unknown opcodes,
  unroll caps, LFO-shape approximations, bank-switch flattening, percussion bake, FF7 track overflow).
  Nothing may be dropped without a named, counted diagnostic — the project rule from docs/83 §5.

### 10.4 What must be true of the output

The converted model must (a) equal the source's note count to the first loop wrap, (b) equal the
VGMTrans MIDI onsets per track for the checked songs, (c) play non-silently in the Player, and (d)
re-import through the FF9 writer's own reader with the same notes/programs on the first pass. Those are
the same acceptance bars the PSX round used (docs/107 §6.3/§7.3), with the VGMTrans oracle added for
this engine because it reads the same driver logic.

### 10.5 Test strategy

* **Fixture-free synthetic image** (a minimal PSF1+EXE+SMD+WDS built in the test, as the PSX tests do):
  pins detection, the header fields, one of every opcode the converter handles, the loop unroller, the
  bank flattener, the percussion bake and the diagnostics.
* **Corpus census test**: 46/46 documents decode; the counts in §8 must equal `smd_parse.py`'s; every
  track terminates; zero unclassified opcodes unless a test names the allowance.
* **Note-level oracle test**: `compare_all_vgmtrans.py`'s per-track onset equality for all 46 songs
  (the MIDI exports are generated at test time by the VGMTrans CLI if present, skipped otherwise).
* **Effect-law tests**: the measured laws of §7 become asserted constants (e.g. a volume operand 64 →
  the exact VOLL/VOLR pair the trace shows), so a later "improvement" that changes the law fails.
* **Product surfaces**: `psfinfo --xg-import`, `akseq-qt --selftest-xg` (open, decode, play, export to
  FF9, re-import), and the MCP seam's `akseq_decode`/`akseq_bank` returning the same numbers.


## 11. Output translation matrix

The model every importer targets is the FF7-shaped `Sequence` (§10). An output driver maps that
model onto its own vocabulary with the measured effect map (`docs/83` §5, `docs/77` §2), so the
question is not "can the writer emit byte X" but "is the SMD control representable in the AKAO
command family, and at what cost". Verdicts below are **[M]** for the source law (§7) crossed with
**[C]** for the target vocabulary (docs/77 §2, docs/83 §5, docs/109 §9); they assume the importer
converts at read time, as every non-AKAO importer in the tree does.

Legend: **direct** = the target op carries the same control and units; **approximate** = same
effect, units/quantisation/law change and the error is stated; **cannot carry** = no target
representation; **report** = dropped with a named diagnostic.

| SMD feature (ops) | FF7 `VERSION_1_0` | FF8 `VERSION_3_1` | FF9 `VERSION_3_2` | note |
|---|---|---|---|---|
| note + octave (`note`, `0x94`–`0x96`) | direct `0xA5`/`0xA6`/`0xA7` + note key | direct (identity) | direct (identity) | instrument unity key folds into `A1` |
| velocity (note status) | direct bake (`NoteVelocities` / `A8`) | direct | direct | pure linear product, §7.1 |
| channel volume `0xE0`/`0xE1` | direct `0xA3`/`0xA8` | direct | direct | value 0..127 identity |
| volume slide `0xE2`, ramp `0xF8` | approx `0xA9` | approx (`A9` identity) | approx | frames→ticks, ≤0.5 tick |
| tremolo/volume LFO `0xE3`–`0xE7` | approx `0xB8`/`0xB9`/`0xBA` | approx (identity bytes) | approx | rate/depth units + shape class |
| pan `0xE8`/`0xE9` | direct `0xAA` | direct | direct | target's own pan law is the residual |
| pan slide `0xEA` | approx `0xAB` | approx | approx | frames→ticks |
| pan LFO `0xEB`–`0xEF` | approx `0xBC`/`0xBD`/`0xBE` | approx | approx | rate law open (§7.12) |
| pitch bend `0xD0`–`0xD3` | approx `0xC0`/`0xC1` + `0xD8`/`0xD9` | approx | approx | 1/32-semitone quantisation; state applied at note-on |
| portamento `0xD4` | approx-good `0xA4` (+`0xDA`/`0xDB`) | approx | approx | operand unit is ticks in both |
| key-slide `0xD6` | `0xC0` offset + `0xA4` glide | approximate (semitone-linear steps) | approximate | duration is ticks; per-note offset starts at the previous key |
| vibrato `0xD7`–`0xD9` (+`0xDA`/`0xDB`) | approx `0xB4`/`0xB5`/`0xB6` | approx | approx | form by shape class; FF9 base must render it |
| ADSR fields `0xC0`–`0xCA` | approx `0xAD`–`0xB3`, `0xB7`/`0xBB`/`0xBF` | approx (identity) | approx | field values re-encoded; C9/CA meaning [U] |
| reverb send `0xBA`/`0xBB` | direct `0xC2`/`0xC3` | direct | direct | per-track send, same semantics |
| reverb **preset** (container) | cannot carry | cannot carry | cannot carry | chosen by the target container; output driver must set it |
| tempo `0xA0` | approx `0xE8`, `value=round(BPM·214.998)` | approx `FE 00` | approx `FE 00` | BPM=1.21923·t, not VGMTrans's 1.1743 |
| tempo slide `0xA2` | approx `0xE9` | approx `FE 01` | approx `FE 01` | ramp is in tick-rate domain |
| time signature `0x97` | direct `0xFD` | direct `FE 15` | direct `FE 15` | |
| slur `0xB0`/`0xB1` | direct `0xCC`/`0xCD` | approx `0xCC` only (`0xCD` is a driver no-op) | direct `0xCC`/`0xCD` (CD real, docs/109 §2) | |
| loops `0x98`/`0x99`, `0x90`/`0x91` | direct `0xC8`/`0xC9`/`0xCA` | direct | direct | count convention: `0x98 n` plays n times |
| loop break `0x9A` | approx `0xF1` | approx `FE 09` | approx `FE 09` | break-on-last-pass |
| program `0xAC` | direct `0xA1` (flattened program map) | direct | direct | |
| bank select `0xFE`/`0xFC` | **cannot carry identity** (flatten to programs) | approx (slot table optional; default flatten) | approx (`FE 14` slots; writer mode opt-in) | the same program number means a different instrument across banks |
| percussion `0xAE`/`0xAF` + kit | approx: bake drums as `A1` programs (also `0xEC` kit) | approx: bake as programs (`FE 04` kit not composed) | approx: bake as programs | kit identity (per-key sample/pitch) is lost, audibly correct |
| noise `0xB4`–`0xB7` | direct `0xAC` + `0xC4`/`0xC5` | direct (identity) | direct (identity) | never used by this corpus |
| global transpose `0xA4`/`0xA5` | approx `0xC0`/`0xC1` | approx | approx | never used by this corpus |
| master volume `0xA6`/`0xA7` | cannot carry (song-level) | cannot carry | cannot carry | never used by this corpus |
| `0xB8` SEVOLPAN | report only | report only | report only | game-side sequence/SE manager call |
| bank load/stop/jump `0x9C`–`0x9E` | report only | report only | report only | game-side module; loaded banks are flattened anyway |
| explicit key-on/off `0xB2`/`0xB3` | cannot carry | cannot carry | cannot carry | no AKAO manual-gate command |
| explicit voice `0xAA` | cannot carry | cannot carry | cannot carry | the model's tracks are not voices |
| `0xA9`/`0xAD` (no consumer) | report only | report only | report only | written to fields nothing reads [U] |
| position `0xF9`, rate `0xFD`, stop-gate `0xFF` | timing/markers or report | same | same | F9 = bar/beat marker |

### 11.1 The plain answer

* **Free** (identity or a pure unit rename, no writer change): octave/key, velocity (baked),
  channel volume, expression/volume slide at the same unit, pan, pan slide, reverb send, tempo
  (after the divisor rescale that already exists), time signature, loop start/end, program change,
  noise. These are the bulk of the corpus: volume 3,999 + pan 2,307 + reverb 928 + loops 37,702 +
  tempo 541 events.
* **Lossy but carried** (needs an importer-side conversion, no new target command): the three LFO
  families (rate/depth/form units, the depth ramp, the unresolved rate law), pitch bend
(1/32-semitone quantisation), key-slide (semitone-linear rather than PITCH-register-linear steps), ADSR field re-encode, tempo slide,
  loop break, drum bake, bank flatten. Each must be counted and named in the import report; the
  numbers are tiny except the LFOs (pitch LFO 232 + pan LFO 115 + volume LFO 30 events) and ADSR
  (1,044).
* **Cannot be carried**: the container's reverb preset (target container decides), the game-side
  ops, explicit key-on/off and voice assignment, song master volume. Every one of these is either
  unused by the 46-song corpus (`0xA6/A7`, `0xB2/B3`, `0xAA`, `0x9C`–`0x9E`) or has no audible
  music meaning (`0xB8`).
* **Which target should be the default for XG: FF9 (VERSION_3_2).** It is the only target that
  (a) keeps all 46 songs' 7–25 tracks (the model's 32-track dynamic ceiling; FF7's 24 clips the
  two 25-track songs), (b) has the real slur-off `0xCD` (FF8's is a no-op), (c) has the `FE` space
  for tempo/reverb/drums and the 16-slot instrument bank that a bank-aware conversion wants, and
  (d) has the most complete writer and oracle path in the tree (docs/107 §6.4). The cost is the
  documented **export-base capability rule** (docs/109 §8–§9): an FF9 document's pruned text may
  not carry the `A4`/`CC`/`CD`/ADSR commands or LFO forms a converted song needs, so the exporter
  must translate/drop/refuse by name and suggest a broad base (`416 Final Battle`). FF7 is the
  fallback for a static target and for parity with the existing FF7 model; a 25-track song must
  report the merge.

---

## 12. Effect-lane and typed-node plan

### 12.1 The rule this section applies

The rack has three fixed tabs (Main, Tempo, Markers) plus **one tab per `edit::EffectKind` the
selected track touches** (`core/include/akseq/edit/effect_lanes.h`, `effectRack`); each tab draws
the model opcodes its `EffectKind` reads and exposes **typed nodes** (`effect_nodes.h`/`.cpp`) with
a name, an explanation, a value range and a per-kind export sentence, in **en + ja**
(docs/114 §2, docs/115 §3). The question here is not "is there a command" but "for every SMD
control that reaches the model, which of the three cases is it":

* **(a)** already represented by an existing lane/tab and typed node(s);
* **(b)** needs new typed nodes on an existing tab;
* **(c)** needs a new `EffectKind` tab/lane.

### 12.2 Classification of every SMD control

| SMD control (§7) | model carrier after import | case | detail |
|---|---|---|---|
| channel volume `0xE0`/`0xE1` | `0xA3`/`0xA8` | **a** | Volume tab's level nodes (docs/91); E1 relative becomes an absolute set in the model |
| volume slide `0xE2`, ramp `0xF8` | `0xA9` | **a** | Volume tab's typed level/ramp nodes (docs/91/93) |
| tremolo `0xE3`–`0xE7` | `0xB8`/`0xB9`/`0xBA` | **a** | Tremolo tab's arm/depth/off nodes (docs/93, docs/114 §2) |
| vibrato `0xD7`–`0xD9` | `0xB4`/`0xB5`/`0xB6` | **a** | Vibrato tab's arm/depth/off nodes |
| LFO depth envelope (the per-frame depth ramp) | chained `0xDD`/`0xDE`/`0xDF` depth slides | **b** | `0xDD`/`0xDE` already have `VibratoSlide`/`TremoloSlide` nodes; **`0xDF` (pan-LFO depth slide) has no node** → add `PanLfoSlide` on the Pan tab (operands length, target; `rampEnd` start/landing pair; 0..127 range; law "measured"). Also a one-line explanation on all three slides that an XG source may emit several to approximate a linear depth envelope |
| pan `0xE8`/`0xE9`, pan slide `0xEA` | `0xAA`/`0xAB` | **a** | Pan tab set/ramp nodes |
| pan LFO `0xEB`–`0xEF` | `0xBC`/`0xBD`/`0xBE` | **a** | Pan tab's PanLfoArm/Depth/Off nodes (docs/115 §1 — the tab carries the LFO) |
| pitch bend state `0xD0`–`0xD3` | `0xC0`/`0xC1` + `0xD8`/`0xD9` | **b** | no node reads transpose or tuning today (docs/114 rank-2 MISS). Add four Pitch-tab nodes: `TransposeSet` (`0xC0`, s8 semitones), `TransposeAdd` (`0xC1`), `TuningSet` (`0xD8`, multiplier amount/128), `TuningAdd` (`0xD9`); explanation states "a persistent offset, applies at the next note", law "measured multiplier", and an export sentence naming the target's tuning law difference. This also closes docs/114's standing rank-2 recommendation for all drivers, not just XG |
| portamento `0xD4`, key-slide `0xD6` | `0xA4` (+`0xDA`/`0xDB`) | **a** | PitchWheel tab's PitchSlide/Portamento nodes (docs/114 §2) |
| ADSR overrides `0xC0`–`0xCA` | `0xAD`–`0xB3`, `0xB7`/`0xBB`/`0xBF` | **a** | the ADSR tab's ten typed nodes (docs/115 §3); C2→AttackRate, C4→SustainRate, C5→ReleaseRate, C9→AttackMode, CA→ReleaseMode, C0→Reset; `0xC1`/`0xC6`/`0xC7` are never used by the corpus → report/drop, no node |
| reverb send `0xBA`/`0xBB` | `0xC2`/`0xC3` | **a** | Reverb/Echo tab is the per-track ON/OFF switch (docs/92 §2/§4) |
| slur `0xB0`/`0xB1` | `0xCC`/`0xCD` | **a** | Slur tab switch |
| tempo `0xA0`, tempo slide `0xA2` | `0xE8`/`0xE9` | **a** | Tempo tab's map (the slide is not drawn — an existing limitation, docs/114 §2) |
| time signature `0x97` | `0xFD`/`FE 15` | n/e | timing, not a per-track audio effect |
| program `0xAC`, bank `0xFE`/`0xFC` | flattened `0xA1` program map (+ import metadata for bank identity) | n/e | instrument data, not an effect; the instrument tab lists the flattened programs. The bank identity is carried in the import report and, later, by a bank-slot writer mode (`FE 14`) — not a lane |
| percussion `0xAE`/`0xAF` | drums baked as `A1` programs (CueKind::Drum) | n/e | instrument selection (docs/114 §5's rule); the kit itself is reported |
| noise `0xB4`–`0xB7` | `0xAC` clock + `0xC4`/`0xC5` | **a** (+ optional b) | Noise tab switch exists; a clock-value typed node would be the docs/114 rank-5 nice-to-have, recommended but not required for XG |
| position `0xF9` | Sequence markers | n/e | Markers tab already draws them |
| `0xB8`, `0x9C`–`0x9E`, `0xB2`/`0xB3`, `0xAA`, `0xA9`, `0xAD`, `0xA6`/`0xA7`, `0xFD`, `0xFF` | none | **report/drop** | game-side / voice / key-gate / no-consumer / unused controls; see §12.4 |

### 12.3 New node registry rows (the only UI work)

| node kind | tab | model op | operands | value range | law status | explanation shape (en) | locale keys |
|---|---|---|---|---|---|---|---|
| `PanLfoSlide` | Pan | `0xDF` | length, target; `rampEnd` | 0..127 | measured rate/depth; **an XG import may emit a chain of these to approximate the source's depth envelope** | "Pan LFO depth slide: ramps the pan LFO's depth over N ticks toward T. A Xenogears import writes one or more of these to carry the source's LFO depth envelope." | `effect.node.panLfoSlide` / `.desc`, ja equivalents |
| `TransposeSet` | Pitch | `0xC0` | s8 semitones | −128..127 | measured (state, applies at next note) | "Transpose: a persistent pitch offset; the next note and every following note play this many semitones away. Xenogears' pitch bend `0xD0`–`0xD3` converts to this plus a tuning residual." | `effect.node.transposeSet` / `.desc` |
| `TransposeAdd` | Pitch | `0xC1` | s8 | −128..127 | measured | relative form of the same | `effect.node.transposeAdd` |
| `TuningSet` | Pitch | `0xD8` | u8 multiplier | 0..255 | measured multiplier `amount/128`, **not cents** | "Fine tuning: a playback-rate multiplier (not cents). The target driver's own tuning law differs — the export sentence says so." | `effect.node.tuningSet` |
| `TuningAdd` | Pitch | `0xD9` | u8 | −128..127 | measured | relative form | `effect.node.tuningAdd` |

No new `EffectKind` and no new tab: every audio-effective, per-track, time-varying SMD family maps
onto an existing kind (Volume, Pan, VibratoDepth, TremoloDepth, ReverbDepth, Adsr, Slur,
PitchWheel, Noise), and the bend/tuning pair is exactly the Pitch-tab annotation docs/114 §6
already recommended. **Case (c) count: 0.**

### 12.4 Reported rather than modelled (diagnostic text)

Each line is emitted once per song with its count, never silently:

* `B8 SEVOLPAN`: *"N sequence-manager calls dropped: the Xenogears driver hands these to the game's
  SE/sequence module, which the model has no representation for."*
* `9C/9D/9E bank load/stop/jump`: *"N game-side bank operations dropped; the banks they load are
  already flattened into this song's programs."*
* `B2/B3 key on/off`, `AA voice`: *"N manual voice-gate events dropped: the model's tracks are not
  SPU voices."*
* `A9`/`AD`: *"N writes to driver fields with no consumer in the driver were dropped (unidentified)."*
* `A6/A7 master volume`: *"song master volume is not representable in the target model."*
* `C1/C6/C7`: *"N ADSR byte/word forms outside the model's field commands dropped."*
* `9A loop break`: *"N loop breaks approximated as break-on-Nth-repeat."*
* `percussion`: *"drum mode baked as programs; the kit's per-key identity is not carried."*
* `bank select`: *"N bank changes folded into a flat program map; the two-bank identity is kept in
  the report only (a later slot-table writer can restore it)."*
* `LFO fixed-waveform ops (0xD8/0xEC/0xE4)`: *"the driver's waveform function is absent from every
  PSF image; converted with the nearest measured waveform class."*

### 12.5 Sequencing (the doc's required order)

**input decode → model events → Player support → effect lanes/nodes/tabs + locale + tests →
output mapping.** Concretely: (1) the SMD/WDS decoder emits AKAO-shaped events (the conversion is
the importer's job, docs/107's precedent); (2) the Player needs **no new cue kinds**: every opcode
used is already implemented (`A3/A8/A9/AA/AB/B4/B5/B6/B8/B9/BA/BC/BD/BE/AD–B3/B7/BB/BF/C0/C1/
C2/C3/CC/CD/D8/D9/E8/E9/C8/C9/CA/F1/FD`); (3) the UI work is only the five node kinds of §12.3
plus their explanations and en+ja strings; (4) the output side is §11/§14. Anything that lands in
the model without a row in §12.2 would be an incomplete deliverable — there is no such case here.

### 12.6 Verification and screenshot plan for the lane work

* `tests/effect_nodes.cpp`: five new registry rows resolve in **en and ja**, carry the right
  opcodes/operands/ranges/law badge/citation, and their export sentences name the target law
  difference (tuning) / the depth-envelope approximation (pan-LFO slide).
* `tests/volume_lane.cpp`: the Pan page shows a `PanLfoSlide` node for a track whose stream has
  `0xDF`, and the tab still appears for a pan-LFO-only track (docs/115 §1's rule).
* `--selftest-ui` on an XG-imported song: durable lines `effect rack xg: pitch nodes=N
  (transpose/tuning)` and `effect rack xg: pan lfo slide nodes=N`, printing "not measured" when
  the selected track carries none.
* Screenshots looked at (AGENTS §6): the Pitch tab with a bend-converted track (the four nodes),
  and the Pan tab with the depth-slide chain; zoom in/out to confirm the nodes are inside the
  measured band. The check must fail if the node kind is unregistered (a page that shows a blank
  band is the exact defect docs/115 §1.1 records).

---

## 13. Named limits and open questions

| # | question / limit | evidence | what would settle it |
|---|---|---|---|
| U-1 | **The two fixed-waveform LFO commands (`0xD8`, `0xEC`, `0xE4`) call functions `0x8004F2A0`/`0x8004F240` that are zero-filled in all 46 PSF images.** Their waveform law is not derivable from this corpus. | §6.2, §7.12 [C]/[U] | a RAM dump from a running game, or another driver revision with the functions resident |
| U-2 | **LFO rate law.** Tremolo fits `rate = 120/P Hz`; pan LFO (207: 2.1 Hz for `ec 16 3C 00`) and vibrato (105: ≈4.8 Hz where 120/P predicts ~10) do not. | §7 [M]/[U] | a dedicated 5–10 s synthetic sweep of `E4`/`D8`/`EC` rate operands at several periods, with the depth envelope settled first |
| U-3 | **`0xD6` key-slide duration/step law.** **CLOSED 2026-12-18 (docs/243):** operand = ticks; note handler starts at the previous key and steps `(new-old)/ticks`; importer emits `0xC0` + `0xA4`. | §7.5 [M] | — |
| U-4 | **`0xC9`/`0xCA` musical meaning** (the two "mode" ADSR operations) — register deltas are exact; which envelope parameter they name is inferred. | §7.6 [M]/[U] | the same trace against an instrument whose envelope fields are all distinct |
| U-5 | **The musical tempo constant.** **CLOSED 2026-12-18 (docs/243):** oracle onset slopes give `C = 45212.5`, `BPM = 1.21923·t`. VGMTrans's `1.1743·t` is ~3.7% low. | §7.8 [M] | — |
| U-6 | **Percussion table → drum mapping.** **CLOSED 2026-11-13** (selector) and **2026-12-18** (field order): the loader (`0x8003B0AC`) writes `runtime_table[record.note]` and the note-on (`0x8003CC84`) indexes it with the note's KEY; the "status byte" claim in §7.10 was a zeroed-slot misread. The note-on reads record bytes 1/2/4 as instrument/pitch/pan (record+4 -> T+0x74); record+3 is unread, and velocity stays the note status byte at T+0x76. A missing key reads the zeroed entry: bank program 0 / pitch 0 / pan 0, status velocity. | §6.3, §7.10, docs/242 [M] | — |
| U-7 | **`0xA9 SET62` and `0xAD DETUNE`** write track bytes with no consumer found in the driver region; `0xB8` writes sequence bytes then calls the game's SE manager. | §6.2 [C]/[U] | a wider xref search (the game-side module is not in the PSF image) |
| U-8 | **Loop-replay convention.** Our decoder stops at the first infinite-loop wrap; VGMTrans emits one more iteration (10 songs differ in total count, all tails; every onset matches). 202 track 1 goes one short repeat *further* than VGMTrans. | §9 [M] | one synthetic infinite-loop probe traced through the real driver to a stop, defining the model's unroll rule |
| U-9 | **Two songs have 25 tracks and the SPU has 24 voices.** How the driver maps 25 track structs onto voices (voice number = track index in `0xAA`/allocator path) is not fully traced; the model does not need it, bit-exact voice assignment would. | §4, §8 [M]/[U] | the allocator path `0x8003EF04` traced with a 25-track synthetic song |
| U-10 | **SMD header fields `+0x18`/`+0x1A`** (vary 0x12..0x4C and 0x1404..0x3C04) are unidentified; `+0x04` too. | §3 [M] | the bank-attach function `0x8003B644` read end-to-end against the header |
| U-11 | **The PSF1 `0x0C` CRC is enforced.** Any patched/edited XG image must recompute `crc32(compressed program)`; a writer that forgets it produces a file the player refuses. | §2 [M] | — (recorded as a hard requirement) |
| U-12 | **The bank identity is not representable in FF7's model.** A faithful FF7 export flattens `(bank, program)` to programs; the report keeps the identity. | §11 [D] | the model's future bank-slot extension (`FE 14`) + writer mode |
| U-13 | **Reverb preset is container data.** The driver's 32-word preset is captured but not carriable; the target container's preset is heard instead. | §7.7 [M]/[D] | an output driver that writes the captured preset into its own container |

---

## 14. Implementation plan and estimate

Six increments, in the order §12.5 requires; each ends green on the project bar (zero warnings,
every `ctest` listed by `ctest -N`, every `--selftest-*` 0, `--ui-strings` en+ja). Scope is sized
against the PSX non-AKAO round (docs/107), which is the closest precedent: two format decoders,
four plugin adapters, a bank builder, ~12 tests and an oracle tool.

| # | increment | files / work | size |
|---|---|---|---|
| 1 | **SMD/WDS format layer** — PSF1→EXE→text image, SMD header/tracks, 128-entry dispatch decode with the §6.2 widths, WDS header/record/sample decode, percussion table, bounded loop unroller with report | `core/include/akseq/codec/smd/smd_format.h`, `smd_import.h`; `core/src/codec/smd/smd_format.cpp`, `smd_import.cpp`; `tests/smd_format.cpp` (fixture-free synthetic + 46-file census) | ~2,200 lines + 1,500 test |
| 2 | **`xgpsx` input driver** — structural detection (§10.1), catalogue row + `SquareSmdWds` source version + profile + own `xgpsx` playback target (docs/243), shell open/preview path, `psfinfo --xg-import/--xg-render`, `--selftest-xg` | `core/src/codec/smd/smd_convert.cpp`; `core/src/driver/builtin_inputs.cpp`; `config/driver.h`, `config/instrument_standard.cpp`; `ui/shell.cpp`; `tools/psfinfo/main.cpp`; `tests/plugin_registry.cpp` additions | ~700 lines + 400 test |
| 3 | **Effect conversion + diagnostics** — §7 laws → AKAO ops (volume/pan pitches/LFOs/ADSR/reverb/slur/tempo/timesig/loops/drums/bank flatten), velocity bake, 60 Hz-frame→tick conversion, the §12.4 reports | `core/src/codec/smd/smd_effects.cpp`; `tests/smd_import.cpp` (per-law constants from §7, the corpus census, the VGMTrans onset oracle) | ~1,400 lines + 1,200 test |
| 4 | **Effect lanes/nodes** — the five typed node kinds (§12.3), their registry rows, explanations, en+ja strings, Pan-page/Pitch-page wiring, export sentences | `core/include/akseq/edit/effect_nodes.h`, `core/src/edit/effect_nodes.cpp`, `core/src/edit/effect_lanes.cpp`; `ui/effect_rack_view.cpp` (no new tab); `locales/en.txt`, `locales/ja.txt`; `tests/effect_nodes.cpp`, `tests/volume_lane.cpp`; `--selftest-ui` lines + screenshots | ~500 lines + 400 test |
| 5 | **Output mapping/verification** — FF9 writer checks: tempo rescale (already in `mapEffects`), bank flatten, drum bake, LFO form class translation + the FF9 base-capability rule (docs/109 §9), FF7 fallback with the 24-track diagnostic; the FF9 round-trip test on converted XG songs | `core/src/codec/akao/akao_effect_map.cpp` (only if a gap appears), `core/src/driver/builtin_outputs.cpp`; `tests/psx_to_ff9_conversion.cpp`-style `tests/xg_to_ff9.cpp` | ~300 lines + 600 test |
| 6 | **Oracle & end-to-end** — the VGMTrans note cross-check as a test (all 46, skipped without the CLI), a PSF-SPU-Player trace comparison for a converted FF9 export over a broad base, and the app-level `--selftest-xg` chain (open → decode counts → play → export → re-import) | `tools/check_xg_oracle.py`, `tests/xg_import.cpp`, `tests/gate_xg_oracle.cpp` | ~400 lines |

**Estimate: ~5,500 lines including tests, six commits, 3–4 focused rounds.** No new `EffectKind`
tab, no new Player cue kind: the model and Player already speak every opcode the conversion emits
(the two additions are node kinds and one import-time flattening policy). The unknown that can
still move the estimate is the LFO rate law (U-2): if it cannot be resolved, the worst case is a
constant-depth approximation with a named diagnostic, which is already the planned fallback.

---

## 15. Provenance and reproduction

All commands run from `C:\AI_Work\Akao_Sequencer` on 2026-10-21 (03:00–04:00 Pacific); probes are
untracked under `scratch/smdwds/`. Every external binary was MOTW-checked with
`Get-Item <exe> -Stream Zone.Identifier` immediately before launch; no windowed program, emulator or
`.cmd` was used. (Mesen is not used at all in this round.)

```powershell
# ---- container + SMD + WDS recon (writes scratch/smdwds/container_recon.json)
python scratch\smdwds\probe_container.py

# ---- decoder + corpus census (executed events, real semantics; census_final.json)
python scratch\smdwds\smd_parse.py --census --json scratch\smdwds\census\census_final.json
python scratch\smdwds\smd_parse.py "XGPSX\103 Bonds of Sea and Fire.psf" --events      # one song

# ---- driver disassembly (text mapped at 0x80010000; [count] [at-vma])
build-ui\tools\psfinfo.exe --mips "XGPSX\103 Bonds of Sea and Fire.psf" 520000 > scratch\smdwds\xg103_disasm.txt

# ---- VGMTrans note oracle: export all 46, then compare (writes vgmtrans_compare.json)
Get-Item scratch\vgmtrans-build\src\ui\cli\Release\vgmtrans-cli.exe -Stream Zone.Identifier
# (per song) vgmtrans-cli.exe "XGPSX\<song>.psf" -o scratch\smdwds\census\vgmtrans\<id>
python scratch\smdwds\compare_all_vgmtrans.py

# ---- PSF-SPU-Player oracle: raw tracer, then the MCP path the user asked for
Get-Item C:\AI_Work\PSF-SPU-Player\source\build\mingw32-release\psf_spu_trace.exe -Stream Zone.Identifier
C:\AI_Work\PSF-SPU-Player\source\build\mingw32-release\psf_spu_trace.exe "XGPSX\103 Bonds of Sea and Fire.psf" scratch\smdwds\effects\raw\xg103_4s.jsonl 4
$env:AKSEQ_FF7PSF  = "C:\AI_Work\Akao_Sequencer\XGPSX"
$env:AKSEQ_SPU_CACHE = "C:\AI_Work\Akao_Sequencer\scratch\verify\psf-cache"
python tools\psf_mcp_client.py --song "C:\AI_Work\Akao_Sequencer\XGPSX\103 Bonds of Sea and Fire.psf" --summary
python tools\psf_mcp_client.py --song "121 Singing of the Gentle Wind.psf" --all --seconds 6

# ---- measured effect laws: synthetic-sequence PSFs + differential operand sweeps
#   (psfpatch.py MUST rewrite header 0x0C = crc32(compressed program) or the player refuses the file)
python scratch\smdwds\effects\scripts\roundtrip.py          # 1063/1063 identical register writes = PASS
python scratch\smdwds\effects\scripts\measure_batch.py      # volume/pan/velocity sweeps
python scratch\smdwds\effects\scripts\measure_batch2.py     # LFOs, ADSR, tempo, slides, slur, loops

# ---- 8Cetra's own MCP: what the product does with an XG document
python tools\akseq_mcp_client.py --exe build-ui\ui\akseq-qt.exe --call akseq_decode ^
  --args '{"path":"C:\\AI_Work\\Akao_Sequencer\\XGPSX\\103 Bonds of Sea and Fire.psf"}'
#   -> FAIL: akseq_decode: {"error":"decode failed: no AKAO sequence header found in the image"}
```

The per-workstream artefacts (each with its own commands and trace files) are:
`scratch/smdwds/opcodes/` (`opcode_table.md` 85 KB, `.json`, `widths.json`, `disasm/`, `census.py`),
`scratch/smdwds/wds/` (`findings.md`, `wds_banks.json`, `percussion.json`, `probe_wds.py`),
`scratch/smdwds/effects/` (`findings.md`, `summary.json`, `traces/`, `results/`, `scripts/`), and
`scratch/smdwds/census/` (the census, the VGMTrans exports and the comparison). None of them is
committed.

**Independent checks that the claims are not self-confirming:** the corpus census was produced by one
decoder and validated against VGMTrans's own scanner over the whole set (§9); the operand-width table
was validated by walking every track's declared span (892/892 exact, §6); the ADSR field order was
confirmed against the driver and against VGMTrans's SF2 export (§6.3); the sample loop/address rules
were confirmed against traced SPU register states (27/27 looped voices); and the PSF round-trip proof
guarantees every measured law is attributable to the patched operand [M].

## 16. Out of scope: Chrono Cross (CCPSX)

Chrono Cross is AKAO VERSION_3_2 and already partly imports through the FF9 reader. Known gaps for a
later small round (recorded, not worked): 66/68 import; `120 Dream's Creation` and `309 Tower of Stars`
are AKAO but have `instrRel = drumRel = 0` header variants our `looksLikeFf9Image` rejects (VGMTrans
reads them as Akao Seq 11/37); 32-track songs are cut to 24 channels (79 source tracks dropped
corpus-wide); the CC-only `FE 0x13` is currently treated as an end alias by our decoder (occurs in
114/119/302) and `FC 0x0B` differs in CC.

## 17. Final Fantasy Tactics: the `dwds` bank variant (implemented 2026-11-30)

**In this tree at `FFTPSX/`: 99 songs + one shared `Final Fantasy Tactics.psflib`.** Each song PSF is a
miniPSF whose PS-X EXE text starts at VMA `0x80100000` with `smds` at its first byte (the exact VMA the
XG decoder's measured `kSmdExpectedVma` already names); the driver and the sample bank live in the
psflib, which the PSF loader already flattens. **The sequence side is the XG grammar unchanged:** all 99
headers parse, and all **1,754/1,754 tracks** walk to their terminating `0x90` with the existing operand
width table (60,057 notes, zero desyncs), and every song's percussion count is 0.

The one variant is the bank: FFT's **`dwds`** (VGMTrans `WdsInstrSet::VERSION_DWDS`, `FFTInstr.cpp`).
It has the same 0x30-byte header and header-size rule and the same 0x10-byte instrument records, but:

* `ptBody`/`ptLoop` are **byte offsets**, not 8-byte units (XG's `wds ` multiplies by 8);
* the envelope is **six individual bytes** at +0x08..+0x0D — `Ar, Dr, Sr, Rr, Sl, Am` — not the packed
  rate/mode words;
* the signature is `dwds`, and the bank id is 0 (one 176-instrument bank; the SMD's associated bank is 0).

The decoder accepts both signatures, sets the bank flavor from the signature, uses the byte-offset rule
for `dwds`, composes `ADSR1/2` from the six bytes, and reports the family as `fftpsx` (Xenogears remains
`xgpsx`). `0xAC` indexes the single bank **directly** (FFT has no `0xFE` bank select); an operand past the
176-record bank (the 255 case, 1,267 uses corpus-wide) is ignored rather than clamped onto the last
record. Two songs are pinned in `tests/xg_import.cpp` (105 Character Making, 128 Decisive Battle); the
rest of the 99-song corpus is not gated yet.

**Measured facts this section adds:** all 99 songs' SMD headers parse (track counts 15–23); 60,057 notes
in a single linear pass; all 176 `dwds` record offsets are 16-byte aligned and below the 480 KiB
collection; no song carries a percussion table, so no kit port was needed. The driver at
`0x80028B0C` carries the same 128-entry dispatch-table shape as XG's `0x80050624` (same alias groups, 62
of 128 handlers at the same relative offset), which is why the XG-measured sequence semantics carry.
