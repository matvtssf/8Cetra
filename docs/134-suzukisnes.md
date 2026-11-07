# 134 — SuzukiSnes: Seiken Densetsu 3 and Super Mario RPG `.spc` input

Round date: 2026-10-23. Status: **Phase B implemented** (this round); the native `sd3`/`smrpg` writers now
register and export verbatim-first through the same contract (docs/133 §5.1); the full edited-song re-encoder
remains the follow-up. Format authority: VGMTrans
`formats/SuzukiSnes/` (zlib), cited per claim; every detection pattern and address below was
replayed against the two corpora before it shipped.

## 1. Why

Square's own SPC700 engine — VGMTrans classifies it `SuzukiSnes` and separates it from the AKAO
SNES V1–V5 family this app already reads. Its two fixture sets (`SD3SNES/` 79 files,
`SMRPGSNES/` 103 files) were refused by every existing reader: the FF5 probe's image test, the
SD2 vcmd table, the N-SPC section-pointer loop all fail on this driver. docs/133 §6 listed it
as "refused by name"; this round makes it readable, under the same architecture ruling as
docs/132 §1: **the import lands with its own bytes** (`SourceDriver::SuzukiSnes`), and the
playback bridge is the only reinterpretation.

## 2. Detection and driver profile (measured over both corpora, 2026-10-23)

### 2.1 The discriminator: one song-load pattern, then the BL/SMR vcmd table

The probe replays VGMTrans's `SuzukiSnesScanner.cpp` patterns verbatim (`ptnLoadSongSD3`,
`ptnLoadSongBL`, `ptnExecVCmdBL`, `ptnLoadDIR`, `ptnLoadInstr`, masks included):

1. **`ptnLoadSongSD3`** (Scanner:28-39) hits → version `Sd3`, sequence header = LE16 @ hit+16
   — **79/79 SD3 at `$038B`, header `$2000`**, 0/103 SMRPG.
2. Else **`ptnLoadSongBL`** (Scanner:55-66) hits → header = LE16 @ hit+17 — **103/103 SMRPG at
   `$038B`, header `$2000`**. The BL/SMR discriminator (Scanner:176-190): the dispatcher's vcmd
   length table = LE16 @ `ptnExecVCmdBL+6`, and **`byte[table + 56] == 4` → `Smr`** (the `$FC`
   operand width: SMR's `EVENT_UNKNOWN3` is 4 bytes; BL's `$FC` is octave-up, 1). Measured:
   SMRPG's dispatcher at `$1010`, table `$17B9`, byte `$17BF` == 4 — 103/103.
3. **BL without that discriminator → refused BY NAME.** Bahamut Lagoon's enum value exists so
   the refusal can say the game's name; no `BLSNES/` fixture set exists in this tree, and a
   probe that answered "yes" could never be checked (docs/133 §6's rule: a refusal is the
   point, not a failure).
4. `ptnLoadDIR` (Scanner:109-114, mask `xxxx?x`): DIR page = `byte[hit+4] << 8` — **`$5E00`
   SD3 (79/79), `$4600` SMRPG (103/103)**. The decode cross-checks the live DSP `$5D` register
   and records a diagnostic on any mismatch (none in this corpus); the loader's operand wins
   because that is what the driver writes.
5. `ptnLoadInstr` (Scanner:133-148): SRCN / volume / ADSR / tuning table addresses at
   +5/+10/+18/+30.

| Fact | SD3 (79/79) | SMRPG (103/103) | Evidence |
|---|---|---|---|
| song-load pattern | `ptnLoadSongSD3` @ `$038B` | `ptnLoadSongBL` @ `$038B` | ptn match, cross corpora 0 misses |
| sequence header | `$2000` | `$2000` | LE16 @ hit+16 / hit+17 |
| dispatcher | (not needed for version) | `ptnExecVCmdBL` @ `$1010` | ptn match; `byte[table+56] == 4` |
| vcmd length table | — | `$17B9` | LE16 @ exec+6 |
| DIR page | `$5E00` | `$4600` | `byte[hit+4] << 8`, matches DSP `$5D` |
| SRCN table | `$5E80` | `$4680` | LoadInstr +5 |
| volume table | `$5F01` | `$4701` | LoadInstr +10 (stride 2, byte +0) |
| ADSR table | `$5F40` | `$4740` | LoadInstr +18 (stride 2) |
| tuning table | `$5F80` | `$4780` | LoadInstr +30 (stride 2, fine +0 / coarse +1) |

## 3. Header layouts (VGMTrans `SuzukiSnesSeq::parseHeader`, :42-106)

* **SD3**: eight LE16 track pointers at the sequence header (`$2000..$200F`), then the drum-kit
  block at header+16.
* **BL/SMR**: the drum-kit block FIRST at the header, then the eight pointers immediately after
  the kit's terminator.
* Kit entry: 5 bytes `[noteIndex, baseInstr, unityKey, volume, pan]` while the first byte is
  `< 0x80`; a byte `>= 0x80` terminates (`$FF` on every SD3 fixture — **this corpus's SD3 kits
  are EMPTY**, handled as zero entries, measured: `101 Not Awaken` builds 0 kit rows).
* A null pointer is an inactive track (VGMTrans creates no track for it); the model still
  carries all eight slots, empty.

## 4. Command table (`SuzukiSnesSeq::loadEventMap`, :112-207; widths from its handlers)

[M] = measured behaviour of this corpus/round; [C] = coded in VGMTrans, not corpus-proven.
Source-byte landing: `Event::opcode` IS the byte below.

| Byte | Mnemonic | Operands | Notes |
|---|---|---|---|
| `00-C3` | Note / Tie / Rest | 1 if `op/14 == 13` else 0 | [M] `durIndex = op/14`, `noteIndex = op%14`; table `NOTE_DUR_TABLE` (:15-18); explicit byte +1 on SD3 (:304-308); noteIndex 12 = rest, 13 = tie |
| `C4/C5/C6` | OctaveUp/Down/Set | 0/0/1 | [M] folded into later note keys at decode |
| `C7` | Nop | 0 | |
| `C8-CB/CC` | NoiseFreq/NoiseOn/NoiseOff/PitchModOn/PitchModOff | 1/0/0/0/0 | [C] |
| `CD/CE` | JumpSfxLo/Hi | 1 | [C] consume 1 byte, **STOP the track**, diagnostic |
| `CF` | Tuning | 1 | [M] int8 × 6.25 cents (:421-425) |
| `D0` | End | 0 | closes a D7 point's one pass when set (:427-438) |
| `D1` | Tempo | 1 | [M] BPM = 10000/tempo (:209-216); 0 invalid |
| `D2/D3` | **SD3**: LoopStart (dup) / **SMR**: Timer1Freq, Timer1FreqRel | 1 | [C] loadEventMap :131-138 |
| `D4/D5/D6/D7` | LoopStart/LoopEnd/LoopBreak/LoopPoint | 1/0/0/0 | [M] §5 |
| `D8, D9-DC` | AdsrDefault, AdsrAr/Dr/Sl/Sr | 0/1/1/1/1 | [C] dropped with a tally (bank row's envelope stands) |
| `DD` | DurationRate | 1 | [C] VGMTrans reads it and does not apply it (:572-578); we land it and tally |
| `DE` | ProgChange | 1 | [M] |
| `DF` | NoiseFreqRel | 1 | [C] |
| `E0` | **SD3**: Volume / **SMR**: unknown1 | 1 | loadEventMap :151-156 |
| `E1` | **UNMAPPED** | 0 | [C] absent from the map (:157) → VGMTrans default stops the track; we STOP + a diagnostic naming `$E1` |
| `E2/E3/E4` | Volume/VolumeRel/VolumeFade | 1/1/2 | [M] |
| `E5/E6` | Portamento/PortamentoToggle | 2/0 | [C] |
| `E7/E8` | Pan/PanFade | 1/2 | [M] §7 |
| `E9/EA/EB` | PanLfoOn/Restart/Off | 2/0/0 | [C] |
| `EC/ED` | TransposeAbs/Rel | 1 | [M] int8/4 semitones (:669-683), folded at decode |
| `EE/EF` | PercOn/PercOff | 0 | [M] notes become `key = 60 + noteIndex` (KEY_BIAS, Instr.h:134) |
| `F0/F1` | VibratoOn/OnDelay | 2/3 | [C] (depth, rate[, delay]) |
| `F2` | TempoRel | 1 | [M] += int8, uint8 wrap (:447-455) |
| `F3` | VibratoOff | 0 | |
| `F4/F5` | TremoloOn/OnDelay | 2/3 | [C] |
| `F6` | **SD3**: OctaveUp (dup) / **SMR**: unknown1 | 0 / 1 | loadEventMap :178-183 |
| `F7-F9` | TremoloOff/SlurOn/SlurOff | 0 | [C] |
| `FA/FB` | EchoOn/EchoOff | 0 | [C] operand-less; enable flag only (§7) |
| `FC-FE-FF` | **SD3**: CallSfxLo(+1, STOP)/CallSfxHi(+1, STOP)/OctaveUp/OctaveUp; **SMR**: unknown3(+3, STOP)/OctaveUp/unknown0/OctaveUp; **BL**: OctaveUp/OctaveUp/unknown0/unknown0 | — | loadEventMap :189-206; all SFX/unknown land, are tallied, and stop where the spec says |

## 5. The walk (VGMTrans `SuzukiSnesSeq::readEvent`, :237-773)

PPQN 48, 8 tracks, velocity 100, octave start 6, `spcTempo 0x81`, loop depth 10, `KEY_BIAS 60`.

* **Loops are UNROLLED**: `D4`'s body is walked `min(count, 64)` times (`count 0 → 256`), the
  octave restored per repeat (`loopOctave`, :487/506); the cap is counted in the diagnostics
  when it fires. `D6` skips to after the matching `D5` **on the final pass only** (:515-527 —
  the reference jumps only when its counter reads 0); the matching `D5` is found at `D4` time
  by a dry walk with the same operand-width law, because the reference reads a stale
  `loopEnd` there for a single-pass loop (undefined behaviour we do not clone).
* **D7** records the infinite point; the first `D0` after it sets `loopsForever` +
  `loopAddress`/`loopTick` (the point) and takes **one** pass (:427-438, VGMTrans's
  `numSequenceLoops`-limited `addLoopForever`), then the second `D0` ends the track.
* Transpose `EC/ED`: int8/4, folded into subsequent note keys; percussion notes are never
  transposed (the reference subtracts transpose and its player adds it back — net 0).
* Notes: pitched `key = octave*12 + noteIndex + transpose` clamped 0..191; duration = the table
  value (or the explicit byte, SD3 +1); ties/rests carry their span as the delta.

## 6. Instruments and drum kits (VGMTrans `SuzukiSnesInstr.cpp`)

Melodic program `0..0x7F`: `srcn = SRCNTable[p]`; the tables are indexed by **SRCN**:
volume byte @ `volTable + 2*srcn`, ADSR1/2 @ `adsrTable + 2*srcn`, **fine @ `tuning + 2*srcn`,
coarse (int8) @ `+1`** — Instr.cpp:263-269's order (§12 records the scanner-comment
disagreement). Region law: `fineTune = fine/256 × 100` cents, `unityKey = 69 - coarse`.
A program is `valid` when srcn < `$40`, the DIR start is sane, the ADSR word ≠ 0 and the tuning
word ≠ `$FFFF`; the reference **stops the whole loop** at the first ADSR word of 0
(Instr.cpp:73-75), this build refuses each entry individually (order-independent; recorded).

Drum-kit row (Instr.cpp:293-328): key = `60 + noteIndex`, `unity = (69 - coarse + 60) -
entryUnityKey + noteIndex` (coarse from the BASE instrument's sample), `volume = entryVolume /
256`, pan only when `entryPan < 0x80`.

**The bank** (`buildSuzukiSpcBankForImport`, cloned from the N-SPC builder) appends one row per
valid program then one row per kit entry, with the transcode's stored-rate shift folded into
unity/fine exactly as docs/132 §2.5 does, GAIN-mode rows (ADSR1 bit 7 clear — the second byte
is then the GAIN register) through the same measured GAIN→ADSR mapping the N-SPC builder uses.
`SuzukiBankMaps{programMap, kitRow}` records the rows **actually appended**; the bridge reads
those, never the decode's assumption. One deviation, stated rather than silent: **the kit
entry's volume byte has nowhere to live** — `AkaoArticulation` has `percussionPan` (used) but
no per-row volume field — so volumes are not applied and the bank's `detail` says so.

## 7. Bridge contract (`suzuki_to_akao.h`, cloned from `ninspc_to_akao`)

The document is never converted; `playback_.setSuzukiBridge` options re-bridge at every load.
Volume/pan/tempo/LFO shapes are the N-SPC bridge's so the two cannot disagree; unmapped
commands `tally.bump`, nothing silent.

| Source | Target | Notes |
|---|---|---|
| Note/Tie/Rest | note split + gap rest | same `ff6SplitNoteLength` path as N-SPC |
| Percussion note | `0xA1 {kitRow[key-60]}` + note | −1 row → counted, previous program kept |
| `DE` | `0xA1 {programMap[p]}` | unmapped → tally |
| `E0/E2/E3` volume | `0xA3 {(v/2) & 0x7F}` | VGMTrans volume/2 law, cloned |
| `E4` | `0xA9` at target | tally |
| `E7` pan | `0xAA {byte & 0x7F}` | the driver's 0..127 balance lands directly; VGMTrans applies `>>1` (marked TODO :636) while passing kit pan RAW (:323) — we follow the kit-side raw reading for both (§12) |
| `D1/F2` tempo | `0xE8 period`, `period = (10000/tempo) / kBpmPerPeriod` | `suzukiTempoPeriodFor`; tempo 0 → dropped + tally |
| `CF` | `0xD8 {round(cents × 128/1200)}` | the player's 0xD8 is signed ±11.9 semitones (player.cpp:947-967) so all ±800 cents fit; rounding ≤ 4.7 cents, tallied |
| `F0/F1/F3/F4/F5/F7` | `0xB4/0xB5/0xB6`, `0xB8/0xB9/0xBA` | identity rate/depth; delays dropped + tallied (law unmeasured) |
| `FA/FB` | `0xC2/0xC3` + echo enable flag | captured EON/EDL/EVOL/FIR stay; one tally line |
| `D0` | `0xA0` | a track stopped by SFX/`$E1` gets the target's own End |
| octave/transpose/perc state | — | folded into landed note keys at decode; one standing tally line |
| `D2-D7` markers | — | loops unrolled; the D7 pair travels as `loopStartTick/loopEndTick` → `0xC8/0xC9` |
| noise, ADSR fields, `DD`, portamento, pan LFO, slur, timer, `E1`/unknown bytes | — | each named in the tally with its mnemonic and byte |

## 8. Corpus results (ctest `suzuki_spc`, 572 checks, 0 failures)

* **SD3: 79/79 decode with notes — 215,679 notes total, 0 no-song snapshots.** Header/DIR
  assertions hold file by file (`$2000`/`$5E00`).
* **SMRPG: 103/103 decode with notes — 194,588 notes total, 0 no-song snapshots**
  (`$2000`/`$4600`).
* No cross-misprobe: 0 SD3 files answer `Smr`, 0 SMRPG files answer `Sd3`, and the FF5 control
  corpus answers "not Suzuki" in every file.
* Corrupted ARAM (the 29-byte song-load pattern zeroed) refuses with an error naming
  **Suzuki** — never a plausible score.
* Worked examples through `akseq-qt --spc`: `SD3SNES/101 Not Awaken.spc` → `spc-tracks: 8`,
  notes on tracks 0–7, bank `9 melodic rows of 10 valid programs + 0 kit rows` (the empty SD3
  kit), `target=sd3 source=sd3`, mapping PASS. `SMRPGSNES/101 Happy Adventure, Delightful
  Adventure.spc` → `spc-tracks: 8`, track 0 `notes=704 ties=24 rests=332`, bank `26 + 12 kit
  rows`, 60,592 bytes SPU-ADPCM, `target=smrpg source=smrpg`. FF5 regression:
  `101 Ahead on our Way.spc` still `notes=80` on track 0.
* Both bridges convert (one SD3 + one SMRPG) to non-empty AKAO sequences with banks built;
  `outputTargetForSource("sd3") == "sd3"`, `("smrpg") == "smrpg"` through the pending stubs
  (docs/133 §4's "never ff7" rule).

## 9. Integration

* `SourceDriver::SuzukiSnes = 3` (`akao_seq.h`); no exhaustive switch over that enum exists
  (`/we4062` clean, core builds at `W4` with it on).
* `openSpcBytes`: the Suzuki probe block sits **after the N-SPC block and before the SD2
  block**; a snapshot carrying this driver never falls through, and Bahamut is refused by name
  in the same block.
* `openSuzukiSpc` (shell.cpp) clones `openNinSpcSpc`: decode → bank (`SuzukiBankMaps` into
  session members) → `driverId_ = "sd3"/"smrpg"` → `applyOutputTarget` (same-id rule) →
  bridge options → `playback_.setSuzukiBridge` → load. `playback.cpp` mirrors the N-SPC
  bridge block; each bridge only fires for its own `SourceDriver`, so neither can convert the
  other family's song.
* Target policy: the `sd3`/`smrpg` catalogue rows and pending output stubs were already in
  (1257c10); exports through them report the native writer as pending rather than falling back
  to ff7.

## 10. Phase C — the native `sd3` / `smrpg` output writers (follow-up)

Same contract as `ff4`/`ff5`/`ff6`/`ct`: a user-supplied base `.spc` per game, an encoder that
writes the source-byte model back — the eight-pointer-then-kits (SD3) / kits-then-pointers
(SMRPG) header, the four tables at their probed addresses, the kit block verbatim (including
the empty-SD3 `$FF` terminator), the versioned `FC..FF`/`D2/D3`/`E0`/`F6` command bytes, the
loop unroll reversed into `D4/D5` counted loops where the count survived, and the tempo/echo
state. When a writer registers under the same id, first registration wins and the stub goes
unused; the default-target test stays.

## 11. Out of scope, refused by name

Bahamut Lagoon (BL, this round), every other Suzuki-adjacent engine, the AKAO SNES V1–V5
families (their own readers), N-SPC (docs/132), the hub/`.8CT` work, GUI emulators.

## 12. Open questions

* [?] **SMR vs BL identity.** The corpus proves `byte[table+56] == 4` for all 103 SMRPG files;
  no BL file exists to prove the negative side (a BL file would read 1 there). The refusal
  names Bahamut whenever the discriminator is absent or unreadable — correct for BL, and would
  also name Bahamut for a hypothetical SMR variant whose table is corrupt (acceptable: it is a
  refusal, not a misdecode).
* [?] **Empty SD3 kits.** All 79 SD3 fixtures terminate the kit block at its first byte
  (`$FF`). Either the game's kit lives elsewhere (a per-song pointer we have not found) or SD3
  percussion runs through another path; percussion-mode notes on such songs map to no kit row
  and are counted. SMRPG's 0–12 entries exercise the full kit path.
* [?] **Report-only effects.** `DD DurationRate` (VGMTrans does not apply it either), noise,
  ADSR field commands, portamento, pan LFO, slur and the timer-frequency pair are landed and
  tallied but not played — the target vocabulary's nearest equivalents are a Phase C/C-follow-up
  question, and each drop is named in the bridge tally.
* [?] **The tuning-byte-order contradiction.** The scanner's comment block calls `$5F80`
  "coarse tuning" and `$5F81` "fine tuning" (Scanner.cpp:129-132), while
  `SuzukiSnesInstr.cpp:263-269` reads `fine = byte(+0)`, `coarse = int8(byte(+1))`. **This
  build follows Instr.cpp** (fine @ +0, coarse @ +1 — the code that actually built VGMTrans's
  regions), and records the comment's disagreement here; the corpus cannot separate the two
  readings without listening against hardware.
* [?] **Pan scale.** Sequence pan is `byte >> 1` in VGMTrans (marked "TODO: correct midi pan
  value", :636) but the kit pan is passed raw (:323). The bridge lands `byte & 0x7F` for both
  (the model's 0..127 balance); if listening shows sequence pans biased, the split reading is
  the place to look.
* [?] **Kit entry volumes** (§6) await a per-row volume field on `AkaoArticulation` (or a
  per-note expression ride in the bridge); they are named in the bank detail, never silent.

## 13. The cartridge route and the Sound Effects tab (2026-10-24)

The user's request: scan SD3/SMRPG from their Super Nintendo ROMs like FF4/5/6/CT, and
include the sound effects tab. Both shipped through `snescart_rom.{h,cpp}` (committed
`edfb4c7`; the `ui/shell.cpp` wiring was already in HEAD). The song route is the FF5
architecture — corpus-generated tables (`tools/make_snescart_tables.py` is the generator of
record; `sd3_cart_songs_generated.h` 79 rows, `smrpg_cart_songs_generated.h` 103 rows, each
with driver constants and a base64(zlib) blob), driver image from the ROM at synthesis
(SD3 `0x506BF`, SMRPG `0x40B0F`), embedded song/DIR/instr bytes, samples ROM-or-blob, DSP
`$5D = dirPage>>8`, **PC = 0** (synthesised provenance) — then the ONE snapshot open path.

**The resident SFX banks** (measured 2026-10-24):

| Game | Table ROM | Table ARAM | Stream delta (ROM = ARAM +) | DIR page | Census | End |
|------|-----------|------------|------------------------------|----------|--------|-----|
| SD3 | `0x52149` | `$4000` | `0x4E149` | `$5E00` | **253** ids | `$D0` |
| SMRPG | `0x42826` | `$3000` | `0x3F826` | `$4600` | **163** ids | `$D0` |

Stream widths are `SUZUKI_CMD_W` from the generator (`$C4`-indexed 60-byte arrays; the two
games differ at `F6`/`FC`), plus the note-length form `$B6..$C3` (2 bytes, `op/14 == 13`).
`buildSnescartSfxSpcFromRom` writes driver + table + every named stream + the boot
DIR/samples (per-slot ROM offsets verified at generation) + the sequence header at `$2000`
(SD3: eight LE16 track pointers then kit terminator `$FF` at `$2010`; SMRPG: kit first,
then pointers), PC = 0.

**The bank an opened effect plays (fixed 2026-10-24).** The SFX image carries no song
instrument/kit tables, so `buildSuzukiSpcBankForImport` first answered "none of the song's
instrument programs or kit entries decoded to a playable sample" — the effect opened and
decoded but previewed silent. The builder now recognises the resident-SFX shape (zero
valid programs, empty kit) and walks the boot DIR itself: one melodic row per decodable
slot, **program == slot** (the streams' `$DE` programs index the DIR directly — the same
convention the SD2/V3 slot bank documents), family default envelope `$FF/$E0`. Measured:
sd3 effect 1 banks 8 rows, smrpg 10 (the slots whose ROM slice did not verify stay empty
by design). Real songs are untouched: they have valid instruments, so the fallback never
fires.

**Batch export.** `--rom <rom> --snes-effects <dir>` writes every effect as the
synthesised cartridge `.spc` — the reference artifact itself (the game's own driver,
streams and boot samples; nothing re-encoded), each re-read through `decodeSuzukiSpc`.
Measured: SD3 253/253 and SMRPG 163/163 written, 0 failures; 14/20 files re-read as
`tracks=8 notes=0` (streams that walk and verify but carry no melodic Note events — the
manifest says so rather than claiming notes).

## 14. The input-accuracy round — the drivers' own code as the authority (2026-11-07)

The user's brief: "an entirely full audit of the suzuki input/output driver; improve the input
accuracy of the music / sound effects / instruments / drumsets". The method this round: the
drivers' own SPC700 code, disassembled from the snapshots (SD3 image = `SD3SNES/101 Not
Awaken.spc`, SMRPG = `101 Happy Adventure...`), with every ambiguous law settled in the
handler bytes first and the spcplay oracle as the audio check. `tests/suzuki_audit` (the
per-opcode corpus census) and `tests/suzuki_render_probe` (the full-path headless render)
are the round's measurement instruments. VGMTrans's readings were the STARTING hypothesis,
not the authority — several are wrong for SMRPG.

### 14.1 The dispatch machinery (measured, both images)

* **SMRPG** (dispatcher `$1010`, length table `$17B9`, handler table `$173F`; SD3 dispatcher
  `$0FEC`, handler table `$16ED`): the length table's **low 3 bits are (operand width + 1)**
  — the fetch loop pre-decrements — and the **high nibble routes to a group handler**; group 0
  is the per-opcode jump table. The width tables CONFIRM VGMTrans's operand widths on every
  decisive entry (SD3's 3 apparent mismatches are 0-operand ops). The walk was never derailing.
* The note path (SMRPG main loop `$0DD0-$0F10`): key = octave*12 + noteIndex; gate time from
  `$DD`; vibrato depth refreshed per note; the `$F6` slide; the pitch accumulator.

### 14.2 The measured laws that changed the code

| Law | Measurement | Fix |
|---|---|---|
| **The drum kit** | The runtime kit is a ZERO-PAGE table — SD3 base `$75` (loader `$0482`), SMRPG `$6A` — **4-byte entries `[program, key, volume, pan]`** indexed by note index. The header kit block is only the load-time source; every SD3 header kit is `$FF`-empty while 58/79 snapshots carry live zero-page kits. The percussion handler (SD3 `$0FA9`, SMRPG `$0FE9`) applies ALL four fields per hit. | The decode captures the ZP kit (header kit as fallback); kit entries REUSE the program's melodic row; the old VGMTrans 5-byte drum formula misread all four fields and is gone. |
| **Pan** | `$153A`'s apply: a full 0..255 byte, `$80` = center, the attenuated side linear in pan/128. SMRPG kits carry `$FA/$FF/$DA`. | Sequence pan and kit pan land as `pan >> 1` on the model's 64-center scale; the old `& 0x7f` mapped CENTER to hard left. |
| **Volume** | `$153A`: the DSP volume = instrumentVolume × trackVolume × masterVolume (three MUL stages). `$DE` loads the volume-table byte with the program. | Track volume lands RAW (the old `/2` halved everything); the instrument volume travels as the model's expression (`0xA8`) beside each program change and kit hit — the model's volume×expression product is the driver's instrument×track shape. |
| **E4 volume fade** | `$12C0`: linear fade of the TRACK volume to the target over the duration. | Lands as `0xA9` with the target pre-multiplied by the instrument volume in force (exact under the product law). |
| **ADSR commands** | `$D8` = reload the CURRENT program's ADSR from the tables (`$11C2`) — not a no-op; `$D9-$DC` patch ADSR1/2 fields in place; SMRPG `$E0` ORs its operand into ADSR2 under mask `$E0` (the sustain LEVEL). | `$D8` → the model's `0xB3 Reset ADSR`; `$D9/$DA/$DB/$DC/$E0` → the model's ADSR field cues (`0xAD/0xAE/0xAF/0xB1`) through the `kFf5*RateToFf7` laws. 2,408 dropped commands now play. |
| **DD duration rate** | `$0EB9`: gate = full length when rate 0; span-1 when 15; span×rate/16+1 otherwise. | The bridge computes the sounded length; landed, not dropped. |
| **SMRPG `$E1`, `$EA`, `$EB`** | Handler `$1036` — the same code as `$C4`: OCTAVE UP. VGMTrans's "unmapped stop" / "pan LFO restart" / "pan LFO off" are wrong for this version (SD3's `$EA/$EB` have real pan-LFO handlers `$13D1/$13DC`). | Folded into note keys on SMRPG; SD3's land as the model's `0xBC/0xBD/0xBE` cues. |
| **SMRPG `$FC`** | `$14F0` → `$15CE`/`$169C`: the ECHO CONFIG command — EDL, EFB, EVOL (scaled by global `$36`) written straight into the DSP. NOT a track stop. | Decoded as a named event; the bridge applies it to the song's echo state. The five SMRPG tracks that stopped dead at it now play to their end (+1,122 notes). |
| **SMRPG `$F6`** | The note path ($0E15): arms a slide from the PREVIOUS key into the next note. | Decoded as `SlidePrev`, tallied (86 events; the target seam is `sequence.driverPitchSlides`, not yet wired). |
| **SMRPG `$FE`** | `$1174`: jump back to the loop start (loop-repeat). 0 corpus events. | Decoded as `LoopRepeat`. |
| **F1/F5 delays** | `$1467`/`$14A0`: the third operand is the LFO DELAY counter, decremented per tick. | Lands in `0xB4`/`0xB8`'s delay operand (the model's own per-note delay) — exact — replacing the hardcoded 9. |
| **Slur `$F8/$F9`** | Legato: notes under slur do not re-attack. | A slur note at the previous key lands as a tie (exact); at a new key it re-attacks, counted. |
| **Tempo** | `$1123` + the `$0AD4` ramp: timer0 = D1 operand + a ramped offset; BPM = 10000/tempo CONFIRMED. `$D2/$D3` write `$69`, whose consumer sits outside the music player — semantics unproven, still a named drop. | Unchanged law; D2/D3 stay tallied. |
| **Pitch** | The `$1802` table is PER-SEMITONE (neighbor ratio 2^(1/12), entry 9 = `$4000`), interpolated by the 1/256-semitone fraction; `$CF` tuning = operand/16 semitones in 8.8 (6.25 cents/unit CONFIRMED via the nibble split at `$10D7`); `$EC/$ED` = int8/4 semitones in 8.8 (the `$1401` shift pair) CONFIRMED; the instrument tuning word is coarse@+1/fine@+0 CONFIRMED (the scanner comment is wrong). | Row laws unchanged (they already matched); recorded as settled. |
| **CD/CE** | `$10BB`: one-way jump into the SFX stream. | Unchanged (0 corpus events). |

### 14.3 The S-DSP echo join (the user's "I am hearing Reverb. I should be hearing echo")

The 2026-10-25 vibrato audit deliberately left `AkaoVersion::SuzukiSnes` out of
`isSdspHardware` "until their laws are measured". This round measured them: the `$FC`
handler writes EDL/ESA/EFB/EVOL directly, `$FA/$FB` write EON, the pitch handler writes the
14-bit register from the `$1802` table, and `$CB/$CC` write PMON. An sd3/smrpg TARGET now
plays the snapshot's own echo; a Suzuki SOURCE gets `WrapSnes` and the S-DSP PMON law
(ui/playback.cpp, ui/shell.cpp). sd2 was already in (an `AkaoVersion::SnesV3` row); the IT
dry-playback gate (`driverSupportsReverb`) was already in; the IT-EXPORT reverb gating is
the it-export round's own work.

### 14.4 Corpus and oracle results after the fixes

* `suzuki_spc`: 650 checks green. `suzuki_audit`: bridge drops collapse from ~5,500 named
  events to Noise/PitchMod/Portamento (279), `SlidePrev` (86) and `Timer1Freq` (244).
  SMRPG: 0 early stops (was 5), 195,710 notes (was 194,588). SD3: 0 early stops, 215,679
  notes. ctest 214/214 green (two full runs; the second after the writer's re-bridge maps
  fix, which had briefly broken the verbatim fingerprint).
* **SD3 drums: 34/79 snapshots have their kit programs' samples in ARAM and now play their
  drums** (e.g. `303 Secret of Mana`: 2 kit entries, programs `$11/$12`, SRCN `$0A/$09`).
  The other 45 point their kit programs at SRCN `$FF` with an empty DIR slot 255 — the game
  loads drum samples at hit time, so those snapshots have nothing to sound. THE ORACLE
  AGREES: spcplay's render of `101 Not Awaken` carries zero percussive transients, exactly
  like ours. A snapshot cannot play samples it does not contain.
* **spcplay A/B** (onset-envelope cross-correlation, 10 ms hops): SMRPG `101 Happy
  Adventure` = **0.878 correlation at a constant −1.37 s lead-in offset** (the oracle's
  startup delay; both files open with 0.5 s of silence and identical envelope shapes). SD3
  `303 Secret of Mana` = 0.574 at −0.51 s, percussive onset density ours 10.6/s   oracle's 12.3/s — the drums track. Absolute level differs (the oracle is ~3× louder) —
  the model's master gain is not calibrated to SNESAPU's; relative balance is the law this
  round measured.

### 14.5 Open items, named

* **Vibrato rate/depth laws**: the driver computes step = (rate+4)²/64 per tick (`$142C`
  with divisor `$0C`=32) into a phase accumulator whose wrap and depth application are not
  yet traced to an Hz figure; the bridge carries rate/depth by identity with a standing
  tally. Oracle measurement pending (the FF6 sweep-rig pattern).
* **`$E5` portamento** (232+46 events) and **`$F6` SlidePrev** (86): the target's
  `sequence.driverPitchSlides` seam is the intended landing; not wired this round.
* **`$D2/$D3` Timer1Freq** (244): writes ZP `$69`, whose reader sits outside the music
  player; semantics unproven, dropped by name.
* **Master volume** `$2F` (the third MUL in `$153A`): assumed 127; a snapshot captured
  mid-game may carry a different value.
* **45/79 SD3 snapshots cannot sound their drums** (samples not in ARAM) — a data limit,
  not a decode defect; the bank detail says so.
* **SD3's per-song kits live outside the ROM's header block** (the game uploads them); the
  cartridge route's synthesised SD3 images therefore still carry no kit — the same data
  limit by another road.

## 15. Round two — the user's named defects, measured and fixed (2026-11-07, later)

The user's list: "the echo isn't playing back for SD3 or SMRPG… converting it to Impulse
Tracker, there's only one sample outputting… even pitch bends don't work… The Sword Descends
volumes are wrong, 104 Bowser's castle has bad samples, Hello Happy Kingdom is missing drum
samples… the flute samples are bad". Every one measured this round; the first three are code
defects, fixed in 19cb102; the sample complaints are mostly the data limit §14.4 measured —
AND the user's binary was older than every fix (the dist had not been repackaged; that is
the rule-5 trap this project has a section for). The dist now ships all of it
(`8Cetra-4f9139a`).

### 15.1 The echo was read from the wrong DSP registers (the defect whole)

The Suzuki reader's clone of the N-SPC echo block read **ESA ($6D) as the delay, $6E as the
feedback and ENDX ($7C) as the volume, with the enable flag inverted**; the N-SPC original
(ninspc_spc.cpp:1528-1535) reads EDL $7D / EFB $0D / EVOL $2C / FLG bit 5 == 0. The snapshots
carry real echo on every named song (SD3 101: EDL=5 EFB=$38 EVOL=$DC EON=$FF; Sword Descends:
EDL=F EFB=$3D EVOL=$0D; every named song FLG bit 5 = 0 = ENABLED) — none of it reached
playback. Fixed to the N-SPC law.

### 15.2 The IT route passed the landed model (the single-sample defect)

`exportItModule` handed the raw landed `seq_` to the writer; the writer's
used-articulation pre-pass resolves programs through `articulationForProgram`, and the
landed Suzuki model has `$DE` ProgChange events and no `0xA1` — every note resolved to
program 0 and the module baked exactly ONE sample. Measured both routes
(tests/suzuki_it_probe): SMRPG 101 = 16 samples bridged vs 1 landed; Sword Descends = 3 vs 1.
The route now takes `exportSequence()` like every other export route (the 2026-11-05 PSF fix,
which never reached this path).

### 15.3 The pitch bends land; the pitch law itself is exact

* `$E5` portamento = (ticks, signed semitones) applied to the sounding voice from its own
  tick — the model's `0xA4` shape exactly (its own handler `$12FB` divides a 16-bit linear
  step by the duration). Lands as `0xA4` directly.
* `$F6` SlidePrev (SMRPG): the note STARTS at the previous key and ramps to its own key over
  the operand's ticks. Lands as note + `0xA4 {length, previousKey − key}` — the model's slide
  offset is FROM THE NOTE'S OWN KEY and cleared at note-on (player.cpp:1408-1429), so a
  negative operand starts the ramp at the previous key and lands on the true one.
* THE PITCH LAW VERDICT (the "flute samples are bad" hypothesis): sustained-window f0 A/B
  against the oracle's soloed channel — SMRPG `103 In the Flower Garden` track 0 vs
  spcplay `solo_channels=1`, 334 sustained windows, **median +0.7 cents**, the 0-cent bucket
  holding 32.6%. The row law (table + stored-rate shift + loop correction, composed exactly as
  the N-SPC builder does) is CORRECT; the earlier "-84 cents flat" was a median over
  transition windows. Mix-level f0 medians are not a pitch statistic on this material;
  sustained-window filtering is the instrument (tests/suzuki_render_probe now takes
  `AKSEQ_SOLO_TRACK=N`).

### 15.4 The sample complaints, separated

* **Hello Happy Kingdom**: 8 of its 12 kit entries point at real samples (SRCN $11-$15, real
  BRR at $93C3-$B9A9) and now sound through the zero-page kit path; 4 point at SRCN $FF whose
  DIR slot is empty $FF bytes — the game loads those drums at hit-time, so the snapshot
  cannot contain them (§14.4's data limit, oracle-confirmed).
* **104 Bowser's Castle / Sword Descends**: their ENTIRE kits point at SRCN $FF → DIR[255] at
  $F2ED = empty $FF bytes. Same data limit: those songs' drum samples are not in the
  snapshot. Their MELODIC banks (13 rows each) decode fully and the flute-class rows measure
  on-pitch (§15.3). With the new binary these songs' remaining audible differences should be
  re-judged by ear; the named candidates left open are the vibrato rate/depth law (§14.5) and
  the master-volume calibration.
* **Sword Descends volumes**: its `$E0` sustain-level writes also CLEAR the sustain rate (the
  handler ORs into ADSR2 under mask $E0); the bridge now emits the SR-zeroing cue beside the
  level cue. Its A/B envelope correlation is 0.889 with the oracle at a constant lead-in.

### 15.5 The tree at package time (multi-agent state, section 11h)

The departed `glm:it-export` row left UNCOMMITTED WIP in `it_write.{h,cpp}` +
`tests/it_write.cpp`; at HEAD the `it_write` gate is 501-checks green, with their WIP it
fails 5 checks (notes lost on re-import, "program 0 articulation 0"). Their WIP was set
aside (backups: `scratch/itwip-backup/`), the dist built WITHOUT it, and their files
RESTORED untouched — never guess whether another agent's work is finished. glm:fix's
song-info pane row was ACTIVE on `ui/song_panel.cpp`/`ui/shell.cpp`; those files compile
green and are in the shipped build, but remain UNCOMMITTED and theirs.
