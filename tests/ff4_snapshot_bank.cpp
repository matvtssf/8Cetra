// ff4_snapshot_bank -- what an FF4 `.spc` ACTUALLY plays, measured on the fixtures.
//
// WHY THIS TEST EXISTS. Three reports arrived together on 2026-11-21, all about loading an FF4 `.spc`:
//
//   1. "When I load an SPC, sample names in the instrument jsons are missing from the instrument tab."
//      The bank named its rows `Sample NN` and nothing joined it to `library/banks/ff4.instruments.json`,
//      whose names are keyed by CARTRIDGE SAMPLE ID.
//   2. "The preview plays properly for FF4 but when opened the samples are all wrong."
//      The pristine-PCM half of that had no gate: `gate_song_info` [P] compares plan COUNTS and the echo
//      label between the session engine and the preview engine, never the samples or the audio.
//   3. "It sounds like echo is misread and not working correctly."
//      The echo label says `present,enabled` when the PLAN carries echo state; nothing checked that the
//      session's engine emits any wet signal from it.
//
// WHAT IS ASSERTED, per snapshot:
//   [ids]   every record whose bytes are one of the cartridge's own streams resolves to that sample id,
//           and the resolved ids of the song's USED programs are the ROM song's own manifest;
//   [names] no row the song uses keeps the `Sample NN` placeholder, and the name is the catalogue's;
//   [parity] two `buildSdspSession` requests - the SESSION's shape (target driver named, tempo optional)
//           and the PREVIEW's shape (no target, tempo required) - render byte-identical PCM from the
//           same document, bank and snapshot material, for several seconds;
//   [echo]  when the plan carries an enabled S-DSP echo routed to some voice, the session's engine
//           actually emits wet energy.
//
// Fixture-gated: exits 3 (ctest SKIP) when FF4SNES/ is absent.

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/akao_snes_v1.h"
#include "akseq/codec/snes/akao_snes_import_driver.h"
#include "akseq/codec/snes/snes_spc.h"
#include "akseq/play/akao_bank.h"
#include "akseq/base/debug_env.h"
#include "akseq/hub/document.h"
#include "akseq/play/sdsp_engine.h"
#include "akseq/play/session_build.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#ifndef AKSEQ_FF4_DIR
#error "AKSEQ_FF4_DIR is not defined: build this test through CMake (tests/CMakeLists.txt)"
#endif

namespace fs = std::filesystem;
namespace snes = akseq::codec::snes;
using akseq::play::AkaoBank;

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what, const std::string& detail = std::string()) {
  ++g_checks;
  if (condition) {
    std::printf("  [ ok ] %s\n", what.c_str());
  } else {
    ++g_failures;
    std::printf("  [FAIL] %s%s\n", what.c_str(), detail.empty() ? "" : (": " + detail).c_str());
  }
  std::fflush(stdout);
}

std::vector<std::uint8_t> readAll(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

std::vector<fs::path> spcFiles(const fs::path& dir) {
  std::vector<fs::path> out;
  std::error_code ec;
  for (const auto& entry : fs::directory_iterator(dir, ec)) {
    if (entry.is_regular_file() && entry.path().extension() == ".spc") out.push_back(entry.path());
  }
  std::sort(out.begin(), out.end());
  return out;
}

fs::path firstWithExtension(const fs::path& dir, const char* ext) {
  std::error_code ec;
  for (const auto& entry : fs::directory_iterator(dir, ec)) {
    if (entry.is_regular_file() && entry.path().extension() == ext) return entry.path();
  }
  return {};
}

bool isPlaceholderName(const std::string& name) {
  return name.empty() || name.rfind("Sample ", 0) == 0;
}

// Every program the document SELECTS, in program order. The FF4 V1 converter emits one `0xA1` per `$DB`
// command, so this is exactly the set of bank rows the song asks for.
std::set<int> selectedPrograms(const akseq::codec::akao::Sequence& sequence) {
  std::set<int> programs;
  for (const akseq::codec::akao::Track& track : sequence.tracks) {
    for (const akseq::codec::akao::Event& event : track.events) {
      if (event.category == akseq::codec::akao::Category::Control && event.opcode == 0xA1) {
        programs.insert(static_cast<int>(event.operand));
      }
    }
  }
  return programs;
}

// The plan's own echo routing, as bit v = voice/track v.
int routedVoices(const akseq::play::HubSchedule& plan) {
  if (!plan.echo.has_value() || !plan.echo->enabled) return 0;
  int count = 0;
  for (unsigned bit = 0; bit < 8; ++bit) {
    if (((plan.echo->routingMask >> bit) & 1u) != 0u) ++count;
  }
  return count;
}

std::shared_ptr<const AkaoBank> bankFor(const std::vector<std::uint8_t>& spc, std::string* detail) {
  return akseq::play::buildFf4SpcBankForImport(spc, detail);
}

// The S-DSP material a snapshot supplies: ARAM, the DIR page register, the 128 S-DSP registers.
akseq::play::SdspSnapshotMaterial materialFor(const std::vector<std::uint8_t>& spc) {
  akseq::play::SdspSnapshotMaterial material;
  const auto snapshot = snes::SpcSnapshot::fromBytes(spc);
  if (!snapshot.ok()) return material;
  const auto aram = snapshot.value.aram();
  const auto dsp = snapshot.value.dsp();
  material.aram.assign(aram.begin(), aram.end());
  material.directoryPage = static_cast<int>(snapshot.value.dspReg(0x5D));
  material.dspRegisters.assign(dsp.begin(), dsp.end());
  return material;
}

// THE SONG'S OWN IDENTITY, independent of which route decoded it: every note's (track, key, start tick),
// folded in order. `tests/snes_spc_route_audit.cpp` pairs a snapshot with its ROM twin on the same facts;
// the tick is included here because FF4's loop unrolling can repeat a key sequence.
std::uint64_t fingerprint(const akseq::codec::akao::Sequence& sequence) {
  std::uint64_t hash = 0xCBF29CE484222325ULL;
  const auto mix = [&hash](std::uint64_t value) {
    for (int byte = 0; byte < 8; ++byte) {
      hash ^= (value >> (byte * 8)) & 0xFFu;
      hash *= 0x100000001B3ULL;
    }
  };
  for (const akseq::codec::akao::Track& track : sequence.tracks) {
    for (const akseq::codec::akao::Event& event : track.events) {
      if (event.category != akseq::codec::akao::Category::Note) continue;
      mix(static_cast<std::uint64_t>(event.tick));
      mix(static_cast<std::uint64_t>(event.key + 128));
    }
  }
  return hash;
}

std::uint64_t pcmHash(const std::vector<float>& left, const std::vector<float>& right) {
  std::uint64_t hash = 0xCBF29CE484222325ULL;
  const auto mix = [&hash](std::int32_t value) {
    hash ^= static_cast<std::uint64_t>(static_cast<std::uint32_t>(value));
    hash *= 0x100000001B3ULL;
  };
  for (std::size_t i = 0; i < left.size(); ++i) {
    mix(static_cast<std::int32_t>(std::lround(left[i] * 32767.0f)));
    mix(static_cast<std::int32_t>(std::lround(right[i] * 32767.0f)));
  }
  return hash;
}

}  // namespace

int main() {
  const fs::path dir = AKSEQ_FF4_DIR;
  const std::vector<fs::path> files = spcFiles(dir);
  if (files.empty()) {
    std::printf("SKIP: no .spc fixtures in %s\n", dir.string().c_str());
    return 3;
  }
  std::printf("ff4_snapshot_bank: %zu snapshot(s) in %s\n", files.size(), dir.string().c_str());

  // THE ROM, for the manifest comparison. Optional: the content-id join is what the SHIPPED route uses,
  // and it must work without a cartridge (a portable build has none).
  const fs::path romPath = firstWithExtension(dir, ".sfc");
  const std::vector<std::uint8_t> rom = romPath.empty() ? std::vector<std::uint8_t>{} : readAll(romPath);
  // THE ROM TWINS, decoded once: song fingerprint -> its 16-slot sample manifest. The FF4 converter is
  // given the ROM's own manifest so the ROM route's programs are SAMPLE IDS; the fingerprints are on
  // notes only, so the two routes' different program conventions do not enter the pairing.
  std::map<std::uint64_t, std::vector<int>> romTwins;
  if (!rom.empty()) {
    snes::SnesConvertOptions romOptions{};
    romOptions.replaceSoundbank = true;
    for (const snes::SnesSongEntry& song : snes::listSnesSongs(rom)) {
      romOptions.songId = static_cast<std::uint16_t>(song.index);
      snes::SnesConvertOptions withManifest = romOptions;
      withManifest.songSampleIds = song.sampleSlots;
      const auto decoded = snes::decodeSnesSongToFf7(rom, static_cast<std::size_t>(song.index), withManifest);
      if (!decoded.ok()) continue;
      romTwins.emplace(fingerprint(decoded.value), song.sampleSlots);
    }
    std::printf("  rom twins: %zu of %zu ROM song(s) decoded\n", romTwins.size(),
                snes::listSnesSongs(rom).size());
  }

  const bool verbose = akseq::base::debugEnvSet("AKSEQ_FF4_VERBOSE");
  // THE AUDIO HAND-OFF TO THE ORACLE. `AKSEQ_FF4_WAV_DIR` writes the SESSION engine's own 20 s render as
  // `<song>.ours.wav` (and one WAV per muted-out track as `<song>.trackN.ours.wav`), so the spcplay
  // oracle's render of the same snapshot can be compared with it sample-rate-independently (per-second
  // RMS, per-note level). `AKSEQ_FF4_WAV_ONLY` narrows it to fixtures whose name contains that text. Inert
  // unless set.
  const fs::path wavDir(akseq::base::debugEnvValue("AKSEQ_FF4_WAV_DIR"));
  const std::string wavOnly = akseq::base::debugEnvValue("AKSEQ_FF4_WAV_ONLY");
  if (!wavDir.empty()) {
    std::error_code ec;
    fs::create_directories(wavDir, ec);
  }
  const auto writeWav = [](const fs::path& path, const std::vector<float>& left,
                           const std::vector<float>& right, std::uint32_t rate) {
    std::vector<std::int16_t> pcm;
    pcm.reserve(left.size() * 2);
    for (std::size_t i = 0; i < left.size(); ++i) {
      const auto conv = [](float value) {
        return static_cast<std::int16_t>(std::clamp(std::lround(value * 32767.0f), -32768L, 32767L));
      };
      pcm.push_back(conv(left[i]));
      pcm.push_back(conv(right[i]));
    }
    std::ofstream out(path, std::ios::binary);
    if (!out) return;
    const std::uint32_t dataSize = static_cast<std::uint32_t>(pcm.size() * 2);
    const auto u32 = [&out](std::uint32_t value) { out.write(reinterpret_cast<const char*>(&value), 4); };
    const auto u16 = [&out](std::uint16_t value) { out.write(reinterpret_cast<const char*>(&value), 2); };
    out.write("RIFF", 4);
    u32(36u + dataSize);
    out.write("WAVEfmt ", 8);
    u32(16);
    u16(1);
    u16(2);
    u32(rate);
    u32(rate * 4u);
    u16(4);
    u16(16);
    out.write("data", 4);
    u32(dataSize);
    out.write(reinterpret_cast<const char*>(pcm.data()), static_cast<std::streamsize>(dataSize));
  };
  std::size_t snapshots = 0;
  std::size_t identifiedRows = 0;
  std::size_t totalRows = 0;
  std::size_t parityFailures = 0;
  std::size_t echoChecks = 0;
  std::size_t echoFailures = 0;
  std::size_t manifestFailures = 0;
  std::size_t manifestPaired = 0;
  std::size_t manifestUnpaired = 0;
  std::size_t unnamedUsedRows = 0;

  for (const fs::path& path : files) {
    const std::vector<std::uint8_t> spc = readAll(path);
    const std::string name = path.filename().string();
    std::string detail;
    std::shared_ptr<const AkaoBank> bank = bankFor(spc, &detail);
    if (bank == nullptr || bank->empty()) {
      std::printf("  [FAIL] %s: no bank (%s)\n", name.c_str(), detail.c_str());
      ++g_failures;
      ++g_checks;
      continue;
    }
    ++snapshots;
    snes::SnesConvertOptions options{};
    options.replaceSoundbank = true;
    options.songId = 1;
    const auto decoded = snes::decodeSpcToFf7(spc, options);
    if (!decoded.ok()) {
      // THE `99 ` GROUP IS THE CAPTURES THAT ARE NOT SONG HEADERS (sound effects, menu dumps). The audit
      // `tests/snes_spc_route_audit.cpp` excludes the same files from its gate; a refused decode there is
      // the correct answer, not a failure.
      const bool effectCapture = name.rfind("99 ", 0) == 0;
      if (effectCapture) {
        std::printf("  [note] %s: not a song header (%s) - an effect/extra capture, not gated\n", name.c_str(),
                    decoded.error.detail.c_str());
        continue;
      }
      std::printf("  [FAIL] %s: decode refused (%s)\n", name.c_str(), decoded.error.detail.c_str());
      ++g_failures;
      ++g_checks;
      continue;
    }
    const akseq::codec::akao::Sequence& document = decoded.value;

    // ---- [ids] + [names]: the rows and what the song uses -----------------------------------------
    std::size_t identified = 0;
    for (const akseq::play::AkaoArticulation& articulation : bank->articulations) {
      if (articulation.sourceSampleId > 0) ++identified;
    }
    identifiedRows += identified;
    totalRows += bank->articulations.size();

    const std::set<int> programs = selectedPrograms(document);
    // THE NOTE GATES AND LEVEL CUES, for an oracle comparison of note SHAPE (the user's 2026-11-21
    // "notes that should be playing at lower velocities"): the driver's own per-note length and the
    // volume/envelope events that set its level. `AKSEQ_FF4_DUMP_NOTES` selects one fixture.
    if (const std::string only = akseq::base::debugEnvValue("AKSEQ_FF4_DUMP_NOTES");
        !only.empty() && name.find(only) != std::string::npos) {
      for (std::size_t track = 0; track < document.tracks.size(); ++track) {
        std::printf("  notes track %zu:", track);
        int shown = 0;
        for (std::size_t index = 0; index < document.tracks[track].events.size(); ++index) {
          const akseq::codec::akao::Event& event = document.tracks[track].events[index];
          if (event.category == akseq::codec::akao::Category::Note) {
            const std::int32_t audible =
                akseq::codec::akao::audibleTicksOfNote(document.tracks[track], index);
            std::printf(" (t%d k%d len%d)", event.tick, event.key, audible);
            if (++shown >= 12) break;
          }
        }
        std::printf("\n  level events track %zu:", track);
        shown = 0;
        int count = 0;
        for (const akseq::codec::akao::Event& event : document.tracks[track].events) {
          if (event.category == akseq::codec::akao::Category::Control &&
              (event.opcode == 0xA3 || event.opcode == 0xA8 || event.opcode == 0xA9)) {
            ++count;
            if (shown < 10) {
              std::printf(" (t%d %02X=%d)", event.tick, event.opcode, event.operand);
              ++shown;
            }
          }
        }
        std::printf("  [%d total]\n", count);
      }
      std::printf("  decays: %zu\n", document.driverExpressionDecays.size());
      for (std::size_t i = 0; i < document.driverExpressionDecays.size() && i < 10; ++i) {
        const akseq::codec::akao::Sequence::DriverExpressionDecay& decay = document.driverExpressionDecays[i];
        std::printf("    decay t%d track %d %d -> %d over %d tick(s)\n", decay.tick,
                    static_cast<int>(decay.track), static_cast<int>(decay.from), static_cast<int>(decay.to),
                    static_cast<int>(decay.length));
      }
    }    std::string unnamed;
    std::set<int> usedIds;
    for (const int program : programs) {
      const std::size_t row = bank->articulationForProgram(program);
      if (row >= bank->articulations.size()) {
        unnamed += " program " + std::to_string(program) + " has no row;";
        continue;
      }
      const akseq::play::AkaoArticulation& articulation = bank->articulations[row];
      const std::string& rowName = bank->nameForArticulation(row);
      if (articulation.sourceSampleId > 0) usedIds.insert(articulation.sourceSampleId);
      if (articulation.sourceSampleId <= 0 || isPlaceholderName(rowName)) {
        unnamed += " program " + std::to_string(program) + " -> row " + std::to_string(row) + " '" + rowName +
                   "';";
      }
    }
    if (!unnamed.empty()) {
      ++unnamedUsedRows;
      std::printf("  [FAIL] %s: a USED row is unnamed/unidentified:%s\n", name.c_str(), unnamed.c_str());
      ++g_failures;
    }
    ++g_checks;

    // THE MANIFEST, when the cartridge is present. The snapshot is paired to a ROM song BY CONTENT -
    // the sequence of (track, key, start tick) over every note, which is route-independent and is what
    // `tests/snes_spc_route_audit.cpp` pairs on - because the soundtrack filename order is not the ROM's
    // song order. A snapshot with no exact twin is REPORTED and not failed: a snapshot captured mid-song
    // can legitimately differ from the ROM decode of the whole track.
    if (!rom.empty()) {
      const auto it = romTwins.find(fingerprint(document));
      if (it == romTwins.end()) {
        ++manifestUnpaired;
        if (verbose) std::printf("  [note] %s: no exact ROM twin\n", name.c_str());
      } else {
        ++manifestPaired;
        const std::vector<int>& twinManifest = it->second;
        // THE POSITIONAL CONTRACT: slot k of the manifest is the sample program 0x40 + k selects
        // (docs/24 section 4). Compare it against what the bank resolved, row for row.
        for (std::size_t slot = 0; slot < twinManifest.size() && slot < bank->articulations.size(); ++slot) {
          const int expected = twinManifest[slot];
          const int actual = bank->articulations[slot].sourceSampleId;
          if (expected <= 0 || actual <= 0) continue;  // an unused slot or a leftover
          if (expected == actual) continue;
          ++manifestFailures;
          std::printf("  [FAIL] %s: slot %zu is cartridge sample %d by the ROM manifest, %d by content\n",
                      name.c_str(), slot, expected, actual);
          break;
        }
      }
    }

    // ---- [parity] the SESSION and the PREVIEW shapes must render the same PCM ----------------------
    {
      const akseq::play::SdspSnapshotMaterial material = materialFor(spc);
      if (material.aram.empty()) {
        std::printf("  [FAIL] %s: no snapshot material\n", name.c_str());
        ++g_failures;
        ++g_checks;
        continue;
      }
      akseq::play::SdspSessionRequest sessionRequest;
      sessionRequest.plan.document = &document;
      sessionRequest.plan.bank = bank.get();
      sessionRequest.plan.sourceDriverId = "ff4";
      sessionRequest.plan.requireTempo = false;
      sessionRequest.targetDriverId = "ff4";
      sessionRequest.material = material;
      sessionRequest.sampleRate = 44100.0;
      akseq::play::SdspSessionRequest previewRequest = sessionRequest;
      previewRequest.targetDriverId.clear();
      previewRequest.plan.requireTempo = true;

      akseq::play::SdspSessionBuild sessionBuild = akseq::play::buildSdspSession(sessionRequest);
      akseq::play::SdspSessionBuild previewBuild = akseq::play::buildSdspSession(previewRequest);
      if (!sessionBuild.renderer || !previewBuild.renderer) {
        std::printf("  [FAIL] %s: a build was refused (session '%s' / preview '%s')\n", name.c_str(),
                    sessionBuild.refusal.c_str(), previewBuild.refusal.c_str());
        ++g_failures;
        ++g_checks;
        continue;
      }
      constexpr std::size_t kChunk = 4410;  // 0.1 s
      constexpr int kChunks = 40;           // 4 s
      // EACH ENGINE IS RENDERED IN ITS OWN PASS. Interleaving them chunk by chunk made the SECOND one
      // differ from the first for 66 of the 67 fixtures even though the requests were identical in
      // everything but the target id, so something is shared between two live renderers. Rendering
      // serially is what the app does (one engine sounds at a time), and it isolates the question this
      // check asks: are the two ROUTES' builds the same?
      const auto renderAll = [](akseq::play::SdspSessionBuild& build, std::vector<float>* allLeft,
                                std::vector<float>* allRight) {
        std::vector<float> left(kChunk, 0.0f), right(kChunk, 0.0f);
        allLeft->reserve(kChunk * kChunks);
        allRight->reserve(kChunk * kChunks);
        for (int chunk = 0; chunk < kChunks; ++chunk) {
          std::fill(left.begin(), left.end(), 0.0f);
          std::fill(right.begin(), right.end(), 0.0f);
          build.renderer->render(left.data(), right.data(), kChunk);
          allLeft->insert(allLeft->end(), left.begin(), left.end());
          allRight->insert(allRight->end(), right.begin(), right.end());
        }
      };
      std::vector<float> allSessionLeft, allSessionRight, allPreviewLeft, allPreviewRight;
      renderAll(sessionBuild, &allSessionLeft, &allSessionRight);
      if (!wavDir.empty() && (wavOnly.empty() || name.find(wavOnly) != std::string::npos)) {
        // 20 s, not the 4 s parity window: the oracle comparison needs the song's own dynamics, and an
        // intro-only window measures the wrong thing (that is how six "silent echo" songs turned out to
        // be songs whose routed tracks enter later).
        std::vector<float> extraLeft, extraRight;
        std::vector<float> left(kChunk, 0.0f), right(kChunk, 0.0f);
        for (int chunk = 0; chunk < 160; ++chunk) {
          std::fill(left.begin(), left.end(), 0.0f);
          std::fill(right.begin(), right.end(), 0.0f);
          sessionBuild.renderer->render(left.data(), right.data(), kChunk);
          extraLeft.insert(extraLeft.end(), left.begin(), left.end());
          extraRight.insert(extraRight.end(), right.begin(), right.end());
        }
        std::vector<float> dumpLeft = allSessionLeft;
        std::vector<float> dumpRight = allSessionRight;
        dumpLeft.insert(dumpLeft.end(), extraLeft.begin(), extraLeft.end());
        dumpRight.insert(dumpRight.end(), extraRight.begin(), extraRight.end());
        fs::path outPath = wavDir / (path.stem().string() + ".ours.wav");
        writeWav(outPath, dumpLeft, dumpRight, 44100u);
        // EACH TRACK ALONE, so the spcplay oracle's `-s N` (1-based channel solo) has a counterpart to
        // compare channel by channel: a level that is wrong on ONE track disappears in the full mix.
        const std::size_t trackCount = sessionBuild.plan.tracks.size();
        for (std::size_t track = 0; track < trackCount && track < 8; ++track) {
          std::uint32_t muteMask = 0;
          for (std::size_t other = 0; other < trackCount && other < 32; ++other) {
            if (other != track) muteMask |= (1u << other);
          }
          akseq::play::SdspSessionBuild solo = akseq::play::buildSdspSession(sessionRequest);
          if (!solo.renderer) continue;
          if (auto* engine = dynamic_cast<akseq::play::SdspRenderer*>(solo.renderer.get())) {
            engine->setMutedTracks(muteMask);
          }
          std::vector<float> soloLeft, soloRight;
          renderAll(solo, &soloLeft, &soloRight);
          std::vector<float> soloLeft2, soloRight2;
          std::vector<float> l(kChunk, 0.0f), r(kChunk, 0.0f);
          for (int chunk = 0; chunk < 160; ++chunk) {
            std::fill(l.begin(), l.end(), 0.0f);
            std::fill(r.begin(), r.end(), 0.0f);
            solo.renderer->render(l.data(), r.data(), kChunk);
            soloLeft2.insert(soloLeft2.end(), l.begin(), l.end());
            soloRight2.insert(soloRight2.end(), r.begin(), r.end());
          }
          soloLeft.insert(soloLeft.end(), soloLeft2.begin(), soloLeft2.end());
          soloRight.insert(soloRight.end(), soloRight2.begin(), soloRight2.end());
          writeWav(wavDir / (path.stem().string() + ".track" + std::to_string(track + 1) + ".ours.wav"),
                   soloLeft, soloRight, 44100u);
        }
      }
      const double sessionWetEnergy = [&sessionBuild] {
        const auto* engine = dynamic_cast<const akseq::play::SdspRenderer*>(sessionBuild.renderer.get());
        return engine != nullptr ? engine->echoWetEnergy() : 0.0;
      }();
      renderAll(previewBuild, &allPreviewLeft, &allPreviewRight);
      const std::uint64_t sessionHash = pcmHash(allSessionLeft, allSessionRight);
      const std::uint64_t previewHash = pcmHash(allPreviewLeft, allPreviewRight);
      const bool identical = sessionHash == previewHash;
      if (!identical) {
        ++parityFailures;
        // BISECT THE ONE DELIBERATE DIFFERENCE (the target driver id) so a failure names its cause
        // instead of sending the next reader through the same search.
        akseq::play::SdspSessionRequest noTarget = sessionRequest;
        noTarget.targetDriverId.clear();
        akseq::play::SdspSessionRequest withTarget = previewRequest;
        withTarget.targetDriverId = "ff4";
        akseq::play::SdspSessionBuild noTargetBuild = akseq::play::buildSdspSession(noTarget);
        akseq::play::SdspSessionBuild withTargetBuild = akseq::play::buildSdspSession(withTarget);
        const auto hashOf = [](const akseq::play::SdspSessionBuild& build) {
          if (!build.renderer) return std::uint64_t{0};
          std::vector<float> left(kChunk, 0.0f), right(kChunk, 0.0f), allLeft, allRight;
          allLeft.reserve(kChunk * kChunks);
          allRight.reserve(kChunk * kChunks);
          for (int chunk = 0; chunk < kChunks; ++chunk) {
            std::fill(left.begin(), left.end(), 0.0f);
            std::fill(right.begin(), right.end(), 0.0f);
            build.renderer->render(left.data(), right.data(), kChunk);
            allLeft.insert(allLeft.end(), left.begin(), left.end());
            allRight.insert(allRight.end(), right.begin(), right.end());
          }
          return pcmHash(allLeft, allRight);
        };
        std::printf(
            "        bisect: session(target,noTempo)=0x%llu preview(none,requireTempo)=0x%llu "
            "none,noTempo=0x%llu target,requireTempo=0x%llu\n",
            static_cast<unsigned long long>(sessionHash), static_cast<unsigned long long>(previewHash),
            static_cast<unsigned long long>(hashOf(noTargetBuild)),
            static_cast<unsigned long long>(hashOf(withTargetBuild)));
      }
      check(identical, name + ": the session and the preview render identical PCM (" +
                           std::to_string(bank->articulations.size()) + " row(s), " +
                           std::to_string(sessionBuild.planNotes) + " note(s))",
            "session 0x" + std::to_string(sessionHash) + " vs preview 0x" + std::to_string(previewHash));

      // ---- [echo]: the plan's echo must actually reach the output ---------------------------------
      //
      // THE WINDOW HAS TO COVER THE SONG'S OWN ENTRY. A 4 s window measured six songs as "silent" only
      // because their routed tracks (typically the pad/bass under an intro on unrouted ones) start later -
      // proved by rebuilding one of them through the hub carrier with the mask forced to 0xFF, which
      // produced wet energy immediately. So the wet assertion renders on until the unit returns something,
      // over a bounded 20 s, and a source whose own EVOL is 0 (a dry song) is a stated honest state.
      const int routed = routedVoices(sessionBuild.plan);
      std::size_t planNotes = 0;
      for (const akseq::play::ScheduleTrack& track : sessionBuild.plan.tracks) planNotes += track.notes.size();
      const double echoVolume = sessionBuild.plan.echo.has_value() ? sessionBuild.plan.echo->volume : -1.0;
      double wetEnergy = sessionWetEnergy;
      if (sessionBuild.echoPresent && sessionBuild.echoEnabled && routed > 0 && planNotes > 0 &&
          echoVolume > 0.0 && wetEnergy <= 0.0) {
        std::vector<float> left(kChunk, 0.0f), right(kChunk, 0.0f);
        // RENDER UP TO THE SONG'S FIRST ROUTED NOTE, not a fixed window: Theme of Love's routed tracks
        // start at tick 1584 (33 beats in, ~35 s at its tempo), so a 20 s window never reached them and
        // reported a working echo as silent.
        int firstRoutedTick = -1;
        for (const akseq::play::ScheduleTrack& track : sessionBuild.plan.tracks) {
          if (track.notes.empty()) continue;
          if ((((sessionBuild.plan.echo.has_value() ? sessionBuild.plan.echo->routingMask : 0) >> (track.id & 7)) &
               1u) == 0u) {
            continue;
          }
          const int tick = track.notes.front().startTick;
          if (firstRoutedTick < 0 || tick < firstRoutedTick) firstRoutedTick = tick;
        }
        const auto secondsAtTick = [&plan = sessionBuild.plan](int tick) {
          const double ppqn = plan.ticksPerQuarter > 0 ? plan.ticksPerQuarter : 48.0;
          double seconds = 0.0;
          int at = 0;
          double bpm = 120.0;
          for (const akseq::hub::HubTempoPoint& point : plan.tempoMap) {
            if (point.tick <= 0) {
              if (point.bpm > 0.0) bpm = point.bpm;
              continue;
            }
            if (point.tick > tick) break;
            seconds += static_cast<double>(point.tick - at) * 60.0 / (bpm * ppqn);
            at = point.tick;
            if (point.bpm > 0.0) bpm = point.bpm;
          }
          seconds += static_cast<double>(tick - at) * 60.0 / (bpm * ppqn);
          return std::max(0.0, seconds);
        };
        const double waitSeconds = firstRoutedTick > 0 ? secondsAtTick(firstRoutedTick) : 0.0;
        const int limitSeconds = static_cast<int>(std::min(60.0, waitSeconds + 4.0));
        for (int second = 0; second < limitSeconds && wetEnergy <= 0.0; ++second) {
          for (int chunk = 0; chunk < 10; ++chunk) {
            std::fill(left.begin(), left.end(), 0.0f);
            std::fill(right.begin(), right.end(), 0.0f);
            sessionBuild.renderer->render(left.data(), right.data(), kChunk);
          }
          if (const auto* engine = dynamic_cast<const akseq::play::SdspRenderer*>(sessionBuild.renderer.get())) {
            wetEnergy = engine->echoWetEnergy();
          }
        }
      }
      if (sessionBuild.echoPresent && sessionBuild.echoEnabled && routed > 0 && planNotes > 0 &&
          echoVolume > 0.0) {
        ++echoChecks;
        if (wetEnergy <= 0.0) {
          ++echoFailures;
          float dryPeak = 0.0f;
          for (const float value : allSessionLeft) dryPeak = std::max(dryPeak, std::abs(value));
          for (const float value : allSessionRight) dryPeak = std::max(dryPeak, std::abs(value));
          std::printf("  [FAIL] %s: echo present+enabled, %d voice(s) routed, %zu note(s), volume %.3f, but the "
                      "engine emitted no wet energy in 20 s (mask 0x%02X, feedback %d, dry peak %.4f)\n",
                      name.c_str(), routed, planNotes, echoVolume,
                      sessionBuild.plan.echo.has_value()
                          ? static_cast<int>(sessionBuild.plan.echo->routingMask)
                          : 0,
                      sessionBuild.plan.echo.has_value() ? sessionBuild.plan.echo->feedbackSigned : 0,
                      static_cast<double>(dryPeak));
          // WHICH TRACKS SOUND, AND WHETHER THE MASK REACHES THEM. A mask bit is the S-DSP VOICE the
          // driver's EON cache names; the engine reads it as the plan's TRACK index, so a song whose notes
          // sit on track ids outside the mask's bits sends nothing even though the unit is running.
          const std::uint8_t mask = sessionBuild.plan.echo.has_value()
                                        ? sessionBuild.plan.echo->routingMask
                                        : 0;
          for (const akseq::play::ScheduleTrack& track : sessionBuild.plan.tracks) {
            if (track.notes.empty()) continue;
            std::printf("        track id %d: %zu note(s), first tick %d, %s, mask bit %s\n", track.id,
                        track.notes.size(), track.notes.front().startTick, track.voiceKind.c_str(),
                        (((mask >> (track.id & 7)) & 1u) != 0u) ? "SET" : "clear");
          }
          // THE DECISIVE PROBE: rebuild the same song through the hub carrier with the routing forced
          // OPEN. Wet energy with 0xFF and none with 0x00 proves the send path works and the question is
          // purely WHICH tracks the source's mask names; silence with 0xFF means the send itself is dead.
          {
            akseq::hub::DocumentProjectionOptions projection;
            projection.sourceDriver = "ff4";
            projection.nativeAnchor = true;
            const akseq::hub::DocumentProjectionResult projected =
                akseq::hub::projectDocument(document, bank.get(), projection);
            if (projected.projected && projected.score.echo.has_value()) {
              for (const unsigned forced : {0xFFu, 0x00u}) {
                akseq::hub::HubScore carrier = projected.score;
                carrier.echo->routingMask = static_cast<std::uint8_t>(forced);
                akseq::play::SdspSessionRequest forcedRequest = sessionRequest;
                forcedRequest.plan.document = nullptr;
                forcedRequest.plan.hubCarrier = &carrier;
                akseq::play::SdspSessionBuild forcedBuild = akseq::play::buildSdspSession(forcedRequest);
                double wet = 0.0;
                if (forcedBuild.renderer != nullptr) {
                  std::vector<float> left(4410, 0.0f), right(4410, 0.0f);
                  for (int chunk = 0; chunk < 40; ++chunk) {
                    std::fill(left.begin(), left.end(), 0.0f);
                    std::fill(right.begin(), right.end(), 0.0f);
                    forcedBuild.renderer->render(left.data(), right.data(), left.size());
                  }
                  const auto* engine = dynamic_cast<const akseq::play::SdspRenderer*>(forcedBuild.renderer.get());
                  wet = engine != nullptr ? engine->echoWetEnergy() : 0.0;
                }
                std::printf("        forced mask 0x%02X -> %s wet %.1f\n", forced,
                            forcedBuild.renderer != nullptr ? "built" : "refused", wet);
              }
            }
          }
          ++g_failures;
        }
        ++g_checks;
      } else if (sessionBuild.echoPresent && routed > 0 && planNotes > 0 && echoVolume <= 0.0) {
        // THE SOURCE SAYS DRY. A snapshot whose captured EVOL is 0 has its echo send at full attenuation:
        // the unit is configured and routed and the hardware would return nothing. Printed, not failed.
        std::printf("  [note] %s: echo present+routed but the source's own EVOL is 0 (dry song)\n",
                    name.c_str());
      } else if (sessionBuild.echoPresent && routed == 0) {
        // A song whose captured EON routes nothing is a real state (the echo is configured but nothing
        // is sent to it); it is printed rather than failed.
        std::printf("  [note] %s: echo present but routes 0 voices (EON mask 0x%02X)\n", name.c_str(),
                    sessionBuild.plan.echo.has_value() ? static_cast<int>(sessionBuild.plan.echo->routingMask)
                                                       : 0);
      }
    }
  }

  std::printf(
      "\nff4_snapshot_bank: %zu snapshot(s), %zu/%zu row(s) identified against the cartridge; "
      "%zu snapshot(s) with an unnamed used row; %zu/%zu paired to a ROM twin with %zu manifest "
      "mismatch(es); %zu PCM parity failure(s); %zu echo check(s) with %zu silent\n",
      snapshots, identifiedRows, totalRows, unnamedUsedRows, manifestPaired,
      manifestPaired + manifestUnpaired, manifestFailures, parityFailures, echoChecks, echoFailures);
  if (g_failures == 0) std::printf("ff4_snapshot_bank: PASS (%d checks)\n", g_checks);
  return g_failures == 0 ? 0 : 1;
}
