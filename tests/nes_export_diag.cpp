// DIAGNOSTIC - the NES bank the exporter splices, read back the way the splicer reads it.
//
// WHY: the exported PSF's record table is wrong for the deep voices. Measured independently (a Python
// reader of the flattened image): records 0..63 carry the pulse's pitch table, records 64..79 carry a
// table whose implied unity key is 48, and records 80..127 carry tables outside the sane window, so an
// AKAO reader validates only 80 of the 128 written records and program 96 (the kick) wraps to 16.
//
// This prints the bank BEFORE any splicing, so "the bank is wrong" and "the splice is wrong" cannot be
// confused. It is a diagnostic, not a test: run it by hand.
#include <cstdio>
#include <memory>

#include "akseq/codec/nes/nes_bank.h"
#include "akseq/play/akao_bank.h"

using akseq::codec::nes::NesBankVoiceSpec;
using akseq::codec::nes::NesVoiceKind;

int main() {
  constexpr int kReferencePeriod = 428;
  const std::array<NesBankVoiceSpec, 7> specs = {{
      {NesVoiceKind::Pulse12, "pulse12", kReferencePeriod, 60},
      {NesVoiceKind::Pulse25, "pulse25", kReferencePeriod, 60},
      {NesVoiceKind::Pulse50, "pulse50", kReferencePeriod, 60},
      {NesVoiceKind::Pulse75, "pulse75", kReferencePeriod, 60},
      {NesVoiceKind::Triangle, "triangle", kReferencePeriod, 60},
      {NesVoiceKind::NoisePlaceholder, "noise", 253, 69},
      {NesVoiceKind::Kick, "kick", 0, 24},
  }};
  const auto nes = akseq::codec::nes::buildNesBank(specs, 44100.0, 0x1000);
  auto bank = akseq::codec::nes::buildNesBankForImport(nes);
  std::printf("voices %zu, articulations %zu, programMap %zu\n", nes.voices.size(),
              bank->articulations.size(), bank->programMap.size());
  for (std::size_t i = 0; i < nes.voices.size(); ++i) {
    const auto& v = nes.voices[i];
    std::printf("  voice %zu  %-16s start 0x%06X loop 0x%06X unity %3d fine %+4d pcm %zu blocks %zu\n", i,
                v.name.c_str(), v.spuStart, v.spuLoop, v.unityKey, v.fineTuneCents, v.pcmSamples,
                v.blocks.size());
  }
  std::printf("programs:\n");
  for (int p : {0, 16, 32, 48, 64, 80, 88, 95, 96, 111, 112, 127}) {
    const std::size_t art = bank->articulationForProgram(p);
    const auto& a = bank->articulations[art];
    std::printf("  program %3d -> articulation %3zu  (%s) start 0x%06X unity %3d fine %+4d\n", p, art,
                bank->nameForArticulation(art).c_str(), a.spuStart, a.unityKey, a.fineTuneCents);
  }
  std::printf("base-pitch table per articulation (as the splice would write it):\n");
  for (std::size_t i = 0; i < bank->articulations.size(); ++i) {
    const auto table =
        akseq::play::basePitchTableFor(bank->articulations[i].unityKey,
                                       bank->articulations[i].fineTuneCents);
    std::printf("  art %3zu unity %3d : %08X %08X %08X ... %08X\n", i,
                bank->articulations[i].unityKey, table[0], table[1], table[2], table[11]);
  }
  return 0;
}
