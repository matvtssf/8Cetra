# FF4 per-channel echo (EON): the evidence, and what reproducing it would take

**Status: RESEARCH ONLY. NOTHING IN THIS DOCUMENT IS APPLIED.** The conversion, the player and the UI
are untouched by this round. Every design below is marked **NOT APPLIED** and carries the exact
file/function it would change, so the one writer who owns `core/src/play/player.cpp` and `ui/` can act
on it without this document having acted first.

Task: `task-2` on the team board. Writer: `echo-researcher`. Probes: `scratch/eon_*.py` (this file's
only other output).

**Numbering collision, recorded rather than hidden:** `docs/archive/28-state-of-the-sequencer-tab.md` already
exists, so this file makes a second `28-` document. The requested path was
`docs/28-ff4-per-channel-echo.md` and that is what was written; if the reader prefers one number per
document, `31-` is free and this file should be renamed — `docs/README.md` already has a note about
exactly this kind of prefix collision.

**Count correction:** `docs/24` §8 and §1 call it "70 song snapshots". `I:\music work\spc\ff4`
contains **67** `.spc` files, recursively (measured: `(Get-ChildItem 'I:\music work\spc\ff4' -Recurse
-Filter '*.spc').Count` → `67`). Every "67" below is that measurement.

---

## 0. The answer, in one screen

1. **FF4's echo is per VOICE, and voice = track.** The S-DSP enables echo per voice through EON
   (`$4D`), one bit per voice. The driver's song loader copies track `t`'s pointer from ARAM `$2000`
   into the per-channel block at `dp $02+2t` (ARAM `$1530`–`$153E`) and its per-frame channel loop
   derives the voice's DSP register block as `(t << 4) | n` (`ARAM $0925`–`$0927`). So **track `t` owns
   DSP voice `t`, and EON bit `t` is track `t`'s echo enable** — `bit 0` is voice 0, from the hardware
   documentation, not from memory.
2. **Echo is per CHANNEL and changes mid-song.** The sequence's own `0xEA` (EchoOn) and `0xEB`
   (EchoOff) are per-track commands, and their handlers (ARAM `$0E2B` / `$0E47`) set and clear one bit
   of the driver's echo bitmap — `dp $81` (low byte) / `dp $82` (high byte) — using the current
   channel's bit mask in `dp $8D`. The per-frame mixer copies the shadow `dp $7E` into the DSP's EON
   every frame (ARAM `$088C`–`$0890`). EON is therefore **not** set once per song and **not** per note
   or per ProgramChange.
3. **Measured, on six songs:** the DSP's EON mask equals the set of tracks that issued `0xEA` and not
   `0xEB` **exactly** in 4 of 6 (The Prelude `$BE`, Fight 1 `$4F`, Red Wings `$9F`, Kingdom Baron
   `$7C`), and by ±1–2 bits in the other two, for reasons §4 states (the snapshot is one instant and
   the DSP image can be a frame behind the driver's own state — measured: `dp $7E == EON` in 60 of 67).
4. **The conversion collapses that to one global switch, and that is the user's bug.** `case 0xEA`
   emits `0xC2 ReverbOn` *on that track's stream* and `case 0xEB` emits `0xC3 ReverbOff`
   (`core/src/codec/snes/akao_snes_v1.cpp:950-955`), but the player's reverb is global
   (`player.cpp:1290-1298`, `2478-2496`). So whichever of a song's EA/EB commands lands **last in
   global tick order** decides the whole song. Fight 1 has `EB` on tracks 4, 5 and 7 and `EA` on 0, 1,
   2, 3 and 6 — one backing track's `EchoOff` silences the strings, brass and crash. That is
   "reverb is not triggering for the channels that they're set to", mechanically.
5. **FF4's "reverb" is not a room.** Measured on all 67 snapshots: the FIR coefficients are the
   *identity* filter in 65 (`7F 00 00 00 00 00 00 00`) and the driver's own coefficient set 1 in 2
   (Golbez, The Big Whale), the delay is **80 ms in 67 of 67** (`EDL $7D = 5`), the echo buffer is at
   `$D000` in 67 of 67 (`ESA $6D = 0xD0`), feedback is `$46` in 61 of 67, and the wet level is `$23`
   in 62 of 67. It is a single 80 ms delay line with feedback and an identity (or near-identity)
   filter: a slapback, which is why the project's nearest-extent mapping lands on the PSX preset
   literally named **"Half Echo"**.

---

## 1. The register map, and how it was pinned down on this machine

The S-DSP addresses and the EON bit order are taken from the hardware documentation —
[SNESdev Wiki, S-DSP registers](https://snes.nesdev.org/wiki/S-DSP_registers) (retrieved
2026-10-10, oldid 1428) — and two of them were then confirmed against the snapshots themselves:

| what | reg | what | reg |
|---|---|---|---|
| MVOL L/R | `$0C` / `$1C` | EVOL L/R | `$2C` / `$3C` |
| KON / KOF | `$4C` / `$5C` | FLG | `$6C` |
| EFB | `$0D` | PMON | `$2D` |
| NON | `$3D` | **EON** | **`$4D`** |
| DIR | `$5D` | ESA | `$6D` |
| EDL | `$7D` | FIR0…FIR7 | `$0F, $1F … $7F` |

* **EON bits:** the documentation's diagram labels the rightmost bit "voice 0", so **bit `t` = voice
  `t`** (bit 0 = voice 0). The same is true of NON and KON. PMON's bit 0 does not exist (voice 0 has no
  predecessor to be modulated by).
* **FLG:** `RMEN NNNN` — bit 7 soft reset, bit 6 mute, **bit 5 = disable echo *writes***, bits 4–0
  noise frequency. (An earlier probe in this round read bit 5 backwards; the wrong version is recorded
  here because it was made.)
* **DIR = `$5D` is confirmed on this machine, not just cited.** Register `$5D` holds `0x1E` in all 67
  snapshots, and ARAM `$1E00` holds a real directory: seven `(start, loop)` pairs `CA70/CA8B`,
  `CAAF/CACA`, `CAEE/CB09`, `CB2D/CB51`, `CB63/CB87`, `CB99/CBCF`, `CBE1/CBE1`, then `FFFF`. Register
  `$4D` instead points at `$BE00`, `$3F00`, `$7C00` … which hold noise or `FFFF`. So on this machine
  `$4D` **cannot** be the directory, and `$5D` must be.

> **A correction to the brief this task was written from, and to `docs/24` §10.** Both name EON as DSP
> register **`$3D`** ("the DSP register block (`$3D` of the snapshot's register image)") and, in the
> same sentence, give the neighbouring registers the same off-by-one-column shift (`$2D` PMON,
> `$1D` NON, `$6D` EDL, `$5D` ESA, `$7D` FIR). `$3D` is **NON**; EON is **`$4D`**. Three independent
> facts say so, and the third is decisive because it comes from the driver rather than from the
> hardware manual: (i) the hardware documentation's global map puts NON at `$3D`, EON at `$4D`, DIR at
> `$5D`, ESA at `$6D`, EDL at `$7D`; (ii) `$5D` holds `0x1E`, and the sample directory really is at
> ARAM `$1E00`; (iii) **the only two DSP writes the driver makes to `$4D` are `EON <- dp $7E` at ARAM
> `$0890`, where `dp $7E` is the bitmap the `0xEA`/`0xEB` handlers maintain, and `EON <- 0` in a reset
> routine at `$109C`** — a driver does not fill the *noise-enable* register from its *echo* bitmap.
> With `$4D` read as EON, the noise snapshot (`99 Tranquil Beach`: `$3D = 0xC0` → voices 6 and 7 on
> the noise generator, `$4D = 0xCF` → an echo mask) is coherent; with `$3D` read as EON it is not.

Command and its output (the check that settled it, from `scratch/eon_presets.py` and a one-off dump):

```
$ python -c "..."   # dump ARAM at ($4D<<8) and ($5D<<8)
01 The Prelude.spc  DSP $4D=BE -> $BE00 = 344C/3205 (not a directory)
                    DSP $5D=1E -> $1E00 = CA70/CA8B  CAAF/CACA  CAEE/CB09  CB2D/CB51
                                        CB63/CB87  CB99/CBCF  CBE1/CBE1  FFFF/FFFF
02 Red Wings.spc    DSP $4D=9F -> $9F00 = FFFF/FFFF (not a directory)
                    DSP $5D=1E -> $1E00 = the same seven pairs
```

`$4D` and `$5D` are written by the driver too, and both writes are in the disassembly quoted in §3 —
`MOV Y,#$4D` at ARAM `$088E` and `MOV Y,#$5D` at ARAM `$082D`.

---

## 2. THE DATA: what the snapshots actually contain

An `.spc` is 64 KiB of ARAM at file offset `0x100` plus the 128 DSP registers at `0x10100`, so this is
a file read, not a decode.

### 2.1 Command

```powershell
python scratch\eon_dsp_dump.py "01 The Prelude" "04 Theme of Love" "08 Fight 1" "05 Prologue" "02 Red Wings" "07a Main Theme" "43 The Final Battle" "99 Chocobo Forest"
python scratch\eon_dsp_dump.py --all          # one line per snapshot, for the constancy figures
python scratch\eon_driver_state.py            # the same, plus the driver's live direct-page variables
python scratch\eon_presets.py                 # the preset figures of section 5
```

### 2.2 The per-voice and global reading, snapshot by snapshot

Observed output, condensed to the echo-relevant columns (`scratch/eon_dsp_dump.out.txt` and
`scratch/eon_presets.out.txt`):

```
snapshot                        FLG EFB EDL ESA  FIR (7..0)               EON   voices with EON set
01 The Prelude.spc              00  55  05  D0   7F 00 00 00 00 00 00 00  BE    1,2,3,4,5,7
02 Red Wings.spc                00  46  05  D0   7F 00 00 00 00 00 00 00  9F    0,1,2,3,4,7
03 Kingdom Baron.spc            00  46  05  D0   7F 00 00 00 00 00 00 00  7C    2,3,4,5,6
04 Theme of Love.spc            00  46  05  D0   7F 00 00 00 00 00 00 00  7C    2,3,4,5,6
05 Prologue.spc                 00  46  05  D0   7F 00 00 00 00 00 00 00  3F    0,1,2,3,4,5
07a Main Theme.spc              00  46  05  D0   7F 00 00 00 00 00 00 00  FF    0..7  (all eight)
08 Fight 1.spc                  00  46  05  D0   7F 00 00 00 00 00 00 00  4F    0,1,2,3,6
43 The Final Battle.spc         10  46  05  D0   7F 00 00 00 00 00 00 00  CF    0,1,2,3,6,7
99 Chocobo Forest.spc           16  46  05  D0   7F 00 00 00 00 00 00 00  08    3
23 Golbez, Clad in Dark.spc     00  46  05  D0   0C 21 2B 2B 13 FE F3 F9  FF    0..7
39 The Big Whale.spc            00  46  05  D0   0C 21 2B 2B 13 FE F3 F9  3B    0,1,3,4,5
```

…and one full per-voice block, to show the columns the script prints for all eight voices
(`verdict` is computed as `(EON >> v) & 1`, which is the hardware's bit order):

```
01 The Prelude.spc  (66152 bytes)   title tag: b'The Prelude'
  FLG $6C = 00   EFB $0D = 55   EVOL_L $2C = 23   EVOL_R $3C = 23
  ESA $6D = D0 (echo buffer page $D000)   EDL $7D = 05 (80 ms, low nibble)
  FIR $0F..$7F (coeff 7..0) = 7F 00 00 00 00 00 00 00
  MVOL_L/R $0C/$1C = 40/40   DIR $5D = 1E
  EON $4D = BE   NON $3D = 00   PMON $2D = 00
             [10111110]       [00000000]        [00000000]
    v  echo non  srcn adsr1 adsr2 gain  vol_L vol_R envx outx  live
    0   0    0    64   FF    E0    B3   091F   001F   00   00   yes
    1   1    0     0   00    00    00   0000   0000   00   00   no
    2   1    0     0   00    00    00   0000   0000   00   00   no
    3   1    0     0   00    00    00   0000   0000   00   00   no
    4   1    0     0   00    00    00   0000   0000   00   00   no
    5   1    0     0   00    00    00   0000   0000   00   00   no
    6   0    0     0   00    00    00   0000   0000   00   00   no
    7   1    0     0   00    00    00   0000   0000   00   00   no
    EON voices: [1, 2, 3, 4, 5, 7]     live voices: [0]
```

### 2.3 What is constant across all 67, and what is not

From `scratch/eon_presets.py` and `scratch/eon_driver_state.py` over the whole set:

| quantity | finding |
|---|---|
| `EDL $7D` | **5 in 67 of 67** — 80 ms. The delay never varies. |
| `ESA $6D` | **`0xD0` in 67 of 67** — echo buffer `$D000`. |
| `EFB $0D` | `0x46` ×61, `0x00` ×2, `0x64` ×2, `0x55` ×1, `0x5A` ×1 |
| `EVOL $2C/$3C` | equal left/right; `0x23` ×62, `0x00` ×2, `0x2D`, `0x32`, `0x28` ×1 each |
| `FIR` | identity `7F 00 …` ×65; the driver's set 1 `0C 21 2B 2B 13 FE F3 F9` ×2 |
| `NON $3D` | **nonzero in exactly 1 of 67** — `99 Tranquil Beach.spc`, `NON = 0xC0`, i.e. voices 6 and 7 replaced by the noise generator. Zero in the other 66. |
| `PMON $2D` | **zero in 67 of 67** |
| `FLG $6C` | values `0, 0x0E, 0x0F, 0x10, 0x16, 0x1A, 0x20`; in 66 the echo-write-disable bit is clear, i.e. **echo is running**; the single `0x20` is `99 The Package Opens....spc`, whose EON is `0x00` and EVOL `0x00` — echo configured off and protected |
| `EON $4D` | **38 distinct values**, from `0x00` (2 snapshots: `34 Land of Dwarves`, `99 The Package Opens....`) to `0xFF` (10 snapshots). Full list in `scratch/eon_driver_state.out.txt`. |

So: **the echo geometry (delay, buffer, wet level, feedback) is effectively one song-level preset for
the whole soundtrack; the per-song, per-channel part is exactly the EON mask.**

### 2.4 The caveat this section exists to state

**A snapshot is one instant.** A voice's EON bit is what was true at that moment — and two measurements
show that the moment can fall between the driver's own update and the DSP's:

* `dp $7E` (the driver's EON shadow) equals the DSP's `$4D` in **60 of 67**; `dp $81` (the echo
  bitmap, §3.4) equals it in **57 of 67**.
* In The Prelude's snapshot only **voice 0** has a nonzero voice block (`live`), while **six** voices
  are echo-enabled. The echo mask describes routing, not what is sounding: an echoed voice with no
  note on it contributes nothing audible at that instant.

Neither of those weakens "which voices are echo-enabled in this song", because the same mask is
re-built every frame from the sequence's own per-track commands; it does mean a single snapshot should
never be used as the *only* evidence for a per-track claim. §4 uses the sequence as well.

---

## 3. THE DRIVER'S RULE: who writes EON, and when

`scratch/eon_disasm.py` is a small SPC700 disassembler written for this question. Before any result
was trusted it was checked against text written by an earlier round, not against its own opinion —
both self-checks passed:

```
SELF-CHECK 1: ARAM $10E9 must be `MOV $F2,Y ; MOV $F3,A ; RTS` (docs/24 s2)
    $10E9: MOV $F2,Y              CB F2          <== DSP register select
    $10EB: MOV $F3,A              C4 F3          <== DSP data write
    $10ED: RTS                    6F
SELF-CHECK 2: ARAM $0C71 must be the dispatch sequence docs/24 s1.2 quotes
    $0C71: SBC A,#$D2             A8 D2
    $0C73: ASL A                  1C
    $0C74: MOV Y,A                FD
    $0C75: MOV A,!17EE+Y          F6 EE 17
    $0C78: PUSH A                 2D
    $0C79: MOV A,!17ED+Y          F6 ED 17
    $0C7C: PUSH A                 2D
    $0C7D: MOV A,Y                DD
    $0C7E: LSR A                  5C
    $0C7F: MOV Y,A                FD
```

### 3.1 The DSP port routine

```
    $10E9: MOV $F2,Y              CB F2    ; DSPADDR <- Y
    $10EB: MOV $F3,A              C4 F3    ; DSPDATA <- A
    $10ED: RTS                    6F
```

Every DSP register write in the driver is a call to `$10E9` with `Y` holding the register. There are
**31 such calls** in the driver (found by scanning for the bytes `3F E9 10`); the distinct registers
they select, with the operand that precedes each call, are:

```
Y=#$0C x2  Y=#$1C x2  Y=#$2D x1  Y=#$3D x1  Y=#$5D x1  Y=#$6C x2  Y=#$2C x2  Y=#$3C x2
Y=#$0D x2  Y=#$4D x2  Y=#$5C x6  Y=#$4C x1  Y=#$7D x1  Y=#$6D x1   plus 5 sites whose Y comes from
                                                                    a table or an expression
```

`Y=#$4D` appears twice — those are the only two sites that touch EON, and both are quoted next.

### 3.2 EON is written once per frame from a shadow

The per-frame mixer block, ARAM `$0861`–`$08B0` (this is the routine that also writes FLG, EVOL, EFB,
KOF and KON):

```
    $0861: BBS $7B.7,$086B        E3 7B 07     ; skip the FLG write on this pass if bit 7 is set
    $0864: MOV A,$8A              E4 8A        ; FLG shadow
    $0866: MOV Y,#$6C             8D 6C
    $0868: CALL !10E9             3F E9 10     ; FLG <- $8A
    $086B: CMP $7A,$7B            69 7A 7B     ; frame sync
    $086E: BEQ $0878              F0 08
    $0870: MOV Y,$FE              EB FE
    $0872: BEQ $0870              F0 FC        ; wait
    $0874: INC $7B                AB 7B
    $0876: BRA $0861              2F E9
    $0878: MOV A,$40              E4 40        ; EVOL source
    $087A: LSR A                  5C
    $087B: MOV Y,#$2C             8D 2C
    $087D: CALL !10E9             3F E9 10     ; EVOL_L <- $40 >> 1
    $0880: MOV Y,#$3C             8D 3C
    $0882: CALL !10E9             3F E9 10     ; EVOL_R <- $40 >> 1
    $0885: MOV A,$79              E4 79        ; EFB shadow
    $0887: MOV Y,#$0D             8D 0D
    $0889: CALL !10E9             3F E9 10     ; EFB <- $79
    $088C: MOV A,$7E              E4 7E        ; EON shadow
    $088E: MOV Y,#$4D             8D 4D
    $0890: CALL !10E9             3F E9 10     ; EON <- $7E        <==== THE EON WRITE
    $0893: ... (KOF <- $89, KON <- $88)
```

The second EON write is in a reset/init routine: `$109C: MOV A,#$00 / MOV Y,#$4D / CALL $10E9` —
EON cleared — immediately followed by `EFB <- 0`, `EVOL_L <- 0`, `EVOL_R <- 0` and then `EDL <- $7A`
and `ESA` computed from `$7A` (`$10B2`, `$10C1`). and the song-load path also clears it
(`$0826`–`$0828: MOV Y,#$3D` with `A = 0` in the power-on block at `$0800`–`$0834`, and the song-load
zeroing at `$1432`–`$1449` and `$17BD`–`$17D0`, which zero `$7E`, `$7F`, `$80`, `$81…$87`, `$89`, `$8A`).

### 3.3 Track `t` owns voice `t`

``` 
    $1530: MOV Y,#$01             8D 01
    $1532: MOV $8D,Y              CB 8D        ; $8D = 1  (voice 0's bit)
    $1534: MOV X,#$00             CD 00        ; X = 0, i.e. 2 * track 0
    $1536: MOV A,!2000+X          F5 00 20     ; low  byte of track pointer t  (ARAM $2000 + 2t)
    $1539: MOV $02+X,A            D4 02        ; -> dp $02+X   (channel t's sequence pointer)
    $153B: MOV A,!2001+X          F5 01 20     ; high byte
    $153E: MOV $03+X,A            D4 03
    $1540: BEQ $154C              F0 0A        ; a zero pointer = unused channel
    $1542: MOV $48+X,Y            DB 48        ; dp $48+X = 1  (channel active)
    ...
```

and the per-frame channel loop walks the eight channels with `X = 2t` and `$8D = 1 << t`:

```
    $0925: MOV A,X                7D           ; derive the voice's register block from X = 2t:
    $0926: XCN A                  9F           ;   XCN(2t) = (2t) << 4
    $0927: LSR A                  5C           ;   LSR      -> t << 4
    $0928: OR A,#$07              08 07        ;   OR #$07  -> (t<<4) | 7 = voice t's GAIN
    $092A: MOV Y,A                FD
    $092B: MOV A,#$B1             E8 B1
    $092D: CALL !10E9             3F E9 10     ; write it
    $0930: DEC Y / DEC Y / MOV A,#$00 / CALL !10E9   ; ... and ADSR1 of the same voice <- 0
    $0953: INC X                 3D
    $0954: INC X                 3D           ; X += 2  -> next channel
    $0955: ASL $8D                0B 8D        ; $8D <<= 1
    $0957: BNE $08FD              D0 A4        ; loop while $8D != 0  -> exactly 8 iterations
```

There is no voice allocator anywhere in this path: the assignment is fixed, one voice per track, in
order. (Notes for one track can still be spread over more voices in the *converted FF7* song, because
the FF7 driver allocates voices itself — that matters for the design in §6, not for the FF4 rule.)

### 3.4 `0xEA` and `0xEB` are per-channel, and they are what set EON

The handler table entry for `0xEA` is `$17ED + 2*(0xEA-$D2) = $17ED+48 = $0E2B`; for `0xEB` it is
`$0E47`. Quoted verbatim (the `destination, source` order for the `dp,dp` instructions is established
below this listing):

```
COMMAND $EA (EchoOn)  -> handler $0E2B
    $0E2B: CMP X,#$10             C8 10        ; X = 2 * track
    $0E2D: BCC $0E34              90 05        ; X < $10  -> the low  byte of the bitmap
    $0E2F: OR  $82,$8D            09 8D 82     ; $82 |= $8D     (tracks 8..15, unused here)
    $0E32: BRA $0E37              2F 03
    $0E34: OR  $81,$8D            09 8D 81     ; $81 |= $8D     <== SET this track's echo bit
    $0E37: CLR1 $8A.5             B2 8A        ; clear "disable echo write" in the FLG shadow
    $0E39: MOV $41,$40            FA 41 40     ; one EVOL shadow copied to the other (dp,dp puts the
                                               ;   DESTINATION second - see the note below this listing)
    $0E3C: MOV A,$78              E4 78        ; \
    $0E3E: EOR A,#$FF             48 FF        ;  |  see "not established" below
    $0E40: OR A,$81+X             24 81        ;  |
    $0E42: OR A,$82               04 82        ;  |
    $0E44: MOV $7E,A              C4 7E        ; /  $7E <- the EON shadow
    $0E46: RTS                    6F

COMMAND $EB (EchoOff) -> handler $0E47
    $0E47: MOV A,$8D              E4 8D
    $0E49: CMP X,#$10             C8 10
    $0E4B: BCC $0E52              90 05
    $0E4D: TCLR1 !0082            4E 82 00     ; $82 &= ~$8D
    $0E50: BRA $0E55              2F 03
    $0E52: TCLR1 !0081            4E 81 00     ; $81 &= ~$8D    <== CLEAR this track's echo bit
    $0E55: MOVW YA,$81            BA 81
    $0E57: BNE $0E5D              D0 04        ; if the whole bitmap is now zero ...
    $0E59: MOV $40,A              C4 40        ;   EVOL shadow <- 0
    $0E5B: SET1 $8A.5             A2 8A        ;   ... set "disable echo write" in the FLG shadow
    $0E5D: BRA $0E3C              2F DD        ; ... and fall into the same shadow computation
```

Three things are load-bearing here:

* **The bit being set is `dp $8D`, and it is the channel's own voice bit** — the same variable the
  channel loop doubles eight times (`$1530` starts it at 1, `$0955` shifts it). So `$81` accumulates
  exactly "the voices whose track turned echo on".
* **`0xEA` and `0xEB` are symmetric**, which is what fixes the operand order of the `dp,dp` group:
  `TCLR1 !0081` clears `A`'s bits from memory `$0081`, and it is paired with `OR $81,$8D`. If `09 8D 81`
  meant `$8D |= $81` the two handlers would not be inverses of each other. (This is also why a search
  that reads only the **first** operand byte of the `dp,dp` group misses every one of these writes:
  `MOV dp,#imm` puts the immediate first, `OR dp,dp` puts the destination second. Both orders are
  handled in `scratch/eon_dp_writers.py`.)
* **`$EB` on the last echoing track also sets FLG bit 5 and zeroes EVOL** — the driver does not merely
  stop routing to the echo unit, it protects the buffer and silences the wet path.

**Classification, with the evidence that decides it:**

| candidate | verdict | evidence |
|---|---|---|
| once at song load | **no** | the power-on block and the song loader *clear* EON (`$0826`–`$0828`, `$17CA`); the value is built by `0xEA`/`0xEB` commands afterwards |
| per ProgramChange (`0xDB`) | **no** | the `0xDB` handler path writes SRCN/ADSR/GAIN per voice; it never touches `$81`, `$82`, `$7E` or EON |
| per note | **no** | the note-on path writes KON/KOF shadows (`$094D` sets `$89 |= $8D`) and instrument registers; EON is untouched |
| **per channel, at any tick, and it sticks** | **yes** | `0xEA`/`0xEB` handlers above; the bitmap is set/cleared per channel; the per-frame mixer re-writes the DSP's EON from the shadow every frame |

It also **changes mid-song**: the sequences issue the commands inside the music. Measured per track for
the six songs in §4, `0xEA`/`0xEB` appear on individual tracks (Fight 1: `EB` on tracks 4, 5, 7;
Red Wings: `EB` on 5 and 6 and an `EA` on 6 later; Kingdom Baron: `EB` on 0 and 1, `EA` on 2–6).

### 3.5 Negative evidence for the idiom search the task asked for

The task suggested looking for the "select a voice register" idiom with `OR A,#$4D` — the pattern
`08 4D` — as the writer of EON. **It is not there, and the reason is structural:**

```
SEARCH 1 - every 'OR A,#$nn' (opcode 08) in ARAM
  total 08-nn pairs in 64 KiB ARAM: 69
  immediates seen: 00 02 04 05 06 07 08 18 1E 20 22 2E 54 58 5F 66 72 81 83 9C 9E A2 BE C0 C8 CD
                   D6 D8 D9 DA DF E0 E4 E8 EB F0 F1 FA FD FF
  OR A,#$4D  <-- NOT PRESENT
```

The idiom at `$0C4E`–`$0C57` and `$0925`–`$092A` is `MOV A,X ; XCN A ; LSR A ; OR A,#$0n ; MOV Y,A`,
which computes `(t << 4) | n` — a register **inside a voice's 16-byte block**, so `n` is 0..9. EON is a
*global* register at `$4D`; the per-voice idiom cannot express it, which is exactly why the driver
reaches EON by name (`MOV Y,#$4D`) and keeps a bitmap instead. The absence is therefore a finding about
the hardware layout, not a gap in the search.

### 3.6 One thing in this rule is NOT established, and is left un-established

The five instructions at `$0E3C`–`$0E44` read literally as
`$7E = ($78 ^ $FF) | mem[$81+X] | $82`. Tested against the snapshots that formula reproduces the DSP's
EON in **10 of 67** (the ten where `dp $78 = 0` and EON = `$FF`); substituting the other observed value
of `$78` (`0xC0`) gives 17 of 67, and `0xC1` gives 19 of 67. `dp $78` takes only `0x00` and `0xC0`
across the 67 snapshots, and no writer of `$7E` other than `$0E44` was found by a full-ARAM search that
handles both operand orders (`scratch/eon_dp_writers.py`) — so **one instruction in those 11 bytes is
being read wrongly**, or `$78` is a configuration byte written between the last EON computation and the
snapshot.

What that costs, and what it does not: the *conclusions* of this document do not depend on the algebra.
They rest on (a) the two handlers setting and clearing `dp $81` per channel, (b) the per-frame copy
`$7E -> $4D`, (c) track `t` owning voice `t`, and (d) the empirically exact agreement between the EON
mask and the set of `EA`-without-`EB` tracks in four songs. The algebra is recorded as unresolved rather
than smoothed over.

---

## 4. THE MAPPING: which tracks are echoed in the original

### 4.1 How it is derived

1. **Voice = track.** ARAM `$2000` holds the eight track pointers (`docs/24` §1.1); the loader at
   `$1530`–`$153E` maps pointer `t` to channel `X = 2t`; the channel loop derives voice `t`'s
   registers as `(t << 4) | n`. So EON bit `t` is track `t`.
2. **Sample id.** A track's `0xDB ProgramChange` operand is `0x40 + k`, and the ROM's per-song sample
   manifest at `0x02400F` (32 bytes per song, sixteen little-endian u16) has the sample id for program
   `0x40+k` as its k-th entry (`docs/24` §4). Read from the ROM directly by the probe.
   **Validation of that rule:** for ROM song 21 the probe reads the manifest as `4 1 7 0 …`, exactly
   the "4 1 7" that `docs/24` §4 recorded independently for The Prelude, and §1.3 of the same document
   says the same song's samples are 4, 1, 7.
3. **Echo.** `(EON >> t) & 1` from the snapshot, cross-checked against the `0xEA`/`0xEB` commands the
   track's own byte stream contains. The walk is a **reachability** walk (it follows both arms of `F4`
   jumps and `F5` loop-breaks, and the fall-through), so a track that loops internally does not hide
   the commands after its loop point. It does not model how many times a counted loop runs.

Command:

```powershell
python scratch\eon_track_map.py            # the six songs below
python scratch\eon_track_map.py "01 The Prelude" 21
```

### 4.2 The Prelude (ROM index 21) — full

```
01 The Prelude.spc   (ROM song index 21)
  DSP EON $4D = BE    driver shadow dp $7E = BE    bitmap dp $81 = BE    in agreement
  ROM manifest (0x0242AF): 4 1 7 0 0 0 0 0 0 0 0 0 0 0 0 0
  trk voice EONbit echoed notes  samples used                   D4    D5(fb,set)  EA/EB (reachable)
   0    0     0      no      256  4 harp                       70    55/0        -
   1    1     1      YES      27  1 strings                    -     -           EA@21A0
   2    2     1      YES      25  1 strings                    -     -           EA@21DE
   3    3     1      YES      28  1 strings                    -     -           EA@2218
   4    4     1      YES      17  1 strings                    -     -           EA@225B
   5    5     1      YES      30  7 flute                      -     -           EA@228C
   6    6     0      no      257  4 harp                       -     -           -
   7    7     1      YES     257  4 harp                       -     -           EA@2443
  echoed voices from the DSP image: [1, 2, 3, 4, 5, 7]
```

**The Prelude, concretely: tracks 1, 2, 3, 4 and 7 (harp and the three string layers) and track 5
(flute) are echoed; tracks 0 and 6 (the other two harp lines) are dry.** The EON mask is exactly the
set of tracks carrying `0xEA` and no `0xEB`. Musically this is the canon's three harp parts and the
echoed upper lines; the two dry harps are the attack-defining ones.

### 4.3 Fight 1 (ROM index 39) — the drum case

```
  DSP EON $4D = 4F    driver shadow dp $7E = 4F    bitmap dp $81 = 4F    in agreement
  ROM manifest (0x0244EF): 6 1 9 16 17 12 13 0 ...
   0    0     1      YES      95  6 trumpet                70    46/0    EA@2029
   1    1     1      YES     107  6 trumpet                -     -       EA@20C6
   2    2     1      YES      71  1 strings                -     -       EA@216C
   3    3     1      YES      71  1 strings                -     -       EA@21E0
   4    4     0      no      160  9 dbass                  -     -       EB@2256
   5    5     0      no      122  12 rsnare, 13 kick        -     -       EB@23C5
   6    6     1      YES      30  16 crash                 -     -       EA@2354
   7    7     0      no       11  17 phh                   -     -       EB@239B
  echoed voices from the DSP image: [0, 1, 2, 3, 6]
```

**Brass (0, 1), strings (2, 3) and the crash cymbal (6) echo; the bass drum / snare track (5) and the
hi-hat track (7) are explicitly turned off with `0xEB`.** That is a real musical use of per-channel
echo: reverb on the sustained and the cymbal, none on the kick and snare.

### 4.4 Kingdom Baron (20) and Red Wings (44) — exact; Prologue (1) and Theme of Love (19) — not

```
03 Kingdom Baron  EON 7C  shadow 7C  bitmap 7C  in agreement
   EB on tracks 0 (dbass) and 1 (rsnare); EA on 2,3 (strings), 4,5 (trumpet), 6 (strings)
   -> EON 7C = {2,3,4,5,6}   EXACT

02 Red Wings      EON 9F  shadow 9F  bitmap 9F  in agreement
   EA on 0,1,2 (trumpet), 3,4 (strings), 7 (crash); EB on 5 (dbass) and 6 (snare+timpani)
   -> EON 9F = {0,1,2,3,4,7}  EXACT

05 Prologue       EON 3F  shadow 07  bitmap 07  DISAGREE (DSP image differs from the shadow)
   EA reachable on all eight tracks (0-5 strings/trumpet, 6 crash, 7 timpani)
   -> the shadow says {0,1,2}; the DSP image says {0,1,2,3,4,5}

04 Theme of Love  EON 7C  shadow 03  bitmap 03  DISAGREE
   EA reachable on tracks 0-5 (0 flute, 1 harp, 2-5 strings); no EB found on any track
   -> the shadow says {0,1}; the DSP image says {2,3,4,5,6}, and bit 6 has no track at all
   (track 6 and 7 have zero pointers in this song's header)
```

Score: **exact in 4 of 6 songs.** The two disagreements are the *same* phenomenon and it is measurable:
the DSP image is what was written at the last frame boundary, the shadow is what the sequence has set
since. In Prologue the DSP image is *wider* than the shadow (bits 3,4,5 not yet cleared in the DSP
image) — consistent with `EB`s in those tracks having arrived after the last EON write. Theme of Love
is the same in the other direction and additionally has bit 6 set with no track 6 in the header, which
this document does **not** explain; it is listed in §7 rather than guessed at.

### 4.5 The general shape, which matters for the design

Across the six songs: **the echo mask is a property of the accompaniment/sustain tracks, and the
rhythm tracks are deliberately dry** (Fight 1, Red Wings, Kingdom Baron all issue `0xEB` on the
bass/kick/snare tracks). A conversion that turns the global switch off when any one track issues `EB`
therefore mutes the echo exactly on the songs that use it most selectively.

---

## 5. THE FF4 ECHO PRESETS (added to this task on request)

"Preset" in FF4 has five knobs. Four are **global to the song** and one is **per channel**:

| knob | S-DSP register | where the driver gets it | varies per song? |
|---|---|---|---|
| wet level | EVOL L/R `$2C`/`$3C` | `dp $40` >> 1, set by the sequence's `0xD4` | yes (5 values seen) |
| feedback | EFB `$0D` | `dp $79`, set by `0xD5` operand 1 | yes (5 values seen) |
| **filter** | FIR0–7 `$0F…$7F` | **coefficient set at ARAM `$1891`**, selected by `0xD5` operand 2 | yes (2 images seen) |
| delay | EDL `$7D` (+ buffer ESA `$6D`) | `dp $7A`; `ESA` computed from it | **no — 80 ms in 67/67, buffer `$D000` in 67/67** |
| which voices | EON `$4D` | the per-channel bitmap `dp $81`/`$82` | yes (38 masks) |

### 5.1 The driver's FIR coefficient sets — FF4 really has echo presets

`$D5`'s second operand is not a coefficient; it is an **index into a table of 8-byte FIR coefficient
sets at ARAM `$1891`**. The `0xD5` handler reads it:

```
COMMAND $D5 (EchoFeedbackFIR) -> handler $0E0B
    $0E0B: MOV $79,A              C4 79        ; EFB shadow <- operand 1
    $0E0D: CALL !1082             3F 82 10
    $0E10: CALL !0C85             3F 85 0C     ; fetch the next operand byte  (the FIR set index)
    $0E13: ASL A / ASL A / ASL A  1C 1C 1C     ; index * 8
    $0E16: MOV Y,A                FD
    $0E17: MOV X,#$0F             CD 0F        ; first FIR register, $0F
    $0E19: MOV A,!1891+Y          F6 91 18     ; <== the coefficient set table
    $0E1C: MOV $F2,X              D8 F2
    $0E1E: MOV $F3,A              C4 F3        ; write the tap
    $0E20: MOV Y,!607D+X          FC 7D 60
    $0E23: ADC A,#$10             88 10        ; next FIR register: $0F, $1F, ... $7F
    $0E25: MOV X,A
    $0E26: BPL $0E19              10 F1        ; loop while bit 7 clear
```

The table's full contents, read from three snapshots (identical in all three — it is driver data):

```
set 0: 7F 00 00 00 00 00 00 00    sum +127   <== identity filter: a plain delay line, no colouring
set 1: 0C 21 2B 2B 13 FE F3 F9    sum +128   a real 8-tap colouring filter
set 2: 58 BF DB F0 FE 07 0C 0C    sum   -1
set 3: 34 33 00 D9 E5 01 FC EB    sum  +13
```

(the 24 bytes after set 3 are the note-length table `C0 90 60 48 …` that `docs/24` §1.2 documents at
`$18B1`, which is what fixes the table's extent at four sets.)

**And the presets are used.** Measured across all 67 snapshots, the live FIR registers are the identity
image in 65 and **set 1** in two:

```
DISTINCT FIR COEFFICIENT IMAGES ACROSS ALL 67 SNAPSHOTS:
  7F 00 00 00 00 00 00 00   x65
  0C 21 2B 2B 13 FE F3 F9   x2    23 Golbez, Clad in Dark.spc, 39 The Big Whale.spc
```

and the sequence walk finds the matching command on track 0 of both of those songs — the loop closes:

```
23 Golbez, Clad in Dark    trk 0: D4 70   D5(fb,set) 46/1   EA@2025
39 The Big Whale           trk 0: D4 70   D5(fb,set) 46/1   EA@2029
```

So **FF4's echo presets are: set 0 (identity — a slapback) for the whole soundtrack, set 1 (a coloured
filter) for two songs.** The other two sets exist in the driver and are never selected by any of the 67
snapshots on this machine (that is a statement about these songs, not about the driver's capability).

### 5.2 The measured preset table

```powershell
python scratch\eon_presets.py
```

```
DISTINCT FULL ECHO CONFIGURATIONS (EVOL_L, EVOL_R, EFB, EDL, ESA, FIR): 7
  EVOL 23/23 EFB 46 EDL 5 (80 ms) ESA D0 FIR 7F 00 00 00 00 00 00 00   x59  02 Red Wings, 03 Kingdom Baron, ...
  EVOL 23/23 EFB 46 EDL 5 (80 ms) ESA D0 FIR 0C 21 2B 2B 13 FE F3 F9   x2   23 Golbez, Clad in Dark, 39 The Big Whale
  EVOL 00/00 EFB 00 EDL 5 (80 ms) ESA D0 FIR 7F 00 00 00 00 00 00 00   x2   34 Land of Dwarves, 99 The Package Opens....
  EVOL 23/23 EFB 55 EDL 5 (80 ms) ESA D0 FIR 7F 00 00 00 00 00 00 00   x1   01 The Prelude
  EVOL 2D/2D EFB 64 EDL 5 (80 ms) ESA D0 FIR 7F 00 00 00 00 00 00 00   x1   40 Another Moon
  EVOL 32/32 EFB 64 EDL 5 (80 ms) ESA D0 FIR 7F 00 00 00 00 00 00 00   x1   44 Epilogue (part 1)
  EVOL 28/28 EFB 5A EDL 5 (80 ms) ESA D0 FIR 7F 00 00 00 00 00 00 00   x1   ff4origin

EVOL_L  23 x62, 00 x2, 2D x1, 32 x1, 28 x1        EFB  46 x61, 00 x2, 64 x2, 55 x1, 5A x1
EVOL_R  23 x62, 00 x2, 2D x1, 32 x1, 28 x1        EDL  05 x67        ESA  D0 x67
```

**In one sentence: the FF4 echo preset is a single 80 ms delay line, identity-filtered, at ~27% wet
(EVOL 35 of 127), fed back at 55% (EFB 70 of 127), with echo enabled on a per-voice mask — and two
songs swap the identity filter for coefficient set 1.**

### 5.3 What the project currently does with those presets

```powershell
build-ui\tools\psfinfo.exe --ff4-echo "I:\music work\spc\ff4\01 The Prelude.spc"
```

```
  snapshot  : FLG 0x00 echo ENABLED, EDL 5 = 80.0 ms, EFB 85 of 127 (66.9%), EVOL 35/35, ESA 208,
              FIR 127 0 0 0 0 0 0 0
  sequence  : D4 x1, D5 x1, EA (echo on) x6, EB (echo off) x0
              last D4 volume 70, last D5 feedback 85, FIR set 0

  FF4 (S-DSP echo)                   | PSX (8Cetra reverb)
  echo volume 70/127 (EVOL)          | 0xEA ReverbDepth 5644 of 10240 (55.1% wet)
  echo feedback 85/127 (EFB)         | NOT CONVERTED - the PSX reverb has no feedback register
  FIR set 0 (8 taps)                 | NOT CONVERTED - the PSX reverb has no user filter at all
                                     |   this song's set is [N,0,0,0,0,0,0,0]: a gain, so nothing is lost
  echo delay 80 ms (EDL 5)           | reverbType 6 'Half Echo', longest path 79.9 ms
  echo enable (FLG bit 5 / EA, EB)   | 0xC2 ReverbOn (the snapshot has it on)
```

So the three song-level knobs are treated as follows today (all in
`core/src/codec/snes/akao_snes_v1.cpp`):

* **EVOL** → `0xEA ReverbDepth`, rescaled full-scale-to-full-scale (`case 0xD4`, lines 747-783, with
  `ff4EchoToPsx` at 1751). Correct in kind.
* **EDL** → the PSX preset, chosen by nearest delay extent (`decodeSpcToFf7`, 1958-1991, reading
  `dsp[0x7D]`, and `psxReverbInfo` at 1714). "Half Echo", 79.9 ms vs FF4's 80 ms.
* **EFB and FIR** → dropped, with a diagnostic (`case 0xD5`, lines 784-800). The PSX reverb has no
  feedback register and no user filter; the nearest-extent preset's own comb coefficients stand in.
* **EON** → **not read at all** by the conversion; the per-track `0xEA`/`0xEB` become the global
  `0xC2`/`0xC3` of §6.

The FIR loss is smaller than it sounds *for 65 of 67 songs* (the identity filter is a gain of +127/128,
so nothing is coloured) and larger for the two set-1 songs, whose whole character is that filter.

---

## 6. THE DESIGN — **APPLIED 2026-10-16** (the per-voice send described here, with one simplification)

> **STATUS.** Everything below was written as a specification in the round that only converted the
> commands per track. The engine half (options (a)+(b2)) shipped on 2026-10-16 after the user reported
> the audible consequence: *"There's EOFF commands later in the song, I think it takes effect in the PSF
> exportation but it's not shutting off the reverb send in the sequencer."* See **§6.4** for what
> shipped, the measurements, and the one place this document's earlier assumption was wrong (the PSX SPU
> DOES have a per-voice reverb-enable register — EON is `1F801D98h/9Ah`, the exact analogue of the S-DSP's
> `$4D` — so no new format cue was needed after all: the existing per-track `0xC2`/`0xC3` are the register
> writes).

Nothing below has been implemented. `core/src/play/player.cpp` and everything under `ui/` belong to
another writer active in this session; this section is the specification, not the change.

### 6.0 Where the conversion stands today, quoted

```cpp
// core/src/codec/snes/akao_snes_v1.cpp:950-955
    case 0xEA:
      push0(0xC2, Category::Control, "ReverbOn");
      break;
    case 0xEB:
      push0(0xC3, Category::Control, "ReverbOff");
      break;
```

`push0` writes into **this track's** event stream. The player then treats the pair as global state:

```cpp
// core/src/play/player.cpp:900-908  (the cue carries the track ... )
        case 0xC2:  // ReverbOn
          cues_.push_back(Cue{frameOf(e.tick), CueKind::Reverb, track, 1, -1});
        case 0xC3:  // ReverbOff
          cues_.push_back(Cue{frameOf(e.tick), CueKind::Reverb, track, 0, -1});
        case 0xEA:  // ReverbDepth
          cues_.push_back(Cue{frameOf(e.tick), CueKind::Reverb, track, 2, <depth>});

// core/src/play/player.cpp:1290-1298  ( ... and the application ignores it )
    case CueKind::Reverb:
      if (cue.a == 0) {
        songReverbEnabled_ = false;
        reverb_.setEnabled(false);
      } else if (cue.a == 1) {
        songReverbEnabled_ = true;
        reverb_.setEnabled(true);
      }
      if (cue.b >= 0) reverb_.setDepth(static_cast<std::uint16_t>(cue.b));

// core/src/play/player.cpp:2478-2496  ( ... because the reverb is a global effect on the summed mix )
    if (reverb_.enabled()) {
      std::int16_t* out = interleaved + done * 2;
      for (std::size_t f = 0; f < chunk; ++f) {
        const float dryL = static_cast<float>(out[f * 2]) / 32768.0f;
        ...
        reverb_.process(dryL, dryR, &wetL, &wetR);
```

**The defect this document was commissioned to explain, stated exactly:** the cue already records
`track`; nothing reads it. Each track's `0xEA`/`0xEB` therefore writes one global boolean, and the
result is decided by which of the song's EA/EB commands is **last in global tick order**. Fight 1
(`EB` on 4, 5, 7; `EA` on 0, 1, 2, 3, 6) has five tracks asking for echo and three turning it off for
everyone. Per-channel echo cannot be expressed by a global switch, and no ordering of the existing
commands fixes it.

### 6.1 Option (a) — a player-side per-track reverb send (**NOT APPLIED**)

**What it is.** Our own model, because the PSX SPU has no per-voice echo bit (the S-DSP does — that is
exactly what EON is, and the PSX's reverb is one global network): give each track a *send level* into
the shared reverb, and mix `dry + send × wet` instead of `dry + wet`. The S-DSP's structure is "voices
contribute to one echo line, the line's output comes back through a filter and a wet volume" — so a
per-voice send into a shared reverb network is the closest faithful analogue, not a compromise.

**What it needs, exactly:**

| step | file : function | what changes |
|---|---|---|
| 1 | `core/src/chip/spu_voice.cpp` : `mixFrame` (line 228) and `render` (line 239) | both sum all voices into one stereo pair (`for (Voice& voice : state.voices) { left += vl; right += vr; }`, lines 254-260). They must additionally accumulate a **send bus** weighted by the voice's send level. |
| 2 | `core/include/akseq/chip/spu_voice.h` : `struct Voice` (line 92) | one new field, e.g. `reverbSend` (0 = dry, 1 = full send), defaulting to 0 so nothing changes until a cue sets it. |
| 3 | `core/include/akseq/chip/spu_voice.h` : `struct ChipState` (line 196) | somewhere for the send bus to land, e.g. `Frame reverbSendFrame` or two accumulators, read by the player. |
| 4 | `core/src/play/player.cpp` : `Player::apply` (the `CueKind` switch around 1990-2060) | handle the new cue: resolve the voice as `voiceOfTrack_[cue.track]` — the `noiseMask_` / `pitchModMask_` block at lines 2045-2057 already turns a per-track command into one per-voice hardware bit, and is the precedent to follow |
| 5 | `core/src/play/player.cpp` : `applyModulationCue` (1290) | set the send level, so a seek/loop replay restores it (the comment at 1287-1289 explains why the reverb must live here) |
| 6 | `core/src/play/player.cpp` : `resetToFrame` (around 2211) | reset the send levels with the rest of the reverb state |
| 7 | `core/src/play/player.cpp` : the render block (2478-2496) | feed the **send bus** to `reverb_.process` instead of the full dry mix; keep the dry mix as it is |
| 8 | `core/src/codec/snes/akao_snes_v1.cpp` : `case 0xEA` / `case 0xEB` | emit the new per-track send cue instead of (or beside) `0xC2`/`0xC3` |

Step 8's emitter must know which FF7 command number to write, and there is **no spare number sitting
unused** — the walker writes into the FF7 format, so the choice has to be made against the FF7 command
table (the FF4→FF7 map is `docs/24` §2; the FF7 side's own numbers are the ones
`core/src/codec/akao/` decodes, and an unused-in-practice opcode is not the same thing as a free one).
This is the main reason (a) is a bigger change than (b): it is a small format addition that has to be
made in the codec, the encoder and the player together, not an FF4-specific special case.

**What it can express:** "track 3 is echoed, track 4 is dry", per tick, following the sequence's own
`0xEA`/`0xEB`; a track that turns echo off mid-song goes dry without silencing anyone else; the crash
cymbal on track 6 of Fight 1 can be wet while the kick on track 5 stays dry.

**What it cannot express:** the *global* knobs stay global, exactly as on the hardware — EDL, ESA, FIR
and (on the S-DSP) EFB are one setting for the whole chip, and FF4 never varies them per voice anyway.
Nor can it reproduce the *ordering subtlety* that on the S-DSP an echoed voice's output enters a single
delay line whose feedback returns to the mix — a real per-voice send into the PSX reverb network is the
same shape, but it is not bit-exact, and no claim of bit-exactness should be made.

**Risk, and the risk is real:** the FF4 track → voice mapping is fixed (`voice = track`), but the
**converted FF7 song** does not have that property in general. `Player` has
`voiceOfTrack_` (`player.cpp:177-180`, set by `1570`, used at `1583`, `1596`, `1601`,
`lastNoteVoiceOfTrack_`), and for FF4 conversions the primary assignment is 1:1
(`player.cpp:191` — "*primary voices are mapped 1-to-1 to `voiceOfTrack_[i] = i`*"), which is exactly
this feature's assumption. Any song where a track's notes spill onto secondary voices (the comment at
1654-1659 describes the PMON pairing path) would need the send applied to the *actual* voice of each
note, i.e. `lastNoteVoiceOfTrack_[track]`, and that value changes per note. **A send keyed only by
`voiceOfTrack_[track]` would be silently wrong on such a song** — the check for that is the thing to
build first, not last.

### 6.2 Option (b) — importer-side gating of the global switch (**NOT APPLIED**)

Two variants, in increasing order of usefulness.

**(b1) Minimum fix: stop letting one track turn the song's echo off, and gate on the song.**

* `core/src/codec/snes/akao_snes_v1.cpp`, `case 0xEA` / `case 0xEB` (950-955):
  * `0xEB` emits **nothing** (it clears a bit in a mask, not a global switch);
  * `0xEA` sets a bit in that mask;
  * the mask is turned into cues once, at a point where the song's own union is known — e.g. the first
    tick at which the mask is non-empty, and a single `0xC3` at the first tick after which it is empty
    again for the rest of the song.
* The union is best computed from the **sequence** (every track is already walked by the importer, so
  the `EA`/`EB` per track are in hand) rather than from the snapshot's EON, because the snapshot is one
  instant (§2.4).
* `decodeSpcToFf7` (1958-1991) already has the whole `.spc`, so `spc.value.dsp[0x4D]` is available as a
  cross-check for the song-level "is echo on at all" decision, and it already reads one DSP register
  (`dsp[0x7D]`) for the delay — the plumbing exists.

**What (b1) fixes:** the user-visible complaint in its loudest form — a song whose strings and crash
are meant to be wet currently loses all reverb whenever the bass track's `0xEB` lands last. After (b1),
`songReverbEnabled_` is true for the whole of Fight 1, Red Wings and Kingdom Baron instead of depending
on command order.

**What (b1) cannot express:** "some channels" — at all. Every voice stays equally wet; the dry rhythm
tracks get reverb. It also cannot express a song that genuinely turns echo off for a section and back
on, unless the union is computed per section rather than per song.

**Risk:** gating on the *snapshot* would make the whole song wet or dry based on one instant of a
song's life (Theme of Love's DSP image says `$7C`, its shadow says `$03` — a `(b1)` implemented from the
wrong one of those two gets a different answer). Gate on the sequence union.

**(b2)** If the player gains (a), the importer emits the per-track send cue from each track's own
`EA`/`EB` **and** keeps a song-level enable: the song-level decision is (b1)'s, the per-track
distribution is (a)'s. They are complements, not alternatives.

### 6.3 Recommendation

**Do (b1) first, then (a); do not do (a) alone.** The reasons, in order of weight:

1. **(b1) is a few lines in one file this round already owns, and it removes the defect that matches
   the user's report.** The visible failure is "reverb is not triggering" — and today that is caused by
   the *global* switch being driven by the last command across all tracks. (b1) alone makes reverb
   present for the whole song; it will be too wet on the rhythm tracks, which is a much smaller error
   than no reverb on the strings.
2. **(a) is the correct model and the only way to express the original**, but it touches the chip's
   mix path and adds a cue kind, in files owned by another writer this session, and it carries the
   genuine voice-assignment risk described above. It should not be bolted on without the
   "which voice is this track actually using" check.
3. **(b) without (a) can never be right, and (a) without (b) would be wrong in the union** — the
   importer currently emits a *global* cue per track, so per-track sends alone would leave the song
   enabled/disabled by command order. Ship (b1) and schedule (a).
4. **Whatever ships, the FIR/EFB loss should be re-examined for the two set-1 songs** (Golbez, The Big
   Whale, §5.1). Their echo character is entirely a filter the PSX cannot load; the honest options are
   to document that, or to approximate set 1 by choosing a different PSX preset for those two songs
   specifically. That is a separate, cheap decision and it is **NOT APPLIED** here.

---

### 6.4 WHAT SHIPPED (2026-10-16) — the per-voice send, and the measurement that pins it

**The engine change, in the register's own terms.** The PSX SPU has a per-voice EON bit
(`1F801D98h/9Ah`, 24 bits, bit N = voice N feeds the reverb input) — this document's §6.1 said the PSX
had no such bit and that a "send level" would be our own model. That sentence was wrong, and it is
recorded here rather than quietly deleted: the bit exists, and the FF7 driver's per-track `0xC2`/`0xC3`
write exactly it. So the conversion needed **no new opcode**; the file already carried the correct
per-track commands, and the defect was entirely in the engine.

What changed:

| file | change |
|---|---|
| `core/include/akseq/chip/spu_voice.h` | `Voice::reverbSend` (the EON bit); `ChipState::reverbSendMask` + `setReverbSendMask`; a second `Decimator` for the send bus; `render()` gained an optional `reverbSend` out-parameter. |
| `core/src/chip/spu_voice.cpp` | `render()` sums a **send bus** over the voices with EON set, applies the main volume to it exactly as to the dry mix, and decimates it in lockstep with the dry path. With every voice sending, the bus is **sample-for-sample the dry output**, so songs that never turn echo off are bit-identical to before. |
| `core/src/play/player.cpp` | the `0xC2`/`0xC3` cue sets the track flag **and** the voices' EON bits (`applyTrackReverbSend`, which covers the primary, the 0xF8 alternate and the 0xF4 layer); a note-on latches the track's current bit onto whichever voice it keys; seek/loop replay and rewind restore the bits; the reverb input is now the send bus instead of the full dry mix. |
| `core/include/akseq/play/player.h` | `Player::trackReverbSend(track)` — the per-track getter a check can read, beside `songReverbEnabled()` which stays the OR (does the effect run at all). |

**The measurements.** New checks, each shown to fail against the old engine:

* `tests/reverb_bypass.cpp` [6]: reverb soloed, so the output IS the wet bus. Two tracks sound, track 0
  opens with `0xC3`, track 1 with `0xC2`. With the fix, the render is **identical sample-for-sample**
  to a render in which track 0 never played — 0 of 176400 samples differ; before the fix **174212 of
  176400 differed**, i.e. track 0 was in the wet mix. The non-vacuity control (track 0 with `0xC2`
  instead) differs on 174212 samples, so the equality is not a dead bus.
* `tests/ff4_import.cpp` [8c]: **The Final Battle** converted from the cartridge, Player seeked to tick
  10900 and rendered past 11136. The four channels whose own stream carries `0xC3` at 11136 read
  `trackReverbSend == false`, channels 7–8 (which never sent `EB`) still read `true`, and the song-level
  OR still reads ON; after the `0xC2` at 12288 the same four read true again. A single global switch
  cannot report both halves at once, which is exactly the old-model failure.
* The existing per-track-cue pin ([8]) now also covers song 7: enables `{0,1,2,3,6,7}`, disables
  `{0,1,2,3,4,5}` — re-derived from the SPC snapshot's own `EA`/`EB` census, not copied.

**Full bar at the time of shipping:** `ctest --test-dir build-ui` 85/85 pass (the one mid-round
`playback_window` SEGFAULT was the send-bus scratch array making `sizeof(Player)` too large for a stack
construction — it is a heap vector now, with the reason recorded at the member).

## 7. WHAT IS STILL UNKNOWN

Filled honestly; each item says what would settle it.

1. **The algebra at ARAM `$0E3C`–`$0E44`.** Five instructions read literally as
   `$7E = ($78 ^ $FF) | mem[$81+X] | $82`, which reproduces the measured EON in 10 of 67 snapshots and
   in 17/19 when `$78` is assumed to be its other observed value. One instruction in those eleven bytes
   is therefore being read wrongly, or `$78` is written between the last EON computation and the
   snapshot. *What would settle it:* an instruction-level trace (the driver is emulatable — the ROM
   path already runs it elsewhere in this project), or an assembler-level reassembly of the block.
   **No conclusion in this document depends on it.**
2. **Theme of Love's EON bit 6 with no track 6.** Its header has zero pointers for tracks 6 and 7, yet
   the DSP image has bit 6 set. Possible causes this document did **not** distinguish: a stale DSP
   image from a moment when the driver's bitmap differed, or a channel whose state survived a
   song change. *What would settle it:* two snapshots of the same song at different times, or a trace.
3. **Whether EFB/EVOL/FIR change mid-song.** One snapshot per song cannot see a mid-song change. The
   `psfinfo --ff4-echo` counts (`D4 x1, D5 x1` for each of the three songs) suggest the values are set
   once, but that count comes from the same single pass and is not independent evidence. *What would
   settle it:* the importer's own full walk emitting per-tick D4/D5 events, or a second snapshot per
   song.
4. **Whether the FIR set operand can be >3.** The table holds four sets and the handler indexes it by
   `operand * 8` with no bounds check; a `D5` with operand 4 would read past the table into the
   note-length table at `$18B1`. No snapshot on this machine does it. *What would settle it:* a scan of
   all songs' `D5` operands, which the probe already collects (`D5(fb,set)` column) — the six songs
   checked show `set` = 0 or 1 only.
5. **The voices actually sounding at snapshot time.** The Prelude's snapshot has six echo-enabled
   voices and one live voice, so "which channels are audible with echo" cannot be read from one
   snapshot. Everything in §4 about *routing* is solid; a claim about *simultaneous wet voices* would
   need a render or several snapshots.
6. **The `$8D` bit for channels ≥ 8.** Both handlers branch on `X >= $10` and write to a second bitmap
   byte `$82`, which implies the driver can address at least 16 channels. These songs use 8 tracks, so
   that path is never taken (and `dp $82` is 0 in 62 of 67). It is unknown whether a 9th–16th channel
   exists in the driver's design (FF4 has an 8-voice chip, so the extra bits may be for a second
   driver bank). *What would settle it:* a song with more than 8 track pointers, which the format does
   not appear to have.

---

## 8. Probe index (every command this document's figures came from)

| file | what it does |
|---|---|
| `scratch/eon_dsp_dump.py` | per-voice EON/NON/PMON + FLG/EFB/EVOL/ESA/EDL/FIR for named or all snapshots |
| `scratch/eon_driver_state.py` | the same across all 67 plus the driver's live direct-page echo variables, with the agreement counts |
| `scratch/eon_presets.py` | the driver's FIR coefficient-set table, every snapshot's live echo configuration, the distinct-configuration table and the histograms |
| `scratch/eon_disasm.py` | SPC700 disassembler with two external self-checks, a `dp:XX` writer search and a `h:CMD` handler-table lookup |
| `scratch/eon_dp_writers.py` | writers of a direct-page byte, with both `dp,dp` and `dp,#imm` operand orders |
| `scratch/eon_driver_search.py` | the `OR A,#$4D` negative-evidence search over all 64 KiB of ARAM |
| `scratch/eon_track_map.py` | track → voice → sample id → echoed, per song, with a reachability walk for `EA`/`EB` |

Saved output for every figure quoted above: `scratch/eon_dsp_dump.out.txt`,
`scratch/eon_driver_state.out.txt`, `scratch/eon_presets.out.txt`, `scratch/eon_driver_search.out.txt`,
`scratch/eon_dp_writers.out.txt`, `scratch/eon_track_map.out.txt`, `scratch/eon_handlers.out.txt`,
`scratch/eon_dispatch.out.txt`, `scratch/eon_write_sites.out.txt`, `scratch/eon_disasm_a.out.txt`,
`scratch/eon_disasm_b.out.txt`, `scratch/eon_golbez.out.txt`, `scratch/eon_bigwhale.out.txt`.

### Sources

* [SNESdev Wiki — S-DSP registers](https://snes.nesdev.org/wiki/S-DSP_registers) — the register
  addresses, the EON/NON/KON bit orders, and FLG's bit layout.
* The FF4 driver binary inside `I:\music work\spc\ff4\*.spc` at ARAM `$0800` — disassembled here, not
  cited: the DSP write routine `$10E9`, the per-frame echo block `$0861`–`$08B0`, the song loader
  `$1530`–`$155E`, the channel loop `$0925`–`$0957`, the `0xEA`/`0xEB` handlers `$0E2B`/`$0E47`, the
  `0xD5` handler `$0E0B`, and the FIR coefficient sets at `$1891`.
* `docs/24-ff4-snes-akao-reference.md` — the track pointer layout (§1.1), the dispatch and DSP routine
  (§1.2), the FF4 command set (§2), the sample manifest and its positional rule (§4), and §10's
  statement of the discrepancy this document supplies the evidence for.
* `core/src/codec/snes/akao_snes_v1.cpp`, `core/src/play/player.cpp`, `core/src/chip/spu_voice.cpp`,
  `tools/psfinfo/main.cpp` — read only, for §5.3 and §6.

---

## 8. Hardware verification (Mesen 2 MCP) - corrections and confirmations

Whoever reads this next should know which parts of this document survived the emulator. The full evidence is
in **scratch/mesen_verify_report.md** (headless mesen-mcp sessions, `--testRunner`, no window).

CONFIRMED: the per-channel model, and the mask predictions for every song in section 4 (Red Wings `9F`,
Fight 1 `4F`, Theme of Love `3F` measured live); `dp $7E == EON` in every sampled frame, i.e. the per-frame
mixer copy at ARAM `$0890` is real; and the section 7 "stale DSP image" explanation for Theme of Love's bit 6,
which the live mask resolves (no bit-6 rule needed).

REFUTED: **section 7.6's claim that the `$82` path is never taken.** 99 Crickets live has one track pointer,
zero `0xEA`/`0xEB`, and EON = dp `$7E` = dp `$82` = dp `$78` = `0xC0`, with voices 6 and 7 sounding - the
`X >= $10` path runs. Consequently **"track t owns voice t" is not universal**: it holds for the six songs in
section 4 (verified per-voice against each track's census operands) but not for that jingle, so anything built
on the 1:1 assumption needs the exception handled. The `$82` writer is unidentified.

NOT OBSERVED: a mid-song EON transition. EON was constant across 375 / 781 / 1283 frames in the three songs
captured, so section 3's "set and cleared mid-song" rests on the snapshot differences (38 -> 37 distinct masks)
and the handler bytes, not on a captured transition. A full-loop capture would settle it.
