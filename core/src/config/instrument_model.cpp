#include "akseq/config/instrument_model.h"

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
  InstrumentModel model;

  // SAMPLES. One per bank articulation, carrying its name. The address and pitch fields are left at
  // their defaults here and filled by a caller that has the bank; this function deliberately depends on
  // nothing but the count and the names, so it is usable from a test and from a loader alike.
  model.samples.reserve(articulationCount);
  for (std::size_t i = 0; i < articulationCount; ++i) {
    Sample sample;
    sample.id = static_cast<int>(i);
    sample.name = names.find(static_cast<int>(i));  // empty when unnamed, which is the common case
    model.samples.push_back(std::move(sample));
  }

  // INSTRUMENTS. One per program. While the assignment is one-to-one (FF4-7, the user's stated
  // assumption) each melodic instrument takes the sample with the same index - which is the mapping the
  // player already applies, so the model AGREES with playback rather than describing something else.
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

// --- matching a name from another bank --------------------------------------------------------------
//
// See the block comment in instrument_model.h for the rules and the scores. This section is the whole
// implementation: no floating point, no locale, no allocation-heavy machinery, and a deterministic
// tie-break (an equal score keeps the earlier instrument).

namespace {

// One word per call. Lower case; alphanumeric runs are words; a digit run that follows a word of two or
// more characters starts its own word. Everything else separates. So "per1" is {per, 1} - which is what
// makes the family key "per" reach it - while "B3" stays one word, because there the letter run is a
// single character and splitting would turn a real FF7 name into {b, 3}.
std::vector<std::string> nameWords(const std::string& name) {
  std::vector<std::string> words;
  std::string word;
  bool wordIsDigits = false;
  for (const char raw : name) {
    const unsigned char c = static_cast<unsigned char>(raw);
    if (std::isalnum(c) == 0) {
      if (!word.empty()) {
        words.push_back(word);
        word.clear();
        wordIsDigits = false;
      }
      continue;
    }
    const bool digits = std::isdigit(c) != 0;
    if (!word.empty() && digits != wordIsDigits && !(digits && word.size() == 1)) {
      words.push_back(word);
      word.clear();
    }
    wordIsDigits = digits;
    word.push_back(static_cast<char>(std::tolower(c)));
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

struct Scored {
  int score = 0;
  int tier = 0;  // 3 exact, 2 shared word, 1 shared family, 0 nothing name-side
  bool gmExact = false;
  std::string reason;
};

Scored scoreOne(const Instrument& candidate, const std::string& wantedName, int wantedGmPatch,
                int wantedGmBank, bool enforceKind, InstrumentKind wantedKind) {
  Scored result;

  const bool wantedPatchKnown = wantedGmPatch >= 0 && wantedGmPatch <= 127;
  const bool candidatePatchKnown = candidate.generalMidiPatch >= 0 && candidate.generalMidiPatch <= 127;

  // --- the hard filter -----------------------------------------------------------------------------
  // KIND is the only hard filter. It used to be joined by a hard rejection of GM's sound-effect family
  // (120..127, where FF7 keeps "guitar fret" - a fret squeak, which must not answer a query for a
  // guitar) whenever the wanted patch was known and was not itself an effect. A screenshot of the real
  // modal showed why that was not enough: the call site was passing NO patch at all (see the trap
  // asserted in tests/instrument_model.cpp), so the wanted patch was unknown, the rejection never fired,
  // and "guit" resolved to "guitar fret". The penalty in the GM block below applies whatever the wanted
  // patch is, so a sound effect can only win when nothing else is in the running.
  if (enforceKind && candidate.kind != wantedKind) return result;

  // --- the name ------------------------------------------------------------------------------------
  const std::vector<std::string> wantedWords = expandQueryWords(nameWords(wantedName));
  const std::vector<std::string> candidateWords = nameWords(candidate.name);
  const std::string wantedJoined = joinWords(wantedWords);
  const std::string candidateJoined = joinWords(candidateWords);

  std::string firstWord;
  std::string firstFamily;
  int sharedWords = 0;
  if (!wantedJoined.empty() && wantedJoined == candidateJoined) {
    result.tier = 3;
    result.score = 40000;
  } else {
    // Each wanted word counts once, however often it repeats on either side. A word that is ALL DIGITS
    // is not evidence: the words come from a name, and "sfx2" against FF7's "fm2" or "source3" shares
    // nothing but a variation index. Every pair of numbered names would otherwise match.
    std::vector<std::string> distinct;
    for (const std::string& wanted : wantedWords) {
      if (std::all_of(wanted.begin(), wanted.end(),
                      [](char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; })) {
        continue;
      }
      if (std::find(distinct.begin(), distinct.end(), wanted) != distinct.end()) continue;
      for (const std::string& word : candidateWords) {
        if (wanted == word) {
          distinct.push_back(wanted);
          break;
        }
      }
    }
    if (!distinct.empty()) {
      sharedWords = static_cast<int>(distinct.size());
      firstWord = distinct.front();
      result.tier = 2;
      result.score = 20000 + 500 * sharedWords;
    } else {
      const std::vector<std::string> wantedFamilies = familiesOf(wantedWords);
      const std::vector<std::string> candidateFamilies = familiesOf(candidateWords);
      int shared = 0;
      for (const std::string& family : wantedFamilies) {
        if (std::find(candidateFamilies.begin(), candidateFamilies.end(), family) ==
            candidateFamilies.end()) {
          continue;
        }
        if (firstFamily.empty()) firstFamily = family;
        ++shared;
      }
      if (shared > 0) {
        result.tier = 1;
        result.score = 10000 + 500 * shared;
      }
    }
  }

  // --- the GM patch, inside the tier ---------------------------------------------------------------
  std::string gmNote;
  const bool candidateIsSfx =
      candidatePatchKnown && gmFamilyOf(candidate.generalMidiPatch) == kSfxGmFamily;
  const bool wantedIsSfx = wantedPatchKnown && gmFamilyOf(wantedGmPatch) == kSfxGmFamily;
  if (candidateIsSfx && !wantedIsSfx) {
    // A SOUND EFFECT IS A LAST RESORT, NOT A MATCH. FF7's "guitar fret" (GM 120) is a fret squeak, and it
    // shares the word "guitar" with a query for a guitar, so it wins the WORD tier outright if it is
    // allowed to compete. -10000 puts it below every family-tier candidate (10000) while still letting an
    // EXACT name match (40000) find it: a query for "guitar fret" itself must keep working. The penalty is
    // applied whether or not the wanted patch is known, which is the point - the modal's input side had no
    // patches at all when this was found.
    result.score -= 10000;
    gmNote = "patch " + std::to_string(candidate.generalMidiPatch) + " is a sound effect";
  } else if (wantedPatchKnown && candidatePatchKnown) {
    if (candidate.generalMidiPatch == wantedGmPatch) {
      result.gmExact = true;
      const bool sameBank = candidate.generalMidiBank == wantedGmBank;
      result.score += sameBank ? 2000 : 1200;
      gmNote = sameBank ? "GM " + std::to_string(wantedGmPatch) + " matches"
                        : "GM " + std::to_string(wantedGmPatch) + " on another bank";
    } else if (gmFamilyOf(candidate.generalMidiPatch) == gmFamilyOf(wantedGmPatch)) {
      result.score += 1000;
      gmNote = "same GM family (" + std::to_string(wantedGmPatch) + " vs " +
               std::to_string(candidate.generalMidiPatch) + ")";
    } else {
      result.score -= 1500;
      gmNote = "GM " + std::to_string(wantedGmPatch) + " differs from " +
               std::to_string(candidate.generalMidiPatch);
    }
  }

  // A GM disagreement can never by itself create or keep a match: with no name evidence the score would
  // be negative, and a negative is not a suggestion.
  if (result.score <= 0) return Scored{};

  // --- the diagnostic sentence, for a tooltip only -------------------------------------------------
  std::string reason;
  if (result.tier == 3) {
    reason = "exact name";
  } else if (result.tier == 2) {
    reason = sharedWords > 1 ? "shares the words " + firstWord : "shares the word " + firstWord;
  } else if (result.tier == 1) {
    reason = "same family: " + firstFamily;
  } else {
    reason = "GM patch only";
  }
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
  return scoreOne(candidate, wantedName, wantedGmPatch, wantedGmBank, true, wantedKind).score;
}

InstrumentMatch matchInstrumentForName(const InstrumentModel& model, const std::string& wantedName,
                                       int wantedGmPatch, int wantedGmBank, InstrumentKind wantedKind) {
  InstrumentMatch best;
  for (const Instrument& candidate : model.instruments) {
    const Scored scored =
        scoreOne(candidate, wantedName, wantedGmPatch, wantedGmBank, true, wantedKind);
    if (scored.score > best.score) {
      best.instrument = &candidate;
      best.score = scored.score;
      best.nameTier = scored.tier;
      best.nameExact = scored.tier == 3;
      best.gmExact = scored.gmExact;
      best.reason = scored.reason;
      continue;
    }
    // A candidate the KIND filter removed is reported when it would have won: the modal shows the user
    // that a closer name existed and was rejected as a drum-against-melodic, which is a fact about the
    // data rather than a failure of the search.
    if (candidate.kind != wantedKind) {
      const Scored without =
          scoreOne(candidate, wantedName, wantedGmPatch, wantedGmBank, false, wantedKind);
      if (without.score > best.score) best.drumFilterRejected = true;
    }
  }
  best.approximate = !(best.nameTier >= 2 || (best.nameTier == 1 && best.gmExact));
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
  const std::size_t maxCount = std::max(model.instruments.size(), model.samples.size());
  bool first = true;
  for (std::size_t i = 0; i < maxCount; ++i) {
    const int id = static_cast<int>(i);
    const Instrument* inst = model.instrumentForProgram(id);
    const Sample* s = model.sampleById(id);
    if (!inst && !s) continue;

    if (!first) out += ",\n";
    first = false;

    std::string name = inst && !inst->name.empty() ? inst->name : (s ? s->name : "");
    int patch = inst && inst->generalMidiPatch >= 0 ? inst->generalMidiPatch : (s ? s->generalMidiPatch : -1);
    int bank = inst ? inst->generalMidiBank : (s ? s->generalMidiBank : 0);
    bool isDrum = inst ? (inst->kind == InstrumentKind::Drum) : false;

    out += "  \"" + std::to_string(id) + "\": {\n";
    out += "    \"name\": \"" + name + "\",\n";
    out += "    \"gm_patch\": " + std::to_string(patch) + ",\n";
    out += "    \"gm_bank\": " + std::to_string(bank) + ",\n";
    out += "    \"is_drum\": " + std::string(isDrum ? "true" : "false") + "\n";
    out += "  }";
  }
  out += "\n}\n";
  return out;
}

}  // namespace akseq::config
