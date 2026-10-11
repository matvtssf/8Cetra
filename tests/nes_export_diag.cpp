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

  // PLAYER VS DRIVER, ON THE SAME RECORD. The app plays the bank through `AkaoBank::pitchFor`; the
  // export goes to the FF7 driver, which computes `table[key % 12] * 2^(key/12 - 6)` (integer shift).
  // Unity - 0x1000 at 44100 Hz - is the drum's own rate, so this table is how "the exported kick's pitch
  // does not match the sequencer" becomes a number.
  std::printf("kick/noise rate: app pitchFor vs driver shift (unity 0x1000 = the sample's own rate)\n");
  for (int program : {24, 36, 48, 80, 84, 88, 91, 96}) {
    const std::size_t art = bank->articulationForProgram(program);
    const auto& a = bank->articulations[art];
    const auto table = akseq::play::basePitchTableFor(a.unityKey, a.fineTuneCents);
    for (int key : {24, 36}) {
      const std::uint16_t app = bank->pitchFor(key, art, 44100);
      const int octave = key / 12;
      std::int64_t driver = static_cast<std::int64_t>(table[static_cast<std::size_t>(key % 12)]);
      driver = octave >= 6 ? driver << (octave - 6) : driver >> (6 - octave);
      std::printf("  program %3d (%-8s) unity %3d key %2d : app 0x%04X  driver 0x%04llX\n", program,
                  bank->nameForArticulation(art).c_str(), a.unityKey, key, app,
                  static_cast<unsigned long long>(driver));
    }
  }
  return 0;
}
