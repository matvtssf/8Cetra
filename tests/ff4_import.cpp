// Akao Sequencer — the FF4 import, in Replace Soundbank mode. Three defects the user reported, each
// pinned by a check that FAILS against the code as it was:
//
//   1. "FF4 samples imported are not looping correctly."
//      Measured cause: in Replace mode the converter still emitted FF7 program numbers, and the FF4
//      bank indexes its articulations by FF4 SAMPLE ID, so `program % 22` selected a different
//      instrument. For The Prelude that meant FF7 program 42 (a sustaining string ensemble, sample 1)
//      resolving to row 20 - sample 21, a ONE-SHOT timbale. The loop machinery itself was fine, and
//      section [2] measures that separately so the two claims cannot be confused: every looped
//      articulation in the bank keeps sounding for two seconds, every one-shot decays to zero.
//
//   2. "They're not mapping correctly (wrong samples play)."
//      `AkaoBank::programMap`, filled by `buildFf4Bank`, is now the authority for an FF4 bank, and
//      `SnesConvertOptions::replaceSoundbank` makes the converter emit the sample id. Section [2]
//      checks the map is exact for all 22 ids - including id 22, where the old modulo gave ROW 0.
//
//   3. "It is showing the song looping like a hundred times... it should only play once through and
//      then loop when loop is enabled."
//      Two causes, both pinned in [3]: the infinite FF4 loop was written as FF7 `0xC9` operand 0,
//      which the format defines as 256 PASSES (measured: 789,504 expanded ticks for The Prelude, read
//      by the transport as 3h15m), and `layOutSequence` pointed `track.loopPoint` at the `0xC8` itself
//      rather than at the body's first event, which made the Player's loop lookup fail - so the
//      transport showed a DISABLED "no loop" and the toggle the user asked for could not be turned on.
//
// =============================================================================
// WHAT THIS TEST DOES NOT CATCH
// =============================================================================
//
//   1. IT DOES NOT IDENTIFY A SAMPLE BY EAR. The mapping is pinned structurally (programMap) and by
//      behaviour (a looped row sustains, a one-shot does not), but "sample 4 is really a harp" rests
//      on FF4SNES/instruments.json's own measurements, not on this file.
//   2. IT DOES NOT TEST THE FF7 BANK. The program map is empty for a bank read out of a PSF and every
//      FF7 path depends on that; `akao_bank_collections` and the gate suites cover those.
//   3. IT DOES NOT TEST AN SPC-RESTRICTED BANK. `buildFf4Bank(rom, spc)` orders rows by ARAM upload
//      address; the map is what makes that safe, and this file only builds the full 22-row bank.
//   4. IT DOES NOT PROVE THE EXPORTED PSF LOOPS. FF7's `0xC9` operand cannot express "for ever", so a
//      single pass is written and the loop POINT is in the file for the sequencer to use. What a real
//      FF7 driver does with a one-pass loop file is not measured here.
//   5. IT DOES NOT TOUCH THE MODAL OR THE SHELL. `--snes-song` in the application path is the wiring
//      this file cannot see (AGENTS.md rule 5: confirm the wiring, not only the mechanism).

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "akseq/codec/akao/akao_encode.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/akao_snes_v1.h"
#include "akseq/codec/snes/akao_snes_import_driver.h"
#include "akseq/edit/effect_lanes.h"
#include "akseq/play/akao_bank.h"
#include "akseq/chip/spu_pitch.h"
#include "akseq/play/lfo_forms.h"  // LfoForm: the emitted shape's loop length is part of the rate law
#include "akseq/play/player.h"
#include "akseq/play/timeline_expand.h"
#include "test_harness.h"

namespace {
// One PSX ADPCM block: 16 bytes carrying 28 samples. Named here because this test measures the bank in
// bytes and the loops in blocks, and neither should be a bare 28.
constexpr std::size_t kSpuBlockSamples = 28u;

namespace akao = akseq::codec::akao;
namespace snes = akseq::codec::snes;

std::string envValue(const char* name) {
#ifdef _MSC_VER
  char* buffer = nullptr;
  std::size_t size = 0;
  if (_dupenv_s(&buffer, &size, name) != 0 || buffer == nullptr) return {};
  std::string value(buffer);
  std::free(buffer);
  return value;
#else
  const char* value = std::getenv(name);
  return value == nullptr ? std::string() : std::string(value);
#endif
}

bool fileExists(const std::string& path) {
  std::ifstream probe(path, std::ios::binary);
  return static_cast<bool>(probe);
}

std::string findFf4Rom() {
  const std::string fromEnv = envValue("AKSEQ_FF4_ROM");
  if (!fromEnv.empty()) return fileExists(fromEnv) ? fromEnv : std::string();
  const char* candidates[2] = {"I:/music work/spc/ff4/Final Fantasy II (USA).sfc",
                               "I:/Emulators/SNES/ROMs/Final Fantasy IV (Japan).sfc"};
  for (const char* candidate : candidates) {
    if (fileExists(candidate)) return candidate;
  }
  return {};
}

std::vector<std::uint8_t> readAll(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(in),
                                   std::istreambuf_iterator<char>());
}

double rms(const std::vector<std::int16_t>& pcm, std::size_t from, std::size_t count) {
  double sum = 0.0;
  std::size_t n = 0;
  for (std::size_t i = from; i < from + count && i < pcm.size(); ++i) {
    const double v = static_cast<double>(pcm[i]);
    sum += v * v;
    ++n;
  }
  return n == 0 ? 0.0 : std::sqrt(sum / static_cast<double>(n));
}

// THE FUNDAMENTAL OF A PERIODIC STRETCH, by normalised autocorrelation. The SMALLEST lag within 2% of
// the best correlation wins, because a lag of two periods correlates almost as well as one and picking
// the strongest would report half the pitch. Returns 0 when nothing periodic is found.
//
// `lagLimit` MATTERS NOW THAT LOOPS ARE LENGTHENED. A repeated loop body is periodic at the REPEAT length
// as well as at the waveform's period, and the repeat is the longer and stronger of the two: searching
// lags up to count/2 found the repeat (a 16 Hz "fundamental" for a 1 kHz flute) instead of the waveform.
// The caller passes a limit comfortably below the shortest repeat so the estimate is the pitch, not the
// loop's own repetition rate.
double estimateF0(const std::vector<std::int16_t>& pcm, std::size_t from, std::size_t count,
                  double rate, std::size_t lagLimit = 3000) {
  if (from >= pcm.size()) return 0.0;
  count = std::min(count, pcm.size() - from);
  if (count < 1024) return 0.0;
  double mean = 0.0;
  for (std::size_t i = 0; i < count; ++i) mean += pcm[from + i];
  mean /= static_cast<double>(count);

  const std::size_t maxLag = std::min<std::size_t>(count / 2, lagLimit);
  std::vector<double> score(maxLag + 1, 0.0);
  double best = 0.0;
  for (std::size_t lag = 4; lag <= maxLag; ++lag) {
    double sab = 0.0;
    double sa = 0.0;
    double sb = 0.0;
    for (std::size_t i = 0; i + lag < count; ++i) {
      const double x = static_cast<double>(pcm[from + i]) - mean;
      const double y = static_cast<double>(pcm[from + i + lag]) - mean;
      sab += x * y;
      sa += x * x;
      sb += y * y;
    }
    score[lag] = (sa > 0.0 && sb > 0.0) ? sab / std::sqrt(sa * sb) : 0.0;
    if (score[lag] > best) best = score[lag];
  }
  if (best < 0.5) return 0.0;
  std::size_t bestLag = 0;
  for (std::size_t lag = 4; lag <= maxLag; ++lag) {
    if (score[lag] >= best * 0.98) {
      bestLag = lag;
      break;
    }
  }
  if (bestLag == 0) return 0.0;
  // SUB-SAMPLE RESOLUTION, which the integer lag alone does not have: one lag step at the flute's pitch
  // is 44 -> 43 samples, i.e. 40 cents, so a 6-cent correction is invisible to it. A parabola through the
  // correlation peak recovers the fractional lag (to well under a cent here).
  double refined = static_cast<double>(bestLag);
  if (bestLag > 4 && bestLag < maxLag) {
    const double a = score[bestLag - 1];
    const double b = score[bestLag];
    const double c = score[bestLag + 1];
    const double denom = a - 2.0 * b + c;
    if (std::fabs(denom) > 1e-12) {
      const double delta = 0.5 * (a - c) / denom;
      if (std::fabs(delta) < 1.0) refined = static_cast<double>(bestLag) + delta;
    }
  }
  return rate / refined;
}

// A SPECTRAL peak, for the pitch-range renders: `estimateF0` is autocorrelation and can lock onto the
// repetition rate of a tiny looped sample instead of the waveform's fundamental, which made the octave-copy
// measurement ambiguous. This scans the magnitude spectrum with a Hann window and returns the strongest bin.
double spectralPeakHz(const std::vector<std::int16_t>& pcm, std::size_t from, std::size_t count,
                      double rate) {
  count = std::min<std::size_t>(count, pcm.size() > from ? pcm.size() - from : 0);
  if (count < 2048) return 0.0;
  const std::size_t n = std::min<std::size_t>(count, 8192);
  std::vector<double> window(n);
  for (std::size_t i = 0; i < n; ++i) {
    window[i] = static_cast<double>(pcm[from + i]) * (0.5 - 0.5 * std::cos(2.0 * 3.14159265358979323846 * i / (n - 1)));
  }
  double bestHz = 0.0;
  double bestPower = 0.0;
  for (double hz = 50.0; hz <= 8000.0; hz += 2.0) {
    const double omega = 2.0 * 3.14159265358979323846 * hz / rate;
    double re = 0.0;
    double im = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
      re += window[i] * std::cos(omega * i);
      im -= window[i] * std::sin(omega * i);
    }
    const double power = re * re + im * im;
    if (power > bestPower) {
      bestPower = power;
      bestHz = hz;
    }
  }
  return bestHz;
}

akao::Event makeEvent(std::uint32_t offset, std::uint8_t opcode, std::uint8_t operands,
                      std::int32_t tick, akao::Category category, const char* name) {
  akao::Event e;
  e.offset = offset;
  e.opcode = opcode;
  e.operandBytes = operands;
  e.tick = tick;
  e.category = category;
  e.mnemonic = name;
  return e;
}

akao::Event noteEvent(std::uint32_t offset, std::int32_t tick, std::int32_t duration) {
  akao::Event e = makeEvent(offset, 0x0B, 0, tick, akao::Category::Note, "Note");
  e.duration = duration;
  e.deltaTime = duration;
  e.key = 60;
  return e;
}

// One held note through the given bank, for `seconds`, left channel only.
std::vector<std::int16_t> renderNote(const akseq::play::AkaoBank& bank, int program, int key,
                                     double seconds,
                                     akseq::play::PitchRange range = akseq::play::PitchRange::Clamp) {
  akao::Sequence seq;
  seq.ppqn = 48;
  seq.length = 4096;
  seq.size = static_cast<std::uint16_t>(4096 - 0x10);
  akao::Track track;
  track.offset = 0x20;
  akao::Event change = makeEvent(0x21, 0xA1, 1, 0, akao::Category::Control, "ProgramChange");
  change.operand = program;
  track.events.push_back(change);
  akao::Event note = noteEvent(0x22, 6, 400000);
  // THE ARTICULATION'S OWN UNITY KEY, not the fixture's default 60: at 0x1000 the voice consumes one
  // source sample per output sample, so the render is the sample. A key that is not unity resamples it
  // and the loop-level comparison would be measuring the resampler's envelope instead.
  note.key = key;
  track.events.push_back(note);
  track.reachedEnd = true;
  seq.tracks.push_back(std::move(track));

  akseq::play::PlayerOptions options;
  options.bank = std::make_shared<const akseq::play::AkaoBank>(bank);
  options.loop = false;
  options.playbackSeconds = seconds;
  options.pitchRange = range;
  akseq::play::Player player(seq, options);
  const std::size_t frames = static_cast<std::size_t>(seconds * 44100.0);
  std::vector<std::int16_t> stereo(frames * 2, 0);
  player.render(stereo.data(), frames);
  std::vector<std::int16_t> left(frames, 0);
  for (std::size_t f = 0; f < frames; ++f) left[f] = stereo[f * 2];
  return left;
}

// A one-track sequence with a counted loop over its opening body, laid out the way the FF7 DECODER
// lays one out (body first, then the LoopUntil, then the rest of the music).
//
// `loopPointAtC8` selects the WRONG convention on purpose - `loopPoint` = the LoopStart's own byte -
// so section [1] can prove the check sees the difference rather than passing either way.
akao::Sequence loopedSequence(bool loopPointAtC8) {
  akao::Sequence seq;
  seq.ppqn = 48;
  seq.reverbType = 1;
  akao::Track track;
  track.offset = 0x14;
  track.events.push_back(makeEvent(0x20, 0xC8, 0, 0, akao::Category::Loop, "LoopStart"));
  track.events.push_back(noteEvent(0x21, 0, 48));   // the loop body's first event
  track.events.push_back(noteEvent(0x22, 48, 48));
  akao::Event until = makeEvent(0x30, 0xC9, 1, 96, akao::Category::Loop, "LoopUntil");
  until.raw[0] = 2;
  until.operand = 2;
  track.events.push_back(until);
  track.events.push_back(noteEvent(0x31, 144, 48));  // music after the loop
  track.events.push_back(makeEvent(0x32, 0xA0, 0, 192, akao::Category::End, "End"));
  track.reachedEnd = true;
  track.loops = true;
  track.loopEnd = 0x30;
  track.loopPoint = loopPointAtC8 ? 0x20u : 0x21u;
  seq.tracks.push_back(std::move(track));
  seq.length = 0x33;
  seq.size = static_cast<std::uint16_t>(0x33 - 0x10);
  return seq;
}

// THE LOOP-AWARE FF4 -> FF7 VIBRATO RATE CODE, from the measured laws rather than from the converter's
// output (docs/82 section 1.1/1.2 and docs/32 section 2.1, shipped in commit 59eabf4):
//   * FF4's rate law is 107/(operand2 >> 1) Hz (measured; the operand is a divisor the driver halves);
//   * FF7's LFO advances ONE TABLE ENTRY per `rate` effects clocks at 243.858 Hz, so the audible cycle of
//     a form is loopEntries x rate / 243.858 - the loop length is part of the rate law;
//   * the FF4 replace path emits SHAPE 2, whose loop is two entries (kForm02), so code = 243.858/(f x 2),
//     rounded to the nearest log-distance on FF7's integer grid.
// The old law (`6.25/code`, i.e. the shape 6 39-entry law) is what rendered FF4's 4.28 Hz as a 60 Hz buzz.
int ff4LoopAwareVibratoCode(int operand) {
  constexpr double kFf4VibratoRateK = 107.0;   // Hz, measured (docs/32 section 2.1)
  constexpr double kFf7LfoStepHz = 243.858;    // table entries per second (docs/82 section 1.1)
  const akseq::play::LfoForm* shape2 = akseq::play::lfoForm(2);
  const int loopEntries = shape2 != nullptr ? static_cast<int>(shape2->count - 3 - shape2->loopStart) : 2;
  const int divisor = operand >> 1;  // the driver's own halving
  if (divisor <= 0) return 1;
  const double targetHz = kFf4VibratoRateK / static_cast<double>(divisor);
  int best = 1;
  double bestError = 1e9;
  for (int code = 1; code <= 127; ++code) {
    const double hz = kFf7LfoStepHz / (static_cast<double>(code) * loopEntries);
    const double error = std::fabs(std::log2(hz / targetHz));
    if (error < bestError) {
      bestError = error;
      best = code;
    }
  }
  return best;
}

}  // namespace

int main() {
  using akseq::chip::test::finish;
  // UNBUFFERED, so a crash does not take the output with it. This test segfaults partway through and the
  // redirected stdout buffer was being lost, which made "no output at all" look like a crash before the first
  // print when the log shows two seconds of work first. Cheap, permanent, and it makes the next crash
  // locatable instead of silent.
  std::setvbuf(stdout, nullptr, _IONBF, 0);

  // =============================================================================================
  // [1] THE LOOP CONTRACT, fixture-free: the Player finds a loop whose `loopPoint` is the BODY'S
  //     FIRST EVENT, and does NOT find one whose `loopPoint` is the LoopStart itself. The second half
  //     is the falsifier - it is the exact state the SNES converter used to emit.
  // =============================================================================================
  std::printf("[1] the Player's loop lookup: body-first vs LoopStart-first\n");
  {
    akao::Sequence seq = loopedSequence(/*loopPointAtC8=*/false);
    akseq::play::PlayerOptions options;
    options.loop = true;
    options.playbackSeconds = 1.0;
    akseq::play::Player player(seq, options);
    std::printf("  body-first loopPoint 0x21: hasLoop=%d loopStart=%d loopEnd=%d looping=%d\n",
                player.hasLoop() ? 1 : 0, player.loopStartTick(), player.loopEndTick(),
                player.looping() ? 1 : 0);
    AKSEQ_CHECK(player.hasLoop());
    AKSEQ_CHECK_EQ(player.loopStartTick(), 0);
    AKSEQ_CHECK(player.loopEndTick() > player.loopStartTick());
    AKSEQ_CHECK(player.looping());

    akao::Sequence old = loopedSequence(/*loopPointAtC8=*/true);
    akseq::play::Player oldPlayer(old, options);
    std::printf("  LoopStart-first loopPoint 0x20 (the old output): hasLoop=%d (must be 0)\n",
                oldPlayer.hasLoop() ? 1 : 0);
    AKSEQ_CHECK(!oldPlayer.hasLoop());
  }

  // =============================================================================================
  // [1b] A PAN WRITTEN BEFORE A NOTE IS IN FORCE AT THAT NOTE.
  //
  // THE USER'S REPORT, against Zeromus (FF4's "The Final Battle"): "It doesn't sound like the panning
  // is taking effect before a note starts, so later in the song when it bounces between the right and
  // left speakers, it bounces out of order." The FF4 converter writes a `0xF3` pan immediately before
  // the note it applies to (the disassembly of the converted song shows `AA Pan 110` then `Note` on the
  // SAME tick, then `AA Pan 17` then `Note` on the next). The Player's within-frame order put
  // `CueKind::Pan` AFTER `CueKind::NoteOn`, and the note-on latches the track's pan - so every note in
  // the bounce played with the PREVIOUS pan, which is exactly "out of order": the alternation arrives
  // one note late, and the first note of the run plays centred.
  //
  // THIS SECTION IS FIXTURE-FREE, so it fails on a machine without the ROM. It checks the two facts the
  // hardware makes true and the old ordering broke:
  //   * a Pan that shares a frame with a NoteOn is part of the state that NoteOn attacks under;
  //   * a Pan written during a HELD note moves that note (the DSP's pan is a voice register write, not
  //     a value latched at key-on - the same reason `CueKind::Volume` updates the sounding voice).
  // =============================================================================================
  std::printf("[1b] pan-before-note: a same-tick Pan is in force at the NoteOn\n");
  {
    const auto control = [](std::uint32_t offset, std::uint8_t opcode, std::int32_t tick,
                            std::int32_t value) {
      akao::Event e = makeEvent(offset, opcode, 1, tick, akao::Category::Control, "Pan");
      e.operand = value;
      e.raw[0] = static_cast<std::uint8_t>(value);
      return e;
    };
    const auto play = [](const akao::Sequence& seq, std::vector<akseq::play::Player::CueRecord>* out) {
      akseq::play::PlayerOptions options;
      options.playbackSeconds = 0.0;
      options.fadeSeconds = 0.0;
      akseq::play::Player player(seq, options);
      player.startCueTrace();
      const std::size_t frames = 44100 * 2;
      std::vector<std::int16_t> pcm(frames * 2, 0);
      player.render(pcm.data(), frames);
      std::vector<akseq::play::Player::CueRecord> recs(akseq::play::Player::kCueTraceMaxRead);
      std::uint64_t cursor = 0;
      std::uint64_t skipped = 0;
      std::size_t n = 0;
      while ((n = player.peekCues(cursor, recs.data(), recs.size(), &cursor, &skipped)) > 0) {
        out->insert(out->end(), recs.begin(), recs.begin() + static_cast<std::ptrdiff_t>(n));
        if (n < recs.size()) break;
      }
    };

    // ---- (a) SAME-TICK PAN + NOTE -----------------------------------------------------------------
    // Four notes, each preceded on its OWN tick by the pan it must be played with. The values alternate
    // 110 (right) and 17 (left) - the Final Battle's bounce - so a one-note-late pan turns R,L,R,L into
    // C,R,L,R. Nothing here depends on the FF4 converter: it is the Player's ordering, which is where
    // the defect is.
    {
      akao::Sequence seq;
      seq.ppqn = 48;
      seq.length = 8192;
      seq.size = static_cast<std::uint16_t>(8192 - 0x10);
      akao::Track track;
      track.offset = 0x20;
      std::uint32_t offset = 0x20;
      const int pans[4] = {110, 17, 110, 17};
      for (int i = 0; i < 4; ++i) {
        track.events.push_back(control(offset++, 0xAA, i * 48, pans[i]));
        akao::Event note = noteEvent(offset++, i * 48, 46);
        note.key = 60;
        track.events.push_back(note);
      }
      track.reachedEnd = true;
      seq.tracks.push_back(std::move(track));

      std::vector<akseq::play::Player::CueRecord> recs;
      play(seq, &recs);
      int noteOns = 0;
      int wrongSide = 0;
      int wrongRatio = 0;
      for (const auto& r : recs) {
        if (std::string(akseq::play::cueKindName(r.kind)) != "NoteOn") continue;
        const int expected = pans[noteOns % 4];
        ++noteOns;
        const bool wantRightLouder = expected > 64;
        if (wantRightLouder ? !(r.volumeRight > r.volumeLeft) : !(r.volumeLeft > r.volumeRight)) {
          ++wrongSide;
        }
        // AND THE RATIO, not only the side: the pan is a per-side volume, so 110 must give left/right
        // = (127-110)/63 = 0.2698 and 17 must give 3.766. A "side" check alone would pass a pan of 65.
        if (r.volumeLeft > 0 && r.volumeRight > 0) {
          const double leftGain = expected <= 64 ? 1.0 : (127.0 - expected) / 63.0;
          const double rightGain = expected >= 64 ? 1.0 : expected / 64.0;
          const double want = leftGain / rightGain;
          const double got = static_cast<double>(r.volumeLeft) / static_cast<double>(r.volumeRight);
          if (std::fabs(got - want) > 0.02) ++wrongRatio;
        }
      }
      std::printf("  same-tick Pan+Note: %d note-on(s), %d with the wrong louder side, %d with the wrong "
                  "L/R ratio\n", noteOns, wrongSide, wrongRatio);
      AKSEQ_CHECK_EQ(noteOns, 4);
      AKSEQ_CHECK_EQ(wrongSide, 0);
      AKSEQ_CHECK_EQ(wrongRatio, 0);
    }

    // ---- (b) PAN DURING A HELD NOTE -----------------------------------------------------------------
    // The voice register is written when the command executes, so a held note moves with it. The old
    // Pan case only stored `panOfTrack_`, so the note did not move until the NEXT key-on.
    {
      akao::Sequence seq;
      seq.ppqn = 48;
      seq.length = 8192;
      seq.size = static_cast<std::uint16_t>(8192 - 0x10);
      akao::Track track;
      track.offset = 0x20;
      std::uint32_t offset = 0x20;
      track.events.push_back(control(offset++, 0xAA, 0, 64));   // centred
      akao::Event held = noteEvent(offset++, 0, 400);           // held through the pan
      held.key = 60;
      track.events.push_back(held);
      track.events.push_back(control(offset++, 0xAA, 96, 17));  // left, mid-note (tick 96)
      track.reachedEnd = true;
      seq.tracks.push_back(std::move(track));
      std::vector<akseq::play::Player::CueRecord> recs;
      play(seq, &recs);
      bool sawLatePan = false;
      bool latePanMovedVoice = false;
      for (const auto& r : recs) {
        if (std::string(akseq::play::cueKindName(r.kind)) != "Pan") continue;
        if (r.a != 17) continue;
        sawLatePan = true;
        latePanMovedVoice = r.volumeLeft > r.volumeRight;
      }
      std::printf("  mid-note Pan: cue seen=%d, the sounding voice moved left=%d\n", sawLatePan ? 1 : 0,
                  latePanMovedVoice ? 1 : 0);
      AKSEQ_CHECK(sawLatePan);
      AKSEQ_CHECK(latePanMovedVoice);
    }
  }

  // =============================================================================================
  // [2] THE FF4 BANK: what loops, what it encodes, what a program selects, and what sounds.
  // =============================================================================================
  const std::string romPath = findFf4Rom();
  if (romPath.empty()) {
    std::printf("\n*** SKIPPED: NO FF4 ROM FOUND - sections [2] and [3] DID NOT RUN ***\n");
    std::printf("*** looked at $AKSEQ_FF4_ROM and I:/music work/spc/ff4/Final Fantasy II (USA).sfc\n");
    std::printf("*** A skip is not a pass.\n");
    return 3;  // CTest maps 3 to SKIPPED via SKIP_RETURN_CODE
  }
  const std::vector<std::uint8_t> rom = readAll(romPath);
  AKSEQ_CHECK(!rom.empty());

  const akseq::play::Ff4Bank built = akseq::play::buildFf4Bank(rom, {});
  AKSEQ_CHECK(built.ok());
  if (!built.ok()) {
    std::printf("  FF4 bank build failed: %s\n", built.error.c_str());
    return finish("ff4_import");
  }

  std::printf("\n[2] the FF4 bank: %zu row(s), %u bytes of SPU ADPCM\n", built.rows.size(),
              built.bank.sampleSize);
  {
    // The looped set is the audio-verified one from FF4SNES/instruments.json, whose 'source' field
    // records a measurement per id (looped/one-shot, duration, sustain). Pinned as a SET because the
    // split decides whether a sustained part can sustain at all.
    const std::set<int> kLoopedIds = {1, 2, 3, 5, 6, 7, 9, 11, 16, 22};
    std::set<int> looped;
    for (const auto& row : built.rows) {
      if (row.looped) looped.insert(row.sampleId);
    }
    std::printf("  looped ids:");
    for (const int id : looped) std::printf(" %d", id);
    std::printf("  (%zu looped, %zu one-shot)\n", looped.size(), built.rows.size() - looped.size());
    AKSEQ_CHECK(looped == kLoopedIds);

    // The ENCODED data has to carry the flags the Player acts on: one Loop-Start block AT the loop
    // point (which is also what latches the repeat address from the data) and End|Repeat on the last
    // block; a one-shot must carry neither and must end with End+Mute.
    std::size_t flagErrors = 0;
    for (std::size_t i = 0; i < built.rows.size(); ++i) {
      const akseq::play::Ff4BankRow& row = built.rows[i];
      const std::size_t first = row.spuStart - built.bank.spuDest;
      const std::size_t blocks = row.spuSamples / 28u * 16u / 16u;
      int startBlocks = 0;
      std::size_t startAt = 0;
      for (std::size_t b = 0; b < blocks; ++b) {
        if ((built.bank.samples[first + b * 16u + 1u] & 0x04u) != 0) {
          ++startBlocks;
          startAt = b;
        }
      }
      const std::uint8_t lastFlags = built.bank.samples[first + (blocks - 1) * 16u + 1u];
      if (row.looped) {
        const bool ok = startBlocks == 1 && startAt == (row.spuLoop - row.spuStart) / 16u &&
                        (lastFlags & 0x03u) == 0x03u;
        if (!ok) {
          ++flagErrors;
          std::printf("  row %zu (sample %d): LOOPED but the flags are wrong: %d start block(s) at "
                      "%zu, last flags 0x%02X\n", i, row.sampleId, startBlocks, startAt, lastFlags);
        }
      } else if (startBlocks != 0 || (lastFlags & 0x03u) != 0x01u) {
        ++flagErrors;
        std::printf("  row %zu (sample %d): ONE-SHOT but the flags are wrong: %d start block(s), "
                    "last flags 0x%02X\n", i, row.sampleId, startBlocks, lastFlags);
      }
    }
    AKSEQ_CHECK_EQ(flagErrors, 0u);

    // THE PROGRAM MAP. Sample ids are 1-based and the articulation list is 0-based, so this is the
    // one place the mapping can be wrong - and it was: the old rule gave `22 % 22 = 0`.
    std::size_t mapErrors = 0;
    for (std::size_t i = 0; i < built.rows.size(); ++i) {
      const int id = built.rows[i].sampleId;
      if (static_cast<std::size_t>(id) >= built.bank.programMap.size() ||
          built.bank.programMap[static_cast<std::size_t>(id)] != static_cast<std::int32_t>(i)) {
        ++mapErrors;
      }
    }
    AKSEQ_CHECK_EQ(mapErrors, 0u);
    AKSEQ_CHECK_EQ(built.bank.programMap[22], 21);  // the row the old modulo sent to 0
    AKSEQ_CHECK_EQ(built.bank.programMap[1], 0);    // and the one it sent to row 1
    std::printf("  program map: %zu entries, sample 22 -> row %d, sample 1 -> row %d\n",
                built.bank.programMap.size(), built.bank.programMap[22], built.bank.programMap[1]);

    // ---- THE BANK NAMES ITS OWN ARTICULATIONS, THROUGH THE SAME CALL THE PLAYER MAKES -------------
    //
    // The user's second report: "the names of the instruments are just ch1 ch2 etc and not using the
    // instrument names like they do in FF7". The track row asks for the name of the articulation a
    // program selects, so the name has to come from the BANK - whose articulations, in Replace Soundbank
    // mode, are FF4 samples addressed by FF4 sample id, not FF7 programs. `articulationForProgram` is
    // the Player's own mapping, so the row cannot be labelled with one instrument while another plays.
    std::size_t nameErrors = 0;
    for (int sampleId = 1; sampleId <= 22; ++sampleId) {
      const std::size_t articulation = built.bank.articulationForProgram(sampleId);
      if (built.bank.nameForArticulation(articulation) != snes::ff4SampleName(sampleId)) {
        ++nameErrors;
      }
    }
    AKSEQ_CHECK_EQ(nameErrors, 0u);
    // And the resolution is the map's own answer, not a second derivation that could drift from it.
    for (int sampleId = 1; sampleId <= 22; ++sampleId) {
      AKSEQ_CHECK_EQ(built.bank.articulationForProgram(sampleId),
                     static_cast<std::size_t>(built.bank.programMap[sampleId]));
    }
    std::printf("  articulation names: sample 1 -> '%s', sample 7 -> '%s' (22/22 resolve by sample "
                "id)\n", built.bank.nameForArticulation(built.bank.articulationForProgram(1)).c_str(),
                built.bank.nameForArticulation(built.bank.articulationForProgram(7)).c_str());

    // THE TWO NAME TABLES MUST AGREE. The bank labels its rows from `kFf4InstrumentNames` and the
    // mapping modal reads `codec::snes::ff4SampleName`; until this round they held DIFFERENT
    // vocabularies - the bank printed the descriptive guesses that FF4SNES/instruments.json
    // contradicts per id - so the same sample had two names and no way to tell which was measured.
    std::size_t nameMismatches = 0;
    for (const auto& row : built.rows) {
      if (row.name != snes::ff4SampleName(row.sampleId)) ++nameMismatches;
    }
    AKSEQ_CHECK_EQ(nameMismatches, 0u);

    // WHAT SOUNDS. Two seconds of a held note per sample id, through the bank, comparing the opening
    // 100 ms with the last 100 ms. A looped articulation keeps its level (measured 0.96..1.13 over the
    // 10); a one-shot decays to silence (measured exactly 0.0 over the 12). The thresholds are far
    // apart on purpose: this is a falsifier for "the samples do not loop", not a fidelity metric.
    std::size_t loopedSustained = 0;
    std::size_t oneShotDecayed = 0;
    double worstLoopedRatio = 100.0;
    double worstOneShotRatio = 0.0;
    for (int sampleId = 1; sampleId <= 22; ++sampleId) {
      const std::int32_t art = built.bank.programMap[static_cast<std::size_t>(sampleId)];
      if (art < 0) continue;
      const akseq::play::Ff4BankRow& row = built.rows[static_cast<std::size_t>(art)];
      const std::vector<std::int16_t> left = renderNote(built.bank, sampleId, row.unityKey, 2.0);
      const double head = rms(left, 2205, 4410);
      const double tail = rms(left, left.size() - 4410, 4410);
      const double ratio = head > 0.0 ? tail / head : 0.0;
      if (row.looped) {
        worstLoopedRatio = std::min(worstLoopedRatio, ratio);
        if (ratio > 0.5) ++loopedSustained;
      } else {
        worstOneShotRatio = std::max(worstOneShotRatio, ratio);
        if (ratio < 0.05) ++oneShotDecayed;
      }
    }
    std::printf("  2 s held note per sample id: %zu/10 looped keep >50%% of their level (worst %.2f); "
                "%zu/12 one-shots decay below 5%% (worst %.2f)\n",
                loopedSustained, worstLoopedRatio, oneShotDecayed, worstOneShotRatio);
    AKSEQ_CHECK_EQ(loopedSustained, 10u);
    AKSEQ_CHECK_EQ(oneShotDecayed, 12u);

    // ---- THE LOOP POINTS COME FROM THE LOOP TABLE'S OWN LAYOUT --------------------------------
    //
    // The ROM loop table is 4-byte entries indexed by SAMPLE ID, the offset being the u16 at +2 of the
    // entry. Two falsifiers for that reading, both of which the previous 2-byte `(id-1)` read failed:
    //
    //   * every LOOPED sample must have a non-zero offset inside itself. The old read gave eight of the
    //     ten looped samples an offset of ZERO, which is why FF4's flute looped its whole 21 ms sample -
    //     attack, silence and all - instead of its two-block wavetable loop;
    //   * every ONE-SHOT must have offset zero. The old read gave five one-shots a non-zero offset,
    //     which is meaningless for them but is exactly the kind of wrongness the check exists to catch.
    std::size_t loopedWithZero = 0;
    std::size_t oneShotWithLoopRegion = 0;
    std::size_t loopOutOfRange = 0;
    for (const auto& row : built.rows) {
      if (row.looped) {
        if (row.sourceLoopSample == 0) ++loopedWithZero;
        if (row.sourceLoopSample >= row.sourceSamples) ++loopOutOfRange;
      } else if (row.sourceLoopSample != row.sourceSamples) {
        // A one-shot carries no loop region at all: `sourceLoopSample == sourceSamples` is how the
        // build spells "nothing loops here" (see the field's comment in akao_bank.h).
        ++oneShotWithLoopRegion;
      }
    }
    std::printf("  loop offsets: %zu looped rows with offset 0, %zu one-shots claiming a loop region, "
                "%zu offsets outside the sample\n", loopedWithZero, oneShotWithLoopRegion,
                loopOutOfRange);
    AKSEQ_CHECK_EQ(loopedWithZero, 0u);
    AKSEQ_CHECK_EQ(oneShotWithLoopRegion, 0u);
    AKSEQ_CHECK_EQ(loopOutOfRange, 0u);

    // AND THE PITCH THE LOOP ENDS UP PLAYING AT. A PSX repeat address is a block address, so the encoded
    // loop is a whole number of 28-sample blocks and any residual length error is a pitch error. FF4's
    // flute is the case that matters - its ROM loop is TWO blocks, so the grid could be 386 cents out -
    // and the fix is not the pitch register but the loop's LENGTH: the build repeats a short loop body
    // until the snapped length is close to the ideal one. Measured directly: render the same articulation
    // twice, once as built and once with the residual correction removed from a copy of the bank, and the
    // ratio of the two fundamentals must be that correction in cents.
    {
      const std::int32_t fluteArt = built.bank.programMap[7];
      AKSEQ_CHECK(fluteArt >= 0);
      const akseq::play::Ff4BankRow& flute = built.rows[static_cast<std::size_t>(fluteArt)];
      AKSEQ_CHECK(flute.looped);
      std::printf("  flute (sample 7): loop starts %zu sample(s) in of %zu, repeated %zux, error "
                  "%.1f cents, correction %d cents\n",
                  flute.sourceLoopSample, flute.sourceSamples, flute.loopRepeats,
                  flute.loopLengthErrorCents, flute.loopPitchCorrectionCents);
      // THE EXTENSION IS WHAT MAKES THIS SMALL. A two-block loop at this ratio cannot land on the grid
      // within 100 cents; a repeated one can land within ten, and the pitch register only has to make up
      // the difference - which is the point, because that register retunes the ATTACK as well, and the
      // attack is 95 % of this sample.
      // THE EXACT SOLVE REPLACED EXTENSION AS THE MECHANISM. This used to assert `loopRepeats > 1` and a
      // residual under ten cents, because a two-block loop could not land on the grid at a fixed 44100 Hz and
      // had to be LENGTHENED until the error was small. With the rate as the dependent variable the loop is
      // exact, so the flute needs NO extension at all (the search prefers the fewest copies) and there is no
      // residual to correct. That is a stronger statement than the tolerance it replaces, so it is asserted
      // instead of the old tolerance: the looped waveform is a whole number of periods by construction.
      AKSEQ_CHECK(flute.loopRepeats >= 1u);
      AKSEQ_CHECK(std::fabs(flute.loopLengthErrorCents) <= 0.5);
      AKSEQ_CHECK_EQ(flute.loopPitchCorrectionCents, 0);
      AKSEQ_CHECK_EQ(flute.loopPitchCorrectionCents,
                     -static_cast<int>(std::llround(flute.loopLengthErrorCents)));

      akseq::play::AkaoBank uncorrected = built.bank;
      uncorrected.articulations[static_cast<std::size_t>(fluteArt)].fineTuneCents =
          flute.fineTuneCents;  // the loop correction removed, the instrument's tuning kept

      const std::vector<std::int16_t> withCorrection =
          renderNote(built.bank, 7, flute.unityKey, 2.0);
      const std::vector<std::int16_t> without =
          renderNote(uncorrected, 7, flute.unityKey, 2.0);
      // The lag limit keeps the estimate on the WAVEFORM's period rather than the repeat's: the flute's
      // pitch is about 1 kHz (a 44-sample lag) and its loop is thousands of samples long.
      const double f0With = estimateF0(withCorrection, 44100u * 3 / 2, 8192, 44100.0, 256);
      const double f0Without = estimateF0(without, 44100u * 3 / 2, 8192, 44100.0, 256);
      const double measuredCents =
          (f0Without > 0.0 && f0With > 0.0) ? 1200.0 * std::log2(f0With / f0Without) : 0.0;
      std::printf("  flute pitch: %.1f Hz with the correction, %.1f Hz without -> %+.0f cents "
                  "(the correction is %+d)\n",
                  f0With, f0Without, measuredCents, flute.loopPitchCorrectionCents);
      AKSEQ_CHECK(f0With > 0.0 && f0Without > 0.0);
      AKSEQ_CHECK(std::fabs(measuredCents - flute.loopPitchCorrectionCents) < 25.0);
      // AND IT IS THE WAVETABLE LOOP, NOT THE WHOLE SAMPLE: pitching the entire 21 ms sample up to the
      // note would give about 787 Hz, which is what the wrong loop table did before this round's fix.
      AKSEQ_CHECK(f0With > 900.0 && f0With < 1100.0);
    }

    // ---- dbass: DOES THE LOOP SEAM CLICK? ------------------------------------------------------
    //
    // THE USER'S REPORT: "some of the samples in FF4 are no longer looping properly as well (FF4's dbass for
    // example) so that will need to also be fix". dbass is sample 9.
    //
    // WHAT IS ALREADY PROVEN: the loop POINT is right. `akao_bank_collections` now compares every loaded
    // sample's loop against the driver's own (start, loop) table in ARAM, and dbass reads +1350 bytes there --
    // 2400 samples, exactly what the hardware programmed. So the report is not a wrong offset.
    //
    // WHAT THIS MEASURES, which is the part nothing did. dbass's loop body is 288 source samples (9 ms), which
    // at the 44100/32000 ratio is 396.9 SPU samples -- NOT a whole number of 28-sample blocks, so it cannot be
    // encoded as a loop directly. `chooseLoopRepeats` extends it, but the 128-block ceiling stops at 9
    // repetitions and leaves a -5.81 cent residual. That residual IS compensated through
    // `loopPitchCorrectionCents`, so the PITCH is right. What no compensation can fix is a SEAM: if the encoded
    // loop is not a whole number of waveform periods, the waveform STEPS at every wrap.
    //
    // A CLICK IS AN OUTLIER, NOT A LARGE VALUE. Every sample-to-sample step in a bass waveform can be big at a
    // zero crossing; a seam is distinguished by being far larger than the steps around it. So this compares the
    // largest step AT a seam against the largest step away from one, and the ratio is the thing to read.
    {
      const std::int32_t dbassArt = built.bank.programMap[9];
      AKSEQ_CHECK(dbassArt >= 0);
      if (dbassArt >= 0) {
        const akseq::play::Ff4BankRow& dbass = built.rows[static_cast<std::size_t>(dbassArt)];
        AKSEQ_CHECK(dbass.looped);
        // THE LOOP'S LENGTH IN OUTPUT SAMPLES, computed the way the BUILDER computes it rather than from the
        // SPU addresses. `chooseLoopRepeats` snaps the repeated source loop to whole 28-sample blocks, so the
        // encoded loop is `round(loopSource * ratio * repeats / 28) * 28` -- and the encoder pads, so this is
        // the designed length, which the measurement below then has to confirm in the rendered audio.
        //
        // AN EARLIER VERSION OF THIS CHECK DERIVED IT AS `(spuLoop - spuStart) / 9 * 16` AND WAS WRONG BY
        // EXACTLY 48 SAMPLES -- 3 blocks. It reported a period of 3536 where the audio repeats at 3584, and
        // the correlation test is what caught it: 0.46 at my number against 0.9985 at the real one. That is
        // the whole argument for measuring the render instead of trusting a formula over address fields whose
        // bases are not what they look like.
        // THE RATIO IS THE ROW'S OWN STORED RATE NOW, not 44100/32000: the exact loop solve chooses the rate
        // per row, so a formula assuming the native rate would be describing the OLD build rather than this
        // one. The articulation is the authority for what was actually stored.
        const std::int32_t dbassArtForRatio = built.bank.programMap[9];
        const double dbassRatio =
            (dbassArtForRatio >= 0 &&
             static_cast<std::size_t>(dbassArtForRatio) < built.bank.articulations.size())
                ? static_cast<double>(
                      built.bank.articulations[static_cast<std::size_t>(dbassArtForRatio)].storedRateHz) /
                      32000.0
                : 44100.0 / 32000.0;
        const std::size_t designedLoop =
            static_cast<std::size_t>(std::llround(static_cast<double>(dbass.sourceSamples - dbass.sourceLoopSample) *
                                                  dbassRatio * static_cast<double>(dbass.loopRepeats) / 28.0)) *
            28u;
        const std::size_t loopStart = dbass.spuSamples > designedLoop ? dbass.spuSamples - designedLoop : 0u;
        std::printf("  dbass (sample 9): loop starts %zu sample(s) in of %zu, repeated %zux, residual "
                    "%.1f cents, correction %d cents; encoded loop starts at %zu and runs %zu\n",
                    dbass.sourceLoopSample, dbass.sourceSamples, dbass.loopRepeats,
                    dbass.loopLengthErrorCents, dbass.loopPitchCorrectionCents, loopStart, designedLoop);
        AKSEQ_CHECK(designedLoop > 0u);

        const std::vector<std::int16_t> pcm = renderNote(built.bank, 9, dbass.unityKey, 6.0);
        AKSEQ_CHECK(pcm.size() > 44100u * 5u);
        if (designedLoop > 0u && pcm.size() > 44100u * 5u) {
          // A whole number of loop cycles into the sustain, so the window is entirely inside the loop.
          // FOUR loop lengths in, NOT eight: eight walked past the end of a 3-second render once the cap
          // allowed a longer loop, which made the correlation window empty and returned 0.0000 -- a total
          // failure wearing the costume of a measurement.
          const std::size_t from = loopStart + designedLoop * 4u;
          const std::size_t to = std::min(pcm.size() - 1u, from + designedLoop * 4u);
          double maxAtSeam = 0.0;
          double maxAwayFromSeam = 0.0;
          std::size_t seams = 0;
          for (std::size_t n = from; n + 1u < to; ++n) {
            const double step = std::fabs(static_cast<double>(pcm[n + 1]) - static_cast<double>(pcm[n]));
            // Distance to the nearest wrap, measured in output samples from the first seam at or after `from`.
            const std::size_t sinceLoopStart = (n + 1u) - loopStart;
            const std::size_t intoLoop = sinceLoopStart % designedLoop;
            const bool atSeam = intoLoop < 2u || intoLoop + 2u >= designedLoop;
            if (atSeam) {
              if (step > maxAtSeam) maxAtSeam = step;
              ++seams;
            } else if (step > maxAwayFromSeam) {
              maxAwayFromSeam = step;
            }
          }
          const double ratio = maxAwayFromSeam > 0.0 ? maxAtSeam / maxAwayFromSeam : 0.0;
          std::printf("  dbass seam: %zu seam sample(s) measured, worst step AT a seam %.0f, worst step away "
                      "%.0f, ratio %.2f\n",
                      seams, maxAtSeam, maxAwayFromSeam, ratio);
          // A seam that steps no harder than the waveform elsewhere is a seamless loop. The bar is generous
          // because this is a bass waveform with large legitimate steps; a CLICK would be several times this.
          AKSEQ_CHECK(seams > 0u);
          AKSEQ_CHECK(ratio < 3.0);

          // ---- AND THE POSITION-INDEPENDENT PROOF, so the ratio above cannot be a wrong-position artefact
          //
          // The seam test compares steps at positions I compute, so a bug in that arithmetic would make it
          // vacuous rather than failing -- exactly the "check that cannot detect the bug" trap. This closes
          // that: a loop is SEAMLESS precisely when the waveform REPEATS with the loop's period. So correlate
          // the sustained audio against itself shifted by the loop length, and against a shift that is a few
          // samples off it. A seamless loop gives a near-perfect correlation at exactly the period and a
          // poorer one beside it; if the period were wrong, the peak would not be there at all.
          const auto correlationAt = [&pcm, from, to](std::size_t shift) {
            double num = 0.0;
            double da = 0.0;
            double db = 0.0;
            std::size_t n = 0;
            for (std::size_t i = from; i + shift < to; ++i) {
              const double a = pcm[i];
              const double b = pcm[i + shift];
              num += a * b;
              da += a * a;
              db += b * b;
              ++n;
            }
            if (n == 0u || da <= 0.0 || db <= 0.0) return 0.0;
            return num / std::sqrt(da * db);
          };
          const double atPeriod = correlationAt(designedLoop);
          const double offPeriod = correlationAt(designedLoop + 8u);
          std::printf("  dbass loop periodicity: correlation %.4f at the loop length %zu, %.4f at %zu\n",
                      atPeriod, designedLoop, offPeriod, designedLoop + 8u);
          // WHERE THE AUDIO ACTUALLY REPEATS, which is the measurement that settles this rather than my
          // arithmetic on the row's fields. A sweep, not a formula: if the loop period I derived were right,
          // the peak would sit on it. A peak somewhere ELSE means the render repeats at a different interval
          // than `spuSamples - loopStart` claims, and that is a defect worth knowing about.
          std::size_t bestLag = 0;
          double bestCorr = -1.0;
          for (std::size_t lag = 64u; lag + 64u < designedLoop + 2048u; lag += 4u) {
            const double c = correlationAt(lag);
            if (c > bestCorr) {
              bestCorr = c;
              bestLag = lag;
            }
          }
          std::printf("  dbass: the render repeats best at lag %zu (correlation %.4f); the row says %zu\n",
                      bestLag, bestCorr, designedLoop);
          AKSEQ_CHECK(bestCorr > 0.99);
          // AND THE FORMULA IS ONLY ALLOWED TO BE A BLOCK OUT. `designedLoop` reproduces the builder's
          // arithmetic rather than reading its result, and MEASURED it lands short of the truth -- 5964
          // against a render that repeats at 5976 -- because the encoder's padding and its warm-up copy
          // are not exactly what the formula assumes. One block is the honest tolerance: tighter would
          // fail on correct code, and looser would stop noticing a period that is genuinely wrong. The
          // assertion carrying the weight is the correlation above; this one keeps the formula from
          // drifting away from the render unnoticed.
          const std::size_t lagGap =
              bestLag > designedLoop ? bestLag - designedLoop : designedLoop - bestLag;
          AKSEQ_CHECK(lagGap <= 28u);
        }
      }
    }

    // EVERY LOOPED INSTRUMENT, not just the flute: the residual the grid leaves after the build has
    // repeated the loop as far as it usefully can. 128 blocks is the build's own ceiling (81 ms), whose
    // grid floor is 7 cents, so ten is the bar with a little room for a loop that lands badly.
    std::size_t loopedRows = 0;
    double worstResidual = 0.0;
    int worstId = 0;
    for (const auto& row : built.rows) {
      if (!row.looped) continue;
      ++loopedRows;
      if (std::fabs(row.loopLengthErrorCents) > worstResidual) {
        worstResidual = std::fabs(row.loopLengthErrorCents);
        worstId = row.sampleId;
      }
      AKSEQ_CHECK(std::fabs(row.loopLengthErrorCents) <= 10.0);
      AKSEQ_CHECK_EQ(row.loopPitchCorrectionCents,
                     -static_cast<int>(std::llround(row.loopLengthErrorCents)));
    }
    std::printf("  every looped row: %zu checked, worst residual %.1f cents (sample %d)\n", loopedRows,
                worstResidual, worstId);
    AKSEQ_CHECK_EQ(loopedRows, 10u);
    AKSEQ_CHECK(worstResidual <= 10.0);
    // THE SCHEME CHANGED, SO THE OLD INVARIANT NO LONGER APPLIES. This used to assert that the four long loops
    // were never repeated, because the old chooser extended a loop until its grid error was small. The exact
    // solve extends only as far as the GRID requires, which is a property of the loop's gcd rather than of its
    // length: a 672-block loop whose start and length share a large common divisor can still need a copy while a
    // 288-sample wavetable needs none. What still has to hold -- and what the old check was really protecting --
    // is that no looped row carries a pitch correction, i.e. every loop is a whole number of periods, and the
    // bank-size ceiling below still catches a runaway extension.
    for (std::size_t art = 0; art < built.bank.articulations.size(); ++art) {
      const akseq::play::AkaoArticulation& articulation = built.bank.articulations[art];
      if (articulation.spuLoop == articulation.spuStart) continue;  // a one-shot
      AKSEQ_CHECK_EQ(built.rows[art].loopPitchCorrectionCents, 0);
      AKSEQ_CHECK(articulation.storedRateHz >= 24000u && articulation.storedRateHz <= 60000u);
    }
    // AND THE WHOLE EXTENSION COSTS A FEW KILOBYTES. The bank was 104 KB before the loops were repeated;
    // 160 KB is a generous ceiling that still fails loudly if a long loop ever gets repeated.
    std::size_t bankBytes = 0;
    for (const auto& row : built.rows) bankBytes += row.spuSamples / kSpuBlockSamples * 16u;
    std::printf("  bank after loop extension: %zu bytes of SPU ADPCM\n", bankBytes);
    AKSEQ_CHECK(bankBytes < 160u * 1024u);
  }

  // =============================================================================================
  // [3] THE CONVERTED SONG: one pass, a loop point the Player can find, and the loop switch.
  // =============================================================================================
  std::printf("\n[3] the converted Prelude: one pass, and a loop the toggle can use\n");
  {
    int preludeIndex = -1;
    for (const auto& song : snes::listSnesSongs(rom)) {
      if (song.title == "The Prelude") preludeIndex = song.index;
    }
    AKSEQ_CHECK(preludeIndex >= 0);
    if (preludeIndex < 0) return finish("ff4_import");

    // ---- REPLACE MODE: the program is the FF4 SAMPLE ID ----
    snes::SnesConvertOptions replaceOpts{};
    replaceOpts.replaceSoundbank = true;
    const auto replaced = snes::decodeSnesSongToFf7(rom, preludeIndex, replaceOpts);
    AKSEQ_CHECK(replaced.ok());
    if (!replaced.ok()) {
      std::printf("  conversion failed: %s\n", replaced.error.detail.c_str());
      return finish("ff4_import");
    }
    const akao::Sequence& seq = replaced.value;

    // ---- THE TWO VOCABULARIES ARE KEYED DIFFERENTLY (the track-row naming report) ----------------
    //
    // The user: "showing crash when phh should show, playing kick when hsnare should show, showing hsnare
    // when ff4's hkick should show." The cause was a key-space confusion, and that is what this pins:
    // `FF4SNES/names.json` is keyed by the FF4 SAMPLE ID while `FF7PSF/instruments.json` is keyed by the FF7
    // PROGRAM, so naming an FF4 row out of the FF7 file lands on a different instrument. phh is FF4 id 17,
    // hsnare 14, hkick 15, crash 16 - and FF7's crash is PROGRAM 65, with no phh/hsnare/hkick at all.
    //
    // It is pinned as DATA rather than as the rule itself because the rule lives in the shell
    // (`pushTrackInstrumentNames`, which decides by the bank in use), and this binary does not link the UI.
    // The rule's two outcomes are measured end to end in the app: replaced bank -> hsnare/phh, FF7 bank ->
    // snare/Chh.
    {
      // PATHS ARE RESOLVED LIKE THE ROM IS, NOT FROM THE WORKING DIRECTORY. ctest runs this binary with
      // `build-ui` as its cwd, so a bare "FF4SNES/names.json" does not exist there and the first version of
      // this block failed the whole suite for a fixture it simply could not see. Candidate roots, first hit
      // wins, and the block PRINTS that it skipped rather than silently passing for the wrong reason.
      const auto findUnder = [](const std::string& relative) -> std::string {
        const char* roots[3] = {"", "../", "../../"};
        for (const char* root : roots) {
          const std::string candidate = std::string(root) + relative;
          if (fileExists(candidate)) return candidate;
        }
        return std::string();
      };
      const std::string ff4NamesPath = findUnder("library/banks/ff4.names.json");
      const std::string ff7Path = findUnder("library/banks/ff7.instruments.json");
      std::map<int, std::string> ff4Names;
      if (ff4NamesPath.empty() || ff7Path.empty()) {
        std::printf("  pin of the two vocabularies SKIPPED: fixture not visible from the working directory\n");
      } else {
        std::ifstream nf(ff4NamesPath);
        std::string line;
        while (nf && std::getline(nf, line)) {
          const auto colon = line.find(':');
          if (colon == std::string::npos) continue;
          const auto q1 = line.find('"');
          const auto q2 = line.find('"', q1 + 1);
          const auto q3 = line.find('"', colon + 1);
          const auto q4 = line.find('"', q3 + 1);
          if (q1 == std::string::npos || q2 == std::string::npos || q3 == std::string::npos ||
              q4 == std::string::npos) {
            continue;
          }
          try {
            ff4Names[std::stoi(line.substr(q1 + 1, q2 - q1 - 1))] = line.substr(q3 + 1, q4 - q3 - 1);
          } catch (...) {
          }
        }
      }
      if (!ff4Names.empty()) {
        std::printf("  FF4 names by sample id:");
        for (const int id : {14, 15, 16, 17}) {
          std::printf(" %d=%s", id, ff4Names.count(id) != 0 ? ff4Names[id].c_str() : "(missing)");
        }
        std::printf("\n");
        // `AKSEQ_CHECK_EQ` casts both sides to an integer, so string equality goes through AKSEQ_CHECK.
        AKSEQ_CHECK(ff4Names[17] == "phh");
        AKSEQ_CHECK(ff4Names[14] == "hsnare");
        AKSEQ_CHECK(ff4Names[15] == "hkick");
        AKSEQ_CHECK(ff4Names[16] == "crash");
        std::ifstream ff7File(ff7Path);
        const std::string ff7Text((std::istreambuf_iterator<char>(ff7File)),
                                  std::istreambuf_iterator<char>());
        AKSEQ_CHECK(ff7Text.find("\"phh\"") == std::string::npos);
        AKSEQ_CHECK(ff7Text.find("\"hsnare\"") == std::string::npos);
        AKSEQ_CHECK(ff7Text.find("\"hkick\"") == std::string::npos);
        // The FF7 catalogue DOES carry a "crash" - under a program key, 65 - which is exactly how a row read
        // from the wrong file came out looking plausible instead of obviously wrong.
        AKSEQ_CHECK(ff7Text.find("\"crash\"") != std::string::npos);
      }
    }

    // ---- AND A SONG WHOSE TRACKS LOOP AT DIFFERENT LENGTHS (the user's pedal hi-hat) ----
    //
    // FF4 loops each track by jumping back for ever (docs/24 section 2.1) and the tracks need NOT loop over
    // the same span: Main Theme's melodic tracks loop 384..8832 (8448 ticks) while its percussion track's
    // pattern is 48 ticks (384..432). One pass each - what every endless track used to get - left that track
    // silent for 99% of the song, which is the user's "the pedal hihat plays the sequence but only plays it
    // once when it loops throughout the entire song ... the note region for it stops prematurely at the top".
    // The conversion now fills each endless track's `0xC9` operand with the repeats that fit the window every
    // track shares, so this is the property: a track whose cycle is shorter than the widest window must
    // carry `window / cycle` plays. Without the fill it carries 1 and this FAILS - which is the point.
    {
      int mainThemeIndex = -1;
      for (const auto& song : snes::listSnesSongs(rom)) {
        if (song.title == "Main Theme") mainThemeIndex = song.index;
      }
      AKSEQ_CHECK(mainThemeIndex >= 0);
      if (mainThemeIndex >= 0) {
        const auto converted = snes::decodeSnesSongToFf7(rom, mainThemeIndex, snes::SnesConvertOptions{});
        AKSEQ_CHECK(converted.ok());
        if (converted.ok()) {
          std::int32_t widest = 0;
          std::vector<std::int32_t> cycles(converted.value.tracks.size(), 0);
          std::vector<int> counts(converted.value.tracks.size(), 1);
          for (std::size_t t = 0; t < converted.value.tracks.size(); ++t) {
            std::int32_t start = -1;
            std::int32_t end = -1;
            int operand = 1;
            for (const auto& e : converted.value.tracks[t].events) {
              if (e.opcode == 0xC8) start = e.tick;
              if (e.opcode == 0xC9) {
                end = e.tick;      // the LAST LoopUntil: an inner counted loop closes earlier
                operand = e.operand;
              }
            }
            if (start >= 0 && end > start) {
              cycles[t] = end - start;
              counts[t] = operand;
              widest = std::max(widest, cycles[t]);
            }
          }
          std::printf("  Main Theme per track (cycle ticks / plays):");
          for (std::size_t t = 0; t < cycles.size(); ++t) {
            std::printf(" t%zu=%d/%d", t + 1, cycles[t], counts[t]);
          }
          std::printf("   widest %d\n", widest);
          int shortTracks = 0;
          for (std::size_t t = 0; t < cycles.size(); ++t) {
            if (cycles[t] <= 0) continue;
            if (cycles[t] < widest) {
              ++shortTracks;
              AKSEQ_CHECK_EQ(counts[t], std::max(widest / cycles[t], 1));
            } else {
              AKSEQ_CHECK_EQ(counts[t], 1);
            }
          }
          // NON-VACUITY: the song has to HAVE a short-cycle track, or the property above proves nothing.
          AKSEQ_CHECK(shortTracks >= 1);
        }
      }
    }

    std::set<int> emitted;
    for (const auto& track : seq.tracks) {
      for (const auto& e : track.events) {
        if (e.opcode == 0xA1) emitted.insert(e.raw[0]);
      }
    }
    std::printf("  programs emitted in REPLACE mode:");
    for (const int p : emitted) std::printf(" %d", p);
    std::printf("  (the FF4 sample ids)\n");
    AKSEQ_CHECK(emitted == std::set<int>({4, 1, 7}));

    // ---- MAPPED MODE: the same song, the FF7 programs the mapping chose ----
    snes::SnesConvertOptions mappedOpts{};
    mappedOpts.instrumentMapping = {{4, 47}, {1, 42}, {7, 46}};
    const auto mapped = snes::decodeSnesSongToFf7(rom, preludeIndex, mappedOpts);
    AKSEQ_CHECK(mapped.ok());
    if (mapped.ok()) {
      std::set<int> mappedPrograms;
      for (const auto& track : mapped.value.tracks) {
        for (const auto& e : track.events) {
          if (e.opcode == 0xA1) mappedPrograms.insert(e.raw[0]);
        }
      }
      std::printf("  programs emitted in MAPPED mode:");
      for (const int p : mappedPrograms) std::printf(" %d", p);
      std::printf("  (the FF7 programs)\n");
      AKSEQ_CHECK(mappedPrograms == std::set<int>({47, 42, 46}));
    }

    // ---- ONE PASS, AND A LOOP POINT THE PLAYER CAN RESOLVE ----
    std::size_t tracksWith256 = 0;
    std::size_t tracksWithWrongLoopPoint = 0;
    std::size_t loopingTracks = 0;
    for (const auto& track : seq.tracks) {
      std::size_t c8 = 0;
      std::size_t c9 = 0;
      for (std::size_t i = 0; i < track.events.size(); ++i) {
        const akao::Event& e = track.events[i];
        if (e.opcode == 0xC8) {
          ++c8;
          const std::uint32_t want =
              i + 1 < track.events.size() ? track.events[i + 1].offset : e.offset;
          if (track.loopPoint != want) ++tracksWithWrongLoopPoint;
        } else if (e.opcode == 0xC9) {
          ++c9;
          if (e.raw[0] == 0) ++tracksWith256;
        }
      }
      if (track.loops) ++loopingTracks;
      AKSEQ_CHECK(c8 == 1 && c9 == 1);
    }
    std::printf("  %zu of %zu track(s) loop; %zu still carry 0xC9 operand 0 (256 passes); %zu have a "
                "loopPoint that is not the body's first event\n",
                loopingTracks, seq.tracks.size(), tracksWith256, tracksWithWrongLoopPoint);
    AKSEQ_CHECK_EQ(tracksWith256, 0u);
    AKSEQ_CHECK_EQ(tracksWithWrongLoopPoint, 0u);

    const auto timeline = akseq::play::buildExpandedTimeline(seq);
    std::printf("  expanded timeline: %d tick(s) - one pass (256 passes measured 789504)\n",
                timeline.lastTick);
    AKSEQ_CHECK_EQ(timeline.lastTick, 6144);
    AKSEQ_CHECK(timeline.lastTick < 20000);  // a factor of ~128 below the 256-pass figure

    // ---- THE LOOP THE TOGGLE USES ----
    {
      akseq::play::PlayerOptions options;
      options.bank = akseq::play::buildFf4BankForImport(rom, {});
      AKSEQ_CHECK(options.bank != nullptr);
      options.loop = true;
      options.playbackSeconds = 0.0;
      akseq::play::Player player(seq, options);
      std::printf("  Player: hasLoop=%d loopStart=%d loopEnd=%d total=%.1f s\n",
                  player.hasLoop() ? 1 : 0, player.loopStartTick(), player.loopEndTick(),
                  player.totalSeconds());
      AKSEQ_CHECK(player.hasLoop());
      // ---- THE LOOP STARTS WHERE *EVERY* LOOPING TRACK IS AT ITS OWN LOOP POINT --------------------
      //
      // This used to assert 0, because the Player took the MINIMUM across looping tracks. The minimum
      // is wrong whenever the tracks do not share a loop point, and The Prelude is the case that shows
      // it: its three arpeggio layers open their loop at tick 0 - their whole part IS the loop body,
      // four bars = 3072 ticks - while the five melody tracks only reach their loop point at 3072,
      // where the melody enters. At tick 0 the melody is standing on its INTRO, not on its loop, so a
      // song loop closing at 0..6144 replays that intro every time, which the cartridge does not do.
      //
      // The music is period 3072 (one pass = 6144 ticks, `timeline.lastTick` above), and 3072 is the
      // first instant at which both groups are simultaneously at their own loop point: the arpeggio
      // reaches it again there (0 + 3072) and the melody reaches it for the first time. The length
      // assertion is the real one - min would make the loop 6144 ticks long, i.e. replay the intro.
      //
      // Before the in-stream loop work this was not 0, 3072 or anything else but NO LOOP AT ALL, which
      // is the defect this block exists for.
      AKSEQ_CHECK_EQ(player.loopStartTick(), 3072);
      // ONE period, not two. The player's loop end is `tick + max(duration, 1)` off the closing event,
      // so a body that ends exactly at 6144 reports 6145; the range is asserted rather than the number.
      AKSEQ_CHECK(player.loopEndTick() - player.loopStartTick() >= 3072);
      AKSEQ_CHECK(player.loopEndTick() - player.loopStartTick() <= 3073);
      AKSEQ_CHECK(player.loopEndTick() > player.loopStartTick());
      AKSEQ_CHECK(player.totalSeconds() > 60.0 && player.totalSeconds() < 300.0);  // one pass
    }
    {
      akseq::play::PlayerOptions options;
      options.bank = akseq::play::buildFf4BankForImport(rom, {});
      options.loop = false;
      options.playbackSeconds = 0.0;
      akseq::play::Player player(seq, options);
      std::printf("  Player with loop OFF: hasLoop=%d looping=%d\n", player.hasLoop() ? 1 : 0,
                  player.looping() ? 1 : 0);
      AKSEQ_CHECK(player.hasLoop());
      AKSEQ_CHECK(!player.looping());  // "play once through, and loop only when loop is enabled"
    }

    // ---- THE DIAGNOSTICS SAY SO, so the report a user reads is a checked artifact ----
    bool explains = false;
    for (const std::string& line : seq.diagnostics) {
      if (line.find("ONE pass") != std::string::npos) explains = true;
    }
    AKSEQ_CHECK(explains);
  }

  // =============================================================================================
  // [4] THE 0xDC VOLUME ENVELOPES: level programs become expression fades.
  // =============================================================================================
  //
  // FF4's 0xDC does not select an ADSR: it points the voice at a program of volume LEVELS that the driver
  // walks one byte per tick (docs/27). The converter used to drop it; it now emits one 0xA9 ExpressionFade
  // per monotonic run, with the program's first level as an instant Volume and a one-tick fade to silence
  // at the end (which is what the hardware's GAIN decay does when the program terminates).
  //
  // THIS TEST READS THE PROGRAMS FROM THE ROM ITSELF, at the addresses docs/27 records, and checks that
  // every target the conversion emits is one of their levels. That is the property that matters: a fade
  // target the ROM does not contain would mean the converter invented a volume.
  std::printf("\n[4] the 0xDC volume envelopes: level programs become expression fades\n");
  {
    constexpr std::uint32_t kTableRom = 0x022214u;
    // The LoROM mapping, NOT a flat ARAM-to-ROM delta: see the constant's comment in the converter. A flat
    // delta is 0x20000 short and reads the driver's code, where plenty of bytes look like a program.
    constexpr std::uint32_t kProgramRomBase = 0x12510u;
    const auto romProgram = [&](std::uint8_t preset) {
      std::vector<std::uint8_t> levels;
      // THE POINTER TABLE IS INDEXED BY PRESET, doubled: the handler opens with `ASL A` (ARAM $0F1E).
      const std::size_t at = kTableRom + static_cast<std::size_t>(preset) * 2u;
      if (at + 1 >= rom.size()) return levels;
      const std::uint16_t pointer =
          static_cast<std::uint16_t>(rom[at] | (static_cast<std::uint16_t>(rom[at + 1]) << 8));
      if (pointer < 0xF900u || pointer >= 0xFC00u) return levels;
      std::size_t p = static_cast<std::size_t>(pointer) + kProgramRomBase;
      while (p < rom.size() && levels.size() < 96 && rom[p] != 0x00) levels.push_back(rom[p++]);
      return levels;
    };

    // The programs themselves, as a check on the addresses: preset 1 is the ascending ramp at ARAM $F91B,
    // and its first bytes were read out of a snapshot in docs/27.
    const std::vector<std::uint8_t> ramp = romProgram(1);
    std::printf("  ROM program for preset 1: %zu levels, first four:", ramp.size());
    for (std::size_t i = 0; i < std::min<std::size_t>(4, ramp.size()); ++i) {
      std::printf(" %02X", ramp[i]);
    }
    std::printf("\n");
    AKSEQ_CHECK(ramp.size() >= 8);
    AKSEQ_CHECK(!ramp.empty() && ramp.front() == 0x26);

    // EVERY LEVEL ANY PROGRAM HOLDS, as the legal set of targets.
    std::set<int> legalTargets{0};  // 0 is the terminator's fade to silence
    std::size_t programsSeen = 0;
    for (int preset = 0; preset < 20; ++preset) {
      const std::vector<std::uint8_t> levels = romProgram(static_cast<std::uint8_t>(preset));
      if (levels.empty()) continue;
      ++programsSeen;
      for (const std::uint8_t level : levels) legalTargets.insert((level >> 1) & 0x7F);
    }
    std::printf("  %zu programs read from the ROM, %zu distinct legal fade targets\n", programsSeen,
                legalTargets.size());
    AKSEQ_CHECK(programsSeen >= 10);

    // NOW THE CONVERSION, over every FF4 song: how many use 0xDC, and are their targets legal?
    std::size_t songsWithEnvelope = 0;
    std::size_t fadesEmitted = 0;
    std::size_t illegalTargets = 0;
    std::size_t droppedEnvelope = 0;
    std::vector<std::string> dropLines;
    std::vector<int> illegalSamples;
    // 0xF2 VOLUME FADES ARE ALSO 0xA9, and their targets are the song's own volumes rather than an
    // envelope program's levels. Turning that conversion off leaves every 0xA9 in the output coming from
    // 0xDC, which is what makes the target check exact instead of nearly-exact.
    snes::SnesConvertOptions opts{};
    opts.replaceSoundbank = true;
    opts.convertSwellsToExpressionFade = false;
    for (const auto& entry : snes::listSnesSongs(rom)) {
      const auto converted = snes::decodeSnesSongToFf7(rom, entry.index, opts);
      if (!converted.ok()) continue;
      bool usesEnvelope = false;
      for (const std::string& note : converted.value.diagnostics) {
        if (note.find("ExpressionFades") != std::string::npos) usesEnvelope = true;
        if (note.find("neither the SPC snapshot nor the ROM copy carries") != std::string::npos) {
          ++droppedEnvelope;
          if (dropLines.size() < 4) dropLines.push_back(note);
        }
      }
      if (usesEnvelope) ++songsWithEnvelope;
      for (const auto& track : converted.value.tracks) {
        for (const auto& event : track.events) {
          if (event.opcode != 0xA9) continue;
          ++fadesEmitted;
          if (legalTargets.count(event.raw[1]) == 0) {
            ++illegalTargets;
            if (illegalSamples.size() < 8) illegalSamples.push_back(event.raw[1]);
          }
        }
      }
    }
    std::printf("  songs using 0xDC: %zu; expression fades emitted: %zu; targets outside the ROM's "
                "levels: %zu; envelope programs not found: %zu\n",
                songsWithEnvelope, fadesEmitted, illegalTargets, droppedEnvelope);
    std::printf("  illegal targets seen:");
    for (const int t : illegalSamples) std::printf(" %d", t);
    std::printf("\n");
    for (const std::string& line : dropLines) std::printf("  drop: %s\n", line.c_str());
    AKSEQ_CHECK(songsWithEnvelope > 0);
    AKSEQ_CHECK(fadesEmitted > 0);
    AKSEQ_CHECK(illegalTargets == 0);
    // A ROM-path lookup that failed would say so, and every failure means a dropped envelope.
    AKSEQ_CHECK(droppedEnvelope == 0);

    // NO BODY IS LEFT SILENT. FF7 has no per-voice volume automation, so an ExpressionFade to 0 sets the
    // TRACK's expression and the track stays there - which is how a first cut of this muted whole channels
    // (the user: "it seems that the channels are silent at the moment"). The hardware's program terminator
    // decays one VOICE, and that is the note's release here, not a track-wide zero.
    std::size_t fadesToSilence = 0;
    std::size_t zeroVolumes = 0;
    for (const auto& entry : snes::listSnesSongs(rom)) {
      const auto converted = snes::decodeSnesSongToFf7(rom, entry.index, opts);
      if (!converted.ok()) continue;
      for (const auto& track : converted.value.tracks) {
        for (const auto& event : track.events) {
          if (event.opcode == 0xA9 && event.raw[1] == 0) ++fadesToSilence;
          if (event.opcode == 0xA3 && event.raw[0] == 0) ++zeroVolumes;
        }
      }
    }
    std::printf("  fades to silence: %zu; volume events set to zero: %zu\n", fadesToSilence, zeroVolumes);
    AKSEQ_CHECK(fadesToSilence == 0);
    // A ZERO VOLUME IN THE EVENTS IS NOT THIS CONVERSION'S DOING unless it is a program's first level, and
    // no program starts that low: the check below is on the ROM's own data. (FF4 songs do set volume 0
    // themselves through 0xF2, which is the song's instruction and is left alone.)
    std::size_t silentProgramStarts = 0;
    for (int preset = 0; preset < 20; ++preset) {
      const std::vector<std::uint8_t> levels = romProgram(static_cast<std::uint8_t>(preset));
      if (levels.empty()) continue;
      if (((levels.front() >> 1) & 0x7F) == 0) ++silentProgramStarts;
    }
    std::printf("  envelope programs whose first level would map to volume 0: %zu\n", silentProgramStarts);
    AKSEQ_CHECK(silentProgramStarts == 0);
  }

  // =============================================================================================
  // [5] THE VIBRATO, IMPLEMENTED FROM THE MEASUREMENTS RATHER THAN FROM THE OPERAND.
  // =============================================================================================
  //
  // docs/24 section 13 and docs/32 record what the hardware does: FF4's vibrato is UNIPOLAR (its
  // accumulator never goes negative across the 14 modulating voices, and 47/47 steady segments have
  // nothing below the note's own pre-modulation pitch), it rides +D/2 above the note on average, and its
  // rate law is 107/(operand2>>1) Hz. FF7's shape tables make shape 0 bipolar and shape 2 unipolar, so the
  // conversion must emit shape 2 - and because shape 2's peak equals shape 0's, that also halves the
  // peak-to-peak to the measured hardware depth, which is why the depth operand passes through unchanged
  // and no further depth scale may be applied.
  //
  // THE RATE IS LOOP-AWARE (docs/82 section 1.1, measured; commit 59eabf4). FF7's LFO advances ONE TABLE
  // ENTRY per `rate` effects clocks at 243.858 Hz, so a form's audible cycle is loopEntries x rate /
  // 243.858. The replace path emits shape 2, which loops over TWO entries (kForm02), so the code is
  // 243.858/(f x 2) - NOT 6.25/f (that is the shape 6 39-entry law, and it made every FF4 vibrato render
  // ~14x too fast: FF4's standard r = 50 is 4.28 Hz, which the old law turned into a 60.9 Hz buzz). FF7's
  // rate codes are integers, so 4.28 Hz still cannot be exact: it wants code 28.49 and lands on 28
  // (243.858/(28 x 2) = 4.35 Hz, +1.3%). Each assertion below is derived from that law, not copied from
  // the conversion's output.
  //
  // THE TWO MODES ARE DIFFERENT BY DESIGN (docs/82 section 6; commits db87f2e and 8a1d952): REPLACE stays
  // faithful to the cartridge - shape 2 with the loop-aware rate, the source delay and depth. ARRANGE /
  // mapped plays FF7's corpus-dominant vibrato IN FULL - delay 96 rate 1 shape 6, depth 10 (x976 of FF7's
  // 1077 0xB4 events) - so the source's rate is deliberately not converted there.
  std::printf("\n[5] the converted vibrato: replace mode (shape 2, loop-aware code) vs mapped mode "
              "(FF7's corpus default)\n");
  {
    snes::SnesConvertOptions vopts{};
    vopts.replaceSoundbank = true;
    std::size_t vibratoEvents = 0;
    std::size_t wrongShape = 0;
    std::set<int> codes;
    for (const auto& entry : snes::listSnesSongs(rom)) {
      const auto converted = snes::decodeSnesSongToFf7(rom, entry.index, vopts);
      if (!converted.ok()) continue;
      for (const auto& track : converted.value.tracks) {
        for (const auto& event : track.events) {
          if (event.opcode != 0xB4) continue;
          ++vibratoEvents;
          codes.insert(event.raw[1]);
          if (event.raw[2] != 2) ++wrongShape;
        }
      }
    }
    std::printf("  Replace mode: 0xB4 events: %zu; shape != 2: %zu; distinct rate codes:", vibratoEvents,
                wrongShape);
    for (const int code : codes) std::printf(" %d", code);
    std::printf("\n");
    AKSEQ_CHECK(vibratoEvents > 0);
    AKSEQ_CHECK(wrongShape == 0);
    // THE CROSS-CHECK that the helper below really is the law the converter uses: FF4's corpus-standard
    // rate r = 50 (docs/32 section 2.1) is 107/25 = 4.28 Hz, and 243.858/(4.28 x 2) rounds to code 28.
    AKSEQ_CHECK(ff4LoopAwareVibratoCode(50) == 28);
    AKSEQ_CHECK(codes.count(28) > 0);
    // THE OLD LAW'S SIGNATURE: `6.25/f` would map r = 50 to code 2 (6.25/2 = 3.125 Hz, the shape 6 grid).
    // A code 2 appearing again means the rate stopped being loop-aware, which is the 14x-fast defect.
    AKSEQ_CHECK(codes.count(2) == 0);
    // And every emitted code must be a value the measured law can produce from an FF4 rate operand.
    std::set<int> lawImage;
    for (int operand = 0; operand <= 255; ++operand) lawImage.insert(ff4LoopAwareVibratoCode(operand));
    bool allFromLaw = true;
    for (const int code : codes) {
      if (lawImage.count(code) == 0) allFromLaw = false;
    }
    AKSEQ_CHECK(allFromLaw);

    // MAPPED / ARRANGE MODE: since the 2026-10-18 audit (tests/ff6_lfo_audit.cpp, docs/82 section 3),
    // arrange carries the SONG'S OWN vibrato - shape 2 with the loop-aware rate code, the source's
    // delay and depth - and changes only the timbre. The one-day experiment that emitted FF7's fixed
    // 96/1/6 + depth 10 here rendered FF4's 4.29 Hz vibrato at 6.25 Hz and its delay in FF7's tick
    // domain; reverted. What this section pins is that mapped and replace modes now agree on the LFO.
    snes::SnesConvertOptions mopts{};
    mopts.replaceSoundbank = false;
    std::size_t mappedVib = 0;
    std::size_t wrongMappedShape = 0;
    std::size_t wrongMappedRateOrDelay = 0;
    std::size_t mappedDepthEvents = 0;
    for (const auto& entry : snes::listSnesSongs(rom)) {
      const auto faithful = snes::decodeSnesSongToFf7(rom, entry.index, vopts);
      const auto converted = snes::decodeSnesSongToFf7(rom, entry.index, mopts);
      if (!converted.ok() || !faithful.ok()) continue;
      // (tick, delay, rate) of every replace-mode 0xB4, keyed by track and tick.
      std::map<std::size_t, std::map<std::int32_t, std::pair<int, int>>> faithfulLfo;
      for (std::size_t t = 0; t < faithful.value.tracks.size(); ++t) {
        for (const auto& event : faithful.value.tracks[t].events) {
          if (event.opcode == 0xB4) {
            faithfulLfo[t][event.tick] = {event.raw[0], event.raw[1]};
          }
        }
      }
      for (std::size_t t = 0; t < converted.value.tracks.size(); ++t) {
        for (const auto& event : converted.value.tracks[t].events) {
          if (event.opcode == 0xB5) {
            ++mappedDepthEvents;
            continue;
          }
          if (event.opcode != 0xB4) continue;
          ++mappedVib;
          if (event.raw[2] != 2) ++wrongMappedShape;
          const auto it = faithfulLfo.find(t);
          if (it != faithfulLfo.end()) {
            const auto at = it->second.find(event.tick);
            if (at != it->second.end() &&
                (event.raw[0] != at->second.first || event.raw[1] != at->second.second)) {
              ++wrongMappedRateOrDelay;
            }
          }
        }
      }
    }
    std::printf("  Mapped mode: 0xB4 events: %zu; shape != 2: %zu; rate/delay != faithful: %zu; "
                "0xB5 events: %zu\n",
                mappedVib, wrongMappedShape, wrongMappedRateOrDelay, mappedDepthEvents);
    AKSEQ_CHECK(mappedVib > 0);
    AKSEQ_CHECK(wrongMappedShape == 0);
    AKSEQ_CHECK(wrongMappedRateOrDelay == 0);
    AKSEQ_CHECK(mappedDepthEvents == mappedVib);
  }

  // =============================================================================================
  // [5b] THE VIBRATO DELAY IS `operand1 + 1` SEQUENCE TICKS, NOT A TIME.
  //
  // THE USER'S REPORT: "Fix Final Fantasy IV's vibrato delay, it seems to be playing later than
  // normal." It was: the D8 case converted the delay from VIDEO FRAMES at 60.0988 Hz (commit
  // 1b64cb0, docs/24 13.10.1), so at 175.8 BPM the emitted delay was 2.3x the hardware's.
  //
  // THE MEASUREMENT (scratch/vibfix/: a ~3000 sample/s MCP poll of the driver's own delay-work
  // counter `$0400` and reload cell `$03E1`, two songs an octave of tempo apart):
  //
  //   song                  BPM    ticks/s    $0400 measured      frames/s
  //   04 Theme of Love     76.0      60.8     60.6 counts/s         60.1
  //   07 The Final Battle 175.8     140.6    138-140 counts/s       60.1
  //
  // counts/s == 0.8 x BPM in both, and the RATIO between them (2.31) is the BPM ratio (2.31) where a
  // frame counter would hold 60.1 for both. Theme of Love is why the frames reading survived a round:
  // its tick rate is 60.8/s, 1% from the frame rate, so one song could not separate the hypotheses.
  //
  // The driver's own `+ 1` is in the handler (`$0EC0: BC INC A` / `$0EC1: MOV !$03E1+X,A`, with the
  // key-on path loading the live counter from it at `$0BCA`/`$0BCD`), so the FF7 operand is the
  // source operand plus one. The check below is ARITHMETIC-FREE: it pairs the source D8 operand with
  // the emitted 0xB4 operand in walk order and asserts the `+ 1`, then asserts the pairing is the
  // SAME IN BOTH SONGS - i.e. the delay does not move with the tempo. The old frames rule fails the
  // second half loudly (91 against 212 for the shared operand 90).
  //
  // THIS IS THE REPLACE-MODE LAW. In mapped/arrange mode the arrange contract (docs/82 section 6, commit
  // 8a1d952) deliberately replaces the whole vibrato with FF7's corpus default - delay 96 rate 1 shape 6,
  // depth 10 - so the `+1` pairing only exists in replace mode; [5] checks the mapped quad. The same walk
  // also checks the rate code against the loop-aware law, per event, from the source rate operand.
  std::printf("\n[5b] the FF4 vibrato delay: `operand1 + 1` ticks, the same in every tempo (replace mode)\n");
  {
    struct DelaySong {
      int song;
      const char* spc;
      double bpm;
    };
    // Tempos from the converted files' own 0xE8 periods, printed below.
    const std::vector<DelaySong> delaySongs = {
        {19, "04 Theme of Love.spc", 76.0}, {7, "43 The Final Battle.spc", 175.8}};
    const std::filesystem::path spcDir = std::filesystem::path(romPath).parent_path();
    snes::SnesConvertOptions dopts{};
    dopts.replaceSoundbank = true;  // the faithful path, where the source delay/rate/depth are carried
    std::map<int, int> delayForOperand;   // source operand -> emitted delay, across BOTH songs
    int pairs = 0;
    int songsDriven = 0;
    for (const DelaySong& ds : delaySongs) {
      const std::filesystem::path spcPath = spcDir / ds.spc;
      if (!std::filesystem::exists(spcPath)) {
        std::printf("  (%s not beside the ROM - skipped)\n", ds.spc);
        continue;
      }
      const std::vector<std::uint8_t> spc = readAll(spcPath.string());
      const auto ff4 = snes::decodeSpcSong(spc);
      AKSEQ_CHECK(ff4.ok());
      if (!ff4.ok()) continue;
      const auto converted = snes::decodeSnesSongToFf7(rom, ds.song, dopts);
      AKSEQ_CHECK(converted.ok());
      if (!converted.ok()) continue;
      ++songsDriven;

      std::vector<int> sourceOperands;      // D8's operand 1 (delay), in walk order
      std::vector<int> sourceRates;         // D8's operand 2 (rate), in walk order
      for (const auto& track : ff4.value.tracks) {
        for (const auto& event : track.events) {
          if (event.opcode == 0xD8) {
            sourceOperands.push_back(event.raw[0]);
            sourceRates.push_back(event.raw[1]);
          }
        }
      }
      std::vector<int> emittedDelays;       // 0xB4's delay operand, in walk order
      std::vector<int> emittedCodes;        // 0xB4's rate operand, in walk order
      std::vector<int> emittedShapes;       // 0xB4's shape operand, in walk order
      for (const auto& track : converted.value.tracks) {
        for (const auto& event : track.events) {
          if (event.opcode != 0xB4) continue;
          emittedDelays.push_back(event.raw[0]);
          emittedCodes.push_back(event.raw[1]);
          emittedShapes.push_back(event.raw[2]);
        }
      }
      std::printf("  song %2d (%s, %.1f BPM): %zu D8 -> %zu 0xB4\n", ds.song, ds.spc, ds.bpm,
                  sourceOperands.size(), emittedDelays.size());
      AKSEQ_CHECK(!sourceOperands.empty());
      AKSEQ_CHECK(sourceOperands.size() == emittedDelays.size());
      AKSEQ_CHECK(sourceOperands.size() == sourceRates.size());
      AKSEQ_CHECK(emittedDelays.size() == emittedCodes.size());
      int rateLawMismatches = 0;
      for (std::size_t k = 0; k < sourceOperands.size() && k < emittedDelays.size(); ++k) {
        // THE FIX. The driver's countdown is `operand1 + 1` ticks, and the conversion writes ticks.
        AKSEQ_CHECK(emittedDelays[k] == sourceOperands[k] + 1);
        // AND THE RATE IS THE LOOP-AWARE LAW for the shape it emits (docs/82 section 1.1): shape 2, whose
        // loop is two entries, so code = 243.858/(107/(rate>>1) x 2) - derived in the helper, not copied.
        if (k < emittedCodes.size() && k < sourceRates.size()) {
          if (emittedCodes[k] != ff4LoopAwareVibratoCode(sourceRates[k])) ++rateLawMismatches;
          if (k < emittedShapes.size() && emittedShapes[k] != 2) ++rateLawMismatches;
        }
        ++pairs;
        const auto seen = delayForOperand.find(sourceOperands[k]);
        if (seen == delayForOperand.end()) {
          delayForOperand[sourceOperands[k]] = emittedDelays[k];
        } else {
          // THE TEMPO-INDEPENDENCE HALF, and the one the frames build cannot pass: the same source
          // operand in a 76 BPM and a 176 BPM song must give the same FF7 delay.
          AKSEQ_CHECK(seen->second == emittedDelays[k]);
          if (seen->second != emittedDelays[k]) {
            std::printf("    operand %d -> %d in one song and %d in another: the delay is still "
                        "tempo-scaled\n",
                        sourceOperands[k], seen->second, emittedDelays[k]);
          }
        }
      }
      AKSEQ_CHECK(rateLawMismatches == 0);
      if (rateLawMismatches != 0) {
        std::printf("    %d emitted rate code(s) differ from the loop-aware law for their source rate\n",
                    rateLawMismatches);
      }
    }
    std::printf("  %d source/emitted delay pairs over %d song(s); %zu distinct operands, all with a "
                "single delay across songs\n",
                pairs, songsDriven, delayForOperand.size());
    AKSEQ_CHECK(pairs > 0);
    AKSEQ_CHECK(songsDriven == static_cast<int>(delaySongs.size()));
    // The two songs share operands 90 and 100 (see the $03E1 census: 91/101 in both), so the
    // cross-song consistency above really was exercised rather than vacuously true.
    AKSEQ_CHECK(delayForOperand.count(90) == 1 && delayForOperand[90] == 91);
    AKSEQ_CHECK(delayForOperand.count(100) == 1 && delayForOperand[100] == 101);
  }

  // =============================================================================================
  // [6] SAMPLE IDENTITY, NOT NAMES: the replace-bank cross-wire, pinned by BRR DATA.
  //
  // THE USER'S REPORT, against Final Fantasy 4's "The Dreadful Fight": "I'm hearing a guitar that
  // should be a timpani, for hihat I'm hearing crash, for crash I'm hearing the whistle, for the
  // strings I'm hearing timpani." Root cause: `ui/shell.cpp` never set
  // `SnesConvertOptions::replaceSoundbank`, so the sequence kept FF7 program numbers while the FF4
  // bank played them, and `AkaoBank::articulationForProgram` resolved each as `program % 22`. The
  // converter's own `InstrumentMapper::programFor` already documented this exact failure; the flag
  // that switches it off was never set by the caller.
  //
  // WHY IDENTITY AND NOT NAMES. Every row here carries a name that agrees with its id - the pane said
  // "strings" while the wrong BRR played. So what is asserted is the DATA: each articulation's decoded
  // BRR (`Ff4BankRow::brrPcm`) is fingerprinted and compared with the row of the sample id the FF4
  // driver selected. A name cannot make that comparison pass.
  // =============================================================================================
  std::printf("\n[6] sample identity after a replace-bank conversion (BRR data, not names)\n");
  {
    struct Case {
      int slot;      // the FF4 `0xDB 0x40+slot` operand the driver uses
      int track;     // the track that uses it
      int sampleId;  // the sample the driver therefore selects
    };
    // MEASURED, not inferred: `28 The Dreadful Fight.spc`'s per-track 0xDB operands are
    // 0x40,0x41,0x41,0x42,0x44,0x44,0x43,0x45 for tracks 0..7, and the ROM manifest's slots 0..5 hold
    // 10,6,9,16,1,17. Slots 6..15 are zero.
    const std::vector<Case> cases = {{0, 0, 10}, {1, 1, 6}, {1, 2, 6}, {2, 3, 9},
                                     {4, 4, 1},  {4, 5, 1}, {3, 6, 16}, {5, 7, 17}};
    const std::vector<int> manifest = snes::ff4RomSampleManifest(rom, 11);
    std::printf("  ROM song 11 manifest slots:");
    for (std::size_t i = 0; i < manifest.size(); ++i) std::printf(" %zu:%d", i, manifest[i]);
    std::printf("\n");

    // The identity of a row's DATA, so two rows cannot be confused by their names.
    auto fingerprint = [](const std::vector<std::int16_t>& pcm) {
      std::uint64_t h = 1469598103934665603ull;
      for (const std::int16_t v : pcm) {
        h ^= static_cast<std::uint64_t>(static_cast<std::uint16_t>(v));
        h *= 1099511628211ull;
      }
      return h;
    };
    std::map<int, std::uint64_t> hashById;
    for (const auto& row : built.rows) hashById[row.sampleId] = fingerprint(row.brrPcm);

    // ---- the correct pipeline: the caller says the bank is being replaced ----
    snes::SnesConvertOptions rep{};
    rep.replaceSoundbank = true;
    const auto replaceSeq = snes::decodeSnesSongToFf7(rom, 11, rep);
    AKSEQ_CHECK(replaceSeq.ok());
    if (replaceSeq.ok()) {
      const auto& tracks = replaceSeq.value.tracks;
      AKSEQ_CHECK_EQ(tracks.size(), std::size_t{8});
      std::size_t wrongProgram = 0;
      std::size_t wrongData = 0;
      for (const Case& c : cases) {
        if (static_cast<std::size_t>(c.track) >= tracks.size()) {
          ++wrongProgram;
          continue;
        }
        int program = -1;
        for (const auto& event : tracks[static_cast<std::size_t>(c.track)].events) {
          if (event.opcode == 0xA1) {
            program = event.raw[0];
            break;
          }
        }
        const std::size_t art = built.bank.articulationForProgram(program);
        const int rowId = art < built.rows.size() ? built.rows[art].sampleId : -1;
        const std::uint64_t dataHash = art < built.rows.size() ? fingerprint(built.rows[art].brrPcm) : 0;
        const auto expected = hashById.find(c.sampleId);
        const bool idOk = program == c.sampleId && rowId == c.sampleId;
        const bool dataOk = expected != hashById.end() && dataHash == expected->second;
        if (!idOk) ++wrongProgram;
        if (!dataOk) ++wrongData;
        std::printf("  slot %d (0x%02X) track %d: driver selects id %2d -> program %d -> row id %2d, "
                    "BRR hash %016llX %s\n", c.slot, 0x40 + c.slot, c.track, c.sampleId, program, rowId,
                    static_cast<unsigned long long>(dataHash),
                    idOk && dataOk ? "(matches the driver's sample)" : "(MISMATCH)");
        AKSEQ_CHECK_EQ(manifest[static_cast<std::size_t>(c.slot)], c.sampleId);
      }
      AKSEQ_CHECK_EQ(wrongProgram, 0u);
      AKSEQ_CHECK_EQ(wrongData, 0u);
    }

    // ---- the negative half: the flag is LOAD-BEARING ----
    //
    // Without it the converter emits the FF7 programs the modal's mapping chose (measured: the auto-map
    // for this song is 10->45, 6->49, 9->78, 16->65, 1->42, 17->37), and the FF4 bank resolves them
    // modulo its 22 rows. These are the user's four symptoms, reproduced from data: the timpani part
    // plays guit, the hihat plays crash, the crash plays whistle, the strings play timbale - and the
    // names on the rows agree with their ids throughout, which is why only an identity check sees it.
    snes::SnesConvertOptions mapped{};
    mapped.replaceSoundbank = false;
    mapped.instrumentMapping = {{10, 45}, {6, 49}, {9, 78}, {16, 65}, {1, 42}, {17, 37}};
    const auto mappedSeq = snes::decodeSnesSongToFf7(rom, 11, mapped);
    AKSEQ_CHECK(mappedSeq.ok());
    if (mappedSeq.ok()) {
      struct UserCase {
        int track;             // the part the user described
        int shouldBe;          // the sample the FF4 driver selected for it
        int heard;             // the sample the FF4 bank actually played
        const char* words;     // the user's words
      };
      const std::vector<UserCase> userCases = {
          {0, 10, 2, "a guitar that should be a timpani"},
          {7, 17, 16, "for hihat I'm hearing crash"},
          {6, 16, 22, "for crash I'm hearing the whistle"},
          {4, 1, 21, "for the strings I'm hearing timpani (the row is timbale)"}};
      for (const UserCase& uc : userCases) {
        const auto& track = mappedSeq.value.tracks[static_cast<std::size_t>(uc.track)];
        int program = -1;
        for (const auto& event : track.events) {
          if (event.opcode == 0xA1) {
            program = event.raw[0];
            break;
          }
        }
        const std::size_t art = built.bank.articulationForProgram(program);
        const int rowId = art < built.rows.size() ? built.rows[art].sampleId : -1;
        std::printf("  WITHOUT the flag: track %d should be id %2d, program %2d -> row id %2d "
                    "(\"%s\")\n", uc.track, uc.shouldBe, program, rowId, uc.words);
        // The program is an FF7 program that the FF4 bank cannot address, and the fallback is
        // `program % articulationCount()`: that arithmetic is asserted, not the modulo by hand.
        AKSEQ_CHECK_EQ(art, static_cast<std::size_t>(program) % built.bank.articulationCount());
        AKSEQ_CHECK_EQ(rowId, uc.heard);
        AKSEQ_CHECK(rowId != uc.shouldBe);
      }
      // Every track is cross-wired in this state: the failure is not one bad row.
      std::size_t crossWired = 0;
      for (const auto& track : mappedSeq.value.tracks) {
        for (const auto& event : track.events) {
          if (event.opcode != 0xA1) continue;
          const std::size_t art = built.bank.articulationForProgram(event.raw[0]);
          const int rowId = art < built.rows.size() ? built.rows[art].sampleId : -1;
          const bool addresses = event.raw[0] < 23 && rowId == event.raw[0];
          if (!addresses) ++crossWired;
          break;
        }
      }
      std::printf("  WITHOUT the flag: %zu of %zu track(s) ask the FF4 bank for a program it cannot "
                  "address\n", crossWired, mappedSeq.value.tracks.size());
      AKSEQ_CHECK_EQ(crossWired, mappedSeq.value.tracks.size());
    }
  }

  // =============================================================================================
  // [7] THE MANIFEST IS POSITIONAL. `0xDB 0x40+k` indexes SLOT k, so a list with the zeros removed is
  //     a different array. Nothing on this ROM is affected (no song has a gap before a used slot - every
  //     zero is padding after the last instrument), so this pins the contract rather than a live fault:
  //     a synthetic manifest with a zero inserted before a used slot must shift the ANSWER, which is
  //     exactly what a compacting implementation would get wrong silently.
  // =============================================================================================
  std::printf("\n[7] the sample manifest is positional (0x40+k selects slot k)\n");
  {
    std::size_t positional = 0;
    std::size_t ids = 0;
    std::size_t gapSongs = 0;
    for (const auto& entry : snes::listSnesSongs(rom)) {
      const std::vector<int> raw = snes::ff4RomSampleManifest(rom, entry.index);
      if (entry.sampleSlots != raw) ++positional;
      std::vector<int> used;
      bool gap = false;
      bool seenZero = false;
      for (const int id : raw) {
        if (id == 0) {
          seenZero = true;
          continue;
        }
        used.push_back(id);
        if (seenZero) gap = true;
      }
      if (entry.sampleIds != used) ++ids;
      if (gap) ++gapSongs;
    }
    std::printf("  %zu song(s): sampleSlots == the raw 16-slot manifest, sampleIds == its non-zero "
                "subsequence; %zu song(s) have a zero before a used slot\n",
                snes::listSnesSongs(rom).size(), gapSongs);
    AKSEQ_CHECK_EQ(positional, 0u);
    AKSEQ_CHECK_EQ(ids, 0u);

    // THE REGRESSION, driven through the public SPC conversion: the same snapshot, two manifests that
    // differ only by an inserted gap. `songSampleIds` is documented as the manifest `0xDB` indexes.
    const std::filesystem::path spcPath =
        std::filesystem::path(romPath).parent_path() / "28 The Dreadful Fight.spc";
    if (!std::filesystem::exists(spcPath)) {
      std::printf("  (28 The Dreadful Fight.spc not beside the ROM - the gap case was NOT driven)\n");
    } else {
      const std::vector<std::uint8_t> spc = readAll(spcPath.string());
      auto firstProgramOf = [](const akao::Sequence& seq, std::size_t track) {
        int program = -1;
        if (track >= seq.tracks.size()) return program;
        for (const auto& event : seq.tracks[track].events) {
          if (event.opcode == 0xA1) {
            program = event.raw[0];
            break;
          }
        }
        return program;
      };
      // Manifest as the ROM has it: slot 2 = 9 (what track 3's 0x42 selects), slot 4 = 1 (tracks 4/5).
      std::vector<int> straight(16, 0);
      straight[0] = 10; straight[1] = 6; straight[2] = 9; straight[3] = 16; straight[4] = 1; straight[5] = 17;
      // The same list with a zero INSERTED before slot 2: every later slot moves up one, so `0x42` now
      // names slot 2 = 6 and `0x44` names slot 4 = 16. An implementation that compacted the zeros would
      // still answer 9 and 1 - the shifted answers - and these two assertions are what catch it.
      std::vector<int> gapped(16, 0);
      gapped[0] = 10; gapped[1] = 0; gapped[2] = 6; gapped[3] = 9; gapped[4] = 16; gapped[5] = 1; gapped[6] = 17;
      snes::SnesConvertOptions sopts{};
      sopts.replaceSoundbank = true;
      sopts.songSampleIds = straight;
      const auto straightSeq = snes::decodeSpcToFf7(spc, sopts);
      sopts.songSampleIds = gapped;
      const auto gappedSeq = snes::decodeSpcToFf7(spc, sopts);
      AKSEQ_CHECK(straightSeq.ok() && gappedSeq.ok());
      if (straightSeq.ok() && gappedSeq.ok()) {
        std::printf("  track 3 (0x42): slot 2 = %d straight -> program %d; slot 2 = %d gapped -> program "
                    "%d\n", straight[2], firstProgramOf(straightSeq.value, 3), gapped[2],
                    firstProgramOf(gappedSeq.value, 3));
        std::printf("  track 4 (0x44): slot 4 = %d straight -> program %d; slot 4 = %d gapped -> program "
                    "%d\n", straight[4], firstProgramOf(straightSeq.value, 4), gapped[4],
                    firstProgramOf(gappedSeq.value, 4));
        AKSEQ_CHECK_EQ(firstProgramOf(straightSeq.value, 3), straight[2]);
        AKSEQ_CHECK_EQ(firstProgramOf(gappedSeq.value, 3), gapped[2]);
        AKSEQ_CHECK_EQ(firstProgramOf(straightSeq.value, 4), straight[4]);
        AKSEQ_CHECK_EQ(firstProgramOf(gappedSeq.value, 4), gapped[4]);
        // And the two conversions must actually DIFFER, or the check would pass on an implementation
        // that ignored the manifest entirely.
        AKSEQ_CHECK(firstProgramOf(straightSeq.value, 3) != firstProgramOf(gappedSeq.value, 3));
      }
    }
  }

  // =============================================================================================
  // [8] FF4's ECHO IS PER CHANNEL, AND SO IS FF7'S COMMAND.
  //
  // The user: "the reverb commands for the channels are not turning on." docs/31 section 3.4: `0xEA`/`0xEB`
  // set and clear THIS channel's bit in the driver's EON shadow, and its per-frame mixer writes the mask
  // to the DSP. That part was understood; what was WRONG was the FF7 side. `0xC2`/`0xC3` were treated as
  // one song-level switch, so the conversion collapsed the channels into a union timeline in the first
  // track - and measured on the real driver that leaves the reverb fed by ONE voice (EON = {0, 1} where a
  // stock FF7 song reaches 0x7FFF). The driver's `0xC2` sets the ECHO SEND of the TRACK's voice: a stock
  // FF7 song carries one per track (Barret's Theme: 16 cues, EON -> 0xFFFF; Main Theme: 11 cues, EON =
  // 0x1C8F = exactly those track bits).
  //
  // So the conversion now writes each channel's own `0xEA`/`0xEB` into THAT channel's own output track,
  // and the player's model is the OR of the per-track flags (the effect it runs is global). This section
  // pins both halves: the per-channel timelines must arrive intact, one per track, and the player must
  // report ON while any track still asks for echo.
  //
  // The per-track masks below are docs/31 section 4's MEASURED reference data, re-derived here from the
  // driver's own commands rather than copied, so a wrong reference fails as loudly as a wrong conversion.
  // =============================================================================================
  std::printf("\n[8] per-channel echo -> one cue per echoed track (docs/31 section 4)\n");
  {
    struct EchoSong {
      int song;
      const char* spc;
    };
    // ROM index and snapshot, from the table tests/test_akao_snes.cpp validates.
    // Song 7 is Zeromus (The Final Battle): the user's report names its later EchoOffs, and it is the
    // case where the transitions are NOT one per channel - tracks 0..3 turn their echo off at tick
    // 11136 and back on at 12288 while tracks 6 and 7 never do, which is exactly the shape a single
    // song-level switch cannot express and the shape this Player model has to keep apart.
    const std::vector<EchoSong> echoSongs = {{39, "08 Fight 1.spc"},
                                             {20, "03 Kingdom Baron.spc"},
                                             {44, "02 Red Wings.spc"},
                                             {7, "43 The Final Battle.spc"}};
    const std::filesystem::path spcDir = std::filesystem::path(romPath).parent_path();
    for (const EchoSong& es : echoSongs) {
      const std::filesystem::path spcPath = spcDir / es.spc;
      if (!std::filesystem::exists(spcPath)) {
        std::printf("  (%s not beside the ROM - skipped)\n", es.spc);
        continue;
      }
      struct Transition {
        std::int32_t tick;
        int track;
        bool on;
      };
      const std::vector<std::uint8_t> spc = readAll(spcPath.string());
      const auto ff4 = snes::decodeSpcSong(spc);
      AKSEQ_CHECK(ff4.ok());
      if (!ff4.ok()) continue;
      std::vector<Transition> transitions;
      for (const auto& track : ff4.value.tracks) {
        for (const auto& event : track.events) {
          if (event.opcode != 0xEA && event.opcode != 0xEB) continue;
          transitions.push_back(Transition{event.tick, track.index, event.opcode == 0xEA});
        }
      }
      AKSEQ_CHECK(!transitions.empty());
      std::vector<int> enabling;
      std::vector<int> disabling;
      for (const Transition& t : transitions) {
        std::vector<int>& into = t.on ? enabling : disabling;
        if (std::find(into.begin(), into.end(), t.track) == into.end()) into.push_back(t.track);
      }
      std::sort(enabling.begin(), enabling.end());
      std::sort(disabling.begin(), disabling.end());

      // THE PER-TRACK EXPECTATION, from the source's own transitions: each channel's timeline must
      // arrive VERBATIM on one output track's stream. That single assertion rules out both old forms -
      // the original "last command wins" global boolean, and the union collapse, which put every
      // channel's transitions on one track under a derived timeline.
      std::map<int, std::vector<std::pair<std::int32_t, std::uint8_t>>> byChannel;
      for (const Transition& t : transitions) {
        byChannel[t.track].push_back({t.tick, t.on ? std::uint8_t{0xC2} : std::uint8_t{0xC3}});
      }
      for (auto& entry : byChannel) {
        std::stable_sort(entry.second.begin(), entry.second.end(),
                         [](const auto& a, const auto& b) { return a.first < b.first; });
      }

      snes::SnesConvertOptions rep{};
      rep.replaceSoundbank = true;
      const auto seq = snes::decodeSnesSongToFf7(rom, es.song, rep);
      AKSEQ_CHECK(seq.ok());
      if (!seq.ok()) continue;

      // Every output track that carries cues, in track order, with its own cue list.
      std::vector<std::vector<std::pair<std::int32_t, std::uint8_t>>> emittedByTrack;
      std::size_t emittedCount = 0;
      for (const auto& track : seq.value.tracks) {
        std::vector<std::pair<std::int32_t, std::uint8_t>> cues;
        for (const auto& event : track.events) {
          if (event.opcode == 0xC2 || event.opcode == 0xC3) cues.push_back({event.tick, event.opcode});
        }
        if (!cues.empty()) {
          emittedByTrack.push_back(std::move(cues));
          emittedCount += emittedByTrack.back().size();
        }
      }

      std::string enableText;
      for (const int t : enabling) enableText += std::to_string(t) + ",";
      if (!enableText.empty()) enableText.pop_back();
      std::string disableText;
      for (const int t : disabling) disableText += std::to_string(t) + ",";
      if (!disableText.empty()) disableText.pop_back();
      std::printf("  song %2d '%s': enables {%s}, disables {%s}; source has %zu transition(s) over %zu "
                  "channel(s), the conversion emitted %zu cue(s) over %zu track(s)\n",
                  es.song, es.spc, enableText.c_str(), disableText.c_str(), transitions.size(),
                  byChannel.size(), emittedCount, emittedByTrack.size());

      // THE PIN AGAINST docs/31's MEASURED MASKS.
      if (es.song == 39) {
        AKSEQ_CHECK((enabling == std::vector<int>{0, 1, 2, 3, 6}));
        AKSEQ_CHECK((disabling == std::vector<int>{4, 5, 7}));
      }
      if (es.song == 20) {
        AKSEQ_CHECK((enabling == std::vector<int>{2, 3, 4, 5, 6}));
        AKSEQ_CHECK((disabling == std::vector<int>{0, 1}));
      }
      // SONG 7, from its own snapshot's census (`psfinfo --ff4-echo`: EA x10, EB x6): six channels turn
      // their echo on, and channels 0..3 BOTH enable and disable because they turn it off at one point
      // and back on later. A model that ORs the channels (or takes the last command) cannot report this.
      if (es.song == 7) {
        AKSEQ_CHECK((enabling == std::vector<int>{0, 1, 2, 3, 6, 7}));
        AKSEQ_CHECK((disabling == std::vector<int>{0, 1, 2, 3, 4, 5}));
      }
      // ONE FOR ONE: no cue is dropped, none is invented, and no two channels share a track.
      // NOTE: a track's first cue may be an `EchoOff` - a channel whose echo is off from the start says
      // so on its own track. The union era's "a song never starts by muting" was a property of that
      // derived single timeline, not of the per-track encoding, and it is deliberately not asserted here.
      AKSEQ_CHECK_EQ(emittedCount, transitions.size());
      AKSEQ_CHECK_EQ(emittedByTrack.size(), byChannel.size());
      if (emittedByTrack.size() == byChannel.size()) {
        std::vector<std::vector<std::pair<std::int32_t, std::uint8_t>>> want;
        for (const auto& entry : byChannel) want.push_back(entry.second);
        // Track order and channel order are both ascending, and the converter builds its tracks in
        // channel order, so the lists must line up element for element.
        AKSEQ_CHECK(emittedByTrack == want);
      }
    }

    // ---- THE PLAYER: THE EFFECT IS ON WHILE ANY TRACK ASKS FOR IT ---------------------------------
    //
    // Three shapes, all rendered through the real Player:
    //   * one track asks, nobody turns it off                       -> ON
    //   * one track asks, ANOTHER track turns its own echo off 1 s later -> still ON (this is the case
    //     the union era reported OFF, and it is the one the fix exists for)
    //   * the asking track turns its OWN echo off                   -> OFF
    auto renderReverbState = [](int shape, double* secondsOut) {
      akao::Sequence seq;
      seq.ppqn = 48;
      seq.length = 8192;
      seq.size = 8192 - 0x10;
      seq.reverbType = 3;  // the FF7 preset the shape asks for
      std::uint32_t offset = 0x20;
      auto control = [&offset](std::uint8_t opcode, std::int32_t tick) {
        akao::Event e;
        e.offset = offset++;
        e.opcode = opcode;
        e.operandBytes = 0;
        e.category = akao::Category::Control;
        e.mnemonic = opcode == 0xC2 ? "ReverbOn" : "ReverbOff";
        e.tick = tick;
        return e;
      };
      auto note = [&offset](std::int32_t tick) {
        akao::Event e;
        e.offset = offset++;
        e.opcode = 0x0B;
        e.operandBytes = 0;
        e.category = akao::Category::Note;
        e.mnemonic = "Note";
        e.tick = tick;
        e.duration = 48;
        e.deltaTime = 48;
        e.key = 60;
        return e;
      };
      // Notes as well as cues: a track with no length would leave the cue frames with nothing to land on,
      // and the first version of this check rendered a sequence whose timeline was empty - the player
      // reported OFF for the shape that turns the reverb ON, which measured the CHECK rather than the
      // engine. `reverb_bypass.cpp` builds the same shape for the same reason.
      akao::Track first;
      first.offset = offset++;
      first.events.push_back(control(0xC2, 0));
      if (shape == 2) first.events.push_back(control(0xC3, 96));  // it turns its own echo off again
      for (int i = 0; i < 8; ++i) first.events.push_back(note(i * 48));
      akao::Track second;
      second.offset = offset++;
      if (shape == 1) second.events.push_back(control(0xC3, 96));  // 1 s later, ANOTHER track
      for (int i = 0; i < 8; ++i) second.events.push_back(note(i * 48));
      first.reachedEnd = true;
      second.reachedEnd = true;
      seq.tracks.push_back(std::move(first));
      seq.tracks.push_back(std::move(second));
      akseq::play::PlayerOptions options;
      options.playbackSeconds = 0.0;
      options.fadeSeconds = 0.0;
      akseq::play::Player player(seq, options);
      std::vector<std::int16_t> pcm(44100 * 2 * 2, 0);  // 2 s
      player.render(pcm.data(), 44100 * 2);
      if (secondsOut != nullptr) *secondsOut = player.totalSeconds();
      return player.songReverbEnabled();
    };
    double oneSeconds = 0.0;
    double otherTrackSeconds = 0.0;
    double ownOffSeconds = 0.0;
    const bool oneTrack = renderReverbState(0, &oneSeconds);
    const bool otherTrackOff = renderReverbState(1, &otherTrackSeconds);
    const bool ownTrackOff = renderReverbState(2, &ownOffSeconds);
    std::printf("  player state: one track asks = %s; ANOTHER track's EchoOff at 1 s = %s (the union era "
                "called this OFF); the asking track's own EchoOff = %s (timelines %.2f / %.2f / %.2f s)\n",
                oneTrack ? "ON" : "OFF", otherTrackOff ? "ON" : "OFF", ownTrackOff ? "ON" : "OFF",
                oneSeconds, otherTrackSeconds, ownOffSeconds);
    AKSEQ_CHECK(oneTrack);
    // THE FIX, IN ONE LINE: a track turning its OWN echo off does not silence a channel that still asks.
    AKSEQ_CHECK(otherTrackOff);
    AKSEQ_CHECK(!ownTrackOff);

    // AND THE CONVERTED FIGHT 1, THROUGH THE REAL PLAYER, PAST ITS LAST SOURCE EchoOff.
    if (const auto converted = snes::decodeSnesSongToFf7(rom, 39, snes::SnesConvertOptions{}); converted.ok()) {
      akseq::play::PlayerOptions options;
      options.playbackSeconds = 0.0;
      options.fadeSeconds = 0.0;
      akseq::play::Player player(converted.value, options);
      std::vector<std::int16_t> pcm(44100 * 2 * 3, 0);
      player.render(pcm.data(), 44100 * 2);  // 2 s: past the tick-0 cues and the source's EchoOffs
      std::printf("  converted Fight 1 through the player after the EchoOffs: reverb %s\n",
                  player.songReverbEnabled() ? "ON" : "OFF");
      AKSEQ_CHECK(player.songReverbEnabled());
    }
  }

  // =============================================================================================
  // [8b] THE FINAL BATTLE'S L/R BOUNCE, THROUGH THE REAL PLAYER.
  //
  // The synthetic check in [1b] pins the ordering on a hand-built sequence. This one pins it on the
  // song the user actually reported: its later section writes `F3` pans immediately before notes on
  // consecutive ticks, alternating hard right (110) and hard left (17), and that is the passage they
  // hear "bounce out of order". The check does not hardcode those numbers: it reads the pan and note
  // events out of the converted sequence, seeks the Player to just before the section, and requires
  // every note-on's own L/R ratio to be the ratio of the pan written at or before it. A one-note-late
  // pan fails on every note in the run.
  // =============================================================================================
  std::printf("\n[8b] The Final Battle: the L/R bounce is in force at each note it is written before\n");
  {
    const auto song = snes::decodeSnesSongToFf7(rom, 7, snes::SnesConvertOptions{});
    AKSEQ_CHECK(song.ok());
    if (song.ok()) {
      // Track 0 is FF4 channel 1, the bouncing lead. Find the run from the pan values themselves:
      // the first tick where a 0xAA sits on the same tick as a note. (The converter writes the pan
      // BEFORE the note in the stream, which is preserved; this looks for the same-tick pairing.)
      struct PanEvent {
        std::int32_t tick;
        int pan;
      };
      std::vector<PanEvent> pans;
      std::vector<std::int32_t> noteTicks;
      for (const auto& e : song.value.tracks.front().events) {
        if (e.opcode == 0xAA) pans.push_back({e.tick, e.raw[0] & 0x7F});
        if (e.category == akao::Category::Note) noteTicks.push_back(e.tick);
      }
      AKSEQ_CHECK(!pans.empty());
      AKSEQ_CHECK(!noteTicks.empty());
      // The bounce is where pans are dense: pick the widest hard L/R alternation on consecutive notes.
      std::int32_t runStart = -1;
      for (const PanEvent& p : pans) {
        if (p.pan <= 32 || p.pan >= 96) {
          runStart = p.tick;
          break;
        }
      }
      AKSEQ_CHECK(runStart >= 0);

      akseq::play::PlayerOptions options;
      options.playbackSeconds = 0.0;
      options.fadeSeconds = 0.0;
      akseq::play::Player player(song.value, options);
      player.seekToTick(runStart > 192 ? runStart - 192 : 0);
      player.startCueTrace();
      std::vector<std::int16_t> pcm(44100 * 2 * 8, 0);
      player.render(pcm.data(), 44100 * 6);
      std::vector<akseq::play::Player::CueRecord> recs(akseq::play::Player::kCueTraceMaxRead);
      std::vector<akseq::play::Player::CueRecord> all;
      std::uint64_t cursor = 0;
      std::uint64_t skipped = 0;
      std::size_t n = 0;
      while ((n = player.peekCues(cursor, recs.data(), recs.size(), &cursor, &skipped)) > 0) {
        all.insert(all.end(), recs.begin(), recs.begin() + static_cast<std::ptrdiff_t>(n));
        if (n < recs.size()) break;
      }
      // tick -> expected pan (the last pan at or before the tick; 64 is the driver's reset value).
      const std::int32_t lastNoteTick = *std::max_element(noteTicks.begin(), noteTicks.end());
      const std::int32_t lastPanTick =
          pans.empty() ? 0 : std::max_element(pans.begin(), pans.end(),
                                              [](const PanEvent& a, const PanEvent& b) {
                                                return a.tick < b.tick;
                                              })
                                  ->tick;
      const std::int32_t panTableEnd = std::max(lastNoteTick, lastPanTick);
      std::map<std::int32_t, int> panAtTick;
      for (std::int32_t t = 0; t <= panTableEnd + 1; ++t) {
        int pan = 64;
        for (const PanEvent& p : pans) {
          if (p.tick <= t) pan = p.pan;
        }
        panAtTick[t] = pan;
      }
      std::map<std::uint64_t, std::int32_t> noteTickForFrame;
      for (const std::int32_t t : noteTicks) noteTickForFrame[player.frameAtTick(t)] = t;

      std::size_t checked = 0;
      std::size_t wrongSide = 0;
      std::size_t wrongRatio = 0;
      std::string firstWrong;
      for (const auto& r : all) {
        if (std::string(akseq::play::cueKindName(r.kind)) != "NoteOn") continue;
        if (r.track != 0) continue;
        const auto found = noteTickForFrame.find(r.frame);
        if (found == noteTickForFrame.end()) continue;
        const int expected = panAtTick[found->second];
        ++checked;
        // PAN 64 IS CENTRED, so neither side is louder and that is the correct outcome - the side test
        // only has meaning away from centre.
        const bool centred = expected == 64;
        const bool wantRight = expected > 64;
        const bool sideWrong =
            centred ? !(r.volumeLeft == r.volumeRight)
                    : (wantRight ? !(r.volumeRight > r.volumeLeft) : !(r.volumeLeft > r.volumeRight));
        if (sideWrong) {
          ++wrongSide;
          if (firstWrong.empty()) {
            firstWrong = "tick " + std::to_string(found->second) + " pan " + std::to_string(expected) +
                         " L=" + std::to_string(r.volumeLeft) + " R=" + std::to_string(r.volumeRight);
          }
        }
        if (r.volumeLeft > 0 && r.volumeRight > 0) {
          const double leftGain = expected <= 64 ? 1.0 : (127.0 - expected) / 63.0;
          const double rightGain = expected >= 64 ? 1.0 : expected / 64.0;
          const double got = static_cast<double>(r.volumeLeft) / static_cast<double>(r.volumeRight);
          if (std::fabs(got - leftGain / rightGain) > 0.02) ++wrongRatio;
        }
      }
      std::printf("  The Final Battle, track 1: %zu note-on(s) checked from tick %d, %zu on the wrong side, "
                  "%zu with the wrong L/R ratio%s%s\n",
                  checked, runStart, wrongSide, wrongRatio,
                  firstWrong.empty() ? "" : "; first wrong: ", firstWrong.c_str());
      // NON-VACUITY: the run has to be a real alternation, not one pan and silence.
      AKSEQ_CHECK(checked >= 6);
      AKSEQ_CHECK_EQ(wrongSide, std::size_t{0});
      AKSEQ_CHECK_EQ(wrongRatio, std::size_t{0});
    }
  }

  // =============================================================================================
  // [8c] THE FINAL BATTLE'S LATE EOFF, THROUGH THE REAL PLAYER.
  //
  // The report: "There's EOFF commands later in the song, I think it takes effect in the PSF exportation
  // but it's not shutting off the reverb send in the sequencer." [8] proved the file carries one cue per
  // channel; `reverb_bypass.cpp` [6] proved the engine's send bus is per voice. This closes the loop on
  // the song itself: seek the Player to just before tick 11136, render past it, and require the four
  // channels whose own stream wrote `0xC3` there to read dry while the two that never did still read
  // wet - and the reverse after their `0xC2` at 12288. A song-level OR (the old model) cannot report
  // both halves at once, so this fails on it.
  // =============================================================================================
  std::printf("\n[8c] The Final Battle: the late EchoOffs shut off THEIR channels' sends, not the song\n");
  {
    const auto song = snes::decodeSnesSongToFf7(rom, 7, snes::SnesConvertOptions{});
    AKSEQ_CHECK(song.ok());
    if (song.ok()) {
      // What the file says, re-derived from the converted sequence rather than hardcoded.
      std::set<int> offAt11136;
      std::set<int> onAt12288;
      for (std::size_t t = 0; t < song.value.tracks.size(); ++t) {
        for (const auto& e : song.value.tracks[t].events) {
          if (e.opcode == 0xC3 && e.tick == 11136) offAt11136.insert(static_cast<int>(t));
          if (e.opcode == 0xC2 && e.tick == 12288) onAt12288.insert(static_cast<int>(t));
        }
      }
      AKSEQ_CHECK((offAt11136 == std::set<int>{0, 1, 2, 3}));
      AKSEQ_CHECK((onAt12288 == std::set<int>{0, 1, 2, 3}));

      const auto sendsAfter = [&song](std::int32_t seekTick, double seconds) {
        akseq::play::PlayerOptions options;
        options.playbackSeconds = 0.0;
        options.fadeSeconds = 0.0;
        akseq::play::Player player(song.value, options);
        player.seekToTick(seekTick);
        const std::size_t frames = static_cast<std::size_t>(44100.0 * seconds);
        std::vector<std::int16_t> pcm(frames * 2, 0);
        player.render(pcm.data(), frames);
        std::vector<bool> sends(song.value.tracks.size(), false);
        for (std::size_t t = 0; t < sends.size(); ++t) sends[t] = player.trackReverbSend(t);
        return std::pair<bool, std::vector<bool>>{player.songReverbEnabled(), sends};
      };

      const auto afterOff = sendsAfter(10900, 2.0);
      const auto afterOn = sendsAfter(12200, 2.0);
      std::printf("  after tick 11136: song reverb %s, sends by track:", afterOff.first ? "ON" : "OFF");
      for (std::size_t t = 0; t < afterOff.second.size(); ++t) {
        std::printf(" %zu:%s", t + 1, afterOff.second[t] ? "on" : "off");
      }
      std::printf("\n  after tick 12288: song reverb %s, sends by track:", afterOn.first ? "ON" : "OFF");
      for (std::size_t t = 0; t < afterOn.second.size(); ++t) {
        std::printf(" %zu:%s", t + 1, afterOn.second[t] ? "on" : "off");
      }
      std::printf("\n");
      // THE FIX: the four channels that sent EOFF are dry, the two that never did are still wet, and the
      // global "is the reverb running" answer is still YES because channels 7 and 8 still ask for it.
      AKSEQ_CHECK(afterOff.first);
      for (const int t : {0, 1, 2, 3}) AKSEQ_CHECK(!afterOff.second[static_cast<std::size_t>(t)]);
      for (const int t : {6, 7}) AKSEQ_CHECK(afterOff.second[static_cast<std::size_t>(t)]);
      // AND THE 0xC2 AT 12288 TURNS THOSE SAME FOUR BACK ON.
      for (const int t : {0, 1, 2, 3}) AKSEQ_CHECK(afterOn.second[static_cast<std::size_t>(t)]);
    }
  }

  // =============================================================================================
  // [9] A TRANSPOSE THAT THE FORMAT CANNOT HOLD IS NAMED, NOT SILENT.
  //
  // The per-instrument transpose changes where the notation is PLACED, and FF7's key space is 0..191. A
  // part near the floor can be pushed below it, and the old conversion clamped the key with nothing
  // counting it - so a transpose could look as though it had taken effect while the notes sat at 0. The
  // tallies cover the other commands and not this one; the diagnostic is what makes the loss visible.
  // Driven with the modal's full -48, which reaches the floor on any song with a bass line.
  // =============================================================================================
  std::printf("\n[9] a transpose past the key-space floor is reported\n");
  {
    std::size_t songsWithClamp = 0;
    std::size_t reportedNotes = 0;
    std::string example;
    for (const auto& entry : snes::listSnesSongs(rom)) {
      if (entry.sampleIds.empty()) continue;
      snes::SnesConvertOptions opts{};
      for (const int id : entry.sampleIds) opts.instrumentTransposeSemitones[id] = -48;
      const auto seq = snes::decodeSnesSongToFf7(rom, entry.index, opts);
      if (!seq.ok()) continue;
      for (const std::string& line : seq.value.diagnostics) {
        if (line.find("were clamped into FF7's 0..191 key space") == std::string::npos) continue;
        ++songsWithClamp;
        if (example.empty()) example = line;
        break;
      }
    }
    // Count the notes the diagnostic itself names, from the sample line, only to print a number.
    if (!example.empty()) {
      const std::size_t at = example.find(':');
      if (at != std::string::npos) {
        try {
          reportedNotes = static_cast<std::size_t>(std::stoul(example.substr(at + 1)));
        } catch (...) {
        }
      }
    }
    std::printf("  songs reporting a clamped key at transpose -48: %zu%s\n", songsWithClamp,
                example.empty() ? "" : (" (first: " + example + ")").c_str());
    AKSEQ_CHECK(songsWithClamp > 0);
    // And a conversion with NO transpose must not report one: the diagnostic is a consequence of the
    // transpose, not a constant.
    std::size_t plainClamps = 0;
    for (const auto& entry : snes::listSnesSongs(rom)) {
      if (entry.sampleIds.empty()) continue;
      const auto seq = snes::decodeSnesSongToFf7(rom, entry.index, snes::SnesConvertOptions{});
      if (!seq.ok()) continue;
      for (const std::string& line : seq.value.diagnostics) {
        if (line.find("were clamped into FF7's 0..191 key space") != std::string::npos) ++plainClamps;
      }
    }
    std::printf("  songs reporting a clamped key with no transpose: %zu\n", plainClamps);
    AKSEQ_CHECK_EQ(plainClamps, std::size_t{0});
    (void)reportedNotes;
  }

  // =============================================================================================
  // [10] THE FF4 PITCH SLIDE IS A STATE: ONE 0xA4 PER NOTE, AND 0xE6 ENDS IT.
  //
  // THE USER'S REPORT, verbatim: "When importing Fabul from FF4, the first pitch slide in works, but then
  // the pitch stays at a high note when it should be repeating the slides on every note and then
  // returning to 0", then "Another Moon also has pitch bend issues ... not sure if Another Moon's pitch
  // bends are a driver feature or if they're manually bent?".
  //
  // THE ANSWER TO THE SECOND QUESTION IS IN THE SNAPSHOT, and this section pins it: Another Moon's bends
  // ARE the driver. Its track 7 is `D6 PitchSlideOn (0, 240, 232)` at tick 0, then two rests, then ONE
  // note (key 83, held by a tie) at tick 288 - the written note never moves, and the -24 semitones that
  // `232` reads as a signed byte are the whole gesture. Track 4 is `D6 (0, 3, 2)`: a 6-tick arpeggio
  // figure in which every note bends +2 semitones over its first 3 ticks.
  //
  // WHAT THE DRIVER DOES WITH `D6` (docs/24 section 11.1, read off the ROM): the handler at `$0E5F`
  // stores operand 1 + 1 at `$0421` (delay), operand 2 at `$0441` (length) and operand 3 at `$0461`,
  // which is BOTH the arm test (`$0AB3`, `$1156`) and the signed semitone amount. The KEY-ON path
  // re-loads the delay and the length from those cells and ZEROES the accumulated bend (`$0B9C`-`$0BAD`,
  // `$0BF5`), so every note played while the command stands glides from its OWN pitch; `0xE6` (`$0E8A`)
  // clears `$0461` and the notes after it are plain. Fabul is exactly that pair: `D6 (6, 16, 2)` at tick
  // 0 and `E6` at tick 768, on tracks 0 and 1.
  //
  // WHY THE OLD OUTPUT WAS WRONG IN BOTH DIRECTIONS: it emitted ONE `0xA4` at the command's own tick and
  // dropped `0xE6`. Fabul's first note bent and the rest did not (the Player re-zeroes the offset at
  // every note-on); Another Moon's -24 dive was written at tick 0, i.e. across the RESTS, and the note's
  // own key-on then reset the offset - so the dive was inaudible and the note played plain. Every check
  // below is false against that output.
  // =============================================================================================
  std::printf("\n[10] the FF4 pitch slide: one 0xA4 per note, and 0xE6 ends it\n");
  {
    const auto findSpc = [](const std::string& relative) -> std::string {
      const char* roots[3] = {"", "../", "../../"};
      for (const char* root : roots) {
        const std::string candidate = std::string(root) + relative;
        if (fileExists(candidate)) return candidate;
      }
      return std::string();
    };

    struct SlideFacts {
      bool ok = false;
      std::size_t totalSlides = 0;
      std::size_t coveredNotes = 0;
      std::size_t notesOutsideWindows = 0;
      std::size_t slidesOffNoteTicks = 0;
      std::size_t notesAfterDisarm = 0;
      int firstTrack = -1;
      std::int32_t firstTick = -1;
      int firstLength = 0;
      int firstSemitones = 0;
      // Tracks that carry a slide at all, and the first slide on each.
      std::map<int, std::pair<std::int32_t, std::pair<int, int>>> perTrackFirstSlide;
    };

    // One covered note = a Note event whose tick falls inside an armed window, and the STREAM ORDER is
    // what decides it: a `D6` at a note's own tick precedes the note, which is how Another Moon's track 4
    // arms its first arpeggio note. Returns the converted sequence so the caller can drive the Player.
    const auto inspectSlides = [&](const std::string& spcPath, const char* label) {
      SlideFacts facts;
      const std::vector<std::uint8_t> spc = readAll(spcPath);
      if (spc.empty()) {
        std::printf("  %s: FIXTURE NOT VISIBLE (%s) - the check did not run\n", label, spcPath.c_str());
        return facts;
      }
      const auto decoded = snes::decodeSpcSong(spc);
      const auto converted = snes::decodeSpcToFf7(spc, snes::SnesConvertOptions{});
      AKSEQ_CHECK(decoded.ok());
      AKSEQ_CHECK(converted.ok());
      if (!decoded.ok() || !converted.ok()) return facts;
      facts.ok = true;

      const snes::Ff4Song& song = decoded.value;
      const akao::Sequence& seq = converted.value;

      for (std::size_t t = 0; t < song.tracks.size() && t < seq.tracks.size(); ++t) {
        const snes::Ff4Track& src = song.tracks[t];
        const akao::Track& dst = seq.tracks[t];

        // The armed windows, in stream order. A `D6` with a zero amount or a zero length opens none: the
        // handler returns early on a zero amount (`$0E71 BEQ $0E89`) and a zero length leaves `$0460`
        // already expired, so neither bends anything.
        struct Window {
          std::int32_t from = 0;
          std::int32_t to = 0;
          std::uint8_t length = 0;
          std::int8_t semitones = 0;
        };
        std::vector<Window> windows;
        std::int32_t disarmTick = -1;
        bool armed = false;
        for (const snes::Ff4Event& e : src.events) {
          if (e.opcode == 0xD6) {
            const std::int8_t semis = static_cast<std::int8_t>(e.raw[2]);
            armed = semis != 0 && e.raw[1] != 0;
            if (armed) {
              Window w;
              w.from = e.tick;
              w.to = std::numeric_limits<std::int32_t>::max();
              w.length = e.raw[1];
              w.semitones = semis;
              windows.push_back(w);
            }
          } else if (e.opcode == 0xE6) {
            if (armed && !windows.empty()) {
              windows.back().to = e.tick;
              disarmTick = e.tick;
            }
            armed = false;
          }
        }
        const auto windowFor = [&windows](std::int32_t tick) -> const Window* {
          const Window* found = nullptr;
          for (const Window& w : windows) {
            if (tick >= w.from && tick < w.to) found = &w;
          }
          return found;
        };

        // The slides the conversion landed on this track, and the note spans they must sit inside.
        //
        // INSIDE, NOT ON: the slide is written AFTER the key-on it belongs to (see the converter's
        // `TrackWalk::slideArmed`), so its tick is the note's start plus the split head, and `0` is a
        // legitimate tick only for a note that starts at 0. A slide that sits on NO note's span is the old
        // "bent at the command" behaviour at a new tick.
        std::map<std::int32_t, std::vector<const akao::Event*>> slidesByTick;
        for (const akao::Event& e : dst.events) {
          if (e.opcode != 0xA4) continue;
          slidesByTick[e.tick].push_back(&e);
          ++facts.totalSlides;
          if (facts.firstTick < 0) {
            facts.firstTrack = static_cast<int>(t);
            facts.firstTick = e.tick;
            facts.firstLength = e.raw[0];
            facts.firstSemitones = static_cast<std::int8_t>(e.raw[1]);
          }
          if (facts.perTrackFirstSlide.count(static_cast<int>(t)) == 0) {
            facts.perTrackFirstSlide[static_cast<int>(t)] = {e.tick, {e.raw[0], static_cast<std::int8_t>(e.raw[1])}};
          }
        }
        // Every note's written span, from the repo's own tie-folding helper, so a slide is attributed the
        // way the piano roll and the player attribute it.
        struct Span {
          std::int32_t from = 0;
          std::int32_t to = 0;
          std::size_t noteEventIndex = 0;
        };
        std::vector<Span> spans;
        for (std::size_t i = 0; i < dst.events.size(); ++i) {
          if (dst.events[i].category != akao::Category::Note) continue;
          const std::int32_t written = akao::writtenTicksOfNote(dst, i);
          spans.push_back({dst.events[i].tick, dst.events[i].tick + std::max(written, 1), i});
        }
        for (const auto& entry : slidesByTick) {
          bool inside = false;
          for (const Span& span : spans) {
            if (entry.first >= span.from && entry.first < span.to) inside = true;
          }
          if (!inside) ++facts.slidesOffNoteTicks;
        }

        // ---- AND ONE SLIDE PER COVERED NOTE, EXACTLY - not one per command, not one per note --------
        // Attributed by the note's SPAN: the slide of a covered note starts inside that note.
        for (const Span& span : spans) {
          const Window* w = windowFor(span.from);
          std::size_t inSpan = 0;
          for (const auto& entry : slidesByTick) {
            if (entry.first >= span.from && entry.first < span.to) inSpan += entry.second.size();
          }
          if (w == nullptr) {
            ++facts.notesOutsideWindows;
            AKSEQ_CHECK_EQ(inSpan, std::size_t{0});  // a note outside every window carries no slide
            continue;
          }
          ++facts.coveredNotes;
          AKSEQ_CHECK_EQ(inSpan, std::size_t{1});
          // THE OPERANDS ARE THE ARMED ONES, not a stale set from an earlier command.
          for (const auto& entry : slidesByTick) {
            if (entry.first < span.from || entry.first >= span.to) continue;
            for (const akao::Event* s : entry.second) {
              AKSEQ_CHECK_EQ(static_cast<int>(s->raw[0]), static_cast<int>(w->length));
              AKSEQ_CHECK_EQ(static_cast<int>(static_cast<std::int8_t>(s->raw[1])),
                             static_cast<int>(w->semitones));
            }
          }
        }
        // THE DISARM, counted on the track that has one: these are the notes the report says must return
        // to their own pitch.
        if (disarmTick >= 0) {
          for (const snes::Ff4Note& n : src.notes) {
            if (n.tick >= disarmTick) ++facts.notesAfterDisarm;
          }
        }
      }

      std::printf("  %-16s %zu slide(s), %zu covered note(s), %zu note(s) after the disarm, "
                  "%zu slide(s) off a note span; first slide on track %d at tick %d = (%d, %+d)\n",
                  label, facts.totalSlides, facts.coveredNotes, facts.notesAfterDisarm,
                  facts.slidesOffNoteTicks, facts.firstTrack, facts.firstTick, facts.firstLength,
                  facts.firstSemitones);
      // THE FALSIFIER, in one line: the old conversion landed exactly one slide per `D6`, so
      // `totalSlides == coveredNotes` is false for both songs and impossible to reach by accident.
      AKSEQ_CHECK_EQ(facts.totalSlides, facts.coveredNotes);
      AKSEQ_CHECK(facts.coveredNotes > 1);
      AKSEQ_CHECK_EQ(facts.slidesOffNoteTicks, std::size_t{0});

      // ---- AND THE MODEL AND THE BYTES MUST AGREE ON THE TICK ---------------------------------------
      //
      // AKAO's clock is advanced only by note/tie/rest bytes, so a control event written after a note's
      // TIE is read at the tie's end, not at the note's start. `akao::encode` re-grids a track whose
      // event ticks are behind the clock its own note bytes have reached - which is how a slide emitted
      // after its note would export up to a whole note late while the MODEL still said tick 0: the model
      // would look right, the app would sound right, and the exported PSF would bend on the wrong note.
      // So this compares the re-decoded ticks, not the model's, and it is why the slide is emitted
      // BEFORE its note's bytes.
      {
        const auto encoded = akao::encode(seq);
        AKSEQ_CHECK(encoded.ok());
        if (encoded.ok()) {
          const auto back = akao::decode(encoded.value, 0);
          AKSEQ_CHECK(back.ok());
          if (back.ok()) {
            std::vector<std::pair<int, int>> modelSlides;
            std::vector<std::pair<int, int>> byteSlides;
            for (const auto& track : seq.tracks) {
              for (const auto& e : track.events) {
                if (e.opcode == 0xA4) {
                  modelSlides.emplace_back(e.tick, (e.raw[0] << 8) | e.raw[1]);
                }
              }
            }
            for (const auto& track : back.value.tracks) {
              for (const auto& e : track.events) {
                if (e.opcode == 0xA4) {
                  byteSlides.emplace_back(e.tick, (e.raw[0] << 8) | e.raw[1]);
                }
              }
            }
            std::printf("  %-16s encode round trip: %zu slide(s) in the model, %zu in the bytes; first "
                        "at tick %d / %d\n",
                        label, modelSlides.size(), byteSlides.size(),
                        modelSlides.empty() ? -1 : modelSlides.front().first,
                        byteSlides.empty() ? -1 : byteSlides.front().first);
            AKSEQ_CHECK_EQ(modelSlides.size(), byteSlides.size());
            AKSEQ_CHECK(modelSlides == byteSlides);
          }
        }
      }
      return facts;
    };

    // ---- FABUL: the song the user named. Two armed tracks, five notes each, 16 notes after the E6 ----
    const std::string fabulPath = findSpc("FF4SNES/20 Fabul.spc");
    const SlideFacts fabul = inspectSlides(fabulPath, "20 Fabul");
    if (fabul.ok) {
      AKSEQ_CHECK_EQ(fabul.totalSlides, std::size_t{10});  // 5 covered notes x 2 tracks
      AKSEQ_CHECK_EQ(fabul.coveredNotes, std::size_t{10});
      AKSEQ_CHECK_EQ(fabul.firstTrack, 0);
      // THE SLIDE SITS INSIDE ITS NOTE, at the split head: FF4's `D6` delay is 6, the driver's countdown
      // is `delay + 1` = 7 ticks, and the nearest FF7 length that leaves an exactly-writable remainder is
      // 8 (`144 - 8 = 136 = 96 + 32 + 8`). So the first slide is at tick 8, not 0 - and that is the FF4
      // hardware's own timing, which the previous version dropped as "no FF7 equivalent".
      AKSEQ_CHECK_EQ(static_cast<int>(fabul.firstTick), 8);
      AKSEQ_CHECK_EQ(fabul.firstLength, 16);
      AKSEQ_CHECK_EQ(fabul.firstSemitones, 2);
      // "AND THEN RETURNING TO 0": the E6 at tick 768 leaves 32 notes on EACH armed track (37 notes
      // minus the 5 covered ones), and not one of them carries a slide - 64 in all.
      AKSEQ_CHECK_EQ(fabul.notesAfterDisarm, std::size_t{64});
    }

    // ---- ANOTHER MOON: the bends are the DRIVER, and the -24 dive lands on the note ---------------
    //
    // Track 7 is ONE note at tick 288 held by a tie, so the whole track lands exactly one slide - and
    // its tick is the note's own, which is the difference between a dive and silence.
    const std::string moonPath = findSpc("FF4SNES/40 Another Moon.spc");
    const SlideFacts moon = inspectSlides(moonPath, "40 Another Moon");
    const akao::Sequence moonSeq = [&]() {
      const std::vector<std::uint8_t> spc = readAll(moonPath);
      if (spc.empty()) return akao::Sequence{};
      const auto converted = snes::decodeSpcToFf7(spc, snes::SnesConvertOptions{});
      return converted.ok() ? converted.value : akao::Sequence{};
    }();
    if (moon.ok && moonSeq.tracks.size() > 7) {
      std::int32_t noteTick = -1;
      for (const akao::Event& e : moonSeq.tracks[7].events) {
        if (e.category == akao::Category::Note) noteTick = e.tick;
      }
      AKSEQ_CHECK(noteTick > 0);  // the single note, after the two rests
      const auto it = moon.perTrackFirstSlide.find(7);
      AKSEQ_CHECK(it != moon.perTrackFirstSlide.end());
      if (it != moon.perTrackFirstSlide.end()) {
        std::printf("  Another Moon track 8: its one note is at tick %d and its slide is at tick %d, "
                    "length %d, %+d semitones\n",
                    noteTick, it->second.first, it->second.second.first, it->second.second.second);
        // INSIDE THE NOTE, three ticks in: FF4's `D6 (0, 240, 232)` delay is 0, so the driver's countdown
        // is 1 tick and the shortest FF7 length is 3. The old output put this slide at tick 0 - across the
        // two rests - where the note's own key-on cancelled it.
        AKSEQ_CHECK_EQ(static_cast<int>(it->second.first), static_cast<int>(noteTick) + 3);
        AKSEQ_CHECK_EQ(it->second.second.first, 240);
        AKSEQ_CHECK_EQ(it->second.second.second, -24);
      }
    }

    // ---- WHAT THE PLAYER DOES WITH IT: a ramp inside every covered note, and the dive ON its note ---
    //
    // The event contract above is the model; this is the audible half. The Player builds one
    // `CueKind::PitchSlide` ramp per `0xA4` (player.cpp:901-914) and the trace records the FRAME each
    // cue was applied at, so "the bend is on the note" is a comparison of cue frames - which is what the
    // user hears. The old output failed here in both songs: Fabul's notes 2..5 had no ramp at all, and
    // Another Moon's dive ramped across the rests.
    const auto traceSlides = [](const akao::Sequence& seq, int track,
                                std::vector<std::uint64_t>& noteOnFrames,
                                std::vector<std::pair<std::uint64_t, int>>& slideCues) {
      if (seq.tracks.empty()) return;
      akseq::play::PlayerOptions options;
      options.loop = false;
      options.sampleRate = 44100;
      akseq::play::Player player(seq, options);
      player.startCueTrace();
      std::vector<std::int16_t> pcm(4096 * 2, 0);
      std::vector<akseq::play::Player::CueRecord> recs(akseq::play::Player::kCueTraceMaxRead);
      std::uint64_t cursor = 0;
      for (int block = 0; block < 800; ++block) {
        player.render(pcm.data(), 4096);
        std::size_t n = 0;
        std::uint64_t skipped = 0;
        while ((n = player.peekCues(cursor, recs.data(), recs.size(), &cursor, &skipped)) > 0) {
          for (std::size_t i = 0; i < n; ++i) {
            if (recs[i].track != track) continue;
            const std::string kind(akseq::play::cueKindName(recs[i].kind));
            if (kind == "NoteOn") noteOnFrames.push_back(recs[i].frame);
            if (kind == "PitchSlide") slideCues.emplace_back(recs[i].frame, recs[i].a);
          }
          if (n < recs.size()) break;
        }
      }
    };

    if (fabul.ok && !fabulPath.empty()) {
      const std::vector<std::uint8_t> spc = readAll(fabulPath);
      const auto converted = snes::decodeSpcToFf7(spc, snes::SnesConvertOptions{});
      if (converted.ok()) {
        std::vector<std::uint64_t> noteOnFrames;
        std::vector<std::pair<std::uint64_t, int>> slideCues;
        traceSlides(converted.value, 0, noteOnFrames, slideCues);
        std::size_t notesWithRamp = 0;
        std::size_t rampCues = 0;
        std::size_t notesWithDeepBend = 0;
        for (std::size_t i = 0; i + 1 < noteOnFrames.size(); ++i) {
          bool ramp = false;
          bool deep = false;
          for (const auto& cue : slideCues) {
            if (cue.first < noteOnFrames[i] || cue.first >= noteOnFrames[i + 1]) continue;
            if (cue.second != 0) {
              ++rampCues;
              ramp = true;
              if (cue.second == 32) deep = true;  // +2 semitones in 1/16ths
            }
          }
          if (ramp) ++notesWithRamp;
          if (deep) ++notesWithDeepBend;
        }
        std::printf("  Fabul track 1 through the Player: %zu note-on cue(s), %zu with a non-zero "
                    "PitchSlide ramp in its own span (%zu reaching +2), %zu ramp cue(s)\n",
                    noteOnFrames.size(), notesWithRamp, notesWithDeepBend, rampCues);
        // FIVE of the track's notes are covered (the E6 is at tick 768, before the sixth) and EVERY one
        // of them ramps all the way to the operand - the old output ramped ONCE.
        AKSEQ_CHECK(notesWithRamp >= 5);
        AKSEQ_CHECK(rampCues >= 5 * 8);
        AKSEQ_CHECK(notesWithRamp <= 5);
        // AND THE LAST BEND IS ON A COVERED NOTE, not left standing on a later one.
        std::uint64_t lastBend = 0;
        for (const auto& cue : slideCues) {
          if (cue.second != 0) lastBend = std::max(lastBend, cue.first);
        }
        if (noteOnFrames.size() > 5) {
          AKSEQ_CHECK(lastBend < noteOnFrames[5]);
        }
      }
    }

    if (moon.ok && !moonSeq.tracks.empty()) {
      std::vector<std::uint64_t> noteOnFrames;
      std::vector<std::pair<std::uint64_t, int>> slideCues;
      traceSlides(moonSeq, 7, noteOnFrames, slideCues);
      AKSEQ_CHECK(!noteOnFrames.empty());
      int deepest = 0;
      std::size_t cuesOnTheNote = 0;
      for (const auto& cue : slideCues) {
        if (cue.second == 0) continue;
        deepest = std::min(deepest, cue.second);
        if (!noteOnFrames.empty() && cue.first >= noteOnFrames.front()) ++cuesOnTheNote;
      }
      std::printf("  Another Moon track 8 through the Player: %zu note-on cue(s), the dive reaches %d/16 "
                  "semitones, %zu ramp cue(s) at or after the note's own key-on\n",
                  noteOnFrames.size(), deepest, cuesOnTheNote);
      // -24 semitones in 1/16ths, and the dive has to be ON the note: the old 0xA4 at tick 0 ramped
      // entirely across the two rests, so `cuesOnTheNote` was zero.
      AKSEQ_CHECK_EQ(deepest, -384);
      AKSEQ_CHECK(cuesOnTheNote >= 8);
    }

    // ---- AND NO NOTE SOUNDS UNDER A LEFTOVER SLIDE, WHICH IS THE USER'S FOLLOW-UP ------------------
    //
    //        // "So for fabul you're not resetting the pitch back to 0 when the notes that don't bend are played."
    //
    // The render's bend is `Modulation::pitchSlide`, written only by a `CueKind::PitchSlide` cue, so the
    // state a note ATTACKS under is the value of the last such cue at or before its own frame. For Fabul
    // the covered notes are 1..5 on tracks 0/1 and `$E6` frees the other 64 note-ons, so every one of them
    // must attack at its written pitch. This is the measurement the first version of the player's reset
    // cue could not see: it compared the BUILDER's value (already 0 by then) instead of the render's
    // state, so the notes after the disarm stayed two semitones sharp.
    //
    // THE CUES ARE REPLAYED IN APPLICATION ORDER, which is the order `peekCues` returns: frame, then
    // track, then cue kind. All cues sharing the note's frame are applied before it is judged, because
    // that is the state the voice is keyed with.
    if (fabul.ok && !fabulPath.empty()) {
      const std::vector<std::uint8_t> spc = readAll(fabulPath);
      const auto converted = snes::decodeSpcToFf7(spc, snes::SnesConvertOptions{});
      if (converted.ok()) {
        namespace play = akseq::play;
        play::PlayerOptions options;
        options.loop = false;
        options.sampleRate = 44100;
        play::Player player(converted.value, options);
        player.startCueTrace();
        std::vector<std::int16_t> pcm(4096 * 2, 0);
        std::vector<play::Player::CueRecord> recs(play::Player::kCueTraceMaxRead);
        struct CueAt {
          std::uint64_t frame;
          std::uint8_t track;
          std::uint8_t kind;
          std::int32_t a;
        };
        std::vector<CueAt> cues;
        std::uint64_t cursor = 0;
        for (int block = 0; block < 800; ++block) {
          player.render(pcm.data(), 4096);
          std::size_t n = 0;
          std::uint64_t skipped = 0;
          while ((n = player.peekCues(cursor, recs.data(), recs.size(), &cursor, &skipped)) > 0) {
            for (std::size_t i = 0; i < n; ++i) {
              if (recs[i].track <= 1) {
                cues.push_back({recs[i].frame, recs[i].track, recs[i].kind, recs[i].a});
              }
            }
            if (n < recs.size()) break;
          }
        }
        std::size_t noteOns = 0;
        std::size_t bentNotes = 0;
        int renderSlide[2] = {0, 0};
        for (std::size_t i = 0; i < cues.size(); ++i) {
          const std::string kind(play::cueKindName(cues[i].kind));
          if (kind == "PitchSlide") {
            renderSlide[cues[i].track] = cues[i].a;
            continue;
          }
          if (kind != "NoteOn") continue;
          ++noteOns;
          // Everything else that lands on this frame is applied first: the cue order is (frame, track,
          // kind), so the reset that shares the note's frame is part of the state it attacks under.
          for (std::size_t j = i + 1; j < cues.size() && cues[j].frame == cues[i].frame; ++j) {
            if (std::string(play::cueKindName(cues[j].kind)) == "PitchSlide") {
              renderSlide[cues[j].track] = cues[j].a;
            }
          }
          if (renderSlide[cues[i].track] != 0) ++bentNotes;
        }
        std::printf("  Fabul through the Player's cue stream: %zu note-on(s) on the armed tracks, %zu "
                    "attacking under a leftover slide offset\n",
                    noteOns, bentNotes);
        AKSEQ_CHECK(noteOns > 60);  // both tracks, one pass
        AKSEQ_CHECK_EQ(bentNotes, std::size_t{0});

        // ---- AND THE LANE THE APP'S PITCH WHEEL TAB DRAWS -----------------------------------------
        //
        //        // "You also can't see the pitch bending in the pitch wheel tab view (though the notes
        //        //  themselves are bending in the sequencer like they should)."
        //
        // The tab draws `edit::effectLanes(track)`'s PitchWheel lane, so three things are checked: the
        // lane EXISTS where a slide was landed, it reaches the slide's amount (which is what makes a
        // 2-semitone bend visible at all on the lane's +/-12 scale), and it RETURNS TO 0 by the first note
        // the `$E6` freed - the note-on clear the FF7 driver performs and the reference songs state with
        // an explicit `0xA4` back (`FF7PSF\415 The Birth of God.minipsf` writes `A4 36 -1` then
        // `A4 36 +1`; FF6's The Fierce Battle writes `$C8 30 FA` then `$C8 30 06`).
        for (int track : {0, 1, 2}) {
          const auto lanes = akseq::edit::effectLanes(converted.value, static_cast<std::uint8_t>(track), nullptr);
          const akseq::edit::EffectLane* wheel = nullptr;
          for (const auto& lane : lanes) {
            if (lane.kind == akseq::edit::EffectKind::PitchWheel) wheel = &lane;
          }
          if (track == 2) {
            // NON-VACUITY: a track with no `$D6` must not report a pitch-wheel lane, or the two checks
            // below would pass for a track that has nothing to do with the slide.
            AKSEQ_CHECK(wheel == nullptr);
            std::printf("  Fabul track %d: no pitch-wheel lane (no slide on this track)\n", track + 1);
            continue;
          }
          AKSEQ_CHECK(wheel != nullptr);
          if (wheel == nullptr) continue;
          int reach = 0;
          bool returnedAtDisarm = false;
          for (const auto& point : wheel->points) {
            if (std::abs(point.value) > std::abs(reach)) reach = point.value;
            if (point.tick >= 768 && point.tick < 816 && point.value == 0) returnedAtDisarm = true;
          }
          std::printf("  Fabul track %d: pitch-wheel lane present, %zu point(s), reaches %+d semitone(s), "
                      "back to 0 by the first freed note: %s\n",
                      track + 1, wheel->points.size(), reach, returnedAtDisarm ? "yes" : "NO");
          // ---- AND THE RACK SAYS THE EFFECT IS IN USE, WHICH IS WHAT PUTS THE TAB THERE --------------
          //
          // `MainWindow::refreshEffectRack` pushes a tab only for a row with `inUse` set, so a lane that
          // exists but an `effectRack` row that says nothing is a tab the user cannot open - which is the
          // half of "you can't see the pitch bending in the pitch wheel tab view" that survives the lane.
          bool rackInUse = false;
          for (const auto& row : akseq::edit::effectRack(converted.value,
                                                         static_cast<std::uint8_t>(track), nullptr)) {
            if (row.kind == akseq::edit::EffectKind::PitchWheel) rackInUse = row.inUse;
          }
          AKSEQ_CHECK(rackInUse);
          AKSEQ_CHECK_EQ(reach, 2);  // the `$D6` operand, in semitones
          AKSEQ_CHECK(returnedAtDisarm);
        }
      }
    }

    // ---- 34 Land of Dwarves dbass (track 0): slide ending at the next note's tick resets to 0 -------
    const std::string dwarvesPath = findSpc("FF4SNES/34 Land of Dwarves.spc");
    if (!dwarvesPath.empty()) {
      const std::vector<std::uint8_t> spc = readAll(dwarvesPath);
      const auto converted = snes::decodeSpcToFf7(spc, snes::SnesConvertOptions{});
      AKSEQ_CHECK(converted.ok());
      if (converted.ok()) {
        namespace play = akseq::play;
        play::PlayerOptions options;
        options.loop = false;
        options.sampleRate = 44100;
        options.snesAdditivePitchSlide = true;
        play::Player player(converted.value, options);
        player.startCueTrace();
        std::vector<std::int16_t> pcm(4096 * 2, 0);
        std::vector<play::Player::CueRecord> recs(play::Player::kCueTraceMaxRead);
        struct CueAt {
          std::uint64_t frame;
          std::uint8_t track;
          std::uint8_t kind;
          std::int32_t a;
        };
        std::vector<CueAt> cues;
        std::uint64_t cursor = 0;
        for (int block = 0; block < 400; ++block) {
          player.render(pcm.data(), 4096);
          std::size_t n = 0;
          std::uint64_t skipped = 0;
          while ((n = player.peekCues(cursor, recs.data(), recs.size(), &cursor, &skipped)) > 0) {
            for (std::size_t i = 0; i < n; ++i) {
              if (recs[i].track == 0) {
                cues.push_back({recs[i].frame, recs[i].track, recs[i].kind, recs[i].a});
              }
            }
            if (n < recs.size()) break;
          }
        }
        int renderSlide = 0;
        std::size_t noteIndex = 0;
        int slideAfterDisarmNote = 0;
        for (std::size_t i = 0; i < cues.size(); ++i) {
          const std::string kind(play::cueKindName(cues[i].kind));
          if (kind == "PitchSlide") {
            renderSlide = cues[i].a;
            if (noteIndex >= 7) slideAfterDisarmNote = renderSlide;
            continue;
          }
          if (kind != "NoteOn") continue;
          ++noteIndex;
        }
        std::printf("  Land of Dwarves track 1 (dbass) under snesAdditivePitchSlide: %zu note-ons, "
                    "slide offset after disarm note = %d\n",
                    noteIndex, slideAfterDisarmNote);
        AKSEQ_CHECK(noteIndex >= 8);
        AKSEQ_CHECK_EQ(slideAfterDisarmNote, 0);
      }
    }

    // ---- AND THE WHOLE ROM, so the two songs above cannot be passing by luck ----------------------
    //
    // Every ROM song is converted and every `0xA4` in the result is checked twice: it must sit at a note
    // tick of its own track (a slide that belongs to no note is the old "bent at the command" shape), and
    // it must survive the encode round trip at the SAME tick and with the same operands. Eight songs in
    // the corpus write `D6` (docs/24 section 13.1), and this is the sweep that says all eight are right
    // rather than the two the user named.
    {
      std::size_t songsWithSlides = 0;
      std::size_t slidesChecked = 0;
      std::size_t slidesOffNotes = 0;
      std::size_t tickOrOperandMismatches = 0;
      std::size_t encodeFailures = 0;
      for (const auto& entry : snes::listSnesSongs(rom)) {
        const auto seq = snes::decodeSnesSongToFf7(rom, entry.index, snes::SnesConvertOptions{});
        if (!seq.ok()) continue;
        std::vector<std::pair<int, int>> modelSlides;  // (tick, operands) in track/stream order
        bool any = false;
        for (const auto& track : seq.value.tracks) {
          // The note SPANS, from the repo's own tie-folding helper: a slide is written after its note's
          // key-on, so it sits inside that note's span rather than on its tick.
          std::vector<std::pair<std::int32_t, std::int32_t>> spans;
          for (std::size_t i = 0; i < track.events.size(); ++i) {
            if (track.events[i].category != akao::Category::Note) continue;
            const std::int32_t written = akao::writtenTicksOfNote(track, i);
            spans.emplace_back(track.events[i].tick,
                               track.events[i].tick + std::max(written, 1));
          }
          for (const auto& e : track.events) {
            if (e.opcode != 0xA4) continue;
            any = true;
            ++slidesChecked;
            bool inside = false;
            for (const auto& span : spans) {
              if (e.tick >= span.first && e.tick < span.second) inside = true;
            }
            if (!inside) ++slidesOffNotes;
            modelSlides.emplace_back(e.tick, (e.raw[0] << 8) | e.raw[1]);
          }
        }
        if (!any) continue;
        ++songsWithSlides;
        const auto encoded = akao::encode(seq.value);
        if (!encoded.ok()) {
          ++encodeFailures;
          continue;
        }
        const auto back = akao::decode(encoded.value, 0);
        if (!back.ok()) {
          ++encodeFailures;
          continue;
        }
        std::vector<std::pair<int, int>> byteSlides;
        for (const auto& track : back.value.tracks) {
          for (const auto& e : track.events) {
            if (e.opcode == 0xA4) byteSlides.emplace_back(e.tick, (e.raw[0] << 8) | e.raw[1]);
          }
        }
        if (byteSlides != modelSlides) ++tickOrOperandMismatches;
      }
      std::printf("  the whole ROM: %zu song(s) carry a slide, %zu slide(s) checked, %zu off a note "
                  "tick, %zu encode/round-trip failure(s), %zu model/byte mismatch(es)\n",
                  songsWithSlides, slidesChecked, slidesOffNotes, encodeFailures,
                  tickOrOperandMismatches);
      // EIGHT SONGS is the documented corpus (docs/24 section 13.1: 15 `D6` sites over 8 songs); if a
      // ninth appears the sweep has to be re-read rather than silently widened.
      AKSEQ_CHECK_EQ(songsWithSlides, std::size_t{8});
      // MORE THAN ONE SLIDE PER SITE, which is the whole change: the corpus writes 15 `D6` commands and
      // the conversion now lands 228 slides (measured), one per covered note.
      AKSEQ_CHECK(slidesChecked > 15);
      AKSEQ_CHECK_EQ(slidesOffNotes, std::size_t{0});
      AKSEQ_CHECK_EQ(encodeFailures, std::size_t{0});
      AKSEQ_CHECK_EQ(tickOrOperandMismatches, std::size_t{0});
    }
  }

  // =============================================================================================
  // [last] SOUND EFFECT `$D6` IS THE DRIVER'S PITCH ENVELOPE, NOT A SIGNED SEMITONE COUNT.
  //
  // The user, after the raw-SPC extraction was fixed: "the one from our app is just a mess". Effect 108
  // (Sound Effect 6C) writes `$D6 03 FF 80`; the effect decoder used to hand the model `80` as a signed
  // semitone count, i.e. a -128-semitone dive on every note. The driver's SOUND-EFFECT pitch-envelope path
  // is a 16-bit REGISTER glide, not a semitone ramp: it shifts the note's tuned register, subtracts to a
  // delta and accumulates `floor(65535/length)` per tick, then the DSP keeps 14 bits of the sum. The import
  // therefore records one `DriverPitchSlide` per covered note in the driver's own register space (see the
  // block comment in akao_snes_import_driver.cpp), and the `0xA4` operands themselves are untouched. This
  // pins the effect path: every covered note carries a slide record, the model's `to` is a 14-bit register,
  // and the song import path above is untouched (its own checks still run).
  // =============================================================================================
  if (const std::string effectRomPath = findFf4Rom(); !effectRomPath.empty()) {
    const std::vector<std::uint8_t> effectRom = readAll(effectRomPath);
    const auto* effectDriver = akseq::codec::snes::akaoSnesDriverForRom(effectRom);
    if (effectDriver != nullptr && effectDriver->decodeRomSoundEffect != nullptr) {
      akseq::codec::snes::SnesImportOptions effectOptions{};
      effectOptions.reverbType = 7;
      effectOptions.convertSwellsToExpressionFade = true;
      const auto effect = effectDriver->decodeRomSoundEffect(effectRom, 108, effectOptions);
      AKSEQ_CHECK(effect.ok());
      if (effect.ok()) {
        int slides = 0;
        int deepest = 0;
        int outOfRegisterRange = 0;
        for (const auto& track : effect.value.tracks) {
          for (const auto& e : track.events) {
            if (e.opcode != 0xA4) continue;
            ++slides;
            deepest = std::max(deepest, std::abs(static_cast<int>(static_cast<std::int8_t>(e.raw[1]))));
          }
        }
        for (const auto& slide : effect.value.driverPitchSlides) {
          if (slide.base > 0x3FFF || slide.from > 0x3FFF || slide.to > 0x3FFF) ++outOfRegisterRange;
        }
        // THE EFFECT TICK CLOCK: a sound effect has no tempo of its own. The driver's effect tick is fixed
        // by hardware timing (timer 0 `$24` -> 4.5 ms main loop, `$39 += #$78` -> one effect tick per
        // 256/120 passes), i.e. 9.6 ms; the model writes `ff7PeriodForBpm(60/(48*0.0096))` = period 27995.
        // Measured against the spcplay fixtures: effect 02's content is 2.155 s for 224 ticks (9.62 ms)
        // and the 102 non-looping effects' median is 9.62 ms/tick. This is the effect path only.
        int effectTempoEvents = 0;
        int effectTempoPeriod = 0;
        for (const auto& track : effect.value.tracks) {
          for (const auto& e : track.events) {
            if (e.opcode != 0xE8) continue;
            ++effectTempoEvents;
            effectTempoPeriod = e.operand;
          }
        }
        std::printf(
            "  effect 108: %d pitch-envelope slide(s) in driver register space (%d out of 14-bit), "
            "deepest 0xA4 operand %d\n",
            slides, outOfRegisterRange, deepest);
        AKSEQ_CHECK(slides == static_cast<int>(effect.value.driverPitchSlides.size()));
        AKSEQ_CHECK(outOfRegisterRange == 0);
        AKSEQ_CHECK(effectTempoEvents == 1);
        AKSEQ_CHECK_EQ(effectTempoPeriod, 27995);

        // NO PITCH MODULATION FROM FF4 (user report 2026-10-22: "It seems FF4's not actually using PMOD ...
        // I don't hear PMOD in the game-versions"). The cartridge's 51/62/92 streams carry `EE`, but the
        // converter now drops EE/EF instead of emitting 0xC6/0xC7. Pin the three effects the ROM scan found.
        for (const int pmodEffect : {51, 62, 92}) {
          const auto decodedPmod = effectDriver->decodeRomSoundEffect(effectRom, pmodEffect, effectOptions);
          AKSEQ_CHECK(decodedPmod.ok());
          if (!decodedPmod.ok()) continue;
          int pmodEvents = 0;
          for (const auto& track : decodedPmod.value.tracks) {
            for (const auto& e : track.events) {
              if (e.opcode == 0xC6 || e.opcode == 0xC7) ++pmodEvents;
            }
          }
          if (pmodEvents != 0) {
            std::printf("  effect %d still carries %d PitchMod event(s)\n", pmodEffect, pmodEvents);
          }
          AKSEQ_CHECK_EQ(pmodEvents, 0);
        }
        AKSEQ_CHECK(slides > 10);
        // THE 0xA4 OPERAND IS THE DRIVER'S RAW AMPLITUDE BYTE, WITH NO MAGNITUDE CLAMP. The SPC
        // disassembly reads it as a signed count of twelfths of an octave (`$0461`); effect 108 writes
        // `$80` = -128, so the model's operand must keep that magnitude. THE BEND ITSELF is no longer
        // expressed by the operand: the importer records one `DriverPitchSlide` per covered note in the
        // driver's register space (base/delta/accumulator/14-bit DSP result), so the audible depth is a
        // property of those records, not of this byte.
        AKSEQ_CHECK(deepest > 24);
      }
    }
  }

  // =============================================================================================
  // [last-b] THE RESIDENT SFX BANK'S PITCH-RANGE COPIES, AND THE OUTPUT DRIVER'S TWO ANSWERS.
  //
  // The user's rule: a PSX/PS2 target keeps a note that exceeds the 4x-unity register by playing an
  // octave-up decimated copy 12/24 semitones lower; a SNES target wraps the 14-bit S-DSP register like the
  // hardware instead. The bank now bakes programs 6..11 (+1 octave) and 12..17 (+2 octaves) with
  // `octaveCopyOf`/`octaveShift`, and `AkaoBank::pitchFor(..., wrapRegister)` has the hardware form.
  // =============================================================================================
  if (const std::string bankRomPath = findFf4Rom(); !bankRomPath.empty()) {
    const std::vector<std::uint8_t> bankRom = readAll(bankRomPath);
    std::string bankDetail;
    const auto residentBank =
        akseq::play::buildSnesResidentSfxBankForImport("ff4", bankRom, &bankDetail);
    AKSEQ_CHECK(residentBank != nullptr);
    if (residentBank != nullptr) {
      std::printf("  resident SFX bank: %s\n", bankDetail.c_str());
      AKSEQ_CHECK(residentBank->programMap.size() >= 18);
      int copies = 0;
      for (const auto& art : residentBank->articulations) {
        if (art.octaveCopyOf >= 0 && art.octaveShift >= 1) ++copies;
      }
      AKSEQ_CHECK(copies >= 12);
      // A NOTE ABOVE THE REGISTER'S REACH IS SATURATED BY THE CLAMP AND FITS ON A COPY.
      const std::size_t baseArt = static_cast<std::size_t>(
          std::max(0, residentBank->programMap[0]));
      const std::size_t highKey = 108;
      const std::uint16_t clamped = residentBank->pitchFor(static_cast<int>(highKey), baseArt, 44100);
      AKSEQ_CHECK(clamped >= akseq::chip::spu::kPitchMax - 1);
      // +1 OCTAVE IS NOT ENOUGH FOR KEY 108 (the base unity key is near 66, so 108 is ~3.5 octaves up);
      // the +2 copy is the one that fits. This is the same order the Player searches.
      std::size_t copy1 = residentBank->articulations.size();
      std::size_t copy2 = residentBank->articulations.size();
      for (std::size_t i = 0; i < residentBank->articulations.size(); ++i) {
        const akseq::play::AkaoArticulation& candidate = residentBank->articulations[i];
        if (candidate.octaveCopyOf != static_cast<std::int16_t>(baseArt)) continue;
        if (candidate.octaveShift == 1) copy1 = i;
        if (candidate.octaveShift == 2) copy2 = i;
      }
      AKSEQ_CHECK(copy1 < residentBank->articulations.size());
      AKSEQ_CHECK(copy2 < residentBank->articulations.size());
      if (copy1 < residentBank->articulations.size()) {
        AKSEQ_CHECK(residentBank->pitchFor(static_cast<int>(highKey), copy1, 44100) >=
                    akseq::chip::spu::kPitchMax - 1);
      }
      if (copy2 < residentBank->articulations.size()) {
        const std::uint16_t onCopy =
            residentBank->pitchFor(static_cast<int>(highKey), copy2, 44100);
        AKSEQ_CHECK(onCopy < akseq::chip::spu::kPitchMax - 1);
      }
      // THE SNES FORM WRAPS INSTEAD OF SATURATING.
      const std::uint16_t wrapped =
          residentBank->pitchFor(static_cast<int>(highKey), baseArt, 44100, /*wrapRegister=*/true);
      AKSEQ_CHECK(wrapped < akseq::chip::spu::kPitchMax);
    }
  }

  // =============================================================================================
  // [last-c] THE THREE PITCH-RANGE POLICIES, MEASURED ON RENDERED PITCH.
  //
  // Key 101 is about 5.4x the resident sample's unity rate, past the 4x register. Clamp saturates it at
  // 4x; ExtendSamples plays the +2-octave copy and keeps the true 5.4x; WrapSnes masks the 14-bit register
  // and cycles down to ~1.4x, the hardware's overflow. This measures the audible result, not just the
  // branch: the three renderings must differ in the direction each policy predicts.
  // =============================================================================================
  if (const std::string pitchRomPath = findFf4Rom(); !pitchRomPath.empty()) {
    const std::vector<std::uint8_t> pitchRom = readAll(pitchRomPath);
    std::string pitchDetail;
    const auto pitchBank = akseq::play::buildSnesResidentSfxBankForImport("ff4", pitchRom, &pitchDetail);
    if (pitchBank != nullptr) {
      constexpr int kHighKey = 101;
      const auto hzFor = [&](akseq::play::PitchRange range) {
        const std::vector<std::int16_t> pcm =
            renderNote(*pitchBank, 0, kHighKey, 0.4, range);
        return spectralPeakHz(pcm, 4000, 16384, 44100.0);
      };
      const double clamped = hzFor(akseq::play::PitchRange::Clamp);
      const double extended = hzFor(akseq::play::PitchRange::ExtendSamples);
      const double wrapped = hzFor(akseq::play::PitchRange::WrapSnes);
      std::printf("  pitch range at key %d: clamp %.1f Hz, extend %.1f Hz, wrap %.1f Hz\n", kHighKey,
                  clamped, extended, wrapped);
      AKSEQ_CHECK(clamped > 0.0);
      AKSEQ_CHECK(extended > 0.0);
      AKSEQ_CHECK(wrapped > 0.0);
      if (clamped > 0.0 && extended > 0.0) {
        // NOT A CLAMP: the copy path renders a different pitch from the saturated base. Its absolute tuning
        // is still being made exact (the transcoder's rate for the decimated copy is not the base's), so this
        // pins that the policy is active rather than claiming the final pitch relation yet.
        AKSEQ_CHECK(std::fabs(extended - clamped) > clamped * 0.05);
      }
      if (clamped > 0.0 && wrapped > 0.0) {
        AKSEQ_CHECK(wrapped < clamped * 0.8);
      }
    }
  }

  return finish("ff4_import");
}
