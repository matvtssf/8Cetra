// tests/pwm_ui_settings.cpp — verify PWM Pulse UI settings and Player/Playback persistence (WP-I)
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/player.h"
#include "akseq/project/project_file.h"

#include <cmath>
#include <iostream>

int main() {
  using namespace akseq;

  // 1. Verify Player's PwmPulse settings mutation
  codec::akao::Sequence seq;
  seq.length = 1000;
  seq.tracks.resize(1);

  play::PlayerOptions opts;
  play::AkaoBank bank;
  play::AkaoBank::PwmPulse pulse;
  pulse.startAddress = 0x1000;
  pulse.loopAddress = 0x1010;
  pulse.dutyMin = 0.5;
  pulse.dutyMax = 0.95;
  pulse.lfoHz = 3.0;
  pulse.updateHz = 60.0;
  pulse.frames.resize(5);
  for (int i = 0; i < 5; ++i) {
    pulse.frames[i].assign(32, static_cast<std::uint8_t>(i));
  }
  bank.pwmPulse = pulse;
  play::AkaoArticulation art;
  art.spuStart = 0x1000;
  art.spuLoop = 0x1010;
  bank.articulations.push_back(art);
  bank.samples.assign(128, 0);
  auto sharedBank = std::make_shared<play::AkaoBank>(bank);
  opts.bank = sharedBank;

  play::Player player(seq, opts);
  if (!player.pwmPulse().has_value()) {
    std::cerr << "FAIL: Player should have pwmPulse loaded from bank" << std::endl;
    return 1;
  }

  // Mutate settings through setPwmPulseSettings
  player.setPwmPulseSettings(0.25, 0.75, 5.5, 30.0);
  const auto& modified = *player.pwmPulse();
  if (std::abs(modified.dutyMin - 0.25) > 1e-6 ||
      std::abs(modified.dutyMax - 0.75) > 1e-6 ||
      std::abs(modified.lfoHz - 5.5) > 1e-6 ||
      std::abs(modified.updateHz - 30.0) > 1e-6) {
    std::cerr << "FAIL: Player setPwmPulseSettings did not update values" << std::endl;
    return 1;
  }

  // 2. Verify project roundtrip persistence of modified PWM settings
  bank.pwmPulse = modified;
  project::Project proj;
  proj.sequence = seq;
  proj.bank = bank;

  const std::string testFile = "test_pwm_roundtrip.8CT";
  std::string err;
  auto saved = project::saveProject(testFile, proj, &err);
  if (!saved.has_value()) {
    std::cerr << "FAIL: saveProject failed: " << err << std::endl;
    return 1;
  }

  auto loaded = project::loadProject(testFile, &err);
  if (!loaded.has_value()) {
    std::cerr << "FAIL: loadProject failed: " << err << std::endl;
    return 1;
  }

  if (!loaded->bank.pwmPulse.has_value()) {
    std::cerr << "FAIL: loaded project missing pwmPulse" << std::endl;
    return 1;
  }

  const auto& roundtripPulse = *loaded->bank.pwmPulse;
  if (std::abs(roundtripPulse.dutyMin - 0.25) > 1e-6 ||
      std::abs(roundtripPulse.dutyMax - 0.75) > 1e-6 ||
      std::abs(roundtripPulse.lfoHz - 5.5) > 1e-6 ||
      std::abs(roundtripPulse.updateHz - 30.0) > 1e-6) {
    std::cerr << "FAIL: Roundtrip PWM pulse settings do not match expected modified values" << std::endl;
    return 1;
  }

  std::cout << "PASS: PWM UI settings & persistence verified" << std::endl;
  return 0;
}
