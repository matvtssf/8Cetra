// Akao Sequencer — hub-native MIDI/SF2 export (see hub_export.h for the contract and docs/205).

#include "akseq/export/hub_export.h"

#include "akseq/hub/articulation_envelope.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace akseq::exporter {
namespace {

constexpr int kMidiDrumChannel = 9;  // zero-based; "channel 10" in every MIDI document
// The fifteen melodic channels this writer may use (9 is the kit).
constexpr std::array<std::uint8_t, 15> kMelodicChannels = {0, 1, 2, 3, 4, 5, 6, 7, 8, 10, 11, 12, 13, 14, 15};

// The General MIDI controller numbers this export writes (the user's own reference: the MIDI CC list). Named
// constants rather than literals at the call sites so the mapping is one table with one explanation.
constexpr int kCcModulation = 1;     // vibrato depth
constexpr int kCcVolume = 7;
constexpr int kCcPan = 10;
constexpr int kCcExpression = 11;
constexpr int kCcReverbSend = 91;    // GM2 reverb send level
constexpr int kCcRpnLsb = 100;
constexpr int kCcRpnMsb = 101;
constexpr int kCcDataEntryMsb = 6;
constexpr int kCcDataEntryLsb = 38;

double clampValue(double v, double lo, double hi) { return v < lo ? lo : (v > hi ? hi : v); }

int clampInt(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

// A stable, comparable key fragment for a physical quantity. Four decimals is far below anything audible
// (0.0001 s, 0.0001 of a level) and makes two lanes that differ by floating noise ONE variant instead of two.
std::string quantize(double value) {
  char buffer[40];
  std::snprintf(buffer, sizeof(buffer), "%.4f", value);
  return std::string(buffer);
}

std::string envelopeKey(const HubExportEnvelope& env) {
  return quantize(env.attackSeconds) + "/" + quantize(env.decaySeconds) + "/" + quantize(env.sustainLevel) +
         "/" + quantize(env.releaseSeconds) + "/" + quantize(env.sustainDecaySeconds) +
         (env.exponentialAttack ? "/x" : "/l");
}

HubExportEnvelope envelopeFromLane(const hub::HubAdsrLane& lane) {
  HubExportEnvelope env;
  env.attackSeconds = std::max(lane.attackSeconds, 0.0);
  env.decaySeconds = std::max(lane.decaySeconds, 0.0);
  env.sustainLevel = clampValue(lane.sustainLevel, 0.0, 1.0);
  env.releaseSeconds = std::max(lane.releaseSeconds, 0.0);
  env.sustainDecaySeconds = std::max(lane.sustainDecaySeconds, 0.0);
  env.exponentialAttack = lane.exponentialAttack;
  return env;
}

// The hub's own "last point at or before tick" law, for the two typed lanes this export reads.
const hub::HubVibrato* vibratoInForce(const std::vector<hub::HubVibrato>& lanes, std::int32_t tick) {
  const hub::HubVibrato* found = nullptr;
  for (const hub::HubVibrato& lane : lanes) {
    if (lane.tick > tick) break;
    found = &lane;
  }
  return found;
}

// The plan's instrument lookup: the hub's ids are unique per projection, and a duplicate must not silently
// replace the first (the projection appends, so the first one is the one the program change names).
const hub::HubInstrument* instrumentById(const std::map<std::string, const hub::HubInstrument*, std::less<>>& byId,
                                         const std::string& id) {
  const auto it = byId.find(id);
  return it == byId.end() ? nullptr : it->second;
}

// A region's pitch ratio is a frequency ratio (JAS `Pmap`/velocity `pitch`); its musical interval is
// 1200*log2(ratio) cents. Clamped to the ratio range the projections themselves clamp to.
double pitchRatioCents(double ratio) {
  if (!(ratio > 0.0)) return 0.0;
  return 1200.0 * std::log2(clampValue(ratio, 0.1, 8.0));
}

// The channel accounting both the writer's warning and the Export dialog use. It reads the FINISHED plan so the
// count cannot drift from the notes that are actually written: consolidation ON groups by the variant's base
// instrument id (the same grouping the writer applies), OFF counts one part per source track that has a melodic
// note, exactly as `exportMidiFromHub` assigns channels.
MidiChannelWrapSummary summarizeChannelWrapFromPlan(const HubExportPlan& plan,
                                                    const MidiSf2ExportOptions& options) {
  MidiChannelWrapSummary summary;
  summary.availableChannels = static_cast<int>(kMelodicChannels.size());
  if (options.consolidateInstruments) {
    std::set<std::string> instruments;
    for (const std::vector<HubExportNote>& trackNotes : plan.notes) {
      for (const HubExportNote& note : trackNotes) {
        if (note.variant < 0 || static_cast<std::size_t>(note.variant) >= plan.variants.size()) continue;
        const HubExportVariant& variant = plan.variants[static_cast<std::size_t>(note.variant)];
        if (variant.drum) continue;
        instruments.insert(variant.instrumentId.empty() ? variant.name : variant.instrumentId);
      }
    }
    summary.totalMelodicParts = static_cast<int>(instruments.size());
  } else {
    for (const std::vector<HubExportNote>& trackNotes : plan.notes) {
      bool melodic = false;
      for (const HubExportNote& note : trackNotes) {
        if (note.variant >= 0 && static_cast<std::size_t>(note.variant) < plan.variants.size() &&
            !plan.variants[static_cast<std::size_t>(note.variant)].drum) {
          melodic = true;
          break;
        }
      }
      if (melodic) ++summary.totalMelodicParts;
    }
  }
  std::array<int, 16> channelUsers{};
  for (int part = 0; part < summary.totalMelodicParts; ++part) {
    ++channelUsers[kMelodicChannels[static_cast<std::size_t>(part) % kMelodicChannels.size()]];
  }
  for (const int users : channelUsers) {
    if (users > 1) ++summary.sharedChannels;
  }
  summary.wrapped = summary.totalMelodicParts > summary.availableChannels;
  return summary;
}

}  // namespace

const char* vibratoBakeName(VibratoBake bake) noexcept {
  return bake == VibratoBake::PitchWheel ? "pitch_wheel" : "modulation";
}

std::optional<VibratoBake> vibratoBakeFromName(const std::string& name) {
  if (name == "modulation") return VibratoBake::Modulation;
  if (name == "pitch_wheel" || name == "wheel") return VibratoBake::PitchWheel;
  return std::nullopt;
}

bool buildHubExportPlan(const hub::HubScore& score, const MidiSf2ExportOptions& options, HubExportPlan* plan,
                        std::string* error) {
  if (plan == nullptr) {
    if (error != nullptr) *error = "no plan to fill";
    return false;
  }
  *plan = HubExportPlan{};
  if (score.tracks.empty()) {
    if (error != nullptr) *error = "the hub document has no tracks";
    return false;
  }

  std::map<std::string, const hub::HubSample*, std::less<>> sampleById;
  for (const hub::HubSample& sample : score.samples) sampleById.emplace(sample.id, &sample);
  std::map<std::string, const hub::HubInstrument*, std::less<>> instrumentByIdMap;
  for (const hub::HubInstrument& instrument : score.instruments) {
    instrumentByIdMap.emplace(instrument.id, &instrument);
  }

  std::map<std::string, int> variantByKey;
  int nextMelodicPatch = 0;
  int nextDrumPatch = 0;
  std::size_t zonesDroppedNoSample = 0;
  std::size_t envelopesBaked = 0;
  std::size_t lfosBaked = 0;
  std::size_t regionsOverUnity = 0;

  // THE SONG'S KIT IS ONE PRESET. Every percussion track is on MIDI's channel 10, so a program per kit would let
  // one kit's change select the next track's notes with another kit's samples (measured on TP shop04: 308 of 612
  // drum notes sounded through the wrong kit - the "some percussive instruments are incorrect" report). Every
  // piece the notes use is merged into one bank-128 preset at program 0, and each note states the key its piece
  // was assigned, because two hubs can name the same key for different pieces.
  constexpr int kFirstDrumKey = 36;  // General MIDI's first percussion key
  int mergedDrumVariant = -1;
  int nextDrumKey = kFirstDrumKey;
  std::size_t drumNotesMerged = 0;
  std::size_t percussionNotesWithoutDrumChannel = 0;  // notes written as melodic presets because the option is off
  std::set<std::string> percussionKitsOffDrumChannel;  // the distinct kits that keep their own preset
  std::size_t drumPieces = 0;
  std::size_t drumEnvelopesBaked = 0;
  std::size_t drumNotesWithoutPiece = 0;
  std::size_t drumKeysExhausted = 0;
  std::set<std::string> drumInstrumentIds;
  std::map<std::string, int> drumPieceKey;

  const auto ensureMergedDrumKit = [&]() -> int {
    if (mergedDrumVariant >= 0) return mergedDrumVariant;
    HubExportVariant variant;
    variant.drum = true;
    variant.name = "Drum kit";
    variant.patch = nextDrumPatch++;
    if (variant.patch > 127) {
      ++plan->variantsOverPatchLimit;
      variant.patch = 127;  // the report names the collision rather than inventing a bank
    }
    mergedDrumVariant = static_cast<int>(plan->variants.size());
    plan->variants.push_back(std::move(variant));
    return mergedDrumVariant;
  };

  // ONE PIECE, ONE KEY. A piece's identity is what the SF2 zone would carry (sample, ratio, level, pan, sounding
  // pitch), so two source kits that really play the same piece share a key and a zone; distinct pieces get
  // distinct keys from 36 upward. The piece keeps the ADSR lane in force at its first hit.
  const auto assignDrumPiece = [&](const hub::HubInstrument* instrument, int sourceKey, std::int32_t tick,
                                   const hub::HubTrack& track) -> int {
    if (instrument == nullptr || instrument->regions.empty()) {
      ++drumNotesWithoutPiece;
      return -1;
    }
    const hub::HubRegion* chosen = nullptr;
    for (const hub::HubRegion& region : instrument->regions) {
      if (sourceKey >= region.lowKey && sourceKey <= region.highKey) {
        chosen = &region;
        break;
      }
    }
    // ONLY THE OUTER BOUNDS CLAMP (the engine's nearest-region law). An INTERIOR key with no record is silence in
    // the source, so it stays silent here rather than borrowing another piece.
    if (chosen == nullptr) {
      if (sourceKey < instrument->regions.front().lowKey) {
        chosen = &instrument->regions.front();
      } else if (sourceKey > instrument->regions.back().highKey) {
        chosen = &instrument->regions.back();
      }
    }
    if (chosen == nullptr) {
      ++drumNotesWithoutPiece;
      return -1;
    }
    const auto sampleIt = sampleById.find(chosen->sample);
    if (sampleIt == sampleById.end()) {
      ++zonesDroppedNoSample;
      ++drumNotesWithoutPiece;
      return -1;
    }
    const hub::HubSample& sample = *sampleIt->second;
    // THE PIECE'S SOUNDING PITCH. An AKAO/JAS kit record states its own unity key; a PSX FF8/FF9 percussion
    // track is NOT a kit at all - it plays ordinary articulations, and the written note is the pitch the source
    // sounds. Without this the merged-kit zone locked every hit to the sample's root and lost the articulation's
    // own tuning (the "percussion is the wrong pitch" audit case). `soundingKey` is part of the piece signature
    // below, so two articulations that share a sample but state different pitches stay distinct pieces.
    int soundingKey = sample.rootKey;
    if (instrument->kind == hub::HubInstrument::Kind::Melodic) {
      soundingKey = sourceKey;
    } else {
      for (const hub::HubDrumRecord& record : instrument->drumRecords) {
        if (record.key == sourceKey) {
          soundingKey = record.relUnityKey;
          break;
        }
      }
    }
    const double cents = pitchRatioCents(chosen->pitchRatio);
    const std::string signature = chosen->sample + "|" + quantize(cents) + "|" + quantize(chosen->volume) + "|" +
                                  quantize(chosen->pan.value_or(999.0)) + "|" + std::to_string(soundingKey);
    if (const auto existing = drumPieceKey.find(signature); existing != drumPieceKey.end()) {
      return existing->second;
    }
    if (nextDrumKey > 127) {
      ++drumKeysExhausted;
      return -1;
    }
    const int assignedKey = nextDrumKey++;
    HubExportZone zone;
    zone.lowKey = assignedKey;
    zone.highKey = assignedKey;
    zone.sampleId = chosen->sample;
    zone.volume = chosen->volume;
    zone.ratioCents = cents;
    zone.pan = chosen->pan;
    zone.rootKey = assignedKey;
    zone.rootIsKey = true;
    zone.soundingKey = soundingKey;
    if (chosen->volume > 1.0 + 1e-9) ++regionsOverUnity;
    if (options.envelopesIntoSf2 && !track.envelopes.empty()) {
      zone.envelope = envelopeFromLane(hub::envelopeLaneInForce(track.envelopes, tick));
      zone.envelopeBaked = true;
      ++drumEnvelopesBaked;
    }
    plan->variants[static_cast<std::size_t>(mergedDrumVariant)].zones.push_back(std::move(zone));
    drumPieceKey.emplace(signature, assignedKey);
    ++drumPieces;
    return assignedKey;
  };

  // MAKE OR REUSE ONE MELODIC PRESET VARIANT. The key is the instrument identity plus every property the SF2
  // bakes: the envelope (when baking) and the LFO rate (when modulation mode bakes it). Two notes that select the
  // same key share a preset; a note whose lane changed selects another, and the MIDI timeline switches patches.
  // Drums never come through here - they share the one merged kit.
  const auto makeVariant = [&](const std::string& instrumentId, const std::string& variantKey,
                               const HubExportEnvelope& env, bool envBaked, double lfoRateHz, bool lfoBaked)
      -> int {
    const auto existing = variantByKey.find(variantKey);
    if (existing != variantByKey.end()) return existing->second;
    HubExportVariant variant;
    variant.drum = false;
    variant.instrumentId = instrumentId;
    variant.envelope = env;
    variant.envelopeBaked = envBaked;
    variant.lfoRateHz = lfoRateHz;
    variant.lfoBaked = lfoBaked;
    int patch = nextMelodicPatch++;
    if (patch > 127) {
      ++plan->variantsOverPatchLimit;
      patch = 127;  // reuse the last slot; the report names the collision rather than inventing a bank
    }
    variant.patch = patch;
    const hub::HubInstrument* instrument = instrumentById(instrumentByIdMap, instrumentId);
    std::string baseName = instrument != nullptr ? instrument->name : std::string();
    if (baseName.empty()) baseName = "Patch " + std::to_string(patch);
    variant.name = baseName;
    if (!envBaked && !lfoBaked) {
      // no suffix: the plain instrument
    } else if (lfoBaked && !envBaked) {
      variant.name += " LFO";
    } else if (!lfoBaked && envBaked) {
      variant.name += " env";
    } else {
      variant.name += " env+LFO";
    }
    if (instrument != nullptr) {
      std::vector<HubExportZone> zones;
      for (const hub::HubRegion& region : instrument->regions) {
        const auto sampleIt = sampleById.find(region.sample);
        if (sampleIt == sampleById.end()) {
          ++zonesDroppedNoSample;
          continue;
        }
        const hub::HubSample& sample = *sampleIt->second;
        const double cents = pitchRatioCents(region.pitchRatio);
        if (region.volume > 1.0 + 1e-9) ++regionsOverUnity;
        const int lo = clampInt(std::min(region.lowKey, region.highKey), 0, 127);
        const int hi = clampInt(std::max(region.lowKey, region.highKey), lo, 127);
        HubExportZone zone;
        zone.lowKey = lo;
        zone.highKey = hi;
        zone.velocityLow = clampInt(region.velocityLow, 0, 127);
        zone.velocityHigh = clampInt(region.velocityHigh, zone.velocityLow, 127);
        zone.sampleId = sample.id;
        zone.volume = region.volume;
        zone.ratioCents = cents;
        zone.pan = region.pan;
        zone.rootKey = clampInt(sample.rootKey, 0, 127);
        zone.rootIsKey = false;
        zones.push_back(std::move(zone));
      }
      std::stable_sort(zones.begin(), zones.end(),
                       [](const HubExportZone& a, const HubExportZone& b) { return a.lowKey < b.lowKey; });
      // NON-OVERLAPPING KEY SPANS. An SF2 player takes the LAST zone that answers a key AND velocity, so overlapping
      // hub regions (a projection may state one 0..127 row per articulation and a narrower override) would silently
      // shadow each other. Clipping keeps the hub's own first-stated-region-wins reading.
      //
      // A VELOCITY LAYER IS NOT AN OVERLAP (2026-12-01): two zones over the same keys with disjoint velocity
      // windows are how an SF2 states a velocity split, and clipping them by key would delete every layer after
      // the first. So only a zone whose window covers the whole velocity range advances the key floor.
      int floorKey = 0;
      for (HubExportZone& zone : zones) {
        const bool layered = zone.velocityLow > 0 || zone.velocityHigh < 127;
        if (!layered) zone.lowKey = std::max(zone.lowKey, floorKey);
        if (zone.lowKey > zone.highKey) continue;
        if (!layered) floorKey = zone.highKey + 1;
        variant.zones.push_back(std::move(zone));
      }
    }
    if (envBaked) ++envelopesBaked;
    if (lfoBaked) ++lfosBaked;
    const int index = static_cast<int>(plan->variants.size());
    plan->variants.push_back(std::move(variant));
    variantByKey.emplace(variantKey, index);
    return index;
  };

  plan->notes.resize(score.tracks.size());
  plan->programs.resize(score.tracks.size());
  std::size_t programPoints = 0;

  for (std::size_t t = 0; t < score.tracks.size(); ++t) {
    const hub::HubTrack& track = score.tracks[t];
    std::vector<const hub::HubProgramChange*> changes;
    changes.reserve(track.programs.size());
    for (const hub::HubProgramChange& change : track.programs) changes.push_back(&change);
    std::stable_sort(changes.begin(), changes.end(),
                     [](const hub::HubProgramChange* a, const hub::HubProgramChange* b) {
                       return a->tick < b->tick;
                     });
    const auto programAt = [&changes](std::int32_t tick) -> const hub::HubProgramChange* {
      const hub::HubProgramChange* found = nullptr;
      for (const hub::HubProgramChange* change : changes) {
        if (change->tick > tick) break;
        found = change;
      }
      return found;
    };
    // The document's first instrument, for a note that starts before its track's first program change: the
    // engine sounds the program in force, and before any change that is the first one the track states.
    const hub::HubProgramChange* firstChange = changes.empty() ? nullptr : changes.front();

    const auto resolveChange = [&](std::int32_t tick) -> const hub::HubProgramChange* {
      const hub::HubProgramChange* change = programAt(tick);
      return change != nullptr ? change : firstChange;
    };
    const auto instrumentOf = [&](const hub::HubProgramChange* change) -> const hub::HubInstrument* {
      return change == nullptr ? nullptr : instrumentById(instrumentByIdMap, change->instrumentId);
    };
    const auto isDrumChange = [&](const hub::HubProgramChange* change) {
      const hub::HubInstrument* instrument = instrumentOf(change);
      if (instrument != nullptr) {
        if (instrument->kind == hub::HubInstrument::Kind::Drum) return true;
        // FF8/FF9 PERCUSSION IS NOT A KIT TABLE. Those drivers play their drum sounds as ordinary PSX
        // articulations, so the instrument's kind is Melodic while the track's voice kind is percussion. The
        // audit measured exactly that shape (9 FF8 tracks and 5 FF9 tracks left off channel 10, no bank-128
        // preset in the SF2). Routing follows the TRACK here, but only for the two families whose percussion
        // really is articulation-based; an N64 track can mix 0xEC kit hits with melodic notes and must keep
        // following its own instrument (the "do not break N64 mixed tracks" rule).
        if (options.percussionOnDrumChannel &&
            (score.provenance.sourceDriver == "ff8" || score.provenance.sourceDriver == "ff9") &&
            track.voiceKind == "percussion") {
          return true;
        }
        return false;
      }
      return track.voiceKind == "percussion";
    };
    // MELODIC VARIANTS: instrument + the envelope/LFO lanes that the SF2 bakes. Drums do NOT come through here -
    // they all select the song's ONE merged kit (see ensureMergedDrumKit).
    const auto resolveVariant = [&](std::int32_t tick) -> int {
      const hub::HubProgramChange* change = resolveChange(tick);
      if (change == nullptr) return -1;
      HubExportEnvelope env;
      bool envBaked = false;
      if (options.envelopesIntoSf2 && !track.envelopes.empty()) {
        env = envelopeFromLane(hub::envelopeLaneInForce(track.envelopes, tick));
        envBaked = true;
      }
      double lfoRateHz = 0.0;
      bool lfoBaked = false;
      if (options.vibrato == VibratoBake::Modulation && options.effectsToGmCc) {
        if (const hub::HubVibrato* lane = vibratoInForce(track.vibratos, tick);
            lane != nullptr && lane->rateHz > 0.0 && lane->depthCents > 0.0) {
          lfoRateHz = lane->rateHz;
          lfoBaked = true;
        }
      }
      std::string key = change->instrumentId + "|m";
      if (envBaked) key += "|e" + envelopeKey(env);
      if (lfoBaked) key += "|l" + quantize(lfoRateHz);
      return makeVariant(change->instrumentId, key, env, envBaked, lfoRateHz, lfoBaked);
    };

    // THE PROGRAM AT TICK 0, so a channel is assigned before its first note rather than at whatever tick the
    // first note happens to be. The hub's own projection usually states it at 0; when it does not, the first
    // change stands in (the engine's own "in force" reading) and that is stated in the report.
    if (!changes.empty() || !track.notes.empty()) {
      const hub::HubProgramChange* initialChange = resolveChange(0);
      // THE CHANNEL-10 OPTION GOVERNS THIS TOO (the initial program for a percussion track): with it off the kit is an
      // ordinary melodic preset on the track's own channel, so `resolveVariant` builds it and no bank-128 variant is
      // created (docs/229 §229.7).
      const int initial = (isDrumChange(initialChange) && options.percussionOnDrumChannel)
                              ? ensureMergedDrumKit()
                              : resolveVariant(0);
      if (initial >= 0) {
        plan->programs[t].push_back(HubExportProgramPoint{0, initial});
        ++programPoints;
      }
    }

    for (const hub::HubNote& note : track.notes) {
      HubExportNote out;
      out.startTick = std::max<std::int32_t>(note.startTick, 0);
      out.durationTicks = std::max<std::int32_t>(note.durationTicks, 0);
      out.pitch = note.pitch;
      out.velocity = clampValue(note.velocity, 0.0, 1.0);
      out.slurred = note.slurred;
      const hub::HubProgramChange* change = resolveChange(out.startTick);
      if (change != nullptr && isDrumChange(change) && options.percussionOnDrumChannel) {
        // ONE KIT FOR THE WHOLE SONG. Every percussion track is on MIDI's channel 10, so a per-instrument
        // program would let one kit's program change select the next track's notes with the wrong samples - the
        // "some percussive instruments are incorrect" report. The pieces are merged into one preset instead and
        // each note states the key its piece was assigned.
        out.variant = ensureMergedDrumKit();
        ++drumNotesMerged;
        if (!change->instrumentId.empty()) drumInstrumentIds.insert(change->instrumentId);
        const int sourceKey = clampInt(static_cast<int>(std::lround(out.pitch)), 0, 127);
        const int assigned = assignDrumPiece(instrumentOf(change), sourceKey, out.startTick, track);
        if (assigned >= 0) out.key = assigned;
      } else {
        out.variant = resolveVariant(out.startTick);
        // PERCUSSION WITH THE CHANNEL-10 ROUTE OFF: the kit is an ordinary preset on the track's own channel, playing
        // the SOURCE's key, so several kits coexist (the owner's multiple-drum-map case). Counted so the report can
        // say the file is not a GM drum part.
        if (change != nullptr && isDrumChange(change)) {
          ++percussionNotesWithoutDrumChannel;
          if (!change->instrumentId.empty()) percussionKitsOffDrumChannel.insert(change->instrumentId);
        }
      }
      if (out.variant < 0) ++plan->notesWithNoInstrument;

      // The program timeline follows the notes: a change is emitted only where the effective variant changes,
      // which keeps a 40,000-note song from carrying 40,000 redundant program changes.
      if (out.variant >= 0) {
        const int patch = plan->variants[static_cast<std::size_t>(out.variant)].patch;
        bool need = false;
        if (plan->programs[t].empty()) {
          need = true;
        } else {
          const HubExportProgramPoint& last = plan->programs[t].back();
          need = plan->variants[static_cast<std::size_t>(last.variant)].patch != patch;
        }
        if (need) {
          plan->programs[t].push_back(HubExportProgramPoint{out.startTick, out.variant});
          ++programPoints;
        }
      }
      plan->notes[t].push_back(std::move(out));
    }
  }

  std::size_t notes = 0;
  for (const auto& trackNotes : plan->notes) notes += trackNotes.size();
  // THE BEND RANGE THIS SONG ACTUALLY ASKS FOR (2026-12-01). The writer used to scale every wheel value by the
  // caller's fixed 12 semitones and clamp anything wider, so a source dive deeper than an octave exported as a
  // flattened approximation of itself — the same song reacting differently depending on an option, which is the
  // defect class docs/229 names. The plan measures the widest NOTE-RELATIVE excursion of the song's own slides
  // (the same "note at or before the slide, wheel relative to its key" law the writer applies) and the MIDI
  // writer writes the larger of this and the option as RPN 0. A slide the format genuinely cannot hold
  // (beyond 96 semitones) is still counted by `slidesClamped`.
  {
    double widestSemitones = 0.0;
    for (std::size_t t = 0; t < plan->notes.size() && t < score.tracks.size(); ++t) {
      for (const hub::HubPitchSlide& slide : score.tracks[t].slides) {
        double notePitch = -1.0;
        for (const HubExportNote& note : plan->notes[t]) {
          if (note.startTick > slide.tick) break;
          if (note.startTick + std::max<std::int32_t>(note.durationTicks, 1) <= slide.tick) continue;
          notePitch = note.pitch;
        }
        if (notePitch < 0.0) continue;
        widestSemitones = std::max(widestSemitones, std::fabs(slide.endPitch - notePitch));
      }
    }
    plan->pitchBendRangeSemitones = std::ceil(widestSemitones);
    if (plan->pitchBendRangeSemitones > options.pitchBendRangeSemitones) {
      plan->report.push_back(
          "hub export plan: the song's own pitch slides need a " +
          std::to_string(static_cast<int>(plan->pitchBendRangeSemitones)) +
          "-semitone bend range (the option asked for " +
          std::to_string(static_cast<int>(std::lround(options.pitchBendRangeSemitones))) +
          "); the MIDI file states the wider range as RPN 0 instead of clipping the slides");
    }
  }
  if (options.effectsToGmCc || options.vibrato == VibratoBake::PitchWheel) {
    const int points = std::max(4, options.bendSamplesPerCycle);
    plan->report.push_back(
        "hub export plan: baked LFOs are sampled at " + std::to_string(points) +
        " point(s) per cycle (a 40-cent lane moves at most " +
        std::to_string(static_cast<int>(std::lround(20.0 * 2.0 * 3.14159265358979 / points))) +
        " cents between points); raise `bendSamplesPerCycle` for a smoother fast LFO at a larger file");
  }
  plan->report.push_back("hub export plan: " + std::to_string(plan->variants.size()) + " preset(s), " +
                         std::to_string(notes) + " note(s), " + std::to_string(programPoints) +
                         " program change(s)");
  if (envelopesBaked > 0) {
    plan->report.push_back("hub export plan: " + std::to_string(envelopesBaked) +
                           " preset envelope(s) baked from the hub ADSR lanes");
  }
  if (lfosBaked > 0) {
    plan->report.push_back("hub export plan: " + std::to_string(lfosBaked) +
                           " preset LFO rate(s) baked in Hz (freqModLFO); the depth is CC1");
  }
  if (percussionNotesWithoutDrumChannel > 0) {
    plan->report.push_back(
        "hub export plan: " + std::to_string(percussionNotesWithoutDrumChannel) + " percussion hit(s) from " +
        std::to_string(percussionKitsOffDrumChannel.size()) +
        " kit(s) stay on their own track channels as melodic presets in bank 0, at the source's own keys - the "
        "'percussion on channel 10' option is off, so several kits coexist but a General MIDI player will not "
        "recognise the part as percussion");
  }
  if (drumNotesMerged > 0) {
    plan->report.push_back(
        "hub export plan: " + std::to_string(drumNotesMerged) + " drum hit(s) from " +
        std::to_string(drumInstrumentIds.size()) + " source kit(s) merged into ONE bank-128 preset at program " +
        std::to_string(plan->variants.empty() ? 0 : plan->variants[static_cast<std::size_t>(mergedDrumVariant)].patch) +
        " with " + std::to_string(drumPieces) + " keyed piece(s) (keys 36.." + std::to_string(nextDrumKey - 1) +
        "); every percussion track shares MIDI channel 10, so per-kit program changes could sound one kit's notes "
        "with another kit's samples");
  }
  if (drumEnvelopesBaked > 0) {
    plan->report.push_back("hub export plan: " + std::to_string(drumEnvelopesBaked) +
                           " kit piece(s) carry their own ADSR lane as the zone envelope");
  }
  if (drumNotesWithoutPiece > 0) {
    plan->report.push_back("hub export plan: " + std::to_string(drumNotesWithoutPiece) +
                           " drum hit(s) name a key with no record; they stay silent, as the Player plays them");
  }
  if (drumKeysExhausted > 0) {
    plan->report.push_back("hub export plan: " + std::to_string(drumKeysExhausted) +
                           " drum piece(s) past MIDI key 127 have no key and are not written");
  }
  if (plan->notesWithNoInstrument > 0) {
    plan->report.push_back("hub export plan: " + std::to_string(plan->notesWithNoInstrument) +
                           " note(s) state no instrument; they export with no program change");
  }
  if (zonesDroppedNoSample > 0) {
    plan->report.push_back("hub export plan: " + std::to_string(zonesDroppedNoSample) +
                           " region(s) name a sample the document does not carry; dropped, not aliased");
  }
  if (regionsOverUnity > 0) {
    plan->report.push_back("hub export plan: " + std::to_string(regionsOverUnity) +
                           " region(s) carry a level above unity; the SF2 attenuation floor is 0 dB");
  }
  if (plan->variantsOverPatchLimit > 0) {
    plan->report.push_back("hub export plan: " + std::to_string(plan->variantsOverPatchLimit) +
                           " preset(s) past MIDI's 128 programs share slot 127");
  }
  // THE CHANNEL-LIMIT WARNING (2026-12-03). MIDI has fifteen melodic channels; this writer never drops a part
  // for the sixteenth - it wraps, and every further part shares a channel with an earlier one. The file then has
  // notational and controller interference that no DAW can undo from the file alone, so it is named rather than
  // left for the user to discover after importing. `summarizeMidiChannelWrap` is the same reading the Export
  // dialog shows, so the report and the dialog cannot disagree about whether this file wraps.
  {
    const MidiChannelWrapSummary wrap = summarizeChannelWrapFromPlan(*plan, options);
    if (wrap.wrapped) {
      plan->report.push_back(
          "WARNING: MIDI channel limit exceeded (" + std::to_string(wrap.totalMelodicParts) +
          " melodic parts for " + std::to_string(wrap.availableChannels) +
          " melodic MIDI channels; " + std::to_string(wrap.sharedChannels) +
          " channel(s) shared). Nothing was dropped: the extra parts wrap onto the existing channels, so a "
          "single DAW VST or SoundFont instance will have notational and controller interference on those "
          "shared channels. Use several VST instances in your DAW for full channel coverage, or enable the "
          "instrument consolidation option in MIDI Export Options.");
    }
  }
  return true;
}

MidiChannelWrapSummary summarizeMidiChannelWrap(const hub::HubScore& score,
                                                const MidiSf2ExportOptions& options) {
  HubExportPlan plan;
  std::string error;
  if (!buildHubExportPlan(score, options, &plan, &error)) return MidiChannelWrapSummary{};
  return summarizeChannelWrapFromPlan(plan, options);
}

// =============================================================================================
// THE MIDI WRITER
// =============================================================================================
namespace {

void writeU16BE(std::vector<std::uint8_t>& buf, std::uint16_t value) {
  buf.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFF));
  buf.push_back(static_cast<std::uint8_t>(value & 0xFF));
}

void writeU32BE(std::vector<std::uint8_t>& buf, std::uint32_t value) {
  buf.push_back(static_cast<std::uint8_t>((value >> 24) & 0xFF));
  buf.push_back(static_cast<std::uint8_t>((value >> 16) & 0xFF));
  buf.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFF));
  buf.push_back(static_cast<std::uint8_t>(value & 0xFF));
}

void writeVlq(std::vector<std::uint8_t>& buf, std::uint32_t value) {
  std::uint32_t buffer = value & 0x7F;
  while ((value >>= 7) > 0) {
    buffer <<= 8;
    buffer |= 0x80;
    buffer += (value & 0x7F);
  }
  for (;;) {
    buf.push_back(static_cast<std::uint8_t>(buffer & 0xFF));
    if ((buffer & 0x80) != 0) {
      buffer >>= 8;
    } else {
      break;
    }
  }
}

struct MidiEvent {
  std::int32_t tick = 0;
  int rank = 0;  // meta 0, note-off 1, program/CC/bend 2, note-on 3
  std::uint8_t status = 0;
  std::uint8_t data1 = 0;
  std::uint8_t data2 = 0;
  bool meta = false;
  std::vector<std::uint8_t> metaPayload;
};

void addMeta(std::vector<MidiEvent>& events, std::int32_t tick, std::uint8_t type,
             std::vector<std::uint8_t> payload) {
  MidiEvent event;
  event.tick = tick;
  event.rank = 0;
  event.meta = true;
  event.status = 0xFF;
  event.data1 = type;
  event.metaPayload = std::move(payload);
  events.push_back(std::move(event));
}

void addChannel(std::vector<MidiEvent>& events, std::int32_t tick, int rank, std::uint8_t status,
                std::uint8_t data1, std::uint8_t data2) {
  MidiEvent event;
  event.tick = std::max<std::int32_t>(tick, 0);
  event.rank = rank;
  event.status = status;
  event.data1 = data1;
  event.data2 = data2;
  events.push_back(std::move(event));
}

void addCc(std::vector<MidiEvent>& events, std::int32_t tick, std::uint8_t channel, int cc, int value) {
  addChannel(events, tick, 2, static_cast<std::uint8_t>(0xB0 | (channel & 0x0F)),
             static_cast<std::uint8_t>(clampInt(cc, 0, 127)), static_cast<std::uint8_t>(clampInt(value, 0, 127)));
}

void addProgram(std::vector<MidiEvent>& events, std::int32_t tick, std::uint8_t channel, int patch) {
  addChannel(events, tick, 2, static_cast<std::uint8_t>(0xC0 | (channel & 0x0F)),
             static_cast<std::uint8_t>(clampInt(patch, 0, 127)), 0);
}

void addNote(std::vector<MidiEvent>& events, std::int32_t tick, std::uint8_t channel, int key, int velocity,
             bool on) {
  addChannel(events, tick, on ? 3 : 1, static_cast<std::uint8_t>((on ? 0x90 : 0x80) | (channel & 0x0F)),
             static_cast<std::uint8_t>(clampInt(key, 0, 127)), static_cast<std::uint8_t>(clampInt(velocity, 0, 127)));
}

// The pitch the track is asking for, in semitones, as the SF2/MIDI player should sound it. A bend is the
// difference between this and the MIDI KEY that is sounding, divided by the RPN's range.
double bendUnits(double cents, double rangeSemitones) {
  const double norm = clampValue(cents / (rangeSemitones * 100.0), -1.0, 1.0);
  return std::clamp(8192.0 + norm * 8191.0, 0.0, 16383.0);
}

void addBend(std::vector<MidiEvent>& events, std::int32_t tick, std::uint8_t channel, double value) {
  const int units = static_cast<int>(std::lround(value));
  addChannel(events, tick, 2, static_cast<std::uint8_t>(0xE0 | (channel & 0x0F)),
             static_cast<std::uint8_t>(clampInt(units, 0, 16383) & 0x7F),
             static_cast<std::uint8_t>((clampInt(units, 0, 16383) >> 7) & 0x7F));
}

double secondsPerTick(const hub::HubScore& score, std::int32_t tick) {
  double bpm = 120.0;
  for (const hub::HubTempoPoint& tempo : score.timing.tempoMap) {
    if (tempo.tick > tick) break;
    if (tempo.bpm > 1.0) bpm = tempo.bpm;
  }
  const double tpq = score.timing.ticksPerQuarter > 0 ? score.timing.ticksPerQuarter : 48.0;
  return 60.0 / (bpm * tpq);
}

// THE LFO'S SHAPE. The hub's `shape` is the source driver's form index with 0 = sine (the AKAO/PSX default).
// Only the three forms measured in the corpus are synthesised; anything else falls back to sine and the caller
// counts it.
double lfoWave(int shape, double phase) {
  const double turn = phase - std::floor(phase);
  switch (shape) {
    case 1:  // triangle
      return 4.0 * std::fabs(turn - 0.5) - 1.0;
    case 2:  // square
      return turn < 0.5 ? 1.0 : -1.0;
    default:
      return std::sin(turn * 6.283185307179586);
  }
}

// =============================================================================================
// THE CONSOLIDATED MIDI WRITER (`consolidateInstruments`)
// =============================================================================================
//
// ONE MTrk AND ONE CHANNEL PER DISTINCT INSTRUMENT. The normal writer mirrors the hub's tracks, so a song with
// more than fifteen melodic tracks wraps its channels. This mode groups every source track that plays the same
// instrument into one MIDI track, which is the shape a DAW wants: one VST/SoundFont instance per instrument, no
// notational interference between parts that the file cannot separate. The cost is stated where it is paid:
// panning is dropped (two merged parts would otherwise fight over CC10), and everything else - slurs, slides,
// vibrato, volume/expression/reverb controllers and program changes - is carried across from its source track.
//
// Slur state stays PER SOURCE TRACK (`t`), so two source tracks that share a consolidated track can never join
// each other's notes into one slur. Slides are resolved against their own source track's notes and anchors, then
// written onto the consolidated track.
bool writeConsolidatedMidi(const std::string& path, const hub::HubScore& score, const HubExportPlan& plan,
                           const MidiSf2ExportOptions& options, std::vector<std::string>* report,
                           std::string* error) {
  struct Part {
    std::string key;
    std::string name;
    std::uint8_t channel = 0;
    bool drum = false;
    std::vector<MidiEvent> events;
    int lastPatch = -1;
    double bend = 8192.0;
  };
  struct Sounding {
    bool active = false;
    int part = -1;
    int key = 60;
    std::int32_t endTick = 0;
    int variant = -1;
    double pitch = 60.0;
    std::size_t noteOffIndex = 0;
  };
  struct Anchor {
    std::int32_t tick = 0;
    double cents = 0.0;
  };

  std::map<std::string, std::string> instrumentNames;
  for (const hub::HubInstrument& instrument : score.instruments) {
    instrumentNames.emplace(instrument.id, instrument.name);
  }

  std::vector<bool> used(plan.variants.size(), false);
  bool usedNoInstrument = false;
  for (const std::vector<HubExportNote>& trackNotes : plan.notes) {
    for (const HubExportNote& note : trackNotes) {
      if (note.variant < 0 || static_cast<std::size_t>(note.variant) >= plan.variants.size()) {
        usedNoInstrument = true;
      } else {
        used[static_cast<std::size_t>(note.variant)] = true;
      }
    }
  }

  std::vector<Part> parts;
  std::vector<int> variantPart(plan.variants.size(), -1);
  std::map<std::string, int> partByKey;
  const auto addPart = [&](const std::string& key, std::string name, bool drum) {
    Part part;
    part.key = key;
    part.name = std::move(name);
    part.drum = drum;
    const int index = static_cast<int>(parts.size());
    partByKey.emplace(key, index);
    parts.push_back(std::move(part));
    return index;
  };
  for (std::size_t v = 0; v < plan.variants.size(); ++v) {
    if (!used[v]) continue;
    const HubExportVariant& variant = plan.variants[v];
    const std::string key =
        variant.drum ? std::string("drum:kit")
                     : (variant.instrumentId.empty() ? variant.name : variant.instrumentId);
    const auto existing = partByKey.find(key);
    if (existing != partByKey.end()) {
      variantPart[v] = existing->second;
      continue;
    }
    std::string name = variant.drum ? std::string("Drum kit") : std::string();
    if (!variant.drum) {
      const auto named = instrumentNames.find(variant.instrumentId);
      name = named != instrumentNames.end() ? named->second : variant.name;
    }
    if (name.empty()) name = "Patch " + std::to_string(variant.patch);
    variantPart[v] = addPart(key, std::move(name), variant.drum);
  }
  int noInstrumentPart = -1;
  if (usedNoInstrument) noInstrumentPart = addPart("no-instrument", "No instrument", false);
  if (parts.empty()) addPart("conductor", "Conductor", false);  // a song with no notes still carries tempo/meter

  int nextMelodicChannel = 0;
  for (Part& part : parts) {
    if (part.drum) {
      part.channel = static_cast<std::uint8_t>(kMidiDrumChannel);
    } else {
      part.channel = kMelodicChannels[static_cast<std::size_t>(nextMelodicChannel) % kMelodicChannels.size()];
      ++nextMelodicChannel;
    }
  }

  const std::int32_t tpq = score.timing.ticksPerQuarter > 0 ? score.timing.ticksPerQuarter : 48;
  const double rangeSemitones =
      clampValue(std::max(options.pitchBendRangeSemitones, plan.pitchBendRangeSemitones), 1.0, 96.0);

  // THE PITCH-WHEEL RANGE, ONCE PER MELODIC CHANNEL, and the part's first program at tick 0 so the channel is
  // initialised before its first note even when that note starts later.
  for (Part& part : parts) {
    if (part.drum) continue;
    addCc(part.events, 0, part.channel, kCcRpnMsb, 0);
    addCc(part.events, 0, part.channel, kCcRpnLsb, 0);
    addCc(part.events, 0, part.channel, kCcDataEntryMsb, static_cast<int>(std::lround(rangeSemitones)));
    addCc(part.events, 0, part.channel, kCcDataEntryLsb, 0);
  }
  const auto partOfNote = [&](const HubExportNote& note) {
    return note.variant >= 0 && static_cast<std::size_t>(note.variant) < plan.variants.size()
               ? variantPart[static_cast<std::size_t>(note.variant)]
               : noInstrumentPart;
  };
  for (const std::vector<HubExportNote>& trackNotes : plan.notes) {
    for (const HubExportNote& note : trackNotes) {
      const int index = partOfNote(note);
      if (index < 0) continue;
      Part& part = parts[static_cast<std::size_t>(index)];
      if (part.lastPatch >= 0) continue;
      if (note.variant < 0 || static_cast<std::size_t>(note.variant) >= plan.variants.size()) continue;
      const HubExportVariant& variant = plan.variants[static_cast<std::size_t>(note.variant)];
      addProgram(part.events, 0, part.channel, variant.patch);
      part.lastPatch = variant.patch;
    }
  }
  for (Part& part : parts) {
    addMeta(part.events, 0, 0x03, std::vector<std::uint8_t>(part.name.begin(), part.name.end()));
  }

  // ---- tempo, meter and loop on track 0 ---------------------------------------------------------
  {
    Part& conductor = parts.front();
    for (const hub::HubTempoPoint& tempo : score.timing.tempoMap) {
      const double bpm = clampValue(tempo.bpm, 1.0, 1000.0);
      const std::uint32_t usPerQuarter = static_cast<std::uint32_t>(std::lround(60000000.0 / bpm));
      addMeta(conductor.events, tempo.tick, 0x51,
              {static_cast<std::uint8_t>((usPerQuarter >> 16) & 0xFF),
               static_cast<std::uint8_t>((usPerQuarter >> 8) & 0xFF),
               static_cast<std::uint8_t>(usPerQuarter & 0xFF)});
    }
    for (const hub::HubMeterPoint& meter : score.timing.meterMap) {
      int denominator = meter.denominator > 0 ? meter.denominator : 4;
      int power = 0;
      while (denominator > 1 && (denominator & 1) == 0 && power < 7) {
        denominator >>= 1;
        ++power;
      }
      addMeta(conductor.events, meter.tick, 0x58,
              {static_cast<std::uint8_t>(clampInt(meter.numerator, 1, 255)),
               static_cast<std::uint8_t>(power), 24, 8});
    }
    if (options.loopMarkers && score.timing.loop.kind != hub::HubLoopKind::None &&
        score.timing.loop.endTick > score.timing.loop.startTick) {
      const std::string start = "LOOP_START";
      const std::string end = "LOOP_END";
      addMeta(conductor.events, score.timing.loop.startTick, 0x06,
              std::vector<std::uint8_t>(start.begin(), start.end()));
      addMeta(conductor.events, score.timing.loop.endTick, 0x06,
              std::vector<std::uint8_t>(end.begin(), end.end()));
    }
  }

  const auto melodicPartAt = [&](std::size_t t, std::int32_t tick) {
    int found = -1;
    for (const HubExportNote& note : plan.notes[t]) {
      if (note.startTick > tick) break;
      if (note.variant < 0 || static_cast<std::size_t>(note.variant) >= plan.variants.size()) continue;
      if (plan.variants[static_cast<std::size_t>(note.variant)].drum) continue;
      if (tick < note.startTick + std::max<std::int32_t>(note.durationTicks, 1)) {
        found = variantPart[static_cast<std::size_t>(note.variant)];
      }
    }
    if (found >= 0) return found;
    for (const HubExportNote& note : plan.notes[t]) {
      if (note.variant < 0 || static_cast<std::size_t>(note.variant) >= plan.variants.size()) continue;
      if (plan.variants[static_cast<std::size_t>(note.variant)].drum) continue;
      const int index = partOfNote(note);
      if (index >= 0) return index;
    }
    return -1;
  };
  const auto anyPartAt = [&](std::size_t t, std::int32_t tick) {
    int found = -1;
    for (const HubExportNote& note : plan.notes[t]) {
      if (note.startTick > tick) break;
      found = partOfNote(note);
    }
    if (found >= 0) return found;
    for (const HubExportNote& note : plan.notes[t]) {
      const int index = partOfNote(note);
      if (index >= 0) return index;
    }
    return -1;
  };
  const auto controlPartAt = [&](std::size_t t, std::int32_t tick) {
    const int melodic = melodicPartAt(t, tick);
    return melodic >= 0 ? melodic : anyPartAt(t, tick);
  };

  std::size_t slursBaked = 0;
  std::size_t slursRetriggered = 0;
  std::size_t slidesBaked = 0;
  std::size_t slidesClamped = 0;
  std::size_t vibratoEvents = 0;
  std::size_t lfoBendEvents = 0;
  std::size_t controlEvents = 0;
  std::size_t bendEmitted = 0;
  std::size_t omittedPanControls = 0;
  std::size_t omittedPanLfoLanes = 0;

  for (std::size_t t = 0; t < plan.notes.size(); ++t) {
    Sounding sounding;
    std::vector<Anchor> anchors;
    for (const HubExportNote& note : plan.notes[t]) {
      const int partIndex = partOfNote(note);
      if (partIndex < 0) continue;
      Part& part = parts[static_cast<std::size_t>(partIndex)];
      const bool hasVariant = note.variant >= 0 &&
                              static_cast<std::size_t>(note.variant) < plan.variants.size();
      const HubExportVariant* variant = hasVariant ? &plan.variants[static_cast<std::size_t>(note.variant)]
                                                   : nullptr;
      const bool drum = variant != nullptr && variant->drum;
      const std::int32_t hold = std::max<std::int32_t>(note.durationTicks, 1);
      const int key = note.key >= 0 ? clampInt(note.key, 0, 127)
                                    : clampInt(static_cast<int>(std::lround(note.pitch)), 0, 127);
      const int velocity = options.translateVelocity
                               ? clampInt(static_cast<int>(std::lround(note.velocity * 127.0)), 1, 127)
                               : 100;
      if (variant != nullptr && !drum && part.lastPatch != variant->patch) {
        addProgram(part.events, note.startTick, part.channel, variant->patch);
        part.lastPatch = variant->patch;
      }
      const bool canSlur = options.slursToPitchWheel && note.slurred && !drum && sounding.active &&
                           sounding.part == partIndex && sounding.variant == note.variant &&
                           note.startTick <= sounding.endTick + 1;
      if (canSlur && sounding.noteOffIndex < part.events.size()) {
        const double cents = (note.pitch - static_cast<double>(sounding.key)) * 100.0;
        if (std::fabs(cents) <= rangeSemitones * 100.0) {
          part.events[sounding.noteOffIndex].tick =
              std::max(part.events[sounding.noteOffIndex].tick, note.startTick + hold);
          const double units = bendUnits(cents, rangeSemitones);
          addBend(part.events, note.startTick, part.channel, units);
          part.bend = units;
          anchors.push_back(Anchor{note.startTick, cents});
          ++bendEmitted;
          sounding.endTick = note.startTick + hold;
          sounding.pitch = note.pitch;
          ++slursBaked;
          continue;
        }
        ++slursRetriggered;
      }
      addNote(part.events, note.startTick, part.channel, key, velocity, true);
      addNote(part.events, note.startTick + hold, part.channel, key, 0, false);
      const std::size_t noteOffIndex = part.events.size() - 1;
      if (!drum) {
        const double cents = (note.pitch - static_cast<double>(key)) * 100.0;
        anchors.push_back(Anchor{note.startTick, cents});
        const double units = bendUnits(cents, rangeSemitones);
        addBend(part.events, note.startTick, part.channel, units);
        part.bend = units;
        ++bendEmitted;
      }
      sounding.active = true;
      sounding.part = partIndex;
      sounding.key = key;
      sounding.endTick = note.startTick + hold;
      sounding.variant = note.variant;
      sounding.pitch = note.pitch;
      sounding.noteOffIndex = noteOffIndex;
    }

    const auto anchorCentsAt = [&anchors](std::int32_t tick) {
      double cents = 0.0;
      for (const Anchor& anchor : anchors) {
        if (anchor.tick > tick) break;
        cents = anchor.cents;
      }
      return cents;
    };

    // ---- pitch slides, resolved per SOURCE track then written to its consolidated track -----------
    if (options.bakePitchSlides && t < score.tracks.size()) {
      for (const hub::HubPitchSlide& slide : score.tracks[t].slides) {
        int partIndex = -1;
        int key = -1;
        for (const HubExportNote& note : plan.notes[t]) {
          if (note.startTick > slide.tick) break;
          const bool hasVariant = note.variant >= 0 &&
                                  static_cast<std::size_t>(note.variant) < plan.variants.size();
          if (!hasVariant || plan.variants[static_cast<std::size_t>(note.variant)].drum) continue;
          if (slide.tick < note.startTick + std::max<std::int32_t>(note.durationTicks, 1)) {
            key = clampInt(static_cast<int>(std::lround(note.pitch)), 0, 127);
            partIndex = partOfNote(note);
          }
        }
        if (key < 0 || partIndex < 0) continue;
        Part& part = parts[static_cast<std::size_t>(partIndex)];
        const double startCents = anchorCentsAt(slide.tick);
        double endCents = (slide.endPitch - static_cast<double>(key)) * 100.0;
        const double limit = rangeSemitones * 100.0;
        if (std::fabs(endCents) > limit) {
          endCents = clampValue(endCents, -limit, limit);
          ++slidesClamped;
        }
        const std::int32_t duration = std::max<std::int32_t>(slide.durationTicks, 1);
        const std::int32_t endTick = slide.tick + duration;
        const int steps = clampInt((endTick - slide.tick) / 4, 4, 64);
        for (int step = 1; step <= steps; ++step) {
          const double fraction = static_cast<double>(step) / static_cast<double>(steps);
          const double cents = startCents + (endCents - startCents) * fraction;
          const std::int32_t tick =
              slide.tick + static_cast<std::int32_t>(static_cast<double>(duration) * fraction);
          addBend(part.events, tick, part.channel, bendUnits(cents, rangeSemitones));
          ++bendEmitted;
        }
        part.bend = bendUnits(endCents, rangeSemitones);
        ++slidesBaked;
      }
    }

    // ---- vibrato: CC1 depth or the LFO sampled into the wheel, on the sounding instrument's track ----
    if (t < score.tracks.size() && !score.tracks[t].vibratos.empty()) {
      const std::vector<hub::HubVibrato>& lanes = score.tracks[t].vibratos;
      for (std::size_t i = 0; i < lanes.size(); ++i) {
        const std::int32_t partIndex = melodicPartAt(t, lanes[i].tick);
        if (partIndex < 0) continue;
        Part& part = parts[static_cast<std::size_t>(partIndex)];
        const hub::HubVibrato& lane = lanes[i];
        const std::int32_t laneEnd =
            i + 1 < lanes.size() ? lanes[i + 1].tick
                                 : std::max(score.tracks[t].endTick, lane.tick + 1);
        if (options.vibrato == VibratoBake::Modulation) {
          if (lane.depthCents <= 0.0) {
            addCc(part.events, lane.tick, part.channel, kCcModulation, 0);
            continue;
          }
          const int target = clampInt(
              static_cast<int>(std::lround(127.0 * std::min(1.0, lane.depthCents / 50.0))), 0, 127);
          if (lane.delayTicks <= 1) {
            addCc(part.events, lane.tick, part.channel, kCcModulation, target);
          } else {
            addCc(part.events, lane.tick, part.channel, kCcModulation, 0);
            const int steps = clampInt(lane.delayTicks / 4, 3, 32);
            for (int step = 1; step <= steps; ++step) {
              const double fraction = static_cast<double>(step) / static_cast<double>(steps);
              addCc(part.events,
                    lane.tick + static_cast<std::int32_t>(static_cast<double>(lane.delayTicks) * fraction),
                    part.channel, kCcModulation,
                    static_cast<int>(std::lround(static_cast<double>(target) * fraction)));
            }
          }
          ++vibratoEvents;
          continue;
        }
        if (lane.rateHz <= 0.0 || lane.depthCents <= 0.0 || laneEnd <= lane.tick) continue;
        const double secondsPerCycle = 1.0 / lane.rateHz;
        const double tickSeconds = secondsPerTick(score, lane.tick);
        const double samplesPerCycle = std::max(4, options.bendSamplesPerCycle);
        const double stepTicks =
            std::max(1.0, secondsPerCycle / samplesPerCycle / std::max(tickSeconds, 1e-6));
        const double amplitude = lane.depthCents / 2.0;
        std::int32_t tick = lane.tick;
        while (tick < laneEnd) {
          const double elapsed = static_cast<double>(tick - lane.tick) * tickSeconds;
          double fade = 1.0;
          if (lane.delayTicks > 0) {
            const double delaySeconds = static_cast<double>(lane.delayTicks) * tickSeconds;
            fade = delaySeconds > 0.0 ? clampValue(elapsed / delaySeconds, 0.0, 1.0) : 1.0;
          }
          const double wave = lfoWave(lane.shape, elapsed / secondsPerCycle) * amplitude * fade;
          const double units = bendUnits(anchorCentsAt(tick) + wave, rangeSemitones);
          addBend(part.events, tick, part.channel, units);
          part.bend = units;
          ++lfoBendEvents;
          tick += static_cast<std::int32_t>(std::max(1.0, std::round(stepTicks)));
        }
        ++vibratoEvents;
      }
    }

    // ---- level lanes: PAN IS DROPPED, every other controller is carried over ----------------------
    if (t < score.tracks.size()) {
      omittedPanLfoLanes += score.tracks[t].panLfos.size();
      std::array<double, 4> current = {1.0, 1.0, 0.0, 0.0};
      for (const hub::HubControlPoint& point : score.tracks[t].controls) {
        if (point.param == hub::HubLevelParam::Pan) {
          ++omittedPanControls;
          current[2] = point.value;
          continue;
        }
        const std::int32_t partIndex = controlPartAt(t, point.tick);
        if (partIndex < 0) continue;
        Part& part = parts[static_cast<std::size_t>(partIndex)];
        int cc = kCcVolume;
        bool useExpression = false;
        switch (point.param) {
          case hub::HubLevelParam::Volume:
            useExpression = options.volumeSlidesToExpression && point.fadeTicks > 0;
            cc = useExpression ? kCcExpression : kCcVolume;
            break;
          case hub::HubLevelParam::Expression:
            cc = kCcExpression;
            useExpression = true;
            break;
          case hub::HubLevelParam::Pan:
            continue;
          case hub::HubLevelParam::ReverbSend:
            if (!options.effectsToGmCc) continue;
            cc = kCcReverbSend;
            break;
        }
        std::size_t slot = 0;
        switch (point.param) {
          case hub::HubLevelParam::Volume: slot = 0; break;
          case hub::HubLevelParam::Expression: slot = 1; break;
          case hub::HubLevelParam::Pan: slot = 2; break;
          case hub::HubLevelParam::ReverbSend: slot = 3; break;
        }
        const auto toMidi = [&](hub::HubLevelParam param, double value) {
          if (param == hub::HubLevelParam::Pan) {
            return clampInt(static_cast<int>(std::lround(64.0 + clampValue(value, -1.0, 1.0) * 63.0)), 0, 127);
          }
          return clampInt(static_cast<int>(std::lround(clampValue(value, 0.0, 1.0) * 127.0)), 0, 127);
        };
        const int target = toMidi(point.param, point.value);
        if (point.fadeTicks > 1) {
          const int start = toMidi(point.param, current[slot]);
          const int steps = clampInt(point.fadeTicks / 4, 3, 32);
          for (int step = 1; step <= steps; ++step) {
            const double fraction = static_cast<double>(step) / static_cast<double>(steps);
            const int value = static_cast<int>(
                std::lround(static_cast<double>(start) + (static_cast<double>(target) - start) * fraction));
            addCc(part.events,
                  point.tick + static_cast<std::int32_t>(static_cast<double>(point.fadeTicks) * fraction),
                  part.channel, cc, value);
            ++controlEvents;
          }
        } else {
          addCc(part.events, point.tick, part.channel, cc, target);
          ++controlEvents;
        }
        current[slot] = point.value;
      }
    }
  }

  // LEAVE EVERY MELODIC CHANNEL UNBENT, once per consolidated track.
  for (Part& part : parts) {
    if (part.drum) continue;
    std::int32_t lastEventTick = 0;
    for (const MidiEvent& event : part.events) lastEventTick = std::max(lastEventTick, event.tick);
    if (lastEventTick > 0 && std::fabs(part.bend - 8192.0) > 0.5) {
      addBend(part.events, lastEventTick + 1, part.channel, 8192.0);
      ++bendEmitted;
    }
  }

  std::vector<std::uint8_t> fileBytes;
  fileBytes.insert(fileBytes.end(), {'M', 'T', 'h', 'd'});
  writeU32BE(fileBytes, 6);
  writeU16BE(fileBytes, 1);
  writeU16BE(fileBytes, static_cast<std::uint16_t>(parts.size()));
  writeU16BE(fileBytes, static_cast<std::uint16_t>(tpq));
  for (Part& part : parts) {
    std::stable_sort(part.events.begin(), part.events.end(), [](const MidiEvent& a, const MidiEvent& b) {
      if (a.tick != b.tick) return a.tick < b.tick;
      return a.rank < b.rank;
    });
    std::vector<std::uint8_t> trackBytes;
    std::int32_t currentTick = 0;
    for (const MidiEvent& event : part.events) {
      const std::uint32_t delta =
          static_cast<std::uint32_t>(std::max<std::int32_t>(event.tick - currentTick, 0));
      writeVlq(trackBytes, delta);
      currentTick = std::max(currentTick, event.tick);
      if (event.meta) {
        trackBytes.push_back(0xFF);
        trackBytes.push_back(event.data1);
        writeVlq(trackBytes, static_cast<std::uint32_t>(event.metaPayload.size()));
        trackBytes.insert(trackBytes.end(), event.metaPayload.begin(), event.metaPayload.end());
        continue;
      }
      trackBytes.push_back(event.status);
      trackBytes.push_back(event.data1);
      const std::uint8_t type = event.status & 0xF0;
      if (type != 0xC0 && type != 0xD0) trackBytes.push_back(event.data2);
    }
    writeVlq(trackBytes, 0);
    trackBytes.insert(trackBytes.end(), {0xFF, 0x2F, 0x00});
    fileBytes.insert(fileBytes.end(), {'M', 'T', 'r', 'k'});
    writeU32BE(fileBytes, static_cast<std::uint32_t>(trackBytes.size()));
    fileBytes.insert(fileBytes.end(), trackBytes.begin(), trackBytes.end());
  }
  std::ofstream out(path, std::ios::binary);
  if (!out) {
    if (error != nullptr) *error = "Failed to open output file: " + path;
    return false;
  }
  out.write(reinterpret_cast<const char*>(fileBytes.data()), static_cast<std::streamsize>(fileBytes.size()));
  if (!out.good()) {
    if (error != nullptr) *error = "Failed to write output file: " + path;
    return false;
  }
  if (report != nullptr) {
    report->push_back("hub MIDI: " + std::to_string(parts.size()) +
                      " consolidated track(s) (one per distinct instrument), " + std::to_string(tpq) +
                      " ticks/quarter, pitch-wheel range " +
                      std::to_string(static_cast<int>(std::lround(rangeSemitones))) + " semitone(s)");
    report->push_back("hub MIDI: " + std::to_string(bendEmitted) + " pitch-bend event(s), " +
                      std::to_string(lfoBendEvents) + " baked LFO bend(s), " +
                      std::to_string(vibratoEvents) + " vibrato lane(s), " + std::to_string(controlEvents) +
                      " controller event(s)");
    report->push_back("hub MIDI: consolidated mode dropped panning: " + std::to_string(omittedPanControls) +
                      " pan control(s) and " + std::to_string(omittedPanLfoLanes) + " pan-LFO lane(s) omitted");
    if (slursBaked > 0 || slursRetriggered > 0) {
      report->push_back("hub MIDI: " + std::to_string(slursBaked) +
                        " slur(s) baked to the pitch wheel, " + std::to_string(slursRetriggered) +
                        " retriggered (the move leaves the wheel's range)");
    }
    if (slidesBaked > 0 || slidesClamped > 0) {
      report->push_back("hub MIDI: " + std::to_string(slidesBaked) + " pitch slide(s) baked, " +
                        std::to_string(slidesClamped) + " clamped by the wheel's range");
    }
    if (options.vibrato == VibratoBake::Modulation) {
      report->push_back(
          "hub MIDI: vibrato is CC1 (modulation) depth ramps; the SF2 carries the LFO rate in Hz, and a synth's "
          "own modulation ceiling limits depth beyond about 50 cents");
    } else {
      report->push_back("hub MIDI: vibrato is sampled into the pitch wheel (exact depth and shape)");
    }
  }
  return true;
}

}  // namespace

bool exportMidiFromHub(const std::string& path, const hub::HubScore& score, const HubExportPlan& plan,
                       const MidiSf2ExportOptions& options, std::vector<std::string>* report,
                       std::string* error) {
  if (plan.notes.size() != score.tracks.size()) {
    if (error != nullptr) *error = "the export plan does not describe this hub document";
    return false;
  }
  // THE CONSOLIDATED LAYOUT IS ITS OWN WRITER: grouping parts by instrument changes every track's channel,
  // slur state and program timeline, so it is not a flag inside the per-track loop (which must stay byte-for-byte
  // identical when the option is off).
  if (options.consolidateInstruments) {
    return writeConsolidatedMidi(path, score, plan, options, report, error);
  }
  std::ofstream out(path, std::ios::binary);
  if (!out) {
    if (error != nullptr) *error = "Failed to open output file: " + path;
    return false;
  }

  const std::int32_t tpq = score.timing.ticksPerQuarter > 0 ? score.timing.ticksPerQuarter : 48;
  // THE RANGE THE SONG NEEDS WINS OVER THE OPTION (`HubExportPlan::pitchBendRangeSemitones`): a slide is source
  // data, and clipping it at a fixed 12 semitones made the same song export differently from what it plays.
  const double rangeSemitones =
      clampValue(std::max(options.pitchBendRangeSemitones, plan.pitchBendRangeSemitones), 1.0, 96.0);
  const std::size_t numTracks = std::max<std::size_t>(score.tracks.size(), 1);

  // WHO USES WHICH MELODIC CHANNEL. One channel per track until the fifteen run out; the extra tracks share
  // (the writer then restates program/bend state at every note). Drum notes always go to channel 9.
  std::vector<std::uint8_t> melodicChannel(score.tracks.size(), kMidiDrumChannel);
  std::vector<bool> hasMelodic(score.tracks.size(), false);
  std::vector<bool> hasDrum(score.tracks.size(), false);
  for (std::size_t t = 0; t < plan.notes.size(); ++t) {
    for (const HubExportNote& note : plan.notes[t]) {
      if (note.variant < 0) continue;
      const HubExportVariant& variant = plan.variants[static_cast<std::size_t>(note.variant)];
      (variant.drum ? hasDrum[t] : hasMelodic[t]) = true;
    }
  }
  int nextChannel = 0;
  for (std::size_t t = 0; t < score.tracks.size(); ++t) {
    if (!hasMelodic[t]) continue;
    melodicChannel[t] = kMelodicChannels[static_cast<std::size_t>(nextChannel % kMelodicChannels.size())];
    ++nextChannel;
  }
  std::array<int, 16> channelUsers{};
  for (std::size_t t = 0; t < score.tracks.size(); ++t) {
    if (hasMelodic[t]) ++channelUsers[melodicChannel[t]];
  }
  std::vector<bool> channelShared(score.tracks.size(), false);
  for (std::size_t t = 0; t < score.tracks.size(); ++t) {
    channelShared[t] = hasMelodic[t] && channelUsers[melodicChannel[t]] > 1;
  }

  std::vector<std::uint8_t> fileBytes;
  fileBytes.insert(fileBytes.end(), {'M', 'T', 'h', 'd'});
  writeU32BE(fileBytes, 6);
  writeU16BE(fileBytes, 1);  // format 1: one MTrk per part, tempo/meter on track 0
  writeU16BE(fileBytes, static_cast<std::uint16_t>(numTracks));
  writeU16BE(fileBytes, static_cast<std::uint16_t>(tpq));

  std::size_t slursBaked = 0;
  std::size_t slursRetriggered = 0;
  std::size_t slidesBaked = 0;
  std::size_t slidesClamped = 0;
  std::size_t vibratoEvents = 0;
  std::size_t lfoBendEvents = 0;
  std::size_t panLfoEvents = 0;
  std::size_t controlEvents = 0;
  std::size_t bendEmitted = 0;
  std::set<int> bendRangeChannels;
  // THE PATCH EACH CHANNEL IS CURRENTLY ON, ACROSS TRACKS. A channel can be shared (more than fifteen melodic
  // parts), and then a program change from one track is in force for the next note of another - so the state is
  // the CHANNEL's, not the track's.
  std::array<int, 16> channelPatch{};
  channelPatch.fill(-1);

  for (std::size_t t = 0; t < numTracks; ++t) {
    std::vector<MidiEvent> events;
    const std::uint8_t melodicCh = t < melodicChannel.size() ? melodicChannel[t]
                                                            : static_cast<std::uint8_t>(kMidiDrumChannel);
    const bool shared = t < channelShared.size() && channelShared[t];

    if (t == 0) {
      // TEMPO AND METER, the hub's own maps (not seconds converted back).
      for (const hub::HubTempoPoint& tempo : score.timing.tempoMap) {
        const double bpm = clampValue(tempo.bpm, 1.0, 1000.0);
        const std::uint32_t usPerQuarter = static_cast<std::uint32_t>(std::lround(60000000.0 / bpm));
        addMeta(events, tempo.tick, 0x51,
                {static_cast<std::uint8_t>((usPerQuarter >> 16) & 0xFF),
                 static_cast<std::uint8_t>((usPerQuarter >> 8) & 0xFF),
                 static_cast<std::uint8_t>(usPerQuarter & 0xFF)});
      }
      for (const hub::HubMeterPoint& meter : score.timing.meterMap) {
        int denominator = meter.denominator > 0 ? meter.denominator : 4;
        int power = 0;
        while (denominator > 1 && (denominator & 1) == 0 && power < 7) {
          denominator >>= 1;
          ++power;
        }
        addMeta(events, meter.tick, 0x58,
                {static_cast<std::uint8_t>(clampInt(meter.numerator, 1, 255)),
                 static_cast<std::uint8_t>(power), 24, 8});
      }
      if (options.loopMarkers && score.timing.loop.kind != hub::HubLoopKind::None &&
          score.timing.loop.endTick > score.timing.loop.startTick) {
        const std::string start = "LOOP_START";
        const std::string end = "LOOP_END";
        addMeta(events, score.timing.loop.startTick, 0x06,
                std::vector<std::uint8_t>(start.begin(), start.end()));
        addMeta(events, score.timing.loop.endTick, 0x06, std::vector<std::uint8_t>(end.begin(), end.end()));
      }
    }

    const hub::HubTrack& track = t < score.tracks.size() ? score.tracks[t] : hub::HubTrack{};
    if (!track.name.empty()) {
      addMeta(events, 0, 0x03, std::vector<std::uint8_t>(track.name.begin(), track.name.end()));
    }

    // THE PITCH-WHEEL RANGE, ONCE PER CHANNEL: RPN 0 = 0 with data entry = the chosen semitones. A player that
    // honours RPN reproduces this file's pitch; one that does not still gets the range the bends were scaled
    // with, so the note that is 12 semitones away is at least in the right direction.
    const auto ensureBendRange = [&](std::uint8_t channel) {
      if (channel == kMidiDrumChannel) return;
      if (!bendRangeChannels.insert(channel).second) return;
      addCc(events, 0, channel, kCcRpnMsb, 0);
      addCc(events, 0, channel, kCcRpnLsb, 0);
      addCc(events, 0, channel, kCcDataEntryMsb, static_cast<int>(std::lround(rangeSemitones)));
      addCc(events, 0, channel, kCcDataEntryLsb, 0);
    };

    // ---- programs ---------------------------------------------------------------------------
    if (t < plan.programs.size()) {
      for (const HubExportProgramPoint& point : plan.programs[t]) {
        if (point.variant < 0 || static_cast<std::size_t>(point.variant) >= plan.variants.size()) continue;
        const HubExportVariant& variant = plan.variants[static_cast<std::size_t>(point.variant)];
        const std::uint8_t channel = variant.drum ? static_cast<std::uint8_t>(kMidiDrumChannel) : melodicCh;
        if (channelPatch[channel] == variant.patch) continue;
        if (!variant.drum) ensureBendRange(channel);
        addProgram(events, point.tick, channel, variant.patch);
        channelPatch[channel] = variant.patch;
      }
    }

    // ---- notes ------------------------------------------------------------------------------
    struct Sounding {
      bool active = false;
      int key = 60;
      std::int32_t endTick = 0;
      int variant = -1;
      double pitch = 60.0;
      std::uint8_t channel = 0;
      std::size_t noteOffIndex = 0;
    } sounding;
    struct Anchor {
      std::int32_t tick = 0;
      double cents = 0.0;  // the sounding note's own pitch minus its MIDI key
    };
    std::vector<Anchor> anchors;
    std::array<double, 16> channelBend{};
    channelBend.fill(8192.0);

    if (t < plan.notes.size()) {
      for (const HubExportNote& note : plan.notes[t]) {
        const bool hasVariant = note.variant >= 0 &&
                                static_cast<std::size_t>(note.variant) < plan.variants.size();
        const HubExportVariant* variant = hasVariant ? &plan.variants[static_cast<std::size_t>(note.variant)]
                                                     : nullptr;
        const bool drum = variant != nullptr && variant->drum;
        const std::uint8_t channel = drum ? static_cast<std::uint8_t>(kMidiDrumChannel) : melodicCh;
        const std::int32_t hold = std::max<std::int32_t>(note.durationTicks, 1);
        // A merged-kit piece states the key it was assigned; every other note sounds at its own rounded pitch.
        const int key = note.key >= 0 ? clampInt(note.key, 0, 127)
                                      : clampInt(static_cast<int>(std::lround(note.pitch)), 0, 127);
        int velocity = options.translateVelocity
                           ? clampInt(static_cast<int>(std::lround(note.velocity * 127.0)), 1, 127)
                           : 100;
        if (!drum) ensureBendRange(channel);
        // A SHARED CHANNEL'S PATCH IS CHANNEL STATE, and the tracks sharing it interleave in the player, so the
        // only safe reading is to state the patch at EVERY note of a shared channel. It is redundant on a real
        // channel, and it is what makes a shared part play its own instrument.
        if (!drum && variant != nullptr && shared) {
          addProgram(events, note.startTick, channel, variant->patch);
          channelPatch[channel] = variant->patch;
        }

        // A SLUR IS A PITCH MOVE ON THE NOTE THAT IS STILL SOUNDING, not a new attack: extend the open note and
        // bend to the new pitch. Falling outside the wheel's range is the one case that has to retrigger, and it
        // is counted rather than silently dropped.
        const bool canSlur = options.slursToPitchWheel && note.slurred && !drum && sounding.active &&
                             sounding.channel == channel && sounding.variant == note.variant &&
                             note.startTick <= sounding.endTick + 1;
        if (canSlur) {
          const double cents = (note.pitch - static_cast<double>(sounding.key)) * 100.0;
          if (std::fabs(cents) <= rangeSemitones * 100.0) {
            if (sounding.noteOffIndex < events.size()) {
              events[sounding.noteOffIndex].tick = std::max(events[sounding.noteOffIndex].tick,
                                                            note.startTick + hold);
            }
            const double units = bendUnits(cents, rangeSemitones);
            addBend(events, note.startTick, channel, units);
            channelBend[channel] = units;
            anchors.push_back(Anchor{note.startTick, cents});
            ++bendEmitted;
            sounding.endTick = note.startTick + hold;
            sounding.pitch = note.pitch;
            ++slursBaked;
            continue;
          }
          ++slursRetriggered;
        }

        addNote(events, note.startTick, channel, key, velocity, true);
        addNote(events, note.startTick + hold, channel, key, 0, false);
        const std::size_t noteOffIndex = events.size() - 1;
        // THE BEND IS RESTATED AT EVERY NOTE START. A slide or a baked vibrato leaves the wheel where it stopped,
        // and those events are written AFTER the notes (they sort into place later), so a "only when it changed"
        // decision made here cannot see them - measured on the TP pair, a note after a slide sounded the slide's
        // last pitch. One bend per note is cheap and makes every note's pitch self-contained.
        if (!drum) {
          const double cents = (note.pitch - static_cast<double>(key)) * 100.0;
          anchors.push_back(Anchor{note.startTick, cents});
          const double units = bendUnits(cents, rangeSemitones);
          addBend(events, note.startTick, channel, units);
          channelBend[channel] = units;
          ++bendEmitted;
        }
        sounding.active = true;
        sounding.key = key;
        sounding.endTick = note.startTick + hold;
        sounding.variant = note.variant;
        sounding.pitch = note.pitch;
        sounding.channel = channel;
        sounding.noteOffIndex = noteOffIndex;
      }
    }

    // THE PITCH LANE. Slides and (in wheel mode) the vibrato LFO are both "the sounding note's pitch is not its
    // key", so they share one reading and one state.
    const auto anchorCentsAt = [&anchors](std::int32_t tick) {
      double cents = 0.0;
      for (const Anchor& anchor : anchors) {
        if (anchor.tick > tick) break;
        cents = anchor.cents;
      }
      return cents;
    };

    struct SlideSpan {
      std::int32_t startTick = 0;
      std::int32_t endTick = 0;
      double startCents = 0.0;
      double endCents = 0.0;
      int key = 60;
      std::uint8_t channel = 0;
    };
    std::vector<SlideSpan> slides;

    if (options.bakePitchSlides && !hasDrum[t] && t < score.tracks.size()) {
      for (const hub::HubPitchSlide& slide : score.tracks[t].slides) {
        // The note the slide moves, and the key the wheel is relative to.
        int key = -1;
        const std::uint8_t channel = melodicCh;
        for (const HubExportNote& note : plan.notes[t]) {
          if (note.startTick > slide.tick) break;
          const HubExportVariant* variant = note.variant >= 0
                                                ? &plan.variants[static_cast<std::size_t>(note.variant)]
                                                : nullptr;
          if (variant == nullptr || variant->drum) continue;
          if (slide.tick < note.startTick + std::max<std::int32_t>(note.durationTicks, 1)) {
            key = clampInt(static_cast<int>(std::lround(note.pitch)), 0, 127);
          }
        }
        if (key < 0) continue;
        const double startCents = anchorCentsAt(slide.tick);
        double endCents = (slide.endPitch - static_cast<double>(key)) * 100.0;
        const double limit = rangeSemitones * 100.0;
        if (std::fabs(endCents) > limit) {
          endCents = clampValue(endCents, -limit, limit);
          ++slidesClamped;
        }
        const std::int32_t duration = std::max<std::int32_t>(slide.durationTicks, 1);
        SlideSpan span;
        span.startTick = slide.tick;
        span.endTick = slide.tick + duration;
        span.startCents = startCents;
        span.endCents = endCents;
        span.key = key;
        span.channel = channel;
        slides.push_back(span);
        ++slidesBaked;
      }
      std::stable_sort(slides.begin(), slides.end(),
                       [](const SlideSpan& a, const SlideSpan& b) { return a.startTick < b.startTick; });
      for (const SlideSpan& span : slides) {
        const int steps = clampInt((span.endTick - span.startTick) / 4, 4, 64);
        for (int step = 1; step <= steps; ++step) {
          const double fraction = static_cast<double>(step) / static_cast<double>(steps);
          const double cents = span.startCents + (span.endCents - span.startCents) * fraction;
          const std::int32_t tick = span.startTick + static_cast<std::int32_t>(
                                                         (static_cast<double>(span.endTick - span.startTick) *
                                                          fraction));
          addBend(events, tick, span.channel, bendUnits(cents, rangeSemitones));
          ++bendEmitted;
        }
        channelBend[span.channel] = bendUnits(span.endCents, rangeSemitones);
      }
    }

    // THE VIBRATO LANE.
    if (t < score.tracks.size() && !score.tracks[t].vibratos.empty() && hasMelodic[t]) {
      const std::vector<hub::HubVibrato>& lanes = score.tracks[t].vibratos;
      for (std::size_t i = 0; i < lanes.size(); ++i) {
        const hub::HubVibrato& lane = lanes[i];
        const std::int32_t laneEnd = i + 1 < lanes.size() ? lanes[i + 1].tick
                                                          : std::max(score.tracks[t].endTick,
                                                                     lane.tick + 1);
        if (options.vibrato == VibratoBake::Modulation) {
          // CC1 IS THE DEPTH. The delay is spent fading in: 0 at the lane's tick, the lane's own depth at the
          // end of it. A GM synth's modulation ceiling is about 50 cents, so a deeper lane saturates and is
          // counted by the plan's report rather than pretending to reach it.
          if (lane.depthCents <= 0.0) {
            addCc(events, lane.tick, melodicCh, kCcModulation, 0);
            continue;
          }
          const int target = clampInt(
              static_cast<int>(std::lround(127.0 * std::min(1.0, lane.depthCents / 50.0))), 0, 127);
          if (lane.delayTicks <= 1) {
            addCc(events, lane.tick, melodicCh, kCcModulation, target);
          } else {
            addCc(events, lane.tick, melodicCh, kCcModulation, 0);
            const int steps = clampInt(lane.delayTicks / 4, 3, 32);
            for (int step = 1; step <= steps; ++step) {
              const double fraction = static_cast<double>(step) / static_cast<double>(steps);
              addCc(events, lane.tick + static_cast<std::int32_t>(static_cast<double>(lane.delayTicks) * fraction),
                    melodicCh, kCcModulation,
                    static_cast<int>(std::lround(static_cast<double>(target) * fraction)));
            }
          }
          ++vibratoEvents;
          continue;
        }
        // PITCH-WHEEL MODE: the LFO itself, sampled. Depth is peak-to-peak, so the amplitude is half of it.
        if (lane.rateHz <= 0.0 || lane.depthCents <= 0.0 || laneEnd <= lane.tick) continue;
        const double secondsPerCycle = 1.0 / lane.rateHz;
        const double tickSeconds = secondsPerTick(score, lane.tick);
        const double samplesPerCycle = std::max(4, options.bendSamplesPerCycle);
        const double stepTicks = std::max(1.0, secondsPerCycle / samplesPerCycle / std::max(tickSeconds, 1e-6));
        const double amplitude = lane.depthCents / 2.0;  // cents
        std::int32_t tick = lane.tick;
        while (tick < laneEnd) {
          const double elapsed = static_cast<double>(tick - lane.tick) * tickSeconds;
          double fade = 1.0;
          if (lane.delayTicks > 0) {
            const double delaySeconds = static_cast<double>(lane.delayTicks) * tickSeconds;
            fade = delaySeconds > 0.0 ? clampValue(elapsed / delaySeconds, 0.0, 1.0) : 1.0;
          }
          const double wave = lfoWave(lane.shape, elapsed / secondsPerCycle) * amplitude * fade;
          const double units = bendUnits(anchorCentsAt(tick) + wave, rangeSemitones);
          addBend(events, tick, melodicCh, units);
          channelBend[melodicCh] = units;
          ++lfoBendEvents;
          tick += static_cast<std::int32_t>(std::max(1.0, std::round(stepTicks)));
        }
        ++vibratoEvents;
      }
    }

    // THE PAN LFO (HubPanLfo): the engine sounds this lane as a stereo swing; a MIDI target hears it as CC10
    // oscillation around the track's own pan. A General MIDI controller is the only portable destination, so the
    // lane's exact rate is sampled (`bendSamplesPerCycle` points per cycle, the same density as the pitch LFO).
    if (options.effectsToGmCc && t < score.tracks.size() && !score.tracks[t].panLfos.empty() && hasMelodic[t]) {
      const hub::HubTrack& lfoTrack = score.tracks[t];
      const auto panValueAt = [&lfoTrack](std::int32_t tick) {
        double pan = 0.0;
        for (const hub::HubControlPoint& point : lfoTrack.controls) {
          if (point.tick > tick) break;
          if (point.param == hub::HubLevelParam::Pan) pan = clampValue(point.value, -1.0, 1.0);
        }
        return 64.0 + pan * 63.0;
      };
      for (std::size_t i = 0; i < lfoTrack.panLfos.size(); ++i) {
        const hub::HubPanLfo& lane = lfoTrack.panLfos[i];
        const std::int32_t laneEnd =
            i + 1 < lfoTrack.panLfos.size() ? lfoTrack.panLfos[i + 1].tick
                                            : std::max(lfoTrack.endTick, lane.tick + 1);
        if (lane.rateHz <= 0.0 || lane.depth <= 0.0 || laneEnd <= lane.tick) continue;
        const double tickSeconds = secondsPerTick(score, lane.tick);
        const double stepTicks =
            std::max(1.0, (1.0 / lane.rateHz) / std::max(4, options.bendSamplesPerCycle) /
                              std::max(tickSeconds, 1e-6));
        const std::int32_t spanTicks = laneEnd - lane.tick;
        for (double offset = 0.0; offset < static_cast<double>(spanTicks); offset += stepTicks) {
          const std::int32_t tick = lane.tick + static_cast<std::int32_t>(offset);
          const double phase = offset * tickSeconds * lane.rateHz;
          const double value = panValueAt(tick) + lfoWave(lane.shape, phase) * lane.depth * 63.0;
          addCc(events, tick, melodicCh, kCcPan, static_cast<int>(std::lround(clampValue(value, 0.0, 127.0))));
          ++panLfoEvents;
        }
      }
    }

    // ---- level lanes ------------------------------------------------------------------------
    if (t < score.tracks.size()) {
      std::array<double, 4> current = {1.0, 1.0, 0.0, 0.0};  // volume, expression, pan, reverb
      for (const hub::HubControlPoint& point : score.tracks[t].controls) {
        const std::uint8_t channel = hasMelodic[t] ? melodicCh : static_cast<std::uint8_t>(kMidiDrumChannel);
        int cc = kCcVolume;
        bool useExpression = false;
        switch (point.param) {
          case hub::HubLevelParam::Volume:
            useExpression = options.volumeSlidesToExpression && point.fadeTicks > 0;
            cc = useExpression ? kCcExpression : kCcVolume;
            break;
          case hub::HubLevelParam::Expression:
            cc = kCcExpression;
            useExpression = true;
            break;
          case hub::HubLevelParam::Pan:
            cc = kCcPan;
            break;
          case hub::HubLevelParam::ReverbSend:
            if (!options.effectsToGmCc) continue;
            cc = kCcReverbSend;
            break;
        }
        std::size_t slot = 0;
        switch (point.param) {
          case hub::HubLevelParam::Volume: slot = 0; break;
          case hub::HubLevelParam::Expression: slot = 1; break;
          case hub::HubLevelParam::Pan: slot = 2; break;
          case hub::HubLevelParam::ReverbSend: slot = 3; break;
        }
        const auto toMidi = [&](hub::HubLevelParam param, double value) {
          if (param == hub::HubLevelParam::Pan) {
            return clampInt(static_cast<int>(std::lround(64.0 + clampValue(value, -1.0, 1.0) * 63.0)), 0, 127);
          }
          return clampInt(static_cast<int>(std::lround(clampValue(value, 0.0, 1.0) * 127.0)), 0, 127);
        };
        const int target = toMidi(point.param, point.value);
        if (point.fadeTicks > 1) {
          const int start = toMidi(point.param, current[slot]);
          const int steps = clampInt(point.fadeTicks / 4, 3, 32);
          for (int step = 1; step <= steps; ++step) {
            const double fraction = static_cast<double>(step) / static_cast<double>(steps);
            const int value = static_cast<int>(
                std::lround(static_cast<double>(start) + (static_cast<double>(target) - start) * fraction));
            addCc(events, point.tick + static_cast<std::int32_t>(
                                            static_cast<double>(point.fadeTicks) * fraction),
                  channel, cc, value);
            ++controlEvents;
          }
        } else {
          addCc(events, point.tick, channel, cc, target);
          ++controlEvents;
        }
        current[slot] = point.value;
      }
    }

    // LEAVE THE CHANNEL UNBENT. A slide or a vibrato can end on a non-neutral wheel value, and a file that ends
    // bent is a trap for anything that continues or loops playback (a DAW, a tempo-locked viewer). The reset is one
    // tick after the last event, so it can never cut a sounding note or a slide's tail.
    if (hasMelodic[t] && melodicCh != kMidiDrumChannel) {
      std::int32_t lastEventTick = 0;
      for (const MidiEvent& event : events) lastEventTick = std::max(lastEventTick, event.tick);
      if (lastEventTick > 0 && std::fabs(channelBend[melodicCh] - 8192.0) > 0.5) {
        addBend(events, lastEventTick + 1, melodicCh, 8192.0);
        ++bendEmitted;
      }
    }

    std::stable_sort(events.begin(), events.end(), [](const MidiEvent& a, const MidiEvent& b) {
      if (a.tick != b.tick) return a.tick < b.tick;
      return a.rank < b.rank;
    });
    std::vector<std::uint8_t> trackBytes;
    std::int32_t currentTick = 0;
    for (const MidiEvent& event : events) {
      const std::uint32_t delta =
          static_cast<std::uint32_t>(std::max<std::int32_t>(event.tick - currentTick, 0));
      writeVlq(trackBytes, delta);
      currentTick = std::max(currentTick, event.tick);
      if (event.meta) {
        trackBytes.push_back(0xFF);
        trackBytes.push_back(event.data1);
        writeVlq(trackBytes, static_cast<std::uint32_t>(event.metaPayload.size()));
        trackBytes.insert(trackBytes.end(), event.metaPayload.begin(), event.metaPayload.end());
        continue;
      }
      // Running status is a size optimisation with a real failure mode when a stream is spliced; the one place
      // it can go wrong here (a status change mid-stream) is impossible because every event carries its own
      // status, so the byte is always written.
      trackBytes.push_back(event.status);
      trackBytes.push_back(event.data1);
      const std::uint8_t type = event.status & 0xF0;
      if (type != 0xC0 && type != 0xD0) trackBytes.push_back(event.data2);
    }
    writeVlq(trackBytes, 0);
    trackBytes.insert(trackBytes.end(), {0xFF, 0x2F, 0x00});
    fileBytes.insert(fileBytes.end(), {'M', 'T', 'r', 'k'});
    writeU32BE(fileBytes, static_cast<std::uint32_t>(trackBytes.size()));
    fileBytes.insert(fileBytes.end(), trackBytes.begin(), trackBytes.end());
  }

  out.write(reinterpret_cast<const char*>(fileBytes.data()), static_cast<std::streamsize>(fileBytes.size()));
  if (!out.good()) {
    if (error != nullptr) *error = "Failed to write output file: " + path;
    return false;
  }
  if (report != nullptr) {
    report->push_back("hub MIDI: " + std::to_string(numTracks) + " track(s), " +
                      std::to_string(tpq) + " ticks/quarter, pitch-wheel range " +
                      std::to_string(static_cast<int>(std::lround(rangeSemitones))) + " semitone(s)");
    report->push_back("hub MIDI: " + std::to_string(bendEmitted) + " pitch-bend event(s), " +
                      std::to_string(lfoBendEvents) + " baked LFO bend(s), " +
                      std::to_string(vibratoEvents) + " vibrato lane(s), " + std::to_string(panLfoEvents) +
                      " pan-LFO controller event(s), " + std::to_string(controlEvents) +
                      " controller event(s)");
    if (slursBaked > 0 || slursRetriggered > 0) {
      report->push_back("hub MIDI: " + std::to_string(slursBaked) +
                        " slur(s) baked to the pitch wheel, " + std::to_string(slursRetriggered) +
                        " retriggered (the move leaves the wheel's range)");
    }
    if (slidesBaked > 0 || slidesClamped > 0) {
      report->push_back("hub MIDI: " + std::to_string(slidesBaked) + " pitch slide(s) baked, " +
                        std::to_string(slidesClamped) + " clamped by the wheel's range");
    }
    if (options.vibrato == VibratoBake::Modulation) {
      report->push_back(
          "hub MIDI: vibrato is CC1 (modulation) depth ramps; the SF2 carries the LFO rate in Hz, and a synth's "
          "own modulation ceiling limits depth beyond about 50 cents");
    } else {
      report->push_back("hub MIDI: vibrato is sampled into the pitch wheel (exact depth and shape)");
    }
  }
  return true;
}

}  // namespace akseq::exporter
