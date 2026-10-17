// Akao Sequencer — one render() call spanning a counted loop's end (audit CORE-05).
//
// `renderPcm` renders a whole song in ONE call. The old loop-wrap test used `framesRendered_ + done`
// but subtracted the loop length from `framesRendered_` alone, which is still 0 during the call: the
// subtraction underflowed uint64, `resetToLoopStart` re-seated the cursor at the loop start while `done`
// still carried the whole buffer, and the next iteration wrapped again — the call never returned.
//
// This test renders a synthetic counted-loop song in one call. It HANGS on the old code (the ctest
// TIMEOUT on this target turns that into a failure); the fixed code returns a full buffer, keeps the
// overshoot, and contains audio after the wrap. It also checks the one-shot result is deterministic.

#include "akseq/edit/song_edit.h"
#include "akseq/play/player.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::Track;

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", what.c_str());
  }
}

Sequence oneTrack() {
  Sequence seq;
  seq.ppqn = 48;
  seq.length = 4096;
  seq.size = 4096 - 0x10;
  Track track;
  track.offset = 0x20;
  seq.tracks.push_back(std::move(track));
  return seq;
}

Event note(std::uint32_t offset, std::int32_t tick, int key, int delta) {
  const auto table = akseq::edit::deltaTimeTable();
  int index = 0;
  int bestError = 1 << 30;
  for (std::size_t i = 0; i < table.size(); ++i) {
    const int error = std::abs(static_cast<int>(table[i]) - delta);
    if (error < bestError) {
      bestError = error;
      index = static_cast<int>(i);
    }
  }
  Event e;
  e.offset = offset;
  e.opcode = static_cast<std::uint8_t>(((key % 12) * 11) + index);
  e.category = Category::Note;
  e.key = key;
  e.tick = tick;
  e.deltaTime = static_cast<int>(table[static_cast<std::size_t>(index)]);
  e.duration = std::max(1, e.deltaTime - 2);
  e.mnemonic = "Note";
  return e;
}

Event marker(std::uint8_t opcode, std::int32_t tick, std::uint32_t offset, int operand = 0) {
  Event e;
  e.offset = offset;
  e.opcode = opcode;
  e.operandBytes = opcode == 0xC9 ? 1 : 0;
  e.category = Category::Loop;
  e.tick = tick;
  e.operand = operand;
  e.raw[0] = static_cast<std::uint8_t>(operand);
  e.mnemonic = opcode == 0xC8 ? "LoopStart" : "LoopUntil";
  return e;
}

// Two notes in a LoopUntil(3) body plus one tail note: a 334-tick song with a real counted loop, the
// same fixture tests/timeline_expand.cpp uses. The loop byte offsets are the decoded ones the Player
// resolves to ticks.
Sequence loopedSong() {
  Sequence seq = oneTrack();
  auto& events = seq.tracks[0].events;
  events.push_back(marker(0xC8, 0, 0x20));
  events.push_back(note(0x21, 0, 60, 48));
  events.push_back(note(0x22, 48, 64, 48));
  events.push_back(marker(0xC9, 96, 0x23, 3));
  events.push_back(note(0x24, 96, 67, 48));
  seq.tracks[0].loops = true;
  seq.tracks[0].loopPoint = 0x20;
  seq.tracks[0].loopEnd = 0x23;
  seq.tracks[0].endTick = 334;
  return seq;
}

}  // namespace

int main() {
  using akseq::play::Player;
  using akseq::play::PlayerOptions;
  using akseq::play::renderPcm;

  std::printf("loop_render: one render() call spans the counted-loop end (CORE-05)\n");

  const Sequence seq = loopedSong();
  PlayerOptions options;  // loop = true, 44100 Hz by default
  constexpr double kMaxSeconds = 3.0;

  // Player::totalSeconds() is what renderPcm uses to size the buffer.
  Player probe(seq, options);
  const double seconds = std::min(probe.totalSeconds(), kMaxSeconds);
  const std::size_t frames =
      static_cast<std::size_t>(seconds * static_cast<double>(options.sampleRate)) +
      static_cast<std::size_t>(options.sampleRate) / 10;

  // THE ONE-SHOT RENDER. On the old code this call never returns (the wrap re-fires for ever).
  const std::vector<std::int16_t> pcm = renderPcm(seq, options, kMaxSeconds);
  check(pcm.size() == frames * 2, "the one-shot render returns the buffer renderPcm sized");
  check(frames > 0, "the fixture has a non-zero duration");

  // Audio after the wrap: the tail of the buffer is rendered from the loop start with the overshoot
  // kept, so it must not be silence.
  bool tailHasAudio = false;
  const std::size_t tailBegin = pcm.size() / 2 - std::min<std::size_t>(pcm.size() / 2, 4096);
  for (std::size_t i = tailBegin; i < pcm.size(); ++i) {
    if (pcm[i] != 0) {
      tailHasAudio = true;
      break;
    }
  }
  check(tailHasAudio, "the buffer still contains audio after the loop wrap (overshoot is kept)");

  // Deterministic: the same one-shot render twice must agree sample for sample.
  const std::vector<std::int16_t> again = renderPcm(seq, options, kMaxSeconds);
  check(again == pcm, "the one-shot render is deterministic across two calls");

  std::printf("loop_render: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
