// ff5tempo - the FF5 tempo census: which song's tempo the decoder finds, what BPM the converter
// emits for it, and what the sequence's own length says about the tick grid.
//
// WHY IT EXISTS. The user reports FF5 tempo as INCONSISTENT, and docs/44 7.3e leaves the SCALE
// unresolved. Those are two different faults and this tool separates them:
//   * a song that never yields a $F3 operand falls back to kFf5TempoDefaultOperand, so it is the
//     only one of 67 that plays at a tempo nobody measured - an INCONSISTENCY, not a scale error;
//   * every song is scaled by the same law, so a scale error is a UNIFORM factor.
// Printing the operand, whether it was recovered or defaulted, the emitted period and the DURATION
// OF THE `$F3`-FIRST TRACK in ticks makes both visible at once.
//
// Usage: ff5tempo [rom] [--csv]
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/akao_snes_v3.h"
#include "akseq/codec/snes/akao_snes_v3_convert.h"
#include "akseq/codec/snes/akao_snes_v3_rom.h"
#include "akseq/codec/snes/ff5_rom_verified_generated.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

using namespace akseq::codec;

namespace {

std::vector<std::uint8_t> readFile(const char* path) {
  std::vector<std::uint8_t> out;
  std::FILE* f = std::fopen(path, "rb");
  if (f == nullptr) return out;
  std::fseek(f, 0, SEEK_END);
  const long n = std::ftell(f);
  std::fseek(f, 0, SEEK_SET);
  out.resize(static_cast<std::size_t>(n));
  if (std::fread(out.data(), 1, out.size(), f) != out.size()) out.clear();
  std::fclose(f);
  return out;
}

// How many `$F3` events a track carries, and the FIRST operand in it - the driver's tempo is
// sequencer state, so the first one walked is the song's; the COUNT is what says whether a song
// changes tempo mid-way (which this model cannot express).
struct TrackTempo {
  int count = 0;
  int first = -1;
  int last = -1;
  bool varies = false;
};

TrackTempo trackTempo(const snes::Ff5Track& t) {
  TrackTempo out;
  for (const auto& ev : t.events) {
    if (ev.opcode != 0xF3) continue;
    if (ev.operandBytes < 1) continue;
    const int v = ev.raw[0];
    if (out.count == 0) out.first = v;
    else if (v != out.last) out.varies = true;
    out.last = v;
    ++out.count;
  }
  return out;
}

}  // namespace

int main(int argc, char** argv) {
  const char* romPath = "FF5SNES/Final Fantasy V (Japan).sfc";
  bool csv = false;
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--csv") == 0) csv = true;
    else romPath = argv[i];
  }
  const std::vector<std::uint8_t> rom = readFile(romPath);
  if (rom.empty()) {
    std::printf("cannot read %s\n", romPath);
    return 2;
  }

  const auto& songs = snes::kFf5RomSongs;
  if (csv) {
    std::printf("index,title,verified,operand,from_seq,from_state,recovered,period,bpm,"
                "f3_events,f3_varies,zp_tempo,emitted_tempos,first_emitted_bpm,seq_length,ticks,"
                "tracks,notes\n");
  }
  int recoveredCount = 0;
  int defaultedCount = 0;
  int zpAgrees = 0;
  int zpNonZero = 0;
  std::vector<int> operands;
  std::vector<int> zpTempos;

  for (std::size_t i = 0; i < songs.size(); ++i) {
    const std::string title(songs[i].title);
    const auto image = snes::buildFf5SpcFromRom(rom, songs[i]);
    if (!image.ok()) {
      std::printf("# %2zu %-40s IMAGE FAILED: %s\n", i, title.c_str(),
                  image.error.detail.c_str());
      continue;
    }
    const auto decoded = snes::decodeFf5SpcSong(*image);
    if (!decoded.ok()) {
      std::printf("# %2zu %-40s DECODE FAILED: %s\n", i, title.c_str(),
                  decoded.error.detail.c_str());
      continue;
    }
    const snes::Ff5Song& song = decoded.value;

    int f3Total = 0;
    bool f3Varies = false;
    for (const auto& t : song.tracks) {
      const TrackTempo tt = trackTempo(t);
      f3Total += tt.count;
      if (tt.varies) f3Varies = true;
    }

    // WHAT THE CONVERTED SEQUENCE ACTUALLY PLAYS. The decoder's operand is the source, but the
    // EMITTED 0xE8 is what the transport reads, so it is read back from the converted sequence and
    // turned into BPM through the player's own law. Two faults are separated by this column: a
    // wrong operand, and a right operand encoded wrongly.
    const auto converted = snes::convertFf5SongToFf7(song, snes::Ff5ConvertOptions{});
    int emittedTempos = 0;
    double firstEmittedBpm = 0.0;
    if (converted.ok() && !converted.value.tracks.empty()) {
      for (const auto& t : converted.value.tracks) {
        for (const auto& ev : t.events) {
          if (ev.opcode != 0xE8 || ev.operandBytes < 2) continue;
          const int period = static_cast<int>(ev.raw[0] | (ev.raw[1] << 8));
          const double bpm = 60.0 / (48.0 * (65536.0 / static_cast<double>(period)) *
                                     (0x43D1 / (33868800.0 / 8.0)));
          if (emittedTempos == 0) firstEmittedBpm = bpm;
          ++emittedTempos;
        }
      }
    }
    const bool recovered = song.tempoOperand > 0;
    const int operand = recovered ? song.tempoOperand : snes::kFf5TempoDefaultOperand;
    const double bpm = snes::ff5BpmForTempoOperand(operand);
    const std::uint16_t period = snes::ff5PeriodForTempoOperand(operand);
    const long ticks = static_cast<long>(song.tracks.empty() ? 0 : song.tracks[0].endTick);

    // THE GAME'S OWN RUNTIME TEMPO. The zero page in the generated table is the state the game
    // itself wrote when it started this song, so `dp $7D` there is the tempo the cartridge had --
    // an INDEPENDENT answer to "what is this song's tempo", needing no decode at all. If the
    // decoder's operand disagrees with it, one of the two is wrong.
    const int zpTempo = snes::kFf5ZeroPages[i][0x7D];
    if (zpTempo != 0) ++zpNonZero;
    if (recovered && zpTempo == song.tempoOperand) ++zpAgrees;
    if (zpTempo != 0) zpTempos.push_back(zpTempo);

    if (recovered) {
      ++recoveredCount;
      operands.push_back(song.tempoOperand);
    } else {
      ++defaultedCount;
    }

    if (csv) {
      std::printf("%zu,\"%s\",%d,%d,%d,%d,%d,%u,%.3f,"
                  "%d,%d,%d,%d,%.3f,%d,%ld,%zu,%zu\n",
                  i, title.c_str(), snes::ff5RomSongIsVerified(i) ? 1 : 0, operand,
                  song.tempoFromSequence ? 1 : 0, song.tempoFromSongState ? 1 : 0, recovered ? 1 : 0,
                  period, bpm, f3Total, f3Varies ? 1 : 0, zpTempo, emittedTempos, firstEmittedBpm,
                  static_cast<int>(song.loadPc), ticks, song.tracks.size(),
                  static_cast<std::size_t>(song.noteCount));
    } else {
      std::printf("%2zu %-38s %s op %3d -> %7.2f BPM  emits %d tempo(s), first %7.2f  $F3x%d%s\n",
                  i, title.c_str(),
                  song.tempoFromSequence ? "SEQ " : (song.tempoFromSongState ? "STATE" : "DEFAULT"),
                  operand, bpm, emittedTempos, firstEmittedBpm, f3Total,
                  f3Varies ? "  <-- F3 VARIES" : "");
    }
  }

  std::printf("\nrecovered %d, defaulted %d, of %zu\n", recoveredCount, defaultedCount,
              songs.size());
  std::printf("zero-page dp$7D nonzero in %d song(s); decoder operand agrees with it in %d\n",
              zpNonZero, zpAgrees);
  std::vector<int> distinct = operands;
  std::sort(distinct.begin(), distinct.end());
  distinct.erase(std::unique(distinct.begin(), distinct.end()), distinct.end());
  std::printf("distinct recovered operands: %zu ->", distinct.size());
  for (const int v : distinct) std::printf(" %d", v);
  std::printf("\n");
  std::sort(zpTempos.begin(), zpTempos.end());
  zpTempos.erase(std::unique(zpTempos.begin(), zpTempos.end()), zpTempos.end());
  std::printf("distinct zero-page dp$7D: %zu ->", zpTempos.size());
  for (const int v : zpTempos) std::printf(" %d", v);
  std::printf("\n");
  return 0;
}
