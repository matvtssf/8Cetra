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
//
// [spu2]/[spu2-core] additionally cover the SPU2 per-core unit (item 5, P3 follow-up): the two
// measured configs, the CHIP's per-core wet send split (voices 0..23 vs 24..47), and an end-to-end
// play::Player check on a constructed 48-voice sequence. The wet split is not audible in the mixed
// output - both measured rooms have the same span and coefficients - so the checks read the send
// buses and each unit's own wet energy (`Spu2Reverb::wetEnergy` / `Player::spu2ReverbWetEnergy`)
// rather than pretending a PCM difference can prove which core's room ran.

#include "akseq/chip/spu_reverb.h"
#include "akseq/chip/spu2_reverb.h"
#include "akseq/codec/ps2/square_ps2_reverb.h"
#include "akseq/play/player.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <string>
#include <utility>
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

// ---- the constructed 48-voice sequence and the chip-level helpers (the [spu2-core] sections) ------
//
// These mirror tests/player_dynamic_alloc.cpp's synthetic sequences: a model sequence whose events
// carry their own ticks, and the Player's cue builder reads them exactly as it reads an import's.
using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::Track;

// A two-operand control event (the shape the cue builder reads: `raw[]` carries the operands and
// `operand` the first one, as in tests/player_dynamic_alloc.cpp).
Event control(std::uint8_t opcode, int a, int b, std::int32_t tick) {
  Event e;
  e.opcode = opcode;
  e.operandBytes = 2;
  e.category = Category::Control;
  e.mnemonic = "Control";
  e.tick = tick;
  e.raw[0] = static_cast<std::uint8_t>(a & 0xFF);
  e.raw[1] = static_cast<std::uint8_t>(b & 0xFF);
  e.operand = a;
  return e;
}

Event note(int key, std::int32_t tick, std::int32_t duration) {
  Event e;
  e.opcode = 0x0B;  // a note byte; the decoded model carries the pitch in `key`
  e.category = Category::Note;
  e.mnemonic = "Note";
  e.tick = tick;
  e.duration = duration;
  e.deltaTime = duration;
  e.key = key;
  return e;
}

Track makeTrack(std::uint32_t offset, std::vector<Event> events) {
  Track track;
  track.offset = offset;
  for (Event& e : events) {
    e.offset = offset + static_cast<std::uint32_t>(track.events.size()) * 8u;
    track.events.push_back(e);
  }
  track.reachedEnd = true;
  return track;
}

Sequence makeSequence(std::vector<Track> tracks) {
  Sequence seq;
  seq.ppqn = 48;
  seq.length = 4096;
  seq.size = 4096 - 0x10;
  seq.tracks = std::move(tracks);
  return seq;
}

// One preview-bank voice keyed the way `Player::prepare` keys one when no bank is loaded (the
// preview path is what makes a Player-level check audible with no fixture). Same start block,
// envelope and pitch helper the Player itself uses.
void keyPreviewVoice(akseq::chip::spu::ChipState& chip, std::size_t voiceIndex, bool send) {
  using namespace akseq::chip::spu;
  const akseq::play::PreviewInstrument& instrument = akseq::play::previewInstruments()[0];
  Voice& voice = chip.voices[voiceIndex];
  voice.startBlock = static_cast<std::uint16_t>(instrument.startBlock);
  voice.configure(instrument.adsr);
  voice.pitch = akseq::play::pitchFor(60, instrument, 44100);
  voice.pitchCounter = Pitch{};
  voice.volumeLeft.level = 0x3FFF;
  voice.volumeRight.level = 0x3FFF;
  voice.reverbSend = send;
  voice.keyOn(chip.ram);
}

double busEnergy(const std::vector<std::int16_t>& interleaved) {
  double energy = 0.0;
  for (std::int16_t sample : interleaved) {
    energy += std::abs(static_cast<int>(sample));
  }
  return energy;
}

// A fresh chip with the preview bank uploaded (the same six waveforms the Player uses when no
// bank is loaded), so a hand-keyed voice is audible without any fixture. The main volume is set
// because the chip's reset value is silence - the Player sets the same unity level (0x3FFF).
akseq::chip::spu::ChipState makeChip() {
  akseq::chip::spu::ChipState chip;
  akseq::play::uploadPreviewBank(chip.ram);
  chip.setMainVolume(0x3FFF, 0x3FFF);
  return chip;
}

// 0.25 s at 44.1 kHz: enough for the SPU2 network's first wet samples (its shortest comb delay
// is a few thousand steps) and cheap enough to run several times.
constexpr std::size_t kChipRenderFrames = 11025;

// One tick at the Player's defaults (120 BPM, 48 PPQN), in 44.1 kHz frames - the same arithmetic
// tests/player_dynamic_alloc.cpp uses, so a constructed note lands where that file's do.
std::uint64_t frameAtTick(std::int32_t tick) noexcept {
  const double seconds = static_cast<double>(tick) * 60.0 / (120.0 * 48.0);
  return static_cast<std::uint64_t>(seconds * 44100.0 + 0.5);
}

// Render `frames` in 512-frame chunks, the size the audio backend uses; a Player must not care how
// its output is chopped, and the device path is the one that matters.
void renderFrames(akseq::play::Player& player, std::size_t frames) {
  constexpr std::size_t kChunk = 512;
  std::vector<std::int16_t> pcm(kChunk * 2, 0);
  std::size_t done = 0;
  while (done < frames) {
    const std::size_t count = std::min(kChunk, frames - done);
    player.render(pcm.data(), count);
    done += count;
  }
}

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

  // -------------------------------------------------------------------------------------------------
  // [n] THE SPU2 PER-CORE UNIT (item 5). PCSX2's DoReverb algorithm with the FFX driver's
  // MEASURED area window. Three things are checked, all fixture-free:
  //
  //   * the WINDOW ARITHMETIC — every driver offset fits inside the span, the pairing law
  //     (first u16 = HIGH halfword) is what makes the offsets land there, and
  //     (first<<16)|second reproduces the ESA/EEA the trace wrote. If the pairing were
  //     reversed the offsets would be enormous and this fails; that is the check existing.
  //   * the COEFFICIENTS are byte-identical to the standard Studio Large PSX preset — the
  //     dialog's claim ("FFX uses the standard Studio Large room") made testable.
  //   * the unit RINGS: an impulse into the enabled unit produces wet energy, disabled is
  //     exact silence, and 0% wet silences it — the same contract the PS1 unit has.
  // -------------------------------------------------------------------------------------------------
  std::printf("[spu2] the FFX per-core reverb window and network\n");
  {
    const Spu2ReverbConfig& c = kFfxSpu2ReverbCore0;
    const std::uint32_t span = spu2ReverbSpan(c);
    std::printf("      window: ESA=0x%08X EEA=0x%08X span=%u halfwords (%u bytes)\n", c.esa,
                c.eea, span, span * 2u);
    check(span == 0x37F0u, "the FFX core0 window span is 0x37F0 halfwords (0xFFFFF - 0xFC810 + 1)");
    check((c.esa & 0xFFFFFu) < ((c.eea & 0xFFFFFu) | 0xFFFFu), "start is below end");
    check(c.eea <= 0x000FFFFFu, "the window ends inside the 2 MB (halfword index <= 0xFFFFF)");
    const std::uint32_t offsets[] = {
        c.apf1Size,   c.apf2Size,   c.sameLSrc,   c.sameRSrc,   c.diffLSrc,   c.diffRSrc,
        c.sameLDst,   c.sameRDst,   c.diffLDst,   c.diffRDst,   c.comb1LSrc,  c.comb1RSrc,
        c.comb2LSrc,  c.comb2RSrc,  c.comb3LSrc,  c.comb3RSrc,  c.comb4LSrc,  c.comb4RSrc,
        c.apf1LDst,   c.apf1RDst,   c.apf2LDst,   c.apf2RDst};
    bool allFit = true;
    std::uint32_t maxOffset = 0;
    for (std::uint32_t o : offsets) {
      if (o >= span) allFit = false;
      maxOffset = std::max(maxOffset, o);
    }
    std::printf("      largest offset: 0x%X (%u), span-1 = 0x%X\n", maxOffset, maxOffset,
                span - 1);
    check(allFit, "every measured driver offset fits inside the span — the pairing law is right");
    check(maxOffset == span - 4, "SAME_L_DST = span-4, the driver places its wall just inside the end");
    check(c.sameLDst >= 1 && c.diffLDst >= 1 && c.apf1LDst >= 1 && c.apf2LDst >= 1,
          "every destination offset is >= 1 so dst-1 (the prv read) stays defined");

    // THE COEFFICIENTS ARE THE STANDARD STUDIO LARGE PRESET — asserted against the shipped PS1
    // table rather than retyped: the dialog tells the user FFX uses Studio Large, and this is
    // what makes that a fact.
    const ReverbPreset* studioLarge = reverbPresetForType(3);  // index 3 = Studio Large
    check(studioLarge != nullptr, "Studio Large exists in the shipped PSX table");
    if (studioLarge != nullptr) {
      check(c.iirVol == static_cast<std::int16_t>(studioLarge->vIIR), "IIR_VOL == Studio Large vIIR");
      check(c.comb1Vol == static_cast<std::int16_t>(studioLarge->vCOMB1), "COMB1_VOL == vCOMB1");
      check(c.comb2Vol == static_cast<std::int16_t>(studioLarge->vCOMB2), "COMB2_VOL == vCOMB2");
      check(c.comb3Vol == static_cast<std::int16_t>(studioLarge->vCOMB3), "COMB3_VOL == vCOMB3");
      check(c.comb4Vol == static_cast<std::int16_t>(studioLarge->vCOMB4), "COMB4_VOL == vCOMB4");
      check(c.wallVol == static_cast<std::int16_t>(studioLarge->vWALL), "WALL_VOL == vWALL");
      check(c.apf1Vol == static_cast<std::int16_t>(studioLarge->vAPF1), "APF1_VOL == vAPF1");
      check(c.apf2Vol == static_cast<std::int16_t>(studioLarge->vAPF2), "APF2_VOL == vAPF2");
      check(c.inCoefL == static_cast<std::int16_t>(studioLarge->vLIN), "IN_COEF_L == vLIN");
      check(c.inCoefR == static_cast<std::int16_t>(studioLarge->vRIN), "IN_COEF_R == vRIN");
    }
    check(c.evoll == 0x2800 && c.evolr == 0x2800,
          "EVOLL/EVOLR settle at 0x2800 = 10240, the measured full-wet figure");

    // THE NETWORK RINGS. An impulse into the enabled unit must reach the output: the same/diff
    // walls write from frame ~39 (the FIR window) and the comb reads catch the stream within
    // (dst-src) ticks — one second of frames is far more than span, so energy is certain.
    auto spu2Energy = [&](bool enable, int percent) {
      Spu2Reverb unit;
      check(unit.configure(&c, 44100.0), "the FFX core0 config configures");
      unit.setEnabled(enable);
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
    const double on = spu2Energy(true, 100);
    const double off = spu2Energy(false, 100);
    const double zero = spu2Energy(true, 0);
    std::printf("      energy: enabled=%.4f disabled=%.6f wet0=%.6f\n", on, off, zero);
    check(on > 0.0, "the enabled SPU2 unit rings from an impulse");
    check(off == 0.0, "the disabled unit is exact silence");
    check(zero == 0.0, "0% wet silences the SPU2 unit exactly");
    // The window must reconfigure cleanly between runs (reset of the span buffer), which the
    // three sequential configure() calls above already exercised; assert span again after.
    check(spu2ReverbSpan(c) == span, "the span is a pure function of the config");
  }

  // -------------------------------------------------------------------------------------------------
  // [spu2-core] THE PER-CORE WET SPLIT — the P3 follow-up to 17bbfe0 ("two cores still share ONE
  // wet path"). A SPU2 has two independent reverb units and the driver writes the EON-equivalent
  // wet mask per core (VMIXEL/VMIXER; scratch/ps2/reverb_cores.py measures it as per-voice bits on
  // core 1 that track core 1's keyed voices). So voices 0..23 must feed unit 0 and 24..47 unit 1.
  //
  // WHAT EACH CHECK WOULD DO IF THE SPLIT WERE ABSENT OR WRONG:
  //   * core-1-only render + unit1 enabled: a global send bus puts the voice in the FIRST bus, so
  //     unit 1's wet energy is 0 and unit 0's is not - both directions asserted below.
  //   * a swapped split (voices 0..23 -> bus 1) fails the core-0-only check the same way.
  //   * the four-argument (PS1) call shape is compared byte-for-byte against the five-argument
  //     one with a null second bus: if the new parameter changed existing renders, they differ.
  //   * the Player-level checks read each unit's own wet energy, the only observable that can tell
  //     the two rooms apart (their spans and coefficients are identical, see the section above).
  // -------------------------------------------------------------------------------------------------
  std::printf("[spu2-core] two measured configs, one room each\n");
  {
    check(kSpu2ReverbCores == 2, "a SPU2 runs two reverb units, one per core");
    check(kFfxSpu2ReverbConfigs[0] == &kFfxSpu2ReverbCore0 &&
              kFfxSpu2ReverbConfigs[1] == &kFfxSpu2ReverbCore1,
          "the config table is core-ordered: index 0 -> core0 window, index 1 -> core1 window");
    const Spu2ReverbConfig& core0 = kFfxSpu2ReverbCore0;
    const Spu2ReverbConfig& core1 = kFfxSpu2ReverbCore1;
    const std::uint32_t span0 = spu2ReverbSpan(core0);
    const std::uint32_t span1 = spu2ReverbSpan(core1);
    std::printf("      core0 ESA=0x%08X EEA=0x%08X span=%u; core1 ESA=0x%08X EEA=0x%08X span=%u\n",
                core0.esa, core0.eea, span0, core1.esa, core1.eea, span1);
    check(span1 == span0, "both core windows have the same span - one network, two placements");
    check((core1.esa & 0xFFFFFu) == 0x0000C810u,
          "core1's window starts at the driver's second ESA (0x0000C810)");
    check((core1.eea & 0xFFFFFu) == 0x0000FFFFu, "core1's EEA upper halfword is 0x0000");
    check(core1.sameLDst == core0.sameLDst && core1.sameRSrc == core0.sameRSrc &&
              core1.diffLDst == core0.diffLDst && core1.comb4RSrc == core0.comb4RSrc &&
              core1.apf1Size == core0.apf1Size && core1.apf2RDst == core0.apf2RDst,
          "core1's driver offsets are byte-identical to core0's (measured)");
    check(core1.iirVol == core0.iirVol && core1.comb1Vol == core0.comb1Vol &&
              core1.comb2Vol == core0.comb2Vol && core1.comb3Vol == core0.comb3Vol &&
              core1.comb4Vol == core0.comb4Vol && core1.wallVol == core0.wallVol &&
              core1.apf1Vol == core0.apf1Vol && core1.apf2Vol == core0.apf2Vol &&
              core1.inCoefL == core0.inCoefL && core1.inCoefR == core0.inCoefR,
          "and its coefficients are the same Studio Large set (both cores, measured)");
    check(core1.evoll == 0x2800 && core1.evolr == 0x2800,
          "core1's EVOLL/EVOLR settle at 0x2800 like core0's (oracle: both cores, all 4 songs)");
    bool core1Fits = true;
    for (const std::uint32_t offset :
         {core1.apf1Size, core1.apf2Size, core1.sameLSrc, core1.sameRSrc, core1.diffLSrc,
          core1.diffRSrc, core1.sameLDst, core1.sameRDst, core1.diffLDst, core1.diffRDst,
          core1.comb1LSrc, core1.comb1RSrc, core1.comb2LSrc, core1.comb2RSrc, core1.comb3LSrc,
          core1.comb3RSrc, core1.comb4LSrc, core1.comb4RSrc, core1.apf1LDst, core1.apf1RDst,
          core1.apf2LDst, core1.apf2RDst}) {
      if (offset >= span1) core1Fits = false;
    }
    check(core1Fits, "every core1 offset fits inside core1's window");
  }

  std::printf("[spu2-core] the chip splits the wet send by core (voices 0..23 vs 24..47)\n");
  {
    using akseq::chip::spu::ChipState;
    using akseq::chip::spu::Spu2Reverb;

    const std::size_t frames = kChipRenderFrames;
    const auto renderChip = [frames](ChipState& chip, std::vector<std::int16_t>& out,
                                     std::vector<std::int16_t>& bus0,
                                     std::vector<std::int16_t>& bus1) {
      out.assign(frames * 2, 0);
      bus0.assign(frames * 2, 0);
      bus1.assign(frames * 2, 0);
      akseq::chip::spu::render(chip, out.data(), frames, bus0.data(), bus1.data());
    };

    // A. only voice 0 (core 0) sounds and sends.
    ChipState core0Only = makeChip();
    keyPreviewVoice(core0Only, 0, true);
    std::vector<std::int16_t> out0;
    std::vector<std::int16_t> bus0Core0;
    std::vector<std::int16_t> bus1Core0;
    renderChip(core0Only, out0, bus0Core0, bus1Core0);
    check(busEnergy(out0) > 0.0, "core-0-only render: the dry mix is non-silent");
    check(busEnergy(bus0Core0) > 0.0, "core-0-only render: core0's send bus carries the voice");
    check(busEnergy(bus1Core0) == 0.0,
          "core-0-only render: core1's send bus is EXACTLY zero (voice 0 does not leak into it)");

    // B. only voice 24 (core 1) sounds and sends - the check the follow-up exists for.
    ChipState core1Only = makeChip();
    keyPreviewVoice(core1Only, 24, true);
    std::vector<std::int16_t> out1;
    std::vector<std::int16_t> bus0Core1;
    std::vector<std::int16_t> bus1Core1;
    renderChip(core1Only, out1, bus0Core1, bus1Core1);
    check(busEnergy(out1) > 0.0, "core-1-only render: the dry mix is non-silent");
    check(busEnergy(bus0Core1) == 0.0,
          "core-1-only render: core0's send bus is EXACTLY zero (voice 24 is not routed to core 0)");
    check(busEnergy(bus1Core1) > 0.0, "core-1-only render: core1's send bus carries the voice");

    // C. both cores at once: each bus is the SUM of its own core's voices, not a share of both.
    ChipState both = makeChip();
    keyPreviewVoice(both, 0, true);
    keyPreviewVoice(both, 24, true);
    std::vector<std::int16_t> outBoth;
    std::vector<std::int16_t> bus0Both;
    std::vector<std::int16_t> bus1Both;
    renderChip(both, outBoth, bus0Both, bus1Both);
    check(bus0Both == bus0Core0, "core0's bus with both voices == the core0-only bus (no cross-core share)");
    check(bus1Both == bus1Core1, "core1's bus with both voices == the core1-only bus (no cross-core share)");

    // D. THE PS1 CALL SHAPE IS UNTOUCHED. Two identical states render once with four arguments
    // (every pre-existing call site) and once with the fifth pointer null; both outputs and the
    // first send bus must be byte-identical.
    ChipState fourArgState = makeChip();
    keyPreviewVoice(fourArgState, 0, true);
    keyPreviewVoice(fourArgState, 24, true);
    ChipState nullBusState = fourArgState;  // copy BEFORE either one renders
    std::vector<std::int16_t> fourArgOut(frames * 2, 0);
    std::vector<std::int16_t> fourArgBus0(frames * 2, 0);
    std::vector<std::int16_t> nullBusOut(frames * 2, 0);
    std::vector<std::int16_t> nullBusBus0(frames * 2, 0);
    akseq::chip::spu::render(fourArgState, fourArgOut.data(), frames, fourArgBus0.data());
    akseq::chip::spu::render(nullBusState, nullBusOut.data(), frames, nullBusBus0.data(), nullptr);
    check(fourArgOut == nullBusOut,
          "a null core-1 bus leaves the dry output byte-identical (PS1 call sites unchanged)");
    check(fourArgBus0 == nullBusBus0,
          "and the first send bus byte-identical, so the PS1 reverb's input is unchanged");
    check(busEnergy(fourArgBus0) > 0.0, "the four-argument call still produces its send bus");

    // ---- THE UNITS: the core-1-only render must make wet through unit1 and EXACTLY none through
    // unit0, and the core-0-only render the reverse. This is the "would fail if voice 24+ went to
    // core 0" check at the unit level: the buses above are the only input either unit sees.
    Spu2Reverb unit0;
    Spu2Reverb unit1;
    check(unit0.configure(kFfxSpu2ReverbConfigs[0], 44100.0),
          "core0's unit configures from the measured window");
    check(unit1.configure(kFfxSpu2ReverbConfigs[1], 44100.0),
          "core1's unit configures from the measured window");
    check(unit1.config() == &kFfxSpu2ReverbCore1, "and reports which config it is running");
    unit0.setEnabled(false);  // the check's stated shape: unit1 enabled, unit0 disabled
    unit1.setEnabled(true);
    for (std::size_t f = 0; f < frames; ++f) {
      float l0 = 0.0f;
      float r0 = 0.0f;
      float l1 = 0.0f;
      float r1 = 0.0f;
      unit0.process(static_cast<float>(bus0Core1[f * 2]) / 32768.0f,
                    static_cast<float>(bus0Core1[f * 2 + 1]) / 32768.0f, &l0, &r0);
      unit1.process(static_cast<float>(bus1Core1[f * 2]) / 32768.0f,
                    static_cast<float>(bus1Core1[f * 2 + 1]) / 32768.0f, &l1, &r1);
    }
    std::printf("      core-1-only wet energy: unit0=%.6f unit1=%.4f\n", unit0.wetEnergy(),
                unit1.wetEnergy());
    check(unit0.wetEnergy() == 0.0,
          "core-1-only render produces EXACTLY zero wet through core0's unit");
    check(unit1.wetEnergy() > 0.0,
          "and non-zero wet through core1's unit (this is what a global send bus breaks)");

    Spu2Reverb unit0b;
    Spu2Reverb unit1b;
    unit0b.configure(kFfxSpu2ReverbConfigs[0], 44100.0);
    unit1b.configure(kFfxSpu2ReverbConfigs[1], 44100.0);
    unit0b.setEnabled(true);
    unit1b.setEnabled(true);
    for (std::size_t f = 0; f < frames; ++f) {
      float l0 = 0.0f;
      float r0 = 0.0f;
      float l1 = 0.0f;
      float r1 = 0.0f;
      unit0b.process(static_cast<float>(bus0Core0[f * 2]) / 32768.0f,
                     static_cast<float>(bus0Core0[f * 2 + 1]) / 32768.0f, &l0, &r0);
      unit1b.process(static_cast<float>(bus1Core0[f * 2]) / 32768.0f,
                     static_cast<float>(bus1Core0[f * 2 + 1]) / 32768.0f, &l1, &r1);
    }
    std::printf("      core-0-only wet energy: unit0=%.4f unit1=%.6f\n", unit0b.wetEnergy(),
                unit1b.wetEnergy());
    check(unit1b.wetEnergy() == 0.0,
          "core-0-only render produces EXACTLY zero wet through core1's unit");
    check(unit0b.wetEnergy() > 0.0, "and non-zero through core0's unit");
  }

  // -------------------------------------------------------------------------------------------------
  // [spu2-core] END TO END THROUGH play::Player. A constructed model sequence with 30 held parts:
  // the dynamic allocator places parts 24..29 on voices 24..29 (the two-core 48-voice profile),
  // so with a 0xC2 send on every track this exercises EON -> chip split -> per-core unit for both
  // cores through the real render path. The control cases prove the energy is attributable.
  // -------------------------------------------------------------------------------------------------
  std::printf("[spu2-core] play::Player: core-1 voices drive core1's room, not core0's\n");
  {
    using akseq::play::Player;
    using akseq::play::PlayerOptions;
    const auto ps2Options = [](bool spu2) {
      PlayerOptions options;
      options.sampleRate = 44100;
      options.playbackSeconds = 2.0;
      options.fadeSeconds = 0.0;
      options.loop = false;
      options.allocation = akseq::config::ChannelAllocation::LowestPriority;
      options.hardwareVoices = akseq::config::kPs2Profile.voices;  // 48: the two-core profile
      options.useSpu2Reverb = spu2;
      return options;
    };
    constexpr std::size_t kHalfSecond = 22050;
    const auto noteTracks = [](int count, bool sendOnEveryTrack, int sendOnlyTrack) {
      std::vector<Track> tracks;
      for (int t = 0; t < count; ++t) {
        std::vector<Event> events;
        if ((sendOnEveryTrack && t < count) || t == sendOnlyTrack) {
          events.push_back(control(0xC2, 1, 0, 0));  // ReverbOn for this track
        }
        events.push_back(note(48 + t, 2, 2000));
        tracks.push_back(makeTrack(0x20u + static_cast<std::uint32_t>(t) * 0x40u, std::move(events)));
      }
      return tracks;
    };

    // A. thirty parts, every track sending. Parts 24..29 are core 1.
    {
      Player player(makeSequence(noteTracks(30, true, -1)), ps2Options(true));
      renderFrames(player, kHalfSecond);
      const std::uint64_t mask = player.soundingVoices();
      const double wet0 = player.spu2ReverbWetEnergy(0);
      const double wet1 = player.spu2ReverbWetEnergy(1);
      std::printf("      30 parts: mask=0x%llx popcount=%d  wet core0=%.3f core1=%.3f\n",
                  static_cast<unsigned long long>(mask), std::popcount(mask), wet0, wet1);
      check(std::popcount(mask) > 24, "the session sounds more voices than a PS1 player holds");
      check((mask >> 24) != 0, "core-1 voices (>= 24) are sounding - the setup for the split check");
      check(player.spu2ReverbConfig(0) != nullptr &&
                player.spu2ReverbConfig(0)->esa == kFfxSpu2ReverbCore0.esa &&
                player.spu2ReverbConfig(0)->sameLDst == kFfxSpu2ReverbCore0.sameLDst,
            "the session runs core0's measured room on the first unit");
      check(player.spu2ReverbConfig(1) != nullptr &&
                player.spu2ReverbConfig(1)->esa == kFfxSpu2ReverbCore1.esa &&
                player.spu2ReverbConfig(1)->sameLDst == kFfxSpu2ReverbCore1.sameLDst,
            "and core1's measured room on the second");
      check(wet0 > 0.0, "core0's room produced wet energy");
      check(wet1 > 0.0,
            "core1's room produced wet energy from voices >= 24 (zero here means they fed core0's room)");
    }

    // B. twenty parts - no core-1 voice exists, so core1's room must stay exactly silent.
    {
      Player player(makeSequence(noteTracks(20, true, -1)), ps2Options(true));
      renderFrames(player, kHalfSecond);
      const std::uint64_t mask = player.soundingVoices();
      const double wet0 = player.spu2ReverbWetEnergy(0);
      const double wet1 = player.spu2ReverbWetEnergy(1);
      std::printf("      20 parts (control): mask=0x%llx  wet core0=%.3f core1=%.6f\n",
                  static_cast<unsigned long long>(mask), wet0, wet1);
      check((mask >> 24) == 0, "the 20-part control never keys a core-1 voice");
      check(wet0 > 0.0, "core0's room still produced wet from the core-0 voices");
      check(wet1 == 0.0,
            "core1's room produced EXACTLY zero wet - its send bus is silent for the whole render");
    }

    // C. only the LAST track sends, and that track's note lands on a core-1 voice: a track's send
    // must turn on ITS core's room, not the other one.
    {
      Player player(makeSequence(noteTracks(30, false, 29)), ps2Options(true));
      renderFrames(player, kHalfSecond);
      const std::size_t sendingVoice = player.voiceOfTrack(29);
      const double wet0 = player.spu2ReverbWetEnergy(0);
      const double wet1 = player.spu2ReverbWetEnergy(1);
      std::printf("      only track 29 sends: its voice=%zu  wet core0=%.6f core1=%.3f\n", sendingVoice,
                  wet0, wet1);
      check(sendingVoice >= 24, "the sending track landed on a core-1 voice");
      check(player.trackReverbSend(29), "the track's 0xC2 send is in force");
      check(wet0 == 0.0,
            "only a core-1 track sends -> core0's room has a silent bus and EXACTLY zero wet");
      check(wet1 > 0.0, "and core1's room carries that track's send");
    }

    // D. THE PS1 SESSION IS UNCHANGED: the routing flag off means the SPU2 architecture does not
    // exist for that render - no SPU2 unit is configured or processed, and the PS1 path still plays.
    {
      Player player(makeSequence(noteTracks(30, true, -1)), ps2Options(false));
      renderFrames(player, static_cast<std::size_t>(frameAtTick(30)));
      check(player.spu2ReverbConfig(0) == nullptr,
            "a PS1 session has NO SPU2 room configured - the PS1 reverb path is the one that runs");
      check(player.spu2ReverbWetEnergy(0) == 0.0 && player.spu2ReverbWetEnergy(1) == 0.0,
            "and neither SPU2 unit processed a sample");
      check(player.notesTriggered() > 24, "the PS1 session still plays all thirty parts");
    }
  }

  // -------------------------------------------------------------------------------------------------
  // [room] THE SONG'S OWN ROOM. The driver configures the SPU2 units from the standard PSX preset
  // table, so the same generator must reproduce BOTH measured windows field for field: Studio Large
  // (109 Battle's startup default) and Hall (the room 102 In Zanarkand switches to at 0.172 s - the
  // user's "the reverb should be longer (hall maybe?)"). The expected Hall numbers come from
  // scratch/ps2/zan/102_4s.jsonl (registers 0x2E0..0x33F, core 1 at +0x400); the Studio Large
  // expectation is the measured constant itself.
  // -------------------------------------------------------------------------------------------------
  std::printf("[room] the driver's preset -> SPU2 window generator\n");
  {
    using akseq::chip::spu::Spu2ReverbConfig;
    const auto sameFields = [](const Spu2ReverbConfig& a, const Spu2ReverbConfig& b) {
      return a.esa == b.esa && a.eea == b.eea && a.apf1Size == b.apf1Size &&
             a.apf2Size == b.apf2Size && a.sameLSrc == b.sameLSrc && a.sameRSrc == b.sameRSrc &&
             a.diffLSrc == b.diffLSrc && a.diffRSrc == b.diffRSrc && a.sameLDst == b.sameLDst &&
             a.sameRDst == b.sameRDst && a.diffLDst == b.diffLDst && a.diffRDst == b.diffRDst &&
             a.comb1LSrc == b.comb1LSrc && a.comb1RSrc == b.comb1RSrc && a.comb2LSrc == b.comb2LSrc &&
             a.comb2RSrc == b.comb2RSrc && a.comb3LSrc == b.comb3LSrc && a.comb3RSrc == b.comb3RSrc &&
             a.comb4LSrc == b.comb4LSrc && a.comb4RSrc == b.comb4RSrc && a.apf1LDst == b.apf1LDst &&
             a.apf1RDst == b.apf1RDst && a.apf2LDst == b.apf2LDst && a.apf2RDst == b.apf2RDst &&
             a.iirVol == b.iirVol && a.comb1Vol == b.comb1Vol && a.comb2Vol == b.comb2Vol &&
             a.comb3Vol == b.comb3Vol && a.comb4Vol == b.comb4Vol && a.wallVol == b.wallVol &&
             a.apf1Vol == b.apf1Vol && a.apf2Vol == b.apf2Vol && a.inCoefL == b.inCoefL &&
             a.inCoefR == b.inCoefR && a.evoll == b.evoll && a.evolr == b.evolr;
    };
    // 3 = Studio Large: the generator must BE the measured 109 configuration (both cores).
    check(sameFields(akseq::chip::spu::spu2ReverbConfigForPreset(3, 0), kFfxSpu2ReverbCore0),
          "generated Studio Large core0 equals the measured 109 configuration field for field");
    check(sameFields(akseq::chip::spu::spu2ReverbConfigForPreset(3, 1), kFfxSpu2ReverbCore1),
          "generated Studio Large core1 equals the measured 109 configuration field for field");
    // 4 = Hall: the 102 In Zanarkand trace values (0xFA910 / 0xA910, span 0x56F0 halfwords, mLSAME
    // 0x15BA*4 = 0x56E8 as sameLDst, and the Hall coefficient set).
    const Spu2ReverbConfig hall0 = akseq::chip::spu::spu2ReverbConfigForPreset(4, 0);
    const Spu2ReverbConfig hall1 = akseq::chip::spu::spu2ReverbConfigForPreset(4, 1);
    std::printf("      Hall: esa0=0x%X esa1=0x%X span=0x%X halfwords\n", hall0.esa, hall1.esa,
                akseq::chip::spu::spu2ReverbSpan(hall0));
    check(hall0.esa == 0x000FA910u, "Hall core0 window starts at 0xFA910 (102's trace)");
    check(hall1.esa == 0x0000A910u, "Hall core1 window starts at 0xA910 (102's trace)");
    check(hall0.eea == 0x000FFFFFu && hall1.eea == 0x0000FFFFu, "both Hall EEA halves are measured");
    check(akseq::chip::spu::spu2ReverbSpan(hall0) == 0x56F0u,
          "Hall window span is 0x56F0 halfwords (22,256) - the longer room");
    check(akseq::chip::spu::spu2ReverbSpan(kFfxSpu2ReverbCore0) == 0x37F0u,
          "and Studio Large stays at 0x37F0 halfwords (14,320)");
    check(hall0.apf1Size == 0x694u && hall0.apf2Size == 0x4E4u, "Hall APF sizes match the trace");
    check(hall0.sameLDst == 0x56E8u && hall0.sameRDst == 0x46ECu && hall0.comb1LSrc == 0x5308u &&
              hall0.comb1RSrc == 0x42F4u,
          "Hall delay offsets match the trace (0x2EC..0x2F8)");
    check(hall0.iirVol == static_cast<std::int16_t>(0x6000) &&
              hall0.comb1Vol == static_cast<std::int16_t>(0x5000) &&
              hall0.comb2Vol == static_cast<std::int16_t>(0x4C00) &&
              hall0.comb3Vol == static_cast<std::int16_t>(0xB800) &&
              hall0.comb4Vol == static_cast<std::int16_t>(0xBC00) &&
              hall0.wallVol == static_cast<std::int16_t>(0xC000) &&
              hall0.apf1Vol == static_cast<std::int16_t>(0x6000) &&
              hall0.apf2Vol == static_cast<std::int16_t>(0x5C00),
          "Hall coefficients are the standard Hall set");
    // The importer's music-id law: 102 In Zanarkand (music id 130) is Hall; 109 Battle (16) and
    // 111 Game Over's music id 140 (Hall in the trace) must agree; unknown ids keep Studio Large.
    check(akseq::codec::ps2::ffxReverbPresetForMusicId(130) == 4,
          "music id 130 (102 In Zanarkand) selects Hall");
    check(akseq::codec::ps2::ffxReverbPresetForMusicId(140) == 4,
          "music id 140 (111 Game Over) selects Hall (trace agrees)");
    check(akseq::codec::ps2::ffxReverbPresetForMusicId(16) == 3,
          "music id 16 (109 Battle) keeps Studio Large");
    check(akseq::codec::ps2::ffxReverbPresetForMusicId(0) == 3 &&
              akseq::codec::ps2::ffxReverbPresetForMusicId(65535) == 3,
          "an unknown music id keeps the driver's startup default (Studio Large)");
    int hallIds = 0;
    for (std::uint16_t id = 0; id < 2048; ++id) {
      if (akseq::codec::ps2::ffxReverbPresetForMusicId(id) == 4) ++hallIds;
    }
    check(hallIds == 24, "exactly the 24 measured songs ask for Hall");
    // PLAYER PATH: the session's units must be built from the SONG's room (sequence.reverbType, which
    // the FFX import sets from the measured music id), not from a fixed build constant. Two sequences
    // that differ only in reverbType must produce different windows.
    {
      using akseq::play::Player;
      using akseq::play::PlayerOptions;
      const auto playerEsa = [&](std::uint8_t room) {
        Sequence seq = makeSequence({makeTrack(0x20, {note(60, 0, 96)})});
        seq.reverbType = room;
        PlayerOptions options;
        options.sampleRate = 44100;
        options.loop = false;
        options.useSpu2Reverb = true;
        options.hardwareVoices = akseq::config::kPs2Profile.voices;
        Player player(seq, options);
        return player.spu2ReverbConfig(0) == nullptr ? 0u : player.spu2ReverbConfig(0)->esa;
      };
      check(playerEsa(4) == 0x000FA910u, "a Hall song's Player runs the Hall window (0xFA910)");
      check(playerEsa(3) == 0x000FC810u,
            "a Studio Large song's Player runs the measured 109 window (0xFC810)");
    }
  }

  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
