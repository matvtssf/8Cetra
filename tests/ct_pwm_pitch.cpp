// docs/175 WP-I: Chrono Trigger's resident PWM pulse row (instrument 16) must sound at the hardware's
// pitch. This is a MEASURED pin, not a preference.
//
// THE DEFECT. `appendCtPwmPulseRow` (core/src/play/snes_auto_bank.cpp) sets the row's trim to key 72 /
// +77 cents from the 2026-10-27 S-DSP trace (register 4280 at model key 72 = +76.5 cents above the
// pulse's own recorded rate), and that trim is right. But the row is STORED at 56,000 Hz (a 112-sample
// loop = 2 ms, the clean PSX-block encoding) while the model plays rows at 44,100-Hz semantics, and the
// trim did not carry the stored-rate fold every other row carries (`rateTuningShift`). So the loop
// played 44,100/112 = 393.75 Hz at unity where the row intends 500 Hz -- exactly the 56,000/44,100
// shift, 413.5 cents flat.
//
// MEASURED 2026-11-12 against the spcplay oracle (docs/175 WP-I progress log): CTSNES/`308 Undersea
// Palace.spc` channel-1 solo vs our track-0 render, same-instant f0 (autocorrelation over 25-4000 Hz)
// gave a CONSTANT -405..-416 cents across every matched note (median -406 over 52 rows); a constant
// ratio, not an interval error, is the signature of a rate/tuning fold that was dropped. The user's
// report is "Undersea Palace's PWM pitch is off".
//
// THE INVARIANT THIS PINS: at model key 72 the row must sound 500 * 4280/4096 = 522.46 Hz, because the
// hardware's pitch register is 4280 at that key (the trace) and the pulse's recorded rate is 500 Hz
// (56,000 / 112). The second check pins the law behind it: the row's sounding trim must equal the
// measured +77 cents PLUS 12*log2(storedRateHz/44100) -- the same fold ff6_tuning/ff5_bank assert for
// every other articulation.
//
// FIXTURES: CTSNES/*.spc. Without them this exits 3 (SKIP) rather than passing vacuously.
#include "akseq/codec/snes/snes_spc.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/loop_alignment.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#ifndef AKSEQ_CTSNES_DIR
#define AKSEQ_CTSNES_DIR "CTSNES"
#endif

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool ok, const std::string& what) {
  ++g_checks;
  if (ok) {
    std::printf("  ok    %s\n", what.c_str());
    return;
  }
  ++g_failures;
  std::printf("  FAIL  %s\n", what.c_str());
}

std::vector<std::uint8_t> readFile(const std::string& path, bool* ok) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    *ok = false;
    return {};
  }
  *ok = true;
  return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(in)),
                                   std::istreambuf_iterator<char>());
}

}  // namespace

int main() {
  namespace play = akseq::play;
  namespace snes = akseq::codec::snes;

  const std::string dir = AKSEQ_CTSNES_DIR;
  if (!std::filesystem::exists(dir)) {
    std::printf("SKIP: no CTSNES fixtures at %s\n", dir.c_str());
    return 3;
  }

  // The row is in every CT music snapshot (the driver keeps it resident); two different songs prove the
  // pin is not a property of one file.
  const char* const kFixtures[] = {"308 Undersea Palace.spc", "313 World Revolution.spc"};
  int ran = 0;
  for (const char* name : kFixtures) {
    const std::string path = dir + "/" + name;
    bool ok = false;
    const std::vector<std::uint8_t> bytes = readFile(path, &ok);
    if (!ok) {
      std::printf("  (skipping %s: not present)\n", name);
      continue;
    }
    const auto snapshot = snes::SpcSnapshot::fromBytes(bytes);
    check(snapshot.ok(), std::string(name) + ": parses as an .spc snapshot");
    if (!snapshot.ok()) continue;

    std::string detail;
    const std::shared_ptr<const play::AkaoBank> bank = play::buildSnesSpcSlotBankForImport(bytes, &detail);
    check(bank != nullptr, std::string(name) + ": the slot bank builds (" + detail + ")");
    if (bank == nullptr) continue;
    ++ran;

    // The PWM row is the one whose DIR slot is 16 (instrument 16) and whose PCM was synthesised at
    // 56,000 Hz. Locating it by those two recorded facts, not by its display name (the name is the
    // user's to edit).
    std::size_t index = bank->articulationCount();
    for (std::size_t i = 0; i < bank->articulationCount(); ++i) {
      if (bank->articulations[i].sourceDirSlot == 16 && bank->articulations[i].storedRateHz == 56000u) {
        index = i;
        break;
      }
    }
    check(index < bank->articulationCount(), std::string(name) + ": the PWM row is present (DIR slot 16)");
    if (index >= bank->articulationCount()) continue;
    const play::AkaoArticulation& art = bank->articulations[index];
    const bool hasPulse = bank->pwmPulse.has_value();
    check(hasPulse, std::string(name) + ": the bank carries the PWM animation law");
    if (hasPulse) {
      const play::AkaoBank::PwmPulse& pulse = *bank->pwmPulse;
      // Five PSX blocks: one silent attack block + four loop blocks of 28 samples = 112.
      const std::size_t loopSamples = pulse.frames.empty() ? 0u
                                                           : (pulse.frames.front().size() / 16u - 1u) * 28u;
      check(loopSamples == 112u,
            std::string(name) + ": the animated loop is 112 samples (2 ms at the row's 56,000 Hz); got " +
                std::to_string(loopSamples));
      if (loopSamples != 0u) {
        // THE MODEL'S PLAYBACK: a PSX-semantics row plays at the player's output rate (44,100 Hz) scaled
        // by its sounding pitch offset, which is (key - unityKey) semitones + fineTuneCents.
        constexpr double kModelRateHz = 44100.0;
        const double baseHz = kModelRateHz / static_cast<double>(loopSamples);
        const double cents = static_cast<double>((72 - art.unityKey) * 100 + art.fineTuneCents);
        const double hz = baseHz * std::pow(2.0, cents / 1200.0);
        // The hardware: pitch register 4280 at model key 72 over the pulse's recorded 500 Hz.
        const double wantHz = 500.0 * 4280.0 / 4096.0;
        const double errCents = 1200.0 * std::log2(hz / wantHz);
        char buf[512];
        std::snprintf(buf, sizeof buf,
                      "%s: the PWM row sounds the hardware's pitch at model key 72 (want %.2f Hz, got "
                      "%.2f Hz = %+.1f cents; row key %d %+d cents)",
                      name, wantHz, hz, errCents, art.unityKey, art.fineTuneCents);
        check(std::fabs(errCents) <= 10.0, buf);

        // THE LAW, NOT A MAGIC PAIR: the trim is the measured +77 cents plus the stored-rate fold the
        // rest of the bank uses (rateTuningShift: 12*log2(56000/44100) = 413.5 cents).
        const double foldCents =
            1200.0 * std::log2(static_cast<double>(art.storedRateHz) / kModelRateHz);
        const double wantCents = 77.0 + foldCents;
        std::snprintf(buf, sizeof buf,
                      "%s: the PWM row's trim is the measured +77 cents plus the 56,000 Hz stored-rate "
                      "fold (want %.1f cents, got %.0f cents)",
                      name, wantCents, cents);
        check(std::fabs(cents - wantCents) <= 3.0, buf);
      }
    }
  }

  if (ran == 0) {
    std::printf("SKIP: no CT PWM fixtures present\n");
    return 3;
  }
  std::printf("ct_pwm_pitch: %d check(s), %d failure(s)\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
