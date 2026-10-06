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

}  // namespace akseq::edit
