// Akao Sequencer — pause and resume: the position and the RATE, on the real Player.
//
// THE USER'S REPORT: "when you pause and play a song the resuming of the song is too fast".
//
// The app pauses by `releaseAllVoices(kRingOutSeconds)` (a 3 s reverb ring-out, which keeps RENDERING
// and therefore advances the player), remembering `pauseTick`, and resumes by `seekToTick(pauseTick)`
// (app/main.cpp, togglePlay). So the sequence of calls this file drives is exactly the app's:
//
//   render to the pause point -> releaseAllVoices(3.0) -> render 3 s -> seekToTick(pauseTick) -> render
//
// WHAT IT ASSERTS, each one a number rather than a direction:
//   * the ring-out really does advance the position by its whole length, so the seek is load-bearing;
//   * the seek lands on the pause frame EXACTLY, not on the ring-out's drift;
//   * the position advances by exactly the frames asked for - the rate is one output frame per frame;
//   * the timeline (tickAtFrame) after the resume matches an uninterrupted render of the same song;
//   * THE AUDIO IS THE SAME MUSIC AT THE SAME RATE: the pitch track of the resumed span is compared
//     against the control's, and scanned over rate factors. A resume that played 1.09x fast - the
//     figure wasapi_output.cpp records for the converted endpoint path - matches best at 1.09, and the
//     test says so. The scan is the metric's own falsification: if 1.00 did not win, this file fails.
//
// WHAT IT DOES NOT CATCH, and this is the important limit. It renders OFFLINE at 44100 Hz into a
// buffer, so the frames it measures are the frames core/play produced; it cannot see what the audio
// DEVICE does with them. If the resumed audio is consumed at the wrong rate (44.1 kHz content clocked
// out as 48 kHz, or a stream restarted in another format), every check here still passes.
// `app/audio/wasapi_output.cpp` is the only place that can change the rate, and that file contains TWO
// CONTRADICTORY COMMENTS IN ONE FUNCTION - one saying the AUTOCONVERTPCM path plays 8.9% fast and is
// NOT yet fixed, the one below it saying that passing our own format to Initialize makes the converter
// engage and keeps pitch and tempo correct. Only a wall-clock measurement against a real endpoint can
// settle which is current, and that is not a core/play test.
//
// Fixture-free: a hand-built 24-note sequence, one note per second at 120 BPM / ppqn 48 (96 ticks),
// with the key changing every note so the pitch track steps once a second.

#include "akseq/play/player.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace {

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::Track;

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", what.c_str());
  }
}

constexpr int kSampleRate = 44100;
constexpr int kPpqn = 48;
constexpr int kBpm = 120;
constexpr int kTicksPerNote = 96;                                // 1.0 s at 120 BPM / ppqn 48
constexpr std::size_t kNoteFrames = 44100;                       // the same second, in frames
constexpr std::size_t kWin = 4096;                               // 93 ms: ~1.5% pitch quantisation

Sequence notePerSecondSequence(int notes) {
  Sequence seq;
  seq.ppqn = kPpqn;
  seq.length = 8192;
  seq.size = 8192 - 0x10;
  Track track;
  track.offset = 0x20;
  std::uint32_t offset = 0x20;
  constexpr int keys[] = {72, 74, 76, 77, 79, 81, 83, 84, 72, 74, 76, 77,
                          79, 81, 83, 84, 72, 74, 76, 77, 79, 81, 83, 84};
  for (int i = 0; i < notes; ++i) {
    Event e;
    e.offset = offset++;
    e.opcode = 0x0B;
    e.operandBytes = 0;
    e.category = Category::Note;
    e.mnemonic = "Note";
    e.tick = i * kTicksPerNote;
    e.duration = kTicksPerNote;
    e.deltaTime = kTicksPerNote;
    e.key = keys[i % 24];
    track.events.push_back(e);
  }
  track.reachedEnd = true;
  seq.tracks.push_back(std::move(track));
  return seq;
}

akseq::play::PlayerOptions options() {
  akseq::play::PlayerOptions o;
  o.sampleRate = kSampleRate;
  o.playbackSeconds = 0.0;
  o.fadeSeconds = 0.0;
  o.loop = false;
  return o;
}

void renderInto(akseq::play::Player& player, std::vector<std::int16_t>& pcm) {
  player.render(pcm.data(), pcm.size() / 2);
}

// Zero crossings per window: a pitch estimate good enough to compare one render against another, which
// is all this file needs. It is NOT an absolute pitch estimator.
double zeroCrossHz(const std::vector<std::int16_t>& pcm, std::size_t from, std::size_t to) {
  int crossings = 0;
  for (std::size_t i = from + 1; i < to; ++i) {
    const std::int16_t previous = pcm[(i - 1) * 2];
    const std::int16_t current = pcm[i * 2];
    if ((current < 0 && previous >= 0) || (current >= 0 && previous < 0)) ++crossings;
  }
  const double seconds = static_cast<double>(to - from) / static_cast<double>(kSampleRate);
  return seconds > 0.0 ? (static_cast<double>(crossings) / 2.0) / seconds : 0.0;
}

std::vector<double> pitchSeries(const std::vector<std::int16_t>& pcm, std::size_t frames) {
  const std::size_t hop = 512;
  std::vector<double> out;
  for (std::size_t i = 0; i + kWin <= frames; i += hop) out.push_back(zeroCrossHz(pcm, i, i + kWin));
  return out;
}

// The median relative pitch error between the resumed span and the control, when the resumed span is
// read as if the song advanced at `rate` times the control's rate. 1.0 is "no rate error".
double alignmentError(const std::vector<double>& control, const std::vector<double>& resumed,
                      std::size_t controlOffsetWindows, double rate, std::size_t skipWindows) {
  std::vector<double> errors;
  for (std::size_t k = skipWindows; k < resumed.size(); ++k) {
    const double j = static_cast<double>(controlOffsetWindows) + static_cast<double>(k) * rate;
    const std::size_t j0 = static_cast<std::size_t>(j);
    if (j0 + 1 >= control.size()) break;
    const double frac = j - static_cast<double>(j0);
    const double want = control[j0] * (1.0 - frac) + control[j0 + 1] * frac;
    if (want <= 0.0 || resumed[k] <= 0.0) continue;
    errors.push_back(std::fabs(resumed[k] - want) / want);
  }
  if (errors.empty()) return 1.0;
  std::sort(errors.begin(), errors.end());
  return errors[errors.size() / 2];
}

}  // namespace

int main() {
  std::printf("pause_resume: the ring-out advances, the seek restores, and the rate is 1:1\n");

  const std::size_t pauseFrames = 5 * kSampleRate;   // pause at 5.0 s
  const std::size_t tailFrames = 3 * kSampleRate;    // the app's kRingOutSeconds
  const std::size_t resumeFrames = 7 * kSampleRate;  // 5.0 .. 12.0 s after the resume

  // --- the CONTROL: 12 s, uninterrupted ---------------------------------------------------------
  std::vector<std::int16_t> control(12 * static_cast<std::size_t>(kSampleRate) * 2, 0);
  {
    akseq::play::Player player(notePerSecondSequence(24), options());
    renderInto(player, control);
  }
  const std::vector<double> controlPitch = pitchSeries(control, control.size() / 2);
  std::printf("    control: %zu pitch windows over 12.00 s\n", controlPitch.size());

  // --- the PAUSED player, through the app's own sequence of calls --------------------------------
  akseq::play::Player paused(notePerSecondSequence(24), options());
  std::vector<std::int16_t> before(pauseFrames * 2, 0);
  renderInto(paused, before);
  const std::int32_t pauseTick = paused.tickAtFrame(paused.positionFrames());
  const std::uint64_t pauseFrame = paused.positionFrames();
  std::printf("    pause at tick %d, frame %llu (%.3f s)\n", pauseTick,
              static_cast<unsigned long long>(pauseFrame),
              static_cast<double>(pauseFrame) / kSampleRate);
  check(pauseFrame == pauseFrames && pauseTick == 5 * kTicksPerNote,
        "the player is where the app thinks it is at the pause");

  paused.releaseAllVoices(static_cast<double>(tailFrames) / kSampleRate);
  std::vector<std::int16_t> tail(tailFrames * 2, 0);
  renderInto(paused, tail);
  const std::uint64_t afterRingOut = paused.positionFrames();
  std::printf("    after the 3 s ring-out: frame %llu (%.3f s) - the render ADVANCED by %.3f s\n",
              static_cast<unsigned long long>(afterRingOut),
              static_cast<double>(afterRingOut) / kSampleRate,
              static_cast<double>(afterRingOut - pauseFrame) / kSampleRate);
  check(afterRingOut == pauseFrame + tailFrames,
        "the ring-out advances the position by its whole length, so the seek is load-bearing");

  // THE RESUME, exactly as app/main.cpp does it. seekToTick is a REQUEST - it takes effect at the top
  // of the next render - so one frame is rendered to make it land.
  paused.seekToTick(pauseTick);
  {
    std::int16_t one[2] = {0, 0};
    paused.render(one, 1);
  }
  const std::uint64_t afterSeek = paused.positionFrames();
  std::printf("    after the seek + one frame: frame %llu (want %llu)\n",
              static_cast<unsigned long long>(afterSeek),
              static_cast<unsigned long long>(pauseFrame + 1));
  check(afterSeek == pauseFrame + 1,
        "the seek lands on the pause frame EXACTLY, not on the ring-out's drift");

  std::vector<std::int16_t> resumed((resumeFrames - 1) * 2, 0);
  renderInto(paused, resumed);
  const std::uint64_t afterResume = paused.positionFrames();
  check(afterResume == pauseFrame + resumeFrames,
        "after the resume the position advances by the frames asked for - the rate is 1:1");

  // RATE, as the timeline: the tick reached after the resumed span must be the control's tick at the
  // same frame. A core that re-mapped the timeline on resume would disagree here.
  const std::int32_t pausedTick = paused.tickAtFrame(afterResume);
  akseq::play::Player controlPlayer(notePerSecondSequence(24), options());
  std::vector<std::int16_t> throwaway(static_cast<std::size_t>(afterResume) * 2, 0);
  renderInto(controlPlayer, throwaway);
  const std::int32_t controlTick = controlPlayer.tickAtFrame(controlPlayer.positionFrames());
  std::printf("    at frame %llu: paused player is at tick %d, control at tick %d\n",
              static_cast<unsigned long long>(afterResume), pausedTick, controlTick);
  check(pausedTick == controlTick, "the resumed player's timeline matches an uninterrupted render");

  // RATE, as the AUDIO. The resumed span starts at pauseFrame + 1 and is compared with the control
  // from the same place. The first second is skipped: that is where the PAUSED notes' reverb tail is
  // still decaying over the resumed audio, which is the ring-out working rather than a rate error.
  const std::vector<double> resumedPitch = pitchSeries(resumed, resumed.size() / 2);
  const std::size_t offsetWindows = (pauseFrames + 1) / 512;
  const std::size_t skip = kNoteFrames / 512;
  std::printf("    rate scan (median pitch error against the control):\n");
  double bestRate = 0.0;
  double bestError = 1e30;
  for (const double rate : {0.95, 0.98, 1.00, 1.02, 1.05, 1.09}) {
    const double err = alignmentError(controlPitch, resumedPitch, offsetWindows, rate, skip);
    std::printf("      rate %.2f -> %.4f median relative error\n", rate, err);
    if (err < bestError) {
      bestError = err;
      bestRate = rate;
    }
  }
  std::printf("    best rate %.2f at error %.4f\n", bestRate, bestError);
  check(std::fabs(bestRate - 1.0) < 1e-9,
        "the resumed audio matches the control at rate 1.00, not at a faster or slower factor");
  check(bestError < 0.03, "and it matches closely");
  // THE METRIC'S OWN FALSIFICATION: if a 9% fast resume were indistinguishable here, the check above
  // would be worthless. The scan must prefer 1.00 BY A MARGIN over the fast factors it also tried.
  check(alignmentError(controlPitch, resumedPitch, offsetWindows, 1.09, skip) > bestError * 1.5,
        "the scan can tell a 9% fast resume apart - the metric is not blind to the reported symptom");

  // RECORDED, not asserted: the ring-out permanently extends the song's end (releaseAllVoices'
  // `totalFrames_ = elapsedFrames_ + extra`), and nothing restores it on a seek. Printed so the next
  // reader can see the size of it rather than take it on trust.
  {
    akseq::play::Player nearEnd(notePerSecondSequence(24), options());
    const std::uint64_t declared = nearEnd.totalFrames();
    std::vector<std::int16_t> pre(23 * static_cast<std::size_t>(kSampleRate) * 2, 0);
    renderInto(nearEnd, pre);
    nearEnd.releaseAllVoices(3.0);
    std::vector<std::int16_t> post(3 * static_cast<std::size_t>(kSampleRate) * 2, 0);
    renderInto(nearEnd, post);
    nearEnd.seekToTick(0);
    std::vector<std::int16_t> after(static_cast<std::size_t>(kSampleRate) * 2, 0);
    renderInto(nearEnd, after);
    std::printf("    totalFrames(): declared %.3f s, %.3f s after a ring-out and a seek back to 0\n",
                static_cast<double>(declared) / kSampleRate,
                static_cast<double>(nearEnd.totalFrames()) / kSampleRate);
  }

  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
