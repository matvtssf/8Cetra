# 156 — docs/120 H2+ schedule: adapters, planner, project integration

Date: 2026-11-03. Status: **schedule/plan only, no product code.** This is the "then docs/120 planner/H2+ as
schedulable" step the user ordered after the MIDI phase (docs/153), the H1 hub spike (docs/154) and the `.8CT`
project v1 (docs/155). It turns H2–H4 of
[docs/120](120-universal-hub-project-and-batch-plan.md) into ordered increments with acceptance criteria, using
the capability table the MIDI phase already shipped (`config/target_effects`) as the planner's input rather than
inventing a second one.

## 156.1 Where H1 left the vocabulary

docs/154 fixed the hub shape (`timing` in source ticks + tempo/meter maps, MIDI-note+cents pitch, 0..1 levels,
namespaced instrument/sample ids, typed effect lanes, a per-(target, family, field) fidelity map) and named the
three gaps H2 must close before the hub is honest:

1. **Meter conversion (corrected by increment 1).** The AKAO decoder already decodes `0xFD TimeSignature` and
   `0xFE Measure` into `Category::Meter`, and the encoder's initial-state cluster writes `FD {48,4} | FE {1,0}`
   when a track lacks them. The real gap was that the MIDI import dropped the file's meter changes instead of
   writing the model events; **landed 2026-11-03** (4/4 -> `{48,4}`, 6/8 -> `{24,6}`, ctest `midi_import`).
   What remains for H2 is the SNES-side census and a score-view check that the notation reads the events.
2. **PSX ADSR rate→seconds.** The operand fields are kept (`AD/AE/AF/B1/B2`, docs/153 audit); the conversion to
   seconds has to be measured against the Player, not guessed.
3. **Per-target LFO rate laws.** The capability table already answers "not derivable" for SNES/IT
   (`akaoRateLaw == false`); the hub's physical `rate_hz` needs the per-target mapping the planner will use.

## 156.2 H2 — input adapters (ordered increments)

One interface, one adapter per source family, each projecting into docs/154's schema. The adapters do **not**
decide fidelity; they state what the source has and what it cannot represent.

```
H2a  FF7/FF8/FF9 PSX adapters: Sequence+AkaoBank -> HubScore
     - timing: 48 PPQN + E8 tempo map; meter: from the new decoder (156.4-1)
     - notes: key + A4/D8 state resolved per note (the Player's own law)
     - instruments: articulation + multisample regions (FF8/9), bank id/sample encoding
     - effects: A3/A8/A9/AA/AB/B4/B5/AD..BF/C2/EA + loop graph (C8/C9/CA)
H2b  SNES adapters (FF4/5/6/CT/RD): Sequence + SNES bank rows -> HubScore
     - echo state (SnesEchoState) as the hub's reverb lane, per-voice routing kept
     - driver pitch trajectories and per-note expression decays as typed source-only lanes
H2c  MIDI/SF2: MidiAnalysis + import choices -> HubScore (the import report is already the loss ledger)
H2d  Impulse Tracker: sequence + sample table -> HubScore (velocity table is a first-class lane)
```

Acceptance for H2 (per adapter): load a fixture, project to hub JSON, validate against the schema, and re-project
to the SAME source writer for a byte-identical result (for a native document) or a reported per-field diff; the
native MIDI path's defaults must stay byte-identical (docs/153's standing rule). No adapter may fabricate a field
it did not read: `null` means absent.

## 156.3 H3 — the planner (the reason the hub exists)

Inputs: a hub score, a target id, `config::targetEffectCapabilities(target)` and `targetVoiceBudget(target)`.
Outputs: a target projection plus an explicit **loss ledger** — one entry per (family, field), with
`native|translated|approximated|baked|dropped`, the reason, and the source value. This is the same vocabulary the
MIDI import modal's `applied` lines already print, generalised.

```
H3a  Level/pan/reverb projection: hub 0..1 lanes -> native operands through each row's law; fades only where
     the row has a fade opcode (the CC 7 audit case is the canonical negative).
H3b  Pitch projection: slide/portamento/vibrato through the capability LFO law; chained-operand limits reported.
H3c  Envelope projection: measured PSX rate law -> each row's ADSR/GAIN mapping (docs/90's matrix is the SNES
     starting point; the planner must state when it reuses a measured table vs a law).
H3d  Instrument/sample projection: source bank -> target bank, including the sampler transcode decisions the
     export paths already take (PSX ADPCM <-> BRR), with memory budget checks (512 KiB SPU RAM for PSX, the
     SNES ARAM figure the app already reports).
H3e  Structure projection: loop braces (counted/infinite), track/voice budgets and consolidation, markers.
```

Acceptance for H3: for every (source, target) pair in the schedule's test matrix, the planner produces a
projection whose **fidelity ledger accounts for every difference** between the hub projection and the target
projection — a checker re-projects the target output through its adapter and diffs field by field, failing on any
unexplained difference. The native paths must remain byte-identical when the planner is asked for the native
projection.

## 156.4 H4 — project/container integration

The `.8CT` v1 container (docs/155) already keeps the native anchor, the editable model and the full SoundFont.
H4 adds the hub projection as an OPTIONAL chunk (`HUB0`, schema-versioned), generated on save and regenerable from
the anchor on load:

1. Save writes `HUB0` beside the existing chunks; load validates its schema version and, if absent or stale,
   regenerates it through H2.
2. The fidelity ledger from H3 is stored with the project so reopening shows the same report.
3. The `.8CT` chunk table is size-addressed, so this is an additive change; v1 files keep loading (HUB0 optional).

Acceptance for H4: save→load→save remains byte-identical with and without HUB0; regenerating HUB0 from the anchor
produces the same bytes as the saved one; a v1 file without HUB0 opens unchanged.

## 156.5 The blocking measurements (do these first, they are small)

In order, because each unblocks a schema field that is currently dishonest:

1. **Meter conversion and census** — the MIDI import side is done (4/4 -> `0xFD {48,4}`, 6/8 -> `{24,6}`,
   ctest `midi_import`); the remaining work is the FF7 corpus census on decoded documents, the equivalent SNES
   command families, and a score-view check that the notation reads the events. Small, and it makes `meter_map`
   real.
2. **PSX ADSR rate→seconds table** — measure the Player's rate law with a sweep (attack/decay/sustain/release),
   publish the table in the capability data next to the LFO laws.
3. **MIDI/IT adapter schema conformance** — the MIDI analysis already carries most fields; the work is naming
   them in hub units and proving the native round-trip stays byte-identical.

## 156.6 Schedule and verification (each line is one shippable increment)

| # | Increment | Depends on | Verification |
|---|---|---|---|
| 1 | Meter conversion landed (MIDI import); SNES census + score-view check | — | ctest `midi_import` + corpus census + score-view screenshot |
| 2 | PSX ADSR times through the shipping SPU model — landed (`play/psx_envelope_law`) | — | ctest `psx_envelope_law` (analytic attack == state machine, hold/clamp cases); hardware sweep remains |
| 3 | Hub schema module — **landed 2026-11-03** (`hub/hub_score.h`, `hub/json_lite.{h,cpp}`): physical-unit score, deterministic JSON writer, strict reader | 1,2 | ctest `hub_schema`: byte-identical re-encode, exact integer ticks, nullable fields, version/type/missing/trailing/unknown-enum failures |
| 4 | H2a PSX adapter — **landed 2026-11-03** (`hub/psx_projection.{h,cpp}`): tempo/meter/loop, note ticks/pitch/audible length (ties), voice kind, bank identities; control/effect lanes named as not projected | 3 | ctest `psx_projection` (29 checks) + schema round-trip of the projection; byte identity stays with the native anchor and the existing codec/export tests (docs/154 D-hub-5), not with the hub |
| 5 | H2b SNES adapter — **landed 2026-11-03** (`hub/snes_projection.h`, shared `hub/akao_projection.cpp`): same projection walk, S-DSP echo in hardware units (signed EFB/EON/signed FIR), BRR encoding + 32 kHz rate; driver pitch-slide and expression-decay lanes named as not projected | 3 | ctest `snes_projection` (26 checks): echo units, BRR identities, tie walk, named losses, schema round-trip |
| 6 | H3a/H3b planner core + fidelity ledger checker — **landed 2026-11-03** (`hub/planner.{h,cpp}`): capability-table decisions per family, target projection with un-carryable effect lanes removed, per-(family, field) ledger with source values and reasons, plus `auditFidelityLedger` | 4 | ctest `hub_planner` (138 checks): decisions follow the table for ff7/ff8/ff5, echo is native only on S-DSP targets and approximated on PSX, unknown target bakes everything, the audit catches an unexplained removal and a false claim |
| 7 | H2c MIDI adapter — **landed 2026-11-03** (`hub/midi_projection.{h,cpp}`): converted notes/timing via the shared walk, analysis facts (format, division rebase, channels, peak voices), dropped features + import report travel, optional SF2 library as sample/preset identities | 3 | ctest `midi_projection` + the existing `midi_import` byte-identical-defaults suite, both green |
| 8 | H3c ENVELOPE projection — **landed 2026-11-03** (`hub/envelope_projection.{h,cpp}`): hub ADSR seconds -> PlayStation ADSR field grid by searching the measured SPU law, with the per-segment residual REPORTED (the release grid is coarse) and non-PSX targets refused by name (their mapping is the SNES/IT step). H3d budget also landed: `HubSample::encodedBytes` plus `hub/bank_budget.{h,cpp}` (PSX 512 KiB SPU / SNES 64 KiB ARAM rows, PSX-ADPCM 16 B/28-frame and BRR 9 B/16-frame block laws, unknown sizes/encodings named, overflow named in the planner report AND ledger). A real sampler transcode remains writer work | 5,6 | ctest `envelope_projection` (19 checks) + `bank_budget` (20 checks), full suite green |
| 9 | H2d IT adapter — **landed 2026-11-03** (`hub/it_projection.{h,cpp}`): converted model through the shared walk, the IT per-note VELOCITY side table as real 0..1 hub velocities, IT bank identities, and the importer's stats/diagnostics named. H3e structure also landed (`hub/structure.{h,cpp}` + planner report): peak simultaneous-note sweep vs the target voice budget, track count vs the format ceiling, loop repeat count vs the target command limit, non-native loop forms named as needing expansion, and the hub's missing marker lane stated in every check | 6 | ctest `it_projection` (23 checks) + `hub_structure` (18 checks), full suite green |
| 10 | H4 HUB0 chunk — **landed 2026-11-03** (`project::Project::hubJson`, optional `HUB0` in `.8CT`, `hub/project_hub.{h,cpp}`): manifest flag bit 3, v1 files without it still load, deterministic regeneration through the PSX/SNES adapters, named refusals for sources without an adapter. Shell Save Project stores the payload (`onSaveProjectAs`), leaving the chunk absent when the source cannot regenerate. RUNTIME evidence for the UI half: the canonical exe is held, so `akseq-verify.exe` was linked from the SAME objects (`tools/build_verify_exe.ps1`) — `--ui-strings` en+ja = 332/332 resolved PASS, the selftests gate is now **17 flags, 17/17 PASS**, the MIDI import modal screenshot was inspected, and `--selftest-project` drives the shell's own save/reload/adopt helpers end-to-end (HUB0 363,528 bytes saved and re-read byte-identically, native anchor image identical, adopted session keeps driver/tracks/path) | 3–9 | ctest `hub_chunk` (20 checks) + `project_roundtrip`; verify-exe selftests 17/17 and ui-strings en+ja 332/332; packaging done from the canonical build: `package_dist` OK (42 files / 44.0 MB) and the shipped `dist\8Cetra\8Cetra.exe` verified — ui-strings 332/332 en+ja and 17/17 selftests |

Every increment follows the standing rules: small, verified (full ctest incl. every `gate_`, selftests,
`--ui-strings`, screenshots for anything visual), committed and pushed, losses named in reports, fixtures never
committed.

## 156.7 What is explicitly deferred

Bulk open/export (docs/120 H5) and the collections/SFX sections of the container (H6) stay out of this schedule
until H4 lands; the scheduler above ends at "the hub is real and the planner is honest", which is the user's
stated goal for the internal-model work.
