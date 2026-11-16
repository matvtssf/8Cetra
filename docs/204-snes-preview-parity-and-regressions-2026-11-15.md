# 204 — SNES round 2026-11-15: preview == sequencer, and the Lufia / SMRPG regression list

**Round type:** fix round + architecture increment. **Trigger:** the user's report after the GLM-attempted round —
"Lufia 1 and Lufia 2: notes are playing multiple times when they should either be fading out or ending. drums. Lufia
2's instruments don't load correctly in the sequencer view, preview view plays them kind of OK. pitch bends are
missing too." / "Super Mario RPG: The echo is not working. GLM claims drums don't work on SPC which is a load of horse
shit. 'Invincible Star' is playing a ton of sawtooth waves instead of drums." / "I don't know why but preview also
doesn't play the same as sequenced, they're supposed to be exactly the same except one is in its own sandbox. We
shouldn't be making a preview driver and an in-app-sequence driver, they should be exactly the same."

The third sentence is the one this document is mostly about, because it turned out to be the CAUSE of most of the
first two.

## 0. One screen

The sequencer and the Song List preview were building **different documents**. `Playback::load` handed
`buildSdspEngine` whichever sequence existed as `playbackSequence_`; for the N-SPC / Suzuki / Lufia families that is
the **PS1 Player's bridged AKAO copy** (`ninspcToAkao` / `suzukiToAkao` / `lufiaToAkao`), because the Player cannot
walk those drivers. The preview projects the **native** source-byte model. Measured on the shipped chain (gate
`gate_song_info` section [P], session vs preview, before the fix):

| fixture | session (what the user heard) | preview |
|---|---|---|
| Lufia II 101 Time of Judgement | 342 notes, echo **absent** | 404 notes, echo present,enabled |
| Lufia I 01 Departure | 1299 notes, echo absent | 1379 notes, echo present,enabled |
| Super Mario RPG 116 Invincible Star | engine **REFUSED**, session fell back to the PS1 Player | 310 notes, 28 DIR samples, echo enabled |
| Seiken Densetsu 3 101 Not Awaken | 49 notes, echo **absent** | 49 notes, echo present,enabled |

That single defect is the user's whole list:

* **Lufia retriggered notes / no fade-out**: the bridge re-articulates tied notes and re-times the gate law.
* **Lufia II instruments wrong in the sequencer, preview OK**: the bridge reassigns programs to AKAO ids; the native
  bank rows (and the pane that reads them) are the correct identity.
* **Lufia pitch bends missing**: the bridge quantizes `$F6` detune and drops the LFO lanes the native projection
  carries.
* **SMRPG echo not working**: the session had no S-DSP echo state at all (absent), because the bridge does not carry
  the snapshot's echo.
* **SMRPG drums as sawtooth**: with the engine refused, the session fell back to the PS1 Player walking the bridged
  copy, whose drum handling sounds the track's MELODIC instrument transposed by the drum key — a pitched, buzzy tone.
  The preview (native engine) played the kit rows.

## 1. The one build (`play/session_build`)

New `core/include/akseq/play/session_build.h` + `core/src/play/session_build.cpp`:

* `SessionPlanRequest` / `buildSessionPlan` — the ONE plan construction: the document's projection (or the shell's
  authoritative hub carrier when it diverges, docs/158 D158-4) -> `hub::projectDocument` -> `scheduleFromHub` ->
  `validateHubSchedule`. `requireTempo` is the preview's one caller rule (a plan with no tempo keeps the documented
  Player fallback rather than auditioning the engine's default rate, docs/189 189.24); the loaded session's transport
  owns its rate and builds.
* `SdspSessionRequest` / `buildSdspSession` — that plan + the snapshot material through the SHARED
  `buildSpcSdspMaterial` DIR join (ARAM + DIR page + the 128 DSP registers as one value) + the engine configured from
  the material's own PMON/NON/FLG/MVOL. Every refusal is a sentence and no renderer is handed back.
* `sdspEchoLabel` — the one spelling of `snesEcho[present,enabled]` / `[present,disabled]` / `[absent]` the surfaces
  and checks read.

Four hand-written copies of the same law became one: `Playback::buildSdspEngine` (the loaded session),
`MainWindow::startSdspPreviewEngine` (the Song List preview), `MainWindow::sdspEngineReportForCheck` (the diagnostic
probe), and `MainWindow::startPreviewPlanRenderer` (the N64/NES/software-mixer/SPU2 previews, which now also take
`buildSessionPlan`).

**The fix at the funnel**: `Playback` gained `bridgedPlaybackCopy_`, set by the three bridge blocks. The native engine
gets the session document when the prepared copy is a BRIDGE; a bake or a velocity copy is not a bridge and keeps the
prepared-copy route. The Player keeps the bridge, which is what it needs.

**Stale-report defect found by the new gate**: `buildSdspEngine` never cleared `sdspEngineBuildSummary_`, so a session
whose engine REFUSED described the previous song's plan (SMRPG 116 reported SD3's "49 notes, 120.48 BPM"). Both the
summary and the refusal are cleared at the load funnel now.

## 2. The V4 preview that auditioned nothing (CT)

The AKAO SNES V4 decode was written twice. `openV4Spc` used `decodeFf6SpcToFf7` (plus the BSGAME envelope fill); the
preview preferred a registry driver's `decodeSpc`. On `CTSNES/101 Presentiment.spc` the registry call fails where the
open route's succeeds, so the row auditioned **nothing at all** — no sound, no named refusal, just the generic preview
error — while the same song opened and played. `decodeV4SnapshotModel` (one file-static in `ui/shell.cpp`) is now the
single decode for both. MEASURED after: CT 101 session = preview = 223 notes, 18 DIR samples, 97.656630 BPM, echo
present,enabled, preview peak 4935 (was: preview refused).

## 3. The check that measures it (gate_song_info [P])

`MainWindow::snesPreviewParityForCheck(fixtures)` opens each fixture as a SESSION (`openSong`, the shipped open
route), reads the session engine's own build summary, then drives the SHIPPED Songs-tab preview for that row
(`previewSongByIndexForCheck` -> the real `previewPlayRequested` connection) and reads the sandbox RENDERER's own
label. The two must agree on: plan note count, resolved-sample count, DIR row count, tempo, and echo state — and the
preview must render audio. A preview that fell back to the Player fails the ENGINE IDENTITY assertion instead of
passing as merely "audible".

`gate_song_info` [P] PASS, 10/10 SNES families, session numbers identical to preview numbers:

| family | fixture | notes | DIR | BPM | echo | preview peak |
|---|---|---|---|---|---|---|
| ff4 | FF4SNES/01 The Prelude.spc | 1129 | 6 | 97.656630 | present,enabled | 2822 |
| ff5 | FF5SNES/101 Ahead on our Way.spc | 1644 | 18 | 141.056992 | present,enabled | 5948 |
| ff6 | FF6SNES/101a Opening Theme (part 1).spc | 311 | 12 | 40.065451 | present,enabled | 2255 |
| ct | CTSNES/101 Presentiment.spc | 223 | 18 | 97.656630 | present,enabled | 4935 |
| rd | RDSNES/01 Summer Day.spc | 934 | 11 | 72.116881 | present,enabled | 4171 |
| sd2 | SD2SNES/01 Fear of the Heavens.spc | 1056 | 18 | 39.060791 | present,enabled | 6991 |
| sd3 | SD3SNES/101 Not Awaken.spc | 49 | 10 | 120.481928 | present,enabled | 11580 |
| smrpg | SMRPGSNES/116 Invincible Star.spc | 310 | 28 | 142.857143 | present,enabled | 23030 |
| lufia1 | Lufia1SNES/01 Departure.spc | 1299 | 42 | 149.252410 | present,enabled | 18613 |
| lufia2 | Lufia2SNES/101 Time of Judgement.spc | 342 | 34 | 120.480076 | present,enabled | 11776 |

`tests/session_build.cpp` (fixture-free, 15 checks, registered in ctest) pins the builder's own contract: a carrier is
the plan and says so, the DIR join resolves exactly the decodable rows, `requireTempo` refuses a tempo-less plan while
the session request builds it, every refusal is a sentence with no renderer, and the session-shaped and preview-shaped
requests report identical facts and render byte-identical PCM over 6000 frames.

## 4. Lufia 1 / II

*(subagent `deepseek-flash:lufia`, commit `c27aea11`; the pane half in `83e7fc5c`)*

**§4.1 Notes retriggered instead of fading/ending — the tie fold used the WRONG segment.** docs/203 continued a chain
only while the **next** segment was `gate > dur`. Both drivers decide from the **previous** segment (L1 `$1958-$1966`
compares `$0268`/`$0270`, a copy of the previous long note's `dur`/`gate` written at `$19C7`/`$19D0`, then the sounding
pitch; L2 `$3704-$370E` tests `$2D`, the previous note's gate countdown loaded at `$371E`). A staccato segment inside a
held chain was therefore re-attacked — the user's "notes are playing multiple times when they should be fading out or
ending". MEASURED: 154 spurious attacks on L1 35 Journey's End alone (47/30/15/15/47 per track); plan note counts now
equal the driver model, L1 35 **4867 → 4641**, L2 101 **404 → 342**, 103 615 → 547, 108 1479 → 1460, 113 4121 → 4069,
207 2531 → 2506. Oracle onset A/B (Journey's End track 1, 20 s): oracle 39 onsets, engine 45 → 41, extras 7 → 3 with
the same f0 trajectory on both sides; full-mix corpus, all 8 required songs within −1.8…+0.2 dB.

**§4.2 Drums.** Each kit row's own ADSR now reaches the engine — the driver loads the hit's instrument from the kit
table on every hit (`$1EC9` L1 / `$420F` L2), and the projection had left percussion tracks on program 0's melodic
lane (now 632 kit lane points on L1 35). Kit rows now carry their trigger key (all 11 of Journey's End's drum records
claimed key 60; their real keys are 49/55/38/40/52/48/45/41/42/46/36). An unmatched **L2** percussion note is now
SILENT like L1's (the scan at `$3726-$3753` precedes the KON inside `$420F` and RETs after the KOFF). Where the
material is unambiguous the drums already matched note-for-note (L2 108 solo tracks 105/105, 101/102 at dt −12 ms).
Named residual: L2 drum tracks run 3–5 dB under the oracle on some rows with the SAME crest factor — a per-row scalar,
next round.

**§4.3 Pitch bends — the driver retunes a SOUNDING voice.** Probe from L1 01 Departure: a tied C4 (dur 24, gate 192)
with `$F6 80`, then `$F6 90` at tick 24 while the voice sounds → oracle f0 252 → 287 → 258 Hz, i.e. **+204 cents =
12·log2(0x90/0x80)**. The projection only folded detune into *later* notes, so in-note retunes were unheard and no slide
was ever emitted (the app's own report: `bent=0`). Mid-note retunes are now `HubPitchSlide` points (1 tick, the
driver's next-tick pitch update): 0 slides before on every song; after, L1 12 Battle #1 152/51/76, L1 26 24, L1 27 4,
L1 32 114, L2 113 219, L2 201 156, L2 212 36. The L2 LFO vibrato was already right (L2 116 track 1 swing
561→619→561 Hz vs the oracle's 550→617→550).

**§4.4 "Instruments don't load correctly in the sequencer view" — a UI defect, fixed in `83e7fc5c`.** The Instruments
pane listed the **FF7 catalogue** ("INSTRUMENTS (128)", Sine Wave Mid / Bsine / prophet, NAME/SOURCE empty, "no key
map") for Lufia II while the Samples pane and the bank were correct. Cause: `InstrumentPanel::setBank` stored the bank
with `bankOwner_ = std::move(bank)` and then tested the moved-from PARAMETER for "does the bank carry names?" and "does
it declare its grouping?", so every bank-with-names session fell through to the 128-name FF7 model and its
`instrumentLayout` was dropped. Instrumented: `setBank count=38 names=38 layout=38` immediately followed by
`model_instr=128 programs=128`. Fixed to read `bank_`; Lufia II now shows "INSTRUMENTS (34)", SMRPG 101 "INSTRUMENTS
(38)" with its drum kit rows and a populated KEY MAP REGIONS strip (screenshot-verified). The same commit fixes the
pane's other zero facts: `decodeLufiaSpc` never filled `Sequence::noteCount` (the Song Info card read "0 notes" over a
full piano roll) and the card's BPM only scanned for Tempo events (Lufia's tempo is in the header), so it read "0.00
BPM" over a transport at 120.48 — now 450 notes / 120.48 BPM on L2 101.


## 5. Super Mario RPG

*(subagent `deepseek-flash:smrpg`; commit `bfba4d91`)*

**§5.1 The echo was never broken — the funnel was.** docs/186's "the `.spc` block is a pre-service boot image"
hypothesis does NOT transfer to SMRPG. A census of all 103 snapshots (`scratch/smrpg/echo_census.py`) finds echo
enabled in 100/103, EON != 0 in 97/103, EVOL != 0 in 100/103, MVOL 64 everywhere, EDL 0..15; the driver writes only
FLG literally, and EDL/EFB/EVOL/EON are the song's own captured values. The engine's wet return, measured against
spcplay (oracle wet = the same `.spc` rendered with EON/EVOL zeroed and FLG echo-disabled, subtracted from its full
render; engine wet = `ENGINE_AB_ECHO=off` subtracted and cross-checked with `=solo`):

| song | oracle wet/dry | engine wet/dry |
|---|---|---|
| 116 Invincible Star | −11.64 dB | −11.17 dB (final build −11.24) |
| 128 Beware the Forest's Mushrooms | −11.67 | −11.82 |
| 135 Welcome to Booster Tower | −6.60 | −8.78 |
| 108 Where Am I Going | −16.10 | −16.40 |
| 106 The Sword Descends | −12.39 | −12.71 |

Wet energy per frame is flat across 32k / 44.1k / 48k (0.0626 / 0.0625 / 0.0625), so the host-rate conversion is not
killing it either. **Named residual, not fixed:** our wet return is systematically darker (116 centroid 1196 Hz vs the
oracle's 2231 Hz; per-band within ±2.3 dB) — not the user's symptom and not silence.

**§5.2 Drums: the native chain is right; two wrong-sound paths closed.** 116 Invincible Star: 310/310 notes, 28/28
DIR rows, 82/82 hits on their own drum rows; hit-by-hit against spcplay inside the plan's 768 ticks, track 2 = 39
pairs r median **1.000** (0/39 below 0.5), track 5 = 69 pairs r median **0.999** (0/69 below 0.5), band energy within
±0.9 dB, full mix −16.70 dB vs the oracle's −17.06. 112 Hello Happy Kingdom 537/537 routed, its percussion track r
0.994. The user's sawtooth was the sequencer's PS1-Player fallback on the bridged copy — removed by `bbf51de8` before
this sub-round measured.

* **Fix 1** (`core/src/hub/source_byte_projection.cpp`): a Suzuki kit hit with no bank row is now SILENT, counted and
  NAMED, instead of playing the track's melodic row transposed by the drum key. Justified by the driver's own handler
  (`$0FE9` reads the kit entry's program and calls `$1260`; there is no path back to the track's instrument). Corpus:
  52,892 hits → 52,882 routed, 0 keep the melodic program (was 10, all in `999 Enter Battle`, 1746 → 1736 notes). The
  N-SPC branch is deliberately unchanged (no byte-level law for that driver's misses measured).
* **Fix 2** (`core/src/play/sdsp_engine.cpp`, `buildSpcSdspMaterial`): the legacy-ordinal fallback now fires only for a
  row that NAMES NO DIR slot. A named-but-undecodable row used to sound whatever sample occupied its ordinal — for a
  drum row an arbitrary wave/melodic sample at the drum key. Corpus: 2506 named rows, **0** named-but-undecodable,
  **0** ordinal-rescued, so this is a guard against the wrong sample, not the reported cause; row resolution is
  unchanged (116 28/28, 101 38/38, 112 28/28, 104 13/13, 105 19/19).
* 104 Bowser's Castle and 105 Fight Against Bowser have an EMPTY header kit and zero percussion hits — their "drums"
  are melodic programs, so docs/202's "Fight Against Bowser ch6 348/348 pairs" measured a non-percussion track.

**§5.3 The docs/202 claim, settled.** "Kit samples cannot be carried by an `.spc` snapshot / they are DMA-loaded at hit
time" is **wrong in mechanism**. The undecodable entries are STALE ZERO-PAGE SLOTS: 116's header kit block at `$2000`
holds 8 entries (notes 0–6, 11 → drum rows 20–27) while the driver's runtime table at `$6A` holds 12; the four extras
name programs whose SRCN byte at `$4680` is `$FF` because the song never loaded them (the loader writes `slot[note]`
and does not clear the rest). 717 such slots corpus-wide. The claim's clause "no routed hit in any corpus song
references one" is false — `999 Enter Battle` has 10 — and those are now silent as the hardware is.

**§5.4** Checks: `tests/source_byte_projection` +3 (70/70) and a new `[16]` section in `tests/snes_echo` +4 (131/131),
each proven to fail on the pre-fix code; `snes_auto_bank` 22/22, `hub_planner` 248/248, `suzuki_spc` 676/676; zero
warnings. Probes rebuilt only through `scratch/ab_rebuild.ps1`.


## 5a. Follow-up: the ROM route's kits, the echo card, and Lufia II's drum accents

The user's next two reports after the round above, each measured and fixed (`57cf5f53`, `09e7c5e3`):

**"Happy Adventure, Delightful Adventure, Let's Try, Super Pipe House, all missing drum kits" (SMRPG through the ROM).**
This was the SHIPPED ROM route, not the `.spc` files: the synthesised cartridge image's zero page is a captured blob of
the GAME's state, not this song's post-load state, and the Suzuki loader copies the five-byte header kit
[note, program, key, volume, pan] into a four-byte zero-page table (SMRPG `$6A`, SD3 `$75`) that the percussion handler
reads per hit. For SMRPG song 0 the runtime words read programs **133 / 9 / 231 / 16 / …** where the header says
**68 / 61 / 62 / 53 / …**, so the bank built ONE drum row from a twelve-entry kit: the ROM route's Instruments pane read
"INSTRUMENTS (27)" with only "026 Drum 1: Instrument 9", while the same song's `.spc` rip read "INSTRUMENTS (38)" with
Drum 0..11. FIX: `buildSnescartSpcFromRom` replays the loader's copy from the header it already holds
(`scratch/smrpg/kit_source_probe` now decodes twelve matching entries from both). VERIFIED by screenshot on the shipped
route: SMRPG song 0 via `--rom` now reads "INSTRUMENTS (38)" with "026 Drum 0: Instrument 68 … 030 Drum 4: Instrument 67"
and Drum 11 below.

**"Lufia 2 … missing the volume commands on drums (is it velocity?)".** L1's drum path provably skips the velocity cell
(`$1956 BMI $1995`), which is why drum hits were hard-coded 1.0; the L2 percussion path takes the instrument load with
the velocity applied — on the oracle the first eight hits of L2 108's drum roll are ~30 dB below the flat-1.0 engine
hits. FIX: a Lufia II drum hit now carries the stream's `vel` operand (vel/127); L1 keeps 1.0. L2 108: **425 drum hits**
now carry it (of 1054 notes below unity), and the full mix stays −1.3/−1.7 dB under the oracle. Named as oracle + ear
evidence for L2, not a byte-level disassembly of its percussion tail.

**The Song Info DSP ECHO card read the decoder's copy, not the plan.** For Lufia II 101 the card read "Delay Line Enabled
OFF / EVOL 0 / EON 0x00" over a plan carrying echo ON with EDL 8, EFB 88, EVOL 0.339, routing 0xFF (`engine_ab`'s
`echo|` line). The card now overlays `sessionHubScore_.echo` on the document's state, so it describes what sounds —
screenshot-verified: "Delay Line Enabled ON / EDL 8 x 16 ms = 128 ms / Feedback 88 / Echo Volume 43 / Routing 0xFF".

## 5b. Follow-up: the N-SPC vibrato, measured against the law already on record

User report: *"one last n-spc thing - can you please remeasure the vibrato? ActRaiser 1 and some other N-SPC songs'
vibrato are far too deep"* (`60a27d0e`).

docs/132 §9.8.6 already records the measured law from three headless Mesen captures: peak-to-peak = **0.778 × depth**
cents (constant across octaves), and the phase accumulator adds `rate` per **driver tick**, so f = rate × ticks/s / 256
with ticks/s = the song's own tempo (bpm/60 × PPQN). The hub projection published `depth/64 semitones × 200` =
**3.125 × depth** p-p — 4.02× the hardware — and a fixed `rate × 0.15` that assumes 38.4 ticks/s.

| fixture | hardware (Mesen) | hub plan before | hub plan now |
|---|---|---|---|
| ActRaiser 1 "04 Fillmoa" `$E3 20 30 100` | 5.464 Hz, 75.6 c p-p | 4.50 Hz, 312.5 c | **5.49 Hz, 77.8 c** |
| ActRaiser 1 "13 Satan" `$E3 36 13 120` | 5.464 Hz, 93.1 c | 5.07 Hz, 375.0 c | **5.65 Hz, 93.4 c** |
| SMW "02 Title" `$DE 35 17-19 64` | 8.586 / 7.51 Hz, 46.4 c | 2.55–2.85 Hz, 200 c | **7.78–8.70 Hz, 49.8 c** |

`HubVibrato::depthCents` is documented peak-to-peak and the engine swings ±depth/2, so the measured law goes in as
stated. The nibble form (`depth ≥ 0xF0`) is a different dialect unit this round did not measure: it keeps its old
reading and is named, so an unmeasured family is not silently rescaled. The report also used to claim "N vibrato depth
point(s) NOT projected" while the plan carried vibrato — the effect-lane reader sees the same `$E3` commands as lane
points, so the count described a gap the audio did not have; the Control-path vibrato is now reported as PROJECTED
with the law named, and only genuinely dropped points are named as gaps.

## 5c. Still open after this round

* **SMRPG's echo on the ROM route.** The `.spc` route carries the snapshot's captured DSP echo block and the engine's
  wet return matches spcplay (measured −11.24 dB vs −11.64 on 116, etc.). A synthesised cartridge image has no such
  block: `buildSnescartSpcFromRom` writes only the DIR page and MVOL, so the Song Info card reads EDL 0 / EFB 0 /
  EVOL 0 / EON 0x00 and the engine plays dry. The per-song echo parameters are the driver's SONG-START state, not
  stream commands — no SMRPG stream in the corpus carries `$FC EchoConfig` (twelve checked; the decode handles it for
  the songs that do use it). Closing this needs the per-song echo values embedded in the generated cart table (the
  repo already generates committed tables from fixtures, so the mechanism exists) or a driver-init model.
* **SMRPG drum rows on the ROM route.** The kit table is now correct (12 entries, same programs as the rip), but one
  drum row's sample slice differs between the synthesised image and the rip: bank row 32 decodes **2808 bytes** in the
  ROM image against the rip's **1125** (kit entry 6, program 53, DIR slot 20, start B3D3). That is a sample-slice
  table defect in `tools/make_snescart_tables.py`'s data, not a projection law — the reported "couple of glitches in
  its drum kit" is the class it belongs to, and it needs a table regeneration to fix.

## 5d. The ROM route's echo, measured from the running game (and the kit slice behind "a couple of glitches")

The user's correction was right: **the cartridge has the echo state, and it was our synthesised image that dropped it.**
Measured with the Mesen 2 MCP on the *running* game (headless, the trusted fork), while the SMRPG title theme played:

```
EDL = 4   EFB = 106   EVOL = 9   FLG = 0x00 (echo write ENABLED)   MVOL = 64/64   EON = 0x70/0x74/0x71/... per voice
```

Identical to the same song's `.spc` capture, and the driver keeps those values in **zero page `$64..$66` = `04 6A 09`**.
`buildSnescartSpcFromRom` wrote only the DIR page and MVOL 0x7F, so the ROM route planned an all-zero echo block and
played dry. The fix moves those values into the generated tables: `tools/make_snescart_tables.py` now captures each
song's EDL/EFB/EVOL/EON/FLG/FIR **and MVOL** from its own snapshot, `SnescartRomSongRow` carries them, and the synthesis
writes them into the DSP block. Verified on the shipped route by screenshot: SMRPG song 0's DSP ECHO card reads
"4 × 16 ms = 64 ms, Delay Line Enabled ON, EDL 4, EFB 106, EVOL 9, EON 0x31, FIR Flat" (all zeros before).

**The drum-kit glitch had a second cause, in the same table.** The generator's BRR walk cannot terminate SMRPG 101's
slot 20 (start `$B3D3`; a block header > 12 mid-stream), so the slot was recorded EMPTY, the synthesis wrote nothing,
and the DIR entry still pointed there — the engine decoded zeros past the sample (2808 bytes against the rip's 1125),
which is what played as a broken kit piece. Samples are contiguous in ARAM, so the next slot's start bounds the slice;
the generator now falls back to that gap when the walk refuses. Verified: bank row 32 reads `bytes=1125 loop=0` from the
ROM image, identical to the rip.

**Sound effects no longer loop.** The user: "gemini stupidly thought sound effects should be looping when they should
not be." Both switches go off after any effect loads (`applySoundEffectPlaybackPolicy`, called by the NES/N64/SNES
effect openers): the transport's loop toggle (the engine path wraps only while `sdspLoopRequested_` is on) and the
Markers tab's "follow the song's own loop jumps" policy (the Player path's `loopEnabled_`). The marks stay visible;
playback never wraps at them. Songs are untouched.

## 6. Named open items

* **PS1/NDS sessions** still run the Player on both routes, but the preview builds its `PlayerOptions` in
  `previewPlayBytesCore` while the session builds them in `Playback::load`; that pair is not unified by this round
  (the reported families are the S-DSP ones, and the Player IS those targets' declared engine).
* **`buildSpcSdspMaterial`'s ordinal fallback** used to fire for a NAMED slot that failed to decode, which could sound
  an arbitrary sample as a "missing" row. See §5.2 for the SMRPG subagent's measurement and guard.
* **Velocity side table on a bridged SNES document**: the native engine plans the source document, so a per-note
  velocity edit (a Player-only expansion) does not reach the S-DSP engine. Named, not changed here.
* **A bridged family converted to a DIFFERENT SNES writer** (e.g. an ActRaiser/N-SPC snapshot whose output driver the
  user switches to FF4): the native engine now plans the source document (the source-byte model), while the Player and
  the export still own the target bake. Before this round the engine planned the baked/bridged copy but still labelled
  the projection with the SOURCE driver, which is the worse of the two; the cross-family case is the Player's and the
  writer's to make, and the engine's job is the session's own document. Named as a deliberate reading, not measured
  against a user report this round.

