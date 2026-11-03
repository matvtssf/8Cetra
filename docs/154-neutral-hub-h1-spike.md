# 154 — Neutral hub H1 spike: the schema and the projection matrix

Date: 2026-11-03. Status: **research spike, no product code changed.** Supersedes nothing; it is the H1 deliverable of
[docs/120](120-universal-hub-project-and-batch-plan.md) §120.2, ordered by the user after the MIDI import phase
(docs/153). H0 (the machine-readable target capability/loss table) landed as
`core/include/akseq/config/target_effects.h` + `core/src/config/target_effects.cpp` during that phase, so this
document starts from a real capability table rather than a promise.

The user's decision of 2026-11-03: after the MIDI import screen, research the neutral internal model (the docs/120
hub) **before** building the `.8CT` project file. This is that research. It defines H1's two outputs — a neutral
hub schema v0 and two cross conversions through a hand-built intermediate — as a desk spike (no adapter code yet,
because H2 does not exist to run), records what the current direct paths already prove, and lists the decisions H2
must not make implicitly.

---

## 154.1 What H1 has to answer

From docs/120 §120.2:

> **H1 schema spike**: define the neutral hub score schema and run **two cross conversions through a hand-built
> intermediate** — proving the schema can carry what the adapters need before any adapter is written.

Four questions, in the order H2 will hit them:

1. **Timing.** Can the hub keep a source's own tick base and tempo map, or must it normalise to seconds/beats? A
   format that quantises here cannot round-trip the byte-faithful PSF path the project promises.
2. **Pitch and level.** What units can every existing input (FF7 PSX, FF8/9 PSX, FF4/5/6/CT/RD SNES, Impulse
   Tracker, MIDI/SF2) produce and every existing writer consume? Cents, MIDI note + detune, or normalised 0..1?
3. **Instrument identity.** Is "program" enough, or does the hub need bank + region/key-split + sample-library
   reference + per-record defaults? The audit/MIDI phase already showed the drum case: a kit is keys, not one
   transposing program.
4. **Effect identity and fidelity.** Every effect must have a typed model in physical units, plus a per-field
   fidelity entry stating whether the projection is native, approximated or dropped — the H3 planner's loss
   ledger input.

## 154.2 What the existing models already are

The app has four projection layers today; H1's schema must be a superset that every one of them can project
into, not a new canonical form they must be rewritten to.

| Layer | Type today | Strength | What it cannot say |
|---|---|---|---|
| PlayStation AKAO (native) | `codec::akao::Sequence` + `play::AkaoBank` | byte-faithful anchor; effects in driver-native operands | SNES key-split semantics, IT samples, MIDI source timing |
| SNES AKAO V1/V3/V4 (+ CT/RD variants) | decoded into the same `Sequence` shape, SNES bank rows | every SNES writer already round-trips through it | PSX LFO byte laws, PS2 (FFX) envelopes |
| Editable instrument catalog | `config::InstrumentModel` (+ `instrument_standard.h` regions/drum records) | GM bank/patch + key splits + drum notes + samples, shared by every importer and the SF2 work | sample bytes, driver articulation identity |
| Source libraries | `AkaoBank`, SF2 `Sf2File`, N-SPC bank, IT sample set | sounds + loop points + roots | mapping to a target instrument set without a planner |

The MIDI phase added a fifth, slimmer source: `midi::MidiAnalysis` + `MidiImportChoices`. Its conversion report and
`applied` lines are the first real **loss ledger** in the product, so the hub's fidelity map should use the same
vocabulary: an entry per family, an explicit chosen policy, and named approximations/drops.

## 154.3 Hub schema v0

A JSON-shaped definition. Units are chosen so that a projection round-trip is arithmetic, not interpretation.

```jsonc
{
  "hub_version": 0,
  "provenance": {
    "source_driver": "ff7",            // the input adapter's id
    "source_name": "105 Tifa's Theme",
    "source_container": "ff7.psflib",  // what must still exist for the native anchor (docs/120 C3)
    "decoded_at": "2026-11-03T13:50:00-08:00",
    "native_anchor": "ff7"             // which projection is byte-faithful for this document
  },

  "timing": {
    "ticks_per_quarter": 48,           // KEEP THE SOURCE BASE; 48 is the AKAO model's own, MIDI is rescaled
    "tempo_map": [ { "tick": 0, "bpm": 120.0 } ],       // ordered, tick >= 0
    "meter_map": [ { "tick": 0, "numerator": 4, "denominator": 4 } ],
    "length_ticks": 5760,
    "loop": { "start_tick": 480, "end_tick": 5760, "executions": 1,
              "kind": "infinite" }     // "infinite" | "counted" | "none"; never a byte offset
  },

  "tracks": [
    {
      "id": 0,
      "name": "",                      // empty when the source has none; never invented
      "notes": [
        { "start_tick": 0, "duration_ticks": 24, "pitch": 60.0,   // MIDI note + cents (60.5 = +50 c)
          "velocity": 1.0 }                                      // 0..1; 1.0 = the driver's default
      ],
      "controls": [
        { "tick": 0,   "param": "volume",     "value": 0.79,
          "fade_ticks": 0 },                                     // >0 = a ramp over this many ticks
        { "tick": 96,  "param": "pan",        "value": 0.0 },    // -1..1, 0 = centre
        { "tick": 120, "param": "reverb_send","value": 0.32 }
      ],
      "effects": [
        { "tick": 0, "effect": "vibrato", "delay_ticks": 96, "rate_hz": 6.25,
          "depth_cents": 40.0, "shape": "sine" },
        { "tick": 48, "effect": "pitch_slide", "duration_ticks": 96, "end_pitch": 72.0 },
        { "tick": 0, "effect": "adsr", "attack_s": 0.01, "decay_s": 0.2,
          "sustain": 0.5, "release_s": 0.3 }
      ],
      "program_changes": [ { "tick": 0, "instrument": "ff7:art:12" } ],
      "transport": { "end_tick": 5760 }
    }
  ],

  "instruments": [
    {
      "id": "ff7:art:12",
      "name": "pidgeon",
      "kind": "melodic",                 // "melodic" | "drum"
      "gm": { "bank": 0, "patch": 0 },   // -1 = unassigned, never guessed
      "regions": [ { "low_key": 0, "high_key": 127, "sample": "ff7:smp:12",
                     "volume": 1.0, "pan": null, "reverb": null,
                     "envelope": { "attack_s": null, "decay_s": null,
                                   "sustain": null, "release_s": null } } ],
      "drum_records": [],
      "source": "ff7"                    // which adapter produced this identity
    }
  ],

  "samples": [
    {
      "id": "ff7:smp:12",
      "name": "pidgeon",
      "encoding": "psx_adpcm",           // "psx_adpcm" | "pcm_s16" | "brr" | "it_sample"
      "sample_rate": 44100,
      "root_key": 60,
      "tune_cents": 0,
      "loop": { "start": 0, "end": 12288, "repeat": true },
      "data_ref": "embedded:0"           // the .8CT container's blob reference (docs/120 C)
    }
  ],

  "fidelity": [
    { "target": "ff8", "family": "vibrato", "field": "rate_hz", "support": "approximated",
      "reason": "FF8 LFO table is per-document; the requested 6.25 Hz lands on row 4" },
    { "target": "ff6", "family": "reverb_send", "field": "*", "support": "translated",
      "reason": "PS1 reverb type is reported, mapped to the target's own echo program (docs/88 §2)" }
  ]
}
```

Notes that are decisions, not preferences:

* **`ticks_per_quarter` is the source's.** The AKAO model is 48; MIDI is rescaled into it on import; IT may be
  another base. Normalising to seconds here would make the FF7 native anchor lossy.
* **`pitch` is MIDI note + cents**, not Hz: every writer's operand law is semitone-based, and cents keep the
  detune of the source samples/portamento without a floating-point frequency round-trip.
* **`velocity` is 0..1** in the hub; the adapters own the driver law (FF7 bakes expression², IT keeps a table).
* **Loop is `{start,end,kind}`**, never a byte offset — byte offsets are the native projection's business.
* **An absent value is `null`, not a default.** Defaults ("no envelope", "inherit track pan") are meaningful and
  must stay distinguishable from "the converter chose 0".
* **Instrument/sample ids are namespaced by the producing adapter.** Colliding `program 0`s from two sources are a
  real hazard; ids that cannot collide are cheap insurance.
* **The fidelity map is per (target, family, field)** because the same hub field can be native on one target and
  approximated on another. H3 writes it; H4 serialises it.

## 154.4 Projection matrix, model ↔ hub

Each row is a **projection**, not a transformation: none may invent data.

| Hub field | From `Sequence`/`AkaoBank` (PSX) | From SNES decode | To a target writer |
|---|---|---|---|
| `timing.ticks_per_quarter` | 48 constant | 48 | constant; adapters rescale if their base differs |
| `tempo_map` | `0xE8` events → bpm (period law) | same, variant-specific law | writer's tempo opcode; H3 reports rounding |
| `meter_map` | **not decoded today** (model has `Category::Meter`, no writer) | not decoded | H2 must add a meter decoder before this field is honest |
| `loop` | `0xC8/0xC9/0xCA` + editor markers | `$E2/$E3`, `$F0/$F1`, `$F6` | target loop opcode; kind+count map is the planner's |
| `notes.pitch` | key + A4/D8/adsr state | key + ladder | writer's key/pitch operand |
| `notes.velocity` | `A8` expression bake or IT table | baked expression / SNES GAIN | target velocity law |
| `controls.volume/pan/reverb` | `A3/A8/AA/AB/C2/EA` (+ fades) | `$xx` volume/pan, echo per track | target commands; capacity varies per target |
| `effects.vibrato` | `B4/B5` (delay/rate/depth operands) | `$D6/$D7`-class | capability row gives the law; approximation recorded |
| `effects.pitch_slide` | `A4` (instant/ramp) | V4 `$D6` | target slide, or bake |
| `effects.adsr` | `AD/AE/AF/B1/B2` | FF4 GAIN / FF5-6 ADSR | H3 envelope mapping matrix (docs/90 already has one) |
| `instruments.regions` | articulation + `A4` multisample? | FF8/9 region records; FF4-7 one sample | `InstrumentModel` is already this shape |
| `instruments.drum_records` | FF7 `0xEC` 12 records | FF8/9 per-key records | writer's kit opcode |
| `samples.encoding` | PSX ADPCM | BRR | re-encode is a planner decision (docs/90 transcode path) |

Two gaps fall out immediately and belong to H2, not H1: **meter conversion** (the decoder/encoder already carry
`0xFD`/`0xFE` as `Category::Meter`, but the MIDI import dropped the file's changes; landed 2026-11-03, docs/156
increment 1), and **ADSR decoding from PSX operands** (the audit fixed the evidence that the model keeps raw
fields; the hub needs seconds, so the rate→time law has to be measured, not guessed).

## 154.5 Two cross conversions, through the hand-built intermediate

The docs/120 H1 brief asks for two. No adapter code exists yet, so these are worked by hand from the corpus facts
and current writers; H2 schedules them as executable tests. Both start from the same FF7 excerpt (Tifa's Theme,
the fixture used throughout docs/153):

**A. FF7 → hub → FF8.**

| Hub field | FF7 native | Hub value | FF8 projection | Fidelity |
|---|---|---|---|---|
| timing | 48 PPQN, one tempo | same | same timer domain | native |
| loop | `0xC8`×2 | infinite loop 480..5760 | FF8 `C8`-class loop | native |
| volume/expression | `A3` + `A8` fades | 0..1 controls | FF8 `C1`/expression, fade opcodes | native/approximated per fade length |
| vibrato | `B4` delay/rate/depth | delay 96 t, 6.25 Hz, 40 c | FF8 LFO row from its per-document table | **approximated** (rate table) |
| pan LFO | `AB`? (FF7 supports) | pan-LFO lane | FF8 pan-LFO exists but has no byte in this song | native if present |
| instrument identity | art 12 + bank samples | `ff7:art:12` | FF8 multisample instrument, sample library re-encoded | **approximated** (resample) |
| FM/echo | PS1 reverb type | reverb_send | FF8 per-track echo registers | translated |

Loss ledger for A: vibrato rate quantisation, sample resampling, and any effect family whose target row is
`Baked`/`Dropped` — exactly the vocabulary `target_effects.h` already exposes.

**B. FF7 → hub → FF5 (SNES V3).**

| Hub field | FF7 native | Hub value | FF5 projection | Fidelity |
|---|---|---|---|---|
| timing | 48 PPQN | same | 48 PPQN SNES timer law | translated (timer) |
| instrument | PSX articulation | `ff7:art:12` | one-sample FF5 instrument; PSX→BRR transcode | **approximated** |
| vibrato | `B4/B5` code/depth | 6.25 Hz / 40 c | V3 depth is a pitch multiplier with no cents law (docs/44 §5) | **dropped** unless the user picks baked |
| ADSR | `AD/AE/AF` rate operands | seconds | V3 ADSR operands from the conversion matrix (docs/90) | approximated |
| loop | `C8` | infinite loop | V3 `$F0/$F1` | native |
| drums | `0xEC` kit | drum records | V3 percussion + 12 rows | translated |

Loss ledger for B adds: V3 vibrato depth has no cents law in the capability table (the MIDI phase's canonical-depth
fallback is the model-side precedent), plus the one-octave ceiling and 8-voice budget from docs/90.

The two worked conversions found **the same three schema gaps** the desk review predicted: a meter field with no
decoder behind it, an ADSR unit conversion that must be measured, and effect rate tables that are per-target
documents rather than format laws. None of them requires changing the hub shape; all three are H2/H3 work items.

## 154.6 Decisions H2 must not make implicitly

* **D-hub-1** — hub timing base: **source ticks + tempo map** (this doc). Rejected: seconds-only (breaks the native
  anchor) and a fixed global PPQN (forces every adapter to rescale, and IT's base is not 48).
* **D-hub-2** — ids are namespaced per adapter; the hub never renumbers source programs.
* **D-hub-3** — the fidelity map is written by the planner (H3), not by adapters: an adapter does not know the
  target.
* **D-hub-4** — the `.8CT` container keeps the native image bytes as the anchor (docs/120 C3); the hub score is
  derived and may be regenerated, the anchor may not.
* **D-hub-5** — every effect family in the hub must have a capability-row entry (H0) or be explicitly unplanned;
  no silent family.

## 154.7 Hand-off to H2

Executable H1 acceptance (when H2 lands): load an FF7 fixture, project to hub JSON, validate against the schema,
project back to the FF7 writer and diff the sequence (shortest path: hub→ff7 must be byte-identical for a native
document); then project the same hub score to FF8 and FF5 and compare against the existing direct writers' output
for note/event census equality, with the fidelity map accounting for every difference. The two manual conversions
above define the expected ledger vocabularies; the executable test replaces "worked by hand" with "measured".

Open questions carried forward:

1. Meter conversion: the decoder already produces `0xFD TimeSignature`/`0xFE Measure` (`Category::Meter`) and the
   encoder fills the initial cluster; the MIDI import now writes the events too (landed 2026-11-03, docs/156
   increment 1). The SNES-side census and the score-view check remain.
2. ADSR rate→seconds for PSX (`AD/AE/AF/B1/B2`): measured through the shipping SPU model on 2026-11-03
   (`play/psx_envelope_law`, attack analytic vs brute-force checked); the hardware-oracle sweep remains.
3. IT sample identity: does the hub need tracker-style sample ids separate from the instrument catalog, or can
   `instruments` + `samples` cover it? H2 decides after the IT adapter.
