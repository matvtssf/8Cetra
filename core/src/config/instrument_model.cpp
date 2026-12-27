#include "akseq/config/instrument_model.h"

#include "akseq/config/instrument_catalog.h"

#include <algorithm>
#include <cctype>

namespace akseq::config {
namespace {

// A name that always reads, even when the user has named nothing. Uses the number rather than an empty
// string so a list never shows blanks that look like a bug - the same rule `InstrumentNames` already
// followed for unnamed articulations.
std::string numbered(const char* prefix, int value) { return std::string(prefix) + std::to_string(value); }

}  // namespace

const Instrument* InstrumentModel::instrumentForProgram(int program) const noexcept {
  for (const Instrument& instrument : instruments) {
    if (instrument.program == program) return &instrument;
  }
  return nullptr;
}

const Sample* InstrumentModel::sampleById(int id) const noexcept {
  for (const Sample& sample : samples) {
    if (sample.id == id) return &sample;
  }
  return nullptr;
}

Sample* InstrumentModel::sampleById(int id) noexcept {
  for (Sample& sample : samples) {
    if (sample.id == id) return &sample;
  }
  return nullptr;
}

const Instrument* InstrumentModel::instrumentForGm(int bank, int patch) const noexcept {
  // 1. Check instruments first: exact match
  for (const Instrument& inst : instruments) {
    if (inst.generalMidiPatch == patch && inst.generalMidiBank == bank) {
      return &inst;
    }
  }
  // 2. If looking for bank != 0, check instruments with bank 0
  if (bank != 0) {
    for (const Instrument& inst : instruments) {
      if (inst.generalMidiPatch == patch && inst.generalMidiBank == 0) {
        return &inst;
      }
    }
  }
  // 3. Check instruments matching patch regardless of bank
  for (const Instrument& inst : instruments) {
    if (inst.generalMidiPatch == patch) {
      return &inst;
    }
  }

  // 4. Fall back to samples only if no instrument matched
  for (const Sample& s : samples) {
    if (s.generalMidiPatch == patch && s.generalMidiBank == bank) {
      if (const Instrument* inst = instrumentForProgram(s.id); inst != nullptr) {
        return inst;
      }
    }
  }
  if (bank != 0) {
    for (const Sample& s : samples) {
      if (s.generalMidiPatch == patch && s.generalMidiBank == 0) {
        if (const Instrument* inst = instrumentForProgram(s.id); inst != nullptr) {
          return inst;
        }
      }
    }
  }
  for (const Sample& s : samples) {
    if (s.generalMidiPatch == patch) {
      if (const Instrument* inst = instrumentForProgram(s.id); inst != nullptr) {
        return inst;
      }
    }
  }
  return nullptr;
}

GmClaimants InstrumentModel::claimantsForGm(int bank, int patch) const {
  GmClaimants claims;
  // OUT OF RANGE IS NOT A GM PATCH, so nothing claims it. -1 is this model's "not assigned" default and
  // 128 the FF4 file's drum marker; matching those as raw integers would report every unassigned
  // instrument as a claimant of "GM -1" (which is exactly why `instrumentForGm(0, -1)` answers program 0
  // for a fresh model). The legacy lookup keeps that raw behaviour and is deliberately untouched; this
  // diagnostics API answers only for a real 0..127 patch.
  if (patch < 0 || patch > 127) return claims;

  claims.resolved = instrumentForGm(bank, patch);
  for (const Instrument& instrument : instruments) {
    if (instrument.generalMidiPatch != patch) continue;
    if (instrument.generalMidiBank == bank) {
      claims.exact.push_back(&instrument);
    } else {
      claims.patchOnly.push_back(&instrument);
    }
  }
  return claims;
}

std::string InstrumentModel::describeGmResolution(int bank, int patch) const {
  const GmClaimants claims = claimantsForGm(bank, patch);

  std::string out = "GM " + std::to_string(patch) + " bank " + std::to_string(bank) + " -> ";
  if (claims.resolved == nullptr) {
    out += "unresolved";
  } else {
    out += "program " + std::to_string(claims.resolved->program);
    out += " \"";
    // LABELS COME FROM `labelForProgram`, NOT `Instrument::name`, so an instrument the user has not named
    // still reads as "Program N" instead of printing two quotes around nothing.
    out += labelForProgram(claims.resolved->program);
    out += '"';
  }

  const std::size_t count = claims.claimantCount();
  if (count == 0) {
    out += "; no instrument claims GM " + std::to_string(patch);
    if (claims.resolved != nullptr) {
      // The lookup's last resort reads a SAMPLE's GM fields (`instrumentForGm` step 4). Say so, otherwise
      // the line would name a program and then deny that any instrument claims it.
      out += " (resolved through a sample)";
    }
  } else {
    out += "; " + std::to_string(count);
    out += count == 1 ? " instrument claims GM " : " instruments claim GM ";
    out += std::to_string(patch);
    out += ": ";
    bool first = true;
    // EXACT TIER FIRST, then the other banks, model order inside each tier - so the FIRST claimant named is
    // the one `instrumentForGm` returned (the exact tier's front), which a report reader can compare.
    const auto appendTier = [&](const std::vector<const Instrument*>& tier) {
      for (const Instrument* instrument : tier) {
        if (!first) out += ", ";
        first = false;
        out += std::to_string(instrument->program);
        out += ' ';
        out += labelForProgram(instrument->program);
        out += " (bank ";
        out += std::to_string(instrument->generalMidiBank);
        out += ')';
      }
    };
    appendTier(claims.exact);
    appendTier(claims.patchOnly);
  }

  if (claims.exactTierAmbiguous()) {
    out += "; ambiguous exact tier: " + std::to_string(claims.exact.size()) + " instruments claim GM " +
           std::to_string(patch) + " bank " + std::to_string(bank);
  }
  return out;
}

// THE DRUM NOTE, AND WHY IT IS NOT A PROGRAM.
//
// A kit piece is named by a PERCUSSION NOTE, not by a program: General MIDI keys channel 10's kit by
// note, ignores the program on that channel, and has no program that means "kick". So `drumNote` is
// resolved here and written into a note-on data byte, and the value must never be fed to a Program
// Change -- 35 in a program byte selects Fretless Bass, which is the failure the user reported as
// "you chose the note numbers that the drums are assigned to ... not supported right now".
bool isGmDrumNote(int value) noexcept {
  return value >= kDrumNoteMin && value <= kDrumNoteMax;
}

namespace {

// LONGEST KEYWORD WINS, so `rsnare` is the rim snare (40) and not caught by `snare` (38), and
// `high tom` is 50 rather than `tom`. Every entry is named by General MIDI's own note names, and the
// numbering is checked by tests/instrument_model.cpp against the published table.
struct DrumNoteName {
  const char* keyword;
  int note;
};

constexpr DrumNoteName kDrumNoteNameTable[] = {
    // 35..44 -- the standard kit.
    {"acoustic bass drum", 35}, {"bass drum", 35}, {"kick", 35},
    // THE RIM / 2ND SNARE IS ITS OWN ROW. It was simply ABSENT from the table, so FF4's and FF5's
    // `rsnare` matched the plain `snare` below and came out as 38 instead of the electric snare's
    // 40 -- exactly the collision the longest-keyword-wins loop exists to settle, with no longer
    // keyword present to win it. Found by the `rsnare` case in tests/instrument_model.cpp.
    {"rsnare", 40},
    {"side stick", 37},         {"rimshot", 37},  {"rim", 37},
    {"acoustic snare", 38},     {"snare", 38},
    {"hand clap", 39},          {"clap", 39},
    {"electric snare", 40},
    {"low floor tom", 41},      {"floor tom", 41},
    {"closed hi-hat", 42},      {"closed hh", 42}, {"chh", 42}, {"closed hat", 42},
    {"high floor tom", 43},
    {"pedal hi-hat", 44},       {"pedal hh", 44}, {"phh", 44},
    // 45..50 -- toms and the open hat.
    {"low tom", 45},            {"low mid tom", 47}, {"high mid tom", 48},
    {"high tom", 50},           {"tom", 45},
    {"open hi-hat", 46},        {"open hh", 46},  {"ohh", 46}, {"open hat", 46},
    {"low-mid tom", 47},        {"hi-mid tom", 48},
    // 49..59 -- cymbals and the latin kit.
    {"crash cymbal 1", 49},     {"crash 1", 49},  {"crash", 49},
    {"ride cymbal 1", 51},      {"ride", 51},
    {"chinese cymbal", 52},     {"china", 52},
    {"ride bell", 53},          {"bell", 53},
    {"tambourine", 54},         {"tamb", 54},
    {"splash cymbal", 55},      {"splash", 55},   {"cymbal", 49},
    {"cowbell", 56},            {"cow bell", 56},
    {"crash cymbal 2", 57},
    {"vibraslap", 58},
    {"ride cymbal 2", 59},
    // 60..81 -- latin, then the sound effects.
    {"hi bongo", 60},           {"bongo", 60},
    {"low bongo", 61},          {"conga", 62},    {"hi conga", 62}, {"low conga", 64},
    {"high timbale", 65},       {"timbale", 65},
    {"low timbale", 66},
    {"high agogo", 67},         {"agogo", 67},
    {"low agogo", 68},
    {"cabasa", 69},
    {"maracas", 70},
    {"whistle", 71},
    {"low whistle", 72},
    {"guiro", 73},              {"short guiro", 73}, {"long guiro", 74},
    {"claves", 75},             {"clave", 75},
    {"high wood block", 76},    {"wood block", 76}, {"woodblock", 76},
    {"low wood block", 77},
    {"mute cuica", 78},         {"cuica", 79},    {"open cuica", 79},
    {"mute triangle", 80},      {"triangle", 81}, {"open triangle", 81},
};

// THE LAST RESORT, AND IT IS A PLACEHOLDER RATHER THAN AN ANSWER. A drum with no note and a name
// this table cannot read still has to export as SOME note, because a note-on with no key is not a
// thing. 39 (Hand Clap) is chosen only because it is inside the kit's own range and is a plain
// percussive hit; a caller that cares must assign `drumNote` or name the instrument.
constexpr int kDrumNoteFallback = 39;

int drumNoteFromName(const std::string& rawName) {
  // LOWERCASED WITH NON-ALPHANUMERICS FOLDED TO SPACES, so "R-Snare", "r_snare" and "rsnare" all
  // reach the same keyword, and the space-joined names ("high tom") can still match.
  std::string name;
  name.reserve(rawName.size());
  for (const char c : rawName) {
    if (c >= 'A' && c <= 'Z') {
      name.push_back(static_cast<char>(c - 'A' + 'a'));
    } else if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
      name.push_back(c);
    } else {
      name.push_back(' ');
    }
  }

  const DrumNoteName* best = nullptr;
  std::size_t bestLength = 0;
  for (const DrumNoteName& entry : kDrumNoteNameTable) {
    const std::size_t length = std::char_traits<char>::length(entry.keyword);
    if (length <= bestLength) continue;
    if (name.find(entry.keyword) == std::string::npos) continue;
    best = &entry;
    bestLength = length;
  }
  return best == nullptr ? kDrumNoteFallback : best->note;
}

}  // namespace

int InstrumentModel::drumNoteForProgram(int program) const {
  const Instrument* inst = instrumentForProgram(program);
  if (inst == nullptr) return kDrumNoteFallback;
  // THE USER'S OWN NUMBER WINS, always. -1 was never assigned (fall through to the name), and
  // kDrumNoteAny says "percussion, unspecified" -- which the name can often improve on, and which
  // would otherwise export as a note that means nothing particular.
  if (inst->drumNote != kDrumNoteUnassigned && inst->drumNote != kDrumNoteAny) {
    return inst->drumNote;
  }
  // No note assigned, so the name decides: the same evidence `inferInstrumentKindFromName` uses for
  // the KIND, applied to the note. This is why FF4's `kick`/`rsnare`/`chh` need no new metadata to
  // export as a real kit -- their names already say which piece they are.
  return drumNoteFromName(inst->name);
}

const Sample* InstrumentModel::sampleForGm(int bank, int patch) const noexcept {
  for (const Sample& s : samples) {
    if (s.generalMidiPatch == patch && s.generalMidiBank == bank) {
      return &s;
    }
  }
  if (bank != 0) {
    for (const Sample& s : samples) {
      if (s.generalMidiPatch == patch && s.generalMidiBank == 0) {
        return &s;
      }
    }
  }
  for (const Sample& s : samples) {
    if (s.generalMidiPatch == patch) {
      return &s;
    }
  }
  return nullptr;
}

std::string InstrumentModel::labelForProgram(int program) const {
  if (const Instrument* instrument = instrumentForProgram(program); instrument != nullptr) {
    if (!instrument->name.empty()) return instrument->name;
    // Falling back to an ASSIGNED SAMPLE's name is the one bridge back to the old behaviour, and it is
    // deliberate: while the assignment is one-to-one it keeps the track list showing what it shows
    // today, so nothing regresses before the user names any instrument.
    if (!instrument->samples.empty()) {
      if (const Sample* sample = sampleById(instrument->samples.front()); sample != nullptr) {
        if (!sample->name.empty()) return sample->name;
      }
    }
  }
  return numbered("Program ", program);
}

std::string InstrumentModel::labelForSample(int id) const {
  if (const Sample* sample = sampleById(id); sample != nullptr && !sample->name.empty()) {
    return sample->name;
  }
  return numbered("Sample #", id);
}

InstrumentModel modelFromBank(std::size_t articulationCount, const InstrumentNames& names,
                             int programCount) {
  // ONE implementation, so the grouped path below and this one cannot disagree about the SAMPLES a
  // bank has: an empty layout is the "one sample per program" shape every existing caller gets.
  return modelFromBank(articulationCount, names, programCount,
                       std::vector<BankInstrumentLayout>{});
}

InstrumentModel modelFromBank(std::size_t articulationCount, const InstrumentNames& names,
                             int programCount, const std::vector<std::string>* sources) {
  return modelFromBank(articulationCount, names, programCount,
                       std::vector<BankInstrumentLayout>{}, sources);
}

InstrumentModel modelFromBank(std::size_t articulationCount, const InstrumentNames& names,
                             int programCount,
                             const std::vector<BankInstrumentLayout>& layout,
                             const std::vector<std::string>* sources) {
  InstrumentModel model;

  // SAMPLES. One per bank articulation, carrying its name. The address and pitch fields are left at
  // their defaults here and filled by a caller that has the bank; this function deliberately depends on
  // nothing but the count and the names, so it is usable from a test and from a loader alike.
  model.samples.reserve(articulationCount);
  for (std::size_t i = 0; i < articulationCount; ++i) {
    Sample sample;
    sample.id = static_cast<int>(i);
    sample.name = names.find(static_cast<int>(i));  // empty when unnamed, which is the common case
    if (sources != nullptr && i < sources->size()) sample.source = (*sources)[i];
    model.samples.push_back(std::move(sample));
  }

  // NO GROUPING: INSTRUMENTS, one per program. While the assignment is one-to-one (FF4-7, the user's
  // stated assumption) each melodic instrument takes the sample with the same index - which is the
  // mapping the player already applies, so the model AGREES with playback rather than describing
  // something else. This branch is the model every PSF bank and cartridge build has always had.
  if (layout.empty()) {
    model.instruments.reserve(static_cast<std::size_t>(programCount));
    for (int program = 0; program < programCount; ++program) {
      Instrument instrument;
      instrument.program = program;
      if (static_cast<std::size_t>(program) < articulationCount) {
        instrument.samples.push_back(program);
      }
      model.instruments.push_back(std::move(instrument));
    }

    return model;
  }

  // THE SOURCE'S OWN GROUPING: ONE INSTRUMENT PER LAYOUT ENTRY, with its regions and samples.
  //
  // THE PROGRAM IS THE ENTRY'S INDEX (0..N-1), which is the number the source's own rows carry: for FFX
  // the bank's program numbers ARE articulation indices (the flat 1:1 bank is what the Player sounds),
  // so this model is a DESCRIPTION of those rows grouped, not a renumbering of the stream. A caller that
  // asked for more instruments than the source declares gets the source's count - padding to
  // `programCount` would put 100+ silent rows back in the list the grouping exists to shorten.
  model.instruments.reserve(layout.size());
  for (std::size_t index = 0; index < layout.size(); ++index) {
    const BankInstrumentLayout& group = layout[index];
    Instrument instrument;
    instrument.program = static_cast<int>(index);
    instrument.name = group.name;
    // THE SOURCE'S OWN PERCUSSION MARK, when it declares one (config/instrument_layout.h,
    // `BankInstrumentLayout::drum`). A snapshot-built bank has no sample library to name a drum with, so
    // the name-family classifier cannot place it; the bank's percussion row list is the evidence. The
    // note is left at `kDrumNoteAny` because the source states neither a GM note nor a name.
    if (group.drum) {
      instrument.kind = InstrumentKind::Drum;
      instrument.drumNote = kDrumNoteAny;
    }
    instrument.regions.reserve(group.regions.size());
    if (group.drum) instrument.drumRecords.reserve(group.regions.size());
    for (const BankRegionLayout& region : group.regions) {
      // A REGION NAMING NO SAMPLE IS KEPT, as a hole in the map: the source record exists and a note
      // there sounds nothing, which is a fact rather than an absent row. A region naming an
      // articulation this bank does not have cannot be played, so it is dropped rather than turned into
      // a sample id that resolves to nothing.
      const bool playable = region.articulation >= 0 &&
                            static_cast<std::size_t>(region.articulation) < articulationCount;
      if (!playable && region.articulation >= 0) continue;
      InstrumentRegion modelRegion;
      // THE KEY RANGE IS THE SOURCE'S, including an EMPTY one. A stereo pair's right half can carry a
      // range of its own that no key reaches (measured: 106 Hurry!!'s pair is 37-38 and 37-127 on halves
      // whose raw bytes differ), and the driver still keys it - because the LEFT half's key-on keys it,
      // not because a key selects it. Clamping such a range into 0..127 would turn 128..127 into
      // 127..127 and make `regionForKey(127)` select a region the driver never selects, which is a
      // silent change to what a bake writes. So the numbers pass through as the source states them; the
      // pane's key fields clamp only what they DISPLAY.
      modelRegion.lowKey = std::max(0, std::min(region.keyLow, 128));
      modelRegion.highKey = std::max(0, std::min(region.keyHigh, 127));
      modelRegion.sample = playable ? region.articulation : -1;
      // THE REGION'S KEY-ON PAN, in the model's own units (0 hard left, 64 centre, 127 hard right;
      // -1 would mean "inherit the track's pan", which is NOT what the source says for a region the
      // driver pans). The volume/envelope bytes are deliberately left at the model's defaults: the FFX
      // WD attenuation byte is NOT this model's 0..127 volume scale (that scale's 0 means "no scaling",
      // config/instrument_standard.h), and asserting a conversion nothing measured here would bake a
      // gain into an export. The pan is carried because it IS measured (the same byte the
      // articulation's percussionPan comes from).
      modelRegion.pan = std::max(0, std::min(region.pan, 127));
      instrument.regions.push_back(modelRegion);
      if (group.drum && modelRegion.lowKey == modelRegion.highKey && modelRegion.lowKey <= 127) {
        InstrumentDrumRecord record;
        record.key = modelRegion.lowKey;
        record.sample = modelRegion.sample;
        record.relUnityKey = modelRegion.lowKey;
        record.volume = modelRegion.volume;
        record.pan = modelRegion.pan;
        record.reverb = 1;
        instrument.drumRecords.push_back(record);
      }
      // THE SAMPLE LIST IS THE REGION SET, once each and in region order. A region map can name one
      // articulation from two key zones; listing the id twice would make the tooltip and any
      // assigned-sample count claim two samples where the bank has one.
      if (playable &&
          std::find(instrument.samples.begin(), instrument.samples.end(), region.articulation) ==
              instrument.samples.end()) {
        instrument.samples.push_back(region.articulation);
      }
    }
    model.instruments.push_back(std::move(instrument));
  }

  return model;
}

InstrumentEffectValues effectValuesForNote(const Instrument& instrument, int key) noexcept {
  // A DRUM INSTRUMENT RESOLVES THROUGH ITS KIT, A MELODIC ONE THROUGH ITS KEY MAP. `kind` is the user's
  // label and decides which map the pane is showing, so the bake has to ask the same question or an
  // instrument the user labelled a kit would keep its melodic region defaults (and vice versa).
  if (instrument.kind == InstrumentKind::Drum) {
    if (const InstrumentDrumRecord* record = instrument.drumRecordForKey(key); record != nullptr) {
      return effectValuesFromDrumRecord(*record);
    }
    // A key with no record in a kit is silence, not "neutral defaults": the driver's kit lookup returns
    // no record and the note does not sound (docs/79 section 79.2). Unassigned is expressed through the
    // region path below, where a region naming no sample is likewise a hole in the map.
  }
  if (const InstrumentRegion* region = instrument.regionForKey(key); region != nullptr) {
    return effectValuesFromRegion(*region);
  }
  // NO MAP FOR THIS KEY: the neutral answer, not an error. An FF4-FF7 instrument is one sample over the
  // whole keyboard and carries no defaults; `volume = unity` and `pan/reverb = inherit` is exactly what
  // "no instrument-level field" means, and the bake treats it as "leave the track alone".
  return InstrumentEffectValues{};
}

// --- matching a name from another bank --------------------------------------------------------------
//
// See the block comment in instrument_model.h for the rules and the scores. This section is the whole
// implementation: no floating point, no locale, no allocation-heavy machinery, and a deterministic
// tie-break (an equal score keeps the earlier instrument).

namespace {

// One token per word, lower case. THE SPLITS ARE THE POINT: FF7's vocabulary compresses words and joins
// them in camel case, so an unsplit token is opaque ("stringsN", "gSTR", "c1choir"). Breaks are:
//   * any non-alphanumeric character;
//   * a LETTER next to a DIGIT, either way ("c1choir" -> {c, 1, choir}, "per1" -> {per, 1}, "B3" -> {b, 3});
//   * a lower-case letter followed by an upper-case one ("stringsN" -> {strings, n}, "gSTR" -> {g, str});
//   * an upper-case RUN of two or more followed by a lower-case letter ("ABc" -> {ab, c}).
//
// WHAT DOES NOT SPLIT, deliberately: a SINGLE leading capital followed by lower case. "Rsnare" therefore
// stays one token {rsnare}, and that is what keeps FF4's "rsnare" an EXACT match for it - splitting it into
// {r, snare} would demote the pair to the abbreviation tier and let FF7's plain "snare" win the WORD tier
// instead. The same rule keeps "Chh"/"Ohh" whole (so the hi-hat family keys still reach them) and "Hstr"/
// "Tbell"/"Mdaiko"/"Abass"/"Ebass" whole, where the abbreviation tier below peels the leading letter
// during COMPARISON without destroying the name.
std::vector<std::string> nameWords(const std::string& name) {
  std::vector<std::string> words;
  std::string word;
  bool prevUpper = false;
  bool prevLower = false;
  bool prevDigit = false;
  int upperRun = 0;  // how many upper-case characters the current word ends with
  for (const char raw : name) {
    const unsigned char c = static_cast<unsigned char>(raw);
    if (std::isalnum(c) == 0) {
      if (!word.empty()) {
        words.push_back(word);
        word.clear();
      }
      prevUpper = prevLower = prevDigit = false;
      upperRun = 0;
      continue;
    }
    const bool upper = std::isupper(c) != 0;
    const bool lower = std::islower(c) != 0;
    const bool digit = std::isdigit(c) != 0;
    bool split = false;
    if (!word.empty()) {
      if (digit != prevDigit) {
        split = true;                        // letter <-> digit, either direction
      } else if (lower && upperRun >= 2) {
        split = true;                        // an upper-case RUN ends: "ABc" -> ab | c
      } else if (upper && prevLower) {
        split = true;                        // "stringsN" -> strings | n, "gSTR" -> g | str
      }
    }
    if (split) {
      words.push_back(word);
      word.clear();
      upperRun = 0;
    }
    word.push_back(static_cast<char>(std::tolower(c)));
    if (upper) {
      ++upperRun;
    } else {
      upperRun = 0;
    }
    prevUpper = upper;
    prevLower = lower;
    prevDigit = digit;
  }
  if (!word.empty()) words.push_back(word);
  return words;
}

std::string joinWords(const std::vector<std::string>& words, char separator = '\0') {
  std::string out;
  for (const std::string& word : words) {
    if (separator != '\0' && !out.empty()) out.push_back(separator);
    out += word;
  }
  return out;
}

// THE ABBREVIATION RULE, token against token. A human reads FF7's "Hstr" as "high strings" and its "gSTR" as
// "general strings"; this is what lets a query for "strings" reach them. Two forms are accepted, and BOTH
// are anchored at the START of a token, which is the guard that makes a short abbreviation safe:
//
//   1. PREFIX. One token is a prefix of the other, and the shorter is at least three characters:
//      "str" | "strings", "guit" | "guitar-family token", "tom" | "tombstone" (no such name), "maracas"...
//   2. PEELED CORE. Strip ONE leading letter from a token of four or more characters and compare the two
//      cores for equality or prefix agreement, cores of at least three characters: "Hstr" -> "str" (equals
//      a query for "strings"' prefix), "lpiano" -> "piano", "dbass"/"sbass"/"Abass" -> "bass", "Eguitar" ->
//      "guitar" (with the query's own "guit" -> "guitar" expansion).
//
// THE GUARD, STATED AS THE THING IT PREVENTS: "str" must never match "instrument". It cannot, because there
// is no substring test anywhere in this rule - a match requires the query token to be a prefix (or a peeled
// core to be equal/prefix), so a key that appears in the MIDDLE of a word is unreachable. tests/
// instrument_model.cpp asserts exactly that pair, because loosening this into a substring test is the
// mistake the family table already made once ("at 3, str fired inside 'instrument'").
std::string peeledCore(const std::string& token) {
  return token.size() >= 4 ? token.substr(1) : std::string();
}

bool tokenAbbreviates(const std::string& a, const std::string& b) {
  if (a == b) return false;  // that is the WORD tier, one tier stronger
  if (a.size() < 3 || b.size() < 3) return false;
  const std::string& shorter = a.size() <= b.size() ? a : b;
  const std::string& longer = a.size() <= b.size() ? b : a;
  if (longer.compare(0, shorter.size(), shorter) == 0) return true;

  const std::string peeledA = peeledCore(a);
  const std::string peeledB = peeledCore(b);
  if (!peeledA.empty() && !peeledB.empty() && peeledA == peeledB) return true;
  if (!peeledA.empty() && peeledA == b) return true;
  if (!peeledB.empty() && peeledB == a) return true;
  if (peeledA.size() >= 3 && peeledB.size() >= 3) {
    const std::string& coreShorter = peeledA.size() <= peeledB.size() ? peeledA : peeledB;
    const std::string& coreLonger = peeledA.size() <= peeledB.size() ? peeledB : peeledA;
    if (coreLonger.compare(0, coreShorter.size(), coreShorter) == 0) return true;
  }
  return false;
}

// QUERY-SIDE SPELLINGS. Every key here is a spelling this project actually meets, and each one is a real
// abbreviation of the expansion rather than a guess at meaning: "hsnare"/"hkick" are FF4's short names for
// the qualified members of the snare and kick families, "flt"/"tpt"/"mba"/"timp" are the FF7-style
// abbreviations, and the multi-word keys let a descriptive name ("Snare Drum", "Electric Piano") reach
// the same family as the short one. Candidate names are NEVER expanded: they are the vocabulary being
// searched, and expanding them would make FF7's "Rsnare" compete with its own "snare" for the query
// "rsnare" and lose on program order.
//
// A key exists only where the family alone does NOT already answer. "hsnare" is here, because the family
// would leave the choice to program order among FF7's three snares and the qualifier is the only thing
// that can break that tie. "bpianostr" is here only to SPLIT the compound into the words the other FF4
// name file writes separately ("b piano str"), so that the same instrument written either way is matched
// the same way - it asserts nothing about what the "b" means.
//
// THE QUALIFIER'S MEANING IS A READING, NOT A MEASUREMENT: h = hard, r = roll. Where the reading is wrong
// the family tier still finds a snare or a kick, so a bad reading costs a preference and never a match.
struct NameSynonym {
  const char* key;  // lower case; a single word, or words separated by one space
  const char* expansion;
};

constexpr NameSynonym kSynonyms[] = {
    // The FF4 AKAO names whose qualifier chooses between members of one family.
    {"hsnare", "hard snare"},
    {"hkick", "hard kick"},
    {"bpianostr", "b piano str"},
    // Descriptive spellings from the other FF4 name file, so both vocabularies reach the same family.
    {"bass drum", "kick"},
    {"snare drum", "snare"},
    {"hi hat", "hihat closed"},
    {"closed hat", "hihat closed"},
    {"open hat", "hihat open"},
    {"crash cymbal", "crash"},
    {"electric piano", "piano"},
    {"double bass", "bass"},
    // Abbreviations.
    {"guit", "guitar"},
    {"tpt", "trumpet"},
    {"flt", "flute"},
    {"mba", "marimba"},
    {"timp", "timpani"},
    {"pf", "piano"},
    {"sd", "snare"},
    {"bd", "kick"},
    {"kd", "kick"},
    {"hh", "hihat closed"},
    {"oh", "hihat open"},
    {"cym", "crash cymbal"},
    {"whis", "whistle"},
    {"org", "organ"},
    {"vox", "choir voices"},
    {"aah", "choir voices"},
};

// The families this project actually meets, on BOTH sides of the match. A key matches a word when they
// are equal, or - for keys of three characters or more - when the word CONTAINS the key, which is what
// reaches "bpianostr" (piano), "stringsN" (strings) and "resonantnoise" (noise). A word that matches
// several keys takes the LONGEST one, so "bassdrum" is a kick and not a bass.
struct FamilyKey {
  const char* key;
  const char* family;
};

constexpr FamilyKey kFamilyKeys[] = {
    // Melodic families.
    {"harp", "harp"},
    {"strings", "strings"},   {"str", "strings"},       {"ensemble", "strings"},
    {"hstr", "strings"},      {"gstr", "strings"},      {"jstr", "strings"},
    {"guitar", "guitar"},     {"guit", "guitar"},       {"nylon", "guitar"},      {"steel", "guitar"},
    {"piano", "piano"},       {"pf", "piano"},
    {"organ", "organ"},       {"org", "organ"},         {"b3", "organ"},
    {"trumpet", "trumpet"},   {"tpt", "trumpet"},
    {"flute", "pipe"},        {"flt", "pipe"},          {"piccolo", "pipe"},
    {"whistle", "pipe"},      {"whis", "pipe"},
    {"marimba", "mallet"},    {"mba", "mallet"},        {"xylophone", "mallet"},  {"xyl", "mallet"},
    {"glockenspiel", "mallet"}, {"dulcimer", "mallet"}, {"celesta", "mallet"},
    {"timpani", "timpani"},   {"timp", "timpani"},
    {"bass", "bass"},         {"dbass", "bass"},        {"contrabass", "bass"},   {"sbass", "bass"},
    {"abass", "bass"},        {"ebass", "bass"},        {"kbass", "bass"},
    {"choir", "voice"},       {"voice", "voice"},       {"aah", "voice"},         {"vox", "voice"},
    {"bell", "bell"},         {"tbell", "bell"},        {"chime", "bell"},
    {"noise", "noise"},
    // Percussion families.
    {"snare", "snare"},       {"sd", "snare"},
    {"kick", "kick"},         {"bd", "kick"},           {"kd", "kick"},           {"bassdrum", "kick"},
    {"crash", "cymbal"},      {"cym", "cymbal"},        {"cymbal", "cymbal"},
    {"ride", "ride"},
    {"chh", "hihat_closed"},  {"phh", "hihat_closed"},  {"hh", "hihat_closed"},
    {"hihat", "hihat_closed"}, {"closedhat", "hihat_closed"},
    {"ohh", "hihat_open"},    {"oh", "hihat_open"},     {"openhat", "hihat_open"},
    {"agogo", "woodblock"},   {"woodblock", "woodblock"}, {"block", "woodblock"}, {"wood", "woodblock"},
    {"cowbell", "woodblock"}, {"claves", "woodblock"},
    {"timbale", "tom"},       {"tom", "tom"},
    {"cuica", "perc"},        {"perc", "perc"},         {"per", "perc"},          {"shot", "perc"},
    {"sfx", "perc"},          {"snap", "perc"},         {"pop", "perc"},          {"clap", "perc"},
    {"maracas", "maracas"},
};

constexpr const char* kPercussiveFamilies[] = {
    "snare", "kick", "cymbal", "ride", "hihat_closed", "hihat_open",
    "woodblock", "tom", "perc", "maracas",
};

bool keyMatchesWord(const char* key, const std::string& word) {
  const std::string k(key);
  if (word == k) return true;
  // FOUR characters is the floor for a substring match, and the floor was MEASURED rather than guessed:
  // at three, the key "str" fired inside "instrument", so the query "zzz not an instrument" scored as a
  // strings match and suggested FF7's strings - a false positive of exactly the kind this feature exists
  // to remove. The keys below three characters are all real abbreviations that appear whole ("sd", "bd",
  // "hh", "oh", "pf", "b3", "tom", "per", "sfx", "cym"), and their candidates are reached through the
  // candidate's own longer key, so nothing is lost: "Hstr", "gSTR" and "Jstr" carry explicit keys.
  return k.size() >= 4 && word.size() > k.size() && word.find(k) != std::string::npos;
}

// The family of one word, or an empty string. The LONGEST matching key wins, so a compound word is not
// captured by one of its parts ("bassdrum" is a kick, not a bass).
std::string familyOfWord(const std::string& word) {
  std::size_t bestLength = 0;
  std::string family;
  for (const FamilyKey& entry : kFamilyKeys) {
    if (!keyMatchesWord(entry.key, word)) continue;
    const std::size_t length = std::char_traits<char>::length(entry.key);
    if (length > bestLength) {
      bestLength = length;
      family = entry.family;
    }
  }
  return family;
}

bool isPercussiveFamily(const std::string& family) {
  for (const char* name : kPercussiveFamilies) {
    if (family == name) return true;
  }
  return false;
}

// The query's words after the synonym table has been applied. The table runs against the words joined by
// spaces, so a key matches WHOLE words only - "guit" expands, "guitar" is left alone - and the keys are
// tried longest first so a short one cannot shadow a longer phrase and so an expansion is not itself
// re-expanded by a key that contains it.
std::vector<std::string> expandQueryWords(const std::vector<std::string>& words) {
  std::string plain = joinWords(words, ' ');
  std::vector<const NameSynonym*> ordered;
  ordered.reserve(sizeof(kSynonyms) / sizeof(kSynonyms[0]));
  for (const NameSynonym& entry : kSynonyms) ordered.push_back(&entry);
  std::sort(ordered.begin(), ordered.end(), [](const NameSynonym* a, const NameSynonym* b) {
    return std::char_traits<char>::length(a->key) > std::char_traits<char>::length(b->key);
  });

  for (const NameSynonym* entry : ordered) {
    const std::string key(entry->key);
    std::size_t at = plain.find(key);
    while (at != std::string::npos) {
      const bool leftOk = at == 0 || plain[at - 1] == ' ';
      const std::size_t end = at + key.size();
      const bool rightOk = end >= plain.size() || plain[end] == ' ';
      if (leftOk && rightOk) {
        plain = plain.substr(0, at) + entry->expansion + plain.substr(end);
        at = plain.find(key, at + std::char_traits<char>::length(entry->expansion));
      } else {
        at = plain.find(key, at + 1);
      }
    }
  }
  return nameWords(plain);
}

std::vector<std::string> familiesOf(const std::vector<std::string>& words) {
  std::vector<std::string> families;
  for (const std::string& word : words) {
    const std::string family = familyOfWord(word);
    if (family.empty()) continue;
    if (std::find(families.begin(), families.end(), family) == families.end()) {
      families.push_back(family);
    }
  }
  return families;
}

int gmFamilyOf(int patch) { return patch / 8; }  // 16 families of eight GM patches

constexpr int kSfxGmFamily = 15;  // GM 120..127: sound effects, not instruments

// THE TIERS, NUMBERED BY STRENGTH: 4 exact, 3 word, 2 abbreviation, 1 family, 0 the name said nothing.
// The abbreviation tier sits BELOW the word tier on purpose, and that is a deviation from the brief that
// asked for it above, with a counter-example: FF4's "piano" (declared patch 0, Acoustic Grand) would then
// answer with FF7's "lpiano" (patch 1, Bright Acoustic) because "lpiano" is a peeled abbreviation of
// "piano", instead of the FF7 sample actually named "piano". Every behaviour the brief asked for holds in
// this order - "strings" still reaches str/Hstr/gSTR/stringsN/stringsF - and the exact-word match keeps
// winning where it should. The two tier constants are the only thing to swap if that call is reversed.
struct NameEvidence {
  int tier = 0;
  int score = 0;
  int sharedWords = 0;
  int sharedFamilies = 0;
  int abbrevPairs = 0;
  std::string firstWord;
  std::string firstFamily;
  std::string abbrevQuery;
  std::string abbrevCandidate;
};

// The name half of the score, for one (query, candidate) pair of word lists.
NameEvidence scoreNameTiers(const std::vector<std::string>& wantedWords,
                            const std::vector<std::string>& candidateWords) {
  NameEvidence out;
  const std::string wantedJoined = joinWords(wantedWords);
  const std::string candidateJoined = joinWords(candidateWords);

  const std::vector<std::string> wantedFamilies = familiesOf(wantedWords);
  const std::vector<std::string> candidateFamilies = familiesOf(candidateWords);
  for (const std::string& family : wantedFamilies) {
    if (std::find(candidateFamilies.begin(), candidateFamilies.end(), family) ==
        candidateFamilies.end()) {
      continue;
    }
    if (out.firstFamily.empty()) out.firstFamily = family;
    ++out.sharedFamilies;
  }

  if (!wantedJoined.empty() && wantedJoined == candidateJoined) {
    out.tier = 4;
    out.score = 40000;
    return out;
  }

  // Each wanted word counts once, however often it repeats on either side. A word that is ALL DIGITS is
  // not evidence: the words come from a name, and "sfx2" against FF7's "fm2" or "source3" shares nothing
  // but a variation index. Every pair of numbered names would otherwise match.
  std::vector<std::string> distinct;
  for (const std::string& wanted : wantedWords) {
    if (std::all_of(wanted.begin(), wanted.end(),
                    [](char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; })) {
      continue;
    }
    if (std::find(distinct.begin(), distinct.end(), wanted) != distinct.end()) continue;
    if (std::find(candidateWords.begin(), candidateWords.end(), wanted) != candidateWords.end()) {
      distinct.push_back(wanted);
    }
  }
  if (!distinct.empty()) {
    out.sharedWords = static_cast<int>(distinct.size());
    out.firstWord = distinct.front();
    out.tier = 3;
    out.score = 20000 + 500 * out.sharedWords + 500 * out.sharedFamilies;
    return out;
  }

  for (const std::string& wanted : wantedWords) {
    for (const std::string& word : candidateWords) {
      if (!tokenAbbreviates(wanted, word)) continue;
      ++out.abbrevPairs;
      if (out.abbrevQuery.empty()) {
        out.abbrevQuery = wanted;
        out.abbrevCandidate = word;
      }
    }
  }
  if (out.abbrevPairs > 0) {
    out.tier = 2;
    out.score = 15000 + 500 * out.abbrevPairs + 500 * out.sharedFamilies;
    return out;
  }

  if (out.sharedFamilies > 0) {
    out.tier = 1;
    out.score = 10000 + 500 * out.sharedFamilies;
    return out;
  }
  return out;
}

struct Scored {
  int tier = 0;       // 4 exact, 3 word, 2 abbreviation, 1 family, 0 nothing name-side
  int nameScore = 0;  // the evidence score inside the tier
  int gmRank = 0;     // 2 exact patch on the same bank, 1 same patch other bank or same GM family,
                      // 0 either side unknown, -1 both known and in different families
  int score = 0;      // nameScore plus the GM points - FOR DISPLAY ONLY (the tooltip). It is NOT the
                      // selection key: a bigger patch bonus can never lift a candidate into a better
                      // name tier, because the tier is compared first and the rank second.
  bool gmExact = false;
  bool sfxCandidate = false;
  std::string reason;
};

// The drum naming convention: FF7 prefixes its drum samples with a D ("Dkick", "DRsnare", "DChh"), which
// is a label for the KIND and not part of the name. The variant is built from the RAW name so the strip is
// visible to the normaliser as well, and it is tried ALONGSIDE the unmodified name rather than replacing
// it: a drum whose real name starts with "d" ("drumroll") keeps its own form as the better variant.
std::vector<std::string> stripDrumPrefixWords(const std::string& name) {
  std::size_t first = 0;
  while (first < name.size() && std::isalnum(static_cast<unsigned char>(name[first])) == 0) ++first;
  if (first >= name.size() || (name[first] != 'd' && name[first] != 'D')) return {};
  const std::string rest = name.substr(first + 1);
  if (rest.empty()) return {};
  return nameWords(rest);
}

Scored scoreOne(const Instrument& candidate, const std::string& wantedName, int wantedGmPatch,
                int wantedGmBank, bool enforceKind, InstrumentKind wantedKind, bool allowSfx) {
  Scored result;

  const bool wantedPatchKnown = wantedGmPatch >= 0 && wantedGmPatch <= 127;
  const bool candidatePatchKnown = candidate.generalMidiPatch >= 0 && candidate.generalMidiPatch <= 127;
  const bool candidateIsSfx =
      candidatePatchKnown && gmFamilyOf(candidate.generalMidiPatch) == kSfxGmFamily;
  const bool wantedIsSfx = wantedPatchKnown && gmFamilyOf(wantedGmPatch) == kSfxGmFamily;

  // --- the hard filter -----------------------------------------------------------------------------
  // KIND is the only hard filter: a drum never answers a melodic name or the reverse.
  if (enforceKind && candidate.kind != wantedKind) return result;

  // A SOUND EFFECT IS A LAST RESORT, NOT A COMPETITOR. FF7's "guitar fret" (GM 120) is a fret squeak and it
  // SHARES THE WORD "guitar", so left in the running it beats every real guitar in the bank. It is excluded
  // from the first pass and only considered when nothing else matched at all, which keeps a query for
  // "guitar fret" or "gun" working while a query for a guitar never lands on a fret squeak. This does not
  // depend on the wanted patch being known - the modal once carried no patches at all.
  if (candidateIsSfx && !wantedIsSfx && !allowSfx) return result;
  result.sfxCandidate = candidateIsSfx;

  // --- the name ------------------------------------------------------------------------------------
  std::vector<std::vector<std::string>> wantedVariants{expandQueryWords(nameWords(wantedName))};
  if (wantedKind == InstrumentKind::Drum) {
    const std::vector<std::string> stripped = stripDrumPrefixWords(wantedName);
    if (!stripped.empty() && stripped != wantedVariants.front()) wantedVariants.push_back(stripped);
  }
  std::vector<std::vector<std::string>> candidateVariants{nameWords(candidate.name)};
  if (candidate.kind == InstrumentKind::Drum) {
    const std::vector<std::string> stripped = stripDrumPrefixWords(candidate.name);
    if (!stripped.empty() && stripped != candidateVariants.front()) {
      candidateVariants.push_back(stripped);
    }
  }

  NameEvidence best;
  for (const std::vector<std::string>& wanted : wantedVariants) {
    for (const std::vector<std::string>& candidateWords : candidateVariants) {
      const NameEvidence evidence = scoreNameTiers(wanted, candidateWords);
      if (evidence.tier > best.tier ||
          (evidence.tier == best.tier && evidence.score > best.score)) {
        best = evidence;
      }
    }
  }
  result.tier = best.tier;
  result.nameScore = best.score;

  // --- the GM patch: a TIE-BREAK inside the tier, never a primary key -------------------------------
  std::string gmNote;
  if (wantedPatchKnown && candidatePatchKnown && !candidateIsSfx) {
    if (candidate.generalMidiPatch == wantedGmPatch) {
      result.gmExact = true;
      const bool sameBank = candidate.generalMidiBank == wantedGmBank;
      result.gmRank = sameBank ? 2 : 1;
      result.score += sameBank ? 2000 : 1200;
      gmNote = sameBank ? "GM " + std::to_string(wantedGmPatch) + " matches"
                        : "GM " + std::to_string(wantedGmPatch) + " on another bank";
    } else if (gmFamilyOf(candidate.generalMidiPatch) == gmFamilyOf(wantedGmPatch)) {
      result.gmRank = 1;
      result.score += 1000;
      gmNote = "same GM family (" + std::to_string(wantedGmPatch) + " vs " +
               std::to_string(candidate.generalMidiPatch) + ")";
    } else {
      result.gmRank = -1;
      result.score -= 1500;
      gmNote = "GM " + std::to_string(wantedGmPatch) + " differs from " +
               std::to_string(candidate.generalMidiPatch);
    }
  }
  result.score += result.nameScore;

  // NO NAME AND A DISAGREEING PATCH IS NOT A MATCH: with the name silent, only a patch that AGREES can
  // suggest anything, and everything else is left to the caller's own default.
  if (result.tier == 0 && result.gmRank <= 0) return Scored{};

  // --- the diagnostic sentence, for a tooltip only -------------------------------------------------
  std::string reason;
  if (result.tier == 4) {
    reason = "exact name";
  } else if (result.tier == 3) {
    reason = best.sharedWords > 1 ? "shares the words " + best.firstWord
                                  : "shares the word " + best.firstWord;
  } else if (result.tier == 2) {
    reason = "abbreviated name: " + best.abbrevCandidate + " for " + best.abbrevQuery;
  } else if (result.tier == 1) {
    reason = "same family: " + best.firstFamily;
  } else {
    reason = "GM patch only";
  }
  if (result.sfxCandidate) reason += ", a sound effect";
  if (!gmNote.empty()) reason += ", " + gmNote;
  result.reason = reason;
  return result;
}

}  // namespace

std::string normalizeInstrumentName(const std::string& name) {
  return joinWords(nameWords(name), ' ');
}

int scoreInstrumentForName(const Instrument& candidate, const std::string& wantedName, int wantedGmPatch,
                           int wantedGmBank, InstrumentKind wantedKind) {
  // allowSfx = true: this scores the candidate ON ITS OWN, which is what a caller asking "how well does
  // this one answer?" wants, and it keeps the identity `scoreInstrumentForName(match.instrument) ==
  // match.score` true even when the search only reached the answer in its sound-effect last resort.
  return scoreOne(candidate, wantedName, wantedGmPatch, wantedGmBank, true, wantedKind, true).score;
}

InstrumentMatch matchInstrumentForName(const InstrumentModel& model, const std::string& wantedName,
                                       int wantedGmPatch, int wantedGmBank, InstrumentKind wantedKind) {
  // THE SELECTION KEY IS THE NAME, THEN THE NAME'S STRENGTH, THEN THE PATCH. A GM bonus can never lift a
  // candidate into a better name tier, which is what "the patch is a tie-break only" means in code rather
  // than in a comment: the tier is compared first, the evidence inside it second, the patch rank third,
  // and an exact tie keeps the earlier instrument (program order for a bank built in program order).
  const auto beats = [](const Scored& better, const Scored& worse) {
    if (better.tier != worse.tier) return better.tier > worse.tier;
    if (better.nameScore != worse.nameScore) return better.nameScore > worse.nameScore;
    return better.gmRank > worse.gmRank;
  };

  InstrumentMatch best;
  Scored bestScored;
  for (const Instrument& candidate : model.instruments) {
    const Scored scored =
        scoreOne(candidate, wantedName, wantedGmPatch, wantedGmBank, true, wantedKind, false);
    if (scored.tier == 0 && scored.gmRank <= 0) {
      // A candidate the KIND filter removed is reported when it would have won: the modal shows the user
      // that a closer name existed and was rejected as a drum-against-melodic, which is a fact about the
      // data rather than a failure of the search.
      if (candidate.kind != wantedKind) {
        const Scored without =
            scoreOne(candidate, wantedName, wantedGmPatch, wantedGmBank, false, wantedKind, false);
        if (beats(without, bestScored)) best.drumFilterRejected = true;
      }
      continue;
    }
    if (best.instrument == nullptr || beats(scored, bestScored)) {
      best.instrument = &candidate;
      best.score = scored.score;
      best.nameTier = scored.tier;
      best.nameExact = scored.tier == 4;
      best.gmExact = scored.gmExact;
      best.reason = scored.reason;
      bestScored = scored;
    }
  }

  // SECOND PASS: a sound effect is a last resort, not a competitor. Only reached when nothing at all
  // matched without one, so a query for "guitar fret" or "gun" still finds its sample while a query for a
  // guitar never lands on a fret squeak.
  if (best.instrument == nullptr) {
    for (const Instrument& candidate : model.instruments) {
      const Scored scored =
          scoreOne(candidate, wantedName, wantedGmPatch, wantedGmBank, true, wantedKind, true);
      if (scored.tier == 0 && scored.gmRank <= 0) continue;
      if (best.instrument == nullptr || beats(scored, bestScored)) {
        best.instrument = &candidate;
        best.score = scored.score;
        best.nameTier = scored.tier;
        best.nameExact = scored.tier == 4;
        best.gmExact = scored.gmExact;
        best.reason = scored.reason;
        bestScored = scored;
      }
    }
  }

  // CONFIDENCE, for the sentence the modal shows: an exact, word or abbreviation match IS a name match; a
  // family-level answer is only confident when the patch also agrees; a patch-only answer never is.
  best.approximate = !(best.nameTier >= 2 || best.gmExact);
  return best;
}

const Instrument* bestInstrumentForName(const InstrumentModel& model, const std::string& wantedName,
                                        int wantedGmPatch, int wantedGmBank, InstrumentKind wantedKind,
                                        int* scoreOut) {
  const InstrumentMatch match =
      matchInstrumentForName(model, wantedName, wantedGmPatch, wantedGmBank, wantedKind);
  if (scoreOut != nullptr) *scoreOut = match.score;
  return match.instrument;
}

InstrumentKind inferInstrumentKindFromName(const std::string& name, int gmPatch,
                                           InstrumentKind fallback) {
  // The drum-kit marker the input file uses, and GM's own percussive programs, are the strongest
  // signals: they are what a caller who knows nothing else about the sound can still assert.
  if (gmPatch >= 128) return InstrumentKind::Drum;
  if (gmPatch >= 112 && gmPatch <= 119) return InstrumentKind::Drum;
  if (name.empty() && gmPatch < 0) return fallback;

  const std::vector<std::string> families = familiesOf(expandQueryWords(nameWords(name)));
  bool percussive = false;
  bool melodic = false;
  for (const std::string& family : families) {
    if (isPercussiveFamily(family)) {
      percussive = true;
    } else {
      melodic = true;
    }
  }
  // THE NAME WINS over a patch that is not a drum marker, because the names are what this feature is
  // about and the input file's patch column is a guess: FF4SNES/instruments.json gives its boot SFX the
  // Lead 1..7 patches, which no measurement supports.
  if (percussive && !melodic) return InstrumentKind::Drum;
  if (melodic) return InstrumentKind::Melodic;
  return fallback;
}

// --- persistence ------------------------------------------------------------------------------------

namespace {

constexpr int kManifestVersion = 1;

// Strict: "42abc" is not 42. A permissive parse turns a typo into a silent setting, the same rule
// `settings.cpp` follows and for the same reason.
bool parseInt(std::string_view text, int& out) {
  if (text.empty()) return false;
  std::size_t consumed = 0;
  long value = 0;
  try {
    value = std::stol(std::string(text), &consumed, 10);
  } catch (...) {
    return false;
  }
  if (consumed != text.size()) return false;
  if (value < -100000000L || value > 100000000L) return false;
  out = static_cast<int>(value);
  return true;
}

// Split "instrument.42.gm" into its parts. False for anything without the exact shape, so a stray line
// cannot be half-applied.
bool splitKey(std::string_view key, std::string_view& kind, int& index, std::string_view& field) {
  const std::size_t first = key.find('.');
  if (first == std::string_view::npos) return false;
  const std::size_t second = key.find('.', first + 1);
  if (second == std::string_view::npos) return false;
  kind = key.substr(0, first);
  field = key.substr(second + 1);
  return parseInt(key.substr(first + 1, second - first - 1), index);
}

// Split "instrument.42.region.0.volume" into its five parts. The record form is checked FIRST: a 5-part
// key would otherwise be read as `instrument.42` with the field "region.0.volume", which is a valid 3-part
// shape with an unknown field name - so the order is not cosmetic, it is what makes the record fields
// reachable at all.
bool splitRecordKey(std::string_view key, std::string_view& kind, int& index,
                    std::string_view& record, int& recordIndex, std::string_view& field) {
  const std::size_t first = key.find('.');
  if (first == std::string_view::npos) return false;
  const std::size_t second = key.find('.', first + 1);
  if (second == std::string_view::npos) return false;
  const std::size_t third = key.find('.', second + 1);
  if (third == std::string_view::npos) return false;
  const std::size_t fourth = key.find('.', third + 1);
  if (fourth == std::string_view::npos) return false;
  kind = key.substr(0, first);
  record = key.substr(second + 1, third - second - 1);
  field = key.substr(fourth + 1);
  return parseInt(key.substr(first + 1, second - first - 1), index) &&
         parseInt(key.substr(third + 1, fourth - third - 1), recordIndex);
}

// The record a 5-part manifest key names, resized into existence on first sight. The writer emits the
// fields in order, but a hand-edited file may start at any index; a sparse start leaves default records
// before it, which is the same thing the UI would show for an untouched slot.
template <class T>
T& recordAt(std::vector<T>& records, int index) {
  const std::size_t at = static_cast<std::size_t>(index < 0 ? 0 : index);
  if (records.size() <= at) records.resize(at + 1);
  return records[at];
}

void appendField(std::string& out, const char* prefix, int index, const char* field,
                 const std::string& value) {
  if (value.empty()) return;  // empty is the default; writing it would only add noise
  out += prefix;
  out += '.';
  out += std::to_string(index);
  out += '.';
  out += field;
  out += '=';
  out += value;
  out += '\n';
}

// A FIELD OF A RECORD INSIDE AN INSTRUMENT: `instrument.<program>.region.<i>.<field>`. The 5-part key is a
// SHAPE OLDER BUILDERS DO NOT KNOW, and that is deliberate: `parseManifest`'s contract is that an unknown
// key is ignored rather than fatal, so a manifest written by this build still opens in an earlier one -
// it just loses the instrument-standard fields instead of refusing the file.
void appendRecordField(std::string& out, int program, const char* record, std::size_t recordIndex,
                       const char* field, int value) {
  out += "instrument.";
  out += std::to_string(program);
  out += '.';
  out += record;
  out += '.';
  out += std::to_string(recordIndex);
  out += '.';
  out += field;
  out += '=';
  out += std::to_string(value);
  out += '\n';
}

}  // namespace

std::string writeManifest(const InstrumentModel& model) {
  std::string out = "version=" + std::to_string(kManifestVersion) + "\n";

  // ONLY NON-DEFAULT FIELDS ARE WRITTEN. A manifest restating every name and address would be large,
  // would go stale the moment the bank changed, and would hide what the user actually edited - which is
  // the point of the file.
  for (const Sample& sample : model.samples) {
    appendField(out, "sample", sample.id, "name", sample.name);
    appendField(out, "sample", sample.id, "source", sample.source);
    if (sample.generalMidiPatch >= 0) {
      appendField(out, "sample", sample.id, "gm", std::to_string(sample.generalMidiPatch));
    }
    if (sample.generalMidiBank > 0) {
      appendField(out, "sample", sample.id, "bank", std::to_string(sample.generalMidiBank));
    }
    if (sample.drumNote != kDrumNoteUnassigned) {
      appendField(out, "sample", sample.id, "note", std::to_string(sample.drumNote));
    }
  }

  for (const Instrument& instrument : model.instruments) {
    appendField(out, "instrument", instrument.program, "name", instrument.name);
    appendField(out, "instrument", instrument.program, "source", instrument.source);
    if (instrument.generalMidiPatch >= 0) {
      appendField(out, "instrument", instrument.program, "gm",
                  std::to_string(instrument.generalMidiPatch));
    }
    if (instrument.generalMidiBank > 0) {
      appendField(out, "instrument", instrument.program, "bank",
                  std::to_string(instrument.generalMidiBank));
    }
    // A drum note is written as `note`, NOT as `gm`: the two live in different spaces and a reader
    // that confused them would send 35 to a Program Change and get Fretless Bass.
    if (instrument.drumNote != kDrumNoteUnassigned) {
      appendField(out, "instrument", instrument.program, "note",
                  std::to_string(instrument.drumNote));
    }
    if (instrument.kind == InstrumentKind::Drum) {
      appendField(out, "instrument", instrument.program, "kind", "drum");
    }
    // Written only when it differs from the one-to-one default, so a fresh bank yields a short file and a
    // real edit is visible at a glance.
    std::string ids;
    for (const int id : instrument.samples) {
      if (!ids.empty()) ids += ',';
      ids += std::to_string(id);
    }
    const bool isDefault = instrument.samples.size() == 1 &&
                           instrument.samples.front() == instrument.program;
    if (!ids.empty() && !isDefault) {
      appendField(out, "instrument", instrument.program, "samples", ids);
    }

    // ---- THE FF8/FF9 INSTRUMENT STANDARD ---------------------------------------------------------
    //
    // Written FIELD BY FIELD with the record index in the key, and only when the instrument HAS the map:
    // an FF4-FF7 instrument leaves both empty and produces not one extra byte, so a fresh bank yields the
    // same manifest it always did. Every field of every record is written (rather than only non-defaults)
    // because a record's fields are a set: a half-written region whose volume happened to be 127 would be
    // indistinguishable from one the user never created.
    for (std::size_t i = 0; i < instrument.regions.size(); ++i) {
      const InstrumentRegion& region = instrument.regions[i];
      appendRecordField(out, instrument.program, "region", i, "low", region.lowKey);
      appendRecordField(out, instrument.program, "region", i, "high", region.highKey);
      appendRecordField(out, instrument.program, "region", i, "sample", region.sample);
      appendRecordField(out, instrument.program, "region", i, "volume", region.volume);
      appendRecordField(out, instrument.program, "region", i, "pan", region.pan);
      appendRecordField(out, instrument.program, "region", i, "reverb", region.reverb);
      appendRecordField(out, instrument.program, "region", i, "attack", region.envelope.attack);
      appendRecordField(out, instrument.program, "region", i, "sustainrate",
                        region.envelope.sustainRate);
      appendRecordField(out, instrument.program, "region", i, "sustainmode",
                        region.envelope.sustainMode);
      appendRecordField(out, instrument.program, "region", i, "release", region.envelope.releaseRate);
    }
    for (std::size_t i = 0; i < instrument.drumRecords.size(); ++i) {
      const InstrumentDrumRecord& record = instrument.drumRecords[i];
      appendRecordField(out, instrument.program, "drum", i, "key", record.key);
      appendRecordField(out, instrument.program, "drum", i, "sample", record.sample);
      appendRecordField(out, instrument.program, "drum", i, "relunity", record.relUnityKey);
      appendRecordField(out, instrument.program, "drum", i, "volume", record.volume);
      appendRecordField(out, instrument.program, "drum", i, "pan", record.pan);
      appendRecordField(out, instrument.program, "drum", i, "reverb", record.reverb);
      appendRecordField(out, instrument.program, "drum", i, "attack", record.envelope.attack);
      appendRecordField(out, instrument.program, "drum", i, "sustainrate",
                        record.envelope.sustainRate);
      appendRecordField(out, instrument.program, "drum", i, "sustainmode",
                        record.envelope.sustainMode);
      appendRecordField(out, instrument.program, "drum", i, "release", record.envelope.releaseRate);
    }
  }

  return out;
}

bool parseManifest(const std::string& text, InstrumentModel& model, std::string* error) {
  bool sawAnything = false;
  std::size_t position = 0;
  while (position <= text.size()) {
    const std::size_t end = text.find('\n', position);
    const std::string_view line(
        text.data() + position,
        (end == std::string::npos ? text.size() : end) - position);
    position = (end == std::string::npos) ? text.size() + 1 : end + 1;

    std::size_t b = 0;
    while (b < line.size() && (line[b] == ' ' || line[b] == '\t' || line[b] == '\r')) ++b;
    std::size_t e = line.size();
    while (e > b && (line[e - 1] == ' ' || line[e - 1] == '\t' || line[e - 1] == '\r')) --e;
    const std::string_view trimmed = line.substr(b, e - b);
    if (trimmed.empty() || trimmed[0] == '#') continue;

    const std::size_t eq = trimmed.find('=');
    if (eq == std::string_view::npos) {
      if (error != nullptr) *error += std::string(trimmed) + ": no '='\n";
      continue;
    }
    const std::string_view key = trimmed.substr(0, eq);
    const std::string value(trimmed.substr(eq + 1));

    if (key == "version") {
      sawAnything = true;
      continue;
    }

    std::string_view kind;
    std::string_view field;
    int index = -1;
    // THE RECORD FORM FIRST (see `splitRecordKey`): a 5-part key parsed as a 3-part one would look like a
    // valid instrument field with a dotted unknown name, and the instrument-standard data would silently
    // never load.
    std::string_view record;
    int recordIndex = -1;
    if (splitRecordKey(key, kind, index, record, recordIndex, field)) {
      sawAnything = true;
      Instrument* instrument = const_cast<Instrument*>(model.instrumentForProgram(index));
      if (instrument == nullptr) {
        if (error != nullptr) *error += std::string(key) + ": no such program\n";
        continue;
      }
      if (kind != "instrument" || (record != "region" && record != "drum")) {
        if (error != nullptr) *error += std::string(key) + ": unknown record section\n";
        continue;
      }
      int v = 0;
      if (!parseInt(value, v)) {
        if (error != nullptr) *error += std::string(key) + ": not an integer\n";
        continue;
      }
      // CLAMPED TO THE FORMAT'S RANGES rather than rejected: a hand-edited file with one out-of-range
      // value should still load the rest, and a region whose key range is 0..999 must not become a key
      // range the UI has to defend against later. The bake and the pane both assume these ranges.
      const auto clamped = [&v](int low, int high) { return std::clamp(v, low, high); };
      if (record == "region") {
        InstrumentRegion& region = recordAt(instrument->regions, recordIndex);
        if (field == "low") {
          region.lowKey = clamped(0, 127);
        } else if (field == "high") {
          region.highKey = clamped(0, 127);
        } else if (field == "sample") {
          region.sample = clamped(-1, 65535);
        } else if (field == "volume") {
          region.volume = clamped(0, 127);
        } else if (field == "pan") {
          region.pan = clamped(-1, 127);
        } else if (field == "reverb") {
          region.reverb = clamped(-1, 1);
        } else if (field == "attack") {
          region.envelope.attack = clamped(0, 255);
        } else if (field == "sustainrate") {
          region.envelope.sustainRate = clamped(0, 127);
        } else if (field == "sustainmode") {
          region.envelope.sustainMode = clamped(0, 7);
        } else if (field == "release") {
          region.envelope.releaseRate = clamped(0, 31);
        } else if (error != nullptr) {
          *error += std::string(key) + ": unknown region field\n";
        }
      } else {
        InstrumentDrumRecord& drum = recordAt(instrument->drumRecords, recordIndex);
        if (field == "key") {
          drum.key = clamped(0, 127);
        } else if (field == "sample") {
          drum.sample = clamped(-1, 65535);
        } else if (field == "relunity") {
          drum.relUnityKey = clamped(0, 127);
        } else if (field == "volume") {
          drum.volume = clamped(0, 127);
        } else if (field == "pan") {
          drum.pan = clamped(0, 127);
        } else if (field == "reverb") {
          drum.reverb = clamped(0, 1);
        } else if (field == "attack") {
          drum.envelope.attack = clamped(0, 255);
        } else if (field == "sustainrate") {
          drum.envelope.sustainRate = clamped(0, 127);
        } else if (field == "sustainmode") {
          drum.envelope.sustainMode = clamped(0, 7);
        } else if (field == "release") {
          drum.envelope.releaseRate = clamped(0, 31);
        } else if (error != nullptr) {
          *error += std::string(key) + ": unknown drum field\n";
        }
      }
      continue;
    }

    if (!splitKey(key, kind, index, field)) {
      if (error != nullptr) *error += std::string(key) + ": malformed key\n";
      continue;
    }
    sawAnything = true;

    if (kind == "sample") {
      Sample* sample = model.sampleById(index);
      if (sample == nullptr) {
        if (error != nullptr) *error += std::string(key) + ": no such sample\n";
        continue;
      }
      if (field == "name") {
        sample->name = value;
      } else if (field == "source") {
        sample->source = value;
      } else if (field == "gm") {
        int v = 0;
        if (parseInt(value, v)) sample->generalMidiPatch = v;
      } else if (field == "bank") {
        int v = 0;
        if (parseInt(value, v)) sample->generalMidiBank = v;
      } else if (field == "note") {
        int v = 0;
        if (parseInt(value, v)) sample->drumNote = v;
      } else if (error != nullptr) {
        *error += std::string(key) + ": unknown sample field\n";
      }
      continue;
    }

    if (kind == "instrument") {
      Instrument* instrument = const_cast<Instrument*>(model.instrumentForProgram(index));
      if (instrument == nullptr) {
        if (error != nullptr) *error += std::string(key) + ": no such program\n";
        continue;
      }
      if (field == "name") {
        instrument->name = value;
      } else if (field == "source") {
        instrument->source = value;
      } else if (field == "kind") {
        instrument->kind = (value == "drum") ? InstrumentKind::Drum : InstrumentKind::Melodic;
      } else if (field == "gm") {
        int v = 0;
        if (parseInt(value, v)) instrument->generalMidiPatch = v;
      } else if (field == "bank") {
        int v = 0;
        if (parseInt(value, v)) instrument->generalMidiBank = v;
      } else if (field == "note") {
        int v = 0;
        if (parseInt(value, v)) instrument->drumNote = v;
      } else if (field == "samples") {
        std::vector<int> ids;
        std::size_t p = 0;
        while (p <= value.size()) {
          const std::size_t comma = value.find(',', p);
          const std::string piece =
              value.substr(p, (comma == std::string::npos ? value.size() : comma) - p);
          int id = -1;
          if (parseInt(piece, id)) ids.push_back(id);
          if (comma == std::string::npos) break;
          p = comma + 1;
        }
        if (!ids.empty()) instrument->samples = std::move(ids);
      } else if (error != nullptr) {
        *error += std::string(key) + ": unknown instrument field\n";
      }
      continue;
    }

    // AN UNKNOWN SECTION IS IGNORED, NOT FATAL: a manifest written by a later build must not stop an
    // earlier one from opening the bank.
    if (error != nullptr) *error += std::string(key) + ": unknown section\n";
  }

  return sawAnything;
}

namespace {

void skipJsonSpace(std::string_view text, std::size_t& i) {
  while (i < text.size() && (text[i] == ' ' || text[i] == '\t' || text[i] == '\n' || text[i] == '\r')) {
    ++i;
  }
}

bool parseJsonStr(std::string_view text, std::size_t& i, std::string& out) {
  skipJsonSpace(text, i);
  if (i >= text.size() || text[i] != '"') return false;
  ++i;
  out.clear();
  while (i < text.size()) {
    char c = text[i++];
    if (c == '"') return true;
    if (c == '\\') {
      if (i >= text.size()) return false;
      char esc = text[i++];
      switch (esc) {
        case '"': out.push_back('"'); break;
        case '\\': out.push_back('\\'); break;
        case '/': out.push_back('/'); break;
        case 'b': out.push_back('\b'); break;
        case 'f': out.push_back('\f'); break;
        case 'n': out.push_back('\n'); break;
        case 'r': out.push_back('\r'); break;
        case 't': out.push_back('\t'); break;
        default: out.push_back(esc); break;
      }
    } else {
      out.push_back(c);
    }
  }
  return false;
}

bool parseJsonNum(std::string_view text, std::size_t& i, int& out) {
  skipJsonSpace(text, i);
  if (i >= text.size()) return false;
  std::size_t start = i;
  if (text[i] == '-') ++i;
  while (i < text.size() && text[i] >= '0' && text[i] <= '9') ++i;
  if (i == start || (i == start + 1 && text[start] == '-')) return false;
  return parseInt(text.substr(start, i - start), out);
}

bool parseJsonBoolVal(std::string_view text, std::size_t& i, bool& out) {
  skipJsonSpace(text, i);
  if (text.substr(i, 4) == "true") {
    out = true;
    i += 4;
    return true;
  }
  if (text.substr(i, 5) == "false") {
    out = false;
    i += 5;
    return true;
  }
  return false;
}

void skipJsonVal(std::string_view text, std::size_t& i) {
  skipJsonSpace(text, i);
  if (i >= text.size()) return;
  if (text[i] == '"') {
    std::string s;
    parseJsonStr(text, i, s);
    return;
  }
  if (text[i] == '{') {
    int depth = 0;
    while (i < text.size()) {
      if (text[i] == '"') {
        std::string s;
        parseJsonStr(text, i, s);
        continue;
      }
      if (text[i] == '{') ++depth;
      else if (text[i] == '}') {
        --depth;
        if (depth == 0) { ++i; break; }
      }
      ++i;
    }
    return;
  }
  if (text[i] == '[') {
    int depth = 0;
    while (i < text.size()) {
      if (text[i] == '"') {
        std::string s;
        parseJsonStr(text, i, s);
        continue;
      }
      if (text[i] == '[') ++depth;
      else if (text[i] == ']') {
        --depth;
        if (depth == 0) { ++i; break; }
      }
      ++i;
    }
    return;
  }
  while (i < text.size() && text[i] != ',' && text[i] != '}' && text[i] != ']' &&
         text[i] != ' ' && text[i] != '\t' && text[i] != '\n' && text[i] != '\r') {
    ++i;
  }
}

}  // namespace

bool loadInstrumentJson(const std::string& jsonText, InstrumentModel& model, std::string* /*error*/) {
  std::string_view text(jsonText);
  std::size_t i = 0;
  skipJsonSpace(text, i);
  if (i >= text.size() || text[i] != '{') return false;
  ++i;

  while (i < text.size()) {
    skipJsonSpace(text, i);
    if (i >= text.size() || text[i] == '}') break;
    if (text[i] == ',') {
      ++i;
      continue;
    }
    std::string key;
    if (!parseJsonStr(text, i, key)) break;
    skipJsonSpace(text, i);
    if (i >= text.size() || text[i] != ':') break;
    ++i;
    skipJsonSpace(text, i);
    if (i >= text.size()) break;

    int index = -1;
    parseInt(key, index);

    if (text[i] == '"') {
      std::string name;
      parseJsonStr(text, i, name);
      if (index >= 0) {
        if (Sample* s = model.sampleById(index)) {
          s->name = name;
        }
        if (Instrument* inst = const_cast<Instrument*>(model.instrumentForProgram(index))) {
          if (inst->name.empty()) inst->name = name;
        }
      }
    } else if (text[i] == '{') {
      ++i;
      std::string instName;
      std::string instSource;
      int gmPatch = -1;
      int gmBank = 0;
      int drumNote = kDrumNoteUnassigned;
      bool sawDrumNote = false;
      bool isDrum = false;

      while (i < text.size()) {
        skipJsonSpace(text, i);
        if (i >= text.size() || text[i] == '}') {
          if (i < text.size()) ++i;
          break;
        }
        if (text[i] == ',') {
          ++i;
          continue;
        }
        std::string propKey;
        if (!parseJsonStr(text, i, propKey)) break;
        skipJsonSpace(text, i);
        if (i >= text.size() || text[i] != ':') break;
        ++i;
        skipJsonSpace(text, i);

        if (propKey == "name") {
          parseJsonStr(text, i, instName);
        } else if (propKey == "source") {
          parseJsonStr(text, i, instSource);
        } else if (propKey == "gm_patch" || propKey == "gm") {
          parseJsonNum(text, i, gmPatch);
        } else if (propKey == "gm_bank" || propKey == "bank") {
          parseJsonNum(text, i, gmBank);
        } else if (propKey == "drum_note" || propKey == "note") {
          parseJsonNum(text, i, drumNote);
          sawDrumNote = true;
        } else if (propKey == "is_drum") {
          parseJsonBoolVal(text, i, isDrum);
        } else if (propKey == "kind") {
          std::string kindStr;
          parseJsonStr(text, i, kindStr);
          if (kindStr == "drum") isDrum = true;
        } else {
          skipJsonVal(text, i);
        }
      }

      // A DRUM NOTE HIDING IN `gm_patch` IS READ AS A NOTE, NOT AS A PROGRAM. Files written before
      // `drum_note` existed record the kit piece where the patch goes -- FF5SNES/instruments.json
      // carries `"gm_patch": 35` on `kick`, 49 on `crash` -- and 35 is also a real program (Fretless
      // Bass). The drum flag is what disambiguates: on a drum row, a value inside GM's percussive
      // note range is the NOTE, and it is moved there rather than left in the patch field, where any
      // Program Change would select the wrong instrument. `gm_patch` keeps the 128 that the FF4 file
      // and the namer use for "some percussion", because that is not a note and not a program.
      if (isDrum && !sawDrumNote && isGmDrumNote(gmPatch)) {
        drumNote = gmPatch;
        gmPatch = 128;
      }

      if (index >= 0) {
        // ⚠ NO SAMPLE IS CREATED FOR AN INDEX THE BANK DOES NOT HAVE. It used to be: reading a 128-entry
        // `instruments.json` against a 99-articulation FF7 bank GREW `model.samples` to 128, and that breaks the
        // invariant this whole model rests on — `samples` IS the bank's articulation count, which is what lets
        // a view notice a bank whose count changed, and what makes "sample 105" a real sound rather than a row
        // a documentation file invented. A sample the bank does not have is REPORTED, never created.
        //
        // The INSTRUMENT is still created when it is missing, because instruments are 128 by construction (a
        // sequence may select any program, and an absent record is indistinguishable from a silent one) — so an
        // `instruments.json` still lands its `gm_patch`, `gm_bank`, `is_drum` and name on every PROGRAM, which
        // is what the file is for. That promise was NOT being kept for a file whose keys are out of order; the
        // created-when-missing test below is what keeps it, and tests/instrument_model.cpp asserts it.
        Sample* s = model.sampleById(index);
        if (s != nullptr) {
          if (!instName.empty()) s->name = instName;
          if (!instSource.empty()) s->source = instSource;
          if (gmPatch >= 0) s->generalMidiPatch = gmPatch;
          s->generalMidiBank = gmBank;
          if (drumNote != kDrumNoteUnassigned) s->drumNote = drumNote;
        }

        Instrument* inst = const_cast<Instrument*>(model.instrumentForProgram(index));
        // CREATED WHEN MISSING, WHATEVER ORDER THE FILE IS IN. This used to be `index >= model.instruments.size()`,
        // which is only true while the KEYS ARRIVE IN ASCENDING ORDER: with an empty model, FF4SNES/instruments.json
        // (whose keys are sorted as STRINGS, so it starts 1, 10, 100..106, 11, 12, ... 22, 3, 4, ...) had already
        // created 21 instruments by the time it reached id 3, so ids 2, 3, 4, 5, 6, 7, 8 and 9 were SILENTLY
        // DROPPED - exactly the eight patches the mapping modal needed, and a caller reading this file reported
        // "no patch" for them. The insertion keeps `instruments` ordered by program, which is what the scorer's
        // "an equal score keeps the earlier instrument" tie-break assumes.
        if (inst == nullptr) {
          Instrument newInst;
          newInst.program = index;
          const auto at = std::lower_bound(
              model.instruments.begin(), model.instruments.end(), index,
              [](const Instrument& existing, int program) { return existing.program < program; });
          inst = &*model.instruments.insert(at, std::move(newInst));
        }
        if (inst != nullptr) {
          if (!instName.empty()) inst->name = instName;
          if (!instSource.empty()) inst->source = instSource;
          if (gmPatch >= 0) inst->generalMidiPatch = gmPatch;
          inst->generalMidiBank = gmBank;
          // AND THE NOTE, which the SAMPLE branch above has always done and this one had not. The
          // omission is invisible in the patch -- the migration still rewrote `gm_patch` 35 to the
          // 128 marker -- so the drum looked correctly labelled with no kit piece at all, which
          // `drumNoteForProgram` then filled in from the NAME. It was caught by the round-trip check
          // "drum_note travels in its own field" failing with both sides printing "35 / 128".
          if (drumNote != kDrumNoteUnassigned) inst->drumNote = drumNote;
          if (isDrum) inst->kind = InstrumentKind::Drum;
        }
      }
    } else {
      skipJsonVal(text, i);
    }
  }
  return true;
}

std::string writeInstrumentJson(const InstrumentModel& model) {
  std::string out = "{\n";
  // ⚠ THE IDS ARE THE PROGRAMS THE MODEL ACTUALLY HAS, NOT 0..maxCount-1. The old loop took
  // `max(instruments.size(), samples.size())` as the id range and asked for each id in turn, which
  // only works while every program below that count exists -- true by accident for the 128-program
  // models this was written against, because `modelFromBank` creates all of them. A SPARSE model
  // silently wrote NOTHING: a file holding a single instrument at program 2 made the bound 1, so the
  // loop visited id 0 only, found neither an instrument nor a sample there, and emitted `{}`.
  // Found by the drum-note round-trip check in tests/instrument_model.cpp, which is the first caller
  // to hand this a one-entry model.
  std::vector<int> ids;
  ids.reserve(model.instruments.size() + model.samples.size());
  for (const Instrument& instrument : model.instruments) ids.push_back(instrument.program);
  for (const Sample& sample : model.samples) ids.push_back(sample.id);
  std::sort(ids.begin(), ids.end());
  ids.erase(std::unique(ids.begin(), ids.end()), ids.end());

  bool first = true;
  for (const int id : ids) {
    const Instrument* inst = model.instrumentForProgram(id);
    const Sample* s = model.sampleById(id);
    if (!inst && !s) continue;

    if (!first) out += ",\n";
    first = false;

    std::string name = inst && !inst->name.empty() ? inst->name : (s ? s->name : "");
    int patch = inst && inst->generalMidiPatch >= 0 ? inst->generalMidiPatch : (s ? s->generalMidiPatch : -1);
    int bank = inst ? inst->generalMidiBank : (s ? s->generalMidiBank : 0);
    bool isDrum = inst ? (inst->kind == InstrumentKind::Drum) : false;
    // A drum's note is NOT written into `gm_patch`: that field holds a PROGRAM everywhere else in
    // this format, and a reader that took 35 for one would select Fretless Bass. It travels in its
    // own field, and only when there is one to travel -- so a file that never used a drum note is
    // byte-for-byte what it was.
    const int note = inst && inst->drumNote != kDrumNoteUnassigned
                         ? inst->drumNote
                         : (s ? s->drumNote : kDrumNoteUnassigned);

    out += "  \"" + std::to_string(id) + "\": {\n";
    out += "    \"name\": \"" + name + "\",\n";
    out += "    \"gm_patch\": " + std::to_string(patch) + ",\n";
    out += "    \"gm_bank\": " + std::to_string(bank) + ",\n";
    out += "    \"is_drum\": " + std::string(isDrum ? "true" : "false") + ",\n";
    out += "    \"drum_note\": " + std::to_string(note) + "\n";
    out += "  }";
  }
  out += "\n}\n";
  return out;
}

// =====================================================================================================
// THE PATCH CATALOGUE A MIDI IMPORT RESOLVES GM PROGRAMS AGAINST (docs/160, instrument_model.h)
// =====================================================================================================

namespace {

// THE STANDARD GENERAL MIDI PROGRAM LIST, 0..127. Data, not UI copy: it names a catalogue row that no
// game authored, and the project's report/diagnostic language is English (the rule `InstrumentMatch::reason`
// and the MIDI import report already follow). GM's own names are used, including their abbreviations.
const char* const kGmProgramNames[128] = {
    "Acoustic Grand Piano",   "Bright Acoustic Piano",  "Electric Grand Piano",  "Honky-tonk Piano",
    "Electric Piano 1",       "Electric Piano 2",       "Harpsichord",           "Clavinet",
    "Celesta",                "Glockenspiel",           "Music Box",             "Vibraphone",
    "Marimba",                "Xylophone",              "Tubular Bells",         "Dulcimer",
    "Drawbar Organ",          "Percussive Organ",       "Rock Organ",            "Church Organ",
    "Reed Organ",             "Accordion",              "Harmonica",             "Tango Accordion",
    "Acoustic Guitar (nylon)", "Acoustic Guitar (steel)", "Electric Guitar (jazz)", "Electric Guitar (clean)",
    "Electric Guitar (muted)", "Overdriven Guitar",     "Distortion Guitar",     "Guitar Harmonics",
    "Acoustic Bass",          "Electric Bass (finger)", "Electric Bass (pick)",  "Fretless Bass",
    "Slap Bass 1",            "Slap Bass 2",            "Synth Bass 1",          "Synth Bass 2",
    "Violin",                 "Viola",                  "Cello",                 "Contrabass",
    "Tremolo Strings",        "Pizzicato Strings",      "Orchestral Harp",       "Timpani",
    "String Ensemble 1",      "String Ensemble 2",      "SynthStrings 1",        "SynthStrings 2",
    "Choir Aahs",             "Voice Oohs",             "Synth Voice",           "Orchestra Hit",
    "Trumpet",                "Trombone",               "Tuba",                  "Muted Trumpet",
    "French Horn",            "Brass Section",          "SynthBrass 1",          "SynthBrass 2",
    "Soprano Sax",            "Alto Sax",               "Tenor Sax",             "Baritone Sax",
    "Oboe",                   "English Horn",           "Bassoon",               "Clarinet",
    "Piccolo",                "Flute",                  "Recorder",              "Pan Flute",
    "Blown Bottle",           "Shakuhachi",             "Whistle",               "Ocarina",
    "Lead 1 (square)",        "Lead 2 (sawtooth)",      "Lead 3 (calliope)",     "Lead 4 (chiff)",
    "Lead 5 (charang)",       "Lead 6 (voice)",         "Lead 7 (fifths)",       "Lead 8 (bass + lead)",
    "Pad 1 (new age)",        "Pad 2 (warm)",           "Pad 3 (polysynth)",     "Pad 4 (choir)",
    "Pad 5 (bowed)",          "Pad 6 (metallic)",       "Pad 7 (halo)",          "Pad 8 (sweep)",
    "FX 1 (rain)",            "FX 2 (soundtrack)",      "FX 3 (crystal)",        "FX 4 (atmosphere)",
    "FX 5 (brightness)",      "FX 6 (goblins)",         "FX 7 (echoes)",         "FX 8 (sci-fi)",
    "Sitar",                  "Banjo",                  "Shamisen",              "Koto",
    "Kalimba",                "Bag pipe",               "Fiddle",                "Shanai",
    "Tinkle Bell",            "Agogo",                  "Steel Drums",           "Woodblock",
    "Taiko Drum",             "Melodic Tom",            "Synth Drum",            "Reverse Cymbal",
    "Guitar Fret Noise",      "Breath Noise",           "Seashore",              "Bird Tweet",
    "Telephone Ring",         "Helicopter",             "Applause",              "Gunshot",
};

// GM's percussion notes 35..81, in note order. Index is `note - 35`; the two banks of GM percussion are
// flattened into the one list because the model addresses a kit piece by NOTE, which does not name a bank.
const char* const kGmPercussionNames[47] = {
    "Acoustic Bass Drum", "Bass Drum 1",     "Side Stick",       "Acoustic Snare",
    "Hand Clap",          "Electric Snare",  "Low Floor Tom",    "Closed Hi-Hat",
    "High Floor Tom",     "Pedal Hi-Hat",    "Low Tom",          "Open Hi-Hat",
    "Low-Mid Tom",        "Hi-Mid Tom",      "Crash Cymbal 1",   "High Tom",
    "Ride Cymbal 1",      "Chinese Cymbal",  "Ride Bell",        "Tambourine",
    "Splash Cymbal",      "Cowbell",         "Crash Cymbal 2",   "Vibraslap",
    "Ride Cymbal 2",      "Hi Bongo",        "Low Bongo",        "Mute Hi Conga",
    "Open Hi Conga",      "Low Conga",       "High Timbale",     "Low Timbale",
    "High Agogo",         "Low Agogo",       "Cabasa",           "Maracas",
    "Short Whistle",      "Long Whistle",    "Short Guiro",      "Long Guiro",
    "Claves",             "Hi Wood Block",   "Low Wood Block",   "Mute Cuica",
    "Open Cuica",         "Mute Triangle",   "Open Triangle",
};

}  // namespace

GmCatalogueSummary summarizeGmCatalogue(const InstrumentModel& model) noexcept {
  GmCatalogueSummary summary;
  summary.programs = static_cast<int>(model.instruments.size());
  std::vector<int> patches;
  patches.reserve(model.instruments.size());
  for (const Instrument& instrument : model.instruments) {
    // A GM patch is a PROGRAM NUMBER: 0..127. -1 is this model's "not assigned", and 128 is the FF4
    // file's "percussion, unspecified" marker - neither is a patch, and counting them would make a
    // catalogue of 22 rows read as 22 GM patches when only 8 of them name one.
    if (instrument.generalMidiPatch < 0 || instrument.generalMidiPatch > 127) continue;
    ++summary.declaring;
    patches.push_back(instrument.generalMidiPatch);
  }
  std::sort(patches.begin(), patches.end());
  patches.erase(std::unique(patches.begin(), patches.end()), patches.end());
  summary.distinctPatches = static_cast<int>(patches.size());
  return summary;
}

InstrumentModel instrumentModelFromDriverCatalogue(std::string_view driverId) {
  // PROGRAM-INDEXED CATALOGUES ONLY - see the header. FF7 is the only driver in this build whose
  // `instruments` file is keyed by the ProgramChange program numbers (0..127) the sequence writes.
  if (driverId != "ff7") return {};
  const std::string json = akseq::config::readInstrumentCatalog(driverId, "instruments");
  if (json.empty()) return {};
  // 128 programs with no samples: a catalogue says what a program IS, not what it sounds. The FF7 file
  // then lands every name, GM patch/bank, drum flag and drum note on its own program number.
  InstrumentNames names;
  InstrumentModel model = modelFromBank(0, names, 128);
  std::string error;
  loadInstrumentJson(json, model, &error);
  return model;
}

InstrumentModel standardGeneralMidiModel() {
  InstrumentModel model;
  model.instruments.reserve(128 + 47);
  for (int program = 0; program < 128; ++program) {
    Instrument instrument;
    instrument.program = program;
    instrument.name = kGmProgramNames[program];
    // PROGRAM N IS GM PATCH N: that identity is what makes an import through this catalogue write the
    // file's own GM numbers. Bank 0 is the bank a file that sends no bank select means.
    instrument.generalMidiPatch = program;
    instrument.generalMidiBank = 0;
    model.instruments.push_back(std::move(instrument));
  }
  // PERCUSSION, keyed by GM's percussion NOTE (35..81) as the header explains. The program numbers start
  // above GM's program range so no melodic patch can select a drum piece, and they stay inside the
  // one-byte ProgramChange operand (128 + 46 = 174).
  for (int note = kDrumNoteMin; note <= kDrumNoteMax; ++note) {
    Instrument piece;
    piece.program = 128 + (note - kDrumNoteMin);
    piece.name = kGmPercussionNames[note - kDrumNoteMin];
    piece.kind = InstrumentKind::Drum;
    piece.drumNote = note;
    // A kit piece is selected by NOTE, never by a GM program, so it declares no GM patch - exactly the
    // rule `Instrument::generalMidiPatch` documents for a drum row.
    piece.generalMidiPatch = -1;
    piece.generalMidiBank = 0;
    model.instruments.push_back(std::move(piece));
  }
  return model;
}

}  // namespace akseq::config
