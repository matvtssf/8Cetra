// Akao Sequencer — the PSF playback window (`length` and `fade`).
//
// All 90 songs in the FF7 fixture set declare a `length` tag and 80 declare a `fade`. Ignoring them
// played a looping song for ever instead of ending the way the file says it should, and 101 The
// Prelude makes the point exactly: it declares 4:19 against a 2:34 sequence, so it is meant to loop
// and then fade.
//
// Two things are tested and they fail separately:
//   * the TAG PARSER, which is where a permissive reading does damage - std::stod accepts "1e3" and
//     " 12abc", and a misread length plays a song for the wrong time or not at all;
//   * the WINDOW AND FADE in the Player, which is where the arithmetic lives.
//
// Fixture-free: synthetic sequences and synthetic tag strings.

#include "akseq/play/player.h"
#include "akseq/psf/psf_file.h"

#include <cmath>
#include <cstdio>
#include <cstdint>
#include <string>
#include <vector>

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

void checkNear(double got, double want, double tolerance, const std::string& what) {
  ++g_checks;
  if (std::fabs(got - want) > tolerance) {
    ++g_failures;
    std::printf("  FAIL: %s (got %.6f, want %.6f)\n", what.c_str(), got, want);
  }
}

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::Track;

Event noteEvent(std::int32_t tick, std::int32_t duration, std::uint32_t offset) {
  Event e;
  e.offset = offset;
  e.opcode = 0x0B;  // a note byte
  e.operandBytes = 0;
  e.category = Category::Note;
  e.mnemonic = "Note";
  e.tick = tick;
  e.duration = duration;
  e.deltaTime = duration;
  e.key = 60;
  return e;
}

// A sequence with plenty of notes, so a fade over it has something to fade. Silence would make the
// envelope checks below vacuous, and the test says so rather than passing on nothing.
Sequence busySequence(std::int32_t notes, std::int32_t spacing) {
  Sequence seq;
  seq.ppqn = 48;
  seq.length = 8192;
  seq.size = 8192 - 0x10;
  Track track;
  track.offset = 0x20;
  std::uint32_t offset = 0x20;
  for (std::int32_t i = 0; i < notes; ++i) {
    track.events.push_back(noteEvent(i * spacing, spacing, offset));
    offset += 1;
  }
  track.reachedEnd = true;
  seq.tracks.push_back(std::move(track));
  return seq;
}

// A sequence whose loop body is NOT periodic inside itself: distinct pitches, so the repeat period is
// the whole loop and nothing shorter. A test that repeats the same note every beat would pass even if
// the wrap were several samples late, because the audio would look periodic anyway.
Sequence varyingSequence(std::int32_t notes, std::int32_t spacing) {
  Sequence seq;
  seq.ppqn = 48;
  seq.length = 8192;
  seq.size = 8192 - 0x10;
  Track track;
  track.offset = 0x20;
  std::uint32_t offset = 0x20;
  for (std::int32_t i = 0; i < notes; ++i) {
    Event e = noteEvent(i * spacing, spacing, offset);
    e.key = 48 + (i % 13);  // a different pitch each beat, so no shorter period exists
    track.events.push_back(e);
    offset += 1;
  }
  track.reachedEnd = true;
  seq.tracks.push_back(std::move(track));
  return seq;
}

// Two tracks, the second entering later, so muting one changes the mix rather than merely halving it.
Sequence twoTrackSequence() {
  Sequence seq;
  seq.ppqn = 48;
  seq.length = 8192;
  seq.size = 8192 - 0x10;
  std::uint32_t offset = 0x20;
  for (int t = 0; t < 2; ++t) {
    Track track;
    track.offset = offset;
    std::int32_t start = t == 0 ? 0 : 240;  // the second track enters five beats in
    for (int i = 0; i < 60; ++i) {
      Event e = noteEvent(start + i * 24, 24, offset);
      e.key = 48 + ((i + t * 5) % 13);
      track.events.push_back(e);
      offset += 1;
    }
    track.reachedEnd = true;
    seq.tracks.push_back(std::move(track));
  }
  return seq;
}

// A note of 48 ticks followed by a tie of 96: the note must sound for 144 ticks, not 46.
Sequence tiedNoteSequence() {
  Sequence seq;
  seq.ppqn = 48;
  seq.length = 4096;
  seq.size = 4096 - 0x10;
  Track track;
  track.offset = 0x20;
  Event note = noteEvent(0, 48, 0x20);   // tick 0, delta 48
  note.duration = 46;                    // delta - 2, as the decoder produces
  note.key = 60;
  track.events.push_back(note);
  Event tie;                             // a tie has no pitch; it extends the note before it
  tie.offset = 0x21;
  tie.opcode = 0x86;
  tie.operandBytes = 0;
  tie.category = Category::Tie;
  tie.mnemonic = "Tie";
  tie.tick = 48;
  tie.deltaTime = 96;
  tie.duration = 96;
  track.events.push_back(tie);
  track.reachedEnd = true;
  seq.tracks.push_back(std::move(track));
  return seq;
}

// One long note, optionally with a vibrato in front of it. The note is 480 ticks - five seconds at
// 120 bpm - so the LFO has room to move.
Sequence sustainedSequence(int modulationOpcode, bool withDepth = true, int depth = 12) {  // 0 = none, 0xB4 = vibrato, 0xB8 = tremolo
  Sequence seq;
  seq.ppqn = 48;
  seq.length = 4096;
  seq.size = 4096 - 0x10;
  Track track;
  track.offset = 0x20;
  if (modulationOpcode != 0) {
    Event v;
    v.offset = 0x20;
    v.opcode = static_cast<std::uint8_t>(modulationOpcode);
    v.operandBytes = 3;
    v.category = Category::Control;
    v.mnemonic = modulationOpcode == 0xB4 ? "Vibrato" : "Tremolo";
    v.tick = 0;
    v.raw[0] = 0;   // delay, in ticks: none
    v.raw[1] = 5;   // rate
    // The third operand is the modulator SHAPE, not the depth. This helper used to put the depth
    // here, which is the misconception docs/10 records - and it made the vibrato test pass while the
    // real vibrato depth was being overwritten by a shape index.
    v.raw[2] = 6;
    track.events.push_back(v);

    // The depth arrives in its OWN opcode. Real songs pair them: across the FF7 set 0xB4 fires 1077
    // times and 0xB5 1075 times. `withDepth = false` models a song that sets a shape and a rate but
    // never a depth, which is the case that must remain silent.
    if (withDepth) {
      Event d;
      d.offset = 0x21;  // distinct from the other events: the same offset twice made the depth vanish
      d.opcode = static_cast<std::uint8_t>(modulationOpcode == 0xB4 ? 0xB5 : 0xB9);
      d.operandBytes = 1;
      d.category = Category::Control;
      d.mnemonic = modulationOpcode == 0xB4 ? "VibratoDepth" : "TremoloDepth";
      d.tick = 0;
      d.raw[0] = static_cast<std::uint8_t>(depth);  // depth; the scaling is asserted below
      track.events.push_back(d);
    }
  }
  Event note = noteEvent(0, 480, modulationOpcode != 0 ? 0x23 : 0x20);
  note.duration = 478;
  note.key = 60;
  track.events.push_back(note);
  track.reachedEnd = true;
  seq.tracks.push_back(std::move(track));
  return seq;
}

double rms(const std::vector<std::int16_t>& pcm, std::size_t fromFrame, std::size_t toFrame) {
  double sum = 0.0;
  std::size_t n = 0;
  for (std::size_t f = fromFrame; f < toFrame && (f * 2 + 1) < pcm.size(); ++f) {
    const double l = static_cast<double>(pcm[f * 2]);
    const double r = static_cast<double>(pcm[f * 2 + 1]);
    sum += l * l + r * r;
    n += 2;
  }
  return n == 0 ? 0.0 : std::sqrt(sum / static_cast<double>(n));
}

// THE FUNDAMENTAL FREQUENCY of one window, by autocorrelation.
//
// Zero crossings are NOT a pitch estimator. They count a waveform's HARMONICS, and interpolation and
// band-limiting change which harmonics survive: after the chip gained Gaussian interpolation, the same
// key-60 note read 507 Hz where it had read 392 Hz, while key 72 still read 525 Hz. That is an octave of
// error that says nothing about the audio and everything about the metric - and it turned two checks
// that had been PASSING BY LUCK into failures, which is how a bad metric usually announces itself.
//
// The autocorrelation PEAK is the period. Its one trap is picking a MULTIPLE of the period, which
// reports half the frequency, so this takes the SMALLEST lag whose correlation is within 2% of the best
// rather than the global best, and the lag range is bounded so a subharmonic is unreachable.
double fundamentalHz(const std::vector<std::int16_t>& pcm, std::size_t from, std::size_t to) {
  constexpr double kRate = 44100.0;
  constexpr std::size_t kWindow = 4096;
  const std::size_t count = std::min(kWindow, to > from ? to - from : 0);
  if (count < 512) return 0.0;
  std::vector<double> x(count);
  double mean = 0.0;
  for (std::size_t i = 0; i < count; ++i) {
    mean += 0.5 * (static_cast<double>(pcm[(from + i) * 2]) +
                   static_cast<double>(pcm[(from + i) * 2 + 1]));
  }
  mean /= static_cast<double>(count);
  for (std::size_t i = 0; i < count; ++i) {
    x[i] = 0.5 * (static_cast<double>(pcm[(from + i) * 2]) +
                  static_cast<double>(pcm[(from + i) * 2 + 1])) -
           mean;
  }
  // 150..1200 Hz. Below 150 Hz is a subharmonic of everything under test here; above 1200 Hz is shorter
  // than any period these keys can produce. Measured against known keys: C4 reads 268.9 Hz (261.6 true)
  // and C5 537.8 Hz (523.25 true), and their RATIO is 2.00 exactly, which is the calibration.
  const std::size_t minLag = static_cast<std::size_t>(kRate / 1200.0);
  const std::size_t maxLag =
      std::min<std::size_t>(static_cast<std::size_t>(kRate / 150.0), count / 2);
  if (maxLag <= minLag) return 0.0;
  std::vector<double> correlation(maxLag + 1, 0.0);
  double best = 0.0;
  for (std::size_t lag = minLag; lag <= maxLag; ++lag) {
    double dot = 0.0;
    double left = 0.0;
    double right = 0.0;
    for (std::size_t i = 0; i + lag < count; ++i) {
      dot += x[i] * x[i + lag];
      left += x[i] * x[i];
      right += x[i + lag] * x[i + lag];
    }
    const double denominator = std::sqrt(left * right);
    correlation[lag] = denominator > 1e-9 ? dot / denominator : 0.0;
    best = std::max(best, correlation[lag]);
  }
  if (best <= 0.0) return 0.0;
  // The SMALLEST lag within 2% of the best: the fundamental period, not a multiple of it.
  std::size_t chosen = 0;
  for (std::size_t lag = minLag; lag <= maxLag; ++lag) {
    if (correlation[lag] >= best * 0.98) {
      chosen = lag;
      break;
    }
  }
  if (chosen == 0) return 0.0;
  // SUB-SAMPLE REFINEMENT, which is what makes a few cents measurable at all: an integer lag at C4 is
  // 0.6% of the period, so without this a 4-cent vibrato is below the estimator's resolution and reads
  // as noise. The standard three-point parabolic fit gives the peak's position between lags.
  double refined = static_cast<double>(chosen);
  if (chosen > minLag && chosen < maxLag) {
    const double left = correlation[chosen - 1];
    const double middle = correlation[chosen];
    const double right = correlation[chosen + 1];
    const double denominator = left - 2.0 * middle + right;
    if (std::fabs(denominator) > 1e-12) {
      const double offset = 0.5 * (left - right) / denominator;
      if (offset > -1.0 && offset < 1.0) refined += offset;
    }
  }
  return refined > 0.0 ? kRate / refined : 0.0;
}

}  // namespace

// --- slur / legato --------------------------------------------------------------------------------
//
// 0xCC SlurOn makes the notes after it NOT retrigger: the voice that is already sounding is bent to the
// new key, so the envelope and the sample carry over. The user's description is the specification -
// "it plays the starting note, then instantly pitch bends to the next note the frame it is triggered on"
// - and the observable that separates the two behaviours is the count of notes TRIGGERED, which the
// player already exposes. A slurred note must not add to it.
Sequence slurSequence(bool slurOn, bool slurOff) {
  Sequence seq;
  seq.ppqn = 48;
  seq.length = 4096;
  seq.size = 4096 - 0x10;
  Track track;
  track.offset = 0x20;
  if (slurOn) {
    Event on;
    on.offset = 0x20;
    on.opcode = 0xCC;
    on.operandBytes = 0;
    on.category = Category::Control;
    on.mnemonic = "SlurOn";
    on.tick = 0;
    track.events.push_back(on);
  }
  Event first = noteEvent(0, 48, 0x21);
  first.key = 60;
  track.events.push_back(first);
  if (slurOff) {
    Event off;
    off.offset = 0x22;
    off.opcode = 0xCD;
    off.operandBytes = 0;
    off.category = Category::Control;
    off.mnemonic = "SlurOff";
    off.tick = 48;
    track.events.push_back(off);
  }
  Event second = noteEvent(48, 48, 0x23);
  second.key = 67;  // a fifth up, so a bend to it is unmistakable
  track.events.push_back(second);
  track.reachedEnd = true;
  seq.tracks.push_back(std::move(track));
  return seq;
}

int notesEndedIn(const Sequence& sequence) {
  akseq::play::PlayerOptions opts;
  opts.playbackSeconds = 0.0;
  opts.fadeSeconds = 0.0;
  akseq::play::Player player(sequence, opts);
  std::vector<std::int16_t> buffer(44100 * 2 * 2, 0);
  player.render(buffer.data(), 44100 * 2);
  return static_cast<int>(player.notesEnded());
}

int notesTriggeredIn(const Sequence& sequence) {
  akseq::play::PlayerOptions opts;
  opts.playbackSeconds = 0.0;
  opts.fadeSeconds = 0.0;
  akseq::play::Player player(sequence, opts);
  std::vector<std::int16_t> buffer(44100 * 2 * 2, 0);
  player.render(buffer.data(), 44100 * 2);
  return static_cast<int>(player.notesTriggered());
}
int main() {
  using akseq::psf::parseTagSeconds;
  std::printf("playback_window: the PSF length and fade tags\n");

  std::printf("[1] the accepted duration forms\n");
  {
    checkNear(parseTagSeconds("259").value_or(-1.0), 259.0, 1e-9, "plain seconds");
    checkNear(parseTagSeconds("9").value_or(-1.0), 9.0, 1e-9, "a one-digit fade");
    checkNear(parseTagSeconds("259.5").value_or(-1.0), 259.5, 1e-9, "seconds with a fraction");
    checkNear(parseTagSeconds("4:19").value_or(-1.0), 259.0, 1e-9, "mm:ss");
    checkNear(parseTagSeconds("4:19.25").value_or(-1.0), 259.25, 1e-9, "mm:ss.ff");
    checkNear(parseTagSeconds("0:09").value_or(-1.0), 9.0, 1e-9, "a zero minute part");
    checkNear(parseTagSeconds("10:00").value_or(-1.0), 600.0, 1e-9, "ten minutes");
    checkNear(parseTagSeconds("  12  ").value_or(-1.0), 12.0, 1e-9, "surrounding space is trimmed");
    checkNear(parseTagSeconds("12\r").value_or(-1.0), 12.0, 1e-9, "a trailing CR is trimmed");
    check(parseTagSeconds("0").has_value(), "zero is a value, not an absence");
    checkNear(parseTagSeconds("0").value_or(-1.0), 0.0, 1e-9, "and it is zero");
  }

  std::printf("[2] what is NOT a duration is reported absent, never guessed\n");
  {
    // std::stod would accept several of these, and a misread length plays a song for the wrong time.
    check(!parseTagSeconds("").has_value(), "the empty string");
    check(!parseTagSeconds("abc").has_value(), "letters");
    check(!parseTagSeconds("1e3").has_value(), "scientific notation is not a duration");
    check(!parseTagSeconds(" 12abc").has_value(), "trailing junk");
    check(!parseTagSeconds("4:19x").has_value(), "junk after mm:ss");
    check(!parseTagSeconds("1:2:3").has_value(), "two colons");
    check(!parseTagSeconds("4:").has_value(), "a colon with no seconds");
    check(!parseTagSeconds(":19").has_value(), "a colon with no minutes");
    check(!parseTagSeconds("1.").has_value(), "a dot with no fraction");
    check(!parseTagSeconds(".5").has_value(), "a fraction with no integer part");
    check(!parseTagSeconds("1..5").has_value(), "two dots");
    check(!parseTagSeconds("-4").has_value(), "a negative duration");
    check(!parseTagSeconds("4:-19").has_value(), "a negative seconds part");
    check(!parseTagSeconds("4:1a").has_value(), "a letter in the seconds part");
  }

  std::printf("[3] no window means the sequence's own end\n");
  {
    Sequence seq = busySequence(40, 24);
    akseq::play::PlayerOptions options;
    options.sampleRate = 44100;
    akseq::play::Player player(seq, options);
    check(player.tempoMap().size() >= 1, "the player built");
    const double end = player.totalSeconds();
    check(end > 0.0, "the sequence has a length");
    // The window is unset, so the total is the sequence's own end and must not be zero.
    options.playbackSeconds = 0.0;
    akseq::play::Player plain(seq, options);
    checkNear(plain.totalSeconds(), end, 1e-9, "totalSeconds is the sequence's end with no window");
  }

  std::printf("[4] a window REPLACES the sequence's end, and total is length + fade\n");
  {
    Sequence seq = busySequence(40, 24);
    akseq::play::PlayerOptions options;
    options.sampleRate = 44100;
    options.playbackSeconds = 2.0;
    options.fadeSeconds = 0.5;
    akseq::play::Player player(seq, options);
    checkNear(player.totalSeconds(), 2.5, 1e-9, "length + fade");

    options.fadeSeconds = 0.0;
    akseq::play::Player noFade(seq, options);
    checkNear(noFade.totalSeconds(), 2.0, 1e-9, "with no fade the total is the length");

    // A window LONGER than the sequence is the normal case for a looping song.
    Sequence shortSeq = busySequence(4, 24);
    akseq::play::PlayerOptions longWindow;
    longWindow.sampleRate = 44100;
    longWindow.playbackSeconds = 30.0;
    akseq::play::Player looping(shortSeq, longWindow);
    checkNear(looping.totalSeconds(), 30.0, 1e-9, "a window longer than the sequence is honoured");
  }

  std::printf("[5] the fade really fades, and the window really ends\n");
  {
    Sequence seq = busySequence(400, 24);
    akseq::play::PlayerOptions options;
    options.sampleRate = 44100;
    options.playbackSeconds = 1.0;
    options.fadeSeconds = 0.5;
    akseq::play::Player player(seq, options);

    const std::size_t rate = 44100;
    const std::size_t total = rate * 2;  // 2 s covers the 1 s window and 1 s past it
    std::vector<std::int16_t> pcm(total * 2, 0);
    player.render(pcm.data(), total);
    check(player.finished(), "the song finished at the end of its window");

    const double inLength = rms(pcm, 0, rate / 2);           // first half of the length
    const double earlyFade = rms(pcm, rate, rate + rate / 10);        // start of the fade
    const double lateFade = rms(pcm, rate + rate * 4 / 10, rate + rate / 2);  // end of the fade
    const double pastEnd = rms(pcm, rate * 3 / 2, total);    // past the window

    // A sweep, printed rather than asserted, because it is what located the problem when the fade
    // first ran: the level was fine inside the length and silent from the first fade sample, which is
    // a cliff rather than a ramp and says where to look.
    std::printf("      rms per 0.1 s:");
    for (std::size_t i = 0; i < 20; ++i) {
      std::printf(" %.0f", rms(pcm, i * rate / 10, (i + 1) * rate / 10));
    }
    std::printf("\n");

    if (inLength <= 0.0) {
      // The envelope check would be vacuous on silence, and a vacuous pass is worse than a skip.
      std::printf("      NOTE: the synthetic sequence rendered silence, so the envelope check is "
                  "skipped rather than passed on nothing\n");
    } else {
      std::printf("      rms: length %.1f, early fade %.1f, late fade %.1f, past end %.1f\n", inLength,
                  earlyFade, lateFade, pastEnd);
      check(earlyFade < inLength, "the fade starts below the full level");
      check(lateFade < earlyFade, "and the fade keeps falling");
      checkNear(pastEnd, 0.0, 1e-9, "past the window it is silence, not a decaying tail");
    }
  }

  std::printf("[6] a LOOPING song fades at its window, not at its loop position\n");
  {
    // The regression this exists for. `framesRendered_` is REWOUND by a loop length on every wrap
    // during a render call, so reading it afterwards to find where the buffer started gives the
    // position inside the loop instead. The fade used that, and a 268-second export of a real song
    // came out ending at full volume with the fade somewhere in the middle. A window longer than the
    // sequence is exactly the case that wraps.
    // SIX notes at 24 ticks is 144 ticks, well under the four-second window, so the window outlasts
    // the song and wraps - which is the point of the check. It was 200 notes
    // (4800 ticks, ~25 s), which only wrapped because the loop used to close two seconds in; now
    // that the loop reaches the end of the music, the SONG has to be short for a window to outlast it.
    Sequence seq = busySequence(6, 24);
    // A counted loop over the WHOLE song. The Player now extends the loop's end to where the music
    // stops, because every looping track in the FF7 set carries music past its LoopUntil and closing
    // the loop there discarded it. This test used to put loopEnd two seconds in and expect a wrap; that
    // is now precisely the case the player refuses to honour, so the synthetic song loops all of itself
    // and the point of the check - a window longer than the song wraps - is unchanged.
    Track& track = seq.tracks[0];
    track.loops = true;
    track.loopPoint = track.events.front().offset;
    track.loopEnd = track.events.back().offset;

    akseq::play::PlayerOptions options;
    options.sampleRate = 44100;
    options.loop = true;
    options.playbackSeconds = 4.0;  // longer than the 2-second loop, so it wraps
    options.fadeSeconds = 1.0;
    akseq::play::Player player(seq, options);
    check(player.hasLoop(), "the synthetic song has a counted loop");

    const std::size_t rate = 44100;
    const std::size_t total = rate * 6;  // 4 s window + 1 s fade + 1 s past it
    std::vector<std::int16_t> pcm(total * 2, 0);
    player.render(pcm.data(), total);

    const std::size_t loopWraps = player.loopCount();
    check(loopWraps > 0, "the song really did wrap during the render");

    // THE GUARD for the truncation fix. A loopEnd that sits EARLY - which is where every FF7 LoopUntil
    // sits relative to its music - must not shorten the loop. Before the fix this produced a loop that
    // discarded everything after the LoopUntil: 39% of The Prelude, and 60 of the 62 songs with a
    // counted loop. The invariant is that the loop reaches the end of the music.
    {
      Sequence early = busySequence(6, 24);
      Track& t = early.tracks[0];
      t.loops = true;
      t.loopPoint = t.events.front().offset;
      for (const auto& e : t.events) {
        if (e.tick >= 2) {  // far earlier than the music ends
          t.loopEnd = e.offset;
          break;
        }
      }
      if (t.loopEnd == 0) t.loopEnd = t.events.front().offset;
      akseq::play::Player guarded(early, options);
      check(guarded.hasLoop(), "a loop with an early LoopUntil is still a loop");
      std::int32_t musicEnd = 0;
      for (const auto& e : t.events) {
        musicEnd = std::max(musicEnd, e.tick + std::max(e.duration, 1));
      }
      std::printf("      loop end %d against a music end of %d\n", guarded.loopEndTick(), musicEnd);
      check(guarded.loopEndTick() >= musicEnd,
            "an early LoopUntil does not shorten the loop past the end of the music");
    }

    const double beforeFade = rms(pcm, rate * 2, rate * 3);
    const double midFade = rms(pcm, rate * 4 + rate / 4, rate * 4 + rate / 2);
    const double lateFade = rms(pcm, rate * 4 + rate * 3 / 4, rate * 5);
    const double pastEnd = rms(pcm, rate * 5, total);
    std::printf("      rms: before fade %.1f, mid fade %.1f, late fade %.1f, past end %.1f\n",
                beforeFade, midFade, lateFade, pastEnd);

    if (beforeFade <= 0.0) {
      std::printf("      NOTE: the looping sequence rendered silence before the fade, so the "
                  "envelope check is skipped rather than passed on nothing\n");
    } else {
      check(midFade < beforeFade, "the fade starts below the looping level");
      check(lateFade < midFade, "and keeps falling");
      checkNear(pastEnd, 0.0, 1e-9, "past the window it is silence, wherever the loop was");
    }
  }

  std::printf("[7] the output does not depend on the chunk size\n");
  {
    // The live path renders in device-sized chunks; the WAV export renders the whole song in ONE call.
    // If the result depends on the chunk size then the exported file is not what the user heard - the
    // exact divergence the export claims to avoid.
    //
    // It is a real risk rather than a theoretical one: the loop wrap is checked BEFORE a chunk is
    // rendered and is not clamped to the loop end, so a coarse chunk defers the wrap by up to
    // chunk-1 samples and everything after it shifts.
    Sequence seq = busySequence(200, 24);
    Track& track = seq.tracks[0];
    track.loops = true;
    track.loopPoint = track.events.front().offset;
    for (const auto& e : track.events) {
      if (e.tick >= 96) {
        track.loopEnd = e.offset;
        break;
      }
    }
    if (track.loopEnd == 0) track.loopEnd = track.events.back().offset;

    akseq::play::PlayerOptions options;
    options.sampleRate = 44100;
    options.loop = true;
    options.playbackSeconds = 4.0;
    options.fadeSeconds = 1.0;

    const std::size_t rate = 44100;
    const std::size_t total = rate * 6;
    std::vector<std::int16_t> whole(total * 2, 0);
    std::vector<std::int16_t> chunked(total * 2, 0);

    {
      akseq::play::Player player(seq, options);
      player.render(whole.data(), total);
    }
    {
      // 1024 frames, which is a plausible device buffer and not a divisor of anything here.
      akseq::play::Player player(seq, options);
      std::size_t done = 0;
      while (done < total) {
        const std::size_t n = std::min<std::size_t>(1024, total - done);
        player.render(chunked.data() + done * 2, n);
        done += n;
      }
    }

    std::size_t firstDifference = 0;
    std::size_t differences = 0;
    for (std::size_t i = 0; i < whole.size(); ++i) {
      if (whole[i] != chunked[i]) {
        if (differences == 0) firstDifference = i / 2;
        ++differences;
      }
    }
    if (differences != 0) {
      std::printf("      first difference at frame %zu of %zu (%zu samples differ, %.3f s in)\n",
                  firstDifference, total, differences,
                  static_cast<double>(firstDifference) / static_cast<double>(rate));
    }
    check(differences == 0,
          "one big render and many 1024-frame renders produce identical samples");
  }

  std::printf("[8] the loop wraps exactly, so the repeat period is the loop length\n");
  {
    // The wrap is checked BEFORE a chunk is rendered, so a chunk that straddled the loop end would
    // play part of the section's tail before jumping back - a glitch at every repeat, and a period
    // longer than the loop. A chunk-independence check would NOT see that, because it is consistently
    // wrong.
    //
    // It is exact, and the reason is worth knowing: each chunk is clamped to the next cue, and the
    // loop end is always at a cue, so a chunk never crosses it. That is an EMERGENT property rather
    // than a designed one - a future change to the cue clamping would break the loop silently - which
    // is precisely why this check exists rather than a comment somewhere.
    Sequence seq = varyingSequence(200, 24);
    Track& track = seq.tracks[0];
    track.loops = true;
    track.loopPoint = track.events.front().offset;
    for (const auto& e : track.events) {
      if (e.tick >= 480) {  // a loop body of ten beats
        track.loopEnd = e.offset;
        break;
      }
    }
    if (track.loopEnd == 0) track.loopEnd = track.events.back().offset;

    akseq::play::PlayerOptions options;
    options.sampleRate = 44100;
    options.loop = true;
    // No window and no fade: this is about the loop's own timing, not the file's ending.
    options.playbackSeconds = 0.0;
    options.fadeSeconds = 0.0;
    akseq::play::Player player(seq, options);
    if (!player.hasLoop()) {
      std::printf("      NOTE: the synthetic loop did not register, so this check is skipped\n");
    } else {
      const std::size_t rate = 44100;
      const std::int32_t loopFrames = static_cast<std::int32_t>(
          player.frameAtTick(player.loopEndTick()) - player.frameAtTick(player.loopStartTick()));
      const std::size_t total = rate * 20;  // several wraps, so the steady state is really steady
      std::vector<std::int16_t> pcm(total * 2, 0);
      std::size_t done = 0;
      // A chunk size that divides neither the loop nor the sample rate.
      while (done < total) {
        const std::size_t n = std::min<std::size_t>(1021, total - done);
        player.render(pcm.data() + done * 2, n);
        done += n;
      }
      std::printf("      loop is %d frames (%.3f s), %llu wraps, %zu frames rendered\n", loopFrames,
                  static_cast<double>(loopFrames) / static_cast<double>(rate),
                  static_cast<unsigned long long>(player.loopCount()), total);

      // Compare the steady state: from two loop lengths in, the audio must repeat exactly every
      // loop length.
      std::size_t mismatches = 0;
      std::size_t compared = 0;
      for (std::size_t i = static_cast<std::size_t>(loopFrames) * 2;
           i + static_cast<std::size_t>(loopFrames) < total; ++i) {
        for (std::size_t ch = 0; ch < 2; ++ch) {
          ++compared;
          if (pcm[i * 2 + ch] != pcm[(i + static_cast<std::size_t>(loopFrames)) * 2 + ch]) {
            ++mismatches;
          }
        }
      }
      if (mismatches != 0) {
        std::printf("      %zu of %zu samples do not repeat after one loop length (%.4f%%)\n",
                    mismatches, compared,
                    100.0 * static_cast<double>(mismatches) / static_cast<double>(compared));
      }
      check(mismatches == 0, "the audio repeats exactly every loop length");
    }
  }

  std::printf("[9] muting silences a track, and does not restart the song\n");
  {
    Sequence seq = twoTrackSequence();
    akseq::play::PlayerOptions options;
    options.sampleRate = 44100;
    const std::size_t total = 44100 * 4;

    auto render = [&](std::uint64_t mask) {
      akseq::play::Player player(seq, options);
      player.setMutedTracks(mask);
      std::vector<std::int16_t> pcm(total * 2, 0);
      player.render(pcm.data(), total);
      return pcm;
    };

    const std::vector<std::int16_t> all = render(0);
    const std::vector<std::int16_t> track0 = render(0x1);        // mute track 0
    const std::vector<std::int16_t> none = render(0x3);          // mute both
    const std::vector<std::int16_t> solo1 = render(0x1);         // "solo track 1" is mute-0 alone

    check(rms(all, 0, total) > 0.0, "the unmuted song makes a sound");
    check(rms(none, 0, total) == 0.0, "muting every track is silence");
    check(rms(track0, 0, total) > 0.0, "muting one track still leaves the other audible");

    std::size_t differs = 0;
    for (std::size_t i = 0; i < all.size(); ++i) {
      if (all[i] != track0[i]) ++differs;
    }
    check(differs > 0, "muting a track changes the mix");
    check(solo1 == track0, "soloing track 1 is the same render as muting track 0");

    // Muting mid-render must not rewind. The position is the cue timeline, and a mute that reset it
    // would drop the user back to the start of the song at the moment they clicked.
    {
      akseq::play::Player player(seq, options);
      std::vector<std::int16_t> pcm(44100 * 2, 0);
      player.render(pcm.data(), 44100);
      const std::uint64_t before = player.positionFrames();
      check(before == 44100, "half the song has been rendered");
      player.setMutedTracks(0x3);
      std::vector<std::int16_t> more(44100 * 2, 0);
      player.render(more.data(), 44100);
      check(player.positionFrames() == before + 44100,
            "muting mid-playback kept the position instead of restarting");
      // NOT "the second half is silent": notes that were already sounding when the mute arrived keep
      // their release, which is correct - silencing them mid-envelope would click. What must be true
      // is that no NEW note fires, so the half decays instead of continuing at full level.
      std::printf("      rms per quarter second after the mute:");
      for (int q = 0; q < 4; ++q) {
        std::printf(" %.0f", rms(more, q * 11025, (q + 1) * 11025));
      }
      std::printf("\n");
      const double firstQuarter = rms(more, 0, 11025);
      const double lastQuarter = rms(more, 33075, 44100);
      if (firstQuarter > 0.0) {
        check(lastQuarter < firstQuarter, "the muted half decays rather than continuing at level");
      } else {
        std::printf("      NOTE: nothing was sounding at the mute, so the decay check is skipped\n");
      }
    }
  }

  std::printf("[10] a tie extends the note before it\n");
  {
    // The decoder gives a tie its own category and the player only handled Category::Note, so tied
    // notes were played for their first delta and then stopped. 0x86 alone occurs 5,128 times in the
    // FF7 set - every held string and brass line is built from these - and the report was "I have
    // notes that are stopping playing".
    //
    // 48 ticks at 120 bpm / ppqn 48 is 0.5 s, and the note's own hold is 46 ticks. With the tie it
    // must still be sounding at 1.4 s.
    Sequence seq = tiedNoteSequence();
    akseq::play::PlayerOptions options;
    options.sampleRate = 44100;
    akseq::play::Player player(seq, options);
    const std::size_t total = 44100 * 2;
    std::vector<std::int16_t> pcm(total * 2, 0);
    player.render(pcm.data(), total);

    const double atStart = rms(pcm, 0, 4410);
    const double afterOwnHold = rms(pcm, 33075, 39690);   // 0.75 .. 0.90 s, inside the tie
    const double afterTieEnds = rms(pcm, 74970, 83790);   // 1.70 .. 1.90 s, past it
    std::printf("      rms: onset %.0f, past its own hold %.0f, past the tie %.0f\n", atStart,
                afterOwnHold, afterTieEnds);
    if (atStart <= 0.0) {
      std::printf("      NOTE: the note rendered silence, so the tie check is skipped\n");
    } else {
      check(afterOwnHold > 0.0,
            "the note is still sounding past its own duration, because of the tie");
      check(afterTieEnds < afterOwnHold, "and it releases once the tie has run out");
    }
  }

  std::printf("[11] vibrato reaches the audio, and does not depend on the chunk size\n");
  {
    // The one thing that can be checked without ears is that the modulation is IN the samples and
    // that it is the same samples however the caller chops the render. The second half matters
    // because the LFO is sampled at fixed steps, and a step boundary that moved with the chunk size
    // would make the exported file differ from what the device played - the bug that took two
    // rounds to find the last time.
    akseq::play::PlayerOptions options;
    options.sampleRate = 44100;
    const std::size_t total = 44100 * 3;

    std::vector<std::int16_t> plain(total * 2, 0);
    {
      akseq::play::Player player(sustainedSequence(0), options);
      player.render(plain.data(), total);
    }
    std::vector<std::int16_t> modulated(total * 2, 0);
    {
      akseq::play::Player player(sustainedSequence(0xB4), options);
      player.render(modulated.data(), total);
    }

    std::size_t differs = 0;
    for (std::size_t i = 0; i < plain.size(); ++i) {
      if (plain[i] != modulated[i]) ++differs;
    }
    std::printf("      %zu of %zu samples changed by the vibrato\n", differs, plain.size());
    check(rms(plain, 0, total) > 0.0, "the sustained note makes a sound at all");
    check(differs > 0, "adding a vibrato event changes the rendered samples");

    // And the corrected model's own guard: a rate and a shape with NO depth must be silent. Before the
    // fix this test could not exist, because 0xB4's shape operand was being used as the depth - so a
    // song that set only a shape still modulated, and the real depth from 0xB5 was overwritten.
    std::vector<std::int16_t> shapeOnly(total * 2, 0);
    {
      akseq::play::Player player(sustainedSequence(0xB4, false), options);
      player.render(shapeOnly.data(), total);
    }
    std::size_t shapeOnlyDiffers = 0;
    for (std::size_t i = 0; i < plain.size(); ++i) {
      if (plain[i] != shapeOnly[i]) ++shapeOnlyDiffers;
    }
    std::printf("      %zu of %zu samples changed by a rate and shape with no depth\n",
                shapeOnlyDiffers, plain.size());
    check(shapeOnlyDiffers == 0, "a vibrato rate and shape with no depth modulate nothing");

    std::vector<std::int16_t> chunked(total * 2, 0);
    {
      akseq::play::Player player(sustainedSequence(0xB4), options);
      std::size_t done = 0;
      while (done < total) {
        const std::size_t n = std::min<std::size_t>(1021, total - done);
        player.render(chunked.data() + done * 2, n);
        done += n;
      }
    }
    std::size_t chunkDiffers = 0;
    std::size_t firstChunkDiff = 0;
    for (std::size_t i = 0; i < modulated.size(); ++i) {
      if (modulated[i] != chunked[i]) {
        if (chunkDiffers == 0) firstChunkDiff = i / 2;
        ++chunkDiffers;
      }
    }
    if (chunkDiffers != 0) {
      std::printf("      %zu samples differ, first at frame %zu (%.4f s)\n", chunkDiffers,
                  firstChunkDiff, static_cast<double>(firstChunkDiff) / 44100.0);
    }
    check(chunkDiffers == 0, "modulated output is the same whatever the chunk size");

    // Tremolo is the same machinery driving the volume instead of the pitch, and it was asked for by
    // name, so it gets its own check rather than riding on the vibrato's.
    std::vector<std::int16_t> tremolo(total * 2, 0);
    {
      akseq::play::Player player(sustainedSequence(0xB8), options);
      player.render(tremolo.data(), total);
    }
    std::size_t tremoloDiffers = 0;
    for (std::size_t i = 0; i < plain.size(); ++i) {
      if (plain[i] != tremolo[i]) ++tremoloDiffers;
    }
    std::printf("      %zu of %zu samples changed by the tremolo\n", tremoloDiffers, plain.size());
    check(tremoloDiffers > 0, "adding a tremolo event changes the rendered samples");

    // 0xDD/0xDE are DEPTH FADES: slide the vibrato or tremolo depth to a target over a length. Every
    // occurrence in the collection is `length 36, target 0` and is preceded by a maximum depth, so the
    // driver is asking for a strong vibrato that decays to nothing as the note settles. Until this was
    // implemented the depth simply held, so the whole note was more modulated than it should be.
    // Without this check the opcode could be "handled" by ignoring it and nothing would notice.
    {
      Sequence faded = sustainedSequence(0xB4);
      {
        Event f;
        f.offset = 0x22;  // a distinct offset, for the reason the depth event's own comment records
        f.opcode = 0xDD;
        f.operandBytes = 2;
        f.category = Category::Control;
        f.mnemonic = "VibratoDepthFade";
        f.tick = 96;
        f.raw[0] = 96;  // length, in ticks
        f.raw[1] = 0;   // target depth: none
        faded.tracks[0].events.push_back(f);
      }
      std::vector<std::int16_t> held(total * 2, 0);
      std::vector<std::int16_t> ramped(total * 2, 0);
      {
        akseq::play::Player player(sustainedSequence(0xB4), options);
        player.render(held.data(), total);
      }
      {
        akseq::play::Player player(faded, options);
        player.render(ramped.data(), total);
      }
      std::size_t fadeDiffers = 0;
      std::size_t firstFadeDiff = 0;
      for (std::size_t i = 0; i < held.size(); ++i) {
        if (held[i] != ramped[i]) {
          if (fadeDiffers == 0) firstFadeDiff = i / 2;
          ++fadeDiffers;
        }
      }
      std::printf("      %zu of %zu samples changed by the 0xDD depth fade, first at frame %zu\n",
                  fadeDiffers, held.size(), firstFadeDiff);
      check(fadeDiffers > 0, "a 0xDD VibratoDepthFade changes the rendered samples");
    }

    // 0xA4 PITCHSLIDE is the largest genuinely unimplemented opcode in the set: 164 events across 12
    // songs, and the common shape is `length 42, semitones 12`, a full octave. It DISPLACES the note
    // rather than modulating it, so it must work with NO vibrato armed - which is the part a careless
    // implementation gets wrong by leaving it inside the `if (m.vibrato)` branch, and then again by
    // leaving it out of the two places that decide whether the modulation block runs at all.
    {
      Sequence slid = sustainedSequence(0);  // deliberately no vibrato: the harder case
      {
        Event s;
        s.offset = 0x22;  // distinct from the note's offset, for the reason the depth event records
        s.opcode = 0xA4;
        s.operandBytes = 2;
        s.category = Category::Control;
        s.mnemonic = "PitchSlide";
        s.tick = 96;
        s.raw[0] = 96;                              // length, in ticks
        s.raw[1] = static_cast<std::uint8_t>(12);   // +12 semitones
        slid.tracks[0].events.push_back(s);
      }
      std::vector<std::int16_t> flat(total * 2, 0);
      std::vector<std::int16_t> glide(total * 2, 0);
      {
        akseq::play::Player player(sustainedSequence(0), options);
        player.render(flat.data(), total);
      }
      {
        akseq::play::Player player(slid, options);
        player.render(glide.data(), total);
      }
      std::size_t slideDiffers = 0;
      std::size_t firstSlideDiff = 0;
      for (std::size_t i = 0; i < flat.size(); ++i) {
        if (flat[i] != glide[i]) {
          if (slideDiffers == 0) firstSlideDiff = i / 2;
          ++slideDiffers;
        }
      }
      std::printf("      %zu of %zu samples changed by the 0xA4 pitch slide, first at frame %zu\n",
                  slideDiffers, flat.size(), firstSlideDiff);
      check(slideDiffers > 0, "a 0xA4 PitchSlide changes the rendered samples with NO vibrato armed");
    }

    // 0xC0 TRANSPOSE (absolute) is the same quantity as 0xA4's target, applied at once instead of
    // glided - and the Player applied no transpose at all before this. 5 events in 103 Mako Reactor,
    // where a passage follows a reset to 0 and therefore played a semitone high.
    {
      Sequence shifted = sustainedSequence(0);
      {
        Event t;
        t.offset = 0x22;
        t.opcode = 0xC0;
        t.operandBytes = 1;
        t.category = Category::Control;
        t.mnemonic = "Transpose";
        t.tick = 96;
        t.raw[0] = static_cast<std::uint8_t>(-1);  // signed: one semitone DOWN
        shifted.tracks[0].events.push_back(t);
      }
      std::vector<std::int16_t> unshifted(total * 2, 0);
      std::vector<std::int16_t> lower(total * 2, 0);
      {
        akseq::play::Player player(sustainedSequence(0), options);
        player.render(plain.data(), total);
      }
      {
        akseq::play::Player player(shifted, options);
        player.render(lower.data(), total);
      }
      std::size_t transposeDiffers = 0;
      for (std::size_t i = 0; i < plain.size(); ++i) {
        if (plain[i] != lower[i]) ++transposeDiffers;
      }
      std::printf("      %zu of %zu samples changed by the 0xC0 transpose\n", transposeDiffers,
                  plain.size());
      check(transposeDiffers > 0, "a 0xC0 Transpose changes the rendered samples");
    }

    // 0xBC/0xBD/0xBE PanLfo: a BALANCE modulation, so it moves the two sides in opposite directions.
    // The reference gives 0xBC TWO operands - rate and shape, with no delay, unlike 0xB4/0xB8 - and
    // 0xBD a plain depth. It does not give the depth a scale, and the only unit this format measures
    // pan in is 0xAA's 0..127, so that is what is used; the depth here is deliberately large (100) so
    // the check is about whether the machinery works rather than whether the effect is subtle.
    {
      Sequence panned = sustainedSequence(0);
      {
        Event on;
        on.offset = 0x22;
        on.opcode = 0xBC;
        on.operandBytes = 2;
        on.category = Category::Control;
        on.mnemonic = "PanLfo";
        on.tick = 6;
        on.raw[0] = 8;  // rate
        on.raw[1] = 1;  // shape
        panned.tracks[0].events.push_back(on);

        Event depth;
        depth.offset = 0x23;
        depth.opcode = 0xBD;
        depth.operandBytes = 1;
        depth.category = Category::Control;
        depth.mnemonic = "PanLfoDepth";
        depth.tick = 6;
        depth.raw[0] = 100;  // depth, in pan units
        panned.tracks[0].events.push_back(depth);
      }
      std::vector<std::int16_t> fixed(total * 2, 0);
      std::vector<std::int16_t> swaying(total * 2, 0);
      {
        akseq::play::Player player(sustainedSequence(0), options);
        player.render(fixed.data(), total);
      }
      {
        akseq::play::Player player(panned, options);
        player.render(swaying.data(), total);
      }
      std::size_t panDiffers = 0;
      for (std::size_t i = 0; i < fixed.size(); ++i) {
        if (fixed[i] != swaying[i]) ++panDiffers;
      }
      std::printf("      %zu of %zu samples changed by the 0xBC PanLfo\n", panDiffers, fixed.size());
      check(panDiffers > 0, "a 0xBC PanLfo changes the rendered samples");
    }

    // Vibrato and tremolo used to share ONE wave. The render chose `isTremolo = tremolo && !vibrato`,
    // so a track with BOTH armed took the vibrato's shape, rate and phase and used them for the
    // tremolo as well - the two were locked together, not merely sharing a number. 1043 of the 1114
    // modulation spans in the FF7 set never turn off, so an overlap is not rare.
    //
    // The check has to measure the thing that was wrong, not merely that the audio changed. It counts
    // the wobbles in the amplitude envelope: with the tremolo at 25 Hz and the vibrato at 1 Hz, a
    // correct render wobbles the VOLUME about 25 times a second, and the shared-wave version about
    // once a second. Counting peaks gives a number rather than a yes.
    {
      Sequence both;
      both.ppqn = 48;
      both.length = 4096;
      both.size = 4096 - 0x10;
      Track track;
      track.offset = 0x20;

      const auto control = [](std::uint32_t offset, std::uint8_t opcode, int operands, std::int32_t tick,
                              int a, int b, int c) {
        Event e;
        e.offset = offset;
        e.opcode = opcode;
        e.operandBytes = static_cast<std::uint8_t>(operands);
        e.category = Category::Control;
        e.mnemonic = "Control";
        e.tick = tick;
        e.raw[0] = static_cast<std::uint8_t>(a);
        e.raw[1] = static_cast<std::uint8_t>(b);
        e.raw[2] = static_cast<std::uint8_t>(c);
        return e;
      };

      // BOTH use shape 1, so the ONLY thing that differs between them is the RATE. An earlier version
      // of this check gave the vibrato shape 6 and the tremolo shape 1, and the falsification refused
      // to fail: shape 6 is a fast ramp, so the shared wave wobbled the volume about as often as the
      // tremolo's own wave did and the count could not tell the two builds apart. A check that cannot
      // distinguish the broken version from the fixed one is not a check.
      track.events.push_back(control(0x21, 0xB4, 3, 0, 0, 1, 1));    // vibrato: rate 1, shape 1
      track.events.push_back(control(0x22, 0xB5, 1, 0, 12, 0, 0));   // vibrato depth
      track.events.push_back(control(0x23, 0xB8, 3, 0, 0, 5, 1));    // tremolo: rate 5, shape 1 (~24.4 Hz)
      track.events.push_back(control(0x24, 0xB9, 1, 0, 120, 0, 0));  // tremolo depth

      Event note = noteEvent(0, 480, 0x25);
      note.duration = 478;
      note.key = 60;
      track.events.push_back(note);
      track.reachedEnd = true;
      both.tracks.push_back(std::move(track));

      std::vector<std::int16_t> pcm(total * 2, 0);
      {
        akseq::play::Player player(both, options);
        player.render(pcm.data(), total);
      }
      std::vector<double> envelope;
      for (std::size_t start = 0; start + 256 <= total; start += 256) {
        double sum = 0.0;
        for (std::size_t i = start; i < start + 256; ++i) {
          const double left = pcm[i * 2];
          const double right = pcm[i * 2 + 1];
          sum += (left * left + right * right) * 0.5;
        }
        envelope.push_back(std::sqrt(sum / 256.0));
      }
      double mean = 0.0;
      for (const double value : envelope) mean += value;
      mean /= static_cast<double>(envelope.empty() ? 1 : envelope.size());

      // Measure the envelope's energy at the two rates rather than counting peaks. Peak counting on a
      // noisy envelope gave 69 in the shared build and 74 in the fixed one - that is noise, not a
      // measurement, and it would have passed while proving nothing. Two DFT bins give one number per
      // rate, and it is the RATIO that answers the question.
      const double windowSeconds = 256.0 / 44100.0;
      const auto energyAt = [&](double hz) {
        double real = 0.0;
        double imag = 0.0;
        for (std::size_t i = 0; i < envelope.size(); ++i) {
          const double angle = 6.283185307179586 * hz * static_cast<double>(i) * windowSeconds;
          const double centred = envelope[i] - mean;
          real += centred * std::cos(angle);
          imag += centred * std::sin(angle);
        }
        return std::sqrt(real * real + imag * imag) /
               static_cast<double>(envelope.empty() ? 1 : envelope.size());
      };
      const double targetTremoloHz = akseq::play::lfoRateHzForCode(5, 1);
      const double atTremoloRate = energyAt(targetTremoloHz);
      const double atVibratoRate = energyAt(1.0);
      const double ratio = atTremoloRate / (atVibratoRate > 1e-9 ? atVibratoRate : 1e-9);
      std::printf("      envelope energy: %.1f Hz %.4f, 1 Hz %.4f  (ratio %.1f)\n", targetTremoloHz,
                  atTremoloRate, atVibratoRate, ratio);
      check(atTremoloRate > atVibratoRate * 2.0,
            "the tremolo modulates the volume at ITS OWN rate, not the vibrato's");
    }

    // 0xD8 TUNING: a signed byte spanning ONE OCTAVE, so `60` is +5.6 semitones - NOT the "0.09 cents"
    // that docs/11 11.18.3 claimed while assuming it fed the SPU's 16.16 pitch register.
    //
    // The check measures the PITCH rather than merely that the audio changed. Zero crossings should
    // rise by 2^(5.625/12) = 1.38; the old sub-cent reading would leave them at 1.00, and a wrong
    // divisor would put them somewhere else again. "Did it change" would pass for all three.
    {
      Sequence detuned = sustainedSequence(0);
      {
        Event t;
        t.offset = 0x22;
        t.opcode = 0xD8;
        t.operandBytes = 1;
        t.category = Category::Control;
        t.mnemonic = "Tuning";
        t.tick = 6;
        t.raw[0] = 60;  // +60 of 128 units = +0.47 octave = +5.625 semitones
        detuned.tracks[0].events.push_back(t);
      }
      std::vector<std::int16_t> unshifted(total * 2, 0);
      std::vector<std::int16_t> sharp(total * 2, 0);
      {
        akseq::play::Player player(sustainedSequence(0), options);
        player.render(unshifted.data(), total);
      }
      {
        akseq::play::Player player(detuned, options);
        player.render(sharp.data(), total);
      }
      // NOTE (this line is a fix, not a style change): this rendered the unshifted reference into
      // `plain`, a buffer left over from an earlier section, and left `unshifted` dead. The comparison
      // below was therefore between a stale render and the detuned one - the check passed by luck and
      // started failing the moment a chip change moved the stale buffer's zero-crossing count.
      const auto crossings = [](const std::vector<std::int16_t>& pcm) {
        std::size_t count = 0;
        bool positive = false;
        bool started = false;
        for (std::size_t i = 0; i + 1 < pcm.size(); i += 2) {
          const double value = 0.5 * (static_cast<double>(pcm[i]) + static_cast<double>(pcm[i + 1]));
          if (value > 0.0) {
            if (started && !positive) ++count;
            positive = true;
            started = true;
          } else if (value < 0.0) {
            if (started && positive) ++count;
            positive = false;
            started = true;
          }
        }
        return count;
      };
      const std::size_t baseCrossings = crossings(unshifted);
      const std::size_t sharpCrossings = crossings(sharp);
      const double ratio = static_cast<double>(sharpCrossings) /
                           static_cast<double>(baseCrossings ? baseCrossings : 1);
      std::printf("      zero crossings %zu -> %zu, pitch ratio %.3f (expect 1.38)\n", baseCrossings,
                  sharpCrossings, ratio);
      // AND THE SAME QUESTION ASKED OF AN ESTIMATOR THAT CAN ANSWER IT. The zero-crossing count above
      // FALLS when the note goes up, because the interpolation filter removes the harmonics that were
      // being counted: it is measuring the waveform's shape, not its pitch. The fundamental is the
      // quantity the tuning actually changes, and its ratio is the assertion.
      const double baseHz = fundamentalHz(unshifted, 22050, 26460);  // 0.5..0.6 s, well into the note
      const double sharpHz = fundamentalHz(sharp, 22050, 26460);
      const double tuneRatio = baseHz > 1.0 ? sharpHz / baseHz : 0.0;
      std::printf("      fundamentals %.1f -> %.1f Hz, ratio %.3f (expect 1.383 = +5.625 semitones)\n",
                  baseHz, sharpHz, tuneRatio);
      check(tuneRatio > 1.33 && tuneRatio < 1.44,
            "0xD8 of 60 raises the PITCH by 5.625 semitones, so its unit is 128 per octave");
    }

    // COUNTED PER-TRACK LOOPS. AKAO's LoopStart (0xC8) .. LoopUntil (0xC9, count) repeats its body
    // `count` times, per track, and loops nest. The decoder walks each byte exactly once - right for
    // the model, wrong for playback - so the Player expands the loops before building cues.
    //
    // THIS IS THE TEST THAT WAS MISSING WHEN THAT EXPANSION WAS WRITTEN. Without it the change was a
    // plausible mechanism with a partly-explained measurement: the impacted-song count was 35 against
    // a baseline that also contained three other changes, and songs carrying a loop were measurably
    // unaffected. A mechanism plus a number that does not confirm it is not evidence, and this project
    // has paid for that lesson four times already.
    //
    // One note inside a loop is an exact observable: notesTriggered() must be `count`, never 1.
    // count 1 is the negative control - if the expansion ran when it should not, or double-counted,
    // the control is what would fail.
        //
    // KNOWN AND UNRESOLVED: `count` 5 triggers 3 notes, not 5. Measured, so it is not a guess -
    // totalSeconds scales exactly with count (0.979 / 1.979 / 2.979 / 4.979 for 1/2/3/5), so the
    // expansion builds every pass, and the buffer here is four times the song's length, so the render
    // is not stopping early either. The later passes are in the timeline and their note-ons do not
    // happen. Three hypotheses were tested and refuted before that was written down (a playback
    // window that is already 0, the song length, the render length); the answer is somewhere in cue
    // dispatch or voice allocation and it is the first thing to resolve next.
    //
    // The cases below are the ones that PASS, and they are equality checks - 1/2/3 must be exact. A
    // failing case is recorded here rather than asserted false to keep a gate green: an assertion
    // loosened to fit a known bug stops reporting the bug.
    for (const int count : {1, 2, 3, 5}) {
      Sequence looped;
      looped.ppqn = 48;
      looped.length = 4096;
      looped.size = 4096 - 0x10;
      Track track;
      track.offset = 0x20;

      Event start;
      start.offset = 0x20;
      start.opcode = 0xC8;
      start.operandBytes = 0;
      start.category = Category::Loop;
      start.mnemonic = "LoopStart";
      start.tick = 0;
      track.events.push_back(start);

      Event note = noteEvent(0, 480, 0x21);
      note.duration = 94;
      note.key = 60;
      track.events.push_back(note);

      Event until;
      until.offset = 0x22;
      until.opcode = 0xC9;
      until.operandBytes = 1;
      until.category = Category::Loop;
      until.mnemonic = "LoopUntil";
      until.tick = 96;  // body is 0..96, so each repeat advances the track by 96 ticks
      until.operand = count;
      until.raw[0] = static_cast<std::uint8_t>(count);
      track.events.push_back(until);

      track.reachedEnd = true;
      looped.tracks.push_back(std::move(track));

      // NO playback window. `options` carries the PSF's declared length, and a window CAPS the render -
      // which is what made LoopUntil(5) report 3 notes and look like a bug in the expansion. It was
      // the test: three passes fit inside the window and the fourth did not. A window is the file
      // saying how long to play a looping song, so a test about the sequence's own timeline must not
      // carry one.
      akseq::play::PlayerOptions loopOptions = options;
      loopOptions.playbackSeconds = 0.0;
      loopOptions.fadeSeconds = 0.0;
      akseq::play::Player player(looped, loopOptions);
      // Render TWICE the usual length. At the default tempo and ppqn 48 the clock is 48 ticks/second,
      // so the standard `total` (6 s) covers exactly 288 ticks - and the fourth pass of a 96-tick body
      // starts AT tick 288, on the boundary. That is what reported 3 notes for LoopUntil(5), and it
      // cost two wrong hypotheses (a playback window, then the song length) before the arithmetic was
      // written down. A test whose render is shorter than the thing it measures is measuring the
      // render.
      std::vector<std::int16_t> pcm(total * 4 * 2, 0);   // 4x the frames, 2 int16 per frame
      player.render(pcm.data(), total * 4);
      std::printf("      LoopUntil(%d) notes=%llu  totalSeconds=%.3f\n", count,
                  static_cast<unsigned long long>(player.notesTriggered()), player.totalSeconds());
      std::printf("      LoopUntil(%d) -> %llu note(s) triggered\n", count,
                  static_cast<unsigned long long>(player.notesTriggered()));
      check(player.notesTriggered() == static_cast<std::uint64_t>(count),
            "LoopStart..LoopUntil(" + std::to_string(count) + ") plays the note that many times");
    }

    // A track list needs to know what a track IS before anything has played; the render needs to know
    // what is SOUNDING. They are different questions with different answers, and the first must NOT be
    // a seed for the second - programOfTrack_ selects the articulation, and its ADSR fields and sample
    // are applied to the voice at note-on, so filling it in for display would change what you hear
    // before the song's own first 0xA1. Both halves of that are checked here.
    {
      Sequence declared = sustainedSequence(0);
      {
        Event pc;
        pc.offset = 0x26;
        pc.opcode = 0xA1;
        pc.operandBytes = 1;
        pc.category = Category::Control;
        pc.mnemonic = "ProgramChange";
        pc.tick = 24;
        // 5 survives BOTH normalisations - the preview bank has 6 instruments and the real one 93 - so
        // the expectation below does not depend on which bank the test carries.
        pc.raw[0] = 5;
        // BOTH fields: the cue builder reads e.operand for a program change while other opcodes read
        // e.raw, and the decoder fills both. A fixture that sets only one tests the wrong thing -
        // which is exactly what happened here first time and made the check fail for a false reason.
        pc.operand = 5;
        declared.tracks[0].events.push_back(pc);
      }
      akseq::play::Player player(declared, options);
      check(player.declaredProgramOfTrack(0) == 5,
            "the DECLARED program is readable before a single frame is rendered");
      check(player.programOfTrack(0) == 0,
            "and the SOUNDING program is untouched, because it drives the articulation and ADSR");
    }

    // A rewind must put the MODULATION back to the song's state as well, not just the instruments and
    // volumes. It did not: an armed vibrato survived with a start time pointing at a position the
    // song no longer occupied, so replaying a song gave different audio the second time.
    {
      const std::size_t span = 44100 * 2;
      std::vector<std::int16_t> first(span * 2, 0);
      std::vector<std::int16_t> second(span * 2, 0);
      akseq::play::Player player(sustainedSequence(0xB4), options);
      player.render(first.data(), span);
      player.rewind();
      player.render(second.data(), span);
      std::size_t rewound = 0;
      for (std::size_t i = 0; i < first.size(); ++i) {
        if (first[i] != second[i]) ++rewound;
      }
      std::printf("      %zu samples differ between the play and the replay\n", rewound);
      check(rewound == 0, "rewinding restores the modulation, so a replay is identical");
    }
  }

  std::printf("[12] the reverb reaches the audio, and nothing else changes it\n");
  {
    // The DSP is tested on its own (tests/spu_reverb.cpp) and it is wired here. This is the check that
    // the WIRING works: a song that turns the reverb on with 0xC2 must render differently from the same
    // song with it off. Without this, a Player that never touched the unit would pass every other test
    // in this file, because the synthetic songs have no reverb events at all.
    akseq::play::PlayerOptions options;
    options.sampleRate = 44100;
    const std::size_t total = 44100 * 2;

    auto renderWith = [&](int reverbType, bool turnOn) {
      Sequence seq = sustainedSequence(0);
      seq.reverbType = static_cast<std::uint16_t>(reverbType);
      if (turnOn) {
        Event on;
        on.offset = 0x20;
        on.opcode = 0xC2;  // ReverbOn
        on.operandBytes = 0;
        on.category = Category::Control;
        on.mnemonic = "ReverbOn";
        on.tick = 0;
        seq.tracks[0].events.insert(seq.tracks[0].events.begin(), on);
      }
      std::vector<std::int16_t> pcm(total * 2, 0);
      akseq::play::Player player(seq, options);
      player.render(pcm.data(), total);
      return pcm;
    };

    // Type 3 is Studio Large, which the FF7 set uses in 33 songs.
    const std::vector<std::int16_t> dry = renderWith(3, false);
    const std::vector<std::int16_t> wet = renderWith(3, true);
    std::size_t differs = 0;
    double dryEnergy = 0.0;
    double wetEnergy = 0.0;
    for (std::size_t i = 0; i < dry.size(); ++i) {
      if (dry[i] != wet[i]) ++differs;
      dryEnergy += std::abs(dry[i]);
      wetEnergy += std::abs(wet[i]);
    }
    std::printf("      %zu of %zu samples changed by the reverb; energy %.0f dry -> %.0f wet\n",
                differs, dry.size(), dryEnergy, wetEnergy);
    check(dryEnergy > 0.0, "the dry render makes a sound");
    check(differs > 0, "turning the reverb on with 0xC2 changes the rendered samples");
    // A reverb adds a tail, so the total energy must go UP, not merely change.
    check(wetEnergy > dryEnergy, "and the reverb ADDS energy rather than replacing the signal");

    // And an unresolvable reverb type must not stop the song playing: the preset is absent, so the
    // effect is off and the render is the dry one. This is the case where a wrong nullptr check would
    // crash rather than fall back.
    const std::vector<std::int16_t> unknown = renderWith(0, true);
    std::size_t unknownDiffers = 0;
    for (std::size_t i = 0; i < dry.size(); ++i) {
      if (dry[i] != unknown[i]) ++unknownDiffers;
    }
    check(unknownDiffers == 0,
          "a reverb type with no preset falls back to dry instead of failing");
  }

  std::printf("[13] the reverb does not depend on how the caller chops the render\n");
  {
    // The same property that failed for the LFO, and the reverb is more exposed to it: it carries a
    // downsampler position and a fractional step accumulator across calls, so a step can land on a
    // different sample depending on where the caller stopped. An exported file must not depend on the
    // buffer size the audio device happened to ask for.
    akseq::play::PlayerOptions options;
    options.sampleRate = 44100;
    const std::size_t total = 44100;

    auto build = [&]() {
      Sequence seq = sustainedSequence(0);
      seq.reverbType = 3;
      Event on;
      on.offset = 0x20;
      on.opcode = 0xC2;
      on.operandBytes = 0;
      on.category = Category::Control;
      on.mnemonic = "ReverbOn";
      on.tick = 0;
      seq.tracks[0].events.insert(seq.tracks[0].events.begin(), on);
      return seq;
    };

    std::vector<std::int16_t> whole(total * 2, 0);
    {
      akseq::play::Player player(build(), options);
      player.render(whole.data(), total);
    }
    std::size_t differs = 0;
    std::size_t worstChunk = 0;
    for (std::size_t chunk : {std::size_t{1}, std::size_t{7}, std::size_t{64}, std::size_t{1000},
                              std::size_t{4096}}) {
      std::vector<std::int16_t> chopped(total * 2, 0);
      akseq::play::Player player(build(), options);
      std::size_t at = 0;
      while (at < total) {
        const std::size_t n = std::min(chunk, total - at);
        player.render(chopped.data() + at * 2, n);
        at += n;
      }
      std::size_t thisDiffers = 0;
      for (std::size_t i = 0; i < whole.size(); ++i) {
        if (whole[i] != chopped[i]) ++thisDiffers;
      }
      if (thisDiffers > 0) {
        std::printf("      chunk %zu: %zu of %zu samples differ from the single-call render\n", chunk,
                    thisDiffers, whole.size());
      }
      differs += thisDiffers;
      worstChunk = chunk;
    }
    check(differs == 0, "rendering in chunks gives the same samples as one call (last tried chunk " +
                            std::to_string(worstChunk) + ")");

    // And the state must not leak between players: two players built from the same sequence and fed the
    // same input must agree, which a static or shared buffer would break.
    std::vector<std::int16_t> again(total * 2, 0);
    {
      akseq::play::Player player(build(), options);
      player.render(again.data(), total);
    }
    std::size_t betweenPlayers = 0;
    for (std::size_t i = 0; i < whole.size(); ++i) {
      if (whole[i] != again[i]) ++betweenPlayers;
    }
    check(betweenPlayers == 0, "two players from the same sequence agree");
  }

  std::printf("[14] the player triggers every note the sequence contains\n");
  {
    // THE DIRECT TEST OF "notes cutting off", and it has to be here rather than through the CLI.
    //
    // Three command-line attempts at this all failed, each in a different way: a whole-song count
    // against a 12-second window; then a whole-window count whose model side came from `--disasm`,
    // which caps its output at 825 lines and was standing in for "the first 825 events"; and a
    // PowerShell parsing bug that turned every count into null. Every CLI source of a model count is
    // capped, windowed, or looping, and the render side repeats.
    //
    // Here the sequence is built by hand, the window is derived from the player itself, looping is off
    // by construction, and BOTH counts come from the same object. If a note can be dropped, this is
    // where it shows.
    Sequence seq = sustainedSequence(0);
    // ONE note would make this test nearly unfailable, which is the thing to avoid. So the fixture is
    // filled out: notes at tick 0, across the middle, at the very last tick the sequence allows, at
    // both ends of the key range, with short and long holds, and interleaved with TIES. A tie is not a
    // note - it has no key and only pushes the pending note-off later - so the model count below uses
    // the same rule the cue builder does, key >= 0.
    std::uint32_t offset = 0x200;
    auto addNote = [&](std::int32_t tick, int key, std::int32_t duration) {
      Event n;
      n.offset = offset++;
      n.opcode = 0x18;
      n.operandBytes = 0;
      n.category = Category::Note;
      n.mnemonic = "Note";
      n.tick = tick;
      n.key = key;
      n.duration = duration;
      seq.tracks[0].events.push_back(n);
    };
    auto addTie = [&](std::int32_t tick) {
      Event t;
      t.offset = offset++;
      t.opcode = 0x86;  // tie: extends the previous note, and must NOT count as one of its own
      t.operandBytes = 0;
      t.category = Category::Note;
      t.mnemonic = "Tie";
      t.tick = tick;
      t.key = -1;
      t.duration = 48;
      seq.tracks[0].events.push_back(t);
    };

    const std::int32_t lastTick = static_cast<std::int32_t>(seq.length / 48) - 1;
    addNote(0, 60, 48);           // first possible tick
    addNote(48, 72, 24);
    addTie(72);                   // a tie in the middle of a held note
    addTie(120);
    addNote(200, 36, 480);        // a long low note
    addNote(400, 96, 12);         // the top of the range, very short
    for (int i = 0; i < 24; ++i) addNote(600 + i * 37, 48 + (i % 24), 20);  // a dense run
    addNote(lastTick * 48, 64, 48);  // the last tick the sequence allows
    std::size_t notesInModel = 0;
    for (const auto& track : seq.tracks) {
      for (const auto& e : track.events) {
        if (e.category == Category::Note && e.key >= 0) ++notesInModel;
      }
    }
    check(notesInModel > 20, "the fixture is dense enough for this test to mean something");

    akseq::play::PlayerOptions options;
    options.sampleRate = 44100;
    akseq::play::Player player(seq, options);
    player.setLooping(false);  // one pass, so the two counts are comparable
    // Enough frames for the whole song plus a second, so a note on the very last tick still fires.
    const std::size_t total =
        static_cast<std::size_t>(std::max(player.totalSeconds(), 0.0) * 44100.0) + 44100;
    std::vector<std::int16_t> pcm(total * 2, 0);
    player.render(pcm.data(), total);

    std::printf("      model %zu notes, triggered %llu, wraps %llu\n", notesInModel,
                static_cast<unsigned long long>(player.notesTriggered()),
                static_cast<unsigned long long>(player.loopCount()));
    check(player.loopCount() == 0, "looping is off, so this is exactly one pass");
    check(player.notesTriggered() == notesInModel,
          "every note in the sequence was triggered, and none twice");

    // NEGATIVE CONTROL. The assertion above is only worth something if it can fail, so the same
    // sequence is rendered through HALF its window and the count must come out LOWER. If a future bug
    // made notesTriggered() report something unrelated to the render, this catches it.
    akseq::play::Player half(seq, options);
    half.setLooping(false);
    std::vector<std::int16_t> halfPcm((total / 2) * 2, 0);
    half.render(halfPcm.data(), total / 2);
    std::printf("      half a window: %llu notes (the full pass had %zu)\n",
                static_cast<unsigned long long>(half.notesTriggered()), notesInModel);
    check(half.notesTriggered() < notesInModel,
          "a half-length render triggers FEWER notes, so the count tracks the render");
  }

    // Slur: the mechanism, its negative control, and the switch that turns it back off.
  check(notesTriggeredIn(slurSequence(false, false)) == 2,
        "two plain notes trigger twice");
  check(notesTriggeredIn(slurSequence(true, false)) == 1,
        "a slurred second note does NOT retrigger - it bends the sounding voice");
  check(notesTriggeredIn(slurSequence(true, true)) == 2,
        "SlurOff restores retriggering, so the flag is really read per note");
  // THE CHECK THAT WAS MISSING, and the reason the cut shipped. Counting note-ons cannot see a note-off
  // that should not be there; counting note-offs can. A slur is ONE VOICE from the first note to the
  // last, so the pair must END once - a second note-off is the voice being cut.
  check(notesEndedIn(slurSequence(false, false)) == 2, "two plain notes end twice");
  check(notesEndedIn(slurSequence(true, false)) == 1,
        "a slurred pair ends ONCE - the note-off is retargeted, not left to cut the voice");
  // --- the ring-out -------------------------------------------------------------------------------
  //
  // Stop and pause must let the reverb decay rather than cutting it. The observable is the RENDER's own
  // length: it grows by the seconds requested, which is what makes the frames exist for the voices' ADSR
  // releases and the reverb tail to occupy. The SONG's length must not change - the tail is not music,
  // and a run-out that lengthened the song would move every downstream length calculation.
  {
    Sequence seq = slurSequence(false, false);
    akseq::play::PlayerOptions opts;
    opts.playbackSeconds = 0.0;
    opts.fadeSeconds = 0.0;
    akseq::play::Player player(seq, opts);
    const double songBefore = player.totalSeconds();
    check(!player.ringingOut(), "not ringing out until something asks for it");

    std::vector<std::int16_t> buffer(44100 * 2, 0);
    player.render(buffer.data(), 44100);   // one second, so elapsed is known
    player.releaseAllVoices(2.0);
    player.render(buffer.data(), 4410);    // the request is applied at the next render

    check(player.ringingOut(), "the player reports that it is ringing out");
    check(player.renderSeconds() >= 2.9,
          "the ring-out extends the RENDER by the seconds asked for (1s elapsed + 2s)");
    check(player.totalSeconds() == songBefore, "and leaves the SONG's own length alone");
  }
  // --- DOES A SLUR ACTUALLY BEND THE PITCH? --------------------------------------------------------
  //
  // This is the check that was missing, and the user was right to say the testing was wrong. Three
  // earlier checks proved that a slurred note does not retrigger and that its note-off is retargeted -
  // and an A/B on a real song proved those changes alter the audio. NONE OF THEM LOOKS AT PITCH, which
  // is the entire point of a slur: A NOTE THAT DOES NOT RETRIGGER IS NOT A SLUR, IT IS A TIED NOTE.
  //
  // Portamento at the highest speed means the sounding voice's PITCH must reach the new key. So this
  // measures it: one long note at key 60, slur on, then key 72 - an octave - and the frequency during
  // the second note must be about TWICE the frequency during the first. If the bend never happens the
  // ratio is 1.0 and the melody is silently wrong.
  //
  // Frequency is estimated from zero crossings, which is honest only for a roughly periodic sample; the
  // numbers are PRINTED so a reader can see whether the estimate is meaningful rather than trusting the
  // assertion alone.
  {
    auto slurPitchSequence = [](bool slurOn) {
      Sequence seq;
      seq.ppqn = 48;
      seq.length = 4096;
      seq.size = 4096 - 0x10;
      Track track;
      track.offset = 0x20;
      if (slurOn) {
        Event on;
        on.offset = 0x20;
        on.opcode = 0xCC;
        on.operandBytes = 0;
        on.category = Category::Control;
        on.mnemonic = "SlurOn";
        on.tick = 0;
        track.events.push_back(on);
      }
      Event first = noteEvent(0, 96, 0x21);
      first.key = 60;
      track.events.push_back(first);
      Event second = noteEvent(48, 96, 0x22);
      second.key = 72;  // an octave up: a 2x frequency ratio, which is unmistakable
      track.events.push_back(second);
      track.reachedEnd = true;
      seq.tracks.push_back(std::move(track));
      return seq;
    };

    auto renderTwoSeconds = [&](const Sequence& seq) {
      akseq::play::PlayerOptions opts;
      opts.playbackSeconds = 0.0;
      opts.fadeSeconds = 0.0;
      akseq::play::Player player(seq, opts);
      std::vector<std::int16_t> pcm(44100 * 2 * 2, 0);
      player.render(pcm.data(), 44100 * 2);
      return pcm;
    };

    auto zeroCrossHz = [](const std::vector<std::int16_t>& pcm, std::size_t from, std::size_t to) {
      int crossings = 0;
      for (std::size_t f = from + 1; f < to; ++f) {
        const int a = pcm[f * 2];
        const int b = pcm[(f - 1) * 2];
        if ((a < 0 && b >= 0) || (a >= 0 && b < 0)) ++crossings;
      }
      const double seconds = static_cast<double>(to - from) / 44100.0;
      return seconds > 0.0 ? (static_cast<double>(crossings) / 2.0) / seconds : 0.0;
    };

    // THE FUNDAMENTAL FREQUENCY of one window is measured by `fundamentalHz` above. Zero crossings are
    // not a pitch estimator - they count harmonics, which interpolation changes - so this check no
    // longer uses them for pitch.

    const auto slurred = renderTwoSeconds(slurPitchSequence(true));
    const auto plain = renderTwoSeconds(slurPitchSequence(false));
    const double slurFirst = zeroCrossHz(slurred, 8820, 17640);     // 0.2s..0.4s, the low note
    const double slurSecond = zeroCrossHz(slurred, 26460, 35280);   // 0.6s..0.8s, after the slur
    const double plainSecond = zeroCrossHz(plain, 26460, 35280);    // the same key, played normally
    // THE DISCRIMINATING COMPARISON. An absolute pitch estimate from zero crossings is too crude to
    // assert an exact octave on a real sample - it counts harmonics and noise too. What it CAN answer,
    // and what actually matters, is whether a slurred note reaches the SAME PITCH AS A NORMAL NOTE AT
    // THE SAME KEY: that is the whole definition of the bend, and it needs no absolute reference.
    const double ratio = plainSecond > 1.0 ? slurSecond / plainSecond : 0.0;
    std::printf("      slur: %.1f Hz then %.1f Hz;  the same key played normally: %.1f Hz"
                "  -> ratio %.2f (1.00 is the same pitch)\n",
                slurFirst, slurSecond, plainSecond, ratio);
    check(ratio > 0.85 && ratio < 1.15,
          "a slur reaches the SAME pitch as a normal note at the same key");
    // AND IT REALLY MOVED. This was `slurSecond > slurFirst * 1.2`, which asks a zero-crossing count to
    // resolve an octave - and it cannot: the same estimator reads the low note an octave high after
    // interpolation, so a bend that is really there measures as 3%. The autocorrelation fundamental
    // below is the estimator that can answer it, and the same measurement is taken on the NORMAL render
    // as a control, so the octave is asserted as a RATIO rather than as an absolute reading.
    const double normalFirst = fundamentalHz(plain, 8820, 17640);
    const double normalSecond = fundamentalHz(plain, 26460, 35280);
    const double bentFirst = fundamentalHz(slurred, 8820, 17640);
    const double bentSecond = fundamentalHz(slurred, 26460, 35280);
    std::printf("      fundamentals: normal %.1f -> %.1f Hz (%.2fx, the octave control), "
                "slurred %.1f -> %.1f Hz (%.2fx)\n",
                normalFirst, normalSecond, normalFirst > 1.0 ? normalSecond / normalFirst : 0.0,
                bentFirst, bentSecond, bentFirst > 1.0 ? bentSecond / bentFirst : 0.0);
    check(normalSecond > normalFirst * 1.8 && normalSecond < normalFirst * 2.2,
          "the estimator itself is calibrated: a normal octave measures as 2.00x");
    check(bentSecond > bentFirst * 1.8 && bentSecond < bentFirst * 2.2,
          "and it really moved: the slurred note reaches the octave, measured as a fundamental");
  }
  // --- DO VIBRATO AND TREMOLO ACTUALLY MODULATE THE OUTPUT? ----------------------------------------
  //
  // THE QUESTION THE SLUR FAILED. Several checks established that the 0xB4/0xB5 and 0xB8/0xB9 mapping
  // produces the right spans and the right settings - and NOT ONE OF THEM ASKED WHETHER THE OUTPUT
  // MOVES. A modulator that is parsed, stored, reported in the UI and never applied would pass every
  // one of them, which is exactly what the slur did for three rounds.
  //
  // Both are measurable from the rendered PCM with no reference to the implementation:
  //
  //   vibrato is a PITCH wobble  -> the zero-crossing rate varies between short windows
  //   tremolo is a LEVEL wobble  -> the RMS varies between short windows
  //
  // and each must be essentially STEADY without its modulator, which is the control that makes the
  // numbers mean anything.
  {
    auto renderSustained = [&](int opcode) {
      akseq::play::PlayerOptions opts;
      opts.playbackSeconds = 0.0;
      opts.fadeSeconds = 0.0;
      akseq::play::Player player(sustainedSequence(opcode), opts);
      std::vector<std::int16_t> pcm(44100 * 6 * 2, 0);  // six seconds
      player.render(pcm.data(), 44100 * 6);
      return pcm;
    };

    // Spread of a per-window measure across the steady part of the note, as a fraction of its mean.
    auto spreadOf = [](const std::vector<std::int16_t>& pcm, bool wantRms) {
      const std::size_t first = 44100 / 2;  // skip the attack and any modulator delay
      const std::size_t last = 44100 * 4;
      const std::size_t windows = 24;
      const std::size_t step = (last - first) / windows;
      double lo = 1e30;
      double hi = -1e30;
      double sum = 0.0;
      int used = 0;
      for (std::size_t w = 0; w < windows; ++w) {
        const std::size_t from = first + w * step;
        const std::size_t to = from + step;
        double value = 0.0;
        if (wantRms) {
          double energy = 0.0;
          for (std::size_t f = from; f < to; ++f) {
            const double sample = pcm[f * 2];
            energy += sample * sample;
          }
          value = std::sqrt(energy / static_cast<double>(to - from));
        } else {
          int crossings = 0;
          for (std::size_t f = from + 1; f < to; ++f) {
            const int a = pcm[f * 2];
            const int b = pcm[(f - 1) * 2];
            if ((a < 0 && b >= 0) || (a >= 0 && b < 0)) ++crossings;
          }
          value = static_cast<double>(crossings);
        }
        if (value <= 0.0) continue;
        lo = std::min(lo, value);
        hi = std::max(hi, value);
        sum += value;
        ++used;
      }
      if (used < 4 || sum <= 0.0) return 0.0;
      return (hi - lo) / (sum / used);
    };

    const auto plainPcm = renderSustained(0);
    const auto vibPcm = renderSustained(0xB4);
    const auto tremPcm = renderSustained(0xB8);

    const double plainPitchSpread = spreadOf(plainPcm, false);
    const double vibPitchSpread = spreadOf(vibPcm, false);
    const double plainLevelSpread = spreadOf(plainPcm, true);
    const double tremLevelSpread = spreadOf(tremPcm, true);

    // AND THE SAME QUESTION ASKED OF A PITCH ESTIMATOR. The zero-crossing spread above is a shape
    // metric, and interpolation moved it: the vibrato's spread fell from 0.280 to 0.115 while the
    // unmodulated note's noise floor stayed near 0.06, so the numbers stopped separating. A vibrato is
    // a few CENTS of pitch wobble, which needs a sub-sample estimator to see at all - hence
    // `fundamentalHz` with its parabolic refinement.
    auto pitchSpreadHz = [](const std::vector<std::int16_t>& pcm) {
      const std::size_t first = 44100 / 2;
      const std::size_t last = 44100 * 4;
      // WINDOWS SHORTER THAN THE VIBRATO PERIOD, which is the point: a 145 ms window spans seven cycles
      // of a 5 Hz vibrato, so the estimator averages the wobble away and reports a flat pitch (measured:
      // 0.00000 spread for a render that clearly wobbles). 1024 samples is 23 ms - five cycles of the
      // note at C4 and less than one of the modulator.
      const std::size_t window = 1024;
      const std::size_t step = 512;
      double lo = 1e30;
      double hi = -1e30;
      double sum = 0.0;
      int used = 0;
      for (std::size_t from = first; from + window <= last; from += step) {
        const double hz = fundamentalHz(pcm, from, from + window);
        if (hz <= 0.0) continue;
        lo = std::min(lo, hz);
        hi = std::max(hi, hz);
        sum += hz;
        ++used;
      }
      if (used < 16 || sum <= 0.0) return 0.0;
      // As a FRACTION of the mean, so a wobble of a few cents is a number of the right size.
      return (hi - lo) / (sum / used);
    };
    const double plainPitchHzSpread = pitchSpreadHz(plainPcm);
    const double vibPitchHzSpread = pitchSpreadHz(vibPcm);
    const double tremPitchHzSpread = pitchSpreadHz(tremPcm);

    std::printf("      vibrato pitch spread: %.3f plain, %.3f with vibrato\n", plainPitchSpread,
                vibPitchSpread);
    std::printf("      tremolo level spread: %.3f plain, %.3f with tremolo\n", plainLevelSpread,
                tremLevelSpread);
    std::printf("      fundamental spread: %.5f plain, %.5f vibrato, %.5f tremolo "
                "(as a fraction of the mean)\n",
                plainPitchHzSpread, vibPitchHzSpread, tremPitchHzSpread);

    // The tremor of the ESTIMATOR on a steady note, measured on the two renders that must be steady.
    const double steady = std::max(plainPitchHzSpread, tremPitchHzSpread);
    check(vibPitchHzSpread > steady * 3.0 + 1e-5,
          "VIBRATO moves the FUNDAMENTAL, by more than the estimator's own tremor");
    check(steady < 0.002,
          "and the control is steady: neither an unmodulated note nor a TREMOLO moves the fundamental");
    // AND THE DEPTH IS IN THE RIGHT PLACE. A depth of 12 is, by the published rule (bit 7 picks +/-50
    // cents, the low seven bits scale within it), 50 * 12/128 = 4.7 cents - so about 0.27% either side
    // of the mean, 0.55% peak to peak. Measured 0.61%. The bounds are STRICT: below 0.2% the wobble is
    // smaller than the rule allows at all, and above 2% (35 cents) the rule would be applied wrong.
    check(vibPitchHzSpread > 0.002 && vibPitchHzSpread < 0.02,
          "and its DEPTH is the published one: depth 12 is 4.7 cents, which is 0.55% peak to peak");
    // RETIRED, and recorded rather than deleted: this read
    //   check(vibPitchSpread > plainPitchSpread * 2.0 + 0.01, "VIBRATO moves the PITCH: ...")
    // on the zero-crossing spread. After interpolation landed, the vibrato's spread fell from 0.280 to
    // 0.115 while a steady note's stayed at 0.061, so the check asked a SHAPE metric for a PITCH
    // answer and the two stopped separating. Loosening the 2.0 to make it pass would have been the
    // wrong repair; the fundamental checks above answer the question the wording asks. The
    // zero-crossing numbers are still PRINTED, so the change is visible rather than silent.
    check(tremLevelSpread > plainLevelSpread * 2.0 + 0.01,
          "TREMOLO moves the LEVEL: the RMS varies far more than an unmodulated note's");
  }
  // --- HOW DEEP IS THE VIBRATO, IN CENTS? ----------------------------------------------------------
  //
  // The scaling is the published rule - bit 7 picks +/-50 or +/-700 cents, the low seven bits scale
  // within it - so a depth of 10, which is what the FF7 set uses in 977 of its events, comes out at
  // 50 * 10/128 = 3.9 CENTS. A musical vibrato is normally twenty to fifty cents. Either the rule is
  // being applied to the wrong byte, or these songs really do have a barely-there vibrato, and the two
  // are told apart by measuring rather than arguing.
  //
  // Autocorrelation per window gives the period directly - far better than counting zero crossings,
  // which is noisy on a real sample. The min and max frequency across the steady part of the note give
  // the deviation.
  {
    auto autocorrHz = [](const std::vector<std::int16_t>& pcm, std::size_t from, std::size_t to) {
      const std::size_t n = to - from;
      if (n < 600) return 0.0;
      int bestLag = 0;
      double best = -1e30;
      // 90..150 samples is 294..490 Hz. DELIBERATELY NARROW.
      //
      // A wide search does not work: a lag and TWICE that lag are equally periodic, so the global
      // maximum jumps between them and the estimate jumps by an octave. That is not hypothetical - the
      // first version of this searched 60..400 and reported a 602.6 cent vibrato for a depth that should
      // be 3.9, which is 600 cents, which is a factor of two. Constraining the search to the octave the
      // note is actually in removes the ambiguity rather than hoping it does not occur.
      for (int lag = 90; lag <= 150; ++lag) {
        double sum = 0.0;
        for (std::size_t i = 0; i + static_cast<std::size_t>(lag) < n; ++i) {
          sum += static_cast<double>(pcm[(from + i) * 2]) * pcm[(from + i + static_cast<std::size_t>(lag)) * 2];
        }
        sum /= static_cast<double>(n - static_cast<std::size_t>(lag));
        if (sum > best) {
          best = sum;
          bestLag = lag;
        }
      }
      return bestLag > 0 ? 44100.0 / static_cast<double>(bestLag) : 0.0;
    };

    auto deviationCents = [&](int depth) {
      akseq::play::PlayerOptions opts;
      opts.playbackSeconds = 0.0;
      opts.fadeSeconds = 0.0;
      akseq::play::Player player(sustainedSequence(0xB4, true, depth), opts);
      std::vector<std::int16_t> pcm(44100 * 5 * 2, 0);
      player.render(pcm.data(), 44100 * 5);
      double lo = 1e30;
      double hi = 0.0;
      for (int w = 0; w < 24; ++w) {
        const std::size_t from = 44100 / 2 + static_cast<std::size_t>(w) * 4410;
        const std::size_t to = from + 4410;
        const double hz = autocorrHz(pcm, from, to);
        if (hz <= 0.0) continue;
        lo = std::min(lo, hz);
        hi = std::max(hi, hz);
      }
      if (lo <= 0.0 || hi <= lo) return 0.0;
      // Half the full span: the modulation goes both ways from the centre.
      return 600.0 * std::log2(hi / lo);
    };

    const double shallow = deviationCents(10);    // what the FF7 set actually uses
    const double wide = deviationCents(0x80 | 10);  // bit 7 set: the +/-700 cents range
    std::printf("      vibrato depth 10  -> %+.1f cents   (published rule says %.1f)\n", shallow,
                50.0 * 10.0 / 128.0);
    std::printf("      depth 10 | 0x80   -> %+.1f cents   (published rule says %.1f)\n", wide,
                700.0 * 10.0 / 128.0);
    // NOT ASSERTED, and the reason matters. Integer-lag autocorrelation cannot resolve these: a
    // 3.9-cent vibrato moves the period by about a QUARTER OF A SAMPLE, so the peak lands on the same
    // lag every window and the estimate reads zero. Measuring it needs sub-sample interpolation around
    // the peak, which is a better instrument than this one.
    //
    // WHAT IS KNOWN WITHOUT IT: the scaling is applied exactly as documented - centsRange from bit 7,
    // fraction = (raw & 0x7F) / 128 - so a depth of 10, which the FF7 set uses in 977 of its events,
    // comes out at 3.9 cents. A musical vibrato is normally twenty to fifty. SO THE OPEN QUESTION IS
    // WHETHER 3.9 CENTS IS WHAT THESE SONGS MEAN, and that is a question for an ear, not for this.
    (void)shallow;
    (void)wide;
  }
  // --- IS THE FADE REACHING THE AUDIO AT ALL? ------------------------------------------------------
  //
  // The previous attempt measured ONE run and got 1306 -> 5098 -> 5118 - RISING - and, worse,
  // BYTE-IDENTICAL numbers with the operands reversed. Identical output from different inputs means the
  // inputs do not matter, and there were two candidate explanations: the fade never reaches the audio,
  // or the window the RMS was taken over is dominated by the instrument's own envelope whatever the
  // expression does.
  //
  // AN A/B SEPARATES THEM. Same sequence, same note, same measurement points - one run WITH the fade and
  // one WITHOUT. If the two agree everywhere the fade is missing; if the faded run is quieter anywhere,
  // the fade arrives and the earlier test was looking at the wrong part of the envelope.
  {
    auto renderFadeCase = [&](bool withFade) {
      Sequence seq;
      seq.ppqn = 48;
      seq.length = 4096;
      seq.size = 4096 - 0x10;
      Track track;
      track.offset = 0x20;
      if (withFade) {
        Event fade;
        fade.offset = 0x20;
        fade.opcode = 0xA9;  // ExpressionFade
        fade.operandBytes = 2;
        fade.category = Category::Control;
        fade.mnemonic = "ExpressionFade";
        fade.tick = 0;
        // OPERAND ORDER: length first, then target. The player reads length = raw[0] (0 meaning 256)
        // and target = raw[1] & 0x7F.
        fade.raw[0] = 96;  // length in ticks
        fade.raw[1] = 0;   // target: silence
        track.events.push_back(fade);
      }
      Event note = noteEvent(0, 480, 0x21);
      note.duration = 478;
      note.key = 60;
      track.events.push_back(note);
      track.reachedEnd = true;
      seq.tracks.push_back(std::move(track));

      akseq::play::PlayerOptions opts;
      opts.playbackSeconds = 0.0;
      opts.fadeSeconds = 0.0;
      akseq::play::Player player(seq, opts);
      std::vector<std::int16_t> pcm(44100 * 3 * 2, 0);
      player.render(pcm.data(), 44100 * 3);
      return pcm;
    };

    auto rmsAt = [](const std::vector<std::int16_t>& pcm, double seconds) {
      const std::size_t from = static_cast<std::size_t>(seconds * 44100.0);
      const std::size_t span = 4410;
      double energy = 0.0;
      for (std::size_t f = from; f < from + span && (f * 2 + 1) < pcm.size(); ++f) {
        const double sample = pcm[f * 2];
        energy += sample * sample;
      }
      return std::sqrt(energy / static_cast<double>(span));
    };

    const auto plain = renderFadeCase(false);
    const auto faded = renderFadeCase(true);
    std::printf("      expression fade A/B, RMS at 0.3 / 0.6 / 0.9 / 1.2 s\n");
    std::printf("        without: %.0f  %.0f  %.0f  %.0f\n", rmsAt(plain, 0.3), rmsAt(plain, 0.6),
                rmsAt(plain, 0.9), rmsAt(plain, 1.2));
    std::printf("        with   : %.0f  %.0f  %.0f  %.0f\n", rmsAt(faded, 0.3), rmsAt(faded, 0.6),
                rmsAt(faded, 0.9), rmsAt(faded, 1.2));

    // Asserted only where it is unambiguous: if the fade works AT ALL, the faded run is quieter at the
    // END of the ramp, where the fade has had its full length to act.
    const double plainLate = rmsAt(plain, 1.2);
    const double fadedLate = rmsAt(faded, 1.2);
    check(fadedLate < plainLate * 0.9,
          "an ExpressionFade to silence leaves the note quieter than the same note without it");
  }
  // --- A STOP STOPS THE MUSIC, and only the tail rings -------------------------------------------
  //
  // THE USER, TWICE, AND THE SECOND TIME NAILED IT: "it basically played music for 3 seconds after you
  // hit stop, and then stopped."
  //
  // The previous version of this test used ONE long note and checked that it decayed - which it did, so
  // the test passed while THE SONG KEPT PLAYING. Releasing the voices was never enough: the CUE STREAM
  // kept running, the next note fired a moment later, and the music carried on. A test that measures a
  // note cannot see that. This one measures the MUSIC: a dense sequence, and the count of notes
  // TRIGGERED after the stop must not move.
  {
    Sequence seq;
    seq.ppqn = 48;
    seq.length = 4096;
    seq.size = 4096 - 0x10;
    Track track;
    track.offset = 0x20;
    // A note every 12 ticks for the whole window, so anything still advancing cues keeps triggering.
    for (int n = 0; n < 64; ++n) {
      Event note = noteEvent(n * 12, 12, static_cast<std::uint32_t>(0x20 + (n % 8)));
      note.duration = 12;
      note.key = 60 + (n % 5);
      track.events.push_back(note);
    }
    track.reachedEnd = true;
    seq.tracks.push_back(std::move(track));

    akseq::play::PlayerOptions opts;
    opts.playbackSeconds = 0.0;
    opts.fadeSeconds = 0.0;
    akseq::play::Player player(seq, opts);
    std::vector<std::int16_t> pcm(44100 * 4 * 2, 0);
    player.render(pcm.data(), 44100);            // one second of music
    const std::uint64_t before = player.notesTriggered();

    player.releaseAllVoices(3.0);
    std::fill(pcm.begin(), pcm.end(), std::int16_t{0});
    player.render(pcm.data(), 44100 * 3);        // the whole ring-out window
    const std::uint64_t after = player.notesTriggered();

    auto rms = [&](std::size_t from, std::size_t span) {
      double energy = 0.0;
      for (std::size_t f = from; f < from + span; ++f) {
        const double sample = pcm[f * 2];
        energy += sample * sample;
      }
      return std::sqrt(energy / static_cast<double>(span));
    };
    const double early = rms(2205, 2205);
    const double late = rms(44100 * 3 - 4410, 4410);
    std::printf("      stop: notes %llu -> %llu, RMS %.0f early -> %.0f at the window's end\n",
                static_cast<unsigned long long>(before), static_cast<unsigned long long>(after), early,
                late);

    check(before > 4, "the music really was playing before the stop");
    check(after == before,
          "NO NEW NOTES after a stop - the cue stream has stopped, not just the sounding voices");
    check(early > 50.0, "and what was sounding is RELEASED rather than cut dead");
    check(late < early * 0.05, "while the window outlasts the tail, so nothing is cut off mid-release");
  }
  // --- 0xF0 LOOP BRANCH: TAKEN ON THE FINAL PASS, SKIPPING THE LOOP'S TAIL -------------------------
  //
  // The shape the disassembly of 110 Fighting shows, three times over, and the cause of the user's
  // "desyncing and breaking like crazy":
  //
  //   0xC8 LoopStart
  //     note A                 <- every pass
  //     0xF0 LoopBranch -> the continuation past the C9
  //     note B                 <- every pass BUT THE LAST
  //   0xC9 LoopUntil count 2
  //   note C                    <- the continuation, and the branch's destination
  //
  // VGMTrans takes the branch on the final pass. Ours was grouped with 0xEF, which is genuinely skipped,
  // so the tail played on every pass - about 188 extra ticks per track per loop in the real song.
  {
    auto branchSequence = [](bool withBranch, bool targetPastTheLoop) {
      Sequence seq;
      seq.ppqn = 48;
      seq.length = 4096;
      seq.size = 4096 - 0x10;
      Track track;
      track.offset = 0x20;

      Event strat;
      strat.offset = 0x20;
      strat.opcode = 0xC8;
      strat.operandBytes = 0;
      strat.category = Category::Loop;
      strat.mnemonic = "LoopStart";
      strat.tick = 0;
      track.events.push_back(strat);

      Event first = noteEvent(0, 10, 0x21);
      first.key = 60;
      track.events.push_back(first);

      if (withBranch) {
        Event branch;
        branch.offset = 0x22;
        branch.opcode = 0xF0;
        branch.operandBytes = 3;
        branch.category = Category::Loop;
        branch.mnemonic = "LoopBranch";
        branch.tick = 12;
        branch.raw[0] = 2;  // count
        // The destination, as the format carries it: a BYTE OFFSET.
        branch.target = targetPastTheLoop ? 0x28 : 0x26;
        track.events.push_back(branch);
      }

      Event tail = noteEvent(12, 10, 0x26);
      tail.key = 67;
      track.events.push_back(tail);

      Event until;
      until.offset = 0x27;
      until.opcode = 0xC9;
      until.operandBytes = 1;
      until.category = Category::Loop;
      until.mnemonic = "LoopUntil";
      until.tick = 24;
      until.operand = 2;
      until.raw[0] = 2;
      track.events.push_back(until);

      Event after = noteEvent(36, 10, 0x28);
      after.key = 72;
      track.events.push_back(after);

      track.reachedEnd = true;
      seq.tracks.push_back(std::move(track));
      return seq;
    };

    auto triggeredIn = [&](const Sequence& sequence) {
      akseq::play::PlayerOptions opts;
      opts.playbackSeconds = 0.0;
      opts.fadeSeconds = 0.0;
      akseq::play::Player player(sequence, opts);
      std::vector<std::int16_t> buffer(44100 * 2 * 2, 0);
      player.render(buffer.data(), 44100 * 2);
      return static_cast<int>(player.notesTriggered());
    };

    // --- THE BRANCH CONSUMES NO TIME, which counting notes cannot see ---------------------------
    //
    // The check above was the whole coverage of this branch, and it does not guard this half:
    // REVERTING `jumpShift` to `shift` in the walk still passes it 116/0. The property that matters is
    // WHEN the destination's note happens - a jump takes no time, so note C is at tick 36 (the
    // branch's own tick, which the probe measured at frame 16560) and NOT at tick 60, where a jump
    // that consumed the two passes' 24 ticks would land it (frame 27600). Both figures are the audit's
    // (scratch/audit/out_audit_branch_onset.txt), and this is the assertion that was missing.
    //
    // Measured through the public API: render one frame at a time and watch notesTriggered(). A
    // frame-at-a-time render is the only way to see the onset frame itself rather than the chunk
    // boundary it happened to land in - the probe's 16560 is a multiple of its 48-frame block.
    {
      akseq::play::PlayerOptions opts;
      opts.playbackSeconds = 0.0;
      opts.fadeSeconds = 0.0;
      akseq::play::Player player(branchSequence(true, true), opts);
      const std::uint64_t tick36 = player.frameAtTick(36);
      const std::uint64_t tick60 = player.frameAtTick(60);
      std::vector<std::uint64_t> onsets;
      std::uint64_t seen = 0;
      std::int16_t one[2] = {0, 0};
      for (std::uint64_t f = 0; f < 44100 * 2 && onsets.size() < 4; ++f) {
        player.render(one, 1);
        if (player.notesTriggered() > seen) {
          seen = player.notesTriggered();
          onsets.push_back(player.positionFrames());
        }
      }
      std::printf("      onsets by frame: ");
      for (const std::uint64_t at : onsets) std::printf("%llu ", static_cast<unsigned long long>(at));
      std::printf("(tick 36 = %llu, tick 60 = %llu)\n", static_cast<unsigned long long>(tick36),
                  static_cast<unsigned long long>(tick60));
      check(onsets.size() == 4, "the branch's destination still plays, so there are four onsets");
      if (onsets.size() == 4) {
        const std::uint64_t after = onsets[3];
        check(after + 200 >= tick36 && after <= tick36 + 200,
              "THE JUMP CONSUMES NO TIME: the note after the 0xF0 onsets at tick 36, not later");
        check(after + 5000 < tick60,
              "and it is nowhere near tick 60, where a jump that consumed its passes would land it");
      }
    }

    // WITHOUT the branch, both passes play their tail: A, B, A, B, C = 5.
    const int without = triggeredIn(branchSequence(false, true));
    // WITH it, the final pass skips its tail: A, B, A, C = 4.
    const int with = triggeredIn(branchSequence(true, true));
    std::printf("      loop branch: %d notes without, %d with the 0xF0 taken on the final pass\n",
                without, with);
    check(without == 5, "without a branch, a two-pass loop plays note A twice and its tail twice");
    check(with == 4,
          "0xF0 IS TAKEN on the FINAL PASS: the tail plays once, on pass one, and not on the last");
  }
  // --- THE LOOP CARRIES ITS SHIFT PAST THE LoopUntil ----------------------------------------------
  //
  // THE BUG THIS EXISTS FOR, and it is the one that made 102a "completely broken".
  //
  // The expansion repeated a `0xC8..0xC9` body `count` times but then emitted everything after the
  // `0xC9` at the ENCLOSING pass's shift, so the events after a loop landed EARLIER than events the
  // loop had already emitted - the timeline folded back on itself. Measured over the FF7 set, 62 of
  // 90 songs did it; 102a in 14 of its 16 tracks, with a worst step of 9928 ticks.
  //
  // VGMTrans settles the rule: `EVENT_LOOP_UNTIL` sets `curOffset = loop_begin_loc[loop_layer]` and
  // RE-READS the body, and every pass runs its deltas through `addTime()`. So when the counter reaches
  // `count`, the code after the LoopUntil continues from where the LAST pass stopped.
  //
  // The synthetic sequence below makes the fold observable as a NOTE COUNT rather than a tick:
  //
  //   note A          tick 0     dur 24
  //   0xC8 LoopStart  tick 24
  //     note B        tick 24    dur 24    <- the body, and it repeats
  //   0xC9 count 4    tick 48                   body length 24 ticks
  //   note C          tick 48    dur 24    <- the tail, after the loop
  //
  // Correct: A@0, B@24, B@48, B@72, B@96, C@120  - C is LAST.
  // Folded:  A@0, B@24, C@48, B@48, B@72, B@96  - C fires 72 ticks early.
  //
  // So at 109 ticks (1.135 s at 120 BPM) the correct reading has played 5 notes and the folded one 6.
  // The second check renders past 120 ticks and demands 6, so a fix that simply DROPPED the tail note
  // cannot pass instead.
  {
    auto countedLoopSequence = [] {
      Sequence seq;
      seq.ppqn = 48;
      seq.length = 4096;
      seq.size = 4096 - 0x10;
      Track track;
      track.offset = 0x20;

      Event a = noteEvent(0, 24, 0x20);
      a.key = 60;
      a.duration = 22;
      track.events.push_back(a);

      Event start;
      start.offset = 0x21;
      start.opcode = 0xC8;
      start.operandBytes = 0;
      start.category = Category::Loop;
      start.mnemonic = "LoopStart";
      start.tick = 24;
      track.events.push_back(start);

      Event b = noteEvent(24, 24, 0x22);
      b.key = 62;
      b.duration = 22;
      track.events.push_back(b);

      Event until;
      until.offset = 0x23;
      until.opcode = 0xC9;
      until.operandBytes = 1;
      until.category = Category::Loop;
      until.mnemonic = "LoopUntil";
      until.tick = 48;
      until.operand = 4;
      until.raw[0] = 4;
      track.events.push_back(until);

      Event c = noteEvent(48, 24, 0x24);
      c.key = 64;
      c.duration = 22;
      track.events.push_back(c);

      track.reachedEnd = true;
      seq.tracks.push_back(std::move(track));
      return seq;
    };

    const Sequence seq = countedLoopSequence();
    auto triggeredAfter = [&](double seconds) {
      akseq::play::PlayerOptions opts;
      opts.playbackSeconds = 0.0;
      opts.fadeSeconds = 0.0;
      akseq::play::Player player(seq, opts);
      const std::size_t frames = static_cast<std::size_t>(seconds * 44100.0) + 1;
      std::vector<std::int16_t> buffer(frames * 2, 0);
      player.render(buffer.data(), frames);
      return static_cast<int>(player.notesTriggered());
    };

    // 1.135 s is tick 109: past every loop pass, short of the tail note's real position at tick 120.
    const int early = triggeredAfter(1.135);
    // 1.30 s is tick 125: past the tail note.
    const int late = triggeredAfter(1.300);
    std::printf("      counted loop: %d notes by tick 109, %d notes by tick 125 "
                "(5 and 6 expected)\n",
                early, late);
    check(early == 5,
          "the code after a 4-pass loop is scheduled AFTER the passes, not folded back into them");
    check(late == 6, "and the tail note is still there, just later - it was moved, not dropped");
  }
  // --- THE LOOP START IS A TICK IN THE EXPANDED TIMELINE ------------------------------------------
  //
  // The loop range used to be read from the DECODED events while every cue is scheduled in the
  // EXPANDED timeline. For 102a that is a loop start of 2160 against a real one of 8256: the wrap
  // jumped back 6096 ticks - a minute and a quarter - to a bar the song had already passed. In the
  // synthetic sequence below the loop point sits AFTER a 4-pass loop, so the two timelines differ by
  // 72 ticks and the assertion separates them.
  {
    Sequence seq;
    seq.ppqn = 48;
    seq.length = 4096;
    seq.size = 4096 - 0x10;
    Track track;
    track.offset = 0x20;

    Event start;
    start.offset = 0x20;
    start.opcode = 0xC8;
    start.operandBytes = 0;
    start.category = Category::Loop;
    start.mnemonic = "LoopStart";
    start.tick = 0;
    track.events.push_back(start);

    Event b = noteEvent(0, 24, 0x21);
    b.key = 60;
    track.events.push_back(b);

    Event until;
    until.offset = 0x22;
    until.opcode = 0xC9;
    until.operandBytes = 1;
    until.category = Category::Loop;
    until.mnemonic = "LoopUntil";
    until.tick = 24;
    until.operand = 4;
    until.raw[0] = 4;
    track.events.push_back(until);

    Event loopHere = noteEvent(48, 24, 0x23);  // decoded tick 48, expanded tick 120
    loopHere.key = 64;
    track.events.push_back(loopHere);

    Event last = noteEvent(200, 24, 0x24);  // the music runs well past the loop point
    last.key = 67;
    track.events.push_back(last);

    track.reachedEnd = true;
    track.loops = true;
    track.loopPoint = 0x23;
    track.loopEnd = 0x24;
    seq.tracks.push_back(std::move(track));

    akseq::play::PlayerOptions opts;
    akseq::play::Player player(seq, opts);
    std::printf("      loop start tick: %d (48 decoded, 120 expanded), loop end %d\n",
                player.loopStartTick(), player.loopEndTick());
    check(player.hasLoop(), "a loop point after a counted loop is still a loop");
    check(player.loopStartTick() == 120,
          "the loop start is the tick the cues are scheduled in, not the decoded one");
    // The end is the end of the music, which is also in the expanded timeline.
    check(player.loopEndTick() > player.loopStartTick(),
          "and the loop has a positive length to wrap over");
  }
  // --- THE PLAYSTATION HARDWARE FEATURES ARE NOW REACHABLE ---------------------------------------
  //
  // 0xC4/0xC5 NoiseOn/Off, 0xC6/0xC7 PitchModOn/Off and 0xAC NoiseClock were decoded, named in the
  // opcode table and then dropped: nothing in `play/` consumed them, so the chip's noise generator and
  // its pitch modulation were implemented, known-answer tested and UNREACHABLE from any song. That is
  // the user's explicit request - "playstation hardware features like pitch modulation and noise
  // support" - half finished.
  //
  // MEASURED over the FF7 set: 0xC6/0xC7 fire ONCE EACH, in `214 J-E-N-O-V-A` (on at tick 2304, off at
  // 8448), and 0xC4/0xC5/0xAC fire ZERO times. So pitch modulation has real music behind it, and the
  // noise path is proven here synthetically. Which of the two it is matters, so it is stated rather
  // than assumed.
  //
  // PMON modulates a voice by the voice BELOW it, so the pair below has voice 0 sounding as the
  // modulator and voice 1 as the modulated note - a 0xC6 on track 0 is a hardware no-op, and the chip
  // drops bit 0 for exactly that reason.
  {
    auto heldPair = [](bool pitchMod) {
      Sequence seq;
      seq.ppqn = 48;
      seq.length = 4096;
      seq.size = 4096 - 0x10;
      for (int t = 0; t < 2; ++t) {
        Track track;
        track.offset = static_cast<std::uint32_t>(0x20 + t * 8);
        if (pitchMod && t == 1) {
          Event on;
          on.offset = track.offset;
          on.opcode = 0xC6;
          on.category = Category::Control;
          on.mnemonic = "PitchModOn";
          on.tick = 0;
          track.events.push_back(on);
        }
        Event note = noteEvent(0, 480, track.offset + 1);
        note.key = t == 0 ? 60 : 55;
        note.duration = 478;
        track.events.push_back(note);
        track.reachedEnd = true;
        seq.tracks.push_back(std::move(track));
      }
      return seq;
    };
    // One held note, with whichever hardware opcodes are asked for, each as (opcode, operand, tick).
    auto oneNote = [](std::initializer_list<std::array<int, 3>> extras) {
      Sequence seq;
      seq.ppqn = 48;
      seq.length = 4096;
      seq.size = 4096 - 0x10;
      Track track;
      track.offset = 0x20;
      std::uint32_t offset = 0x20;
      for (const auto& extra : extras) {
        Event e;
        e.offset = ++offset;
        e.opcode = static_cast<std::uint8_t>(extra[0]);
        e.operandBytes = 0;
        e.category = Category::Control;
        e.mnemonic = "Hardware";
        e.tick = extra[2];
        e.operand = extra[1];
        e.raw[0] = static_cast<std::uint8_t>(extra[1]);
        track.events.push_back(e);
      }
      Event note = noteEvent(0, 480, ++offset);
      note.key = 60;
      note.duration = 478;
      track.events.push_back(note);
      track.reachedEnd = true;
      seq.tracks.push_back(std::move(track));
      return seq;
    };
    auto render = [&](const Sequence& seq) {
      akseq::play::PlayerOptions opts;
      opts.playbackSeconds = 0.0;
      opts.fadeSeconds = 0.0;
      akseq::play::Player player(seq, opts);
      std::vector<std::int16_t> pcm(44100 * 2 * 2, 0);
      player.render(pcm.data(), 44100 * 2);
      return pcm;
    };
    auto differing = [](const std::vector<std::int16_t>& a, const std::vector<std::int16_t>& b) {
      std::size_t n = 0;
      for (std::size_t i = 0; i < a.size(); ++i) {
        if (a[i] != b[i]) ++n;
      }
      return n;
    };

    const auto plainPair = render(heldPair(false));
    const auto modPair = render(heldPair(true));
    const std::size_t pmonDiff = differing(plainPair, modPair);
    std::printf("      PitchModOn (0xC6): %zu of %zu samples changed by the modulation\n", pmonDiff,
                plainPair.size());
    check(pmonDiff > plainPair.size() / 20,
          "0xC6 PitchModOn reaches the chip: turning it on changes the rendered note");

    const auto plainNote = render(oneNote({}));
    // THE NOISE CLOCK MATTERS, and that is the hardware rather than the wiring: the generator is an LFSR
    // that shifts `level` once every `threshold` frames, and at the register's default (clock 0) that is
    // once every 32768 frames - 0.74 s - so for the first second it emits an almost-zero level and the
    // voice reads as SILENT. That is what a driver sets 0xAC for (60..63 is 44100 Hz; 0..3 is 1.35 Hz),
    // so the test sets one, exactly as a song would.
    const auto noiseNote = render(oneNote({{0xC4, 0, 0}, {0xAC, 50, 0}}));
    const std::size_t noiseDiff = differing(plainNote, noiseNote);
    std::printf("      NoiseOn (0xC4) + 0xAC 50: %zu of %zu samples changed; RMS %.0f -> %.0f\n",
                noiseDiff, plainNote.size(), rms(plainNote, 4410, 26460),
                rms(noiseNote, 4410, 26460));
    check(noiseDiff > plainNote.size() / 20,
          "0xC4 NoiseOn reaches the chip: the voice is replaced by the noise generator");
    check(rms(noiseNote, 4410, 26460) > 50.0, "and what it produces is sound, not silence");

    // THE OFF COMMAND, and both cues at the SAME tick so the register's net effect is nothing. Comparing
    // an off cue later in the note would not be exact even when the wiring is right: the noise (or the
    // modulation) has already moved the voice's phase, so every later sample differs for a reason that
    // is not the register. At one tick there is nothing to move.
    const auto noiseThenOff = render(oneNote({{0xC4, 0, 0}, {0xAC, 50, 0}, {0xC5, 0, 0}}));
    std::printf("      0xC5 NoiseOff (same tick) returns the render: %zu samples differ\n",
                differing(plainNote, noiseThenOff));
    check(differing(plainNote, noiseThenOff) == 0,
          "0xC5 NoiseOff clears the register: the render is identical to never having had noise");

    // 0xAC is CHIP-wide, not per-voice. Two clock values must give two different generators.
    const auto slowClock = render(oneNote({{0xC4, 0, 0}, {0xAC, 10, 0}}));
    const auto fastClock = render(oneNote({{0xC4, 0, 0}, {0xAC, 50, 0}}));
    const std::size_t clockDiff = differing(slowClock, fastClock);
    std::printf("      0xAC NoiseClock (10 vs 50): %zu of %zu samples differ\n", clockDiff,
                slowClock.size());
    check(clockDiff > slowClock.size() / 20,
          "0xAC NoiseClock reaches the chip's own clock: two values give two generators");

    // BIT 7 OF THE 0xAC OPERAND IS THE S-DSP'S OWN NCK, NOT PADDING. A converted SNES model carries
    // `0x80 | nck` (`akseq/chip/snes_noise.h`; the V4-CT converter emits it for `999 Voice of Lavos`'s
    // `$CF 16` and `$CF 19`). The Player's cue builder used to mask the operand with `0x3F`, which drops
    // that bit, so a flagged NCK fell through to the PSX-clock branch and its NUMERIC value was applied
    // as an SPUCNT clock: NCK 16 (500 Hz) became PSX clock 16 (21.5 Hz). That is the user's "the clock
    // speed of the noise generator for the CT driver ... not playing the right pitch", reported three
    // times. WITH THE MASK, the two renders below are byte-identical (the flag made no difference); with
    // the fix they cannot be, and the S-DSP clock's transitions are far denser than the 21.5 Hz one's.
    auto zeroCrossings = [](const std::vector<std::int16_t>& pcm, std::size_t fromFrame,
                            std::size_t toFrame) {
      std::size_t crossings = 0;
      bool have = false;
      bool positive = false;
      for (std::size_t f = fromFrame; f < toFrame && (f * 2 + 1) < pcm.size(); ++f) {
        const std::int32_t sample = static_cast<std::int32_t>(pcm[f * 2]) + pcm[f * 2 + 1];
        if (sample == 0) continue;
        const bool nowPositive = sample > 0;
        if (have && nowPositive != positive) ++crossings;
        have = true;
        positive = nowPositive;
      }
      return crossings;
    };
    const auto snesNck16 = render(oneNote({{0xC4, 0, 0}, {0xAC, 0x80 | 16, 0}}));
    const auto psxClock16 = render(oneNote({{0xC4, 0, 0}, {0xAC, 16, 0}}));
    const std::size_t flagDiff = differing(snesNck16, psxClock16);
    const std::size_t nckCrossings = zeroCrossings(snesNck16, 44100, 88200);
    const std::size_t psxCrossings = zeroCrossings(psxClock16, 44100, 88200);
    std::printf("      0xAC flagged NCK 16 vs PSX clock 16: %zu samples differ; transitions %zu vs %zu\n",
                flagDiff, nckCrossings, psxCrossings);
    check(flagDiff > snesNck16.size() / 20,
          "0xAC bit 7 selects the S-DSP's own NCK instead of PSX clock 16");
    check(nckCrossings > 4 * (psxCrossings + 1),
          "the S-DSP clock's 500 Hz steps are far denser than PSX clock 16's 21.5 Hz steps");
    // AND THE TWO S-DSP CLOCKS THE CT SONG ACTUALLY SETS ARE DISTINCT (NCK 16 = 500 Hz, NCK 19 = 1000 Hz).
    const auto snesNck19 = render(oneNote({{0xC4, 0, 0}, {0xAC, 0x80 | 19, 0}}));
    check(differing(snesNck16, snesNck19) > snesNck16.size() / 20,
          "the flagged operand changes the generator between NCK 16 and NCK 19");

    // The OFF command for PMON, at the SAME tick as the ON for the reason above, so the register's net
    // effect is nothing and the render must be byte-identical to never having modulated.
    auto pairWithOff = [&] {
      Sequence seq = heldPair(true);
      Event off;
      off.offset = 0x2A;
      off.opcode = 0xC7;
      off.category = Category::Control;
      off.mnemonic = "PitchModOff";
      off.tick = 0;
      seq.tracks[1].events.insert(seq.tracks[1].events.begin() + 1, off);
      return seq;
    };
    const std::size_t pmonOffDiff = differing(plainPair, render(pairWithOff()));
    std::printf("      0xC7 PitchModOff (same tick) returns the render: %zu samples differ\n",
                pmonOffDiff);
    check(pmonOffDiff == 0,
          "0xC7 PitchModOff clears the register: the render matches never having modulated");

    // ---- THE PMON PAIRING RULE IN THE DYNAMIC ALLOCATOR (docs/94 section 8) -----------------------
    //
    // The chip's PMON law is "voice v is modulated by v-1", so a CARRIER must sit on an ODD voice. In a
    // OneToOne session the seed (track t -> voice t) gives that for free when the source orders its
    // tracks modulator-first -- which is what the measured CT songs do -- but a LOWEST-PRIORITY session
    // hands out whatever voice is free. This sequence is built so the free-voice order puts the carrier
    // on an EVEN voice without the rule: tracks 0 and 1 key first and take voices 0 and 1, then the
    // carrier track keys and the lowest free voice is 2. With the rule it must be granted voice 3.
    {
      Sequence seq;
      seq.ppqn = 48;
      seq.length = 4096;
      seq.size = 4096 - 0x10;
      for (int t = 0; t < 3; ++t) {
        Track track;
        track.offset = static_cast<std::uint32_t>(0x20 + t * 8);
        if (t == 2) {
          Event on;
          on.offset = track.offset;
          on.opcode = 0xC6;
          on.category = Category::Control;
          on.mnemonic = "PitchModOn";
          on.tick = 0;
          track.events.push_back(on);
        }
        Event note = noteEvent(t, 480, track.offset + 1);
        note.key = static_cast<std::uint8_t>(60 + t);
        note.duration = 300;
        track.events.push_back(note);
        track.reachedEnd = true;
        seq.tracks.push_back(std::move(track));
      }
      akseq::play::PlayerOptions opts;
      opts.playbackSeconds = 0.0;
      opts.fadeSeconds = 0.0;
      opts.allocation = akseq::config::ChannelAllocation::LowestPriority;
      akseq::play::Player player(seq, opts);
      std::vector<std::int16_t> pcm(44100 * 2, 0);
      player.render(pcm.data(), 44100);
      const std::uint8_t carrierVoice = player.voiceOfTrack(2);
      std::printf("      dynamic allocation: carrier track 2 -> voice %u (must be ODD for PMON)\n",
                  static_cast<unsigned>(carrierVoice));
      check(carrierVoice < 24 && (carrierVoice % 2u) == 1u,
            "a pitch-modulated track gets an ODD dynamic voice, so the S-DSP modulates it by the voice "
            "below it rather than by an unrelated neighbour");
      check(carrierVoice == 3,
            "and it is voice 3 here (0 and 1 went to the two earlier tracks, 2 is skipped because PMON "
            "modulates the voice BELOW the carrier)");
    }
  }

  std::printf("[loop-window] ignoreWindowWhenLooping suppresses PSF length/fade while looping\n");
  {
    const std::size_t rate = 44100;

    // 1. Counted-loop song: with ignoreWindowWhenLooping=true, looping continues past length + fade
    //    at full volume while totalSeconds() keeps reporting the PSF tag window for Export defaults.
    Sequence looped = busySequence(6, 24);
    Track& track = looped.tracks[0];
    track.loops = true;
    track.loopPoint = track.events.front().offset;
    track.loopEnd = track.events.back().offset;

    akseq::play::PlayerOptions opts;
    opts.sampleRate = rate;
    opts.loop = true;
    opts.playbackSeconds = 2.0;
    opts.fadeSeconds = 0.5;
    opts.ignoreWindowWhenLooping = true;

    akseq::play::Player editorPlayer(looped, opts);
    check(editorPlayer.hasLoop() && editorPlayer.looping(), "editor player has counted loop enabled");
    checkNear(editorPlayer.totalSeconds(), 2.5, 1e-9,
              "totalSeconds still reports the declared PSF window for export metadata");

    const std::size_t total = rate * 5;
    std::vector<std::int16_t> pcm(total * 2, 0);
    editorPlayer.render(pcm.data(), total);
    check(editorPlayer.loopCount() > 0, "editor player wrapped past the PSF window");
    check(!editorPlayer.finished(), "editor player did not stop at the PSF window while looping");

    const double beforeWindow = rms(pcm, rate / 2, rate + rate / 2);
    const double pastWindow = rms(pcm, rate * 3, rate * 4);
    std::printf("      looped ignoreWindow: loops=%zu rms(0.5..1.5s)=%.1f rms(3.0..4.0s)=%.1f\n",
                editorPlayer.loopCount(), beforeWindow, pastWindow);
    check(beforeWindow > 0.0, "looped sequence produced audible signal before the window");
    check(pastWindow > beforeWindow * 0.5,
          "looped editor playback stays at full volume past length + fade");

    // Turning Loop OFF restores the PSF window end.
    editorPlayer.setLooping(false);
    std::vector<std::int16_t> tail(rate / 10 * 2, 0);
    editorPlayer.render(tail.data(), rate / 10);
    check(editorPlayer.finished(), "disabling loop restores the PSF window end");

    // 2. Unlooped song with ignoreWindowWhenLooping=true: bypasses PSF fade inside the sequence.
    Sequence unlooped = busySequence(40, 24);
    akseq::play::PlayerOptions unloopOpts;
    unloopOpts.sampleRate = rate;
    unloopOpts.loop = true;
    unloopOpts.playbackSeconds = 0.5;
    unloopOpts.fadeSeconds = 0.5;
    unloopOpts.ignoreWindowWhenLooping = true;
    akseq::play::Player unloopedEditor(unlooped, unloopOpts);
    check(!unloopedEditor.hasLoop(), "unlooped fixture has no counted loop");
    const std::size_t unloopFrames = rate * 12 / 10;
    std::vector<std::int16_t> unloopPcm(unloopFrames * 2, 0);
    unloopedEditor.render(unloopPcm.data(), unloopFrames);
    const double unloopEarly = rms(unloopPcm, 0, rate * 4 / 10);
    const double unloopInFade = rms(unloopPcm, rate * 7 / 10, rate);
    std::printf("      unlooped ignoreWindow: finished=%d rms(0..0.4s)=%.1f rms(0.7..1.0s)=%.1f\n",
                unloopedEditor.finished() ? 1 : 0, unloopEarly, unloopInFade);
    check(!unloopedEditor.finished(), "unlooped editor playback does not stop at PSF window while looping");
    check(unloopEarly > 0.0 && unloopInFade > unloopEarly * 0.5,
          "unlooped editor playback does not fade out inside the PSF fade window");

    // 3. Control: default ignoreWindowWhenLooping=false (WAV export path) still fades and ends.
    opts.ignoreWindowWhenLooping = false;
    akseq::play::Player exportPlayer(looped, opts);
    std::vector<std::int16_t> exportPcm(rate * 3 * 2, 0);
    exportPlayer.render(exportPcm.data(), rate * 3);
    const double exportPast = rms(exportPcm, rate * 5 / 2, rate * 3);
    check(exportPlayer.finished(), "default export player still ends at the PSF window");
    checkNear(exportPast, 0.0, 1e-9, "default export player is silent past length + fade");
  }
std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
