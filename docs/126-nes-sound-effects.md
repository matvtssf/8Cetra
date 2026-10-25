# 126 — NES sound effects: FF1, FF2 and FF3 detection and decode (docs/124 W2)

**Status: implemented and verified against the retail images (2026-10-22).** The contract is
`core/include/akseq/codec/nes/nes_sfx.h`; the implementation is `core/src/codec/nes/nes_sfx.cpp`; the pinned
checks are `tests/nes_sfx.cpp`. This document is the evidence: every address, table and count the code
relies on, and every limitation stated rather than smoothed over.

The round's acceptance bar (docs/124 §124.4) is *"every claim of 'detected' names the ROM/file offset and
the count, and a test pins it"*. The test pins:

| engine | rows | families | decode |
|---|---|---|---|
| FF1 | 9 | `EngineCode`, all `verified = false` | refused with a named reason (code, not a stream) |
| FF2 | 34 | 5 `EngineSequenced` + 29 `RegisterScript` | 5 via the music decoder; 29 via the documented raw-write translation |
| FF3 | 97 | `EngineSequenced` | 97/97 decode through the music decoder + landing |

Fixtures: `FF123NES/Final Fantasy (USA).nes` (262,160 bytes), `Final Fantasy II (USA) (Proto).nes`
(262,160), `Final Fantasy III (Japan).nes` (524,304). Without them `tests/nes_sfx.cpp` prints SKIPPED and
exits 3 (the CMake entry sets `SKIP_RETURN_CODE 3`).

---

## 1. FF1 — no sound-effect format; the effects are ad-hoc 6502 code

**The finding, stated plainly: FF1 has no data-driven sound effects to decode.** docs/36 §1 records that the
music engine (bank `$0D`, Toshiaki Imai's) has no noise channel, no DPCM, and that "all FF1 percussion is
ad-hoc sound-effect code outside the music engine". The game therefore plays its sound effects by writing the
APU registers from ordinary 6502 routines in the fixed bank `$0F` (CPU `$C000-$FFFF`) and in bank `$0B`. Those
routines are not streams: their writes depend on game state (a frame counter, an animation counter, a
decremented volume variable), and several are called once per frame for as long as the effect lasts.

**What is detectable, and how.** The routine bodies ARE detectable: the FF1 disassembly
(`scratch/ff1dis/bank_0F.asm`, `bank_0B.asm`) labels them, and each body contains a unique instruction run.
`core/src/codec/nes/nes_sfx.cpp` requires that run to be present at the routine's own fixed file offset; an
image that does not match returns no row for that routine. A row's `fileOffset` is the routine's file offset
(the fixed bank maps at file `0x3C010 + cpu - $C000`; bank `$0B` at file `0x2C010 + cpu - $8000`), and its
evidence line names the routine, its CPU address and the registers it writes.

| # | row | bank:CPU | file offset | what the code writes |
|---|---|---|---|---|
| 1 | Door | `0F:CF1E` | `0x3CF2E` | noise one-shot: `$400C=$0C`, `$400E=$0E`, `$400F=$30` |
| 2 | Damage tile | `0F:C7DE` | `0x3C7EE` | screen flash + noise: `$400C=$0F`, `$400E=$0D`, `$400F=$00` once per frame |
| 3 | Poisoned | `0F:C7FB` | `0x3C80B` | square 2: `$4004=$3A`, `$4005=$81` (sweep down), `$4006/$4007=$60`; square 2 marked busy 6 frames |
| 4 | Chaos death rumble | `0B:A03D` | `0x2E04D` | noise: `$400C` from a decremented game variable, `$400D/$400F=$FF`, `$400E=$0F` |
| 5 | Battle transition | `0F:D8CD` | `0x3D8DD` | the 65-frame "shhhheeewww": `$400C=$0F`, `$400E=(counter/2)|3`, `$400F=0` |
| 6 | Airship transition | `0F:E1E1` | `0x3E1F1` | noise propeller: `$400C=$38`, `$400E=frame counter`, `$400F=0` per frame |
| 7 | Overworld vehicle noise | `0F:C119` | `0x3C129` | airship `$400C=$38/$400E=frame counter` (and the ship's wave pattern at `$C123`) |
| 8 | Screen wipe | `0F:D79D` | `0x3D7AD` | `$4015=$01`; square 1 `$4000=$38`, `$4001=$8A`; `ScreenWipeFrame $D742` writes the period from a counter |
| 9 | Altar beam | `0F:DA4E` | `0x3DA5E` | square 2 + noise started silent and animated by the raster effect's own frames |

The signatures the detector requires, verbatim from the ROM:

```
$CF1E: A9 0C 8D 0C 40 A9 0E 8D 0E 40 A9 30 8D 0F 40 60            ; Door
$C7E7: A9 0F 8D 0C 40 A9 0D 8D 0E 40 A9 00 8D 0F 40               ; Damage tile (after the PPU flash)
$C818: A9 3A 8D 04 40 A9 81 8D 05 40 A9 60 8D 06 40 8D 07 40      ; Poisoned
$A03D: C6 9C A5 9C 8D 0C 40 A9 FF 8D 0D 40 8D 0F 40 A9 0F 8D 0E 40 60   ; Chaos death (bank $0B)
$D8CD: A9 08 8D 15 40 A9 00 85 1C 20 00 FE                        ; Battle transition
$E1E1: 20 00 FE A9 02 8D 14 40 A5 F0 18 69 01 85 F0               ; Airship transition
$C119: A9 38 8D 0C 40 A5 F0 0A 4C                                 ; Overworld vehicle noise
$D7AF: A9 01 8D 15 40 A9 38 8D 00 40 A9 8A 8D 01 40 60            ; Screen wipe
$DA4E: A5 29 0A 0A 0A 0A 85 1F A5 FD 85 FF A9 00 85 12 85 6C A9 8A 85 10 A9 02 85 11 A9 30 8D 0C 40   ; Altar beam
```

**Decoding is refused for FF1, deliberately.** `decodeNesRomSoundEffect` on any FF1 row returns `ok = false`
with an error naming the row, its routine address and the reason ("ad-hoc 6502 code … no note stream"), and
pointing at this document. docs/124 §124.3's rule is explicit — *"a code-only SFX cannot be claimed as
detected"* — and a fabricated one-note sequence would be exactly the invention the header forbids. The rows are
listed (with `verified = false`) so the Song List can show what the game actually has and the caveat the user
can read.

**What a faithful FF1 import would require**, recorded so a later round can judge the cost: an NES APU /
frame-loop emulation of each routine plus the game code that calls it, then an event capture — not a decoder.
Two of the nine (`Door`, `Damage tile`) are one-shot noise writes and would be reproducible that way; the
other seven depend on game state that is not in the ROM at a fixed address.

### 1.1 Could a decodable FF1 subset be reached at all? — the final answer

**No, not by decoding, and no subset is decoded in this build. That is final for this round.** The reasoning,
so a later round starts from the right question rather than re-deriving it:

* **There is no data stream anywhere for an FF1 effect.** The engine has no SFX format (docs/36 §1: no noise
  channel, no DPCM, no SFX command set), so there is nothing to walk into notes. Every one of the nine rows is
  a code address.
* **Three of the nine are straight-line register writes** — `Door` (`$400C`/`$400E`/`$400F`), `Damage tile`
  (`$400C`/`$400E`/`$400F` + a PPU flash), `Poisoned` (square 2 `$4004`/`$4005`/`$4006`/`$4007` + a six-frame
  busy flag). Their *register values* are statically recoverable, and a hand-written translation to one
  percussion event (noise period/volume + a length-counter-derived duration) is possible. It would be an
  **approximation, not a decode**: the sounding duration comes from the APU length counter's half-frame table
  and from the game's call cadence (the poison SFX is re-issued per step), and none of that is verified against
  hardware in this workspace. That is why it is not shipped — the header's rule is that a row may be listed
  with `verified = false` but a sequence claimed to be the effect must be reproducible, and this build cannot
  demonstrate it.
* **The other six are per-frame loops or game-state driven**: `Battle transition` (65 frames, its own
  counter), `Airship transition` (frame counter as noise pitch), `Overworld vehicle noise` (inline in the
  overworld loop, quadratic frame counter volume), `Chaos death rumble` (volume from a game variable
  decremented by an animation), `Screen wipe` (period from a scanline counter), `Altar beam` (volume animated
  across the raster effect's frames). Reproducing them means emulating the routine AND its caller's loop, not
  decoding data.
* **A "6502-step capture" is the right shape for a future round and is a different feature from this
  workstream.** It needs a 2A03 CPU + APU emulator in the import path plus stub NMI/PPU hooks and a fixed
  number of frames per effect, then a register-write capture translated into the model. That is a real
  emulator, not a decoder; it also has to model the APU envelope/length counters for the capture to be
  faithful. Recorded here as the only viable route, not attempted in W2.
* **Therefore the FF1 tab lists the nine routines with `verified = false` and opens none of them**, and the
  refusal message names the row, the routine address and this section. The user sees the limitation stated,
  not a silent empty tab and not an invented blip. **This is the intended final behaviour of docs/124 W2 for
  FF1.**

---

## 2. FF2 — five music-table tracks and the bank-$05 raw-register mini-driver

### 2.1 The five music-table sound effects (verified, decoded by the music decoder)

docs/37 §1.1's track table (`$9E0D`, bank `$0D`) contains five **non-looping music tracks** that are the game's
sound effects. They are listed in the sound-effects tab as `EngineSequenced` and decoded with
`decodeFf2Song` + `ff2ToHub` + `nesToAkao` — literally the music path, so the two lists cannot disagree about
them. Titles come from `nes_song_names.h` (the game's own numbering), addresses from the table:

| id | title | header CPU | header file offset | square 1 / square 2 / triangle streams |
|---|---|---|---|---|
| `$02` | Sound Effect 1 | `$9F62` | `0x35F72` | `$9F68` / `$9F7C` / — |
| `$08` | Sound Effect 2 | `$A1C4` | `0x361D4` | `$A1CA` / `$A1EB` / — |
| `$09` | Sound Effect 3 | `$A20D` | `0x3621D` | `$A213` / `$A234` / — |
| `$14` | Sound Effect 4 | `$B510` | `0x37520` | `$B516` / `$B521` / — |
| `$1E` | Sound Effect 5 | `$BCE2` | `0x37CF2` | `$BCE8` / — / — |

(file offset = `engineBankRomOffset 0x34010 + cpu - $8000`.) Track `$1E` has one channel only; the five are the
rows docs/37 §1.1 names "Sound Effect 1"–"Sound Effect 5". `tests/nes_sfx.cpp` decodes track `$02` through
BOTH functions and asserts the two results have the same note count and the same track layout.

### 2.2 The bank-$05 mini-driver: a raw-register script player

docs/37 §1 mentions "a small raw-register SFX mini-driver at bank `$05`, `$BA00-$BB5E`, running square 2 +
noise from 33 scripts". This round read the driver out of the ROM (`tools/dis6502.py`, bank `$05`, base
`0x14000`); it is the following, and its exact behaviour is the translation contract:

```
$BA00: 4C 34 BA   JMP $BA34                     ; update entry (called once per frame)
$BA03: 48 ...                                     ; request: PHA / LDA $6F60 / ... / STA $6F60
$BA34: LDA $6F60 / ASL / BCS $BA40                ; bit 7 set: running, no init
       ASL / BCC $BA43                            ; bit 6 clear: nothing to do
       JSR $BA44                                  ; bit 6 set: INIT from the script header
$BA40: JSR $BA6F                                  ; update both channels
$BA44: (init) LDA $6F60 / AND #$3F / ASL / TAX    ; script id 0..63 -> word index
       LDA $BB5F,X / STA $CA / LDA $BB60,X / STA $CB
       copy 4 bytes from ($CA) to $6F61..$6F64    ; THE SCRIPT HEADER: sq2 ptr, noise ptr
       $6F65/$6F66 = 0 ; $6F60 = $80              ; arm both channel waits
$BA6F: (walk each of the 2 channels)              ; $CC = channel (0 = square 2, 1 = noise)
   if the channel pointer is $FFFF: skip
   if wait ($6F65+X) != 0: --wait; done
   read one command byte:
     $FF            -> $BAD7: pointer = $FFFF; silence that channel's registers
     $FE lo hi      -> $BB10: read the pointer, DEC $6F67+X; if != 0 jump to hi:lo
     $00 n          -> $BB2A: $6F67+X = n          (the one-byte loop counter)
     else = WAIT n: $6F65+X = n; $4015 |= $0F; read FOUR bytes and FORWARD them to
                    $4000+x ($4004/$4005/$4006/$4007 for square 2, $400C/$400D/$400E/$400F for noise)
```

So a script is a 4-byte header (word square-2 stream, word noise stream; `$FFFF` = channel absent) followed by
two raw-write streams. A stream event is `[wait frames][4 register bytes]`; control bytes are `$FF`, `$FE`,
`$00`. The id request is `$40 | scriptId` written to `$6F60` (the game's wrapper does `TXA / ORA #$40 / JSR
$BA03` at `0F:BA5C`; the bank is switched in first).

**The script table and its counts.** The pointer table is 33 words at `05:BB5F` (the driver reads it with
`LDA $BB5F,X`, `X = 2 * (request & $3F)`; the words are at file `0x1656F + 2 * id`). Four ids are NULL —
`$12`, `$1A`, `$1B`, `$1E` — so the table has **33 entries and 29 scripts**, not 33 scripts. (docs/37 §1's
"33 scripts" is right about the table and off by the four holes; recorded here as a correction.)

| table id | header CPU | file offset | sq2 stream | noise stream |
|---|---|---|---|---|
| `$00` | `BBA1` | `0x17BB1` | `FFFF` | `BBA5` |
| `$01` | `BBB0` | `0x17BC0` | `BBB4` | `BBBA` |
| `$02` | `BBC5` | `0x17BD5` | `BBC9` | `BBD4` |
| `$03` | `BBDF` | `0x17BEF` | `BBE3` | `BBEE` |
| `$04` | `BBFE` | `0x17C0E` | `BC02` | `BC1C` |
| `$05` | `BC36` | `0x17C46` | `BC3A` | `BC4A` |
| `$06` | `BC5A` | `0x17C6A` | `BC5E` | `BC64` |
| `$07` | `BC6F` | `0x17C7F` | `BC73` | `BC8D` |
| `$08` | `BCA7` | `0x17CB7` | `BCAB` | `BCC5` |
| `$09` | `BCDF` | `0x17CEF` | `BCE3` | `BCFD` |
| `$0A` | `BD17` | `0x17D27` | `BD1B` | `BD2B` |
| `$0B` | `BD36` | `0x17D46` | `FFFF` | `BD3A` |
| `$0C` | `BD54` | `0x17D64` | `BD58` | `BD6D` |
| `$0D` | `BD87` | `0x17D97` | `BD8B` | `FFFF` |
| `$0E` | `BDA0` | `0x17DB0` | `BDA4` | `FFFF` |
| `$0F` | `BDB9` | `0x17DC9` | `BDBD` | `FFFF` |
| `$10` | `BDD2` | `0x17DE2` | `BDD6` | `BDDC` |
| `$11` | `BDE7` | `0x17DF7` | `BDEB` | `FFFF` |
| `$13` | `BE00` | `0x17E10` | `BE04` | `FFFF` |
| `$14` | `BE19` | `0x17E29` | `BE1D` | `BE29` |
| `$15` | `BE37` | `0x17E47` | `BE3B` | `BE47` |
| `$16` | `BE55` | `0x17E65` | `BE59` | `BE69` |
| `$17` | `BE8D` | `0x17E9D` | `BE91` | `BEA1` |
| `$18` | `BEC5` | `0x17ED5` | `BEC9` | `BED9` |
| `$19` | `BEF3` | `0x17F03` | `BEF7` | `BF07` |
| `$1C` | `BF2B` | `0x17F3B` | `BF2F` | `BF3F` |
| `$1D` | `BF44` | `0x17F54` | `BF48` | `BF58` |
| `$1F` | `BF62` | `0x17F72` | `BF66` | `BF76` |
| `$20` | `BFCC` | `0x17FDC` | `BFD0` | `BFE5` |

(file offset = `0x14010 + cpu - $8000`.) The four null ids are not listed: they are a real hole in the game's
id space, not a script, and inventing rows for them would be the fabrication the contract forbids.

### 2.3 The register-write translation (what the decoder implements, and what it costs)

Each square-2 event's four bytes are `$4004 ctrl`, `$4005 sweep`, `$4006 period low`, `$4007 length/high`.
Each noise event's are `$400C ctrl`, `$400D unused`, `$400E period code`, `$400F length`. The landing
(`planSquare2Event`/`planNoiseEvent` in `nes_sfx.cpp`) is:

* **duration → note span.** The mini-driver is frame-clocked (no tempo divider), so one wait frame is one
  1/60.0988 s NES tick.
* **`$4004`/`$400C` → voice, volume, and the hardware envelope.**
  * bit 4 set (constant volume): the low nibble is the level (0–15); level 0 is the only silent state.
  * bit 4 clear: the APU's own decay envelope runs from 15 to 0, one step per `(low nibble + 1)` quarter-frames
    (240 Hz), i.e. silence after `15*(x+1)/4` frames (docs/35 §1.2). The landing writes level 15 at the
    note's tick and a level-0 event where the envelope would die, so the target's `0xA8`/`0xA9` expression
    reproduces the curve. In this image that state appears only in script `$20`, on 2–3 frame events where
    the envelope has barely moved (12 events of 201).
  * `$4004`'s duty (bits 6–7) selects the NES bank's pulse voice: 12.5% → `Pulse12`, 25% → `Pulse25`,
    50% → `Pulse50`, 75% → `Pulse75`.
* **`$4006/$4007` → MIDI key**: `key = round(69 + 12*log2(1789773 / (16*(period+1)) / 440))`, the 2A03's
  NTSC period law (docs/35 §1.1). A period of 0 is the `$4003` silent high byte (`~112 kHz`, inaudible) and
  is the scripts' written "rest": it lands as a `Rest` event. Period 0 accounts for 6 of the 201 events.
* **`$400E` → noise key.** The noise channel's note is the 0–15 white-noise period code, exactly the value
  the codec turns into `ProgramChange` + `NoiseOn`/`NoiseClock` (all 29 scripts use codes 0–15: bit 7 never
  set, so no periodic-noise row).
* **`$4005` → a glide.** 102 of the square events have the sweep enabled. The 2A03 sweep unit moves the period
  by `period >> sss` every `ppp+1` half-frames in the direction `nnn` selects (docs/35 §1.3); the landing
  replays that law over the event's frames and emits ONE `0xA4` glide whose semitone endpoint is
  `12*log2(startPeriod/endPeriod)`. AKAO's glide is linear in semitones while the APU's movement is
  geometric in period: **the endpoints are exact, the interior is the documented approximation** (the same
  one `nes_hub.cpp`'s `landSweepSlide` makes for FF3's `$F8`).
* **`$400F` length counter is not reproduced.** The scripts write it (mostly `$08` = length index 1, longer
  than any event in this image); every event ends by the next register write or by its channel's `$FF`, so the
  counter never cuts a note here. Recorded rather than silently claimed.

The independent walk that pins the counts is `scratch/nes/probe_ff2_sfx_counts.py` (it re-derives the table,
the streams and the translation from the ROM bytes without using the C++ code). It says the 29 scripts carry
**201 register events**:

| | count |
|---|---|
| sounding events → `Note` | 195 |
| written silent states (period 0) → `Rest` | 6 |
| square events with an enabled `$4005` sweep → `0xA4` glide | 98 |
| total event frames | 1,369 |

Per script note counts (pinned in the test for the whole corpus; script `$0C` is pinned end to end):

```
$00  2   $01  3   $02  4   $03  5   $04 10   $05  4   $06  3   $07  9   $08 10   $09 10
$0A  5   $0B  5   $0C  9   $0D  4   $0E  4   $0F  4   $10  3   $11  4   $13  4   $14  5
$15  5   $16 10   $17  8   $18  8   $19 10   $1C  4   $1D  5   $1F 20   $20 18
```

### 2.4 Why the sequences are on a doubled tick grid (the one surprising number)

An AKAO note byte carries its length as an index into `{192,96,48,24,12,6,3,32,16,8,4}` ticks (docs/10
§10.5), so **the shortest note the target format can write is 3 ticks**. On the music path's law (one NES tick
= two master ticks, tempo 150) a one-frame event is a 2-tick note — unwritable, and the model → AKAO codec
drops it (`ticksNotRepresentable`). The FF2 scripts have 1- and 5-frame waits and FF3's SFX streams are built
almost entirely from length code `F` = one NES tick, so on the music path's grid the very notes that make the
effects would vanish (measured on FF3 entry `$06`: without the grid it decodes to 0 notes).

The fix is exact, not a fudge: **the effect sequences are emitted on a doubled grid** — one NES tick = FOUR
master ticks — and the tempo is doubled (150 → 300 BPM), so a master tick lasts half as long and wall-clock
timing, every written duration and every pitch are unchanged. Every span is then a multiple of 4 ticks, and
`4*n` is representable for every `n` (verified against the delta table for all frame counts up to 399 and for
all sixteen FF3 length codes). Both the FF2 register scripts and the FF3 SFX path state this in the sequence's
diagnostics; the music path's law is untouched. It is the FF3 SFX path that needs it most: a one-NES-tick note
is otherwise unrepresentable, and those streams must not send `$E0` (docs/38 §1), so a `TempoBpm` event is
added at tick 0 before the grid is doubled. The FF2 register landing does the same on whichever track has
events first — which matters for script `$00`, the noise-only one: a sequence with no tempo event at all would
play at the player's default 120 BPM.

---

## 3. FF3 — 97 SFX table entries in bank $36, decoded by the music decoder

### 3.1 The table, read out of the ROM

`36:92C5` is a run of **97 words** (`ff3j.asm:31269` "pointers to sound effects"), followed immediately by the
headers it points at: `0x92C5 + 97*2 = 0x9387`, which is exactly where the disassembly's "sound effect 0"
header starts (`ff3j.asm:31285`). Each header is two words — square-2 stream, noise stream (`$FFFF` = absent)
— the format docs/38 §1 describes as "nearly identical to the music format, square 2 + noise only, fixed 150
BPM". The loader is `36/8BED: LDA $92C5,X` (X = 2 × the request byte).

* **97 rows**, all with a valid header.
* **95 unique headers**: ids `$00`, `$2E` and `$3A` all point at `$9387` (three game ids for one effect, listed
  three times because the engine's table lists it three times).
* Per row: **40 carry both channels, 24 only square 2, 33 only noise** (unique headers: 38 / 24 / 33).
* Header file offset = `0x6C010 + cpu - $8000` (bank `$36`'s `$8000` window, docs/38 §1). Entry `$00` header
  `$9387` = file `0x6D397`; entry `$60` header `$9A66` = file `0x6DA76`.

The table and the first entries, from the ROM:

```
36:92C5: 9387 939A 93A8 93C2 93CC 93DF 93EC 93FF   ; ids $00-$07
36:9387: 938B 9393                                 ; id $00 header: sq2 $938B, noise $9393
36:938B: F7 1F FF F8 BD F2 84 FF F5 1B FF C4 F0 10 FF 9E 93 FF   ; sq2 stream
36:9393: F5 1B FF ...                                              ; noise stream
```

### 3.2 Decode

Every entry is decoded by `decodeFf3Song` — the same walker the music path uses — with the two present
channels mapped to `Ff3Channel::Square2` and `Ff3Channel::Noise`, then landed by `ff3ToHub` and converted by
`nesToAkao`. The driver's own **volume and pitch envelope tables** (`36:9A7C`, `36:9EAB`) are decoded from the
same bank and supplied to the landing exactly as the music path supplies them, so a `$F5-$F7` envelope
selection shapes the effect (and its vibrato) instead of being carried and dropped. No ADSR fit is attached:
as on the music path, the FF3 noise envelope travels as expression writes inside the sequence, and the
articulation stays neutral.

**Pinned decode counts** (`tests/nes_sfx.cpp`): all 97 rows decode `ok`, 97/97 produce notes, **436 notes
total** (the music-parameters default — replace mode, no transpose, no high-note fan-out — as `NesRomSong`
carries them; the shell passes its own `NesTargetOptions`). 64 rows have a non-empty square-2 track and 73 a
non-empty noise track. Three entries are pinned individually: entry `$00` = 2 notes, entry `$06` = 12 notes,
entry `$60` = 6 notes. Entry `$06` is the grid's witness: it is made of six loop plays of two one-NES-tick
notes, and it decodes to **12 notes** only because of §2.4's doubled grid. `AKSEQ_NES_SFX_DEBUG=1` prints
every entry's count for a doubtful run.

### 3.3 What is not claimed

* **The table stores no names.** The ROM has ids, not titles, and the disassembly labels them only "sound
  effect N". The rows are therefore titled `Sound Effect 00`–`Sound Effect 96` (the engine's own id), never an
  invented game name.
* **The three alias ids** (`$00`/`$2E`/`$3A`) are listed separately because the engine's table lists them
  separately; they decode to the same bytes.
* **No FF3 SFX row is `verified = false`**: every one of the 97 decodes, and the test asserts a note reaches
  the target for each. The one approximation (the sweep/glide law above) is FF2-only; FF3's own `$F8` sweep
  handling is the music path's, unchanged.

---

## 4. Verification

**Measured 2026-10-22 in `build-verify` (a session tree deleted on 2026-10-25); re-run in `build-ui`:**
`cmake --build build-ui --parallel` then `ctest --test-dir build-ui -R nes_sfx --output-on-failure`.

```
. .\tools\devshell.ps1
cmake --build build-ui --parallel 8
ctest --test-dir build-ui -R nes_sfx --output-on-failure
```

Result on 2026-10-22 (build tree `build-verify`, MSVC 14.51, C++20): `nes_sfx` **passed**, 805 checks,
0 failures. The check pins, per engine: row counts, `NesSfxKind` counts, titles and file offsets, per-family
decode counts, the FF2 sweep/rest/note totals against an independent walk, the FF3 per-entry decode and
436-note total (plus entries `$00`/`$06`/`$60` individually and the three alias ids $00/$2E/$3A keeping their
own ids), the doubled-grid witness (every decoded effect carries its 300 BPM tempo event — including
noise-only script `$00`, which has no square-2 track to carry it), out-of-range errors, a non-FF image
returning no rows, and the music path still decoding a song from each of the three images. `--target nes_sfx`
compiles this round's two files with zero warnings.

**The check can fail for the right reasons** — what a deliberately broken build would do:
* drop the FF2 music-table rows → the row-count and title checks fail;
* decode an FF1 row into a fabricated sequence → "does not decode" fails;
* drop the sweep translation → the 98-glide total fails;
* keep the music path's 2-tick grid → the FF3 436-note total (and entry `$06`'s notes) fails;
* break a table base (e.g. read the FF2 track table at bank offset 0 instead of `$9E0D`) → the rows do not
  resolve and the decode checks fail.

The sibling music tests were run as the regression bar: `ctest --test-dir build-verify -R nes_` — all 17
passed (`nes_sfx` included; `snes_sfx` is another workstream's SKIP stub and does not belong to this round).

---

## 5. Sources

* **FF1** — Entroper/FF1Disassembly (Disch's US disassembly): `scratch/ff1dis/bank_0F.asm` (the SFX
  routines), `scratch/ff1dis/bank_0B.asm` (Chaos death), `scratch/ff1dis/bank_0D.asm` (the music engine, for
  the "no noise channel" fact); docs/36.
* **FF2** — Quantam, *Final Fantasy II (NES) Music Format* v1.0 (`scratch/quantam/ff2-nes-music-format.txt`,
  the track table); the bank-$05 mini-driver read out of the ROM with `tools/dis6502.py` (this round; the
  annotated walk above); docs/37.
* **FF3** — Quantam, *Final Fantasy III (NES) Sound Format* v1.0 (`scratch/quantam/ff3-nes-sound-format.txt`,
  §"Sound Effect Table", the 36:92C5 address); everything8215's FF3 disassembly (`scratch/quantam/ff3j.asm`,
  lines 31268–31300 the table, 31086–31192 the SFX update/init code); docs/38.
* **APU laws** — docs/35 (NTSC period law, sweep unit, hardware envelope, frame rate).
* **Model and target** — docs/39 (tick law and conversion), docs/40 (the hub commitment), docs/10 §10.5 (the
  AKAO delta table and the note cut).
* **This round's probes** (read-only, in `scratch/nes/`): `probe_ff2_sfx.py` … `probe_ff2_sfx7.py` (FF2 table,
  scripts and counts), `probe_ff2_sfx_counts.py` (the independent walk), `probe_ff3_sfx.py`,
  `probe_ff3_sfx2.py` (FF3 table, row census, entry `$06`), `probe_ff1_sfx.py` (FF1 routine signatures).
