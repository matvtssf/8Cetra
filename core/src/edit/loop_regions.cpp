#include "akseq/edit/loop_regions.h"

#include <algorithm>
#include <cstddef>

namespace akseq::edit {

using akseq::codec::akao::Event;

std::vector<LoopRegion> loopRegions(const Sequence& sequence) {
  std::vector<LoopRegion> regions;
  for (std::size_t t = 0; t < sequence.tracks.size(); ++t) {
    const auto& events = sequence.tracks[t].events;
    // A stack of open LoopStarts. The reference uses four layers; more than four open at once is not
    // something the driver can do, so anything deeper is dropped rather than shown as a region that
    // playback would not honour.
    struct Open {
      std::size_t index = 0;
      std::int32_t tick = 0;
      int depth = 0;
    };
    std::vector<Open> open;
    for (std::size_t i = 0; i < events.size(); ++i) {
      const Event& e = events[i];
      if (e.opcode == 0xC8) {
        if (open.size() < 4) {
          open.push_back(Open{i, e.tick, static_cast<int>(open.size())});
        }
        continue;
      }
      if (e.opcode != 0xC9) continue;
      if (open.empty()) continue;  // a LoopUntil with no LoopStart: nothing to close
      const Open frame = open.back();
      open.pop_back();
      LoopRegion region;
      region.track = static_cast<std::uint8_t>(t);
      region.startTick = frame.tick;
      region.endTick = e.tick;
      region.count = e.operand == 0 ? 256 : static_cast<int>(e.operand);
      region.depth = frame.depth;
      regions.push_back(region);
    }
  }
  // Order by track and then position, so a caller drawing rows sees each row's regions in time order
  // without sorting again.
  std::stable_sort(regions.begin(), regions.end(), [](const LoopRegion& a, const LoopRegion& b) {
    if (a.track != b.track) return a.track < b.track;
    return a.startTick < b.startTick;
  });
  return regions;
}

bool setLoopCount(Sequence& sequence, const LoopRegion& region, int count) {
  if (region.track >= sequence.tracks.size()) return false;
  // A count of 0 would be "do not play this at all", which is not what a loop count says. 256 is the
  // format's ceiling, reached by writing 0.
  if (count < 1 || count > 256) return false;
  auto& events = sequence.tracks[region.track].events;
  // Walk the same stack the reader does, so the pair found is the pair that was reported. Matching on
  // the region's own start and end ticks as well rejects a stale region whose events have since moved,
  // rather than rewriting whichever pair happens to sit where it used to.
  std::vector<std::size_t> open;
  for (std::size_t i = 0; i < events.size(); ++i) {
    if (events[i].opcode == 0xC8) {
      if (open.size() < 4) open.push_back(i);
      continue;
    }
    if (events[i].opcode != 0xC9) continue;
    if (open.empty()) continue;
    const std::size_t startIndex = open.back();
    open.pop_back();
    if (events[startIndex].tick != region.startTick || events[i].tick != region.endTick) continue;
    // 256 does not fit in the operand, so the format writes it as 0 and reads 0 back as 256. Writing
    // the low byte of 256 would also give 0, which is why the rule is stated rather than left to fall
    // out of a cast.
    const int raw = count == 256 ? 0 : count;
    events[i].operand = raw;
    events[i].raw[0] = static_cast<std::uint8_t>(raw);
    // `operandBytes` stays 1: the byte count does not change, only its value.
    return true;
  }
  return false;
}

}  // namespace akseq::edit
