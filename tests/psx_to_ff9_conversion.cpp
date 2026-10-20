// Akao Sequencer — the PlayStation non-AKAO sources converted to the FF9 AKAO VERSION_3_2 target.
//
// WHY THIS TEST EXISTS. The user's default-target instruction for these imports is explicit: "by default
// we are going to have it convert to the Final Fantasy IX Akao driver." The importers' own tests prove
// their decode; docs/104 specifies the conversion laws; this test proves the CHAIN end to end on real
// songs:
//
//     a real FF5 PSX / FF6 PSX / Chrono Trigger PSX / FF1 Origins document
//        -> codec::psx import (canonical FF7-shaped Sequence + synthesized sample bank)
//        -> driver::OutputDriver "ff9" (the FF9 V3_2 writer, with a zero 0xF0000-byte driver base)
//        -> codec::akao::importFf9 (the project's own FF9 reader)
//
// and asserts the result is a real, playable FF9 document: a non-empty converted sequence, notes inside
// the key range, a tempo map, a non-empty sample collection, and a note count that survives the mapping
// within the documented losses (overlap/chord handling and dropped unrepresentable effects are counted
// by the conversion report; the threshold here is loose enough to be honest about that, and the writer's
// own strict checks are `tests/v3_encode.cpp`'s).
//
// Fixture-dependent: exits 3 (CTest SKIP) when the source sets or FF9PSF are absent, like the other
// fixture tests. `AKSEQ_FF5PSX_DIR`, `AKSEQ_FF6PSX_DIR`, `AKSEQ_CTPSX_DIR`, `AKSEQ_FF9_DIR` override.
#include "akseq/codec/akao/akao_ff9_import.h"
#include "akseq/codec/psx/sntp_import.h"
#include "akseq/codec/psx/sony_seq_import.h"
#include "akseq/driver/registry.h"
#include "akseq/play/akao_bank.h"
#include "akseq/psf/psf_file.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <tuple>
#include <vector>

namespace {

namespace fs = std::filesystem;

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", what.c_str());
  }
}

std::string fixtureFile(const char* dir, const char* name) {
  return (fs::path(AKSEQ_SOURCE_DIR) / dir / name).string();
}

// An environment variable's value, empty when unset. (`std::getenv` is flagged as unsafe by MSVC's
// deprecation warnings and this tree builds warning-free, so the guarded form is used on Windows.)
std::string environmentValue(const char* name) {
#if defined(_MSC_VER)
  char* buffer = nullptr;
  std::size_t size = 0;
  if (_dupenv_s(&buffer, &size, name) == 0 && buffer != nullptr) {
    std::string value(buffer);
    std::free(buffer);
    return value;
  }
  return {};
#else
  const char* value = std::getenv(name);
  return value != nullptr ? std::string(value) : std::string();
#endif
}

bool flattenFixture(const std::string& path, std::vector<std::uint8_t>& image,
                    std::uint32_t& loadVma, std::string& detail) {
  auto chain = akseq::psf::loadChain(path);
  if (!chain.ok()) {
    detail = "chain: " + std::string(akseq::base::codeName(chain.error.code));
    return false;
  }
  auto program = akseq::psf::flatten(chain.value);
  if (!program.ok()) {
    detail = "flatten: " + program.error.detail;
    return false;
  }
  image = std::move(program.value.image);
  loadVma = program.value.loadVma;
  return true;
}

std::size_t noteCount(const akseq::codec::akao::Sequence& sequence) {
  std::size_t notes = 0;
  for (const auto& track : sequence.tracks) {
    for (const auto& event : track.events) {
      if (event.category == akseq::codec::akao::Category::Note) ++notes;
    }
  }
  return notes;
}

bool allKeysInRange(const akseq::codec::akao::Sequence& sequence) {
  for (const auto& track : sequence.tracks) {
    for (const auto& event : track.events) {
      if (event.category == akseq::codec::akao::Category::Note &&
          (event.key < 0 || event.key > 127)) {
        return false;
      }
    }
  }
  return true;
}

// THE NOTES OF EACH TRACK IN EXECUTION ORDER. The conversion gate compares the FIRST PASS of the
// converted song with the source: when the source loops (CC99/CC6 or a TOSE 0x8x/0x85 loop), the model
// carries a loop start plus a loop end, the V3 writer emits the equivalent loop opcodes, and the FF9
// importer unrolls that loop (docs/69 §5: the walk unrolls the song loop; an infinite loop runs to the
// 400,000-tick guard). Comparing raw note totals would therefore compare "source once" with "converted
// as many passes as fit" and is not a meaningful identity — comparing the source-length prefix of each
// track IS, because the first pass is the music the user hears before the loop repeats.
std::vector<std::vector<int>> trackNoteKeys(const akseq::codec::akao::Sequence& sequence) {
  std::vector<std::vector<int>> keys;
  keys.reserve(sequence.tracks.size());
  for (const auto& track : sequence.tracks) {
    std::vector<int> trackKeys;
    for (const auto& event : track.events) {
      if (event.category == akseq::codec::akao::Category::Note) trackKeys.push_back(event.key);
    }
    keys.push_back(std::move(trackKeys));
  }
  return keys;
}

// THE NOTES OF EACH TRACK WITH THE DATA A CONVERSION COULD LOSE THEM BY: key, start tick, written span.
struct NoteShape {
  int key = 0;
  std::int32_t tick = 0;
  std::int32_t duration = 0;
};

std::vector<std::vector<NoteShape>> trackNoteShapes(const akseq::codec::akao::Sequence& sequence) {
  std::vector<std::vector<NoteShape>> tracks;
  tracks.reserve(sequence.tracks.size());
  for (const auto& track : sequence.tracks) {
    std::vector<NoteShape> shapes;
    for (const auto& event : track.events) {
      if (event.category == akseq::codec::akao::Category::Note) {
        shapes.push_back(NoteShape{event.key, event.tick, event.duration});
      }
    }
    tracks.push_back(std::move(shapes));
  }
  return tracks;
}

// The source notes a converted track does not carry, as "key@tick/duration" strings (up to maxShown).
std::string describeMissingNotes(const std::vector<NoteShape>& sourceTrack,
                                 const std::vector<NoteShape>& readTrack, std::size_t maxShown) {
  std::map<std::tuple<int, std::int32_t, std::int32_t>, int> counts;
  for (const NoteShape& note : sourceTrack) {
    ++counts[std::make_tuple(note.key, note.tick, note.duration)];
  }
  for (const NoteShape& note : readTrack) {
    auto it = counts.find(std::make_tuple(note.key, note.tick, note.duration));
    if (it != counts.end() && --it->second == 0) counts.erase(it);
  }
  std::string detail;
  std::size_t shown = 0;
  for (const auto& [shape, count] : counts) {
    if (shown++ >= maxShown) break;
    detail += " missing " + std::to_string(std::get<0>(shape)) + "@" +
              std::to_string(std::get<1>(shape)) + "/" + std::to_string(std::get<2>(shape)) +
              " x" + std::to_string(count);
  }
  return detail;
}

std::size_t tempoEventCount(const akseq::codec::akao::Sequence& sequence) {
  std::size_t tempos = 0;
  for (const auto& track : sequence.tracks) {
    for (const auto& event : track.events) {
      if (event.opcode == 0xE8) ++tempos;
    }
  }
  return tempos;
}

struct TargetCase {
  const char* dir;
  const char* file;
  const char* id;
  bool sony;
};

}  // namespace

int main() {
  std::printf("psx_to_ff9_conversion: PlayStation non-AKAO sources -> FF9 VERSION_3_2 writer -> importFf9\n");

  // The FF9 writer needs a 0xF0000-byte driver base (docs/69 §4). A zero base is the fixture-free form
  // `tests/v3_encode.cpp` already uses and proves the round trip with; the real app takes the user's own
  // FF9 container here.
  const std::vector<std::uint8_t> driverBase(0xF0000, 0);
  const akseq::driver::OutputDriver* ff9 = akseq::driver::outputDriverById("ff9");
  check(ff9 != nullptr, "the ff9 output driver is registered");
  if (ff9 == nullptr) {
    std::printf("psx_to_ff9_conversion: %d checks, %d failures\n", g_checks, g_failures);
    return 1;
  }

  // One document per family (and per game where the set is present). CT is included only when the real
  // ct.psflib is beside its songs — the set does not ship it (docs/105 §5).
  std::vector<TargetCase> cases = {
      {"FFAPSX", "FF5/101 Ahead on Our Way.psf", "ff5psx", true},
      // A NO-LOOP SONG IS THE PREFIX CHECK'S CONTROL: if a looping song's first-pass mismatch is caused
      // by loop transport, this case converts without one and must still match note for note.
      {"FFAPSX", "FF5/109 Requiem.psf", "ff5psx", true},
      {"FFAPSX", "FF6/102 The Mines of Narshe.psf", "ff6psx", false},
      {"FF12PSF", "104 The Prelude.psf", "ff1psx", true},
  };
  if (fs::exists(fixtureFile("CTPSX", "ct.psflib"))) {
    cases.push_back({"CTPSX", "102 Chrono Trigger.psf", "ctpsx", false});
  }

  bool anyCase = false;
  for (const TargetCase& testCase : cases) {
    if (!fs::exists(fixtureFile(testCase.dir, testCase.file))) {
      std::printf("  SKIP: %s/%s absent\n", testCase.dir, testCase.file);
      continue;
    }
    anyCase = true;
    std::vector<std::uint8_t> image;
    std::uint32_t loadVma = 0;
    std::string detail;
    if (!flattenFixture(fixtureFile(testCase.dir, testCase.file), image, loadVma, detail)) {
      check(false, std::string(testCase.id) + " fixture flattens: " + detail);
      continue;
    }
    auto imported = testCase.sony ? akseq::codec::psx::importSonySeq(image, loadVma)
                                  : akseq::codec::psx::importSntp(image, loadVma);
    check(imported.ok(), std::string(testCase.id) + " imports: " +
                             (imported.ok() ? std::string()
                                            : std::string(akseq::base::codeName(imported.error.code)) +
                                                  ": " + imported.error.detail));
    if (!imported.ok()) continue;
    const auto& source = imported.value;
    const std::size_t sourceNotes = noteCount(source.sequence);
    check(sourceNotes > 0, std::string(testCase.id) + " source has notes (" +
                               std::to_string(sourceNotes) + ")");
    check(!source.bank.empty(), std::string(testCase.id) + " source bank is not empty");

    // ---- THE IDENTITY CHECK USES A LINEARISED COPY, ON PURPOSE ------------------------------------
    //
    // A converted file LOOPs, and the FF9 reader unrolls a loop to an execution-order walk (intro +
    // passes). Comparing its raw per-track order with the source would therefore compare the source's
    // one pass against the reader's replay, and a loop point in the middle of a track makes the two
    // orders diverge from the loop point on - not a conversion defect, a comparison mistake this gate
    // itself made before (measured on FF Origins 104). So: strip the loop markers from a COPY of the
    // model and convert that. Without loop control flow the reader's walk is the model's own order, and
    // per-track key equality becomes an exact identity. The looped file is still converted separately
    // below to prove loops encode and re-import.
    akseq::codec::akao::Sequence linear = source.sequence;
    // LOOP-END EVENTS ARE UNREACHABLE, SO THE COMPARISON MUST NOT REQUIRE THEM. Our importers keep
    // events written after the source's loop-end mark (FF1 104 has four outro notes after it) so that a
    // straight linear playback loses nothing, but a continuous source loop never reaches them and the
    // target's loop does not either. Find the loop-end tick first, then strip the loop markers AND those
    // unreachable notes from the comparison copy; the score that plays is what is compared.
    std::int32_t loopEndTick = -1;
    for (const auto& track : source.sequence.tracks) {
      for (const auto& event : track.events) {
        if (event.opcode == 0xCA || event.opcode == 0xC9) {
          if (loopEndTick < 0 || event.tick < loopEndTick) loopEndTick = event.tick;
        }
      }
    }
    std::size_t removedLoopEvents = 0;
    std::size_t unreachableNotes = 0;
    for (auto& track : linear.tracks) {
      const auto before = track.events.size();
      track.events.erase(std::remove_if(track.events.begin(), track.events.end(),
                                        [&](const akseq::codec::akao::Event& event) {
                                          if (event.opcode == 0xC8 || event.opcode == 0xC9 ||
                                              event.opcode == 0xCA) {
                                            return true;
                                          }
                                          if (loopEndTick >= 0 &&
                                              event.category == akseq::codec::akao::Category::Note &&
                                              event.tick >= loopEndTick) {
                                            ++unreachableNotes;
                                            return true;
                                          }
                                          return false;
                                        }),
                         track.events.end());
      removedLoopEvents += before - track.events.size();
    }
    const std::size_t comparableNotes = noteCount(linear);
    check(comparableNotes + unreachableNotes == sourceNotes,
          std::string(testCase.id) + " splits its notes into the audible pass and the unreachable "
                                     "post-loop end (" + std::to_string(comparableNotes) + " + " +
              std::to_string(unreachableNotes) + " = " + std::to_string(sourceNotes) + ")");

    akseq::driver::OutputRequest request;
    request.sequence = &linear;
    request.bank = &source.bank;
    request.driverBase = driverBase;
    request.sourceDriverId = testCase.id;
    request.title = std::string("psx conversion ") + testCase.id;
    check(ff9->canEncode(request), std::string(testCase.id) + " is encodable by the ff9 writer");
    auto encoded = ff9->encode(request);
    check(encoded.ok(), std::string(testCase.id) + " converts to an FF9 document: " +
                            (encoded.ok()
                                 ? std::string()
                                 : std::string(akseq::base::codeName(encoded.error.code)) + ": " +
                                       encoded.error.detail));
    if (!encoded.ok()) continue;
    const auto& result = encoded.value;
    check(!result.bytes.empty(), std::string(testCase.id) + " conversion produced bytes");

    // RE-IMPORT through the project's own FF9 reader: the converted document must be a real FF9 file.
    std::vector<std::uint8_t> converted = driverBase;
    converted.insert(converted.end(), result.bytes.begin(), result.bytes.end());
    auto readBack = akseq::codec::akao::importFf9(converted, 0x80010000);
    check(readBack.ok(), std::string(testCase.id) + " converted document re-imports as FF9: " +
                             (readBack.ok()
                                  ? std::string()
                                  : std::string(akseq::base::codeName(readBack.error.code)) + ": " +
                                        readBack.error.detail));
    if (!readBack.ok()) continue;
    // Optional raw-image dump for byte-level diagnosis of a failing case.
    const std::string dumpDir = environmentValue("AKSEQ_PSX_CONV_DUMP");
    if (!dumpDir.empty()) {
      std::filesystem::create_directories(dumpDir);
      std::ofstream out(std::filesystem::path(dumpDir) /
                            (std::string(testCase.id) + "_" +
                             std::filesystem::path(testCase.file).stem().string() + "_ff9.psf"),
                        std::ios::binary | std::ios::trunc);
      out.write(reinterpret_cast<const char*>(converted.data()),
                static_cast<std::streamsize>(converted.size()));
    }
    const auto& song = readBack.value;
    const std::size_t convertedNotes = noteCount(song.sequence);
    check(convertedNotes == comparableNotes,
          std::string(testCase.id) + " the linearised conversion keeps every audible note (" +
              std::to_string(convertedNotes) + " of " + std::to_string(comparableNotes) +
              " comparable; " + std::to_string(sourceNotes) + " source notes, " +
              std::to_string(unreachableNotes) + " after the source loop end)");
    // EXACT IDENTITY: same tracks, same note keys, same order - the source's music, through the FF9
    // writer and back.
    const auto sourceKeys = trackNoteKeys(linear);
    const auto readKeys = trackNoteKeys(song.sequence);
    bool exactIdentity = sourceKeys.size() == readKeys.size();
    std::size_t comparedNotes = 0;
    std::string firstMismatch;
    const auto sourceShapes = trackNoteShapes(linear);
    const auto readShapes = trackNoteShapes(song.sequence);
    if (!exactIdentity) {
      firstMismatch = "track count " + std::to_string(sourceKeys.size()) + " vs " +
                      std::to_string(readKeys.size());
    } else {
      for (std::size_t t = 0; t < sourceKeys.size(); ++t) {
        if (sourceKeys[t].size() != readKeys[t].size()) {
          exactIdentity = false;
          // WHICH NOTES? A count difference is not enough to act on; print the key/positions of the
          // source notes the converted file does not carry (and any it carries instead).
          firstMismatch = "track " + std::to_string(t) + " has " + std::to_string(readKeys[t].size()) +
                          " converted notes, source has " + std::to_string(sourceKeys[t].size()) +
                          describeMissingNotes(sourceShapes[t], readShapes[t], 4);
          break;
        }
        if (!std::equal(sourceKeys[t].begin(), sourceKeys[t].end(), readKeys[t].begin())) {
          exactIdentity = false;
          const std::size_t at = static_cast<std::size_t>(
              std::mismatch(sourceKeys[t].begin(), sourceKeys[t].end(), readKeys[t].begin()).first -
              sourceKeys[t].begin());
          firstMismatch = "track " + std::to_string(t) + " note " + std::to_string(at) +
                          ": source key " + std::to_string(sourceKeys[t][at]) + " vs converted " +
                          std::to_string(readKeys[t][at]);
          break;
        }
        comparedNotes += sourceKeys[t].size();
      }
    }
    check(exactIdentity,
          std::string(testCase.id) + " re-imports its notes per track, in order, as an exact identity (" +
              std::to_string(comparedNotes) + " of " + std::to_string(comparableNotes) +
              " keys compared)" +
              (exactIdentity ? std::string() : "; first mismatch: " + firstMismatch));
    check(allKeysInRange(song.sequence), std::string(testCase.id) + " notes stay inside the key range");
    check(tempoEventCount(song.sequence) > 0, std::string(testCase.id) + " converted song carries a tempo");
    check(!song.bank.empty(), std::string(testCase.id) + " converted FF9 collection is not empty");
    check(song.bank.samples.size() > 0, std::string(testCase.id) + " converted FF9 collection carries samples");

    // ---- AND THE LOOPED FILE STILL CONVERTS (the app's real export carries the loop) --------------
    akseq::driver::OutputRequest looped = request;
    looped.sequence = &source.sequence;
    auto loopedEncoded = ff9->encode(looped);
    check(loopedEncoded.ok(), std::string(testCase.id) + " converts with its song loop intact");
    if (loopedEncoded.ok()) {
      std::vector<std::uint8_t> loopedImage = driverBase;
      loopedImage.insert(loopedImage.end(), loopedEncoded.value.bytes.begin(),
                         loopedEncoded.value.bytes.end());
      auto loopedBack = akseq::codec::akao::importFf9(loopedImage, 0x80010000);
      check(loopedBack.ok(), std::string(testCase.id) + " looped converted document re-imports as FF9");
      if (loopedBack.ok()) {
        const std::size_t loopedNotes = noteCount(loopedBack.value.sequence);
        check(loopedNotes >= comparableNotes,
              std::string(testCase.id) + " looped file carries at least one full pass of notes (" +
                  std::to_string(loopedNotes) + " >= " + std::to_string(comparableNotes) + ")");
      }
    }
    std::printf("  %-6s source %zu notes / %zu samples -> FF9 %zu notes linear, %zu arts, "
                "%zu sample bytes (linear identity: %s)\n",
                testCase.id, sourceNotes, source.bank.samples.size(), convertedNotes,
                song.bank.articulations.size(), song.bank.samples.size(),
                exactIdentity ? "PASS" : "FAIL");
  }

  std::printf("psx_to_ff9_conversion: %d checks, %d failures\n", g_checks, g_failures);
  if (!anyCase) {
    std::printf("  SKIP: no PlayStation non-AKAO fixture sets beside the source tree\n");
    return g_failures == 0 ? 3 : 1;
  }
  return g_failures == 0 ? 0 : 1;
}
