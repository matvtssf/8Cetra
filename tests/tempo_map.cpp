// Akao Sequencer — the tempo map.
//
// 16 of the 90 FF7 songs change tempo mid-song, and the Player used to fix the rate from the first
// tempo event and then schedule every cue at an absolute frame computed from it. Every cue after the
// first change therefore landed at the wrong time, and the song drifted further out of time the
// longer it played.
//
// This is the gate for the replacement: a tick is no longer convertible to a frame by multiplying,
// and the four conversions that replaced it are easy to get subtly wrong. Writing this test was not
// ceremony - the first version of the map conflated BPM with seconds-per-tick inside its own
// validity check, rejected every tempo event, and made all 90 songs fall back to the 120 BPM
// default while still reporting a period. That looked like working code.
//
// Fixture-free: it builds a tiny synthetic sequence, so it runs on any machine.

#include "akseq/play/player.h"

#include <cmath>
#include <cstdio>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const char* what) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", what);
  }
}

void checkNear(double got, double want, double tolerance, const char* what) {
  ++g_checks;
  if (std::fabs(got - want) > tolerance) {
    ++g_failures;
    std::printf("  FAIL: %s (got %.6f, want %.6f)\n", what, got, want);
  }
}

constexpr std::int32_t kPpqn = 48;

// The period that produces a given BPM, the inverse of the conversion under test. Derived from the
// reference formula rather than hard-coded, so the test does not encode the same mistake twice.
std::uint16_t periodForBpm(double bpm) {
  constexpr double kFreqV1 = 0x43D1;
  constexpr double kClockPer8 = 33868800.0 / 8.0;
  // bpm = 60 / (ppqn * (65536 / period) * (freq / clock))
  const double perBeat = 60.0 / bpm;
  const double period = 65536.0 * kPpqn * (kFreqV1 / kClockPer8) / perBeat;
  return static_cast<std::uint16_t>(period + 0.5);
}

akseq::codec::akao::Event tempoEvent(std::int32_t tick, std::uint16_t period, std::uint32_t offset) {
  akseq::codec::akao::Event e;
  e.offset = offset;
  e.opcode = 0xE8;
  e.operandBytes = 2;
  e.raw[0] = static_cast<std::uint8_t>(period & 0xFF);
  e.raw[1] = static_cast<std::uint8_t>((period >> 8) & 0xFF);
  e.operand = period;
  e.category = akseq::codec::akao::Category::Tempo;
  e.mnemonic = "Tempo";
  e.tick = tick;
  return e;
}

akseq::codec::akao::Event noteEvent(std::int32_t tick, std::int32_t duration, std::uint32_t offset) {
  akseq::codec::akao::Event e;
  e.offset = offset;
  e.opcode = 0x0B;  // a note byte
  e.operandBytes = 0;
  e.category = akseq::codec::akao::Category::Note;
  e.mnemonic = "Note";
  e.tick = tick;
  e.duration = duration;
  e.deltaTime = duration;
  e.key = 60;
  return e;
}

}  // namespace

int main() {
  std::printf("tempo_map: multi-tempo scheduling\n");

  using akseq::codec::akao::Sequence;
  using akseq::codec::akao::Track;

  // Two tempos: 120 BPM to tick 480 (ten beats), then 60 BPM to tick 960.
  const double firstBpm = 120.0;
  const double secondBpm = 60.0;
  const std::int32_t switchTick = 480;
  const std::int32_t endTick = 960;

  Sequence seq;
  seq.ppqn = kPpqn;
  seq.length = 4096;
  seq.size = 4096 - 0x10;
  Track track;
  track.offset = 0x20;
  track.events.push_back(tempoEvent(0, periodForBpm(firstBpm), 0x20));
  track.events.push_back(noteEvent(0, 48, 0x23));
  track.events.push_back(tempoEvent(switchTick, periodForBpm(secondBpm), 0x24));
  track.events.push_back(noteEvent(switchTick, 48, 0x27));
  track.events.push_back(noteEvent(endTick, 48, 0x28));
  track.reachedEnd = true;
  seq.tracks.push_back(std::move(track));

  akseq::play::PlayerOptions options;
  options.defaultBpm = 120.0;
  options.sampleRate = 44100;
  akseq::play::Player player(seq, options);

  const auto& map = player.tempoMap();
  std::printf("[1] the map keeps every change, in tick order\n");
  check(map.size() == 2, "two tempo points");
  if (map.size() != 2) {
    std::printf("checks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
    return 1;
  }
  check(map[0].tick == 0, "the first point is at tick 0");
  check(map[1].tick == switchTick, "the second point is at the switch tick");
  checkNear(map[0].bpm, firstBpm, 0.5, "the first BPM is read from its period");
  checkNear(map[1].bpm, secondBpm, 0.5, "the second BPM is read from its period");

  std::printf("[2] time integrates the map instead of multiplying by one rate\n");
  // Expected values are derived from the BPMs the map actually holds, not from the nominal 120 and 60:
  // a period is a 16-bit integer, so `periodForBpm` quantises and 120 BPM comes back as 119.999. The
  // first version of this test compared against the nominal values and failed on arithmetic that was
  // correct - the test was wrong, not the map.
  const double bpm0 = map[0].bpm;
  const double bpm1 = map[1].bpm;
  const double secondsAtSwitch = switchTick / kPpqn * 60.0 / bpm0;
  // The song lasts until the last note ENDS, which is what maxTick means, so the end is 1008 and not
  // the last note's start at 960.
  const std::int32_t lastTick = endTick + 48;
  const double secondsAtEnd =
      secondsAtSwitch + (lastTick - switchTick) / kPpqn * 60.0 / bpm1;
  checkNear(player.secondsAtTick(switchTick), secondsAtSwitch, 1e-9,
            "the switch lands at the first segment's end");
  checkNear(player.secondsAtTick(endTick), secondsAtSwitch + (endTick - switchTick) / kPpqn * 60.0 / bpm1,
            1e-9, "the last note's start lands at the second segment's end");
  checkNear(player.totalSeconds(), secondsAtEnd, 1e-9,
            "the song's length is the integrated one, to the last note's end");
  // The whole point: one rate would put the end at 1008/48 * (60/bpm0) ~ 10.5 s, not ~16.
  const double singleRate = lastTick / kPpqn * 60.0 / bpm0;
  check(std::fabs(player.totalSeconds() - singleRate) > 1.0,
        "and differs from what the opening tempo alone would have produced");

  std::printf("[3] frames and ticks invert each other across the change\n");
  check(player.frameAtTick(0) == 0, "tick 0 is frame 0");
  checkNear(static_cast<double>(player.frameAtTick(switchTick)), secondsAtSwitch * 44100.0, 2.0,
            "the switch tick converts to its frame");
  for (const std::int32_t tick : {0, 1, 240, 479, 480, 481, 600, 960}) {
    const auto frame = player.frameAtTick(tick);
    const std::int32_t back = player.tickAtFrame(frame);
    ++g_checks;
    if (std::abs(back - tick) > 1) {
      ++g_failures;
      std::printf("  FAIL: tick %d -> frame %llu -> tick %d\n", tick,
                  static_cast<unsigned long long>(frame), back);
    }
  }

  std::printf("[4] the tempo in force is reported per position\n");
  checkNear(player.bpmAtTick(0), firstBpm, 0.5, "the tempo at the start");
  checkNear(player.bpmAtTick(switchTick - 1), firstBpm, 0.5, "the tempo just before the change");
  checkNear(player.bpmAtTick(switchTick), secondBpm, 0.5, "the tempo at the change");
  checkNear(player.bpmAtTick(endTick), secondBpm, 0.5, "the tempo after the change");
  // effectiveBpm() is the opening tempo, which is what a header wants.
  checkNear(player.effectiveBpm(), firstBpm, 0.5, "effectiveBpm reports the opening tempo");

  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
