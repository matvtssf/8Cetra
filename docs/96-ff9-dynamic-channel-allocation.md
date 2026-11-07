# 82. FF9's dynamic channel allocation — the voice allocator, the music output chain, and what a real FF9 output driver must reproduce

This document is the FF9 twin of `docs/78` (FF8's dynamic channel allocation). It closes the gap
`docs/70` §6, `docs/71` §10.4 and `docs/79` §79.14.8 all left open: **"the 24-voice allocator is still
undecoded"**. The user asked for the same audit the FF8 round did:

> "everything we did to audit the FF8 sample implementation with the sub agents, we need to do the exact
> same thing for FF9 now please."

For FF9 the "same thing" is: read the driver, decode the dynamic priority channel allocation, confirm it
with the PSF-SPU-Player oracle, and write down what a native FF9 output driver must reproduce. So this
document answers four questions with evidence:

1. **How does FF9's music output chain work?** (section 82.1)
2. **Exactly how does its driver allocate, steal and release the 24 SPU voices, and how does it differ
   from FF8?** (sections 82.2 and 82.3)
3. **Why does FF9 need it, and what does the static FF9→FF7 converter do today?** (section 82.4)
4. **What must a future native FF9 output driver reproduce, and what should the interim converter do
   differently?** (sections 82.5, 82.6 and 82.7)

**Evidence tags.**

| tag | meaning |
|---|---|
| **[C]** | Code reading: a driver address / instruction in an FF9 `VERSION_3_2` document image (base `0x80010000`; offset = VMA − `0x80010000`) |
| **[M]** | Measured in this repository: an oracle trace (`ff8_pc_trace` argument/store traces, `psf_spu_trace` register traces), the importer's own report, or the importer's census |
| **[D]** | Design statement / interpretation this project adopts |
| **[U]** | Unverified; section 82.8 says what would settle it |

All driver VMAs are in the **document's own text image**. FF9 documents are pruned per document
(`docs/79` §79.14.1); this round adds the practical rule the whole decode depends on: **read code from a
document that executes it — and `416 Final Battle` is the one document whose image carries the whole path
set** (82.1.8). Every measurement below used the pruned-but-executing documents `131`, `205`, `409`, `412`
and the reference `416`.

---

## 82.0 Executive summary — ten findings

1. **[C][M]** The allocator is **`0x800585E0(trackArray, requestMask, reservedMask, &outMask)`**, called
   once per voice-sync pass (`0x800589F0`) from the tick body `0x8005D6BC`; it is **not** called per note.
   A note leaves the per-track state (a new-voice request bit + dirty flags) that the *next* tick's pass
   consumes — so a note gets its voice **one 240 Hz tick after its event runs**.
2. **[C]** Its steps are: for each requested track, if the **new-voice request bit** (`player+0x10`) is
   set, allocate — **lowest-numbered free voice** (priority word `== 0`) from a scan start, else **steal
   the voice with the strictly smallest signed priority `< 0x7FFF`**, tie-breaking to the **lowest voice
   index**, else **drop** and set player flag bit `0x1` (`0x80058720`); if the request bit is clear but
   the track's cached voice state is dirty, **flush** its registers (`0x80057898`) instead.
3. **[C]** The priority word is **the voice's live envelope level (`ENVX`, hardware register
   `0x1F801C0C + voice*0x10`)**. The sampler `0x8005931C` loads the hardware base through the image
   constant `*(u32*)0x800679E8 = 0x1F801C00`. There is **no musical priority field, no per-track score
   and no reserved score**: the only values in the table are live ENVX, the allocator's `0x7FFF` stamp,
   and 0.
4. **[C][M]** The **ageing pass `0x800588B0`** runs on every tick that has a new-voice request (and only
   then): it samples all 24 ENVX values, converts `ENVX == 0` into "free" (`detach`, `0x80058830`), and
   stamps `0x7FFF` on voices protected by the request mask instead of sampling them. Measured: exactly
   **24 samples per pass**, **341–532 passes in 60 s** (not 14,400 — the table is refreshed per
   voice-work tick, not per tick).
5. **[C][M]** FF9 adds one mechanism FF8 does not use: a **reserved-voice scan cursor at `player+0x38`**.
   `FE 10` (`0x80060274`) sets it to its operand, `FE 11` (`0x80060294`) clears it, and `FE 1D`/`FE 1E`
   (`0x800608B4`/`0x800608D4`) set/clear a per-track "may use the reserved voices" bit in `player+0x08`.
   A track with that bit scans **from voice 0**; every other track scans **from `player+0x38`**. This is
   FF9's replacement for FF8's `player+0x0C` reserved masks — and unlike FF8's, it **is used in the retail
   corpus**: 5 documents, 10 `FE 10`, 22 `FE 1D`, 2 `FE 1E` events; `205` and `409` set the cursor to
   **2**, so ordinary parts start at voice 2 and two voices are reserved.
6. **[C][M]** A stolen voice is **detached from every track that references it** (`0x80058830` walks both
   track arrays) and then **completely reprogrammed** from the new track's register cache
   (`0x800577EC`: VOLL/VOLR scaled by the attenuation byte, PITCH, SSA, ADSR1/2, LSAX); the victim gets
   **no KOFF**. A normal new note requests the previous voice's release (through `player+0x18`) and gets a
   fresh voice, so one part can hold a note voice **and** a release-tail voice.
7. **[C][M]** This round's strongest result is a **full replay validation**: from the voice-table store
   trace I replayed the allocator's state machine over the five songs' 60 s traces and reproduced **every
   one of the 7,047 allocation decisions exactly** — 7,005 free allocations by the lowest-free rule and
   **42 steals by the strictly-smallest-priority rule, 0 violations**. (The reserved cursor was also fed
   from the `FE 10` points; in `205`/`409`, the two measured documents that use it, the replay is
   *identical* with and without it, because the reserved voices stayed occupied — the cursor is measured
   but its decision-level effect was not forced; see 82.7 U3.) The driver's **KON, KOFF and EON masks are
   exact multisets of the SPU writes** (boot writes removed: 1 KON `0xFFFFFF`, 2 KOFF `0xFFFFFF`, 1 EON
   `0`) in all five songs, and **KON bits − 24 = voice-program count** in every song.
8. **[M]** Under pressure the driver loses **individual notes/tails, not whole tracks**. Measured in 60 s:
   `205 Hunter's Chance` (32 tracks) reaches **24/24 voices with ENVX > 0** and steals **3** times;
   `412 Assault of the White Dragons` (30 tracks) also reaches **24/24** and steals **39**; `131`
   (28 tracks, max 20 voices), `409` (18 tracks, max 18) and `416` (32 tracks, max 16) never steal. The
   victims are almost all decaying release tails (pre-steal ENVX 2,727–26,869), **2 of 412's 39 were still
   keyed on**, several are the track stealing **its own previous tail**, and **no note was dropped** (the
   "no voice" bit was never written; only the "steal attempted" bit, exactly once per steal).
9. **[D][M]** FF9 needs dynamic allocation for the same structural reason FF8 does: **14 of 108 documents
   have more than 24 tracks**, and today's static FF9→FF7 converter's merge **fails on 11 of them and
   drops 1–8 whole tracks each** (`psfinfo --ff9-import`, 2026-10-18 build). The real driver never does
   that: every part keeps playing, losing individual notes or tails at contention points. The reserved
   cursor makes it worse for a static converter: in `205`/`409` two voices are simply unavailable to
   ordinary tracks.
10. **[D]** Section 82.6 lists what a future native FF9 output driver must reproduce (R1–R14) with a
    concrete oracle acceptance gate: for the fixture songs, the replayer must reproduce the
    `(tick, track, voice, note)` allocation stream and the per-tick KON masks bit-for-bit. Section 82.7
    specifies the interim static converter change: **simulate this allocator offline over the baked note
    list** (as `docs/78` §78.6.3 proposed for FF8), with the FF9 additions — the `FE 10`/`FE 1D` reserved
    cursor, and drum/region programs already baked — instead of keeping the busiest 24 tracks.

---

## 82.1 The FF9 music output chain

### 82.1.1 One picture

```
  sequence track stream (AKAO VERSION_3_2; docs/71)
        |
        |  tick body 0x8005D6BC (one pass per 240 Hz tick; four passes per 60 Hz frame)
        v
  1. release pass 0x80058F94
       maps player+0x18 release requests through each track's CURRENT voice (mapping helper
       0x80058F34 walks the 0x8007BD48 array, reads track+0x118, skips >=24 and excluded voices)
       -> one KOFF write 0x800575D0 -> 0x1F801D8C/D8E
        |
  2. voice sync 0x800589F0
       a. ageing pass 0x800588B0 (only when a new-voice request is pending)
            for v in 0..23: sampler 0x8005931C reads ENVX = *(u16*)(0x1F801C00+v*16+0xC)
                            -> voiceTable[v].priority (0x8007F794+8v)
            ENVX == 0 -> detach 0x80058830 (track+0x118 = 24 for every referencing track)
       b. allocator 0x800585E0 (the one call that matters; the second, 0x80058CAC, is dead)
            per requested track: allocate (free scan 0x80058578 / steal 0x800584C8 / drop)
            or flush its cached registers (0x80057898)
       c. epilogue 0x80058E3C (inside the same function)
            if state dirty 0x100: expand player+0x3C/+0x40/+0x44 masks through
            0x80059140 -> 0x80058F34 and write NON 0x80057608 / EON 0x800575EC / PMON 0x80057624
            KON 0x800575B4 with the OR of every voice allocated this tick
        |
  3. per-track event pass 0x8005D384 -> 0x8005D394
       decrement event length (track+0x96) and sounding length (track+0x98);
       length 0 -> note/event handler 0x8005E3FC; sounding length 0 -> player+0x18 |= bit;
       per track per tick: LFO/modulation 0x800579B4
        |
        v
  SPU: 24 voices x 16 registers 0x1F801C00, main volume 0x1F801D80/82,
       reverb/NON/PMON from the track masks, deterministic 240 Hz timeline
```

**[C]** The chain above is the code order in the tick body: `0x8005D7D4` calls the release pass first,
`0x8005D894` calls the voice sync, and only then `0x8005D8B8` calls the per-track event pass. **One
consequence that matters for replay:** a note that runs in tick *N* gets its voice in tick *N+1*
(one 240 Hz tick, ≈4.17 ms, later). Measured: every allocation event appears in the voice sync that
follows a note event in the argument trace, never before it.

### 82.1.2 The player, the voice table and the track array

**[C][M]** The FF9 driver's data layout — measured by watching the stores and by reading the sound init
`0x8005681C`:

| object | address | meaning |
|---|---|---|
| player struct | **`0x8007F858`**, pointer at `*(u32*)0x80080A10` | active masks, flags, cursor, reverb masks |
| voice table | **`0x8007F798`**, 24 entries × 8 bytes | `+0` u32 (not touched by the allocation path), **`+4` s16 priority** (0 = free, `0x7FFF` = just allocated / protected), `+6` unstamped |
| voice owner array | `0x800831C8 + voice*4` | player pointer written when a voice is programmed (`0x800587A0`) |
| BGM track array | **`0x8007BD48`**, 32 × `0x134` | track `i` at `0x8007BD48 + i*0x134` |
| global driver state | `0x80083158`; dirty word at **+8** | bits `0x10`=stop-path, `0x80`=reverb-volume, **`0x100`**=masks dirty (set by the allocator/expander) |
| protected-voice mask | `*(u32*)0x80083174` | voices excluded from ageing sampling and KOFF mapping (SE/stream player); **0 in the measured songs** (82.2.7) |
| alternate player pointer | `*(u32*)0x8007F790`; alt track array `*(u32*)0x8007F71C` | **0 in all five measured documents** → alt path inert (82.4.1) |
| second-player (SE/stream) masks | `0x80080A70..0x80080A80` | not decoded; 0 in the measured songs |
| mask scratch | `0x80083238/3C/40` | NON/EON/PMON expansion buffers |
| hardware base constant | `*(u32*)0x800679E8` = **`0x1F801C00`** | used by the ENVX sampler and the reverb-volume writer |
| tick counter | `0x8006F320` (u16, incremented per tick) | used for the 4-tick periodic tasks |
| command dispatch table | `0x8006FB60` (opcodes `0xA0..0xEF`) | handler per command |
| FE dispatch table | **`0x8006FCE0`** (32 entries) | `FE <sub>` handler |

**Per-track fields used by the allocation path** (`docs/79` §79.14.2 has the full struct):

| field | offset | role |
|---|---|---|
| stream pointer | `+0x00` | event reader |
| flags | `+0x34` | bit 3 drum mode, bit 12 key-split |
| event length / sounding length | `+0x96` / `+0x98` | per-tick countdowns (event pass) |
| **voice index** | **`+0x118`** | 0..23, **24 = none**; also the base of the SPU register cache |
| cache dirty word | `+0x11C` | `0` = nothing to flush; note handler ORs `0x4000|0x13`; loader seeds `0x40` |
| voice block | `+0x118` | `+0x04` dirty, `+0x08` SSA byte address, `+0x0C` loop byte address, `+0x10` PITCH, `+0x12` ADSR1, `+0x14` ADSR2, `+0x18`/`+0x1A` VOLL/VOLR |
| attenuation / region volume | **`+0x12E`** | third argument of the full programmer |
| pan state | `+0xBE` | `((pan+0x40)&0xFF)<<8`, `AA` units |

**Player fields** (`player = *(u32*)0x80080A10`; offsets are the same as the FF8 player for `+0x00..+0x18`):

| field | offset | meaning |
|---|---|---|
| flags | `+0x00` | bit `0x1` = **no voice / note dropped**, bit `0x2` = **steal attempted** |
| active tracks | `+0x04` | tracks loaded from the sequence mask |
| "may use reserved voices" | `+0x08` | per-track bits from `FE 1D`/`FE 1E`; **0 in every document at load** (sequence header `+0x24` = 0 in all 108, §82.2.6) |
| reserved-request mask | `+0x0C` | loaded from sequence header `+0x28` = **0 in all 108 documents** → the FF8-style reserved path is dead |
| **new-voice request** | **`+0x10`** | set by *every* note onset (branch delay slot, §82.1.4); consumed by the next voice sync |
| sounding tracks | `+0x14` | set on note start, cleared by rest / `FE 07`-handled end |
| release requests | `+0x18` | mapped to KOFF by the release pass, then cleared |
| sequence pointer | `+0x2C` | set by the song loader `0x8005963C` |
| instrument set base | `+0x30` | `seq+0x30+instrRel` |
| drum kit base | `+0x34` | `seq+0x34+drumRel` |
| **reserved-voice scan start** | **`+0x38`** | `FE 10` operand; ordinary scans start here (§82.2.6) |
| NON / EON / PMON track masks | `+0x3C` / `+0x40` / `+0x44` | expanded to voice masks by the epilogue |
| master scale / pan bias | `+0x52 & 0x7F` / `+0x5E` | `0x7F` / `0x40`, initialised by `0x8005681C` (docs/79) |

### 82.1.3 The tick body

**[C]** `0x8005D6BC` is the per-tick entry. It reads the hardware tick counter (`0x8004BD2C`), runs the
body once per pending tick, and the body contains the three stages of 82.1.1. The tick's measure /
time-signature counters (player fields `+0x20/+0x28/+0x48/+0x4C/+0x66..+0x78`) are FF8-shaped and not
part of channel allocation.

**[M] Tick cadence.** In 60 s of audio the watch on `0x8005D6BC` counted **14,974 tick passes** over
**3,600 60 Hz frames**. The per-frame histogram is `{4: 3451, 8: 146, 2: 1, 0: 1}`: the nominal rate is
the FF8 rate (`docs/70`: RCnt2 reload `0x44E8`, `BPM = tempo/218.453333`, 48 ticks/beat → **240.000 Hz**,
i.e. 4 ticks per 60 Hz frame), and the 146 eight-tick frames are the replayer's timer catch-up. Allocation
decisions are quantised to these tick passes; section 82.5 R11 makes that a hard requirement.

### 82.1.4 The note-on path — how a note asks for a voice

**[C]** The per-track event pass (`0x8005D394`) decrements the event length `track+0x96`; when it reaches
0 it calls the note/event handler `0x8005E3FC(track, trackMaskBit)`. Inside the handler, the relevant
sequence for a **note** onset (`op < 0x84`) is (416 image; the same bytes appear in every document that
executes it):

```
note_path:
    track+0x11C |= 0x4000                ; 0x8005E66C: "voice state needs programming"
    track+0xF8  = track+0x96             ; 0x8005E674: event length at onset
    ...
    if track+0x34 & 8:  drum setup 0x8005E170(track, bit, key)   ; drum path: same request logic
    else:               region resolve 0x8005DD7C(track, key) if key-split
    ; ---- the request, at 0x8005E780..0x8005E7C0 (416) ----
    owned    = player+0x10
    sounding = player+0x14
    if sounding & bit:                                   ; 0x8005E798 beqz
        player+0x18 |= bit                               ; 0x8005E7C0: ask for the old voice's KOFF
    player+0x10 |= bit                                   ; 0x8005E79C: BRANCH DELAY SLOT - always runs
    ...
    if track+0x94 == 0:  player+0x14 |= bit              ; 0x8005E940: mark sounding
    else:                *(u32*)(0x80080A78) |= bit      ; tie/legato: no new sounding bit
    track+0x11C |= 0x13                                  ; 0x8005E968: pitch/volume dirty bits
    ... pitch / velocity / ADSR / pan computation ...
```

Three details that are easy to get wrong, and that this round measured:

* **The request store is a branch-delay slot.** `player+0x10 |= bit` sits in the delay slot of the
  "if a note is already sounding, request its release" branch (`0x8005E798`/`0x8005E79C`), so it executes
  for **every** note onset, including the first note of a track. That is what makes the first note of a
  part get a voice at all. (This detail was initially mis-read as "owned only when sounding"; the store
  trace showed the store firing *before* the first `player+0x14` set, which is only possible in a delay
  slot.)
* **A normal retrigger releases the old voice, then allocates a new one.** `player+0x18 |= bit` makes the
  next tick's release pass KOFF the old voice, while `player+0x10 |= bit` makes the allocator grant a new
  one; the old voice is not reused. A note that starts while the previous one still sounds therefore
  occupies two voices for a while: the new note and the old note's release tail. Measured: 60 s of `412`
  has 1,931 voice programs for 30 tracks, and track 16 alone changed voice **142 times** in 60 s.
* **The release request also comes from the tick**, whenever a track's sounding length reaches 0
  (`0x8005D4B4..0x8005D4C8`: `player+0x18 |= bit`, straight-line code, no delay-slot subtlety), and from
  the drum setup `0x8005E1B8/0x8005E1C8` when a drum note retriggers a sounding drum track.

Flush vs allocate: the allocator treats a requested track with the request bit set as "get a new voice"
and one with dirty cache but no request bit as "write the cached registers to its existing voice"
(`0x80057898`). Measured: `416` flushes 49,991 times in 60 s (its parts hold long notes and change
volume/LFO state) but only programs 501 voices.

### 82.1.5 The release pass

**[C]** `0x80058F94` (one call per tick when `player+0x18 | *(u32*)(0x80080A70+0x0C)` is non-zero):

```
release_pass():
    a0 = *(u32*)0x80080A70 | *(u32*)0x80080A80   ; second-player masks
    alt = *(u32*)0x8007F790                      ; 0 here
    exclude = ~( *(u32*)0x80083174 | a0 )        ; protected voices
    outMask = 0
    if alt and (alt->0x18 & alt->0x08): map(altArray, &outMask, want, exclude); alt->0x18 &= ~alt->0x08
    if player->0x18 & player->0x08:     map(0x8007BD48, &outMask, want, exclude); player->0x18 &= ~player->0x08
    if alt and alt->0x18:               map(altArray,   &outMask, alt->0x18, exclude); alt->0x18 = 0
    if player->0x18:                    map(0x8007BD48, &outMask, player->0x18, exclude); player->0x18 = 0
    outMask |= *(u32*)(0x80080A70+0x0C); *(u32*)(0x80080A70+0x0C) = 0
    if outMask: KOFF(outMask)                    # 0x800575D0 -> 0x1F801D8C/D8E

map(trackArray, outPtr, wantMask, exclude):      # 0x80058F34
    for each set track bit, ascending:
        v = track+0x118
        if v < 24: *outPtr |= 1 << v
    *outPtr &= exclude
```

Measured: in all five songs `player+0x08` is 0 (it comes from the sequence header `+0x24`, 0 in all 108
documents), so only the two unconditional stages do work — every pending release request is mapped
through the track's **current** `track+0x118`. A track whose voice was stolen has `track+0x118 = 24` and
therefore cannot key anything off; the victim is silently cut. **[M]** The driver's KOFF masks are an
exact multiset of the SPU `KEYOFF_LO/HI` writes after removing the two boot `0xFFFFFF` writes, in all five
songs (82.4.4).

### 82.1.6 KON, EON, NON, PMON — the epilogue

**[C]** When the voice sync reaches `0x80058E3C` with the driver state's dirty bit `0x100` set (the
allocator's `0x80058DA0` read, and the note handler/drum setup set it too), it rebuilds the three
track-mask → voice-mask expansions through `0x80059140`, itself built on the same mapper `0x80058F34`:

```
epilogue:
    if state+8 & 0x100:
        expand NON  from *(u32*)(alt+0x3C), player+0x3C  -> 0x80057608 -> 0x1F801D94/D96
        expand EON  from *(u32*)(alt+0x40), player+0x40  -> 0x800575EC -> 0x1F801D98/D9A
        expand PMON from *(u32*)(alt+0x44), player+0x44  -> 0x80057624 -> 0x1F801D90/D92
        state+8 &= ~0x100
    if outMask: KON(outMask)    # 0x800575B4 -> 0x1F801D88/D8A
```

Measured: the driver's EON masks are an exact multiset of the SPU `EON_LO/HI` writes after removing the
one boot `0` write, in all five songs; and KON masks likewise after removing the one boot `0xFFFFFF`
write (82.4.4). This closes `docs/79` §79.14.10's open question 3 ("EON rebuild cadence depends on the
undecoded allocator"): the rebuild runs on every tick that allocated or changed mask state, and the
register contents match the driver's own masks exactly.

### 82.1.7 What reaches the SPU

**[C]** The full programmer `0x800577EC(voice, &track+0x118, attenuation)` — called once per allocation —
clears the track's cache dirty word and writes the whole voice from the track's cache:

| SPU register | writer | source |
|---|---|---|
| `0x1F801C00/02` VOL_L/VOL_R | `0x800577EC` | cache `block+0x18/+0x1A`, each scaled `(vol*atten)>>7 & 0x7FFF` when `atten != 0` |
| `0x1F801C04` PITCH | `0x800577EC` | cache `block+0x10` |
| `0x1F801C06` SSA | `0x800577EC` | cache `block+0x08 >> 3` |
| `0x1F801C08/0A` ADSR1/ADSR2 | `0x800577EC` | cache `block+0x12/+0x14` |
| `0x1F801C0E` LSAX | `0x800577EC` | cache `block+0x0C >> 3` |
| `0x1F801D88/D8A` KON | `0x800575B4` | the tick's `outMask` |
| `0x1F801D8C/D8E` KOFF | `0x800575D0` | the release pass |
| `0x1F801D98/D9A`, `D94/D96`, `D90/D92` | `0x800575EC`, `0x80057608`, `0x80057624` | EON/NON/PMON expansions |

The dirty-flush variant `0x80057898(voice, &track+0x118, unused)` writes only the registers whose dirty
bits (`block+0x04`) are set (`0x10` pitch, `0x03` volume, `0x80` SSA, `0x10000` LSAX, `0x6600`/`0x9900`
ADSR), through the small writers `0x80057688/0x800576A0/0x800576BC/0x800576D8/0x800576F0` and the
attenuation multiply `0x80057640(voice, volL, volR, atten)`. The per-tick volume/pan/LFO chain is
`0x80057D80` (called from inside the allocator for every requested track before its decision), with the
second half `0x80057F34`; `docs/79` §79.14.3 has the exact formula and its measured confirmation. **The
allocator is independent of the bank** — it decides *which voice*, the programmers decide *what the voice
contains*.

### 82.1.8 One methodological rule: the document image is pruned, and `416` is complete

**[M]** This round's static decode depends on a rule that generalises `docs/79` §79.14.1: **each FF9
document's image contains only the code that document's playback executes** — unexecuted *branch bodies*
are nop-filled and unread data is zeroed — with exactly one exception in the 108-document set:
**`416 Final Battle`'s image carries every path decoded here** (the other 107 keep only the code their own
songs execute). The evidence is the per-document non-zero-byte coverage of the regions this document
decodes:

| code region | 416 | the other 107 documents (best/worst) | meaning |
|---|---|---|---|
| alternate-player voice sync `0x80058AA0..0x80058C58` | **339/440** | 0/440 / 0/440 | alt-player path never runs in any PSF; only 416's reference image keeps its code |
| reserved-allocator path `0x800586AC..0x800586C4` | **18/24** | 0/24 / 0/24 | the dead `reservedMask` path |
| drop path `0x80058720..0x8005873C` | **18/28** | 0/28 / 0/28 | the never-executed drop branch |
| ageing owned-protection branch `0x80058934..0x8005893C` | **6/8** | 0/8 / 0/8 | the "protected voice ⇒ `0x7FFF`" branch (never fires: 24 samples/pass) |
| epilogue stop-path `0x80058DF0..0x80058E3C` | 54/76 | 47/76 (documents 417–420) | executed only on the stop/init path |
| detach alt-walk `0x80058870..0x800588A8` | **38/56** | 2/56 / 2/56 | the alt array walk |
| release-pass alt path `0x80058FE0..0x80059034` | **61/84** | 0/84 / 0/84 | alt player release mapping |
| epilogue EON/NON/PMON block `0x80058E3C..0x80058F2C` | 187/240 | 187/240 (all) | always executed — this is the block docs/79 measured |
| allocator body `0x800585E0..0x800588B0` | **515/720** | 407–437 / 720 | the used paths are present in every document; 416 adds the rare ones |
| release pass `0x80058F94..0x80059140` | **324/428** | 230 / 428 | same |
| ageing body `0x800588B0..0x80058990` | **172/224** | 153 / 224 | same |

Practical consequence for any FF9 reader: **read code from `416` (the reference image), then confirm each
executed instruction against a document whose playback executes it** (the five songs measured here all
execute the allocator, ageing and release paths, and their bytes are identical to 416's); read shared
*data* tables from the union of all 108 documents (`docs/79` §79.14.1). This document follows that rule:
all quoted instructions were read from 416 and cross-checked against `131`/`205`/`409`/`412`.

---

## 82.2 The allocator, instruction by instruction

### 82.2.1 Entry, arguments, call sites

**[C][M]** `0x800585E0`:

```
allocator(trackArray = a0, requestMask = a1, reservedMask = a2, outMask* = a3)
```

The only BGM call is at **`0x80058CF4`** inside the voice sync (return address `0x80058CFC`); the other
call at `0x80058CAC` is gated by `requestMask & player+0x08`, and `player+0x08` is loaded from the
sequence header `+0x24` which is **0 in all 108 documents**, so it never runs in the retail corpus
(measured: the argument trace shows exactly one allocator call per voice sync, 14,967 in 60 s).

Measured arguments of the used call: `a0 = 0x8007BD48` always; `a1` = request mask = tracks that are
active and sounding (`player+0x04 & player+0x14`) minus the reserved-request tracks
(`player+0x0C & exclusion`); `a2 = 0` at every measured call (because `player+0x0C` is 0); `a3` = a
stack out-mask that the epilogue ORs into the KON mask.

### 82.2.2 The state the allocator reads

**[C]** For every track bit in `requestMask` (ascending track index, `s1 = trackArray+0x34`,
`s3 = trackArray+0x118`, `s5 = track index`):

| field | offset | role |
|---|---|---|
| cache dirty word | `track+0x11C` | 0 → skip the track entirely |
| new-voice request bit | `player+0x10` | set → allocate; clear → flush the existing voice if dirty |
| voice index | `track+0x118` | 0..23 = voice, 24 = none |
| attenuation | `track+0x12E` | third argument of the full programmer |
| reserved-request mask | `player+0x0C` | dead here (0); would route the track to the reserved path |
| global context mask | `*(u32*)0x80080AC4` | if the track bit is set there, the cached volumes `track+0x130/132` are zeroed first (0x8005867C/0x80058680) |
| output mask | `*(u32*)0x80083158+8` | allocator sets bit `0x100` after programming a voice, scheduling the EON rebuild + KON |

### 82.2.3 Exact algorithm (pseudocode)

**[C]** Reconstructed from `0x800585E0..0x8005882C` (every branch below is an instruction at a named
address; the owned-bit delay-slot detail is from 82.1.4):

```
allocate(trackArray, requestMask, reservedMask, &outMask):
    player = *(u32*)0x80080A10
    requested = requestMask & player->0x10            # 0x80058634/0x8005863C/0x80058640
    bit = 1; index = 0; t = trackArray; block = trackArray+0x118; field = trackArray+0x34
    while requestMask:
        if !(requestMask & bit): goto next             # 0x80058648
        per_track_chain(t, bit)                        # 0x80058650 -> 0x80057D80
        if *(u32*)(t+0x11C) == 0: goto next            # 0x80058658/0x80058660
        if *(u32*)0x80080AC4 & bit:                    # 0x80058668..0x80058680
            t->0x130 = 0; t->0x132 = 0
        if !(requested & bit):                         # 0x8005868C/0x80058690
            v = t->0x118                               #   FLUSH path (0x800587C0)
            if v < 24: flush_voice(v, &t->0x118)       #   0x80057898
            goto next
        if reservedMask & bit:                         # 0x80058698..0x800586A4 (dead on this corpus)
            *outMask |= 1 << index                     # 0x800586AC
            t->0x118 = index                           # 0x800586C0
            goto program                               # 0x80058768 (no 0x7FFF stamp)
        # normal allocation
        start = 0 if (player->0x08 & bit) else player->0x38   # 0x800586C4..0x800586DC
        v = free_scan(start)                           # 0x80058578
        if v == 24:
            player->0 |= 2                             # 0x80058704: "steal attempted"
            v = steal(start)                           # 0x800584C8
            if v == 24:
                t->0x118 = 24; player->0 |= 1          # 0x80058720/0x80058724: DROP
                goto next
    program:                                           # 0x8005873C
        *outMask |= 1 << v                             # 0x80058744..0x80058750
        t->0x118 = v                                   # 0x80058760
        voiceTable[v].priority = 0x7FFF                # 0x80058764
        if v < 24:
            program_full_voice(v, &t->0x118, t->0x12E) # 0x800577EC
            voiceOwner[v] = player                     # 0x800831C8 + v*4
            *(u32*)(0x80083158+8) |= 0x100             # schedule EON rebuild + KON
    next:
        requestMask &= ~bit; bit <<= 1                 # 0x800587E4/0x800587E8
        t += 0x134; block += 0x134; field += 0x134; index += 1
```

`free_scan(start)` and `steal(start)` both scan **from `start` to 23 and never wrap** (see 82.2.4).

### 82.2.4 The free-voice scan

**[C]** `0x80058578`:

```
free_scan(arg):                    # arg = (player->0x08 & bit) != 0, i.e. 0 or 1
    start = 0 if arg != 0 else *(u32*)(player+0x38)     # 0x80058578..0x8005858C
    v = start
    while v < 24:
        if (s16)voiceTable[v].priority == 0: return v    # 0x800585A4..0x800585AC
        v += 1
    return 24                       # "nothing free"
```

A voice is free **exactly when its priority word is 0**. The scan start rule is the reserved-voice
mechanism (§82.2.6): a track permitted by `FE 1D` scans from 0; every other track scans from
`player+0x38`. In all measured songs `player+0x38` is **0** at song start and only ever changes through
`FE 10`, which occurs in 5 documents; `205` and `409` set it to **2** (measured store write
`0x80060288 → *(u32*)(0x8007F890) = 2`, and the argument trace's `FE 10` handler entry; 82.2.8).

**[M]** The free rule is validated exhaustively: the replay of 82.5.2 checks, for every program, that the
voice the driver chose was exactly the lowest index ≥ start whose priority was 0 — **7,005/7,005 free
allocations correct**.

### 82.2.5 The steal scan, the victim rule and the tie-break

**[C]** `0x800584C8`:

```
steal(arg):
    start = 0 if arg != 0 else *(u32*)(player+0x38)     # 0x800584D0..0x800584EC
    bestPriority = 0x7FFF                               # 0x800584F0
    bestVoice    = 24                                   # 0x800584F4
    for v in start..23:
        p = (s16)voiceTable[v].priority                 # 0x8005850C, sign-extended
        if p < (s16)bestPriority:                       # 0x80058514: STRICTLY less
            bestPriority = voiceTable[v].priority       # 0x80058524 (raw value kept)
            bestVoice = v                               # 0x80058528 (first minimum wins)
    if (s16)bestPriority == 0x7FFF: return 24           # 0x80058548: nothing stealable
    detach(0x8007BD48, bestVoice)                       # 0x80058554 -> 0x80058830
    return bestVoice
```

Four exact rules:

1. **Strictly smallest priority wins** (`slt`); equal priorities → **lowest voice index** (the scan keeps
   the first minimum it sees).
2. **A voice at `0x7FFF` is never chosen** (the scan starts with `best = 0x7FFF` and only strictly
   smaller values replace it). If every scanned voice is `0x7FFF`, the scan returns 24 and the note is
   **dropped**.
3. Priority is compared **signed**. Live ENVX is 0..`0x7FFF`, so the sign never decides a case in this
   driver — but a replayer should mirror the comparison.
4. The scan only covers `[start, 24)`, so with a reserved cursor the reserved block can never be stolen
   by an ordinary track.

**[M]** All **42** measured steals are the strictly-smallest-priority voice in the scanned range. No
explicit tie occurred in the measured windows, so the lowest-index tie-break is **code-reading only**
(`[C]`); see 82.8 U2. Measured victim priorities span 2,727–26,869 (release tails in most cases), and
**2 of 412's 39 victims were still keyed on** (82.4.5).

### 82.2.6 The priority is live hardware ENVX — and the ageing pass

**[C]** The sampler `0x8005931C(voice, &priority)`:

```
8005931C  lui  v0, 0x8006
80059320  lw   v0, 0x79E8(v0)      ; v0 = *(u32*)0x800679E8 = 0x1F801C00 (image constant)
80059324  sll  a0, a0, 4           ; voice * 16
80059328  addu a0, a0, v0
8005932C  lhu  v0, 0xC(a0)         ; ENVX = 0x1F801C0C + voice*16
80059330  jr   ra
80059334  sh   v0, 0(a1)           ; *priority = ENVX
```

The image word at `0x800679E8` is literally `00 1C 80 1F` = `0x1F801C00`. So priority is a **hardware
read of the voice's current envelope amplitude** — no driver arithmetic, no age counter, no volume/
expression scaling, no musical score.

**[C]** The ageing pass `0x800588B0` (called at `0x80058A84` only when `player->0x04 & player->0x10` is
non-zero, i.e. when a new-voice request is pending):

```
age(protectedMask):                        # a0 = a mask from the voice sync
    player = *(u32*)0x80080A10
    s2 = (player->0x04 & player->0x0C) | a0        # 0x800588D4..0x800588F4
    if alt: s2 |= (alt->0x04 & alt->0x0C)          # 0x800588F8..0x80058908
    for v in 0..23:
        if s2 & (1<<v):                            # 0x80058924..0x80058930
            voiceTable[v].priority = 0x7FFF        # 0x80058934/0x80058938: j/skip + stamp
            continue
        ENVX = sampler(v)                          # 0x8005893C -> 0x8005931C
        if (s16)voiceTable[v].priority == 0:       # 0x80058944..0x8005894C
            detach(0x8007BD48, v)                  # 0x80058830
```

**[M]** In every measured song the sampler ran **exactly 24 times per ageing pass** (341 passes →
8,184 samples in `131`; 494 → 11,856 in `205`; 292 → 7,008; 532 → 12,768; 215 → 5,160). Two consequences:

* The **protected branch never fires** in the PSF corpus: the protected mask is 0 every pass. That is
  how the SE/stream-player protection was measured without tracing its mask writer.
* The priority table's **only writers** in every trace are: the BSS clear (`0x80012B78`), the ENVX
  sampler (`0x80059334`), and the allocator's `0x7FFF` stamp (`0x80058764`). There is no other writer.

**The priority timeline of a voice** is therefore: allocation stamp `0x7FFF` → on the next voice-work
tick its live ENVX → decays with the envelope → 0 = free. `0x7FFF` exists only between one allocation and
the next ageing pass. The **only** protection a sounding voice has is its current ENVX value: a loud
envelope wins the minimum comparison, a quiet one loses. Measured victims at ENVX 2,727 (a still-keyed
note in `205`) and 4,243–26,869 in `412` prove the practical consequence: the driver does not protect
"active" notes, it protects *loud* ones.

### 82.2.7 The detach

**[C]** `0x80058830(trackArray, victim)`:

```
detach(array, victim):
    for i in 0..31:                       # 0x80058838..0x8005885C, stride 0x134
        if array[i]->0x118 == victim: array[i]->0x118 = 24
    if *(u32*)0x8007F790:                 # alternate player present -> second 32-slot walk
        altArray = *(u32*)0x8007F71C
        for i in 0..31: ...
```

It touches only `track+0x118`. It does not key anything off, does not clear the victim's registers and
does not clear the victim's dirty flags. The victim's old owner, if it later requests a release, finds
`track+0x118 = 24` and can no longer map it → the victim is silently cut. Measured: detach calls are
frequent because the ageing pass calls it for **every** silent voice each pass (5,506/7,581/5,163/6,808/
3,021 calls per 60 s in the five songs); the steal path adds 0/3/0/39/0.

### 82.2.8 The reserved-voice mechanism (`FE 10`/`FE 11`/`FE 1D`/`FE 1E`)

This is the one structural addition over FF8, and the retail corpus uses it. **[C]** The `FE` dispatcher
table is at `0x8006FCE0`; its entries 0x10/0x11/0x1D/0x1E are:

| opcode | handler | code | meaning |
|---|---|---|---|
| `FE 10 N` | `0x80060274` | `player+0x38 = operand byte` (stream-advancing, 2-byte event) | **set the reserved-voice scan start** |
| `FE 11` | `0x80060294` | `player+0x38 = 0` | clear the reservation |
| `FE 1D` | `0x800608B4` | `player+0x08 |= trackMask` | **this track may use the reserved voices** |
| `FE 1E` | `0x800608D4` | `player+0x08 &= ~trackMask` | this track may not |

Combined with 82.2.4/82.2.5: a track whose `player+0x08` bit is set scans **from 0**; every other track
scans **from `player+0x38`**. So `FE 10 N` reserves voices `0..N-1` for the tracks a sequence explicitly
marks with `FE 1D` — e.g. a solo or a drum part that must keep the first voices; ordinary parts allocate
only from `N..23` and can never steal the reserved block.

**[C] Corpus census** (all 108 documents; the same walk as `docs/71` §6, counting the decoded `FE` events):

| quantity | value | documents |
|---|---|---|
| `FE 10` events / operand values | **10**, operands `1` and `2` | 5 documents |
| `FE 11` events | **0** | — |
| `FE 1D` events | **22** | 5 documents |
| `FE 1E` events | **2** | 2 documents |

| document | tracks | events |
|---|---|---|
| `117 Awakening the Forest` | 27 | FE 10 ×2 (operand 1), FE 1D ×4 |
| `123 Run!` | 24 | FE 10 ×4 (1,1,2,1), FE 1D ×9, FE 1E ×1 |
| `127 Frontier Village Dali` | 22 | FE 10 ×2 (2,2), FE 1D ×4 |
| `205 Hunter's Chance` | 32 | FE 10 ×1 (**2**), FE 1D ×3, FE 1E ×1 |
| `409 You're Not Alone!` | 18 | FE 10 ×1 (**2**), FE 1D ×2 |

**[M]** `205` and `409` are measured: the driver writes `player+0x38 = 2` (`0x80060288`) and the argument
trace's `FE 10` handler entry `0x80060274` fires once in each song; `FE 1D` fires for tracks with
`a1 = 1` (track bit 0) at program orders 1586/1596 in `205` and orders 0/8 in `409`. **Honest limit:** in
both songs the allocator replay is identical with and without the cursor (the reserved tracks kept voices
0–1 occupied throughout, so the start rule never changed a chosen voice). The mechanism is therefore
code-read + store-measured + corpus-used, but this round did not force a decision that depends on it;
`117`/`123`/`127` (cursor operands 1/2) would settle that (U3).

**Why this replaces FF8's reserved masks.** FF8's allocator had a reserved path keyed by
`player+0x0C` (sequence-header `+0x28` in FF9 terms) plus two `player+0x08`-gated variants; in FF8 those
fields are never set by the PSF image, and its `FE 10/11/1D/1E` opcodes have **0 uses** in the retail FF8
corpus (`docs/63`). FF9 kept the opcode *numbers* but gave them a different, much simpler meaning:
a scan-start cursor plus a per-track permission bit, both in the player struct, both used by five retail
documents. The FF8-style masks still exist in the code (`player+0x08` also gates the dead second
allocator call and the release pass's protected mapping; `player+0x0C` is the dead `reservedMask`), but
they are loaded from sequence-header fields that are **0 in all 108 FF9 documents**.

### 82.2.9 The drop path

**[C]** `0x80058720..0x80058738`: when the steal scan returns 24 (every voice in `[start,24)` is
`0x7FFF`), the track's voice is set to 24, `player->0 |= 1` and the track is skipped — the note is
dropped. **[M]** This path never executed: the player flag store trace shows the "steal attempted" bit
(`0x2`) written exactly once per steal (`3` in `205`, `39` in `412`, `0` elsewhere) and the "no voice"
bit (`0x1`) **never** written in 60 s of any of the five songs. So on this corpus the driver always found
a victim; the drop branch is documented for the replayer but was not exercised.

### 82.2.10 What is *not* a priority

**[C]** No musical priority exists anywhere:

* no track field consulted by the allocator except `+0x118` (voice) and `+0x11C` (dirty);
* no sequence opcode sets a priority (the whole V3_2 opcode space was censused in `docs/71`; the four
  reserved-voice opcodes are the *scan cursor / permission* mechanism above, not a priority);
* volume (`A3`), expression (`A8`) and pan (`AA`) do not feed the priority: they are baked into the
  voice's registers *after* the victim decision, so a loud note at a low envelope level loses to a quiet
  note at a higher level;
* no age counter and no hysteresis: equal priorities break to the lowest scanned index, and a louder
  envelope immediately protects a voice on the next voice-work tick.

### 82.2.11 The FF8 ↔ FF9 address map

The two games share one AKAO design; the addresses, track geometry and two mask polarities differ.
Read this table when porting: nothing here should be compared across columns without noting the
`+0x118`-vs-`+0xF4` and 0x134-vs-0x110 renames.

| role | FF8 (`docs/78`) | FF9 (this document) | relation |
|---|---|---|---|
| tick / voice-sync driver entry | tick `0x8001AA28`, voice sync `0x800164D8` | tick body **`0x8005D6BC`**, voice sync **`0x800589F0`** | different code; same three-stage order, but FF9 runs events *after* the voice sync |
| allocator | `0x80015FE0` | **`0x800585E0`** | same argument shape `(array, requestMask, reservedMask, out*)`; FF9's used call site `0x80058CF4` |
| free scan | inline in the allocator | **`0x80058578`** (separate function) | same "lowest priority==0" rule; FF9 adds the scan start |
| steal scan | `0x80015F4C` | **`0x800584C8`** | same strictly-smallest signed priority; FF9 scans `[start,24)` |
| detach | `0x80016280` | **`0x80058830`** | same two-array walk; FF9 stride 0x134 / field +0x118 |
| ageing pass | `0x80016344` | **`0x800588B0`** | same 24 ENVX samples + detach-on-0; FF9's protected branch stamps `0x7FFF` |
| ENVX sampler | `0x8003E4C4` (base word `0x8005669C`) | **`0x8005931C`** (base word **`0x800679E8`**) | identical hardware read `0x1F801C0C+voice*16` |
| voice table | `0x80073CB0` (24×8, priority `+4`) | **`0x8007F798`** (24×8, priority `+4`) | same layout |
| voice owner array | `0x800772F8` | **`0x800831C8`** | same `+v*4 = player` |
| BGM track array | `0x80070D60`, 32 × `0x110` | **`0x8007BD48`**, 32 × **`0x134`** | same 32 slots |
| track voice field | `+0xF4` | **`+0x118`** | 24 = none |
| track dirty word | `+0xF8` | **`+0x11C`** | same roles |
| track attenuation / region volume | `+0x10A` | **`+0x12E`** | docs/79 |
| player struct | `0x80073D70`, ptr `0x80074F08` | **`0x8007F858`**, ptr **`0x80080A10`** | same `+0x00/+0x04/+0x08/+0x0C/+0x10/+0x14/+0x18` semantics, but see the two notes below |
| `player+0x10` polarity | set = **flush, don't allocate** | set = **allocate a new voice** | **inverted store polarity**; net model unchanged (every note onset allocates) |
| reserved voices | `player+0x0C` masks, `FE 10/11/1D/1E` unused | **`player+0x38` scan start + `player+0x08` permission**, used in 5 docs | FF9 replacement mechanism |
| release pass | `0x80016A7C` (+ mapper `0x80016A1C`) | **`0x80058F94`** (+ mapper **`0x80058F34`**) | same track→voice KOFF mapping |
| full voice programmer | `0x80014FFC` | **`0x800577EC`** | same 7-register write, `(vol*atten)>>7` |
| dirty flush | `0x800150A8` | **`0x80057898`** | same dirty-bit driven partial write |
| per-tick volume/pan chain | `0x80015668` | **`0x80057D80`** (+ `0x80057F34`) | same formula shape (docs/79 §79.14.3) |
| per-track tick LFO | `0x800151C4` | **`0x800579B4`** | same role |
| per-track event pass | executor `0x8001BAA8` | **`0x8005D384`→`0x8005D394`** | same role |
| note handler | `0x8001BDA4` | **`0x8005E3FC`** | same request flags; FF9's request store is a delay slot |
| KON / KOFF | `0x80014DC4` / `0x80014DE0` | **`0x800575B4`** / **`0x800575D0`** | same SPU targets |
| EON / NON / PMON | `0x80014DFC` / `0x80014E18` / `0x80014E34` | **`0x800575EC`** / **`0x80057608`** / **`0x80057624`** | same masks (EON from `player+0x40`, docs/79) |
| mask expander | `0x80016C28` / `0x80016A1C` | **`0x80059140`** / **`0x80058F34`** | same role |
| SE/alternate player | pointer `0x80073CA8`, array `0x80072F70` | pointer **`0x8007F790`**, array **`0x8007F71C`** | both **inert in the measured PSFs** |
| protected/exclusion mask | `0x800772A4` etc. | **`0x80083174`** + `0x80080A70/0x80080A80` | 0 in the measured songs (24 samples/pass) |
| hardware base constant | `0x8005669C` = `0x1F801C00` | **`0x800679E8`** = `0x1F801C00` | identical literal |

Two FF8-vs-FF9 corrections to keep straight:

* **`player+0x10` semantics are inverted in the code** (FF8: set = flush; FF9: set = allocate). The
  audible model is the same because FF8's note handler sets it for the *kept-voice* case while FF9's
  every-note request sets it for the *new-voice* case. A port must not copy the branch polarity without
  checking which store the note handler performs.
* **FF9 keeps release tails in the same 24-voice table** exactly as FF8 does; the two games differ only
  in what tracks are allowed to scan which part of the table.

---

## 82.3 Why FF9 needs dynamic allocation

### 82.3.1 Track count versus 24 voices

**[M]** The FF9 corpus is `docs/71`'s: 108 documents, 2–32 tracks, **14 songs with more than 24 tracks**.
Every track is monophonic (ties extend a note, they do not add a voice), but the driver also keeps
release tails, so the voice budget is tighter than "notes":

| document | source tracks | note-handler calls (60 s) | max voices with ENVX > 0 | voice programs in 60 s | steals in 60 s |
|---|---|---|---|---|---|
| 131 Zidane's Theme | 28 | 4,835 | **20** | 1,442 | 0 |
| 205 Hunter's Chance | 32 | 5,543 | **24 / 24** | 2,180 | **3** |
| 409 You're Not Alone! | 18 | 1,619 | 18 | 993 | 0 |
| 412 Assault of the White Dragons | 30 | 3,680 | **24 / 24** | 1,931 | **39** |
| 416 Final Battle | 32 | 1,493 | 16 | 501 | 0 |

So the pressure is real but intermittent, exactly as in FF8: two of the five measured songs fill all 24
voices, and the songs that fit never steal. The 24-voice table is shared with release tails, which is why
a 30–32-track song can need allocation while fewer than 24 notes are sounding.

### 82.3.2 The static converter's own measurements

**[M]** `psfinfo --ff9-import` (build-ui, 2026-10-18) reports the merge result per song for all 108
documents. The 14 documents with more than 24 tracks split into two groups:

| document | tracks | converted | merge result | what the importer does |
|---|---|---|---|---|
| 107 Vamo' Alla Flamenco | 28 | 24 kept, 4 dropped | **FAILED (dense overlap)** | keeps 24, drops 4 whole tracks |
| 111 Prima Vista Band | 25 | 24 kept, 1 dropped | **FAILED** | drops 1 |
| 117 Awakening the Forest | 27 | 24 kept, 3 dropped | **FAILED** | drops 3 |
| 118 Battle | 32 | 24 kept, 8 dropped | **FAILED** | drops 8 |
| 121 Boss Battle | 30 | 24 kept, 6 dropped | **FAILED** | drops 6 |
| 128 Far Away in the Twilight | 26 | 24 kept, 2 dropped | **FAILED** | drops 2 |
| 131 Zidane's Theme | 28 | 24 kept, 4 dropped | **FAILED** | drops 4 |
| 205 Hunter's Chance | 32 | 24 kept, 8 dropped | **FAILED** | drops 8 |
| 316 Moogle's Theme | 27 | 24 kept, 3 dropped | **FAILED** | drops 3 |
| 401 The Airship, Hilda Garde | 31 | 24 kept, 7 dropped | **FAILED** | drops 7 |
| 413 Place of Memory | 32 | 24 kept, 8 dropped | **FAILED** | drops 8 |
| 412 Assault of the White Dragons | 30 | 23 kept, 0 dropped | ok | merges 7 parts into 23 channels |
| 415 Dark Messenger | 29 | 21 kept, 4 dropped | ok | merges 4 parts, drops 4 **empty** tracks |
| 416 Final Battle | 32 | 15 kept, 17 dropped | ok | drops 17 **empty** tracks (this document's parts are unusually sparse) |

**11 of the 14 cannot be merged statically and lose 1–8 whole tracks each** — including `131` and `205`,
the two songs whose oracle pressure is measured above. The real driver never does that: it keeps every
part sounding and cuts **individual notes or their tails** at contention points (82.4.5).

### 82.3.3 What the driver does under pressure — measured

**[M]** The 42 measured steals are listed in 82.4.5. The pattern:

* **Quiet release tails die first.** 40 of the 42 victims were no longer keyed on; their pre-steal
  ENVX values were 2,727–26,869 (a decaying tail is typically 6,000–8,500 in these songs, a long held note
  2,727–19,897). The 24-voice table is full of tails, which is why `412` steals 39 times: at every one of
  those decisions the free scan found no free voice in its scan range, so the victim was a tail nearly all
  of the time.
* **A track can steal back its own tail.** Many `412` steals have `prev_track == new_track`
  (e.g. pos 306009: victim v17, previous owner track 25, new owner track 25; pos 457754: v4, track 14 →
  track 14; pos 533994: v15, track 25 → track 25). The driver is reclaiming the voice of its own
  previous note immediately.
* **Still-keyed notes are legitimate victims.** `205` pos 822991 cuts v21 (track 28) at ENVX 2,727 while
  keyed on, and `412` cuts v19 (track 18, ENVX 8,082) and v18 (track 18, ENVX 11,182) while keyed.
* **No part loses its channel.** Between steals the victim tracks keep receiving voices; the stolen voice
  simply gets cut once.

### 82.3.4 No minimum guarantees — but a reservation mechanism

**[C][M]** Nothing reserves a voice **per track in the default state**; the only reservation is the
`FE 10` cursor, which reserves the **first N voices globally** for the tracks marked `FE 1D`. Five
documents use it (`117`, `123`, `127`, `205`, `409`); the other 103 allocate from voice 0. So a future
output driver must not promise "every track gets a voice"; it must reproduce the victim rule, the scan
start and the permission bit, and expose which notes were cut.

---

## 82.4 Oracle measurements

### 82.4.1 Method

Three independent headless measurements per song (`scratch/ff9alloc/`; all writes inside the repo, none in
the PSF-SPU-Player checkout):

1. **Driver argument trace** — `ff8_pc_trace.exe` (generic despite the name; `docs/79` §79.14.9) with a
   watch list of function-entry VMAs; logs every hit as `<pc> <a0> <a1> <a2> <a3> <ra>` with a 60 Hz
   `MARK <samplePos>`. Watched: allocator `0x800585E0`, free scan `0x80058578`, steal `0x800584C8`,
   detach `0x80058830`, ageing `0x800588B0`, ENVX sampler `0x8005931C`, voice sync `0x800589F0`,
   release pass `0x80058F94`, expander `0x80058F34`, programmer `0x800577EC`, flush `0x80057898`,
   KON/KOFF/EON/NON/PMON writers, note handler `0x8005E3FC`, event pass `0x8005D384`/`0x8005D394`, drum setup
   `0x8005E170`, region resolver `0x8005DD7C`, per-track chain `0x800579B4/0x80057D80`, the FE handlers
   `0x80060274/0x80060294/0x800608B4/0x800608D4`, the epilogue block `0x80058E3C` and the tick
   `0x8005D6BC`. (`ff8_pc_trace` triggers on an exact PC hit, so internal block addresses work too.)
2. **Priority-table store trace** — spec `8007F798:8:4:8`: every write to `voiceTable[v].priority`, with
   the store PC and value. This is the audit trail for the ageing/steal rules.
3. **Player-struct store trace** — spec `8007F858:4:0:84`: every write to the player struct
   (+0x00..+0x80), including the flags, request masks, sounding mask, release mask and the reserved
   cursor `player+0x38`. (The pointer variable `0x80080A10` is *not* the struct; an earlier probe traced
   the pointer and saw only the init writes.)
4. **Track voice-index store trace** — spec `8007BD48:134:118:11C`: every write of `track+0x118`.
5. **SPU register trace** — `tools\psf_trace.ps1` → `psf_spu_trace.exe` JSONL: undecimated register
   writes plus 60 Hz voice snapshots with `envx`. Gives KON/KOFF/EON masks, ENVX occupancy and the
   maximum simultaneous envelope count.

Songs (60 s each, `-RequireAkao` / `akaoDetected=1 driverType=2` on all): **131**, **205**, **409**,
**412**, **416**. The analysis scripts are scratch one-offs (AGENTS.md §6b): `analyze_args.py`,
`analyze_store.py`, `replay_alloc3.py` (the full allocator replay), `steal_validate.py`,
`mask_diff.py`, `final_summary.py`, `doc_numbers.py`, `excerpts.py`.

### 82.4.2 Per-song results (60 s)

| song | tracks | max voices ENVX>0 | note-handler calls | voice programs | age passes | ENVX samples | KON calls / bits | KOFF calls / bits | EON calls / bits | steal attempts | drops |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 131 Zidane's Theme | 28 | 20 | 4,835 | 1,442 | 341 | 8,184 | 341 / 1,442 | 439 / 1,854 | 342 / 2,795 | 0 | 0 |
| 205 Hunter's Chance | 32 | **24** | 5,543 | 2,180 | 494 | 11,856 | 494 / 2,180 | 622 / 2,367 | 495 / 4,108 | **3** | 0 |
| 409 You're Not Alone! | 18 | 18 | 1,619 | 993 | 292 | 7,008 | 292 / 993 | 438 / 912 | 293 / 2,211 | 0 | 0 |
| 412 Assault of the White Dragons | 30 | **24** | 3,680 | 1,931 | 532 | 12,768 | 532 / 1,931 | 562 / 1,973 | 533 / 5,374 | **39** | 0 |
| 416 Final Battle | 32 | 16 | 1,493 | 501 | 215 | 5,160 | 215 / 501 | 198 / 486 | 216 / 1,812 | 0 | 0 |

Notes: every song shows the same invariants — `age passes == KON calls`, `ENVX samples == 24 × age
passes`, and **KON bits == voice programs exactly**. The SPU trace counts the boot writes on top:
`spu KON writes = KON calls + 1` and `spu KON bits = KON bits + 24` (the boot all-voices KON), which is
the cross-check that no other code path keys voices on.

The per-track churn is the same model as FF8: e.g. `412` track 24 has 203 programs across **22 distinct
voices** with 202 voice changes; track 16 uses **all 24 voices** (145 programs, 142 changes) in 60 s.
Voices are allocation-order slots, not track slots.

### 82.4.3 Full allocator replay — the strongest check

**[M]** The priority store trace and the argument trace are the same deterministic run, and the *k*-th
`0x7FFF` stamp at `0x80058764` was verified to belong to the *k*-th voice program (0 mismatches in every
song). That lets the whole voice table be replayed: ageing samples and allocation stamps in store order,
starting from an all-zero table, with the reserved cursor and the per-program scan flag taken from the
argument trace. For each program the model computes what the driver *should* have done and compares it
with the voice actually programmed:

| song | programs | free allocations (rule: lowest free ≥ start) | steals (rule: strictly smallest priority ≥ start) | violations |
|---|---|---|---|---|
| 131 | 1,442 | 1,442 | 0 | **0** |
| 205 | 2,180 | 2,177 | 3 | **0** |
| 409 | 993 | 993 | 0 | **0** |
| 412 | 1,931 | 1,892 | 39 | **0** |
| 416 | 501 | 501 | 0 | **0** |
| **total** | **7,047** | **7,005** | **42** | **0** |

This is the FF9 analogue of `docs/78`'s per-steal `ruleOK`: it is not a sample but an exhaustive replay of
every allocator decision in five songs. The replay was also run with the reserved cursor forced on and
off in `205`/`409`: both variants reproduce every decision, because the reserved voices stayed occupied
(the cursor mechanism is measured in the store trace and required by the code, but these two songs do not
force a decision that depends on it — U3).

### 82.4.4 Mask cross-checks against the SPU

**[M]** For each song, the multiset of driver KON/KOFF/EON masks equals the SPU register-write multiset
after removing the fixed boot writes (one KON `0xFFFFFF`, two KOFF `0xFFFFFF`, one EON `0`):

| song | KON writes | KOFF writes | EON writes | KON multiset | KOFF multiset | EON multiset |
|---|---|---|---|---|---|---|
| 131 | 341 | 439 | 342 | **exact** | **exact** | **exact** |
| 205 | 494 | 622 | 495 | **exact** | **exact** | **exact** |
| 409 | 292 | 438 | 293 | **exact** | **exact** | **exact** |
| 412 | 532 | 562 | 533 | **exact** | **exact** | **exact** |
| 416 | 215 | 198 | 216 | **exact** | **exact** | **exact** |

Example masks from `412`'s first steal tick: `KON = 0x00E15788` (voices {3,7,8,9,10,11,14,15,16,17,
19,20,21,22}), `EON = 0x00EF7FFA`. (The SPU trace's KOFF write *count* exceeds the driver's by two boot
writes and its popcount sum by 48: 2 × 24 bits — the boot all-voices KOFF.)

### 82.4.5 Steal-by-steal validation

**[M]** `205 Hunter's Chance` — 3 steals in 60 s (the song's three "steal attempted" flags):

| time (s) | victim | pre-steal ENVX | previous owner track | state | new owner track |
|---|---|---|---|---|---|
| 5.56 | v22 | 8,489 | 29 | release tail (no KOFF since last key-on) | 31 |
| 12.64 | v14 | 8,497 | 13 | release tail | 30 |
| 18.66 | v21 | 2,727 | 28 | **still keyed on** | 26 |

`412 Assault of the White Dragons` — 39 steals in 60 s, in bursts at section entries (excerpt):

| time (s) | victim | pre-steal ENVX | previous owner track | state | new owner track |
|---|---|---|---|---|---|
| 6.09 | v3 | 4,243 | 18 | release tail | 25 |
| 6.79 | v12 / v11 | 6,291 / 6,292 | 9 / 8 | tails | 24 / 25 |
| 6.94 | v19 / v18 / v17 | 6,284 / 6,285 / 6,294 | 9 / 8 / 25 | tails (v17 is track 25's own tail) | 16 / 24 / 25 |
| 10.24 | v12 / v11 | 6,299 / 6,300 | 25 / 24 | tails | 24 / 25 |
| 10.38 | v4 / v17 / v16 / v19 / v6 / v20 / v14 | 6,675 / 7,030 / 7,031 / 8,082 / 13,289 / 18,051 / 19,897 | 14 / 25 / 24 / 18 / 16 / 16 / 14 | mixed; **v19 still keyed** | 14 / 15 / 16 / 20 / 21 / 24 / 25 |
| 11.24 | v16 / v15 / v7 / v6 / v4 / v8 | 6,295 / 6,296 / 6,672 / 18,065 / 19,539 / 22,839 | 25 / 24 / 14 / 16 / 14 / 16 | tails | 16 / 17 / 20 / 21 / 24 / 25 |
| 12.11 | v15 | 6,296 | 25 | its own previous tail | 25 |
| 17.13–17.16 | v17 / v18 / v20 | 6,294 / 11,182 / 12,907 | 25 / 18 / 21 | tails; **v18 still keyed** | 20 / 20 / 21 |
| 18.13 | v17 | 6,294 | 15 | tail | 17 |
| 59.08 | v11 | 6,558 | 18 | tail | 29 |

Every one of these victims is the **strictly smallest signed priority in the scanned range** at the
moment of the steal (`[M]`, all 42/42). The pattern — same victims, same values on each loop pass — is
the loop of the song mapping the same allocation pattern each time.

### 82.4.6 Raw excerpts

**[M]** The complete evidence is in `scratch/ff9alloc/analysis/doc-excerpts.txt`. Two representative
excerpts:

`412`, the first steal tick (argument trace; `AGE` = the ageing pass, `ENVX` = sampler calls, `free` =
free scan, `program` = `0x800577EC`, `STEAL` = `0x800584C8`, `detach` = `0x80058830`):

```
80058E3C ...   (epilogue)
... 24 × [ 8005931C (ENVX v) / 80058830 (detach if ENVX==0) ] ...
800585E0  8007BD48 030FC380 00000000 801FFF68 80058CFC   ; allocator: request mask 0x030FC380
80057D80  8007C5B4 00000080 ...                          ; per-track chain for track 6
80058578  00000000 ...                                   ; free scan, arg 0
800577EC  00000007 8007C6CC 0000007F ...                 ; voice 7 <- track 7, atten 0x7F
... (voices 8, 9, 10, 12, 14, 16, 21, 22) ...
800584C8  00000000 ...                                   ; steal scan (no free voice left)
80058830  8007BD48 00000003 ...                          ; detach victim v3
800577EC  00000003 8007DC74 0000007F ...                 ; voice 3 <- track 25
80058E3C ...
80058F34  8007BD48 801FFF30 03FFFFFC FFFFFFFF 8005927C   ; EON expansion
800575EC  00EF7FFA ...                                   ; EON write
800575B4  00E15788 ...                                   ; KON write
8005D384  8007BD48 ...                                   ; event pass
```

The priority table at that decision, reconstructed by the replay (the age pass of the same tick followed
by the nine free-allocation stamps): `v3 = 4,243` (the unique minimum), `v2 = 17,473`, `v0 = 30,702`, and
the rest are either `0x7FFF` (stamps) or just below it (`32,747..32,767`: near-maximum envelopes). The
free scan had consumed the zero entries (voices 7, 8, 9, 10, 12, 14, 16, 21, 22 in that order — the
lowest-zero rule), so the steal took **v3 at 4,243**, the strictly smallest live value.

### 82.4.7 What the oracle corrects in the existing docs

| earlier claim | status after this round | evidence |
|---|---|---|
| "the 24-voice allocator is still undecoded" (`docs/70` §6, `docs/71` §10.4, `docs/79` §79.14.8) | **closed**: allocator, free scan, steal scan, detach, ageing, ENVX sampler, release pass and epilogue are decoded with VMAs (82.1–82.2) | disassembly + exhaustive replay (82.4.3) |
| "FF9 uses dynamic allocation like FF8 (…)" (`docs/70` §6) | **true**, and the model is the same "lowest-free, else smallest live ENVX, else drop" design — with an inverted `player+0x10` request polarity and a new reserved-cursor mechanism | `[C]` + `[M]` |
| "`FE 10` AllocReservedVoices / `FE 1D` UseReservedVoices" (`docs/71` §4) semantics unknown | **pinned**: `FE 10` = scan-start cursor, `FE 1D` = per-track permission to use the reserved block; 5 documents use them | `[C]` handlers `0x80060274/0x800608B4`; `[M]` 205/409 traces; `[C]` census |
| docs/79's "the EON rebuild cadence depends on the undecoded allocator" (§79.14.10 q3) | **answered**: the rebuild runs whenever driver-state bit `0x100` is set (allocator programs or mask state changes) and the driver's EON/KON masks match the SPU writes exactly | `[C]` `0x80058E3C`/`0x800587B4`; `[M]` multiset check (82.4.4) |
| docs/79's "the 24-voice dynamic allocator is still not decoded; the drum setup's voice index comes from the trace" | **closed**; the drum setup's owned/release stores are part of the same request protocol (82.1.4) | `[C]` `0x8005E1A0..0x8005E1C8` |
| docs/71's "the converter handles >24-track songs by merging (FF8 round's proven approach)" | the merge **fails on 11 of the 14** >24-track documents and drops 1–8 whole tracks (82.3.2); the driver loses individual notes instead | `[M]` `psfinfo --ff9-import` |
| docs/79 §79.14's assumption that FF9 document images are pruned to executed code | **confirmed and refined**: unexecuted *branches* are nop-filled; `416 Final Battle` is the one document whose image is complete (82.1.8) | `[M]` 108-document coverage scan |

### 82.4.8 What the oracle could not settle

* The drop branch never executed, so "what happens when even a steal fails" is code-only `[C]`.
* No explicit equal-priority tie occurred at a steal, so the tie-break is code-only `[C]`.
* The `FE 10` cursor is traced only in `205`/`409`; the other three documents that use it are static-read
  only (`117`, `123`, `127`).
* The alternate player and the SE/stream second player are inert in all five measured documents; their
  code paths were decoded from `416` but not exercised.

---

## 82.5 What a future FF9 output driver must reproduce

This is the checklist for the FF9 **output** driver. Each item names its evidence; the acceptance gate at
the end is the test that decides whether "FF9 output is implemented".

**R1. One 24-entry voice table with a priority word per voice.** `0x8007F798`, 8-byte entries,
`+4` = s16 priority: `0` free, `0x7FFF` just-allocated/protected, otherwise a live ENVX sample. `[C]`

**R2. Per-track voice index `track+0x118` (24 = none) and a dirty/register cache word `track+0x11C`;
the SPU register cache is the same block (`+0x08` SSA, `+0x0C` loop, `+0x10` pitch, `+0x12` ADSR1,
`+0x14` ADSR2, `+0x18/+0x1A` volumes). `[C]`**

**R3. Tick model.** Nominal 240.000 Hz (docs/70: RCnt2 reload `0x44E8`, `BPM = tempo/218.453333`);
one tick body does **release pass → voice sync (age → allocate → masks/KON) → per-track event pass** in
that order, so a note's voice request is serviced on the **next** tick. One KON write per tick that
allocated anything, carrying the OR of all voices allocated in that tick. `[C][M]`

**R4. Ageing pass before allocation on every tick with a new-voice request.**
`priority[v] = live ENVX` for every voice (24 samples), `ENVX == 0` ⇒ detach; protected/owned voices get
`0x7FFF` instead of being sampled. The product must sample **every** voice's envelope on those ticks,
including voices held by sounding tracks (they are not protected). `[C][M]` 82.2.6.

**R5. Request mask** = tracks that are active and currently sounding (`player+0x04 & player+0x14`) minus
the reserved-request tracks, and only tracks with a dirty cache participate. Per requested track:
if the new-voice request bit (`player+0x10`) is set → allocate; else → flush the cached registers to its
existing voice. `[C]`

**R6. Allocation of a requested track, ascending track index:**
1. scan start = `0` if the track's `player+0x08` permission bit is set, else `player+0x38`;
2. **lowest voice `v` in `[start,24)` with `priority[v] == 0`** → allocate `v`;
3. else choose **the voice in `[start,24)` with the strictly smallest signed priority `< 0x7FFF`**,
   lowest index on ties → steal;
4. else set the "no voice" flag (`player->0 |= 1`), set `track+0x118 = 24` and drop the note. `[C][M]`

**R7. On a steal:** detach the victim from every track that references it (both track arrays,
`track+0x118 = 24`), then reprogram the voice **entirely** from the new track's cache (VOLL/VOLR with
`(vol*atten)>>7 & 0x7FFF`, PITCH, SSA, ADSR1/2, LSAX), clear the new track's dirty word and stamp
`priority = 0x7FFF`. Do **not** key off the victim and do **not** let its old track release it. `[C][M]`

**R8. Reserved voices:** implement `FE 10 N` (scan start `N`), `FE 11` (scan start 0), `FE 1D`/`FE 1E`
(per-track permission). A track with the permission bit scans from 0; all others from the cursor. Five
retail documents use it (`117`, `123`, `127`, `205`, `409`); it is a decode requirement even though the
two measured documents did not force a decision that depends on the cursor value (U3). `[C][M]` 82.2.8.

**R9. KON = OR of all voices allocated this tick**, written once at the end of the voice sync
(`0x1F801D88/D8A`). KOFF = the release-pass mask (`0x1F801D8C/D8E`), mapped from each track's **current**
`track+0x118`; a track whose voice was stolen cannot release it. EON/NON/PMON are rebuilt from
`player+0x40/+0x3C/+0x44` when the driver mask state is dirty and written after KON. `[C][M]`

**R10. Release protocol.** A note onset always requests a new voice (`player+0x10 |= bit`, the delay-slot
store) and, if a note is still sounding on that track, requests the old voice's KOFF
(`player+0x18 |= bit`). The tick also requests a release when a track's sounding length reaches 0.
A note that starts while a note is sounding therefore produces note-voice + tail-voice usage. `[C][M]`

**R11. Determinism / tick quantisation.** Allocation depends on the tick order of note onsets and on the
live envelope levels; a replayer that runs notes on a different tick or with a different envelope model
will make different steal decisions. Replay at the tick level and only then compare with the oracle. `[C]`

**R12. The product's envelope model replaces the hardware ENVX read.** As with FF8 (`docs/78` R4), the
product computes the level from its own renderer. It must be sampled **per voice-work tick for every
voice**, and it must decay to 0 at the same point the SPU envelope reaches 0 — that is what frees voices
and what makes the minimum comparison meaningful. `[D]`

**R13. Drop-and-report.** When the steal scan finds nothing, drop the note, set the flag and expose the
drop. (It did not happen in 60 s of five songs, but it is the code's contract.) `[C]`

**R14. Serialisation/replay target.** For every note the replayer must produce the same
`(tick, track, voice, key-on tick)` quadruple and the same per-tick KON/KOFF/EON masks as the oracle.

### 82.5.1 The concrete oracle acceptance gate

For the fixture songs (`131`, `205`, `409`, `412`, `416` + at least two of `117`/`123`/`127` for the
reserved cursor), the native FF9 replayer must match `ff8_pc_trace`'s ground truth:

1. **Allocation stream** — the ordered list of `(voice, track)` for every program (`0x800577EC`
   arguments) identical. Baseline: 1,442 / 2,180 / 993 / 1,931 / 501 decisions in 60 s.
2. **Steal decisions** — identical count and victims. Baseline: 0 / 3 / 0 / 39 / 0.
3. **Per-tick KON masks** — identical multiset and sequence. Baseline: 341 / 494 / 292 / 532 / 215
   calls; exact masks (82.4.4).
4. **KOFF and EON masks** — identical multisets. Baseline: 439 / 622 / 438 / 562 / 198 KOFF and
   342 / 495 / 293 / 533 / 216 EON calls.
5. **No drops** — the "no voice" flag never set (baseline: 0) and "steal attempted" set exactly once per
   steal.
6. Allow divergence only where the product's envelope model differs from the SPU's by more than one tick
   of decay; every divergence must be attributable to that difference, not to a different rule.

The offline replay in `scratch/ff9alloc/replay_alloc3.py` is the executable form of this gate for the
driver's own traces; the output driver's gate is the same comparison against the replayer.

### 82.5.2 What a native allocator looks like in product terms

```
struct VoiceSlot { int priority; };     // 0 free, 0x7FFF just allocated/protected, else envelope level
tickVoiceSync(song, nowTick):
    // 1. release pass: map pending release requests through each track's CURRENT voice
    for each track with releaseRequested: if (voice < 24) keyOffMask |= 1 << voice
    // 2. ageing (only when voice work is pending)
    if (newVoiceRequestMask & activeTracks):
        for v in 0..23:
            if (protectedMask & (1<<v)) { priority[v] = 0x7FFF; continue; }
            lvl = envelopeLevel(v)
            priority[v] = lvl
            if (lvl == 0) detachAllTracks(v)
    // 3. per requested track, ascending
    for t in 0..31:
        if (!dirty[t]) continue
        if (!(newVoiceRequestMask & bit(t))) { flushCache(t); continue; }
        start = (reservedPermission & bit(t)) ? 0 : song.reservedCursor
        v = lowest v in [start,24) with priority[v] == 0
        if (v == 24):
            v = argmin_{start <= i < 24, priority[i] != 0x7FFF} priority[i]   // first lowest on ties
            if (v == 24) { drop(t); continue; }
            detachAllTracks(v)
        track.voice = v
        priority[v] = 0x7FFF
        programFullVoice(v, track)      // 7 registers from the track cache
        keyOnMask |= 1 << v
    // 4. masks + KON
    if (stateDirty) rebuildEonNonPmon()
    if (keyOnMask) keyOn(keyOnMask)
```

The product's `reservedCursor` is a per-player integer updated by `FE 10`/`FE 11` and the permission
mask by `FE 1D`/`FE 1E` — replay them in the sequence walk, exactly as the driver does.

---

## 82.6 Interim: what the static FF9→FF7 converter should do instead

The FF9 input path (`docs/76`) stays for now; the target is the native FF9 output driver, but the static
converter must stop lying about >24-track songs in the meantime. This section states today's behaviour,
the evidence against it, and a concrete replacement using the allocator model above — the FF9 version of
`docs/78` §78.6.

### 82.6.1 Today's behaviour (measured 2026-10-18, `psfinfo --ff9-import`)

1. Alias tracks are inlined; the importer bakes `FE 14` key-split regions and drum notes into programs
   (`docs/76`).
2. Parts that do not overlap in time are grouped onto shared channels with a "handoff reset" before each
   next part.
3. If the overlap needs more than 24 channels, it **keeps the 24 busiest tracks and drops the rest**
   (82.3.2): 11 of the 14 >24-track documents fail the merge and lose **1–8 whole tracks**; `412` and
   `415` merge; `416` is mostly empty tracks.

### 82.6.2 Why that is wrong for the measured driver

* **Pressure is per note, not per track.** The driver never loses a part: it loses individual notes and
  tails (82.4.5). Dropping 8 whole tracks in `205`/`412` removes parts the real driver keeps sounding for
  most of the song.
* **The victim rule is "quietest live envelope now", not "fewest notes".** "24 busiest tracks"
  systematically keeps short-note tracks (which free voices quickly) and drops slow quiet ones (which are
  the driver's preferred victims but also usually audible much of the time).
* **Release tails are part of the budget.** One part can occupy two voices (note + tail), so a static
  merge that only looks at note windows measures the score's overlap, not the driver's occupancy.
* **The reserved cursor is invisible to the converter.** In `205`/`409` voices 0–1 are reserved for
  `FE 1D` tracks; a naive static assignment that gives ordinary parts the lowest channels models a different
  instrument layout than the driver.
* **Alias tracks are real second voices** and must be counted as independent note streams when simulating.

### 82.6.3 Proposed interim algorithm — offline allocator emulation

Run the real FF9 allocator over the **imported/baked note list** and bake per-note channel handoffs into
the FF7 sequence. The note onsets, durations, articulation, ADSR and volume/expression/pan trajectories
are known at import time; the only runtime state the allocator needs is an envelope level and the
reserved cursor.

```
assignChannels(importedSong):
    slots[24] = { priority: 0 }                  # 0 free; 0x7FFF just allocated; else envelope estimate
    cursor = 0; permission = 0                    # player+0x38 and player+0x08
    for note in importedSong.notes sorted by (startTick, trackIndex, noteIndex):
        advance every slot's estimated envelope to note.startTick   # ADSR + volume/expression decay
        if note.legatoContinuation:              # the driver keeps the voice; no KON
            ch = note.track.currentChannel
            emit pitch/volume change on ch
        else:
            start = 0 if (permission & bit(note.track)) else cursor
            ch = lowest c in [start,24) with slots[c].priority == 0
            if ch == 24:
                ch = argmin_{start <= c < 24, slots[c].priority != 0x7FFF} slots[c].priority
                if ch == 24: drop note, count it, continue
                emit handoffReset + state for the new note on ch   # cuts the victim
                count a steal
            emit handoffReset (only when the channel's previous state differs), then the note's
            A1/A3/A8/AA/ADSR/... state, then the note
            slots[ch] = { priority: envelopeEstimate(note, at onset) }
    report: notes assigned, notes cut by steals, notes dropped, channels used, per-song peak
```

Key points:

* **Channel handoff must be complete** because one FF7 channel carries different FF9 tracks over time
  (program, volume, expression, pan, transpose/octave, ADSR edits, LFOs, reverb/noise/pitch-mod, slur):
  the existing handoff reset is the right seed but must run at **steal points inside overlapping parts**,
  not only between non-overlapping parts.
* **Envelope estimate.** The victim rule compares live ENVX levels. A good static estimate is
  `ADSR envelope at (now − noteStart) × current volume/expression`; the importer already composes the ADSR
  from the region + drum record (`docs/79` §79.14). The measured victim values differ by orders of
  magnitude (2,727 vs 26,869), so the decision is robust to envelope-model error. **[D]**
* **Reserved cursor.** Walk the `FE 10`/`FE 11`/`FE 1D`/`FE 1E` events in the sequence walk and carry
  `cursor`/`permission` exactly as the driver does. For `205`/`409` this changes which channels the
  ordinary parts get.
* **Legato/slur.** Where the real driver keeps a voice (the `track+0x94` tie path), FF7 has no exact
  equivalent (a note event re-keys). Approximate with a normal note and count it; the native driver
  removes this loss.
* **Alias tracks** stay inlined by default, but the simulation must be able to include them so the
  pressure is realistic.

### 82.6.4 What this buys, and how to verify it

* **No whole-track drops for any of the 14 >24-track documents.** Every source track's notes appear in
  the converted sequence, on changing channels; the report becomes "N notes assigned across M channels,
  S notes cut by steals, 0 tracks dropped".
* **Regression safety:** for documents ≤ 24 tracks with no overlap, the simulation assigns each track its
  stable lowest channel exactly as today, and the emitted event stream should be identical (an
  event-level diff on those documents).
* **Oracle comparison:** the steal count per song should be in the same order as the measured oracle if
  the importer's envelope model is good: `205` 3/60 s, `412` 39/60 s, `131`/`409`/`416` 0 — and the
  "which parts survive" pattern (late loud parts steal from early quiet ones) can be checked on `205`
  (tracks 31/30/26 steal) and `412` (tracks 24/25/20/21 rotate).
* **Tests:** the FF9 import test should assert that every source track has at least one note in the
  output, no channel has overlapping notes unless a handoff was emitted, the handoff covers every state
  field the test already resets, and the >24-track documents' dropped-track count is zero.

### 82.6.5 What NOT to change

* **Do not** add a priority field to the converted FF7 sequence: FF7 has no such concept.
* **Do not** treat the reserved cursor as "channels 0–1 are silent": it is a scan start, not a mute.
* **Do not** rescale tempo or ticks: the voice decisions are tick-quantised (`R11`).
* **Do not** keep the current "24 busiest" rule as a fallback for the 11 failing documents — the whole
  point is that those are the documents where it is wrong.

---

## 82.7 Open questions [U]

| # | question | what would settle it |
|---|---|---|
| U1 | Does the **drop path** (`0x80058720`) ever execute in any FF9 document? The player flag trace shows it never ran in 5 × 60 s. | trace all 108 documents for 60 s with the player-flag store spec and look for the `0x1` bit |
| U2 | **Tie-break on equal ENVX priorities**: the code is `slt` (strict) with the first (lowest-index) minimum kept, but no equal-priority steal occurred in the measured windows. | find a document with two equal live ENVX values at a steal, or synthesize a sequence that forces a tie; trace the priority table at the steal |
| U3 | The `FE 10` cursor's **decision-level effect** was not forced: `117/123/127` (operands 1/2) are not traced, and in the two measured documents (`205`/`409`, cursor 2) the replay is identical with and without the cursor because the reserved voices stayed occupied. | run the same args2+store measurement on `117`/`123`/`127`, where the operands differ and the reserved tracks are fewer (1–2 per document), and look for an allocation that changes when the cursor is modelled |
| U4 | Is the **alternate player** (`0x8007F790`) or the **SE/stream second player** (`0x80080A70` masks) ever active in any FF9 PSF? All five measured songs have `0x8007F790 = 0` and 24 ENVX samples/pass. | trace `0x8007F790`/`0x80080A70` stores over all 108 documents; look for a pass with fewer than 24 samples |
| U5 | Why is **`416 Final Battle`'s image unpruned** when the others are pruned to executed code? (`docs/69` already notes 416's anomalous `0x400` appendix.) | compare the PSF generation metadata of 416 with the other 107; check whether 416 was produced by a different tool run |
| U6 | What consumes the **voice-owner array `0x800831C8`**? Nothing in the allocation path reads it; it is probably for the game-facing API. | disassemble the sound-command dispatcher and the stop/init paths for reads |
| U7 | What exactly is `track+0x94` (the "tie/legato" flag that routes a note around the sounding-bit path)? No retail FF9 sequence uses `FE 1A`/`FE 1B` (legato on/off, 0 events in docs/71). | find a document that sets it (trace a store spec on `0x8007BD48:134:94:98`), or read the FE legato handlers and their corpus count |
| U8 | Is the **release-to-KOFF mapping** validated per note? This round validated the KOFF mask *multisets*, not which note requested which KOFF bit. | join the note handler's `player+0x18` writes to the next release pass mask per track bit (the raw material is in the traces) |
| U9 | Can the **EON mask go stale** after a voice handoff without a dirty flag? Measured masks match the SPU exactly, so no stale case occurred. | a synthetic sequence or a trace that observes a handoff with no `0x100` dirty set in between |
| U10 | The **second-player (SE/stream) track array** at `0x8007E3D8` (bits 8..31 of the masks at `0x80080A70`) is decoded only structurally; its input path is not. | trace a document that starts the SE player (none in this corpus so far) or read the message handler `0x8005C8BC` |
| U11 | Does a real game (not a PSF) ever set the FF8-style masks `player+0x0C`/`player+0x08` from the sequence header `+0x28`/`+0x24`? They are 0 in all 108 PSF documents. | inspect a real FF9 game's sound API use, or a document with non-zero header `+0x24`/`+0x28` |

---

## 82.8 Reproduction commands

All commands run from `C:\AI_Work\Akao_Sequencer`; nothing is written into the PSF-SPU-Player checkout
(`AKSEQ_SPU_CACHE` / `PSF_SPU_MCP_STATUS` point into `scratch/verify/psf-cache`).

```powershell
# Environment
$env:AKSEQ_SPU_CACHE = 'C:\AI_Work\Akao_Sequencer\scratch\verify\psf-cache'
$env:PSF_SPU_MCP_STATUS = "$env:AKSEQ_SPU_CACHE\mcp-live.json"
$T = 'C:\AI_Work\PSF-SPU-Player\source\build\mingw32-release\ff8_pc_trace.exe'

# 1. Driver argument trace (60 s; watch-paths: scratch\ff9alloc\watch-alloc.txt,
#    scratch\ff9alloc\watch-fe.txt, scratch\ff9alloc\watch-epilogue.txt).
& $T "FF9PSF\412 Assault of the White Dragons.psf" - 60 `
      scratch\ff9alloc\watch-alloc.txt scratch\ff9alloc\traces\412-60s-args.txt

# 2. Priority-table store trace (spec base:stride:low:high = voiceTable, 8, +4).
Set-Content scratch\ff9alloc\store-prio.txt '8007F798:8:4:8'
& $T "FF9PSF\412 Assault of the White Dragons.psf" - 60 `
      scratch\ff9alloc\store-prio.txt scratch\ff9alloc\traces\412-60s-store-prio.txt

# 3. Player-struct store trace (the struct is at 0x8007F858; 0x80080A10 is the pointer variable).
Set-Content scratch\ff9alloc\store-player2.txt '8007F858:4:0:84'
& $T "FF9PSF\412 Assault of the White Dragons.psf" - 60 `
      scratch\ff9alloc\store-player2.txt scratch\ff9alloc\traces\412-60s-store-player2.txt

# 4. Track voice-index store trace (track array 0x8007BD48, stride 0x134, field +0x118).
Set-Content scratch\ff9alloc\store-voice.txt '8007BD48:134:118:11C'
& $T "FF9PSF\412 Assault of the White Dragons.psf" - 60 `
      scratch\ff9alloc\store-voice.txt scratch\ff9alloc\traces\412-60s-store-voice.txt

# 5. SPU register + 60 Hz snapshot trace.
pwsh -NoProfile -File tools\psf_trace.ps1 `
     -Psf "FF9PSF\412 Assault of the White Dragons.psf" `
     -Out scratch\ff9alloc\traces\412-60s-spu.jsonl -Seconds 60 -Quiet

# 6. Analysis (scratch one-offs, not product tools).
python scratch\ff9alloc\analyze_args.py          # per-function counts
python scratch\ff9alloc\analyze_spu.py           # ENVX occupancy, KON/KOFF/EON counts
python scratch\ff9alloc\replay_alloc3.py         # the full allocator replay (needs args2 + prio)
python scratch\ff9alloc\mask_diff.py             # KON/KOFF/EON multiset cross-check
python scratch\ff9alloc\doc_numbers.py           # every table in this document

# 7. The static importer's per-song numbers.
& build-ui\tools\psfinfo.exe --ff9-import "FF9PSF\205 Hunter's Chance.psf"
```

The exact one-shot scripts are `scratch/ff9alloc/run_args.ps1`, `run_args2.ps1`, `run_stores.ps1`,
`run_player2.ps1`, `run_spu.ps1` and `run_import_census.ps1`. The driver images are extracted with
`python scratch\ff9drums\ff9img.py extract "FF9PSF\416 Final Battle.psf" scratch\ff9alloc\img\416.bin`
and the union analysis is `scratch\ff9alloc\union.py` / `coverage.py`.

---

## 82.9 Verification status of this document

* All addresses and pseudo-instructions in 82.1–82.2 were read from **416 Final Battle**'s complete
  driver image (`scratch/ff9alloc/img/416.bin`, base `0x80010000`, size `0x15CA60`) with Capstone, and
  cross-checked against the pruned documents that execute the same code (`131`, `205`, `409`, `412`):
  every instruction quoted in 82.1/82.2 is byte-identical in all five images, and the regions that are
  nop-filled outside 416 are the never-executed alt/SE path, the reserved-alloc path, the drop path and
  the owned-protection branch (82.1.8's coverage table).
* The image word at `0x800679E8` is the literal SPU base `0x1F801C00`; the player struct address
  `0x8007F858` and the voice-table/cursor offsets were confirmed by the store traces, not assumed.
* The per-song tables and the 42 steal rows come from the 60 s traces produced in this round (2026-10-18)
  under `scratch/ff9alloc/traces/` and `scratch/ff9alloc/analysis/`; `doc-excerpts.txt` keeps the raw
  excerpts quoted in the text.
* Consistency checks that passed: (a) every ageing pass sampled exactly 24 voices (protected branch
  never fires); (b) priority-table writers are exactly {BSS clear, ENVX sampler, allocator stamp};
  (c) **all 7,047 allocation decisions replay exactly** — 7,005 free + 42 steals, 0 violations;
  (d) driver KON/KOFF/EON masks equal the SPU write multisets after the fixed boot writes;
  (e) KON bits − 24 = voice programs in every song; (f) the player "no voice" flag was never written and
  the "steal attempted" flag exactly once per steal; (g) the `FE 10`/`FE 1D` events are present in the
  argument trace exactly where the static census puts them.
* **Honest limits.** The drop path and an explicit equal-priority tie are code-reading only; the
  `FE 10` cursor is measured in two of the five documents that use it; the alternate/SE player paths are
  decoded from 416 but inert in every measured PSF; `416`'s unpruned image is unexplained (U5).
* No product source, test, tool or locale file was changed by this round. The only files written are this
  document and the index row in `docs/README.md`; all probes, traces and images live under
  `scratch/ff9alloc/` and are scratch tools (AGENTS.md §6b: not shipped, not tested, not part of a
  build or verification gate).

---

*Cross-references:* `docs/69` (container), `docs/70` (FF9 driver boot/decoder/timer — §6 was the "allocator
unknown" gap this document closes), `docs/71` (VERSION_3_2 sequence language and census; `FE 10/1D`
names), `docs/72` (collections/arts), `docs/76` (the FF9 input driver the interim converter lives in),
`docs/77` (cross-driver effect matrix — the FF9 "reserved voices" row is now pinned), `docs/78` (the FF8
twin: allocator, the R-list and the offline-simulation proposal this document adapts), `docs/79` §79.14
(FF9 drum/region defaults and the measured per-tick volume chain; its allocator gap is closed here).
