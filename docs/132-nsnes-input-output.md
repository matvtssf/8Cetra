# 132 — N-SPC (NinSnes) input and output drivers: ActRaiser, ActRaiser 2, Super Mario World

Status: research verified against fixtures 2026-10-22; implementation landed the same round.
**2026-10-25: the CARTRIDGE round (§9 rewritten)** — music and sound effects now load from all
three `.sfc` images (ActRaiser, ActRaiser 2, Super Mario World) through one façade
(`ninspc_cart.h`) and the one `.spc` decode path; 19/19 + 15/15 + 36/36 songs and 39/39 + 39/39 +
92/92 effects build and decode from the cartridges, and the application path is verified headless.
Music FIDELITY is not claimed: the user's 2026-10-25 report ("ActRaiser music and SMW music is
bad") is deferred to their own audit — the loaders reproduce the cartridge uploads byte-for-byte,
so the open pitch/drum laws of §2.5/§8 are where that audit should look.
Fixtures: `ActRaiser1and2/1/*.spc` (19 ActRaiser songs + the USA ROM), `ActRaiser1and2/2/*.spc`
(15 ActRaiser 2 songs + the USA ROM). **No Super Mario World fixture exists** — the `smw` profile is
implemented from the reference and refuses nothing it cannot prove, but every SMW-shaped claim below
that could not be checked against a snapshot is tagged [C] and its tests SKIP on the missing fixture
set.

Evidence tags, as the SNES rounds use them: **[M]** measured on a fixture in this tree, **[C]**
cited from the VGMTrans reference (`scratch/ff6/vgmtrans_src/vgmtrans-master/src/main/formats/
NinSnes/`), **[U]** unverified inference — never load-bearing.

The reference is VGMTrans's NinSnes reader: `NinSnesSeq.cpp` (event switch), `NinSnesProfile.cpp`
(profiles, tables, program resolvers), `NinSnesInstr.cpp` (instrument layout, tuning law),
`NinSnesScanner.cpp` + `NinSnesScannerPatterns.cpp` (driver-code byte patterns). VGMTrans is zlib;
this document cites it, and the code that ships quotes the claims it relies on.

---

## 1. THE USER'S ARCHITECTURE RULING (2026-10-22, verbatim intent)

> "input drivers must target same output target if it exists (ie: ActRaiser N-SPC targets ActRaiser
> N-SPC if there's an output with it). NOT FF7 by default" — and, mid-round: "this is not to be
> mapped to FF7, it's to be mapped to ITS OWN OUTPUT DRIVER … It can convert to FF7 later but I
> want it to output to its own driver."

Three consequences, all implemented:

1. **The landed model carries N-SPC's own bytes.** `Sequence::driver` gains
   `SourceDriver::NinSnes`; every `Event::opcode` is the stream's own status/vcmd byte, with
   `category` set canonically. This is the NES family's contract (docs/40: "an imported event's
   `opcode` is its SOURCE byte"), applied to the SNES's second format family. No FF7 conversion
   happens at import.
2. **The default output target for an N-SPC song is the matching N-SPC writer** —
   `actraiser` → `actraiser`, `actraiser2` → `actraiser2`, `smw` → `smw` — through the registry's
   same-id rule (`outputTargetForSource`, registry.cpp), with catalogue rows so the UI's fallback
   never demotes them to FF7.
3. **Playback bridges, never rewrites.** The Player speaks the AKAO-shaped model, exactly as it has
   since the NES round; a non-AKAO document is bridged at the playback seam
   (`ninspcToAkao`, the `nesToAkao` pattern) and the bridge's output is what the Player is built
   from. The document itself, the editor, the digests and the N-SPC output writer all read the
   source-byte model. FF7-*target export* of an N-SPC document is a later round's decision; the
   bridge it would need already exists for playback.

## 2. FORMAT AND DRIVER SEMANTICS

### 2.1 Container and memory model

An N-SPC `.spc` snapshot holds the driver's whole world in the SPC700's 64 KiB ARAM plus the
S-DSP registers: driver code and zero-page state low, song data (section playlists, section
headers, track streams) in the middle, the sample directory (DIR) and BRR sample payloads high, the
echo buffer at the very top when EDL > 0.

Measured per target [M, all 34 snapshots]:

| | ActRaiser (USA) | ActRaiser 2 (USA) |
|---|---|---|
| section-ptr loop | `$05BD` | `$0606` |
| zero-page section cursor | `$40/$41` | `$40/$41` |
| vcmd dispatch (first vcmd `$E0`) | branch `$0B85`, jump table `$0A54` | branch `$0C5D`, jump table `$0B1A` |
| vcmd length table | `$0A8A` — equals the Standard table | `$0B50` — equals the Standard table |
| vcmd `$E0` handler | `$07DF` (VGMTrans `ptnInstrVCmdACTR`) | `$0891` (`ptnInstrVCmdACTR2`) |
| BGM program base | byte at `$11FF` = **12** [M] | via lookup table at `$0FE0` [M] |
| percussion base (zp `$5F` value) | 5 (SFX path zp `$39` = 0) [M] | 6/7 across songs [M] |
| instrument table | `$2E00` | `$1200` |
| DSP `DIR` register | `$2C` → DIR page `$2C00` | `$10` → DIR page `$1000` |
| song data region | `$1202` upward | `$63xx` upward (odd addresses legal) |
| SPC entry PC | `$045A` | `$0467` |

The DSP `DIR` register read out of the snapshot is the authority for the sample directory page [M]:
ActRaiser's driver never matches VGMTrans's `ptnSetDIR` (`8f 5d f2 8f ?? f3`) in either game's
captured ARAM — the register is set by code the pattern misses — so detection uses the register
and treats the byte patterns as a cross-check, not as the source of truth.

### 2.2 Song structure

Playlists → sections → tracks [C: `NinSnesSeq.cpp:115-250, 295-351`; M on both corpora]:

* **Song list**: an array of 16-bit pointers, one per song, each pointing at a section playlist.
  ActRaiser's lives at `$11FE` (found through the init pattern; entry 0's high byte doubles as the
  driver's BGM program base — `adc a,$11FF` in the `$E0` handler adds it, measured 12) [M].
* **Section playlist**: a stream of 16-bit words read through the zero-page cursor (`$40/$41`):
  `$0000` ends the song; a word `<= $00FF` is a **playlist jump** — repeat count in the word, then a
  16-bit destination (the destination is the playlist position to resume from, so `count $FF` +
  dest = start is the canonical infinite loop); a word `> $00FF` is a **section pointer**.
  Playlists may START AT ODD ADDRESSES (ActRaiser 2 "Title" plays from `$63F3`) [M].
* **Section**: eight 16-bit track pointers; a pointer with a zero high byte marks an inactive slot
  [C: `NinSnesSection::parseTrackPointers`; M: "Opening" = `$1214` has 7 active + `$0000`].
* **Tracks**: eight concurrent voices. A section plays until every active track reaches `$00`
  (`STATUS_END`); then the playlist cursor moves on. Track state (volume, duration, transpose,
  vibrato…) PERSISTS across sections — VGMTrans models this with per-slot shared state
  (`sharedTrackData[8]`, `NinSnesSeq.h:47`) [C].

**Where the playing song starts — the snapshot's cursor problem.** A snapshot captures the
playlist cursor mid-song, sometimes pointing at the loop jump itself (ActRaiser 2 "Overworld":
playlist `[$63FB, jump $FF → $63F3]`, cursor `$63F5` = the jump word) [M]. VGMTrans resolves the
song by walking every song list entry until one's chain contains the cursor
(`findCurrentSongIndex`, `NinSnesScanner.cpp:543-580`). ActRaiser 2's captured ARAM carries no
usable song list for this (the `$0FFC` word is constant `$63F1` across all 15 rips — a default,
not per-song state) [M], so the importer does not depend on one:

> **Song locator**: walk BACKWARD from the cursor in 2-byte steps. A previous entry exists at
> `p-2` if the word there is a valid section pointer (high byte set, and the 16 bytes at the target
> form a plausible section: every word `$0000` or `>= $0100`, at least one active); else at `p-4`
> if the word at `p-4` is a playlist jump (`<= $00FF`, count non-zero) whose destination word at
> `p-2` is sane; else stop. The stop is the playlist start; walk forward from it collecting
> sections and jumps.

This reproduces VGMTrans's answer where the song list exists (ActRaiser 1) and works where it
does not (ActRaiser 2), on all 34 fixtures [M]. A cursor that survives no backward step and no
forward section is a refusal by name, never a guess.

### 2.3 Event streams — the Standard base (ActRaiser 1/2)

Status bytes [C: `NinSnesProfile.cpp:102-125`; M: hand-decoded "Opening" track 1]:
`$00` end · `$01-$7F` note param · `$80-$C7` note (key = byte − `$80`) · `$C8` tie · `$C9` rest ·
`$CA-$DF` percussion note (slot = byte − `$CA`) · `$E0+` vcmds.

Note param (stateful; `$01-$7F` sets it, one byte) [C: `readStandardNoteParam`, Seq.cpp:470-490]:

* byte 1: duration in ticks (the span to the next event);
* optional byte 2 (present when `<= $7F`): high nibble & 7 = duration-rate index,
  low nibble = velocity index.

Sound law [C: `getEffectiveNoteDuration`, Seq.cpp:406-413; M: matches "Opening" transcription]:
`sounded = (duration * durRateTable[rateIdx]) >> 8`, clamped to `[1, duration - 2]`.
The two tables are the driver's own data, and on both games the captured ARAM's length table and
note dispatch match the canonical Standard set:

* volume table (16): `19 33 4C 66 72 7F 8C 99 A5 B2 BF CC D8 E5 F2 FC`
* duration-rate table (8): `33 66 7F 99 B2 CC E5 FC`
* pan table (21): `00 01 03 07 0D 15 1E 29 34 42 51 5E 67 6E 73 77 7A 7C 7D 7E 7F`

These live at addresses the dispatch code names; the importer reads THEM FROM THE SNAPSHOT when the
dispatch patterns resolve, and falls back to the canonical tables (identical in content on every
fixture checked) otherwise [M].

Vcmd table (Standard base, first vcmd `$E0`) [C: `loadStandardVcmdMap`, Profile.cpp:24-52;
operand widths from the length table, verified byte-for-byte on both games' captured tables [M]]:

| vcmd | event | operands |
|---|---|---|
| `$E0` | program change | 1 (instrument byte) |
| `$E1` | pan | 1 (pan-table index, bits 7/6 = reverse L/R flags) |
| `$E2` | pan fade | 2 (length, target index) |
| `$E3` | vibrato on | 3 (delay, rate, depth) |
| `$E4` | vibrato off | 0 |
| `$E5` | master volume | 1 |
| `$E6` | master volume fade | 2 |
| `$E7` | tempo | 1 |
| `$E8` | tempo fade | 2 |
| `$E9` | global transpose | 1 (signed) |
| `$EA` | transpose | 1 (signed, per track, persists across sections) |
| `$EB` | tremolo on | 3 |
| `$EC` | tremolo off | 0 |
| `$ED` | volume | 1 |
| `$EE` | volume fade | 2 |
| `$EF` | call (pattern loop) | 3 (dest lo, dest hi, times) |
| `$F0` | vibrato fade | 1 |
| `$F1` | pitch envelope (to) | 3 (delay, length, semitones) |
| `$F2` | pitch envelope (from) | 3 |
| `$F3` | pitch envelope off | 0 |
| `$F4` | tuning | 1 (fraction of a semitone × 256) |
| `$F5` | echo on | 3 (EON mask, EVOL L, EVOL R) |
| `$F6` | echo off | 0 |
| `$F7` | echo parameters | 3 (EDL, EFB, FIR table index) |
| `$F8` | echo volume fade | 3 (length, EVOL L, EVOL R) |
| `$F9` | pitch slide | 3 (delay, length, target note − `$80`) |
| `$FA` | percussion patch base | 1 |

Tempo law [C: `getTempoInBPM`, Seq.cpp:268-274]: `BPM = 625 × tempo / 256` at 48 PPQN —
the N-SPC tick is 2 ms at tempo 256, so **one N-SPC tick is one model tick** and every duration
converts 1:1.

Call semantics [C: Seq.cpp:655-670]: `$EF dest times` jumps to the pattern, execution returns to
the byte after the call when the pattern's `$00` has run `times` times. It is the same shape as the
model's `0xC8`/`0xC9` pair and maps 1:1.

Echo: `$F5`'s EON masks PER VOICE (bit = voice/track number, VGMTrans maps bit v to track v
[Seq.cpp:827-847]); `$F7` sets the S-DSP's EDL/EFB/FIR registers globally [M: both fixtures carry
EON `$7F` and their FIR tables in the DSP block].

### 2.4 Program resolvers (what `$E0`'s operand means)

[C: `resolveNinSnesProgramNumber`, Profile.cpp:553-595; M on both fixtures.]

* **QuintetActR (ActRaiser 1)** — `QuintetActRBase`: logical program =
  instrument byte + `[$11FF]` (the BGM base, **12** here). Percussion notes: slot + zp `$5F`
  (the percussion base, 5 in this snapshot) + the BGM base. The `$E0` handler's own code
  (`ptnInstrVCmdACTR`, ScannerPatterns.cpp:754-784) is the authority and the importer reads the two
  bases from the very code the detection pattern matched.
* **QuintetActR2 (ActRaiser 2)** — `QuintetLookup`: the handler adds the percussion base the same
  way, then maps the sum through `ARAM[$0FE0 + value]` (`mov a,$0FE0+x`). The captured table
  (`0c 0d 0e 0f 10 11`, then `$FF` holes) IS the program map [M]. A `$FF` entry is a hole: the
  driver keys nothing — the model records the fact, the note sounds silence, the tally counts it.
* **Earlier (SMW)** — `StandardPercussion`: melodic program = byte; percussion slot + base.

Percussion sound law [C: Seq.cpp:622-644]: slot *s* plays instrument `L(s)` at a fixed pitch —
VGMTrans models each slot as drum key `0x24 + s` on a kit whose row's unity key is shifted so the
sample sounds at its own root. The model lands the same shape the CT kit already uses
(`AkaoBank::kPercussionProgramBase` rows keyed by drum index).

### 2.5 Instruments and tuning

Instrument table: 0x80 slots at a fixed ARAM address baked into the driver's `$E0` handler
(`$2E00` / `$1200` [M]); the addresses come from `ptnLoadInstrTableAddress`
(ScannerPatterns.cpp:208-225), whose bytes ARE the handler's `mul ya` index math [C].

Slot layouts [C: `NinSnesRgn::NinSnesRgn`, Instr.cpp:424-477]:

* **Standard 6-byte** (ActRaiser 1/2): `SRCN, ADSR1, ADSR2, GAIN, pitchHi, pitchLo`
* **Earlier 5-byte** (SMW): `SRCN, ADSR1, ADSR2, GAIN, pitchHi` (signed)

DIR entry: `[start lo, start hi, loop lo, loop hi]`; the loop point is a BRR byte address
[standard S-DSP; M: ActRaiser table entries read cleanly, e.g. ActRaiser 1 slot 0 = SRCN 0,
ADSR `$FF $F4`, GAIN `$B8`, pitch `03 D2`].

**Tuning law** [C: `calculatePitchTuning`, Instr.cpp:46-71]: the two pitch bytes are a 16-bit
multiplier on the driver's pitch constant; with the SPC700's `$0217` fixer,
`coarse/fine = log2(pitchScale × 4286/4096 / 256) × 12`, root key = `96 − coarse`, fine = the
fraction in cents, each rounded to the nearest half-semitone. A multiplier whose scaled pitch
register would pass the S-DSP's 14-bit ceiling (`$0217 × scale >> 8 > $3FFF`) WRAPS on hardware
(the percussion octave trick), and VGMTrans unwraps it; the importer ports both [C]. The bank
builder folds root key and cents into the articulation's `unityKey`/`fineTuneCents`, which is where
every other SNES bank in this tree already carries them.

### 2.6a The echo settings, measured ([M], 2026-10-22)

The snapshot's DSP block is the state AT CAPTURE TIME. Both games, all 34 rips:

| register | ActRaiser 1 | ActRaiser 2 | meaning |
|---|---|---|---|
| FLG `$6C` | `$00` | `$00` | echo-WRITE bit 5 clear in the capture; NCK 0 |
| DIR `$5D` | `$2C` → `$2C00` | `$10` → `$1000` | sample directory page |
| MVOL `$0C` | `$60` | `$47` | master volume (scene level at capture) |
| EDL `$6D` | `$EF` (low nibble 15) | `$EF` | 15 × 16 ms = **240 ms** delay |
| EFB `$6E` | `$00` | `$00` | no feedback in the capture |
| EVOL `$7C`/`$7D` | `$00` / `$02` | `$00` / `$02` | send essentially dry |
| EON `$4D` | `$7F` | `$7F` | voices 0–6 routed to the echo |
| FIR | `7F 00 00 00 00 00 00 00` | `0C 21 2B 2B 13 FE F3 F9` | a flat (all-pass-free) curve vs a real comb |

Because the captured FLG has the echo-write bit clear, **the values the song is heard with come from
its own commands**, and the bridge now applies them in stream order over the captured state:

* `$F5` (echo on): EON mask ← operand 0, EVOL ← operands 1 (L) and 2 (R), enabled ← true. Each
  track also gets its own `0xC2`/`0xC3` reverb send from ITS bit of the mask.
* `$F6` (echo off): enabled ← false, mask ← 0.
* `$F7` (echo parameters): EDL ← operand 0 & `$0F`, EFB ← operand 1 & `$7F`. Operand 2 is a FIR
  TABLE INDEX, and the coefficients live in driver code the snapshot does not carry — the captured
  curve is kept and the substitution is counted (never a fabricated one).
* `$F8` (echo volume fade): applied at its target EVOL; the fade itself is counted (the Player's
  echo state has no fade lane).

The result is written back onto the bridged sequence's `snesEcho`, so the Player and the N-SPC
writers use it. `tests/ninspc_spc.cpp` asserts, for every corpus song, that the bridged model
carries a present, enabled echo with a non-zero EON — the fact that was previously only a tally.

### 2.6c Two more defects the user's second listening pass found (2026-10-23, fixed)

* **"the notes are far too staccato."** The bank gave every GAIN-mode instrument slot the FF4
  *declick* envelope, whose release is instantaneous — so a note stopped dead at its gate with no
  tail. Fillmoa's table has seven GAIN slots. GAIN-mode rows now derive their envelope from the
  GAIN byte: a decrease rate is mapped to the ADSR decay field by the measured GAIN timing
  (`ff4GainDecayToSilenceMs` → nearest `ff4DecayToSilenceMs`), with sustain level 0 so the note
  decays away as the hardware's decrease mode does; a direct-gain slot holds its level.
* **"so many of the notes are out of tune."** Drum rows were tuned against the MELODIC root, so a
  percussion note (key `60 + slot`) sounded `slot − 12` semitones from the sample's natural pitch —
  ActRaiser's drums came out an octave low. A drum row now sounds at its sample's natural rate (the
  driver plays percussion at a fixed pitch), with the stored-rate shift preserved. The gate's bank
  phase asserts the row maps.

### 2.6b The sample-bank defects this round measured and fixed ([M])

Three faults made the FIRST shipped import sound wrong while its sequence was right — the user's
report: *"samples are bad but sequence is sounding good"*:

1. **One-shots were skipped.** Their DIR entry has `loop == start`, and the DIR gives no length, so
   the span was computed as zero bytes and every drum/pluck sample dropped. The end is now found by
   decoding the BRR chain to its END-flagged block, bounded by the next DIR start.
2. **Loop-bounded spans truncated looped samples.** The DIR's second word is the LOOP START, not an
   end address. Bounding the data at it removed the END block from every looped sample, so the
   END-flag check then skipped ALL of them — leaving only the one-shots. The bound is now the next
   DIR start, and the loop word carries the loop point.
3. **A skipped sample shifted every later program.** The decode's program map assumed every slot
   decoded; the builder now returns `NinSpcBankMaps` (the rows it ACTUALLY appended) and the shell
   hands those to the bridge, so one undecodable slot cannot move every later program onto the
   wrong instrument.

Measured on ActRaiser 1 "Opening": before the fixes, 12 melodic + 1 drum row and 43,504 bytes;
after, **32 melodic + 2 drum rows, 89,600 bytes** of SPU-ADPCM, and the ARAM meter reads 12K/64K
instead of 10K.

### 2.6 The Earlier profile (Super Mario World) — now fixture-verified

**Fixture status changed 2026-10-23:** the user's rip set at `I:/music work/spc/smw` (100 files,
66 `.spc`) is read by `tests/ninspc_spc.cpp` through `AKSEQ_SMW_DIR`. Measured: **61 of 65 probed
snapshots decode**, 4 are refused by name (the Nintendo logo capture, whose cursor `$0` sits in no
playlist because no song is playing yet, and three streams that reach `$F9`/`$FD`, command bytes the
Earlier map does not define). One file in the folder ("91 Yoshi") is a *Standard-base* image
(Yoshi's Island's driver) and is refused as such — the profile check working, not a defect.

What the corpus verified, and what it corrected in this document:

* the dispatch pair `ptnJumpToVcmdSMW` + `ptnReadVcmdLengthSMW` hits at the same offsets in every
  file, and `ptnLoadInstrTableAddressSMW` gives the 5-byte instrument table;
* `ptnInitSectionPtrSMW` matched in **none** of the files checked, so the song-list init is NOT
  required — the zero-page cursor locator finds the song (the doc's original §2.6 claim was wrong);
* the driver's length table at `short(ptnReadVcmdLengthSMW+9) + $DA` reads `02 02 03 04 04 01 ...`,
  i.e. WHOLE instruction lengths (opcode included), and its operand counts match the table below
  entry for entry once converted — except `$ED`, which takes **no** operand (the hand table here had
  1, and that single byte desynced streams);
* the section filter the locator needs: every active track pointer must sit ABOVE its section
  header. Without it, "12a Athletic" resolves one word early into sample data and desyncs.



Differences from Standard [C: `applyEarlierSeqDialect`, Profile.cpp:127-156]:

* status ranges: notes `$80-$C5`, tie `$C6`, rest `$C7`, percussion `$D0-$D9`;
* vcmds from `$DA` (see the map in the profile source; `$DD` is pitch slide, `$ED` unassigned,
  no pitch-envelope-off, no percussion-patch-base, no transpose vcmds other than `$E4` global);
* tables: volume `08 12 1B 24 2C 35 3E 47 51 5A 62 6B 7D 8F A1 B3`, dur `33 66 80 99 B3 CC E6 FF`;
* 5-byte instrument slots, signed pitch high byte;
* song list from `ptnInitSectionPtrSMW` (ScannerPatterns.cpp:43-50); DIR from the DSP-defaults
  pattern (`ptnSetDIRSMW`, byte 9 `<< 8`); instrument table from `ptnLoadInstrumentTableAddressSMW`;
* dispatch: `ptnJumpToVcmdSMW` + `ptnReadVcmdLengthSMW`, first vcmd `$DA` [C: Scanner.cpp:302-313].

No SMW snapshot exists in this tree, so every [C] above is unverified [U until a fixture lands].
The profile is implemented behind the same detection chain and its tests SKIP; a future fixture
promotes them.

## 3. DETECTION AND PROFILE SELECTION

The importer runs the scanner chain in this order (all patterns quoted from
`NinSnesScannerPatterns.cpp`, masks preserved):

1. `loadSpc` — container check (size, signature, ARAM, DSP regs) [shared with the AKAO SNES
   readers].
2. `ptnIncSectionPtr` — the Standard family's section-pointer loop; byte 3 = the zero-page cursor
   address. No match → not N-SPC (the FF4/FF5 probes answer next in `openSpcBytes`).
3. Vcmd dispatch: `ptnBranchForVcmdReadahead` (first vcmd at +5) → `ptnJumpToVcmd`; the length
   table must byte-equal the Standard 27-entry table (`kStandardVcmdLengthTable`) and yield 27
   commands, or the SMW pair must match (`ptnJumpToVcmdSMW` + `ptnReadVcmdLengthSMW`, first vcmd
   `$DA`).
4. Classify: `ptnInstrVCmdACTR` → `actraiser`; `ptnInstrVCmdACTR2` → `actraiser2`; the SMW chain →
   `smw`; else **refuse by name** ("an N-SPC driver this build does not support: Konami, HAL,
   TOSE, Intelligent Systems, Human, Lemmings, RD1/RD2 and Falcom profiles are out of scope").
   VGMTrans's false-positive lessons are kept: the ActRaiser patterns are matched only AFTER the
   length table and the canonical vcmd layout (`addrTable + 54 == lenTable`) have pinned the
   Standard base [C: `classifyStandardProfile`, Scanner.cpp:386-435], and classification is
   confirmed by the structural reads the profile implies (instrument table sanity, DIR page sane,
   the playlist locator resolves).
5. DIR page from DSP register `$5D` (authority), instrument table from the profile's load pattern,
   volume/duration tables from the dispatch code's addresses with canonical fallback.

Refusal policy: a snapshot that matches no profile is refused with a sentence naming what was
seen; a snapshot whose driver matches but whose song cannot be located (the cursor walks nowhere)
is refused with the cursor value in the message. Nothing is ever decoded by a foreign reader —
the misroute the FF4/FF5 branch's comments already warn about.

## 4. INPUT MAPPING (the landed model)

`decodeNinSpcSpc` produces one `Sequence` per snapshot with `driver = SourceDriver::NinSnes`:

* one model track per ACTIVE N-SPC track slot (≤ 8; model ceiling 64 is untouched); each model
  track carries that slot's events across ALL sections in playlist order, on the shared tick
  timeline (section k's events begin at the tick where every track of section k−1 ended);
* `Event::opcode` = the stream byte (`$80+$key` note, `$C8` tie, `$C9` rest, `$CA+$slot`
  percussion, `$E0+$n` vcmd), `category` canonical (`Note/Tie/Rest/Control/Loop/Tempo/End`);
* notes: `key` = absolute (N-SPC note + 24 + per-track + global transposes folded in — the model's
  player has no source transpose vcmd, and folding is how the NES landing already handles its
  transposes); `deltaTime` = the duration byte's span; `duration` = the sounded law
  (`(span × rate) >> 8` clamped `[1, span − 2]`) — the model's two fields carry exactly what the
  N-SPC driver does, with no invented "driver cut";
* `raw` keeps every operand byte as stored, so the N-SPC output writer re-emits the stream without
  reinterpretation;
* `snesEcho` from the `$F5/$F7/$F8` vcmds and the snapshot's DSP registers, as the AKAO SNES
  imports already do;
* a diagnostics line per approximation, and a tally (the V4 converter's `Tally` pattern) counted
  per category.

Playback: `ninspcToAkao(sequence)` bridges to the AKAO-shaped model for the Player — the
`nesToAkao` seam. Mapping (v1, each row carries its evidence into the diagnostics):

| N-SPC | bridge emission |
|---|---|
| note/tie/rest/percussion | FF7 note opcodes through the length splitter (v4's `ff6SplitNoteLength` law), percussion as program `kPercussionProgramBase + slot`, key `60 + slot` |
| `$E0` program change | `0xA1` with the bank's program map entry |
| `$E1`/`$E2` pan | `0xAA` from the pan table's L/R balance (VGMTrans's `getNinSnesVolumeBalance`) / `0xAB` |
| `$E3`/`$E4`/`$F0` vibrato | `0xB4` + `0xB5` through the measured LFO rate/depth search (the V4 round's machinery), off → `0xB6`, fade → `0xDD` |
| `$E5`/`$E6` master volume | per-track `0xA8`/`0xA9` (the model has one global cell; counted, stated) |
| `$E7`/`$E8` tempo | `0xE8` period = `round(625·t/256 / kBpmPerPeriod)`; fades stepped and counted |
| `$E9`/`$EA` transposes | already folded into keys |
| `$EB`/`$EC` tremolo | `0xB8`+`0xB9` / `0xBA` |
| `$ED`/`$EE` volume | `0xA3` / `0xA9` |
| `$EF` call | `0xC8` … `0xC9` (count carried) |
| `$F1/$F2/$F3` pitch envelope | `0xA4` ramp rewrite (the FF4 SFX round's pattern) |
| `$F4` tuning | `0xD8` at the model's tuning scale |
| `$F5/$F6/$F7/$F8` echo | `0xC2`/`0xC3` per track + `snesEcho` state |

Effect lanes / typed nodes (docs/114-116): the landed source events derive lanes through their
canonical categories exactly as every other family does. New node kinds this family motivates
(pitch-envelope `0xA4` ramps, vibrato/tremolo fades) already have kinds from the FF4/FF6 rounds;
no new `EffectNodeKind` is required, and the lane view needs no new keys beyond the family label.

Locale keys added: `ninspc.source.name` (en "N-SPC (Nintendo SPC700)" / ja "N-SPC（任天堂 SPC700）") and
the family label used by the Song List; nothing else — the refusals are diagnostics strings, which
this tree keeps untranslated (see `SnesEchoState::source`).

## 5. OUTPUT DESIGN (three writers, same-game first)

### 5.1 What the base supplies

The base `.spc` is the user's own capture of the target game (the `suppliedSnesExportBase`
contract, docs/86/87). It carries the driver code, the zero-page variables, the DIR page and the
resident samples — everything that is NOT the song. `wantsDriverBase()` is true for all three
writers; a missing base is the named `snesReadiness` refusal. One base per target game suffices
[answer to the round's open question]: the driver reads its song through the zero-page cursor and
its instruments through the fixed table address, neither of which is per-song.

### 5.2 What the writer writes (same-game)

The encoder rebuilds, from the source-byte model, exactly the structures §2.2 names, into the
base's ARAM:

1. **Section playlists + section headers + track streams** — re-encoded from the model events.
   Placement: the base's own song region when the round trip is 1:1 (the decoder records where the
   sections lived); otherwise the largest free ARAM run below the DIR page, first-fit.
2. **Zero-page cursor** — `$40/$41` = the new playlist's first entry (the driver reads the word AT
   the cursor, so the cursor starts ON the first entry; measured on every fixture's entry state
   [M]).
3. **Instrument table** — rewritten at the base's own fixed table address (the address is compiled
   into the `$E0` handler, so the writer cannot move it; 0x80 slots × slot size is the budget).
   Same-game round trips write the table verbatim from the source snapshot's.
4. **Sample directory + BRR** — untouched for a same-game export (the samples are already there;
   the user's rule that unmodified samples keep their original bytes). Cross-target: DIR entries
   rewritten at the fixed page, payloads transplanted BRR-verbatim (`snes_sample_transplant`
   rules) into free ARAM.
5. **S-DSP echo registers** — from the sequence's `snesEcho`, as the FF4/FF5/FF6 writers do.
6. Everything else in the base is byte-preserved (driver code, SFX state, ID666 title except the
   song-name field).

Budget: `SpcExportResult::regionBytesUsed/Available` over the free run; over-budget refuses, never
truncates (the FF5 writer's rule).

### 5.3 Round-trip and cross-target capability

Same-game round trip is byte-expected: decode → encode reproduces the playlist/section/track
bytes; the test digest-compares source ARAM song regions against re-encoded ones and asserts event
equality on re-import. Where a re-encode legitimately differs (event grouping of note params,
call pattern placement), the re-import equality check is on decoded events, not bytes, and the
byte-level difference is counted and named in the export report.

Cross-target (FF7-model → N-SPC, and Earlier ↔ Standard between the two Quintet games) is a
capability ledger, decided per profile:

| capability | ActRaiser (Std) | ActRaiser 2 (Std) | SMW (Earlier) |
|---|---|---|---|
| notes/ties/rests, stateful duration+rate | yes | yes | yes |
| percussion (slots, patch base) | yes (`$CA-$DF`) | yes | yes (`$D0-$D9`, 10 slots) |
| program change | yes | yes | yes |
| pan + pan fade | yes | yes | yes |
| volume + fade | yes | yes | yes |
| master volume + fade | yes | yes | yes |
| tempo + fade | yes | yes | yes |
| global transpose / transpose | yes / yes | yes / yes | global only — **per-track transpose drops, counted** |
| vibrato on/off/fade | yes | yes | yes |
| tremolo on/off | yes | yes | yes |
| pitch envelope to/from/off | yes | yes | to/from only, **off drops** (no `$F3`), counted |
| pitch slide | yes | yes | yes (`$DD`) |
| tuning | yes | yes | yes (`$EE`) |
| echo on/off/params/vol fade | yes | yes | on/off/params/vol-fade (`$EF-$F2`) |
| call/pattern loops | yes | yes | yes (`$E9`) |

Earlier can express everything Standard can except per-track transpose and pitch-envelope-off —
the capability answer to the round's open question, and the reason a Standard → SMW export carries
a named loss ledger instead of silence.

Cross-target from AKAO-model songs (FF7 → N-SPC) is NOT this round: the output drivers accept
`SourceDriver::NinSnes` sequences (same-game) and refuse others by name, which keeps the first
shipped writer honest while the conversion layer is designed.

### 5.4 The pitch-bend operand order (the user's "Opening has a couple of issues with the pitch bend", 2026-10-23)

`0xA4 PitchSlide` is `(LENGTH, SEMITONES)` in the Player (`player.cpp`: raw[0] is the slide length in
ticks, raw[1] a signed semitone target). The bridge emitted `$F9` (delay, length, target note − `$80`) and
`$F1/$F2` (delay, length, semitones) into it as `{semitones, length}` — the reversed order, which slides
over the wrong interval in the wrong time. Corrected to `{length, semitones}` (and `$F9`'s target converted
from its `$80` centre); the N-SPC `delay` has no `0xA4` field and is counted in the tally. The gate decodes
"Opening", bridges it, and asserts every bridged `0xA4` carries a non-zero LENGTH in raw[0] — the reversed
form lands 0 there, so the check fails on exactly the defect.

### 5.5 Fillmoa's note lengths: what is measured, and what is still open (2026-10-23)

The user: *"Fillmoa is having some trouble with the note lengths"*. Measured on `04 Fillmoa.spc`:

* the file states `D18/5B  N8C  N8A  D18/7F …` — two notes of **24 ticks** each. The decoder lands
  exactly that (`span 24, sounded 19`; the gate pins it);
* the session's tick is **0.02133 s** (`akseq_status`), i.e. `$E7 18` = 58.59 BPM at 48 PPQN — the tempo
  law of §2.3 applied to the file's own operand;
* headless Mesen, playing the same snapshot, spaces those notes **0.266 s** apart; 8Cetra's render of the
  same span spaces the mix's onsets **~0.25–0.26 s** apart. The two agree.

So neither the stated span, the gate law nor the tempo is off by the factor that "wrong lengths" would
imply. What is NOT yet measured is the driver's actual KEY-OFF against our note-off: a per-voice ENVX
trace cannot separate key-off from a fast envelope decay (measured on voice 0: ENVX falls to ~2 after
~83 ms on a note whose gate is 19 ticks ≈ 0.4 s at the session tick, which is the envelope, not the gate).
The open item is an oracle capture of `KOFF` timing (or an ENDX-based read) for one voice, compared with
the Player's cue note-off frames; the data paths are in place (`scratch/fillmoa_mesen_gates.json`,
`tools/ninspc_accuracy_compare.py`).

### 5.6 The MIDI oracle: our decode is exact on both ActRaiser games (2026-10-23)

The VGMTrans CLI built from this tree's own source copy
(`scratch/ff6/vgmtrans_src/vgmtrans-master`, `vgmtrans-cli`, no Qt; the build needed
`/DNOMINMAX /EHsc /D_USE_MATH_DEFINES`) exports MIDIs of `.spc` snapshots, which is the per-note
oracle the user asked for. `tools/ninspc_midi_compare.py` reads the MIDI and 8Cetra's landed model
(via `akseq_track`) and prints per-track note counts, pitch ranges and rhythm ratios. Measured:

* **ActRaiser "Opening"**: tracks 0-3 IDENTICAL (333/229/223/83 notes, same pitch ranges, same
  interval ratios); tracks 4-6 same counts, ranges differing only in percussion presentation
  (VGMTrans remaps drums onto a GM kit; ours keep the driver's own `60 + slot` keys).
* **ActRaiser "Fillmoa"**: tracks 0-5 IDENTICAL (868/948/1024/548/1400/576 notes, same ranges,
  same ratios); track 6 same count (1012), again only the drum-key presentation differs.
* **ActRaiser 2 "Title"**: ALL SEVEN TRACKS identical, including the percussion track.
* **SMW "Title" / "Overworld"**: track 0 identical (159 = 159 on Title); the other tracks differ
  by COUNT because VGMTrans deduplicates repeated sections while ours decodes the playlist
  faithfully, repeats included — a deliberate difference, documented below.

So the note-level decode — keys, rhythm, structure — is now proven equal to the reference on both
Quintet games, and the Fillmoa "note lengths" complaint is measured as NOT in the sequence (the
spans and ratios match the oracle exactly; the audible effect was the GAIN-envelope release,
§2.6c, now fixed).

Tuning, measured at the register level: the oracle's S-DSP PITCH registers at key-on imply a root
of exactly 48.00 (zero spread, four samples) for the SRCN-18 slot played at key 48 — our law gives
48.31 for that slot's pitch scale. The residual was attributed to SPC700 note-ladder quantisation
at the time this paragraph was written; the 2026-10-24 capture round (§8) disproved that — the
ladder is exact 12-TET and the word→root map itself is the open question. Mix-level FFT comparison
is NOT a usable tuning oracle here (recorded so nobody
re-tries it as one): a dense multitrack mix's spectral peak is whichever voice is loudest, and our
balance differs from the hardware's.

**Section repeats, a deliberate difference from the oracle.** SMW playlists reference a section
more than once (Title plays `$1510` twice). VGMTrans deduplicates sections in its model and its
MIDI therefore under-counts repeats; ours decodes every playlist entry as the driver plays it. Our
form is the faithful one; the difference is visible only in note counts.

### 5.7 Unmapped Earlier vcmds skip, like the oracle (2026-10-23)

Three SMW rips reach `$F9`/`$FD` bytes outside the Earlier dialect. VGMTrans treats unmapped
vcmds as EVENT_UNKNOWN0 — a 1-byte skip — and keeps walking; refusing them cost 3 of 65 songs.
Earlier now does the same, with every skip COUNTED into the sequence's diagnostics ("N unmapped
Earlier vcmd byte(s) skipped … a stream that sounds wrong after an unmapped byte is this skip
desyncing, named here"). Standard keeps refusing: its map is complete, so a byte outside it means
the profile itself is wrong. A capture with cursor `$0` (Super Mario World's "Nintendo Logo" was
taken on the boot screen, no song playing) is a clean skip in the gate, not a failure — VGMTrans's
scan returns nothing for it either.

## 6. FIXTURES AND VERIFICATION

* **Corpus decode gate** (`tests/ninspc_spc.cpp`, fixture-gated on `ActRaiser1and2/`, exit 3 +
  SKIP when absent): all 19 + 15 snapshots probe to the right profile, locate their song, decode
  with zero unknown opcodes, and land ≥ 1 note each; digest pins for three named songs
  ("Opening", "Title", "Overworld") to catch drift.
* **Round trip**: write `.spc` from a decoded song → re-import → notes/effects equal, digest
  equal; ARAM budget reported.
* **Negative**: an unsupported N-SPC-class snapshot (a Konami/RD2-class driver image would be the
  honest fixture; absent one, the gate builds a tampered Standard image with one length-table byte
  changed) is refused by name.
* **Playback non-silent** through the app's Player via the bridge; Mesen 2 (headless, MOTW-checked,
  `tools/mesen_launch.ps1`, TCP `127.0.0.1:12345`) renders the same `.spc` and the two WAVs are
  compared for note onsets/pitch (the `sfx_loop_compare.py` pattern), which is the accuracy
  comparison the user asked for. The snapshot's own ID666 title names the song everywhere.
* **SMW**: everything SKIPS until a fixture exists — recorded here so the skip is a decision, not
  an oversight.

## 7. OPEN QUESTIONS, ANSWERED

* *One `.spc` base per target game?* Yes (§5.1) — the driver, not the song, owns everything the
  base carries.
* *Original sample bank, or bake ours?* Same-game keeps the original (byte rule); cross-target
  bakes BRR-verbatim into the base's free ARAM and rewrites the DIR page (§5.2).
* *Same-game first or cross-target in the same round?* Same-game first, as the round brief
  already orders; cross-target between Quintet profiles rides the same encoder and is gated by the
  §5.3 ledger.
* *Which effect families carried vs approximated?* §5.3's table; every drop is a counted ledger
  line, never silence.
* *Can SMW's Earlier express everything ActRaiser's Standard can?* No: per-track transpose and
  pitch-envelope-off are missing (§5.3).

## 8. THE PITCH LAW AT THE BOUNDARY WORDS: OPEN, WITH THE RAW DATA (2026-10-24)The register-level parity round (a synthesized chromatic law probe written into the Opening base
by the Mode B writer, played headless in Mesen, S-DSP registers read at ENVX rising edges; raw
captures `scratch/nspcaudit/law_edges*.json`, fit scripts `fit_*.py` beside them) measured the
driver's key→PITCH ladder directly and found the §2.5 law **incomplete**, not merely quantised:

* The ladder is clean 12-TET per slot (one chromatic walk fit a single implied root with
  ±0.09-semitone spread over 72 keys) — the docs' "31 cents of SPC700 ladder quantisation"
  explanation above is wrong; there is no quantisation.
* Words whose VGMTrans coarse falls below ~23 semitones (`$0380`, `$03C0` measured) match the
  §2.5 law exactly. The boundary word `$07A8` (slot 18, the docs' own SRCN-18 example) measured
  implied root **48.00** where the law says 59.98 — and patching the SAME slot's word `$0380` →
  `$0280` did not move the root at all, so the two pitch bytes are NOT a plain 16-bit multiplier
  across the whole range. The word→root map's true form (a driver ladder table, or a hi-byte
  exponent with its own wrap) needs the driver's pitch arithmetic disassembled; a first attempt
  that modelled it as a 14-bit register wrap was **reverted** (commit adac262) — the raw product
  of `$0217 × $07A8` is 4096, far under the `$3FFF` register ceiling, so no wrap can occur and
  the octave-down observation has another cause.
* DRUM SLOTS: the capture shows hardware P(slot 0) = 4207 at our kit key 60 (−0.46 semitones
  from the sample's natural rate) and slots 2–21 sounding ≈ `4096 · 2^((slot+0.5)/12)` — a
  transposition spread — while the table's percussion entries are mostly `$FF` (empty) beyond
  slot 1. The natural-rate drum rows the bank builds measured −0.5 semitone on the table-backed
  slots; a "drums read the table" change was tried and **reverted** as measurably worse
  (+15.6 semitones). The drum law's exact form shares the open question above.

Not acted on further this round: the shipped bank keeps the §2.5 law and the natural-rate drum
rows (the best measured behaviour available), and the raw captures above are the starting line
for the disassembly round that settles it.

## 9. ROM LOADING AND SOUND-EFFECT IMPORT: ALL THREE CARTRIDGES (2026-10-25)

The user's round asked whether N-SPC games can load from the cartridge (`.sfc`) with a song list
like FF4/FF5/FF6/CT, and whether sound effects can be scanned and imported. Super Mario World's
**music** shipped in the 2026-10-24 round; this round (2026-10-25) finishes the answer:

> "make the N-SPC drivers be able to load music and sound effects from the roms"

Now shipped: **music from all three cartridges** (ActRaiser, ActRaiser 2 — new; Super Mario World —
already shipped) and **sound effects from all three cartridges** (all new). The readers and the
application path are separate files so each game's map is reviewable on its own:

| file | what it reads |
|---|---|
| `ninspc_rom.h/.cpp` | SMW music (2026-10-24; unchanged this round) |
| `ninspc_actr_rom.h/.cpp` | ActRaiser + ActRaiser 2 music (new) |
| `ninspc_smw_sfx.h/.cpp` | SMW sound effects, both sequence sets (new) |
| `ninspc_actr_sfx.h/.cpp` | ActRaiser + ActRaiser 2 sound effects (new) |
| `ninspc_cart.h/.cpp` | the ONE façade the shell calls: probe → list both tabs → build the snapshot |

### 9.1 THE ROUTE, AND WHY IT IS ONE ROUTE

Every N-SPC campaign here uploads its data from the cartridge with **verbatim copies**: the driver,
the resident blocks, each song's own block(s) and the sample bank land in ARAM byte-identical to
their ROM source. So a song or an effect is decoded from the cartridge by ASSEMBLING the ARAM image
the driver would run and handing it to the ordinary `.spc` reader (`decodeNinSpcSpc`) — the SAME
decode, bank builder, bridge, output target and playback a `.spc` file's song gets. There is no
second decoder for the ROM route, which is the property that keeps the two containers from drifting.

The shell wiring is one branch: `openRom` asks `probeNinSpcCart`, stores the probe, and fills the
Music tab from `listNinSpcCartSongs`; the Sound Effects tab comes from `listNinSpcCartSoundEffects`
through the same `romCatalog()`; `openSnesSong`/`openSnesSoundEffect` build the chosen row's image
(`buildNinSpcCartSongSpc`/`buildNinSpcCartSfxSpc`) and call `openSpcBytes`, and the Song List's
preview does the same through `previewSpcBytesCore`. `--snes-effects <dir>` batch-exports every
effect as a standalone `.spc` and re-reads each one through the ordinary decoder, reporting
`synthesise-failed`/`decode-failed`/`silent` per row (measured: SMW 92 files + manifest, ActRaiser 39).

**Verification gates** (each fixture-gated, exit 3 = SKIP without the user's set; all green in
`build-ui`, 2026-10-25): `ninspc_actr_rom`, `ninspc_actr_sfx`, `ninspc_smw_sfx` and the façade gate
`ninspc_cart`, beside the existing `ninspc_spc`. The façade gate is the user's request as one test:
each cartridge probes to the right game, its whole music table and effect table build AND decode
from the ROM alone, the music list is invariant to reading the effects, and a truncated image is
refused by name. Measured: **19/19 + 15/15 + 36/36 songs** and **39/39 + 39/39 + 92/92 effects**.

### 9.2 SUPER MARIO WORLD MUSIC (shipped 2026-10-24, `ninspc_rom.h/.cpp`)

The earlier "harder than FF5" assessment was wrong for SMW in one load-bearing way: the uploads are
verbatim. The measured map (stock USA ROM, all derived at open time from the image itself, never
hardcoded):

| ARAM range | content | how the region is found |
|---|---|---|
| `$0400-$135F` | driver code and data | the driver's vcmd jump-table pattern |
| `$12C7-$135F` | the shared instrument table (the game copies it to `$5F46` at load) | same upload as the list |
| `$1360-$13FF` | the song-list tree (the runtime list, uploaded verbatim) | the stock list's own bytes |
| `$1400-$7FFF` | the song blocks (three upload regions) | per song: the playlist bytes located + structure-validated |
| `$8000-$BFFF` | the DSP directory + BRR sample bank (DSP `$5D` = `$80`) | the directory's head bytes |

* **The song list**: the stock soundtrack's 36 songs, a generated table (playlist address +
  title) built exactly like FF5's `kFf5RomSongs` — every row located by the `.spc` fixture set's
  decode and validated against the cartridge at open time.
* **The region derivation and its two traps, both measured**: (1) the walk that validates a
  candidate region MUST start at the playlist's own address — the first version started at the
  region base and "validated" whatever bytes sat there, so ~11,000 coincidental bases in the
  game-code area outscored the real regions; (2) the scan window must only require the song
  content's span, not a full 64 KB ARAM window — the bound cut region B (at `$71B7A`) off
  entirely. Region candidates are scored by how many table songs they validate (a real region
  takes a whole group; a coincidental base takes one or two) and the acceptance test is the
  song's own DECODE with notes — a base a few bytes off the true one can validate a repetitive
  playlist and then decode garbage (measured on Valley of Bowser at trueBase+4).
* **The instrument table trap**: the driver reads its table at `$5F46`, but the table's bytes
  live in the upload block at `$12C7` — the game copies them at load time. Without that copy
  every slot's SRCN reads stream bytes and nothing decodes ("none of the instrument slots
  decoded to a playable sample", the first ROM-route run's failure).

### 9.3 ACTRAISER AND ACTRAISER 2 MUSIC (new, 2026-10-25, `ninspc_actr_rom.h/.cpp`)

The Quintet games are better documented than SMW in one respect: **they name their own uploads.** A
sound is loaded by a descriptor list of `u16 length, u16 ARAM destination, payload` entries ending
at a zero entry, and this round decoded those lists rather than only correlating fixture pages. The
measured map (stock USA images; every offset derived at probe time, nothing taken from the file
name):

* **ActRaiser 1** (LoROM 1 MiB): a sound-id → list table at stock file `0x147E5` (22 entries of
  3-byte long pointers). Each per-sound list carries five blocks: `$2E48` instrument slots, `$2F00`
  the note tables, `$1200` the music (playlist `$1202`; "01 Opening" is ROM `0xD1506`, `0x639`
  bytes), `$2C30` the per-song DIR entries, and `$11FD` the per-song sample-bank END address. The
  boot list at file `0x11ACD` uploads the driver (`$0400`, len `0xB4D`, source `0x11AD1`) and the
  resident blocks (`$2E00` instrument head, `$2F00` tables, `$2400` SFX bank, `$2C00` DIR head,
  `$11FF` = the BGM program base byte, 12).
* **ActRaiser 2** (LoROM 1.5 MiB): the sound-id pointer table was NOT located (named limit). The
  per-sound lists were recovered from the music blocks themselves — seven blocks each: `$1248`
  instrument, `$1300` tables, `$63F1` music (playlist `$63F3`), `$1030` DIR, `$0FFC/$0FFE` sample
  start/end, `$0FE0` program lookup (the QuintetActR2 resolver's table). Boot list at file `0xD177`
  uploads the driver (`$0400`, len `0xB73`, source `0xD17B`); `0xE3087` uploads `$1200/$1300/$1400/$1000`.
* **Per-song sample banks are not in those lists** — a separate loader copies packed `u16 length,
  BRR payload` chains to the song's DIR-patched addresses. They are taken from the fixture
  correlation and AUDITED: for all 19 ActRaiser songs the per-list `$11FD` write equals the highest
  byte the derived per-song blocks occupy (e.g. Opening `$C480`, Ending `$CF54`), every named BRR
  chain walks to an END block, and the reconstructed uploads are byte-identical to the fixtures'
  (the only differing instrument/DIR slots are those BEYOND the song's own patch — the previous
  scene's leftovers — which the reader leaves zeroed; that audit caught and fixed a real defect in
  ActRaiser's "02 Sky Palast" and "99 Level Up", whose 4-byte DIR + 6-byte instrument patches sit
  below a page-correlation chunk).
* **Block boundaries are not page-aligned**: one ARAM page can hold the tail of one upload and the
  head of another (A1 song 1 ends at `$1838`; A2 music starts at `$63F1`).
* **The table**: A1 21 shared blocks (23,526 B) + 209 per-song blocks across 19 songs; A2 19 shared
  (23,538 B) + 201 across 15. Titles are the fixture stems (the soundtrack's own order; the
  cartridge names no songs), which is provenance, not a ROM fact.
* **Validation is strict, never a guess**: the probe finds the driver's `$E0` handler by its unique
  bytes (A1 ARAM `$07DF`/ROM `0x11EB0`, A2 `$0891`/`0xD60C`), rebases the stock table onto the image
  in hand, then REQUIRES the DIR head (`0x30`) and instrument head (`0x40`) bytes to match,
  `probeNinSpcSpc` to classify the profile, every listed song's playlist to walk, and every
  referenced BRR chain to reach its END block. If any listed song fails, the image is refused BY
  NAME (measured: a flipped DIR start → "…1 of its 19 listed songs do not validate ('01 Opening':
  the per-song sample directory entry 12 does not walk to a BRR END block)"). `buildNinSpcActrRomSpc`
  accepts an assembly only if `decodeNinSpcSpc` reads it with notes.
* **Verification**: the gate compares every ROM-assembled decode against the fixture `.spc` decode
  (notes, track count, end tick): **ActRaiser 19/19, ActRaiser 2 15/15**, 34/34 total.

### 9.4 SUPER MARIO WORLD SOUND EFFECTS (new, 2026-10-25, `ninspc_smw_sfx.h/.cpp`)

**The layout is resident, and the earlier "starting line" was a misreading — corrected here.** The
cartridge has ONE verbatim upload block, ROM `$70E46-$718B0` = ARAM `$5570-$5FDA` (all 65 SMW driver
fixtures carry it byte-identical; only the 4 bytes `$5FDB-$5FDE` are runtime state). It contains:

| ARAM (ROM = ARAM + `$6B8D6`) | content |
|---|---|
| `$5570-$561A` | 19 × 9-byte SFX instruments (PITCH `$1000` in all 19; the pitch-base byte is 02-06) |
| `$561B-$5682` | **SET 2** pointer table, 52 words, ids `$01-$34` |
| `$5683-$56D6` | **SET 1** pointer table, 42 words, ids `$01-$2A` |
| `$56D7-$5F45` | 94 effect streams (listed rows point into `$56D7-$5F45`; walked lengths 7-105 B) |
| `$5F46-$5FDA` | the music instrument table's tail (same bytes the music route copies) |

Measured, so the old anchors are not repeated: the `$1F00`/`$6F268` correlation points INTO this
block (the block model is the truth); the list-tree words at ARAM `$1380/$1390/$13A0` → `$1Dxx` are
MUSIC — entries 10-13 of the per-level song table at `$1360`, whose streams live in the per-song
upload region — not effect selectors. The driver code is the authority for the tables and the
player chain (SET 1 handler `$06AE` → player `$071A`; SET 2 handler `$0816` → player `$087D`; both
index 16-bit tables at the bases above; `$DA` finds the 9-byte records at `$5570` via `Y=9`/`MUL`).

* **The id space is the cartridge's tables, not the CPUIO ports' 7/8 bits**: SET 1 `$01-$2A`,
  SET 2 `$01-$34` — 94 rows, 92 populated. Excluded, by name: SET 1 `$22` (points at a lone `$00`
  — the constants' `SFX_RUMBLINGOFF`) and SET 1 `$24` (the disassembly's documented "unused SFX
  that doesn't actually exist"). Duplicate ids are real rows (SET1 `$12=$11`, `$22=$24` shared
  silent, SET2 `$0D=$0C`, `$10=$09`). The docs' "channel 5/7" are 1-based voices 4/6 (the driver
  writes DSP `$40`/`$60`); CPUIO1's hard-coded jump/two-note effects have no id table and so are
  not listable rows.
* **The streams are the Earlier MUSIC dialect's siblings**, headerless and one-channel, so the
  reader translates each into the music dialect and writes a one-track synthetic song into a
  music snapshot (`buildNinSpcSmwRomSpc`'s output, cached). The translation table, measured over
  the 94 rows (408 durations, 570 note bytes, 60 `$DD`, 35 `$EB`, 1 retrigger, 2 `$FF` endings,
  23 noise-form `$DA`, 0 percussion): `$00`→`$00`; `$01-$7F` duration + its 0-2 volume bytes →
  duration + `$70|velocity` NoteParam (rate index 7); notes `$80-$C5`, percussion `$D0-$D9` and
  `$DA id` pass through (the SFX records are converted into the music table's 5-byte slots: SRCN,
  ADSR1, ADSR2, GAIN, pitch-base are the same fields, PITCH `$1000` = identity); `$C6-$CF` retrigger
  → the previous note again; `$DD xx yy zz aa` → note `xx` + music `$DD yy zz aa`; `$EB` 1:1;
  `$FF` ends the stream after one pass.
* **Approximations, all counted**: volume → velocity through the Earlier 16-entry ladder (nearest
  to 2×max(VOL_L,VOL_R); the dialect's ceiling is 89/127, so full-scale effects top out there);
  L/R imbalance → one `$DB` pan when off-centre, nothing when centred; 2 looping rows (SET1 `$21`,
  SET2 `$11`) play once (the dialect cannot jump from inside a track); the **23 SET 2 noise-form
  `$DA` instruments cannot address the S-DSP noise generator** through the music dialect (no
  FLG/noise vcmd), so they play the named record's BRR sample at the stream's pitch instead of
  noise; the `$DD` starting note is emitted as a note before the music `$DD`. No id failed and no
  other drops.
* **Verification**: the gate (92 listed, 92/92 built and decoded with notes) plus an independent
  cross-check against the `IsoFrieze/SMWDisX` disassembly: its `SFXPtrs1DF9` (42 dw), `SFXPtrs1DFC`
  (52 dw), `SFXDSPSettings` (19 records) and the effect block match the ROM bytes, and of its 90
  extracted effect files 86 are byte-identical to this reader's streams (3 are extraction
  prefixes, 1 spans more than its row, 0 contradictions; the 4 missing are the duplicate ids).

### 9.5 ACTRAISER AND ACTRAISER 2 SOUND EFFECTS (new, 2026-10-25, `ninspc_actr_sfx.h/.cpp`)

Both Quintet games have a **resident sound-effect bank**, uploaded by the same
`[u16 length][u16 ARAM destination][payload]` script as the music:

| | bank | ROM source | ARAM | length |
|---|---|---|---|---|
| ActRaiser 1 | boot-resident | `0x032C6C` | `$2400` | `0x068B` |
| ActRaiser 2 | boot-resident | `0x0E30F3` | `$1400` | `0x06FE` |

* **Table semantics**: word *i* at the bank base is effect *i*'s stream address. Word 0 is a
  HEADER pointing at the table itself (`base+2`), not an effect — A2's header walk reaches a lone
  `$FF`, A1's walks through the table and ends inside effect 1's stream. Entries **1..39 are all
  real** in BOTH games: each walks to `$00` under the Standard vcmd widths and carries 1-96 notes.
  ActRaiser 1's start routine clamps ids `>= 39` (`cmp a,#$4E`), ActRaiser 2's does not; the reader
  lists the driver's table indexes 1..39.
* **The streams are literally the Standard music dialect** (`$FA/$E0/$E7/$ED`, duration + note
  param, notes, tie, rest) — the ORDINARY decoder reads them, so there is no translation step
  because none is needed. No stream contains `$EF`, so the walked ROM lengths are authoritative.
* **The SFX program path is proved from the driver, not assumed**: the `$E0` handler's SFX branch
  (`$34 != 0`) skips ActRaiser 1's BGM base `[$11FF]` and ActRaiser 2's `$0FE0` lookup; over all 39
  effects per game the `$E0` programs are 0..11 and NO effect uses percussion notes. The synthetic
  snapshot therefore carries the measured SFX-path state (`$34=$FF`, `$39=0`, `$5F=0`, `$11FF=0` on
  A1; an identity `$0FE0` window below the DIR page on A2, covering programs < `$20` — measured max
  is 11). Zero approximations on the stock data.
* **The sample bank is rebuilt without hardcoded ROM offsets**: the boot DIR block gives 12 sample
  starts/loops; the BRR record chain is found by matching the DIR start deltas (A1 ROM `0x040000`,
  A2 ROM `0x0B8000`), and the sample-ORDER table is the UNIQUE 12-byte window whose record lengths
  match every delta — ActRaiser 1 `[0,1,2,3,4,5,6,7,8,14,9,10]` at ROM `0x033333` (a naive
  in-order copy is WRONG for sample 9), ActRaiser 2 `[0..11]` at ROM `0x0E382A`. Replaying that
  order reproduces each fixture's resident sample bank BYTE FOR BYTE.
* **Verification**: 39/39 effects per game assemble and decode with notes; beyond the gate, all 78
  images decode with the cartridge's exact note count, `buildNinSpcBankForImport` yields A1 42
  articulations/91,552 sample bytes and A2 46/95,584, every effect's 12 named programs reach a
  playable banked row, and `ninspcToAkao` bridges all notes 1:1. Index 0 and 40 and the wrong
  profile are refused with named reasons. Banking note: the extra 8/12 rows the bank reports are
  unreachable junk the game's OWN ARAM layout produces (the instrument-table page crosses the
  sample bank at `$3000`/`$1400`; the music snapshot route has the same overlap) — the effects name
  only rows 0..11.

### 9.6 THE APPLICATION PATH, MEASURED ON THE SHIPPED ROUTE

Headless, through the same functions a user's clicks call (`--rom`/`--snes-song`/`--snes-sfx`/
`--report` and `--snes-effects`; the user's own `akseq-qt.exe` was running, so the verified binary
was `akseq-verify.exe`, linked from the SAME objects):

* `--rom "ActRaiser (USA).sfc"` → `rom: … (19 song(s))`; `--snes-song 0` → `[ActRaiser (USA)] 01
  Opening`, **8 tracks / 1224 notes**, session driver `actraiser`, bank 54 articulations / 154,464
  bytes SPU-ADPCM, ARAM `12K / 64K`.
* `--rom "ActRaiser 2 (USA).sfc"` → 15 songs; `--snes-song 0` → `01 Title`, 8 tracks / 915 notes,
  driver `actraiser2`, bank 52 articulations / 183,360 bytes.
* `--rom "Super Mario World (USA).sfc"` → 36 songs; `--snes-song 6` → `02 Title`, 8 tracks / 7452
  notes, driver `smw`, N-SPC bank 10 articulations.
* `--snes-sfx 0` opens a sound effect on both SMW and ActRaiser (the effect loads through
  `openSpcBytes`, so its bank/bridge/playback are the ordinary ones).
* `--snes-effects <dir>` writes SMW 92 + `manifest.tsv` and ActRaiser 39 + `manifest.tsv`, every
  row `reimport=ok`.
* The Song List pane shows `SNES ROM / 36 songs in collection`, the Music | Sound Effects strip and
  the driver `SUPER MARIO WORLD (N-SPC)`; screenshots were looked at for the ActRaiser list, a
  loaded ActRaiser song (piano roll + tempo lane populated) and the SMW pane.

**Music fidelity is NOT claimed by this round, per the user's instruction.** Their report on this
build: "ActRaiser music and SMW music is bad, but we will fix that later just finish what you're
doing and then I'll do a full audit with a different LLM". The loaders are not the suspect: they
reproduce the cartridge's uploads byte-for-byte (34/34 fixture parity for the Quintet songs; the
`ninspc_spc` gate unchanged for the snapshots), so any wrong sound is in the shared N-SPC
decode/bank/playback path — the open pitch law (§8) and the drum-slot law (§2.5) are exactly the
places this document already records as open. That audit is the next round's, by the user's choice.

### 9.7 WHAT IS NOT CLAIMED

* **No effect NAMES.** None of the three cartridges names its sound effects; rows are titled by set
  and id ("Sound Effect 1:01", "Sound Effect 01"), which is what is actually known.
* **Audible SFX playback was not verified on an emulator** (no Mesen was launched for this round).
  Decode, bank and bridge are verified per row; the approximations in §9.4 are counted, not hidden.
* **ActRaiser 2's sound-id pointer table is not located** (named limit); ActRaiser 2's per-sound
  blocks were recovered from the music blocks, and its per-song sample-bank LOADER is not decoded
  (banks derived from the fixture correlation and audited, §9.3).
* **Stale ARAM regions are not reconstructed**: slots beyond a song's own descriptor patch keep
  the previous scene's rows in a snapshot and are zeroed here — nothing in the decoded song
  references them (§9.3).
* **The DSP register block is a canonical capture** (song 1's, the SMW route's precedent); its DIR
  byte is the game's own (`$2C`/`$10`), which is what the bank builder reads.
* **The `.spc` fixtures remain an oracle, not an input**: the app opens the cartridge; the fixtures
  are used to derive and to verify.

## 10. THE CROSS-SONG SPILL REPORT: TESTED AT THE APP LEVEL (2026-10-24)

The user reported "sequences from other songs spilling over to other songs". The app-level test
(`scratch/nspcaudit/spill_test.py`): one app session loads Opening → Fillmoa → ActRaiser 2 Title
→ Opening again, snapshotting each load's per-track musical state. Result: **3 distinct track
states across 4 loads and the reload byte-identical to the first load** — no spill in the decode,
bank or bridge path of this build (which carries the §4 drum-slot fix; the bridge's Earlier
dialect repair ff35580 already fixed the loudest form of the report, "playing all the same
sample"). Limits: the test covers sequential loads of three songs in one session; it cannot rule
out a spill that needs a specific song pair, a song-list preview interleaved with an open song,
or an export path. A future report should name the two songs involved so the pair can be driven
directly.
