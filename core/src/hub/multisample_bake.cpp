#include "akseq/hub/multisample_bake.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace akseq::hub {
namespace {

[[nodiscard]] std::string toLowerAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (const char ch : s) {
    out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
  }
  return out;
}

[[nodiscard]] bool startsWithAny(std::string_view s,
                                 std::initializer_list<std::string_view> prefixes) {
  for (const std::string_view prefix : prefixes) {
    if (s.rfind(prefix, 0) == 0) return true;
  }
  return false;
}

[[nodiscard]] int parseTrailingProgramIndex(std::string_view id) {
  const std::size_t colon = id.rfind(':');
  if (colon != std::string_view::npos && colon + 1 < id.size()) {
    bool ok = true;
    int val = 0;
    for (std::size_t i = colon + 1; i < id.size(); ++i) {
      const char ch = id[i];
      if (ch < '0' || ch > '9') {
        ok = false;
        break;
      }
      val = val * 10 + (ch - '0');
    }
    if (ok && val >= 0 && val <= 127) return val;
  }
  return -1;
}

struct SubSampleVariant {
  std::string sampleId;
  std::int64_t pitchRatioMilli = 1000;
  double volume = 1.0;
  std::optional<double> pan;
  std::optional<int> reverb;
  int labelKey = 60;

  [[nodiscard]] bool operator<(const SubSampleVariant& o) const noexcept {
    if (sampleId != o.sampleId) return sampleId < o.sampleId;
    return pitchRatioMilli < o.pitchRatioMilli;
  }
  [[nodiscard]] bool operator==(const SubSampleVariant& o) const noexcept {
    return sampleId == o.sampleId && pitchRatioMilli == o.pitchRatioMilli;
  }
};

[[nodiscard]] bool isInstrumentMultiSample(const HubInstrument& inst) noexcept {
  if (inst.kind == HubInstrument::Kind::Drum || !inst.drumRecords.empty()) {
    return (inst.drumRecords.size() + inst.regions.size()) > 1;
  }
  if (inst.regions.size() <= 1) return false;
  const std::string& firstSample = inst.regions.front().sample;
  const std::int64_t firstRatio =
      static_cast<std::int64_t>(std::llround(inst.regions.front().pitchRatio * 1000.0));
  for (std::size_t i = 1; i < inst.regions.size(); ++i) {
    const std::int64_t ratio =
        static_cast<std::int64_t>(std::llround(inst.regions[i].pitchRatio * 1000.0));
    if (inst.regions[i].sample != firstSample || ratio != firstRatio) {
      return true;
    }
  }
  return false;
}

[[nodiscard]] std::optional<SubSampleVariant> resolveSubSampleForKey(const HubInstrument& inst,
                                                                     int key) {
  if (inst.kind == HubInstrument::Kind::Drum || !inst.drumRecords.empty()) {
    const HubDrumRecord* bestRec = nullptr;
    int bestDist = 10000;
    for (const HubDrumRecord& rec : inst.drumRecords) {
      if (rec.sample.empty()) continue;
      if (rec.key == key) {
        bestRec = &rec;
        break;
      }
      const int dist = std::abs(rec.key - key);
      if (dist < bestDist) {
        bestDist = dist;
        bestRec = &rec;
      }
    }
    if (bestRec != nullptr) {
      SubSampleVariant v;
      v.sampleId = bestRec->sample;
      v.pitchRatioMilli = 1000;
      v.volume = std::clamp(static_cast<double>(bestRec->volume) / 100.0, 0.0, 1.0);
      v.pan = bestRec->pan;
      v.reverb = bestRec->reverb;
      v.labelKey = bestRec->key;
      return v;
    }
  }

  const HubRegion* bestReg = nullptr;
  for (const HubRegion& reg : inst.regions) {
    if (reg.sample.empty()) continue;
    if (key >= reg.lowKey && key <= reg.highKey) {
      bestReg = &reg;
      break;
    }
  }
  if (bestReg == nullptr) {
    int bestDist = 10000;
    for (const HubRegion& reg : inst.regions) {
      if (reg.sample.empty()) continue;
      const int dist =
          key < reg.lowKey ? (reg.lowKey - key) : (key > reg.highKey ? (key - reg.highKey) : 0);
      if (dist < bestDist) {
        bestDist = dist;
        bestReg = &reg;
      }
    }
  }
  if (bestReg == nullptr) return std::nullopt;
  SubSampleVariant v;
  v.sampleId = bestReg->sample;
  v.pitchRatioMilli = static_cast<std::int64_t>(std::llround(
      (bestReg->pitchRatio > 0.0 ? bestReg->pitchRatio : 1.0) * 1000.0));
  v.volume = bestReg->volume;
  v.pan = bestReg->pan;
  v.reverb = bestReg->reverb;
  v.labelKey = std::clamp((bestReg->lowKey + bestReg->highKey) / 2, 0, 127);
  return v;
}

struct InstIdentity {
  int program = -1;
  std::string instrumentId;

  [[nodiscard]] bool operator<(const InstIdentity& o) const noexcept {
    if (program != o.program) return program < o.program;
    return instrumentId < o.instrumentId;
  }
  [[nodiscard]] bool operator==(const InstIdentity& o) const noexcept {
    return program == o.program && instrumentId == o.instrumentId;
  }
};

struct SplitSlot {
  int program = -1;
  std::string instrumentId;
};

}  // namespace

bool driverSupportsNativeMultisample(std::string_view targetDriverId) {
  const std::string lower = toLowerAscii(targetDriverId);
  if (lower.empty()) return false;
  if (lower == "ff4ds" || lower == "ds" || lower.ends_with("_ds") || lower.ends_with("-ds")) {
    return true;
  }
  if (startsWithAny(lower,
                    {"ff8", "ff9", "ffx", "n64", "z64", "usf", "oot", "gc", "wii", "jaudio", "nds",
                     "nitro", "2sf", "sf2", "it", "midi"})) {
    return true;
  }
  return false;
}

MultiSampleBakeResult bakeMultiSampleInstrumentsForTarget(const HubScore& input,
                                                            std::string_view targetDriverId) {
  MultiSampleBakeResult out;
  out.score = input;
  if (driverSupportsNativeMultisample(targetDriverId)) {
    out.applied = false;
    return out;
  }

  std::map<std::string, std::size_t> indexById;
  std::map<int, std::size_t> indexByProgram;
  for (std::size_t i = 0; i < input.instruments.size(); ++i) {
    const HubInstrument& inst = input.instruments[i];
    if (!inst.id.empty()) indexById[inst.id] = i;
    const int parsedProg = parseTrailingProgramIndex(inst.id);
    if (parsedProg >= 0) indexByProgram.try_emplace(parsedProg, i);
  }

  const auto findInstrumentIndex = [&](const InstIdentity& id) -> std::optional<std::size_t> {
    if (!id.instrumentId.empty()) {
      if (const auto it = indexById.find(id.instrumentId); it != indexById.end()) {
        return it->second;
      }
    }
    if (id.program >= 0) {
      if (const auto it = indexByProgram.find(id.program); it != indexByProgram.end()) {
        return it->second;
      }
    }
    return std::nullopt;
  };

  // Track which 0..127 program slots are occupied by existing assignments.
  std::array<bool, 128> occupied{};
  for (const auto& [prog, idx] : indexByProgram) {
    (void)idx;
    if (prog >= 0 && prog < 128) occupied[static_cast<std::size_t>(prog)] = true;
  }
  for (const HubTrack& track : input.tracks) {
    for (const HubProgramChange& pc : track.programs) {
      if (pc.program >= 0 && pc.program < 128) {
        occupied[static_cast<std::size_t>(pc.program)] = true;
      }
    }
  }

  // Gather per-instrument used SubSampleVariants across all notes.
  struct VariantStats {
    SubSampleVariant variant;
    std::size_t count = 0;
    std::size_t firstOrder = 0;
  };
  std::map<std::size_t, std::map<std::pair<std::string, std::int64_t>, VariantStats>> usedVariants;
  std::map<std::size_t, int> primaryProgramForInst;
  std::size_t seenOrder = 0;

  for (const HubTrack& track : input.tracks) {
    if (track.programs.empty()) continue;
    std::vector<HubProgramChange> pcs = track.programs;
    std::stable_sort(pcs.begin(), pcs.end(),
                     [](const HubProgramChange& a, const HubProgramChange& b) { return a.tick < b.tick; });
    std::vector<std::size_t> noteOrder(track.notes.size());
    for (std::size_t i = 0; i < track.notes.size(); ++i) noteOrder[i] = i;
    std::stable_sort(noteOrder.begin(), noteOrder.end(), [&](std::size_t a, std::size_t b) {
      return track.notes[a].startTick < track.notes[b].startTick;
    });

    std::size_t pcIdx = 0;
    for (const std::size_t ni : noteOrder) {
      const HubNote& note = track.notes[ni];
      while (pcIdx + 1 < pcs.size() && pcs[pcIdx + 1].tick <= note.startTick) {
        ++pcIdx;
      }
      const InstIdentity active{pcs[pcIdx].program, pcs[pcIdx].instrumentId};
      const std::optional<std::size_t> instIdx = findInstrumentIndex(active);
      if (!instIdx.has_value()) continue;
      if (pcs[pcIdx].program >= 0 && pcs[pcIdx].program < 128) {
        primaryProgramForInst.try_emplace(*instIdx, pcs[pcIdx].program);
      } else {
        const int parsed = parseTrailingProgramIndex(input.instruments[*instIdx].id);
        if (parsed >= 0) primaryProgramForInst.try_emplace(*instIdx, parsed);
      }
      const HubInstrument& inst = input.instruments[*instIdx];
      if (!isInstrumentMultiSample(inst)) continue;

      const int key = std::clamp(static_cast<int>(std::lround(note.pitch)), 0, 127);
      const std::optional<SubSampleVariant> variant = resolveSubSampleForKey(inst, key);
      if (!variant.has_value()) continue;
      const auto vKey = std::make_pair(variant->sampleId, variant->pitchRatioMilli);
      auto& mapForInst = usedVariants[*instIdx];
      auto [it, inserted] = mapForInst.try_emplace(vKey, VariantStats{*variant, 0, seenOrder++});
      ++it->second.count;
    }
  }

  // Allocate single-region split program slots for each multi-sample instrument with >= 2 variants.
  const auto allocateSlot = [&](int preferred) -> int {
    if (preferred >= 0 && preferred < 128 && !occupied[static_cast<std::size_t>(preferred)]) {
      occupied[static_cast<std::size_t>(preferred)] = true;
      return preferred;
    }
    const int start = preferred >= 0 ? preferred : 0;
    for (int offset = 0; offset < 128; ++offset) {
      const int cand = (start + offset) % 128;
      if (!occupied[static_cast<std::size_t>(cand)]) {
        occupied[static_cast<std::size_t>(cand)] = true;
        return cand;
      }
    }
    return -1;
  };

  std::map<std::size_t, std::map<std::pair<std::string, std::int64_t>, SplitSlot>> splitMap;

  for (const auto& [instIdx, variantsMap] : usedVariants) {
    if (variantsMap.size() <= 1) continue;
    const HubInstrument& origInst = input.instruments[instIdx];
    std::vector<VariantStats> ranked;
    ranked.reserve(variantsMap.size());
    for (const auto& [k, stats] : variantsMap) {
      (void)k;
      ranked.push_back(stats);
    }
    std::stable_sort(ranked.begin(), ranked.end(), [](const VariantStats& a, const VariantStats& b) {
      if (a.count != b.count) return a.count > b.count;
      return a.firstOrder < b.firstOrder;
    });

    int primarySlot = -1;
    if (const auto pit = primaryProgramForInst.find(instIdx); pit != primaryProgramForInst.end()) {
      primarySlot = pit->second;
    } else {
      primarySlot = allocateSlot(0);
    }

    // Update the primary HubInstrument entry to hold the top-used single region cleanly.
    const auto makeSingleRegion = [](const SubSampleVariant& v) -> HubRegion {
      HubRegion r;
      r.lowKey = 0;
      r.highKey = 127;
      r.sample = v.sampleId;
      r.volume = v.volume;
      r.pitchRatio = static_cast<double>(v.pitchRatioMilli) / 1000.0;
      r.pan = v.pan;
      r.reverb = v.reverb;
      return r;
    };

    HubInstrument& primaryInst = out.score.instruments[instIdx];
    primaryInst.kind = HubInstrument::Kind::Melodic;
    primaryInst.drumRecords.clear();
    primaryInst.regions = {makeSingleRegion(ranked[0].variant)};
    const SplitSlot primaryTarget{primarySlot, primaryInst.id};
    splitMap[instIdx][{ranked[0].variant.sampleId, ranked[0].variant.pitchRatioMilli}] = primaryTarget;

    ++out.splitInstruments;

    for (std::size_t rIdx = 1; rIdx < ranked.size(); ++rIdx) {
      const SubSampleVariant& v = ranked[rIdx].variant;
      const int extraSlot = allocateSlot(primarySlot >= 0 ? primarySlot + 1 : 0);
      if (extraSlot < 0) {
        ++out.overflowedSlots;
        splitMap[instIdx][{v.sampleId, v.pitchRatioMilli}] = primaryTarget;
        continue;
      }
      HubInstrument extra;
      extra.id = (origInst.id.empty() ? "split" : origInst.id) + ":slot:" + std::to_string(extraSlot);
      extra.name = (origInst.name.empty() ? "Instrument" : origInst.name) + " (key " +
                   std::to_string(v.labelKey) + ")";
      extra.kind = HubInstrument::Kind::Melodic;
      extra.gmBank = origInst.gmBank;
      extra.gmPatch = origInst.gmPatch;
      extra.regions = {makeSingleRegion(v)};
      out.score.instruments.push_back(extra);

      splitMap[instIdx][{v.sampleId, v.pitchRatioMilli}] = SplitSlot{extraSlot, extra.id};
      ++out.allocatedPrograms;
    }
  }

  if (splitMap.empty()) {
    out.applied = false;
    return out;
  }

  // Rewrite each track's program timeline with deduplicated switches at notes using split instruments.
  for (std::size_t trackIdx = 0; trackIdx < out.score.tracks.size(); ++trackIdx) {
    HubTrack& track = out.score.tracks[trackIdx];
    if (track.programs.empty()) continue;

    std::vector<HubProgramChange> origPcs = track.programs;
    std::stable_sort(origPcs.begin(), origPcs.end(),
                     [](const HubProgramChange& a, const HubProgramChange& b) { return a.tick < b.tick; });

    if (track.notes.empty()) continue;

    std::vector<std::size_t> noteOrder(track.notes.size());
    for (std::size_t i = 0; i < track.notes.size(); ++i) noteOrder[i] = i;
    std::stable_sort(noteOrder.begin(), noteOrder.end(), [&](std::size_t a, std::size_t b) {
      return track.notes[a].startTick < track.notes[b].startTick;
    });

    std::vector<HubProgramChange> rewritten;
    rewritten.reserve(origPcs.size() + 8);

    std::size_t pcCursor = 0;
    bool hasEmitted = false;
    int lastSlot = -1;
    std::string lastInstId;

    const auto emitIfChanged = [&](std::int32_t tick, int prog, const std::string& instId) {
      if (hasEmitted && prog == lastSlot && instId == lastInstId) return;
      if (!rewritten.empty() && rewritten.back().tick == tick) {
        rewritten.back().program = prog;
        rewritten.back().instrumentId = instId;
      } else {
        rewritten.push_back(HubProgramChange{tick, prog, instId});
      }
      hasEmitted = true;
      lastSlot = prog;
      lastInstId = instId;
    };

    for (const std::size_t ni : noteOrder) {
      const HubNote& note = track.notes[ni];
      while (pcCursor + 1 < origPcs.size() && origPcs[pcCursor + 1].tick <= note.startTick) {
        ++pcCursor;
        if (pcCursor + 1 < origPcs.size() && origPcs[pcCursor + 1].tick <= note.startTick) {
          const HubProgramChange& pc = origPcs[pcCursor];
          const std::optional<std::size_t> pcInst = findInstrumentIndex({pc.program, pc.instrumentId});
          if (!pcInst.has_value() || splitMap.find(*pcInst) == splitMap.end()) {
            emitIfChanged(pc.tick, pc.program, pc.instrumentId);
          }
        }
      }

      const HubProgramChange& activePc = origPcs[pcCursor];
      const std::optional<std::size_t> instIdx =
          findInstrumentIndex({activePc.program, activePc.instrumentId});
      if (!instIdx.has_value() || splitMap.find(*instIdx) == splitMap.end()) {
        emitIfChanged(std::min(activePc.tick, note.startTick), activePc.program, activePc.instrumentId);
        continue;
      }

      const HubInstrument& origInst = input.instruments[*instIdx];
      const int key = std::clamp(static_cast<int>(std::lround(note.pitch)), 0, 127);
      const std::optional<SubSampleVariant> variant = resolveSubSampleForKey(origInst, key);
      if (!variant.has_value()) {
        emitIfChanged(std::min(activePc.tick, note.startTick), activePc.program, activePc.instrumentId);
        continue;
      }
      const auto& instSplits = splitMap.at(*instIdx);
      const auto sit = instSplits.find({variant->sampleId, variant->pitchRatioMilli});
      if (sit == instSplits.end()) {
        emitIfChanged(std::min(activePc.tick, note.startTick), activePc.program, activePc.instrumentId);
        continue;
      }
      const std::int32_t emitTick = hasEmitted ? note.startTick : std::min(activePc.tick, note.startTick);
      emitIfChanged(emitTick, sit->second.program, sit->second.instrumentId);
    }

    if (rewritten.size() > origPcs.size()) {
      out.programChangesInserted += rewritten.size() - origPcs.size();
    }
    track.programs = std::move(rewritten);
  }

  out.applied = out.splitInstruments > 0;
  if (out.applied) {
    out.diagnostics.push_back(
        "multisample bake: split " + std::to_string(out.splitInstruments) +
        " multi-sample instrument(s) onto " + std::to_string(out.allocatedPrograms) +
        " extra single-sample slot(s) with " + std::to_string(out.programChangesInserted) +
        " program change(s) inserted for single-sample target '" + std::string(targetDriverId) + "'");
  }
  if (out.overflowedSlots > 0) {
    out.diagnostics.push_back(
        "multisample bake: " + std::to_string(out.overflowedSlots) +
        " split region(s) exceeded the 128-program bank ceiling and reused the primary slot");
  }
  return out;
}

}  // namespace akseq::hub
