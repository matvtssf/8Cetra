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
`0x79000` class. Total just under the 512 KiB SPU RAM. The exact per-song totals and the 13 MB claim are being
census-ed in docs/62.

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

**[D]** The drum kit (`seq+0x34` nonzero) is 128 records of 8 bytes:

```
artID u8 | relUnityKey u8 | attackRate u8 | sustainRate u8 | sustainMode u8 | releaseRate u8 |
attenuation u8 | pan (bit7 = reverb enable, low 7 bits = pan)
```

The drum path (code `0x8001B820`) uses the same articulation table and merge rules as the melodic path.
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

**[D] ADSR composition at voice setup** (`0x8001B4F4..0x8001B6xx` melodic, `0x8001B820+` drum):

```
ADSR1 = (art.ADSR1 & 0x80FF) | (region.attackRate << 8)      ; 7-bit attack rate in bits 8..14
ADSR2 = (art.ADSR2 & 0x201F) | (region.sustainRate << 6)     ; 7-bit sustain rate in bits 6..12
ADSR2 |= sustainMode mapping: 3 -> 0x4000, 5 -> 0x8000, 7 -> 0xC000   ; bits 14..15
ADSR2 |= releaseRate (bits 0..4)                              ; tail of the same function
```

This resolves an old uncertainty: **the per-sample articulation carries the envelope, and the per-region bytes
in the instrument are only overrides.** VGMTrans guessed the same masks (`AkaoFormat.cpp`), but here it is read
out of the driver, including the sustain-mode mapping and the release bits.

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
`0x40..0x7F` to `+0x20` when a driver flag (`0x400`) is set — the exact condition is an open question (docs/62).

**[V]** This is the concrete form of the user's "strings are global" memory: the shared banks are the
always-resident sample set; per-song collections add up to 64 samples and dominate the SPU budget.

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

**[V]** Dynamic allocation is visible in the trace: notes of a continuing line appear on different SPU voices
over time with no per-track fixed assignment. The *rule* (priority source, tie-break, stealing) is docs/64.

---

## 61.6 FF7 vs FF8 at a glance

| Dimension | FF7 (`VERSION_1_0`) | FF8 (`VERSION_3_1`) | Evidence |
|---|---|---|---|
| PSF base | FF7 game EXE + shared bank (`0x801D0000` overlay) | FF8 game EXE + two shared banks (`0x80100000` overlay) | [V] |
| Sequence header | `0x14` bytes | `0x40` bytes | [V] |
| Track table | at `+0x14`, `+2` bias | at `+0x40`, no bias | [V] |
| Track count max seen | 24 | 32 | [V] (FF8), docs/10 (FF7) |
| Instrument model | one articulation per program | 16 programs; each = key-split regions -> articulations | [D] |
| Bank size | 128 articulations | 128 effective arts (0..127) after 2 shared + 1 song collection | [V] |
| Drum kit | program 127 region list | 128-record kit pointed to by seq+0x34 | [D] |
| ADSR | per articulation | per articulation **base** + per-region overrides | [D] |
| Tempo divisor | `214.998204…` | `218.453333…` | [V] |
| Voice assignment | one voice per track (plus overlay/alternate mechanisms) | dynamic lowest-priority allocation over 24 voices | [I] (rule pending docs/64) |
| Sample loading | shared PSF bank; per-song overlays small | per-song collection dominates; shared banks for global instruments | [V] |

---

## 61.7 Open questions this document is tracking

1. **Opcode table and note encoding for VERSION_3_1.** VGMTrans's map is a hypothesis; its version
   auto-detection actually falls back to `VERSION_3_2` for FF8 PSFs (no `album` tag), so its 0xFE sub-op and
   E4/E5/E6 readings are not trustworthy for FF8. Driver handler mapping is docs/64, stream census is docs/63.
2. **Voice priority algorithm and stealing rule** (docs/64): where the priority comes from, what happens on
   release tails, whether frame-quantised round-robin or lowest-index-first.
3. **Articulation id remap at `0x8001B400`** and its interaction with the three collections.
4. **desc[2] / desc[4] residual** on a handful of songs (0x10..0x30 discrepancy), and why art records 21..63 in
   song 102 are duplicates of art 21 (placeholder samples).
5. **Effect completeness:** every AKAO opcode from the FF7 table must be located in the FF8 driver and its FF8
   encoding identified, including effects that are inaudible in the retail soundtrack. docs/63/64.
6. **The 13 MB claim** and the real per-song ARAM demand (docs/62 census).
7. **Exact sample-slot allocation** (SPU destination addresses) and whether any songs exceed 512 KiB of
   simultaneous samples.

---

## 61.8 Reference index

| Doc | Contents |
|---|---|
| docs/62 | Song/sample bank format in full, articulation table proofs, ADPCM, per-song census, shared-bank usage |
| docs/63 | VERSION_3_1 sequence opcode catalogue, note encoding, effects census over all 96 songs, dynamic evidence |
| docs/64 | Driver code map: boot, sequencer tick, opcode handlers, voice allocator, effects, tables |
| docs/65 | Implementation plan: FF8 input driver, native replayer + allocator, FF8 output driver, FF7↔FF8 conversion, phases |
| docs/66 | External references and citations (Qhimm AKAO docs, PSF spec, psf2/PeOPS AKAO_LATE, VGMTrans limits) |

Raw research artifacts: `scratch/ff8/` (decompressed EXEs, probes, traces, per-area subdirs). Fixtures are
`FF8PSF/` (not committed; see `.gitignore`).
