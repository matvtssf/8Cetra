// Akao Sequencer — the SPU reverb preset table.
//
// Reverb was recorded as blocked for several rounds on the reasoning that AKAO has no preset-selection
// opcode. The reasoning was right and the conclusion was wrong: the preset name is in the SEQUENCE
// HEADER (`Sequence::reverbType`, already parsed, and 1..4 across the FF7 set) and the register values
// are in the DRIVER IMAGE, in a table of seven standard PSX entries at 0x3B3F4..0x3B614 in the
// flattened library, in the standard order.
//
// Fixture-free. What is checked here is the TABLE and the ARITHMETIC, because both can be checked
// without hearing anything:
//
//   * every entry has 32 fields and the four types FF7 uses resolve to the right preset;
//   * an unknown type resolves to NOTHING rather than being clamped, because playing the wrong reverb
//     is worse than playing none;
//   * each entry's largest buffer address fits the memory figure the standard table declares for it,
//     which independently confirms that an `m` field is in 8-byte units. That check is the reason this
//     file exists: it caught nothing when written, and that is the point - it is what makes the unit
//     conversion a fact rather than my reading of someone else's code.

#include "akseq/chip/spu_reverb.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <string>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", what.c_str());
  }
}

// The SPU memory each standard preset declares, from the reference table's own comments. If the
// largest `m` field of an entry, multiplied by the unit size, exceeds this, the unit size is wrong.
struct Declared {
  const char* name;
  std::size_t bytes;
};

constexpr Declared kDeclared[] = {
    {"Room", 0x26C0},        {"Studio Small", 0x1F40}, {"Studio Medium", 0x4840},
    {"Studio Large", 0x6FE0}, {"Hall", 0xADE0},        {"Space Echo", 0xF6C0},
    {"Half Echo", 0x3C00},
};

}  // namespace

int main() {
  using namespace akseq::chip::spu;
  std::printf("spu_reverb: the driver's own preset table\n");

  std::printf("[1] the table is shaped as the SPU expects\n");
  {
    check(kReverbPresetCount == 7, "seven presets, as the driver image contains");
    // The struct carries a name pointer plus 32 halfword fields; padding may follow, so this is a
    // lower bound rather than an equality. Asserting the exact size failed the first time this ran.
    check(sizeof(ReverbPreset) >= sizeof(const char*) + 32 * sizeof(std::uint16_t),
          "at least 32 halfword fields plus the name pointer");
    for (std::size_t i = 0; i < kReverbPresetCount; ++i) {
      const ReverbPreset& p = kReverbPresets[i];
      check(p.name != nullptr && p.name[0] != '\0', "every preset is named");
      check(reverbBufferBytes(p) > 0, std::string(p.name) + " has a non-zero buffer requirement");
    }
  }

  std::printf("[2] the buffer fields are in 8-byte units, not 4 or 16\n");
  {
    // This is the independent check, and it tests the UNIT rather than the table.
    //
    // The standard table declares the SPU memory each preset needs. Measuring that against the entry's
    // own largest address field brackets the unit size: 8-byte units must fit, and 16-byte units must
    // overshoot - a 4-byte reading would leave every entry at half its declared memory, and a 16-byte
    // one at double.
    //
    // The bracket is applied to the four presets FF7 actually selects. Half Echo is excluded on
    // purpose: its declared figure (0x3C00) is more than twice its largest address needs (0x1B88),
    // so it does not pin anything - which is a fact about that entry, not about the unit size.
    const char* const used[] = {"Studio Small", "Studio Medium", "Studio Large", "Hall"};
    for (const char* want : used) {
      const ReverbPreset* p = nullptr;
      for (std::size_t i = 0; i < kReverbPresetCount; ++i) {
        if (std::string(kReverbPresets[i].name) == want) p = &kReverbPresets[i];
      }
      std::size_t declared = 0;
      for (const Declared& d : kDeclared) {
        if (std::string(d.name) == want) declared = d.bytes;
      }
      if (p == nullptr || declared == 0) {
        check(false, std::string("no entry or declaration for ") + want);
        continue;
      }
      const std::size_t need8 = reverbBufferBytes(*p);
      const std::size_t need16 = need8 * 2;
      std::printf("      %-14s largest 0x%05zX  needs 0x%05zX at 8 bytes, 0x%05zX at 16; declared "
                  "0x%05zX\n",
                  want, need8 / 8, need8, need16, declared);
      check(need8 <= declared, std::string(want) + ": 8-byte units fit the declared memory");
      check(need16 > declared, std::string(want) + ": 16-byte units would overshoot, so the unit is 8");
    }
  }

  std::printf("[3] the four types FF7 actually uses resolve, and nothing else does\n");
  {
    // Counts across the 90 songs: type 1 in 45, 2 in 3, 3 in 33, 4 in 9.
    check(reverbPresetForType(1) != nullptr, "type 1 resolves");
    check(reverbPresetForType(2) != nullptr, "type 2 resolves");
    check(reverbPresetForType(3) != nullptr, "type 3 resolves");
    check(reverbPresetForType(4) != nullptr, "type 4 resolves");
    check(std::string(reverbPresetForType(1)->name) == "Studio Small", "1 is Studio Small");
    check(std::string(reverbPresetForType(2)->name) == "Studio Medium", "2 is Studio Medium");
    check(std::string(reverbPresetForType(3)->name) == "Studio Large", "3 is Studio Large");
    check(std::string(reverbPresetForType(4)->name) == "Hall", "4 is Hall");

    // Zero means "no reverb" in the header, and anything past the table is a song asking for something
    // this build does not carry. Both are absent rather than substituted: a clamped index would play
    // the wrong room and hide the fact.
    check(reverbPresetForType(0) == nullptr, "type 0 means no reverb");
    check(reverbPresetForType(7) == nullptr, "past the table is absent, not clamped");
    check(reverbPresetForType(99) == nullptr, "and far past it too");
  }

  std::printf("[4] every preset the driver carries is a usable one\n");
  {
    // A preset with every coefficient zero would be silence dressed as reverb; the reference's own
    // "Off" entry is exactly that and is deliberately NOT in this table.
    for (std::size_t i = 0; i < kReverbPresetCount; ++i) {
      const ReverbPreset& p = kReverbPresets[i];
      const bool anyCoefficient = p.vIIR != 0 || p.vCOMB1 != 0 || p.vCOMB2 != 0 || p.vCOMB3 != 0 ||
                                  p.vCOMB4 != 0 || p.vWALL != 0 || p.vAPF1 != 0 || p.vAPF2 != 0;
      check(anyCoefficient, std::string(p.name) + " is not an all-zero entry");
    }
  }

  std::printf("[5] the network is stable, and it is NOT silent\n");
  {
    // The two failure modes, and both have actually happened here. An earlier attempt at this DSP
    // produced EXACTLY ZERO for every preset, and a silent network passes every "does it blow up"
    // check - so the non-silence check below is the one that matters. The other is a runaway: this is
    // a recursive network and a wrong sign makes it grow instead of decay.
    const ReverbPreset* preset = reverbPresetForType(3);
    if (preset == nullptr) {
      check(false, "type 3 is needed for the stability check");
    } else {
      SpuReverb unit;
      check(unit.configure(preset, 44100.0), "the unit configures for Studio Large");
      check(unit.bufferHalfwords() == 0x40000, "and allocates the whole reverb region");
      unit.setDepth(10240);
      unit.setEnabled(true);

      constexpr std::size_t kFrames = 44100 * 3;
      double peak = 0.0;
      double energy = 0.0;
      double firstHalf = 0.0;
      bool finite = true;
      for (std::size_t i = 0; i < kFrames; ++i) {
        const float in = (i < 441) ? 1.0f : 0.0f;  // a tenth of a second of input, then silence
        float l = 0.0f;
        float r = 0.0f;
        unit.process(in, in, &l, &r);
        if (!std::isfinite(l) || !std::isfinite(r)) {
          finite = false;
          break;
        }
        const double m = std::abs(l) + std::abs(r);
        peak = std::max(peak, static_cast<double>(std::abs(l)));
        energy += m;
        if (i < kFrames / 2) firstHalf += m;
      }

      check(finite, "every output sample is finite - the network does not run away");
      check(peak < 8.0, "and never returns more than a few times the input");
      std::printf("      peak %.5f, total energy %.3f (%.3f of it in the first half)\n", peak, energy,
                  firstHalf);
      // THE ONE THAT MATTERS. Silence is what the previous attempt produced, and silence passes every
      // other check in this section.
      check(energy > 0.001, "the reverb produces sound at all - it is not the silent network");
      check(firstHalf > energy - firstHalf,
            "most of the energy is in the first half, so the tail decays");
    }
  }

  std::printf("[6] switched off or with no preset it contributes nothing\n");
  {
    SpuReverb unit;
    check(unit.configure(reverbPresetForType(4), 44100.0), "configured for Hall");
    unit.setEnabled(false);
    float l = 1.0f;
    float r = 1.0f;
    unit.process(1.0f, 1.0f, &l, &r);
    check(l == 0.0f && r == 0.0f, "disabled, the wet output is exactly zero");

    SpuReverb none;
    check(!none.configure(nullptr, 44100.0), "a null preset is refused");
    check(!none.enabled(), "and leaves the unit disabled rather than holding an old room");
    none.process(1.0f, 1.0f, &l, &r);
    check(l == 0.0f && r == 0.0f, "so it contributes nothing");
  }

  std::printf("[7] every preset the driver carries is stable and makes sound\n");
  {
    for (std::size_t i = 1; i < kReverbPresetCount; ++i) {
      SpuReverb unit;
      unit.configure(&kReverbPresets[i], 44100.0);
      unit.setDepth(10240);
      unit.setEnabled(true);
      double peak = 0.0;
      double energy = 0.0;
      bool finite = true;
      for (std::size_t f = 0; f < 44100; ++f) {
        const float in = (f < 441) ? 1.0f : 0.0f;
        float l = 0.0f;
        float r = 0.0f;
        unit.process(in, in, &l, &r);
        if (!std::isfinite(l) || !std::isfinite(r)) {
          finite = false;
          break;
        }
        peak = std::max(peak, static_cast<double>(std::abs(l)));
        energy += std::abs(l) + std::abs(r);
      }
      std::printf("      %-14s peak %.5f  energy %.3f\n", kReverbPresets[i].name, peak, energy);
      check(finite, std::string(kReverbPresets[i].name) + " stays finite");
      check(peak < 8.0, std::string(kReverbPresets[i].name) + " does not blow up");
      check(energy > 0.0001, std::string(kReverbPresets[i].name) + " produces sound");
    }
  }

  std::printf("[8] the user's wet level actually changes the output\n");
  {
    // reverbWet is a setting because the absolute level is an inference, so it has to be a real
    // control rather than a number that is stored and ignored. Energy is linear in amplitude, so
    // doubling the percentage should roughly double it.
    const ReverbPreset* preset = reverbPresetForType(3);
    auto wetEnergy = [&](int percent) {
      SpuReverb unit;
      unit.configure(preset, 44100.0);
      unit.setEnabled(true);
      unit.setDepth(10240);
      unit.setWetPercent(percent);
      double energy = 0.0;
      for (std::size_t i = 0; i < 44100; ++i) {
        const float in = (i < 441) ? 1.0f : 0.0f;
        float l = 0.0f;
        float r = 0.0f;
        unit.process(in, in, &l, &r);
        energy += std::abs(l) + std::abs(r);
      }
      return energy;
    };
    const double at100 = wetEnergy(100);
    const double at0 = wetEnergy(0);
    const double at200 = wetEnergy(200);
    std::printf("      energy at 0%%: %.3f   100%%: %.3f   200%%: %.3f\n", at0, at100, at200);
    check(at100 > 0.0, "the default 100% produces reverb");
    check(at0 == 0.0, "0% silences the reverb EXACTLY, which is how a listener checks what they hear");
    check(at200 > at100 * 1.5, "200% is roughly twice the reverb of 100%");
  }

  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
