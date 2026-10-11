// DIAGNOSTIC - the NES bank the EXPORTER splices, built exactly as `ui/shell.cpp` builds it.
//
// `nes_export_diag` builds a 7-voice bank, which is not what the app plays: the app adds the sixteen
// white noise codes, the sixteen periodic ones and the kick (39 voices). Program -> articulation and the
// driver's pitch depend on that full list, so the measurement has to be of the same bank.
#include <cstdio>
#include <memory>

#include "akseq/codec/nes/nes_bank.h"
#include "akseq/play/akao_bank.h"

using akseq::codec::nes::NesBankVoiceSpec;
using akseq::codec::nes::NesVoiceKind;
using akseq::codec::nes::NesVoiceIndex;

namespace {

// The table the splice writes, read back the way `AkaoBank::readArticulation` does: entry c is the rate
// for the C of the octave containing note c, and the driver plays `table[key % 12] >> (6 - key / 12)`.
std::uint16_t driverPitch(const akseq::play::AkaoBank& bank, std::size_t art, int key) {
  const auto table = akseq::play::basePitchTableFor(bank.articulations[art].unityKey,
                                                    bank.articulations[art].fineTuneCents);
  const std::uint32_t value = table[static_cast<std::size_t>(key % 12)];
  const int octave = key / 12;
  const std::uint32_t pitch = octave >= 6 ? value << (octave - 6) : value >> (6 - octave);
  return static_cast<std::uint16_t>(pitch);
}

}  // namespace

int main() {
  constexpr int kReferencePeriod = 428;
  std::vector<NesBankVoiceSpec> specs = {
      {NesVoiceKind::Pulse12, "pulse12", kReferencePeriod, 60},
      {NesVoiceKind::Pulse25, "pulse25", kReferencePeriod, 60},
      {NesVoiceKind::Pulse50, "pulse50", kReferencePeriod, 60},
      {NesVoiceKind::Pulse75, "pulse75", kReferencePeriod, 60},
      {NesVoiceKind::Triangle, "triangle", kReferencePeriod, 60},
      {NesVoiceKind::NoisePlaceholder, "noise", 253, 69},
  };
  for (int code = 0; code < 16; ++code) {
    specs.push_back({NesVoiceKind::NoiseCode, "noise" + std::to_string(code), code,
                     akseq::codec::nes::kNesDrumKey + code});
  }
  for (int code = 0; code < 16; ++code) {
    specs.push_back({NesVoiceKind::NoiseCodePeriodic, "noiseP" + std::to_string(code), code,
                     akseq::codec::nes::kNesDrumKey + code});
  }
  specs.push_back({NesVoiceKind::Kick, "kick", 0, akseq::codec::nes::kNesDrumKey});

  const auto nes = akseq::codec::nes::buildNesBank(specs, 44100.0, 0x1000);
  auto bank = akseq::codec::nes::buildNesBankForImport(nes);
  std::printf("voices %zu, articulations %zu\n", nes.voices.size(), bank->articulations.size());
  std::printf("the key whose DRIVER pitch is unity (0x1000), per articulation:\n");
  for (std::size_t art = 0; art < bank->articulations.size(); ++art) {
    std::vector<int> keys;
    for (int key = 0; key < 128; ++key) {
      if (driverPitch(*bank, art, key) == 0x1000) keys.push_back(key);
    }
    std::printf("  art %2zu (%-10s) unity %3d : ", art, bank->nameForArticulation(art).c_str(),
                bank->articulations[art].unityKey);
    if (keys.empty()) {
      std::printf("NONE\n");
    } else {
      for (int k : keys) std::printf("%d ", k);
      std::printf("\n");
    }
  }
  // What the SEQUENCE currently sends for each noise code, and what the driver does with it.
  std::printf("program -> articulation -> driver pitch at the current carrier key\n");
  for (int code = 0; code < 16; ++code) {
    const int program = akseq::codec::nes::nesProgramNumber(NesVoiceIndex::Noise, code);
    const std::size_t art = bank->articulationForProgram(program);
    const int carrier = akseq::codec::nes::kNesDrumKey + code;
    std::printf("  code %2d program %3d art %2zu carrier key %2d -> driver 0x%04X  (%s)\n", code,
                program, art, carrier, driverPitch(*bank, art, carrier),
                driverPitch(*bank, art, carrier) == 0x1000 ? "unity" : "WRONG");
  }
  return 0;
}
