#pragma once

#include <cstdint>
#include <map>
#include <vector>

namespace akseq::codec::genesis {

// Shared loop capture for the original Sonic-family drivers.
//
// Each driver hands over, once per driver frame, the music tracks' sequence
// data pointers (plus a playing flag per track).  When that whole vector
// equals an earlier one, every track is at the same place in its track data
// again: the song has completed a cycle.  The earlier frame is the loop start
// (after any intro) and the current frame the loop end.  If all music tracks
// stop instead, the music was a non-looping jingle and its end is recorded.
struct DriverLoopResult {
  bool stop = false;
  bool looped = false;
  bool ended = false;
  std::uint64_t loopStartSample = 0;
  std::uint64_t loopEndSample = 0;
  std::uint64_t endedSample = 0;
};

class DriverLoopTracker {
 public:
  DriverLoopTracker(bool enabled, std::uint64_t minLoopSamples)
      : enabled_(enabled), minLoopSamples_(minLoopSamples) {}

  [[nodiscard]] bool enabled() const noexcept { return enabled_; }

  DriverLoopResult observe(const std::vector<std::uint32_t>& state,
                           std::uint64_t sampleEnd, bool anyPlaying) {
    DriverLoopResult result;
    if (!enabled_) return result;
    if (anyPlaying) {
      started_ = true;
      const auto found = firstSeen_.find(state);
      if (found == firstSeen_.end()) {
        firstSeen_.emplace(state, sampleEnd);
      } else if (sampleEnd >= found->second + minLoopSamples_) {
        result.stop = true;
        result.looped = true;
        result.loopStartSample = found->second;
        result.loopEndSample = sampleEnd;
        return result;
      }
    } else if (started_) {
      result.stop = true;
      result.ended = true;
      result.endedSample = sampleEnd;
      return result;
    }
    return result;
  }

 private:
  bool enabled_ = false;
  std::uint64_t minLoopSamples_ = 0;
  bool started_ = false;
  std::map<std::vector<std::uint32_t>, std::uint64_t> firstSeen_;
};

}  // namespace akseq::codec::genesis
