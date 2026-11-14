// Akao Sequencer — GameCube JAudio input -> hub projection (implementation). Contract: gc_import.h.

#include "akseq/codec/gc/gc_import.h"

#include "akseq/codec/gc/gc_audio_archive.h"
#include "akseq/codec/gc/gc_bms.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <span>
#include <map>
#include <string>
#include <utility>

namespace akseq::codec::gc {
namespace {

[[nodiscard]] Result<GcImportResult> refuse(Code code, std::string detail) {
  return {.error = {.code = code, .detail = std::move(detail), .offset = 0}};
}

// The tick at which a byte offset is reached, from the decoded command list (the loop start is a byte offset).
[[nodiscard]] std::int32_t tickAtOffset(const GcBmsSequence& sequence, std::uint32_t offset) {
  for (const GcBmsCommand& command : sequence.commands) {
    if (command.offset == offset) return static_cast<std::int32_t>(command.tick);
  }
  return 0;
}

}  // namespace

Result<GcImportResult> importGcSong(const GcSetImage& set, std::size_t sourceSlot,
                                    const GcImportOptions& options) {
  if (sourceSlot >= set.sequences.size()) {
    return refuse(Code::UnsupportedValue, "sequence slot " + std::to_string(sourceSlot) + " is out of range (" +
                                              std::to_string(set.sequences.size()) + " documents)");
  }
  if (set.audioArchive.empty()) {
    return refuse(Code::UnsupportedValue,
                  "the set has no JAudio v2 audio archive, so the song has no bank: the Wind Waker demo's "
                  "JAI v1 init container is a separate format and is not supported by this import yet");
  }
  const GcSequenceDocument& document = set.sequences[sourceSlot];
  GcImportResult result;
  result.documentName = document.name;
  auto decoded = decodeBms(document.bytes);
  if (!decoded.ok()) {
    return refuse(decoded.error.code, "sequence " + document.name + ": " + decoded.error.detail + " at " +
                                          std::to_string(decoded.error.offset));
  }
  const GcBmsSequence& sequence = decoded.value;
  if (sequence.notes.empty()) {
    return refuse(Code::NoSequence, "sequence " + document.name + " has no notes");
  }
  auto archive = parseAudioArchive(set.audioArchive);
  if (!archive.ok()) return refuse(archive.error.code, "audio archive: " + archive.error.detail);

  // THE BANK: the document's first bank-select, unless the caller named one, else the first bank.
  int bankId = options.bankId;
  if (bankId < 0) {
    for (const GcBmsCommand& command : sequence.commands) {
      if (command.opcode == 0xE2 && command.operandCount >= 1) {
        bankId = command.operands[0];
        break;
      }
    }
  }
  const GcBank* bank = nullptr;
  if (bankId >= 0) bank = findBank(archive.value, bankId);
  if (bank == nullptr) {
    if (archive.value.banks.empty()) return refuse(Code::NoSequence, "the audio archive has no IBNK bank");
    if (bankId >= 0) {
      result.report.push_back("bank " + std::to_string(bankId) +
                              " named by the sequence is not in the archive; the first bank is used");
    }
    bank = &archive.value.banks.front();
    bankId = bank->id;
  }
  result.bankId = bankId;
  // Extracted trees prefix the archive file names (a flat extraction gives "AudioRes__Waves__X.aw" for the
  // wave system's "X.aw"), so a name is accepted verbatim, as a "_"-suffixed name, or as a plain suffix.
  const auto loader = [&set](std::string_view name) -> std::span<const std::uint8_t> {
    const std::string wanted(name);
    for (const GcWaveArchiveBlob& wave : set.waveArchives) {
      if (wave.name == wanted) return {wave.bytes.data(), wave.bytes.size()};
    }
    for (const GcWaveArchiveBlob& wave : set.waveArchives) {
      if (wave.name.size() > wanted.size() + 1 &&
          wave.name.compare(wave.name.size() - wanted.size() - 1, wanted.size() + 1, "_" + wanted) == 0) {
        return {wave.bytes.data(), wave.bytes.size()};
      }
    }
    for (const GcWaveArchiveBlob& wave : set.waveArchives) {
      if (wave.name.size() > wanted.size() &&
          wave.name.compare(wave.name.size() - wanted.size(), wanted.size(), wanted) == 0) {
        return {wave.bytes.data(), wave.bytes.size()};
      }
    }
    return {};
  };
  auto material = buildHubMaterial(archive.value, *bank, loader);
  if (!material.ok()) return refuse(material.error.code, "bank " + std::to_string(bankId) + ": " + material.error.detail);
  result.material = std::move(material.value);
  result.report.insert(result.report.end(), result.material.notProjected.begin(), result.material.notProjected.end());

  hub::HubScore& score = result.score;
  score.provenance.sourceDriver = "gc";
  score.provenance.sourceName = document.name;
  score.provenance.sourceContainer = "gcj1";
  score.provenance.nativeAnchor = false;
  score.timing.ticksPerQuarter = sequence.timebase != 0 ? static_cast<int>(sequence.timebase) : 48;
  score.timing.loop.kind = hub::HubLoopKind::None;

  // TIMING: tempo events at their ticks; the first one (or the engine default) is the initial BPM.
  std::map<std::int32_t, double> tempos;
  for (const GcBmsCommand& command : sequence.commands) {
    if (command.opcode != 0xE0 || command.operandCount < 2) continue;
    const auto raw = static_cast<std::int16_t>((command.operands[0] << 8) | command.operands[1]);
    if (raw > 0) tempos[static_cast<std::int32_t>(command.tick)] = static_cast<double>(raw);
  }
  if (tempos.empty()) tempos[0] = 120.0;
  score.timing.tempoMap.clear();
  for (const auto& [tick, bpm] : tempos) score.timing.tempoMap.push_back({.tick = tick, .bpm = bpm});
  score.timing.meterMap.push_back({.tick = 0, .numerator = 4, .denominator = 4});

  // SAMPLES: source encoding preserved; the hub's dataRef points at the set-image blob the caller owns.
  for (std::size_t i = 0; i < result.material.samples.size(); ++i) {
    const GcHubSampleMaterial& sample = result.material.samples[i];
    hub::HubSample hubSample;
    hubSample.id = sample.id;
    hubSample.name = sample.name;
    hubSample.encoding = sample.encoding;
    hubSample.sampleRate = sample.sampleRate;
    hubSample.rootKey = sample.rootKey;
    hubSample.tuneCents = 0;
    hubSample.encodedBytes = sample.encodedBytes;
    hubSample.loop.start = sample.loopStart;
    hubSample.loop.end = sample.loopEnd;
    hubSample.loop.repeat = sample.loops;
    hubSample.dataRef = "gcj1:" + std::to_string(i);
    score.samples.push_back(std::move(hubSample));
  }
  for (const GcHubInstrumentMaterial& instrument : result.material.instruments) {
    hub::HubInstrument hubInstrument;
    hubInstrument.id = instrument.id;
    hubInstrument.name = "GC program " + std::to_string(instrument.program);
    hubInstrument.kind = hub::HubInstrument::Kind::Melodic;
    for (const GcHubRegion& region : instrument.regions) {
      hubInstrument.regions.push_back({.lowKey = region.lowKey,
                                       .highKey = region.highKey,
                                       .sample = region.sample,
                                       .volume = region.volume});
    }
    if (!hubInstrument.regions.empty()) score.instruments.push_back(std::move(hubInstrument));
  }

  // TRACKS + NOTES + PROGRAM TIMELINES. The root segment (sentinel track id) carries no music notes.
  const auto instrumentIdForProgram = [&](int program) -> std::string {
    for (const GcHubInstrumentMaterial& instrument : result.material.instruments) {
      if (instrument.program == program) return instrument.id;
    }
    return {};
  };
  std::map<int, hub::HubTrack> tracks;
  const auto ensureTrack = [&](int id) -> hub::HubTrack& {
    auto found = tracks.find(id);
    if (found == tracks.end()) {
      hub::HubTrack track;
      track.id = id;
      track.voiceKind = "melodic";
      found = tracks.emplace(id, std::move(track)).first;
    }
    return found->second;
  };
  for (const GcBmsNote& note : sequence.notes) {
    if (note.track == kRootTrackId) continue;
    hub::HubTrack& track = ensureTrack(static_cast<int>(note.track));
    hub::HubNote hubNote;
    hubNote.startTick = static_cast<std::int32_t>(note.tick);
    hubNote.durationTicks = static_cast<std::int32_t>(note.hasGate ? std::max<std::uint32_t>(note.gateTicks, 1) : 1);
    hubNote.pitch = static_cast<double>(note.pitch) + static_cast<double>(sequence.transpose);
    hubNote.velocity = std::clamp(static_cast<double>(note.velocity) / 127.0, 0.0, 1.0);
    track.notes.push_back(hubNote);
    track.endTick = std::max(track.endTick, hubNote.startTick + hubNote.durationTicks);
    ++result.noteCount;
  }
  std::size_t outOfRangePrograms = 0;
  for (const GcBmsCommand& command : sequence.commands) {
    if (command.opcode != 0xE3 || command.operandCount < 1) continue;  // program select
    if (command.track == kRootTrackId) continue;
    const int program = static_cast<int>(command.operands[0]);
    if (program < 0 || program > 127) {
      // The hub's program identity is 0..127; the shell's driver writes 0xFF where no instrument is selected.
      ++outOfRangePrograms;
      continue;
    }
    hub::HubTrack& track = ensureTrack(static_cast<int>(command.track));
    hub::HubProgramChange change;
    change.tick = static_cast<std::int32_t>(command.tick);
    change.program = program;
    change.instrumentId = instrumentIdForProgram(program);
    track.programs.push_back(change);
  }
  for (auto& [id, track] : tracks) {
    std::sort(track.notes.begin(), track.notes.end(),
              [](const hub::HubNote& left, const hub::HubNote& right) { return left.startTick < right.startTick; });
    std::sort(track.programs.begin(), track.programs.end(),
              [](const hub::HubProgramChange& left, const hub::HubProgramChange& right) {
                return left.tick < right.tick;
              });
    score.tracks.push_back(std::move(track));
  }
  std::sort(score.tracks.begin(), score.tracks.end(),
            [](const hub::HubTrack& left, const hub::HubTrack& right) { return left.id < right.id; });
  result.trackCount = score.tracks.size();
  for (const hub::HubTrack& track : score.tracks) {
    score.timing.lengthTicks = std::max(score.timing.lengthTicks, track.endTick);
  }

  // THE DISPLAY MODEL (gc_import.h): the editor views draw the CANONICAL model, and this family has no
  // AKAO-shaped source stream, so it is built from the projected notes. Playback reads `score`; these events
  // exist only so the roll/lanes have something true to draw, and the report says so.
  result.sequence.ppqn = score.timing.ticksPerQuarter;
  if (!score.tracks.empty()) {
    const std::size_t bits = std::min<std::size_t>(score.tracks.size(), 63);
    result.sequence.trackBits = (1ull << bits) - 1;
  }
  result.sequence.length = 0;  // image-less model: no byte length to state
  for (const hub::HubTrack& hubTrack : score.tracks) {
    codec::akao::Track track;
    track.offset = static_cast<std::uint32_t>(hubTrack.id);
    track.endTick = hubTrack.endTick;
    for (const hub::HubNote& hubNote : hubTrack.notes) {
      codec::akao::Event event;
      event.offset = static_cast<std::uint32_t>(track.events.size());
      event.opcode = 0x80;  // a legal AKAO note opcode; the fields below are what every consumer reads
      event.category = codec::akao::Category::Note;
      event.mnemonic = "Note";
      event.tick = hubNote.startTick;
      event.deltaTime = hubNote.durationTicks;
      event.duration = hubNote.durationTicks;
      event.key = std::clamp(static_cast<int>(std::lround(hubNote.pitch)), 0, 127);
      event.operand = event.key;
      track.events.push_back(event);
    }
    result.sequence.tracks.push_back(std::move(track));
  }

  // LOOP: the measured back-edge. Its start tick is the command at the loop-start offset.
  if (sequence.hasLoop && sequence.loopEndTick > 0) {
    score.timing.loop.kind = hub::HubLoopKind::Infinite;
    score.timing.loop.startTick = tickAtOffset(sequence, sequence.loopStartOffset);
    score.timing.loop.endTick = static_cast<std::int32_t>(sequence.loopEndTick);
  }

  result.report.push_back("projected " + std::to_string(result.noteCount) + " notes over " +
                          std::to_string(result.trackCount) + " tracks; " +
                          std::to_string(score.samples.size()) + " source-encoded samples, " +
                          std::to_string(score.instruments.size()) + " instruments; bank " +
                          std::to_string(bankId) + " (wave bank " + std::to_string(bank->waveBankId) + ")");
  result.report.push_back("display model: " + std::to_string(result.sequence.tracks.size()) +
                          " canonical track(s) built from the projected notes for the editor views; playback "
                          "reads the hub score, not this model");
  if (sequence.hasLoop) {
    result.report.push_back("loop projected: ticks " + std::to_string(score.timing.loop.startTick) + ".." +
                            std::to_string(score.timing.loop.endTick));
  } else {
    result.report.push_back("no loop back-edge found; the song plays once");
  }
  if (outOfRangePrograms != 0) {
    result.report.push_back(std::to_string(outOfRangePrograms) +
                            " program selects with out-of-range numbers (0xFF = no instrument) are not projected");
  }
  if (!set.loaderNotes.empty()) {
    result.report.insert(result.report.end(), set.loaderNotes.begin(), set.loaderNotes.end());
  }
  if (score.tracks.empty()) return refuse(Code::NoSequence, "sequence " + document.name + " projected no tracks");
  return {.value = std::move(result)};
}

}  // namespace akseq::codec::gc
