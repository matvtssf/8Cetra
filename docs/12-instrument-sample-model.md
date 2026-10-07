# The instrument / sample model

**Why this document exists.** The application currently conflates three different things under one word.
This is the design for separating them, written before any code changes, because the split is what makes
the user's other requests meaningful - a source field, a General MIDI number, and multiple samples per
instrument all presuppose that "instrument" and "sample" are different objects.

## 1. What the code has today

```
akseq::play::AkaoArticulation          akao_bank.h
    spuStart, spuLoop                  absolute SPU byte addresses
    adsr, adsrFields[8]                the composed register AND the raw fields
    unityKey, fineTuneCents

akseq::config::InstrumentNames         instrument_names.h
    a flat map { "<index>" -> "<name>" }   loaded from names.json beside the bank
```

**The articulation IS the sample** - it carries the address, the loop point, the envelope and the pitch.
**The name is attached to the articulation INDEX.** And **the instrument - the thing a `ProgramChange`
selects - has no name of its own, and no record anywhere.**

**So "instrument" in the UI is really "articulation", and the names in the track list are SAMPLE names.**
That is precisely what the user asked to have separated.

**Also worth recording, because the comment in the header is out of date:** `instrument_names.h` says
"This describes a bank, not the program" and "31 of 93 are named at the time of writing". The `names.json`
in the fixture has **93 entries**.

## 2. The model to build

```
Sample            the thing that makes a sound
    id            stable, from the bank (starting_art_id + i)
    name          editable; was InstrumentNames[index]
    spuStart, spuLoop, adsrFields[8], unityKey, fineTuneCents
    source        editable text: where this sample came from
    gmPatch       editable int: the GM patch it corresponds to, or -1

Instrument        the thing a ProgramChange selects
    program       the Akao program number, 0..127
    name          editable, INDEPENDENT of any sample name
    source        editable text
    gmPatch       editable int, or -1
    kind          melodic | drum
    samples       ordered list of Sample ids ASSIGNED to it

DrumKit           a Special case of Instrument with kind == drum
    program       127 in Akao
    keyMap        note key -> Sample id
```

**There is no separate name table.** Names live on the objects they describe, which is the whole point:
today a name is a string in a side file keyed by an index, so it cannot follow a sample if the bank is
re-ordered, and it cannot exist for an instrument at all.

## 3. Why the kind matters, and what the sequence data says

**The user asked whether FF7 handles drums as melodic or drum instruments. It uses DRUM INSTRUMENTS,
switched per track:**

* `0xEC` DrumOn / `0xED` DrumOff are sticky per-track registers; a track is melodic until `0xEC`.
* A drum note maps to a key as **`24 + note/11`** with a fixed drum octave of 2, NOT the melodic
  `octave * 12 + note`. This matches VGMTrans `AkaoTrack::readEvent` for version <= 2.
* **This was a real bug in this codebase.** The rule was applied unconditionally, putting every drum note
  one or two octaves out; 23 of the 90 FF7 songs diverged from VGMTrans and every divergence was a drum
  note. Fixed, and the sweep is now 0 of 90.

**So `kind` is not cosmetic - it selects the key mapping, and a drum instrument's samples are reached by
key rather than by pitch.**

## 4. The user's scope, recorded

* **FF4, 5, 6, 7: one sample assigned to one instrument** (the user's stated assumption).
* **FF8, FF9: multiple samples per instrument** - hence the assigned-samples list in the model above.
* **FF8, FF9: drum kits** - hence `DrumKit`.

## 5. Migration, so nothing is lost

1. **Load `names.json` as today, then attach each name to the SAMPLE with that index.** No file format
   change, no data loss, and the Samples tab shows exactly what the instrument list shows today.
2. **Give every instrument a default name**: its program number, or the name of its single assigned sample
   while FF4-7 remain one-to-one. The track list keeps working before anyone edits anything.
3. **Persist the new fields beside the bank**, the way `names.json` already is - the sample data belongs
   to the bank, not to one song - with an explicit, versioned shape so an old `names.json` still loads.
4. **Only then** add the UI: the Samples tab, the assigned-samples section, the source and GM fields.

## 6. The UI the user asked for, against this model

* **Samples tab on the left** - lists `Sample`s with their names, addresses and lengths. The current
  instrument names MOVE HERE.
* **Instrument tab** - lists `Instrument`s under their OWN names, with the source field, the GM number
  field, and an **assigned samples** section listing the `Sample`s bound to the selected instrument.
* **Track list** - shows the INSTRUMENT name for the program a track selects, not a sample name.

**Item order matters: the model first, then the Samples tab, then the instrument fields, then multiple
samples, then drum kits.** Building the fields first would mean building them against a model that is
about to change.