# 133 — AKAO SNES V3-SD2: Seiken Densetsu 2 (Secret of Mana) input

Round date: 2026-10-23. Status: **Phase B implemented** (commit `1257c10`); **Phase C step 1 (verbatim-first
native `sd2` writer) landed 2026-10-24 — see §5.1**; the full edited-song sequence re-encoder remains the
follow-up. Input prompt: `scratch/sd2/akao-v3-sd2-input-prompt.md`.

## 1. Why

Seiken Densetsu 2 runs a minor variant of AKAO SNES V3 — VGMTrans classifies it
`AKAOSNES_V3_SD2` (`AkaoSnesFormat.h:31`). This app already decodes V3 for FF5, but the decoder
was FF5-specific: its probe compares the driver image at ARAM `$0200-$18FF` against a generated
FF5 copy (0 of 5888 bytes differ across the FF5 corpus), and SD2's driver differs in 5796 of
those 5888 bytes — so every SD2 snapshot was refused as "not an FF4 or FF5 sound snapshot".
The family was always right; the tables were not.

## 2. Detection and driver profile (measured over `SD2SNES/` 69 files, 2026-10-23)

The probes in this round are the repository's own (`scratch/sd2/probe_sd2_suzuki.py`,
`scratch/sd2/probe_headers.py`, `scratch/sd2/probe_sd2_instr.py`), replayed against the whole
corpus; VGMTrans is the format authority and is cited per claim.

### 2.1 The discriminator: the vcmd length table, one entry different

Both FF5 and SD2 carry the same 18-byte dispatcher signature (VGMTrans `ptnVCmdExecFF4`;
ours `kDispatchSignature`), address-masked so the three table operands come from the snapshot.
The dispatcher names the 46-entry command-length table (`$D2..$FF`), and THAT table's contents
are the discriminator:

| | FF5 | SD2 |
|---|---|---|
| table ARAM address | `$1849` | `$1484` (69/69) |
| entries 0..42 | identical | identical |
| entry 43 (`$FD`) | `0x00` | `0x01` |
| entries 44..45 | `0x00 0x00` | `0x00 0x00` |

The probe matches all 46 bytes against each documented table. A table matching NEITHER is an
unsupported V3 minor (FFMQ's table is FF5's per VGMTrans's guard; Hanjuku Hero shares FF5's
minor entirely) and is refused BY NAME.

Corroboration: the FF5 control corpus (67 readable fixtures) matches the FF5 table at `$1849`
in 67/67 and the SD2 table in 0/67; SD2 matches SD2 at `$1484` in 69/69 and FF5 in 0/69.

### 2.2 Everything else the profile moves

| Fact | FF5 | SD2 | Evidence |
|---|---|---|---|
| dispatcher | `$0588` | `$054E` | ptn match, 67/67 vs 69/69 |
| note-length table | `$192F` | `$152C` | value search; SAME 15 values (`C0 90 60 40 48 30 20 24 18 10 0C 08 06 04 03`) |
| tuning table | `$1A00` | `$1800` | load-instr operands, 69/69 |
| default ADSR | `$1A80` | `$1880` | same; 8 × `$FF/$E0` |
| per-slot ADSR | `$1AC0` | `$18C0` | same shape: 10 pairs, varying sustain rates |
| sample directory | DSP DIR `$1B` | `$19` (69/69) | snapshot's own DSP `$5D` |
| zero-page track cursors | `dp $0C` | `dp $0C`, values from `$1A19` | FF5 songs start ≥ `$1B00`; SD2's floor is `$19B0` |
| driver image constancy `$0200-$18FF` | 0 differing in all fixtures | min 8, mean 135, max 436 | SD2's per-song tables live inside the window |

Because the dispatcher locator is already address-masked and the note-length table is located
by VALUE, the shared V3 walk needed only three profile branches: the instrument-table base, the
song-region floor (`$19B0`), and the `$FC..$FF` command semantics.

### 2.3 Command-set differences (VGMTrans `AkaoSnesSeq.cpp:354-374, 1132-1139, 1484-1492`)

* `$F5/$F6/$F7` (echo volume / fade / feedback+FIR): **no-ops in the SD2 driver** (VGMTrans
  comments at `:354-356`; VGMTrans itself still applies them — we follow the DRIVER). The
  operands are still consumed (table: 1/2/2), and the converter emits no echo cue from them;
  each occurrence is tallied.
* `$FC` = LoopRestart, 0 operands: resets the innermost loop's break counter, keeps the nest
  level, falls through.
* `$FD` = IgnoreMasterVolumeByProgram, 1 operand: recorded; the master-volume exemption has no
  FF7 equivalent and is dropped with a tally.
* `$FE/$FF` = End, as on FF5. FF5 treats all of `$FC..$FF` as End; the walk and converter now
  branch on the profile at exactly those two sites.
* Tempo law, note classes (`$B4-$C2` hold / `$C3+` rest), loop opcodes `$F0/$F1/$F9/$FA`, the
  15-value duration ladder: **identical to FF5** — the VGMTrans V3 event map has no other SD2
  branch (`AkaoSnesSeq.cpp` contains exactly one `minorVersion == AKAOSNES_V3_SD2` test).

### 2.4 Sequence header and true track starts

VGMTrans's V3 header (non-FFMQ): 20 bytes at the sequence header — `[ROM base u16][8 track
pointers u16][end u16]` — relocated by `(rom - romBase) + apuBase`. That is the same
relocation header the FF5 decoder already recovers (`Ff5Song::trueTrackStarts`); the recovery
runs unchanged for SD2 and the walk starts at the true starts, not the live `dp $0C` cursors.

## 3. Corpus results (ctest `sd2_decode`)

* 68 of 69 fixtures decode (94,757 notes total). The 69th (`91 Unused Jingle 2.spc`) is a
  **no-song snapshot**: the SD2 driver is present but all eight zero-page cursors are zero —
  the same artefact the FF5 probe refuses as bogus. Correct refusal, counted, not forced.
* 8 songs carry `$F5-$F7`; 23 carry `$FC/$FD`. The walk continues past `$FC/$FD` (they are not
  End), proven by those songs decoding with full track extents.
* Worked example, `01 Fear of the Heavens.spc`: 8 tracks, 93/79/106/116/459/100/81/18 notes,
  end ticks 2688-2880; converts through the V3 converter unchanged apart from the no-op tallies.
* FF5 regression: `101 Ahead on our Way.spc` still decodes 80 notes on track 0; no FF5 control
  probes as SD2.

## 4. Integration

* `AkaoV3Profile { Ff5, Sd2 }` (`akao_snes_v3.h`): `Ff5DecodeOptions::profile` (default Ff5 —
  every existing caller unchanged), `Ff5Song::profile`, `probeSd2Spc`, `sd2DocumentedCommandLengths`,
  profile parameters on `locateFf5Tables` / `readFf5InstrumentTables`. One walk, two profiles —
  a second walk would be a second thing to keep in step (the V4/CT precedent).
* `openSpcBytes`: the SD2 probe runs after the N-SPC probe and before the FF5/FF4 pair; SD2
  takes the FF5 route with `driverId_ = "sd2"` and the profile threaded into decode + convert.
* Bank: no per-game SD2 library exists, so `snesBankForImport` gained a slot-keyed snapshot
  fallback (`buildSnesSpcSlotBankForImport`, program == DIR slot, the V3 `$EA` rule) ahead of
  the ARAM-ordered auto bank.
* Target policy: `sd2`/`sd3`/`smrpg` rows in the driver catalogue, `kSourceOutputTargets`
  entries, and **pending output stubs** so `outputTargetForSource("sd2")` answers `sd2` — the
  registry's preferred-target lookup falls back to ff7 when the preferred writer is
  UNREGISTERED, so a stub is what makes "never ff7" true before Phase C. `encode` on a stub
  reports the native writer as pending and names the explicit cross-target alternative.

## 5. Phase C — the native `sd2` output writer (follow-up)

Same contract as `ff4`/`ff5`/`ff6`/`ct`: a user-supplied base `.spc` (one SD2 driver capture),
an encoder derived from the FF5 V3 writer with SD2's deltas —
* the 46-entry length table with `$FD = 1`;
* `$F5-$F7` emitted as consumed no-ops (or omitted, with the loss ledger saying so);
* `$FC` LoopRestart / `$FD` IgnoreMasterVolumeByProgram as themselves;
* instrument tables at `$1800/$1880/$18C0`, DIR page from the base snapshot;
* zero-page song list and the 20-byte relocation header, as FF5's writer does.
Same-game round-trip first, then cross-target with a diagnostics loss ledger. When it lands,
replace the pending stub (first registration wins) and keep the default-target test.

## 5.1 Phase C, step 1: the verbatim-first writer (2026-10-24)

The `sd2` output driver is REAL now (the pending stub is replaced): `codec/snes/
sd2_suzuki_spc_encode.cpp`'s `exportSd2Spc`. Contract, the docs/132 writer's verbatim-first mode:

* the base must probe as SD2 (`probeSd2Spc`) AND re-decode with `profile = Sd2`;
* the request is fingerprinted against a fresh `decodeFf5SpcSong(Sd2)` + `convertFf5SongToFf7`
  of the base (per-event opcode/operands PLUS key and delta — the first version hashed opcodes
  only and a transposed note passed through; the gate caught it);
* equal → the base's own bytes back, ID666 song-name patched, echo registers untouched (the base
  IS the song; measured 0 bytes different outside the name on `01 Fear of the Heavens`);
* different → refused BY NAME: "the song was EDITED after import, and this family's native
  re-encoder is PENDING (Phase C follows)". The sequence-stream re-encoder (the full §5 spec:
  $FD=1 length table, $FC/$FD as themselves, $F5-$F7 policy, instrument tables at
  $1800/$1880/$18C0) remains the follow-up for edited songs.

The same contract covers `sd3`/`smrpg` through `exportSuzukiSpc` (docs/134): probe must match the
game's Suzuki version, and the fingerprint compares the BRIDGED model (`suzukiToAkao` through the
bank's own maps), since that is what an import loads. Gate: `tests/sd2_suzuki_export.cpp`
(fixture-gated on SD2SNES/SD3SNES/SMRPGSNES).

## 6. Out of scope, refused by name

V1-FF4, V2-RS1, V3-FFMQ, V3-Hanjuku Hero (indistinguishable from FF5 by bytes — VGMTrans
shares the minor; a refusal can only be by title metadata), V4-RS2/LAL/FF6/FM/RS3/GH/BS,
SuzukiSnes (docs/134), N-SPC (docs/132), the hub/`.8CT` work, GUI emulators.

## 7. Mesen 2 MCP oracle — "The Oracle" (2026-10-23, user's request)

Method: `tools/mesen_launch.ps1 -Rom "SD2SNES\37 The Oracle.spc" -TimeoutSeconds 420`
(headless `--testRunner`, MCP on 127.0.0.1:12345, no Zone.Identifier on the binary or the
snapshot, watcher self-stopped), `scratch/ff5/oracle/dsp_timeline.py` capture after a 20 s
settle (docs/48 §2), key extraction `scratch/sd2/oracle_keys.py` (the compare_keys law with
the tuning table at `$1800`), our side from `sd2_decode --dump-keys`.

What it verified:
* **The right song, the right slots.** The sounding SRCNs are exactly 32–40 — the programs
  the decoder names — confirming the V3 program==slot rule on hardware for this driver.
* **Subset agreement on 4 of 9 sounding slots** (34, 35, 39, 40: every cartridge key is in
  our decode).
* **The oracle found a real bug: SD2 never recovered its relocation header.** The first run
  rejected the header at `$1CDE`/`$1A00` on FF5-measured gates (dataStart floor `$1C00`,
  song-region floor `$1B00`, and the tier-2 init-byte whitelist, whose ten FF5 opcodes never
  saw SD2's `$EE` ADSR start). After the profile-aware fix, The Oracle recovers from its
  header at ARAM `$1A00` with all eight true starts, tier-1 (8/8 live cursors reached) —
  the [?] item §4 listed as untabulated is now measured: recovery works for SD2.

What it did not settle (measured, not hidden):
* **28 cartridge keys across 5 slots remain outside our key sets** (slots 32/33: 16+6,
  patterned near −12/−13 against ours; slots 36/37/38: 1+2+3). Candidate explanations, none
  yet discriminated: portamento/vibrato instants sample the pitch register off-grid, so a
  single-instant key rounds to a note we never wrote; the capture window spans a different
  loop phase than one decoded pass; an unmodelled octave/transpose state on those tracks.
* Widening the octave-origin band for SD2's `$02` cells (tracks 0/4/5 of The Oracle) changed
  the decode not at all — the v3 dump is byte-identical to v2 — so that hypothesis is dead
  and the band change stands only as a documented non-effect.
* The trace itself: 1920 rows / 1051 sounding / 3 KON onsets over 240 samples, srcn pitch
  sets recorded in `scratch/sd2/oracle_trace.json`.

## 8. The user's three live defects (2026-10-23) — root causes and fixes

Reported after the first landing: SD2 notes "completely off tune"; "echos playing in
Final Fantasy VII driver mode when it's supposed to have reverb"; SD2/SD3 "defaulting to
FF7's driver".

**Off tune — measured cause and fix (`fd24a4c`).** The snapshot slot bank
(`buildSnesSpcSlotBankForImport`) sourced its per-slot tuning ONLY from the V4/CT probe
(`Ff6AramProbe::tuningTableAram`). That probe finds nothing on an SD2 image, so every
row kept the auto bank's default unity while SD2's own words are worth −10.4..+7.0
semitones per slot (the oracle printed them). The bank now falls back to the V3 tables
when the V4/CT probe is empty — SD2 `$1800`, FF5 `$1A00` — and reads the per-slot
envelope page (`$18C0`/`$1AC0`, indexed by slot−32). `sd2_decode` asserts the bank
detail names `$1800` with a non-zero tuned-row count.

**Echo in FF7 mode — measured cause and fix (`f6519c2` + `bdce014` + `fd24a4c`).**
`convertFf5SongToFf7` stamps the snapshot's S-DSP echo onto every converted sequence
(`Sequence::snesEcho.present = true`), and the Player treated that presence as the
effect choice: the S-DSP unit ran and `if (!snesEcho_.present()) reverb_.setEnabled(...)`
DISABLED the PS1 reverb. So an FF5/SD2 import under an ff7 target played echo, not
reverb. The gate is now `PlayerOptions::snesEchoFromModel` (default true — every
existing caller unchanged), set from the TARGET family in `applySourcePitchPolicy` and
`applyPreviewOutputTarget`: SNES targets (ff4/ff5/ff6/ct/sd2) keep the snapshot's echo;
PSX targets (ff7/ff8/ff9) run the PS1 reverb and the summary reports the model echo as
`present,not-allowed-by-target`. Pinned by a selftest case (load SD2 → `onDriverChange`
to ff7 → render → assert).

**"Defaulting to FF7" — two surfaces, one fix each.** The SESSION already resolved
sd2→sd2 correctly (measured: `target bake target=sd2 source=sd2`, and the family
default-target selftests). The surface the user was reading was the Open dialog: its
output-driver combo sits on index 0 (ff7) and nothing probed `.spc` folder rows, so the
Driver row stayed blank until the load corrected the session. Folder `.spc` rows now
probe the family and suggest the registry's same-id target; SNES ROM sessions get the
same rule (a ROM preview used to fall back to the ff7 session because `openRom` applies
no per-game target until a song loads — and the old always-on echo made that lie sound
like it worked).

## 9. Open questions

* [?] The note-length ORDERING assumption (`docs/44` Q-10) carries over: the VALUES are
  measured for SD2 at `$152C`; the index-vs-length question is still untraced on hardware.
* [?] `$FD`'s real effect (exempt program N from master volume) is recorded, not applied —
  VGMTrans stores the operand and never reads it either.
* [?] SD2's echo is boot configuration (measured: EDL 6, EVOL `$20/$20`, EON `$FE` on
  `01 Fear of the Heavens`); whether any song varies it beyond the snapshot state is untested.
* [?] The relocation header recovery rate on SD2 specifically was not tabulated separately
  (it runs; the corpus decodes — the rate will be read from diagnostics when a song fails).

## 10. The cartridge route and the Sound Effects tab (2026-10-24)

The user's request: scan these games from their Super Nintendo ROMs like FF4/5/6/CT, and
include the sound effects tab. Both shipped through `snescart_rom.{h,cpp}` (committed
`edfb4c7`; the UI wiring — `openRom` probe, `openSnesSong`, `openSnesSoundEffect`, preview,
catalog rows — was already in HEAD's `ui/shell.cpp`).

**Why a generated table, not a ROM scan.** A snapshot's ARAM song region is NOT a verbatim
ROM copy (measured: 93..4602-byte matching prefixes, then divergence — the game assembles
the region from multiple ROM fragments plus runtime-written bytes), and no song-pointer
table exists under LE16/LE24/LoROM24/le16hi. So the FF5 architecture applies: structure
comes from the snapshot corpus (`tools/make_snescart_tables.py` is the generator of record;
`sd2_cart_songs_generated.h` carries 69 rows + driver constants + a base64(zlib) blob),
samples come from the ROM at generation-verified offsets (embedded only when the ROM copy
does not verify), and the driver image comes from the ROM at synthesis time
(`0x3054A`). `buildSnescartSpcFromRom` assembles a real `.spc` — zero ARAM, driver from
ROM, embedded song/DIR/instr/zero-page, samples ROM-or-blob, DSP `$5D = dirPage>>8`,
**PC = 0** (the synthesised-provenance marker, `buildFf5SpcFromRom`'s rule) — and the open
is the ONE snapshot path (`openSpcBytes(..., fromRom=true)`): probe, bank, bridge.

**The V3 tuning guard had a size bug this route exposed.** `buildSnesSpcSlotBankForImport`'s
V3 fallback required `spc.size() >= 0x10200`; a synthesised image is exactly `0x10180`
bytes (header+ARAM+DSP), so every ROM-opened SD2/FF5 song silently skipped the `$1800`
tuning read. The guard is now `>= 0x10180` (`kMinSpcBytes`), and `sd2_decode` pins the
cartridge route end to end: song 0 decodes (1101 notes) and the bank detail names `$1800`.

**The Effects tab.** SD2's resident SFX bank (measured 2026-10-24): pointer table at ROM
`0x32139` (ARAM `$2C00`, 256 `(u16,u16)` entries whose words are ARAM stream starts),
streams verbatim in the cartridge at **ROM = ARAM + `0x2F539`**, boot DIR page `$1900`
with samples at `$4800+` (one contiguous ROM run at `0x31AE4`). Stream walk: the same
46-byte width table the driver uses (driver+`$1484`); the End opcodes are `$FE`/`$FF` —
**not** `$FC`/`$FD`, which are LoopRestart/IgnoreMasterVolume and carry operands. Census:
**193 populated ids**; `snescartListSoundEffects` cross-refuses the SD3/SMRPG cartridges.
`buildSnescartSfxSpcFromRom` writes driver + table + every named stream + the boot
DIR/samples + two zero-page track pointers at `$0C` (the `probeSd2Spc` contract needs two
distinct in-region pointers), PC = 0, DSP `$5D = $19`. The opened effect banks through the
SD2 slot-bank path (PROGRAM == SLOT, tuning at `$1800` — measured: effect 1 opens with 11
articulations). `--rom <rom> --snes-effects <dir>` writes every effect as a synthesised
cartridge `.spc` (193 files + `manifest.tsv`, each re-read through the SD2 decoder); the
registry FF4/5/6 model-export route does not apply — nothing is re-encoded, so its losses
cannot occur.
