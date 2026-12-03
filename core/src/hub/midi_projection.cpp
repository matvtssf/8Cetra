// Akao Sequencer — MIDI import -> hub projection (docs/156 increment 7).

#include "akseq/hub/midi_projection.h"

#include "akseq/hub/psx_projection.h"
#include "akseq/midi/midi_import.h"
#include "akseq/sf2/sf2_import.h"

#include <algorithm>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace akseq::hub {
namespace {

std::string sampleId(std::size_t index) {
  return "sf2:smp:" + std::to_string(index);
}

std::string presetId(std::size_t index) {
  return "sf2:preset:" + std::to_string(index);
}

// Rewrite a line's projection-family prefix without changing anything else.
std::string asMidiLine(std::string line) {
  const std::string from = "psx projection";
  const std::size_t at = line.find(from);
  if (at == 0) line.replace(0, from.size(), "midi projection");
  return line;
}

}  // namespace

MidiProjectionResult projectMidiImport(const midi::MidiAnalysis& analysis,
                                       const midi::MidiImportResult& imported,
                                       const MidiProjectionOptions& options) {
  MidiProjectionResult result;

  // The shared AKAO-model walk carries notes (ties folded the player's way), tempo/meter maps and loops.
  PsxProjectionOptions shared;
  shared.sourceDriver = "midi";
  shared.sourceName = options.sourceName.empty() ? analysis.songName : options.sourceName;
  shared.sourceContainer = options.sourceContainer;
  shared.decodedAt = options.decodedAt;
  shared.nativeAnchor = false;  // an imported MIDI document has no source image to anchor bytes to
  // THE MIDI IMPORT'S PER-NOTE VELOCITY IS SOURCE DATA, not a default: the model has no velocity byte, so the
  // importer keeps it in this side table keyed by each note event's offset. Forward it to the shared walk.
  shared.velocities = &imported.velocities;
  const PsxProjectionResult base = projectPsxSequence(imported.sequence, nullptr, shared);
  result.score = base.score;
  result.score.provenance.sourceDriver = "midi";
  result.score.provenance.nativeAnchor = false;
  for (const std::string& line : base.report) {
    // The shared walk's "no bank supplied" line becomes the MIDI-specific statement below.
    if (line.find("no bank supplied") != std::string::npos) continue;
    result.report.push_back(asMidiLine(line));
  }

  // ---- the analysis facts --------------------------------------------------------------------
  char summary[512];
  std::snprintf(summary, sizeof(summary),
                "midi projection: source format %d, division %d ticks/quarter rebased onto the model's "
                "%d PPQN; %zu active channel(s), %d note(s), peak %d simultaneous voice(s), %.2f s",
                analysis.format, analysis.division, result.score.timing.ticksPerQuarter,
                analysis.channels.size(), analysis.noteCount, analysis.peakNotes,
                analysis.estimatedSeconds);
  result.report.push_back(summary);
  if (!imported.report.empty()) {
    for (const std::string& line : imported.report) {
      result.report.push_back("midi projection: import report: " + line);
    }
  }
  for (const midi::MidiDroppedFeature& dropped : analysis.dropped) {
    result.report.push_back("midi projection: NOT converted (named, not silently dropped): " +
                            dropped.feature + " x" + std::to_string(dropped.count) + " — " +
                            dropped.reason);
  }

  // ---- the optional sound library identity ----------------------------------------------------
  if (options.library == nullptr) {
    result.report.push_back("midi projection: no SoundFont library loaded; no sample/instrument "
                            "identities projected");
  } else {
    const sf2::Sf2File& file = options.library->file;
    result.report.push_back("midi projection: sound library '" + file.name + "' supplies " +
                            std::to_string(file.samples.size()) + " sample(s) and " +
                            std::to_string(file.presets.size()) + " preset(s), projected as "
                            "sample/instrument identities (PCM s16)");
    for (std::size_t i = 0; i < file.samples.size(); ++i) {
      const sf2::Sf2Sample& source = file.samples[i];
      HubSample sample;
      sample.id = sampleId(i);
      sample.name = source.name;
      sample.encoding = "pcm_s16";
      sample.sampleRate = source.sampleRate;
      sample.rootKey = source.unityKey;
      sample.tuneCents = source.fineTuneCents;
      sample.encodedBytes = static_cast<std::uint32_t>(source.pcm.size() * sizeof(std::int16_t));
      sample.loop.start = source.loopStart;
      sample.loop.end = source.loopEnd;
      sample.loop.repeat = source.loop;
      result.score.samples.push_back(std::move(sample));
    }
    for (std::size_t i = 0; i < file.presets.size(); ++i) {
      const sf2::Sf2Preset& preset = file.presets[i];
      HubInstrument instrument;
      instrument.id = presetId(i);
      instrument.name = preset.name;
      instrument.gmBank = preset.bank;
      instrument.gmPatch = preset.program;
      if (preset.bank >= 128) instrument.kind = HubInstrument::Kind::Drum;
      for (const sf2::Sf2PresetZone& presetZone : preset.zones) {
        if (presetZone.instrumentIndex < 0 ||
            static_cast<std::size_t>(presetZone.instrumentIndex) >= file.instruments.size()) {
          continue;
        }
        const sf2::Sf2Instrument& sourceInstrument =
            file.instruments[static_cast<std::size_t>(presetZone.instrumentIndex)];
        for (const sf2::Sf2Zone& zone : sourceInstrument.zones) {
          if (zone.sampleIndex < 0) continue;
          const int low = std::max(presetZone.keyLow, zone.keyLow);
          const int high = std::min(presetZone.keyHigh, zone.keyHigh);
          if (low > high) continue;
          HubRegion region;
          region.lowKey = low;
          region.highKey = high;
          region.sample = sampleId(static_cast<std::size_t>(zone.sampleIndex));
          region.volume = 1.0;
          instrument.regions.push_back(std::move(region));
          if (instrument.kind == HubInstrument::Kind::Drum) {
            HubDrumRecord record;
            record.key = low;
            record.sample = sampleId(static_cast<std::size_t>(zone.sampleIndex));
            record.relUnityKey = zone.rootKey >= 0 ? zone.rootKey : low;
            record.volume = 100;
            instrument.drumRecords.push_back(std::move(record));
          }
        }
      }
      result.score.instruments.push_back(std::move(instrument));
    }
  }

  // ---- the program timeline's identities ------------------------------------------------------
  // The shared walk fills `programs` from the converted model's 0xA1 events with the PS1 bank namespace. A MIDI
  // document's instruments are the SoundFont presets projected above, so each change is resolved to the preset
  // its program names (melodic bank 0 first, then any matching bank) and the id is CLEARED where nothing
  // matches — a consumer must never follow "psx:art:N" into a bank this document does not have. A program with
  // no identity keeps its GM number, which is data rather than a fabricated id.
  int resolvedPrograms = 0;
  int unresolvedPrograms = 0;
  for (HubTrack& track : result.score.tracks) {
    for (HubProgramChange& change : track.programs) {
      change.instrumentId.clear();
      if (options.library != nullptr) {
        const sf2::Sf2File& file = options.library->file;
        std::size_t match = file.presets.size();
        for (std::size_t i = 0; i < file.presets.size(); ++i) {
          if (file.presets[i].program != change.program) continue;
          if (file.presets[i].bank == 0) {
            match = i;
            break;
          }
          if (match == file.presets.size()) match = i;
        }
        if (match < file.presets.size()) change.instrumentId = presetId(match);
      }
      if (change.instrumentId.empty()) {
        ++unresolvedPrograms;
      } else {
        ++resolvedPrograms;
      }
    }
  }
  result.report.push_back("midi projection: " + std::to_string(resolvedPrograms) +
                          " program change(s) resolved to a SoundFont preset; " +
                          std::to_string(unresolvedPrograms) +
                          " keep their GM program number without an instrument identity");
  return result;
}

}  // namespace akseq::hub
