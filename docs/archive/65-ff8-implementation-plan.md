# 65 — FF8 as an input and output driver: the implementation plan
> **PLAN EXECUTED (verified 2026-10-25): this plan was implemented - FF8 input (docs/68) and FF8 output (docs/83/85/86); config/driver.h marks FF8 Current in both directions. "Not implemented" below is the 2026-10-17 state.**


**Status: final planning document (2026-10-17, closing pass). Not implemented. No product code was changed to
write it, and none should be changed until the Lead merges this plan.** **All research docs (61-66) are
integrated**, including the final census, the driver code map, the bank/use-set census, the external
references and the census closing pass (Appendix E), plus the external verification pass (docs/66 §13). The
tick calibration is settled: the driver's hardware timer is **240.000 Hz** (RCnt2 reload `0x44E8`, PSCL /8;
docs/66 §13) and the product pins the file's 240-family law, with the oracle's sequence clock running at
×250/240 as a trace-calibration factor. The 25/24 itself is now explained as an **emulator-shell artifact**
(1.040–1.042 CPU slices per emitted audio sample; docs/64 §7.5), so nothing about FF8 timing remains open.
§9.2 is the closing ledger and
**Appendix D is the Phase-1 kickoff checklist**.

This is the executable plan for making Final Fantasy VIII's AKAO (`VERSION_3_1`, PlayStation) a first-class
music system in 8Cetra, in both directions:

* **FF8 as an INPUT driver** — open the user's own `FF8PSF/` set (82 `.minipsf`, 86 self-contained `.psf`,
  one `ff8.psflib`), decode its VERSION_3_1 sequences and instrument/sample banks into the document model,
  edit them, and play them with FF8's own semantics (multisample instruments, dynamic channel priority, 24
  SPU voices, per-song and shared sample banks).
* **FF8 as an OUTPUT driver** — take a document from any supported source (FF7, FF4/5/6, FF1/2/3) or from an
  FF8 song, and write a playable FF8 PSF: a VERSION_3_1 sequence, a 16-slot melodic instrument bank with
  multisample key regions, a drum kit, a per-song sample collection of PSX ADPCM, and a container that
  layers onto the user-supplied FF8 driver/sample psflib.

It also defines the two conversions the user asked for by name: **FF7 → FF8 with the channel-priority
system turned on**, and **FF8 → FF7 "downgraded"** so the channels stick to their tracks.

The user's own framing governs the whole plan:

> "FF8 is the accumulation of all the drivers that came before it too... Lean HEAVILY on FF7 as it's very
> likely FF8's driver is just FF7's with extra features."

So the plan treats FF8 as **FF7's model plus four deltas**, each of which is named and handled explicitly:

| # | Delta | Where it bites |
|---|---|---|
| D1 | Multisample instruments (key-split regions, per-region ADSR) | bank model, high-note handling, both conversions |
| D2 | Dynamic channel priority allocation (track ≠ voice; 1..24 voices per track) | the player, the UI, every converter |
| D3 | Per-song instrument sets (16 melodic + drum kit) and per-song `AKAO` sample collections plus two shared ones | bank loading, ARAM accounting, PSF packaging |
| D4 | The VERSION_3_1 sequence encoding (0x40 header, u32 track mask, note byte carries its own length, version-specific opcode meanings) | decoder, encoder, everything that switches on an opcode |

Everything else in FF8's driver — the effect vocabulary, the 48 PPQN tick base, the SPU voice hardware, the
reverb unit, the drum-kit concept — is **shared with FF7** and must ride the existing code, not be rebuilt.

---

## How to read this document

| Section | Answers |
|---|---|
| §0 | The executive summary: what we know for certain, what is still uncertain, and the decisions taken |
| §1 | Current-state audit: exactly what exists in the repository today, cited to file and line |
| §2 | Gap analysis: FF7's model vs what FF8 needs, one gap at a time |
| §3 | Capability matrix: FF7 vs FF8 vs FF9 vs the SNES/NES sources |
| §4 | FF8 input driver design: open, discover, decode, model, extract, validate |
| §5 | FF8 playback design: the 24-voice priority allocator, envelopes, LFOs, ARAM, UI metadata |
| §6 | FF8 output driver design: sequence encoder, instrument bank builder, sample collector, PSF packaging |
| §7 | Conversion rules, precise and testable, with the loss lists |
| §8 | Phased plan with exit gates, module-by-module file list, UI work, meters |
| §9 | Risk register, open questions, recommended order of work |
| §10 | Acceptance checklist tied to the user's stated requirements |
| §11 | Priorities |

### Evidence tags

This dossier already has a tag convention (`docs/README.md`, "Verification legend"). This plan adds two local
tags so a reader can tell a claim about *this repository* from a claim about *FF8*:

| Tag | Meaning |
|---|---|
| **[V]** | Verified: measured in this repository or on the fixtures, with the file/line or command cited. |
| **[D-nn]** | Sourced from the research docs `docs/61`–`docs/66` (driver reference, bank format, opcode census, driver code map, external references). The docs may lag this plan; the tag says which one to check. |
| **[I]** | Inferred by this plan from the evidence present, not yet measured. Must be discharged by a test or a fixture measurement before it becomes a coding dependency. |
| **[U]** | Unverified / open. Listed in §9.2 so it cannot be forgotten. |

**Research integration status.** **All research docs (61-66) have landed and are integrated here**, including
the Lead's driver reference (`docs/61`), the bank/sample format + census + use-set (`docs/62`), the final
opcode/effect census and closing pass (`docs/63`, Appendix E), the driver code map (`docs/64`, including the
allocator, effects, timing and tables) and the external references (`docs/66`). The **closing ledger** is §9.2
and **Appendix C**; the tick calibration is settled as a factor (§4.6, P-10) on top of the now-closed
hardware clock (240.000 Hz, docs/66 §13), and the 25/24 is an emulator-shell artifact (docs/64 §7.5) with no
product dependency; nothing about FF8 timing remains open. **Appendix D is the
Phase-1 kickoff checklist** — PR-sized, in implementation order, each with its files, test and dependency.

Anything not tagged is structural reasoning from the cited code.

---

## 0. Executive summary

### 0.1 What we now know for certain

**About the repository (all [V], file:line in §1):**

1. **The driver registry already has FF8's row and the correct capability flags.** `config/driver.h:295`
   declares `ff8` at `AkaoVersion::V3_1`, `ChannelAllocation::LowestPriority`, budget
   `{24, 512 KiB, 24}`, `channelPriorityEffect = true`, `adsrReleaseAlternation = false`,
   `legatoMode = false`, `multisample = true`. Compile-time `static_assert`s already refuse a dishonest
   multisample or legato claim (`driver.h:605-624`). Nothing in `core/` honours those flags for FF8 yet:
   the player still maps track → voice one-to-one, and the importers still bake high samples because
   `defaultDriver().multisample` is false.
2. **The codec is VERSION_1_0 only, at one fixed layout.** `codec/akao/akao_seq.h:33-40` hard-codes the
   0x14 header, track bits at 0x10, pointer table at 0x14, 48 PPQN. `decode()`/`decodeAt()`/
   `findSequences()` are V1_0 functions. There is no version parameter anywhere in `codec/akao`.
3. **The PSF pipeline is container-complete and already handles the FF8 file shape.** `loadChain()`
   implements the `_lib`/`_libN` recursion (`core/src/psf/psf_file.cpp:456-496`), `flatten()` superimposes
   overlays by VMA (`:499`), and `makeSelfContained()` merges a chain into one program for export
   (`psf_file.h:160-175`). FF8's MiniPSFs use exactly this mechanism: 82 of them share one `ff8.psflib`.
4. **The document model is already separated into events/tracks/sequence with raw operand bytes**, and the
   encoder is a byte-exact round-tripper driven by a decoded model plus a declared "uncovered bytes"
   overlay (`codec/akao/akao_encode.h:83-179`). That is the right seam for a second version: the model
   carries opcode bytes verbatim, so a V3_1 walk can reuse the same `Event` struct and the same
   "uncovered bytes are preserved, never invented" discipline.
5. **The instrument model already anticipates multisample.** `config/instrument_model.h:81-97` gives an
   `Instrument` a `std::vector<int> samples`, and its header comment says FF8/FF9 "need many-to-one, which
   is why the assignment is a list rather than a single index". The **bank** layer is still one articulation
   per program (`play/akao_bank.h:143-240`: `programMap`, `articulationForProgram`, `pitchFor(key,
   articulation)`), so the model needs the region/key-range dimension that the *instrument* model already
   holds.
6. **The player is a full SPU synthesiser with 24 voices, ADSR, loop flags, reverb, per-track effects,
   and two existing "a track may own a second voice" mechanisms** — the `0xF4` overlay layer
   (`player.h:924-981`, docs/21) and the `0xF8` alternate voice (`player.h:982-991`). So "one track can
   sound on more than one voice" is *not* new to the engine; what is new is that FF8 chooses the voice
   **per note by priority** rather than once per track.
7. **Sample transcoding already exists end to end.** PSX ADPCM decode and encode are in the tree
   (`chip/spu_adpcm.h`), the bank builder already does BRR → PCM → resample → ADPCM with measured SNR and
   loop-boundary correction (`play/akao_bank.h:242-323`, `Ff4BankRow`/`akao_bank.cpp`), and the image
   splice writer exists (`replaceBankInImage`, `akao_bank.h:567-575`). FF8's output sample bank is the same
   problem the FF4/FF5/FF6 imports already solved, with a different record format.
8. **Export is surgical-patch against the source container** (`edit::exportSong`, `song_edit.h:399-405`),
   with a caller-supplied `ImageRewrite` hook for bank replacement (`:360-371`). That hook is exactly where
   an FF8 bank builder plugs in, and the reason it exists (a replaced bank must force a self-contained
   container) applies to FF8 unchanged.
9. **The UI already distinguishes "driver the song is labelled with" from "driver that is running"**
   (`ui/shell.cpp:11454-11468`, `runningDriver()`), and gates NES/SF2 multisample behaviour off the
   registry flag (`ui/shell.cpp:6444-6447`, `:8250-8253`). The FF8 work therefore has a place to switch on
   without inventing a new UI concept: flip FF8 to `Current`, make `runningDriver()` able to be FF8, and the
   meters/labels follow the registry as designed.

**About FF8's data on the user's fixtures (measured: the Lead's descriptor census over all 86 `.psf` files,
`scratch/ff8/lead/descriptors.json`; the committed form will be docs/62):**

10. **Two fixture forms exist and both must open.** `FF8PSF/` holds **86 `.psf`** (self-contained, avg
    160,510 B, max 487,691 B, total 13.16 MB) and **82 `.minipsf`** (overlay only, avg 144,564 B, total
    11.31 MB), plus one 275,299-byte `ff8.psflib` and an `info.txt`. The `.minipsf` files are named
    `FF8 <nnn> <title>.minipsf` and carry `_lib=ff8.psflib`; the `.psf` files are the fully layered
    versions. **The importer must open both**, prefer neither by filename, and prefer the `.minipsf` +
    psflib route when both are present in one folder (it is the route that exercises shared-bank
    resolution) — but a bare folder of `.psf` files must work on its own (those are already flattened).
11. **The psflib is FF8's main game PS-X EXE**, loaded at text VMA `0x80010000`, 0x190800 bytes, with the
    driver/sound system and **two shared AKAO sample collections patched into its BSS region** at VMA
    `0x800C0000` (collection id 0) and `0x800D0000` (collection id 5). In file terms those are offsets
    `0xB0800` and `0xC0800` of the decompressed program (text-relative `0xB0000`/`0xC0000` plus the 0x800
    PS-X EXE header) — the two numbers that look contradictory in earlier notes are the same address
    measured from different bases, and this plan uses the VMA form. These are the "global" samples — the
    strings the user remembers.
12. **Each song is an overlay at text VMA `0x80100000`**, 0x70800 bytes for the normal songs (0x1D0800 /
    1,902,592 for the four large 9xx files, whose `.psf` is the base + overlay already merged and whose
    text VMA is therefore `0x80010000`). The overlay begins with a **5 x `u32` descriptor**:

    | Overlay offset | Field |
    |---|---|
    | `+0x00` | constant 2 |
    | `+0x04` | sequence offset (`0x14` in every measured song) |
    | `+0x08` | sequence size |
    | `+0x0C` | per-song sample-collection offset |
    | `+0x10` | per-song sample-collection size |

    followed by the **AKAO VERSION_3_1 sequence at `+0x14`**, then a **16-entry melodic instrument bank of
    8-byte key-split regions** (each region: an articulation id plus attack/sustain/release bytes), then
    an **optional variable-length drum kit** (one 8-byte record per key up to the highest used key, then a 4-byte
pad; 50..92 records measured), then the **per-song sample collection** (0x40-byte header +
    0x10-byte articulation records + PSX ADPCM sample section). The drum kit is present in **78 of 86**
    songs. All 86 songs carry exactly one sequence and all 86 declare **reverb type 4**.
13. **The VERSION_3_1 sequence header is 0x40 bytes**, not FF7's 0x14: `AKAO`, id `u16`, size `u16`,
    reverb type `u16`, a sample-set id at `+0x14`, a **`u32` track mask at `+0x20`** (so the ceiling is
    **32 tracks**, not 24), the instrument-set relative pointer at `+0x30`, the drum-set relative pointer
    at `+0x34`, and the track pointer table at `+0x40` (one `u16` relative pointer per track).
14. **The track count really does exceed the voice count.** The measured distribution is 1..32 tracks:
    **14 of the 86 songs have more than 24 tracks**, 9 have exactly 24, 51 have 16 or more, and the
    maximum is **32**. A 32-track song cannot map one track to one of the 24 SPU voices, so dynamic
    allocation is not a detail of FF8's driver — it is forced by the format's own header. Total sequence
    bytes over the corpus are only **368,864 B (about 360 KiB)**; the volume is in the *samples*, which is
    the quantitative form of the user's "the sequences and instruments in total are about 13 megs".
15. **The PSF boot hook is at `0x800B0088`**: it calls sound init, loads the two shared collections and the
    song's own collection, then starts the sequence (`docs/61 §61.2`, read from the driver code). So **FF8's
    psflib is the full game executable**, not a small music driver — and FF7's psflib is *also* the FF7 game
    EXE (`docs/61 §61.6`, `docs/66 §9`). What differs is the architecture above the driver: FF7's music path
    is a sequence replayer whose instruments live in a shared bank, while FF8's sound system loads banks and
    allocates voices dynamically. Two consequences shape every later section: (a) **import is pure data
    parsing** — descriptor → sequence → instrument bank → drum kit → sample collections, with no emulation
    needed to read a song; (b) **playback must re-implement the sound system natively** — emulating the game
    EXE is not the product architecture (it cannot be seeked, edited, or traced per event), so the priority
    allocator, ADSR composition, pitch law and effects have to be modelled in `play/`.

**About the sequence corpus (final census, docs/63; 2026-10-17):**

16. **The whole set decodes with zero unknown opcodes and exact byte coverage.** The 86 image files are **83
    distinct music payloads** (the four Celebration files share one payload; they differ only in tags). Over
    the 83: **1,399 track streams**, **198,564 static events**, **262,946 track bytes** (only 394 bytes of
    trailing padding), **67,547 notes** (64,156 plain + 3,391 explicit-length), **17,153 ties**, **50,540
    rests**; per-image totals are 1,468 streams / 224,217 events / 86,719 notes. `0x83` is a real note (169
    events), not a tie. The 62-song length check closes to a **median 0.18%** against the PSF `length` tags,
    validating PPQN 48, the delta table, the tempo formula and the loop model together.
17. **The static effect census is small but non-empty, and it settles the user's auditory impressions:**
    vibrato **198 setups + 198 depths in 39 songs** (`B4`/`B5`; delay 48/rate 1/shape 6 dominates; **no
    VibratoOff anywhere**), slur **136 `CC` in 16 songs** (with **`CD` a no-op**, so the audible span runs
    `CC` → the next rest, covering **1,572 notes vs 629** by marker count — see §4.3), pitch slide **12 in 1
    song** (`208 Unrest`), tremolo **5+5 in 1** (`213 Intruders`), pan LFO **3+3 in 1** (`301 The Spy`),
    tuning **213 in 10**, portamento/noise/pitch-mod **0**; Expression **29,383 in all 83** (the dominant
    controller); `A1` program changes **465 in 60** + `FE 14` **889 in 56**; ADSR commands **182 in 25 songs** (e.g. 102's `B1=63` ×17, `AD=32` ×5); reverb
    **1,278 on / 6 off / 134 depth**; drum on (`FE 04`) **182 in 58**; loop **8,315 (4,158+4,157) in 66**;
    LoopBreak `FE 09` **2 in 1**; tempo `FE 00` **240 in 83**. The earlier "legato 79 events" are `D0`/`D1`
    **no-op** occurrences (39+40) — FF8 has **no legato command**. The user's rule applies unchanged: the
    rare effects exist as commands and handlers and **must be supported** by the output driver.
18. **The 13 MB claim is confirmed, quantitatively** (docs/62 §8.4): the distinct sample content across the
    whole set is **12.86 MiB (13.49 MB decimal)**; the nominal sum is 15.06 MiB because the four pairs of
    re-cuts and the four Celebration files duplicate payloads. Per song the sample section is
    0xA180..0x3FF80 bytes and every song's collection is uploaded to the **same SPU destination `0x2B000`**,
    overwriting the previous song; the peak sample end is `0x6AF80` = 83.5% of SPU RAM. So "samples are
    loaded dynamically" is precise: **per song, not per note**, with the two shared collections permanent.
19. **Alias tracks are FF8's static voice-layering mechanism.** **26 alias tracks across 11 songs**: a short
    setup track (`A1`/`FE 14`, `A3`, `AA`) then a backward `FE 06` jump into an earlier track's stream
    (`215 Wounded` 8, `307` 7, `406` 5, `116` 3, Celebration 3, `208`/`212a`/`212b` 1 each). The trace proves
    the doubling (215: 346 activations vs 177×17/9 ≈ 334 predicted). Four variant songs also contain
    **forward** intro-skip jumps (`207b` 24, `212b` 22, `318b` 18, `401` 2). This replaces FF7's
    `0xF4 OverlayVoiceOn` and changes the decoder's termination model, the player's track model, the encoder's
    layout and both conversions.

### 0.2 What remains uncertain

These are the items this plan **must not pretend to know**, and §9.5 tracks them. The **oracle** is not one
of them: PSF-SPU-Player plays the whole FF8 set with `driverType "AKAO_LATE"`, and the repository already
has the tooling to drive it (`tools/psf_mcp_client.py`, `tools/psf_trace.ps1`) plus a captured trace at
`scratch/ff8/trace-102.jsonl` for `102 Balamb Garden` — so every FF8 claim in this plan is checkable
against an independent implementation that already plays the format.

* **Nothing about the BGM allocator.** Fully decoded (`docs/64 §5`, §5.3): free lowest index; steal the voice
  with the smallest priority **strictly below `0x7FFF`** (first minimum wins, so ties break by lowest index);
  **voices owned by an active track are `0x7FFF` and are not stealable**, so when all 24 are active the
  allocation fails and the note is dropped; the priority of a released voice *is* its live `ENVX`, so the
  replayer uses its own rendered envelope level and there are no calibration constants. A reserved-voice track
  keeps a voice index equal to its track index. **The second player is now decoded too (U-20 closed,
  docs/64 §5.6):** its track array `0x80072F70` (pointer `0x80073C34`) seeds `+0xF4 = 12..23`, but its sync
  `0x800164D8` calls the *same* allocator `0x80015FE0` over the absolute table `0x80073CB0`, so `+0xF4` is a
  global voice index 0..23 for both players — no private numbering.
* **How much each song loads, and when.** **RESOLVED by the bank census** (`docs/62 §7-§8`): every song's
  collection is uploaded to the *same* SPU destination `0x2B000` and simply overwrites the previous song's
  area; only the two shared collections are permanent residents. The user's 13 MB observation is confirmed as
  a corpus total: **12.86 MiB of unique sample data** (13.49 MB decimal) across 83 distinct songs, with a
  nominal 15.06 MiB once the re-encodings are counted. Per song the resident set is its own collection
  (0xA180..0x3FF80 bytes) plus the two shared collections (164,160 B), peaking at `0x6AF80` = 83.5% of SPU RAM.
* **Absolute tick calibration — RESOLVED as a factor (Appendix E; docs/63 §63.8.2, docs/61 §61.7.1).** The
  file's intended timing is the **240-family** (`tickRate = tempo*240/65536` Hz, `BPM = tempo/218.453333`):
  round tempo values encode exactly, and the 62-song tag check gives 0.182% median error for 240 versus
  3.884% for 250. The **oracle** advances sequences at the **250-family** (908's 55 s trace: last key-off
  43.496 s; 240 predicts 45.18 s, 250 predicts 43.37 s; four cases match to 0.1-0.3% under oracle×250/240).
  **Product rule: pin the 240-family law; expose `PlayerOptions::ff8TickRateScale` for oracle-exact A/B.**
  **The hardware clock is now closed (docs/66 §13):** the driver programs RCnt2 itself — `SetRCnt(RCntCNT2,
  reload 0x44E8 = 17640, flags 0x1000)` at `0x80014CA0`, timer-2 `MODE 0x258` = PSCL /8, and the handler
  wraps at `0x44E8` — so `4,233,600 / 17,640 = 240.000 Hz` exactly, and 250 Hz is not even representable
  (16,934.4). The last 25/24 is **closed as an emulator-shell artifact** (docs/64 §7.5): the driver's own
  conversion is exact-240 (raw tempo added once per RCnt2 overflow, carry 0x10000, no scaling — measured
  68.0004 ticks/s = 62,258 counts/tick), while the shell runs 1.040–1.042 CPU slices per emitted audio
  sample (25/24), making the emulated CPU advance 25/24 per rendered second. Never rescale FF8 tempo by
  24/25; use the factor only when comparing oracle timestamps.
  Every tick→seconds, fade, loop and length conversion uses the pinned 240 law; the conversion constant is
  exposed so the oracle comparison is possible.
* **The complete opcode delta between V1_0 and V3_1.** **RESOLVED** (`docs/61 §61.6`, `docs/63 §63.4`):
  `0xA0`–`0xCF` identical, `0xD0`–`0xDF` documented with two no-op slots and the extension handlers,
  `0xE0` one flag command, `0xE1`–`0xFF` generic end, `0xFE` sub-ops tabulated. The only unresolved handler
  semantics are **`D2`/`D3`** (delayed/toggle pitch-mod variants; unused in retail) and the unused `FE`
  sub-ops; `FE 1C` is now known (a per-pitch-class transposition table, `docs/64 §6.3/§8.5`).
* **The direct-articulation playback path — RESOLVED, and the "threshold" question dissolved.** `A1`/`FE 0A`
  **always** resolve their operand as an **articulation id** (direct art, raw art envelope); the 16-slot
  instrument bank is selected by **`FE 14`**, not by `A1` (`docs/63 §63.4.3`, `docs/64 §4.3`). So 59 of 83
  songs name arts their bank does not reference (236 direct-only instances), and the importer must take
  `used_arts = region_arts ∪ drum_arts ∪ direct_arts`; a direct art becomes a one-region instrument. There is
  no operand-range threshold to find (U-19 resolved, U-22 closed as posed).
* **Whether the FF8 driver binary can be legally distributed with 8Cetra.** It cannot be bundled (D9: no
  copyrighted sample or driver data in the repository or binary). The output driver therefore never embeds it:
  an FF8 export is a data-only MiniPSF with `_lib=ff8.psflib`, and the user's own psflib supplies the driver
  (§6.4).

### 0.3 The five decisions this plan takes

Each is argued in the section named. They are stated here so the Lead and the user can reject one early
rather than after a phase of work.

| # | Decision | Why | Cost if wrong |
|---|---|---|---|
| **D-FF8-1** | **Native replayer, not emulation**, for FF8 playback. Extend `play::Player` with an allocator seam rather than adding an emulated driver path for normal use. | The project already has a complete SPU engine, byte-level editable model, and the emulation route was rejected for FF7 in `docs/03` D4 (an emulated driver cannot be seeked and yields no editable handle). **For FF8 this is even stronger than for FF7**: the psflib is the whole game EXE with the sound system in it and the boot hook at `0x800B0088` starts a song — emulating it would mean emulating the game's boot path, its BSS patching and its file loader, for a result that still cannot be edited or traced per event (§0.1 item 15). Emulation stays the **oracle** (PSF-SPU-Player + existing `emu/` rig), not the product path. **The allocator rule is decoded** (`docs/61 §61.5.1`, §5.3), and its priority is the live envelope level, which the replayer already renders. | Only the second player's 12-voice indexing remains; the BGM rule is fixed. |
| **D-FF8-2** | **A multisample region layer inside the bank**, not inside the sequence: `AkaoBank` gains per-instrument region lists `{keyLow, keyHigh, articulationId, per-region ADSR}`; `Instrument::samples` stays the user-facing assignment list. | The driver, not the sequence, picks the sample by key. Baking the choice into the sequence would (a) lose FF8's native high-note behaviour, (b) make an FF8 round-trip lossy, (c) contradict `docs/60 §5`'s standing instruction never to bake for FF8/FF9. | The bank structure changes shape; the instrument model already has a list so the UI survives. |
| **D-FF8-3** | **FF8's output PSF is assembled from a user-supplied FF8 driver image**, located and validated at export time; it is never committed, never bundled, and the app fails with a stated reason and a "where to get it" instruction when absent. | D9 (`docs/README.md`, decision D9) forbids copyrighted data in repo/binary/CI. Because an FF8 song is data-only, the export is a **valid data-only MiniPSF with `_lib=ff8.psflib`** — the app never needs to embed or copy the driver; the user's psflib is needed only to *play* the file, exactly as with the official `.minipsf` set. | Without a user psflib the exported file is still valid but will not play; the app says so and points at the `_lib` requirement rather than failing the export. |
| **D-FF8-4** | **FF7 → FF8 keeps all tracks as FF8 tracks, keeps programs 0..15 mapping into the 16-instrument bank, default one sample per instrument covering keys 0..127, ADSR from the FF7 articulation, and enables the real dynamic priority rule** (free-lowest-index, steal-quietest-envelope, drop-and-report). | The user's instruction verbatim (§7.1): "we're going to have to assign one sample per instrument by default... We'll leave the dynamic channeling on". | If the user later wants baked sample changes instead, the converter has a flag; the default stays "native multisample instrument, one region". |
| **D-FF8-5** | **FF8 → FF7 is a downgrade with a mandatory "channel priority off" switch**: a stable track→voice map (identity when ≤24 tracks; deterministic merge when >24), the selected articulation's ADSR applied per instrument, and multisample regions **collapsed by baking a `0xA1 ProgramChange` per note whose key leaves the chosen region's ±24-semitone reach** (this is the one place baking is correct, because FF7 is one sample per articulation). | The user's instruction verbatim (§7.2): "If we import an FF8 song into FF7, we must not use channel priority, it must be 'downgraded'. We can still adopt the ADSR used from all the samples, but the channels need to stick to the tracks." | A lossy but deterministic export, with the loss counted and reported, never silent. |

---

## 1. Current-state audit — what exists today, cited

The purpose of this section is to make every later claim about "adding FF8" checkable: if a mechanism is
said to exist, the file and line are here; if it is said to be missing, the absence is shown by describing
what is there instead.

### 1.1 Layering and the seams the FF8 work must use

`docs/03-architecture.md` §3.2 fixes the layering: `codec/` (formats), `chip/` (SPU), `play/` (sequencer +
voice state), `edit/` (edits and export), `psf/` (container), `connect/` (configuration/registry in
`core/include/akseq/config/`), `emu/` (reference machine), `ui/` (Qt shell), `tools/` (headless CLI).
The repository as built has these directories [V]:

```
core/include/akseq/{base,chip,codec/{akao,nes,snes},config,edit,emu,loc,midi,mml,play,psf,sf2,text,view}
core/src/       the matching implementation directories
tools/          psfinfo (the gate CLI), psf_trace.ps1, snes_sample_extract.py, package_dist.ps1, ...
ui/             the Qt shell (shell.cpp is the application controller)
tests/          one executable per concern, registered in tests/CMakeLists.txt
```

The FF8 work touches exactly four of these seams, and the plan keeps each change inside its own seam:

| Seam | FF8 addition | Existing analogue to copy |
|---|---|---|
| `codec/akao/` | version dispatch, V3_1 decoder, V3_1 encoder, V3_1 bank/sample-collection reader | V1_0 decoder/encoder (`akao_seq.cpp`, `akao_encode.cpp`), SNES `akao_snes_v3` decoder (a second-version dispatch already exists there) |
| `play/` | multisample bank region layer, per-note voice allocator | `AkaoBank` collection merge, `Player`'s overlay/alternate allocation |
| `edit/` | FF8 export path (bank builder as `ImageRewrite`), conversion rules | `exportSong()`, FF4/FF5/FF6/NES converters |
| `ui/` | driver mode selection, region display, voice-allocation view, ARAM meter | `runningDriver()`, Instruments/Samples panes, ARAM pane |

### 1.2 The driver registry: the row exists, the behaviour does not

`core/include/akseq/config/driver.h` is a portable, constexpr table of `MusicSystemDriver` records. It is
the single place the app learns "what can this music system do", and it already contains FF8:

* `AkaoVersion` enumerator `V3_1 = 6` with the comment "Final Fantasy 8" (`driver.h:101`), and the family
  predicate `akaoVersionFamily()` (`driver.h:122-142`) so a PlayStation value can never be compared as if it
  were a SNES one.
* `ChannelAllocation::LowestPriority` (`driver.h:156`) is FF8's/FF9's rule, documented in the user's words
  in the enum comment.
* `MusicSystemDriver` (`driver.h:181-274`) carries: `id`, `title` (a catalog key), `akaoVersion`, `status`,
  `allocation`, `DriverBudget{channels, aramBytes, maxTracks}`, `channelPriorityEffect`,
  `adsrReleaseAlternation`, `legatoMode`, `multisample`.
* The FF8 row (`driver.h:295-296`):

  ```
  {"ff8", "driver.title.ff8", AkaoVersion::V3_1, DriverStatus::Future,
   ChannelAllocation::LowestPriority, {24, 512u * 1024u, 24}, true, false, false, true}
  ```

  Reading the positional initialiser: `channelPriorityEffect=true`, `adsrReleaseAlternation=false`,
  `legatoMode=false`, `multisample=true`. FF9's row (`driver.h:298-299`) is identical but `V3_2` (FF8's row
  is the one this plan changes). **U-18 correction (2026-10-17, docs/64 closeout — two errors, not one):**
  (a) the comment's reason ("VERSION_3_0+ carries its note length, so there is no cut", `driver.h:232-239`)
  is wrong — FF8's plain notes **do** take the `delta-2` cut; (b) `legatoMode=false` itself is wrong —
  `D0`/`D1`/`CD` are no-ops, but **`FE 1A`/`FE 1B` are a real legato on/off** (set/clear `track+0x30` bit
  `0x40`, tested at `0x8001BCFC`; no retail sequence emits it, but the encoder can). **The FF8 row must
  become `legatoMode = true`**, the comment must name `FE 1A`/`1B` as the encoding, and
  `legatoClaimsAreHonest`'s rule ("the target format has a working legato command", not "version < 3.0")
  can then be satisfied honestly. The `FE 1A`/`1B` opcode mapping is added to §7.1.4 and §7.3.1.
* The honesty gates are compile-time: `legatoClaimsAreHonest` refuses legato below `V3_0`
  (`driver.h:563-570`), `multisampleClaimsAreHonest` refuses multisample below `V3_0`
  (`driver.h:584-591`), and `theRunningDriverNeedsBakedHighSamples()` (`driver.h:597-599`) is the flag the
  2A03 importer reads to decide whether to bake octave copies (`docs/60`).
* `kDefaultDriverId = "ff7"` (`driver.h:386`), `defaultDriver()` (`driver.h:429-435`), and five
  `static_assert`s that make an inconsistent row a build error (`driver.h:605-624`).

**What is missing for FF8 is not the declaration but every consumer of it.** The row says `Future`;
`runningDriver()` refuses anything that is not `Current` (`ui/shell.cpp:11454-11468`), so an FF8 song
would be reported with FF7's hardware and budget — the exact defect the FF4/FF5/FF6 rows were flipped to
`Current` to fix (`driver.h:329-381`, `tests/driver_registry.cpp:53-90`). And the flags the row sets are
read only by importers and by the UI; **nothing in the player honours `ChannelAllocation::LowestPriority`
or `multisample` at playback time.** `driver.h:57-68` states this outright: the priority mechanism "is
recorded here as a CAPABILITY of each driver and as a TODO, NOT as implemented behaviour."

### 1.3 The sequence model and the V1_0 codec

`core/include/akseq/codec/akao/akao_seq.h` is the decoded model shared by every consumer:

| Model piece | Lines | Contents |
|---|---|---|
| `Sequence` | 160-175 | offset + `vma` of `AKAO` in the image, `id`, `size`, `reverbType`, `trackBits`, BCD timestamp, `length`, `ppqn`, `SourceDriver driver`, `std::vector<Track>`, diagnostics, `noteCount` |
| `Track` | 132-146 | `offset` (sequence-relative), `events`, `endTick`, `reachedEnd`, `loops`, `voiceKind`, `loopPoint`/`loopEnd` (byte offsets, not ticks), `notesBeforeOctave` |
| `Event` | 90-113 | `offset`, `opcode` byte, `operandBytes`, **`raw[3]` operand bytes exactly as stored**, `Category`, `mnemonic`, `tick`, `deltaTime`, `duration`, `key`, `operand`, `signedOperand`, `target`, optional `VibratoShape` |
| `VibratoShape` | 69-88 | source-neutral pitch-mod envelope carried on an import's arm event |
| `SourceDriver` | 155-158 | `Akao` (opcode is an AKAO byte) vs `Nes` (opcode is a 2A03 byte) — the existing "imported model" marker |

The V1_0 layout constants are hard-coded: header 0x14, track bits at 0x10, pointer table at 0x14, 48 PPQN,
max 24 tracks (`akao_seq.h:33-40`); `findSequences()` scans for plausible headers (`:178`);
`decode()`/`decodeAt()` walk one sequence (`:181-185`). The opcode table and operand widths live in
`core/src/codec/akao/akao_seq.cpp`, and `opcodeInfo()` (`akao_seq.h:277-285`) exposes them so a converter
can be checked against the table that actually decodes (`docs/56`-era defect: thirteen wrong FF7 opcodes,
two wrong by operand width).

Correctness is by termination and coverage: `CoverageReport` (`akao_seq.h:247-261`) separates bytes the
model claims from bytes reachable through untaken branches; the repo's gate is **90/90 FF7 songs, 0 unknown
reachable opcodes** (`docs/README.md:7-12`).

`core/include/akseq/codec/akao/akao_encode.h` is the inverse: `encode()` from the model alone (`:141`),
`measure()` derives the unclaimed-byte ranges (`:147`), `encodePreservingSource()` copies those verbatim
(`:159`), `verifyEncode()` asserts byte equality (`:165`), `checkDerivable()` pins the bookkeeping
invariants (`:177`). `layoutImageLessSequence()` (`:139`) is how a model built by an importer (NES) gets
byte geometry. **This is the design a V3_1 encoder should mirror**, and it is already the reason FF7
round-trip editing is byte-exact.

**Version dispatch: absent in `codec/akao`.** There is no version parameter, no layout table, no
per-version opcode table; `docs/02-formats-psf-akao.md` §2.12 documented the need for it, and
`driver.h:54-55` repeats that FF8's data "is encoded in" `VERSION_3_1`. The SNES codec shows the pattern
the repo already uses for a second version: `akao_snes_v1/v3/v4/v5_*` are separate modules dispatched by a
probe (`codec/snes/akao_snes_import_driver.h`, `snes_import_driver.cpp`). FF8's dispatch is a third case
of the same pattern, inside one family (`codec/akao/`), so the module names should say the version:
`akao_seq_v1_0`, `akao_seq_v3_1`, or a `Version` parameter threaded through — §4.2 recommends the latter
with the existing `Sequence`/`Event` retained.

### 1.4 The instrument / sample model

Two layers already exist, and the split matters for FF8.

**`core/include/akseq/config/instrument_model.h` — the user-facing catalog.**

* `Instrument` (`:81-97`): `program`, `name`, `source`, GM patch/bank, `drumNote`, `kind`
  (Melodic/Drum), **`std::vector<int> samples`** (sample ids, in order), `observedDrumUse`. The header's own
  comment says FF8/FF9 need many-to-one and that is why the assignment is a list.
* `Sample` (`:64-79`): id (the bank's articulation index), name, source, GM patch/bank, drum note,
  and the reported `spuStart`, `spuLoop`, `unityKey`, `fineTuneCents`.
* `modelFromBank(articulationCount, names, 128)` (`:292-302`) builds one sample per articulation and one
  instrument per program with a one-to-one assignment — the FF4-7 assumption, [V] and exactly the default
  the FF7→FF8 conversion in §7.1 keeps.
* Name matching (`:219-251`), persistence manifest + `instruments.json` (`:278-290`), and
  `inferInstrumentKindFromName` (`:262-263`) are the mapping modal's machinery.

**`core/include/akseq/play/akao_bank.h` — the playable bank.**

* `AkaoArticulation` (`:49-70`): `spuStart`, `spuLoop` (absolute SPU byte addresses), composed ADSR
  register **plus** the eight raw ADSR fields, `unityKey`, `fineTuneCents`, `storedRateHz`. The eight raw
  fields exist because sequence events edit one field at a time (`akao_bank.h:53-57`).
* `AkaoSampleCollection` (`:125-141`): `spuDest`, image offset, size, sample bytes, articulation-record run
  offset, `startingArtId`, its own `articulations`.
* `AkaoBank` (`:143-240`): primary collection mirrored + `std::vector<AkaoSampleCollection> collections`
  merged into one `articulations` list indexed by **absolute articulation id**; `programMap` (program →
  articulation override), `programMapIsPerSong`, `find()` (structural discovery in a flattened image),
  `upload(Ram&)`, `pitchFor(key, articulation, outputRate)`.
* The FF7 rule `articulationForProgram = programMap ? map : program % articulationCount()`
  (`akao_bank.h:200-204`) — FF8's program→instrument indirection is different and per-version.
* The bank-build machinery already needed for an FF8 writer: `decodeBrr` (`:288`), `AdpcmStream` /
  `encodeSpuAdpcm` (`:292-312`), `decodeSpuAdpcm` (`:316`), `resamplePcm` (`:321`), the FF4 row/bank
  builders (`:326-377`), the per-driver import bank builders (`:450-533`), `BankSplice` +
  `replaceBankInImage` (`:567-575`), `basePitchTableFor` (`:583`).

So: **the playable bank is still one articulation per program lookup, and it has no key-range concept.**
The instrument catalog has a list of samples but no key ranges either. FF8 needs both, which is D-FF8-2.

### 1.5 The PSF container pipeline

`core/include/akseq/psf/psf_file.h` implements PSF1 completely:

| Function | Lines | What it does |
|---|---|---|
| `parse` / `parseFile` | 104-105 | header, reserved, CRC over compressed program, decompress, tags |
| `parseExe` | 108 | PS-X EXE header: PC, text VMA/size, SP, region |
| `serialize` + `WriteOptions` | 110-118 | re-emit; `preserveOriginalProgram` copies the original compressed bytes + CRC when unchanged (byte-identical re-emit, gate G1) |
| `rebuildTagSection` | 128 | rebuild `[TAG]` from `tags` (added after the FF5 export silently kept the host's tags) |
| `loadChain` | 137-138 | `_lib`/`_libN` depth-first, deepest first, max depth 10 |
| `parseTagSeconds` | 145 | `length`/`fade` parsing with "absent is not zero" |
| `flatten` | 158 | superimpose texts by VMA; PC/SP from the deepest library |
| `makeSelfContained` | 173-175 | merge chain into one program, drop `_lib*`, add `_selfcontained=1` |

The implementation is `core/src/psf/psf_file.cpp:456-499` for chain/flatten. `tools/psf_selfcontained.py`
is the external equivalent used by the FF4/FF5/FF6 exports.

**FF8 fits this unchanged.** Its `.minipsf` uses `_lib=ff8.psflib` and the overlay is superimposed at
`0x80100000` on a base loaded at `0x80010000`; its `.psf` is already one flattened program. The only new
requirement is that the *content* discovery (where the sequence, instrument set, drum set and sample
collections are inside the layered image) is V3_1-aware — §4.2/§4.3.

### 1.6 The import paths today, and where the driver identity is stamped

**FF7 (`ui/shell.cpp:9668-9734`, `MainWindow::openSong`)**: `loadChain` → `flatten` →
`akseq::codec::akao::decode(image, loadVma)` → `seq_ = decode(...)`, `flattened_ = image` →
`playback_.load(...)` reads `length`/`fade` tags → `Player`. A bank is located **later**, by
`playback_.load` / `ui/playback.cpp:804-812` (`AkaoBank::find(image_)`) or an override. There is **no
driver-version probe**: `decode()` is the V1_0 decoder and any other version's bytes either fail to parse
or, worse, parse into plausible nonsense. This is where FF8's dispatch check goes.

Other paths, for comparison:

| Source | Entry | Driver stamping | Bank |
|---|---|---|---|
| FF4 `.spc`/ROM | `ui/shell.cpp` SNES routes | `driverId_ = "ff4"` (set by the ROM path, `driver.h:334-336`) | `buildFf4BankForImport` |
| FF5/FF6 ROM | `ui/shell.cpp:7737-7950`, `openRom` probes | `driverId_ = importDriver->id` (`:7324`), `"ff5"`/`"ff6"` | `akaoSnesBankForImport` / `buildSnesAutoBankForImport` |
| FF1/2/3 NES | `ui/shell.cpp:8031-8267` | `driverId_ = nesGameId(probe.game)` (`:8031`, `:8267`) | synthesized bank (`nes_bank.cpp`), converter `nes_to_akao.cpp` |
| FF7 minipsf | `openSong` | **none** — `driverId_` stays `"ff7"` (default `shell.h:1051`) | `AkaoBank::find` at play time |
| Folder preview | `ui/shell.cpp:6517-6561` | none | `AkaoBank::find` on the flattened image, else the shared FF7 bank |

The asymmetry is the gap: SNES/NES imports *set* their driver id and then **convert** into an FF7-targeted
model; FF7 opens a native model. FF8 must be a third kind: **native model, native bank, native playback**,
selected by probing the file, with `driverId_ = "ff8"` and a bank built from the file itself
(per-song collections + the shared psflib collections).

The NES/SF2 importers already branch on the output driver's capability flags — e.g.
`ui/shell.cpp:6444-6447` and `:8250-8253` set `targetOptions.multisample = runningDriver().multisample`
and skip the octave-copy baking — which is why flipping FF8 to `Current` is a *behavioural* change to those
importers, not just a label. The 2A03 codec also has a compile-time guard (`nes_to_akao.h`/`nes_hub`) that
makes a false multisample claim a build error (`docs/60`).

### 1.7 The playback engine: cues, per-track state, and the two existing multi-voice mechanisms

`core/include/akseq/play/player.h` (1,218 lines) is the engine. The parts an FF8 replayer must extend or
respect:

| Mechanism | Lines | Today's semantics |
|---|---|---|
| `PlayerOptions` | 56-115 | sample rate, default BPM, gain, reverb wet, **`image`** (needed for `0xEC` drum kits), `bank`, `honourSequenceAdsr`, `loop`, playback/fade window, `disableOverlay`, `directArticulation` |
| Cue timeline | private `std::vector<Cue> cues_`, `Cue` at 802-819, `CueKind` order at 720-800 | Events are expanded into (frame, track, kind) cues; the enum order is the within-frame application order and several ordering bugs are documented there (NoteOff before NoteOn; Volume/Pan before NoteOn; OverlayOff before OverlayOn) |
| Voice selection | `voiceOfTrack_` 923, `voiceIsFree()` 870 | **`voiceOfTrack_[i] == i` for the primary**, with on-demand claiming (`primaryAssigned_` 953-981) added to reproduce a measured PSF-SPU-Player arrangement |
| `0xF4` overlay layer | 924-981, `overlayVoiceOfTrack_`, `overlayProgramOfTrack_`, `overlayOnOfTrack_`, `overlayBalanceOfTrack_` | A track may sound a second articulation on a second voice, allocated from the free pool when armed, permanent per track while on |
| `0xF8` alternate voice | 982-991, `alternateVoiceOfTrack_`, `nextNoteUseAlternateOfTrack_`, `alternateReleaseOfTrack_` | Successive notes alternate between two voices so a release can ring out (Tifa's Theme) |
| Program resolution | `resolveProgram` 868, `programOfTrack_` 907, `declaredProgram_` 911 | `AkaoBank::articulationForProgram`, with the One-Winged-Angel choir override |
| ADSR | `adsrOfTrack_` 915, `fieldsFromRegister` (`akao_bank.h:83`) | Seeded from the articulation on program change, then edited field by field by `0xAD..0xB2`, recomposed at note-on |
| Drum kits | 850-863 `DrumRecord`/`DrumKit`, mirroring FF7's twelve 5-byte records reached by `0xEC` | The kit lives in the overlay, not the bank |
| Modulation | 1032-1100 | Per-track vibrato/tremolo/pan-LFO/slide/tuning; **measured laws** for rate (`vibratoRateHzForCode`, `lfoRateHzForCode`, 148-158) and note-restarted delay |
| Reverb | 1101-1184 | Sequence-header preset; per-track `0xC2`/`0xC3` becomes the voice EON bit; wet bus rendered per chunk |
| Published state | 259-333, 1144-1158 | `soundingVoices()`, `voiceLevel()`, `voicePitch()`, `voiceVolume()`, `primaryVoiceOf(track)`, `overlayVoiceOf(track)`, `alternateVoiceOf(track)`, `programOfTrack(track)`, per-track gain/pan/reverb-send |
| Debug traces | 334-475 | Cue ring and modulation ring (docs/47 `akseq_cue_log` / `akseq_mod_log`) |

**The consequence for FF8.** The class is built around "a track owns a (small, fixed) set of voices"
(`voiceOfTrack_`, `overlayVoiceOfTrack_`, `alternateVoiceOfTrack_`, `voiceBasePitch_` per track, etc.). FF8
needs "a note owns a voice chosen at note-on". The cue/trace/publish machinery is still the right shape, but
the per-track voice state has to become per-voice state plus a track→current-voice mapping (§5.2). This is
the single largest engine change in the plan, and it should be made as an **allocator seam** with the FF7
policy preserved as one implementation (`OneToOne`/`OneToOneWithReleaseAlternation`) so FF7's gates keep
passing byte-for-byte.

### 1.8 The export paths

| Output | Entry | Notes |
|---|---|---|
| PSF (surgical patch) | `edit::exportSong` (`song_edit.h:399-405`) | Re-encode the sequence, patch into the song's own overlay, preserve unclaimed bytes via `measure()`, recompress + CRC. `ImageRewrite` (`:360-371`) is the hook that replaces a bank and forces a self-contained container. `ExportTagOverrides` (`:386-397`) fixes the "imported song inherits the host's title/length/fade" defect. |
| PSF (self-contained) | `psf::makeSelfContained` (`psf_file.h:173-175`), `tools/psf_selfcontained.py` | Merge chain into one program, drop `_lib*` |
| WAV | `play::renderPcm` + `writeWav` (`player.h:1210-1216`) | offline render of the native player |
| MIDI | `midi::exportMidi` (`midi_io.h:26-30`) | 1:1 tracks for channels, program change + CC0 bank, notes/tempo/volume/pan |
| SF2 | `sf2::exportSf2` (`sf2_export.h:20-23`) | decodes ADPCM articulations to PCM, builds shdr/inst/preset from the instrument model |
| MML | `akseq::mml` (view/edit text view of the model) | not an export target in the UI's Export dialog, but a model serialisation with round-trip tests (`tests/mml_roundtrip.cpp`) |

The Export dialog's three formats are PSF, MIDI/SF2 and WAV (`ui/export_dialog.h:9-17`). There is **no
driver-target selection in the export path today**: a PSF export writes the source song's own driver
(FF7, or the FF7 host container for an import). FF8's output driver therefore needs a new decision point:
*which driver to write*, which is the render/export matrix in §6.5.

### 1.9 Where driver-version dispatch exists today, and where it does not

| Layer | Dispatch present? | Evidence |
|---|---|---|
| Driver registry | yes (data) | `driver.h:94-110`, `akaoVersionFamily()` 122-142 |
| SNES codec | yes (per-game V1/V3/V4/V5 modules, probed) | `codec/snes/akao_snes_import_driver.*`, `snes_import_driver.cpp` |
| NES codec | yes (per-game FF1/FF2/FF3 modules) | `codec/nes/nes_ff1/ff2/ff3.*`, `nes_hub.*` |
| PS1 AKAO codec | **no** — V1_0 only | `akao_seq.h:33-40`; `decode`/`decodeAt` take no version |
| Bank reader | **no** — V1_0/1_1 record layout only | `akao_bank.cpp` `find()`; `akao_bank.h:7-31` documents the V1_0 layout |
| Player | **no** — cue semantics switch on raw V1_0 opcodes | `player.h:720-800`, `apply()` in `player.cpp` |
| MML | **no** — V1_0 opcode widths only (by design, `mml.h:29-31`) | `mml.cpp` |
| UI | **yes, by driver id** | `runningDriver()` `shell.cpp:11454`, `driverById(driverId_)`, the `multisample` flag reads |

So the FF8 work is **not** "add another game id". It is:
1. add version dispatch to the PS1 codec and bank reader;
2. add the V3_1 encodings;
3. add the FF8 playback semantics behind a policy seam;
4. add a target-driver choice to the export path;
5. flip the registry status and let the existing capability-driven UI follow.

### 1.10 Tests and gates that already constrain the work

The suite is `tests/CMakeLists.txt`; `ctest -N` is the list (the README's count is a snapshot, not a
contract). What matters for FF8:

| Test / gate | What it pins | Why FF8 must not break it |
|---|---|---|
| `gate_g2_akao_roundtrip` | decode → encode → byte-identical, all 90 FF7 songs | The V3_1 encoder must get the same discipline, and the V1_0 path must not regress |
| `gate_decoder_coverage` | 0 unmodelled / 0 unknown reachable opcodes, 90/90 | A version dispatch must not loosen the V1_0 coverage |
| `gate_psf_robustness`, `robustness_psf_container` | malformed PSFs fail with structured codes | FF8 adds a new "wrong version" failure class that must be structured, not a crash |
| `driver_registry` | registry facts: ids, statuses, budgets, capability honesty | FF8's flip to `Current` changes `currentCount`; the test must be updated in the same change |
| `akao_bank_collections` | FF7 two-collection discovery, upload, OWA choir override | The bank changes for FF8 must keep this green |
| `overlay_voice`, `alternate_voice`, `cue_trace`, `modulation`, `vibrato_*`, `lfo_forms` | FF7's multi-voice and LFO semantics | The allocator seam must not disturb them |
| `playback_window`, `pause_resume`, `tempo_map`, `timeline_expand`, `loop_alignment` | transport, seek, loop, tempo | Per-note voice allocation must not break seek state replay |
| `ff4_import`, `ff5_*`, `ff6_*`, `nes_*`, `snes_*`, `test_midi_sf2`, `mml_roundtrip`, `instrument_model`, `volume_lane`, `loop_regions`, `song_layout`, `test_midi_sf2` | the existing sources, conversions and views | Every one of them reads `runningDriver()`/`defaultDriver()`/opcode tables; a capability change ripples |
| `tools/psfinfo` `--verify/--decode/--coverage-gate/--digest` | container + decode gates, digest per song | The FF8 corpus needs its own digest and census gates (§4.9) |

The FF8 work adds gates rather than relaxing these: a V3_1 decode census, a V3_1 round-trip gate on the
FF8 corpus, a bank/region round-trip, an audio A/B against PSF-SPU-Player, and a conversion gate per
conversion rule (§8).

---

## 2. Gap analysis — FF7's model vs what FF8 needs

Each gap is stated as **what exists**, **what FF8 needs**, **the smallest change that closes it**, and **the
thing that breaks if the gap is ignored**. The gaps are ordered by how much code they move.

### 2.1 Gap A — a track is a hardware channel; in FF8 it is not (D2)

**Exists.** The player's primary voice is the track index (`player.h:923`, `voiceOfTrack_[i] == i`), with
on-demand claiming so the first track to key gets the first free voice (`primaryAssigned_`,
`player.h:953-981`). This was added to match a measured PSF-SPU-Player arrangement, so it is already a
*small* deviation from strict one-to-one — but it is still a **stable per-track binding**. Two further
multi-voice mechanisms exist and are also per-track and permanent: `0xF4` overlay (`player.h:924-981`) and
`0xF8` alternate (`player.h:982-991`).

**FF8 needs.** The user's description: *"The output driver uses dynamic channel priority allocation (ie:
notes on a track don't necessarily stay on the same hardware channel). And any output channel can be used
between 1 and 24."* So allocation is decided **per note**: a track's notes may land on different voices
over time, up to 24 voices total, and (per the registry) the rule is lowest-priority-first
(`driver.h:144-157`, `:295`). A track can therefore be sounding on several voices at once (a held note's
release tail plus its next note), and two tracks can alternate on the same voice.

**And this is forced by the format, not by taste.** The V3_1 header's `u32` track mask allows up to 32
tracks, and the measured corpus uses that: **14 of the 86 songs have more than 24 tracks, the maximum is
32**, 9 have exactly 24 and 51 have 16 or more (§0.1 item 14; `scratch/ff8/lead/descriptors.json`). Across
the whole corpus there are **1,468 track streams against 24 SPU voices**, and every song must fit inside the
same 24 at any instant. For the >24-track songs there is no one-to-one map at all — a replayer that assumes
one cannot even be written. The oracle trace for `102 Balamb Garden` (a 26-track song) corroborates the
shape: over 12 seconds the driver keys **13 distinct voices** and never has more than 13 sounding at once
(`scratch/ff8/trace-102.jsonl`, `docs/61 §61.5`). docs/63's per-track note census settles the residual
question — how many of a >24-track song's tracks actually sound — but the allocation seam is required either
way.

**Smallest change.** An allocator seam in the player:

```
struct VoiceRequest { track, program, articulation, key, priority, isReleaseRetrigger };
using VoiceAllocator = Voice (*)(VoicePool&, const VoiceRequest&);
```

with the FF7 policy (`OneToOne` / `OneToOneWithReleaseAlternation`) as the existing implementation and
`LowestPriority` as a new one. The per-track `voiceBasePitch_`/`voiceBaseLeft_`/`voiceBaseRight_` state
(`player.h:1113-1123`) must move to per-voice state keyed by the *note*, because a track's two notes can be
on two voices with different pitches; the cue's `voice` field (`CueRecord::voice`, `player.h:361`) already
exists to identify which voice a cue landed on, so the trace needs no change.

**What breaks if ignored.** FF8 songs will cut release tails exactly where the hardware lets them ring
(clearly audible on strings/pads), the 24-voice budget will be under-used on dense songs, and the voice
allocation view (§5.7) will show a stable map where the hardware has none. More importantly, an FF7 song
played through the FF8 driver and an FF8 song played back natively would use two different allocation
policies, so an A/B between them would be meaningless.

### 2.2 Gap B — program change vs per-song instrument bank (D3), and TWO program paths

**Exists.** FF7: `ProgramChange 0xA1` selects an articulation by `programMap` or `program % count`
(`akao_bank.h:200-204`); one shared bank in the psflib for the whole game.

**FF8 needs — and the program model has two paths, not one (`docs/63 §63.4.3`, `docs/64 §4.3`):**

* **`A1` / `FE 0A` resolve their operand as an ARTICULATION ID**, not a bank slot. They index the 128-entry
  articulation RAM table directly, bypassing the instrument bank; the voice then uses the art's raw envelope,
  tuning and sample. `A1` occurs 465 times in 60 songs; `FE 0A` never occurs.
* **`FE 14 ProgramChangeKeySplit` selects the 16-slot instrument bank**: operand → slot → key-split region
  list → articulation for the note's key. 889 events in 56 songs. **This is FF8's instrument selection.**
* Consequence for the importer: the per-song bank is a **16-slot melodic set plus one optional drum kit**
  (1..11 slots used in practice; 6 of 83 songs have no instrument set at all), the program map is keyed by
  `FE 14`'s operand, and the sample set is the union of bank regions, drum records and direct `A1` arts
  (`docs/62 §9.6`). **The hard number is 16**, against FF7's 128-articulation bank — the single most important
  constraint on every conversion rule in §7.

**Smallest change.** `AkaoBank` gains an `InstrumentSet` list
`{program 0..15, vector<Region>, isDrum}` plus a `directArticulations` map for `A1`-selected arts (materialized
as one-region instruments). `AkaoBank::articulationForProgram` becomes version-aware: V1_0 answers
`program % count`; V3_1 answers `instrumentSets[songSet].instruments[slot].regionFor(key).articulation` for
`FE 14`, or the direct art for `A1`. The per-song set and its pointer are decoded from the overlay image the
sequence came from, so `PlayerOptions::image` (already passed for `0xEC`, `player.h:64-67`) is the same input
the FF8 bank builder needs.

**What breaks if ignored.** Every FF8 song plays the wrong samples, and an `A1`-only import (106, 901, and 59
songs' worth of direct arts) loses an entire collection. The UI's instrument list would show a global catalog
that does not exist in FF8, and a converter would map FF7 programs to the wrong FF8 path.

### 2.3 Gap C — one sample per instrument vs multisample key regions (D1) — the central gap

**Exists.** An articulation is one sample with one `unityKey` and one fine tune. A note above `unityKey+24`
cannot be played by that sample at all, because the PSX pitch register is 4x unity (hardware and this
project's `AkaoBank::pitchFor` both clip) — the mechanism and its consequence are documented at
`driver.h:245-273`. A one-sample driver therefore has to bake **higher-rooted copies** into the sequence:
the NES import puts octave copies in spare program slots and emits a `0xA1 ProgramChange` before a high
note (`docs/60`); the converter counts `highNotesLeftToMultisample` for what it could not reach.

**FF8 needs.** A **multisample instrument**: key ranges, each region selecting its own articulation and
supplying part of the envelope. The measured bank is **16 instruments, each a run of 8-byte key-split
regions** `[artID, keyLow, keyHigh, attackRate, sustainRate, sustainMode, releaseRate, volume]`, terminated
by an 8-zero-byte record (§0.1 item 12; the layout is confirmed from the driver code, not only the probe).

**Smallest change.** The region layer of D-FF8-2:

```cpp
struct SampleRegion {
  int keyLow = 0, keyHigh = 127;            // inclusive
  std::size_t articulation = 0;             // FF8 artID (0..127), resolved against the bank
  std::uint8_t attackRate = 0;              // region overrides, composed over the articulation's base
  std::uint8_t sustainRate = 0;
  std::uint8_t sustainMode = 0;             // selects one of three sustain modes (ADSR2 bits 14-15)
  std::uint8_t releaseRate = 0;
  std::uint8_t volume = 0;                  // the region's own volume byte
};
struct InstrumentSetEntry {
  int program = 0;                          // 0..15 for FF8
  InstrumentKind kind = Melodic;            // melodic slots vs the song's one drum kit
  std::vector<SampleRegion> regions;        // sorted by keyLow
};
```

and `AkaoBank` gains `std::vector<InstrumentSetEntry> instrumentSets` plus a `regionForProgram(program,
key)` lookup, used by the player at note-on **instead of** `articulationForProgram` when the bank is V3_1.
The region is not a replacement envelope: it overrides fields on the articulation's base (the exact
composition formula is in §2.4).

**What breaks if ignored.** Every FF8 instrument whose samples are split by register (strings, pianos,
choirs, guitars) plays one of two ways: either the wrong octave's sample (audible as timbre jumps at region
boundaries) or the baked-high-note workaround, which contradicts `docs/60 §5` and the user's instruction
that FF8 is multisample. It also makes the FF7→FF8 conversion wrong: its whole point is *not* baking.

### 2.4 Gap D — ADSR: per-instrument (FF7) vs per-region (FF8), same SPU hardware encoding

**Exists.** `AkaoArticulation` stores the eight AKAO ADSR bytes, composed to the SPU register by
`adsrFromFields` (`akao_bank.h:49-84`); the sequence edits one field at a time (`0xAD..0xB2`, `0xB7`,
`0xBB`, `0xBF`), and the player keeps per-track fields so an edit applies to the current note
(`player.h:915-920`). This is already the PSX ADSR1/ADSR2 encoding with attack/decay/sustain/release
**rates** in hardware units — not semantic seconds. `docs/46` establishes the cross-console conversion
arithmetic for SNES GAIN/ADSR ↔ PSX ADSR.

**FF8 needs.** The envelope is a **stateful seed + region override** model, exactly as the driver composes
it (`docs/62 §9.3`):

```
; at program change: ADSR1 = art.ADSR1, ADSR2 = art.ADSR2 (track state)
; at each voice setup (flags = track+0x30):
if (!(flags & 0x100))  ADSR1 = (ADSR1 & 0x80FF) | (region.attackRate << 8)
if (!(flags & 0x800))  ADSR2 = (ADSR2 & 0x201F) | (region.sustainRate << 6)
sustainMode 3/5/7 -> OR 0x4000/0x8000/0xC000 into bits 14-15
if (!(flags & 0x1000)) ADSR2 = (ADSR2 & 0xFFE0) | (region.releaseRate & 0x1F)
ADSR2 |= (art.ADSR2 & 0x20)        // per note, the art contributes only bit 5
```

So "region ADSR" is *not* an independent envelope, and it is not a per-note recomputation either: the
articulation's `ADSR1`/`ADSR2` are **seeds copied once per program change into track state**, the region
edits that state, and three gates (`0x100`/`0x800`/`0x1000`, set by sequence opcodes) let the track's
current value win. The full transcription is in §4.4 and §5.5; the model consequence is that the existing
per-track `adsrOfTrack_` is the right carrier, extended to hold the two raw art halves.

**Smallest change.** Carry the four override fields (+ the region volume) in `SampleRegion` (D-FF8-2),
compose the registers with the formula above at note-on when the bank is V3_1, and let a sequence ADSR
event then edit the composed register from there — the same order the FF7 path already uses (bank seeds
`adsrOfTrack_`, the sequence edits fields, `player.h:915-920`). FF7/4/5/6 continue to seed from the
articulation alone.

**What breaks if ignored.** High and low notes of a split instrument would share an envelope taken from one
of them, so a piano's upper register would decay like its lower one, and the region's own attack would be
lost. This is one of the user's explicit requirements: *"We can still adopt the ADSR used from all the
samples."*

### 2.5 Gap E — the effect vocabulary is version-shaped, and FF8's is not yet enumerated

**Exists.** The V1_0 opcode table (`docs/02 §2.16`) covers notes/ties/rests, program, volume/expression/pan
with fades, ADSR field edits, pitch slide, transpose/tuning, vibrato/tremolo/pan-LFO, reverb on/off/depth,
noise, pitch-mod, loops/jumps, tempo/meter, drum on/off, overlay/alternate voice, reserved voices. The
player implements nearly all of it, with measured LFO laws (`player.h:137-158`, `docs/32`). The effect-lane
model (`edit/effect_lanes.h:35-67`) exposes Volume, Pan, VibratoDepth, TremoloDepth, ReverbDepth, PanLfo,
Velocity (editor extension), SampleOffset, Slur, Legato, PitchWheel — and `expandVelocityForPlayback`
(`:208-209`) is the established precedent for a **render-only** model extension that must never be exported.

**FF8 needs.** The V3_1 opcode table: which V1_0 opcodes remain, which changed, which are new. The census has
now answered this at the level the plan needs:

* **`0xA0`–`0xCF` are FF7's table unchanged** — same opcodes, same operands, same order. That is the user's
  "FF8 is the accumulation of all the drivers that came before it" measured: the common control surface is
  inherited.
* **`0xD0`–`0xDF`** is documented handler-by-handler (`docs/63 §63.4.2`, `docs/64 §6`): `D0`/`D1` and `CD` are
  **literal no-op slots**, `D2`/`D3` are delayed/toggle pitch-mod variants (unused; semantics unverified),
  `D4..D7` are the pitch side-chain / pitch-to-volume flags, `D8/D9` tuning, `DA/DB` portamento on/off,
  `DC` fixed-duration, `DD/DE/DF` the vibrato/tremolo/pan-LFO **depth fades** (length + target), and `E0` a
  flag-set command; `0xE1`–`0xFF` dispatch to the generic end. The **`0xFE` space** carries the global
  commands: `FE 00` tempo, `FE 01` tempo fade, `FE 02/03` reverb depth/fade, `FE 04/05` drum on/off, `FE 06/07`
  jumps, `FE 08/09` loop branch/break, `FE 0A` program-change-no-attack, `FE 10/11` alloc/free reserved
  voices, `FE 12` volume fade, **`FE 14` instrument-bank program change**, `FE 15/16` meter/measure,
  `FE 19` per-note expression fade, **`FE 1C` per-pitch-class transposition table**, `FE 1D/1E` use/no-use
  reserved voices. All of them are now named (docs/64 §6; `FE 1A/1B` = legato on/off, `FE 0B` = SE trigger,
  `FE 0E/0F` = secondary volume, `FE 17/18` = pan offset; none is emitted by a retail sequence), so nothing in
  the opcode space is left opaque for the decoder.
* **The static effect census** (final, docs/63 §63.5, distinct 83 payloads): vibrato **198 setups + 198 depths
  in 39 songs**, slur **136 `CC` in 16 songs** (span = `CC`..next rest, 1,572 notes; `CD` no-op), pitch slide
  **12 / 1** (`208 Unrest`), tremolo **5+5 / 1** (`213 Intruders`), pan LFO **3+3 / 1** (`301 The Spy`),
  tuning **213 / 10**, portamento/noise/pitch-mod **0**; Expression **29,383 / 83** (dominant); `A1` **465 /
  60** + `FE 14` **889 / 56**; ADSR **182 / 25** (with operand values, e.g. 102's `B1=63` ×17); reverb **1,278 on / 6 off / 134 depth**; LoopStart/Until
  **4,158 / 4,157 in 66**; LoopBreak **2 / 1**; drum on (`FE 04`) **182 / 58**; tempo **240 / 83**; jumps
  **1,253 / 70**. The "legato 79" are `D0`/`D1` no-ops, so FF8 has **no legato command**. The user's hearing
  is confirmed *and* corrected — slur is common (16 songs, not 1), vibrato is common, the exotic three are
  each one song — while the driver still has handlers for everything, which is why **all effects must be
  supported** by the output driver.
* Every V3_1 opcode gets an `opcodeInfo()`-style row (opcode, operand width, mnemonic, category) exactly as
  V1_0 has (`akao_seq.h:277-285`), so the encoder and any converter can be checked against the table that
  decodes.
* Every V3_1 opcode is classified into one of: **existing lane** (maps to an `EffectKind`), **existing
  command** (maps to a `CueKind`), **new concept needing a lane/command**, or **opaque preserve-verbatim**.
  The last class is not a failure: the V1_0 encoder already handles unmodelled bytes by declared overlay.

**What breaks if ignored.** A V3_1 decoder that guesses an opcode width desyncs the whole track while still
"decoding", which is the failure `docs/02 §2.15` calls the primary detector. So no FF8 decoder ships before
the widths are settled and the census reaches **zero unknown reachable opcodes**.

### 2.6 Gap F — loop and control-flow model

**Exists.** V1_0: `0xC8` LoopStart / `0xC9` LoopUntil with 4-deep nesting (`kLoopStackDepth`,
`akao_seq.h:120`), `0xF0` LoopBranch / `0xF1` LoopBreak counted, `0xEE` Jump, `0xEF` conditional jump,
`0xA0` End; the decoder's walk follows one arm (coverage report, `akao_seq.h:231-261`), the player unrolls
the loop into `ExpandedTimeline` (`player.h:535-541`), and `edit::loopRegions` exposes the regions.

**FF8 needs.** The same concepts, but the encodings move to the `FE` space (`FE 06/07` jumps, `FE 08/09`
loop branch/break) and the *track count* rises to 32 (measured), while the corpus has **1,468 track streams
for 24 voices**. And the control flow has a shape V1_0 does not: **alias tracks** (§2.6a) that jump backward
into another track's stream; the decoder's V1_0 termination rule ("returning to an already-decoded address is
the song's infinite loop") is exactly wrong for those, because that jump is not a loop — the aliased track has
its own state and continues independently.

**Smallest change.** The `Sequence`/`Track` loop fields are version-neutral and stay; the decoder fills them
with V3_1's opcodes; the encoder emits V3_1's. The expanded-timeline walk stays opcode-driven through
`Category::Loop/Jump`, but the **termination rule must be "seen this address earlier in THIS track's walk",
not "seen this address at all"** — a one-line distinction that decides whether alias songs decode or
mysteriously stop. `Track` gains alias metadata (§4.3/§5.2) so the player and the UI can say which tracks
share a stream.

**What breaks if ignored.** Loop points are byte offsets used by export and by seek; a mismatch yields a
nonsense loop that plays plausible audio for a while, exactly the class of bug `docs/11` records. Alias tracks
misread as loops truncate a song's second layer to silence while still "decoding".

### 2.6a Gap F2 — alias tracks: FF8's static voice layering (new; no FF7 analogue)

**Exists.** FF7's voice layering is a sequence effect: `0xF4 OverlayVoiceOn` makes one track sound on two
voices with two articulations, and it is implemented (`player.h:924-981`, docs/21). There is no concept of two
tracks reading one byte stream.

**FF8 needs.** **Alias tracks**: **26 alias tracks across 11 songs**, each a short setup (`A1`/`FE 14`, `A3`,
`AA`) followed by a **backward `FE 06` jump into an earlier track's stream** and re-execution as a second,
independently voiced part (`215 Wounded` 8, `307` 7, `406` 5, `116` 3, Celebration 3, `208`/`212a`/`212b` 1
each), plus **forward intro-skip jumps** in four variants (`207b` 24, `212b` 22, `318b` 18, `401` 2) that
leave the intro bytes as dead code. This is FF8's layering mechanism in place of `0xF4`: it costs nothing in
the file (the stream is shared) and gives the alias its own track state. The trace proves the doubling (215:
346 activations vs 177×17/9 ≈ 334 predicted).

**Smallest change.**

* **Model**: `Track` gains `std::uint32_t sharedStreamOf;` (0 = its own stream, else the track index whose
  stream it re-executes) and the event walk is per track as today — only the *address range* is shared. A
  second field records the jump point, because an alias may start mid-stream.
* **Termination**: per-track visited-address set (above).
* **Player**: nothing special — a track is a track; the alias has its own program, pan, volume and note
  stream, so the existing per-track state and the new per-note allocator handle it. The only cost is more
  simultaneous notes, which is exactly what the 24-voice allocator exists for.
* **Encoder**: preserve for FF8-native round trips (the raw `FE 06` operand + original offsets); for
  image-less/converted songs either duplicate the stream (simple, self-contained, larger) or emit a shared
  stream + backward jump (compact, needs the encoder to lay out shared ranges). Default: duplicate, with the
  alias emission as an optimisation gated by a test.
* **UI**: the arrangement/piano roll shows the alias track with its own row (it has its own pan/program); a
  small "aliases track N" marker in the row label is enough. The user's mental model of "channel priority
  means notes do not stay on a channel" already covers this.

**What breaks if ignored.** 11 songs lose a whole layer, and the loss is audible as thin arrangements (Wounded,
the Don't Be Afraid variants, The Castle). It is also the mechanism the FF7→FF8 conversion should *use* for
FF7's `0xF4` overlay and for >24-track sources (§7.1), so not modelling it costs both directions.

### 2.7 Gap G — timing and tempo

**Exists.** V1_0: PPQN 48, note duration implicit in the note byte's delta index (`0x00..0x82` carries
pitch class and an eleven-entry delta table), with a `delta-2` cut unless slur/legato, and tempo as a
16-bit period via `0xE8` (`song_edit.h:144-172`). The player integrates a full tempo map, because 16 of 90
FF7 songs change tempo mid-song (`player.h:523-544`).

**FF8 needs — and the note-length question is now resolved, with a correction to the registry's stated
reason.** The Lead read FF8's note handler (base image, note path `0x8001BAA8`, evidence in docs/64/driver
notes). The driver:

* computes a plain note's duration from the **exact FF7 eleven-entry delta table** (FF8's copy at
  `0x800517D8`, byte-identical to FF7's) and stores it at `track+0x62`;
* then decides the *sounding* length at `0x8001BCB8`: if the next event class is a **tie** (`0x84..0x8E`), the
  sounding length is the full duration; else if `track+0x9A & 5` (the **slur/legato flag word**, the same one
  FF7 uses), the sounding length is the full duration; else **`duration -= 2`**. So **the `delta-2` cut is
  real in FF8** and applies to the 64,156 plain notes;
* `0xCC SlurOn` sets the slur latch; **`0xCD` (FF7's SlurOff) is a literal `jr $ra` no-op**, and the latch is
  cleared by the **lookahead scanner when it finds a rest** (`0x8001B23C`, `&0xFFFA`) — so an FF8 slur is a
  per-note join latch, and a span of slurred notes is written as `CC` before each joined note, not as a
  `CC..CD` bracket. `0xDA`/`0xDB` are the portamento on/off pair (`DA` reads a rate byte into `track+0x98`,
  sets the same latch; `DB` clears it); **`D0`/`D1` (V1_0's LegatoOn/LegatoOff) are also `jr $ra` no-ops**
  (`0x8001D4F8`, `0x8001D500`).

Therefore:

* `driver.h`'s **reason** for `legatoMode = false` ("VERSION_3_0+ carries its own length so there is no cut")
  is **wrong** — the cut exists; but the **conclusion is right for a different reason**: FF8 has **no working
  legato command**, so there is nothing for the 2A03 importer to emit. The registry comment should be
  corrected (a docs change, not a behaviour change);
* a 2A03 import targeting FF8 must **not** emit `D0`/`D1` (they are inert). If the user wants the NES
  full-written-span behaviour, the closest FF8 encoding is **`0xCC` SlurOn** (with the span ending through
  the note path/scanner, since `CD` is inert), which removes the cut but also removes the re-attack — a trade
  to state in the conversion report;
* `slur` (`CC` working; 136 events in 16 songs, and the driver-effective span is `CC`..next rest) is FF8's
  only exposed no-cut command, and it is implemented. Explicit-length notes (`0xF0`–`0xFB` + length byte)
  carry their own length and are unaffected by the cut.
* **Absolute timing is settled (Appendix E):** the file's intent is the 240-family law
  (`BPM = tempo/218.453333`, `tickRate = tempo*240/65536`), the oracle runs at the 250-family (0.182% vs
  3.884% tag medians; four calibration cases at oracle×250/240), and the **product rule is to pin 240** with
  `PlayerOptions::ff8TickRateScale` exposed for oracle-exact A/B. P-10 verifies the factor, not the choice.
  The hardware clock is closed at 240.000 Hz (docs/66 §13: the driver programs RCnt2 with reload 0x44E8 and
  PSCL /8), and the last 25/24 is an emulator-shell artifact (docs/64 §7.5), so FF8 timing is fully closed:
  the raw tempo and the 240 Hz timer are the truth.

The player's tempo-map machinery itself is version-neutral and reused unchanged; the cue builder's per-opcode
decoding (including this cut rule) is what changes.

**What breaks if ignored.** Getting the note-length unit wrong makes every FF8 song play at the wrong speed
or with all notes staccato, and it is *not* detectable by the decoder's termination test — only by comparing
against the oracle or against a song's known `length` tag. The validation plan must include a
duration-vs-tag check (§4.9) for exactly this reason.

### 2.8 Gap H — reverb

**Exists.** One global SPU reverb unit; the sequence header's reverb type selects a preset, `0xC2`/`0xC3`
turn a track's send on/off, `0xEA` sets depth; per-voice EON bits are the real send bus
(`player.h:1171-1184`). The preset table is per-song data and is rebuilt with the player.

**FF8 needs.** The reverb type is still in the V3_1 header (`u16` at `+8`, §0.1 item 13) and the depth
opcodes are in the V1_0 vocabulary, so this is likely **the smallest gap**: the same unit, possibly
different preset indices, plus FF8's own on/off opcodes from docs/63. What must not happen is treating
FF8's reverb as a global on/off boolean: the FF4 per-channel defect (`docs/31`) is the recorded cost of
that mistake, and the FF8 census must count per-track echo commands.

**What breaks if ignored.** Reverb would be on or off for the whole song rather than per track, the exact
class of defect the FF4 import fixed.

### 2.9 Gap I — dynamic sample loading and the ARAM budget

**Exists.** `DriverBudget.aramBytes = 512 KiB` for the PS1 rows (`driver.h:169-179`); the ARAM pane draws
"used vs limit" from the running driver and the loaded bank (`ui/aram_pane.*`, `ui/shell.cpp:11291-11447`);
`AkaoBank::upload(Ram&)` writes every collection into SPU RAM; the FF4/FF5/FF6 imports build a bank sized
by the whole library and report its bytes (`docs/52`).

**FF8 needs.** The user's observation — *"The driver likely loads all samples dynamically because the
sequences and instruments in total are about 13 megs"* — is a claim about **streaming/overlapping**, not
about resident memory: 13 MB cannot fit in 512 KiB, so the driver must load per-song (and possibly
per-section) sample collections into ARAM on demand. What the app must do:
* build the per-song resident set from the *per-song* collections plus the shared ones the song references;
* report `resident = sum(per-collection bytes)`, and flag > 512 KiB as an over-budget condition (the ARAM
  meter already has an over-budget fill, docs/34);
* not *enforce* a limit: the user's rule is "We should not have limits (everything should always play
  back), but we should show hardware limits at the very least" (`driver.h:34-37`).

**Smallest change.** No player change: `upload()` already writes all collections and the PSX model lets
them overlap; what is missing is a **budget report** in the FF8 bank that distinguishes per-song vs shared
collections and their byte counts, plus a measurement to validate the 13 MB claim (§8 meter work).

**What breaks if ignored.** The ARAM readout would show the FF7 bank's figures for an FF8 song (the FF5/Song
Info defect again, `driver.h:346-352`), and the plan would have no evidence for whether dynamic loading is
needed at all.

### 2.10 Gap J — shared vs per-song banks, and which samples a song needs

**Exists.** FF7: one game-wide collection (plus the One-Winged-Angel second collection) in the psflib, found
structurally by `AkaoBank::find` (`akao_bank.h:210-219`). The FF4/FF5/FF6 imports can restrict a bank to one
song's samples or build the whole library, and `programMapIsPerSong` records whether the map is a song
property (`akao_bank.h:184-196`) — the exact distinction FF8 needs.

**FF8 needs.** Resolution across **three** sources, in a defined order:
1. the two shared collections in `ff8.psflib` (base image VMA `0x800C0000`, `0x800D0000`);
2. the song overlay's own sample collections (per-song instruments);
3. (possibly) a song's instrument set pointing into either — the articulation ids are the join.
The discovery must be data-driven (scan the layered image for AKAO collection structures and match the
sequence's declared pointer) rather than hard-coded to any one song's offsets, for the same reason
`AkaoBank::find` is structural: the reference's hard-coded FF7 offsets were wrong by 0x800 for a whole
round (`akao_bank.h:210-219`).

**What breaks if ignored.** Hard-coding offsets would work for the one song it was written against and
silently produce wrong samples for the other 81; and the user's "strings are the only global samples" claim
needs a measurement to confirm or refute it. **The bank census in docs/62 must report, per song, which
articulation ids resolve to a shared collection and which to the overlay.**

### 2.11 Gap K — output packaging: the FF7 export writes the song's own driver; FF8 must write a *different* driver

**Exists.** `exportSong` patches the edited sequence into the song's own overlay and rewrites the container
(`song_edit.h:399-405`). For an FF4/FF5/FF6/NES import the export is written into an **FF7 host container**
with an `ImageRewrite` that replaces the bank (`:360-371`, `docs/52`/`docs/53` record the tag-inheritance
defect this fixed). There is no mechanism anywhere that writes a *different driver generation* than the
source song's.

**FF8 needs.** Three output shapes, in increasing difficulty:

1. **FF8 native round-trip** — an FF8 song, edited, written back into its own overlay with the source
   psflib as base. This is `exportSong`'s existing shape and needs only the V3_1 encoder.
2. **FF8 target for a non-FF8 source** — a new document must be written as an FF8 overlay: a V3_1 sequence,
   a per-song instrument set (16 melodic + drum kit), a per-song sample collection of PSX ADPCM built from
   the source's samples (BRR/2A03/preset), and a container that layers onto the user's `ff8.psflib`. The
   **driver binary and the shared collections come from the user's psflib**, never from the app (D9,
   D-FF8-3).
3. **No third form is needed.** Because an FF8 song is data-only, a MiniPSF export is a *valid* file the
   moment it is written; it simply needs the user's `ff8.psflib` beside it to play (exactly like the official
   `.minipsf` files). The app therefore never has to embed the driver, and the encoder can be developed and
   gated before any psflib is present. A "sequence + bank dump" format is deliberately **not** invented.

**Smallest change.** A `codec/akao` V3_1 encoder + a `play` FF8 bank builder behind `ImageRewrite` + a
`psf` assembly routine that reuses `makeSelfContained`. The export dialog gains a **target driver** choice
(§6.5), defaulting to the source song's driver so nothing changes for FF7 users.

**What breaks if ignored.** Without (2), the user's central requirement — "we're eventually going to output
to FF8's sound system in PSF" — is unmet; without (3), the whole output driver is blocked on a legal asset
question, which is exactly the kind of external dependency that should never gate code.

### 2.12 What is *not* a gap (do not rebuild these)

Stated because each has been proposed in the repo's history and each would be wasted work:

* **The SPU engine.** 24 voices, ADPCM, ADSR, pitch, loop flags, noise, reverb, saturation — `chip/` is
  the same hardware FF7 uses. FF8 changes who gets a voice, not what a voice is.
* **The PSF container.** `loadChain`/`flatten`/`makeSelfContained` are already generic; FF8 differs only
  in the VMA and the payload.
* **The tempo map, timeline expansion, seek, loop handling, transport, and the effect-lane model.** All
  version-neutral once the decoder fills the model.
* **The instrument catalog and mapping modal.** `Instrument::samples` is already a list; the mapping modal
  already links names across games by name/GM, which is what the user asked for.
* **The ADPCM encoder/resampler and the sample-bank splice.** FF8's output collector is the FF4/FF5/FF6
  problem with FF8's record layout.

---

## 3. Capability matrix

Rows are the capabilities the code must know about; columns are the drivers. FF8's column is what this plan
delivers. `[V]` = measured/verified in this repository or on the fixtures; `[D-nn]` = from the research docs
`docs/61`–`66`; `[I]` = inferred and awaiting a test; `[U-n]` = open (see §9.2).

| Capability | FF7 (V1_0) | **FF8 (V3_1)** | FF9 (V3_2) | FF4/FF5/FF6 (SNES) | FF1/2/3 (2A03) |
|---|---|---|---|---|---|
| Chip / voices | PSX SPU, 24 `[V]` | PSX SPU, 24 `[V]` | PSX SPU, 24 | S-DSP, 8 `[V]` | 2A03, 5 ch `[V]` |
| Sample memory | 512 KiB `[V]` | 512 KiB `[V]` | 512 KiB | 64 KiB `[V]` | none (synth) |
| Sequence header | 0x14 `[V]` | **0x40** `[V measured]` | 0x40 | SNES song header | ROM tables |
| Track ceiling | 24 (24-bit mask) `[V]` | **32 (u32 mask); 1,468 track streams corpus-wide; 14/86 songs >24** `[V measured]` | 32 `[I]` | 8 `[V]` | 5/4 |
| Track→voice | 1:1 + release alternation `[V]` | **dynamic: free-lowest-index; steal smallest ENVX (< 0x7FFF, first minimum wins); active voices are not stealable, so a full pool drops the note; track affinity persists until stolen** `[V docs/64 §5]` | same `[V registry]` | 1:1 per SPC voice | 1:1 |
| Voice layering | `0xF4` overlay voice / `0xF8` alternate `[V]`, implemented | **alias tracks (26 across 11 songs) + forward intro-skip jumps (4 variants); no overlay opcode** `[V measured]` | same `[I]` | none | none |
| Control surface | `0xA0`–`0xFF` V1_0 table `[V]` | **`0xA0`–`0xCF` identical to FF7; `0xD0`–`0xDF` documented (2 no-op slots), `0xE0` flag command, `0xE1`–`0xFF` generic end; `0xFE` sub-op space** `[V docs/63 §63.4]` | `0xFE` changes at 3.2 `[D-66]` | — | — |
| Effect usage (static census, 83 payloads) | vibrato 1,077 / slide 164 / tremolo 25 spans `[V]` (docs/02) | vibrato **198+198/39 songs**, slur (`CC`) **136/16** (1,572 notes by driver rule), slide **12/1**, tremolo **5+5/1**, pan LFO **3+3/1**, tuning 213/10, **zero** noise/pitch-mod/portamento; `D0`/`D1` 79 events but **no-ops** `[V docs/63 §63.5]` | — | per game `[V]` | per game `[V]` |
| Program changes | `0xA1`/`0xF2` `[V]` | **TWO paths: `A1`/`FE 0A` = direct articulation id (465/60 songs); `FE 14` = 16-slot instrument bank (889/56)** `[V docs/63 §63.4.3]` | `0xFE 14` equivalent exists at 3.2 `[D-66]` | per song slot map | per channel |
| Program → instrument | game-wide bank, `program % n` `[V]` | **per-song bank: 16 melodic slots + 1 variable-length drum kit, entered through `FE 14`; direct arts bypass it** `[V measured]` | same `[I]` | per-song slot map (V3/V4), ROM bank (V1) `[V]` | per song channel |
| Samples per instrument | one `[V]` | **multisample key regions (8-byte records)** `[V measured]` | multisample `[V registry]` | one | one |
| ADSR location | articulation `[V]` | **articulation base seeds + per-region overrides through 3 track gates; sequence ADSR commands override** `[V docs/62 §9.3]` | same `[I]` | per-instrument table/GAIN | envelope programs |
| ADSR encoding | PSX ADSR1/2 `[V]` | PSX ADSR1/2 `[V driver code]` | same | SNES ADSR/GAIN, docs/46 | software |
| Note length | implicit in byte, `delta-2` cut `[V]` | **FF7's delta table + `0xF0..0xFD` explicit-length escape; the `delta-2` cut is real** `[V docs/63 §63.3]` | same | per-driver | frame envelopes |
| Slur / legato | both `[V]`, measured docs/55 | **slur is a per-note latch (`CC`; 136/16 songs) whose span ends at the next rest; `CD` and `D0`/`D1` are literal no-ops — no legato command** `[V docs/64 §6.2]` | same | tie/slur flags, docs/50 | none |
| Portamento | `0xDA/0xDB`, `0xA4` slide `[V]` | **`DA/DB` are real (`DA` rate → `track+0x98`, sets the no-cut latch); zero retail events** `[V docs/64 §6.2]` | — | FF5 slide, FF6 `0xC8` | sweep (FF3) |
| Vibrato / tremolo / pan LFO | full family `[V]` | vibrato 198+198/39, tremolo 5+5/1, pan LFO 3+3/1; `DD/DE/DF` are their depth fades; **no VibratoOff at all** `[V measured]` | same | FF5/FF6 LFOs | software |
| Pitch modulation / noise | `0xC6/C7`, `0xC4/C5` `[V]` | **zero events**; handlers exist (`D2/D3` are delayed/toggle pitch-mod) and must be supported `[V docs/64 §6.10]` | same | SNES PMON/echo | noise channel |
| Reverb | header type + per-track send + depth `[V]` | **type Hall 4 in all 83; 1,278 ReverbOn / 6 Off / 134 depth; `FE 02/03`** `[V measured]` | same `[I]` | per-channel echo, docs/31 | none |
| Overlay voice | `0xF4`/`0xF5`, implemented `[V]` | **no overlay opcode in FF8; alias tracks and the second player provide layering** `[V docs/64 §6.11]` | same `[I]` | none | none |
| Alternate voice | `0xF8`/`0xF9`, implemented `[V]` | **not an opcode; the driver has a second sequence player (SE/alternate) that shares the 24 voices** `[V docs/64 §6.11]` | unknown | none | none |
| Reserved voices | `0xFA/0xFB/0xFC` family `[V absent in FF7 set]` | `FE 10/11/1D/1E` manipulate a reserved mask; reserved track keeps voice index = track index; zero retail events `[V docs/64 §5.2]` | likely | none | none |
| Tempo / meter | `0xE8`, `0xFD`, `0xFE` `[V]` | **`FE 00` tempo (`BPM = value/218.453333`, `tickRate = value*240/65536`), `FE 01` fade, `FE 15/16`; the file's 240-family law is the product timing, the oracle's 250-family is a trace-calibration factor only — hardware timer 240.000 Hz, emulator shell 25/24 (Appendix E)** `[V docs/63 §63.8]` | `FE`-space at 3.2 `[D-66]` | per-driver | per-driver |
| Drum kit | 12 x 5-byte records in overlay, `0xEC` `[V]` | **8-byte records at `drum_ptr + note*8`; file table = highest used key + 1 records (50..92) + 4-byte pad; 78/86 documents; on/off `FE 04/05`** `[V docs/62 §5]` | same `[I]` | slot map | synth kick |
| Sample banks | one shared + OWA second `[V]` | **two shared collections (ids 0 and 5) + one per-song; use-set union incl. direct arts** `[V docs/62 §8/§9.6]` | same `[I]` | per song / whole ROM `[V]` | per song |
| Loop | `0xC8/0xC9`, `0xF0/0xF1`, jump `[V]` | `FE 08/09` branch/break; **4,158 LoopStart / 4,157 LoopUntil in 66 songs** `[V measured]` | same | `$FC`, docs/51 | jump loops |
| High notes | bake octave copies `[V]`, docs/60 | **never bake** `[V registry]`, docs/60 §5 | never bake | never bake | bake |
| Output packaging | surgical patch into own overlay `[V]` | data-only MiniPSF overlay + user's `ff8.psflib`; per-song bank written `[V docs/61]` | same | FF7 host + bank replace `[V]` | FF7 host `[V]` |

Two rows deserve a note because they are the ones a reader will otherwise assume:

* **"Never bake" is a registry-enforced law, not a preference.** `multisampleClaimsAreHonest()` and
  `theRunningDriverNeedsBakedHighSamples()` exist precisely so an importer cannot bake for a driver that
  can do it natively (`driver.h:584-599`), and `docs/60 §5` is the standing instruction.
* **FF8's voices are the same hardware as FF7's.** That is why the plan reuses the SPU engine and only
  changes allocation.

---

## 4. FF8 input driver design

Goal: open any file in the user's FF8 set, decode it to the same document model FF7 uses, resolve its
banks, and hand the app a document that can be edited, played and re-exported — with **zero hard-coded
per-song offsets** and **zero unknown reachable opcodes** over the corpus.

### 4.1 The open path and version dispatch

Today `MainWindow::openSong` (`ui/shell.cpp:9668-9734`) does `loadChain` → `flatten` →
`codec::akao::decode` and assumes V1_0. FF8 needs a probe **before** the decode and a dispatch inside the
codec. The proposed shape:

```
psf::loadChain(file)                       // unchanged: handles _lib, _lib2, ...
psf::flatten(chain)                        // unchanged: base + overlay by VMA
codec::akao::identify(image, loadVma)      // NEW: returns an AkaoVersion (+ where: offset/vma)
  -> V1_0  : codec::akao::decode(...)                 (unchanged, gated path)
  -> V3_1  : codec::akao::decodeV3_1(...)             (new)
  -> V3_2  : a stated "not yet supported" error (FF9 later; the registry row exists)
  -> other : structured UnsupportedVersion error, never a partial parse
```

`identify()` must be **evidence-based, not filename-based**: it looks for the `AKAO` magic and then tests
the header sizes and invariants of each candidate version (`docs/02 §2.12` already records that VGMTrans
has `isPossibleAkaoSeq`/`guessVersion` for this job; the repo has an equivalent heuristic in
`akao_seq.cpp:728` `findSequences`). For FF8 the descriptor at the overlay's start is an additional,
strong signal: `{2, 0x14, seqSize, sampleOff, sampleSize}` with the second word equal to `0x14` and
`AKAO` immediately at `0x14` occurred in **86/86** measured `.psf` files (`scratch/ff8/lead/descriptors.json`).

**Which of the two fixture forms is opened** must not be guessed from the extension alone:

* a `.minipsf` names `ff8.psflib`; the chain is resolved and flattened exactly as FF7 does it;
* a `.psf` from this set is *also* a `_lib` member (measured: `102 Balamb Garden.psf` carries
  `_lib=ff8.psflib`, text VMA `0x80100000`), so `loadChain` will pull the psflib too — no special case;
* the four large 9xx `.psf` files are already base+overlay merged (text VMA `0x80010000`, 0x1D0800 bytes,
  no `_lib`), so their layered image contains the driver, the two shared collections and the song data in
  one program. Discovery must therefore work from the *flattened image*, not from "the overlay":
  §4.2's algorithm does.

Failure modes are structured errors (`psf::Code`, `codec::akao::Code`), because the FF7 robustness gate
already establishes that a malformed container must produce a code, not a crash (`robustness_psf_container`,
`gate_psf_robustness`).

### 4.2 Data-driven discovery inside the layered image

The discovery algorithm. Every step validates a structural invariant before trusting the next field,
because the FF7 bank reader's own history (`akao_bank.h:210-219`) is that hard-coded offsets were wrong by
0x800 for a round while the structural finder was right.

1. **Locate the song descriptor.** In a flattened image, the overlay's first bytes are the descriptor when
   the overlay is present. The descriptor is five `u32`s (measured form:
   `{2, 0x14, seqSize, sampleCollectionOffset, sampleCollectionSize}`) with the exact size laws
   `docs/62 §2.2` measured over 86/86 files:
   * `desc[2]` equals the sequence header's size at `seq+0x06`, and the **sequence block ends at
     `seq + 4 + desc[2]`** (the size counts from `+0x04`, not from the signature);
   * `desc[3] = 0x14 + 4 + desc[2]` in every regular overlay;
   * `desc[4] = 0x40 + 0x10*nArts + sample_size - trailingZeroBlocks`, where the trailing run of 16-byte
     zero blocks at the end of the declared sample section is `0`, `0x10`, `0x20` or `0x30` — that is the
     whole of the old 0x10..0x30 discrepancy (`docs/62 §2.2`, U-7 resolved);
   * layered image whose base is the psflib (`text VMA 0x80010000`): the overlay sits at `0x80100000`, so
     the descriptor is at image offset `0x80100000 - loadVma`;
   * a self-contained image whose text VMA is `0x80100000` (the `.minipsf` route): the descriptor is at
     image offset 0;
   * a fully merged large image (`0x80010000`, 0x1D0800): the descriptor is at the same VMA (`0x80100000`),
     i.e. file `0xF0800` (`docs/62 §2.3`); it validates identically.
   The plan expresses this as one function over `(image, loadVma, endVma)` with explicit candidates, so a
   future FF8 dump with a different VMA does not need code changes.
2. **Read the sequence header** at the descriptor's sequence offset, and validate: `AKAO`, header size
   0x40, `trackBits == (1 << ntracks) - 1` and `ntracks <= 32`, pointer table entries that land inside the
   sequence, `size` consistent with the image bounds. Header fields worth capturing for the census/debug
   readout: `+0x08` reverb type (4 everywhere), `+0x10` master/sequence volume (0..127), `+0x14` the
   associated sample-set id (matches the collection id 85/86), `+0x24` a flags word (nonzero in 4 songs,
   meaning unknown — and **not** the `0x8001B400` art-remap flag). **The V3_1 track table is `u16` offsets
   at `+0x40 + i*2`, with no `+2` bias** — unlike V1_0's `0x14 + i*2 + 2 + rel` — so the target is
   `seqVma + 0x40 + i*2 + rel`. That one-word difference is exactly the kind of thing that decodes
   plausibly and is wrong, hence a header-invariant gate rather than a comment.
3. **Resolve the instrument set** through the `+0x30` relative pointer (relative to its own field's address:
   `setVma = seqVma + 0x30 + rel`). The set is 16 `u16` offsets; `0xFFFF` = unused, and **slot 0's pointer
   value 0 is valid** (a naive "0 means empty" test drops instrument 0 — VGMTrans's known trap). Instrument
   `i` is at `setVma + 0x20 + offset[i]`, a run of 8-byte regions terminated by 8 zero bytes. Validate every
   offset and record against the image bounds. **Six of 86 songs have no instrument set at all**; slots used
   are 1..11 (no song uses all 16), 1,631 regions in total, 3 malformed regions where `keyLow > keyHigh`
   (songs 203/307/312 — tolerate, never crash; the driver simply never matches them).
4. **Resolve the drum kit** through `+0x34`, when nonzero (78/86 songs). The table has
   **`(collectionOffset - drumOffset - 4) / 8` records** (the last 4 bytes are zero pad), measured 50..92
   records, indexed by note and not fixed at 128 (`docs/62 §5.1`); validate the count and every record
   against the image bounds.
5. **Resolve the per-song sample collection** through the descriptor's sample offset (and size), then scan
   the **whole flattened image** for AKAO sample collections by structure — the same approach as
   `AkaoBank::find` (`akao_bank.h:210-219`): a header whose sample section starts with the documented zero
   padding, followed by a run of valid articulation records, with the sizes agreeing. This is what finds
   the two shared collections in the psflib (`0x800C0000`, `0x800D0000`) whether the image is layered or
   merged. The per-song collection is identified by the descriptor; the shared ones by position/id.
6. **Join them by articulation id.** The sequence's instrument regions name articulation ids; the
   collections define which ids they contain (`startingArtId` + index, as `AkaoSampleCollection` already
   models, `akao_bank.h:125-141`). A region whose id resolves to no collection is an **error with the id
   and the region printed**, not a silent fallback to articulation 0.
7. **Report** what was found in one structured `Ff8SongInfo`: sequence offset/size/id/reverb/tracks,
   instrument-set offset and slot count, drum-kit offset and record count, each collection's offset/id/
   articulation count/byte size, and which are shared vs per-song. This is the census record docs/62
   publishes and the debug readout the UI can show.

The algorithm never assumes `0x14`, `0x800`, `0x30`, `0x34` are the only possible values: each is read from
the descriptor/header and validated; the constants are defaults for the *generator* in §6, not requirements
on the *reader*. That distinction is what makes the reader survive a re-dumped or differently-packed set.

### 4.3 Decoding V3_1 into the document model

The `Sequence`/`Track`/`Event` structs (`akao_seq.h:90-175`) are already version-neutral enough to carry
FF8. The decoder is a **new walk** (`decodeV3_1`) rather than a parameterised V1_0 walk, and the reason is
the repo's own precedent and risk posture: the FF7 decoder is the product and its coverage gate is the
thing that must never regress; a separate unit with its own table can be gated on the FF8 corpus and
compared to the oracle, exactly as `akao_snes_v1/v3/v4` are separate units.

What changes in the walk, all of which docs/63 must confirm before code:

| Concern | V1_0 (today) | V3_1 (to implement) |
|---|---|---|
| Header | 0x14, mask at 0x10, pointers at 0x14 | 0x40, mask at 0x20 (u32), pointer table at 0x40 with **no `+2` bias** (`track_i = seq + 0x40 + 2*i + value`) |
| Track count | popcount of 24 bits, max 24 | popcount of 32 bits, max 32 |
| PPQN | 48 (`setPPQN(0x30)`) | 48: the oracle reports `ticksPerBeat 48` on `102` (`trace-102.jsonl`; `docs/61 §61.5`) [I→D63] |
| Tempo law | `bpm = tempo / 214.9982` (FF7 divisor) | **`bpm = tempo / 218.453333`** — the "late" AKAO divisor, confirmed against VGMTrans's `getTempoInBPM` and PSF-SPU-Player's `psf1_tempo_bpm` divisor (`docs/61 §61.5`, `docs/66 §5`). The player's tempo map needs the divisor as a per-version input, or every FF8 song plays ~1.6% fast and tempo edits are wrong. |
| Note encoding | byte 0x00..0x99 = pitch class x 11 + delta index; tie/rest ranges; `delta-2` cut | **the same note bytes plus explicit-length forms** (verified from the executor, `docs/61 §61.6`): `0x00`–`0x83` note (`pitchClass = b/11`, `durationIndex = b%11`; `0x83` is a real note, not a tie), `0x84`–`0x8E` tie, `0x8F`–`0x99` rest, `0x9A`–`0x9F` undefined and never used, `0xF0`–`0xFB` note with one explicit length byte (`noteByte = (op-0xF0)*11`), `0xFC` tie with length, `0xFD` rest with length. **The duration table `0x800517D8` is byte-identical to FF7's 11 entries**, and the `delta-2` cut is real (U-18 resolved: next-event-tie test at `0x8001BCB8`, flag word `track+0x9A & 5`). |
| `0xFE` sub-opcode space | none | **32 handlers in a table at `0x80052818`, payload lengths at `0x80051758`** (`docs/61 §61.6`): `FE 00` tempo (u16), `FE 01` tempo fade, `FE 02` reverb depth, `FE 03` reverb depth fade, `FE 04/05` drum on/off, `FE 06/07` unconditional/conditional jump, `FE 08/09` loop branch/break, `FE 0A` program-change-no-attack, `FE 10/11` allocate/free reserved voices, `FE 12` volume fade, `FE 14` key-split program change, `FE 15/16` meter/measure, `FE 19` per-note expression fade, `FE 1C` per-pitch-class key-adjust window (retail operands 2/9/11), `FE 1D/1E` use/no-use reserved voices. `FE 0B` = SE/extra-voice trigger; `FE 0C/0D` reserved no-ops; `FE 0E/0F` set/fade secondary volume `+0xDE`; `FE 13/1F` end aliases; `FE 17/18` set/fade pan offset `+0x6A` + ReverbOn; **`FE 1A/1B` = legato on/off** (cut suppression, `track+0x30` bit 0x40). No retail FF8 sequence emits any of these; the encoder may, for conversion. |
| `0xD0`–`0xFF` | `0xD0`–`0xFF` V1_0: legato, tuning, portamento, fixed duration, fades, drum, reverb depth, jump/loop, overlay/alternate | **`0xD0`–`0xDF` keeps FF7's meanings with two exceptions, `0xE0` is new, `0xE1`–`0xFF` all dispatch to a generic end/unsupported handler** (`docs/61 §61.6`). `D0/D1` = no-ops (`jr $ra`); `D2/D3` = pitch-mod on + delayed auto-off / delayed toggle (countdown `+0xD2`, docs/64 §6.10); `D4/D5`/`D6/D7` = set/clear track flag bits 0x10/0x20; `D8/D9` = tuning (signed byte, `track+0xE6`); `DA/DB` = write/clear `track+0x98` (portamento); `DC` = `track+0xD6`; `DD/DE/DF` = **depth** fades of vibrato/tremolo/pan-LFO (`+0xAA`/`+0xBC`/`+0xCA`, docs/64 §6.4); `E0` = set track flag 0x10000. **`0xFF` is rewritten to `0xCA` before dispatch.** |
| Duration state | `last_delta_time`, `delta_overwrite`, one-time delta | docs/63 — the note's own length replaces much of this, but control events may still carry timing state. |
| Opcode table | full V1_0 table, 0xA0-0xFF | docs/63's full table with operand widths; **not VGMTrans's** (its version detection falls back to 3.2 for FF8, `docs/61 §61.7`, `docs/66 §7`) |
| Instrument/drum refs | drum `0xEC` operand is overlay-relative | `+0x30`/`+0x34` header pointers (already resolved by discovery) |

The external references bound the risk: the loop/jump/pattern family, the `0xA0–0xEF` layout and the
voice-allocation family are inherited from the same skeleton as FF7 with the `0xFE` prefix added, and the
3.2 changes are small and enumerable (`docs/66 §8.2`). So the walk is "FF7's skeleton + a new note encoding +
the `FE` space", not an unknown language — which is exactly the user's "FF8 is the accumulation of all the
drivers that came before it".

**Event → model mapping.** The opcode table is now **resolved from the driver's own dispatch/length tables**
(`docs/61 §61.6`: dispatch `0x80052698`, total event length `0x800516F8`, `FE` dispatch `0x80052818`,
`FE` payload lengths `0x80051758`) and cross-checked by the census. The table is the decoder's contract:

| Semantic kind | FF8 encoding | `Category` | Existing consumer | New concept? |
|---|---|---|---|---|
| plain note | `0x00`–`0x83` (64,156 notes; `0x83` is a real note, 169 events) | `Note` | player `NoteOn`, piano roll, MML | `delta-2` cut as FF7 (U-18 resolved) |
| explicit-length note | `0xF0`–`0xFB` + one length byte (`noteByte = (op-0xF0)*11`; 3,391 events) | `Note` | same; `Event::duration` carries the explicit length | **new length form** (same 11-entry table inside it) |
| tie / rest (plain and length forms) | `0x84`–`0x8E` ties (14,955), `0x8F`–`0x99` rests (44,792); `0xFC` tie+len (2,198), `0xFD` rest+len (5,748) | `Tie`/`Rest` | tie extension, notation | none |
| program change — direct | **`A1` (465 events / 60 songs)**: operand is an **articulation id**, resolved in the 128-entry art table (raw art envelope, no region) | `Control` | `CueKind::Program`, bank region lookup | **direct art = a one-region instrument with no overrides**; `FE 0A` is the no-attack variant (0 events) |
| program change — bank | **`FE 14` (889 events / 56 songs)**: operand selects one of the 16 instrument slots, then the key-split region | `Control` | `CueKind::Program`, bank region lookup | **this is FF8's "instrument change"**; it is what a converter should emit |
| volume / expression | `A3`/`A8` (Expression 29,383, dominant) + `FE 12` volume fade (0 events) + `FE 19` per-note expression fade (0 events) | `Control` | `CueKind::Volume`, volume lane | **per-note expression fade** re-applies at each note start (no FF7 analogue) |
| pan | `AA`/`AB` | `Control` | `CueKind::Pan`, pan lane | none |
| ADSR field edits | inherited ADSR opcodes `AD`–`BF` (**182 events / 25 songs**; e.g. 102's `B1=63` ×17) | `Control` | `CueKind::Adsr` | **these patch the track's composed register and set the track's gates**; they override the region bytes (§5.5) |
| pitch slide | `A4` (12 events, `208 Unrest`; lengths 4-6 ticks, offsets ±1/-3/-4/-5 semitones) | `Control` | `CueKind::PitchSlide`, PitchWheel lane | none |
| transpose / tuning | `C0/C1` transpose (0 events); `D8/D9` tuning (213/10 songs; signed byte → `track+0xE6`, scales the pitch) | `Control` | `CueKind::Tuning` | none; both survive in FF8 |
| per-pitch-class transposition | **`FE 1C`** (3 events): operand selects a 12-byte signed table at `0x80051824`; at note start `key += table[key % 12]` | `Control` | new per-note key adjustment | **new (no FF7 opcode)**; a converter bakes it into the note keys |
| vibrato | `B4`/`B5` (198+198 events, 39 songs; **no VibratoOff**) | `Control` | `CueKind::Vibrato/Depth` + lane | none |
| tremolo | `B8`/`B9` (5+5 events, `213 Intruders`) | `Control` | `CueKind::Tremolo/Depth` + lane | none |
| pan LFO | `BC`/`BD`/`BE` (3+3 events, `301 The Spy`) | `Control` | `CueKind::PanLfo` + banded lane | none |
| vibrato/tremolo/pan-LFO **depth** fades | **`DD`/`DE`/`DF`** (0 events): length (0=>256) + target depth, beside each LFO handler | `Control` | depth-fade variants of the three lanes | same semantic slot as FF7's depth fades; code-confirmed in `docs/64 §6.4-6.6` |
| pitch mod on/off + delay | `C6`/`C7` (0 events); `D2`/`D3` are the delayed/toggle variants (0 events) | `Control` | `CueKind::PitchModOn/Off`, PMON | support required, unused; `D2/D3` semantics unverified |
| noise on/off/clock/delay | `C4`/`C5`/`AC`/`CE`/`CF` (**all 0 events**) | `Control` | `CueKind::NoiseOn/Off/NoiseClock` | support required, unused |
| reverb on/off/depth | `C2`/`C3` (1,278 on / 6 off) + **`FE 02`/`FE 03`** depth/fade (134) | `Control` | `CueKind::Reverb` | per-v3 depth opcodes |
| slur | **`CC` (136 events, 16 songs)** — a **per-note join latch**: cleared by the scanner at the next **rest**; `CD` (135 events) is a literal no-op. Driver-effective span = `CC`..next rest, **1,572 notes vs 629 by marker** | `Control` | record `Cue::slur`, slur spans | FF8's span source differs from FF7's on/off bracket; a converter must close spans at rests |
| legato | `D0`/`D1` (39+40 events, 5 songs) — **`jr $ra` no-ops** | `Control` | decode and preserve for fidelity, no audible behaviour | FF8 has the opcode slots but not the feature |
| portamento | **`DA`/`DB`** (0 events): `DA` reads a rate byte into `track+0x98` and sets the no-cut latch; `DB` clears it | `Control` | `CueKind::PortamentoOn/Off` | real mechanism, unused in retail |
| track flags | `D4/D5` set/clear `track+0x30` bit 0x10 (pitch side-chain); `D6/D7` bit 0x20 (pitch-to-volume); `E0` bit 0x10000 | `Control` | new track-flag state | semantics partly inferred; preserve raw |
| overlay voice | **absent** — FF8 has no `0xF4`; alias tracks provide the layering (§2.6a) | — | alias model | **new track concept** |
| alternate voice | **not an opcode**: a second sequence player (`0x80073CA8`, array `0x80072F70`) shares the 24 voices; `FE 0B` calls its API (unverified) | — | second-player model (or ignored for BGM-only playback) | `[U-20]` second-player indexing |
| reserved voices | `FE 10`/`FE 11` allocate/free; `FE 1D`/`FE 1E` use/no-use (0 events each) | `Control` | **nothing today** | **new**: feeds the allocator; a reserved track keeps voice index = track index |
| drum on/off | **`FE 04`/`FE 05`** (182 DrumOn, 58 songs) — *not* FF7's `EC`/`ED` | `Control` | `CueKind::Drum` | kit is per-song and variable-length (highest key + 1) |
| loop start/until/branch/break | `C8`/`C9` (4,158/4,157) + `FE 08`/`FE 09` (2 LoopBreak in `401 Mods de Chocobo`) | `Loop` | `ExpandedTimeline`, `loopRegions`, seek | `FE` encodings |
| jump (including **alias jumps**) | **`FE 06`/`FE 07`**: `dest = (opcode_address + 2) + s16le(operand)`; 1,253 jumps in 70 songs (1,171 same-track, 26 alias, the rest forward intro skips) | `Jump` | coverage, loops, **alias model** | **new**: alias detection/termination (§2.6a) |
| end | `A0` (625 events); `0xE1`–`0xFF` dispatch to a generic end; `0xFF` is rewritten to `0xCA` inside the executor | `End` | track termination | none |
| tempo / tempo fade | `FE 00` (u16; **240 events / 83 songs**, 74 distinct values) / `FE 01` (0 events) | `Tempo` | `Player::tempoMap_` | late divisor; **the 240-family law is pinned for the product, the oracle's 250-family is a trace-calibration factor only (Appendix E; hardware timer 240.000 Hz + emulator 25/24)** |
| time signature / measure | `FE 15` (168) / `FE 16` (161) | `Meter` | transport ruler | encoding only |
| unknown/opaque | `D2`, `D3` (semantics unverified; never used); unused `FE 0B..0F/13/17/18/1A/1B` | `Unknown` | preserved through `SourceOverlay` | **never guessed**; a hard error in the decoder until docs/64 assigns meaning |

The old "counts to reconcile" note is gone: docs/63's final census is the single authority used above
(83 distinct payloads; per-image totals quoted only where the 86-file view matters).

**Alias tracks in the model (new, and load-bearing).** The decoder detects an alias when a track's
control-flow reaches a jump whose destination lies **inside the byte range another track has already
decoded** (or, equivalently, before this track's first event). It then:

* marks the track `Track::sharedStreamOf = <the owning track>` and records the first byte it executes
  (`Track::streamStart`), so the player and the UI can present it as an independent part with its own
  program/pan/volume;
* **continues the walk** from the destination — a backward jump is not the song loop here — and terminates on
  `End` or on a destination it has visited **within its own walk** (the true loop rule);
* caps the walk at `kMaxEventsPerTrack` and reports a diagnostic if an alias chain re-enters itself
  (malformed data), so a bad file cannot hang the importer.

The two fields belong on `Track` (next to `loopPoint`/`loopEnd`, `akao_seq.h:143-145`) and are `[I]` until
docs/63's walk confirms the exact detection rule against all 11 alias songs.

**Opcode table as data, not as code.** Add a `V3_1` opcode table beside the V1_0 one, exposed through the
same kind of accessor as `opcodeInfo()` (`akao_seq.h:277-285`), so the encoder and any converter can ask
"what is this byte and how wide is it" instead of remembering. The repo paid for the absence of this with
thirteen mis-encoded FF7 opcodes (`akao_seq.h:265-276`).

**Unknown bytes are refused, never guessed.** If the walk meets an opcode the table does not know, the
decode fails with `Code::UnknownOpcode` carrying the sequence-relative offset, track and the bytes at that
offset. The corpus gate (§4.9) requires zero such failures over all 86 songs; a foreign FF8-derived file
that trips one gets a clear error and can still be opened read-only later if the user wants the raw bytes
(the encoder's `SourceOverlay` can already carry unmodelled ranges).

**The model keeps raw operands.** `Event::raw[3]` and `operandBytes` are filled exactly as V1_0 does, so a
V3_1 encoder can be byte-exact from the model with the same overlay discipline as
`akao_encode.h:83-179`. This is what makes editing an FF8 song possible at all: an edit is a byte edit in
the overlay plus a re-encode that preserves everything the model does not claim.

### 4.4 The FF8 instrument bank in the model (D1)

Decoded structure (now **confirmed from the driver code**, not only the probe; docs/62 publishes the full
byte-level write-up):

* **Instrument set**: at `set`, **16 `u16` offsets**; `0xFFFF` means the slot is empty; the instrument
  records begin at `set + 0x20 + off`. Each instrument is a run of **8-byte regions**
  `[artID, keyLow, keyHigh, attackRate, sustainRate, sustainMode, releaseRate, volume]`, **terminated by
  8 zero bytes**. A region covers an inclusive key range and names one articulation id. **`volume` 0 means
  1.0, otherwise value/128** (`docs/61 §61.3`). A concrete FF8 example (song 102, program 0): `20 00 2A 00 7F
  03 0B 7F` = art `0x20`, keys 0..42, attack 0, sustain 0x7F, mode 3, release 0x0B, volume 0x7F.
* **Drum kit**: 8-byte records indexed by the note (`player->drum_set_ptr + note*8`), so the on-disk table is
  **variable-length: highest used key + 1 records, then a 4-byte zero pad** (measured 50..92 records, 78/86
  songs), not a fixed 128. Fields:
  `[artID, relUnityKey, attackRate, sustainRate, sustainMode, releaseRate, attenuation, pan]` where **pan's
  bit 7 is the reverb enable** and bits 0-6 are the pan (`docs/61 §61.3`, `docs/62 §5`). Measured: artIDs
  64..86 (song collection only), relUnityKey 42..79, attackRate always 0, sustainMode only 3 or 7,
  attenuation 40..127 with **127 = loudest** (0 means full in the raw/128 sense), reverb on in 389/423 used
  records, used keys 36..91, 1..16 pieces per kit.
* **One drum kit per song**, mapping a key (the note) to a record — the MIDI-channel-10 model the
  instrument catalog already has fields for (`Instrument::drumNote`, `kDrumNoteMin..Max`,
  `instrument_model.h:54-61`).
* **Region selection at note-on**: the **first** record with `keyLow <= key <= keyHigh` contains the note's
  key (`docs/62 §4.2`); `keyHigh` can exceed 127 in the data and the driver compares the note directly, so a
  malformed record (`keyLow > keyHigh`, 3 cases) simply never matches and must be tolerated. Measured over
  the corpus: 1,631 regions, 4..47 per song, artIDs 32..104, attack rates a small set starting at 0, sustain
  mode only 3 or 7, region volume 127 in 1,548/1,631 records.
* **The region envelope is a BASE + GATE model — the art bytes are seeds held in track state, not
  recomputed per note.** From the driver (`docs/62 §9.3`; melody `0x8001B42C..0x8001B68C`, drum path
  `0x8001B820`):

  ```
  ; at program change: track+0xFC/+0x100 = art sample/loop; track+0x106 = art.ADSR1; track+0x108 = art.ADSR2
  ; at each voice setup (s2 = track+0x30 flags):
  if (!(s2 & 0x100))  track+0x106 = (track+0x106 & 0x80FF) | (region.attackRate << 8)
  else                keep the current attack bits (an opcode set them)
  if (!(s2 & 0x800))  track+0x108 = (track+0x108 & 0x201F) | (region.sustainRate << 6)
  else                track+0x108 &= 0x3FDF
  switch (region.sustainMode) { 3: 0x4000; 5: 0x8000; 7: 0xC000; }   // OR into bits 14-15
  if (!(s2 & 0x1000)) track+0x108 = (track+0x108 & 0xFFE0) | (region.releaseRate & 0x1F)
  track+0x108 |= (art.ADSR2 & 0x20)          // the ART contributes only bit 5 per note
  region volume -> track+0x10A (0 means 1.0)
  ```

  So the model is right, but the composition is **stateful**: `art.ADSR1`/`art.ADSR2` are seeded once per
  program change and then edited in place, and the three `track+0x30` gates (`0x100` attack, `0x800`
  sustain, `0x1000` release) let the track's current state win over the region bytes. A replayer that
  recomputes ADSR2 from the art base every note will disagree with the driver after the first note — the
  plan's player change must keep a per-track composited register exactly as `adsrOfTrack_` already does
  (`player.h:915-920`), and must add the gates. **Trace-measured caveat, now resolved (docs/62 §9.3, Q3):**
  song 102's observed sustain-rate field `0x3F` is exactly the sequence's own `0xB1 AdsrSustainRate` operand
  63 (17 tracks) and its ADSR1 attack bits are `0xAD` operand 32 (5 tracks) — the ADSR commands set the gates
  and overwrite the track words, so the persistent-state model above is confirmed, not merely likely. The
  region bytes apply only when the gate is clear.

Model changes (D-FF8-2; the *only* structural addition of the whole plan):

```cpp
// play/akao_bank.h — appended, default-empty so every existing bank is unchanged
struct SampleRegion {
  int keyLow = 0, keyHigh = 127;           // inclusive
  std::size_t articulation = 0;            // FF8 artID, resolved against the 128-entry bank space
  std::uint8_t attackRate = 0, sustainRate = 0, sustainMode = 0, releaseRate = 0, volume = 0;
};
struct InstrumentSetEntry {
  int program = 0;                         // 0..15 for FF8
  config::InstrumentKind kind = Melodic;
  std::vector<SampleRegion> regions;       // sorted by keyLow; zero-terminated in the file
};
struct DrumRecordV3 {
  std::uint8_t articulation = 0, relUnityKey = 0;
  std::uint8_t attackRate = 0, sustainRate = 0, sustainMode = 0, releaseRate = 0;
  std::uint16_t attenuation = 0;
  std::uint8_t panOrReverb = 0;
};
struct AkaoBank {
  // ... existing fields and the two FF7 collections unchanged ...
  std::vector<InstrumentSetEntry> instrumentSets;   // EMPTY for FF7/SNES/NES banks
  std::vector<DrumRecordV3> drumKitV3;              // variable length: highest used key + 1
  bool hasDrumKitV3 = false;
  int songInstrumentSet = -1;                       // -1 for non-FF8 banks
  [[nodiscard]] const SampleRegion* regionForProgram(int program, int key) const noexcept;
};
```

**Articulation ids are one 128-entry space shared by three collections, with later ones overriding.** Measured
(`docs/61 §61.4`, `docs/62 §8`):

| art ids | supplied by | used by music? | evidence |
|---|---|---|---|
| 0..31 | shared collection id 0 at `0x800C0000` (SPU dest `0x3100`, section `0x6F80`, 256 records, **18 unique samples**) | **never** — 0/86 songs | [V] |
| 32..43 | shared collection id 5 at `0x800D0000` (SPU dest `0xB000`, section `0x1FF40`, 32 records, **12 unique samples**) — the **global 12-zone patch** in instrument slot 0 of 52 songs | 52 songs, always exactly 32..43 | [V] |
| 44..63 | filler arts of collection id 5 (repeat art 43) | never referenced | [V] |
| 64..104 | the song's own collection (startArt `0x40`, 32 or 64 records; unique samples 4..41, mean 17) | 73 songs | [V] |
| 105..127 | filler arts of the song collection (repeat the last real sample) | never referenced | [V] |

The driver caches articulation records in a **128-entry RAM table at `0x80073E68 + artID * 16`**, so the
effective id space is **0..127** and a later collection's record for an id replaces an earlier one's. **The
`0x8001B400` remap is dormant for FF8**: it fires only when a driver flag bit `0x400` is set, no FF8 sequence
carries it (the observed `+0x24` flags are `0x80`, `0x2000`, `0x8000000`), and applying it would move song
arts (64..127) into an uncovered 96..159 range (`docs/62 §8.3`, U-12 resolved — do not apply it). This layout
is the concrete form of the user's "strings are the only global samples": **id 5 is the global instrument
patch; id 0 is a default/SFX bank the music never uses; the per-song collection dominates the SPU budget.**

**Two model consequences the UI and the writer must respect** (`docs/62 §6.3`): `nArts` is **not** the number
of samples (filler arts repeat the last real sample — song 102 has 64 arts but 22 unique samples; shared id 0
has 256 arts but 18 unique), and a Sample is identified by `(collection, sample offset)`, not by art id.

**Backward compatibility is a hard requirement.** Every existing bank leaves `instrumentSets` empty and
`songInstrumentSet == -1`, and every existing lookup path keeps its current answer; a test asserts that a
bank built by `AkaoBank::find` on an FF7 image answers exactly as before (the `akao_bank_collections`
suite already pins collection discovery, so this is an addition, not a replacement).

**Instrument catalog mapping (UI).** `config::InstrumentModel` already holds `Instrument::samples` as a
list; for an FF8 song the importer fills it with the region articulation ids in key order, and the
Instruments/Samples panes gain the region ranges as a read-only column (§8, UI work). No new persistence
format is needed: the manifest (`writeManifest`/`parseManifest`, `instrument_model.h:278-290`) already
round-trips names, sources, GM mapping and the sample list.

### 4.5 Sample collections, ADPCM decoding and the ARAM account

Per song: the descriptor points at one sample collection; the flattened image additionally holds the two
shared collections when the psflib is part of the chain. Each collection is (confirmed from the driver
code):

```
0x40-byte header:  "AKAO", +0x04 id, +0x10 SPU destination address,
                   +0x14 sample-section size, +0x18 starting articulation id, +0x1C articulation count
nArts x 0x10-byte records: sampleOffset u32, loopOffset u32, pitchMultiplier s16,
                           unityKey u16, ADSR1 u16, ADSR2 u16
PSX ADPCM sample section (16-byte blocks with the SPU's own loop/repeat/end flags)
```

Measured values (`docs/62 §6`): **every one of the 86 song collections has `spuDest = 0x2B000` and
`startArt = 0x40`**; `nArts` is 32 (44 songs) or 64 (42 songs); the sample section is `0xA180..0x3FF80` bytes;
the collection id equals the sequence's sample-set id in 85/86. The loader **adds the SPU destination to both
offsets** to get absolute SPU addresses (that is why `AkaoArticulation::spuStart` is absolute and why the FF7
reader treats these the same way, `akao_bank.h:49-60`), and it caches the records in the 128-entry table
above. Four details matter for the model and are easy to get wrong:

* **`loopOffset` is relative to the collection's SPU destination, not to the sample start** (`docs/62 §6.2`):
  the absolute loop is `collection.spuDest + art.loop`, and the measured record 0 of song 102 has sample 0,
  loop `0x24D0`. Every sample/loop offset in the corpus is 16-byte aligned and inside its sample span.
* **`art+8` is a pitch RATE MULTIPLIER, not cents**: `factor = raw >= 0 ? 1 + raw/32768 : (uint16)raw/65536`
  (`docs/62 §6.2`). Measured factors 0.5..1.359, median **0.785** — about half the articulations are
  deliberately tuned *below* their unity key by a fractional amount. VGMTrans converts it to cents and folds
  the coarse part into `unityKey`, which throws away the fine part irreversibly; **the FF8 model must carry
  the raw `s16` (or the double multiplier)**, not a cents integer.
* **`unityKey` is mostly a multiple of 12** (72 x3343, 60 x328, 84 x182, ...), and the `ADSR1`/`ADSR2` halves
  are the *seeds* described in §4.4 (0x00FF/0x5FC7 dominates).
* **Sample data begins immediately after the art table** (offset `0x40 + nArts*0x10`), and the **filler
  arts** pad the table to a round count by aliasing the last real sample (`docs/62 §6.3`). A reader must not
  present filler arts as samples: identify a Sample by `(collection, sampleOffset)`.

`descriptor[4]` is the collection's **total** size (`0x40 + nArts*0x10 + section size`), which is what makes
the structural finder possible — the measured value is exact for most songs and off by 0x10-0x30 for a few, a
discrepancy docs/62 owns and which the finder must tolerate rather than trust blindly.

The existing bank layer already models every part (`AkaoSampleCollection`, `AkaoArticulation`,
`AkaoBank::upload`, `decodeSpuAdpcm`) — FF8's record *layout* is new, not the concepts.

Decoding to PCM for the app:

* articulation → `(spuStart, spuLoop)` absolute addresses → slice the collection's sample section
  (`spuStart - collection.spuDest`) and walk 16-byte blocks with `chip::spu::decodeBlock`
  (`chip/spu_adpcm.h`). **FF8's usage is measured** (`docs/62 §6.4`): exactly one **END|REPEAT (`0x03`)** at
  the last block of a looped sample, **END|MUTE (`0x01`)** at the last block of a one-shot, and `0x02`
  (repeat bit only) on every other block; **the loop-start flag (bit 2) is never set**. The loop *address* comes
  from the art record (`spuDest + art.loop`) and the hardware loops when it reaches the END|REPEAT block — the
  same division of labour the project measured for FF7. A sample's `looped` flag must be derived from
  `loop != sample` / the END flag, never assumed;
* **one-shot drum samples are the common case** for kit pieces (`docs/62 §5.3`: 104a has 13 looped and 4
  one-shot samples; the refs it plays are one-shots), so the model's `looped` flag is not cosmetic;
* sound data is 44100 Hz ADPCM, so no resample is needed for preview. **The pitch law is FF8's, not the FF7
  helper's**: `delta = reduceToOctave(note - art.unityKey)`, `base = pitchTable[delta]` (a 12-entry `u32`
  table, FF8's at `0x800517F4`), `factor = art.pitchMultiplier` as above, `pitch = base * factor` with the
  octave shifts (`docs/61 §61.4`). `AkaoBank::pitchFor` implements the *equivalent* exponential law for the
  FF7 bank; the FF8 path must use the ratio-based law (or a function proven equal to it by P-2) and the
  player must apply transpose/tuning/volume-expression scaling at the same points the driver does;
* **SPU registers address bytes/8** (`docs/62 §7.1`), which is the unit the trace's SSA/LSA use — the
  comparator multiplies by 8.

**ARAM / budget account.** For an FF8 song report:

| Figure | Source (measured) |
|---|---|
| shared collection bytes, resident | the two psflib collections: 0x6F80 + 0x1FF40 = **164,160 B** |
| per-song collection bytes, resident | descriptor's sample size, **0xA180..0x3FF80** |
| total resident | sum, compared to `runningDriver().budget.aramBytes` (512 KiB); measured peak sample end **0x6AF80 = 83.5%** (song 215) |
| widest simultaneous use | from the oracle trace's max active voices (a display number, not enforcement) |

**The 13 MB claim is confirmed and decomposed** (`docs/62 §8.4`): 12.86 MiB (13.49 MB) of **unique** sample
content across **83 distinct payloads (84 distinct images, 86 files)**; the 14.84 MiB sum double-counts the
four re-cut pairs and the four
Celebration duplicates. Sequence bytes are only **368,864 B** in total, so the volume is sample data — which
is why "per-song banks" is true: every song uploads its own collection to `0x2B000`, overwriting the previous
song, while the two shared collections stay resident. The user's rule governs: show the limit, never enforce
it (`driver.h:34-37`).

### 4.6 Timing, tempo, loop, fade

* **Ticks.** The player's tempo map (`Player::TempoPoint`, `player.h:523-544`) and the 48-PPQN base are
  version-neutral. The V3_1 decoder fills `tick`/`deltaTime`/`duration` per docs/63; the player's
  `frameAtTick` integration then works unchanged, including mid-song tempo changes (240 `FE 00` events over
  83 songs; tempo changes are common).
* **Two clocks, and they are not the same thing.** The driver's **update rate is 240 Hz** (4 sub-ticks per
  60 Hz frame, `docs/64 §7.1`), while the **musical tick length** is tempo-driven:
  `tickRate = tempo * 240 / 65536` Hz, equivalently `BPM = tempo / 218.453333` (`docs/63 §63.8`). FF7's
  divisor is 214.998204; a shared player that hard-codes FF7's plays every FF8 song ~1.6% fast. The divisor
  (and the 240 constant) become fields of the playback options, sourced from the detected version, and the
  `setTempo` editor path (`song_edit.h:178-187`) uses the same pair.
* **Absolute-rate calibration — RESOLVED as a factor (Appendix E, docs/63 §63.8.2, docs/61 §61.7.1).** The
  file's intent is the **240-family** law (`tickRate = tempo*240/65536` Hz, `BPM = tempo/218.453333`): the
  retail tempo values are exact fixed-point encodings of round BPMs, and the 62-song tag check gives a 240
  median |error| of 0.182% versus 3.884% for 250. The **oracle** advances sequences at the **250-family**
  (908's 55 s trace: last key-off 43.496 s; 240 predicts 45.18 s, 250 predicts 43.37 s; four cases agree to
  0.1-0.3% under an oracle × 250/240 calibration). **Product rule: pin the 240-family law as the timing**
  (that is what an exported song played on real hardware / the game intends), and expose
  `PlayerOptions::ff8TickRateScale` if a sample-accurate oracle match is ever wanted. The hardware clock is
  settled at 240.000 Hz (docs/66 §13: RCnt2 reload 0x44E8, PSCL /8, handler wrap 0x44E8; 250 is not
  representable on the timer). The last 25/24 is **closed as an emulator-shell artifact** (docs/64 §7.5:
  1.040–1.042 CPU slices per emitted audio sample; the driver's conversion measures exact-240 at 62,258
  counts/tick). No product scaling is needed or wanted.
* **Tempo and meter cross-check.** The oracle's start record reports `tempo 18569`, `ticksPerBeat 48`,
  `beatsPerMeasure 4` for `102 Balamb Garden` (`trace-102.jsonl`); the decoder's first tempo/meter event must
  agree with it, giving a per-song gate that needs no audio at all. `FE 15` is `(ticks/beat, beats/measure)`;
  the sequence's first meter is displayed by the transport, exactly as FF7's.
* **Length and fade** come from the PSF tags exactly as FF7 does (`parseTagSeconds`), so a song ends the way
  its container says rather than looping for ever. The decoded tick length converted through the version's
  tempo law must land within a small tolerance of the `length` tag — a whole-song timing gate (§4.8 I-9) — and
  the same integration is what produced the 0.18% median in the census.
* **Loop** is the sequence's own counted loop (`C8`/`C9`) plus the final backward `FE 06` jump; the song-level
  loop is identical on every track of a song (`docs/63 §63.7.3`), so the app can read it from track 0. Loop
  points are byte offsets (`akao_seq.h:140-145`), and a decoded-tick loop point produced a nonsense loop once
  (`player.h:1131-1139`). The V3_1 decoder fills the same byte-offset fields; `ExpandedTimeline` unrolls.
* **The file variants** (`104a/b`, `109a/b`, `207a/b`, `212a/b`, `318a/b`, `917a/b`, and the four merged
  Celebration files) are separate containers. The app treats them as distinct songs; it must not merge them.
  The four merged Celebration payloads are **byte-identical music** (`docs/63 §63.1`), which is a tag-level
  duplicate, not a decoding special case.

### 4.7 What the importer hands the rest of the app

One aggregate, so the app does not thread four objects through five call sites:

```cpp
// codec/akao/akao_ff8_import.h
struct Ff8Song {
  Sequence sequence;
  Ff8SongInfo info;                      // offsets/sizes/ids for the census and the debug readout
  std::shared_ptr<const play::AkaoBank> bank;   // collections + instrument sets + drum kit, resident
  config::InstrumentModel instruments;   // 16 melodic + kit, regions mirrored for display
  double playbackSeconds = 0.0, fadeSeconds = 0.0;
};
Result<Ff8Song> importFf8Song(const psf::Program& program, const psf::Tags& tags);
```

`ui/shell.cpp::openSong` gains one branch:

```
identify(program.image, program.value.loadVma) == V3_1
  ? importFf8Song(...) -> seq_, flattened_, playback_.loadWithBank(...) , driverId_ = "ff8"
  : existing path
```

`playback_.load` today locates the FF7 bank itself (`ui/playback.cpp:804-812`); FF8's bank comes from the
import, so `Playback` needs an overload that takes a bank explicitly (it already has an override path for
the FF4/FF5/FF6 replaced banks, so this is a parameter, not a new concept).

### 4.8 Validation plan for the input driver

The bar is the one `docs/02 §2.15` sets for V1_0: a format claim is only accepted with an independent
oracle. Each item below is a gate with a number.

| # | Gate | Method | Pass condition |
|---|---|---|---|
| I-1 | **Corpus opens** | CLI sweep over all 86 `.psf` and all 82 `.minipsf` | exit 0, 168/168; every failure names file, offset, code |
| I-2 | **Structure census** | The discovery algorithm's `Ff8SongInfo` for every song, dumped as JSON | every song: 1 sequence, 16 melodic slots, drum kit count 0 or 128, 1 per-song collection, shared collections found when the psflib is in the chain; 0 anomalies unexplained |
| I-3 | **Decode census: zero unknown** | Walk every track of every song; count unknown reachable bytes like `measureCoverage` | **0 unknown reachable opcodes, 0 desyncs, 86/86 songs fully modelled** (the V1_0 gate's standard, `docs/README.md:7-12`) |
| I-4 | **Track census** | Per song: tracks declared vs tracks with notes, note count, end tick | documented table in docs/62/63; every song terminates at End or a loop point; the >24-track songs' populations established |
| I-5 | **Encode round-trip** | `encodeV3_1` + `measure` overlay + `verifyEncode` for every song | byte-exact for all 86, with the event-coverage percentage reported per song (V1_0's G2 analogue) |
| I-6 | **Bank round-trip** | Parse → model → serialise the instrument set/drum kit/sample-collection records → re-parse | identical structures; every region's articulation id resolves; no orphan records |
| I-7 | **Sample decode** | Decode every articulation to PCM; measure loop seam step vs the FF4/FF5/FF6 precedent (`docs/52`) | no decode failure; loop seam discontinuities counted and compared against the PSX hardware's own behaviour; digests pinned in the test |
| I-8 | **Oracle: pitch/ADSR/voice agreement** | Replay our events into the same register writes and diff against the oracle trace (`scratch/ff8/trace-102.jsonl` format: `k:"c"` core/KON, `k:"v"` per-voice pitch/ADSR/ENVX/SSA/LSA) | for `102`, every KON count per voice and every pitch written matches within the documented tolerance; deviations enumerated, not averaged |
| I-9 | **Oracle: duration** | Render our replayer and the oracle for one loop; compare note onset times and the song length implied by ticks | onsets within one tick's worth of frames; the decoded end tick matches the oracle's tempo/position arithmetic |
| I-10 | **Audio A/B** | Render our player vs PSF-SPU-Player WAV for 3 representative songs (102 strings/piano, 119 brass/rock, 212/409 choir/kit); compare brightness envelope and spectral distance, and null-test the samples path | the two renders are recognisably the same arrangement; the per-region instrument choice is verified by sample identity, not by ear alone |
| I-11 | **Foreign-input refusal** | Feed FF7 songs, SNES ROMs, NES ROMs and truncated FF8 data through `identify`/`importFf8Song` | every one produces a structured error or is identified as its own format; none is mis-parsed as FF8 |
| I-12 | **Re-import of our own export** | Export the corpus with §6 and re-open | byte-exact for native round-trip (sequence + bank); an FF8→FF8 edit round-trips without loss |
| I-13 | **Alias tracks** | Walk every song and assert the alias census: the 11 songs and their alias groups are detected exactly as the census found (215 tracks 9..16 → 0..7; 307 seven; 406 five; 116 three; 208/212a/212b one each), the aliased track's notes are decoded, the walk does not confuse a backward alias jump with a loop, and no track hits the event cap | 11/11 songs match the census; aliased tracks' note counts equal the census's; the variant forward-skip songs (207b/212b/318b) decode to their intended body (not the intro) |
| I-14 | **Use-set census** | For every song compute `used_arts = region_arts ∪ drum_arts ∪ direct_arts` (`docs/62 §9.6.1`) and compare with the reference bank model / `scratch/ff8/bank/ff8_use_set.csv` | 102 matches (direct arts 80/81, 33-art union); 104a matches (direct arts 66..76, 9 direct-only); 106 matches (whole collection direct — 127,360 B reachable only through `A1`; union = shared slot-0 arts + its direct arts); corpus totals: 60/83 payloads with direct arts, 266 direct-only references, 2,187,408 direct-only bytes |

Gate I-3 is the one that must be green before any playback work starts; I-8 is the one that must be green
before the allocator is called faithful. The rest can land as the corresponding code does.

### 4.9 Modules and files for the input driver

| File | Status | Contents |
|---|---|---|
| `core/include/akseq/codec/akao/akao_ff8_import.h` + `.cpp` | new | `Ff8SongInfo`, `Ff8Song`, `importFf8Song`, discovery, census |
| `core/src/codec/akao/akao_seq_v3_1.cpp` | new | V3_1 walk, opcode table, event mapping |
| `core/include/akseq/codec/akao/akao_seq_v3_1.h` | new | version constants + `decodeV3_1`/`findFf8Sequences`/`identify` |
| `core/include/akseq/codec/akao/akao_bank_v3_1.h` + `.cpp` | new | instrument-set/drum-kit/sample-collection parsing into PODs |
| `core/include/akseq/play/akao_bank.h` (+ `.cpp`) | extend | `SampleRegion`, `InstrumentSetEntry`, `regionForProgram`, FF8 bank builder from the parsed PODs, `upload()` of every collection (already there) |
| `core/include/akseq/config/instrument_model.h` (+ `.cpp`) | extend | regions mirrored on `Instrument` for display; no format change to the manifest |
| `ui/shell.cpp` `openSong` | extend | `identify()` branch, `driverId_ = "ff8"`, status/error text via catalogs |
| `ui/playback.cpp` | extend | `load` overload taking an explicit bank |
| `tools/psfinfo/main.cpp` | extend | new modes: `--ff8-open`, `--ff8-census`, `--ff8-bank`, `--ff8-disasm`, `--ff8-coverage`, `--ff8-digest` (mirroring the V1_0 modes, `main.cpp:1240-1346`) |
| `core/include/akseq/codec/akao/akao_seq.h` (+ `.cpp`) | extend | `Track::sharedStreamOf`/`streamStart` for alias tracks; optional `Event` length field if the V3_1 note encoding needs one beyond `duration` |
| `tests/ff8_decode.cpp`, `tests/ff8_bank.cpp`, `tests/ff8_roundtrip.cpp`, `tests/ff8_import.cpp` | new | gates I-1..I-7, I-11..I-14 |
| `tests/ff8_oracle_trace.cpp` | new | gates I-8/I-9 against captured traces (fixture-gated, skip with the FF7 suite's "fixtures absent" convention) |
| `tests/fixtures.manifest` | extend | FF8 fixture names/sizes/SHA-256 (the files stay uncommitted, D13) |

---

## 5. FF8 playback design

### 5.1 Route, and exactly what must match the driver

**Route: native replayer in `play/`** (D-FF8-1). What must match the real driver, in priority order:

1. **Which voice a note sounds on** (the allocator). This is the difference a listener hears as a cut
   release tail or a stolen note.
2. **The envelope a note gets** (articulation base + region tweak + sequence edits).
3. **The pitch a note plays at** (articulation unity key/pitch multiplier + transpose/tuning + slides).
4. **The effects in force** (per-track vs per-voice: reverb send, LFOs, pitch mod, noise).
5. **Timing** (tempo law, tick→frame, loop wrap).

What need not match: the driver's own CPU-side bookkeeping, its RAM layout, its loading order, and anything
about the game EXE. The oracle trace is the referee for 1-4; the container's `length` tag and the oracle's
tempo state are the referee for 5.

The engine to extend is `play::Player`. It already has: a cue timeline applied in a fixed within-frame
order (`player.h:711-800`), a full SPU chip (`chip_`), per-voice pitch/volume/envelope state, a tempo map,
loop/seek state replay, and two existing mechanisms where one *track* owns more than one voice. The FF8
change is to make voice ownership **per note**, chosen at note-on.

### 5.2 The allocator: one seam, two policies (plus a debug fallback)

**Alias tracks are ordinary tracks here.** An alias track has its own program, pan, volume and note stream
(§2.6a), so once the decoder has produced its events it needs no special player treatment: it competes for
voices like any other track. What it does mean is that songs can have up to **32 simultaneous parts against
24 voices**, which is precisely the pressure the allocator exists to resolve, and that the same note may be
requested by two tracks at the same instant (a doubled layer), which a per-note allocator handles naturally
and a one-to-one map cannot.

```
struct VoiceRequest {
  std::uint8_t track;        // source track
  std::int32_t key;          // the note's key (after transpose/tuning, before pitch register)
  std::size_t program;       // FF8 instrument slot in force
  std::uint8_t priority;     // resolved by policy; 0 = default
  bool legatoOrSlur;         // must reuse the sounding voice rather than allocate
  bool releaseRetrigger;     // the previous note on this track is in release
};
struct VoiceBinding {
  std::uint8_t track;        // who owns it
  std::int32_t noteId;       // monotonic note id, so a note-off cannot release the wrong note
  std::size_t articulation;
  std::int32_t key;
  std::uint64_t startedFrame;
};
class VoicePool {
  std::array<VoiceBinding, 24> bindings_{};
  // policy hook:
  int allocateOneShot(const VoiceRequest&, const std::array<bool,24>& voiceBusy,
                      const std::array<int,24>& voicePriority) noexcept;
  std::array<int, 24> priorityOfVoice_{};
};
```

Two product policies behind `PlayerOptions::allocation`, plus one debug-only fallback:

| Policy | Driver | Rule |
|---|---|---|
| `OneToOne` | FF7 default | track N prefers voice N; keep today's behaviour exactly |
| `OneToOneWithReleaseAlternation` | FF7 with `0xF8`/release alternation | today's behaviour exactly |
| `LowestPriority` | **FF8/FF9** | **lowest-numbered free voice; else steal the voice with the lowest live envelope level (quietest); else drop the note and report.** The rule is measured, not guessed — see §5.3 |

The existing `0xF4` overlay and `0xF8` alternate machinery stay as they are for FF7 and become *policy
features*: for FF8 they are either absent from the corpus or implemented as special allocations, per docs/63.

**What must move from per-track to per-note/per-voice state.** Today these are per-track vectors indexed by
track and used to restore modulation/slide base values:

* `voiceBasePitch_`, `voiceBaseLeft_`, `voiceBaseRight_` (`player.h:1113-1115`)
* `altVoiceBasePitch_`/`altVoiceBaseLeft_`/`altVoiceBaseRight_` (`:1121-1123`)
* `lastNoteVoiceOfTrack_`, `nextNoteUseAlternateOfTrack_` (`:989-991`)
* the pending-layer key/voice arrays (`:979-981`)

For FF8 they become per-voice state (`std::array<VoiceState,24>`), because a track's two live notes are on
two different voices with two different pitches, and the currently sounding note on a track is no longer a
single value. The modulation state (per track: vibrato rate/depth/delay/shape, `player.h:1032-1100`) stays
per track — the driver's LFO is a track property even when the voice changes — but its *application* target
becomes "the voice(s) currently bound to this track", which for FF8 is usually one, and can be more than one
during a release overlap.

**Determinism.** The allocator must be a pure function of (cues applied so far, pool state). That is what
makes seek/loop replay (`applySeek`, `resetToLoopStart`, `player.h:835-848`, which replay cues to restore
state) work unchanged: replaying the same cue sequence must reproduce the same binding map. It also makes
the allocator testable without audio: feed a synthetic note stream, assert the binding sequence.

**Refusal to allocate is a reported event, not silence.** If every voice is busy and the policy says "do not
steal" (e.g. all 24 are protected), the note is dropped and counted, as `overlayVoicesRefused_` does today
(`player.h:507-509`). FF8's 32-track songs will make this number interesting; it must be visible in the
transport/debug readout, never silently zero.

### 5.3 The priority rule — FOUND in the driver (docs/64)

The allocator is no longer a guess. Read from the driver's low-level layer (`docs/64`; addresses below are
base-image VMA):

* **The voice table is `0x80073CB0`: 24 entries x 8 bytes.** Entry `+0x04` is a **signed 16-bit priority**:
  `0` = free, `0x7FFF` = active/just allocated, and a value in between = a released voice whose tail is still
  ringing.
* **Allocation `0x80015FE0`**: a track requests a voice (its `track+0xF8` dirty word is nonzero). The
  allocator takes the **lowest-numbered free voice** (the first entry with priority `0`), writes `0x7FFF`,
  and stores the index in `track+0xF4`.
* **No free voice: steal `0x80015F4C`.** It scans `v = 0..23` and keeps the **smallest signed priority,
  strictly less than `0x7FFF`, first minimum wins** (so equal priorities break to the **lowest index**). If
  the best is still `0x7FFF` — **every voice owned by an active track** — it returns `24` ("nothing
  stealable"); the player sets its "no voice" flag and the **note is dropped**, never force-played. When a
  victim exists, `0x80016280` walks both 32-track arrays and sets `+0xF4 = 24` for every track referencing it,
  then the caller re-programs the stolen voice from the new track's register cache.
* **Only released voices are stealable.** Active voices are stamped `0x7FFF`; a held note is never cut by the
  allocator. The "pressure" the user hears is released-tail stealing, which is why the trace sees only a
  handful of steals per dense song (12 in 203, 67 in 407, 1 in 409 over 30-60 s, `docs/63 §63.6.3`).
* **Reserved voices** (`FE 10/11/1D/1E`): a track whose reserved bit is set skips the free-pool scan and keeps
  **voice index = its track index** (`track+0xF4 = trackIndex`); zero retail events use this.
* **Priority lifecycle `0x80016344` — there is no decay arithmetic at all.** `0x8003E4C4` reads the
  driver's SPU-register mirror (base `0x8006699C`, 16 bytes/voice) and copies each voice's **current envelope
  amplitude (ENVX)** into the voice table's priority field. So: free = `0`; allocated/active = `0x7FFF`;
  after release the priority **becomes the live ENVX** and falls exactly as the SPU envelope decays; at `0`
  the voice is reclaimed. **Steal picks the minimum signed value = the quietest/most-decayed voice.** There
  is no volume, expression or musical-importance weighting — "lowest priority" is audibility, which is the
  user's description taken literally.
* **Voice table `+0` is an owner-player pointer** (`0x800772F8[voice]`); the steal helper `0x80016280` walks
  the two track arrays and sets `+0xF4 = 0x18` for every track referencing the victim, then the caller
  re-programs the stolen voice.
* **A track keeps its voice** (`track+0xF4`) across its notes until the voice is stolen. A full store-watch
  over the image shows the **only writers** of `track+0xF4` are: init `0x80014B2C` (0x18), stop-all
  `0x80017354` (0x18), allocator `0x800160F4`/`0x800161B0` (the voice index) and steal `0x800162A4` (0x18).
  The note path never writes it. **Voice changes happen only by stealing**, and the stolen track reallocates
  on its next note — the precise form of "notes on a track don't necessarily stay on the same hardware
  channel".
* **Two players share the 24 voices**: the BGM track array `0x80070D60` (32 x 0x110, player state
  `0x80074F08`) and a second/SE player (`0x80072F70`, state `0x80075028`), whose table initialises
  **12 voices with `+0xF4 = 12..23`**. The exact indexing of the second player is the one remaining allocator
  open item (docs/64). Reserved-voice commands (`FE 10/11/1D/1E`) let a track claim a reserved index before
  the free-pool scan.

**Remaining uncertainty (small, and not blocking):** the second player's 12-voice indexing. There is **no
decay function to calibrate** — the priority *is* the rendered envelope level, which the replayer already
computes. The ageing pass (`0x80016344`) is what produces that: owned voices get `0x7FFF`; unowned voices get
their live `ENVX`; a voice still referenced by any track stays `0x7FFF`; at `0` it is reclaimed.

**Implementation spec** (this is now the product rule, not a fallback):

```
struct VoiceSlot { std::int16_t priority = 0;      // 0 free, 0x7FFF active, else current ENVX
                   std::uint8_t owner = kNoTrack;  // track currently holding it
                   std::uint16_t envx = 0; };      // the level the priority mirrors
struct TrackVoice { std::uint8_t voice = kNoVoice /*24*/; };
allocate(track):
    if track.voice < 24 and slot[track.voice].owner == track: return track.voice   // affinity
    for v in 0..23: if slot[v].priority == 0: claim(v, track); return v            // lowest free index
    victim = argmin_v(slot[v].priority) among v with 0 < priority < 0x7FFF         // quietest voice
    if victim exists: recordSteal(victim, from = slot[victim].owner); reset(victim);
                      tracks[from].voice = 24; claim(victim, track); return victim
    ++allocationFailures_; return kNoVoice                                         // note dropped + reported
onNoteOn(v):   slot[v].priority = 0x7FFF;
perFrame():    for active-or-releasing voices: slot[v].priority = clamp(renderedEnvLevel(v), 1, 0x7FFE)
               // released voices fall naturally; at 0 the slot is free again
```

The priority is therefore **the replayer's own rendered envelope level**, which it already computes for the
transport meters (`Player::voiceLevel`). No driver-internal state has to be modelled, and the rule is
deterministic and seek-safe.

**The oracle comparison becomes stronger than planned:** the trace records `ENVX` per voice
(`k:"v"`), so P-1 can compare **our rendered envelope level per voice against the trace's ENVX at the same
ticks**, in addition to the KON → voice-index match. A wrong priority shows up as a wrong ENVX ordering
before it shows up as a wrong voice assignment.

### 5.4 Per-note voice state and the note lifecycle

A note's lifecycle, and what changes:

| Phase | Today (FF7) | FF8 |
|---|---|---|
| note-on | cue → track's voice; pitch from articulation + key + track transpose/tuning; envelope composed from `adsrOfTrack_` | cue → **allocator chooses voice**; articulation/region chosen by key; envelope composed from **articulation base + region overrides**; pitch from articulation; region volume applied |
| held | modulation applied to the track's voice(s) | applied to the voice(s) bound to the track; if the track has two live notes, both |
| tie/slur | retune the sounding voice; a tie extends the note-off | **slur is a per-note latch**, not a bracket: `CC` sets the join bit before a note, the scanner clears it at the next **rest**; a tie extends the note-off exactly as FF7's does |
| note-off | release the track's voice; the voice remains "owned" until silent | **release the note's voice; the track KEEPS it** (`track+0xF4` is not cleared), the voice's priority becomes its live `ENVX` and it becomes stealable as the tail decays (§5.3). A re-key by the same track reuses its voice while it still owns it |
| steal | FF7 alternates by policy; no stealing in the one-to-one path | the allocator steals the **quietest released** voice when the pool is full (active voices are never stolen); when nothing is stealable the note is dropped and counted. The victim's track loses its voice (`track+0xF4 := 24`) and reallocates on its next note |
| plain-note length | key-off at `delta - 2` unless slur/legato | **same cut, same flag word**: `track+0x9A & 5`, next-event-is-tie test (`docs/64` note path); explicit-length notes carry their own length; `D0`/`D1` are inert |
| re-key on same track | stops/retunes the previous voice | allocate a new voice; the previous note's release continues |
| reverb send | per-track flag → the track's voices' EON bit | per-track flag → all voices currently bound to the track |
| noise/pitch-mod bits | per-track flags → the track's voice | same, for the bound voices |

The `CueRecord` already carries `voice` (`player.h:361`), so the debug/trace surfaces keep working and gain
meaning: for FF8 the `voice` field becomes the allocator's answer rather than `track`.

### 5.5 Envelope composition at note-on

The driver's actual model is **stateful seeds plus per-note region overrides behind three gates**
(`docs/62 §9.3`, transcribed in §4.4). The player must implement exactly that, not a per-note recomputation:

1. **At program change**: seed per-track state `artSample`, `artLoop`, `ADSR1 = art.ADSR1`,
   `ADSR2 = art.ADSR2` — this is the existing `adsrOfTrack_` behaviour, extended to hold the two art halves
   as raw 16-bit seeds rather than eight AKAO fields.
2. **At each note/voice setup**: select the region for the key, then apply, with the gates from
   `track+0x30` (`docs/62 §9.3`):
   * if `!(flags & 0x100)`: `ADSR1 = (ADSR1 & 0x80FF) | (region.attackRate << 8)`;
   * if `!(flags & 0x800)`: `ADSR2 = (ADSR2 & 0x201F) | (region.sustainRate << 6)`;
     else `ADSR2 &= 0x3FDF`;
   * OR the sustain-mode mapping `3 -> 0x4000`, `5 -> 0x8000`, `7 -> 0xC000` into bits 14-15;
   * if `!(flags & 0x1000)`: `ADSR2 = (ADSR2 & 0xFFE0) | (region.releaseRate & 0x1F)`;
   * `ADSR2 |= (art.ADSR2 & 0x20)` — the art contributes only bit 5 per note;
   * region volume `0 => 1.0`, else `value/128`, into the region-volume state (`track+0x10A`).
3. Apply the region volume and the track's `0xA3 Volume` / `0xA8 Expression` as the player already does
   (`gainOfTrack_`, `player.h:996`); whether region volume multiplies or replaces is **[U-4]**, and the
   default in the implementation is multiply (the safe reading) with a test naming it.
4. Sequence ADSR field edits (`0xAD..0xB2`, `0xB7/0xBB/0xBF`) **patch the track's `+0x106`/`+0x108` u16
   fields directly and set the matching track gates**, then the voice is re-programmed (`docs/64 §6.8`):
   `AD`=attack byte bits 8-14, `AE`=decay bits 4-7, `AF`=sustain level bits 0-3, `B7`=attack mode,
   `B1`=sustain rate, `B2`=release rate, `BB`/`BF`=sustain/release mode, `B0`=AE+AF, `B3`=reset to the
   region/art values. So the sequence layer **wins over the bank** wherever it writes, which is why the
   trace's `B1 63` shows up as `ADSR2` sustain field `0x3F` on 102 (§63.5.6) — the Q3 case is explained, not
   a mystery: the ADSR commands are the missing half.
5. Write the two SPU half-words at note-on (`chip/spu_adsr.h`).

Because two notes of one track can select different regions, the player captures the **composed register per
note** for the voice, while the track keeps the seed/edit state. A replayer that recomputes `ADSR2` from the
art base every note will disagree with the driver after the first note (the resonance between the art base,
the region bytes and any ADSR command is state, and the trace's `0x3F` case is the proof).

### 5.6 Pitch

FF8's pitch is computed by the driver (`0x8001B690`) as `base = pitchTable[reduceToOctave(note - unityKey)]`
times the articulation's **pitch multiplier** (`art+8`: positive `1 + raw/32768`, negative
`u16(raw)/65536`), then octave shifts and the volume/expression scaling (`docs/61 §61.4`, `docs/66 §6.3`).
That is a multiplier on a 12-entry semitone table, **not** the exponential `4096 * 2^(delta/12)` formula the
FF7 bank helper uses (`AkaoBank::pitchFor`, `akao_bank.h:228-239`). The two are equivalent only if the table is
exactly `4096 * 2^(k/12)`; the plan requires the player to implement FF8's law (or to prove the FF7 helper
equal to it in the P-2 gate) and to apply transpose (`0xC0`) / tuning (`0xD8`) / slides where the driver does.

A note's pitch is captured at note-on into the **assigned voice's** base, and modulation is applied per step
against it — so `voiceBasePitch_` becomes per-voice, as §5.2 says.

For the **output driver** this is a writer-side constraint: the bank builder must choose each articulation's
`unityKey` (a multiple of 12 in the measured data) and `pitchMultiplier` so that the source sample's natural
rate and tuning land correctly. The FF7 bank's base-pitch table (`basePitchTableFor`, `akao_bank.h:583`) is
the *inverse* problem and cannot be reused directly; the builder computes the ratio and writes it.

### 5.7 Effects: per-track, per-voice, or chip-global

The classification below is what the player must implement; which FF8 songs use which is the census
(docs/63). **All of them must be supported** — the user's instruction — even where the corpus is sparse,
because the output driver has to emit them.

| Effect | Scope in the player | FF8 input | FF8 output |
|---|---|---|---|
| volume / expression | per track | decode; lane | emit |
| pan | per track | decode; lane | emit |
| ADSR field edits | per track, patching the composed register and setting the track gates | decode; §5.5 | emit |
| vibrato / tremolo | per track, applied to bound voices; **LFO shapes 1..12 are byte-identical to FF7's `lfo_forms.h`** (`docs/64 §8.4`, `docs/63 §63.4.6`); **shapes 0, 13, 14, 15 are FF8-only**, and shapes 0 and 14 are used by the retail set, so they are carried as FF8 data | decode; the FF7 measured laws are reusable for shapes 1..12; 0/13/14/15 use FF8 tables | emit |
| vibrato/tremolo/pan-LFO **depth fades** (`DD`/`DE`/`DF`) | per track, same three lanes | decode (0 retail events); `docs/64 §6.4-6.6` | emit |
| pan LFO / panbrello | per track | decode; banded lane already exists | emit |
| pitch slide / bend | per track (applies to the sounding voice) | decode; PitchWheel lane | emit |
| transpose / tuning | per track | decode | emit |
| **per-pitch-class transposition (`FE 1C`)** | per track, at note-on (12-byte table) | decode; `key += table[key % 12]` | bake into the note keys (no FF7 equivalent) |
| pitch modulation (PMON) | per voice bit, driven per track | decode; the chip already models NON/PMON; `D2/D3` are its delayed/toggle variants | emit |
| noise (NON + clock) | chip-global clock + per voice bit | decode; `CE/CF` delayed off/toggle | emit |
| reverb on/off/depth/fade | per track send + chip unit | decode; per-voice EON already implemented | emit |
| overlay voice / alternate voice | special allocations | **FF8 has no overlay opcode; alias tracks provide the layering** (§2.6a). The second sequence player (SE/alternate) is a separate concern and does not affect BGM songs | emit an alias track for an FF7 overlay; native FF8 output preserves its own alias structure |
| per-note expression fade (`FE 19`) | per note within a track | decode; the fade restarts at each note start (`docs/64 §6.7`) | emit where target supports (FF7 has per-track expression fades only) |
| reserved voices | allocator input | decode if present (0 retail events); reserved track keeps voice index = track index | emit where target supports |
| drum kit switch | per track | decode; the kit is per song and variable-length (`drum_ptr + note*8`) | emit |

The FF7 engine already implements every row in column 3 except alias tracks (new track concept), the
per-pitch-class transposition, and reserved voices (nothing today).

### 5.8 ARAM, sample residency and the "dynamic loading" model

Measured: the PSF boot hook (`0x800B0088`) loads the two shared collections and the song's own collection
**before starting the sequence**. So for playback the model is:

* the resident set for a song = the two shared collections (when the psflib is in the chain) + the song's
  own collection;
* "dynamic loading" in the user's sense is **per-song**, not per-frame: each song brings its own bank and
  the driver reuses/overwrites ARAM between songs. That is why 86 songs can total far more than 512 KiB and
  each still plays.
* what the app must do: `AkaoBank::upload()` already writes every collection to its declared SPU destination,
  with overlap resolved in upload order (the FF7 One-Winged-Angel case is the precedent, `akao_bank.h:86-124`);
  the FF8 order must be **shared first, song last** so the song's records win, matching the driver's cache
  override (§4.4).
* the ARAM meter reports the resident set against 512 KiB, and the song's own overlay size is a separate
  figure because the FF8 overlay is a fixed 0x70800-byte container — **an output-driver budget** (§6.2).

If docs/64 finds any mid-song load (an SPU transfer inside the song), the trace will show it as SSA/NAX
changes or a burst of SPU writes at a frame that is not t=0; the player would then need a "sample upload
event" cue. The plan keeps an `[U]` for this rather than building it speculatively.

### 5.9 What the UI gets: per-track and per-note metadata

The user's own framing is that the channel is not the track, so the UI must make that visible without
turning the arrangement into a wire chart:

* **Transport / channel strips**: already drive off `soundingVoices()`/`voiceLevel()` per voice
  (`player.h:259-333`); for FF8 they keep meaning voices, and that is correct.
* **Track rows**: add a read-only "voice(s) now" cell — the voices currently bound to the track, e.g.
  `7` or `7,19` — sourced from a new `Player::voicesOfTrack(track)` returning a small fixed array. This is
  the honest answer to "notes on a track don't stay on the same hardware channel".
* **A voice-allocation view** (new, and now a *real* view rather than a debugging aid): a 24-lane
  timeline showing which track owns each voice over time, with **steals drawn as events** (the victim track
  losing its voice and the requester taking it), plus a per-track "voice changes" count. Because the rule is
  measured (§5.3), the picture can be checked against the oracle's per-voice trace, so it doubles as a test
  oracle and as the feature that makes the user's channel-priority description visible. It can be a tab or a
  dialog, mirroring the existing cue trace (`docs/47`).
* **Instrument/Sample panes**: show the 16 slots and, per slot, its key regions (low..high → sample name).
  This is the visible form of the multisample model, and it is what makes the mapping modal honest about
  what an FF8 instrument is.
* **ARAM pane**: already driver-aware; add the shared-vs-song split (§5.8).
* **Status/errors**: "FF8 song: 26 tracks, 24 voices, 512 KiB ARAM, 13 regions" as one line in Song Info,
  the same shape docs/34 established for FF7.

### 5.10 Seek, loop, pause and the trace

Seek and loop already work by replaying cues to the target frame (`applySeek`, `resetToLoopStart`,
`player.h:835-848`). Per-note allocation does not change that, provided:

* the allocator is deterministic (it is, by construction: pure function of cue history);
* the allocator's state is reset with the rest of the per-voice state on a seek/rewind (add it to the same
  reset block, and a test that seeks into the middle of a dense passage and asserts the same bindings as a
  linear render);
* the cue trace records `voice` from the allocator, so an A/B of linear vs seeked playback can compare
  voice assignments as well as notes.

### 5.11 Validation plan for playback

| # | Gate | Method | Pass condition |
|---|---|---|---|
| P-1 | **Allocator agrees with hardware** | Predicted KON → voice index vs the oracle trace, sampled songs (102 first, then the dense >24-track songs); steals compared as events; the trace's `ENVX` per voice compared with our rendered envelope level | 100% of KON edges match on the sampled songs; no steal in our run absent from the trace; the tie-break (first minimum = lowest index among equal ENVX) and the "active voices are not stealable" rule both hold |
| P-2 | **Pitch register agrees** | Compare our `voicePitch()` per keyed voice against `k:"v"` pitch in the trace | every note within the documented tolerance (the position quantisation of the SPU's pitch register), no octave errors; region/pitch-multiplier resolution exact |
| P-3 | **Envelope agrees** | Compare our composed ADSR1/2 fields at note-on against the trace's adsr1/adsr2, and the envelope level trend | the composed values match for the region and ADSR-command cases (102's `B1 63` → `ADSR2` sustain `0x3F` is the reference); no per-note recomputation drift |
| P-4 | **Note timing agrees** | Compare note-on frames with the oracle's KON frames for one full loop of a song, **at both candidate tick constants** | within 1 tick's worth of frames for every note at the winning constant; end/loop tick equal; the constant is recorded |
| P-5 | **No dropped notes** | Count notes requested vs keyed, per song | zero unexplained drops; any allocator refusal counted and reported |
| P-6 | **FF7 regression** | Full `ctest` gate suite (the FF7 policy untouched) | every existing test green, cue traces byte-identical for the FF7 oracle songs |
| P-7 | **Determinism / seek** | Linear render vs seeked render of the same window; two renders of one song | identical binding sequence, identical PCM; `spu_determinism`'s standard |
| P-8 | **Audio A/B** | Render vs PSF-SPU-Player WAV for 102/119/409 | spectral distance bounded, no gross timbre mismatch, the per-region selection audible on string/piano passages |
| P-9 | **Budget readout** | ARAM figures and voice counts for all songs | resident bytes and max active voices reported for every song; over-budget flagged, not prevented |
| **P-10** | **Tick calibration (U-23 → factor)** | Reproduce the census calibration: 908's 55 s end times and 102/208/213 loop periods, both models against the oracle and the PSF `length` tags | the file's 240-family law is pinned as the product timing; `oracle = product × 250/240` reproduces the four calibration cases to 0.1-0.3%; `ff8TickRateScale` is wired through transport/fades/loop/export-tempo writer |
| **P-11** | **Direct-art playback** | Songs whose playback depends on `A1` direct arts (106, 901, 102 art 80) | every direct art sounds with its own sample and raw art envelope; the use-set report matches the census (I-14) |

### 5.12 Modules and files for playback

| File | Status | Contents |
|---|---|---|
| `core/include/akseq/play/voice_alloc.h` + `.cpp` | new | `VoiceRequest`, `VoiceBinding`, `VoicePool`, the two product policies plus a debug fallback, pure-function allocator |
| `core/include/akseq/play/player.h` + `core/src/play/player.cpp` | extend | per-voice note state, `voicesOfTrack`, allocator integration, FF8 envelope/pitch composition, version-aware tempo divisor, `PlayerOptions::allocation`, `PlayerOptions::tempoDivisor` |
| `core/include/akseq/play/akao_bank.h` + `.cpp` | extend | region lookup, FF8 bank builder, drum kit, upload order |
| `core/src/play/akao_bank_ff8.cpp` | new | build `AkaoBank` (+ sets/kit) from the codec's parsed PODs; measurement/report helpers |
| `ui/shell.cpp`, `ui/song_panel.cpp`, `ui/instrument_panel.cpp` | extend | voice(s)-now cell, 16-slot + region display, ARAM split |
| `core/include/akseq/view/*` or a new dialog | maybe | voice-allocation view (Phase 5, optional) |
| `tests/ff8_player.cpp` | new | P-1..P-7 synthetic + fixture tests |
| `tests/ff8_oracle_trace.cpp` | extend | P-1..P-4 against captured traces |
| `tools/psfinfo/main.cpp` | extend | `--ff8-render`, `--ff8-voice-trace`, `--ff8-aram` |

---

## 6. FF8 output driver design

The output driver answers the user's final goal: *"we're eventually going to output to FF8's sound system in
PSF."* It has five pieces, and one large de-risking fact discovered by the Lead's recon:

> **An FF8 song is a data-only overlay plus `_lib=ff8.psflib`.** The sequence, the instrument bank, the drum
> kit and the per-song sample collection all live inside the song's 0x70800-byte overlay at VMA
> `0x80100000`; the game's own driver lives in the psflib. So an FF8 MiniPSF is **exactly the same shape as
> an FF7 MiniPSF**: a small container whose program is our generated overlay, plus a `_lib` tag naming the
> user's psflib. **The app never needs to contain, copy or emit the copyrighted driver**; it writes only its
> own data and a reference to a file the user already has.

That means the output driver is implementable without any legal dependency on the driver binary, and the
psflib is needed only to *play* the result (and, during development, to validate against the oracle). The
alternative considered and rejected: patching the user's psflib data area in place (destructive, and it
would make one exported song at a time), or assembling a self-contained PSF that embeds the base EXE (D9
forbids distributing it; a local user-generated file is technically possible but unnecessary because the
MiniPSF route is what the official rips do).

### 6.1 The V3_1 sequence encoder

Mirror `akao_encode.h`'s discipline exactly, because that discipline is what makes editing safe:

* **From the model alone where possible.** Every decoded event carries its opcode byte and raw operands
  (`Event::raw`, `akao_seq.h:90-113`), so a re-encode writes them at their offsets; header fields come from
  `Sequence`; the track pointer table is derived from `Track::offset`.
* **Unclaimed bytes preserved, never invented.** `measure()`-equivalent computes the byte ranges no event
  claims; `encodePreservingSourceV3_1()` copies them from the source overlay. A range overlapping a claimed
  byte is an error.
* **Image-less layout for converted songs.** `layoutImageLessSequence()` (`akao_encode.h:139`) is the
  precedent: lay events out sequentially, build the pointer table, convert index-valued loop/branch
  bookkeeping to byte offsets. FF8 needs `layoutImageLessSequenceV3_1()` because the header size and the
  pointer table origin differ.
* **Opcode coverage is a gate, not a wish.** The V3_1 encoder can only emit opcodes the V3_1 decoder table
  knows; a model carrying an opaque/unknown byte fails encoding with the byte and offset rather than
  emitting it. For an FF8-native round trip this never triggers (gate I-5); for a conversion it triggers only
  if a converter invents an opcode, which is the defect class `akao_seq.h:265-276` documents.
* **Alias tracks are part of the encoder, not an afterthought.** A native round trip preserves the original
  stream layout (raw `FE 06`/`FE 07` operands and the shared range), so the encoder must be able to lay out
  two tracks that address one stream. For an image-less/converted song the default is to **duplicate the
  stream into an independent track** (self-contained, deterministic, larger); emitting a shared stream plus
  a backward jump is an optimisation behind a test that the round trip is byte-equal after re-decode. A
  length-changing edit inside a shared stream is exactly the branch-target hazard `song_edit.h:292-296`
  already refuses for FF7 — the FF8 encoder must refuse or re-lay-out, never silently shift another track's
  jump target.
* **Tempo uses the late divisor** (§4.6): the encoder's BPM→operand conversion and the player's
  operand→BPM must share one function parameterised by version, or an exported song's tempo drifts from
  what the editor showed.

Deliverables: `codec/akao/akao_encode_v3_1.{h,cpp}` plus a V3_1 `OpcodeInfo`-style table accessor, and
`tools/psfinfo --ff8-encode/--ff8-roundtrip`.

### 6.2 The instrument-bank builder (16 melodic slots + drum kit)

Input: `config::InstrumentModel` (the user's instruments and their sample assignments) + the playable
`AkaoBank` (the source samples). Output: the 16-instrument set and the kit, in FF8's 8-byte record layout
(§4.4).

Rules, and the reasons:

1. **Slot assignment.** The source's program numbers are compacted into FF8's 0..15 in a deterministic order
   (first appearance in the source sequence, or the order the mapping modal presents), and the sequence's
   program-change operands are rewritten to the FF8 slot. A source with >16 distinct programs is *split into
   instrument groups by track*: each group gets a 16-slot set and the sequence's program changes continue to
   address 0..15 — this is the FF8-native way to exceed 16 instruments in a song (and the reason a "one
   program map per song" model is enough). If a single track needs >16 distinct programs, that is a stated
   loss (see §7's loss list), with the count reported.
2. **Region synthesis per instrument.** Default: **one region, key 0..127**, articulation = the assigned
   sample — the user's explicit instruction for imports ("assign one sample per instrument by default").
   When the target is an FF8→FF8 edit, the regions are preserved verbatim. When the user has assigned
   several samples to one instrument in the catalog (the list exists today), the builder *may* create
   regions by key split, but only when the user asks: the default is one region because that is what
   preserves pitch behaviour without inventing a split.
3. **Region envelope bytes.** From the source articulation/sample's envelope, reduced to the four region
   fields via the driver's composition in reverse (§2.4): the builder must choose `attackRate`,
   `sustainRate`, `sustainMode`, `releaseRate` such that
   `compose(articulationBase, region) == the source envelope` as closely as the FF8 format allows, and
   report the residual. FF7's articulation ADSRs are already PSX ADSR1/2, so the composition is nearly
   lossless for the base bits; the loss is the mask (ADSR1's bit 15 and ADSR2's bits 5-13 are not region
   fields — they stay from the base articulation).
4. **Drum kit.** A source whose percussion is expressed as drum programs/notes (FF7 kits via `0xEC`, FF8
   kits, SNES slot maps, NES kick) becomes FF8's drum table: **one 8-byte record per key up to the highest
   used key, then a 4-byte zero pad** (the on-disk table is variable-length, `docs/62 §5`), not a fixed 128.
   Map the source's drum keys to kit keys (GM note numbers first, since the catalog carries them,
   `instrument_model.h:54-61`), fill `artID/relUnityKey/attenuation/pan` from the source, and derive the four
   envelope fields the same way. Songs with no percussion get no kit (`drum_ptr = 0`, 8 of 86 official songs).
5. **Volume.** The region's volume byte has no direct FF7 equivalent; the builder uses neutral unless the
   source has a documented per-sample level, and reports it.
6. **16-slot ceiling is a first-class conversion constraint.** It is the single largest source of loss when
   importing FF7 (128 programs) and must be reported in the export dialog and in the report file (see §7.6).
7. **Articulation capacity: the writer owns the collection's `startArt`.** The measured corpus uses
   `startArt = 64, nArts = 32 or 64`, but the loader is generic (`globalTable[startArt + i]` into a
   128-entry table), so a generated collection can legitimately use **`startArt = 0` and up to 128
   articulation records** — and because the boot order is shared-then-song, a song collection at startArt 0
   shadows the shared patch, which is harmless for a self-contained generated song. The design choice is
   therefore: **emit `startArt = 0, nArts = N <= 128`**, which lets a converted FF7 song carry up to 128
   samples instead of 64. This must be validated against PSF-SPU-Player in Phase 3 (a gate, not an
   assumption); if the oracle rejects it, fall back to the measured `startArt = 64, nArts <= 64` and report
   the tighter cap. Either way the hard bounds are **≤128 arts** and **≤0x3FF80 sample bytes**.
8. **The sample-selection input is the USE-SET, not the structure.** The set a song actually plays is
   `used_arts = region_arts (FE 14-selected slots) ∪ drum_arts ∪ direct_arts (A1 operands; FE 0A has zero
   events)` (`docs/62 §9.6.1`). Measured over the corpus: **60 of 83 payloads name at least one direct art;
   59 payloads have direct-only arts (266 references / 2,187,408 B = 14.4% of all referenced song-bank
   bytes)**; a region/drum-only walk under-imports **62 of 86 documents**. The `A1` operand is the art id
   verbatim, and `FE 14` operands `0x00..0x0A` are slot indexes — no threshold to guess. Shared id 5 is
   reached by 43 songs (all 12 samples), id 0 by 3 documents. The bank builder, the importer and the export
   report all consume that union; a direct art is re-expressed in the output as a **one-region instrument**
   (art base envelope, no overrides), which is lossless because the art carries envelope, tuning and
   addresses. Reference CSV: `scratch/ff8/bank/ff8_use_set.csv`; JSON: `use_set.json`.
9. **A ready-made reference model exists and the importer should follow it.** `scratch/ff8/bank/` has
   `bank_schema.json` (draft-07, `format: ff8-akao-bank`, `model_version: 1`), a fully populated
   `bank_model_102.json` (descriptor, sequence, 16 slots, kit, 64 arts/22 samples, both shared collections,
   use-set, `adsr_model`/`playback_model`), `BANK_SCHEMA.md` (field semantics and validation notes) and
   `gen_bank_model.py` (whose `parse()` is the reference reader for the C++ importer). The plan's C++ model
   (§4.4) is that JSON's typed shape; use it for the census/gate comparison rather than re-deriving the
   format a third time.

### 6.3 The sample-collection builder (PCM → PSX ADPCM, ARAM allocation, records)

Input: the source `AkaoBank` articulations (decoded PCM, loops) or the source's own PCM (WAV/PKF-style
banks). Output: one sample collection in FF8's layout (§4.5).

1. **Decode every selected sample to PCM.** Already exists: `decodeSpuAdpcm` for PSX sources, `decodeBrr`
   for SNES, the NES synthesized bank for 2A03, and the instrument model's sample list decides what is
   selected.
2. **Resample to 44100 Hz** when the source is not the SPU's native rate, using `resamplePcm`
   (`akao_bank.h:321`) with loop-aware reads and the loop point snapped to a 28-sample block boundary; the
   pitch consequence is folded into `unityKey`/`fineTuneCents` exactly as the FF6 exact-loop build does
   (`AkaoArticulation::storedRateHz`, `akao_bank.h:60-69`).
3. **Encode** with `encodeSpuAdpcm` (`akao_bank.h:292-312`), which searches all five prediction filters and
   the usable shifts and keeps the lowest squared error measured through the decoder's own arithmetic; every
   sample carries its measured SNR, and the build fails below the floor the FF4/FF5 tests established.
   **Loop source of truth (measured, `docs/62 §6.4`):** the art record's `loopOffset` (`spuDest + art.loop`)
   is authoritative for *where* the loop begins, and the hardware loops when it reaches the sample's
   **END|REPEAT (`0x03`)** block; a one-shot's last block is **END|MUTE (`0x01`)**, every other block carries
   `0x02`, and bit 2 (loop start) is never set anywhere in the corpus. So the writer emits
   `0x02`/`0x03` blocks for a looped sample and `0x02`/`0x01` for a one-shot, plus the record's loop offset —
   and `looped` is derived from `loop != sample` / the END flag, never assumed.
4. **Lay out the collection's ARAM addresses.** Measured (`docs/62 §7`): shared id 0 occupies
   `0x3100..0xA080`, shared id 5 occupies `0xB000..0x2AF40`, **every official song collection is uploaded to
   the same `0x2B000`**, the highest observed sample end is `0x6AF80` (song 215), and the **reverb work area
   is in the `0x79000` class (~28 KiB)**. So:
   * shared collections keep their fixed destinations — they are the psflib's, not ours;
   * the song collection goes at **`0x2B000`**, matching the driver's expectation, and the builder keeps its
     size **≤ 0x3FF80** (the official maximum), which also keeps it clear of the reverb area;
   * the largest official collection is 261,632 B (`0x3FF80`, song 118/201/207a class) and that is the
     **conservative target**; the gap from `0x2B000` to the reverb area (~319 KiB) is headroom that docs/64
     may unlock later, but the plan does not rely on it;
   * if the collection does not fit, the builder **fails with the numbers** rather than overlapping (overlap
     would corrupt the shared strings or the reverb buffer);
   * the destination is written into the header (+0x10) and the loader adds it to both record offsets, so the
     records hold **section-relative** offsets (`docs/62 §7.1`).
5. **Size budget: ARAM is the tighter bound.** The overlay container is **0x70800 = 460,800 bytes** (descriptor
   + sequence + instrument set + drum table + collection header/records + ADPCM), which alone allows about
   440 KiB of sample data; but the playable collection is bounded by **`0x3FF80` = 261,632 B** (the largest
   official song collection, which also clears the reverb area). So the builder budgets against
   **`min(overlay, 0x3FF80)`** — i.e. **~256 KiB** — selects samples that fit (priority: instruments actually
   used by the sequence, then the mapping modal's order), reports what was dropped, and never silently
   truncates a sample. An FF7 bank section (483,216 B) cannot be carried whole, and the report says so per
   song. Note the official corpus's own average unique-sample bytes per song is ~158 KiB, so most real songs
   will fit.

### 6.4 PSF packaging

**The export is a MiniPSF overlay.** Concretely, `exportFf8Song()` writes:

1. a PS-X EXE image whose text is our overlay: header (`PS-X EXE`, PC/SP copied from the user's psflib
   header for fidelity, text VMA `0x80100000`, text size padded to a 2048 multiple per the PSF spec),
   then descriptor at +0x00, sequence at +0x14, instrument set, drum kit, sample collection;
2. a PSF1 container around it: version 1, reserved area empty, zlib-compressed program, CRC-32 over the
   compressed bytes;
3. tags: `_lib=ff8.psflib`, `utf8=1`, `title`, `artist`, `game=Final Fantasy 8`, `year`, `copyright`,
   `genre`, `length`, `fade`, `volume` — the same set the official files carry, with `length`/`fade` from
   the document's playback window (the `ExportTagOverrides` mechanism already exists for the
   host-container defect, `song_edit.h:386-397`);
4. a human-readable export report (counts, budget, losses) — reuse `ExportReport` with new fields.

**Locating the psflib.** The app needs it only to (a) play the exported file and (b) validate during
development. It is found, in order: an explicit setting; the folder of the currently open FF8 set (the
`_lib` filename is in the tags); a search of the user's configured PSF roots. Validation is structural —
file parses as PSF1, text VMA `0x80010000`, text size 0x190800, and AKAO collection headers at
`0x800C0000`/`0x800D0000` — and failure produces a message naming the file and the check that failed.
Without it, the export still *writes* a valid MiniPSF and the app says "plays with ff8.psflib" rather than
refusing; a self-contained option is deliberately not offered (D9, D-FF8-3).

**Why not patch the psflib data area:** it would modify a user asset, allow only one song at a time, and
make the exported file depend on the user's copy having been altered. Rejected.

**Comparison with FF7's export path.** FF7's `exportSong` patches the sequence into the song's own overlay
and re-serialises its container (`song_edit.h:399-405`). FF8-native export uses the same code path shape
(the overlay is replaced wholesale because the bank changes too); non-FF8 source export is a **new
document** (regeneration strategy, `docs/03 §3.3`), not a surgical patch. The UI must say which strategy a
given export used, as `docs/03` already requires.

### 6.5 The render/export matrix

Which source documents can target FF8, and what is lost. (Detailed conversion rules are §7; this table is
the routing.)

| Source document | Can target FF8? | Bank | Sequence | Loss class |
|---|---|---|---|---|
| FF8 (native) | yes, full | regions/kit preserved | V3_1 re-encode, byte-exact | none |
| FF7 | yes | 128 arts → ≤16 slots/≤128 art ids; one region per instrument by default | V1_0 → V3_1 converter | program compaction, drum-kit remap, ADSR mask; effects mapped 1:1 where names match |
| FF4/FF5/FF6 | yes | BRR → ADPCM; per-song slot map → 16 slots; kit from slot map | SNES AKAO → V3_1 | 16-slot ceiling, echo/FIR → PSX reverb preset, GAIN envelopes → ADSR |
| FF1/2/3 (NES) | yes, and **better than FF7** | synthesized bank → ADPCM; **no octave-copy baking** (multisample/native pitch range) | 2A03 model → V3_1 | pulse/noise approximation unchanged; no high-note baking needed |
| MIDI import | yes (new document) | mapping modal's assignment → 16 slots | GM → V3_1 | percussion via kit; >16 programs per group |
| Empty/new song | yes | default 16-slot template from the FF7 catalog | empty sequence | none |

Export targets from an FF8 document:

| Target | Path | Notes |
|---|---|---|
| FF8 PSF | §6.4 | the product requirement |
| FF7 PSF | §7.2 downgrade | priority off, regions flattened, program changes baked |
| MIDI | `midi::exportMidi` | per-track channels, program from slot, kit on channel 10 |
| SF2 | `sf2::exportSf2` | regions become SF2 key ranges naturally; this is the format FF8's bank maps onto most cleanly |
| WAV | existing render | native player |
| MML | existing `akao::mml` | V3_1 opcode spelling needs the MML module's table extended or a V3_1 dialect |

### 6.6 Modules and files for the output driver

| File | Status | Contents |
|---|---|---|
| `core/include/akseq/codec/akao/akao_encode_v3_1.h` + `.cpp` | new | V3_1 encoder, overlay discipline, image-less layout |
| `core/include/akseq/codec/akao/akao_ff8_export.h` + `.cpp` | new | assemble overlay (descriptor/sequence/set/kit/collection), `exportFf8Song`, report |
| `core/include/akseq/play/akao_bank.h` + new `akao_bank_ff8_build.cpp` | extend/new | instrument-bank builder, kit builder, collection builder, ARAM allocator, size budget |
| `core/include/akseq/psf/psf_file.h` + `.cpp` | extend | `makeOverlayPsf(overlayText, header fields, tags)`; psflib validation helper (`identifyFf8Library`) |
| `core/include/akseq/edit/song_edit.h` + `.cpp` | extend | `exportSong` target-driver parameter; FF8 branch; `ExportReport` FF8 fields |
| `ui/export_dialog.{h,cpp}` | extend | target-driver choice (default: the source song's driver), FF8 budget/loss report |
| `ui/io_dialogs.cpp` | extend | write path for the MiniPSF export, `songPath()` handling |
| `ui/settings` + `config/settings.*` | extend | FF8 psflib location setting |
| `tools/psfinfo/main.cpp` | extend | `--ff8-export`, `--ff8-budget`, `--ff8-validate` |
| `tests/ff8_export.cpp` | new | overlay structure, budget failure, tag overrides, byte-exact round trip |
| `tests/ff8_psf_roundtrip.cpp` | new | write → `loadChain` → `flatten` → re-open, and (fixture-gated) PSF-SPU-Player detection |

---

## 7. Conversion rules

The user's requirements, in their own words, are the acceptance criteria for this section:

> "If we import an FF8 song into FF7, we must not use channel priority, it must be 'downgraded'. We can still
> adopt the ADSR used from all the samples, but the channels need to stick to the tracks they play in unless
> those special effects that swap channels dynamically are used."
>
> "Because FF7 doesn't support multiple samples per instrument, we're probably going to have to bake in
> sample changes into the driver. However, it works the opposite way. If any FF1 to 7 song is imported while
> the FF8 output driver is used, we're going to have to assign one sample per instrument by default. We'll
> leave the dynamic channeling on, but we need to do our best to adapt all previous drivers to FF8's
> equivalents for its output..."

### 7.0 The conversion architecture and its auto-decision rules

**Everything converts through the canonical model, and the target is chosen last.** The existing converters
(`nes_to_akao.cpp`, `akao_snes_v3_convert.cpp`, `akao_snes_v4_convert.cpp`) already work this way for an FF7
target. The FF8 work adds a **target-encoding stage**:

```
source bytes -> source decoder -> canonical Sequence (+ source bank/sample model)
    -> [optional semantic conversion] -> target encoder (V1_0 today, V3_1 new)
    -> target bank builder (FF7 bank / FF8 instrument set + kit + sample collection)
```

For a **non-FF7 source to FF8**, the pragmatic path is: run the existing source→canonical converter with
`multisample = true` (so nothing is baked and high notes are left to the bank, as the NES codec already
counts), then run the **V1_0→V3_1 semantic converter** on the resulting model, then the FF8 bank builder.
Direct source→V3_1 converters are an optimisation, not a correctness requirement, because `toV3_1` is a pure
re-encoding of the canonical model.

**The measured census makes the FF7↔FF8 sequence conversion mostly structural, not semantic.** Because
`0xA0`–`0xCF` is FF7's table unchanged, a V1_0 event in that range copies through with identical encoding;
the work is:

* **re-headering** (0x14 → 0x40, u32 mask, no-bias pointer table);
* **the track/channel model** (FF8's 32 tracks, alias tracks, 16-slot instruments, dynamic allocation);
* **the bank/multisample** (regions, kit, collection);
* **the `0xD0`–`0xE0`/`0xFE` surface** (tempo, meter, fades, jumps/loops, key-split program, reserved
  voices, per-note expression), which is the only genuinely new encoding surface.

That is why §7.1 is mostly "copy, remap programs, build the bank" and §7.2's loss list is short and
enumerable — each loss is a `D0`–`E0`/`FE` feature with no V1_0 counterpart, an alias-layering case, or the
allocator itself.

**Auto-decision rules.** These are the rules the converter applies without asking, in order. Each is a
decision the plan takes now so an implementation does not have to invent policy:

| # | Condition | Action |
|---|---|---|
| A1 | Source has >16 distinct programs | Group instruments into 16-slot sets by track usage (a track's programs stay together); rewrite program operands to 0..15 and **emit them as `FE 14`** (the bank path; `A1` in FF8 means direct art — R-FF8-24); if one track exceeds 16, keep the first 16 by use-count and report each dropped program with its note count. |
| A2 | Any note would exceed `+24` semitones above its articulation root (the SPU's 4x pitch ceiling) | In the FF8 bank, add a region backed by an octave-up copy of the sample (content exactly 2x decimated, per the NES `nesOctaveCopyOf` math, `docs/60`) and root it 12 semitones higher; repeat at +24 if needed. This is **not** sequence baking: it is FF8 multisample used as designed. If the sample budget cannot afford the copy, report the affected notes and leave them pinned. |
| A3 | Source is one-sample-per-instrument (FF7/SNES/NES) | Default bank = **one region, key 0..127**, articulation = the assigned sample, region envelope derived from the source articulation (§7.1.3). |
| A4 | Source is FF8→FF8 | Regions, kit, sample collection preserved verbatim (only the container/sequence is re-encoded). |
| A5 | Source has a drum kit / percussion programs | Emit FF8's drum table (one 8-byte record per key up to the highest used key plus a 4-byte pad); map keys by GM note where the catalog has one, else by the source's own ordering; pieces with no mapping are reported. |
| A6 | Source note count is zero in a track | Track is emitted (FF8 allows empty tracks) but counted in the report; no instruments are assigned for it. |
| A7 | Target is FF7 from FF8 | Allocator-off downgrade (§7.2), region flattening with baked program changes, ADSR from the selected articulation. |
| A8 | Tempo operand survives a conversion | Convert through **semantic BPM**, not through the raw operand: V1_0 divisor 214.9982, V3_1 divisor 218.453333, plus the settled tick calibration constant (U-23/P-10) for every tick→seconds conversion. A raw operand copy is a 1.6% tempo error and is forbidden by the converter's tests. |
| A9 | A source effect has no FF8 equivalent | Report it by name and count; do not substitute a different effect silently. If a *close* equivalent exists (see §7.1.4), use it and mark the mapping as approximate in the report. |
| A10 | The generated overlay exceeds the size budget | Drop samples in a defined order (least-used articulation first, keeping every articulation used by a note), then re-check; if still over, fail with the numbers rather than truncate. |
| A11 | Source is FF7 and a track has `0xF4` overlay in force | Emit an **FF8 alias track** that re-executes the primary track's stream with the secondary articulation as its program (the native FF8 form of the same layering, §2.6a), or, when the target layout cannot share streams, duplicate that track's events with the secondary program baked in. The report states which form was used. |
| A12 | Source is FF7 and a track has `0xF8` alternate voice in force | Map to FF8's equivalent if docs/63 finds one in the `0xD0`–`0xE0` surface; else emit as an alias/doubled track, else report the loss (FF7's alternate voice is a release-tail device, not layering). |
| A13 | Target is FF7 and the source has alias tracks | Model each alias group as (a) an FF7 `0xF4` overlay voice when it is exactly one doubled layer with a shared program layout, (b) a separate FF7 track with baked program/pan when the group fits inside FF7's 24 tracks, or (c) merged notes with baked state when it does not. Rank by fidelity: (b) > (a) > (c); the choice is recorded per group. |
| A14 | Source has more tracks than the target allows (FF8 >24 → FF7) | Merge by the documented rule (`voice = track - 24`), count colliding notes, and offer "drop tracks" as the alternative; never silently drop. |

### 7.1 FF7 → FF8 (the upgrade, priority ON)

**7.1.1 Tracks.** Every FF7 track becomes an FF8 track. FF7's ceiling is 24 and FF8's is 32, so the count
always fits. The allocator is set to the real FF8 rule (§5.3: free-lowest-index, steal-quietest-envelope,
drop-and-report) for the target document (the user: "leave the dynamic channeling on"). The sheet's *stable*
track order is preserved, so the arrangement and the piano roll are unchanged.

**7.1.2 Programs and the 16-slot bank.** FF7 programs 0..127 become FF8 slots 0..15 by rule A1, and the
sequence's program-change events are re-encoded as **`FE 14`** (the instrument-bank path) — **not** `A1`:
in FF8 `A1` selects an articulation directly, so copying FF7's `A1` verbatim would bypass the bank and use the
raw art envelope (`docs/63 §63.4.3`). A track that changes instrument still does so at the same tick. The
per-song bank is exactly the FF8 model: 16 melodic instruments + one kit. The mapping from FF7 program to slot
is deterministic and is reported (the export report lists `program -> slot -> sample(s)`), so a user can see
where each FF7 instrument went. The Instruments tab of a converted document shows the 16 slots with their
source names and the assigned sample. `A1` is emitted only when the converter deliberately wants a direct-art
voice (e.g. re-exporting an FF8 song or a one-sample instrument whose raw art envelope is intentional).

**7.1.3 One sample per instrument, and the ADSR.** The user's explicit default: one region covering
0..127, articulation = FF7's articulation for that program (`articulationForProgram`), region envelope bytes
computed so that FF8's composition (§2.4) reproduces the FF7 articulation's ADSR1/ADSR2 as closely as the
format allows:

* FF7 articulation fields are the eight AKAO ADSR bytes; FF8's articulation record carries ADSR1/ADSR2
  directly (16-bit each), and the region supplies attack/sustain/release/mode;
* choose `attackRate`, `sustainRate`, `sustainMode`, `releaseRate` such that
  `compose(art.ADSR1/2, region) == ff7(ADSR1/2)` for the bits those fields can reach, and leave the rest from
  the articulation base;
* report the residual per instrument (zero for most FF7 envelopes, because the reachable bits are the
  common ones).

The user's "we can still adopt the ADSR used from all the samples" is therefore satisfied at the *sample*
level: each FF7 articulation keeps its envelope in the FF8 articulation record, and the region only tweaks.

**7.1.4 Effects: exhaustive FF7 → FF8 mapping.** "All effects need to be supported" — so this table maps
every V1_0 effect, including the ones the user does not hear in FF8's music, because an FF8 *output* must be
able to represent an FF7 source that uses them. **The measured census changes the shape of this section in
the best possible way**: FF8's `0xA0`–`0xCF` is **FF7's table unchanged** (same opcodes, operands and order),
so for that whole range the conversion is a **byte-identical copy of the event**, not a translation. The
translation surface is `0xD0`–`0xE0` and the `0xFE` space only. What must be re-derived is not the encoding
but the **player's interpretation laws** (LFO rate/depth arithmetic, fade stepping), which are per-driver and
are verified against the oracle (§5.11 P-2/P-3).

| FF7 effect (opcodes) | FF8 target | Fidelity |
|---|---|---|
| volume, expression, their fades (`0xA3`, `0xA8`, `0xA9`) | **inherited opcodes, copied verbatim**; `FE 12`/`FE 19` exist for FF8's own fades | exact encoding; fade stepping law re-checked |
| pan, pan fade (`0xAA`, `0xAB`) | inherited, copied | exact |
| ADSR field edits (`0xAD..0xB2`, `0xB7/0xBB/0xBF`, `0xB3`) | inherited, copied; applied on top of the region-composed base | exact where fields map; report any field the target's composition masks out |
| vibrato (`0xB4/B5/B6`), tremolo (`0xB8/B9/BA`), pan LFO (`0xBC/BD/BE`) | inherited, copied; **LFO shapes 1..12 are byte-identical** to `lfo_forms.h` (`docs/64 §8.4`), so the FF7 laws are reusable for those; shapes 0, 13, 14, 15 are FF8-only data; re-verify depth/rate scaling against the oracle | encoding exact; effect size gated against the oracle |
| vibrato/tremolo/pan-LFO **depth fades** (`DD`/`DE`/`DF`) | inherited, copied — FF7 has the same three depth-fade opcodes with the same field layout (`docs/64 §6.4-6.6`) | exact |
| **per-pitch-class transposition (`FE 1C`)** | FF8-only: a 12-byte signed table applied per note (`key += table[key % 12]`). **No FF7 opcode**: bake the resulting key into the note during conversion and report the table used | lossy in the sense that the articulation changes with it; the sounding notes are exact |
| pitch slide (`0xA4`), octave (`0xA5/A6/A7`), transpose (`0xC0/C1`) | inherited, copied | exact |
| tuning (`0xD8/D9`), portamento (`0xDA/DB`), pitch-mod (`0xD2/D3`), side chains (`0xD4..D7`), fixed duration (`0xDC`) | **retained in FF8 with the same opcode numbers** (`docs/63 §63.4.2`, `docs/64 §6`): tuning is a real handler (`track+0xE6`), `DA/DB` are portamento on/off, `D2/D3` are the delayed/toggle pitch-mod variants, `D4..D7` the side-chain flags, `DC` fixed-duration — copy them, with `DC` dropped for FF8 target (no consumer path in V3.1) | exact for tuning/portamento/side chains; `DC` reported |
| legato (`0xD0/D1`) | **no-op in FF8** — see the legato row below | lossy |
| pitch modulation on/off (`0xC6/C7`) | inherited, copied (PMON) | exact encoding; zero FF8 events, still supported |
| noise on/off/clock (`0xC4/C5/AC`) | inherited, copied | exact encoding; zero FF8 events |
| reverb on/off (`0xC2/C3`) | inherited, copied (1,278 on / 6 off events in FF8) | exact |
| reverb depth (`0xEA`), depth fade (`0xEB`) | FF8 uses **`FE 02`/`FE 03`** for depth: map through the semantic depth value | near-exact; depth unit re-derived |
| overlay voice (`0xF4/F5/F6/F7`) | **no FF8 opcode: emit an alias track (A11)**, secondary program on the alias, primary stream shared | semantic match (FF8's own layering mechanism) |
| alternate voice (`0xF8/F9`) | **no FF8 opcode**: emit an alias/doubled track or report the release-tail loss (the second sequence player is not reachable from a BGM sequence) | possibly lossy |
| reserved voices (`0xFA/FB/FC`) | `FE 10`/`FE 11` allocate/free, `FE 1D`/`FE 1E` use/no-use | near-exact if semantics match; 0 retail events |
| slur (`0xCC/CD`) | FF8's `CC` is a **per-note latch**, so an FF7 slur *span* becomes **`CC` before each joined note**, and the span closes when the scanner hits a rest (`CD` is a no-op) | exact in effect if the note run contains a rest at the span end; otherwise a final `CC` may bleed into the next phrase — quantise by inserting the rest/closing event and report |
| legato (`0xD0/D1`) | **FF8 has a direct equivalent: `FE 1A`/`FE 1B`** (legato on/off, `track+0x30` bit `0x40`, suppresses the `delta-2` cut, docs/64 §6.11). Map FF7 `D0`→`FE 1A`, `D1`→`FE 1B`; never emit `D0`/`D1`/`CD` (no-ops). The tie-extension workaround is only a fallback for a source that uses legato without a matching note | exact (the FF8 driver's own legato path) |
| tie (`0x83..0x8E`) | inherited family; FF8 has plain and explicit-length ties | exact in effect |
| loop (`0xC8/C9`, `0xF0/F1`), jump (`0xEE/EF`), end (`0xA0`) | inherited; `FE 08/09` branch/break and `FE 06/07` jumps also exist | exact for the inherited forms; the FE forms are output-only |
| tempo (`0xE8`), tempo fade (`0xE9`) | **FF8 uses `FE 00`/`FE 01`**; convert through semantic BPM (A8) and write with the settled tick calibration constant | exact in effect, re-encoded; the writer shares `tempoDivisorForVersion` and the tick-rate constant |
| meter (`0xFD/FE`) | **FF8 uses `FE 15`/`FE 16`** | exact in effect, re-encoded |
| drum on/off (`FE 04/FE 05`) | FF8 moved drum on/off **out of `EC`/`ED`** (which fall into FF8's generic-end range) into `FE 04`/`FE 05`; 185 DrumOn in 61 songs; kit remapped (A5) | control exact; kit inventory may change; reported |
| F3/unknown (`0xF3`) | if the target has no equivalent, drop with a count | lossy/neutral |

**7.1.5 The sample bank.** FF7's psflib bank section is 483,216 bytes for 93 articulations
(`akao_bank.h:7-31`), while an FF8 output collection is bounded by **≤0x3FF80 sample bytes** and
**≤128 articulation records** (§6.3.4/§6.3.5; the writer uses `startArt = 0` to get the full 128). So an
FF7→FF8 export **cannot always carry the whole FF7 bank**:

* select the articulations the sequence actually uses (the same census `docs/60` runs for baking), which for
  most songs is far fewer than 93;
* if the selection still does not fit the byte or art-count bound, drop least-used first and report every
  dropped articulation and the note count that used it (A10);
* the shared/global decision: FF8's global samples are its own strings in the user's psflib — an FF7 export
  cannot "become" those, so **all** samples it needs must go in its per-song collection. That is a real
  difference from FF8's own songs and must be in the report ("this song carries N KiB of samples in its
  overlay; FF8's own songs share the strings from ff8.psflib").
* octave-copy regions for high notes (A2) consume extra bytes and extra art records; the builder weighs them
  against A10 and reports the trade.
* **the byte bound is `0x3FF80` (261,632 B), the largest official song collection**, which also keeps the
  upload clear of the reverb area; the overlay's own ~440 KiB is not the limiting figure (§6.3.5). The report
  states the bytes, the art count and the peak SPU end.
* the **art-ID space**: a generated collection may define ids 0..127 (`startArt = 0`), which shadows the
  user's shared patch for that song — harmless for a self-contained export, and reported.

**7.1.6 Loop, timing, container.** Loop is carried; tempo through BPM; meter carried by its semantic values
(not raw bytes); `length`/`fade` tags from the source document's playback window; the exported file is a
MiniPSF with `_lib=ff8.psflib` (§6.4). The report lists: tracks, programs remapped, slots used, kit pieces,
samples carried/dropped, octave copies added, effects approximated/dropped, overlay bytes, ARAM resident
bytes.

### 7.2 FF8 → FF7 (the downgrade, priority OFF)

**7.2.1 The allocator is off, by requirement.** The exported document carries a fixed allocation: track *i*
sounds on voice *i* for `i < 24`. Because the measured FF8 allocator is **track-affine until a steal**, the
downgrade is well-founded: each FF8 track gets one FF7 channel, and the notes a steal would have moved are
re-pointed to that fixed channel. The report counts the steals from the source simulation, because each one
is a place where FF7's fixed channel will cut or re-key a tail the hardware let ring. FF8 songs with more than
24 tracks (14 of 86) need a defined merge:

* tracks 0..23 keep voices 0..23;
* tracks 24..31 are **merged onto voices 0..7** by the deterministic rule `voice = track - 24`, and the
  converter emits a `0xA1`/volume/pan sequence for the merged track that preserves its notes but **cannot
  preserve simultaneous notes from both tracks on one voice**. The report states, per merged track, how many
  notes collided and where;
* **alias tracks must be given distinct channels** from their owners (A13): they are independent voices by
  design, so folding an alias onto its owner's channel would collapse the layer. The channel budget is
  therefore `tracks + aliases`; when that exceeds 24, the A13 ranking decides what becomes an `0xF4` overlay
  (a voice, not a channel) or merged notes.
* an alternative offered in the export options: "drop the extra tracks" (the user can choose "merge" (default)
  or "drop"), because for some songs the extra tracks are doubles and dropping is cleaner. The default is
  merge because the user's instruction is "all effects need to be supported" and dropping notes is louder
  than merging voices.

The user's "unless those special effects that swap channels dynamically are used" is handled by the
mapping: FF8's allocation is a driver behaviour, not a sequence effect, so the downgrade is exactly "no
priority"; any sequence-level voice-swapping effects (overlay/alternate) are mapped if FF7 has them, which
it does for overlay/alternate. This is the correct reading and is stated in the export dialog.

**7.2.2 Flattening multisample regions into FF7's one-sample-per-program model.** This is the "bake in sample
changes" the user described, done precisely:

1. For each FF8 melodic instrument (16 slots), split its key regions into separate FF7 articulations: one
   articulation per region, each carrying that region's sample and its composed ADSR (base + region, §2.4).
2. Allocate FF7 articulation ids for the split instruments, keeping each region's articulation reachable by
   a program number. FF7's program→articulation rule is a modulo over the bank's articulation count
   (`akao_bank.h:162-174`), so the builder lays the bank out so that the ids it needs are the low ids and the
   modulo is invertible: **choose the articulation count to be a multiple the modulo can address, or use
   the program map the repo already supports for replaced banks** (`programMap`, `akao_bank.h:162-174`).
3. For every note whose region differs from the program's default region, emit a `0xA1 ProgramChange`
   immediately before it selecting the flattened articulation, and restore the default after the run when
   the next note returns. This is the same mechanism the NES high-note fix already implements
   (`docs/60`, `nes_to_akao.cpp`), in the other direction.
4. High notes beyond an articulation's +24 reach are handled the same way the NES import handles them:
   bake an octave-copy articulation and a program change (FF7 has no multisample).
5. Report: regions flattened, program changes baked per song, articulations consumed, any region that could
   not be represented because the 128-articulation space filled up.

**7.2.2a Alias tracks: FF8's layering has no direct FF7 equivalent.** An FF8 alias track is a second part
with its own program/pan reading the same stream (§2.6a). FF7 can express that relationship three ways, and
the converter ranks them by fidelity (auto-decision A13):

1. **A separate FF7 track with baked state (best).** Duplicate the shared stream's events into a new FF7
   track, with the alias's own program (via `0xA1`/`0xF2`), pan (`0xAA`) and volume (`0xA3`) baked at the
   track's start and wherever the alias changes them. This preserves independent mixing. It costs a track,
   which matters only for songs already at 24.
2. **An FF7 `0xF4` overlay voice.** Use one track's primary stream plus `0xF4` with the alias's program;
   perfect when the alias differs only in program and the two layers share volume/pan. It costs a voice, not
   a track.
3. **Merged notes with baked program/pan.** When neither fits (a 32-track song with several aliases), interleave
   the alias's notes onto the primary track with program/pan events baked around them, and report the notes
   that collide in time on the same voice.

The export report names the chosen form per alias group and the notes lost in form 3. This is also the reverse
of A11, so the FF7→FF8 and FF8→FF7 conversions together form a round trip that preserves the *intent* of
layering even though the mechanism differs.

**7.2.3 ADSR.** "We can still adopt the ADSR used from all the samples": the flattened articulation for each
region carries the *composed* FF8 envelope (base + region), so the FF7 export's notes sound with the same
envelope the FF8 driver would have given them. Sequence ADSR events in the FF8 source are carried through as
`0xAD..0xB2` edits where their semantic fields map; FF8-only ADSR opcodes are reported.

**7.2.4 Bank compaction.** FF7's bank is 128 program slots but the FF7 driver's mapping is a modulo over the
articulation count; the existing FF4/FF5/FF6 imports already build replacement banks of 22/40/71
articulations and the app plays them (`docs/52`, `docs/53`), so the mechanism is proven. The FF8→FF7 builder:

* collects every distinct articulation the flattened instruments need (per-song collection + the shared
  collections actually used);
* deduplicates samples shared between instruments (FF8's shared strings are used by many instruments);
* caps at 128 records, oldest/most-used first; overflow is reported (A10-style);
* writes the sample section, the records, and the splice into the FF7 host image via
  `replaceBankInImage` (`akao_bank.h:567-575`), forcing a self-contained PSF (the existing
  `ImageRewrite` contract, `song_edit.h:360-371`);
* ADSR per record = the region-composed envelope of the region it represents.

**7.2.5 Drum kit.** FF8's per-song, variable-length kit (highest used key + 1 records, `docs/62 §5`) becomes
FF7 percussion: the app's catalog already treats FF7 drum
programs as articulations whose `kind == Drum` with GM note numbers (`instrument_model.h:41-61`), so the kit
pieces are mapped to drum-note programs and each FF8 kit key is emitted as the corresponding note on a drum
program. Pieces with no GM note mapping are reported. The alternative — building a 12-record FF7 `0xEC` kit —
is offered only for songs that already use `0xEC`-style kit selection, because FF7's kit is a track state and
FF8's is a program-level instrument; the default is drum programs.

**7.2.6 Effects and voice semantics.** FF8-only features with no direct FF7 equivalent are handled one by one
(`docs/63 §63.9`, `docs/64 §6`):

* **`FE 14` instrument selection** becomes a plain program change per note (the FF7 bank is flat, so this is
  the flattening in §7.2.2, not a loss).
* **`A1` direct arts** become program changes to the flattened articulation for that art (no loss).
* **`FE 1C` per-pitch-class transposition** has no FF7 opcode: bake the resulting key into the notes and report
  the table used.
* **`FE 19` per-note expression fade** becomes a per-track expression fade (approximation; counted).
* **`DD/DE/DF` LFO depth fades are shared with FF7** and copied directly — not a loss.
* **Reserved voices (`FE 10/11/1D/1E`), `D2/D3` and the unused `FE` sub-ops** are dropped and counted; all have
  zero retail events.
* **Alias tracks** are materialised per A13 (separate track > `0xF4` overlay > merged notes), and the chosen
  form is recorded per group.
* **Tempo** is re-encoded through BPM using the settled tick calibration.

**The `0xA0`–`0xCF` range needs no translation at all** (the census shows it is FF7's table unchanged), and
`0xD0`–`0xDF` survives almost intact, so this loss list is short and enumerable — the mirror of §7.1.4's short
translation surface.

FF7 lacks a per-note allocator, so FF8 songs whose musical intent depends on it (a release tail ringing under
the next note) will lose that tail: the report counts notes whose release overlaps the next note-on on the
same track — the measured size of the downgrade. The measured steal counts (12 in 203, 67 in 407, 1 in 409)
are the direct evidence of how often that matters.

**7.2.7 Loop and timing.** Loop ranges carried; tempo through BPM; a song whose FF8 loop nests deeper than
four levels (FF7's driver limit is 4, `akao_seq.h:120`) is flattened/reported.

### 7.3 FF1/FF2/FF3 (NES) and FF4/FF5/FF6 (SNES) → FF8

**7.3.1 NES → FF8.** The NES importers already produce a canonical model plus a synthesized PSX bank
(`nes_bank.cpp`, `nes_to_akao.cpp`, `docs/39`), and they already branch on the target driver's
`multisample` flag: with an FF8 target they bake **nothing** and count the notes left to the bank
(`docs/60`, `highNotesLeftToMultisample`).

* **No high-note baking** — that is the whole point of the FF8 target. The NES voices are rooted at keys
  48/60 and reach key 106; FF8's bank can carry the octave-copy samples as **regions** (A2) instead of
  program changes, so the note keys stay untouched and the piano roll shows what the source wrote.
* **Legato for FF8 is `FE 1A`/`FE 1B`, not `D0`/`D1`.** FF8's `D0`/`D1`/`CD` are `jr $ra` no-ops, so the
  2A03 importer must not emit them for this target; it must emit **`FE 1A` (legato on) / `FE 1B` (off)**, the
  driver's real cut-suppression switch (docs/64 §6.11). The NES "full written span with a re-attack" can be
  encoded as a plain note plus a short tie extension (the tie suppresses the cut and keeps the re-attack, at
  delta-table quantisation); if that cannot be expressed for a note, the fallback is a `CC` before the note
  (FF8's slur is a per-note latch) and the report states that the re-attack is lost. This replaces the
  FF7-target `LegatoOn` behaviour (`driver.h:200-242` documents the flag's purpose).
* **One sample per instrument by default** (A3): the synthesized pulse/triangle/noise/kick each become one
  region, key 0..127, with the source envelope mapped into the region/articulation fields. The NES volume
  macros (software envelopes) become `0xA9` expression fades / ADSR per the established rules
  (`docs/39`, `docs/27`), which is exactly what the FF7-target conversion does today; the target encoding
  changes, not the musical decision.
* **Effects** map through `docs/32`'s modulator table (the FF1/2/3 rows) to the FF8 target's equivalent
  effects; NES has no pan, so the pan lane stays centre; tremolo/vibrato/duty/noise come through the
  established laws. The FF3 kick becomes a kit piece (A5) and, as with the FF7 target, gets no reverb send
  (`docs/56`).
* **Timing**: 1 NES tick = 2 AKAO ticks (`docs/39`), unchanged by the target; the V3_1 note encoding
  carries the same tick count.

**7.3.2 SNES → FF8.** The V1/V3/V4 converters already build a per-song bank and a canonical model.

* **Samples**: BRR decode at 32000 Hz → resample to 44100 (§6.3.2) → ADPCM. The FF6 exact-loop work
  (`docs/52`) already solved the loop-click problem for BRR→ADPCM and its rules carry over verbatim; the
  FF5/FF6 bank builders' measured SNR floors become FF8's too.
* **Instrument mapping**: FF5's 40-row library and FF6's 71-row library become the 16-slot bank by A1: each
  song's slot map names at most 16 used instruments (FF6's per-song slot map is already a remap of a
  larger library, `docs/52`), so the 16-slot ceiling is mostly a renumbering for these sources — a much
  smaller loss than for FF7.
* **Envelopes**: SNES ADSR/GAIN → PSX ADSR is a solved conversion (`docs/46`, `docs/45`); the result is
  written into the FF8 articulation record (base) and the region fields (tweak), with the same composition
  rule as §7.1.3. FF6's GAIN is never used in music (`docs/50 §10`), so FF6's envelopes land as ADSR cleanly.
* **Effects**: FF4/FF5/FF6's echo (per channel, `docs/31`) → FF8's reverb/echo send per track; FF5/FF6
  vibrato/tremolo/pan slide/portamento/pitch modulation (`docs/50`, `docs/58`) → the FF8 equivalents, with
  the measured laws re-derived for FF8 (the rate arithmetic is driver-specific, never copied). FF6's 82
  distinct FIR vectors in one song cannot map onto the PSX reverb's fixed presets: this is a **documented
  loss** for FF6→FF8 and is reported per song (the same class of loss the FF6→FF7 conversion already has).
* **Percussion**: the V3/V4 slot maps mark drum instruments; those become the FF8 kit (A5) with GM note
  mapping where the catalog has it.

**7.3.3 What is *better* on the FF8 target than on FF7 for these sources.** State it because it is the
user's stated goal ("do our best to adapt all previous drivers to FF8's equivalents"):
`multisample` means the NES high-note fix and the FF6 split-instrument fix stop being sequence hacks;
`LowestPriority` allocation means a release tail is not cut when the next note re-keys the same track; the
FF8 target's 32-track ceiling is above every source's (5, 8, 24).

### 7.4 FF8 → MIDI, SF2, MML, WAV

| Target | Mapping | Fidelity notes |
|---|---|---|
| **MIDI** | track → MIDI channel (15 tracks + channel 10 for drums; >15 melodic tracks share channels with a warning); program 0..15 → the catalog's GM patch/bank; notes/velocity/tempo/volume/pan/expression/pitch bend as `midi::exportMidi` already emits | MIDI has no multisample: region changes are exported as program changes only if the target SF2/Synth can see it; otherwise the export uses the **default region per instrument** and reports the notes that crossed a boundary. Drums → channel 10 with GM note numbers where mapped. Fades → CC curves. LFOs → CC1/CC7 where the repo's MIDI writer supports them, else dropped and reported. |
| **SF2** | the cleanest mapping: FF8's instrument set *is* SF2's model — 16 instruments → 16 presets, regions → SF2 key ranges, per-region envelope → SF2 volume-envelope generators, per-song sample collection → one sample per articulation with loop points and `unityNote`/`fineTune`, drum kit → SF2 preset bank 128 percussion | This export is the one where FF8's multisample survives untouched; it should be the recommended "take an FF8 song to another sampler" path, and a test asserts region ranges and loop points round-trip through the SF2 writer. |
| **MML** | the existing text view/dialect (`mml.h`); V3_1 needs its opcode spelling and note-length tokens added to the MML module's V1_0 table | MML has no multisample; the region is fixed per program (report boundary crossings). Effects that MML spells are emitted; the rest are raw-byte comments, as the current module already does for unknowns. |
| **WAV** | native player render | reference-quality, not an interchange format |

### 7.5 The conversion matrix (summary)

| From \ To | FF7 PSF | **FF8 PSF** | MIDI | SF2 | MML |
|---|---|---|---|---|---|
| **FF8** | downgrade §7.2 (priority off, flatten regions, bake program changes) | native round-trip §6 (lossless) | §7.4 | §7.4 (best fidelity) | §7.4 |
| **FF7** | native (existing) | upgrade §7.1 (priority on, 16 slots, one region + ADSR) | existing | existing | existing |
| **FF4/FF5/FF6** | existing (host FF7 + bank replace) | §7.3.2 | existing | existing | existing |
| **FF1/FF2/FF3** | existing (baked high notes) | §7.3.1 (**no** baking, regions) | existing | existing | existing |
| **MIDI** | existing import | via model → V3_1 (new document) | — | existing | — |

### 7.6 Lossy / not representable lists

**FF8 → FF7 (downgrade) — losses, each counted and reported:**

1. **Dynamic allocation** (the defining feature): releases are cut where the next note re-keys the track;
   the report counts the overlaps and the measured steals (12 in 203, 67 in 407, 1 in 409 over 30-60 s, per
   `docs/63 §63.6.3`). For >24-track songs, tracks 24..31 are merged onto voices 0..7 by default and
   colliding notes are lost (or the user chooses "drop tracks").
2. **Multisample regions**: flattened; each note whose key crosses a region boundary gains a program change.
   The 128-articulation bank space can be exhausted by many-region instruments; overflow is reported.
3. **Per-song banks**: compacted into one 128-art FF7 bank; samples shared across instruments are
   deduplicated; if the FF7 host's bank area cannot hold the result, samples/articulations are dropped in the
   defined order and reported.
4. **Effects with no FF7 opcode**: `FE 1C` (baked into keys, no loss in sound), `FE 19` (approximated as a
   per-track expression fade), `D2/D3` and reserved voices/unused `FE` sub-ops (all zero retail events),
   and the second-player/SE path; each is listed with a count.
5. **Alias tracks**: materialised per A13; the chosen form (separate track / `0xF4` overlay / merged notes) is
   recorded per group, and form 3's collisions are counted. 26 alias tracks across 11 songs.
6. **Drum kit inventory**: FF8's kit keys become FF7 drum programs/notes; pieces without a GM note mapping
   are dropped.
7. **Loop depth / control flow** beyond FF7's four-deep loop stack (FF8 has no distinct pattern/loop-depth
   feature in the retail data, so this is theoretical).
8. **Tempo quantisation**: BPM converted to V1_0's 16-bit period; the residual is reported (the editor
   already reports achieved BPM, `song_edit.h:163-172`), and the settled 240-family tick law (Appendix E) is
   shared.

**FF7 → FF8 (upgrade) — losses, each counted and reported:**

1. **128 programs → 16 slots** (A1): instrument groups per track; a single track needing >16 programs loses
   the least-used ones.
2. **Samples**: the per-song collection is bounded by **≤0x3FF80 sample bytes (261,632 B) and ≤128 art
   records** (§6.3), with the writer using `startArt = 0` for the full ID space; an FF7 bank section is
   483 KiB for 93 arts, so a song using most of FF7's bank loses the least-used articulations (A10). FF8's
   shared strings are not available to a converted song; it carries all its own samples.
3. **Effects with no FF8 equivalent**: `F3` and any V1_0 opcode with no V3.1 handler (none in the inherited
   `0xA0`–`0xCF` range; `DC` fixed-duration has a handler but no V3.1 consumer path). Reported, not
   substituted. `FE`-space features have no FF7 source, so they are not a conversion loss.
4. **High notes beyond the bank's reach** only if the octave-copy regions cannot fit the budget (A2).
5. **Absolute tick family** (Appendix E): the product pins the file's 240-family law, so the exported tempo
   operand is computed with that law and the exported song plays at the intended speed; no loss. The oracle's
   250-family is a comparison factor, not the product law.

**SNES/NES → FF8 — additional losses:**

1. FF6's per-song FIR echo vectors cannot map to the PSX reverb's fixed presets (already true for FF7).
2. SNES BRR → ADPCM is a lossy transcode; the SNR is measured and gated (§6.3.3), and the loop-seam
   correction is the docs/52 rule.
3. NES pulse/triangle/noise are synthesized approximations in every target; unchanged from the FF7 target.

**Never lossy:** FF8 → FF8. The native round-trip must be byte-identical for the sequence and
structure-identical for the bank (gate I-5/I-6/I-12), including the unfamiliar bytes (preserved by
`SourceOverlay`).

---

## 8. Phased implementation plan

The sequence is deliberately **data first, playback second, output third, conversions fourth**. The reason
is the project's own history: a decoder that is trusted before a replayer exists cannot be debugged from
audio, and a converter written before the target encoder is proven produces "it encodes and plays and is
wrong" — the failure `akao_seq.h:265-276` records. Each phase has a **gate that must be green before the next
one starts**; UI text/catalog work may overlap a phase boundary, code may not.

### 8.0 Phase table

| Phase | Scope | Depends on | Exit gate(s) |
|---|---|---|---|
| **0. Research close-out** | **ALL research docs are landed and integrated:** docs/61 (driver reference incl. the sequence language and allocator), docs/62 (bank format, census, use-set), docs/63 (final opcode/effect census + closing pass), docs/64 (driver code map incl. allocator, effects, timing, tables), docs/66 (citations). The opcode table, allocator rule, use-set rule, bank layouts and the tick family are frozen, and the timing question is fully closed (hardware timer 240.000 Hz, driver conversion exact-240, oracle fast only by an emulator-shell 25/24) | this plan merged | every corpus claim has a doc + a measurement command; **nothing blocks Phase 1**; `P-10` verifies the calibration factor in Phase 2 |
| **1. Input: V3_1 codec + import** | `identify`, `decodeV3_1`, bank/set/kit/collection parsing, `importFf8Song`, psfinfo modes, tests, UI opens an FF8 song read-only (piano roll/notation/sequencer, no playback) | Phase 0 | I-1, I-2, I-3, I-4, I-11 green; a human can open all 86 songs and read the piano roll; **zero unknown reachable opcodes** |
| **2. Input: bank model + playback** | `SampleRegion`/`instrumentSets`/kit in `AkaoBank`; region lookup; the seed+gate ADSR composition; pitch; the per-note allocator (measured rule, free/steal/drop); per-voice state; `voicesOfTrack`; UI voice columns + 16-slot/region display + ARAM split; **calibration-factor gate P-10** | Phase 1 | I-5..I-10, I-14 + P-1..P-11 green on the sampled songs; FF7 suite unchanged; **FF8 flips to `Current`** and is playable in the app |
| **3. Output: native FF8 round-trip export** | V3_1 encoder + image-less layout; overlay assembly; MiniPSF packaging + tags; psflib locate/validate setting; `exportSong` target branch; export dialog target choice | Phase 2 | I-5, I-6, I-12 green; an unedited FF8 song exported re-opens byte-identically; a PSF-SPU-Player A/B detects the export as AKAO late and plays it |
| **4. Conversion: FF7 → FF8** | semantic V1_0→V3_1 conversion; 16-slot remap; one-region bank + ADSR base/tweak; octave-copy regions (A2); effects table §7.1.4; sample selection/budget; report | Phase 3 | C-1..C-6 (below); an FF7 song exported to FF8 plays in PSF-SPU-Player; the report states every loss |
| **5. Conversion: FF8 → FF7 downgrade** | priority off/merge; region flattening + baked program changes; bank compaction + splice; kit → drum programs; effects losses; report | Phases 2, 3 | C-7..C-12; an FF8 song exported to FF7 plays in the FF7 player and its allocation is stable (track→voice identity asserted) |
| **6. Other sources + other targets** | NES/SNES→FF8 (multisample path, no baking); FF8→MIDI/SF2/MML; export matrix UI; allocation view; ARAM/overlay meters | Phases 4, 5 | C-13..C-16; per-source conversion gates green; the export matrix names the target and the losses before writing |
| **7. Hardening + acceptance** | corpus-wide re-run of every gate; performance; documentation (docs/65 final, docs/62-66 merged); acceptance checklist §10 walked item by item; FF9 groundwork notes (V3_2) | Phase 6 | all gates green in Release and Debug (`tools/verify_both.ps1`); zero `--selftest-*` failures; `--ui-strings` both locales; acceptance checklist signed off |

**What can run in parallel.** Phase 1 and the *bank parsing* half of Phase 2 can proceed together once the
decoder's structure walk exists. Phase 4 and Phase 5 are independent once Phase 3 is green (they share the
bank builders). Phase 6's SF2/MIDI targets are independent of Phase 4/5 and can start any time after
Phase 2. The UI catalog work (new status strings, error messages) can start in Phase 0 because it is text.

### 8.1 Phase 1 detail — modules, tests, and the read-only UI

**Code.** `codec/akao/akao_seq_v3_1.{h,cpp}`, `codec/akao/akao_bank_v3_1.{h,cpp}`,
`codec/akao/akao_ff8_import.{h,cpp}`, `identify()` dispatch; `ui/shell.cpp:openSong` branch; `ui/playback.cpp`
bank-parameterised load; psfinfo `--ff8-open/--ff8-census/--ff8-disasm/--ff8-coverage/--ff8-digest/--ff8-bank`.

**Tests.** `tests/ff8_decode.cpp` (structure, header invariants, every track terminates, categories),
`tests/ff8_bank.cpp` (set/kit/collection parse, region ranges, art-id resolution, shared-vs-song census),
`tests/ff8_import.cpp` (all-file sweep, error cases, `identify` refuses non-FF8), a fixture-gated digest file
`tests/ff8-decode-digest.txt` (the analogue of `tests/decode-digest.txt`).

**UI.** The song list/ Song Info shows: driver FF8, AKAO VERSION_3_1, tracks (with >24 flagged), regions per
instrument, collection sizes, resident ARAM/max. The piano roll shows the notes (no playback yet); the
transport is disabled with a stated reason (the pattern `docs/34` established for "no song"). No new tab.

**Exit evidence.** A corpus sweep command whose output can be pasted into the docs: 86/86 `.psf` and 82/82
`.minipsf` open; opcode census table; per-song track/note/region/collection table; **the alias census gate
I-13** (11 songs, the exact alias groups, no alias misread as a loop); **the use-set gate I-14** (102/104a
match the reference bank model, 106's collection arrives as direct arts).

### 8.2 Phase 2 detail — the engine change, done as a seam

**Code.** `play/voice_alloc.{h,cpp}`; `Player` per-voice state + allocator integration + FF8
envelope/pitch composition + version tempo divisor; `AkaoBank` region layer + FF8 builder; UI voice(s) cell,
instrument/sample region display, ARAM split. `player.h`'s existing `voiceOfTrack_`/overlay/alternate arrays
stay, and the `OneToOne` policies keep using them, so **the FF7 path is not rewritten** — it is one policy.

**Tests.** `tests/ff8_player.cpp` (synthetic: allocation order, stealing, slur reuse, release overlap,
determinism, seek equality; fixture: 102 and a >24-track song), `tests/ff8_oracle_trace.cpp` (parse the
trace format, compare KON/pitch/ADSR/timing), plus the existing suites must stay green (P-6). A mandatory
negative control: a deliberately wrong tie-break must fail P-1; a deliberately one-region bank must fail
P-3.

**UI.** Transport channel strips keep meaning voices; each track row gains "voice(s) now"; the Instruments
tab lists 16 slots with regions; Samples tab lists the per-song + shared collections; ARAM pane shows
`shared / song / total` against 512 KiB. The voice-allocation view is Phase 6 (it is a debugging aid, not a
requirement).

**Exit evidence.** The 102 trace comparison table (KON edges per voice: measured 13 active voices 0..12, 37
key-ons / 62 key-offs over 12 s per `docs/61 §61.5` — the comparison must match per event, not just in
totals), a steal-event comparison on a >24-track song, the allocation view for one song checked against the
trace, plus a short WAV A/B for three songs.

### 8.3 Phases 3-6 detail — one gate list each

**Phase 3 (native export):**
* F-1: encode → `measure` → `verifyEncode` byte-exact on all 86 songs.
* F-2: write a MiniPSF, `loadChain` + `flatten` it back, re-decode: identical sequence, identical bank
  structures, identical tags (except the intended overrides).
* F-3: PSF-SPU-Player loads the exported file, reports `akaoDetected=1`, `driverType` late; a 10-second
  render is non-silent and matches the source song's render.
* F-4: an edited FF8 song (transpose one note, change one duration, insert/delete one note using the
  existing `edit/` primitives — which need the V3_1 byte model) exports and re-opens with exactly that edit.
  *This gate forces the editor layer to be V3_1-aware for the operations that ARE length-preserving; the
  length-changing ones were designed around V1_0's delta table and need a V3_1 equivalent — see §9's
  risk R-FF8-10.*

**Phase 4 (FF7→FF8):**
* C-1: convert all 90 FF7 songs; each export opens in our reader (I-2/I-3) and in PSF-SPU-Player.
* C-2: a converted song's piano roll matches the source's notes/ticks/keys exactly (same canonical model
  before/after the encoding round trip).
* C-3: instrument mapping report: every source program accounted for; slot map deterministic; no dropped
  program without a count.
* C-4: bank budget: every export fits the overlay budget or fails with a report; no silent truncation.
* C-5: effects: the conversion census shows 0 unknown/ungenerated effect events; every `[D-63]`-known FF8
  effect has a generator and a test.
* C-6: visual/audio sanity: three songs rendered with the FF8 target and compared to the FF7 render —
  same arrangement, same envelope character on at least the string/piano instruments, and the ADSR
  residual report is within the stated bound.
* C-17: **program-path gate**: every converted FF7 program change is emitted as `FE 14` (bank), and `A1`
  appears only for deliberately direct-art voices (R-FF8-24); the emission is asserted per event by decoding
  the exported sequence and checking the opcode/operand path.
* C-18: **tempo gate**: an exported FF7→FF8 song's *decoded* tempo map, run through the settled tick
  calibration (P-10), reproduces the source song's transport length within the 0.18% census tolerance.

**Phase 5 (FF8→FF7):**
* C-7: convert all 86 FF8 songs; every export opens in the FF7 reader, decodes, and plays in our player.
* C-8: allocation is stable: for every song, assert the rendered cue trace's `voice` equals `track` for
  tracks 0..23 (the downgrade's contract), and the merged tracks' behavior is the documented one.
* C-9: region flattening: no multisample remains in the exported bank; every note's articulation is the one
  its region demands; program changes baked only where needed; counts reported.
* C-10: bank compaction: ≤128 articulations; every used sample present; splice into the host image
  re-opens byte-identically through `exportSong`'s existing round trip.
* C-11: ADSR: the exported articulation's composed envelope equals the FF8 region-composed envelope for the
  selected region (field-by-field).
* C-12: loss report: every FF8-only effect, every lost collision, every kit piece without a mapping, every
  `FE 1C` table baked and every direct-only byte converted is listed with a count.
* C-19: **direct-art gate**: for 106 and 901, the exported FF7 bank contains the arts that were reachable only
  through `A1` (14.4% of referenced bytes corpus-wide), and the converted program changes cover them.

**Phase 6 (other sources/targets):**
* C-13: NES→FF8: no baked high notes (assert `highNotesLeftToMultisample == 0` and that the converter
  emitted no octave-copy program changes); the FF8 bank carries the copies as regions.
* C-14: SNES→FF8: per-source conversion gates; FF6 echo loss reported; FF6 FIR vectors counted.
* C-15: FF8→SF2: region key ranges, loop points and envelopes survive; FF8→MIDI: channel/program/kit map
  and the region-boundary report.
* C-16: the export matrix in the dialog states target, strategy (surgical vs regeneration), and the loss
  classes before writing.

### 8.4 Performance and meters

* **Decode/import**: 86 songs × ~15 ms decode is negligible; the bank builder (PCM transcode) is the cost
  and already has a measured precedent (FF6's 413 KB build). Target: an FF8 song opens in the same time class
  as an FF4/FF5/FF6 ROM song; measure and record.
* **Playback**: 32 tracks × per-note allocator is trivial CPU against the SPU render. The risk is the
  **modulation step** (`kModulationStepFrames = 64`, `player.h:475`) — with per-voice modulation the step
  cost multiplies by live voices (≤24), still small. Measure and record.
* **Meters**: overlay bytes (the output budget), ARAM resident/limit (existing pane), voices used/max,
  notes dropped by the allocator, regions per instrument, shared-vs-song sample split. Every one of these is
  a number the user can see, per the standing rule "show hardware limits, do not enforce them".

---

## 9. Risk register, open questions, recommended order

### 9.1 Risk register

Each risk has a **detection**: the gate or measurement that tells us it is real, not a feeling.

| # | Risk | Likelihood | Impact | Detection | Mitigation |
|---|---|---|---|---|---|
| R-FF8-1 | ~~The second player's 12-voice indexing is not decoded~~ — **CLOSED (docs/64 §5.6):** `track+0xF4` is a global voice index 0..23 for both players; the second player's sync calls the same allocator over the absolute table, its init only pre-seeds 12..23 | — | resolved | — | the BGM and SE players share one allocator; no private numbering to model |
| R-FF8-2 | **An opcode width is wrong**, desyncing tracks while still "decoding" | medium | high | I-3 zero-unknown + termination; a deliberate width change must fail the gate | the tracing-disassembler discipline and the corpus census; opaque bytes preserved by the encoder overlay; docs/63 freezes the table before Phase 1 code |
| R-FF8-3 | **Note-length encoding is misread**, making songs play too fast/slow or staccato | medium | high | I-9 decoded tick length vs the `length` tag; oracle note-onset comparison | the 218.453333 tempo law pinned per version; the `length`-tag gate is independent of audio |
| R-FF8-4 | **Per-song collection size formula is off by 0x10-0x30** on a few songs | high (measured) | low | I-2 collection sizes vs descriptor; structural finder tolerates | find by structure, treat the descriptor size as a hint; docs/62 records which songs differ and why |
| R-FF8-5 | **The overlay size budget (~460,800 B) cannot hold a full FF7 bank** | high | medium (conversion quality) | C-4 budget gate | select used articulations; drop least-used with a report; octave-copy regions weighed against the budget; allow larger text sections only if the oracle validates them |
| R-FF8-6 | **Legal/asset constraint**: the FF8 driver/psflib cannot be shipped | certain | high if ignored | the export path never embeds it (design) | D-FF8-3: user-supplied psflib, validated structurally; export writes only our data; never commit fixtures (D9, `.gitignore`) |
| R-FF8-7 | **Regression to FF7/SNES/NES paths** from the allocator/bank changes | medium | high | P-6 full suite + cue-trace byte comparison on FF7 oracle songs | the FF7 policies keep today's code path; bank additions are default-empty; land in small verified increments (AGENTS.md §6) |
| R-FF8-8 | **The bank changes ripple through every consumer** (player, UI, MIDI/SF2, conversions) | high | medium | compile + full suite after the change; `akao_bank_collections` and `test_midi_sf2` | default-empty fields; one region lookup; keep `articulationForProgram` answer identical for non-FF8 banks |
| R-FF8-9 | **Sample decode differs from the hardware** (loop flags, gaps, block boundaries) | medium | medium | I-7 loop-seam statistics vs the FF4/FF5 precedent; A/B audio | reuse the existing ADPCM decoder, `spu_loop_flags` suites and the docs/52 loop rules |
| R-FF8-10 | **Editing layer is V1_0-shaped**: length-changing edits (insert/delete/move) are built on V1_0's delta table (`song_edit.h:193-238`), and V3_1's note encoding may not have the same eleven-duration lattice | certain | medium (editing UX) | Phase 3 F-4 edit round-trip | implement the length-preserving edits first (pitch/duration/control inserts) for V3_1; treat V3_1 length-changing edits as their own small design (they may be *easier*: if the note carries its own length, insert/delete is local); refuse with a stated reason until designed |
| R-FF8-11 | **32-track songs + 24 voices expose dropped notes** | medium | medium | P-5 dropped-note count per song | report it; the user's rule is no artificial limits but honest hardware display; the measured rule drops and reports, which is the hardware's own behaviour |
| R-FF8-12 | **Tempo law shared between player and encoder drifts** | medium | medium | C-1/C-2: exported song length equals source; `setTempo` tests | one `tempoDivisorForVersion` function used by both |
| R-FF8-13 | **Oracle fixtures may not be reproducible** (PSF-SPU-Player build, trace capture) | low | medium | the trace file is committed-to-scratch and its format is documented here | capture multiple songs early; keep traces in `scratch/ff8/` (not committed as fixtures); the fallback oracle is audio A/B and the `length` tag |
| R-FF8-14 | **UI over-promises**: a Future driver that cannot play | low | low | `driver_registry` test + status flip only at Phase 2 | keep the registry honest: FF8 stays `Future` until the build plays it, exactly as FF4/FF5/FF6 were handled |
| R-FF8-15 | **Scope creep from "all effects must be supported"** — building effects before the census says which exist | medium | medium | Phase 0 freezes the FF8 effect list; generators are gated on the table | build the effect pipeline generically (cue kinds + effect lanes already exist); the census decides the operand encodings |
| R-FF8-16 | **Alias tracks are mishandled**: a backward jump is read as a loop (layer lost), or the alias's events are merged into the owner track (pan/program wrong) | medium | high (11 songs, one of them `215 Wounded` with 8 aliases) | I-13 census equality + P-4 timing on 215; the alias groups are listed in docs/63 with expected note counts | per-track visited-address termination rule; `Track::sharedStreamOf`; A13's three-way conversion choice; a synthetic alias test |
| R-FF8-17 | **The V3_1 opcode table is taken from VGMTrans's 3.2 map**, which is wrong for FF8 | medium | high | docs/62/61's driver-derived tables (already in hand) + docs/63's census (zero unknown); the remaining unknowns (`D2/D3`, `FE 1C`, unused `FE` sub-ops) stay opaque | derive from the driver's own dispatch/length tables (`docs/61 §61.6`), never from VGMTrans alone; the encoder refuses unknown bytes |
| R-FF8-18 | **The FF7/FF8 in-memory tables are assumed identical and are not**, so LFO depth/rate or volume arithmetic is silently wrong | medium | medium | Phase 0 table compare + P-2/P-3 oracle agreement | treat each table as its own measurement; reuse only what the byte compare proves |
| R-FF8-19 | **A registry comment is wrong about why FF8 lacks legato** — RESOLVED (docs/64's note handler): the `delta-2` cut is real in FF8; `D0`/`D1` and `CD` are `jr $ra` no-ops, so `legatoMode=false` is right but the stated reason is not | resolved | low | docs/64 note path `0x8001BAA8`/`0x8001BCB8`, `0x8001D4F8`/`0x8001D500` | fix the driver.h comment and `legatoClaimsAreHonest`'s wording; make the 2A03 importer skip D0/D1 for an FF8 target (§7.3.1) |
| R-FF8-20 | **The importer under-imports direct-articulation songs**: a region-only walk misses **14.4% of referenced song-bank bytes and under-imports 62 of 86 documents** | high | high | I-14 use-set census against `ff8_use_set.csv`; A/B on 106/901/104a | use the `region_arts ∪ drum_arts ∪ direct_arts` rule (`docs/62 §9.6.1`), materialize direct arts as one-region instruments, report the direct-art byte count per song |
| R-FF8-21 | **Envelope composition is implemented as a per-note formula instead of the driver's seed+gate state machine**, so the second note of a track drifts | medium | medium | P-3 against the trace's adsr1/adsr2 (102's `B1 63` → sustain `0x3F` is the reference) | implement §5.5 exactly; keep the composed register captured per note and the seed state per track |
| R-FF8-22 | **The wrong tick family is implemented**: the product must pin the file's 240-family law; if code instead pins the oracle's 250-family, every song plays 4.2% fast and every fade/length/loop with it (and vice versa: an oracle comparison must apply the factor, not change the product law) | resolved: hardware timer measured at 240.000 Hz (docs/66 §13) | medium | P-10 reproduces all four calibration cases; P-4 at the product law; the tag check at 0.182% | one `PlayerOptions::ff8TickRateScale`, used by transport/fades/length/export-tempo writer; residual O-02b is trace-side only |
| R-FF8-23 | **`FE 1C` per-pitch-class transposition is dropped on the FF7 path**, so an FF8→FF7 converted song plays in the wrong key in some registers | medium | medium (3 events, 2 songs) | conversion census + C-7 playback vs the FF8 source | bake `key += table[key % 12]` into the converted note keys at conversion time; report the table id |
| R-FF8-24 | **A conversion copies an FF7 `A1` as an FF8 `A1`**, which in FF8 means "direct art", not "instrument slot" — the converted song then plays raw art envelopes and ignores its bank | medium | high | conversion round-trip: FE 14 expected for bank programs; `A1` only for direct arts | the §7.1.2 rule; a test that asserts each converted program change's opcode path |

### 9.2 Open questions — the closing ledger

**Closed** (kept so the resolutions are auditable):

| # | Resolution |
|---|---|
| U-1 | Allocator decoded (`docs/64 §5`): voice table `0x80073CB0`, free-lowest-index `0x80015FE0`, steal-lowest-ENVX `0x80015F4C` (active voices `0x7FFF` are **not** stealable; first minimum wins), drop-on-failure, persistent track affinity in `track+0xF4`. Priority = live envelope level; no calibration constants. |
| U-2 | V3_1 opcode catalogue closed for everything the retail set uses (`docs/63 §63.4`); only `D2`/`D3` semantics and the never-used `FE` sub-ops remain unverified, and they never occur. |
| U-3 | There is **no overlay/alternate opcode** in FF8's V3.1 BGM player (`docs/64 §6.11`); layering is alias tracks + a second (SE) sequence player; reserved voices are `FE 10/11/1D/1E` with 0 retail events. |
| U-6/U-7/U-12 | Loop authority, descriptor trailing-zero law, `0x8001B400` remap dormancy — all resolved by docs/62 §2.2/§6.4/§8.3 (see earlier revisions of this table). |
| U-13 | Alias census closed (`docs/63 §63.7.4`): **26 alias tracks in 11 songs**; forward intro-skip jumps in 4 variants (`207b 24, 212b 22, 318b 18, 401 2`); detection rule = tiny setup-only track + backward `FE 06` landing on an earlier track's event boundary. |
| U-14 | `0xD0`–`0xDF` handler semantics documented (`docs/64 §6`): `D0/D1/CD` no-ops, `D2/D3` delayed/toggle pitch-mod, `D4..D7` side-chain flags, `D8/D9` tuning, `DA/DB` portamento, `DC` fixed-duration, `DD/DE/DF` LFO depth fades. |
| U-15 | Table comparisons closed (`docs/64 §8`, `docs/63 §63.4.6`): note-duration table **identical** to FF7; pitch table 12-TET; **LFO shapes 1..12 identical** to `lfo_forms.h` (shape 0 differs by one leading sample; **shapes 0, 13, 14, 15 are FF8-only**, and shapes 0 and 14 are actually used by the retail set, so they are carried as FF8 data); no separate FF8 volume/pan table beyond `vol<<8` linear scaling. |
| U-18 | Note cut real (`0x800517D8`, tie test `0x8001BCB8`, flags `track+0x9A & 5`); `D0/D1/CD` no-ops; **`FE 1A/1B` = legato on/off** (cut suppression, `track+0x30` bit 0x40, docs/64 §6.11) — so `legatoMode` must be **true** for FF8 and the encoder emits `FE 1A/1B`, while the 2A03/FF7 importer must not emit `D0/D1`. |
| U-19/U-22 | Direct-art path closed (`docs/63 §63.4.3`, `docs/62 §9.6.1`): `A1`/`FE 0A` **always** resolve the operand as an articulation id; `FE 14` is the 16-slot bank — no threshold exists. 60/83 payloads name ≥1 direct art; **59 payloads have direct-only arts (266 references); 2,187,408 B = 14.4% of referenced song-bank bytes are reachable ONLY through direct arts**; 62/86 documents would be under-imported by a region-only walk. |
| U-21 | Slur closure closed (`docs/64 §6.2`, `docs/63 §63.5.3`): `CC` is a per-note latch, cleared by the scanner at the next **rest**; `CD` never reads. Driver-effective span = `CC`..next rest, 1,572 notes over 136 spans vs 629 by markers; 101/136 spans are longer than the encoded markers imply. |
| **U-23** | **Tick calibration FULLY CLOSED** (`docs/63 §63.8.2`, `docs/61 §61.7.1`, docs/66 §13, docs/64 §7.5): the hardware timer is **240.000 Hz** (driver programs RCnt2 reload 0x44E8, PSCL /8; 250 not representable); the driver's conversion is **exact-240** (raw tempo once per RCnt2 overflow, carry 0x10000, no scaling; measured 68.0004 ticks/s = 62,258 counts/tick); the file's intent is the 240-family (`BPM = tempo/218.453333`, `tickRate = tempo*240/65536`) with 62-song tag median error 0.182% vs 3.884% for 250. The oracle's 4.17% fast sequence clock is an **emulator-shell artifact** (1.040–1.042 CPU slices per emitted audio sample; 908 end 43.496 s vs 45.18 s @240, loop periods match at oracle×250/240 to 0.1–0.3%). **Product rule: pin the 240 law, expose `ff8TickRateScale` for oracle-comparison only; never rescale the product.** No residual timing question. |
| U-24 (added) | Payload dedupe: 86 files = 84 distinct images = **83 distinct song payloads** (the four Celebration files share one payload). Import/extract de-duplicates by payload, not file count. |

**Still open** (none blocks Phase 1; all have a named resolver):

| # | Question | Resolver | Blocks |
|---|---|---|---|
| ~~O-01~~ | ~~Real retail hardware: 240 or 250 Hz tick family?~~ — **CLOSED (docs/66 §13):** the driver programs RCnt2 with reload 0x44E8 and PSCL /8, giving **240.000 Hz exactly**; 250 Hz is not representable on the timer (16,934.4) and the image contains no such constant. | — | — |
| ~~O-02b~~ | ~~Where the last +4.17% (25/24) of tick advance lives~~ — **CLOSED (docs/64 §7.5):** driver conversion exact-240 (62,258 counts/tick measured); the 25/24 is the emulator shell (1.040–1.042 CPU slices per emitted audio sample; RCnt2 IRQs equal callbacks, no HLE double dispatch). Only the internal 24-vs-25 spill arithmetic is undocumented, and it is emulator-side. | — | — |
| ~~U-20~~ | **CLOSED (docs/64 §5.6):** `track+0xF4` is a **global voice index 0..23** for both players — the alternate player's sync `0x800164D8` calls the same allocator `0x80015FE0` over the absolute table `0x80073CB0`; its init only pre-seeds 12..23. No private numbering. | — | — |
| ~~U-4~~ | **CLOSED (docs/64 §6.2):** the final SPU volume is `VOL_L/R = gain*panLaw[pan]>>15` with `gain=(trackVol>>8)*(s16 track+0x46)>>7 + tremolo`, `pan=(pan>>8)+panLFO+0x80`; the region volume `track+0x10A` is applied at the SPU write `0x80014E50` as `(VOL*regionVol)>>7`, 0 = no scaling. | — | — |
| ~~U-27~~ | **CLOSED (docs/64 §6.x):** `FE 19` is a **per-note** expression fade — operands (start s8<<23, length ticks 0=>256, end s8) stashed at `+0x58`/`+0x88`/`+0x5C` and copied to `+0x44`/`+0x86`/`+0x48` at each note start, so it restarts per note. | — | — |
| ~~U-25~~ | **CLOSED (docs/64 §6.x):** the steal path `0x80014FFC` re-programs SPU VOL_L, VOL_R, PITCH, SSA>>3, ADSR1, ADSR2, LSAX and clears the dirty flags. | — | — |
| ~~U-2 (residual)~~ | **CLOSED (docs/64 §6.10):** `D2` = pitch-mod on + delayed auto-off (countdown `+0xD2`, per-tick `0x8001533C`), `D3` = the same countdown without enabling; `CE`/`CF` are the noise twins. | — | — |
| **U-8/U-17** | Overlay-size / collection-budget relaxation for generated exports | Phase 3 oracle experiment | C-4 quality only |
| **U-9** | FF8 reverb preset DSP equality with FF7's seven presets (`docs/64 §6.9` says the table is the same seven; the DSP is unverified) | oracle/reverb A/B | reverb timbre exactness |
| **U-10/U-11** | V3_1 length-changing edit primitives; FF9 scope | post-Phase-3 design / Phase 7 | editing completeness, scope |

### 9.3 Recommended order of work (and why)

1. **Freeze the V3_1 tables — DONE** (docs/61-64 all landed; §9.2 is the ledger). No decoder code will be
   written against a moving table.
2. **Decoder + import + census (Phase 1)** — the cheapest way to prove the data model is right, and it
   produces the numbers every later decision wants (tracks, regions, collections, sizes, census).
3. **Bank model + playback (Phase 2)** — the riskiest *engine* change (per-note voice state), but **not an
   unknown rule any more** (`docs/61 §61.5.1`); land it behind a policy and prove FF7 unchanged before
   flipping FF8 to `Current`.
4. **Encoder + native export (Phase 3)** — closes the round trip and makes every later conversion testable
   ("export then re-open") without audio.
5. **FF7→FF8 (Phase 4)** — the user's "one sample per instrument, priority on" requirement; uses everything
   above.
6. **FF8→FF7 (Phase 5)** — the downgrade; independent of Phase 4, but needs the FF8 bank builder from 2 and
   the FF7 splice from existing code.
7. **Other sources/targets + UI polish (Phase 6)** — the long tail, parallelisable once 4/5 are green.
8. **Acceptance walk (Phase 7)** — §10, gate by gate, in Release and Debug.

The order is not negotiable in one respect: **the decoder and census before the allocator**. An allocator
tuned against a wrong event stream will match the oracle in totals and be wrong per note, and then every
later comparison inherits the error.

---

## 10. Acceptance checklist

Every item is a user requirement, its test, and the phase that makes it true.

| # | User's requirement (quote) | Acceptance test | Phase |
|---|---|---|---|
| A-1 | "become experts on FF8's AKAO (PS1) sound driver" | docs/62/63/64/66 merged; every byte-level claim sourced; this plan's citations resolve | 0 |
| A-2 | Open and read FF8 songs (the set is the user's `FF8PSF/`) | 86 `.psf` + 82 `.minipsf` open; piano roll matches the oracle's note count/keys; the import census reports each song's `used_arts = region ∪ drum ∪ direct` (I-14) with corpus totals 60/83 payloads naming direct arts, 266 direct-only references, 2,187,408 direct-only bytes | 1 |
| A-3 | "There's not as many synthetic effects used in [FF8] ... assume it's supposed because the sound effects might use them" | the effect census is complete per opcode; the plan's §7.1.4 covers every FF8 effect with a generator and a test; "all effects need to be supported" is checked by C-5 | 0 (census), 4 (generators) |
| A-4 | "The driver likely loads all samples dynamically because the sequences and instruments in total are about 13 megs" | per-song resident bytes measured and reported; the 13 MB decomposed into **unique sample data 12.86 MiB** + per-song + shared sample bytes with the numbers in docs/62; the ARAM meter shows resident vs 512 KiB (peak 0x6AF80 = 83.5%) | 0, 2 |
| A-5 | "The output driver uses dynamic channel priority allocation ... any output channel can be used between 1 and 24" | P-1/P-2: per-note voice assignment matches the oracle on sampled songs, **steals and tie-breaks included**; `voicesOfTrack` shows a note's voice changing; a >24-track song plays; the allocation view shows the real lifecycle | 2 |
| A-6 | "I can hear slurs being used in one song ... that song also uses pitch slides" | the census names the songs (slur **136 `CC` in 16 songs**, 1,572 notes by driver rule; slide **12 in `208 Unrest`**); the decoder maps them; the player reproduces the per-note latch; P-4 timing | 0, 2 |
| A-7 | "If we import an FF8 song into FF7, we must not use channel priority, it must be 'downgraded'." | C-8: every FF7-target export has voice == track for 0..23; the priority flag is off; overlaps/merges counted (measured steals 12/67/1 in 203/407/409) | 5 |
| A-8 | "...we can still adopt the ADSR used from all the samples" | C-11: the FF7 articulation envelope equals the FF8 composed (art seed + region + ADSR-command) envelope per field | 5 |
| A-9 | "sample library banks ... support far more samples ... FF8 dedicates banks to songs; strings are the only global samples" | per-song + shared collection census **and the use-set union**; a converted song carries its own bank; SF2/MIDI exports name the samples; the shared finding confirmed with numbers (id 5 = global 12-zone patch reached by 43 songs; id 0 reached by 3 documents) | 0, 2 |
| A-10 | "If any FF1 to 7 song is imported while the FF8 output driver is used, assign one sample per instrument by default, leave dynamic channeling on, adapt all previous drivers to FF8's equivalents" | C-1..C-6 (FF7→FF8), C-13/C-14 (NES/SNES→FF8); default one region 0..127; priority on; every source effect mapped or listed | 4, 6 |
| A-11 | "we're eventually going to output to FF8's sound system in PSF" | Phase 3 + 4: exported MiniPSF loads in PSF-SPU-Player as AKAO late and plays; native round-trip byte-exact; edited song round-trips; **the tick calibration (P-10) is applied so the exported song's speed matches the source** | 3, 4 |
| A-12 | "Lean HEAVILY on FF7 as it's very likely FF8's driver is just FF7's with extra features" | the plan's reuse table (§0.3, §2.12) is realised: the SPU engine, PSF pipeline, model, lanes and converters are reused; the diff is four deltas | all |
| A-13 | "all effects need to be supported" | the conversion census (C-5) reports zero ungenerated FF8 effect events; each effect kind has an on/off and a fade path where the format has them (including the zero-event noise/pitch-mod/portamento) | 4 |
| A-14 | Hardware limits shown, not enforced | ARAM/overlay/voice meters present; no conversion refuses to write because of a hardware limit (it reports) | 2, 4 |
| A-16 | FF8's layering mechanism ("alias tracks") is preserved and converted, not lost | I-13 census (**26 alias tracks / 11 songs**, exact groups from `ff8_alias_groups.csv`); P-4 on `215 Wounded`; A11/A13 round-trip tests preserve the second layer's intent | 1, 2, 4, 5 |
| A-17 | The effect census is complete and every command, used or not, has a supported path | §2.5's census table reproduced by `--ff8-histogram`; C-5; zero-effect commands (noise, pitch mod, portamento, `D2/D3`) still have generators/preserve paths and tests | 0, 4 |
| A-18 | The near-isomorphic `0xA0`–`0xCF` fact is exploited, not re-derived — **and the two program paths are kept distinct** | conversion tests assert byte-identical event copies for `0xA0`–`0xCF`; only the `D0`–`DF`/`FE` surface is translated; FF7 `A1` becomes FF8 `FE 14` (bank) unless a direct art is intended (R-FF8-24) | 4 |
| A-19 | The transport plays at the right speed and fades/loops/lengths agree with the container | the 240-family product law is pinned and P-10 reproduces the census calibration (oracle×250/240, four cases to 0.1-0.3%); P-4 timing at the product law; the `length` tag check reproduces the census median (0.182%) | 2 |
| A-15 | No regression to the existing 90-song FF7 set and the SNES/NES paths | full `ctest` in Release and Debug; every `gate_` green; FF7 cue traces unchanged; `--selftest-*` exit 0 | every phase (P-6) |

---

## 11. Priorities

If effort has to be rationed, this is the order in which value is lost by stopping:

1. **The V3_1 decoder + census** (Phase 1). Without it there is no FF8 in the app at all; with it, the user
   can at least see and inspect the music, and every later number exists.
2. **Playback with the allocator seam** (Phase 2). This is what makes the app an FF8 music system rather than
   a viewer; the user's channel-priority observation is the heart of it.
3. **Native FF8 export** (Phase 3). The round trip is what makes editing trustworthy, and it is a prerequisite
   for conversions being testable.
4. **FF7→FF8** (Phase 4). The user's stated default policy, and the shortest path from the existing FF7 sets
   to FF8 output.
5. **FF8→FF7 downgrade** (Phase 5). The reverse conversion the user asked for; independent, so it can be
   scheduled around the others.
6. **NES/SNES→FF8, SF2/MIDI/MML** (Phase 6). Valuable and parallelisable, but the format's own gap to
   completion is already closed by 1-4.
7. **UI polish, allocation view, FF9 groundwork** (Phase 6/7). Nice, not load-bearing.

Two things are **non-negotiable before any of it**: the research freeze (Phase 0) and the FF7 regression gate
(P-6). The first prevents building on guesses; the second prevents the FF8 work from costing the 90-song set
that already works.

---

## Appendix A — measurement commands used or specified here

These are the commands the gates and censuses in this plan are meant to run. Commands that do not exist yet
are marked "(new)" and are part of the phase that produces them; the rest exist today.

| What | Command |
|---|---|
| Open every FF8 container | `psfinfo.exe --decode FF8PSF` (V1_0 today; the FF8 analogue is `--ff8-census`, new) |
| Structured per-song census (offsets, tracks, regions, collections) | `psfinfo.exe --ff8-census FF8PSF` (new) |
| Opcode/effect histogram over the corpus | `psfinfo.exe --ff8-histogram FF8PSF` (new; mirrors `--histogram`) |
| Plain disassembly of one sequence | `psfinfo.exe --ff8-disasm "FF8PSF\FF8 102 Balamb Garden.minipsf"` (new) |
| Coverage / zero-unknown gate | `psfinfo.exe --ff8-coverage FF8PSF` (new; mirrors `--coverage-gate`) |
| Decode digest (fixture-pinned) | `psfinfo.exe --ff8-digest FF8PSF tests/ff8-decode-digest.txt` (new) |
| Bank dump (regions/kit/collections) | `psfinfo.exe --ff8-bank "FF8PSF\FF8 102 Balamb Garden.minipsf"` (new) |
| Oracle trace | `pwsh tools\psf_trace.ps1 -Psf "FF8PSF\FF8 102 Balamb Garden.minipsf" -Out scratch\ff8\trace-102.jsonl -Seconds 12 -RequireAkao` |
| Oracle A/B summary | `pwsh tools\psf_trace.ps1 -Psf <file> -McpJson scratch\ff8\<song>-mcp.json -Seconds 30 -RequireAkao` |
| **Tick calibration (P-10/U-23)** | `pwsh tools\psf_trace.ps1 -Psf "FF8PSF\908 Choir Chant.psf" -Out scratch\ff8\trace-908.jsonl -Seconds 30 -RequireAkao`, then compare a 192-tick note's wall-clock span and one loop period against the 240 and 250 models; repeat for 102/208/203 |
| Render our player | `psfinfo.exe --ff8-render <file> out.wav 30` (new) |
| Export and re-open | `psfinfo.exe --ff8-export "FF7PSF\101 The Prelude.minipsf" out.minipsf` then `--ff8-census out.minipsf` (new) |
| Round-trip edit check | `psfinfo.exe --ff8-roundtrip <file>` (new; mirrors `--verify`'s reload-and-diff) |
| Existing FF7 regression | `pwsh tools\verify_both.ps1` and `ctest --test-dir build-<tree>` |

Working notes with the raw measured numbers (so a later round does not re-derive them) are kept at
`scratch/ff8/plan/plan-notes.md`.

## Appendix B — how this plan updates as the research lands

This document is a **living plan**. All six research docs (61–66) have landed and are integrated; what
remains are the follow-ups listed in §9.2 (none product-blocking); the timing question is fully closed.
Nothing else in the architecture changes when they land; that is the point of writing the plan against
interfaces rather than against bytes.

| When this lands | Update exactly these places |
|---|---|
| **docs/61/62/63/64/66** — ALL LANDED, integrated | already applied: §0.1/§0.2 facts; §2.2's two program paths; §2.5's final census; §2.6a's 26 alias tracks; §3's matrix; §4.2/§4.4/§4.5's discovery, art-id space, collection/ADPCM facts; §4.6/§5.3/§5.5/§5.7's timing, allocator, envelope and effects; §6.2's use-set; §7's conversion rules and loss lists; §9.2's closed ledger |
| **Use-set census (task-9)** — LANDED, integrated | §6.2 item 8, I-14: 60/83 payloads with direct arts, 266 direct-only references, 2,187,408 B = 14.4% reachable only through direct arts; 62/86 documents would be under-imported by a region-only walk |
| **Census closing pass (Appendix E)** — LANDED, integrated | U-13/U-15/U-21/U-22 closed; **U-23 closed as a factor**: product = file's 240-family law, oracle = ×250/240; shapes 1..12 identical to FF7, 0/13/14/15 FF8-only (0 and 14 used); `CC` 136/16 spans, 1,572 driver-effective notes |
| **O-01/O-02b** — CLOSED by the external + driver closeouts | hardware timer 240.000 Hz (docs/66 §13), driver conversion exact-240 and the oracle's 25/24 as an emulator-shell artifact (docs/64 §7.5); §9.2's ledger now has no timing item |
| **User decisions** | §0.3's five decisions, §7.0's auto-decision rules, and any §10 acceptance item the user changes |

**Scope discipline for editors of this document.** It is research/planning only: no code, no test, no UI
change belongs to it. A claim about current repository code must cite a file and line; a claim about FF8 must
cite docs/61–66, a fixture measurement, or the driver code; a claim that is neither must be tagged `[I]` or
`[U]`. When a phase completes, the plan is updated to say so in §8 and the completed gate's evidence is
recorded beside it — a plan that quietly forgets which gates passed is how a roadmap becomes fiction.

## Appendix C — closing research ledger (2026-10-17)

Status of every research landing at the close of the planning round. "Closed" means the plan no longer
depends on a guess; "open" items are all listed in §9.2 with resolvers and none blocks Phase 1.

| Landing | What it settled | Where it is in this plan |
|---|---|---|
| **docs/61** driver reference | image/overlay layout, boot hook, the sequence language skeleton, FE space, allocator | §0.1 items 11-15, §4.1-§4.3, §5.3 |
| **docs/62** bank/sample format + census | descriptor size laws, instrument slots/regions, variable-length drum tables, 0x10-byte arts with relative addressing, pitch multiplier (not cents), art-id space, filler arts, ADPCM flags, 13 MB decomposition, use-set rule | §0.1 item 18, §2.3/§2.4, §4.2/§4.4/§4.5, §5.5, §6.2/§6.3, §7 |
| **docs/63** final opcode/effect census | 83 payloads / 1,399 streams / 198,564 events / 67,547 notes; `0xA0`-`0xCF` identical to FF7; `A1` = direct art vs `FE 14` = instrument bank; 26 alias tracks + 4 forward-jump variants; final effect counts (`CC` 136/16, vibrato 396/39, slide 12/1, tremolo 10/1, pan LFO 6/1); the 4.2% tick discrepancy | §0.1 items 16-19, §2.2/§2.5/§2.6a, §3, §4.3, §4.6, §5.7 |
| **docs/64** driver code map | note handler (`delta-2` cut, slur latch), allocator (free-lowest-index, steal-lowest-ENVX, active not stealable, drop-on-failure), envelope seed+gates and ADSR-command overrides, effects handlers (`D0/D1/CD` no-ops, `DD/DE/DF` depth fades, `FE 1C` transposition, `FE 19`), LFO tables 0..12 identical to FF7, timing clocks, open items | §2.7, §4.3, §4.6, §5.3, §5.4, §5.5, §5.7, §9 |
| **docs/66** external references | PSF layering, AKAO_LATE detection, VGMTrans limitations, FF7 baseline; the negative result that no public FF8 priority documentation exists | §0.2, §4.1, §7, §9 |
| **task-9 use-set census** | `used_arts = region ∪ drum ∪ direct`; 60/83 payloads name direct arts, 266 direct-only references, **2,187,408 B = 14.4% reachable only through direct arts**; 62/86 documents under-imported by a region-only walk | §6.2 item 8, I-14, R-FF8-20 |
| **task-9 schema artifacts** | `bank_schema.json` / `bank_model_102.json` / `BANK_SCHEMA.md` / `gen_bank_model.py::parse()` as the typed reference model | §4.4, §4.9, §6.2 item 9 |

**Still open at close (after the driver-code and external-verification closeouts, which closed U-20, U-4,
U-25, U-27, D2/D3, O-01 and O-02b):** U-8/U-17 (overlay/collection-budget relaxation for generated exports),
U-9 (FF8 reverb preset DSP equality), U-10 (V3_1 length-changing edit primitives). **None blocks Phase 1**;
Phase 1 needs only the importer, and every byte-level rule it needs is settled. The timing picture is
complete: 240.000 Hz hardware timer, exact-240 driver conversion, oracle fast only by an emulator-shell
25/24 — never rescale the product. One product-side change is now required by the closeout: the FF8 row in
`config::driver.h` becomes `legatoMode = true` with the `FE 1A`/`1B` encoding documented (the current comment
and value are both wrong), and the 2A03 importer emits `FE 1A`/`1B` for an FF8 target instead of `D0`/`D1`.

---

## Appendix D — Phase-1 kickoff checklist

The user starts here in the morning. Each item is a PR-sized change, in implementation order; the "gate"
column names the test/gate that proves it (gate ids from §4.8/§5.11), and "depends" names the prior item.
Nothing in this list needs further research.

### D.1 Scaffolding and dispatch (PR 1)

| Step | Files | Work | Gate | Depends |
|---|---|---|---|---|
| D1.1 | `core/include/akseq/codec/akao/akao_family.h` (new) | `AkaoVersion` identification interface: `identify(image, loadVma) -> {version, offset, vma}`; V1_0 keeps the existing path, V3_1 is a new branch, everything else is a structured `UnsupportedVersion` | unit test: FF7 image -> V1_0, FF8 payload -> V3_1, garbage -> error | — |
| D1.2 | `core/src/codec/akao/akao_identify.cpp` (new) | descriptor probes (`{2,0x14,size,off,size}`; `AKAO` at +0x14; merged VMA 0x80010000/0x80100000) + `AKAO` header sanity for V1_0 | I-11 (`identify` refuses non-FF8 and wrong versions) | D1.1 |
| D1.3 | `tools/psfinfo/main.cpp` | `--ff8-open <file>` and `--ff8-census <dir>` commands, wiring `identify` into the existing CLI shape | `psfinfo --ff8-open` on 86+82 files exits 0 | D1.2 |

### D.2 V3_1 structure + decoder (PR 2-3)

| Step | Files | Work | Gate | Depends |
|---|---|---|---|---|
| D2.1 | `core/include/akseq/codec/akao/akao_seq_v3_1.h` (new) | version constants (0x40 header, u32 mask at 0x20, u16 table at 0x40, no +2 bias), `Ff8SongInfo`, `findFf8Sequences` | I-1/I-2 on a handful of files | D1.2 |
| D2.2 | `core/src/codec/akao/akao_seq_v3_1.cpp` (new) | the opcode table as data (dispatch `0x80052698`, lengths `0x800516F8`, FE table `0x80052818`/`0x80051758`): notes 0x00-0x83, ties 0x84-0x8E, rests 0x8F-0x99, explicit length `0xF0`-`0xFD`, A0-DF, FE sub-ops, `0xFF`->0xCA | I-3 zero unknown on 102/104a/106/119; table-vs-driver length cross-check | D2.1 |
| D2.3 | `core/include/akseq/codec/akao/akao_seq.h` + `.cpp` | `Track::sharedStreamOf`/`streamStart`; per-track visited-address termination (alias != loop); forward-jump handling | I-13 alias census (11 songs/26 tracks), 207b/212b/318b body decode | D2.2 |
| D2.4 | `core/src/codec/akao/akao_seq_v3_1.cpp` | full walk: tick from the delta table/`A2`, note cut (`delta-2` unless tie or flags & 5), ADSR/controller/loop/jump/tempo/meter categories, `Event::raw` fidelity | I-3 full corpus: 83/83 zero unknown, 0 desync, event counts match docs/63; I-4 tracks/notes/end-tick table | D2.3 |
| D2.5 | `tools/psfinfo/main.cpp`, `tests/ff8_decode.cpp` (new) | `--ff8-disasm`, `--ff8-coverage`, `--ff8-digest`; the digest file `tests/ff8-decode-digest.txt` | I-3, I-4, I-5 (gate scripts); digest stable across runs | D2.4 |

### D.3 Bank/sample import + use-set (PR 4-5)

| Step | Files | Work | Gate | Depends |
|---|---|---|---|---|
| D3.1 | `core/include/akseq/codec/akao/akao_bank_v3_1.h` + `.cpp` (new) | parse instrument set (16 slots, 0xFFFF, slot-0 pointer 0), regions, variable-length drum table, collection header + 0x10-byte arts (relative sample/loop, raw pitch multiplier), one Sample per unique offset | I-6 bank round-trip on 102/104a/106; bank structures equal the reference JSON (`bank_model_102.json`) | D2.1 |
| D3.2 | same | decode ADPCM to PCM (reuse `chip::spu::decodeBlock`), the END-REPEAT / END-MUTE block flags, looped/one-shot classification; absolute SPU addresses | I-7: decode every articulation of 102; loop-seam/END counts match docs/62 | D3.1 |
| D3.3 | `core/include/akseq/play/akao_bank.h` + `.cpp` | `SampleRegion`/`InstrumentSetEntry`/variable `drumKitV3`, `regionForProgram`, FF8 bank builder from the PODs; `use-set = region ∪ drum ∪ direct` with direct arts materialized as one-region instruments; default-empty fields keep FF7 untouched | I-6, I-14 (102/104a/106 + corpus totals), `akao_bank_collections` still green | D3.1 |
| D3.4 | `config/instrument_model.h` (+ `.cpp`) | mirror the 16 slots/regions/kit in the catalog (samples list, display data); no manifest format change | `instrument_model` suite; I-14 readout shows 16 slots + direct arts | D3.3 |

### D.4 Import aggregate + read-only UI (PR 6)

| Step | Files | Work | Gate | Depends |
|---|---|---|---|---|
| D4.1 | `core/include/akseq/codec/akao/akao_ff8_import.h` + `.cpp` (new) | `Ff8Song` aggregate (`sequence`, `Ff8SongInfo`, bank, instrument model, playback window); discovery order (descriptor -> seq -> set -> kit -> collections -> use-set); structured errors | I-1/I-2 sweep over 86+82; I-11 refusal cases | D2.4, D3.3 |
| D4.2 | `ui/shell.cpp`, `ui/playback.cpp` | `openSong` identifies V3_1 and calls `importFf8Song`; `driverId_ = "ff8"`; `Playback` load overload with an explicit bank; status strings via the catalog | `--selftest-ff8-open` (new) opens all songs; `--ui-strings` both locales; no playback yet | D4.1 |
| D4.3 | `ui/song_panel.cpp`, `ui/instrument_panel.cpp`, `ui/sample_view_pane.cpp` | read-only Song Info (83 payloads, tracks >24 flagged, 16 slots, regions, collection sizes, resident ARAM, use-set counts); piano roll/notation/sequencer render | visual check on 102/215/106; no crash on the 3 malformed-region songs (203/307/312) | D4.2 |
| D4.4 | `tests/ff8_import.cpp`, `tests/fixtures.manifest` | corpus sweep + digest, fixture manifest entries | **Phase-1 exit: I-1..I-4, I-6, I-11, I-13, I-14 green; 83/83 payloads and 86/86 documents open; zero unknown opcodes** | D4.2 |

### D.5 What Phase 1 deliberately does NOT do

No playback (Phase 2), no encoder (Phase 3), no conversion (Phases 4-6), no voice-allocation UI (Phase 2/6).
The calibration **factor** (P-10) and the `length`-tag check (I-9) are Phase-2 gates; the product timing law is
already settled (240-family, Appendix E). Phase 1's exit is "the app can read, display and census every FF8
song with zero unknowns" — the foundation the rest of the plan is written on.


## Appendix E — census closing pass (2026-10-17): U-13, U-15, U-21, U-22, U-23

Written by the census track (docs/63 owner). It closes the U-list rows that belonged to the sequence
census; the authoritative detail is in docs/63 and `scratch/ff8/seq/`. (Note: docs/65 has a separate
Appendix D — Phase-1 kickoff checklist; this is an additional appendix, not a replacement.)

* **U-13 RESOLVED (docs/63 §63.7.4).** 26 alias tracks in 11 songs, exact groups and target offsets
  tabulated (215 Wounded 8, 307 Fisherman's Horizon 7, 406 The Castle 5, 116 Waltz 3, Celebration 3,
  208 Unrest 1, 212a/212b 1 each). Detection rule: short track of setup events (`A1`/`FE 14`, `A3`, `AA`)
  followed by `FE 06` whose target is before the track's own start and is the start address of an event in
  an earlier track. Forward-jump variants are the intro-skip edits of 207b (24 tracks), 212b (22), 318b (18)
  plus 401's two `LoopBreak` targets. Trace confirmation: 215 Wounded shows 346 voice activations for 177
  unique-stream notes, i.e. the aliased stream really sounds twice (17 tracks / 9 unique streams).
  For I-13 and the FF8->FF7 downgrade: an alias pair becomes either two FF7 tracks or one `0xF4` overlay.
* **U-15 RESOLVED (docs/63 §63.4.6).** Note duration table identical to FF7. Pitch table is the standard
  semitone table. LFO shapes 1..12 are byte-identical to the project's FF7 `FORM_01..FORM_0C` (exact
  prefixes; FF8 tables carry one extra terminal value), so those laws can be reused verbatim. Shapes
  0, 13, 14, 15 are FF8-only tables; shape 0 (12-entry alternating ramp) and shape 14 (44-entry wave) are
  actually used by the retail set, so they must be carried as FF8 data. No separate FF8 volume/pan table
  was found beyond `vol<<8` linear scaling.
* **U-21 RESOLVED (docs/63 §63.5.3).** `CD` is a `jr $ra` no-op; the lookahead helper `0x8001B1F4` clears
  `track+0x9A` bits 0/2 when the next note-like event is a REST. So the audible span is **CC .. the next
  rest**, not CC..CD: 1,572 notes across 136 spans vs only 629 inside the encoded CC..CD markers, and in
  101/136 spans the driver's slur is longer than the encoder's markers imply. **Conversion rule: an FF8
  slur emitted into FF7 must be closed at the next rest (encoded length accordingly), and an FF7 slur
  imported into FF8 must emit `CC` at the start and accept that the span ends at the next rest.**
* **U-22 RESOLVED as posed (docs/63 §63.4.3).** There is no operand-value threshold: `A1`/`FE 0A` always
  resolve the operand as an articulation id (the two mapper functions are identity in this corpus because
  their gate flags 0x400 / 0x2 / 0x4 are dormant and every operand is < 0x80), while `FE 14` is the
  16-slot instrument bank. Per-song operand lists: `scratch/ff8/seq/ff8_program_operands.csv`; the union
  rule and per-song direct-only sets: `ff8_articulation_usage.csv` (59 of 83 payloads have direct-only
  arts; docs/62 §9.6.1 reconciles the 266-instance per-document count).
* **U-23 RESOLVED as a calibration factor (docs/63 §63.8.2, docs/61 §61.7.1).** The file's intended timing
  is the 240-family; the oracle advances sequences at the 250-family. Direct end-time test: a full 55 s
  trace of 908 puts the last key-on at 40.775 s and last key-off at 43.496 s; 240 predicts 45.18 s and 250
  predicts 43.37 s. All-corpus tag comparison: 240 median |error| 0.182 % vs 250 3.884 % (62 songs). The
  calibration is **oracle x 250/240**, verified on four cases (908 end, 102/208/213 loop periods) to
  0.1-0.3 %. **Replayer rule: pin the 240-family law (`tickRate = tempo*240/65536`) as the product
  timing; expose the constant if a sample-accurate match to the oracle is ever needed.** **O-01 is closed by
  the external verification pass (docs/66 §13):** the driver programs RCnt2 with reload `0x44E8` and PSCL /8,
  i.e. 240.000 Hz exactly, and 250 Hz is not representable on that timer. The remaining open item is
  **and the 25/24 itself is closed (O-02b)**: the driver's argument trace measures exact-240 conversion
  (raw tempo once per RCnt2 overflow, carry 0x10000, no scaling; 68.0004 ticks/s = 62,258 counts/tick), while
  the player shell runs 1.040–1.042 CPU slices per emitted audio sample (25/24), so its CPU advances faster
  per rendered second — the same reason its effect clocks (240/80 Hz, audio-side) are not scaled. This is an
  emulator-side artifact with no FF8 or product consequence (docs/64 §7.5).
* **Housekeeping for the census tables elsewhere in this plan:** the effect-matrix rows quoted in
  Appendix C are correct; the slur row should read `CC` 136 / 16 songs (not 271, which included the no-op
  `CD`), the legato rows should read "reserved no-ops `D0` 39 / `D1` 40 in 5 songs", and the ADSR row now
  has operand values (docs/63 §63.5.6: 182 events / 25 songs, e.g. 102's `B1=63` x17 and `AD=32` x5).
