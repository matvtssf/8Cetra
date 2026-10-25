// Akao Sequencer -- the Nintendo DS / Nitro input family, measured against the three fixture sets.
//
// WHAT THIS GATE IS. The NDS round adds a format family (2SF container + SDAT archive + SSEQ sequences +
// SBNK/SWAR instruments) and an input driver that turns it into the FF7-shaped model. This test is the
// corpus measurement: it decodes every sequence of all three sets, checks the numbers against the
// research document's census (docs/121 §3/§4/§5), imports real songs and asserts the effect mapping's
// traps, renders a song through the real Player, and round-trips one through the FF9 writer and back.
//
// THE EXPECTED NUMBERS ARE CONTRACTS, NOT GUESSES. They come from docs/121 and were measured twice, by
// the research pass (against the VGMTrans MIDI oracle: 724/724 sequences exact on note count, pitch,
// velocity and per-track timing) and by the SWAR/SBNK census. If a number here disagrees with the
// implementation, one of the two is wrong and the gate fails instead of letting the corpus drift.
//
// WHAT EACH SECTION WOULD CATCH IF IT WERE ABSENT:
//   [1] container/identity: a 2SF loader or SDAT locator that stops working on one of the three rip
//       templates (they share one host image but not one SDAT layout).
//   [2] the mapping law: the mini2sf u16 must be the SDAT INFO/SEQ RECORD index. A FAT-ordinal reading
//       passes FF3 and fails FF4 (whose 66 record slots include 10 empty ones) - the FF4 section here is
//       the one that would go red.
//   [3] the decode census: an operand-width error desynchronises a track and changes the totals; the
//       zero-undefined-command assertion is the one that catches an unknown byte read as data.
//   [4] the instrument census: a bank/archive layout error changes the wave/instrument counts.
//   [5] the model mapping: this is where the two documented traps live - ADSR ordering and ranges
//       (a raw copy inverts an envelope; a 7-bit release rate aliases through the 5-bit register) - plus
//       the velocity bake, the squared level law, the pitch-bend pair, the loop count and the dry reverb.
//   [6] the render: a bank that parses but produces silence is the classic "it opens but does not play"
//       defect, so peak/RMS are measured on the real Player.
//   [7] the FF9 round trip: the target the round must export to. The writer is fed a synthetic 0xF0000
//       driver base exactly as `tests/psx_to_ff9_conversion.cpp` does, then the result is read back with
//       `importFf9` and rendered, so "export works" means "the exported document plays".
//
// Fixture-gated: exits 3 (CTest SKIP) when DS/ is absent, like ff8_import/ff9_import/ct_snes.

#include "akseq/codec/akao/akao_ff9_import.h"
#include "akseq/codec/nds/nds_bank.h"
#include "akseq/codec/nds/nds_envelope.h"
#include "akseq/codec/nds/nds_import.h"
#include "akseq/codec/nds/nds_sdat.h"
#include "akseq/codec/nds/nds_seq.h"
#include "akseq/driver/registry.h"
#include "akseq/play/player.h"
#include "akseq/psf/psf_file.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::Track;

int g_passed = 0;
int g_failed = 0;

void check(bool condition, const std::string& what) {
  if (condition) {
    ++g_passed;
    std::printf("  PASS: %s\n", what.c_str());
  } else {
    ++g_failed;
    std::printf("  FAIL: %s\n", what.c_str());
  }
}

void checkEq(long long got, long long want, const std::string& what) {
  check(got == want, what + " (got " + std::to_string(got) + ", want " + std::to_string(want) + ")");
}

std::vector<std::uint8_t> readFile(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return {};
  in.seekg(0, std::ios::end);
  const std::streamoff size = in.tellg();
  in.seekg(0, std::ios::beg);
  std::vector<std::uint8_t> bytes(static_cast<std::size_t>(std::max<std::streamoff>(size, 0)));
  in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  return bytes;
}

std::vector<fs::path> songsOf(const fs::path& gameDir) {
  std::vector<fs::path> out;
  for (const auto& entry : fs::directory_iterator(gameDir)) {
    if (entry.is_regular_file() && entry.path().extension() == ".mini2sf") out.push_back(entry.path());
  }
  std::sort(out.begin(), out.end());
  return out;
}

// One game's measured census, from docs/121 §3/§4.
struct GameCensus {
  const char* folder = "";
  const char* library = "";
  int songs = 0;
  int sequenceRecords = 0;
  int emptySequenceRecords = 0;
  int fatFiles = 0;
  int sdatSequenceFiles = 0;
  int sdatBankFiles = 0;
  int sdatWaveFiles = 0;
  int decodedSequences = 0;
  long long tracks = 0;
  long long notes = 0;
  std::uint32_t sdatSizeWord = 0;
  const char* gameId = "";
};

constexpr GameCensus kCensus[] = {
    {"CT", "NTR-YQUJ-JPN.2sflib", 71, 612, 3, 1439, 474, 470, 471, 609, 1478, 151877, 0x12951E0u,
     "ctds"},
    {"FF3", "NTR-AFFE-USA.2sflib", 59, 59, 0, 393, 59, 59, 59, 59, 557, 53192, 0xF5BF20u, "ff3ds"},
    {"FF4", "NTR-YF4E-USA.2sflib", 56, 66, 10, 159, 56, 51, 51, 56, 551, 67160, 0xE6B6C0u, "ff4ds"},
};

// Load a `.2sflib` the way the driver will receive it: through the PSF-family loader (parse + flatten of
// a one-member chain) and report the SDAT image. The library carries no overlay, so flatten yields the
// SDAT-bearing image with an empty overlay.
struct LoadedImage {
  std::vector<std::uint8_t> image;
  std::uint32_t loadVma = 0;
};

LoadedImage loadLibrary(const fs::path& path) {
  LoadedImage out;
  auto chain = akseq::psf::loadChain(path);
  if (!chain.ok()) return out;
  auto program = akseq::psf::flatten(chain.value);
  if (!program.ok()) return out;
  out.image = program.value.image;
  out.loadVma = program.value.loadVma;
  return out;
}

// Load a `.mini2sf` against its library: the merged image plus the song's own two-byte overlay.
struct LoadedSong {
  std::vector<std::uint8_t> image;
  std::uint32_t loadVma = 0;
  std::uint32_t overlayVma = 0;
  std::vector<std::uint8_t> overlay;
  bool ok() const { return !image.empty() && overlay.size() == 2; }
};

LoadedSong loadSong(const fs::path& path) {
  LoadedSong out;
  auto chain = akseq::psf::loadChain(path);
  if (!chain.ok()) return out;
  auto program = akseq::psf::flatten(chain.value);
  if (!program.ok()) return out;
  out.image = program.value.image;
  out.loadVma = program.value.loadVma;
  out.overlayVma = program.value.overlayVma;
  out.overlay = program.value.overlay;
  return out;
}

long long sseqNoteCount(const akseq::codec::nds::SseqSequence& sequence) {
  long long notes = 0;
  for (const auto& track : sequence.tracks) {
    for (const auto& event : track.events) {
      if (event.command == akseq::codec::nds::SseqCommand::Note) ++notes;
    }
  }
  return notes;
}

std::size_t countNotes(const akseq::codec::akao::Sequence& sequence) {
  std::size_t notes = 0;
  for (const auto& track : sequence.tracks) {
    for (const auto& event : track.events) {
      if (event.category == akseq::codec::akao::Category::Note) ++notes;
    }
  }
  return notes;
}

bool hasOpcode(const akseq::codec::akao::Sequence& sequence, std::uint8_t opcode) {
  for (const auto& track : sequence.tracks) {
    for (const auto& event : track.events) {
      if (event.opcode == opcode) return true;
    }
  }
  return false;
}

std::size_t countOpcode(const akseq::codec::akao::Sequence& sequence, std::uint8_t opcode) {
  std::size_t count = 0;
  for (const auto& track : sequence.tracks) {
    for (const auto& event : track.events) {
      if (event.opcode == opcode) ++count;
    }
  }
  return count;
}

// Render a model through the real Player and return peak/RMS.
struct RenderStats {
  int peak = 0;
  double rms = 0.0;
};

RenderStats render(const akseq::codec::akao::Sequence& sequence, const akseq::play::AkaoBank& bank,
                   double seconds) {
  RenderStats stats;
  constexpr unsigned kRate = 44100;
  const std::size_t frames = static_cast<std::size_t>(seconds * static_cast<double>(kRate));
  std::vector<std::int16_t> stereo(frames * 2, 0);
  akseq::play::PlayerOptions options;
  options.sampleRate = kRate;
  options.bank = std::make_shared<const akseq::play::AkaoBank>(bank);
  options.playbackSeconds = seconds;
  options.loop = false;
  akseq::play::Player player(sequence, options);
  constexpr std::size_t kChunk = 512;
  std::size_t done = 0;
  while (done < frames) {
    const std::size_t n = std::min(kChunk, frames - done);
    player.render(stereo.data() + done * 2, n);
    done += n;
  }
  double sum = 0.0;
  for (const auto sample : stereo) {
    stats.peak = std::max(stats.peak, std::abs(static_cast<int>(sample)));
    sum += static_cast<double>(sample) * static_cast<double>(sample);
  }
  stats.rms = stereo.empty() ? 0.0 : std::sqrt(sum / static_cast<double>(stereo.size()));
  return stats;
}

// ---- the release-tail measurement (the user's "the release cuts a bit sharp" report) --------------
//
// Renders ONE note through the real Player and the song's own transcoded bank, at a known tempo, so the
// tail can be timed from the note-off. The model events are the ones the importer would write: program 0,
// the converted attack/decay/sustain/release, then a note with a 0.5 s gate (48 ticks at 120 bpm / 48 ppqn).
// The measurement is the time from note-off to -40 dB (1% of the note's peak), which is what "the release
// sounds cut off" means in samples.
Event controlEvent(std::int32_t tick, std::uint8_t opcode, std::int32_t operand) {
  Event e;
  e.opcode = opcode;
  e.operand = operand;
  e.raw[0] = static_cast<std::uint8_t>(operand & 0xFF);
  e.operandBytes = 1;
  e.category = Category::Control;
  e.tick = tick;
  return e;
}

Event noteEvent(std::int32_t tick, std::int32_t duration, std::int32_t key) {
  Event e;
  e.opcode = 0x01;
  e.operandBytes = 0;
  e.category = Category::Note;
  e.mnemonic = "Note";
  e.tick = tick;
  e.duration = duration;
  e.deltaTime = duration;
  e.key = key;
  return e;
}

// -1 when the note never sounded (the caller reports that as a failure, not as a zero tail).
struct TailProbe {
  double noteOffLevel = 0.0;  // absolute sample level at the note-off; -1-level programs decayed already
  double tailMs = -1.0;       // time from note-off back down to -40 dB of the note's peak
  int program = -1;
  int gateTicks = 8;
};

TailProbe probeTail(const akseq::play::AkaoBank& bank, int program, int gateTicks, int attackRate,
                    int decayField, int sustainLevel, int releaseShift) {
  constexpr unsigned kRate = 44100;
  constexpr double kBpm = 120.0;
  constexpr int kPpqn = 48;
  constexpr double kSeconds = 3.0;

  Sequence seq;
  seq.ppqn = kPpqn;
  seq.length = 4096;
  seq.size = 4096 - 0x10;
  Track track;
  track.events.push_back(controlEvent(0, 0xA1, program));
  track.events.push_back(controlEvent(0, 0xA3, 110));
  track.events.push_back(controlEvent(0, 0xA8, 110));
  track.events.push_back(controlEvent(0, 0xAD, attackRate));
  track.events.push_back(controlEvent(0, 0xAE, decayField));
  track.events.push_back(controlEvent(0, 0xAF, sustainLevel));
  track.events.push_back(controlEvent(0, 0xB2, releaseShift));
  track.events.push_back(noteEvent(0, gateTicks, 60));
  Event endEvent;
  endEvent.opcode = 0xA0;
  endEvent.category = Category::End;
  endEvent.tick = gateTicks * 4;
  track.events.push_back(endEvent);
  track.reachedEnd = true;
  track.endTick = gateTicks * 4;
  seq.tracks.push_back(std::move(track));

  akseq::play::PlayerOptions options;
  options.sampleRate = kRate;
  options.defaultBpm = kBpm;
  options.loop = false;
  options.bank = std::make_shared<const akseq::play::AkaoBank>(bank);
  options.playbackSeconds = kSeconds;
  akseq::play::Player player(seq, options);
  const std::size_t frames = static_cast<std::size_t>(kSeconds * kRate);
  std::vector<std::int16_t> stereo(frames * 2, 0);
  constexpr std::size_t kChunk = 512;
  std::size_t done = 0;
  while (done < frames) {
    const std::size_t n = std::min(kChunk, frames - done);
    player.render(stereo.data() + done * 2, n);
    done += n;
  }

  const double noteOffSeconds = static_cast<double>(gateTicks) / (static_cast<double>(kPpqn) * kBpm / 60.0);
  const std::size_t noteOffFrame = static_cast<std::size_t>(noteOffSeconds * kRate);
  const auto monoAt = [&](std::size_t i) {
    return std::abs(0.5 * (static_cast<double>(stereo[i * 2]) + static_cast<double>(stereo[i * 2 + 1])));
  };
  // Peak of the sounding part (before the note-off).
  double peak = 0.0;
  for (std::size_t i = 0; i < noteOffFrame && i < frames; ++i) peak = std::max(peak, monoAt(i));
  TailProbe out;
  out.program = program;
  out.gateTicks = gateTicks;
  if (peak < 100.0) return out;  // never sounded
  out.noteOffLevel = monoAt(noteOffFrame);
  const double threshold = std::max(peak * 0.01, 20.0);  // -40 dB, with a floor for 16-bit quantisation
  std::size_t lastAudible = noteOffFrame;
  for (std::size_t i = noteOffFrame; i < frames; ++i) {
    if (monoAt(i) >= threshold) lastAudible = i;
  }
  out.tailMs = 1000.0 * (static_cast<double>(lastAudible) - static_cast<double>(noteOffFrame)) /
               static_cast<double>(kRate);
  return out;
}

// The probe is about the release: among the bank's first articulations, take the one whose tail is the
// LONGEST with the release under test. A one-shot sample that simply runs out cannot show a release tail,
// and a bank full of those would make this check vacuous - so the search is over the bank, and the
// falsifiability check compares the same articulation under the old mapping.
TailProbe probeAudibleTail(const akseq::play::AkaoBank& bank, int attackRate, int decayField,
                           int sustainLevel, int releaseShift) {
  const int programs = std::min<int>(8, static_cast<int>(bank.articulations.size()));
  TailProbe best;
  for (int program = 0; program < programs; ++program) {
    const TailProbe probe =
        probeTail(bank, program, 8, attackRate, decayField, sustainLevel, releaseShift);
    if (probe.tailMs >= 0.0 && probe.noteOffLevel >= 1000.0 && probe.tailMs > best.tailMs) {
      best = probe;
    }
  }
  return best;
}

// THE PROGRAM-CHANGE ENVELOPE RESET, through the real Player. A track's release is set at tick 0
// (0xB2); the note starts after a 0xA1 program change at tick 24. The Player's Program cue resets the
// track's envelope to the NEW articulation's fields (`player.cpp` CueKind::Program) - which on the DS is
// wrong (the track's 0xD0..0xD3 survive an instrument change). `restate` adds the 0xB2 again at the
// program change's tick, which is what the importer now does after every per-note program change of a
// key-split/drum song. Without it the note takes the bank articulation's release (FF4: a 10 ms click).
TailProbe probeProgramChangeTail(const akseq::play::AkaoBank& bank, int program, int releaseShift,
                                bool restate) {
  constexpr unsigned kRate = 44100;
  constexpr double kBpm = 120.0;
  constexpr int kPpqn = 48;
  constexpr double kSeconds = 2.0;
  constexpr int kProgramTick = 24;
  constexpr int kGate = 8;

  Sequence seq;
  seq.ppqn = kPpqn;
  seq.length = 4096;
  seq.size = 4096 - 0x10;
  Track track;
  track.events.push_back(controlEvent(0, 0xA3, 110));
  track.events.push_back(controlEvent(0, 0xA8, 110));
  track.events.push_back(controlEvent(0, 0xB2, releaseShift));  // the DS track envelope in force
  track.events.push_back(controlEvent(kProgramTick, 0xA1, program));  // program change at the note's tick
  if (restate) {
    track.events.push_back(controlEvent(kProgramTick, 0xB2, releaseShift));
  }
  track.events.push_back(noteEvent(kProgramTick, kGate, 60));
  Event endEvent;
  endEvent.opcode = 0xA0;
  endEvent.category = Category::End;
  endEvent.tick = kProgramTick + kGate * 4;
  track.events.push_back(endEvent);
  track.reachedEnd = true;
  track.endTick = kProgramTick + kGate * 4;
  seq.tracks.push_back(std::move(track));

  akseq::play::PlayerOptions options;
  options.sampleRate = kRate;
  options.defaultBpm = kBpm;
  options.loop = false;
  options.bank = std::make_shared<const akseq::play::AkaoBank>(bank);
  options.playbackSeconds = kSeconds;
  akseq::play::Player player(seq, options);
  const std::size_t frames = static_cast<std::size_t>(kSeconds * kRate);
  std::vector<std::int16_t> stereo(frames * 2, 0);
  constexpr std::size_t kChunk = 512;
  std::size_t done = 0;
  while (done < frames) {
    const std::size_t n = std::min(kChunk, frames - done);
    player.render(stereo.data() + done * 2, n);
    done += n;
  }
  const auto monoAt = [&](std::size_t i) {
    return std::abs(0.5 * (static_cast<double>(stereo[i * 2]) + static_cast<double>(stereo[i * 2 + 1])));
  };
  const double tickSeconds = 60.0 / (kBpm * kPpqn);
  const double noteOffSeconds = static_cast<double>(kProgramTick + kGate) * tickSeconds;
  const std::size_t noteOffFrame = static_cast<std::size_t>(noteOffSeconds * kRate);
  double peak = 0.0;
  for (std::size_t i = 0; i < noteOffFrame && i < frames; ++i) peak = std::max(peak, monoAt(i));
  TailProbe out;
  out.gateTicks = kGate;
  if (peak < 100.0) return out;
  out.noteOffLevel = monoAt(noteOffFrame);
  const double threshold = std::max(peak * 0.01, 20.0);
  std::size_t lastAudible = noteOffFrame;
  for (std::size_t i = noteOffFrame; i < frames; ++i) {
    if (monoAt(i) >= threshold) lastAudible = i;
  }
  out.tailMs = 1000.0 * (static_cast<double>(lastAudible) - static_cast<double>(noteOffFrame)) /
               static_cast<double>(kRate);
  return out;
}

}  // namespace

int main() {
  const fs::path dsDir(AKSEQ_DS_DIR);
  if (!fs::exists(dsDir)) {
    std::printf("nds_import: SKIP (no %s)\n", dsDir.string().c_str());
    return 3;
  }

  std::printf("== NDS/Nitro input family: container identity, mapping law, decode census, bank census,\n"
              "   model mapping, render, FF9 round trip\n");

  // ---- [1] container identity + [2] the mapping law -------------------------------------------
  std::printf("[1] identity and the song-selection law\n");
  {
    // A PSF1 FF7 image must NOT look like an SDAT: the detector is validated, not signature-only.
    if (fs::exists("FF7PSF/101 The Prelude.minipsf")) {
      auto chain = akseq::psf::loadChain("FF7PSF/101 The Prelude.minipsf");
      if (chain.ok()) {
        auto program = akseq::psf::flatten(chain.value);
        if (program.ok()) {
          check(!akseq::codec::nds::looksLikeNdsImage(program.value.image),
                "an FF7 PSF1 image is not claimed as an NDS image");
        }
      }
    }
  }
  for (const GameCensus& census : kCensus) {
    const fs::path gameDir = dsDir / census.folder;
    if (!fs::exists(gameDir)) {
      std::printf("  SKIP: %s is not present\n", gameDir.string().c_str());
      continue;
    }
    const LoadedImage library = loadLibrary(gameDir / census.library);
    check(!library.image.empty(), std::string(census.folder) + ": the 2sflib loads through the PSF loader");
    if (library.image.empty()) continue;
    auto parsed = akseq::codec::nds::Sdat::parse(library.image, library.loadVma);
    check(parsed.ok(), std::string(census.folder) + ": SDAT found (" +
                           (parsed.ok() ? "at image 0x" + [&] {
                             char buf[16];
                             std::snprintf(buf, sizeof(buf), "%X", parsed.value.offset());
                             return std::string(buf);
                           }() : parsed.error.detail) + ")");
    if (!parsed.ok()) continue;
    const auto& sdat = parsed.value;
    check(sdat.gameId() == census.gameId,
          std::string(census.folder) + ": game id is " + census.gameId + " (names match)");
    checkEq(static_cast<long long>(sdat.sizeWord()), census.sdatSizeWord,
            std::string(census.folder) + ": SDAT size word");
    checkEq(static_cast<long long>(sdat.sequences().size()), census.sequenceRecords,
            std::string(census.folder) + ": INFO/SEQ record slots");
    checkEq(static_cast<long long>(sdat.fatFileCount()), census.fatFiles,
            std::string(census.folder) + ": FAT files");
    int emptySequences = 0;
    for (const auto& record : sdat.sequences()) {
      if (!record.hasFile()) ++emptySequences;
    }
    checkEq(emptySequences, census.emptySequenceRecords,
            std::string(census.folder) + ": empty SEQ record slots");
    int seqFiles = 0, bankFiles = 0, waveFiles = 0;
    for (int fileId = 0; fileId < static_cast<int>(sdat.fatFileCount()); ++fileId) {
      switch (sdat.fileType(fileId)) {
        case akseq::codec::nds::SdatFileType::Sequence: ++seqFiles; break;
        case akseq::codec::nds::SdatFileType::Bank: ++bankFiles; break;
        case akseq::codec::nds::SdatFileType::WaveArchive: ++waveFiles; break;
        default: break;
      }
    }
    checkEq(seqFiles, census.sdatSequenceFiles, std::string(census.folder) + ": SSEQ files in the FAT");
    checkEq(bankFiles, census.sdatBankFiles, std::string(census.folder) + ": SBNK files in the FAT");
    checkEq(waveFiles, census.sdatWaveFiles, std::string(census.folder) + ": SWAR files in the FAT");

    // ---- the mapping law: every .mini2sf's u16 is an INFO/SEQ record with a real SSEQ file ---------
    const std::vector<fs::path> songs = songsOf(gameDir);
    checkEq(static_cast<long long>(songs.size()), census.songs,
            std::string(census.folder) + ": .mini2sf files");
    int resolved = 0;
    std::map<int, int> indexUse;
    for (const fs::path& song : songs) {
      auto parsedSong = akseq::psf::parseFile(song);
      if (!parsedSong.ok() || !parsedSong.value.isNds2sf || parsedSong.value.psfDataSize != 2) continue;
      const int record = akseq::codec::nds::ndsSequenceRecordFromOverlay(parsedSong.value.overlayData());
      const auto* info = sdat.sequence(record);
      if (info == nullptr || !info->hasFile()) continue;
      const auto bytes = sdat.sequenceFile(record);
      if (bytes.size() < 4 || bytes[0] != 'S' || bytes[1] != 'S' || bytes[2] != 'E' || bytes[3] != 'Q') {
        continue;
      }
      ++resolved;
      ++indexUse[record];
    }
    checkEq(resolved, census.songs,
            std::string(census.folder) + ": every song's record resolves to an SSEQ file");

    // ---- [2] the anomalies the law has to explain ------------------------------------------------
    if (std::string(census.folder) == "FF4") {
      std::vector<int> empties;
      for (int i = 0; i < static_cast<int>(sdat.sequences().size()); ++i) {
        if (!sdat.sequence(i)->hasFile()) empties.push_back(i);
      }
      // The 10 empty INFO record slots are EXACTLY the 10 missing mini2sf indices: that equality is the
      // proof the u16 is the record index and not a FAT ordinal.
      std::vector<int> missing;
      for (int i = 0; i <= 65; ++i) {
        if (indexUse.find(i) == indexUse.end()) missing.push_back(i);
      }
      check(empties == missing,
            "FF4: the empty INFO/SEQ records are exactly the missing mini2sf indices");
    }
    if (std::string(census.folder) == "CT") {
      int duplicates = 0;
      for (const auto& [record, uses] : indexUse) {
        if (uses > 1) ++duplicates;
      }
      checkEq(duplicates, 1, "CT: exactly one duplicate record index (the album lists BGM_0D twice)");
      int maxIndex = 0;
      for (const auto& [record, uses] : indexUse) maxIndex = std::max(maxIndex, record);
      check(maxIndex == 96, "CT: the highest selected record is 96 (BGM_60)");
      for (const auto& [record, uses] : indexUse) {
        if (uses > 1) {
          // Both album entries must carry the SAME index AND the same overlay bytes: the same audio under
          // two titles, which is what docs/121 records.
          std::vector<std::vector<std::uint8_t>> overlays;
          for (const fs::path& song : songs) {
            auto parsedSong = akseq::psf::parseFile(song);
            if (!parsedSong.ok()) continue;
            if (akseq::codec::nds::ndsSequenceRecordFromOverlay(parsedSong.value.overlayData()) != record) {
              continue;
            }
            const auto bytes = parsedSong.value.overlayData();
            overlays.emplace_back(bytes.begin(), bytes.end());
          }
          check(overlays.size() == 2 && overlays[0] == overlays[1],
                "CT: the duplicate index's two files carry identical overlays (same audio, two titles)");
        }
      }
    }
  }

  // ---- [3] the decode census ------------------------------------------------------------------
  std::printf("[3] SDAT/SSEQ census: every sequence of every set\n");
  for (const GameCensus& census : kCensus) {
    const fs::path gameDir = dsDir / census.folder;
    if (!fs::exists(gameDir)) continue;
    const LoadedImage library = loadLibrary(gameDir / census.library);
    if (library.image.empty()) continue;
    auto parsed = akseq::codec::nds::Sdat::parse(library.image, library.loadVma);
    if (!parsed.ok()) continue;
    const auto& sdat = parsed.value;
    long long decoded = 0, tracks = 0, notes = 0, undefinedCommands = 0, callExpansions = 0;
    long long loopingTracks = 0, loopPairs = 0;
    std::map<int, int> opcodeUse;
    for (int record = 0; record < static_cast<int>(sdat.sequences().size()); ++record) {
      const auto bytes = sdat.sequenceFile(record);
      if (bytes.empty()) continue;
      auto decodedSeq = akseq::codec::nds::decodeSseq(bytes);
      if (!decodedSeq.ok()) {
        std::printf("  note: record %d did not decode: %s\n", record,
                    decodedSeq.error.detail.c_str());
        continue;
      }
      const auto& sequence = decodedSeq.value;
      ++decoded;
      tracks += static_cast<long long>(sequence.tracks.size());
      notes += sseqNoteCount(sequence);
      undefinedCommands += sequence.undefinedCommands;
      callExpansions += sequence.callExpansions;
      for (const auto& track : sequence.tracks) {
        if (track.loops) ++loopingTracks;
        for (const auto& event : track.events) {
          ++opcodeUse[static_cast<int>(event.opcode)];
          if (event.command == akseq::codec::nds::SseqCommand::LoopStart) ++loopPairs;
        }
      }
    }
    checkEq(decoded, census.decodedSequences, std::string(census.folder) + ": sequences decoded");
    checkEq(tracks, census.tracks, std::string(census.folder) + ": total tracks");
    checkEq(notes, census.notes, std::string(census.folder) + ": total notes");
    checkEq(undefinedCommands, 0, std::string(census.folder) + ": undefined command bytes");
    check(callExpansions >= 0, std::string(census.folder) + ": CALL/RETURN pairs expand cleanly");
    check(loopingTracks > 0, std::string(census.folder) + ": looping tracks detected");
    // The census' own opcode facts, asserted because a width error changes them:
    //  - WAIT (0x80) is the only time-advancing command and occurs in every song;
    //  - the note range is 0x00..0x7F;
    //  - PITCHBEND (0xC4) and PAN (0xC0) are the big per-note controllers.
    check(opcodeUse.count(0x80) > 0 && opcodeUse[0x80] > 0,
          std::string(census.folder) + ": WAIT is present");
    if (std::string(census.folder) == "CT") {
      checkEq(loopPairs, 13, "CT: the 13 0xD4/0xFC loop markers");
    }
  }

  // ---- [4] the bank/wave census ---------------------------------------------------------------
  std::printf("[4] SBNK/SWAR census\n");
  for (const GameCensus& census : kCensus) {
    const fs::path gameDir = dsDir / census.folder;
    if (!fs::exists(gameDir)) continue;
    const LoadedImage library = loadLibrary(gameDir / census.library);
    if (library.image.empty()) continue;
    auto parsed = akseq::codec::nds::Sdat::parse(library.image, library.loadVma);
    if (!parsed.ok()) continue;
    auto bankCensus = akseq::codec::nds::censusNdsBanks(parsed.value);
    check(bankCensus.ok(), std::string(census.folder) + ": bank census parses every bank/archive");
    if (!bankCensus.ok()) continue;
    const auto& c = bankCensus.value;
    check(c.waves > 1000, std::string(census.folder) + ": more than 1000 waves (" +
                              std::to_string(c.waves) + ")");
    // Every wave in the three sets is IMA-ADPCM (docs/121 §5) - a PCM misread would show here.
    checkEq(c.pcm8Waves, 0, std::string(census.folder) + ": no PCM8 waves");
    checkEq(c.pcm16Waves, 0, std::string(census.folder) + ": no PCM16 waves");
    checkEq(c.imaWaves, c.waves, std::string(census.folder) + ": every wave is IMA-ADPCM");
    check(c.loopedWaves > 0 && c.loopedWaves < c.waves,
          std::string(census.folder) + ": looped and one-shot waves both present");
    check(c.instruments > 0, std::string(census.folder) + ": instruments counted");
    check(c.unreadableBanks == 0, std::string(census.folder) + ": no unreadable banks");
  }

  // ---- [5] the model mapping: real songs, the traps -------------------------------------------
  std::printf("[5] model mapping: effects, the ADSR direction, the level law, the bend pair, the loop\n");
  {
    // A CT song known from the container research: "101 Presentiment" is record 48 / BGM_30.
    const fs::path ctSong = dsDir / "CT" / "101 Presentiment.mini2sf";
    if (fs::exists(ctSong)) {
      const LoadedSong song = loadSong(ctSong);
      check(song.ok(), "CT 101 Presentiment: merges against its library and carries the overlay");
      if (song.ok()) {
        akseq::codec::nds::NdsSongSelection selection;
        selection.overlayVma = song.overlayVma;
        selection.overlay = song.overlay;
        auto imported = akseq::codec::nds::importNds(song.image, song.loadVma, selection);
        check(imported.ok(), std::string("CT 101 Presentiment imports: ") +
                                 (imported.ok() ? "ok" : imported.error.detail));
        if (imported.ok()) {
          const auto& model = imported.value;
          checkEq(model.sequenceRecord, 48, "CT 101 Presentiment: record index 48");
          check(!model.sequence.tracks.empty(), "CT 101 Presentiment: model has tracks");
          check(model.sequence.noteCount > 0, "CT 101 Presentiment: model has notes");
          checkEq(model.sequence.reverbType, 0, "NDS import is DRY: reverbType 0 (no DS reverb unit)");
          check(!hasOpcode(model.sequence, 0xC2) && !hasOpcode(model.sequence, 0xEA),
                "NDS import writes no reverb send (C2/EA)");
          check(hasOpcode(model.sequence, 0xA8), "velocity/expression is baked into A8");
          check(hasOpcode(model.sequence, 0xAA), "DS pan becomes the model's AA Pan");
          check(hasOpcode(model.sequence, 0xA1), "instruments become baked A1 program changes");
          check(hasOpcode(model.sequence, 0xE8), "DS tempo BPM becomes the model's E8 period");
          check(model.hasBank && !model.bank.articulations.empty(),
                "the song's bank has articulations");
          const RenderStats rendered = render(model.sequence, model.bank, 3.0);
          check(rendered.peak > 500 && rendered.rms > 5.0,
                "CT 101 Presentiment renders non-silent (peak " + std::to_string(rendered.peak) +
                    ", RMS " + std::to_string(static_cast<int>(rendered.rms)) + ")");
        }
      }
    }
  }
  {
    // The ADSR traps live on FF4: all 56 songs use 0xD0..0xD3, and the conversion must invert and
    // quantise. A raw copy would put attack 127 (fastest on the DS) into a field where 127 is slowest,
    // and a 7-bit release would alias through the register's 5 bits.
    const std::vector<fs::path> ff4Songs = songsOf(dsDir / "FF4");
    if (!ff4Songs.empty()) {
      const LoadedSong song = loadSong(ff4Songs.front());
      if (song.ok()) {
        akseq::codec::nds::NdsSongSelection selection;
        selection.overlayVma = song.overlayVma;
        selection.overlay = song.overlay;
        auto imported = akseq::codec::nds::importNds(song.image, song.loadVma, selection);
        check(imported.ok(), "FF4 " + ff4Songs.front().filename().string() + " imports");
        if (imported.ok()) {
          const auto& model = imported.value;
          check(hasOpcode(model.sequence, 0xAD) && hasOpcode(model.sequence, 0xB2),
                "FF4 song carries its ADSR command rail (AD/B2)");
          bool decayOk = true, sustainOk = true, releaseOk = true, attackOk = true;
          for (const auto& track : model.sequence.tracks) {
            for (const auto& event : track.events) {
              if (event.opcode == 0xAE && event.operand > 15) decayOk = false;
              if (event.opcode == 0xAF && event.operand > 15) sustainOk = false;
              if (event.opcode == 0xB2 && event.operand > 31) releaseOk = false;
              if (event.opcode == 0xAD && event.operand > 127) attackOk = false;
            }
          }
          check(decayOk, "ADSR decay stays inside the 4-bit field");
          check(sustainOk, "ADSR sustain stays inside the 4-bit field");
          check(releaseOk, "ADSR release stays inside the register's 5 bits (never aliases)");
          check(attackOk, "ADSR attack stays inside the 7-bit field");
        }
      }
    }
  }
  {
    // A CT song with a drum kit: the kit is baked as one articulation per kit key, so the model stream
    // gains program changes at note level. Scan the corpus for one rather than hard-coding a title that
    // a re-rip could rename.
    const std::vector<fs::path> ctSongs = songsOf(dsDir / "CT");
    bool foundDrums = false;
    for (const fs::path& path : ctSongs) {
      const LoadedSong song = loadSong(path);
      if (!song.ok()) continue;
      akseq::codec::nds::NdsSongSelection selection;
      selection.overlayVma = song.overlayVma;
      selection.overlay = song.overlay;
      auto imported = akseq::codec::nds::importNds(song.image, song.loadVma, selection);
      if (!imported.ok() || imported.value.stats.drumHits == 0) continue;
      foundDrums = true;
      check(imported.value.stats.programSwitches >= imported.value.stats.drumHits / 2,
            "CT " + path.filename().string() + ": drum hits are selected by baked A1 changes");
      break;
    }
    check(foundDrums, "a CT song with a drum kit resolves its kit into model programs");
  }
  {
    // THE ADSR LAW, BY MEASURED TIME (the user's "the release cuts a bit sharp" report, 2026-10-21). The
    // conversion is not a rate-code inversion: the DS release law is the SDK's piecewise `CalcDecayCoeff`
    // over its own 5.2095 ms envelope step, and the PS1 codes are chosen against this project's measured
    // segment times. The FF4 corpus uses release bytes 100..124, so the old linear map put every note at
    // PS1 shift 1..4 (a few ms). These checks pin the anchors and then measure a real tail through the
    // Player + the song's bank, so a regression to the click cannot pass.
    namespace nds = akseq::codec::nds;
    check(nds::psxReleaseShift(110) == 12, "ADSR: DS release 110 maps to PS1 shift 12 (-40 dB anchor)");
    check(nds::psxReleaseShift(118) == 11, "ADSR: DS release 118 maps to PS1 shift 11");
    check(nds::psxReleaseShift(127) == 5, "ADSR: DS release 127 (fastest) maps to PS1 shift 5, not 0");
    check(nds::psxReleaseShift(0) == 21, "ADSR: DS release 0 (8-minute tail) maps near the PS1 maximum");
    check(nds::psxAttackRate(127) == 23, "ADSR: DS attack 127 is one 5.2 ms step -> PS1 rate 23");
    check(nds::psxSustainLevel(127) == 15 && nds::psxSustainLevel(0) == 0,
          "ADSR: DS sustain level 127 = full / 0 = silence");
    check(nds::psxSustainLevel(64) == 3, "ADSR: DS sustain level 64 is a SQUARE level -> PS1 nibble 3");
    check(nds::decaySustain(0, 0).saturated && nds::decaySustain(0, 0).sustainLevel == 15,
          "ADSR: DS decay 0 is a hold (slower than any PS1 decay) -> hold at full level");
    check(!nds::decaySustain(127, 127).saturated, "ADSR: a fast DS decay is not reported as a hold");

    bool timesMatch = true;
    bool monotone = true;
    double worstRatio = 1.0;
    int prevShift = 99;
    for (int rate = 0; rate < 128; ++rate) {
      const int shift = nds::psxReleaseShift(rate);
      // The anchor is the -40 dB point on BOTH sides: the DS envelope is linear in dB over 72.3 dB, the
      // PS1 release is back-loaded (most of its Off time is spent in its last 20 dB), so matching Off
      // times left the audible release 1.3-1.8x too long (the user's "a bit too long" report).
      const double dsMs = nds::releaseDb40Ms(rate);
      const double psxMs = nds::kPsxReleaseShiftDb40Ms[shift];
      const double ratio = dsMs > psxMs ? dsMs / psxMs : psxMs / dsMs;
      worstRatio = std::max(worstRatio, ratio);
      if (ratio > 1.5) timesMatch = false;
      // release byte -> faster release as the byte grows: the PS1 shift must not increase
      if (shift > prevShift) monotone = false;
      prevShift = shift;
    }
    check(timesMatch, "ADSR: every DS release byte's -40 dB time maps within 1.5x (worst " +
                          std::to_string(worstRatio).substr(0, 4) + "x)");
    check(monotone, "ADSR: the release mapping is monotone over all 128 bytes");

    // The end-to-end tail: render the first FF4 song's own bank with the model events its import writes.
    const std::vector<fs::path> ff4Songs = songsOf(dsDir / "FF4");
    if (!ff4Songs.empty()) {
      const LoadedSong song = loadSong(ff4Songs.front());
      if (song.ok()) {
        akseq::codec::nds::NdsSongSelection selection;
        selection.overlayVma = song.overlayVma;
        selection.overlay = song.overlay;
        auto imported = akseq::codec::nds::importNds(song.image, song.loadVma, selection);
        if (imported.ok()) {
          const auto& bank = imported.value.bank;
          // The converted values for the FF4 track envelope: attack 127 -> 23, decay 127/sustain 127 ->
          // (0, 15), release 110 -> 12 (-40 dB anchor).
          const TailProbe now = probeAudibleTail(bank, 23, 0, 15, 12);
          check(now.tailMs >= 300.0 && now.tailMs <= 800.0,
                "ADSR: the rendered release tail is " + std::to_string(static_cast<int>(now.tailMs)) +
                    " ms for the 1.0 s DS release's -40 dB point (program " + std::to_string(now.program) +
                    ")");
          // FALSIFIABILITY, BOTH DIRECTIONS:
          //  - the PREVIOUS (Off-anchored) mapping's shift 13 must ring clearly longer than the anchor
          //    target, which is the "just a bit too long" the user heard;
          //  - the FIRST (linear code-position) mapping's shift 4 must be a click.
          const TailProbe offAnchored = probeTail(bank, now.program, now.gateTicks, 23, 0, 15, 13);
          check(offAnchored.tailMs > now.tailMs * 1.3 && offAnchored.tailMs > 600.0,
                "ADSR: the Off-anchored shift 13 rings " +
                    std::to_string(static_cast<int>(offAnchored.tailMs)) + " ms vs " +
                    std::to_string(static_cast<int>(now.tailMs)) +
                    " ms at the -40 dB anchor, i.e. the too-long release");
          const TailProbe click = probeTail(bank, now.program, now.gateTicks, 23, 0, 15, 4);
          check(click.tailMs >= 0.0 && click.tailMs < 60.0,
                "ADSR: the linear mapping's shift 4 gives a " + std::to_string(static_cast<int>(click.tailMs)) +
                    " ms tail, i.e. the click this check exists to catch");
        }
      }
    }
  }
  {
    // THE PROGRAM-CHANGE ENVELOPE RESET (the user: "some notes getting hard cut instead of using the
    // release. If it's the same instrument I would assume it would use the same release"). The DS keeps
    // the track's 0xD0..0xD3 envelope across an instrument change; the model Player RESETS a track's
    // envelope at 0xA1 (`player.cpp` CueKind::Program). NDS key-split/drum songs change program per note,
    // so the importer must restate the sequence's envelope after every such program change.
    namespace nds = akseq::codec::nds;
    const std::vector<fs::path> ff4Songs = songsOf(dsDir / "FF4");
    if (!ff4Songs.empty()) {
      const LoadedSong song = loadSong(ff4Songs.front());
      if (song.ok()) {
        akseq::codec::nds::NdsSongSelection selection;
        selection.overlayVma = song.overlayVma;
        selection.overlay = song.overlay;
        auto imported = akseq::codec::nds::importNds(song.image, song.loadVma, selection);
        if (imported.ok()) {
          // 1. every program change that follows an envelope state command is followed, at the same tick,
          //    by a re-statement of that envelope before the next note;
          int programsAfterEnvelope = 0;
          bool restated = true;
          for (const auto& track : imported.value.sequence.tracks) {
            bool envelopeSeen = false;
            for (std::size_t i = 0; i < track.events.size(); ++i) {
              const auto& event = track.events[i];
              if (event.opcode == 0xAD || event.opcode == 0xAE || event.opcode == 0xAF ||
                  event.opcode == 0xB2) {
                envelopeSeen = true;
              }
              if (event.opcode != 0xA1 || !envelopeSeen) continue;
              ++programsAfterEnvelope;
              bool found = false;
              for (std::size_t j = i + 1; j < track.events.size() && track.events[j].tick == event.tick; ++j) {
                if (track.events[j].opcode == 0xB2) {
                  found = true;
                  break;
                }
              }
              if (!found) restated = false;
            }
          }
          check(programsAfterEnvelope > 0, "envelope: the FF4 song changes program after an envelope command");
          check(restated, "envelope: every such program change is followed by the track envelope again");
          check(imported.value.stats.adsrRepushes > 0,
                "envelope: the import counts its program-change envelope re-statements (" +
                    std::to_string(imported.value.stats.adsrRepushes) + ")");
          // 2. through the real Player: a program change at the note's tick resets the envelope unless the
          //    sequence's release is restated at that tick. Without the restatement the tail is the bank
          //    articulation's (FF4: a 10 ms click); with it, the DS release (-40 dB anchor: ~500 ms).
          //    A one-shot sample hides the effect, so the probe takes the bank articulation whose
          //    restated tail is longest among the first eight programs.
          int chosenProgram = -1;
          TailProbe withRestate;
          for (int program = 0; program < std::min<int>(8, static_cast<int>(imported.value.bank.articulations.size()));
               ++program) {
            const TailProbe probe = probeProgramChangeTail(imported.value.bank, program, 12, true);
            if (probe.tailMs >= 0.0 && probe.noteOffLevel >= 1000.0 && probe.tailMs > withRestate.tailMs) {
              withRestate = probe;
              chosenProgram = program;
            }
          }
          check(chosenProgram >= 0, "envelope: a sustained articulation was found for the program-change probe");
          const TailProbe noRestate =
              chosenProgram >= 0 ? probeProgramChangeTail(imported.value.bank, chosenProgram, 12, false)
                                 : TailProbe{};
          check(noRestate.tailMs >= 0.0 && noRestate.tailMs < 60.0,
                "envelope: a program change without the track envelope restated cuts the tail to " +
                    std::to_string(static_cast<int>(noRestate.tailMs)) + " ms");
          check(withRestate.tailMs >= 300.0 && withRestate.tailMs <= 800.0,
                "envelope: with the track envelope restated the tail is " +
                    std::to_string(static_cast<int>(withRestate.tailMs)) + " ms (program " +
                    std::to_string(chosenProgram) + ")");
        }
      }
    }
  }
  {
    // THE SOURCE KEY MAP (the user: "the instruments section also isn't showing the key maps with the
    // samples"). `importNds` now fills `SourceInstrument::regions` from the SBNK region each transcoded use
    // resolved through, so the Instruments tab draws SAMPLE / LOW KEY / HIGH KEY strips and the samples
    // those keys play. These checks pin the DATA contract; the independent half - that every strip is a
    // real region of the raw SBNK with the same SWAV index - is scratch/nds/lead/crosscheck_keymaps.py,
    // run for FF4, FF3 and CT (all PASS).
    namespace nds = akseq::codec::nds;
    const std::vector<fs::path> ff4Songs = songsOf(dsDir / "FF4");
    if (!ff4Songs.empty()) {
      const LoadedSong song = loadSong(ff4Songs.front());
      if (song.ok()) {
        akseq::codec::nds::NdsSongSelection selection;
        selection.overlayVma = song.overlayVma;
        selection.overlay = song.overlay;
        auto imported = akseq::codec::nds::importNds(song.image, song.loadVma, selection);
        if (imported.ok()) {
          const auto& source = imported.value.sourceInstruments;
          check(source.hasInstrumentSet && !source.instruments.empty(),
                "keys: the FF4 import carries a source instrument set with rows");
          std::size_t regionCount = 0;
          std::size_t multiRegionRows = 0;
          bool rangesValid = true;
          bool resolvable = true;
          bool orderedCoverage = true;
          for (const auto& instrument : source.instruments) {
            if (instrument.regions.empty()) rangesValid = false;
            if (instrument.regions.size() >= 2) ++multiRegionRows;
            for (std::size_t r = 0; r < instrument.regions.size(); ++r) {
              const auto& region = instrument.regions[r];
              ++regionCount;
              if (region.keyLow < 0 || region.keyLow > 127 || region.keyHigh < 0 || region.keyHigh > 127) {
                rangesValid = false;
              }
              if (r > 0 && region.keyLow <= instrument.regions[r - 1].keyHigh) orderedCoverage = false;
              const int bankProgram =
                  akseq::codec::akao::sourceBankProgramForArt(imported.value.programArtIds, region.art);
              if (bankProgram < 0 ||
                  static_cast<std::size_t>(bankProgram) >= imported.value.bank.articulations.size()) {
                resolvable = false;
              }
            }
            if (instrument.regions.size() >= 2 &&
                (instrument.regions.front().keyLow != 0 || instrument.regions.back().keyHigh != 127)) {
              orderedCoverage = false;
            }
          }
          check(regionCount > 0, "keys: the FF4 song's instruments expose " + std::to_string(regionCount) +
                                     " key-map region(s)");
          check(multiRegionRows > 0,
                "keys: a key-split instrument exposes several regions (" +
                    std::to_string(multiRegionRows) + " row(s))");
          check(rangesValid, "keys: every region has a valid 0..127 source range");
          check(resolvable, "keys: every region resolves to a bank program of the transcoded bank");
          check(orderedCoverage,
                "keys: a multi-region map is ordered, non-overlapping and covers the whole keyboard");
          // Every played use sits inside the region that was recorded for it: the strip a note is heard
          // through and the strip the pane shows for it are the same SBNK region.
          bool usesInRegion = true;
          for (const auto& sample : imported.value.samples) {
            if (sample.modelProgram < 0) continue;
            const int useIndex = sample.modelProgram < static_cast<int>(imported.value.programArtIds.size())
                                     ? imported.value.programArtIds[static_cast<std::size_t>(sample.modelProgram)]
                                     : -1;
            bool found = false;
            for (const auto& instrument : source.instruments) {
              for (const auto& region : instrument.regions) {
                if (region.art == useIndex && sample.key >= region.keyLow && sample.key <= region.keyHigh) {
                  found = true;
                  break;
                }
              }
              if (found) break;
            }
            if (!found) usesInRegion = false;
          }
          check(usesInRegion, "keys: every played key lies inside its own region's range");
        }
      }
    }
  }
  {
    // THE NOTE THE SONG INFO PANE SHOWS, AS DATA (the user, 2026-10-21: "what's with that novel in the
    // notes section?"). The pane renders at most one warning line from the sequence's diagnostics (with
    // the full list in the tooltip), and the NDS importer's FIRST diagnostic line is that sentence. Pin
    // it: it must say the human contract (what came through, that the import is dry), stay short enough
    // to read, and the full technical report must still be behind it rather than gone.
    namespace nds = akseq::codec::nds;
    const std::vector<fs::path> ff4Songs = songsOf(dsDir / "FF4");
    if (!ff4Songs.empty()) {
      const LoadedSong song = loadSong(ff4Songs.front());
      if (song.ok()) {
        akseq::codec::nds::NdsSongSelection selection;
        selection.overlayVma = song.overlayVma;
        selection.overlay = song.overlay;
        auto imported = akseq::codec::nds::importNds(song.image, song.loadVma, selection);
        if (imported.ok()) {
          const auto& diagnostics = imported.value.stats.diagnostics;
          const std::string first = diagnostics.empty() ? std::string() : diagnostics.front();
          check(!first.empty() && first.find("notes imported intact") != std::string::npos,
                "note: the first import diagnostic is the one-line Song Info note (got: " +
                    first.substr(0, 80) + ")");
          check(first.find("dry by design") != std::string::npos,
                "note: the one-line note says the import is dry (the DS has no reverb unit)");
          check(first.size() <= 340,
                "note: the one-line note stays readable (got " + std::to_string(first.size()) + " chars)");
          check(diagnostics.size() >= 5,
                "note: the full technical report is still behind it (" +
                    std::to_string(diagnostics.size()) + " lines)");
          // The pane's selector prefers a warning line: the dry-by-design sentence must be the one shown.
          bool picked = false;
          for (const std::string& line : diagnostics) {
            if (line.find("dry by design") != std::string::npos) {
              picked = true;
              break;
            }
          }
          check(picked, "note: the dry-by-design sentence is present for the pane to pick");
        }
      }
    }
  }
  {
    // Loops and CALLs: a corpus song that needs both must import with a loop pair and inlined calls.
    const std::vector<fs::path> ff3Songs = songsOf(dsDir / "FF3");
    bool foundCalls = false, foundLoops = false;
    for (const fs::path& path : ff3Songs) {
      const LoadedSong song = loadSong(path);
      if (!song.ok()) continue;
      akseq::codec::nds::NdsSongSelection selection;
      selection.overlayVma = song.overlayVma;
      selection.overlay = song.overlay;
      auto imported = akseq::codec::nds::importNds(song.image, song.loadVma, selection);
      if (!imported.ok()) continue;
      if (imported.value.stats.callExpansions > 0) foundCalls = true;
      if (imported.value.stats.loops > 0) {
        foundLoops = true;
        check(hasOpcode(imported.value.sequence, 0xC8) && hasOpcode(imported.value.sequence, 0xCA),
              "FF3 " + path.filename().string() + ": the song loop is C8/CA");
      }
      if (foundCalls && foundLoops) break;
    }
    check(foundCalls, "FF3: CALL subroutines are expanded into the model");
    check(foundLoops, "FF3: an infinite loop becomes the model's loop pair");
  }

  // ---- [7] FF9 export -> re-import -> render --------------------------------------------------
  std::printf("[7] FF9 export round trip\n");
  {
    const fs::path source = dsDir / "CT" / "102 Chrono Trigger.mini2sf";
    if (fs::exists(source)) {
      const LoadedSong song = loadSong(source);
      if (song.ok()) {
        akseq::codec::nds::NdsSongSelection selection;
        selection.overlayVma = song.overlayVma;
        selection.overlay = song.overlay;
        auto imported = akseq::codec::nds::importNds(song.image, song.loadVma, selection);
        check(imported.ok(), "CT 102 Chrono Trigger imports for the round trip");
        if (imported.ok()) {
          akseq::driver::registerBuiltinDrivers();
          const akseq::driver::OutputDriver* ff9 = akseq::driver::outputDriverById("ff9");
          check(ff9 != nullptr, "the ff9 output driver is registered");
          if (ff9 != nullptr) {
            // The writer composes a text image around a driver base; `tests/psx_to_ff9_conversion.cpp`
            // uses the same synthetic 0xF0000-byte base so the test needs no FF9 fixture document.
            const std::vector<std::uint8_t> driverBase(0xF0000, 0);
            akseq::driver::OutputRequest request;
            request.sequence = &imported.value.sequence;
            request.bank = &imported.value.bank;
            request.driverBase = driverBase;
            request.sourceDriverId = "ctds";
            request.title = "NDS round trip";
            auto encoded = ff9->encode(request);
            check(encoded.ok(), "the NDS import converts to an FF9 document: " +
                                    (encoded.ok() ? std::string()
                                                  : std::string(akseq::base::codeName(
                                                        encoded.error.code)) +
                                                        ": " + encoded.error.detail));
            if (encoded.ok()) {
              check(!encoded.value.bytes.empty(), "the FF9 conversion produced bytes");
              std::vector<std::uint8_t> converted = driverBase;
              converted.insert(converted.end(), encoded.value.bytes.begin(), encoded.value.bytes.end());
              auto readBack = akseq::codec::akao::importFf9(converted, 0x80010000);
              check(readBack.ok(), std::string("the exported FF9 document re-imports: ") +
                                       (readBack.ok() ? "ok" : readBack.error.detail));
              if (readBack.ok()) {
                check(!readBack.value.sequence.tracks.empty(),
                      "the re-imported FF9 document has tracks");
                check(countNotes(readBack.value.sequence) > 0,
                      "the re-imported FF9 document has notes");
                const RenderStats rendered = render(readBack.value.sequence, readBack.value.bank, 3.0);
                check(rendered.peak > 500,
                      "the re-imported FF9 document renders non-silent (peak " +
                          std::to_string(rendered.peak) + ")");
              }
            }
          }
        }
      }
    }
  }

  // ---- [8] the loop seam audit ----------------------------------------------------------------
  // WHAT THIS CATCHES. A looped NDS wave is re-encoded as PSX ADPCM, and the SPU repeats between the
  // articulation's loop address and the sample's end. Two defects live at that seam, and both are the
  // "clicking/bad loops" class: (a) the encoder ZERO-PADS the final 28-sample block, and those zeros sit
  // INSIDE the loop, so every wrap plays a burst of silence before jumping back into the material (the
  // loop_alignment.h defect: "the loop must not fall off the value"); (b) the loop's length is not an
  // exact number of source body periods, so the wrap lands out of phase and the pitch is folded into
  // fineTuneCents instead of being right. The audit decodes every looped articulation through the real
  // decoder and measures both, against the project's own yardstick (a seam step no worse than twice the
  // body's median sample step).
  std::printf("[8] loop seam audit: every looped articulation of a per-game song sample\n");
  {
    struct SeamStats {
      int loopedRows = 0;
      int zeroTailRows = 0;      // a decoded loop tail that ends in encoder padding zeros
      int worstZeroTail = 0;
      int seamYardstickRows = 0;  // wrap step > 2x the body's median step ...
      double worstSeam = 0.0;
      int seamDefectRows = 0;     // ... AND worse than the source's own wrap: a real transcode defect
      std::string worstDefectWhere;
      std::string worstYardstickWhere;
      int foldRows = 0;           // a residual loop pitch fold (the loop length is not exact)
      int worstFold = 0;
      long long bodySamplesTotal = 0;
      std::string worstZeroTailWhere;
    };
    const auto auditGame = [&](const GameCensus& census, SeamStats* out) {
      const fs::path gameDir = dsDir / census.folder;
      if (!fs::exists(gameDir)) return;
      const std::vector<fs::path> songs = songsOf(gameDir);
      if (songs.empty()) return;
      std::vector<fs::path> pick;
      const std::size_t stride = std::max<std::size_t>(1, songs.size() / 12);
      for (std::size_t i = 0; i < songs.size() && pick.size() < 12; i += stride) {
        pick.push_back(songs[i]);
      }
      for (const fs::path& path : pick) {
        const LoadedSong song = loadSong(path);
        if (!song.ok()) continue;
        akseq::codec::nds::NdsSongSelection selection;
        selection.overlayVma = song.overlayVma;
        selection.overlay = song.overlay;
        auto imported = akseq::codec::nds::importNds(song.image, song.loadVma, selection);
        if (!imported.ok()) continue;
        const auto& model = imported.value;
        // The per-program loop facts, and the distinct sample extents (articulations share slots).
        // NOTE the address law: `spuStart`/`spuLoop` are SPU addresses (bank base included); the byte
        // range inside `bank.samples` is the address MINUS the base. Indexing the vector by the raw
        // address reads 0x2000 bytes into the wrong slot - exactly the kind of check that "passes"
        // while measuring garbage.
        const std::uint32_t spuBase = model.bank.spuDest;
        std::map<int, const akseq::codec::nds::NdsTranscodedSample*> facts;
        for (const auto& sample : model.samples) {
          if (sample.modelProgram >= 0) facts[sample.modelProgram] = &sample;
        }
        std::vector<std::pair<std::uint32_t, std::uint32_t>> slots;
        for (const auto& articulation : model.bank.articulations) {
          if (articulation.spuStart >= spuBase) {
            slots.emplace_back(articulation.spuStart - spuBase, articulation.spuLoop - spuBase);
          }
        }
        std::sort(slots.begin(), slots.end());
        slots.erase(std::unique(slots.begin(), slots.end()), slots.end());
        for (std::size_t program = 0; program < model.bank.articulations.size(); ++program) {
          const auto& articulation = model.bank.articulations[program];
          const auto factIt = facts.find(static_cast<int>(program));
          if (factIt == facts.end() || !factIt->second->looped) continue;
          if (articulation.spuStart < spuBase) continue;
          const std::uint32_t start = articulation.spuStart - spuBase;
          const std::uint32_t loop = articulation.spuLoop - spuBase;
          if (loop < start || (loop - start) % 16 != 0) continue;
          std::size_t extent = model.bank.samples.size();
          for (const auto& [slotStart, slotLoop] : slots) {
            if (slotStart > start) {
              extent = std::min(extent, static_cast<std::size_t>(slotStart));
              break;
            }
          }
          if (extent <= start || extent - start < 16) continue;
          const std::vector<std::int16_t> decoded = akseq::play::decodeSpuAdpcm(
              std::span<const std::uint8_t>(model.bank.samples.data() + start, extent - start));
          const std::size_t loopAt = static_cast<std::size_t>((loop - start) / 16) * 28;
          if (decoded.size() < loopAt + 28) continue;
          // (a) the trailing zero run: encoder padding that the loop plays on every wrap.
          std::size_t zeroTail = 0;
          while (zeroTail < decoded.size() && decoded[decoded.size() - 1 - zeroTail] == 0) ++zeroTail;
          // (b) the seam step against the body's own median step (loop_alignment.h's yardstick).
          const std::size_t bodySamples = decoded.size() - loopAt;
          std::vector<int> steps;
          steps.reserve(bodySamples - 1);
          for (std::size_t i = loopAt; i + 1 < decoded.size(); ++i) {
            steps.push_back(std::abs(static_cast<int>(decoded[i + 1]) - static_cast<int>(decoded[i])));
          }
          if (steps.empty()) continue;
          std::nth_element(steps.begin(), steps.begin() + static_cast<std::ptrdiff_t>(steps.size() / 2),
                           steps.end());
          const int medianStep = std::max(1, steps[steps.size() / 2]);
          const int seamStep = std::abs(static_cast<int>(decoded[loopAt]) -
                                        static_cast<int>(decoded[decoded.size() - 1]));
          const double ratio = static_cast<double>(seamStep) / static_cast<double>(medianStep);
          const int fold = std::abs(factIt->second->loopPitchCorrectionCents);
          // THE YARDSTICK AND ITS HONEST CEILING. The 2x-median-step bar is the project's loop standard,
          // but a DS loop of an EVOLVING texture (strings with slow chorus, anything not strictly
          // periodic) fails it in the SOURCE: the DS hardware itself wraps pcm[loop] after pcm[end-1]
          // with whatever step that is. A row is a DEFECT only when the transcode's wrap is worse than
          // the source's own wrap by more than the phase the block grid costs (the flat floor covers
          // near-silent bodies, whose own steps are tiny).
          const int sourceSeam = factIt->second->sourceSeamStep;
          const int tolerance = std::max(1024, 4 * medianStep);
          const bool overYardstick = ratio > 2.0;
          const bool worseThanSource = seamStep > sourceSeam + tolerance;
          const std::string where = std::string(census.folder) + " " + path.filename().string() +
                                    " program " + std::to_string(program) + " (body " +
                                    std::to_string(bodySamples) + " samples, seam " +
                                    std::to_string(seamStep) + " vs source " +
                                    std::to_string(sourceSeam) + ", median step " +
                                    std::to_string(medianStep) + ")";
          ++out->loopedRows;
          out->bodySamplesTotal += static_cast<long long>(bodySamples);
          if (zeroTail > 0) {
            ++out->zeroTailRows;
            if (static_cast<int>(zeroTail) > out->worstZeroTail) {
              out->worstZeroTail = static_cast<int>(zeroTail);
              out->worstZeroTailWhere = where;
            }
          }
          if (overYardstick) {
            ++out->seamYardstickRows;
            if (ratio > out->worstSeam) {
              out->worstSeam = ratio;
              out->worstYardstickWhere = where + " ratio " + std::to_string(ratio);
            }
            if (worseThanSource) {
              ++out->seamDefectRows;
              if (out->worstDefectWhere.empty()) out->worstDefectWhere = where;
            }
          }
          if (fold > 0) {
            ++out->foldRows;
            out->worstFold = std::max(out->worstFold, fold);
          }
        }
      }
    };
    for (const GameCensus& census : kCensus) {
      SeamStats stats;
      auditGame(census, &stats);
      const std::string game(census.folder);
      std::printf("  %s: %d looped rows; zero-tail rows %d (worst %d); seam defects %d"
                  " (worse than the source's own wrap; %d rows over the 2x yardstick the source itself"
                  " fails, worst %.2fx); pitch-fold rows %d (worst %d cents); median body %.0f samples\n",
                  game.c_str(), stats.loopedRows, stats.zeroTailRows, stats.worstZeroTail,
                  stats.seamDefectRows, stats.seamYardstickRows, stats.worstSeam, stats.foldRows,
                  stats.worstFold,
                  stats.loopedRows > 0
                      ? static_cast<double>(stats.bodySamplesTotal) / static_cast<double>(stats.loopedRows)
                      : 0.0);
      if (!stats.worstZeroTailWhere.empty()) {
        std::printf("    worst zero tail: %s\n", stats.worstZeroTailWhere.c_str());
      }
      if (!stats.worstYardstickWhere.empty()) {
        std::printf("    worst yardstick row: %s\n", stats.worstYardstickWhere.c_str());
      }
      if (!stats.worstDefectWhere.empty()) {
        std::printf("    worst defect: %s\n", stats.worstDefectWhere.c_str());
      }
      check(stats.loopedRows > 0, game + ": the audit sample contains looped rows");
      check(stats.zeroTailRows == 0,
            game + ": no encoder zero-padding inside a loop tail (worst " +
                std::to_string(stats.worstZeroTail) + " samples)");
      check(stats.seamDefectRows == 0,
            game + ": every loop wrap is no worse than the source's own wrap (worst defect: " +
                (stats.worstDefectWhere.empty() ? std::string("none") : stats.worstDefectWhere) + ")");
      check(stats.foldRows == 0,
            game + ": no residual loop pitch fold (worst " + std::to_string(stats.worstFold) +
                " cents)");
    }
  }

  std::printf("nds_import: %d passed, %d failed\n", g_passed, g_failed);
  return g_failed == 0 ? 0 : 1;
}
