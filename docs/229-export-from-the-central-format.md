# 229 — Exports go FROM the central format: note ends, and whose samples a key plays

**Round 2026-12-01.** The owner's report, verbatim:

> "If the input drivers all convert to our central format, and the central format plays with the limitations of
> the chosen output drivers, and exportation is converted from our central formats, why do the Zelda 64 games
> have note cuts that don't respect the ADSRs when converting to Impulse Tracker? Why do some of the notes and
> samples that play in Super Mario RPG not get converted over (drums), why are none of the samples used in
> Twilight Princess's music when converted over to Impulse Tracker or other gamecube / wii exports NOT exporting
> the correct samples?"

and the invariant they asked for:

> "Samples that existed in the original sample library must be references if you used the original library. If
> original samples are used and converted from the original banks to a foreign output driver, then the sample
> library is replaced."

Three symptoms, three separate mechanisms, all measured on the shipped build before anything changed. **None of
them was in the source decoders**: every one was a place where the WRITER decided something the source data had
already decided. That is the shape this document exists to name.

Reproducing commands (all three run against this tree, fixtures as named):

```
8Cetra.exe --n64-rom "Zelda64N64\...Ocarina of Time (USA) (Rev A).n64" --n64-song 6 \
            --output-driver it --export-psf oot6.it
8Cetra.exe --spc "SMRPGSNES\101 Happy Adventure, Delightful Adventure.spc" \
            --output-driver it --export-psf smrpg101.it
8Cetra.exe --gc-set "gc\twilight\...Twilight Princess (USA).rvz" --gc-song 139 \
            --output-driver it --export-psf shop04.it
```

## 229.1 Zelda 64: note cuts invented from a release-rate byte

**Measured, before.** OoT song 6 (`Hyrule Field`): **72 of 492 notes** written as `^^^` (note cut). SMRPG 101:
**7,744 of 7,923**. Twilight Princess `shop04`: **760 of 876**.

**Cause.** The writer's note-end pass asked `hasInstantReleaseNear`, which scanned the model for a `0xB2`
`AdsrReleaseRate` event with a 0/1 operand and treated it as "this note ends with no release". That convention is
real, but it belongs to ONE producer: `it_import` bakes an IT `^^^` row as exactly that event, because the
canonical note event has no "ends with no release" field (`akao_seq.h`). Every other producer's `0xB2` is the
SOURCE DRIVER'S release-rate command, and its operand means that driver's register: on the Nintendo 64 the same
byte is `adsrDecayIndex`, where **0 is "hold for ever" and 1 is a 22-second release** (docs/214). The writer read
"hold for ever" as "cut immediately".

**Second cause, same pass.** Even without that false positive, the pass chose `^^^` whenever the instrument's
simulated release was shorter than 50 ms. That is a threshold on an APPROXIMATION of the envelope, so any source
whose envelope the bank conversion could not carry exactly had every note hard-cut — the instrument's own
envelope, written one function earlier, was then overridden.

**Fix.**

* `Sequence::itNoteCutMarkers` — a model-level flag, set ONLY by `it_import` and read ONLY by the IT writer, so
  "this note was cut" is a fact about the model rather than an inference from an opcode whose meaning is
  driver-specific.
* The note-end law is now three cases, each decided by a fact about the source: a source-stated cut keeps the
  exact `^^^`/SCx treatment; an envelope that HOLDS a sustain level gets `===` on the end's rounded row (the
  release is the envelope's job); an envelope that FADES TO SILENCE while the key is down has no sustain point
  for a `===` to leave, so those notes are ended by the writer's per-length "short" copy, whose envelope follows
  the source's held curve and reaches silence at the note's own end.

**Measured, after:** OoT **72 → 0** cuts and 366 → 438 note-off cells; SMRPG **7,744 → 0** (5,390 `===` +
2,462 short-copy notes); TP **760 → 0** (617 `===`).

## 229.2 Super Mario RPG: the kit rows were never instruments in the module

**Measured, before.** 14 instruments and 14 samples written for a song whose bank carries 26 melodic rows and 12
kit entries; every written instrument `keys=120 runs=[[0,120,60]]` — one sample across the whole keyboard.

**Cause.** With no `config::InstrumentModel` supplied (the SNES path), the writer built one instrument per USED
ARTICULATION and ignored `AkaoBank::instrumentLayout` — the bank's own declaration of which regions are one
instrument (`config/instrument_layout.h`, docs/150). The Suzuki builder has published that grouping since the
Instrument-tab round (`appendSingleSampleInstrument`), one entry per row with kit pieces as single-key regions.
The writer never read it, so a drum kit's key-selected rows could not reach the module as key-selected rows.

**Fix.** `buildInstruments` gained a third route: when the bank declares a grouping, one IT instrument per
grouping entry, its 120-key table built from the entry's REGIONS (the source's own rule — the first region whose
range contains the note wins). `layoutEntriesToWrite` decides which entries a song actually selects, so a bank
that ships 191 programs does not write 191 instruments. The articulation→sample and articulation→instrument
lookups are two SEPARATE maps: the first version reused one map for both meanings and wrote instrument numbers
into the keyboard table (caught by reading the file, not the report).

**Measured, after:** SMRPG 33 instruments (14 → 33), 16 samples, kit pieces addressable by key.

## 229.3 Twilight Princess: the multi-region instrument was collapsed before the writer saw it

**Measured, before.** Every TP instrument was 1:1 across 120 keys; the bake itself reported "2 instrument(s) have
more than one key/velocity region; only the first region is projected in this increment".

**Cause, in two places, both upstream of the writer.**

1. **The GC bake kept only `keyRegions.front()`** (`bakeGcSelectedInstruments`), so the fallback bank had one
   sample per program. Every key region is now baked, given its range by JAudio's own law (`baseKey` is that
   region's root AND its upper bound — the same law `gc_hub_material.cpp` uses for the hub), and published
   through `instrumentLayout`.
2. **The bake published only the SLOT spelling of its program map.** A GC document addresses its bank by slot
   (`instrumentSlots`), while a hub instrument's id names the SOURCE bank program (`gc:11:program190`), and an
   export realized from the hub carries that number. The writer was handed programs 0 / 7 / 120 / 190 while the
   map knew 0 / 1 / 2 / 3, so no program selected the grouping and every instrument fell back to one sample.
   Both spellings are published now.

**Measured, after** (`shop04.bms`): instrument 1 (`GC bank 11 program 190`) is a **2-region key map** — keys
0-44 → sample 16, 45-115 → sample 17; instrument 2 (`program 7`) is a **3-region map** — 0-54 → 18, 55-64 → 19,
65-115 → 20. Module 1,187,851 → 1,329,867 bytes (the extra samples are the regions' waves).

## 229.4 The invariant, stated as code

* The HUB is what says what the music IS: notes, durations, tempo, level/pan lanes, the ADSR lanes.
* The BANK is what says what the SOUND is: the source's samples, and the source's own grouping of them into
  instruments and key regions.
* An export writes both faithfully and never invents a musical decision the source did not make. When the source
  library is converted rather than referenced, the converted library REPLACES the target's — which is what every
  module here carries: the source's own samples, transcoded (PSX ADPCM decoded to PCM for IT), never a
  substitute from the target game.

## 229.5 The JAS envelope now reaches the module (and what is still upstream)

**Fixed in the same round.** The GC bake's ADSR is the transparent pair by design ("the PS1 fallback bake cannot
carry the JAS envelope ... the GC DSP engine reads the import's hub ADSR lane instead"), so the IT writer built
every TP instrument from a register that says "no shaping". The hub HAS the lane (fitted from the bank's volume
oscillator), so the hub is now handed to the writer (`OutputRequest::hub` → `it_write`'s `hub_`) and the writer
takes an instrument's envelope from it **only where the bank's own register is the transparent pair**. The
resolution goes through the bank's program map, because a hub instrument names the SOURCE bank program
(`gc:11:program190`) while a bank grouping is indexed by the document's SLOT.

Measured on `shop04.bms`: the writer reports `2 instrument(s) name a bank envelope that is the bake's TRANSPARENT
pair; 2 of them took the session hub's ADSR lane instead`, and instrument 2 (`GC bank 11 program 7`) is written
with **`[[0,64],[84,4],[86,0]]`** — a real decay and release — instead of `[[0,64],[1,0]]` (attack, hold, 16 ms).

**Still upstream, named:** the hub for this song carries only **2 ADSR lane points over 12 tracks**, so most
instruments have no lane to inherit and keep the transparent shape (instrument 1 among them — its hub lane at
its program's onset is the neutral lane, which is byte-for-byte what the bake writes). Widening the GC/Wii
import's lane projection is the next work item; the writer's half is done.

Other named remainders:

* **Velocity splits inside one key region** are still collapsed to the first (a tracker keyboard table has no
  velocity dimension). Counted and named in the bake's report.
* **The IT import's own cut marker** keeps the `0xB2 ≤ 1` encoding; a hand-edited model cannot express a cut.
  Acceptable: it is a round-trip fact, not an interchange format.
* **One envelope per instrument**: a program whose hub lane changes mid-song keeps the lane from its first use.

## 229.6 Verification

| what | how | result |
|---|---|---|
| OoT cuts before | `itdump.py` on `oot-06-baseline.it` | 72 `^^^`, 366 `===` |
| OoT cuts after | `itdump.py` on the re-export | **0** `^^^`, 438 `===`, 120 short-copy notes |
| SMRPG cuts before/after | same | 7,744 → **0**; instruments 14 → **33** |
| TP cuts before/after | same | 760 → **0** |
| TP key map | file bytes read directly at the instrument header | 2 and 3 constant runs across the keyboard |
| I/O round trip | `it_import`, `it_module` | all passed; 150-module corpus 326/326 |
| writer law | `it_write` | 684/684 (two new pins, one rewritten) |
| build | `pwsh -File tools/devbuild.ps1 -Target akseq_core,akseq-qt` | exit 0, zero warnings |

**A tool note that cost an hour:** `scratch/central-fidelity/itdump.py` first read IT's keyboard table as two
arrays (120 notes then 120 samples) and then computed its runs wrongly, so it reported a uniform key map for a
file whose bytes were already correct. IT's keyboard is **interleaved** — `{note, sample}` per key — as both
`it_write.cpp`'s `writeInstrumentHeader` and `it_module.cpp`'s `parseKeyboard` say. When a dump disagrees with the
writer, read the bytes by hand before changing the writer (AGENTS.md §15.2).

## 229.6 Audit item (1) closed: GM drum keys — every kit piece keeps a key of its own

The audit's "GM drum key re-assignment" item was open because SF2 percussion lives in bank 128 under a single
program, and a naive writer clamps each piece into General MIDI's 35..81 window — which DROPS any piece a source kit
keys outside it (Twilight Princess keys its kits from 12, and a merged second kit can collide inside the window).

The decision belongs to the plan, and it is already the right one: `assignDrumPiece` in `hub_export.cpp` gives every
**distinct** piece (identity = sample + pitch ratio + volume + pan + sounding key) its own key from 36 upward, sharing a
key only when two source kits really play the same piece, and counting exhaustion at 128. `exportSf2FromHub` consumes
those zones, so the piece that used to be clamped away has a key of its own.

Pinned now by `tests/hub_export.cpp` `testKitPiecesOutsideTheGmWindowKeepAKey`: a kit keyed at **12, 60 and 120**
produces **three** zones at three distinct keys and three planned hits — the two pieces outside GM's window included.
(`hub_export` 105 -> 113 checks.)

Two limits worth naming rather than hiding:

* the keys are **assigned**, not General-MIDI-faithful, so an external player's channel-10 keyboard does not match a
  GM map note for note. Faithful GM keys would require knowing which source piece IS the GM kick/snare, which the
  source does not state; inventing that mapping is worse than a documented assignment.
* pieces are shared across kits by identity, which is why the two-kit case yields one preset rather than two — the
  alternative (two presets in bank 128) is legal SF2 but no MIDI file can select the second on channel 10, so it would
  be a file nobody can play.

With this item closed, every entry of the audit list has either a fix and a gate or a documented, measured decision:
(7) one envelope per instrument (measured: no program changes its lane mid-song, plus the `hubEnvelopePrograms_`
guard), (8) the 48 short-variant cap (counted in the report), (1) GM drum keys (above), (4) the 32-points-per-cycle LFO
(pinned), plus the four dropped source facts of docs/233 §233.6-233.15.
