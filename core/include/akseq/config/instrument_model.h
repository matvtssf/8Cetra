// The instrument / sample model. See docs/12-instrument-sample-model.md.
//
// WHY THIS EXISTS. The application used to conflate three things under one word:
//
//   * `AkaoArticulation` IS the sample - it carries the SPU address, the loop point, the envelope and
//     the pitch. That is correct and this file does not replace it.
//   * `InstrumentNames` is a flat map { articulation index -> name } loaded from `names.json`. So a NAME
//     is keyed to a position, which means it cannot follow a sample if the bank is re-ordered.
//   * THE INSTRUMENT - the thing a `ProgramChange` selects - had no name and no record anywhere. The UI
//     showed sample names in the track list and called them instruments.
//
// THIS FILE SPLITS THEM. A `Sample` names and documents a thing that makes a sound; an `Instrument`
// names and documents a thing a sequence selects, and ASSIGNS samples to itself. For FF4-7 that
// assignment is one-to-one (the user's stated assumption); FF8 and FF9 need many-to-one, which is why
// the assignment is a list rather than a single index.
//
// MIGRATION IS LOSSLESS BY CONSTRUCTION: `modelFromBank` attaches each name in `names.json` to the SAMPLE
// at that index. An existing file therefore produces exactly the sample names the app shows today, and
// the instrument names default to something usable before anyone edits anything.

#ifndef AKSEQ_CONFIG_INSTRUMENT_MODEL_H
#define AKSEQ_CONFIG_INSTRUMENT_MODEL_H

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "akseq/config/instrument_layout.h"
#include "akseq/config/instrument_names.h"
#include "akseq/config/instrument_standard.h"
#include "akseq/config/fm_patch.h"

namespace akseq::config {

// WHAT A THING IS, as a classification the user owns (`InstrumentKind`), and what an instrument's
// FF8/FF9 fields ARE (`InstrumentRegion`, `InstrumentDrumRecord`, `InstrumentEnvelope`), now live in
// `instrument_standard.h`: the driver capability table needs both, and this header includes it. Code
// that includes the model still sees them in this namespace.

// A DRUM'S NUMBER IS A NOTE, NOT A PROGRAM, and this is the whole reason the two are separate
// fields. General MIDI names a melodic instrument by PROGRAM (0..127) and a kit piece by PERCUSSION
// NOTE (35..81): channel 10 ignores the program and keys the kit by note. So a kick is program 0
// (or none) but NOTE 35, and a snare is NOTE 38 -- and there is no program that means "kick".
//
// Until this field existed the note had nowhere to live but `generalMidiPatch`, which made a drum
// row indistinguishable from a melodic one that happened to be holding 35 (Fretless Bass). The
// user's report: "instead of choosing 128: Standard Drum Kit / Percussion you chose the note numbers
// that the drums are assigned to ... we really do need to support bank numbers and drum note numbers
// if they are to play in an assigned drum kit".
//
// -1 is "not assigned" (the export supplies a fallback by name), and the values below are the two
// non-note states a kit can be in. 0 is deliberately free: GM percussive notes start at 35.
inline constexpr int kDrumNoteUnassigned = -1;
// "Percussion, unspecified" -- what FF4SNES/instruments.json writes as gm_patch 128 and what
// `inferInstrumentKindFromName` reads as a drum. A real note number is a better answer, and this is
// what an instrument that has not been given one holds.
inline constexpr int kDrumNoteAny = 0;
// GM's percussive note range on channel 10, inclusive.
inline constexpr int kDrumNoteMin = 35;
inline constexpr int kDrumNoteMax = 81;

// One sample: the bank's articulation, plus the two pieces of documentation the user asked for.
struct Sample {
  int id = -1;                 // stable: the bank's articulation index
  std::string name;            // editable; migrated from names.json
  std::string source;          // editable free text: where this sample came from
  int generalMidiPatch = -1;   // editable; -1 means "not assigned"
  int generalMidiBank = 0;     // editable: MIDI bank number (0..127)
  // A sample can be a kit piece too. Reported for the same reason the patch is: the Samples view
  // reads this struct and must be able to say what the sound is without holding the bank.
  int drumNote = kDrumNoteUnassigned;
  // Address and pitch are REPORTED here for the UI, and are the bank's values, not the user's. They are
  // copies rather than references so a view can be handed a Sample without also holding the bank.
  std::uint32_t spuStart = 0;
  std::uint32_t spuLoop = 0;
  int unityKey = 72;
  int fineTuneCents = 0;
};

// ==========================================================================================
// TRACKER INSTRUMENT ENVELOPES (Impulse Tracker; docs/221)
// ==========================================================================================
//
// An IT instrument carries THREE 25-point envelopes - volume, panning and pitch - and the pitch
// envelope can instead be a FILTER (cutoff) envelope, declared by bit 7 of its flags byte. They are
// instrument data, not sequence data: a note sounds through whichever envelope its instrument names,
// and no sequence command is needed to arm one.
//
// WHY THIS LIVES ON THE INSTRUMENT MODEL. The Instruments tab is the surface that shows and edits an
// instrument's own settings, and an envelope is exactly that. The model already keeps each format's
// own instrument facts (FF8/FF9 regions and their four ADSR bytes); this is the tracker format's
// equivalent, and `present` is false for every instrument whose source has no such envelopes, so no
// other format is affected.
//
// THE UNITS ARE THE TRACKER'S OWN, deliberately: volume 0..64, panning -32..+32 (centre 0), pitch
// -32..+32 half-semitones, filter envelope -32..+32 cutoff modifiers. Converting them to the PSX
// ADSR here would lose the shape this model exists to carry; the IT importer still bakes the audible
// per-tick automation separately, and the IT writer reads these points straight back out.
struct TrackerEnvelopePoint {
  int tick = 0;   // node time, IT ticks (the envelope's own clock)
  int value = 0;  // the kind's own unit
};

enum class TrackerEnvelopeKind : std::uint8_t {
  Volume = 0,
  Panning = 1,
  Pitch = 2,
  Count = 3,
};

struct TrackerEnvelope {
  bool enabled = false;
  bool loop = false;
  bool sustain = false;
  // IT 2.14+ stores node values as signed differences. The importer normalises them, so this is
  // carried for a writer that wants to reproduce the original encoding, never applied to the values.
  bool carry = false;
  // PITCH ENVELOPE ONLY: use it as the cutoff (filter) envelope instead of a pitch envelope.
  bool cutoffMode = false;
  int loopBegin = 0;
  int loopEnd = 0;
  int sustainBegin = 0;
  int sustainEnd = 0;
  std::vector<TrackerEnvelopePoint> points;

  [[nodiscard]] bool empty() const noexcept { return points.empty(); }
};

struct TrackerEnvelopeSet {
  // False for an instrument that came from a source with no tracker envelopes (every non-IT family).
  bool present = false;
  std::array<TrackerEnvelope, static_cast<std::size_t>(TrackerEnvelopeKind::Count)> envelopes{};

  [[nodiscard]] const TrackerEnvelope& get(TrackerEnvelopeKind kind) const noexcept {
    return envelopes[static_cast<std::size_t>(kind)];
  }
  [[nodiscard]] TrackerEnvelope& get(TrackerEnvelopeKind kind) noexcept {
    return envelopes[static_cast<std::size_t>(kind)];
  }
};

// THE VALUE RANGES the three envelopes use, for a UI that has to draw them. Exposed here so the
// editor and the codec cannot disagree about what "full" means for a panning node.
struct TrackerEnvelopeRange {
  int minimum = 0;
  int maximum = 64;
};
[[nodiscard]] inline TrackerEnvelopeRange trackerEnvelopeRange(TrackerEnvelopeKind kind) noexcept {
  switch (kind) {
    case TrackerEnvelopeKind::Volume:
      return {0, 64};
    case TrackerEnvelopeKind::Panning:
    case TrackerEnvelopeKind::Pitch:
      return {-32, 32};
    case TrackerEnvelopeKind::Count:
      break;
  }
  return {0, 64};
}

// One instrument: the thing a ProgramChange selects.
struct Instrument {
  int program = 0;                     // the Akao program number, 0..127
  std::string name;                    // EDITABLE AND INDEPENDENT of any sample name
  std::string source;                  // editable free text
  int generalMidiPatch = -1;           // editable; -1 means "not assigned"
  int generalMidiBank = 0;             // editable: MIDI bank number (0..127)
  // THE KIT PIECE, as a GM percussion note (35..81). Read only when `kind == Drum`; a melodic
  // instrument leaves it at kDrumNoteUnassigned and nothing changes for it.
  int drumNote = kDrumNoteUnassigned;
  InstrumentKind kind = InstrumentKind::Melodic;
  std::vector<int> samples;            // SAMPLE IDS assigned to this instrument, in order

  // ==========================================================================================
  // THE FF8/FF9 INSTRUMENT STANDARD (instrument_standard.h, docs/79)
  // ==========================================================================================
  //
  // `samples` above is the FF4-FF7 answer: one sample per program. An FF8/FF9 melodic instrument is a
  // KEY-SPLIT MULTISAMPLE instead, and `regions` is that map: each entry covers a key range, names the
  // sample, and carries the region's volume and four envelope bytes. The driver's own rule applies -
  // the FIRST region whose range contains the note wins - and an empty list is not an error: it means
  // "the assigned samples cover the whole keyboard", which is exactly what the FF4-FF7 migration
  // produces, so an old bank or manifest needs no new fields to keep working.
  //
  // `drumRecords` is the per-key kit of a drum instrument. FF8/FF9 key it by the written key and each
  // record carries the articulation, the played pitch, attenuation, pan and reverb-on. FF7's 0xEC kit is
  // the same shape with twelve records keyed 24..35 (docs/12 section 8) - the user's point that FF7 drums
  // ARE instruments - so the tab edits both through this one field; `config::drumRecordForKey` applies
  // the driver's own `24 + key % 12` read for the twelve-record form.
  //
  // THE DEFAULTS BELONG TO THE RECORD, NOT THE SAMPLE: 15 corpus cases name one articulation from records
  // with contradictory attenuation/pan/pitch (docs/79 section 79.4), so putting them on `Sample` would be
  // structurally wrong. `Sample` stays the thing that makes a sound; the region/record is the thing that
  // SELECTS it and supplies its defaults.
  std::vector<InstrumentRegion> regions;
  std::vector<InstrumentDrumRecord> drumRecords;
  int coarseTune = 0;                  // -60..+60 semitones (instrument-level offset)
  int fineTune = 0;                    // -99..+99 cents (instrument-level offset)

  // ==========================================================================================
  // THE TRACKER INSTRUMENT FACTS (Impulse Tracker; docs/221). `envelopes.present` is false for every
  // other family, so an FF7 bank's instruments read exactly as they did before.
  // ==========================================================================================
  TrackerEnvelopeSet envelopes;
  // The instrument's INITIAL FILTER (IT IFC/IFR, 0..127 each). -1 is "the file did not set it",
  // which is a different state from 0 and is what the writer needs to reproduce the file: IT's bit 7
  // of the byte is "use this value", so a parsed 0x7F without the bit is not a setting.
  int filterCutoff = -1;
  int filterResonance = -1;
  bool filterCutoffSet = false;     // bit 7 of IFC
  bool filterResonanceSet = false;  // bit 7 of IFR
  // NEW NOTE ACTION and the duplicate check (IT instrument header +0x11..+0x14). NNA is what a new note on
  // the same channel does to the note already sounding: 0 = cut, 1 = continue, 2 = note off, 3 = note fade.
  // DCT selects what "duplicate" means (0 off, 1 note, 2 sample, 3 instrument) and DCA is the action taken
  // on a duplicate (0 cut, 1 note off, 2 fade). `fadeOut` is IT's volume fade-out in ticks (0..65535).
  // These belong to the instrument, and an IT import is the only family that sets them; 0/0/0 back is IT's
  // default and also what every other family writes.
  int nna = 0;
  int dct = 0;
  int dca = 0;
  int fadeOut = 0;

  // ==========================================================================================
  // GENESIS / MEGA DRIVE YM2612 VOICE (docs/250)
  // ==========================================================================================
  // Present only for instruments imported from a Genesis-family source or edited in the
  // Instruments tab while a Genesis-family output is selected.  The patch keeps the YM2612
  // register units (four operators, algorithm, feedback, LFO) so TFI exchange and the
  // native renderer see exactly the same values.
  bool hasFm = false;
  FmPatch fmPatch{};

  // The region the driver would select for `key`, or nullptr when the instrument has no region map. One
  // implementation (`firstRegionForKey`) shared with the bake, so the pane and the stream cannot pick
  // different regions for the same note.
  [[nodiscard]] const InstrumentRegion* regionForKey(int key) const noexcept {
    return firstRegionForKey(regions.data(), regions.size(), key);
  }
  // The kit record for a written key, applying FF7's twelve-record `24 + key % 12` rule when that is the
  // shape the kit has. nullptr when there is no kit or no record for the key (a gap is allowed: an FF8
  // kit may have unused keys between used ones). Fully qualified because the member has the same name.
  [[nodiscard]] const InstrumentDrumRecord* drumRecordForKey(int key) const noexcept {
    return ::akseq::config::drumRecordForKey(drumRecords.data(), drumRecords.size(), key);
  }

  // DERIVED, NOT AUTHORITATIVE: whether any sequence event selects this instrument as a drum kit.
  // Evidence, kept beside the user's `kind` rather than replacing it - where the two disagree the user's
  // value wins, and the disagreement is worth SHOWING rather than resolving. docs/12 7.2.
  bool observedDrumUse = false;
};

// The effect values one note on this instrument resolves to: the region's (or drum record's) defaults
// when the instrument has a map for the key, otherwise the neutral default (unity volume, inherit pan
// and reverb, no envelope override). Never returns an "unknown": the bake needs an answer for every note
// and an instrument with no map is genuinely "no defaults", not "ask again".
[[nodiscard]] InstrumentEffectValues effectValuesForNote(const Instrument& instrument, int key) noexcept;

// ---------------------------------------------------------------------------
// WHO CLAIMS A GM PATCH, AND WHY "RESOLVED" IS NOT THE WHOLE ANSWER
// ---------------------------------------------------------------------------
//
// WHY THIS EXISTS. `instrumentForGm` answers with ONE instrument and says nothing about the others, so the
// MIDI import report printed "patches: 22 of 22 resolved" - a line that names neither the program a patch
// went to nor the other instruments that claimed it. MEASURED in this tree: instruments/ff7.instruments.json
// maps the FF7 string family onto SIX instruments all carrying GENERAL MIDI PATCH 48, one per bank - program
// 42 "strings" on bank 0, 60 "gSTR" on bank 1, 62 "Jstr" on bank 2, 67 "Jstr" on bank 3, 83 "stringsN" on
// bank 4, 84 "stringsF" on bank 5. A MIDI file whose string tracks carry no bank select uses bank 0, so the
// first exact match (program 42) answered every one of them and the report named none of that.
//
// WHAT THE LOOKUP ACTUALLY DOES, UNCHANGED: `instrumentForGm` scans in MODEL order (which is program order
// for a model built by `modelFromBank`) and returns the first instrument with the exact (bank, patch); for a
// non-zero bank it then falls back to the first bank-0 claimant, then to the first claimant on ANY bank, then
// to a sample's GM fields. Two different ambiguities follow from that, and a caller must not conflate them:
//
//   * `exactTierAmbiguous()` - two or more instruments claim this very (bank, patch). The lookup silently
//     returned one of them in model order. That is a catalogue problem, not a property of the input file,
//     and it is the only case in which "resolved" is a coin flip.
//   * `patchAmbiguous()` - more than one instrument claims the patch somewhere. This is the normal shape of
//     a target catalogue that maps one GM family into several banks ON PURPOSE (the six strings above), and
//     it is TRUE for the measured case while the bank-0 exact tier is NOT ambiguous: the file asked for the
//     one FF7 string sound GM bank 0 answers to, and the other five are reachable only through a bank select.
//
// READ-ONLY, AND BESIDE `instrumentForGm` RATHER THAN INSTEAD OF IT: existing UI and tests depend on the
// first-match rule, so this exposes the claim set for a report to NAME (and for a future explicit preference
// rule to consult) without changing what the lookup returns.
//
// NUMBERS ARE THE STORED 0-BASED VALUES (`Instrument::generalMidiPatch` / `Instrument::generalMidiBank`),
// the same ones the lookup takes. A value outside 0..127 is NOT a GM patch and has no claimants here: -1 is
// this model's "not assigned" default (see `Sample`/`Instrument`) and 128 is the FF4 file's drum marker,
// which the name-matching comment above already treats as UNKNOWN rather than as a patch. The legacy
// `instrumentForGm` keeps matching raw stored integers and is deliberately not changed.
struct GmClaimants {
  // Instruments whose own (generalMidiBank, generalMidiPatch) is exactly (bank, patch), in model order.
  // `instrumentForGm` returns the first of these; a second entry is a resolution the catalogue left
  // undecided.
  std::vector<const Instrument*> exact;
  // Instruments that claim `patch` on another bank, in model order. They are what makes the patch ambiguous
  // as a NAME ("which string sound did the file mean?") without being candidates for the exact lookup.
  std::vector<const Instrument*> patchOnly;
  // What the lookup returns for (bank, patch), or nullptr. `instrumentForGm`'s own answer, so a caller can
  // quote the program the import actually wrote without duplicating the search rule.
  const Instrument* resolved = nullptr;

  // Every instrument that claims the patch, at any bank. A diagnostic COUNT, not a resolution: this is the
  // number a report prints beside the chosen program.
  [[nodiscard]] std::size_t claimantCount() const noexcept { return exact.size() + patchOnly.size(); }

  // More than one instrument claims this exact (bank, patch): the lookup's answer is model order, not an
  // answer the catalogue decided. A report must not present it as decided.
  [[nodiscard]] bool exactTierAmbiguous() const noexcept { return exact.size() > 1; }

  // More than one instrument claims this patch at any bank: the patch numbers a GM family the catalogue
  // spread across banks, so the resolved program is one of several possible sounds.
  [[nodiscard]] bool patchAmbiguous() const noexcept { return claimantCount() > 1; }
};

struct InstrumentModel {
  std::vector<Sample> samples;
  std::vector<Instrument> instruments;

  [[nodiscard]] bool empty() const noexcept { return instruments.empty() && samples.empty(); }

  [[nodiscard]] const Instrument* instrumentForProgram(int program) const noexcept;
  [[nodiscard]] const Sample* sampleById(int id) const noexcept;
  [[nodiscard]] Sample* sampleById(int id) noexcept;

  // Look up instrument / sample by GM bank and patch number
  [[nodiscard]] const Instrument* instrumentForGm(int bank, int patch) const noexcept;
  [[nodiscard]] const Sample* sampleForGm(int bank, int patch) const noexcept;

  // EVERY instrument that claims a GM (bank, patch), plus the instrument the lookup resolved, split by
  // claim tier. READ-ONLY and beside `instrumentForGm`; it never changes the first-match answer. See
  // `GmClaimants` above for what the two ambiguity flags mean and why the FF7 catalogue's six GM 48
  // claimants are the motivating case.
  [[nodiscard]] GmClaimants claimantsForGm(int bank, int patch) const;

  // ONE deterministic English line for the MIDI import report. English diagnostics, NOT localized UI copy -
  // the same rule `InstrumentMatch::reason` follows. Shape, for the measured six-GM48-claimants catalogue:
  //
  //   GM 48 bank 0 -> program 42 "strings"; 6 instruments claim GM 48: 42 strings (bank 0), 60 gSTR
  //   (bank 1), 62 Jstr (bank 2), 67 Jstr (bank 3), 83 stringsN (bank 4), 84 stringsF (bank 5)
  //
  // When the exact tier itself is ambiguous, `; ambiguous exact tier: <n> instruments claim GM <patch> bank
  // <bank>` is appended. `unresolved` replaces the program when nothing matches; `; no instrument claims GM
  // <patch>` is appended when the claimant set is empty, with ` (resolved through a sample)` when the legacy
  // sample fallback found the answer - so the line never names an instrument the claimant list omitted. The
  // labels are `labelForProgram`, so a program with no name still reads. Deterministic: same model and
  // inputs produce the same bytes - no locale, no floating point, claimants in model order with the exact
  // tier first (asserted in tests/instrument_model.cpp).
  [[nodiscard]] std::string describeGmResolution(int bank, int patch) const;

  // The name to show for a program: the instrument's own name, or a stable fallback built from the
  // program number. NEVER a sample name - that was the conflation this file exists to undo.
  [[nodiscard]] std::string labelForProgram(int program) const;

  // The name to show for a sample: its own name, or "#<id>" so an unnamed one still reads.
  [[nodiscard]] std::string labelForSample(int id) const;

  // THE NOTE A DRUM PROGRAM PLAYS, resolved for an exporter. Never returns a program: the caller
  // writes it into a note-on data byte, which lives in the same 0..127 space as a program but means
  // something else. See the note on `Instrument::drumNote`.
  [[nodiscard]] int drumNoteForProgram(int program) const;
};

// True when a number is a GM percussive note rather than a GM program. THE RANGES OVERLAP -- 46 is
// both Orchestral Harp and Open Hi-Hat -- which is exactly why a note cannot be stored in the patch
// field and recovered later by looking at the value.
[[nodiscard]] bool isGmDrumNote(int value) noexcept;

// ---------------------------------------------------------------------------
// FINDING "THE SAME" INSTRUMENT IN ANOTHER BANK, BY NAME
// ---------------------------------------------------------------------------
//
// WHY THIS EXISTS. The mapping modal shows one game's instruments beside FF7's, and it has to say which
// FF7 instrument answers to, for example, FF4's `rsnare`. It used to guess with `instrumentForGm(0, gm)`
// and then, when that found nothing, with a SUBSTRING test that only fires when the wanted name happens
// to be contained in the candidate's - so everything else silently landed on the FIRST instrument in the
// list, which looks deliberate and is not. The user: "GM # linking is good but we need to link more to
// the names of the samples ... the dropdown in the modal should find the closest FF7 sample and utilize
// it."
//
// WHAT IT IS. An integer score for one candidate against a wanted name, plus a best-match search over a
// model. NO floating point, NO locale-sensitive comparison, and no dependence on anything but the inputs
// and the model's own order, so the same inputs always give the same answer (asserted in
// tests/instrument_model.cpp).
//
// THE NORMALISED FORM, and the splits are the point: FF7 compresses words and joins them in camel case,
// so an unsplit token is opaque ("stringsN", "gSTR", "c1choir"). Breaks are a separator; a LETTER next to
// a DIGIT either way ("c1choir" -> {c, 1, choir}, "per1" -> {per, 1}, "B3" -> {b, 3}); a lower-case letter
// followed by an upper-case one ("stringsN" -> {strings, n}, "gSTR" -> {g, str}); and an upper-case run of
// two or more followed by a lower-case one. WHAT DOES NOT SPLIT: a SINGLE leading capital followed by
// lower case, so "Rsnare" stays one token and FF4's "rsnare" remains an EXACT match for it - splitting it
// would demote the pair and let FF7's plain "snare" win instead. The same rule keeps "Chh"/"Ohh" whole for
// the hi-hat family keys and "Hstr"/"Tbell"/"Abass"/"Ebass" whole, where the abbreviation tier peels the
// leading letter during COMPARISON without destroying the name. The JOINED form is the words concatenated,
// which is why "bpianostr", "b piano str" and "B-PIANO-STR" compare equal.
//
// THE TIERS, STRONGEST FIRST. A stronger tier wins outright; the GM patch only breaks ties INSIDE a tier.
//
//   1. EXACT      score 40000. Joined forms equal, so "rsnare" finds FF7's "Rsnare" and "kick" finds
//                 "Dkick" once the drum D below is stripped.
//   2. WORD       score 20000 + 500 per shared word. The WANTED name is first expanded through the
//                 synonym table, which is what lets "hsnare" (hard snare) reach FF7's plain "snare"
//                 rather than the first of its three snare samples. A word that is ALL DIGITS is not
//                 evidence and does not count: "sfx2" and FF7's "fm2" share a variation index, not a
//                 name. Candidate names are matched as the bank wrote them: they are the vocabulary
//                 being searched.
//   3. ABBREVIATION score 15000 + 500 per matching token pair. The rule is token against token and
//                 anchored at the START, which is what makes a three-letter key safe: (a) PREFIX - one
//                 token is a prefix of the other and the shorter is at least three characters, so
//                 "strings" reaches "str" and "guit" reaches "guitar"; (b) PEELED CORE - strip ONE
//                 leading letter from a token of four or more characters and compare the cores for
//                 equality or prefix agreement, so "Hstr" reaches "strings" ("hstr" -> "str"), "lpiano"
//                 reaches "piano", and "dbass"/"sbass"/"Abass" all reduce to "bass".
//                 THE GUARD, which is the whole reason the rule is prefix-anchored: "str" must never match
//                 "instrument". It cannot - there is no substring test here, so a key inside the MIDDLE of
//                 a word is unreachable. tests/instrument_model.cpp asserts that pair, because loosening
//                 this into a substring test is the mistake the family table already made once.
//                 THIS TIER SITS BELOW WORD, deliberately, and that is a deviation from the brief that
//                 asked for it above: FF4's "piano" (patch 0) would otherwise answer with FF7's "lpiano"
//                 (patch 1) - a peeled abbreviation - instead of the sample actually named "piano".
//   4. FAMILY     score 10000 + 500 per shared family. The curated family table maps the abbreviations
//                 and families this project actually meets - guit/guitar/nylon/steel, phh/chh/hihat,
//                 dbass/abass/kbass/sbass, mba/marimba/dulcimer, whis/whistle/flute, timp/timpani,
//                 hsnare/rsnare/snare/sd, hkick/kick/bass drum, crash/cym, chh/ohh, agogo/woodblock,
//                 timbale/tom, cuica/perc/sfx, choir/voice/aah, harp, maracas, bell, noise - to a family
//                 id. A key matches a word when they are equal, or - for keys of FOUR characters or
//                 more - when the word contains the key, which is what reaches "bpianostr" (piano) and
//                 "resonantnoise" (noise). Four is a measured floor rather than a guess: at three, the key
//                 "str" fired inside "instrument" and an unknown name scored as a strings match.
//   5. GM PATCH   a TIE-BREAK ONLY, and inside a tier: rank 2 when both sides name a patch and the patch
//                 AND bank agree, 1 when the patch agrees on another bank or falls in the same GM family
//                 of eight patches, 0 when either side's patch is unknown, -1 when both are known and in
//                 different families. The SELECTION KEY is the tier, then the name evidence, then this
//                 rank, then the earlier instrument - so a patch bonus can never lift a candidate into a
//                 better tier, which is what "names first, not just GM number" means in code. A patch
//                 outside 0..127 is UNKNOWN, not a value: FF4SNES/instruments.json marks its drums with
//                 128, which is not a patch, and reading it as one would compare it against a real FF7
//                 patch and lose. The displayed `score` adds the GM points (+2000/+1000/-1500) for the
//                 tooltip only.
//   6. THE DRUM D. FF7 prefixes its drum samples with a D ("Dkick", "DRsnare", "DChh"), a label for the
//                 KIND rather than part of the name. For a candidate whose kind is Drum - and for a wanted
//                 name whose kind is Drum - a second variant with a leading "d" removed is tried ALONGSIDE
//                 the name itself, never instead of it, so a drum genuinely named "drumroll" keeps its own
//                 form as the better variant. A melodic name starting with D is untouched.
//   7. SOUND EFFECTS. A candidate whose patch is in GM's sound-effect family (120..127), where FF7 keeps
//                 "guitar fret", is excluded from the first pass and considered only when nothing else
//                 matched at all. It is not a rejection: a query for "guitar fret" or "gun" must still
//                 find its sample. What it prevents is "guitar fret" SHARING THE WORD "guitar" and beating
//                 every real guitar in the bank - which is what the running application did.
//
// HARD FILTER, applied before scoring, so a candidate that fails it is never suggested: `candidate.kind`
// must equal `wantedKind` - a drum never answers a melodic name or the reverse.
//
// ZERO MEANS "NO MATCH" - for an empty model, for a name and patch that agree with nothing, and when
// every candidate of the matching family is removed by `kind`. Callers MUST treat it as "no suggestion"
// rather than falling back to the first entry of a list; that fallback is the defect this replaces.
struct InstrumentMatch {
  const Instrument* instrument = nullptr;  // nullptr when nothing scored above zero
  int score = 0;                           // 0 = no match; higher is better (the tiers above)
  int nameTier = 0;                        // 4 exact, 3 word, 2 abbreviation, 1 family, 0 name silent
  bool nameExact = false;                  // tier 4
  bool gmExact = false;                    // both sides named a patch and they are equal
  bool drumFilterRejected = false;         // a candidate scored above this result before `kind` removed it
  bool approximate = false;                // a family-level or GM-only answer, not a name match
  // SHORT DIAGNOSTIC ENGLISH, for a tooltip only. This is NOT user-facing copy: a sentence the user
  // reads comes from `locales/en.txt` and `locales/ja.txt` through `akseq::loc::tr`.
  std::string reason;
};

// The normalised word list of a name, joined by single spaces (documented above; exported because the
// tests and the tools both need to state what "the same name" means without duplicating the rule).
[[nodiscard]] std::string normalizeInstrumentName(const std::string& name);

// One candidate against one wanted name. 0 means "this candidate is not a match".
[[nodiscard]] int scoreInstrumentForName(const Instrument& candidate, const std::string& wantedName,
                                         int wantedGmPatch, int wantedGmBank, InstrumentKind wantedKind);

// The best candidate in the model, with the reason and the tier flags the UI needs to explain the pick.
[[nodiscard]] InstrumentMatch matchInstrumentForName(const InstrumentModel& model,
                                                     const std::string& wantedName, int wantedGmPatch,
                                                     int wantedGmBank, InstrumentKind wantedKind);

// The same, returning only the instrument. `scoreOut` receives the winning score (0 with a nullptr
// result). A tie keeps the EARLIER instrument, which for a model built in program order is the lower
// program number - deterministic, and the reason this can be tested.
[[nodiscard]] const Instrument* bestInstrumentForName(const InstrumentModel& model,
                                                      const std::string& wantedName, int wantedGmPatch,
                                                      int wantedGmBank, InstrumentKind wantedKind,
                                                      int* scoreOut = nullptr);

// The kind to use for a caller that has only a NAME and a GM patch - which is exactly what the mapping
// modal has, since its input side is a flat `names.json` plus an `instruments.json` that marks drums
// with patch 128. Rules, in order:
//   * patch 128 or more (the FF4 file's drum marker) -> Drum;
//   * patch 112..119 (GM's percussive programs) -> Drum;
//   * the name belongs to a percussion family and to no melodic one -> Drum;
//   * otherwise Melodic.
// `fallback` is returned when the name and the patch say nothing at all, so a caller holding real
// evidence (an `is_drum` flag) is never overruled by this guess.
[[nodiscard]] InstrumentKind inferInstrumentKindFromName(const std::string& name, int gmPatch,
                                                         InstrumentKind fallback = InstrumentKind::Melodic);

// PERSISTENCE. The user's fields - a source note, a GM patch number, an instrument's own name, the
// melodic/drum flag and the assigned-sample list - have nowhere to live in `names.json`, which is a
// flat `{index: name}` map keyed to an articulation position and nothing more. So they go in a SECOND
// file beside the bank, and `names.json` keeps working exactly as it does today.
//
// ONE FILE, TWO WRITERS, NO COUPLING: this is a separate manifest, not a replacement. An existing
// `names.json` loads first (establishing sample names), then this manifest overlays whatever the user
// has edited. That is why the format carries a version and why an unknown key is IGNORED rather than
// fatal - a manifest written by a later build must not stop an earlier one from opening the bank.
//
// `key=value` lines, one per setting, following the same tolerant shape as `akseq::config::Settings`:
// integers are parsed strictly so a typo cannot become a silent value, and every malformed line is
// reported rather than dropped. There is no JSON dependency here on purpose.
[[nodiscard]] std::string writeManifest(const InstrumentModel& model);

// Parse into `model`, leaving fields the file does not mention untouched - so this can be applied over a
// model already built from `names.json`. Returns false only when nothing could be read at all; a file
// with a few bad lines still returns true and reports them through `error`.
bool parseManifest(const std::string& text, InstrumentModel& model, std::string* error = nullptr);

// Parse instrument JSON (such as instruments.json with GM patch and bank mappings).
// Tolerant parser: supports both { "id": "name" } and { "id": { "name": ..., "gm_patch": ..., "gm_bank": ..., "is_drum": ... } }
bool loadInstrumentJson(const std::string& jsonText, InstrumentModel& model, std::string* error = nullptr);

// Write instrument JSON representing the model's samples/instruments with GM patches and bank numbers.
[[nodiscard]] std::string writeInstrumentJson(const InstrumentModel& model);

// ---------------------------------------------------------------------------
// THE PATCH CATALOGUE A MIDI IMPORT RESOLVES GM PROGRAMS AGAINST (docs/160)
// ---------------------------------------------------------------------------
//
// WHY THIS EXISTS. A MIDI file addresses programs in the GENERAL MIDI numbering ("GM 73 is the flute"),
// while the sequence we import into addresses a DRIVER's own programs (FF7 program 46 is also the flute,
// but the number a `0xA1 ProgramChange` writes is the driver's). The join between the two numberings is
// the driver's instrument definitions: `instruments/ff7.instruments.json` hard-codes the GM patch for
// every FF7 program, and that is the table the import must resolve through. MEASURED DEFECT THIS
// REPLACES (2026-11-07, the user): "the midi patches don't seem to match the instrument GM patch
// numbers used in the output drivers". On a bare launch no song has ever loaded, so the shell's
// instrument model was EMPTY when the import ran: the modal showed `channel 1: program 57` and the
// converter wrote the raw GM number as the program, because there was nothing to match it against.
// The FF7 catalogue's GM numbers were on disk and unused.
//
// WHAT THE IMPORT NEEDS FROM THIS FILE, in the order it asks:
//   1. a model built from the OUTPUT DRIVER's own catalogue (`instrumentModelFromDriverCatalogue`),
//   2. the standard GM numbering when the target has no instrument list of its own
//      (`standardGeneralMidiModel`), and
//   3. a count for the report and the modal (`summarizeGmCatalogue`) so a user can tell a matched
//      patch from an unmatched one instead of guessing.

// How much of a catalogue actually talks General MIDI. `declaring` counts instruments whose
// `generalMidiPatch` is a real GM program (0..127, any bank); `distinctPatches` counts the distinct
// program numbers those instruments claim, which is the number the modal and the report quote ("55 of
// 128 programs declare a GM patch"). A catalogue with `declaring == 0` cannot resolve a MIDI import at
// all and must be named as such rather than used silently.
struct GmCatalogueSummary {
  int programs = 0;        // instruments in the model (128 for a full program table)
  int declaring = 0;       // instruments carrying a GM patch 0..127
  int distinctPatches = 0; // distinct GM patch numbers among those instruments

  [[nodiscard]] bool usable() const noexcept { return declaring > 0; }
};

[[nodiscard]] GmCatalogueSummary summarizeGmCatalogue(const InstrumentModel& model) noexcept;

// THE MODEL BUILT FROM AN OUTPUT DRIVER'S OWN INSTRUMENT CATALOGUE FILE.
//
// PROGRAM-INDEXED CATALOGUES ONLY. A catalogue answers this question only when its keys are the program
// numbers a `ProgramChange` may write, because the model's `Instrument::program` is exactly that byte.
// For `ff7` that holds: `instruments/ff7.instruments.json` is keyed 0..127 by FF7 program, and the file
// carries each program's GM patch/bank, its drum flag and its drum note. It does NOT hold for `ff4`
// (keyed by the ROM's sample id) or `ff5` (keyed by library index): writing those keys as programs would
// address a different sound, so those drivers answer empty here and the caller falls back with a reason.
//
// AN EMPTY MODEL IS A NORMAL ANSWER - an unknown driver id, a driver this build has no catalogue for,
// or a catalogue this function does not consider program-indexed. It must never fall back to another
// driver's list: that is how a GM import ends up addressing FF7 programs on an FF5 target.
[[nodiscard]] InstrumentModel instrumentModelFromDriverCatalogue(std::string_view driverId);

// THE STANDARD GENERAL MIDI CATALOGUE, for a target with no instrument list of its own.
//
// Program N IS GM patch N (0..127, names from the GM program list), so an import through this model
// writes the FILE's GM numbers unchanged - the honest answer when there is no driver catalogue to
// translate into. This is also the catalogue that makes a GM-oriented writer agree with the MIDI file:
// the Impulse Tracker instrument header has a "MIDI program" field, and an IT export of a model built
// this way names the GM patch number the file specified.
//
// PERCUSSION. GM selects a kit piece by NOTE (35..81), never by program, and the model addresses drums by
// `Instrument::drumNote` with a program of its own. A GM-only catalogue therefore carries one Drum-kind
// instrument per percussion note, with the programs 128 + (note - 35) - numbers no GM program claims, so
// a melodic program 0..127 can never select a drum piece by accident. The import's channel-10 path finds
// them by note, exactly as it finds a driver catalogue's kit rows.
[[nodiscard]] InstrumentModel standardGeneralMidiModel();

// Build the model from a bank's articulation count plus whatever names were loaded.
//
// LOSSLESS MIGRATION: every name in `names` lands on the SAMPLE with that index, so the Samples list
// shows exactly what the instrument list shows today and nothing is lost. Each instrument defaults to
// the name of its single assigned sample while the assignment is one-to-one (FF4-7), which keeps the
// track list working before the user edits anything.
//
// `programCount` is 128 for Akao. Instruments are created for every program, because a sequence may
// select any of them and an absent record is indistinguishable from a silent one.
[[nodiscard]] InstrumentModel modelFromBank(std::size_t articulationCount, const InstrumentNames& names,
                                            int programCount = 128);

// THE SAME MODEL WITH THE BANK'S OWN SOURCE NOTES. `sources[i]` is the VGM Sound Sources attribution for
// articulation i (the bank's `articulationSources`); it lands on both the Sample and, in the 1:1 shape, the
// Instrument for that program. This is what makes FF6 and Chrono Trigger show a Source exactly as FF4/FF5/FF7
// do: those two have no `instruments.json`, only a sample library whose rows carry the attribution.
[[nodiscard]] InstrumentModel modelFromBank(std::size_t articulationCount, const InstrumentNames& names,
                                            int programCount, const std::vector<std::string>* sources);

// THE GROUPED FORM: one Instrument per SOURCE instrument instead of one per articulation.
//
// WHY. "One sample per program" is FF4-FF7's shape, not every bank's. FFX's WD bank gives one
// instrument a chain of key regions (a stereo piano is ten L/R pairs), and the 1:1 model above lists
// that as twenty instruments - the user's "not 20 different regions in the list.. it should be one
// piano instrument with all samples assigned to it", with the pair halves "listed in rows hard panned
// left and right". `layout` is the source's own grouping (`AkaoBank::instrumentLayout`,
// config/instrument_layout.h).
//
// WHAT IT BUILDS, when `layout` is NON-EMPTY:
//   * samples: one per articulation, named from `names` - UNCHANGED, so the Samples tab is the same
//     list it was;
//   * instruments: one per layout entry, `program` 0..N-1 in layout order (the bank's program numbers
//     are still what a `ProgramChange` carries, and for FFX they are articulation indices: the model
//     DESCRIBES the grouping, it does not renumber the stream);
//   * `Instrument::regions`: the entry's regions, `sample` = the articulation index, the key range and
//     the pan the source's driver writes at key-on. When `group.drum` is true, single-key regions
//     (`keyLow == keyHigh` in `0..127`) also populate `Instrument::drumRecords` with `relUnityKey` equal
//     to the slot key so drum kits have a key map matching the source's hardware pitch.
//     `Instrument::samples` lists the same articulation ids once each, in region order, so "all samples
//     assigned to it" is readable without walking the region map;
//   * `Instrument::name`: the layout's name, or empty when the source has none (the model's numbered
//     label then answers, as it does for an unnamed articulation).
//
// AN EMPTY `layout` RETURNS EXACTLY WHAT THE ONE-ABOVE RETURNS, from the same code path. That is not a
// convenience: every PSF bank and every cartridge build has no grouping to carry, and the FF7 name
// catalog's 93-articulation tests assert today's shape (128 programs, one sample each) byte for byte.
[[nodiscard]] InstrumentModel modelFromBank(std::size_t articulationCount, const InstrumentNames& names,
                                            int programCount,
                                            const std::vector<BankInstrumentLayout>& layout,
                                            const std::vector<std::string>* sources = nullptr);

}  // namespace akseq::config

#endif  // AKSEQ_CONFIG_INSTRUMENT_MODEL_H
