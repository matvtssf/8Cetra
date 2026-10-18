# 78. FF8's dynamic channel allocation — the voice allocator, why it exists, and what a real FF8 output driver must reproduce

This document is the research foundation for **FF8 output**. Today's FF8 support is an *input* driver
(`docs/68`): it reads a VERSION_3_1 sequence and converts it into a static one-track-per-channel FF7
document, which cannot represent what the FF8 driver actually does. The user's words for the next step:

> "the next one will do sort of research to understand FF8's music output and why/how it does its
> dynamic priority channel allocating. We have not yet started to support FF8's output.. but consider
> this a prompt that gets the ball rolling, the research we do here will help us output to FF8's
> driver more accurately when we implement".

So this document answers three questions, with evidence:

1. **How does FF8's music output chain work?** (section 78.1)
2. **Exactly how and why does its driver allocate, steal and reuse the 24 SPU voices dynamically?**
   (sections 78.2 and 78.3)
3. **What must an FF8 output driver reproduce, and what should the interim static FF8→FF7 converter do
   differently?** (sections 78.5 and 78.6)

It extends the earlier FF8 round. `docs/64` §5 decoded the allocator statically and `docs/63` §63.6
measured it through the emulator; **this document re-reads the allocator instruction by instruction,
adds a driver-level argument/store oracle that the earlier round did not use, and corrects two claims
in `docs/61`/`docs/64` that the new measurements contradict** (section 78.4.6). It also supplies the
one thing the corpus lacked: a per-song, per-steal measurement of exactly which voices are taken from
which tracks, and what the driver does when it cannot fit a note.

**Evidence tags.** Every claim carries one:

| tag | meaning |
|---|---|
| **[D]** | design statement / interpretation (the reading this project is adopting) |
| **[M]** | measured in this repository: an oracle trace, the importer's own report, or an existing test |
| **[C]** | code reading: a driver address in `FF8PSF\ff8.psflib`'s flattened base image (or a repo file:line) |
| **[B]** | borrowed from a named external reference (see `docs/66` for the trust ratings) |
| **[U]** | unverified; section 78.7 says what would settle it |

All driver addresses are PSX virtual addresses in the **base image** (text VMA `0x80010000`, text size
`0x190800`; file offset = VMA − `0x80010000` + `0x800`). Song overlays are data at VMA `0x80100000`.

---

## 78.0 Executive summary — ten findings

1. **[C][M]** The allocator is `0x80015FE0`, run **once per music tick (240 Hz)** from the voice-sync
   pass `0x800164D8`, and it is shared by the one BGM player the PSFs use and by an alternate/SE
   player that is inactive in every PSF trace. It is not called per note; notes only leave the track
   state that makes the tick's pass allocate.
2. **[C]** The allocator's three steps are: reuse/flush a voice the track kept this tick; else take the
   **lowest-numbered free voice** (priority word `== 0`); else **steal the voice with the smallest
   signed priority strictly below `0x7FFF`**, tie-breaking to the **lowest voice index**; else the note
   is **dropped** and player flag bit `0x1` is set (`0x80016178`).
3. **[C]** The priority word is not a musical score. It is **the voice's live envelope level (`ENVX`,
   hardware register `0x1F801C0C + voice*0x10`)**. `0x8003E4C4` loads that hardware register through
   the hard-coded base `*(u32*)0x8005669C = 0x1F801C00` and stores it into the voice table. Nothing
   computes a priority from track data: there is **no per-track or per-note priority field anywhere in
   the driver.**
4. **[C][M]** The ageing pass `0x80016344` refreshes every voice's priority from `ENVX` on every tick
   that has voice work, reclaims voices whose envelope reached 0, and only stamps `0x7FFF` for a voice
   the (normally-zero, see 78.2.7) "owned" mask still references. In practice the table is
   "current envelope level" almost all the time, and **`0x7FFF` is only a transient marker written by
   the allocator** (or a genuine full-envelope reading, which happens to have the same value).
   Consequence: the earlier corpus's "an active voice is `0x7FFF` and can never be stolen" is true of
   the comparison instruction but wrong as a description of behaviour — the oracle measures steals of
   voices that were **still keyed on** (203 Martial Law) as well as steals of quiet release tails
   (407 The Legendary Beast, 402 Ride On).
5. **[C][M]** A stolen voice is **detached from every track that references it** (`0x80016280` walks
   both 32-slot track arrays), then **completely reprogrammed from the new track's register cache**
   (`0x80014FFC`: `VOL_L/VOL_R` scaled by the region volume, `PITCH`, `SSA`, `ADSR1`, `ADSR2`,
   `LSAX`, and the dirty word cleared). The victim gets **no key-off**: its sample position/ADSR is
   overwritten and the new note is keyed on by the tick's single KON write. It is a hard cut/inherit,
   not a release.
6. **[C][M]** There is **no permanent track→voice affinity and no per-track minimum guarantee**. A
   *note* gets a voice at its onset; the track's voice field is overwritten by the next allocation, so
   a part's notes can walk across voices (measured: 203 track 26 changed voice 18 times in 10 s). The
   reserved-voice opcodes that could pin a track (`FE 10/11/1D/1E`) exist but have **0 uses in the
   retail corpus** (`docs/63`), so they are not part of the music path.
7. **[M][C]** Why it is needed: **14 of the 84 distinct FF8 songs have more than 24 tracks**, and the
   static importer measures a need for **25–31 non-overlapping channels** on 11 of them (78.3.2). The
   real driver does not have more voices — it **churns voices per note** (every note start keys off
   the old voice and allocates a new one, so a sounding part plus its release tail can occupy two
   voices) and **steals the quietest voice** when all 24 are occupied. Measured peaks in 60 s of
   oracle audio: 24/24 voices with a running envelope in 407, 23 in 203, 21 in 402, 22 in 102.
8. **[M]** Under real pressure the driver sacrifices **quiet envelope tails and quiet held notes**, not
   whole tracks: 407 stole 63 voices in 60 s from tracks 23/24/25/30/31 (all release tails at
   `ENVX` 84–103), 203 stole 11 in 60 s from tracks 4/9/14 (held notes at `ENVX` 3831) to tracks
   25/26/31, 402 stole 2 at `ENVX` 2229/2235. **No note was dropped in any measured song** — the
   "no voice" flag was never set (section 78.4.3).
9. **[D][M]** The current static FF8→FF7 converter's "merge non-overlapping parts, then keep the 24
   busiest tracks and drop the rest" is the wrong model twice over: (a) a part can sound under
   pressure — it loses individual notes, not its channel; (b) "busiest" is not the driver's victim
   rule — the driver takes the **quietest envelope at the moment of the new note**, so long quiet
   notes lose and short loud notes win. Section 78.6 specifies an interim, evidence-based replacement:
   **simulate this allocator offline over the imported note list and bake per-note channel handoffs**.
10. **[D]** Section 78.5 lists what a future native FF8 output driver must reproduce feature by feature,
    including the note-start "release the old voice, then allocate" churn, the per-tick ageing pass,
    the exact tie-breaks, KON/KOFF masks, and what to do when nothing is stealable.

---

## 78.1 The FF8 music output chain

### 78.1.1 One picture

```
  song overlay (sequence + bank + sample collection, VMA 0x80100000)
        |
        |  base image boots, loads the collections (0x80013A5C), starts the sequence (0x80012EAC)
        v
  per-frame callback 0x8001AD60  (once per VBlank; 0x8001AD90 handles the frame counter)
        |
        |  converts elapsed frames into 0..4 music ticks; tick = 240.000 Hz exactly
        v
  tick 0x8001AA28(player)
     for each active track bit (player+0x04):
         decrement event length (+0x62); at 0 -> executor 0x8001BAA8(track, bit)
         decrement sounding length (+0x64); at 0 -> player+0x18 |= bit   (release request)
         fades/LFOs 0x800151C4(track, bit, 0)
        |
        |  (same tick, later)
        v
  voice-sync pass 0x800164D8
     release pass 0x80016A7C -> 0x80016A1C maps track+0xF4 to a voice mask -> KOFF 0x80014DE0
     ageing pass 0x80016344 -> priority[v] = ENVX(v); ENVX==0 => detach 0x80016280
     allocator 0x80015FE0(trackArray, soundingMask, reservedRequests, &outVoiceMask)
         - flush path: 0x800150A8(voice, &track+0xF4) writes the SPU cache
         - allocate/steal: 0x80014FFC(voice, &track+0xF4, regionVol) writes the whole voice
     KON 0x80014DC4(outVoiceMask) at the end of the pass
        |
        v
  SPU: 24 voices x 16 registers 0x1F801C00, main volume 0x1F801D80/82,
       reverb volume 0x1F801D98/9A, reverb base/type from FE 02, deterministic 240 Hz timeline
```

**[C]** Addresses in that diagram are read from the base image; the tick/tick-rate model is
`docs/64` §7 and `docs/61` §61.7.1 (exact 240.000 Hz; never rescale FF8 tempo — the reference
player's apparent 4.17 % is a 25/24 emulator-shell artifact).

**Source of the note data.** The event executor `0x8001BAA8(track, trackBit)` reads one opcode from
`track+0x00` and, for a note, computes the key, sets the track's sounding/event lengths, selects the
articulation/region, and leaves the per-track SPU register cache dirty (`track+0xF8`). **It never
writes `track+0xF4` (the voice index)**; the only writers of that field are the allocator, the two
detach paths and the stop/init routines (`docs/64` §5.5, re-confirmed by the oracle's
`0x80014FFC` argument trace). So the executor says *what* to play; the voice layer decides *where*.

### 78.1.2 The two players and the one voice table

**[C]** There are two `player` structs but one 24-entry voice table (`0x80073CB0`, 24 x 8 bytes):

| object | address | note |
|---|---|---|
| voice table | `0x80073CB0` | entry `+0` u32 (owner bookkeeping), `+4` s16 priority, `+6` unused |
| voice owner array | `0x800772F8 + voice*4` | owner player pointer, written when a voice is programmed |
| BGM track array | `0x80070D60`, 32 x `0x110` | the array every PSF song uses |
| BGM player struct | `0x80073D70`, pointer in `0x80074F08` | masks at `+0x04/+0x08/+0x0C/+0x10/+0x14/+0x18` |
| alt/SE player | ptr `0x80073CA8`, array ptr `0x80073C34`, array `0x80072F70` | inactive in every PSF trace |
| ENVX hardware base | `0x8005669C` = `0x1F801C00` | base pointer used by `0x8003E4C4` |

`track+0xF4` is a **global** hardware voice index 0..23, or **24 = none**, for both players. The
alternate player's 12 slots are pre-seeded with 12..23 at init, but the PSF songs never start it
(`0x80073CA8` stays 0 in every trace, `docs/64` §5.6). For music output the BGM player is the whole
story; the shared table matters only because the allocator always indexes it absolutely.

### 78.1.3 The note-on path, and how a note gets a voice

**[C]** The relevant part of the note handler (`0x8001BDA4` onward) is small:

```
note_path(track, bit, noteByte):
    track.dirty |= 0x4000                    ; 0x8001BD14  (voice setup needed)
    track.eventLen = track[+0x62]
    if track.sounding == 0:                  ; 0x8001BD30, +0x60 == 0: nothing currently sounding
        player.soundingMask &= ~bit          ;   +0x14: this track is no longer sounding
        if track.voice < 24:                 ;   still bound to a voice -> ask for its release
            player.releaseMask |= bit        ;   +0x18
    ...
    if track.sounding != 0:                  ; 0x8001BE88: note starts while another is sounding
        player.voiceOwnerMask |= bit         ;   +0x10: allocator will FLUSH this voice, not allocate
        player.releaseMask |= bit            ;   +0x18
    ...
    if track.sounding == 0:
        player.soundingMask |= bit           ; 0x8001BFB4  +0x14 (normal new note)
    else:
        *(u32*)0x80075038 |= bit             ; 0x8001BFCC  SE-context key-on pending mask
    track.dirty |= 0x13; ...                 ; pitch/volume dirty bits
```

**The model that falls out of this, and that the oracle confirms:**

* A **normal new note** on a track whose previous note has ended (the common case) does *not* keep the
  old voice. It asks for the old voice's release and leaves the track "not a voice owner this tick",
  so the tick's allocator **allocates a new voice for it** (lowest free, else steal). The old voice
  remains occupied by its release tail, ownerless, until `ENVX` reaches 0. **One sounding part can
  therefore hold two voices at once: the new note and the previous note's tail.**
* A note that starts **while the track is still sounding** (`track+0x60 != 0`) keeps the voice: the
  `+0x10` bit makes the allocator take the **flush** path, and no key-on is issued (the note continues
  on the same voice with new pitch/volume state — this is the path ties, slurs and overlapping notes
  take).
* A voice is *programmed* exactly when the allocator allocates it (`0x80014FFC`, one call per
  allocation), and *started* exactly once per tick by the KON mask (`0x80014DC4`).

**[M] Evidence that this is the whole KON population.** For every measured song, the number of
hardware KON/KOFF writes in the SPU trace equals the number of `0x80014DC4`/`0x80014DE0` calls in the
driver trace **plus the boot init writes**: e.g. 203: SPU 289 KON writes / args 288 (+1 boot), SPU 250
KOFF / args 248 (+2 boot); 407: 465/464, 754/752; 102: 183/182, 147/145; 409: 251/250, 232/230;
303: 511/510, 568/566; 402: 473/472, 748/746. KON bit counts differ by exactly 24 (the boot
"all voices" KON) and KOFF bit counts by exactly 48 (two boot "all voices" KOFFs) — so **no musical
key-on or key-off comes from any other code path.** The spurious boot writes are the PSY-Q SPU reset
(`0x80012DD0` / init code) that runs before the song starts.

### 78.1.4 The release path

**[C]** The release pass is `0x80016A7C` (one function; `0x80016A1C` inside it is the mapping
helper). Each tick it turns the players' **release-request masks** into one KOFF write:

```
release_pass():
    outMask = 0                                    # 0x80016ABC
    alt     = *(u32*)0x80073CA8                    # alternate player, 0 in every PSF trace
    altWant = alt ? alt->0x18 : 0                  # s1, alt release requests
    bgmWant = player->0x18                         # s0, BGM release requests
    # the voices the pass may NOT key off: a global exclusion word plus the alt context words
    exclude = ~(*(u32*)0x800772A4 | *(u32*)0x80075028 | *(u32*)0x80075038)

    # stage 1 -- "protected" mapping: only requests also present in player+0x08
    if alt and (altWant & alt->0x08):
        map_tracks_to_voices(altArray, &outMask, altWant & alt->0x08, exclude)
        alt->0x18 &= ~alt->0x08
    if bgmWant & player->0x08:
        map_tracks_to_voices(bgmArray, &outMask, bgmWant & player->0x08, exclude)
        player->0x18 &= ~player->0x08

    # stage 2 -- unconditional: whatever release requests remain are mapped in full, then zeroed
    if alt and altWant: map_tracks_to_voices(altArray, &outMask, altWant, exclude); alt->0x18 = 0
    if bgmWant:         map_tracks_to_voices(bgmArray, &outMask, bgmWant, exclude); player->0x18 = 0

    outMask |= alt->0x0C (0x80075034 pending mask); alt->0x0C = 0
    if outMask: KOFF(outMask)                      # 0x80014DE0, halves at 0x1F801D8C/8E
```

and `0x80016A1C(trackArray, &outMask, wantMask, exclude)` is the mapping helper: for every set
track bit in `wantMask`, if `track+0xF4 < 24`, `outMask |= 1 << track+0xF4`; at the end
`outMask &= exclude`.

**[C][M]** In the PSF image `player+0x08` is **never written non-zero** (measured: the only stores
to `player+0x08` are the BSS clear and the two init/stop routines, all zero, in both 203 and 407), so
**stage 1 never maps anything and stage 2 does all the work**: every tick, all pending release
requests are converted to a KOFF mask from each track's *current* `track+0xF4`. This is why:

* a track whose voice was stolen (`track+0xF4 = 24`) can no longer key anything off — the helper
  skips it, so the victim of a steal never receives a KOFF from its old owner;
* a normal new note does release its previous voice: the note handler sets `player+0x18` for the
  track (see 78.1.3), and the next release pass maps it to that old voice's KOFF.

**[M]** The KOFF population proves the mapping: for every measured song, SPU KOFF bit count equals
the watched `0x80014DE0` argument bit count plus exactly 48 boot bits (78.4.2).

### 78.1.5 What reaches the SPU

**[C]** Per voice, the base image writes only these registers (the voice base is
`0x1F801C00 + voice*0x10`):

| register | writer | source |
|---|---|---|
| `0x1F801C00/02` VOL_L/VOL_R | `0x80014E50` | cached `track+0x10C/0x10E`, scaled by region volume `track+0x10A` when non-zero |
| `0x1F801C04` PITCH | `0x80014E98` | cached `track+0x104` |
| `0x1F801C06` SSA | `0x80014EB0` | cached `track+0xFC` >> 3 |
| `0x1F801C08/0A` ADSR1/ADSR2 | `0x80014F00/0x80014EE8` | cached `track+0x106/0x108` |
| `0x1F801C0E` LSAX | `0x80014ECC` | cached `track+0x100` >> 3 |
| `0x1F801D88/D8A` KON | `0x80014DC4` | allocator's `outVoiceMask` |
| `0x1F801D8C/D8E` KOFF | `0x80014DE0` | release pass |
| `0x1F801D80/82` main volume | init | 0x7FFF each |
| `0x1F801D98/9A`, `0x1F801D90/94` | reverb/noise/pitch-mod | `FE 02` (reverb depth) and track masks `C2/C3/C4/C5/C6/C7` |

The per-tick path is the **cache flush** `0x800150A8(voice, &track+0xF4)`: it reads the dirty mask
`track+0xF8` and writes only the changed registers, then clears the dirty word. `0x800150A8` ignores
its third argument. `0x80014FFC(voice, &track+0xF4, regionVol)` is the allocator's "program the whole
voice" variant: it **clears the dirty word first** (`sw zero,4(a1)`) and then writes all seven
registers unconditionally from the new track's cache. A steal therefore replaces the victim's entire
voice state with the thief's; the victim's tracks are detached and know nothing about it.

The **reverb** is not per-voice in FF8: `C2/C3` maintain a reverb-on track *mask* (`player+0x40`,
`0x8001D424/0x8001D484`) and the tick writes the global reverb volume/type; `FE 02` sets the depth.
The allocator never touches this. For output-driver purposes reverb is part of the tick's global
register update, not part of channel allocation.

---

## 78.2 The allocator, instruction by instruction

### 78.2.1 Entry, arguments, call sites

**[C][M]** `0x80015FE0` is the only allocator.

```
0x80015FE0(trackArray, requestMask, reservedRequestMask, &outVoiceMask)   ; a0 a1 a2 a3
```

Measured call sites in the voice-sync pass (`[M]` from the argument trace: every call has
`ra` = one of these returns, `a0 = 0x80070D60` for BGM, `a3 = 0x801FFF58`, a tick-local out-mask):

| call site | context (the exact mask variant is read from the disassembly; only `0x800167DC` fires for PSF songs) |
|---|---|
| `0x80016600` | alternate player, one of its mask variants |
| `0x80016688` | alternate player, another variant |
| `0x800166DC` | alternate player, flush/release variant |
| `0x80016704` | alternate player, flush/release variant |
| `0x80016794` | BGM, `player+0x08`-gated variant |
| `0x800167DC` | BGM, normal variant — **the one every PSF song uses** |

In the BGM-only path (alternate player absent, `0x80073CA8 == 0`) the call is `0x800167DC` with:

* `a1 = (player+0x04 & player+0x14) & ~(player+0x0C & dirtyMask)` — i.e. the tracks that are
  **active and currently sounding**, minus reserved-voice-releasing tracks. In practice
  `player+0x0C == 0` always (only BSS clear/stop write it), so `a1 = active & sounding` and the
  allocator visits every sounding track every tick. Tracks with `track+0xF8 == 0` are skipped inside
  the allocator, which is what keeps the per-tick cost low.
* `a2 = (a1 & player+0x0C) & ~dirtyMask` = **0** at every measured call, because
  `player+0x0C == 0`. This is the *reserved-voice request* mask; the reserved-voice opcodes
  `FE 10/11/1D/1E` never occur in the retail corpus (`docs/63`), so the reserved branch is dead on
  this corpus. **[U]:** in-game code could set `player+0x0C` through the game-facing API; nothing in
  the PSF image does.
* `a3 = 0x801FFF58` → a stack out-mask; the tick ORs it into its KON mask `a0 = stack[0x10]`.

The allocator is called **once per tick** (measured: 14,962 calls in 60 s = 249.4 calls/s at the
240 Hz tick rate, i.e. 1.04 calls/tick; the few extra come from ticks that also run the alt-player
sites). It is **not** called per note.

### 78.2.2 The state the allocator reads

**[C]** For every track bit in `requestMask` (`s1` = the bit, `s0` = `&track+0x30`, `s3` =
`&track+0xF4`, `s5` = track index):

| field | offset | meaning in the allocator |
|---|---|---|
| dirty flags | `track+0xF8` | **0 → skip the track entirely** (nothing to flush, no voice needed) |
| voice index | `track+0xF4` | 0..23 = hardware voice, 24 = none |
| region volume | `track+0x10A` | third argument to `0x80014FFC` when a voice is programmed |
| global context | `*(u32*)0x8007507C` | if the track bit is set here, cache `+0x10C/+0x10E` (the cached volumes) are zeroed first |
| player owned-this-tick mask | `player+0x10` | tracks to **flush**, not allocate |
| player status flags | `player+0x00` | bit `0x1` = no voice (dropped), bit `0x2` = steal attempted; bit `0x200` is a persistent "driver running" flag |

The voice table is read/written only at `voiceTable[v]+4` (priority) by this path; the allocator also
writes the owner array `0x800772F8[v]` and the global "voice work pending" bit
`*(u32*)(0x8007288+8) |= 0x100` (`0x800161F8..0x8001620C`), which is what schedules the ageing pass
next tick.

### 78.2.3 Exact algorithm (pseudocode)

**[C]** Reconstructed from the disassembly at `0x80015FE0..0x8001627C` (every branch
below corresponds to an instruction at a named address):

```
allocate(trackArray, requestMask, reservedMask, &outMask):
    player   = *(u32*)0x80074F08
    owned    = requestMask & player->0x10          # 0x80016038, stack[0x10]
    bit      = 1
    i        = 0
    while requestMask:                              # runs until every set bit was processed
        if !(requestMask & bit): goto next          # 0x80016048 (skips zero bit positions)
        t = trackArray[i]
        advance_track_lfos(t, bit)                  # 0x80015668
        if t->0xF8 == 0: goto next                 # 0x80016064: nothing dirty, nothing to do
        if *(u32*)0x8007507C & bit:                 # 0x8001606C..0x80016084
            t->0x10E = 0 ; t->0x10C = 0            # volume cache reset for this track
        if owned & bit:                             # 0x80016090 -> 0x80016210
            # the track is registered as owning a voice this tick: FLUSH only
            v = t->0xF4
            if v < 24: flush(v, &t->0xF4)          # 0x800150A8
            goto next
        if reservedMask & bit:                      # 0x8001609C -> 0x800160B0
            # reserved-voice request: voice == track index, no search
            outMask |= 1 << i                       # i == track index (0..31; only <24 is a voice)
            t->0xF4 = i
            goto program_voice                      # NOTE: does not stamp 0x7FFF here
        # normal allocation: first free voice, lowest index first
        v = 0
        while v < 24 and (s16)voiceTable[v].priority != 0: v++
        if v < 24:                                  # 0x800160F8 / 0x800160E0
            outMask |= 1 << v
            t->0xF4 = v
            voiceTable[v].priority = 0x7FFF         # 0x80016120 / 0x800161B4
        else:
            player->0 |= 2                          # 0x80016144: "steal attempted"
            v = steal()                             # 0x80015F4C, see 78.2.4
            if v == 24:
                player->0 |= 1                      # 0x80016170: "no voice" -> note dropped
                t->0xF4 = 24
                goto next
            outMask |= 1 << v
            t->0xF4 = v
            voiceTable[v].priority = 0x7FFF
    program_voice:
        v = t->0xF4
        if v < 24:
            program_full_voice(v, &t->0xF4, t->0x10A)   # 0x80014FFC
            *(u32*)(0x800772F8 + v*4) = player           # voice owner
            *(u32*)(0x8007288+8) |= 0x100                 # schedule ageing pass
    next:
        requestMask &= ~bit                         # 0x80016230/0x80016234
        bit <<= 1 ; i++ ; trackArray += 0x110
    return outMask
```

**[C]** Two details that matter for exactness:

* The **increment is on the `requestMask` copy, not on a track array bound**: the loop always
  advances `trackArray`/`bit` together, so `i` is the track index and the reserved path really sets
  `track+0xF4 = trackIndex` (which is also voice index 0..23 for the BGM array).
* The **dirty word is cleared by `0x80014FFC`**, not by the flush path: `0x80014FFC` begins with
  `sw zero,4(a1)` where `a1 = &track+0xF4`, so `track+0xF8 = 0`. That is what makes a track cheap on
  the ticks when it does not change.

### 78.2.4 The free-voice search order

**[C]** The search is `for (v = 0; v < 24; v++) if ((s16)voiceTable[v].priority == 0) break;`
(instructions `0x800160D0..0x800161B4`; the first iteration is unrolled at `0x800160E0`). **A voice
is free exactly when its priority word is 0.** Any non-zero value counts as occupied — an ENVX
sample in 1..`0x7FFF`, or the allocator's own `0x7FFF` stamp. The lowest index wins, which is why
light songs appear to use voices 0,1,2,... in order and why the set of used voices is usually
`0..N-1`.

**[M]** This is visible in the oracle: the per-song distinct-voice sets are
`0..23` (102, 203, 407, 402), `0..17` (303) and `0..16` (409) — never an arbitrary subset. In 303
(31 tracks, max 15 voices with a running envelope) the allocator never needed voice 18+.

### 78.2.5 The steal rule, victim choice, and tie-breaks

**[C]** `0x80015F4C`:

```
steal():
    bestPriority = 0x7FFF                 # 0x80015F54
    bestVoice    = 24                     # 0x80015F5C
    for v in 0..23:
        p = (s16)voiceTable[v].priority   # 0x80015F70, sign-extended for the compare
        if p < (s16)bestPriority:         # 0x80015F78  slt: STRICTLY less
            bestPriority = (u16)voiceTable[v].priority   # raw value kept
            bestVoice = v                 # 0x80015F8C  first minimum wins
    if (s16)bestPriority == 0x7FFF: return 24        # nothing stealable
    if bestVoice >= 24: return 24
    detach(bestVoice)                     # 0x80015FC4 -> 0x80016280
    return bestVoice
```

So the four exact rules are:

1. **Strictly smallest priority wins** (`slt`). Equal priorities → the **lowest voice index** wins.
2. **A voice with priority `0x7FFF` is never chosen** — the scan initialises `best = 0x7FFF` and only
   strictly smaller values replace it. If every voice is `0x7FFF`, the scan returns 24 ("nothing
   stealable") and the new note is dropped.
3. Priority is compared **signed**. Because ENVX is 0..`0x7FFF` (its maximum is exactly the
   "just allocated" marker) and the only other value is 0, the sign never decides a case in this
   driver — but a replayer should mirror it. **Consequence:** a voice whose envelope is at *maximum*
   samples as `0x7FFF` and is therefore unstealable by the strict comparison; the earlier corpus's
   "active voices are never stolen" is true exactly for full-envelope voices. Voices at any lower
   level (quiet held notes, decaying tails) are stealable — see 78.2.8.
4. The victim is chosen **globally across both players' voices** (one table), with no per-player
   preference.

**[M]** Measured validation of the tie-break, 203 Martial Law 60 s: the priority-table store trace
shows exact ties and the victim order the scan must produce. At 60 s the table held
`priority[1] = priority[2] = priority[3] = 3831`; the driver stole **v1, then v2, then v3** on
consecutive allocations (`seq 2698/2699/2700` in the priority trace), and did the same twice more
(`3270/3271/3272`, `3793/3794/3795`), always with `minNonActive == 3831` before each stamp. Every one
of the 11 steals in 203 and all 63 in 407 had `ruleOK = True` (the victim's pre-stamp priority was the
minimum non-`0x7FFF` value in the table).

**[M]** The "drop" branch (all 24 voices at `0x7FFF`) **never executed** in 60 s of any measured
song: the player status flag word's bit `0x1` was never written (its only writer is `0x80016178`).
Only bits `0x2` (steal attempted) appeared: 203 x11, 402 x2, 407 x63, 0 elsewhere. So on this corpus
the driver always found a victim — because the ageing pass keeps real ENVX values in the table and
only a full-table `0x7FFF` state is unstealable, which cannot persist across an ageing pass.

### 78.2.6 The detach (`0x80016280`)

**[C]**

```
detach(victim):
    for i in 0..31:                                  # BGM array 0x80070D60
        if trackArray[i]->0xF4 == victim: trackArray[i]->0xF4 = 24
    if *(u32*)0x80073CA8:                            # alternate player present
        alt = *(u32*)0x80073C34
        for i in 0..31:                              # the same 32-slot walk, although the alt
            if alt[i]->0xF4 == victim: alt[i]->0xF4 = 24   # array is 12 slots (see 78.7 U11)
    return
```

It touches **only** `track+0xF4`. It does not key anything off, does not clear the voice registers
and does not clear the victim's dirty flags. The victim's tracks are now voice-less; the voice entry
still holds the victim's priority until the caller stamps `0x7FFF` (`0x800160F8` block) and the next
`0x80014FFC` overwrites the whole voice. If the victim's old owner tries to release its note later,
the release pass can no longer map it (`track+0xF4 == 24`), so **the victim is silently cut** — its
last note's tail is not given a KOFF by its old owner.

### 78.2.7 What "priority" actually is — the ENVX sampler

**[C]** `0x8003E4C4(voice, &out)` is 8 instructions:

```
8003E4C4  lui  v0, 0x8005
8003E4C8  lw   v0, 0x669C(v0)      ; v0 = *(u32*)0x8005669C = 0x1F801C00 (image constant)
8003E4CC  sll  a0, a0, 4           ; voice * 16
8003E4D0  addu a0, a0, v0
8003E4D4  lhu  v0, 0xC(a0)         ; v0 = ENVX (0x1F801C0C + voice*16)
8003E4D8  jr   ra
8003E4DC  sh   v0, 0(a1)           ; *out = ENVX
```

**[C]** The image word at `0x8005669C` is literally `00 1C 80 1F` — `0x1F801C00`. So this is a
**hardware read of the voice's current envelope amplitude**, with no driver arithmetic, no decay
model, no musical weighting, no age counter, no volume/expression scaling, no band/priority field.

**[C][M]** The **ageing pass** `0x80016344` (called from `0x8001656C` when the "voice work" bit is
set) is what keeps the table fresh:

```
age(dirtyMask):
    owned = (player->0x04 & player->0x0C) | dirtyMask
    if altPlayer: owned |= (alt->0x04 & alt->0x0C)
    for v in 0..23:
        if owned & (1<<v):
            voiceTable[v].priority = 0x7FFF
        else:
            ENVX = 0x8003E4C4(v)                      ; read hardware
            voiceTable[v].priority = ENVX
            if ENVX == 0: detach(v)                   ; reclaim a silent voice
            else:
                if player->0x08 and track_references(player->0x08, v):
                    voiceTable[v].priority = 0x7FFF    ; "still referenced" (0x80016300)
                if alt and alt->0x08 and track_references(alt->0x08, v):
                    voiceTable[v].priority = 0x7FFF
```

**[M]** Measured: in 203, 407, 409, 102, 303 and 402 the sampler is called **exactly 24 times per
ageing pass** (e.g. 203: 6,912 samples / 288 passes = 24), i.e. the `owned` mask is always 0 and the
"still referenced" branch never runs (its writer PCs `0x80016418`/`0x80016444` appear 0 times in the
priority store traces). The only priority writers in every trace are:

| writer PC | value | count in 203 60 s | meaning |
|---|---|---|---|
| `0x8003E4DC` (inside `0x8003E4C4`) | live ENVX | 6,912 = 24 x 288 | ageing pass refresh |
| `0x800161B4` | `0x7FFF` | 632 | free-voice allocation stamp |
| `0x80016120` | `0x7FFF` | 11 | stolen-voice allocation stamp |
| `0x80011544` | 0 | 24 | BSS clear at boot |

So the priority timeline of a voice is: **allocation stamp `0x7FFF` → (next voice-work tick) live
ENVX → decays as the SPU envelope decays → 0 = free**. `0x7FFF` therefore lasts only until the next
ageing pass — usually a few milliseconds, never longer than one tick with voice work.

### 78.2.8 Why this matters — "0x7FFF active" is not a protection in practice

**[D][M]** The earlier corpus (`docs/61` §61.5.1, `docs/64` §5.4) describes the priority lifecycle as
"active = `0x7FFF`, released = ENVX". That is true of the values written, but as a behavioural model
it is wrong in two ways the oracle makes visible:

1. The ageing pass rewrites **every** voice's priority from `ENVX` on every voice-work tick,
   including voices whose track is still sounding. A held note at a low envelope level is therefore
   a legitimate steal victim. Measured: 203 Martial Law steals **10 of its 11 victims while the
   victim's track was still keyed on** (`wasKeyedOn = True` in the driver argument trace; e.g. v1 was
   keyed on at 12.93 s as a track-4 note, still had no KOFF, and was stolen at 15.46 s with
   `priority = 3831`). These are audible cuts, not tail reclamation.
2. `0x7FFF` is written only by the allocator (and, theoretically, by the ageing pass's referenced
   branch which never fires here). A voice is `0x7FFF` for at most the window between its allocation
   and the next ageing pass, so the "an active voice is never stolen" rule protects a voice for one
   tick at most.

**The correct mental model [D]:** the allocator is an **audibility-aware LRU-ish victim chooser**:
when a new note needs a voice and none is free, it cuts the voice that is currently **quietest in
envelope terms**. Depending on state that is a release tail, a quiet held note, or a duplicate/doubled
part; when it is a held note the driver cuts it mid-note. The user's "dynamic priority channel
allocation" is exactly this: a per-voice score (loudness of the envelope), recomputed every tick.

### 78.2.9 What is *not* a priority

**[C]** There is no musical priority anywhere:

* no track field consulted by the allocator except `+0xF4` (voice) and `+0xF8` (dirty);
* no sequence opcode sets a priority — the `0xFE` sub-opcode space was censused in `docs/63`, and the
  four reserved-voice ops (`FE 10/11/1D/1E`) have **0 occurrences** in the retail corpus;
* volume (`A3`), expression (`A8`) and pan (`AA`) do **not** feed the priority: they are baked into the
  voice's VOL registers *after* the victim decision, so a loud note at envelope level 100 is a more
  likely victim than a quiet note at envelope level 30000;
* no age counter and no hysteresis: equal priorities always break to the lowest voice index, and a
  louder envelope immediately protects a voice on the next tick's ageing pass.

**[U]:** the driver's `+0x0C` mask is never set by the PSF image, so the ageing pass's `owned`
protection and the reserved-voice path are both inert here; whether a *game* (not a PSF) ever sets
them through the sound-library API is unknown (78.7 U2).

### 78.2.10 Voice movement across tracks — the measured picture

**[M]** The argument/store oracle gives an exact per-track, per-voice timeline (voice allocated =
`0x80014FFC` entry, decoded from its `a1` cache pointer). Two facts:

* **Voice index is allocation order, not track order.** In 203 the first note of the intro is on
  track 22, so voice 0 goes to track 22; tracks 23/24/25/26 take voices 1/2/3/4; only later do tracks
  9, 14, 5, 10, 15... get voices 5..18. In 102 the first allocations go to tracks 6, 5, 4, 12, ...
  There is no "track *i* uses voice *i*" rule — not even initially.
* **A track's voice changes at note boundaries.** In 203's first 10 s, track 26 was programmed 19
  times and changed voice 18 times; track 25 11 programs / 10 voice changes; track 22 3 programs /
  2 changes. In 407's first 60 s the busiest tracks (0, 19, 30, 31) each have >120 programs and the
  voices rotate through the whole table.
* **Stability is a consequence of the free scan, not of affinity.** Tracks that play slowly and
  softly often keep landing on the same low voice because it is the lowest free one when their next
  note starts — which is why the earlier flush trace looked like "track keeps its voice". The
  mechanism is per-note allocation with a stable lowest-free result.

This is the single most important correction for the converter (78.6): **the model is one voice per
sounding note plus release tails, not one voice per track.**

---

## 78.3 Why FF8 needs dynamic allocation

### 78.3.1 Track count versus 24 voices

The SPU has 24 voices. FF8 sequences have up to **32 tracks** (`docs/63` census: 1..32 tracks,
**14 songs exceed 24**). A track is monophonic (one sounding note at a time; ties extend, they do not
add a voice), so 32 tracks can ask for at most 32 simultaneous notes — but the driver also keeps
release tails, so the voice budget is tighter than "notes". Measured in 60 s windows (section 78.4):

| song | source tracks | max voices with ENVX > 0 | notes keyed on (KON bits − boot) |
|---|---|---|---|
| 102 Balamb Garden | 26 | 22 | 334 |
| 203 Martial Law | 32 | 23 | 643 |
| 303 Movin' | 31 | 15 | 1,491 |
| 402 Ride On | 27 | 21 | 1,808 |
| 407 The Legendary Beast | 32 | **24** | 1,475 |
| 409 The Extreme | 28 | 12 (first 60 s only) | 584 |

So the pressure is real but intermittent: 407 fills all 24 voices, 203/402/102 come close, and the
songs that fit under the limit (303) never steal. The 24-voice table is shared with the release
tails, which is why a 32-track song can need allocation at a moment when only ~15 notes are sounding.

### 78.3.2 The static converter's own measurements

**[M]** `psfinfo --ff8-import` (today's build-ui, 2026-10-18) reports the merge result per song. The
14 songs with more than 24 source tracks are exactly `docs/63`'s list; the static converter's
"channels needed for non-overlapping parts" (its peak non-overlap requirement) is:

| song | tracks | static merge result | channels needed | what the importer does |
|---|---|---|---|---|
| 102 Balamb Garden | 26 | FAILED | **25** | keeps 24, drops 2 (1 empty) |
| 108 The Landing | 30 | FAILED | 25 | keeps 24, drops 6 |
| 110 Force Your Way | 27 | FAILED | 27 | keeps 24, drops 3 |
| 203 Martial Law | 32 | FAILED | **31** | keeps 24, drops 8 |
| 206 Succession of Witches | 25 | FAILED | 25 | keeps 24, drops 1 |
| 214 Premonition | 26 | FAILED | 25 | keeps 24, drops 2 |
| 303 Movin' | 31 | ok | 23 | merges 8 parts into 23 channels |
| 313 Love Grows | 26 | FAILED | 26 | keeps 24, drops 2 |
| 317 Dance with the Balamb-Fish | 28 | FAILED | 28 | keeps 24, drops 4 |
| 402 Ride On | 27 | ok | 23 | merges 4 parts into 23 channels |
| 406 The Castle | 28 | FAILED | 28 | keeps 24, drops 4 |
| 407 The Legendary Beast | 32 | FAILED | **29** | keeps 24, drops 8 |
| 409 The Extreme | 28 | FAILED | **26** | keeps 24, drops 4 |
| 412 Overture | 27 | ok | 20 | merges 7 parts into 20 channels |

(11 of the 14 cannot be merged statically; 303/402/412 can because their parts only overlap within
23/23/20 channels.)

**[M] Correction to the task brief.** The mission summary quotes "102 needs 25, 203 needs 31, **409
needs 40**". The first two are reproducible today; **409 measures 26, not 40**, and 40 is not
physically possible for a 28-track monophonic sequence with 24 SPU voices *and* a 28-track source
(the earlier `docs/68` §68.7 also records 26). The 40 figure is most likely from a different metric
or an earlier importer revision; treat it as superseded, with the caveat in [U] 78.7 U8.

What this means: the static converter is not "slightly lossy" on 11 songs — it **drops 1–8 whole
tracks**, because a static channel cannot be shared by overlapping parts. The real driver never does
that: it keeps every part in the mix and cuts **individual notes** (or their tails) at the moments
of contention.

### 78.3.3 What the driver does under pressure — measured

**[M] 407 The Legendary Beast, 45.1–59.4 s.** 63 steals in 60 s, all from release tails of the same
small group of tracks, rotating with a ~4.3 s musical period. Each steal:
victim's priority 84–103 (a tail at the end of its release) or 5665 for one longer tail, always the
unique minimum of the table (`ruleOK = True`), victims v4/v9/v10/v11/v13/v14/v15/v16/v18/v19/v20/v21/
v22/v23, new owners tracks 23/24/25/30/31 (and sometimes the *same* track stealing back its own old
tail). Example tick (driver argument trace, 45.1106 s):

```
80015F4C a0=18 a1=80073D70 ra=80016150      ; steal scan (a0 is stale, no arguments)
80016280 a0=0B a1=80073D70 ra=80015FCC      ; detach victim voice 11
80014FFC a0=0B a1=800728E4 ra=800161D8      ; program voice 11 from track 25's cache
... repeated for voices 10->track 30, 9->track 31 ...
80014DC4 a0=0001BF58 a1=0 ra=800169F0       ; KON: bits {3,4,6,8,9,10,11,12,13,15,16}
```
A priority-table excerpt for the same process (store trace; `<pc> <addr> <value> <voice>` with
`addr = 0x80073CB0 + voice*8 + 4`; `8003E4DC` = the ENVX sampler, `800161B4` = a free-voice allocation
stamp, `80016120` = a **stolen**-voice allocation stamp). This is the ageing pass that immediately
preceded the three steals:

```
8003E4DC 80073CFC 00001621 9        ; ENVX(v9)  = 5665
8003E4DC 80073D04 00000061 10       ; ENVX(v10) = 97
8003E4DC 80073D0C 00000060 11       ; ENVX(v11) = 96   <- table minimum
8003E4DC 80073D14 00000000 12
8003E4DC 80073D24 00006D93 14
8003E4DC 80073D3C 000054FC 17
...
800161B4 80073CCC 00007FFF 3        ; free-voice allocations: v3, v4, v6, v8, v12, v13, v15, v16
...
80016120 80073D0C 00007FFF 11       ; STEAL: v11 (ENVX 96) -> 0x7FFF
80016120 80073D04 00007FFF 10       ; STEAL: v10 (ENVX 97) -> 0x7FFF
80016120 80073CFC 00007FFF 9        ; STEAL: v9  (ENVX 5665) -> 0x7FFF
```

The scan order is exactly "strictly smallest first": 96, then 97, then 5665. The same group repeats
every ~4.3 s of the loop, which is why the victim set and the victim values are identical each time.

**[M] 203 Martial Law, 15.5–31.0 s.** 11 steals, in three groups of three plus one, from **held notes**
(track 4 -> voice 1, track 9 -> voice 2, track 14 -> voice 3; `priority = 3831`), stolen by tracks
31, 25 and 26 as a new section enters. The tie is explicit: after the first steal the table showed
`priority[2] = priority[3] = 3831`, so the next two steals took v2 then v3 (lowest index on equal
priority), exactly as the `slt` scan predicts. These victims had no KOFF since their key-on, i.e. the
driver **cut still-sounding notes**, not tails.

**[M] 402 Ride On, 46.218 s.** Two steals, victims v15 (ENVX 2229) and v9 (2235), both release tails
(KOFF 118 ms earlier), new owners tracks 19 and 21 — the moderate-pressure case: only 15 notes are
sounding but all 24 voices are occupied by tails.

**[M] No drops.** In 60 s of all six songs the "no voice" flag (`player->0 + 0x1`) was never written;
the steal fallback always found a victim. `docs/61`'s "failure drops the note" is a real code path,
but it did not execute on this corpus.

### 78.3.4 Doubling / alias tracks

**[M]** 11 songs contain **alias tracks** (`docs/63` §63.6.4): a track whose stream is a short
program/pan setup followed by a backward `FE 06` jump into another track's note stream. It is not a
duplicate the driver folds away — it executes the target's notes as an **independent voice** with
its own program and pan. The measured proof is 215 Wounded: 17 tracks = 9 unique streams + 8 alias
copies; unique-stream notes 177, expected activations with the aliases 177 x 17/9 = 334, measured
**346** (+3.5 % frame quantisation). Under pressure those doubled parts are legitimate steal
victims like any other voice, but they are also the cheapest to lose (the same line still sounds on
the original track), which is why the static importer's "drop alias first" heuristic usually sounds
acceptable even though it is not what the driver does.

**[D]** For an FF8 output driver, an alias track is simply a track: no special handling is required.
For the interim static converter, aliases must count as independent note streams when simulating the
allocator (they are heard twice in the real song).

### 78.3.5 Minimum guarantees per track — none

**[C][M]** Nothing reserves a voice for a track. The only "reservation" mechanisms are:

* the reserved-voice path (`FE 10/11/1D/1E` -> `track+0xF4 = track index`): present, **0 uses in the
  retail corpus**, and only reachable if `player+0x0C` is set, which the PSF image never does;
* the alternate player's pre-seeded voices 12..23: irrelevant to BGM songs;
* the transient `0x7FFF` stamp: one tick of protection.

So a future output driver must not promise "every track gets a voice"; it must reproduce the
victim rule and expose which notes were cut (the user's "dynamic channel priority" means exactly that
tracks are *not* guaranteed channels).

---

## 78.4 Oracle measurements

### 78.4.1 Method

Three independent headless measurements, all outside the product build (`scratch/ff8/driver/`):

1. **Driver argument trace** (`ff8_pc_trace.exe` args mode in the PSF-SPU-Player checkout, entering at
   watched function PCs, with a 60 Hz `MARK <samplePos>` line). Watched:
   `0x80015FE0` allocator, `0x80015F4C` steal, `0x80016280` detach, `0x80014FFC` voice program,
   `0x80014DC4` KON, `0x80014DE0` KOFF, `0x80016344` ageing, `0x8003E4C4` ENVX sampler,
   `0x800150A8` flush, `0x8001BAA8` executor, `0x8001AA28` tick, `0x80016300` reference helper.
   `0x80014FFC`'s `a1` is `&track+0xF4`, so `(a1 - 0x80070D60 - 0xF4) / 0x110` is the track index —
   that is how the track→voice timeline below was obtained.
2. **Priority-table store trace** (`ff8_pc_trace.exe` store mode, spec `80073CB0:8:4:8`): every write
   to `voiceTable[v].priority`, with PC and value. This is the audit trail for the steal rule (the
   pre-stamp value of the victim is visible).
3. **Player-flag store trace** (spec `80073D70:4:0:4`): every write to `player+0x00`, which contains
   the "steal attempted" (`0x2`) and "no voice" (`0x1`) flags.
4. **SPU register trace** (`tools/psf_trace.ps1` -> `psf_spu_trace.exe` JSONL: undecimated register
   writes + 60 Hz voice snapshots with `envx`). Gives KON/KOFF masks, ENVX snapshots, the maximum
   voices with a running envelope, and audible-rekey candidates.

Runs: 60 s per song for 102/203/303/402/407/409, plus a 30 s window for cross-checks. Repro commands
are in section 78.8; the analysis scripts are `alloc_analyze.py`, `prio_analyze.py`,
`spu_alloc_analyze.py` (scratch tools — **not** product tools, and not reviewed for reuse).

### 78.4.2 Per-song results (60 s)

| song | source tracks | max voices ENVX>0 | KON writes / bits¹ | KOFF writes / bits¹ | voice programs | steal attempts | drops | "audible rekeys"² | voices used |
|---|---|---|---|---|---|---|---|---|---|
| 102 Balamb Garden | 26 | 22 | 183 / 358 | 147 / 367 | 334 | 0 | 0 | 4 / 358 | 24 |
| 203 Martial Law | 32 | 23 | 289 / 667 | 250 / 596 | 643 | **11** | 0 | 12 / 667 | 24 |
| 303 Movin' | 31 | 15 | 511 / 1515 | 568 / 1559 | 1,491 | 0 | 0 | 103 / 1515 | 18 |
| 402 Ride On | 27 | 21 | 473 / 1832 | 748 / 2219 | 1,808 | **2** | 0 | 236 / 1832 | 24 |
| 407 The Legendary Beast | 32 | **24** | 465 / 1499 | 754 / 2101 | 1,475 | **63** | 0 | 67 / 1499 | 24 |
| 409 The Extreme | 28 | 12³ | 251 / 608 | 232 / 630 | 584 | 0 | 0 | 1 / 608 | 17 |

¹ The SPU trace includes the boot "all voices" writes: exactly **+24 KON bits** and **+48 KOFF bits**
over the driver argument trace in every song (203: 667−643 = 24, 596−548 = 48; 407: 1499−1475 = 24,
2101−2053 = 48; and so on for all six). Stronger still, **KON bits − 24 equals the voice-program count
exactly in every song** (102: 358−24 = 334; 203: 667−24 = 643; 303: 1515−24 = 1491; 402: 1832−24 =
1808; 407: 1499−24 = 1475; 409: 608−24 = 584) — every allocated voice is keyed on, once. That
arithmetic is the proof that **all musical key-ons and key-offs come from the two watched driver
functions** and nothing else writes them.
² "Audible rekey" = a KON lands on a voice whose previous 60 Hz snapshot had `ENVX > 0`. This is an
*upper bound* for steals, not the count: it includes same-track retriggers and snapshot-resolution
false positives. It is exactly the metric `docs/63` §63.6.3 called "steal candidates" (its numbers
12 in 203, 67 in 407, 1 in 409 match this table), so the earlier doc's numbers should be read as
upper bounds, not steals.
³ 409's first 60 s is the sparse intro; the song's dense part is later (its static import needs 26
channels over the whole 3,856 s expansion). Do not read 12 as the song's peak.

### 78.4.3 Steal-by-steal validation

**[M]** Combining the argument trace (victim, previous owner, keyed/released state, new owner) with
the priority store trace (the exact pre-stamp values) gives the following table. "RuleOK" means the
victim's pre-stamp priority equalled the minimum priority in the whole table excluding `0x7FFF`.

*203 Martial Law — 11 steals in 60 s*

| time (s) | victim | pre-stamp priority | previous owner | state at steal | new owner |
|---|---|---|---|---|---|
| 15.457 | v1 | 3831 | track 4 | keyed on (no KOFF) | track 31 |
| 19.300 | v1 | 3831 | track 4 | keyed on | track 25 |
| 19.300 | v2 | 3831 | track 9 | keyed on | track 26 |
| 19.300 | v3 | 3831 | track 14 | keyed on | track 31 |
| 23.151 | v1,v2,v3 | 3831 | tracks 4,9,14 | keyed on | 25,26,31 |
| 26.994 | v1,v2,v3 | 3831 | tracks 4,9,14 | keyed on | 25,26,31 |
| 30.837 | v3 | 3828 | track 14 | released (KOFF at 30.84) | track 31 |

Every victim was the unique minimum or the lowest-index member of an explicit tie; the scan order
v1 → v2 → v3 within one tick is the documented lowest-index tie-break.

*407 The Legendary Beast — 63 steals in 60 s (excerpt)*

| time (s) | victim | pre-stamp priority | state | new owner |
|---|---|---|---|---|
| 45.111 | v11 | 96 | release tail (KOFF 44.76) | track 25 |
| 45.111 | v10 | 97 | release tail (KOFF 44.76) | track 30 |
| 45.111 | v9 | 5665 | longer release tail | track 31 |
| 45.925 | v4 | 103 | release tail | track 31 (its own old tail) |
| 46.201 | v20 / v19 | 87 / 88 | release tails | tracks 30 / 31 |
| 47.032 | v14 / v13 | 93 / 94 | release tails | tracks 30 / 31 |
| 47.578 | v23 / v22 / v20 / v14 | 84 / 85 / 87 / 93 | release tails | tracks 24/25/30/31 |

The full list is in `scratch/ff8/driver/analysis/407-prio60.txt`; the pattern (same victims, same
values, rotated every ~4.3 s section) repeats to the end of the 60 s window.

*402 Ride On — 2 steals*

| time (s) | victim | priority | state | new owner |
|---|---|---|---|---|
| 46.218 | v15 | 2229 | release tail (KOFF 46.10) | track 19 |
| 46.218 | v9 | 2235 | release tail (KOFF 46.10) | track 21 |

*102, 303, 409: no steals.* 409's peak envelope occupancy in 60 s is 12, 303's 15, 102's 22; the
lowest-free scan always found a silent voice.

### 78.4.4 Register-write excerpts

**[M]** Reproductions of the raw oracle output (trimmed), useful as the shape of the evidence:

Driver argument trace, 407 at 45.1106 s (one tick: KOFF of the previous release, ageing detaches,
eight fresh allocations, three steals, one KON):

```
45.1106 80014DE0 a0=00000004  a1=801FFF68 ra=80016C0C    ; KOFF voice 2
45.1106 80016280 a0=00000003  a1=80073CCC ra=800163E4    ; ageing detach v3
... (silent voices reclaimed) ...
45.1106 80014FFC a0=00000003  a1=80070E54 ra=800161D8    ; fresh: voice 3 <- track 0
45.1106 80014FFC a0=00000008  a1=80071184 ra=800161D8    ; fresh: voice 8 <- track 3
... (tracks 0,1,2,3,12,15,23,24) ...
45.1106 80015F4C a0=00000018  a1=80073D70 ra=80016150    ; steal scan
45.1106 80016280 a0=0000000B  a1=80073D70 ra=80015FCC    ; detach victim 11
45.1106 80014FFC a0=0000000B  a1=800728E4 ra=800161D8    ; PROGRAM voice 11 <- track 25
45.1106 80015F4C ... (twice more: v10 <- track 30, v9 <- track 31)
45.1106 80014DC4 a0=0001BF58  a1=0        ra=800169F0    ; KON
```

Priority-table store trace (spec `80073CB0:8:4:8`; `<pc> <addr> <value> <voice>`, `addr =
0x80073CB0 + voice*8 + 4`). The three steals at 45.11 s happen immediately after this ageing pass:

```
8003E4DC 80073D0C 00000060 11       ; ageing: priority[v11] = ENVX 96   (table minimum)
8003E4DC 80073D04 00000061 10       ;         priority[v10] = ENVX 97
8003E4DC 80073CFC 00001621 9        ;         priority[v9]  = ENVX 5665
800161B4 80073CCC 00007FFF 3        ; free-voice allocations (8 of them this tick)
...
80016120 80073D0C 00007FFF 11       ; steal stamp: v11 taken (0x80016120 = steal path)
80016120 80073D04 00007FFF 10       ; steal stamp: v10 taken
80016120 80073CFC 00007FFF 9        ; steal stamp: v9 taken
```

Each `0x80016120` line is followed by a `0x80014FFC` program event for that voice in the argument
trace (v11 <- track 25, v10 <- track 30, v9 <- track 31). The two `0x7FFF` writers are the two
allocator stamp sites: **`0x80016120` = the steal path, `0x800161B4` = the free/reserved path**
(78.2.3). In the 407 60 s trace the stolen-voice stamps are the 63 writes at `0x80016120` and the
free-voice stamps the 1,412 writes at `0x800161B4`; the same split reproduces every other song's
steal count exactly.

SPU trace, register census and masks (407, 60 s): 17,582 writes, exactly
`KEYON_LO = KEYON_HI = 465`, `KEYOFF_LO = KEYOFF_HI = 754`; KON masks are chords, e.g.
`0x0001BF58` = voices {3,4,6,8,9,10,11,12,13,15,16} at the 45.11 s tick and
`0x00019F40` = voices {6,8,9,10,11,12,15,16} at 45.18 s.

### 78.4.5 Where "priority" is visible from outside

**[M]** The user asked whether a priority-visible pattern exists. The audio-observable consequences
are:

* **Voice index is allocation order** (78.2.10), so a listener cannot infer a part from a channel.
* **High-index, late-starting tracks steal from low-index quiet tracks** (203: tracks 31/25/26 take
  voices from tracks 4/9/14 at the section change; the same three every loop, deterministic).
* **Quiet release tails die first** (407: victims' ENVX 84–103 vs the table's active voices).
* **A track can steal back its own tail** (407: tracks 30/31 "victims v10/v20/... prevOwner 30/31
  -> newOwner 30/31"), which is the driver reclaiming its own previous note's voice immediately.
* **Doubled/alias parts** are ordinary candidates (they sound twice until stolen once).

For the UI of a future replayer, this means the "channel view" should show **per-note** voice
assignment (a note's `track`, then the `voice` it was granted, then what it stole and from which
track), not a static track row. `docs/64` §5.5's track→voice flush table is the wrong visual model.

### 78.4.6 What the oracle corrects in docs/61, docs/63 and docs/64

| earlier claim | status after this round | evidence |
|---|---|---|
| "`0x7FFF` = active, ENVX = released; the `0x7FFF` voices are never stolen" (`docs/61` §61.5.1, `docs/64` §5.4) | **Code reading correct, behavioural model wrong.** The ageing pass overwrites every voice with ENVX every voice-work tick; measured steals include still-keyed-on notes (203: 10 of 11). `0x7FFF` is a one-tick transient. | priority store trace (24 ENVX samples per ageing pass; zero referenced-branch writes) + argument trace `wasKeyedOn` |
| "a track keeps its hardware voice across its notes until it is stolen" (`docs/64` §5.5) | **Only true while a note sounds or for same-voice continuations.** A normal new note releases the old voice and allocates a new one; measured 18 voice changes in 10 s on 203 track 26. | `0x80014FFC` a1 decoded to track index |
| "steal candidates: 12 in 203, 67 in 407, 1 in 409" (`docs/63` §63.6.3) | These are **audible-rekey upper bounds**, not steal counts. The real allocator steals are **11 in 203, 63 in 407, 0 in 409** (60 s) and 2 in 402. | priority store trace pre-stamp values + flags |
| "the allocator may drop the note when nothing is stealable" (`docs/61`) | Code path real, **0 executions in 60 s of six songs**; the `0x1` flag was never written. | player flag store trace |
| "`track+0xF4` is the sole voice state" | Yes, but the note layer uses `player+0x14` (sounding), `player+0x18` (release request), `player+0x10` (flush-vs-allocate per tick), and the shared context block `0x80075028`/`0x80075038`; the allocator's `requestMask` = active & sounding tracks. | disassembly + measured masks (`a1 = 0x00684001` etc.) |
| "`0x80015FE0` also stamps `0x7FFF` on the reserved path" | The reserved path at `0x800160C0` jumps past the stamp; it relies on later passes. Untested on the corpus (0 uses) — marked [U]. | disassembly 78.2.3 |
| the reserved-voice opcodes are part of the channel story | **0 occurrences in the retail corpus**; the path is inert here. | `docs/63` FE census |

### 78.4.7 What the oracle could not settle

* The **exact per-note trigger** of `player+0x10`/`+0x14`/`+0x18` writes is disassembled and
  consistent with the model above, but the masks are written by many paths; the argument trace
  cannot label every bit. Section 78.7 lists what would settle the remaining edges.
* The steal scan is measured through the priority table (the same table the code reads), so the rule
  is settled. Whether a given `0x7FFF` stamp came from the free scan or the steal path is known from
  the writer PC (`0x800161B4` vs `0x80016120`), and the counts match the observed steal counts — but
  the two paths write the same value, so only the PC distinguishes them.

---

## 78.5 What a future FF8 output driver must reproduce

This is the checklist for the FF8 **output** driver (the thing the user wants next), written against
the measured behaviour. Each item names evidence.

**R1. One 24-entry voice table, shared, with a `priority` word per voice.** `[C]` `0x80073CB0`;
entries 8 bytes, `+4` = s16 priority, `0` free, `0x7FFF` just-allocated.

**R2. Per-voice `track+0xF4` voice index and `24` = none**, global across players; `track+0xF8` dirty
cache word. `[C]`

**R3. Tick model:** 240 ticks/s exactly; the voice sync runs once per tick after the sequencer's
per-track event pass; **one KON write per tick that allocated anything**, carrying the OR of all
voices allocated in that tick. `[C]` `docs/61` §61.7.1. (Measured: 183 KON writes in 60 s of 102
against 14,962 tick invocations — the write is absent on ticks with nothing to key on.)

**R4. Ageing pass before allocation on every tick that has voice work:**
`priority[v] = live envelope level of voice v`; `ENVX == 0` ⇒ detach; `owned`/referenced masks map to
`0x7FFF` only if the (inert in PSF) masks say so. `[C][M]` 78.2.7.

**R5. Allocation request mask** = tracks that are active and currently sounding (`player+0x04 & +0x14`),
minus tracks flagged as keeping their voice this tick (`player+0x10`); only tracks with dirty voice
state participate. `[C]`

**R6. Per track bit, in ascending index order:**
  1. if the track keeps its voice this tick → flush only (write changed SPU registers), no KON;
  2. else if a reserved-voice request is pending → `track+0xF4 = track index` (never occurs in the
     retail corpus; implement for completeness or explicitly mark unsupported);
  3. else scan v = 0..23 for `priority[v] == 0` → allocate;
  4. else scan for the strictly smallest signed priority `< 0x7FFF`, lowest index on ties → steal;
  5. else set the "no voice" flag and drop the note (`track+0xF4 = 24`). `[C]`

**R7. On a steal:** detach the victim from every track in both arrays (`track+0xF4 = 24`), then
reprogram the voice **entirely** from the new track's cache: VOL_L/VOL_R (region-volume scaling when
`track+0x10A != 0`), PITCH, SSA, ADSR1, ADSR2, LSAX; clear the new track's dirty word; stamp
`priority = 0x7FFF`. Do **not** key off the victim and do **not** let its old track release it. `[C]`

**R8. KON = OR of all voices allocated this tick**, written once at the end of the voice sync (the
driver writes low and high halves at `0x1F801D88/D8A`). KOFF = release pass mask
(`0x1F801D8C/D8E`). `[C][M]`

**R9. Release:** a new note on a track that still holds a voice requests that voice's key-off
(through `player+0x18`, mapped track→voice at release time — 78.1.4); a track whose voice was
stolen has no mapping and its release is silently lost. `[C]`

**R10. Selection/articulation/envelope:** the allocator is independent of the bank, but a programmed
voice must carry the region-selected articulation's sample/loop/ADSR plus the sequence's ADSR edits
and the region volume — exactly the values `0x8001B42C`/`0x8001B690`/`0x80014FFC` compose in the real
driver. `[C]` `docs/62`, `docs/64` §3.5.

**R11. Determinism:** allocation depends on the *tick* order of note starts and on envelope levels,
so a replayer that runs notes on a different tick (e.g. resampled tempo) will make different steal
decisions. Replay at the driver's 240 Hz tick, with the same event order, and only then compare
against the oracle.

**R12. Drop-and-report:** when the steal scan finds nothing (`min == 0x7FFF`), drop the note, set the
flag, and expose the drop in the UI. (It did not happen in 60 s of six songs, but it is the code's
contract.)

**R13. Reserved voices:** if ever implemented, note the unverified detail that the reserved path does
not stamp `0x7FFF` itself (78.7 U4).

**R14. Serialisation/replay target:** the native replayer must produce, for each note, the same
`(track, voice, key, key-on tick)` quadruple as the oracle on the song fixtures. That is a hard,
testable oracle: `ff8_pc_trace` gives the ground truth for all 86 fixtures.

**Acceptance test for R14 (concrete):** for 102/203/407/409, run the replayer and compare
(a) per-tick KON masks (bit-for-bit, from `0x80014DC4` argument trace) and (b) the sequence of
`(voice, track)` allocations from `0x80014FFC`. Allow divergence only where the replayer's envelope
model produces a different ENVX by more than one tick's decay. **[D]** This is the strongest
reproduction test available and should be the gate for "FF8 output is implemented".

### 78.5.1 Pseudocode for a native allocator (product side)

```
struct VoiceSlot { int priority; int ownerPlayer; };       // priority: 0 free, 0x7FFF just allocated, else ENVX
struct AllocResult { uint32_t keyOnMask; int steals; int drops; };

AllocResult tickVoiceSync(Song& song, uint32_t nowTick) {
    AllocResult r{};
    // 1. release pass
    for (Note& n : song.notesEndingAt(nowTick)) {
        VoiceSlot& v = song.voice[n.voice];
        if (n.voice < 24) song.keyOffMask |= 1u << n.voice;
    }
    // 2. ageing
    for (int v = 0; v < 24; ++v) {
        if (song.voice[v].priority == 0) continue;
        int env = song.renderer.envelopeLevel(v);             // the same level the SPU engine computes
        if (env == 0) { detachAllTracks(song, v); song.voice[v].priority = 0; }
        else          { song.voice[v].priority = env; }
    }
    // 3. allocation for every sounding track that needs a voice
    for (int t = 0; t < 32; ++t) {                            // ascending track index
        Track& tr = song.tracks[t];
        if (!tr.active || !tr.sounding) continue;
        if (!tr.cacheDirty) continue;
        if (tr.keepsVoiceThisTick) { flushCache(tr); continue; }
        int v = -1;
        for (int i = 0; i < 24; ++i) if (song.voice[i].priority == 0) { v = i; break; }
        if (v < 0) {
            r.steals++;
            int best = 0x7FFF, victim = -1;
            for (int i = 0; i < 24; ++i) {
                int p = (int16_t)song.voice[i].priority;
                if (p < (int16_t)best) { best = p; victim = i; }   // strictly less -> lowest index on ties
            }
            if (best == 0x7FFF || victim < 0) { r.drops++; tr.voice = 24; continue; }
            detachAllTracks(song, victim);
            v = victim;
        }
        tr.voice = v;
        song.voice[v].priority = 0x7FFF;
        programVoice(song, v, tr);                           // all 7 SPU registers from tr cache
        r.keyOnMask |= 1u << v;
    }
    return r;
}
```

The one deliberate abstraction: the product computes the "envelope level" from its own renderer
instead of reading a hardware `ENVX` register. **[D]** `docs/61`/`docs/64` already reached this
conclusion; what is new here is that the level must be sampled **every voice-work tick for every
voice**, including voices owned by sounding tracks (the `0x7FFF`-protection model would sound wrong).

---

## 78.6 Interim: what the static FF8→FF7 converter should do instead

The FF8 input path (`docs/68`) is staying for now; the user's target is the native FF8 output driver,
but the static converter must stop lying about >24-track songs in the meantime. This section states
today's behaviour, the evidence against it, and a concrete replacement that uses the allocator model
above.

### 78.6.1 Today's behaviour (`docs/68` §68.3, `[M]` re-measured)

1. Alias tracks are **inlined** (`akao_ff8_import.cpp` lines 1270–1285, 1861–1894): the alias track's
   own output channel replays the target's note stream with the alias track's program/pan — i.e. it
   *is* the driver's doubling voice when it fits. When the song has more than 24 tracks, alias
   duplicates are the **first** tracks dropped (`stats.droppedAliasTracks`), then the rest is
   consolidated.
2. Parts that do not overlap in time are grouped onto shared channels, with a full "handoff reset"
   before each next part (volume/expression/pan/transpose/ADSR/LFOs/reverb/noise/slur/portamento).
3. If the overlap needs more than 24 channels, it **keeps the 24 tracks with the most notes and
   drops the rest**, reporting the count.

### 78.6.2 Why that is wrong for the measured driver

* **Pressure is per note, not per track.** The driver never loses a part: it loses *notes* (cuts a
  victim's note or tail) and every part keeps sounding at other times. Dropping 8 whole tracks in
  203/407 removes parts the real driver keeps sounding for most of the song — it only ever takes
  *individual notes* away from them (in 203 the losers are quiet tracks such as 4/9/14, which still
  play between steals).
* **The victim rule is "quietest live envelope now", not "fewest notes".** "24 busiest tracks"
  systematically keeps busy short-note tracks (which free voices quickly anyway) and drops slow quiet
  ones (which are the driver's preferred victims but also usually audible much of the time).
* **Release tails are part of the budget.** One part can occupy two voices (note + tail). A static
  merge that only looks at note windows (as today) measures the score's overlap, not the driver's
  occupancy: the driver's 24-voice table counts tails too, so it can be full (24) while only ~15
  notes are sounding — which is exactly when it steals. The converter's channel count is not the
  same quantity as the driver's occupancy.
* **Alias tracks are real second voices** (78.3.4) and should be counted as such when simulating,
  even though dropping them is a good fallback if the simulation cannot fit.

### 78.6.3 Proposed interim algorithm — offline allocator emulation ("priority-aware channeling")

Instead of merging then dropping, **run the real allocator over the imported note list and bake the
per-note channel handoffs into the FF7 sequence.** This is entirely possible statically: the note
onsets, durations (sounding lengths), articulation, ADSR and volume/expression/pan trajectory are all
known at import time, and the only runtime state the allocator needs is an envelope level, which the
importer can estimate deterministically.

```
assignChannels(importedSong):
    slots[24] = { priority: 0, noteEndTick: 0 }     # 0 = free; else estimated envelope level
    # all source tracks become *note streams*, not channels; keep track metadata per note
    for note in importedSong.notes sorted by (startTick, trackIndex, noteIndex):
        advance every slot's estimated envelope to note.startTick   # decay/release model
        if note.legatoContinuation:                 # note starts while its track is still sounding
            ch = note.track.currentChannel          # real driver keeps the voice, no KON
            emit pitch/volume change on ch (no program change when the articulation is unchanged)
        else:
            ch = -1
            for c in 0..23:                         # lowest free voice, free == priority 0
                if slots[c].priority == 0: ch = c; break
            if ch < 0:
                # steal the quietest slot: strictly smallest estimated level < 0x7FFF,
                # lowest index on ties (78.2.5)
                ch = argmin_c slots[c].priority among slots[c].priority < 0x7FFF
                if no candidate: drop note, count it, continue
                emit handoffReset + state for the new note on ch   # cuts the victim
                count a steal event
            emit handoffReset (only when the channel's previous state differs), then
            emit A1/A3/A8/AA/ADSR/... for this note's track state, then the note
            slots[ch] = { priority: envelopeEstimate(note, at onset), noteEndTick: note.endTick }
    report: notes assigned, notes cut by steals, notes dropped, channels used, per-song peak
```

Key points:

* **Channel handoff must be complete** because one FF7 channel carries different FF8 tracks over
  time: program (`A1` is already baked per note), volume/expression/pan, transpose/octave (the note
  keys are baked), ADSR edits, LFO on/off, reverb/noise/pitch-mod on/off, slur/portamento state. The
  existing handoff reset (`docs/68` §68.3 step 2) is the right seed, but it must run at **steal points
  inside overlapping parts**, not only between non-overlapping parts.
* **Envelope estimate.** The victim rule compares live ENVX levels. A good static estimate is
  `level = ADSR envelope at (now - noteStart) x current volume/expression` — the importer already
  composes the ADSR from articulation + region + sequence commands; a cheap model is enough because
  the driver's actual victims differ by orders of magnitude in the measured cases (84–103 vs 3831 vs
  2229), i.e. the decision is robust to envelope-model error. **[D]**
* **Legato/slur.** Where the real driver keeps the voice (no KON), FF7 has no exact equivalent
  (its note event re-keys). The interim converter should approximate by a normal note (audible
  retrigger) and count it; this is a known loss to be removed by the native FF8 driver. `[D]`
* **Alias tracks** stay inlined in the default mode (the current behaviour, cheap and usually
  acceptable) but the simulation must be able to include them when a `--ff8-keep-alias` style option
  is used, since the real song sounds them.

### 78.6.4 What this buys, and how to verify it

* **No whole-track drops for any of the 14 >24-track songs.** Every source track's notes appear in
  the converted sequence, on changing channels; the report becomes "N notes assigned across M
  channels, S notes cut by steals, 0 tracks dropped".
* **Regression safety:** for songs ≤24 tracks with no overlap (70 of the 84 distinct songs), the
  simulation assigns each track its own stable lowest channel exactly as today, and the emitted event
  stream should be identical to the current output (a byte-level or event-level diff test on those 70
  songs).
* **Oracle comparison:** the count of steals per song should be in the same order as the measured
  oracle (203 11/60 s, 407 63/60 s, 402 2/60 s, 0 for 102/303/409) if the importer's envelope model
  is good; the *identity* of the notes cut cannot be compared without a per-note oracle, but the
  "which parts survive" pattern (late loud parts steal from early quiet ones) can be checked on 203
  (tracks 25/26/31 active throughout) and 407 (tracks 23/24/25/30/31 rotate).
* **The existing test bar** (`tests/ff8_import.cpp`) needs new assertions: every source track has
  at least one note in the output, no channel has overlapping notes unless a handoff was emitted, the
  handoff covers every state field the test already resets, and the >24 songs' dropped-track count is
  zero for the 11 formerly-failing songs (303/402/412 keep their current merged results).

### 78.6.5 What NOT to change

* **Do not** try to use FF7's `0xF4` overlay/alternate voice opcodes as a way to get more than 24
  voices (docs/21, docs/10 §10.15): those are layering commands for the same 24 SPU voices, and the
  project's Player models them as a second voice on the same track — they do not add hardware.
* **Do not** flatten/keep a "priority" field in the converted sequence: FF7 has no priority concept,
  and the earlier plan's "FF7→FF8 upgrade with priority ON" is a *different* conversion (there, one
  sample per instrument with the real FF8 allocator is correct).
* **Do not** rescale tempo or ticks: the voice decisions are tick-quantised (78.5 R11).

---

## 78.7 Open questions [U]

| # | question | what would settle it |
|---|---|---|
| U1 | Is the **ageing pass order relative to the release pass** exactly KOFF → ageing → allocate → KON in every tick (observed in the argument trace, but not proven for ticks where multiple allocator call sites run)? | a store trace on the voice table plus the KON/KOFF register writes with a common tick marker, or a PC-trace ordering analysis over 1 s |
| U2 | Does the **game-facing sound API** ever set `player+0x0C`/`player+0x08` (which would enable reserved voices and the "still referenced" priority protection)? The PSF image never does; the real game might. | inspect the sound-command dispatcher `0x8001A1E8` for writes to those fields; or run a real-game capture |
| U3 | Is the driver's **KON always one write per tick** (the tick ORs the out-mask of all call sites), and is a voice ever allocated twice in one tick (free then stolen)? | trace `0x80014DC4` argument masks against the per-tick allocated set for a song with heavy pressure (407) |
| U4 | Does the **reserved-voice path** really skip the `0x7FFF` stamp (78.2.3)? Not testable on the retail corpus (0 uses). | synth a PSF whose sequence contains `FE 10`, trace the priority table |
| U5 | What exactly does **`player+0x10` "flush" mean for a voice that was stolen in the same tick** (the track still thinks it owns it until the allocator's detach re-runs)? The code order makes it unlikely, but the edge case is not covered by the traces. | a targeted synthetic sequence or a store trace of `track+0xF4` vs the allocator's out-mask at 240 Hz |
| U6 | Is the **envelope level the only priority input in a real game** (e.g. does the SE layer's reserved voices get weighted differently)? | game-side research (U2), or a PSF containing `FE 10`/SE commands |
| U7 | **How does the driver treat a note whose victim is the same track's own tail** (407 shows self-steals)? It is consistent with the algorithm (the track's `+0xF4` was overwritten, so the tail is ownerless), but the audible intent is unproven. | a UI/audio comparison of 407 at 45–60 s against a renderer that keys the old tail off first |
| U8 | Where did the mission brief's **"409 needs 40 voices"** come from? Today's importer measures 26 (and `docs/68` says 26). | re-run the importer revision the number came from, or find the round that reported 40; until then 26 is authoritative |
| U9 | Does the **alternate player** ever become active in a PSF (all traces say no)? Its allocator path is the same code but its 12-slot array and `0x80075028` context would change `a1`/`a2`. | find a PSF that issues `0x10/0x11` sound-API commands, or the FF8 game data for SE calls; trace `0x80073CA8` |
| U10 | Is the **`player+0x08`-gated "still referenced" protection** dead in every FF8 context or only in PSFs? This decides whether a native replayer must implement `owned` protection at all. | same as U2/U9 |
| U11 | `0x80016280`'s detach walks **32 track slots** even for the alternate player's **12-slot** array (`docs/64` §5.6); in the PSF that branch never runs, so the overrun is latent. Does the real game's alternate player have 32 slots or does this overrun adjacent BSS? | run a PSF that activates the alternate player (`0x80073CA8 != 0`) and store-trace `0x80072F70:110:F4:108`, or find the in-game SE track array size |

---

## 78.8 Reproduction commands

All commands run from `C:\AI_Work\Akao_Sequencer`; nothing is written into the PSF-SPU-Player
checkout (`AKSEQ_SPU_CACHE` / `PSF_SPU_MCP_STATUS` point into `scratch/verify/psf-cache`).

```powershell
# 1. Driver argument trace (60 s) for one song.
$env:AKSEQ_SPU_CACHE = 'C:\AI_Work\Akao_Sequencer\scratch\verify\psf-cache'
$T = 'C:\AI_Work\PSF-SPU-Player\source\build\mingw32-release\ff8_pc_trace.exe'
& $T 'FF8PSF\407 The Legendary Beast.psf' - 60 scratch\ff8\driver\watch_alloc.txt `
      scratch\ff8\driver\atrace\407-60s-args.txt

# 2. Priority-table store trace (spec base:stride:low:high = voiceTable, 8, +4 field).
Set-Content scratch\ff8\driver\store_priority.txt '80073CB0:8:4:8'
& $T 'FF8PSF\407 The Legendary Beast.psf' - 60 scratch\ff8\driver\store_priority.txt `
      scratch\ff8\driver\atrace\407-60s-prio.txt

# 3. Player-flag store trace (the `no voice` / `steal attempted` bits at player+0x00).
Set-Content scratch\ff8\driver\store_flags.txt '80073D70:4:0:4'
& $T 'FF8PSF\203 Martial Law.psf' - 60 scratch\ff8\driver\store_flags.txt `
      scratch\ff8\driver\atrace\203-60s-flags.txt

# 4. SPU register + 60 Hz snapshot trace (undecimated), summary on stdout.
pwsh -NoProfile -File tools\psf_trace.ps1 -Psf 'FF8PSF\407 The Legendary Beast.psf' `
     -Out scratch\ff8\driver\atrace\407-60s-spu.jsonl -Seconds 60 -Quiet

# 5. Analysis (scratch one-off tools, not product tools).
python scratch\ff8\driver\alloc_analyze.py    scratch\ff8\driver\atrace\407-60s-args.txt
python scratch\ff8\driver\prio_analyze.py     scratch\ff8\driver\atrace\407-60s-prio.txt
python scratch\ff8\driver\spu_alloc_analyze.py scratch\ff8\driver\atrace\407-60s-spu.jsonl

# 6. Static importer's per-song numbers.
.\build-ui\tools\psfinfo.exe --ff8-import 'FF8PSF\203 Martial Law.psf'
```

The exact one-shot driver used for the tables is
`scratch/ff8/driver/run_oracle.ps1` (runs args + SPU traces for six songs). The known
quality-of-life detail: `ff8_pc_trace.exe` runs from the workspace root so `ff8.psflib` resolves
beside the song.

---

## 78.9 Verification status of this document

* All addresses and pseudo-instructions in 78.2 were read from the flattened base image
  `scratch/ff8/exe/ff8.bin` (decompressed `FF8PSF/ff8.psflib`, text VMA `0x80010000`, text size
  `0x190800`) with Capstone (`scratch/ff8/pylibs`, `mdis.py`, `dis_range2.py`); the image word at
  `0x8005669C` is the literal SPU base `0x1F801C00`.
* All measured numbers come from traces produced in this round (2026-10-18) and stored under
  `scratch/ff8/driver/atrace/` and `scratch/ff8/driver/analysis/` (60 s windows for
  102/203/303/402/407/409; 30 s windows retained for cross-checks). Existing 60 s oracle traces from
  the earlier FF8 round (`scratch/ff8/traces/407-legendary-beast.jsonl`,
  `409-the-extreme.jsonl`, `203-martial-law.jsonl`) were reused for two songs and agree with the new
  traces.
* Consistency checks that passed: (a) SPU KON/KOFF populations equal the watched driver calls plus
  the fixed boot writes, for all six songs; (b) priority-table writers are exactly
  {BSS clear, ENVX sampler, two allocator stamps}; (c) every steal's victim is the minimum
  non-`0x7FFF` priority in the table; (d) tie-break order matches the `slt` scan on explicit ties;
  (e) the player "no voice" flag is never written in 60 s of any measured song.
* No product source or documentation other than `docs/78-...` and the index row in `docs/README.md`
  was edited by this round. The analysis scripts are **scratch** tools (AGENTS.md §6b): they are not
  shipped, not tested, and not part of any build or verification gate.

---

*Cross-references:* `docs/61` §61.5.1 (first allocator decode), `docs/62` (bank/articulation values the
voice gets programmed from), `docs/63` §63.6 (first oracle observations; upper-bound caveat in
78.4.6), `docs/64` §5 (code map of the same functions; behavioural corrections in 78.4.6),
`docs/66` (external references, negative result on public FF8 priority docs), `docs/68` (current
static converter), `docs/77` (FF8 row of the cross-driver effect matrix). The implementation plan for
the native FF8 output driver lives in the archive: `docs/archive/65-ff8-implementation-plan.md`
(§5.3 is the allocator design; its priority model should be read together with 78.2.6/78.2.8 here).
