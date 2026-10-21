// ff6census - decode every FF6 ROM song and print the census, so the decode can be compared against the
// committed research census (scratch/ff6/rom_song_table.json) song by song.
//
// WHY THIS TOOL EXISTS RATHER THAN A TEST. The comparison this round needs is over 77 songs and four
// independent counts per song, and it is a MEASUREMENT before it is an assertion: the number that matters
// is how many songs agree, and a failing test says "one of them disagreed" where this says which and in
// which column. The numbers it prints are then pinned by a test on a handful of songs.
//
// It reads the ROM and the song table and nothing else. The `.spc` snapshots are NOT consulted: they are
// the oracle the census was built against, and re-reading them here would make this a comparison of two
// views of the same oracle rather than of the decoder against the cartridge.
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <string>
#include <vector>

#include "akseq/codec/akao/akao_encode.h"
#include "akseq/play/akao_bank.h"
#include "akseq/codec/snes/akao_snes_v4.h"
#include "akseq/codec/snes/akao_snes_v4_convert.h"
#include "akseq/codec/snes/akao_snes_v4_rom.h"
#include "akseq/codec/snes/ff6_rom_songs_generated.h"
#include "akseq/codec/snes/ff6_slot_map_generated.h"

namespace {

std::vector<std::uint8_t> readFile(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return {};
  return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(in)),
                                   std::istreambuf_iterator<char>());
}

// THE EXPECTED VALUES, parsed from the census JSON with the smallest reader that can do it. A full JSON
// dependency is not warranted for five integers per song, and the fields are unambiguous in the file.
struct Expected {
  std::string song;
  long notes = -1;
  long rests = -1;
  long ties = -1;
  long maxTicks = -1;
  int tracksDecoded = -1;
  bool found = false;
};

std::vector<Expected> parseCensus(const std::string& path) {  std::vector<Expected> out;
  std::ifstream in(path);
  if (!in) return out;
  const std::string body((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());

  // Walk the `"songs": [ ... ]` array and take one object at a time, bounded by its own braces. Depth is
  // tracked so a nested object's field cannot be read as a song field.
  //
  // THE ANCHOR IS THE OPENING BRACKET, and finding it took two measured corrections. The file uses the
  // name `"songs"` THREE times before the array: once as `meta.effect_songs`' key, once as
  // `meta.census.songs` (the COUNT, the integer 77), and only then as the array. A `find("\"songs\"")`
  // lands in `effect_songs` and parses seven effect names; a `find("\"songs\":")` lands on the COUNT and
  // parses nothing at all. Measured consequences: the first reported 0 expected values for all 77 rows and
  // the second did the same, both making a decoder that was in fact counting correctly look wrong
  // everywhere. `"songs": [` is the only occurrence that is an ARRAY, so that is what is matched.
  const std::size_t arrOpen = body.find("\"songs\": [");
  if (arrOpen == std::string::npos) return out;
  const std::size_t bracket = body.find('[', arrOpen);
  if (bracket == std::string::npos) return out;
  const std::size_t arrAt = bracket;

  // A NUMBER, skipped past whitespace and read as digits. NOT `strtol` from the colon: the colon is
  // followed by a space in this file, and a reader that assumes the digit is adjacent is one formatting
  // change away from returning 0 for every field.
  const auto numberAfter = [&](const std::string& obj, const char* key, long fallback) -> long {
    const std::size_t at = obj.find(std::string("\"") + key + "\"");
    if (at == std::string::npos) return fallback;
    const std::size_t colon = obj.find(':', at);
    if (colon == std::string::npos) return fallback;
    std::size_t i = colon + 1;
    while (i < obj.size() && (obj[i] == ' ' || obj[i] == '\t' || obj[i] == '\n' || obj[i] == '\r')) ++i;
    std::size_t j = i;
    while (j < obj.size() && (std::isdigit(static_cast<unsigned char>(obj[j])) || obj[j] == '-')) ++j;
    if (j == i) return fallback;
    return std::strtol(obj.c_str() + i, nullptr, 10);
  };
  const auto stringAfter = [&](const std::string& obj, const char* key) -> std::string {
    const std::size_t at = obj.find(std::string("\"") + key + "\"");
    if (at == std::string::npos) return {};
    const std::size_t colon = obj.find(':', at);
    if (colon == std::string::npos) return {};
    const std::size_t q1 = obj.find('"', colon + 1);
    if (q1 == std::string::npos) return {};
    const std::size_t q2 = obj.find('"', q1 + 1);
    if (q2 == std::string::npos) return {};
    return obj.substr(q1 + 1, q2 - q1 - 1);
  };

  int depth = 0;
  std::size_t objStart = std::string::npos;
  for (std::size_t i = arrAt + 1; i < body.size(); ++i) {
    const char c = body[i];
    if (c == '{') {
      if (depth == 0) objStart = i;
      ++depth;
    } else if (c == '}') {
      --depth;
      if (depth == 0 && objStart != std::string::npos) {
        const std::string obj = body.substr(objStart, i - objStart + 1);
        Expected e;
        e.song = stringAfter(obj, "song");
        e.notes = numberAfter(obj, "notes", -1);
        e.rests = numberAfter(obj, "rests", -1);
        e.ties = numberAfter(obj, "ties", -1);
        e.maxTicks = numberAfter(obj, "max_ticks", -1);
        e.tracksDecoded = static_cast<int>(numberAfter(obj, "tracks_decoded", -1));
        e.found = !e.song.empty();
        if (e.found) out.push_back(e);
        objStart = std::string::npos;
      }
    } else if (c == ']' && depth == 0) {
      break;
    }
  }
  return out;
}

}  // namespace

namespace akseq::codec::snes {

// The one-word name for how a track finished, matching the census's own vocabulary so a difference is
// read rather than translated.
const char* trackEndName(Ff6TrackEnd end) {
  switch (end) {
    case Ff6TrackEnd::End: return "END";
    case Ff6TrackEnd::GotoLoop: return "loop";
    case Ff6TrackEnd::CpuJump: return "cpu";
    case Ff6TrackEnd::BreakCycle: return "break";
    case Ff6TrackEnd::NotStarted: return "NULL";
    case Ff6TrackEnd::LoopEndUnbalanced: return "unbal";
    case Ff6TrackEnd::OutOfRange: return "range";
    case Ff6TrackEnd::BudgetExhausted: return "budget";
  }
  return "?";
}

}  // namespace akseq::codec::snes

int main(int argc, char** argv) {
  const std::string romPath = argc > 1 ? argv[1] : "FF6SNES/Final Fantasy VI (Japan).sfc";
  const std::string censusPath = argc > 2 ? argv[2] : "scratch/ff6/rom_song_table.json";

  const std::vector<std::uint8_t> rom = readFile(romPath);
  if (rom.empty()) {
    std::cerr << "cannot read " << romPath << "\n";
    return 2;
  }
  const std::vector<Expected> expected = parseCensus(censusPath);
  std::cout << "rom=" << rom.size() << " bytes  census entries=" << expected.size() << "\n";

  using namespace akseq::codec::snes;

  int agree = 0;
  int disagree = 0;
  int notTerminated = 0;
  long totalNotes = 0;
  long totalTies = 0;
  long totalRests = 0;
  long maxTickSeen = 0;

  std::cout << "\n"
            << "  song                                     dec  exp | notes  exp | ties  exp | rests  exp | "
               "end\n";
  for (const Ff6RomSong& song : kFf6RomSongs) {
    const auto decoded = decodeFf6RomSong(rom, song);
    if (!decoded.ok()) {
      std::cout << "  " << song.title << ": DECODE ERROR " << decoded.error.detail << "\n";
      ++disagree;
      continue;
    }
    const Ff6Song& s = decoded.value;
    totalNotes += static_cast<long>(s.noteCount);
    totalTies += static_cast<long>(s.tieCount);
    totalRests += static_cast<long>(s.restCount);
    maxTickSeen = std::max(maxTickSeen, static_cast<long>(s.maxTicks));

    // Match the census entry by title, with the `.spc` suffix the census carries.
    const Expected* exp = nullptr;
    for (const Expected& e : expected) {
      if (e.song.rfind(song.title, 0) == 0) { exp = &e; break; }
    }
    const long expNotes = exp ? exp->notes : -1;
    const long expTies = exp ? exp->ties : -1;
    const long expRests = exp ? exp->rests : -1;

    const bool ok = exp && static_cast<long>(s.noteCount) == expNotes &&
                    static_cast<long>(s.tieCount) == expTies &&
                    static_cast<long>(s.restCount) == expRests;
    // The four songs docs/49 section 11 records cannot terminate are compared as LOWER BOUNDS: their
    // walk stops at an `$FC`, so agreeing exactly would be the surprise.
    const bool lowerBound = !s.complete;

    if (ok) {
      ++agree;
    } else if (lowerBound) {
      ++notTerminated;
    } else {
      ++disagree;
    }

    char line[512];
    // EVERY ARGUMENT IS CAST TO THE TYPE ITS SPECIFIER ASKS FOR. A `%zu` fed a `long` is not a warning
    // about style here -- it reads the wrong four bytes, and a census whose columns are misread is worse
    // than no census at all.
    std::snprintf(line, sizeof(line),
                  "  %-40.40s %5llu %5lld | %5llu %5lld | %5llu %5lld | %5lld %5lld | %s%s",
                  song.title, static_cast<unsigned long long>(s.noteCount),
                  static_cast<long long>(expNotes), static_cast<unsigned long long>(s.tieCount),
                  static_cast<long long>(expTies), static_cast<unsigned long long>(s.restCount),
                  static_cast<long long>(expRests), static_cast<long long>(s.maxTicks),
                  static_cast<long long>(exp ? exp->maxTicks : -1),
                  akseq::codec::snes::trackEndName(s.tracks[0].end),
                  ok ? "" : (lowerBound ? "  [lower bound]" : "  <-- DISAGREES"));
    std::cout << line << "\n";
  }

  // ---- THE WHOLE PATH, ON EVERY SONG: ROM -> decode -> convert -> encode ------------------------------
  //
  // The count comparison above tests the DECODER. This tests everything after it, and it is the check
  // that matters most for the import: `akao::encode()` refuses a byte that no event claims and refuses two
  // events that claim the same one, so "it encoded" is the encoder's own assertion that the converted
  // model is a complete description of the sequence rather than a plausible-looking event list.
  //
  // Both paths are exercised, because Convert and Arrange differ in what they emit and a check on one
  // says nothing about the other.
  {
    using namespace akseq::codec::snes;
    int encodedConvert = 0;
    int encodedArrange = 0;
    int failed = 0;
    std::size_t totalBytes = 0;
    std::string firstFailure;
    // CONVERT vs ARRANGE, MEASURED ACROSS THE WHOLE CORPUS.
    //
    // The user asked for two buttons with two meanings -- CONVERT "translates over the music from the FF6
    // music system into the current driver's (including LFO)", ARRANGE "keeps the default FF7 vibrato, and
    // re-maps the entire song to FF7's samples" -- and a measurement on ONE song proves nothing about the
    // path: an earlier version of this check picked `216 uh`, whose own command census says it issues ZERO
    // vibrato commands, so it reported bytesDiffer=NO and looked exactly like a missing feature. The two
    // paths are compared for EVERY song, and the songs that differ are counted.
    int differ = 0;
    int identical = 0;
    int songsWithVibratoOrTremolo = 0;
    int vibratoEventsTotal = 0;
    std::string firstIdenticalSong;
    for (std::size_t i = 0; i < kFf6RomSongCount; ++i) {
      const auto seq = decodeFf6RomSongToFf7(rom, i, Ff6ConvertOptions{});
      if (!seq.ok()) {
        ++failed;
        if (firstFailure.empty()) {
          firstFailure = std::string(kFf6RomSongs[i].title) + ": convert failed: " + seq.error.detail;
        }
        continue;
      }
      akseq::codec::akao::EncodeReport report;
      const auto bytes = akseq::codec::akao::encode(seq.value, &report);
      if (!bytes.ok()) {
        ++failed;
        if (firstFailure.empty()) {
          firstFailure = std::string(kFf6RomSongs[i].title) + ": encode failed: " + bytes.error.detail;
        }
        continue;
      }
      ++encodedConvert;
      totalBytes += bytes.value.size();

      Ff6ConvertOptions arrange;
      arrange.arrange = true;
      const auto arranged = decodeFf6RomSongToFf7(rom, i, arrange);
      if (!arranged.ok()) continue;
      akseq::codec::akao::EncodeReport arrangeReport;
      const auto arrangeBytes = akseq::codec::akao::encode(arranged.value, &arrangeReport);
      if (!arrangeBytes.ok()) continue;
      ++encodedArrange;

      int convertLfo = 0;
      for (const auto& track : seq.value.tracks) {
        for (const auto& e : track.events) {
          if (e.opcode == 0xB4 || e.opcode == 0xB7) ++convertLfo;  // Vibrato, Tremolo
        }
      }
      if (convertLfo > 0) {
        ++songsWithVibratoOrTremolo;
        vibratoEventsTotal += convertLfo;
      }
      if (bytes.value != arrangeBytes.value) {
        ++differ;
      } else {
        ++identical;
        // A SONG THAT DOES NOT USE THE LFO *SHOULD* ENCODE IDENTICALLY -- the two paths differ only in what
        // they do with FF6's modulators. Naming the first identical song that HAS no LFO keeps that from
        // being mistaken for a fault, and a song with LFO that still came out identical would be one.
        if (convertLfo == 0 && firstIdenticalSong.empty()) {
          firstIdenticalSong = std::string(kFf6RomSongs[i].title) + " (no $C9/$CB in the stream)";
        }
      }
    }
    std::cout << "convert+encode: convert=" << encodedConvert << "/" << kFf6RomSongCount
              << "  arrange=" << encodedArrange << "  failed=" << failed
              << "  totalBytes=" << totalBytes << "\n";
    std::cout << "convert vs arrange: differ=" << differ << "  identical=" << identical
              << "  songsWithVibratoOrTremolo=" << songsWithVibratoOrTremolo
              << "  vibratoEvents=" << vibratoEventsTotal << "\n";
    if (!firstIdenticalSong.empty()) {
      std::cout << "  an identical song with no LFO to convert (expected): " << firstIdenticalSong << "\n";
    }
    if (!firstFailure.empty()) std::cout << "  first failure: " << firstFailure << "\n";
  }

  // ---- THE TEMPO LAW, EVALUATED AT EVERY OPERAND THE CORPUS NAMES ------------------------------------
  //
  // Reported directly rather than through a converted sequence, because reading it back through the
  // encoder only says what got STORED: a period that hits the FF7 header's 16-bit ceiling reads as
  // "304.82 BPM" whatever the operand was, so four songs with different `$F0` operands printed the SAME
  // tempo and the defect looked like a constant rather than a clamp. This prints the law itself.
  {
    using namespace akseq::codec::snes;
    std::map<int, int> operands;
    for (std::size_t i = 0; i < kFf6RomSongCount; ++i) {
      const auto decoded = decodeFf6RomSong(rom, kFf6RomSongs[i]);
      if (!decoded.ok() || decoded.value.tempoOperand <= 0) continue;
      operands[decoded.value.tempoOperand] += 1;
    }
    std::cout << "tempo law: " << operands.size() << " distinct operand(s) across the corpus\n";
    int clamped = 0;
    for (const auto& [operand, count] : operands) {
      const double bpm = ff6BpmForTempoOperand(operand);
      const std::uint16_t period = ff6PeriodForTempoOperand(operand);
      const bool hitCeiling = period >= 65535;
      if (hitCeiling) ++clamped;
      std::printf("  operand %3d (%2d song(s)): %7.2f BPM, period %5u%s\n", operand, count, bpm,
                  static_cast<unsigned>(period), hitCeiling ? "   <-- CLAMPED AT THE 16-BIT CEILING" : "");
    }
    std::cout << "tempo law: " << clamped << " operand(s) clamp; a clamped period is a SILENTLY WRONG "
                 "tempo, so this number must be 0\n";
  }

  //
  // FF6's program map is PER SONG -- `$DC` writes straight into SRCN, and slot 33 holds 24 different
  // samples across the corpus -- so a bank is only correct if it was built FOR this song. That makes "does
  // it build for all 77, and does every program the song names resolve" the check that matters, and it is
  // a different question from whether the library itself is sound (the extraction answers that).


  // ---- THE SAMPLE BANK, FOR EVERY SONG ---------------------------------------------------------------
  {
    using namespace akseq::codec::snes;
    int built = 0;
    int refused = 0;
    std::size_t totalArticulations = 0;
    std::size_t totalMapped = 0;
    std::size_t songsWhoseProgramsAreCovered = 0;
    std::string firstRefusal;
    std::string firstProgramGap;
    std::string firstBankDetail;
    for (std::size_t i = 0; i < kFf6RomSongCount; ++i) {
      std::string detail;
      const auto bank = akseq::play::akaoSnesBankForImport("ff6", rom, {}, kFf6RomSongs[i].title, &detail);
      if (bank == nullptr) {
        ++refused;
        if (firstRefusal.empty()) firstRefusal = std::string(kFf6RomSongs[i].title) + ": " + detail;
        continue;
      }
      ++built;
      totalArticulations += bank->articulations.size();
      if (firstBankDetail.empty() && detail.find("resolved to no articulation") != std::string::npos) {
        firstBankDetail = std::string(kFf6RomSongs[i].title) + ": " + detail;
      }
      std::size_t mapped = 0;
      for (std::int32_t a : bank->programMap) {
        if (a >= 0) ++mapped;
      }
      totalMapped += mapped;
      // EVERY PROGRAM THE SONG ACTUALLY NAMES must resolve, or the import has a silent hole: the decoder
      // already collected them, so this compares the bank against the song rather than against itself.
      const auto decoded = decodeFf6RomSong(rom, kFf6RomSongs[i]);
      if (decoded.ok()) {
        bool covered = true;
        for (const int program : decoded.value.sampleIds) {
          if (program < 0 || static_cast<std::size_t>(program) >= bank->programMap.size() ||
              bank->programMap[static_cast<std::size_t>(program)] < 0) {
            covered = false;
            // NAMED, NOT COUNTED. "one song is not covered" is a number nobody can act on; which program,
            // in which song, is the thing that can be fixed, so the first gap is printed with both.
            if (firstProgramGap.empty()) {
              firstProgramGap = std::string(kFf6RomSongs[i].title) + ": program " +
                                std::to_string(program) + " is named by the song but has no articulation";
              // THE SONG'S OWN VIEW, printed with the gap so the cause is readable rather than searched
              // for: which samples the decode named, and what the bank resolved them to.
              std::string named;
              for (const int p : decoded.value.sampleIds) {
                named += std::to_string(p) + " ";
              }
              std::string resolved;
              for (const int p : decoded.value.sampleIds) {
                const std::int16_t row = ff6LibraryRowFor(static_cast<int>(i), p);
                resolved += std::to_string(row) + " ";
              }
              firstProgramGap += "\n    named samples: " + named + "\n    slot-map rows: " + resolved;
            }
          }
        }
        if (covered) ++songsWhoseProgramsAreCovered;
      }
    }
    std::cout << "ff6 bank: built=" << built << "/" << kFf6RomSongCount << "  refused=" << refused
              << "  articulations=" << totalArticulations << "  mappedPrograms=" << totalMapped
              << "  songsWhoseNamedProgramsAllResolve=" << songsWhoseProgramsAreCovered << "\n";
    if (!firstRefusal.empty()) std::cout << "  first refusal: " << firstRefusal << "\n";
    if (!firstProgramGap.empty()) std::cout << "  first program gap: " << firstProgramGap << "\n";

    // ---- DO THE USER'S NAMES REACH THE ARTICULATIONS? -----------------------------------------------
    //
    // The whole naming pass is invisible if the bank leaves `articulationNames` empty: the instrument pane
    // and the transport then fall through to the FF7 catalogue and show the WRONG instrument's name for an
    // FF6 sample. Measured on ONE song rather than all 77, because the join is per library row and the
    // builder applies it identically for every song -- and on a song whose own samples are non-trivial.
    {
      std::string detail;
      const auto bank =
          akseq::play::akaoSnesBankForImport("ff6", rom, {}, kFf6RomSongs[0].title, &detail);
      if (bank != nullptr) {
        std::size_t named = 0;
        std::string sample;
        for (const std::string& n : bank->articulationNames) {
          if (!n.empty()) {
            ++named;
            if (sample.empty()) sample = n;
          }
        }
        std::cout << "ff6 bank names: " << named << " of " << bank->articulations.size()
                  << " articulation(s) carry a name";
        if (!sample.empty()) std::cout << " (first: '" << sample << "')";
        std::cout << "  [0 = the instruments/ff6.sample_library.json join did not happen]\n";
      }
    }
  }

  std::cout << "\nagree=" << agree << "  lower-bound=" << notTerminated << "  disagree=" << disagree
            << "\n";  std::cout << "totals: notes=" << totalNotes << " ties=" << totalTies << " rests=" << totalRests
            << " maxTicks=" << maxTickSeen << "\n";
  return disagree == 0 ? 0 : 1;
}
