// Akao Sequencer — the reverb BYPASS inside ONE render() call.
//
// The header's reverb button calls Player::setReverbBypassed. That flag used to be read ONCE per
// render() call, at the top, so any 0xC2 the music itself applies inside the same call turned the
// reverb back on: the bypass won at a chunk boundary and did NOTHING inside a call.
//
// MEASURED BY THE AUDIT, on one sequence: with the device's own 512-frame chunking, wet vs dry
// differed in 174142 of 176400 samples and wet+bypassed vs dry differed in 0 - correct. With ONE
// render() call, wet vs bypassed differed in 0 samples: the bypass was invisible. The old comment
// claimed it "takes effect at once instead of at the next 0xC2", which was true only when the caller
// happened to render in chunks.
//
// WHAT THIS TEST DOES AND DOES NOT CATCH:
//   * It catches the once-per-call read: with the bypass set, ONE render() call must produce exactly
//     what a sequence that never turns the reverb on produces. Reverting the fix makes check [3] fail
//     with a count in the hundreds of thousands of samples.
//   * It renders BOTH ways - one call and in 512-frame chunks - because the audit's first probe used a
//     single call and reported "the bypass does nothing" about the WRONG build. The chunked run was the
//     correct measurement all along; keeping both in one file is what stops that being re-derived.
//   * It does NOT catch a bypass that fails to take effect MID-call from the UI thread: the flag is set
//     before the render starts here. A press DURING a render lands on the next chunk, which is the
//     documented design (the atomic is re-read per chunk) and not what this file measures.
//
// Fixture-free: a hand-built sequence that turns its own 0xC2 and 0xEA on at tick 0.

#include "akseq/play/player.h"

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

Event control(std::uint32_t offset, std::uint8_t opcode, int operands, std::int32_t tick, int a) {
  Event e;
  e.offset = offset;
  e.opcode = opcode;
  e.operandBytes = static_cast<std::uint8_t>(operands);
  e.category = Category::Control;
  e.mnemonic = "Control";
  e.tick = tick;
  e.raw[0] = static_cast<std::uint8_t>(a);
  return e;
}

// `withReverbOn` is the only difference between the wet and dry sequences: the same notes, the same
// depth, and the same preset. The reverb preset comes from the header's `reverbType`, so that is fixed
// too - 3 is Studio Large across the FF7 set.
Sequence reverbSequence(bool withReverbOn) {
  Sequence seq;
  seq.ppqn = 48;
  seq.length = 8192;
  seq.size = 8192 - 0x10;
  seq.reverbType = 3;
  Track track;
  track.offset = 0x20;
  std::uint32_t offset = 0x20;
  if (withReverbOn) track.events.push_back(control(offset++, 0xC2, 0, 0, 0));   // ReverbOn
  track.events.push_back(control(offset++, 0xEA, 1, 0, 0x40));                   // ReverbDepth
  for (int i = 0; i < 8; ++i) {
    Event e;
    e.offset = offset++;
    e.opcode = 0x0B;
    e.operandBytes = 0;
    e.category = Category::Note;
    e.mnemonic = "Note";
    e.tick = i * 48;
    e.duration = 48;
    e.deltaTime = 48;
    e.key = 60 + i;
    track.events.push_back(e);
  }
  track.reachedEnd = true;
  seq.tracks.push_back(std::move(track));
  return seq;
}

// `chunkFrames` == 0 renders the whole span in ONE call, which is the shape that exposed the bug;
// anything else renders in chunks of that size, which is the shape the device actually uses.
std::vector<std::int16_t> renderWith(const Sequence& seq, bool bypassed, std::size_t frames,
                                     std::size_t chunkFrames) {
  akseq::play::PlayerOptions options;
  options.playbackSeconds = 0.0;
  options.fadeSeconds = 0.0;
  akseq::play::Player player(seq, options);
  player.setReverbBypassed(bypassed);
  std::vector<std::int16_t> pcm(frames * 2, 0);
  if (chunkFrames == 0) {
    player.render(pcm.data(), frames);
  } else {
    for (std::size_t done = 0; done < frames; done += chunkFrames) {
      const std::size_t n = std::min(chunkFrames, frames - done);
      player.render(pcm.data() + done * 2, n);
    }
  }
  return pcm;
}

std::size_t differingSamples(const std::vector<std::int16_t>& a, const std::vector<std::int16_t>& b) {
  std::size_t n = 0;
  for (std::size_t i = 0; i < a.size() && i < b.size(); ++i) {
    if (a[i] != b[i]) ++n;
  }
  return n;
}

}  // namespace

int main() {
  std::printf("reverb_bypass: the flag wins INSIDE a render() call, not only at a chunk boundary\n");

  const std::size_t frames = 44100 * 2;  // two seconds
  const std::size_t chunk = 512;         // what the device asks for

  const std::vector<std::int16_t> dry = renderWith(reverbSequence(false), false, frames, 0);
  const std::vector<std::int16_t> wetOneCall = renderWith(reverbSequence(true), false, frames, 0);
  const std::vector<std::int16_t> bypassOneCall =
      renderWith(reverbSequence(true), true, frames, 0);
  const std::vector<std::int16_t> wetChunked = renderWith(reverbSequence(true), false, frames, chunk);
  const std::vector<std::int16_t> bypassChunked =
      renderWith(reverbSequence(true), true, frames, chunk);

  std::printf("    [1] %zu of %zu samples: the song's own 0xC2 makes a wet render differ from dry\n",
              differingSamples(wetOneCall, dry), frames * 2);
  check(differingSamples(wetOneCall, dry) > frames * 2 / 5,
        "the sequence's own 0xC2 really does turn the reverb on");

  std::printf("    [2] one render() call: wet vs wet+bypassed differ in %zu samples\n",
              differingSamples(wetOneCall, bypassOneCall));
  check(differingSamples(wetOneCall, bypassOneCall) > frames * 2 / 5,
        "IN ONE CALL the bypass removes the reverb: wet and bypassed are not the same audio");

  // THE ASSERTION THE FIX IS FOR: with the bypass set, the output must be the DRY sequence's output -
  // a reverb that was never switched on. Before the fix this count was 0 differences from `wet`,
  // i.e. the bypass did nothing at all in a single call.
  std::printf("    [3] one render() call: bypassed vs dry differ in %zu samples\n",
              differingSamples(bypassOneCall, dry));
  check(differingSamples(bypassOneCall, dry) == 0,
        "bypassed in ONE call == the reverb was never switched on, sample for sample");

  std::printf("    [4] 512-frame chunks: wet vs wet+bypassed differ in %zu samples\n",
              differingSamples(wetChunked, bypassChunked));
  check(differingSamples(wetChunked, bypassChunked) > frames * 2 / 5,
        "and in the device's own chunking the bypass removes the reverb too");
  std::printf("    [5] 512-frame chunks: bypassed vs dry differ in %zu samples\n",
              differingSamples(bypassChunked, dry));
  check(differingSamples(bypassChunked, dry) == 0,
        "bypassed in CHUNKS == the reverb was never switched on, sample for sample");

  // =============================================================================================
  // [6] THE REVERB SEND IS PER TRACK: A TRACK'S `0xC3` TAKES ITS OWN AUDIO OUT OF THE WET MIX.
  //
  // THE USER'S REPORT, against Zeromus (FF4's "The Final Battle"): "There's EOFF commands later in the
  // song, I think it takes effect in the PSF exportation but it's not shutting off the reverb send in
  // the sequencer and that needs to be fixed." They were right, and the sentence names the mechanism:
  // FF4's `0xEB` clears that CHANNEL's bit in the S-DSP's EON mask, and the conversion writes it as
  // `0xC3 ReverbOff` on that channel's own track. The file was already right; the ENGINE was not -
  // `CueKind::Reverb` only kept a song-level `any track asks` flag and the wet input was the FULL dry
  // mix, so one track's EchoOff changed nothing audible whenever another track still asked.
  //
  // WHAT IS MEASURED, and it is an exact equality rather than a spectral estimate: with the reverb
  // SOLOED (the output is the wet bus only), a render where track 0 plays and sends NOTHING must be
  // sample-for-sample identical to a render where track 0 never played at all. If track 0 leaks into
  // the send, the two differ. The third render is the non-vacuity control: with track 0 SENDING, the
  // same comparison must differ - otherwise the test would pass on a build where the send bus is simply
  // dead.
  // =============================================================================================
  std::printf("\n    [6] per-track reverb send: a track with 0xC3 does not reach the wet bus\n");
  {
    // 0 is "track 0 sends nothing" (0xC3 at tick 0), 1 is "track 0 sends" (0xC2 at tick 0), and 2 is
    // "track 0 never played" - the reference the first must equal when only the send matters.
    const auto renderTwoTracks = [](int shape) {
      Sequence seq;
      seq.ppqn = 48;
      seq.length = 8192;
      seq.size = 8192 - 0x10;
      seq.reverbType = 3;  // Studio Large
      std::uint32_t offset = 0x20;
      auto note = [&offset](std::int32_t tick, int key) {
        Event e;
        e.offset = offset++;
        e.opcode = 0x0B;
        e.category = Category::Note;
        e.mnemonic = "Note";
        e.tick = tick;
        e.duration = 384;  // 4 s at 120 BPM: the whole render
        e.deltaTime = 384;
        e.key = key;
        return e;
      };
      Track first;
      first.offset = offset++;
      if (shape != 2) {
        first.events.push_back(control(offset++, shape == 0 ? 0xC3 : 0xC2, 0, 0, 0));
        first.events.push_back(note(0, 48));  // low note, distinct from track 1's
      }
      first.reachedEnd = true;
      Track second;
      second.offset = offset++;
      second.events.push_back(control(offset++, 0xC2, 0, 0, 0));
      // 0xEA ReverbDepth: a 16-bit little-endian depth. Full wet, so the wet bus is a large signal.
      Event depth;
      depth.offset = offset++;
      depth.opcode = 0xEA;
      depth.operandBytes = 2;
      depth.category = Category::Control;
      depth.mnemonic = "ReverbDepth";
      depth.tick = 0;
      depth.raw[0] = 0x00;
      depth.raw[1] = 0x28;  // 10240, the player's full-wet depth
      depth.operand = 10240;
      second.events.push_back(depth);
      second.events.push_back(note(0, 84));  // high note
      second.reachedEnd = true;
      seq.tracks.push_back(std::move(first));
      seq.tracks.push_back(std::move(second));

      akseq::play::PlayerOptions options;
      options.playbackSeconds = 0.0;
      options.fadeSeconds = 0.0;
      akseq::play::Player player(seq, options);
      player.setReverbSoloed(true);  // the output IS the wet bus
      std::vector<std::int16_t> pcm(frames * 2, 0);
      player.render(pcm.data(), frames);
      return pcm;
    };
    const std::vector<std::int16_t> trackOff = renderTwoTracks(0);
    const std::vector<std::int16_t> trackOn = renderTwoTracks(1);
    const std::vector<std::int16_t> trackAbsent = renderTwoTracks(2);

    // NON-VACUITY: the soloed wet bus is audible in the reference.
    double energy = 0.0;
    for (const std::int16_t s : trackAbsent) energy += static_cast<double>(s) * static_cast<double>(s);
    std::printf("    [6a] reference wet energy %.3e (must be audible)\n", energy);
    check(energy > 0.0, "the soloed reverb bus carries the sending track's audio");

    // THE FIX. Before it, `trackOff` and `trackAbsent` differed on every sample where the low note's
    // reverb was present, because the whole dry mix fed the reverb.
    std::printf("    [6b] track 0 sends NOTHING vs track 0 absent: %zu of %zu samples differ\n",
                differingSamples(trackOff, trackAbsent), frames * 2);
    check(differingSamples(trackOff, trackAbsent) == 0,
          "a track's EchoOff removes it from the wet bus - the wet render equals a render without it");

    // AND THE CONTROL: with track 0 SENDING, the two must NOT be the same. If this check fails, the
    // equality above is vacuous (the send bus is dead and every shape sounds alike).
    std::printf("    [6c] track 0 SENDS vs track 0 absent: %zu of %zu samples differ\n",
                differingSamples(trackOn, trackAbsent), frames * 2);
    check(differingSamples(trackOn, trackAbsent) > frames * 2 / 5,
          "when the track DOES ask for echo, its audio IS on the wet bus");
    check(differingSamples(trackOn, trackOff) > frames * 2 / 5,
          "0xC2 and 0xC3 on the same track produce different wet audio");
  }

  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
