# AKAO SNES V3 (Final Fantasy V, Japan 1.0) — verified driver reference

**Status: every claim below was read out of the FF5 driver's own bytes.** This is the V3 twin of
`docs/24-ff4-snes-akao-reference.md` (V1/FF4) and is written so that a reader holding docs/24 can see
exactly where FF5 differs. Evidence tags follow docs/24: **[V]** verified against an independent
source, **[D]** driver-read (an ARAM address is given and the bytes are in the listing), **[C]**
code-read (the instruction sequence is quoted but the law is an interpretation), **[U]** unverified.

Probes: `scratch/ff5/driver/spc700dis.py` (disassembler), `walk.py` (recursive walk + listing),
`handlers.py`, `dspregs.py`, `dsp.py`, `zeropage.py`, `ff5_image.py`, `find_dispatch.py`, `xref.py`,
`tables.py`, `dump.py`. Listing: `scratch/ff5/driver/ff5_driver.asm`.

---

## 0. THE INPUT, AND HOW THE DECODE WAS VALIDATED

### 0.1 Which bytes

| what | value |
|---|---|
| snapshots | `FF5SNES/*.spc`, 68 files |
| ARAM | file offset `0x100`, length `0x10000` |
| DSP register file | file offset `0x10100`, length `0x80` |
| SPC header | v0.30: `0x21/0x22/0x23 = 0x1A`, `0x24 = 0x1E`, **PC at `0x25` (LE16)**, A `0x27`, X `0x28`, Y `0x29`, PSW `0x2A`, SP `0x2B`, title at `0x2E` (32 B). `[D]` measured on the corpus |
| ROM | `FF5SNES/Final Fantasy V (Japan).sfc`, 2,097,152 bytes, **no copier header**. sha1 `e937b54fff99838e2e853697e4f559359aa91fd6`, crc32 `0x57ddf14c`, internal title `FINAL FANTASY 5` at file `0xFFC0`. `[D]` |
| driver copy in ROM | **file offset = `0x4044F` + ARAM address**, valid for ARAM `$0000`–`$18FF`. (Call `0x4044F` the *base*: ARAM `$0200` is at file `0x4064F`.) `[D]` measured with 1 occurrence of page `$02`, `$03`, `$10` |

**The driver region is ARAM `$0200`–`$18FF`, not `$0200`–`$30FF`.** Measured: pages `$02`–`$18` are
byte-identical across all 68 snapshots; page `$19` differs in exactly one file
(`ff6FierceBattle_ff5.spc`, whose `$19` page is song data); pages `$1A` upward differ per song. `[D]`
So `$1900`+ is per-song data, and `$0200`–`$18FF` is code plus static tables. **Note this corrects the
brief's "$02–$30 identical".**

`ff6FierceBattle_ff5.spc` carries the *FF5* driver: pages `$02`–`$18` are byte-identical to every other
snapshot. It is an FF5-driver arrangement of the FF6 battle theme, not an FF6 driver. `[D]`

### 0.2 Why the disassembler can be trusted, and the three bugs it had

`spc700dis.py` holds a hand-written 256-entry opcode table. It is checked by
`validate_against_mesen()`, which **re-derives an instruction-length table from Mesen2's own source**
(`Spc.Instructions.cpp`): for each `case 0xNN:` it takes the operand bytes consumed by the `Addr_*()`
helper plus every `ReadOperandByte()` in the operation function that case calls. All **256/256 lengths
agree**. `[V]` verifier then null-tested it by corrupting the OPCODES table in memory one opcode at a
time and re-running the validator: **15/15 corruptions detected**, baseline restored to `ok=True` —
so the check is not vacuous. `[V]`

**And a second-order lesson, because the first version of this paragraph was too generous to itself.**
That 15/15 test picked 15 opcodes, and *none of them was template-derived*. The 32 `BBS`/`BBC`
opcodes — the ones the validator had actually been blind to — would have passed the null test too.
So the rule is not just "null-test your validator" but **"null-test its coverage"**: a check can be
non-vacuous on the cases it examines and still not examine the case that is broken. `[V]` verifier is
re-running the test with template-derived opcodes included; the result is not yet in this document.

Three real bugs were found and fixed *because of* these checks. They are recorded because each is a
trap that looks plausible:

| # | the bug | how it was caught | what it would have done |
|---|---|---|---|
| 1 | `$D9` decoded as `MOV !abs+Y,X` (3 bytes) | Mesen cross-check: Mesen has `case 0xD9: Addr_DirIdxY(); STX();` → `MOV dp+Y,X`, 2 bytes | every byte after the first `$D9` in the driver mis-decoded |
| 2 | `BBS`/`BBC` (all 16+16 opcodes) listed as 2 bytes | Mesen cross-check — **but only after the validator was itself fixed**: Mesen's are templates (`BBS<0>()`) and the call regex `\w+\(\)` missed them, so the first run reported `ok=True` on a wrong table | 32 opcodes wrong by one byte |
| 3 | `MOV dp,#imm` (`$8F`) and `op dp,#imm` (`$18`,`$38`,…) rendered with the operands swapped; `CMP X,#imm` / `CMP Y,#imm` rendered as `MOV` | reading the code: `8F 00 35` must be `MOV $35,#$00` (it zeroes the high byte of a quotient) and `8F 80 BF` must be `MOV $BF,#$80` (a bitmask that is then `LSR`-ed) | lengths were right, but every operand order was wrong — a decode that reads plausibly and is wrong |

**A tiling/gap check is NOT evidence that an opcode table is correct.** The walk below reports a
contiguous tiling of `$0200`–`$181A`, and that is a *necessary but weak* condition: the SPC700 has no
illegal opcodes, so a wrong length still decodes as *something*. Treat the Mesen agreement and the
corruption null test as the evidence, and the tiling as a consistency check only.

**Keep that distinction when reading §0.3.1.** The linear-tiling-equals-walk result there is genuinely
strong, but it is strong about a *different* question: *given* a correct opcode table, it proves the
region has no interleaved data. It is not evidence that the table is correct — a uniformly wrong table
would tile just as cleanly. The table's evidence is §0.2; the region's structure is §0.3.1.

### 0.3 The recursive walk

`walk.py` starts from the driver's reset entry `$0200` (`CLRP; DI; MOV X,#$FF; MOV SP,X` — it clears
ARAM, sets up the DSP, then runs): the 61/68 snapshot PCs, the 46 sequence-command handlers, the 8
CPU-command handlers, and the 32-entry table at `$18B5`. It follows every relative branch, `CALL`,
`JMP`, `PCALL`, `CBNE`, `DBNZ`, `BBS`, `BBC`.

```
recursive walk from 70 roots
  instructions : 2695
  code bytes   : 5659
  code ranges  : $0200-$181A
  gaps in $0200-$18FF: $181B-$18FF
  unresolved targets: 0
  branch targets NOT on an instruction boundary: 0
```

**The entire code region decodes as ONE contiguous run with no gaps and no unresolved branch
targets.** The only unreached bytes are `$181B`–`$18FF`, which is exactly the four static tables
(§1). That is a good completeness result: a wrong length anywhere would have left a fragment stranded.

#### 0.3.1 Three independent decoders agree byte-for-byte, and the region is provably hole-free

`[V]` This is the strongest evidence in the document, and it is worth being precise about *what* it
proves, because the two halves are different claims.

1. **My recursive walk** (70 roots, following every branch, `CALL`, `JMP`, `PCALL`, `CBNE`, `DBNZ`,
   `BBS`, `BBC`) → 2695 instructions over `$0200`–`$181A`, 0 unresolved targets.
2. **A plain LINEAR tiling of `$0200`–`$181A`** — no roots, no control flow, just decode from the
   start — lands on **exactly the same instruction set**, ending precisely at `$181B`.
3. **verifier's decoder**, written independently from two published ISA listings without reading my
   code, produces the **identical SHA-256**.

```
instructions 2695 · code bytes 5659 · linear tiling ends exactly at $181B
SHA-256 (all three) : 78937cbeb535d6eae45aba3b51550004d748ad073111286983621194087700e5
```

The two halves prove different things, and together they are stronger than either alone: **the walk
proves every instruction is reachable; the linear tiling proves there is nothing between them.** A
region that is both fully tiled and fully reachable has **no interleaved data and no hidden holes** —
so `$0200`–`$181A` is code, end to end, and the region ends exactly where the static tables begin.
The agreement is over `(start, length, bytes)` per instruction, not over a count, which is the only
form that can catch a *split* difference — a count can agree while the boundaries differ, and that is
precisely the class of bug listed in §0.2.

A linear tiling matching a 70-root walk also retro-explains the six "gaps" an earlier naive walk
reported: they were never holes in the code, they were code reachable only through the
push-hi/push-lo-then-`RET` dispatchers (§1), which no recursive walk can follow by branch-following.

**Reproduce it in one command, and compare hashes rather than counts:**

```
> python scratch\ff5\driver\walk.py --verify
FF5 AKAO V3 driver decode -- verifiable summary
  source snapshot      : 101 Ahead on our Way.spc
  region               : $0200-$18FF
  roots                : 70
  instructions         : 2695
  code bytes           : 5659
  reached from         : $0200 to $181A
  gaps                 : $181B-$18FF
  unresolved targets   : 0
  handler table        : 46/46 in range
  DECODE SHA-256       : 78937cbeb535d6eae45aba3b51550004d748ad073111286983621194087700e5

  linear tiling of $0200-$181A:
    instructions       : 2695
    last instruction   : $181A (1 byte(s)), exclusive end $181B
    SHA-256            : 78937cbeb535d6eae45aba3b51550004d748ad073111286983621194087700e5
    same instruction set as the walk : True
    tiled with no gap and no remainder to $18FF: True
```

The hash covers every reached instruction as `addr(2) : length(1) : bytes`, addresses ascending, so
two independent decoders can be compared byte-for-byte instead of by instruction count — a count can
agree while the split differs. `[V]` verifier independently reproduced the pointer results, and their
separately written decoder produced this exact hash over the whole region.

---

## 1. THE DISPATCH MECHANISM — THE SAME SHAPE AS FF4, DIFFERENT ADDRESSES

FF5 uses **two parallel tables**, adjacent, exactly like FF4's `$17ED`/`$1849`: a handler-address
table ($182B) followed by an operand-length table ($1887). `[D]`

```
$181B  8 x u16    CPU-command jump table      (dispatched at $12DB on $F5 & 7)
$182B  46 x u16   sequence-command handlers   ($D2..$FF)
$1887  46 bytes   sequence-command operand counts
$18B5  32 x u16   voice-group dispatch table  (before the pitch table at $18F5)
```

### 1.1 The dispatch code, `$0588`

```
0588  A8 D2     SBC A,#$D2       ; A = cmd - $D2   (carry set by the caller at $061F/$03EA)
058A  1C        ASL A            ; *2, because the handler table is u16
058B  FD        MOV Y,A
058C  F6 2C 18  MOV A,$182C+Y    ; high byte of the handler  <- handler table
058F  2D        PUSH A
0590  F6 2B 18  MOV A,$182B+Y    ; low byte
0593  2D        PUSH A           ; stack top is now the handler -> the RET at $05A6 jumps to it
0594  DD        MOV A,Y
0595  5C        LSR A            ; back to cmd - $D2
0596  FD        MOV Y,A
0597  F6 87 18  MOV A,$1887+Y    ; operand count            <- length table
059A  F0 0A     BEQ $05A6        ; 0 operands -> return with A = 0
059C  E7 0C     MOV A,[$0C+X]    ; else fetch operand 1 from the track stream
059E  C4 04     MOV $04,A        ;   (also left in A)
05A0  BB 0C     INC $0C+X        ; advance the track pointer, 16-bit
05A2  D0 02     BNE $05A6
05A4  BB 0D     INC $0D+X
05A6  6F        RET
```

`$059C` is the operand-fetch entry point, and it is the direct analogue of FF4's `$0C85`. Note
`$0588` pushes the handler and *then falls into* `$059C`: the return at `$05A6` jumps to the handler,
with the first operand already in A.

**Two consequences that the handlers actually rely on, and which therefore confirm the decode:**

1. `$059C` also stores the fetched byte at `dp $04`. Handlers read `$04` for their last operand
   (`$0A27`'s `MOV Y,$04`, `$0A35`'s `MOV Y,$04`).
2. **When the operand count is 0 the dispatch returns with A = 0.** The "…Off" commands are literally
   the tail of the matching "…On" handler and depend on that zero: `$D7 VibratoOn` ends
   `… CALL $059C / $07C9: MOV $0121+X,A` and `$D8 VibratoOff` *is* `$07C9`. Same for `$D9/$DA` at
   `$07DF` and `$DB/$DC` at `$0834`. So the length table's zeroes and the handler table's shared
   addresses are mutually confirming. `[D]`

### 1.2 The handler table, `$182B` — all 46 entries resolve inside the driver

```
idx cmd  handler  len        idx cmd  handler  len        idx cmd  handler  len
  0 $D2  $06A2     1          16 $E2  $084E     0          32 $F2  $0A46     0
  1 $D3  $06AE     2          17 $E3  $0867     0          33 $F3  $065A     1
  2 $D4  $0730     1          18 $E4  $084A     1          34 $F4  $0667     2
  3 $D5  $073C     2          19 $E5  $0840     0          35 $F5  $06EA     1
  4 $D6  $0778     2          20 $E6  $0846     0          36 $F6  $06F7     2
  5 $D7  $07B7     3          21 $E7  $0787     1          37 $F7  $078B     2
  6 $D8  $07C9     0          22 $E8  $0783     1          38 $F8  $069F     1
  7 $D9  $07CD     3          23 $E9  $0A42     1          39 $F9  $09A8     3
  8 $DA  $07DF     0          24 $EA  $08F5     1          40 $FA  $0996     2
  9 $DB  $07E3     2          25 $EB  $091F     1          41 $FB  $0A27     2
 10 $DC  $0834     0          26 $EC  $094F     1          42 $FC  $0A46     0
 11 $DD  $08BE     1          27 $ED  $0962     1          43 $FD  $0A46     0
 12 $DE  $0877     0          28 $EE  $0974     1          44 $FE  $0A46     0
 13 $DF  $08A6     0          29 $EF  $0984     0          45 $FF  $0A46     0
 14 $E0  $08CC     0          30 $F0  $09CD     1
 15 $E1  $08E5     0          31 $F1  $09FD     0
```

### 1.3 The length table, `$1887` — an exact independent match

The 46 bytes at `$1887` are

```
01 02 01 02 02 03 00 03 00 02 00 01 00 00 00 00 00 00 01 00 00 01 01 01
01 01 01 01 01 00 01 00 00 01 02 01 02 02 01 03 02 02 00 00 00 00
```

A search of ARAM `$0200`–`$30FF` for VGMTrans' `FF5_VCMD_LEN_TABLE`
(`AkaoSnesScanner.cpp:436`) finds **exactly one hit, at `$1887`**. `[V]` That is an independent
implementation agreeing with the machine, not a citation — and it is the strongest single check on the
command set, because it pins all 46 operand widths at once.

### 1.4 What a wrong decode would have looked like

If `$0588` were not the dispatch, the table at `$182B` would not be 46 monotonically-plausible
pointers into code; if the stride were 4 instead of 2, most entries would land outside `$0200-$18FF`
(they do not: 46/46 land inside, and every one of those 46 addresses is reached by the walk and ends
at a `RET`); and if the index were not `cmd - $D2` the length table's zeros would not line up with the
shared handler addresses of §1.1. All three were checked.

---

## 2. THE COMMAND SET `$D2`–`$FF` — 46 opcodes

Opcode `$00`–`$D1` is a note, rest or tie (§3). `$D2`–`$FF` is a command. Operand counts are from
`$1887`; handler addresses from `$182B`. `[D]` throughout.

| op | name | ops | handler | semantics (the RAM variable it writes) |
|---|---|---|---|---|
| `D2` | Volume | 1 | `$06A2` | `$FA01+X <- n` (volume high), `$FA00+X <- 0` (fraction), `$FA80+X <- 0` (cancel fade) |
| `D3` | VolumeFade | 2 | `$06AE` | `$FA80+X <- len`; fetch target; if len=0 → `D2`; else `$FA20/21+X <- (target-cur)/len` as 8.8 |
| `D4` | Pan | 1 | `$0730` | `$FA41+X <- n`, `$FA40+X <- 0`, `$FA81+X <- 0` |
| `D5` | PanFade | 2 | `$073C` | `$FA81+X <- len`; same shape as `D3`; delta into `$FA60/61+X` |
| `D6` | PitchSlide | 2 | `$0778` | `$FAC1+X <- delay+1`, then `$0120+X <- target` |
| `D7` | VibratoOn | 3 | `$07B7` | `$0160+X <- delay`; `$FAA0+X <- rate+1`; `$FAE0+X <- 1`; `$0121+X <- depth` |
| `D8` | VibratoOff | 0 | `$07C9` | `$0121+X <- 0` (depth zero = off) |
| `D9` | TremoloOn | 3 | `$07CD` | `$0161+X <- delay`; `$FAA1+X <- rate+1`; `$FAE1+X <- 1`; `$0140+X <- depth` |
| `DA` | TremoloOff | 0 | `$07DF` | `$0140+X <- 0` |
| `DB` | PanLfoOn | 2 | `$07E3` | `$FAC0+X <- delay+1`; `$FB00+X <- rate`; `$FBA0/A1+X <- inc`; `$0141+X <- depth`; `$FBE0/E1+X <- 0` |
| `DC` | PanLfoOff | 0 | `$0834` | `$0141+X <- 0`; `$FBE0/E1+X <- 0` |
| `DD` | NoiseFreq | 1 | `$08BE` | `n & $1F` → `$D2` (bank 0) / `$D3` (bank 1); recompute DSP `NON` mask `$C6` and value `$C8` |
| `DE` | NoiseOn | 0 | `$0877` | set the voice bit in `$CB`/`$CC`; recompute `$C6` (NON enable mask) |
| `DF` | NoiseOff | 0 | `$08A6` | clear the bit in `$CB`/`$CC`; recompute `$C6` |
| `E0` | PitchModOn | 0 | `$08CC` | set the voice bit in `$CD`/`$CE`; recompute `$C7` (PMON mask) |
| `E1` | PitchModOff | 0 | `$08E5` | clear the bit in `$CD`/`$CE`; recompute `$C7` |
| `E2` | EchoOn | 0 | `$084E` | set the voice bit in `$C9`/`$CA`; recompute `$C5` (**EON** mask) |
| `E3` | EchoOff | 0 | `$0867` | clear the bit in `$C9`/`$CA`; recompute `$C5` |
| `E4` | Octave | 1 | `$084A` | `$003D+X <- n` (absolute) |
| `E5` | OctaveUp | 0 | `$0840` | `$003D+X <- $003D+X + 1` |
| `E6` | OctaveDown | 0 | `$0846` | `$003D+X <- $003D+X - 1` |
| `E7` | TransposeAbs | 1 | `$0787` | `$FB61+X <- n` (absolute) |
| `E8` | TransposeRel | 1 | `$0783` | `$FB61+X <- $FB61+X + n` |
| `E9` | Tuning | 1 | `$0A42` | `$FB40+X <- n` (added into the pitch numerator, §7) |
| `EA` | ProgChange | 1 | `$08F5` | `$5D+X <- n` (sample number); `$1A00+2n → $FB20/21+X` (tuning), `$1A80+2n → $FC80/81+X` (ADSR) |
| `EB` | AdsrAR | 1 | `$091F` | `n & $0F` → bits 0-3 of `$FC80+X`, then `OR #$80` (ADSR on) |
| `EC` | AdsrDR | 1 | `$094F` | `n & $07` → bits 4-6 of `$FC80+X` |
| `ED` | AdsrSL | 1 | `$0962` | `n & $07` → bits 5-7 of `$FC81+X` |
| `EE` | AdsrSR | 1 | `$0974` | `n & $1F` → bits 0-4 of `$FC81+X` |
| `EF` | AdsrDefault | 0 | `$0984` | reload `$FC80/81+X` from the `$1A80` table for the current sample |
| `F0` | LoopStart | 1 | `$09CD` | push a loop level (see §4); count 0 = infinite, else `n+1` |
| `F1` | LoopEnd | 0 | `$09FD` | pop / repeat the loop level |
| `F2` | End | 0 | `$0A46` | discard the caller's return address; clear the track's mask bit; `NoiseOff` + `EchoOff` |
| `F3` | Tempo | 1 | `$065A` | `$7D <- n`, `$7C <- 0`, `$80 <- 0` (cancel fade) — bank 0 only |
| `F4` | TempoFade | 2 | `$0667` | `$80 <- len`; fetch target; if len=0 → `F3`; else `$81/82 <- (target-cur)/len` as 8.8 |
| `F5` | EchoVolume | 1 | `$06EA` | `$B4 <- n/2` (EVOL), `$B3 <- 0`, `$B7 <- n/2` — bank 0 only |
| `F6` | EchoVolumeFade | 2 | `$06F7` | `$B7 <- len`; fetch target; delta into `$B5/`B6`` |
| `F7` | EchoFeedbackFir | 2 | `$078B` | `$D5 <- feedback` → DSP `$0D` (EFB); `(n & 3)*8` indexes the 4×8-byte FIR presets at **`$190F`** → DSP `$0F,$1F..$7F` |
| `F8` | MasterVolume | 1 | `$069F` | `$B8 <- n` |
| `F9` | LoopBreak | 3 | `$09A8` | `count, dest16`; increments `$FCA0+level`; jumps to `dest` once it reaches `count` |
| `FA` | Goto | 2 | `$0996` | `ptr <- operand + dp $06/$07` |
| `FB` | CpuControlledJump | 2 | `$0A27` | as `FA`, but only when the track's bit is set in `$D1`, and it clears that bit |
| `FC`–`FF` | End | 0 | `$0A46` | duplicates of `F2` |

**Finding: FF5 writes the noise, pitch-mod and echo enables as per-track bitmaps which it combines
into one DSP register value.** `$C6` (NON), `$C7` (PMON) and `$C5` (EON) are recomputed on every
on/off command by the same idiom — `MOV A,<mask>; EOR #$FF; AND <bank0 bits>; OR <bank1 bits>; MOV
<reg>,A`. `$C5` is written to DSP `$4D` (EON) by the mirror refresh (§3.1), which is a *third*
independent confirmation of that table's meaning. `[D]`

---

## 3. THE ZERO PAGE IS THE DRIVER'S STATE, AND THE TRACK POINTERS LIVE AT `dp $0C + 2t`

### 3.1 The DSP mirror refresh, and why the snapshot PC is `$02A1`

The main loop is at `$028C`:

```
028C  CALL $0D68        ; handle one CPU command (if any)
028F  MOV Y,$FD         ; read the SPC700 timer-0 flag (clears it)
0291  BEQ $028C         ; nothing expired -> poll again
0293  MOV Y,#$08
0295  MOV A,$19DF+Y     ; --- DSP mirror refresh, 8 registers ---
0298  MOV $F2,A         ;     register number from the table at $19DF
029A  MOV A,$19E7+Y     ;     one-byte dp pointer from the table at $19E7
029D  MOV X,A
029E  MOV A,(X)         ;     read the shadow byte
029F  MOV $F3,A
02A1  DBNZ Y,$0295      ; <- loop ends when Y reaches 0 (so Y=0 is never processed)
02A3  MOV $BD,Y         ; KOFF shadow <- 0
02A5  MOV $BC,Y         ; KON  shadow <- 0
02A7  BBS $BE.7,$02B4
...
02B7  ... main tick body ...
```

**This is why 61 of 68 snapshots have PC = `$02A1`: `$02A1` is the `DBNZ` of the DSP mirror
refresh, i.e. the driver's idle point, not the start of a song.** `[D]`

The two tables, as bytes (`$19DF` = register numbers, `$19E7` = dp addresses; the loop walks Y = 8…1):

| Y | DSP reg | meaning | shadow dp |
|---|---|---|---|
| 8 | `$6C` | FLG | `$C8` |
| 7 | `$3C` | EVOL (R) | `$B4` |
| 6 | `$2C` | EVOL (L) | `$B4` |
| 5 | `$4D` | **EON** | `$C5` |
| 4 | `$3D` | **NON** | `$C6` |
| 3 | `$2D` | **PMON** | `$C7` |
| 2 | `$5C` | **KOFF** | `$BD` |
| 1 | `$4C` | **KON** | `$BC` |
| 0 | `$F2` | (never processed — `DBNZ` exits at Y=0) | — |

Raw bytes, so this is checkable in five seconds:

```
$19DF: F2 4C 5C 2D 3D 4D 2C 3C 6C
$19E7: 6C BC BD C7 C6 C5 B4 B4 C8
```

**The byte `$4C` does not occur once anywhere in ARAM `$0200`–`$18FF`.** KON is written *only*
through this table. A static search for "which code writes `$4C`" therefore finds nothing, and that is
the trap: this driver's DSP writes are indirect. `[D]`

### 3.2 The per-track arrays

`X` is the **track index times two**: the main tick loop sets `MOV X,#$00` and then does `INC X; INC X`
per iteration, and every per-track array uses a 2-byte stride at a base of the form `$XX00+X`. `[D]`

| dp | meaning | written by | read by |
|---|---|---|---|
| `$0C+X` / `$0D+X` | **this track's sequence pointer** | `$0996`, `$0A27`, `$09CD`, `$09FD`, `$09A8` | `$05A7`, `$059C`, `$0588`, … |
| `$5C+X` | **this track's loop level** (base `4t`, a 4-slot bank) | `$09CD`, `$09FD` | `$05AD`, `$09B8`, `$09FD` |
| `$5D+X` | **this track's sample number** (SRCN) | `$08F5` | `$0912`, `$0984` |
| `$3C+X` | note duration countdown | `$03FD` | `$0335`, `$0348` |
| `$00+X` / `$01+X` | per-track countdowns decremented in the tick loop | `$0359`, `$035F` | `$0355`, `$035B` |
| `$003D+X` | octave | `$084A` | `$0527` |
| `$00CF` / `$00D0` | **tie bitmap** (bank 0 / bank 1) — see §4.2 | `$063E`, `$0643`, `$064C`, `$0651` | `$034B`, `$03C6` |

**The track pointers are `dp $0C + 2t` for t = 0..7, confirmed by the code and by the ROM.** The
command interpreter reads them at `$05A7` (`MOV A,$0C+X / MOV Y,$0D+X / MOVW $2C,YA`). Measured on
two snapshots, all eight pointers imply **one** ROM copy base each: `[D]`

| song | track pointers (dp `$0C`..`$1B`) | implied ROM base |
|---|---|---|
| 101 Ahead on our Way | `$1C29 $1CC7 $1D4E $1E41 $1EC5 $1FA8 $1FD9 $2091` | **`0x5C9EA`** (all eight) |
| 218 The Silent Beyond | `$1C2F $1D8B $1EB9 $1FF9 $2173 $221F $22E3 $235A` | **`0x10AC02`** (all eight) |

> **A correction to the brief, from the code.** The cluster `dp $5E/$60/$62/$64/$66/$68/$6A` is
> **not** a second set of track pointers. It is the *odd bytes* of two interleaved byte arrays: the
> loop-level array's high halves and the sample-number array's low halves. Read as 16-bit pairs they
> spell `$2207 $2209 $220D $2411 …`, which is what made them look like pointers — but the driver
> reads `MOV A,$5C+X` (`$05AD`, a **single byte**, the loop level) and `MOV Y,$5D+X` (`$0912`, a
> **single byte**, the sample number). For song 218 the odd bytes are `$20 $22 $22 $22 $24 $24 $24 $24`
> — SRCN values 32/34/36, and 32 is exactly the sample-directory entry `$490E`.

#### 3.2.1 Two tests for "is this a pointer array?", and why one of them is worthless

Both were run against this driver during the round. They are recorded because the *first one passed
on a non-pointer*, and that is a trap worth not repeating.

**The ROM-base test — worthless on its own.** Take the bytes at the candidate address, find them in
the ROM, and report `base = rom_offset − candidate`. That number is meaningful only if the candidate
is the *start* of a copied chunk; **a probe taken from anywhere inside a copied region matches at that
region's base.** So the test tells you which chunk an address lies in and nothing about whether the
address is a pointer at all. Applied to the `dp $5E…` cluster it produced two "bases" and the false
conclusion that there were two separately copied things. `[V]` — verifier reproduced this diagnosis
independently. The test *does* work in the form **"do all eight members of the array imply one
base?"**, which is how §3.2's table was built: 33 of 68 songs have all eight equal.

**The shift test — decisive, and needs no ROM.** If two candidate pointers differ by a few bytes,
read the bytes at both and check whether they are the *same run at different offsets*. For the
`$5E`/`$60`/`$62`/`$DC` cluster the targets are `$2207 $2209 $220D $220A`, i.e. within 6 bytes of one
another, and each target's bytes **are** the same run at offsets 0, 2, 6 and 3. Four track pointers
reading one stream at four offsets cannot be four track starts. The sorted gaps for that cluster are
`[2, 1, 3, 516, 4, 4, 4]` — six of seven under 16 bytes — whereas the minimum gap for the real header
`dp $0C+2t` is **119 bytes**. `[V]` — this test is verifier's, and it is the one that should have been
run first.

**Which is why the brief's second sub-cluster survived every check while its first did not:**
`dp $14/$16/$18/$1A` are entries 4..7 of the *real* header array, so they point at genuine,
well-separated track starts. `[V]`

### 3.3 The voice model

The driver's tick walks **two banks of tracks**: `[D]`

* **bank 0** — `MOV X,#$00`, `MOV $BF,#$01`, `ASL $BF` until zero → **8 tracks**, X = 0,2,…,14,
  mask bits `$01…$80` of `$B9`. Tie bitmap `$00CF`. Loop/mask helpers use `$FCC0`/`$FCA0`/`$FD00`.
* **bank 1** — `MOV X,#$18`, `MOV $BF,#$10`, `ASL $BF` until zero → **4 tracks**, X = `$18,$1A,$1C,$1E`,
  mask bits `$10,$20,$40,$80` of `$BA`/`$BB`, tested via `XCN`. Tie bitmap `$00D0`.

So a tracker must expect **8 music tracks and up to 4 further tracks in bank 1** (most plausibly the
SFX bank; `[C]` — I did not chase which). The DSP voice register index is computed from X by
`MOV A,X / XCN / LSR / OR #$n`, i.e. `((X & $0F) << 4) >> 1 + n = (X & $0F) * 8 + n`, which for bank 0
(X = 2t) gives voice `t` and register `$t0 + n`. `[D]`

**There is no overlay-voice opcode in FF5.** FF4's `0xF4` (second voice) has no V3 counterpart: FF5's
`$F4` is `TempoFade`. A track owns exactly one voice. `[D]`

---

## 4. NOTES, THE DURATION TABLE, AND THE SLUR

### 4.1 The note decode

```
03F3  MOV Y,#$00
03F5  MOV X,#$0F
03F7  DIV              ; SPC700 DIV YA,X: quotient -> A, REMAINDER -> Y
03F8  MOV X,$05
03FA  MOV A,$192F+Y    ; duration table, indexed by the remainder
03FD  MOV $3C+X,A      ; this track's note countdown
```

So `noteIndex = op / 15` (in A) and `durIndex = op % 15` (in **Y** — the SPC700's `DIV` puts the
remainder in Y, not B, which is the one thing to get right here). `[D]`

**The duration table is at `$192F`, 15 bytes:** `C0 90 60 40 48 30 20 24 18 10 0C 08 06 04 03`
= `192 144 96 64 72 48 32 36 24 16 12 8 6 4 3` ticks.

This is **not** FF4's table. FF4's is `C0 90 60 48 40 30 24 20 …` — entries 3/4 and 5/6 are swapped.
FF5's is VGMTrans' `NOTE_DUR_TABLE_RS1` exactly (which VGMTrans applies to V2 and V3), read from the
machine. `[V]`

### 4.2 Tie and rest — and the assignment is the OPPOSITE of FF4

```
0402  CMP $04,#$B4
0405  BCC $0410        ; $04 <  $B4  -> a real note, full note-on
0407  CMP $04,#$C3
040A  BCS $040F        ; $04 >= $C3  -> REST: plain RET
040C  JMP $04BF        ; $B4 <= $04 < $C3 -> TIE
040F  RET
```

`12 * 15 = 180 = $B4` and `13 * 15 = 195 = $C3`. So **noteIndex 12 = TIE and noteIndex 13 = REST** in
FF5 — the reverse of FF4, where 12 is the rest and 13 the tie. This matches VGMTrans' V3 constants
(`STATUS_NOTEINDEX_TIE = 12`, `STATUS_NOTEINDEX_REST = 13`). `[V]`

### 4.3 THE SLUR VERDICT

> **There is no slur or legato OPCODE in FF5 AKAO V3 — all 46 commands `$D2`–`$FF` are accounted for,
> each with its own handler, and none of them sets a slur flag. But the slur BEHAVIOUR exists: it is
> the TIE (noteIndex 12, opcodes `$B4`–`$C2`), and a tie suppresses BOTH the key-on and the key-off,
> so the previous note sustains across it.**

The evidence, in five parts.

**(a) No opcode can be a slur, because every opcode is identified.** The 46-entry table at `$182B`
plus the 46-entry length table at `$1887` give every command a handler and a width, and none of them
writes a slur flag (§2). VGMTrans is right about this. The V2 opcodes that *were* slur — `$F2`
`SLUR_ON` and `$F5` `SLUR_OFF` — are in FF5 **`End`** (handler `$0A46`, shared with `$FC`–`$FF`) and
**`EchoVolume`** (handler `$06EA`). `[D]`

**(b) There is exactly one key-on in the whole driver.** `$04B3`–`$04BC`, the tail of the note-on path:

```
04B3  OR $D6,$BF        ; mark this voice active
04B6  OR $D7,$BF
04B9  OR $BC,$BF        ; <<< request KON for this voice  (dp $BC -> DSP $4C)
04BC  CALL $0912        ; write SRCN from dp $5D+X
```

and `$04B9` is the *only* place that touches the KON shadow. `[D]`

**(c) The tie path skips exactly those two instructions.** `$040C` is `JMP $04BF`, and `$04BF` is the
instruction *immediately after* `$04BC`. So a tie:

* does **not** execute `OR $BC,$BF` → **no key-on**, and
* does **not** execute `CALL $0912` → **no sample reload**,

and lands in the pitch-slide continuation that a real note also falls through into. A tie therefore
re-uses the sounding voice at its current pitch. That is a slur, arrived at from the note stream
rather than from a command. `[D]`

**(d) The tie also suppresses the key-off.** The per-tick loop asks for KOFF when the note countdown
reaches 2, *unless* the tie bitmap has the voice's bit:

```
0346  MOV A,#$02
0348  CBNE $3C+X,$0354  ; countdown != 2 -> skip
034B  MOV A,$CF         ; bank 0 tie bitmap
034D  AND $BF           ; this voice's bit
034F  BNE $0354         ; SET -> skip the key-off
0351  OR $BD,$BF        ; <<< request KOFF for this voice (dp $BD -> DSP $5C)
```

and bank 1 does the same against `$00D0` at `$03C6`–`$03CC`. `[D]`

**(e) Only the note prescan can set that bitmap.** The prescan sets it for a tie and clears it for a
real note or a rest:

```
0632  CMP Y,#$C3
0634  BCS $0648         ; Y >= $C3 (rest) -> clear
0636  CMP Y,#$B4
0638  BCC $0648         ; Y <  $B4 (note) -> clear
063A  ... TSET1 $00CF   ; $B4..$C2 (TIE) -> SET
0648  ... TCLR1 $00CF   ; bank 0
0651  ... TCLR1 $00D0   ; bank 1
```

A scan of the whole driver finds only these sites plus song initialisation. Two further writers exist
(`$0F54`, `$0FE8`) and both are `TCLR1 $00D0`, i.e. they can only ever *clear* bits, so nothing else
can enable a slur. `[D]`

**What this means for a converter.** A tie must become "extend the previous note, no new onset" — and
because the driver gives the tie its own duration slot (durIndex runs 0..14 for a tie exactly as for a
note), the extension is `durationTable[durIndex of the TIE opcode]`, not the previous note's length.

### 4.4 Loops

Per track, `dp $5C+X` is a **circular bank of 4 loop levels** with base `4t`:

```
09CD  INC $5C+X                 ; LoopStart: push
09CF  MOV A,X / ASL A / ADC #$04    ; A = 4t + 4
09D4  CBNE $5C+X,$09DC          ; if level == 4t+4 ...
09D7  SETC / SBC #$04 / MOV $5C+X,A ;     ... wrap back to 4t
09DC  MOV Y,$5C+X
09DE  MOV A,$04                 ; operand = count
09E0  BEQ $09E3 / INC A         ; count 0 stays 0 (infinite), else count+1
09E3  MOV $FCC0+Y,A             ; loop count for this level
09EA.. MOV $FCA0+Y,0            ; LoopBreak counter for this level
09EF.. MOV $FD00+2Y,ptr         ; save the stream pointer for this level
```

```
09FD  MOV Y,$5C+X
09FF  MOV A,$FCC0+Y
0A02  BEQ $0A19                 ; 0 = infinite -> jump back
0A04  DEC A
0A05  BNE $0A16                 ; still counting -> store and jump back
0A07  MOV A,X / ASL A / DEC A   ; A = 4t - 1
0A0A  DEC $5C+X                 ; pop
0A0C  CBNE $5C+X,$0A26          ; underflow guard
0A19.. MOV $0C+X,A / $0D+X,A    ; restore the stream pointer
```

So the three per-level tables are `$FCC0+Y` (count), `$FCA0+Y` (LoopBreak counter) and `$FD00+2Y`
(saved pointer), all indexed by `dp $5C+X`. Count 0 means infinite (the driver stores `count+1` only
when non-zero). This is FF4's law, but the level store is **a per-track base of `4t`** rather than a
single nesting counter. `[D]`

### 4.5 Flow control

`$FA Goto` and `$FB CpuControlledJump` (`$0996`, `$0A27`) both compute `new = operand + dp $06/$07`
via `ADDW $06`, and the prescan's own Goto handling at `$05C3`–`$05CD` does the same. `[D]`
So **Goto targets are stored relative to a base held in `dp $06/$07`** — measured as `$1636` for song
101 and `$FE53` for song 218, i.e. live values in the per-song data region. `[C]` on the *reason*
(consistent with the ROM→ARAM copies being separately based chunks); `[D]` on the arithmetic.

`$F9 LoopBreak(count, dest)` increments `$FCA0+level` and jumps to `dest` (also `+ dp $06/$07`) when
the counter reaches `count`. `[D]`

---

## 5. THE RAM VARIABLE MAP

`X` is the track index times two, unless stated. All `[D]`.

### 5.1 Per-track state (`$XX00+X`, 2-byte stride)

| address | meaning |
|---|---|
| `$FA00/01+X` | volume, 16-bit fixed point (operand goes in the HIGH byte) |
| `$FA20/21+X` | volume-fade per-tick delta, 8.8 signed |
| `$FA40/41+X` | pan, 16-bit (operand in the HIGH byte) |
| `$FA60/61+X` | pan-fade per-tick delta |
| `$FA80+X` | volume-fade countdown |
| `$FA81+X` | pan-fade countdown |
| `$FAA0+X` | vibrato rate + 1 |
| `$FAA1+X` | tremolo rate + 1 |
| `$FAC0+X` | pan-LFO delay + 1 |
| `$FAC1+X` | pitch-slide delay + 1 |
| `$FAE0+X` | vibrato enable (1) |
| `$FAE1+X` | tremolo enable (1) |
| `$FB00+X` | pan-LFO rate |
| `$FB20/21+X` | per-program tuning, loaded from `$1A00 + 2n` by `$EA` |
| `$FB40+X` | tuning addend (`$E9`) |
| `$FB61+X` | transpose (`$E7` absolute, `$E8` relative) |
| `$FB80/81+X` | pitch-slide accumulator |
| `$FBA0/A1+X` | pan-LFO increment |
| `$FBE0/E1+X` | pan-LFO phase accumulator |
| `$FC40/41+X` | per-note pitch added by the modulation path |
| `$FC60/61+X` | the note's 16-bit pitch register value (written at `$043C`/`$0441`) |
| `$FC80/81+X` | ADSR1 / ADSR2 — what actually gets written to the DSP |
| `$00CF` / `$00D0` | tie bitmap, bank 0 / bank 1 |
| `$0120+X` | pitch-slide target |
| `$0121+X` | vibrato depth (0 = off) |
| `$0140+X` | tremolo depth (0 = off) |
| `$0141+X` | pan-LFO depth (0 = off) |
| `$0160/0161+X` | vibrato / tremolo onset delay |

### 5.2 Global state

| dp | meaning |
|---|---|
| `$00/01+X` | per-track countdowns (tick loop) |
| `$04` | last operand byte fetched (set by `$059C`) |
| `$06/07` | the base that `Goto`/`LoopBreak` destinations are relative to |
| `$0C/0D+X` | **track sequence pointer** |
| `$3C+X` | note duration countdown |
| `$3D+X` | octave |
| `$5C+X` | loop level |
| `$5D+X` | sample number (SRCN) |
| `$7C/7D` | **16-bit tempo**: `$7D` integer, `$7C` fraction |
| `$7E` | sub-tick accumulator driven by tempo (main loop `$031D`) |
| `$7F` | master-volume accumulator (main loop `$039C`) |
| `$80` | tempo-fade countdown |
| `$81/82` | tempo-fade per-tick delta, signed 8.8 |
| `$B3`/`$B4` | EVOL accumulator / value (`$B4` → DSP `$2C`,`$3C`) |
| `$B5/`B6`` | echo-volume fade delta; `$B7` = fade countdown |
| `$B8` | master volume (`$F8`) |
| `$B9` | bank-0 track-active mask |
| `$BA/BB` | bank-1 track-active mask |
| `$BC` | **KON shadow** → DSP `$4C` |
| `$BD` | **KOFF shadow** → DSP `$5C` |
| `$C1/`C2`/`C3` | CPU command state |
| `$C5` | **EON mask** → DSP `$4D` |
| `$C6` | **NON mask** → DSP `$3D` |
| `$C7` | **PMON mask** → DSP `$2D` |
| `$C8` | DSP `FLG` value → `$6C` |
| `$C9/CA` | per-bank echo-enable bits |
| `$CB/CC` | per-bank noise-enable bits |
| `$CD/CE` | per-bank pitch-mod-enable bits |
| `$D1` | CPU-controlled-jump pending mask (`$FB`) |
| `$D2` | noise clock, bank 0 |
| `$D3` | noise clock, bank 1 |
| `$D4` | FIR preset index (`$F7`) |
| `$D5` | echo feedback (`$F7`) |
| `$D6/`D7`` | per-voice active masks ORed by the note-on path |
| `$EA` | main-loop housekeeping countdown |
| `$ED` | loop level scratch used by the prescan |
| `$F4`/`$F5`/`$F6`/`$F7` | CPU→SPC command port shadows |

### 5.3 Static tables inside the driver

| address | contents |
|---|---|
| `$181B` | 8 × u16 CPU-command jump table (`$134D $133B $1323 $1305 $134D $134D $134D $135A`) |
| `$182B` | 46 × u16 sequence-command handlers |
| `$1887` | 46 × u8 sequence-command operand counts |
| `$18B5` | 32 × u16 voice-group dispatch table (`$1014 ×3, $108F ×3, $110C ×3, $118F ×3, $13C7 ×4, $1221 ×3, $1214 ×2, $126B, $127F ×2, $1396 ×3, $1272, $1276, $13C7 ×2, $13B0`) |
| `$18F5` | **12 × u16 pitch table** (24 bytes, `$18F5`–`$190C`): `0879 08FA 0983 0A14 0AAD 0B50 0BFC 0CB2 0D74 0E41 0F1A 1000` |
| `$190D` | 2 unidentified bytes, `F3 10` |
| `$190F` | 4 × 8-byte FIR echo presets (`$F7`): `7F 00 00 00 00 00 00 00` / `0C 21 2B 2B 13 FE F3 F9` / `58 BF DB F0 FE 07 0C 0C` / `34 33 00 D9 E5 01 FC EB` |
| `$192F` | 15-byte note duration table |
| `$19DF` | 9-byte DSP mirror register list |
| `$19E7` | 9-byte DSP mirror dp-pointer list |

A **debug facility**: `$13DE` copies the driver's live state into ARAM `$FD80`–`$FD94`
(`$80 $7E $B8 $B7 $B9 $C9 $CB $CD $CF $D1 $D2 $D4 $D5 $06/07 $7C/7D $81/82 $B3`). It is called from
`$0DCF` (CPU command 1). That is a ready-made oracle for anyone writing an emulator-based check — it
dumps the tempo accumulator and every modulation mask without a breakpoint. `[D]`

---

## 6. TEMPO

**The main loop is driven by SPC700 timer 0, and the tick rate is set by a timer target byte.**
`[D]`

Initialisation at `$024A`:

```
024A  MOV $F1,#$F0   ; reset all three SPC700 timers
024D  MOV $FA,#$24   ; timer 0 target = $24
0250  MOV $FB,#$80   ; timer 1 target = $80
0253  MOV $F1,#$03   ; enable timers 0 and 1
```

and the main loop polls `MOV Y,$FD` at `$028F` — `$FD` is the timer-0 flag. SPC700 timers 0 and 1
count at 8 kHz (128 master cycles at 1.024 MHz) and raise the flag on overflow, so

> **tick rate = 8000 / (256 − target) Hz.**  For the initial `target = $24` (36): `8000 / 220`
> = **36.3636 Hz**, i.e. a **27.5 ms** tick. For `target = $40` (64), used at `$0DAF`: `8000 / 192` =
> **41.667 Hz** (24 ms).

The driver switches the timer target at runtime — `$0DAF`–`$0DB5` sets `$40`, `$0DBE`–`$0DC4` restores
`$24`, and `$13A7`–`$13AC` writes `$FA` from a variable (`$24` or `$01`, selected by the
CPU-command state at `$1396`). So the tick rate is not a fixed constant in this driver. `[D]`

The **tempo operand is not a tick count**: `$F3` stores it in `dp $7D` and clears `dp $7C`, making a
16-bit fixed-point tempo value whose integer part is the operand. `dp $7E` then accumulates a
per-tick increment derived from it (`$0304`: `MOV A,$9C / EOR #$80 / MOV Y,$7D / MUL` …), and that
accumulator is what paces the sequencer. `[C]` on the exact constant; `[D]` on the storage.

**A consequence worth stating plainly: the note countdown `$3C+X` is decremented once per main-loop
pass** (`$0335`, `$03B8`), so a duration-table entry is a count of timer-0 ticks at the *current*
target. The driver's own `$13DE` debug dump exposes `$80` (tempo-fade countdown), `$7E` and `$7C/$7D`,
which is the fastest way to calibrate the law against an emulator.

> **Not established:** the exact conversion from the tempo operand to ticks-per-second. The operand
> reaches `dp $7D` and is multiplied by `dp $9C` (`MUL` at `$030A`) into the `dp $7E` accumulator;
> deriving Hz from that needs `dp $9C`'s live value, which no snapshot here pins. Stated as the
> instrument (timer 0, target `$24` → 36.36 Hz) and the storage (`$7C/$7D`), not as a formula.

---

## 7. PITCH

The pitch routine is `$0527`, called from the note path at `$0439`. `[D]` for the instructions;
`[C]` for the assembled law.

```
0527  MOV X,#$0C
0529  MOV Y,#$00
052B  DIV                    ; A = note / 12 (octave), Y = note % 12 (semitone)
052C  MOV X,$05
052E  MOV $03,A              ; $03 = octave
0530  MOV A,Y / ASL A / MOV Y,A     ; Y = semitone * 2
0533  MOV A,$18F5+Y          ; pitch table LOW
0536  MOV $0A,A
0538  MOV A,$18F6+Y          ; pitch table HIGH
053B  MOV $0B,A
053D  MOV Y,A
053E  MOV A,$FB20+X
0541  CLRC
0542  ADC A,$FB40+X          ; numerator = tuning byte + tuning addend
0545  PUSH PSW
0546  PUSH A
0547  MUL                    ; partial = numerator * table_high
0548  MOVW $08,YA
054A  MOV Y,$0A
054C  POP A
054D  MUL                    ; partial += numerator * table_low
054E  MOV A,Y
054F  MOV Y,#$00
0551  ADDW $08
0553  MOVW $08,YA
0555  MOV A,$FB21+X
0558  BEQ $0562
055A  MUL                    ; (optional) * tuning_high
...
0562  MOV A,$08
0564  POP PSW
0565  BMI $0569
0567  ADDW $0A
0569  MOVW $08,YA
056B  MOV A,#$04              ; --- octave shift -------------------
056D  MOV Y,$03
056F  BMI $057F              ; negative octave -> shift right
0571  CMP $03
0573  BCS $0584              ; octave >= 4 -> no shift
0575  ASL $08 / ROL $09 / INC A / CBNE $03,$0575   ; multiply by 2 per step
057F  LSR $09 / ROR $08 / DEC A / CBNE $03,$057F   ; divide by 2 per step
0587  RET
```

**The pitch table `$18F5` is 12 little-endian u16 values** — one per semitone, C…B:

```
0879 08FA 0983 0A14 0AAD 0B50 0BFC 0CB2 0D74 0E41 0F1A 1000
```

The ratios are exact equal temperament. Measured over all 11 adjacent pairs, the largest deviation
from `2^(1/12)` is `0.00023` in ratio terms (about **0.4 cents**), and `last / first = 1.888428`
against `2^(11/12) = 1.887749`. `[V]` `$1000` = 4096 is the S-DSP's unity rate, so the table is
normalised so that **B at octave 4 plays at the sample's recorded rate**.

The assembled law:

```
pitch = ( fTable[semitone] * (FB20 + FB40) ) * 2^(octave - 4)
```

with the multiplication done as an 8-bit `MUL` chain (two or three `MUL`s accumulating into
`$08/$09`), `FB20/21` = per-program tuning loaded by `$EA` from `$1A00 + 2n`, `FB40` = the `$E9`
tuning addend, and `FB61` = transpose. **The exact fixed-point weight of `FB20`/`FB40` is not fully
pinned** — the chain is two `MUL`s against the table's high and low bytes plus an optional third, so
the numerator is a scaled 8-bit value, not a plain multiplier. Stated as the structure and the
bit-exact table, with the weight marked `[C]` rather than asserted.

**Transpose and the note number.** `$E7`/`$E8` write `$FB61+X`, but the pitch routine's `DIV` at
`$052B` divides the *note number*, and I did not find `$FB61` being added to it in `$0527` — the
likely site is the caller. Treat "transpose is applied to the note number before `$0527`" as `[U]`.

---

## 8. HOW FF5 DIFFERS FROM FF4 (`docs/24`)

| | FF4 (V1) | FF5 (V3) |
|---|---|---|
| handler table | `$17ED` | **`$182B`** |
| length table | `$1849`, 48 B | **`$1887`, 46 B** |
| dispatch | `$0C71` | `$0588` |
| operand fetch | `$0C85` | `$059C` |
| note range | `$00`–`$D1` | `$00`–`$D1` (identical) |
| note index | `12 = REST, 13 = TIE` | **`12 = TIE, 13 = REST`** (reversed) |
| duration table | `$18B1` | **`$192F`** (entries 3/4 and 5/6 swapped) |
| command set | FF4's own | **different: `$D2` is Volume, not TempoFade; `$D4`/`$D5` are Pan/PanFade; `$F3` is Tempo, `$F5` is EchoVolume** |
| slurs | a slur *opcode* | **no slur opcode; the TIE does it in the note stream** |
| overlay voice | `0xF4` | **none** (`$F4` is TempoFade) |
| DSP writes | direct `$F2`/`$F3` | **mirrored through `$19DF`/`$19E7`**; `$4C` never appears in the code |
| track pointers | 8 pointers at ARAM `$2000` | **`dp $0C + 2t`, zero page, 8 tracks + a 4-track bank 1** |
| loop level store | one nesting counter | **per-track base `4t`** in `dp $5C+2t` |
| per-program tuning | ROM-side table | **ARAM `$1A00 + 2n`, loaded by `$EA`** |

The two that will silently break a ported FF4 decoder are the **tie/rest reversal** and the **command
set change**: an FF4 decoder run on FF5 data will read `$D2` as TempoFade (it is Volume, 1 operand,
so it will also desync by a byte), and will key on at every tie.

---

## 9. WHAT IS NOT ESTABLISHED

Stated rather than smoothed over.

1. **The tempo operand → ticks-per-second law.** The instrument (timer 0 at target `$24` → 36.36 Hz)
   and the storage (`dp $7C/$7D`) are measured; the multiplier `dp $9C` is not.
2. **The exact fixed-point weight of `FB20`/`FB40`** in the pitch multiply (§7).
3. **Bank 1's role.** It is 4 tracks at X = `$18..$1E` with its own active mask (`$BA/$BB`), tie
   bitmap (`$00D0`) and noise/pitch-mod bits. SFX is the likely reading but I did not prove it. `[U]`
4. **Why `Goto` adds `dp $06/$07`.** The arithmetic is certain (`$0996`, `$0A27`, `$05C3`); the reason
   is inferred from the chunked ROM→ARAM copies. `[C]`
5. **Transpose's application point** (§7). `[U]`
6. **The `$18B5` table's index law.** 32 u16 entries, all pointing into `$10xx`–`$13xx` code, with the
   repeats (`$1014 ×3`, `$13C7 ×4`, …) suggesting a voice-group × voice-index shape; the indexing
   instruction was not found. `[U]`
7. **`$190D`–`$190E`** (`F3 10`) — 2 bytes between the pitch table and the FIR presets. `[U]`
   (The brief described "`$1900`: sixteen bytes of (lo,hi) pairs where lo == -hi". `$1900` is inside
   the pitch table: the table runs `$18F5`–`$190C` and `$1900` is its k=5/k=6 boundary, which is why
   adjacent pairs there look like negations. The table above is the correct extent and the code at
   `$0533`/`$0538` — `MOV A,$18F5+Y` / `MOV A,$18F6+Y` with `Y = semitone * 2` — is what fixes it.)

---

## 10. SOURCES

* The FF5 driver binary in any `FF5SNES/*.spc`, ARAM `$0200`–`$18FF` — every table and instruction
  address above. Its ROM twin is at file offset `0x4044F` + address.
* `F:\InfinityTester\SNES Version\mesen-mcp\Core\SNES\Spc.Instructions.cpp` — the independent SPC700
  core used to re-derive all 256 instruction lengths (GPL: read for verification, no code copied).
* VGMTrans `AkaoSnesSeq.cpp` / `AkaoSnesScanner.cpp` (zlib) — a *hypothesis* at the start of this
  work, and an **exact** match at `$1887` for the length table and for `NOTE_DUR_TABLE_RS1` at
  `$192F`. Its V3 slur claim is confirmed; its tie/rest constants are confirmed; it does not document
  the tie's suppression of key-on, which is the answer to the headline question.
* `docs/24-ff4-snes-akao-reference.md` — the FF4 reference this document mirrors, and the FF4
  addresses used in the comparison table.
