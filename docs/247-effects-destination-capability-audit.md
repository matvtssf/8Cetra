# 247 — Effects-destinations capability audit (2026-12-20)

**Status: implemented and verified.** The user's report:

> "Please fix the effects destination modal details (audit and update with actual driver capabilities).
> I'm noticing one n64 driver saying it plays through the FF7 driver which isn't true anymore"

and then:

> "We need to update all MDs as well (this is a big task, please take your time on it)"

This document is the audit of the modal (the EFFECT | STORAGE | CARRIER table, the capability summary
and the APPLICATION sentence) against the build's real driver capabilities, and the list of the reference
documents that were corrected. Historical round documents are not rewritten — where they state the
pre-writer state they carry a dated banner pointing here.

---

## 247.1 What was wrong

| # | What the modal said | What is actually true (2026-12-20) |
|---|---|---|
| 1 | `N64`: "this build has no NINTENDO 64 (AUDIOSEQ) output encoder - imported songs play through the FF7 stream" | `n64` has its own registered writer (`core/src/codec/n64/n64_output.cpp`: the N64 MML sequence writer + native-anchor passthrough) and its own playback engine (`kN64Playback`, `N64Renderer`). It never falls back to FF7. |
| 2 | The same sentence for `ff8`, `ff9`, `ff4`, `ff5`, `ff6`, `ct`, `rd`, `sd2`, `sd3`, `smrpg`, `lufia1/2`, `smw`, `actraiser/2`, `ffx`, `it` | Every one of them has a registered, writable output writer. The modal asked `canBakeFor()` ("can this build insert AKAO VERSION_1_0 bake command bytes into this stream?") and called every "no" a missing encoder. That was true before the output-writer round and false now. |
| 3 | "imported songs play through the FF7 stream" as the universal no-encoder sentence | `outputTargetForSource()` is the registry: FF1/2/3 and Super Metroid still fall back to FF7, but FF5PSX/FF1PSX/FF6PSX/CTPSX/FFT/PE and all four DS rows convert to FF9, All-Stars targets SMW, MMX1/2 target Capcom V3. The sentence must name the real target or say nothing about one. |
| 4 | `N64` capability summary: "Software mixer (16 tracks / 16 voices)" | The N64 engine's note pool is per game and measured: 16 (SM64) to 24 (OoT/MM). The same file's Song List note already said "16-24 virtual voices"; the modal did not. |
| 5 | `N64` table: every row `BAKED` with `0xA3`, `0xAA`, `0xC2`, `0xAD`… carriers | Those are FF7 model opcodes the importer used to bake into the canonical FF7-shaped model — not N64 data. N64's MML sequence has its own channel volume/expression/gain, pan and reverb-send commands; its envelope script and key zones live in the soundfont/instrument bank (`docs/167` F6/F12). |
| 6 | `N64`/`IT`/`GC`/`FFX`/`DS`: table KeySplit `BAKED` beside a capability line "Native multi-sample key-split instruments" | The capability line came from `hub::driverSupportsNativeMultisample`; the table came from the AKAO-only `MusicSystemDriver::multisample` flag (true for FF8/FF9 only). The same modal contradicted itself. |
| 7 | `GC`: "pan/expression laws are unmeasured: the import is centred", "reverb/room table is unmeasured: the import is dry", envelopes `UNSUPPORTED` | GC pan is restored (register 3, 2026-11-15), the JAS envelope is projected from the bank's ENVT/OSCT oscillator (2026-11-14), and the AX AUX room is a fitted clean-room stand-in (docs/194 §194.13). GC export is a named refusal (read-only `GcOutput`), which the table's `UNSUPPORTED` had been hiding. |
| 8 | `IT`: every row `BAKED` with FF7 opcodes; envelopes/keyboard map "baked" | IT is a real writer: volume/pan are tracker sequence controls; the volume envelope and the 120-key sample map live in the IT instrument (native instrument data, docs/141). Reverb really is unsupported. |
| 9 | `FFX`: Reverb "no reverb opcode exists … defaulted ON"; envelopes with model opcodes | The measured P3 law is the per-track wet send `0x60/0x61` (docs/144, `square_ps2_export.cpp`); WD regions carry ADSR1/ADSR2 and the key range; volume `0x22` / pan `0x26` are the stream commands. |
| 10 | `N-SPC`, Suzuki and Lufia: envelope rows `BAKED` even though the profile's own comment says the instrument slot carries ADSR1/ADSR2 | They now say NATIVE with the slot/SRCN field as the carrier (the S-DSP instrument slot really is where the envelope lives). |
| 11 | `DS`: envelopes and key splits `BAKED` because there is no DS writer | The format's SBNK record carries the envelope fields and the key-split/drum records; the absence of a writer is the APPLICATION sentence's job, not a reason to call the format's native fields "baked". |
| 12 | Read-only note: "so its PSF/SPC/IT export tab is not offered" | The writer registry now has more output forms (N64 `.m64/.aseq`, FFX `.minipsf2`, …); the sentence now says "no native export is offered for this driver". |
| 13 | FFX capability summary: "Software mixer (Unlimited tracks / 48 voices)" | FFX is the PS2 SPU2, not a host mixer. The shared `maxTracks == 0 → Software mixer` test labelled it so; a zero track ceiling now has its own wording: "Unlimited tracks / 48 voices (dynamic lowest-priority voice allocation)" (`driver.cap.alloc.dynamicUnlimited`). |

---

## 247.2 The one source of truth for each part of the modal

| Modal part | Source (live, not a second table) |
|---|---|
| OUTPUT DRIVER line | the session's driver id (unchanged) |
| TARGET DRIVER picker | `config::drivers()` in release order (unchanged) |
| STORAGE / CARRIER table | `config::planInstrumentEffects(config::instrumentProfileForDriver(id), kind)` — corrected profile rows, section 247.3 |
| Capability summary | `hub::targetLimitsForDriver`, `config::driverChannelsAreSoftware`, `config::virtualVoicesForDriver`, `config::driverSupportsNativeMultisample`, `driver::driverIsReadOnly` (`ui/driver_picker.h`) |
| APPLICATION word and sentence | NEW `config::instrumentEffectApplication(driverId, profile, kind)` → `native` / `encoded` / `playbackOnly` / `noEncoder`, from the **output-writer registry** (`driver::outputDriverById(id)` + `isReadOnly()`); for `noEncoder` the sentence names `driver::outputTargetForSource(id)`'s real target |

`encoded` replaces the old `importBake` word. The catalogue key `instrument.application.importBake` is
kept, its text now names the driver's own encoder. `applicationName()` in the dialog and in the
instrument panel both call the one core function; `canBakeFor()` is no longer consulted by either (it
remains the FF7-model bake's own V1_0-only gate).

**Semantics of STORAGE after the audit:** the STORAGE/CARRIER cells state the selected driver's OWN
storage (its instrument record/field, its sequence command, FF7's kit, or Unsupported). The APPLICATION
line says whether THIS BUILD has a writer for that driver. Whether the current writer fills a native bank
field from an edited hub lane is a writer-matter named in its export report (e.g. the N64 sequence writer
drops model `0xAD`.. events: the N64 envelope really lives in the sound bank, which the sequence export
does not rewrite - see §247.7).

### 247.2.1 The real writer registry (39 catalogue rows → 22 writers)

| Writers (19 writable) | Read-only writers (3) | No writer (17) → real conversion target |
|---|---|---|
| ff7 | `capcomv3` (PendingSnesOutputDriver) | ff1, ff2, ff3, supermetroid → ff7 |
| ff8, ff9 | `gc` (GcOutput, playback engine only) | smas → smw |
| ff4, ff5, ff6, ct, rd, sd2, sd3, smrpg, lufia1, lufia2, smw, actraiser, actraiser2 | `xgpsx` (XgOutput, playback driver only) | mmx1, mmx2 → capcomv3 |
| ffx (PSF2 writer), it (module writer), n64 (sequence writer + native anchor) | | ff5psx, ff1psx, ff6psx, ctpsx, fftpsx, pe → ff9 |
| | | ff3ds, ff4ds, ctds, nds → ff9 |

Counts are asserted by `tests/driver_capabilities.cpp` (19 writable, 3 read-only; every writable writer
must never report `noEncoder`). The modal opens on the OUTPUT driver; `--selftest-ui` now builds the real
dialog, selects every one of the 39 drivers through `setTargetDriverForCheck`, and asserts the readback
application word equals `instrumentEffectApplication()`'s answer.

### 247.2.2 Playback engines and voices (what the capability summary prints)

* Software mixers (`config::driverChannelsAreSoftware`): N64 = 16 tracks and the measured **16-24 virtual
  voices** (per-game note pool, `config::virtualVoicesForDriver`); IT = 64 tracks / 256 virtual voices
  (from its PlaybackProfile). The modal used `max(budget.channels, profile.voices)` for both and printed
  "16 voices" for N64.
  A hardware engine with NO architectural track ceiling (FFX: 48 SPU2 voices, `maxTracks == 0`) is NOT a
  software mixer: it now uses `driver.cap.alloc.dynamicUnlimited`.
* Multisample: one predicate, `config::driverSupportsNativeMultisample` (moved to
  `config/driver.h` from `hub/multisample_bake.cpp` so `instrument_standard.cpp`'s compile-time check can
  read it). True for ff8, ff9, ffx, n64, gc, it and the DS rows (ff3ds/ff4ds/ctds/nds — the old hub
  list answered false for ff3ds/ctds while true for ff4ds/nds, a same-format disagreement fixed here).
  The AKAO-only `MusicSystemDriver::multisample` flag is left as the import's high-note ProgramChange
  gate (FF8/FF9 only); `keySplitAgreesWithMultisampleCapability` now checks the key-split storage row
  against the hub predicate, not the old flag.
* Sample memory comes from `targetLimitsForDriver` (unchanged); N64/IT correctly print no ARAM line
  (software engines declare no fixed sample ceiling).

---

## 247.3 The profile corrections (`core/src/config/instrument_standard.cpp`)

The storage rows now name **the driver's own storage**, not the FF7-model opcodes its importer once
baked. Native rows name the field; the compile-time check `nativeDataClaimsAreHonest` requires a
carrier (it no longer pretends only AKAO V3.0+ can have instrument-level fields).

| Family (ids) | Volume / Pan / Reverb | Attack / SustainRate / SustainMode / Release | KeySplit |
|---|---|---|---|
| N64 (`n64`) | MML channel volume / expression / gain; channel/layer pan; reverb send | NATIVE: soundfont instrument envelope script (bank) | NATIVE: soundfont instrument key zones (3 TunedSamples) |
| IT (`it`) | IT volume column / channel/global volume; pan columns/envelope; Reverb UNSUPPORTED | NATIVE: IT instrument volume envelope segments | NATIVE: IT instrument keyboard map |
| GC (`gc`) | GC DSP volume; register-3 pan; AX AUX clean-room room send | NATIVE: JAS instrument volume oscillator (ENVT/OSCT, bank) | NATIVE: IBNK instrument key regions |
| FFX (`ffx`) | SquarePS2 0x22 volume; 0x26 pan; 0x60/0x61 per-track wet send | NATIVE: WD region ADSR1/ADSR2 | NATIVE: WD instrument key regions |
| N-SPC (`smw`/`actraiser`/`actraiser2`/`smas`/`supermetroid`) | unchanged S-DSP sequence commands ($ED/$EE, $E1/$E2, $F5/$F6) | NATIVE: instrument slot +1 ADSR1 / +2 ADSR2 | unchanged $E0 resolution |
| Suzuki/Lufia (`sd3`/`smrpg`/`lufia1`/`lufia2`) | unchanged $E2 / $E7 / $FA-$FB | NATIVE: SRCN table ADSR1/ADSR2 fields (release stays "KOFF release") | unchanged $DE |
| DS (`ff3ds`/`ff4ds`/`ctds`/`nds`) | SSEQ 0xC1/0xD5 + velocity; 0xC0 pan; Reverb UNSUPPORTED (no DS reverb) | NATIVE: SBNK record fields (DS 127 = fast; SSEQ 0xD0/0xD3 can override) | NATIVE: SBNK key-split / drum record |

FF8/FF9, FF7 and the AKAO SNES rows were already right and are unchanged. The source-only PSX/NDS
import profiles (`ff5psx`, `ff1psx`, `ff6psx`, `ctpsx`, `xgpsx`, `fftpsx`, `pe`, and the Capcom rows) keep
their existing import-bake text: those rows describe what the importer bakes into the canonical model
(the APPLICATION sentence says there is no output writer for them, and names the real conversion target).

---

## 247.4 What the modal now shows (verified)

Screenshots (real dialog, `--shot-dialog instdest:<id>`): `scratch/shots/instdest-n64.png`,
`instdest-ff8.png`, `instdest-it.png`, `instdest-gc.png`, `instdest-smw.png`, `instdest-ff1.png`,
`instdest-capcomv3.png`, `instdest-n64-ja.png`.

N64 after the change:

```
VOLUME   BAKED   baked as MML channel volume / expression / gain (vol, volexp, ...)
PAN      BAKED   baked as MML channel/layer pan (pan, panweight)
REVERB   BAKED   baked as MML reverb send (reverb); the room preset gives the ...
ATTACK   NATIVE  native: soundfont instrument envelope script (bank)
... (all four envelope rows)
KEY SPLIT NATIVE native: soundfont instrument key zones (3 TunedSamples per ...)
capabilities: Software mixer (16 tracks / 16-24 virtual voices) | Monophonic per track (... ) |
              Native multi-sample key-split instruments
application: this build has its own NINTENDO 64 (AUDIOSEQ) output encoder - values its instrument
             data cannot hold are written into its sequence stream when a song is converted
```

Other rows: FF8/FF9/IT/FFX/SMW → "this build has its own … output encoder"; GC/XG/Capcom V3 →
"{driver} is a playback-only driver in this build - there is no {driver} output encoder, so native
export is not available"; FF1 → "this build has no FINAL FANTASY I output encoder - its songs are
converted to the FINAL FANTASY VII driver"; PE/NDS/FF5PSX → the same sentence naming FF9.

---

## 247.5 Verification

| Check | Result |
|---|---|
| `driver_capabilities` (new ctest, `tests/driver_capabilities.cpp`) | prints the 39-driver matrix; 0 failures: application word matches the writer registry for all 39, every writable writer is non-`noEncoder`, key-split == `driverSupportsNativeMultisample` for all 39, N64 `encoded`, GC/XG/Capcom V3 `playbackOnly`, FF1/PE/NDS `noEncoder`, writer counts 19/3/17 |
| `instrument_standard` | 423 checks, 0 failures (includes the new N64/FF8/IT/SMW/GC assertions and the multisample-capability agreement) |
| `instrument_bake`, `target_effects`, `driver_registry`, `multisample_bake` | all green after the change |
| `--selftest-ui` (the real dialog; built and run as `build-ui/ui/akseq-verify.exe` because the user's running `akseq-qt.exe` held the normal output file) | `effect destinations application: 39/39 driver(s) match the writer registry -> PASS`; N64/FF8/FF9/IT/FFX/SMW/GC/XG/Capcom V3/FF1 lines all PASS; the whole run PASS |
| `--locale en --ui-strings` and `--locale ja --ui-strings` | both resolve (new keys `instrument.application.playbackOnly`, `…noEncoderTarget`, `driver.cap.voices.range`) |
| screenshots | inspected: N64 table NATIVE/BACKED rows and 16-24 virtual voices; no "FF7 stream" anywhere |

A deliberately broken build (the old `canBakeFor` check restored) fails the new `driver_capabilities`
assertions for all 19 writable writers, and the old N64 screenshot would show "no ... output encoder".
The selftest dialog check would read `application=noEncoder` for N64 and fail.

---

## 247.6 Documents updated

The 2026-12-20 edits are:

* `docs/81-instrument-standard.md` — the two-facts section, the storage vocabulary and the compile-time
  check table corrected inline; the "no native FF8/FF9 output driver", "FF4-6 rows are declarations" and
  "only AKAO V1 writable" open items annotated SUPERSEDED; a dated update banner at the top.
* 21 historical round documents carry a dated capability-audit banner (they are records of their
  round, not rewritten): `docs/44-ff5-snes-akao-reference.md`, `docs/68-ff8-input-driver.md`,
  `docs/74-ff9-input-implementation-plan.md`, `docs/79-ff8-drum-instrument-pan-reverb.md`,
  `docs/83-output-drivers-and-plugins.md`, `docs/86-output-targets-and-kept-tracks.md`,
  `docs/88-driver-fidelity-and-export-fixes.md`, `docs/90-ff7-to-snes-convert-and-sample-manifest.md`,
  `docs/119-xg-input-driver.md`, `docs/118-smd-wds-fft-engine.md`, `docs/120-universal-hub-project-and-batch-plan.md`,
  `docs/121-nds-nitro-2sf-format.md`, `docs/144-ffx-ps2-support.md`,
  `docs/158-hub-is-the-editor-decision.md`, `docs/164-driver-list-release-order.md`,
  `docs/167-n64-import-design.md`, `docs/168-n64-implementation-plan.md`,
  `docs/189-central-format-playback-design-2026-11-13.md`,
  `docs/192-convert-original-source-only-2026-11-13.md`, `docs/194-gamecube-jaudio-driver.md`,
  `docs/195-gamecube-jaudio-facts.md`.
* `docs/driver-status.md` — Parasite Eve now targets FF9 (not FF7); Xenogears now targets its own
  `xgpsx` playback driver (not FF9); a dated update line.
* `docs/215-cross-driver-conversion-checklist.md` — states the current multisample predicate (and its
  move to `config/driver.h`) and the DS rows now in the native-multisample list.
* `docs/README.md`, `README.md`, `README.ja.md` — link to this audit; the docs index gains the 247 row.
* `docs/STATE.md` — one dated entry for the audit.
* `docs/77-driver-effect-matrix.md` and `docs/84-writing-a-driver.md` did **not** need a change: the
  matrix is a per-format command reference (the nine drivers it covers are unchanged) and the driver
  guide does not claim FF7 is the only writer. `library/drivers/*.md` likewise already names all output
  writers (the kit was updated in its own round).

---

## 247.7 Open limits (named, not fixed here)

* `PlaybackProfile::rendererBuilt` for the S-DSP family is false in `config/driver.h` while the session's
  `runningPlaybackForSession()` promotes it to running when `sdspRendererActive()`; the effects modal does
  not print a declared-vs-running engine line, so it does not repeat either side. Reconciling that profile
  flag is a playback task, not a destination-table row.
* The N64 sequence writer does not write the sound bank/set (docs/167 §167.10), so bank-resident envelope
  and key-zone edits are format capability, not an export promise; the N64 export report still names what
  the sequence writer can/cannot carry. `hub::realizePsxSequence` emits model `0xAD`.. events for an
  envelope lane; the N64 writer counts them as dropped (`N64WriteStats::droppedAdsrEvents`). FFX is
  similar: its BGM writer handles volume/pan/wet-send but drops model `0xAD`.. events; the WD region ADSR
  is written from the bank articulation. This audit did not change any writer.
* Source-only driver rows still describe the import bake into the canonical model, not a native writer -
  there is no writer for them to describe.
