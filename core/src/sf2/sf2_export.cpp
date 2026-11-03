// Akao Sequencer — SoundFont 2 (SF2) Exporter.
// Open-source permissive implementation conforming to SoundFont 2.04 specification.

#include "akseq/sf2/sf2_export.h"
#include "akseq/chip/spu_adpcm.h"
#include "akseq/config/instrument_model.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace akseq::sf2 {
namespace {

// THE DRUM BANK. SoundFont 2 keeps percussion in its own BANK: bank 128, program 0, and a MIDI player
// sends a note on channel 10 with no program change at all. Every note 35..81 must have a preset ZONE
// that names the instrument to play for that one key, because the KEY is the kit piece -- a melodic
// preset's single zone answers every key with the same instrument transposed, which for a kit is
// exactly wrong.
constexpr std::uint16_t kSf2DrumBank = 128;
constexpr int kSf2DrumNoteFirst = 35;
constexpr int kSf2DrumNoteLast = 81;

void writeU16LE(std::vector<std::uint8_t>& buf, std::uint16_t val) {
  buf.push_back(static_cast<std::uint8_t>(val & 0xFF));
  buf.push_back(static_cast<std::uint8_t>((val >> 8) & 0xFF));
}

void writeU32LE(std::vector<std::uint8_t>& buf, std::uint32_t val) {
  buf.push_back(static_cast<std::uint8_t>(val & 0xFF));
  buf.push_back(static_cast<std::uint8_t>((val >> 8) & 0xFF));
  buf.push_back(static_cast<std::uint8_t>((val >> 16) & 0xFF));
  buf.push_back(static_cast<std::uint8_t>((val >> 24) & 0xFF));
}

void writeChunk(std::vector<std::uint8_t>& out, const char tag[4], const std::vector<std::uint8_t>& data) {
  out.push_back(tag[0]);
  out.push_back(tag[1]);
  out.push_back(tag[2]);
  out.push_back(tag[3]);
  writeU32LE(out, static_cast<std::uint32_t>(data.size()));
  out.insert(out.end(), data.begin(), data.end());
  if (data.size() & 1) {
    out.push_back(0);  // 2-byte word pad
  }
}

void writeList(std::vector<std::uint8_t>& out, const char listType[4], const std::vector<std::uint8_t>& listBody) {
  out.push_back('L');
  out.push_back('I');
  out.push_back('S');
  out.push_back('T');
  writeU32LE(out, static_cast<std::uint32_t>(4 + listBody.size()));
  out.push_back(listType[0]);
  out.push_back(listType[1]);
  out.push_back(listType[2]);
  out.push_back(listType[3]);
  out.insert(out.end(), listBody.begin(), listBody.end());
  if ((4 + listBody.size()) & 1) {
    out.push_back(0);
  }
}

void writeFixedString(std::vector<std::uint8_t>& buf, const std::string& str, std::size_t len) {
  for (std::size_t i = 0; i < len; ++i) {
    if (i < str.size()) {
      buf.push_back(static_cast<std::uint8_t>(str[i]));
    } else {
      buf.push_back(0);
    }
  }
}

struct DecodedSample {
  std::string name;
  std::vector<std::int16_t> pcm;
  std::uint32_t loopStart = 0;
  std::uint32_t loopEnd = 0;
  bool loopRepeat = false;
  int unityKey = 72;
  int fineTuneCents = 0;
};

DecodedSample decodeArticulation(const play::AkaoBank& bank, std::size_t index, const std::string& name) {
  DecodedSample res;
  res.name = name;
  if (index >= bank.articulations.size()) return res;

  const auto& art = bank.articulations[index];
  res.unityKey = art.unityKey;
  res.fineTuneCents = art.fineTuneCents;

  const auto* coll = bank.collectionForArticulation(index);
  const std::uint8_t* sampleData = coll ? coll->samples.data() : bank.samples.data();
  const std::size_t sampleSize = coll ? coll->samples.size() : bank.samples.size();
  const std::uint32_t spuDest = coll ? coll->spuDest : bank.spuDest;

  if (sampleData == nullptr || sampleSize == 0 || art.spuStart < spuDest) return res;
  const std::size_t offset = art.spuStart - spuDest;
  if (offset >= sampleSize) return res;

  std::size_t end = sampleSize;
  if (coll != nullptr) {
    for (std::size_t i = 0; i < coll->articulations.size(); ++i) {
      const auto& other = coll->articulations[i];
      if (other.spuStart <= art.spuStart || other.spuStart < coll->spuDest) continue;
      const std::size_t candidate = other.spuStart - coll->spuDest;
      if (candidate < end) end = candidate;
    }
  } else {
    for (std::size_t i = 0; i < bank.articulations.size(); ++i) {
      if (i == index) continue;
      const auto& other = bank.articulations[i];
      if (other.spuStart <= art.spuStart || other.spuStart < bank.spuDest) continue;
      const std::size_t candidate = other.spuStart - bank.spuDest;
      if (candidate < end) end = candidate;
    }
  }

  akseq::chip::spu::History history;
  int waveLoopEnd = -1;
  bool waveLoopRepeat = false;

  for (std::size_t pos = offset; pos + akseq::chip::spu::kBlockBytes <= end && res.pcm.size() < 1000000;
       pos += akseq::chip::spu::kBlockBytes) {
    akseq::chip::spu::Block block;
    akseq::chip::spu::decodeBlock(sampleData + pos, block, history);
    for (const std::int16_t val : block.samples) res.pcm.push_back(val);
    if (block.loopEnd) {
      waveLoopEnd = static_cast<int>(res.pcm.size());
      waveLoopRepeat = block.loopRepeat;
      break;
    }
  }

  if (waveLoopEnd >= 0) {
    const std::size_t loopBytes = art.spuLoop >= art.spuStart ? art.spuLoop - art.spuStart : 0;
    const int loopSample =
        static_cast<int>(loopBytes / akseq::chip::spu::kBlockBytes * akseq::chip::spu::kSamplesPerBlock);
    res.loopStart = static_cast<std::uint32_t>(std::clamp(loopSample, 0, waveLoopEnd));
    res.loopEnd = static_cast<std::uint32_t>(waveLoopEnd);
    res.loopRepeat = waveLoopRepeat;
  } else {
    res.loopStart = 0;
    res.loopEnd = static_cast<std::uint32_t>(res.pcm.size());
    res.loopRepeat = false;
  }

  return res;
}

}  // namespace

bool exportSf2(const std::string& path,
               const play::AkaoBank& bank,
               const config::InstrumentModel& model,
               std::string* error) {
  if (bank.empty()) {
    if (error) *error = "Cannot export SF2: bank is empty";
    return false;
  }

  std::ofstream out(path, std::ios::binary);
  if (!out) {
    if (error) *error = "Failed to open output file: " + path;
    return false;
  }

  const std::size_t artCount = bank.articulationCount();
  std::vector<DecodedSample> samples;
  samples.reserve(artCount);

  for (std::size_t i = 0; i < artCount; ++i) {
    std::string sampleName = model.labelForSample(static_cast<int>(i));
    samples.push_back(decodeArticulation(bank, i, sampleName));
  }

  // 1. Build INFO list
  std::vector<std::uint8_t> infoBody;
  {
    std::vector<std::uint8_t> ifil{2, 0, 4, 0};  // v2.04
    writeChunk(infoBody, "ifil", ifil);

    std::vector<std::uint8_t> isng{'E', 'M', 'U', '8', '0', '0', '0', 0};
    writeChunk(infoBody, "isng", isng);

    std::vector<std::uint8_t> inam;
    writeFixedString(inam, "Akao Sequencer Bank", 20);
    writeChunk(infoBody, "INAM", inam);
  }

  // 2. Build sdta list (PCM audio)
  std::vector<std::uint8_t> sdtaBody;
  std::vector<std::uint8_t> smplChunk;

  struct SampleBounds {
    std::uint32_t startWord = 0;
    std::uint32_t endWord = 0;
    std::uint32_t startLoopWord = 0;
    std::uint32_t endLoopWord = 0;
  };
  std::vector<SampleBounds> bounds;
  bounds.reserve(samples.size());

  std::uint32_t currentSampleWord = 0;
  for (const auto& s : samples) {
    SampleBounds b;
    b.startWord = currentSampleWord;
    b.endWord = currentSampleWord + static_cast<std::uint32_t>(s.pcm.size());
    b.startLoopWord = b.startWord + s.loopStart;
    b.endLoopWord = b.startWord + s.loopEnd;

    for (const std::int16_t sampleVal : s.pcm) {
      writeU16LE(smplChunk, static_cast<std::uint16_t>(sampleVal));
    }
    // 46 zero samples padding required by SF2 2.04
    for (int p = 0; p < 46; ++p) {
      writeU16LE(smplChunk, 0);
    }

    currentSampleWord += static_cast<std::uint32_t>(s.pcm.size() + 46);
    bounds.push_back(b);
  }

  writeChunk(sdtaBody, "smpl", smplChunk);

  // 3. Build pdta list
  std::vector<std::uint8_t> pdtaBody;
  {
    // shdr (sample headers)
    std::vector<std::uint8_t> shdrChunk;
    for (std::size_t i = 0; i < samples.size(); ++i) {
      const auto& s = samples[i];
      const auto& b = bounds[i];

      writeFixedString(shdrChunk, s.name, 20);
      writeU32LE(shdrChunk, b.startWord);
      writeU32LE(shdrChunk, b.endWord);
      writeU32LE(shdrChunk, b.startLoopWord);
      writeU32LE(shdrChunk, b.endLoopWord);
      writeU32LE(shdrChunk, 44100);                         // dwSampleRate
      shdrChunk.push_back(static_cast<std::uint8_t>(s.unityKey));  // byOriginalPitch
      shdrChunk.push_back(static_cast<std::uint8_t>(s.fineTuneCents));  // chPitchCorrection
      writeU16LE(shdrChunk, 0);                             // wSampleLink
      writeU16LE(shdrChunk, 1);                             // sfSampleType: monoSample (1)
    }
    // Terminal sample EOS
    writeFixedString(shdrChunk, "EOS", 20);
    for (int k = 0; k < 26; ++k) shdrChunk.push_back(0);

    // inst, ibag, imod, igen
    std::vector<std::uint8_t> instChunk;
    std::vector<std::uint8_t> ibagChunk;
    std::vector<std::uint8_t> imodChunk;  // terminal only
    std::vector<std::uint8_t> igenChunk;

    // MELODIC INSTRUMENTS FIRST, then the drum zones. The `phdr`/`pbag`/`inst`/`ibag` index fields must be
    // MONOTONICALLY NON-DECREASING, and the old order wrote drums before the melodic entries while their
    // bag indices already pointed past the melodic ones (audit finding: a strict reader rejects the file).
    for (std::size_t i = 0; i < samples.size(); ++i) {
      const auto& s = samples[i];

      // inst
      writeFixedString(instChunk, s.name, 20);
      writeU16LE(instChunk, static_cast<std::uint16_t>(i));  // wInstBagNdx

      // ibag
      writeU16LE(ibagChunk, static_cast<std::uint16_t>(i * 4));  // wInstGenNdx
      writeU16LE(ibagChunk, 0);                                  // wInstModNdx

      // igen (4 generators per instrument zone)
      // 1. overridingRootKey (58 — 43 is keyRange, audit finding)
      writeU16LE(igenChunk, 58);
      writeU16LE(igenChunk, static_cast<std::uint16_t>(s.unityKey));
      // 2. fineTune (52)
      writeU16LE(igenChunk, 52);
      writeU16LE(igenChunk, static_cast<std::uint16_t>(s.fineTuneCents));
      // 3. sampleModes (54)
      writeU16LE(igenChunk, 54);
      writeU16LE(igenChunk, s.loopRepeat ? 1 : 0);
      // 4. sampleID (53)
      writeU16LE(igenChunk, 53);
      writeU16LE(igenChunk, static_cast<std::uint16_t>(i));
    }

    // THE DRUM ZONES, AFTER the melodic instruments: each drum row gets one instrument zone whose sample is
    // the row's own first assigned sample, and its index continues the melodic indices (so wInstBagNdx is
    // monotonic). Key range on the drum zones is carried by the PRESET zone, not by these generators.
    std::vector<std::pair<int, std::uint16_t>> drumZones;  // (gm note, instrument index)
    for (const config::Instrument& instrument : model.instruments) {
      if (instrument.kind != config::InstrumentKind::Drum) continue;
      if (instrument.samples.empty()) continue;
      const std::size_t sampleIndex =
          static_cast<std::size_t>(instrument.samples.front()) % samples.size();
      const int note = model.drumNoteForProgram(instrument.program);
      if (note < kSf2DrumNoteFirst || note > kSf2DrumNoteLast) continue;
      const std::uint16_t index = static_cast<std::uint16_t>(samples.size() + drumZones.size());
      writeFixedString(instChunk, instrument.name, 20);
      writeU16LE(instChunk, index);  // wInstBagNdx
      // ibag: generator index in PAIRS, because every generator below is a two-word entry.
      writeU16LE(ibagChunk, static_cast<std::uint16_t>(index * 4));
      writeU16LE(ibagChunk, 0);  // wInstModNdx
      const auto& s = samples[sampleIndex];
      writeU16LE(igenChunk, 58);  // overridingRootKey (43 is keyRange)
      writeU16LE(igenChunk, static_cast<std::uint16_t>(s.unityKey));
      writeU16LE(igenChunk, 52);  // fineTune
      writeU16LE(igenChunk, static_cast<std::uint16_t>(s.fineTuneCents));
      writeU16LE(igenChunk, 54);  // sampleModes
      writeU16LE(igenChunk, s.loopRepeat ? 1 : 0);
      writeU16LE(igenChunk, 53);  // sampleID
      writeU16LE(igenChunk, static_cast<std::uint16_t>(sampleIndex));
      drumZones.emplace_back(note, index);
    }
    // Terminal inst
    writeFixedString(instChunk, "EOI", 20);
    writeU16LE(instChunk, static_cast<std::uint16_t>(samples.size() + drumZones.size()));
    // Terminal ibag
    writeU16LE(ibagChunk, static_cast<std::uint16_t>((samples.size() + drumZones.size()) * 4));
    writeU16LE(ibagChunk, 0);
    // Terminal imod
    for (int k = 0; k < 10; ++k) imodChunk.push_back(0);
    // Terminal igen
    writeU16LE(igenChunk, 0);
    writeU16LE(igenChunk, 0);

    // phdr, pbag, pmod, pgen
    std::vector<std::uint8_t> phdrChunk;
    std::vector<std::uint8_t> pbagChunk;
    std::vector<std::uint8_t> pmodChunk;  // terminal only
    std::vector<std::uint8_t> pgenChunk;

    std::size_t pbagCount = 0;  // total preset zones written so far
    std::size_t pgenCount = 0;  // total preset generators (two-word entries) written so far
    const std::size_t maxProg = std::min<std::size_t>(128, std::max(model.instruments.size(), artCount));

    for (std::size_t p = 0; p < maxProg; ++p) {
      const auto* inst = model.instrumentForProgram(static_cast<int>(p));
      int patch = inst && inst->generalMidiPatch >= 0 ? inst->generalMidiPatch : static_cast<int>(p);
      int bankNum = inst ? inst->generalMidiBank : 0;
      std::string presetName = model.labelForProgram(static_cast<int>(p));

      // Link to instrument matching assigned sample or program index
      int instIndex = static_cast<int>(p % samples.size());
      if (inst && !inst->samples.empty()) {
        instIndex = inst->samples.front() % static_cast<int>(samples.size());
      }

      // phdr: wPresetBagNdx is the index of this preset's FIRST pbag zone.
      writeFixedString(phdrChunk, presetName, 20);
      writeU16LE(phdrChunk, static_cast<std::uint16_t>(patch));
      writeU16LE(phdrChunk, static_cast<std::uint16_t>(bankNum));
      writeU16LE(phdrChunk, static_cast<std::uint16_t>(pbagCount));
      writeU32LE(phdrChunk, 0);  // dwLibrary
      writeU32LE(phdrChunk, 0);  // dwGenre
      writeU32LE(phdrChunk, 0);  // dwMorphology

      // pbag: one preset zone, one instrument generator.
      writeU16LE(pbagChunk, static_cast<std::uint16_t>(pgenCount));  // wGenNdx
      writeU16LE(pbagChunk, 0);                                      // wModNdx
      writeU16LE(pgenChunk, 41);  // instrument
      writeU16LE(pgenChunk, static_cast<std::uint16_t>(instIndex));
      ++pbagCount;
      ++pgenCount;
    }

    // THE DRUM PRESET, ON BANK 128 (audit finding: this used to be one phdr PER PIECE, which is not a
    // SoundFont — a preset header names one preset, and that preset's zones do the key split). ONE "Drum
    // Kit" preset now owns one pbag zone per kit piece, each zone carrying keyRange + instrument. The
    // terminal records use the exact pbag/pgen counts, not the preset count.
    if (!drumZones.empty()) {
      writeFixedString(phdrChunk, "Drum Kit", 20);
      writeU16LE(phdrChunk, 0);             // wPreset: program 0
      writeU16LE(phdrChunk, kSf2DrumBank);  // wBank 128: percussion
      writeU16LE(phdrChunk, static_cast<std::uint16_t>(pbagCount));
      writeU32LE(phdrChunk, 0);  // dwLibrary
      writeU32LE(phdrChunk, 0);  // dwGenre
      writeU32LE(phdrChunk, 0);  // dwMorphology
      for (const auto& [note, instrumentIndex] : drumZones) {
        writeU16LE(pbagChunk, static_cast<std::uint16_t>(pgenCount));  // wGenNdx
        writeU16LE(pbagChunk, 0);                                      // wModNdx
        writeU16LE(pgenChunk, 43);  // keyRange: this zone answers ONE note
        writeU16LE(pgenChunk, static_cast<std::uint16_t>((note << 8) | note));
        writeU16LE(pgenChunk, 41);  // instrument
        writeU16LE(pgenChunk, instrumentIndex);
        ++pbagCount;
        pgenCount += 2;
      }
    }

    // Terminal phdr EOP: its wPresetBagNdx is the total pbag entry count.
    writeFixedString(phdrChunk, "EOP", 20);
    writeU16LE(phdrChunk, 255);
    writeU16LE(phdrChunk, 255);
    writeU16LE(phdrChunk, static_cast<std::uint16_t>(pbagCount));
    writeU32LE(phdrChunk, 0);
    writeU32LE(phdrChunk, 0);
    writeU32LE(phdrChunk, 0);

    // Terminal pbag: points at the terminal pgen.
    writeU16LE(pbagChunk, static_cast<std::uint16_t>(pgenCount));
    writeU16LE(pbagChunk, 0);
    // Terminal pmod
    for (int k = 0; k < 10; ++k) pmodChunk.push_back(0);
    // Terminal pgen
    writeU16LE(pgenChunk, 0);
    writeU16LE(pgenChunk, 0);

    // Write pdta chunks in the required SF2 specification order:
    // phdr, pbag, pmod, pgen, inst, ibag, imod, igen, shdr
    writeChunk(pdtaBody, "phdr", phdrChunk);
    writeChunk(pdtaBody, "pbag", pbagChunk);
    writeChunk(pdtaBody, "pmod", pmodChunk);
    writeChunk(pdtaBody, "pgen", pgenChunk);
    writeChunk(pdtaBody, "inst", instChunk);
    writeChunk(pdtaBody, "ibag", ibagChunk);
    writeChunk(pdtaBody, "imod", imodChunk);
    writeChunk(pdtaBody, "igen", igenChunk);
    writeChunk(pdtaBody, "shdr", shdrChunk);
  }

  // 4. Assemble the whole RIFF file
  std::vector<std::uint8_t> riffBody;
  writeList(riffBody, "INFO", infoBody);
  writeList(riffBody, "sdta", sdtaBody);
  writeList(riffBody, "pdta", pdtaBody);

  std::vector<std::uint8_t> file;
  file.push_back('R');
  file.push_back('I');
  file.push_back('F');
  file.push_back('F');
  writeU32LE(file, static_cast<std::uint32_t>(4 + riffBody.size()));
  file.push_back('s');
  file.push_back('f');
  file.push_back('b');
  file.push_back('k');
  file.insert(file.end(), riffBody.begin(), riffBody.end());

  out.write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
  return out.good();
}

}  // namespace akseq::sf2
