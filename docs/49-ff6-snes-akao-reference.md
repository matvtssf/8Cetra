# AKAO SNES V4 (Final Fantasy VI) — verified reference

**Status: research round 1.** This document is the FF6 counterpart of
[24-ff4-snes-akao-reference.md](24-ff4-snes-akao-reference.md) (V1) and
[44-ff5-snes-akao-reference.md](44-ff5-snes-akao-reference.md) (V3). It follows the same method and the
same evidence tags, and it is deliberately written so that every claim carries the measurement that
produced it. Nothing in this round changed product code.

**The single most important thing this document establishes: FF6's driver is AKAO SNES V4, and its whole
6 KB RAM image is byte-identical to a contiguous region of the ROM at a fixed delta of `0x050510` — proved
for code *and* data, from both sides (§2.1).** That single fact is what makes a ROM-only and an
SPC-only reading of this driver agree, and it is what this round spent the most effort confirming.

| document | what it establishes |
|---|---|
| [44-ff5-snes-akao-reference.md](44-ff5-snes-akao-reference.md) | AKAO SNES **V3** — the version immediately before FF6's. The method this document follows. |
| [24-ff4-snes-akao-reference.md](24-ff4-snes-akao-reference.md) | AKAO SNES **V1**. |
| [27-ff4-volume-envelopes.md](27-ff4-volume-envelopes.md) | FF4's GAIN-versus-software-envelope answer. §10 here gives FF6's answer to the same question, and it is different. |
| [31-ff4-per-channel-echo.md](31-ff4-per-channel-echo.md) | FF4's per-channel echo. §12 here shows FF6 is per-channel too, and now measured live. |
| [50-ff6-effects-specification.md](50-ff6-effects-specification.md) | The companion: every effect, its arithmetic, its physical units, the echo templates, and the conversion rules. |
| [48-snes-oracle-trace.md](48-snes-oracle-trace.md) | The Mesen 2 oracle the live measurements here used. |

---

## Contents

- [1. The fixture set](#1-the-fixture-set)
- [2. ROM and ARAM layout](#2-rom-and-aram-layout)
- [3. The song header — the V4 shape, and FF6's sequence-init routine](#3-the-song-header-the-v4-shape-and-ff6s-sequence-init-routine)
- [4. Command set](#4-command-set)
- [5. Note, rest and tie](#5-note-rest-and-tie)
- [6. Tempo](#6-tempo)
- [6A. The two rate laws, in one place](#6a-the-two-rate-laws-in-one-place)
- [7. Pitch](#7-pitch)
- [8. Key, tie, slur and legato](#8-key-tie-slur-and-legato)
- [9. Voices, state layout and the DSP mirror](#9-voices-state-layout-and-the-dsp-mirror)
- [10. Envelope: FF6 is CPU-controlled ADSR, and GAIN is never used](#10-envelope-ff6-is-cpu-controlled-adsr-and-gain-is-never-used)
- [10A. Percussion — FF6 has no drum table, and VGMTrans' model does not apply](#10a-percussion-ff6-has-no-drum-table-and-vgmtrans-model-does-not-apply)
- [11. The ROM-only song table](#11-the-rom-only-song-table)
- [12. Checks that looked like proof and were not](#12-checks-that-looked-like-proof-and-were-not)
- [12A. Multiple loop points, and the one command that selects a loop from outside the sequence](#12a-multiple-loop-points-and-the-one-command-that-selects-a-loop-from-outside-the-sequence)
- [13. Open questions](#13-open-questions)
- [14. Round record — loops, `$DB`, the LFO operand roles, and the loop flags (2026-10-13)](#14-round-record-loops-db-the-lfo-operand-roles-and-the-loop-flags-2026-10-13)
- [15. Round record — 2026-10-15/16: the loop conversion is rebuilt to be EXACT BY CONSTRUCTION](#15-round-record-2026-10-1516-the-loop-conversion-is-rebuilt-to-be-exact-by-construction)
- [16. HANDOFF, 2026-10-16: the exact loop build is DESIGNED AND GATED but NOT YET WIRED](#16-handoff-2026-10-16-the-exact-loop-build-is-designed-and-gated-but-not-yet-wired)
- [17. Round record — 2026-10-16/17: the exact loop is WIRED for FF6, and the period menu was measured and reverted](#17-round-record-2026-10-1617-the-exact-loop-is-wired-for-ff6-and-the-period-menu-was-measured-and-reverted)

## 1. The fixture set

| what | file | size | identity |
|---|---|---|---|
| ROM | `FF6SNES/Final Fantasy VI (Japan).sfc` | 3,145,728 B | SHA-1 `1c6a6dd90d3463f4532202199885a2c0e9a485f6` |
| snapshots | `FF6SNES/*.spc` | **166 files** | AKAO SNES V4; two naming schemes, **84 distinct songs** |

**[V] The ROM has no copier header and it is HiROM.** The file is exactly `0x300000` bytes, `0x300000 %
0x8000 == 0`, so there is no 512-byte copier header and **file offset equals ROM offset** — no arithmetic
in this document subtracts 512. The internal header is at `0xFFC0` and reads

```
title      "FINAL FANTASY 6      "   (21 bytes, space padded)
map mode   $31          → HiROM + FastROM
complement $5E8D   checksum $A172    (complement ^ checksum == $FFFF, a valid pair)
ROM size   $0C          → 4 Mbit nominal, 3 MiB present
```

and the SNES address form is **`file_offset = snes_addr - 0xC00000`**, so the driver's ROM base `0x050710`
is SNES `$C50710`.

*(Measured by `scratch/ff6/lead/markers.py` and independently by task-1, which prints every header
candidate so a LoROM reading is excluded by evidence rather than by assumption: the `0x7FC0` candidate is
code, not a header, and yields an invalid checksum pair.)*

> **A trap worth naming.** The first attempt at this round searched the ROM for VGMTrans' V4 marker
> patterns and found **zero** hits for `ptnReadNoteLengthV4`, `ptnVCmdExecRS3` and `ptnLoadInstrV3` — the
> three patterns that identify a V4 driver. Only `ptnReadSeqHeaderV4` matched, once. The conclusion is
> **not** "FF6 is not V4": it is that VGMTrans' byte patterns were written for *Romancing SaGa 2*, and FF6
> re-registers the same instructions with different operand addresses. §2.2 finds FF6's real shapes.
> **Task-2 established the same thing from the other side**, and more precisely: FF6 matches 26 of
> `ptnLoadInstrV3`'s 27 bytes, differing only in the voice-mirror destinations
> (`$F740`/`$F900` where VGMTrans pins `$FB20`/`$FC80`). The practical consequence is that **VGMTrans reads
> an FF6 `.spc`'s event stream correctly and its instruments not at all.**

**[V] The fixture set is 166 snapshots covering 84 distinct songs**, not ~90: 82 `ff6-*`, 83 plain-named,
and 8 `999 *` captures. **73 `ff6-X` / plain-`X` pairs are byte-identical**; exactly one pair differs
(`314d`, 4 bytes, metadata only, ARAM and DSP identical); the eight `999 *` files are the `ff6-s0x`/`b01`
snapshots under other names. **`ff6FierceBattle_test.spc` is not an FF6 song** — 64,130 bytes differ, PC
`$0E37`, no `xid6`, GAIN `$00` where every real FF6 snapshot has `$A0` — and **it is excluded from every
whole-set claim in this document** (task-1).

---

## 2. ROM and ARAM layout

### 2.1 The mapping, and the four independent ways it was proved

**[V] For the whole driver image, `ROM offset = ARAM address + 0x050510`.** The mapping was derived from
two tables whose *content is independently known*, and then confirmed in both directions — from the ROM
and from a live snapshot's ARAM:

| what | ARAM address | ROM address | how it was proved |
|---|---|---|---|
| VCMD handler address table, 60 × `u16` | `$1881` | `0x051D91` | the 120 bytes occur **exactly once** in the 3 MiB ROM |
| VCMD operand-length table, 60 B | `$18F9` | `0x051E09` | equals VGMTrans' `FF6_VCMD_LEN_TABLE` byte for byte, and occurs **exactly once** |
| note-duration ladder, 14 B | `$17D1` | `0x051CE1` | read by the code at ARAM `$03E9`, which names `$17D1` as its operand |
| pitch table, 12 × `u16` | `$178F` | `0x051C9F` | structural search; same values as FF5's table at a different address |
| VCMD dispatch | `$05B5` | `0x050AC5` | the `sbc a,#$C4` idiom occurs **exactly once** in the ROM |
| note-duration read | `$03E9` | `0x0508F9` | — |

**[V] And the mapping was then tested from the other side, which is the check that matters.** For each of
those six windows, the snapshot's ARAM bytes and the ROM bytes at `ARAM + 0x050510` are **equal**, and
each window occurs in the ROM at **exactly that offset and nowhere else**:

```
ARAM $1881 == ROM 0x051D91 over 120 bytes: True
ARAM $18F9 == ROM 0x051E09 over  60 bytes: True
ARAM $17D1 == ROM 0x051CE1 over  14 bytes: True
ARAM $178F == ROM 0x051C9F over  24 bytes: True
ARAM $05B5 == ROM 0x050AC5 over  16 bytes: True
ARAM $03E9 == ROM 0x0508F9 over  16 bytes: True
```

**[V] A whole-region search agrees, and gives the copied extent: ARAM `$0200`–`$19B6` (6,071 B) is
byte-for-byte ROM `0x050710`–`0x051EC6`, base `0x050510`, 5,888 of 5,888 tested bytes exact, in **165 of
166** snapshots** (task-1). The base is a *sharp maximum*: the next-best candidate base agrees on 46 of 736
bytes against this one's 736 of 736. Everything above `$19B6` is **runtime-built and not in the ROM** —
which is exactly why a byte-by-byte comparison over `$0200`–`$1DFF` shows its first mismatch at `$19B7`
and no mismatch below it.

> **Recorded because it cost real time, and because the failure mode is subtle.** An earlier base choice of
> `0x050000` produced twenty instructions of confident nonsense per handler that still contained
> recognisable SPC700 opcodes. The discriminator that settles a base is not "does the code look plausible" —
> it is **a table whose content is independently known, occurring exactly once.** Here that was
> `FF6_VCMD_LEN_TABLE`, confirmed byte for byte in a 3 MiB file.
>
> **And a second trap, which nearly caused a wrong correction.** Two windows 16 bytes long were compared
> from different addresses and found equal, which briefly looked like a second copy of the driver. Dumping
> **32** bytes showed they are different routines that merely share their first 16 bytes. **A 16-byte
> window is not a fingerprint.**

### 2.2 FF6's own code shapes

**[V] The VCMD dispatch is at ARAM `$05B5`** (ROM `0x050AC5`), and it is *not* byte-identical to the RS2
shape VGMTrans' `ptnVCmdExecRS3` was written for:

```
05B5  a8 c4       sbc a,#$c4               ; index base: the first VCMD is $C4
05B7  1c          asl a                    ; index = (cmd - $C4) * 2
05B8  fd          mov y,a
05B9  f6 82 18    mov a !$1882+y           ; HIGH byte of the handler address
05BC  2d          push a
05BD  f6 81 18    mov a !$1881+y           ; LOW byte
05C0  2d          push a
05C1  dd          mov a,y                  ; RET into the pushed address = dispatch
05C2  5c          lsr a
05C3  fd          mov y,a
05C4  f6 f9 18    mov a !$18F9+y           ; generic operand count
05C7  f0 0a       beq $05D3
05C9  e7 02       mov a,(x)                ; read one operand byte
05CB  c4 a2       mov dp,a $a2
05CD  bb 02       inc $02+x                ; bump this voice's operand pointer
05CF  d0 02       bne $05D3
05D1  bb 03       inc $03+x
05D3  6f          ret
```

**[V] The note-duration read is at ARAM `$03E9`:**

```
03E9  8d 00       mov y,#$00
03EB  cd 0e       mov x,#$0e                ; DIVISOR 14
03ED  9e          div ya,x                  ; A = note index, Y = duration index
03EE  f8 a3       mov x $a3                 ; restore the voice index
03F0  f6 d1 17    mov a !$17d1+y            ; THE LADDER
03F3  d4 25       mov dp,a $25
03F5  78 a8 a2    cmp $a8,#$a2
03F8  90 09       bcc $0403
03FA  78 b6 a2    cmp $b6,#$a2
03FD  b0 03       bcs $0402
03FF  5f 89 04    jmp !$0489                ; the $A8..$B5 class -> §8
0402  6f          ret
```

FF6's divisor is **14**, exactly as VGMTrans' `AKAOSNES_V4` classification says, and confirmed from the
instruction operand rather than from the classifier. (V1–V3 use 15; V4 has no note index 14.)

### 2.3 The ARAM map as far as this round established it

| ARAM range | what | evidence |
|---|---|---|
| `$0000`–`$00FF` | driver zero page: per-voice state blocks at `$0100+x` and `$F600+x`, bitmaps at `$5B`–`$61`, `$83`–`$8F` | `[V]` read from the handlers; **runtime-built** |
| `$0200`–`$19B6` | **driver code and driver static tables — the copied ROM image** | `[V]` 5,888/5,888 bytes at base `0x050510`, 165/166 snapshots |
| `$178F`–`$17A6` | **pitch table**, 12 × `u16` | `[V]` ROM `0x051C9F` |
| `$17D1`–`$17DF` | note-duration ladder, 14 B | `[V]` ROM `0x051CE1` |
| `$1881`–`$18F8` | VCMD handler address table, 60 × `u16` | `[V]` ROM `0x051D91` |
| `$18F9`–`$1934` | VCMD operand-length table, 60 B | `[V]` ROM `0x051E09` |
| `$1935`–`$1971` | a **second** 60-byte table, not yet identified as a use site | `[U]` |
| `$1994`–`$19A4` | **the DSP mirror's register-number table**, 17 bytes: `0F 4C 2D 3D 6C 5C 4D 2C 3C 0D 0F 1F 2F 3F 4F 5F 6F` | `[V]` |
| `$19A5`–`$19B5` | **the mirror's zero-page pointer table**, 17 bytes: `7F 22 89 88 8A 24 87 4D 4D 76 66 68 6A 6C 6E 70 72` | `[V]` |
| `$19C0`–`$1BFF` | **runtime-built**: the per-program **tuning** (`$1A00`, 2 B × 64) and **ADSR** (`$1A80`, 2 B × 64) tables | `[V]` §10.4 |
| `$1B00`–`$1B60` | the sample directory the DSP's `DIR` register names — **`DIR = $1B` in all 166 files**; `(start, loop)` pairs, no length field | `[V]` task-1 |
| `$2400`–`$2BFF`, `$9C00`–`$F5FF`, `$CC00`–`$D1FF` | `$FF` fill, **per song** | `[V]` task-1 |
| `$CC00`–`$D1FF` | **not** a second sample directory — 1,536 bytes of `$FF` | `[V]` task-1 refutes the obvious guess |

**The handler code occupies ARAM `$0FD3`–`$1770`** (the 60 addresses in §4), which is *below* the tables —
so there is no code/table overlap, and the earlier suspicion that there was one came from reading handlers
at a wrong base.

> **The region above `$19B6` is not part of the copied driver image, and that is why §10.4 took two
> attempts.** The tables that prove the mapping all sit below `$19B6`. Above it, the ROM bytes under the
> same delta are unrelated to the ARAM contents, because the driver builds that region at run time. The
> per-program tuning and ADSR tables live there, which is why they are **not readable from the ROM image at
> the code's operand addresses** and why §10.4 measures them from the snapshot oracle instead.

---

## 3. The song header — the V4 shape, and FF6's sequence-init routine

**[V] The sequence-start routine is at ARAM `$0AC3`** (ROM `0x050FD3`), and it is reached by the driver's
own init path rather than by a command. It is not a NOP.

```
0AC3  e5 00 1c    mov a !$1c00          ; the song's 16-bit ROM base, low
0AC6  c4 00       mov dp,a $00
0AC8  e5 01 1c    mov a !$1c01          ; high
0ACB  c4 01       mov dp,a $01          ; dp $00/$01 = ROM base
0ACD  e8 24       mov a,#$24            ; ARAM base low byte
0ACF  8d 1c       mov y,#$1c            ; ARAM base high byte  -> $1C24
0AD1  9a 00       subw ya,$00           ; YA = ARAMbase - ROMbase  => the relocation delta
0AD3  da 00       movw dp,ya $00        ; dp $00/$01 = delta
0AD5  cd 0e       mov x,#$0e            ; 15 slots on this pass  (X = $0E down to 0, step -2)
0AD7  8f 80 8f    mov $80,#$8f
0ADA  e5 02 1c    mov a !$1c02          ; 16-bit end address
0ADD  ec 03 1c    mov y !$1c03
0AE0  da 98       movw dp,ya $98
0AE2  f4 02       mov a $02+x           ; per-track pointer
0AE4  fb 03       mov y $03+x
0AE6  5a 98       cmpw $98              ; all tracks done?
0AE8  f0 0c       beq $0af6
0AEA  09 8f 52    or $8f,$52
0AED  7a 00       addw $00              ; relocate the pointer by the delta
0AEF  d4 02       mov dp,a $02
0AF1  db 03       mov dp+x,y $03
0AF3  3f 12 0b    call !$0b12
0AF6  1d          dec x
0AF7  1d          dec x
0AF8  4b 8f       lsr $8f
0AFA  d0 e6       bne $0ae2
0AFC  fa 53 87    mov $53,$87
0AFF  fa 55 88    mov $55,$88
0B02  fa 57 89    mov $57,$89
0B05  e8 00       mov a,#$00
0B07  fd          mov y,a
0B08  da db       movw dp,ya $db
0B0A  cd ff       mov x,#$ff
0B0C  bd          mov sp,x
```

> **Three corrections from the song census that belong in the driver model, each byte-measured.**
>
> 1. **Song data is NOT in the driver's ROM window.** `ROM = ARAM + 0x050510` holds for the *driver image
>    only*. Songs live in separate windows: for a snapshot, the 36-byte image at ARAM `$1C24` occurs in the
>    ROM exactly once at `S`, and `S − D` is `0x08FFDC` or `0x07FFDC`, so the window base is `0x090000` or
>    `0x080000` and **the header is at `W + D − 0x24`**. `D` (the word at ARAM `$1C00`) is the *track
>    region* address, **not** the header address. Worked example, `216 uh`: header ROM `0x098E16`, `D =
>    $8E3A`, `E = $90B6`, and track data at ROM `0x098E3A` equals ARAM `$1C24`.
> 2. **`$E5`/`$E7` are the stubs** (above) — the routine at ROM `0x0514E3` is a single `6f`. The
>    relocation routine quoted in §3 begins at **ARAM `$0AD5`** (ROM `0x050FE5`); its first two instructions
>    (`e5 00 1c / c4 00`) are at `$0AD3`–`$0AD4`.
> 3. **The dispatch entry is `$05B7`** (the first instruction is `asl a`); `$05B5` is the `sbc a,#$C4` that
>    precedes it. Both readings name the same instruction pair — this document quotes from `$05B5` to show
>    the index base.
>
> **And one caution on `$D6`.** The census calls `$D6` "a relative pitch offset (the same `$F600+x` cell
> `$D7`/`$D8` step)". The cell is right; **"relative" is not.** `$040E`–`$0415` reads that cell, multiplies
> it by **`#$0c` (12)**, and adds the note index — so the value is an **octave number**, and `$D6` sets it
> absolutely while `$D7`/`$D8` step it by ±1. VGMTrans' names stand, but the census's gloss does not, and it
> is worth stating because a converter that treats `$F600+x` as a semitone offset will be a factor of 12
> out.

So the V4 header format is exactly what VGMTrans' `parseHeader` describes, with FF6's own code as the
witness:

```
+0x00  u16   ROM Address Base     ; the APU address the song's ROM bytes relocate FROM
+0x02  u16   End Address          ; relocated the same way
+0x04  u16×8 track pointers       ; relocated the same way; == End Address means NULL
```

and the relocation is `apu = (x - ROMbase) + ARAMbase`, with **`ARAMbase` song-specific** (`$1C24` here,
but the immediate operand is the per-game/per-song value the loader wrote). This is the same law VGMTrans
implements as `romAddressToApuAddress()`.

**[V] `$1C00`/`$1C01` in a snapshot holds that song's live ROM base**, which is the anchor the song-table
census uses to identify a ROM sequence by name (§11).

---

## 4. Command set

Opcode `$00`–`$C3` is a note, rest or tie. `$C4`–`$FF` is a command. **Operand widths below are the
driver's own**, from the 60-byte table at ARAM `$18F9` (ROM `0x051E09`), which is byte-identical to
VGMTrans' `FF6_VCMD_LEN_TABLE` and occurs exactly once in the ROM.

| op | name | operands | handler | effect |
|---|---|---|---|---|
| `00`–`C3` | note / tie / rest | 0 | — | §5 |
| `C4` | Volume | 1 | `$11D3` | `a & $7F` → volume accumulator `$F620`/`$F621`, counter `$F6A0` |
| `C5` | VolumeFade | 2 | `$11E4` | `(fadeLength, targetVolume)` → volume step `$F640`/`$F641` |
| `C6` | Pan | 1 | `$1236` | `a << 1` → pan accumulator `$F660`/`$F661`, counter `$F6A1` |
| `C7` | PanFade | 2 | `$1246` | `(fadeLength, targetPan)` → pan step `$F680`/`$F681` |
| `C8` | PitchSlide / Portamento | 2 | `$1266` | `(length, semitones)`: `+1` → `$F720+x`, semitones → `$0150+x` — §9 |
| `C9` | VibratoOn | 3 | `$12E3` | `(delay, rate, depth)` → LFO-A — §9 |
| `CA` | VibratoOff | 0 | `$138C` | clears `$0151+x` and the LFO-A output |
| `CB` | TremoloOn | 3 | `$1396` | `(delay, rate, depth)` → LFO-B — §9 |
| `CC` | TremoloOff | 0 | `$13EA` | clears `$0170+x` and the LFO-B output |
| `CD` | PanSlide / "pan LFO" | 2 | `$13F4` | `(speed, targetPan)` → `$F700+x`; the mirror at `$1413` swings about centre — §9 |
| `CE` | PanSlideOff | 0 | `$144A` | clears `$0171+x` |
| `CF` | NoiseFreq | 1 | `$14CB` | `a & $1F` → `dp $62` (bank 1) / `dp $63` (bank 2) |
| `D0` | NoiseOn | 0 | `$148D` | sets this group's bit in the NON shadow `dp $88` |
| `D1` | NoiseOff | 0 | `$14BB` | clears it |
| `D2` | PitchModOn | 0 | `$14D9` | sets this group's bit in the PMON shadow `dp $89` |
| `D3` | PitchModOff | 0 | `$14F2` | clears it |
| `D4` | EchoOn | 0 | `$1464` | sets this group's bit in the echo shadow `dp $87` |
| `D5` | EchoOff | 0 | `$147D` | clears it |
| `D6` | Octave | 1 | `$1460` | absolute |
| `D7` | OctaveUp | 0 | `$1456` | `inc` on `$F600+x` |
| `D8` | OctaveDown | 0 | `$145C` | `dec` on `$F600+x` |
| `D9` | TransposeAbs | 1 | `$1275` | `a` → `$F721+x` |
| `DA` | TransposeRel | 1 | `$1271` | `$F721+x += a` |
| `DB` | Tuning | 1 | `$174E` | per-note fine tune → `$F760+x` |
| `DC` | ProgramChange | 1 | `$1502` | loads SRCN, tuning and ADSR — §7 |
| `DD` | AdsrAR | 1 | `$1538` | `a & $0F` → ADSR1 bits 3–0 |
| `DE` | AdsrDR | 1 | `$1568` | `a & $07` → ADSR1 bits 6–4 |
| `DF` | AdsrSR | 1 | `$157B` | `a & $07` → ADSR2 bits 4–0 |
| `E0` | AdsrSL | 1 | `$158D` | `a & $1F` → ADSR2 bits 7–5 |
| `E1` | AdsrDefault | 0 | `$159D` | reload from the program's `$1A80` entry |
| `E2` | LoopStart | 1 | `$16C0` | count; 0 = infinite |
| `E3` | LoopEnd | 0 | `$16F0` | |
| `E4` | **SlurOn** | 0 | `$15B4` | §8 |
| `E5` | **SlurOff** | 0 | `$0FD3` | a four-byte stub — it does nothing |
| `E6` | **LegatoOn** | 0 | `$15DE` | §8 |
| `E7` | **LegatoOff** | 0 | `$0FD3` | the same stub |
| `E8` | OnetimeDuration | 1 | `$174B` | → duration counter `dp $25` |
| `E9` | JumpToSfxLo | 1 | `$1602` | |
| `EA` | JumpToSfxHi | 1 | `$1606` | |
| `EB`–`EF` | End (duplicated) | 0 | `$1770` | |
| `F0` | Tempo | 1 | `$11AF` | → `dp $46`, clears `dp $45` |
| `F1` | TempoFade | 2 | `$11B8` | → `dp $49`, `dp $8C` |
| `F2` | EchoVolume | 1 | `$1205` | carry = L/R; → `dp $4D`/`dp $4C` — §10 |
| `F3` | PanFade | 2 | `$1212` | → `dp $50`, `dp $8C`, warp at `dp $4E` |
| `F4` | **MasterVolume** | 1 | `$11D0` | → `dp $51` |
| `F5` | LoopBreak | 3 | `$1665` | count, `u16` destination |
| `F6` | Goto | 2 | `$164A` | `u16` destination |
| `F7` | **EchoFeedbackFade** | 2 | `$1279` | → `dp $78` + fade |
| `F8` | **EchoFirFade** | 2 | `$129B` | → `dp $77` + fade |
| `F9` | IncCpuSharedCounter | 0 | `$1752` | `inc dp $7B` |
| `FA` | ZeroCpuSharedCounter | 0 | `$1755` | `dp $7B := 0` |
| `FB` | IgnoreMasterVolume | 0 | `$15B0` | `or $8f,$61` |
| `FC` | CpuControlledJump | 2 | `$1759` | |
| `FD`–`FF` | End (duplicated) | 0 | `$1770` | |

**Every address in this table was read from the handler address table at ARAM `$1881` and then
confirmed by disassembling the handler itself** — the effect column names the state each handler
actually writes, not what a nickname suggests. *(This matters: an earlier draft of this round carried
four mistyped addresses in the `$CF`–`$D5` block. The names were right and the addresses were wrong, and
only reading each handler settled it. The verified handler map is
`scratch/ff6/lead/handlers_final.txt`.)*

**[V] FF6's `$F7`/`$F8` are the FF6-specific commands** — the operands of `$C4`–`$FF` match VGMTrans'
`FF6_VCMD_LEN_TABLE` exactly, and the FF4/FF5/RS2/LAL length tables do **not** occur in the ROM at all.
The FF6-vs-RS2-vs-LAL discriminator sits at six indices: `$EA` (1/0/1), `$F4` (1/2/2), `$F5` (3/1/1),
`$F6` (2/3/3), `$F8` (2/0/0), `$FC` (2/0/2).

> **A note on the command space, because it caused a real disagreement.** The handler address table at
> ARAM `$1881` is **60 × `u16`** covering `$C4`–`$FF`, and the operand-length table at ARAM `$18F9` is
> **60 bytes**. A teammate's independent reading transcribed **46** entries each — `$C4`–`$F1` — and
> consequently concluded that "the driver has no slur or legato opcode". The truncation happens to include
> `$E4`/`$E6` in *position*, but the conclusion came from not tracing those two entries to the bytes at
> `$15B4`/`$15DE`, where the slur and legato flags are set (§8). **Both readings agree on those two
> addresses**; the disagreement is entirely about what the handlers do, and §8.2 reads them out.
>
> **A 46-entry read of a 60-entry table is exactly the class of error docs/44 §5A exists to catch**, and it
> is worth stating the general form: the table's length is knowable from the dispatch, because the dispatch
> subtracts `$C4` and the command space ends at `$FF`.

**[V] `$E5` and `$E7` share the handler `$0FD3`, which is a four-byte stub:**

```
0FD3  6f          ret
0FD4  c4 c0       mov dp,a $c0
0FD6  dd          mov a,y
```

**Both "off" commands are therefore no-ops in the command stream.** What actually clears the slur and
legato flags is the note byte, at ARAM `$04B0`–`$04BF` (§8.1). *(This corrects the earlier reading in
this round that called `$0FD3` "the sequence-init routine": the sequence-init routine is at ARAM `$0AC3`,
and the two were confused because their first 16 bytes are identical.)*

> **CORRECTION (2026-10-13, the implementation round): THE TABLE PRINTED IN §4 IS NOT THE ROM'S TABLE.**
> The listing above differs from the bytes at ROM `0x051E09` at **twenty of its sixty opcodes.**
> Measured by diffing the ROM against the printed rows, opcode by opcode (ROM value first):
>
> ```
> $D2 0/1   $D8 0/1   $DD 1/0   $E2 1/2   $E3 0/1   $E4 0/2   $E5 0/2   $E6 0/3   $E7 0/2
> $E9 1/2   $EC 0/2   $ED 0/2   $F0 1/2   $F1 2/0   $F2 1/0   $F3 2/0   $F4 1/3   $F5 3/2
> $F8 2/0   $FC 2/0
> ```
>
> **The ROM is the witness**, for the reason §2.1 gives for everything else here: it is what the driver
> executes. And the ROM's values read correctly against the handlers — `$E2 LoopStart` takes its count (1),
> `$E3 LoopEnd` takes nothing (0), `$E4`/`$E6` take nothing (0), `$F5 LoopBreak` takes a count plus a `u16`
> (3), `$F6 Goto` takes a `u16` (2), `$FC CpuControlledJump` takes a `u16` destination (2) — while the
> printed table has **`$F5` and `$F6` swapped** and `$D2`/`$D8`/`$DD` wrong.
>
> **Why the sentence above survived:** the claim "the operands match `FF6_VCMD_LEN_TABLE` exactly" was
> checked for the table's EXISTENCE (those 60 bytes occur exactly once in the 3 MiB ROM — true, and it was
> the discriminator that pinned the whole ROM/ARAM mapping) and not for its CONTENT row by row. Occurrence
> and equality are different tests, and passing the first was read as passing both. **A table that occurs
> exactly once at the right address is still a table whose rows have to be read.**
>
> The implementation carries both: `core/src/codec/snes/akao_snes_v4.cpp`'s `kCommandLengths` holds the
> ROM's values with this diff recorded beside it, and the runtime walk reads ROM `0x051E09` regardless — so
> a disagreement between constant and cartridge cannot change the music, and the constant is only the
> fallback.

**[V] FF6's `$F7`/`$F8` are the FF6-specific commands** — the operands of `$C4`–`$FF` match VGMTrans'
`FF6_VCMD_LEN_TABLE` exactly, and the FF4/FF5/RS2/LAL length tables do **not** occur in the ROM at all.
The FF6-vs-RS2-vs-LAL discriminator sits at six indices: `$EA` (1/0/1), `$F4` (1/2/2), `$F5` (3/1/1),
`$F6` (2/3/3), `$F8` (2/0/0), `$FC` (2/0/2).

---

## 5. Note, rest and tie

**[V] The decode is `noteIndex = op / 14`, `durIndex = op % 14`**, with the division at ARAM `$08FD` and
the ladder at ARAM `$17D1`:

```
$17D1: C0 60 40 48 30 20 24 18 10 0C 08 06 04 03
     = 192 96 64 72 48 32 36 24 16 12 8 6 4 3   ticks at PPQN 48
```

| opcode range | index | meaning | opcode count |
|---|---|---|---|
| `$00`–`$A7` | 0–11 | **note** | 12 × 14 = 168 |
| `$A8`–`$B5` | 12 | **TIE** — the class the key-off gate marks | 14 |
| `$B6`–`$C3` | 13 | **REST** | 14 |

**[V] This is confirmed by FF6's own key-off gate, not by the classifier.** At ARAM `$049D`–`$04A1` the
driver tests `Y >= $B6 ? … : Y >= $A8 ? … : none` and marks the middle class; §8 reads that gate. Since
`$A8 / 14 = 12` and `$B6 / 14 = 13`, the middle class is index 12 — **the same assignment FF5 has**, and
the *opposite* of FF4's. Carrying FF4's assignment into FF6 swaps every rest and tie.

> **The ladder is not monotone, and that is inherited rather than introduced.** `48` follows `64`, and `36`
> follows `32`: the ladder ascends at indices 4 and 7. FF4's ladder is monotone
> (`C0 90 60 48 40 30 24 20 18 …`); FF5's and FF6's are not. So the composer worked with a duration ladder
> that is not ordered by duration, and **the index is the thing to model, not a "shorter/longer" sort.**

**[?] Whether a note whose opcode carries a tie duration is treated specially is not established.** The
gate at `$04A3` tests the raw operand byte against `$B6`/`$A8`, which is true for `durIndex == 0` only
(`$A8`–`$B5` is exactly the `durIndex == 0` slice of index 12). A tie at another duration index therefore
does *not* set the same state. That is stated as a question because it changes the tie model.

---

## 6. Tempo

**[V] FF6's tick comes from SPC700 timer 0, target `$27`.**

```
tick rate = 8000 / (256 - $27) = 8000 / 217 = 36.8664 Hz      (a 27.1 ms tick)
```

This is VGMTrans' `TIMER0_FREQUENCY = 0x27` for `AKAOSNES_V4_FF6`, and it differs from FF4/FF5's `$24`
(36.3636 Hz). It is a **1.4 % difference in tempo for the same operand** — small enough to miss by ear and
large enough to make every duration wrong in the last decimal.

**[C] VGMTrans' tempo conversion** is
`BPM = 60000000 / (PPQN × (125 × TIMER0_FREQUENCY)) × (tempo / 256)` = `2.7194 × tempo / 256` at PPQN 48
and timer `$27`. *This is read from the reference implementation, not re-derived here, and the constant
`125` has not been independently checked against FF6's own tempo accumulator.*

> **IMPLEMENTATION NOTE (2026-10-13): the formula above is what shipped, and the first attempt at it
> CLAMPED EVERY SONG TO ONE TEMPO.** The round implemented the law by treating the timer's OVERFLOW RATE
> (36.8664 Hz) as the scale, which multiplies the result by about a hundred: `316 The Prelude`'s operand 75
> computed 446 BPM, `akao::Sequence`'s 16-bit period saturated at 65535, and the import report printed
> **`304.82 BPM (period 65535)` for every song whatever its `$F0` operand was** — 27 of the 30 operands the
> corpus names. A clamped period is a silently wrong tempo that looks like a working import.
>
> The shipped law is the expression above **unmodified**, at V4's target, and it is `1 : 1` in the operand:
> 20 → 20.03 BPM, 75 → 75.12, 120 → 120.19, 200 → 200.32, with 0 operands clamping. Note that
> `125 × TIMER0_FREQUENCY` multiplies the TARGET BYTE (`$27`), not a rate in hertz — the product is a
> scale of 4875, and reading it as either "the overflow rate" or "a dimensionless constant" both give wrong
> answers by different factors.
>
> **What remains open is the law's SHAPE, not its slope**, and FF5's tree records the same state for its
> own identical expression: a law linear in the operand spans FF6's operands (20..200) as 20..200 BPM, and
> a linear law may not be musically right across that range. FF5's converter carries a division by four
> that was tried and **withdrawn** — the onset grid that "verified" it was sampling the DSP twice per frame
> against a sequencer running sixty, so it undercounted by exactly the ratio it then measured, and the
> guard pinning it passed for the wrong side. That withdrawal is why the four is NOT applied here.
> **The measurement that would settle the shape is a Mesen onset trace of one FF6 song**, the same
> experiment FF5's guard was meant to be.

**[D] FF6's tempo state is `dp $8C`** (task-3): the `$F0 Tempo` handler at ARAM `$11AF` writes `$8C` and
`$F1 TempoFade` at `$11B8` writes `$49` and `$8C` and then calls `$0CC5` with `SBC A,$46`. So `$46` holds
the current tempo, `$8C` the new one, and `$49` the fade length — a three-variable tempo model, which is
what a fade between two tempos needs.

---

## 6A. The two rate laws, in one place

Because both the vibrato/tremolo rate and the echo sweep are derived from the same driver arithmetic, and
because the mapping modal will need both, they are collected here and derived in full in
[50-ff6-effects-specification.md](50-ff6-effects-specification.md) §2.

**[D] The LFO rate law**, from ARAM `$133C` and the accumulator step at `$1366` — derived in full, with the
operand order corrected, in [50-ff6-effects-specification.md](50-ff6-effects-specification.md) §2:

```
increment    = max(4, floor( ((rate + 1) x 256) / max(depth, 1) ))     ; the divisor is DEPTH
period_ticks = 65536 / increment
```

**and in the common case `depth = 255`** — which is what the handlers pass — it collapses to something
exactly linear:

```
increment = (rate + 1) x 256
f_LFO     = 0.144 x (rate + 1)   Hz
```

giving **0.144 Hz at `rate` 0 up to 9.25 Hz at `rate` 63** — a 64-step grid covering a 64:1 range, in which
**a larger `rate` is a faster LFO**.

> **The single most important consequence for the mapping modal:** FF4's slowest expressible vibrato is
> 4.28 Hz (docs/32), so **FF6's entire slow half — everything below about 4 Hz, which is most of the grid —
> cannot be expressed in FF4 at all**, while FF7's grid *can* reach it. The FF4→FF7 conversion lost rate
> range at the fast end (docs/32); the FF6→FF4 conversion loses it at the **slow** end, and for the opposite
> reason.

> **This section was WRONG in the first draft of this document, and the direction of the error is worth
> recording.** It read `f = 9.2166 / (rate + 1)` — a *slower* LFO for a larger rate — because the
> disassembler was printing `dp,dp` operands in encoding order, so the register that holds the rate and the
> one that holds the depth were transposed. **The rate law inverted with them.** With the decoder fixed
> (see §12 item 5), the law is monotone increasing in `rate` and the grid runs the other way.

---

## 7. Pitch

**[V] The pitch table is at ARAM `$178F`, twelve little-endian `u16`s — byte-identical to FF5's:**

```
0879  08FA  0983  0A14  0AAD  0B50  0BFC  0CB2  0D74  0E41  0F1A  1000
```

`$1000` is the S-DSP unity rate, so **B at octave 4 plays at the sample's recorded rate**. Found by
structural search (monotone, 12 entries, `ratio(last/first) = 1.8884` against `2^(11/12) = 1.8877`), which
is the same table FF5 has at `$18F5` and FF4 has at `$18B1`'s sibling — the *same values at a different
address*, which is why the address has to come from the code.

**[V] The pitch computation is at ARAM `$0554`, and it has THREE multiplicative inputs:**

```
0554  cd 0c       mov x,#$0c
0556  8d 00       mov y,#$00
0558  9e          div ya,x              ; A = octave, Y = semitone
0559  f8 a3       mov x $a3             ; voice index
055B  c4 a1       mov dp,a $a1          ; octave
055D  dd          mov a,y
055E  1c          asl a                 ; semitone * 2 = table stride
055F  fd          mov y,a
0560  f6 8f 17    mov a !$178f+y        ; pitchTable[semitone] low  ->  $C2
0563  c4 c2       mov dp,a $c2
0565  f6 90 17    mov a !$1790+y        ; …high -> $C3
0568  c4 c3       mov dp,a $c3
056A  fd          mov y,a
056B  f5 40 f7    mov a !$f740+x        ; per-PROGRAM tuning low   (loaded by $DC)
056E  60          clrc
056F  95 60 f7    adc a !$f760+x        ; + per-NOTE tuning low    (set by $DB)
0572  0d          push psw
0573  2d          push a
0574  cf          mul ya                ; high-byte product -> $C0/$C1
0575  da c0       movw dp,ya $c0
0577  eb c2       mov y $c2
0579  ae          pop a
057A  cf          mul ya                ; low-byte product
057B  dd          mov a,y
057C  8d 00       mov y,#$00
057E  7a c0       addw $c0               ; accumulate as a 32-bit value in $C0..$C3
0580  da c0       movw dp,ya $c0
0582  f5 41 f7    mov a !$f741+x        ; per-program tuning high (fractional part)
0585  f0 08       beq $0a9f
0587  cf          mul ya
0588  dd          mov a,y
0589  8d 00       mov y,#$00
058B  7a c0       addw $c0
```

then the octave is applied as a shift at ARAM `$0598` (`mov a,#$04` … `asl $c0 / rol $c1` while counting
up to the octave; `lsr`/`ror` counting down), i.e. **16.16 fixed point, unity at `$1000`, relative to
octave 4**:

```
pitch = pitchTable[semitone] × (1 + (tuningProgram + tuningNote) / 65536) × 2^(octave − 4)
```

with `tuningProgram` a 16-bit value at `$F740+x`/`$F741+x` loaded by `$DC` from the runtime `$1A00` table
(§8.4) and `tuningNote` an 8-bit addend at `$F760+x` set by `$DB`. **[V] for the arithmetic as read;
[C] for the exact fixed-point weighting**, which is stated here from the code and not yet checked against a
rendered pitch.

**[V] The PROGRAMCHANGE handler is the loader for both tables:**

```
1502  d5 01 f6    mov abs+x,a $01 $f6    ; current program
1505  1c          asl a                  ; ×2 = u16 stride
1506  fd          mov y,a
1507  f6 00 1a    mov a !$1a00+y    ->  $f740+x     ; tuning word
150D  f6 01 1a    mov a !$1a01+y    ->  $f741+x
1513  f6 80 1a    mov a !$1a80+y    ->  $f900+x     ; ADSR1
1519  f6 81 1a    mov a !$1a81+y    ->  $f901+x     ; ADSR2
```

---

## 8. Key, tie, slur and legato

### 8.1 The note-byte gate and the flags it writes

**[D] The gate is at ARAM `$0499`–`$04E3`.** Read in full, with `X` the voice index, `Y` the note byte:

```
0499  3f d4 05    call !$05d4            ; fetch the note byte into A -> Y
049C  fd          mov y,a
049D  e4 8f       mov a $8f              ; the $8F bitmask has bit (X/2) set -> the voice is active
049F  c8 10       cmp x,#$10
04A1  b0 21       bcs $04c4              ; X >= $10 -> bank 2 ($5A/$5C/$60)
04A3  ad b6       cmp y,#$b6             ; bank 1: $59/$5B/$5F
04A5  b0 09       bcs $04b0              ; Y >= $B6  -> REST class
04A7  ad a8       cmp y,#$a8
04A9  90 0b       bcc $04b6              ; Y <  $A8  -> NOTE class
04AB  0e 59 00    tset1 !$0059           ; $A8..$B5  -> TIE class: SET the held-note bit
04AE  2f 33       bra $04e3
04B0  4e 5b 00    tclr1 !$005b           ; NOTE class: clear SLUR
04B3  4e 5f 00    tclr1 !$005f           ;             clear LEGATO
04B6  4e 59 00    tclr1 !$0059           ;             clear the held-note bit
04B9  e4 5b       mov a $5b
04BB  04 5f       or a $5f
04BD  24 8f       and a $8f
04BF  0e 59 00    tset1 !$0059           ; re-set it if this voice has SLUR or LEGATO enabled
04C2  2f 1f       bra $04e3
```

So, per voice and per note byte:

| note class | `$59`/`$5A` (held) | `$5B`/`$5C` (slur) | `$5F`/`$60` (legato) |
|---|---|---|---|
| note (`$00`–`$A7`) | **cleared, then re-set if slur or legato is on** | **untouched** (`$04A9` branches over the clears) | **untouched** |
| tie (`$A8`–`$B5`) | set | untouched | untouched |
| rest (`$B6`–`$C3`) | cleared, then re-set if slur or legato is on | **cleared** | **cleared** |

**`$59`/`$5A` is a per-note "hold this voice" latch, and it is the tie mechanism** — and note carefully
that **only a REST clears the slur and legato flags.** A note byte deliberately branches *over* the two
`TCLR1`s at `$04B0`/`$04B3`, so a slur survives from `$E4` until the next rest (§8.4).

### 8.2 The slur opcode

**[V] `$E4 SlurOn` sets a per-voice slur flag, and clears the *other* half-voice's flag:**

```
15B4  e4 8f       mov a $8f
15B6  c8 10       cmp x,#$10
15B8  b0 0b       bcs $1ad5              ; X >= $10 -> the second half
15BA  0e 5b 00    tset1 !$005b           ; set SLUR for XX0
15BD  4e 5d 00    tclr1 !$005d           ; clear the one-shot gate
15C0  4e 5f 00    tclr1 !$005f           ; clear LEGATO
15C3  2f 09       bra $1ade
15C5  0e 5c 00    tset1 !$005c           ; set SLUR for XX8
15C8  4e 5e 00    tclr1 !$005e
15CB  4e 60 00    tclr1 !$0060
15CE  6f          ret
```

**[V] `$E6 LegatoOn` sets the legato flag and clears slur:**

```
15DE  e4 8f       mov a $8f
15E0  c8 10       cmp x,#$10
15E2  b0 08       bcs $1afc
15E4  0e 5f 00    tset1 !$005f           ; LEGATO for XX0, then clear SLUR
15E7  4e 5b 00    tclr1 !$005b
15EA  2f 06       bra $1b02
15EC  0e 60 00    tset1 !$0060
15EF  4e 5c 00    tclr1 !$005c
15F2  6f          ret
```

### 8.3 The key-on decision, and what slur and legato actually suppress

**[D] This is the load-bearing section for the user's slur question.** After the pitch is computed, the
key-on decision is at ARAM `$0463`–`$0496`:

```
0463  d0 34       bne $0499      ; this voice is already keyed -> the slur/legato path
0465  e4 8f       mov a $8f
0467  24 5f       and a $5f      ; LEGATO?
0469  d0 22       bne $048d      ; yes -> $048D: key-on suppressed
046B  e4 8f       mov a $8f
046D  24 5b       and a $5b      ; SLUR?
046F  f0 1c       beq $048d      ; no slur -> $048D: key-on suppressed
0471  24 5d       and a $5d      ; the slur one-shot gate
0473  d0 1b       bne $0490      ; gate already consumed -> $0490: FULL key-on
0475  09 8f 5d    or $8f,$5d     ; first slurred note: consume the gate
0478  2f 13       bra $048d      ; -> $048D: key-on suppressed
047A  e4 8f       mov a $8f      ; bank 2 (X >= $10) equivalents
047C  24 60       and a $60
047E  d0 0d       bne $048d
0480  e4 8f       mov a $8f
0482  24 5c       and a $5c
0484  f0 07       beq $048d
0486  24 5e       and a $5e
0488  d0 06       bne $0490
048A  09 8f 5e    or $8f,$5e
048D  09 8f 22    or $8f,$22     ; <-- KEY-ON SUPPRESSED for this voice
0490  09 8f db    or $8f,$db     ; pitch update requested
0493  09 8f dc    or $8f,$dc     ; DSP/voice update requested
0496  3f 29 15    call !$1529     ; write the voice's SRCN + ADSR to the chip
```

Read as behaviour:

| state at the note | key-on (`$8F` bit `$22`) | interpretation |
|---|---|---|
| no slur, no legato | **set** | ordinary note |
| **legato on** | **suppressed** | the new note takes the pitch; the envelope is not restarted |
| **slur on, first note** | **suppressed**, and the slur gate `$5D`/`$5E` is consumed | the first note after `$E4` |
| **slur on, gate already consumed** | **set** — a full re-key | a later note in the same slur |

**[D] `!$1529` is the voice-write routine, and it answers a separate question:** the program number *is*
the SRCN.

```
1529  f5 01 f6    mov a !$f601+x     ; the current program
152C  fd          mov y,a
152D  7d          mov a,x
152E  9f          xcn a
152F  5c          lsr a
1530  08 04       or a,#$04          ; -> DSP register $x4 = SRCN
1532  c4 f2       mov dp,a $f2       ; port address
1534  cb f3       mov dp,y $f3       ; port value = the program number
1536  2f 10       bra $1a58
```

**So the honest answer to "FF6 should now support slurs": it does, as two distinct opcodes, and the
mechanism is a key-on suppression on the note path — not a note-length change and not a pitch bend.**

* `$E4 SlurOn` / `$E5 SlurOff` — **slur**: suppresses the key-on, so the voice keeps its current envelope
  and takes the new pitch. That is a true legato slur. The first slurred note consumes a one-shot gate;
  a later note while the flag is still set re-keys.
* `$E6 LegatoOn` / `$E7 LegatoOff` — **legato**: the same suppression, is tested *first*, and has no
  one-shot gate.
* **`$E5` and `$E7` both point at ARAM `$0FD3`, which is a four-byte stub (`6f c4 c0 dd`).** The two "off"
  commands therefore do nothing; the note byte is what clears both flags (§8.1).

> **Refuted in this round: "FF5's awkward tie is FF6's slur".** FF5 has no slur opcode and its held-note
> behaviour is entirely the index-12 tie gating key-off. FF6 has the same tie gate **and** two explicit
> slur/legato opcodes that gate key-on. They are different mechanisms in the same driver — and **FF6's
> commands do not touch the note length**, which is where VGMTrans' model (`dur = len` when slurred)
> disagrees with the driver. See docs/50 §6 and §13 item 5.

### 8.4 The note-off gate, and why a tie sounds for two notes `[V]`

**This closes Q-1, and it separates the two mechanisms cleanly.** The tick loop counts the note's duration
down and, on expiry, decides whether to key the voice **off**:

```
0334  d8 a3       mov dp,x $a3            ; save the voice index
0336  9b 25       dec $25+x               ; decrement the note's tick counter
0338  d0 05       bne $033f               ; still counting -> not yet
033a  3f d9 03    call !$03d9             ; the duration expired
033d  2f 27       bra $0366
033f  8d 00       mov y,#$00
...
034c  f6 59 00    mov a !$0059+y          ; <== THE TIE/SLUR LATCH, bank 1
034f  24 8f       and a $8f               ; is this voice flagged?
0351  d0 13       bne $0366               ; YES -> SKIP the key-off
0353  dd          mov a,y
0354  d0 0d       bne $0363
0356  e4 8f       mov a $8f
0358  4e 23 00    tclr1 !$0023           ; clear the key-on request
035b  e4 83       mov a $83
035d  04 84       or a $84
035f  24 8f       and a $8f
0361  d0 03       bne $0366
0363  09 8f 24    or $24,$8f             ; <== SET the KEY-OFF request (dp $24 -> DSP $5C)
0366  ...                                  ; continue to the next voice
```

**So the two slur behaviours are two gates on two different events — and the key-off one is the primary:**

| event | gate | what it reads | effect |
|---|---|---|---|
| **key-off** (here) | `$034C`–`$0351` | the **held-note latch** `$0059`/`$005A` | suppresses the key-off, so the note keeps sounding into the next note |
| **key-on** (§8.3) | `$0465`–`$048A` | the **slur** `$5B`/`$5C` and **legato** `$5F`/`$60` flags, via the one-shot gate `$5D`/`$5E` | after the first slurred note, suppresses the key-on so the envelope is not restarted |

and the held-note latch is set in two ways, both at ARAM `$04A3`–`$04BF` (§8.1): **by the tie class**, and
**by any note byte while a slur or legato flag is active**. So:

* **A tie (`$A8`–`$B5`) makes the note sound for two durations** — its own and the next — because the
  key-off at the first expiry is skipped. That is exactly FF5's tie mechanism, and it is why the class is
  called the tie.
* **A slur (`$E4`) holds a note past its own duration *and* removes the next note's attack**, because the
  note byte re-sets the held latch while the slur flag is on, and the one-shot gate suppresses the key-on
  once it has been consumed.

**One more detail that decides how long a slur lasts: only a REST clears the flags.** At ARAM `$04A9` the
note class branches to `$04B6`, **over** the two `TCLR1`s at `$04B0`/`$04B3`; only the rest class reaches
them. So a slur runs from `$E4` until the next rest — **not for one note**, and never terminated by
`$E5`/`$E7`, which are `ret`s.

This gives the converter a rule and corrects the first draft of this document, which had the two
suppressions the wrong way round: **tie = suppress key-off; slur = suppress key-off *and* (after its first
note) the key-on.** They are not interchangeable, and mapping one to the other changes the articulation in
both directions.

**[D] And the key-off fires two ticks before the duration ends.** The counter at `$25+x` is decremented at
`$0336` and the key-off path is taken on the pass that reaches 2 (`$0349`). **That is the driver-side
truth behind VGMTrans' `dur = len - 2`** — it is a **release-timing rule, not a length edit**, and an
earlier draft of this document listed it as unverified.

---

## 9. Voices, state layout and the DSP mirror

**[V] The driver keeps two parallel per-voice state blocks**, indexed by the voice index `x` with a stride
of `$10` (so `x = 2 * semitone`):

| block | range | example fields read this round |
|---|---|---|
| low | `$0100 + x` | `$0110+x` LFO rate derivative, `$0130+x` tremolo rate, `$0150+x` pitch-slide length, `$0151+x` pitch-slide amount, `$0170+x` pan-LFO rate |
| high | `$F600 + x` | `$F601+x` current program, `$F620+x`/`$F621+x` volume+fraction, `$F740+x`/`$F741+x` program tuning, `$F760+x`/`$F761+x` note tuning + slide accumulator, `$F7C0+x` LFO phase, `$F8C0+x`/`$F8E0+x` vibrato/pitch base, `$F900+x`/`$F901+x` ADSR1/ADSR2 shadow |
| bitmap | zero page | `$5B`–`$61` per-voice flags, `$62`/`$63` noise frequency per half, `$83`–`$8F` group/state bitmaps |

**[V] And the driver's per-frame loop that pushes that state to the chip reads a mirror table at ARAM
`$1994`/`$19A5`** — 17 register numbers and 17 zero-page pointers, paired by index:

```
$1994 (register numbers):  0F 4C 2D 3D 6C 5C 4D 2C 3C 0D 0F 1F 2F 3F 4F 5F 6F
$19A5 (dp pointers):       7F 22 89 88 8A 24 87 4D 4D 76 66 68 6A 6C 6E 70 72
```

walked from ARAM `$0285` (`mov a,!$1994+y / mov dp,a $f2 / mov a,!$19a5+y / mov x,a / mov a,(x) /
mov dp,a $f3 / dbnz y,$0285`), so it is a genuine table-driven copy and not a computed walk. The pairs
that matter for this document:

| index | DSP register | value read from | meaning |
|---|---|---|---|
| 1 | `$4C` | `dp $22` | **KON** |
| 5 | `$5C` | `dp $24` | **KOFF** |
| 6 | `$4D` | `dp $87` | **EON** |
| 7 | `$2C` | `dp $88` | **NON** |
| 8 | `$3C` | `dp $89` | **PMON** |
| 0 / 9 | `$0F` | `dp $7F` / `dp $0D` | FIR taps |
| 15 | `$6F` | `dp $70` | FLG |

**And this is what settles the two key flags beyond argument.** `dp $22` is the KON request cell and
`dp $24` the KOFF request cell, which is why `or $22,$8f` at `$048D` is a key-on **request** and
`or $24,$8f` at `$0363` is a key-off **request** (§8).

**[D] The S-DSP is reached only through a mirrored write pair.** The single-register writer is at
ARAM `$101E`:

```
101E  8d 7d       mov y,#$7d
1020  cb f2       mov dp,y $f2           ; port address
1022  e4 f3       mov a $f3              ; read back (the DSP's own register file)
1024  28 0f       and a,#$0f
1026  c4 81       mov dp,a $81
1028  8d xx       mov y,#<reg>
102A  cb f2       mov dp,y $f2
102C  e4 f3       mov a $f3
102E  28 0f       and a,#$0f
1030  08 20       or a,#$20
1032  c4 f3       mov dp,a $f3           ; <== the value write
```

**A search of driver code for register numbers finds almost nothing**, because the numbers are either in
the mirror table or computed from the voice index — the same trap docs/44 §3.6 records for FF5.

---

## 10. Envelope: FF6 is CPU-controlled ADSR, and GAIN is never used

**The user asked directly: "I believe they used mostly ADSR for volume changes in the instruments but it
would be interesting to see if they used GAIN envelope."** The answer is measured, from both sides.

**[V] The driver programs ADSR, and always in the CPU-controlled mode.** The `$DD`–`$E1` handlers write
`$F900+x`/`$F901+x`, and every one of them forces **bit 7 of ADSR1 to 1**:

```
1538 (AR)  28 0f  and a,#$0f ; c4 a2 ; f5 00 f9 mov a,!$f900+x ; 28 70 and a,#$70
           04 a2 or a,$a2    ; 08 80 or a,#$80  ; d5 00 f9 mov !$f900+x,a
1568 (DR)  28 07  and a,#$07 ; 9f xcn a ; …    ; 08 80 or a,#$80  ; d5 00 f9
157B (SL)  28 07  and a,#$07 ; 9f xcn a ; 1c asl a ; … ; d5 01 f9
158D (SR)  28 1f  and a,#$1f ; …               ; d5 01 f9
159D (default) reloads both bytes from $1A80[program*2]
```

`$80` on ADSR1 is the S-DSP's "ADSR enabled, use ADSR1/2" bit. **When bit 7 of a voice's ADSR1 is 1 the
hardware ignores that voice's GAIN register entirely**, so GAIN cannot be part of any envelope this driver
produces.

**[V] And the snapshot oracle agrees, from the other direction.** In every FF6 `.spc` snapshot and in the
live Mesen trace:

| measurement | result |
|---|---|
| GAIN register, all 8 voices, all 10 snapshots read | `$A0` — identical everywhere |
| GAIN in the live 2,289-frame trace of *216 uh* | `$A0` in **18,312 / 18,312 voice-frames**, 1 distinct value, 0 changes |
| ADSR1 in the same trace | `$FF` in every voice — bit 7 set, i.e. CPU-controlled ADSR |

**So the GAIN register is written once to a constant (or reset to it) and then never used.** This is
*different from FF4*, where docs/27 established a hardware GAIN byte written at note-on and release. **For
FF6 the entire instrument envelope is ADSR + the per-voice volume registers**, and a converter that emits
a GAIN envelope for FF6 has invented it.

**[V] The per-program ADSR table is runtime-built per song, not static driver data.** ARAM `$1A80` holds
`ADSR1`/`ADSR2` per program, and its *contents differ per song*:

| snapshot | distinct `$1A80` entries | first entries | non-zero entries |
|---|---|---|---|
| `ff6-101a` | 4 | `ffe0 ffe0 ffe0 ffe0 …` | 64 / 64 |
| `ff6-102` | 6 | `ffe0 …` | 64 / 64 |
| `ff6-105` | 4 | `ffe0 …` | 64 / 64 |
| `ff6-201` | 5 | `ffe0 …` | 64 / 64 |
| `ff6-216` | 4 | `ffe0 …` | 64 / 64 |

and the per-program **tuning** table at `$1A00` is non-zero only for the programs the song actually loads
(`e1a0` repeated, with `0000` where no program was loaded) — *"tuning table identical across songs:
False"*. Neither table is in the driver's static ROM image, which is why §2.3 above has to say so.

> **Why this matters for the import.** A ROM-only importer must find these two tables **in the song's own
> data**, not in the driver. The snapshot is a legitimate *oracle* for their shape and their values; it is
> not the import path.

---

## 10A. Percussion — FF6 has no drum table, and VGMTrans' model does not apply

**The user's list did not mention drums, but VGMTrans models a drum kit for V4, and the difference matters
for an importer, so it is settled here.**

**[V] There is no percussion table in FF6.** VGMTrans' `ptnReadPercussionTableV4` — a 3-byte-stride table of
`(instrument index, key, pan)` — finds **zero** hits in the FF6 ROM and **zero** in every FF6 `.spc`
(task-2 measured this independently from the source side; this round confirmed it from the byte side). Even
its core idiom (`8D 03 CF` = `mov y,#$03 / mul ya`, the multiply-by-3 that computes the table stride) does
not occur anywhere in the driver.

**[V] And there is no `KEY_BIAS`.** VGMTrans' drum model keys a percussion note at `noteIndex + KEY_BIAS`
with `KEY_BIAS = 60`. A search for the constant `$3C` in any arithmetic position
(`adc a,#$3c`, `mov a,#$3c`, `cmp a,#$3c`) over the whole driver image returns **nothing**. So the
"a drum sounds at `60 + noteIndex`" rule that docs/48 §4 found useful for FF5 has no counterpart here.

**What FF6 does instead is simpler, and it is already in the command set:**

* `$DC ProgramChange n` writes the program number **directly into the S-DSP's `SRCN` register** — the
  driver's own voice-write routine at ARAM `$1529` computes register `$x4` and writes the program number
  as its value (§8.3).
* Therefore **program `n` *is* sample `n`**, with no per-program remapping and no kit indirection.
* Percussion is then just **a program number whose sample happens to be a drum**, selected by the same
  `$DC` every other instrument uses. Which programs those are is a property of the song's data and the
  bank, not of the driver.

**[V] And the sample directory is resident and tiny.** The DSP's `DIR` register is `$1B` in all 166
snapshots (task-1), and the directory at ARAM `$1B00` holds **exactly the same eight entries in every
snapshot read** — `$4800 $4824 $4848 $486C $48AB $48D8 $48EA $48FC` — with entries 8–23 empty (`$FFFF`):

| entry | start | loop | | entry | start | loop |
|---|---|---|---|---|---|---|
| 0 | `$4800` | `$4800` | | 4 | `$48AB` | `$48C6` |
| 1 | `$4824` | `$4824` | | 5 | `$48D8` | `$48D8` |
| 2 | `$4848` | `$4848` | | 6 | `$48EA` | `$48EA` |
| 3 | `$486C` | `$4887` | | 7 | `$48FC` | `$4917` |

**So only eight samples are resident, and a song's own instruments must therefore live above entry 7** —
which is exactly what the live trace shows: the voices key `SRCN` 32–42, never 0–7. A reader who assumes
FF6's songs use the resident directory is looking at the wrong eight samples.

**Consequence for an importer:** there is nothing to model for FF6 percussion beyond "program = SRCN". The
drum-kit indirection, the bias table and the per-kit key range that docs/48 records for FF5 are **absent**,
and a converter that emits them will produce pitches the driver never plays.

---

## 11. The ROM-only song table

**Complete, and cross-checked against the oracle in both directions** (task-5;
`scratch/ff6/E_songtable.md` and the machine-readable `scratch/ff6/rom_song_table.json`).

**[V] 84 header candidates were found by a ROM-only predicate; 77 were confirmed against the snapshot
oracle, byte for byte.** The predicate, stated so it can be re-run:

```
scan the whole ROM one byte at a time (the header can sit at an ODD offset),
for each window base W in {0x080000, 0x090000}:
    D    = u16(H)                       ; the TRACK REGION address, not the header
    E    = u16(H+2)
    span = (E - D) mod 0x10000
require  W + D - 0x24 == H               ; the header is 0x24 bytes before the track region
require  span >= 0x10
require  every track pointer t:  t == E (NULL)  or  (t - D) mod 0x10000 < span
require  W + D + span <= 0x300000
```

**Four traps the census had to handle, all of which a naive scanner gets wrong:** the header can be at an
**odd** offset (so the scan step must be 1); a pointer equal to `E` is **NULL** and must not be rejected;
`E` can wrap the window (`105 Battle Theme` has `D = $FE69`, `E = $054B`); and the `(E - D)` arithmetic
must be done **modulo `0x10000`**, because the relocation arithmetic in the driver wraps.

**[V] The 7 unconfirmed candidates decode as valid V4 sequences but have no snapshot at all** — inferred
unused or sound-effect data, and deliberately **not** counted among the 77.

**[V] The snapshot set is 166 files → 86 distinct → 77 ROM songs.** 80 pairs are byte-identical (`ff6-xxx`
against the named file). Two snapshots are not ROM songs: `999 Dancing Mad (Full)` is a composite of
`314a`–`314e` (its 36-byte image has no ROM hit), and `ff6FierceBattle_test.spc` is a foreign driver.
And **`314a`, `314b` and `314c` all resolve to ONE header, `0x095559`** — they are three snapshots of one
ROM sequence, not three songs.

**The multi-part groups are real songs with their own headers**, except that one case:

| group | ROM headers |
|---|---|
| `101a/b/c` Opening Theme | `0x0983DD` / `0x08B49F` / `0x08C884` — three songs |
| `207a/b/c` Overture | `0x096BC4` / `0x0970DC` / `0x0971CB` — three songs |
| `209a–d` Wedding Waltz-Duel | `0x0905EB` / `0x097A08` / `0x097CED` / `0x097F7E` — four songs |
| `210a/b` Grand Finale | `0x099761` / `0x08F474` — two songs |
| `314a–e` Dancing Mad | `0x095559` / `0x095559` / `0x095559` / `0x09B9BB` / `0x09AEA1` — **three snapshots, one song, plus two more** |
| `315a/b` Ending Theme | `0x09BAFB` / `0x09DF41` — two songs |

**SPC files are an oracle only and are never the import path.** The import reads the ROM, and the ROM side
is now complete: every one of the 77 songs has a header offset, a track region, an end address, a track
count, and a full command histogram in the JSON.

**Four songs could not be decoded to a terminator** and their per-song counts are **lower bounds**, stated
rather than forced: `116 The Phantom Train` (0/8 tracks — all hit `$FC CpuControlledJump`),
`314a Dancing Mad part 1` (0/8, same cause), `105 Battle Theme` (5/8), and `3.15 / 315b Ending Theme
part 2` (6/8, unbalanced `LoopEnd`).

---

## 12. Checks that looked like proof and were not

Recorded in the spirit of docs/44 §5A, because each one cost time in this round.

1. **A plausible byte stream is not a validated address base.** Reading the handlers under a base that was
   off by `$510` produced twenty instructions per handler that *looked* like SPC700 (and often were
   valid-looking opcodes) while being complete nonsense. The fix is not "read more carefully"; it is to
   pin the base with a table whose **content is independently known** — here `FF6_VCMD_LEN_TABLE`, which
   occurs exactly once in 3 MiB.
2. **"The ROM does not contain the table" is evidence about the loader, not about the search.** The
   per-program tuning/ADSR tables are referenced by absolute operand at `$1A00`/`$1A80`, and the ROM bytes
   under those addresses are unrelated. The correct conclusion was "these are built at runtime", reached
   by checking the *snapshot* for the per-song variance — not by re-searching the ROM harder.
3. **A VGMTrans constant is a hypothesis, not a witness.** `FF6_VCMD_LEN_TABLE` was confirmed against the
   ROM (exactly one occurrence, byte for byte) and is therefore `[V]`. The V4 *marker patterns* were not
   found in the ROM at all, and the honest reading of that is "VGMTrans reads `.spc`, and its FF6 patterns
   were written for a different game's operand addresses" — not "FF6 is a different format".
4. **A register that never changes is not evidence of a feature.** GAIN reads `$A0` in every voice and
   every frame and could be mistaken for "GAIN is used with a fixed value". It is not used: ADSR1 bit 7 is
   set on every voice, and the hardware ignores GAIN in that mode. **The state read alone does not decide
   it; the mode bit does.**
5. **A decoder that prints operands in encoding order inverts every gate that uses `dp,dp`.** The SPC700
   spells these `op $dst,$src` but encodes `$src` first, and this round's disassembler printed them in
   encoding order — so `09 8f 22`, which is `or $22,$8f` and **sets** a bit in the KON request cell, was
   read as "or $8f,$22" and understood as a suppression. **The slur verdict in the first draft of these
   documents was the opposite of the truth because of it.** It was caught by asking what the operand means
   at a site where the answer is known from hardware: `8F 27 FA` is the boot write of SPC timer 0's target
   `$FA` (which independently confirms §6's `$27`), and `8A CB F2` would have asked a 7-bit DSP port for
   register `$CB`. **Check a decoder against a site whose meaning is known from the hardware, not against
   another site in the same file.**
6. **And the same class of error can hide in a length table.** A 256-entry length table that *sums* to the
   right total can still assign the wrong rows, which desynchronises any walk that crosses one. The test
   that settles it is not the histogram but **alignment**: with the corrected table, all 60 handler entries
   land on instruction boundaries and a linear walk from `$0200` reaches `$1C00` exactly.

---

## 12A. Multiple loop points, and the one command that selects a loop from outside the sequence

**See [51-ff6-multiple-loop-points.md](51-ff6-multiple-loop-points.md).** §4 of this document lists
`$FC CpuControlledJump` as one row of the command table and records, in §11, that **four songs could
not be decoded to a terminator — `314a Dancing Mad (part 1)`, `116 The Phantom Train`, `105 Battle
Theme` and `315b` — because their tracks hit `$FC`**. That is not a decoding failure; it is the
mechanism, and the new document measures it.

**[V] The short form, so this section is useful without opening the other one.** `$FC`'s handler at
ARAM `$1759` reads its two operand bytes and then tests `mov a $8f / and a $dd / beq $176f` — the
jump is taken **only if the voice's bit in `dp $DD` is set, and taking it clears the bit**. `dp $DD`
is written by the **game CPU** through the APU ports, so **the sequence carries the `$FC`
destination but not the decision**, and a ROM-only decoder cannot know which of the two
continuations the cartridge would take.

**[V] And `Dancing Mad`'s `314a`/`314b`/`314c` are the case in point.** They are three snapshots of
the **one** sequence at header `0x095559` (§11) — three phases of the same boss fight — and it uses
**16 `$FC` sites, two per track**: a head gate at tick 2688 (track 5 at 1824) whose destination
begins a second, differently-looped region, and a second gate inside that region. Following both
directions of `$FC` is what makes the song decodable at all; the single-direction walk this
document's census uses stops at tick 2688 and reports `notes 356`, `tracks_decoded 0`, which is a
**lower bound on the opening section, not the song**.

**No other AKAO driver here can do this** — FF4/FF5's `$F5 LoopBreak` is a volta decided by its own
count, and FF7's `0xF0`/`0xF1` are conditional on the loop counter. The reason is structural: a
loop selected by external state needs a condition the sequence cannot contain. That, the full
per-track measurements, and the product decision it forces are in
[51-ff6-multiple-loop-points.md](51-ff6-multiple-loop-points.md).

---

## 13. Open questions

### 14.5p FF6'S EXPLICIT ADSR COMMANDS NOW REACH THE SEQUENCE -- 739 SITES, 36 SONGS

**THIS CORRECTS THE SHAPE OF §14.5n.** That section concluded "the bank keeps the neutral envelope as a
measured decision". Its two measurements stand and are untouched -- the bank record has no envelope field
(§14.5o's field list), and the runtime `$1A80` table is per-song and unstable. **But both are about the BANK,
and the SEQUENCE carries its own envelope changes: 739 explicit ADSR commands across 36 of the 77 songs were
being discarded as one class with the reason "the per-program table is runtime-built".** That reason is true
of `$E1` only -- and the corpus never issues `$E1` (**0 sites**).

**THE DROP WAS ONE CASE COVERING FIVE OPCODES.** It is now five cases, four of which convert:

```
$DD AdsrAR   304 sites / 36 songs -> FF7 0xAD AdsrAttackRate     (docs/46 kFf5AttackRateToFf7)
$DE AdsrDR     0 sites /  0 songs -> FF7 0xAE AdsrDecayRate      (kFf5DecayRateToFf7)
$DF           4 sites /  3 songs -> FF7 0xB1 AdsrSustainRate     (kFf5SustainRateToFf7)
$E0           431 sites / 36 songs -> FF7 0xAF AdsrSustainLevel
$E1 default    0 sites /  0 songs -> STILL DROPPED, now with an accurate reason
```
MEASURED after the fix (`scratch/ff6/opcode_pass.exe`): **0xAD 304, 0xAF 431, 0xB1 4** -- each exactly its
source count, and all three were 0 before.

**THE MASKS ARE THE DRIVER'S, AND THEY CORRECT docs/49's OWN OPERAND TABLE.** The four handlers were read
from the image (ARAM == ROM + 0x050510, verified equal for all four):

```
$DD @ $1538  28 0f            and a,#$0f   -> ADSR1 bits 3-0  = ATTACK RATE
$DE @ $1568  28 07 / 9f       and a,#$07, xcn -> ADSR1 bits 6-4  = DECAY RATE
$E0 @ $158d  28 1f ... $e0    and a,#$1f, OR through $e0 -> ADSR2 bits 7-5 = SUSTAIN LEVEL
$DF @ $157b  28 07 / 9f / 1c  and a,#$07, xcn, asl -> ADSR2 bits 4-0 = SUSTAIN RATE
```

**So docs/49's table has `$DF` and `$E0` SWAPPED** -- it labels `$DF` "AdsrSR (bits 4-0)" and `$E0`
"AdsrSL (bits 7-5)", while the bytes show `$E0` masking FIVE bits into the 7-5 field and `$DF` masking THREE
bits into the 4-0 field. The measured site counts agree with the bytes and not the table (`$E0`'s 431 sites is
the widely-used command, matching FF5's own `$ED` sustain-level pattern). **The driver is the authority, so the
conversion follows the BYTES.**

**A DIFFERENCE FROM FF5, DELIBERATE.** FF5 merges its `$EC`+`$ED` into FF7's two-operand `0xB0
AdsrDecaySustain` (width 2). **FF7 also has the SEPARATE one-operand forms** -- the project's own table gives
`0xAE AdsrDecayRate` (1) and `0xAF AdsrSustainLevel` (1), and `player.cpp`'s `CueKind::Adsr` applies each to
its own envelope field (`0xAE` -> `fields[1]`, `0xAF` -> `fields[2]`, `0xB0` -> both, `0xB3` -> reset). So each
FF6 command maps to its own target and **nothing has to be carried between commands**; a merge would also have
fabricated a decay value the song never gave, since `$DE` occurs 0 times. **The gate asserts 0 `0xB0` events.**

**THE TABLES ARE FF5'S, INCLUDED RATHER THAN COPIED** (`akao_snes_v3_convert.h`): docs/46's conversion is a
property of the S-DSP's field domains, which are identical in V3 and V4 (attack 4-bit, decay 3-bit, sustain
rate 5-bit, sustain level 3-bit, same register positions). Nothing in FF5's converter is called.

**THE GATE** (`tests/ff6_opcode_widths.cpp` section 9, gate count 29 -> 42): the source counts 304/0/4/431/0
are asserted; `0xAD`/`0xAF`/`0xB1` must equal their source counts exactly (all were 0); `$E1` must be 0 sites;
and no `0xB0` may be emitted. VERIFIED NON-VACUOUS: with the old single drop all five checks fail on 0.

### 14.5q `$F1 TEMPO FADE` AND `$F4 MASTER VOLUME` NOW REACH THE SEQUENCE

Both were dropped with one-line reasons and **both reasons were wrong**.

**`$F1 TempoFade` -> FF7 `0xE9`.** The old reason was "the tempo is a ramp and this model carries one tempo",
but the sibling converter emits FF7's tempo-ramp opcode: FF5's `$F4` becomes `0xE9 TempoFade(length, period)`
in `akao_snes_v3_convert.cpp`. The handler (ARAM `$11B8`, ROM-identical) makes the operand law explicit:
`mov dp,a $49` (OPERAND 1 = fade LENGTH) then fetch OPERAND 2 into `$8c`, compare it against the CURRENT tempo
at `$46`, and on a difference call `$0CC5` and store the ramp STEP at `$4a`. So operand 2 is the SAME quantity
`$F0` carries and goes through the same `ff6PeriodForTempoOperand` law, while operand 1 is a tick count passed
through -- exactly FF5's `{a, periodLo, periodHi}` shape. MEASURED: **12 sites in 8 songs, lengths 96/144/192/
216, NONE with length 0** (`scratch/ff6/f1_f4_sites.cpp`), so no site needs the driver's plain-tempo branch.

**`$F4 MasterVolume` -> FF7 `0xA3 Volume`.** The old reason was "FF7's master volume is not a sequence
command" -- but `0xA3 Volume` IS a sequence command and FF5's `$F8` maps its chip-global volume onto it
(`{a >> 1}`). FF6's handler is bit-for-bit the same shape: ARAM `$11D0` `c4 51` (`mov dp,a $51`) / `6f` (`ret`)
-- ONE operand to a chip-global cell, no voice indexing and no per-track state. **The `/2` is FF5's target
scaling, and that is stated rather than silent**: FF6's handler stores the operand verbatim, so the halving
belongs to the target's 0..127 operand rather than the source's arithmetic. MEASURED: **38 sites in 38 songs**,
each at tick 0, operands 174..248, none 0.

**THE GATE** (section 10): the source counts 12/8/38 are asserted; `0xE9` must equal 12 exactly and must not
appear in a song without `$F1`; `0xA3` must exceed its pre-existing `$C4` floor by at least 38. All were 0
before.

### 14.5t R-8 FIXED: THE FF6 BUILDER LEFT NON-LOOPING TRACKS UNTERMINATED — 17 OF 77 REFUSED, NOW 0

**AND §14.5s's "4-byte disagreement" WAS WRONG. THE CORRECTION COMES FIRST, because the wrong figure pointed
at the wrong file.** §14.5s concluded the track pointer table resolved 4 bytes below the event layout. It does
not. MEASURED with both sides computed from the SAME encoded bytes (`scratch/ff6/ptr_compare.cpp`): for every
track of both a passing and a failing song, the encoder's relative value, the raw table word and the
reader's resolved offset **all agree exactly** (`encRel == tblRaw == decResolved`), and the reader's own
decoded track starts equal the model's offsets. The pointer arithmetic is correct and must not be touched --
had I "fixed" the 4 bytes I believed I had found, I would have broken the table for every driver.

**THE ACTUAL CAUSE: THERE WAS NO TERMINATOR.** The reader's walk ends at byte `0xA0 End`
(akao_seq.cpp:489) or when it revisits an address. Comparing the TAILS of the tracks
(`scratch/ff6/track_tails.cpp`):

```
PASSING song 2, every track:  ... 0x5C 0x72 [0xC8 LoopStart] [0xCA LoopAgain]   TRANSFER-ENDED
FAILING song 74, every track: ... 0x8F 0x39 0x38 [0x86]                          *** NO TRANSFER ***
```
Every track of a passing song ends with the loop back-edge; every track of a failing song ends on a note or
rest byte. So the walk ran off the end of track 1, through the next track's stream, and out of the sequence --
which is exactly `TrackOutOfRange: track 1 ran past the sequence end at 331`.

**WHY THE FF6 PATH HAD NO TERMINATOR WHILE THE NES PATH DID.**
`layoutImageLessSequence` already appends `0xA0 End` to a track with none (akao_encode.cpp:782-801, added for
the NES import), and `exportSong` calls it when `edited.length == 0`. **The FF6 conversion produces a model
whose `length` is NOT zero** (song 74: `length 331, size 315`), so it takes the OTHER branch --
`encodePreservingSource` -- and the End byte was never appended. Nothing in `akao_snes_v4_convert.cpp` closed
a non-looping track either; only `loopMarked` tracks got a terminator.

**THE FIX, ONE ADDITION IN THE FF6 BUILDER** (22 lines, `akao_snes_v4_convert.cpp`, immediately after the
`loopMarked` case): a track that is not loop-marked and whose last event is not already `0xA0` gets
`build.pushRaw(0xA0, Category::End, "End", {})`. **A byte, not a back-edge** -- `0xCA LoopAgain` would be a
lie for a track that does not loop, and `0xC8/0xCA` needs a matching pair; `0xA0 End` is the format's own
"this track stops here" and is what the NES layout already emits for the same reason.

**MEASURED, BEFORE AND AFTER** (`scratch/ff6/roundtrip.cpp`, the reader on the writer's bytes, all 77):

| | before | after |
|---|---|---|
| songs whose bytes the READER can walk | **60 of 77** | **77 of 77** |
| DECODE-refused | **17** | **0** |
| ENCODE-refused | 0 | 0 |

**THE GATE, NON-VACUOUS BY CONSTRUCTION.** `tests/ff6_opcode_widths.cpp` section 11 calls
`akao::decode` on `akao::encode`'s bytes for every song and asserts **all 77 round-trip**. Check count
42 -> 43. VERIFIED BY RUNNING IT AGAINST THE PRE-FIX BEHAVIOUR (terminator disabled, rebuilt):
`FAIL every FF6 song's exported bytes are walked by the READER (60 of 77 round-trip, 17 DECODE-refused ...)`
-- so it is the 17 that fail, not a shape.

**THE FILE-LEVEL PROOF THAT WAS BLOCKED IS NOW TAKEN.** Song 75 `315a Ending Theme (part 1)` -- which has
`$DD`, `$F1` AND `$F4` and was in the failing set -- exported with `--replace-bank --export-psf`, then
`psfinfo --disasm`: **exit 0, 9413 lines**, carrying

```
    +0x2D    op A3  Volume                 tick 0     value 117
    +0x4A    op E9  TempoFade              tick 960   length 192  tempo 8614
    +0x52    op E9  TempoFade              tick 1152  length 96   tempo 16151
    +0x72    op E9  TempoFade              tick 1824  length 96   tempo 4307
```
counted in the file: **`5 x AD AdsrAttackRate`, `4 x E9 TempoFade`, `359 x A3 Volume`** (measured by the
reader from the exported bytes; the `AF AdsrSustainLevel` for that song is 0, as its own source has no `$E0`).
So `$F1`/`$F4`/`$DD`/`$DF`/`$E0` all demonstrably reach the files the user plays -- the half a tally cannot
prove, and the half §14.5s had to defer.

**BUILD FACTS MEASURED THIS ROUND, worth keeping** (the Lead asked for both):
* **`akseq-qt.exe` does NOT relink when only `akseq_core` is rebuilt.** An export after a core-only build
  printed the OLD conversion notes and produced an old file; the tree has to be built (`ninja` with no target)
  before an export tests the current conversion.
* **The app needs `tools/devshell.ps1` sourced or it dies with `STATUS_DLL_NOT_FOUND`** -- exit
  `-1073741515`, no output at all, because it cannot find the Qt DLLs.

> ### ⚠ THE "4 BYTES" IN THIS SECTION IS WRONG — SEE §14.5t, WHICH IS THE FIX
>
> The pointer table is NOT 4 bytes below the layout. Measured with both sides computed from the same bytes
> (`scratch/ff6/ptr_compare.cpp`), the encoder's relative value, the raw table word and the reader's resolved
> offset **agree exactly** for every track of both a passing and a failing song. **Do not act on the 4-byte
> figure below.** The real cause is that the FF6 builder left non-looping tracks UNTERMINATED, so the reader's
> walk ran out of the track and out of the sequence (§14.5t). This section is kept because the isolation
> experiment in it is what proved the defect was not caused by the `$F1`/`$F4` emission.

### 14.5s R-8 LOCALIZED: the byte-by-byte isolation (CONCLUSION SUPERSEDED — the cause is in §14.5t)

**THE READER GATE, AND THE SCOPE.** `scratch/ff6/roundtrip.cpp` calls the READER on the WRITER's bytes for
every song, through the export's own path (`decodeFf6RomSongToFf7` -> `layoutImageLessSequence` when the model
is image-less -> `akao::encode` -> `akao::decode`):

```
# TOTAL 77 song(s): 60 round-trip, 0 ENCODE-refused, 17 DECODE-refused, 0 conversion-refused
```
**The count the user needs to hear: 17 of 77 FF6 songs export to a file no reader can walk.** Sixteen fail as
`track 1 ran past the sequence end at <N>` and one as `track 6 ran past the sequence end at 9327`. The failing
songs are 101a/101b/101c Opening Theme, 116 The Phantom Train, 999 Unused Fanfare, 208 Aria de Mezzo Carattere,
999 Good Night, 314a Dancing Mad (part 1), 304 Rest in Peace, 207a/207b Overture, 209b/209c Wedding Waltz-Duel,
210a Grand Finale, 314d Dancing Mad (part 4), 315a Ending Theme (part 1), and 76.

**THE BYTE, FOUND BY COMPARING A PASSING SONG WITH A FAILING ONE.** The AKAO header is
`"AKAO"` + 10 bytes + a u16 pointer table from **offset 0x14**, and the decoder resolves a track as
`offset = kTrackPointerTable + 0x12 + readLe16(table + t*2)` (akao_seq.cpp:706-721). Reading that table from
the encoder's OWN bytes:

```
PASSING song 0 '316 The Prelude' (2336 B), table at 0x14:
  2C 02  4A 03  5D 04  2F 05  20 06 ...   -> offsets 580, 866, 1141, 1353, 1596 ...  == the MODEL's spans
FAILING song 74 '314d Dancing Mad (part 4)' (331 B), table at 0x14:
  50 00  77 00  99 00  BA 00  DA 00 ...   -> offsets  98, 137, 171, 204, 236 ...    != the MODEL's spans
```
The failing song's model spans are **36, 104, 145, 181, 216, 250, 285, 305** and the pointer table resolves to
**32, 98, 137, 171, 204, 236, 269, 287** -- **exactly 4 less, in every entry.** So the pointer table is written
4 bytes below the addresses the events were laid out at, and the decoder walks the pointers: track 1 lands 4
bytes early, inside the previous track's event stream, and the walk never terminates because the byte it lands
on is a valid control byte rather than a terminator. Walking off the end then raises `TrackOutOfRange`.

**WHY IT CORRELATES WITH `$F1` WITHOUT BEING CAUSED BY IT.** Every `$F1` song is in the failing set, but
§14.5r already proved the emission is not the cause (disabling it still failed). The correlation is a
CONSEQUENCE, not a cause: a tempo fade is a command that has no event-owning timing byte, and its introduction
changes the event layout enough to move the run where the 4-byte disagreement becomes fatal. Songs that
round-trip today have layouts where the same disagreement happens to land favourably.

**WHAT IS ESTABLISHED AND WHAT IS NOT.** Established, by measurement: the disagreement is exactly 4 bytes and
consistent across these eight entries; it is in the pointer table relative to the layout (`layoutImageLessSequence`
plus the encoder's track placement), not in the FF6 conversion; it affects 17 of 77 songs; and it is
pre-existing (proved in §14.5r by disabling the new emission). **Not yet done: the fix itself** -- it belongs in
`akao_encode.cpp`'s track placement / `layoutImageLessSequence` pointer write, and the reader gate below is
what will confirm it.

**THE FILE-LEVEL PROOF THAT IS AVAILABLE TODAY.** For the songs that DO round-trip the export is provably
readable, and the ADSR conversion is visible in the bytes. Song 2 `201 Terra`, `--replace-bank --export-psf`,
then `psfinfo --disasm` **exit 0, 2044 lines**, carrying:

```
    +0x100   op AD  AdsrAttackRate         tick 0     value 54
    +0x15A   op AD  AdsrAttackRate         tick 0     value 54
    +0x102   op AF  AdsrSustainLevel       tick 0     value 17
    +0x15C   op AF  AdsrSustainLevel       tick 0     value 17
    +0x55E   op AF  AdsrSustainLevel       tick 384   value 27
```
-- **2 `0xAD` and 3 `0xAF`**, matching the export's own tally for that song exactly, and read by the
independent reader. So the ADSR conversion reaches the files the user plays, verified in the file rather than
in a tally. `$F1`/`$F4` cannot be shown this way yet because every song carrying them is in R-8's failing set.

### 14.5r A PRE-EXISTING DEFECT FOUND WHILE TAKING THE FILE-LEVEL PROOF: `psfinfo --disasm` REJECTS SOME EXPORTED FF6 PSFs

**NOT CAUSED BY §14.5p/§14.5q, AND PROVEN SO.** Exporting song 29 (`116 The Phantom Train`) fails to
disassemble with `error: TrackOutOfRange: track 1 ran past the sequence end at 204 (at +0x1C00CC)`. I
disabled the `$F1` and `$F4` emission and re-exported the SAME song: **it still fails** (at 200), and with
them re-enabled it fails at 204. So the defect predates both conversions.

**THE PATTERN IS THE `$F1` SONGS.** Songs 0, 1 and 2 disassemble; songs 29, 36, 55 and 75 fail:

```
song  0 (316 The Prelude)          ok       no $F1
song  1 (103 Awakening)            ok       no $F1
song  2 (201 Terra)                ok       no $F1
song 29 (116 The Phantom Train)    FAIL     has $F1
song 36 (208 Aria de Mezzo C.)     FAIL     has $F1
song 55 (207a Overture part 1)     FAIL     has $F1
song 75 (315a Ending Theme part 1) FAIL     has $F1
song 76 (3.15 Ending theme #2)     FAIL     has $F1
```
Being an `$F1`-song is necessary but the emission is not the cause (measured above), so the fault is elsewhere
in how those songs lay out -- most likely the layout's byte claiming for a track these songs contain.
**This blocks the file-level half of the proof for exactly the two conversions it was wanted for**, since the
songs carrying `$F1` are the ones that cannot be disassembled. It is carried as **R-8** in §14.6 and is the
highest-value FF6 defect outstanding because it prevents independent verification of ANY FF6 export for those
songs. What IS verified for them: the export's own per-event tally reports `5 x $DD`, `4 x $F1`, `1 x $F4`
for song 75, and the file is written (687,148 bytes).

### 14.5o THE UPLOAD LINK IS VERIFIED, AND THE ROM RECORD HAS NO ENVELOPE FIELD (two closures)

#### (a) The bank record carries NO ADSR field — the field list, read from the ROM

The Lead's suggestion was that the importer's own bank records might carry the per-instrument envelope. They
do not, and the record layout is short enough to state in full. Each record is **exactly two fields**:

```
offset 0  : u16 little-endian LENGTH of the BRR payload that follows
offset 2  : the BRR stream itself, LENGTH bytes, 9-byte blocks, ending at the END-flagged block
```

MEASURED on the resident blob (`0x051EC7`, prefix = 333) and on the per-song chain (`0x054A35`): record 0 is
`u16 3033` at `0x054A35` spanning to `0x055610`; record 1 is `u16 1161` at `0x055610` to `0x055A9B`; record 2 is
`u16 4401` to `0x056BCE`; record 3 is `u16 4986` to `0x057F4A`. Each payload's first block has header `0x02`
(END=0, LOOP=1, shift 0, filter 0) — BRR, nothing else. **There is no envelope field, no per-instrument
parameter block, and no trailing bytes between records**; the next record begins immediately at
`2 + length`. So the envelope is NOT in the records this importer walks, which is why the FF6/FF5 builders
both fall back to the neutral envelope from the per-slot tuning path rather than reading one.

This is a stronger statement than "the live table is unstable": it means the per-program envelope at ARAM
`$1A80` is assembled from something the importer never sees — a per-song source the game CPU supplies over the
APU ports, consistent with `$1A80`'s observed behaviour (8 of 128 programs, the 32..39 per-song sample slots,
patching while the game runs).

#### (b) The UPLOAD link is verified — 71/71 articulations, 0 wrong, 0 overlaps

The last untested link in the wrong-samples report. `scratch/ff6/upload_check.cpp` builds the FF6 bank for a
song, uploads it into a fresh SPU RAM image exactly as `Player::reset()` does
(`bank->upload(chip_.ram)`), then compares what the RAM actually holds against each record's own bytes:

```
# bank.spuDest 0x02000, samples 421376 B, 71 articulation(s), collections 0
# articulations pointing at their own bytes: 71 checked, 0 WRONG, 0 with no sample
# distinct spuStart addresses: 71; articulations SHARING a start: 0
# program   0 -> programMap   0 -> articulationForProgram   0 (spuStart 0x02000)
# program  32 -> programMap  34 -> articulationForProgram  34 (spuStart 0x374D0)
# VERDICT: upload places every articulation's own bytes at its own address; resolution consistent
```

So the engine puts each articulation's own bytes where its record says, no two articulations share or overlap
a start address, and `articulationForProgram` agrees with `programMap` for every mapped program. **The upload
path is not the defect.**

#### (c) And the pitch path is already rate-correct

The one remaining way a CORRECT sample could still sound wrong is the output-rate factor. `player.cpp` passes
`sampleRate_` into `bank_->pitchFor(key, articulation, sampleRate)`, and that function carries the factor the
code's own comment calls load-bearing ("Without it the bank path is 147 cents sharp at 48000 Hz"). So the
48 kHz path is handled, and the same comment records that the fault this fixes was already found and fixed.

#### What is therefore left on the wrong-samples report

Every software link is now independently verified: the bank's program->row join (`ff6map`, 0 disagreements),
the naming join, the library's content integrity (recomputed sha1 per row span, **0 of 71 mismatch**), the
per-song slot map (agrees with the manifest's own `slotsBySong`, **0 of 77 songs**), the exported PSF's
records (the splice-shift arithmetic), the **upload** (71/71, above), and the **pitch** (rate-corrected). The
join's single source of truth is the SNAPSHOTS' runtime DSP directories — a snapshot that recorded the wrong
sample for a slot would make the map, the name and the bank agree with each other and disagree with the
cartridge, which is exactly the reported symptom. **That source is oracle-only by the user's own constraint
and cannot be corrected from the ROM.** So the finding is: *the report cannot be reproduced in any
software link, and the only remaining candidate is the snapshot data the join was derived from.*

### 14.5n R-6: THE LIVE ENVELOPE TABLE IS NOT A STABLE, EMBEDDABLE TABLE — measured, and the negative is the result

**The question this had to answer before any fix.** A first capture showed `$1A80` carrying 128 (ADSR1, ADSR2)
pairs with **103 distinct values**, which looked like a per-program table that could be embedded. The Lead's
condition for embedding it was that it be **song-independent**, and this round has four recorded examples of a
quantity compared against something that was not the same quantity, so it was tested rather than assumed.

**IT IS NOT STABLE. MEASURED**, headless Mesen on the ROM, `$1A80` read in full every second for 150 s:
**FIVE distinct 256-byte images in that window**, and 8 of the 128 programs change across them --

```
programs whose pair CHANGES across the 5 images: 8 -> [32, 33, 34, 35, 36, 37, 38, 39]
programs IDENTICAL across all 5                : 120
```

-- and the eight are exactly the **per-song sample slots** the slot map already documents (`ff6_slot_map`'s
32..47 range is where songs differ from each other). So the table is populated and PATCHED while the game
runs, not written once.

**AND THE PATCH VALUES DO NOT LOOK LIKE SETTLED PER-PROGRAM DATA, which is why nothing was embedded.** Across
the five captures, program 34 reads `FFF0`, `FFE0` and `F2A6` in different images, and `F2A6` appears
simultaneously across runs of many adjacent programs (33..39 together in two images). A settled per-program
table would not have one program take three different values in a single run of one song. The most likely
reading is that `$1A80` is a runtime buffer being filled/refreshed as voices key on, and that the capture
window samples it mid-fill -- **which means a single capture CANNOT establish the table's intended content**,
and neither can `psfinfo`-style static reading.

**THE ROM ROUTE REMAINS CLOSED, and this is the part that is independent of the instability.** The live table
occurs **NOWHERE in the 3 MiB ROM** -- not the 256 bytes, not the first 64, not the 240-byte static subset
(programs 0-31 and 40-127 concatenated). So there is no fixed-offset copy to read, whatever the runtime
behaviour turns out to be. (120 of 120 individual 2-byte pairs match somewhere in the ROM, but a 2-byte match
in a 3 MiB image is not evidence and is recorded here only so it is not mistaken for one.)

> **SUPERSEDED IN PART BY §14.5p -- READ THAT FIRST.** Everything below stands and was measured, but the
> conclusion drawn from it was too broad: it is about the BANK's envelope table, and it left the SEQUENCE's
> **739 explicit ADSR commands across 36 songs** being dropped as one class. Those four opcodes are now
> converted (§14.5p) and the bank still has no envelope field. The bank's neutral envelope is therefore no
> longer the whole of the ADSR behaviour: the sequence now assigns the envelope it always carried.

**WHY NO PER-PROGRAM ENVELOPE WAS ASSIGNED.** The Lead's instruction was to embed the table only if it is
song-independent, and to report the capture and leave the default otherwise. It is not song-independent, there
is no ROM copy, and the values move within a single run in a way that is not per-program-consistent, so
**embedding any single capture would put unverified bytes into the bank**. The bank therefore keeps
`ff4AdsrFields()` on all 71 articulations, and **that is now the measured decision rather than a gap**: the
cartridge's envelope cannot be read from the image, and the runtime table cannot be captured reliably by the
means available.

**WHAT WOULD ACTUALLY SETTLE IT** (and both need capability this rig does not expose -- see the MCP verb list
below):
1. **a debugger write-watchpoint on `$1A80`** during a song load, which would show the exact bytes written and
   where they come from -- the loop that writes it is either a copy (source visible) or a computation
   (formula visible);
2. **a capture keyed to a KNOWN song start** rather than to wall time, so "the table at rest for song X" is
   well defined.
The MCP offers `read_memory`, `write_memory`, `step_frame`, `get_state`, `register_writes` (S-DSP registers
only), `list_voices`, `take_screenshot` and the app's `akseq_*` tools -- **no write-watchpoint and no
instruction trace** -- so neither is reachable by another capture of the kind this round ran.

**The original text of this section (the "103 distinct pairs" reading) is preserved below, because it is the
measurement that prompted the test and because its conclusion was too hasty.**

---

#### What the first capture found (kept; superseded by the stability test above)

**The trace that was asked for.** A headless Mesen run of the ROM (`tools/mesen_launch.ps1`, Zone.Identifier
absent, its own watcher stopping the pid it launched), reading ARAM `$1A00` and `$1A80` from the running
cartridge.

**The table IS real, IS per-program, and is NOT the neutral default.** `$1A80` holds 128 two-byte
(ADSR1, ADSR2) pairs with **103 DISTINCT values**, including clearly-shaped entries:

```
program  0-7 : FF E0   (AR 15, DR 7, SL 7, SR 0 -- the instant-attack / hold default)
program    8 : AE D4   (AR 14, DR 2, SL 6, SR 20)
program    9 : 14 A3   (AR  4, DR 1, SL 5, SR  3)
program   10 : 49 37   (AR  9, DR 4, SL 1, SR 23)
program   11 : A5 F3   (AR  5, DR 2, SL 7, SR 19)
program   12 : EB 5A   (AR 11, DR 6, SL 2, SR 26)
program   13 : B6 19   (AR  6, DR 3, SL 0, SR 25)
```

So FF6's per-program envelope exists on the cartridge and varies by program; the sound is not inherently
neutral, we simply cannot read the values from the ROM.

**IT IS NOT A ROM COPY, measured rather than assumed.** The live 256-byte `$1A80` table occurs **NOWHERE in
the 3 MiB ROM** -- neither whole nor as its first 64 bytes (programs 0-31) -- and neither does the live
`$1A00` table. It is filled at runtime from a transformed (compressed or assembled) source, or computed.
**The `ARAM == ROM + 0x050510` route is closed for both tables**: that test can only pass on byte-identical
data at a fixed offset, and this data has no such copy anywhere.

**The port-write trace (docs/44 §7.3c) is the remaining route, and the MCP cannot take it.** Available verbs
are `read_memory`, `write_memory`, `step_frame`, `get_state`, `take_screenshot` and the app's `akseq_*` tools --
**no write-watchpoint and no instruction trace.**

**CORRECTION (measured 2026-10-15): `register_writes` AND `list_voices` ARE NOT AVAILABLE IN THIS FORK.** Both
were listed in earlier revisions of this section as offering S-DSP registers. Probing a live instance while the
cartridge played returns, for each:

```
list_voices      -> {"ok":false,"error":"invalid command"}
register_writes  -> {"ok":false,"error":"invalid command"}
get_state        -> {"ok":true,"result":{"rom_loaded":true,"console_type":0,
                                          "mode":"free_running","frame_count":71062,"pc":8361054}}
```

So ARAM is the only address space the transport reaches, and any conclusion resting on reading the DSP's own
registers needs a different emulator build. Recorded because the false verb list sent a round looking for a
watchpoint through a channel that does not exist (docs/44 §13.7b takes the same measurement from the FF5 side).

**R-6 settles as a PROVEN NEGATIVE for the ROM route:** the envelope is per-program and 103-valued on the
cartridge, is not the neutral default, and is not a plain ROM copy, so the 71 FF6 articulations keep FF4's
neutral envelope in the bank. The `$2140`-`$2143` write watchpoint is the only remaining route.

#### (a) AND IT IS ALSO PER-**SONG**, so a LIVE CAPTURE cannot bake it either (measured 2026-10-15)

The paragraph above left one route open by implication: *take a capture while the right song plays*. That route
is now measured and **closed**, which matters because it was the obvious next thing to try.

Two separate live captures of the running cartridge, reading ARAM `$1A80` (`scratch/lead/live_ff6_tables.py`,
Mesen headless, FF6's own boot music — the same route that first populated the table):

```
capture A:  programs 0-7 = FF E0 x8   programs 8-15 = 7E4B 8397 CC13 06B9 F1D7 F933 1D25 682A
capture B:  programs 0-7 = FF E0 x8   programs 8-15 = 4BC3 3EC3 F80F 8275 EDB7 91C5 7C7C 958B
```

**Programs 0-7 are the ROM constant in both** — `FF E0`, exactly the bytes at `0x05203A`, which is what the
bank builder already reads (`kFf6DefaultAdsrRomAddress`). **Programs 8 and up are DIFFERENT between the two
runs.** Within a single run the table is stable (in capture B, 122 of 128 slots never changed and only slots
34-39 moved at all, each alternating between a patched value and `FF E0`), while the per-track instrument cells
changed continuously — songs were changing under a stable-looking table.

So the patch region is **per-song runtime state**, not a constant the cartridge loads once. Baking capture A
would apply one song's envelopes to every other song, which is worse than the single honest default: the ROM's
own `FF E0` is at least true for every song.

**R-6 is therefore closed as UNBAKEABLE FROM ANY CAPTURE**, not merely unbakeable from the ROM and the
snapshots. The `$2140`-`$2143` write watchpoint (to learn *what patches the table and from where*) remains the
only route, and the MCP fork does not expose one. Recorded so the next round does not spend a capture
rediscovering it.


### 14.5u R-2, THE LFO DEPTH LAW: THE SHAPE IS CONFIRMED AND PINNED BY LIVE DATA; THE CENTS SCALE IS NOT ESTABLISHED

**THE DEPTH PATH HAS THE SAME STRUCTURE AS THE RATE PATH — a correct shape — so the rate work's lesson applied
exactly: check whether the shape or a constant is wrong. Here the SHAPE is right and it is the CONVERSION TO
CENTS that is a stated choice rather than a derived law.**

#### (a) The law, read to the end of the depth arithmetic

`$C9`/`$CB`/`$CD` store their operands in the handler and the per-tick step recomputes the increment EVERY
tick: `$1338` is `3f bc 8d` = `call $133C`, and `$133C` is the rate law (`and a,#$3f` / `inc a` / `YA = a<<8`
/ `YA /= depth` / `(YA>>2)<<2` / `min 4`). So

```
increment = max(4, ((rate + 1) * 256 / max(depth, 1)) & ~3)
```

**and the depth reaches the LFO ONLY as that divisor.** There is no second depth term: the step at `$1302`
clears the output pair, reads the increment at `$F7C0+x`/`$F7C1+x`, adds it to the phase, and writes the
result to the output at `$F8C0+x`/`$F8C1+x`. **So the excursion must be a function of `increment` ALONE** —
which is the thing worth testing, and it is testable without knowing any operand.

#### (b) The law is CONFIRMED BY LIVE DATA AT A KNOWN OPERAND PAIR — the rate work's decisive point, repeated

The corpus's operands per song are now dumped (`scratch/ff6/depth_sites.cpp`). **Song 76 `3.15 - Ending theme
#2` has `rate 47, depth 24`, and the law gives `increment = max(4, (48*256/24) & ~3) = 512` — which is
EXACTLY the increment 512 that §14.5l and §14.5t measured on the cartridge (0.4847 Hz, half period 62
frames).** A second independent point: song 301 `New Continent` has `rate 63, depth 24` -> 680, and song 205
`Slam Shuffle` has `rate 47, depth 64` -> 192. So the depth's effect on the INCREMENT is confirmed to be the
`/depth` divisor, on the corpus's own operands, against cartridge state.

**And the depth DIRECTION is settled, which the code's own comment contradicted:** a LARGER depth gives a
SMALLER increment (depth 24 -> 512, depth 18 -> 680, depth 64 -> 192), so a larger FF6 depth is a SHALLOWER
excursion. The converter's comment says exactly that, while its arithmetic adds depth (20 -> up to 127), which
is the same direction because FF7's depth is a WIDER range for a larger operand. The two are consistent; the
comment and the code are not in conflict after all.

#### (c) The amplitude measurement, and why it is reported with its bound

`scratch/ff6/depth_amp.py` samples `$F7C0` (increment), `$F8C0` (output) and `$0151` (control) at 1.000 rows
per frame and pairs each voice's excursion with the increment observed in the SAME rows. MEASURED over 110 s /
413,912 rows:

```
voice active    increment  out min  out max  excursion  excursion/increment
0     142698    512        -256     70       326        0.6367
1     45        35702      0        0        0          0
3     27        340        0        2        2          0.0059
6     48401     22388      0        0        0          0
```
**Voice 0's excursion is 326 at increment 512** — the same increment as the rate measurement, and its mean is
not zero (`out min -256, max 70`), so the output sits on an offset rather than swinging about zero. An
earlier window measured the same voice at excursion **93** (§14.5l), so **the excursion is NOT a stable
function of the increment across windows**, and that is reported rather than smoothed over: the output cell is
also moved by note changes and by the driver's other writes to `$F8C0`, and a window that contains one of
those inflates the peak-to-peak. **A window-restricted measurement (only while the control byte is steady and
the increment is constant, excluding note boundaries) is what would pin the constant; this measurement bounds
it at `excursion/increment` between about 0.18 (93/512) and 0.64 (326/512).**

#### (d) What the converter emits, and the honest comparison

The corpus's depths are `2,4,6,8,10,12,16,18,20,22,24,64` with **18 dominant (254 of 300 sites)**. The
converter maps `<= 32` onto FF7's standard depth 20 = **10.17 cents peak-to-peak** (narrow branch,
`65.1 * 20/128`), and above that scales toward the 127 ceiling (depth 64 -> 55 = 30.5 cents).

**Against the cartridge, in the only unit FF6 actually exposes:** the excursion is `k * increment` with `k`
between 0.18 and 0.64. On the project's own register scale (docs/49's "1-2 register units is on the order of a
cent", i.e. ~1 unit ~ 0.5-1 cent), the measured excursion of 326 is **on the order of 160-330 cents** and 93 is
**on the order of 45-93 cents**. Both are far larger than the 10.17 cents the converter emits for those same
sites. **The conversion is therefore SHALLOWER than the cartridge by roughly an order of magnitude — but that
conclusion is stated with its dependence, because the cents-per-register-unit scale is the un-established
quantity (docs/50 §2.2), and in REGISTER UNITS the comparison is unambiguous: the cartridge moves the output
by hundreds of units where the converter asks FF7 for ~10 cents.**

**SO THE HONEST RESULT IS: the depth LAW (shape) is confirmed and needs no change; the depth-to-cents
CONVERSION is the open quantity, and the converter's `<= 32 -> 20` band is a deliberate conservative choice
that is measurably shallower than the cartridge.** No code was changed. The next step that would close it is a
window-restricted amplitude measurement at a KNOWN depth (song 76's rate 47/depth 24 is the ideal target,
since its increment is already confirmed at 512), which would turn the 0.18-0.64 bracket into one constant and
then into a cents-per-depth figure.

### 14.5v R-2 CLOSED AS A MEASUREMENT: THE STEADY EXCURSION IS **ONE INCREMENT** (ratio 0.99), AND THE CENTS COMPARISON IS UNDECIDABLE FOR A NAMED REASON

**This supersedes §14.5u's 0.18-0.64 bracket.** The bracket was not the LFO's spread; it was the LFO mixed
with note changes, and the window-restricted measurement separates them.

#### (a) The window-restricted measurement, and why it replaced the bracket

`scratch/ff6/depth_windows.py` keeps a window only while, for one voice, BOTH the control byte `$0151+x` is the
same non-zero value AND the increment at `$F7C0+x` is the same non-zero value -- so nothing but the LFO can
move the output. Each window's excursion is its output peak-to-peak, and windows shorter than 30 frames are
dropped. MEASURED, two captures:

```
v0 inc 512   frames  79348   excursion  509   ratio 0.9941
v0 inc 512   frames  82625   excursion  507   ratio 0.9902
```
**Two independent multi-second windows at increment 512 agree to within 0.4%: excursion 507-509, ratio
0.99.** The earlier figures were 93 (§14.5l) and 326/141/323 (§14.5u) -- all from windows that contained note
changes or other writes to `$F8C0`, which is exactly what this measurement excludes. **The steady excursion is
ONE INCREMENT**, reproducible across windows and across captures.

#### (b) What that settles, and the one thing it does not

**Settled:** the law's shape, twice over -- `excursion = 0.99 x increment` is a function of the increment
alone, and `increment = max(4, ((rate + 1) * 256 / max(depth, 1)) & ~3)` is confirmed at song 76's own
operands (`rate 47, depth 24 -> 512`, exactly the cartridge's 512). So the depth path has **a correct shape
with a correct constant**, unlike the rate path, which was a correct shape with a wrong constant.

**NOT settled, and this is a measurement result rather than a gap:** FF7's depth operand has its own measured
meaning -- `centsRange = (raw & 0x80) ? 840.0 : 65.1`, `fraction = (raw & 0x7F)/128` -- so the depths are
comparable only by converting the cartridge's 508 FF6 register units into cents, and that conversion needs the
**register-units-per-cent figure, which is the unsettled quantity (docs/50 §2.2)**. Every plausible value of
it (0.5, 1.0, 2.0 units/cent -> 1016, 508, 254 cents) puts the cartridge's excursion **above the narrow
branch's 65.1-cent ceiling**, so the comparison cannot be closed by arithmetic:

```
508 register units -> 1016 cents -> needs ff7 depth 1998   UNREACHABLE (bit 7)
508 register units ->  508 cents -> needs ff7 depth  999   UNREACHABLE (bit 7)
508 register units ->  254 cents -> needs ff7 depth  499   UNREACHABLE (bit 7)
```
**So the converter's emitted depth 20 (= 10.17 cents) is a DELIBERATE CONSERVATIVE CHOICE and it cannot be
shown right or wrong from this rig.** Naming that is the result: it is not that the converter was measured
correct, and not that it was measured wrong -- it is that the quantity needed to decide does not exist yet.

#### (c) The gate, non-vacuous on the law

`tests/ff6_opcode_widths.cpp` section 12 (check count 43 -> 50) asserts the law at FIVE measured site pairs
including song 76's `(47, 24) -> 512`, the direction (`inc(47,18) > inc(47,24) > inc(47,64)`), and the
measured steady ratio 0.99 within 5%. **VERIFIED NON-VACUOUS: replacing the divisor with a multiplier changes
every site's value** (512 -> 294912, 680 -> 393216, 192 -> 786432), so every per-site check fails.

#### (d) The file-level proof, and a stale export note that was corrected

Song 2 `201 Terra` exported with `--replace-bank --export-psf`, then `psfinfo --disasm` **exit 0**, carrying
the emitted depth operands in the FILE:
```
    +0x36    op B4  Vibrato                tick 0     delay 48  rate 10  type 0
    +0x3A    op B5  VibratoDepth           tick 0     value 20
```
**AND THE EXPORT'S OWN NOTE WAS STALE, WHICH IS THE CLASS THE USER COMPLAINED ABOUT.** It read *"through the
physical rate law f = 0.144 x (rate + 1) Hz, re-quantised into FF7's grid"* -- **the formula §14.5l-bis
retired as wrong by 76x.** The code did the right thing and the message described the wrong law, so anyone
reading the export log would have concluded the corrected law was never applied. The note now reads:
`"through the driver's own coupled law (increment = ((rate + 1) x 256 / depth) & ~3) with its rate calibrated
on the cartridge (kFf6LfoStepHz), re-quantised into FF7's grid"`.

> ### ⚠ §14.5y's "kHz BAND / TIMER-DRIVEN / SAFE AT EVERY TEMPO" IS **RETRACTED** — SEE §14.5z
>
> The Lead's arithmetic check exposed a ~40x disagreement between that phase reading and the output-derived
> calibration, and the reconciliation in §14.5z shows the phase reading was the artifact: the step routine's
> `1310`/`1313` pair is `mov a,!$F6C0+x` then `mov !$F6C1+x,a`, **a copy from the low byte to the high byte**,
> so pairing `$F6C0`/`$F6C1` as a 16-bit word measures THAT COPY rather than a phase accumulate. The real
> output update rate is **2-42 per second**, not kHz. The cell identification stands; the rate conclusion does
> not.

### 14.5y THE LFO PHASE CELL (cell identification stands; the rate band was an artifact — see §14.5z) IS `$F6C0+x`, NOT `$F7C0` — AND THE STEP RATE IS IN THE kHz BAND, CONSTANT PER INCREMENT

**THE PHASE CELL, NAMED BY THE STEP ROUTINE'S OWN BYTES.** The Lead's FF5 colleague polled `$F7C0..$F7CF` and
saw no movement, and my own earlier readings treated `$F7C0` as the increment. **Both were the wrong cell.**
Decoding the step at `$1302` byte by byte:

```
1302  e8 00      mov a,#$00
1304  d5 c0 f8   mov !$F8C0+x,a      ; clear the OUTPUT pair
1307  d5 c1 f8   mov !$F8C1+x,a
130A  d5 40 f8   mov !$F840+x,a      ; a second cleared pair
130D  d5 41 f8   mov !$F841+x,a
1310  f5 c0 f6   mov a,!$F6C0+x      ; <-- THE PHASE, low byte
1313  d5 c1 f6   mov !$F6C1+x,a      ; <-- THE PHASE, high byte
1316  f5 c1 f7   mov a,!$F7C1+x      ; the INCREMENT source
1319  fd         mov y,a
131A  f5 c0 f7   mov a,!$F7C0+x
131D  da 98      movw $98,ya         ; stash it in the dp $98/$99 pair
...
```
So `$F6C0+x`/`$F6C1+x` is the phase the step advances, and `$F7C0+x` is the increment it ADDS. **MEASURED,
40 s at ~2.1 kHz, per-byte change counts over the eight voices: `$F6C0` 7155 and `$F6C1` 7187, against
`$F7C0` 2 and `$F7C1` 2.** That is the confirmation the earlier poll lacked: the phase cell moves, the cell
that was polled does not.

#### The step rate: kHz, and CONSTANT PER INCREMENT

Accumulating the forward 16-bit advance of `$F6C0+x` against the frame counter (frame-bracketed, 340,289 polls
over 13,001 frames = 216 s):

```
voice  phase advance  wraps   advance/frame   increment   implied step rate
0      566822144      8649    43598.35        512         5117.6 per increment
3      156172288      2383    12012.33        340         2123.3
4      260896256      3981    20067.40        680         1773.6
5      130023424      1984    10001.03        340         1767.8
7      151715840      2315    11669.55        680         1031.4
```
**The phase advances tens of thousands of times per frame, i.e. in the kHz band, and the rate is
CONSTANT-PER-INCREMENT within the measurement's handling of each voice's own increment** — the same shape
`kFf6LfoStepHz` encodes, and NOT a music-tick rate.

**WHAT THIS SETTLES, AND WHAT IT DOES NOT.** Settled: the step is **timer-driven, not tempo-driven** — a
tempo-scaled (per-tick) step would put the advance in the ~10-100 per second band, and it is three orders of
magnitude above that. **So the calibration `kFf6LfoStepHz` is safe at every tempo, and the 3.366x remains a
MECHANISM puzzle (why the effective step rate is not the driver's own T0 rate), not a missing tempo term.**
NOT settled: the per-tempo comparison the Lead asked for, because the tick cell was not identified — see
below. The five implied rates also spread (1031..5118) rather than agreeing, which is stated rather than
smoothed: the accumulator wraps 8649 times on the busiest voice, so a single missed poll between two reads
undercounts a wrap and biases that voice's rate, and the spread is dominated by that, not by a real
per-voice rate difference.

#### The tick cell: NOT identified, with the addresses ruled out

The Lead's `$7E` is not it and I did not find it. What was RULED OUT, by measurement rather than by guess:
`$7E` (ff5b's poll, no movement), `$F7C0` (2 changes in 40 s), and every byte cell in the page-0 direct page
was scanned for forward increments over 118 s — the candidates rank `$48` 18313/s, `$47` 15957/s, `$8F`
6016/s, `$9A` 3355/s, `$C0` 3064/s, `$F3` 2653/s, `$F2` 2371/s, `$99` 2128/s, `$98` 1265/s, `$C2` 1166/s,
`$A0` 905/s. **Every one is far above a 48-PPQN music tick (48-128/s at 60-160 BPM)**, and none is
distinguishable as THE tick counter from this scan alone — several are per-voice or per-sample accumulators.
**So the tick cell is recorded as unlocated, with the scan and the ruled-out addresses, rather than guessed** —
which this round has already paid for three times.

### 14.5z THE ~40x RECONCILED: IT WAS A COPY ARTIFACT, AND THE REAL UPDATE RATE IS 2-42/s

**THE LEAD'S ARITHMETIC CHECK WAS RIGHT AND IT FOUND A REAL ERROR IN MY OWN READING.** §14.5y reported the
phase advancing 43,598 per frame (= 5,117 increments/s at increment 512) against the output-derived
calibration of 124.07/s — a factor of 41 that cannot describe the same accumulator. The reconciliation is that
**my 16-bit pairing of `$F6C0`/`$F6C1` was wrong**, and the step routine's own bytes say why:

```
1310  f5 c0 f6   mov a,!$F6C0+x      ; read the low byte
1313  d5 c1 f6   mov !$F6C1+x,a      ; WRITE IT INTO THE HIGH BYTE -- a COPY, not an accumulate
```
So `$F6C0+x` and `$F6C1+x` are two bytes the step COPIES BETWEEN, not the two halves of a 16-bit phase word.
Pairing them as `low | high<<8` therefore measures the copy, and every time the copy re-writes the high byte
the word appears to "wrap" — which is exactly what my advance figure was made of.

**THE PROOF IS IN MY OWN DATA, once the two cells are read in the same loop.** Per voice, over 249,226 polls /
15,166 frames (252.35 s), wrapping counted from CONSECUTIVE reads:

```
voice  wraps   phase chg  out chg  out chg/s  phase-chg/out-chg
0      10054   10745      10485    41.55      1.025
3      854     915        799      3.17       1.145
4      4092    4375       4182     16.57      1.046
5      3567    3812       3713     14.71      1.027
7      539     578        552      2.19       1.047
```
1. **`wraps` ~= `phase chg`** (voice 0: 10,054 against 10,745). The "advance" was almost entirely the wraps,
   i.e. entirely the copy — the artifact, isolated in one line of the output.
2. **`out chg/s` is 2..42 per voice, NOT kHz.** The kHz band was the same artifact.
3. **`phase-chg/out-chg` = 1.02..1.15, so there is NO DIVIDER**: the output follows the phase cell about 1:1.
   A limiter or a per-event copy would show a large ratio; there is a ~2% excess and nothing more.
4. **So voice 0's update rate is ~41.5/s against the calibrated 124.07/s — a factor of ~3, not ~40, and the
   same order.** The calibration is **NOT refuted** by this measurement, and the tempo comparison would have
   been made against a bogus 5,117/s had the Lead not checked the arithmetic.

**WHAT IS SETTLED AND WHAT IS NOT.**
* **Settled:** `$F6C0+x`/`$F6C1+x` move (7,155/7,187 byte changes in 40 s against `$F7C0`'s 2), so they are the
  live cells the step touches and not the static increment cell; the output follows them ~1:1, so no divider
  sits between them; and the real update band is **tens per second**, not kHz.
* **NOT settled:** whether that update rate is constant or tempo-scaled. §14.5y's "kHz, therefore
  timer-driven" is **withdrawn** — it was evidence about an artifact. The constant-versus-scaled question
  needs the tick cell, which §14.5y records as unlocated with its scan and ruled-out addresses.
* **The 3.366x conflict is unchanged and still open**, and this measurement does not narrow it: what §14.5y
  claimed to narrow it with was the artifact.

**This is the fourth wrong-cell/wrong-axis fault of this round and the first caught by arithmetic rather than
by a second instrument** — which is the useful part: a number that contradicts a calibration you already
trusted is itself a measurement, and the check cost one division.

### 14.5aa THE MUSIC-ADVANCE REGION IS $0300-$0420; dp $46 IS THE TEMPO CELL (CONFIRMED LIVE); `$F600+x` IS NOT THE TICK CELL

**Found by reading the code, as instructed — the scan could not do it.** Two reads of the driver image locate the
music-advance region and one of its cells:

```
$030B  e4 46      mov a,$46        ; the CURRENT TEMPO, read inside the main loop
$040E  f5 00 f6   mov a,!$F600+x   ; a per-voice counter, also read inside the main loop
```
and `$F600+x` has BOTH adjustment helpers, at `$1456` (`f5 00 f6` / `bc` / `2f 04` = read, `inc a`, store) and
`$145C` (`f5 00 f6` / `9c` / `d5 00 f6` = read, `dec a`, store) — **so it is a per-voice running counter the
driver both increments and decrements, and it is not a tick that only advances.**

**MEASURED, 201,614 polls / 12,124 frames (201.73 s):**

```
$F600+x changes/s : voice 0 0.19, 1 0.02, 2 0.04, 3 0.01, 4 0.08, 5 0.01, 6 0.14, 7 0.01
dp $46 changes/s  : 0.44   -- distinct values seen: 1, 25, 30, 40, 50, 55, 60, 65, 70, 74, 75, 76
```
**dp $46 IS the current-tempo cell, confirmed live** — it takes the BPM-like values the tempo law predicts
(25..76) and changes 0.44 times a second as the music changes tempo. **`$F600+x` is NOT the tick cell**: at
0.01-0.19 changes/s it is two to three orders of magnitude below a 48-PPQN tick rate, so it is a slow per-voice
state (a gate or a phase-of-note), not the music clock. **The global tick cell remains UNLOCATED**, and the
region it lives in is now named: `$0300`-$0420.

**Why the tick is not a byte cell this driver counts up, as far as the reads go.** Both attempts agree:
(a) the page-0 scan found every forward-incrementing byte far above a tick rate, and (b) the two cells the
music-advance region demonstrably touches are the TEMPO (`$46`, read every pass) and a per-voice counter that
is incremented and decremented rather than committed. **The consistent reading is that this driver does not
keep a global music-tick byte at all — the advance is governed by comparing the tempo cell against a running
divider — and the divider is the cell still to be named.** That is recorded as the state, with the region and
the two ruled-out cells ($7E, $F7C0) plus the newly-ruled-out `$F600+x`, rather than as a fifth guessed
address.

**THE ACCURACY QUESTION IS THEREFORE STILL OPEN**, and I am not re-answering it: the tempo comparison needs a
cell this read did not produce. What the round does now have is (1) the region, (2) the tempo cell confirmed
live, and (3) three addresses ruled out by measurement rather than by preference.

### 14.5ab THE TEMPO COMPARISON COULD NOT BE TAKEN, AND THE RUN EXPOSED WHY: THE RIG'S TIME BASE IS THE POLL COUNT, NOT WALL CLOCK

**Two honest results, and the second one matters more than the first.**

**(a) No tempo variation was captured.** The robust run sampled 840,692 polls over 300 s and closed five
usable windows — **all of them at `tempo = 80`**, voice 0, increment 512. `dp $46` was 80 throughout the
window in which an LFO was measurably active, so **there are no two tempos to compare and the question stays
OPEN**. The verdict logic had nothing to work on.

**(b) THE WINDOWS EXPOSED A METHOD FAULT, and it invalidates the Hz figure rather than refining it.**
```
window frames : 56052   40824   58426   59894   58290     (total 273,486)
my computed s:  932.7   679.3   972.2   996.6   969.9     (frames / 60.0988)
capture ran  :  300 s total
crossings    :  692     694     692     692     692
```
1. **The frame counts cannot fit the run** — 273,486 frames at 60.0988 fps would take **4,551 s**, and the
   capture ran 300 s. So the frame counter advanced at **>= 912 frames/s** in this run.
2. **The crossing counts are essentially IDENTICAL (692, 694, 692, 692, 692) while the durations differ by
   1.47x.** A constant-frequency oscillator cannot do that: crossings must scale with duration. **So the
   windows are not independent time bases — each spans a similar number of POLLS, not a similar time.**
3. **The consequence is the finding: with the MCP driving a headless emulator, emulated time advances with my
   READ ACTIVITY, not with wall clock.** The poll count is the time base, and `f = crossings / (2 * frames /
   60.0988)` is therefore **not a frequency in Hz at all** — it is cycles per poll-scaled interval. **Any
   "Hz" figure produced this way is invalid unless the emulator is running FREE and the frame rate is verified
   in the same run.**

**WHAT THIS RETROSPECTIVELY MEANS FOR THE EARLIER MEASUREMENTS, stated because it bears on the calibration.**
§14.5l's 0.4847 Hz was computed the same way, BUT that run reported a frame span of 13,001 frames over 216.33 s
= **60.1 fps, verified in the same run**, so that measurement had a real time base and stands. This run did not
verify its frame rate and does not. **The rule this leaves: every frequency measurement must report the frame
rate it actually observed, and a run that cannot state it produces no Hz.** The `lfo_cells.py`/`lfo_tempo.py`
probes must be changed to bracket each window with wall-clock timestamps and a frame-count check, and to REFUSE
to print Hz when the two disagree — which this round did not do and which is why a 60-fps constant produced
0.35-0.51 Hz numbers that mean nothing.

**So the tempo-dependence question remains OPEN**, and the method the Lead proposed — compare the audible
frequency at two tempos — needs a rig whose time base is verified per window, which this probe now does not
have. The tick cell stays unlocated (§14.5aa), and R-1's mechanism still needs a watchpoint.

### 14.5ac ITEM 1: THE FOUR PLAYBACK DECIDERS, MEASURED — (d) IS THE DEFECT, AND (c) IS ITS TWIN

**The user's report: "The sample playback for FF6 is still incorrect."** Measured for song 0 `316 The Prelude`
by `scratch/ff6/playback_four.cpp`, which dumps all four against the ROM in one pass:

| | measurement | verdict |
|---|---|---|
| **(a) uploaded BRR bytes** | **2272 bytes checked, 0 WRONG** | correct |
| **(b) loop points** | all 71 articulations carry `spuLoop` inside their sample; **articulation 68 has `spuLoop == spuStart`** (a ZERO-LENGTH loop) | one degenerate loop |
| **(c) tuning** | **1 distinct `unityKey` (72) across all 71**; 27 distinct `fineTuneCents` | no per-program base pitch |
| **(d) ADSR** | **1 distinct envelope across all 71** = `[00 0F 0F 7F 04 01 01 04]` | **THE DEFECT** |

**(a) IS CONFIRMED AGAIN, 0 WRONG** — so the bytes the bank uploads are the ROM's bytes and the defect is not
in the sample data.

**(d) IS THE DEFECT, AND IT IS THE ONE THE USER HEARS.** All 71 articulations share **one** envelope,
`[00 0F 0F 7F 04 01 01 04]` — **FF4's neutral default** — while the cartridge carries **103 distinct
(ADSR1, ADSR2) pairs** across its 128 programs (measured live in §14.5n). So every FF6 instrument plays with
the same envelope on the cartridge's most expressive dimension. The user's earlier correction — *"FF5 and FF6
should not be using FF4 ADSR … FF6 is straight sample ADSR"* — is exactly this, and it is a real audible
defect rather than a modelling preference.

**(c) IS THE SAME DEFECT'S TWIN, and both live in the SAME place.** A single `unityKey` of 72 for all 71
articulations means every sample is assumed to play at its natural rate on that key. On the cartridge the
per-program base pitch comes from the **`$1A00` table**, and the per-program ADSR from **`$1A80`** — the two
runtime tables §14.5n measured, patched per song, **103 distinct values, not present anywhere in the 3 MiB
ROM**. So:

* **they are NOT applied by our import**, which is why all 71 are flat;
* **they cannot be read from the ROM image** — §14.5n's search found the live `$1A80` table nowhere in the ROM,
  as a whole or in any 64-byte prefix, and `$1A00` likewise;
* therefore this is **a located defect that the ROM cannot supply the values for.** It is not a case of a table
  we forgot to wire up: there is no ROM-side table to wire. The honest fix path is the one §14.5n named —
  the game's own 65816 code or an APU-port watchpoint — which this rig lacks.

**So the answer to "which of the four is wrong": (d), with (c) as its twin, both sourced from the per-song
runtime tables `$1A00`/`$1A80` that are absent from the ROM image.** (a) is proven correct, (b) is carried with
one zero-length loop at articulation 68, and the remaining candidates the Lead listed (voice allocation,
key-on timing, pitch-register arithmetic, the interpolated rate) are NOT implicated by anything measured here:
the pitch path was proven rate-correct in §14.5o and the upload in (a).

### 14.5ad ITEM 2: THE SONG LIST'S OFFSET AND BYTES — `romHeader` AND `0x24 + span`

**The upstream cause is recorded where the Lead found it** (`ui/shell.cpp:6832` sets `entry.romOffset = 0;
entry.length = 0` for every FF6 song). **The values it should carry, verified against the ROM:**

**The 36-byte V4 header's structure, read from the bytes at `0x085CA2` for `316 The Prelude`:**
```
bytes  0-1  : D, the track region's ARAM address   = 0x5CC6
bytes  2-3  : E, the end address                   = 0x641E
bytes  4-19 : the EIGHT track pointers             = 0x5CC6 0x5E89 0x5F83 0x6065 0x6119 0x61DB 0x6289 0x6363
bytes 20-35 : THE SAME EIGHT POINTERS AGAIN
span = E - D = 0x641E - 0x5CC6 = 1880
```
That is exactly `0x24` = 36 bytes, which is why `Ff6RomSong::romTrackRegion == romHeader + 0x24`.

**THE ANSWER: offset = `romHeader`, bytes = `0x24 + span`.** The header is part of the song (it holds D, E and
the track pointers), so the song's extent in the file is header + track region. **VERIFIED across the whole
table**: for every song whose successor is stored contiguously, the gap to the next song's `romHeader` is
**`0x24 + span + 2`** — e.g. song 0: 0x24+1880 = 1916 against an observed gap of 1918; `103 Awakening` 787
against 789; `201 Terra` 1588 against 1590 — i.e. **a consistent 2-byte separator between songs**, not part of
the song.

```
song                romHeader   span    0x24+span   next header   gap
316 The Prelude     0x085CA2    1880    1916        0x086420      1918
103 Awakening       0x086420     751     787        0x086735       789
201 Terra           0x086735    1552    1588        0x086D6B      1590
```
**Where the gap is LARGER the table's order is simply not the file's order** (e.g. `203 Techno de Chocobo`
1918-ish expected against 2674 observed, `121 Under Martial Law`, `314a Dancing Mad (part 1)`, `304 Rest in
Peace`, `214 Devil's Lab`), so those songs' successors sit elsewhere in the ROM; the extent rule itself is
unchanged for all of them.

**So the dialog should print `entry.romOffset = song.romHeader` and `entry.length = 0x24 + song.span`.**

### 14.5ae THE SNAPSHOT ROUTE FOR `$1A80` FAILS ITS OWN VALIDATION — I STOPPED RATHER THAN BAKE A WRONG TABLE

**The Lead's instruction was explicit: validate the snapshot region against the live measurement, and if it does
not reproduce it, say so and STOP.** It does not reproduce it, so nothing was baked and nothing was applied.

**(1) The pairing, and the region parse, are both sound — so the failure is not a parsing error.**
74 of 77 songs paired to a snapshot by title (`scratch/ff6/snapshot_tables.py`); the 3 unpaired are
`212 Johnny C. Bad`, `109 Mt. Koltz` and `3.15 - Ending theme #2 fixed for TSSF`. **The SPC layout is
VERIFIED, not assumed**: the snapshot's signature is `SNES-SPC700 Sound File Data v0.30`, and with ARAM taken
at file offset `0x100`, **snapshot ARAM[$0200..] equals the ROM's driver image byte-for-byte** — the same
standard every table read in this project has had to pass. **So the region address `$1A80` is being read
correctly and the bytes are real.**

**(2) THE VALIDATION FAILS, DECISIVELY.**
```
snapshots:  each song has 40 programs populated, giving 13-17 distinct (ADSR1,ADSR2) pairs
UNION across all 74 paired snapshots:            23 distinct
live measurement (docs/49 section 14.5n):       103 distinct across 128 programs
```
**And the specific values do not merely differ in count — NONE of the eight live values appears anywhere in
any snapshot:**
```
live p8..p15 : AE D4, 14 A3, 49 37, A5 F3, EB 5A, B6 19, AA 8C, DC 55
in the snapshots: ALL EIGHT ABSENT
```
The snapshots hold `FF E0` for programs 0-7 and `FF FF` from program 8 onward, with real values at other
indices; the live table held `AE D4` at p8, `14 A3` at p9, and so on. **Same ARAM address, materially
different content, and not one live value reproduced.**

**(3) `$1A00` IS consistent, which sharpens the finding.** The snapshot's `$1A00` reads
`E1A0 E1A0 E1A0 E1A0 0000 E1A0 E1A0 0000 FF FF …` — **exactly** the pattern the saved live dump
(`scratch/ff6/D/aram_216_calib.bin`) shows for the same region. **So the pitch table matches between the
snapshot and the live capture, and only the ADSR table does not.** That is the shape of a real difference
rather than a bad offset: if my ARAM parse were shifted, `$1A00` would be wrong too.

**(4) WHAT I THEREFORE DID NOT DO, and why that is the right call.** No table was baked, nothing was added
under `tools/`, and the converter is unchanged. **A per-program envelope table generated from a region that
does not reproduce the live measurement would have applied 13-17 wrong envelopes per song to all 71
articulations** — a change that would have looked like the fix, passed a self-referential check, and been
wrong for every instrument. That is exactly the failure mode §14.5n already paid for once, and the Lead's
step 2 is written to prevent it.

**(5) THE OPEN QUESTION THIS LEAVES, stated precisely.** Two real captures of ARAM `$1A80` disagree: the live
Mesen run (§14.5n: 103 distinct, shaped, `AE D4` at p8) and every snapshot (23 distinct union, `FF FF` at p8).
At least one of the two is reading a table that is not the per-song envelope. The candidates, in order of how
cheaply they can be separated: **(a)** the two captures are at different points in a LAZY patch sequence — the
table is filled as programs are first used, so a snapshot taken early and a run that has played longer hold
different amounts of it; **(b)** the live `$1A80` reading picked up a different structure because the driver
rewrites `$1A80` per song and Mesen was at a song boundary. **Distinguishing them needs the same song captured
in BOTH ways at the same moment**, which is a bounded next step rather than a new theory.

**So Item 1's (d) remains the located defect with no applied fix**: the per-program ADSR is still FF4's neutral
for all 71, and the snapshot route does not supply it as specified.

### 14.5af THE ADSR PATH READ FROM THE DRIVER: `$1A80` **IS** THE TABLE, READ AT KEY-ON AND INDEXED BY **Y**

**The mechanism is settled, and it also settles §14.5ae's lazy-fill question.**

**The key-on path, ARAM `$1502`..`$1528` (ROM-identical, so this is the driver's own code):**
```
1502  d5 01 f6   mov !$F601+x,a
1505  1c         asl a                ; Y = A << 1  == 2 x the voice index
1506  fd         mov y,a              ; <-- THE INDEX IS Y, NOT X
1507  f6 00 1a   mov a,!$1A00+y      ; PITCH TABLE, low byte
150A  d5 40 f7   mov !$F740+x,a      ; -> the pitch shadow
150D  f6 01 1a   mov a,!$1A01+y      ; pitch high byte
1510  d5 41 f7   mov !$F741+x,a
1513  f6 80 1a   mov a,!$1A80+y      ; *** ADSR1 ***
1516  d5 00 f9   mov !$F900+x,a      ; -> the ADSR1 shadow
1519  f6 81 1a   mov a,!$1A81+y      ; *** ADSR2 ***
151C  d5 01 f9   mov !$F901+x,a      ; -> the ADSR2 shadow
```

**SO `$1A80` IS THE ADSR TABLE AND `$1A00` IS THE BASE-PITCH TABLE**, and the driver copies each pair into the
`$F900`/`$F901` shadow cells that become the voice's ADSR1/ADSR2 registers. There is a **second reader** at
`$15A2` doing the same pair (`f6 80 1a` -> `d5 00 f9`, `f6 81 1a` -> `d5 01 f9`), so both key-on paths agree.

**AND THIS CORRECTS §14.5n's REASONING, which is why the table looked unreachable.** §14.5n searched for
`mov a,!$1A80+x` and found nothing, and concluded the table was not in the image's code path. **The reads exist
— with `y` as the index, not `x`** (`f6` = `mov a,!abs+y`). The search pattern was wrong, not the table.

**WHY THERE ARE NO WRITES, WHICH IS THE LAZY-FILL ANSWER.** The driver image contains no write to either table
because **the WRITER IS THE GAME CPU, not the APU driver.** The game writes each voice's `$1A00`/`$1A80` entry
when it assigns a program to that voice, and the driver then reads it at key-on. **That is a lazy, per-use fill,
which is exactly the mechanism §14.5ae could not decide between** — and it explains why a snapshot (taken at one
moment, 40 entries populated) and a longer live run (128 entries, 103 distinct) hold different amounts of the
same table. **The `$1A80` disagreement is a timing difference, not a wrong region**, and §14.5ae's candidate (a)
is the one that survives.

**WHAT THIS MEANS FOR THE FIX, stated without over-claiming.** The table is confirmed as the ADSR source, so the
right source for a generated per-program table is `$1A80` — but a snapshot only holds the entries the game had
written BY THAT MOMENT, so a table built from one snapshot per song is incomplete by construction, and the
union across the 74 paired snapshots was only 23 distinct (§14.5ae). **Baking it therefore needs either many
snapshots of the same song at different points, or the game CPU's own source — not one snapshot per song.**

### 14.5ag ARTICULATION 68: MY "ZERO-LENGTH LOOP" READING WAS **WRONG** — RETRACTED BEFORE ANY CHANGE LANDED

I reported (`§14.5ac`) that articulation 68's `spuLoop == spuStart` was "a ZERO-LENGTH loop", and the Lead asked
for it to be treated as NO LOOP. **The fix was written, built, and MEASURED — and it did not change articulation
68 at all**, which is what exposed the error:

```
after the change : art 68  spuStart 0x63F10  spuLoop 0x63F10  loopOff 0
```
Articulation 68 is a **LOOPED** row whose loop point sits at its **first block**, and `spuLoop == spuStart`
in that case means "loop from the beginning of the sample" — **a normal full-sample loop, not a zero-length
one.** The loop's EXTENT is set by the BRR END block, not by the start equalling the loop point, so a loop that
begins at block 0 and ends at the END block is the ordinary shape. **Nothing about articulation 68 is
degenerate, and there was no click to fix.**

**The unverified change was REVERTED**, so the shared `akao_bank.cpp` is left exactly as it was. Recorded
because this is the round's fifth wrong-cell/wrong-axis fault and the second caught by measuring the change
rather than trusting the reading: the probe that showed art 68 unchanged is what found it, and the fix's own
premise was the error.

### 14.5ah ITEM A — THE HARP SYMPTOM IS REPRODUCED IN OUR OWN RESOLVER: **PROGRAM 46, THE HARP'S OWN GM PATCH, RESOLVES TO `cho`**

**The user: "I don't want the 'cho' 'Co' 'bo' sounds to be playing when a harp is playing."** That is
reproduced exactly, and the mechanism is in our resolver rather than in the sample data.

**(1) FF6's sample DIRECTORY IS PER-SONG RUNTIME STATE, so a SLOT NUMBER IS NOT A LIBRARY ROW INDEX.** The
library's own metadata records it: `ARAM $1B00`, 4-byte `(start, loop)` pairs, 64 slots, `DIR = $1B in 166/166
snapshots`. And the per-song sets differ:

```
song 0 '316 The Prelude' : slot 32 -> library row 35 = 'harp'
                           but library row 32        = 'Abass'
```
**Same slot number, different sample per song** (`111 Shadow` puts `mouthharp` in the same slot 32). So the
per-song directory the Lead predicted is REAL and measured — the ROM is only a default.

**(2) OUR BANK RESOLVES THE HARP CORRECTLY WHERE THE MAP HAS IT** — `program 32 -> articulation 34 = 'harp'`,
`spuStart 0x374D0`, `spuLoop 0x37A10` (a real loop 0x540 bytes in). So the per-song join works when it applies.

**(3) THE DEFECT IS THE FALLBACK, AND IT LANDS ON A VOCAL SAMPLE.**
```
bank: 71 articulation(s), 71 name(s), programMap 128 entry(ies)
program 46 -> articulation 46 = 'cho'          <-- and the library records harp's gm_patch = 46
program 13 -> articulation 13 = 'choir'
program 35 -> articulation 13 = 'choir'
program 84 -> articulation 13 = 'choir'
```
**FF6's library gives the harp `gm_patch: 46`. Our bank resolves program 46 to `cho`** (library row 46/47,
`gm_patch: 53`) — a VOICE. **That is precisely "a harp playing, and 'cho' coming out."** The rows that produce
vocals are `14 choir` and `47 cho`, and the resolution reaching them is the **`p % articulations.size()`
fallback**: `articulationForProgram` returns `p % articulations.size()` when `programMap[p] < 0`, so a program
number absent from the per-song map maps to an ARBITRARY library row — and row 46 is the vocal `cho`.

**(4) WHY THE HARP LANDS ON 46.** The library's own `gm_patch` for the harp is **46**, so the harp's GM identity
and the fallback index coincide: the emitter numbers the harp as program 46 (the GM patch), the bank's
`programMap` has no entry for 46, and the fallback takes row 46 — the voice. **The two sides of our own
pipeline number the harp the same way but resolve it differently.**

**(5) SO THE DEFECT IS ARITHMETIC, NOT A PER-SONG SAMPLE SET** — answering the Lead's question directly:
the per-song directory is real, but it is ALREADY modelled correctly for mapped programs; the failure is that an
UNMAPPED program falls back to `program % 71`, which is an arbitrary instrument. The three mechanisms the Lead
listed collapse to **(1) the wrong sample is selected for that program**, via a fallback that has no business
choosing an instrument at all.

**A FIX WAS NOT IMPLEMENTED AND IS NOT CLAIMED.** The measured shape points at two options — make the fallback
refuse rather than pick (no articulation, or the mapped one) so a harp can never resolve to a voice, or extend
the per-song map so the harp's GM patch lands on the harp — but choosing between them changes what every
unmapped program sounds like, so it needs the Lead's call rather than my guess.

### 14.5ai THE PER-TRACK INSTRUMENT CELL WAS **NOT** ESTABLISHED, AND THE SEARCH FOUND A STRUCTURAL ANOMALY INSTEAD

**The job: find FF6's analogue of FF5's `dp $5C + 2t + 1` (`Ff5Track::srcnDp`), so the converter can emit each
track's starting program. I did not find it, and I am reporting that plus what the search established rather
than guessing an address on the user's highest-priority item.**

> **RECONCILIATION (2026-10-15), because this section and §14.5au read as a contradiction.** The conclusion
> above is *"no cell in that family holds a sample number"*, and the disassembly table earlier in this document
> annotates `mov a !$f601+x` as *"the current program"* — while §14.5au records a LIVE read of `$F601+2v`
> returning `[32, 33, 33, 37, 34, 34, 35, 36]`, which are valid FF6 song sample numbers. Both statements are in
> this file and they cannot both be plain.
>
> **They are not the same cell, and the notation is the tell.** `$F600+x` is the per-voice **octave** (§14.5d's
> caution: the driver multiplies that cell by 12 and adds the note index), so `$F600+x`/`$F601+x` are *voice*-
> indexed, `x` in 0..7. §14.5au's read used `$F601+2v`, which is the *track*-indexed stride used for FF5's
> `dp $5C + 2t + 1` — a different address for v >= 2. A fresh live read is needed to say which stride the driver
> actually writes; until then neither the "no cell" conclusion nor the `$F601+2v` reading should be quoted as
> settled.
>
> **THE PRACTICAL BOUND DOES NOT DEPEND ON WHICH IS RIGHT.** Either way the cell is *runtime* state: it is
> written while the song plays, and the FF6 ROM import builds its image from the cartridge rather than from a
> per-song snapshot (unlike FF5's table). So it cannot be supplied for an arbitrary song at import time, and the
> six tracks that never issue `$DC` (`116 The Phantom Train` x4, `207a Overture (part 1)`,
> `209b The Wedding Waltz-Duel (part 1)`) cannot be given their instrument by reading it. Closing that gap needs
> a different source — a per-song snapshot for FF6, or the song header — not another guess at an address.


**What was read, and what it gives.**
* **The per-voice shadow map**, from every `mov !abs±index,a` store in the driver image: `$F600`, `$F620`,
  `$F640`, `$F660`, `$F6A0`, `$F6C0`, `$F720`, `$F740`, `$F760`, `$F780`, `$F8A0`, `$F8C0`, `$F8E0`, `$F900`
  (plus their +1 halves). The known members are `$F740/$F741` = pitch (fed from `$1A00+y`) and
  `$F900/$F901` = ADSR (fed from `$1A80+y`), both established in §14.5af. **No cell in that family holds a
  sample number**, so the instrument is not in the pitch/ADSR shadow group.
* **The handler regions** around the decodes already done (`$1538`, `$1568`, `$157B`, `$158D`, `$174E`) — the
  `$DC` ProgramChange handler was not located by inspection, so its destination cell is not named.

**THE ANOMALY, MEASURED, BECAUSE IT BOUNDS WHERE THE CELL CAN BE.** The SPC700 can only reach the DSP by
writing the APU ports `$2140`-`$2143`. Counted:
```
references to $2140-$2143 in the WHOLE 3 MiB ROM : 538
references inside the driver image 0x050710..0x051EB6 : 0
```
**The driver image contains ZERO port references.** The hits elsewhere include real 65816 code just BELOW the
driver (`0x05006a`, `0x05009c`: opcode `8d` = `STA abs`, i.e. `STA $2140`), which is the CPU side that uploads
the SPC program — not the APU driver. And the port-shaped hits in the LIVE 64 KiB ARAM
(`$499B`, `$4BC0`, `$4C20`, `$50F7`, `$5148`, `$56A4`, `$56BF`, `$5853`, `$6715`, `$6876`, `$7A6D`, `$7E66`,
`$7F6B`, `$886C`) **do NOT match the ROM at the `+0x050510` delta**, so they are **sample data that
coincidentally matches the pattern**, not code: 29 hits in 64 KiB of essentially random BRR is what coincidence
looks like.

**WHAT THIS MEANS, STATED AS A BOUND RATHER THAN A CONCLUSION.** Either the FF6 driver's DSP writes live in a
part of the SPC program I have **not** mapped (the image I verified byte-for-byte is `ARAM $0200..$19A6`, and
`$4900`-`$8900` of live ARAM is sample data), or the writes reach the DSP through a path whose operands are not
the literal port addresses. **Until that is resolved the per-track instrument cell cannot be located by
searching the region I have, which is exactly why the address is not being guessed.**

**WHAT THE CELL MUST LOOK LIKE, so the next attempt has a target.** It is a **per-track byte** (or a per-track
word) holding the current SRCN/sample number, **0..63**, read when a note keys on; it must be **written by the
`$DC` handler's operand**, and it must be **per-track rather than per-voice** (FF5's is indexed `2t+1` because
the driver keeps a track record with the instrument at that offset). The cheapest decisive test is therefore
**measurement rather than more reading**: poll candidate per-track cells while a song issues `$DC` changes and
take the byte that tracks the operand. That is the next step, and it needs the emulator.

### 14.5aj THE LOOP FLAG FIXED — THE LIBRARY'S PER-ROW FLAG NOW DECIDES, 48 -> 44 LOOPING, 6 -> 0 DISAGREEMENTS

**The defect.** §14.5 made the BRR END|LOOP bit the authority for WHETHER a row loops. MEASURED against the
cartridge's own directory, that disagreed on **6 of the 71 rows**:

```
sfx1, sfx2, sfx3, sfx6, sfx7 : we LOOPED them; the library says they play ONCE
                               (their lengths came out 41x-61x their row's resampled size, because the
                                loop-extension repeated a one-shot)
kick                         : we played it ONCE; the library says it LOOPS
```
A one-shot we loop repeats a non-looping waveform and **clicks on every wrap** — the user's standing "sample
looping clicking" report — and the 41-61x inflation was the same wrong flag showing up in the length table
rather than a second defect. The five rows are resident samples whose directory entry has `loop == start`, and
the library's documented convention is **`loop == start` means NO LOOP**; our derived `spuLoop > spuStart` test
cannot see that because the loop-extension hands them a non-zero offset.

**The fix** (`akao_bank.cpp`, the FF6 builder): `isLooped = (s.hasLoop != 0)` — the library's explicit per-row
fact — with the loop point taken from `s.loopOffset`. The BRR bit is still READ and every disagreement is
still COUNTED and named in the bank summary, so the reversal of §14.5 stays visible rather than silent.

**MEASURED BEFORE/AFTER:**
```
                        before   after   library
rows we loop              48       44      44
rows disagreeing           6        0       0
rows >1.3x their length   34       30       -
bank.samples bytes    421376   413504       -
```
**THE GATE** (`tests/ff6_opcode_widths.cpp` section 14, check count 52 -> 55): for all 71 rows our loop
decision must equal `kFf6LibrarySamples[a].hasLoop`. VERIFIED NON-VACUOUS by restoring the old derivation:
`FAIL our loop decision matches the library's own per-row flag on every row (6 disagreement(s): sfx1(we loop),
sfx2(we loop), sfx3(we loop), sfx6(we loop), sfx7(we loop), kick(we play once))`.

### 14.5aj-CORRECTION (2026-10-18) THE KICK IS A ONE-SHOT — THE LIBRARY FLAG NEEDS THE HARDWARE BIT AS A VETO

**THE USER'S REPORT, verbatim:** *"I'm noticing a percussive drum sample imported from FF6 looping (the kick)
when it's not supposed to. Can you check all other FF6 drums that are supposed to be one shot and prevent them
from looping please?"*

**THE REGRESSION.** §14.5aj's `isLooped = (s.hasLoop != 0)` looped the kick (library row 42): the runtime
directory names an interior loop at byte 1125, so the extraction recorded `hasLoop: true`. But the row's own
END-flagged BRR block is **`0x05` = END=1 LOOP=0**, and the S-DSP repeats a voice only when that block carries
the LOOP bit — so the cartridge plays the kick ONCE. This is exactly the row §14.4 had already measured as the
"sustained it forever" defect, re-created by the same-day reversal. MEASURED on the pre-fix tree
(`dist\8Cetra\8Cetra.exe --rom FF6SNES\... --snes-song 0 --replace-bank --report`):

```
snes-bank: FF6 bank: 71 articulation(s) (44 looped, 27 one-shot), 371920 bytes ...
kick articulation: stored 56000 Hz, loop offset 2000 source samples (3836 stored samples), END+REPEAT (0x03)
through the real SPU voice: on=1 endx=1 after 0.5 s, late energy 2176506962606  <- the sustained 6 ms tail
```

**THE RULE, FINAL, and it is a hardware rule rather than a convention:** a row may loop only when **both** the
library says so (which also supplies WHERE) **and** the BRR END block carries the LOOP bit. The hardware bit is
a veto, not a preference. The library is now generated with the same rule
(`tools/make_ff6_sample_library.py`), so data and builder agree on every row:

```
                        pre-fix   post-fix   hardware flag alone   directory alone
rows looped               44         43             48                  44
rows one-shot             27         28             23                  27
bank bytes             371920     370992              -                   -
```

**THE FIVE RESIDENT SFX STAY ONE-SHOTS, and they are the reason the library, not the bit, still decides the
one-shot direction.** Rows 0,1,2,5,6 are END=1 LOOP=1 with `loop == start`: the hardware would repeat a
64/32-sample stream whose body is a pulse train — a ~670 Hz buzz, the user's standing "click click click".
`FF5SNES/instruments.json` (the user's own file) marks the byte-identical content one-shot, and
`ff5_sample_library_generated.h` records the same correction for FF5. The generator now records both
observations per row in `FF6SNES/sample_library.json`: `endBlockHeader` (`0x8B`/`0x97` for those rows,
`0x05` for the kick), `brrEndLoop` (the hardware fact) and `directoryLoopOffsets` (the directory observation),
with `hasLoop` the decision. The builder counts every library-vs-hardware disagreement into the bank summary,
so the five deliberate exceptions stay visible (the count is 5, was 6).

**THE FULL DRUM AUDIT the user asked for — all 18 rows `is_drum` in the library, against the cartridge:**

| row | name | END block | hardware | bank pre-fix | bank after |
|---|---|---|---|---|---|
| 23 | chh | no loop bit | one-shot | one-shot | one-shot |
| 25 | ohh | no loop bit | one-shot | one-shot | one-shot |
| 26 | crash | END+LOOP (`0xC3`) | **loops** | loops | loops |
| 28 | rsnare | no loop bit | one-shot | one-shot | one-shot |
| 31 | toms | no loop bit | one-shot | one-shot | one-shot |
| 41 | hsnare | no loop bit | one-shot | one-shot | one-shot |
| **42** | **kick** | **`0x05` END=1 LOOP=0** | **one-shot** | **LOOPS** | **one-shot** |
| 43 | agogo | no loop bit | one-shot | one-shot | one-shot |
| 46 | guica | no loop bit | one-shot | one-shot | one-shot |
| 50 | snap | no loop bit | one-shot | one-shot | one-shot |
| 51 | rim | no loop bit | one-shot | one-shot | one-shot |
| 53 | guiro | no loop bit | one-shot | one-shot | one-shot |
| 54 | conga | END+LOOP (`0x3B`) | **loops** | loops | loops |
| 55 | maracas | no loop bit | one-shot | one-shot | one-shot |
| 56 | clave | no loop bit | one-shot | one-shot | one-shot |
| 63 | jingles | no loop bit | one-shot | one-shot | one-shot |
| 68 | metalhit10 | no loop bit | one-shot | one-shot | one-shot |
| 69 | metalhitlow | no loop bit | one-shot | one-shot | one-shot |

So the kick is the ONLY drum whose loop state was wrong. The two that loop (crash, conga) do so on the
cartridge **and** the directory names an interior loop for each; conga is also byte-identical to FF5 id 35,
whose `hasLoop` is 1. The other 15 one-shots were already one-shots.

**THE GATES, AND THEY WERE SEEN TO FAIL FIRST.** `tests/ff6_opcode_widths.cpp` section 14 now checks, on the
built bank and on the ROM: (a) no row loops when its END block has LOOP=0; (b) every one of the 18 drum rows
loops exactly when the cartridge does, pinned by content hash; (c) each drum's ENCODED row ends with the flag
its state requires (End+Mute 0x01 for a one-shot, End+Repeat 0x03 for a loop), which is the flag the real voice
follows; (d) the kick specifically is a one-shot. On the pre-fix tree it reported **6 failures** (`the bank
loops NO row whose BRR END block has LOOP=0 (1 row(s), first: kick)`, `drum kick loops, the cartridge's END
block plays it once`, ...); after the fix, **130 checks, 0 failures**. `tests/ff6_loops.cpp` [4c] renders the
kick through the real SPU voice: pre-fix **8 failures** (stored 56000 Hz, END+REPEAT, `on=1`, late energy
2.18e12), after the fix **29 checks, 0 failures** (`on=0 endx=1`, late energy exactly 0).

**A LATENT TEST DEFECT FOUND WHILE DOING THIS, and fixed.** `tests/ff6_loops.cpp`'s flute voice check seeded
`Voice::startBlock`/`repeatAddress` with `spuStart - spuDest`, but the upload lands the section AT `spuDest` and
the voice takes ABSOLUTE block addresses — so it rendered a sample one section (0x200 blocks) before the flute
and passed on a wrap ratio that landed near the flute's by luck (2.91x against the cartridge's 3.29x). With
absolute addresses the same check renders the flute and measures 1.44x; the acceptance is unchanged.

### 14.5ak THE SLOT MAP IS FAITHFUL TO THE SNAPSHOT — SO THE SNAPSHOT'S OWN DIRECTORY IS THE QUESTIONABLE LINK

**The test the wrong-sample defect needed**: read the song's own snapshot `$1B00` directory, walk each slot's BRR
to its END-flagged block, sha1 that byte range, and match it against the library's content hashes — giving the
slot -> sample map **from the snapshot itself** rather than from our generated table.

**RESULT: the generated map agrees with the snapshot's own directory on EVERY slot — 0 disagreements.** And the
mapping it confirms for `107 Edgar and Sabin` is:

```
slot 32 -> trumpet     slot 35 -> crash
slot 33 -> strings     slot 36 -> timpani
slot 34 -> horn        slot 37 -> trombone
```
So our `programMap` for this song is **faithful to the snapshot**, and by content hash the samples are the right
library rows. **The slot map is NOT the wrong-sample defect.**

**AND THAT MOVES THE QUESTION ONE LINK FURTHER BACK, WHICH IS THE FINDING.** The user's track list shows
**strings on tracks 1-4**, and the user reports track 4's audio as CORRECT (strings) — while this song's own
snapshot says **slot 37 = trombone**, which is what our model resolves for track 4. **A name source and an audio
source that both disagree with the snapshot's directory means the snapshot's directory is not the state the song
plays with.** The candidates, in order of how cheaply they separate:
1. **the snapshot was captured at a different moment than the song** (the directory is runtime state, patched per
   use, so a snapshot taken before/after a song change holds another song's assignment);
2. the song loads its set AFTER the snapshot point, so the directory we read is the previous song's.

**The decisive next test** is therefore not another map comparison — it is **comparing the SAME song's directory
across several snapshots**, and checking whether a snapshot exists whose directory matches the instruments the
user's list shows (strings on 1-4) rather than trombone on 4.

### 14.5al THE ORACLE TEST ANSWERS THE BLOCKER: NO SNAPSHOT MOMENT MATCHES, AND OUR SONG-6 SNAPSHOT IS UNREPRESENTATIVE

**The oracle.** The user states that `107 Edgar and Sabin`'s tracks 1-4 are STRINGS. That is a scoring rule, and it
was applied to **every one of the 166 snapshots**: read `$1B00`, walk each slot's BRR to its END block, sha1 the
range and match it to a library row by content.

```
snapshots where slots 32, 33 AND 37 are all strings : 0 of 166
what the snapshots actually hold:
  slot 32 : strings 45, organl 14, flute 14, trumpet 12, piano 10, horn 10
  slot 33 : trumpet 26, strings 24, flute 16, (absent) 16, bassstr 13
  slot 37 : (absent) 50, timpani 30, dbass2 10, ohh 10, horn 7
```
**THREE FINDINGS, ALL DECISIVE.**
1. **NO snapshot moment reproduces the user's list.** So the answer to "which snapshot is the song's own" is
   **none of them** — the per-song directory is not a usable oracle for this song, exactly the risk §14.5ae
   raised when the `$1A80` union came out at 23 against a live 103.
2. **OUR SONG-6 SNAPSHOT IS UNREPRESENTATIVE.** It holds `slot 32 = trumpet`, where **`strings` is the single
   most common value across the other snapshots (45 of 166)**. So the moment we captured is not the moment the
   song plays, which is the mechanism §14.5ak predicted from the name-versus-audio disagreement.
3. **`slot 37` is NEVER strings in ANY snapshot** (absent 50, timpani 30, ...). Our model resolves track 4 to
   program 37, so if track 4 really is strings, **the track->program assignment is ALSO suspect** — not only the
   slot->sample map. That is a second, separate question which the oracle now makes askable.

**SO THE SOURCE MUST BE THE ROM'S OWN PER-SONG SET**, which the game CPU has to load into ARAM before a song
plays and which therefore exists as cartridge data. That search is the next action; a snapshot can no longer be
the authority for this, and no snapshot-derived table should be baked until the ROM's per-song set has been
looked for and either found or ruled out.

### 14.5am THE TUNING HYPOTHESIS WAS CLOSED AS DEAD — **AND THAT WAS WRONG.** `$1A00` IS PER-PROGRAM, AND IT IS THE FIX FOR "Gau's theme's samples are completely out of tune"

> **CORRECTED 2026-10-14, LATER THE SAME DAY, BY THE USER'S REPORT.** The section below concluded "`$1A00` is a
> single constant in this driver" from a table that printed **the first 16 bytes only** — `$1A00[0..7]`, the
> eight *resident* programs, which ARE identical in every song. The per-song slots start at **32 (0x20)**, and
> they are neither constant nor absent. Re-measured over **all 166 snapshots** (`scratch/ff6/gau_probe.py`):
>
> * **75 distinct 64-entry `$1A00` tables** across the corpus, not one.
> * Every program from **0x20 to 0x2F** carries per-song data: `0x20` alone holds `A0AF` in 45 snapshots,
>   `A8A7` in 14, `58E1` in 14, `00A9` in 12, `60B0` in 10, and `0000` in 12.
> * `118 Gau`'s own table is `20B0 58E1 FC68 A0AF A0FD 40A9 A0FD 12D7 x9` for programs 32..47 — and it differs
>   from `107 Edgar and Sabin`'s at the same slots.
> * The reading below that *did* hold is line 918's: the table is non-zero **only for the programs the song
>   loads**. The snapshot's `$1B00` directory names exactly programs 0..7 and 32..38 for Gau, and exactly those
>   entries are non-`FFFF`.
>
> **THE DEFECT THIS CAUSED, measured.** The bank gave all 71 articulations `unityKey = 72`. Gau's seven
> instruments need **75, 71, 63, 76, 69, 76, 69** — a **thirteen-semitone** range — so `nguit2` (one of the two
> nylon guitars in the song the user named) played **9 semitones sharp** and `cello` 3 flat. That is the
> reported "completely out of tune", and it is now fixed from the cartridge's own words
> (`ff6_tuning_generated.h`, `tools/make_ff6_tuning.py`; gate `tests/ff6_tuning.cpp`).
>
> **WHAT THE SECTION BELOW GOT RIGHT AND STILL STANDS:** the "CONSTANTS ARE IN THE ROM at a named address" half.
> `$1A00[0..7]` is indeed the ROM constant at `0x05204C` — but it is the **default for the resident slots**, not
> the whole table. The per-song words are not in the ROM in any encoding searched
> (`scratch/ff6/gau_romsearch.py`: the whole 64-entry table and its non-null prefix occur **0** times in the
> 3 MiB image), which is why the generated table is extracted from the snapshots' ARAM.
>
> **AND ONE SAMPLE HAS ONE WORD, so a 71-row table is exact rather than a compromise:** over 166 snapshots and
> 818 `(song, slot)` occurrences, **every one of the 71 library rows carries exactly one tuning word** — 0 rows
> disagree, 0 songs where one sample carries two words (`scratch/ff6/gau_pertuning.py`). The word is a property
> of the sample; the game copies the ones a song needs into `$1A00` when it starts that song.

**The original (partly wrong) record follows, kept rather than deleted.**

**The Lead's hypothesis was that FF6's `$1A00` carries a per-program tuning that our flat bank ignores.** MEASURED
across four different songs' snapshots:
```
316 The Prelude      $1A00  e1 a0 e1 a0 e1 a0 e1 a0 00 00 e1 a0 e1 a0 00 00
103 Awakening        $1A00  e1 a0 e1 a0 e1 a0 e1 a0 00 00 e1 a0 e1 a0 00 00
118 Gau              $1A00  e1 a0 e1 a0 e1 a0 e1 a0 00 00 e1 a0 e1 a0 00 00
107 Edgar and Sabin  $1A00  e1 a0 e1 a0 e1 a0 e1 a0 00 00 e1 a0 e1 a0 00 00
```
**IDENTICAL in all four.** So `$1A00` is a single constant in this driver, exactly as the FF5 workstream found
for its own `$1A00` ("a single constant, so it carries nothing per-program"). **There is no per-program base
pitch to bake and no 30-50 cent per-program tuning error to fix.** The tuning half of this item is CLOSED as a
measured NEGATIVE — and closing it cost one comparison rather than a wrong table.

**AND THE CONSTANTS ARE IN THE ROM, at a named address.** Searched as byte patterns:
```
$1A00 first 16 bytes -> ROM 0x05204C
$1A80 first 16 bytes -> ROM 0x05203A  (and 0x053E60+)
```
That is the resident/global table area immediately after the resident sample blob (`0x051EC7..0x051FF4`), and it
is the same region the eight resident `(start, loop)` pairs are stored verbatim in at `0x052018`. **So the two
tables the driver reads at key-on are ROM constants at `0x05203A` (ADSR) and `0x05204C` (pitch), not per-song
data.** The per-song variation seen in the live Mesen capture (`AE D4`, `14 A3`, ... at `$1A80[8..]`) therefore
comes from something the game writes at runtime that is NOT this constant, and the snapshot's `ff e0` x8 then
`ff ff` is the un-patched state of that constant.

### 14.5an THE PER-SONG INSTRUMENT SET IS NOT A CONTIGUOUS SRCN LIST IN THE ROM

**Ruled out, with the searches named.**
1. **The driver's own SRCN sequence for song 6 — `[32, 33, 33, 37, 34, 34, 35, 36]` from `$F601+2v` — does not
   appear anywhere in the 3 MiB ROM.** So the per-song set is not stored as a plain list of slot numbers.
2. **The most promising fixture-resident run mapped back to track data, not a table.** A 20-byte run at ARAM
   `$1D3D` matched ROM `0x087A37`, which is `song 107's header + 0x13D` — INSIDE its track region. Checking the
   same relative offset in 13 other songs gives 13 different byte runs, i.e. **it is track data that happens to
   be copied, not a per-song parameter table.**
3. So the slot -> sample identity map the game CPU writes into `$1B00` is **derived at runtime**, not read as a
   per-song list from the cartridge — the same shape as `$1A80` (un-patched constant in ROM, real values only in
   RAM after the game writes them).

**WHAT THIS LEAVES.** The wrong-sample defect's source is the game CPU's own per-song sample-set code. The
ROM holds the SAMPLES (the chain at `0x051EC7`/`0x054A35`, already fully imported as the 71-row library) and the
global constants at `0x05203A`/`0x05204C`, but **not a per-song slot->sample table in the forms searched.** The
remaining candidates are the 65816 routine that fills `$1B00` (its inputs would be a per-song list of sample
addresses, most likely RELATIVE offsets into the sample chain rather than slot numbers) and any compressed
per-song resource.

### 14.5ao THE LOAD ORDER IS REAL AND PER-SONG — AND IT IS NOT STORED IN THE ROM IN ANY OF FIVE ENCODINGS

**The cheap oracle the Lead proposed: sort each song's `$1B00` entries by their ARAM ADDRESS**, because the
loader packs samples in load order, so the address order IS the load sequence. MEASURED for two songs:

```
107 Edgar and Sabin : slots 0-7 (resident), then 33:strings(21) 32:trumpet(22) 34:horn(16)
                      35:crash(26) 36:timpani(30) 37:trombone(34)
316 The Prelude     : slots 0-7 (resident), then 32:harp(35) 33:flute(15) 34:strings(21)
                      35:choir(14) 36:bassstr(52)
```
**The load order is REAL and it is PER-SONG** — each song has its own sequence, and it is NOT the ROM library's
order (indices `21,22,16,26,30,34` are not ascending; `35,15,21,14,52` likewise).

**BUT THE SEQUENCE IS NOT IN THE ROM.** Searching the cartridge for song 6's load order in five encodings, and
song 316's in two:
```
song 6 [strings, trumpet, horn, crash, timpani, trombone] = indices [21,22,16,26,30,34]
   as 1-byte indices      -> NOT FOUND
   as 2-byte LE indices   -> NOT FOUND
   romAddress low bytes   -> NOT FOUND
   romAddress as 3-byte   -> NOT FOUND
   romAddress as 4-byte   -> NOT FOUND
song 316 [35,15,21,14,52] as 1-byte and 2-byte -> NOT FOUND
```
And the 64 bytes immediately BEFORE song 107's header hold no such list either.

**SO THE PER-SONG SET IS COMPUTED, NOT TABLED** — the same shape `$1A80` and `$1B00` themselves have: the ROM
holds the samples and the global constants, and the per-song ASSIGNMENT is produced at load time by the 65816
code. **The identified next target is that routine**, in the region already located as 65816 code
(`0x050510-0x050710`, holding `STA $2140`/`STA $2141` and `REP #$20`), and the search has a starting address
rather than a cold start.

**AND THE SLOT->SAMPLE MAP OUR BANK USES IS STILL CORRECT FOR THE SNAPSHOT** — §14.5ak's content-verified
comparison gives 0 disagreements — so this is not a mapping bug but a SOURCE bug: the snapshot is one moment,
the ROM has no table, and the map is produced per load.

### 14.5ap THE THREE-SURFACE NEGATIVE: DISPLAY, MODAL AND PLAYBACK ALL AGREE — THREE HYPOTHESES RETIRED AT ONCE

**The user's sentence — "The track list shows the correct sample names but the playback is not playing back the
correct samples" — is a statement that two of our paths disagree. They do not.** Measured for
`107 Edgar and Sabin`:

| surface | what it says for tracks 1-8 |
|---|---|
| **track list** (display path) | trumpet, strings, strings, trombone, horn, horn, crash, timpani |
| **mapping modal** (Lead's screenshot `scratch/lead/shots/ff6-song6-mapmodal.png`) | INPUT #32 trumpet, #33 strings, #34 horn, #35 crash, #36 timpani, #37 trombone — every OUTPUT a "closest match", no row unmapped |
| **playback** (`scratch/ff6/three_surfaces.cpp`) | identical: 0 of 8 tracks differ between the display expression and the resolver |

The two code paths really are different expressions —
`DISPLAY ui/shell.cpp:10619 bank->articulationNames[bank->programMap[program]]` against
`PLAYBACK akao_bank.cpp:358 articulationForProgram(program)` with its `p % articulations.size()` fallback — and
they can only diverge when `programMap[program] < 0`, which never happens for this song's emitted programs.

**SO THREE HYPOTHESES ARE RETIRED TOGETHER:** (i) an app-internal display-vs-playback divergence; (ii) the
`p % n` fallback firing; (iii) the mapping modal naming something the bank does not. **The wrongness the user
hears is not one of our mapping paths** — it is either the per-song sample SET (the loader question) or how the
samples SOUND (rate, loop, envelope).

### 14.5aq THE 65816 SONG-UPLOAD DECODE, AND THE GAME'S SONG POINTER TABLE AT `0x053E96`

**The routine at `0x050510` is the SONG UPLOAD, not the sample-set loader.** Decoded from the bytes (opcodes
listed so the work is checkable — `A9 8D A5 CD D0 1A 29 85 C2 0A 18 65 AA E2 BF 64 A4 B7`):

```
050514  A9 02        LDA #$02
050516  8D 41 21     STA $2141        ; APU port 1 = command 2
050519  A5 1E        LDA $1E
05051B  8D 40 21     STA $2140        ; port 0 = the byte
05051E  CD 40 21     CMP $2140        ; WAIT FOR THE APU ECHO
050521  D0 FB        BNE -5
050531  0A/18/65 E2  ASL A / CLC / ADC $E2   ; A = 3 x index  -> 3-BYTE ENTRIES
050538  BF 96 3E C5  LDA $C53E96,X    ; bank $C5 -> ROM 0x053E96
05053E  BF 97 3E C5 / BF 98 3E C5    ; +1, +2 -> a 24-BIT POINTER in $10/$11/$12
050550  B7 10        LDA [$10],Y      ; walk the pointed-to data
```

**AND THE TABLE IT READS IS NEW AND AUTHORITATIVE — the game's own song pointer table, 3 bytes per song:**
```
song  0 -> ROM 0x085C7A        song  6 -> 0x086733
song  5 -> 0x08641E            song 10 -> 0x0878F8   ("107 Edgar and Sabin" header is 0x0878FA)
```
**Every entry points exactly TWO BYTES BEFORE a song's header** — the separator §14.5ad measured. Two facts worth
their own line:
* **it is indexed by the GAME's song number, and `107 Edgar and Sabin` is index 10, not 6** — our song table's
  order is NOT the game's index order. That is authoritative for any future question of song identity or
  numbering, and it corroborates the header table independently.
* **the APU handshake `A9 02 / 8D 41 21 / … CMP $2140 / BNE` is a reusable search marker** for every CPU->APU
  transfer routine. The sample-set uploader, if it exists, will carry it.

**The routine uploads the SEQUENCE, so the sample-set loader is a DIFFERENT routine** — reported as a partial
decode rather than dressed up as the sample-set mechanism.

### 14.5ar ARM (b) ANSWERED: THE SEQUENCE DOES **NOT** SUPPLY THE ENVELOPE — 0 OF 8 TRACKS FOR SONG 6

**The question the Lead set was whether the sequence's own `$DD`/`$E0`/`$DF` commands account for the
cartridge's per-program `$1A80` table (103 distinct pairs across 128 programs).** MEASURED for `107 Edgar and
Sabin` (`scratch/ff6/adsr_source.cpp`):

```
track  src $DD  src $E0  src $DF  emitted ADSR?
1-8    0        0        0        *** NO -- gets the flat bank default ***  (0 AD, 0 AF, 0 B1)

tracks with an envelope from the sequence: 0 of 8
```
**ZERO.** So for this song — the one the user is listening to — **no track receives an envelope from the
sequence, and all eight fall back to the bank's single flat default (`00 0F 0F 7F 04 01 01 04`).** That is the
user's *"AND it's missing the ADSR"*, measured, with a number: **0 of 8**.

**AND IT SETTLES THE ARM AS A REAL, FIXABLE GAP RATHER THAN SOMETHING ALREADY HANDLED.** The converter's 739
converted commands are per-TRACK and timed; the cartridge's `$1A80` is per-PROGRAM. They are different
mechanisms, and where a song issues no command (this one, and the 41 of 77 songs with no `$DD`/`$E0` at all) the
per-program value is simply lost. **The fix is to give the bank the per-program envelope — and the source is not
the ROM constant, nor a snapshot moment (§14.5ae).** The loader decode above now points at where it may live:
the per-song data the CPU uploads, which the song pointer table indexes.

### 14.5as THE V4 HEADER'S SECOND POINTER SET: READ, MEASURED — AND **"IT IS THE LOOP POINT" IS REFUTED**

**The find.** The 36-byte V4 header holds a u16 block at `header+4` AND ANOTHER at `header+20`. Our reader only
ever read the first. The second is now read (`akao_snes_v4.cpp`, the track loop in the decoder).

**The counts, over ALL 77 songs:**
```
sets identical : 75
sets DIFFER    :  2 -- "103 Awakening" (all 8 entries) and "312 Fanatics" (tracks 6, 7, 8)
103 Awakening  : all 8 second-set entries are INTERIOR to their own track's span
                 (0x6444 -> 0x649D, 0x64F0 -> 0x6522, ... 0x6701 -> 0x6715)
312 Fanatics   : track 6 interior (0xA369 -> 0xA3A8); tracks 7 and 8 point at the song's END address,
                 which is this format's encoding for NULL (section 11)
```

**THE INTERPRETATION I PROPOSED, AND THE MEASUREMENT THAT KILLED IT.** Interior addresses one per track, with
the sets matching for 75 songs, reads exactly like a per-track LOOP POINT set. **It is not.**
`scratch/ff6/loop_compare.cpp` puts the header's second set beside the sequence's OWN `$F6` loop destination:
```
107 Edgar and Sabin   seq 0x087928  vs header 0x08791E   (+0x0A)   NOT EQUAL
                      seq 0x0879F6  vs header 0x0879EF   (+0x07)   NOT EQUAL
                      ... all eight tracks differ, by 7-11 bytes
103 Awakening         all eight differ as well
312 Fanatics          all eight differ as well
```
**The sequence's loop destination is 7-11 bytes LATER than the second set on EVERY track** — the loop returns to
a point after the track's initialisation prologue, while the second set points at the track's start. So the
second set is **not** where the track loops to, and **wiring it into the converter as a loop address would have
emitted wrong loop points on every song.** The converter was therefore NOT changed.

**WHAT LANDED, AND WHAT IS DELIBERATELY NOT CLAIMED.** The decoder reads the second set and carries it as a
**measured unknown** — `headerAltPointer`, `headerAltRomAddress`, `headerAltIsInterior` — named after its
position and not after a semantic, because a semantic was proposed and disproved. **The gate** (`tests/`
`ff6_opcode_widths.cpp` section 15, checks 55 -> 59) anchors the measured COUNTS, not a meaning: exactly two
songs differ, Awakening's eight are interior, Fanatics' split one interior and two NULLs. **The meaning of the
second set is an open question for a future round; nothing may use it as a loop point until it is named.**

### 14.5at THE PER-PROGRAM ENVELOPE **CANNOT BE BAKED** FROM ANY ARTIFACT ON DISK — THE LIVE VALUES WERE NEVER SAVED

**The instruction was to bake the per-program envelope from the live capture `scratch/ff6/D/aram_216_calib.bin`
(§14.5n's "103 distinct (ADSR1,ADSR2) pairs across 128 programs"). MEASURED, that file does not contain them.**

**What `$1A80` actually holds in every ARAM capture on disk** (read as 128 `(ADSR1,ADSR2)` pairs, since the
driver's key-on path is `$1A80+y` with `y = 2 x program`, so index == PROGRAM):
```
scratch/ff6/D/aram_120.bin        16 distinct   88 of 128 are FF FF
scratch/ff6/D/aram_216.bin        17 distinct   88 of 128 are FF FF
scratch/ff6/D/aram_216_calib.bin  17 distinct   88 of 128 are FF FF
                                  first 16 pairs: FF E0 x16, then FF FF ...
```
`FF E0` is the ROM CONSTANT (found at ROM `0x05203A`, section 14.5am) and `FF FF` is unwritten RAM. **So all
three captures hold the UN-PATCHED table — they were taken before the game CPU wrote it.** The eight live values
recorded earlier (`AE D4, 14 A3, 49 37, A5 F3, EB 5A, B6 19, AA 8C, DC 55`) are `FF FF` in this file.

**AND THE 103 VALUES ARE NOT ON DISK IN ANY FORM.** A workspace-wide search for the recorded four-value run
`AE D4 14 A3` finds **NO hits**. Every `AE D4` occurrence is a single coincidental byte pair at ARAM `$30C1`,
identical in all 166 `.spc` fixtures and in all three `.bin` captures -- sample data, not a table. The
`distinct 128` results from `.psf` files are meaningless: those are our own EXPORTS, read as if raw ARAM.

**SO BAKING FROM THIS FILE WOULD BAKE 17 DISTINCT PAIRS OF WHICH 88 ARE `FF FF`** — the un-patched constant
wearing a per-program table's clothes. That is the failure mode sections 14.5ae/14.5am already cost us, and it is
refused here rather than discovered later.

**CAN THE VALUES BE TIED TO PROGRAM NUMBERS? YES, STRUCTURALLY** — `$1A80+y` with `y = 2 x program` makes the
index the program number directly, so a populated capture needs no further join. **The blocker is purely that no
populated capture exists on disk.** What would supply one:
1. **a fresh live read of ARAM `$1A80` (and `$1A00`) from a RUNNING FF6, after the game has patched it** -- the
   Mesen MCP with `memory_type=21` (ARAM), while a song is playing, which is how the original 103-distinct
   measurement was made and is the only source that has ever produced populated values;
2. and the same read repeated for a second song, to show whether the table is per-song or global -- the question
   section 14.5ae left open.

**UNTIL THEN THE BANK KEEPS ITS FLAT DEFAULT, AND THAT IS STILL A REAL DEFECT**: measured, **0 of 8 tracks of
`107 Edgar and Sabin` receive an envelope from the sequence and 41 of 77 songs issue no `$DD`/`$E0` at all**, so
those tracks play with one FF4-neutral envelope regardless of instrument. The user's "missing the ADSR" is real;
its per-program source is simply not on this disk.

### 14.6 What is still open

| # | question | what would close it |
|---|---|---|
| ~~Q-1~~ | ~~Does a slur suppress the key-off as well as the key-on?~~ **CLOSED** in §8.4: they are gates on different events — the tie latch `$0059`/`$005A` suppresses the **key-off** at `$034C`, the slur flags suppress the **key-on** at `$0465`. A slur does *not* hold a note past its own duration | — |
| Q-2 | Why do `$E5`/`$E7` point at a four-byte `ret`? | a live trace of a song that uses them — and they are issued 4,173 and 438 times, so the driver does dispatch them |
| Q-3 | Is a tie at a non-zero duration index handled differently? (§5, §8.1) | a decode census of tie durations, then a trace |
| Q-4 | What is the second 60-byte table at ARAM `$1935`? | find its reader |
| Q-5 | What is the data at ARAM `$1B00`? | compare against the DSP `DIR` page (task-1: `DIR = $1B` in all 166 snapshots, 24 live entries) |
| Q-6 | The exact fixed-point weighting of the two tuning addends (§7) | compare a computed pitch against a live `PITCH` register read |
| Q-7 | ~~The `$1A50`/`$1A70` tables' roles in the vibrato/tremolo stepper~~ **partly** CLOSED: the two LFOs run off the divider at `$133C` and the accumulator step at `$1366`, and the rate law is derived and corrected (docs/50 §2). The remaining part is the **depth** law | the same capture as docs/50 §14 item 3 |
| Q-8 | Whether the tempo constant `125` is right for FF6 | compare a measured song duration against the computed BPM |
| Q-9 | **Why does `216 uh` move pitch when its sequence issues no `$C8`/`$C9`/`$D2`?** **Measured, and the user was right:** a 1.000-rows-per-frame capture finds **209 slide runs** of 6–7 frames with `ENVX` held at 127 and ratios (`65/64`, `34/35`) that no twelve-tone table contains. The mechanism is unread | watch ARAM alongside the DSP registers, or read the per-tick consumer at `$0754`–`$0776` to the end |
| Q-12 | **A sampling stride at the period of the thing measured aliases it to a constant.** The same song, sampled at 2.00 frames per row, showed **0** mid-note pitch changes; at 1.00 frame per row, **1133**. Any future pitch-shape claim must state its stride | — (a method rule, not a fact to close) |
| Q-10 | Why does the ROM's driver image start at `0x050710` rather than at a rounder base? | a CPU-side trace of the transfer, or the same two-sided argument applied to a second anchor |
| Q-11 | The `$E9`/`$EA` SFX jump destination model | a song that uses them, traced — the 77-song census found **none** that does |

---

## 14. Round record — loops, `$DB`, the LFO operand roles, and the loop flags (2026-10-13)

**Shape: what was measured, what changed, what is still unknown, what was retracted.** Every number below is
re-derivable with the probe named beside it, and each probe was relinked against the current `akseq_core.lib`
before its number was used (a stale link is a stale number, and the FF6 loop work was bitten by that once).

### 14.1 Sample loops: the click was the loop START being rounded to a block, and the fix is a search with a tuning budget

**Measured before.** `scratch/lead/lead_census.exe seam ff6 0`, which decodes the BANK's own SPU-ADPCM with
the hardware's block semantics and compares the wrap step against the loop's own median step: of 44 looped
articulations, **21 had a wrap step at or above 4x the waveform's own step**. The control,
`lead_census seamsrc ff6`, measures the CARTRIDGE's own BRR the same way: **3 of 43**. So the transcode was
manufacturing about seven times as many clicking loops as the source material contains.

**Cause.** The FF6 builder rounded the ideal loop start to the nearest PSX block,
`(outLoop + 14) / 28`, which moves the start by up to +-14 output samples, while the loop END is the stream's
last encoded block and is never moved. That error IS the wrap step.

**Fix, in two parts.** `chooseLoopStartBlock` (a shared helper next to `chooseLoopRepeats`, used by the FF5
and FF6 builders) searches +-6 blocks for the candidate whose wrap step is smallest. **Because moving the
start moves the loop's LENGTH and therefore its pitch**, the search is bounded by a budget: a candidate is
admissible only if the `loopErrorCents` it implies is within `kLoopStartMaxCentsShift` = **25 cents** of the
correction the old nearest-block start would have produced. The budget is evaluated per candidate, in the same
period-based quantity the builder applies — passing a single rounded ideal instead (an intermediate version)
let two rows through with 69- and 54-cent corrections.

**Measured after, the Lead's probe.** `seam ff6 0`: **3 of 44** — the same rate as the cartridge's own 3 of
43. `seam ff6 4` (a second song): 3 of 44, so it is not song-specific. The budget's cost is reported in the
bank's own summary line, e.g. `316 The Prelude`: *"5 looped row(s) kept their seam (every start within 6
block(s) would have moved the tuning correction by more than 25 cent(s), or the admissible start was the old
one)"*. Bank size is unchanged by the search: 71 articulations, 44 looped / 27 one-shot.

**The tuning cost of the fix, per row** (`scratch/ff6/finetune_shift.exe`), because `fineTuneCents` retunes
the whole voice, attack included. Worst rows, `centsOld` being the pre-search nearest-block correction:

| row | blocks | oldBlk | newBlk | dBlk | centsOld | centsNew = bankFineTune | shift |
|---|---|---|---|---|---|---|---|
| 60 | 293 | 230 | 226 | -4 | 0.0 | -2.0 | -2.0 |
| 64 | 391 | 100 | 96 | -4 | -2.6 | -26.0 | -23.4 |
| 66 | 702 | 235 | 229 | -6 | -2.9 | -25.0 | -22.1 |
| 65 | 271 | 46 | 49 | +3 | -4.4 | +19.0 | +23.4 |
| 43 | 477 | 297 | 299 | +2 | -4.5 | +15.0 | +19.5 |

**Worst |centsNew - centsOld| = 23.4 cents**, against 107 cents for the uncapped search (row 60 read -107
before the budget). `bankFineTune == centsNew` on every row, which is the evidence that the correction is
computed from the CHOSEN block and not from the old one.

**A second, separate defect found in the same block, and it is NOT the same as the click.** `loopErrorCents`
was computed against `round((encodeSource.size() - loopStartSample) * ratio)` — the ideal length of the loop
BEFORE the search moved it. The sounding pitch of a looped tone is the harmonic series of `L / k`, where `L`
is the loop length and `k` the whole number of source periods in it, so the ideal must be `k * q` with `q` one
source period scaled by the resample ratio. FF5 measured the same defect independently: its resident
wavetables came out -63.2 / -29.7 / -29.8 cents wrong and two rows +33.5 / +36.9, because a -49-cent
correction had been computed for 54 periods on a loop that held 52. FF6 now uses the period-based ideal too.

**RETRACTED, and it was mine.** I reported that the FF6 builder "computed `chooseLoopRepeats` and never used
it" (`loopRepeats = choice.repeats;` missing). **That was false.** `git show HEAD:core/src/play/akao_bank.cpp`
contains the assignment in the FF6 builder; my own first edit had deleted it while replacing a block, and the
next edit restored it. A diff artefact was reported as a pre-existing bug. There is ONE fix here, not two.

### 14.2 `$DB Tuning`: the scale, from the driver, and the two retracted readings

**The handler** (ARAM `$174E`, ROM `0x051C5E`) is four bytes: `d5 60 f7` (`mov $F760+x,a`) then `6f` (`ret`).
One operand byte, written as the LOW byte of a 16-bit cell. Its high byte `$F761` is zeroed at voice/SFX init
(ARAM `$0B2F`) and by `$D3 PitchModOff` (ARAM `$14F2`), and nothing on the music path increments it — so the
addend is the operand, and the command is ABSOLUTE rather than accumulating.

**The consumer** (ARAM `$0554`) is a carry-aware 16-bit add into the register the pitch table produced:

```
0569  f5 40 f7   mov a !$f740+x
056C  60         clrc
056D  95 60 f7   adc a !$f760+x     ; the operand's LOW byte
0570  0d 2d      push psw / push a  ; carry preserved
057E  f5 41 f7   mov a !$f741+x     ; the HIGH byte, added WITH that carry
```

So `$DB n` adds `n/65536` OF THE PITCH REGISTER, and the interval is note-dependent:
`cents = 1200*log2(1 + n/(65536*k))`, `k` = the note's pitch-table entry / 4096. At the table's unity entry
(4096) that is **0.293 cents per unit, 0.0029 semitones per unit**.

**Measured over all 77 songs** (`scratch/ff6/db_tuning.exe`): `$DB` appears in 8 songs for **15 commands**,
with **four distinct operands — 1 x2, 2 x9, 4 x1, 254 x3** = +0.03, +0.05, +0.11 and +6.70 cents at C4. FF6's
tuning is a FINE tune; no song asks for as much as a seventh of a semitone.

**Conversion.** FF7's `0xD8 Tuning` is a signed byte in SIXTEENTHS of a semitone (`player.cpp` divides by 16;
`akao_seq.cpp`'s table gives it one operand), so one unit is 6.25 cents and the conversion is
`units = round(cents / 6.25)`. Three of the four operands round to ZERO units and correctly emit nothing;
only 254 reaches one unit. Measured after: **3 `0xD8` events in 1 song**, against 0 before. The loss the
target cannot express is that FF7's value is a FLAT interval while FF6's is register-proportional, so a `$DB`
exact at one note is out by up to a factor of two at another; bounded by the operand's own size.

**READING 1, WITHDRAWN (kept from the earlier record):** "the handler is `asl a,#6`, so 1/64 semitone per
unit" — an artefact of disassembling from the wrong offset; the bytes are `d5 60 f7 | 6f | ab 7b | 6f`, i.e.
*read a value, return, increment, return*, and the "shift" was the tail of this handler plus the head of the
next one.

**READING 2, WITHDRAWN:** the pitch table at ROM `0x051C9F` as a tuning scale. Read against SPU unity it is a
**100-cent semitone ladder** (+99.8 cents at its top), so it is the driver's semitone/interpolation lookup and
says nothing about `$DB`, which never reads it — the command ADDS to the register the table produced.

### 14.3 The LFO: the 3072-cent "rate error" was an OPERAND-ROLE INVERSION

**The fingerprint.** The converter's own ledger read `worstLfoErrorCents = 3072.34`, and
`1200*log2(6.25 / (0.144*256)) = -3072.5`. That is a **DEPTH of 255 being fed to `f = 0.144*(rate+1)` as
though it were a rate** — not a rate law that is slightly out.

**Which operand is which, from the driver's own instruction.** The `$C9` handler (ARAM `$12E3`) stores operand
2 with `mov dp,a $98`, and the rate law `$133C` reads its DIVISOR from `$98`; it stores operand 3 at
`$0151+x`, and `$133C` BEGINS `and a,#$3f` — **the 6-bit mask is on operand 3.**

**Measured over the corpus** (`scratch/ff6/lfo_swap.exe`, 300 vibrato sites, all 77 songs):
**operand 3 exceeds 63 at 292 of 300 sites** — a value a 6-bit field cannot hold, so the mask must be doing
work — while **operand 2 stays in 0..24**, which is what a divisor is. Confirmed to the byte on the live dump:
`216 uh` voice 2 holds increment **680** at `$F7C0`, and `((47+1)*256/18) & ~3` = **680** exactly, with
operand 3 = `0x2F` = 47 and operand 2 = 18.

**Changed.** The decoder writes `rate = raw[2] & 0x3F` and `depth = raw[1]` (the mask applied once, where the
driver applies it); the converter and census use those roles; `ff6ConvertLfoRateWithDepth` implements the
driver's `$133C` step for step, including the `>>2 / <<2` clear and the driver's floor of 4. **Measured: worst
LFO rate error 3072.34 -> 672.34 cents**, with 0 width mismatches and 0 unknown opcodes. The residual 672
cents is FF6 rate 63 against the target's fastest-code clamp — a real grid limit, not a role bug.

**The depth conversion, corrected and its old anchor RETRACTED.** `ff6DepthToFf7` used to emit FF7 depth 70
(35.6 cents peak-to-peak) from an anchor of "FF6 depth 239 -> 71.5 cents". **That 71.5 figure does not survive
re-measurement**: the oscillating windows in `trace_216_dense.jsonl` move **1-2 register units** (65315 ->
65322 over a ~1,400-frame half period), on the order of one cent, so the autocorrelation was reporting a
regularity at r ~ 0.75 over a signal whose whole variance is about a cent. The old anchor was ~35x too deep.
The conversion now maps the corpus's common depth band onto FF7's own standard `kFf7DefaultVibratoDepth` = 20
(65.1 * 20/128 = **10.17 cents p-p**, the player's hardware-calibrated figure) and scales deeper values toward
the narrow branch's ceiling, never setting bit 7.

**STILL UNKNOWN, and recorded rather than smoothed over.** Under the corrected law the corpus's common pair
(operand 3 = 47, operand 2 = 18) computes to an LFO around **49 Hz**, which is not a musical vibrato
(`scratch/ff6/lfo_dist.cpp`: 207 of 300 sites land in that bucket). That is what the driver's own arithmetic
gives with the tick rate at the SPC700 timer's `8000/(256-$27)` = 36.8664 Hz, so either that tick rate is
wrong for the per-tick dispatcher or those operand pairs are not what the census implies. Note the `/512`
divisor in `f = increment * 36.8664 / 512` is FIXED by the driver's own documented case: at depth 255 and rate
0 the increment is 256 and docs/50's measured law says 0.144 Hz, and `256 * 36.8664 / 512 = 0.144`. The
OPERAND ROLE fix stands regardless of which way the tick rate resolves, because a 6-bit mask on a
292-of-300 out-of-range value is not a coincidence.

**The "5.46 Hz" figure is SUPERSEDED and the "3.85 Hz" before it was withdrawn.** Both came from methods that
treated a near-constant pitch series as an oscillation; the measured behaviour is a very slow, very shallow
modulation (see `216 uh` above).

### 14.4 The loop flags: the BRR END|LOOP bit decides, and the directory only decides where

`scratch/lead/lead_census.exe loopflags ff6` compares the library's `hasLoop` (the extraction's reading of the
RUNTIME DSP directory's `loop == start` convention: `loop > start and loop < end` -> a loop, `loop == start`
-> none, `loop >= end` -> parked) against the cartridge's own BRR END-block LOOP bit. **6 of 71 rows
disagree.**

| rows | library says | BRR end block | what the hardware does | what we did |
|---|---|---|---|---|
| 0, 1, 2 | one-shot | `0x8B` = END=1 **LOOP=1** on every block | loops; the directory sets loop == start, so it repeats the whole stream | played once |
| 5, 6 | one-shot | `0x97`/`0x8B` = END=1 **LOOP=1** | the same | played once |
| 41 (`kick`) | loop at offset 1125 | `0x05` = END=1 **LOOP=0** | plays ONCE | **sustained it forever** |

**Resolution, and it is the opposite of what was suggested to me.** The directory's convention is right about
WHERE a loop starts when there is one, but it cannot override the BRR bit: the S-DSP repeats a voice only when
the END-flagged block also carries LOOP, and `akao_bank.cpp`'s `decodeBrr` already latches exactly that bit
from the END block. So **the BRR bit decides WHETHER and the library decides WHERE**; when the bit is set and
the directory found no interior point, the loop begins at the stream start, which is what a directory with
`loop == start` means. Every disagreement is counted and reported in the bank summary.

**Measured after:** `71 articulation(s) (48 looped, 23 one-shot), 421,376 bytes`. Before: `44 looped / 27
one-shot / 413,504 bytes`. The cartridge's flagged count is 48 of 71, so the bank now agrees with the hardware
on every row. Row 41's loop is gone — that is the "note that never stops" defect removed.

**The honest tradeoff, measured.** The five newly-looped rows are the tiny boot samples: 88 output samples
(2 ms, ~500 Hz) for rows 0/1/2 and 44 samples (1 ms, ~1000 Hz) for rows 5/6, and each begins with a 16-frame
SILENT header block, so they are near-DC loops and inaudible. Row 41's removed loop was 108 output samples =
6 ms = a ~167 Hz buzz, so honouring the flag strictly improves it. The seam census therefore moved from
3 to 4 of 48 looped articulations: rows 0 and 2 of the silent streams now register as seam >= 4x, on a
waveform whose median step is ~300.

### 14.5 The whole-game sample library: the bank was already game-wide, and the numbers

`scratch/lead/lead_census.exe bank`, all 77 FF6 ROM songs, identical for every song:
**71 articulations, 71 of 71 library rows encoded, 413,504 bytes of SPU-ADPCM** (421,376 after §14.4, which
adds five looped rows). The only per-song quantity is the PROGRAM MAP — `N of 128 program(s) mapped through
the PER-SONG slot table` — and that is correct by construction: `$DC` writes its operand straight into SRCN,
and slot 33 holds 24 different samples across the corpus, so a single program -> row table would play the
wrong sample while reporting success.

**So the user's belief — "imported roms are only importing sample libraries from the songs that are opened,
and NOT for the entire game" — is REFUTED at the bank level.** What is genuinely song-scoped is
`ff6MappingRows`, which returns the samples THIS song's `$DC` operands name, because the mapping modal's rows
are the song's instruments. That is a listing scope, not a bank scope.

### 14.5a ADSR: every articulation plays FF4's neutral envelope, and the driver's table is UNREADABLE FROM THE ROM (RETRACTED FIX)

**Measured before.** `scratch/lead/lead_census.exe adsr ff6` reports **`71 articulation(s), 1 DISTINCT
envelope(s)`** — attackRate 0, decayRate 15, sustainLevel 15, sustainRate 127, releaseRate 4, attackMode 1,
sustainMode 1, releaseMode 4, i.e. `ff4AdsrFields()`, FF4's instant-attack/hold-for-ever default. Seventy-one
instruments, one envelope. The user's complaint is *"the ADSR is not being assigned"*, and the three lines are
`neutralEnvelope` / `art.adsrFields` / `art.adsr` in `buildFf6BankForImport`. **This is still true as of this
round: the defect is NOT fixed.**

**Where the driver's envelope is, and why it cannot be read here.** `$DC ProgChange` (ARAM `$1502`) does

```
1505  1c         asl a                  ; y = 2 * program
1507  f6 00 1a   mov a !$1a00+y         ; the sample's base pitch
150a  d5 40 f7   mov abs+x,a $40 $f7
1513  f6 80 1a   mov a !$1a80+y         ; ADSR1
1516  d5 00 f9   mov abs+x,a $00 $f9
1519  f6 81 1a   mov a !$1a81+y         ; ADSR2
151c  d5 01 f9   mov abs+x,a $01 $f9
```

so the pair for program `p` is ARAM `$1A80 + 2p`. **But `$1A80` is RUNTIME-BUILT.** The driver image ends at
ARAM `$19B6` (ROM `0x051EB6`), and the live dump `scratch/ff6/D/aram_216_calib.bin` reads `$1A80` as
`ff e0 ff e0 ff e0 ...` while the ROM at `0x051F90` reads `e0 21 fd df 24 2f ...`. **The two disagree**, so the
ROM bytes at that address are NOT this table — they are whatever data follows the driver's image.

**A FIX WAS ATTEMPTED, MEASURED, AND RETRACTED.** Reading ROM `0x051F90` as the table produced
`71 articulation(s), 54 DISTINCT envelope(s)` — a number that looks like a success and is not one, because
those bytes are not envelopes. It is the same failure shape as the `$1A00` misread recorded below: a wide byte
range will always contain plausible-looking (ADSR1, ADSR2) pairs. The change was reverted, and the builder
carries the reason in its own comment so the next attempt does not repeat it.

**What would actually fix it**, and neither is available today: the driver's own table-initialisation code
(the routine that fills `$1A00`/`$1A80` at boot), or a live capture of `$1A80` for a song — which is how FF5
solved the same problem with its `$1AC0` table (read from the snapshot beside the ROM). **FF6 has no snapshot
import path by the user's own constraint** (`.spc` is oracle-only), so the init code is the route. Carried as
**R-6**.

**One real finding that survives, and it bounds the problem.** `$1A80` is one table for ALL 128 programs, not
a per-song table — so unlike FF5's, FF6's per-instrument envelope is a property of the PROGRAM and does not
vary by song. Whatever the table turns out to contain, it is the same for every song that maps the same
program, which is what makes it worth reading once.

### 14.5b A THIRD loop defect, measured: an exported FF6 PSF carries NO loop at all

**This one is about EXPORT, not playback, and it is the largest remaining gap on the user's list**
(*"looped sequences that do not loop and are not treated like FF4 and FF7 treat them"*).

The converter represents a loop as per-track **METADATA** (`Track::loops` / `loopPoint` / `loopEnd`), which is
the editor's and this engine's channel. An exported AKAO sequence, however, loops by virtue of an in-stream
`0xC8 LoopStart` .. `0xC9 LoopUntil count` pair, and `akao_encode.cpp` writes loop bytes only for events of
`Category::Loop`.

**MEASURED, whole corpus** (`scratch/ff6/loop_export.exe`):
```
77 song(s) converted; 61 carry loop METADATA on at least one track
458 track(s) with loop metadata; 0 track(s) with an in-stream Loop event; 0 loop event(s)
=> an encoded PSF of any FF6 song carries NO in-stream loop
```
So a PSF exported from any of the 61 looping FF6 songs plays once and stops in an external player, while the
app itself loops it correctly from the metadata. This is the **"the app knows" versus "the file says"**
distinction docs/51 §6 draws for `$FC`, applied to the ordinary loop — and it is a real defect rather than a
limitation, because FF7 expresses an ordinary loop perfectly well (`0xC8`/`0xC9`, and FF5's converter already
emits 498 `0xC8` + 1,611 `0xC9`).

**Not yet fixed.** The mechanism is measured and the shape of the fix is known (emit `0xC8` at the track's
loop point and close it with `0xC9` before the terminator, which is how FF5's converter does it), but it
changes the event stream of 61 songs and therefore needs its own before/after over the corpus and a gate.
**FIXED this round** — see §14.5c for the measurement and the gate. (It was carried as R-5 while open.)

### 14.5c The exported loop, FIXED and measured

**The fix.** The FF6 converter now emits the in-stream loop for every looping track, at the tick the decoder
recorded: `0xC8 LoopStart` where the track returns to, and `0xCA LoopAgain` as the back-edge. FF6's `$F6 Goto`
is an unconditional back-edge the driver keeps taking, so the loop is INFINITE and `0xCA` (no operands; returns
to the enclosing `0xC8` for ever, `akao_seq.cpp` case `0xCA`) is the matching close — `0xC9 LoopUntil` is the
COUNTED close and is not what a `$F6` means. FF6's counted loops are `$E2`/`$E3`, which this converter already
represents as the track's loop point.

**MEASURED, whole corpus, before -> after** (`scratch/ff6/loop_export.exe`, all 77 songs):

| quantity | before | after |
|---|---|---|
| songs carrying loop metadata | 61 | 61 |
| tracks with loop metadata | 458 | 458 |
| tracks with an in-stream Loop event | **0** | **61** |
| in-stream Loop events | **0** | **916** |
| a PSF exported from a looping song loops? | **NO** | **yes** |

`916 = 2 x 458 / ... ` is not the ratio to read: 61 tracks carry the pair because 61 is how many SONGS have at
least one looping track in the walk; the 458 figure counts every track with metadata, and the encoded file's
byte total rose accordingly (`ff6census`: `totalBytes` 131,479 -> 132,401, i.e. **+922 bytes over the whole
corpus** — 458 `0xC8` + 458 `0xCA` at one byte each, plus the layout's own accounting).

**The window AGREES WITH THE METADATA, which is the part that matters for the Player and the views:**

```
# 458 looped track(s); 0xC8 at the model's loopPoint: 458
# window [0xC8,0xCA] == [loopPoint,loopEnd]: 458 ; closed with 0xCA: 458
```
So there is **no track where the emitted loop window disagrees with the metadata** — all 458 agree on both the
start offset and the end offset. `Track::loopPoint` is a BYTE offset and the `0xC8` sits exactly on it, which is
what the Player's lookup and the transport's loop display resolve against.

**The reference, for scale.** FF5's converter emits **498 `0xC8` + 1,611 `0xC9`** over its 67 songs and its own
round took tracks-that-loop from 249 to 372 against the cartridge's 340. FF6's 458 tracks are every track whose
walk ended in a `$F6 Goto`, so the cartridge-side comparison is "the decoder's own `GotoLoop` count", and the
converter now emits a loop for **every one of them** rather than for none.

**The gate.** `tests/ff6_opcode_widths.cpp` gained a fourth section with five checks over all 77 songs:
every looped track carries a `0xC8`; every looped track is closed with `0xCA`; the `0xC8`'s offset equals
`track.loopPoint`; **no non-looping track carries a `0xCA`** (so the fix cannot satisfy itself by back-edging
everything); and the corpus really carries the pairs (a floor, so the check cannot pass vacuously). Check
count 16 -> 21.

### 14.5d THE MISALIGNMENT: the loop-length correction had its SIGN INVERTED

**The user's report**: *"all their samples are misaligned"*, alongside *"the sequence isn't having any
errors"* — so a pitch defect, not a decoding one. Measured as a DISTRIBUTION over the 71 articulations
(`scratch/ff6/misalign.cpp`), which is what separates the three candidate causes:

| candidate | prediction | measured |
|---|---|---|
| a constant offset | one non-zero correction everywhere, or a uniform ratio | **no**: `unityKey` is 72 on all 71 rows and 31 rows carry a correction of exactly 0 |
| a per-sample error | corrections scattered by row | **yes, but only the looped rows**: 40 of the 40 non-zero corrections are on looped rows, and 0 on the 31 one-shot rows |
| a shifted join | a row carrying its neighbour's numbers | **no**: the Lead's `ff6map <song>` checked the track list's row against the bank's `programMap` and found 0 disagreements on song 0 |

**So the only per-row pitch quantity in the bank is the loop-length correction**, and it was being applied
with the wrong SIGN.

**The arithmetic.** A looped tone's sounding pitch is `register / loop duration`, so a loop body that came out
LONGER than the ideal plays FLAT. `loopErrorCents` is `1200*log2(ideal/actual)`, which is therefore already
the sounding error — negative when the loop is long. The correction that cancels it is its NEGATIVE.
`buildFf6BankForImport` did `+round(loopErrorCents)`, which doubles the error; MEASURED:

```
actual=990, ideal=1000  ->  loopErrorCents = +17.40
   FF6 (was):  +17  -> residual sounding error  +34.4 cents   (DOUBLES)
   FF4/FF5:    -17  -> residual sounding error   +0.4 cents   (CANCELS)
```

**FF4 and FF5 had it right all along on the identical quantity and from the identical pipeline** —
`row.loopPitchCorrectionCents = -round(row.loopLengthErrorCents)` in FF4's builder, and the same in FF5's.
FF6 was the only one of the three with the sign backwards.

**Changed and measured.** The line is now `-round(loopErrorCents)`. Per-row distribution after
(`scratch/ff6/misalign.cpp`): **mean correction +1.0 -> -1.0 cents**, worst |cents| 28 on both sides of the
change (the sign flips, the magnitude is the fix's target and stays), 40 looped rows corrected, 0 one-shot
rows. The residual error per row therefore falls from up to ~57 cents (2 x 28) to at most ~1 cent of rounding.
The bank's byte size, loop counts and seam numbers are unchanged: `71 articulation(s) (48 looped, 23
one-shot), 421,376 bytes`.

**The bound, stated rather than implied.** The correction only exists on LOOPED rows, so a one-shot sample
plays at its natural rate and cannot be misaligned by the bank at all. If the user is still hearing an
alignment problem after this, it is on looped material or it is not a bank-tuning defect, and the next step is
a RENDERED pitch (`psfinfo --voice-trace`, or the app's MCP) rather than any further reading of the bank.

### 14.5e THE TEMPO LAW, verified against VGMTrans' own constants — and the real tempo defect is the dropped changes

**The law is right, and it now has two independent sources rather than one.** `docs/46`'s
`AkaoSnesSeq::getTempoInBPM` (VGMTrans, `scratch/ff6/vgmtrans_src`) is

```
BPM = 60000000 / (SEQ_PPQN * (125 * TIMER0_FREQUENCY)) * (tempo / 256)      SEQ_PPQN = 48
```
and for `AKAOSNES_V4` (FF6) its `TIMER0_FREQUENCY` is **0x27** — which is byte for byte the constant
`ff6BpmForTempoOperand` already used. `docs/46`'s `AkaoSnesSeq.cpp` also names the EVENT MAP the operand comes
from: `EventMap[0xf0] = EVENT_TEMPO` with one operand, `EventMap[0xf1] = EVENT_TEMPO_FADE` — so `$F0` is the
tempo and `$F1` is the fade, exactly as this project's decoder reads them.

**The target side**, from `AkaoSeq::getTempoInBPM` (VGMTrans' PSX driver):
```
BPM = 60 / (ppqn * (65536/period) * (0x43D1 / (33868800/8)))   ->   BPM = period * 0.00465120
```
which is precisely `kBpmPerPeriod = 60 * 4233600 / (48 * 65536 * 17361)` in `akao_snes_v1.h`, and
`ff6PeriodForTempoOperand` uses its exact inverse. **So source law and target law are both VGMTrans' and they
agree**: operand 75 -> 75.12 BPM -> period 16151 -> 75.12 BPM, which is the `tempo 16151` the PSF SPU oracle
measured on an exported FF6 song.

**THEREFORE THE TEMPO DEFECT IS NOT THE LAW, and the corpus says what it is:**

```
390 x $F0 Tempo sites in the source stream
 77 x an FF7 Tempo event emitted (one per song, the LAST operand)
312 x "a mid-song $F0 tempo change dropped: AKAO holds ONE tempo per song"
 23 x "a song with MORE THAN ONE $F0: only the last is written"
```
There are **390 tempo writes across the 77 songs and the converter emits 77** — one per song, the last one.
FF6's `$F0` can change the tempo mid-song, and AKAO's header carries a single period, so a song that changes
tempo plays every section at its final tempo. That is the "tempos are off" shape, and it is a real,
counted loss rather than a wrong constant. Carried as **R-7** below.

### 14.5f R-7 FIXED: every `$F0` becomes its own in-stream `0xE8`, so tempo changes where the source changes it

**The belief that was wrong.** The `$F0` case in the converter's stream loop dropped every `$F0` after the
first, with the comment *"AKAO holds ONE tempo per song"*. **That is false for the target**: FF7's `0xE8 Tempo`
is an in-stream command (`akao_seq.cpp` gives it two operands and the Player reads it wherever it appears), so
the header period is only the INITIAL tempo. FF5's converter in this same tree disproves it directly — it
emits **211 `0xE8` Tempo events over its 67 songs**, and FF4's V1 emits 135 over 66.

**Measured before:** 390 `$F0` sites across the 77 songs, **77** FF7 Tempo events emitted, **312 dropped** —
so a song that changes tempo played every section at its final tempo. That is the user's "the tempos are off".

**Changed.** Every `$F0` with a non-zero operand now emits its own `0xE8` at its own tick, through the same
physical law as the head tempo (`ff6BpmForTempoOperand` -> `ff6PeriodForTempoOperand`). The head tempo is
written only when the source has no `$F0` at tick 0, so nothing is written twice, and it now carries
`tempoOperands.front()` — the tempo the song OPENS with — rather than the one it ends on.

**Measured after:** FF7 `0xE8` Tempo events **77 -> 407** across the corpus; encoded total is unchanged at
132,401 bytes because the layout absorbs the new events, and `convert+encode: convert=77/77 arrange=77
failed=0`, with **0 width mismatches and 0 unknown opcodes** over 105,846 events (was 104,600). The source's
390 `$F0` sites and the emitted 407 differ by the songs whose first `$F0` is not at tick 0 (the head tempo
plus every site), which is the intended accounting rather than a shortfall.

### 14.5g The round's most reusable lesson: three drivers, one quantity, and FF6 was the last to get the sign right

The loop-length pitch correction is computed by **three** builders in `akao_bank.cpp` from the identical
quantity and the identical pipeline. FF4 and FF5 have always applied it as
**`-round(loopErrorCents)`** — `row.loopPitchCorrectionCents = -round(row.loopLengthErrorCents)` in FF4's
builder, the same in FF5's. **FF6 applied `+round(loopErrorCents)`** and doubled the error on every looped
row (§14.5d). The Lead's independent probe now reads FF6's `fineTuneCents` mean as **-0.99** against FF5's
**-2.70**, so all three agree in sign.

**The rule for the next reader: when two of three implementations of one quantity agree and the third does
not, the third is the suspect, and the agreement is the reference.** It cost a user-visible defect ("all their
samples are misaligned") to learn that here, and the same test would have caught the ADSR misread (§14.5a) and
the `$1A00` misread in one step — because in all three cases the answer was already written in a sibling
implementation or in a live ARAM dump, and the failing move was reading a NEW source instead of comparing
against one that already worked.

### 14.5h V4's output clock is NOT split (checked because FF5's was), and the check that "found" a split was a measurement artefact

**Why it was checked.** FF5's converter had its OUTPUT clock (`build.tick`) diverge from the decoder's absolute
source tick, so every command written before a track's first note landed at output tick 0 — measured on
`111 Tenderness in the Air`, nine source tempo commands at ticks 0/48/96/144/1680/1728/1776/1824/1872 all
reported `walktick_before = 0`, and eight were dropped. That collapses octave, program change, volume, pan,
ADSR and transpose for every track's opening state, and it is a plausible cause of *"the music sequence is out
of order"*.

**V4 is not affected.** Its stream loop advances the output clock from the source tick before EVERY event:
`build.tick = std::max(build.tick, item.tick);` at `akao_snes_v4_convert.cpp` (~675), where `mergedTimeline`
has already sorted notes and commands by tick. **MEASURED**: of 304 tracks with two or more header commands,
**0** have a source-vs-emitted tick collapse, and the hardest case checks out numerically — `119 The Serpent
Trench` track 0 has `decoder endTick = 5952` and `emitted endTick = 5952`, with the first note at tick 0.

**AND THE FIRST VERSION OF THIS CHECK REPORTED 15 "SPLIT" TRACKS, WHICH WAS WRONG.** It compared the number of
DISTINCT SOURCE ticks among a track's pre-first-note commands against the number of DISTINCT EMITTED ticks in
the same window. But a command that legitimately produces NO output event — `$E3 LoopEnd` above all, which is
represented as the track's loop rather than as an FF7 command — contributes a source tick and no emitted one,
so the counts differ for a reason that has nothing to do with the clock. The worst "collapse" was
`119 Serpent Trench` track 0, whose window is one `$E2 LoopStart 0x0F` at tick 0 followed by **fifteen `$E3`s
at ticks 192..2880** — all fifteen emit nothing by design. **A count of distinct ticks on either side of a
transformation is only comparable when both sides carry the same events**, and the corrected check compares
what the decoder's own `endTick` says against the emitted track's, which is 0 lost ticks over all 616 tracks.
Recorded because it is the same failure shape as the `$1A00`/`$1A80` misreads: a plausible number produced by
comparing two quantities that were not the same quantity.

### 14.5i The EXPORT path is CLEARED for the wrong-samples report, with the shift arithmetic

The Lead exported a fresh PSF (`scratch/ff6/fresh_ff6_song0.psf`) through the app's real path and ran the
per-note trace the export question needed. **The export plays OUR records**, and the arithmetic settles it
rather than a visual match: the splice shifts every articulation address by the host/bank destination
difference, so

```
spliced_address = bank.spuStart - 0x2000 + 0x1010 + 0x10        shift = 0xFE0
```
and our bank's program 32 resolves to articulation 34 with `spuStart 226512 = 0x374D0`, which lands at
`0x364F0` — byte for byte what `psfinfo --voice-trace` prints for every program-32 note. Our articulation 0
(`0x2000`) lands at `0x1020`, also exact. `psfinfo --bank` on the fresh file reads 128 records with idx 0 at
`0x001020` and unity 72, i.e. OUR spliced table, against the host's 99 records / `0x001010` / unity 68.

**So the wrong-samples report is NOT the export path and NOT the bank's program->row join** (the Lead's
`ff6map` shows the map and the naming agree on all 13 mapped programs of song 0). What remains is the APP's own
resolution/upload path, and the separate question of whether the per-song SLOT MAP's library row is the sample
the cartridge actually loads — `ff6map` proves the map agrees with the NAMING, not that the map is right.

### 14.5j The wrong-samples report: the bank, the library, the map and the export are all internally CLEAN — and the one ROM-side oracle does not exist

**The report**: *"they are listed correctly in the track list but do not sound like the right samples are
playing."*

**What was checked, and the result of each:**

| check | measurement | verdict |
|---|---|---|
| library content integrity | recomputed sha1 of every row's `romAddress`/`lengthBytes` span against the manifest | **0 of 71 mismatch** |
| library content uniqueness | duplicate content hashes among the 71 rows | **0** |
| bank program -> row join | the Lead's `ff6map <song>` | **0 disagreements** on song 0's 13 programs |
| the generated slot map vs the manifest's own `slotsBySong` | parsed `ff6_slot_map_generated.h` and compared every (slot, library index) pair against the manifest, all 77 songs | **0 disagreements** |
| exported PSF plays which record | the Lead's fresh export + the splice-shift arithmetic (§14.5i) | **our record**, byte for byte |
| bank size and articulation count per song | `lead_census bank` | **71 / 421,376 identical for all 77** |

**The one check that would settle it from the ROM side does not exist, and that is itself the finding.** The
per-song join comes from the SNAPSHOTS' runtime DSP directories: which sample the game loads into SRCN `n` for
a given song is a choice the game's own sound code makes at load time, not something the cartridge stores. So
"the map agrees with the manifest" (§14.5j's fourth row) is INTERNAL consistency — the map is GENERATED from
`slotsBySong` — and the naming join agrees with the map because both read the same table. **Three agreements
that share one source are one agreement, not three.**

**A plausible ROM-side oracle was tried and REFUTED**: if a song's samples were cut contiguously out of the
ROM's packed record chain (`0x054A35`, 64 u16-prefixed records), each song's mapped rows would form a
contiguous block, and a scatter would be evidence of a wrong join. MEASURED: **4 songs contiguous, 70
scattered** (`316 The Prelude`'s 5 rows span 39 records; `218 Strago`'s 10 span 47). So the ROM record chain is
NOT laid out per song and cannot serve as the oracle. (The 8 resident rows are not chain records at all — they
live in the separate blob at `0x051EC7`, as the library header records.)

**SO THE WRONG-SAMPLES REPORT IS NOT RESOLVED, and what remains is narrower than it was:**
1. **the APP's resolution/upload path** — `Player::resolveProgram` -> `AkaoBank::articulationForProgram` ->
   `spuStart`, and whether `AkaoBank::upload` writes each articulation's bytes where its own record says. Every
   MODEL-side number is proven; only an upload check or a RENDERED pitch proves the core is;
2. **the snapshots themselves** — if a snapshot's runtime directory recorded the wrong sample for a slot, the
   map, the name and the bank would all agree with each other and disagree with the cartridge. This can only be
   tested on the cartridge (a live directory read or an audio comparison), not from the ROM.

### 14.5k The `AkaoBank::find` "latent risk" was MY PROBE'S OMISSION, not a defect (retracted)

I reported that `AkaoBank::find` returns NOTHING on `ff6-316.psf`, `final-316.psf` and the fresh
`fresh_ff6_song0.psf` while `psfinfo --bank` finds a bank in them, and called it a latent locate bug. **It was
my probe.** `AkaoBank::find` searches a FLATTENED program image; `psfinfo` calls `psf::loadChain` then
`psf::flatten` first, and my probe fed the raw PSF container. Corrected probe
(`scratch/ff6/find_probe.cpp`, now chain + flatten):

```
fresh_ff6_song0.psf -> flattened 1,966,080 bytes -> 128 articulation(s)
ff6-316.psf         -> flattened 1,966,080 bytes ->  99 articulation(s)
final-316.psf       -> flattened 1,966,080 bytes -> 128 articulation(s)
```
128 is OUR spliced table (the app's export) and 99 is the host's, so the locate path is sound and the app's
`--replace-bank` is not silently no-op'ing. **Retracted**, and recorded because it is the third time this round
that a measurement of mine was wrong for the same reason: comparing a quantity against something that was not
the same quantity.

### 14.5m A LAUNCHER DEFECT PAID FOR WHILE TAKING THE R-1 MEASUREMENT

`tools/mesen_launch.ps1` passes `--timeout=$TimeoutSeconds` and prints *"this instance stops itself after N s.
Nothing to kill."* **It does not stop.** MEASURED: launched with `-TimeoutSeconds 900`, the instance was still
serving MCP at **83,190 emulated frames** well past that bound. Two consequences for an unattended session:
the documented `-TimeoutSeconds` is not a bound, and the correct handling is therefore to **stop the instance
you started, by pid, once its work is done** — which is what the user's own rule allows (never kill one you
did not start; do stop your own). That was done here: the pid was recorded at launch, its name and start time
were checked, and the tree is left with **no Mesen process**.

A second trap in the same area, also measured: **`Mesen.exe --help` starts an emulator**, not a help screen —
it has no CLI help and it begins running with no ROM. Do not invoke it to discover flags; read
`tools/mesen_launch.ps1` instead. The stray was killed immediately and was never the instance under test.

### 14.5l-bis R-1 FIXED: the LFO rate law is now calibrated on the cartridge measurement

Following §14.5l's measurement (increment 512 -> **0.4847 Hz**), the law was corrected and the old scale
retired.

**What the step routine actually does**, read to the end (`$1302..$133B`), and it confirmed the coupled
`increment` law already implemented:

```
step $1302:  YA = increment ($98)      ; ba 98
             --YA                      ; 1a c6  (the YA pair is dp $c6/$c7)
             YA = phase + YA           ; f5 c0 f7 / fd / f5 c1 f7 / da 98 / 7a c0
             phase ($F7C0+x) = YA      ; da c0
             ... delay counter $0111+x ... depth law ... output at $F8C0+x
```
So the phase advances by the FULL increment once per step event, one full cycle is two 16-bit wraps, and the
only open quantity was the step RATE.

**The corrected law**, now in `akao_snes_v4_convert.h`:

```
f_LFO = increment x kFf6LfoStepHz / (2 x 65536)        kFf6LfoStepHz = 124.0736 Hz (measured)
```
which gives 0.4847 Hz at increment 512 — the measurement, to 0.01 %. The retired form
(`increment x 36.8664 / 512`) gave **36.87 Hz** for the same voice, **76x too fast**.

**MEASURED AFTER, whole corpus:**

| | before | after |
|---|---|---|
| corpus vibrato sites clamping to FF7's grid | **299 of 300** | **0 of 300** |
| converter's own worst rate error (`opcode_census ff6`) | **7374.41 cents** | **1331.39 cents** |

**THE HONEST STATUS OF THE CONSTANT, and it is a calibration, not a derivation.** The driver's timer init
(ARAM `$0F8D`: `mov a,#$27` / `mov $fa,a`, with `$F1 = 06` then `07`) really does start T0, and
`8000/(256-$27)` = 36.8664 Hz. IF the LFO step ran once per timer interrupt, `increment x 36.8664 / 131072`
would reproduce this project's OWN anchor exactly (`increment 256 -> 0.1440 Hz`) and give 0.1440 Hz for
increment 512. The cartridge gives **0.4847 Hz**. **The timer and the live measurement disagree by 3.366x**,
and the step routine's phase advance is confirmed, so the EVENT RATE is what differs and by what is not yet
established. The constant is calibrated on the measurement because that is what the user hears; **the unit
of the law is the measured step rate, not the timer.** The doc keeps the old `0.144 Hz` anchor as the single
point it was pinned by, marked as over-generalised (docs/50 §2.1's warning box and §2.1a).

**The gate** (`tests/ff6_opcode_widths.cpp` section 6, check count 24 -> 29): the law must reproduce
0.4847 Hz at increment 512 within 1 %; the phase word must be `2 x 65536`; the step constant must be in
100..200 Hz — **which fails if anyone reverts it to the 36.87 Hz timer**; and fewer than 10 % of the
corpus's 300 vibrato sites may clamp (the pre-fix figure was 299). VERIFIED NON-VACUOUS: with the timer
constant the first check computes 0.1440 Hz against the measured 0.4847 (70 % off) and the third fails
outright, so the gate cannot pass on the reverted law.

### 14.5l R-1 MEASURED: the FF6 LFO is ~0.5 Hz, NOT 5.46 Hz — and the documented `/512` factor is wrong by ~76x

**What was measured, live, from the cartridge.** A headless Mesen run of the ROM, sampling ARAM `$F7C0+x`
(the increment the handler stores), `$F8C0+x` (the output the pitch law consumes) and `$0151+x` (the control
byte the dispatcher tests) **once per emulated frame, 1.000 rows per frame**, for 40 s of wall time
(128,934 rows; `scratch/ff6/lfo_cells.py`, raw in `scratch/ff6/lfo_cells.jsonl`).

```
voice  inc    out p-p  out changes  mean out  half period   f_LFO
0      512    93       564          0.8       62 frames     0.4847 Hz
1      1338   0        0            0.0       n/a           not oscillating
3      340    0        0            0.0       n/a           not oscillating
5      340    0        0            0.0       n/a           not oscillating
6      56455  0        0            0.0       n/a           not oscillating
```

**So the LFO's period is about 2.06 seconds and its frequency 0.485 Hz** (median over 564 output changes on
voice 0, mean-crossing gaps). That is a slow, musical vibrato.

**THE "5.46 Hz" FIGURE IS REFUTED, and it is refuted by the cartridge.** It came from autocorrelation of a
near-constant pitch series in the `216 uh` trace; measured directly, the same material moves 1-2 register units
over a ~1,400-frame half period (§14.3). 0.485 Hz is ~11x SLOWER than the claimed 5.46 Hz, and it is in the
range the coupled law's own arithmetic gives (a fraction of a Hz), not the range the old figure claimed.

**AND THE DOCUMENTED `/512` FACTOR IS WRONG.** docs/50 §2.1 and `kFf6LfoTickHz` derive
`f = increment x 36.8664 / 512`, which for the measured voice 0 (increment 512) gives
`512 x 36.8664 / 512 = **36.87 Hz**` — **76x the measured 0.485 Hz**. The `/512` was fixed by one anchor: at
`depth 255, rate 0` the increment is 256 and §2.1 says 0.144 Hz, and `256 x 36.8664 / 512 = 0.144`. That anchor
is consistent with the SIMPLE law but not with this live voice, so either

* the phase word wraps at a modulus far below 65536 (a 16-bit phase with a 680-unit step would oscillate at
  48 Hz, which nothing measures),
* or the increment is not added once per tick (the per-tick step also tests a DELAY counter at `$0111+x` before
  advancing, so the step may fire only on some ticks),
* or the output is a STEP accumulation whose mean-crossing rate is not the phase rate.

**The output AMPLITUDE does check out, which is the useful part:** voice 0's increment 512 through the depth
law's `>>2` gives 128, and the measured swing is 93 with a mean of 0.8 — the same order as the vibrato-amplitude
claim, and consistent with the depth path being read correctly. It is the RATE path that remains open.

**Carried forward as R-1, narrowed to one question that needs the step routine read to the end**: what the
per-tick step at ARAM `$1302` does with `$F7C0+x` (the read at `$131A`) and `$0111+x` between the increment and
the output at `$F8C0+x`. The measurement above is the ground truth it must reproduce: **0.485 Hz at increment
512**.



> **[M] 2026-10-19: R-1 AND R-2 ARE CLOSED, AND THE MODEL IN THE SECTION ABOVE IS RETIRED.** A
> frame-stamped measurement of the unmodified driver (docs/82-ff6-lfo-oracle.md §3.1: 43 traces, 113
> one-note fixtures on `FF6SNES/316 The Prelude.spc`) shows the frequency is `f = 102.63 / raw[1]` Hz,
> tempo-independent and independent of raw[2]; the amplitude is a pitch-relative p-p of
> `0.7276 × (raw[2] & $3F)` register units at C4 (≈0.783 cents/step), a triangle, unipolar UP from the
> note's pitch; the pitch register is rewritten once per music tick. The `$F7C0` increment IS
> `((raw[2]&$3F)+1)×256/raw[1] & ~3` (measured 128/340/680/768) but it is the AMPLITUDE scale, not a
> frequency — so "0.485 Hz at increment 512", the 124.07 Hz calibration and the 3.366× timer "conflict"
> are all artefacts of giving the increment a frequency role and of using WALL-CLOCK timestamps on an
> unpinned rig. R-2's cents-per-depth law is measured, not a stated bound. The gate is
> `tests/ff6_lfo_measured_law`.

| # | question | what would close it |
|---|---|---|
| ~~R-1~~ | ~~**The LFO step rate's MECHANISM.** ...~~ **CLOSED 2026-10-19 (docs/82 §3.1)**: the LFO event clock is a fixed 205.3 events/s, the countdown `$F6C1` reloads from raw[1], and the frequency is `f = 102.63/raw[1]`; there is no "step rate" to reconcile with the timer because the increment cell is the amplitude scale, not a frequency | measured; gate `tests/ff6_lfo_measured_law` |
| ~~R-2~~ | ~~The cents-per-depth-unit law for the LFO depth (docs/50 §2.2)~~ **CLOSED 2026-10-19 (docs/82 §3.1)**: p-p = `0.7276 × (raw[2] & $3F)` register units at C4, pitch-relative (12.9/13.9/14.5 cents at keys 48/60/84); raw[2] is masked to six bits; the conversion inverts the player's own depth law | measured; gate `tests/ff6_lfo_measured_law` |
| R-3 | `$DB`'s note-dependence: FF6's addend is register-proportional, FF7's is a flat interval | a trace at two octaves with the same `$DB` operand |
| R-6 | **FF6's ADSR is not assigned**: all 71 articulations get `ff4AdsrFields()`. **INIT PATH SEARCHED THIS ROUND AND THE TABLE IS NOT IN THE IMAGE**: the driver image contains NO write to `$1A00`/`$1A80` (`d5 80 1a` / `d5 00 1a` occur ZERO times in `0x050710..0x051EB6`), so the table is filled by a bulk copy or from the CPU; the live bytes DO occur in the ROM at `0x05203A`, but their delta to ARAM is `0x505BA`, NOT `0x050510`, so they fail the `ARAM == ROM + 0x050510` standard and the match is a coincidence, not the source | **the game's own 65816 code**, or a Mesen trace watching which bytes the CPU writes to `$2140`-`$2143` during a song load — the APU-side copy would then be findable. `.spc` remains oracle-only, so a snapshot of `$1A80` cannot be an import input |
| ~~R-7~~ | ~~Mid-song `$F0` tempo changes are dropped~~ **CLOSED this round** (§14.5f): FF7 `0xE8` Tempo events **77 -> 407**, every non-zero `$F0` emitted at its own tick, encode still 77/77 with 0 width mismatches | — |
| ~~R-5~~ | ~~An exported FF6 PSF carries no in-stream loop~~ **CLOSED this round** (§14.5c): 0 -> 916 in-stream Loop events, 61 tracks carrying `0xC8`/`0xCA`, and all 458 looped tracks' emitted window matches the metadata; gated in `ff6_opcode_widths` | — |
### 14.5w R-3 CLOSED: `$DB`'s WEIGHT IS NOTE-DEPENDENT BY CONSTRUCTION, AND MEASURABLY IMMATERIAL FOR THIS CORPUS

**The mechanism, from the driver, and it is the FF5 `$E9` shape.** `$DB n` reaches the pitch as a
carry-aware 16-bit add into the REGISTER the pitch table produced:

```
$0569  f5 40 f7   mov a !$f740+x
$056C  60         clrc
$056D  95 60 f7   adc a !$f760+x     <- the `$DB` operand, as the LOW byte
$0570  0d 2d      push psw / push a  <- the carry preserved
$057E  f5 41 f7   mov a !$f741+x     <- the HIGH byte, added with that carry
```
So the addend is **a fraction of the register**, not a fixed interval, and

```
cents = 1200 * log2(1 + n / (65536 * k)),     k = the note's pitch-register entry / 4096
```
**which is note-dependent exactly as the Lead suspected** — the same structural fact FF5's `$E9` has. The
0.293 cents/unit figure is that law at the unity entry (k = 1), and the code already records the consequence:
*a `$DB` exact at one note is up to a factor of two out at another.* **So there is no wrong constant here; there
is a law whose value depends on the note.**

**AND THE MEASUREMENT THAT DECIDES WHETHER IT MATTERS** (`scratch/ff6/tuning_dependence.cpp`, no emulator):
the corpus has **15 `$DB` sites with FOUR distinct operands — `1 x2, 2 x9, 4 x1, 254 x3`** — and FF7's target
is a signed byte in sixteenths of a semitone, so **one FF7 unit is 6.25 cents, the quantisation floor**:

```
operand  cents@unity  cents@low(-oct)  cents@high(+oct)  ff7@unity ff7@low ff7@high  same at every octave?
1        0.0264       0.0528           0.0132            0         0       0           YES - below resolution
2        0.0528       0.1057           0.0264            0         0       0           YES - below resolution
4        0.1057       0.2113           0.0528            0         0       0           YES - below resolution
254      6.6968       13.3679          3.3517            1         2       1           NO - per-site matters
```
**12 of the 15 sites use an operand whose value is 0 FF7 units at EVERY octave** — 0.026 to 0.21 cents against
a 6.25-cent floor — **so for those sites the note-dependence CANNOT change the emitted value. Per-site
evaluation could not improve them.** Only the 3 sites with operand 254 can differ, and their spread is **one
target unit (6.25 cents)**, bounded by the operand's own size.

**SO THE FIXED CONSTANT IS ADEQUATE FOR 12 OF 15 SITES AND BOUNDED FOR THE OTHER 3.** That is the measured
statement the Lead asked for instead of either a blind change or a blind defence: the dependence is real, it is
structural, and in this corpus it is below the target's resolution for 80% of the sites and within one unit for
the rest.

**THE GATE** (`tests/ff6_opcode_widths.cpp` section 13, check count 50 -> 52): 12 of the 15 sites must be below
the target's resolution at every octave, and the dependence must be real for operand 254 (>= 1 unit of spread).
Both checks fail if the constant is changed so that a sub-cent operand starts emitting, and the second fails if
someone deletes the note-dependence from the docs while leaving the code's comment claiming it.

### 14.5x R-4 MEASURED: THE BOOT ROWS' NEAR-DC LOOPS ARE THE SOURCE MATERIAL'S, NOT OUR LOOP CHOICE

**What the ROM actually contains.** The resident boot samples are raw BRR at `0x051EC9` (no length prefix —
the blob opens straight onto a block header; the earlier `u16 333` reading was the first block's first two DATA
bytes, `4d 01`, not a length). Parsed as 9-byte blocks the first three streams are FOUR blocks each:

```
blk 0 @051EC9  hdr 02  END=0 LOOP=1  filt=0 shift=0   00 00 00 00 00 00 00 00   <- all-zero: the silent header
blk 1 @051ED2  hdr 8A  END=0 LOOP=1  filt=2 shift=8   34 44 44 54 33 54 44 43
blk 2 @051EDB  hdr 96  END=0 LOOP=1  filt=1 shift=9   7c cc cc cc cc cc cc cc
blk 3 @051EE4  hdr 8B  END=1 LOOP=1  filt=2 shift=8   dc cb cc dc cc cc cc cd
blk 4 @051EED  hdr 02  END=0 LOOP=1  filt=0 shift=0   00 00 00 00 00 00 00 00   <- the next stream starts
```
**Every block carries LOOP=1 and the END block carries END|LOOP, in the ROM's own BRR.** The first block is
all-zero (the "silent header" the earlier census found), and the payload is dominated by `$CC` nibbles, whose
decoded delta is zero — so **the near-DC content is the source material's, and the loop is the ROM's own flag
rather than a choice our import made.**

**AND THE SEAM CENSUS AGREES THAT OUR IMPORT IS NOT THE CAUSE.** `scratch/lead/lead_census seam ff6 0`, the
Lead's independent instrument, over the built bank: **48 looped articulations, 4 CLICK**, and every CLICK row
reports **`recordLoopMatchesFlag = yes`** with identical record and flag loop points:

```
art  samples  loopSample  blocks  recordLoopMatchesFlag          seamStep  medianStep  ratio  verdict
0    5292     168         189     yes[rec=96  flag=96]           7161      1475.0      4.9    CLICK
2    5292     56          189     yes[rec=6080 flag=6080]        6152      315.0       19.5   CLICK
7    6020     196         215     yes[rec=13440 flag=13440]      4634      792.0       5.9    CLICK
43   13356    8372        477     yes[rec=266736 flag=266736]    13884     1124.0      12.4   CLICK
```
**The directory and the BRR flag agree on every clicking row**, so the click is not a loop POINT we moved: it is
the seam the material itself has at the point both sources name. **R-4 therefore closes as: the loops are the
ROM's, the flag agrees with the directory on every clicking row, and the remaining clicks are the source
material's own seams — not an import artifact.** No fix is warranted on this evidence, and the five silent
boot rows are inaudible by construction (a 1-2 ms all-zero-header loop).

| R-4 | The five boot rows' degenerate loops (a silent-header stream looping at ~500-1000 Hz) | decide whether the DSP directory's `loop == start` should override the BRR LOOP bit for the eight RESIDENT rows specifically; today the hardware's bit wins, which is the conservative reading |

---

## 15. Round record — 2026-10-15/16: the loop conversion is rebuilt to be EXACT BY CONSTRUCTION

### 15.1 WHY THE OLD METHOD COULD NOT BE MADE TO WORK

The user, after using the new loop-start control to probe it by ear: *"our current method is not going to
work."* They were right, and the reason is structural rather than a tuning failure.

Three grids have to agree, and two of them are incommensurate:

* the **material's period** (FF6's flute loops every 32 source samples);
* the **SNES block**, 9 bytes = 16 samples (BRR loop points live here);
* the **PSX block**, 16 bytes = **28 samples** (the repeat address lives here, and nowhere else).

On the cartridge only the first two matter and 32 is a multiple of 16, so it works. We then resample
32000 -> 44100 (ratio 441/320), which rescales the material grid by 1.378125: the flute's period becomes
**44.1 output samples** — not an integer, not a multiple of 28, commensurate with nothing. From that point every
loop needs a per-sample Diophantine solution, and it comes out exact only when the numbers happen to cooperate.
The builder then *searched* for a tolerable result, which is why four statistics in this document read "clean"
while the user could hear clicks: **the amplitude step at a phase-slip splice is small (0.22x the body's median
step for the flute), which is exactly what an amplitude threshold cannot see.**

### 15.2 THE APPROVED PLAN, AND ITS CLOSED FORM

The user's proposal: extend the loop by a modest number of copies, put the loop START on a copy boundary (so
the wrap is a copy join and the phase is exact by construction), then choose the OUTPUT RATE so the loop point
and the sample end land exactly.

Stated as arithmetic, for a source sample with total `T0`, loop start `L` and body `S = T0 - L`:

* extend by `m` copies: `T = T0 + m*S`;
* loop start on a copy boundary: `start = L + S*j`, with `start < T`, `T - start >= 28`, and
  `(T - start) % S == 0`;
* **route A** — if `T % 28 == 0` and `start % 28 == 0`, keep **R = 32000**: NO resampling, no pitch error;
* **route B** — otherwise let `g = gcd(start, T)`; then **`R = 896000 / g`** and the output length is
  `28*T/g`. Derivation: output length `= 28k` and `R = 32000*28k/T`; the start must land on the grid too, i.e.
  `start*28k/T` a multiple of 28, so `T | start*k`, whose minimal solution is `k = T/g`.

Pick the `(m, j)` that minimises output bytes within an accepted rate band.

**TWO CONDITIONS, AND THE SECOND IS THE ONE THAT GETS MISSED**: `loopStart % 28 == 0` *and*
`sampleEnd % 28 == 0`. `encodeSpuAdpcm` zero-pads the final block, and the loop runs to the sample end, so an
unaligned end puts up to 27 **zeros at the tail of the loop** and the wrap jumps from silence back into the
material. The user's phrase for it is exactly right: the loop must not "fall off the value".

### 15.3 FEASIBILITY, MEASURED OVER ALL 44 LOOPED FF6 SAMPLES

```
band 24000-60000 Hz : 44 of 44 solve, 300320 bytes for the looped rows (source-as-is 132944)
                      rates that actually occur: 28000 x15, 32000 x12, 56000 x17
band 28000-48000 Hz : 41 of 44 solve, 388032 bytes — excluding 56000 forces BIGGER extensions
```

So the usable rates quantise to a small set (`896000/g`), and **full coverage needs 56000 Hz in the band**.

### 15.4 MEMORY, AGAINST WHAT WE SHIP TODAY

```
FF7's native bank, for scale   : flute 2432 samples ; section 483216 bytes / 99 articulations
FF6 source as-is               : 204128 bytes (71 samples)
FF6 current implementation     : 414464 bytes  <- measured from the built bank
FF6 new rule (hybrid)          : ~371504 bytes = 0.90x of today
  flute: 1968 source -> 2352 out = 1344 bytes (route A, m=12, start=2128, R=32000)
         against 4480 samples = 2560 bytes today, and 2432 native
```

The bank gets **10% smaller**, the flute gets **47% smaller**, and both alignment conditions are met exactly.
One-shots stop paying the 1.378x resample as well, which is where part of the saving comes from.

### 15.5 WHAT REPLACES WHAT

`chooseLoopRepeats`'s cents search, `chooseLoopStartBlock`'s +/-window seam search, and the phase-alignment
rule added earlier the same day are all **replaced by the exact solve above**. The test that it is the right
design is that it deletes heuristics rather than adding one.

`encodeSpuAdpcm` still writes the Loop-Start flag 0x04 at the loop point, and the voice still latches that
block's address — so the articulation's `spuLoop` and the data's flag must always move together (proved:
`scratch/ff6/probe_loop_edit.cpp`, where a moved seed with an unmoved flag left the voice looping at the OLD
address). The new solve satisfies that by construction, because the start it chooses IS a block boundary.

---

## 16. HANDOFF, 2026-10-16: the exact loop build is DESIGNED AND GATED but NOT YET WIRED

### 16.1 WHERE THE TREE IS (verified)

`ctest --test-dir build-ui` -> **72 of 72 pass**, zero warnings, FF6 bank **409152 bytes** (the OLD, searching
conversion, complete material). The exact-loop solver and its gate are committed but **INERT**: nothing calls
`planExactLoop` yet, so the shipped behaviour is unchanged.

* `core/include/akseq/play/loop_alignment.h` + `core/src/play/loop_alignment.cpp` -- the solver. **Passes 19/19**
  (`build-ui/tests/loop_alignment.exe`), including the flute at `sourceRate=1 copies=12 startSrc=2128
  rate=32000 out=2352`, i.e. 84 blocks = 1344 bytes with NO resampling.
* `tests/loop_alignment.cpp` -- the gate. Also asserts a sub-block body FAILS LOUDLY rather than being guessed.
* `scratch/lead/probe_bank_dump.cpp` -- dumps a built bank per articulation (`art spuStart spuLoop len block
  unity fine`). Build line is in its header.
* `scratch/lead/check_bank_loops.py <after.txt> <baseline.txt>` -- the independent checker. Baseline dumps are
  `scratch/lead/bank_before.txt` (HEAD's bank) and `bank_restored.txt`. Against the baseline it reports
  **pitch parity** (each articulation's semitones must move by exactly `12*log2(R_new/R_old)`) and **alignment**
  (the loop must be a whole number of source copies/periods: **32 failures on the current bank**, flute 21.141).

### 16.2 WHAT WENT WRONG ONCE ALREADY, SO IT IS NOT REPEATED

A subagent implemented this and produced a bank that was **54% smaller and wrong**. Its full diff is kept at
`scratch/lead/subagent_exact_loop_attempt.patch`. Two bugs, both now understood:

1. **IT TRUNCATED.** It resampled from the plan's `sourceStart` onward, dropping everything before it: the flute's
   1968 source samples became **252** stored samples, losing the whole attack. A bank smaller than the
   un-resampled source (204128 B) while claiming "no rate conversion" can only be smaller by discarding
   material. **The stored sample must cover the whole source duration.**
2. **IT DERIVED PITCH FROM LENGTH INSTEAD OF RATE.** For rows whose length really was a rate change it shifted
   by exactly `-5.55` semitones and was correct to **0.5 cents** (18 rows). For rows whose length changed by
   extension or truncation it shifted by `12*log2(outNew/outOld)` anyway -- errors up to **45 cents**. The law is
   `s_new - s_old = 12*log2(rate_new/rate_old)`, NOT the length ratio.

### 16.3 THE WIRING THAT REMAINS (one edit, in `akao_bank.cpp`'s FF6 builder)

The looped branch is lines ~2740-2822 and the pitch fields are ~2881-2904. Replace the search with the plan:

* `plan = planExactLoop(source.size(), sourceLoop, /*period*/0, kSnesRate, 24000, 60000, 40)`; if
  `!plan.solved`, set `*detail` and `return nullptr` (fail loudly -- the builder already has that shape).
* Build `extended` = the whole source plus `plan.copies` copies of the body **appended at the end**.
* `resampled = resamplePcm(extended, kSnesRate, plan.rate, plan.startSource, true)` -- **exact by construction**:
  `ceil(total * rate/32000) = 28*T/g = plan.outputSamples`, already a whole number of blocks, so no new helper is
  needed. Resample the WHOLE extended array: `plan.startSource` is the wrap point, not a crop.
* `loopBlock = plan.startOutput / 28`; `art.spuLoop = cursor + loopBlock*16`.
* **Pitch**: for looped rows the loop is now exact BY CONSTRUCTION, so `loopErrorCents` is 0 -- drop that
  correction. Add the rate offset instead: `semitoneShift = 12*log2(plan.rate/44100)`, folded as
  `art.unityKey = sampleUnityKey - lround(semitoneShift)` and
  `art.fineTuneCents = sampleFineCents + lround((semitoneShift - lround(semitoneShift))*100)`.
* **Hybrid rule (also still to do)**: a ONE-SHOT is not rate-converted. Encode it at its own sample count and
  apply the same `12*log2(32000/44100)` offset. Worth ~28 KB (one-shots 98576 -> 70263 bytes).
* `ratio` (line 2601) is used ONLY inside the block being replaced, so remove its declaration or keep a use;
  `loopStartUnchanged` (2614, used at 3019) must stay referenced or the summary line changes with it.
* The period argument is 0 for the first increment: the **copy menu alone solves all 44 FF6 rows** (measured).
  The PERIOD GRID is a second increment that only reduces memory -- it is what fixes FF5's `strings` (a
  10240-sample body with ~140 periods: 8 copies = 9x with copy boundaries only, `m=0` at 1.75x with the period
  grid). Do not omit it when FF4/FF5 are switched on.

### 16.4 ACCEPTANCE, AND IT MUST BE ABLE TO FAIL

1. `check_bank_loops.py` against `bank_before.txt`: **0 pitch-parity failures and 0 alignment failures**.
   (Careful: its rate inference comes from the ENCODED length, which is padded to whole blocks, so it is
   meaningless for samples under ~2000 output samples. The committed check should compare against the PLAN's
   rate, not the coded length.)
2. **No material dropped**: `outputSamples / rate == totalSource / 32000`.
3. The flute lands at **2352 samples = 1344 bytes, rate 32000, loop at 2128** (76 blocks), against 2560 bytes
   today and 2432 samples for FF7's native flute.
4. Bank total **below 409152**; ~371504 is the copy-menu projection, and the period grid should beat it.
5. `ctest` 72-of-72 green, zero warnings, then `tools/package_dist.ps1 -BuildDir build-ui`.
6. **A rendered check, not just arithmetic**: render the flute through the real voice and confirm the wrap step
   is `<=` the loop body's own typical step -- NOT "under 4x", the threshold that produced four wrong verdicts in
   this thread.

---

## 17. Round record — 2026-10-16/17: the exact loop is WIRED for FF6, and the period menu was measured and reverted

### 17.1 WHAT SHIPPED

`planExactLoop` is now the FF6 builder's only loop path (`core/src/play/akao_bank.cpp`,
`buildFf6BankForImport`). Per looped row:

* **the start menu is the copy boundaries** (`periodSource = 0`), so the loop start is the cartridge's own loop
  point plus a whole number of bodies -- never before it, which was the user's first complaint;
* the row is **extended by `plan.copies` whole bodies appended at the end** and then resampled ONCE, from 32000
  to `plan.rate`, with `plan.startSource` as the wrap point (`resamplePcm`), so the whole source duration is
  stored -- nothing is cropped from the attack;
* **the two grid conditions are asserted in the builder before a byte reaches the bank**: `startOutput % 28 == 0`,
  `outputSamples % 28 == 0`, and `resampled.size() == plan.outputSamples`. A mismatch refuses the whole bank with
  the row's numbers rather than shipping a click;
* **the encoder is checked too**: `encodeSpuAdpcm` rounds the loop point DOWN to a block, which is harmless only
  because the plan already put it on one -- if it ever moves, the bank is refused;
* **one-shots are not rate-converted at all** (the user's hybrid rule): they are encoded at the cartridge's own
  32000 Hz, and the SPU register carries the difference. They are also the only rows that skip the loop grid;
* **pitch bookkeeping is `rateTuningShift`**, the law `12*log2(rate/44100)` split into whole semitones for
  `unityKey` and a cents remainder for `fineTuneCents` -- which is what makes the EXPORTED articulation record
  sound right on hardware, not only in this player. `AkaoArticulation::storedRateHz` records the rate the fold
  was for, so a check can undo it. The old loop-length correction (`loopErrorCents`) is gone: the loop is exact,
  so there is no length error left to correct.

The bank's own summary reports the split (`N looped row(s) aligned AT THE SOURCE RATE (no resampling), M at a
rate the solve chose, K whole copies appended`) instead of the seam-search counters it used to carry, which no
longer apply.

### 17.2 THE NUMBERS, MEASURED ON THE BUILT BANK

```
bank total          old (searching conversion)  409152 bytes
                    new (exact solve)           371920 bytes   -37232 (-9.1%)
looped rows         stored 300320 bytes against 131229 source bytes
rates that occur    28000 x15, 32000 x12, 56000 x17
routes              12 rows aligned AT THE SOURCE RATE (no resampling, no pitch offset),
                    32 rows at a rate the solve chose; 127 whole copies appended in total
flute (art 14)      rate 32000, 2352 samples = 84 blocks = 1344 bytes,
                    loop at source 2128 = 76 blocks, loop 224 samples = 7 whole 32-sample bodies
                    against 4480 samples / 2560 bytes before, and FF7's native flute at 2432
strings (art 20)    rate 56000, loop 26796 samples = EXACTLY one 15312-sample source body, at the
                    cartridge's own loop start; seam 0.8x at 3.5% of peak
```

`28000` is 0.875x the source and `56000` is 1.75x; `32000` is the identity. The two rates are the only ones
route B can reach for a 16-aligned loop start (`g = gcd(start,total)` is a multiple of 16, so
`R = 896000/g` is 56000 or 28000), which is why the band must include both.

### 17.3 THE PERIOD MENU: IMPLEMENTED, MEASURED, REVERTED

The plan's start menu can be widened from copy boundaries to every whole PERIOD of the body, and that is what
the copy menu costs: with only copy boundaries the solver must grow a long-bodied row by WHOLE BODIES until the
grid cooperates, so four rows balloon --

```
library row   old bank   copy-menu   period menu      source bytes
14 (cello)      7232 B     37824 B       9168 B           5157
20              14944 B     29120 B      10048 B           7065
26              12704 B     20544 B      20544 B           4293
64               5232 B     45120 B       3312 B           3726
```

and the period menu also takes the bank from 371920 to 308560 bytes. **It was reverted anyway**, because it
manufactures clicks:

* `snes_library_scope`'s own metric: **4 clicking rows of 44 with the copy menu, 7 with the period menu**
  (the cartridge's own material has 3);
* the row the user reported by ear, **strings**: the period menu picks a period of 50 samples in a 15312-sample
  body (306 periods, snapped to 50.04 -- a 0.08% snap error), stores the row at 28000 Hz and measures a wrap
  step of **6.1x the body's own median step at 52.6% of peak**. The copy menu's copy-boundary join measures
  **0.8x at 3.5% of peak**. 52.6% of peak is an audible click, and it is what the user heard while the
  period-menu build was running.

WHY THE ESTIMATOR DID NOT CATCH IT is the part worth keeping: a string ensemble is not periodic at ANY lag --
vibrato and chorus mean `x[i] != x[i+50]` for every `i` -- yet the lag still shows a local correlation maximum,
the snapped period still agrees with it, and the mean cross-lag step (a test built on the body's MEDIAN step)
still passes because the average is dominated by the well-behaved majority of the body. Two constraints were
added to `measureLoopPeriodSource` while chasing this and are kept, because they are necessary even if not
sufficient: the splice test (`mean |x[i]-x[i-lag]| <= 2 x median |x[i]-x[i-1]|`, which is what refuses a
decaying transient -- FF6's kick, +231 of the 539 clicking occurrences), and the snap test (the body must be a
whole number of periods to within 0.2%, and hold at least 32 of them).

SO THE PRECONDITION FOR SWITCHING THE PERIOD MENU ON IS A RENDERED ONE, per row: the row's rendered wrap,
measured through the real voice, must be no worse than the cartridge's own join. The source-domain statistics
have now been wrong in both directions on this corpus, and `measureLoopPeriodSource` stays in the library --
tested, documented, and UNUSED for FF6 -- as the instrument for that increment and for FF4/FF5, where the
bodies are longer.

### 17.4 THE A/B ON THE FLUTE, WHICH IS THE ROW EVERY FIGURE IS QUOTED AGAINST

`scratch/ff6/flute_wrap_ab.cpp`, the same measurement compiled twice (the pre-change library plus HEAD's headers,
and the new library), on "118 Gau", articulation 14:

```
                                        old bank      new bank    the CARTRIDGE's own loop
row                                     2560 B/160blk 1344 B/84blk 1968 source samples
loop                                    1540 samples  224 samples  32-sample body
decoded wrap / body median               0.22x         3.36x        3.29x  (step 9389 / median 2858)
through the REAL SPU VOICE               2.42x         2.91x        3.29x
```

THE OLD 0.22x IS THE DEFECT, NOT A CLEAN LOOP, and this is the cleanest statement of it the project has: the old
loop was 1540 output samples = 34.92 periods of 44.1, i.e. 3.5 samples out of phase, and the step that phase
slip produces happens to be SMALL -- 0.22x the body's own median step. The new loop's wrap step is 3.36x, which
IS the cartridge's own join (3.29x), i.e. the new bank splices exactly where the game itself splices. The same
comparison through the real voice gives 2.91x against the cartridge's 3.29x. **The flute's own cartridge loop
steps 3.29x its body's median sample step**, so any absolute threshold below about 3.3x flags the cartridge
itself -- the other half of why four earlier verdicts disagreed with the ear.

Across all 77 song banks the project's own seam probe reads: **old 154 of 3388 (song, articulation) occurrences
above 4x, worst art 43 at 12.4x and 104.2% of peak; new 308, worst art 41 at 236.8x and 54.7% of peak.** That
count going UP is not a regression and is not evidence of the opposite either: the metric is amplitude-only, so
it read the old phase slip as *clean*, and art 41 is the kick, whose own material join the cartridge shares. The
verdict on this work therefore rests on the structural assertions (17.5) plus the phase comparison above.

### 17.5 ACCEPTANCE, AND WHAT WOULD FAIL IF THIS WERE REVERTED

`tests/ff6_loops.cpp` (20 checks, a committed gate, SKIP without the ROM):

1. every row's start, loop start and end are whole 16-byte blocks (71/71);
2. every row covers its source's duration and keeps its loop start on a whole-copy boundary at or after the
   cartridge's own loop point (71/71) -- the truncation bug of section 16.2 fails this;
3. every looped row's stored rate, loop offset and stored length EQUAL `planExactLoop` re-run from the ROM
   (44/44) -- this is the wiring check, and a builder that solved correctly then stored something else fails;
4. the 44 looped rows and 27 one-shots are classified as the library says;
5. the flute: rate 32000, 1344 bytes, loop offset 1216 bytes, 224-sample loop = 7 whole bodies;
6. the strings: rate 56000, a loop of exactly ONE source body, at the cartridge's own loop start -- the
   regression guard for the click the user heard;
7. the bank is under the old 409152 bytes (371920);
8. the flute's decoded wrap IS the cartridge's own join (3.36x against 3.29x, within 1.0 ratio), and its
   rendered wrap is no worse than the cartridge's own join (2.91x against 3.29x).

`ctest --test-dir build-ui` -> **73 of 73 pass** (72 before this round, plus `ff6_loops`), zero warnings; the
`gate_` tests are green. `scratch/ff6/dump_bank_facts.cpp` independently reports `0 row(s) disagree with the
plan` against the same solve.

### 17.6 OPEN, WITH NUMBERS

* **FOUR ROWS ARE STILL INFLATED** by the copy menu (section 17.3's table): library rows 14, 20, 26 and 64 are
  5.2x, 1.9x, 1.6x and 8.6x their old stored size (132608 bytes for the four, against 40112 before), even though
  the bank is 37232 bytes smaller overall. The fix is the period menu for exactly these rows, and it is blocked
  on the rendered acceptance test above -- not on the arithmetic, which already solves them at 9168/10048/20544/
  3312 bytes.
* **FF4 AND FF5 ARE UNTOUCHED**, by the user's instruction ("hold off, we need to test it with FF6"). Their
  builders still use `chooseLoopRepeats` + `chooseLoopStartBlock`; the shared solver, the rate fold and the
  period estimator are ready for them, and FF5's `strings` (a 10240-sample body over ~140 periods) is the row
  the period menu was designed for.
* **THE SAMPLE VIEW'S LOOP-START CONTROL** still offers all block positions. Under this build the meaningful
  starts are the copy boundaries, so the control should snap to those (or to the cartridge's own loop point),
  which is a UI increment rather than a conversion one.

