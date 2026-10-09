#include "akseq/config/instrument_model.h"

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
        // is what the file is for.
        Sample* s = model.sampleById(index);
        if (s != nullptr) {
          if (!instName.empty()) s->name = instName;
          if (!instSource.empty()) s->source = instSource;
          if (gmPatch >= 0) s->generalMidiPatch = gmPatch;
          s->generalMidiBank = gmBank;
        }

        Instrument* inst = const_cast<Instrument*>(model.instrumentForProgram(index));
        if (inst == nullptr && index >= static_cast<int>(model.instruments.size())) {
          Instrument newInst;
          newInst.program = index;
          model.instruments.push_back(std::move(newInst));
          inst = &model.instruments.back();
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
