// Akao Sequencer -- RADICAL DREAMERS / BSGAME decoder + .spc probe test (docs/137).
//
// WHAT THIS FILE IS: the acceptance test for the AKAO SNES V4 **BSGAME** profile (Radical Dreamers) --
// `Ff6Variant::BsGame` in the V4 decoder, the `.spc` probe/detection, the decoder-level `Ff6Song` entry
// points, the BSGAME song-region capacity rule, and the BSGAME branch of the native `.spc` writer.
//
// THE FIXTURE-FREE HALF pins the tables and semantics with no corpus:
//   * the BSGAME 60-byte command-length table byte-for-byte against VGMTrans' `BSGAME_VCMD_LEN_TABLE`
//     (AkaoSnesScanner.cpp lines 476-480), and that FF6's and CT's tables did not drift;
//   * the variant enum values (appended, never renumbered), the names, the driver-relative table offsets,
//     the song bases, the timer and the tempo law (operand $48 -> 72.12 BPM);
//   * a SYNTHETIC stream that pins $EB (end with one consumed operand), $F7/$F8/$F9/$FA/$FD/$FE widths and
//     non-terminating behaviour, $E8's one-shot duration, the typed $F4/$F7/$F8 records and the percussion
//     mode -- none of which occur in enough of the corpus to be pinned there -- AND the same bytes decoded
//     as FF6, to prove the FF6/CT walk keeps its variant widths while `$E8` now applies there too (2026-10-27,
//     the Boss Battle 1 delayed-start fix; see the assertion near the end of the synthetic block).
//
// THE FIXTURE-GATED HALF runs on `RDSNES/` (the user's 24 snapshots; gitignored) and exits 3 (SKIP) without
// it:
//   * probe + decode all 24 -> variant BSGAME, the six measured table addresses, per-song census pinned
//     (tracks/notes/ties/rests/ticks/tempo operands/end classes), the corpus opcode census pinned;
//   * the no-regression corpus: every `FF6SNES/*.spc` and `CTSNES/*.spc` that the existing probe reads
//     still reads as ITS OWN variant and NONE becomes BSGAME;
//   * the BSGAME capacity rule (6876 bytes from the S-DSP directory, 24/24);
//   * a writer round trip: each song exported against its own snapshot via `exportFf6Spc` with
//     `expectedVariant=BsGame`, re-read and re-decoded -- notes, per-track counts, end classes and total
//     ticks preserved.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/akao_snes_v4.h"
#include "akseq/codec/snes/ff6_spc_encode.h"
#include "akseq/codec/snes/snes_spc.h"
#include "akseq/hub/document.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/hub_schedule.h"
#include "akseq/play/sdsp_engine.h"
#include "akseq/play/spc_material.h"
namespace {

int g_checks = 0;
int g_failures = 0;

void Check(bool ok, const std::string& what) {
  ++g_checks;
  if (!ok) {
    ++g_failures;
    std::printf("  FAIL  %s\n", what.c_str());
  }
}

std::vector<std::uint8_t> readFile(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return {};
  return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(in)),
                                   std::istreambuf_iterator<char>());
}

// A 64 KiB-style ARAM-image template for the decoder's ROM-shaped entry: the 36-byte V4 header at 0x40,
// the track region at 0x64 (header + 0x24, as buildFf6AramImage requires), window + D == region, and the
// eight pointers written as D / E (one track, seven NULLs). No driver image: the decode then uses the
// variant's DOCUMENTED tables, which is exactly what a fixture-free semantic test wants.
struct SyntheticSong {
  std::vector<std::uint8_t> image;
  akseq::codec::snes::Ff6RomSong song;
};

SyntheticSong makeSyntheticSong(const std::vector<std::uint8_t>& stream) {
  using namespace akseq::codec::snes;


  constexpr std::uint32_t kHeader = 0x40;
  constexpr std::uint16_t kD = 0x20;       // window-relative track-region address
  constexpr std::uint32_t kRegion = 0x64;  // header + 0x24
  SyntheticSong out;
  out.image.assign(kRegion + stream.size(), 0);
  std::memcpy(out.image.data() + kRegion, stream.data(), stream.size());
  const std::uint16_t e = static_cast<std::uint16_t>(kD + stream.size());
  const auto put = [&out](std::size_t at, std::uint16_t value) {
    out.image[at] = static_cast<std::uint8_t>(value & 0xFF);
    out.image[at + 1] = static_cast<std::uint8_t>(value >> 8);
  };
  put(kHeader, kD);
  put(kHeader + 2, e);
  put(kHeader + 4, kD);  // track 0 starts at the region's first byte
  for (int t = 1; t < kFf6TrackCount; ++t) put(kHeader + 4 + 2 * t, e);  // NULL
  for (int t = 0; t < kFf6TrackCount; ++t) put(kHeader + 20 + 2 * t, t == 0 ? kD : e);
  out.song.title = "synthetic";
  out.song.romHeader = kHeader;
  out.song.romTrackRegion = kRegion;
  out.song.window = kRegion - kD;
  out.song.trackRegionAddr = kD;
  out.song.endAddr = e;
  out.song.span = static_cast<std::uint16_t>(stream.size());
  out.song.trackCount = 1;
  out.song.index12IsTie = 1;
  return out;
}

const char* endName(akseq::codec::snes::Ff6TrackEnd end) {
  using akseq::codec::snes::Ff6TrackEnd;
  switch (end) {
    case Ff6TrackEnd::NotStarted: return "NULL";
    case Ff6TrackEnd::End: return "end";
    case Ff6TrackEnd::GotoLoop: return "gotoloop";
    case Ff6TrackEnd::BreakCycle: return "breakcycle";
    case Ff6TrackEnd::CpuJump: return "cpujump";
    case Ff6TrackEnd::LoopEndUnbalanced: return "loopend";
    case Ff6TrackEnd::OutOfRange: return "oor";
    case Ff6TrackEnd::BudgetExhausted: return "budget";
  }
  return "?";
}

}  // namespace

void runHubRouteCensus(const std::vector<std::filesystem::path>& files) {
  // --- THE HUB PLAYBACK ROUTE: does each note reach its OWN sample? (user report 2026-11-15) -----------
  //
  // "Radical Dreamers: all notes are ... nylon string guitars and samples are all off. This is supposed to be
  // a custom Chrono Trigger Akao." The sequencer plays the hub PLAN through the S-DSP engine, so this runs the
  // app's own chain (ui/shell.cpp openV4Spc: slot bank -> decodeFf6SpcToFf7 -> projectDocument("rd") ->
  // scheduleFromHub) for EVERY fixture and checks the two joins that decide whether a note plays its sample:
  //
  //   1. program -> bank row: RD's `$DC` operand IS the S-DSP SRCN slot (docs/137 section 3.7), and the slot
  //      bank maps PROGRAM == SLOT, so the row a program selects must carry that same `sourceDirSlot`;
  //   2. row -> bytes: the row's recorded source offset must be the DIR slot's own start address. RD's DIR
  //      entries are NOT in ascending address order (a song can point slot 34 at $80D0 and slot 35 at $7A46),
  //      so a builder that walks the packed BRR chain in slot order pairs the wrong bytes with a slot while
  //      the slot label still reads right - "samples are all off" with nothing to see in the program map.
  //
  // A song whose slot bank refuses falls back to the address-ordered auto bank, which has NO program map: every
  // program then resolves by row ordinal, i.e. ONE wrong instrument for the whole song. That count is printed.
  //
  // IT IS A FUNCTION, NOT AN INLINE BLOCK, because a SpcSnapshot is 64 KiB on the stack and main() already
  // holds one per corpus loop; adding another to its frame overflowed the 1 MiB stack (0xC00000FD).
  std::size_t songs = 0;
  std::size_t songsWithNotes = 0;
  std::size_t songsSlotKeyed = 0;
  std::size_t songsAllProgramsOnTheirSlot = 0;
  std::size_t songsWrongRow = 0;
  std::size_t songsWrongMaterial = 0;
  std::size_t notes = 0;
  std::size_t notesWithoutInstrument = 0;
  std::size_t engineNotes = 0;
  std::size_t engineNotesWithSample = 0;
  std::size_t songsEngineMissing = 0;
  for (const std::filesystem::path& file : files) {
    const std::vector<std::uint8_t> bytes = readFile(file.string());
    if (bytes.empty()) continue;
    const auto snapshot = akseq::codec::snes::SpcSnapshot::fromBytes(bytes);
    if (!snapshot.ok()) continue;
    ++songs;
    std::string bankDetail;
    const std::shared_ptr<const akseq::play::AkaoBank> slotBank =
        akseq::play::buildSnesSpcSlotBankForImport(bytes, &bankDetail);
    const bool slotKeyed = slotBank != nullptr && !slotBank->empty();
    std::shared_ptr<const akseq::play::AkaoBank> bank = slotBank;
    if (!slotKeyed) {
      std::string autoDetail;
      bank = akseq::play::buildSnesAutoBankForImport({}, bytes, &autoDetail);
    }
    if (bank == nullptr || bank->empty()) continue;
    if (slotKeyed) ++songsSlotKeyed;
    akseq::codec::snes::Ff6ConvertOptions convertOptions{};
    convertOptions.replaceSoundbank = true;
    auto converted = akseq::codec::snes::decodeFf6SpcToFf7(snapshot.value, convertOptions);
    if (!converted.ok()) continue;
    akseq::hub::DocumentProjectionOptions projectionOptions;
    projectionOptions.sourceDriver = "rd";
    projectionOptions.nativeAnchor = true;
    const akseq::hub::DocumentProjectionResult projected =
        akseq::hub::projectDocument(converted.value, bank.get(), projectionOptions);
    if (!projected.projected) continue;
    const akseq::play::HubSchedule plan = akseq::play::scheduleFromHub(projected.score);
    std::size_t songNotes = 0;
    std::size_t songMissing = 0;
    std::map<int, std::size_t> programs;
    for (const akseq::play::ScheduleTrack& track : plan.tracks) {
      for (const akseq::play::ScheduleNote& note : track.notes) {
        ++songNotes;
        if (note.instrumentId.empty()) {
          ++songMissing;
          continue;
        }
        ++programs[note.program];
      }
    }
    notes += songNotes;
    notesWithoutInstrument += songMissing;
    if (songNotes == 0) continue;
    ++songsWithNotes;
    // 1. PROGRAM -> ROW, and 2. ROW -> ITS SLOT'S BYTES.
    bool rowOk = true;
    for (const auto& [program, count] : programs) {
      (void)count;
      if (program < 0) {
        rowOk = false;
        continue;
      }
      const std::size_t row = bank->articulationForProgram(program);
      if (row >= bank->articulations.size()) {
        rowOk = false;
        continue;
      }
      const akseq::play::AkaoArticulation& art = bank->articulations[row];
      // A MELODIC PROGRAM (below the drum range) IS its DIR slot, so the row the map selects must carry that
      // slot. A DRUM PROGRAM (`AkaoBank::kPercussionProgramBase + k`, RD's `$DC 64+k`) selects kit entry k from
      // the driver's own table at ARAM $F120, so its row's DIR slot is the KIT ENTRY's sample: what has to hold
      // there is that the map answers it at all and that the row really is a percussion row.
      if (slotKeyed) {
        if (program >= static_cast<int>(akseq::play::AkaoBank::kPercussionProgramBase)) {
          if (static_cast<std::size_t>(program) >= bank->programMap.size() ||
              bank->programMap[static_cast<std::size_t>(program)] < 0) {
            rowOk = false;
          } else if (art.percussionIndex < 0) {
            rowOk = false;
          }
        } else if (art.sourceDirSlot != static_cast<std::uint16_t>(program)) {
          rowOk = false;
        }
      }
    }
    if (rowOk) ++songsAllProgramsOnTheirSlot; else ++songsWrongRow;
    // The material join: only rows that RECORD a source offset are checkable (0 = the builder states none).
    const auto dspRegisters = snapshot.value.dsp();
    const std::span<const std::uint8_t> aram = snapshot.value.aram();
    const std::uint32_t dirPage = static_cast<std::uint32_t>(dspRegisters[0x5D]) << 8;
    bool materialOk = true;
    for (const auto& [program, count] : programs) {
      (void)count;
      if (program < 0) continue;
      const std::size_t row = bank->articulationForProgram(program);
      if (row >= bank->articulations.size()) continue;
      const akseq::play::AkaoArticulation& art = bank->articulations[row];
      if (art.sourceBrrOffset == 0) continue;
      const std::size_t slot = art.sourceDirSlot;
      if (slot >= 64 || dirPage + 4 * slot + 4 > aram.size()) continue;
      const std::uint32_t start =
          static_cast<std::uint32_t>(aram[dirPage + 4 * slot] | (aram[dirPage + 4 * slot + 1] << 8));
      if (start == 0xFFFFu) continue;
      if (art.sourceBrrOffset != 0x100u + start) materialOk = false;
    }
    if (!materialOk) ++songsWrongMaterial;
    // AND THE ENGINE'S OWN VIEW, which is what the user hears: build the S-DSP material from the snapshot's
    // ARAM/DIR exactly as the app does and configure the renderer with the plan. A note whose row has no
    // decodable sample stays MISSING in the engine (silence), so equality here is the end-to-end statement
    // that every RD note reaches audio.
    {
      const akseq::play::SpcSdspMaterial material = akseq::play::buildSpcSdspMaterial(
          aram, static_cast<int>(dspRegisters[0x5D]), bank.get(), dspRegisters);
      akseq::play::SdspEngineConfig engineConfig;
      engineConfig.sampleRate = 32000;
      engineConfig.masterVolume = 0.5;
      engineConfig.pitchModulationMask = material.pitchModulationMask;
      engineConfig.noiseMask = material.noiseMask;
      engineConfig.noiseRate = material.noiseRate;
      engineConfig.samples = material.samples;
      akseq::play::SdspEngine engine;
      std::string engineError;
      if (engine.configure(engineConfig, plan, &engineError)) {
        engineNotes += engine.plannedNotes();
        engineNotesWithSample += engine.plannedNotesWithSample();
        if (engine.plannedNotesWithSample() != engine.plannedNotes()) {
          ++songsEngineMissing;
          std::printf("  ENGINE MISSING %s: %zu/%zu note(s) resolve to a sample\n",
                      file.filename().string().c_str(), engine.plannedNotesWithSample(),
                      engine.plannedNotes());
        }
      }
    }
    if (!rowOk || !materialOk) {
      std::printf("  hub route %s: %zu note(s), slot-keyed=%d programs=%zu row-join=%s material-join=%s\n",
                  file.filename().string().c_str(), songNotes, slotKeyed ? 1 : 0, programs.size(),
                  rowOk ? "ok" : "WRONG", materialOk ? "ok" : "WRONG");
      for (const auto& [program, count] : programs) {
        const std::size_t row = bank->articulationForProgram(program);
        const int mapEntry = static_cast<std::size_t>(program) < bank->programMap.size()
                                 ? bank->programMap[static_cast<std::size_t>(program)]
                                 : -2;
        std::printf("    prog %d x%zu: map=%d row=%zu slot=%d\n", program, count, mapEntry, row,
                    row < bank->articulations.size()
                        ? static_cast<int>(bank->articulations[row].sourceDirSlot)
                        : -1);
      }
    }
  }
  std::printf(
      "hub route corpus: %zu song(s), %zu with notes; %zu slot-keyed, %zu with every used program on its own "
      "slot row, %zu with a wrong row, %zu with wrong sample bytes; %zu note(s), %zu without an instrument\n",
      songs, songsWithNotes, songsSlotKeyed, songsAllProgramsOnTheirSlot, songsWrongRow, songsWrongMaterial,
      notes, notesWithoutInstrument);
  std::printf("hub route engine: %zu mapped note(s) start on %zu sample(s); %zu song(s) with missing samples\n",
              engineNotes, engineNotesWithSample, songsEngineMissing);
  Check(songsEngineMissing == 0, "hub route: the S-DSP engine resolves every RD note to a sample");
  Check(songsWithNotes > 0, "hub route: the corpus projects to plans with notes");
  Check(notesWithoutInstrument == 0, "hub route: every RD note reaches an instrument");
  Check(songsWrongRow == 0, "hub route: every program selects the bank row that carries its own DIR slot");
  Check(songsWrongMaterial == 0, "hub route: every used row's bytes are its DIR slot's bytes");
}



// A 16-bit stereo WAV writer, so an RD render can be handed to the spcplay oracle for the A/B the ground rules
// require (docs/175: "a symptom is not understood until the oracle render and ours are time-aligned"). The app's
// own chain is reproduced exactly as `openV4Spc` runs it.
void writeWav16(const std::string& path, const std::vector<float>& left, const std::vector<float>& right,
                unsigned rate) {
  std::ofstream out(path, std::ios::binary);
  const std::uint32_t frames = static_cast<std::uint32_t>(std::min(left.size(), right.size()));
  const std::uint32_t dataBytes = frames * 4;
  char header[44];
  std::memcpy(header, "RIFF", 4);
  const std::uint32_t riff = 36 + dataBytes;
  std::memcpy(header + 4, &riff, 4);
  std::memcpy(header + 8, "WAVEfmt ", 8);
  const std::uint32_t fmt = 16;
  std::memcpy(header + 16, &fmt, 4);
  const std::uint16_t pcm = 1, channels = 2;
  std::memcpy(header + 20, &pcm, 2);
  std::memcpy(header + 22, &channels, 2);
  std::memcpy(header + 24, &rate, 4);
  const std::uint32_t byteRate = rate * 4;
  std::memcpy(header + 28, &byteRate, 4);
  const std::uint16_t align = 4, bits = 16;
  std::memcpy(header + 32, &align, 2);
  std::memcpy(header + 34, &bits, 2);
  std::memcpy(header + 36, "data", 4);
  std::memcpy(header + 40, &dataBytes, 4);
  out.write(header, 44);
  std::vector<std::int16_t> interleaved(frames * 2);
  for (std::uint32_t i = 0; i < frames; ++i) {
    interleaved[i * 2] = static_cast<std::int16_t>(std::lrint(std::clamp(left[i], -1.0f, 1.0f) * 32767.0f));
    interleaved[i * 2 + 1] = static_cast<std::int16_t>(std::lrint(std::clamp(right[i], -1.0f, 1.0f) * 32767.0f));
  }
  out.write(reinterpret_cast<const char*>(interleaved.data()),
            static_cast<std::streamsize>(interleaved.size() * sizeof(std::int16_t)));
}

// `rd_snes wav <spc> <out.wav> [seconds]`: one RD song through the app's chain, rendered by the S-DSP engine.
int renderWav(const std::string& spcPath, const std::string& outPath, double seconds) {
  const std::vector<std::uint8_t> bytes = readFile(spcPath);
  if (bytes.empty()) {
    std::printf("rd_snes wav: cannot read %s\n", spcPath.c_str());
    return 1;
  }
  const auto snapshot = akseq::codec::snes::SpcSnapshot::fromBytes(bytes);
  if (!snapshot.ok()) {
    std::printf("rd_snes wav: not an .spc snapshot\n");
    return 1;
  }
  std::string bankDetail;
  const std::shared_ptr<const akseq::play::AkaoBank> bank =
      akseq::play::buildSnesSpcSlotBankForImport(bytes, &bankDetail);
  if (bank == nullptr || bank->empty()) {
    std::printf("rd_snes wav: %s\n", bankDetail.c_str());
    return 1;
  }
  akseq::codec::snes::Ff6ConvertOptions convertOptions{};
  convertOptions.replaceSoundbank = true;
  (void)akseq::codec::snes::ff6FillBsGameSlotEnvelopesFromAram(snapshot.value.aram(), 0x2380, convertOptions);
  auto converted = akseq::codec::snes::decodeFf6SpcToFf7(snapshot.value, convertOptions);
  if (!converted.ok()) {
    std::printf("rd_snes wav: decode: %s\n", converted.error.detail.c_str());
    return 1;
  }
  akseq::hub::DocumentProjectionOptions projectionOptions;
  projectionOptions.sourceDriver = "rd";
  projectionOptions.nativeAnchor = true;
  const akseq::hub::DocumentProjectionResult projected =
      akseq::hub::projectDocument(converted.value, bank.get(), projectionOptions);
  if (!projected.projected) {
    std::printf("rd_snes wav: %s\n", projected.reason.c_str());
    return 1;
  }
  const akseq::play::HubSchedule plan = akseq::play::scheduleFromHub(projected.score);
  const auto dspRegisters = snapshot.value.dsp();
  const std::span<const std::uint8_t> aram = snapshot.value.aram();
  const akseq::play::SpcSdspMaterial material = akseq::play::buildSpcSdspMaterial(
      aram, static_cast<int>(dspRegisters[0x5D]), bank.get(), dspRegisters);
  akseq::play::SdspEngineConfig engineConfig;
  engineConfig.sampleRate = 32000;
  engineConfig.masterVolume = 0.5;
  engineConfig.pitchModulationMask = material.pitchModulationMask;
  engineConfig.noiseMask = material.noiseMask;
  engineConfig.noiseRate = material.noiseRate;
  engineConfig.samples = material.samples;
  // THE FIRST NOTES, printed so an oracle A/B can say WHAT differs rather than only that it does.
  {
    std::size_t printed = 0;
    std::size_t drumNotes = 0;
    std::size_t melodicNotes = 0;
    for (const akseq::play::ScheduleTrack& track : plan.tracks) {
      if (!track.notes.empty()) {
        const auto& n0 = track.notes[0];
        std::printf("  first| track %d tick %d pitch %.0f prog %d inst %s (count=%zu)\n", track.id,
                    n0.startTick, n0.pitch, n0.program, n0.instrumentId.c_str(), track.notes.size());
      }
      for (const akseq::play::ScheduleNote& note : track.notes) {
        (void)printed;
        if (note.instrumentId.rfind("psx:art:", 0) == 0) {
          const std::size_t row = static_cast<std::size_t>(std::atoi(note.instrumentId.c_str() + 8));
          if (row < bank->articulations.size() && bank->articulations[row].percussionIndex >= 0) {
            ++drumNotes;
          } else {
            ++melodicNotes;
          }
        }
      }
    }
    std::printf("  notes: %zu drum row(s), %zu melodic row(s)\n", drumNotes, melodicNotes);
  }
  akseq::play::SdspEngine engine;
  std::string engineError;
  if (!engine.configure(engineConfig, plan, &engineError)) {
    std::printf("rd_snes wav: engine: %s\n", engineError.c_str());
    return 1;
  }
  const std::size_t frames = static_cast<std::size_t>(seconds * 32000.0);
  std::vector<float> left(frames, 0.0f), right(frames, 0.0f);
  engine.render(left.data(), right.data(), frames);
  writeWav16(outPath, left, right, 32000);
  std::printf("rd_snes wav: %zu frames, %zu/%zu note(s) with a sample -> %s\n", frames,
              engine.plannedNotesWithSample(), engine.plannedNotes(), outPath.c_str());
  return 0;
}

int main(int argc, char** argv) {
  if (argc >= 4 && std::string(argv[1]) == "wav") {
    return renderWav(argv[2], argv[3], argc >= 5 ? std::atof(argv[4]) : 12.0);
  }

  using namespace akseq;
  using namespace akseq::codec::snes;

  const std::string dir = AKSEQ_RD_DIR;
  if (dir.empty()) {
    std::printf("rd_snes: SKIP (no AKSEQ_RD_DIR)\n");
    return 3;
  }

  // --- the fixture-free pins --------------------------------------------------------------------

  Check(static_cast<std::uint8_t>(Ff6Variant::FinalFantasy6) == 0 &&
            static_cast<std::uint8_t>(Ff6Variant::ChronoTrigger) == 1 &&
            static_cast<std::uint8_t>(Ff6Variant::BsGame) == 2,
        "the variant values are appended, not renumbered (FF6=0, CT=1, BsGame=2)");
  Check(ff6DocumentedCommandLengths().size() == 60 && ff6CtDocumentedCommandLengths().size() == 60 &&
            ff6BsGameDocumentedCommandLengths().size() == 60,
        "all three command-length tables have 60 entries ($C4..$FF)");
  // THE BSGAME TABLE, PINNED FROM VGMTrans AkaoSnesScanner.cpp:476-480 (the minority version table),
  // not from the fixture: the fixture is what CONFIRMS the transcription.
  const std::vector<std::uint8_t> vgmtransBsGame = {
      0x01, 0x02, 0x01, 0x02, 0x02, 0x03, 0x00, 0x03, 0x00, 0x02, 0x00, 0x01, 0x00, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00,
      0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x01,
      0x02, 0x01, 0x02, 0x01, 0x03, 0x02, 0x01, 0x01, 0x01, 0x03, 0x00, 0x00, 0x01, 0x00, 0x00};
  const auto bsGameLengths = ff6BsGameDocumentedCommandLengths();
  Check(std::equal(bsGameLengths.begin(), bsGameLengths.end(), vgmtransBsGame.begin()),
        "the BSGAME command-length table equals VGMTrans' BSGAME_VCMD_LEN_TABLE byte for byte");
  Check(ff6DocumentedCommandLengthsForVariant(Ff6Variant::BsGame).data() == bsGameLengths.data(),
        "the variant dispatch returns the BSGAME table, not the FF6 one");
  Check(ff6DocumentedCommandLengthsForVariant(Ff6Variant::FinalFantasy6).data() ==
            ff6DocumentedCommandLengths().data() &&
            ff6DocumentedCommandLengthsForVariant(Ff6Variant::ChronoTrigger).data() ==
                ff6CtDocumentedCommandLengths().data(),
        "FF6 and CT still dispatch to their own tables (no drift)");
  Check(bsGameLengths[0xF4 - 0xC4] == 1 && bsGameLengths[0xF7 - 0xC4] == 1 &&
            bsGameLengths[0xF8 - 0xC4] == 1 && bsGameLengths[0xF9 - 0xC4] == 1 &&
            bsGameLengths[0xFA - 0xC4] == 3 && bsGameLengths[0xFB - 0xC4] == 0 &&
            bsGameLengths[0xFC - 0xC4] == 0 && bsGameLengths[0xFD - 0xC4] == 1 &&
            bsGameLengths[0xFE - 0xC4] == 0 && bsGameLengths[0xFF - 0xC4] == 0,
        "BSGAME widths: $F4 1, $F7 1, $F8 1, $F9 1, $FA 3, $FB 0, $FC 0, $FD 1, $FE 0, $FF 0");
  Check(bsGameLengths[0xEB - 0xC4] == 1 && ff6DocumentedCommandLengths()[0xEB - 0xC4] == 0,
        "BSGAME's $EB carries one operand while FF6's $EB is a zero-operand end (the documented "
        "VGMTrans table/event-map discrepancy)");
  Check(std::string(ff6CommandNameForVariant(0xF4, Ff6Variant::BsGame)) == "VolumeAlt" &&
            std::string(ff6CommandNameForVariant(0xF7, Ff6Variant::BsGame)) == "EchoFeedback" &&
            std::string(ff6CommandNameForVariant(0xF8, Ff6Variant::BsGame)) == "EchoFir" &&
            std::string(ff6CommandNameForVariant(0xF9, Ff6Variant::BsGame)) ==
                "CpuControlledSetValue" &&
            std::string(ff6CommandNameForVariant(0xFA, Ff6Variant::BsGame)) ==
                "CpuControlledJumpV2" &&
            std::string(ff6CommandNameForVariant(0xFB, Ff6Variant::BsGame)) == "PercussionOn" &&
            std::string(ff6CommandNameForVariant(0xFC, Ff6Variant::BsGame)) == "PercussionOff" &&
            std::string(ff6CommandNameForVariant(0xFD, Ff6Variant::BsGame)) == "Unknown1" &&
            std::string(ff6CommandNameForVariant(0xFE, Ff6Variant::BsGame)) == "Unknown0" &&
            std::string(ff6CommandNameForVariant(0xEB, Ff6Variant::BsGame)) == "End",
        "the BSGAME command names are VGMTrans' BSGAME map");
  Check(std::string(ff6CommandNameForVariant(0xF4, Ff6Variant::FinalFantasy6)) == "MasterVolume" &&
            std::string(ff6CommandNameForVariant(0xF4, Ff6Variant::ChronoTrigger)) == "MasterVolume",
        "FF6 and CT keep their own $F4 name (no drift)");
  Check(ff6NoteLadderInDriver(Ff6Variant::BsGame) == 0x1E3B &&
            ff6PitchTableInDriver(Ff6Variant::BsGame) == 0x1DF5 &&
            ff6CommandLengthsInDriver(Ff6Variant::BsGame) == 0x1664 &&
            ff6CommandAddressesInDriver(Ff6Variant::BsGame) == 0x15EC &&
            ff6DriverImageBytes(Ff6Variant::BsGame) == 0x1FC0 &&
            ff6SongAramBase(Ff6Variant::BsGame) == 0x2424,
        "the BSGAME driver-relative offsets and song base (ladder +$1E3B, pitch +$1DF5, vcmd lengths "
        "+$1664, handlers +$15EC, image 0x1FC0, region $2424)");
  Check(kBsGameSongHeaderAram == 0x2400 && kBsGameTimer0Frequency == 0x27 &&
            kBsGameBpmPerTempoOperand > 1.0015 && kBsGameBpmPerTempoOperand < 1.0017,
        "BSGAME's header ($2400), timer ($27) and tempo law (operand x 1.0016026)");
  Check(std::abs(kBsGameBpmPerTempoOperand * 0x48 - 72.1154) < 0.01,
        "song 01's first tempo operand $48 is 72.12 BPM under the FF6/BSGAME law (VGMTrans MIDI)");
  Check(std::string(ff6VariantName(Ff6Variant::BsGame)).find("BSGAME") != std::string::npos,
        "the variant has a printable name");

  // --- the synthetic-stream semantic pins (fixture-free, no converter) -------------------------
  //
  // The 24-file corpus does not exercise $F9/$FA/$FD/$FE/$EB (measured: zero occurrences of each), so
  // their WIDTHS and non-terminating behaviour are pinned on a crafted stream instead: if a width were
  // wrong the walk would desynchronise and the assertions below would see the wrong event count.
  {
    using namespace akseq::codec::snes;
    const std::vector<std::uint8_t> stream = {
        0x00,                    // note: ladder[0] = 192 ticks
        0xE8, 0x14,              // $E8 OnetimeDuration 20 -> the NEXT note's length (BsGame only)
        0x01,                    // note: would be ladder[1] = 96, must be 20 under BsGame
        0xF4, 0x55,              // $F4 VolumeAlt (1B)
        0xF7, 0x20,              // $F7 EchoFeedback (1B; FF6's $F7 is 2B)
        0xF8, 0x11,              // $F8 EchoFir (1B; FF6's $F8 is 2B)
        0xF9, 0x07,              // $F9 CpuControlledSetValue (1B)
        0xFA, 0x01, 0x34, 0x12,  // $FA CpuControlledJumpV2 (3B; not taken)
        0xFB,                    // $FB PercussionOn (0B)
        0x02,                    // note: ladder[2] = 64 ticks (in percussion mode)
        0xFC,                    // $FC PercussionOff (0B)
        0xFD, 0x9A,              // $FD Unknown1 (1B, NOT a terminator)
        0xFE,                    // $FE Unknown0 (0B, NOT a terminator)
        0xEB, 0x77,              // $EB End -- BSGAME's table gives it ONE operand byte
        0xFF,                    // garbage AFTER the terminator: must never be read
    };
    const SyntheticSong synth = makeSyntheticSong(stream);
    Ff6DecodeOptions options;
    options.variant = Ff6Variant::BsGame;
    const auto decoded = decodeFf6RomSong(synth.image, synth.song, options, kFf6DriverBaseUnknown);
    Check(decoded.ok(), "the synthetic BSGAME stream decodes: " +
                            (decoded.ok() ? std::string("ok") : decoded.error.detail));
    if (decoded.ok()) {
      const Ff6Song& song = decoded.value;
      const Ff6Track& track = song.tracks[0];
      Check(song.variant == Ff6Variant::BsGame, "the synthetic song records the BsGame variant");
      Check(std::equal(song.tables.commandLengths.begin(), song.tables.commandLengths.end(),
                       ff6BsGameDocumentedCommandLengths().begin()),
            "a driver-less BSGAME decode walks with the BSGAME command-length table");
      Check(track.end == Ff6TrackEnd::End && track.endRomAddress == 0x64 + 22,
            "the walk ends at the $EB byte (region+22 = the terminal command)");
      Check(song.noteCount == 3 && track.notes.size() == 3,
            "the stream decodes exactly three note bytes (got " + std::to_string(song.noteCount) + ")");
      Check(track.notes.size() == 3 && track.notes[0].duration == 192 &&
                !track.notes[0].durationOverridden,
            "the first note keeps its ladder length (192) with no $E8 override");
      Check(track.notes.size() == 3 && track.notes[1].duration == 20 &&
                track.notes[1].durationOverridden,
            "the note after $E8 14 gets length 20, flagged as a $E8 override (the corpus measurement)");
      Check(track.notes.size() == 3 && track.notes[2].duration == 64 &&
                !track.notes[2].durationOverridden,
            "the next note returns to the ladder (64) -- the $E8 override is one-shot");
      Check(song.maxTicks == 276 && track.endTick == 276,
            "the song's ticks are 192+20+64 = 276 (got " + std::to_string(song.maxTicks) + ")");
      Check(track.events.size() == 11,
            "11 command events are recorded and the trailing $FF after the $EB operand is never read (got " +
                std::to_string(track.events.size()) + ")");
      const auto countOf = [&song](int opcode) -> std::size_t {
        const auto it = song.commandCounts.find(opcode);
        return it == song.commandCounts.end() ? 0 : it->second;
      };
      Check(countOf(0xF4) == 1 && countOf(0xF7) == 1 && countOf(0xF8) == 1 && countOf(0xF9) == 1 &&
                countOf(0xFA) == 1 && countOf(0xFB) == 1 && countOf(0xFC) == 1 && countOf(0xFD) == 1 &&
                countOf(0xFE) == 1 && countOf(0xEB) == 1 && countOf(0xFF) == 0,
            "every synthetic command is counted once, and the post-terminator $FF is not decoded");
      Check(track.altVolume.size() == 1 && track.altVolume[0].operand == 0x55 &&
                track.lastAltVolume == 0x55 && song.lastAltVolume == 0x55,
            "$F4 VolumeAlt is recorded typed with its raw operand (0x55) and as the last value");
      Check(track.echoFeedback.size() == 1 && track.echoFeedback[0].value == 0x20 &&
                track.lastEchoFeedback == 0x20 && song.lastEchoFeedback == 0x20,
            "$F7 EchoFeedback is recorded (one byte, value 0x20)");
      Check(track.echoFir.size() == 1 && track.echoFir[0].value == 0x11 &&
                track.lastEchoFir == 0x11 && song.lastEchoFir == 0x11,
            "$F8 EchoFir is recorded (one byte, index 0x11)");
      Check(track.cpuSetValueSites == 1 && song.cpuSetValueSites == 1,
            "$F9 CpuControlledSetValue is counted as report-only");
      Check(track.cpuJumpSites == 1 && song.cpuJumpSites == 1,
            "$FA CpuControlledJumpV2 is counted and NOT taken (the walk stays linear)");
      Check(!track.percussion, "$FB then $FC leaves percussion mode off at the track's end");
      // THE WIDTHS, from the recorded events: a wrong width desynchronises the walk, which the three-note
      // count and the eleven-event count above already catch; this checks the table's own rows.
      const auto eventFor = [&track](std::uint8_t opcode) -> const Ff6Event* {
        for (const Ff6Event& event : track.events) {
          if (event.opcode == opcode) return &event;
        }
        return nullptr;
      };
      const Ff6Event* f4 = eventFor(0xF4);
      const Ff6Event* f7 = eventFor(0xF7);
      const Ff6Event* f8 = eventFor(0xF8);
      const Ff6Event* f9 = eventFor(0xF9);
      const Ff6Event* fa = eventFor(0xFA);
      const Ff6Event* fb = eventFor(0xFB);
      const Ff6Event* fc = eventFor(0xFC);
      const Ff6Event* fd = eventFor(0xFD);
      const Ff6Event* fe = eventFor(0xFE);
      const Ff6Event* eb = eventFor(0xEB);
      Check(f4 != nullptr && f4->operandBytes == 1 && std::string(f4->mnemonic) == "VolumeAlt" &&
                f7 != nullptr && f7->operandBytes == 1 && std::string(f7->mnemonic) == "EchoFeedback" &&
                f8 != nullptr && f8->operandBytes == 1 && std::string(f8->mnemonic) == "EchoFir" &&
                f9 != nullptr && f9->operandBytes == 1 &&
                std::string(f9->mnemonic) == "CpuControlledSetValue" &&
                fa != nullptr && fa->operandBytes == 3 &&
                std::string(fa->mnemonic) == "CpuControlledJumpV2" &&
                fb != nullptr && fb->operandBytes == 0 && fc != nullptr && fc->operandBytes == 0 &&
                fd != nullptr && fd->operandBytes == 1 && fe != nullptr && fe->operandBytes == 0 &&
                eb != nullptr && eb->operandBytes == 1 && std::string(eb->mnemonic) == "End",
            "the BSGAME widths/names are $F4 1/$F7 1/$F8 1/$F9 1/$FA 3/$FB 0/$FC 0/$FD 1/$FE 0/$EB 1");
      Check(fa != nullptr && fa->raw[0] == 0x01 && fa->raw[1] == 0x34 && fa->raw[2] == 0x12,
            "$FA's selector and destination operands are kept raw in the event");
    }

    // THE SAME BYTES AS FF6: the WIDTHS still differ per variant (which is what the rest of this block pins),
    // and since 2026-10-27 `$E8` is honoured for FF6/CT too -- VGMTrans applies it for every V4 minor version,
    // and ignoring it was the reported Boss Battle 1 delayed start (six tracks 190 ticks late against the
    // in-tree VGMTrans MIDI; docs/94 section 6J). So the second note must now take the override 20, not
    // ladder[1] = 96.
    options.variant = Ff6Variant::FinalFantasy6;
    const auto ff6 = decodeFf6RomSong(synth.image, synth.song, options, kFf6DriverBaseUnknown);
    Check(ff6.ok(), "the same synthetic image still decodes as FF6");
    if (ff6.ok()) {
      const Ff6Track& ff6Track = ff6.value.tracks[0];
      Check(ff6Track.notes.size() >= 2 && ff6Track.notes[1].duration == 20 &&
                ff6Track.notes[1].durationOverridden,
            "FF6's $E8 override applies: the second note takes the operand 20, not ladder[1] = 96");
      Check(ff6Track.end == Ff6TrackEnd::CpuJump,
            "the same bytes under FF6's widths end the walk at $FC CpuControlledJump (a different command "
            "there), which is the byte-identical FF6 behaviour this task requires");
    }
  }

  // --- the corpus -----------------------------------------------------------------------------

  namespace fs = std::filesystem;
  std::vector<fs::path> files;
  for (const auto& entry : fs::directory_iterator(dir)) {
    if (entry.path().extension() == ".spc") files.push_back(entry.path());
  }
  std::sort(files.begin(), files.end());
  std::printf("RDSNES: %zu .spc file(s) under %s\n", files.size(), dir.c_str());
  Check(files.size() == 24, "the fixture directory holds the 24 RD snapshots (found " +
                                std::to_string(files.size()) + ")");

  // THE PER-SONG CENSUS, PINNED FROM THE DECODER'S OWN RUN (the numbers this test measured on the 24
  // fixtures; every one is a fact about the BSGAME driver as this build reads it, not a VGMTrans figure --
  // VGMTrans' MIDI totals differ where it greedily replays loops, e.g. 02: 925 vs this decode's 667).
  // `ends` lists the started tracks in header order, NULL tracks skipped.
  struct SongPin {
    const char* prefix;  // ASCII prefix of the fixture's filename
    int startedTracks;
    std::size_t notes;
    std::size_t ties;
    std::size_t rests;
    int maxTicks;
    std::vector<int> tempoOperands;
    std::vector<Ff6TrackEnd> ends;
  };
  const Ff6TrackEnd kEnd = Ff6TrackEnd::End;
  const Ff6TrackEnd kLoop = Ff6TrackEnd::GotoLoop;
  const std::vector<SongPin> pins = {
      {"01 Summer Day", 7, 934, 186, 202, 8160, {72, 64, 60, 50, 40}, {kEnd, kEnd, kEnd, kEnd, kEnd, kEnd, kEnd}},
      {"02 Under the Moonlight", 8, 667, 136, 62, 9024, {60}, {kLoop, kLoop, kLoop, kLoop, kLoop, kLoop, kLoop, kLoop}},
      {"03 Strange Presentiment", 8, 85, 65, 45, 2304, {90}, {kEnd, kEnd, kEnd, kEnd, kEnd, kEnd, kEnd, kEnd}},
      {"04 Sneaking Around", 4, 49, 58, 103, 8640, {58}, {kLoop, kLoop, kLoop, kLoop}},
      {"05 Gale", 8, 1080, 100, 288, 6264, {166}, {kLoop, kLoop, kLoop, kLoop, kLoop, kLoop, kLoop, kLoop}},
      {"06 Viper Mansion", 8, 770, 90, 137, 7872, {114}, {kLoop, kLoop, kLoop, kLoop, kLoop, kLoop, kLoop, kLoop}},
      {"07 The Girl Who Stole the Stars", 8, 426, 122, 42, 4800, {62}, {kLoop, kLoop, kLoop, kLoop, kLoop, kLoop, kLoop, kLoop}},
      {"08 Far Promise", 8, 75, 143, 8, 1536, {58}, {kLoop, kLoop, kLoop, kLoop, kLoop, kLoop, kLoop, kLoop}},
      {"09 Requiem", 8, 47, 32, 26, 768, {60}, {kLoop, kLoop, kLoop, kLoop, kLoop, kLoop, kLoop, kLoop}},
      {"10 Frozen Flame", 8, 984, 291, 163, 8064, {112}, {kLoop, kLoop, kLoop, kLoop, kLoop, kLoop, kLoop, kLoop}},
      {"11 Portal to Open Grounds", 6, 419, 97, 325, 6912, {80, 82, 180, 160}, {kLoop, kLoop, kLoop, kLoop, kLoop, kLoop}},
      {"12 Facing", 8, 508, 74, 302, 5568, {70, 70, 70}, {kLoop, kLoop, kLoop, kLoop, kLoop, kLoop, kLoop, kLoop}},
      {"13 Final Confrontation", 8, 2404, 12, 138, 6912, {140}, {kLoop, kLoop, kLoop, kLoop, kLoop, kLoop, kLoop, kLoop}},
      {"14 Epilogue", 8, 350, 238, 26, 5328, {67}, {kEnd, kEnd, kEnd, kEnd, kEnd, kEnd, kEnd, kEnd}},
      {"15 Ending", 8, 2450, 282, 140, 20739, {144}, {kEnd, kEnd, kEnd, kEnd, kEnd, kEnd, kEnd, kEnd}},
      {"16 Dungeon Ambience", 7, 94, 8, 29, 1414, {130}, {kLoop, kLoop, kLoop, kLoop, kLoop, kLoop, kLoop}},
      {"17 Footsteps Ambience", 5, 26, 2, 6, 384, {130}, {kLoop, kLoop, kLoop, kLoop, kLoop}},
      {"18 Forest Ambience", 3, 6, 4, 2, 1118, {60}, {kLoop, kLoop, kLoop}},
      {"19 Industrial Ambience", 8, 39, 3, 10, 504, {130}, {kLoop, kLoop, kLoop, kLoop, kLoop, kLoop, kLoop, kLoop}},
      {"20 Poltergeist Ambience", 2, 2, 5, 0, 768, {120}, {kLoop, kLoop}},
      {"21 Ratchet Ambience", 6, 72, 8, 0, 768, {130}, {kLoop, kLoop, kLoop, kLoop, kLoop, kLoop}},
      {"22 River Ambience", 4, 5, 9, 1, 1032, {120}, {kLoop, kLoop, kLoop, kLoop}},
      {"23 Wind Ambience", 4, 4, 6, 0, 768, {120}, {kLoop, kLoop, kLoop, kLoop}},
      {"24 Huh", 1, 0, 0, 0, 0, {}, {kEnd}},
  };
  const std::map<int, std::size_t> pinnedCensus = {
      {0xC4, 4397}, {0xC5, 124}, {0xC6, 376}, {0xC7, 28}, {0xC8, 137}, {0xC9, 35}, {0xCA, 10},
      {0xCB, 4}, {0xCC, 1}, {0xCD, 38}, {0xCE, 8}, {0xCF, 1}, {0xD0, 1}, {0xD2, 10},
      {0xD4, 242}, {0xD5, 107}, {0xD6, 308}, {0xD7, 716}, {0xD8, 726}, {0xD9, 11}, {0xDA, 6},
      {0xDC, 307}, {0xDD, 90}, {0xDF, 4}, {0xE0, 148}, {0xE1, 12}, {0xE2, 374}, {0xE3, 2091},
      {0xE4, 28}, {0xE5, 23}, {0xE6, 4}, {0xE8, 363}, {0xEC, 32}, {0xF0, 32}, {0xF1, 14},
      {0xF2, 24}, {0xF4, 402}, {0xF5, 70}, {0xF6, 119}, {0xF7, 24}, {0xF8, 24}, {0xFB, 16},
      {0xFC, 3}};

  std::size_t totalNotes = 0;
  std::size_t totalStarted = 0;
  std::map<int, std::size_t> corpusCensus;
  for (std::size_t i = 0; i < files.size() && i < pins.size(); ++i) {
    const std::string name = files[i].filename().string();
    const SongPin& pin = pins[i];
    Check(name.rfind(pin.prefix, 0) == 0, std::string("fixture order: expected ") + pin.prefix +
                                               ", got " + name);
    const std::vector<std::uint8_t> bytes = readFile(files[i].string());
    Check(!bytes.empty(), name + ": readable");
    if (bytes.empty()) continue;
    const auto snapshot = SpcSnapshot::fromBytes(bytes);
    Check(snapshot.ok(), name + ": parses as a .spc snapshot");
    if (!snapshot.ok()) continue;
    const Ff6AramProbe probe = probeFf6SpcAram(snapshot.value.aram());
    Check(probe.isFf6 && probe.variant == Ff6Variant::BsGame,
          name + ": probe says BSGAME (" + probe.reason + ")");
    Check(probe.noteLadderAram == 0x203B && probe.commandLengthTableAram == 0x1864 &&
              probe.pitchTableAram == 0x1FF5 && probe.commandAddressTableAram == 0x17EC &&
              probe.tuningTableAram == 0x2300 && probe.adsrTableAram == 0x2380,
          name + ": the six BSGAME table addresses are the measured ones");
    const auto song = decodeFf6SpcSong(snapshot.value);
    Check(song.ok(), name + ": decodes (BsGame walk)");
    if (!song.ok()) {
      std::printf("  %s decode error: %s\n", name.c_str(), song.error.detail.c_str());
      continue;
    }
    const Ff6Song& model = song.value;
    totalNotes += model.noteCount;
    for (const auto& [opcode, count] : model.commandCounts) corpusCensus[opcode] += count;
    std::string termKinds;
    std::vector<Ff6TrackEnd> ends;
    for (const Ff6Track& track : model.tracks) {
      if (track.end == Ff6TrackEnd::NotStarted) continue;
      ++totalStarted;
      ends.push_back(track.end);
      termKinds += std::string(endName(track.end)) + " ";
    }
    std::printf(
        "%-34s trk=%d notes=%5zu ties=%4zu rests=%4zu ticks=%6d tempo=%zu %s\n", name.c_str(),
        static_cast<int>(ends.size()), model.noteCount, model.tieCount, model.restCount,
        static_cast<int>(model.maxTicks), model.tempoOperands.size(), termKinds.c_str());
    Check(static_cast<int>(ends.size()) == pin.startedTracks,
          name + ": started tracks (" + std::to_string(ends.size()) + " vs " +
              std::to_string(pin.startedTracks) + ")");
    Check(model.noteCount == pin.notes, name + ": note count (" + std::to_string(model.noteCount) +
                                             " vs " + std::to_string(pin.notes) + ")");
    Check(model.tieCount == pin.ties && model.restCount == pin.rests,
          name + ": tie/rest counts (" + std::to_string(model.tieCount) + "/" +
              std::to_string(model.restCount) + " vs " + std::to_string(pin.ties) + "/" +
              std::to_string(pin.rests) + ")");
    Check(model.maxTicks == pin.maxTicks, name + ": max ticks (" +
                                              std::to_string(model.maxTicks) + " vs " +
                                              std::to_string(pin.maxTicks) + ")");
    Check(model.tempoOperands == pin.tempoOperands, name + ": tempo operands");
    Check(ends == pin.ends, name + ": per-track end classes");
    Check(model.complete, name + ": every started track reached a terminator");
    // BSGAME-specific model facts: the one-byte echo commands are one pair per song (the song's echo
    // settings), $F4 sites are recorded, and the CPU-controlled/unknown commands are all absent from the
    // corpus (which is why their widths are pinned on the synthetic stream above).
    Check(model.lastEchoFeedback >= 0 || model.lastEchoFir >= 0,
          name + ": the $F7/$F8 last-value facts are recorded (" +
              std::to_string(model.lastEchoFeedback) + "/" + std::to_string(model.lastEchoFir) + ")");
    Check(model.commandCounts.find(0xF9) == model.commandCounts.end() &&
              model.commandCounts.find(0xFA) == model.commandCounts.end() &&
              model.commandCounts.find(0xFD) == model.commandCounts.end() &&
              model.commandCounts.find(0xFE) == model.commandCounts.end() &&
              model.commandCounts.find(0xEB) == model.commandCounts.end(),
          name + ": the corpus contains no $F9/$FA/$FD/$FE/$EB sites (measured zero)");
  }
  Check(totalStarted == 153, "153 started tracks over the 24-song corpus (found " +
                                 std::to_string(totalStarted) + ")");
  Check(totalNotes == 11496, "11,496 real notes over the 24-song corpus (found " +
                                 std::to_string(totalNotes) + ")");
  Check(corpusCensus == pinnedCensus, "the corpus opcode census equals the pinned one");
  // THE CENSUS IS THE DECODER'S OWN INDEPENDENT COUNT of every command site: $F4 402 (VolumeAlt), $F7/$F8
  // 24/24 (one echo-feedback/FIR ask per song), $FB 16 / $FC 3 (percussion), $E8 363 (one-shot durations),
  // $E2 374 / $E3 2091 (counted loops) and $F6 119 / $F5 70 (gosubs). It is printed as evidence.
  std::printf("CENSUS");
  for (const auto& [opcode, count] : corpusCensus) std::printf(" %02X:%zu", opcode, count);
  std::printf("\n");

  // --- no regression: FF6 and CT snapshots must never be detected as BSGAME ---------------------
  {
    const fs::path root = fs::path(dir).parent_path();
    const auto probeCorpus = [&](const char* subdir, bool expectCt) {
      const fs::path corpus = root / subdir;
      if (!fs::exists(corpus)) {
        std::printf("(no %s directory: no-regression corpus check skipped)\n", corpus.string().c_str());
        return;
      }
      std::size_t total = 0;
      std::size_t probed = 0;
      std::size_t wrongVariant = 0;
      std::size_t becameBsGame = 0;
      std::vector<std::string> unprobed;
      for (const auto& entry : fs::directory_iterator(corpus)) {
        if (entry.path().extension() != ".spc") continue;
        ++total;
        const std::vector<std::uint8_t> bytes = readFile(entry.path().string());
        if (bytes.empty()) {
          unprobed.push_back(entry.path().filename().string() + " (unreadable)");
          continue;
        }
        const auto snapshot = SpcSnapshot::fromBytes(bytes);
        if (!snapshot.ok()) {
          unprobed.push_back(entry.path().filename().string() + " (" + snapshot.error.detail + ")");
          continue;
        }
        const Ff6AramProbe probe = probeFf6SpcAram(snapshot.value.aram());
        if (!probe.isFf6) {
          unprobed.push_back(entry.path().filename().string() + " (" + probe.reason + ")");
          continue;
        }
        ++probed;
        if (probe.variant == Ff6Variant::BsGame) ++becameBsGame;
        if (expectCt ? probe.variant != Ff6Variant::ChronoTrigger
                     : probe.variant != Ff6Variant::FinalFantasy6) {
          ++wrongVariant;
        }
      }
      for (const std::string& line : unprobed) {
        std::printf("  %s not probed: %s\n", subdir, line.c_str());
      }
      std::printf("%s: %zu .spc, %zu V4 snapshots probed, %zu became BSGAME\n", subdir, total, probed,
                  becameBsGame);
      Check(becameBsGame == 0, std::string(subdir) + ": no snapshot is detected as BSGAME");
      Check(wrongVariant == 0, std::string(subdir) + ": the remaining V4 snapshots keep their own variant");
      Check(probed > 0, std::string(subdir) + ": the no-regression corpus was actually probed");
    };
    probeCorpus("FF6SNES", /*expectCt=*/false);
    probeCorpus("CTSNES", /*expectCt=*/true);
  }

  // --- the writer round trip across the whole corpus -------------------------------------------
  //
  // Each song is exported against ITS OWN snapshot (the same-game base a user gets from loading that
  // song), re-read, and compared on the properties the layout carries: the real-note count and every
  // started track's end class. The tie/rest split and the absolute event bytes are NOT required to match
  // (the FF7-shaped model is not a byte container; the conversion's named losses are documented), and
  // the alt-volume split is unrecoverable by construction -- so this gate asserts the audible structure,
  // not a byte identity.
  {
    std::size_t exported = 0;
    std::size_t failed = 0;
    std::size_t notesMismatch = 0;
    std::size_t tracksMismatch = 0;
    for (const fs::path& path : files) {
      const std::vector<std::uint8_t> bytes = readFile(path.string());
      const auto base = SpcSnapshot::fromBytes(bytes);
      if (!base.ok()) {
        ++failed;
        continue;
      }
      const auto source = decodeFf6SpcSong(base.value);
      const auto converted = decodeFf6SpcToFf7(base.value);
      if (!source.ok() || !converted.ok()) {
        ++failed;
        continue;
      }
      SpcExportOptions exportOptions;
      exportOptions.expectedVariant = Ff6Variant::BsGame;
      exportOptions.requireVariant = true;
      exportOptions.writeEchoState = true;
      const auto result = exportFf6Spc(converted.value, base.value, exportOptions);
      if (!result.ok()) {
        std::printf("  export failed for %s: %s\n", path.filename().string().c_str(),
                    result.error.detail.c_str());
        ++failed;
        continue;
      }
      const auto emitted = SpcSnapshot::fromBytes(result.value.spc);
      if (!emitted.ok()) {
        ++failed;
        continue;
      }
      const auto roundTrip = decodeFf6SpcSong(emitted.value);
      if (!roundTrip.ok()) {
        ++failed;
        continue;
      }
      if (source.value.noteCount != roundTrip.value.noteCount) {
        std::printf("  note-count mismatch for %s: %zu vs %zu\n",
                    path.filename().string().c_str(), source.value.noteCount,
                    roundTrip.value.noteCount);
        ++notesMismatch;
      }
      std::size_t endsMismatch = 0;
      for (std::size_t t = 0; t < source.value.tracks.size(); ++t) {
        const Ff6Track& a = source.value.tracks[t];
        const Ff6Track& b = roundTrip.value.tracks[t];
        if (a.end == Ff6TrackEnd::NotStarted && b.end == Ff6TrackEnd::NotStarted) continue;
        if (a.end != b.end) ++endsMismatch;
      }
      if (endsMismatch != 0) ++tracksMismatch;
      ++exported;
    }
    std::printf("writer corpus round trip: %zu/%zu exported and re-decoded, %zu failed, %zu note-count "
                "mismatch(es)\n",
                exported, files.size(), failed, notesMismatch);
    Check(failed == 0, "every RD song converts, exports and re-decodes through the BSGAME writer path");
    Check(notesMismatch == 0, "every round-tripped song preserves its real-note count");
    Check(tracksMismatch == 0, "every round-tripped song preserves its per-track end classes");
    Check(exported == files.size(), "all 24 songs round-trip through the native writer path");
  }

  // --- the writer path + the BSGAME song-region capacity ---------------------------------------
  {
    // CAPACITY, from the S-DSP directory (the RD rule; the FF6 `$FF`-fill rule is wrong for .spc rips).
    // rd-writer/Lead measured: DIR page DSP $5D -> ARAM $2200, first used sample start $3F00 in all 24,
    // so capacity = $3F00 - $2424 = 6876.
    for (const fs::path& path : files) {
      const std::vector<std::uint8_t> bytes = readFile(path.string());
      const auto snapshot = SpcSnapshot::fromBytes(bytes);
      if (!snapshot.ok()) continue;
      const Ff6AramProbe probe = probeFf6SpcAram(snapshot.value.aram());
      const std::uint16_t capacity = ff6SpcSongRegionCapacity(snapshot.value, probe);
      Check(capacity == 6876, path.filename().string() + ": BSGAME region capacity is 6876 bytes (" +
                                 std::to_string(capacity) + ")");
    }

    const std::vector<std::uint8_t> baseBytes = readFile(files[0].string());
    const auto base = SpcSnapshot::fromBytes(baseBytes);
    Check(base.ok(), "song 01 parses as the writer's base snapshot");
    if (base.ok()) {
      const Ff6AramProbe baseProbe = probeFf6SpcAram(base.value.aram());
      const auto sourceModel = decodeFf6SpcSong(base.value);
      Check(sourceModel.ok(), "song 01 decodes to the decoder model (writer source)");
      const auto converted = decodeFf6SpcToFf7(base.value);
      Check(converted.ok(), "song 01 converts to the FF7-shaped model (writer input): " +
                                (converted.ok() ? std::string("ok") : converted.error.detail));
      if (converted.ok()) {
        SpcExportOptions exportOptions;
        exportOptions.expectedVariant = Ff6Variant::BsGame;
        exportOptions.requireVariant = true;
        exportOptions.writeEchoState = true;
        const auto exported = exportFf6Spc(converted.value, base.value, exportOptions);
        Check(exported.ok(), "song 01 exports through exportFf6Spc as BSGAME: " +
                                 (exported.ok() ? std::string("ok") : exported.error.detail));
        if (exported.ok()) {
          const auto emitted = SpcSnapshot::fromBytes(exported.value.spc);
          Check(emitted.ok(), "the exported .spc parses");
          if (emitted.ok()) {
            const Ff6AramProbe emittedProbe = probeFf6SpcAram(emitted.value.aram());
            Check(emittedProbe.isFf6 && emittedProbe.variant == Ff6Variant::BsGame,
                  "the exported .spc still probes as BSGAME (" + emittedProbe.reason + ")");
            const auto roundTrip = decodeFf6SpcSong(emitted.value);
            Check(roundTrip.ok(), "the exported .spc decodes with the BSGAME walk");
            if (roundTrip.ok() && sourceModel.ok()) {
              const Ff6Song& a = sourceModel.value;
              const Ff6Song& b = roundTrip.value;
              std::printf(
                  "writer round-trip: base notes=%zu ties=%zu rests=%zu ticks=%d -> exported notes=%zu "
                  "ties=%zu rests=%zu ticks=%d, span used %d of %d\n",
                  a.noteCount, a.tieCount, a.restCount, static_cast<int>(a.maxTicks), b.noteCount,
                  b.tieCount, b.restCount, static_cast<int>(b.maxTicks),
                  exported.value.regionBytesUsed, exported.value.regionBytesAvailable);
              // THE ROUND TRIP IS EXACT UNDER THE CANONICAL-MODEL CONTRACT (rd-ff7's OPTION A): a BSGAME
              // `$E8`-overridden note stays ONE model event whose deltaTime is the exact source tick count;
              // the FF7 target's exactness is carried by a model `0xA2 NextNoteLength <ticks>` control cue
              // (which this writer DROPS with a named tally), so the writer's `$E8 <ticks>` write-back is
              // the exact inverse and re-decodes to the same ticks. Therefore everything is pinned exactly
              // here: real-note counts, total ticks, per-track end ticks and end classes. The only allowed
              // class change is the converter's named "a tie with no preceding sounding note became a rest"
              // (`Ff6ConvertCensus::tieWithNoPrecedingNote`), which is why the held-span TOTAL (ties+rests)
              // is the pinned quantity rather than the tie/rest split.
              const auto realNotes = [](const Ff6Track& track) -> std::size_t {
                return static_cast<std::size_t>(std::count_if(
                    track.notes.begin(), track.notes.end(),
                    [](const Ff6Note& note) { return note.cls == Ff6NoteClass::Note; }));
              };
              const auto heldSpans = [](const Ff6Track& track) -> std::size_t {
                return static_cast<std::size_t>(std::count_if(
                    track.notes.begin(), track.notes.end(), [](const Ff6Note& note) {
                      return note.cls != Ff6NoteClass::Note;
                    }));
              };
              std::size_t overriddenNotes = 0;
              for (const Ff6Track& track : a.tracks) {
                for (const Ff6Note& note : track.notes) {
                  if (note.durationOverridden) ++overriddenNotes;
                }
              }
              std::printf("  $E8-overridden notes=%zu (each must round-trip through $E8 exactly)\n",
                          overriddenNotes);
              std::size_t trackRealNoteMismatches = 0;
              std::size_t trackEndMismatches = 0;
              std::size_t trackTickMismatches = 0;
              std::size_t noteFieldMismatches = 0;
              for (std::size_t t = 0; t < a.tracks.size() && t < b.tracks.size(); ++t) {
                const Ff6Track& ta = a.tracks[t];
                const Ff6Track& tb = b.tracks[t];
                if (ta.end == Ff6TrackEnd::NotStarted && tb.end == Ff6TrackEnd::NotStarted) continue;
                std::printf("  trk%zu base: notes=%zu held=%zu ev=%zu tick=%d %s | rt: notes=%zu held=%zu "
                            "ev=%zu tick=%d %s\n",
                            t, realNotes(ta), heldSpans(ta), ta.events.size(),
                            static_cast<int>(ta.endTick), endName(ta.end), realNotes(tb),
                            heldSpans(tb), tb.events.size(), static_cast<int>(tb.endTick),
                            endName(tb.end));
                if (realNotes(ta) != realNotes(tb)) ++trackRealNoteMismatches;
                if (ta.end != tb.end) ++trackEndMismatches;
                if (ta.endTick != tb.endTick) {
                  ++trackTickMismatches;
                  std::printf("    endTick mismatch trk%zu: %d vs %d\n", t,
                              static_cast<int>(ta.endTick), static_cast<int>(tb.endTick));
                }
                for (std::size_t k = 0; k < ta.notes.size() && k < tb.notes.size(); ++k) {
                  const Ff6Note& na = ta.notes[k];
                  const Ff6Note& nb = tb.notes[k];
                  if (na.cls != nb.cls) continue;  // the one allowed respelling (unsounding tie -> rest)
                  if (na.tick != nb.tick || na.duration != nb.duration ||
                      (na.cls == Ff6NoteClass::Note && na.key != nb.key)) {
                    ++noteFieldMismatches;
                    std::printf("    first diff trk%zu note#%zu: base(tick=%d key=%d dur=%d cls=%d) "
                                "rt(tick=%d key=%d dur=%d cls=%d)\n",
                                t, k, na.tick, na.key, na.duration, static_cast<int>(na.cls), nb.tick,
                                nb.key, nb.duration, static_cast<int>(nb.cls));
                    break;
                  }
                }
              }
              Check(a.noteCount == b.noteCount,
                    "the round trip preserves the song's real-note count EXACTLY (" +
                        std::to_string(a.noteCount) + " vs " + std::to_string(b.noteCount) + ")");
              Check(trackRealNoteMismatches == 0 && noteFieldMismatches == 0,
                    "every track's real notes and every note's tick/duration/key are EXACT "
                    "(track mismatches: " +
                        std::to_string(trackRealNoteMismatches) + ", note-field mismatches: " +
                        std::to_string(noteFieldMismatches) + ")");
              Check(trackEndMismatches == 0,
                    "the round trip preserves every track's end class (mismatching tracks: " +
                        std::to_string(trackEndMismatches) + ")");
              Check(trackTickMismatches == 0,
                    "the round trip preserves every track's end tick EXACTLY (mismatching tracks: " +
                        std::to_string(trackTickMismatches) + ")");
              Check(a.tieCount + a.restCount == b.tieCount + b.restCount,
                    "the round trip preserves the total held-span count (" +
                        std::to_string(a.tieCount + a.restCount) + " vs " +
                        std::to_string(b.tieCount + b.restCount) +
                        "); only the tie/rest SPLIT may change (unsounding-tie rule)");
              Check(a.maxTicks == b.maxTicks,
                    "the round trip preserves the song's total ticks EXACTLY (" +
                        std::to_string(a.maxTicks) + " vs " + std::to_string(b.maxTicks) +
                        "): the $E8 write-back is what makes a non-ladder duration survive");
            }
          }
        }
      }
    }
  }

  runHubRouteCensus(files);

  std::printf("\nrd_snes stage 1: %d check(s), %d failure(s)\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}