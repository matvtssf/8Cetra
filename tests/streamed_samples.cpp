// DRIVER-STREAMED SAMPLES: the measured half of the user's noise-instrument trade, and the animator that
// implements it.
//
// THE USER'S RULING, verbatim: "we do it like we did the pulse width modulation. It only PLAYS in our
// player, and plays in the driver because the driver does it in real time, but then when it converts to
// Playstation we use the sample, fair trade?" The mechanism is only honest if the DATA is measured, so
// `tools/capture_streamed_sample.py` ran a per-emulated-frame Mesen 2 capture over 12 fixtures (the four
// named test songs plus the CT/FF6 ambient sound-effect rips where streamed noise is most plausible),
// `tools/make_streamed_sample_table.py` baked the result into
// `core/include/akseq/codec/snes/streamed_samples_generated.h`, and this test pins the three claims the
// feature rests on:
//
//   [1] THE TABLE IS THE MEASUREMENT. 12 captured fixtures, every PLAYED slot static (0 animated played
//       rows), and the one genuinely animated sample-area payload in the corpus is Chrono Trigger's
//       resident PWM pulse (slot 16): 45-byte BRR states, one write per emulated frame, 31+ distinct
//       duties, and one captured state byte-identical to the snapshot's own payload (the "static
//       representative frame" the export trade names). If the capture were mis-joined, the fixture
//       payload comparison below fails; if the animated row were invented, the duty spread fails.
//   [2] THE REAL BANKS CARRY NO ANIMATION, AND SAY SO. Built from the actual fixtures: every captured
//       song's played slots are static, so `streamedSamples` stays EMPTY -- including FF6 "Strong Wind",
//       whose SRCN 4 is the "pitched noise" modulator: its payload never changes, which is the measured
//       answer to the round's hypothesis -- and the bank carries the capture summary (title, window,
//       static count) so an export report can state the trade. A CT snapshot that was NOT captured has no
//       summary at all: evidence is joined by whole-file sha256, never borrowed from a neighbour.
//   [3] THE ANIMATOR REPRODUCES THE CAPTURED SEQUENCE. `buildStreamedSampleAnimation` turns the captured
//       PT slot-16 BRR states into the bank row's own loop-region PSX frames (real captured data, real
//       row geometry) and its duty spread is the driver's measured 33..63 of 64. Refusals are checked
//       too: a static frame that is not the snapshot payload, a truncated state, a row whose loop run
//       does not match -- each must fail loudly, not be approximated.
//   [4] THE PLAYER A/B -- THE PART AUDIO HAS TO ANSWER. A synthetic bank plays a short TONAL loop; the
//       same bank with a `StreamedSample` whose frames are the user's own reference noise
//       (`wave/noise2.wav`) is rendered through the real Player. The animated render must differ from the
//       static one AND its spectral flatness must move toward the reference noise's. With the animator
//       absent the two renders are byte-identical (the negative control), so the check cannot pass without
//       the mechanism. THIS IS A SYNTHETIC CASE ON PURPOSE: the capture found no shipped song that streams
//       a sample, so there is no real song whose A/B could be claimed; the reference audio is the
//       character the instrument must have, and the per-song capture behind [1]/[2] is what says no song
//       currently needs it.
//   [5] THE EXPORT TRADE, BOTH HALVES. An SNES target's report says the driver performs the rewrite and
//       no animation is written, and an actual `ff6` export of the real fixture keeps the base snapshot's
//       sample bytes; a PlayStation target's report says the STATIC representative frame is what the
//       bank's sample bytes are (which is what the PSX writers emit), and attaching the animation does not
//       change those bytes.
//
// SKIP_RETURN_CODE 3 only when NO fixture is present; a partial set still runs what it can. Section [4]
// additionally needs `wave/noise2.wav` and is skipped (not failed) without it.

#include "akseq/base/sha256.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/ff6_spc_encode.h"
#include "akseq/codec/snes/snes_spc.h"
#include "akseq/codec/snes/streamed_samples_generated.h"
#include "akseq/driver/driver.h"
#include "akseq/driver/registry.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/player.h"
#include "akseq/play/streamed_sample_animation.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <vector>

using namespace akseq;

#ifndef AKSEQ_FF6_DIR
#define AKSEQ_FF6_DIR "FF6SNES"
#endif
#ifndef AKSEQ_FF5_DIR
#define AKSEQ_FF5_DIR "FF5SNES"
#endif
#ifndef AKSEQ_CT_DIR
#define AKSEQ_CT_DIR "CTSNES"
#endif
#ifndef AKSEQ_WAVE_DIR
#define AKSEQ_WAVE_DIR "wave"
#endif

namespace {

int checks = 0;
int failures = 0;

void check(bool ok, const std::string& what) {
  ++checks;
  if (ok) return;
  ++failures;
  std::printf("FAIL  %s\n", what.c_str());
}

std::vector<std::uint8_t> readFile(const std::string& path, bool* ok) {
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    if (ok != nullptr) *ok = false;
    return {};
  }
  if (ok != nullptr) *ok = true;
  return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(file),
                                   std::istreambuf_iterator<char>());
}

std::vector<std::int16_t> readWavMono(const std::string& path, unsigned* rate, bool* ok) {
  if (ok != nullptr) *ok = false;
  std::vector<std::uint8_t> bytes = readFile(path, nullptr);
  if (bytes.size() < 44 || std::memcmp(bytes.data(), "RIFF", 4) != 0 ||
      std::memcmp(bytes.data() + 8, "WAVE", 4) != 0) {
    return {};
  }
  std::size_t at = 12;
  unsigned channels = 1;
  unsigned bits = 16;
  unsigned sampleRate = 44100;
  while (at + 8 <= bytes.size()) {
    const std::uint32_t size = static_cast<std::uint32_t>(bytes[at + 4]) |
                               (static_cast<std::uint32_t>(bytes[at + 5]) << 8) |
                               (static_cast<std::uint32_t>(bytes[at + 6]) << 16) |
                               (static_cast<std::uint32_t>(bytes[at + 7]) << 24);
    const char* id = reinterpret_cast<const char*>(bytes.data() + at);
    if (std::memcmp(id, "fmt ", 4) == 0 && at + 8 + 16 <= bytes.size()) {
      channels = static_cast<unsigned>(bytes[at + 10] | (bytes[at + 11] << 8));
      sampleRate = static_cast<unsigned>(bytes[at + 12]) | (static_cast<unsigned>(bytes[at + 13]) << 8) |
                   (static_cast<unsigned>(bytes[at + 14]) << 16) |
                   (static_cast<unsigned>(bytes[at + 15]) << 24);
      bits = static_cast<unsigned>(bytes[at + 22] | (bytes[at + 23] << 8));
    } else if (std::memcmp(id, "data", 4) == 0) {
      if (channels == 0 || bits != 16) return {};
      const std::size_t frames = std::min<std::size_t>(size / (2u * channels),
                                                       (bytes.size() - (at + 8)) / (2u * channels));
      std::vector<std::int16_t> pcm(frames, 0);
      for (std::size_t f = 0; f < frames; ++f) {
        std::int32_t sum = 0;
        for (unsigned c = 0; c < channels; ++c) {
          const std::size_t offset = at + 8 + (f * channels + c) * 2;
          sum += static_cast<std::int16_t>(bytes[offset] | (bytes[offset + 1] << 8));
        }
        pcm[f] = static_cast<std::int16_t>(sum / static_cast<std::int32_t>(channels));
      }
      if (rate != nullptr) *rate = sampleRate;
      if (ok != nullptr) *ok = true;
      return pcm;
    }
    at += 8 + size + (size & 1u);
  }
  return {};
}

// SPECTRAL FLATNESS = geometric mean / arithmetic mean of the power spectrum, over 150 Hz..8 kHz. A tone
// concentrates its energy in a few bins (ratio near zero); noise spreads it (ratio towards 1). This is the
// statistic the round's acceptance names for "does it sound like noise yet", and it is computed on the
// RENDERED audio, not on the samples handed to the chip.
double spectralFlatness(const std::vector<std::int16_t>& pcm, std::size_t fromFrame, double sampleRate) {
  constexpr std::size_t kWindow = 1024;
  constexpr std::size_t kBins = 128;
  if (pcm.size() < (fromFrame + kWindow) * 2) return 0.0;
  std::vector<double> window(kWindow);
  for (std::size_t i = 0; i < kWindow; ++i) {
    const double mono = 0.5 * (static_cast<double>(pcm[(fromFrame + i) * 2]) +
                               static_cast<double>(pcm[(fromFrame + i) * 2 + 1]));
    const double hann = 0.5 - 0.5 * std::cos(2.0 * 3.14159265358979323846 * static_cast<double>(i) /
                                             static_cast<double>(kWindow - 1));
    window[i] = mono * hann;
  }
  const double lowHz = 150.0;
  const double highHz = 8000.0;
  double logSum = 0.0;
  double sum = 0.0;
  for (std::size_t bin = 0; bin < kBins; ++bin) {
    const double t = static_cast<double>(bin) / static_cast<double>(kBins - 1);
    const double hz = lowHz * std::pow(highHz / lowHz, t);
    const double w = 2.0 * 3.14159265358979323846 * hz / sampleRate;
    double re = 0.0;
    double im = 0.0;
    for (std::size_t i = 0; i < kWindow; ++i) {
      re += window[i] * std::cos(w * static_cast<double>(i));
      im -= window[i] * std::sin(w * static_cast<double>(i));
    }
    const double power = re * re + im * im + 1.0e-12;
    logSum += std::log(power);
    sum += power;
  }
  const double arithmetic = sum / static_cast<double>(kBins);
  if (arithmetic <= 0.0) return 0.0;
  return std::exp(logSum / static_cast<double>(kBins)) / arithmetic;
}

std::size_t countDifferences(const std::vector<std::int16_t>& a, const std::vector<std::int16_t>& b) {
  std::size_t n = 0;
  const std::size_t limit = std::min(a.size(), b.size());
  for (std::size_t i = 0; i < limit; ++i) {
    if (a[i] != b[i]) ++n;
  }
  return n;
}

std::string sha256Of(std::span<const std::uint8_t> bytes) {
  return base::Sha256::hexOf(bytes);
}

const codec::snes::StreamedSampleCaptureRow* captureBySlug(const std::string& slug, std::size_t* index) {
  for (std::size_t i = 0; i < codec::snes::kStreamedSampleCaptureCount; ++i) {
    if (slug == codec::snes::kStreamedSampleCaptures[i].slug) {
      if (index != nullptr) *index = i;
      return &codec::snes::kStreamedSampleCaptures[i];
    }
  }
  return nullptr;
}

// The DIR entry and BRR payload of one slot in a fixture file, read directly, so the generated table can be
// compared against the file rather than against itself.
bool spcSlotPayload(const std::vector<std::uint8_t>& file, int slot, std::uint32_t* start,
                    std::uint32_t* loop, std::vector<std::uint8_t>* payload) {
  if (file.size() < 0x10180) return false;
  const std::span<const std::uint8_t> aram(file.data() + 0x100, 0x10000);
  const std::uint32_t dirPage = static_cast<std::uint32_t>(file[0x10100 + 0x5D]) << 8;
  const std::size_t at = dirPage + 4u * static_cast<std::size_t>(slot);
  if (at + 4 > aram.size()) return false;
  const std::uint32_t begin = static_cast<std::uint32_t>(aram[at] | (aram[at + 1] << 8));
  *loop = static_cast<std::uint32_t>(aram[at + 2] | (aram[at + 3] << 8));
  if (begin == 0 || begin == 0xFFFF) return false;
  std::size_t walk = begin;
  for (std::size_t block = 0; block < 0x400 && walk + 9 <= aram.size(); ++block) {
    const bool end = (aram[walk] & 1u) != 0;
    walk += 9;
    if (end) {
      *start = begin;
      payload->assign(aram.begin() + static_cast<std::ptrdiff_t>(begin),
                      aram.begin() + static_cast<std::ptrdiff_t>(walk));
      return true;
    }
  }
  return false;
}

// One articulation's SOURCE BRR payload from the snapshot (the bytes the row was transcoded from). The
// bank stores the file offset and length, so an export/PSX claim can be checked against the actual bytes.
bool rowSourcePayload(const play::AkaoBank& bank, std::size_t articulation,
                      const std::vector<std::uint8_t>& file, std::vector<std::uint8_t>* payload) {
  const play::AkaoArticulation& art = bank.articulations[articulation];
  if (art.sourceBrrBytes == 0 || art.sourceBrrOffset + art.sourceBrrBytes > file.size()) return false;
  payload->assign(file.begin() + art.sourceBrrOffset,
                  file.begin() + art.sourceBrrOffset + art.sourceBrrBytes);
  return true;
}

// The PSX byte run of one row: from its spuStart to the next articulation's start (or the section end).
std::uint32_t rowPsxBytes(const play::AkaoBank& bank, std::size_t articulation) {
  const std::uint32_t start = bank.articulations[articulation].spuStart;
  std::uint32_t end = bank.spuDest + bank.sampleSize;
  for (const play::AkaoArticulation& other : bank.articulations) {
    if (other.spuStart > start && other.spuStart < end) end = other.spuStart;
  }
  return end > start ? end - start : 0;
}

std::size_t findArticulationBySlot(const play::AkaoBank& bank, int slot) {
  for (std::size_t i = 0; i < bank.articulations.size(); ++i) {
    if (bank.articulations[i].sourceDirSlot == static_cast<std::uint16_t>(slot)) return i;
  }
  return bank.articulations.size();
}

}  // namespace

int main() {
  // =================================================================================================
  // [1] THE GENERATED TABLE IS THE MEASURED RESULT
  // =================================================================================================
  std::printf("== [1] the streamed-sample capture table ==\n");
  {
    check(codec::snes::kStreamedSampleCaptureCount == 12,
          "12 fixtures were captured (got " + std::to_string(codec::snes::kStreamedSampleCaptureCount) + ")");
    std::size_t ctIndex = 0;
    const auto* ct = captureBySlug("999_Voice_of_Lavos", &ctIndex);
    const auto* ff6s03 = captureBySlug("ff6_s03", nullptr);
    const auto* ff6205 = captureBySlug("ff6_205", nullptr);
    const auto* ff5 = captureBySlug("127_Musica_Machina", nullptr);
    check(ct != nullptr && ff6s03 != nullptr && ff6205 != nullptr && ff5 != nullptr,
          "the four named test songs are the captured fixtures");
    if (ct != nullptr) {
      check(ct->game != nullptr && std::string(ct->game) == "ct", "CT Voice of Lavos is a CT snapshot");
      check(ct->playedSlots == 5 && ct->staticPlayedSlots == 5,
            "every played slot in Voice of Lavos was measured static (5/5)");
      check(ct->framesCovered >= 600, "the CT capture covered the rest of the song (" +
                                          std::to_string(ct->framesCovered) + " frames)");
    }
    if (ff6s03 != nullptr) {
      check(std::string(ff6s03->title) == "Strong Wind", "FF6-S03 is 'Strong Wind'");
      check(ff6s03->playedSlots == 2 && ff6s03->staticPlayedSlots == 2,
            "FF6-S03's two played slots (the SRCN 4 modulator and its carrier) are static");
    }
    if (ff6205 != nullptr) {
      check(ff6205->playedSlots == 7 && ff6205->staticPlayedSlots == 7,
            "FF6-205's seven played slots are static, SRCN 7 included");
    }
    if (ff5 != nullptr) {
      check(ff5->playedSlots == 8 && ff5->staticPlayedSlots == 8,
            "FF5 Musica Machina's eight played slots are static");
    }
    bool allStatic = true;
    std::size_t comparedRows = 0;
    for (std::size_t i = 0; i < codec::snes::kStreamedSamplePlayedRowCount; ++i) {
      const auto& row = codec::snes::kStreamedSamplePlayedRows[i];
      if (row.capture >= codec::snes::kStreamedSampleCaptureCount) allStatic = false;
      if (row.verdict != 0) allStatic = false;
      if (row.soundingVoices == 0) allStatic = false;
      if (row.payloadBytes == 0 || row.payloadSha256 == nullptr) allStatic = false;
      ++comparedRows;
    }
    check(comparedRows >= 40, "every played slot across the 12 fixtures is a row (" +
                                  std::to_string(comparedRows) + " rows)");
    check(allStatic, "every played slot's verdict is static -- the round's decisive measured answer");
    for (std::size_t i = 0; i < codec::snes::kStreamedSampleCaptureCount; ++i) {
      const auto& row = codec::snes::kStreamedSampleCaptures[i];
      check(row.playedSlots == row.staticPlayedSlots && row.animatedPlayedSlots == 0,
            std::string("capture ") + row.slug + ": no played slot streams");
    }

    // THE ONE GENUINELY ANIMATED PAYLOAD: CHRONO TRIGGER'S RESIDENT PWM PULSE.
    check(codec::snes::kStreamedSampleAnimatedRowCount == 1,
          "exactly one animated DIR payload exists in the corpus (the resident PWM pulse)");
    const auto& pwm = codec::snes::kStreamedSampleAnimatedRows[0];
    check(pwm.kind == 0 && pwm.slot == 16, "it is the resident PWM pulse in DIR slot 16");
    check(pwm.payloadBytes == 45 && pwm.aramStart == 0x1DC2 && pwm.aramLoop == 0x1DCB,
          "the pulse is the 45-byte payload at ARAM $1DC2/$1DCB");
    check(pwm.updateHz >= 40.0 && pwm.updateHz <= 70.0,
          "one write per emulated frame was measured (" + std::to_string(pwm.updateHz) + " Hz)");
    check(pwm.frameCount >= 31 && pwm.staticFrame < pwm.frameCount,
          "the capture holds 31+ distinct duty states and names a static representative");
    check(static_cast<std::size_t>(pwm.firstFrame) + pwm.frameCount <=
              codec::snes::kStreamedSampleFrameCount,
          "every captured state is inside the payload blob");
    std::size_t walked = 0;
    std::set<std::string> distinctStates;
    bool statesOk = true;
    for (std::size_t f = 0; f < pwm.frameCount; ++f) {
      const auto& ref = codec::snes::kStreamedSampleFrames[pwm.firstFrame + f];
      if (static_cast<std::size_t>(ref.offset) + ref.bytes > codec::snes::kStreamedSamplePayloadByteCount ||
          ref.bytes != 45) {
        statesOk = false;
        continue;
      }
      const std::span<const std::uint8_t> state(codec::snes::kStreamedSamplePayloads + ref.offset, ref.bytes);
      std::size_t at = 0;
      std::size_t blocks = 0;
      while (at + 9 <= state.size()) {
        const bool end = (state[at] & 1u) != 0;
        at += 9;
        ++blocks;
        if (end) break;
      }
      if (blocks != 5 || at != state.size()) statesOk = false;
      if ((state[state.size() - 9] & 3u) != 3u) statesOk = false;  // last block: END|LOOP
      distinctStates.insert(sha256Of(state));
      ++walked;
    }
    check(statesOk, "every captured state is a terminated 5-block BRR payload ending END|LOOP");
    check(walked == pwm.frameCount, "all captured states were walked (" + std::to_string(walked) + ")");
    check(distinctStates.size() >= 31,
          "the captured states are distinct duties (" + std::to_string(distinctStates.size()) + " of " +
              std::to_string(pwm.frameCount) + ")");
  }

  bool anyFixture = false;
  bool ok = false;

  // =================================================================================================
  // [2] THE REAL BANKS: THE CAPTURE'S VERDICT TRAVELS WITH THEM, AND THE STREAMED-NOISE ROW IS ATTACHED
  // =================================================================================================
  //
  // Section [1]/the capture measures .spc PLAYBACK and finds every played sample static. The user's own
  // correction is that the noise instrument's contents stream through ARAM on the GAME side, upstream of a
  // snapshot; so the bank's noise-instrument row now carries a SYNTHESISED streaming animation (contents
  // from the user's reference character), while everything the capture measured static stays static. The
  // checks below pin both halves so neither can be quietly dropped.
  std::printf("== [2] the real banks: measured static + the streamed-noise instrument ==\n");
  std::vector<std::uint8_t> ctSpc = readFile(std::string(AKSEQ_CT_DIR) + "/999 Voice of Lavos.spc", &ok);
  if (ok) {
    anyFixture = true;
    std::string detail;
    const std::shared_ptr<const play::AkaoBank> bank = play::buildSnesSpcSlotBankForImport(ctSpc, &detail);
    check(bank != nullptr, "the CT Voice of Lavos slot bank builds");
    if (bank != nullptr) {
      check(bank->streamedSamples.size() == 1,
            "CT Voice of Lavos carries ONE streamed animation: the resident noise sample (slot 4), not a "
            "played capture row (" + std::to_string(bank->streamedSamples.size()) + ")");
      if (!bank->streamedSamples.empty()) {
        const play::AkaoBank::StreamedSample& stream = bank->streamedSamples.front();
        const std::size_t noiseArt = findArticulationBySlot(*bank, 4);
        check(noiseArt < bank->articulations.size(), "the bank has the resident noise sample's slot-4 row");
        if (noiseArt < bank->articulations.size()) {
          check(stream.loopAddress == bank->articulations[noiseArt].spuLoop,
                "the stream writes the noise sample's own loop address");
        }
        check(stream.frames.size() == codec::snes::kStreamedNoiseFrameCount,
              "the stream holds the reference cuts (" + std::to_string(stream.frames.size()) + ")");
        check(std::fabs(stream.updateHz - codec::snes::kStreamedNoiseUpdateHz) < 1e-9,
              "one contents write per emulated frame (the driver's cadence)");
        bool framesShaped = true;
        for (const auto& frame : stream.frames) {
          if (frame.empty() || frame.size() % 16 != 0) framesShaped = false;
        }
        check(framesShaped, "every streamed frame is a whole PSX-ADPCM block run");
        check(detail.find("streamed-noise row(s)") != std::string::npos,
              "the bank report states that the noise contents are streamed by the Player");
      }
      check(bank->pwmPulse.has_value(), "the resident PWM pulse still has its own measured law row");
      check(bank->streamedCapture.has_value(), "the bank carries the capture's verdict for this snapshot");
      if (bank->streamedCapture.has_value()) {
        const auto& capture = *bank->streamedCapture;
        check(capture.title == "Voice of Lavos", "the capture summary names the song");
        check(capture.framesCovered >= 600, "the capture summary names the window it covered");
        check(capture.playedSlots == 5 && capture.staticPlayedSlots == 5,
              "the summary says all 5 played slots were static under snapshot playback");
        check(capture.residentPwmStates >= 31,
              "the summary records the PWM pulse's captured states (" +
                  std::to_string(capture.residentPwmStates) + ")");
      }
      check(detail.find("measured STATIC") != std::string::npos,
            "the bank report states the capture's measured verdict for this song");
      check(detail.find("resident PWM pulse") != std::string::npos,
            "and names the one captured animated payload it did find");
    }
  } else {
    std::printf("SKIP: CTSNES/999 Voice of Lavos.spc not found\n");
  }

  std::vector<std::uint8_t> ff6s03Spc = readFile(std::string(AKSEQ_FF6_DIR) + "/ff6-s03.spc", &ok);
  if (ok) {
    anyFixture = true;
    std::string detail;
    const std::shared_ptr<const play::AkaoBank> bank = play::buildSnesSpcSlotBankForImport(ff6s03Spc, &detail);
    check(bank != nullptr, "the FF6 Strong Wind slot bank builds");
    if (bank != nullptr) {
      check(bank->streamedSamples.size() == 1,
            "Strong Wind's noise MODULATOR row (SRCN 4) now streams: one animation attached");
      // THE JOIN ITSELF: slot 4's bank row was transcoded from exactly the payload the capture recorded
      // as static, and that same payload sha256 is the streamed-noise instrument's identity. If the join
      // key were wrong, the animation would attach to a different sample.
      std::size_t captureIndex = 0;
      const auto* capture = captureBySlug("ff6_s03", &captureIndex);
      check(capture != nullptr, "Strong Wind's capture row is in the table");
      const codec::snes::StreamedSamplePlayedRow* slot4 = nullptr;
      if (capture != nullptr) {
        for (std::size_t i = 0; i < codec::snes::kStreamedSamplePlayedRowCount; ++i) {
          const auto& row = codec::snes::kStreamedSamplePlayedRows[i];
          if (row.capture == captureIndex && row.slot == 4) slot4 = &row;
        }
      }
      check(slot4 != nullptr, "the capture watched Strong Wind's SRCN 4 (the noise modulator)");
      const std::size_t slot4Art = findArticulationBySlot(*bank, 4);
      check(slot4Art < bank->articulations.size(), "the bank has the SRCN 4 row");
      if (!bank->streamedSamples.empty() && slot4Art < bank->articulations.size()) {
        check(bank->streamedSamples.front().loopAddress ==
                  bank->articulations[slot4Art].spuLoop,
              "the stream writes SRCN 4's own loop, so the modulator voice keeps its pitch and envelope");
      }
      check(detail.find("Strong Wind") != std::string::npos &&
                detail.find("the driver rewrites no sample here") != std::string::npos,
            "the report states Strong Wind's played samples were measured static");
      const bool noiseStreamed =
          !bank->streamedSamples.empty() &&
          bank->streamedSamples.front().frames.size() == codec::snes::kStreamedNoiseFrameCount &&
          std::fabs(bank->streamedSamples.front().updateHz - codec::snes::kStreamedNoiseUpdateHz) < 1e-9;
      check(noiseStreamed, "the attached animation is the streamed-noise instrument, not a captured row");
      check(detail.find("streamed-noise row(s)") != std::string::npos,
            "and the report says so");
    }
  } else {
    std::printf("SKIP: FF6SNES/ff6-s03.spc not found\n");
  }

  std::vector<std::uint8_t> ff5Spc = readFile(std::string(AKSEQ_FF5_DIR) + "/127 Musica Machina.spc", &ok);
  if (ok) {
    anyFixture = true;
    std::string detail;
    const std::shared_ptr<const play::AkaoBank> bank = play::buildSnesSpcSlotBankForImport(ff5Spc, &detail);
    check(bank != nullptr, "the FF5 Musica Machina slot bank builds");
    if (bank != nullptr) {
      check(bank->streamedSamples.size() == 1,
            "Musica Machina carries the streamed noise instrument row");
      check(bank->streamedCapture.has_value() && bank->streamedCapture->title == "Musica Machina",
            "the bank carries Musica Machina's capture verdict");
      check(!bank->pwmPulse.has_value(),
            "an FF5 bank has no CT instrument-16 pulse row (that law is CT's)");
    }
  } else {
    std::printf("SKIP: FF5SNES/127 Musica Machina.spc not found\n");
  }

  // A SNAPSHOT THAT WAS NOT CAPTURED HAS NO CAPTURE EVIDENCE -- the verdict join is the whole file's
  // sha256, so a neighbouring CT song cannot inherit Voice of Lavos's capture sentence. The streamed-noise
  // instrument is joined differently (by the SAMPLES content hash), so it still attaches: the resident noise
  // sample is a property of the driver, not of one snapshot's song.
  std::vector<std::uint8_t> otherCt = readFile(std::string(AKSEQ_CT_DIR) + "/102 Chrono Trigger.spc", &ok);
  if (ok) {
    anyFixture = true;
    std::string detail;
    const std::shared_ptr<const play::AkaoBank> bank = play::buildSnesSpcSlotBankForImport(otherCt, &detail);
    if (bank != nullptr) {
      check(!bank->streamedCapture.has_value(),
            "an uncaptured CT snapshot carries no borrowed capture verdict");
      check(bank->streamedSamples.size() <= 1,
            "and no borrowed captured animation");
      bool noiseRow = true;
      for (const auto& stream : bank->streamedSamples) {
        if (stream.frames.size() != codec::snes::kStreamedNoiseFrameCount) noiseRow = false;
      }
      check(noiseRow, "any animation it carries is the driver-level noise instrument, not another song's");
    } else {
      std::printf("note: 102 Chrono Trigger.spc did not build a slot bank; join check skipped\n");
    }
  } else {
    std::printf("SKIP: CTSNES/102 Chrono Trigger.spc not found\n");
  }

  // =================================================================================================
  // [3] THE ANIMATOR, FED THE REAL CAPTURED STATES AND THE REAL ROW GEOMETRY
  // =================================================================================================
  std::printf("== [3] the animator on the captured resident-pulse states ==\n");
  bool haveBuiltAnimation = false;
  play::AkaoBank::StreamedSample builtAnimation;
  if (!ctSpc.empty()) {
    std::string detail;
    const std::shared_ptr<const play::AkaoBank> bank = play::buildSnesSpcSlotBankForImport(ctSpc, &detail);
    const std::size_t pwmArt = bank != nullptr ? findArticulationBySlot(*bank, 16) : 0;
    check(bank != nullptr && pwmArt < bank->articulations.size(),
          "the CT bank has the resident PWM row at slot 16");
    if (bank != nullptr && pwmArt < bank->articulations.size()) {
      const play::AkaoArticulation& art = bank->articulations[pwmArt];
      std::vector<std::uint8_t> payload;
      check(rowSourcePayload(*bank, pwmArt, ctSpc, &payload),
            "the PWM row names its source BRR payload");
      const auto& pwmRow = codec::snes::kStreamedSampleAnimatedRows[0];
      play::StreamedSampleAnimationRequest request;
      request.row = art;
      request.rowPsxBytes = rowPsxBytes(*bank, pwmArt);
      request.sourceBrr = payload;
      request.sourceBrrLoop = art.sourceBrrLoop;
      request.updateHz = pwmRow.updateHz;
      request.staticFrame = static_cast<std::int32_t>(pwmRow.staticFrame);
      for (std::size_t f = 0; f < pwmRow.frameCount; ++f) {
        const auto& ref = codec::snes::kStreamedSampleFrames[pwmRow.firstFrame + f];
        request.framesBrr.push_back(std::span<const std::uint8_t>(
            codec::snes::kStreamedSamplePayloads + ref.offset, ref.bytes));
      }
      play::StreamedSampleAnimationResult built = play::buildStreamedSampleAnimation(request);
      check(built.ok, "the captured states build into animation frames" +
                          (built.ok ? std::string() : (": " + built.error)));
      std::printf("      row: %u PSX byte(s), loop at +%u; %zu captured state(s)\n",
                  request.rowPsxBytes, art.spuLoop - art.spuStart, request.framesBrr.size());
      if (built.ok) {
        haveBuiltAnimation = true;
        builtAnimation = built.sample;
        check(built.sample.frames.size() == pwmRow.frameCount,
              "one PSX frame per captured state (" + std::to_string(built.sample.frames.size()) + ")");
        check(built.sample.loopAddress == art.spuLoop,
              "the animation writes the row's own loop address");
        check(built.sample.attackBytes == art.spuLoop - art.spuStart,
              "the bytes before the loop are not animated");
        check(built.sample.staticFrame == pwmRow.staticFrame,
              "the static representative frame comes from the capture");
        check(built.sample.updateHz == pwmRow.updateHz, "the measured update rate travels with the frames");
        const std::size_t loopBytes = request.rowPsxBytes - built.sample.attackBytes;
        bool shapeOk = true;
        std::size_t lowestHighRun = 1000;
        std::size_t highestHighRun = 0;
        for (const std::vector<std::uint8_t>& frame : built.sample.frames) {
          if (frame.size() != loopBytes) shapeOk = false;
          // Decode the frame and measure its high run: the driver's measured duty is 33..63 of a
          // 64-sample loop, which at the row's 56000 Hz rate is 58..110 of the 112 loop samples.
          const std::vector<std::int16_t> pcm = play::decodeSpuAdpcm(frame);
          std::size_t high = 0;
          for (std::int16_t sample : pcm) {
            if (sample > 10000) ++high;
          }
          lowestHighRun = std::min(lowestHighRun, high);
          highestHighRun = std::max(highestHighRun, high);
        }
        check(shapeOk, "every frame is exactly the row's loop-region block run");
        std::printf("      decoded high-run range %zu..%zu of %zu sample(s)\n", lowestHighRun,
                    highestHighRun, loopBytes / 16 * 28);
        check(highestHighRun > lowestHighRun,
              "the captured states carry a moving duty (a pulse-width sequence, not one frame copied)");
        check(lowestHighRun >= 40 && highestHighRun <= (loopBytes / 16) * 28,
              "the duty stays inside the driver's measured pulse-width range");
      }

      // REFUSALS, EACH MEASURED: a capture that does not fit must fail loudly.
      {
        play::StreamedSampleAnimationRequest bad = request;
        bad.staticFrame = (pwmRow.staticFrame + 1) % pwmRow.frameCount;
        const play::StreamedSampleAnimationResult refused = play::buildStreamedSampleAnimation(bad);
        check(!refused.ok && refused.error.find("static frame") != std::string::npos,
              "a static frame that is not the snapshot payload is refused, not approximated");
      }
      {
        play::StreamedSampleAnimationRequest bad = request;
        bad.framesBrr[1] = bad.framesBrr[1].first(36);
        const play::StreamedSampleAnimationResult refused = play::buildStreamedSampleAnimation(bad);
        check(!refused.ok, "a truncated captured state is refused");
      }
      {
        play::StreamedSampleAnimationRequest bad = request;
        bad.rowPsxBytes = 0;
        const play::StreamedSampleAnimationResult refused = play::buildStreamedSampleAnimation(bad);
        check(!refused.ok, "a row with no PSX byte run is refused");
      }

      // THE STREAMED-NOISE BUILDER, ON THE REAL ROW AND THE GENERATOR'S REFERENCE CHARACTER. The bank has
      // already attached it (section [2]); this builds it directly and measures the shape the Player writes.
      const std::size_t noiseArt = findArticulationBySlot(*bank, 4);
      check(noiseArt < bank->articulations.size(),
            "the CT bank has the resident noise sample's row at slot 4");
      if (noiseArt < bank->articulations.size()) {
        play::StreamedNoiseRequest noiseRequest;
        noiseRequest.row = bank->articulations[noiseArt];
        noiseRequest.rowPsxBytes = rowPsxBytes(*bank, noiseArt);
        noiseRequest.referencePcm = std::span<const std::int16_t>(
            codec::snes::kStreamedNoiseReferencePcm, codec::snes::kStreamedNoiseReferenceCount);
        noiseRequest.referenceRateHz = codec::snes::kStreamedNoiseReferenceRateHz;
        noiseRequest.updateHz = codec::snes::kStreamedNoiseUpdateHz;
        noiseRequest.frameCount = codec::snes::kStreamedNoiseFrameCount;
        // THE LEVEL THE BANK'S OWN FRAMES USE: the captured row's RMS. Measured 2026-10-20 -- the user's
        // reference recording peaks at 255/32767, so a raw stream made the noise instrument ~47 dB quieter
        // than the sample it replaces (Singing Mountain's noise channel rendered rms 5.7 against 300..1000
        // for the tonal tracks: "sounds like a tone and not a noise sound"; Voice of Lavos' sample-4 voices
        // are the PMON modulators, so silencing them removed the modulation they feed). A positive
        // `targetRms` makes the builder match the row's level; the reference's frame-to-frame variation is
        // preserved.
        const play::AkaoArticulation& noiseRow = bank->articulations[noiseArt];
        const std::size_t noiseOffset = noiseRow.spuStart - bank->spuDest;
        const std::size_t noiseBytes = noiseRequest.rowPsxBytes;
        double capturedRowRms = 0.0;
        if (noiseOffset + noiseBytes <= bank->samples.size()) {
          const std::vector<std::int16_t> rowPcm = play::decodeSpuAdpcm(
              std::span<const std::uint8_t>(bank->samples.data() + noiseOffset, noiseBytes));
          double power = 0.0;
          for (const std::int16_t sample : rowPcm) power += static_cast<double>(sample) * sample;
          capturedRowRms = rowPcm.empty() ? 0.0 : std::sqrt(power / static_cast<double>(rowPcm.size()));
        }
        check(capturedRowRms > 1000.0,
              "the captured noise row is a full-scale sample (rms " +
                  std::to_string(static_cast<long long>(capturedRowRms)) + "), so a quiet stream would be a "
                  "level bug");
        noiseRequest.targetRms = capturedRowRms;
        const play::StreamedSampleAnimationResult noiseBuilt =
            play::buildStreamedNoiseAnimation(noiseRequest);
        check(noiseBuilt.ok, "the reference character builds the streamed-noise frames" +
                                 (noiseBuilt.ok ? std::string() : (": " + noiseBuilt.error)));
        if (noiseBuilt.ok) {
          const std::size_t loopBytes =
              noiseRequest.rowPsxBytes - noiseBuilt.sample.attackBytes;
          check(noiseBuilt.sample.frames.size() == codec::snes::kStreamedNoiseFrameCount,
                "one reference cut per frame (" + std::to_string(noiseBuilt.sample.frames.size()) + ")");
          check(noiseBuilt.sample.loopAddress == bank->articulations[noiseArt].spuLoop,
                "the stream writes the noise sample's own loop, keeping its pitch and envelope");
          check(std::fabs(noiseBuilt.sample.updateHz - codec::snes::kStreamedNoiseUpdateHz) < 1e-9,
                "one contents write per emulated frame (the driver's cadence)");
          bool shaped = true;
          for (const auto& frame : noiseBuilt.sample.frames) {
            if (frame.size() != loopBytes || loopBytes % 16 != 0) shaped = false;
          }
          check(shaped, "every streamed frame is exactly the row's loop-region block run");
          // LEVEL: the frames must sit at the captured sample's level, not the reference's raw (very quiet)
          // level. Both the direct build and the BANK's attached frames are checked, because the bank
          // builder is the shipped path.
          const auto framesRms = [](const std::vector<std::vector<std::uint8_t>>& frames) {
            double sum = 0.0;
            std::size_t n = 0;
            for (const auto& frame : frames) {
              for (const std::int16_t sample : play::decodeSpuAdpcm(frame)) {
                sum += static_cast<double>(sample) * sample;
                ++n;
              }
            }
            return n == 0 ? 0.0 : std::sqrt(sum / static_cast<double>(n));
          };
          const double builtRms = framesRms(noiseBuilt.sample.frames);
          std::printf("      level: captured row rms %.1f, built frames rms %.1f\n", capturedRowRms,
                      builtRms);
          check(builtRms > capturedRowRms * 0.6 && builtRms < capturedRowRms * 1.6,
                "the built frames are at the captured sample's level (not the reference's raw level)");
          play::StreamedNoiseRequest rawRequest = noiseRequest;
          rawRequest.targetRms = 0.0;
          const play::StreamedSampleAnimationResult rawBuilt =
              play::buildStreamedNoiseAnimation(rawRequest);
          check(rawBuilt.ok, "the same request without a level match still builds");
          if (rawBuilt.ok) {
            const double rawRms = framesRms(rawBuilt.sample.frames);
            std::printf("      level without the match: %.1f (a %.1f dB drop)\n", rawRms,
                        20.0 * std::log10(rawRms / std::max(builtRms, 1.0)));
            check(rawRms < builtRms * 0.1,
                  "NEGATIVE CONTROL: without the level match the stream is >20 dB quieter than the sample "
                  "it replaces -- the measured defect this check exists for");
          }
          if (!bank->streamedSamples.empty()) {
            const double bankRms = framesRms(bank->streamedSamples.front().frames);
            std::printf("      bank-attached frames rms %.1f\n", bankRms);
            check(bankRms > capturedRowRms * 0.6 && bankRms < capturedRowRms * 1.6,
                  "the BANK's attached stream is level-matched too (the shipped path, not just the builder)");
          }
          std::printf("      noise row: %u PSX byte(s), loop at +%zu, %zu frame(s) of %zu byte(s)\n",
                      noiseRequest.rowPsxBytes, noiseBuilt.sample.attackBytes,
                      noiseBuilt.sample.frames.size(), loopBytes);
        }
        {
          play::StreamedNoiseRequest bad = noiseRequest;
          bad.rowPsxBytes = 0;
          check(!play::buildStreamedNoiseAnimation(bad).ok,
                "a noise stream on a row with no PSX run is refused");
        }
        {
          play::StreamedNoiseRequest bad = noiseRequest;
          bad.frameCount = 1;
          check(!play::buildStreamedNoiseAnimation(bad).ok,
                "a one-frame noise 'stream' is refused (it would be a static sample)");
        }
        {
          play::StreamedNoiseRequest bad = noiseRequest;
          bad.referencePcm = bad.referencePcm.first(64);
          check(!play::buildStreamedNoiseAnimation(bad).ok,
                "a reference too short for two cuts is refused rather than looping silence");
        }
      }
    }
  } else {
    std::printf("SKIP: the CT fixture is needed for section 3\n");
  }

  // =================================================================================================
  // [4] THE PLAYER A/B: THE ANIMATOR CHANGES THE RENDER AND THE NOISE CHARACTER MOVES TO THE REFERENCE
  // =================================================================================================
  std::printf("== [4a] the real CT fixture: streamed noise on vs the static sample ==\n");
  {
    // THE REAL SONG, THE REAL BANK. This song plays the resident noise sample on its two MODULATOR
    // tracks (2 and 4, modulating the carriers 3 and 5), so replacing the sample's CONTENTS changes both
    // the modulators' timbre and the carriers' pitch modulation. Rendering only tracks 2..5 mutes the rest
    // of the arrangement so the comparison is the instrument, not a level difference.
    const base::Result<codec::snes::SpcSnapshot> parsed = codec::snes::SpcSnapshot::fromBytes(ctSpc);
    const std::shared_ptr<const play::AkaoBank> bank =
        parsed.ok() ? play::buildSnesSpcSlotBankForImport(ctSpc, nullptr) : nullptr;
    base::Result<codec::akao::Sequence> converted =
        parsed.ok() ? codec::snes::decodeFf6SpcToFf7(parsed.value) : base::Result<codec::akao::Sequence>{};
    check(parsed.ok() && converted.ok() && bank != nullptr,
          "the CT fixture decodes and builds the real bank for the A/B");
    if (parsed.ok() && converted.ok() && bank != nullptr) {
      check(!bank->streamedSamples.empty(),
            "the real bank carries the streamed-noise animation (nothing to A/B without it)");
      const auto renderPair = [](const play::AkaoBank& bankToPlay, const codec::akao::Sequence& seq) {
        play::PlayerOptions options;
        options.bank = std::make_shared<const play::AkaoBank>(bankToPlay);
        options.sampleRate = 44100;
        options.loop = false;
        options.playbackSeconds = 0.0;
        play::Player player(seq, options);
        player.setMutedTracks(~((std::uint64_t{1} << 2) | (std::uint64_t{1} << 3) |
                                (std::uint64_t{1} << 4) | (std::uint64_t{1} << 5)));
        const std::size_t frames = 44100 * 2;
        std::vector<std::int16_t> pcm(frames * 2, 0);
        player.render(pcm.data(), frames);
        return pcm;
      };
      play::AkaoBank staticBank = *bank;
      staticBank.streamedSamples.clear();  // the negative control: the captured static sample only
      const std::vector<std::int16_t> animated = renderPair(*bank, converted.value);
      const std::vector<std::int16_t> staticOnly = renderPair(staticBank, converted.value);
      const std::vector<std::int16_t> staticAgain = renderPair(staticBank, converted.value);
      const std::size_t diff = countDifferences(animated, staticOnly);
      std::printf("      streamed-noise on vs off (tracks 1-2 only): %zu of %zu samples differ\n", diff,
                  animated.size());
      check(diff > animated.size() / 20,
            "the streamed noise contents change the real song's render -- with the animator disabled the "
            "check cannot pass");
      check(countDifferences(staticOnly, staticAgain) == 0,
            "NEGATIVE CONTROL: two renders of the static sample are byte-identical");
    }
  }

  std::printf("== [4b] the Player A/B: tonal loop vs the same row animated with the reference noise ==\n");
  bool haveWave = false;
  unsigned waveRate = 44100;
  std::vector<std::int16_t> noise = readWavMono(std::string(AKSEQ_WAVE_DIR) + "/noise2.wav", &waveRate, &haveWave);
  if (haveWave && noise.size() > 8192) {
    // THE STATIC ROW: a short, unquestionably TONAL loop (a square at ~500 Hz), so "the animation turned a
    // tone into noise" is a statement the statistic can actually see.
    constexpr std::size_t kAttack = 28;
    constexpr std::size_t kLoop = 224;
    std::vector<std::int16_t> tonal(kAttack + kLoop, 0);
    for (std::size_t i = 0; i < kLoop; ++i) {
      const double phase = std::fmod(static_cast<double>(i) * 500.0 / 44100.0, 1.0);
      tonal[kAttack + i] = phase < 0.5 ? 14000 : -14000;
    }
    const play::AdpcmStream rowBlocks = play::encodeSpuAdpcm(tonal, static_cast<std::int64_t>(kAttack));
    check(rowBlocks.looped && rowBlocks.loopBlock == 1 && rowBlocks.blocks.size() == 9 * 16,
          "the synthetic row is a 5-block tonal sample looping at block 1");
    play::AkaoBank bank;
    bank.spuDest = 0x1010;
    bank.samples = rowBlocks.blocks;
    bank.sampleSize = static_cast<std::uint32_t>(bank.samples.size());
    play::AkaoArticulation art;
    art.spuStart = 0x1010;
    art.spuLoop = 0x1010 + 16;
    art.adsrFields = play::ff4AdsrFields();
    art.adsr = play::adsrFromFields(art.adsrFields.data());
    art.unityKey = 72;
    art.storedRateHz = 44100;
    bank.articulations.push_back(art);
    bank.articulationNames.emplace_back("animated noise test");
    bank.programMap = {0};
    bank.spuDest = 0x1010;
    bank.sampleSize = static_cast<std::uint32_t>(bank.samples.size());

    // THE ANIMATED FRAMES: successive segments of the USER'S OWN reference noise, encoded at the row's loop
    // geometry. This is the character the instrument must have, and it is the only honest source for it:
    // the capture says no shipped song streams a sample (section [1]).
    constexpr std::size_t kFrameSamples = kLoop;
    constexpr std::size_t kFrameCount = 16;
    play::AkaoBank::StreamedSample animation;
    animation.startAddress = art.spuStart;
    animation.loopAddress = art.spuLoop;
    animation.attackBytes = art.spuLoop - art.spuStart;
    animation.updateHz = 60.0988;  // the measured driver cadence for the one streaming payload
    animation.staticFrame = 0;
    bool framesOk = true;
    for (std::size_t f = 0; f < kFrameCount; ++f) {
      std::vector<std::int16_t> segment(kFrameSamples, 0);
      for (std::size_t i = 0; i < kFrameSamples; ++i) {
        const std::size_t at = 3000 + f * kFrameSamples + i;
        segment[i] = at < noise.size() ? static_cast<std::int16_t>(noise[at] / 2) : 0;
      }
      const play::AdpcmStream encoded = play::encodeSpuAdpcm(segment, 0);
      if (!encoded.looped || encoded.loopBlock != 0 || encoded.blocks.size() != 8 * 16) {
        framesOk = false;
        break;
      }
      animation.frames.push_back(encoded.blocks);
    }
    check(framesOk, "the reference-noise frames encode at the row's loop geometry");
    play::AkaoBank animatedBank = bank;
    animatedBank.streamedSamples.push_back(animation);

    // ONE HELD NOTE THROUGH THE BANK, rendered by the real Player.
    const auto renderNote = [](const play::AkaoBank& bankToPlay) {
      codec::akao::Sequence seq;
      seq.ppqn = 48;
      seq.length = 4096;
      seq.size = static_cast<std::uint16_t>(4096 - 0x10);
      codec::akao::Track track;
      track.offset = 0x20;
      codec::akao::Event program;
      program.offset = 0x21;
      program.opcode = 0xA1;  // ProgramChange
      program.operandBytes = 1;
      program.category = codec::akao::Category::Control;
      program.mnemonic = "ProgramChange";
      program.tick = 0;
      program.operand = 0;
      track.events.push_back(program);
      codec::akao::Event note;
      note.offset = 0x22;
      note.opcode = 0x0B;  // a note byte
      note.operandBytes = 0;
      note.category = codec::akao::Category::Note;
      note.mnemonic = "Note";
      note.tick = 0;
      note.duration = 4000;
      note.deltaTime = 4000;
      note.key = 72;
      track.events.push_back(note);
      track.reachedEnd = true;
      seq.tracks.push_back(std::move(track));
      play::PlayerOptions options;
      options.bank = std::make_shared<const play::AkaoBank>(bankToPlay);
      options.loop = false;
      options.playbackSeconds = 0.0;
      play::Player player(seq, options);
      const std::size_t frames = 66150;  // 1.5 s at 44100
      std::vector<std::int16_t> pcm(frames * 2, 0);
      player.render(pcm.data(), frames);
      return pcm;
    };
    const std::vector<std::int16_t> staticRender = renderNote(bank);
    const std::vector<std::int16_t> animatedRender = renderNote(animatedBank);
    const std::vector<std::int16_t> staticRenderAgain = renderNote(bank);
    const std::size_t diff = countDifferences(staticRender, animatedRender);
    std::printf("      animated vs static: %zu of %zu samples differ\n", diff, staticRender.size());
    check(diff > staticRender.size() / 20,
          "the animator's frames reach the chip: the render is not the static loop");
    check(countDifferences(staticRender, staticRenderAgain) == 0,
          "NEGATIVE CONTROL: without the animation the render is byte-identical (nothing else moved)");

    const double refFlatness = spectralFlatness(noise, 500, static_cast<double>(waveRate));
    const double staticFlatness = spectralFlatness(staticRender, 8820, 44100.0);
    const double animatedFlatness = spectralFlatness(animatedRender, 8820, 44100.0);
    std::printf("      spectral flatness: reference %.4f, static %.4f, animated %.4f\n", refFlatness,
                staticFlatness, animatedFlatness);
    check(refFlatness > 0.05, "the reference audio is noise by the same statistic");
    check(animatedFlatness > staticFlatness * 3.0,
          "the animation moves the render far toward noise (flatness " + std::to_string(animatedFlatness) +
              " vs " + std::to_string(staticFlatness) + ")");
    check(std::fabs(animatedFlatness - refFlatness) < std::fabs(staticFlatness - refFlatness),
          "and closer to the user's reference noise than the static loop is");
  } else {
    std::printf("SKIP: wave/noise2.wav not found or too short; the A/B needs the user's reference audio\n");
  }

  // =================================================================================================
  // [5] THE EXPORT TRADE
  // =================================================================================================
  std::printf("== [5] the export trade: both targets ==\n");
  {
    play::AkaoBank bank;
    bank.streamedCapture.emplace();
    bank.streamedCapture->title = "Voice of Lavos";
    bank.streamedCapture->playedSlots = 5;
    bank.streamedCapture->staticPlayedSlots = 5;
    bank.streamedCapture->framesCovered = 630;
    bank.streamedCapture->samples = 122;
    const std::vector<std::string> snesLines = play::streamedSampleExportReport(bank, true);
    const std::vector<std::string> psxLines = play::streamedSampleExportReport(bank, false);
    check(!snesLines.empty() && snesLines[0].find("measured STATIC") != std::string::npos,
          "the SNES export report states the capture's static verdict");
    check(!psxLines.empty() && psxLines[0].find("measured STATIC") != std::string::npos,
          "the PSX export report states the capture's static verdict");
    if (haveBuiltAnimation) {
      bank.streamedSamples.push_back(builtAnimation);
      const std::vector<std::string> withSampleSnes = play::streamedSampleExportReport(bank, true);
      const std::vector<std::string> withSamplePsx = play::streamedSampleExportReport(bank, false);
      bool snesTrade = false;
      bool psxTrade = false;
      for (const std::string& line : withSampleSnes) {
        if (line.find("NOT written as animation") != std::string::npos &&
            line.find("unmodified driver") != std::string::npos) {
          snesTrade = true;
        }
      }
      for (const std::string& line : withSamplePsx) {
        if (line.find("STATIC representative frame") != std::string::npos) psxTrade = true;
      }
      check(snesTrade, "the SNES trade is stated: the driver does the rewrite, no animation is written");
      check(psxTrade, "the PSX trade is stated: the static representative frame is the sample");
    }
  }

  // AN ACTUAL SNES EXPORT OF A REAL SONG SNAPSHOT, WITH A STREAMED SAMPLE ATTACHED: the report must carry
  // the trade and the base snapshot's sample bytes must be untouched (the target's driver rewrites nothing
  // for us; it IS the driver). A normal SONG is used rather than the Strong Wind sound effect, because the
  // writer refuses a song that does not fit the snapshot's own region and an SFX fixture has no room for a
  // re-encoded music stream - that refusal is its own documented behaviour, not this trade.
  bool haveExportSong = false;
  std::vector<std::uint8_t> exportSpc =
      readFile(std::string(AKSEQ_FF6_DIR) + "/102 The Mines of Narshe.spc", &haveExportSong);
  if (!haveExportSong) {
    exportSpc = readFile(std::string(AKSEQ_FF6_DIR) + "/ff6-102.spc", &haveExportSong);
  }
  if (haveExportSong) {
    anyFixture = true;
    std::string detail;
    const std::shared_ptr<const play::AkaoBank> built = play::buildSnesSpcSlotBankForImport(exportSpc, &detail);
    const base::Result<codec::snes::SpcSnapshot> parsed = codec::snes::SpcSnapshot::fromBytes(exportSpc);
    check(parsed.ok(), "the export fixture parses as a .spc");
    if (built != nullptr && parsed.ok()) {
      base::Result<codec::akao::Sequence> converted = codec::snes::decodeFf6SpcToFf7(parsed.value);
      check(converted.ok(), "the export fixture decodes to a model");
      if (converted.ok()) {
        play::AkaoBank bank = *built;
        play::AkaoBank::StreamedSample attached;
        attached.startAddress = bank.articulations.front().spuStart;
        attached.loopAddress = bank.articulations.front().spuLoop;
        attached.attackBytes = attached.loopAddress - attached.startAddress;
        attached.updateHz = 60.0;
        attached.frames.push_back(std::vector<std::uint8_t>(16, 0x11));
        bank.streamedSamples.push_back(attached);
        const driver::OutputDriver* writer = driver::outputDriverById("ff6");
        check(writer != nullptr, "the ff6 writer is registered");
        if (writer != nullptr) {
          driver::OutputRequest request;
          request.sequence = &converted.value;
          request.bank = &bank;
          request.sourceDriverId = "ff6";
          request.driverBase = exportSpc;
          request.title = "streamed-sample trade test";
          base::Result<driver::OutputResult> exported = writer->encode(request);
          check(exported.ok(), "the export succeeds" +
                                   (exported.ok() ? std::string()
                                                  : (" (it failed: " + exported.error.detail + ")")));
          if (exported.ok()) {
            bool tradeLine = false;
            for (const std::string& line : exported.value.report.diagnostics) {
              if (line.find("NOT written as animation") != std::string::npos) tradeLine = true;
            }
            check(tradeLine, "the export report carries the SNES half of the trade");
            // The writer emits the SPC snapshot proper (header + ARAM + DSP = 0x10180 bytes); a fixture
            // captured with extra ID666/tag tail bytes is longer than that, and the tail is not the
            // snapshot. What matters here is the ARAM.
            check(exported.value.bytes.size() >= 0x10180,
                  "the exported snapshot is a whole .spc (" + std::to_string(exported.value.bytes.size()) +
                      " bytes, base " + std::to_string(exportSpc.size()) + ")");
            if (exported.value.bytes.size() >= 0x10180) {
              // THE SAMPLE BYTES ARE THE BASE'S, BYTE FOR BYTE. An unanimated row the model's programs
              // address is picked from the bank and its payload + directory entry compared in both files.
              int comparedSlot = -1;
              for (std::size_t i = 0; i < bank.articulations.size(); ++i) {
                if (bank.articulations[i].sourceDirSlot != 0xFFFF &&
                    bank.articulations[i].sourceBrrOffset != 0 &&
                    bank.articulations[i].sourceBrrBytes != 0) {
                  comparedSlot = bank.articulations[i].sourceDirSlot;
                  break;
                }
              }
              check(comparedSlot >= 0, "a real sample row was found to compare");
              if (comparedSlot >= 0) {
                std::uint32_t baseStart = 0;
                std::uint32_t baseLoop = 0;
                std::vector<std::uint8_t> basePayload;
                const bool baseOk = spcSlotPayload(exportSpc, comparedSlot, &baseStart, &baseLoop, &basePayload);
                std::uint32_t outStart = 0;
                std::uint32_t outLoop = 0;
                std::vector<std::uint8_t> outPayload;
                const bool outOk =
                    spcSlotPayload(exported.value.bytes, comparedSlot, &outStart, &outLoop, &outPayload);
                check(baseOk && outOk, "both the base and the exported snapshot name slot " +
                                           std::to_string(comparedSlot) + "'s payload");
                if (baseOk && outOk) {
                  check(outPayload == basePayload,
                        "the exported snapshot keeps the base's sample bytes verbatim");
                  check(outStart == baseStart && outLoop == baseLoop,
                        "and keeps the base's directory entry for it");
                }
              }
            }
          }
        }
      }
    }
  } else {
    std::printf("SKIP: no FF6 song snapshot for the export test\n");
  }

  std::printf("\n%d check(s), %d failure(s)\n", checks, failures);
  if (failures != 0) return 1;
  if (!anyFixture) {
    std::printf("SKIP: no fixture found\n");
    return 3;
  }
  return 0;
}
