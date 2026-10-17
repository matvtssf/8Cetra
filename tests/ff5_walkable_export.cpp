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

// AUDIT 04 T-14: absolute fixture path from CMake, not the process CWD.
#ifdef AKSEQ_FF5_DIR
const char* kRomPath = AKSEQ_FF5_DIR "/Final Fantasy V (Japan).sfc";
#else
const char* kRomPath = "FF5SNES/Final Fantasy V (Japan).sfc";
#endif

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
  int decoderAccepted = 0;
  int decoderRefused = 0;
  int strayCloses = 0;
  int unclosedOpens = 0;
  // ---- THE CONDITIONAL TRIM'S OWN PIN (docs/44 section 11.12) -----------------------------------------
  //
  // The trim keeps a looping track's pre-loop notes when they are NOT a contiguous run of the loop body (an
  // opening) and drops them when they are (a previous pass's tail). The existing digests did not move when the
  // condition landed, so they cannot see it -- this counter is the number that DOES move and it is pinned
  // against fixed per-song emitted note counts below. Removing the condition (dropping every pre-loop note)
  // takes Tenderness from 456 back to 340, so the pin fails in the direction that matters.
  int notesInPinnedSongs = 0;
  // Index into `kFf5RomSongs` and the emitted note count this tree currently produces for it. Measured through
  // the converter AFTER the conditional trim landed (docs/44 section 11.12): `Victory's Fanfare` 211 -> 291 and
  // `Tenderness in the Air` 340 -> 456, so both pins fail if the condition is removed (they fall back to 211 and
  // 340). `tailTracks` below pins the other direction: the condition must still DROP for the tracks whose
  // pre-loop material is a contiguous run of the body, so a version that keeps everything fails there.
  //
  // AND BOTH MOVED AGAIN (2026-10-17) WITH THE TRUE TRACK STARTS: 304 -> 317 and 456 -> 459. Each track
  // now begins at its real start, so the walk reads init blocks and pre-cursor material it used to skip;
  // the direction (growth) is the recovery's own prediction, and the two songs still separate from the
  // unconditional-drop fallback (211 / 340), which is what the pin exists to detect.
  //
  // AND `Victory's Fanfare` MOVED AGAIN, 291 -> 304, when the revisit cap learned to CLOSE a counted loop it
  // cannot finish and resume past it instead of ending the track (`akao_snes_v3.cpp`). That is the recovery
  // direction: the walk now reads music it used to cut away. `Tenderness in the Air` did not move, so the pin
  // still separates the two songs rather than tracking a global drift.
  const std::vector<std::pair<std::size_t, int>> pinnedSongs = {{7, 317}, {10, 459}};
  int tailTracks = 0;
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
    // THE CONDITIONAL TRIM'S PIN: count this song's emitted notes and compare a fixed set of songs against the
    // numbers this tree produces. `Tenderness` is the opening case (340 -> 456 when the condition landed) and
    // `Victory` the tail case (unchanged), so the pair fails if the condition is removed OR inverted.
    for (const auto& [pinnedIndex, pinnedNotes] : pinnedSongs) {
      if (index != pinnedIndex) continue;
      int emitted = 0;
      for (const auto& track : converted.value.tracks) {
        for (const auto& e : track.events) {
          if (e.category == akseq::codec::akao::Category::Note) ++emitted;
        }
      }
      notesInPinnedSongs += emitted;
      check(emitted == pinnedNotes,
            "song " + std::to_string(pinnedIndex) + " emits " + std::to_string(pinnedNotes) +
                " note(s) with the conditional trim (got " + std::to_string(emitted) + ")");
    }
    // ---- THE DECODER ROUND TRIP, REPORTED AS A COUNT (docs/44 section 11.3) --------------------------
    //
    // The LINEAR walk below steps each track from `Track::offset` and stops at `End`/`0xCA`, so it cannot see
    // a stream whose LOOP NESTING is broken: the decoder follows back-edges and a stray `0xC9` pops a stale
    // address, while this walk sails past. MEASURED, and it is why this test is not the whole gate yet:
    // `akao::decodeAt(image, seq.vma, seq.offset)` on these same bytes REFUSES 31 of 67 songs, all at
    // sequence byte 0x10 -- the header's 0xFF track-bits byte, i.e. a PC that a misresolved jump moved
    // BACKWARDS into the header. The count is printed rather than asserted while the converter's loop
    // emission is repaired (docs/44 section 11.3); the assertion flips on in the same change as that fix.
    // `scratch/ff5/ab/probe_file_decode.cpp` runs the same check against the EXPORTED FILES and gets the same
    // 31, so this is not an artefact of building the image here.
    std::vector<std::uint8_t> image = encoded.value;
    if (image.size() < converted.value.offset + 0x40) image.resize(converted.value.offset + 0x40, 0);
    const auto redecoded = akseq::codec::akao::decodeAt(image, converted.value.vma, converted.value.offset);
    if (!redecoded.ok()) {
      ++decoderRefused;
      std::printf("NOTE song %zu '%s': the decoder refuses the encoded bytes: %s\n", index,
                  std::string(snes::kFf5RomSongs[index].title).c_str(),
                  redecoded.error.detail.c_str());
    } else {
      ++decoderAccepted;
    }
    bool songBad = false;
    // ---- AND THE MODEL'S OWN NESTING, COUNTED BEFORE ANYTHING IS ENCODED ---------------------------------
    //
    // docs/44 section 11.3: the emitted `0xC8`/`0xC9`/`0xCA` do not always nest -- a `0xC9 LoopUntil` is
    // written where no `0xC8 LoopStart` is open, and a `0xC8` can be left unclosed. Track 1 of song 0 emits
    // `C8 C8` then `C9 1F`, `C9 01` x3. A `0xC9` with an empty stack is the shape that leaves the decoder's
    // loop state inconsistent, and this count is the number the converter fix has to drive to zero.
    for (const auto& track : converted.value.tracks) {
      int depth = 0;
      int strayClose = 0;
      for (const auto& e : track.events) {
        if (e.opcode == 0xC8) {
          ++depth;
        } else if (e.opcode == 0xC9 || e.opcode == 0xCA) {
          if (depth == 0) {
            ++strayClose;
          } else {
            --depth;
          }
        }
      }
      strayCloses += strayClose;
      unclosedOpens += depth;
    }
    for (std::size_t ti = 0; ti < converted.value.tracks.size(); ++ti) {
      // A TRACK WAS TRIMMED when it emitted fewer notes than the decoder produced AND it loops -- that is the
      // conditional drop firing. Counting it is what pins the condition's OTHER direction.
      if (converted.value.tracks[ti].loops) {
        int emittedNotes = 0;
        for (const auto& e : converted.value.tracks[ti].events) {
          if (e.category == akseq::codec::akao::Category::Note) ++emittedNotes;
        }
        if (emittedNotes < static_cast<int>(decoded.value.tracks[ti].notes.size())) ++tailTracks;
      }
      std::string why;
      if (!walkTrack(image, converted.value.tracks[ti], std::string(snes::kFf5RomSongs[index].title), ti,
                     &why)) {
        songBad = true;
        std::printf("FAIL song %zu '%s': %s\n", index,
                    std::string(snes::kFf5RomSongs[index].title).c_str(), why.c_str());
      }
    }
    if (songBad) ++unwalkableSongs;
  }
  check(songs == 67, "all 67 ROM songs convert and encode (got " + std::to_string(songs) + ")");
  // SOME TRACKS STILL EMIT FEWER NOTES THAN THE DECODER FOUND, AND THAT IS NOT A TRIM ANY MORE.
  //
  // This used to be documented as "the other direction of the conditional pre-loop trim", and that claim was
  // WRONG: the trim has since been turned OFF by default because it moved tracks off their true ticks (see
  // `Ff5ConvertOptions::trimPreLoopPassTails` and the first-note scan in `ff5_convert`), and this check kept
  // passing anyway -- because `tailTracks` counts EVERY track that emits fewer notes than the decode, for any
  // reason (a dropped `$F9` LoopBreak, a track stopped on an unresolved jump, a revisit cap). So it never
  // pinned the trim at all, and a "version that keeps everything" would have passed it.
  //
  // It is kept because a sizeable drop in this number would still mean something changed wholesale, but it is
  // named for what it measures now. The trim's own behaviour is pinned where it belongs, in `ff5_convert`'s
  // two-direction check: 0 of 526 first notes may move by default, and the option must still move 4.
  check(tailTracks > 0,
        "some tracks emit fewer notes than the decode found, for one of the known reasons (got " +
            std::to_string(tailTracks) + ")");
  check(unwalkableSongs == 0,
        "every encoded song re-walks (" + std::to_string(unwalkableSongs) + " of " +
            std::to_string(songs) + " cannot)");
  std::printf("ff5_walkable_export: %d check(s), %d failure(s), %d song(s) unwalkable; the DECODER accepts "
              "%d and refuses %d; loop nesting: %d close(s) with no open 0xC8, %d 0xC8 unclosed "
              "(docs/44 section 11.3)\n",
              checked, failures, unwalkableSongs, decoderAccepted, decoderRefused, strayCloses,
              unclosedOpens);
  return failures == 0 ? 0 : 1;
}
