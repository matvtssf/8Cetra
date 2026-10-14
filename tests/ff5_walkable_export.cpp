// THE EXPORT MUST BE WALKABLE: THE BYTES THE CONVERTER WROTE, RE-READ BY THE SAME TABLE THE DECODER USES.
//
// WHY THIS EXISTS BESIDE `ff5_opcode_widths`. That test checks each emitted command's OPERAND COUNT against
// `opcodeInfo` -- a property of the MODEL. It cannot see a stream that no reader can walk, because a model with
// correct widths can still be laid out into bytes whose operand runs and terminators do not close. Measured:
// `psfinfo --disasm` refuses the export of 25 of 67 FF5 ROM songs with
//   error: UnknownOpcode: track 1: opcode 0xFF has no established meaning (VGMTrans maps it to EVENT_UNIMPLEMENTED)
// while this suite was green, and `UnknownOpcode` is precisely "the file the oracle is handed cannot be read".
//
// WHAT IT DOES, per song: convert the ROM song to an AKAO sequence, ENCODE it to bytes with the same encoder the
// export path uses, and then WALK THOSE BYTES from the model's own layout (`Track::offset`, `loopPoint`,
// `loopEnd`) -- advancing by `opcodeInfo(opcode).operands + 1` and requiring every byte it lands on to be a
// command the table calls known, until the track's End or its loop back-edge. A byte that is not a command is a
// failure naming the track, the offset and the byte, which is the same sentence the oracle produces.
//
// It runs the ROM path when the fixture is present and exits 3 (CTest SKIP) otherwise, like the other FF5 tests.
#include "akseq/codec/akao/akao_encode.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/akao_snes_v3_convert.h"
#include "akseq/codec/snes/akao_snes_v3_rom.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {

const char* kRomPath = "FF5SNES/Final Fantasy V (Japan).sfc";

int failures = 0;
int checked = 0;

void check(bool condition, const std::string& what) {
  if (condition) {
    ++checked;
    return;
  }
  ++failures;
  std::printf("FAIL %s\n", what.c_str());
}

// WALK ONE TRACK'S BYTES. `base` is the byte offset of the sequence's first byte in `bytes`.
bool walkTrack(const std::vector<std::uint8_t>& bytes, const akseq::codec::akao::Track& track,
               const std::string& song, std::size_t trackIndex, std::string* why) {
  namespace akao = akseq::codec::akao;
  // `song` is carried for a caller that wants to name the song in a diagnostic; this walker's own message
  // names the TRACK and the offset, because that is what the oracle's sentence contains. Referenced rather
  // than dropped so the parameter stays available and the build stays at zero warnings (/W4 C4100).
  (void)song;
  std::uint32_t pc = track.offset;
  for (std::size_t step = 0; step < 200000; ++step) {
    if (pc >= bytes.size()) {
      *why = "walked past the end of the encoded sequence";
      return false;
    }
    const std::uint8_t op = bytes[pc];
    const akao::OpcodeInfo info = akao::opcodeInfo(op);
    if (!info.known && op >= 0xA0) {
      *why = "track " + std::to_string(trackIndex) + " at +0x" + std::to_string(pc) + ": opcode 0x" +
             std::to_string(op) + " has no established meaning";
      return false;
    }
    const bool isEnd = op == 0xA0;
    const bool isLoopAgain = op == 0xCA;
    pc += 1u + static_cast<std::uint32_t>(info.operands);
    if (isEnd || isLoopAgain) return true;
  }
  *why = "track " + std::to_string(trackIndex) + " never terminated within 200000 commands";
  return false;
}

}  // namespace

int main() {
  namespace snes = akseq::codec::snes;
  if (!std::filesystem::exists(kRomPath)) {
    std::printf("SKIP: %s is not present\n", kRomPath);
    return 3;
  }
  std::ifstream in(kRomPath, std::ios::binary);
  if (!in) {
    std::printf("SKIP: %s cannot be read\n", kRomPath);
    return 3;
  }
  const std::vector<std::uint8_t> rom((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  if (!snes::probeFf5Rom(rom).isFf5Rom) {
    std::printf("SKIP: %s is not the FF5 ROM this table was built for\n", kRomPath);
    return 3;
  }

  int songs = 0;
  int unwalkableSongs = 0;
  for (std::size_t index = 0; index < snes::kFf5RomSongs.size(); ++index) {
    const auto spc = snes::buildFf5SpcFromRom(rom, snes::kFf5RomSongs[index]);
    if (!spc.ok()) continue;
    snes::Ff5DecodeOptions dopt;
    dopt.jumpBaseFromZeroPage = true;
    const auto decoded = snes::decodeFf5SpcSong(spc.value, dopt);
    if (!decoded.ok()) continue;
    snes::Ff5ConvertOptions copt;
    copt.songSampleIds = decoded.value.sampleIds;
    copt.useSampleIdsAsPrograms = true;
    const auto converted = snes::convertFf5SongToFf7(decoded.value, copt);
    if (!converted.ok()) continue;
    const auto encoded = akseq::codec::akao::encode(converted.value);
    if (!encoded.ok()) continue;
    ++songs;
    bool songBad = false;
    for (std::size_t t = 0; t < converted.value.tracks.size(); ++t) {
      std::string why;
      if (!walkTrack(encoded.value, converted.value.tracks[t],
                     std::string(snes::kFf5RomSongs[index].title), t, &why)) {
        songBad = true;
        std::printf("FAIL song %zu '%s': %s\n", index,
                    std::string(snes::kFf5RomSongs[index].title).c_str(), why.c_str());
      }
    }
    if (songBad) ++unwalkableSongs;
  }
  check(songs == 67, "all 67 ROM songs convert and encode (got " + std::to_string(songs) + ")");
  check(unwalkableSongs == 0,
        "every encoded song re-walks (" + std::to_string(unwalkableSongs) + " of " +
            std::to_string(songs) + " cannot)");
  std::printf("ff5_walkable_export: %d check(s), %d failure(s), %d song(s) unwalkable\n", checked, failures,
              unwalkableSongs);
  return failures == 0 ? 0 : 1;
}
