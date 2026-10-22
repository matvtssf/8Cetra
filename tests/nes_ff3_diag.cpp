// FF3 IMPORT DIAGNOSTIC - one song, every fact the three complaints need.
//
// Not a test: this is the tool a fix round reads. The user named nine FF3 songs and described what each
// one sounds wrong in; the questions behind those reports are "did the pitch envelope land", "is the
// volume curve's first frame right", "which waveform is the triangle track on", "is the noise envelope
// an ADSR or a run of expression writes", "did a loop survive". Each of those is a number this prints.
//
//   nes_ff3_diag <song>            the whole report (0..64)
//   nes_ff3_diag <song> --tracks   plus every note and expression write of the first two tracks
//   nes_ff3_diag <song> --adsr     plus the per-voice fitted ADSR and its measured miss
//
// The ROMs are fixtures (D9); without them the program says so and exits 3.

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/nes/nes_rom.h"
#include "akseq/codec/nes/nes_song_names.h"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

#ifndef AKSEQ_NES_DIR
#define AKSEQ_NES_DIR "FF123NES"
#endif

namespace {

namespace akao = akseq::codec::akao;
namespace nes = akseq::codec::nes;

bool readFile(const std::string& path, std::vector<std::uint8_t>& out) {
  std::ifstream file(path, std::ios::binary);
  if (!file) return false;
  out.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
  return !out.empty();
}

const char* voiceName(int voice) {
  switch (voice) {
    case 0: return "Pulse12";
    case 1: return "Pulse25";
    case 2: return "Pulse50";
    case 3: return "Pulse75";
    case 4: return "Triangle";
    case 5: return "Noise";
    case 6: return "Kick";
    default: return "?";
  }
}

void printMnemonicCensus(const akao::Track& track) {
  std::map<std::string, int> counts;
  for (const akao::Event& event : track.events) {
    const char* name = event.mnemonic != nullptr ? event.mnemonic : "?";
    ++counts[name];
  }
  std::string line;
  for (const auto& [name, count] : counts) {
    line += name;
    line += "=";
    line += std::to_string(count);
    line += " ";
  }
  std::printf("      %s\n", line.c_str());
}

// THE SHARED ENVELOPE TABLES, straight from bank $36's $8000-$9FFF window. The landing selects one by
// index; printing all of them lets a fix round see which shape a song's channels are actually using
// without having to trace the selection.
void printEnvelopes(std::span<const std::uint8_t> window) {
  const auto volume = nes::decodeFf3VolumeEnvelopes(window);
  if (!volume.ok()) {
    std::printf("volume envelopes did not decode: %s\n", volume.error.detail.c_str());
    return;
  }
  std::printf("\nVOLUME ENVELOPES (%zu)\n", volume.value.size());
  for (std::size_t e = 0; e < volume.value.size(); ++e) {
    const nes::Ff3AsrEnvelope& env = volume.value[e];
    std::printf("  env %2zu at %04X: attack %zu [", e, env.entry, env.attack.size());
    for (std::size_t i = 0; i < env.attack.size() && i < 28; ++i) {
      std::printf("%X", env.attack[i] & 0x0F);
    }
    std::printf("]  decay rate %3d steps %zu", env.decayPhase.fadeRate,
                env.decayPhase.steps.size());
    for (std::size_t i = 0; i < env.decayPhase.steps.size() && i < 8; ++i) {
      std::printf(" (%uf,%+d)", env.decayPhase.steps[i].frames, env.decayPhase.steps[i].offset);
    }
    std::printf("  release rate %3d steps %zu\n", env.releasePhase.fadeRate,
                env.releasePhase.steps.size());
  }
  const auto pitch = nes::decodeFf3PitchEnvelopes(window);
  if (!pitch.ok()) {
    std::printf("pitch envelopes did not decode: %s\n", pitch.error.detail.c_str());
    return;
  }
  std::printf("\nPITCH ENVELOPES (%zu)\n", pitch.value.size());
  for (std::size_t e = 0; e < pitch.value.size(); ++e) {
    const nes::Ff3PitchEnvelope& env = pitch.value[e];
    std::printf("  pitch %2zu at %04X: present %d delay %u frames amplitude %d loopStep %d  steps:",
                e, env.pointer, env.present ? 1 : 0, env.delayFrames, env.amplitude, env.loopStep);
    for (std::size_t i = 0; i < env.steps.size() && i < 16; ++i) {
      std::printf(" %u/%+d", env.steps[i].frames, env.steps[i].offset);
    }
    std::printf("\n");
  }
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::printf("usage: nes_ff3_diag <song 0..64> [--tracks] [--adsr]\n");
    return 2;
  }
  const int song = std::atoi(argv[1]);
  bool wantTracks = false;
  bool wantAdsr = false;
  bool wantEnvelopes = false;
  for (int i = 2; i < argc; ++i) {
    if (std::strcmp(argv[i], "--tracks") == 0) wantTracks = true;
    if (std::strcmp(argv[i], "--adsr") == 0) wantAdsr = true;
    if (std::strcmp(argv[i], "--envelopes") == 0) wantEnvelopes = true;
  }

  std::vector<std::uint8_t> rom;
  const std::string path = std::string(AKSEQ_NES_DIR) + "/Final Fantasy III (Japan).nes";
  if (!readFile(path, rom)) {
    std::printf("no FF3 image under %s: SKIP\n", AKSEQ_NES_DIR);
    return 3;
  }
  const nes::NesRomProbe probe = nes::probeNesRom(rom);
  if (wantEnvelopes && probe.engineBankFileOffset < rom.size()) {
    const std::size_t offset = probe.engineBankFileOffset;
    const std::size_t length = std::min<std::size_t>(rom.size() - offset, 0x2000);
    printEnvelopes(std::span<const std::uint8_t>(rom.data() + offset, length));
  }
  const auto decoded = nes::decodeNesRomSong(rom, song);
  if (!decoded.ok) {
    std::printf("song %d did not decode: %s\n", song, decoded.error.c_str());
    return 1;
  }
  const char* name = nes::nesSongName(nes::NesGame::Ff3, song);
  std::printf("FF3 song %d: %s\n", song, name != nullptr ? name : "(no name)");
  const std::vector<std::string>& losses = decoded.hubTally.losses;
  if (!losses.empty()) {
    std::printf("  the import recorded %zu loss(es):\n", losses.size());
    for (const std::string& loss : losses) std::printf("    - %s\n", loss.c_str());
  }

  // THE HUB TALLY is what the landing could not do; THE TARGET TALLY is what the conversion emitted.
  const nes::NesImportTally& hub = decoded.hubTally;
  const nes::NesTargetTally& target = decoded.targetTally;
  std::printf("\nhub:      notes %d rests %d ties-folded %d volume-%d octave-%d instrument-%d "
              "squareRestsAsTies %d\n",
              hub.notes, hub.rests, hub.tiesFolded, hub.volumeChanges, hub.octaveChanges,
              hub.instrumentChanges, hub.squareRestsAsTies);
  std::printf("          countableLoops %d infiniteLoops %d loopPlays %d pitchSlides %d swept %d\n",
              hub.countableLoops, hub.infiniteLoops, hub.loopPlays, hub.pitchSlides, hub.sweptNotes);
  std::printf("          squareRestsAsTies %d channelVolumeFoldings %d defaultDecays %d\n",
              hub.squareRestsAsTies, hub.channelVolumeFoldings, hub.defaultDecays);
  std::printf("target:   notes %d rests %d ties %d programChanges %d vibratoArms %d vibratoOffs %d "
              "pitchSlides %d\n",
              target.notes, target.rests, target.ties, target.programChanges, target.vibratoArms,
              target.vibratoOffs, target.pitchSlides);
  std::printf("          volumeEvents %d loopStarts %d loopUntils %d infiniteAs256 %d "
              "vibratoRateErr %.1f%% ticksNotRepresentable %d\n",
              target.volumeEvents, target.loopStarts, target.loopUntils, target.infiniteLoopsAs256,
              target.vibratoRateErrorPercent, target.ticksNotRepresentable);

  const akao::Sequence& sequence = decoded.sequence;
  std::printf("\n%zu track(s)\n", sequence.tracks.size());
  for (std::size_t t = 0; t < sequence.tracks.size(); ++t) {
    const akao::Track& track = sequence.tracks[t];
    int programs = 0, vibrato = 0, slides = 0, sets = 0, fades = 0, loops = 0, notes = 0;
    std::string firstProgram;
    for (const akao::Event& event : track.events) {
      switch (event.opcode) {
        case 0xA1:
          ++programs;
          if (firstProgram.empty()) {
            firstProgram = std::to_string(event.operand);
            if (event.operand >= 0 && event.operand < 128) {
              firstProgram += std::string(" (") + voiceName(event.operand / 16) + ")";
            }
          }
          break;
        case 0xB4: ++vibrato; break;
        case 0xA4: ++slides; break;
        case 0xA8: ++sets; break;
        case 0xA9: ++fades; break;
        case 0xC8:
        case 0xC9: ++loops; break;
        default:
          if (event.category == akao::Category::Note) ++notes;
          break;
      }
    }
    std::printf("  track %zu: voiceKind %d, %d notes, endTick %d\n", t + 1,
                static_cast<int>(track.voiceKind), notes, track.endTick);
    std::printf("      program %s x%d | vibrato(0xB4) %d | slide(0xA4) %d | expression set %d / fade %d"
                " | loop bytes %d\n",
                firstProgram.empty() ? "(none)" : firstProgram.c_str(), programs, vibrato, slides, sets,
                fades, loops);
    printMnemonicCensus(track);
    // THE LOOP STRUCTURE, which is what the user's "a repeat sequence was ignored" is about: every
    // LoopStart / LoopUntil (with its play count) / LoopForever the MODEL carries, in order.
    for (const akao::Event& event : track.events) {
      const char* loopName = event.mnemonic != nullptr ? event.mnemonic : "";
      if (std::strcmp(loopName, "LoopStart") != 0 && std::strcmp(loopName, "LoopUntil") != 0 &&
          std::strcmp(loopName, "LoopForever") != 0) {
        continue;
      }
      std::printf("      %-12s tick %6d operand %3d (plays %d)%s\n", loopName,
                  static_cast<int>(event.tick), event.operand,
                  event.opcode == 0xC9 ? (event.operand == 0 ? 256 : event.operand + 1) : 0,
                  event.opcode == 0xC9 && event.operand == 0 ? "  <- 256 passes" : "");
    }
    if (wantTracks && t < 2) {
      int shown = 0;
      for (const akao::Event& event : track.events) {
        if (shown >= 60) break;
        if (event.category != akao::Category::Note && event.opcode != 0xA8 && event.opcode != 0xA9 &&
            event.opcode != 0xA1 && event.opcode != 0xB4 && event.opcode != 0xA4 &&
            event.opcode != 0xA5 && event.opcode != 0xE8) {
          continue;
        }
        std::printf("        tick %6d %-16s op %02X operand %3d key %3d delta %3d dur %3d",
                    static_cast<int>(event.tick), event.mnemonic != nullptr ? event.mnemonic : "?",
                    event.opcode, event.operand, event.key, static_cast<int>(event.deltaTime),
                    static_cast<int>(event.duration));
        if (event.operandBytes >= 2) {
          std::printf(" raw %02X %02X", event.raw[1], event.raw[2]);
        }
        std::printf("\n");
        ++shown;
      }
    }
  }

  if (wantAdsr) {
    std::printf("\nfitted articulation ADSR (index = NesVoiceIndex):\n");
    for (int voice = 0; voice < 8; ++voice) {
      const auto& fields = decoded.voiceAdsrFields[static_cast<std::size_t>(voice)];
      if (!fields.has_value()) continue;
      std::printf("  %-8s ar %2d dr %2d sl %2d sr %3d rr %2d am %d sm %d rm %d   miss(RMS) %.4f\n",
                  voiceName(voice), (*fields)[0], (*fields)[1], (*fields)[2], (*fields)[3],
                  (*fields)[4], (*fields)[5], (*fields)[6], (*fields)[7],
                  decoded.voiceAdsrMiss[static_cast<std::size_t>(voice)]);
    }
  }
  return 0;
}
