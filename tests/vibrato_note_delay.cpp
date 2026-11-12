// Akao Sequencer — the vibrato DELAY is counted from the NOTE, not from the 0xB4.
//
// The user's report: "it sounds like you have the vibrato on but the vibrato settings apply to every
// new note played usually. There are some notes that turn the vibrato on and keep it playing."
//
// SO THERE ARE TWO BEHAVIOURS, AND THEY WERE BOTH WRONG IN THE SAME DIRECTION. The player folded
// 0xB4's delay operand into the CUE'S FRAME, so the LFO started once, `delay` after the OPCODE, and
// then free-ran across every note on the track: every note after it had vibrato from its own onset,
// and the delay was never seen again. The reference is per note.
//
// WHAT THE REFERENCE ACTUALLY SAYS, and this is a recording rather than an inference. The user's own
// capture of a real PSF SPU player playing Tifa's Theme's melody (tifavibrato.wav, 48 kHz) measured
// with scratch/vib_align.py and scratch/vib_summary.py — pitch residual against a 400 ms moving
// median, windows kept strictly inside each note:
//
//   note            reference: std in the first 1.47 s   our build BEFORE   our build AFTER
//   1 C5  190 ticks            0.00 cents                     0.03              0.03
//   2 G4  140 ticks            0.00 cents                     2.07              0.10
//   3 A#4  46 ticks            0.00 cents                     1.70              0.05
//   4 A4  330 ticks            0.00 cents                     2.69              0.06
//
// and the modulated part of the same notes still measures 2.6-2.8 cents (reference 3.1-3.7), so the
// vibrato is delayed, not removed. Note 3 is 0.71 s against a 1.47 s delay and gets NO VIBRATO AT
// ALL, which is the sharpest form of the same fact. The 0xB4 in that song is at tick 0 on all 13
// tracks, so a free-running LFO is already oscillating at every one of those onsets - which is what
// the BEFORE column is.
//
// WHAT THIS TEST DOES AND DOES NOT CATCH, measured rather than assumed:
//   * It catches the delay semantics through the RENDERED AUDIO: two notes on one track, the delay
//     long enough that the second note's first half must be flat. Reverting the fix makes the second
//     note's flat window measure ~20% of frequency spread instead of ~0.5%, and this file fails.
//   * It catches the OTHER half as well, and the direction is the USER'S: "the vibrato does restart itself
//     when slur notes play (so the vibrato doesn't play all over the slur)". A SLURRED note retunes the
//     voice instead of re-keying it, but it still rests the LFO's delay and waveform -- so the check is that
//     the window right after a slur is FLAT and the one after the restarted delay is modulated. A build that
//     left the LFO alone on a slur (the behaviour this file asserted before) fails it.
//   * It does NOT catch the RATE or the DEPTH. It measures the spread of the pitch inside a window,
//     so reverting vibratoRateHzForCode to the operand-as-Hz reading would still pass this file — the
//     rate is covered by tests/vibrato_rate.cpp and the render measurement, not here.
//   * It does NOT catch the TREMOLO. The same per-note delay was applied to 0xB8 on the strength of
//     its identical operand layout and shared render path; NO RECORDING MEASURES THE TREMOLO, and
//     this file renders no 0xB8 at all, so that half is a stated inference rather than a tested fact.
//   * It DOES catch the related state-reset defect found in the same pass: `resetToFrame` (which a
//     seek and a loop wrap share) cleared the program, volume, pan, ADSR and hardware registers but
//     NOT the modulation, so a track that armed a modulator later in the song kept it across a seek
//     back past that point. Section [4] drives a seek and fails on the old build. Section [3] makes
//     the same journey with a VIBRATO and passes either way, which is recorded rather than hidden: a
//     stale vibrato is gated by a start time that lies in the future after seeking back, so the
//     audible half of that defect is TUNING/PITCH SLIDE, which have no start time. The counted-LOOP
//     path goes through the same resetToFrame and is NOT built here.
//
// Fixture-free: a hand-built Sequence, no real song, no sample bank. The synthetic preview bank is
// used, which is a clean periodic tone — the right material for a pitch measurement.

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
// ppqn 48 at PlayerOptions' 120 BPM default: 1 tick = 60 / (120 * 48) s, so 96 ticks = 1.0 s.
constexpr double kTicksPerSecond = 96.0;
constexpr std::int32_t kDelay = 96;             // 0xB4's first operand, = 1.0 s here
constexpr int kDeepDepth = 0x80 | 64;           // bit 7 set: the wider range, 64/128 of it
// THE SHAPE IS 6, NOT 1, AND THAT IS A MEASUREMENT RATHER THAN A TASTE. The rate law converts a rate
// code through the driver's own waveform table (`lfoRateHzForCode`): shape 6's form has 39 steps in its
// loop, so rate 1 is 6.25 Hz (160 ms) -- the vibrato this metric can resolve in 2560-frame windows.
// Shape 1's form is a 2-step alternating flutter, which the same law puts at ~122 Hz; that is above
// audio rate for this metric, every window averages it away, and the test measured a "modulated"
// spread of 0.025 against the flat floor of 0.011 -- it looked like the vibrato was broken when it
// was simply too fast to see. The FF7 corpus's dominant vibrato shape IS 6 (976 of 1077 events).
constexpr int kVibratoShape = 6;
constexpr double kOnsetSkip = 0.10;             // ignore the attack, whose pitch is still settling

std::uint32_t g_offset = 0x20;

Event control(std::uint8_t opcode, int operands, std::int32_t tick, int a, int b, int c) {
  Event e;
  e.offset = g_offset++;
  e.opcode = opcode;
  e.operandBytes = static_cast<std::uint8_t>(operands);
  e.category = Category::Control;
  e.mnemonic = "Control";
  e.tick = tick;
  e.raw[0] = static_cast<std::uint8_t>(a);
  e.raw[1] = static_cast<std::uint8_t>(b);
  e.raw[2] = static_cast<std::uint8_t>(c);
  return e;
}

Event note(std::int32_t tick, std::int32_t duration, int key) {
  Event e;
  e.offset = g_offset++;
  e.opcode = 0x0B;
  e.operandBytes = 0;
  e.category = Category::Note;
  e.mnemonic = "Note";
  e.tick = tick;
  e.duration = duration;
  e.deltaTime = duration;
  e.key = key;
  return e;
}

std::vector<std::int16_t> render(const Sequence& seq, double seconds) {
  akseq::play::PlayerOptions options;
  options.sampleRate = kSampleRate;
  options.playbackSeconds = 0.0;
  options.fadeSeconds = 0.0;
  options.loop = false;
  akseq::play::Player player(seq, options);
  const std::size_t frames = static_cast<std::size_t>(seconds * kSampleRate);
  std::vector<std::int16_t> pcm(frames * 2, 0);
  player.render(pcm.data(), frames);
  return pcm;
}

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

// The pitch SPREAD across a region, as a fraction of the lowest frequency seen: 0 means a rock-steady
// pitch, 0.2 means the pitch is swinging by a fifth of itself, which is a vibrato and not a wobble in
// the metric. Zero crossings are not an absolute pitch estimator — they count harmonics too — but the
// harmonics all scale with the fundamental, so the SPREAD is what they measure well, and the check
// below is a spread and not a frequency.
double pitchSpread(const std::vector<std::int16_t>& pcm, double from, double to) {
  // SHORT windows on a HIGH note. Two resolution limits decide the thresholds below, and both were
  // measured rather than reasoned:
  //   * a window holds a whole number of cycles, so its crossing count is quantised by one crossing.
  //     At 262 Hz a 2048-frame window holds 12 cycles and the quantisation is 8% - the same size as
  //     the effect. The notes here are four octaves up, ~4000 Hz, where 2560 frames is ~230 cycles
  //     and the floor is ~0.4%.
  //   * a window longer than the vibrato PERIOD averages the effect away. 2560 frames at 44100 is
  //     58 ms against a 152 ms period.
  // With 8192-frame windows on a low note the same regions measured 0.025 (flat) and 0.10
  // (modulated): separable, but a factor of four where this is a factor of thirty.
  const std::size_t win = 2560;
  const std::size_t step = 1280;
  const std::size_t a = static_cast<std::size_t>(from * kSampleRate);
  const std::size_t b = static_cast<std::size_t>(to * kSampleRate);
  double lo = 0.0;
  double hi = 0.0;
  for (std::size_t i = a; i + win <= b; i += step) {
    const double hz = zeroCrossHz(pcm, i, i + win);
    if (hz <= 0.0) continue;
    lo = lo <= 0.0 ? hz : std::min(lo, hz);
    hi = std::max(hi, hz);
  }
  return lo > 0.0 ? hi / lo - 1.0 : 0.0;
}

// The average pitch across a region: the same zero-crossing windows as pitchSpread, averaged. Used
// where the question is "is this note at the pitch it should be", not "is it wobbling".
double pitchMean(const std::vector<std::int16_t>& pcm, double from, double to) {
  const std::size_t win = 2560;
  const std::size_t step = 1280;
  const std::size_t a = static_cast<std::size_t>(from * kSampleRate);
  const std::size_t b = static_cast<std::size_t>(to * kSampleRate);
  double sum = 0.0;
  std::size_t n = 0;
  for (std::size_t i = a; i + win <= b; i += step) {
    const double hz = zeroCrossHz(pcm, i, i + win);
    if (hz <= 0.0) continue;
    sum += hz;
    ++n;
  }
  return n > 0 ? sum / static_cast<double>(n) : 0.0;
}

void report(const char* what, double spread, bool wantModulated) {
  std::printf("    %-34s spread %6.3f  (want %s)\n", what, spread,
              wantModulated ? "MODULATED" : "flat");
}

// One track: the 0xB4 arms at tick 0 with the delay, two notes are played, and the second note is the
// discriminator — under a free-running LFO it is already oscillating at its own onset.
Sequence twoNoteSequence(std::int32_t secondNoteTick, std::int32_t secondNoteDuration) {
  Sequence seq;
  seq.ppqn = 48;
  seq.length = 8192;
  seq.size = 8192 - 0x10;
  Track track;
  track.offset = 0x20;
  g_offset = 0x20;
  track.events.push_back(control(0xB4, 3, 0, kDelay, 1, 6));   // delay, rate 1, SHAPE 6
  track.events.push_back(control(0xB5, 1, 0, kDeepDepth, 0, 0));
  track.events.push_back(note(0, 200, 84));                    // 0.00 .. 2.08 s
  track.events.push_back(note(secondNoteTick, secondNoteDuration, 88));
  track.reachedEnd = true;
  seq.tracks.push_back(std::move(track));
  return seq;
}

}  // namespace

int main() {
  std::printf("vibrato_note_delay: the LFO's delay is per note, not per 0xB4\n");

  // ---------------------------------------------------------------------------------------------
  std::printf("[1] a note's own delay: the second note is flat again for its first %d ticks\n",
              static_cast<int>(kDelay));
  {
    // Note B starts at tick 240 = 2.5 s and is long, so its flat half and its modulated half are
    // both measurable inside it.
    const std::vector<std::int16_t> pcm = render(twoNoteSequence(240, 480), 8.0);
    const double aFlat = pitchSpread(pcm, 0.0 + kOnsetSkip, 0.9);
    const double aMod = pitchSpread(pcm, 1.1, 2.0);
    const double bFlat = pitchSpread(pcm, 2.5 + kOnsetSkip, 3.4);
    const double bMod = pitchSpread(pcm, 3.6, 5.0);
    report("note A, before its own delay", aFlat, false);
    report("note A, after it", aMod, true);
    report("note B, before its own delay", bFlat, false);
    report("note B, after it", bMod, true);

    // The modulated half is the control: if the vibrato were simply switched off, these would be flat
    // and the two "flat" checks below would pass for the wrong reason.
    check(aMod > 0.10, "note A IS modulated once its delay has elapsed");
    check(bMod > 0.10, "note B IS modulated once its delay has elapsed");
    check(aFlat < 0.02, "note A is flat until its own delay has elapsed");
    // THE FIX. With the delay folded into the 0xB4's frame this note was already swinging when it
    // started: measured spread ~0.20 against ~0.005 now.
    check(bFlat < 0.02, "note B is flat until ITS OWN delay has elapsed, not the 0xB4's");
  }

  // ---------------------------------------------------------------------------------------------
  std::printf("[2] a SLURRED note RESTARTS the LFO: the vibrato does not play across the slur\n");
  {
    // 0xCC SlurOn, note A at tick 0 (key 60), note B at tick 192 (key 64) while A is still sounding, so B
    // is slurred: the voice is retuned and NOT re-keyed.
    //
    // THE USER'S OBSERVATION IS THE SPEC HERE, verbatim: "the vibrato does restart itself when slur notes
    // play (so the vibrato doesn't play all over the slur)". `applyModulation` takes the LFO's phase zero
    // from `noteOnSeconds + delay`, and the slur path now moves that stamp to the slurred note -- so B's
    // delay starts again at B's onset (2.0 s): the window between 2.0 and 3.0 is FLAT, and the waveform
    // resumes after it. A build that left the LFO alone (the previous behaviour) modulates straight through
    // that window, which is what this used to assert and what the user heard as wrong.
    Sequence seq;
    seq.ppqn = 48;
    seq.length = 8192;
    seq.size = 8192 - 0x10;
    Track track;
    track.offset = 0x20;
    g_offset = 0x20;
    track.events.push_back(control(0xCC, 0, 0, 0, 0, 0));        // SlurOn
    track.events.push_back(control(0xB4, 3, 0, kDelay, 1, 6));
    track.events.push_back(control(0xB5, 1, 0, kDeepDepth, 0, 0));
    track.events.push_back(note(0, 192, 84));
    track.events.push_back(note(192, 480, 88));                  // slurred onto the same voice
    track.events.push_back(control(0xCD, 0, 900, 0, 0, 0));      // SlurOff, after the notes
    track.reachedEnd = true;
    seq.tracks.push_back(std::move(track));

    const std::vector<std::int16_t> pcm = render(seq, 8.0);
    const double aFlat = pitchSpread(pcm, kOnsetSkip, 0.9);
    const double insideRestartedDelay = pitchSpread(pcm, 2.0 + kOnsetSkip, 2.9);
    const double afterRestartedDelay = pitchSpread(pcm, 3.0 + kOnsetSkip, 3.9);
    report("note A, before its delay", aFlat, false);
    report("slurred note B, inside its restarted delay", insideRestartedDelay, false);
    report("slurred note B, after that delay", afterRestartedDelay, true);
    check(aFlat < 0.02, "the first note is flat until its own delay has elapsed");
    check(insideRestartedDelay < 0.02,
          "a slur RESTS the LFO's delay too: the vibrato must not play across the slur");
    check(afterRestartedDelay > 0.10, "the vibrato must resume after the slurred note's own delay");
  }

  // ---------------------------------------------------------------------------------------------
  std::printf("[3] a seek back to the start: the VIBRATO half of that state reset is invisible\n");
  {
    // ONE NOTE, LONG, with the vibrato armed five seconds into it. Play past the arm, then seek back
    // to tick 0 - which is exactly what the transport does - and check the first second.
    //
    // THIS CHECK DOES NOT DISCRIMINATE, AND IT IS KEPT BECAUSE OF THAT. resetToFrame rebuilt every
    // other piece of per-track state from the cues before the target and left `modulation_` alone, so
    // an armed vibrato did survive the seek - but a stale vibrato START is `noteOn + delay`, and after
    // seeking BACK that start lies in the future, so the LFO stays silent anyway. MEASURED: this
    // window reads a 0.011 spread on the build WITH the resetToFrame fix and 0.011 on the build
    // without it. The audible half of the same defect is section [4]'s tuning, which has no start
    // time. Recording the negative here is the point: "the vibrato survived the seek" is a wrong
    // conclusion that this project has produced before, and the next reader should not re-derive it.
    Sequence seq;
    seq.ppqn = 48;
    seq.length = 8192;
    seq.size = 8192 - 0x10;
    Track track;
    track.offset = 0x20;
    g_offset = 0x20;
    track.events.push_back(control(0xB4, 3, 480, 0, 1, 6));   // armed at 5.0 s, delay 0, shape 6
    track.events.push_back(control(0xB5, 1, 480, kDeepDepth, 0, 0));
    track.events.push_back(note(0, 1920, 84));                // one note, 0 .. 20 s
    track.reachedEnd = true;
    seq.tracks.push_back(std::move(track));

    akseq::play::PlayerOptions options;
    options.sampleRate = kSampleRate;
    options.playbackSeconds = 0.0;
    options.fadeSeconds = 0.0;
    options.loop = false;
    akseq::play::Player player(seq, options);

    const std::size_t firstFrames = static_cast<std::size_t>(7.0 * kSampleRate);
    std::vector<std::int16_t> first(firstFrames * 2, 0);
    player.render(first.data(), firstFrames);
    player.seekToTick(0);
    const std::size_t secondFrames = static_cast<std::size_t>(1.5 * kSampleRate);
    std::vector<std::int16_t> second(secondFrames * 2, 0);
    player.render(second.data(), secondFrames);

    const double beforeArm = pitchSpread(first, kOnsetSkip, 0.9);
    const double afterArm = pitchSpread(first, 5.0 + kOnsetSkip, 6.9);
    const double afterSeek = pitchSpread(second, kOnsetSkip, 0.9);
    report("pass 1, before the 0xB4", beforeArm, false);
    report("pass 1, after the 0xB4", afterArm, true);
    report("pass 2, after a seek back to tick 0", afterSeek, false);
    check(beforeArm < 0.02, "the note is flat before the 0xB4 is reached");
    // The control: without this the leak below could be "fixed" by never arming at all.
    check(afterArm > 0.10, "the 0xB4 does arm the vibrato when the cursor reaches it");
    check(afterSeek < 0.02, "a seek back past the 0xB4 leaves no vibrato running");
  }

  // ---------------------------------------------------------------------------------------------
  std::printf("[4] and the half of that stale state that IS audible: a seek discards a later 0xD8\n");
  {
    // WHY THIS IS HERE AND NOT A VIBRATO CHECK. A stale VIBRATO across a seek is invisible: its start
    // is `noteOn + delay`, so after seeking BACK the stale start lies in the future and the LFO stays
    // silent anyway. MEASURED on the unfixed build: section [3]'s pass 2 came out at a 0.011 spread
    // either way. A stale TUNING or PITCH SLIDE has no start field and applies immediately, which
    // makes it the observable half of the same defect - and the user's report was about modulation
    // surviving a position it should not, which is the same bug stated in a different register.
    // KEY 72 HERE, 84 IN THE SECTIONS ABOVE, and that is not arbitrary. The SPU's pitch register is
    // SIXTEEN BITS and the preview bank reaches its ceiling around key 80: measured with a +5.625
    // semitone 0xD8, key 72 goes 522 -> 724 Hz (x1.385, the expected 2^(5.625/12)) while key 80 and
    // key 84 do not move at all (x0.998) because the register is already clamped at 65535. The vibrato
    // sections want the HIGHER key, where a zero-crossing window holds enough cycles to resolve 1%;
    // this section wants the key that can still be tuned up.
    Sequence seq;
    seq.ppqn = 48;
    seq.length = 8192;
    seq.size = 8192 - 0x10;
    Track track;
    track.offset = 0x20;
    g_offset = 0x20;
    track.events.push_back(control(0xD8, 1, 480, 60, 0, 0));  // +5.625 semitones at 5.0 s
    track.events.push_back(note(0, 1920, 72));
    track.reachedEnd = true;
    seq.tracks.push_back(std::move(track));

    akseq::play::PlayerOptions options;
    options.sampleRate = kSampleRate;
    options.playbackSeconds = 0.0;
    options.fadeSeconds = 0.0;
    options.loop = false;
    akseq::play::Player player(seq, options);

    const std::size_t firstFrames = static_cast<std::size_t>(7.0 * kSampleRate);
    std::vector<std::int16_t> first(firstFrames * 2, 0);
    player.render(first.data(), firstFrames);
    player.seekToTick(0);
    const std::size_t secondFrames = static_cast<std::size_t>(1.5 * kSampleRate);
    std::vector<std::int16_t> second(secondFrames * 2, 0);
    player.render(second.data(), secondFrames);

    const double straight = pitchMean(first, kOnsetSkip, 0.9);
    const double detuned = pitchMean(first, 5.0 + kOnsetSkip, 6.9);
    const double afterSeek = pitchMean(second, kOnsetSkip, 0.9);
    const double reachRatio = straight > 0.0 ? detuned / straight : 0.0;
    const double seekRatio = straight > 0.0 ? afterSeek / straight : 0.0;
    std::printf("    pitch: pass 1 start %.1f Hz, after the 0xD8 %.1f Hz (x%.3f, expect 1.380)\n",
                straight, detuned, reachRatio);
    std::printf("    pitch: pass 2 after a seek back %.1f Hz (x%.3f, expect 1.000)\n", afterSeek,
                seekRatio);
    check(reachRatio > 1.2, "the 0xD8 does raise the pitch when the cursor reaches it");
    check(std::fabs(seekRatio - 1.0) < 0.02,
          "a seek back past the 0xD8 leaves no tuning applied (resetToFrame clears modulation)");
  }

  // ---------------------------------------------------------------------------------------------
  std::printf("[5] the FF5 depth RAMP: the swing GROWS in for three LFO cycles (docs/175 WP-D)\n");
  {
    // THE DEFECT THIS PINS. The user's report was "FF5 vibrato delay 2x too fast". The delay itself
    // was already right (docs/58 raw ticks, and the ff5spc.asm handlers agree: `$07b7` stores the
    // operand raw, `$0462` reloads it at note-on, `$0355` decrements it once per musical tick beside
    // the note-duration counter). What was wrong is what happens AFTER the delay: the cartridge's
    // amplitude routine `$0d17` annotates itself "envelope (3 cycles)" with the multipliers 1/4, 1/2,
    // 3/4 then full, and our player jumped to full depth on the delay's expiry — so the full swing
    // arrived in about a third of the cartridge's time, which is what the ear reports as "too fast".
    //
    // MEASURED on the spcplay oracle before this fix (Sealed Away, rate 20 = 5.3 Hz, delay 24):
    // the swing reached 1/4 (9 cents) at the delayed onset, 1/2 (18) one period later and full
    // (36) after three, while ours read 21 cents inside the first 100 ms and full by 0.3 s.
    //
    // WHAT THIS CATCHES: two renders of the SAME sequence, one with the flag and one without. With
    // it the spread is small in the first LFO cycle and large by the fourth; without it every window
    // measures the same. A build whose ramp is deleted, or whose ramp duration is not 3/rateHz,
    // fails the ratio check. It does NOT verify the delay (section [1] does) and it does not verify
    // that the SHELL SETS THE FLAG — that is `--selftest-songlist-preview`'s "ramp=" report.
    Sequence seq;
    seq.ppqn = 48;
    seq.length = 8192;
    seq.size = 8192 - 0x10;
    Track track;
    track.offset = 0x20;
    g_offset = 0x20;
    // No delay (0 ticks) so the ramp is the only time-varying thing in the note, rate code 1 ->
    // 5.3 Hz-ish, deep depth so the swing is easy to measure.
    track.events.push_back(control(0xB4, 3, 0, 0, 1, 6));
    track.events.push_back(control(0xB5, 1, 0, kDeepDepth, 0, 0));
    track.events.push_back(note(0, 2000, 84));
    track.reachedEnd = true;
    seq.tracks.push_back(std::move(track));

    const auto renderWith = [&seq](bool ramp) {
      akseq::play::PlayerOptions options;
      options.sampleRate = kSampleRate;
      options.playbackSeconds = 0.0;
      options.fadeSeconds = 0.0;
      options.loop = false;
      options.ff5VibratoDepthRamp = ramp;
      akseq::play::Player player(seq, options);
      const std::size_t frames = static_cast<std::size_t>(4.0 * kSampleRate);
      std::vector<std::int16_t> pcm(frames * 2, 0);
      player.render(pcm.data(), frames);
      return pcm;
    };
    const std::vector<std::int16_t> ramped = renderWith(true);
    const std::vector<std::int16_t> instant = renderWith(false);

    // One window per LFO cycle. The rate code 1 with shape 6 is 6.25 Hz (docs/82), a 0.16 s period,
    // so these windows are the driver's four envelope steps.
    const double w1 = pitchSpread(ramped, 0.10, 0.24);
    const double w2 = pitchSpread(ramped, 0.28, 0.42);
    const double w4 = pitchSpread(ramped, 0.62, 0.80);
    const double i1 = pitchSpread(instant, 0.10, 0.24);
    const double i4 = pitchSpread(instant, 0.62, 0.80);
    std::printf("    ramped:  first cycle %.3f, second %.3f, fourth %.3f\n", w1, w2, w4);
    std::printf("    instant: first cycle %.3f, fourth %.3f\n", i1, i4);

    check(w4 > 3.0 * w1, "the depth grows across the envelope (fourth cycle far wider than the first)");
    check(w2 > w1, "the second cycle is already wider than the first (the 1/2 step)");
    // THE A/B THAT MAKES THIS A PIN RATHER THAN A SELF-CONSISTENT CHECK: the SAME early window, with
    // and without the flag. The ramp must make it measurably flatter; a build that ignores the flag
    // renders both identical (the old instant-depth render, which is the defect).
    check(w1 < 0.5 * i1, "the flag makes the first LFO cycle measurably flatter than the instant render");
    // and by the fourth cycle the two agree, so the flag only changes the GROWTH and not the depth.
    check(std::fabs(w4 - i4) < 0.35 * i4, "once the envelope completes, the ramp render matches the instant one");
  }

  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
