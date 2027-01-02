// Akao Sequencer — SoundFont 2 (SF2) Exporter.
// Open-source permissive implementation conforming to SoundFont 2.04 specification.

#include "akseq/sf2/sf2_export.h"
#include "akseq/export/hub_export.h"
#include "akseq/chip/spu_adpcm.h"
#include "akseq/config/instrument_model.h"
#include "akseq/play/psx_envelope_law.h"
#include "akseq/play/timeline_expand.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <utility>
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

std::size_t mirrorPingPongLoop(std::vector<std::int16_t>* pcm, std::size_t begin, std::size_t end) {
  if (pcm == nullptr || begin + 3 > end || end > pcm->size()) return end;
  const std::size_t body = end - begin;
  const std::size_t mirroredEnd = end + body - 2;
  pcm->resize(mirroredEnd);
  for (std::size_t index = end - 2, write = end; write < mirroredEnd; --index, ++write) {
    (*pcm)[write] = (*pcm)[index];
    if (index == begin + 1) break;
  }
  return mirroredEnd;
}

struct DecodedSample {
  std::string name;
  std::vector<std::int16_t> pcm;
  std::uint32_t loopStart = 0;
  std::uint32_t loopEnd = 0;
  bool loopRepeat = false;
  int unityKey = 72;
  int fineTuneCents = 0;
  int sampleRate = 44100;
};

DecodedSample decodeArticulation(const play::AkaoBank& bank, std::size_t index, const std::string& name) {
  DecodedSample res;
  res.name = name;
  if (index >= bank.articulations.size()) return res;

  const auto& art = bank.articulations[index];
  res.unityKey = art.unityKey;
  res.fineTuneCents = art.fineTuneCents;

  if (index < bank.sourcePcm.size() && !bank.sourcePcm[index].pcm.empty()) {
    const play::AkaoBank::SourcePcm& spcm = bank.sourcePcm[index];
    res.pcm = spcm.pcm;
    const std::size_t pcmSize = res.pcm.size();
    std::size_t loopEnd = spcm.loopEnd == 0 ? pcmSize : std::min<std::size_t>(spcm.loopEnd, pcmSize);
    std::size_t loopStart = std::min<std::size_t>(spcm.loopStart, loopEnd);
    const bool looped = spcm.looped && (loopStart + 1 < loopEnd);
    if (looped && spcm.pingPong && !spcm.sustainLooped) {
      loopEnd = mirrorPingPongLoop(&res.pcm, loopStart, loopEnd);
    }
    res.loopRepeat = looped;
    res.loopStart = looped ? static_cast<std::uint32_t>(loopStart) : 0u;
    res.loopEnd = looped ? static_cast<std::uint32_t>(loopEnd) : static_cast<std::uint32_t>(res.pcm.size());
    res.sampleRate = spcm.sampleRate > 0 ? static_cast<int>(spcm.sampleRate)
                                         : (art.storedRateHz > 0 ? static_cast<int>(art.storedRateHz) : 44100);
    res.unityKey = spcm.rootKey >= 0 ? spcm.rootKey : art.unityKey;
    res.fineTuneCents = spcm.rootKey >= 0 ? spcm.tuneCents : (art.fineTuneCents + spcm.tuneCents);
    return res;
  }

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

std::int16_t secondsToSf2Timecents(double seconds) {
  const double clamped = std::clamp(seconds, 0.001, 100.0);
  const long tc = std::lround(1200.0 * std::log2(clamped));
  return static_cast<std::int16_t>(std::clamp(tc, -12000L, 8000L));
}

void appendEnvelopeGenerators(std::vector<std::pair<std::uint16_t, std::uint16_t>>& gens,
                              const akseq::play::AkaoArticulation& art) {
  const auto env = akseq::play::measurePsxEnvelope(art.adsr);
  if (!env.attackHolds && env.attackSeconds > 0.002) {
    gens.emplace_back(std::uint16_t{34}, static_cast<std::uint16_t>(secondsToSf2Timecents(env.attackSeconds)));
  }
  if (env.decaySeconds > 0.002 && env.sustainLevel < 0.99) {
    gens.emplace_back(std::uint16_t{36}, static_cast<std::uint16_t>(secondsToSf2Timecents(env.decaySeconds)));
    const double level = std::max(env.sustainLevel, 1e-5);
    const long attenCb = std::lround(-200.0 * std::log10(level));
    gens.emplace_back(std::uint16_t{37}, static_cast<std::uint16_t>(std::clamp(attenCb, 0L, 1000L)));
  }
  const double relSec = env.releaseHolds ? 5.0 : std::max(env.releaseSeconds, 0.015);
  gens.emplace_back(std::uint16_t{38}, static_cast<std::uint16_t>(secondsToSf2Timecents(relSec)));
}

void appendTuningGenerators(std::vector<std::pair<std::uint16_t, std::uint16_t>>& gens,
                            int rootKey, int totalFineTuneCents) {
  const int clampedRoot = std::clamp(rootKey, 0, 127);
  // If rootKey had to be clamped into 0..127, fold the missing semitones into coarseTune so the
  // sounding pitch at any played key stays exact.
  const int adjustedCents = totalFineTuneCents + (clampedRoot - rootKey) * 100;
  gens.emplace_back(std::uint16_t{58}, static_cast<std::uint16_t>(clampedRoot));  // overridingRootKey
  int coarse = adjustedCents / 100;
  int fine = adjustedCents % 100;
  if (fine > 50) {
    fine -= 100;
    ++coarse;
  } else if (fine < -50) {
    fine += 100;
    --coarse;
  }
  if (coarse != 0) {
    gens.emplace_back(std::uint16_t{51}, static_cast<std::uint16_t>(static_cast<std::int16_t>(std::clamp(coarse, -120, 120))));
  }
  gens.emplace_back(std::uint16_t{52}, static_cast<std::uint16_t>(static_cast<std::int16_t>(fine)));  // fineTune
}

// PS1 AKAO banks often store only `unityKey` per articulation with `drumUnityKey == -1`, while
// each sequence plays drum programs at specific AKAO keys (sometimes octaves below `unityKey`).
// Recover the weighted mode played key per drum program so SF2 kit pieces match sequence pitch.
std::map<int, int> inferDrumKeysFromSequence(const codec::akao::Sequence* sequence,
                                             const config::InstrumentModel& model) {
  std::map<int, int> modeByProgram;
  if (sequence == nullptr) return modeByProgram;

  const play::ExpandedTimeline expanded = play::buildExpandedTimeline(*sequence);
  std::map<int, std::map<int, int>> countsByProgram;
  for (const auto& track : expanded.tracks) {
    int activeProg = -1;
    bool activeDrum = false;
    int transposeSemis = 0;
    for (const auto& e : track.events) {
      if (e.opcode == 0xA1 || e.opcode == 0xF2 || e.opcode == 0xF4) {
        activeProg = e.opcode == 0xF4 ? static_cast<int>(e.raw[0]) : e.operand;
        const auto* inst = model.instrumentForProgram(activeProg);
        activeDrum = (inst != nullptr && inst->kind == config::InstrumentKind::Drum);
      } else if (e.opcode == 0xED) {
        activeDrum = false;
      } else if (e.opcode == 0xC0) {
        transposeSemis = static_cast<int>(static_cast<std::int8_t>(e.raw[0]));
      } else if (e.category == codec::akao::Category::Note && e.key >= 0 &&
                 activeDrum && activeProg >= 0) {
        const int effectiveKey = e.key + transposeSemis;
        ++countsByProgram[activeProg][effectiveKey];
      }
    }
  }

  for (const auto& [prog, counts] : countsByProgram) {
    int bestKey = 0;
    int bestCount = -1;
    for (const auto& [key, count] : counts) {
      if (count > bestCount) {
        bestCount = count;
        bestKey = key;
      }
    }
    if (bestCount > 0) {
      modeByProgram[prog] = bestKey;
    }
  }
  return modeByProgram;
}

}  // namespace

bool exportSf2(const std::string& path,
               const play::AkaoBank& bank,
               const config::InstrumentModel& model,
               std::string* error) {
  return exportSf2(path, bank, model, nullptr, error);
}

bool exportSf2(const std::string& path,
               const play::AkaoBank& bank,
               const config::InstrumentModel& model,
               const codec::akao::Sequence* sequence,
               std::string* error) {
  bool hasSourcePcm = false;
  for (const auto& spcm : bank.sourcePcm) {
    if (!spcm.pcm.empty()) {
      hasSourcePcm = true;
      break;
    }
  }
  if (bank.empty() && (bank.articulations.empty() || !hasSourcePcm)) {
    if (error) *error = "Cannot export SF2: bank is empty";
    return false;
  }

  std::ofstream out(path, std::ios::binary);
  if (!out) {
    if (error) *error = "Failed to open output file: " + path;
    return false;
  }

  const std::size_t artCount = bank.articulationCount();
  if (artCount == 0) {
    if (error) *error = "Cannot export SF2: bank has no articulations";
    return false;
  }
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
    b.startLoopWord =
        b.startWord + std::min<std::uint32_t>(s.loopStart, static_cast<std::uint32_t>(s.pcm.size()));
    b.endLoopWord =
        b.startWord + std::min<std::uint32_t>(s.loopEnd, static_cast<std::uint32_t>(s.pcm.size()));

    // SF2 2.01 §7.10: `dwEnd` must be at least 16 sample frames past `dwEndloop` with loop-continuation audio.
    const bool wrapLoop = s.loopRepeat && s.loopEnd > s.loopStart + 1 && s.loopEnd <= s.pcm.size();
    const std::uint32_t loopLen = wrapLoop ? s.loopEnd - s.loopStart : 0;
    const std::uint32_t existingPost =
        wrapLoop ? static_cast<std::uint32_t>(s.pcm.size()) - s.loopEnd : 0;
    for (const std::int16_t sampleVal : s.pcm) {
      writeU16LE(smplChunk, static_cast<std::uint16_t>(sampleVal));
    }
    if (wrapLoop && existingPost < 16) {
      const std::uint32_t fill = 16 - existingPost;
      for (std::uint32_t k = 0; k < fill; ++k) {
        const std::int16_t val = s.pcm[s.loopStart + ((existingPost + k) % loopLen)];
        writeU16LE(smplChunk, static_cast<std::uint16_t>(val));
      }
      b.endWord += fill;
    }
    // 46 zero samples padding required by SF2 2.04
    for (int p = 0; p < 46; ++p) {
      writeU16LE(smplChunk, 0);
    }

    currentSampleWord = b.endWord + 46;
    bounds.push_back(b);
  }

  writeChunk(sdtaBody, "smpl", smplChunk);
  // Some SF2 2.04 loaders (e.g. Sonar / VSTSynthFont) require the sm24 sub-chunk to be present.
  // Per SF2 2.04 §7.2, ckSize is exactly half of smpl's ckSize (1 byte per 16-bit sample);
  // writeChunk appends the RIFF even-byte pad automatically when odd.
  std::vector<std::uint8_t> sm24Chunk(smplChunk.size() / 2, 0);
  writeChunk(sdtaBody, "sm24", sm24Chunk);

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
      writeU32LE(shdrChunk, static_cast<std::uint32_t>(s.sampleRate > 0 ? s.sampleRate : 44100));  // dwSampleRate
      shdrChunk.push_back(static_cast<std::uint8_t>(std::clamp(s.unityKey, 0, 127)));  // byOriginalPitch
      shdrChunk.push_back(0);  // chPitchCorrection (tuning carried in igen coarseTune/fineTune, no 2x detune)
      writeU16LE(shdrChunk, 0);  // wSampleLink
      writeU16LE(shdrChunk, 1);  // sfSampleType: monoSample (1)
    }
    // Terminal sample EOS
    writeFixedString(shdrChunk, "EOS", 20);
    for (int k = 0; k < 26; ++k) shdrChunk.push_back(0);

    // inst, ibag, imod, igen
    std::vector<std::uint8_t> instChunk;
    std::vector<std::uint8_t> ibagChunk;
    std::vector<std::uint8_t> imodChunk;  // terminal only
    std::vector<std::uint8_t> igenChunk;
    std::size_t ibagCount = 0;
    std::size_t igenCount = 0;

    auto emitInstrumentZone = [&](const std::string& name, std::size_t sampleIdx, int rootKey,
                                  int fineTuneCents, bool loopRepeat) {
      writeFixedString(instChunk, name, 20);
      writeU16LE(instChunk, static_cast<std::uint16_t>(ibagCount));  // wInstBagNdx
      writeU16LE(ibagChunk, static_cast<std::uint16_t>(igenCount));  // wInstGenNdx
      writeU16LE(ibagChunk, 0);                                      // wInstModNdx

      std::vector<std::pair<std::uint16_t, std::uint16_t>> gens;
      appendEnvelopeGenerators(gens, bank.articulations[sampleIdx]);
      appendTuningGenerators(gens, rootKey, fineTuneCents);
      gens.emplace_back(std::uint16_t{54}, static_cast<std::uint16_t>(loopRepeat ? 1 : 0));  // sampleModes
      gens.emplace_back(std::uint16_t{53}, static_cast<std::uint16_t>(sampleIdx));           // sampleID (must be last)
      for (const auto& [op, val] : gens) {
        writeU16LE(igenChunk, op);
        writeU16LE(igenChunk, val);
      }
      ++ibagCount;
      igenCount += gens.size();
    };

    // MELODIC INSTRUMENTS FIRST, then the drum zones. The `phdr`/`pbag`/`inst`/`ibag` index fields must be
    // MONOTONICALLY NON-DECREASING, and the old order wrote drums before the melodic entries while their
    // bag indices already pointed past the melodic ones (audit finding: a strict reader rejects the file).
    for (std::size_t i = 0; i < samples.size(); ++i) {
      const auto& s = samples[i];
      emitInstrumentZone(s.name, i, s.unityKey, s.fineTuneCents, s.loopRepeat);
    }

    // THE DRUM ZONES, AFTER the melodic instruments: each drum row gets one instrument zone whose sample is
    // the row's own assigned sample, and its index continues the melodic indices (so wInstBagNdx is
    // monotonic). Key range on the drum zones is carried by the PRESET zone, not by these generators.
    // Colliding drum notes (multiple programs assigned to the same GM drum note) are placed into
    // sequential presets in bank 128 (`kitPreset = 0, 1, 2...`) so they never layer simultaneously.
    struct DrumZoneEntry {
      int lo = 0;
      int hi = 0;
      int kitPreset = 0;
      std::uint16_t instIndex = 0;
    };
    std::vector<DrumZoneEntry> drumZones;
    std::map<int, int> drumNoteOccurrences;
    const std::map<int, int> inferredDrumKeys = inferDrumKeysFromSequence(sequence, model);
    // THE KIT'S OWN KEY MAP, RESOLVED BY WAVE NAME. Hub-first families (GC/Wii JAudio) project each
    // drum key as a one-key region on the kit row, and the bake names each drum articulation exactly the
    // hub's `archive#wave` spelling — so a record's sample resolves to its articulation by name, and the
    // kit preset gets one zone per key instead of one zone at the fallback note (the user's TP shop04
    // export: every drum hit collapsed to key 39 over one silent placeholder).
    auto articulationForWaveName = [&](const std::string& waveName) -> int {
      if (waveName.empty()) return -1;
      for (std::size_t j = 0; j < artCount; ++j) {
        if (bank.nameForArticulation(j) == waveName) return static_cast<int>(j);
      }
      return -1;
    };
    for (const config::Instrument& instrument : model.instruments) {
      if (instrument.kind != config::InstrumentKind::Drum) continue;
      if (!instrument.regions.empty()) {
        const int kitKey = std::clamp(instrument.regions.front().lowKey, kSf2DrumNoteFirst, kSf2DrumNoteLast);
        const int kitPreset = drumNoteOccurrences[kitKey]++;
        for (const config::InstrumentRegion& region : instrument.regions) {
          const int lo = std::clamp(region.lowKey, kSf2DrumNoteFirst, kSf2DrumNoteLast);
          const int hi = std::clamp(region.highKey, lo, kSf2DrumNoteLast);
          int artIndex = -1;
          if (region.sample >= 0 && region.sample < static_cast<int>(model.samples.size())) {
            artIndex = articulationForWaveName(model.samples[static_cast<std::size_t>(region.sample)].name);
          }
          if (artIndex < 0) continue;
          const std::uint16_t index = static_cast<std::uint16_t>(ibagCount);
          const auto& s = samples[static_cast<std::size_t>(artIndex)];
          emitInstrumentZone(s.name, static_cast<std::size_t>(artIndex), s.unityKey, s.fineTuneCents,
                             s.loopRepeat);
          drumZones.push_back(DrumZoneEntry{lo, hi, kitPreset, index});
        }
        continue;
      }
      // THE SAMPLE IS THE PLAYER'S RESOLUTION, NOT A WRAP. A model row can carry a sample id this bank
      // does not hold (a catalogue overlay describing another game's bank, or a model whose row set
      // outlived its bank): wrapping the id modulo the sample count silently aliases the kit piece onto
      // an arbitrary row -- the user's "everything's playing the same sounds". Resolve the way the
      // Player does (`articulationForProgram`, in range by construction) and take the model row's own id
      // only when the bank actually holds it.
      std::size_t sampleIndex = sequence != nullptr
                                    ? bank.articulationForProgram(instrument.program, sequence->id)
                                    : bank.articulationForProgram(instrument.program);
      if (!instrument.samples.empty() && instrument.samples.front() >= 0 &&
          static_cast<std::size_t>(instrument.samples.front()) < samples.size()) {
        sampleIndex = static_cast<std::size_t>(instrument.samples.front());
      }
      const int note = model.drumNoteForProgram(instrument.program);
      if (note < kSf2DrumNoteFirst || note > kSf2DrumNoteLast) continue;
      const int kitPreset = drumNoteOccurrences[note]++;
      const std::uint16_t index = static_cast<std::uint16_t>(ibagCount);
      const auto& s = samples[sampleIndex];
      const auto& art = bank.articulations[sampleIndex];
      int drumUnity = art.drumUnityKey;
      if (drumUnity < 0) {
        if (const auto it = inferredDrumKeys.find(instrument.program); it != inferredDrumKeys.end()) {
          drumUnity = it->second;
        }
      }
      const int rootKey = drumUnity >= 0 ? note + (s.unityKey - drumUnity) : note;
      emitInstrumentZone(instrument.name, sampleIndex, rootKey, s.fineTuneCents, s.loopRepeat);
      drumZones.push_back(DrumZoneEntry{note, note, kitPreset, index});
    }
    // Terminal inst
    writeFixedString(instChunk, "EOI", 20);
    writeU16LE(instChunk, static_cast<std::uint16_t>(ibagCount));
    // Terminal ibag
    writeU16LE(ibagChunk, static_cast<std::uint16_t>(igenCount));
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

    struct MelodicPresetEntry {
      int bank = 0;
      int patch = 0;
      std::size_t instIndex = 0;
      std::string name;
      bool explicitGm = false;
    };
    std::vector<MelodicPresetEntry> candidates;
    for (std::size_t p = 0; p < maxProg; ++p) {
      const auto* inst = model.instrumentForProgram(static_cast<int>(p));
      if (inst && inst->kind == config::InstrumentKind::Drum) continue;
      const bool explicitGm = inst && inst->generalMidiPatch >= 0 && inst->generalMidiPatch <= 127;
      const int patch = explicitGm ? inst->generalMidiPatch : static_cast<int>(p);
      const int bankNum = inst ? std::clamp(inst->generalMidiBank, 0, 127) : 0;
      // THE SAME LAW AS THE DRUM ROWS: the bank's own resolution (`articulationForProgram`, in range by
      // construction — it is what the Player sounds for this program) wins, and the model row's sample id
      // is taken only when the bank holds it. The old `% samples.size()` turned a model describing more
      // instruments than the bank holds into presets that alias the same handful of rows, cycling —
      // "everything's playing the same sounds".
      // THE SAME LAW AS THE DRUM ROWS: the bank's own resolution (`articulationForProgram`, in range by
      // construction — it is what the Player sounds for this program) wins, and the model row's sample id
      // is taken only when the bank holds it. The old `% samples.size()` turned a model describing more
      // instruments than the bank holds into presets that alias the same handful of rows, cycling —
      // "everything's playing the same sounds".
      std::size_t instIndex = sequence != nullptr
                                  ? bank.articulationForProgram(static_cast<std::int32_t>(p), sequence->id)
                                  : bank.articulationForProgram(static_cast<std::int32_t>(p));
      if (inst && !inst->samples.empty() && inst->samples.front() >= 0 &&
          static_cast<std::size_t>(inst->samples.front()) < samples.size()) {
        instIndex = static_cast<std::size_t>(inst->samples.front());
      }
      candidates.push_back(MelodicPresetEntry{
          bankNum, patch, instIndex, model.labelForProgram(static_cast<int>(p)), explicitGm});
    }

    // Reserve explicit GM mappings first so unmapped fallback slots (-1) never collide with them.
    std::set<std::pair<int, int>> usedPresets;
    std::vector<MelodicPresetEntry> melodicPresets;
    for (const auto& entry : candidates) {
      if (!entry.explicitGm) continue;
      if (usedPresets.insert({entry.bank, entry.patch}).second) {
        melodicPresets.push_back(entry);
      }
    }
    for (const auto& entry : candidates) {
      if (entry.explicitGm) continue;
      if (usedPresets.insert({entry.bank, entry.patch}).second) {
        melodicPresets.push_back(entry);
      }
    }

    for (const auto& entry : melodicPresets) {
      // phdr: wPresetBagNdx is the index of this preset's FIRST pbag zone.
      writeFixedString(phdrChunk, entry.name, 20);
      writeU16LE(phdrChunk, static_cast<std::uint16_t>(entry.patch));
      writeU16LE(phdrChunk, static_cast<std::uint16_t>(entry.bank));
      writeU16LE(phdrChunk, static_cast<std::uint16_t>(pbagCount));
      writeU32LE(phdrChunk, 0);  // dwLibrary
      writeU32LE(phdrChunk, 0);  // dwGenre
      writeU32LE(phdrChunk, 0);  // dwMorphology

      // pbag: one preset zone, one instrument generator.
      writeU16LE(pbagChunk, static_cast<std::uint16_t>(pgenCount));  // wGenNdx
      writeU16LE(pbagChunk, 0);                                      // wModNdx
      writeU16LE(pgenChunk, 41);  // instrument
      writeU16LE(pgenChunk, static_cast<std::uint16_t>(entry.instIndex));
      ++pbagCount;
      ++pgenCount;
    }

    // THE DRUM PRESETS, ON BANK 128: preset 0 ("Drum Kit") holds the primary drum for each GM key,
    // and preset 1, 2... hold any additional drum instruments assigned to the same GM key.
    std::map<int, std::vector<DrumZoneEntry>> kitsByPreset;
    for (const DrumZoneEntry& dz : drumZones) {
      kitsByPreset[dz.kitPreset].push_back(dz);
    }
    for (const auto& [kitPreset, zones] : kitsByPreset) {
      const std::string kitName =
          kitPreset == 0 ? std::string("Drum Kit") : ("Drum Kit " + std::to_string(kitPreset + 1));
      writeFixedString(phdrChunk, kitName, 20);
      writeU16LE(phdrChunk, static_cast<std::uint16_t>(kitPreset));
      writeU16LE(phdrChunk, kSf2DrumBank);  // wBank 128: percussion
      writeU16LE(phdrChunk, static_cast<std::uint16_t>(pbagCount));
      writeU32LE(phdrChunk, 0);  // dwLibrary
      writeU32LE(phdrChunk, 0);  // dwGenre
      writeU32LE(phdrChunk, 0);  // dwMorphology
      for (const DrumZoneEntry& zone : zones) {
        writeU16LE(pbagChunk, static_cast<std::uint16_t>(pgenCount));  // wGenNdx
        writeU16LE(pbagChunk, 0);                                      // wModNdx
        writeU16LE(pgenChunk, 43);  // keyRange: this zone answers this key range
        writeU16LE(pgenChunk, static_cast<std::uint16_t>(zone.lo | (zone.hi << 8)));
        writeU16LE(pgenChunk, 41);  // instrument
        writeU16LE(pgenChunk, zone.instIndex);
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

// THE GENERIC EXPORT'S WRITER (see the header): PCM + model in, SF2 out. This is the path hub-first
// families (GC/Wii) take — the native decoded PCM, the document's own program space, no console-specific
// intermediate — and it is deliberately separate from the bank overload above, which serves the
// AKAO-shaped banks whose source encoding IS SPU ADPCM.
bool exportSf2FromSamples(const std::string& path,
                          const std::vector<Sf2PcmSample>& samples,
                          const config::InstrumentModel& model,
                          std::string* error) {
  if (samples.empty()) {
    if (error) *error = "Cannot export SF2: no PCM samples";
    return false;
  }

  std::ofstream out(path, std::ios::binary);
  if (!out) {
    if (error) *error = "Failed to open output file: " + path;
    return false;
  }

  // 1. INFO list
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

  // 2. sdta: the PCM, 46 zero samples of padding after each (SF2 2.04), plus the sm24 half the spec's
  //    readers (Sonar/VSTSynthFont) expect.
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
  std::uint32_t cursorWord = 0;
  for (const Sf2PcmSample& s : samples) {
    SampleBounds b;
    b.startWord = cursorWord;
    b.endWord = cursorWord + static_cast<std::uint32_t>(s.pcm.size());
    b.startLoopWord =
        b.startWord + std::min(s.loopStart, static_cast<std::uint32_t>(s.pcm.size()));
    b.endLoopWord =
        b.startWord + std::min(s.loopEnd, static_cast<std::uint32_t>(s.pcm.size()));
    for (const std::int16_t v : s.pcm) writeU16LE(smplChunk, static_cast<std::uint16_t>(v));
    for (int p = 0; p < 46; ++p) writeU16LE(smplChunk, 0);
    cursorWord = b.endWord + 46;
    bounds.push_back(b);
  }
  writeChunk(sdtaBody, "smpl", smplChunk);
  std::vector<std::uint8_t> sm24Chunk(smplChunk.size() / 2, 0);
  writeChunk(sdtaBody, "sm24", sm24Chunk);

  // 3. pdta
  std::vector<std::uint8_t> pdtaBody;
  {
    // shdr: one header per sample; the sample's own rate (players honour it for pitch), root key.
    std::vector<std::uint8_t> shdrChunk;
    for (std::size_t i = 0; i < samples.size(); ++i) {
      const Sf2PcmSample& s = samples[i];
      const SampleBounds& b = bounds[i];
      writeFixedString(shdrChunk, s.name, 20);
      writeU32LE(shdrChunk, b.startWord);
      writeU32LE(shdrChunk, b.endWord);
      writeU32LE(shdrChunk, b.startLoopWord);
      writeU32LE(shdrChunk, b.endLoopWord);
      writeU32LE(shdrChunk, s.sampleRate > 0 ? static_cast<std::uint32_t>(s.sampleRate) : 44100u);
      shdrChunk.push_back(static_cast<std::uint8_t>(std::clamp(s.unityKey, 0, 127)));
      shdrChunk.push_back(0);  // chPitchCorrection: tuning carried in igen, cent-exact
      writeU16LE(shdrChunk, 0);  // wSampleLink
      writeU16LE(shdrChunk, 1);  // monoSample
    }
    writeFixedString(shdrChunk, "EOS", 20);
    for (int k = 0; k < 26; ++k) shdrChunk.push_back(0);

    // inst/ibag/igen: one instrument per sample. Generators in the spec's increasing order, sampleID
    // last; no envelope generators — the SF2 defaults are the transparent shape, and the hub's fitted
    // ADSR lanes remain a named follow-up.
    std::vector<std::uint8_t> instChunk;
    std::vector<std::uint8_t> ibagChunk;
    std::vector<std::uint8_t> imodChunk(10, 0);
    std::vector<std::uint8_t> igenChunk;
    std::size_t ibagCount = 0;
    std::size_t igenCount = 0;
    auto emitSampleInstrument = [&](const std::string& name, std::size_t sampleIdx) -> std::uint16_t {
      const std::uint16_t index = static_cast<std::uint16_t>(ibagCount);
      writeFixedString(instChunk, name, 20);
      writeU16LE(instChunk, static_cast<std::uint16_t>(ibagCount));
      writeU16LE(ibagChunk, static_cast<std::uint16_t>(igenCount));
      writeU16LE(ibagChunk, 0);
      const Sf2PcmSample& s = samples[sampleIdx];
      const int root = std::clamp(s.unityKey, 0, 127);
      int coarse = s.fineTuneCents / 100;
      int fine = s.fineTuneCents % 100;
      if (fine > 50) {
        fine -= 100;
        ++coarse;
      } else if (fine < -50) {
        fine += 100;
        --coarse;
      }
      if (coarse != 0) {
        writeU16LE(igenChunk, 51);
        writeU16LE(igenChunk, static_cast<std::uint16_t>(static_cast<std::int16_t>(std::clamp(coarse, -120, 120))));
      }
      writeU16LE(igenChunk, 52);
      writeU16LE(igenChunk, static_cast<std::uint16_t>(static_cast<std::int16_t>(fine)));
      writeU16LE(igenChunk, 54);
      writeU16LE(igenChunk, static_cast<std::uint16_t>(s.loopRepeat ? 1 : 0));
      writeU16LE(igenChunk, 58);
      writeU16LE(igenChunk, static_cast<std::uint16_t>(root));
      writeU16LE(igenChunk, 53);  // sampleID, the zone's last generator
      writeU16LE(igenChunk, static_cast<std::uint16_t>(sampleIdx));
      ++ibagCount;
      // 52 fineTune, 54 sampleModes, 58 rootKey, 53 sampleID — plus 51 coarseTune when non-zero.
      igenCount += 4 + (coarse != 0 ? 1 : 0);
      return index;
    };
    for (std::size_t i = 0; i < samples.size(); ++i) {
      emitSampleInstrument(samples[i].name, i);
    }
    writeFixedString(instChunk, "EOI", 20);
    writeU16LE(instChunk, static_cast<std::uint16_t>(ibagCount));
    writeU16LE(ibagChunk, static_cast<std::uint16_t>(igenCount));
    writeU16LE(ibagChunk, 0);

    // phdr/pbag/pgen: melodic presets carry one zone per key region (the document's own key splits);
    // drum rows become bank-128 kit presets with one zone per key region, so the channel-10 keys the
    // MIDI writes are the keys the kit answers.
    std::vector<std::uint8_t> phdrChunk;
    std::vector<std::uint8_t> pbagChunk;
    std::vector<std::uint8_t> pmodChunk(10, 0);
    std::vector<std::uint8_t> pgenChunk;
    struct PresetZone {
      int lo = 0;
      int hi = 127;
      bool keyed = false;
      std::uint16_t instIndex = 0;
    };
    struct Preset {
      std::string name;
      int bank = 0;
      int patch = 0;
      std::vector<PresetZone> zones;
    };
    std::vector<Preset> presets;
    for (const config::Instrument& instrument : model.instruments) {
      Preset preset;
      preset.name = instrument.name.empty()
                        ? ("Program " + std::to_string(instrument.program))
                        : instrument.name;
      preset.patch = std::clamp(instrument.program, 0, 127);
      if (instrument.kind == config::InstrumentKind::Drum) {
        preset.bank = 128;
        for (const config::InstrumentRegion& region : instrument.regions) {
          if (region.sample < 0 || static_cast<std::size_t>(region.sample) >= samples.size()) continue;
          PresetZone zone;
          zone.lo = std::clamp(std::min(region.lowKey, region.highKey), 0, 127);
          zone.hi = std::clamp(std::max(region.lowKey, region.highKey), zone.lo, 127);
          zone.keyed = true;
          zone.instIndex = static_cast<std::uint16_t>(region.sample);
          preset.zones.push_back(zone);
        }
      } else {
        if (instrument.regions.empty()) {
          for (const int sampleId : instrument.samples) {
            if (sampleId < 0 || static_cast<std::size_t>(sampleId) >= samples.size()) continue;
            PresetZone zone;
            zone.instIndex = static_cast<std::uint16_t>(sampleId);
            preset.zones.push_back(zone);
            break;  // one unkeyed zone from the row's first sample, the 1:1 shape
          }
        } else {
          for (const config::InstrumentRegion& region : instrument.regions) {
            if (region.sample < 0 || static_cast<std::size_t>(region.sample) >= samples.size()) continue;
            PresetZone zone;
            zone.lo = std::clamp(region.lowKey, 0, 127);
            zone.hi = std::clamp(region.highKey, zone.lo, 127);
            zone.keyed = true;
            zone.instIndex = static_cast<std::uint16_t>(region.sample);
            preset.zones.push_back(zone);
          }
        }
      }
      if (!preset.zones.empty()) presets.push_back(std::move(preset));
    }
    // THE PRESET NUMBERS MUST BE UNIQUE PER BANK (the spec's phdr bank/program pair names a preset; a
    // duplicate makes a player pick one arbitrarily). First come, first served in model order.
    std::set<std::pair<int, int>> usedPresets;
    std::size_t pbagCount = 0;
    std::size_t pgenCount = 0;
    for (Preset& preset : presets) {
      int patch = preset.patch;
      while (usedPresets.count({preset.bank, patch}) != 0 && patch < 127) ++patch;
      if (usedPresets.count({preset.bank, patch}) != 0) continue;
      usedPresets.insert({preset.bank, patch});
      writeFixedString(phdrChunk, preset.name, 20);
      writeU16LE(phdrChunk, static_cast<std::uint16_t>(patch));
      writeU16LE(phdrChunk, static_cast<std::uint16_t>(preset.bank));
      writeU16LE(phdrChunk, static_cast<std::uint16_t>(pbagCount));
      for (int k = 0; k < 3; ++k) writeU32LE(phdrChunk, 0);  // library/genre/morphology
      for (const PresetZone& zone : preset.zones) {
        writeU16LE(pbagChunk, static_cast<std::uint16_t>(pgenCount));
        writeU16LE(pbagChunk, 0);
        if (zone.keyed) {
          writeU16LE(pgenChunk, 43);  // keyRange first, per the spec's zone ordering
          writeU16LE(pgenChunk, static_cast<std::uint16_t>(zone.lo | (zone.hi << 8)));
        }
        writeU16LE(pgenChunk, 41);  // instrument, the preset zone's last generator
        writeU16LE(pgenChunk, zone.instIndex);
        ++pbagCount;
        pgenCount += zone.keyed ? 2 : 1;
      }
    }
    writeFixedString(phdrChunk, "EOP", 20);
    writeU16LE(phdrChunk, 255);
    writeU16LE(phdrChunk, 255);
    writeU16LE(phdrChunk, static_cast<std::uint16_t>(pbagCount));
    for (int k = 0; k < 3; ++k) writeU32LE(phdrChunk, 0);
    writeU16LE(pbagChunk, static_cast<std::uint16_t>(pgenCount));
    writeU16LE(pbagChunk, 0);
    writeU16LE(pgenChunk, 0);
    writeU16LE(pgenChunk, 0);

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

bool decodeBankArticulationPcm(const play::AkaoBank& bank, std::size_t index, Sf2PcmSample* out) {
  if (out == nullptr) return false;
  *out = Sf2PcmSample{};
  if (index >= bank.articulationCount()) return false;
  const DecodedSample decoded = decodeArticulation(bank, index, bank.nameForArticulation(index));
  if (decoded.pcm.empty()) return false;
  out->pcm = decoded.pcm;
  out->loopStart = decoded.loopStart;
  out->loopEnd = decoded.loopEnd;
  out->loopRepeat = decoded.loopRepeat;
  out->name = decoded.name;
  // THE BANK'S OWN LAW: SPU-ADPCM rows decode at 44100 with their stored rate folded into key/tuning;
  // native `sourcePcm` rows carry their own source sample rate and exact tuning directly.
  out->sampleRate = decoded.sampleRate > 0 ? decoded.sampleRate : 44100;
  out->unityKey = decoded.unityKey;
  out->fineTuneCents = decoded.fineTuneCents;
  return true;
}

}  // namespace akseq::sf2

// =================================================================================================
// THE HUB-NATIVE SF2 WRITER (see export/hub_export.h). Everything musical in this file comes from the
// `exporter::HubExportPlan`, which is built from `hub::HubScore`: no InstrumentModel, no per-driver bake, no
// console-shaped model. A zone's PCM is resolved by the hub sample id it names.
// =================================================================================================
namespace akseq::exporter {
namespace {

// A time in SF2 timecents: 1200*log2(seconds), -32768 meaning zero. An instant segment is clamped to the
// smallest time the unit can state rather than being written as a negative time.
std::int16_t hubTimecents(double seconds) {
  if (!(seconds > 0.0)) return -12000;
  const double clamped = std::clamp(seconds, 0.0001, 100.0);
  const long tc = std::lround(1200.0 * std::log2(clamped));
  return static_cast<std::int16_t>(std::clamp(tc, -12000L, 8000L));
}

// A level as centibels of attenuation (200*log10(1/level)); the SF2 volume envelope's sustain unit.
std::uint16_t hubCentibels(double level) {
  const double clamped = std::clamp(level, 1e-5, 1.0);
  const long cb = std::lround(-200.0 * std::log10(clamped));
  return static_cast<std::uint16_t>(std::clamp(cb, 0L, 1440L));
}

// An LFO rate as SF2 absolute cents: 1200*log2(hz / 8.176), the unit freqModLFO states.
std::int16_t hubLfoCents(double hz) {
  if (!(hz > 0.0)) return 0;
  const double clamped = std::clamp(hz, 0.05, 200.0);
  const long cents = std::lround(1200.0 * std::log2(clamped / 8.176));
  return static_cast<std::int16_t>(std::clamp(cents, -16000L, 4500L));
}

std::uint16_t signedGenerator(int value) { return static_cast<std::uint16_t>(static_cast<std::int16_t>(value)); }

}  // namespace

bool exportSf2FromHub(const std::string& path, const hub::HubScore& score, const HubExportPlan& plan,
                      const std::vector<sf2::Sf2PcmSample>& samples, const MidiSf2ExportOptions& options,
                      std::vector<std::string>* report, std::string* error) {
  using namespace akseq::sf2;  // the chunk writers this module owns
  (void)options;
  const bool isGenesisSource = score.provenance.sourceDriver == "genesis" ||
                               score.provenance.sourceDriver == "genesis32x" ||
                               score.provenance.sourceDriver == "segacd" ||
                               score.provenance.sourceDriver == "segacd32x";
  if (plan.variants.empty()) {
    if (error != nullptr) *error = "Cannot export SF2: the hub document states no instrument";
    return false;
  }
  if (samples.empty()) {
    if (error != nullptr) *error = "Cannot export SF2: no PCM samples were decoded";
    return false;
  }

  std::map<std::string, std::size_t, std::less<>> sampleIndexById;
  for (std::size_t i = 0; i < samples.size(); ++i) {
    if (!samples[i].id.empty()) sampleIndexById.emplace(samples[i].id, i);
  }

  // ONLY THE SAMPLES THE SONG'S OWN PRESETS NAME are written, in first-use order. A full bank dump is tens of
  // megabytes of audio the sequence never plays; the export is of THIS song.
  std::vector<std::size_t> usedSamples;
  std::map<std::string, std::size_t, std::less<>> usedIndexById;
  std::vector<std::vector<std::size_t>> variantZoneSample(plan.variants.size());
  std::size_t zonesDropped = 0;
  std::size_t zonesKept = 0;
  for (std::size_t v = 0; v < plan.variants.size(); ++v) {
    for (const HubExportZone& zone : plan.variants[v].zones) {
      const auto found = sampleIndexById.find(zone.sampleId);
      if (found == sampleIndexById.end()) {
        ++zonesDropped;
        variantZoneSample[v].push_back(static_cast<std::size_t>(-1));
        continue;
      }
      const std::string& id = samples[found->second].id;
      auto used = usedIndexById.find(id);
      if (used == usedIndexById.end()) {
        const std::size_t index = usedSamples.size();
        usedSamples.push_back(found->second);
        used = usedIndexById.emplace(id, index).first;
      }
      variantZoneSample[v].push_back(used->second);
      ++zonesKept;
    }
  }
  if (usedSamples.empty()) {
    if (error != nullptr) *error = "Cannot export SF2: no preset zone resolves to a decoded sample";
    return false;
  }

  std::ofstream out(path, std::ios::binary);
  if (!out) {
    if (error != nullptr) *error = "Failed to open output file: " + path;
    return false;
  }

  // ---- INFO ------------------------------------------------------------------------------------
  std::vector<std::uint8_t> infoBody;
  {
    std::vector<std::uint8_t> ifil{2, 0, 4, 0};
    writeChunk(infoBody, "ifil", ifil);
    std::vector<std::uint8_t> isng{'E', 'M', 'U', '8', '0', '0', '0', 0};
    writeChunk(infoBody, "isng", isng);
    std::vector<std::uint8_t> inam;
    writeFixedString(inam, score.provenance.sourceName.empty() ? std::string("Akao Sequencer Song")
                                                              : score.provenance.sourceName,
                     20);
    writeChunk(infoBody, "INAM", inam);
  }

  // ---- sdta: the PCM, 46 zero samples after each, plus the sm24 half readers expect -----------------
  std::vector<std::uint8_t> sdtaBody;
  std::vector<std::uint8_t> smplChunk;
  struct SampleBounds {
    std::uint32_t startWord = 0;
    std::uint32_t endWord = 0;
    std::uint32_t startLoopWord = 0;
    std::uint32_t endLoopWord = 0;
  };
  std::vector<SampleBounds> bounds(usedSamples.size());
  std::uint32_t cursorWord = 0;
  for (std::size_t i = 0; i < usedSamples.size(); ++i) {
    const Sf2PcmSample& sample = samples[usedSamples[i]];
    SampleBounds& bound = bounds[i];
    bound.startWord = cursorWord;
    bound.endWord = cursorWord + static_cast<std::uint32_t>(sample.pcm.size());
    bound.startLoopWord =
        bound.startWord + std::min<std::uint32_t>(sample.loopStart, static_cast<std::uint32_t>(sample.pcm.size()));
    bound.endLoopWord =
        bound.startWord + std::min<std::uint32_t>(sample.loopEnd, static_cast<std::uint32_t>(sample.pcm.size()));
    // SF2 2.01 §7.10: `dwEnd` must be at least 16 sample frames past `dwEndloop` with loop-continuation audio,
    // not zeros. Most decoded rows stop inside 16 frames of the loop end, so wrap the loop body forward until
    // the required tail exists (the 46-word zero pad below then follows the continued audio).
    const bool wrapLoop = sample.loopRepeat && sample.loopEnd > sample.loopStart + 1 &&
                          sample.loopEnd <= sample.pcm.size();
    const std::uint32_t loopLen = wrapLoop ? sample.loopEnd - sample.loopStart : 0;
    const std::uint32_t existingPost =
        wrapLoop ? static_cast<std::uint32_t>(sample.pcm.size()) - sample.loopEnd : 0;
    for (const std::int16_t value : sample.pcm) writeU16LE(smplChunk, static_cast<std::uint16_t>(value));
    if (wrapLoop && existingPost < 16) {
      const std::uint32_t fill = 16 - existingPost;
      for (std::uint32_t k = 0; k < fill; ++k) {
        const std::int16_t value =
            sample.pcm[sample.loopStart + ((existingPost + k) % loopLen)];
        writeU16LE(smplChunk, static_cast<std::uint16_t>(value));
      }
      bound.endWord += fill;
    }
    for (int pad = 0; pad < 46; ++pad) writeU16LE(smplChunk, 0);
    cursorWord = bound.endWord + 46;
  }
  writeChunk(sdtaBody, "smpl", smplChunk);
  std::vector<std::uint8_t> sm24Chunk(smplChunk.size() / 2, 0);
  writeChunk(sdtaBody, "sm24", sm24Chunk);

  // ---- pdta ------------------------------------------------------------------------------------
  std::vector<std::uint8_t> pdtaBody;
  {
    // shdr: rate and original pitch are per sample; the region's own root/tuning is restated per zone (igen),
    // because one sample can be used by more than one instrument with a different pitch policy.
    std::vector<std::uint8_t> shdrChunk;
    for (std::size_t i = 0; i < usedSamples.size(); ++i) {
      const Sf2PcmSample& sample = samples[usedSamples[i]];
      const SampleBounds& bound = bounds[i];
      writeFixedString(shdrChunk, sample.name, 20);
      writeU32LE(shdrChunk, bound.startWord);
      writeU32LE(shdrChunk, bound.endWord);
      writeU32LE(shdrChunk, bound.startLoopWord);
      writeU32LE(shdrChunk, bound.endLoopWord);
      writeU32LE(shdrChunk, sample.sampleRate > 0 ? static_cast<std::uint32_t>(sample.sampleRate) : 44100u);
      shdrChunk.push_back(static_cast<std::uint8_t>(std::clamp(sample.unityKey, 0, 127)));
      shdrChunk.push_back(0);  // chPitchCorrection: tuning lives in igen, cent-exact
      writeU16LE(shdrChunk, 0);  // wSampleLink
      writeU16LE(shdrChunk, 1);  // monoSample
    }
    writeFixedString(shdrChunk, "EOS", 20);
    for (int k = 0; k < 26; ++k) shdrChunk.push_back(0);

    std::vector<std::uint8_t> instChunk;
    std::vector<std::uint8_t> ibagChunk;
    std::vector<std::uint8_t> igenChunk;
    std::size_t ibagCount = 0;
    std::size_t igenCount = 0;
    std::vector<int> instrumentOfVariant(plan.variants.size(), -1);
    std::size_t presetsWithNoZones = 0;

    for (std::size_t v = 0; v < plan.variants.size(); ++v) {
      const HubExportVariant& variant = plan.variants[v];
      // Build the zone list first: a variant with no resolvable zone cannot be a preset.
      std::vector<const HubExportZone*> zones;
      for (std::size_t z = 0; z < variant.zones.size(); ++z) {
        if (variantZoneSample[v][z] == static_cast<std::size_t>(-1)) continue;
        zones.push_back(&variant.zones[z]);
      }
      if (zones.empty()) {
        ++presetsWithNoZones;
        continue;
      }
      instrumentOfVariant[v] = static_cast<int>(instChunk.size() / 22);
      writeFixedString(instChunk, variant.name, 20);
      writeU16LE(instChunk, static_cast<std::uint16_t>(ibagCount));
      for (std::size_t z = 0; z < variant.zones.size(); ++z) {
        if (variantZoneSample[v][z] == static_cast<std::size_t>(-1)) continue;
        const HubExportZone& zone = variant.zones[z];
        writeU16LE(ibagChunk, static_cast<std::uint16_t>(igenCount));
        writeU16LE(ibagChunk, 0);
        // keyRange FIRST (the spec's zone selector), then the rest in generator order, sampleID LAST.
        writeU16LE(igenChunk, 43);
        writeU16LE(igenChunk, static_cast<std::uint16_t>(static_cast<std::uint8_t>(zone.lowKey) |
                                                         (static_cast<std::uint8_t>(zone.highKey) << 8)));
        ++igenCount;
        // A VELOCITY SPLIT IS A SOURCE FACT (hub::HubRegion's window): the layer a note selects is part of the
        // instrument, not a player preference. Written only when the window is narrower than the full range, so a
        // one-layer instrument's file is byte-identical to every export before this field existed.
        if (zone.velocityLow > 0 || zone.velocityHigh < 127) {
          writeU16LE(igenChunk, 44);  // velRange
          writeU16LE(igenChunk,
                     static_cast<std::uint16_t>(static_cast<std::uint8_t>(std::clamp(zone.velocityLow, 0, 127)) |
                                                (static_cast<std::uint8_t>(
                                                     std::clamp(zone.velocityHigh, zone.velocityLow, 127))
                                                 << 8)));
          ++igenCount;
        }
        if (zone.pan.has_value()) {
          const int pan = static_cast<int>(std::lround(std::clamp(*zone.pan, -1.0, 1.0) * 500.0));
          writeU16LE(igenChunk, 17);
          writeU16LE(igenChunk, signedGenerator(pan));
          ++igenCount;
        }
        if (variant.lfoBaked) {
          // delayModLFO 0: the depth ramp lives in the MIDI's CC1, which is the fade the sequence writes.
          writeU16LE(igenChunk, 21);
          writeU16LE(igenChunk, signedGenerator(-12000));
          writeU16LE(igenChunk, 22);
          writeU16LE(igenChunk, signedGenerator(hubLfoCents(variant.lfoRateHz)));
          igenCount += 2;
        }
        // A MERGED KIT PIECE CARRIES ITS OWN LANE (zone.envelopeBaked); a melodic preset carries one lane for all
        // its zones (variant.envelopeBaked). The zone's statement wins when both exist.
        const Sf2PcmSample& zoneSample = samples[usedSamples[variantZoneSample[v][z]]];
        if (zone.envelopeBaked || variant.envelopeBaked) {
          const HubExportEnvelope& env = zone.envelopeBaked ? zone.envelope : variant.envelope;
          if (isGenesisSource && variant.drum && !zoneSample.loopRepeat) {
            // One-shot Genesis DAC drum hit: keep full sustain and a generous ring-out release so short
            // MIDI channel-10 triggers never choke off kick/snare/tom/crash/vocal DAC tails.
            writeU16LE(igenChunk, 34);
            writeU16LE(igenChunk, signedGenerator(-12000));
            writeU16LE(igenChunk, 35);
            writeU16LE(igenChunk, signedGenerator(0));
            writeU16LE(igenChunk, 36);
            writeU16LE(igenChunk, signedGenerator(-12000));
            writeU16LE(igenChunk, 37);
            writeU16LE(igenChunk, static_cast<std::uint16_t>(0));
            writeU16LE(igenChunk, 38);
            writeU16LE(igenChunk, signedGenerator(hubTimecents(std::max(env.releaseSeconds, 1.5))));
            igenCount += 5;
          } else {
            // An exponential-attack lane cannot be stated by the SF2 volume envelope (it is linear-in-dB); the
            // attack time is kept and the curvature is named in the report, not silently pretended.
            writeU16LE(igenChunk, 34);
            writeU16LE(igenChunk, signedGenerator(hubTimecents(env.attackSeconds)));
            writeU16LE(igenChunk, 35);
            writeU16LE(igenChunk, signedGenerator(0));  // hold
            double decaySeconds = env.decaySeconds;
            double sustainLevel = env.sustainLevel;
            // A PSX/S-DSP sustain-decrease is an exponential fall from sustain to silence while the key is held.
            // The SF2 envelope expresses it exactly when the lane holds at full level first: a decay of that
            // length ending at silence. Otherwise the two-stage shape is approximated by the first stage.
            if (env.sustainDecaySeconds > 0.005 && env.sustainLevel > 0.99) {
              decaySeconds = env.sustainDecaySeconds;
              sustainLevel = 0.0;
            } else if (isGenesisSource && sustainLevel < 0.99 && decaySeconds > 0.001) {
              // SF2 2.04 §8.1.2: decayVolEnv states the time for a full 100 dB (1000 cB) drop, so scale
              // YM2612 time-to-sustain to the full 1000 cB slope.
              const double attenCb =
                  std::clamp(-200.0 * std::log10(std::clamp(sustainLevel, 1e-5, 1.0)), 1.0, 1000.0);
              decaySeconds = decaySeconds * (1000.0 / attenCb);
            }
            writeU16LE(igenChunk, 36);
            writeU16LE(igenChunk, signedGenerator(hubTimecents(decaySeconds)));
            writeU16LE(igenChunk, 37);
            writeU16LE(igenChunk, hubCentibels(sustainLevel));
            writeU16LE(igenChunk, 38);
            // An N64 key-off release is linear in gain; the SF2 releaseVolEnv is exponential in dB. Scaling the
            // stated time by 3.5 makes the exponential segment fall at the same average rate as the linear one
            // while the release is short enough to hear; a >=30 s lane is a hold and is left alone.
            const double releaseSec = env.linearRelease
                                          ? (env.releaseSeconds >= 30.0 ? env.releaseSeconds
                                                                        : env.releaseSeconds * 3.5)
                                          : env.releaseSeconds;
            writeU16LE(igenChunk, signedGenerator(hubTimecents(std::max(releaseSec, 0.002))));
            // attack(34), hold(35), decay(36), sustain(37), release(38): five records. The delay generator is not
            // written - the lane's delay is the depth ramp, which is a MIDI CC1 shape, not an SF2 envelope segment.
            igenCount += 5;
          }
        }
        // initialAttenuation: the hub region's level, in centibels. A region above unity cannot be expressed
        // (the generator has no gain) and is clamped to 0 dB; the plan's report counts those.
        const double level = zone.volume > 1.0 ? 1.0 : (zone.volume > 0.0 ? zone.volume : 1e-5);
        writeU16LE(igenChunk, 48);
        writeU16LE(igenChunk, hubCentibels(level));
        ++igenCount;
        // Tuning: the PCM row's own cents plus the region's ratio. The row owns the rate/root it was decoded
        // at; the zone owns only what the region states.
        const double zonePitchCents = static_cast<double>(zoneSample.fineTuneCents) + zone.ratioCents;
        int coarse = static_cast<int>(std::lround(zonePitchCents / 100.0));
        int fine = static_cast<int>(std::lround(zonePitchCents - static_cast<double>(coarse) * 100.0));
        if (fine > 50) {
          fine -= 100;
          ++coarse;
        } else if (fine < -50) {
          fine += 100;
          --coarse;
        }
        if (coarse != 0) {
          writeU16LE(igenChunk, 51);
          writeU16LE(igenChunk, signedGenerator(std::clamp(coarse, -120, 120)));
          ++igenCount;
        }
        writeU16LE(igenChunk, 52);
        writeU16LE(igenChunk, signedGenerator(fine));
        ++igenCount;
        writeU16LE(igenChunk, 54);
        writeU16LE(igenChunk, static_cast<std::uint16_t>(zoneSample.loopRepeat ? 1 : 0));
        ++igenCount;
        // THE ROOT: a key-selected kit piece sounds at the pitch its record states (or at the sample's own root
        // when it states none), so the SF2 root follows from that - an AKAO kit's `relUnityKey` can differ from
        // the articulation's. A melodic region keeps the row's own root.
        const int desiredKey = zone.rootIsKey ? zone.soundingKey : zoneSample.unityKey;
        const int rootKey = zone.rootIsKey
                                ? std::clamp(zone.rootKey + zoneSample.unityKey - desiredKey, 0, 127)
                                : std::clamp(zoneSample.unityKey, 0, 127);
        writeU16LE(igenChunk, 58);
        writeU16LE(igenChunk, static_cast<std::uint16_t>(rootKey));
        ++igenCount;
        writeU16LE(igenChunk, 53);  // sampleID must be the zone's last generator
        writeU16LE(igenChunk, static_cast<std::uint16_t>(variantZoneSample[v][z]));
        ++igenCount;
        ++ibagCount;
      }
    }
    writeFixedString(instChunk, "EOI", 20);
    writeU16LE(instChunk, static_cast<std::uint16_t>(ibagCount));
    writeU16LE(ibagChunk, static_cast<std::uint16_t>(igenCount));
    writeU16LE(ibagChunk, 0);
    std::vector<std::uint8_t> imodChunk(10, 0);
    writeU16LE(igenChunk, 0);
    writeU16LE(igenChunk, 0);

    // phdr/pbag/pmod/pgen: one preset per variant that has an instrument, at its own patch and bank.
    std::vector<std::uint8_t> phdrChunk;
    std::vector<std::uint8_t> pbagChunk;
    std::vector<std::uint8_t> pgenChunk;
    std::size_t pbagCount = 0;
    std::size_t pgenCount = 0;
    std::size_t presetsWritten = 0;
    for (std::size_t v = 0; v < plan.variants.size(); ++v) {
      if (instrumentOfVariant[v] < 0) continue;
      const HubExportVariant& variant = plan.variants[v];
      writeFixedString(phdrChunk, variant.name, 20);
      writeU16LE(phdrChunk, static_cast<std::uint16_t>(std::clamp(variant.patch, 0, 127)));
      writeU16LE(phdrChunk, static_cast<std::uint16_t>(variant.drum ? 128 : 0));
      writeU16LE(phdrChunk, static_cast<std::uint16_t>(pbagCount));
      for (int k = 0; k < 3; ++k) writeU32LE(phdrChunk, 0);
      writeU16LE(pbagChunk, static_cast<std::uint16_t>(pgenCount));
      writeU16LE(pbagChunk, 0);
      writeU16LE(pgenChunk, 41);
      writeU16LE(pgenChunk, static_cast<std::uint16_t>(instrumentOfVariant[v]));
      ++pbagCount;
      ++pgenCount;
      ++presetsWritten;
    }
    writeFixedString(phdrChunk, "EOP", 20);
    writeU16LE(phdrChunk, 255);
    writeU16LE(phdrChunk, 255);
    writeU16LE(phdrChunk, static_cast<std::uint16_t>(pbagCount));
    for (int k = 0; k < 3; ++k) writeU32LE(phdrChunk, 0);
    writeU16LE(pbagChunk, static_cast<std::uint16_t>(pgenCount));
    writeU16LE(pbagChunk, 0);
    std::vector<std::uint8_t> pmodChunk(10, 0);
    writeU16LE(pgenChunk, 0);
    writeU16LE(pgenChunk, 0);

    writeChunk(pdtaBody, "phdr", phdrChunk);
    writeChunk(pdtaBody, "pbag", pbagChunk);
    writeChunk(pdtaBody, "pmod", pmodChunk);
    writeChunk(pdtaBody, "pgen", pgenChunk);
    writeChunk(pdtaBody, "inst", instChunk);
    writeChunk(pdtaBody, "ibag", ibagChunk);
    writeChunk(pdtaBody, "imod", imodChunk);
    writeChunk(pdtaBody, "igen", igenChunk);
    writeChunk(pdtaBody, "shdr", shdrChunk);

    if (report != nullptr) {
      report->push_back("hub SF2: " + std::to_string(presetsWritten) + " preset(s), " +
                        std::to_string(usedSamples.size()) + " sample(s), " + std::to_string(ibagCount) +
                        " instrument zone(s)");
      if (presetsWithNoZones > 0) {
        report->push_back("hub SF2: " + std::to_string(presetsWithNoZones) +
                          " preset(s) had no resolvable zone and are not written");
      }
      if (zonesDropped > 0) {
        report->push_back("hub SF2: " + std::to_string(zonesDropped) +
                          " zone(s) named a sample outside the decoded set; dropped, not aliased");
      }
      std::size_t envelopes = 0;
      std::size_t lfos = 0;
      std::size_t drumZones = 0;
      for (const HubExportVariant& variant : plan.variants) {
        if (variant.envelopeBaked && !variant.zones.empty()) ++envelopes;
        if (variant.lfoBaked && !variant.zones.empty()) ++lfos;
        if (variant.drum) drumZones += variant.zones.size();
      }
      if (envelopes > 0) {
        report->push_back("hub SF2: " + std::to_string(envelopes) +
                          " preset(s) carry the hub ADSR as their volume envelope (attack/decay/sustain/release)");
      }
      if (lfos > 0) {
        report->push_back("hub SF2: " + std::to_string(lfos) +
                          " preset(s) carry the vibrato rate in Hz (freqModLFO); the MIDI's CC1 drives the depth");
      }
      if (drumZones > 0) {
        report->push_back("hub SF2: " + std::to_string(drumZones) +
                          " kit zone(s) in bank 128, each key at its own root (the key selects the piece)");
      }
      if (zonesKept == 0) report->push_back("hub SF2: WARNING no zone survived");
    }
  }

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
  if (!out.good()) {
    if (error != nullptr) *error = "Failed to write output file: " + path;
    return false;
  }
  return true;
}

}  // namespace akseq::exporter

