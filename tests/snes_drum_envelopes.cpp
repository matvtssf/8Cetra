// snes_drum_envelopes -- the SMW and FF4 DRUM envelope accuracy gate (2027-01-02).
//
// THE USER'S REPORT. "Please audit the Super Mario World and Final Fantasy IV drivers for accuracy,
// there's something wrong with the drums, some of them sound like an ADSR is playing on them. Utilize
// the spcplay mcp to double check."
//
// TWO SEPARATE HARDWARE FACTS WERE WRONG, both of them turning a non-ADSR envelope into an ADSR:
//
// [1] SUPER MARIO WORLD (N-SPC Earlier): a percussion record is 6 bytes
//     `[SRCN, ADSR1, ADSR2, GAIN, pitchHi, pitchLo]` (docs/132 section 9.8.9 item 4). ADSR1 bit 7 clear
//     selects GAIN MODE and the 4th byte is the S-DSP GAIN register:
//       bit 7 clear -> DIRECT level, bits 6..0 = a CONSTANT level 0..127 (NOT a rate);
//       bit 7 set   -> decrease/increase mode, bits 4..0 = the rate.
//     The bank builder tested the bit backwards and read `gain & 0x1F` of DIRECT levels as a rate:
//     Star Road's records 0/5/6/8 ($7F direct) became a fast ADSR decay to silence, slots 7 ($30) and
//     the $70-like direct levels became slower decays, and $40 (direct half level) became rate 0 =
//     full-level hold (2x too loud). Measured on SMW 09 Star Road's drum voice: the old lane for the
//     $40 record was sustain 1.0 with no decay; hardware is a constant 64/127 = 0.5039.
//
// [2] FINAL FANTASY IV: the driver's `0xDC` program ends by clearing ADSR1; the voice then decays on
//     the S-DSP GAIN EXPONENTIAL decrease at the track's `0xDD` rate (docs/27, docs/45, docs/46).
//     `recordNoteEnvelope` records the level reached at the note's end, and the hub projection turned
//     that into a LINEAR ADSR decay from full to `to/from` over the note span. Measured against
//     spcplay on FF4 05 Prologue's crash (track 6, `$DD 13`, 190-tick note):
//        oracle 100 ms RMS: 0.0183 (0.0 s) -> 0.0089 (0.8 s) -> 0.0033 (1.6 s) -> 0.0009 (2.4 s)
//        old ours:          0.0176          -> 0.0151          -> 0.0114          -> 0.0078
//        new ours:          0.0165          -> 0.0083          -> 0.0038          -> 0.0018
//     The old linear ramp is the "ADSR" the user heard on the cymbal; the hardware decay is exponential.
//     The recorded target was also snapped to the driver's program-level vocabulary, which destroyed
//     the exponential ratio the hub has to recover; it is now the continuous level the exponential
//     actually reaches (Prologue 75 -> 2 over 190 ticks, not 75 -> 5).
//
// NOTE on the spcplay oracle: its solo channel output was only used as corroboration here (and the
// channel-to-voice map is not guaranteed for N-SPC), so the assertions below are on the chip-law
// values and on the app's own rendered envelope, not on a WAV file in the tree.
#include "akseq/chip/snes_gain.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/akao_snes_v1.h"
#include "akseq/codec/snes/ninspc_spc.h"
#include "akseq/codec/snes/snes_spc.h"
#include "akseq/hub/articulation_envelope.h"
#include "akseq/hub/snes_projection.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/sdsp_engine.h"
#include "akseq/play/session_build.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
namespace snes = akseq::codec::snes;
using akseq::codec::akao::Sequence;

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool ok, const std::string& what) {
  ++g_checks;
  if (!ok) {
    ++g_failures;
    std::printf("  FAIL: %s\n", what.c_str());
  } else {
    std::printf("  ok   %s\n", what.c_str());
  }
}

std::vector<std::uint8_t> readAll(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  return std::vector<std::uint8_t>{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

double rms(const std::vector<float>& x, std::size_t from, std::size_t to) {
  if (to <= from || to > x.size()) return 0.0;
  double sum = 0.0;
  for (std::size_t i = from; i < to; ++i) sum += static_cast<double>(x[i]) * x[i];
  return std::sqrt(sum / static_cast<double>(to - from));
}

}  // namespace

int main() {
  std::printf("snes_drum_envelopes: SMW + FF4 drum GAIN envelope accuracy\n");

  // ===========================================================================================
  // [1] SUPER MARIO WORLD -- direct GAIN levels are CONSTANT levels, not rates
  // ===========================================================================================
  const fs::path smwPath = fs::path(AKSEQ_SMW_DIR) / "09 Star Road.spc";
  if (!fs::exists(smwPath)) {
    std::printf("SKIP: no SMW fixture (%s)\n", smwPath.string().c_str());
    return 3;
  }
  std::printf("\n[1] SMW 09 Star Road: the GAIN-mode drum records\n");
  const std::vector<std::uint8_t> starBytes = readAll(smwPath);
  auto starDecoded = snes::decodeNinSpcSpc(starBytes);
  check(starDecoded.ok(), "Star Road decodes as an N-SPC Earlier snapshot");
  if (!starDecoded.ok()) {
    std::printf("snes_drum_envelopes: FAILED (%d/%d)\n", g_checks - g_failures, g_checks);
    return 1;
  }
  const snes::NinSpcSong& starSong = starDecoded.value;
  std::string starDetail;
  akseq::play::NinSpcBankMaps starMaps;
  auto starBank = akseq::play::buildNinSpcBankForImport(starBytes, starSong, &starMaps, &starDetail);
  check(starBank != nullptr && !starBank->empty(), "Star Road's drum bank builds (" + starDetail + ")");
  if (starBank == nullptr || starBank->empty()) return 1;

  std::size_t directRecords = 0;
  std::size_t directOk = 0;
  std::size_t adsrOk = 0;
  std::size_t gain30Checked = 0;
  for (std::size_t s = 0; s < starSong.percussionRecords.size(); ++s) {
    const auto& record = starSong.percussionRecords[s];
    if (!record.valid) continue;
    if (s >= starMaps.slotToArticulation.size() || starMaps.slotToArticulation[s] < 0 ||
        static_cast<std::size_t>(starMaps.slotToArticulation[s]) >= starBank->articulations.size()) {
      check(false, "drum slot " + std::to_string(s) + " maps to a bank row");
      continue;
    }
    const auto& art = starBank->articulations[static_cast<std::size_t>(starMaps.slotToArticulation[s])];
    if ((record.adsr1 & 0x80u) != 0u) {
      // ADSR mode: the row must carry the raw pair, and the hub lane is the S-DSP generator's simulation.
      const auto lane = akseq::hub::envelopeLaneForArticulation(art);
      const bool raw = !art.hasDriverGain && art.driverAdsr1 == record.adsr1 && art.driverAdsr2 == record.adsr2;
      const bool laneOk = !art.hasDriverGain && lane.attackSeconds > 0.0 && lane.sustainDecaySeconds >= 0.0;
      if (raw && laneOk) ++adsrOk;
      else check(false, "slot " + std::to_string(s) + " keeps its ADSR1/ADSR2 raw pair");
      continue;
    }
    ++directRecords;
    const auto lane = akseq::hub::envelopeLaneForArticulation(art);
    const double wantLevel = static_cast<double>(record.gain & 0x7Fu) / 127.0;
    // The exact S-DSP GAIN direct law: a CONSTANT level, no decay stage, no sustain decay, and no
    // ADSR-shaped ramp hidden in the field descriptor the Player/export path would read.
    const bool levelOk = std::fabs(lane.sustainLevel - wantLevel) < 1e-6;
    const bool noDecay = lane.decaySeconds == 0.0 && lane.sustainDecaySeconds == 0.0;
    const bool rawGain = art.hasDriverGain && art.driverGain == record.gain && art.driverAdsr1 == 0;
    const bool fallbackConstant = art.adsrFields[1] == 0 && art.adsrFields[2] <= 15;
    if ((record.gain & 0x80u) == 0u) {
      if (levelOk && noDecay && rawGain && fallbackConstant) {
        ++directOk;
      } else {
        check(false, "slot " + std::to_string(s) + " (GAIN direct $" + [](std::uint8_t v) {
          char b[8];
          std::snprintf(b, sizeof(b), "%02X", v);
          return std::string(b);
        }(record.gain) + "): constant level " + std::to_string(wantLevel) +
                         ", lane SL=" + std::to_string(lane.sustainLevel) + " D=" +
                         std::to_string(lane.decaySeconds) + " SD=" +
                         std::to_string(lane.sustainDecaySeconds) +
                         ", raw gain=" + (rawGain ? "yes" : "no") +
                         ", fallback decay field=" + std::to_string(art.adsrFields[1]));
      }
      if (record.gain == 0x30) {
        ++gain30Checked;
        check(std::fabs(lane.sustainLevel - 48.0 / 127.0) < 1e-6 && noDecay,
              "the $30 direct record ($30&$1F would be rate 16) is level 48/127 with NO ADSR decay");
      }
    }
  }
  check(directRecords >= 4, "Star Road has direct-GAIN drum records to check (" +
                                std::to_string(directRecords) + ")");
  check(directOk == directRecords, "every direct-GAIN drum record is a constant level (" +
                                       std::to_string(directOk) + "/" + std::to_string(directRecords) + ")");
  check(adsrOk >= 1, "the ADSR-mode drum record(s) still carry the raw ADSR pair (" +
                         std::to_string(adsrOk) + ")");
  check(gain30Checked >= 1, "the $30 direct record was present and checked");
  check(starSong.percussionRecords.size() > 1 && starSong.percussionRecords[1].gain == 0x40,
        "Star Road slot 1 is the hardware's $40 direct hi-hat");

  // ===========================================================================================
  // [2] FINAL FANTASY IV -- the 0xDC-end GAIN decay is EXPONENTIAL, and the model keeps its ratio
  // ===========================================================================================
  const fs::path ff4Path = fs::path(AKSEQ_FF4_DIR) / "05 Prologue.spc";
  if (!fs::exists(ff4Path)) {
    std::printf("SKIP: no FF4 fixture (%s)\n", ff4Path.string().c_str());
    return g_failures == 0 ? 3 : 1;
  }
  std::printf("\n[2] FF4 05 Prologue: the crash cymbal's GAIN decay\n");
  const std::vector<std::uint8_t> ff4Bytes = readAll(ff4Path);
  std::string ff4Detail;
  auto ff4Bank = akseq::play::buildFf4SpcBankForImport(ff4Bytes, &ff4Detail);
  check(ff4Bank != nullptr && !ff4Bank->empty(), "Prologue's snapshot bank builds (" + ff4Detail + ")");
  if (ff4Bank == nullptr || ff4Bank->empty()) return 1;
  snes::SnesConvertOptions ff4Options{};
  ff4Options.replaceSoundbank = true;
  ff4Options.songId = 1;
  auto ff4Decoded = snes::decodeSpcToFf7(ff4Bytes, ff4Options);
  check(ff4Decoded.ok(), "Prologue decodes through the FF4 converter");
  if (!ff4Decoded.ok()) return 1;
  const Sequence& seq = ff4Decoded.value;
  check(seq.driverExpressionDecaysExponential,
        "the model states the decay is exponential (Player interpolation is geometric, not linear)");

  // The hub projection carries the tempo map and the decay lane.
  akseq::hub::SnesProjectionOptions projOpts;
  projOpts.sourceDriver = "ff4";
  projOpts.sourceName = "Final Fantasy IV";
  const akseq::hub::SnesProjectionResult projected =
      akseq::hub::projectSnesSequence(seq, ff4Bank.get(), projOpts);
  const auto& score = projected.score;
  auto bpmAt = [&score](std::int32_t tick) {
    double bpm = 120.0;
    for (const auto& point : score.timing.tempoMap) {
      if (point.tick > tick) break;
      if (point.bpm > 0.0) bpm = point.bpm;
    }
    return bpm;
  };
  const std::int32_t ppqn = score.timing.ticksPerQuarter > 0 ? score.timing.ticksPerQuarter : 48;

  const Sequence::DriverExpressionDecay* crashDecay = nullptr;
  for (const auto& decay : seq.driverExpressionDecays) {
    if (decay.track == 6 && decay.tick == 0 && decay.from > decay.to && decay.to > 0 && decay.length == 190) {
      crashDecay = &decay;
      break;
    }
  }
  check(crashDecay != nullptr, "Prologue track 6 tick 0 records the 190-tick crash decay");
  double expectedSpanSeconds = 0.0;
  double expectedSustainDecay = 0.0;
  if (crashDecay != nullptr) {
    check(crashDecay->from == 75 && crashDecay->to == 2,
          "the recorded end level is the continuous exponential level (75 -> 2), not a snapped program step (75 -> 5)");
    expectedSpanSeconds = static_cast<double>(crashDecay->length) * 60.0 / (bpmAt(crashDecay->tick) * ppqn);
    const double ratio = std::log(static_cast<double>(crashDecay->from) / static_cast<double>(crashDecay->to));
    const double tau = expectedSpanSeconds / ratio;
    const double expectedTau =
        akseq::chip::snes::gainDecayToSilenceMs(13) / 1000.0 / std::log(1000.0);  // track 6's $DD 13
    check(std::fabs(tau - expectedTau) / expectedTau < 0.05,
          "the 75:2 ratio over 190 ticks recovers GAIN rate 13's time constant (" +
              std::to_string(tau) + " vs " + std::to_string(expectedTau) + " s)");
    expectedSustainDecay = expectedSpanSeconds * std::log(1000.0) / ratio;
  }
  check(score.tracks.size() > 6, "the hub projection has track 6");
  if (score.tracks.size() > 6) {
    bool exponentialLane = false;
    bool linearAdsrLane = false;
    for (const auto& lane : score.tracks[6].envelopes) {
      if (lane.tick != 0) continue;
      if (lane.sustainLevel == 1.0 && lane.decaySeconds == 0.0 && lane.sustainDecaySeconds > 0.0) {
        exponentialLane = true;
        check(std::fabs(lane.sustainDecaySeconds - expectedSustainDecay) < 1e-6,
              "the projected lane's -60 dB time matches the recorded exponential ratio (" +
                  std::to_string(lane.sustainDecaySeconds) + " s)");
      }
      if (lane.decaySeconds > 1.0 && lane.sustainLevel < 0.9) linearAdsrLane = true;
    }
    check(exponentialLane, "the crash lane is an exponential sustain decay from full level");
    check(!linearAdsrLane, "no lane at tick 0 is the old linear ADSR decay to 2/75");
  }

  // [3] THE APP'S OWN SESSION ENGINE: render the crash track and measure the decay shape. A linear
  //     ramp keeps 0.5+ of the initial RMS at 2 s; the exponential reaches ~0.15 (oracle ~0.11).
  std::printf("\n[3] the session engine's rendered crash decay (track 6 solo)\n");
  const auto snapshot = snes::SpcSnapshot::fromBytes(ff4Bytes);
  if (!snapshot.ok()) {
    check(false, "Prologue's SPC snapshot parses");
    return 1;
  }
  const auto aram = snapshot.value.aram();
  const auto dsp = snapshot.value.dsp();
  akseq::play::SdspSessionRequest request;
  request.plan.document = &seq;
  request.plan.bank = ff4Bank.get();
  request.plan.sourceDriverId = "ff4";
  request.plan.requireTempo = false;
  request.targetDriverId = "ff4";
  request.sampleRate = 44100.0;
  request.material.aram.assign(aram.begin(), aram.end());
  request.material.directoryPage = static_cast<int>(snapshot.value.dspReg(0x5D));
  request.material.dspRegisters.assign(dsp.begin(), dsp.end());
  akseq::play::SdspSessionBuild build = akseq::play::buildSdspSession(request);
  check(build.renderer != nullptr, "the session engine builds for Prologue (" +
                                       (build.refusal.empty() ? build.summary : build.refusal) + ")");
  if (build.renderer != nullptr) {
    if (auto* engine = dynamic_cast<akseq::play::SdspRenderer*>(build.renderer.get())) {
      std::uint32_t mute = 0;
      for (std::size_t t = 0; t < build.plan.tracks.size() && t < 32; ++t) {
        if (t != 6) mute |= (1u << t);
      }
      engine->setMutedTracks(mute);
    }
    constexpr std::size_t kChunk = 4410;  // 0.1 s at 44.1 kHz
    const int chunks = 32;                // 3.2 s
    std::vector<float> left(kChunk, 0.0f), right(kChunk, 0.0f);
    std::vector<float> mono;
    mono.reserve(static_cast<std::size_t>(chunks) * kChunk);
    for (int c = 0; c < chunks; ++c) {
      std::fill(left.begin(), left.end(), 0.0f);
      std::fill(right.begin(), right.end(), 0.0f);
      build.renderer->render(left.data(), right.data(), kChunk);
      for (std::size_t i = 0; i < kChunk; ++i) mono.push_back(0.5f * (left[i] + right[i]));
    }
    const double early = rms(mono, 0, 8820);                    // 0.0..0.2 s
    const double late = rms(mono, 44100 * 2, 44100 * 2 + 8820);  // 2.0..2.2 s
    const double ratio = early > 1e-9 ? late / early : 0.0;
    std::printf("  rendered crash RMS 0.0-0.2 s %.5f, 2.0-2.2 s %.5f, ratio %.3f\n", early, late, ratio);
    check(early > 0.002, "the crash track renders audible early energy");
    check(ratio < 0.30, "at 2 s the crash has decayed exponentially (ratio " + std::to_string(ratio) +
                            " < 0.30; linear ADSR was ~0.54, spcplay ~0.11)");
  }

  std::printf("\nsnes_drum_envelopes: %d check(s), %d failure(s)\n", g_checks, g_failures);
  if (g_failures != 0) {
    std::printf("snes_drum_envelopes: FAILED\n");
    return 1;
  }
  std::printf("snes_drum_envelopes: PASS\n");
  return 0;
}
