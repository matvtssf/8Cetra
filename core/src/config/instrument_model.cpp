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

}  // namespace akseq::config
