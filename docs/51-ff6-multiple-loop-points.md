# FF6 multiple loop points — what `Dancing Mad` actually does, and what this project can do about it

**Status: research round 1, no product code changed.** This document answers the user's own
question, verbatim:

> *"Dancing Mad is a song where if you defeat certain levels of a boss, the song plays and loops
> but there's more song data after the loop. When a certain boss goes to the next phase, that first
> loop is ignored and then the song continues then has another loop setting. We must support this,
> but I do not know how we can. It must at the very least be documented if no other music Driver
> supports it."*

**The short answer, in three points.**

1. **The user's description is correct, and it is exactly one instruction:** `$FC CpuControlledJump`,
   whose jump condition is a bit in `dp $dd` that the **game CPU** sets. `Dancing Mad (part 1)`
   uses it **twice per track**. **And it is not an inference from the code: `116 The Phantom Train`
   is a ROM song that is four rests, a gate and a jump-back on four of its tracks, and a snapshot of
   it was frozen with all eight gate bits set (`dp $DD = $FF`) — §1.1.**
2. **No other driver in this project supports it, and none can.** Every AKAO driver here has
   per-track counted/nested loops; nothing in FF1–FF7, FF4, FF5 or the NES drivers selects a loop
   from game state. The nearest thing is FF4's `$F5 LoopBreak` (a volta, and FF5 has the same
   family of counted jumps), and that is decided by the *sequence*: its own count, nothing external.
3. **The honest state of the product:** this is a **known, already-scoped** limitation, not a new
   discovery. docs/11 §11.34–§11.42 records it, docs/11 §21.2 records the user reporting the same
   class of fault for another song in their own words, docs/11 §21.2 already names the fix
   (per-track loop windows in the player) and defers it, and the FF6 codec's own header names this
   document as the record of it. **The user's requirement is therefore met on the "must at the very
   least be documented" side and NOT on the "we must support this" side.** The app does at least
   *know*: the codec stops a track at the first `$FC` and flags it (`stoppedOnCpuJump`), so it does
   not pretend the song is complete (§6). See §7 for the decision and §8 for what "support" costs.

This document is the FF6 counterpart of
[49-ff6-snes-akao-reference.md](49-ff6-snes-akao-reference.md) §4 (the command table) and
[50-ff6-effects-specification.md](50-ff6-effects-specification.md) (the effects census). Every number
in §4 was read from the ROM and can be re-derived with the scripts named in §10.

---

## 1. The mechanism: `$FC` is a jump the sequence does not decide

The driver's handler, disassembled from the ROM (ROM `0x051C69` = ARAM `$1759`, one of the 60
handlers in the table at ARAM `$1881`; quoted in full in `scratch/ff6/lead/handlers_final.txt`,
and its operand fetch cross-checked against the driver disassembly in `scratch/ff6/C_driver.md`
§on `$05B5`):

```
1759  fd          mov y,a                 ; operand 1 (the destination LOW byte) -> Y
175A  3f c9 05    call !$05c9             ; operand 2 -> A and ALSO to dp $A2, the pointer advanced
175D  e4 8f       mov a $8f               ; $8f: the bitmap of voices this track owns
175F  24 dd       and a $dd               ; $dd: the gate bits, one per voice
1761  f0 0c       beq $176f               ; NOT SET -> skip the jump and return
1763  4e dd 00    tclr1 !$00dd            ; SET     -> CLEAR that voice's gate bit ...
1766  dd          mov a,y                 ; ... and write the new pc:
1767  eb a2       mov y $a2
1769  7a 00       addw $00                ;     pc = (operand1 | operand2<<8) + the relocation delta
176B  d4 02       mov dp,a $02            ;     low byte  -> dp $02+X
176D  db 03       mov dp+x,y $03          ;     high byte -> dp $03+X
176F  6f          ret
```

**Two details in that listing are load-bearing and easy to get wrong.** The per-track program
counter is **`dp $02+X`/`dp $03+X`**, with `X` the voice offset — that is what the operand fetcher at
`$05C9` advances (`mov a,($02+X) / inc $02+X / inc $03+X`) — so the last two instructions above are
`MOV $02+X,A` and `MOV $03+X,Y` in the driver's own idiom, not writes to `dp $02`/`dp $03`. And
`$A2` is not a voice index: it is the second operand byte, put there by `$05C9` (`mov $A2,a`), which
is why `mov y $a2` reloads the destination's *high* byte.

Read as behaviour:

| condition | what the track does |
|---|---|
| the voice's bit in `dp $dd` is **clear** | **skip the jump** — execution continues at the instruction after the 3-byte `$FC` |
| the voice's bit in `dp $dd` is **set** | **jump to the operand address, and clear the bit** |

**`dp $dd` is not the sequence's memory.** It is a zero-page cell in APU RAM that the game CPU
writes over the APU's I/O ports, and the driver image itself never initialises it — a scan of the
whole driver for any access to `dp $DD` finds **no write at all**, so the only thing that can be
putting bits in it is the CPU. That single fact is the whole reason this cannot be answered from
the sequence, and it is the sentence the user's question deserves:

> **`$FC`'s jump condition is a bit in `dp $dd` set by the game CPU. The sequence contains the
> *destination*, but not the *decision* — a decoder holding only the ROM cannot know which of the
> two continuations the cartridge would have taken, because the answer depends on the boss.**

**What sits beside it in the FF6 tail — and what it is not.** `$F9 IncCpuSharedCounter` and
`$FA ZeroCpuSharedCounter` maintain a counter at `dp $7B`:

```
1752  ab 7b       inc $7b        ; $F9 IncCpuSharedCounter
1754  6f          ret
1755  8f 00 7b    mov $00,#$7b   ; $FA ZeroCpuSharedCounter: dp $7B := 0
1758  6f          ret
```

Measured over the whole 6 KB driver image (`scratch/ff6/loops/trace_external_state.py`, output in
`scratch/ff6/loops/external_state_report.txt`):

| what | result |
|---|---|
| references to `dp $7B` anywhere in the driver image | **exactly two** — those two handlers |
| the driver **reading** `dp $7B` back | **never** — both references are writes |
| byte-scan hits for any `dp $DD` operand encoding in the driver image | 3, and the third is the `tclr1` inside `$FC` itself; the other two are mid-instruction false positives (see below) |
| **instructions that actually touch `dp $DD`, read out of a linear disassembly** | **two**: the `and a $dd` inside `$FC`, and the `mov a,$dd`/`mov y,$7b` pair in the port-push routine below |

**And the driver pushes both cells out of the APU's own ports.** A routine at ARAM `$029D`
(`scratch/ff6/lead/show_region.py ports=0x0282:40`):

```
029D  eb eb       mov y,$eb            ; <- second operand byte; see note below
029F  ad e5       cmp y,$e5
02A0  eb ad       mov y,$ad            ; <- second operand byte
02A2  e4 dd       mov a $dd            ; THE $FC GATE BITS
02A4  da f6       movw dp,ya $f6       ;   -> the APU output register pair $F6/$F7
02A6  eb 7b       mov y $7b            ; THE CPU-SHARED COUNTER
02A8  e8 00       mov a,#$00
02AA  da f4       movw dp,ya $f4       ;   -> the APU output register pair $F4/$F5
02AC  2f 03       bra $07c1
```

> **The two `mov y,$xx` lines above are this project's disassembler mis-splitting a branch
> target, and they are shown rather than hidden.** `0297  e3 86 14` is `bbs $86.3,$07be` — a
> 3-byte instruction — so `$029A` is a *branch destination*, not necessarily the next
> instruction; the bytes there are `eb 52` (`mov y,$52`), which the linear decode rendered as
> `mov y,$eb` + `ad e5`. **The two lines that matter — `mov a $dd` and `mov y $7b` — are
> unambiguous because `movw dp,ya $f6`/`$f4` follows each and pins the decode.** A reader
> re-deriving this should start the dump at `$029D` and treat `$029D`–`$02A1` as unknown.

**So `dp $7B` is a counter the music reports outward, and `$F9`/`$FA` change no control flow in
the driver at all.** `$FA ZeroCpuSharedCounter` is in the FF6 operand-length table but **occurs in
none of the 77 ROM songs** (`rom_song_table.json` `effect_totals`), so in practice the counter only
ever climbs. It is part of the same conversation as `$FC` — *"the music tells the game where it is;
the game tells the music which way to go"* — and **it is not itself a loop selector.**

> **The check that would have looked like proof, recorded so it is not run again.** A whole-ROM byte
> scan for the 65816 idiom `STA $2142` finds 22 sites, 17 of them inside ROM `0x05005E`–`0x0506AC`
> — which is **not 65816 code**; that window is FF6's compressed data, and those byte pairs are
> coincidences. The same trap bit this document twice: two of the three `dp $DD` byte-scan hits
> above are mid-instruction reads of a *different* instruction's operand. **A byte scan for an
> opcode is only evidence inside a region you already know is code, and only at an instruction
> boundary.** Both findings in this section survive that test because they are read from a linear
> disassembly, but the first drafts of them did not.

### 1.1 The live witness: only three of the 77 songs use `$FC`, and one snapshot has all eight gate bits set

This is the part that turns the mechanism from "the code says so" into "the cartridge did it"
(`scratch/ff6/loops/live_dp_values.py`, output in `live_dp_values.txt`; `phantom_train_check.py`).

**`$FC` occurs in exactly three of the 77 ROM songs**: `105 Battle Theme` (census count 8),
`116 The Phantom Train` (8), and `314a Dancing Mad (part 1)` (**census count 8 — but the song has
16 sites, because the census's linear walk stops at the first `$FC` of each track and so can never
see the second; `scratch/ff6/loops/count_fc_sites.py`**). `$F9` occurs in four — `208 Aria de Mezzo
Carattere`, `209c The Wedding Waltz-Duel (part 3)`, `3.15 Ending theme #2`, `315a Ending Theme
(part 1)` — and `$FA` occurs in **none**. So the mechanism is rare in this soundtrack, and
Dancing Mad is its largest user.

**And `dp $DD` is nonzero in exactly two of the 166 snapshots, which are the same file twice**
(`116 The Phantom Train.spc` and its `ff6-116` alias):

| snapshot | `dp $DD` | `dp $7B` | `dp $8F` |
|---|---|---|---|
| `116 The Phantom Train.spc` | **`$FF`** | `$00` | `$80` |
| `ff6-116.spc` | **`$FF`** | `$00` | `$80` |
| **all 164 others**, including `314a`/`314b`/`314c` and their aliases | `$00` | `$00` | `$80` |

`$FF` is **all eight gate bits set**, and the snapshot was frozen mid-play — i.e. **the game had
raised every one of that song's gates.** `$8F` is `$80` at the same moment, which is *not* an
accident: `$FC` masks the gate with `$8F` (`and a $dd` after `mov a $8f`), and this song's tracks
are laid out so that only one voice is active.

**`116 The Phantom Train` is the cleanest possible fixture for this mechanism, and its first three
tracks are three instructions each.** Disassembled from its own header, ROM `0x08EA4A`, window
`0x080000` (`W + D − 0x24 == H` holds; `scratch/ff6/loops/phantom_train_bytes.py`):

```
header ROM 0x08EA4A   D=$EA6E  E=$EFA6   track region ROM 0x08EA6E .. 0x08EFA6

track 0  ROM 0x08EA6E   F2 32        EchoVolume $32
                        ROM 0x08EA70   B9 B9 B9 B9              four rests (note13, dur index 3)
                        ROM 0x08EA74   FC 7A EA   $FC  -> taken: ROM 0x08EA7A
                        ROM 0x08EA77   F6 73 EA   $F6  -> ROM 0x08EA73   <- back to the last rest
                        ROM 0x08EA7A   C4 3C      Volume $3C           <- the taken path continues here
track 1  ROM 0x08EB10   B9 B9 B9 B9              four rests
                        ROM 0x08EB14   FC 1A EB   $FC  -> taken: ROM 0x08EB1A
                        ROM 0x08EB17   F6 13 EB   $F6  -> ROM 0x08EB13   <- back to the last rest
                        ROM 0x08EB1A   C4 3C      Volume $3C
track 2  ROM 0x08EBAD   B9 B9 B9 B9              four rests
                        ROM 0x08EBB1   FC B7 EB   $FC  -> taken: ROM 0x08EBB7
                        ROM 0x08EBB4   F6 B0 EB   $F6  -> ROM 0x08EBB0   <- back to the last rest
                        ROM 0x08EBB7   C4 3C      Volume $3C
track 3  ROM 0x08EC3B   B9 B9 B9 B9              four rests
                        ROM 0x08EC3F   FC 45 EC   $FC  -> taken: ROM 0x08EC45
                        ROM 0x08EC42   F6 3E EC   $F6  -> ROM 0x08EC3E   <- back to the last rest
                        ROM 0x08EC45   C4 3C      Volume $3C
tracks 4-7              no `$FC`: Tempo/Echo/ProgramChange setup, then notes
```

So tracks 0–3 are, in full: **four rests, a gate, and a `$Goto` back into the rests.** While the
gate bit is clear the track loops every four rests (4 × 72 = 288 ticks); **when the game sets the
bit, the track leaves the loop and starts playing that track's real music** — Volume, ProgramChange,
Pan, and then notes. **And the snapshot preserved the state in which the game had done exactly
that**, which is why `dp $DD` reads `$FF` in it. The user's description of the mechanism is not an
interpretation of the code: **it is what this fixture looks like when it is caught in the act.**

Note also that this is the *simplest* form of the pattern, with no `$E2`/`$E3` at all — **so the
"multiple loop points" the user described do not require counted loops, and the counted machinery
is not what `$FC` is about.** `$FC` selects between two *pieces of music*, not between two passes
of one.

**The `Dancing Mad` snapshots, by contrast, all have `dp $DD = $00`.** That is a real limitation of
the evidence and it is stated rather than glossed: **every available snapshot of `314a`/`314b`/
`314c` was taken with the gate bits clear**, so the second region's live playback cannot be shown
from a snapshot. What *is* established for Dancing Mad is the ROM-side structure (§4) plus the
live proof of the mechanism from `116`. Closing the remaining gap needs the game's own code or a
trace — §9 Q-1.

**And `dp $7B` is `$00` in every snapshot, including the two that carry `$F9`.** So no fixture in
this tree shows the shared counter in use, and this document makes **no** claim about what the game
does with it beyond that the driver pushes it out of a port. The gate bits, not the counter, are the
measured mechanism.

---

## 2. What `Dancing Mad` is, as a fixture

`scratch/ff6/rom_song_table.json` (task-5's census, 77 ROM songs) and
[49-ff6-snes-akao-reference.md](49-ff6-snes-akao-reference.md) §11:

| field | value | where it comes from |
|---|---|---|
| ROM | `FF6SNES/Final Fantasy VI (Japan).sfc`, 3,145,728 B | sha256 `7187333502021addc80ce27d5b0b4316dcac9318871e1c3ed5ed474b10177b65` |
| header offset | **ROM `0x095559`** | JSON `songs[].rom_header`; `W + D − 0x24 == H` holds |
| `D` / `E` | `$557D` / `$62C9` | ROM `0x095559`/`0x09555B` (little-endian `u16`) |
| window | `0x090000` | `S − D = 0x08FFDC` in the snapshot oracle |
| track region | ROM `0x09557D`, end ROM `0x0962C9` (exclusive) | `W + D`, `W + D + (E − D)` |
| tracks | **8, all non-NULL** | ROM `0x09555D`..`0x09556C` |
| snapshots resolving to it | `314a`, `314b`, `314c` (`/` their `ff6-` aliases) | **three snapshots of ONE sequence, not three songs** |

**The three "parts" of Dancing Mad are the same ROM sequence.** `314a`, `314b` and `314c` all land
on header `0x095559`. They differ in what the *snapshot* froze mid-play — i.e. in which phase of the
boss fight the dump was taken — not in the music data. A fourth file, `999 Dancing Mad (Full)`, has
the same track region with a longer end (`$62E9` vs `$62C9`). **`314d` and `314e` are different
songs**: headers `0x09B9BB` and `0x09AEA1`. So "Dancing Mad has five parts" is a property of the
soundtrack's track listing, not of the ROM.

**And this is why the census could not decode it.** `116 The Phantom Train`, `314a`, `105 Battle
Theme` and `315b` are the four songs whose tracks do not all reach a terminator, and `314a` is the
extreme case: **0 of 8 tracks decoded**, because `scratch/ff6/E/census.py` treats `$FC` as a wall
(`if op == 0xFC: why = "cpu jump"; break`). Every per-song number the census reports for `314a`
— `notes 356`, `max_ticks 2688`, `tracks_decoded 0` — is therefore a **lower bound measured on the
prefix before the first gate**, not a description of the song. `max_ticks 2688` is precisely where
the first `$FC` sits.

---

## 3. How the measurement was made

`scratch/ff6/loops/` (new this round; `README.md` there names the canonical outputs and the three
superseded passes):

| script | what it does |
|---|---|
| `walk_dancing_mad.py`, `explore_dancing_mad.py`, `loop_structure.py`, `sites_firstvisit.py` | **the four abandoned passes, kept for the record** — they enumerate *execution* states, so the tick (which multiplies through nested counted loops and steers nothing) blows the state space up; `loop_structure.py` was the first to collapse states to `(pc, stack)` and is the direct ancestor of the canonical script |
| `dm_loop_structure.py` | **the definitive pass**: a priority-queue simulation over states `(pc, loop-stack)`, ordered by tick, so each site is reported once at the *earliest* tick it is reached, with loop bodies replayed exactly as the driver replays them |
| `dm_execution_listing.py` | one full execution listing per track per `$FC` decision: every instruction, its tick, its loop depth, and every jump |
| `dm_fc_sites.py`, `dm_jump_sites.py`, `dm_summary.py`, `dm_final_numbers.py`, `count_fc_sites.py` | the tables in §4, generated rather than transcribed |
| `trace_external_state.py`, `apu_io_traffic.py` | §1's measurements of `dp $7B`, `dp $DD` and the APU ports |
| `dm_nesting.py` | the loop nesting reached, per track |
| `live_dp_values.py`, `phantom_train_check.py`, `phantom_train_bytes.py`, `phantom_train_tracks.py` | §1.1's live `dp $DD`/`dp $7B`/`dp $8F` values from all 166 snapshots, and the byte-exact `116 The Phantom Train` listing |
| `verify_doc_claims.py` | re-checks every claim this document makes about `rom_song_table.json` |

Inputs, all read from the ROM and never transcribed: the operand-length table at ROM `0x051E09`
(60 bytes, `$C4` at index 0); the note-duration ladder at ROM `0x051CE1` (14 bytes, divisor 14 —
[49-ff6-snes-akao-reference.md](49-ff6-snes-akao-reference.md) §2.2 and §5); the header at ROM
`0x095559`; and the handler semantics above.

**One method note, because it decides what "both directions" means here.** The tracks are **not**
eight disjoint byte ranges. They start at eight separate pointers, individual `$FC` sites are
**not** shared (each of the 16 belongs to exactly one track, `count_fc_sites.py`), but the `$F6`
destinations are: track 0's `$F6` at ROM `0x09562D` is a `Goto` back into its own intro region, and
track 5's `$F6` at ROM `0x095943` jumps to ROM `0x09587D`, which is *its own* track start — so the
same bytes are walked by more than one track's path and a site's tick depends on which entry point
reached it. **The correct model is therefore a graph with eight entry points, and the tables below
say which track reaches which site rather than pretending each track owns a disjoint byte range.**

**A caveat that is part of the result.** The driver's loop stack is four deep
(`inc $26+x` … `mov a,#$04` at ARAM `$16C5`), and this simulation stops pushing at depth 4. Every
`$E3` that then fires with an empty stack is reported as `LoopEnd unbalanced` — those are artefacts
of the cap, not defects in the music. They appear only in region C. What the cap **does** establish
is the number that matters: **the deepest nest actually taken in this song is `depth 3`, i.e. a
4-deep nest, and the driver's stack is exactly 4 deep** (`dm_nesting.py`). Tracks 0, 1, 2 and 5 use
the full four levels.

---

## 4. Measured: `Dancing Mad (part 1)`, ROM `0x095559`

All offsets are ROM file offsets. "rel" is the byte distance from that track's own pointer, so it is
the position a track-relative view would use. "tick" is the format's own tick at PPQN 48, computed
over the earliest reachable path.

### 4.1 The gate — two `$FC` per track, 16 in the sequence

| track | ptr | head `$FC` ROM | rel | tick | operand dest | dest ROM | second `$FC` ROM | rel | tick | dest ROM |
|---|---|---|---|---|---|---|---|---|---|---|
| 0 | `$557D` | **0x0955C2** | 69 | 2688 | `$5A06` | **0x095A06** | 0x095B19 | 1436 | 6816 | 0x095DFF |
| 1 | `$5630` | **0x095664** | 52 | 2688 | `$5B1F` | **0x095B1F** | 0x095B95 | 1381 | 6816 | 0x09605A |
| 2 | `$56C9` | **0x0956F9** | 48 | 2688 | `$5B9B` | **0x095B9B** | 0x095C35 | 1388 | 6720 | 0x096103 |
| 3 | `$5791` | **0x0957C6** | 53 | 2688 | `$5C3B` | **0x095C3B** | 0x095CB2 | 1313 | 8928 | 0x09614B |
| 4 | `$5817` | **0x095836** | 31 | 2688 | `$5CB8` | **0x095CB8** | 0x095D05 | 1262 | 8544 | 0x0961E8 |
| 5 | `$587A` | **0x0958D7** | 93 | **1824** | `$5D0B` | **0x095D0B** | 0x095D69 | 1263 | 6522 | 0x09622A |
| 6 | `$5946` | **0x095969** | 35 | 2688 | `$5D6F` | **0x095D6F** | 0x095D9B | 1109 | 9120 | **0x0962C7** |
| 7 | `$598C` | **0x0959D8** | 76 | 2688 | `$5DA1` | **0x095DA1** | 0x095DF9 | 1133 | 8928 | **0x0962C8** |

Three things are worth reading off that table:

* **Seven of the eight head gates sit at tick 2688** and the eighth (track 5, the bass/organ figure)
  at 1824. **All eight are the same musical event** — the end of the opening section.
* **The head gate's destination is a different ROM offset for every track**, and each one begins
  with that track's new instrument, pan and echo state (`c4 78 dc 26 c6 46 d5 …` = Volume 78,
  ProgramChange 26, Pan 46, EchoOff). The gate is not a shared jump; it is eight per-track re-entry
  points into the *next* region of the same music.
* **Track 6 and track 7's second gate jumps straight to `$EB End`** (ROM `0x0962C7` / `0x0962C8`,
  bytes `eb eb 02 01 ef`). Those two tracks end when the second gate's bit is set. Every other track
  continues into more music.

### 4.2 Where the first loop closes

The cycle that repeats while the head gate's bit is **clear** is: opening section → refrain →
`$F6 Goto` back to the refrain. Per track (`dm_final_numbers.py` output, verified against the
execution listing):

| track | `$E2` ROM | rel | tick | count | `$E3` ROM | rel | tick | `$F5` ROM | rel | tick | `$F6` ROM | rel | tick |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 0 | 0x0955E7 | 106 | 4038 | `$01` | 0x0955FF | 130 | 4230 | 0x095601 | 132 | 4230 | **0x09562D** | 176 | **4998** |
| 1 | 0x095682 | 82 | 4038 | `$01` | 0x095696 | 102 | 4086 | 0x0956AC | 124 | 4230 | **0x0956C6** | 150 | **4638** |
| 2 | 0x09570C | 67 | 4038 | `$01` | 0x095722 | 89 | 4422 | 0x095723 | 90 | 4422 | **0x09578E** | 197 | **4806** |
| 3 | 0x0957FE | 109 | 4038 | `$01` | 0x09580C | 123 | 4422 | 0x09580D | 124 | 4422 | **0x095814** | 131 | **4806** |
| 4 | 0x09585A | 67 | 4038 | `$01` | 0x095867 | 80 | 4422 | 0x095868 | 81 | 4422 | **0x095877** | 96 | **4806** |
| 5 | 0x09587D | **3** | **0** | `$07` | 0x0958C3 | 73 | 96 | 0x095922 | 168 | 3354 | **0x095943** | 201 | **3870** |
| 6 | 0x095974 | 46 | 4038 | `$01` | 0x09597F | 57 | 4422 | 0x095980 | 58 | 4422 | **0x095989** | 67 | **4806** |
| 7 | 0x0959E3 | 87 | 4038 | `$01` | 0x0959EB | 95 | 4422 | 0x0959EC | 96 | 4422 | **0x095A03** | 119 | **4806** |

**The first loop of `Dancing Mad` closes at the `$F6 Goto` — ROM `0x09562D` on track 0, tick 4998
— and its most literal closure is the `$F5 LoopBreak` at ROM `0x095601`, tick 4230.** Stated the
way the user put it: *the song plays, and loops* — that is this `$F6` going back to
ROM `0x09558C`, which is the refrain, so the last 960 ticks repeat while the first 4038 do not.

Note the shape of the gates in that region, because it is the format working exactly as designed:

* the `$F5` volta at track 0, ROM `0x095601`, count `$02`, dest `$562D` — **`$562D` is the address
  of the `$F6` that closes the cycle.** So the volta's "last pass" *is* the exit, and the exit is a
  `$F6` back to the refrain: on the first pass the music plays the variant ending and loops; the
  rest of the time it plays the plain ending.
* two nested counted loops around it (`$E2 $01` at ROM `0x0955E7`, then `$E2 $03` at `0x0955E9`
  with `$E3` at `0x0955FF`), which is why the refrain's inner figure is heard three times per pass.
* and **the cycle length is only 4998 ticks in the fall-through case**: the execution listing shows
  the `$FC` re-visited at ticks 2688, 7686, 12684, 17682, 22680 — a period of 4998, with the gate
  itself recurring because the jump at ROM `0x09562D` lands *before* it.

### 4.3 Where the second loop begins

When the head gate's bit **is set**, the track jumps to its per-track destination in §4.1 and enters
a **new** loop region:

| track | gate dest ROM | first `$E2` after it | rel | count | deepest nesting in this song | what the region contains |
|---|---|---|---|---|---|---|
| 0 | 0x095A06 | 0x095A19 | 1180 | `$03` | 4 deep | organ/choir figure, then the `$FC` at `0x095B19` |
| 1 | 0x095B1F | 0x095B28 | 1272 | `$03` | 4 deep | strings, 3-deep counted nest, then `0x095B95` |
| 2 | 0x095B9B | 0x095BA2 | 1241 | `$03` | 4 deep | melody, then `0x095C35` |
| 3 | 0x095C3B | 0x095C48 | 1207 | `$01` | **3 deep** | then `0x095CB2` |
| 4 | 0x095CB8 | 0x095CC7 | 1200 | `$01` | **3 deep** | then `0x095D05` |
| 5 | 0x095D0B | 0x095D1F | 1189 | `$07` | 4 deep | the densest region: `$E2` counts up to `$0F` |
| 6 | 0x095D6F | 0x095D7E | 1080 | `$01` | **3 deep** | then `0x095D9B` |
| 7 | 0x095DA1 | 0x095DAE | 1058 | `$01` | **3 deep** | then `0x095DF9` |

So **the second loop begins at the gate's destination, ROM `0x095A06` on track 0 and one per-track
address for the others, and it is a different piece of music with its own counted loops.** The
`$E2` counts inside it go up to `$0F` (15 passes) on track 5, so this region repeats far more
densely than the intro. And **it contains a second gate**: the `$FC` at ROM `0x095B19` (track 0,
tick 6816) either jumps out to ROM `0x095DFF` or falls through to the `$F6 Goto` at ROM `0x095B1C`
that returns to the second region's own start. **That is the user's "another loop setting", and it
is the same instruction doing the same job one level further in.**

### 4.4 The whole form, as measured

```
            track 0,  ROM 0x095559,  track region 0x09557D .. 0x0962C9
            tick 0
              |
              |   OPENING SECTION            (2688 ticks)
              |
   ROM 0x0955C2  $FC  CpuControlledJump          <-- FIRST GATE, tick 2688
              |                    \
   bit CLEAR  |                     \  bit SET
              v                      v
   ROM 0x0955C5  fall through        ROM 0x095A06  second region
              |                      |   own $E2/$E3 loops, counts up to $0F
   ROM 0x0955E7  $E2 $01              |
   ROM 0x0955E9  $E2 $03              |   (track 0 reaches tick 7584)
   ROM 0x0955FF  $E3      x3          |
   ROM 0x095601  $F5 $02,$562D        ROM 0x095B19  $FC  CpuControlledJump   <-- SECOND GATE
   ROM 0x09562C  $E3                  |                    \
   ROM 0x09562D  $F6 $558C  <--+      |   bit CLEAR         \  bit SET
              |                 |     v                      v
              |  refrain loops  |  ROM 0x095B1C  $F6 back   ROM 0x095DFF  later region,
              |  (960 ticks)    |  into this region         |   then the tail
              +-----------------+                           v
                                                       tracks 6 and 7: $EB End
                                                       other tracks: more music, to 0x0962C9
```

**The first loop closes at the `$F6` at ROM `0x09562D` (tick 4998 on track 0). The second begins at
the gate destination, ROM `0x095A06` (tick 2688).** Everything between the two is the music the user
is describing as "there's more song data after the loop".

### 4.5 Everything else the census could not see

For the record, since the census stopped at the first gate: `Dancing Mad (part 1)` contains
**16 `$FC` sites — exactly two per track, and each site belongs to exactly one track**
(`scratch/ff6/loops/count_fc_sites.py`) — where the census's linear walk reports **8**, one per
track, because it stops at the first. `$E2` counts run from `$01` to `$0F`; and the sequence
contains **no `$F9` or `$FA` at all** — the shared counter is maintained by other songs, not by this
one (`rom_song_table.json`: `Dancing Mad`'s command histogram has no
`IncCpuCounter`/`ZeroCpuCounter` row, and across the whole 77-song table `$FA` occurs in **none**
and `$F9` in four). **So the user's recollection of the mechanism is right, and the counter is a
separate, adjacent feature: the loop selection in this song runs on `$FC` alone.**

---

## 5. The user's question answered directly: does any other driver here do it?

**No. Not one.** This is the researched answer and it is a negative result, so it is stated with what
each driver *does* have:

| driver | loop mechanism | can it select a loop by external state? | where |
|---|---|---|---|
| **FF6 — AKAO SNES V4** | `$E2 LoopStart count` / `$E3 LoopEnd`, nested 4 deep **per track**; `$F5 LoopBreak` (a counted volta); `$F6 Goto`; **`$FC CpuControlledJump`** | **yes — `$FC`, and only `$FC`** | [49](49-ff6-snes-akao-reference.md) §4, this document §1 |
| **FF5 — AKAO SNES V3** | counted loops: the census reconciles the event stream against **`$F1` "loop end" (1,352 occurrences in 56 songs)** and counts **284 → 395 loop-backs**; FF5's `$F5` is **EchoVolume** (0 occurrences in any song) and `$F6` is EchoVolumeFade, so its loop-backs are counted jumps of the FF4 shape | **no** | [44-ff5-snes-akao-reference.md](44-ff5-snes-akao-reference.md) §5.4 |
| **FF4 — AKAO SNES V1** | `E0 count` / `F0`, and **`F5 LoopBreak`** = `u8 count, u16 dest`, "jump once the count is reached" — the **same shape** FF5's `$F9`/`$FA` jump family has, and FF5's census footer says so: *"this matches docs/24's FF4 record (`F5 count,dest`)"* | **no — sequence-driven** | [24-ff4-snes-akao-reference.md](24-ff4-snes-akao-reference.md) §2.1; [44](44-ff5-snes-akao-reference.md) §5.4 |
| **FF7 / PSX AKAO** | `0xC8 LoopStart` / `0xC9 LoopUntil count`, nesting 4 deep per track, plus `0xF0 LoopBranch` and `0xF1 LoopBreak` (both conditional on the loop counter) | **no** | [11-open-work.md](11-open-work.md) §12.9.1, §12.10, §12.11 |
| **FF1/FF2/FF3 — NES** | per-channel endless cycles (`$FE addr` = loops forever), decoded into `0xC9` loops at import | **no** | [39-ff-nes-to-akao-conversion.md](39-ff-nes-to-akao-conversion.md) §6.3 |
| **this project's own model** | `akseq::edit::loopRegions` = one region per `LoopStart`/`LoopUntil` pair, per track, 4 deep | **no — and it has no way to express it** | `core/include/akseq/edit/loop_regions.h` |

**And the reason is structural, not a gap in our reading of the other games.** A loop *selector*
needs something the sequence cannot contain:

* a **counted** loop (`$E2`/`$E3`, `0xC8`/`0xC9`) is decided inside the track's own stream;
* a **volta** (`$F5 LoopBreak` in FF4 and FF6) is decided by that command's own operand count —
  **but "which pass am I on" is still something the sequence knows**;
* **`$FC` is decided by a write that never appears in the sequence at all.** The destination is
  there; the *condition* is in `dp $dd`, and `dp $dd` is written by the game.

That is why "the nearest thing is FF4's `$F5 LoopBreak`, and even that is sequence-driven" is the
right summary, and it is what the user's own formulation already suspected — they asked for it to be
documented *"if no other music Driver supports it"*, and the answer is that no other driver here
supports it **because the format step that makes it possible arrived with FF6**. `$FC` is part of
the FF6 tail: the FF6-vs-RS2-vs-LAL discriminator in
[49-ff6-snes-akao-reference.md](49-ff6-snes-akao-reference.md) §4 is exactly `$FC`'s operand width
(2/0/2), i.e. `$FC` is one of the commands that marks this driver as FF6's.

**And the reference implementation's answer is worse than "no", it is "wrong".** VGMTrans does model
`$FC` — as `EVENT_CPU_CONTROLED_JUMP`, "FF6-only" — but its condition is a hard-coded flag
(`scratch/ff6/B_vgmtrans_v4.md` §3.15, quoting `AkaoSnesSeq.cpp:1417-1423`):

```cpp
if (jumpActivatedByMainCpu) {
  curOffset = dest;
  if (parentSeq->version == AKAOSNES_V3 ||
      (parentSeq->version == AKAOSNES_V4 && parentSeq->minorVersion == AKAOSNES_V4_FF6))
    jumpActivatedByMainCpu = false;
}
```

`jumpActivatedByMainCpu` is initialised `true` "for convenience", with the source's own comment
*"it should be false in the actual driver"*. So VGMTrans **takes the first `$FC` of a track and
treats every later one as a no-op**, and `$F9`/`$FA` are `addUnknown` — **"the CPU-shared counter
protocol" is listed in that document's §8.4 as something VGMTrans does not implement at all.** The
practical consequence for `Dancing Mad` is exact: VGMTrans would follow the head gate and **never**
take the second one, i.e. it would produce one of the two loop structures and drop the other — the
same failure mode this document's §7 forbids in this product.

**So the honest bottom line for the user's question:** no driver in this project supports a loop
selected by external state, no reference implementation parses it correctly either, and the mechanism
is real — rare (**three of the 77 FF6 ROM songs**, §1.1) and documented here rather than supported.

---

## 6. Why the app cannot show it today — the known limitation, quoted

This is **not** a defect discovered by this round. It is recorded in three places already, and the
user reported its audible symptom themselves.

**The model** (`core/include/akseq/edit/loop_regions.h`, its own header comment):

> *"AKAO's LoopStart (0xC8) .. LoopUntil (0xC9, count) repeats its body `count` times, PER TRACK,
> and the regions NEST - the reference keeps a four-deep stack. Playback unrolls them into a linear
> timeline; an EDITOR must not… **one region per pair**, with the repeat count that belongs in the
> corner of its block."*

So the editor already holds **per track, per region, nested** loop information — and only for
`LoopStart`/`LoopUntil` pairs on the same track.

**The player flattens it to one window.** `core/src/play/player.cpp`:

* `loopStartTick_` is the **minimum** over all looping tracks of the first event at or after each
  track's `loopPoint` (the `std::optional<std::int32_t> start` / `std::min(*start, e.tick)` block,
  lines 468–493), and `loopEndTick_ = std::max(end, maxTick)` — the loop runs **from the earliest
  loop point to the end of the sequence** (lines 497–520).
* the render then wraps **one** frame range: `framesRendered_ -= loopEndFrame_ - loopStartFrame_`
  under `if (loopEnabled_ && loopEndFrame_ > loopStartFrame_ && …)` at lines 2635–2637.

**The consequence, in the user's own words, for a different song** —
[11-open-work.md](11-open-work.md) §21.2:

> *"FF2 Chocobo has a problem with the sequence looping in track 2 and 3. Is it misinterpreting a
> loop number in the mml? in our MML it only shows a ]1 so it only loops once, but I imagine the NES
> version does loop more than once."*

and the finding:

> *"the decoding is right, and the defect is one window for all tracks. … The player takes ONE
> song-level window — `min(loopPoint)` to the end of the sequence … and wraps the whole render at
> it, so tracks 1 and 2 hold their 24/36-tick cycle once per 270-tick window instead of running at
> their own rate."*

with the fix **named and deferred**, in the same section:

> *"**The fix is per-track loop windows in the player** (and, for export, a per-track infinite
> encoding such as an `0xEE` back-edge). That is not a one-line change: the render wraps a single
> frame range today, and the timeline/cue model is built for one loop. It needs its own round with
> rendered-audio verification, which is why it is written down here rather than rushed into this
> one."*

(The line numbers that section quotes, `player.cpp:457-511` and `player.cpp:2445-2447`, have drifted
since — the corresponding code is at lines 468–520 and 2635–2637 today. The *finding* is unchanged.)

**So the chain of reasoning is already in the repository, and this document adds the FF6 end of it:**

1. the player has **one** loop window, and it takes the **minimum** loop point;
2. `Dancing Mad` has **eight** per-track loop points, at **eight different ROM offsets**, and
   `min()` of them is whichever track loops earliest;
3. therefore, for any song whose tracks loop at *different* points, the app loops the whole sequence
   at the earliest track's loop point **and silently discards everything the other tracks wanted
   after it** — which is exactly the behaviour the user described as the thing they do *not* want:
   **"Do NOT silently pick one loop and drop the rest."**
4. and on top of that, **neither loop it can presently express is the one the game selects**,
   because the selection is a `$FC` gate the model has no representation for. For `Dancing Mad` the
   decoder does not even reach a loop point: it stops at the head gate on the first `$FC`, so the
   song as the app can see it is **the opening 2688 ticks and nothing else**.
5. **the `min()`-window consequence is not hypothetical in this repository, only in this song**:
   docs/11 §21.2 measured it on FF2's Chocobo, where the user heard it. `Dancing Mad` is a second,
   independent case of the same flattening, with eight loop points instead of three.

**An FF6 decoder now exists in this tree, and it already stops at the gate and says so.** It is
**untracked** in git as this document is written (`core/include/akseq/codec/snes/akao_snes_v4.h`,
`core/src/codec/snes/akao_snes_v4.cpp` — written by the FF6 implementation round, not by this one),
so read it in the working tree rather than in `HEAD`. Three facts about it matter here, and the
third is the point:

* **It stops at the first `$FC` and records why.** `akao_snes_v4.cpp` case `0xFC` sets
  `track.end = Ff6TrackEnd::CpuJump`, `track.stoppedOnCpuJump = true`, and adds the diagnostic
  *"stopped at an `$FC` CpuControlledJump … the destination is written by the game CPU, so this
  track's music after this point is NOT in the sequence"*. `Ff6TrackEnd::CpuJump` is documented in
  the header as *"`$FC`, whose destination the GAME writes: the walk STOPPED rather than guess"*.
* **Its header already names this document** — *"the music this track plays after that point is not
  in the sequence (docs/51)"* — so this file is now the target the codec points at. That is the
  strongest reason its numbers have to be right.
* **So for `Dancing Mad` the app's behaviour would be: import the opening section, mark all eight
  tracks truncated, and report it.** That is **honest and it is not support** — the user asked for
  the phase change to be playable, and it is not. But it satisfies the hard requirement in §7 that
  the app must not silently present this song as one song with one loop: a truncated track is
  flagged, counted in `Ff6ConvertCensus::stoppedOnCpuJump`, and carries a diagnostic.

**One correction to the codec's comment, measured here.** `akao_snes_v4.cpp`'s `$FC` case says the
operand *"is a slot selector, not an address the sequence contains"*. **The operand IS a 16-bit
address in the song's own address space** — §1 shows the driver doing `movw ya $98 / addw $00` to it,
exactly as `$F6 Goto` does — and every one of `Dancing Mad`'s 16 `$FC` destinations lands on a valid
V4 command stream (ROM `0x095A06` onwards; the disassembly is in §4.1 and
`scratch/ff6/loops/dm_jump_sites.txt`). What is *not* in the sequence is **which way the CPU
decided**, which is the codec comment's real and correct point. The distinction matters, because
"the destination is unknown" would mean the decoder cannot even name the second loop — and it can:
the second loop begins at ROM `0x095A06` on track 0 and at one measurable address per track
(§4.1). What it cannot know is whether the game chose it.

**What is still missing, and it is the part the user asked for.** Nothing in this round checked
whether `stoppedOnCpuJump` reaches a **user-visible surface** — a song-info line, the arrangement's
track rows, or the modal — as opposed to a codec diagnostic. That check was not run, so this
document does not claim it. **It is the smallest remaining action item from this round**, and it is
the difference between "the app knows" and "the app says".

---

## 7. Decision

**Chosen: (a) document it fully — plus an explicit, enforced statement in the product, and a
carried-forward requirement on the import round. (b) and (c) are NOT done in this round and this
document does not claim them.**

In the terms the work was put in:

| option | chosen? | why |
|---|---|---|
| **(a) document it fully** | **YES — this document** | the user's own floor: *"It must at the very least be documented if no other music Driver supports it."* That floor is now met, with every offset read from the ROM. |
| **(b) import all the music and expose the loops as SELECTABLE regions** | **NO, in this round** | the shape is right and it is now a stated requirement (§8), but it cannot be done honestly on `Dancing Mad` here: the decoder that exists stops every track at the head gate, so there is no second region in the model to expose, and building the UI for music nobody has decoded would be claiming support that cannot be demonstrated on the song itself — which the work explicitly forbids. **The prerequisite is an `$FC`-aware walk (this document's §3 method), and that belongs to the FF6 import round.** |
| **(c) per-track loop windows in the player** | **NO, in this round** | already scoped by [11-open-work.md](11-open-work.md) §21.2 as "its own round with rendered-audio verification", because the timeline/cue model is built for one loop. It is a real fix to a real, user-reported defect, and it is **independent of FF6**: FF2's Chocobo needs it today. Nothing in this round touched `core/src/**`, `core/include/**` or `ui/**`, by design. |
| **(c) per-track loop windows in the player** | **NO, in this round** | already scoped by [11-open-work.md](11-open-work.md) §21.2 as "its own round with rendered-audio verification", because the timeline/cue model is built for one loop. It is a real fix to a real, user-reported defect, and it is **independent of FF6**: FF2's Chocobo needs it today. Nothing in this round touched `core/src/**`, `core/include/**` or `ui/**`, by design. |

**And the one product-side requirement that IS binding from this document:**

> **The app must never present a `Dancing Mad` import as one song with one loop.** If and when the
> FF6 importer lands, this song's eight per-track loops and two `$FC` gates must surface as
> **more than one region**, named, with the CPU-selected ones marked as *selectable by game state
> and not decidable from the file*. If the app can only express one loop, it must **say that the
> others exist** — in the song info, not in a log. The user's words: *"Do NOT silently pick one loop
> and drop the rest."*

**What was deliberately NOT written into the product:** no representation for `$FC` was invented in
the model. The codec already carries the two facts that matter — that a track stopped at a gate, and
at which ROM address — and adding a *region* type for "a loop that external state selects" before
anything walks past the gate would be a data structure with no producer (see
[11-open-work.md](11-open-work.md) §22.1 for the last time that shape cost this project). The
requirement is recorded here and in the handoff prompt instead.

---

## 8. What supporting it would actually cost

Not an estimate from the outside — each line names the artefact that has to change and the evidence
that would prove it.

**Step 1 — expose per-track loop windows in the player.** This is
[11-open-work.md](11-open-work.md) §21.2's deferred fix. It needs the render to wrap per track
instead of once (`core/src/play/player.cpp` lines 2635–2637 today), which means the cue timeline has
to carry a track identity per cue for the wrap to select on. Verifiable without FF6: **FF2 Chocobo
is the fixture**, and §21.2 already measured the numbers the check has to reproduce (channel cycles
270/24/36 ticks; §21.3's `AKSEQ_NES_TRACE` prints each landed track's window).

**Step 2 — represent a loop *selection*, not just a loop.** This is the part no driver here
needed before. The minimum honest shape:

* a `$FC` site is a **gate**: `(track, gateTick, destinationTick, fallThroughTick)`;
* the selection is a **named state**, not a number — `Dancing Mad`'s own snapshots name them
  (`314a`, `314b`, `314c` are three phases of one sequence, §2), and the gates line up with them;
* the UI shows the gates as **choices**, and shows the **union** of all regions by default, so a
  user who does not choose sees the whole song rather than one arbitrary phase.

**Step 3 — the import has to follow both directions of `$FC`, or it will under-import.** This is not
optional and it is where the measurement in §4 pays off: stopping at the head gate — which is what
both the census (`tracks_decoded 0`) and today's decoder (`Ff6TrackEnd::CpuJump`) do — yields
`356 notes` and `max_ticks 2688` for this song, i.e. **only the opening section**. Following both
directions is what produced §4's tables, the scripts in `scratch/ff6/loops/` already do it, and the
result is **three regions per track** (opening, second region, later region), not one.

**Step 4 — and the honest floor if steps 1–3 are not taken:** the song info must say

> *"This song contains 8 per-track loops and 2 `CpuControlledJump` gates whose destination is chosen
> by the game, not by the file. This build plays one loop window and cannot reproduce the phase
> change."*

That sentence is the difference between documented and silently wrong, and it is the one thing the
user asked for in as many words.

**What is NOT needed, and should not be built:** a `$FC` *emulator*. The gate's condition lives in
the game's own code, and the game is not in this repository. The correct model is a **user-visible
choice**, not a guess.

---

## 9. Open questions

| # | question | what would close it |
|---|---|---|
| Q-1 | **Which game event sets each `dp $dd` gate bit?** The gates are measured and one live value is measured (`116` had `$FF`), but *what the game did to raise it* is not. | the game's own code, or a headless Mesen trace of `116`'s or the boss fight's trigger. This round deliberately did **not** launch an emulator ([48-snes-oracle-trace.md](48-snes-oracle-trace.md)'s rules). |
| Q-2 | **Does the main CPU ever read `dp $DD` / `dp $7B` from the APU ports?** The driver pushes both out through a port pair (`$029D`–`$02AC`) and never reads either back; the port handshake is the only mechanism it has. | the same trace, watching `$2140`–`$2143` on the CPU side. |
| Q-3 | **Is `$FC`'s gate bit per track or per voice group?** `and a $8f` masks by the track's voice mask, and one track owns one voice — so it is per track in practice, but the mask is a voice mask and a track with two voices would share a bit. | a song whose track drives two voices and uses `$FC`; or the driver's init, which this round did not read. |
| Q-4 | **What are the 7 unconfirmed header candidates** in the census, and do any of them use `$FC`? | the census's own follow-up; `scratch/ff6/E_songtable.md` §2 lists them. |
| Q-5 | **`105 Battle Theme` and `116` are the other two `$FC` songs** and neither is measured here. `105` decoded 5/8 tracks and its header is `0x08FE69`; `116` is §1.1. | run `scratch/ff6/loops/dm_loop_structure.py`'s method on those headers. It is a change of the script's `H`, `W` and pointer constants, and it was not done in this round — Q-5 is the cheapest remaining measurement in this document. |
| Q-6 | **`$FA ZeroCpuSharedCounter` occurs in none of the 77 songs, and `$F9` in four, and `dp $7B` is `$00` in every snapshot.** So what the counter is *for* is unmeasured. | a Mesen trace of `208 Aria de Mezzo Carattere` or `315a Ending Theme` watching `dp $7B`. |

---

## 10. Reproducing every number in this document

```powershell
$py = "C:\Users\I'm Mat Man\.dsh\dsh-runtimes\dsh-primary-runtime\dependencies\python\python.exe"
& $py scratch/ff6/loops/dm_loop_structure.py      # sites, ticks, edges  -> dm_loop_structure.txt/.json
& $py scratch/ff6/loops/dm_execution_listing.py   # full listings        -> dm_execution_listing.txt
& $py scratch/ff6/loops/dm_fc_sites.py            # every $FC + dest     -> dm_fc_sites.txt
& $py scratch/ff6/loops/dm_jump_sites.py          # every $FC/$F6        -> dm_jump_sites.txt
& $py scratch/ff6/loops/dm_final_numbers.py       # the tables above
& $py scratch/ff6/loops/dm_nesting.py             # the 4-deep check
& $py scratch/ff6/loops/trace_external_state.py   # dp $7B / dp $DD      -> external_state_report.txt
& $py scratch/ff6/loops/apu_io_traffic.py         # APU ports            -> apu_io_traffic.txt
& $py scratch/ff6/loops/live_dp_values.py         # §1.1                 -> live_dp_values.txt
& $py scratch/ff6/loops/phantom_train_check.py    # §1.1, the census side
& $py scratch/ff6/loops/phantom_train_bytes.py    # §1.1, the byte-exact listing
& $py scratch/ff6/lead/show_region.py "ports=0x0282:40"   # §1, the APU port-push routine
```

Each script asserts the ROM's sha256 against `scratch/ff6/rom_song_table.json` before reading
anything, so a different ROM fails loudly instead of producing plausible wrong numbers.

---

## 11. Round record — the two LOOP defects that are not about `$FC` (2026-10-13)

This document is about a loop the *sequence cannot decide* (`$FC`). This round found and fixed two loop
defects that are adjacent but different, and they belong here because both change what the app LOOPS, and
because §6's known limitation is about to meet a bank whose loop behaviour has changed.

### 11.1 A looped SAMPLE clicked because its loop START was rounded to a PSX block

**Measured** (`scratch/lead/lead_census.exe seam ff6 0`, which decodes the BANK's own SPU-ADPCM with the
hardware's block semantics and compares the wrap step against the loop's own median step): of **44** looped
articulations, **21** wrapped with a step at or above 4x the waveform's own step. The control — the
CARTRIDGE's own BRR measured the same way (`seamsrc ff6`) — has **3 of 43**. So our transcode was
manufacturing about seven times as many clicking loops as the source contains.

**Cause.** The loop start was rounded to the nearest block (`(outLoop + 14) / 28`), which moves it by up to
+-14 output samples, while the loop END is the stream's last block and never moves. That error is the wrap
step. **Fix:** search +-6 blocks for the candidate whose wrap step is smallest, bounded by a 25-cent budget on
the pitch correction it moves (see [49](49-ff6-snes-akao-reference.md) §14.1 for the full rule and the table).
**Measured after: 3 of 44**, the same rate as the cartridge's own.

### 11.2 Six rows looped wrongly, because the DIRECTORY's convention was used instead of the BRR bit

`scratch/lead/lead_census.exe loopflags ff6` compares the library's `hasLoop` (the extraction's reading of the
runtime DSP directory's `loop == start` convention) with the cartridge's own **BRR END-block LOOP bit**. They
disagree on 6 of 71 rows, and the BRR bit is the one that makes the hardware repeat:

| rows | BRR end header | hardware | we did |
|---|---|---|---|
| 0, 1, 2, 5, 6 (resident boot streams) | `0x8B` / `0x97` = END=1 **LOOP=1** | loops; the directory sets loop == start, so it repeats the whole stream | played once |
| 41 (`kick`) | `0x05` = END=1 **LOOP=0** | plays ONCE | **sustained it forever** |

**THE RULE: the BRR bit decides WHETHER a sample loops; the library/directory decides WHERE.** A directory
whose `loop` equals its `start` is not an instruction to ignore the LOOP bit — it says the repeat address is
the stream start. Row 41 is the "note that never stops" shape, and it is gone.

**Measured after:** the bank reports `71 articulation(s) (48 looped, 23 one-shot), 421,376 bytes` against the
cartridge's flagged count of **48 of 71**. The five newly-looped rows are 1-2 ms near-DC streams (88 samples
at ~500 Hz, 44 at ~1000 Hz), each led by a silent 16-frame block, so they are inaudible; row 41's removed loop
was 6 ms of ~167 Hz buzz. The seam census therefore reads 4 of 48 looped rather than 3 of 44 — rows 0 and 2 of
the silent streams now register a seam on a waveform whose median step is ~300.

### 11.3 What this does NOT change

**Nothing here touches `$FC`.** §1's mechanism, §4's measurements and §6's limitation are unaffected: a
`$FC` gate's condition is still a bit in `dp $dd` that the game CPU writes, and the decoder still stops the
track and says so. §7's binding requirement stands and is now MORE visible, because the bank around it is
correct: the app must still never present `Dancing Mad` as one song with one loop.

