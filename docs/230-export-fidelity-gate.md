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

## 230.4 Velocity splits now reach the SoundFont (and what is left)

**Landed.** The hub gained the one dimension it was missing: `HubRegion::velocityLow/velocityHigh` (full range by
default, so every hub written before this field reads as one layer, and JSON writes the two numbers only as data —
a reader that does not know them ignores them). With it:

* the **GC/Wii projection** emits one hub region per VELOCITY LAYER of a key region, its window computed from the
  same "chain ordered by bound" law key regions use (`baseVelocity` is the layer's upper bound), instead of keeping
  `velocities.front()` and reporting the rest as lost;
* `HubExportZone` carries the window, the **SF2 writer emits `velRange` (gen 44)** for any zone whose window is
  narrower than the full range — and the zone-clipping pass that keeps key spans non-overlapping now lets layered
  zones through, because two zones over the same keys with disjoint velocity windows are not an overlap;
* the plan-level assertion is pinned (`testVelocityLayersSurviveAsZones`) and the old report line that said "only
  the first layer is projected" now says how many layers WERE projected.

**Still not carried:** a velocity split inside one key region has no meaning for the **IT module** (a tracker
keyboard table is keyed by note only, and its per-note volume is the note's own velocity, which the IT writer
already writes). That is a format fact, not a lost source fact, and it is what the MIDI half expresses.

**Also open:** GM drum re-keying (deliberate, pinned, and a source kit wider than 92 pieces runs out), and the baked
LFO density (`bendSamplesPerCycle = 8`, an explicit option).

## 230.5 The last three items, each closed by measurement rather than by a guess

**(7) "one envelope per instrument" — measured, and now counted.** The IT writer takes a program's hub ADSR lane from
its FIRST use, because a tracker instrument carries one envelope. Whether that loses anything is a fact about
sources, so it was measured on the hub documents themselves (`scratch/central-fidelity/measure_lane_changes.py`):

```
Twilight Princess shop04.bms : 12 tracks,  4 programs used, 0 played through more than one lane
Ocarina of Time Hyrule Field : 16 tracks, 10 programs used, 0 played through more than one lane
```

Zero, because a JAS volume oscillator and an AKAO articulation are per INSTRUMENT: the lane is fitted once for the
instrument, not per note. So the limitation is theoretical on this corpus, and the writer now COUNTS it
(`tally_.hubEnvelopeChanged`) and reports it, so a future source that does change its lane is named rather than
silently given the first one. Sequence-stated changes were already fixed properly in §230.3 (per-register copies).

**(8) the 48-copy cap — no longer silent, and never a cut.** When a fade-while-held note cannot get a per-length
copy (the cap or the instrument ceiling), the writer falls through to a plain `===` release — a LONGER tail than the
source's own end, never the instant silence a `^^^` would be. That fallback was already the code's behaviour; what
was missing was the count, and `tally_.shortVariantCapped` now reports it.

**(4) baked LFO density: 8 → 32 points per cycle.** A sine sampled `n` times per cycle moves at most
`(depth/2)·2π/n` cents between points. At 8 points a 40-cent vibrato stepped ~15.7 cents per point — a stair-step
wobble on the 4–8 Hz AKAO vibrato — and at 32 it steps ~3.9 cents, under the just-noticeable difference. It stays an
option because file size is the trade. **Measured on the two fixtures that have LFO lanes at all**: in the default
`VibratoBake::Modulation` mode the exported files are byte-identical (that mode sends CC1 depth ramps and bakes no
wheel LFO), so the change costs nothing where it is unused; in **pitch-wheel** mode the new pin
(`testBakedLfoDensityFollowsTheOption`) fixes the LAW — 32 points per cycle emit strictly more wheel points than 8 for
the same lane.

**(1) GM drum key re-assignment — deliberately unchanged.** Every percussion track is on MIDI channel 10, so the
export must merge the song's kits into ONE preset with one key per piece (a per-kit program change would let one kit's
change re-sound the next notes with the other kit's samples — measured 308 of 612 drum notes on TP `shop04`). The
numbering from key 36 is therefore a design the format forces, it is pinned by `testTwoSourceKitsBecomeOnePreset`,
and a kit with more than 92 pieces is counted (`drumKeysExhausted`). Changing it would trade a documented GM
convention for a per-song key map no GM player can read.

## 230.6 A HARNESS race found while verifying: the headless export can outrun a COLD load

**Measured 2026-12-01 while checking the packaged build.** The same command line, the same binary, two different
answers:

```
8Cetra.exe --gc-set "...Twilight Princess (USA).rvz" --gc-song 139 --output-driver it --export-psf shop04.it
```

* **cold** (first open after launch, 900 MB image not in the OS cache): the writer reported
  `3 grouping entr(ies) but none is selected by the used program(s): 0->art0 81->art4 83->art6 85(unmapped)`,
  wrote 19 one-sample instruments, and carried no key map — i.e. it exported a session whose hub/bake was not the
  finished one;
* **warm** (same command again): `2 instrument(s) written from the BANK's own instrument grouping ... 2 of them
  carry a KEY MAP`, instruments 1 and 2 splitting keys 0-44/45-115 and 0-54/55-64/65-115 exactly as the bank's
  regions state.

**So it is a timing defect in the HEADLESS SEAM, not in the export law**: `--export-psf` fires on a fixed
`QTimer::singleShot`, and a cold GameCube load can still have deferred projection/bake work queued when it fires.
The in-app Export button cannot race this way (the load blocks the window), which is why it has never been
reported; it only makes an unattended verification lie.

**Named, not fixed here.** The fix is a "load finished, hub adopted, bake published" signal the export seam waits
on instead of a fixed delay. Until then: **a headless verification of a large GameCube/Wii set must be run twice,
and only the warm result is a measurement** — the cold one is a harness artefact. Every number in §230.5 and in
docs/229 was taken on a warm run (the exports were repeated after the first pass).

## 230.7 Verification

| what | how | result |
|---|---|---|
| gate | `pwsh -File tools/devbuild.ps1 -Target export_fidelity` then the exe | 0 failures (3 invariants, the MIDI round trip and the hub route) |
| **hub route** | `tests/export_fidelity.cpp` `testHubMaterialToItKeepsNotesKeysAndLengths` | hub score + hub material → `bakeHubMaterialToAkaoBank` → `realizePsxSequence` (target `it`) → `exportItFile` → `readItFile` → `importIt`; keys 60/64/67 survive with real lengths, and the baked bank must carry **native PCM rows** (docs/233 §233.13) |
| hub → IT regions and kit keys | `tests/multisample_bake.cpp` check 6 | three different samples across the melodic key regions, three different notes across the kit pieces (docs/233 §233.12) |
| bend range | `tests/hub_export.cpp` `testWideSlideRaisesTheBendRangeInsteadOfBeingClamped` | plan range ≥ 19 semitones, 0 clamped |
| ADSR overrides | `tests/it_write.cpp` `testTrackAdsrOverridesReachTheModule` | 1 copy, 1 note, differing envelope, "env" name |
| grouped kit key | `tests/it_write.cpp` `testGroupedKitWritesThePiecesKey` | keys 40/76 → IT notes 28/64 (not one unison pitch) |
| IT regression | `it_write` | 693 → **700** checks, 0 failures |
| MIDI/SF2 | `hub_export` | 105 checks, 0 failures |
