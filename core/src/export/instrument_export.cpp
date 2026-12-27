#include "akseq/export/instrument_export.h"

#include "akseq/base/path_text.h"
#include "akseq/config/instrument_standard.h"
#include "akseq/driver/driver_repository.h"
#include "akseq/hub/envelope_matrix.h"
#include "akseq/sf2/sf2_export.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <limits>
#include <locale>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace akseq::exporter {
namespace {

namespace fs = std::filesystem;

fs::path pathFromUtf8(std::string_view text) {
  std::u8string u8;
  u8.reserve(text.size());
  for (const char ch : text) u8.push_back(static_cast<char8_t>(static_cast<unsigned char>(ch)));
  return fs::path(u8);
}

std::string openWriteError(const char* what, const fs::path& path, int err) {
  const std::string reason = err != 0 ? std::generic_category().message(err) : std::string();
  return "Could not create " + std::string(what) + " '" + base::pathText(path) + "'" +
         (reason.empty() ? "." : " (" + reason + ").");
}

std::string hexBytes(const std::uint8_t* data, std::size_t size) {
  static constexpr char kHex[] = "0123456789ABCDEF";
  std::string out;
  out.resize(size * 2);
  for (std::size_t i = 0; i < size; ++i) {
    out[i * 2] = kHex[(data[i] >> 4) & 0x0F];
    out[i * 2 + 1] = kHex[data[i] & 0x0F];
  }
  return out;
}

std::string formatDouble(double value, int precision = 6) {
  if (!std::isfinite(value)) value = 0.0;
  std::ostringstream out;
  out.imbue(std::locale::classic());
  out << std::fixed << std::setprecision(precision) << value;
  std::string text = out.str();
  while (text.size() > 1 && text.back() == '0') text.pop_back();
  if (!text.empty() && text.back() == '.') text.pop_back();
  if (text == "-0") text = "0";
  return text;
}

std::string xmlEscape(const std::string& value) {
  std::string out;
  out.reserve(value.size());
  for (const char c : value) {
    switch (c) {
      case '&': out += "&amp;"; break;
      case '"': out += "&quot;"; break;
      case '<': out += "&lt;"; break;
      case '>': out += "&gt;"; break;
      default: out.push_back(c); break;
    }
  }
  return out;
}

std::string slug(const std::string& value) {
  std::string out;
  bool previousUnderscore = false;
  for (const unsigned char c : value) {
    const bool alpha = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
    const bool digit = c >= '0' && c <= '9';
    if (alpha || digit || c == '-') {
      out.push_back(static_cast<char>(c));
      previousUnderscore = c == '-';
    } else if (!previousUnderscore) {
      out.push_back('_');
      previousUnderscore = true;
    }
  }
  while (!out.empty() && (out.front() == '_' || out.front() == '-')) out.erase(out.begin());
  while (!out.empty() && (out.back() == '_' || out.back() == '-')) out.pop_back();
  if (out.size() > 48) out.resize(48);
  return out.empty() ? std::string("Instrument") : out;
}

std::string formatProgram(int program) {
  std::ostringstream out;
  out << std::setw(3) << std::setfill('0') << program;
  return out.str();
}

std::string formatSlot(int slot) {
  std::ostringstream out;
  out << std::setw(2) << std::setfill('0') << slot;
  return out.str();
}

struct PreparedSample {
  int modelIndex = -1;
  int bankIndex = -1;
  sf2::Sf2PcmSample pcm;
  std::string fileStem;
};

struct PreparedZone {
  int asset = -1;
  int lowKey = 0;
  int highKey = 127;
  int rootKey = 60;
  int coarseTune = 0;
  int fineTune = 0;
  double gain = 1.0;
  int pan = 64;  // -1/inherit has already been resolved to centre
  int echo = 0;
  bool hasEnvelope = false;
  hub::HubAdsrLane envelope;
};

struct PreparedVibrato {
  double rateHz = 0.0;
  double depthCents = 0.0;
  double delaySeconds = 0.0;
  bool present() const noexcept { return rateHz > 0.0 && depthCents > 0.0; }
};

struct PreparedInstrument {
  int modelIndex = 0;
  std::string name;
  InstrumentGmPlacement placement;
  std::vector<PreparedZone> zones;
  PreparedVibrato vibrato;
  std::vector<std::string> notes;
};

struct PreparedBank {
  std::vector<PreparedSample> samples;
  std::map<int, int> sampleByModelIndex;
  std::vector<PreparedInstrument> instruments;
  std::vector<std::string> notes;
  std::string error;
};

bool allZero(const std::array<std::uint8_t, 8>& fields) {
  return std::all_of(fields.begin(), fields.end(), [](std::uint8_t value) { return value == 0; });
}

int bankIndexForSample(const config::InstrumentModel& model, int modelSampleIndex) {
  if (modelSampleIndex < 0 || static_cast<std::size_t>(modelSampleIndex) >= model.samples.size()) {
    return -1;
  }
  const config::Sample& sample = model.samples[static_cast<std::size_t>(modelSampleIndex)];
  return sample.id >= 0 ? sample.id : modelSampleIndex;
}

int addAsset(PreparedBank& prepared, const config::InstrumentModel& model, const play::AkaoBank& bank,
             int modelSampleIndex) {
  const auto found = prepared.sampleByModelIndex.find(modelSampleIndex);
  if (found != prepared.sampleByModelIndex.end()) return found->second;
  if (modelSampleIndex < 0 || static_cast<std::size_t>(modelSampleIndex) >= model.samples.size()) {
    prepared.notes.push_back("sample row " + std::to_string(modelSampleIndex) + " is outside the model");
    return -1;
  }
  const int bankIndex = bankIndexForSample(model, modelSampleIndex);
  if (bankIndex < 0 || static_cast<std::size_t>(bankIndex) >= bank.articulationCount()) {
    prepared.notes.push_back("sample '" +
                             model.samples[static_cast<std::size_t>(modelSampleIndex)].name +
                             "' has no articulation in the loaded bank");
    return -1;
  }

  sf2::Sf2PcmSample decoded;
  if (bankIndex < static_cast<int>(bank.sourcePcm.size()) &&
      !bank.sourcePcm[static_cast<std::size_t>(bankIndex)].pcm.empty()) {
    const auto& source = bank.sourcePcm[static_cast<std::size_t>(bankIndex)];
    decoded.pcm = source.pcm;
    decoded.loopStart = source.loopStart;
    decoded.loopEnd = source.loopEnd == 0 ? static_cast<std::uint32_t>(source.pcm.size()) : source.loopEnd;
    decoded.loopRepeat = source.looped;
    decoded.sampleRate = source.sampleRate > 0 ? static_cast<int>(source.sampleRate) : 44100;
    decoded.unityKey = source.rootKey >= 0 ? source.rootKey : bank.articulations[static_cast<std::size_t>(bankIndex)].unityKey;
    decoded.fineTuneCents = source.tuneCents;
  } else if (!sf2::decodeBankArticulationPcm(bank, static_cast<std::size_t>(bankIndex), &decoded)) {
    prepared.notes.push_back("sample '" +
                             model.samples[static_cast<std::size_t>(modelSampleIndex)].name +
                             "' could not be decoded from the loaded bank");
    return -1;
  }
  if (decoded.pcm.empty()) {
    prepared.notes.push_back("sample '" +
                             model.samples[static_cast<std::size_t>(modelSampleIndex)].name +
                             "' decoded to no PCM frames");
    return -1;
  }
  const std::string modelName = model.samples[static_cast<std::size_t>(modelSampleIndex)].name;
  decoded.name = !modelName.empty() ? modelName : decoded.name;
  decoded.loopStart = std::min(decoded.loopStart, static_cast<std::uint32_t>(decoded.pcm.size()));
  decoded.loopEnd = std::clamp(decoded.loopEnd, decoded.loopStart, static_cast<std::uint32_t>(decoded.pcm.size()));
  decoded.unityKey = std::clamp(decoded.unityKey, 0, 127);
  if (decoded.sampleRate <= 0) decoded.sampleRate = 44100;

  PreparedSample asset;
  asset.modelIndex = modelSampleIndex;
  asset.bankIndex = bankIndex;
  asset.pcm = std::move(decoded);
  asset.fileStem = "sample_" + formatProgram(static_cast<int>(prepared.samples.size())) + "_" +
                   formatProgram(bankIndex) + "_" + slug(asset.pcm.name);
  const int index = static_cast<int>(prepared.samples.size());
  prepared.samples.push_back(std::move(asset));
  prepared.sampleByModelIndex.emplace(modelSampleIndex, index);
  return index;
}

hub::HubAdsrLane zoneEnvelope(const play::AkaoBank& bank, int bankIndex,
                              const config::InstrumentEnvelope* overrideEnvelope) {
  const auto& art = bank.articulations[static_cast<std::size_t>(bankIndex)];
  std::array<std::uint8_t, 8> base = art.adsrFields;
  if (allZero(base)) base = play::fieldsFromRegister(art.adsr);
  const std::array<std::uint8_t, 8> fields =
      overrideEnvelope != nullptr ? config::composeInstrumentEnvelope(base, *overrideEnvelope) : base;
  return hub::hubEnvelopeFromPsxAdsr(fields);
}

int addZone(PreparedBank& prepared, const config::InstrumentModel& model, const play::AkaoBank& bank,
            PreparedInstrument& out, int modelSampleIndex, int lowKey, int highKey, int rootKey,
            int coarseTune, int fineTune, double gain, int pan, int echo,
            const config::InstrumentEnvelope* overrideEnvelope) {
  const int assetIndex = addAsset(prepared, model, bank, modelSampleIndex);
  if (assetIndex < 0) return -1;
  const PreparedSample& asset = prepared.samples[static_cast<std::size_t>(assetIndex)];
  if (bankIndexForSample(model, modelSampleIndex) < 0) return -1;
  const int bankIndex = asset.bankIndex;
  const auto& art = bank.articulations[static_cast<std::size_t>(bankIndex)];

  PreparedZone zone;
  zone.asset = assetIndex;
  zone.lowKey = std::clamp(std::min(lowKey, highKey), 0, 127);
  zone.highKey = std::clamp(std::max(lowKey, highKey), zone.lowKey, 127);
  zone.rootKey = std::clamp(rootKey, 0, 127);
  zone.coarseTune = coarseTune;
  // Sample-own fine tuning travels with the sample (the WAV/SF2 sample header and chipsynth's C4 rate);
  // this field is only the instrument/region offset added on top of it.
  zone.fineTune = fineTune;
  zone.gain = std::clamp(gain, 0.0, 1.0);
  zone.pan = pan < 0 ? 64 : std::clamp(pan, 0, 127);
  zone.echo = echo;
  std::array<std::uint8_t, 8> baseFields = art.adsrFields;
  if (allZero(baseFields)) baseFields = play::fieldsFromRegister(art.adsr);
  zone.hasEnvelope = overrideEnvelope != nullptr || !allZero(baseFields);
  zone.envelope = zoneEnvelope(bank, bankIndex, overrideEnvelope);
  if (!out.vibrato.present() && art.instrumentVibratoRateHz > 0.0 &&
      art.instrumentVibratoDepthCents > 0.0) {
    out.vibrato.rateHz = art.instrumentVibratoRateHz;
    out.vibrato.depthCents = art.instrumentVibratoDepthCents;
    out.vibrato.delaySeconds = std::max(0.0, art.instrumentVibratoDelaySeconds);
  }
  out.zones.push_back(zone);
  return static_cast<int>(out.zones.size()) - 1;
}

PreparedBank prepareBank(const config::InstrumentModel& model, const play::AkaoBank* bank,
                         const InstrumentExportOptions& options) {
  PreparedBank prepared;
  if (bank == nullptr) {
    prepared.error = "No loaded sample bank is available to decode for instrument export.";
    return prepared;
  }
  if (bank->articulationCount() == 0) {
    prepared.error = "The loaded sample bank has no articulations to export.";
    return prepared;
  }
  if (model.instruments.empty()) {
    prepared.error = "The instrument model has no instruments to export.";
    return prepared;
  }
  if (options.instrumentIndex < -1 ||
      options.instrumentIndex >= static_cast<int>(model.instruments.size())) {
    prepared.error = "The selected instrument row is outside the loaded bank.";
    return prepared;
  }
  const std::vector<InstrumentGmPlacement> placements = instrumentGmPlacements(model);
  const auto wants = [&](int index) {
    return options.instrumentIndex == -1 || options.instrumentIndex == index;
  };

  for (std::size_t ii = 0; ii < model.instruments.size(); ++ii) {
    const int modelIndex = static_cast<int>(ii);
    if (!wants(modelIndex)) continue;
    const config::Instrument& instrument = model.instruments[ii];
    PreparedInstrument out;
    out.modelIndex = modelIndex;
    out.name = instrument.name.empty()
                   ? "Program " + std::to_string(instrument.program)
                   : instrument.name;
    out.placement = placements[ii];

    const auto addRegion = [&](const config::InstrumentRegion& region, bool drumRecord) {
      const int assetIndex = addAsset(prepared, model, *bank, region.sample);
      if (assetIndex < 0) return;
      const PreparedSample& asset = prepared.samples[static_cast<std::size_t>(assetIndex)];
      const auto& art = bank->articulations[static_cast<std::size_t>(asset.bankIndex)];
      const int rootKey = drumRecord
                              ? region.lowKey + (art.unityKey - std::clamp(region.lowKey, 0, 127))
                              : art.unityKey;
      addZone(prepared, model, *bank, out, region.sample, region.lowKey, region.highKey, rootKey,
              instrument.coarseTune + region.coarseTune, instrument.fineTune + region.fineTune,
              config::instrumentVolumeGain(region.volume), region.pan,
              region.reverb > 0 ? 1 : 0, &region.envelope);
    };

    const auto addDrumRecords = [&]() {
      for (const config::InstrumentDrumRecord& record : instrument.drumRecords) {
        const int assetIndex = addAsset(prepared, model, *bank, record.sample);
        if (assetIndex < 0) continue;
        const PreparedSample& asset = prepared.samples[static_cast<std::size_t>(assetIndex)];
        const auto& art = bank->articulations[static_cast<std::size_t>(asset.bankIndex)];
        const int playedKey = std::clamp(record.key, 0, 127);
        const int unity = std::clamp(record.relUnityKey, 0, 127);
        const int rootKey = playedKey + (art.unityKey - unity);
        addZone(prepared, model, *bank, out, record.sample, playedKey, playedKey, rootKey,
                instrument.coarseTune + record.coarseTune, instrument.fineTune + record.fineTune,
                config::instrumentVolumeGain(record.volume), record.pan,
                record.reverb > 0 ? 1 : 0, &record.envelope);
      }
    };

    if (instrument.kind == config::InstrumentKind::Drum && !instrument.drumRecords.empty()) {
      addDrumRecords();
    } else if (!instrument.regions.empty()) {
      for (const config::InstrumentRegion& region : instrument.regions) addRegion(region, false);
    } else if (!instrument.drumRecords.empty()) {
      addDrumRecords();
    } else {
      const int sampleIndex = !instrument.samples.empty() ? instrument.samples.front() : -1;
      if (sampleIndex >= 0) {
        const int assetIndex = addAsset(prepared, model, *bank, sampleIndex);
        if (assetIndex >= 0) {
          const PreparedSample& asset = prepared.samples[static_cast<std::size_t>(assetIndex)];
          const auto& art = bank->articulations[static_cast<std::size_t>(asset.bankIndex)];
          if (instrument.kind == config::InstrumentKind::Drum) {
            const int note = model.drumNoteForProgram(instrument.program);
            if (note >= 0 && note <= 127) {
              const int drumUnity = art.drumUnityKey;
              const int rootKey = drumUnity >= 0 ? note + (art.unityKey - drumUnity) : note;
              addZone(prepared, model, *bank, out, sampleIndex, note, note, rootKey, instrument.coarseTune,
                      instrument.fineTune, 1.0, 64, 0, nullptr);
            }
          } else {
            addZone(prepared, model, *bank, out, sampleIndex, 0, 127, art.unityKey, instrument.coarseTune,
                    instrument.fineTune, 1.0, 64, 0, nullptr);
          }
        }
      }
    }
    if (out.zones.empty()) {
      prepared.notes.push_back("instrument '" + out.name +
                               "' has no exportable sample zone and was skipped");
      continue;
    }
    prepared.instruments.push_back(std::move(out));
  }
  if (prepared.instruments.empty() && prepared.error.empty()) {
    prepared.error = "None of the selected instruments has a decodable sample zone.";
  }
  return prepared;
}

// ---------------------------------------------------------------------------------------------------
// SoundFont 2 writer.  One instrument zone in the model becomes one SF2 instrument with a single sample
// zone; a preset gathers those zones under its GM placement.  This keeps each key range's own envelope,
// tuning and sample, which the older bank writer's one-zone-per-instrument shape cannot represent.
// ---------------------------------------------------------------------------------------------------

void writeU16(std::vector<std::uint8_t>& out, std::uint16_t value) {
  out.push_back(static_cast<std::uint8_t>(value & 0xFF));
  out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFF));
}

void writeU32(std::vector<std::uint8_t>& out, std::uint32_t value) {
  out.push_back(static_cast<std::uint8_t>(value & 0xFF));
  out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFF));
  out.push_back(static_cast<std::uint8_t>((value >> 16) & 0xFF));
  out.push_back(static_cast<std::uint8_t>((value >> 24) & 0xFF));
}

void writeFixed(std::vector<std::uint8_t>& out, const std::string& text, std::size_t size) {
  for (std::size_t i = 0; i < size; ++i) out.push_back(i < text.size() ? static_cast<std::uint8_t>(text[i]) : 0);
}

void writeChunk(std::vector<std::uint8_t>& out, const char tag[4], const std::vector<std::uint8_t>& data) {
  out.insert(out.end(), tag, tag + 4);
  writeU32(out, static_cast<std::uint32_t>(data.size()));
  out.insert(out.end(), data.begin(), data.end());
  if (data.size() & 1U) out.push_back(0);
}

void writeList(std::vector<std::uint8_t>& out, const char type[4], const std::vector<std::uint8_t>& body) {
  out.insert(out.end(), {'L', 'I', 'S', 'T'});
  writeU32(out, static_cast<std::uint32_t>(4 + body.size()));
  out.insert(out.end(), type, type + 4);
  out.insert(out.end(), body.begin(), body.end());
  if ((4 + body.size()) & 1U) out.push_back(0);
}

std::int16_t timecents(double seconds) {
  if (!(seconds > 0.0)) return -12000;
  const double clamped = std::max(0.0001, std::min(seconds, 100.0));
  const long value = std::lround(1200.0 * std::log2(clamped));
  return static_cast<std::int16_t>(std::clamp(value, -12000L, 8000L));
}

std::uint16_t sustainCentibels(double level) {
  const double clamped = std::max(1.0e-5, std::min(level, 1.0));
  const long value = std::lround(-200.0 * std::log10(clamped));
  return static_cast<std::uint16_t>(std::clamp(value, 0L, 1440L));
}

std::int16_t lfoAbsoluteCents(double hz) {
  const double clamped = std::clamp(hz, 0.05, 200.0);
  const long value = std::lround(1200.0 * std::log2(clamped / 8.176));
  return static_cast<std::int16_t>(std::clamp(value, -16000L, 4500L));
}

void addGenerator(std::vector<std::pair<std::uint16_t, std::uint16_t>>& out, std::uint16_t op,
                  std::uint16_t value) {
  out.emplace_back(op, value);
}

void appendZoneGenerators(std::vector<std::pair<std::uint16_t, std::uint16_t>>& generators,
                          const PreparedZone& zone, const PreparedSample& sample,
                          const InstrumentExportOptions& options) {
  if (options.includeVibrato) {
    // Filled by the caller after this function for the instrument-level vibrato.  Keeping the ordering in
    // one sort below makes the SF2 generator stream deterministic.
  }
  if (options.includeEnvelope) {
    addGenerator(generators, 34, static_cast<std::uint16_t>(timecents(zone.envelope.attackSeconds)));
    addGenerator(generators, 36, static_cast<std::uint16_t>(timecents(zone.envelope.decaySeconds)));
    addGenerator(generators, 37, sustainCentibels(zone.envelope.sustainLevel));
    addGenerator(generators, 38, static_cast<std::uint16_t>(timecents(zone.envelope.releaseSeconds)));
  }
  int coarseTune = zone.coarseTune + zone.fineTune / 100;
  int fineTune = zone.fineTune % 100;
  if (fineTune > 50) {
    fineTune -= 100;
    ++coarseTune;
  } else if (fineTune < -50) {
    fineTune += 100;
    --coarseTune;
  }
  if (coarseTune != 0) {
    addGenerator(generators, 51, static_cast<std::uint16_t>(
                                      static_cast<std::int16_t>(std::clamp(coarseTune, -120, 120))));
  }
  if (fineTune != 0) {
    addGenerator(generators, 52, static_cast<std::uint16_t>(
                                      static_cast<std::int16_t>(std::clamp(fineTune, -99, 99))));
  }
  addGenerator(generators, 54, static_cast<std::uint16_t>(sample.pcm.loopRepeat ? 1 : 0));
  addGenerator(generators, 58, static_cast<std::uint16_t>(std::clamp(zone.rootKey, 0, 127)));
  if (zone.pan != 64) {
    addGenerator(generators, 17, static_cast<std::uint16_t>(
                                     static_cast<std::int16_t>(std::clamp((zone.pan - 64) * 500 / 64, -500, 500))));
  }
  if (zone.gain < 0.999) {
    const double db = -200.0 * std::log10(std::max(zone.gain, 1.0e-5));
    addGenerator(generators, 48, static_cast<std::uint16_t>(std::clamp(std::lround(db), 0L, 1440L)));
  }
}

void appendVibratoGenerators(std::vector<std::pair<std::uint16_t, std::uint16_t>>& generators,
                             const PreparedVibrato& vibrato) {
  if (!vibrato.present()) return;
  const double peakCents = std::clamp(vibrato.depthCents / 2.0, 0.0, 1200.0);
  addGenerator(generators, 6, static_cast<std::uint16_t>(static_cast<std::int16_t>(std::lround(peakCents))));
  if (vibrato.delaySeconds > 0.0) {
    addGenerator(generators, 23, static_cast<std::uint16_t>(timecents(vibrato.delaySeconds)));
  }
  addGenerator(generators, 24, static_cast<std::uint16_t>(lfoAbsoluteCents(vibrato.rateHz)));
}

bool writeSf2File(const fs::path& path, const PreparedBank& prepared, const InstrumentExportOptions& options,
                  std::string* error) {
  if (prepared.samples.empty()) {
    if (error != nullptr) *error = "Cannot export SF2: no decoded PCM samples.";
    return false;
  }
  std::vector<std::uint8_t> info;
  {
    writeChunk(info, "ifil", {2, 0, 4, 0});
    writeChunk(info, "isng", {'E', 'M', 'U', '8', '0', '0', '0', 0});
    std::vector<std::uint8_t> name;
    const std::string bankName = options.instrumentIndex < 0 ? "8Cetra Instrument Bank"
                                                              : prepared.instruments.front().name;
    writeFixed(name, "8Cetra " + bankName, 48);
    writeChunk(info, "INAM", name);
  }

  std::vector<std::uint8_t> sdta;
  std::vector<std::uint8_t> smpl;
  struct Bounds {
    std::uint32_t start = 0;
    std::uint32_t end = 0;
    std::uint32_t loopStart = 0;
    std::uint32_t loopEnd = 0;
  };
  std::vector<Bounds> bounds;
  bounds.reserve(prepared.samples.size());
  std::uint32_t cursor = 0;
  for (const PreparedSample& asset : prepared.samples) {
    const auto& pcm = asset.pcm;
    Bounds bound;
    bound.start = cursor;
    bound.end = cursor + static_cast<std::uint32_t>(pcm.pcm.size());
    bound.loopStart = bound.start + std::min(pcm.loopStart, static_cast<std::uint32_t>(pcm.pcm.size()));
    bound.loopEnd = bound.start + std::min(pcm.loopEnd, static_cast<std::uint32_t>(pcm.pcm.size()));
    for (const std::int16_t value : pcm.pcm) writeU16(smpl, static_cast<std::uint16_t>(value));
    for (int i = 0; i < 46; ++i) writeU16(smpl, 0);
    cursor = bound.end + 46;
    bounds.push_back(bound);
  }
  writeChunk(sdta, "smpl", smpl);
  writeChunk(sdta, "sm24", std::vector<std::uint8_t>(smpl.size() / 2, 0));

  std::vector<std::uint8_t> pdta;
  std::vector<std::uint8_t> shdr;
  for (std::size_t i = 0; i < prepared.samples.size(); ++i) {
    const PreparedSample& asset = prepared.samples[i];
    const Bounds& bound = bounds[i];
    writeFixed(shdr, asset.pcm.name, 20);
    writeU32(shdr, bound.start);
    writeU32(shdr, bound.end);
    writeU32(shdr, bound.loopStart);
    writeU32(shdr, bound.loopEnd);
    writeU32(shdr, static_cast<std::uint32_t>(asset.pcm.sampleRate));
    shdr.push_back(static_cast<std::uint8_t>(std::clamp(asset.pcm.unityKey, 0, 127)));
    shdr.push_back(0);
    writeU16(shdr, 0);
    writeU16(shdr, 1);
  }
  writeFixed(shdr, "EOS", 20);
  for (int i = 0; i < 26; ++i) shdr.push_back(0);

  std::vector<std::uint8_t> inst;
  std::vector<std::uint8_t> ibag;
  std::vector<std::uint8_t> igen;
  std::vector<std::uint8_t> imod(10, 0);
  std::size_t ibagCount = 0;
  std::size_t igenCount = 0;
  // Flatten model instruments in bank/program order so the preset table is sorted.
  std::vector<std::size_t> instrumentOrder(prepared.instruments.size());
  for (std::size_t i = 0; i < instrumentOrder.size(); ++i) instrumentOrder[i] = i;
  std::sort(instrumentOrder.begin(), instrumentOrder.end(), [&](std::size_t a, std::size_t b) {
    const auto& left = prepared.instruments[a].placement;
    const auto& right = prepared.instruments[b].placement;
    if (left.bank != right.bank) return left.bank < right.bank;
    if (left.program != right.program) return left.program < right.program;
    return left.instrumentIndex < right.instrumentIndex;
  });
  for (const std::size_t instrumentIndex : instrumentOrder) {
    const PreparedInstrument& instrument = prepared.instruments[instrumentIndex];
    for (const PreparedZone& zone : instrument.zones) {
      if (zone.asset < 0 || static_cast<std::size_t>(zone.asset) >= prepared.samples.size()) continue;
      writeFixed(inst, instrument.name, 20);
      writeU16(inst, static_cast<std::uint16_t>(ibagCount));
      writeU16(ibag, static_cast<std::uint16_t>(igenCount));
      writeU16(ibag, 0);
      std::vector<std::pair<std::uint16_t, std::uint16_t>> generators;
      appendZoneGenerators(generators, zone, prepared.samples[static_cast<std::size_t>(zone.asset)], options);
      if (options.includeVibrato) appendVibratoGenerators(generators, instrument.vibrato);
      std::sort(generators.begin(), generators.end(),
                [](const auto& left, const auto& right) { return left.first < right.first; });
      for (const auto& [op, value] : generators) {
        writeU16(igen, op);
        writeU16(igen, value);
      }
      writeU16(igen, 53);
      writeU16(igen, static_cast<std::uint16_t>(zone.asset));
      ++ibagCount;
      igenCount += generators.size() + 1;
    }
  }
  writeFixed(inst, "EOI", 20);
  writeU16(inst, static_cast<std::uint16_t>(ibagCount));
  writeU16(ibag, static_cast<std::uint16_t>(igenCount));
  writeU16(ibag, 0);

  std::vector<std::uint8_t> phdr;
  std::vector<std::uint8_t> pbag;
  std::vector<std::uint8_t> pmod(10, 0);
  std::vector<std::uint8_t> pgen;
  std::size_t pbagCount = 0;
  std::size_t pgenCount = 0;
  std::size_t nextInst = 0;
  for (const std::size_t instrumentIndex : instrumentOrder) {
    const PreparedInstrument& instrument = prepared.instruments[instrumentIndex];
    writeFixed(phdr, instrument.name, 20);
    writeU16(phdr, static_cast<std::uint16_t>(instrument.placement.program));
    writeU16(phdr, static_cast<std::uint16_t>(instrument.placement.bank));
    writeU16(phdr, static_cast<std::uint16_t>(pbagCount));
    writeU32(phdr, 0);
    writeU32(phdr, 0);
    writeU32(phdr, 0);
    for (const PreparedZone& zone : instrument.zones) {
      if (zone.asset < 0 || static_cast<std::size_t>(zone.asset) >= prepared.samples.size()) continue;
      writeU16(pbag, static_cast<std::uint16_t>(pgenCount));
      writeU16(pbag, 0);
      writeU16(pgen, 43);
      writeU16(pgen, static_cast<std::uint16_t>(zone.lowKey | (zone.highKey << 8)));
      writeU16(pgen, 41);
      writeU16(pgen, static_cast<std::uint16_t>(nextInst));
      ++nextInst;
      ++pbagCount;
      pgenCount += 2;
    }
  }
  writeFixed(phdr, "EOP", 20);
  writeU16(phdr, 255);
  writeU16(phdr, 255);
  writeU16(phdr, static_cast<std::uint16_t>(pbagCount));
  for (int i = 0; i < 3; ++i) writeU32(phdr, 0);
  writeU16(pbag, static_cast<std::uint16_t>(pgenCount));
  writeU16(pbag, 0);
  writeU16(pgen, 0);
  writeU16(pgen, 0);

  writeChunk(pdta, "phdr", phdr);
  writeChunk(pdta, "pbag", pbag);
  writeChunk(pdta, "pmod", pmod);
  writeChunk(pdta, "pgen", pgen);
  writeChunk(pdta, "inst", inst);
  writeChunk(pdta, "ibag", ibag);
  writeChunk(pdta, "imod", imod);
  writeChunk(pdta, "igen", igen);
  writeChunk(pdta, "shdr", shdr);

  std::vector<std::uint8_t> body;
  writeList(body, "INFO", info);
  writeList(body, "sdta", sdta);
  writeList(body, "pdta", pdta);
  std::vector<std::uint8_t> file = {'R', 'I', 'F', 'F'};
  writeU32(file, static_cast<std::uint32_t>(4 + body.size()));
  file.insert(file.end(), {'s', 'f', 'b', 'k'});
  file.insert(file.end(), body.begin(), body.end());
  errno = 0;
  std::ofstream out(path, std::ios::binary);
  if (!out) {
    const int openErr = errno;
    if (error != nullptr) *error = openWriteError("SF2 output file", path, openErr);
    return false;
  }
  out.write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
  if (!out.good()) {
    if (error != nullptr) *error = "Failed while writing the SF2 file.";
    return false;
  }
  return true;
}

// ---------------------------------------------------------------------------------------------------
// WAV + SFZ.  WAV is mono 16-bit PCM with an smpl loop; SFZ carries the envelope and pitch LFO in
// seconds / Hz / cents, so the receiving sampler reads the same physical lane the editor plays.
// ---------------------------------------------------------------------------------------------------

bool writeWav(const fs::path& path, const sf2::Sf2PcmSample& sample, std::string* error) {
  std::vector<std::uint8_t> fmt;
  writeU16(fmt, 1);      // PCM
  writeU16(fmt, 1);      // mono
  writeU32(fmt, static_cast<std::uint32_t>(sample.sampleRate));
  writeU32(fmt, static_cast<std::uint32_t>(sample.sampleRate * 2));
  writeU16(fmt, 2);
  writeU16(fmt, 16);
  std::vector<std::uint8_t> data;
  data.reserve(sample.pcm.size() * 2);
  for (const std::int16_t value : sample.pcm) writeU16(data, static_cast<std::uint16_t>(value));

  std::vector<std::uint8_t> body = {'W', 'A', 'V', 'E'};
  std::vector<std::uint8_t> fmtTag;
  writeChunk(fmtTag, "fmt ", fmt);
  body.insert(body.end(), fmtTag.begin(), fmtTag.end());
  writeChunk(body, "data", data);
  if (sample.loopRepeat && !sample.pcm.empty() && sample.loopEnd > sample.loopStart) {
    const std::uint32_t loopStart =
        static_cast<std::uint32_t>(std::min<std::uint64_t>(sample.loopStart, sample.pcm.size() - 1));
    const std::uint32_t loopEndInclusive = static_cast<std::uint32_t>(
        std::min<std::uint64_t>(sample.loopEnd, sample.pcm.size()) - 1);
    if (loopEndInclusive >= loopStart) {
      // Standard RIFF WAV `smpl` chunk: 36-byte header (9 u32) + one 24-byte SampleLoop (6 u32) = 60 bytes.
      std::vector<std::uint8_t> smpl;
      smpl.reserve(60);
      writeU32(smpl, 0);  // dwManufacturer
      writeU32(smpl, 0);  // dwProduct
      writeU32(smpl, static_cast<std::uint32_t>(std::max(1.0, 1.0e9 / std::max(1, sample.sampleRate))));
      writeU32(smpl, static_cast<std::uint32_t>(std::clamp(sample.unityKey, 0, 127)));
      writeU32(smpl, 0);          // dwPitchFraction
      writeU32(smpl, 0);          // dwSMPTEFormat
      writeU32(smpl, 0);          // dwSMPTEOffset
      writeU32(smpl, 1);          // cSampleLoops
      writeU32(smpl, 0);          // cbSamplerData
      writeU32(smpl, 0);          // dwIdentifier
      writeU32(smpl, 0);          // dwType (0 = forward loop)
      writeU32(smpl, loopStart);  // dwStart
      writeU32(smpl, loopEndInclusive);  // dwEnd (inclusive)
      writeU32(smpl, 0);          // dwFraction
      writeU32(smpl, 0);          // dwPlayCount (0 = infinite)
      writeChunk(body, "smpl", smpl);
    }
  }
  std::vector<std::uint8_t> file = {'R', 'I', 'F', 'F'};
  writeU32(file, static_cast<std::uint32_t>(body.size()));
  file.insert(file.end(), body.begin(), body.end());
  errno = 0;
  std::ofstream out(path, std::ios::binary);
  if (!out) {
    const int openErr = errno;
    if (error != nullptr) *error = openWriteError("WAV output file", path, openErr);
    return false;
  }
  out.write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
  return out.good();
}

std::string sfzZoneText(const PreparedZone& zone, const PreparedInstrument& instrument,
                        const PreparedSample& asset, const std::string& relativeSample,
                        const InstrumentExportOptions& options) {
  std::ostringstream out;
  out.imbue(std::locale::classic());
  out << "<region>\n";
  out << "// " << instrument.name << " - zone sample " << asset.pcm.name << "\n";
  out << "sample=" << relativeSample << "\n";
  const int loKey = std::clamp(zone.lowKey, 0, 127);
  const int hiKey = std::clamp(zone.highKey, loKey, 127);
  const int rootKey = std::clamp(zone.rootKey, 0, 127);
  out << "lokey=" << loKey << " hikey=" << hiKey << "\n";
  out << "pitch_keycenter=" << rootKey << "\n";
  const int totalFineTune = zone.fineTune + asset.pcm.fineTuneCents;
  const int semitoneCarry = totalFineTune / 100;
  const int remCents = totalFineTune % 100;
  const int totalTranspose = std::clamp(zone.coarseTune + semitoneCarry, -127, 127);
  if (totalTranspose != 0) out << "transpose=" << totalTranspose << "\n";
  if (remCents != 0) out << "tune=" << remCents << "\n";
  if (zone.gain < 0.999) {
    const double db = std::clamp(20.0 * std::log10(std::max(zone.gain, 1.0e-5)), -144.0, 6.0);
    out << "volume=" << formatDouble(db, 3) << "\n";
  }
  if (zone.pan != 64) {
    const double pan = std::clamp((zone.pan - 64) * 100.0 / 64.0, -100.0, 100.0);
    out << "pan=" << formatDouble(pan, 2) << "\n";
  }
  const bool hasLoop =
      asset.pcm.loopRepeat && !asset.pcm.pcm.empty() && asset.pcm.loopEnd > asset.pcm.loopStart;
  if (hasLoop) {
    const std::uint32_t loopStart =
        static_cast<std::uint32_t>(std::min<std::uint64_t>(asset.pcm.loopStart, asset.pcm.pcm.size() - 1));
    const std::uint32_t loopEndInclusive = static_cast<std::uint32_t>(
        std::min<std::uint64_t>(asset.pcm.loopEnd, asset.pcm.pcm.size()) - 1);
    if (loopEndInclusive >= loopStart) {
      out << "loop_mode=loop_continuous\n";
      out << "loop_start=" << loopStart << "\n";
      out << "loop_end=" << loopEndInclusive << "\n";
    } else {
      out << "loop_mode=no_loop\n";
    }
  } else {
    out << "loop_mode=no_loop\n";
  }
  if (options.includeEnvelope && zone.hasEnvelope) {
    const auto clampSec = [](double v) { return std::isfinite(v) ? std::clamp(v, 0.0, 100.0) : 0.0; };
    out << "ampeg_attack=" << formatDouble(clampSec(zone.envelope.attackSeconds), 6) << "\n";
    out << "ampeg_decay=" << formatDouble(clampSec(zone.envelope.decaySeconds), 6) << "\n";
    out << "ampeg_sustain="
        << formatDouble(std::isfinite(zone.envelope.sustainLevel)
                            ? std::clamp(zone.envelope.sustainLevel, 0.0, 1.0) * 100.0
                            : 0.0,
                        3)
        << "\n";
    out << "ampeg_release=" << formatDouble(clampSec(zone.envelope.releaseSeconds), 6) << "\n";
  }
  if (options.includeVibrato && instrument.vibrato.present()) {
    const double freq = std::isfinite(instrument.vibrato.rateHz)
                            ? std::clamp(instrument.vibrato.rateHz, 0.0, 20.0)
                            : 0.0;
    const double depth = std::isfinite(instrument.vibrato.depthCents)
                             ? std::clamp(instrument.vibrato.depthCents / 2.0, -12000.0, 12000.0)
                             : 0.0;
    out << "pitchlfo_freq=" << formatDouble(freq, 4) << "\n";
    out << "pitchlfo_depth=" << formatDouble(depth, 3) << "\n";
    if (std::isfinite(instrument.vibrato.delaySeconds) && instrument.vibrato.delaySeconds > 0.0) {
      out << "pitchlfo_delay=" << formatDouble(std::clamp(instrument.vibrato.delaySeconds, 0.0, 100.0), 4)
          << "\n";
    }
  }
  return out.str();
}

bool writeSfzFile(const fs::path& path, const PreparedInstrument& instrument, const PreparedBank& prepared,
                  const std::string& relativeSampleDir, const InstrumentExportOptions& options,
                  std::string* error) {
  errno = 0;
  std::ofstream out(path, std::ios::binary);
  if (!out) {
    const int openErr = errno;
    if (error != nullptr) *error = openWriteError("SFZ output file", path, openErr);
    return false;
  }
  out << "// 8Cetra instrument export\n";
  out << "// Instrument: " << instrument.name << "\n";
  out << "// GM placement: bank " << instrument.placement.bank << ", program "
      << instrument.placement.program << " (0-based)\n";
  if (instrument.placement.movedForDuplicate) {
    out << "// The saved GM placement was already occupied; moved to this free bank.\n";
  }
  out << "\n";
  for (const PreparedZone& zone : instrument.zones) {
    if (zone.asset < 0 || static_cast<std::size_t>(zone.asset) >= prepared.samples.size()) continue;
    const PreparedSample& asset = prepared.samples[static_cast<std::size_t>(zone.asset)];
    const std::string relative = relativeSampleDir.empty()
                                     ? asset.fileStem + ".wav"
                                     : relativeSampleDir + "/" + asset.fileStem + ".wav";
    out << sfzZoneText(zone, instrument, asset, relative, options) << "\n";
  }
  return out.good();
}

// ---------------------------------------------------------------------------------------------------
// chipsynth SFC .fermatax.  The supplied template is the schema/version authority.  We replace its
// dynamic Slot params and targets, write up to eight channel layers, use the established SNES ADSR
// values directly (A 0..15, D 0..7, S 0..7, D2 0..31 - rates, not seconds), and use STEP3 for a baked
// pitch LFO.  BA73 payloads >= 32768 bytes must use <CustomDataLarge> (chipsynth SFC crashes with heap
// corruption if a larger sample is placed in <CustomData>).  Up to sixteen sample slots exist; a preset
// only has eight active channel layers.
// ---------------------------------------------------------------------------------------------------

void putU32Le(std::uint8_t* out, std::size_t offset, std::uint32_t value) {
  for (int i = 0; i < 4; ++i) out[offset + static_cast<std::size_t>(i)] = static_cast<std::uint8_t>((value >> (8 * i)) & 0xFF);
}

void putU16Le(std::uint8_t* out, std::size_t offset, std::uint16_t value) {
  out[offset] = static_cast<std::uint8_t>(value & 0xFF);
  out[offset + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
}

int chipsynthReleaseValue(double seconds) {
  // The matrix supplies physical release seconds.  chipsynth's extended R control counts upward for a
  // slower release (0..32); its hardware-like tick is 16 ms at one unit.  This is the closest R and is
  // intentionally reported as an approximation.
  if (!(seconds > 0.0)) return 0;
  return std::clamp(static_cast<int>(std::lround(seconds * 1000.0 / 16.0)), 0, 32);
}

struct ChipsynthAdsr {
  int a = 0;    // 0..15 (0 = instant, 15 = slowest; inverted from S-DSP AR)
  int d = 7;    // 0..7  (0 = fastest, 7 = slowest; inverted from S-DSP DR)
  int s = 7;    // 0..7  (0 = 1/8, 7 = full sustain; same as S-DSP SL)
  int d2 = 31;  // 0..31 (0 = fastest, 31 = infinite hold; inverted from S-DSP SR)
  int r = 0;    // 0..32 (0 = instant, 32 = slowest)
};

ChipsynthAdsr chipsynthAdsrFromHubEnvelope(const hub::HubAdsrLane& lane) {
  const hub::SdspAdsrParams sdsp = hub::sdspAdsrFromHubEnvelope(lane);
  ChipsynthAdsr out;
  out.a = 15 - std::clamp(sdsp.ar, 0, 15);
  out.d = 7 - std::clamp(sdsp.dr, 0, 7);
  out.s = std::clamp(sdsp.sl, 0, 7);
  out.d2 = 31 - std::clamp(sdsp.sr, 0, 31);
  out.r = chipsynthReleaseValue(lane.releaseSeconds);
  return out;
}

std::string chipsynthWaveTarget(int index, int points) {
  std::vector<std::uint8_t> wave(32, 0);
  const std::int16_t minimum = points >= 64 ? -128 : (points == 32 ? -100 : 0);
  const std::int16_t maximum = points >= 64 ? 128 : 100;
  putU16Le(wave.data(), 0, static_cast<std::uint16_t>(minimum));
  putU16Le(wave.data(), 2, static_cast<std::uint16_t>(maximum));
  putU16Le(wave.data(), 4, static_cast<std::uint16_t>(points));
  putU16Le(wave.data(), 6, static_cast<std::uint16_t>(points - 1));
  for (int i = 0; i < points; ++i) {
    const double phase = 2.0 * 3.14159265358979323846 * static_cast<double>(i) / static_cast<double>(points);
    const double radius = points >= 64 ? 128.0 : (points == 32 && index == 1 ? 127.0 : 64.0);
    const double value = points == 32 && index == 1 ? std::cos(phase) * radius : std::sin(phase) * radius;
    wave.push_back(static_cast<std::uint8_t>(static_cast<std::int8_t>(
        std::clamp(static_cast<int>(std::lround(value)), -128, 127))));
  }
  return "        <Target name=\"com.Plogue.Emulator.SFC|0|575A|" + formatSlot(index) + "\">\n"
         "            <CustomData htype=\"575A\" version=\"0\" size=\"" + std::to_string(wave.size()) +
         "\" endian=\"0\" data=\"" + hexBytes(wave.data(), wave.size()) + "\" />\n"
         "        </Target>\n";
}

std::string chipsynthSampleTarget(int slot, const PreparedSample& asset, const PreparedZone& firstZone,
                                  const InstrumentExportOptions& options) {
  // BA73 format:
  //   0x00..0x03: u32 frame count
  //   0x04..0x07: u32 C4 sample rate (Hz, gui_sample.xml range 1024..999999)
  //   0x08..0x0B: u32 0
  //   0x0C..0x0D: u16 bytes per sample (2 = 16-bit PCM)
  //   0x0E..0x0F: u16 channels (1 = mono)
  //   0x20..0x21F: u32 values[128]
  //   0x220..0x29F: u8 tagIds[128] (parallel TLV tags; 0 terminates)
  //   0x2A0..: little-endian signed 16-bit PCM
  std::vector<std::uint8_t> bytes(0x2A0, 0);
  const std::uint32_t frames = static_cast<std::uint32_t>(asset.pcm.pcm.size());
  const double c4RateDouble =
      static_cast<double>(asset.pcm.sampleRate) *
      std::pow(2.0, (60.0 - asset.pcm.unityKey - asset.pcm.fineTuneCents / 100.0) / 12.0);
  const std::uint32_t c4Rate = static_cast<std::uint32_t>(std::clamp(std::lround(c4RateDouble), 1024L, 999999L));
  putU32Le(bytes.data(), 0x00, frames);
  putU32Le(bytes.data(), 0x04, c4Rate);
  putU16Le(bytes.data(), 0x0C, 2);
  putU16Le(bytes.data(), 0x0E, 1);

  std::size_t tagIndex = 0;
  const auto pushTag = [&](std::uint8_t tag, std::uint32_t value) {
    if (tagIndex >= 128) return;
    putU32Le(bytes.data(), 0x20 + tagIndex * 4, value);
    bytes[0x220 + tagIndex] = tag;
    ++tagIndex;
  };

  if (asset.pcm.loopRepeat && asset.pcm.loopEnd > asset.pcm.loopStart && frames > 0) {
    const std::uint32_t loopStart = std::min<std::uint32_t>(asset.pcm.loopStart, frames - 1);
    const std::uint32_t loopEnd = std::clamp<std::uint32_t>(asset.pcm.loopEnd, loopStart + 1, frames);
    pushTag(0x03, loopStart);
    pushTag(0x04, loopEnd - 1);
  }
  pushTag(0x01, 0);
  pushTag(0x02, frames > 0 ? frames - 1 : 0);

  ChipsynthAdsr adsr;
  if (options.includeEnvelope && firstZone.hasEnvelope) {
    adsr = chipsynthAdsrFromHubEnvelope(firstZone.envelope);
  }
  pushTag(0xF0, static_cast<std::uint32_t>(adsr.a));   // A: 0=instant..15=slowest
  pushTag(0xF1, static_cast<std::uint32_t>(adsr.d));   // D: 0=fastest..7=slowest
  pushTag(0xF2, static_cast<std::uint32_t>(adsr.s));   // S: 0=1/8..7=8/8
  pushTag(0xF3, static_cast<std::uint32_t>(adsr.d2));  // D2: 0=fastest..31=hold
  pushTag(0xF4, static_cast<std::uint32_t>(adsr.r));   // R: 0=instant..32=slowest
  pushTag(0xF5, 0);                                     // Pre-emphasis
  pushTag(0xF6, 100);                                   // Decim = 100%
  pushTag(0xF7, 100);                                   // Gain = 100%
  pushTag(0xF8, 0);                                     // Adjust detune = 0
  pushTag(0xF9, 0);                                     // Normalize = 0
  pushTag(0xFA, 2);                                     // C4 Rate Mode = Custom (uses 0xFC)
  pushTag(0xFB, 0);                                     // Loop Crossfade = 0
  pushTag(0xFD, 0);
  pushTag(0xFC, c4Rate);                                // Custom C4 Rate (Hz)

  for (const std::int16_t value : asset.pcm.pcm) {
    bytes.push_back(static_cast<std::uint8_t>(static_cast<std::uint16_t>(value) & 0xFF));
    bytes.push_back(static_cast<std::uint8_t>((static_cast<std::uint16_t>(value) >> 8) & 0xFF));
  }
  // Plogue stores BA73 payloads >= 32768 bytes in <CustomDataLarge>; <CustomData> crashes on load.
  const char* dataTag = bytes.size() >= 32768 ? "CustomDataLarge" : "CustomData";
  return "        <Target name=\"com.Plogue.Emulator.SFC|0|BA73|" + formatSlot(slot) + "\">\n"
         "            <" + dataTag + " htype=\"BA73\" version=\"0\" size=\"" + std::to_string(bytes.size()) +
         "\" endian=\"0\" data=\"" + hexBytes(bytes.data(), bytes.size()) + "\" />\n"
         "        </Target>\n";
}

bool writeChipsynthPreset(const fs::path& path, const PreparedBank& prepared,
                          const PreparedInstrument& instrument, const InstrumentExportOptions& options,
                          std::vector<std::string>* reportNotes, std::string* error) {
  const fs::path templatePath = pathFromUtf8(options.templatePath);
  std::error_code eqEc;
  if (fs::exists(path, eqEc) && fs::equivalent(path, templatePath, eqEc) && !eqEc) {
    if (error != nullptr) {
      *error = "Refusing to overwrite the chipsynth SFC template file ('" + base::pathText(path) +
               "'). Choose a different output path.";
    }
    return false;
  }
  std::ifstream templateIn(templatePath, std::ios::binary);
  if (!templateIn) {
    if (error != nullptr) *error = "Could not read the chipsynth SFC template at '" + options.templatePath + "'.";
    return false;
  }
  std::string xml((std::istreambuf_iterator<char>(templateIn)), std::istreambuf_iterator<char>());
  const std::string paramsMarker = "<!--AKSEQ_SFC_PARAMS-->";
  const std::string targetsMarker = "<!--AKSEQ_SFC_TARGETS-->";
  const std::string routingMarker = "__AKSEQ_SFC_ROUTING__";
  const std::string ccBeginMarker = "__AKSEQ_SFC_CC_BEGIN__";
  const std::string ccEndMarker = "__AKSEQ_SFC_CC_END__";
  const std::size_t ccBeginPos = xml.find(ccBeginMarker);
  const std::size_t ccEndPos = xml.find(ccEndMarker);
  if (xml.find(paramsMarker) == std::string::npos || xml.find(targetsMarker) == std::string::npos ||
      xml.find(routingMarker) == std::string::npos || ccBeginPos == std::string::npos ||
      ccEndPos == std::string::npos || ccBeginPos >= ccEndPos) {
    if (error != nullptr) *error = "The chipsynth SFC template is missing its export markers.";
    return false;
  }

  std::map<int, std::string> params;
  const auto setInt = [&](int id, int value) { params[id] = std::to_string(value); };
  const auto setFloat = [&](int id, double value, int precision) {
    params[id] = formatDouble(value, precision);
  };
  if (options.includeChipsynthCcMatrix) {
    // STEP0/STEP1/STEP2 defaults matching the full Poly-Timbral CC modulation matrix template.
    setInt(1280, 1);
    setInt(1282, 2);
    setFloat(1286, 1.5, 6);
    setInt(1288, 256);
    setInt(1291, 96);
    setInt(1293, 96);
    setInt(1296, 1);
    setInt(1298, 2);
    setFloat(1302, 1.5, 6);
    setInt(1304, 256);
    setInt(1312, 1);
    setInt(1314, 2);
    setInt(1317, 64);
    setFloat(1318, 1.5, 6);
    setInt(1320, 256);
    setInt(1322, 63);
  } else {
    // STEP0 default matching Plogue's default.fermatax so CC1 mod-wheel vibrato works out of the box.
    setInt(1280, 1);
    setInt(1282, 2);
    setInt(1284, 1);
    setFloat(1286, 1.6325, 6);
    setInt(1288, 256);
  }

  const int zoneCount = static_cast<int>(instrument.zones.size());
  const int channelCount = std::min(zoneCount, 8);
  std::vector<std::string> notes;
  if (zoneCount > 8) {
    notes.push_back("chipsynth SFC has 8 channel layers; " + std::to_string(channelCount) + " of " +
                    std::to_string(zoneCount) + " key zones are active.");
  }
  std::map<int, int> slotByAsset;
  std::vector<int> slotAssets;
  std::vector<int> channelAsset(channelCount, -1);
  for (int c = 0; c < channelCount; ++c) {
    const int asset = instrument.zones[static_cast<std::size_t>(c)].asset;
    auto found = slotByAsset.find(asset);
    if (found == slotByAsset.end()) {
      if (static_cast<int>(slotAssets.size()) >= 16) {
        notes.push_back("chipsynth SFC supports 16 sample slots; later zones are omitted.");
        continue;
      }
      const int slot = static_cast<int>(slotAssets.size());
      slotAssets.push_back(asset);
      slotByAsset.emplace(asset, slot);
      found = slotByAsset.find(asset);
    }
    channelAsset[static_cast<std::size_t>(c)] = found->second;
  }
  if (slotAssets.empty()) {
    if (error != nullptr) *error = "Instrument '" + instrument.name + "' has no playable chipsynth sample slots.";
    return false;
  }
  if (static_cast<int>(slotAssets.size()) > 16) {
    if (error != nullptr) *error = "chipsynth SFC export exceeded the 16-sample limit.";
    return false;
  }

  for (int c = 0; c < channelCount; ++c) {
    if (channelAsset[static_cast<std::size_t>(c)] < 0) continue;
    const PreparedZone& zone = instrument.zones[static_cast<std::size_t>(c)];
    const int base = 512 + 16 * c;
    setInt(base + 0, 1);
    setInt(base + 2, zone.lowKey);
    setInt(base + 3, zone.highKey);
    int channelCoarse = zone.coarseTune + zone.fineTune / 100;
    int channelFine = zone.fineTune % 100;
    if (channelFine > 50) {
      channelFine -= 100;
      ++channelCoarse;
    } else if (channelFine < -50) {
      channelFine += 100;
      --channelCoarse;
    }
    if (channelCoarse != 0) setInt(base + 5, std::clamp(channelCoarse, -128, 128));
    if (channelFine != 0) setInt(base + 6, std::clamp(channelFine, -100, 100));
    if (zone.gain < 0.999) setFloat(base + 7, zone.gain, 6);
    setInt(773 + 16 * c, channelAsset[static_cast<std::size_t>(c)]);
    if (zone.echo != 0) setInt(777 + 16 * c, 1);  // sub_layer.xml: Echo = 777 + 16*c
    if (zone.pan != 64) setInt(776 + 16 * c, (zone.pan - 64) * 2);
    if (options.includeEnvelope && zone.hasEnvelope) {
      const ChipsynthAdsr adsr = chipsynthAdsrFromHubEnvelope(zone.envelope);
      const int envBase = 768 + 16 * c;
      setInt(envBase + 0, adsr.a);
      setInt(envBase + 1, adsr.d);
      setInt(envBase + 2, adsr.s);
      setInt(envBase + 3, adsr.d2);
      setInt(envBase + 4, adsr.r);
    }
  }

  std::string routing;
  bool hasVibratoStep = false;
  if (options.includeVibrato && instrument.vibrato.present()) {
    const PreparedVibrato& vib = instrument.vibrato;
    const double stepsPerSecond = std::max(0.01, vib.rateHz * 64.0);
    static constexpr int kDenominators[] = {1, 2, 3, 4, 5, 6, 7, 8, 12, 16, 24, 32, 48, 64, 96, 128, 192, 256};
    double bestError = std::numeric_limits<double>::infinity();
    int bestNum = 1;
    int bestDen = 16;
    double bestSpeed = 1.0;
    for (int num = 1; num <= 32; ++num) {
      for (const int den : kDenominators) {
        // Its documented anchors: 125 BPM and time division 1:96 = 50 steps/second (1/16 = 8.333/s).
        const double base =
            (125.0 / 60.0) * static_cast<double>(den) / static_cast<double>(num) / 4.0;
        const double speed = stepsPerSecond / base;
        if (speed < 0.249 || speed > 8.01) continue;
        const double rateError = std::abs(std::log2(speed));
        if (rateError < bestError) {
          bestError = rateError;
          bestNum = num;
          bestDen = den;
          bestSpeed = std::clamp(speed, 0.25, 8.0);
        }
      }
    }
    // STEP3 (0-based) has parameter base 1280 + 3*16 = 1328 and waveform slot 575A|03.
    setInt(1328 + 0, 1);   // on
    setInt(1328 + 2, 2);   // Loop Always
    setInt(1328 + 4, 1);   // Internal BPM (125 Hz fixed)
    setInt(1328 + 5, 64);  // 64 steps in one cycle
    setFloat(1328 + 6, bestSpeed, 6);
    setInt(1328 + 7, bestNum);
    setInt(1328 + 8, bestDen);
    const int delayUnits = std::clamp(static_cast<int>(std::lround(vib.delaySeconds * 1000.0)), 0, 255);
    if (delayUnits > 0) setInt(1328 + 11, delayUnits);
    const double amount = std::clamp((vib.depthCents / 2.0) / 100.0, 0.0, 1.0);
    routing = "SOURCE=STEP3;DESTINATION=Voice Detune;MATH=OFFSET;AMOUNT=" + formatDouble(amount, 6) +
              ";OFFSET=0.0";
    hasVibratoStep = true;
    if (vib.depthCents > 200.0) {
      notes.push_back("chipsynth SFC detune modulation is capped at about +/-100 cents; vibrato depth was clamped.");
    }
    if (vib.delaySeconds > 0.255) {
      notes.push_back("chipsynth SFC LFO delay is capped at 255 ms; longer delay was clamped.");
    }
  }

  std::string paramsXml;
  paramsXml += "<Main id=\"0\" value=\"1\" />\n";
  for (const auto& [id, value] : params) {
    paramsXml += "        <Param id=\"" + std::to_string(id) + "\" value=\"" + value + "\" />\n";
  }

  static constexpr const char* kWave00 =
      "9CFF640020001F00000000000000000000000000000000000000000000000000"
      "000C1C242E33383C3F3C38322C22170C01F2EADDD3CFC8C4C0C4C7CDD5DFEAF3";
  static constexpr const char* kWave01 =
      "00007F0020001F00000000000000000000000000000000000000000000000000"
      "3F4C58636D757B7E7E7C7871685E5245392C20160D060200000309111B26323F";
  static constexpr const char* kWave02 =
      "80FF800040003F00000000000000000000000000000000000000000000000000"
      "00081119222A333B444C555D666E777F7F7670685F574F473E362E261D150D05"
      "FCF4ECE4DBD3CBC3BAB2AAA29991898080889199A2AAB3BBC4CCD5DDE6EEF700";
  static constexpr const char* kEmptyWave =
      "00007F0020000000000000000000000000000000000000000000000000000000";
  static constexpr const char* kDefaultCurve =
      "05000000000000000000000000000000FE000000CDCCCC3E0000803F00000000"
      "FF0000009A99993E9A99193F1DC925C10A0000009A99993E9A99193F00000000"
      "FE0000000000803F000000001DC925C10A000000";

  std::string targetsXml;
  // 1. Step-sequencer waveforms 575A|00..14.
  targetsXml += "        <Target name=\"com.Plogue.Emulator.SFC|0|575A|00\">\n"
                "            <CustomData htype=\"575A\" version=\"0\" size=\"64\" endian=\"0\" data=\"" +
                std::string(kWave00) + "\" />\n        </Target>\n";
  targetsXml += "        <Target name=\"com.Plogue.Emulator.SFC|0|575A|01\">\n"
                "            <CustomData htype=\"575A\" version=\"0\" size=\"64\" endian=\"0\" data=\"" +
                std::string(kWave01) + "\" />\n        </Target>\n";
  targetsXml += "        <Target name=\"com.Plogue.Emulator.SFC|0|575A|02\">\n"
                "            <CustomData htype=\"575A\" version=\"0\" size=\"96\" endian=\"0\" data=\"" +
                std::string(kWave02) + "\" />\n        </Target>\n";
  for (int w = 3; w < 15; ++w) {
    if (w == 3 && hasVibratoStep) {
      targetsXml += chipsynthWaveTarget(3, 64);
    } else {
      targetsXml += "        <Target name=\"com.Plogue.Emulator.SFC|0|575A|" + formatSlot(w) + "\">\n"
                    "            <CustomData htype=\"575A\" version=\"0\" size=\"32\" endian=\"0\" data=\"" +
                    std::string(kEmptyWave) + "\" />\n        </Target>\n";
    }
  }

  // 2. ARAM usage and sample list metadata (7E87|00 and 7E87|02).
  std::uint64_t totalBrrBytes = 0;
  std::string sampleListMeta;
  for (std::size_t slotIndex = 0; slotIndex < slotAssets.size(); ++slotIndex) {
    const int assetIndex = slotAssets[slotIndex];
    if (assetIndex < 0 || static_cast<std::size_t>(assetIndex) >= prepared.samples.size()) continue;
    const sf2::Sf2PcmSample& pcm = prepared.samples[static_cast<std::size_t>(assetIndex)].pcm;
    const std::uint64_t brrBytes = ((static_cast<std::uint64_t>(pcm.pcm.size()) + 15u) / 16u) * 9u;
    totalBrrBytes += brrBytes;
    sampleListMeta += "filename=" + xmlEscape(pcm.name) + ";loaded=1;size=" + std::to_string(brrBytes) + "&#x0A;";
  }
  const long aramPct = std::lround(static_cast<double>(totalBrrBytes) * 100.0 / 65536.0);
  std::ostringstream aramText;
  aramText << "ARAM: " << std::setw(3) << aramPct << "%";
  targetsXml += "        <Target name=\"com.Plogue.Emulator.SFC|0|7E87|00\">\n"
                "            <CustomData htype=\"7E87\" version=\"1818\" adata=\"" +
                aramText.str() + "\" />\n        </Target>\n";
  targetsXml += "        <Target name=\"com.Plogue.Emulator.SFC|0|7E87|02\">\n"
                "            <CustomData htype=\"7E87\" version=\"0\" adata=\"" +
                sampleListMeta + "\" />\n        </Target>\n";

  // 3. All 16 sample slots BA73|00..15 (empty placeholders for unused slots).
  for (std::size_t slotIndex = 0; slotIndex < 16; ++slotIndex) {
    if (slotIndex < slotAssets.size()) {
      const int assetIndex = slotAssets[slotIndex];
      if (assetIndex >= 0 && static_cast<std::size_t>(assetIndex) < prepared.samples.size()) {
        // The sample header defaults should agree with the first channel that uses this slot.
        const PreparedZone* first = &instrument.zones.front();
        for (int c = 0; c < channelCount; ++c) {
          if (channelAsset[static_cast<std::size_t>(c)] == static_cast<int>(slotIndex)) {
            first = &instrument.zones[static_cast<std::size_t>(c)];
            break;
          }
        }
        targetsXml += chipsynthSampleTarget(static_cast<int>(slotIndex),
                                            prepared.samples[static_cast<std::size_t>(assetIndex)], *first, options);
        continue;
      }
    }
    targetsXml += "        <Target name=\"com.Plogue.Emulator.SFC|0|BA73|" + formatSlot(static_cast<int>(slotIndex)) +
                  "\">\n            <CustomData htype=\"BA73\" version=\"0\" size=\"0\" endian=\"0\" data=\"\" />\n"
                  "        </Target>\n";
  }

  // 4. Default envelope/curve slots C665|00..03.
  for (int curve = 0; curve < 4; ++curve) {
    targetsXml += "        <Target name=\"com.Plogue.Emulator.SFC|0|C665|" + formatSlot(curve) + "\">\n"
                  "            <CustomData htype=\"C665\" version=\"1\" size=\"84\" endian=\"0\" data=\"" +
                  std::string(kDefaultCurve) + "\" />\n        </Target>\n";
  }

  if (options.includeChipsynthCcMatrix) {
    xml.erase(ccEndPos, ccEndMarker.size());
    xml.erase(ccBeginPos, ccBeginMarker.size());
  } else {
    xml.erase(ccBeginPos, ccEndPos + ccEndMarker.size() - ccBeginPos);
  }
  xml.replace(xml.find(paramsMarker), paramsMarker.size(), paramsXml);
  xml.replace(xml.find(targetsMarker), targetsMarker.size(), targetsXml);
  xml.replace(xml.find(routingMarker), routingMarker.size(),
              routing.empty() ? std::string() : routing + "&#x0A;");
  xml.erase(0, xml.find_first_not_of("\xEF\xBB\xBF"));
  errno = 0;
  std::ofstream out(path, std::ios::binary);
  if (!out) {
    const int openErr = errno;
    if (error != nullptr) *error = openWriteError("chipsynth SFC output file", path, openErr);
    return false;
  }
  out.write(xml.data(), static_cast<std::streamsize>(xml.size()));
  if (!out.good()) {
    if (error != nullptr) *error = "Failed while writing the chipsynth SFC preset.";
    return false;
  }
  if (reportNotes != nullptr) *reportNotes = notes;
  return true;
}

std::string findTemplate(const std::string& configured) {
  if (!configured.empty()) return configured;
  const fs::path repoSample = driver::samplePath("chipsynth_sfc_template.fermatax");
  if (!repoSample.empty()) return base::pathText(repoSample);
  std::error_code ec;
  const fs::path legacyRepo = driver::libraryRootPath() / "export_templates" / "chipsynth_sfc_template.fermatax";
  if (fs::is_regular_file(legacyRepo, ec)) return base::pathText(legacyRepo);
  ec.clear();
  fs::path here = fs::current_path(ec);
  for (int depth = 0; depth < 8 && !ec && !here.empty(); ++depth) {
    const fs::path sampleCandidate = here / "library" / "samples" / "chipsynth_sfc_template.fermatax";
    if (fs::is_regular_file(sampleCandidate, ec)) return base::pathText(sampleCandidate);
    ec.clear();
    const fs::path legacyCandidate = here / "library" / "export_templates" / "chipsynth_sfc_template.fermatax";
    if (fs::is_regular_file(legacyCandidate, ec)) return base::pathText(legacyCandidate);
    ec.clear();
    const fs::path parent = here.parent_path();
    if (parent == here) break;
    here = parent;
  }
  return configured;
}

}  // namespace

std::vector<InstrumentGmPlacement> instrumentGmPlacements(const config::InstrumentModel& model) {
  std::vector<InstrumentGmPlacement> out;
  out.reserve(model.instruments.size());
  for (std::size_t i = 0; i < model.instruments.size(); ++i) out.push_back(InstrumentGmPlacement{static_cast<int>(i)});
  std::set<std::pair<int, int>> used;
  // First reserve every explicit, non-conflicting metadata pair exactly where the user saved it.
  for (std::size_t i = 0; i < model.instruments.size(); ++i) {
    const config::Instrument& instrument = model.instruments[i];
    InstrumentGmPlacement& placement = out[i];
    placement.drum = instrument.kind == config::InstrumentKind::Drum;
    if (placement.drum) continue;
    placement.explicitMetadata = instrument.generalMidiPatch >= 0 && instrument.generalMidiPatch <= 127;
    if (!placement.explicitMetadata) continue;
    const int preferredBank = std::clamp(instrument.generalMidiBank, 0, 127);
    const int program = instrument.generalMidiPatch;
    if (used.insert({preferredBank, program}).second) {
      placement.bank = preferredBank;
      placement.program = program;
    } else {
      bool placed = false;
      for (int bank = 0; bank <= 127; ++bank) {
        if (used.insert({bank, program}).second) {
          placement.bank = bank;
          placement.program = program;
          placement.movedForDuplicate = true;
          placed = true;
          break;
        }
      }
      if (!placed) {
        // All 128 banks carry this program: the only remaining unique placement is another program.
        for (int programCandidate = 0; programCandidate <= 127 && !placed; ++programCandidate) {
          if (programCandidate == program) continue;
          for (int bank = 0; bank <= 127; ++bank) {
            if (used.insert({bank, programCandidate}).second) {
              placement.bank = bank;
              placement.program = programCandidate;
              placement.movedForDuplicate = true;
              placed = true;
              break;
            }
          }
        }
      }
    }
  }
  // Drums live in bank 128.  Their kits get consecutive programs so they are all reachable.
  int drumProgram = 0;
  for (std::size_t i = 0; i < model.instruments.size(); ++i) {
    if (!out[i].drum) continue;
    while (drumProgram <= 127 && used.count({128, drumProgram}) != 0) ++drumProgram;
    out[i].bank = 128;
    out[i].program = std::min(drumProgram, 127);
    used.insert({128, out[i].program});
    out[i].explicitMetadata = false;
    ++drumProgram;
  }
  // Unmapped melodic instruments use their Akao program number where free, then a nearby free program.
  for (std::size_t i = 0; i < model.instruments.size(); ++i) {
    if (out[i].drum || out[i].explicitMetadata) continue;
    const int preferred = std::clamp(model.instruments[i].program, 0, 127);
    bool placed = false;
    for (int bank = 0; bank <= 127 && !placed; ++bank) {
      for (int step = 0; step <= 127; ++step) {
        const int program = (preferred + step) % 128;
        if (used.insert({bank, program}).second) {
          out[i].bank = bank;
          out[i].program = program;
          out[i].movedForDuplicate = bank != 0;
          placed = true;
          break;
        }
      }
    }
  }
  return out;
}

InstrumentExportResult exportInstruments(const std::string& destination, const config::InstrumentModel& model,
                                         const play::AkaoBank* bank,
                                         const InstrumentExportOptions& options) {
  InstrumentExportResult result;
  if (destination.empty()) {
    result.error = "No export destination was chosen.";
    return result;
  }
  InstrumentExportOptions effective = options;
  if (effective.format == InstrumentExportFormat::ChipsynthSfc) {
    effective.templatePath = findTemplate(options.templatePath);
    if (effective.templatePath.empty()) {
      result.error = "The chipsynth SFC template could not be found (expected library/samples/chipsynth_sfc_template.fermatax).";
      return result;
    }
  }
  PreparedBank prepared = prepareBank(model, bank, effective);
  result.report.insert(result.report.end(), prepared.notes.begin(), prepared.notes.end());
  if (!prepared.error.empty()) {
    result.error = prepared.error;
    return result;
  }

  std::error_code ec;
  const fs::path destPath = pathFromUtf8(destination);
  const auto ensureSingleFileDestination = [&](const fs::path& filePath) -> bool {
    std::error_code dirEc;
    if (fs::is_directory(filePath, dirEc)) {
      result.error = "The export destination '" + base::pathText(filePath) + "' is a folder, not a file.";
      return false;
    }
    const fs::path parent = filePath.parent_path();
    if (!parent.empty()) {
      dirEc.clear();
      fs::create_directories(parent, dirEc);
      if (dirEc) {
        result.error = "Could not create the export output directory '" + base::pathText(parent) + "' (" +
                       dirEc.message() + ").";
        return false;
      }
    }
    return true;
  };
  if (effective.format == InstrumentExportFormat::Sf2) {
    if (!ensureSingleFileDestination(destPath)) return result;
    if (writeSf2File(destPath, prepared, effective, &result.error)) {
      result.ok = true;
      result.files.push_back(base::pathText(destPath));
    }
  } else if (effective.format == InstrumentExportFormat::Sfz) {
    const bool individual = effective.instrumentIndex >= 0;
    fs::path sfzDirectory;
    fs::path sampleDirectory;
    std::string relativeSampleDirectory;
    if (individual) {
      if (!ensureSingleFileDestination(destPath)) return result;
      sfzDirectory = destPath.parent_path();
      const fs::path sampleDir = sfzDirectory / (base::pathText(destPath.stem()) + ".samples");
      sampleDirectory = sampleDir;
      relativeSampleDirectory = base::pathText(sampleDir.filename());
      fs::create_directories(sampleDirectory, ec);
    } else {
      sfzDirectory = destPath;
      sampleDirectory = sfzDirectory / "samples";
      relativeSampleDirectory = "samples";
      fs::create_directories(sampleDirectory, ec);
    }
    if (ec) {
      result.error = "Could not create the SFZ sample directory '" + base::pathText(sampleDirectory) + "' (" +
                     ec.message() + ").";
      return result;
    }
    for (const PreparedSample& asset : prepared.samples) {
      const fs::path wav = sampleDirectory / (asset.fileStem + ".wav");
      if (!writeWav(wav, asset.pcm, &result.error)) return result;
      result.files.push_back(base::pathText(wav));
    }
    for (std::size_t i = 0; i < prepared.instruments.size(); ++i) {
      const PreparedInstrument& instrument = prepared.instruments[i];
      fs::path file;
      if (individual) {
        file = destPath;
      } else {
        const std::string name = formatProgram(instrument.placement.program) + "_" +
                                 formatProgram(instrument.placement.bank) + "_" +
                                 formatProgram(instrument.modelIndex) + "_" + slug(instrument.name);
        file = sfzDirectory / (name + ".sfz");
      }
      if (!writeSfzFile(file, instrument, prepared, relativeSampleDirectory, effective, &result.error)) return result;
      result.files.push_back(base::pathText(file));
      result.report.push_back("SFZ " + base::pathText(file.filename()) + ": " + instrument.name + " (" +
                              std::to_string(instrument.zones.size()) + " zone(s), GM bank " +
                              std::to_string(instrument.placement.bank) + ", program " +
                              std::to_string(instrument.placement.program) + ")");
    }
    result.ok = true;
  } else if (effective.format == InstrumentExportFormat::ChipsynthSfc) {
    const bool individual = effective.instrumentIndex >= 0;
    fs::path directory;
    if (individual) {
      if (!ensureSingleFileDestination(destPath)) return result;
      directory = destPath.parent_path();
    } else {
      directory = destPath;
      fs::create_directories(directory, ec);
      if (ec) {
        result.error = "Could not create the chipsynth SFC output directory '" + base::pathText(directory) +
                       "' (" + ec.message() + ").";
        return result;
      }
    }
    for (std::size_t i = 0; i < prepared.instruments.size(); ++i) {
      const PreparedInstrument& instrument = prepared.instruments[i];
      fs::path file;
      if (individual) {
        file = destPath;
      } else {
        const std::string name = formatProgram(instrument.modelIndex) + "_" + slug(instrument.name);
        file = directory / (name + ".fermatax");
      }
      std::vector<std::string> sfcNotes;
      if (!writeChipsynthPreset(file, prepared, instrument, effective, &sfcNotes, &result.error)) return result;
      result.files.push_back(base::pathText(file));
      result.report.push_back("chipsynth SFC " + base::pathText(file.filename()) + ": " + instrument.name + " (" +
                              std::to_string(std::min<int>(static_cast<int>(instrument.zones.size()), 8)) +
                              " channel(s))");
      result.report.insert(result.report.end(), sfcNotes.begin(), sfcNotes.end());
      if (instrument.zones.size() > 8) {
        result.report.push_back("  limit: 8 chipsynth SFC channels; " +
                                std::to_string(instrument.zones.size() - 8) + " key zone(s) were omitted.");
      }
    }
    result.ok = true;
  }
  if (!result.ok && result.error.empty()) result.error = "The instrument export did not produce a file.";
  return result;
}

}  // namespace akseq::exporter
