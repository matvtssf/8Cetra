// Akao Sequencer — mute and solo: what happens to a note that is ALREADY SOUNDING.
//
// THE USER'S REPORT: "there's a bug where solo doesn't work". The audit code-verified the hit-test and
// the app's mask (effectiveMuteMask: the muted tracks plus every other track while something is
// soloed), and both are correct - so this file measures the place the mask WAS lost: the PLAYER, where
// `isTrackMuted` used to be consulted only when a NoteOn cue is applied. A note that was already
// sounding when the mute arrived was left at FULL level until its own note-off.
//
// MEASURED, before the fix, with a 4 s held note and a solo at 1.0 s: the muted track contributed
// +41.2%..+41.7% over the soloed track's own RMS in 12 OF 12 QUARTER-SECONDS - the whole window, and it
// would have gone on for as long as the note was held. That is what "solo doesn't work" sounds like on
// any pad or string line, and it is the same shape as the fault the audit found in the reverb bypass:
// a live flag consulted in one place instead of the place that matters.
//
// THE FIX is a key-off when the mask CHANGES, so the voice's own ADSR release does the fading. Measured
// after it: +11.5% in the first quarter-second (the release) and 0.0% from +0.50 s on - the soloed
// render is then EXACTLY the render in which the other track never played at all.
//
// WHAT THIS TEST DOES AND DOES NOT CATCH:
//   * It catches the sounding-voice half: reverting the key-off makes the flat 0.0% checks fail with a
//     +41% excess in every quarter-second.
//   * It does NOT catch the hit-test, the keyboard shortcut or the app's mask, none of which are in
//     core/play. Nor does it say the RELEASE is the right length: it pins that the muted track is gone
//     within half a second, not that the release is exactly the right fade.
//   * A mask applied BEFORE the first note is covered too - from tick 0 the track never plays and the
//     render is silence - because a fix that only handled the held-note case could break that one.
//
// Fixture-free: two tracks, one long held note each.

#include "akseq/play/player.h"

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

// Two tracks, each one note held for `holdTicks` from tick 0, at different pitches so a solo is
// audible as a change of content rather than only of level.
Sequence twoHeldNotes(std::int32_t holdTicks) {
  Sequence seq;
  seq.ppqn = 48;
  seq.length = 8192;
  seq.size = 8192 - 0x10;
  for (int t = 0; t < 2; ++t) {
    Track track;
    track.offset = 0x20 + static_cast<std::uint32_t>(t) * 0x10;
    Event e;
    e.offset = track.offset;
    e.opcode = 0x0B;
    e.operandBytes = 0;
    e.category = Category::Note;
    e.mnemonic = "Note";
    e.tick = 0;
    e.duration = holdTicks;
    e.deltaTime = holdTicks;
    e.key = t == 0 ? 72 : 48;
    track.events.push_back(e);
    track.reachedEnd = true;
    seq.tracks.push_back(std::move(track));
  }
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

double rms(const std::vector<std::int16_t>& pcm, std::size_t from, std::size_t to) {
  double sum = 0.0;
  std::size_t n = 0;
  for (std::size_t f = from; f < to && (f * 2 + 1) < pcm.size(); ++f) {
    const double l = pcm[f * 2];
    const double r = pcm[f * 2 + 1];
    sum += (l * l + r * r) * 0.5;
    ++n;
  }
  return n > 0 ? std::sqrt(sum / static_cast<double>(n)) : 0.0;
}

}  // namespace

int main() {
  std::printf("mute_solo: a mask silences what is ALREADY SOUNDING, not only the next note\n");

  const std::size_t muteAt = kSampleRate;         // mute after 1.0 s
  const std::size_t span = kSampleRate * 4;       // 4 s total
  const std::size_t holdTicks = 48 * 8;           // 4 s of note, so it outlives the measurement

  // A render where track 1 was never triggered: what a solo of track 0 SHOULD sound like.
  std::vector<std::int16_t> soloExpectation(span * 2, 0);
  {
    Sequence seq = twoHeldNotes(holdTicks);
    seq.tracks.resize(1);  // only track 0
    akseq::play::Player player(seq, options());
    player.render(soloExpectation.data(), span);
  }

  // The same song, soloed at 1.0 s: mute = everything except track 0.
  std::vector<std::int16_t> soloed(span * 2, 0);
  {
    akseq::play::Player player(twoHeldNotes(holdTicks), options());
    player.render(soloed.data(), muteAt);
    player.setMutedTracks(~std::uint64_t{1});  // solo track 0
    player.render(soloed.data() + muteAt * 2, span - muteAt);
  }

  check(rms(soloExpectation, 0, muteAt) > 0.0, "the unmuted song makes a sound");
  check(rms(soloed, muteAt, span) > 0.0, "the soloed track is still audible after the solo");

  // THE ASSERTION THE FIX IS FOR: from half a second after the solo, the soloed render must be EXACTLY
  // the render in which the muted track never played. Before the fix this failed in every quarter with
  // the muted track still at full level (+41%).
  std::printf("    after the solo, per 0.25 s: soloed vs track-0-only RMS\n");
  std::size_t audibleQuarters = 0;
  std::size_t exactQuarters = 0;
  const std::size_t quarter = kSampleRate / 4;
  const std::size_t quarters = (span - muteAt) / quarter;
  for (std::size_t q = 0; q < quarters; ++q) {
    const std::size_t from = muteAt + q * quarter;
    const std::size_t to = from + quarter;
    const double was = rms(soloed, from, to);
    const double want = rms(soloExpectation, from, to);
    double maxDiff = 0.0;
    for (std::size_t f = from; f < to; ++f) {
      const double d = std::fabs(static_cast<double>(soloed[f * 2]) -
                                 static_cast<double>(soloExpectation[f * 2]));
      if (d > maxDiff) maxDiff = d;
    }
    const double excess = want > 0.0 ? (was - want) / want : 0.0;
    std::printf("      +%.2f s: %8.1f vs %8.1f  (%+.1f%% over the soloed track, max sample diff %.0f)\n",
                static_cast<double>(q + 1) * 0.25, was, want, excess * 100.0, maxDiff);
    if (excess > 0.02) ++audibleQuarters;
    if (maxDiff == 0.0) ++exactQuarters;
  }
  std::printf("    the muted track is still contributing in %zu of %zu quarter-seconds; the renders "
              "are sample-identical in %zu\n", audibleQuarters, quarters, exactQuarters);
  // The first quarter holds the release; everything after it must be exact.
  check(audibleQuarters <= 1, "the muted track is gone within a quarter of a second of the solo");
  check(exactQuarters >= quarters - 1,
        "and from then on the soloed render IS the render where that track never played");

  // From tick 0 the mask is absolute - the half that DOES work, pinned so a change here is visible.
  {
    std::vector<std::int16_t> allMuted(span * 2, 0);
    akseq::play::Player player(twoHeldNotes(holdTicks), options());
    player.setMutedTracks(0x3);
    player.render(allMuted.data(), span);
    check(rms(allMuted, 0, span) == 0.0, "a mask applied before the first note is silence, not a release");
  }

  // =================================================================================================
  // THE MODULATOR RULE (the user, Voice of Lavos, 2026-10-20): "If a channel is silent but is still a
  // modulator wave, it should still be affecting the carrier wave."
  //
  // The mute path used to KEY THE MUTED TRACK OFF (and to skip its notes entirely), so a muted modulator's
  // envelope stopped and PMON had no input: measured, the carrier's render was IDENTICAL with and without
  // the modulation cues (0 of 352,800 samples differed on the real Voice of Lavos pair). A muted track that
  // FEEDS A CARRIER's PMON is now kept keyed and silenced by zeroing its voice levels instead -- silent, but
  // still running. This section pins both halves: the muted modulator still modulates, and a modulator whose
  // CHANNEL VOLUME is zero still modulates.
  // =================================================================================================
  {
    const auto twoHeldNotesWithPmon = [](std::int32_t holdTicks) {
      Sequence seq = twoHeldNotes(holdTicks);
      Event pmon;
      pmon.offset = 0x40;
      pmon.opcode = 0xC6;
      pmon.operandBytes = 0;
      pmon.category = Category::Unknown;
      pmon.mnemonic = "PitchModOn";
      pmon.tick = 0;
      seq.tracks[1].events.push_back(pmon);  // track 1 is the CARRIER; its modulator is track 0
      return seq;
    };
    const auto withoutPmon = [](Sequence seq) {
      for (Track& track : seq.tracks) {
        for (std::size_t i = track.events.size(); i-- > 0;) {
          if (track.events[i].opcode == 0xC6) track.events.erase(track.events.begin() + static_cast<std::ptrdiff_t>(i));
        }
      }
      return seq;
    };
    const auto renderMuted = [&](const Sequence& seq, std::uint64_t mute) {
      std::vector<std::int16_t> pcm(span * 2, 0);
      akseq::play::Player player(seq, options());
      player.setMutedTracks(mute);  // the mask is in force from the first frame
      player.render(pcm.data(), span);
      return pcm;
    };
    const std::uint64_t soloCarrierOnly = ~(std::uint64_t{1} << 1);  // modulator (track 0) muted
    const std::vector<std::int16_t> mutedWithPmon = renderMuted(twoHeldNotesWithPmon(holdTicks), soloCarrierOnly);
    const std::vector<std::int16_t> mutedWithoutPmon =
        renderMuted(withoutPmon(twoHeldNotesWithPmon(holdTicks)), soloCarrierOnly);
    std::size_t muteDiff = 0;
    for (std::size_t i = 0; i < mutedWithPmon.size(); ++i) {
      if (mutedWithPmon[i] != mutedWithoutPmon[i]) ++muteDiff;
    }
    std::printf("    muted modulator: PMON changes %zu of %zu samples (%.1f%%)\n", muteDiff,
                mutedWithPmon.size(), 100.0 * static_cast<double>(muteDiff) / static_cast<double>(mutedWithPmon.size()));
    check(muteDiff > mutedWithPmon.size() / 20,
          "a MUTED modulator still modulates the carrier (the user's rule) -- before the fix this was 0");

    // A modulator made SILENT BY ITS OWN CHANNEL VOLUME (not by the mixer) must modulate just as well: the
    // hardware's PMON input is pre-volume, so zero volume cannot remove it.
    Sequence quietModulator = twoHeldNotesWithPmon(holdTicks);
    {
      Event volume;
      volume.offset = 0x41;
      volume.opcode = 0xA3;  // Volume
      volume.operandBytes = 1;
      volume.category = Category::Unknown;
      volume.mnemonic = "Volume";
      volume.tick = 0;
      volume.operand = 0;
      volume.raw[0] = 0;
      quietModulator.tracks[0].events.push_back(volume);
    }
    const std::vector<std::int16_t> quietWithPmon = renderMuted(quietModulator, 0);
    const std::vector<std::int16_t> quietWithoutPmon = renderMuted(withoutPmon(quietModulator), 0);
    std::size_t quietDiff = 0;
    for (std::size_t i = 0; i < quietWithPmon.size(); ++i) {
      if (quietWithPmon[i] != quietWithoutPmon[i]) ++quietDiff;
    }
    std::printf("    channel-volume-0 modulator: PMON changes %zu of %zu samples (%.1f%%)\n", quietDiff,
                quietWithPmon.size(),
                100.0 * static_cast<double>(quietDiff) / static_cast<double>(quietWithPmon.size()));
    check(quietDiff > quietWithPmon.size() / 20,
          "a modulator silenced by its own channel volume still modulates the carrier");
  }

  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
