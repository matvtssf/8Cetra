# 122 — PS2 / SPU2 support: the plan

**Status: EXECUTED THROUGH P5 (2026-10-21 → 2026-10-24).** P0's research report is
docs/123-ffx-square-ps2-format.md; the implementation record with every measured number, the mapped
effect laws and the named residuals is **docs/144-ffx-ps2-support.md**; the one-page round summary is
docs/STATE.md. The phase table in §122.4 is the plan as written; §122.6a records the resolutions, and
the deltas found while executing (the VU-meter buttons, the output-target reversal, the 0x60/0x61
reverb-send correction, stereo-pair layers, the per-core reverb split, the 448 KiB ff9 bank fit) are in
docs/144.

**⚠ DECISION CHANGE, the user, 2026-10-21 (this session): PS2 becomes a real OUTPUT target.**
Verbatim: *"the previous instructions said this was not going to be an output driver, but we
need to make this an output driver please. So FF10 music importing should target its own FF10
output driver and we should be able to export to psf2."* This **reverses D5 / §122.2.8 /
§122.6 item 10 / §122.7's first bullet**: there WILL be an FF10 output driver exporting PSF2,
and an FFX import targets it by default (ff9 remains an available downsize target with its
loss ledger). The output writer follows the established data-only pattern (docs/65 FF8): the
app emits the PSF2 **container + BGM + WD + psf2.ini** and takes the **driver binary
(`ffx.psf2lib`) from the user's own fixture set**, never shipping or emitting it. Encoder
shape and costing live in docs/123 §123.8 item 9; the phase table below has been updated.

**No product code changes accompany this document.** It records
the user's request
(2026-10-21), the measured state of the FFX fixtures and the PSF-SPU-Player oracle, the architecture
changes PS2 support needs, the research method that must precede them, and a phase plan.

## 122.0 The request

The user, 2026-10-21:

> "so we would need to start supporting more samples, more tracks (we can go up to 64 as far as I'm
> concerned), a new ARAM profile for PS2 output, 24 more hardware channels, the VU Meter would need to
> horizontally split in half to include the 24 more channels.. Instruments would definitely need bank numbers
> for more instruments, and possibly need to support more effects that we may not have support for.
> It's ambitious. I think we should do it.
> ok i need you to put together a plan for it. Keeping in mind that the PSF SPU MCP application does support,
> so our prompt would need to try to map out the opcodes as best it can, and use that PSF player to test
> things to find out exactly what they do. This might take a while"

So: a new **PS2/SPU2 hardware profile** (48 voices, 2 MB sample RAM, 48 kHz, two cores), a **64-track**
model ceiling, **bank numbers**, **more effects** where the PS2 driver has them, the **VU meter split** for the
second 24 channels, and a research round that maps the FFX BGM opcodes with the **PSF-SPU-Player MCP** as the
oracle. This is a multi-round effort; this document fixes the shape before code.

~~The target list from docs/120 (D5) is unchanged: PS2 is playback/session hardware and an input family, not a
new export target. FFX converts outward to `ff9` (24-voice downsizing, loss ledger) until the user decides a PS2
writer is worth a separate round.~~ — **superseded by the decision block at the top of this document
(2026-10-21): PS2 IS an output target.** The `ffx` writer exports PSF2 (data-only, user-supplied
`ffx.psf2lib`, §122.2.8), FFX importing defaults to it, and `ff9` remains available as the 24-voice downsize
target with its loss ledger.

## 122.1 Measured facts (2026-10-21)

**Fixtures.** `FFXPS2/` = **92 `.minipsf2` + `ffx.psf2lib`** (69,255 B), 42.1 MB. Each minipsf2 contains
`data/musicNNN.bgm` (sequence, 2–55 KB), `wave/waveNNNN.wd` (sample bank, 326 KB–1.0 MB) and `psf2.ini`.
`ffx.psf2lib` is the driver bundle: 7 IRX modules — `cdvdnul.irx`, `fakesif.irx`, **`ffx.irx`** (1.4 KB),
**`ffxpatch.irx`** (141 KB), **`libsd.irx`** (27 KB, Sony's SPU2 sound library), `myhost.irx`, `psf2.irx`.

**Songs and voices.** Track counts (BGM +8 field): **2..37, median 12**; 20 songs >16 tracks; 6 songs >24 —
Other World (37 and 35), Blitz Off (33), Challenge (31), Assault (30), Decisive Battle (25).
WD banks: median **499,712 B**, max **1,007,616 B**. Preliminary oracle measurements (3–10 s traces of
109 Battle, 105a Other World, 211 Blitz Off): **every active voice was on core 0**, 16–20 distinct voices,
max 14–19 simultaneous. The full corpus measurement is a P0 task — it decides how much of the 48-voice profile
FFX music actually uses, and whether a 24-voice fallback is honest for the default ff9 target.

**The oracle works on FFX.** `C:\AI_Work\PSF-SPU-Player` is the MCP measurement build (see `MCP-BUILD.md`):
`source/app/psf_spu_trace.c` drives the player's own PSF2 provider (`audacious-psf-psf2-spu-core`), logging
SPU2 register writes plus **2 cores × 24 voice snapshots** and core snapshots. Verified:
`psf_spu_trace.exe "FFXPS2\109 Battle.minipsf2" <out.jsonl> 2` → 2,692 register writes / 5,760 voice snapshots in
2 s, exit 0. The MCP server (`tools/mcp_server.py`) exposes `open_song`, `list_voices`, `pitch_trajectory`,
`register_writes`, `snapshot_at` and accepts `.minipsf2`/`.psf2`; the trace format has `k:"w"` writes,
`k:"v"` voice snapshots (core, voice, voll/volr/pitch/adsr1/adsr2/envx/ssa/lsa/nax/end) and `k:"c"` core
snapshots (master/reverb/keys/noise/pmod/reverb masks). The provider's SPU2 RAM constant is **2 MB**
(`AUDACIOUS_SPU2_RAM_BYTES = 2*1024*1024`).

**One oracle gap to close in P0.** The trace tool's write decoder was written for the PS1 (0x1F801C00); FFX
writes arrive at EE addresses around `0xBF900000` and are currently logged as `reg: OTHER`. Mapping opcode
effects to voice registers therefore needs an SPU2 address decoder (core/voice/register offsets) — best added
locally to the oracle build (additive change in the external tool, not shipped) or post-processed from the
logged addresses using the documented SPU2 register layout. Snapshots already give the semantic state.

**The format.** VGMTrans's `SquarePS2` format (BGM sequence + WD bank) decodes the container:
`BGM ` header (ID +4, WD ID +6, nTracks +8, PPQN +0xE, track table +0x20), `WD` bank (0x20-byte regions:
sample offset, loop start, ADSR1/2, finetune, unity key, key-high, attenuation, pan). Its opcode decode is
partial: notes `0x10`–`0x13`/`0x18`/`0x1A`, program `0x20`, volume `0x22`, expression `0x24`, pan `0x26`,
sustain `0x3C`, pitch bend `0x5C`, tempo `0x08`, time sig `0x0C`, loops `0x02`/`0x03`, plus a long list of
"no idea" opcodes (`0x0A`, `0x0D`, `0x19`, `0x28`, `0x31`, `0x34`, `0x35`, `0x40`, `0x47`, `0x48`, `0x50`,
`0x58`, `0x5D`, `0x60`, `0x61`, `0x7F`, …). It is **not** an AKAO format (no AKAO version applies); it is
Square's PS2 engine on top of Sony's `libsd` SPU2 library.

**What the app has today.** Player: 24 voices, one PSX reverb, sample RAM budget from the driver profile
(512 KiB); `spu_voice.h` sizes a 1 MB RAM vector. Model: `kMaxTracks = 24`, `kMaxModelTracks = 32`,
`Sequence::trackBits` is a `uint32` (24 meaningful bits). VU: `SpuChannelStrip` in `ui/shell.cpp` draws 24
cells with 12×2 / 24×1 auto-layout. Bank model (`play/akao_bank.h`) has programs/articulations but **no bank
number** — the FF9 `FE 14` bank slot is sequence-level today. PSF loader is **PSF1-only** (`core/src/psf/
psf_file.cpp`); nothing decodes PSF2, BGM or WD. Effects: the model's `EffectKind` set (docs/114) plus typed
nodes (docs/115/116) is the vocabulary a PS2 driver's effects must map into.

## 122.2 Target architecture

### 122.2.1 Hardware profiles (session)

Introduce a first-class `HardwareProfile` distinct from the output driver: voices, cores, sample-RAM bytes,
output rate, reverb architecture, channel-strip size. Two profiles at first:

* **PS1** (the behaviour at the time of writing — the only profile then; the session's target driver now
  selects the engine, docs/189): 24 voices, 512 KiB RAM, 44.1 kHz output path, PSX reverb.
* **PS2/SPU2**: **48 voices (2 cores × 24)**, **2 MB sample RAM**, **48 kHz**, per-core registers and reverb
  (two cores, 24 voices each, same SPU-ADPCM/ADSR family), plus the session's own VU/ARAM presentations.

The profile drives the Player (voice arrays, core grouping, allocation), the ARAM budget, the audio-rate
handling, the VU strip and the tests. Song imports declare which profile they need; the shell switches profiles
when the session/import does. ~~A PS2 session is playback hardware, not an export target.~~ — **reversed
2026-10-21 (§122.0): the `ffx` writer exports PSF2 and an FFX import targets it by default.**

### 122.2.2 Model capacity: tracks up to 64

`kMaxModelTracks` 32 → **64**; `Sequence::trackBits` and every track mask (Player allocation, live states,
muters, effect lanes, writers' masks) widen to `uint64_t`; the 24-bit AKAO format limit stays a format
constraint for PS1 targets. The track list, piano roll, effect lanes, rack, keyboard map and export/bake code
all need the new ceiling (PS2 import can legitimately use >32 tracks while an ff9 target downsizes to 24).
The ff9/ff7 writers keep their own caps and report reductions in the loss ledger.

### 122.2.3 Sample memory: the PS2 ARAM profile

The ARAM pane becomes profile-aware: PS1 (512 KiB), PS2 (2 MB; work area/reserve accounted like PS1). The
Player's sample RAM vector sizes from the profile rather than a constant; bank byte accounting, driver reserve
and reverb work area are profile values. PS2 SPU-ADPCM is the same family as PSX (16-byte blocks / 28
samples), so sample transcoding is near-identity; rate conversion is the open question (48 kHz native vs the
app's output device rate — decide in P1, with the P0 research recording actual sample rates).

### 122.2.4 Instrument banks and bank numbers

Banks gain an explicit **bank number** and the instrument identity becomes bank+program. Concretely:
`AkaoBank` gets a bank id (or a bank table where a song uses several); articulations carry their bank; program
changes can select (bank, program) where the source has bank select; the instrument browser groups by bank;
the FF9 target maps to its `FE 14` bank slot, FF7 flattens with a counted loss. FFX's WD banks associate a WD
id with each BGM, and the research must confirm whether a song can reference more than one WD (bank numbers in
the format) before the model is fixed.

### 122.2.5 Effects

SPU2 inherits the PS1 SPU's effect family (ADSR, reverb) and Square's PS2 driver adds its own command set;
the P0 opcode table decides which effects are real and how they map. The standing rules apply: every effect
that lands in the model gets an existing lane/typed node or new ones (docs/114/115/116 convention, en+ja,
explanations), and anything approximated/dropped is named in the report. No silent support.

### 122.2.6 UI

* **VU meter**: `SpuChannelStrip` becomes profile-aware. PS1 keeps 24 cells. PS2 draws **48 channels split
  into two rows of 24** (core 0 top, core 1 bottom) with a clear divider/labels; wide windows may keep a
  single 48-cell row with a divider, narrow windows use 2×24 (the existing width-driven layout rule grows a
  profile term). Tooltips/locale strings updated (en+ja). Screenshots are part of verification.
* **ARAM pane**: PS2 budget (2 MB), bank/sample totals, driver reserve.
* **Track/effect surfaces**: 64-track ceilings, scrolling/limits, bank-labelled instrument rows.
* **Transport**: meter/channel strip reflects the session profile.

### 122.2.7 Input: PSF2 + SquarePS2 + WD

New loader path: PSF2 container support (16-byte header, directory of 48-byte entries, block-compressed
files, `_lib`/psf2lib chaining, `data/musicNNN.bgm` + `wave/waveNNNN.wd` + `psf2.ini`) → FFX input driver
(structural detection; BGM decode to the model; WD bank decode to `AkaoBank` with bank numbers and transcoded
SPU-ADPCM samples; diagnostics for every approximated/dropped command) → session profile PS2 by default for
this source. Open/Song List filters for `.minipsf2`/`.psf2`; id `ffx` (game-style ids like the other PSX/PS2
rounds); default output target ff9 per D5.

### 122.2.8 Output — REVERSED 2026-10-21: there IS a PSF2 writer

~~No new writer. FFX → `ff9` downsizes 48→24 voices (allocation/merging/dropping counted), trims the bank to
the target's 448 KB profile where necessary, and emits a loss ledger.~~ — **the user made PS2 an output
target (see the decision block at the top).** The output family is:

* **`ffx` output driver (new, P4)**: model → SquarePS2 **BGM** (encoder over the 128-opcode
  table in docs/123 §123.3 — every FFX-used opcode has a measured width and effect law) +
  model → **WD** bank (regions/samples; samples are SPU-ADPCM with 16-zero delimiters, so a
  PS1 sample collection transcodes near-identity) + a **PSF2 container writer** (the same
  layout `scratch/ps2/psf2tool.py` already rebuilds). The **driver binary is user-supplied**:
  the exporter resolves `ffx.psf2lib` from the source fixture folder / a configured path,
  exactly like FF8's data-only overlay + user-supplied `ff8.psflib` (docs/65) — this
  repository never emits Sony/Square code.
* **Default target for an FFX import = `ffx` (PSF2)**; `ff9` stays available as the 24-voice
  downsize target with its loss ledger (48→24, bank trim, counted drops), as do FF4/5/6 with
  a loud ledger.

## 122.3 Research first (P0) — map the opcodes with the PSF-SPU-Player as oracle

The user's instruction: use the PSF SPU MCP application to find out exactly what the commands do. The method,
drawing on the XG (docs/118) and TOSE/DS rounds:

1. **Extract and inventory.** Add/keep a PSF2 unpacker (scratch first): list each minipsf2's internal files,
   extract `ffx.psf2lib`'s seven IRX modules, extract every song's BGM and WD. Confirm `ffx.irx` vs
   `ffxpatch.irx` vs `libsd.irx` roles.
2. **Disassemble the driver.** IOP is MIPS R3000A, so the repository's MIPS machinery (the `psfinfo --mips`
   engine used on PS-X EXEs) can be adapted to raw IRX text, or a scratch Capstone/objdump path. Find the BGM
   command dispatch table, its 256 handlers, operand widths and register/state effects, exactly as docs/118 did
   for XG. VGMTrans's SquarePS2 case list is the skeleton; every "no idea" must be resolved or named.
3. **Corpus opcode census.** Parse all 92 BGM files with the known widths, count opcode usage, list what the
   music actually uses, and report unknown/ambig­uous commands.
4. **Synthetic-test tracks (the decisive step).** Repack a minipsf2 with a hand-written BGM (keep the original
   WD/psf2.ini/psf2lib) that emits one command at a time, play it through the PSF-SPU-Player MCP trace, and
   read the SPU2 register writes / voice snapshots. This turns every command into a measured law
   (volume/velocity scaling, pan, pitch, ADSR fields, expression, bends/portamento, reverb, tempo, bank
   selection, loops). Record the round-trip proof: same bytes → same register stream.
5. **Voice allocation and core usage.** Trace representative and dense songs (and the full corpus where cheap):
   voices used per core, max simultaneous, whether BGM ever uses core 1, and how BGM tracks map to voices.
   This decides profile behaviour, the ff9 downsizing policy and the VU semantics.
6. **WD/bank laws.** Region fields, sample rate/loop rules, bank ids, associated-WD selection, bank numbers.
7. **Deliverable:** `docs/<next-free>-ffx-square-ps2-format.md` with the opcode table (all 256, evidence-tagged
   [M]/[C]/[U]), the effect laws, the corpus census, the voice/allocation findings, the bank/sample laws, and
   a costed plan for P1–P4. Probes under `scratch/ps2/`; no product code in P0.

**Oracle notes for the prompt.** The trace tool currently decodes PS1 register addresses only; P0 must map the
SPU2 register blocks (`0xBF900000`-space writes; 24 voices + control per core) either by a local additive
change in the PSF-SPU-Player build (external tool, not shipped) or by post-processing the logged addresses.
The trace/snapshot JSONL and the MCP tools are cached under `scratch/trace-cache` by the MCP server; the same
data can be produced directly with `psf_spu_trace.exe <minipsf2> <out.jsonl> <seconds>`. MOTW check on every
external binary; never launch the GUI players.

## 122.4 Phases

| Phase | Work | Size | Depends on | Exit |
|---|---|---|---|---|
| **P0** | Research above; format doc | M/L | — | Docs/…-ffx-square-ps2-format.md complete; opcode table + laws + voice findings + synthetic proofs |
| **P1** | Session **HardwareProfile** abstraction (PS1/PS2), Player 48 voices/two cores/2 MB/48 kHz behaviour, 64-track model ceiling, bank numbers, VU 48 split + ARAM profile, effect-lane capacity | L | P0 (profile laws) | A PS2 session can play a test bank at 48 voices/2 MB; PS1 sessions unchanged (gates); VU screenshot shows two rows |
| **P2** | PSF2 loader; FFX input driver (BGM→model, WD→bank, samples→SPU-ADPCM, bank ids, effects, diagnostics); open/Song List; default ff9 | L | P0, P1 | 92/92 songs import with measured counts; playback non-silent; corpus census matches P0 |
| **P3** | Effects/fidelity: map the measured laws into model cues; new typed nodes/tabs only where docs/114 rules require; reverb/ADSR; oracle-parity tests | M | P1, P2 | Oracle trace parity within stated tolerance; effect lanes/nodes verified; en+ja |
| **P4** | Output (both writers): **`ffx` PSF2 writer** — BGM encoder (docs/123 opcode table), WD encoder, PSF2 container writer, user-supplied `ffx.psf2lib` resolution, FFX→PSF2 round-trip vs the oracle; **and** FFX→ff9 downsizing (48→24 voices, bank trimming, allocation/merge/drop) + loss ledger | L | P2, P1 | Export→re-import non-silent for BOTH targets; PSF2 export plays in the oracle with parity to the source; per-song ledgers; documented losses |
| **P5** | Hardening: corpus gates, performance (48 voices/2 MB/64 tracks realtime), memory, docs/STATE, package if asked | M | P1–P4 | Full verification bar below |

P0/P1 can run in the same round; P2 depends on both. Expected to span several rounds ("this might take a
while") — each phase is independently verifiable and committed.

## 122.5 Verification bar

* **P0**: doc claims carry [M]/[C]/[U]; opcode table complete for the 92-song corpus; synthetic proofs for the
  laws used; probes reproducible (commands recorded).
* **P1+**: zero warnings in `ui/`; every `ctest -N` test green incl. all `gate_`; every `--selftest-*` exits 0;
  `--ui-strings` en+ja; screenshots looked at (VU split, ARAM profile, a bank-numbered instrument row, a PS2
  song playing); one build tree `build-ui`; no stray processes.
* **Oracle tests** are fixture-gated: the trace path / PSF-SPU-Player availability is an environment check, and
  missing it is a named SKIP (never a green fake). Register/voice parity is compared against the P0 traces.
* Corpus: 92/92 FFX songs import; track/voice/opcode counts match the P0 census; playback and ff9 export
  non-silent; performance realtime for the PS2 profile.
* Packaging only on request (`tools/package_dist.ps1 -BuildDir build-ui`).

## 122.6 Risks and open decisions

1. **Oracle dependency.** The MCP build is an external tool (BSB/GPL/PeOPS2); use it as a measurement oracle,
   never vendor its code into the product. Its PS1-only write decoder must be extended for SPU2 (P0).
2. **IRX disassembly.** `ffxpatch.irx` is 141 KB — the game's patched sound code may live there rather than in
   `ffx.irx`; `libsd.irx` is Sony's library. P0 must identify which module owns the BGM interpreter before
   committing to handler addresses.
3. **Synthetic PSF2 repacking.** Need a safe container writer for tests (P0 scratch tool); it also proves our
   understanding of the container.
4. **Core usage.** Preliminary traces show FFX music on core 0 only (≤24 voices). If the corpus confirms it,
   the 48-voice profile is for the platform/future titles and for the session's honesty, not a hard FFX need —
   the plan still builds it, but the risk profile for FFX playback drops.
5. **Rate.** PS2 is 48 kHz; the app's audio path is built around 44.1. P1 decides native 48k mixing vs
   resampling, with pitch/tempo consequences measured.
6. **Track ceiling refactor.** Widening `trackBits` to 64 touches the model, Player, live state, UI, importers
   and writers; it must land with gates green, not as a big-bang rewrite.
7. **Bank-number migration.** Existing imports have no bank ids; the model needs a default bank 0 and a
   migration path for FF9's `FE 14` slot semantics.
8. **Effect coverage.** Any FFX command with no model representative is dropped with a diagnostic; new lanes
   only when the effect is audible and per-track (docs/114 rule).
9. **Open decisions for the user:** confirm the VU split shape (two rows of 24 vs a single 48 row with a
   divider at wide sizes); native 48k session vs resample; whether the PS2 profile should be selectable on any
   song (e.g. cross-playing) or only on PS2 imports; and whether a PS2 **output** writer ever joins the target
   list (currently no, D5).
10. ~~**No PS2 output target.**~~ **REVERSED by the user, 2026-10-21** (decision block at the top):
    PS2 IS an output target; an FF10 output driver exports PSF2 (§122.2.8, docs/123 §123.8 item 9).

### 122.6a Resolution status (executed 2026-10-21 → 2026-10-24)

Each risk above is closed or has a named, measured residual. The implementation record is
docs/144-ffx-ps2-support.md; the round summary is docs/STATE.md.

1. **Oracle dependency** — closed. The write decoder was extended for SPU2 in the external MCP build
   (docs/123 §123.7: `0xBF900xxx` space, 2×24 voice snapshots, per-core control); no oracle code is in
   this repository. The remaining limit is honest: `psf_spu_trace` logs registers/snapshots, not PCM, so
   "reverb wet-audio parity" is not measurable with it (docs/123 §123.7, docs/144 §3).
2. **IRX roles** — closed. `ffxpatch.irx` (141 KB) owns the BGM interpreter; the dispatcher is at
   `0x6314` with its 128-entry table at `0x17500`; `libsd.irx` is Sony's library (docs/123 §123.3).
3. **Synthetic PSF2 repacking** — closed. `scratch/ps2/psf2tool.py` rebuilds a minipsf2; an unmodified
   repack produced a byte-identical oracle trace (docs/123 intro), which is what makes the synthetic-law
   measurements admissible.
4. **Core usage** — measured and corrected. **Core 1 IS used by 3 songs** (110 Victory!, 221 Ride ze
   Shoopuf, 412 Darkness, max 6 simultaneous); max simultaneous on core 0 = 24; no song exceeds 24
   core-0-only distinct voices (docs/123 §123.6). The 48-voice profile therefore serves real songs, and the
   ff9 downsize touches 3 songs plus two at-exactly-24 cases.
5. **Rate** — decided in P1: the mix stays at the session's output rate; the SPU pitch unit is
   44100-referenced on both chips, so native-48k mixing was measured to change nothing audible. Recorded in
   `config/driver.h` (`HardwareProfile::dacRate` comment) and pinned by `tests/player_dynamic_alloc.cpp`.
6. **Track ceiling** — landed as `kMaxModelTracks = 64` + `uint64_t trackBits` (commits `ce5ca62`,
   `8323526`), writer caps unchanged at their own formats' limits.
7. **Bank numbers** — landed as `AkaoBank::id` (commit `5837b3b`); FFX sets it to the WD id (92/92 checked)
   and the instrument rows are bank-labelled (docs/144 §2). The FFX format has one WD per song (docs/123
   §123.8 item 4), so the multi-bank machinery is unnecessary for FFX but the identity slots into FF9's
   `FE 14` semantics.
8. **Effect coverage** — every FFX-used command maps or is dropped with a `square-ps2: dropped 0xNN` line
   (docs/123 §123.3, docs/144 §3); the P3 effect set (sustain, bend+sensitivity, LFO 1/2, ADSR fields, track
   flags, tempo map) is carried into the model's existing vocabulary. The FFX-unused [U] opcode bodies are
   listed for completeness and cannot be reached by the 92-song corpus.
9. **Open decisions for the user** — all four answered by later instructions: the VU views became the
   SFC/PSX/PS2 system-mode buttons (8/24/48 cells) at the user's 2026-10-22 request (docs/144 §2); the rate
   is the session rate (risk 5); the buttons make the PS2 view selectable on any song, with an FFX import
   defaulting to it; and the PS2 output writer was ordered on 2026-10-21 (risk 10).
10. **No PS2 output target** — reversed; the `ffx` writer landed (commit `bb421c0`, docs/144 §4).

## 122.7 Non-goals

* ~~No PS2 output writer~~ **reversed 2026-10-21** (§122.2.8); no other PS2 games in the first round (FFX only; the profile is reusable later).
* No emulator in the product; the oracle stays external.
* No XA/CD streamed audio, no 2SF-style ARM/IOP code execution in the app — we decode data, not run the game.
* No real-time cross-profile conversion; downsizing is a bake with a ledger.
* No DAW/audio-workstation scope.

## 122.8 P0 prompt (hand this to the 3AM research agent)

```text
PS2/SPU2 research round — map the Final Fantasy X (Square PS2) BGM driver with the PSF-SPU-Player oracle.
Read docs/122-ps2-spu2-support-plan.md first; this is P0 of it. Research only: no product code changes; probes
under scratch/ps2; deliverable a docs/ document with evidence. Create a goal with max_goal_rounds 256 and do
not stop mid-list. Headless only; check Zone.Identifier on every external binary; never launch GUI players;
fixtures never committed.

What is already measured (reuse):
- FFXPS2/ = 92 .minipsf2 + ffx.psf2lib (69,255 B). Each minipsf2 holds data/musicNNN.bgm (2-55 KB),
  wave/waveNNNN.wd (326 KB-1.0 MB), psf2.ini. ffx.psf2lib holds 7 IRX modules: cdvdnul, fakesif, ffx (1.4 KB),
  ffxpatch (141 KB), libsd (27 KB), myhost, psf2 - all ELF (7f454c46).
- BGM +8 = track count: corpus 2..37, median 12; 6 songs >24 (Other World 37/35, Blitz Off 33, Challenge 31,
  Assault 30, Decisive Battle 25). WD banks median 499,712 B, max 1,007,616 B.
- Oracle: C:\AI_Work\PSF-SPU-Player (MCP measurement build; see MCP-BUILD.md). Verified:
  source\build\mingw32-release\psf_spu_trace.exe "FFXPS2\109 Battle.minipsf2" out.jsonl 2 -> exit 0, 2692
  register writes, 5760 voice snapshots, provider audacious-psf-psf2-spu-core. JSONL: k="w" (pos, addr, value,
  reg="OTHER" today), k="v" (core, voice, active, voll, volr, pitch, adsr1/2, envx, ssa, lsa, nax, end),
  k="c" (core, masterL/R, reverbL/R, keyon/off, noise, pmod, reverb masks). MCP server tools/mcp_server.py
  exposes open_song / list_voices / pitch_trajectory / register_writes / snapshot_at, accepts .minipsf2/.psf2.
  The provider's SPU2 RAM constant is 2 MB. The trace tool decodes PS1 register addresses only, so PS2 writes
  appear at EE addresses ~0xBF900000 with reg="OTHER": add SPU2 core/voice register decoding (locally in the
  oracle build, additive, not shipped, or post-process using documented SPU2 layout).
- VGMTrans src/main/formats/SquarePS2 (SquarePS2Seq.cpp, WD.cpp, SquarePS2Scanner.cpp) parses BGM+WD but its
  opcode list is partial (notes 0x10-0x13/0x18/0x1A, program 0x20, vol 0x22, expression 0x24, pan 0x26,
  sustain 0x3C, pitch bend 0x5C, tempo 0x08, time sig 0x0C, loops 0x02/0x03; unknowns 0x0A/0x0D/0x19/0x28/
  0x31/0x34/0x35/0x40/0x47/0x48/0x50/0x58/0x5D/0x60/0x61/0x7F).
- Preliminary voice traces (3-10 s on 109/105a/211): all active voices on core 0; 16-20 distinct, max 14-19
  simultaneous. Confirm or correct over the corpus.

Do:
1. PSF2 unpack/repack tooling (scratch/ps2): list and extract internal files; a writer that rebuilds a
   minipsf2 with a modified BGM but original WD/psf2.ini/lib; verify the rebuilt file plays in the oracle.
2. Extract and identify the 7 IRX modules; disassemble the IOP MIPS R3000 code (adapt the psfinfo --mips engine
   or a scratch disassembler) to find the BGM command dispatch table and all 256 handlers: operand widths,
   registers/state written, and the exact law. VGMTrans's cases are the skeleton; resolve every "no idea" or
   name it [U].
3. Corpus census over all 92 BGM files: track counts, opcode counts, unknown usage; name what music uses.
4. Synthetic-test tracks: one command per test through the rebuilt minipsf2, traced in the oracle; measure
   volume/velocity, pan, pitch, ADSR overrides, expression, pitch bend/portamento, modulation/vibrato if any,
   reverb, tempo/tempo slides, bank select, loops, and key-off/tie behaviour. Record the round-trip proof.
5. Voice allocation: per-core active counts over time for all songs; whether core 1 is ever used by BGM;
   track-to-voice mapping; max simultaneous voices per song. This decides profile and downsizing policy.
6. WD/bank: region fields, sample rate/loop rules, bank ids and associated-WD selection, whether a BGM can
   reference multiple banks.
7. Deliver docs/<next-free>-ffx-square-ps2-format.md: opcode table (all 256, [M]/[C]/[U] + evidence), effect
   laws in physical units with the conversion each implies for our model, corpus census, voice/allocation
   findings, bank/sample laws, and a costed P1-P4 plan update. Commit/push docs only; probes stay uncommitted.
```

## 122.9 References

docs/120 (universal hub/project plan; target list D5), docs/114–116 (effect lanes/typed nodes), docs/117
(instrument catalogue), docs/118–119 (XG research/implementation pattern), `PSF-SPU-Player/MCP-BUILD.md` and
`source/app/psf_spu_trace.c`, VGMTrans `src/main/formats/SquarePS2/`, `FFXPS2/` fixtures, PCSX2 SPU2 docs and
Copetti's PS2 architecture article for hardware facts.
