// DIAGNOSTIC — the notes of the real FF1/FF2/FF3 ROMs that sit ABOVE the register reach of the
// synthesized NES bank, counted by voice and by octave, and then the SAME census after the import has
// baked the high-note fan-out into the sequence (docs/60).
//
// WHY THIS EXISTS. The faithful import synthesizes one cycle per 2A03 voice (`nes_bank.h`), rooted at
// the reference period (428) the bank specs use: the pulses declare unity key 60, the triangle 48 (its
// period law is an octave down). The PSX SPU clips a pitch step above 0x4000 (`spu_pitch.h`,
// `AkaoBank::pitchFor`), i.e. 24 semitones above the articulation's unity key — so a pulse note above
// key 84, and a triangle note above key 72, cannot be played: the driver and this player both pin it
// at the ceiling and the note is flat. The fix is the higher-rooted copies plus the `0xA1` ProgramChange
// the codec bakes into the sequence, and the SECOND half of this tool measures exactly that: the emitted
// stream is replayed program-change by program-change, and every note is compared against the reach of
// the articulation the stream actually selects. A non-zero residue is the honest part — it names the
// notes even the +2 copy cannot reach.
//
// The ROMs are copyrighted fixtures and are NEVER committed (dossier D9), so the paths are arguments
// with the tree's own FF123NES names as defaults, and a missing file SKIPS that game rather than
// failing: this is a measurement tool, not a gate.
//
//   build-ui\tests\nes_high_diag.exe [ff1.nes] [ff2.nes] [ff3.nes] [--quiet] [--no-fold]
//   ... --samples N       print N over-ceiling notes per game, with song, track, tick and key
//   ... --no-fold         census the base bank only, without asking for the baked fan-out
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/nes/nes_bank.h"
#include "akseq/codec/nes/nes_rom.h"
#include "akseq/codec/nes/nes_song_names.h"

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::nes::NesGame;
using akseq::codec::nes::NesHighPrograms;
using akseq::codec::nes::NesRomSong;
using akseq::codec::nes::NesTargetOptions;
using akseq::codec::nes::decodeNesRomSong;
using akseq::codec::nes::nesGameId;
using akseq::codec::nes::nesVoiceOfProgram;
using akseq::codec::nes::probeNesRom;

namespace {

// THE BASE UNITY KEY OF EACH MELODIC VOICE IN THE FAITHFUL BANK, as the shipped specs build it: the
// pulse cycles are generated at period 428 and declare key 60; the triangle's own octave-down law
// makes its declared key 48 (`synthesizeNesTriangle`). The two are the numbers the ceiling follows.
constexpr int kPulseBaseKey = 60;
constexpr int kTriangleBaseKey = 48;
// The SPU's pitch register is 14 bits: 0x1000 is unity, so 0x4000 is 4x, i.e. +24 semitones.
constexpr int kReachSemitones = 24;

int baseKeyFor(akseq::codec::nes::NesVoiceIndex voice) {
  switch (voice) {
    case akseq::codec::nes::NesVoiceIndex::Triangle: return kTriangleBaseKey;
    case akseq::codec::nes::NesVoiceIndex::Noise:
    case akseq::codec::nes::NesVoiceIndex::NoisePeriodic: return 24;
    case akseq::codec::nes::NesVoiceIndex::Kick: return 24;
    default: return kPulseBaseKey;
  }
}

bool melodic(akseq::codec::nes::NesVoiceIndex voice) {
  return voice <= akseq::codec::nes::NesVoiceIndex::Triangle;
}

std::vector<std::uint8_t> readFile(const std::string& path, bool* ok) {
  std::ifstream f(path, std::ios::binary);
  if (!f) {
    *ok = false;
    return {};
  }
  std::vector<std::uint8_t> bytes;
  bytes.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  *ok = !bytes.empty();
  return bytes;
}

// The reach of the articulation a high-copy program selects, or -1 when the program is not a copy.
int copyReachForProgram(const NesHighPrograms& high, int program) {
  for (const auto& voice : high.copies) {
    for (const auto& copy : voice) {
      if (copy.program == program) return copy.lastKey;
    }
  }
  return -1;
}

struct VoiceCensus {
  int notes = 0;
  int overCeiling = 0;
  int maxKey = -1;
  // How many octaves of a higher-rooted copy the note needs: `ceil((key - ceiling) / 12)`, so 1 means a
  // copy one octave up covers it, 2 means two octaves up.
  std::map<int, int> octavesNeeded;
};

struct GameCensus {
  std::string name;
  bool present = false;
  int songs = 0;
  int notes = 0;
  int overCeiling = 0;
  std::array<VoiceCensus, 5> voices{};
  // AFTER the baked fan-out, measured by replaying the emitted ProgramChanges.
  int foldedNotes = 0;
  int foldedProgramChanges = 0;
  int residue = 0;  // notes still above the selected articulation's reach
  std::vector<std::string> samples;
};

const char* voiceName(int voice) {
  switch (voice) {
    case 0: return "pulse12";
    case 1: return "pulse25";
    case 2: return "pulse50";
    case 3: return "pulse75";
    case 4: return "triangle";
    default: return "?";
  }
}

void censusGame(const std::string& path, const std::string& label, int sampleBudget, bool quiet,
                const NesHighPrograms& high, bool fold) {
  GameCensus census;
  census.name = label;
  bool ok = false;
  const std::vector<std::uint8_t> rom = readFile(path, &ok);
  if (!ok) {
    std::printf("%-12s SKIP: %s is absent (fixtures are never committed)\n", label.c_str(), path.c_str());
    return;
  }
  const auto probe = probeNesRom(rom);
  if (probe.game == NesGame::Unknown) {
    std::printf("%-12s SKIP: %s is not a recognised FF1/2/3 image\n", label.c_str(), path.c_str());
    return;
  }
  census.present = true;
  if (!quiet) {
    std::printf("%-12s %s, %d songs (%s)\n", label.c_str(), nesGameId(probe.game), probe.songCount,
                probe.detail.c_str());
  }
  NesTargetOptions options;
  options.highPrograms = fold ? high : NesHighPrograms{};
  for (int song = 0; song < probe.songCount; ++song) {
    const NesRomSong decoded = decodeNesRomSong(rom, song, options);
    if (!decoded.ok) {
      std::printf("    song %2d: FAILED to decode: %s\n", song, decoded.error.c_str());
      continue;
    }
    ++census.songs;
    census.notes += static_cast<int>(decoded.sequence.noteCount);
    const char* name = akseq::codec::nes::nesSongName(probe.game, song);
    int songOver = 0;
    for (const auto& track : decoded.sequence.tracks) {
      // ---- BEFORE the fan-out: the source keys against the BASE articulations ----
      //
      // The program change the fan-out BAKES names an octave copy, and the copy's number is in the kick
      // voice's spare slots — so `nesVoiceOfProgram` would call it a kick and skip everything. The before
      // census therefore keeps the last program that is NOT a copy, which is the voice the line belongs
      // to; the after pass below reads the stream literally, copies included.
      int program = 0;
      for (const Event& e : track.events) {
        if (e.opcode == 0xA1) {
          if (copyReachForProgram(high, e.operand) < 0) program = e.operand;
          continue;
        }
        if (e.category != Category::Note) continue;
        const auto voiceIndex = nesVoiceOfProgram(program);
        const int voice = static_cast<int>(voiceIndex);
        if (voice < 0 || voice >= 5 || !melodic(voiceIndex)) continue;
        const int base = baseKeyFor(voiceIndex);
        const int ceiling = base + kReachSemitones;
        ++census.voices[static_cast<std::size_t>(voice)].notes;
        census.voices[static_cast<std::size_t>(voice)].maxKey =
            std::max(census.voices[static_cast<std::size_t>(voice)].maxKey, e.key);
        if (e.key <= ceiling) continue;
        const int octaves = (e.key - ceiling + 11) / 12;
        ++census.voices[static_cast<std::size_t>(voice)].overCeiling;
        ++census.voices[static_cast<std::size_t>(voice)].octavesNeeded[octaves];
        ++census.overCeiling;
        ++songOver;
        if (static_cast<int>(census.samples.size()) < sampleBudget) {
          char buffer[208];
          std::snprintf(buffer, sizeof(buffer),
                        "song %2d %-26s track %zu tick %6d program %3d (%s) key %3d ceiling %3d -> %d octave(s)",
                        song, name != nullptr ? name : "",
                        static_cast<std::size_t>(&track - decoded.sequence.tracks.data()), e.tick, program,
                        voiceName(voice), e.key, ceiling, octaves);
          census.samples.push_back(buffer);
        }
      }
      // ---- AFTER: replay the EMITTED ProgramChanges and measure what the stream actually selects ----
      int emitted = -1;
      for (const Event& e : track.events) {
        if (e.opcode == 0xA1) {
          emitted = e.operand;
          if (copyReachForProgram(high, emitted) >= 0) ++census.foldedProgramChanges;
          continue;
        }
        if (e.category != Category::Note || emitted < 0) continue;
        const auto voiceIndex = nesVoiceOfProgram(emitted);
        if (!melodic(voiceIndex)) continue;
        int reach = copyReachForProgram(high, emitted);
        if (reach < 0) reach = high.baseCeiling[static_cast<std::size_t>(voiceIndex)];
        if (reach < 0) continue;
        if (e.key > reach) {
          ++census.residue;
          if (!quiet && census.residue <= 3) {
            std::printf("    RESIDUE: song %2d %-24s track %zu key %d beyond the stream's reach %d\n",
                        song, name != nullptr ? name : "",
                        static_cast<std::size_t>(&track - decoded.sequence.tracks.data()), e.key, reach);
          }
        }
      }
    }
    // THE CODEC'S OWN TALLY, once per SONG (the target tally is per conversion, not per track).
    census.foldedNotes += decoded.targetTally.highNotesFolded;
    if (songOver > 0 && !quiet) {
      std::printf("    song %2d %-28s over-ceiling notes %4d\n", song, name != nullptr ? name : "",
                  songOver);
    }
  }
  std::printf(
      "=== %s: %d songs, %d notes; %d above the base register ceiling\n", label.c_str(), census.songs,
      census.notes, census.overCeiling);
  for (int v = 0; v < 5; ++v) {
    const VoiceCensus& voice = census.voices[static_cast<std::size_t>(v)];
    if (voice.notes == 0) continue;
    std::printf("    %-9s notes %5d  max key %3d  over ceiling %5d (", voiceName(v), voice.notes,
                voice.maxKey, voice.overCeiling);
    bool first = true;
    for (const auto& [octaves, count] : voice.octavesNeeded) {
      std::printf("%s+%d oct x%d", first ? "" : ", ", octaves, count);
      first = false;
    }
    std::printf(")\n");
  }
  if (fold) {
    std::printf("    --- AFTER the baked fan-out: %d note(s) re-homed, %d copy ProgramChange(s), "
                "%d note(s) still beyond the stream's reach\n",
                census.foldedNotes, census.foldedProgramChanges, census.residue);
  }
  for (const std::string& sample : census.samples) std::printf("  sample: %s\n", sample.c_str());
}

NesHighPrograms importHighPrograms() {
  std::vector<akseq::codec::nes::NesBankVoiceSpec> specs =
      akseq::codec::nes::nesImportVoiceSpecs();
  akseq::codec::nes::appendNesHighVoiceCopies(specs);
  return akseq::codec::nes::nesHighProgramsForSpecs(specs);
}

}  // namespace

int main(int argc, char** argv) {
  std::vector<std::string> paths;
  int samples = 4;
  bool quiet = false;
  bool fold = true;
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--samples") == 0 && i + 1 < argc) {
      samples = std::atoi(argv[++i]);
      continue;
    }
    if (std::strcmp(argv[i], "--quiet") == 0) {
      quiet = true;
      continue;
    }
    if (std::strcmp(argv[i], "--no-fold") == 0) {
      fold = false;
      continue;
    }
    paths.push_back(argv[i]);
  }
  while (paths.size() < 3) {
    if (paths.empty()) paths.push_back("FF123NES/Final Fantasy (USA).nes");
    else if (paths.size() == 1) paths.push_back("FF123NES/Final Fantasy II (USA) (Proto).nes");
    else paths.push_back("FF123NES/Final Fantasy III (Japan).nes");
  }

  const NesHighPrograms high = importHighPrograms();
  std::printf("=== NES notes above the synthesized bank's register reach ===\n");
  std::printf("(pulses rooted at key %d reach key %d; triangle at key %d reaches key %d)\n",
              kPulseBaseKey, kPulseBaseKey + kReachSemitones, kTriangleBaseKey,
              kTriangleBaseKey + kReachSemitones);
  std::printf("(the bank's octave copies reach: pulse +1 key 96, +2 key 108; triangle +1 key 84, "
              "+2 key 96)\n\n");
  censusGame(paths[0], "FF1 (NES)", samples, quiet, high, fold);
  censusGame(paths[1], "FF2 (NES)", samples, quiet, high, fold);
  censusGame(paths[2], "FF3 (NES)", samples, quiet, high, fold);
  return 0;
}
