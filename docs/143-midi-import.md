# 143 — MIDI import: the target-aware overhaul

**Round:** 2026-10-24. **Scope:** rebuild Standard MIDI File import (`core/src/midi/`) so it keeps
what the old parser dropped, translates performance controllers per the 2026-10-24 velocity and
effect directives, and fails honestly instead of silently half-importing.

The user's requirements, verbatim:

> Velocity: should target FF10 or Impulse Tracker's output driver for now. We do not have a MIDI
> output yet. If someone converts to any other
>
> Expression/Volume and Pitch CC's: For FF10 or Impulse Tracker: We should probably just translate 1
> to 1 any commands to their corresponding effect. For anything below FF10 like any SNES or PS1
> driver, we need a comprehensive detector that checks to see if someone is volume or pitch sliding
> up or down and utilize the correct commands for each. If the volume or pitch wheel movement doesn't
> warrant using volume ramps then it should just be a single value setting
>
> Pitch specifically: GM is usually 2 semitones of pitch depth, but we should read the nrpns and
> support pitch bend sensitivity
>
> Patches: when we import, patches should match the instrument definition GM settings

The audit that preceded this round (2026-10-24) found: velocity read and thrown away, only CC
0/7/10 understood, no drum channel, SMPTE timing silently collapsed to 48 PPQN, Format 2 stacked at
tick 0, malformed files returning `true`, one round-trip-only test.

## 1. Architecture

The public surface stays compatible: `midi::importMidi(path, seq, model, &error)` in
`midi_io.h` keeps its signature (two optional out-params added: `NoteVelocities*` and a report
vector), so `ui/io_dialogs.cpp` and the shell needed no change. The old parser is replaced by
`midi_import.cpp` behind a richer API:

```cpp
struct MidiImportOptions { std::string targetDriverId; };   // "ffx", "it", "ff7", "" = merged default
struct MidiImportResult {
  codec::akao::Sequence sequence;
  edit::NoteVelocities velocities;   // filled when the target keeps velocity (ffx / it)
  std::vector<std::string> report;   // deterministic diagnostics, one line per decision class
  std::string songName;              // first track-name meta event, if any
};
```

`midi_io.cpp` keeps export unchanged (plus its drum/channel-plan work from `5c4a25c`/`8323526`).

## 2. The parser (structural hardening)

- Format 0 and 1 import; **Format 2 is rejected with an error** (its tracks are independent
  sequences; stacking them at tick 0 was silent corruption).
- **SMPTE division (`division & 0x8000`) is rejected with an error** — the old code replaced it
  with 48 and imported at the wrong speed.
- `.rmi` (RIFF-wrapped RMID) is accepted: the `MThd` signature is located past the RIFF header.
- Truncated chunks, bad VLQs and short files **fail with an error string**; no more
  `return true` on partial data.
- Velocity is captured on every Note On (the old code stored it into a struct and never read it).
- RPN sequences (CC 101/100 select, CC 6 coarse, CC 38 fine, CC 101=127/100=127 null) are parsed
  per channel; RPN 0 sets the channel's pitch-bend sensitivity in semitones (coarse + fine/100).
- CC 64 sustain is honoured: while the pedal is down, key-offs mark the note sustained and the
  note closes at pedal release (standard MIDI hold semantics).
- Bank select is CC 0 (MSB) **and** CC 32 (LSB); the model match uses the MSB
  (`Instrument::generalMidiBank` is documented 0..127).

## 3. Target modes

`targetDriverId` selects two independent behaviours:

| | `ffx` / `it` (native velocity) | everything else (merged default) |
|---|---|---|
| Velocity | `ImportedSong`-style `NoteVelocities` side table keyed by the note event's offset (the IT-import mechanism); for `ffx` the velocity also rides `Event::operand`/`operandBytes` as `square_ps2_import.cpp` does, feeding `Cue::b` | baked into `0xA8 Expression` at each note onset, `127·(v/127)²` — the `sony_seq_import.cpp` law; playback needs nothing new and every writer sees the level |
| CC 7/10/11 | 1:1: every value change becomes `0xA3` / `0xA8` / `0xAA` (consecutive equals deduplicated, counted) | the ramp detector below |
| Reverb | none: `it` has no reverb unit (user's rule), the FFX corpus has no reverb opcode | `0xC2 ReverbOn` + `0xEA ReverbDepth` (10240, the old default) stamped on note tracks unless CC 91 carried a depth |

`it` additionally gets `reverbType = 0`.

## 4. The ramp detector (sub-FF10 volume/expression/pan)

Per channel and controller (7, 10, 11), over the deduplicated `(tick, value)` stream — consecutive
equal values collapse first, and are counted:

A **run** is a maximal span of consecutive events where the gap between neighbours is ≤ 48 ticks
(one beat at 48 PPQN), each step is ≤ 24 levels, the run has ≥ 3 events and spans ≥ 6 ticks. A run
becomes a **ramp**: `0xA3`/`0xA8`/`0xAA` at the start value, then `0xA9 ExpressionFade` (volume and
expression) or `0xAB PanFade` (pan) with `length = end − start` and the end value as target. Fades
longer than 255 ticks are split into chained linear segments (the length byte saturates at 255; a
raw 0 would mean 256). Everything that is not a run is a **single value set** — "if the movement
doesn't warrant using volume ramps then it should just be a single value setting". Redundant sets
(equal to the level already in force) are skipped and counted, the `nes_to_akao.cpp` precedent.

## 5. Pitch bend and RPN 0

The `sony_seq_import.cpp` law, reused verbatim: each bend gesture becomes an instant `0xA4
PitchSlide` (raw length 1, **relative** whole-semitone step) plus a `0xD8 Tuning` **absolute**
residual, chosen by the same nearest-grid search (D8's grid is `raw·1.5/16` semitones ≈ 9.375
cents/unit) so the pair lands closest to the gesture's cents. Sensitivity is the channel's RPN 0
value (default **2 semitones**, GM's law); `coarse + fine/100`, clamped 0..24. Bends under
±5 cents are dropped and counted (below the grid).

Because AKAO pitch state is per track and a MIDI bend is per channel, a bend event is emitted on
**every track currently sounding on its channel**; a bend with nothing sounding is remembered and
applied at the next note onset on that channel. A track's carried state (`emittedSemitones`,
`emittedTuning`) resets at each of its note-ons: the first note of every track plays at written
pitch — the driver does not carry a wheel position into a key-on (`sony_seq_import.cpp` measured
exactly that), and if the wheel is off-centre at key-on the offset is re-emitted ahead of the note.

## 6. Patches and the drum channel

Program changes resolve through `InstrumentModel::instrumentForGm(bank, patch)` (the four-tier
fallback), then `sampleForGm`, then the raw patch — the instrument definitions' own
`generalMidiPatch`/`generalMidiBank` settings decide, exactly as the user asked. A channel with no
program change keeps GM piano (`instrumentForGm(0, 0)`).

**Channel 10 (zero-based 9) is the drum channel.** The old import had no idea; export has had the
inverse law since `5c4a25c`. Each percussion note resolves to the `Instrument` with
`kind == Drum` whose `drumNote` equals the incoming key (kick 35, crash 49, …), emits that
instrument's Program Change, and keeps the key as written — the exact inverse of export's
`drumNoteForProgram`. A channel-10 Program Change is honoured only when it resolves to a Drum-kind
row; otherwise it is counted and ignored. Unmatched percussion notes fall back to melodic and are
counted in the report.

## 7. Track allocation

Unchanged in shape from the old importer, repaired in detail: one sounding note per track,
polyphony splits into new tracks on the same channel up to the 64-track model ceiling, oldest-note
stealing beyond that (the stale "24 voices" comment is gone). Idle tracks are reused. Empty tracks
are trimmed away entirely — no more 16-track minimum of silence. After the final stable sort every
event gets `offset = index` (the IT-import convention) so the velocity table and the effect lanes
key correctly.

Tempo events land on track 0 in tick order with the `bpmToAkaoPeriod` law the old importer used.

## 8. What is deliberately not carried

CC 1 (modulation), 93 (chorus), 120/123 (all sound off / notes off) are counted and dropped —
AKAO has no corresponding effect, and inventing a vibrato from CC 1 would be a guess, not a
translation. Time/key signatures, lyrics and markers are not modelled. `NoteVelocities` is a
per-note table; MIDI's continuous CC 11 under a sustained note is carried as track-level events,
which is what AKAO itself models.

## 9. Verification

`tests/midi_import.cpp` builds MIDI files in memory and asserts: format 0 multi-channel, format 2
and SMPTE rejection, `.rmi` acceptance, truncation failure, velocity in the side table (native
targets) and baked `0xA8` (merged), the ramp detector's run law (dense stream → `0xA9`; isolated
steps → single sets; redundant sets skipped), RPN 0 sensitivity changing the emitted `0xA4` step,
sustain-pedal hold, drum-channel routing, bank MSB+LSB, and GM-definition patch matching. The old
`test_midi_sf2` round-trip continues to pass through the shim.
