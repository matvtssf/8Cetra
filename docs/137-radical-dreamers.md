# 137 — Radical Dreamers: AKAO SNES V4-BSGAME input, native `rd` writer, FF7/PSF conversion

Round date: 2026-10-24. Status: **Phase A research** (this document, being filled by the round's
workstreams), **Phase B/C/D implementation in progress**, Phase E verification at the end.
Input prompt: `scratch/radicaldreamers/rd-input-output-prompt.md` (gitignored scratch copy of the
user's request). Fixtures: `RDSNES/`, gitignored, never committed.

The user's request in one sentence: fully support *BS Radical Dreamers — Le Trésor Interdit* — the
input driver, the ROM music/SFX auto-load, the **native output driver (default)** and the **FF7
conversion path that PSF export uses** — with the target policy that the central model is the
internal hub, never a particular output driver.

---

## 1. Why

Radical Dreamers is Square's Satellaview sound novel (1996), scored by Yasunori Mitsuda. Its music
system is **AKAO SNES V4 with the `BSGAME` minor version**, not FF6's or Chrono Trigger's V4 profile.
VGMTrans encodes the minor as `AKAOSNES_V4_BSGAME` (`AkaoSnesFormat.h`), detects it by the vcmd
length table (`AkaoSnesScanner.cpp:476`, matched at `:530`), and gives it its own event map
(`AkaoSnesSeq.cpp:531`). loveemu's *Square AKAO SPC Version Difference Notes* classify the profile
as a mix of the family's parts, which is why it is a minor and not a new major version:

```
rd-13.spc: (Radical Dreamers)
  NoteLen   = RS2        (the V4/RS2 14-entry note-length ladder)
  VcmdASM   = RS3        (the V3-V4 command dispatcher shape)
  SongLdASM = FF5        (the V3 song loader)
  VcmdLenTbl= DT         (the BSGAME/DynamiTracer 60-entry command-length table)
  ARAMBase  = $2424      (CT's is $2024, FF6's $1C24)
  VCmdStart = $C4        (same first command as FF6/CT)
```

Three consequences drive the whole round:

1. **The input must be able to say "this is BSGAME".** The repository's V4 decoder is FF6/CT-specific
   (`Ff6Variant::FinalFantasy6`, `Ff6Variant::ChronoTrigger`); a BSGAME snapshot has its own driver
   image, its own table offsets, its own ARAM bases and its own top-of-command-map meanings. It is
   added as a third variant, reusing the one V4 walk (§3).
2. **The output must be its own writer.** An `.spc` resumes the APU at a captured state; an exported
   file plays only if the writer reproduces the driver profile it is written into. FF6's writer emits
   FF6's command-length table and FF6's `$F4`/`$F7`/`$F8`/`$F9`/`$FA`/`$FB`/`$FC` meanings; RD's driver
   would desynchronise on the first differing command. The round therefore registers a native `rd`
   output driver and makes it the **default target for RD sessions** (§6).
3. **FF7 remains a first-class target, never the default.** The user's words: *"these songs need to
   be able to convert to FF7's mode ... so we can export PSFs and such"*. The BSGAME event map is
   mapped command-by-command onto FF7 cues, named approximations, or report-only non-music events
   (§5), and the PSF export path is verified by writing a PSF and reloading it (§8).

**Target policy (mandatory, tested):** an RD session's default output target is `rd`; `ff7` is
selectable but is never the default; if any part of the native writer had been deferred the default
would still be `rd` (or the round would state RD export pending) — never a silent fallback to another
game's driver.

---

## 2. Fixtures and what they are

`RDSNES/` (user-supplied, gitignored) holds **24 `.spc` snapshots** (66,048–66,096 bytes each) and
the ROM:

```
BS Radical Dreamers - Le Tresor Interdit (Japan) [T-En by Demiforce v1.4] [n].sfc
  2,097,152 bytes, sha256 83bb5839ed560c05cb98df5bdbcf0ff9f613c5083fa0a097b8536498f47ae48a
```

The 24 snapshots are 16 music tracks and 8 ambience tracks. The fixture names are the user's naming
convention and are the round's canonical titles (the ROM has no title table — §4.6):

| # | Fixture | Game record id (§4.4) | Track span | VGMTrans MIDI notes (oracle) |
|---|---|---|---|---|
| 01 | Summer Day | 1 | 0x613 (1,555) | 934 |
| 02 | Under the Moonlight | 6 | 0x457 (1,111) | 925 |
| 03 | Strange Presentiment | 18 | 0x1B3 (435) | 85 |
| 04 | Sneaking Around | 15 | 0x150 (336) | 49 |
| 05 | Gale | 5 | 0x33A (826) | 1,080 |
| 06 | Viper Mansion | 17 | 0x3B0 (944) | 770 |
| 07 | The Girl Who Stole the Stars | 4 | 0x39F (927) | 426 |
| 08 | Far Promise ~ Dream Shore | 2 | 0x182 (386) | 75 |
| 09 | Requiem ~ Dream Shore | 3 | 0x196 (406) | 47 |
| 10 | Frozen Flame | 7 | 0x55E (1,374) | 984 |
| 11 | Portal to Open Grounds | 8 | 0x32A (810) | 419 |
| 12 | Facing | 19 | 0x357 (855) | 508 |
| 13 | Final Confrontation | 14 | 0x6C0 (1,728) | 2,404 |
| 14 | Epilogue ~ Dream Shore | 20 | 0x499 (1,177) | 350 |
| 15 | Ending ~ Le Trésor Interdit | 21 | 0xF5F (3,935) | 2,450 |
| 16 | Dungeon Ambience | 11 | 0x0F5 (245) | 98 |
| 17 | Footsteps Ambience | 12 | 0x072 (114) | 32 |
| 18 | Forest Ambience | 13 | 0x07D (125) | 61 |
| 19 | Industrial Ambience | 22 | 0x0B6 (182) | 193 |
| 20 | Poltergeist Ambience | 23 | 0x040 (64) | 3 |
| 21 | Ratchet Ambience | 10 | 0x0BF (191) | 200 |
| 22 | River Ambience | 16 | 0x064 (100) | 5 |
| 23 | Wind Ambience | 9 | 0x060 (96) | 5 |
| 24 | Huh | 0 | 0x007 (7) | 0 |

**The "ambience" verdict.** All 8 ambience snapshots are **music songs**, not sound effects: they are
records in the same 24-entry music table (§4.4), each with a full 8-pointer V4 header, and they decode
as ordinary sequences. They belong in the music list. (The sound-effect list is a separate structure,
§4.8.)

**VGMTrans as the independent oracle.** The locally built VGMTrans CLI
(`scratch/vgmtrans-build/src/ui/cli/Release/vgmtrans-cli.exe`, no Zone.Identifier) decodes **24 of 24**
fixtures as `AKAOSNES_V4_BSGAME`, exporting a MIDI and SF2 per file; the "notes" column above is its
greedy loop-expanded note count, and its tempos are used to confirm the tempo law (§3.5). The exports
live in `scratch/rd/vgm/` (gitignored).

---

## 3. Detection and driver profile (measured over 24/24 snapshots)

Evidence tags used throughout: **[M]** measured (script or byte comparison reproducible from the
fixtures), **[C]** read from code/format documentation, **[U]** unverified/unknown.

### 3.1 Where the driver and its tables are

The SPC snapshots are flat 64 KiB ARAM images with the driver uploaded at ARAM `$0200`, the family
convention every AKAO SNES decoder in this tree already uses. The round located the profile by
generalising the VGMTrans SPC scanner's own byte patterns (they are ARAM patterns; the scanner's ROM
search is unimplemented, `AkaoSnesScanner.cpp:329`) and matching all four in every snapshot:

| VGMTrans pattern | Match in every RD snapshot | Reads |
|---|---|---|
| `ptnReadNoteLengthV4` (`cd 0e 9e f8 a2 f6 ?? ??`) | ARAM `0x05BB` | note-length ladder address = **`$203B`** [M] |
| `ptnVCmdExecRS3` (`a8 c4 …`, 21 bytes) | ARAM `0x07B9` | `firstVCmd` = **`$C4`**, command-address table = **`$17EC`**, command-length table = **`$1864`** [M] |
| `ptnReadSeqHeaderV4` generalised to `e5 00 24 c4 00 e5 01 24 c4 01 e8 24 8d 24 9a 00 da 00` | ARAM `0x0E14` | sequence header = **`$2400`**, APU reloc base (track region) = **`$2424`** [M] |
| note ladder content | ARAM `0x203B` | `C0 60 40 48 30 20 24 18 10 0C 08 06 04 03` — the V4/RS2 table [M] |
| pitch table content | ARAM `0x1FF5` | `0879 08FA 0983 0A14 0AAD 0B50 0BFC 0CB2 0D74 0E41 0F1A 1000` [M] |

Driver-relative offsets (from driver base `$0200`), which are what a variant is defined by:

| table | ARAM | driver-relative |
|---|---|---|
| command-address table (60×u16) | `$17EC` | `+0x15EC` |
| command-length table (60 bytes) | `$1864` | `+0x1664` |
| pitch table (12×u16) | `$1FF5` | `+0x1DF5` |
| note ladder (14 bytes) | `$203B` | `+0x1E3B` |

The driver image window is ARAM `$0200..$21C0` (the ladder ends at `$2049`); the sequence header sits
at `$2400`, immediately below the DIR page `$22` (`DIR table at $2200`), and the track region starts at
`$2424`. This is why loveemu's row says `ARAMBase=$2424`.

### 3.2 The BSGAME vcmd length table — the discriminator

The 60-byte table at ARAM `$1864` (driver `+0x1664`) is byte-identical in **24 of 24** RD snapshots and
equals VGMTrans's `BSGAME_VCMD_LEN_TABLE` (`AkaoSnesScanner.cpp:476-480`), indexed by
`opcode - $C4`:

```
01 02 01 02 02 03 00 03 00 02 00 01 00 00 00
00 00 00 01 00 00 01 01 01 01 01 01 01 01 00
01 00 00 00 00 00 01 01 01 01 00 00 00 00 01
02 01 02 01 03 02 01 01 01 03 00 00 01 00 00
```

It differs from **FF6's** table in exactly seven entries and from **CT's** in exactly three [M]:

| opcode | FF6 | CT | **BSGAME** | consequence |
|---|---|---|---|---|
| `$EB` | 0 | 0 | **1** | one operand; §3.6 anomaly |
| `$F7` | 2 | 2 | **1** | echo feedback is a set, not a fade |
| `$F8` | 2 | 2 | **1** | echo FIR is a set, not a fade |
| `$F9` | 0 | 1 | **1** | CPU-controlled set value |
| `$FA` | 0 | 3 | **3** | CPU-controlled jump v2 |
| `$FC` | 2 | 0 | **0** | percussion off, not CPU jump |
| `$FD` | 0 | 1 | **1** | unknown (VGMTrans `EVENT_UNKNOWN1`) |

VGMTrans classifies the minor by matching this whole table; the table occurs **exactly once** in the
RD cartridge (§4.2), which makes it the driver's fingerprint on both sides.

### 3.3 Note classes, ladder and pitch table

The note/command split is the V4 one: `$00-$C3` note/rest/tie, `$C4-$FF` commands. The note opcode is
`octave * 14 + index`; index 0–11 are pitches, index 12 is the tie class (`$A8-$B5`, the class that
suppresses key-off) and index 13 the rest (`$B6-$C3`) — the same assignment as FF6/CT, not FF4's [C].
The ladder at `$203B` is the RS2/V4 14-entry table [M]:

```
index:  0    1    2    3    4    5    6    7    8    9   10   11   12  13
ticks: C0   60   40   48   30   20   24   18   10   0C   08   06   04  03     (PPQN 48)
```

It is **not monotone** (48 follows 64; 36 follows 32), so the index is the thing to model.

### 3.4 Sequence header and track starts

A V4 header is 36 bytes and the RD snapshots hold it at `$2400` [M]:

```
+0x00 u16 romBase     window-relative base (song 01: $B1E5)
+0x02 u16 endAddr     window-relative end                  (song 01: $B7F8)
+0x04 8×u16 trackPtrs window-relative; == endAddr means NULL
```

The driver relocates a header pointer to ARAM as `(ptr - romBase) + $2424`; a track's region runs to
the next track pointer or `endAddr`. The header's second 16-byte pointer set (at `+0x16`) repeats the
first set in every RD record measured, and its meaning is therefore an unknown carried the same way
the FF6 decoder carries it (FF6's differs for exactly two songs); nothing may use it as a loop point
[U]. The header's `romBase` is not an ARAM address and not a linear ROM address: it is the record's
offset **within the cartridge's 64 KiB music bank** (§4.3).

### 3.5 Tempo law

RD starts SPC700 timer 0 with **`$27`** and applies **no operand scale** — the same law as FF6, unlike
CT's `$2A` + 20/256 scale [M]:

```
BPM = 60000000 / (48 * 125 * (256 - 0x27)) * (tempo / 256) = 256.410256 * tempo / 256
```

Measured: song 01's first `$F0` operand is `$48` (72) and VGMTrans's MIDI says **832,000 µs/quarter =
72.1154 BPM**, which is exactly `60000000/(48*125*39)*(72/256)` = 72.1153846 [M]. Later tempo operands
in the same MIDI (64, 60, 50, 40) land exactly too. The tempo changes mid-song and the converter
carries them.

### 3.6 The BSGAME event map vs FF6 and CT

VGMTrans's BSGAME map (`AkaoSnesSeq.cpp:531-544`) with the widths the cartridge's own table gives:

| opcode | width | VGMTrans event | meaning on RD | FF6 meaning (same opcode) | CT meaning |
|---|---|---|---|---|---|
| `$C4` | 1 | `EVENT_VOLUME` | track volume | same | same |
| `$C5` | 2 | `EVENT_VOLUME_FADE` | volume fade (length, target) | same | same |
| `$C6` | 1 | `EVENT_PAN` | pan | same | same |
| `$C7` | 2 | `EVENT_PAN_FADE` | pan fade | same | same |
| `$C8` | 2 | `EVENT_PITCH_SLIDE` | pitch slide (length, semitones) | same | same |
| `$C9` | 3 | `EVENT_VIBRATO_ON` | vibrato on | same | same |
| `$CA` | 0 | `EVENT_VIBRATO_OFF` | vibrato off | same | same |
| `$CB` | 3 | `EVENT_TREMOLO_ON` | tremolo on | same | same |
| `$CC` | 0 | `EVENT_TREMOLO_OFF` | tremolo off | same | same |
| `$CD` | 1 | `EVENT_PAN_LFO_ON` | pan LFO on | same | same |
| `$CE` | 0 | `EVENT_PAN_LFO_OFF` | pan LFO off | same | same |
| `$CF` | 1 | `EVENT_NOISE_FREQ` | noise frequency | same | same |
| `$D0` | 0 | `EVENT_NOISE_ON` | noise on | same | same |
| `$D1` | 0 | `EVENT_NOISE_OFF` | noise off | same | same |
| `$D2` | 0 | `EVENT_PITCHMOD_ON` | pitch modulation on | same | same |
| `$D3` | 0 | `EVENT_PITCHMOD_OFF` | pitch modulation off | same | same |
| `$D4` | 0 | `EVENT_ECHO_ON` | echo on | same | same |
| `$D5` | 0 | `EVENT_ECHO_OFF` | echo off | same | same |
| `$D6` | 1 | `EVENT_OCTAVE` | octave (absolute) | same | same |
| `$D7` | 0 | `EVENT_OCTAVE_UP` | octave up | same | same |
| `$D8` | 0 | `EVENT_OCTAVE_DOWN` | octave down | same | same |
| `$D9` | 1 | `EVENT_TRANSPOSE_ABS` | transpose (absolute, signed) | same | same |
| `$DA` | 1 | `EVENT_TRANSPOSE_REL` | transpose (relative) | same | same |
| `$DB` | 1 | `EVENT_TUNING` | per-note tuning word | same | same |
| `$DC` | 1 | `EVENT_PROGCHANGE` | program change = SRCN slot | same | same |
| `$DD` | 1 | `EVENT_ADSR_AR` | ADSR attack/decay rates | same | same |
| `$DE` | 1 | `EVENT_ADSR_DR` | ADSR decay rate | same | same |
| `$DF` | 1 | `EVENT_ADSR_SL` | ADSR sustain level | same | same |
| `$E0` | 1 | `EVENT_ADSR_SR` | ADSR sustain rate | same | same |
| `$E1` | 0 | `EVENT_ADSR_DEFAULT` | ADSR default | same | same |
| `$E2` | 1 | `EVENT_LOOP_START` | counted loop start | same | same |
| `$E3` | 0 | `EVENT_LOOP_END` | counted loop end | same | same |
| `$E4` | 0 | `EVENT_SLUR_ON` | slur on | same | same |
| `$E5` | 0 | `EVENT_SLUR_OFF` | slur off | same | same |
| `$E6` | 0 | `EVENT_LEGATO_ON` | legato on | same | same |
| `$E7` | 0 | `EVENT_LEGATO_OFF` | legato off | same | same |
| `$E8` | 1 | `EVENT_ONETIME_DURATION` | one-time duration | same | same |
| `$E9` | 2 | `EVENT_JUMP_TO_SFX_LO` | jump to SFX table, low half | same | same |
| `$EA` | 2 | `EVENT_JUMP_TO_SFX_HI` | jump to SFX table, high half | same | same |
| **`$EB`** | **1** | (`EVENT_END` in VGMTrans's map) | end — one operand byte per the table [M]/[U] | End (0 operands) | End (0) |
| `$EC-$EF` | 0 | `EVENT_END` | end | same | same |
| `$F0` | 1 | `EVENT_TEMPO` | tempo | same | same |
| `$F1` | 1 | `EVENT_TEMPO_FADE` | tempo fade | same | same |
| `$F2` | 1 | `EVENT_ECHO_VOLUME` | echo volume | same | same |
| `$F3` | 1 | `EVENT_ECHO_VOLUME_FADE` | echo volume fade | same | same |
| **`$F4`** | **1** | **`EVENT_VOLUME_ALT`** | **volume (alternate) — VGMTrans emits Expression (`addExpression(vol&$7F)`)** | **MasterVolume** | **MasterVolume** |
| `$F5` | 3 | `EVENT_LOOP_BREAK` | loop break (count + u16 destination) | same | same |
| `$F6` | 2 | `EVENT_GOTO` | goto (u16) | same | same |
| **`$F7`** | **1** | **`EVENT_ECHO_FEEDBACK`** | **echo feedback set** | EchoFeedbackFade (2) | EchoFeedbackFade (2) |
| **`$F8`** | **1** | **`EVENT_ECHO_FIR`** | **echo FIR filter set** | EchoFirFade (2) | EchoFirFade (2) |
| **`$F9`** | **1** | **`EVENT_CPU_CONTROLED_SET_VALUE`** | **CPU-controlled set value (not music)** | IncCpuSharedCounter (0) | CpuControlledSetValue (1) |
| **`$FA`** | **3** | **`EVENT_CPU_CONTROLED_JUMP_V2`** | **CPU-controlled conditional jump v2 (not music)** | ZeroCpuSharedCounter (0) | CpuControlledJumpV2 (3) |
| **`$FB`** | **0** | **`EVENT_PERC_ON`** | **percussion mode on** | IgnoreMasterVolume (0) | PercOn |
| **`$FC`** | **0** | **`EVENT_PERC_OFF`** | **percussion mode off** | CpuControlledJump (2) | PercOff |
| **`$FD`** | **1** | **`EVENT_UNKNOWN1`** | **unknown, one operand** | End (0) | VolumeAlt (1) |
| **`$FE`** | **0** | **`EVENT_UNKNOWN0`** | **unknown, no operand** | End (0) | End |
| `$FF` | 0 | `EVENT_END` | end | End | End |

The corpus census over all 24 fixtures (Lead's termination walk, `scratch/rd/walk1.py`, then the
round's own decoder) is: `$C4-$CB`, `$CD-$CF`, `$D0`, `$D2`, `$D4-$DA`, `$DC-$DF`, `$E0-$E6`,
`$E8`, `$F0-$F2`, `$F4-$F8`, `$FB`, `$FC`, plus `$FF` at track ends. **No `$EB`, `$F9`, `$FA`, `$FD` or
`$FE` occurs in the 24 fixtures** [M], so their mappings are a documented plan rather than a measured
need — said rather than assumed.

The converter's measurement of that census, after the BSGAME mapping was implemented (rd-ff7,
`tests/rd_convert.cpp`, **757 checks, 0 failures**) [M]:

* **11,496 notes** decoded across the 24 fixtures (identical to the decoder's own pinned census) and
  **152 converted tracks**; every song's converted FF7 `Note` events equal the decoder's note count.
* **`$F4` Volume(Alternate): 402 sites** in the corpus → exactly 402 `0xA8 Expression` cues, as a
  product with the `$C4` cell; `$C4` sites are emitted as the same product path. (The native `rd`
  writer's inverse convention, agreed with the writer: an FF7 `0xA8` becomes RD `$C4` and no separate
  `$F4` is written, because the alternate cell is unity in every RD capture — audibly exact, documented
  rather than silent.)
* **`$F7` echo feedback: 24 sites** and **`$F8` echo FIR: 24 sites** across the corpus, both counted as
  approximated; the feedback value is recorded in the model's SNES echo state, the FIR index is
  unlocated (FF6's own FIR table is also unfound, Rule E-2) so identity taps are kept and named.
* **`$FB`/`$FC` percussion-on/off in 5 songs**, converted through the CT percussion path: drum programs
  `64 + index`, keys `60 + index` verified in the model; the kit table itself remains the named gap.
* **Unmapped commands: 0** on all 24 songs; every conversion report carries a `BSGAME command ledger:`
  line with the mapped/approximated/report-only/end counts per song (e.g. song 01: 638 mapped / 4
  approximated / 0 report-only / 7 end; song 13: 2261 / 10 / 0 / 0).
* `$F9`/`$FA`/`$FD`/`$FE`/`$EB`: zero sites in the corpus → classified as report-only/plan, not a
  measured need.

**The `$EB` discrepancy, stated rather than smoothed over.** The cartridge's own table gives `$EB` one
operand, while VGMTrans's BSGAME map treats `$EB` as `EVENT_END` with none (VGMTrans parses by its event
map, not by the length table). This build follows the format's table for widths — that is what keeps a
walk synchronised — so `$EB` is `End (one operand)` and the walk consumes the byte before stopping.
Zero occurrences in the corpus means the difference is unexercised; both readings are recorded [M]/[U].

### 3.7 What is different from CT/FF6 V4, in one table

| fact | FF6 V4 | CT V4-CT | **RD V4-BSGAME** |
|---|---|---|---|
| command-length table | FF6's (ARAM `+0x18F9`) | CT's (`+0x13CC`), 4 entries differ | **DT/BSGAME's (`+0x1664`), 7 entries differ from FF6** |
| driver table offsets | ladder `+0x15D1`, pitch `+0x158F` | ladder `+0x1BB3`, pitch `+0x1B6D` | **ladder `+0x1E3B`, pitch `+0x1DF5`** |
| song header / track base | `$1C00` / `$1C24` | `$2000` / `$2024` | **`$2400` / `$2424`** |
| driver image window | `$0200..$19B6` | `$0200..$1E00` | **`$0200..$21C0`** |
| timer 0 | `$27` | `$2A` + operand scale +20/256 | **`$27`, no scale** |
| note ladder | V4 14-entry | same | same (RS2 table) |
| top-of-map commands | `$F4` MasterVolume, `$F7/$F8` fade forms, `$F9/$FA` counters, `$FC` CPU jump | CT's four (`$F9-$FD`) | **BSGAME's (`$F4` VolumeAlt, `$F7/$F8` sets, `$F9/$FA` CPU, `$FB/$FC` perc, `$FD/$FE` unknown)** |

### 3.8 Can the profile be shared with the other BSGAME titles?

**Yes structurally, but this round proves RD only and refuses other drivers by name.** The `BSGAME`
minor, the DT vcmd table, `ARAMBase=$2424` and the BS event map are shared by Square's other
Satellaview titles — loveemu's notes list `dt-12.spc` (DynamiTracer) and the other BS titles on the
same row, and VGMTrans keeps one `AKAOSNES_V4_BSGAME` enumerator for all of them. So the decoder and
writer built here are the *family's* code, parameterised by the profile; they are not a one-off.
What this round does **not** claim: DynamiTracer, Koi ha Balance and Treasure Conflix are **out of
scope** — the RD fixtures are the only corpus measured, the ROM module detects RD's own cartridge by
its own structures and refuses any other image (an unsupported BSGAME cartridge would be refused with
"not a Radical Dreamers cartridge", never decoded as RD), and no claim is made about those games'
song tables, sample banks, SFX tables or driver variants. Adding one is a new fixture corpus plus its
own ROM/SFX profile — the profile surface here is ready for it.

### 3.9 Uncertainties this profile still carries

* **[U] `$EB`'s meaning and width** — see §3.6 (table says 1, VGMTrans says end/no operand, corpus
  silent).
* **[U] `$FD`/`$FE`** — VGMTrans calls them unknown; corpus has no occurrence. Reported, never
  executed as music.
* **[U] `$F4 Volume (Alternate)`'s exact law** — VGMTrans emits it as MIDI Expression with the operand
  masked to `$7F`; the driver's own scaling is not disassembled. The converter maps it as an
  expression cue and says so.
* **[U] The percussion kit table** — `$FB`/`$FC` switch mode; the kit's location/format in the RD
  driver is not established (the CT round's `$F120` equivalent). Notes in percussion mode are events;
  the kit mapping is a named gap, exactly as CT's was before its instrument definition.
* **[U] The second header pointer set** — repeated values in every RD record, meaning not established;
  carried but unused.
* **[C] The driver's own command-address table at `$17EC`** is located but not yet disassembled
  handler-by-handler; the meanings above come from VGMTrans's map plus the corpus census. The
  round-trip (§6.7) is what will falsify a wrong command meaning, because the driver itself plays the
  emitted bytes.

---

## 4. The cartridge (headerless in the LoROM sense)

### 4.1 The image

`BS Radical Dreamers ... [n].sfc` is **2,097,152 bytes**, sha256
`83bb5839ed560c05cb98df5bdbcf0ff9f613c5083fa0a097b8536498f47ae48a`. The task's note is right that the
standard **LoROM** title area at `$7FC0` is 65C816 code, so a LoROM header read cannot identify it.
The image is in fact a **HiROM** image: it carries a HiROM internal header at file `0x00FFC0`
(map mode `$31` = HiROM+FastROM, ROM size `$0B` = 2 MiB) whose title reads `RADICAL DREAMERS 1.4 `
— **the fan translation patch's title**, so the probe must not use it either. Detection is therefore
structural: size plus the driver's own table fingerprints [M].

### 4.2 Structural detection recipe (independent of header and filename)

Three single-hit fingerprints identify the image [M]:

1. size is exactly 2 MiB;
2. the **60-byte BSGAME vcmd length table** (§3.2) occurs **exactly once** in the ROM, at file
   **`0x0D2260`**, which is `driverRomBase + 0x1664` ⇒ **driver ROM base `0x0D0BFC`**, i.e. ROM file
   offset ↔ ARAM `$0200`, **delta `0x0D09FC`**;
3. at `driverRomBase + 0x1E3B` the note ladder occurs once (file `0x0D2A37`), and at
   `driverRomBase + 0x1DF5` the 12-word pitch table occurs once (file `0x0D29F1`).

A candidate that fails any test is refused with the failed test named; no title and no filename is
read. The driver image block is `0x1FC0` bytes and does not wrap the 64 KiB ARAM window.

### 4.3 ROM→ARAM mapping

* **Driver**: ARAM `$0200..$21C0` ← ROM `0x0D0BFC..` (delta `0x0D09FC`). Pages `$0200-$1200` and
  `$1600-$1F00` are byte-identical to the ROM in all 24 snapshots; `$1300-$1500` and `$2000-$21xx` hold
  runtime state whose static tables still match the ROM [M].
* **Song**: the whole record is copied to ARAM `$2400` verbatim. HiROM bank **`$CF`** = file base
  `0x0F0000`; a record is `u16 totalLength` + the 36-byte header + the track region, and
  ARAM `$2400 + k` = ROM `(0x0F0000 + recordOffset) + k`. Verified byte-exact for all 24 fixtures [M].
* **Sample/DIR regions** (resident and per-song blocks) map to ROM at their own deltas; see §4.7.

### 4.4 The music records and the game's own song table

The 24 music records are a **contiguous, length-prefixed sequence** at file `0x0FB192..0x0FFB2B`
(16,281 bytes of record data + 24×2 length words), followed by `$FF` fill to `0x100000` [M]. Record
layout:

```
u16 totalLength          == 0x24 + track span
36-byte V4 header        (same bytes as ARAM $2400)
track region             (span bytes; same bytes as ARAM $2424 onward)
```

**The game's song table is at file `0x0D4208`** (HiROM SNES address **`$CD:4208`**): **24 entries ×
3 bytes** = `u16 offset (LE) + u8 bank ($CF)`, each pointing at a record start; all 24 resolve to the
records above [M]. Its consumer code at file `0x0D04D7` hand-decoded [C] does exactly the documented
shape: `LDA $05 / AND #$00FF / STA $82 / ASL A / CLC / ADC $82 / TAX` — `songId * 3` into the table —
then reads the record's `u16` length through the 24-bit pointer and streams bytes to the APU ports
`$2141/$2142/$2143`. That is the complete answer to "how does the game choose a song": a 24×3 pointer
table, not a scanned structure.

Game record id ↔ fixture (the table order is the game's sound-id order, which is **not** the fixture
numbering — record 0 is "Huh") [M]:

| record | fixture | record | fixture | record | fixture |
|---|---|---|---|---|---|
| 0 | 24 Huh | 8 | 11 Portal to Open Grounds | 16 | 22 River Ambience |
| 1 | 01 Summer Day | 9 | 23 Wind Ambience | 17 | 06 Viper Mansion |
| 2 | 08 Far Promise ~ Dream Shore | 10 | 21 Ratchet Ambience | 18 | 03 Strange Presentiment |
| 3 | 09 Requiem ~ Dream Shore | 11 | 16 Dungeon Ambience | 19 | 12 Facing |
| 4 | 07 The Girl Who Stole the Stars | 12 | 17 Footsteps Ambience | 20 | 14 Epilogue ~ Dream Shore |
| 5 | 05 Gale | 13 | 18 Forest Ambience | 21 | 15 Ending ~ Le Trésor Interdit |
| 6 | 02 Under the Moonlight | 14 | 13 Final Confrontation | 22 | 19 Industrial Ambience |
| 7 | 10 Frozen Flame | 15 | 04 Sneaking Around | 23 | 20 Poltergeist Ambience |

The list the application shows is in **fixture order 01..24** (the user's naming convention), carrying
the game record id as the decode handle, so first title = "01 Summer Day" and last = "24 Huh".

### 4.5 Titles

The cartridge has **no music title table** [M]: every fixture name, ID666 title and ASCII run search
finds only dialogue/translation text at unrelated offsets, no 24-name table. Titles therefore come
from the fixture naming convention (the round's canonical list, §2), with the per-snapshot ID666
titles carried as an alternate source where present (`01 Summer Day` carries "Day of Summer",
`06 Viper Mansion` carries "Snakebone Mansion", `07` "The Girl Who Stole the Star", `18` "Voices",
`24 Huh` "Huh?"). The generated header records which source supplied each title.

### 4.6 Sample bank and the S-DSP directory

All 24 snapshots hold S-DSP `DIR = $22` ⇒ the sample-directory table is at ARAM `$2200` (128 entries)
and the sequence header sits immediately above it at `$2400` [M]. The cartridge's **resident** set is
exactly **three** boot-uploaded blocks [M]:

| what | ROM file offset | length | ARAM destination |
|---|---|---|---|
| resident SFX stream bank | `0x0D348D` (length word `0x0C00` at `0x0D348B`) | `0x0C00` | `$3300` |
| resident BRR samples (DIR slots 0–6) | `0x0D2BEF` | `0x085E` | `$3F00` |
| static S-DSP DIR prefix (15 entries) | `0x0D344F` | `0x003C` | `$2200` |

The resident DIR slots and their loop words (identical in 24/24 snapshots): slot 0 `$3F00`/`$3F1B`,
slot 1 `$3F5A`/`$3F75`, slot 2 `$3F87`/`$3FA2`, slot 3 `$3FB4`/`$3FCF`, slot 4 `$3FEA`/`$43AD`,
slot 5 `$46E0`/`$46E0`, slot 6 `$4704`/`$471F`; slots 7–31 are `$FFFF` (absent). (`$3400-$3F00` is the
second half of the *same* `0x0C00`-byte SFX-bank upload, not a separate block — a first draft of this
table said otherwise and the measurement corrected it.) The **per-song sample packets** are selected by
a 24×16 `u16` sample-id list at ROM `0x0D4250` indexing a 42-entry 3-byte pointer table at ROM
`0x0D408E`, and the game builds the per-song DIR entries in WRAM (tables at `0x0D4250`/`0x0D41B4`) and
uploads them through APU command 2 [C]. **That composition is not reconstructed [U]**: a synthesised
`.spc` from the ROM carries the driver, the record, the SFX bank, the resident samples and the static
DIR prefix only. Consequence, named wherever it shows: a ROM song's **own** samples are absent from
playback (the bank covers DIR slots 0–6) and the per-slot tuning page (`$2300`, below) is per-song
runtime state the synthesis does not rebuild, so ROM rows land on unity key 69 rather than the capture's
tuning. The `.spc` route, the native writer and the FF7/PSF path do not depend on this.

### 4.7 The sound effects

The RD driver serves sound effects from a **resident bank**: a `u16` length `0x0C00` at ROM
**`0x0D348B`**, payload at ROM **`0x0D348D`**, uploaded to ARAM **`$3300`** [M]. Its pointer table is
**112 `u16` slots at ARAM `$3304`** (ROM `0x0D3491`, slot *i* at `0x0D3491 + 2i`): a slot is ABSENT
when it is `0` — three slots are absent, leaving **109 populated effects** in slots 0–111. Each
populated slot's stream starts in the bank (streams from ARAM `$3700`; a stream's ROM file offset is
`0x0D348D + (ptr - $3300)`) and uses the same AKAO command format and widths as the music (the
BSGAME 60-byte table, first command `$C4`). **All 109 walk to an End opcode** (`$EB`, `$EC-$EF` or
`$FF`) *inside* the bank — none leaves it — so every row is a decodable stream rather than a dangling
pointer [M]. That is the answer to "where is the SFX table": a resident, boot-uploaded bank addressed
through the same V4/BSGAME command vocabulary — not a cartridge pointer table like FF4's.

Playability is proved, not assumed: `buildRdSfxSpcFromRom` copies a stream to ARAM `$2424` and writes a
fabricated 36-byte header pointing at it at `$2400`, so the **same** BSGAME walk the music uses decodes
it (slot 0: 1 active track, 2 source notes, 6 events; the converted sequence and the resident-slot bank
come out of the one `.spc` path). The list is positional (`Sound Effect NN` — slot id in hex) because
the cartridge names no effects, and the game's own id→effect mapping through the APU port protocol is
not traced [U]. The 8 "ambience" fixtures are **music records** (§2), not effects, so the effect list
is not where those belong.

### 4.8 Open questions about the cartridge

* Are the SPC's runtime data uploads replayable enough for a ROM **export**? The `.spc` path is the
  round's export proof; ROM export is optional and separately costed (§6.8).
* The sample-bank part of a synthesized `.spc` (DIR + blocks + DSP registers) is the FF5/SD2
  synth-snapshot shape; its exact register provenance is being measured.

---

## 5. Model and effect mapping: BSGAME → the central model → FF7

The central model is AVOID-CANON: the FF7-shaped `codec::akao::Sequence` every importer produces. The
decoder emits `Ff6Song`/`Ff6Track` for the BSGAME variant (rd-decode, §8 evidence), and the converter
maps it to the model. Every BSGAME command belongs to exactly one class, and the classification is
public data (`ff6BsGameCommandMap()` + a census) so a report and a test can both enumerate it:

| class | commands |
|---|---|
| **shared V4, identical to FF6/CT** | `$C4-$E3` (`$C4` Volume, `$C5` VolumeFade, `$C6` Pan, `$C7` PanFade, `$C8` PitchSlide, `$C9` VibratoOn, `$CA` VibratoOff, `$CB` TremoloOn, `$CC` TremoloOff, `$CD` PanLfoOn, `$CE` PanLfoOff, `$CF` NoiseFreq, `$D0/$D1` NoiseOn/Off, `$D2/$D3` PitchModOn/Off, `$D4/$D5` EchoOn/Off, `$D6-$D8` Octave, `$D9/$DA` Transpose, `$DB` Tuning, `$DC` ProgramChange, `$DD-$E1` ADSR, `$E2/$E3` counted loop, `$E4-$E7` slur/legato, `$E8` OnetimeDuration, `$E9/$EA` JumpToSfx) |
| **mapped to an FF7 cue** | `$F0` tempo (law §3.5, mid-song changes carried), `$F1-$F3` tempo/echo-volume fades, `$F4` VolumeAlt → FF7 Expression (`0xA8`, operand `& $7F`, combined with `$C4` as the existing CT `$FD` VolumeAlt path does), `$F5` loop break (volta not modelled; the song loop comes from the layout, named diagnostic), `$F6` goto (in-stream `0xC8`/`0xCA` loop form, the proven FF6 path), `$FB/$FC` percussion mode (reuses the CT percussion path: notes re-keyed to `64+index`, key `60+index`) |
| **approximated, named diagnostic** | `$F7` echo feedback (FF7 has reverb preset/depth only — no EFB; the value is recorded in the model's SNES echo state, no FF7 cue is invented, counted as approximated), `$F8` echo FIR (the driver FIR table is not located — FF6's is also unfound, Rule E-2 — identity taps kept, counted), `$EB` end (operand consumed per the table) |
| **report-only (not music)** | `$F9` CPU-controlled set value, `$FA` CPU-controlled jump v2, `$FD`/`$FE` unknown, all counted with named diagnostics and never emitted as cues |
| **end** | `$EC-$EF`, `$FF` (and `$EB`) |

Effect-lane/typed-node plan (docs/114–116): the commands that are per-track automation become the
model's existing typed lanes — volume/expression (`$C4`/`$F4`), pan (`$C6`), pitch slide (`$C8`),
vibrato/tremolo (`$C9`/`$CB`), ADSR (`$DD-$E1`), echo on/off (`$D4/$D5`) and echo feedback/FIR
(`$F7`/`$F8`, recorded as the model's echo state where FF7 cannot carry the setting). The report-only
set has no lane: it is a diagnostic count, because pretending `$F9`/`$FA` are music would put
non-musical events on an editor lane. The en+ja explanation strings for the new report lines live in
the locale catalogs (§8).

---

## 6. The native `rd` output driver

### 6.1 Does Radical Dreamers' driver really require its own writer?

**Yes — and the round's proof is the same-game round-trip, not an assertion.** An exported `.spc`
follows the user's unedited driver: the writer copies the base snapshot's ARAM wholesale and replaces
only the song's own bytes. If the song bytes are written in another V4 minor's vocabulary, the RD
driver reads them with its own command-length table and its own top-of-map meanings, so the walk
desynchronises at the first differing command. The concrete differences that make FF6/CT writers
unusable for RD are in §3.7: the vcmd table (7 entries differ from FF6, 3 from CT), `$F4` means
VolumeAlt instead of MasterVolume, `$F7`/`$F8` are one-operand sets instead of two-operand fades,
`$F9`/`$FA` are CPU-controlled instead of counters, `$FB`/`$FC` are percussion mode instead of
IgnoreMasterVolume/CPU-jump, and the song lives at `$2424` with a `$2400` header instead of
`$1C24`/`$1C00` or `$2024`/`$2000`. A native writer must reproduce that profile, and the round proves
it by writing a `.spc`, re-importing it with the RD decoder, and comparing notes/effects
(§6.7, §8). BSGAME being the Satellaview family's shared minor (§3.8) means this writer is the
family's writer, not a one-off — but only RD is proved here.

### 6.2 Base snapshot and the supplied base

The writer follows the FF4/FF5/FF6/CT rule: the caller supplies an **unedited RD `.spc`**; the writer
copies it and replaces only the song region. The application supplies the base itself (the user's
2026-10-18 instruction: *"why aren't we supplying it for them?"*): `tools/make_snes_export_base.py`
gains `--only rd`, scans `RDSNES/*.spc`, picks the snapshot with the **largest usable song region**,
and emits `rd_export_base_generated.h` (a committed 65,920-byte reference image with sha256
provenance — the same precedent as `ff4/ff5/ff6/ct_export_base_generated.h`; fixtures stay
gitignored), exposed through `suppliedSnesExportBase("rd")`. The usable region is computed the way the
encoder computes it (from `$2424` to the first used S-DSP DIR sample start, using the snapshot's own
DIR page `$5D`), never guessed. When the loaded document came from an RD `.spc` or an RD ROM song, its
own snapshot is preferred over the supplied base, so an export keeps the user's file's state.

### 6.3 Strategy: verbatim-first, then the full encoder

docs/133 §5.1's Phase C rule applies unchanged: **verbatim first**. Before any per-command encoder
exists, the writer must reproduce an unedited RD song's bytes from the decoded model (a "same bytes
in, same bytes out" pass over the song region), which proves the command vocabulary and the region/
pointer layout against the game's own data. Only then does the full encoder (edited/transposed/
converted songs) build on the same emitter. The round records which of the two is delivered; either
way the default target is `rd`, never ff7.

### 6.4 Encoding BSGAME

The song is written as the RD driver expects it (§3.4): a 36-byte header at `$2400` (`romBase`,
`endAddr`, 8 track pointers) and the track region from `$2424`. Notes are emitted as
`octave*14 + index` bytes with the §3.3 ladder; commands use the §3.2 widths and the §3.6 map. The
encoder's vocabulary is the **central model's** FF7-shaped events, translated to BSGAME exactly as the
converter's inverse: volume/expression → `$C4`/`$F4`, pan → `$C6`, pitch slide → `$C8`, vibrato/
tremolo → `$C9`/`$CB`, ADSR → `$DD-$E1`, program change → `$DC` (SRCN slot), loop → `$E2`/`$E3`/`$F6`,
tempo → `$F0`, echo routing → `$D4`/`$D5`, echo feedback/FIR → `$F7`/`$F8`, percussion mode → `$FB`/
`$FC`. Effects the target cannot express are counted in an `OutputReport` loss ledger with named
diagnostics (the `core/include/akseq/driver/driver.h` contract), never dropped silently.

### 6.5 Instruments, sample bank, zero page, echo/ADSR, ARAM budget

* **Samples**: the base snapshot's sample bank and DIR are copied untouched; a song whose programs do
  not address slots the base's DIR provides is refused by name (or mapped through the caller's
  `programMap`, the existing SNES-writer contract). A same-game RD export therefore keeps the game's
  own BRR bytes verbatim.
* **Zero page / driver state**: only the cells the song owns are written (the captured snapshot's
  driver state otherwise stays); the echo/ADSR registers are written from the model's SNES echo state
  where the song carries one, otherwise the base's measured block is kept and the report says so.
* **Start-song entry**: the snapshot resumes at the capture's own PC (measuring the 24 rips: nine sit at
  `$1760`, the rest at `$04AE`/`$098A`/`$174A`/`$17DB`/`$02E7`/`$0520`/`$0492`/`$0510`/`$0969`/`$051E`/
  `$03AD`) — the SPC header's PC field is at 0x25, the project's own `kPcOffset`. An exported file must
  instead enter the driver's own start-song loader so the new song plays from its beginning. RD's start
  path was measured from the driver's own bytes [M]: the main-CPU command poll at ARAM `$0C3A` reads
  ports `$F4-$F7` into `dp $8E-$91`, a jump table at `$1918`/`$1938` dispatches on `X & 0x0F`, and the
  song-load routine is at ARAM **`$0DE2`** (clears the active mask `dp $53`, fades `$54/$56/$58`,
  `$22/$23/$24`, `$5A/$5C/$60/$7C/$7B/$D9`, sets `$47=1`/`$48=$FF`, copies the 16 header bytes from
  `$2403 + dp $C2` into `dp $02..$11`, relocates with `dp $00/$01 = $2424 - D`, writes `E` to `dp $9C`,
  then per track: NULL when the pointer equals `E`, else OR the voice mask bit, relocate, and clear the
  track state through `$0D78`; the routine ends `RET`). Its caller is at **`$0D4C`** (`CALL $0DE2`),
  followed by the start tail at `$0D4F` (volume-ramp calls, `dp $8A/$8C = $54/$58`, then `X = #$FF`,
  `SP = X`, `A = $FD`, `JMP $02A5` — the main loop). **The writer's chosen entry is PC = `$0D4C` with
  state `dp $C2 = 0x10`, `dp $53 = 0`, S-DSP `KON = 0`, `KOFF = $FF`; the timer is armed by the
  restored I/O cells `ARAM $F1 = $03` and `$FA = $27`.** The KON clear is not cosmetic: every RD capture
  has nonzero KON (song 01: `$19`), so a file that kept it would key the base song's held notes before
  the new song's first tick. Both facts are in the export report — never guessed.
* **Budget**: the SPC700 has 64 KiB of ARAM, and the song region is bounded by the sample data above
  it. The writer reports used/capacity; a song that does not fit is refused by name, never truncated.

### 6.6 Registration and the default target

The output driver is registered through the plugin contract alongside `ff4`/`ff5`/`ff6`/`ct`: id
**`rd`**, `AkaoVersion::SnesV4`, `ChannelAllocation::OneToOne` (eight voices, one per track),
`OutputForm::SpcSnapshot`, a driver base wanted (supplied or loaded). The catalogue row in
`config/driver.h` is `Current`, `isSnesWriterDriverId("rd")` is true, and
`config::kSourceOutputTargets` carries `{"rd","rd"}` so `driver::outputTargetForSource("rd")` answers
`rd` by the same-id rule. That is what every load path, the Song List's preferred target and every
export path read; `ff7` remains a registered, selectable target that is never chosen by default for an
RD session. A test asserts both halves, and a negative test asserts the fallback ordering would give
`ff7` if `rd` were unregistered (so the assertion cannot pass by accident).

### 6.7 Round-trip and loss ledger

Same-game first: decode an RD `.spc` → model → `exportRdSpc` → `.spc` → re-import with the RD decoder,
comparing per-track note counts and ticks, the event census, the header pointers, and the sample/
driver bytes outside the written region (they must be byte-identical to the base). Then cross-source:
an FF7-shaped/other-game model written into `rd` with the loss ledger naming every approximation
(program-map remap, dropped effect, percussion-kit gap). The independent oracle is VGMTrans: the
exported `.spc` must decode to the same note counts it does for the source snapshot.

### 6.8 ROM export (optional, costed)

Writing the cartridge back is **not** this round's deliverable. The ROM route's import is proved; a
ROM export would have to place a record by moving records or finding free space in bank `$CF` — a
separate piece of work with its own tests, and it must never block the `.spc` writer. Costed and
deferred with the reason, per the task's "optional".

---

## 7. Plan: fixture gating, corpora, oracles, tests

**Fixture gating.** Every corpus section is gated on `RDSNES/` and exits 3 (SKIP) without it;
tests/CMakeLists.txt passes `AKSEQ_RD_DIR`. Fixture-free sections pin the tables, widths and
classification so a table edit fails the build/tests without the fixtures. Fixtures and the ROM are
never committed.

**Corpora.** 24 `.spc` snapshots (16 music + 8 ambience); the ROM; the VGMTrans MIDI/SF2 exports as an
independent oracle; the round's own decode census as the second.

**Oracles.** (1) VGMTrans CLI: all 24 files decode as AKAOSNES_V4_BSGAME, per-file MIDI note counts and
tempo (§2); (2) the SPC snapshots themselves: a written `.spc` re-imported must equal the model; (3)
the app's own Player: a rendered buffer must be non-silent (peak > 0) for an exported file; (4) the
ROM's game song table: the 24×3 table must resolve every record, and each record must match its
fixture's ARAM bytes; (5) for a playback-accuracy cross-check, Mesen 2 MCP (headless only, per
docs/132: never windowed, never a Zone.Identifier binary, one socket at a time) and the application's
own MCP (`--mcp-port`) where the round uses them — structural + Player-render + VGMTrans evidence is
the baseline, emulator evidence is recorded with its exact command.

**Tests (all registered in tests/CMakeLists.txt with SKIP 3):**

| test | what it pins |
|---|---|
| `rd_snes` | BSGAME profile tables (vcmd table byte-exact vs VGMTrans, ladder, pitch, offsets, bases), command widths/semantics, probe detects all 24 fixtures as BsGame, decode census per song, FF6/CT no-regression |
| `rd_rom` | headerless structural probe, driver base + three single-hit fingerprints, 24×3 game table at `0x0D4208`, record/table mapping 24/24, title list first/last, `buildRdSpcFromRom` decode equality, SFX rows (or honest partial), non-RD ROM refusal |
| `rd_spc_export` | `rd` output driver registration + default target, same-game round-trip note/tick equality, base bytes byte-identical outside the region, BSGAME emissions, ARAM/region budget, Player render non-silent |
| `rd_convert` | BSGAME→FF7 classification table pinned, tempo law, per-song conversion census, no silent drop, PSF export + reload note/track equality, `ff7` selectable/not-default |
| existing suites | `driver_registry`, `loc_catalog` (en+ja), `ff6_*`/`ct_snes` conversion regressions, plus the full `ctest` and every `gate_` |

---

## 8. Verification record (2026-10-24)

**Commits.** `c71fce3` is the RD core (decoder/profile, headerless-cartridge module, native `rd` writer +
supplied base, FF7/PSF conversion, registry/target policy, CMake and the four tests below); `b5db112` is
the UI wiring, this document, the STATE/86 entries and the screenshots, on top of it on `main`. Both are
pushed. A clean detached worktree at `b5db112` was built to prove the committed snapshot itself compiles:
its core + tests build clean, and the full tree (Qt shell included) builds clean once the other
workstream's still-uncommitted `snescart_rom.*` files — which an earlier multi-agent commit (`0d3fcc1`)
had already referenced from `ui/shell.cpp` without committing them — are supplied locally in that
worktree. That HEAD-of-main break therefore predates this round's commits and belongs to that
workstream; it is recorded here rather than papered over. Fixtures (`RDSNES/`, `FF7PSF/`, …) are
gitignored and appear in neither commit.

**Suite — build-rd (Release/Ninja, `-DAKSEQ_FIXTURE_DIR=FF7PSF`), fixtures present:** `ctest` **163/163
passed**, including every `gate_` test. The four RD tests:

| test | result |
|---|---|
| `rd_snes` | **446 checks / 0 failures** — BSGAME length table byte-exact vs VGMTrans, 24/24 probe+decode BsGame, 11,496 notes / 153 tracks, per-song census pinned, all tracks terminate, FF6/CT controls unchanged (0 false BsGame) |
| `rd_rom` | **590 checks / 0 failures** — structural probe (no header read), 24×3 game table resolving 24/24 records, fixture-order music list, 109 resident-bank SFX rows all walking to End, synthesised `.spc` decoding equal to the matching fixture, FF6 cartridge refused by reason |
| `rd_spc_export` | **172 checks / 0 failures** — supplied base/tables/capacity/refusals + same-game round trip (per-track notes, end classes, loop ticks, every note's tick+key+duration equal) + byte identity outside the rewritten region + Player peak + the default-target policy |
| `rd_convert` | **972 checks / 0 failures** — 60-command classification pinned, 24-SPC corpus with ledger census (unmapped 0 everywhere), `$E8` exactness, PSF export/reload |
| `--ui-strings` | **81 of 81 resolved** in `en` and `ja`, exit 0 both |
| `tools/selftests_all.ps1 -BuildDir build-rd` | **16 run, 0 failed, 0 skipped** (all `--selftest-*` flags exit 0) |

**The shipped path (headless; exact lines)** — `build-rd/ui/akseq-qt.exe`:

* **Default target:** `--spc "RDSNES\01 Summer Day.spc" --report` prints
  `spc-tracks: 7`, `spc-mapping: skipped: Radical Dreamers (SNES AKAO V4 BSGAME) -> rd needs no
  translation (PASS)`, `target bake target=rd source=rd baked=no`, and
  `hardware limits: output target 'rd' (chip SNES/SFC, 8 channel(s), 64 KiB ARAM); song 7 track(s); VU
  channels 1-8 normal, 9-24 RED; ARAM figure 30/64 KiB; pane "31K / 64K (48%)"; state=NORMAL` — `rd`
  is the session default and the hardware view switched to the SNES profile.
* **Cartridge auto-load:** `--rom <RD .sfc> --report` lists **24 songs**; opening row 0 prints
  `snes import: rom song 1 '01 Summer Day' -> 7 track(s), 934 note(s), ppqn 48`, `snes-mapping: skipped:
  Radical Dreamers (SNES AKAO V4 BSGAME) -> rd needs no translation (PASS)`, `snes-tempo: 72.12 BPM`,
  `target bake target=rd source=rd baked=no`, and the synthesis line naming exactly what was
  reconstructed (game id 1, record `0x0FB1BF`, driver `0x0D0BFC`, resident blocks, the boot DSP profile)
  **and what was not** (per-song sample packets; per-slot tuning). Row 23 opens `24 Huh` as 1 track /
  0 notes (an event-only record).
* **SFX list/open:** `--rom <RD .sfc> --snes-sfx 0` prints `snes-sfx: opened sound effect 0` and the
  resident-bank synthesis line (stream `0x0D388D`, 12 B; 7 resident DIR slots; id-to-game mapping `[U]`);
  slots 5 and others open the same way. The Sound Effects tab lists **109 sound effects** (screenshot).
* **FF7/PSF:** `--spc "RDSNES\01 Summer Day.spc" --output-driver ff7 --export-psf …` writes a
  377,216-byte PSF whose `psfinfo --disasm` reload reads `track bits: 0x00007F -> 7 track(s)`,
  `events: 1995 notes: 934`, `track 1 … endTick 8160 EVENT_END` — the source model's exact counts. The
  export's named report lines carry the ledger
  (`638 mapped / 4 approximated / 0 report-only / 7 terminator / 0 UNMAPPED`), the `$F7`/`$F8` echo
  approximation, the `$E8` exactness (2 overridden lengths, 2 via `0xA2 NextNoteLength`), the BSGAME
  envelope page `$2380` (24 program slots) and the BSGAME driver provenance.
* **Native `rd` export (gate):** `exportSnesSpc("rd")` writes **65,920 bytes, sha256
  `9ed735c259980414415e51f0201a6ceb04c497ef43e82c3893371e6641fe7358`**; the same-game round trip is
  exact on every started track and every note event; the byte diff against the base capture is 1,559
  bytes (PC 2, song header 20, track region 1,535, DSP KON/KOFF 2) with the driver image, all four
  BSGAME tables, DIR, tuning page, envelope page and the whole sample bank byte-identical; VGMTrans
  loads the exported file as BSGAME and its MIDI equals the source capture's (934 notes, lastTick 8158,
  same tempo map); the app's Player renders peak 4,122.

**8Cetra MCP** (`--mcp-port`, the shipped app): `akseq_status` on the RD snapshot reports
`driver: "rd"`, `format: "SNES AKAO V4"`, `bank: "game sample bank (slot-keyed, 10 articulations)"`,
`bpm: 72.1169`, `tracks: 7`, `total_seconds: 153.483` — the same facts the report prints, through the
application's own MCP.

**Mesen 2 MCP (headless fork, no Zone.Identifier, `--testRunner`, one socket):** the exported `.spc`
(sha256 `9ed735c2…`) loads with `rom_loaded: true` and the frame counter advancing; over 119 polls the
S-DSP shows **7 voices with ENVX > 0** (non-silent), `SRCN` 32/33/34 and DIR `$22`, the BSGAME
command-length table is intact at ARAM `$1864` (60/60 bytes vs VGMTrans' table), the re-encoded song
header is at `$2400`, DP `$C2 = $10`, and the timer I/O cells are restored (`$F1 = $03`, `$FA = $27`) —
the start contract the writer sets is what the driver executes.

**Screenshots (looked at, not inferred):** `docs/images/rd-spc-playing.png` (RD song playing: tick
40/8160, 72.12 BPM, 4/4, 7 tracks / 934 notes, SFC chip label, ARAM SNES/SFC 31K/64K, the tempo lane
showing the song's 40–72 curve), `docs/images/rd-rom-songlist.png` (24 songs in collection, first
"01 Summer Day", DRIVER MODE RADICAL DREAMERS, AKAO VERSION SNES AKAO V4, TARGET DRIVER dropdown
**RADICAL DREAMERS**), `docs/images/rd-rom-sfx-tab.png` (Sound Effects tab: **109 sound effects in
collection**, Sound Effect 00, ROM offset 0xd388d / 12 bytes, same target). The FF7 target remains
selectable in the same picker and is never the default (the gate asserts both halves, including the
negative check that an unregistered source still falls back to ff7).

**Honest limits recorded rather than hidden:** the ROM route's synthesised `.spc` carries the resident
samples/DIR prefix only (per-song sample packets `[U]`, so a ROM song's own samples are absent from
playback and its per-slot tuning page is not reconstructed — said in every import report line); the RD
FIR table is unlocated (identity filter + named loss); `$F9/$FA/$FD/$FE/$EB` are documented
plan/report-only classes with **zero corpus sites**; the per-program ADSR page `$2380` is wired for the
converter and the writer but the bank builder's one-line gate for RD rows lives in another workstream's
file and is recorded as the round's pending one-line integration (decode, write and PSF do not depend on
it); no package was built (only on request).

---

## 9. Open questions (recorded, not guessed)

1. **Where exactly are the ROM song table and SFX table?** — Song table **answered**: 24×3 at
   `0x0D4208` (§4.4). SFX table: pending §4.7.
2. **Are the SPC's runtime data uploads replayable enough for a ROM export?** — §6.8; the `.spc`
   writer is the round's export, ROM export costed and deferred.
3. **Is every RD "ambience" SPC a music song or an SFX/field loop?** — Answered: all 8 are music
   records in the game's music table (§2, §4.4).
4. **Does the RD driver require its own writer beyond the profile differences?** — Answered by §3.7
   and proved by the round-trip (§6.1, §8): yes.
5. **Is one base `.spc` enough for all RD songs?** — The writer's supplied base is one unedited
   capture chosen for the largest usable region; a song's own snapshot is preferred when loaded.
   Whether every RD song fits the supplied base's region is measured and reported (§6.5, §8).
6. **Which BSGAME commands have no FF7 representation, and how are they reported?** — §5: `$F7`/`$F8`
   approximated, `$F9`/`$FA`/`$FD`/`$FE` report-only, percussion kit a named gap; each is counted in
   the loss ledger and diagnosed by name.

---

## 10. Files

**Core / codec** (`c71fce3`): `core/include/akseq/codec/snes/akao_snes_v4.h` and
`core/src/codec/snes/akao_snes_v4.cpp` (BsGame variant: constants, tables, command semantics, model
fields); `core/include/akseq/codec/snes/ff6_spc_encode.h` / `ff6_spc_encode.cpp` (probe table addresses,
`decodeFf6AramSong`/`decodeFf6SpcSong`, BSGAME capacity/start path/writer branch, `$E8` write-back);
`core/include/akseq/codec/snes/akao_snes_v4_convert.h` / `akao_snes_v4_convert.cpp` (60-command map,
ledger, `$E8` Option-A exactness, PSF conversion); `core/include/akseq/codec/snes/akao_snes_rd_rom.h` /
`akao_snes_rd_rom.cpp` / `rd_rom_songs_generated.h` (headerless cartridge: probe, 24×3 table, records,
synthesised `.spc`, resident SFX bank); `rd_spc_encode.h` / `rd_spc_encode.cpp` (the `rd` entry point,
base validation, capacity, report) and `rd_export_base_generated.h` (supplied RD base); `snes_spc.h/.cpp`
and `snes_export_base.h/.cpp` (`"rd"` dispatch + supplied base); `core/include/akseq/config/driver.h`
and `core/src/config/instrument_standard.cpp` (the `rd` catalogue row, writer predicate,
source-target row, instrument profile); `core/src/driver/builtin_outputs.cpp` (RdOutputDriver);
`core/src/play/target_bake.{cpp,ff6.cpp,internal.h}` (V4 bake family under the target's own id).

**Tests** (`tests/rd_snes.cpp`, `rd_rom.cpp`, `rd_spc_export.cpp`, `rd_convert.cpp`; registered in
`tests/CMakeLists.txt` with `AKSEQ_RD_DIR` and `SKIP_RETURN_CODE 3`); `core/CMakeLists.txt` source
entries. **Tools:** `tools/make_rd_rom_songs.py` (regenerates the cartridge/table/SFX facts, `--check`
fails when stale), `tools/make_snes_export_base.py --only rd` (regenerates the supplied base).

**UI / policy:** `ui/shell.{h,cpp}` — the RD `.spc` variant in `openV4Spc`/`openSpcBytes` (driver id
`rd`, name, target), the headerless-ROM block in `openRom`, the ROM-song synthesis branch in
`openSnesSong`, the SFX list/open branches in `snesCollectionCatalog`/`openSnesSoundEffect`, the
`spcPreviewSourceId` three-way V4 id, and the named `--snes-effects` RD behavior. **Docs:**
`docs/137-radical-dreamers.md` (this file), `docs/86-output-targets-and-kept-tracks.md` §7 (the rule
applied to RD), `docs/STATE.md` (the round section), `docs/README.md` (index row 137), plus the three
screenshots under `docs/images/`. Fixtures (`RDSNES/`, `FF7PSF/`, …) remain gitignored and uncommitted.
