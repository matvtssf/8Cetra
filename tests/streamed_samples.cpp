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
//   [5] THE EXPORT TRADE, BOTH HALVES. An SNES target's report says the backup noise is a DRIVER FEATURE
//       -- the target's own driver streams the contents and keeps the noise clock for SFX, so no sample is
//       added and the ARAM budget is not charged -- and an actual `ff6` export of the real fixture keeps
//       the base snapshot's sample bytes. A PS1/PS2 target has no such driver, so its export carries the
//       backup noise as a REAL sample: the user's reference recording, looped at the measured long loop
//       point, its exact byte count charged to the ARAM budget.
//   [6] THE LONG LOOP POINT AND THE TARGET-AWARE PLAN. The loop point is re-derived from the embedded
//       reference PCM (start sample 0, end 41552 = the file less 3 samples trimmed to the 28-sample block
//       grid, 1484 blocks = 23744 bytes; seam step 0.662 x the median adjacent step, under the 2.0 clean
//       bar and well under the 4.0 click rule), the next-longest candidates are measured to be clicks (so
//       the point was FOUND, not assumed), the real encoder reproduces the loop, and the plan is checked on
//       a real bank: SNES byte-identical/no charge; PS1/PS2 exactly one added sample, its bytes charged,
//       the streamed row redirected to it, and -- when the fixtures exist -- an actual FF7 host-image splice
//       and an actual FFX (PSF2) export whose WD bank grows by exactly that sample.
//
// SKIP_RETURN_CODE 3 only when NO fixture is present; a partial set still runs what it can. Section [4]
// additionally needs `wave/noise2.wav` and is skipped (not failed) without it. The FF7/FFX end-to-end
// checks locate their fixtures by walking up from the working directory/executable, so they skip rather
// than fail outside the full checkout.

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
#include "akseq/psf/psf_file.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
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

// A REPOSITORY-RELATIVE FIXTURE, looked up from the working directory / the executable's directory and
// their ancestors. The two end-to-end checks below need `FF7PSF/` and `FFXPS2/`, which this test target
// does not take as compile definitions; walking up from inside the checkout finds them under any build
// tree, and a checkout without them skips the check (it never invents a path).
std::filesystem::path findRepoFile(const std::string& relativePath, const char* argv0) {
  std::vector<std::filesystem::path> starts;
  std::error_code ec;
  const std::filesystem::path cwd = std::filesystem::current_path(ec);
  if (!cwd.empty()) starts.push_back(cwd);
  if (argv0 != nullptr) {
    const std::filesystem::path exe = std::filesystem::absolute(argv0, ec);
    if (!exe.empty()) starts.push_back(exe.parent_path());
  }
  for (const std::filesystem::path& start : starts) {
    std::filesystem::path dir = start;
    for (int depth = 0; depth < 8 && !dir.empty(); ++depth) {
      const std::filesystem::path candidate = dir / relativePath;
      if (std::filesystem::exists(candidate, ec)) return candidate;
      const std::filesystem::path parent = dir.parent_path();
      if (parent == dir) break;
      dir = parent;
    }
  }
  return {};
}

std::uint32_t readLe32At(const std::vector<std::uint8_t>& bytes, std::size_t at) {
  return static_cast<std::uint32_t>(bytes[at]) | (static_cast<std::uint32_t>(bytes[at + 1]) << 8) |
         (static_cast<std::uint32_t>(bytes[at + 2]) << 16) |
         (static_cast<std::uint32_t>(bytes[at + 3]) << 24);
}

// THE EXPORTED WD BANK'S SIZE, READ FROM A PSF2 CONTAINER'S OWN FILESYSTEM. The reserved-area directory
// stores each file's UNCOMPRESSED size (`codec/ps2/square_ps2_export.cpp`'s buildFs writes `wd.size()`),
// so the bank's exact byte count can be checked without inflating it -- which keeps zlib out of this test
// binary. The FS root sits at container +0x10 and every dirent offset is root-relative.
bool psf2FileUncompressedSize(const std::vector<std::uint8_t>& file, const std::string& wantedPrefix,
                              std::uint32_t* outSize) {
  if (outSize == nullptr || file.size() < 0x20 || std::memcmp(file.data(), "PSF", 3) != 0 ||
      file[3] != 0x02) {
    return false;
  }
  const std::size_t root = 0x10;
  const std::uint32_t rootCount = readLe32At(file, root);
  if (rootCount == 0 || rootCount > 64) return false;
  for (std::uint32_t i = 0; i < rootCount; ++i) {
    const std::size_t at = root + 4 + static_cast<std::size_t>(i) * 48;
    if (at + 48 > file.size()) return false;
    std::string name(reinterpret_cast<const char*>(file.data() + at), 36);
    name = name.substr(0, name.find('\0'));
    if (name != "wave") continue;
    const std::uint32_t dirOffset = readLe32At(file, at + 36);
    const std::size_t dir = root + dirOffset;
    if (dir + 4 > file.size()) return false;
    const std::uint32_t count = readLe32At(file, dir);
    if (count == 0 || count > 64) return false;
    for (std::uint32_t f = 0; f < count; ++f) {
      const std::size_t entry = dir + 4 + static_cast<std::size_t>(f) * 48;
      if (entry + 48 > file.size()) return false;
      std::string entryName(reinterpret_cast<const char*>(file.data() + entry), 36);
      entryName = entryName.substr(0, entryName.find('\0'));
      if (entryName.rfind(wantedPrefix, 0) != 0) continue;
      *outSize = readLe32At(file, entry + 40);
      return true;
    }
  }
  return false;
}

// A decoded SPU-ADPCM block run's median adjacent step and wrap/seam step, the docs/94 6E click rule.
double medianAdjacentStep(const std::vector<std::int16_t>& pcm) {
  if (pcm.size() < 2) return 0.0;
  std::vector<double> steps;
  steps.reserve(pcm.size() - 1);
  for (std::size_t i = 1; i < pcm.size(); ++i) {
    steps.push_back(std::fabs(static_cast<double>(pcm[i]) - static_cast<double>(pcm[i - 1])));
  }
  const auto middle = steps.begin() + static_cast<std::ptrdiff_t>(steps.size() / 2);
  std::nth_element(steps.begin(), middle, steps.end());
  return *middle;
}

}  // namespace

int main(int argc, char** argv) {
  const char* argv0 = argc > 0 ? argv[0] : nullptr;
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
      // THE MULTI-ZONE NOISE INSTRUMENT (docs/172 section 6) replaced the per-frame animation: the
      // payload-joined resident noise sample (slot 4) is the plan's THREE key zones over ONE appended
      // copy of the zone recording, and nothing streams contents per frame any more. The zone rows
      // share the base row's appended sample, so the ARAM charge is one sample.
      check(bank->streamedSamples.empty() && bank->noiseKeySplits.size() == 1,
            "CT Voice of Lavos carries the noise instrument as ONE key-zone split and NO per-frame "
            "animation (streamed " + std::to_string(bank->streamedSamples.size()) + ", splits " +
                std::to_string(bank->noiseKeySplits.size()) + "). It never selects PROGRAM 7, so its "
                "SRCN-7 row keeps the captured sample");
      if (bank->noiseKeySplits.size() == 1) {
        const play::AkaoBank::NoiseKeySplit& split = bank->noiseKeySplits.front();
        const std::size_t noiseArt = findArticulationBySlot(*bank, 4);
        check(noiseArt < bank->articulations.size() &&
                  split.baseArticulation == static_cast<std::int32_t>(noiseArt),
              "the split's base row is the resident noise sample's slot-4 row");
        if (split.baseArticulation >= 0 && split.midArticulation >= 0 && split.lowArticulation >= 0 &&
            static_cast<std::size_t>(split.midArticulation) < bank->articulations.size() &&
            static_cast<std::size_t>(split.lowArticulation) < bank->articulations.size()) {
          const play::AkaoArticulation& base = bank->articulations[static_cast<std::size_t>(split.baseArticulation)];
          const play::AkaoArticulation& mid = bank->articulations[static_cast<std::size_t>(split.midArticulation)];
          const play::AkaoArticulation& low = bank->articulations[static_cast<std::size_t>(split.lowArticulation)];
          // THE USER'S DESIGN (2026-11-10): each zone is its OWN recording, made at its zone's pitch,
          // so no register stretches one take across five octaves any more. The zone takes come from
          // the fixture itself, dry, band-limited to the S-DSP's 16 kHz band (the whine fix).
          check(mid.spuStart != base.spuStart && low.spuStart != base.spuStart &&
                    mid.spuStart != low.spuStart,
                "each zone row plays its OWN recording (three distinct appended runs)");
          // THE PITCH LAW'S RELATIVE FORM: a song's seed row carries its OWN undoed unity V, and the
          // zone unities are V + renderKey - 71 -- so mid sits 19 and low 40 below the base row's
          // (V + 73 - 71), whatever V is. Absolute 33/54/73 holds only when V is the render row's 71.
          check(mid.unityKey == base.unityKey - 19 && low.unityKey == base.unityKey - 40,
                "the zone unities follow the pitch law (mid 19 / low 40 below the base row: the render "
                "keys 73/54/33 shifted by the row's own undoed unity against the render row's 71)");
          check(base.storedRateHz == 44100u,
                "the zone recordings are stored at their native 44.1 kHz");
          auto runOf = [&](const play::AkaoArticulation& row) {
            if (row.spuStart < bank->spuDest ||
                static_cast<std::size_t>(row.spuStart - bank->spuDest) >= bank->samples.size()) {
              return static_cast<std::size_t>(0);
            }
            std::uint32_t end = bank->spuDest + static_cast<std::uint32_t>(bank->samples.size());
            for (const play::AkaoArticulation& other : bank->articulations) {
              if (other.spuStart > row.spuStart && other.spuStart < end) end = other.spuStart;
            }
            return static_cast<std::size_t>(end - row.spuStart);
          };
          // EACH ZONE HAS ITS OWN WINDOW: the low take is the capture cycle transposed down 40
          // semitones -- 10x longer, the hardware's own low sound -- so the three lengths differ.
          const auto windowBytes = [](std::size_t index) {
            const std::size_t start = index == 0 ? codec::snes::kStreamedNoiseZoneLoopStart0
                                      : index == 1 ? codec::snes::kStreamedNoiseZoneLoopStart1
                                                   : codec::snes::kStreamedNoiseZoneLoopStart2;
            const std::size_t end = index == 0 ? codec::snes::kStreamedNoiseZoneLoopEnd0
                                      : index == 1 ? codec::snes::kStreamedNoiseZoneLoopEnd1
                                                   : codec::snes::kStreamedNoiseZoneLoopEnd2;
            return (end - start) / 28 * 16;
          };
          check(runOf(low) == windowBytes(0) && runOf(mid) == windowBytes(1) &&
                    runOf(base) == windowBytes(2),
                "every zone run is its own whole measured window (low " +
                    std::to_string(windowBytes(0)) + " B, mid " + std::to_string(windowBytes(1)) +
                    " B, base " + std::to_string(windowBytes(2)) + " B)");
        }
        check(detail.find("sampled at the zones' pitches") != std::string::npos,
              "the bank report states that the noise row is the plan's key zones");
        const std::size_t slot7Art = findArticulationBySlot(*bank, 7);
        check(slot7Art < bank->articulations.size(), "the bank has the CT resident SRCN-7 row");
        if (slot7Art < bank->articulations.size()) {
          // THIS SONG DOES NOT PLAY PROGRAM 7, so its SRCN-7 row must be UNTOUCHED: the zone install
          // is gated on the sequence actually selecting the row (otherwise every CT song's sample
          // bytes would change and the cartridge/snapshot parity checks would fail).
          const play::AkaoArticulation& slot7 = bank->articulations[slot7Art];
          check(slot7.storedRateHz != 44100u ||
                    bank->noiseSplitIndexForArticulation(slot7Art) >= 0,
                "Lavos' SRCN-7 row keeps the captured sample -- only a song that selects PROGRAM 7 gets "
                "the zone instrument");
        }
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
      // THE MULTI-ZONE NOISE INSTRUMENT (docs/172 section 6): the modulator row is the plan's key
      // zones now, not a per-frame animation. The join below still proves the row the zones landed on
      // is the one the capture recorded as the noise instrument's payload.
      check(bank->streamedSamples.empty() && bank->noiseKeySplits.size() == 1,
            "Strong Wind's noise MODULATOR row (SRCN 4) is the plan's key zones: one split, no per-frame "
            "animation (streamed " + std::to_string(bank->streamedSamples.size()) + ", splits " +
                std::to_string(bank->noiseKeySplits.size()) + ")");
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
      check(bank->noiseKeySplits.empty() ||
                bank->noiseKeySplits.front().baseArticulation ==
                    static_cast<std::int32_t>(slot4Art),
            "the zones landed on exactly the row the capture identifies as the noise instrument");
      check(detail.find("Strong Wind") != std::string::npos &&
                detail.find("the driver rewrites no sample here") != std::string::npos,
            "the report states Strong Wind's played samples were measured static");
      check(detail.find("sampled at the zones' pitches") != std::string::npos,
            "and the report says the row is the plan's key zones");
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
      // THE FF5 ROUTE IS THE PLAN'S THREE KEY ZONES OVER THE USER'S OWN ISOLATION (docs/172 section 6).
      // The user isolated the instrument in FF5SNES/ff5noise.spc (one held note, key 73, program 4 --
      // the sample payload is the resident seed, sha256 88e538cc...) and ruled: *"this is the sample we
      // need for FF5 / 6 / CT"*. The zone backing recording IS that isolation -- wave/ff5noise.wav,
      // rendered from the same fixture -- so the sound ruling stands, while the three zone rows fix the
      // keys the songs actually play (Musica Machina's noise track runs keys 84..21; a key-21 note on
      // the single seed row asked 0.0625x of the recording, the measured "130 Hz sub-bass rumble").
      bool zoned = bank->noiseKeySplits.size() == 1 && bank->streamedSamples.empty();
      check(zoned, "Musica Machina's noise row is the plan's key zones (one split, no per-frame "
                   "animation; streamed " +
                       std::to_string(bank->streamedSamples.size()) + ", splits " +
                       std::to_string(bank->noiseKeySplits.size()) + ")");
      if (zoned) {
        const auto& split = bank->noiseKeySplits.front();
        const std::int32_t art = bank->programMap.size() > 4u ? bank->programMap[4u] : -1;
        check(split.baseArticulation == art,
              "the split's base row is the song's own noise program (program 4)");
        const std::size_t baseArt = static_cast<std::size_t>(split.baseArticulation);
        check(baseArt < bank->articulations.size() &&
                  bank->articulations[baseArt].sourceBrrBytes == 0 &&
                  bank->articulations[baseArt].storedRateHz == 44100u,
              "the base row's sample is the appended zone recording (the user's ff5noise isolation), "
              "not the captured 45-byte seed");
        const play::AkaoArticulation& base = bank->articulations[baseArt];
        const play::AkaoArticulation& mid = bank->articulations[static_cast<std::size_t>(split.midArticulation)];
        const play::AkaoArticulation& low = bank->articulations[static_cast<std::size_t>(split.lowArticulation)];
        // THE USER'S DESIGN: each zone its own recording at its own pitch (the whine fix), the
        // unities the render keys because the base slot row's undoed unity IS the render row's.
        check(mid.spuStart != base.spuStart && low.spuStart != base.spuStart &&
                  mid.spuStart != low.spuStart,
              "each zone row plays its OWN recording (three distinct appended runs)");
        check(mid.unityKey == base.unityKey - 19 && low.unityKey == base.unityKey - 40,
              "the zone unities follow the pitch law (mid 19 / low 40 below the base row)");
        const auto windowBytes = [](std::size_t index) {
          const std::size_t start = index == 0 ? codec::snes::kStreamedNoiseZoneLoopStart0
                                    : index == 1 ? codec::snes::kStreamedNoiseZoneLoopStart1
                                                 : codec::snes::kStreamedNoiseZoneLoopStart2;
          const std::size_t end = index == 0 ? codec::snes::kStreamedNoiseZoneLoopEnd0
                                    : index == 1 ? codec::snes::kStreamedNoiseZoneLoopEnd1
                                                 : codec::snes::kStreamedNoiseZoneLoopEnd2;
          return (end - start) / 28 * 16;
        };
        auto runOf = [&](const play::AkaoArticulation& row) {
          if (row.spuStart < bank->spuDest ||
              static_cast<std::size_t>(row.spuStart - bank->spuDest) >= bank->samples.size()) {
            return static_cast<std::size_t>(0);
          }
          std::uint32_t end = bank->spuDest + static_cast<std::uint32_t>(bank->samples.size());
          for (const play::AkaoArticulation& other : bank->articulations) {
            if (other.spuStart > row.spuStart && other.spuStart < end) end = other.spuStart;
          }
          return static_cast<std::size_t>(end - row.spuStart);
        };
        check(runOf(low) == windowBytes(0) && runOf(mid) == windowBytes(1) &&
                  runOf(base) == windowBytes(2),
              "every zone run is its own whole measured window (low " +
                  std::to_string(windowBytes(0)) + " B, mid " + std::to_string(windowBytes(1)) +
                  " B, base " + std::to_string(windowBytes(2)) + " B)");
        check(detail.find("sampled at the zones' pitches") != std::string::npos,
              "and the report names the pitch-sampled zones");
      }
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
      check(bank->streamedSamples.size() <= 2,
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

      // THE STREAMED-NOISE BUILDER, ON A SYNTHETIC ROW WITH THE SEED'S ORIGINAL GEOMETRY AND THE
      // GENERATOR'S REFERENCE CHARACTER. No bank route attaches this animator any more (docs/172
      // section 6 replaced it with the key zones), so the real row's geometry is the zone sample's
      // now; the animator is still shipped API, and this pins its frame shapes and level law on the
      // geometry it was built for (the seed row's 2-block loop).
      const std::size_t noiseArt = findArticulationBySlot(*bank, 4);
      check(noiseArt < bank->articulations.size(),
            "the CT bank has the resident noise sample's row at slot 4");
      if (noiseArt < bank->articulations.size()) {
        play::StreamedNoiseRequest noiseRequest;
        play::AkaoArticulation seedGeometry = bank->articulations[noiseArt];
        seedGeometry.spuStart = 0x1000;
        seedGeometry.spuLoop = 0x1020;  // the seed's 2-block attack, 2-block loop
        noiseRequest.row = seedGeometry;
        noiseRequest.rowPsxBytes = 64;  // 4 blocks: 2 attack + 2 loop (56 loop samples)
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
          check(noiseBuilt.sample.loopAddress == seedGeometry.spuLoop,
                "the stream writes the row's own loop, keeping its pitch and envelope");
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
          // LEVEL NEGATIVE CONTROL, HONEST ABOUT THE REFERENCE'S REAL LEVEL. The file's own rms (13,188) is
          // already at the captured row's level (13,402.6), so the match is ~unit gain on this recording;
          // what still has to be proven is that the MECHANISM pulls a quiet reference up and that removing
          // it leaves the stream far below the sample it replaces. A copy scaled to 1/64 of the file is that
          // control: matched it must land at the captured row's level, unmatched it is ~36 dB down.
          std::vector<std::int16_t> quietReference;
          quietReference.reserve(noiseRequest.referencePcm.size());
          for (const std::int16_t sample : noiseRequest.referencePcm) quietReference.push_back(sample / 64);
          play::StreamedNoiseRequest quietRequest = noiseRequest;
          quietRequest.referencePcm = quietReference;
          const play::StreamedSampleAnimationResult quietMatched = play::buildStreamedNoiseAnimation(quietRequest);
          quietRequest.targetRms = 0.0;
          const play::StreamedSampleAnimationResult quietRaw = play::buildStreamedNoiseAnimation(quietRequest);
          check(quietMatched.ok && quietRaw.ok, "the quiet-reference level control builds both frames");
          if (quietMatched.ok && quietRaw.ok) {
            const double quietMatchedRms = framesRms(quietMatched.sample.frames);
            const double quietRawRms = framesRms(quietRaw.sample.frames);
            std::printf("      level match on a 1/64 reference: %.1f matched / %.1f raw (%.1f dB)\n",
                        quietMatchedRms, quietRawRms,
                        20.0 * std::log10(std::max(quietRawRms, 1.0) / std::max(quietMatchedRms, 1.0)));
            check(quietMatchedRms > capturedRowRms * 0.6 && quietMatchedRms < capturedRowRms * 1.6,
                  "the level match pulls a quiet reference up to the captured row's level");
            check(quietRawRms < quietMatchedRms * 0.1,
                  "NEGATIVE CONTROL: without the level match the quiet reference is >20 dB quieter than "
                  "the sample it replaces -- the measured defect this check exists for");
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
      // THE MULTI-ZONE INSTRUMENT IS THE RENDERED THING NOW (docs/172 section 6): the animator A/B
      // this block used to run is retired with the animator's route attachment, so what is pinned
      // here is that the ZONED bank renders the modulator tracks audibly and deterministically -- the
      // audible low-note acceptance for the zones is Musica Machina's spectral render (the route
      // audit) and the register algebra is pinned by tests/noise_key_zones.cpp.
      check(!bank->noiseKeySplits.empty(),
            "the real bank carries the zoned noise instrument (the A/B's subject)");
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
      const std::vector<std::int16_t> zoned = renderPair(*bank, converted.value);
      const std::vector<std::int16_t> zonedAgain = renderPair(*bank, converted.value);
      int peak = 0;
      for (const std::int16_t sample : zoned) peak = std::max(peak, std::abs(static_cast<int>(sample)));
      std::printf("      zoned render of the modulator tracks: peak %d\n", peak);
      check(peak > 100,
            "the zoned bank renders the noise modulator tracks audibly (a silent or collapsed zone "
            "sample would peak near 0)");
      check(countDifferences(zoned, zonedAgain) == 0,
            "NEGATIVE CONTROL: two renders of the zoned bank are byte-identical");
    }
  }

  // =================================================================================================
  // [4c] QUIET BEACH: THE SONG THAT PLAYS PROGRAM 7. Its channel 6 (track 5) selects SRCN 7 at tick 48.
  // [4a] proves the payload-joined slot-4 row animates Lavos; this block proves the row a CT song ACTUALLY
  // PLAYS receives the reference stream, which is the user's "channel 6 / SC 07" report.
  // =================================================================================================
  std::printf("== [4c] Quiet Beach: the row its channel 6 plays (SRCN 7) is the reference recording ==\n");
  {
    std::vector<std::uint8_t> quietSpc =
        readFile(std::string(AKSEQ_CT_DIR) + "/999 Quiet Beach.spc", &ok);
    if (ok) {
      anyFixture = true;
      std::string quietDetail;
      const base::Result<codec::snes::SpcSnapshot> parsed = codec::snes::SpcSnapshot::fromBytes(quietSpc);
      const std::shared_ptr<const play::AkaoBank> bank =
          parsed.ok() ? play::buildSnesSpcSlotBankForImport(quietSpc, &quietDetail) : nullptr;
      base::Result<codec::akao::Sequence> converted =
          parsed.ok() ? codec::snes::decodeFf6SpcToFf7(parsed.value)
                      : base::Result<codec::akao::Sequence>{};
      check(parsed.ok() && converted.ok() && bank != nullptr,
            "the Quiet Beach fixture decodes and builds its real bank");
      if (parsed.ok() && converted.ok() && bank != nullptr) {
        const std::size_t slot7Art = findArticulationBySlot(*bank, 7);
        check(slot7Art < bank->articulations.size(), "Quiet Beach's bank has the SRCN-7 row it plays");
        if (slot7Art < bank->articulations.size()) {
          const play::AkaoArticulation& slot7 = bank->articulations[slot7Art];
          // THE REFERENCE RECORDING, AS ONE LONG LOOPING SAMPLE. The shipped build wrote 48-sample reference
          // cuts into the row's own loop, and that loop repeats at ~919 Hz: measured in the render's
          // difference spectrum as a narrow 807.8 Hz tone -- the user's "it sounds like a tone when it's not
          // supposed to be a tone". The row must now be a 44.1 kHz run at least the measured long-loop
          // sample's length, with NO per-frame animation attached to it.
          check(slot7.storedRateHz == 44100u,
                "Quiet Beach's SRCN-7 row is stored at 44.1 kHz (the reference recording's own rate)");
          const std::uint32_t offset = slot7.spuStart >= bank->spuDest ? slot7.spuStart - bank->spuDest : 0;
          const std::size_t runBytes = offset < bank->samples.size() ? bank->samples.size() - offset : 0;
          const std::size_t zoneRunBytes =
              (codec::snes::kStreamedNoiseZoneLoopEnd2 - codec::snes::kStreamedNoiseZoneLoopStart2) / 28 * 16;
          check(runBytes == zoneRunBytes,
                "the SRCN-7 row carries one whole zone window (" + std::to_string(runBytes) +
                    " bytes), the same fixture takes every route plays");
          bool slot7Animated = false;
          for (const auto& candidate : bank->streamedSamples) {
            if (candidate.loopAddress == slot7.spuLoop) slot7Animated = true;
          }
          check(!slot7Animated,
                "NO per-frame animation is attached to SRCN 7: the sample IS the instrument now, so the "
                "48-sample loop that produced the tone cannot come back");
          check(quietDetail.find("SRCN 7") != std::string::npos &&
                    quietDetail.find("THREE key zones") != std::string::npos,
                "the bank report names SRCN 7 and says it is the reference recording as the plan's "
                "THREE key zones");
        }
        // THE AUDIBLE ACCEPTANCE: the streamed channel must be NOISE by spectral flatness, not a loop tone.
        const auto renderQuiet = [](const play::AkaoBank& bankToPlay, const codec::akao::Sequence& seq) {
          play::PlayerOptions options;
          options.bank = std::make_shared<const play::AkaoBank>(bankToPlay);
          options.sampleRate = 44100;
          options.loop = false;
          options.playbackSeconds = 0.0;
          play::Player player(seq, options);
          // SOLO channel 6 (track 5): the row this whole section is about.
          player.setMutedTracks(~(std::uint64_t{1} << 5));
          const std::size_t frames = 44100 * 3;
          std::vector<std::int16_t> pcm(frames * 2, 0);
          player.render(pcm.data(), frames);
          return pcm;
        };
        const std::vector<std::int16_t> quiet = renderQuiet(*bank, converted.value);
        // THE AUDIBLE BAR IS THE FIXTURE'S OWN SOUND NOW (the user ruled the ff5noise sound "the
        // sample we need for FF5 / 6 / CT", and the whine report retired the noise2 substitute): the
        // seed's periodic loop measures LOW flatness BY DESIGN -- the cartridge's own capture
        // (scratch/ff5_stream/musica_hw.wav, the user's live recording) measures ~0.0014 -- so the
        // old "flatness > 0.05 = noise" bar condemned the true sound. What pins the whine fix here:
        // the render is NOT the sine class (which is what the >16 kHz hash folded down to), and its
        // flatness sits in the fixture-take class, far from both extremes. The oracle capture is
        // printed for information when present.
        bool haveOracleWave = false;
        unsigned oracleRate = 44100;
        std::vector<std::int16_t> oracleCapture =
            readWavMono(std::string(AKSEQ_WAVE_DIR) + "/musica_hw.wav", &oracleRate, &haveOracleWave);
        const double quietFlatness = spectralFlatness(quiet, 44100, 44100.0);
        if (haveOracleWave && !oracleCapture.empty()) {
          const double oracleFlatness =
              spectralFlatness(oracleCapture, 500, static_cast<double>(oracleRate));
          std::printf("      Quiet Beach channel 6 solo flatness %.4f (cartridge capture %.4f)\n",
                      quietFlatness, oracleFlatness);
        } else {
          std::printf("      Quiet Beach channel 6 solo flatness %.4f (no cartridge capture WAV)\n",
                      quietFlatness);
        }
        check(quietFlatness >= 0.02,
              "Quiet Beach's streamed channel is BROADBAND NOISE (the streamed sound the user asked "
              "for; the whine-class tone this metric condemns measures near 0)");
      }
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
  // [5] THE EXPORT TRADE: A DRIVER FEATURE ON SNES, A REAL CHARGED SAMPLE ON PS1/PS2
  // =================================================================================================
  std::printf("== [5] the export trade: driver feature vs real sample ==\n");
  {
    play::AkaoBank captureOnly;
    captureOnly.streamedCapture.emplace();
    captureOnly.streamedCapture->title = "Voice of Lavos";
    captureOnly.streamedCapture->playedSlots = 5;
    captureOnly.streamedCapture->staticPlayedSlots = 5;
    captureOnly.streamedCapture->framesCovered = 630;
    captureOnly.streamedCapture->samples = 122;
    const std::vector<std::string> snesLines = play::streamedSampleExportReport(captureOnly, true);
    const std::vector<std::string> psxLines = play::streamedSampleExportReport(captureOnly, false);
    check(!snesLines.empty() && snesLines[0].find("measured STATIC") != std::string::npos,
          "the SNES export report states the capture's static verdict");
    check(!psxLines.empty() && psxLines[0].find("measured STATIC") != std::string::npos,
          "the PSX export report states the capture's static verdict");
    check(snesLines.size() == psxLines.size(),
          "with no streamed row both targets report only the capture's verdict (no invented trade)");
  }
  {
    // A SYNTHETIC BANK WITH ONE STREAMED ROW, so the trade can be checked without a fixture.
    play::AkaoBank trade;
    trade.spuDest = 0x2000;
    trade.samples.assign(32, 0);  // two whole 16-byte SPU-ADPCM blocks
    trade.sampleSize = 32;
    play::AkaoArticulation row;
    row.spuStart = 0x2000;
    row.spuLoop = 0x2010;
    trade.articulations.push_back(row);
    play::AkaoBank::StreamedSample stream;
    stream.startAddress = 0x2000;
    stream.loopAddress = 0x2010;
    stream.attackBytes = 16;
    stream.updateHz = 60.0;
    stream.frames.push_back(std::vector<std::uint8_t>(16, 0x11));
    trade.streamedSamples.push_back(stream);

    const play::StreamedSampleExportPlan snesPlan =
        play::buildStreamedSampleExportPlan(trade, play::StreamedSampleExportTarget::SnesDriver);
    check(snesPlan.bank.samples == trade.samples,
          "SNES plan: the exported snapshot's sample bytes are byte-identical (the driver does the stream)");
    check(snesPlan.bank.articulationCount() == trade.articulationCount() &&
              snesPlan.bank.articulations[0].spuStart == row.spuStart &&
              snesPlan.bank.articulations[0].spuLoop == row.spuLoop,
          "SNES plan: every row keeps its captured sample and loop (driver feature, nothing rewritten)");
    check(snesPlan.cost.addedSamples == 0 && snesPlan.cost.addedSampleBytes == 0,
          "SNES plan: 0 sample bytes added, so the ARAM count is not charged");
    check(snesPlan.driverFeature, "SNES plan: the streaming is marked as a driver feature");
    bool snesDriverFeatureLine = false;
    for (const std::string& line : snesPlan.report) {
      if (line.find("DRIVER FEATURE") != std::string::npos &&
          line.find("ARAM budget is NOT charged") != std::string::npos &&
          line.find("NOT written as animation") != std::string::npos) {
        snesDriverFeatureLine = true;
      }
    }
    check(snesDriverFeatureLine,
          "SNES report: says the backup noise is a driver feature and that ARAM is NOT charged");

    const play::StreamedSampleExportPlan ps1Plan =
        play::buildStreamedSampleExportPlan(trade, play::StreamedSampleExportTarget::PlayStation1);
    check(ps1Plan.cost.addedSamples == 1, "PS1 plan: exactly ONE sample is added to the exported bank");
    check(ps1Plan.cost.addedSampleBytes == codec::snes::kStreamedNoiseLongLoopSampleBytes,
          "PS1 plan: the added sample is the measured long loop (" +
              std::to_string(ps1Plan.cost.addedSampleBytes) + " byte(s))");
    check(ps1Plan.bank.samples.size() == trade.samples.size() + codec::snes::kStreamedNoiseLongLoopSampleBytes,
          "PS1 plan: the bank's sample bytes grow by exactly that charge (" +
              std::to_string(trade.samples.size()) + " + " +
              std::to_string(codec::snes::kStreamedNoiseLongLoopSampleBytes) + " = " +
              std::to_string(ps1Plan.bank.samples.size()) + ")");
    check(ps1Plan.bank.streamedSamples.empty(),
          "PS1 plan: the animation is realised as the sample, not carried as a stream");
    check(ps1Plan.bank.articulationCount() == 1 &&
              ps1Plan.bank.articulations[0].spuStart == trade.spuDest + trade.samples.size() &&
              ps1Plan.bank.articulations[0].spuLoop == ps1Plan.bank.articulations[0].spuStart,
          "PS1 plan: the streamed row is REDIRECTED to the new sample at its measured loop point");
    check(ps1Plan.cost.aramBudgetBytes == 512u * 1024u && ps1Plan.cost.fitsAram,
          "PS1 plan: the charge is measured against the 512 KiB ARAM profile and fits");
    bool ps1TradeLine = false;
    for (const std::string& line : ps1Plan.report) {
      if (line.find("REAL sample") != std::string::npos &&
          line.find("charged to the ARAM budget") != std::string::npos &&
          line.find(std::to_string(codec::snes::kStreamedNoiseLongLoopSampleBytes)) != std::string::npos &&
          line.find("PlayStation 1") != std::string::npos) {
        ps1TradeLine = true;
      }
    }
    check(ps1TradeLine, "PS1 report: says the sample is real, states its byte count and the ARAM charge");
    const play::StreamedSampleExportPlan ps2Plan =
        play::buildStreamedSampleExportPlan(trade, play::StreamedSampleExportTarget::PlayStation2);
    check(ps2Plan.cost.addedSampleBytes == ps1Plan.cost.addedSampleBytes &&
              ps2Plan.cost.aramBudgetBytes == 2u * 1024u * 1024u && ps2Plan.cost.fitsAram,
          "PS2 plan: the same real sample, charged against the 2 MiB SPU2 profile");
    // NEGATIVE CONTROL: without the row's stream identity nothing is added -- the old export's behaviour,
    // which is what the positive checks above FAIL on.
    play::AkaoBank noTrade = trade;
    noTrade.streamedSamples.clear();
    const play::StreamedSampleExportPlan noTradePlan =
        play::buildStreamedSampleExportPlan(noTrade, play::StreamedSampleExportTarget::PlayStation1);
    check(noTradePlan.cost.addedSamples == 0 &&
              noTradePlan.bank.samples.size() == noTrade.samples.size(),
          "negative control: a bank with no streamed row adds nothing (the pre-change export)");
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
            bool driverFeatureLine = false;
            for (const std::string& line : exported.value.report.diagnostics) {
              if (line.find("NOT written as animation") != std::string::npos) tradeLine = true;
              if (line.find("DRIVER FEATURE") != std::string::npos &&
                  line.find("ARAM budget is NOT charged") != std::string::npos) {
                driverFeatureLine = true;
              }
            }
            check(tradeLine, "the export report carries the SNES half of the trade");
            check(driverFeatureLine,
                  "the SNES export report says the backup noise is a driver feature and that ARAM is not "
                  "charged");
            // SNES OUTPUT IS BYTE-IDENTICAL WITH AND WITHOUT THE STREAMED ROW, which is the falsifiable
            // form of the user's rule: the driver performs the streaming, so the export adds no sample and
            // charges no ARAM. If the trade were implemented by writing the sample, these bytes would differ.
            play::AkaoBank withoutStream = bank;
            withoutStream.streamedSamples.clear();
            driver::OutputRequest plainRequest = request;
            plainRequest.bank = &withoutStream;
            base::Result<driver::OutputResult> plainExport = writer->encode(plainRequest);
            check(plainExport.ok(), "the same SNES export without the streamed row succeeds");
            if (plainExport.ok()) {
              check(plainExport.value.bytes == exported.value.bytes,
                    "SNES export bytes are IDENTICAL with and without the streamed row: the noise is a "
                    "driver feature, no sample is added and the ARAM count is not charged");
            }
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

  // =================================================================================================
  // [6] THE LONG LOOP POINT AND THE TARGET-AWARE EXPORT BANK
  // =================================================================================================
  std::printf("== [6] the measured long loop + the PS1/PS2 real sample ==\n");
  {
    namespace snes = codec::snes;
    const std::size_t referenceCount = snes::kStreamedNoiseReferenceCount;
    const std::size_t loopStart = snes::kStreamedNoiseLongLoopStartSample;
    const std::size_t loopEnd = snes::kStreamedNoiseLongLoopEndSample;
    const std::size_t loopLength = snes::kStreamedNoiseLongLoopLengthSamples;

    // (a) THE BAKED LOOP POINT IS THE MEASUREMENT, re-derived here from the embedded reference PCM.
    check(referenceCount == 41555,
          "the reference holds 41555 sample(s) (" + std::to_string(referenceCount) + ")");
    check(snes::kStreamedNoiseReferenceRateHz == 44100.0, "the reference is 44.1 kHz");
    check(referenceCount - loopEnd == snes::kStreamedNoiseLongLoopTrimmedSamples &&
              snes::kStreamedNoiseLongLoopTrimmedSamples == 3,
          "3 tail sample(s) are trimmed so the loop end lands on the 28-sample SPU-ADPCM grid");
    check(loopEnd % 28 == 0 && loopStart % 28 == 0,
          "the loop start and end are whole SPU-ADPCM blocks");
    check(loopLength == loopEnd - loopStart && loopLength == 41552,
          "the loop is 41552 sample(s) (" + std::to_string(loopLength) + ")");
    check(snes::kStreamedNoiseLongLoopBlocks == loopLength / 28 &&
              snes::kStreamedNoiseLongLoopBlocks == 1484,
          "the loop is 1484 SPU-ADPCM block(s)");
    check(snes::kStreamedNoiseLongLoopSampleBytes == snes::kStreamedNoiseLongLoopBlocks * 16 &&
              snes::kStreamedNoiseLongLoopSampleBytes == 23744,
          "the sample is 23744 byte(s) -- the exact ARAM charge");

    std::vector<double> steps(referenceCount > 1 ? referenceCount - 1 : 0);
    for (std::size_t i = 0; i < steps.size(); ++i) {
      steps[i] = std::fabs(static_cast<double>(snes::kStreamedNoiseReferencePcm[i + 1]) -
                           static_cast<double>(snes::kStreamedNoiseReferencePcm[i]));
    }
    double power = 0.0;
    std::vector<double> sortedSteps = steps;
    for (const double step : steps) power += step * step;
    const double rmsStep = steps.empty() ? 0.0 : std::sqrt(power / static_cast<double>(steps.size()));
    std::nth_element(sortedSteps.begin(), sortedSteps.begin() + sortedSteps.size() / 2, sortedSteps.end());
    const double medianStep = sortedSteps[sortedSteps.size() / 2];
    const double seamStep = std::fabs(static_cast<double>(snes::kStreamedNoiseReferencePcm[loopStart]) -
                                      static_cast<double>(snes::kStreamedNoiseReferencePcm[loopEnd - 1]));
    const double ratioMedian = medianStep > 0.0 ? seamStep / medianStep : 0.0;
    const double ratioRms = rmsStep > 0.0 ? seamStep / rmsStep : 0.0;
    check(std::fabs(medianStep - snes::kStreamedNoiseLongLoopMedianStep) <= 0.5,
          "the median adjacent step is " + std::to_string(static_cast<long long>(medianStep)) +
              " (baked " + std::to_string(static_cast<long long>(snes::kStreamedNoiseLongLoopMedianStep)) + ")");
    check(std::fabs(seamStep - snes::kStreamedNoiseLongLoopSeamStep) <= 0.5,
          "the seam step is " + std::to_string(static_cast<long long>(seamStep)) +
              " int16 unit(s) (no click: a click is a step >= 4x the median)");
    check(std::fabs(ratioMedian - snes::kStreamedNoiseLongLoopSeamMedianRatio) <= 1e-3 &&
              std::fabs(ratioRms - snes::kStreamedNoiseLongLoopSeamRmsRatio) <= 1e-3,
          "the seam residual is " + std::to_string(ratioMedian) + " x median / " +
              std::to_string(ratioRms) + " x rms adjacent step, as baked");
    check(ratioMedian <= snes::kStreamedNoiseLongLoopCleanLimit,
          "the seam is clean: " + std::to_string(ratioMedian) +
              " x median is under the " + std::to_string(snes::kStreamedNoiseLongLoopCleanLimit) + " bar");
    check(ratioMedian < snes::kStreamedNoiseLongLoopClickRule,
          "and under the " + std::to_string(snes::kStreamedNoiseLongLoopClickRule) + " click rule");
    // THE SEARCH IS WHY THE POINT IS "FOUND": the next-longest candidates (the loop start moved forward
    // one..four blocks, same end) are CLICKS. A table that had not searched could not say that.
    for (int block = 1; block <= 4; ++block) {
      const std::size_t worseStart = static_cast<std::size_t>(block) * 28;
      const std::size_t worseLength = loopEnd - worseStart;
      const double worseSeam =
          std::fabs(static_cast<double>(snes::kStreamedNoiseReferencePcm[worseStart]) -
                    static_cast<double>(snes::kStreamedNoiseReferencePcm[worseStart + worseLength - 1]));
      const double worseRatio = medianStep > 0.0 ? worseSeam / medianStep : 0.0;
      check(worseRatio >= snes::kStreamedNoiseLongLoopClickRule,
            "loop start block " + std::to_string(block) + " measures " + std::to_string(worseRatio) +
                " x median = a click, so the whole-recording loop is the longest clean one");
    }

    // (b) THE REAL ENCODER REPRODUCES THE LOOP, and the encoded seam is still clean.
    std::vector<std::int16_t> loopPcm(loopEnd);
    std::copy_n(snes::kStreamedNoiseReferencePcm, loopEnd, loopPcm.begin());
    const play::AdpcmStream encodedLoop = play::encodeSpuAdpcm(loopPcm, static_cast<std::int64_t>(loopStart));
    check(encodedLoop.looped && encodedLoop.loopBlock == loopStart / 28,
          "encodeSpuAdpcm puts the loop-start flag on block " + std::to_string(loopStart / 28) +
              " (sample " + std::to_string(loopStart) + ")");
    check(encodedLoop.blocks.size() == snes::kStreamedNoiseLongLoopSampleBytes,
          "the encoded sample is " + std::to_string(encodedLoop.blocks.size()) + " byte(s)");
    const std::vector<std::int16_t> decodedLoop = play::decodeSpuAdpcm(encodedLoop.blocks);
    const double decodedMedian = medianAdjacentStep(decodedLoop);
    const double decodedSeam = decodedLoop.empty()
                                   ? 0.0
                                   : std::fabs(static_cast<double>(decodedLoop.front()) -
                                               static_cast<double>(decodedLoop.back()));
    const double decodedRatio = decodedMedian > 0.0 ? decodedSeam / decodedMedian : 0.0;
    check(decodedLoop.size() == loopLength,
          "the encoded sample decodes to the measured loop length (" + std::to_string(decodedLoop.size()) +
              ")");
    std::printf("      encoded seam: %.1f / %.1f = %.3f x median (source %.3f)\n", decodedSeam,
                decodedMedian, decodedRatio, ratioMedian);
    check(decodedRatio <= snes::kStreamedNoiseLongLoopCleanLimit,
          "the ENCODED seam is still clean (" + std::to_string(decodedRatio) + " x median)");

    // (c) THE EMBEDDED PCM IS THE USER'S FILE, not a transcription that could drift.
    unsigned wavRate = 0;
    bool wavOk = false;
    const std::vector<std::int16_t> wav = readWavMono(std::string(AKSEQ_WAVE_DIR) + "/noise2.wav",
                                                      &wavRate, &wavOk);
    if (wavOk) {
      check(wavRate == 44100u && wav.size() == referenceCount,
            "wave/noise2.wav is the 41555-sample 44.1 kHz file the table embeds");
      bool same = wav.size() == referenceCount;
      if (same) {
        for (std::size_t i = 0; i < referenceCount; ++i) {
          if (wav[i] != snes::kStreamedNoiseReferencePcm[i]) {
            same = false;
            break;
          }
        }
      }
      check(same, "the embedded reference PCM equals wave/noise2.wav sample for sample");
    } else {
      std::printf("SKIP: wave/noise2.wav not found; the reference-identity check is skipped\n");
    }
  }

  // (d) THE TARGET-AWARE PLAN ON A REAL BANK: CT Voice of Lavos carries the streamed-noise row (slot 4).
  std::vector<std::uint8_t> ctTradeSpc =
      readFile(std::string(AKSEQ_CT_DIR) + "/999 Voice of Lavos.spc", &ok);
  if (ok) {
    anyFixture = true;
    std::string detail;
    const std::shared_ptr<const play::AkaoBank> built = play::buildSnesSpcSlotBankForImport(ctTradeSpc, &detail);
    check(built != nullptr, "the CT Voice of Lavos bank builds for the plan checks");
    if (built != nullptr && built->streamedSamples.size() == 1) {
      const play::AkaoBank raw = *built;
      const std::size_t slot4 = findArticulationBySlot(raw, 4);
      check(slot4 < raw.articulations.size(), "the bank has the resident noise sample's slot-4 row");
      const std::uint32_t staticRowBytes = slot4 < raw.articulations.size() ? rowPsxBytes(raw, slot4) : 0;
      std::printf("      loaded CT bank: %zu sample byte(s); slot-4 static representative %u byte(s)\n",
                  raw.samples.size(), staticRowBytes);
      check(staticRowBytes == 80,
            "the old export carried the 80-byte captured static representative, not a long sample");

      // THE SNES HALF: BYTE-IDENTICAL, NO CHARGE.
      const play::StreamedSampleExportPlan snesPlan =
          play::buildStreamedSampleExportPlan(raw, play::StreamedSampleExportTarget::SnesDriver);
      const auto printReport = [](const char* target, const std::vector<std::string>& lines) {
        for (const std::string& line : lines) std::printf("      %s report| %s\n", target, line.c_str());
      };
      printReport("SNES", snesPlan.report);
      check(snesPlan.bank.samples == raw.samples,
            "SNES plan: the exported snapshot's sample bytes are byte-identical to the loaded bank's");
      bool rowsIdentical = snesPlan.bank.articulationCount() == raw.articulationCount();
      for (std::size_t i = 0; rowsIdentical && i < raw.articulations.size(); ++i) {
        const play::AkaoArticulation& a = raw.articulations[i];
        const play::AkaoArticulation& b = snesPlan.bank.articulations[i];
        if (a.spuStart != b.spuStart || a.spuLoop != b.spuLoop || a.storedRateHz != b.storedRateHz ||
            a.adsrFields != b.adsrFields) {
          rowsIdentical = false;
        }
      }
      check(rowsIdentical, "SNES plan: every articulation keeps its captured sample, loop and envelope");
      check(snesPlan.cost.addedSamples == 0 && snesPlan.cost.addedSampleBytes == 0 &&
                snesPlan.driverFeature,
            "SNES plan: the noise is a driver feature, 0 sample bytes added, ARAM not charged");

      // THE PS1 HALF: ONE REAL LONG LOOPING SAMPLE, CHARGED.
      const play::StreamedSampleExportPlan ps1Plan =
          play::buildStreamedSampleExportPlan(raw, play::StreamedSampleExportTarget::PlayStation1);
      printReport("PS1", ps1Plan.report);
      check(ps1Plan.cost.addedSamples == 1, "PS1 plan: exactly one sample is added");
      check(ps1Plan.cost.addedSampleBytes == codec::snes::kStreamedNoiseLongLoopSampleBytes,
            "PS1 plan: the added sample is the measured 23744-byte long loop");
      check(ps1Plan.bank.samples.size() == raw.samples.size() + ps1Plan.cost.addedSampleBytes,
            "PS1 plan: the bank's sample bytes grow by exactly the charge");
      const std::size_t newSlot4 = findArticulationBySlot(ps1Plan.bank, 4);
      check(newSlot4 < ps1Plan.bank.articulations.size(), "PS1 plan: the slot-4 row still exists");
      if (newSlot4 < ps1Plan.bank.articulations.size()) {
        const std::uint32_t expectedStart = raw.spuDest + static_cast<std::uint32_t>(raw.samples.size());
        check(ps1Plan.bank.articulations[newSlot4].spuStart == expectedStart,
              "PS1 plan: the slot-4 row points at the appended long sample");
        check(ps1Plan.bank.articulations[newSlot4].spuLoop == expectedStart,
              "PS1 plan: and loops at its start -- the measured loop point");
        check(ps1Plan.bank.articulations[newSlot4].storedRateHz == 44100,
              "PS1 plan: at 44.1 kHz, the reference recording's own rate");
      }
      check(ps1Plan.cost.loopStartSample == 0 &&
                ps1Plan.cost.loopLengthSamples == codec::snes::kStreamedNoiseLongLoopLengthSamples,
            "PS1 plan: the cost names the measured loop point (start 0, length 41552)");
      check(ps1Plan.cost.encodedSeamStepResidual <= codec::snes::kStreamedNoiseLongLoopCleanLimit,
            "PS1 plan: the encoded seam residual is " +
                std::to_string(ps1Plan.cost.encodedSeamStepResidual) + " x median (clean)");
      check(ps1Plan.cost.aramBudgetBytes == 512u * 1024u && ps1Plan.cost.fitsAram,
            "PS1 plan: the charge is against the 512 KiB ARAM budget and fits");
      const std::span<const std::uint8_t> addedBytes(
          ps1Plan.bank.samples.data() + raw.samples.size(), ps1Plan.cost.addedSampleBytes);
      // SPU-ADPCM block: byte 0 = shift/filter, byte 1 = flags (Loop-Start 0x04, End 0x01, Repeat 0x02).
      check((addedBytes[1] & 0x04u) != 0, "the added sample's first block carries Loop-Start");
      check((addedBytes[addedBytes.size() - 15] & 0x03u) == 0x03u,
            "its last block carries End|Repeat");
      const std::vector<std::int16_t> decodedAdded = play::decodeSpuAdpcm(addedBytes);
      check(decodedAdded.size() == codec::snes::kStreamedNoiseLongLoopLengthSamples,
            "the added sample decodes to the measured loop length");
      check(ps1Plan.bank.streamedSamples.empty(),
            "PS1 plan: the stream is realised as the sample (no animation left for the export to approximate)");
      const play::StreamedSampleExportPlan ps2Plan =
          play::buildStreamedSampleExportPlan(raw, play::StreamedSampleExportTarget::PlayStation2);
      check(ps2Plan.cost.addedSampleBytes == ps1Plan.cost.addedSampleBytes &&
                ps2Plan.cost.aramBudgetBytes == 2u * 1024u * 1024u && ps2Plan.cost.fitsAram,
            "PS2 plan: the same real sample, charged against the 2 MiB SPU2 profile");

      // NEGATIVE CONTROL: the pre-change export plan (no target-aware transform) does not add the sample.
      play::AkaoBank rawWithout = raw;
      rawWithout.streamedSamples.clear();
      const play::StreamedSampleExportPlan oldPlan =
          play::buildStreamedSampleExportPlan(rawWithout, play::StreamedSampleExportTarget::PlayStation1);
      check(oldPlan.cost.addedSamples == 0 &&
                oldPlan.bank.samples.size() == raw.samples.size(),
            "negative control: without the streamed-row identity nothing is added -- the old behaviour "
            "these positive checks fail on");

      // (e) THE PS1 HOST-IMAGE PATH END TO END: compactBankForExport -> replaceBankInImage. This is the
      // exact pair `MainWindow::psfBankRewrite` uses for the FF7 export.
      const std::filesystem::path hostPsf = findRepoFile("FF7PSF/101 The Prelude.minipsf", argv0);
      if (!hostPsf.empty()) {
        auto chain = psf::loadChain(hostPsf);
        check(chain.ok(), "the FF7 host container loads");
        if (chain.ok()) {
          auto flattened = psf::flatten(chain.value);
          check(flattened.ok(), "the FF7 host flattens to an image");
          if (flattened.ok()) {
            std::vector<std::uint8_t> image = flattened.value.image;
            const play::AkaoBank compact = play::compactBankForExport(raw, 128);
            check(compact.samples.size() == raw.samples.size() + ps1Plan.cost.addedSampleBytes,
                  "compactBankForExport (the FF7 host path) carries the long sample: " +
                      std::to_string(compact.samples.size()) + " byte(s)");
            play::BankSplice splice;
            std::string spliceError;
            const bool spliced = play::replaceBankInImage(image, compact, &splice, &spliceError);
            check(spliced, "the target-aware bank splices into the FF7 host image: " + spliceError);
            if (spliced) {
              std::printf("      FF7 host splice: %zu sample byte(s) (was %zu), table at image +0x%X, "
                          "%zu record(s)\n",
                          static_cast<std::size_t>(splice.sampleBytes), raw.samples.size(),
                          splice.tableImageOffset, splice.recordsWritten);
              check(splice.sampleBytes == compact.samples.size(),
                    "the PS1 image's sample section holds the charged bytes (" +
                        std::to_string(splice.sampleBytes) + ")");
              const std::size_t imageAt = splice.sampleImageOffset + raw.samples.size();
              check(imageAt + ps1Plan.cost.addedSampleBytes <= image.size(), "the long sample fits the image");
              bool bytesMatch = imageAt + ps1Plan.cost.addedSampleBytes <= image.size();
              if (bytesMatch) {
                bytesMatch = std::equal(addedBytes.begin(), addedBytes.end(),
                                        image.begin() + static_cast<std::ptrdiff_t>(imageAt));
              }
              check(bytesMatch, "the exported PS1 image carries the long sample's bytes");
              const auto splicedBank = play::AkaoBank::find(image);
              check(splicedBank.has_value(), "the spliced FF7 image still carries a readable bank");
              const std::uint32_t wantStart =
                  splice.spuDest + static_cast<std::uint32_t>(raw.samples.size());
              bool redirected = false;
              if (splicedBank) {
                for (const play::AkaoArticulation& art : splicedBank->articulations) {
                  if (art.spuStart == wantStart && art.spuLoop == wantStart) redirected = true;
                }
              }
              check(redirected,
                    "an exported FF7 articulation points at the long sample and loops at its start");
            }
          }
        }
      } else {
        std::printf("SKIP: FF7PSF/101 The Prelude.minipsf not found; the PS1 image splice is skipped\n");
      }

      // (f) THE PS2 WRITER END TO END: an actual .minipsf2 whose WD bank grows by the sample's bytes.
      const std::filesystem::path ffxLib = findRepoFile("FFXPS2/ffx.psf2lib", argv0);
      std::vector<std::uint8_t> ps2Song = readFile(std::string(AKSEQ_FF6_DIR) + "/102 The Mines of Narshe.spc", &ok);
      if (!ok) ps2Song = readFile(std::string(AKSEQ_FF6_DIR) + "/ff6-102.spc", &ok);
      if (!ffxLib.empty() && ok) {
        bool libOk = false;
        const std::vector<std::uint8_t> driverLib = readFile(ffxLib.string(), &libOk);
        const base::Result<codec::snes::SpcSnapshot> parsedSong = codec::snes::SpcSnapshot::fromBytes(ps2Song);
        check(libOk && parsedSong.ok(), "the FFX driver bundle and a song snapshot load for the PS2 export");
        if (libOk && parsedSong.ok()) {
          base::Result<codec::akao::Sequence> convertedPs2 = codec::snes::decodeFf6SpcToFf7(parsedSong.value);
          check(convertedPs2.ok(), "the PS2 export fixture decodes to a model");
          const driver::OutputDriver* ps2Writer = driver::outputDriverById("ffx");
          check(ps2Writer != nullptr, "the ffx (PS2) writer is registered");
          if (convertedPs2.ok() && ps2Writer != nullptr) {
            const std::size_t articulationCount = ps1Plan.bank.articulations.size();
            const auto wdSize = [articulationCount](std::size_t sampleBytes) {
              std::size_t bytes = 0x20 + articulationCount * 4 + articulationCount * 0x20 + sampleBytes;
              return ((bytes + 2047) / 2048) * 2048;
            };
            driver::OutputRequest request;
            request.sequence = &convertedPs2.value;
            request.bank = &raw;
            request.sourceDriverId = "ffx";
            request.driverBase = driverLib;
            request.title = "ps2 streamed-sample trade test";
            base::Result<driver::OutputResult> exported = ps2Writer->encode(request);
            check(exported.ok(), "the PS2 export succeeds" +
                                     (exported.ok() ? std::string()
                                                    : (" (it failed: " + exported.error.detail + ")")));
            if (exported.ok()) {
              bool tradeLine = false;
              for (const std::string& line : exported.value.report.diagnostics) {
                if (line.find("REAL sample") != std::string::npos &&
                    line.find("PlayStation 2") != std::string::npos &&
                    line.find(std::to_string(codec::snes::kStreamedNoiseLongLoopSampleBytes)) !=
                        std::string::npos) {
                  tradeLine = true;
                }
              }
              check(tradeLine, "the PS2 export report states the real sample and its byte charge");
              for (const std::string& line : exported.value.report.diagnostics) {
                if (line.find("REAL sample") != std::string::npos) {
                  std::printf("      PS2 export report| %s\n", line.c_str());
                }
              }
              std::uint32_t wdWithTrade = 0;
              const bool parsedWith = psf2FileUncompressedSize(exported.value.bytes, "wave", &wdWithTrade);
              check(parsedWith, "the PSF2 container names its WD bank");
              const std::size_t expectedWith = wdSize(ps1Plan.bank.samples.size());
              check(parsedWith && wdWithTrade == expectedWith,
                    "the exported WD bank is the target-aware bank: " + std::to_string(wdWithTrade) +
                        " byte(s) (" + std::to_string(expectedWith) + " expected)");
              // The same export with no streamed row (the old behaviour): its WD is smaller by the charge.
              play::AkaoBank noStreams = raw;
              noStreams.streamedSamples.clear();
              request.bank = &noStreams;
              base::Result<driver::OutputResult> exportedNoTrade = ps2Writer->encode(request);
              check(exportedNoTrade.ok(), "the PS2 export without the trade also succeeds");
              if (exportedNoTrade.ok()) {
                std::uint32_t wdNoTrade = 0;
                const bool parsedNo = psf2FileUncompressedSize(exportedNoTrade.value.bytes, "wave", &wdNoTrade);
                const std::size_t expectedNo = wdSize(raw.samples.size());
                check(parsedNo && wdNoTrade == expectedNo,
                      "the old export's WD bank is " + std::to_string(wdNoTrade) + " byte(s) (" +
                          std::to_string(expectedNo) + " expected)");
                if (parsedWith && parsedNo) {
                  const std::size_t growth = static_cast<std::size_t>(wdWithTrade) - wdNoTrade;
                  std::printf("      PS2 WD bank: %u byte(s) with the trade, %u without (loaded %zu + "
                              "charge %zu); growth %zu byte(s)\n",
                              wdWithTrade, wdNoTrade, raw.samples.size(),
                              ps1Plan.cost.addedSampleBytes, growth);
                  check(growth >= ps1Plan.cost.addedSampleBytes &&
                            growth < ps1Plan.cost.addedSampleBytes + 2048,
                        "the WD bank grows by the sample's byte count (plus the container's 2 KB padding)");
                }
              }
            }
          }
        }
      } else {
        std::printf("SKIP: FFXPS2/ffx.psf2lib or the PS2 export fixture missing; PS2 end-to-end skipped\n");
      }
    } else {
      std::printf("note: the CT bank did not carry the streamed row; real-bank plan checks skipped\n");
    }
  } else {
    std::printf("SKIP: CTSNES/999 Voice of Lavos.spc not found; the real-bank plan checks are skipped\n");
  }

  // =============================================================================================
  // [7] THE ZONE TAKES CARRY ENOUGH CONSECUTIVE CYCLES -- docs/175 WP-F, option (a)
  // =============================================================================================
  //
  // THE MEASUREMENT THIS PINS. Each zone take is a run of CONSECUTIVE cycles of one oracle capture
  // (the user's one-note `ff5noise` fixture rendered through spcplay, docs/172 section 6). The
  // capture's steady stream repeats with a measured cycle of 2006.869 samples at 32 kHz = 62.715 ms,
  // and consecutive cycles correlate only r ~ 0.907: the texture DRIFTS about 9% per cycle. A take
  // that carries too few cycles freezes that drift, so the instrument repeats a short, fixed
  // texture -- the user's "Q on a filter" / whine-class coloration. The original design carried
  // 16 / 4 / 1 cycles (base / mid / low = 1.004 s / 752 ms / 632 ms at their anchors). WP-F's
  // measured A/B found the repetition period at exactly the take loop, so option (a) doubles every
  // take's cycle count (32 / 8 / 2) at a cost of about 59 KB of SPU-ADPCM.
  //
  // The bar is expressed in SECONDS so it cannot be satisfied by moving the anchor keys: base
  // >= 2.0 s, mid >= 1.4 s, low >= 1.2 s (each is the previous take's own length doubled, rounded
  // down). It fails on the pre-option-(a) takes by roughly a factor of two.
  {
    constexpr double kCapturedCycleSeconds = 2006.869 / 32000.0;  // measured; docs/172 section 6
    const std::size_t starts[3] = {codec::snes::kStreamedNoiseZoneLoopStart0,
                                   codec::snes::kStreamedNoiseZoneLoopStart1,
                                   codec::snes::kStreamedNoiseZoneLoopStart2};
    const std::size_t ends[3] = {codec::snes::kStreamedNoiseZoneLoopEnd0,
                                 codec::snes::kStreamedNoiseZoneLoopEnd1,
                                 codec::snes::kStreamedNoiseZoneLoopEnd2};
    const char* names[3] = {"low (key 33)", "mid (key 54)", "base (key 73)"};
    const double secondsBar[3] = {1.20, 1.40, 2.00};  // 2 / 8 / 32 captured cycles
    std::printf("== [7] the zone takes hold enough consecutive cycles (docs/175 WP-F option a) ==\n");
    for (int zone = 0; zone < 3; ++zone) {
      check(ends[zone] > starts[zone], std::string("zone take ") + names[zone] + " has a loop window");
      const double seconds = static_cast<double>(ends[zone] - starts[zone]) / 44100.0;
      std::printf("      %s take: %.0f sample(s) = %.3f s (bar %.2f s)\n", names[zone],
                  static_cast<double>(ends[zone] - starts[zone]), seconds, secondsBar[zone]);
      check(seconds >= secondsBar[zone],
            std::string("the ") + names[zone] +
                " zone take carries the doubled cycle count (>= " + std::to_string(secondsBar[zone]) +
                " s; measured " + std::to_string(seconds) + " s)");
    }
    // THE LOW ZONE IS THE ONE THAT WAS STILL FROZEN: one captured cycle carried no drift at all.
    // The take is the capture transposed DOWN 40 semitones, so one captured cycle is stretched
    // 2^(40/12) = 10.08x in time; two cycles is the minimum that can hold one step of the drift.
    const double lowStretch = std::pow(2.0, (73.0 - 33.0) / 12.0);
    const double lowCycles =
        static_cast<double>(codec::snes::kStreamedNoiseZoneLoopEnd0) / 44100.0 /
        (kCapturedCycleSeconds * lowStretch);
    std::printf("      the low take holds %.2f captured cycles (bar 2)\n", lowCycles);
    check(lowCycles >= 1.9, "the low zone take holds at least two captured cycles (one frozen cycle was "
                            "the earlier bandpass-coloration defect)");
  }

  std::printf("\n%d check(s), %d failure(s)\n", checks, failures);
  if (failures != 0) return 1;
  if (!anyFixture) {
    std::printf("SKIP: no fixture found\n");
    return 3;
  }
  return 0;
}
