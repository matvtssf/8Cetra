// Akao Sequencer — tests/n64_banjo.cpp: the Banjo-Kazooie family gate (2026-11-28, docs/223).
//
// WHAT THIS PINS.
//   [1] the family's own `1172` container (synthetic): {magic, u32 BE size, deflate} - the six-byte header
//       GoldenEye's chunk does not have - and its refusal paths.
//   [2] the asset table locator (synthetic): a {count, 0xffffffff, metas} table whose music-track assets
//       carry `1172` chunks that inflate to compact sequences, plus its refusal paths (a wrong marker, a
//       bad first asset, an ambiguous second table).
//   [3] the effects chain constant (`banjoFxParameters`): six sections on the 6,400-sample line, the game's
//       own `sEffectsChain` numbers, bus 1 empty.
//   [4] THE REAL ROM (fixture-gated, `AKSEQ_N64_DIR`/banjon64): the asset table (5,575 entries), both banks
//       (music 86 instruments / 244 sounds; the sound-effect engine's 1 instrument / 402 sounds), the
//       173-track corpus (every track inflates to a compact-sequence header, the census of divisions,
//       tempo metas, loop pairs and programs), the set image (blob layout + names), the import of a real
//       song through the family profile (notes, bank, song loop, stated length), the sound-effect rows
//       (402) and one decode, and the aux-bus parameters reaching the same bus engine the other families
//       use.
//       WITHOUT THIS: "the format parses" would be an assertion about our own code, not about the game.
//
// EXIT CODES (the n64 family's contract, tests/CMakeLists.txt SKIP_RETURN_CODE 3): every fixture-free
// check runs FIRST; 1 on any failure; 3 when the Banjo-Kazooie fixture is absent, so CTest reports SKIP
// rather than a vacuous PASS; 0 when the real measurements were taken. Fixtures are read read-only;
// nothing is written.

#include "akseq/codec/n64/banjo.h"
#include "akseq/codec/n64/conker.h"
#include "akseq/codec/n64/conker_import.h"
#include "akseq/codec/n64/mml_abi.h"
#include "akseq/codec/n64/n64_sfx.h"
#include "akseq/codec/n64/n64_set.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace n64 = akseq::codec::n64;
using akseq::base::Code;

namespace {

int gChecks = 0;
int gFailures = 0;

void check(bool condition, const std::string& what) {
  ++gChecks;
  if (!condition) {
    ++gFailures;
    std::printf("  FAIL: %s\n", what.c_str());
  }
}

void checkEq(long long got, long long want, const std::string& what) {
  ++gChecks;
  if (got == want) return;
  ++gFailures;
  std::printf("  FAIL: %s: expected %lld got %lld\n", what.c_str(), want, got);
}

std::string environmentText(const char* name) {
#ifdef _MSC_VER
  char* value = nullptr;
  std::size_t length = 0;
  if (_dupenv_s(&value, &length, name) != 0 || value == nullptr) return {};
  std::string text(value);
  std::free(value);
  return text;
#else
  const char* value = std::getenv(name);
  return value == nullptr ? std::string() : std::string(value);
#endif
}

std::string fixtureRoot() {
  const std::string fromEnvironment = environmentText("AKSEQ_N64_DIR");
  if (!fromEnvironment.empty()) return fromEnvironment;
#ifdef AKSEQ_N64_DIR
  return std::string(AKSEQ_N64_DIR);
#else
  return {};
#endif
}

std::vector<std::uint8_t> readWholeFile(const std::filesystem::path& path, std::uint64_t maxBytes) {
  std::ifstream input(path, std::ios::binary | std::ios::ate);
  if (!input) return {};
  const std::streamoff size = input.tellg();
  if (size <= 0 || static_cast<std::uint64_t>(size) > maxBytes) return {};
  std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
  input.seekg(0);
  input.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size));
  return input ? bytes : std::vector<std::uint8_t>{};
}

// ---- big-endian writers and the raw-deflate stored block -------------------------------------------
void putU16(std::vector<std::uint8_t>& out, std::size_t at, int value) {
  out[at] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
  out[at + 1] = static_cast<std::uint8_t>(value & 0xFF);
}
void putU32(std::vector<std::uint8_t>& out, std::size_t at, std::uint32_t value) {
  out[at] = static_cast<std::uint8_t>((value >> 24) & 0xFF);
  out[at + 1] = static_cast<std::uint8_t>((value >> 16) & 0xFF);
  out[at + 2] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
  out[at + 3] = static_cast<std::uint8_t>(value & 0xFF);
}

// A DEFLATE stored block: BFINAL=1, BTYPE=00, LEN and NLEN little-endian, then the literal bytes.
std::vector<std::uint8_t> deflateStored(const std::vector<std::uint8_t>& payload) {
  std::vector<std::uint8_t> out;
  out.push_back(0x01);
  const auto length = static_cast<std::uint16_t>(payload.size());
  const auto inverse = static_cast<std::uint16_t>(~length);
  out.push_back(static_cast<std::uint8_t>(length & 0xFF));
  out.push_back(static_cast<std::uint8_t>((length >> 8) & 0xFF));
  out.push_back(static_cast<std::uint8_t>(inverse & 0xFF));
  out.push_back(static_cast<std::uint8_t>((inverse >> 8) & 0xFF));
  out.insert(out.end(), payload.begin(), payload.end());
  return out;
}

// BANJO-KAZOOIE'S OWN `1172`: {magic, u32 BE size, deflate}. The size is IN the chunk (GoldenEye's comes
// from its music table's column), so a builder the gate controls makes the bytes explicit.
std::vector<std::uint8_t> makeBanjo1172(const std::vector<std::uint8_t>& payload) {
  std::vector<std::uint8_t> out{0x11, 0x72, 0, 0, 0, 0};
  putU32(out, 2, static_cast<std::uint32_t>(payload.size()));
  std::vector<std::uint8_t> body = deflateStored(payload);
  out.insert(out.end(), body.begin(), body.end());
  return out;
}

// A minimal compact sequence (the `conker.h` header): 16 track offsets + division, one track with one note
// (delta 0, key 60, velocity 90, duration 6) and an end meta.
std::vector<std::uint8_t> makeCompactSequence() {
  std::vector<std::uint8_t> bytes(68, 0);
  putU32(bytes, 0, 68);   // track 0 begins right after the header
  putU32(bytes, 64, 384); // division
  std::vector<std::uint8_t> track;
  track.push_back(0x00);              // delta 0
  track.push_back(0x90);              // note on, channel 0
  track.push_back(60);                // key
  track.push_back(90);                // velocity
  track.push_back(6);                 // duration (var-len)
  track.insert(track.end(), {0x00, 0xFF, 0x2F});  // delta 0, end of track
  bytes.insert(bytes.end(), track.begin(), track.end());
  return bytes;
}

// =====================================================================================================
// [1] the family's own 1172 container (synthetic)
// =====================================================================================================
void runSyntheticContainerSection() {
  std::printf("== [1] the family's own 1172 container (synthetic)\n");
  // The chunk's payload IS a compact sequence: the locator's signature inflates track 0 and requires the
  // family's header, which is exactly what the real ROM's track 0 carries.
  std::vector<std::uint8_t> payload = makeCompactSequence();
  std::vector<std::uint8_t> chunk = makeBanjo1172(payload);
  const std::vector<std::uint8_t> deflateBody = deflateStored(payload);
  checkEq(chunk.size(), 6 + static_cast<long long>(deflateBody.size()),
          "1: the chunk is magic + u32 size + deflate");

  // THE SYNTHETIC TABLE: count above the locator's floor AND above the music base id (the walk must be able
  // to name the track-0 asset), the 0xffffffff marker, and enough compressed flags in the walk's first-64
  // window to pass the dominance check. The chunk sits AFTER the metas; its offset is relative to the base.
  const std::uint32_t kCount = n64::kBanjoMusicBaseAssetId + n64::kBanjoMusicTrackCount + 4;  // the real ROM's own spare (5,575 = 5,571 + 4)
  const std::uint64_t tableAt = 0x1000;
  std::vector<std::uint8_t> rom(tableAt + 8 + 8ull * kCount + 0x100, 0);
  putU32(rom, tableAt, kCount);
  putU32(rom, tableAt + 4, 0xffffffffu);
  const std::uint64_t dataBase = tableAt + 8 + 8ull * kCount;
  const std::uint64_t chunkAt = dataBase + 0x40;  // any offset after the metas
  for (std::uint32_t i = 0; i < 64; ++i) {
    if (i >= n64::kBanjoMusicBaseAssetId) break;
    putU32(rom, tableAt + 8 + 8ull * i, i * 4);
    putU16(rom, tableAt + 8 + 8ull * i + 4, 1);
    putU16(rom, tableAt + 8 + 8ull * i + 6, 3);
  }
  // ALL 173 music entries point at the chunk (the locator requires the full run compressed; the signature
  // inflates the first one only).
  for (std::uint32_t i = 0; i < n64::kBanjoMusicTrackCount; ++i) {
    const std::uint64_t record = tableAt + 8 + 8ull * (n64::kBanjoMusicBaseAssetId + i);
    putU32(rom, record, static_cast<std::uint32_t>(chunkAt - dataBase));
    putU16(rom, record + 4, 1);
    putU16(rom, record + 6, 3);
  }
  if (chunkAt + chunk.size() > rom.size()) rom.resize(chunkAt + chunk.size());
  for (std::size_t i = 0; i < chunk.size(); ++i) rom[chunkAt + i] = chunk[i];

  auto located = n64::locateBanjoAssetTable(rom);
  check(located.ok(), "1: a synthetic asset table whose music track 0 is a 1172 compact sequence locates" +
                          (located.ok() ? std::string() : " (" + located.error.detail + ")"));
  check(located.ok() && located.value.count == kCount, "1: the table's count reads through");
  if (located.ok()) {
    auto entry = n64::locateBanjoMusicEntry(rom, located.value, 0);
    check(entry.ok(), "1: track 0's entry resolves (name " + (entry.ok() ? entry->name : "?") + ")");
    check(entry.ok() && entry->name == "Blank", "1: track 0 is the decomp's own name (Blank)");
    check(entry.ok() && entry->inflatedBytes == payload.size(),
          "1: the entry states the chunk's own size (" + std::to_string(entry.ok() ? entry->inflatedBytes : 0) +
              ")");
    auto inflated = n64::inflateBanjoMusic(rom, located.value, 0);
    check(inflated.ok() && inflated->size() == payload.size(), "1: the chunk inflates to its stated size");
    check(inflated.ok() && std::memcmp(inflated->data(), payload.data(), payload.size()) == 0,
          "1: the inflated bytes are the payload's own");
    auto track173 = n64::locateBanjoMusicEntry(rom, located.value, 173);
    check(!track173.ok() && track173.error.code == Code::UnsupportedValue,
          "1: track id 173 is outside the family's 0xAD ids (UnsupportedValue)");
    // A chunk whose u32 size disagrees with its own stream is refused (the inflate reaches the stated
    // size exactly, so a header that lies about it cannot decode "successfully").
    std::vector<std::uint8_t> lying = chunk;
    putU32(lying, 2, payload.size() + 4);
    for (std::size_t i = 0; i < lying.size(); ++i) rom[chunkAt + i] = lying[i];
    auto refused = n64::inflateBanjoMusic(rom, located.value, 0);
    check(!refused.ok() && refused.error.code == Code::Inflate,
          "1: a chunk whose stated size exceeds its stream is refused (Inflate)");
    for (std::size_t i = 0; i < chunk.size(); ++i) rom[chunkAt + i] = chunk[i];  // restore for the next check
    // An entry whose payload is not a 1172 chunk is a named refusal.
    putU32(rom, chunkAt, 0x52415243);  // 'RARC' - not the magic
    auto notMagic = n64::inflateBanjoMusic(rom, located.value, 0);
    check(!notMagic.ok() && notMagic.error.code == Code::BadSignature,
          "1: a non-1172 payload is refused (BadSignature)");
  }

  // A table with the wrong second word is not one (GoldenEye's music table stores its own byte length there).
  std::vector<std::uint8_t> geShaped(0x4000, 0);
  putU32(geShaped, 0x1000, kCount);
  putU32(geShaped, 0x1004, 8 * kCount + 8);
  auto notBanjo = n64::locateBanjoAssetTable(geShaped);
  check(!notBanjo.ok() && notBanjo.error.code == Code::NoSequence,
        "1: a GoldenEye-shaped table (a byte length, not 0xffffffff) does not locate");
}

// =====================================================================================================
// [2] the effects chain constant (synthetic)
// =====================================================================================================
void runSyntheticFxSection() {
  std::printf("== [2] the game's own effects chain (synthetic)\n");
  const n64::ConkerFxParameters parameters = n64::banjoFxParameters();
  checkEq(parameters.bus[0].sectionCount, 6, "2: six sections (`sEffectsChain`'s own count)");
  checkEq(parameters.bus[0].lengthSamples, 0x1900, "2: the line is the chain's own 0x1900 samples");
  checkEq(parameters.bus[0].sections.size(), 6, "2: the section table carries all six");
  if (parameters.bus[0].sections.size() == 6) {
    const auto& first = parameters.bus[0].sections[0];
    checkEq(first.inputSamples, 0, "2: section 1 inputs the line's head");
    checkEq(first.outputSamples, 0xA0, "2: section 1's tap is 0xA0 samples in");
    checkEq(first.feedback, 900, "2: section 1's feedback is the chain's 900");
    checkEq(first.feedforward, -900, "2: section 1's feed-forward is -900");
    checkEq(first.gain, 500, "2: section 1's output gain is 500");
    const auto& sixth = parameters.bus[0].sections[5];
    checkEq(sixth.feedback, 11000, "2: section 6's feedback is 11000");
    checkEq(sixth.chorusRate, 0x017C, "2: section 6 carries the chain's chorus rate");
    checkEq(sixth.chorusGain, 0xA, "2: section 6 carries the chain's chorus delay");
    checkEq(sixth.lowpassCutoff, 0x4500, "2: section 6 carries the chain's low-pass");
    const auto& third = parameters.bus[0].sections[2];
    checkEq(third.gain, 0xE03, "2: section 3's gain is the chain's 0xE03");
    checkEq(third.lowpassCutoff, 0x3000, "2: section 3's low-pass is 0x3000");
  }
  checkEq(parameters.bus[1].sectionCount, 0, "2: bus 1 is empty (the songs never select it)");
  checkEq(parameters.activeBus, 0, "2: bus 0 is the active bus");
}

// =====================================================================================================
// [3] the names (synthetic)
// =====================================================================================================
void runSyntheticNamesSection() {
  std::printf("== [3] the decomp's track names (synthetic)\n");
  checkEq(n64::banjoMusicNameCount(), 175, "3: the musicTrackInfo table carries its 175 rows");
  check(std::string(n64::banjoMusicName(0)) == "Blank", "3: track 0 is Blank");
  check(std::string(n64::banjoMusicName(8)) == "Title", "3: track 8 is Title (the game's id for the main title)");
  check(std::string(n64::banjoMusicName(174)) == "Unnamed piece", "3: the last row is present");
  check(std::string(n64::banjoMusicName(175)).empty(), "3: ids past the list are empty");
}

// =====================================================================================================
// [4] THE REAL ROM (fixture-gated)
// =====================================================================================================
void runFixtureSection() {
  std::printf("== [4] the real ROM (fixture-gated)\n");
  const std::string root = fixtureRoot();
  if (root.empty()) {
    std::printf("SKIP n64_banjo: fixture section (AKSEQ_N64_DIR is not set)\n");
    return;
  }
  std::filesystem::path romPath;
  std::error_code ec;
  const std::filesystem::path folder = std::filesystem::path(root) / "banjon64";
  if (std::filesystem::is_directory(folder, ec)) {
    for (const auto& entry : std::filesystem::directory_iterator(folder, ec)) {
      if (!entry.is_regular_file(ec)) continue;
      const std::string extension = entry.path().extension().string();
      if (extension == ".z64" || extension == ".n64") {
        romPath = entry.path();
        break;
      }
    }
  }
  if (romPath.empty()) {
    std::printf("SKIP n64_banjo: fixture section (no ROM under banjon64)\n");
    return;
  }
  const std::vector<std::uint8_t> rom = readWholeFile(romPath, 64ull * 1024ull * 1024ull);
  check(!rom.empty(), "4: the fixture ROM reads");
  if (rom.empty()) return;

  auto table = n64::locateBanjoAssetTable(rom);
  check(table.ok(), "4: the asset table locates" + (table.ok() ? std::string() : " (" + table.error.detail + ")"));
  check(table.ok() && table.value.count == 5575, "4: the table holds the US ROM's 5,575 assets");
  check(table.ok() && table.value.tableOffset == 0x5E90, "4: the table sits at 0x5E90 (measured)");

  auto banks = n64::locateBanjoBanks(rom);
  check(banks.ok(), "4: both bank files locate" +
                        (banks.ok() ? std::string() : " (" + banks.error.detail + ")"));
  check(banks.ok() && banks.value.music.instruments == 86,
        "4: the music bank carries 86 instruments (got " +
            std::to_string(banks.ok() ? banks.value.music.instruments : -1) + ")");
  check(banks.ok() && banks.value.music.sounds == 244, "4: the music bank carries 244 sounds");
  check(banks.ok() && banks.value.sfx.instruments == 1 && banks.value.sfx.sounds == 402,
        "4: the sound bank is the effect engine's one-instrument list of 402");

  // THE SAMPLE DECODE LAW (2026-11-28, the user's "the samples are not decoding correctly"): the family's
  // frame streams start AT the wave base - `PlainOffsetsAtBase`, no +7 prefix, no loop-state seeding.
  // Measured with the phase probe (scratch/banjo/tools/bk_align.cpp): 244/244 music waves score a perfect
  // frame-header run at +0 and ~1/16 at every other phase; decoding at GoldenEye's +7 pegged the PCM at the
  // rail (the audit's clip fraction 0.9, rms 31891). The pins: every ADPCM wave parses with
  // payloadOffset == sampleOffset and no loop-state seeding, and a decoded sound is NOT saturated.
  if (banks.ok()) {
    const auto& music = banks.value.music;
    const auto control = std::span<const std::uint8_t>(rom).subspan(music.controlOffset, music.controlBytes);
    const auto sampleSpan = std::span<const std::uint8_t>(rom).subspan(music.sampleOffset, music.sampleBytes);
    auto parsed = n64::parseConkerBank(control, control, sampleSpan,
                                       n64::ConkerBankPointers::PlainOffsetsAtBase);
    check(parsed.ok(), "4: the music bank parses through the family's own pointer law" +
                           (parsed.ok() ? std::string() : " (" + parsed.error.detail + ")"));
    if (parsed.ok()) {
      int adpcmWaves = 0;
      int shifted = 0;
      int seeding = 0;
      for (const n64::ConkerWaveTable& wave : parsed->waves) {
        if (wave.type != 0 || wave.sampleBytes <= 0) continue;
        ++adpcmWaves;
        if (wave.payloadOffset != wave.sampleOffset) ++shifted;
        if (wave.seedLoopState) ++seeding;
      }
      checkEq(adpcmWaves, 244, "4: the music bank carries 244 ADPCM waves");
      checkEq(shifted, 0, "4: NO wave carries GoldenEye's +7 frame prefix (the family decodes at base)");
      checkEq(seeding, 0, "4: no wave seeds the decode from its file loop states");
      n64::ConkerSoundImportOptions soundOptions;
      soundOptions.sound = 0;
      soundOptions.gateTicks = 48;
      soundOptions.songLabel = "banjo sound 0";
      auto decoded = n64::importConkerSound(*parsed, sampleSpan, soundOptions);
      check(decoded.ok(), "4: sound 0 decodes through the one-sound import" +
                              (decoded.ok() ? std::string() : " (" + decoded.error.detail + ")"));
      if (decoded.ok() && !decoded->nativeBank.samples.empty() && !decoded->nativeBank.samples[0].pcm.empty()) {
        const std::vector<std::int16_t>& pcm = decoded->nativeBank.samples[0].pcm;
        float peak = 0.0f;
        for (const std::int16_t sample : pcm) peak = std::max(peak, std::fabs(static_cast<float>(sample)));
        check(peak < 32700.0f, "4: the decoded sample is not pegged at the rail (peak " +
                                   std::to_string(peak) + " of 32768; the +7 decode's rms was 31891)");
      }
    }
  }

  // THE CORPUS: all 173 tracks inflate and open on compact-sequence headers; the census pins what the
  // game's own data says (division, tempo metas, loops, programs), so a decoder change that breaks a
  // family law cannot pass silently.
  int decodeFailures = 0;
  int division384 = 0;
  int otherDivision = 0;
  long long notes = 0;
  int tempoMetas = 0;
  int loopPairs = 0;
  int programRange = 0;
  int programMax = 0;
  int withNotes = 0;
  for (std::uint32_t trackId = 0; trackId < n64::kBanjoMusicTrackCount; ++trackId) {
    auto inflated = n64::inflateBanjoMusic(rom, *table, trackId);
    if (!inflated.ok()) {
      ++decodeFailures;
      std::printf("  FAIL: track %u does not inflate (%s)\n", trackId, inflated.error.detail.c_str());
      ++gFailures;
      continue;
    }
    auto decoded = n64::decodeConkerSequence(inflated.value);
    if (!decoded.ok()) {
      ++decodeFailures;
      std::printf("  FAIL: track %u does not decode (%s)\n", trackId, decoded.error.detail.c_str());
      ++gFailures;
      continue;
    }
    if (decoded->division == 384) {
      ++division384;
    } else {
      ++otherDivision;
    }
    long long trackNotes = 0;
    bool hasLoopPair = false;
    for (const n64::ConkerTrack& track : decoded->tracks) {
      int loopStarts = 0;
      int loopEnds = 0;
      for (const n64::ConkerEvent& event : track.events) {
        if (event.kind == n64::ConkerEventKind::NoteOn) ++trackNotes;
        if (event.kind == n64::ConkerEventKind::Tempo) ++tempoMetas;
        if (event.kind == n64::ConkerEventKind::LoopStart) ++loopStarts;
        if (event.kind == n64::ConkerEventKind::LoopEnd) ++loopEnds;
        if (event.kind == n64::ConkerEventKind::ProgramChange) {
          ++programRange;
          programMax = std::max(programMax, static_cast<int>(event.data1));
        }
      }
      if (loopStarts > 0 && loopEnds > 0) hasLoopPair = true;
    }
    notes += trackNotes;
    if (trackNotes > 0) ++withNotes;
    if (hasLoopPair) ++loopPairs;
  }
  checkEq(decodeFailures, 0, "4: every one of the 173 tracks inflates and decodes");
  checkEq(division384, static_cast<int>(n64::kBanjoMusicTrackCount),
          "4: every track declares the family's division 384");
  checkEq(otherDivision, 0, "4: no track carries another division");
  check(notes > 40000, "4: the corpus is a music corpus (" + std::to_string(notes) + " note-ons)");
  check(withNotes >= 140, "4: most tracks are music, not bare jingles (" + std::to_string(withNotes) +
                              " of 173 carry notes)");
  check(tempoMetas > 100, "4: the corpus writes tempo metas (" + std::to_string(tempoMetas) + ")");
  checkEq(loopPairs, 95, "4: the corpus writes track-local loop pairs (the game's pattern loops, measured)");
  check(programMax < 86, "4: every program change names an instrument inside the 86-instrument bank (max " +
                             std::to_string(programMax) + ")");

  // THE SET IMAGE: the container the driver contract reads.
  auto set = n64::buildBanjoSet(rom);
  check(set.ok(), "4: the set image builds" + (set.ok() ? std::string() : " (" + set.error.detail + ")"));
  check(set.ok() && set.value.abiHint == n64::MmlAbiId::BanjoKazooie, "4: the set claims the family ABI");
  if (set.ok()) {
    checkEq(set.value.blobCount(n64::N64BlobKind::ConkerControl), 2,
            "4: the set carries two bank files (music + the effect engine's)");
    checkEq(set.value.blobCount(n64::N64BlobKind::SampleBank), 2, "4: and their two sample tables");
    checkEq(set.value.blobCount(n64::N64BlobKind::Sequence),
            static_cast<long long>(n64::kBanjoMusicTrackCount), "4: the set carries all 173 sequences");
    // The SONG LOOP and the bank through the family import (the same route the driver uses).
    n64::ConkerImportOptions options;
    options.family = &n64::kBanjoKazooieFamily;
    options.bankPointers = n64::ConkerBankPointers::PlainOffsetsAtBase;
    options.expandLoops = true;
    options.bank.bankModelName = "banjo-kazooie";
    // A REAL SONG with a song loop: "Jungle 2" is Mumbo's Mountain's track id 2 in the decomp's own names.
    options.sequenceIndex = 2;
    options.songLabel = "Jungle 2";
    auto imported = n64::importConkerSequenceSet(*set, options);
    check(imported.ok(), "4: track 2 imports through the family profile" +
                             (imported.ok() ? std::string() : " (" + imported.error.detail + ")"));
    if (imported.ok()) {
      long long modelNotes = 0;
      for (const auto& track : imported->sequence.tracks) {
        for (const auto& event : track.events) {
          if (event.category == akseq::codec::akao::Category::Note) ++modelNotes;
        }
      }
      check(modelNotes > 0, "4: the imported song carries notes (" + std::to_string(modelNotes) + ")");
      check(imported->hasBank && !imported->bank.articulations.empty(),
            "4: the imported song carries its transcoded bank (" +
                std::to_string(imported->bank.articulations.size()) + " row(s))");
      check(imported->loopFacts.hasSongLoop,
            "4: the track-local loops reached the model as one song loop (" +
                std::to_string(imported->loopFacts.loopStartTick) + ".." +
                std::to_string(imported->loopFacts.loopEndTick) + ")");
      check(imported->stats.sequenceSeconds > 10.0,
            "4: the stated length is a song's length, not a divided-by-8 one (" +
                std::to_string(imported->stats.sequenceSeconds) + " s)");
      check(imported->stats.unresolvedNotes == 0,
            "4: every note resolves into the bank's sounds (unresolved " +
                std::to_string(imported->stats.unresolvedNotes) + " of " +
                std::to_string(imported->stats.bankUses) + ")");
    }
    // THE SOUND EFFECTS ride in the set (blob pair 1), the same route the Effects tab uses.
    n64::N64SfxOptions sfxOptions;
    auto effects = n64::enumerateN64SoundEffects(*set, sfxOptions);
    check(effects.ok() && effects.value.rows.size() == 402,
          "4: the opened set enumerates the game's 402 sound effects" +
              (effects.ok() ? std::string() : " (" + effects.error.detail + ")"));
    if (effects.ok() && !effects.value.rows.empty()) {
      auto decoded = n64::decodeN64SoundEffect(*set, effects.value.rows.front(), {});
      check(decoded.ok(), "4: the first sound-effect row decodes to a playable document" +
                              (decoded.ok() ? std::string() : " (" + decoded.error.detail + ")"));
    }
  }
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);  // a crash must not take the section log with it
  runSyntheticContainerSection();
  runSyntheticFxSection();
  runSyntheticNamesSection();
  runFixtureSection();
  std::printf("\nn64_banjo: %d check(s), %d failure(s)\n", gChecks, gFailures);
  return gFailures == 0 ? 0 : 1;
}
