# 61. The Final Fantasy VIII AKAO driver — container, banks, runtime, and what is still unknown

**Status: living research document. Started 2026-10-17. This is the Lead's synthesis; the deep dives are
docs/62 (bank/sample format + census), docs/63 (sequence opcodes + effects census), docs/64 (driver code map),
docs/65 (implementation plan), docs/66 (external references).**

This document exists because 8Cetra is about to add Final Fantasy VIII as a second output driver (and, in the
other direction, as an input driver). Everything here is grounded in the actual `FF8PSF/` fixtures, the
decompressed PS-X EXE images, and — where the bytes are ambiguous — the game's own MIPS code. Claims are
tagged:

| Tag | Meaning |
|---|---|
| **[V]** | verified in this repository, by measurement, on the actual fixtures |
| **[D]** | read out of the driver's own code/data (address cited) |
| **[I]** | inferred from evidence, stated as the best reading, not proven |
| **[?]** | unknown / under investigation |

The user's working hypotheses, restated because the research keeps confirming or refining them:

1. FF8 uses fewer synthetic effects audibly, but the driver is the accumulation of all previous AKAO drivers —
   assume the effects exist and must be supported.
2. Samples are loaded dynamically; sequences + instruments across the set are roughly 13 MB.
3. Output channels are allocated dynamically by priority; a track's notes do not stay on one hardware channel,
   and any of the 24 SPU voices may be used.
4. Slurs are audible in (probably) one song; pitch slides in a few; vibrato as an effect; tremolo/pitch-mod not
   obviously audible but assumed present.
5. FF7 cannot do priority allocation, so an FF8 song imported into FF7 must be downgraded: channels stick to
   tracks, while the per-sample ADSR can still be adopted.
6. The sample library/bank model must support many more samples than today; FF8 tends to dedicate banks to
   individual songs (global samples: chiefly the strings/choir — being verified).
7. FF7 has one sample per instrument. FF8 output of FF1–7 sources therefore assigns one sample per instrument by
   default and keeps dynamic channeling on; all effects should be mapped to FF8 equivalents.

---

## 61.1 Container and image layout

**[V]** The `FF8PSF/` set is PSF1: a 16-byte header, a zlib-compressed program, then an optional `[TAG]` text
section. The program is a **PS-X EXE**; its text starts at file offset `0x800`. The set uses the standard PSF
`_lib` chain:

* `ff8.psflib` — the base member. Decompressed: 1,642,496 bytes; PS-X EXE header has text VMA
  `0x80010000`, text size `0x190800`, entry PC `0x80011534`, SP `0x801FFFF0`. It is **Final Fantasy VIII's
  main US game executable** (strings: `SLUS_008.92`, menu overlay names, `CdInit`, Sony Computer Entertainment
  notice), with the sound banks patched into the RAM area at `0x800C0000`/`0x800D0000`.
* Per-song `.psf` — an overlay member. Decompressed size is `0x71000` (462,848 bytes) for the regular songs;
  PS-X EXE header has text VMA `0x80100000`, text size `0x70800`. The PSF layering rule means its text is
  written over the base image at `0x80100000` (`0x70800` bytes). That region in the base is the game's sound
  work buffer, so the overlay is exactly "the song data the game would have loaded from CD".
* A few files (e.g. `902 Celebration (Irish Jig).psf`, the alternates `917a/b`, `903`) are already merged:
  text VMA `0x80010000`, size `0x1D0800`, no `_lib` tag. They are base + overlay flattened, with the song's
  data at base offsets `0xF0000`+ (same VMA `0x80100000`).

**[V]** The 82 "regular" overlays all have text size `0x70800`. The overlay text begins with the song
descriptor; the rest is sequence, instrument bank, sample collection and zero padding.

Flattened playable image = base image with the overlay's `0x70800` bytes written at VMA `0x80100000`.
`core/src/psf/psf_file.cpp` already implements this layering (`flatten`, `makeSelfContained`); the FF8 set
needs no container work, only FF8-aware data parsing.

### Memory map (flattened image)

| VMA range | Contents | Evidence |
|---|---|---|
| `0x80010000..0x800C0000` | FF8 game executable code/data, including the sound library and the PSF boot patch at `0x800B0000` | [V] PS-X EXE header, strings, disassembly |
| `0x800C0000..0x800C7FC0` | shared AKAO sample collection id 0: SPU dest `0x3100`, section `0x6F80`, startArt 0, **256 arts** | [V] parsed; **[D]** loaded by boot code |
| `0x800D0000..0x800D0180` + samples | shared AKAO sample collection id 5: SPU dest `0xB000`, section `0x1FF40`, startArt 32, **32 arts** | [V] parsed |
| `0x80100000..0x80170800` | song overlay: descriptor, sequence, instrument bank, drum kit, per-song sample collection | [V] |

> **Coordinate correction.** Earlier notes (and one version of the briefs) said the shared collections were at
> `0x800C0800`/`0x800D0800`. That was the PS-X EXE header being counted twice. The correct VMAs are
> `0x800C0000` and `0x800D0000`; the `0x800` difference is the EXE header. [V] file `0xB0800` maps to VMA
> `0x800C0000` because text starts at file `0x800`.

**[V] SPU budget (song 102, Balamb Garden):** shared coll 0 occupies `0x3100..0xA080`; shared coll 5 occupies
`0xB000..0x2AF40`; the song's collection occupies `0x2B000..0x6A700`; the reverb work area is in the
`0x79000` class. Total is 83.5 % of the 512 KiB SPU RAM for that song; the corpus peak is `0x6AF80`
(215 Wounded), docs/62.

**[V] Sample volume across the corpus (docs/62 census):** 86 `.psf` files; every `.minipsf` reproduces an
existing `.psf` payload exactly, and the four merged Celebration files (`902`, `903`, `917a`, `917b`) carry
**byte-identical sequence and collection payloads**, so the census counts **83 distinct sequence payloads**
(docs/63) while 84 overlay hashes differ in tags/container details (docs/62) — the two figures are the same
corpus measured by different keys. Sum of
per-song sample sections = 15,559,616 B (14.84 MiB); **distinct content = 13,487,360 B (12.86 MiB = 13.49 MB
decimal)** plus 164,160 B of shared banks; nominal grand total 15.06 MiB. **The user's "about 13 megs" is
therefore measured and confirmed for the unique sample data.** 4,096 art records collapse to 1,464 unique
samples (fillers repeat the last real sample).

---

## 61.2 Driver provenance and boot

**[V]** Entry point `0x80011534` is a standard PSX C-runtime stub: clear BSS (`0x8005F0F0..0x8008E958`), set up
the stack from `0x800115E0`, call `main` at `0x80047184`. On return it calls `0x800B0038` and then `break`.

**[D]** `0x800B0038` sums 32 KiB of words from `0x800B0000` and calls `0x800B0088`. `0x800B0088` is the
**PSF boot patch**: the code that replaces the game's CD-load path with "the banks are already in RAM":

```
call 0x800471D4(2); call 0x80042938; call 0x80042844; call 0x8003DE24   ; engine/IO init
call 0x80012CC8                       ; sound driver init
call 0x80013A5C(0x800C0000, 1)        ; load shared sample collection id 0 (wait for completion)
call 0x80013A5C(0x800D0000, 1)        ; load shared sample collection id 5
call 0x80013A5C(0x80100000 + desc[3], 1)  ; load the song's sample collection
call 0x80012EAC(0x80100000 + desc[1]) ; start the sequence
spin at 0x800B0194
```

So the song descriptor is the **first 0x14 bytes of the overlay**, and the game's own sound library plays the
music from there. The driver is a real program with an interrupt/tick-driven sequencer, not a data-only
replayer. `desc[1]`/`desc[3]` are used directly by this boot path; `desc[2]` (sequence size) and `desc[4]`
(collection size) describe the memory objects.

**Our own PSX machine can boot the image** (`psfinfo --probe FF8PSF\102…psf`): it reaches the sound library and
starts SPU traffic, but then parks in the sample-upload wait at `0x80014848` because the machine's HLE does not
implement the SPU transfer-complete interrupt that clears `0x80074ED4`. **[V]** This is a limitation of the
research machine, not of the format; PSF-SPU-Player (which has a complete SPU/DMA model) plays the same file
correctly.

**Implication for 8Cetra [I]:** import can be pure data parsing; playback should be a native reimplementation of
the driver's semantics (as FF7 already is), not emulation of the game EXE. Emulating the EXE would mean carrying
a PS1 kernel, CD stubs and the whole game image — wrong architecture and wrong licensing posture.

---

## 61.3 Song overlay format

**[V]** All regular songs share this layout (offsets relative to overlay VMA `0x80100000`):

```
+0x000  u32[5] song descriptor
          [0] = 2                 constant (bank/format id)
          [1] = sequence offset   (always 0x14)
          [2] = sequence block size (equals sequence header u16 at +6)
          [3] = sample-collection offset
          [4] = sample-collection total size
+0x014  sequence block (header + track streams + instrument bank), desc[2] bytes
        (followed by 0..3 bytes of alignment so sample collection starts 16-byte aligned [I])
+desc[3] sample collection header (0x40 bytes) + articulation records + sample data
        desc[4] = 0x40 + nArts*0x10 + sample-section-size  (verified exactly for most; a
        handful of songs differ by 0x10..0x30 — docs/62 is resolving the residual)
        everything after desc[3]+desc[4] is zero padding to the end of the overlay
```

Example (102 Balamb Garden): `{2, 0x14, 0xB90, 0xBA8, 0x3FB40}`. Sequence at `0x14`, size `0xB90` (ends
`0xBA4`), collection at `0xBA8`, size `0x3FB40` (ends `0x406E8`), zero to `0x70800`.

### Sequence header (VERSION_3_1, 0x40 bytes)

**[V]** layout, **[I]** field meaning (matching VGMTrans and the driver's consumers):

| Offset | Size | Meaning |
|---|---|---|
| `+0x00` | 4 | `"AKAO"` |
| `+0x04` | u16 | sequence id |
| `+0x06` | u16 | sequence block size (e.g. `0xB90`) |
| `+0x08` | u16 | reverb type (song 102: 4) |
| `+0x0A` | 6 | timestamp/version bytes (zero in FF8 rips measured so far) |
| `+0x14` | u16 | associated sample-set id (102: 0x1D) |
| `+0x20` | u32 | track bitmask — popcount = number of tracks (102: `0x03FFFFFF` = 26) |
| `+0x30` | u32 | instrument-data pointer, relative: `instr = seq + 0x30 + value` |
| `+0x34` | u32 | drumkit pointer, same relative model (0 = none) |
| `+0x40` | u16[n] | track stream pointers: `track_i = seq + (0x40 + 2*i) + value` (no `+2` bias in 3.x) |

**[V]** Track counts across the regular songs run from 1 to 32. Songs with more than 24 tracks exist, so the
"24 voices, dynamic allocation" model is not optional.

### Instrument bank

**[D]** At `instr` is a 16-entry u16 pointer table. Instrument `p` is at `instr + 0x20 + table[p]`; `0xFFFF`
means empty. Each melodic instrument is a list of 8-byte regions:

```
+0 artID       u8   articulation (sample) id
+1 keyLow      u8
+2 keyHigh     u8
+3 attackRate  u8   merged into the articulation ADSR1 attack field
+4 sustainRate u8   merged into ADSR2 sustain-rate field
+5 sustainMode u8   3/5/7 -> ADSR2 bits 14-15 (sustain direction/mode)
+6 releaseRate u8   merged into ADSR2 release field
+7 volume       u8   0 means 1.0, else value/128
terminated by 8 zero bytes
```

So an FF8 instrument is a **key-split multisample**: several keyboard ranges, each pointing at its own
articulation/sample, with per-range envelope overrides. This is the structural difference from FF7 (one
articulation per program).

**[D] Program change can select an articulation directly, bypassing the instrument bank.** `0xA1` and
`FE 0A` do not have to name one of the 16 instrument slots: they resolve their operand to an **articulation
id** and seed the track's voice state from that art record directly (`0x8001B400` / `0x8001C280` →
`0x8001C1A8`). `0x8001C280` maps operands in `0x80..0xAF` and `0xD0..0xFF` up by `0x10`/`0x20` depending on
flag bits, and passes the rest through; `0x8001B400`'s `0x40..0x7F → +0x20` remap never fires in the FF8 set.
`FE 14` is the different path: it indexes the 16-slot instrument set, sets the track's region-list pointer and
sets the attack-override gate. Consequence, now measured three ways by the bank teammate:
* song 102 sounds articulation **80** (and its program-change operands include 80/81) although no instrument
  region and no drum record references it, and its ADSR2 is the raw art value `0x4F47`;
* song 104a has **nine** sounding arts (66,67,68,69,71,73,74,75,79) in no region and no drum record, all with
  raw art envelopes; its program-change operands are 66..76;
* song 106's **entire** collection is played directly — every sounding art (64..70,72) has the raw art envelope
  and the A1 operand set is exactly 64..73, so its collection is used even though slot 0 (the shared patch) is
  the only instrument slot it references.

**The importer's "which samples does this song use" set is therefore
`region_arts ∪ drum_arts ∪ direct_arts`, where `direct_arts` is the set of A1/`FE 0A` operands that resolve to
articulation ids** (docs/62 §9.6 states the rule and its four consequences for the plan).

**[D]** The drum kit (`seq+0x34` nonzero) is a table of 8-byte records:

```
artID u8 | relUnityKey u8 | attackRate u8 | sustainRate u8 | sustainMode u8 | releaseRate u8 |
attenuation u8 | pan (bit7 = reverb enable, low 7 bits = pan)
```

**[D]** The driver indexes this table by *note number* directly: `0x8001B820` computes `note * 8` and reads
`player->drum_set_ptr + note*8`, so the file-side table only needs records up to the highest note used. The
measured files match exactly: the table is `collection_offset - drum_offset - 4` bytes, i.e.
`highest_used_key + 1` records plus a 4-byte zero pad (docs/62, 78/86 songs). **Do not describe it as a fixed
128-record block.** The drum path uses the same articulation table and ADSR merge rules as the melodic path,
with the region bytes at record offsets `+2/+3/+4/+5` (attack/sustainRate/sustainMode/releaseRate).
Drum kit presence across the corpus is being measured in docs/62.

---

## 61.4 Sample collections and the articulation table

**[D]** Collection header at `desc[3]`:

| Offset | Size | Meaning | Evidence |
|---|---|---|---|
| `+0x00` | 4 | `"AKAO"` | [D] magic check `*(u32)+0xB0BEB4BF == 0` at `0x80014740` |
| `+0x04` | u32 | collection id (102: 29) | [V] |
| `+0x10` | u32 | SPU destination address (102: `0x2B000`) | [D] passed to SPU transfer setup `0x8003E404` |
| `+0x14` | u32 | sample-section size in bytes (102: `0x3F700`) | [D] passed to upload `0x800147A8` |
| `+0x18` | u32 | starting articulation id (102: 64) | [D] used as table index base |
| `+0x1C` | u32 | articulation count (102: 64) | [D] loop count for art copy and upload |
| `+0x20..0x3F` | 16 | zero | [V] |
| `+0x40` | `nArts*0x10` | articulation records | [D] copied to RAM table by `0x800146F0` |
| `+0x40+nArts*0x10` | section size | PSX ADPCM sample data | [D] upload source pointer |

Each articulation record is 16 bytes:

```
+0x00 u32 sample offset      relative to the collection's SPU destination; loader adds dest
+0x04 u32 loop offset        same relative model
+0x08 s16 pitch multiplier   used by pitch code 0x8001B690, not a cents value
+0x0A u16 unity key          (102: 36/60/72/84; multiples of 12 in the data measured)
+0x0C u16 ADSR1 base
+0x0E u16 ADSR2 base
```

**[D]** Loader `0x80014860 → 0x800148B0` validates the magic, starts an SPU transfer to `+0x10`, uploads
`+0x14` bytes from `coll+0x40+nArts*0x10`, and calls `0x800146F0` which copies `nArts` records to a RAM table at
`0x80073E68 + artID*0x10`, **adding the SPU destination address to the two address fields** on the way. So by
the time the voice code sees an articulation, its addresses are absolute SPU RAM addresses and its ADSR values
are still the per-sample bases.

**[D] ADSR composition at voice setup** (melody `0x8001B42C..0x8001B68C`, drum `0x8001B820..0x8001BAxx`;
identical logic, drum record fields at `+2/+3/+4/+5` instead of `+3/+4/+5/+6`). `flags = track+0x30`.

**The envelope words live on the track, not on the art.** Program change (`0x8001C1A8`, called from
`0x8001C1DC`/`0x8001CAE4`/`0x8001CB6C`) *seeds* `track+0xFC` = sample address, `track+0x100` = loop address,
`track+0x106` = `art.ADSR1`, `track+0x108` = `art.ADSR2`. Voice setup then edits those track words in place;
the articulation contributes only two masked fields per note:

```
seed (program change):  track+0x106 = art.ADSR1 ; track+0x108 = art.ADSR2

ADSR1 (track+0x106):
  if (flags & 0x100) == 0 -> attack = region.attackRate << 8   else attack = track106 & 0x7F00
  track106 = attack | (art.ADSR1 & 0x80FF)

ADSR2 (track+0x108):
  if (flags & 0x800) == 0 -> track108 = (track108 & 0x201F) | (region.sustainRate << 6)
  else                    -> track108 = track108 & 0x3FDF        (clears bit 5 only)
  sustainMode 3/5/7 -> track108 |= 0x4000 / 0x8000 / 0xC000      (bits 14..15)
  if (flags & 0x1000) == 0 -> track108 = (track108 & 0xFFE0) | (region.releaseRate & 0x1F)
  track108 |= (art.ADSR2 & 0x20)
```

This resolves an old uncertainty and corrects an earlier reading of this document: **the envelope is a per-track
state seeded from the articulation and then modified by the instrument region's gated override bytes and by the
sequence's ADSR opcodes** (`0xAD..0xBF` write `track+0x106`/`+0x108` directly). The bank teammate's trace check
validates the shape: an observed ADSR2 of `0x4FCC` = mode 3 (`0x4000`) + sustain rate 63 (`0x0FC0`) + release
12 (`0x0C`). **The provenance of the 63 is now measured:** song 102's streams contain **`0xB1 AdsrSustainRate`
with operand 63 in 17 tracks** and **`0xAD AdsrAttackRate` with operand 32 in 5 tracks**, which is exactly the
observed sustain field `0x3F` and attack bits `0x20` — the ADSR command sets the gate and overwrites the track
word, the region bytes are used as stored when the gates are clear. A second trace dataset (30 s on 104a and
106) confirms the composition exactly: melodic art 82/83 -> ADSR2 `0x5FC7` with region sr 127 / sm 3 / rr 7;
drum records 64/70 -> `0xDFCD` and `0x5FCC` from their drum-record sr 127 / sm 7 or 3 / rr 13 or 12.

**[D] Pitch computation** `0x8001B690(art, note, volumeScale, outPitch)`:

```
delta    = note - art.unityKey, reduced into one octave
base     = pitchTable[delta] (12 u32 at 0x800517F4)
factor   = art.pitchMultiplier:  positive -> 1 + raw/32768 ; negative -> u16(raw)/65536
pitch    = base * factor, then octave shifts, then volume/expression scaling
```

**[V]** The ADPCM sample data is standard PSX 16-byte blocks. AKAO blocks set byte 1 to `0x02`; looping is driven
by the articulation loop offset, not by block end flags (bank teammate is verifying against the trace's SSA/LSA).
Sample offsets are 16-byte aligned, loops fall inside their sample, and the first block of song 102's sample
region is a 16-byte zero block.

### Articulation id space and the shared banks

**[V]** Effective map (from `starting_art_id` and the boot load order):

| artIDs | supplied by |
|---|---|
| 0..31 | shared collection id 0 (`0x800C0000`, 256 records) |
| 32..63 | shared collection id 5 (`0x800D0000`, 32 records; overwrites coll 0's 32..63) |
| 64..127 | the song's own collection (startArt 64, 32 or 64 records) |

The loader's RAM table is indexed by art id and later loads overwrite earlier ones. `0x8001B400` then remaps
`0x40..0x7F` to `+0x20` when a driver flag (`0x400`) is set. **[V]** That flag never occurs in the FF8 set, so
the remap is a dormant format feature for FF8 (it exists for another `VERSION_3_1` game).

**[V]** Measured usage (docs/62 §9.6, use-set census; updated 2026-10-17):
* **Collection id 5 is the main global instrument source:** 52 documents carry its 12-art set (32..43)
  structurally in instrument slot 0, and **43 of them actually select it** by program-change; the other nine
  carry it but never reach it. When selected it is always the complete 12-id set — a 12-zone global patch
  (unity keys 60/72/96 groups). This is the concrete form of the user's "strings are global" memory.
* **Collection id 0 is not dead:** it is music-reachable through **direct A1 articulation operands** in three
  documents. `308 Odeka ke Chocobo` plays **only** collection-0 art 13 (confirmed in the trace: 1,976 active
  snapshots with no song-bank voice); 114 uses art 0x18 and 315 art 0x0B (A1 present; not reached in the 60 s
  trace, so they stay in the conservative use-set). It may still also be the default/SFX bank.
* The song's own collection supplies arts 64..127; arts 105..127 are never referenced.
* 4,096 art records across the set collapse to 1,464 unique samples; 102's arts 86..127 alias art 85, coll 5's
  arts 44..63 alias 43, coll 0's arts 18..255 alias 17.
* **Direct-art playback is not a corner case:** 63 of 86 documents name at least one direct art via A1
  (`FE 0A` is unused); **62 documents (59 of the 83 payloads) have direct-only arts** that no instrument region
  or drum record reaches — **266 direct-only references covering 2,187,408 bytes (2.09 MiB, 14.4 % of the
  referenced song-bank bytes)**. A region/drum-only importer would under-import 62 of 86 documents.
* Referenced own-bank sample bytes are **15,189,696 of 15,559,616 (97.6 %)**; 369,920 B are structurally present
  but unreachable (filler arts, the zero-length placeholder, unreferenced samples). 308 has zero own-bank usage.

**[V]** Instrument-bank census: 1,631 melodic regions, 4..47 per song, slots used 1..11 (no song uses all 16);
3 malformed regions with `keyLow > keyHigh`; 78/86 songs have a drum kit (50..92 records, 423 used records);
6 songs have no melodic instrument set (308, and the five chant songs 904..908, which are drum-kit-only).
Per-song collections add 32 or 64 arts and dominate the SPU budget.

---

## 61.5 What the SPU trace already establishes

**[V]** `tools/psf_trace.ps1` (PSF-SPU-Player's own core) plays every FF8 fixture and reports
`akaoDetected=1`, `akaoDriverType=2` ("AKAO late"), `ticksPerBeat=48`, `beatsPerMeasure=4`. On
`102 Balamb Garden`, 12 s:

* 1,146 SPU register writes, 17,280 voice snapshots, no render failure.
* 13 simultaneous active voices (0..12); 37 key-ons, 62 key-offs; ENVX nonzero on 0..12; pitch trajectory on
  every voice.
* Tempo reported 18,569 -> the driver's late tempo conversion. **[V]** The formula is
  `BPM = tempo / 218.453333…` for the late AKAO family (`0x44E8` divisor) versus `tempo / 214.998204…` for FF7
  (`0x43D1`); this matches VGMTrans's `getTempoInBPM` and PSF-SPU-Player's `psf1_tempo_bpm` table bit-for-bit.

### 61.5.1 Voice allocation and priority — decoded

**[D]** The driver keeps a **24-entry voice table at `0x80073CB0`**, 8 bytes per entry. The field at entry
`+0x04` is a **signed 16-bit priority**: `0` means free, `0x7FFF` means just allocated / actively owned.

Allocation is `0x80015FE0(trackArray, allowedMask, trackMask, &outVoiceMask)`:

1. For each track whose dirty/needs-voice word (`track+0xF8`) is nonzero:
   * if the track is allowed a **reserved voice** (player masks, `FE 10/11/1D/1E`), it gets that reserved
     index directly;
   * otherwise the driver scans the voice table **from voice 0 upward and takes the first entry with
     priority 0** — the lowest-numbered free voice. It stores the index in `track+0xF4` and stamps `0x7FFF`
     into the table entry.
2. If all 24 are busy, `0x80015F4C` **steals the voice with the smallest signed priority** (initial best
   `0x7FFF`); a stealable voice is reset by `0x80016280(victim)`, which also walks both track arrays and sets
   every track whose `+0xF4` equals the victim to `0x18` (= "no voice").
3. If nothing can be stolen, allocation fails, a player flag is set and the note is dropped — the driver does
   not force-play it.

Priority lifecycle (`0x80016344`, called from the tick when the "voices dirty" flag rises): voices owned by an
active track are stamped `0x7FFF`. Voices no longer owned are not "aged" by arithmetic — **[D] `0x8003E4C4`
loads the driver's SPU-register mirror table (`0x8006699C`-based, 16 bytes per voice), reads the voice's
current envelope amplitude (`ENVX`, the mirror of `0x1F801C0C + voice*0x10`), and writes it into the priority
field.** At `0` the voice is reclaimed; otherwise the sampled ENVX remains as the priority. **So the "priority"
is the voice's live audible envelope level:** an active voice is `0x7FFF`, a releasing voice is as loud as its
envelope currently is, and the steal rule (smallest signed value) takes the **quietest/most-decayed** voice.
This is exactly the user's "lowest channel priority", and it is an audibility score, not musical importance —
there is no volume/expression weighting beyond the envelope itself. It also means a faithful replayer can use
its own rendered envelope level as the priority, with no extra driver state.

`0x80016280(voice)` itself only walks the track arrays and sets `+0xF4 = 0x18` where a track references the
victim; it does not touch SPU. The caller re-programs the voice after the steal. The table's `+0x00` u32 is an
owner-player pointer (`0x800772F8[voice]`).

**Two players share the 24 voices:** the BGM player's track array is `0x80070D60` (32 tracks of `0x110` bytes;
player state `0x80074F08`), and a second (SE / alternate) player has its track array at `0x80072F70` and a
pointer at `0x80073C34` (state `0x80075028`). The tick entry `0x8001AD60` updates both, then processes their
track arrays through `0x8001AA28`. **Closed (docs/64 §5.6):** `track+0xF4` is a **global** hardware voice index 0..23 for both players.
The alternate player's 12-slot array (`0x80072F70`, pointer `0x80073C34`) is merely *pre-seeded* with
12..23 by the init loop `0x80014B48..0x80014B98`, and its sync pass `0x800164D8` calls the same
allocator `0x80015FE0` (`a0 = *(0x80073C34)`, call site `0x80016600`) which indexes the absolute table
`0x80073CB0` -- there is no private numbering. The alternate player is inactive in every PSF trace.

**What this means for the user's point 3.** A *track* keeps its assigned voice across its notes
(`track+0xF4` is not cleared by the note path; the only writers are init, stop-all, the allocator and the
steal reset); voice changes happen only when a steal re-homes it, and the stolen track picks a new voice on its
next note. With up to 32 tracks on 24 voices, busy songs force steals, which is exactly why the SPU trace shows
notes of one line moving between hardware voices. Our replayer must reproduce the rule as: free-lowest-index,
then steal the voice whose current envelope level is lowest, then drop-and-report.

**[V]** Dynamic allocation is visible in the trace: notes of a continuing line appear on different SPU voices
over time with no per-track fixed assignment.

---

## 61.6 The sequence language and its executor — verified

This section is the most important finding of the round, and it settles the user's working hypothesis:
**FF8's sequence language is FF7's language plus extensions.** The names, order, operand widths and semantics
of `0xA0..0xCF` are the same as FF7's; FF8 adds `0xD0..0xE0` and uses the `0xFE` sub-opcode space for global
commands. All addresses below are VMA in the base image and were read out of the driver.

### Note encoding

**[D]** The per-track event executor is `0x8001BAA8(track, trackMask)`; it reads one opcode byte from
`*(track+0x00)` (the stream pointer) and:

| byte | meaning | evidence |
|---|---|---|
| `0x00..0x82` | note: `pitchClass = b / 11`, `durationIndex = b % 11` | duration table at `0x800517D8` is exactly FF7's `{192,96,48,24,12,6,3,32,16,8,4}`; the note path divides by 11 (`0xBA2E8BA3` magic) and multiplies by 12 to get a key |
| `0x83` | note (B, duration index 10) — last normal note, not a tie | same rule |
| `0x84..0x8E` | tie, extends the previous note | `0x8001BC40` compares the classification against `0x84` |
| `0x8F..0x99` | rest | same |
| `0x9A..0x9F` | undefined; the driver returns them without operand handling, and the census finds **zero** occurrences | [V] |
| `0xF0..0xFB` | note **with explicit length**: `noteByte = (op - 0xF0) * 11`, then one length byte | executor `0x8001BB2C..0x8001BB54`; 10,326 occurrences across the set [V] |
| `0xFC` | tie with explicit length | scanner classifies it as `0x84` |
| `0xFD` | rest with explicit length | scanner classifies it as `0x8F` |
| `0xFE` | sub-opcode (global commands), see below | executor + table `0x80052818` |
| `0xFF` | rewritten to `0xCA` before dispatch (loop/end-of-track handling) | executor `0x8001BB58` |

The "with explicit length" extension is what VGMTrans calls `op_note_with_length` for versions >= 3.0. Its
existence, and the unchanged 11-entry duration table, are why FF8 note streams look like FF7 streams with
occasional two-byte notes.

### Command bytes `0xA0..0xEF`

**[D]** Dispatch table `0x80052698`, 96 entries, index `opcode - 0xA0`; handlers called with the track mask in
`a1`. The **total event length** (including the opcode byte) comes from the driver's own table at
`0x800516F8` (96 bytes; `0` marks a scanner-special opcode). Payload length = value - 1.

`0xA0..0xCF` is **FF7's table, unchanged**, which is a strong, direct confirmation of the user's "FF8 is the
accumulation of earlier drivers" reading:

```
A0 End (0)            A1 ProgramChange (1)    A2 NextNoteLength (1)   A3 Volume (1)
A4 PitchSlide (2)     A5 Octave (1)           A6 OctaveUp (0)         A7 OctaveDown (0)
A8 Expression (1)     A9 ExpressionFade (2)   AA Pan (1)              AB PanFade (2)
AC NoiseClock (1)     AD AdsrAttackRate (1)   AE AdsrDecayRate (1)    AF AdsrSustainLevel (1)
B0 AdsrDecaySustain (2) B1 AdsrSustainRate (1) B2 AdsrReleaseRate (1) B3 ResetAdsr (0)
B4 Vibrato (3)        B5 VibratoDepth (1)     B6 VibratoOff (0)       B7 AdsrAttackMode (1)
B8 Tremolo (3)        B9 TremoloDepth (1)     BA TremoloOff (0)       BB AdsrSustainMode (1)
BC PanLfo (2)         BD PanLfoDepth (1)      BE PanLfoOff (0)        BF AdsrReleaseMode (1)
C0 Transpose (1)      C1 TransposeRel (1)     C2 ReverbOn (0)         C3 ReverbOff (0)
C4 NoiseOn (0)        C5 NoiseOff (0)         C6 PitchModOn (0)       C7 PitchModOff (0)
C8 LoopStart (0)      C9 LoopUntil (1)        CA LoopAgain (0)        CB ResetVoiceEffects (0)
CC SlurOn (0)         CD SlurOff (0)          CE NoiseOnDelay (1)     CF NoiseDelayToggle (1)
```

(Operand counts in parentheses are the FF7 counts from docs/10 and agree with FF8's length table, except the
scanner-special loop/jump opcodes whose operands the scanner consumes itself.)

FF8's extensions:

| Opcode | Len | Semantics (handler address) | Confidence |
|---|---|---|---|
| `D0`, `D1` | 0 | no-ops (`0x8001D4F8`, `0x8001D500`) — but they do occur in real streams, so they must be preserved by an encoder | [D]+[V] |
| `D2` | 1 | `0x8001DBF0`, reads one byte, interacts with global state | [?] |
| `D3` | 1 | `0x8001DC34`, reads one byte, compares with a state field | [?] |
| `D4`, `D5` | 0 | set / clear track flag bit `0x10` at `track+0x30` | [D] |
| `D6`, `D7` | 0 | set / clear track flag bit `0x20` at `track+0x30` | [D] |
| `D8` | 1 | tuning: signed byte -> `track+0xE6`, multiplies the track's current pitch base | [D] |
| `D9` | 1 | tuning: signed byte added to `track+0xE6` | [D] |
| `DA`, `DB` | 1 / special | write / clear `track+0x98` | [D] |
| `DC` | 1 | signed byte -> `track+0xD6` | [D] |
| `DD`, `DE`, `DF` | 0 | read a length byte (0 => 256) and sit immediately beside the vibrato / tremolo / pan-LFO handlers — almost certainly vibrato-rate / tremolo-rate / pan-LFO-rate fades | [I], handlers `0x8001CF6C` / `0x8001D0D0` / `0x8001D1F0` |
| `E0` | 0 | sets track flag bit `0x10000` at `track+0x30` | [D] |
| `E1..0xFF` | — | all map to `0x8001DF50` (generic end/unsupported); treat as end of track | [D] |

### `0xFE` sub-opcodes (global commands)

**[D]** Dispatch table `0x80052818` (32 handlers); payload sizes after the sub-opcode byte come from
`0x80051758`. Confirmed by the handlers' own reads:

| Sub | Payload | Semantics | Evidence |
|---|---|---|---|
| `00` | 2 | **Tempo**: little-endian u16 stored in the high half of the player tempo word (`player+0x20`); timer reload | `0x8001C39C`; trace tempo / PSF-SPU-Player's LATE detector looks for exactly `FE 00 + u16` |
| `01` | 3 | Tempo fade: length (0 => 256) + 2-byte delta | `0x8001C3E8` |
| `02` | 2 | Reverb depth: two bytes -> reverb volume registers; resets `player+0x5A` | `0x8001C490` |
| `03` | 3 | Reverb depth fade | `0x8001C530` |
| `04` | 1 | Drum on (V2): requires `player+0x34` drum-set pointer; sets track flag bits | `0x8001DA7C` |
| `05` | 1 | Drum off | `0x8001DAB4` |
| `06` | 2 | Unconditional jump: `s16` LE added to the operand address | `0x8001C5D8` |
| `07` | 3 | Conditional jump: condition byte + `s16` LE target, compares a player counter | `0x8001C604` |
| `08` | special | Loop branch: count byte (0 => 256) + `s16` LE target; loops until the loop counter reaches count | `0x8001D8D0` |
| `09` | special | Loop break: same shape, breaks out of the loop when the counter matches | `0x8001D93C` |
| `0A` | 1 | Program change with no attack (instrument change without retriggering the envelope) | handler `0x8001CB1C` |
| `10`, `11` | 1 / 0 | allocate / free reserved voices | `0x8001D7D0`, `0x8001D7E4` |
| `12` | 1 | Volume fade: length (0=>256) + target volume | `0x8001C684` |
| `14` | 1 | Program change with key split (V2): selects an instrument through the key-split table | `0x8001CBA4` |
| `15` | 2 | **Time signature / meter**: two bytes -> `player+0x68`, `player+0x64`; resets beat counters. PSF-SPU-Player's LATE detector looks for `FE 15` | `0x8001DACC` |
| `16` | 2 | **Measure**: little-endian u16 -> `player+0x6C`. PSF-SPU-Player's LATE detector looks for `FE 16` | `0x8001DB04` |
| `19` | 4 | Per-note expression fade | `0x8001C7C4` |
| `1C` | 1 | one byte is a **raw offset** selecting a per-pitch-class key-adjust window in the byte array at `0x80051824`; stored in `player+0x38`, and at note start the driver adds `(s8)*(player+0x38 + key%12)` to the key -- scale-aware transposition. Retail operands 2, 9, 11 (3 events); VGMTrans says the opcode was dropped after SaGa Frontier 2 but FF8 uses it. **RESOLVED (docs/64 §8.5)** | `0x8001DEE0`, [V] |
| `1D`, `1E` | 0 | use / do not use reserved voices (player flags at `+0x08`) | `0x8001DF10`, `0x8001DF30` |
| `0B` | 2 u16 | SE / extra-voice trigger: two relative targets, sets the extra context `0x80074EE8` (pan/expression) and calls `0x80017AAC` | `0x8001D680`, [D] |
| `0C`, `0D` | 0 | reserved skip / no-op | [D] |
| `0E`, `0F` | 1 / 2 | set / fade the secondary volume `track+0xDE` | [D] |
| `13`, `1F` | 0 | generic end aliases | [D] |
| `17`, `18` | 1 / 2 | set / fade the pan offset `track+0x6A` (and ReverbOn) | [D] |
| `1A`, `1B` | 0 | **legato on / off: the real cut-suppression switch** (`track+0x30` bit `0x40`, tested at `0x8001BCFC`). Retail FF8 never emits them; `D0`/`D1`/`CD` are dead no-ops, so this pair is FF8's only working legato encoding. **RESOLVED (docs/64 §6)** | [D], census [V] |

### Executor behaviour and track state

**[D]** `0x8001BAA8` executes commands until it reaches a note-like event, then calls the lookahead helper
`0x8001B1F4(track)`, which scans forward (skipping commands with the same length table, following the loop
opcodes it understands) to classify the *next* note event as note / tie / rest. The classification drives the
note-length cut, exactly as in FF7 (docs/10 §10.5): the sounding length is `length - 2` unless the next event is
a tie or slur/legato is on. Then it starts the note and returns; the tick advances the stream only on note
events.

Track-structure anchors read so far (offsets in the track object):

| Offset | Meaning | Evidence |
|---|---|---|
| `+0x00` | current stream pointer (commands advance it) | executor |
| `+0x04` | loop-start pointer stack (4 entries) | C8 handler `0x8001D7EC` |
| `+0x14` | instrument-set pointer for the current program (resolved from the 16-entry table) | `0x8001B460..0x8001B4B8` |
| `+0x28` | current pitch base used by the tuning handlers and pitch math | D8/D9 handlers, pitch code |
| `+0x2C` | pitch fraction | `0x8001C0E4` region |
| `+0x30` | track flags (drum bit `8`, effect enables, `0x40` legato-ish, `0x10`/`0x20` set by D4..D7, `0x10000` by E0) | executor + handlers |
| `+0x60` | "voice is currently owned/active" flag | note path `0x8001BCE4` |
| `+0x62` | current note length (ticks) | note path |
| `+0x64` | sounding length (what the key-off scheduler uses) | note path |
| `+0x66` | current articulation id after the `0x8001B400` remap | `0x8001B510` |
| `+0x6E` | event counter | executor |
| `+0x70` | four u16 loop counters | C8/C9/FE 08/09 |
| `+0x80` | volume (`u8 << 8`) | A3 handler |
| `+0x94` | pitch-slide amount | A4 handler |
| `+0x98` | state written by DA/DB | handlers |
| `+0x9A` | effect flags (bit 1 = slur-on from CC, bit 2 = ...; cleared on note end) | CC/CD handlers, executor |
| `+0xD4` | current loop layer (0..3) | C8/C9 |
| `+0xD6` | written by DC | DC handler |
| `+0xD8` | note-length override area (read by note path) | `0x8001BC14` |
| `+0xE6` | tuning value written by D8/D9 | handlers |
| `+0xE8` | key-range / transposition field used by instrument search | `0x8001B444` |
| `+0xF8` | dirty/enable flags (`0x4000` set on note start) | note path |
| `+0xFC` | sample start address for the current articulation (SPU address, copied from the art table) | `0x8001B52C` |
| `+0x100` | loop address for the current articulation | `0x8001B538` |
| `+0x106` | composed ADSR1 | `0x8001B564` |
| `+0x108` | composed ADSR2 | `0x8001B5A4` |
| `+0x10A` | region volume (0 => 1.0) | `0x8001B674` |

### Corpus census (advance of docs/63)

**[V]** The census teammate's independent decoder reaches a complete, zero-unknown parse of every image:

| Measure | Value |
|---|---|
| Image files decoded | 86 (85 songs + the self-contained variants; the merged images repeat the same sequence data) |
| Track streams | 1,468 |
| Static events | 224,217 |
| Notes | 76,595 (73,150 plain + 3,445 explicit-length) |
| Ties | 16,359 (+3,410 explicit-length) |
| Rests | 49,874 (+6,714 explicit-length) |
| Events at `0x83` (B, duration index 10 — a real note) | 169 |
| Tempo events | 243; seven dominant tempo values (15292, 16384, 17476, 21845, 26214, ...) |
| Length-tag check | predicted intro + loop-pass length vs the PSF `length` tag: median absolute error **0.19 %** |
| Unknown opcodes / overruns | **0 / 0** |

That the 1,468 tracks exceed the 24 SPU voices is the hard proof that dynamic channel allocation is
mandatory, not cosmetic.

### Effects actually used by the retail set

**[V]** (static census; details and per-song tables in docs/63)

| Effect | Events | Songs | Note |
|---|---|---|---|
| Pitch slide (`A4`) | 12 | **1** (208 Unrest) | lengths 4–6 ticks, ±1 and −3/−4/−5 semitones |
| Slur (`CC`/`CD`) | 271 | **16** | top: 212a/212b Fithos (76 each), 104a/b Don't Be Afraid, 105 The Winner, 201 My Mind, 319 Residents |
| `D0`/`D1` reserved | 79 | 5 | 901 The Landing, 212a/b Fithos, 105 The Winner, 114 Breezy — **inert no-ops** (FF7's LegatoOn/Off slots) |
| Legato (`FE 1A`/`1B`) | **0** | **0** | the real cut-suppression switch exists and works (docs/64 §6), but no retail FF8 sequence uses it |
| Vibrato (`B4`/`B5`) | 402 | **42** | no VibratoOff anywhere; delay 48 is the common setting |
| Tremolo (`B8`/`B9`) | 10 | **1** (213 Intruders) | present but exotic |
| Pan LFO (`BC`/`BD`) | 6 | **1** (301 The Spy) | present but exotic |
| Noise (`C4`/`C5`) | 0 | 0 | driver support exists |
| Pitch-mod (`C6`/`C7`) | 0 | 0 | driver support exists |
| Portamento (`DA`/`DB`) | 0 | 0 | driver support exists |
| Expression (`A8`) | 34,471 | most songs | **dominant controller** — FF8 arrangements lean on it |
| Program change (`A1` + `FE 14` key-split) | 468 + 949 | many | |
| Reverb on/off (`C2`/`C3`) | 1,335 / 6 | many | reverb type is Hall (4) in every image |
| Drum on (`FE 04`) | 185 | 61 | |
| ADSR commands (`AD..BF`) | 225 | — | envelopes mostly come from the articulation data, not the stream |
| LoopStart / LoopUntil (`C8`/`C9`) | 4,599 / 4,598 | many | one LoopStart in 901 The Landing closes only at track end |
| LoopBreak (`FE 09`) | 2 | 401 Mods de Chocobo | |

This is the precise form of the user's "not many synthetic effects" observation: the *arrangements* avoid most
of them, but the *driver and the command set* support them all, and the two exotic ones (tremolo, pan LFO) do
appear in one song each.

### Alias tracks — FF8's static voice layering

**[V]** Eleven songs contain tracks whose stream sets a program/pan and then does a backward `FE 06`
(unconditional jump) into an *earlier track's stream*. The aliased track then re-executes that stream as a
second, independently voiced part. Examples: 215 Wounded (tracks 9..16 alias tracks 0..7), 307 Fisherman's
Horizon (7 aliases), 406 The Castle (5), 116 Waltz for the Moon (3), 208/212a/212b (1 each). The "No Intro" /
"Descent" / "Variation" files (207b/212b/318b) instead jump forward at track start to skip the intro.

This is the FF8 mechanism that replaces FF7's `0xF4 OverlayVoiceOn`: the same music is played by more than one
logical track, each independently voiced and programmed. It is the behaviour the user described as "special
effects that swap channels dynamically", and it is a required feature of any faithful FF8 replayer, encoder
and FF8→FF7 downgrade (see docs/65).

### Independent walker result

**[V]** A linear walker built from the driver's length tables (scratch/ff8/lead/walk.py) and run over all 86
`.psf` files decodes **1,376 tracks, 180,697 events, 83,414 notes, 0 unknown opcodes, 0 overruns**; the only
walk terminator it does not follow is `FE 06` (unconditional jump, 1,171 tracks are loop-backs), which is why
the event total is a lower bound until the census teammate resolves the jump graph. Commands actually used by
the retail set include the vibrato, tremolo, pan-LFO, slur, pitch-slide, loop and tuning families — so the
user's "few synthetic effects audible" is a statement about the *arrangements*, not about the driver: the
commands are present and exercised.

---

## 61.7 Timing, tempo and transport

**[D]** `FE 00` writes a little-endian u16 tempo into the high half of the player's tempo word
(`player+0x20`), and the timer derives tick length from it. **[V/D]** The conversion for the late AKAO family
is `BPM = tempo / 218.453333...` (FF7: `/ 214.998204...`). The tempo word is exactly what PSF-SPU-Player's
LATE detector reads (`FE 00 + u16` within the first track), which is also how the player classifies FF8 as
`driver_type=2` (AKAO_LATE).

**[D]** `FE 15` (meter) stores beats-per-measure/denominator and resets the beat and tick counters; `FE 16`
(measure) stores the measure number. Their player-state offsets (`+0x64`, `+0x68`, `+0x6C`) sit next to the
tempo word (`+0x20`), the beat/tick/measure counters that PSF-SPU-Player heuristically finds at
`base-2/+0/+2/+4/+6` — which is the **FF7 AkaoPlayer layout** (docs/66 §5.5). FF8 therefore keeps FF7's
player-state structure, which is the strongest external evidence for the "FF7 driver plus extensions" model,
alongside the identical `0xA0..0xCF` table.

**[I]** The tick source is a PSX timer/Root Counter interrupt; PSF-SPU-Player's LATE detection expects the
`FE 00/15/16` trio in the first track, which is how the retail sequences initialise transport at startup.

### 61.7.1 Absolute tick calibration — the length tags beat the oracle clock

**[V]** The tempo law above has a hidden absolute scale: it assumes 240 ticks per tempo unit. Two independent
checks disagree about ~4 % and the discrepancy matters for every tick→seconds conversion (fade lengths, loop
periods, `length` tags, playback speed):

* The **PSF `length` tags** agree with the 240-family model. `908 Choir Chant` has **3,072 ticks** at tempo
  18,569 → 45.18 s predicted; its tag is `0:45`. `102 Balamb Garden` predicts 197.6 s against a tag of 3:18;
  `203 Martial Law` predicts 208 s against 3:28; the census's all-song median error with this model is **0.19 %**.
  The 250 variant would predict 908 at 43.37 s (3.6 % low), 102 at ~189.7 s, 203 at ~199.7 s.
* A fresh **PSF-SPU-Player trace** of 908/905 measures the 192-tick note spacing at **2.71135 s** (median),
  while 240 gives 2.8235 s and 250 gives 2.7105 s — i.e. the oracle's absolute clock runs ~4.2 % fast.

**[I]** The best reading is therefore: **the driver's intended timing is the 240-family formula (agreeing with
the length tags), and PSF-SPU-Player's trace timebase is ~4 % fast relative to it.** Relative trace timing
(key-on order, voice assignment, envelope shape, effect rates) is unaffected; absolute trace timestamps need a
calibration factor.

**[V] CLOSED (docs/63 §63.8.2, `scratch/ff8/seq/tick_calibration.py` + `tag_compare.py`).** The confirming
experiments were run:

* A full 55 s trace of 908 reaches the sequence's last key-on at **40.775 s** and its last key-off at
  **43.496 s**. The 240 model predicts 42.35 s / 45.18 s; the 250 model predicts 40.65 s / 43.37 s. The oracle
  is the 250-family, by direct end-time measurement (0.3 %), not inference.
* The all-corpus tag comparison: **240-family median |error| 0.182 %** vs **250-family 3.884 %** over 62 songs
  (`scratch/ff8/seq/ff8_tag_compare.csv`). Every song is uniformly ~4 % short under 250 — a constant factor.
* Calibration = oracle × **250/240**, verified on four independent cases: 908 end 43.496 → 45.31 s vs 45.18
  predicted (+0.3 %); 102 loop 94.98 → 98.94 vs 98.82 (+0.1 %); 208 loop 65.91 → 68.66 vs 68.57 (+0.1 %);
  213 loop 66.61 → 69.39 vs 69.60 (−0.3 %).
* Recorded caveat: the tags fit the 240 formula so exactly that they were most likely computed *with* it, so
  they are not independent hardware evidence; and the oracle's effect clocks (240 Hz vibrato, 80 Hz volume
  fades) are **not** scaled by the same 4.17 %, so the offset is specific to the sequence scheduler.

**[V] THE HARDWARE CLOCK IS NOW CLOSED at 240.000 Hz (external verification pass, docs/66 §13).** The FF8
driver in the psflib programs its own Root Counter 2: `SetRCnt(RCntCNT2 = 0xF2000002, reload = 0x44E8 =
17,640, flags = 0x1000)` at `0x80014CA0`, then `StartRCnt`, `OpenEvent(handler 0x8001AD60)`, `EnableEvent`.
The SDK wrapper `0x800473C4` writes through the image's hardware bases (`0x8005E960` = `0x1F801100`,
`0x8005E95C` = `0x1F801070`) and builds timer-2 `MODE = 0x258` = REPT | ZRET | **PSCL /8** | CMP-IRQ; the
handler measures `GetRCnt` deltas and wraps with `+0x44E8` at `0x8001B180`. Arithmetic: `33,868,800 / 8 =
4,233,600 Hz`, `/17,640 = 240.000 Hz exactly`. psx-spx independently documents timer 2 as the system clock
with an optional /8 prescaler. **250 Hz is not representable on that timer** (16,934.4 is non-integer; the
/1 source would need 135,475.2 > 0xFFFF) and the image contains exactly two `0x44E8` constants, so the
250-clock hypothesis is refuted.

**[V] The last 25/24 is also solved, and it is the emulator shell, not the driver (docs/64 §7.5).** An
argument trace of the tick path in 102 Balamb Garden shows the driver adds the **raw tempo operand once per
RCnt2 overflow, carry at exactly `0x10000`, with no scaling**: tempo `18,569` in 1,231/1,231 calls after the
optional `*(u8)0x8007286` scale branch (that byte is 0 during PSF playback); carry/callback ratio 0.28396 vs
`18,569/65,536 = 0.283345` (0.2 %, integer edge); driver tick rate **68.0004/s**, i.e. **62,258 timer
counts/tick** — exactly the 240-model. On the emulator side, raw RCnt2 IRQs equal timer callbacks exactly (no
double dispatch), but the player shell executes **1.040–1.042 `psx_hw_slice()` calls per emitted audio
sample** (25/24 = 1.04167), which makes the emulated CPU advance 25/24 per rendered audio second — hence the
observed 70.85 ticks/s and 59,754 counts/tick. The cause is a block/frame accounting effect in that provider
loop (735 slices/frame vs `SPUasync`'s 384-cycle sample accumulator; 4096 = 5·735+421, so the accumulators
re-phase per block). **Consequence: do not rescale FF8 tempo by 24/25 anywhere — the raw tempo and 240 Hz
timer are the truth; oracle absolute timestamps need ×250/240 only because of this shell artifact.**

Product rule: decode/display/play at the 240-family law; scale oracle timestamps by 250/240 when comparing.

---

## 61.8 FF7 vs FF8 at a glance

| Dimension | FF7 (`VERSION_1_0`) | FF8 (`VERSION_3_1`) | Evidence |
|---|---|---|---|
| PSF base | FF7 game EXE + shared bank (`0x801D0000` overlay) | FF8 game EXE + two shared banks (`0x80100000` overlay) | [V] |
| Sequence header | `0x14` bytes | `0x40` bytes | [V] |
| Track table | at `+0x14`, `+2` bias | at `+0x40`, no bias | [V] |
| Track count max seen | 24 | 32 | [V] (FF8), docs/10 (FF7) |
| Instrument model | one articulation per program | 16 programs; each = key-split regions -> articulations | [D] |
| Bank size | 128 articulations | 128 effective arts (0..127) after 2 shared + 1 song collection | [V] |
| Drum kit | program 127 region list | 8-byte per-note records pointed to by seq+0x34; the table holds records up to the highest used note (driver indexes `drum_ptr + note*8`) | [D] |
| ADSR | per articulation | per articulation **base** + per-region overrides | [D] |
| Tempo divisor | `214.998204…` | `218.453333…` | [V] |
| Voice assignment | one voice per track (plus overlay/alternate mechanisms) | dynamic lowest-priority allocation over 24 voices | [I] (rule pending docs/64) |
| Sample loading | shared PSF bank; per-song overlays small | per-song collection dominates; shared banks for global instruments | [V] |

---

## 61.9 Open questions this document is tracking

1. ~~Opcode table and note encoding~~ — **RESOLVED in §61.6**. Remaining: only the
   `0xFE 06/08/09` jump-graph traversal for the full event census (docs/63/64). **Closed 2026-10-17
   (docs/64 §6/§9):** `D2`/`D3` are pitch-mod "on with delayed off"/"delayed toggle" (counter
   `+0xD2`); `DD`/`DE`/`DF` are **depth** fades of vibrato/tremolo/pan-LFO (fields `+0xAA`/`+0xBC`/
   `+0xCA`, not the rate fields); `FE 0B` is an SE/extra-voice trigger; `FE 0C`/`0D` are reserved
   no-ops; `FE 0E`/`0F` set/fade the secondary volume `+0xDE`; `FE 17`/`18` set/fade the pan offset
   `+0x6A` plus ReverbOn; `FE 1A`/`1B` are the real cut-suppression (legato) switch.
2. ~~Voice priority algorithm~~ — **RESOLVED in §61.5.1**: free-lowest-index, then steal the voice with the
   lowest current envelope level (ENVX), drop-and-report on failure; tracks keep a voice until stolen. One
   alternate player's voice-index base is **resolved** (global numbering, docs/64 §5.6).
3. ~~Articulation id remap~~ — **RESOLVED**: `0x8001B400`'s `0x400` flag never occurs in the FF8 set (dormant);
   the live path is the `0x8001C280` program→art mapping described in §61.3.
4. ~~desc[2]/desc[4] residual~~ — **RESOLVED** (docs/62): `desc[4] = 0x40 + 0x10*nArts + sampleSize − trailing
   zero 16-byte blocks`, exact in 86/86; the "duplicate arts" are fillers that repeat the last real sample.
5. **Effect completeness:** the commands are present and exercised (vibrato 42 songs, tremolo 1, pan LFO 1,
   slur 16, pitch-slide 1, tuning, loops); per-song usage (docs/63) and handler-level semantics (docs/64) still
   to be folded in, including the effects the retail arrangements never use.
6. ~~The 13 MB claim~~ — **CONFIRMED** (docs/62): 12.86 MiB of unique sample data (13.49 MB), 15.06 MiB nominal.
   Per-song ARAM peak is 83.5 % of 512 KiB, so no song exceeds the hardware.
7. ~~**`0xFE 1C`** meaning~~ — **RESOLVED (docs/64 §8.5)**: a per-pitch-class
   key-adjust window selector (raw byte offset into `0x80051824`; note start adds the signed byte at
   `window + key%12` to the key). Retail operands 2/9/11. VGMTrans's "dropped after SaGa Frontier 2"
   note is wrong for FF8.
8. ~~ADSR sustain field provenance~~ — **RESOLVED**: song 102 carries `0xB1` sustain-rate 63 (17 tracks) and
   `0xAD` attack-rate 32 (5 tracks); the ADSR opcodes set the gates and overwrite the track words, region bytes
   apply only when the gate is clear (docs/62 §9.3, three traces).
9. ~~Direct-articulation inventory~~ — **RESOLVED** (docs/62 §9.6.1, use-set census): 63 of 86 documents name a
   direct art via A1, 62 documents have direct-only arts, 266 direct-only references / 2.09 MiB. The importer
   rule `region_arts ∪ drum_arts ∪ direct_arts` is computed per document in `scratch/ff8/bank/ff8_use_set.csv`.
   Remaining work is implementation, not research: carry the union into the bank builder and the FF8→FF7 export.
10. **Alternate-player voice indexing** (0x80072F70/0x80073C34, init writes `+0xF4` = 12..23): whether it uses a
    private numbering; one trace probe settles it.

---

## 61.10 Reference index

| Doc | Contents |
|---|---|
| docs/62 | Song/sample bank format in full, articulation table proofs, ADPCM, per-song census, shared-bank usage |
| docs/63 | VERSION_3_1 sequence opcode catalogue, note encoding, effects census over 83 distinct sequence payloads (86 files incl. alternates; the four merged Celebration files are byte-identical), dynamic evidence |
| docs/64 | Driver code map: boot, sequencer tick, opcode handlers, voice allocator, effects, tables |
| docs/65 | Implementation plan: FF8 input driver, native replayer + allocator, FF8 output driver, FF7↔FF8 conversion, phases |
| docs/66 | External references and citations (Qhimm AKAO docs, PSF spec, psf2/PeOPS AKAO_LATE, VGMTrans limits) |

Raw research artifacts: `scratch/ff8/` (decompressed EXEs, probes, traces, per-area subdirs). Fixtures are
`FF8PSF/` (not committed; see `.gitignore`).

## 61.11 Reproducing the measurements

All scripts are untracked research tools under `scratch/ff8/`; they need the `FF8PSF/` fixtures (not
committed) and, for disassembly, Python with capstone installed into `scratch/ff8/pylibs`.

| What | How |
|---|---|
| Decompress every PSF payload into `scratch/ff8/exe/*.bin` | `scratch/ff8/probe1.py` (zlib; base = `ff8.psflib`, overlays = songs) |
| Overlay descriptors + sequence/instrument/sample offsets, all songs | `scratch/ff8/lead/descriptors.py`; output `scratch/ff8/lead/descriptors.json` |
| Collection sizes / `desc[4]` residual / art dumps | `scratch/ff8/lead/collsize.py` |
| Independent VERSION_3_1 stream walk (opcode/event/notes, unknown check) | `scratch/ff8/lead/walk.py`; tables read from the driver at `0x800516F8`, `0x80051758`, `0x800517D8` |
| Driver constant/xref sweeps and disassembly | `scratch/ff8/lead/consts.py`, `callers.py`, `dispatch2.py`; capstone MIPS32 LE, image text at file `0x800` = VMA `0x80010000` |
| Bank-format proofs, census, ADPCM decode, worked examples | `scratch/ff8/bank/` (`census.py`, `bank_stats.py`, `worked_examples.py`, `disasm_*.txt`, `census.csv`, `wav/`) |
| Song/opcode/effect census and decoder | `scratch/ff8/seq/` (docs/63) |
| Dynamic SPU oracle (register writes + 60 Hz voice snapshots) | `tools/psf_trace.ps1 -Psf 'FF8PSF\102 Balamb Garden.psf' -Out scratch\ff8\trace-102.jsonl -Seconds 12` (PSF-SPU-Player's own core; reports `akaoDriverType=2`) |

Reproduction notes: (a) the VMA↔file mapping for the base image is `file = VMA − 0x80010000 + 0x800`, and for
a per-song overlay `file = VMA − 0x80100000 + 0x800`; for the four merged (base+overlay) files the overlay
starts at file `0xF0800`. (b) `desc[4]` is a size, not an offset. (c) The driver's operand-length tables are
authoritative for stream walking; the command table `0x80052698` and FE table `0x80052818` give handler
addresses. (d) The trace's note/voice units: SSA/LSA are SPU register units (bytes/8), ENVX is the live
envelope, and key-on is a rising edge, not a set bit.

## 61.12 Status at the close of the research round (2026-10-17)

**What the round produced.** Six documents, all committed on `main`, all evidence-tagged and cross-linked:

| Doc | The question it answers |
|---|---|
| 61 (this) | What the FF8 PSF is, how it boots, what the sequence language is, how the bank/envelope/allocator work, and how FF8 differs from FF7 — the synthesis a reader should start with |
| 62 | The song/sample bank and census: every layout proved from the loader, the 13 MB claim measured, `used_arts` defined, ADPCM/loop/ADSR facts |
| 63 | The sequence language and effects census: zero-unknown decode of the whole corpus, per-song effect matrix, alias tracks, loop/jump rules, FF7↔FF8 diff sheet, dynamic confirmations |
| 64 | The code map: every boot step, struct, dispatch table, handler, allocator path, LFO/transposition table, with the nine remaining code-level unknowns |
| 65 | The implementation plan: architecture audit and gaps, input-driver/playback/output-driver designs, conversion rules (FF7↔FF8, NES/SNES→FF8), phases/gates, risks, acceptance checklist, decisions D1–D5 |
| 66 | External evidence: FF7 AKAO baseline/`Code_Map`, PSF layering, AKAO early/late detection, VGMTrans limitation, negative result on public FF8 RE, citations |

**The user's seven hypotheses, answered with measurements.**

1. *Few synthetic effects but the driver supports them all* — confirmed: the driver has the full FF7
   `A0..CF` command set plus FF8 extensions, and the census shows how rarely the exotic ones are used
   (slide 1 song, tremolo 1, pan LFO 1). Support all of them in the output driver, but do not expect to hear
   them in the retail soundtrack.
2. *Samples load dynamically, ~13 MB* — confirmed: 12.86 MiB unique sample data (13.49 MB), per-song
   collections plus two shared banks; the driver uploads the song collection per song into the SPU.
3. *Dynamic channel priority, any of 24 voices per track* — confirmed and fully decoded: lowest-free voice,
   else steal the voice with the lowest live envelope (ENVX); a track keeps its voice until stolen; 14 songs
   have more than 24 tracks. Failure drops the note.
4. *Slurs in probably one song; slides in a few; vibrato; tremolo assumed* — corrected by measurement:
   slurs in 16 songs (audible leader 212a/b Fithos), slides in exactly one (208 Unrest), vibrato in 39 songs,
   tremolo in one (213 Intruders), pan LFO in one (301 The Spy); portamento/noise/pitch-mod unused.
5. *FF8→FF7 must downgrade priority and pin channels, but may adopt ADSR* — confirmed as the plan's D5:
   deterministic track→voice pinning, region flattening with baked sample changes, ADSR carried through the
   articulation/region model.
6. *The sample bank must grow; only strings are global* — measured: shared collection id 5 (arts 32..43) is
   carried structurally by 52 documents and actually selected by 43 as a 12-zone global patch in instrument
   slot 0; collection id 0 is reached as a direct-articulation source in three documents (308 plays only it);
   every song otherwise carries its own 32/64-articulation collection. 62 of 86 documents also depend on
   direct-art selection that bypasses the instrument bank, so the importer must take the union of region, drum
   and direct arts (docs/62 §9.6).
7. *FF1–7 → FF8: one sample per instrument by default, dynamic channeling on, all effects mapped* — the plan's
   D4/A1–A10 and §7.1/§7.3 rule sheets state it exactly. **Legato correction (2026-10-17, docs/64 §6):** FF8's
   `D0`/`D1`/`CD` really are `jr $ra` no-ops, but FF8 *does* have a working legato switch — **`FE 1A`/`FE 1B`
   set/clear `track+0x30` bit `0x40`, which suppresses the FF7 `delta-2` note cut**. No retail FF8 sequence
   emits it, which is why the census counts it as unused. So the 2A03/FF7 importer must NOT emit `D0`/`D1`, and
   SHOULD emit `FE 1A`/`FE 1B` when it needs legato semantics; the cut is real and legato can defeat it.

**What would change in product code when implementation starts (none changed in this round).**
`config::driver.h`'s FF8 comment needs the U-18 correction: the note cut is real, `D0`/`D1`/`CD` are no-ops,
and the legato encoding is `FE 1A`/`1B`. Consequently the FF8 row should be `legatoMode = true` (the driver can
express legato; the plan emits `FE 1A`/`1B`), and `legatoClaimsAreHonest` should say that. The plan's Phase 1–3
file list (§8) is the implementation contract.

**Remaining unknowns, each with a resolver, none blocking Phase 1.**
* Code-level: **all of the docs/64 §11 code-reading items are closed** (alternate-player
  voice indexing, `D2`/`D3`, `DD`/`DE`/`DF`, `FE 1C`, unused FE sub-ops, `FE 19` unit, region-volume
  composition, steal-path register list, allocator tie-break). Still code-open: `track+0x24 & 0x200`
  selection, `E0` flag `0x10000`, `D4..D7` side-chain routing, vibrato offset asymmetry, reverb preset
  selection (docs/64 §11.2).
* Measurement: ~~tick calibration 240 vs 250 Hz~~ — **the hardware clock is closed at 240.000 Hz** (driver
  programs RCnt2 with reload `0x44E8` and PSCL /8; docs/66 §13). The last 25/24 is also closed: the driver's
  own conversion measures exact-240 (68.0004 ticks/s = 62,258 counts/tick), and the emulator shell runs
  1.040–1.042 CPU slices per emitted audio sample (docs/64 §7.5) — an emulator artifact, not an FF8 fact.
* Corpus bookkeeping: four merged Celebration files are one payload (U-24) — de-duplicate by content.
* Direct-articulation operand threshold (`A1` vs slot index) — U-22, docs/63's operand CSV plus docs/62's
  use-set rule.

**Scope statement.** This round was research and planning only. No `core/`, `ui/`, `app/` or `tests/` file
was modified, no fixture was committed, and no build or test gate was run because no product code changed.
Fixtures live in `FF8PSF/` (gitignored); research scripts and traces live under `scratch/ff8/` (gitignored);
the durable deliverables are docs/61–66.
