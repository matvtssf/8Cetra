// Akao Sequencer — SoundFont 2 (SF2) library reader (docs/153 §153.7).
//
// The RIFF walk is deliberately strict about structure and forgiving about content: every index is bounds
// checked, a malformed file fails with one sentence, and every approximation is counted in the report
// (stereo downmix, truncated sample ranges, skipped types) rather than silently dropped.

#include "akseq/sf2/sf2_import.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

namespace akseq::sf2 {
namespace {

struct ChunkRef {
  std::uint32_t offset = 0;  // payload start in the file
  std::uint32_t size = 0;
};

bool inRange(const std::vector<std::uint8_t>& bytes, std::uint64_t offset, std::uint64_t size) {
  return offset + size <= bytes.size();
}

std::uint16_t readU16(const std::vector<std::uint8_t>& bytes, std::size_t offset) {
  return static_cast<std::uint16_t>(bytes[offset] | (bytes[offset + 1] << 8));
}

std::uint32_t readU32(const std::vector<std::uint8_t>& bytes, std::size_t offset) {
  return static_cast<std::uint32_t>(bytes[offset]) |
         (static_cast<std::uint32_t>(bytes[offset + 1]) << 8) |
         (static_cast<std::uint32_t>(bytes[offset + 2]) << 16) |
         (static_cast<std::uint32_t>(bytes[offset + 3]) << 24);
}

std::int8_t readI8(const std::vector<std::uint8_t>& bytes, std::size_t offset) {
  return static_cast<std::int8_t>(bytes[offset]);
}

std::string readName(const std::vector<std::uint8_t>& bytes, std::size_t offset, std::size_t length) {
  std::string out;
  out.reserve(length);
  for (std::size_t i = 0; i < length; ++i) {
    const char c = static_cast<char>(bytes[offset + i]);
    if (c == '\0') break;
    out.push_back(c);
  }
  return out;
}

std::string fourCC(const std::vector<std::uint8_t>& bytes, std::size_t offset) {
  if (!inRange(bytes, offset, 4)) return {};
  return std::string(reinterpret_cast<const char*>(bytes.data() + offset), 4);
}

// Walk one RIFF list's direct children. `begin`/`end` bound the list BODY (after the 4-byte list type).
void walkChunks(const std::vector<std::uint8_t>& bytes, std::size_t begin, std::size_t end,
                const std::function<void(const std::string&, ChunkRef)>& visit,
                std::string* error) {
  std::size_t offset = begin;
  while (offset + 8 <= end) {
    const std::string tag = fourCC(bytes, offset);
    const std::uint32_t size = readU32(bytes, offset + 4);
    const std::size_t payload = offset + 8;
    if (!inRange(bytes, payload, size) || payload + size > end) {
      if (error != nullptr) *error = "Malformed SF2: chunk '" + tag + "' runs past its list";
      return;
    }
    visit(tag, ChunkRef{static_cast<std::uint32_t>(payload), size});
    offset = payload + size + (size & 1u);
  }
}

std::string formatKiB(std::size_t bytes) {
  std::ostringstream out;
  out << (static_cast<double>(bytes) / 1024.0);
  std::string text = out.str();
  const std::size_t dot = text.find('.');
  if (dot != std::string::npos) text = text.substr(0, dot + 2);
  return text + " KiB";
}

struct Header {
  std::string tags[9];  // phdr pbag pmod pgen inst ibag imod igen shdr
};

}  // namespace

config::InstrumentModel buildInstrumentModel(const Sf2File& file) {
  config::InstrumentModel model;
  model.samples.reserve(file.samples.size());
  for (std::size_t i = 0; i < file.samples.size(); ++i) {
    const Sf2Sample& source = file.samples[i];
    config::Sample sample;
    sample.id = static_cast<int>(i);
    sample.name = source.name.empty() ? ("Sample " + std::to_string(i)) : source.name;
    sample.source = file.name;
    sample.unityKey = source.unityKey;
    sample.fineTuneCents = source.fineTuneCents;
    model.samples.push_back(std::move(sample));
  }

  int nextProgram = 0;
  int drumPieces = 0;
  for (const Sf2Preset& preset : file.presets) {
    if (preset.bank == 128) {
      // Percussion: ONE MODEL INSTRUMENT PER KEYED PIECE, the same shape the MIDI importer resolves on
      // channel 10 and the SF2 exporter writes back out (a kit is keys, not one transposing instrument).
      std::vector<int> createdNotes;
      for (const Sf2PresetZone& zone : preset.zones) {
        if (zone.instrumentIndex < 0 ||
            static_cast<std::size_t>(zone.instrumentIndex) >= file.instruments.size()) {
          continue;
        }
        const Sf2Instrument& instrument = file.instruments[static_cast<std::size_t>(zone.instrumentIndex)];
        for (const Sf2Zone& sfZone : instrument.zones) {
          if (sfZone.sampleIndex < 0 ||
              static_cast<std::size_t>(sfZone.sampleIndex) >= file.samples.size()) {
            continue;
          }
          const int low = std::max({zone.keyLow, sfZone.keyLow, 35});
          const int high = std::min({zone.keyHigh, sfZone.keyHigh, 81});
          for (int note = low; note <= high; ++note) {
            if (std::find(createdNotes.begin(), createdNotes.end(), note) != createdNotes.end()) continue;
            createdNotes.push_back(note);
            config::Instrument piece;
            piece.program = nextProgram++;
            piece.name = preset.name + " " + std::to_string(note);
            piece.source = file.name;
            piece.kind = config::InstrumentKind::Drum;
            piece.drumNote = note;
            piece.generalMidiPatch = -1;
            piece.generalMidiBank = 128;
            piece.samples.push_back(sfZone.sampleIndex);
            config::InstrumentRegion region;
            region.lowKey = note;
            region.highKey = note;
            region.sample = sfZone.sampleIndex;
            piece.regions.push_back(region);
            model.instruments.push_back(std::move(piece));
            ++drumPieces;
          }
        }
      }
      continue;
    }
    config::Instrument instrument;
    instrument.program = nextProgram++;
    instrument.name = preset.name.empty() ? ("Preset " + std::to_string(preset.program)) : preset.name;
    instrument.source = file.name;
    instrument.generalMidiPatch = preset.program;
    instrument.generalMidiBank = preset.bank;
    std::vector<int> assigned;
    for (const Sf2PresetZone& zone : preset.zones) {
      if (zone.instrumentIndex < 0 ||
          static_cast<std::size_t>(zone.instrumentIndex) >= file.instruments.size()) {
        continue;
      }
      const Sf2Instrument& sfInstrument =
          file.instruments[static_cast<std::size_t>(zone.instrumentIndex)];
      for (const Sf2Zone& sfZone : sfInstrument.zones) {
        if (sfZone.sampleIndex < 0 ||
            static_cast<std::size_t>(sfZone.sampleIndex) >= file.samples.size()) {
          continue;
        }
        if (std::find(assigned.begin(), assigned.end(), sfZone.sampleIndex) == assigned.end()) {
          assigned.push_back(sfZone.sampleIndex);
        }
        config::InstrumentRegion region;
        region.lowKey = std::clamp(zone.keyLow, 0, 127);
        region.highKey = std::clamp(std::max(zone.keyHigh, region.lowKey), 0, 127);
        region.sample = sfZone.sampleIndex;
        instrument.regions.push_back(region);
      }
    }
    instrument.samples = std::move(assigned);
    model.instruments.push_back(std::move(instrument));
  }

  // A file with no presets is still usable: its instruments become programs in file order.
  if (model.instruments.empty()) {
    for (std::size_t i = 0; i < file.instruments.size(); ++i) {
      config::Instrument instrument;
      instrument.program = static_cast<int>(i);
      instrument.name = file.instruments[i].name.empty()
                            ? ("Instrument " + std::to_string(i))
                            : file.instruments[i].name;
      instrument.source = file.name;
      for (const Sf2Zone& zone : file.instruments[i].zones) {
        if (zone.sampleIndex < 0 ||
            static_cast<std::size_t>(zone.sampleIndex) >= file.samples.size()) {
          continue;
        }
        if (std::find(instrument.samples.begin(), instrument.samples.end(), zone.sampleIndex) ==
            instrument.samples.end()) {
          instrument.samples.push_back(zone.sampleIndex);
        }
        config::InstrumentRegion region;
        region.lowKey = zone.keyLow;
        region.highKey = std::max(zone.keyHigh, zone.keyLow);
        region.sample = zone.sampleIndex;
        instrument.regions.push_back(region);
      }
      model.instruments.push_back(std::move(instrument));
    }
  }
  return model;
}

std::optional<Sf2ImportResult> parseSf2Bytes(const std::vector<std::uint8_t>& bytes,
                                             std::string* error) {
  auto fail = [error](std::string message) -> std::optional<Sf2ImportResult> {
    if (error != nullptr) *error = std::move(message);
    return std::nullopt;
  };
  if (bytes.size() < 12 || fourCC(bytes, 0) != "RIFF" || fourCC(bytes, 8) != "sfbk") {
    return fail("Not an SF2 file: missing RIFF/sfbk header");
  }
  const std::uint32_t riffSize = readU32(bytes, 4);
  const std::size_t riffEnd =
      std::min<std::size_t>(bytes.size(), static_cast<std::size_t>(riffSize) + 8);

  std::map<std::string, ChunkRef> pdta;  // one entry per chunk tag (the last one wins; SF2 has one each)
  ChunkRef smpl;
  std::string libraryName;
  bool haveInfo = false;
  bool haveSdta = false;
  bool havePdta = false;
  std::string scanError;

  std::size_t offset = 12;
  while (offset + 8 <= riffEnd) {
    const std::string tag = fourCC(bytes, offset);
    const std::uint32_t size = readU32(bytes, offset + 4);
    const std::size_t payload = offset + 8;
    if (!inRange(bytes, payload, size) || payload + size > riffEnd) {
      return fail("Malformed SF2: top-level chunk '" + tag + "' runs past the file");
    }
    if (tag == "LIST" && size >= 4) {
      const std::string listType = fourCC(bytes, payload);
      if (listType == "INFO") {
        haveInfo = true;
        walkChunks(bytes, payload + 4, payload + size,
                   [&](const std::string& subTag, ChunkRef ref) {
                     if (subTag == "INAM" && ref.size > 0) {
                       libraryName = readName(bytes, ref.offset, std::min<std::uint32_t>(ref.size, 20));
                     }
                   },
                   &scanError);
      } else if (listType == "sdta") {
        haveSdta = true;
        walkChunks(bytes, payload + 4, payload + size,
                   [&](const std::string& subTag, ChunkRef ref) {
                     if (subTag == "smpl") smpl = ref;
                   },
                   &scanError);
      } else if (listType == "pdta") {
        havePdta = true;
        walkChunks(bytes, payload + 4, payload + size,
                   [&](const std::string& subTag, ChunkRef ref) {
                     if (subTag == "phdr" || subTag == "pbag" || subTag == "pmod" ||
                         subTag == "pgen" || subTag == "inst" || subTag == "ibag" ||
                         subTag == "imod" || subTag == "igen" || subTag == "shdr") {
                       pdta[subTag] = ref;
                     }
                   },
                   &scanError);
      }
    }
    if (!scanError.empty()) return fail(scanError);
    offset = payload + size + (size & 1u);
  }
  if (!havePdta) return fail("Malformed SF2: no pdta list (no instrument data)");
  for (const char* required : {"phdr", "pbag", "pgen", "inst", "ibag", "igen", "shdr"}) {
    if (pdta.find(required) == pdta.end()) {
      return fail(std::string("Malformed SF2: missing required chunk '") + required + "'");
    }
  }
  (void)haveInfo;
  (void)haveSdta;

  Sf2ImportResult result;
  result.file.name = !libraryName.empty() ? libraryName : "soundfont";
  std::vector<std::string> losses;
  int stereoDownmixed = 0;
  int skippedTypes = 0;
  int truncatedRanges = 0;

  // ---- samples (shdr + the smpl payload) ----------------------------------------------------------
  const ChunkRef shdr = pdta["shdr"];
  if (shdr.size < 46 || shdr.size % 46 != 0) {
    return fail("Malformed SF2: shdr size is not a whole number of 46-byte records");
  }
  const std::size_t sampleRecords = shdr.size / 46;
  if (sampleRecords == 0) return fail("Malformed SF2: no sample headers");
  const std::uint32_t pcmFrames = smpl.size / 2;
  constexpr std::size_t kMaxTotalPcmBytes = 512ull * 1024ull * 1024ull;
  for (std::size_t i = 0; i + 1 < sampleRecords; ++i) {
    const std::size_t record = shdr.offset + i * 46;
    Sf2Sample sample;
    sample.name = readName(bytes, record, 20);
    const std::uint32_t start = readU32(bytes, record + 20);
    const std::uint32_t end = readU32(bytes, record + 24);
    const std::uint32_t startLoop = readU32(bytes, record + 28);
    const std::uint32_t endLoop = readU32(bytes, record + 32);
    sample.sampleRate = readU32(bytes, record + 36);
    if (sample.sampleRate == 0) sample.sampleRate = 44100;
    sample.unityKey = static_cast<int>(bytes[record + 40]);
    sample.fineTuneCents = static_cast<int>(readI8(bytes, record + 41));
    const std::uint16_t sampleType = readU16(bytes, record + 44);
    if (start >= end || start >= pcmFrames) {
      ++truncatedRanges;
      continue;
    }
    const std::uint32_t clampedEnd = std::min(end, pcmFrames);
    if (clampedEnd != end) ++truncatedRanges;
    const bool stereo = sampleType != 1;
    const std::size_t frameCount = static_cast<std::size_t>(clampedEnd - start);
    const std::size_t decodedFrames = stereo ? (frameCount / 2u) : frameCount;
    const std::size_t decodedBytes = decodedFrames * sizeof(std::int16_t);
    if (decodedBytes > kMaxTotalPcmBytes || result.pcmBytes > kMaxTotalPcmBytes - decodedBytes) {
      return fail("Malformed SF2: total decoded PCM exceeds the 512 MiB limit");
    }
    if (stereo) {
      ++stereoDownmixed;
      for (std::uint32_t frame = start; frame + 1 < clampedEnd; frame += 2) {
        const std::int16_t left = static_cast<std::int16_t>(readU16(bytes, smpl.offset + frame * 2));
        const std::int16_t right =
            static_cast<std::int16_t>(readU16(bytes, smpl.offset + (frame + 1) * 2));
        sample.pcm.push_back(static_cast<std::int16_t>((static_cast<int>(left) + right) / 2));
      }
    } else {
      for (std::uint32_t frame = start; frame < clampedEnd; ++frame) {
        sample.pcm.push_back(static_cast<std::int16_t>(readU16(bytes, smpl.offset + frame * 2)));
      }
      if (sampleType != 1) ++skippedTypes;
    }
    if (endLoop > startLoop && endLoop <= clampedEnd && startLoop >= start && !sample.pcm.empty()) {
      sample.loop = true;
      sample.loopStart = (startLoop - start) / (stereo ? 2u : 1u);
      sample.loopEnd = (endLoop - start) / (stereo ? 2u : 1u);
      if (sample.loopEnd > sample.pcm.size()) {
        sample.loopEnd = static_cast<std::uint32_t>(sample.pcm.size());
      }
    }
    result.pcmBytes += sample.pcm.size() * sizeof(std::int16_t);
    result.file.samples.push_back(std::move(sample));
  }
  // The terminal EOS record is ignored (name "EOS", all-zero fields).

  // ---- instruments (inst/ibag/igen) ----------------------------------------------------------------
  const ChunkRef inst = pdta["inst"];
  const ChunkRef ibag = pdta["ibag"];
  const ChunkRef igen = pdta["igen"];
  if (inst.size < 22 || inst.size % 22 != 0 || ibag.size < 4 || ibag.size % 4 != 0 ||
      igen.size < 4 || igen.size % 4 != 0) {
    return fail("Malformed SF2: inst/ibag/igen record sizes are not whole records");
  }
  const std::size_t instCount = inst.size / 22;
  const std::size_t ibagCount = ibag.size / 4;
  const std::size_t igenCount = igen.size / 4;
  auto u16At = [&](const ChunkRef& chunk, std::size_t offsetInChunk) {
    return static_cast<std::size_t>(readU16(bytes, chunk.offset + offsetInChunk));
  };
  for (std::size_t i = 0; i + 1 < instCount; ++i) {
    Sf2Instrument instrument;
    instrument.name = readName(bytes, inst.offset + i * 22, 20);
    const std::size_t firstBag = u16At(inst, i * 22 + 20);
    const std::size_t lastBag = u16At(inst, (i + 1) * 22 + 20);
    if (firstBag >= lastBag || lastBag > ibagCount) continue;
    for (std::size_t bagEntry = firstBag; bagEntry < lastBag && bagEntry + 1 < ibagCount; ++bagEntry) {
      const std::size_t firstGen = u16At(ibag, bagEntry * 4);
      const std::size_t lastGen = u16At(ibag, (bagEntry + 1) * 4);
      if (firstGen >= lastGen || lastGen > igenCount) continue;
      Sf2Zone zone;
      for (std::size_t gen = firstGen; gen < lastGen; ++gen) {
        const std::uint16_t oper = readU16(bytes, igen.offset + gen * 4);
        const std::uint16_t amount = readU16(bytes, igen.offset + gen * 4 + 2);
        switch (oper) {
          case 43:  // keyRange
            zone.keyLow = amount & 0xFF;
            zone.keyHigh = (amount >> 8) & 0xFF;
            if (zone.keyLow > zone.keyHigh) std::swap(zone.keyLow, zone.keyHigh);
            break;
          case 58:  // overridingRootKey
            zone.rootKey = amount;
            break;
          case 53:  // sampleID
            zone.sampleIndex = amount;
            break;
          default:
            break;
        }
      }
      if (zone.sampleIndex >= 0 &&
          static_cast<std::size_t>(zone.sampleIndex) < result.file.samples.size()) {
        instrument.zones.push_back(zone);
      }
    }
    result.file.instruments.push_back(std::move(instrument));
  }

  // ---- presets (phdr/pbag/pgen) --------------------------------------------------------------------
  const ChunkRef phdr = pdta["phdr"];
  const ChunkRef pbag = pdta["pbag"];
  const ChunkRef pgen = pdta["pgen"];
  if (phdr.size < 38 || phdr.size % 38 != 0 || pbag.size < 4 || pbag.size % 4 != 0 ||
      pgen.size < 4 || pgen.size % 4 != 0) {
    return fail("Malformed SF2: phdr/pbag/pgen record sizes are not whole records");
  }
  const std::size_t phdrCount = phdr.size / 38;
  const std::size_t pbagCount = pbag.size / 4;
  const std::size_t pgenCount = pgen.size / 4;
  for (std::size_t i = 0; i + 1 < phdrCount; ++i) {
    Sf2Preset preset;
    const std::size_t record = phdr.offset + i * 38;
    preset.name = readName(bytes, record, 20);
    preset.program = readU16(bytes, record + 20);
    preset.bank = readU16(bytes, record + 22);
    const std::size_t firstBag = u16At(phdr, i * 38 + 24);
    const std::size_t lastBag = u16At(phdr, (i + 1) * 38 + 24);
    if (firstBag >= lastBag || lastBag > pbagCount) continue;
    for (std::size_t bagEntry = firstBag; bagEntry < lastBag && bagEntry + 1 < pbagCount; ++bagEntry) {
      const std::size_t firstGen = u16At(pbag, bagEntry * 4);
      const std::size_t lastGen = u16At(pbag, (bagEntry + 1) * 4);
      if (firstGen >= lastGen || lastGen > pgenCount) continue;
      Sf2PresetZone zone;
      for (std::size_t gen = firstGen; gen < lastGen; ++gen) {
        const std::uint16_t oper = readU16(bytes, pgen.offset + gen * 4);
        const std::uint16_t amount = readU16(bytes, pgen.offset + gen * 4 + 2);
        if (oper == 43) {  // keyRange
          zone.keyLow = amount & 0xFF;
          zone.keyHigh = (amount >> 8) & 0xFF;
          if (zone.keyLow > zone.keyHigh) std::swap(zone.keyLow, zone.keyHigh);
        } else if (oper == 41) {  // instrument
          zone.instrumentIndex = amount;
        }
      }
      if (zone.instrumentIndex >= 0 &&
          static_cast<std::size_t>(zone.instrumentIndex) < result.file.instruments.size()) {
        preset.zones.push_back(zone);
      }
    }
    result.file.presets.push_back(std::move(preset));
  }

  // ---- the editable model + the report -------------------------------------------------------------
  result.model = buildInstrumentModel(result.file);
  if (stereoDownmixed > 0) {
    losses.push_back("sample downmix: " + std::to_string(stereoDownmixed) +
                     " stereo sample(s) averaged to mono");
  }
  if (skippedTypes > 0) {
    losses.push_back("sample types: " + std::to_string(skippedTypes) +
                     " non-mono/stereo sample type(s) read as mono");
  }
  if (truncatedRanges > 0) {
    losses.push_back("sample ranges: " + std::to_string(truncatedRanges) +
                     " sample(s) had a range past the PCM data and were clamped");
  }
  int drumPieces = 0;
  for (const auto& instrument : result.model.instruments) {
    if (instrument.kind == config::InstrumentKind::Drum) ++drumPieces;
  }
  int beyondProgram = 0;
  for (const auto& instrument : result.model.instruments) {
    if (instrument.program > 127) ++beyondProgram;
  }
  std::ostringstream summary;
  summary << "sound library: " << result.file.name << " — " << result.file.samples.size()
          << " sample(s), " << formatKiB(result.pcmBytes) << " PCM, " << result.file.presets.size()
          << " preset(s), " << result.file.instruments.size() << " instrument(s), " << drumPieces
          << " drum piece(s)";
  result.report.push_back(summary.str());
  // BUDGET (docs/153 §153.7): the whole point of a sound library is knowing whether it can reach the
  // target. AKAO samples are PSX ADPCM: 16 bytes per 28-sample block, so this is an estimate of the SPU RAM
  // the library would occupy once its PCM is encoded — the real encoder is not part of this import.
  {
    constexpr std::size_t kSpuRamBytes = 512 * 1024;
    const std::size_t bankPcmFrames = result.pcmBytes / sizeof(std::int16_t);
    const std::size_t adpcmBytes = ((bankPcmFrames + 27) / 28) * 16;
    std::ostringstream budget;
    budget << "budget: about " << formatKiB(adpcmBytes) << " as PSX ADPCM ("
           << (100.0 * static_cast<double>(adpcmBytes) / static_cast<double>(kSpuRamBytes))
           << "% of the 512 KiB SPU RAM)";
    if (adpcmBytes > kSpuRamBytes) budget << " — the library does not fit the target's sample RAM";
    result.report.push_back(budget.str());
  }
  result.report.push_back(
      "sound library note: SF2 PCM is kept as a 16-bit mono library; playback through the AKAO sample "
      "bank is not wired yet, so this import feeds names, GM patch matching and the stored bank");
  for (const std::string& loss : losses) result.report.push_back(loss);
  if (beyondProgram > 0) {
    result.report.push_back("programs: " + std::to_string(beyondProgram) +
                            " instrument(s) use a program index above 127; an AKAO program byte wraps");
  }
  // Keep the bytes: the `.8CT` project embeds the full SoundFont (docs/155), so this must not be a parse-only
  // result that forgets its source.
  result.sourceBytes = bytes;
  return result;
}

std::optional<Sf2ImportResult> importSf2File(const std::string& path, std::string* error) {
  constexpr std::uintmax_t kMaxSf2FileBytes = 512ull * 1024ull * 1024ull;
  std::error_code ec;
  const std::uintmax_t fileSize = std::filesystem::file_size(std::filesystem::path(path), ec);
  if (ec) {
    if (error != nullptr) *error = "Failed to open SF2 file: " + path;
    return std::nullopt;
  }
  if (fileSize > kMaxSf2FileBytes) {
    if (error != nullptr) *error = "SF2 file exceeds the 512 MiB size limit: " + path;
    return std::nullopt;
  }
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    if (error != nullptr) *error = "Failed to open SF2 file: " + path;
    return std::nullopt;
  }
  std::vector<std::uint8_t> bytes(static_cast<std::size_t>(fileSize));
  if (fileSize > 0 && !in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(fileSize))) {
    if (error != nullptr) *error = "Failed to read SF2 file: " + path;
    return std::nullopt;
  }
  auto result = parseSf2Bytes(bytes, error);
  if (result.has_value()) {
    result->report.insert(result->report.begin(), "file: " + path);
  }
  return result;
}

}  // namespace akseq::sf2
