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

GcTempoProjection projectTempoMap(const GcBmsSequence& sequence) {
  GcTempoProjection out;
  std::map<std::int32_t, double> onPath;
  std::map<std::int32_t, double> onBranch;
  for (const GcBmsCommand& command : sequence.commands) {
    if (command.opcode != 0xE0 || command.operandCount < 2) continue;
    const auto raw = static_cast<std::int16_t>((command.operands[0] << 8) | command.operands[1]);
    if (raw <= 0) continue;
    const auto tick = static_cast<std::int32_t>(command.tick);
    // LAST WRITER WINS INSIDE ONE TICK, and that is the engine's own order: a root that states two tempos
    // back to back means the second one (measured on 19 TP documents - d_lv02 89 -> 130 at tick 0, demo10
    // 500 -> 76, e_dg01 88 -> 70 -> 84). The commands are in walk order, which is file order along one path.
    if (!command.conditional) {
      onPath[tick] = static_cast<double>(raw);
      continue;
    }
    onBranch[tick] = static_cast<double>(raw);
    if (out.conditionalCommands == 0) {
      out.conditionalFirstTick = tick;
      out.conditionalLastTick = tick;
      out.conditionalSlowestBpm = static_cast<double>(raw);
      out.conditionalFastestBpm = static_cast<double>(raw);
    }
    ++out.conditionalCommands;
    out.conditionalFirstTick = std::min(out.conditionalFirstTick, tick);
    out.conditionalLastTick = std::max(out.conditionalLastTick, tick);
    out.conditionalSlowestBpm = std::min(out.conditionalSlowestBpm, static_cast<double>(raw));
    out.conditionalFastestBpm = std::max(out.conditionalFastestBpm, static_cast<double>(raw));
  }
  // A document whose default path states no tempo keeps the branch tempos rather than being handed 120 BPM:
  // the walk cannot know which branch plays, and the branch's own tempo is the better guess. Named in the
  // import report by `fallbackCommands`.
  if (onPath.empty() && !onBranch.empty()) {
    onPath = onBranch;
    out.fallbackCommands = out.conditionalCommands;
  }
  if (onPath.empty()) onPath[0] = 120.0;
  out.points.reserve(onPath.size());
  for (const auto& [tick, bpm] : onPath) out.points.push_back({.tick = tick, .bpm = bpm});
  return out;
}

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

  // THE BANKS: a JAudio v2 document selects its bank PER TRACK (0xE2 comes on the track that will use it), so
  // the song can need rows from several IBNK banks. The old code took the document's FIRST bank-select and used
  // it for every track, which silently resolved the other tracks' programs against the wrong bank (measured on
  // TP 1vs1.bms: tracks select bank 13 AND bank 11; the user's "same instrument for every note", 2026-11-14).
  if (archive.value.banks.empty()) return refuse(Code::NoSequence, "the audio archive has no IBNK bank");
  std::vector<int> banksUsed;
  const auto addBank = [&](int id) {
    if (findBank(archive.value, id) == nullptr) return;
    if (std::find(banksUsed.begin(), banksUsed.end(), id) == banksUsed.end()) banksUsed.push_back(id);
  };
  if (options.bankId >= 0) {
    addBank(options.bankId);
  } else {
    for (const GcBmsCommand& command : sequence.commands) {
      if (command.opcode == 0xE2 && command.operandCount >= 1) addBank(static_cast<int>(command.operands[0]));
    }
  }
  if (banksUsed.empty()) banksUsed.push_back(archive.value.banks.front().id);
  result.banksUsed = banksUsed;
  const int primaryBankId = banksUsed.front();
  result.bankId = primaryBankId;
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
  for (int usedBankId : banksUsed) {
    const GcBank* usedBank = findBank(archive.value, usedBankId);
    auto material = buildHubMaterial(archive.value, *usedBank, loader);
    if (!material.ok()) {
      return refuse(material.error.code, "bank " + std::to_string(usedBankId) + ": " + material.error.detail);
    }
    result.material.samples.insert(result.material.samples.end(),
                                   std::make_move_iterator(material.value.samples.begin()),
                                   std::make_move_iterator(material.value.samples.end()));
    result.material.instruments.insert(result.material.instruments.end(),
                                       std::make_move_iterator(material.value.instruments.begin()),
                                       std::make_move_iterator(material.value.instruments.end()));
    for (const std::string& line : material.value.notProjected) {
      if (std::find(result.material.notProjected.begin(), result.material.notProjected.end(), line) ==
          result.material.notProjected.end()) {
        result.material.notProjected.push_back(line);
      }
    }
  }
  result.report.insert(result.report.end(), result.material.notProjected.begin(), result.material.notProjected.end());
  // THE DECODER'S OWN NOTES, INCLUDING THE UNMATCHED-NOTE LINE. Without this the report never said how many
  // MIDI-style notes had no note-off and were sustained to their track's end - the line that explains voices piling
  // up in the pool (2026-11-14, the Zora 256-voice measurement).
  for (const std::string& line : sequence.notProjected) {
    if (std::find(result.report.begin(), result.report.end(), line) == result.report.end()) {
      result.report.push_back(line);
    }
  }
  // EACH TRACK'S BANK TIMELINE: 0xE2 changes the bank the track's later 0xE3 programs belong to.
  std::map<int, std::vector<std::pair<std::int32_t, int>>> trackBanks;
  for (const GcBmsCommand& command : sequence.commands) {
    if (command.opcode != 0xE2 || command.operandCount < 1 || command.track == kRootTrackId) continue;
    const int selected = static_cast<int>(command.operands[0]);
    if (findBank(archive.value, selected) == nullptr) continue;
    trackBanks[static_cast<int>(command.track)].push_back(
        {static_cast<std::int32_t>(command.tick), selected});
  }
  for (auto& [track, timeline] : trackBanks) {
    std::sort(timeline.begin(), timeline.end(),
              [](const auto& left, const auto& right) { return left.first < right.first; });
  }
  const auto bankAt = [&](int track, std::int32_t tick) {
    int selected = primaryBankId;
    const auto found = trackBanks.find(track);
    if (found != trackBanks.end()) {
      for (const auto& [entryTick, bankId] : found->second) {
        if (entryTick > tick) break;
        selected = bankId;
      }
    }
    return selected;
  };

  hub::HubScore& score = result.score;
  score.provenance.sourceDriver = "gc";
  score.provenance.sourceName = document.name;
  score.provenance.sourceContainer = "gcj1";
  score.provenance.nativeAnchor = false;
  score.timing.ticksPerQuarter = sequence.timebase != 0 ? static_cast<int>(sequence.timebase) : 48;
  score.timing.loop.kind = hub::HubLoopKind::None;

  // TIMING: the tempo map is the document's DEFAULT path - the one that takes no conditional branch. A
  // position-dispatch document (TP field_link_day.bms) states a tempo per position handler, and the walker
  // records every handler on the dispatcher's clock; projecting all of them made the intro play at the
  // handler the walk visited last (docs/236). `projectTempoMap` is the one home of that rule.
  const GcTempoProjection tempo = projectTempoMap(sequence);
  score.timing.tempoMap = tempo.points;
  score.timing.meterMap.push_back({.tick = 0, .numerator = 4, .denominator = 4});
  if (tempo.conditionalCommands != 0) {
    char line[512];
    std::snprintf(line, sizeof(line),
                  "%zu tempo command(s) sit on a conditional branch (a 0xC4/0xC8 target the decoder cannot "
                  "evaluate) and are NOT in the tempo map: the map is the path that takes no conditional "
                  "branch. Dropped: ticks %d..%d, %.0f..%.0f BPM. Playback therefore sounds the sequence's "
                  "default path; a game-driven position change would sound its own handler instead.",
                  tempo.conditionalCommands, tempo.conditionalFirstTick, tempo.conditionalLastTick,
                  tempo.conditionalSlowestBpm, tempo.conditionalFastestBpm);
    result.report.push_back(line);
    if (tempo.fallbackCommands != 0) {
      result.report.push_back(
          "WARNING: this document states no tempo on its default path, so the tempo map uses the " +
          std::to_string(tempo.fallbackCommands) +
          " tempo command(s) that sit on a conditional branch; which branch the game takes is not knowable "
          "from the sequence alone");
    }
  }
  // THE SAME LIMITATION, FOR NOTES (named, not changed): a note on a conditional branch is projected at the
  // tick the branch was reached, and the walker cannot know whether the engine ever plays it.
  std::size_t conditionalNotes = 0;
  for (const GcBmsNote& note : sequence.notes) {
    if (note.conditional) ++conditionalNotes;
  }
  if (conditionalNotes != 0) {
    result.report.push_back(
        std::to_string(conditionalNotes) + " of " + std::to_string(sequence.notes.size()) +
        " note(s) were decoded on a conditional branch and are projected at the tick that branch was reached; "
        "the decoder does not evaluate the condition, so it cannot say whether the game plays them");
  }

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
    hubInstrument.kind = instrument.percussion ? hub::HubInstrument::Kind::Drum
                                              : hub::HubInstrument::Kind::Melodic;
    for (const GcHubRegion& region : instrument.regions) {
      hubInstrument.regions.push_back({.lowKey = region.lowKey,
                                       .highKey = region.highKey,
                                       .sample = region.sample,
                                       .volume = region.volume,
                                       .pitchRatio = region.pitchRatio,
                                       .pan = region.pan,
                                       .velocityLow = region.velocityLow,
                                       .velocityHigh = region.velocityHigh});
    }
    if (!hubInstrument.regions.empty()) score.instruments.push_back(std::move(hubInstrument));
  }

  // TRACKS + NOTES + PROGRAM TIMELINES. The root segment (sentinel track id) carries no music notes.
  const auto instrumentIdForProgram = [&](int program, int selectedBank) -> std::string {
    for (const GcHubInstrumentMaterial& instrument : result.material.instruments) {
      if (instrument.program == program && instrument.id.rfind("gc:" + std::to_string(selectedBank) + ":", 0) == 0) {
        return instrument.id;
      }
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
    if (program < 0 || program > 255) {
      // JAudio program numbers are the bank's own instrument indices. Bank 11 carries 240 of them; the old
      // 0..127 clamp dropped 335 TP commands (20,769 notes kept a stale program). The wire operand is one
      // byte, so 0..255 is the widest true range; the shell's 0xFF = no instrument is still counted out.
      ++outOfRangePrograms;
      continue;
    }
    hub::HubTrack& track = ensureTrack(static_cast<int>(command.track));
    hub::HubProgramChange change;
    change.tick = static_cast<std::int32_t>(command.tick);
    change.program = program;
    change.instrumentId = instrumentIdForProgram(program, bankAt(static_cast<int>(command.track),
                                                                  static_cast<std::int32_t>(command.tick)));
    track.programs.push_back(change);
  }
  // THE JAS INSTRUMENT ENVELOPES -> HUB ADSR LANES (docs/194 §194.11, the user's "the samples do sound like they
  // have no attacks"). Every program change states an instrument; the bank's volume oscillator fits that
  // instrument's attack/decay/sustain/release. The lane is emitted at the program change's own tick, so the
  // engine (which takes the last lane at or before a note) and any lane view read the same numbers. A track whose
  // instrument states no volume oscillator keeps the engine's documented default and says so in the report.
  std::size_t envelopeLanes = 0;
  std::size_t instrumentsWithoutEnvelope = 0;
  std::size_t programChangesUnresolved = 0;  // no bank/instrument row for the change
  std::size_t percussionInstruments = 0;     // a kit's envelope is not a volume oscillator
  std::size_t pitchOscillators = 0;
  std::size_t fxOscillators = 0;
  std::size_t fxOscillatorsModulated = 0;
  std::size_t pitchOscillatorsModulated = 0;
  for (auto& trackEntry : tracks) {
    const auto id = trackEntry.first;
    auto& track = trackEntry.second;
    for (const hub::HubProgramChange& change : track.programs) {
      const GcBank* bank = findBank(archive.value, bankAt(id, change.tick));
      if (bank == nullptr) {
        ++programChangesUnresolved;
        continue;
      }
      const GcInstrument* instrument = nullptr;
      for (const GcInstrument& candidate : bank->instruments) {
        if (candidate.program == change.program) {
          instrument = &candidate;
          break;
        }
      }
      if (instrument == nullptr) {
        ++programChangesUnresolved;
        continue;
      }
      if (instrument->percussion) ++percussionInstruments;
      for (const GcOscillator& oscillator : instrument->oscillators) {
        if (oscillator.target == GcOscillatorTarget::Fx) {
          // THE FX OSCILLATOR IS THE JAS LOW-PASS. It is parsed and stored but nothing sounds it - not the engine, not
          // any writer - so counting it (and its unity state) is the only honest way to know whether a "too bright"
          // report is this or something else (docs/233 §233.16).
          ++fxOscillators;
          if (!oscillatorIsUnity(oscillator)) ++fxOscillatorsModulated;
          continue;
        }
        if (oscillator.target != GcOscillatorTarget::Pitch) continue;
        ++pitchOscillators;
        if (!oscillatorIsUnity(oscillator)) ++pitchOscillatorsModulated;
      }
      if (!instrument->envelope.valid) {
        ++instrumentsWithoutEnvelope;
        continue;
      }
      hub::HubAdsrLane lane;
      lane.tick = change.tick;
      lane.attackSeconds = instrument->envelope.attackSeconds;
      lane.decaySeconds = instrument->envelope.decaySeconds;
      lane.sustainLevel = instrument->envelope.sustainLevel;
      // The fitted four-point envelope release reads as too tight by ear (user, 2026-11-15: "ADSR R is a bit tight"); the bank's volume oscillator has a longer tail than the four-point fit keeps.
      lane.releaseSeconds = instrument->envelope.releaseSeconds * 2.0;
      lane.exponentialAttack = false;
      track.envelopes.push_back(lane);
      ++envelopeLanes;
    }
  }
  if (envelopeLanes != 0) {
    result.report.push_back("JAS bank envelope(s): " + std::to_string(envelopeLanes) +
                            " ADSR lane point(s) projected from the bank's volume oscillator (the piecewise "
                            "vector curve is fitted to attack/decay/sustain/release, docs/194 §194.11)");
  }
  if (programChangesUnresolved != 0) {
    result.report.push_back(std::to_string(programChangesUnresolved) +
                            " program change(s) name no bank/instrument row, so no ADSR lane could be projected for "
                            "them (the engine keeps its default envelope there)");
  }
  if (percussionInstruments != 0) {
    result.report.push_back(std::to_string(percussionInstruments) +
                            " program change(s) address a PERCUSSION instrument, which carries no volume oscillator: "
                            "their lanes come from the drum record, not from this pass");
  }
  if (instrumentsWithoutEnvelope != 0 && envelopeLanes == 0) {
    result.report.push_back(std::to_string(instrumentsWithoutEnvelope) +
                            " program change(s) name an instrument with no volume envelope; the engine's "
                            "documented default ADSR shapes those notes");
  }
  if (fxOscillators != 0) {
    result.report.push_back("JAS FX (low-pass) oscillator(s): " + std::to_string(fxOscillators) +
                            " on the song's instruments, " + std::to_string(fxOscillatorsModulated) +
                            " of them NOT unity; the filter is parsed and stored but neither the engine nor any "
                            "writer sounds it yet, so the source's low-pass is missing from playback and from every "
                            "export");
  }
  if (pitchOscillators != 0 && pitchOscillatorsModulated == 0) {
    // MEASURED, NOT GUESSED (docs/194 §194.7): every Pitch-target oscillator the TP corpus carries is a constant
    // unity level (rate 1, width 1, vertex 0, AS 32767), so it modulates nothing and there is no audible effect to
    // project. Saying so is the honest end of this item; the old sentence claimed an unmeasured unit guarded one.
    result.report.push_back(std::to_string(pitchOscillators) +
                            " JAS pitch oscillator(s) on used instruments are unity-constant (rate 1, width 1, "
                            "vertex 0, AS 32767): no modulation to sound (docs/194 §194.7)");
  } else if (pitchOscillators != 0) {
    result.report.push_back("JAS pitch oscillator(s) on used instruments are carried but not sounded: " +
                            std::to_string(pitchOscillators) + " oscillator(s), " +
                            std::to_string(pitchOscillatorsModulated) +
                            " with real modulation (width 1 / vertex 0, level at full scale in attack/sustain, "
                            "below it in release on 5 of TP's 6); the Pitch target's level unit is not measured "
                            "(docs/194 §194.7)");
  }
  // THE PERFORMANCE LANES (2026-11-14, user: "you can hear missing pitch bends and you can hear samples
  // getting clobbered despite notes playing in the intro"). JAS 0x94..0x9F are the PERF commands and 0xB8/B9
  // the register writes; libJAudio/JaiSeqX name register 1 as pitch bend (value / 8192 * the register-7 bend
  // range), register 0 volume, register 3 pan and PERF param 9 vibrato depth. Carry them into the hub's slides,
  // vibratos and level lanes instead of dropping them at the command scanner.
  struct MappedEffect {
    std::int32_t tick = 0;
    std::uint8_t track = 0;
    std::uint8_t opcode = 0;  // canonical display event to emit
    int value = 0;
  };
  std::vector<MappedEffect> mappedEffects;
  std::size_t reverbSendPoints = 0;
  std::size_t panPoints = 0;
  for (auto& trackEntry : tracks) {
    const auto id = trackEntry.first;
    auto& track = trackEntry.second;
    double bendRange = 12.0;  // JaiSeqX's TrackRegisters[7] default (semitones per full bend)
    double currentPitchBendSemitones = 0.0;
    for (const GcBmsCommand& command : sequence.commands) {
      if (command.track != id) continue;
      const auto setPitchBend = [&](int raw, std::int32_t duration) {
        const double semitones = static_cast<double>(raw) / 8192.0 * bendRange;
        const std::int32_t cmdTick = static_cast<std::int32_t>(command.tick);
        bool hasPrecedingNote = false;
        std::int32_t bestTick = -1;
        std::int32_t earliestTick = track.notes.empty() ? 0 : track.notes.front().startTick;
        double pitch = track.notes.empty() ? 60.0 : track.notes.front().pitch;
        for (const hub::HubNote& note : track.notes) {
          if (!hasPrecedingNote && note.startTick < earliestTick) {
            earliestTick = note.startTick;
            pitch = note.pitch;
          }
          if (note.startTick <= cmdTick && note.startTick >= bestTick) {
            bestTick = note.startTick;
            pitch = note.pitch;
            hasPrecedingNote = true;
          }
        }
        if (!hasPrecedingNote && std::abs(semitones) <= 1e-6 &&
            std::abs(currentPitchBendSemitones) <= 1e-6) {
          currentPitchBendSemitones = semitones;
          return;
        }
        currentPitchBendSemitones = semitones;
        hub::HubPitchSlide slide;
        slide.tick = cmdTick;
        slide.durationTicks = std::max<std::int32_t>(1, duration);
        slide.endPitch = pitch + semitones;
        track.slides.push_back(slide);
        MappedEffect effect;
        effect.tick = slide.tick;
        effect.track = static_cast<std::uint8_t>(id);
        effect.opcode = 0xC0;  // Pitch page's standing-pitch lane
        effect.value = static_cast<int>(std::lround(semitones));
        mappedEffects.push_back(effect);
      };
      const auto setVolume = [&](int value) {
        track.controls.push_back({static_cast<std::int32_t>(command.tick), hub::HubLevelParam::Volume,
                                  std::clamp(static_cast<double>(value) / 127.0, 0.0, 1.0), 0});
        MappedEffect effect;
        effect.tick = static_cast<std::int32_t>(command.tick);
        effect.track = static_cast<std::uint8_t>(id);
        effect.opcode = 0xA3;
        effect.value = std::clamp(value, 0, 127);
        mappedEffects.push_back(effect);
      };
      // THE REVERB SEND (register 2; the JAS PERF type-2 register). shop04 states 0x28/0x1E on three tracks; the
      // engine weights the AUX bus by this value where the source states one (docs/194 §194.13).
      const auto setReverbSend = [&](int value) {
        track.controls.push_back({static_cast<std::int32_t>(command.tick), hub::HubLevelParam::ReverbSend,
                                  std::clamp(static_cast<double>(value) / 127.0, 0.0, 1.0), 0});
        ++reverbSendPoints;
      };
      const auto setPan = [&](int value) {
        // THE PAN REGISTER IS SOUNDED (2026-11-15, correcting the mono inference). The earlier "the game's music is
        // mono" conclusion was drawn from three captured cues whose left and right happened to be identical; the
        // user confirmed that was wrong and that GC music is stereo with panning, so register 3 is projected as a
        // sounding pan control again. The captures were also not a valid mono measurement of the mix.
        track.controls.push_back({static_cast<std::int32_t>(command.tick), hub::HubLevelParam::Pan,
                                  std::clamp((static_cast<double>(value) - 64.0) / 64.0, -1.0, 1.0), 0});
        ++panPoints;
        MappedEffect effect;
        effect.tick = static_cast<std::int32_t>(command.tick);
        effect.track = static_cast<std::uint8_t>(id);
        effect.opcode = 0xAA;
        effect.value = std::clamp(value, 0, 127);
        mappedEffects.push_back(effect);
      };
      const auto operands = command.operandCount;
      if (command.opcode == 0xB8 || command.opcode == 0xB9) {
        if (operands < 1) continue;
        const int reg = command.operands[0];
        int value = 0;
        if (command.opcode == 0xB8 && operands >= 2) {
          value = static_cast<std::int8_t>(command.operands[1]);
        } else if (operands >= 3) {
          value = static_cast<std::int16_t>((command.operands[1] << 8) | command.operands[2]);
        } else if (operands >= 2) {
          value = command.operands[1];
        }
        if (reg == 1) setPitchBend(value, 0);
        if (reg == 7) bendRange = std::max(0.0, static_cast<double>(value));
        if (reg == 0) setVolume(value);
        if (reg == 3) setPan(value);
        if (reg == 2) setReverbSend(value);
        continue;
      }
      if (command.opcode < 0x94 || command.opcode > 0x9F || operands < 2) continue;
      const int param = command.operands[0];
      std::int32_t duration = 0;
      int raw = 0;
      switch (command.opcode) {
        case 0x94: raw = command.operands[1]; break;
        case 0x98: raw = static_cast<std::int8_t>(command.operands[1]); break;
        case 0x9C:
          if (operands >= 4) raw = static_cast<std::int16_t>((command.operands[1] << 8) | command.operands[2]);
          break;
        case 0x96:
          raw = command.operands[1];
          if (operands >= 3) duration = command.operands[2];
          break;
        case 0x9A:
          raw = static_cast<std::int8_t>(command.operands[1]);
          if (operands >= 3) duration = command.operands[2];
          break;
        case 0x9E:
          if (operands >= 4) raw = static_cast<std::int16_t>((command.operands[1] << 8) | command.operands[2]);
          if (operands >= 5) duration = command.operands[4];
          break;
        case 0x97:
          raw = command.operands[1];
          if (operands >= 4) duration = (command.operands[2] << 8) | command.operands[3];
          break;
        case 0x9B:
          raw = static_cast<std::int8_t>(command.operands[1]);
          if (operands >= 4) duration = (command.operands[2] << 8) | command.operands[3];
          break;
        case 0x9F:
          if (operands >= 5) raw = static_cast<std::int16_t>((command.operands[1] << 8) | command.operands[2]);
          if (operands >= 6) duration = (command.operands[3] << 8) | command.operands[4];
          break;
        default: break;
      }
      if (param == 1) {
        setPitchBend(raw, duration);
      } else if (param == 9) {
        hub::HubVibrato vibrato;
        vibrato.tick = static_cast<std::int32_t>(command.tick);
        vibrato.rateHz = 8.0;
        vibrato.depthCents = std::abs(static_cast<double>(raw)) / 4096.0 * 100.0;
        track.vibratos.push_back(vibrato);
        MappedEffect effect;
        effect.tick = vibrato.tick;
        effect.track = static_cast<std::uint8_t>(id);
        effect.opcode = 0xB5;
        effect.value = std::clamp(static_cast<int>(std::lround(vibrato.depthCents)), 0, 127);
        mappedEffects.push_back(effect);
      } else if (param == 0) {
        setVolume(64 + raw / 4);
      } else if (param == 3) {
        setPan(64 + raw / 4);
      }
    }
  }
  for (auto& trackEntry : tracks) {
    auto& track = trackEntry.second;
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
  // WHICH TRACKS ARE DRUM TRACKS (oracle 2026-11-14): a track whose program timeline resolves to percussion
  // instruments in its banks. The hub track's voiceKind is the schema's melodic/percussion switch, and
  // scheduleFromHub carries it to every note, so the engine can sound drums at their own root key.
  const auto programIsPercussion = [&](int selectedBank, int program) {
    for (const GcHubInstrumentMaterial& instrument : result.material.instruments) {
      if (instrument.program != program || !instrument.percussion) continue;
      if (instrument.id.rfind("gc:" + std::to_string(selectedBank) + ":program", 0) == 0) return true;
    }
    return false;
  };
  for (hub::HubTrack& track : score.tracks) {
    if (track.programs.empty()) continue;
    bool allPercussion = true;
    for (const hub::HubProgramChange& change : track.programs) {
      allPercussion = allPercussion && programIsPercussion(bankAt(track.id, change.tick), change.program);
    }
    if (allPercussion) track.voiceKind = "percussion";
  }
  result.trackCount = score.tracks.size();
  // THE SLOT TABLE the fallback bake and the display model share: (bank, program) in first-use order.
  std::map<std::pair<int, int>, std::size_t> slotByBankProgram;
  for (const hub::HubTrack& track : score.tracks) {
    for (const hub::HubProgramChange& change : track.programs) {
      const int selectedBank = bankAt(track.id, change.tick);
      const std::pair<int, int> key{selectedBank, change.program};
      if (slotByBankProgram.find(key) != slotByBankProgram.end()) continue;
      const std::size_t slot = result.instrumentSlots.size();
      slotByBankProgram.emplace(key, slot);
      result.instrumentSlots.push_back({.bankId = selectedBank, .program = change.program});
    }
  }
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
  std::size_t programEventCount = 0;
  for (const hub::HubTrack& hubTrack : score.tracks) {
    codec::akao::Track track;
    track.offset = static_cast<std::uint32_t>(hubTrack.id);
    track.endTick = hubTrack.endTick;
    if (hubTrack.voiceKind == "percussion") track.voiceKind = codec::akao::VoiceKind::Percussion;
    // THE PROGRAM TIMELINE IS PART OF THE MODEL, NOT ONLY OF THE HUB. Without these 0xA1 events the PS1
    // fallback Player played the default articulation for every note on every track - the user's "every
    // song was outputting the same instrument for all notes" (2026-11-14). The program numbers are the
    // source's own, which is exactly what the bake's `programMap` indexes. A program that has no baked
    // row (a track's 0xE3 above the bank's slot count) is still written: the Player's own lookup decides
    // the fallback and the report counts it, rather than the import silently dropping the assignment.
    std::vector<codec::akao::Event> events;
    for (const hub::HubProgramChange& change : hubTrack.programs) {
      codec::akao::Event event;
      event.opcode = 0xA1;  // ProgramChange: the Player's cue reads `operand`
      event.category = codec::akao::Category::Control;
      event.mnemonic = "ProgramChange";
      event.tick = change.tick;
      // THE OPERAND WIDTH IS PART OF THE EVENT (2026-11-17). Consumers that ask "which programs does this
      // sequence name?" test `opcode == 0xA1 && operandBytes >= 1` - `MainWindow::psfBankRewrite`'s program
      // span, the mapping modal's rows, the SF2/MIDI preset scan. Left at its 0 default the event read as a
      // program change with no operand, so the bank splice compacted to a ONE-program bank and every note
      // played program 0. `<cstdint>`'s clamp cannot fix a field nobody set.
      event.operandBytes = 1;
      const auto slot = slotByBankProgram.find({bankAt(hubTrack.id, change.tick), change.program});
      event.operand = slot == slotByBankProgram.end() ? 0 : static_cast<int>(slot->second);
      event.raw[0] = static_cast<std::uint8_t>(std::clamp(event.operand, 0, 255));
      // THE EXPANDED TIMELINE REBUILDS `operand` FROM THE RAW BYTES. Leaving raw[1] zero made every view read
      // program 0: every track row said "GC bank 13 program 22" (slot 0) and every note had one colour, which is
      // exactly what the user's "the blue note lines all mean the same sample" described.
      event.raw[1] = event.raw[0];
      ++programEventCount;
      events.push_back(event);
    }
    for (const hub::HubNote& hubNote : hubTrack.notes) {
      codec::akao::Event event;
      event.opcode = 0x80;  // a legal AKAO note opcode; the fields below are what every consumer reads
      event.category = codec::akao::Category::Note;
      event.mnemonic = "Note";
      event.tick = hubNote.startTick;
      event.deltaTime = hubNote.durationTicks;
      event.duration = hubNote.durationTicks;
      event.key = std::clamp(static_cast<int>(std::lround(hubNote.pitch)), 0, 127);
      event.operand = event.key;
      events.push_back(event);
    }
    for (const MappedEffect& effect : mappedEffects) {
      if (effect.track != hubTrack.id) continue;
      codec::akao::Event event;
      event.tick = effect.tick;
      event.category = codec::akao::Category::Control;
      event.opcode = effect.opcode;
      event.raw[0] = static_cast<std::uint8_t>(std::clamp(effect.value, 0, 127));
      event.operand = effect.value;
      event.mnemonic = effect.opcode == 0xC0   ? "PitchBend"
                       : effect.opcode == 0xB5 ? "VibratoDepth"
                       : effect.opcode == 0xA3 ? "Volume"
                                               : "Pan";
      events.push_back(event);
    }
    // At the same tick the program change comes before the note: the Player applies a program cue to the
    // note that follows it at that tick (the AKAO driver's own order).
    std::stable_sort(events.begin(), events.end(), [](const codec::akao::Event& left, const codec::akao::Event& right) {
      if (left.tick != right.tick) return left.tick < right.tick;
      return left.opcode == 0xA1 && right.opcode != 0xA1;
    });
    for (codec::akao::Event& event : events) {
      event.offset = static_cast<std::uint32_t>(track.events.size());
      track.events.push_back(event);
    }
    result.sequence.tracks.push_back(std::move(track));
  }

  if (panPoints != 0) {
    result.report.push_back(std::to_string(panPoints) +
                            " pan register point(s) (register 3) are projected and sounded (stereo; the earlier "
                            "mono inference is withdrawn)");
  }
  if (reverbSendPoints != 0) {
    result.report.push_back(std::to_string(reverbSendPoints) +
                            " source reverb-send point(s) (register 2) are projected; the AUX room's send is "
                            "per-track where the source states one (docs/194 §194.13)");
  }

  // A 4/4 TIME SIGNATURE (2026-11-14, user: "your GC music has no time signature meter"). JAudio's BMS has no
  // meter command in this corpus, and the first meter is the source's default 4/4; state it explicitly so the
  // notation ruler and the Tempo tab report a meter instead of "none". The canonical event is 0xFD
  // (ticksPerBeat, beatsPerMeasure), the one every meter reader already scans for.
  result.score.timing.meterMap.push_back({0, 4, 4});
  if (!result.sequence.tracks.empty()) {
    codec::akao::Event meter;
    meter.opcode = 0xFD;
    meter.category = codec::akao::Category::Control;
    meter.mnemonic = "TimeSignature";
    meter.tick = 0;
    meter.raw[0] = static_cast<std::uint8_t>(result.sequence.ppqn > 0 ? result.sequence.ppqn : 48);
    meter.raw[1] = 4;
    meter.operand = meter.raw[0];
    result.sequence.tracks.front().events.push_back(meter);
  }

  // TEMPO IN THE MODEL (2026-11-14, the user's "playing back the music keeps the progress bar at Measure 0").
  // The hub carries the tempo map, but the canonical/display model carried no 0xE8 event, so `edit::findTempo`
  // answered 0 BPM and the Song Info KPI and the transport's measure sat at zero. AKAO's operand is a 16-bit
  // PERIOD, not a BPM (the editor's own periodForBpm law), and any track may carry it: write the map onto the
  // first canonical track, whose events every reader already scans for a global tempo.
  std::size_t tempoEvents = 0;
  // THE 16-BIT PERIOD IS A CEILING, AND HITTING IT MUST NOT BE SILENT (2026-11-21).
  //
  // The law above is scaled by the tick base: `period = 65536 * ppq * bpm / 60` units, so at the hub's own
  // 120 ticks per quarter the field saturates at 121.93 BPM. Twilight Princess `shop04.bms` is 128 BPM, so the
  // model was written with period 65535 and every reader of it - the Song Info KPI, the PS1 fallback Player,
  // the Impulse Tracker export - was told 121.93 BPM: the user's "the tempo for the music is slower" (measured
  // on the shipped binary: the exported module's header tempo was 203/speed 1 = 121.93 against a hub saying
  // 128.00, and it played 5 % slow). The clamp itself is the AKAO encoding's, not a mistake; saying nothing
  // about it is. The hub keeps the true tempo and is what playback reads, so the loss is confined to the
  // canonical model - and is now named, per docs/217 §217.8's rule about silent clamps.
  std::size_t clampedTempoPoints = 0;
  double fastestClampedBpm = 0.0;
  double clampedToBpm = 0.0;
  if (!result.sequence.tracks.empty() && !score.timing.tempoMap.empty()) {
    codec::akao::Track& host = result.sequence.tracks.front();
    const int ppqn = result.sequence.ppqn > 0 ? result.sequence.ppqn : 48;
    constexpr double kFreqV1 = 0x43D1;
    constexpr double kClockPer8 = 33868800.0 / 8.0;
    // The BPM at which the field saturates, for the report: the same law, solved for bpm at period 65535.
    const double ceilingBpm =
        65535.0 * 60.0 /
        (65536.0 * static_cast<double>(ppqn) * (kFreqV1 / kClockPer8));
    for (const hub::HubTempoPoint& point : score.timing.tempoMap) {
      if (point.bpm <= 0.0) continue;
      const double periodValue =
          65536.0 * static_cast<double>(ppqn) * (kFreqV1 / kClockPer8) * point.bpm / 60.0;
      if (periodValue < 1.0) continue;
      const auto period = static_cast<std::uint16_t>(std::min(65535.0, periodValue) + 0.5);
      if (period == 0) continue;
      if (periodValue > 65535.0) {
        ++clampedTempoPoints;
        fastestClampedBpm = std::max(fastestClampedBpm, point.bpm);
        // What the model will read back: the period law inverted at the clamped value.
        clampedToBpm = 65535.0 * 60.0 /
                       (65536.0 * static_cast<double>(ppqn) * (kFreqV1 / kClockPer8));
      }
      codec::akao::Event event;
      event.opcode = 0xE8;
      event.category = codec::akao::Category::Tempo;
      event.mnemonic = "Tempo";
      event.tick = point.tick;
      event.raw[0] = static_cast<std::uint8_t>(period & 0xFF);
      event.raw[1] = static_cast<std::uint8_t>(period >> 8);
      event.operand = period;
      host.events.push_back(event);
      ++tempoEvents;
    }
    if (clampedTempoPoints > 0) {
      char line[512];
      std::snprintf(line, sizeof(line),
                    "%zu tempo point(s) exceed what a 16-bit AKAO period can state at %d ticks per quarter "
                    "(the ceiling is %.2f BPM there): the canonical model says %.2f BPM where the hub says "
                    "%.2f BPM. Playback reads the hub and is unaffected; a writer that reads the model's "
                    "0xE8 (the Impulse Tracker export) would be slow by that ratio. The hub is right.",
                    clampedTempoPoints, ppqn, ceilingBpm, clampedToBpm, fastestClampedBpm);
      result.report.push_back(line);
    }
    std::stable_sort(host.events.begin(), host.events.end(),
                     [](const codec::akao::Event& left, const codec::akao::Event& right) {
                       return left.tick < right.tick;
                     });
    for (std::size_t i = 0; i < host.events.size(); ++i) host.events[i].offset = static_cast<std::uint32_t>(i);
  }

  // LOOP: the measured back-edge. Its start tick is the command at the loop-start offset.
  if (sequence.hasLoop && sequence.loopEndTick > 0) {
    score.timing.loop.kind = hub::HubLoopKind::Infinite;
    score.timing.loop.startTick = tickAtOffset(sequence, sequence.loopStartOffset);
    score.timing.loop.endTick = static_cast<std::int32_t>(sequence.loopEndTick);
  }

  std::string bankList;
  for (int usedBankId : banksUsed) {
    if (!bankList.empty()) bankList += ", ";
    bankList += std::to_string(usedBankId);
  }
  result.report.push_back("projected " + std::to_string(result.noteCount) + " notes over " +
                          std::to_string(result.trackCount) + " tracks; " +
                          std::to_string(score.samples.size()) + " source-encoded samples, " +
                          std::to_string(result.material.instruments.size()) + " instruments from bank(s) " +
                          bankList + " (" +
                          std::to_string(result.instrumentSlots.size()) + " instrument slot(s))");
  result.report.push_back("display/fallback model: " + std::to_string(result.sequence.tracks.size()) +
                          " canonical track(s) with the program timeline (" + std::to_string(programEventCount) +
                          " ProgramChange event(s)); the engine path reads the hub score, the PS1 SPU "
                          "fallback plays this model");
  // A SEQUENCE WHOSE PROGRAMS RESOLVE TO NOTHING IS A SILENT STUB, not a song (the Zelda Collection Japan
  // zeldamain.bms: programs 240/244 while the disc only ships an SE bank with programs 0..5/228/229). Say so in
  // the import report instead of loading silence with no explanation.
  std::size_t resolvedProgramTracks = 0;
  for (const auto& track : result.score.tracks) {
    for (const auto& program : track.programs) {
      if (!program.instrumentId.empty()) {
        ++resolvedProgramTracks;
        break;
      }
    }
  }
  if (result.noteCount > 0 && resolvedProgramTracks == 0) {
    result.report.push_back(
        "WARNING: no instrument resolved for this sequence's program changes; it has no playable samples in the "
        "supplied bank(s) (the disc may not ship its music bank - this sequence plays silence)");
  }
  if (sequence.hasLoop) {
    result.report.push_back("loop projected: ticks " + std::to_string(score.timing.loop.startTick) + ".." +
                            std::to_string(score.timing.loop.endTick));
  } else {
    result.report.push_back("no loop back-edge found; the song plays once");
  if (tempoEvents != 0) {
    result.report.push_back(std::to_string(tempoEvents) +
                            " tempo point(s) written to the model as AKAO period events");
  } else if (!score.timing.tempoMap.empty()) {
    result.report.push_back("tempo map present but no period event could be written");
  }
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
