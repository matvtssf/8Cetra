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
* **Tracks**: eight concurrent voices. A section plays until the **FIRST** active track reaches `$00`
  (`STATUS_END`) — the driver's playlist advance is driven by the first voice that ends, and that voice
  loads the next playlist word and replaces all eight track pointers (SMW driver `APU_0C57`-`0C7A` →
  `APU_0C01`; VGMTrans `NinSnesSeq.cpp:570-590` `EVENT_END` → `deactivateAllTracks()` +
  `limitPrevDurNoteEnd()`) [C: `ninspc_spc.cpp` since the 2026-10-25 audit round; M: VGMTrans MIDI].
  **The shipped decode claimed "until every active track ends" (max over tracks) and that was wrong**:
  every multi-section song ran each section to its LONGEST track, so songs were 2–4x too long and their
  later sections repeated the previous section's material — the user's "sequences are repeating
  themselves". Measured: SMW "02 Title" 20304 ticks / 1415 notes → **4968 / 662**, exactly VGMTrans's
  per-track counts `[159,262,64,132,38,0,7,0]`; "Forest of Illusion" 5960 → **792** (VGMTrans 790);
  "Athletic" 22476 → **4800** (VGMTrans 4798); ActRaiser "01 Opening" 7776/1224 → **6240/1208**
  (VGMTrans 6238/1208). Events past the boundary are dropped, a note sounding at it is clamped, and a
  same-tick boundary event is decided by the driver's slot order [M]. Track state (volume, duration,
  transpose, vibrato…) PERSISTS across sections — VGMTrans models this with per-slot shared state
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

* status ranges: notes `$80-$C5`, tie `$C6`, **rest `$C7-$CF`**, percussion `$D0-$D9` — the whole
  `$C6-$CF` tie/rest status range is real: the driver's `HandleVCmd` returns without keying for
  `$C6-$CF` and the caller arms the duration counter (SMW driver `bank_0E.asm:131-136`, caller
  `:1079-1093`; SnesLab N-SPC/Prototype "$C6 Tie, $C7-$CF Rest") [C: `ninspc_spc.cpp`, fixed
  2026-10-25; M: Forest of Illusion's missing 25 ticks]. The shipped decode treated `$C8-$CF` as
  zero-time unknown skips, which is why it lost those ticks and produced phantom "unmapped Earlier
  vcmd" reports [C/M];
* vcmds from `$DA` (see the map in the profile source; `$DD` is pitch slide, `$ED` unassigned,
  no pitch-envelope-off, no percussion-patch-base, no transpose vcmds other than `$E4` global);
  **`$E4` global transpose applies at its own stream position** (the shipped decode instead ran a
  post-section scan that read `vcmdBase + 9` — `$E3`, TEMPO FADE — as a transpose and shifted the
  next sections' keys by up to ±120 semitones in 13 SMW files) [C: `ninspc_spc.cpp` 2026-10-25,
  VGMTrans `NinSnesProfile.cpp:138`, `NinSnesSeq.cpp:746-751`; M: VGMTrans MIDI keys];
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

**Corrected map (2026-10-25 audit round; every anchor derived at open time from the image itself,
never hardcoded).** The 2026-10-24 table below was wrong in two load-bearing ways — it read the
instrument table from the LIST upload's `$12C7`, and it treated the song blocks as three interchangeable
"upload regions" whose batch could be guessed by testing whether a song decodes. Both are corrected and
pinned by `tests/ninspc_smw_rom_audit.cpp`:

| ROM / ARAM | content | how it is found |
|---|---|---|
| ROM `$70000` → ARAM `$0500` | driver payload (`len 0x0E3E`, payload at ROM `$70004`) | the driver's vcmd jump-table pattern |
| ROM `$70000+` → ARAM `$5570` | the resident sound-effect block (`len 0x0A6B`); **the MUSIC INSTRUMENT TABLE is at ARAM `$5F46` = offset `$9D6` inside this block** | the driver's own instrument-table load pattern |
| ROM `$70000+` → ARAM `$1360` | song-list tree **+ batch A** (`len 0x161D`) | the stock list's own bytes |
| ROM `$718B1` (`len 0x161D`, tag `$14AA`) | song batch **A** | its list-tree content tag |
| ROM `$72ED6` (`len 0x41FD`, tag `$1618`) | song batch **B** | its tag |
| ROM `$1E400` (`len 0x19C6`, tag `$1378`) | song batch **C** | its tag |
| ROM `$78000` (`len 0x50`) → ARAM `$8000` | sample DIR, 20 entries | the directory's head bytes; DSP `$5D` |
| ROM `$78000+` (`len 0x6F20`) → ARAM `$8100` | BRR bank, **28,440 bytes** | the DIR's start deltas |

* **The song list**: 36 songs. Each row's `batchTag` (a list-tree content tag) pins WHICH of the three
  upload batches the song's bytes come from — A: Star Road, Valley of Bowser, Wandering the Plains,
  Yoshi's Island, Vanilla Dome, Title, Bowser's Castle Emerges, Special World; C: Yoshis are Home, Cast
  List 37a/37b; B: the other 25. The 2026-10-24 route could not tell the batches apart (they overwrite
  the SAME ARAM window) and accepted a song when "a playlist validates and the decode has notes" — so
  **14 of 36 songs were assembled from the wrong batch and decoded into long garbage**: "04 Wandering
  the Plains" 11,092 notes vs the hardware capture's 297, "03 Yoshi's Island" 8,928 vs 282, "05 Vanilla
  Dome" 6,255 vs 845, "29 Game Over" 29,524 vs 122, "10a Special World" 322 vs 29,524 (batches
  swapped). That is the user's "sequences are repeating themselves" **[measured, fixed]**: 36/36
  ROM-vs-fixture parity in notes/tracks/endTick/playlist items, invariant to decoder changes.
* **The sample-bank defects, both measured and fixed**: (1) the bank was ONE contiguous copy at
  `dirHit-$8000`, but the DIR block's payload is followed by the NEXT block's descriptor, so every
  sample landed **`$58` bytes early** — the DIR still read, the BRR chains did not; (2) the instrument
  table was copied from the list upload's `$12C7`, which is not its source (the music table is the
  resident block's ARAM `$5F46`, offset `$9D6` inside it). Before: **13 melodic + 8 drum rows / 768
  bytes** of SPU-ADPCM; after: **20 DIR entries / 28,440 BRR bytes, byte-identical to the fixtures'
  resident bank**, and `buildNinSpcBankForImport` yields **124 melodic + 10 drum rows / 252,240 sample
  bytes** (every reached ProgramChange in every song resolves to a banked row). This is the user's
  "wrong samples everywhere" — and the truncated bank is also the measured explanation for the
  "all notes too staccato" on the build they tested (352-byte samples = clicks, not envelopes).
* **The region derivation trap** (still true): the walk that validates a candidate song region must
  start at the playlist's own address, and the acceptance test cannot be "it decodes with notes" —
  score candidates by how many table songs they validate instead.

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
* **THE EFFECT TEMPO IS STATED, NOT INHERITED (2026-10-25 audit round)**: the headerless streams
  carry no tempo command, and the driver's song-start init writes tempo `$38` (`MOV A,#$38 / MOV
  $10,A` at driver `$0A82`/`$0A8B`; SnesLab's SMW "SFX Sequence Format": all SFX are initially
  handled at tempo `$38`). The synthetic song therefore starts with Earlier `$E2 $38`, which the
  ordinary tempo path turns into **136.72 BPM** (`625*56/256` at 48 PPQN). Without it the transport
  fell back to its 120 BPM default and every translated effect played ~12% slow — the user's
  "sound effects tempo seems slow" on the SMW side [M: transport readback].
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
* **THE EFFECT TEMPO IS THE DRIVER'S SFX TICK, NOT THE STREAM'S `$E7`**, and the tick is now
  MEASURED on the hardware oracle: on the Quintet games the `$E7` tempo handler is **SFX-gated**
  (`A1 $08B3: mov A,$34 / bne +4 / mov A,#0 / movw $52,YA / ret`), so with `$34=$FF` (SFX mode) it
  never writes the music tempo cell; all 39 effect streams carry the composer default `$E7 34`
  (126.95 BPM), which the driver does NOT apply on hardware. The SFX stream advances ONE DURATION UNIT
  PER SFX TICK (`A1 $0EB2: dec $70+X / bne`; the next byte is read only when the counter hits zero),
  and the tick is a carry of the accumulator at dp **`$43`** (`$0DA0` is called on each carry).
  **MEASURED TWICE (2026-10-25).** (1) A headless Mesen capture of "01 Opening.spc" (music only, no
  gameplay load; `read_memory` dp `$43`/`$51`, emulated frame clock) gives `$43` = 2550 wraps =
  116.28 Hz = **8.60 ms per duration unit**, with `$51` at 95.48 Hz = 10.473 ms against the known
  10.449 ms music tick (0.2 % cross-check). (2) A **live capture while the user played ActRaiser**
  (same seam, reading the driver's dp `$80`/`$82` duration counters; 170 s of gameplay, 597 trusted
  effect events) gives a median **7.96 ms per duration unit = 157.04 BPM** — the value applied,
  because it is the speed players actually hear. The hardware tick is therefore not a strict
  constant: the SFX accumulator adds a constant `$40` per timer delta while the music accumulator
  adds the tempo byte, so a faster song's effects tick faster (Opening's 10.449 ms music tick x 49/64
  = 8.0 ms, which matches the gameplay median), and load shifts it by a few percent. One fixed period
  is the model. The bridge's `fixedTempoPeriod` is set by the Quintet effect route only
  (`ninSpcSfxFixedTempoPeriod()` = period **33,764** = 157.04 BPM); the suppressed source
  tempo events are COUNTED in the bridge tally, not silently dropped. The assembled effect `.spc` also
  BOOTS now: the container header carries the fixture-measured execution state (`0x25/0x26` = PC,
  `0x27` = A, `0x28` = X, `0x29` = Y, `0x2A` = PSW, `0x2B` = SP; `0x24` = the constant `$1E`; measured
  from "ActRaiser 01 Opening.spc" PC `$045A`/SP `$CF` and every `FF4SNES` rip PC `$10ED`/SP `$CD`),
  booting at the driver's own reset entry `$0400`/SP `$CF`, and `ninspc_actr_sfx` PINS that header (a
  regression to PC 0 fails the gate). SMW's translated effects are unaffected: their engine really
  does run at its stream tempo `$38` (see §9.4).

### 9.6 THE APPLICATION PATH, MEASURED ON THE SHIPPED ROUTE

Headless, through the same functions a user's clicks call (`--rom`/`--snes-song`/`--snes-sfx`/
`--report` and `--snes-effects`; the user's own `akseq-qt.exe` was running, so the verified binary
was `akseq-verify.exe`, linked from the SAME objects):

* `--rom "ActRaiser (USA).sfc"` → `rom: … (19 song(s))`; `--snes-song 0` → `[ActRaiser (USA)] 01
  Opening`, **8 tracks / 1208 notes** (VGMTrans 1208), session driver `actraiser`, bank 54
  articulations / 154,464 bytes SPU-ADPCM, ARAM `12K / 64K`; `--snes-song 1` BF=`02 Sky Palast`; the
  Song Info card shows BPM 119.63, Loop `0..6240` and the captured echo state (EDL 2 = 32 ms, EFB
  -90, EVOL 48, EON `$7F`, FIR flat).
* `--rom "ActRaiser 2 (USA).sfc"` → 15 songs; `--snes-song 0` → `01 Title`, 8 tracks / 915 notes,
  driver `actraiser2`, bank 52 articulations / 183,360 bytes.
* `--rom "Super Mario World (USA).sfc"` → 36 songs; `--snes-song 6` → `02 Title`, 8 tracks / 662
  notes / 4968 ticks (`42.39 s` at 146.48 BPM; VGMTrans's own MIDI is 662 notes / 4960 ticks), driver
  `smw`, N-SPC bank **124 melodic + 10 drum rows / 252,240 sample bytes**.
* `--rom "Super Mario All-Stars (USA).sfc"` → **95 songs** listed (3 front-end, 24 SMB1, 2 Lost
  Levels, 16 SMB2, 50 SMB3); `--snes-song 0` → `Title`, 8 tracks / 177 notes, driver `smas`.
* `--snes-sfx 0` opens a sound effect on SMW and ActRaiser (the effect loads through `openSpcBytes`,
  so its bank/bridge/playback are the ordinary ones); ActRaiser effects transport at **157.04 BPM**
  (live-gameplay median MEASURED 7.96 ms/unit, §9.5/§9.8.5), SMW effects at
  **136.72 BPM** (their engine's tempo `$38`).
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

## 9.8 THE 2026-10-25 SECOND-PASS AUDIT: THE USER'S REPORT, MEASURED AND FIXED

The user's list (verbatim intent): *ActRaiser 1/2* — no echo (support it + Song Info details + a tab);
FF7 "Crossfade" wrongly detected + spurious effect tabs ("Are the opcodes wrong? vgmtrans may help but
we may need to redo our research on the formats"); "ALL NOTES ARE TOO STACATTO … they stop short" (4th
report); "no pitch bends in any of the songs or sound effects. The pitch tab is there but it's being
misinterpreted"; "sound effects tempo seems slow"; SFX 00 "faster echo and the echos are getting
quieter but in the sequencer, there's no Volume tab? and markers is showing but no markers in? our
opcode detection is all off here". *SMW* — "sequences are repeating themselves", "Wrong samples
everywhere", "all the above issues". *Super Mario All-Stars* — "Not even loading or working". Plus a
dedicated vibrato/tremolo LFO audit ("I am hearing issues with vibrato too") and the standing rule
**"use Mesen 2 MCP as your oracle of truth"**.

This round used: headless **Mesen 2** captures of the full 128-byte S-DSP register file per emulated
frame (plus audio where needed), **VGMTrans** (its decoder source and its MIDI export) as the format
reference, and the user's `.spc`/ROM fixture sets. Five owners worked disjoint files; every fix below
is pinned by a gate (`ninspc_decode_audit`, `ninspc_convert_audit`, `ninspc_lanes_audit`,
`ninspc_smw_rom_audit`, `ninspc_vibrato_audit`, beside the five existing N-SPC gates).

### 9.8.1 Decode laws that were wrong (and are now pinned)

The vcmd MAP itself was right for every command; the defects were status ranges, state application,
playlist section semantics, the echo register map, and the writer. Corrected (each cited in
`tests/ninspc_decode_audit.cpp`, which checks all 27 Standard + 25 Earlier vcmds event-by-event
against VGMTrans and the drivers' own tables):

| defect | wrong | corrected | measured evidence |
|---|---|---|---|
| section length | max over tracks ("until every track ends") | **first active track's `$00`** ends the section; events past it dropped, sounding note clamped, boundary tick in slot order | SMW Title 20304/1415 → **4968/662** = VGMTrans per-track `[159,262,64,132,38,0,7,0]`; Forest 5960→792 (VGMTrans 790); Athletic 22476→4800 (4798); ActRaiser Opening 7776/1224→6240/1208 (6238/1208) |
| Earlier status `$C8-$CF` | zero-time Unknown skips | full-duration **Rest** events | driver `bank_0E.asm:131-136` + caller `:1079-1093`; SnesLab "$C6 Tie, $C7-$CF Rest"; Forest's missing 25 ticks |
| global transpose `$E9`/`$E4` | post-section scan read `vcmdBase+9` = `$E3` (TEMPO FADE) as a transpose | applied at the command's own position, by reference | 13 SMW files had keys shifted up to ±120 semitones and clamped to 0/191 |
| playlist locator | backward walk started 1-2 entries early on 3 SMW files; Cast List loop entry refused | clean-decode candidate start named in diagnostics; jump-destination extension | 37 unknown-opcode events removed from the SMW corpus; Forest start `$136E`→`$1372` |
| S-DSP echo registers | EDL from `$6D` (ESA), EFB from `$6E`, EVOL from `$7C` (ENDX), FLG bit inverted | **EDL `$7D` (low nibble), EFB `$0D` raw signed, EVOL-L `$2C` raw, EON `$4D`, FLG `$6C` bit5 = write DISABLE, ESA `$6D`, FIR `$0F/$1F/…/$7F`** | Mesen: Opening constant FLG=`$00`, EON=`$7F`, EVOL 48/48, EDL=2, EFB=`$A6`, ESA=`$EF`, FIR flat |
| playlist loop markers | not filled | document markers from the playlist jump (UI lanes/tabs read them) | Opening Loop Start t96 / End t6240; Title t360/t4968 |
| writer round-trip | echo document-to-document mismatch; event-less slots wrote a lone `$00`; flattened timing from model deltas | verbatim echo comparison, zero section pointers, model-tick timing with padding | `ninspc_spc` re-encode 662/662, verbatim diff 0 |
| SMAS profile | no profile → All-Stars refused | `NinSpcProfile::Smas` claimed by CONTENT (Standard gate + canonical table + layout + instr-table load, and neither Quintet `$E0` handler) | 94/94 SMAS-shape rips decode; no injected anchors |

### 9.8.2 Echo: hardware truth, the bridge, and the UI

The user said "no echo being used". The root causes were three, all measured on hardware:

1. **The send was per-track instead of per-voice.** `$F5`'s EON byte is the S-DSP **EON register** — a
   global voice mask. The old bridge emitted one `0xC2` on the track that happened to carry `$F5`
   (and only when that track's own bit was set), so on Opening only voice 0 reached the echo. Now the
   mask is applied globally: Opening gets sends on tracks 0-6 and off on 7, exactly `EON=$7F`.
2. **The feedback byte lost its sign.** EFB is a signed 8-bit register; hardware Opening is `$A6` =
   **-90** (a decaying echo). The old law masked `& 0x7F` → +38 — a GROWING echo. Fixed in the
   decoder, the bridge, the model doc and the UI (Song Info shows `-90`; the rack Echo page is
   `-128..127`).
3. **`$F8` forced the unit on**; it now only sets the EVOL target (the driver does not enable echo
   there). EVOL rides an `0xEA` depth cue.

Hardware registers for ActRaiser "01 Opening", constant over 4,507 frames: `FLG=$00` (echo write
enabled), `EON=$7F`, `EVOL L/R 48/48`, `EDL=2` (=32 ms), `EFB=$A6` (-90), `ESA=$EF`, FIR flat
`7F 00 00 00 00 00 00 00`. The bridged model now reports `enabled=1 EON=$7F EDL=2 EFB=-90 EVOL=48`,
and the Player's echo unit reports audible. Control: SMW "02 Title" is DRY on hardware by the song's
own command (`FLG=$20` = echo write disabled, `EON=$00`, `EVOL 0/0`) — the document's `$F0` EchoOff is
faithful, SMW Title is not an echo song.

The UI: the effects rack is **driver-aware** now (`ninSpcDialectOf`), so the FF7 typed effect kinds
(Crossfade, Sustaining, SampleOffset, …) can never appear on an N-SPC document — that is the "FF7
Crossfade wrongly detected" fix; N-SPC gets its own **Tempo** page (from the driver's own tempo
command), **Volume**, **Pan**, **Vibrato/Tremolo** and **Echo** pages. Song Info gained a seven-row
**DSP ECHO** card (Enabled, EDL, Signed EFB, EVOL, EON with the voice list, FIR, State Source); the
EDL row's value column was measured blank and fixed. **Markers** appear only when the document carries
a real playlist loop (the old phantom "markers but no markers in"). The Song Info BPM reads the
driver's own tempo law, and the missing **Volume tab on the SFX pages** now exists (the SFX 01 shot
shows `Main | Tempo | Volume` with a real Volume lane).

### 9.8.3 Pitch bends: the delay and the absolute target

The user: "no pitch bends in any of the songs or sound effects … the pitch tab is there but it's
being misinterpreted". Root cause, measured on Opening's `$F9 1E 12 BA` at t6912 (delay 30, length 18,
**absolute target note 58**): the bridge emitted `0xA4 {length, target-0x80}` AT THE COMMAND TICK, so
the same-tick note-on cleared the wheel → **zero audible bend**, and the absolute target was read as
"+58 semitones". Now the bend is scheduled at `commandTick + delay` (t6942) with the delta between the
absolute target and the note the bend starts from (**-3 semitones** here), and `$F1`/`$F2` keep their
delays. The pitch lane is derived from these commands; the AKAO-family answer is removed from
`applySourcePitchPolicy` for S-DSP-hardware sessions (WrapSnes + S-DSP PMON + S-DSP echo), which is
what made an N-SPC session ask FF7/PSX questions about pitch range.

**`$F4` TUNING (the user's "detune in Sky Palast is far too deep")**: the N-SPC operand is
`newTuning/256 × 100` CENTS (VGMTrans `NinSnesSeq.cpp` EVENT_TUNING) — Sky Palast's `$F4 0A` is +3.9
cents — but the bridge passed the byte through RAW into the model's `0xD8` tuning command, whose FF7
unit is 1/128 octave = **9.375 cents per step**, so the app played +93.75 cents: 24x too deep. The
bridge now rescales to the nearest model step (Sky Palast's byte → 0, error < 4.7 cents) and counts
the rescale in its tally; `ninspc_convert_audit` [3b] pins it.

### 9.8.4 Staccato: measured, not claimed

The 4th report "ALL NOTES ARE TOO STACATTO". The bridge's gate was `sounded - 2` ticks — the FF7
delta-2 convention imposed on a driver that key-offs AT the sounded tick; it now gates the whole
sounded length. Measured on ActRaiser Opening against a Mesen audio capture (RMS-aligned, 734 matched
notes): the app's audible length was already within 1% of hardware (median app/hw 0.99; 0.995
hardware-audible/app-gate), so Opening was NOT badly staccato — the catastrophic staccato the user
heard is best explained by the SMW capture's 352-byte truncated sample bank on the build they tested
(now 252,240 bytes, §9.2), where truncated samples sound as clicks rather than held notes. Stated as
measured, not claimed fixed for their ears. Named candidate if staccato persists: VGMTrans's
`getEffectiveNoteDuration` keeps a span-2 UPPER clamp while the SMW driver's own law has none
(`bank_0E.asm VCmdLens` path), so our full-length notes can be up to 2 ticks shorter; that clamp is
the documented model law (§2.3/§4) and changing it is a measured follow-up, not a guess.

### 9.8.5 Tempo: the transport was right, the report line was wrong, and the SFX tempo was gated off

* **SMW music**: Mesen onset fit over 1,229 note onsets = **150.24 BPM** (sharp: median fit error
  0.00 ms). The Player/transport at 146.48 BPM is 2.5% away, inside the 16.6 ms frame quantisation.
  The old `--report` line said 114.53 BPM (31% off) because it read AKAO `0xE8` as a tempo period on
  an N-SPC document — where `0xE8` is the Earlier **volume fade** — and its earliest-tempo scan also
  kept the FIRST track at a same-tick tie instead of the driver's last writer. Both fixed (the report
  now uses the N-SPC tempo law; same-tick tie = later track, matching the Player and the hardware).
* **ActRaiser SFX**: `$E7` is SFX-gated (see §9.5) — the stream's 126.95 BPM is never applied on
  hardware. The effect engine runs on its own tick, MEASURED live in gameplay at **7.96 ms/unit ≈
  157.04 BPM**; the app plays there, the bridge counts the suppressed source tempo events, and **the
  Sound Effect's Song Info card shows the played 157.04 BPM** (the user's "why don't SFX show tempos?" — the
  old card read no tempo at all for any SFX, because the facts fill only understood AKAO `0xE8`; it
  now reads the N-SPC law and, for this route, the fixed SFX rate the transport uses). **SMW SFX**: the
  streams carry no tempo; the driver's `$38` is now stated in the synthetic song → 136.72 BPM (was the
  120 BPM transport default), and the card shows it.
* **Open**: the effect `.spc` now boots (header execution state written; `ninspc_actr_sfx` pins it),
  and the SFX step is the MEASURED live-gameplay 7.96 ms, not the old timer arithmetic. The music tempo law is
  hardware-verified separately.

### 9.8.6 Vibrato and tremolo: the measured LFO law

Audited against three headless Mesen captures (full S-DSP register file per frame). The measured law:
an 8-bit phase accumulator adds `rate` per driver tick (f = rate × ticks/s / 256); the triangle index
is `(phase<<2)` with the bit-6 inversion and sign from bit 7; the offset is
`±(depth*index)>>8` units of the driver pitch word, 256 units = 1 semitone, so **peak-to-peak =
0.778 × depth cents** (constant in cents across octaves); the delay is in ticks from each key-on and
the phase restarts every note; `$F0` is a per-note **fade-IN** over its operand, not a fade-to-target.

| fixture | hardware (Mesen) | app after fix | old app |
|---|---|---|---|
| ActRaiser "04 Fillmoa" `$E3 20 30 100` | 5.464 Hz, p-p 75.6 cents, delay 20 ticks | 5.474 Hz, 77.4 c, 20.2 ticks, triangle corr 0.996 | ~0.6 Hz FF7 grid, asymmetric |
| SMW "02 Title" `$DE 35 17-19 64` | 8.586/7.51 Hz, 46.4 c, delay 35 | 8.152 Hz, 48.9 c, 35.3, corr 0.995 | inert |
| ActRaiser "13 Satan" `$E3 36 13 120` + `$F0 60` | 5.464 Hz, 93.1 c, fade 0→full over 60 ticks | matches law, fade rendered | fade dropped |

Fixed in three layers: the bridge (`$E3`→`0xB4 {delay, rate, shape 16}` + `0xB5`, `$EB` likewise,
`$F0`→`0xDD` fade; the old emission was hardcoded delay 9 + FF7 shape), the Player (a shape-16 S-DSP
LFO renderer + a `SdspVibratoFade` cue, unreachable for every other driver so FF7/FF8/FF9/FFX/FF4-6
are untouched), and `ui/playback.cpp` (the S-DSP-hardware predicate). `tests/ninspc_vibrato_audit.cpp`
measures the app's render against the law and the three hardware numbers and asserts the bridge's
(delay, rate, depth) multiset equals the source commands. Named approximations: tremolo amplitude
still uses FF7's depth/128 swing (its rate and triangle are the driver's; the S-DSP volume law was not
measurable at 60 Hz), the fade's terminal integer step, and a tempo change inside one armed note.

### 9.8.7 SMW and Super Mario All-Stars: see §9.2 and the numbers here

* **SMW "Wrong samples everywhere"**: the DIR+BRR now match the fixtures byte-for-byte (20 entries /
  28,440 bytes) and the bank yields 134 articulations / 252,240 sample bytes (was 13 rows / 768 B).
  Root causes: contiguous copy shifted every BRR `$58` early; instrument table read from `$12C7`
  instead of the resident block at `$5F46`.
* **SMW "sequences repeating themselves"**: the upload-batch defect in §9.2 — 14 of 36 songs from the
  wrong batch, some 3-370x too long. Now 36/36 parity; the remaining question is the SONG LOOP LENGTH
  on hardware (an 80 s actr-trace shows a real 38.6 s structural period and no restart; a ≥180 s
  capture is the one named follow-up before claiming that item closed end-to-end).
* **Super Mario All-Stars "not even loading or working"**: new reader `ninspc_smas_rom.h/.cpp` probes
  the cartridge BY CONTENT (no injected anchor bytes): driver blocks ARAM `$0500`/`0x340` and
  `$0840`/`0x1DC0`, instrument table `$3D00`/`0x9C` (the driver's own `$E0`-handler load resolves it),
  DIR+BRR chain `$3C00`/`$4000`, five song upload blocks landing at `$C000` (tags `$C004/$E1AC/$CC3F/
  $C224/$C0CF`, lengths `0x47E/0x3761/0x2CCE/0x346D/0x1CF6`), song area `$C000-$F7FF`. The shell
  probes it after SMW, lists **95 songs** (3 front-end, 24 SMB1, 2 Lost Levels, 16 SMB2, 50 SMB3) with
  driver id `smas`, and opens a row through the ordinary snapshot path (`buildNinSpcSmasRomSpc` +
  `decodeNinSpcSpc`, with the SMAS profile). Measured: **92/95 assemble and decode with notes, 92/92
  equal their rip's decode** (notes/tracks/endTick/playlist items). The 3 named refusals (rips 114/336
  "Time Up Warning", 329 "Chamber Open") hold a section cursor that does not point at a playlist, so
  the decoder meets `$FF` outside the driver's 27-command table — the gate asserts the RIP itself
  refuses with the same reason, so the cause is the capture, not the assembly; a locator improvement
  could open them (named follow-up). Four further rips are excluded by name (cursor `$0000` = no song
  playing: Nintendo logo, two intro chatters, Screen Down). All-Stars SOUND EFFECTS are not read this
  round (named limit: no effect table decoded).

### 9.8.8 Verification of this round

* Gates (all green in `build-ui`): `ninspc_spc` (verbatim round trip, re-encode 662/662),
  `ninspc_cart`, `ninspc_actr_rom`, `ninspc_actr_sfx`, `ninspc_smw_sfx`, `ninspc_decode_audit`
  (0 failures), `ninspc_convert_audit` (28 checks: staccato/echo/pitch/SFX-tempo/loop),
  `ninspc_lanes_audit` (117 documents: lane/tab sets, echo values against the EON history, markers),
  `ninspc_smw_rom_audit` (36/36 parity, DIR+BRR byte-identical, 92/95 All-Stars + 92/92 parity,
  negatives refused by name), `ninspc_vibrato_audit` (measured law vs three Mesen numbers), and
  `effect_nodes` 221/221 (the non-N-SPC effect vocabularies are byte-identical).
* The app was verified on the shipping binary `build-ui/ui/akseq-qt.exe` (the canonical link was free
  this round) and on `dist/8Cetra/8Cetra.exe` after packaging: SMW Title 662 notes/4968 ticks at
  146.48 BPM, ActRaiser Opening 1208 notes with the Song Info echo card reading `EDL 2 x 16 ms = 32 ms,
  EFB -90, EVOL 48, EON $7F (1..7), FIR flat`, ActRaiser SFX at 157.04 BPM, SMW SFX at 136.72 BPM,
  All-Stars listing 95 songs and opening `Title` (177 notes, driver `smas`). Screenshots were looked
  at, not just captured (Song Info cards, effect rack tabs/lanes, SFX Volume tab, All-Stars list).
* **The user's post-package reports, measured (the second pass after the first package):**
  * *"detune in Sky Palast far too deep"* — the `$F4` tuning unit: fixed and pinned by
    `ninspc_convert_audit` [3b] (§9.8.3).
  * *"SFX speed a bit slow" / "why don't SFX show tempos?"* — the SFX-gated `$E7` and the fixed
    engine rate (§9.8.5), with the Song Info card now showing the played 157.04 BPM; the packaged
    screenshot was checked.
  * *"the drums no longer play"* — measured at the shipped Player, not by ear: `ninspc_convert_audit`
    [6] loads ActRaiser "04 Fillmoa" (1012 percussion notes) and SMW "05 Vanilla Dome" (197), checks
    every drum note reaches a bank row whose sample lies inside the bank's sample section, then
    RENDERS the drum track alone (all other tracks muted): peaks **8052/32767 (ActRaiser)** and
    **2062/32767 (SMW)** against a silent all-muted control (peak 0), zero dynamic drops. So in this
    build, songs whose sequence carries percussion DO play their drums end to end. The one song the
    user named, Sky Palast, has **no percussion in its own data** (7 active tracks, zero `$CA-$DF`
    notes, its 8th section pointer is `$0000`) — the music route has no drum hits to play there; if
    the game drums it in Sky Palast they come from game-code SFX triggers, which a `.spc`/ROM music
    route cannot reproduce (the same class as SMW's Yoshi drums). Still owed: the song the user
    hears missing drums in, if it is one that carries percussion notes.
  * *"volumes in some notes or sound effects aren't playing"* — `ninspc_convert_audit` [7] pins the
    bridge's volume law on both fixtures: the Volume cell is the product of the driver's master and
    track bytes (folded, never overwritten by the last writer), the Expression cell is the note-param
    velocity through the hardware's 16-step ladder, and **neither cell is ever zero** (0 of both
    fixtures' notes; the quietest ladder step the source asks for is $19/2 = 12/127, not silence);
    every bridged note follows a program. A specific silent note would therefore be a source value
    (a genuine `$ED`/`$E5` 0 or an envelope-mode row), so that report needs a song + track + time.
* Mesen evidence is on disk under `scratch/nspc_audit2/**` (per-frame DSP register JSONL for
  Opening (4,507 frames, plus a same-run audio capture), SMW Title (4,804 frames/79.9 s), Fillmoa,
  SMW Title LFO, Satan, and the idle-driver All-Stars effect proof). One instance at a time, headless,
  every launch through `tools/mesen_launch.ps1` with the MOTW precheck; none left running.
* **Not claimed**: music fidelity (the user's explicit "we will fix that later"); the SMW loop-length
  hardware verdict (≥180 s capture); the ActRaiser SFX rate is MEASURED live (7.96 ms/unit = 157.04 BPM, §9.5);
  `$F7` FIR-index resolution from a snapshot (captured curve kept, substitution counted); the
  per-song `$FA` percussion map (all 34 ActRaiser songs agree with the captured `$ZP5F`); tremolo
  amplitude; the 3 All-Stars `$FF` captures and All-Stars SFX; Suzuki drivers deliberately untouched
  (they are S-DSP hardware too but unmeasured — the playback predicate change names them as an open
  item rather than changing them blind).

### 9.8.9 THE USER'S INSTRUMENT/DRUM FOLLOW-UP (2026-10-25, second pass)

The reports after the first package: **ActRaiser 1 (ROM)** "drums playing a trumpet where the crash
cymbal belongs, channel 7; chipsynth SFC shows SC 11"; **ActRaiser 1 (.spc)** "the crash plays but an
octave too high"; **ActRaiser 2 (ROM and .spc)** "loud to quiet when it should be quiet to loud — you
got your volume fade ins backward"; **SMW** "Star Road's hi-hat plays the glockenspiel" and "Vanilla
Dome plays the glockenspiel too early when it should be silent"; **ActRaiser SFX still slow** (see
§9.5's derivation caveat — the measurement is now being attempted from a bootable image with the
DSP/ARAM memory seam, which is available right after a Mesen launch).

**Fixed and pinned in this pass** (`ninspc_convert_audit` [8] and [9], `ninspc_decode_audit`'s
percussion pins):

1. **The percussion base is the song's `$FA`, not the snapshot's ARAM.** The driver keeps the base in
   zp `$5F` and `$FA` writes it in music mode (`A1 $09EB: mov Y,$34; bne +3; mov $5F,A`). A snapshot
   taken mid-song already has the value (ActRaiser Opening: 5), but the ROM assembly decodes BEFORE
   the driver runs, so its `$5F` is 0 — every drum slot then resolved to `slot + 0 + $11FF`, i.e. onto
   the MELODIC instrument rows: the trumpet on the drum channel. The decoder now takes the FIRST `$FA`
   in the stream as the base for the slot maps (snapshot ARAM remains the fallback when the stream's
   `$FA` predates the capture; a mid-stream change is counted in diagnostics). Measured: Opening ROM
   base 5 == snapshot base 5; slot `$CA` → instrument row **17**, `$CB` → row **18**, in both routes.
2. **The percussion pitch class is the driver's 0x24, not 60+slot.** The percussion note path sets
   `Y=$A4` and computes `(Y & $7F) + $50 + $02F0+X` = the 0x24 (36) class plus transposes; the slot only
   selects the instrument. VGMTrans's note index is 36+slot on Earlier and 48+slot on Standard (which
   adds the 12-slot BGM base). The decode and the bank's drum-row natural keys now use that law
   (Standard 48+slot, Earlier 36+slot); the old 60+slot played every Standard drum **12 semitones
   sharp** — the user's "crash an octave too high" on the .spc route.
3. **`$EE`/`$E6` volume fades ramp the VOLUME cell from its current value.** `$EE FF 8C` on ActRaiser 2
   "02 Overworld" track 1 is length 255, target `$8C/2` = 70, and the channel volume is 50 (`$ED 32`):
   the hardware fades quiet → loud. The old bridge wrote the target into the EXPRESSION cell, whose
   current value is 127, and the Player ramped 127 → 30: loud → quiet. Both fades are now deferred
   ramps of the driver's master×channel product inserted in tick order: measured 64 steps, folded
   volume **22 → 60 rising** on that track, with zero expression-cell fades left in the song.

4. **The Earlier dialect's drums are a SEPARATE 6-BYTE RECORD TABLE, and the driver names it in its
   code.** The user's "Star Road's hi-hat plays the glockenspiel". SMW's percussion path sets the dp
   `$14/$15` pointer to a constant and indexes 6-byte records by slot — and because the SPC700's
   `MOV dp,#imm` is encoded **imm-first** (`8F imm dp`, proven by VGMTrans's own `8f 5d f2 8f ?? f3`
   DIR-write pattern), the bytes the old disassembly misread as `MOV $A5,#$14; MOV $5F,#$15` are
   actually `MOV $14,#$A5; MOV $15,#$5F` = **pointer `$5FA5`**, exactly where the record table sits.
   The Earlier music instrument area is therefore 19 five-byte melodic rows at `$5F46` followed by
   nine six-byte drum records at `$5FA5` (contiguous, ending exactly at the upload block's end):
   `[SRCN, ADSR1, ADSR2, GAIN, pitch-high, pitch-low]`. Measured on the Star Road Mesen capture: the
   drum voice (track 4 = voice 3, the song's only percussion track) played **exactly records 1 and 2**
   — SRCN 6 with ADSR `$0E/$6A`/gain `$40` and SRCN 6 with `$8C/$E0`/gain `$70` — for slots `$D1` and
   `$D2`. The old reader resolved the slots against the MELODIC rows (row 1's glockenspiel), which is
   the wrong sample the user heard. The decoder now finds the record pointer by the content anchor
   (the pointer build above the melodic table at a whole-5-byte offset), bounds the melodic table to
   19 rows (the record bytes read at the 5-byte stride used to become invented instruments — the
   "wrong samples everywhere" class), and parses the records with the DIR entry count as validation.
   The bank maps each slot to its record's SRCN/ADSR/pitch: nine drum rows, no melodic fallback.
   **Correction (2027-01-02, docs/256):** that pass called the `$40`/`$70` gain bytes "both rate-0
   GAIN modes" and fixed only the attack-rate symptom. In the S-DSP GAIN register, **bit 7 clear is
   DIRECT gain** — bits 6..0 are a CONSTANT level `0..127`, not a rate — while bit 7 set is the
   decrease/increase family. Every SMW GAIN-mode drum record in the corpus is direct (`$00/$30/$40/$70/$7F`);
   reading `gain & 0x1F` as a rate turned `$7F/$70/$30` into ADSR decays and `$40` into a full-level
   hold. The builders now store the raw ADSR/GAIN registers (`driverAdsr1/2`, `driverGain`,
   `hasDriverGain`) and the hub uses the exact S-DSP law (`envelopeLaneFromSdspGain`). The SMW drum
   render was peak 4/32767 before the first pass, 1161 after it, and is ~545 for Vanilla Dome with
   the corrected direct levels; the single audition threshold in `ninspc_convert_audit` was lowered
   from 1000 to 300 because the old value encoded the wrong full-level loudness.
5. **Percussion pitch is the driver's own pitch-register arithmetic, not the sample's natural rate.**
   The user's "chipsynth says pitch 06A9" for the crash cymbal. The driver computes
   `P = ((pitchWord * $0217) >> 8)` (wrapped to the S-DSP's 14-bit register) and plays the drum at
   that register; the bank's drum rows used to play every drum at its natural rate (P = `$1000`).
   Measured on the Opening hardware capture: instrument row 17 (pitch word `$0330`) = **`$06A9`**,
   row 18 (`$07A8`) = `$1000` — the two drum slots' exact registers. The bank's drum rows now fold the
   scale ratio into the row's unity key (Standard: the formula above; Earlier: the record's high byte
   is the signed scale and bits 6-0 of its LOW byte are a note off `$24`, which reproduces Star Road's
   `$0EA1`/`$0C4E` pair exactly). Pinned by `ninspc_convert_audit` [11] (crash row = −15.16 semitones
   against the −15.17 hardware relation, on both the `.spc` and ROM routes) and [10] (the two hi-hat
   records are 3.00 semitones apart, matching `$0EA1` vs `$0C4E`).
6. **Echo on the ROM route: no defect found in the engine, and the report line that said otherwise is
   a source-scan artifact.** The user's "echoes not playing when ROMs are loaded". `ninspc_convert_audit`
   [2] now runs the Player on BOTH routes and requires the echo unit's own processed/audible counters:
   the `.spc` fixture route and the ROM-assembled route both report
   `snesEcho[present,enabled,steps=74280,audible=65113,volume=48]` — byte-identical effect state. The
   ROM report's "reverb cues (per track): none — every channel stays dry" counts `$C2` events in the
   *source* stream, which for N-SPC is `$F5` instead; it is not the Player's echo. (The `$F5 $7F $30
   $30` and `$F7` events, the DSP block bytes, and the bridge's per-voice sends are equal on both
   routes.) Anyone still hearing dry ROM playback should check the binary: the packaged build predates
   this round's N-SPC fixes.

7. **The SONG LIST PREVIEW played the PlayStation defaults for N-SPC rows.** The user's "can we
   please get the echo playing in the song list preview". `previewSpcBytesCore` built its sandbox
   `PlayerOptions` with only rate/bank/image/loop + the *target's* channel allocation: it never applied
   the source's S-DSP law, and the preview target predicate asked `akaoVersionFamily == Snes`, whose
   answer for the N-SPC writers is None. So an ActRaiser row auditioned with `snesEchoFromModel =
   false`, `pitchRange ExtendSamples` and `hardwareVoices 0`, while opening the same snapshot played its
   echo. The preview now calls `applyPreviewOutputTarget(..., sourceIsSnesNative=true)` followed by the
   SAME `applySourcePitchPolicy` the open path uses, and the target predicate counts `NinSpcSpc700` as
   the S-DSP it physically is. Measured by `--selftest-songlist-preview`: the ActRaiser 1 and 2 rows now
   report `snesEcho[present,enabled,steps=63977,audible=54810,volume=48]` (audible > 0; before the fix
   the summary read `snesEcho[absent]`), and an SMW row carries `snesEcho[present,...]` (disabled in
   that capture until its stream turns it on). The selftest FAILs when the echo is absent, so this is
   falsifiable.
8. **A SONG LIST EFFECT ROW previewed at the stream tempo the hardware ignores.** The user's "sound
   effects playing at the correct speed". The open path sets the bridge's `fixedTempoPeriod` for a
   standalone Quintet effect (`ninSpcSfxFixedTempoPeriod()`), but the preview path did not, so an effect
   row auditioned at the composer default `$E7 34` = 126.95 BPM while opening it played the driver's
   SFX tick (MEASURED live 7.96 ms = 157.04 BPM). `previewSpcBytesCore` now takes a `standaloneSfx` flag (passed by both cartridge
   preview call sites) and sets the same bridge option; `--selftest-songlist-preview` builds a real
   ActRaiser effect image and pins the sandbox Player's own tempo: **bpm = 145.349 against expected
   145.349** (a missing option reads 126.95 and fails the check).
9. **Bootable oracle images (the user's "why aren't you extracting them to SPC and using Mesen").**
   Every emitted oracle `.spc` was silent because the container header left PC/A/X/Y/PSW/SP zero and a
   player resumes at PC 0. The header layout is measured from the fixtures (`0x25/0x26` = PC, `0x27` =
   A, `0x28` = X, `0x29` = Y, `0x2A` = PSW, `0x2B` = SP; `0x24` = constant `$1E`; `ActRaiser 01
   Opening.spc` PC `$045A`/SP `$CF`, every `FF4SNES` rip PC `$10ED`/SP `$CD`): the ActRaiser effect
   builder now boots the driver at its own reset entry `$0400` with SP `$CF`, and `ninspc_actr_sfx`
   PINS that (PC 0 fails the gate). The hardware SFX-tick capture from this image is the remaining
   measurement, and its TWO measured obstacles are now recorded rather than guessed (2026-10-25
   follow-up, first round that tried):
   * the `mesen-mcp` fork's `--testRunner` does not reliably hold a SYNTHETIC `.spc`: a fixture-shaped
     hybrid (a real Opening snapshot whose ARAM/DSP are overwritten with the assembled effect image,
     booting at `$0400`) DID boot the driver on one read (`zp $53 = $10`, `$43 = $40`,
     `$2E00 = 00 FF F4 B8 03 D2`), but the same instance's later reads and every launch of the
     header-only synthetic file came up in the fork's idle/last-ROM SPC state (`zp = $FF`, a constant
     KON=11, pitch 8121) — i.e. the file was never actually loaded;
   * **debugger writes to the SPC freeze it in this fork**: `write_memory` (memory type 1) returns
     `ok:true` with `value:-1`, and every subsequent read is `$FF` with the DSP register file
     collapsed. That makes both trigger routes impossible without an emulator change: a CPUIO write
     (`$2140-$2143`, memory type 0/5/17 all refused) and a direct injection of the driver's own
     "channel started" state (`$D4+X` pointer + `$70+X` counter).
   A self-starting hybrid was built instead (driver-init patch: zero-page clear ends at `$E0` so the
   baked `$D4+X` pointer survives, `$80` seeded with `mov $80,#$01`, music tempo byte zeroed, stream
   pointer `$2450`) and is on disk at `scratch/nspc_audit2/diag/actr_sfx01_play.spc`, but its
   launches were the idle state above. The remaining measurement therefore needs either a real
   `.spc` captured while the cartridge plays an effect (a snapshot the fork DOES load: its `zp`
   durations `$70+X` then count the SFX ticks), or a fix to the fork's SPC load/write path.

**ActRaiser SFX tempo — MEASURED (twice) and applied.** The duration unit is ONE SFX tick: the tick
handler decrements the counter at `A1 $0EB2: dec $70+X / bne` and reads the stream's next byte only
when it hits zero, so the hardware pacing IS the SFX-tick rate. (1) The tick is a carry of the
accumulator at dp `$43`, readable from a music snapshot without triggering an effect: sampling
`$43`/`$51` in a headless Mesen capture of "01 Opening.spc" over 21.931 emulated seconds gives
`$43` = 2550 wraps = 116.28 Hz = 8.60 ms/unit (145.35 BPM), with `$51` at 95.48 Hz = 10.473 ms
against the known 10.449 ms music tick (0.2 % cross-check). (2) The user then played ActRaiser while
a read-only capture recorded the driver's own duration counters (dp `$80`/`$82`) and the frame clock:
170 s of gameplay, 597 trusted effect events across 5 identifiable effects, giving a median **7.96
ms/unit = 157.04 BPM** — the value the app now uses (period **33,764**); a typical observed spread is
7.5–8.5 ms because the hardware tick scales with the current song's tempo byte (SFX accumulator adds
`$40` per timer delta, music adds the tempo byte) and with CPU load. The app's SFX card and the bridge
tally state the played 157.04 BPM, and `ninspc_convert_audit` pins 157.04 ± 0.3 BPM. The bootable
effect image remains on disk (`actr_sfx01_oracle.spc`, header PC `$0400`/SP `$CF`, pinned by
`ninspc_actr_sfx`), and the Mesen fork's limits found while trying to play it (synthetic `.spc` files
fall back to an idle state; debugger writes to SPC RAM freeze the emulated SPC) are recorded in §9.8.9
item 9 — the live capture above watched the real cartridge instead.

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
