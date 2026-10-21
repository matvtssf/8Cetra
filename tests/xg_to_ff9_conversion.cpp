// Akao Sequencer — Xenogears (Square SMD/WDS) converted to the FF9 AKAO VERSION_3_2 target.
//
// The user's default-target instruction for the source-only PlayStation systems: "by default we are
// going to have it convert to the Final Fantasy IX Akao driver." docs/118's translation matrix says
// the FF9 target is the only one that keeps all 46 XG songs whole (32-track model, real slur-off,
// FE-space tempo/reverb/drums, instrument slots). This test proves the CHAIN end to end on real songs:
//
//     a real XGPSX document
//        -> codec::smd import (canonical FF7-shaped Sequence + synthesized WDS bank)
//        -> driver::OutputDriver "ff9" (the V3_2 writer, with a zero driver base)
//        -> codec::akao::importFf9 (this project's own FF9 reader)
//
// and asserts the converted file is a real FF9 document whose per-track notes are the source's notes,
// in order, exactly (the linearised identity). A no-loop song is the control: if a looping song's
// mismatch were caused by loop transport, it converts without a loop and must still match.
//
// Fixture-dependent: exits 3 (CTest SKIP) when XGPSX/ is absent.
#include "akseq/codec/akao/akao_ff9_import.h"
#include "akseq/codec/akao/akao_encode.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/smd/smd_import.h"
#include "akseq/driver/registry.h"
#include "akseq/play/akao_bank.h"
#include "akseq/psf/psf_file.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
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

std::string fixtureFile(const char* name) {
  return (fs::path(AKSEQ_XGPSX_DIR) / name).string();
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

std::vector<std::vector<int>> trackNoteKeys(const akseq::codec::akao::Sequence& sequence) {
  std::vector<std::vector<int>> keys;
  for (const auto& track : sequence.tracks) {
    std::vector<int> trackKeys;
    for (const auto& event : track.events) {
      if (event.category == akseq::codec::akao::Category::Note) trackKeys.push_back(event.key);
    }
    keys.push_back(std::move(trackKeys));
  }
  return keys;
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

struct Case {
  const char* file;
  bool loops;
};

}  // namespace

int main() {
  std::printf("xg_to_ff9_conversion: Xenogears SMD/WDS -> FF9 VERSION_3_2 writer -> importFf9\n");
  const fs::path dir = AKSEQ_XGPSX_DIR;
  if (!fs::exists(dir)) {
    std::printf("  SKIP: %s is absent\n", dir.string().c_str());
    return 3;
  }
  // The FF9 writer needs a 0xF0000-byte driver base; the zero base is the fixture-free form the PSX
  // conversion test uses (the real app takes the user's own FF9 container here).
  const std::vector<std::uint8_t> driverBase(0xF0000, 0);
  const akseq::driver::OutputDriver* ff9 = akseq::driver::outputDriverById("ff9");
  check(ff9 != nullptr, "the ff9 output driver is registered");
  if (ff9 == nullptr) {
    std::printf("xg_to_ff9_conversion: %d checks, %d failures\n", g_checks, g_failures);
    return 1;
  }

  // 103 is the round's worked example (21 tracks, 1,038 notes, loops); 119 is a battle song (21
  // tracks, 2,974 notes, loops); 110 is the no-loop control (18 tracks, 24 notes).
  const Case cases[] = {
      {"103 Bonds of Sea and Fire.psf", true},
      {"119 Stage of Death.psf", true},
      {"110 Back to Sleep (Short).psf", false},
  };

  for (const Case& testCase : cases) {
    std::vector<std::uint8_t> image;
    std::uint32_t loadVma = 0;
    std::string detail;
    if (!flattenFixture(fixtureFile(testCase.file), image, loadVma, detail)) {
      check(false, std::string(testCase.file) + " fixture flattens: " + detail);
      continue;
    }
    auto imported = akseq::codec::smd::importXg(image, loadVma);
    check(imported.ok(), std::string(testCase.file) + " imports");
    if (!imported.ok()) continue;
    const auto& source = imported.value;
    const std::size_t sourceNotes = noteCount(source.sequence);
    check(sourceNotes > 0, std::string(testCase.file) + " source has notes");
    check(!source.bank.articulations.empty(), std::string(testCase.file) + " source bank is not empty");

    // The linearised comparison copy: strip the loop markers and the notes after the source's loop end
    // (unreachable in a continuous playback), so the FF9 reader's own walk is the model's own order.
    akseq::codec::akao::Sequence linear = source.sequence;
    std::int32_t loopEndTick = -1;
    for (const auto& track : source.sequence.tracks) {
      for (const auto& event : track.events) {
        if (event.opcode == 0xCA || event.opcode == 0xC9) {
          if (loopEndTick < 0 || event.tick < loopEndTick) loopEndTick = event.tick;
        }
      }
    }
    std::size_t unreachableNotes = 0;
    for (auto& track : linear.tracks) {
      track.events.erase(
          std::remove_if(track.events.begin(), track.events.end(),
                         [&](const akseq::codec::akao::Event& event) {
                           if (event.opcode == 0xC8 || event.opcode == 0xC9 || event.opcode == 0xCA) {
                             return true;
                           }
                           if (loopEndTick >= 0 && event.category == akseq::codec::akao::Category::Note &&
                               event.tick >= loopEndTick) {
                             ++unreachableNotes;
                             return true;
                           }
                           return false;
                         }),
          track.events.end());
    }
    const std::size_t comparableNotes = noteCount(linear);
    check(comparableNotes + unreachableNotes == sourceNotes,
          std::string(testCase.file) + " splits its notes into the audible pass and the post-loop end (" +
              std::to_string(comparableNotes) + " + " + std::to_string(unreachableNotes) + " = " +
              std::to_string(sourceNotes) + ")");
    if (!testCase.loops) {
      check(unreachableNotes == 0, std::string(testCase.file) + " is the no-loop control");
    }

    akseq::driver::OutputRequest request;
    request.sequence = &linear;
    request.bank = &source.bank;
    request.driverBase = driverBase;
    request.sourceDriverId = "xgpsx";
    request.title = std::string("XG conversion ") + testCase.file;
    check(ff9->canEncode(request), std::string(testCase.file) + " is encodable by the ff9 writer");
    auto encoded = ff9->encode(request);
    check(encoded.ok(), std::string(testCase.file) + " converts to an FF9 document: " +
                            (encoded.ok()
                                 ? std::string()
                                 : std::string(akseq::base::codeName(encoded.error.code)) + ": " +
                                       encoded.error.detail));
    if (!encoded.ok()) continue;
    check(!encoded.value.bytes.empty(), std::string(testCase.file) + " conversion produced bytes");
    std::vector<std::uint8_t> converted = driverBase;
    converted.insert(converted.end(), encoded.value.bytes.begin(), encoded.value.bytes.end());
    auto readBack = akseq::codec::akao::importFf9(converted, 0x80010000);
    check(readBack.ok(), std::string(testCase.file) + " converted document re-imports as FF9: " +
                             (readBack.ok() ? std::string()
                                            : readBack.error.detail));
    if (!readBack.ok()) continue;
    const auto& song = readBack.value;
    const std::size_t convertedNotes = noteCount(song.sequence);
    check(convertedNotes == comparableNotes,
          std::string(testCase.file) + " the linearised conversion keeps every audible note (" +
              std::to_string(convertedNotes) + " of " + std::to_string(comparableNotes) + ")");
    const auto sourceKeys = trackNoteKeys(linear);
    const auto readKeys = trackNoteKeys(song.sequence);
    bool exact = sourceKeys.size() == readKeys.size();
    std::string mismatch;
    if (!exact) {
      mismatch = "track count " + std::to_string(sourceKeys.size()) + " vs " +
                 std::to_string(readKeys.size());
    } else {
      for (std::size_t t = 0; t < sourceKeys.size(); ++t) {
        if (sourceKeys[t] != readKeys[t]) {
          exact = false;
          const std::size_t at = static_cast<std::size_t>(
              std::mismatch(sourceKeys[t].begin(), sourceKeys[t].end(), readKeys[t].begin()).first -
              sourceKeys[t].begin());
          mismatch = "track " + std::to_string(t) + " note " + std::to_string(at) + ": source key " +
                     std::to_string(at < sourceKeys[t].size() ? sourceKeys[t][at] : -1) + " vs " +
                     std::to_string(at < readKeys[t].size() ? readKeys[t][at] : -1);
          break;
        }
      }
    }
    check(exact, std::string(testCase.file) +
                     " re-imports its notes per track, in order, as an exact identity" +
                     (exact ? std::string() : "; first mismatch: " + mismatch));
    check(allKeysInRange(song.sequence), std::string(testCase.file) + " notes stay in key range");
    check(tempoEventCount(song.sequence) > 0, std::string(testCase.file) + " carries a tempo");
    check(source.sequence.reverbType == 3, std::string(testCase.file) + " imports as Studio Large (type 3)");
    check(song.sequence.reverbType == source.sequence.reverbType,
          std::string(testCase.file) + " the FF9 writer carries the reverb template (" +
              std::to_string(song.sequence.reverbType) + ")");
    check(!song.bank.articulations.empty(), std::string(testCase.file) + " converted collection is not empty");
    check(!song.bank.samples.empty(), std::string(testCase.file) + " converted collection carries samples");
    std::printf("  %-32s source %5zu notes / %2zu samples -> FF9 %5zu notes, %2zu arts, %6zu sample bytes "
                "(identity: %s)\n",
                testCase.file, sourceNotes, source.bank.samples.size(), convertedNotes,
                song.bank.articulations.size(), song.bank.samples.size(),
                exact ? "PASS" : "FAIL");

    // ---- THE OTHER HALF OF THE TRANSLATION MATRIX: THE FF7 TARGET -------------------------------
    //
    // docs/118 §11 says FF7 is the static fallback (24-track ceiling, no bank identity). The driver's
    // encode() returns a V1_0 sequence block; decoding it with the project's own FF7 decoder proves the
    // converted song is a real FF7 sequence whose notes survive the writer. Only songs with <= 24 tracks
    // are tried: FF7's format clips at 24 and the app refuses rather than truncating (docs/86).
    if (source.sequence.tracks.size() <= 24) {
      const akseq::driver::OutputDriver* ff7 = akseq::driver::outputDriverById("ff7");
      check(ff7 != nullptr, "the ff7 output driver is registered");
      if (ff7 != nullptr) {
        // `layoutImageLessSequence` is the call the shell's export makes before encoding an imported
        // model; the FF7 writer speaks the laid-out byte layout.
        auto ff7Model = linear;
        akseq::codec::akao::layoutImageLessSequence(ff7Model);
        akseq::driver::OutputRequest ff7Request = request;
        ff7Request.sequence = &ff7Model;
        ff7Request.bank = nullptr;  // the FF7 model's samples live in the host image, not the model
        check(ff7->canEncode(ff7Request), std::string(testCase.file) + " is encodable by the ff7 writer");
        auto ff7Encoded = ff7->encode(ff7Request);
        check(ff7Encoded.ok(), std::string(testCase.file) + " converts to an FF7 sequence block: " +
                                  (ff7Encoded.ok()
                                       ? std::string()
                                       : std::string(akseq::base::codeName(ff7Encoded.error.code)) +
                                             ": " + ff7Encoded.error.detail));
        if (ff7Encoded.ok()) {
          auto ff7Back = akseq::codec::akao::decode(ff7Encoded.value.bytes, 0x801D0000);
          check(ff7Back.ok(), std::string(testCase.file) + " FF7 block decodes with the FF7 reader");
          if (ff7Back.ok()) {
            const auto ff7Keys = trackNoteKeys(ff7Back.value);
            bool ff7Exact = ff7Keys.size() == sourceKeys.size();
            std::string ff7Detail;
            if (!ff7Exact) {
              ff7Detail = "track count " + std::to_string(sourceKeys.size()) + " vs " +
                          std::to_string(ff7Keys.size());
            } else {
              for (std::size_t t2 = 0; t2 < sourceKeys.size(); ++t2) {
                if (ff7Keys[t2] != sourceKeys[t2]) {
                  ff7Exact = false;
                  ff7Detail = "track " + std::to_string(t2) + " notes " +
                              std::to_string(ff7Keys[t2].size()) + " vs " +
                              std::to_string(sourceKeys[t2].size());
                  const std::size_t common = std::min(ff7Keys[t2].size(), sourceKeys[t2].size());
                  for (std::size_t i = 0; i < common; ++i) {
                    if (ff7Keys[t2][i] != sourceKeys[t2][i]) {
                      ff7Detail += ", first key mismatch at " + std::to_string(i) + ": " +
                                   std::to_string(sourceKeys[t2][i]) + " vs " +
                                   std::to_string(ff7Keys[t2][i]);
                      break;
                    }
                  }
                  break;
                }
              }
            }
            check(ff7Exact, std::string(testCase.file) +
                                " FF7 target keeps every note, per track, in order" +
                                (ff7Exact ? std::string() : "; " + ff7Detail));
          }
        }
      }
    }

    // The looped version must still encode and re-import (the app's real export keeps the loop).
    // The looped version must still encode and re-import (the app's real export keeps the loop).
    if (testCase.loops) {
      akseq::driver::OutputRequest looped = request;
      looped.sequence = &source.sequence;
      auto loopedEncoded = ff9->encode(looped);
      check(loopedEncoded.ok(), std::string(testCase.file) + " converts with its song loop intact");
      if (loopedEncoded.ok()) {
        std::vector<std::uint8_t> loopedImage = driverBase;
        loopedImage.insert(loopedImage.end(), loopedEncoded.value.bytes.begin(),
                           loopedEncoded.value.bytes.end());
        auto loopedBack = akseq::codec::akao::importFf9(loopedImage, 0x80010000);
        check(loopedBack.ok(), std::string(testCase.file) + " looped converted document re-imports");
        if (loopedBack.ok()) {
          check(noteCount(loopedBack.value.sequence) >= comparableNotes,
                std::string(testCase.file) + " looped file carries at least one full pass");
        }
      }
    }
  }

  std::printf("xg_to_ff9_conversion: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
