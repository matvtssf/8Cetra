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

**WHERE PER-INSTRUMENT DEFAULTS BELONG (measured after this document was written; the cross-driver table
is docs/79 §79.12).** Do not put volume/pan/reverb on `Sample`/articulation identity: one articulation is
named by several records with different defaults (15 FF8 corpus cases; FF7 drum kits do the same). The
measured placement is two levels: (a) a **default volume** on the region/program (FF8's melodic region
volume and its drum attenuation share one driver sink, `track+0x10A`), and (b) a **drum-record layer**
(key -> articulation, relative unity key, volume/attenuation, pan, reverb-on) for drum-instrument records,
which is almost exactly the `Player::DrumRecord` shape the FF7 `0xEC` kits already use (FF8 adds the reverb
bit). FF4/FF5/FF6 have **no** instrument-level defaults - their pan and echo are per-track sequence state -
so this layer exists for FF8 (and FF9, unmeasured) rather than for the whole series. FF7 needs nothing
imported: its kit defaults already apply at playback from the sequence.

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

## 7. THE MELODIC / DRUM FLAG (user, this round)

User, verbatim: **"OK then we're going to have to have a drum and a melodic flag in the instrument tab"**.

**AGREED - AND IT NEEDS ONE DISTINCTION, BECAUSE THERE ARE TWO SOURCES OF TRUTH.**

### 7.1 What the sequence data shows

`0xEC` DrumOn / `0xED` DrumOff are **per-track runtime state**, and `0xEC` is used widely:

```
107 Hurry! x3        108 Lurking in the Darkness x1   111 Fanfare x1
113 Turks' Theme x4  114 Underneath the Rotting Pizza x2   116 Honeybee Manor x1
119 Infiltrating Shinra Tower x3    120 Still More Fighting x3
122 Crazy Motorcycle Chase x1       207 Electric de Chocobo x4
208 Cinco de Chocobo x1             212 It's Difficult to Stand on Both Feet x2
```

**AND `0xEC` NAMES ITS KIT BY A RELATIVE OFFSET FROM THE EVENT ITSELF.** The player already resolves it
that way (`e.offset + 3 + rel` -> a kit target), so **a drum kit is located in the sequence, not
enumerated in the bank.**

### 7.2 The consequence for the flag

**FOR FF7, "DRUM" IS NOT A STATIC PROPERTY OF AN INSTRUMENT.** It is what a TRACK DOES. So a single
boolean on the instrument would be wrong in both directions:

* an instrument that some track plays as a drum kit and another plays melodically has no correct static
  value;
* and for FF4-7, where one sample maps to one instrument, there is often no bank-side declaration at all -
  the ONLY evidence of drum-ness is that a track switched to it.

**THEREFORE THE FLAG HAS THREE JOBS, AND THE MODEL SHOULD CARRY BOTH FACTS:**

```
Instrument.kind            melodic | drum        the USER'S label - editable, persisted, authoritative
Instrument.observedDrumUse bool                 DERIVED: did any track in the loaded songs use 0xEC
                                                to select a kit that resolves to this instrument?
Track.drumState            runtime             the sequence's own 0xEC/0xED, per track per tick
```

* **The instrument tab shows the flag, EDITABLE**, defaulting from `observedDrumUse` so a fresh bank is
  labelled correctly without the user doing anything.
* **Where the two disagree, the user's value wins** - the app must not silently relabel an instrument the
  user has classified. A disagreement is worth SHOWING, not resolving.
* **The track's runtime state is never overridden by the flag**: `0xEC` changes what a track plays, and a
  sequence that switches a "melodic" instrument to a drum kit is doing something real.

**THIS IS EXACTLY THE KIND OF PLACE THE PROJECT HAS BEEN BURNED BEFORE** - a plausible static model
imposed on data that is dynamic. The flag is the user's classification; `observedDrumUse` is evidence;
`Track.drumState` is behaviour. **Three different things, and collapsing them into one boolean is what
would make it wrong.**

## 8. DRUMS ARE IMPLEMENTED - measured, after I suspected they were not

I suspected `0xEC` resolved to nothing, because `--bank` reports no drum kit at all. **That was wrong, and
the error was in my tool rather than the engine.**

`player.cpp:179-214` builds `drumKits_` from the `0xEC` events themselves:

```cpp
const auto rel = static_cast<std::int16_t>(e.raw[0] | (e.raw[1] << 8));
const std::int64_t target = static_cast<std::int64_t>(e.offset) + 3 + rel;
const std::int64_t at = static_cast<std::int64_t>(sequence.offset) + target;
for (int k = 0; k < 12; ++k) {                 // TWELVE records, 5 bytes each
  record.articulation = image[o + 0];
  record.relUnityKey  = image[o + 1];
  record.attenuation  = image[o + 2] | (image[o + 3] << 8);
  record.pan          = image[o + 4] & 0x7F;
  record.used = ...any byte non-zero...;
}
```

**AND THE MECHANISM IS CONSISTENT IN THE DATA.** `113 Turks' Theme` has four `0xEC` events at four
different offsets, and all four resolve to the SAME kit:

```
+0x2B2 rel 0x210  ->  0x2B2 + 3 + 0x210 = 0x4C5
+0x38D rel 0x135  ->  0x38D + 3 + 0x135 = 0x4C5
+0x3CB rel 0xF7   ->  0x3CB + 3 + 0xF7  = 0x4C5
+0x409 rel 0xB9   ->  0x409 + 3 + 0xB9  = 0x4C5
```

**SO DRUMS WORK, AND THE EARLIER DRUM-KEY- RULE BUG WAS THE REAL DEFECT** - the one that put 23 of 90
songs' drum notes an octave or two out, now 0 of 90.

**AND THE ACTION ITEM IS MINE, NOT THE ENGINE'S:** `--bank` does not report drum kits, and a diagnostic
that stays silent about a whole class of object is how a correct implementation gets suspected of being
absent. **`psfinfo --bank` should print the kits and their twelve records.**

**THE PATTERN, SEVENTH TIME:** a tool that does not show something is not evidence that the thing is
missing. `--bank` showed no kits; the kits are there.

## 9. THE DIAGNOSTIC GAP, WITH THE EXACT PATCH

`psfinfo --bank` prints articulations and nothing about drum kits. **Everything needed is already present:**

* `tools/psfinfo/main.cpp:378` already disassembles `0xEC` as `"relative 0x%X"` via `e.signedOperand`.
* `tools/psfinfo/main.cpp:1338` already states: *"Needed for the drum kits (0xEC), which live in the
  sequence overlay rather than the bank."*
* `int bankReport(const fs::path& path)` loads the `_lib` chain and flattens to a program image, so it has
  `program.value.image` and `program.value.loadVma` - exactly the two arguments `akao::decode` takes.

**THE PATCH:** at the end of `bankReport`, decode the sequence and mirror the kit scan from
`player.cpp:179-214`:

```cpp
auto decoded = akao::decode(program.value.image, program.value.loadVma);
if (decoded.ok()) {
  const akao::Sequence& seq = decoded.value;
  std::vector<std::int64_t> seen;
  for (const auto& track : seq.tracks) {
    for (const auto& e : track.events) {
      if (e.opcode != 0xEC) continue;
      const auto rel = static_cast<std::int16_t>(e.raw[0] | (e.raw[1] << 8));
      const std::int64_t target = static_cast<std::int64_t>(e.offset) + 3 + rel;
      if (target < 0) continue;
      if (std::find(seen.begin(), seen.end(), target) != seen.end()) continue;
      seen.push_back(target);
      const std::int64_t at = static_cast<std::int64_t>(seq.offset) + target;
      std::printf("\ndrum kit at +0x%llX (target 0x%llX) - 12 records of 5 bytes\n",
                  (unsigned long long)at, (unsigned long long)target);
      if (at < 0 || at + 60 > (std::int64_t)program.value.image.size()) {
        std::printf("  OUT OF RANGE\n");
        continue;
      }
      for (int k = 0; k < 12; ++k) {
        const std::size_t o = (std::size_t)at + (std::size_t)k * 5;
        const unsigned char* r = program.value.image.data() + o;
        const bool used = r[0] || r[1] || r[2] || r[3] || r[4];
        std::printf("  slot %2d  art %3u  relKey %3u  atten %5u  pan %3u%s\n",
                    k, r[0], r[1], (unsigned)(r[2] | (r[3] << 8)), (unsigned)(r[4] & 0x7F),
                    used ? "" : "   (unused)");
      }
    }
  }
}
```

**WHY IT MATTERS MORE THAN IT LOOKS:** a diagnostic that stays silent about a whole class of object is how
a correct implementation gets suspected of being absent. **That happened: I concluded drums might never
resolve, and the parsing was complete and correct all along.**

## 10. A GREP FOR `case 0xNN` IS NOT A TEST FOR "IS THIS HANDLED"

**A method note, recorded because it nearly produced a ninth wrong conclusion.**

Grepping `player.cpp` for `case 0xC8`, `case 0xCC`, `case 0xD0`, `case 0xEE` reports them as UNHANDLED.
**They are all handled. The handling is split between the DECODER and the PLAYER:**

```
akao_seq.cpp:234   if (!slur && !legato) duration = std::max<int>(duration - 2, 0);
akao_seq.cpp:341   case 0xC8:   // LoopStart, resolved in the expansion
akao_seq.cpp:347   case 0xC9:   // LoopUntil
akao_seq.cpp:388   case 0xCC: slur = true; break;
akao_seq.cpp:390   case 0xD0: legato = true; break;
akao_seq.cpp:122   /* 0xEE */ {"Jump", ...}   // resolved in the expansion
player.cpp:660     std::vector<bool> slurOfTrack(...);
player.cpp:952     // Slur is a STATE, not an event: 0xCC turns it on and 0xCD off...
```

* **Slur and legato suppress the 2-tick note gap** - a slurred OR legato note keeps its full length, every
  other note is shortened by 2. That is in the DECODER, because it changes the note's own duration.
* **Slur additionally bends the sounding note into the next key**, which is in the PLAYER.
* **Loop and jump are resolved in the timeline EXPANSION**, not as cues at all.
* **Tuning (`0xD8`) is handled in the player** and was already verified this session.

**SO EVERY OPCODE ONE-WINGED ANGEL USES IS HANDLED.** The list of four "NOT HANDLED" entries was an
artifact of the search, and it would have been reported as a bug if it had not been checked.

**THE RULE:** handling is split across two passes - decode for anything that changes an event's own
meaning (duration, key, loop resolution), play for anything that changes state over time. **A search
confined to one of them produces false absences**, and false absences have now caused two of the wrong
conclusions in this document (this one, and the drum kits that `--drum` could not reach).

### 10.1 CORRECTION TO SECTION 9 AND TO COMMIT 9cf70c0 - `--drums` WAS ALREADY WIRED

**Section 9 and commit `9cf70c0` both claim `drumReport()` "was wired to NOTHING". THAT IS FALSE.**

```
main.cpp:1225  "psfinfo --drums <dir>            drum-kit census (0xEC)"    <- IN THE USAGE TEXT
main.cpp:3201  if (arg1 == "--drums") { return drumReport(fs::path(argv[2])); }   <- WIRED
main.cpp:3286  if (arg1 == "--drum")  { ... }    <- MY DUPLICATE, now removed
```

**THE FLAG IS `--drums`, PLURAL.** I typed `--drum`, got `cannot read --drum`, and concluded the report
was unreachable. **It never was.** The error message was accurate and I read it as evidence about the
program rather than about my command line.

**REVERTED IN FULL:** the duplicate `--drum` flag and the comment asserting the function was unreachable
are both removed. `--drums` works and was never broken.

**WHAT SURVIVES FROM SECTION 9:** the report's output and its validation of the layout (23 songs, 50 kits,
290 non-empty records, every articulation id and pan in range) - which is real and was worth printing.
**WHAT DOES NOT:** the diagnosis of why it appeared missing.

**THE TENTH WRONG CONCLUSION OF THIS SESSION, AND THE SECOND IN A ROW CAUSED BY MY OWN SEARCH.** The first
was a `case 0xNN` grep that missed handling split across two passes; this one was a mistyped flag. **Both
were ABSENCES I CREATED, and both would have been reported to the user as defects in the product.**

**THE RULE THIS ADDS:** when a command reports an error, the FIRST hypothesis is that the command was
wrong - not that the feature is missing. **Read the tool's own usage text before concluding anything is
unreachable.** It was on line 1225, three lines from where I had been looking.

## 11. THE ONE-WINGED ANGEL CHOIR - FOUND, and the user was right about all of it

**User, verbatim:** *"the samples we're looking for in the psflib that match the samples in the pc port of
the game lb2.sf2 named achoir to echoir, ARE UNIQUE to one winged angel and only play in that song from
1:10 and onward. There is another choir sample within the psflib named 'choir' that is a melodic sample
that has no lyrics in it and it may be used in multiple other songs. Once the One Winged Angel choir
samples are found we'll need to add them to our sample manifest and name them what the lb2.sf2 named them
(achoir, bchoir, c1choir, c2choir, dchoir, echoir)."*

### 11.1 THE NAMES ARE IN `shdr`, NOT `phdr` - my earlier read was incomplete

`lb2.sf2` has only **14 presets** (`phdr`), which is why §18.2 concluded it could not be the source of 93
names. **The SAMPLE names live in `shdr`, and there are 24 of them:**

```
 0 hstr_5C      1 stringsf_5C   2 Tbell       3 lpiano     4 per1       5 per2
 6 timpani      7 tuba          8 tromb       9 bCHOIR    10 dCHOIR    11 c2CHOIR
12 c1CHOIR     13 eCHOIR       14 aCHOIR     15 Mdaiko    16 piano     17 trumpet
18 Rsnare      19 horn         20 flute2     21 strings   22 Ocym2
```

**ALL SIX CHOIR SAMPLES ARE THERE** - `achoir, bchoir, c1choir, c2choir, dchoir, echoir` - with lengths
**98936, 38911, 45811, 41123, 100187, 99296** at 22050 Hz. **And the other seventeen names are literally
our vocabulary** (`Hstr`, `strings`, `Tbell`, `lpiano`, `per1`, `per2`, `timpani`, `tuba`, `tromb`,
`Mdaiko`, `piano`, `trumpet`, `Rsnare`, `horn`, `flute2`, `strings`, `Ocym2`), so `names.json` DOES derive
from this soundfont - **the six choir names were simply left out of it.**

### 11.2 THE PSFLIB'S SAMPLE SECTION *IS* THE CHOIR - measured

```
the six SF2 choir samples, as psflib ADPCM:   44,469 + 114,499 + 46,997
                                            + 52,355 + 113,481 + 113,069 = 484,870 bytes
the psflib's sample section, from --bank:                               = 483,216 bytes
```

**THE SAME SECTION TO WITHIN 0.3%.** And the articulations **tile it exactly**:

```
93 articulations; first spuStart 0x001010, last 0x075BD0  -> span 478,144 bytes
gaps between consecutive articulations larger than 64 bytes: 0 of 92
```

**SO `Final Fantasy 7.psflib`'s SAMPLE SECTION IS THE ONE-WINGED ANGEL CHOIR.** The six recordings in
`lb2.sf2` are stored there as **93 short articulations**, because AKAO splits long samples into many bank
entries. **That is why they are unique to one song, why they only play from 1:10, and why index 44's
`"choir"` - a different, generic melodic sample - is not them.**

### 11.3 WHAT THE MANIFEST NEEDS

The user's instruction: **name them as `lb2.sf2` names them** - `achoir`, `bchoir`, `c1choir`, `c2choir`,
`dchoir`, `echoir`. Since **one recording is many articulations**, each articulation needs its own name:
**`achoir` for the first slice, and the rest numbered** (`achoir_02`, ...). **The SIX names are the
recordings; the 93 articulations are their slices**, and the manifest should make that relationship
explicit rather than inventing 93 unrelated names.

**THE ASSIGNMENT ALSO WANTS RECORDING-LEVEL ENTRIES.** Under the model in §2 an `Instrument` assigns
`Sample`s, and these six recordings are the natural unit a drum kit or a multi-sample instrument would
reference - so the manifest should carry both: the **93 slices**, and the **six recordings** they belong
to.

**AND THIS IS WHAT THE CHOIR MYSTERY WAS.** OWA's program list contains no 44 and no voice instrument
(`docs/11` §16.11); the four `0xEC` scans found no kit; and nine hypotheses were refuted. The answer was
in the BANK LAYOUT, not the sequence: **this psflib is a choir-only bank, and the song selects its slices
through instruments the sequence names rather than through a choir program.**

### 11.4 THE SLICE → RECORDING ASSIGNMENT IS NOT DERIVABLE FROM SIZES - and that is now known

Two attempts, both recorded because the FAILURE is the useful part:

**Attempt 1, by cumulative PADDED span:**

```
bchoir  19 slices (9.2% of SF2 content)     echoir  16 (23.4%)
dchoir  24 (23.6%)                          achoir  20 (23.3%)
c2choir  6 (9.7%)   <-- inconsistent        c1choir  8 (10.8%)   <-- inconsistent
```

`c2choir` at 9.7% got 6 slices while `bchoir` at 9.2% got 19. **Those must be similar, so the assumption
was wrong.** The ratio between the psflib's span and the SF2's content was **1.139** - and
`483,216 - 424,264 = 58,952`, which is **93 x 634**. **EVERY ARTICULATION CARRIES ~634 BYTES OF PADDING**,
which attempt 1 was counting as audio. (That padding figure is a real discovery and is worth keeping: it is
what makes the section's size disagree with its content.)

**Attempt 2, by cumulative CONTENT with the padding subtracted:**

```
bchoir  9.2%  -> 25 slices     dchoir 23.6% -> 18     c2choir  9.7% -> 6
c1choir 10.8% ->  9            echoir 23.4% -> 15     achoir  23.3% -> 20
```

**STILL NOT PROPORTIONAL.** `bchoir` at 9.2% gets 25 while `c2choir` at 9.7% gets 6.

**CONCLUSION: the psflib does NOT store the six recordings in soundfont order or in proportion, so the
slice-to-recording assignment CANNOT be derived from sizes.** A wrong manifest with 93 invented names would
be worse than no manifest, so none has been written.

**WHAT WOULD ACTUALLY SETTLE IT - the next task, and it is bounded:**

1. **Decode each articulation's audio** (the ADPCM decoder is in `scratch/strings_halves.py` and
   `scratch/choirmatch.py`, and `spu_adpcm` has the production one).
2. **Decode each of the six recordings from `lb2.sf2`** - they are 16-bit PCM at 22050 Hz and the `shdr`
   records carry their LOOP POINTS, which attempt 1 and 2 never read.
3. **Match by CROSS-CORRELATION of the decoded signal, not by envelope shape.** An envelope comparison was
   tried and is NOT discriminating: it mapped two different choirs onto the same articulation, with
   distances of 0.008-0.072, because most sustained samples share a similar swell.
4. **Use the loop points as anchors.** A recording's loop point, scaled into the section, should land on or
   near an articulation boundary - that is a much sharper constraint than a size.

**THE SIX NAMES ARE KNOWN AND CORRECT:** `achoir, bchoir, c1choir, c2choir, dchoir, echoir`, from
`lb2.sf2`'s `shdr`, with PCM lengths 98936, 38911, 45811, 41123, 100187, 99296 at 22050 Hz.
**What is missing is only the mapping from those six to the 93 slices.**

### 11.5 THE LOOP POINTS REFUTE 11.2 - the size agreement was a coincidence

§11.2 concluded "the psflib's sample section IS the choir" from a 0.3% size agreement. **The loop points,
which neither size attempt used, say otherwise.**

```
=== lb2.sf2's six choirs (shdr) ===
name      len     loopstart-start   end-loopend
bchoir    38911          8              8
dchoir   100187          8              8
c2choir   41123          8              8
c1choir   45811          8              8
echoir    99296          8              8
achoir    98936          8              8

=== the psflib's articulations ===
art  9  bound 2720   loop-in 2016  fraction 0.74
art 16  bound 5744   loop-in   16  fraction 0.00
art 17  bound 14304  loop-in   16  fraction 0.00
art 18  bound 9936   loop-in 5088  fraction 0.51
```

**EVERY SF2 CHOIR LOOPS ITS ENTIRE SAMPLE.** The psflib's articulations **loop 16-32 bytes in**, i.e. they
are SHORT LOOPED FRAGMENTS, not whole recordings. **The behaviours are not the same thing, so the size
agreement was a COINCIDENCE.**

**THIS IS THE ELEVENTH WRONG CONCLUSION OF THE SESSION, AND IT WAS CAUGHT BY THE MEASUREMENT I PROPOSED IN
THE ROUND BEFORE** - which is the only reason a manifest of 93 fictional names was not written on top of
it. The pattern is consistent: a striking numerical agreement is not a mechanism.

**WHAT SURVIVES FROM §11:** the six names and lengths from `shdr` (certain - they are read, not inferred),
and the fact that `names.json` derives from this soundfont's vocabulary. **WHAT DOES NOT:** that the psflib
stores those recordings whole, or that the section's size identifies them.

**THE REAL QUESTION, NOW SHARPER:** the user can hear the choir in this psflib, so the audio IS there. The
articulations are short looped fragments, so **the choir must be reached by CHAINING articulations** - an
instrument whose regions pick different articulations per key, which is exactly the key-range mechanism in
`docs/11` §15.8 that this project has never implemented. **The choir and the instrument indirection may be
the same missing feature seen twice.**

## 16. THE PSFLIB IS NOT `lb2.sf2` - established by correlation, and it changes the choir question

**`vgm-harness` ran a properly validated correlation search and CANNOT map the 93 articulations to the six
choir recordings. NOTHING was written to `names.json`.** Their evidence lives in `scratch/choir_findings.md`
and `scratch/choir_*.py` - **`scratch/` is gitignored, so this section is the durable record.**

### 16.1 THE METHOD IS VALIDATED ON THIS EXACT DATA, WHICH IS WHY THE NEGATIVE MEANS SOMETHING

* a **planted true slice of `achoir`**, ADPCM-encoded and decoded through the same code, scores **|r| = 1.000**
  (0.999 stored 1:1 at 22050);
* a **pitch-shifted slice is recovered at 0.987/0.991** when the rate grid contains the factor;
* **unrelated recordings score <= 0.083**;
* **decode sanity is confirmed INDEPENDENTLY**: lag-1 autocorrelation sorts the 93 articulations **exactly by
  the types already in `names.json`** - lowest `Ohh` (-0.44), `cnoise`, `Chh`, `gun1`, `Ocym2`, `ride`,
  `machinegun`, `crash`; highest `Ebass`, `organ`, `Abass`, `grunt`, `drum1` (~1.00).

**A method that recovers a planted slice at 1.000 and rejects noise at 0.083 is a measurement.** Against
that standard the mapping is simply not present.

### 16.2 THE MAPPING IS NOT THERE

```
all 93 x 23 fixed-rate pairs:  peak |r| = 0.663 (art 80 vs achoir), median 0.070
                               only 5 of 1462 above 0.5
rate sweep:                    0.708 over 13 factors; 0.842 with 1% steps over 0.55-1.09
```

**AND A WHOLE-SECTION PRESENCE SEARCH FAILS RECIPROCITY** - decoded section as one stream, 24 rates, 6
windows, all 23 SF2 samples - **three NON-choirs outrank the best choir**:

```
Tbell 0.930   hstr_5C 0.927   c2choir 0.918   stringsf_5C 0.915
   all four hit the SAME section region (samples 410,319 / 442,288 / 410,556 / 410,361)
second cluster: per1 0.885, timpani 0.855, tuba 0.854, bchoir 0.851 - all at ~674,6xx-674,9xx
```

**Four different recordings cannot all be the same region, and the best `c2choir` region tested against
`c2choir` at rate 1.0 gives |r| = 0.090.** The search finds plausible-looking peaks that do not survive
being checked the other way round.

### 16.3 THE FINDING THAT MATTERS MOST: `names.json` DOES NOT DESCRIBE THIS BANK

**The same machinery was run on 14 pairs where the `names.json` name is LITERALLY an `lb2.sf2` `shdr`
name** - `horn`/`horn`, `timpani`/`timpani`, `tuba`, `strings`, `piano`, `trumpet`, `flute`/`flute2`:

```
|r| <= 0.085 at rate 1.0;  max 0.534 after a sweep;  0 of 14 above 0.9
only 11 of 78 articulation joins look like a continuous waveform
   (median join ratio 0.617 against 0.274 for a genuine cut inside a recording)
```

**SO THE PSFLIB'S 93 ARTICULATIONS ARE NOT `lb2.sf2`'s SAMPLES - EVEN WHERE THE NAMES MATCH.** The 93 are
**not** consecutive slices of six long recordings either.

**`names.json` IS A NAME LIST TAKEN FROM THE SOUNDFONT AND APPLIED TO A DIFFERENT BANK.** Which means:

* **`names.json[44] == "choir"` IS NOT EVIDENCE that articulation 44 is a choir.** The name may be
  attached to the wrong sample entirely. (The autocorrelation sort in 16.1 says the names are at least
  *plausibly classified* - `Ohh`, `cnoise`, `crash` low, `Ebass`, `organ`, `drum1` high - so the list is not
  random; but a plausible category is not the right sample.)
* **Every per-instrument conclusion in this document that rested on a NAME is now suspect**, including
  several that looked confirmed.
* **The user's `lb2.sf2` may not be the source bank for this psflib at all.**

### 16.4 TWO CORRECTIONS TO MY OWN EARLIER SECTIONS

1. **THE 0.34% SIZE AGREEMENT WAS NOT A COINCIDENCE - IT IS AN ARITHMETIC IDENTITY.** Six recordings at
   44.1 kHz in 4-bit ADPCM must be `424,264 x 2 x 16/28 = 484,873` bytes against a 483,216-byte section.
   It is the same duration at double the rate, and **it is not evidence about content.** Section 11.2 drew
   a conclusion from a number that could not have come out any other way.
2. **THE "58,952 = 93 x 634 BYTES OF PADDING" FIGURE MIXES UNITS** - SF2 *sample counts* minus an ADPCM
   *byte* count. Decoded, the section holds only **672 bytes** of trailing silence across all 93
   articulations. Section 11.4's "real discovery" was a unit error.

### 16.5 AND A CAVEAT ABOUT OUR OWN TOOL, STATED BY THE AUTHOR RATHER THAN HIDDEN

**The decoder could NOT be validated sample-for-sample against `psfinfo --audition` renders** (best 0.72
sliding over lag and rate, median 0.15) **because the audition render LOOPS AT THE LOOP POINT, APPLIES ADSR
AND APPEARS TO TRANSPOSE.** The decoder therefore rests on the planted-slice controls, on real SF2 samples
reaching 0.93 against the decoded section, and on the autocorrelation-vs-`names.json` check.

**THAT IS ALSO A FINDING ABOUT `--audition`: it is not a faithful reference render for sample comparison,
and anyone using it that way will measure the loop, the envelope and the transposition rather than the
sample.**

## 17. OWA AT 1:10, THE MAPPING, AND A 0x800 COORDINATE ERROR THAT INVALIDATES TWO OF MY OWN SECTIONS

`spu-dev` ran three independent checks on OWA. **The answers, and two corrections to this project's own
records, which matter more than the answers.**

### 17.1 WHAT ACTUALLY SOUNDS AT 1:10

Tick **6730** (E8 period 25842 -> **120.20 BPM**, 10.3996 ms/tick). **FOUR notes sound**:
`trk7/42/key77`, `trk13/45/key26`, `trk15/53/key60`, `trk16/53/key60`.

**AND THE ARRANGEMENT BOUNDARY IS TICK 6744 = 70.1 s**, where tracks 4,5,6,7,8,9,10,12,13 all enter. **The
user's "1:10" is exactly a section change**, which is why it is a meaningful landmark and not an arbitrary
timestamp.

* **Articulation 42 is the ONLY sustained sound at 1:10**: 717 blocks = 0.455 s, loop at byte 5744/11472 =
  50.1%, last block `0x03` (endless loop), harmonics **754/1505/2258/3004 Hz**, periodicity 0.98 - a steady,
  strongly harmonic looped tone.
* **Arts 45 and 53 are ONE-SHOTS** (last block `0x01` = End+Mute), decaying 11167 -> 217 and 4705 -> 69.

### 17.2 THE PROGRAM -> ARTICULATION MAPPING IS NOT THE BUG - refuted by the reference's own source

**VGMTrans sets `bUsesIndividualArts = true` INSIDE `EVENT_PROGCHANGE` (`0xA1`, `AkaoSeq.cpp:660`) and
`EVENT_PROGCHANGE_NO_ATTACK` (`0xF2`, `:1354`) THEMSELVES.** So **program == articulation number**, and
`program % 93` is the identity for all 21 of OWA's programs (17..58).

**`docs/11` §15.8's key-range-region hypothesis IS REFUTED for OWA by the reference's own source.** The
region/`artNum` indirection may exist for other games, but it is not what OWA does and it is not why
anything is silent.

### 17.3 THE CHOIR IS NOT IN THIS PSFLIB - three independent checks

```
positive control (art 42 window vs its own audio)   r = 1.0000
null (choir vs choir)                               max 0.109
best OWA articulation vs a choir                    0.518
+-1-octave sweep: art 45 reaches 0.813, BUT the SAME sweep against NON-choir SF2
                  samples reaches 0.717-0.860 - so choirs do NOT stand out
```

**NO ARTICULATION IS A COPY OF `achoir`..`echoir`.**

**AND THE FLAG MAP IS CLEAN**, contrary to a mid-investigation worry of the author's own: across all **30,201
blocks**, flag **bit 2 (loop start) is set 0 times**, and **bit 0 (loop end) EXACTLY 93 times - one per
articulation, ALWAYS on the last block.** The split is 64 endless loops (`0x03`) against 29 one-shots
(`0x01`); OWA's 21 are 14/7. **So `applyLoopFlags` plus the record's `spuLoop` is STRUCTURALLY CORRECT.**

**VERIFIED INDEPENDENTLY THIS ROUND, AND IT STANDS** (`loop-flag-fix`, §20): re-counted over the bytes
`AkaoBank::samples` holds - what the Player actually uploads - every figure above reproduces exactly
(`0x00` 11605, `0x01` 29, `0x02` 18503, `0x03` 64; END 93, all on a record's last block; END-without-REPEAT
29; START 0), and `tests/spu_loop_flags.cpp` now asserts all of it plus the audible outcome. **A contrary
census published this round - END 3351 / REPEAT 3029 / START 3020 / END-without-REPEAT 1342, with
"articulation 42 is muted at block 0 by flag `0x05`" - is WRONG: it read the section at image `+0x1010`,
the SPU RAM destination, instead of image `+0xE0010`, 0xDF000 bytes early.** See §20.

**SO WHY DOES THE USER HEAR A CHOIR?** Three checks say it is not reachable from this data. Either it comes
from a **different bank or the game's own audio path**, or **the sound being heard as a "choir" IS
articulation 42 - a bright harmonic tone at 754/1505/2258/3004 Hz**, which is exactly the kind of spectrum a
listener could describe that way. **A reference render diff would settle it. Listening cannot be falsified
by correlation, and it should not be.**

### 17.4 A 0x800 COORDINATE-FRAME ERROR - and it invalidates §16.10 and §16.12

**TWO FRAMES DIFFER BY 0x800 AND THIS PROJECT HAS MIXED THEM.**

* **`psfinfo` and VGMTrans index from the PS-X EXE TEXT, excluding its 0x800-byte header**, and report the
  samples at **`+0xE0010`** and the sequence at **`+0x1C0000`**.
* **The RAW ZLIB BODY INCLUDES that header**, so the same bytes sit at **`0xE0810`** and **`0x1C0800`**.

**THE RAW-BODY FRAME IS DECIDED BY THE REFERENCE'S OWN DELIMITER RULE:** at `0xE0810` **all 93 of 93**
articulations begin with the documented 16 zero bytes, with exactly 93 zero-runs in the section; at
`0xE0010` only **5 of 93** do. **And art 42 decoded from the two offsets correlates at only `r = 0.163`.**

**CONSEQUENCES FOR THIS DOCUMENT:**

* **§16.12's strings envelope was measured 2048 bytes EARLY.** `scratch/strings_halves.py` read raw
  `0xE0010`. **On the correct bytes, art 42's RMS before vs after the loop point is 6695 vs 6982 - 1.09x -
  i.e. NO "swell then settle" at all.** The conclusion that the strings sample is "a normal swell-then-
  sustain" was drawn from the wrong bytes.
* **§16.10's "the reference's 0x156000 lands on noise" IS THE SAME MIX-UP.** In the psfinfo frame
  `0x156000` **IS** the articulation table (raw-body `0x156800`), so the reference's constant was never
  wrong in the way I claimed.

**AND THE PRODUCTION LOADER IS NOT AFFECTED, which is the reassuring part:** `akao_bank.cpp` requires a
valid articulation run after the sample section, and replicating its algorithm yields **exactly one
candidate - header `0xE0800` -> samples at `0xE0810`, table `0x156800`, run 93**. **A structural loader was
immune to a frame error that a hand-computed offset walked straight into.** That is the argument for the
structural approach, made by accident.

**ONE CHECK THE AUTHOR COULD NOT RUN:** whether VGMTrans's own `PSFFile` keeps the 0x800 EXE header - its
`PSFFile.cpp` is not in the scratch clone. **That is the one fact that decides whether its hard-coded
`0x156000` was ever right**, and it is a single file fetch.

## 18. §16.10 WAS WRONG TWICE OVER - VGMTrans WAS RIGHT, AND THE FRAME ERROR WAS OURS

`spu-dev` fetched the missing file and settled it. **The reference indexes a PSF body in the
HEADER-EXCLUDED frame and its constants were always correct.**

* **`PSFFile` keeps the whole decompressed body** (`m_exe_data = zdecompress(...)`, and it reads the PS-X
  EXE `t_addr` at exe offset `0x18`).
* **BUT `PSFLoader::load_with_libs` overlays `psf.exe().data() + dataOffsetForVersion(version)`, and
  `PSF1_DATA_OFFSET = 0x800` (`PSFFile.h:33`)** - so **the Image it scans starts 0x800 in, THE SAME FRAME AS
  `psfinfo`.**
* **IN THAT FRAME EVERY CONSTANT CHECKS OUT:** `0xE0000` gives words `0x00001010 / 0x00075F90` (dest 0x1010,
  size 483216); `0x156000` gives `0x00001010 / 0x00001030` (articulation 0's start and loop); and the
  commented-out guard's magic `0x38560` appears at **BOTH** `0x158000` and `0x196000` exactly as its `if`
  tests.
* **In the raw-body frame all four are zeros or noise.**

**AND THE "GARBAGE" §16.10 PRINTED - `0x012E0046` - IS PRECISELY THE RAW-BODY WORD AT `0x156000`.** That
number was the frame error, not a property of the reference. **§17.4's correction was right; §16.10 was
wrong, twice: wrong about the frame AND therefore wrong to call the reference's constant meaningless. THE
MIX-UP WAS OURS, NOT VGMTRANS'S.**

**This is the thirteenth conclusion of mine overturned in this document, and the second caused by the same
0x800 frame error** - §16.12 was the first. Two sections, one mistake, both from hand-computing an offset
into a body whose header I had forgotten about.

## 19. THE 93 NAMES ARE NOT DERIVABLE FROM THE AUDIO - confirmed on the faithful render

**`spu-dev` re-ran the comparison using `--audition-raw` (the faithful render `audio-quality` just added)
rather than their own decoder:**

```
RAW renders vs the named SF2 samples:   max |r| = 0.3345 (art 17 Mdaiko), median 0.0928
                                        0 of 13 above 0.5
full cross-matrix, 93 articulations x 13 named samples x 2 rate hypotheses:
                                        max 0.7389, p95 0.4496, 3 above 0.5, 0 above 0.9
controls:                               1.0000 positive, 0.2162 (SF2 sample vs SF2 sample)
```

**AND THE COUNT IS 13 EXACT NORMALISED NAME MATCHES, NOT 14** - art 44 `choir` matches `achoir..echoir`
only as a **substring**, and `strings` likewise matches `stringsf_5C`. **That is worth recording because
`docs/12` §11 leaned on `names.json[44] == "choir"` as a fact, and a substring match is not one.**

**SO THE NAMES ARE SIMPLY WRONG FOR THIS BANK, ESTABLISHED TWICE BY TWO INDEPENDENT PIPELINES** - once with
`vgm-harness`'s decoder (§16.3) and once with the production tool's faithful render. **`names.json` was NOT
modified: nothing established justifies rewriting 93 names.**

### 19.1 AND THE FAITHFUL RENDER IMMEDIATELY CAUGHT A DECODER BUG - IN THE ANALYSIS CODE, NOT PRODUCTION

Comparing `--audition-raw`'s WAVs against a Python decode gave **93/93 identical sample counts but only
26/93 byte-identical** (r = 0.999995, max|diff| 88). Isolating the predictor form showed **the tool uses the
SPLIT products while the scratch decoder still had the COMBINED ROUNDED DIVISION THE AUTHOR HAD HIMSELF
REFUTED during the M6 work.** After fixing: **93/93 byte-identical at r = 1.000000** - **production and the
tool agree exactly, and the earlier OWA conclusions move by less than 0.0001.**

**THAT IS THE FOURTH TIME THIS SESSION THAT ADDING A REFERENCE RENDER, A SECOND DECODER, OR A FAITHFUL
COMPARISON HAS EXPOSED A DEFECT NOBODY WAS LOOKING FOR:**
1. the mute-mask render, which made the vibrato comparison possible and found the rate bug;
2. the two-decoder correlation, which found the `--audition` transposition;
3. the faithful `--audition-raw`, which found this decoder bug;
4. the smoke's forced-failure hooks, which found the lingering-process bug.

**AND THE TWO FINDINGS DO NOT CONFLICT:** the reference's byte offsets were **correct**, while the 93 names
are **not derivable from the audio**. A tool can be right about where the data is and still have produced
labels that do not describe it.

## 20. END-WITHOUT-REPEAT DOES MUTE - AND THE CENSUS THAT SAID OTHERWISE WAS READ 0xDF000 BYTES EARLY

`loop-flag-fix`. **The question: should an ADPCM block with END set and REPEAT clear silence the voice?**
The strongest lead of the round said yes, and that it was the bug: a scratch analysis
(`scratch/owa_mute_check.py`, `scratch/flagcheck.py`) reported that **articulation 42 - the six-voice swell
the player keys at 1:10 - has END-without-REPEAT AT BLOCK 0 (flag `0x05`, END+START)**, so "the swell is
muted at its first block", with a section census of **END 3351 / REPEAT 3029 / START 3020 /
END-without-REPEAT 1342** that contradicted §17.3. **The mute semantics are correct; the census was read at
the wrong address; and silencing the mute does not produce the swell.**

### 20.1 THE ERROR IS AN OFFSET - `0x1010` IS THE SPU DESTINATION, NOT THE SECTION

`psfinfo --bank` reports the section **at image +0xE0010**, 483,216 bytes, uploaded to **SPU address
0x1010**. Both scratch scripts read the section at **image +0x1010** - an address that is the *destination*
in SPU RAM and means nothing in the image frame - so they counted flags over exe/sequence bytes
**0xDF000 bytes early**. Three independent checks say which frame is the data:

* **All 30,201 blocks at +0xE0010 have a flag byte in `0x00..0x07`**, which is VGMTrans'
  `isValidFlagByte` (`(b & 0xF8) == 0`). The early bytes carry `0x5D`, `0xE1`, `0xAD`, `0x65`-class values -
  bytes a decoder rejects outright.
* The section's first block is 16 zero bytes and **exactly 93** blocks are 16 zero bytes, which is the 93
  articulation starts (§17.4's marker). The early read finds **9,686** such blocks.
* The production path already reads +0xE0010: `AkaoBank::find` locates the section there, and
  `--audition-raw` gives art 42 **20,076 samples = 717 blocks**, exactly the bound the record implies.

### 20.2 THE FLAGS, MEASURED AT THE RIGHT OFFSET (twice, independently)

```
blocks 30201   0x00 11605   0x01 29   0x02 18503   0x03 64   0x04..0x07 0
END (bit 0) 93          END-without-REPEAT 29          START (bit 2) 0
```

**Every one of the 93 END blocks is its record's LAST block**, and **bit 2 is set in zero blocks anywhere**,
so the record's `spuLoop` is the only repeat address this bank ever uses. The 29 `0x01` blocks are the
one-shot terminators. **Articulation 42's only END block is block 716 of 717, and its flag is `0x03`
(End+Repeat): it contains no End+Mute block at all, so the mute path cannot touch it.**

### 20.3 WHAT THE HARDWARE SAYS (quoted, not paraphrased)

nocash, "PSXSPX - SPU ADPCM Samples" (`psxspx-spu-adpcm-samples.htm`):

```
0 Loop End    (0=No change, 1=Set ENDX flag and Jump to [1F801C0Eh+N*10h])
1 Loop Repeat (0=Force Release and set ADSR Level to Zero; only if Bit0=1)
2 Loop Start  (0=No change, 1=Copy current address to [1F801C0Eh+N*10h])
Code 1 = End+Mute   (jump to Loop-address, set ENDX flag, Release, Env=0000h)
Code 3 = End+Repeat (jump to Loop-address, set ENDX flag)
```

and on the very `0x05` combination that started this: *"a one-shot sample must be followed by dummy block
(with Loop Start/End flags both set, and all data nibbles set to zero; so that the block gets endless
repeated, but doesn't produce any sound)"* - the copy of the current address happens **before** the End+Mute
jump, so the block repeats itself silently. **So END-without-REPEAT does mute, and the existing
`applyLoopFlags` + `Voice::nextBlock` implement exactly that.** The reference's own reader agrees bit for bit
(`formats/common/PSXSPU.cpp`: `flag.end = b & 1`, `flag.looping = b & 2`, `flag.loop = b & 4`, with the
comment *"this can be the loop point, but in wd, this info is stored in the instrset"* - the record's loop
point is the authority, which is why `Player.cpp` seeds `repeatAddress` from `spuLoop`).

### 20.4 THE FALSIFICATION EXPERIMENT - SUPPRESSING THE MUTE DOES NOT PRODUCE THE SWELL

The mute was suppressed behind a temporary environment switch (inert unless set; removed from the final
diff) and OWA rendered 0-80 s at 48 kHz, `noloop`:

```
sec          64    65    66    67    68    69    70    71    72    73
mute ON    3451  1864  3269  2085  3656  1854  1418  1555  1645  1434
mute OFF   3570  2042  3421  2253  3663  2035  1891  1863  1935  1761
```

**The level rises EVERYWHERE (overall RMS 1863 -> 2046), not at 1:10, and second 70 reaches 1891 - not
"toward the 3656 of second 68", and not a swell.** The rise is the 29 one-shot records being turned into
endless loops, which is the opposite of what the hardware does. Suppressing the bit-2 latch instead is
**bit-identical** to the baseline - the audio proof of "bit 2 is set 0 times". **FALSIFIED: the mute is not
the cause of a thin 1:10, and neither is the flag decode.**

### 20.5 WHAT DOES SOUND AT 1:10, THROUGH THE PLAYER

`psfinfo --audition`, 20 ms RMS envelope of each articulation as a percentage of its own peak:

```
art 42   peak at 0.24 s, then 30-100% for the whole 1.6 s    <- the swell: LOOPING and sustained
art 53   peak at 0.06 s, exactly 0 from 0.62 s on            <- one-shot, ends in silence
art 36   peak at 0.08 s, 0 by 0.30 s   (art 17, 26, 30 likewise)
```

The new fixture test drives art 42 and art 53 through the production pipeline at the natural rate for 1.5 s
and 1.2 s: **art 42 crossed its END block (`endx` set) and is still `on`, energy 85.3M / 94.1M / 93.2M
(early/middle/late) - flat; art 53 crossed its END block, is `on == 0`, and its late energy is exactly 0.**
The same code path, one articulation each way: **END-without-REPEAT mutes a one-shot and END+REPEAT does not
touch the swell.**

**A DURATION ERROR IN THE SAME SCRATCH ANALYSIS, RECORDED BECAUSE NUMBERS TRAVEL:** it converted blocks to
seconds at **22,050 Hz**, giving art 42 "0.91 s" and art 53 "1.14 s". The SPU's clock is **44,100 Hz** (as
`--audition-raw` itself prints), so those samples are **0.455 s** and **0.568 s** - matching §17.1's "717
blocks = 0.455 s". Every duration derived from the 22,050 figure is 2x too long.

### 20.6 WHAT CHANGED

* **`core/src/chip/spu_adpcm.cpp`, `spu_adpcm.h`: NO behaviour change.** The End+Mute rule and the bit-2
  latch were already the hardware's rule; the comments now carry the whole-section census and the psx-spx
  rule, and `LoopState::repeatLatched` - documented but never written - is now set when the latch happens.
* **`tests/spu_loop_flags.cpp` (new; fixture-dependent, exits 3 when the fixtures are absent)** asserts the
  census, the all-valid-flag-bytes property that catches the offset error, "every END is its record's last
  block", and the art 42 / art 53 outcome above. **`core/src/chip/test_spu_adpcm.cpp`** gains the
  record-seeded repeat address (the only path this bank uses), the `0x05` dummy block, and "bit 1 is ignored
  unless bit 0 is set".
* **§17.3 is not corrected in substance: it was right and the contrary census was wrong.** What §17.3 did
  not say, and now does, is *why* the record's `spuLoop` is the authority: bit 2 is set in **0 of 30,201**
  blocks, so no block can ever overwrite it.
## 21. THE SECOND SAMPLE COLLECTION - THE CHOIR, AND THE MECHANISM (VERIFIED IN VGMTRANS' SOURCE)

**Status: the mechanism is established from the reference implementation. Cetra does not implement it
yet; the change is assigned.**

### 21.1 WHAT VGMTRANS HARD-CODES (scratch/vgmtrans/src/main/formats/Akao/AkaoScanner.cpp:65-66)
```cpp
const AkaoInstrDatLocation instrLocation (0xe0000, 0x156000,  0, 128);
const AkaoInstrDatLocation instr2Location(0x158000, 0x196000, 53,  75); // One-Winged Angel

// Add choir samples for One-Winged Angel.
// It is unlikely that any other song will load this sample collection in actual gameplay.
// if (file->readWord(instr2Location.instrAllOffset) == 0x38560 &&
//     file->readWord(instr2Location.instrDatOffset) == 0x38560)
//   instrLocations.push_back(instr2Location);
```
`AkaoInstrDatLocation(instrAllOffset, instrDatOffset, startingArticulationId, numArticulations)`.

**The second collection's SAMPLES are at image 0x158000, its ARTICULATION TABLE at 0x196000, and its
articulations are numbered FROM 53.** The author's own comment says "Add choir samples for One-Winged
Angel", and **the load is COMMENTED OUT** because "it is unlikely that any other song will load this
sample collection in actual gameplay". That is the user's overlay hypothesis, stated in the reference:
**the choir bank is not resident for every song - it is loaded when a song needs it.**

**We measured that 0x38560 sits at BOTH 0x158000 and 0x196000**, exactly what the commented guard tests,
so the guard would pass if the line were live.

### 21.2 THE CROSS-COLLECTION RULE (AkaoFormat.cpp, AkaoColl::mapSampleCollections)
```cpp
std::sort(orderedSampColls /* by starting_art_id ascending */);
int cumulativeSamples = 0;
for (auto *sampcoll : orderedSampColls) {
  for (u32 i = 0; i < sampcoll->nNumArts; ++i) {
    const u32 artId = sampcoll->starting_art_id + i;
    artIdToArtMap[artId]       = &sampcoll->akArts[i];
    artIdToSampleNumMap[artId] = sampcoll->akArts[i].sample_num + cumulativeSamples;
    artIdToSampCollMap[artId]  = sampcoll;
  }
  cumulativeSamples += static_cast<int>(sampcoll->sampleCount());
}
```
**Three rules Cetra is missing:**
1. Collections are ordered by `starting_art_id` - C1 (0) then C2 (53).
2. An articulation id is `starting_art_id + i`, so **C2 supplies arts 53..127 and OVERRIDES C1's 53..127**.
   `AkaoInstr::useColl` builds one instrument per art with `sampcoll->starting_art_id + i`.
3. `sample_num` is **offset by `cumulativeSamples`** - C2's sample indices shift by C1's sample count.

### 21.3 THE x8 ADDRESS CONVERSION, CONFIRMED AGAINST REAL SPU RAM
`spuAddr = registerValue << 3`. Reading `scratch/brr890-mcp/out/owa_focus/spu_ram.bin` **directly** at the
user's PSF SPU Player scan values gives `BADFILTER`/28-sample garbage; reading at **address x8** gives:
```
ram[0x38560] (0x070AC x8)  84,000 samples   art 53 region
ram[0x3F880] (0x07F10 x8)  47,852 samples
ram[0x46350] (0x08C6A x8)  40,992 samples   collection-2 record
ram[0x4BED0] (0x097DA x8)  49,252 samples   collection-2 record
```
**40,992 and 49,252 match the collection-2 span census EXACTLY** and resemble `lb2.sf2`'s choir lengths.
**The user's scan reports register units; x8 gives the SPU RAM address.** My earlier "x8 reads zeros" was
correct about `ram[A*8]` and wrong about what it meant - the conversion is required, in the other direction.

### 21.4 THE "ONLY 28 KiB CHANGES" MEASUREMENT, RECONCILED
A teammate diffed whole SPU RAM at 40 s / 75 s / 200 s and found **every** differing byte in
`0x79000-0x7FFFF`, with the other ~484 KiB byte-identical. **That is not a contradiction with the choir
being present - it is evidence of how the bank is loaded:**
* The sample bank (483,216 bytes) is uploaded **ONCE** at start-up to SPU destination `0x1010` and never
  changes. **The C2 choir is inside it** - `ram[0x46350]` and `ram[0x4BED0]` decode to full-length chains
  in the captured RAM, so **the collection IS resident by the time 40 s is reached**.
* The changing region is **the SPU's reverb work area** (base in the `0x7C000` class, ~28 KB), which is
  rewritten every frame by design.
* **So "the samples do not change" and "the choir is in RAM" are both true** - the samples were loaded
  before the earliest snapshot, and what moves afterwards is reverb scratch.

**Method note:** the first attempt to test the overlay compared four key-on captures and found ~5.43% of
RAM differing in ~450-1050 byte runs, all above `0x79000`. That was read as possible overlay evidence and
reported as inconclusive. **It was the reverb buffer**, and the correct test was a dated diff across
cutoffs, which is what settled it.
