# 167 — N64 Music Macro Language (MML / Audioseq) input family: import design

> **2026-12-20 capability audit:** this is an earlier round's record. Statements about a driver having no output writer (FF8/FF9, FF4-6/SNES, N64, GC, IT, FFX, ...) describe that round, not today: 22 output writers are registered (19 writable, 3 read-only). The current state is `docs/247-effects-destination-capability-audit.md`.

Date: 2026-11-08. Status: **spec / design** — a forward-looking design document; **no code is claimed to
exist**. This is deliverable B of the N64 research round; the phased plan and its estimates are
[docs/168](168-n64-implementation-plan.md).

**Shipped since.** The design was implemented, and the N64 target now renders through its own
`play::N64Renderer` (native VADPCM material, the AL aux bus — docs/189 §189.18), not through the PS1 SPU. Where
this document routes playback through the shipped Player, that is its 2026-11-08 plan — chosen so the import
would work on day one — and the engine that sounds an N64 session is now the N64 target's own, selected by the
output driver like every other family's.

**What this document decides.** How the first 8Cetra N64 input family — Nintendo EAD's *Music Macro
Language* / *Audioseq* sequences (SM64 ABI; OoT/MM ABI) plus the soundfont / samplebank / VADPCM sample
data that accompanies them — plugs into this checkout: module boundaries, data structures, exact insertion
points in the current tree, the hub mapping per lane, the bank transcode route, the SFX and ROM import
designs, the fixture strategy, and the honest export story.

**What this family is NOT.** It is not the SGI Audio Library / ALSeqPlayer family (`.seq` in `.sbk` +
`.ctl`/`.tbl` banks — the prior round's blueprint in `scratch/n64/03-8cetra-integration.md` was written
against that family and its conclusions are **not** carried over here; its repo measurements were re-read
and re-anchored at the time of writing, and its format assumptions are replaced). It is also not N64 Sound
Tools / `n_audio` / MusyX — those are named as out of scope in §167.11 and estimated separately in
docs/168 §168.11.3.

---

## 167.0 The answer in one page

1. **The family is two layers, and the design keeps them apart.** (a) A *sequence language*: an
   opcode stream with no file header and no self-described length; the length comes from the game's own
   table. Execution is sequence → up to 16 channels → up to 4 layers per channel, with call/loop/branch
   flow through a call/loop stack the decoder must bound (OoT/MM: `stack[4]` [C: docs/166 §4.1]; SM64: retail is
   unguarded, so the decoder sets the bound [C: docs/165 §4.4]). (b) A *bank layer*: soundfont
   records naming instruments (three TunedSamples per instrument: low/normal/high key zones), drums, and
   VADPCM-coded samples with per-sample loop metadata and a shared predictor book [C: docs/166 §7.2-§8.5, docs/165 §10-§11]. The module split in
   §167.2 mirrors that split exactly, the way `nds_seq` and `nds_bank` are split in the NDS family
   [C: `core/src/codec/nds/`].
2. **Land the import in the canonical FF7-shaped model, not in a source-byte model** — the **NDS route**,
   not the N-SPC route. `ImportedSong` = `codec::akao::Sequence` + `play::AkaoBank`, `Sequence::driver`
   stays `SourceDriver::Akao`, and the bank is a transcoded PS1-ADPCM bank. Consequences, all of them
   wanted: playback works on day one through the shipped Player with **no bridge**; the document is
   **editable** through the ordinary edit primitives (the user's ruling: "Imported music is ALWAYS
   editable as the output music" [C: `core/include/akseq/edit/source_notes.h:4-12`]); the hub projection
   is a thin wrapper over the existing AKAO projection (§167.3.5); and the alternative — a new
   `SourceDriver` enumerator with source-byte edit semantics — costs 10+ compile-forced switch sites
   (§167.3.3) for a native writer that does not exist and is not scheduled. **[D-1 — DECIDED by the Lead,
   2026-11-08, Q3 approved: canonical model; §167.11.1 records the reasons.]** This makes the import
   **lossy at the model boundary** — every effect or field the canonical vocabulary cannot carry is counted
   in the import report and in the hub fidelity ledger; a future native path can add a source-byte anchor
   without changing the import contract (§167.3.3, §167.10). How the import sets `Sequence::driver` and
   what the Song Info shows are stated in one sentence in §167.2.10.
3. **Playback is the NDS pipeline with one new decoder.** VADPCM frame → PCM16 → `play::resamplePcm` →
   `play::encodeSpuAdpcm` → one `play::AkaoArticulation` + one program number, with the loop handled by
   the *exported* exact-grid solver `play::planExactLoop` [C: `core/include/akseq/play/loop_alignment.h:90`]
   rather than the namespace-local `chooseLoopRepeats` the NDS round reused [C: `core/src/play/akao_bank.cpp:909`
   — file-local, not callable]. The only genuinely new DSP is the **VADPCM decoder** (there is no such
   code anywhere in the tree) and the **envelope-script → measured-time ADSR** conversion.
4. **The import unit is a *set*, not a file.** One MML sequence is useless without its soundfont and
   samplebanks, and the driver contract's `InputBytes::image` is a single span. The design therefore puts
   a small **set image** between the providers and the importer: a loader-built, in-memory bundle of named
   spans (§167.2.8). The **extracted-set path** (a directory of `.m64`/`.aseq` + soundfont + sample banks)
   and the **ROM path** (a `.z64/.v64/.n64` whose locator resolves the same spans) both produce **the same
   set image**, and one importer consumes it. No temporary files, no committed game data, one code path
   to test. **[D-2 — DECIDED by the Lead, 2026-11-08, Q1 approved: the loader-built bundle inside
   InputBytes::image; the raw-ROM route keeps InputKind::RomImage, and extending InputBytes is
   deferred to the ROM-locator increment (N5).]** The bundle's layout is the §167.2.8 table.
5. **One new `InputKind`.** `RomImage` already exists and is claimed by no driver [C:
   `core/include/akseq/driver/driver.h:44-53`]; the extracted set does not honestly fit `ModuleFile`
   ("no library to pair it with", same lines), so the design adds `InputKind::SetImage = 4` — a loader-
   built bundle with no load address — and registers the N64 driver for it and for `RomImage`.
   **[D-3 — follows from Q1's decision: the enum addition is the extracted-set route; the raw-ROM route
   stays `RomImage`.]**
6. **One generic sequence parser, per-ABI opcode tables as data.** SM64's ABI, OoT's ABI and MM's ABI
   share the machine (sections, control flow, note commands) and differ in the opcode table and a few
   widths. A copy of the parser per game would be the same bug twice; the design puts the game-specific
   facts in `mml_abi.h` tables and gives `mml_seq.cpp` one walker. The two names in the brief
   (`m64_sequence`, `audioseq_parse`) become **ABI rows** (`MmlAbiId::Sm64`, `::Oot`, `::Mm`), not files.
   **[D-4]**
7. **Estimated size: ~7,300 product LOC + ~2,770 test LOC (≈10,080 new LOC) across 18 new code files + ~20 modified files,
   N1–N7 in ~10 rounds** (N0 is the format-doc round already in flight; docs/168 has the per-increment
   numbers, the falsifiable checks, and the separate OoT/MM/MusyX/output estimates). The **best first increment is N1**, the parser + canonical
   mapping + synthetic tests (§168.4), because it is the cheapest fully falsifiable unit and every other
   increment reads its output.
8. **Byte-exact re-encode is NOT claimed.** The only byte-exact promise available is the **source-bytes
   passthrough anchor**: an unedited document exports the original sequence blob verbatim (sha-256 equal),
   and any hub edit marks it stale. ROM injection is out of scope. §167.10 states the conditions.
9. **The reverb story is not the NDS story, and the difference is a source fact.** The NDS has no reverb
   unit, so its import is dry by hardware [C: docs/121 §4.5]. The N64 MML engine *does* have a global aux
   bus with a per-channel send; the first cut therefore **carries the per-channel send** as the model's
   `0xC2`/`0xC3` and names the **aux-bus character** (comb/allpass parameters, bus delay and curve — a
   different algorithm from the PS1 SPU reverb) as an approximation in the hub fidelity ledger. Making an
   N64 import dry would be a *source-side* decision (emit no sends), not a `driverSupportsReverb` row: that
   function is keyed on the **target** driver id in every call site [C: `ui/playback.cpp:2469`,
   `ui/shell.cpp:12799`], so an "n64" string in its list would do nothing for an N64 *source* played
   through an ff9 *target*. **[D-5 — DECIDED by the Lead, 2026-11-08, Q6 approved with a wording condition:
   the default carries the send; a dry-first-cut toggle may exist but the default must not silently drop
   it; the aux-bus character is named as an approximation; `driverSupportsReverb` is not to be changed.]**

**One-line status of each deliverable element.** Parser + structs: §167.2. Insertion points: §167.3.
Hub mapping + every gap: §167.4. Bank transcode with the reused NDS functions: §167.5. Player gaps: §167.6.
SFX: §167.7. ROM: §167.8. Fixtures/tests: §167.9. Export: §167.10. Open questions: §167.11.

---

## 167.1 Format facts this design consumes — and their status

Format facts are **not this document's job**. The parallel research workstreams own them:
`docs/165-n64-sm64-mml-format.md` (SM64 ABI + banks), `docs/166-n64-oot-mm-mml-format.md` (OoT/MM ABI +
AudioTable/soundfont), `docs/170-n64-rom-extraction-and-census.md` (ROM extraction, opcode/bank census,
SFX inventory), with `docs/169-n64-usf-oracle.md` for the optional USF dev oracle. **Status on 2026-11-08
~22:2x: all five documents are in the tree** [M: `docs/` listing]. Every fact below carries its resolved
citation; the few that remain `[?]` name exactly what is missing. No N64 constant, opcode value, frame
geometry or unit law is asserted in this design, and §167.2.2 makes that a structural property: the
game-specific facts are **data tables**, so the code compiles and its tests run against a fixture whose
tables are the same tables the format docs publish.

**The family is two machines, not one.** SM64 and the Zelda64 games are the same EAD "MML" lineage but their
sequence machines, containers and bank models differ (docs/166 §6.5; docs/165 §1/§3/§10; docs/170 §5/§7).
The design's data-table approach exists because of exactly this: the ABI row carries the machine's facts, and
the task's working name for this family ("N64 MML / Audioseq") is a *family*, not a byte-compatible format.

| # | Fact this design consumes | Used by | Source / status (2026-11-08) |
|---|---|---|---|
| F1 | The sequence **stream** has no header and no embedded length; the length comes from the owner table | `n64_set`, `n64_rom`, `mml_seq` bounds | **[C: docs/166 §1/§3.1]** OoT/MM: AudioTable entries carry `(romAddr, size)`, and the 109 sequence sizes tile the `Audioseq` segment exactly (325,264 B). **[C: docs/165 §0 facts 1-2, §2.3]** SM64: THREE `ALSeqFile` blobs — `.ctl` magic 1, `.tbl` magic 2, `gMusicData` magic 3 — each `s16 magic; s16 count; {s32 offset; u32 len}[count]` with offsets relative to the blob, so the sequence table is in the blob header. `gBankSetsData` follows `gMusicData` [docs/165 §0 fact 16, §2.4] |
| F2 | Execution model: contexts, channels, layers, call/loop depth | `mml_seq` walker, track policy §167.2.10 | **[C: docs/166 §4.1]** OoT/MM: three parallel contexts (SEQ/CHAN/LAYER) + five data-only section kinds, `stack[4]` shared by calls and loops, ≤16 channels, ≤4 layers per channel. **[C: docs/165 §4.1-§4.4]** SM64: four contexts (sequence/channel/layer + envelope blocks), four players, per-context stack; several commands execute in one tick until a delay/end/jump; retail stack overflow is unguarded, so a decoder must bound depth itself |
| F3 | Opcode tables per ABI: byte → command, operand widths, legal context, corpus ranges | `mml_abi` tables | **[C: docs/166 §5.1-§5.3]** OoT/MM: SEQ 49 / CHAN 52 (+9 MM) / LAYER 19 (+2 MM) commands, `\|loN` inline operands (§4.2), widths from the runtime `sSeqInstructionArgsTable`, legal contexts from `CMD_SPEC`; MM deltas §6.2. **[C: docs/165 §5/§6]** SM64: its own opcode reference, masked low nibble/bits matching (§5.1), compressed-u16 `var` (§5.2), addresses = big-endian u16 offsets from sequence start (§5.3); **US values only** — EU/Shindou/CN move opcodes (§0 fact 18) |
| F4 | Timing law: tick grid, tempo operand, and the ABI's clock constants | tempo mapping §167.4, §167.2.3 | **[C: docs/166 §4.3]** OoT/MM: `SEQTICKS_PER_BEAT = 48`; `tempo = bpm_u8*48`; `maxTempo` 10,770 (224.375 BPM); tick = `1.25/BPM` s; audio 32000 Hz, `ticksPerUpdate = 3` (≈180 tick-calls/s); NTSC deviation 1.00278 compensates refresh. **[C: docs/165 §0 fact 7, §4.3, §9]** SM64: 4 audio updates per 60 Hz frame (240/s), `tempo = BPM*48`, US `gTempoInternalToExternal = 14360`, one tick = `1246.5/BPM` ms; the ~0.28 % difference from OoT's `1250/BPM` is the NTSC/PAL refresh compensation, **reported not baked** (it is a clock artifact, not a musical tempo). The model is PPQN 48 [C: `core/include/akseq/codec/akao/akao_seq.h:37`], so ticks/beat is 1:1 for both |
| F5 | Note commands: delay / velocity / gate / length packing | `mml_seq` → model notes + velocity bake §167.6 | **[C: docs/166 §4.6/§5.3]** OoT/MM: `notedvg/notedv/notevg` (pitch in the opcode's low 6 bits), `velocitySquare = (velocity/127)^2`, gate = percentage of duration; `delay == 0` derives the duration from the sample's loop end. **[C: docs/165 §4.7, §7.2, §6.3]** SM64: large-note vs short-note modes, note opcodes `0x00/0x40/0x80` + low-6-bit pitch, `duration = gate*length/256` ticks; the corpus is surveyed in docs/170 §5 |
| F6 | Channel commands and mixing laws: instrument/font, volume/expression/gain, pan, bend/fine, vibrato, reverb, sustain, envelope, release, priority, transpose | `mml_import` mapping §167.4 | **[C: docs/166 §5.2/§4.7]** OoT/MM: `vol`/`volexp`/UQ4.4 `gain`, `pan`/`panweight`, `bend` (one-octave table) / `bendfine` (two-semitone table), `freqscale`, `transpose`/`rtranspose`, `reverb`/`reverbidx`, `stereo`, vibrato `rate=x*32/depth=x*8/delay=x*16`, `env`/`releaserate`/`sustain`, `notealloc`/`notepri`, `font`/`instr`/`fontinstr`. **[C: docs/165 §6.2, §7/§8]** SM64: its own channel set incl. `chan_pitchbend` = `2^(v/127)`, `chan_setreverb` (wet send 0..127), instrument operand space `0x00..0x7E` index / `0x7F` percussion / `0x80..0x83` synthetic waves / `0xFF` special release |
| F7 | Sequence commands and flow: tempo, transpose, channel init/free, run-sequence, load-immediate, I/O, self-modification | `mml_seq`, §167.4 gaps | **[C: docs/166 §5.1/§4.7]** OoT/MM (`initchan`/`freechan`/`ldchan`/`rldchan`/`testchan`/`stopchan`, `vol`/`volmode`/`volscale`, `tempo`/`tempochg`, `runseq`, `ldio`/`stio`/`subio`, `ldi`/`and`/`sub`/`rand`/`dyncall`/`stseq`/`ldseq`). **[C: docs/165 §4.4-§4.6, §6.1, §12]** SM64 (`setdyntable`/`setval`/`addtempo`/`setvol`/`transpose`, `readseq`/`writeseq` data patching, `hang`, `break`, no guarded stack) |
| F8 | Bank layout and record structures | `n64_bank` | **[C: docs/166 §7.2/§3.2, census docs/170 §8.1]** OoT/MM: one soundfont file per Audiobank entry with 3 × u32 offset header; **counts + sample-bank ids come from the AudioTable `shortData1/2/3`**, not the file; Instrument 0x20 with normal range + three TunedSamples; Drum 0x10; SoundEffect 0x08; Sample 0x10; AdpcmLoop 0x30/0x10; AdpcmBook 0x08+16·order·np. **[C: docs/165 §0 facts 11-12, §10, census docs/170 §7]** SM64: `.ctl` is an `ALSeqFile` of **38 bank records**, each with a 16-byte header `{numInstruments, numDrums, sharedSampleBankFlag, BCD date}` then offset tables and structs addressed relative to the 16-byte block, `sampleAddr` relative to the `.tbl` bank blob (`.tbl` has 38 entries → 14 distinct shared blobs) |
| F9 | Sample codecs | `vadpcm`, `n64_bank` | **[C: docs/166 §7.3]** OoT: enum 0 ADPCM, 1 S8, 2 S16_INMEMORY, 3 SMALL_ADPCM, 4 REVERB, 5 S16; retail soundfont samples observed are ADPCM/SMALL only. **[C: docs/165 §11, census docs/170 §7]** SM64: VADPCM 4-bit (and synthetic-wave instruments are generated, not sampled) |
| F10 | VADPCM book and byte-exact decode | `vadpcm` | **[C: docs/166 §8.2-§8.4 + vectors §8.6]** book expansion, 9-byte/5-byte frames, integer-exact FIR with floor-with-negative-remainder, test vectors A-D. **[C: docs/165 §11.3]** the SM64 decode written independently; **docs/170 §4.4/§11 matched 135/135 real loop-state cases** across the two implementations |
| F11 | Loop metadata: start/end/count/numFrames (decoded-sample units) + 16-word predictor state; `count = 0` no loop, `0xFFFFFFFF` infinite | `n64_bank` loop law §167.5 | **[C: docs/166 §8.5]** OoT record 0x10 bytes without state / 0x30 with; decoder rounds loop length up to a 16-sample multiple. **[C: docs/165 §11]** SM64 loop record start/end/count/pad + 16 state words |
| F12 | Envelope representation and its timing law | `n64_envelope`, §167.5.2 | **[C: docs/166 §4.5/§7.2]** OoT/MM: `(s16 delay, s16 target)` script with 0/−1/−2/−3 sentinels (disable/hang/goto/restart), channel/layer `env` selectors, per-instruction decay index. **[C: docs/165 §4.8/§6.4/§7.4]** SM64: the same script shape, and the **runtime law** — per update, a record ramps `current` (0..32767) toward `arg` over `delay` ticks; on release `fadeOutVel = releaseRate*24` per tick and a `sustain` plateau is applied. For the **OoT** decay-table law docs/166 does not state the per-index rate; the SM64 law above is the documented one and the converter takes the law as data [? for OoT: docs/166 §9] |
| F13 | Per-sample tuning and the note→rate law (the unity key) | `n64_bank` §167.5.4 | **[C: docs/165 §7.1]** SM64: `freqScale = gNoteFrequencies[pitch]*tuning`, `gNoteFrequencies[n] = 2^((n-39)/12)` (n=117..127 halved); `tuning = sample_rate/32000` by default (bank compiler), so the ROM stores the ratio and never the Hz; **the absolute pitch of pitch-unit 39 is a property of the sample set, not the format** [docs/165 §7.1/§15, `[?]`]. **[C: docs/166 §7.2]** OoT/MM: each TunedSample carries an `f32` frequency scale; the OoT note-frequency table itself is not stated in docs/166 [? — docs/166 §9]. §167.5.4 derives the model unity-key conversion from the SM64 law |
| F14 | SFX enumeration per ABI | `n64_sfx` §167.7 | **[C: docs/170 §8.2/§9; docs/165 §0 facts 4/15, §3.2/§12; docs/166 §7.2]** two enumerable shapes: (a) the **soundfont SFX list** (OoT: `SoundEffect` = one `TunedSample`, `numSfx` from shortData3, measured 0/41/136 per font; selected by instrument operand 0x7E) and (b) the **game's sound-id inventory** played through handwritten SFX sequences — OoT 1,263 `NA_SE_*` ids over 7 banks through sequences 0/1/2/109, SM64 483 `SOUND_*` ids through sequence 0's 8 soundref blocks / 624 script entries. Non-enumerable: engine IO (`ldio`/`stio`/`runseq`) |
| F15 | ROM byte order, header, and how each game's audio is located | `n64_rom` §167.8 | **[C: docs/166 §2.1-§2.4]** OoT/MM: measured first-four-byte table (`.z64` `80 37 12 40`, `.v64` `37 80 40 12`, `.n64` `40 12 37 80`), MD5 version identification, `dmadata` (per-version offsets) → **Yaz0** → four DMA segments → AudioTables at per-version symbol addresses. **[C: docs/165 §2, docs/170 §2]** SM64 US: three blobs at ROM `0x57B720`/`0x593560`/`0x7B0860` + `gBankSetsData` at `0x7CC620`, reached through the decomp's `assets.json`/linker map — a per-version table, not a header magic. Other titles/regions: docs/170 §12 [?] |
| F16 | Engine output rate and how a sample's rate is decided | `n64_bank` rate policy §167.5.6 | **[C: docs/166 §4.3]** OoT: audio spec 0 = **32000 Hz**, 544-sample frames. **[C: docs/165 §7.1, §12]** SM64: AI frequency **32000 Hz**, `gSamplesPerFrameTarget = ALIGN16(32000/60) = 544`; sample rate = `32000 * tuning`. The sample's rate is therefore a *ratio* both places — the importer carries the multiplier, not a Hz claim [docs/170 §12 item 4]. MM: no ROM locally, engine same family [? — docs/170 §12 item 5] |

**Nothing in this design *requires* a fact the docs do not own.** Where a fact is still open — the OoT
decay-table law (F12), the OoT note-frequency table (F13), MM's audible behaviour (no ROM), an absolute
pitch reference for SM64 (docs/165 §7.1/§15), and the runtime-only reachable entries of SM64 sequence 0
(docs/170 §12) — the field is optional, the report names the approximation, and the acceptance check in
docs/168 asserts the *reported* value rather than an invented one — the project's rule that an absent field
is `null`, never a fabricated default [C: `core/include/akseq/hub/hub_score.h:9-12`].
### 167.1.1 What the resolved citations changed in this design

The first draft was written when none of the format docs existed. docs/165 (SM64), docs/166 (OoT/MM),
docs/169 (dev-only USF oracle) and docs/170 (extraction/census) all landed on 2026-11-08, and the design
moved where their facts differ from the draft. They are folded into the body below; this list is the audit
trail. **The most important correction: the family is two different machines** (SM64's `ALSeqFile` blobs +
`.ctl` bank records vs the Zelda64 AudioTable + soundfont model), so several rows that were written as one
rule became per-ABI data.

1. **The bank needs the AudioTable entry, not just the soundfont file.** The instrument/drum/SFX counts and
   the two sample-bank ids live in the AudioTable entry's `shortData1/2/3`, not in the soundfont
   [C: docs/166 §3.2, §7.2]. `n64_bank` therefore takes a `SoundfontDescriptor` (counts + bank ids +
   segment span) alongside the soundfont bytes; the set image carries the descriptor tables as their own
   blob kind (§167.2.5, §167.2.8).
2. **The synthetic-wave instruments are procedural, not samples.** Layer instrument operands `0x80..0x88`
   (OoT/MM) / `0x80..0x83` (SM64) select engine-**generated** waves [C: docs/166 §7.2; docs/165 §0 fact 9];
   the model has no procedural-instrument form, so the bank builder must synthesize them into PCM (the NDS
   PSG-synthesis precedent [C: `codec::nds::synthesiseNdsPsgTone`, docs/121 §3.8]) and report it. This is
   new N2 work (§167.5.1a, docs/168 N2).
3. **Sequence → font → bank is a table lookup, not a property of the file.** `gSequenceFontTable[seqId]`
   gives the sequence's font list; a channel `font` operand is an index into it **mapped in reverse**
   (`list[numFonts − operand]`) [C: docs/166 §3.4, §7.4]. The importer resolves fonts through that table
   (the set image carries it), not by assuming font 0. SM64 uses the different `gBankSetsData` reverse-order
   bank list [C: docs/165 §0 fact 16, §10.7; census docs/170 §7.2].
4. **Velocity's bake law is the squared curve, confirmed in both machines.** `velocitySquare =
   (velocity/127)^2` for OoT/MM [C: docs/166 §4.6]; SM64's note arithmetic is `duration = gate*length/256`
   with the note velocity byte scaled the same way [C: docs/165 §7.2]. It is the same law the NDS import
   used [C: docs/121 §4.6]. The model has no per-note velocity lane (G1), so the import bakes `0xA8`.
5. **The ROM path is a table walk after decompression, not a blind scan.** Zelda64 ROMs are
   Yaz0-compressed files described by `dmadata`; the four audio segments and the AudioTables live at
   per-version symbol addresses [C: docs/166 §2.1–§2.4]. N5's locator is therefore: byte-order normalise →
   find/parse `dmadata` for the version → decompress Yaz0 → locate the four descriptor tables → follow the
   AudioTables. **SM64 is a different route:** three blobs at measured ROM offsets (`0x57B720` `.ctl`,
   `0x593560` `.tbl`, `0x7B0860` `gMusicData`) + `gBankSetsData` at `0x7CC620`, each blob starting with an
   `ALSeqFile` header (magic 1/2/3) [C: docs/165 §0 facts 1-2, §2; docs/170 §2]. The "validated structural
   scan" survives only as the fallback for a title no census covers (§167.8.2). A Yaz0 decompressor joins
   N5's file list.
6. **Named-per-note details the first draft had as one line now have homes or gaps:** `portamento` (752
   measured OoT commands, 274 in SM64 seq 0) maps to the model's `0xA4` slide / `HubPitchSlide` as an
   approximation; layer `notepan`/`nodrumpan` is a per-note pan with no model or hub home (G9); channel
   `reverbidx` is a preset *index* with no home (G3); a `delay == 0` note's duration is derived from the
   sample's loop end and the tempo, reported as an approximation rather than silently baked;
   `short`/`noshort` mode (OoT) and large-note/short-note mode (SM64) must both be decoded even where the
   corpus is uniform [C: docs/166 §4.5, §4.6, §4.7, §5.3; docs/165 §4.7].
7. **The VADPCM decoder has a doc-provided acceptance oracle.** docs/166 §8.6 publishes four synthetic
   vectors (A–D) with exact byte inputs and `int16` outputs; N2 adopts them as the analytic test (the
   independent in-test reference decoder is still kept for the differential test the doc recommends, since
   its vector C does not distinguish trunc vs floor in `inner_product`) — §167.9.2, docs/168 N2. In
   addition, **docs/170 §4.4/§11 matched 135/135 real loop-state decode cases** between two independent
   implementations, which is the strongest available proof for F10/F11.
8. **The USF oracle is landed but dev-only.** docs/169 exists (a recompiled USF player + headless state
   dumps, all under gitignored `scratch/`, never linked into 8Cetra) [C: docs/169 §0]; it is a *verification
   aid* for F12/F13 and the sequence semantics, never a CI dependency (§167.9.4).
9. **One measured byte-order fact is worth carrying:** the local OoT fixture is a **`.v64`** (16-bit
   byteswapped) image, not `.z64` [C: docs/166 §2.1]. The probe must not assume `.z64` is the common case.
10. **Two bank models, not one (F8).** OoT/MM: one soundfont file per Audiobank entry, counts/ids from the
    AudioTable, three TunedSamples per instrument, flat `.tbl` sample banks [C: docs/166 §7.2/§7.3].
    SM64: `.ctl` is an `ALSeqFile` of **38 bank records**, each with a 16-byte
    `{numInstruments, numDrums, sharedSampleBankFlag, BCD date}` header and offset tables addressed from the
    16-byte block; `.tbl` has 38 entries pointing at 14 shared sample blobs, and a sample's ROM address is
    `0x593560 + tbl_entry_offset(bank) + sampleAddr` [C: docs/165 §0 facts 11-12, §10; census docs/170 §7].
    `n64_bank` therefore carries an `N64BankModel { OotSoundfont, Sm64Ctl }` and one parser per model
    (§167.2.5).
11. **Two instrument-operand spaces (F6).** OoT/MM: `0..0x7D` instrument, `0x7E` font SFX list, `0x7F`
    drums, `0x80..0x88` nine synthetic waves, `0xFF` "channel instrument" [C: docs/166 §7.2]. SM64:
    `0x00..0x7E` instrument index, `0x7F` percussion, `0x80..0x83` four synthetic waves, `0xFF` special
    release semantics [C: docs/165 §0 fact 9, §0 fact 15]. The ABI row carries the operand table.
12. **Two timing laws (F4).** OoT/MM: 48 ticks/beat, ≈180 tick calls/s, tick `1.25/BPM` s, NTSC deviation
    1.00278 [C: docs/166 §4.3]. SM64: 240 updates/s, `tempo = BPM*48`, US comparator 14360, tick
    `1246.5/BPM` ms [C: docs/165 §0 fact 7, §9]. Ticks/beat is 48 in both, so the model PPQN-48 grid is
    1:1; the ~0.28 % clock difference is **reported, not baked** (it is a refresh-compensation artifact,
    not a musical tempo). The ABI row carries its own constants.
13. **SFX are two enumerable sources plus an unenumerable one (F14).** (a) The **font SFX list** (OoT:
    `SoundEffect` = one TunedSample; measured 0/41/136 per font) [C: docs/166 §7.2, §3.5]; (b) the **game's
    sound-id inventory** played through handwritten SFX sequences — OoT 1,263 `NA_SE_*` ids over 7 banks
    through sequences 0/1/2/109, SM64 483 `SOUND_*` ids through sequence 0's 8 soundref blocks / 624 script
    entries [C: docs/170 §8.2/§9; docs/165 §0 facts 4/15, §3.2/§12]; (c) engine IO-triggered sound, which
    is **not** statically enumerable (G11). The first draft only knew (a); §167.7 now covers all three.
14. **F13 is resolved for SM64 and half-resolved for OoT.** docs/165 §7.1 gives the complete SM64 law
    (`freqScale = gNoteFrequencies[pitch] * tuning`, `gNoteFrequencies[n] = 2^((n-39)/12)`, `tuning =
    sample_rate/32000`); §167.5.4 derives the model's `unityKey`/`fineTuneCents` from it. OoT/MM's
    TunedSample struct is documented but its note-frequency table is not in docs/166 [?, docs/166 §9]; the
    absolute pitch of SM64's pitch-unit 39 is a property of the sample set, so the conversion adopts a
    stated global convention and reports it [C: docs/165 §7.1/§15].
15. **The census corroborates the opcode tables.** docs/170's independent decoder counted **0 unknown
    opcodes / 0 decoder errors** over all 35 SM64 sequences (113,585 B) and all 109 OoT sequences
    (325,264 B), and its OoT counts matched docs/166 §5's tables with 0 mismatches over the 188 parsed rows
    [C: docs/170 §5/§6/§11]. The ABI tables N1 implements are therefore docs/165 §6 (SM64) and docs/166 §5
    (OoT/MM), and docs/170's counts are the corpus-level check that they are complete.

---

## 167.2 Module layout and public interfaces

### 167.2.1 The file split

One `codec/n64/` directory, mirroring `codec/nds/`'s split (container | sequence | bank | import) [C:
`core/src/codec/nds/`]. C++20, `akseq::codec::n64`, headers under `core/include/akseq/codec/n64/`,
sources under `core/src/codec/n64/`, every module a pure function of its bytes plus an options struct
[C: docs/84 §2].

| # | File (new) | Role | Est. LOC | Depends on |
|---|---|---|---:|---|
| 1 | `core/include/akseq/codec/n64/mml_abi.h` | the ABI tables: `MmlAbiId`, `MmlAbi`, per-section opcode descriptors, argument-width rules, and the SM64 / OoT / MM rows as `constexpr` data | ~230 | nothing (data) |
| 2 | `core/include/akseq/codec/n64/mml_seq.h` + `core/src/codec/n64/mml_seq.cpp` | the one sequence walker: sections, deltas, calls/loops/branches, layer capture, tempo collection, totality | ~200 + ~760 | `mml_abi` |
| 3 | `core/include/akseq/codec/n64/vadpcm.h` + `core/src/codec/n64/vadpcm.cpp` | the VADPCM book and decoder: 4-bit frames, the 2-bit variant, predictor state at a loop | ~110 + ~330 | nothing (no model) |
| 4 | `core/include/akseq/codec/n64/n64_bank.h` + `core/src/codec/n64/n64_bank.cpp` | soundfont/samplebank parse, program-use resolution, VADPCM→PCM16→PSX ADPCM transcode, envelopes, key-split/drum/SFX-list bake, **synthetic-wave synthesis** (instrument operands `0x80..0x88` [C: docs/166 §7.2]), ARAM fit policy | ~260 + ~1,400 | `vadpcm`, `akao_bank.h`, `loop_alignment.h` |
| 5 | `core/include/akseq/codec/n64/n64_envelope.h` | header-only script→ADSR conversion by measured time (the `nds_envelope.h` pattern) | ~200 | `psx_envelope_law.h` |
| 6 | `core/include/akseq/codec/n64/n64_set.h` + `core/src/codec/n64/n64_set.cpp` | the **set image**: builder from extracted files (or from located spans), reader, span/descriptor-table encoding (a container, not a codec) | ~150 + ~470 | nothing (bytes) |
| 7 | `core/include/akseq/codec/n64/n64_rom.h` + `core/src/codec/n64/n64_rom.cpp` | ROM probe (byte order + header), **Yaz0 decompression**, `dmadata` walk, the descriptor-table locator, candidate validation by decode | ~170 + ~640 | `n64_set`, `mml_seq`, `n64_bank` |
| 8 | `core/include/akseq/codec/n64/n64_import.h` + `core/src/codec/n64/n64_import.cpp` | the model mapping: `MmlSequence` + bank build → `codec::akao::Sequence` + `play::AkaoBank`, sequence→font resolution [C: docs/166 §3.4/§7.4], stats, report, `ImportedSong`-shaped result | ~250 + ~900 | 1,2,4,5 |
| 9 | `core/include/akseq/codec/n64/n64_sfx.h` + `core/src/codec/n64/n64_sfx.cpp` | SFX enumeration per ABI and SFX → one-document decode (§167.7) | ~120 + ~340 | 1,2,4,8 |
| 10 | `core/include/akseq/hub/n64_projection.h` + `core/src/hub/n64_projection.cpp` | N64 document → `hub::HubScore`, thin wrapper over the AKAO projection + the gap report (§167.4) | ~90 + ~270 | `hub/psx_projection` |

**What is deliberately *not* created:** an N64 output driver; a Rust/`.m64` writer; a `SourceDriver`
enumerator (see §167.3.3); a chip/DSP module (N64 samples play through the PSX SPU model, exactly like
every other non-PSX source [C: docs/121 §0, `core/include/akseq/config/driver.h:124-130`]); a hub schema
change (schema v0 has a home for every lane this family can state — §167.4).

### 167.2.2 `mml_abi.h` — the game-specific facts are data

The three ABIs differ in their opcode tables. Encoding one walker per game copies the branch/loop/call
machinery three times and gives three places for the same off-by-one [C/D]. So the header declares the
vocabulary the walker needs and the rows carry the values; the SM64 row and the OoT/MM rows are the only
places a format doc's opcode number appears in the codec. **The OoT/MM tables are now fully specified**:
docs/166 §5 gives one row per (context, command byte) with operand widths, the `|loN` inline-operand
packing (§4.2), the legal sections (`CMD_SPEC`), and the MM deltas (§6.2) — SEQ 49 / CHAN 52 (+9 MM) /
LAYER 19 (+2 MM) commands. The SM64 table is docs/165's deliverable; docs/166 §6.5 enumerates how it
overlaps and differs so the row cannot be copied by accident.

```cpp
namespace akseq::codec::n64 {

// Which game ABI an MML stream is written for. Detected structurally when the container/table can say
// (a ROM's table, a set's descriptor); a mismatch is refused by name, never guessed.
enum class MmlAbiId : std::uint8_t { Unknown = 0, Sm64 = 1, Oot = 2, Mm = 3 };

// What a command DOES, not what it is called. The walker switches on these; the per-ABI tables map
// opcode bytes onto them. This is the design's firewall against an invented opcode value.
enum class MmlCommandKind : std::uint8_t {
  Unknown = 0,
  // flow
  End, Delay, Jump, JumpIf, Call, Return, LoopBegin, LoopEnd,
  // sequence level
  Tempo, Transpose, Rtranspose, InitChannel, FreeChannel, RunSequence, LoadImmediate,
  // channel level
  Instrument, Soundfont, Volume, Pan, Bend, BendFine, VibratoFreq, VibratoDepth, Reverb, Sustain,
  EnvelopeSelect, ReleaseRate, Priority, Gain, NotePriority, VolMode, Stereo,
  // layer level
  Note, NoteNoDelay, NoteVelocityGate, Legato, Portamento, LayerEnvelope, Noise,
  // engine
  IoPort, MemRead, MemWrite, Test,
};

// One opcode's decode rule. `argBytes` is -1 for "variable" (the ABI's own encoding rule names it);
// a negative `inlineArgs` means the low bits of the opcode byte are an argument (the `cmdend` idea in the
// brief). This struct is what makes a width table possible without a switch per opcode.
struct MmlOpRule {
  MmlCommandKind kind = MmlCommandKind::Unknown;
  std::int8_t argBytes = 0;      // fixed operand bytes after the opcode byte
  std::int8_t inlineMask = 0;    // non-zero: low bits of the opcode byte carry an argument, masked
  const char* mnemonic = "?";    // diagnostic text only (the format doc's spelling)
  // Which SECTION the command is legal in (sequence / channel / layer). The walker's current section
  // decides the table, so the same byte can mean two things at different depths - a property of the
  // family the format docs establish.
  std::uint8_t sections = 0;     // bit 0 sequence, bit 1 channel, bit 2 layer
};

struct MmlAbi {
  MmlAbiId id = MmlAbiId::Unknown;
  std::string_view name;         // "sm64", "oot", "mm"; persisted stable id, never translated
  std::span<const MmlOpRule> table;   // 256 rows, per section-kind

  // ---- THE MACHINE'S SHAPE (each field is a doc fact, not a guess) -----------------------------
  int ticksPerBeat = 48;         // OoT/MM [C: docs/166 §4.3]; SM64 TATUMS_PER_BEAT 48 [C: docs/165 §0 fact 7]
  int maxChannels = 16;          // OoT/MM [C: docs/166 §4.1/§4.4]; SM64 channels[16] [C: docs/165 §4.1]
  int maxLayers = 4;             // [C: docs/166 §4.1; docs/165 §0 fact 10]
  int maxCallDepth = 4;          // [C: docs/166 §4.1] `stack[4]`; SM64 retail unguarded, decoder bounds it
                                 // [C: docs/165 §4.4]
  int maxLoopDepth = 4;          // same stack

  // ---- TIMING (the second machine fact a single grid cannot carry) ----------------------------
  // OoT/MM: ~180 tick calls/s (3 per audio frame at 60 Hz), tick = 1.25/BPM s, deviation 1.00278
  // [C: docs/166 §4.3]. SM64: 240 updates/s, US comparator 14360, tick = 1246.5/BPM ms
  // [C: docs/165 §0 fact 7, §9]. Both are 48 ticks/beat; the deviation is reported, not baked.
  int tickCallsPerSecond = 180;      // 180 OoT/MM, 240 SM64
  double clockDeviation = 1.0;       // 1.00278 OoT NTSC / ~1.0028 SM64, informational only
  int tempoOperandScale = 48;        // internal tempo = operand * this

  // ---- CONTAINER / BANK MODEL (see §167.2.5/§167.2.8) ----------------------------------------
  enum class BankModel : std::uint8_t { OotSoundfont = 0, Sm64Ctl = 1 };
  BankModel bankModel = BankModel::OotSoundfont;
  // The instrument operand space as (kind ranges); OoT: 0x7E SFX list, 0x7F drums, 0x80..0x88 waves;
  // SM64: 0x7F percussion, 0x80..0x83 waves [C: docs/166 §7.2; docs/165 §0 fact 9].
  std::uint8_t sfxListOperand = 0x7E;      // 0xFF for "this ABI has no font SFX list"
  std::uint8_t drumListOperand = 0x7F;
  std::uint8_t firstSyntheticWave = 0x80;
  std::uint8_t lastSyntheticWave = 0x88;   // SM64: 0x83
  std::uint8_t channelInstrumentSentinel = 0xFF;

  // The ABI's own operand-width table rule, from the runtime `sSeqInstructionArgsTable`
  // [C: docs/166 §5]: bit 7/6/5 of an entry say "s16" for arg0/arg1/arg2, low 2 bits are the arg count.
  // SM64 has no such table; its widths are in the opcode reference [C: docs/165 §5.4] and the rule above
  // is false for it (the MmlOpRule rows carry the widths directly).
  bool widthsFromRuntimeTable = true;
};

[[nodiscard]] const MmlAbi* mmlAbi(MmlAbiId id) noexcept;
// Every ABI whose table accepts the stream's first command in the sequence section. Cheap-ish and used
// only AFTER a container/table has said "this is an MML stream" - see the detection rule in §167.3.1.
[[nodiscard]] std::span<const MmlAbiId> candidateAbis() noexcept;

}  // namespace akseq::codec::n64
```

Why a table and not a `switch`: the same reason docs/81 gives for the instrument matrix — the claim and
its basis sit together, and a row that changes is one edit rather than a hunt through a decoder [C:
docs/81 §81.2.6]. It also makes the tests in §167.9 possible: a synthetic fixture is assembled **from the
same table** the decoder reads, so the test and the decoder cannot drift; the *format doc* is the only
source of the values.

### 167.2.3 `mml_seq.h` — the neutral decoded form

The decoder produces a **neutral, linearised event list**, not the model. That is the NDS split, and its
stated reason applies verbatim: it keeps the decoder testable without a bank and keeps the model mapping in
one file when the target's vocabulary changes [C: `core/include/akseq/codec/nds/nds_import.h:16-19`].

```cpp
namespace akseq::codec::n64 {

// One decoded command. `offset` is the byte offset within the sequence blob (provenance and the hex
// view); `tick` is the master tick at which it takes effect after the flow walk.
struct MmlCommand {
  std::uint32_t offset = 0;
  std::uint8_t opcode = 0;
  std::uint8_t argCount = 0;
  std::array<std::uint8_t, 4> args{};   // raw, exact; interpretation belongs to the consumer
  MmlCommandKind kind = MmlCommandKind::Unknown;
  std::int32_t tick = 0;
  // Filled for a note-family command; -1/0 otherwise.
  std::int32_t key = -1;          // absolute key the command sounds (after transpose state)
  std::int32_t gateTicks = 0;     // the command's own gate/duration
  std::int32_t velocity = -1;     // source velocity, or -1 when the command form carries none
  // Filled for flow commands: the destination byte offset, resolved against the sequence's own labels.
  std::uint32_t target = 0;
  std::uint8_t section = 0;       // which section kind it was decoded in
};

struct MmlLayer {
  int index = 0;
  std::vector<MmlCommand> commands;   // flow-expanded: calls inlined, loops unrolled/counted
  std::int32_t endTick = 0;
  int unrollPasses = 0;               // loop passes expanded, for the report
};

struct MmlChannel {
  int index = 0;                       // 0..maxChannels-1
  bool present = false;
  std::string name;                    // never invented: empty when the source has none
  std::vector<MmlLayer> layers;
  std::int32_t endTick = 0;
  int priority = 0;                    // last `NotePriority` seen (?F6), for the gap report
  int program = -1;                    // last instrument/soundfont select, for the use list
  int soundfont = -1;
};

// The tempo map the walk produced. `tick` is master ticks; `bpm` is the command's own BPM operand.
struct MmlTempo { std::int32_t tick = 0; int bpm = 120; };

struct MmlSequence {
  MmlAbiId abi = MmlAbiId::Unknown;
  std::vector<MmlChannel> channels;
  std::vector<MmlTempo> tempo;
  std::int32_t endTick = 0;            // the longest channel's end
  std::vector<std::string> diagnostics;  // deterministic, English (driver-report convention)
};

struct MmlDecodeOptions {
  // The sequence's byte length is NOT in the stream; the caller (the set/ROM layer) always supplies it.
  std::uint32_t length = 0;
  int maxEventsPerChannel = 200000;    // mirrors codec::akao::kMaxEventsPerTrack
  int maxLoopPasses = 64;              // a counted loop is unrolled up to this; more is reported
  bool expandCalls = true;             // false = leave `Call` commands (research mode only)
};

struct MmlDecodeStats {
  int commands = 0;
  int notes = 0;
  int callExpansions = 0;
  int loopPasses = 0;
  int jumpsFollowed = 0;
  int unknownCommands = 0;       // counted and reported; never a silent stop
  int truncatedReads = 0;
  int depthRefusals = 0;         // call/loop beyond the ABI's limit: reported, the branch is dropped
};

// THE DECODE. Pure: the bytes are the stream image (the set's sequence span, already at its own offset
// base) and `length` bounds every read. A stream that cannot be decoded is a named Result error; a stream
// that decodes with unknowns is a VALUE whose stats count them (the corpus-totality rule docs/121 §4.7).
[[nodiscard]] base::Result<MmlSequence> decodeMmlSequence(
    std::span<const std::uint8_t> stream, MmlAbiId abi, const MmlDecodeOptions& options,
    MmlDecodeStats* stats);
```

**The walk law** (the NDS decoder's own lessons, restated for this machine — each is an acceptance item
in docs/168 N1):

1. **Time advances only on the delay/note commands**, never by the argument of every command; a note's
   number is a gate, not an advance [C: docs/121 §4.7 item 1 — the same trap; docs/166 §4.3/§4.6 for this
   machine's delay/note model].
2. **Flow is expanded, not modelled.** Calls, jumps and loop passes are walked; the model has no
   call/return. Depth limits are the ABI's (`stack[4]`, shared by calls and loops [C: docs/166 §4.1]); a
   recursive stream is reported and the branch dropped rather than hung [C: docs/121 §4.7 item 5].
3. **Section tracks the table.** The opcode table is chosen by the current context (SEQ / CHAN / LAYER —
   the `.table`, `.array`, `.envelope`, `.filter`, `.buffer` section kinds are DATA, never executed
   [C: docs/166 §4.1]); a byte legal in two contexts can mean two things. The walker keeps an explicit
   context stack and refuses a command whose documented section does not admit the current one (counted as
   `Unknown`, not guessed). Legal sections are docs/166 §5's per-row property (e.g. `delay` is SEQ-only
   per `CMD_SPEC`, §5.1).
4. **The length is supplied, never derived.** The stream is not self-delimiting [C: docs/166 §1/§3.1: the
   AudioTable entry carries the size]. A read past `length` is a refusal; the ROM/set layer knows the span.
5. **The data segments are part of the decode.** Layer notes are discovered by walking the CHAN script's
   layer commands (`ldlayer`/`rldlayers`/`testlayer`/`dellayer` — [C: docs/166 §4.1, §5.2]), not by
   assuming a fixed four-layer table; and the channel's `font`/`instr` operands are resolved through the
   sequence's font list (§167.2.7), not read as absolute ids.
6. **`short`/`noshort` mode must be decoded even though the corpus is uniform.** OoT's music corpus executes
   `noshort` only (915 measured executions) and never the short-note layer commands, but the byte format
   allows them [C: docs/166 §4.5]; the walker handles both and the tests cover the short form (§167.9.1).
7. **Totality.** Unknown bytes are consumed using the ABI's width rule when it is known and counted; if
   the width is unknown the channel stops and is named. Never a hang, never half a model [C: docs/121
   §4.7 item 9].

### 167.2.4 `vadpcm.h` — the only new DSP

```cpp
namespace akseq::codec::n64 {

// The VADPCM predictor book. `coefficients` is 8*order*npredictors int16 in the file's own order;
// the decoder expands a page into an 8x(order+8) FIR matrix, [page][column][row] file order
// [C: docs/166 §8.3 `expand_codebook`; vector A-D in §8.6 are this design's acceptance vectors].
struct VadpcmBook {
  std::int32_t order = 0;
  std::int32_t predictors = 0;
  std::vector<std::int16_t> coefficients;
  [[nodiscard]] std::size_t expectedCoefficients() const noexcept;   // 8*order*predictors
  [[nodiscard]] bool valid() const noexcept;
};

// Loop/state metadata a sample carries: sample positions plus the predictor history a decoder needs to
// resume exactly at the loop (the VADPCM state is per-sample, not derivable from the waveform)
// [C: docs/166 §8.5: start/end/count/numFrames in decoded-sample units, count 0 = none, 0xFFFFFFFF = infinite].
struct VadpcmLoop {
  std::uint32_t start = 0;
  std::uint32_t end = 0;
  std::int32_t count = 0;            // 0 = no loop, -1 = forever (the file stores 0xFFFFFFFF) [C: docs/166 §8.5]
  std::array<std::int16_t, 16> state{};
  bool hasState = false;
};

// 4-bit frames: 1 header + 8 data bytes = 16 samples. The 2-bit variant is 1 header + 4 bytes.
enum class VadpcmFormat : std::uint8_t { Adpcm4Bit = 0, Adpcm2Bit = 1 };

struct VadpcmDecodeOptions {
  VadpcmFormat format = VadpcmFormat::Adpcm4Bit;
  bool useLoopState = true;          // seed the predictor history from `VadpcmLoop::state` at `start`
  std::uint32_t maxSamples = 4u * 1024u * 1024u;  // a malformed book/length cannot exhaust memory
};

// Decode a whole sample. `bytes` is the sample's payload (the frame stream, header byte first).
// On success: PCM16, one entry per sample, `loopStart` in output samples (-1 for a one-shot).
struct VadpcmPcm {
  std::vector<std::int16_t> pcm;
  std::int64_t loopStart = -1;
  double snrDb = 0.0;                // 0 = not measured; the bank builder measures the PSX step instead
};
[[nodiscard]] base::Result<VadpcmPcm> decodeVadpcm(std::span<const std::uint8_t> bytes,
                                                   const VadpcmBook& book, const VadpcmLoop* loop,
                                                   const VadpcmDecodeOptions& options);

}  // namespace akseq::codec::n64
```

Three properties the tests pin (§167.9, docs/168 N2), and the first one is **no longer invented by this
design**: (a) the **four synthetic vectors A–D in docs/166 §8.6** are adopted verbatim as the analytic
fixtures — exact byte inputs and exact `int16` outputs for both codecs, produced from the format law (and
independent of any game data); (b) a **second, independent reference decoder in the test** (a literal, slow
transcription of docs/166 §8.4) agrees with the optimised integer decoder **bit for bit** on randomly
generated books and frames — this is needed because docs/166 notes vector C's seed values do not
distinguish truncating from flooring division in `inner_product`; (c) a **loop-state vector** taken from a
real sample (dev fixture, exit-3-gated) pins the seek-at-loop path, which the synthetic vectors cannot
exercise. A decoder that is broken in the scale-nibble handling, the predictor page selection, the nibble
sign extension, or the FIR rounding fails (a) or (b) — the falsifiability requirement docs/168 repeats per
increment.

### 167.2.5 `n64_bank.h` — the soundfont and its transcode

The bank module is the NDS bank builder's shape [C: `core/include/akseq/codec/nds/nds_bank.h:95-226`],
with the soundfont's own records. It **parses the source** into fixed structs, resolves the song's real
uses, and builds a **PS1-ADPCM** `play::AkaoBank`; it never presents VADPCM bytes as playable.

```cpp
namespace akseq::codec::n64 {

// WHICH BANK MODEL AN ABI USES. Two, and they are not variants of one parser:
//   * OotSoundfont - one soundfont FILE per Audiobank entry; counts/ids from the AudioTable entry
//     [C: docs/166 §7.2/§3.2]; sample payload in a flat .tbl blob [C: docs/166 §7.3].
//   * Sm64Ctl      - the .ctl blob is an ALSeqFile of 38 bank records; each record has a 16-byte header
//     {u32 numInstruments; u32 numDrums; u32 sharedSampleBankFlag; u32 BCD date}, then instrument/drum
//     offset tables and structs addressed relative to the 16-byte block; `.tbl` holds 38 entries pointing
//     at 14 shared sample blobs and a sample's ROM address is 0x593560 + tbl_entry_offset(bank) + sampleAddr
//     [C: docs/165 §0 facts 11-12, §10; census docs/170 §7].
enum class N64BankModel : std::uint8_t { OotSoundfont = 0, Sm64Ctl = 1 };

// THE SM64 BANK RECORD HEADER, when bankModel == Sm64Ctl. The date is BCD and is provenance only.
struct Sm64BankDescriptor {
  int bankId = 0;                    // 0..37 in the measured US .ctl
  int numInstruments = 0;
  int numDrums = 0;
  bool sharedSampleBank = false;     // sharedSampleBankFlag
  std::uint32_t bcdDate = 0;
  std::uint32_t ctlSegmentOffset = 0;  // where this record's 16-byte block starts
  std::uint32_t tblEntryOffset = 0;    // the .tbl entry for this bank (its sample blob base)
};
// WHAT THE SOUNDFONT NEEDS FROM ITS AudioTable ENTRY, and why it is a separate struct: the instrument,
// drum and SFX counts and the two sample-bank ids are NOT in the soundfont file — they live in the
// AudioTable entry's shortData1/2/3 [C: docs/166 §3.2, §7.2]. A parser that opens a soundfont file alone
// cannot know how many records it holds. THIS IS THE ZELDA64 MODEL ONLY: SM64 has no AudioTable, and its
// bank records carry their own counts in a 16-byte `.ctl` header (see N64BankModel/Sm64BankDescriptor).
struct SoundfontDescriptor {
  int fontId = 0;                 // the row in the game's soundfont table
  int numInstruments = 0;         // shortData2 >> 8
  int numDrums = 0;               // shortData2 & 0xFF
  int numSfx = 0;                 // shortData3
  int sampleBankIds[2] = {-1, -1};// shortData1 = (normal << 8) | dd; 0xFF = none [C: docs/166 §7.2]
  int medium = 2;                 // AudioStorageMedium: 2 = CART in every measured OoT entry
  int cachePolicy = 2;            // AudioCachePolicy [C: docs/166 §3.1]
  std::uint32_t segmentOffset = 0;   // into the Audiobank segment
  std::uint32_t segmentSize = 0;
};

// A sample as the soundfont states it [C: docs/166 §7.2 `Sample` 0x10]. All offsets are relative to the
// soundfont file start; the sample PAYLOAD lives in the bank selected by `medium`.
struct SoundfontSample {
  int codec = 0;         // 0 ADPCM (4-bit), 1 S8, 2 S16_INMEMORY, 3 SMALL_ADPCM (2-bit), 4 REVERB, 5 S16
                         // [C: docs/166 §7.3]; a codec the builder cannot decode is refused by name
  int medium = 0;        // 0 = sampleBankId1, != 0 = sampleBankId2 [C: docs/166 §7.2]
  std::uint32_t size = 0;          // bytes: 9*nFrames (4-bit) or 5*nFrames (2-bit) [C: docs/166 §8.2]
  std::uint32_t sampleOffset = 0;  // byte offset into the selected sample bank (Sample.sampleAddr)
  std::uint32_t loopOffset = 0;    // offset of the AdpcmLoop record inside the soundfont (never 0)
  std::uint32_t bookOffset = 0;    // offset of the AdpcmBook record inside the soundfont (never 0)
  int sampleBank = 0;              // the resolved bank span, for the report
  VadpcmLoop loop;                 // 0x10 or 0x30 bytes [C: docs/166 §8.5]
};

// TunedSample = {u32 sample; f32 tuning} [C: docs/166 §7.2; docs/165 §10]: `tuning` is a frequency scale
// factor where 1.0 = the sample's base rate, and the bank compiler sets it to `sample_rate / 32000`
// [C: docs/165 §7.1]. §167.5.4 derives the model's unity key + fine tune from this; the absolute pitch of
// SM64's pitch-unit 39 is a property of the sample set [? — docs/165 §7.1/§15], so the conversion adopts a
// stated global convention and reports it.
struct TunedSample { int sample = -1; double tuning = 1.0; };

// Instrument = 0x20 [C: docs/166 §7.2]: a normal key range plus three TunedSamples (low/normal/high).
struct SoundfontInstrument {
  int normalLow = 0;              // below this note use `low` (0 = unused)
  int normalHigh = 127;           // above this note use `high` (127 = unused)
  TunedSample low, normal, high;
  int envelope = 0;               // offset of the EnvelopePoint list [C: docs/166 §4.5]
  int decayIndex = 0;             // adsrDecayIndex [C: docs/166 §7.2]
};

// Drum = 0x10 [C: docs/166 §7.2]; the drum's key is its index in the drum list (played by semitone when
// the instrument operand is 0x7F).
struct SoundfontDrum { int semitone = 0; TunedSample sample; int envelope = 0; int decayIndex = 0;
                       int pan = 64; };

struct Soundfont {
  SoundfontDescriptor descriptor;
  std::vector<SoundfontSample> samples;      // the sample headers the soundfont references
  std::vector<SoundfontInstrument> instruments;
  std::vector<SoundfontDrum> drums;
  // The soundfont's SFX list: `numSfx` entries of `SoundEffect` = one TunedSample each (8 bytes)
  // [C: docs/166 §7.2]. Selected at play time by instrument operand 0x7E; OoT's measured counts are
  // 0/41/136 per font [C: docs/166 §3.5]. This is the enumerable SFX source for §167.7.
  std::vector<TunedSample> soundEffects;
};

// WHAT A LAYER'S INSTRUMENT OPERAND NAMES. The operand is not just an index into the font's instrument
// list. OoT/MM [C: docs/166 §7.2 instrument-id table]: 0..0x7D is an instrument (low/normal/high by note),
// 0x7E is the font's SFX list, 0x7F is the drum list, 0x80..0x88 are SYNTHETIC waves, 0xFF means "use the
// channel's instrument". SM64 [C: docs/165 §0 fact 9]: 0x00..0x7E instrument index, 0x7F percussion,
// 0x80..0x83 synthetic waves, 0xFF special release semantics. The ABI row (-§167.2.2 `MmlAbi`) carries the
// ranges; this enum is the decoder-independent vocabulary.
enum class N64UseKind : std::uint8_t {
  Instrument = 0, SfxList = 1, DrumList = 2, SyntheticWave = 3, ChannelInstrument = 4, Unknown = 5,
};

// ONE (soundfont, use, key) the song actually sounds. The importer sends the real key of every note (the
// NDS rule: a key-split instrument arrives as several uses that may share an articulation, a drum kit
// arrives as one use per kit key) [C: nds_bank.h:95-107].
struct N64ProgramUse {
  int soundfont = 0;
  N64UseKind kind = N64UseKind::Instrument;
  int operand = 0;         // the raw layer operand (index / SFX id / drum semitone / wave id)
  int key = -1;            // the real note key, for instrument zone + drum resolution
  int trackIndex = 0;      // provenance only
};

// ONE articulation the builder produced, with the source identity and the measured transcode facts
// (the `NdsTranscodedSample` shape, which the instrument pane and the mapping modal already consume
// [C: nds_bank.h:109-146]).
struct N64TranscodedSample {
  int soundfont = 0;
  int program = 0;
  int key = -1;
  int keyLow = 0, keyHigh = 127;
  int modelProgram = 0;
  int sourceCodec = 0;              // 0 ADPCM, 1 S8, 2 S16_INMEMORY, 3 SMALL_ADPCM, 4 REVERB, 5 S16
                                    // [C: docs/166 §7.3]; -1 for a synthesised wave (no source bytes)
  int sourceKind = 0;               // 0 sample, 1 drum, 2 key-split, 3 SFX-list sample, 4 synthetic wave
  double sourceRateHz = 0.0;
  std::uint32_t sourceBytes = 0;
  std::size_t encodedBytes = 0;
  std::uint32_t pcmSamples = 0;
  bool looped = false;
  std::uint32_t sourceLoopSample = 0;
  int encodedRateHz = 44100;
  int unityKey = 60;
  int fineTuneCents = 0;
  double snrDb = 0.0;               // the PSX encode round trip, measured through the decoder
  std::string label;                // "soundfont 0 program 12" / "drum 3 (key 38)"
};

struct N64BankBuild {
  play::AkaoBank bank;
  std::vector<int> modelProgram;            // parallel to the uses handed in; -1 = unresolved
  std::vector<N64TranscodedSample> samples;
  std::vector<codec::akao::SourceInstrumentRow> rows;  // the instrument pane's rows
  int usesResolved = 0, usesUnresolved = 0;
  int sampleInstruments = 0, drumInstruments = 0, keySplitInstruments = 0, sfxInstruments = 0;
  std::uint32_t sourceSampleBytes = 0, encodedSampleBytes = 0;
  double worstSnrDb = 0.0;
  int worstLoopCents = 0;
  bool fitsAram = true;
  std::vector<std::string> diagnostics;
  [[nodiscard]] bool ok() const noexcept { return usesUnresolved == 0; }
};

struct N64BankOptions {
  std::uint32_t spuBase = 0x2000;    // the FF8/FF9/NDS importers' base [C: nds_bank.h:187-191]
  std::uint32_t aramBudget = 512u * 1024u;
  bool resampleTo44100 = false;      // native-rate storage by default; the rate is folded into tuning
  bool fitAram = true;               // compute the window, report over-budget songs, never truncate
  int maxArticulations = 512;
  std::uint32_t maxSampleBytes = 4u * 1024u * 1024u;
  double loopPeriodMinCorrelation = 0.5;   // the loop solver's yardstick [C: loop_alignment.h:116-118]
};

[[nodiscard]] base::Result<N64BankBuild> buildN64Bank(
    const SoundfontSet& soundfonts, std::span<const N64ProgramUse> uses,
    const N64BankOptions& options = {});

}  // namespace akseq::codec::n64
```

`SoundfontSet` (declared in the same header) holds the parsed soundfonts **with their descriptors**, the
per-sequence font list (`gSequenceFontTable`'s decoded form), and the sample-bank spans the set image
carries; it is the only place that knows the medium→span mapping and the `font`-operand reversal
(`realFontId = list[numFonts - operand]` [C: docs/166 §3.4, §7.4]). The **transcode law** itself is §167.5.

### 167.2.6 `n64_envelope.h` — scripts to measured time

The N64 envelope is a script of `(delay, target)` points with `disable/hang/goto/restart` sentinels plus a
per-instrument decay-table index [C: docs/166 §4.5/§7.2]. The model has an 8-field PSX ADSR register and the hub has
`HubAdsrLane` in **seconds** [C: `core/include/akseq/hub/hub_score.h:98-105`]. The conversion therefore
follows the NDS D12 lesson exactly: **convert by measured time, never by code position** [C: docs/121
§8.4; `core/include/akseq/codec/nds/nds_envelope.h`]. The header exposes one measurement function plus a
saturation report:

```cpp
namespace akseq::codec::n64 {

// The measured envelope of a script, in seconds, at full scale 0..1 — the same shape the hub lane wants.
struct MeasuredEnvelope {
  double attackSeconds = 0.0;
  double decaySeconds = 0.0;
  double sustainLevel = 0.0;
  double releaseSeconds = 0.0;
  bool hangs = false;          // the script holds at a level instead of reaching zero (ADSR_HANG)
  double residualMs = 0.0;     // |measured(script) - measured(PSX choice)| over the first N ms
};

// Script (points encoded as the bank stores them) + decay index -> seconds.
[[nodiscard]] MeasuredEnvelope measureN64Envelope(std::span<const std::uint8_t> script,
                                                  int decayIndex);

// Pick the 8 PSX ADSR fields whose MEASURED segment times best match `want`; reports saturation when the
// requested time is slower than the PSX can express (the "release cuts sharp" class of defect, docs/121
// §8.4). `saturated` is counted by the importer and named in the report.
struct PsxEnvelopeChoice { std::array<std::uint8_t, 8> fields{}; bool saturated = false;
                           double residualMs = 0.0; };
[[nodiscard]] PsxEnvelopeChoice choosePsxEnvelope(const MeasuredEnvelope& want);

}  // namespace akseq::codec::n64
```

`measureN64Envelope` needs the decay-table law — docs/166 §4.5/§7.2 give the SCRIPT format and the
sentinel semantics but not yet the per-index rate table [? — docs/165 §7.4 gives the SM64 law; docs/166 does not state the OoT per-index table]; until it is
stated the function takes the decay
rate as a parameter (`decayRateFromIndex`) and the *caller* is what the docs supply — the test pins the
residual bound and the saturation flag against an in-test table, and the report says the law is the format
doc's. The script semantics themselves are settled: `EnvelopePoint {s16 delay, s16 target}` with
`0 disable / -1 hang / -2 goto / -3 restart` [C: docs/166 §4.5, §7.2].

### 167.2.7 `n64_import.h` — the model mapping and the result

```cpp
namespace akseq::codec::n64 {

struct N64ImportOptions {
  bool mergeEmptyTracks = true;               // mirrors ImportOptions
  int maxModelTracks = codec::akao::kMaxModelTracks;   // 64
  // HOW A CHANNEL'S LAYERS BECOME MODEL TRACKS. `Flatten` gives every (channel, layer) with notes its own
  // model track (the model is monophonic per track; layered notes overlap, so they cannot share one).
  // `FirstLayerOnly` keeps one track per channel and REPORTS the other layers' notes as dropped. Default
  // Flatten: silence is worse than a track count.
  enum class LayerPolicy : std::uint8_t { Flatten = 0, FirstLayerOnly = 1 };
  LayerPolicy layerPolicy = LayerPolicy::Flatten;
  N64BankOptions bank{};
  // The set/ROM layer's own description of the ABI, when it knows it better than detection does.
  MmlAbiId abi = MmlAbiId::Unknown;
};

struct N64ImportStats {
  int sourceChannels = 0, sourceLayers = 0, sourceCommands = 0;
  int keptTracks = 0, droppedTracks = 0, droppedLayerNotes = 0;
  int notes = 0, ties = 0, rests = 0, emittedEvents = 0;
  int tempoEvents = 0, transposeEvents = 0;
  int callExpansions = 0, loopPasses = 0, jumpsFollowed = 0, unknownCommands = 0;
  int programs = 0, samples = 0, sampleBytes = 0, encodedSampleBytes = 0;
  int drumHits = 0, keySplitRegions = 0, sfxInstruments = 0;
  int programSwitches = 0;      // baked 0xA1 per resolved (program, key) pair
  int volumeEvents = 0, expressionEvents = 0, panEvents = 0, reverbSendEvents = 0;
  int pitchBendEvents = 0, vibratoEvents = 0, adsrEvents = 0, adsrSaturated = 0;
  int priorityEvents = 0;       // counted, NOT modelled: see §167.4 G2
  int velocityBakedNotes = 0;   // velocity -> expression bake, §167.6
  int loops = 0;
  int droppedEvents = 0;
  double sequenceSeconds = 0.0;
  std::vector<std::string> diagnostics;   // deterministic English; every gap appears here
  void note(std::string text);
};

struct N64Import {
  codec::akao::Sequence sequence;     // driver = SourceDriver::Akao (the canonical model, §167.2.10)
  play::AkaoBank bank;
  N64ImportStats stats;
  std::vector<N64TranscodedSample> samples;
  std::vector<codec::akao::SourceInstrumentRow> instrumentRows;
  std::vector<int> programArtIds;
  MmlSequence mml;                    // the neutral decode, kept for provenance/report
  MmlAbiId abi = MmlAbiId::Unknown;
  std::string bankLabel;              // "N64 soundfont bank (2 soundfonts, 40 articulations)"
  std::string versionText;            // "N64 MML (sm64 ABI)", "N64 MML (oot ABI)"
  std::string gameName;               // from the set/ROM layer, empty when unidentified
  bool hasBank = false;
};

// THE IMPORT. The set image is the loader's bundle (§167.2.8); `sequenceSpan` and `soundfontSpans` are
// resolved by the set layer, so this function is a pure function of bytes.
[[nodiscard]] base::Result<N64Import> importN64Set(const N64SetImage& set,
                                                   const N64ImportOptions& options = {});
// A sequence-only import for the parser increment (N1): no bank, `bankLabel` says so, the model plays
// nothing but its structure is checkable. N1's acceptance uses this; N2 replaces it in the product path.
[[nodiscard]] base::Result<N64Import> importN64SequenceOnly(std::span<const std::uint8_t> sequence,
                                                            MmlAbiId abi,
                                                            const N64ImportOptions& options = {});

}  // namespace akseq::codec::n64
```

### 167.2.8 `n64_set.h` — the set image (the one container this family needs)

An extracted N64 set is **several kinds of blob**: the sequence, the game's descriptor tables (the
AudioTables plus `gSequenceFontTable`), one or more soundfonts, one or two sample banks, and (for the SFX
path) the SFX list — which for the Zelda64 ABI lives *inside* each soundfont [C: docs/166 §7.2]. The driver
contract hands a driver **one** byte span [C: `core/include/akseq/driver/driver.h:56-71`]. The design's
answer is a *loader-built* container, in memory, never written to disk — the same move the PSF family's
`flatten` makes for a 2SF, one level up:

```
N64SetImage (built in memory by the loader; little-endian, 4-byte aligned)
  "N64S"  u32 version=1  u32 blobCount  u32 abiHint (MmlAbiId)  u32 flags
  per blob:  u32 kind  u32 offset  u32 size  u32 reserved
             kind: 0 sequence, 1 audio descriptor tables, 2 soundfont, 3 sample bank,
                   4 SFX table (when a game keeps one apart from its fonts), 5 engine table (provenance)
  ... blob payloads, each at its own offset; all offsets relative to the image start
```

The **descriptor-tables blob (kind 1)** carries the decoded AudioTable entries (each entry's
`romAddr`/`size`/`medium`/`cachePolicy`/`shortData1/2/3` [C: docs/166 §3.1/§3.2]) plus the flat
`gSequenceFontTable` list [C: docs/166 §3.4]. It is what lets `n64_bank` know a soundfont's record counts
and sample banks (§167.2.5), and what lets the importer resolve a sequence's fonts without the ROM.

```cpp
namespace akseq::codec::n64 {

enum class N64BlobKind : std::uint32_t {
  // The game's decoded descriptor tables: the AudioTable entries + gSequenceFontTable [C: docs/166 §3].
  AudioTables = 0,
  Sequence = 1,
  Soundfont = 2,
  SampleBank = 3,
  SfxTable = 4,      // when a game keeps its SFX apart from the fonts; empty for the Zelda64 ABI
  EngineTable = 5,   // provenance (dmadata row, version id, symbol addresses) - never parsed for music
};

struct N64SetBlob {
  N64BlobKind kind = N64BlobKind::Sequence;
  std::uint32_t offset = 0;   // into the set image
  std::uint32_t size = 0;
  std::string name;           // the source's own name when it has one (a game table's asset name)
};

struct N64SetImage {
  std::vector<std::uint8_t> bytes;        // the built bundle; the driver reads only this
  MmlAbiId abiHint = MmlAbiId::Unknown;
  std::string sourceName;                 // "Super Mario 64 (USA)", "extracted: <dir>", ...
  std::string locatorNote;                // how the spans were found/validated (report text)
  std::vector<N64SetBlob> blobs;
  [[nodiscard]] std::span<const std::uint8_t> blob(N64BlobKind kind, int index = 0) const;
};

// Build a set image from an extracted directory: the caller names the file roles (or the directory
// layout rules the format doc establishes), the loader reads them and packs them.
[[nodiscard]] base::Result<N64SetImage> buildSetFromExtractedFiles(
    const std::filesystem::path& directory, MmlAbiId abiHint, std::string* detail = nullptr);

// Parse an already-built set image (a `.8CT` native anchor or another caller's bytes). Rejects a bad
// magic, an out-of-range blob table, overlapping/truncated blobs and a version it does not know, by name.
[[nodiscard]] base::Result<N64SetImage> parseSetImage(std::span<const std::uint8_t> bytes);

}  // namespace akseq::codec::n64
```

**Why not extend `InputBytes` instead** (the alternative the prior note raised): a companion-span field on
`InputBytes` is a contract change every third-party driver inherits and every test that builds an
`InputBytes` must fill [C: `core/include/akseq/driver/driver.h:56-71` is the whole contract surface]. The
set image keeps `InputBytes::image` honest ("the whole input is these bytes"), gives the ROM path and the
extracted path **one** input type, and makes the whole family testable with a `std::vector<std::uint8_t>`.
The cost is a loader: ~430 LOC including its own refusals, which the ROM path needs anyway to glue located
spans. **[D-2, DECIDED by the Lead 2026-11-08 — §167.11.1 records Q1]**

`n64_set` deliberately does **no** format parsing: it copies spans and validates the envelope. Every
format fact stays in `mml_seq`/`n64_bank`.

### 167.2.9 `n64_rom.h` — byte order and the locator

```cpp
namespace akseq::codec::n64 {

enum class N64RomOrder : std::uint8_t { Unknown = 0, Z64 = 1, V64 = 2, N64 = 3 };

// The header probe. Only the 4 magic bytes plus a handful of plausibility fields are read; the locator
// (below) is a separate, more expensive step that only `read()` runs.
//
// THE MAGIC TABLE IS MEASURED, NOT ASSUMED [C: docs/166 §2.1]:
//   80 37 12 40 = .z64 (big endian, the console's own)
//   37 80 40 12 = .v64 (16-bit byteswapped)   <-- the local OoT fixture is this one
//   40 12 37 80 = .n64 (32-bit word-little-endian)
// The header also carries the game code at 0x3B..0x3E and the version byte at 0x3F; docs/166 §2.1's
// identification rule is "normalise, MD5, look the hash up in the decomp's version table", never the
// file name.
struct N64RomProbe {
  N64RomOrder order = N64RomOrder::Unknown;
  std::string gameCode;        // header 0x3B..0x3E, e.g. "CZLE" [C: docs/166 §2.1]
  std::string title;           // the header's own title text, sanitized, when present
  std::uint32_t clockRate = 0;
  std::uint32_t entryPoint = 0;
};
[[nodiscard]] N64RomProbe probeN64Rom(std::span<const std::uint8_t> image) noexcept;

// Normalise to .z64 order (big-endian) in a new buffer. The original bytes are kept by the caller (the
// native anchor): a probe must never mutate the user's image [C: docs/166 §2.1 - the fixture was converted
// on a scratch copy]. Swaps: .v64 = adjacent byte pairs, .n64 = reverse each 4-byte word.
[[nodiscard]] std::vector<std::uint8_t> normaliseN64Rom(std::span<const std::uint8_t> image,
                                                        N64RomOrder order);

// YAZ0: Zelda64 retail ROMs are a collection of Yaz0-compressed files described by a per-version dmadata
// table [C: docs/166 §2.2], so the locator must decompress before it can walk the audio segments. Kept in
// its own unit (like a container codec) so it is testable with the doc's own algorithm and refusals.
struct Yaz0Stats { std::uint32_t decompressedBytes = 0; int copies = 0; int literals = 0; };
[[nodiscard]] base::Result<std::vector<std::uint8_t>> yaz0Decompress(
    std::span<const std::uint8_t> blob, Yaz0Stats* stats = nullptr);

// The locator: from a normalised image, follow the game's own tables (dmadata -> the four audio segments
// -> AudioTables -> sequence/font/bank spans), validate every candidate BY DECODE, and build the same set
// image the extracted path builds. The "scan" fields exist only for the fallback path (§167.8.2).
struct N64LocateOptions {
  MmlAbiId abiHint = MmlAbiId::Unknown;
  bool requireEveryBlob = true;    // false reports a partial set instead of refusing (research mode)
  std::uint32_t maxScanBytes = 64u * 1024u * 1024u;
  // Where the four descriptor tables are: per-version symbol addresses [C: docs/166 §2.4]. Empty = the
  // locator must find them (fallback); the product path supplies them from the version table docs/170
  // publishes.
  std::array<std::uint32_t, 4> descriptorTableAddresses{};
  // The dmadata offset for this version [C: docs/166 §2.2: 0x7430 for OoT ntsc-1.1, MM values in the doc].
  std::uint32_t dmadataOffset = 0;
};
[[nodiscard]] base::Result<N64SetImage> locateN64Set(
    std::span<const std::uint8_t> normalisedRom, const N64LocateOptions& options,
    std::string* detail = nullptr);

}  // namespace akseq::codec::n64
```

The locator is the highest-uncertainty component and is **ranked after** the extracted path in docs/168
(N5) for exactly that reason, but the uncertainty has shrunk: docs/166 §2 gives the complete recipe for the
Zelda64 titles (byte order → `dmadata` per-version offset → Yaz0 decompression → the four DMA segments →
the descriptor tables at per-version symbol addresses), and docs/170 owns the census/other titles. Every
candidate is still validated by running the decoder, never by trusting an offset (the rule that saved the
NDS container: "signature plus validation, never a fixed offset" [C: docs/121 §1.5]); the structural scan
survives only as the fallback for a title the census does not name. Its **cheap** predicate for `canRead`
is only the byte-order magic; the expensive walk happens in `read()` [C: docs/84 §2 "canRead MUST be cheap
and structural"].

### 167.2.10 How the model tracks are formed (the layer policy)

The model is **monophonic per track** and the Player's tracks map to voices. The MML machine gives each
channel up to four layers, whose notes may overlap. The design's default: **every (channel, layer) that
actually carries notes becomes one model track**, in (channel, layer) order, capped at
`kMaxModelTracks` (64) with the overflow counted and named. Consequences and why they are acceptable:

* A 16-channel song with a layer used on three channels yields 18–19 tracks, not 16; the ff9 target's
  model ceiling is 32 (`kV3MaxTracks`) and the PS1 playback profile has 24 voices, so the first cut is
  fine and the import reports any song beyond those numbers instead of silently dropping notes.
* The **voice allocation** stays the driver row's `OneToOne` shape, with `{16, 512 KiB, 16}`-style figures
  like the NDS rows, until a real multi-layer file is measured; an import that exceeds 16 tracks reports
  that the row's figures are the source's own ceiling, not the model's. **[Q2 — accepted as recorded by the
  Lead, 2026-11-08: `Flatten` + report is the policy; the catalogue figures stay the source's own.]**
* `FirstLayerOnly` exists for the case where a fixture shows layers are echo/decoration only; it is not
  the default because dropping notes is worse than a higher track count.

**How the import sets `Sequence::driver`, and what Song Info shows** (the Q3 decision's one-sentence
answer, sanity-checked against the tree). `SourceDriver` has four values — `Akao = 0`, `Nes = 1`,
`NinSnes = 2`, `SuzukiSnes = 3` [C: `core/include/akseq/codec/akao/akao_seq.h:201-215`] — and the nearest
shipped precedent for a **canonical-model import** is the NDS importer, which sets
`out.sequence.driver = codec::akao::SourceDriver::Akao` [C: `core/src/codec/nds/nds_import.cpp:980`] while
the source's identity lives outside the enum: the catalogue row (its `AkaoVersion`) and
`ImportedSong::sourceDriverId` [C: `core/include/akseq/driver/driver.h:90-92`]. The N64 import does the
same: **`sequence.driver = SourceDriver::Akao`** (the documents' events are canonical AKAO opcodes, which is
what makes the ordinary edit primitives and the existing AKAO projection apply), and
`ImportedSong::sourceDriverId` is the N64 catalogue id (`"n64sm64"` / `"n64oot"` / `"n64mm"` / `"n64"`),
with `ImportedSong::versionText` = `"N64 MML (sm64 ABI)"` and the shell stamping `driverId_` from it.
**Song Info therefore shows the N64 row's own title and the badge `N64 MML`** — the badge resolves
through the display driver id (`facts_.currentDriverId`, else `facts_.driverId`) →
`config::driverById(...)` → `akaoVersionDisplayName(driver->akaoVersion)` [C: `ui/song_panel.cpp:908-933`],
exactly as an NDS song shows `NDS SDAT/SSEQ` while its `Sequence::driver` is `Akao`. The internal enum value
never reaches the UI; the catalogue row does. **Lossy at the model boundary:** the canonical model cannot
carry an MML opcode or a source construct the vocabulary lacks, so every such fact is counted in
`N64ImportStats` and in the hub fidelity ledger (§167.4), and a future native path can attach a source-byte
anchor (§167.10) without changing this contract.

**One more structural loss to name:** the model has no call/return and no per-channel branch; the flow is
expanded at import (the deterministic-flow rule, docs/120 §120.3.1). A **self-modifying** sequence — a
real property of this family [C: docs/166 §5.1/§4.7] — cannot be expanded statically: the decoder refuses the affected
channel **by name** (not a guess), counts it, and the import continues with the rest. That is a named gap
(§167.4 G7).

### 167.2.11 `n64_sfx.h` and the SFX catalogue

See §167.7; the module exposes `listN64SoundEffects(...)` returning `collection::SongCatalog`-ready rows and
`decodeN64SoundEffect(...)` returning the same `N64Import` shape, so the shell's SFX tab path is the one
docs/124 D2/D3 established (an effect is decoded into the same result type as a song and opened through
the same downstream path [C: docs/124 §124.1 D3, `core/include/akseq/collection/song_catalog.h:32-90`]).

---

## 167.3 Exact insertion points in the tree

**Every line number below was verified against the working tree on 2026-11-08 while writing this section**
(the tree is shared and moves; an anchor is a claim with a date). Format: `path:line` — what it is — what
changes. Rows tagged **[D-1]** follow from the canonical-model decision (§167.2.10); a row tagged
"alternative" is only executed if the Lead later reverses the Q3 decision (canonical model, §167.11.1).

### 167.3.1 The input-driver contract, detection and registration

| Site | What it is today | Change |
|---|---|---|
| `core/include/akseq/driver/driver.h:44-53` | `InputKind` — `PsfImage`, `SpcSnapshot`, `RomImage`, `ModuleFile`; `RomImage` is **claimed by no registered driver** (NES/SNES ROMs bypass the registry) | add `SetImage = 4` with a comment: "a loader-built bundle of a source's own blobs (§167.2.8); no load address, no overlay; the N64 family is the first" |
| `core/include/akseq/driver/driver.h:56-71` | `InputBytes` (image/loadVma/kind/path/overlayVma/overlay) | unchanged — the set image *is* `image`; no contract extension (§167.2.8 explains why) |
| `core/include/akseq/driver/driver.h:73-81`, `:84-124` | `ImportOptions`, `ImportedSong` (+ `instrumentModel`, `velocities`, `versionText`, `songName`) | no change; the N64 driver fills `bankLabel`, `report`, `versionText`, `instrumentModel` — the IT precedent for the instrument list [C: `driver.h:96-117`] |
| `core/include/akseq/driver/driver.h:126-137` | `InputDriver` (`id`, `version`, `kind`, `canRead`, `read`) | new adapter class in `builtin_inputs.cpp` (below) |
| `core/src/driver/builtin_inputs.cpp:11-18` | includes of the built-in importers | add `#include "akseq/codec/n64/n64_import.h"` and `n64_set.h`/`n64_rom.h` |
| `core/src/driver/builtin_inputs.cpp:250-294` | the NDS adapter block (the shape to copy: one class, N ids, structural game id) | add a `N64InputDriver` class after this block, before the FFX block at `:296` |
| `core/src/driver/builtin_inputs.cpp:362-376` | `builtinInputDrivers()` — **detection order**; the comment at `:362-371` states the rule (structural before general, ff7 last) | add the N64 row **before `kFf7`** (it is a `RomImage`/`SetImage` claim that a PSF image can never satisfy; position only avoids paying for it). Insert at the end of the initializer at `:374`: `..., &kN64Rom, &kN64Set, builtinItInputDriver(), &kFf7}` |
| `core/include/akseq/driver/registry.h` (`detectInputDriver`, `registerBuiltinDrivers`, `inputDrivers`) | first-registered-claims; built-ins register statically | no change; the two N64 drivers register through the same call |
| `core/src/driver/registry.cpp` | `registerBuiltinDrivers()` iterates `builtinInputDrivers()` | no change |

**The detection predicate**, in the contract's terms [C: docs/84 §2 "cheap and structural; never calls
read()"]:

* `kN64Set` (`InputKind::SetImage`): parse the set-image envelope only — magic `"N64S"`, version, a blob
  table that lies inside the image, a sequence blob present. No sequence decode, no bank parse.
* `kN64Rom` (`InputKind::RomImage`): the 4 byte-order magic bytes at the header offset, plus the
  plausibility fields the probe reads (entry point in the cartridge's mapped range, a non-zero clock
  rate); the ABI is **not** decided here (the locator decides it in `read()` from the tables it finds),
  and a `.z64` whose audio cannot be located is refused in `read()` by name.

### 167.3.2 InputKind and the ROM route

`InputKind::RomImage = 2` exists and is documented as "a cartridge ROM" [C: `driver.h:47`]; no driver
claims it. The N64 driver is the **first registered ROM-family driver**, which means the shell's existing
extension-based routing must learn the three extensions and hand the bytes to the registry
(`detectInputDriver`) instead of keeping a private `openROM` for them. The route decision is:

1. The shell's file-card dispatch (`.z64/.v64/.n64`) calls a new `openN64Rom()` which reads the file and
   then asks `detectInputDriver()` with `InputKind::RomImage` — the same interface a third-party driver
   would use [C: `ui/it_preview.h:44-51` is the precedent: the IT preview hands bytes to the registry as
   `InputKind::ModuleFile` rather than calling the decoder directly].
2. The extracted-set path is a **CLI/headless route first** (`psfinfo --n64-import <dir>`, §167.3.12) and a
   shell route later: a directory cannot be an `InputBytes`, so the loader builds the set image and hands
   it in as `InputKind::SetImage`. N4 in docs/168 is this increment.
3. `RomImage`'s `loadVma` is 0 [C: `driver.h:58-60`] — the N64 probe must not assume a load address; the
   cartridge header's entry point is provenance only.

### 167.3.3 The `SourceDriver` extension — **decided: not needed on the chosen route** [D-1]

**Decision (Lead, 2026-11-08, Q3 approved):** the N64 import lands in the canonical AKAO model, so
`Sequence::driver` stays `SourceDriver::Akao`, and this subsection exists to record the rejected
alternative's full cost — not as an open question.

The model decision (§167.2.10) keeps `Sequence::driver = SourceDriver::Akao`, so **no enumerator is added,
no switch site changes, and no bridge is needed**. That is the single biggest saving in this design, and
the alternative's cost is worth stating so the decision is auditable:

| Alternative-route site | What would change |
|---|---|
| `core/include/akseq/codec/akao/akao_seq.h:201-215` | add `N64Mml = 4`; `Sequence::driver` at `:292` then carries it |
| `core/src/edit/source_notes.cpp:185-187` | `isSourceByteDocument` (`:37` in the header) must claim N64Mml — **unlocks** the generic note primitives |
| `core/src/edit/effect_lanes.cpp:799-800`, `:1421-1422`, `:2013` | the driver-aware lane reader and the effect-node walk need an N64 dialect |
| `core/src/edit/source_effects.cpp:23`, `:85-90` | the source-effect add/delete table (opcode per effect per dialect) |
| `core/src/hub/source_byte_projection.cpp:37-40`, `:64-66`, `:150`, `:331` | driver-name mapping and the projection's driver dispatch (note: a source-byte *family* projection, 578 LOC, would be a fourth family in it) |
| `core/src/hub/source_byte_effect_bake.cpp:71` | the bake's driver refusal lists |
| `core/src/hub/project_hub.cpp:48-50` | `.8CT` HUB0 dispatch (`NinSnes || SuzukiSnes` branch) |
| `core/src/view/score_effects.cpp:28-29`, `:128-132` | the Score view's effect family labels |
| `ui/playback.cpp:1873`, `:1892` | the two source-byte → model **bridges** at load time; N64 would need a third (~300-500 LOC of conversion) |
| `ui/effect_rack_view.cpp:1393`, `:1570`, `:4192`, `:5476` | the rack's source-byte branches |
| `ui/shell.cpp:6012`, `:6114`, `:8673`, `:9017`, `:21682`, `:29388` | the shell's `driver != Akao` guards (export/hex/edit refusal paths) |
| `core/src/driver/builtin_outputs.cpp:78`, `:122`, `:364`, `:948`, `:1022` | every writer refuses/accepts by `SourceDriver`; a non-Akao N64 document must be **baked** to the AKAO vocabulary before any export — work that the canonical-model landing already does once at import |

**Trigger to revisit:** if a future increment adds a native MML *writer* (docs/168 O2) and the Lead rules
that byte-faithful source preservation in the event stream is required for it, then (and only then) the
source-byte route is the right shape and the table above is its work list. The `.8CT` native anchor
already keeps the source bytes, so the writer can re-read them from the anchor in the canonical route
(§167.10) — that is the argument that keeps the enumerator out of v1.

### 167.3.4 Source-byte edit primitives — free on the chosen route

Because the model is canonical, the **ordinary AKAO edit primitives apply unchanged** (move/key/duration/
insert/delete/split, and the effect rack's typed nodes) — the same code path an FF7 document uses. The
source-byte primitives (`source_notes.h:36-86`, implementations `source_notes.cpp:185-499`) are only
needed by the rejected alternative: `isSourceByteDocument` would gate them [C: `source_notes.h:37`], and
`N64Mml` would need arms at `source_notes.cpp:186`, `:289`, `:413`, `:499` for the NES-style note-off
semantics. **Nothing to do on the chosen route**; named here so the plan does not list work that does not
exist.

### 167.3.5 The hub adapter

| Site | Change |
|---|---|
| `core/include/akseq/hub/n64_projection.h` (**new**, ~90 LOC) | `N64ProjectionOptions`/`N64ProjectionResult` + `projectN64Sequence(sequence, bank, options)`. The options are the `PsxProjectionOptions` shape [C: `core/include/akseq/hub/psx_projection.h:31-46`] plus the N64-specific facts the projection must report: the ABI id, the MML flow stats (calls/loops expanded, layers flattened), the priority-event count, the static-bend count. |
| `core/src/hub/n64_projection.cpp` (**new**, ~270 LOC) | calls the **existing** AKAO projection (`projectPsxSequence`, `core/include/akseq/hub/psx_projection.h:44`; the shared walk is `projectCommon` at `core/src/hub/akao_projection.cpp:60`) and appends the N64 gap lines (§167.4). It does **not** re-walk notes/timing: a second walker would be a second set of note-count bugs. |
| `core/src/hub/project_hub.cpp:48-90` | the `.8CT` HUB0 dispatch gains one branch before the `else` at `:86`: `else if (isN64Source(project.sourceDriver)) { N64ProjectionOptions ...; json = hubScoreToJson(projectN64Sequence(...).score); }`; `isN64Source` is the id list (`{"n64", "n64sm64", "n64oot", "n64mm"}`-style, §167.3.8) |
| `core/include/akseq/hub/source_byte_projection.h` | **no change** — N64 is not a source-byte family on this route |

The adapter's **contract** is the same as every other adapter's: it reports what the source has and what it
cannot represent; the planner writes the per-target fidelity map (docs/154 D-hub-3; `planner.h:1-21`). Every
named gap in §167.4 is an adapter report line, never a zero [C: `source_byte_projection.h:11-32` states the
same rule for its families].

### 167.3.6 `.8CT` HUB0 dispatch and the native anchor

| Site | Change |
|---|---|
| `core/src/hub/project_hub.cpp:86-90` | the `else` that returns "no hub adapter can regenerate source '<id>'" is where the new N64 branch lands; without it a reopened N64 project cannot regenerate HUB0 and Save Project silently degrades |
| `core/include/akseq/project/project_file.h` / `core/src/project/project_file.cpp` | the `.8CT` v1 `NIMG` chunk already stores "the native image bytes + provenance header" [C: docs/155 §155.2] — for N64 the native image is the **set image** (§167.2.8), which keeps the sequence, soundfonts and sample banks. `project.sourceDriver` carries the N64 id; `project.sequence.driver` is Akao (canonical route). No format change. |
| `core/include/akseq/hub/editor.h:84-91` | `HubDocumentState` (`markEdited`, `canExportNativeByteExact`) is the anchor-staleness rule the exporter uses (§167.10) — reused as-is |

### 167.3.7 Player option seams (what an N64 session must set)

| Site | What it is | Change |
|---|---|---|
| `core/include/akseq/play/player.h:168` | `PlayerOptions` | no struct change for v1 |
| `core/include/akseq/play/player.h:188`, `core/src/play/player.cpp:244`, `:288`, `:320`, `:1670` | `allocation` (`OneToOne` / `OneToOneWithReleaseAlternation` / `LowestPriority`) and its implementation | the N64 **catalogue row** picks the policy (§167.3.8); no code change |
| `core/include/akseq/play/player.h:247`, `player.cpp:184`, `:2001` | `reverbSupported` gates the reverb cue; keyed on the **target** driver at `ui/playback.cpp:2469` and `ui/shell.cpp:12799` | **no change**: an N64 source through ff9 has reverb hardware, so the model's `0xC2` sends sound (§167.0 item 9). Do **not** add `"n64"` to `driver.h:283-285` — that list is for target drivers with no reverb unit, and N64 is not a target. |
| `core/include/akseq/play/player.h:324`, `player.cpp:342`, `:3443`, `:3705-3788` | `noteVelocityLane` and the per-voice velocity scalar | **no change for v1**: velocity is **baked** at import (§167.6), because the owner's ruling enables the Velocity tab for IT only [C: `driver.h:110-117`]. If the owner extends it to N64, the flag flips and the import stops baking — one report line changes. |
| `core/include/akseq/play/player.h:304`, `player.cpp:1363-1376` | `polyphonicTracks` (multiple voices per track) | **not needed**: the layer policy gives each overlapping stream its own model track (§167.2.10), which is simpler than teaching the Player polyphony for this family |
| `core/include/akseq/play/player.h:311` | `sustainEnabled` + the model's sustain-pedal event (`akao_seq.h:94`, `:156-158`) | available if the ABI's sustain command turns out to be a pedal; otherwise it is a level state and is mapped per §167.4 |
| `core/include/akseq/play/player.h:199` | `hardwareVoices` | the SNES path uses it to cap voices; N64 stays at the profile default (24) |

### 167.3.8 The driver catalogue (registry, names, order, targets) — the compile-forced set

| Site | What it is | Change |
|---|---|---|
| `core/include/akseq/config/driver.h:97-161` | `AkaoVersion` enum (last value `ImpulseTracker = 44` at `:160`) | add **`N64Mml = 45`** with the family comment ("NOT an AKAO version in either series; source-only; family None") |
| `core/include/akseq/config/driver.h:173-205` | `akaoVersionFamily()` exhaustive switch | `case AkaoVersion::N64Mml:` joins the `return AkaoVersionFamily::None;` group (`:189-200`) |
| `core/include/akseq/config/driver.h:398-713` | `kDrivers[]` — **release-ordered groups** (NES → SFC/SNES → PSX → PS2 → NDS → PC); group contiguity is a static assert at `:1127` | insert the N64 block **between the PSX group and the PS2 group** (hardware first release: PSX 1994-12 < N64 1996-06 < PS2 2000-03; docs/164 records the ordering rule [C: `config/driver.h:380-397`]). Rows: `{"n64sm64", ..., {16, 512 KiB, 16}}` (SM64, released 1996-06-23), `{"n64oot", ...}` (OoT, 1998-11-21), `{"n64mm", ...}` (MM, 2000-04-27), plus a generic `{"n64", ...}` row exactly as the NDS generic row exists [C: `:672-678`]. Status `Future` until N3/N4 ship, `Current` only when the row plays (§167.3.11) |
| `core/include/akseq/config/driver.h:717` | `kDefaultDriverId = "ff7"` | no change |
| `core/include/akseq/config/driver.h:742-749` | `driverChipLabel` derives from the budget | no change: an N64 row's `aramBytes = 512 KiB` makes the ARAM pane say PSX, which is the truth of what plays it (the NDS rows' rule, `:653-662`) |
| `core/include/akseq/config/driver.h:767-791` | `driverSystemName` (exhaustive switch; a missing case is a build error via `allSystemsAreNamed` at `:1124`) | `case AkaoVersion::N64Mml: return "N64";` |
| `core/include/akseq/config/driver.h:839-863`, `:874-898` | `akaoVersionName` / `akaoVersionDisplayName` | `"N64 MML"` / `"N64 MML"` (no AKAO prefix — the NDS row's pattern) |
| `core/include/akseq/config/driver.h:917-955` | `kSourceOutputTargets[]` (source → default output target) | add the N64 rows → `ff9`, the source-only default (the user's conversion default, docs/104 §6.3); `preferredTargetsAreKnown` at `:1108-1115` + static assert `:1146` enforce |
| `core/include/akseq/config/driver.h:1121-1149` | the static asserts | four of them fire for a new row and are the cheap proof the catalogue edit is complete: `allSystemsAreNamed` (`:1124`), `systemGroupsAreContiguous` (`:1127`), `preferredTargetsAreKnown` (`:1146`), `budgetsAreSane` (`:1023` — a `Current` row needs a non-zero `aramBytes`) |
| `tests/driver_registry.cpp` | pins the id order and the system words (per docs/164) | extend the pinned arrays; the test is the second half of the compile-forced proof |
| `core/src/config/instrument_standard.cpp:489-494` | `kProfiles[]`; `profilesCoverTheRegistry()` at `:521-527`, static assert at `:608-610` | add `kN64` (see §167.3.9) |
| `core/src/edit/tempo_range.cpp:18-77` | `maxTempoFor()` — exhaustive `AkaoVersion` switch, no `default` (zero-warning build forces a case) | add `N64Mml` to the "model's own 16-bit period" group (`:47-60`): the session plays the canonical model, so the editor's ceiling is the model's; the MML BPM operand is not an edit field |
| `locales/en.txt:505`, `locales/ja.txt` | `driver.title.<id>` rows (e.g. `driver.title.nds` at en:505) | add `driver.title.n64`, `.n64sm64`, `.n64oot`, `.n64mm`; `--ui-strings` en+ja is a release gate (AGENTS §7) |
| `docs/driver-status.md` | the editable Help ▸ Driver Status list | one entry per N64 title when it reaches `Current` |

**Group position is DECIDED (Lead, 2026-11-08, Q4 approved): "between the PSX and PS2 groups by the
docs/164 hardware-first-release law (PSX 1994-12 < N64 1996-06 < PS2 2000-03)", with the system word
`"N64"` in `driverSystemName` and the compile-enforced static asserts
(`allSystemsAreNamed`, `systemGroupsAreContiguous`, `preferredTargetsAreKnown`,
`budgetsAreSane`) plus the pinned `tests/driver_registry.cpp` arrays moving with it.** One decision, one
commit, nothing else in the plan depends on it.

### 167.3.9 The instrument-standard profile (a build-enforced coupling)

`core/src/config/instrument_standard.cpp` must gain an N64 profile or the build fails
(`profilesCoverTheRegistry`, `:521-527`, asserted at `:608`). The template is the NDS profile `kCtDs`
(`:347-369`): a source-only target whose every effect is `Baked` (the AKAO commands the import emits),
with carrier text naming (a) the envelope conversion by measured time, (b) the reverb character gap G3,
(c) the priority gap G2. The `KeySplit` row follows docs/81 §81.2.3's law — "KeySplit is the multisample
capability; a driver without multisample support must bake it as program changes" [C: docs/81 §81.2.3] —
and the import bakes it (§167.5.3), so the row is `Baked 0xA1 ProgramChange per region` with the MML
carrier named. The compile-time check at `:597-605` ties the row to the registry's `multisample` flag; the
N64 row is `false`, so the row and the flag cannot disagree.

### 167.3.10 UI: file card, open route, Song Info

| Site | What it is | Change |
|---|---|---|
| `ui/shell.cpp:6934-6953` | `familyFilters` — every extension the card accepts, harvested into "All Supported" from the **last** parenthesis (`:6956-6978`) | add a family row `io.filter.n64Rom` (`*.z64 *.v64 *.n64`); the harvest picks it up automatically |
| `ui/shell.cpp:6991-7029` | the extension → loader dispatch chain (`.nes`→`openNesRom`, `.sfc`→`openRom`, `.spc`, `.8ct`, `.mid`, ISO, else `openSong`) | add a branch for the three N64 extensions before the `else` at `:7024` |
| `ui/shell.cpp:18008-18062` | `openNesRom` — the shape to copy: read bytes, probe, set the probe/document state, stamp `driverId_`, show the status line, then the Song List/picker | new `openN64Rom()` (~110-150 LOC) following it; the difference is that the decode happens through `detectInputDriver()`/`importN64Set` once a song row is chosen (the set is one image, so the ROM is located once and every song in it is a sequence span) |
| `ui/shell.h` | `openNesRom`/`openRom` declarations + the per-source state fields | new declaration + N64 probe/located-set state |
| `ui/io_dialogs.h:310-319` | the dispatch doc-comment ("`.nes` to `openNesRom`, `.sfc`/`.smc` to `openRom`, ...") — maintained by hand | add the three extensions and `openN64Rom` |
| `ui/shell.cpp:8673`, `:9017`, `:29388` etc. | AKAO-document guards (export/hex/edit refuse a non-Akao document) | **no change on the chosen route** (the document IS Akao); the alternative lists them (§167.3.3) |
| Song List / `collection::SongCatalog` | the two-tab list model [C: `core/include/akseq/collection/song_catalog.h:32-90`] | the N64 listing fills `music` with sequences and `soundEffects` with §167.7's rows; `driverId` from the probe |
| the five driver pickers | all iterate `config::drivers()` through `driverPickerLabel` [C: `ui/driver_picker.h:7-17`, `:36-50`]; a `Current` row appears everywhere automatically and a `Future` row appears in the New Song dialog only | **no change** — the N64 row's status is the whole control (that is why N6 flips it in the same commit as the working path) |
| `locales/en.txt:1099-1102`, `ja.txt` | the filter strings (`io.filter.snesRom = SNES ROM files (*.sfc *.smc)`, ...) | add `io.filter.n64Rom = N64 ROM files (*.z64 *.v64 *.n64)` in both languages; status strings `status.n64.*` for "not an N64 image", "no audio table located", "set incomplete" |
| Tooltips/help (`--ui-strings` catalogue, `ui/shell.cpp:11481-11639` is the string table region) | the strings gate walks a key list | add the new keys to the list the gate walks (`:11639` shows the driver-family map pattern) |

### 167.3.11 Where the status becomes `Current`

The registry row starts `Future` (the source is decodable but the build does not ship the path). It becomes
`Current` in the same commit that lands the user-visible path — the NDS round's staging [C: docs/121 §7.3
step 7], the FF4/FF5 lesson that a wrong `Future` reports the wrong hardware on a loaded song [C:
`core/include/akseq/config/driver.h:446-460`]. No import depends on the status; the *status depends on the
import*.

### 167.3.12 Build, tests, tools, data

| Site | What it is | Change |
|---|---|---|
| `core/CMakeLists.txt:294-301` | the NDS codec block in `AKSEQ_CORE_SOURCES` (four files, one comment each) | add one block after it (seven new .cpp files as the increments land), one comment per file stating what it is |
| `core/CMakeLists.txt:305-309` | `if(NOT AKSEQ_NO_CHIP)` block for the chip-dependent players | **not needed**: the N64 modules are model/bank code (the NDS modules are in the unconditional list too) |
| `tests/CMakeLists.txt:2107-2119` | the `nds_import` registration: `add_executable`, link `akseq_core`, `/W4 /permissive-`, `AKSEQ_DS_DIR` define, `SKIP_RETURN_CODE 3` | copy for `n64_import` with `AKSEQ_N64_DIR`; add `n64_bank`, `n64_rom`, `n64_sfx` the same way |
| `tools/psfinfo/main.cpp:1304-1318` | the usage text block that lists the headless routes | add `--n64-import <set-dir|rom> [song]`, `--n64-tracks`, `--n64-instruments`, `--n64-render` |
| `tools/psfinfo/main.cpp:5097-5162` | the NDS headless route (import → print census → `--nds-render`) — the shape to copy | the N64 route: build/locate the set → `importN64Set` → print the census the format docs quote → render through the Player |
| `.gitignore:62-69` | the console-ROM rule set (`*.sfc *.smc *.fig *.swc *.nes`; N64 is absent) | add `*.z64`, `*.v64`, `*.n64` — a ROM is one `git add -A` from history, the 2026-10-11 incident this rule exists for (AGENTS §9) |
| `.gitignore:150-162` | the NDS named-folder + extension block (`DS/`, `*.2sf`, ...) | add `Mario64N64/`, `Zelda64N64/` and any future `<game>N64/` by name (the fixture dirs already exist locally and are read-only user data) |
| `docs/README.md` | the index; "new documents take the next free number and get a row here in the same commit" [C: docs/README.md:34] | rows for 167/168 (the Lead's commit) |
| `docs/STATE.md` | current-state paragraphs | one paragraph per landed increment (the Lead owns it) |

### 167.3.13 What is deliberately NOT inserted

* **No output driver** for N64; no `OutputForm` value; no writer. The target is `ff9` by default
  (§167.3.8). The output-to-N64 estimate is docs/168 §168.11.4.
* **No hub schema change**: every lane this family can state has a v0 home (§167.4) and every one that has
  none is named a gap rather than added on speculation — the "a field is added only when a real source
  forces it" rule [C: docs/120 §120.3.2].
* **No `SnesEchoState` reuse, no PSX reverb preset from the source**: the N64 aux bus is neither object
  (§167.4 G3).
* **No committed game data of any kind**, no emulator, no oracle dependency (§167.9).

---

## 167.4 The `hub::HubScore` mapping, lane by lane

The canonical-model route means the projection is "AKAO model → hub", which the existing PSX adapter
already does well (`projectPsxSequence`, [C: `core/include/akseq/hub/psx_projection.h:44`]). The N64
adapter's real job is therefore the **source-side accounting**: what the import converted into the model,
what it approximated, and what it could not carry at all. The table below is that accounting, written
before any hub code exists so the gaps are named first.

Columns: **lane** (the source fact), **what the import lands in the model** (the canonical AKAO
vocabulary the hub then sees), **hub home** (the schema field, with its unit), **status** (native /
approximated / baked / dropped→gap), **format source** (docs/166 unless a pending doc is named).

| Lane | MML/Audioseq source fact | Model landing (canonical) | Hub home (field, unit) | Status | Format |
|---|---|---|---|---|---|
| **Notes** | a note command: pitch (6 bits in the opcode), then delay/velocity/gate per form | model note event: pitch-class/duration opcode byte, `duration`, `key` filled [C: docs/84 §2 "a decoder must fill duration and key"] | `HubNote.startTick/durationTicks/pitch` (MIDI + cents) | native; a `delay == 0` note's duration is **derived from the sample's loop end and the tempo** and is reported as an approximation when it cannot be resolved | [C: docs/166 §4.6] |
| **Note gate / ties / legato** | OoT/MM: `gateTime` is a percentage of the duration (release when `delay <= gateDelay`); SM64: `duration = gate*length/256` ticks [C: docs/165 §7.2]; `legato`/`nolegato` keep the sound across notes | gate shortened to the model note `duration`; ties for the ladder's long spans; `legato`/`nolegato` map to the model's **`0xD0`/`0xD1` LegatoOn/Off** (an FF7 V1_0 command the running driver really has [C: `config/driver.h:575-577`]) | `HubNote.durationTicks` (folded); legato has no hub lane (G14) | native / native (ties folded) | [C: docs/166 §4.6; docs/165 §7.2] |
| **Velocity** | the note command's velocity byte | **baked**: `0xA8 Expression` = `round(127 * (velocity/127)^2)` at the note — the squared law is docs/166's, the same one the NDS import used [C: docs/121 §4.6] | `HubNote.velocity` (0..1) present but not editable | baked (named) | [C: docs/166 §4.6] |
| **Tempo** | `tempo bpm:u8` (`tempo = bpm*48`) and `tempochg delta:s8` | `0xE8` period = `round(BPM * 214.998204)` [C: `akao_effect_map.h:108`; the NDS conversion `nds_import.cpp:460-462`]; a `tempochg` is projected as a tempo point when the resulting BPM is statable, else reported | `HubTiming.tempoMap` (tick, bpm); `ticksPerQuarter` stays 48 [C: `akao_seq.h:37`] | native (**1:1 grid confirmed** — 48 ticks/beat both sides) | [C: docs/166 §4.3, §5.1] |
| **Channel volume / expression / gain** | `vol`, `volexp`, UQ4.4 `gain`, sequence `vol`/`volscale` | `0xA3 Volume` / `0xA8 Expression` [C: docs/81 §81.2.3 ff7 row]; the UQ4.4 gain is folded into the volume bake | `HubControlPoint{Volume,Expression}` (0..1, `fadeTicks`) | native (fades approximated: `volmode`'s timer is a stepped bake) | [C: docs/166 §4.7, §5.1-§5.2] |
| **Pan** | channel `pan` 0..127 + `panweight` blend, layer `notepan`/`nodrumpan` | `0xAA Pan` for the channel value; a layer per-note pan has no model home → G9 | `HubControlPoint{Pan}` (-1..1) | native for channel pan; per-note pan dropped→gap G9 | [C: docs/166 §4.7, §4.6] |
| **Pitch bend (`bend`, `bendfine`)** | `bend` indexes a 256-entry **one-octave frequency table**; `bendfine` a **two-semitone** table; both multiply the layer's frequency scale | **no faithful home**: the model's note key is an integer semitone and its only pitch lane is a trajectory (`0xA4` slide), not a static offset. A bend that lands on a whole semitone is baked into the note key; any other value is **snapped and reported** (or dropped when snapping would be audible) | none: `HubPitchSlide` is a *trajectory*, not an offset → G5 | approximated/dropped→gap, counted | [C: docs/166 §4.7] |
| **Portamento** | `portamento mode, target, time` (752 measured OoT commands), five modes + a bit-7 special variant | the model's `0xA4` slide for the modes whose ramp is linear in semitones; the special/steps variants reported as approximated | `HubPitchSlide{endPitch, durationTicks}` [C: `hub_score.h:92-96`] | approximated (mode-dependent) | [C: docs/166 §4.6] |
| **Vibrato** | OoT/MM: `vibfreq`→`rate=x*32`, `vibdepth`→`depth=x*8`, `vibdelay`→`delay=x*16` [C: docs/166 §4.7]; SM64: same scale factors plus the documented per-tick law (one cycle = `1024/rate` ticks, depth `E*8/4096*0.925` octaves) [C: docs/165 §7.5] | `0xB4`/`0xB5`/`0xB6` arms (the model's software-LFO family) | `HubVibrato{delayTicks, rateHz, depthCents, shape}` [C: `hub_score.h:84-90`] | **SM64 is convertible** (`Hz = rate*240/1024`, cents from the octave-depth law); OoT/MM is approximated: the byte→internal-unit factors are docs/166's but its internal-unit→Hz/cents law is not stated yet [?], so the arm carries the internal-unit value and the report names the unit law unmeasured (the N-SPC precedent, docs/158 §158.5 item 3) | [C: docs/166 §4.7; docs/165 §7.5] |
| **Tremolo** | the ABI's volume-LFO command, if it has one | `0xB8`/`0xB9`/`0xBA` arms — the model's tremolo family exists [C: `player.h:1494`] | **no hub lane** (schema v0 has vibrato only) → G4 | model yes, hub no (named) | [C: docs/166 §5.2/§4.7] |
| **Reverb send + preset** | `reverb` channel send amount and `reverbidx` preset index | `0xC2`/`0xC3` on that track (the model's send); the preset index has NO home (the target's preset is the user's) | `HubControlPoint{ReverbSend}` (0..1) | native send; the bus character (G3) and the preset index (G3b) have no home | [C: docs/166 §4.7, §5.2] |
| **Loop** | `loop`/`loopend` (and the channel/layer delay counts) | one `0xC8`/`0xC9` loop pair per track when the pattern-pass form is decodable; counted passes | `HubTiming.loop` (single `HubLoop`) | partial: the hub has ONE loop, the source has one per channel → G6 | [C: docs/166 §4.1/§5.1] |
| **Instrument envelope** | the instrument's `(delay,target)` script + decay index | articulation `adsrFields[8]` chosen by **measured time** (§167.5.2) | `HubAdsrLane` (seconds) + the instrument's envelope carrier | approximated, saturation reported; the decay-table law is [?] | [C: docs/166 §4.5/§7.2] |
| **Envelope select** | channel `env` points at an envelope list; layer `env` too | one articulation per (sample, envelope) pair; `0xA1` selects (the NDS "one articulation per (art, composed envelope)" rule [C: `akao_source_instruments.h:4-10`]) | `HubTrack.envelopes` | native (as distinct articulations) | [C: docs/166 §4.5] |
| **Instrument key splits** | the instrument's normal range + low/normal/high TunedSamples | `0xA1 ProgramChange` per resolved (program, key) region — the law for any driver without multisample [C: docs/81 §81.2.3] | `HubInstrument.regions[].lowKey/highKey` | baked (named) | [C: docs/166 §7.2] |
| **Instrument operand space** | `0..0x7D` instrument, `0x7E` SFX list, `0x7F` drum list, `0x80..0x88` synthetic waves, `0xFF` channel instrument | per-kind bank bake (§167.2.5): instrument regions, SFX-list articulations, kit rows, **synthesised wave samples** | `HubInstrument` regions/`HubDrumRecord`; synthetic waves are `HubSample{encoding:"pcm_s16"}` (generated) | native-to-model; the synthetic-wave synthesis is a named approximation of the engine's generator | [C: docs/166 §7.2] |
| **Drums** | the soundfont's drum records (index = semitone, TunedSample, pan, envelope) | one appended kit articulation per drum key + `0xA1` per (program, key); `kPercussionProgramBase = 64` [C: `akao_bank.h:443`], the `buildSongDrumBank` convention [C: `play/song_drum_bank.h:94`] | `HubInstrument{Kind::Drum}` + `HubDrumRecord` | native-to-model; **per-note drum identity in a mixed track has no v0 home** → G8 | [C: docs/166 §7.2] |
| **Tuning / base note** | the TunedSample `f32` frequency scale (1.0 = base rate) | articulation `unityKey`/`fineTuneCents`, `storedRateHz` (§167.5.4) — the key↔rate law is [?] F13 | `HubSample.rootKey`, `tuneCents` | native once F13 is stated; reported meanwhile | [C: docs/166 §7.2] |
| **Sample identity / loop / size** | the soundfont sample record (codec, size in bytes, loop/book in the font, payload in the bank) | the transcoded PSX ADPCM payload; source size in `N64TranscodedSample.sourceBytes` | `HubSample{encoding:"psx_adpcm", sampleRate, encodedBytes (= SOURCE bytes)}` — the hub sample is the playback bank, the source size is reported (the `source_byte_projection.h:25-28` rule) | translated (named) | [C: docs/166 §7.2/§8.2/§8.5] |
| **Channel priority** | `notepri` packs two 4-bit priorities | **none**: no model opcode, counted as `priorityEvents` | **no hub field**, no `ChannelAllocation` value → G2 | dropped→gap, counted | [C: docs/166 §4.7] |
| **Aux-bus parameters** | the engine's global reverb bus and the reverb preset index | none | **no hub object**: the only song-level effect is the S-DSP echo [C: `hub_score.h:178-191`], which is a different hardware | dropped→gap G3/G3b | [C: docs/166 §4.7, §5.2] |
| **Filters** | `ldfilter`/`filter`/`freefilter` (8×s16 IIR coefficients; 2,646 B of filter section in OoT) | **none**: the model has no filter object and the Player's SPU model exposes no filter | none → G13 | dropped→gap, counted | [C: docs/166 §4.5] |
| **Transpose / random variation** | sequence `transpose`/`rtranspose`; `rand` (9 measured OoT uses) | transpose baked into keys; a **random** per-note variation cannot be baked statically | none → G10 | transpose baked; random dropped and counted | [C: docs/166 §4.7, §5.1] |
| **Sequence flow** | `call`/`jump`/`loop`/`dyncall`/`stseq`/`ldseq`/IO arithmetic | expanded at import (deterministic flow, docs/120 §120.3.1); a **self-modifying** stream (`stseq` writes its own code) is refused by name | `HubTiming.lengthTicks`, `HubLoop` | native-expanded / refused (G7) | [C: docs/166 §4.1, §4.7, §5.1] |
| **Engine I/O / messages** | the 8 sequence IO ports (`ldio`/`stio`/`subio`) and `runseq` (cross-player start) | not a music lane; the SFX path (§167.7) owns what is enumerable | none → G11 | dropped→gap | [C: docs/166 §4.7, §5.1] |
| **Volume mode / sustain** | `volmode`+timer (fade engine), `sustain` | volume mode folded into a **stepped volume bake**; `sustain` is an envelope-level override, not a pedal [C: docs/166 §4.7] | `HubControlPoint`; a sustain level has no hub lane → G4b | approximated | [C: docs/166 §4.7] |

**Every gap named, with what it costs and what would close it** (the docs/158 §158.5 style — recorded so
they are not silently papered over):

* **G1 — Per-note velocity has no editable lane outside IT.** The hub has `HubNote.velocity`, the model has
  the `NoteVelocities` side table, but the user's ruling enables the Velocity tab for Impulse Tracker only
  [C: `driver.h:110-117`; `player.h:312-324`]. N64 velocity is **baked** into expression and every import
  report says so (P1 in the NDS vocabulary [C: docs/121 §4.6]). Closing it is an owner decision, not a code
  decision: flipping `PlayerOptions::noteVelocityLane` + filling `ImportedSong::velocities` would make it an
  editable lane in the same commit that stops baking.
* **G2 — Channel priority / voice ordering has no home.** `notepri` packs two 4-bit priorities
  [C: docs/166 §4.7]. `HubTrack` has no priority field
  [C: `hub_score.h:107-119`] and `ChannelAllocation` has three values, none of which is the source's
  priority rule [C: `config/driver.h:210-220`]. The source's priority operand is **counted**
  (`stats.priorityEvents`) and the report names it. At ≤16 channels over the PS1 profile's 24 voices it is
  also unobservable in playback; it becomes real if the layer policy pushes a song past 24 tracks.
* **G3 — The N64 aux-bus character has no hub home.** The send is carried (`0xC2`), but the source's bus is
  a filter/delay network with its own wet law, while the hub's only song-level effect object is the S-DSP
  echo [C: `hub_score.h:178-191`] and the Player's reverb is the PSX preset network. The first cut therefore
  plays the send through the **target's** reverb preset and the report says the character is the target's,
  not the source's. **G3b:** the channel `reverbidx` is a *preset index* in the source's own reverb
  vocabulary [C: docs/166 §4.7]; it has no hub home either (the target's preset is the user's choice), so
  the index is counted and named. Closing both is a schema-v1 `HubAuxBus` (and a Player DSP), not a mapping
  tweak.
* **G4 — Tremolo (volume LFO) has no hub lane.** The model/Player have the `0xB8` family
  [C: `player.h:1494`]; schema v0 has only `HubVibrato`, so a tremolo command projects as a model arm and
  a **report line**, not a hub lane. G4b: **sustain** in this ABI is an envelope-level override (its
  handler sets the envelope pointer/decay index, the handler docs/166 §4.7 cites), not a pedal, so it is
  baked into the articulation's envelope choice and has no hub lane of its own.
* **G5 — A static pitch bend has no lane.** `HubPitchSlide` is one absolute end pitch plus a duration
  [C: `hub_score.h:92-96`]; a bend that holds a new centre for a while is an *offset*, not a trajectory.
  And the source's bend is not even a semitone offset: `bend` indexes a **256-entry one-octave frequency
  table** and `bendfine` a **two-semitone** table, so both are continuous pitch multipliers
  [C: docs/166 §4.7]. The model's note key is an integer semitone, so only a bend that lands exactly on a
  semitone can be baked; every other value is **snapped and reported** (or dropped when the snap would be
  audible). A `HubBendOffset` lane (with a cents unit) is a schema-v1 candidate.
* **G6 — The hub has one loop; the source has one per channel.** The projection emits the loop only when the
  import produced a single song-level loop (or the widest one), names the other loops, and leaves the hub
  loop `None` when the source states none — deriving a loop from repeated bytes would be a guess [C:
  docs/158 §158.5 item 5; docs/121 §3.10].
* **G7 — Self-modifying / memory-I/O sequences are not statically decodable.** The ABI's stream can write
  its own bytes or branch on engine state [C: docs/166 §5.1/§4.7]; the decoder refuses the affected **channel** by name
  (`UndefinedOpcode`/`UnsupportedValue` with the offset), counts it, and imports the rest. A hub lane for
  "a computed sequence" is not a thing; the honest output is the refusal.
* **G8 — Per-note drum identity has no hub home** (the shared v0 gap [C: docs/158 §158.5 item 1]): a mixed
  melodic/percussion track's hits project as notes at the drum keys and the report says so. The **model**
  does carry the kit articulations and `programMap[kPercussionProgramBase + index]` [C: `akao_bank.h:443`],
  so playback is right even though the hub lane is not.
* **G9 — A layer-level pan/stereo command has no per-note home.** The source has `notepan`/`nodrumpan`
  (per-note pan) and a layer `stereo`/`effects` bit field [C: docs/166 §4.6/§4.7]; the model's pan is per
  **track**. If the layer policy gives that layer its own track, the track's `0xAA Pan` can carry a layer
  value; a *per-note* pan inside a layer has no model or hub home and is dropped with a count, per case in
  the report.
  * **UPDATE 2026-11-14**: the layer pan register and the channel `panweight` blend were implemented
    (`applyPanLaw`): `notepan` changes are carried as `0xAA` pan points at their ticks, including
    note-to-note alternation inside one layer, because each layer is its own model track (Flatten policy).
  * **UPDATE 2026-11-30** (docs/226): what remains dropped is only the `effects`/layer-`stereo` **gain
    law** (the AL stereo/headset pan tables and strong-side bits), now counted as the stereo/law class and
    named that way in the report. The positions themselves are carried; the Zelda64 SFX system-bank
    evidence is in docs/226.
* **G10 — Random/variation commands cannot be baked.** `rand` (9 measured OoT uses) and the velocity/gate
  random-variance fields are runtime properties, not byte functions [C: docs/166 §4.7, §5.1]; the import
  counts and drops them (the hub has no "variation" lane).
* **G11 — Engine I/O / message-triggered sound is not music.** The sequence I/O ports that trigger SFX or
  ambience are not notes; the SFX path (§167.7) owns the enumerable part and the report names the rest.
* **G12 — Layer allocation policy.** The model is monophonic per track; the source's layers are polyphonic
  on one channel. The chosen policy (§167.2.10) maps (channel, layer) → track and reports the mapping; a
  target that cannot hold the resulting track count reports it rather than dropping notes.
* **G13 — Filters have no home.** The source can load an 8×s16 IIR filter and switch it per channel/layer
  (`ldfilter`/`filter`/`freefilter`) [C: docs/166 §4.5]; the model has no filter object and the Player's
  PSX SPU model exposes no such coefficients. Counted and dropped; a future `HubFilter` + Player DSP.
* **G14 — Legato has no hub lane.** The source's `legato`/`nolegato` deliberately keeps the same note
  across successive notes; the model *can* express it (`0xD0`/`0xD1` on the FF7 V1_0 driver
  [C: `config/driver.h:575-577`]), so the **model** carries it, but schema v0 has no legato lane, so the
  projection reports it rather than exposing it for editing.

**The report contract.** Each row above that is not `native` produces exactly one deterministic English
line in `N64ImportStats::diagnostics` and in the projection's `report` vector — the same shape the NDS
import used (P1–P11) and the same shape `SourceByteProjectionResult::report` uses [C:
`core/include/akseq/hub/source_byte_projection.h:68-79`]. No line is emitted for a fact the source did not
state: an absent command is absent, not "dropped" (a dropped count is for a *stated* fact with no home).

---

## 167.5 Bank transcode design: the exact NDS functions reused

The bank half is the NDS bank builder's pipeline with a VADPCM decoder in place of the IMA decoder. The
pipeline below names **exactly** the existing functions reused (all verified in the tree at write time),
and what is new is named once.

### 167.5.1 The pipeline

```
soundfont sample record (codec/size/loop/book)                    [n64_bank: parse]
  -> VADPCM 4-bit or 2-bit decode (NEW: codec::n64::decodeVadpcm)  -> int16 PCM at the sample's rate
  -> play::planExactLoop / play::measureLoopPeriodSource           [REUSED: loop grid + period]
  -> play::resamplePcm(PCM, sourceRate, storageRate, loop, looped) [REUSED: akao_bank.h:646]
  -> play::encodeSpuAdpcm(pcm, loopSample)                         [REUSED: akao_bank.h:636]
  -> play::decodeSpuAdpcm(blocks) to measure the round trip        [REUSED: akao_bank.h:641]
  -> one play::AkaoArticulation row + one program number           [REUSED model: akao_bank.h:62-141]
```

| Existing function | Location | Used for |
|---|---|---|
| `play::resamplePcm(pcm, fromRate, toRate, loopStart, looped)` | decl `core/include/akseq/play/akao_bank.h:646`; def `core/src/play/akao_bank.cpp:1280` | rate conversion with loop-aware reads (Blackman 16-tap sinc; pads to a 28-sample block) |
| `play::encodeSpuAdpcm(pcm, loopStartSample)` | decl `akao_bank.h:636`; def `akao_bank.cpp:720` | the PSX ADPCM encoder (5 filters × 13 shifts, measured through the decoder; rounds the loop start DOWN to a block) |
| `play::decodeSpuAdpcm(blocks)` | decl `akao_bank.h:641` | the per-row SNR measurement (the NDS per-row `snrDb` rule [C: docs/121 §3.8]) |
| `play::planExactLoop(totalSource, loopStartSource, periodSource, sourceRate, minRate, maxRate, maxCopies, keepLoopStart)` | decl `core/include/akseq/play/loop_alignment.h:90` | the **exported** exact-grid loop solver. **This is the one place this design departs from the NDS round's recipe**: the NDS builder reused `chooseLoopRepeats`, which is **file-local** in `core/src/play/akao_bank.cpp:909` and therefore not callable from a new module; `planExactLoop` is the same law promoted to a header [C: `loop_alignment.h:1-36`] |
| `play::measureLoopPeriodSource(body, minLag, minCorrelation)` | decl `loop_alignment.h:116` | the loop body's period for the start menu; returns 0 when nothing is periodic enough (so a decaying transient cannot be accepted) |
| `play::rateTuningShift(rateHz)` | decl `loop_alignment.h:135` | the whole-semitones-to-`unityKey` / remainder-to-`fineTuneCents` fold when a row is stored off 44.1 kHz |
| `play::measurePsxEnvelope(adsrFields)` | decl `core/include/akseq/play/psx_envelope_law.h:43` | the measured segment times of a candidate PSX envelope (the inverse of the choice, §167.5.2) |
| `play::adsrFromFields(fields)` | decl `akao_bank.h:146` | compose the SPU ADSR register from the eight fields |
| `play::buildSongDrumBank(...)` | decl `core/include/akseq/play/song_drum_bank.h:94` | the drum-kit row convention the model's percussion players already read |
| `play::AkaoBank::programMap`, `articulationForProgram`, `kPercussionProgramBase = 64` | `akao_bank.h:253`, `:471`, `:443` | the program→articulation table and the percussion program base |
| `codec::akao::SourceInstrumentSet` / `SourceInstrumentRegion` / `SourceDrumRecord` | `core/include/akseq/codec/akao/akao_source_instruments.h:31-78` | the instrument-pane rows and the key-map regions (the NDS importer's `sourceInstruments` shape) |

**New code in this path, named once:** the VADPCM decoder (`n64_vadpcm`), the VADPCM→PCM16 step, the
soundfont parser, the transcode orchestration, the envelope conversion (§167.5.2), and the key-split bake.
Everything else is the tree's.

### 167.5.1a The synthetic-wave instruments (procedural, not sampled)

Layer instrument operands `0x80..0x88` select engine-generated waves (sawtooth, triangle, sine, square,
noise, bell, 8-pulse, 4-pulse, ASM noise) rather than a sample [C: docs/166 §7.2 instrument-id table]. The
model has no procedural-instrument form, so the bank builder **synthesises** them into PCM at the engine
rate and transcodes them like a sample — the NDS round's PSG-synthesis precedent (it synthesised the DS
PSG tone/noise into the same transcode pipeline [C: `codec::nds::synthesiseNdsPsgTone`/`...Noise`,
`core/include/akseq/codec/nds/nds_bank.h:257-260`; docs/121 §3.8]). The approximation (the generator's
exact waveform/shape vs ours) is a report line, and the synth functions are deterministic and testable
without fixtures (the NDS tests pin period/duty/noise determinism [C: docs/121 §7.2]).

### 167.5.2 Envelopes: convert BY MEASURED TIME (the NDS D12 lesson)

The N64 envelope is a **script**, and the PSX envelope is an 8-field rate/mode register. A rate-code
inversion produces a different envelope — the NDS round measured exactly this and the user heard it as
"the release cuts a bit sharp" [C: docs/121 §8.4 D12, §8.6]. So:

1. `measureN64Envelope(script, decayIndex)` returns seconds (`MeasuredEnvelope`, §167.2.6).
2. `choosePsxEnvelope(want)` searches the PSX field space for the candidate whose **measured** segment
   times (`play::measurePsxEnvelope`, `psx_envelope_law.h:43`) minimise the residual, and reports
   `saturated` when the requested time is slower than any PSX field can express (the PSX's slowest decay
   and its release limits are real ceilings — the NDS report named them).
3. The importer counts `adsrSaturated` and writes the report line; the articulation carries the chosen
   `adsrFields[8]`.
4. A script that **hangs** (`ADSR_HANG`) or restarts (`ADSR_RESTART`) has no ADSR equivalent; the first cut
   maps the hang to a sustain-at-level choice and counts the restart script as approximated (the loop it
   creates can be emulated only by a sequence of overriding events; that is a named follow-up, not a silent
   zero).

The acceptance bound is a **pinned residual** per field class (§167.9, docs/168 N2): a converter that
returns the wrong scale (rate position instead of measured time) exceeds it and fails.

### 167.5.3 Key splits and drums: bake to program changes

The instrument record carries a normal key range and three TunedSamples (low/normal/high) [C: docs/166 §7.2]. The model
has no key-range routing; the law for every such source is to **bake a `0xA1 ProgramChange` per resolved
(program, key) region** [C: docs/81 §81.2.3: "KeySplit is the multisample capability. A driver without
multisample support must bake it as program changes"]. The NDS bank builder is the worked example: it sends
the real key of every note as a use and lets each use resolve to its own articulation
[C: `nds_bank.h:95-107`, docs/121 §3.8]. Drums follow the same law; the kit articulations are appended so
`programMap[kPercussionProgramBase + index]` (64 + index) reaches them and each note carries the record's
own `relUnityKey`/pan through the articulation fields the Player already honours
[C: `akao_bank.h:73-95`, `:443`].

### 167.5.4 Tuning and base note

`TunedSample.tuning` is an `f32` frequency factor [C: docs/166 §7.2; docs/165 §10]: the bank compiler sets it
to `sample_rate / 32000` and the ROM stores the ratio, never Hz [C: docs/165 §7.1; docs/170 §12 item 4]. The
articulation model has exactly the two fields needed — `unityKey` and `fineTuneCents` [C: `akao_bank.h:71-72`]
— plus `storedRateHz` for the report [C: `akao_bank.h:131-140`].

**The conversion law is derived, not invented** (the SM64 form is fully documented [C: docs/165 §7.1]; the
OoT/MM engine plays a note through the same `freqScale = noteTable[pitch] * tuning` shape, and its note
table is the one fact docs/166 does not yet spell out [?]):

```
source pitch unit p  ->  rate = 32000 * tuning * 2^((p - 39) / 12)     [C: docs/165 §7.1]
model  (key K, unityKey U, fine tune F) -> rate = 44100 * 2^((K - U + F/100) / 12)
choose the model key offset K = p + 21   (so source pitch 39 -> model key 60)
=>  unityKey U = 60 + 12 * log2(44100 / (32000 * tuning))
    split U into its integer part (unityKey) and the residual * 100 (fineTuneCents)
=>  fineTuneCents += rateTuningShift(storageRateHz).cents   (only when stored off 44.1 kHz)
=>  storedRateHz    = storageRateHz                          (44100, or the exact-grid solver's rate)
```

The Player plays a voice at `pitch/0x1000 × 44100` source samples per second, so key == unityKey and
`fineTuneCents == 0` is the natural rate [C: docs/121 §3.8]. Two honesty notes: (a) the **absolute pitch** of
SM64's pitch-unit 39 is a property of the sample set, not the format, so this "39 → 60" convention is a
*stated convention* the report names, not a decoded fact [C: docs/165 §7.1/§15]; (b) OoT/MM's note table is
the outstanding `[?]` above, so for that ABI the function takes the table as data and the test pins the
identity case (`tuning = 1.0` ⇒ unityKey = 60 + 12·log2(44100/32000) ≈ 65.87, i.e. unityKey 65 +
fineTuneCents 87).

> **Correction (2026-11-10, implementation round: sample rates).** The law above assumed the model key is
> the source pitch translated by +21 (`K = p + 21`). The importer in this tree keeps the source's
> ABSOLUTE key (`K = p`), and the Player's law is absolute: a voice at key K consumes
> `44100 * 2^((K - unityKey + F/100)/12)` stored samples per second (register unity `0x1000` = 44100 Hz,
> `AkaoBank::pitchFor`). A row stored at `storedRate` reproduces its recorded pitch when consumed at
> `storedRate` — it is resampled from `32000 * tuning` onto that grid — so the correct fold is
>
> ```
> unityKey U = 39 + 12 * log2(44100 / storedRate)
> fineTuneCents from the integer/cents split only (+ the loop-snap residual for looped rows)
> ```
>
> Not the `+21` key translation in the block above, and not a fine-tune shift against `storageRateHz`. The
> shipped implementation had folded `referenceKey 60 + 12*log2(storedRate / sourceRate)`, which is a
> constant 60 for the default native-rate storage: every sampled row then played 21 semitones below its
> source key, and drum rows used `referenceKey 0`, pitching them by their index on top of that. That is
> the "instruments and drums all sound wrong" the user reported on 2026-11-10; it is fixed in
> `n64_bank.cpp` (`unityKeyFullForRate` / `n64UnityKeyForStoredRate`) with the arithmetic pinned in
> `tests/n64_bank.cpp` and the real-ROM/rendered checksums re-pinned. Note (a) above stands unchanged: the
> absolute pitch of source pitch unit 39 is a property of the sample set; the model now says so without a
> key translation.

### 167.5.5 Loop alignment

VADPCM loop points are sample-granular [C: docs/166 §8.5], so the NDS situation repeats (a PSX repeat address is a
28-sample block). The shipped law for an arbitrary-rate loop is the exact-grid solver, not a snap-and-fold:
`planExactLoop` chooses whole loop-body copies and a storage rate that put **both** the loop start and the
sample end on the 28-sample grid, so the wrap is a copy join and the pitch error is by construction zero
[C: `loop_alignment.h:15-36`; docs/121 §3.8's measured outcome]. Two details from the NDS round transfer:

* the **warm-up copy** at the loop seam: the encoder carries predictor history across blocks, so the
  loop-start block must be encoded with the history the loop's end produces; the tree adds one warm-up copy
  before the loop start [C: docs/121 §3.8 "encode one warm-up copy"; `akao_bank.cpp:2084-2099`];
* the **fitted plan is the fallback**, never the default: a loop whose flat size does not fit the ARAM
  window is first given fewer repeats, then stored at a lower rate with the pitch folded
  (`NdsBankOptions::fitAram`'s law [C: `nds_bank.h:206-213`]), and every one of those is reported.

`play::chooseLoopRepeats` is **not** used even where the NDS code used it, for the reason in §167.5.1.

### 167.5.6 Rate policy and the source's own rate

The engine's output rate and the bank's declared rate are format facts [C: docs/166 §4.3/§7.2]. Two storage policies, the
same menu the NDS round weighed [C: docs/121 §3.9]:

* **(A) store at the source rate** (`resampleTo44100 = false`, the NDS default): no resampling error, the
  rate is folded into tuning by `rateTuningShift`, and the exact-grid solver may move the rate anyway for
  the loop. Recommended first.
* **(B) store at 44.1 kHz** (`resampleTo44100 = true`): the uniform form, one resample, larger banks.

The choice is an **option**, not a policy buried in the builder, because it is the ARAM lever: a bank that
does not fit at (B) may fit at (A) with no fidelity cost [C: `nds_bank.h:192-198` records the same measured
argument for the DS].

### 167.5.7 The bank budget (optional since 2026-11-30)

`N64BankOptions` started with `NdsBankOptions`' fields and its enforcement [C: `nds_bank.h:187-214`]:
`spuBase = 0x2000`, `aramBudget = 512 KiB`, `fitAram` enforcing `encodedSampleBytes + spuBase <=
aramBudget`, `maxArticulations`, `maxSampleBytes`. The builder **computes** the encoded size (the
`encodedSampleBytes` sum over rows) and never truncates: an over-budget song is reported **by name** and
the Player's upload would drop the tail if we let it — the NDS round needed this because 4 of its 186
songs' flat banks exceeded the window [C: docs/121 §7.4 R4, §8.4 D4].

THAT CEILING WAS WRONG FOR THIS TARGET. Since the per-output-driver engines (docs/189), an N64 session plays
through `N64Renderer`, which sounds `N64NativeBank`'s native VADPCM decode and reports no sample-RAM limit; the
PSX-ADPCM transcode in the same build only feeds the Samples/Instruments views, the `.it`/`.sf2` writers and PSX
conversions. Bounding it to 512 KiB made the ladder store every row at 38 % of its source rate on DK64 *DK Rap*,
and the `.it` export carried that ~8.3 kHz bandwidth into a format with no such limit (docs/224 §5). So
`aramBudget` now defaults to **0 = no sample-RAM limit**: with 0 the ladder is skipped (no song-wide downshift;
the exact-grid solver's own rate choice for a looped row still applies) and the report says so. A caller that
genuinely uploads the bank into a 512 KiB SPU sets the window explicitly and gets the ladder, the over-budget
names and `fitsAram` exactly as before. `NdsBankOptions` is unchanged.

### 167.5.8 What the bank report must contain

Per import: `programs`, `samples`, `sampleBytes` (source), `encodedSampleBytes`, `worstSnrDb`,
`worstLoopCents`, `drumHits`, `keySplitRegions`, unresolved uses **by name**, and one line per gap row in
§167.4 that applied. The instrument pane / mapping modal rows come from `SourceInstrumentSet`
[C: `core/include/akseq/codec/akao/akao_source_instruments.h:31-78`] — the IT/NDS shape, which is what makes
the Instruments tab non-empty (the "instrument 0" defect docs/150 §150.2 measured happens when a source
fills neither `instrumentModel` nor an articulation list).

---

## 167.6 Player gaps, named with the field that would change

The N64 import plays through the shipped PS1-shaped Player with **no new chip code** — the same statement
the NDS, IT, NES and SNES imports make [C: `core/include/akseq/config/driver.h:124-130`, docs/121 §2.1].
What the Player cannot represent is listed here with the exact option/field a later round would touch, so
no reviewer has to guess whether a missing behaviour is a bug or a known ceiling.

| # | What the source has | What the first cut does | The field/seam that would change it | Where |
|---|---|---|---|---|
| P1 | **Per-note velocity** (the note command's velocity field) | **baked** into `0xA8 Expression` at every note (the NDS P1 law) [C: docs/121 §4.6]; `velocityBakedNotes` counted and reported | `PlayerOptions::noteVelocityLane` + `ImportedSong::velocities` + the owner's IT-only ruling [C: `player.h:312-324`, `driver.h:110-117`]. The Player already reads the velocity factor per voice (`player.cpp:3442-3443`, `:3705-3788`) — the work is the lane and the ruling, not the mixer. | player.h:324 |
| P2 | **Channel priority** | dropped and **counted**; no allocation policy models it | no field: `ChannelAllocation` has three values and none is a priority rule [C: `config/driver.h:210-220`]; the allocator's own priority logic is the FF8/FF9 envelope-level rule [C: `player.h:516-530`, docs/78]. A `ChannelAllocation::SourcePriority` would be a genuine addition (gap G2). | config/driver.h:210 |
| P3 | **Aux-bus reverb character** | **the default carries the send** (`0xC2/C3`) — [Q6 decided by the Lead 2026-11-08]; the character is the target's preset and the AL aux-bus algorithm/curve is recorded as an **approximation in the fidelity ledger** (G3). A dry-first-cut **toggle** may exist but must not be the default and must never silently drop the send. | no field: the Player's reverb is the PSX preset network; the S-DSP echo is a different object (`hub_score.h:178-191`). A future `HubAuxBus` + Player DSP. | player.cpp:2001 (`reverbSupported_` gate) |
| P4 | **Tremolo** | model arm `0xB8`-family (the Player's tremolo machinery exists [C: `player.h:1494-1523`]); **no hub lane**, so it is not editable and the projection reports it (G4) | `hub_score.h` schema v1 `HubTremolo`; the edit side (`hub/editor.h`) then gets a lane. The Player needs nothing. | player.h:1494 |
| P5 | **A static pitch bend** (`bend` = 256-entry one-octave table, `bendfine` = two-semitone table - both continuous) | only whole-semitone landings are baked into note keys; every other value is snapped + reported or dropped (G5) | no field in the model (integer note keys) and none in the hub (`HubPitchSlide` is a trajectory); a schema-v1 `HubBendOffset` + a model carrier would be needed — a real addition, not a mapping. | hub_score.h:92 |
| P6 | **Envelope scripts** (multi-point, hang, restart) | 4-segment ADSR chosen by **measured time**; saturation and the restart approximation reported (§167.5.2) | `AkaoArticulation::adsrFields` is the model's whole envelope vocabulary [C: `akao_bank.h:66-70`]; a script needing more points would need a per-tick envelope-event bake (the FF4 `0xDC` precedent shows the cost: a driver-resident program, docs/45). First cut stops at the measured ADSR. | `core/include/akseq/play/akao_bank.h:62` |
| P7 | **Layered polyphony per channel** | one model track per (channel, layer) (§167.2.10); no Player change | if a song exceeded 24 voices, `PlayerOptions::allocation`/`polyphonicTracks` would decide; the layer policy's report is the tripwire. | player.h:188, :304 |
| P8 | **Sustain** | the ABI's `sustain` is an envelope-level override (the handler sets the envelope pointer/decay index [C: docs/166 §4.7]), not a pedal: it is baked into the articulation's envelope choice, and the model's sustain-pedal event (`akao_seq.h:94`, `PlayerOptions::sustainEnabled` [C: `player.h:311`]) is NOT used | none expected (the model's pedal seam stays unused by this source) | player.h:311 |
| P9 | **Reverb on a source with a reverb unit vs. a target without one** | if the user selects an output target with no reverb unit (`it`, `nds`, ...), the existing `driverSupportsReverb` gate makes the session dry [C: `driver.h:283-285`, `player.cpp:2001`]. The **N64 source id must never be added to that list** — it is a target-side law (§167.0 item 9). | `driver.h:283-285` (do **not** change) | driver.h:283 |
| P10 | **Player-side note limits / pitch range** | notes are clamped/extended by `PlayerOptions::pitchRange` per source family policy (`ui/shell.cpp:12809-12811` picks `WrapSnes` vs `ExtendSamples`) — an N64 import is a PSX-target document, so the default clamp applies; a pitch outside the register is reported by the import rather than silently clamped by the Player | `pitchRange` + the import report | player.h:210 |

**Bottom line:** playback is feasible on day one; the fidelity story is a **named approximation set**, not
a promise. The first import must emit one line per applicable P/G item — the project's accounting bar
(docs/77's effect matrix, docs/121's P1–P11).

---

## 167.7 SFX import design

The user's requirement is already established for this product: two tabs in each Song List, the second for
sound effects, "opened in the sequencer and treated the same way as a music sequence"
[C: docs/124 §124.0]. The design reuses that machinery exactly:

1. **The catalogue is the shared type.** `collection::SongCatalog` keeps `music` and
   `soundEffects` as two vectors of `CatalogSong`; `sourceIndex` is the family's own handle; the UI never
   interprets it [C: `core/include/akseq/collection/song_catalog.h:9-21`, `:32-90`]. N64 adds
   `listN64SoundEffects(...)` returning those rows, with `driverId` = the N64 row.
2. **A sound effect decodes into the SAME result type as a song** (docs/124 D3 [C: docs/124 §124.1 D3]):
   `N64Import` (§167.2.7) — an `akao::Sequence` + `AkaoBank` + stats. The shell then opens an SFX through
   the same downstream path as a song (player, piano roll, effects, export), which is what "treated the
   same" means. The NES precedent is `nes_sfx.cpp` returning the music model with
   `driver = SourceDriver::Nes` [C: `core/src/codec/nes/nes_sfx.cpp:430`, `:966`]; the N64 one returns the
   canonical model, so it needs no bridge at all.
3. **What is enumerable, per ABI** — the honest part, and now a measured inventory rather than a plan
   [C: docs/166 §7.2/§3.5; docs/165 §0 facts 4/15, §3.2/§12; docs/170 §8.2/§9]. **Three shapes:**
   * **(a) The font SFX list** (`Soundfont::soundEffects`, `numSfx`): each entry is a **`SoundEffect` = one
     `TunedSample` (8 bytes)** [C: docs/166 §7.2], so the SFX row is a **synthetic one-document sequence**:
     an `0x7E`-kind use of that entry, one note at its natural key, a gate from the engine default, through
     the same bank builder. The measured OoT soundfont table carries SFX lists of 0/41/136 entries per font
     [C: docs/166 §3.5] — this is the OoT/MM shape.
   * **(b) The game's sound-id inventory** — the effects the game code actually triggers, enumerated through
     the handwritten SFX sequences and the game's own id tables:
     OoT: **1,263 `NA_SE_*` ids** over seven banks (enemy 500, environment 250, item 81, ocarina 8, player
     224, system 72, voice 128), dispatched through the four handwritten SFX sequences 0/1/2/109, with
     seq 0 (27,280 B / 9,492 instructions) carrying the seven per-bank dyntables
     [C: docs/170 §8.2, §9]. SM64: **483 `SOUND_*` ids** in 10 sound banks triggered through sequence 0
     (`00_sound_player`, 13,456 B) whose 8 `soundref` dispatch tables hold **624 script entries**
     [C: docs/170 §9; docs/165 §0 facts 4/15, §3.2/§12]. Each row is decoded **through the ordinary
     importer** (the id's entry is a channel-script offset the engine jumps to), so an SFX is again just a
     small sequence — no special case, and its bank is the same `buildN64Bank`. The id→entry table is the
     game's own (docs/170's census gives the counts; the names are decomp-header data, so a name-less
     "Sound 0x…" row is the fallback — the docs/124 rule that a row's label must be honest).
   * **(c) Engine I/O messages**: an effect triggered only by an engine message (a channel listening on an
     I/O port, `runseq`, a sequence branching on game state) is **not statically enumerable**. The catalogue
     says so with one explanatory row/status and lists **nothing fabricated** [C: docs/124 §124.1 D2/D3];
     docs/170 §12 records the same limitation for SM64 seq 0's runtime-only entry paths.
4. **The bank for an SFX set** is the soundfont's own used samples, built by the same `buildN64Bank` — the
   resident-SFX-bank problem the SNES families had [C: `akao_bank.h:911-928`] does not arise here because
   the soundfont *is* the bank.
5. **Files:** `core/include/akseq/codec/n64/n64_sfx.h`, `core/src/codec/n64/n64_sfx.cpp`,
   `tests/n64_sfx.cpp`; the shell hooks are the SFX-collection path the NES/SNES/CT families already use
   (`ui/shell.cpp`'s SFX row builder around `:12400` and `:12485`, the size accessor at `ui/shell.h:937`).
6. **Acceptance:** each offered SFX row decodes to a non-empty sequence with its own gate and at least one
   used articulation; an unenumerable ABI offers zero rows and says why; the music tab's rows are unchanged
   by the SFX path (the music-list invariance check docs/124 asks for).

---

## 167.8 N64 ROM import design

### 167.8.1 Byte order

Three dump orders ship in the wild, and docs/166 §2.1 gives the measured first four bytes of each:
`.z64` = `80 37 12 40` (big endian, the console's own), `.v64` = `37 80 40 12` (16-bit byteswapped - the
local OoT fixture is this one), `.n64` = `40 12 37 80` (32-bit word-little-endian) [C: docs/166 §2.1]. The
design:

* **Detection order** is a fixed table probe, cheapest first: normalise nothing, read the first word of the
  cartridge header at its documented offset and match the three known encodings (the same 4 bytes in three
  orders — one comparison each). The probe never scans and never guesses: an unrecognised order returns
  `N64RomOrder::Unknown` and the driver refuses with `BadSignature`.
* **One normalisation** to the console's order into a **new buffer**; the caller's image is never mutated
  (the native anchor must stay byte-exact for the export story, §167.10).
* **Cheap structural predicate for `canRead`:** the magic word plus two plausibility fields the header
  always carries (a clock-rate field with a known value set and a non-zero entry point). Nothing is
  decoded and no table is walked — that is `read()`'s job [C: docs/84 §2].
* **The expensive validation** happens once, in `read()`: the locator walks the ABI's audio tables and
  **validates every candidate by decoding it** (a sequence must decode, a soundfont must parse). A ROM
  whose audio cannot be located is refused **by name** ("no N64 audio table located"), never half-imported.

### 167.8.2 Locating the set in the ROM

The data has no container signature to trust; first-party games reach it through their own tables [C: docs/166 §2.1-§2.4].
The locator therefore has two strategies, in this order:

1. **Table walk** (preferred): follow the game's own structure. The two measured recipes are different and
   BOTH are documented, which is why `n64_rom` has one locator per ABI family:
   * **Zelda64 (OoT/MM)** [C: docs/166 §2.1-§2.4, §3.1]: `dmadata` at the per-version offset (0x7430 for OoT
     ntsc-1.1; MM values in the doc) -> each entry's Yaz0 blob decompressed into the VROM image -> the four
     DMA segments -> the four descriptor tables at the per-version symbol addresses -> the AudioTable
     entries' `romAddr`/`size`/`medium` spans.
   * **SM64 (US)** [C: docs/165 §2; docs/170 §2]: the three blobs are at measured ROM offsets —
     `.ctl` `0x57B720` (97,856 B), `.tbl` `0x593560` (2,216,704 B), `gMusicData` `0x7B0860` (114,112 B) —
     and each starts with an `ALSeqFile` header (`s16 magic; s16 count; {s32 offset; u32 len}[count]`,
     header padded to 16 B) whose magic says which blob it is (1 `.ctl`, 2 `.tbl`, 3 `gMusicData`); the
     bank-set map `gBankSetsData` sits at `0x7CC620`. The version table carries the offsets (docs/170 §1
     identifies the fixture by SHA-1), not a scan.
   For any other title/region the census is docs/170's; the locator consumes its numbers, it does not
   re-derive them. **Region caveat:** docs/165's table is the US build; EU/Shindou/CN move opcodes and
   offsets, so the probe must refuse a build it cannot identify rather than apply US numbers [C: docs/165
   §0 fact 18].
2. **Validated structural fallback** (for a title the census could not name): candidate spans scored by
   *decoding them* — the same law the NDS container uses ("signature plus validation, never a fixed
   offset" [C: docs/121 §1.5]). A candidate that does not decode is discarded; a set that cannot be
   completed is reported, not guessed. The fallback is **not** the product promise; it is the path for a
   variant title, and its accept rate is a census number docs/170 owes.

The located spans are packed into the **same `N64SetImage`** the extracted path builds (§167.2.8), so the
importer has exactly one input type and there is no second code path to test.

### 167.8.3 Extract-at-import vs "extracted set"

* **Extract-at-import (default, in memory).** The locator builds the set image from the ROM bytes; nothing
  is written to disk; the ROM stays the native anchor. This is the product path.
* **Extracted set (the same thing, from files).** The local research/census workflow (and the user's own
  fixture directories) supplies a directory; the loader packs it into the same set image. This is the
  **first** path implemented (N1/N4) because it has no locator uncertainty and its fixtures are synthetic.
* **No temp files, no committed game data.** The ROM path never writes extracted files as a side effect; a
  headless `--n64-extract <rom> <dir>` may exist for research/census **by explicit user request only**, and
  even then it writes into a caller-named directory (never into the repo). The user's fixture directories
  (`Mario64N64/`, `Zelda64N64/`) are read-only user data (AGENTS §12).

### 167.8.4 The fixture gate

* `tests/n64_import.cpp` and `tests/n64_rom.cpp` build their synthetic fixtures **in the test** (§167.9)
  and run in CI with no user data.
* A real-ROM/real-set section runs only when `AKSEQ_N64_DIR` is set (a CMake define like the NDS
  `AKSEQ_DS_DIR` [C: `tests/CMakeLists.txt:2115-2118`]); absent, the test **exits 3** and CTest reports
  SKIP, exactly the project rule [C: docs/84 §2; `tests/CMakeLists.txt:2119`].
* `.gitignore` gets `*.z64`, `*.v64`, `*.n64` and the named fixture folders (§167.3.12) **in the same
  commit as the first N64 file**, so a ROM cannot be swept into history (AGENTS §9; `*.sfc` was that gap
  once already [C: `.gitignore:62-69`]).

---

## 167.9 Fixture and test strategy (CI-runnable, no oracle)

The strategy is the project's: **synthetic input for CI, real input behind an exit-3 gate, no oracle
required for acceptance** [C: docs/84 §2, docs/121 §7.4 R3].

### 167.9.1 Synthetic MML byte fixtures, assembled from the ABI

`tests/n64_import.cpp` builds its streams **by hand from the ABI tables**, not from a captured file:

* a **minimal sequence**: sequence-section commands that init two channels and set the tempo, one channel
  with two notes and a delay, one with a loop of two passes and a call — every byte chosen from the
  `MmlOpRule` table the decoder reads, so the fixture and the decoder cannot silently disagree about a
  width (the table is the single source);
* a **flow fixture**: nested calls/loops at the depth limit and one beyond it, to pin the refusal;
* a **layered fixture**: two layers on one channel with overlapping notes, to pin the track policy;
* a **short-note fixture** (``short`` mode on, ``shortdvg``/``shortdv``/``shortvg`` notes with the 16-entry
   velocity/gate tables): the OoT corpus is 100 % ``noshort`` [C: docs/166 §4.5], so without this fixture the
   short-note path would never execute in a test;
* a **stream-only fixture** with a deliberately unknown opcode of a known width, to pin totality.

Each fixture's expected output is **pinned numbers** (commands, notes, tempo map, tick multiset, track
count), the way tests/nds_import.cpp pins its corpus counts [C: `tests/nds_import.cpp:14-20` describes the
"what each section would catch if absent" discipline].

### 167.9.2 A synthetic one-sample VADPCM bank, generated in-test

The bank half's CI fixture is **generated**, not captured:

1. Build a `VadpcmBook` (e.g. `order = 1` or 2, `npredictors = 1`) with hand-computed coefficients.
2. **Use docs/166 §8.6 vectors A-D verbatim** as the analytic cases: hand-built, game-data-free byte inputs
   with exact `int16` outputs (zero book, scale 4, a non-trivial order-2 book with page selection and the FIR
   shift, and the 2-bit variant). Then generate pseudo-random books/frames from a fixed seed for the
   differential test.
3. The differential oracle is a **second implementation in the test** — a literal, slow, double-precision
   transcription of the format-spec decoder (the `tools/`-style reference; small enough to review). The
   production decoder and the reference agree bit-for-bit; a change to the scale nibble, the predictor
   page, the sign extension or the rounding fails.
4. The same fixture feeds the bank builder: one sample → one articulation whose `spuStart`/`spuLoop`/
   `encodedBytes` are pinned, whose encoded round trip is decoded back with `play::decodeSpuAdpcm` and its
   SNR asserted above a floor, and whose loop is a one-shot and a looped case (the looped one exercises
   `planExactLoop` and the 28-sample grid).
5. A **malformed** fixture (book with the wrong coefficient count, frame truncated, loop past the sample
   end, codec byte unknown) must be refused **by name** — the refusal tests are as important as the
   success ones [C: docs/84 §6 item 2].

This is CI-runnable with **zero user data** and needs no emulator, no USF oracle, and no audio
device.

### 167.9.3 Real fixtures behind the gate

| Test | Fixture | Absent behaviour |
|---|---|---|
| `n64_import` | `AKSEQ_N64_DIR` set (extracted files) + `Mario64N64/`/`Zelda64N64/` when present | exit 3 → SKIP; the synthetic section still runs and must pass |
| `n64_rom` | a user-supplied `.z64/.v64/.n64` under `AKSEQ_N64_DIR` | exit 3 → SKIP |
| `n64_sfx` | the game's SFX inventory when docs/170 measured it | exit 3 → SKIP |
| `n64_bank` | real soundfonts/sample banks when present | exit 3 → SKIP |

The gate's **purpose** is stated in the tests' own headers: without it a fixtureless clone must not report
a vacuous PASS (the docs/04 §4.5 rule and the `ct_snes` precedent [C: `tests/CMakeLists.txt:2103-2105`]).

### 167.9.4 No emulator, no oracle required

* **No N64 emulator** is launched, at any point, by any test or tool (AGENTS §7: MOTW/prompt risk and the
  project's own prohibition on emulator windows).
* **No USF oracle requirement for acceptance.** `docs/169-n64-usf-oracle.md` **has landed**: a recompiled
  USF player with headless state dumps, built from source on this machine and living entirely under
  gitignored `scratch/n64/oracle/`, never committed and never linked into 8Cetra [C: docs/169 §0]. It is a
  **dev-only** cross-check (sequence semantics, player registers, maybe timing), never a CI dependency: its
  output is not committed and a test that needed it could not run on a clean clone [C: docs/121 §7.4 R3's
  "treat the oracle as the timing proof only" is the model].
* **The audio proof is the user's ears plus the structural checks**: a `--n64-render` that produces a
  non-silent WAV with printed peak/RMS through the real Player is the NDS §8.3-style check
  [C: docs/121 §8.3], and the report says exactly which approximations are in the sound.

### 167.9.5 The falsifiability rule (what a break must do to a check)

Every increment's acceptance in docs/168 states the break → failure text/exit code, because a check that
cannot detect a break is not a check (AGENTS §5). Examples the tests must satisfy:

| Deliberate break | Must make this fail |
|---|---|
| the decoder's delay law advances time by the note gate instead of on delays | the pinned tick multiset of the minimal fixture |
| the decoder assigns the wrong ABI row (SM64 table for an OoT stream) | the fixture's **first** command is not in the sequence-section table → the ABI probe refuses, exit 1 with the name |
| the VADPCM scale nibble shifted by one | the analytic single-frame values (exact int16s) |
| the VADPCM predictor page ignored | the differential test against the in-test reference |
| the bank's loop start not on the 28-sample grid | the encoded-loop assertion (`spuLoop` is a block address; the decoded wrap step is bounded) |
| the velocity bake dropped | `velocityBakedNotes` and the expression-event count |
| a gap line removed from the report | the report-line set assertion (exact expected lines, ordered) |
| a truncated stream accepted | the truncation test's expected `TooSmall`/`CorruptHeader` code |
| the ARAM budget check removed | the over-budget fixture's expected report line (and `fitsAram == false`) |

---

## 167.10 The honest export story

**Byte-exact re-encode from the model is NOT claimed, and must not be promised anywhere in the UI.**
The reasons are properties of the format, not of this design's effort:

1. **No length field.** The stream is not self-delimiting [C: docs/166 §1/§3.1]; a writer would have to recompute the
   sequence's length and its containing table entry, not just write bytes.
2. **Relative label offsets.** Branches and table references are offsets relative to the sequence start
   [C: docs/166 §5]; any edit that changes an earlier command's size moves every later offset — re-emitting them is a
   re-derivation of the original compiler's decisions, not a re-encode of the model.
3. **Stateful, machine-like language.** Calls/loops/variables/self-modification [C: docs/166 §5.1/§4.7] mean the same music
   has many valid byte representations and — for a self-modifying stream — the "same" music may not even be
   a static function of the bytes.
4. **The bank is rebuilt, not patched.** The exported playback bank is transcoded PSX ADPCM; the source
   VADPCM book/sample/loop bytes are not in the model, so a bank byte-equivalence is impossible by design.

**The one byte-exact promise that IS feasible: the source-bytes passthrough anchor.** Feasible, and cheap,
under these conditions:

* the document retains the **set image** (§167.2.8) as its native anchor — for a ROM import that is the
  normalised ROM plus the located spans, for an extracted import the packed set image. `.8CT` v1 already
  stores a native image in `NIMG` [C: docs/155 §155.2], so no format change is needed;
* the export is **same-family**: write the sequence blob (and, if the user asked for the whole set, the
  companion blobs) as files. **Not** a ROM injection — that is a separate writer task with table/size
  constraints (docs/168 §168.11.4);
* the document is **unedited at the hub level**: `HubDocumentState::canExportNativeByteExact()` is true
  only with an anchor and no hub edit [C: `core/include/akseq/hub/editor.h:84-91`; docs/120 §120.4.3];
  after any hub edit the anchor is stale by definition and the export is refused or marked stale, exactly
  as the contract requires;
* the exporter **verifies** the anchor (sha-256 over the blob) and writes the *original* bytes — the test
  compares digests, not lengths.

**What an edited N64 export would mean:** a **new valid file**, not a byte-identical one — a writer task
(docs/168 O2, not scheduled). Its verification can only be write → re-import → compare the **model**
(tracks/notes/tempo/program map/loop), never bytes. That is the same conclusion the PSX/SNES writers'
round-trip tests already live by, applied honestly to a format with no length field.

**What is explicitly out of scope:** ROM injection (needs a table/size rewriter plus an audio oracle this
project does not have; AGENTS §7 forbids launching a downloaded/emulator binary to verify it), and any
claim of "export to N64" in the release notes before such a writer exists.

---

## 167.11 Decisions (all taken), open questions, and cross-references

### 167.11.1 Contract decisions — **all decided by the Lead on 2026-11-08**

The six decisions this design raised were handed to the Lead with recommendations; the Lead's answers are
recorded here **as decisions of record**, with the reasons the Lead gave. The body of this document has been
updated to state them as decided, not as open questions.

| # | Decision (Lead, 2026-11-08) | Recorded reason / condition | Body updated |
|---|---|---|---|
| **Q1** | **APPROVED — loader-built set bundle inside `InputBytes::image`.** The raw-ROM route keeps `InputKind::RomImage`; the extracted-set route is the bundle. Document the bundle layout, and record that extending `InputBytes` is **deferred to the ROM-locator increment (N5)**. | the bundle keeps the driver contract pure ("the whole input is these bytes") and gives the ROM path and the extracted path one input type; a companion-span contract change would be inherited by every third-party driver | §167.2.8, §167.3.2, docs/168 N4/N5 |
| **Q2** | **ACCEPTED as recorded** — `Flatten` + report is the layer policy; the catalogue `{channels, maxTracks}` figures stay the source's own (16) until a fixture measures more. | it changes what the VU meters/Song Info budget show; `FirstLayerOnly` (which drops notes) is the documented fallback | §167.2.10 |
| **Q3** | **APPROVED as recommended — canonical model** (NDS route: `Sequence` stays AKAO-shaped, notes/effects baked at import), **NOT** a new source-byte `SourceDriver`. Record explicitly: the import is **lossy at the model boundary**, the report/fidelity ledger carries every dropped/approximated effect, and a future native path can add a source-byte anchor without changing the import contract. | day-one playback/editing/hub through the existing AKAO projection; no writer exists to justify a native source-byte path; avoids the compile-forced switch sweep and a playback bridge | §167.0 item 2, §167.2.10 (incl. the `Sequence::driver` + Song Info sentence), §167.3.3 |
| **Q4** | **APPROVED — N64 group between the PSX and PS2 groups** by the docs/164 hardware-first-release law (PSX 1994-12 < N64 1996-06 < PS2 2000-03), with the system word `"N64"` and the compile-enforced static asserts that move with it. | the same ordering law that produced docs/164's list; the alternative (after SFC/SNES as a "Nintendo lineage") is not the registry's rule | §167.3.8 |
| **Q5** | **ACCEPTED as recorded** — velocity is **baked** (the IT-only ruling stands) and the report says so; the Velocity-tab extension remains an owner decision recorded as gap G1. | extending the owner's ruling would make velocity an editable lane and change the import | §167.4 G1, §167.6 P1 |
| **Q6** | **APPROVED with a wording condition** — carry the per-channel reverb send as `0xC2`/`0xC3` in the canonical model and name the N64 AL aux-bus character (a different algorithm/curve from the PS1 SPU reverb) as an **approximation in the fidelity ledger**; a dry-first-cut **toggle** may exist but the **default must not silently drop the send**; do **not** add `"n64"` to `driverSupportsReverb` (target-keyed — verified at `ui/playback.cpp:2469`, `ui/shell.cpp:12799`). | the source really has a send; the NDS dry precedent does not transfer; the character is a fidelity fact, not a mute switch | §167.0 item 9, §167.4 G3, §167.6 P3 |

**Consequences written into the plan (docs/168):** N4 implements the bundle as the extracted-set route and
does not touch `InputBytes`; N5 keeps `RomImage` for the raw ROM, so no `InputBytes` extension is needed by
the family as scoped; N6 lands the decided group position and the "N64" system word; N3's reverb default is
the send, with the dry toggle documented but off by default.

### 167.11.2 Open questions (unresolved until the format docs land)

1. **The ABI tables themselves** — every opcode value, width and section legality (F3). §167.2.2's table
   exists so these values enter the code in exactly one place.
2. **Whether the three ABIs are really one machine with three tables** (D-4's assumption) or whether the
   section/section-stack model differs (e.g. a fourth section kind). If docs/166 shows a structural
   difference, the walker grows a section kind and the tables stay per-ABI — the interface survives.
3. **The MIDI-like tick grid** (F4): is 48 ticks/beat exactly the model's PPQN 48, or is a conversion
   needed? If not 1:1, the import needs the model's tick rescale (and the tempo point conversion).
4. **VADPCM frame geometry and book indexing** (F10) and the 2-bit variant. The decoder is written to the
   doc; the analytic + differential tests pin it; the design does not guess the numbers.
5. **Loop-point alignment of VADPCM loops** (F11): if the format constrains loop points to 16-sample
   boundaries, the exact-grid solver gets easier; if not, §167.5.5 is the law.
6. **The rate law** (F13/F16): the sample's own rate vs the engine's output rate vs the bank's declared
   rate. Until it is stated, `resampleTo44100` + the report is the honest first cut.
7. **The envelope decay-table law** (F12): the `(delay,target)` script is one half; the per-instrument
   decay index indexes a rate table the doc must state. §167.2.6 takes it as a parameter until then.
8. **Priority and tremolo semantics** (F6): whether the priority operand is a voice-steal order, a level,
   or a mute-request; and whether a volume-LFO command exists at all. Both affect only G2/G4.
9. **SFX enumeration** (F14): which of the three shapes each ABI uses — the SFX design (§167.7) covers all
   three, but the catalogue's row count is the doc's number.
10. **The ROM's audio tables** (F15): the locator's table walk is docs/170's measurement. Until it lands,
    N5 (docs/168) is blocked, which is why it ranks after the extracted-set path.

### 167.11.3 Out of scope (named so nobody scopes them in by accident)

* **The SGI Audio Library family** (`.seq` in `.sbk`, `.ctl`/`.tbl`, `ALSeqPlayer`). Different container,
   different bank format, different event encoding; a separate family with its own doc would be needed.
  The prior note in `scratch/n64/03-8cetra-integration.md` is about that family and its line anchors were
  useful only as repo measurements after re-verification.
* **N64 Sound Tools / `n_audio` / MusyX** (Factor 5): a different sound system; docs/168 §168.11.3 is the
  spike estimate.
* **Output to N64** (a `.m64`/`.aseq` writer, ROM injection): docs/168 §168.11.4.
* **Streamed-audio titles** (MP3/raw PCM streams) and games using third-party engines: a sequence/bank
  decoder cannot serve them; the driver must refuse by name, and a game-family classifier is docs/170's
  census work.
* **A hub schema change** for G2–G5/G9/G10: each is a schema-v1 candidate, recorded, not added.

### 167.11.4 Cross-references

* **Precedent (the route this design copies):** [docs/121](121-nds-nitro-2sf-format.md) — §3.8 the transcode
  + loop law, §4.5/§6.7 the dry-reverb decision (which does *not* transfer verbatim, §167.0 item 9), §4.6
  the velocity bake, §6 the effect-lane plan, §7 the implementation plan, §8 the verification record.
  Code: `core/src/codec/nds/*`, `tests/nds_import.cpp`, `tests/CMakeLists.txt:2107-2119`.
* **Contract and guide:** `core/include/akseq/driver/driver.h`, `core/include/akseq/driver/registry.h`,
  [docs/83](83-output-drivers-and-plugins.md), [docs/84](84-writing-a-driver.md) (§2 input driver, §5
  status honesty, §6 tests).
* **Catalogue and ordering:** `core/include/akseq/config/driver.h`, [docs/164](164-driver-list-release-order.md),
  `tests/driver_registry.cpp`.
* **Instruments/keysplits:** [docs/81](81-instrument-standard.md) §81.2.3 (KeySplit = multisample; bake
  otherwise), §81.3 (the bake), [docs/150](150-instrument-lists-from-every-input-driver.md) (the
  "instrument 0" defect).
* **Hub:** `core/include/akseq/hub/hub_score.h` (schema v0, units), `hub/psx_projection.h`,
  `hub/planner.h`, `hub/editor.h`, [docs/120](120-universal-hub-project-and-batch-plan.md) §120.3/§120.4,
  [docs/154](154-neutral-hub-h1-spike.md), [docs/156](156-hub-h2-planner-schedule.md),
  [docs/158](158-hub-is-the-editor-decision.md) §158.2/§158.5, [docs/159](159-phase2-hub-live-document-plan.md).
* **Project file:** [docs/155](155-project-file-8ct-v1-design.md) §155.2 (`NIMG` native anchor) and
  `core/src/hub/project_hub.cpp` (HUB0 regeneration dispatch).
* **SFX tabs and decoding:** [docs/124](124-sound-effects-and-iso-collections.md) §124.0/§124.1 (the
  two-tab request, D2/D3), [docs/126](126-nes-sound-effects.md), [docs/127](127-snes-sound-effects.md),
  [docs/129](129-ff4-sfx-spc-export.md), [docs/130](130-chrono-trigger-sound-effects.md),
  [docs/152](152-ct-sfx-audio-oracle-round.md), [docs/97](97-mcp-sfx-verification.md).
  Code: `core/include/akseq/collection/song_catalog.h`, `core/src/codec/nes/nes_sfx.cpp`,
  `play::buildSnesResidentSfxBankForImport` (`akao_bank.h:911-928`).
* **Playback:** `core/include/akseq/play/player.h` (`PlayerOptions`), `core/src/play/player.cpp`,
  `core/include/akseq/play/akao_bank.h` (`encodeSpuAdpcm`/`decodeSpuAdpcm`/`resamplePcm`),
  `play/psx_envelope_law.h`, `play/loop_alignment.h`, `play/song_drum_bank.h`.
* **Format facts (pending):** docs/165 (SM64 MML + banks), docs/166 (OoT/MM MML + AudioTable/soundfont),
  docs/170 (ROM extraction/census/SFX), docs/169 (USF dev oracle).
* **Rules:** AGENTS §1/§5/§6/§7/§9/§11/§12 (the verification bar, evidence discipline, no committed
  fixtures, shared-tree coordination), [docs/04](04-verification-and-testing.md) (verification doctrine),
  `.gitignore:62-69` + `:150-162` (ROM and DS fixture rules to extend).

---

## 167.12 Status of this document

* **Designed here:** the module split, the interfaces, the set image, the canonical-model decision, the hub
  mapping and every gap, the transcode route with the reused NDS functions, the Player gaps, the SFX and
  ROM designs, the fixture strategy, the export story.
* **Decided:** Q1–Q6 are recorded as decisions of record in §167.11.1 (Lead, 2026-11-08): canonical model,
  set bundle inside `InputBytes::image` with no `InputBytes` change, N64 registry group between PSX and PS2,
  reverb sends carried by default with the aux-bus character named as an approximation, velocity baked,
  `Flatten` layer policy.
* **Not designed here:** the format facts (docs/165/166/170), the phased schedule and estimates
  (docs/168), the USF oracle (docs/169).
* **Nothing in this document is implemented.** No product file was created or modified for it; the write
  scope was this document and `scratch/n64/work/design/`.
* **Citation status (2026-11-08, final substitution pass):** **all four research docs landed and are cited**
  — docs/165 (SM64 ABI/container/banks/timing), docs/166 (OoT/MM ABI/AudioTable/soundfont/VADPCM),
  docs/170 (extraction routes + opcode/bank census), docs/169 (dev-only USF oracle). F1-F11 and F14-F16 are
  resolved; F12/F13 are resolved for SM64 and remain partially `[?]` for OoT/MM (the decay-table law and the
  note-frequency table, which docs/166 does not state — named in the F-table). The other remaining `[?]`
  markers are the docs' own open items: MM has no local ROM (docs/170 §12 item 5), SM64 seq 0's
  runtime-only entries (docs/170 §12 item 1), an absolute pitch reference for SM64 pitch-unit 39
  (docs/165 §7.1/§15), and OoT sample bank 4's unreferenced data (docs/170 §12 item 2). §167.1's F-table is
  the single place citations live. Every `path:line` anchor was re-verified against the tree on 2026-11-08
  in the same pass (156 anchors resolved, 0 out-of-range; a token spot-check of the 90 most load-bearing
  anchors passes, and the one apparent miss — `driver.h:90` in the `90-92` range — is a range citation
  whose token is on :92).
* **Corroboration note:** the ABI tables N1 implements are docs/165 §6 (SM64, 37,182 decoded instruction
  sites) and docs/166 §5 (OoT/MM) — and docs/170's independent decoder counted **0 unknown opcodes over all
  144 sequences** (35 SM64 + 109 OoT), with 0 count mismatches against docs/166 §5's tables
  [C: docs/170 §5/§6/§11]. No number in this document contradicts docs/165/166/170 [M: cross-checked
  2026-11-08].
