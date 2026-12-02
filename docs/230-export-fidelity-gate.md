# 230 — The export-fidelity gate, and two more writers that decided for the source

**Round 2026-12-01, second half of docs/229.** After the three reported defects were fixed, the owner asked the
right next question: *"are we going to have other instances of music reacting uniquely when exporting to midi or
IT?"* Yes — the pattern is general. This file records the gate that now catches it, and the two instances fixed
with it.

## 230.1 The gate: `tests/export_fidelity`

The defect class is "a writer decided something the source had already decided", and every instance is a question
about a **round trip**, not about a writer's internals. So the gate asks it that way: a song whose every fact is
known, exported, read back with the project's own importer, compared against the source. Fixture-free by design —
a synthetic bank and a synthetic hub — so it runs everywhere and a failure always means a law changed.

| invariant | what it would have caught |
|---|---|
| every source note reaches the module, at its own tick, with its length | the invented note cuts (7,744 SMRPG notes) |
| no end-row cut marker comes back for a source that stated none | the same, after the bytes |
| the sequence's own ADSR register becomes an instrument copy | the dropped `0xAD-0xBF` overrides (§230.3) |
| a bank grouping with two key regions writes ONE instrument naming BOTH samples | the collapsed key maps (Twilight Princess) |
| every hub note survives MIDI with its pitch, and a 19-semitone dive widens the wheel range instead of clamping | the fixed 12-semitone range (§230.2) |

**A note on the first version of the gate, because it is the same trap this project keeps falling into:** it
counted any `0xB2` event with a 0/1 operand as a cut marker, and a faithful round trip produced one — `it_import`
bakes every instrument's ENVELOPE as a `0xAD-0xBF` block whose release field is small for a hold-at-full row. A
raw scan for an opcode is not a measurement of what the opcode means; the gate now measures the NOTE (its length)
and only counts a marker that sits at a note's own end.

## 230.2 MIDI: the bend range is the song's, not an option's

`hub_export.cpp` scaled every pitch-wheel value by `MidiSf2ExportOptions::pitchBendRangeSemitones` (12) and
clamped anything wider, so a source dive of more than an octave exported as a flattened approximation — the same
song reacting differently depending on a setting that is not part of the song. `HubExportPlan` now measures the
widest NOTE-RELATIVE excursion the song's own slides ask for (the same "note at or before the slide, wheel relative
to its key" law the writer applies) and the MIDI writer states the larger of that and the option as RPN 0, naming
the widening in the plan's report. `slidesClamped` now only counts what the format itself cannot hold
(96 semitones).

## 230.3 IT: the sequence's own envelope reaches the module

The AKAO track patches its ADSR register one field at a time (`0xAD` attack, `0xAE` decay, `0xAF` sustain level,
`0xB1` sustain rate, `0xB2` release, `0xB7/0xBB/0xBF` modes), and `0xB3` reloads the program's own envelope. The
writer counted these as "no IT equivalent" and dropped them, so a note always sounded the BANK ROW's envelope —
the source stated a shape and the writer substituted its own. The state is tracked per track now, and a note whose
register differs is written through a COPY of the instrument carrying that register (one copy per distinct state,
cached, capped at 48, and the cap is reported as `trackEnvelopeCapped` rather than silently reverting).

**Not applied when the model is the envelope source** (an `.it` import carries each instrument's envelope in the
model and bakes the same fields into those events). Measured without that guard: the "rocksolid" round trip lost
63 cutoff and 2 resonance commands, because comparing against the bank row found differences that were not there
and the resulting copies pushed instruments out of the module's ceiling.

## 230.4 What is still open, and why it is not in this round

* **Velocity splits inside a key region** (SF2/MIDI and IT both collapse them). This is not a writer decision any
  more: the HUB has no velocity dimension — `HubRegion` carries a key range only — so carrying them means a hub
  schema field, its JSON, the GC/Wii projection, the SF2 zone dimension and the IT note-level velocity. That is a
  schema increment, not a writer fix, and pretending otherwise would be the same "flat approximation of a precise
  source fact" this round exists to remove.
* **GM drum re-keying** (`hub_export.cpp` merges every kit into one preset and numbers pieces from key 36). It is
  a deliberate GM/SF2 design with its own pinned tests, not a silent substitution — but it IS a per-target
  difference, and a source kit wider than 92 pieces runs out (`drumKeysExhausted`).
* **Baked LFO density** (`bendSamplesPerCycle = 8`): a fast LFO steps. It is an explicit option with an explicit
  purpose, so it is a quality question rather than a fidelity defect.

## 230.5 Verification

| what | how | result |
|---|---|---|
| gate | `pwsh -File tools/devbuild.ps1 -Target export_fidelity` then the exe | 0 failures (3 invariants + MIDI round trip) |
| bend range | `tests/hub_export.cpp` `testWideSlideRaisesTheBendRangeInsteadOfBeingClamped` | plan range ≥ 19 semitones, 0 clamped |
| ADSR overrides | `tests/it_write.cpp` `testTrackAdsrOverridesReachTheModule` | 1 copy, 1 note, differing envelope, "env" name |
| IT regression | `it_write` | 684 → 693 checks, 0 failures |
| MIDI/SF2 | `hub_export` | 98 checks, 0 failures |
