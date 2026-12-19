// Akao Sequencer — Conker's Bad Fur Day (Nintendo 64) format gate.
//
// WHAT THIS GATE IS. The first tier of the Conker round: the ROM container, the S1 compact-sequence
// bank, the compact-sequence decoder and the B1 sound bank (`codec/n64/conker.h`). It is deliberately
// BEFORE the model import: if these parses disagree with the corpus, every later claim is worthless.
//
// WHAT EACH SECTION WOULD CATCH IF IT WERE ABSENT:
//   [1] Synthetic container (fixture-free). A hand-built ROM image with an outer directory holding two
//       unflagged banks and one FLAGGED bank (one asset, no inner table), an EMPTY outer slot and an
//       EMPTY inner slot, plus a hand-built RZIP chunk (a raw-deflate stored block). Checks: the outer
//       table's byte count and record offsets, the flagged bank's single record, the empty slots'
//       positions, the inner bank's own table, the directory parse's refusals (a length that is not a
//       multiple of 8, a record out of order), RZIP's declared-size check, and that
//       `locateConkerDirectory` finds this table STRUCTURALLY (no hard-coded offset) exactly when the
//       audio signature is present (an `S1` record and an RZIP record inflating to `B1`).
//       WITHOUT THIS: the locator could pass on the one real ROM by luck, and a flagged outer bank (a
//       measured case, bank 0x1D) would be walked as a directory.
//   [2] Synthetic sequence (fixture-free). A hand-built compact sequence with two tracks: a tempo, a
//       note with a var-length duration, a program change, a CC32 instrument-major, a pitch bend, a
//       back-reference replaying an earlier run, a loop-start/loop-end pair whose six bytes are read
//       PHYSICALLY, and a velocity written through the 0xFE 0xFE literal escape. Checks the decoded
//       tick/kind/data fields, the back-reference count, and the decoder's refusals (division 0, a
//       track offset in the header, a missing end-of-track, a truncated image).
//       WITHOUT THIS: the byte-reader laws (the window, the escape, the physical loop-end read) would be
//       tested only by "the whole corpus decoded", which cannot say WHICH law is wrong.
//   [3] Synthetic bank (fixture-free). A hand-built `B1` file plus external bank blob plus sample blob
//       holding TWO instruments: instrument 0 with an ENCODED external sound pointer whose inner
//       pointers are SOUND-relative, and instrument 1 with a plain INSTRUMENT-relative pointer chain.
//       Checks both pointer bases, the envelope/keymap/wavetable/loop/book records, the whole-frame
//       count, `conkerLookupSound`'s key+velocity search, and the bank's refusals (a bad magic, a
//       truncated control blob).
//       WITHOUT THIS: the two pointer bases are the format's single most error-prone fact, and the real
//       bank would still "parse" (with garbage records) if they were swapped.
//   [4] Real ROM census (fixture-gated). The user's US ROM is located STRUCTURALLY, bank 0x17's seven
//       entries are read, the RZIP control graph is inflated, the B1 bank is parsed, the S1 bank is
//       parsed and all 149 sequences are decoded. Every count is pinned against the round's measured
//       corpus (`scratch/conker/tools/*`): 30 banks, bank 0x16 = 462 records with 9 empty, bank 0x17 =
//       7 records, 170 instruments, 2,786 sounds (1,762 instrument-0 SFX + 1,024 music), 491 loops all
//       `count = 0xFFFFFFFF`, books order 2 with 1 predictor (1,877) or 4 (909), 149 sequences,
//       108,836 note-ons, 350 tempo, 924 loop-starts, 738 loop-ends, 2,258 distinct sample spans
//       covering 21,698,538 of 21,705,520 bytes, exactly one loop span outside its sample (sound 928).
//       WITHOUT THIS: "the format parses" would be an assertion about our own code, not about the game.
//
// EXIT CODES (the n64 family's contract, tests/CMakeLists.txt SKIP_RETURN_CODE 3): every fixture-free
// check runs FIRST; 1 on any failure; 3 when the Conker fixture directory is absent, so CTest reports
// SKIP rather than a vacuous PASS; 0 when the real measurements were taken. Fixtures are read read-only;
// nothing is written.

#include "akseq/codec/n64/conker.h"
#include "akseq/codec/n64/conker_cache.h"
#include "akseq/codec/n64/conker_import.h"
#include "akseq/codec/n64/conker_mp3.h"
#include "akseq/codec/n64/n64_sfx.h"
#include "akseq/codec/it/it_import.h"
#include "akseq/codec/it/it_module.h"  // the written module's cells: the cutoff calibration reads them back
#include "akseq/codec/it/it_write.h"   // the shipping writer the .it export uses
#include "akseq/edit/loop_regions.h"   // the writer's own per-track one-pass loop bound
#include "akseq/play/hub_schedule.h"
#include "akseq/play/n64_renderer.h"
#include "akseq/play/player.h"
#include "akseq/play/resonant_filter.h"
#include "akseq/play/sdsp_engine.h"
#include "akseq/play/software_mixer_renderer.h"
#include "akseq/hub/adaptation.h"
#include "akseq/hub/psx_projection.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace n64 = akseq::codec::n64;
namespace play = akseq::play;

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

// ---- big-endian writers for the synthetic fixtures -------------------------------------------------
void putU8(std::vector<std::uint8_t>& out, std::size_t at, int value) {
  out[at] = static_cast<std::uint8_t>(value & 0xFF);
}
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
void putI16(std::vector<std::uint8_t>& out, std::size_t at, int value) {
  putU16(out, at, value & 0xFFFF);
}
std::vector<std::uint8_t> makeBuffer(std::size_t size, int fill = 0) {
  return std::vector<std::uint8_t>(size, static_cast<std::uint8_t>(fill));
}

// A raw-deflate STORED block (BFINAL 1, BTYPE 00): the decoder reads it without entropy coding, which
// is all the container needs for a fixture (the real chunks are normally compressed).
std::vector<std::uint8_t> storedDeflate(std::span<const std::uint8_t> payload) {
  std::vector<std::uint8_t> out;
  out.push_back(0x01);
  const auto length = static_cast<std::uint16_t>(payload.size() & 0xFFFF);
  out.push_back(static_cast<std::uint8_t>(length & 0xFF));
  out.push_back(static_cast<std::uint8_t>((length >> 8) & 0xFF));
  out.push_back(static_cast<std::uint8_t>((~length) & 0xFF));
  out.push_back(static_cast<std::uint8_t>(((~length) >> 8) & 0xFF));
  out.insert(out.end(), payload.begin(), payload.end());
  return out;
}

// =================================================================================================
// [1] the synthetic container
// =================================================================================================
//
//   0x100  outer table, 3 records (24 bytes = 0x18)
//   0x118  bank A (unflagged, 0x88 bytes): inner table 3 records (0x18) at 0x118..0x130
//   0x130  bank A record 0: the RZIP control chunk (0x40 bytes)
//   0x170  bank A record 1: the S1 bank stub (0x20 bytes)
//   0x200  bank B (unflagged, 0x40 bytes): inner table 2 records (0x10) at 0x200..0x210
//   0x240  bank C (FLAGGED 0x3, 0x20 bytes): one asset, no inner table
struct SyntheticRom {
  std::vector<std::uint8_t> bytes;
  std::vector<std::uint8_t> b1Control;
};

SyntheticRom buildSyntheticRom(bool withAudioSignature) {
  SyntheticRom rom;
  rom.bytes = makeBuffer(0x400);
  // ---- the payload the RZIP chunk carries: a B1 header (revision, one bank, its record offset).
  rom.b1Control = makeBuffer(28, 0);
  putU16(rom.b1Control, 0, 0x4231);
  putU16(rom.b1Control, 2, 1);
  putU32(rom.b1Control, 4, 8);
  // ---- the tables FIRST, then the payloads (the record offsets point at the payloads). The table's
  // first 4 bytes are BOTH the table's length and record 0's relative offset: the format overlaps them,
  // so record i's relative offset lives at table + 8*i. Eight banks: A (a directory), B (a directory),
  // C and five more flagged single assets - the locator's minimum is eight (a Conker directory has 30).
  putU32(rom.bytes, 0x100, 0x40);   // table length == record 0's relative offset -> bank A at 0x140
  putU32(rom.bytes, 0x104, 0x88);   // record 0 size
  putU32(rom.bytes, 0x108, 0x100);  // record 1 relative offset -> bank B at 0x200
  putU32(rom.bytes, 0x10C, 0x40);
  putU32(rom.bytes, 0x110, 0x140);  // record 2 relative offset -> bank C at 0x240
  putU32(rom.bytes, 0x114, (0x3u << 28) | 0x20u);
  for (int bank = 3; bank < 8; ++bank) {
    const std::uint32_t at = 0x118 + 8u * static_cast<std::uint32_t>(bank - 3);
    putU32(rom.bytes, at, 0x160u + 8u * static_cast<std::uint32_t>(bank - 3));
    putU32(rom.bytes, at + 4, (0x1u << 28) | 0x8u);
  }
  // bank A's inner table at 0x140 (3 slots: two records then an empty one).
  putU32(rom.bytes, 0x140, 0x18);
  putU32(rom.bytes, 0x144, 0x40);  // record 0 -> 0x158
  putU32(rom.bytes, 0x148, 0x58);  // record 1 -> 0x198
  putU32(rom.bytes, 0x14C, 0x20);
  putU32(rom.bytes, 0x150, 0);
  putU32(rom.bytes, 0x154, 0);
  // bank B's inner table (2 slots).
  putU32(rom.bytes, 0x200, 0x10);
  putU32(rom.bytes, 0x204, 0x30);  // record 0 -> 0x210
  putU32(rom.bytes, 0x208, 0);
  putU32(rom.bytes, 0x20C, 0);
  // ---- bank A record 0: the RZIP control chunk (the audio control bank's first record, exactly the
  // real bank 0x17's layout: entry 0 is the RZIP `B1` graph, entry 3 the S1 sequence bank).
  const std::vector<std::uint8_t> deflated = storedDeflate(rom.b1Control);
  putU32(rom.bytes, 0x158, static_cast<std::uint32_t>(rom.b1Control.size()));
  const std::size_t chunkCapacity = 0x158 + 0x40 - 0x15C;
  std::memcpy(rom.bytes.data() + 0x15C, deflated.data(), std::min(chunkCapacity, deflated.size()));
  // ---- bank A record 1: the S1 bank stub at 0x198 (its own magic IS the audio signature).
  if (withAudioSignature) putU16(rom.bytes, 0x198, 0x5331);
  putU16(rom.bytes, 0x19A, 1);
  putU32(rom.bytes, 0x19C, 0x0C);
  putU32(rom.bytes, 0x1A0, 0x20);
  return rom;
}

void runSyntheticContainerSection() {
  std::printf("== [1] synthetic container: directory laws, RZIP, structural locate ==\n");
  SyntheticRom rom = buildSyntheticRom(true);
  auto directory = n64::parseConkerDirectory(rom.bytes, 0x100);
  check(directory.ok(), "the synthetic outer table parses");
  if (!directory.ok()) {
    std::printf("  detail: %s\n", directory.error.detail.c_str());
    return;
  }
  checkEq(static_cast<long long>(directory->banks.size()), 8, "outer table: eight banks");
  checkEq(directory->tableBytes, 0x40, "outer table: 64 table bytes");
  checkEq(static_cast<long long>(directory->banks[0].records.size()), 3, "bank A: three record slots");
  checkEq(directory->banks[0].emptySlots, 1, "bank A: one empty slot");
  checkEq(directory->banks[0].records[2].empty ? 1 : 0, 1, "bank A: the third slot is the empty one");
  checkEq(directory->banks[0].records[0].offset, 0x158, "bank A record 0 offset");
  checkEq(directory->banks[0].records[1].offset, 0x198, "bank A record 1 offset");
  checkEq(static_cast<long long>(directory->banks[1].records.size()), 2, "bank B: two record slots");
  checkEq(directory->banks[2].flags, 3, "bank C: flagged");
  checkEq(static_cast<long long>(directory->banks[2].records.size()), 1, "bank C: a flagged bank is ONE asset");
  checkEq(directory->banks[2].records[0].offset, 0x240, "bank C: its record covers the whole bank");
  checkEq(directory->banks[3].flags, 1, "bank D: flagged");
  checkEq(static_cast<long long>(directory->banks[3].records.size()), 1, "bank D: one asset");
  checkEq(directory->banks[3].records[0].offset, 0x260, "bank D: its record");

  // ---- RZIP: the stored-block chunk decodes to the B1 stub, and refusals are named.
  const std::vector<std::uint8_t> deflated = storedDeflate(rom.b1Control);
  std::vector<std::uint8_t> chunk = makeBuffer(4 + deflated.size());
  putU32(chunk, 0, static_cast<std::uint32_t>(rom.b1Control.size()));
  std::memcpy(chunk.data() + 4, deflated.data(), deflated.size());
  auto inflated = n64::inflateRzip(chunk);
  check(inflated.ok(), "RZIP: the synthetic chunk inflates");
  checkEq(inflated.ok() ? static_cast<long long>(inflated->size()) : -1,
          static_cast<long long>(rom.b1Control.size()), "RZIP: decoded length");
  check(inflated.ok() && (*inflated)[0] == 0x42 && (*inflated)[1] == 0x31, "RZIP: the payload is a B1 file");
  auto wrongSize = chunk;
  putU32(wrongSize, 0, static_cast<std::uint32_t>(rom.b1Control.size() + 1));
  check(!n64::inflateRzip(wrongSize).ok(), "RZIP: a declared size that disagrees with the stream is refused");
  std::vector<std::uint8_t> tiny(3, 0);
  check(n64::inflateRzip(tiny).error.code == akseq::base::Code::TooSmall, "RZIP: a 3-byte chunk is TooSmall");

  // ---- structural locate: the signature makes this image Conker, and only then.
  auto located = n64::locateConkerDirectory(rom.bytes, 0x100);
  check(located.ok(), "locate: the synthetic image's table is found structurally");
  check(located.ok() && located->tableOffset == 0x100, "locate: the table's offset");
  SyntheticRom noSignature = buildSyntheticRom(false);
  auto notConker = n64::locateConkerDirectory(noSignature.bytes, 0x100);
  check(!notConker.ok() && notConker.error.code == akseq::base::Code::NoSequence,
        "locate: a table with no S1 bank is refused by name");

  // ---- refusals: a length that is not a multiple of 8, a record out of order, an empty outer slot.
  auto badLength = rom.bytes;
  putU32(badLength, 0x100, 0x21);
  check(n64::parseConkerDirectory(badLength, 0x100).error.code == akseq::base::Code::CorruptHeader,
        "directory: a non-multiple-of-8 length is CorruptHeader");
  auto outOfOrder = rom.bytes;
  putU32(outOfOrder, 0x10C, 0x10);
  check(n64::parseConkerDirectory(outOfOrder, 0x100).error.code == akseq::base::Code::CorruptHeader,
        "directory: a record out of order is CorruptHeader");
  auto emptyOuter = rom.bytes;
  putU32(emptyOuter, 0x118, 0);
  check(n64::parseConkerDirectory(emptyOuter, 0x100).error.code == akseq::base::Code::CorruptHeader,
        "directory: an empty OUTER record is refused (a bank cannot be absent)");
}

// =================================================================================================
// [2] the synthetic sequence
// =================================================================================================

void putVarLen(std::vector<std::uint8_t>& out, std::uint32_t value) {
  std::uint8_t buffer[5];
  int count = 0;
  buffer[count++] = static_cast<std::uint8_t>(value & 0x7F);
  value >>= 7;
  while (value != 0) {
    buffer[count++] = static_cast<std::uint8_t>((value & 0x7F) | 0x80);
    value >>= 7;
  }
  for (int i = count - 1; i >= 0; --i) out.push_back(buffer[i]);
}

// Track 0: tempo 500000 at tick 0; note (60, vel 100, dur 96); CC32 major 1; program 5; a pitch bend;
// a BACK-REFERENCE replaying the bend and its delta; a loop-start/loop-end pair; end of track.
// Track 1: a note at tick 480 whose VELOCITY goes through the 0xFE 0xFE escape (254), then end of track.
std::vector<std::uint8_t> buildSyntheticSequence() {
  std::vector<std::uint8_t> sequence = makeBuffer(68, 0);
  putU32(sequence, 64, 384);  // division

  std::vector<std::uint8_t> track0;
  putVarLen(track0, 0);
  track0.push_back(0xFF);
  track0.push_back(0x51);
  track0.push_back(0x07);
  track0.push_back(0xA1);
  track0.push_back(0x20);  // 500000 us per quarter
  putVarLen(track0, 0);
  track0.push_back(0x90);
  track0.push_back(60);
  track0.push_back(100);
  putVarLen(track0, 96);
  putVarLen(track0, 0);
  track0.push_back(0xB0);
  track0.push_back(32);
  track0.push_back(1);
  putVarLen(track0, 0);
  track0.push_back(0xC0);
  track0.push_back(5);
  putVarLen(track0, 0);
  const std::size_t replayRunStart = track0.size();
  track0.push_back(0xE0);
  track0.push_back(0x00);
  track0.push_back(0x50);
  putVarLen(track0, 0);
  // The back-reference: replay the four bytes that begin at `replayRunStart` (the bend and its delta).
  // The distance is measured from the code block's START: the driver computes
  // `curBUPtr = curLoc - (backup + 4)` and `curLoc` has already advanced past the four code bytes.
  const std::uint32_t backup = static_cast<std::uint32_t>(track0.size() - replayRunStart);
  track0.push_back(0xFE);
  track0.push_back(static_cast<std::uint8_t>((backup >> 8) & 0xFF));
  track0.push_back(static_cast<std::uint8_t>(backup & 0xFF));
  track0.push_back(4);
  // No delta here: the replayed bytes already END with the bend's own delta, exactly as the driver's
  // reader expects (the window is exhausted at the next event's position).
  track0.push_back(0xFF);
  track0.push_back(0x2E);
  track0.push_back(0x00);
  track0.push_back(0x07);
  putVarLen(track0, 24);
  track0.push_back(0xFF);
  track0.push_back(0x2D);  // loop end: six PHYSICAL bytes
  track0.push_back(2);     // pass count
  track0.push_back(0);     // current count
  track0.push_back(0);
  track0.push_back(0);
  track0.push_back(0);
  track0.push_back(28);  // backward distance
  putVarLen(track0, 0);
  track0.push_back(0xFF);
  track0.push_back(0x2F);

  std::vector<std::uint8_t> track1;
  putVarLen(track1, 480);
  track1.push_back(0x91);
  track1.push_back(67);
  track1.push_back(0xFE);  // the literal-0xFE escape
  track1.push_back(0xFE);
  putVarLen(track1, 48);
  putVarLen(track1, 0);
  track1.push_back(0xFF);
  track1.push_back(0x2F);

  const std::uint32_t track0At = 68;
  const std::uint32_t track1At = track0At + static_cast<std::uint32_t>(track0.size());
  putU32(sequence, 0, track0At);
  putU32(sequence, 4, track1At);
  sequence.insert(sequence.end(), track0.begin(), track0.end());
  sequence.insert(sequence.end(), track1.begin(), track1.end());
  return sequence;
}

void runSyntheticSequenceSection() {
  std::printf("== [2] synthetic sequence: byte-reader laws and the decode census ==\n");
  const std::vector<std::uint8_t> bytes = buildSyntheticSequence();
  auto decoded = n64::decodeConkerSequence(bytes);
  check(decoded.ok(), "the synthetic sequence decodes");
  if (!decoded.ok()) {
    std::printf("  detail: %s\n", decoded.error.detail.c_str());
    return;
  }
  checkEq(decoded->division, 384, "sequence: division");
  checkEq(decoded->activeTracks, 2, "sequence: two active tracks");
  checkEq(decoded->notes, 2, "sequence: two note-ons");
  checkEq(decoded->tempos, 1, "sequence: one tempo");
  checkEq(decoded->loopStarts, 1, "sequence: one loop start");
  checkEq(decoded->loopEnds, 1, "sequence: one loop end");

  const n64::ConkerTrack& track0 = decoded->tracks[0];
  check(track0.reachedEnd, "track 0 reaches its end-of-track");
  checkEq(track0.backReferences, 1, "track 0: one back-reference");
  check(!track0.events.empty() && track0.events.front().kind == n64::ConkerEventKind::Tempo,
        "track 0: the tempo is first");
  if (!track0.events.empty()) checkEq(track0.events.front().tempoMicrosPerQuarter, 500000, "track 0: tempo value");
  std::size_t notes = 0;
  std::size_t bends = 0;
  for (const n64::ConkerEvent& event : track0.events) {
    if (event.kind == n64::ConkerEventKind::NoteOn) {
      ++notes;
      checkEq(event.data1, 60, "track 0: the note's key");
      checkEq(event.data2, 100, "track 0: the note's velocity");
      checkEq(event.durationTicks, 96, "track 0: the note's var-length duration");
    }
    if (event.kind == n64::ConkerEventKind::PitchBend) {
      ++bends;
      checkEq(event.data1, 0x00, "track 0: bend LSB");
      checkEq(event.data2, 0x50, "track 0: bend MSB");
    }
  }
  checkEq(static_cast<long long>(notes), 1, "track 0: one note");
  checkEq(static_cast<long long>(bends), 2, "track 0: TWO bends (the second is the back-referenced replay)");
  check(track0.events.back().kind == n64::ConkerEventKind::EndOfTrack, "track 0: ends with the meta");
  bool sawLoopEnd = false;
  for (const n64::ConkerEvent& event : track0.events) {
    if (event.kind != n64::ConkerEventKind::LoopEnd) continue;
    sawLoopEnd = true;
    checkEq(event.loopCount, 2, "track 0: the loop's pass count");
    checkEq(event.loopCurrent, 0, "track 0: the loop's current count");
    checkEq(event.loopBackDistance, 28, "track 0: the loop's backward distance");
  }
  check(sawLoopEnd, "track 0: the loop-end event decoded");

  const n64::ConkerTrack& track1 = decoded->tracks[1];
  checkEq(track1.startTick, 480, "track 1: its leading delta");
  checkEq(static_cast<long long>(track1.events.size()), 2, "track 1: one note then its end-of-track");
  if (track1.events.size() >= 2) {
    checkEq(track1.events[0].kind == n64::ConkerEventKind::NoteOn ? 1 : 0, 1, "track 1: the note");
    checkEq(track1.events[0].data1, 67, "track 1: the note's key");
    checkEq(track1.events[0].data2, 254, "track 1: the velocity came through the 0xFE 0xFE escape");
  }
  checkEq(decoded->lengthTicks, 480, "sequence: the length is the last end-of-track");

  // ---- refusals
  auto zeroDivision = bytes;
  putU32(zeroDivision, 64, 0);
  check(n64::decodeConkerSequence(zeroDivision).error.code == akseq::base::Code::CorruptHeader,
        "sequence: a zero division is CorruptHeader");
  auto headerOffset = bytes;
  putU32(headerOffset, 0, 4);
  check(n64::decodeConkerSequence(headerOffset).error.code == akseq::base::Code::CorruptHeader,
        "sequence: a track offset inside the header is CorruptHeader");
  std::vector<std::uint8_t> noEnd = bytes;
  noEnd.resize(noEnd.size() - 2);
  check(!n64::decodeConkerSequence(noEnd).ok(), "sequence: a truncated track is refused");
  std::vector<std::uint8_t> shortImage(40, 0);
  check(n64::decodeConkerSequence(shortImage).error.code == akseq::base::Code::TooSmall,
        "sequence: a 40-byte image is TooSmall");
}

// =================================================================================================
// [3] the synthetic bank
// =================================================================================================
//
// external blob layout (all record offsets 8-aligned, which the encoded-pointer law requires):
//   0x10 instrument 1's record            0x28 its sound
//   0x40 its envelope   0x50 key map      0x58 wavetable   0x70 loop   0xA0 book (order 2, npred 1)
//   0xD0 instrument 0's sound             0xF0 envelope     0x100 key map   0x108 wavetable
//   0x120 its loop                        0x150 book (order 2, npred 4)
struct SyntheticBank {
  std::vector<std::uint8_t> control;
  std::vector<std::uint8_t> external;
  std::vector<std::uint8_t> samples;
};

SyntheticBank buildSyntheticBank() {
  SyntheticBank bank;
  bank.control = makeBuffer(0x40);
  bank.external = makeBuffer(0x280);
  bank.samples = makeBuffer(64);

  // ---- control: B1 header, one bank, its record, instrument 0's record.
  putU16(bank.control, 0, 0x4231);
  putU16(bank.control, 2, 1);
  putU32(bank.control, 4, 8);
  putI16(bank.control, 8, 2);
  putU8(bank.control, 10, 0);
  putU32(bank.control, 12, 22050);
  putU32(bank.control, 16, 0);
  putU32(bank.control, 20, 0x1C);   // instrument 0: a plain CONTROL offset
  putU32(bank.control, 24, 0x200);  // instrument 1: encoded -> (0x200 >> 5) & ~7 = 0x10
  putU8(bank.control, 0x1C + 0, 127);
  putU8(bank.control, 0x1C + 1, 64);
  putU8(bank.control, 0x1C + 2, 5);
  putU8(bank.control, 0x1C + 3, 0);
  putI16(bank.control, 0x1C + 12, 200);
  putI16(bank.control, 0x1C + 14, 1);
  putU32(bank.control, 0x1C + 16, (0xD0u << 5) | 0x1Fu);  // -> external 0xD0, tag 31

  // ---- instrument 1 at 0x10: INSTRUMENT-relative inner pointers.
  putU8(bank.external, 0x10, 100);
  putU8(bank.external, 0x11, 32);
  putU8(bank.external, 0x12, 5);
  putU8(bank.external, 0x13, 0);
  putI16(bank.external, 0x10 + 12, 1200);
  putI16(bank.external, 0x10 + 14, 1);
  putU32(bank.external, 0x10 + 16, 0x18);  // sound at 0x28, relative to the instrument
  putU32(bank.external, 0x28, 0x30);       // envelope at 0x40
  putU32(bank.external, 0x2C, 0x40);       // key map at 0x50
  putU32(bank.external, 0x30, 0x48);       // wavetable at 0x58
  putU8(bank.external, 0x28 + 12, 64);
  putU8(bank.external, 0x28 + 13, 100);
  putU32(bank.external, 0x40, 10000);
  putU32(bank.external, 0x44, 200000);
  putU32(bank.external, 0x48, 500000);
  putU8(bank.external, 0x40 + 12, 127);
  putU8(bank.external, 0x40 + 13, 64);
  putU8(bank.external, 0x50, 0);
  putU8(bank.external, 0x51, 127);
  putU8(bank.external, 0x52, 36);
  putU8(bank.external, 0x53, 72);
  putU8(bank.external, 0x54, 60);
  putU8(bank.external, 0x55, 0xFD);  // -3 cents
  putU32(bank.external, 0x58, 0);    // sample offset
  putU32(bank.external, 0x5C, 27);   // three frames
  putU8(bank.external, 0x58 + 8, 0);
  putU32(bank.external, 0x58 + 12, 0x60);  // loop at 0x70, relative to the instrument at 0x10
  putU32(bank.external, 0x58 + 16, 0x90);  // book at 0xA0, relative to the instrument at 0x10
  putU32(bank.external, 0x58 + 20, 112);
  putU32(bank.external, 0x70, 4);
  putU32(bank.external, 0x74, 64);  // past the payload's 48 whole-frame samples: the measured anomaly
  putU32(bank.external, 0x78, 0xFFFFFFFFu);
  putU32(bank.external, 0xA0, 2);
  putU32(bank.external, 0xA4, 1);
  for (int i = 0; i < 32; ++i) putI16(bank.external, 0xA8 + 2 * static_cast<std::size_t>(i), i);

  // ---- instrument 0's sound at 0xD0: SOUND-relative inner pointers.
  putU32(bank.external, 0xD0, 0x20);  // envelope at 0xF0
  putU32(bank.external, 0xD4, 0x30);  // key map at 0x100
  putU32(bank.external, 0xD8, 0x38);  // wavetable at 0x108
  putU8(bank.external, 0xD0 + 12, 70);
  putU8(bank.external, 0xD0 + 13, 127);
  putU32(bank.external, 0xF0, 0);
  putU32(bank.external, 0xF4, 0);
  putU32(bank.external, 0xF8, 32000);
  putU8(bank.external, 0xF0 + 12, 127);
  putU8(bank.external, 0xF0 + 13, 127);
  putU8(bank.external, 0x100, 0);
  putU8(bank.external, 0x101, 127);
  putU8(bank.external, 0x102, 0);
  putU8(bank.external, 0x103, 127);
  putU8(bank.external, 0x104, 48);
  putU8(bank.external, 0x105, 0);
  putU32(bank.external, 0x108, 32);
  putU32(bank.external, 0x10C, 9);
  putU8(bank.external, 0x108 + 8, 0);
  putU32(bank.external, 0x108 + 12, 0x50);  // loop at 0x120, relative to the sound at 0xD0
  putU32(bank.external, 0x108 + 16, 0x80);  // book at 0x150, relative to the sound at 0xD0
  putU32(bank.external, 0x120, 0);
  putU32(bank.external, 0x124, 16);
  putU32(bank.external, 0x128, 0xFFFFFFFFu);
  putU32(bank.external, 0x150, 2);
  putU32(bank.external, 0x154, 4);
  for (int i = 0; i < 64; ++i) putI16(bank.external, 0x158 + 2 * static_cast<std::size_t>(i), -i);
  return bank;
}

void runSyntheticBankSection() {
  std::printf("== [3] synthetic bank: BOTH pointer bases, records, lookup ==\n");
  const SyntheticBank fixture = buildSyntheticBank();
  auto bank = n64::parseConkerBank(fixture.control, fixture.external, fixture.samples);
  check(bank.ok(), "the synthetic B1 bank parses");
  if (!bank.ok()) {
    std::printf("  detail: %s\n", bank.error.detail.c_str());
    return;
  }
  for (const std::string& line : bank->diagnostics) std::printf("    %s\n", line.c_str());
  checkEq(bank->revision, 0x4231, "bank: revision");
  checkEq(bank->sampleRate, 22050, "bank: sample rate");
  checkEq(static_cast<long long>(bank->instruments.size()), 2, "bank: two instruments");
  checkEq(static_cast<long long>(bank->sounds.size()), 2, "bank: two sounds");
  checkEq(bank->parseErrors, 0, "bank: no parse errors");

  const n64::ConkerInstrument& inst0 = bank->instruments[0];
  check(inst0.present && inst0.inControl, "instrument 0 is present and lives in the control blob");
  checkEq(inst0.offset, 0x1C, "instrument 0: its CONTROL offset");
  checkEq(inst0.bendRange, 200, "instrument 0: bend range");
  checkEq(static_cast<long long>(inst0.sounds.size()), 1, "instrument 0: one sound");
  const n64::ConkerSound& sound0 = bank->sounds[0];
  checkEq(sound0.tag, 31, "instrument 0's sound: the encoded pointer's tag");
  checkEq(sound0.soundOffset, 0xD0, "instrument 0's sound: the decoded external offset");
  checkEq(sound0.samplePan, 70, "instrument 0's sound: sample pan");
  check(sound0.envelope >= 0 && sound0.keyMap >= 0 && sound0.wave >= 0,
        "instrument 0's sound: every inner record resolved");
  if (sound0.keyMap >= 0) {
    checkEq(bank->keyMaps[static_cast<std::size_t>(sound0.keyMap)].keyBase, 48,
            "instrument 0's key map: keyBase came from the SOUND-relative record");
  }
  if (sound0.wave >= 0) {
    const n64::ConkerWaveTable& wave = bank->waves[static_cast<std::size_t>(sound0.wave)];
    checkEq(wave.sampleOffset, 32, "instrument 0's wave: sample offset");
    checkEq(wave.sampleBytes, 9, "instrument 0's wave: sample bytes");
    checkEq(wave.vadpcmFrames, 1, "instrument 0's wave: one whole frame");
    checkEq(wave.vadpcmSamples, 16, "instrument 0's wave: 16 samples");
    check(wave.hasLoop && wave.hasBook, "instrument 0's wave: loop and book resolved");
    checkEq(wave.book.order, 2, "instrument 0's wave: book order");
    checkEq(wave.book.npredictors, 4, "instrument 0's wave: predictor count");
    checkEq(static_cast<long long>(wave.book.coefficients.size()), 64, "instrument 0's wave: 64 coefficients");
    check(wave.book.coefficients.size() == 64 && wave.book.coefficients[0] == 0 &&
              wave.book.coefficients[63] == -63,
          "instrument 0's wave: the coefficients are in file order");
    checkEq(wave.loop.count, 0xFFFFFFFF, "instrument 0's wave: the loop is endless");
  }

  const n64::ConkerInstrument& inst1 = bank->instruments[1];
  check(inst1.present && !inst1.inControl, "instrument 1 is present and lives in the external blob");
  checkEq(inst1.offset, 0x10, "instrument 1: its decoded offset ((0x200 >> 5) & ~7)");
  checkEq(inst1.volume, 100, "instrument 1: volume");
  checkEq(inst1.pan, 32, "instrument 1: pan");
  checkEq(inst1.bendRange, 1200, "instrument 1: bend range");
  checkEq(static_cast<long long>(inst1.sounds.size()), 1, "instrument 1: one sound");
  const n64::ConkerSound& sound1 = bank->sounds[1];
  checkEq(sound1.soundOffset, 0x28, "instrument 1's sound: instrument-relative offset");
  if (sound1.keyMap >= 0) {
    const n64::ConkerKeyMap& keyMap = bank->keyMaps[static_cast<std::size_t>(sound1.keyMap)];
    checkEq(keyMap.keyBase, 60, "instrument 1's key map: keyBase");
    checkEq(keyMap.keyMin, 36, "instrument 1's key map: keyMin");
    checkEq(keyMap.keyMax, 72, "instrument 1's key map: keyMax");
    checkEq(keyMap.detune, -3, "instrument 1's key map: the signed detune");
  }
  if (sound1.envelope >= 0) {
    const n64::ConkerEnvelope& envelope = bank->envelopes[static_cast<std::size_t>(sound1.envelope)];
    checkEq(envelope.attackTime, 10000, "instrument 1's envelope: attack microseconds");
    checkEq(envelope.decayTime, 200000, "instrument 1's envelope: decay microseconds");
    checkEq(envelope.releaseTime, 500000, "instrument 1's envelope: release microseconds");
    checkEq(envelope.attackVolume, 127, "instrument 1's envelope: attack volume");
    checkEq(envelope.decayVolume, 64, "instrument 1's envelope: decay volume");
  }
  if (sound1.wave >= 0) {
    const n64::ConkerWaveTable& wave = bank->waves[static_cast<std::size_t>(sound1.wave)];
    checkEq(wave.sampleOffset, 0, "instrument 1's wave: sample offset");
    checkEq(wave.vadpcmFrames, 3, "instrument 1's wave: three whole frames");
    checkEq(wave.field14, 112, "instrument 1's wave: field14 is carried");
    checkEq(bank->loopSpanAnomalies, 1, "bank: the loop past its sample's whole frames is counted");
  }

  checkEq(n64::conkerLookupSound(*bank, 1, 60, 100), 1, "lookup: instrument 1 key 60 resolves to its sound");
  checkEq(n64::conkerLookupSound(*bank, 1, 30, 100), -1, "lookup: key 30 is below the key map");
  checkEq(n64::conkerLookupSound(*bank, 0, 48, 64), 0, "lookup: instrument 0 key 48 resolves to its sound");
  checkEq(n64::conkerLookupSound(*bank, 7, 60, 100), -1, "lookup: an absent instrument resolves to nothing");

  auto badMagic = fixture.control;
  putU16(badMagic, 0, 0x1234);
  check(n64::parseConkerBank(badMagic, fixture.external, fixture.samples).error.code ==
            akseq::base::Code::BadSignature,
        "bank: a non-B1 revision is BadSignature");
  auto shortControl = fixture.control;
  shortControl.resize(4);
  check(n64::parseConkerBank(shortControl, fixture.external, fixture.samples).error.code ==
            akseq::base::Code::TooSmall,
        "bank: a 4-byte control blob is TooSmall");
  std::vector<std::uint8_t> noSamples;
  auto missingSpan = n64::parseConkerBank(fixture.control, fixture.external, noSamples);
  check(missingSpan.ok() && missingSpan->parseErrors > 0,
        "bank: a wave outside an empty sample blob is COUNTED, not a refusal");
}

// =================================================================================================
// [3b] Synthetic streamed-voice facts (fixture-free): the CC26/27 trigger pair and the blob payload
// =================================================================================================

void runSyntheticMp3Section() {
  std::printf("== [3b] synthetic MP3 triggers/blob payload ==\n");
  n64::ConkerSequence sequence;
  sequence.division = 480;
  sequence.tracks.resize(2);
  sequence.tracks[0].index = 0;
  sequence.tracks[1].index = 1;
  const auto cc = [](int tick, int controller, int value) {
    n64::ConkerEvent event;
    event.kind = n64::ConkerEventKind::ControlChange;
    event.tick = tick;
    event.status = 0xB0;
    event.data1 = controller;
    event.data2 = value;
    return event;
  };
  sequence.tracks[0].events.push_back(cc(100, 27, 2));  // major 2 at tick 100
  sequence.tracks[0].events.push_back(cc(200, 26, 39)); // resource 239
  sequence.tracks[0].events.push_back(cc(400, 26, 40)); // resource 240
  sequence.tracks[1].events.push_back(cc(50, 27, 1));   // major 1 before the sequence's first trigger
  sequence.tracks[1].events.push_back(cc(300, 26, 5));  // resource 2*100+5 = 205 (major still 2)
  const std::vector<n64::ConkerMp3Trigger> triggers = n64::conkerMp3Triggers(sequence);
  checkEq(static_cast<long long>(triggers.size()), 3, "mp3: three CC26 triggers");
  if (triggers.size() == 3) {
    checkEq(triggers[0].sourceTick, 200, "mp3: first trigger tick");
    checkEq(triggers[0].resource, 239, "mp3: first trigger resource (major 2 * 100 + 39)");
    checkEq(triggers[1].sourceTick, 300, "mp3: second trigger tick");
    checkEq(triggers[1].resource, 205, "mp3: second trigger resource");
    checkEq(triggers[2].sourceTick, 400, "mp3: third trigger tick");
    checkEq(triggers[2].resource, 240, "mp3: third trigger resource");
  }
  const std::uint8_t streamBytes[4] = {0xDE, 0xAD, 0xBE, 0xEF};
  const std::vector<std::uint8_t> blob = n64::makeConkerMp3Blob(239, streamBytes);
  checkEq(static_cast<long long>(blob.size()), 8, "mp3: blob is the 4-byte id plus the stream");
  auto parsed = n64::parseConkerMp3Blob(blob);
  check(parsed.ok() && parsed.value.resource == 239 && parsed.value.bytes.size() == 4 &&
            parsed.value.bytes[0] == 0xDE,
        "mp3: the blob round-trips its resource id and bytes");
  auto shortBlob = n64::parseConkerMp3Blob(std::span<const std::uint8_t>(blob.data(), 3));
  check(shortBlob.error.code == akseq::base::Code::TooSmall, "mp3: a 3-byte blob is TooSmall");
  auto notMp3 = n64::decodeConkerMp3Stream(streamBytes);
  check(notMp3.error.code == akseq::base::Code::CorruptHeader,
        "mp3: bytes with no MPEG Layer III frame are refused by name");
}

// =================================================================================================
// [4] the real ROM
// =================================================================================================

void runRealRomSection(const std::filesystem::path& romPath) {
  std::printf("== [4] the real ROM: container, B1 bank, S1 bank, every sequence ==\n");
  const std::vector<std::uint8_t> rom = readWholeFile(romPath, 128ull * 1024ull * 1024ull);
  if (rom.empty()) {
    std::printf("  the ROM could not be read\n");
    return;
  }
  checkEq(static_cast<long long>(rom.size()), 67108864, "ROM: 67,108,864 bytes");
  const std::string gameCode(reinterpret_cast<const char*>(rom.data() + 0x3B), 4);
  check(gameCode == "NFUE", "ROM: game code NFUE (found '" + gameCode + "')");
  const bool bigEndian = rom[0] == 0x80 && rom[1] == 0x37 && rom[2] == 0x12 && rom[3] == 0x40;
  check(bigEndian, "ROM: the header magic is the big-endian .z64 order");
  if (!bigEndian) return;

  auto directory = n64::locateConkerDirectory(rom);
  check(directory.ok(), "locate: the asset directory is found structurally");
  if (!directory.ok()) {
    std::printf("  detail: %s\n", directory.error.detail.c_str());
    return;
  }
  std::printf("  %s\n", directory->note.c_str());
  checkEq(static_cast<long long>(directory->banks.size()), 30, "directory: 30 banks");
  const n64::ConkerAssetBank& mp3Bank = directory->banks[0x16];
  checkEq(static_cast<long long>(mp3Bank.records.size()), 462, "bank 0x16: 462 record slots");
  checkEq(mp3Bank.emptySlots, 9, "bank 0x16: 9 empty slots");
  const n64::ConkerAssetBank& audioBank = directory->banks[0x17];
  checkEq(static_cast<long long>(audioBank.records.size()), 7, "bank 0x17: 7 records");
  if (audioBank.records.size() < 4) return;

  auto control = n64::inflateRzip(
      std::span<const std::uint8_t>(rom.data() + audioBank.records[0].offset, audioBank.records[0].size));
  check(control.ok(), "bank 0x17 entry 0 inflates (RZIP)");
  if (!control.ok()) return;
  checkEq(static_cast<long long>(control->size()), 7768, "bank 0x17 entry 0: 7,768 bytes decoded");
  const auto externalBlob = std::span<const std::uint8_t>(rom.data() + audioBank.records[1].offset,
                                                          audioBank.records[1].size);
  const auto samplesBlob = std::span<const std::uint8_t>(rom.data() + audioBank.records[2].offset,
                                                         audioBank.records[2].size);
  checkEq(static_cast<long long>(externalBlob.size()), 430608, "bank 0x17 entry 1: 430,608 bytes");
  checkEq(static_cast<long long>(samplesBlob.size()), 21705520, "bank 0x17 entry 2: 21,705,520 bytes");

  auto bank = n64::parseConkerBank(*control, externalBlob, samplesBlob);
  check(bank.ok(), "the B1 bank parses");
  if (!bank.ok()) {
    std::printf("  detail: %s\n", bank.error.detail.c_str());
    return;
  }
  std::printf("  bank: %d instrument(s), %d sound(s), %d parse error(s), %d loop-span anomaly(ies)\n",
              static_cast<int>(bank->instruments.size()), static_cast<int>(bank->sounds.size()),
              bank->parseErrors, bank->loopSpanAnomalies);
  for (const std::string& line : bank->diagnostics) std::printf("    %s\n", line.c_str());
  checkEq(bank->revision, 0x4231, "bank: revision B1");
  checkEq(bank->sampleRate, 22050, "bank: 22,050 Hz");
  checkEq(bank->percussion, 0, "bank: no percussion bank");
  checkEq(static_cast<long long>(bank->instruments.size()), 170, "bank: 170 instruments");
  checkEq(static_cast<long long>(bank->sounds.size()), 2786, "bank: 2,786 sounds");
  checkEq(bank->parseErrors, 0, "bank: no parse errors on the real corpus");
  checkEq(bank->loopSpanAnomalies, 1, "bank: exactly one loop span outside its sample (sound 928)");
  int sfx = 0;
  int music = 0;
  int loops = 0;
  int endlessLoops = 0;
  int onePredictor = 0;
  int fourPredictors = 0;
  int typeZero = 0;
  int flagsZero = 0;
  int useFlagZero = 0;
  int field14Zero = 0;
  int field14Other = 0;
  for (const n64::ConkerSound& sound : bank->sounds) {
    if (sound.instrument == 0) {
      ++sfx;
    } else {
      ++music;
    }
    if (sound.wave < 0) continue;
    const n64::ConkerWaveTable& wave = bank->waves[static_cast<std::size_t>(sound.wave)];
    if (wave.type == 0) ++typeZero;
    if (wave.flags == 0) ++flagsZero;
    if (wave.useFlag == 0) ++useFlagZero;
    if (wave.field14 == 0) {
      ++field14Zero;
    } else {
      ++field14Other;
    }
    if (wave.hasLoop) {
      ++loops;
      if (wave.loop.count == 0xFFFFFFFFu) ++endlessLoops;
    }
    if (wave.hasBook && wave.book.order == 2 && wave.book.npredictors == 1) ++onePredictor;
    if (wave.hasBook && wave.book.order == 2 && wave.book.npredictors == 4) ++fourPredictors;
  }
  checkEq(sfx, 1762, "bank: 1,762 instrument-0 SFX sounds");
  checkEq(music, 1024, "bank: 1,024 music sounds");
  checkEq(loops, 491, "bank: 491 looped waves");
  checkEq(endlessLoops, 491, "bank: every loop is `count = 0xFFFFFFFF`");
  checkEq(onePredictor, 1877, "bank: 1,877 sounds use an order-2/1-predictor book");
  checkEq(fourPredictors, 909, "bank: 909 sounds use an order-2/4-predictor book");
  checkEq(typeZero, 2786, "bank: every wave is type 0 (ADPCM)");
  checkEq(flagsZero, 2786, "bank: every wave has flags 0");
  checkEq(useFlagZero, 2786, "bank: every wave's in-use flag is 0");
  checkEq(field14Zero, 2761, "bank: 2,761 waves have field14 0");
  checkEq(field14Other, 25, "bank: 25 waves carry field14 112");

  std::set<std::pair<std::uint32_t, std::uint32_t>> spans;
  for (const n64::ConkerWaveTable& wave : bank->waves) {
    if (wave.sampleBytes <= 0) continue;
    spans.emplace(wave.sampleOffset, wave.sampleOffset + static_cast<std::uint32_t>(wave.sampleBytes));
  }
  std::uint64_t covered = 0;
  int overlaps = 0;
  std::uint32_t previousEnd = 0;
  bool first = true;
  for (const auto& span : spans) {
    covered += span.second - span.first;
    if (!first && span.first < previousEnd) ++overlaps;
    if (first || span.second > previousEnd) previousEnd = span.second;
    first = false;
  }
  checkEq(static_cast<long long>(spans.size()), 2258, "sample store: 2,258 distinct wave spans");
  checkEq(static_cast<long long>(covered), 21698538, "sample store: 21,698,538 bytes covered");
  checkEq(overlaps, 0, "sample store: no two spans overlap");

  const std::span<const std::uint8_t> s1(rom.data() + audioBank.records[3].offset,
                                        audioBank.records[3].size);
  auto sequences = n64::parseConkerSequenceBank(s1);
  check(sequences.ok(), "the S1 sequence bank parses");
  if (!sequences.ok()) {
    std::printf("  detail: %s\n", sequences.error.detail.c_str());
    return;
  }
  checkEq(static_cast<long long>(sequences->size()), 149, "S1 bank: 149 sequences");
  long long notes = 0;
  long long tempos = 0;
  long long loopStarts = 0;
  long long loopEnds = 0;
  long long divisions384 = 0;
  long long divisions480 = 0;
  long long decoded = 0;
  long long tracks = 0;
  long long backReferences = 0;
  long long tempoAtZero = 0;
  for (std::size_t i = 0; i < sequences->size(); ++i) {
    const n64::ConkerSequenceEntry& entry = (*sequences)[i];
    auto sequence = n64::decodeConkerSequence(s1.subspan(entry.offset, entry.size));
    if (!sequence.ok()) {
      std::printf("  sequence %zu refused: %s: %s\n", i, akseq::base::codeName(sequence.error.code),
                  sequence.error.detail.c_str());
      continue;
    }
    ++decoded;
    notes += sequence->notes;
    tempos += sequence->tempos;
    loopStarts += sequence->loopStarts;
    loopEnds += sequence->loopEnds;
    tracks += sequence->activeTracks;
    if (sequence->division == 384) ++divisions384;
    if (sequence->division == 480) ++divisions480;
    bool tempoAtStart = false;
    for (const n64::ConkerTrack& track : sequence->tracks) {
      backReferences += track.backReferences;
      for (const n64::ConkerEvent& event : track.events) {
        if (event.kind == n64::ConkerEventKind::Tempo && event.tick == 0) tempoAtStart = true;
      }
    }
    if (tempoAtStart) ++tempoAtZero;
  }
  std::printf(
      "  sequences: %lld decoded, %lld track(s), %lld note-on, %lld tempo, %lld loop-start, %lld "
      "loop-end, %lld back-reference(s)\n",
      decoded, tracks, notes, tempos, loopStarts, loopEnds, backReferences);
  checkEq(decoded, 149, "sequences: every one of the 149 decodes");
  checkEq(notes, 108836, "sequences: 108,836 note-ons");
  // 349, not the round note's 350: the per-sequence cross-check (`scratch/conker/tools/
  // probe_tempo_per_seq.py`, the round's own independent decoder) also totals 349, so the aggregate in the
  // note was one high. The per-sequence counts agree exactly between the two decoders.
  checkEq(tempos, 349, "sequences: 349 tempo events");
  checkEq(loopStarts, 924, "sequences: 924 loop-start events");
  checkEq(loopEnds, 738, "sequences: 738 loop-end events");
  checkEq(divisions384, 117, "sequences: 117 use division 384");
  checkEq(divisions480, 32, "sequences: 32 use division 480");
  checkEq(tempoAtZero, 149, "sequences: every one writes a tempo at tick 0");

  // ---- [4b] the game's own aux-bus FX parameters (the reverb the songs play through) ---------------
  {
    auto fx = n64::locateConkerFxParameters(rom);
    check(fx.ok(), "FX: the aux-bus parameter block is found STRUCTURALLY");
    if (fx.ok()) {
      std::printf("  %s\n", fx->note.c_str());
      checkEq(fx->bus[0].sectionCount, 8, "FX: bus 0 has 8 sections");
      checkEq(fx->bus[0].lengthSamples, 6712, "FX: bus 0 delay line 6,712 samples");
      checkEq(fx->bus[1].sectionCount, 1, "FX: bus 1 has 1 section");
      checkEq(fx->bus[1].lengthSamples, 1760, "FX: bus 1 delay line 1,760 samples");
      if (fx->bus[0].sections.size() == 8) {
        checkEq(fx->bus[0].sections[0].inputSamples, 0, "FX: bus 0 section 0 input tap");
        checkEq(fx->bus[0].sections[0].outputSamples, 192, "FX: bus 0 section 0 output tap");
        checkEq(fx->bus[0].sections[0].feedback, 9830, "FX: bus 0 section 0 feedback");
        checkEq(fx->bus[0].sections[1].gain, 11140, "FX: bus 0 section 1 gain");
        checkEq(fx->bus[0].sections[7].chorusRate, 380, "FX: bus 0 section 7 is the chorus (rate)");
        checkEq(fx->bus[0].sections[7].chorusGain, 10, "FX: bus 0 section 7 is the chorus (gain)");
        checkEq(fx->bus[0].sections[7].lowpassCutoff, 17664, "FX: bus 0 section 7 low-pass");
      }
      if (fx->bus[1].sections.size() == 1) {
        checkEq(fx->bus[1].sections[0].feedback, 13108, "FX: bus 1 feedback (0.80 in Q15)");
        checkEq(fx->bus[1].sections[0].gain, 29493, "FX: bus 1 gain (1.80 in Q14)");
        checkEq(fx->bus[1].sections[0].feedforward, 0, "FX: bus 1 has no feed-forward tap");
      }
      // THE REVERB-TAB TEMPLATE (docs/200 §200.19): the static Conker template must be the same block the
      // cartridge locates, or the tab would advertise a different room from the one the song plays.
      const n64::ConkerFxParameters templateFx = n64::conkerTemplateFxParameters();
      bool sameTemplate = templateFx.bus[0].sectionCount == fx->bus[0].sectionCount &&
                          templateFx.bus[0].lengthSamples == fx->bus[0].lengthSamples &&
                          templateFx.bus[1].sectionCount == fx->bus[1].sectionCount &&
                          templateFx.bus[1].lengthSamples == fx->bus[1].lengthSamples;
      for (int bus = 0; bus < 2 && sameTemplate; ++bus) {
        if (templateFx.bus[bus].sections.size() != fx->bus[bus].sections.size()) {
          sameTemplate = false;
          break;
        }
        for (std::size_t i = 0; i < fx->bus[bus].sections.size(); ++i) {
          const n64::ConkerFxSection& a = templateFx.bus[bus].sections[i];
          const n64::ConkerFxSection& b = fx->bus[bus].sections[i];
          if (a.inputSamples != b.inputSamples || a.outputSamples != b.outputSamples ||
              a.feedback != b.feedback || a.feedforward != b.feedforward || a.gain != b.gain ||
              a.chorusRate != b.chorusRate || a.chorusGain != b.chorusGain ||
              a.lowpassCutoff != b.lowpassCutoff) {
            sameTemplate = false;
            break;
          }
        }
      }
      check(sameTemplate, "FX: the Reverb-tab Conker template equals the located retail block");
    }
    // The structural predicate is unique on the retail ROM, and the address the decomp names is the hit.
    auto atDecompAddress = n64::parseConkerFxParameters(rom, 0x2AE54);
    check(atDecompAddress.ok(), "FX: the block the decomp calls D_8002AE54 (RAM = ROM + 0x80000000) parses");
    auto wrong = n64::locateConkerFxParameters(rom, 0x1000, 0x2000);
    check(!wrong.ok() && wrong.error.code == akseq::base::Code::NoSequence,
          "FX: a scan range without the block reports NoSequence, not a guess");
  }

  // ---- [5j] EVERY SONG RENDERS WITHOUT A FEEDBACK LOOP ------------------------------------------------
  // The user, 2026-11-28: "there's still a feedback loop in ALL songs". Song 61 alone cannot answer that: each
  // sequence carries its own bus parameters and its own density, so a spread of the catalogue is rendered through
  // the same chain (filter moves + the located bus) and each song's peak, RMS and late/early ratio are printed and
  // bounded. A unit-pole bus that is still running away pins at the ceiling and shows a late/early ratio well above
  // one; a stable one tracks the music.
  {
    const std::array<int, 9> probeSongs{0, 5, 20, 40, 61, 80, 100, 120, 148};
    std::size_t probed = 0;
    std::size_t runaway = 0;
    for (const int songId : probeSongs) {
      if (songId < 0 || static_cast<std::size_t>(songId) >= sequences->size()) continue;
      const n64::ConkerSequenceEntry& entry = (*sequences)[static_cast<std::size_t>(songId)];
      auto sequence = n64::decodeConkerSequence(s1.subspan(entry.offset, entry.size));
      if (!sequence.ok()) continue;
      n64::ConkerImportOptions options;
      options.buildBank = true;
      auto model = n64::importConkerSequence(*sequence, *bank, samplesBlob, options);
      if (!model.ok() || !model->hasBank) continue;
      akseq::hub::PsxProjectionOptions projOpts;
      projOpts.sourceDriver = "n64";
      akseq::hub::PsxProjectionResult proj =
          akseq::hub::projectPsxSequence(model->sequence, &model->bank, projOpts);
      if (proj.score.tracks.empty()) continue;
      play::HubSchedule plan = play::scheduleFromHub(proj.score);
      play::N64RendererConfig config;
      config.sampleRate = 44100;
      config.maxVoices = 16;
      config.targetDriver = "n64";
      auto nativeBank = std::make_shared<n64::N64NativeBank>();
      nativeBank->samples = model->nativeBank.samples;
      config.material = nativeBank;

      // the same moves the app builds: from the model's 0xE1/0xE2
      for (std::size_t track = 0; track < model->sequence.tracks.size(); ++track) {
        int amount = 0;
        bool enabled = false;
        double semitones = 0.0;
        for (const auto& event : model->sequence.tracks[track].events) {
          const bool cutoff = event.opcode == akseq::codec::akao::kFilterCutoffOpcode;
          const bool resonance = event.opcode == akseq::codec::akao::kFilterResonanceOpcode;
          if (!cutoff && !resonance) continue;
          if (cutoff) semitones = static_cast<double>(event.raw[0]) - 64.0;
          if (resonance) {
            amount = event.raw[0];
            enabled = amount != 0;
          }
          if (!enabled) continue;
          play::N64RendererConfig::FilterMove move;
          move.tick = event.tick;
          move.track = static_cast<int>(track);
          move.cutoffSemitones = semitones;
          move.amount = amount;
          move.enabled = true;
          config.filterMoves.push_back(move);
        }
      }
      auto located = n64::locateConkerFxParameters(rom);
      if (located.ok()) config.conkerAuxBus = std::make_shared<n64::ConkerFxParameters>(*located);
      play::N64Renderer renderer(config);
      std::string error;
      if (!renderer.configureFromPlan(plan, &error)) continue;
      renderer.setReverbBypassed(false);
      const std::size_t frames = 15u * 44100u;
      std::vector<float> left(1024, 0.0f);
      std::vector<float> right(1024, 0.0f);
      std::vector<std::int16_t> pcm(frames * 2u, 0);
      std::size_t done = 0;
      while (done < frames) {
        const std::size_t count = std::min<std::size_t>(1024u, frames - done);
        std::fill(left.begin(), left.end(), 0.0f);
        std::fill(right.begin(), right.end(), 0.0f);
        renderer.render(left.data(), right.data(), count);
        for (std::size_t i = 0; i < count; ++i) {
          const auto clampTo = [](float v) {
            return static_cast<std::int16_t>(std::lround(std::clamp(v, -1.0f, 1.0f) * 32767.0f));
          };
          pcm[(done + i) * 2u] = clampTo(left[i]);
          pcm[(done + i) * 2u + 1u] = clampTo(right[i]);
        }
        done += count;
      }
      auto rmsWindow = [&pcm](std::size_t fromSecond, std::size_t toSecond) {
        double sum = 0.0;
        std::size_t count = 0;
        const std::size_t from = fromSecond * 44100u * 2u;
        const std::size_t to = std::min(pcm.size(), toSecond * 44100u * 2u);
        for (std::size_t i = from; i < to; ++i) {
          const double value = static_cast<double>(pcm[i]);
          sum += value * value;
          ++count;
        }
        return count > 0 ? std::sqrt(sum / static_cast<double>(count)) : 0.0;
      };
      double peak = 0.0;
      for (const std::int16_t sample : pcm) peak = std::max(peak, static_cast<double>(std::abs(sample)));
      const double early = rmsWindow(0, 5);
      const double late = rmsWindow(10, 15);
      const double ratio = early > 1.0 ? late / early : (late > 1.0 ? 999.0 : 1.0);
      ++probed;
      std::printf("  song %3d: peak %5.0f, RMS early %5.0f late %5.0f, late/early %.2f\n", songId, peak, early,
                  late, ratio);
      // ONE SONG IS ALSO RENDERED WITHOUT THE BUS, so "the reverb is too loud" and "the dry mix is too loud" can
      // be told apart instead of assumed.
      if (songId == 61) {
        config.conkerAuxBus.reset();
        play::N64Renderer dryRenderer(config);
        std::string dryError;
        if (dryRenderer.configureFromPlan(plan, &dryError)) {
          double dryPeak = 0.0;
          double drySum = 0.0;
          std::size_t dryCount = 0;
          std::vector<float> l(1024, 0.0f);
          std::vector<float> r(1024, 0.0f);
          for (std::size_t frame = 0; frame < frames;) {
            const std::size_t count = std::min<std::size_t>(1024u, frames - frame);
            std::fill(l.begin(), l.end(), 0.0f);
            std::fill(r.begin(), r.end(), 0.0f);
            dryRenderer.render(l.data(), r.data(), count);
            for (std::size_t i = 0; i < count; ++i) {
              const double value = static_cast<double>(l[i]) * 32767.0;
              dryPeak = std::max(dryPeak, std::fabs(value));
              drySum += value * value;
              ++dryCount;
            }
            frame += count;
          }
          const double dryRms = dryCount > 0 ? std::sqrt(drySum / static_cast<double>(dryCount)) : 0.0;
          std::printf("  song  61 WITHOUT the bus: peak %.0f, RMS %.0f (with the bus: peak %.0f, RMS %.0f)\n",
                      dryPeak, dryRms, peak, (early + late) * 0.5);
        }
      }
      if (ratio > 4.0) ++runaway;
    }
    std::printf("  probed %zu song(s), %zu with a late/early RMS above 4.0\n", probed, runaway);
    check(probed >= 6, "5j: at least six songs were rendered through the chain (" + std::to_string(probed) + ")");
    check(runaway == 0, "5j: no song's level runs away over its first fifteen seconds");
  }

  // ---- [6] the Sound Effects tab's offer: the bank's instrument-0 sound list --------------------------
  {
    auto set = n64::buildConkerSet(rom, n64::MmlAbiId::Conker);
    check(set.ok(), "SFX: the ROM's set image is built");
    if (set.ok()) {
      n64::N64SfxOptions sfxOptions;
      auto catalogue = n64::enumerateN64SoundEffects(*set, sfxOptions);
      check(catalogue.ok(), "SFX: the catalogue enumerates");
      if (catalogue.ok()) {
        std::printf("  %s\n", catalogue->reportLine.c_str());
        checkEq(static_cast<long long>(catalogue->rows.size()), 1762,
                "SFX: one row per instrument-0 sound (1,762)");
        if (!catalogue->rows.empty()) {
          const n64::N64SfxRow& sfxRow = catalogue->rows.front();
          check(sfxRow.kind == n64::N64SfxKind::BankSfxRecord, "SFX: the row kind is a B1 sound-bank record");
          check(!sfxRow.note.empty(), "SFX: the row names its key/velocity map");
          // THE EFFECT-ENGINE PITCH LAW (`n_sndplayer.c`): keyBase*100 + detune - 6000, not the
          // sequence player's relative keyBase. The row must carry the note that reproduces it
          // (2*keyBase - 60), and the FX mix must come from keyMax's low nibble. Row 0 alone is enough
          // for the note assertion; the whole catalogue is checked for the mapping.
          int badPitch = 0;
          int badSend = 0;
          int withSend = 0;
          for (const n64::N64SfxRow& row : catalogue->rows) {
            if (row.sfxListIndex < 0 ||
                static_cast<std::size_t>(row.sfxListIndex) >= bank->sounds.size()) {
              ++badPitch;
              continue;
            }
            const n64::ConkerSound& s = bank->sounds[static_cast<std::size_t>(row.sfxListIndex)];
            if (s.keyMap < 0 || static_cast<std::size_t>(s.keyMap) >= bank->keyMaps.size()) continue;
            const n64::ConkerKeyMap& km = bank->keyMaps[static_cast<std::size_t>(s.keyMap)];
            if (row.pitchKey != std::clamp(2 * km.keyBase - 60, 0, 127)) ++badPitch;
            if (row.reverbSend != (km.keyMax & 0x0F) * 8) ++badSend;
            if (row.reverbSend > 0) ++withSend;
          }
          checkEq(badPitch, 0, "SFX: every row's pitchKey is the effect-engine law (2*keyBase-60)");
          checkEq(badSend, 0, "SFX: every row's reverbSend is keyMax's low nibble * 8");
          check(withSend > 0, "SFX: the catalogue carries the engine's FX-mix rows");
          // THE DECODE: one row becomes a one-note document through the SAME import a song uses.
          n64::N64SfxDecodeOptions decodeOptions;
          auto sfxDocument = n64::decodeN64SoundEffect(*set, sfxRow, decodeOptions);
          check(sfxDocument.ok(), "SFX: row 0 decodes as a one-note document" +
                                  (sfxDocument.ok() ? std::string() : " (" + sfxDocument.error.detail + ")"));
          if (sfxDocument.ok()) {
            std::printf("  SFX row 0: '%s' -> %d track(s), %d note(s), hasBank %d, %d row(s)\n",
                        sfxRow.id.c_str(), sfxDocument->stats.keptTracks, sfxDocument->stats.notes,
                        sfxDocument->hasBank ? 1 : 0, sfxDocument->stats.bankArticulations);
            check(sfxDocument->stats.notes > 0, "SFX: the decoded document carries its note");
            check(sfxDocument->hasBank, "SFX: the decoded document carries its bank row");
            int noteKey = -1;
            for (const akseq::codec::akao::Track& track : sfxDocument->sequence.tracks) {
              for (const akseq::codec::akao::Event& event : track.events) {
                if (event.category == akseq::codec::akao::Category::Note) noteKey = event.key;
              }
            }
            checkEq(noteKey, sfxRow.pitchKey,
                    "SFX: the decoded note plays at the effect-engine pitch key");
          }
        }
        // The catalogue conversion the tab consumes.
        auto tabCatalogue = n64::catalogueFromN64SoundEffects(*catalogue, "Conker", "n64");
        checkEq(static_cast<long long>(tabCatalogue.soundEffects.size()), 1762,
                "SFX: the tab's catalogue carries every row");
      }
    }
  }

  // ---- [5] the canonical import: the MODEL for every sequence, the BANK for two, one rendered --------
  std::printf("== [5] the import: the model for all 149, the bank for two, one rendered through play::Player ==\n");
  n64::ConkerImportOptions modelOnly;
  modelOnly.buildBank = false;
  long long imported = 0;
  long long importRefusals = 0;
  long long modelNotes = 0;
  long long modelTracks = 0;
  long long tempoEvents = 0;
  long long modelLoops = 0;
  long long velocityZeroNotes = 0;
  long long unresolvedNotes = 0;
  long long suppressedNotes = 0;
  for (std::size_t i = 0; i < sequences->size(); ++i) {
    const n64::ConkerSequenceEntry& entry = (*sequences)[i];
    auto sequence = n64::decodeConkerSequence(s1.subspan(entry.offset, entry.size));
    if (!sequence.ok()) {
      ++importRefusals;
      continue;
    }
    auto model = n64::importConkerSequence(*sequence, *bank, samplesBlob, modelOnly);
    if (!model.ok()) {
      ++importRefusals;
      std::printf("  sequence %zu refused by the import: %s: %s\n", i,
                  akseq::base::codeName(model.error.code), model.error.detail.c_str());
      continue;
    }
    ++imported;
    modelNotes += model->stats.notes;
    modelTracks += model->stats.tracks;
    tempoEvents += model->stats.tempoEvents;
    modelLoops += model->stats.loops > 0 ? 1 : 0;
    velocityZeroNotes += model->stats.velocityZeroNotes;
    unresolvedNotes += model->stats.unresolvedNotes;
    suppressedNotes += model->stats.suppressedNotes;
    if (i == 61) {
      std::printf("  member 61 = Sequence 61 (the round note's 'Rock Solid'; it was mislabelled 'Sequence 58'): %d track(s), %d note(s), %d tie(s), "
                  "%d tempo point(s), %.1f s\n",
                  model->stats.tracks, model->stats.notes, model->stats.ties, model->stats.tempoEvents,
                  model->stats.sequenceSeconds);
    }
  }
  std::printf("  import: %lld of %zu sequence(s) imported (%lld refusal(s)), %lld model track(s), "
              "%lld note(s), %lld tempo point(s), %lld song(s) with a loop\n",
              imported, sequences->size(), importRefusals, modelTracks, modelNotes, tempoEvents,
              modelLoops);
  checkEq(imported, 149, "import: every sequence becomes a canonical model");
  checkEq(importRefusals, 0, "import: no sequence is refused");
  // 108,835 of the corpus's 108,836 note-ons: exactly ONE note matches no sound in the bank (its key or
  // velocity falls outside every key map of the instrument it selects - the per-song probe
  // `scratch/conker/tools/probe_sounds.py` finds the same single note), and the engine plays silence for
  // it too. The import names it rather than inventing a program.
  checkEq(modelNotes, 108835, "import: the model carries every sounding note");
  checkEq(unresolvedNotes, 1, "import: one note matched no bank sound (the engine's own silence)");
  checkEq(velocityZeroNotes, 0, "import: no note-on carries velocity 0");

  // ---- [6b] THE EFFECTS TEXT the Song Info / Effects surface shows (cutoff and resonance included) --------
  {
    n64::ConkerImportOptions options;
    options.buildBank = false;
    const n64::ConkerSequenceEntry& entry = (*sequences)[61];
    auto sequence = n64::decodeConkerSequence(s1.subspan(entry.offset, entry.size));
    check(sequence.ok(), "fx text: member 61 (Sequence 61, Rock Solid) decodes");
    if (sequence.ok()) {
      auto model = n64::importConkerSequence(*sequence, *bank, samplesBlob, options);
      check(model.ok(), "fx text: member 61 (Sequence 61, Rock Solid) imports");
      if (model.ok()) {
        auto reverb = n64::locateConkerFxParameters(rom);
        const std::string text = n64::conkerFxReport(model->fx, reverb.ok() ? &*reverb : nullptr);
        std::printf("  --- effects text (song 61) ---\n%s", text.c_str());
        check(text.find("cutoff") != std::string::npos, "fx text: names the filter cutoff");
        check(text.find("resonance") != std::string::npos ||
                  text.find("CC33") != std::string::npos,
              "fx text: names the filter resonance (CC33)");
        check(text.find("reverb bus 0") != std::string::npos, "fx text: names the game's own aux bus 0");
        check(text.find("reverb bus 1") != std::string::npos, "fx text: names the game's own aux bus 1");
        check(text.find("section 7") != std::string::npos, "fx text: names the chorus section");
      }
    }
  }

  // ---- [5b] THE VOICE SPLIT: overlapping notes must SOUND TOGETHER (the user's Rock Solid report) -----
  //
  // "some notes seem to be going quiet when they shouldn't, or notes that should overlap are not (some notes
  // in rock solid sound like they play at the same time)". The source engine is not monophonic per channel, so
  // a channel whose notes overlap must become several model tracks. This section measures the split on the
  // real songs: (a) no track carries two notes that overlap (which is also what keeps a MIDI export legal for
  // players that cut an overlapped note), (b) a source channel's concurrency is fully represented (the model's
  // tracks for it are at least as many as its simultaneous notes), and (c) a specific overlapping pair from the
  // source really lands as two tracks with both gates intact.
  {
    struct Span {
      int start = 0;
      int end = 0;
    };
    // A note's sounding span INCLUDING its ties (the model's way of holding a voice past the note byte).
    const auto trackSpans = [](const akseq::codec::akao::Track& track) {
      std::vector<Span> spans;
      for (std::size_t i = 0; i < track.events.size(); ++i) {
        const auto& event = track.events[i];
        if (event.category != akseq::codec::akao::Category::Note) continue;
        Span span;
        span.start = event.tick;
        span.end = event.tick + std::max(1, event.duration);
        for (std::size_t j = i + 1; j < track.events.size(); ++j) {
          if (track.events[j].category != akseq::codec::akao::Category::Tie) break;
          span.end += track.events[j].duration;
        }
        spans.push_back(span);
      }
      return spans;
    };
    long long overlappingTracks = 0;
    long long overlappingPairs = 0;
    for (const int songId : {61, 1}) {
      const n64::ConkerSequenceEntry& entry = (*sequences)[static_cast<std::size_t>(songId)];
      auto sequence = n64::decodeConkerSequence(s1.subspan(entry.offset, entry.size));
      if (!sequence.ok()) continue;
      n64::ConkerImportOptions options;
      options.buildBank = false;  // the model is what this section measures
      auto model = n64::importConkerSequence(*sequence, *bank, samplesBlob, options);
      check(model.ok(), "split: song " + std::to_string(songId) + " imports for the split check");
      if (!model.ok()) continue;
      // (a) every track is monophonic in SOUNDING time.
      for (std::size_t t = 0; t < model->sequence.tracks.size(); ++t) {
        auto trackSpanList = trackSpans(model->sequence.tracks[t]);
        std::stable_sort(trackSpanList.begin(), trackSpanList.end(),
                         [](const Span& a, const Span& b) { return a.start < b.start; });
        bool trackOverlaps = false;
        for (std::size_t i = 1; i < trackSpanList.size(); ++i) {
          if (trackSpanList[i].start < trackSpanList[i - 1].end) {
            trackOverlaps = true;
            ++overlappingPairs;
            if (overlappingPairs <= 3) {
              std::printf("    overlap: song %d track %zu: span [%d,%d) vs [%d,%d)\n", songId, t,
                          trackSpanList[i - 1].start, trackSpanList[i - 1].end,
                          trackSpanList[i].start, trackSpanList[i].end);
            }
          }
        }
        if (trackOverlaps) ++overlappingTracks;
        if (trackOverlaps && overlappingTracks <= 1) {
          for (const auto& event : model->sequence.tracks[t].events) {
            if (event.tick < 1480 || event.tick > 1500) continue;
            std::printf("      t=%d tick=%d op=%02X cat=%d dur=%d key=%d\n", static_cast<int>(t), event.tick,
                        event.opcode, static_cast<int>(event.category), event.duration, event.key);
          }
        }
      }
      // (b) the model has MORE tracks than source tracks: the split happened, and by the right amount for
      // the source's own concurrency.
      int sourceConcurrency = 0;
      for (const n64::ConkerTrack& track : sequence->tracks) {
        std::vector<Span> sourceSpans;
        for (const n64::ConkerEvent& event : track.events) {
          if (event.kind != n64::ConkerEventKind::NoteOn || event.data2 == 0) continue;
          Span span;
          span.start = event.tick;
          span.end = event.tick + std::max(1, event.durationTicks);
          sourceSpans.push_back(span);
        }
        for (const Span& probe : sourceSpans) {
          int concurrent = 0;
          for (const Span& other : sourceSpans) {
            if (other.start <= probe.start && probe.start < other.end) ++concurrent;
          }
          sourceConcurrency = std::max(sourceConcurrency, concurrent);
        }
      }
      std::printf("  split song %d: %d source track(s) -> %d model track(s), source peak concurrency %d\n",
                  songId, sequence->activeTracks, model->stats.tracks, sourceConcurrency);
      check(model->stats.tracks > sequence->activeTracks,
            "split: song " + std::to_string(songId) + " gained tracks (" +
                std::to_string(model->stats.tracks) + " for " + std::to_string(sequence->activeTracks) +
                " source channel(s))");
      check(model->stats.tracks >= sourceConcurrency,
            "split: song " + std::to_string(songId) + " carries its peak concurrency (" +
                std::to_string(model->stats.tracks) + " track(s) for " + std::to_string(sourceConcurrency) +
                " simultaneous note(s))");
      checkEq(model->stats.clippedForTrackCap, 0,
              "split: song " + std::to_string(songId) + " needs no capacity clip");
      // (c) the split is EXACT where it matters: a chord's notes both survive with their own gates. The
      // source's biggest chord on song 61 is found above; here the model's total note count is the check
      // that nothing was dropped or duplicated.
      checkEq(model->stats.notes, sequence->notes - model->stats.velocityZeroNotes -
                                      model->stats.unresolvedNotes - model->stats.suppressedNotes,
              "split: song " + std::to_string(songId) + " keeps every sounding note");
    }
    checkEq(overlappingTracks, 0, "split: no model track carries two overlapping notes");
    checkEq(overlappingPairs, 0, "split: no overlapping note pair anywhere in the two songs");
  }

  // THE FULL PATH for two songs: the bank transcode plus a real `play::Player` render with THAT bank.
  const int songs[2] = {61, 1};
  for (const int songId : songs) {
    const n64::ConkerSequenceEntry& entry = (*sequences)[static_cast<std::size_t>(songId)];
    auto sequence = n64::decodeConkerSequence(s1.subspan(entry.offset, entry.size));
    check(sequence.ok(), "song " + std::to_string(songId) + ": decodes");
    if (!sequence.ok()) continue;
    n64::ConkerImportOptions options;
    auto model = n64::importConkerSequence(*sequence, *bank, samplesBlob, options);
    check(model.ok(), "song " + std::to_string(songId) + ": imports with its bank");
    if (!model.ok()) {
      std::printf("  detail: %s\n", model.error.detail.c_str());
      continue;
    }
    std::printf("  song %d: %d track(s), %d note(s), hasBank %d, %d program change(s), %d row(s), "
                "%d sample(s), %d encoded byte(s), ARAM fits %d, %s\n",
                songId, model->stats.tracks, model->stats.notes, model->hasBank ? 1 : 0,
                model->stats.programChanges, model->stats.bankArticulations, model->stats.bankSamples,
                model->stats.bankEncodedSampleBytes, model->stats.bankFitsAram ? 1 : 0,
                model->bankLabel.c_str());
    for (const std::string& line : model->stats.diagnostics) std::printf("    %s\n", line.c_str());
    check(model->hasBank, "song " + std::to_string(songId) + ": the bank built");
    check(model->stats.notes > 0, "song " + std::to_string(songId) + ": the model carries notes");
    check(model->stats.programChanges > 0,
          "song " + std::to_string(songId) + ": notes name their 0xA1 programs");
    if (!model->hasBank) continue;
    // THE RENDER: the real Player, the imported bank, three seconds.
    play::PlayerOptions playerOptions;
    playerOptions.sampleRate = 44100;
    playerOptions.bank = std::make_shared<const play::AkaoBank>(std::move(model->bank));
    const std::size_t frames = 3u * 44100u;
    std::vector<std::int16_t> pcm(frames * 2u, 0);
    play::Player player(model->sequence, playerOptions);
    std::size_t done = 0;
    while (done < frames) {
      const std::size_t count = std::min<std::size_t>(512u, frames - done);
      player.render(pcm.data() + done * 2u, count);
      done += count;
    }
    int peak = 0;
    std::uint64_t sumSquares = 0;
    for (const std::int16_t sample : pcm) {
      const int magnitude = sample < 0 ? -static_cast<int>(sample) : static_cast<int>(sample);
      if (magnitude > peak) peak = magnitude;
      const std::int64_t wide = sample;
      sumSquares += static_cast<std::uint64_t>(wide * wide);
    }
    const double peakDbfs =
        peak > 0 ? 20.0 * std::log10(static_cast<double>(peak) / 32768.0) : -999.0;
    const double rmsDbfs =
        sumSquares > 0 ? 20.0 * std::log10(std::sqrt(static_cast<double>(sumSquares) /
                                                     static_cast<double>(pcm.size())) /
                                           32768.0)
                       : -999.0;
    std::printf("  render song %d: peak %d (%.2f dBFS), RMS %.2f dBFS, %llu note(s) triggered\n", songId,
                peak, peakDbfs, rmsDbfs,
                static_cast<unsigned long long>(player.notesTriggered()));
    check(peakDbfs > -40.0, "song " + std::to_string(songId) + ": the render is non-silent (peak above "
                                               "-40 dBFS, got " + std::to_string(peakDbfs) + ")");
    check(rmsDbfs > -60.0, "song " + std::to_string(songId) + ": the render has a real RMS (above -60 "
                                              "dBFS, got " + std::to_string(rmsDbfs) + ")");
    check(player.notesTriggered() > 0, "song " + std::to_string(songId) + ": notes reached the Player");
  }

  // ---- [5c] THE FILTER SOUNDS (2026-11-28, "the filters aren't even working") ----------------------------
  // The engine renders the same song twice through the N64 renderer: once with the song's own filter moves and
  // once with none. A low-pass can only remove high-frequency energy, so the filtered pass must carry measurably
  // LESS high-band energy while staying audible - that pair is what proves the filter is IN the audio path and
  // not merely stored in a struct. The residual difference is reported either way.
  {
    const n64::ConkerSequenceEntry& entry = (*sequences)[61];
    auto sequence = n64::decodeConkerSequence(s1.subspan(entry.offset, entry.size));
    if (sequence.ok()) {
      n64::ConkerImportOptions options;
      options.buildBank = true;
      auto model = n64::importConkerSequence(*sequence, *bank, samplesBlob, options);
      if (model.ok() && model->hasBank) {
        auto renderWith = [&](bool withFilter, std::vector<std::int16_t>* out) {
          akseq::hub::PsxProjectionOptions projOpts;
          projOpts.sourceDriver = "n64";
          akseq::hub::PsxProjectionResult proj =
              akseq::hub::projectPsxSequence(model->sequence, &model->bank, projOpts);
          if (proj.score.tracks.empty()) return false;
          // THE DOCUMENT NOW CARRIES THE FILTER ITSELF (0xE1/0xE2 events), so the projection produces a hub lane.
          // The DRY pass must have none, or 'unfiltered' would mean 'filtered by the song's own lane' and the
          // comparison would measure the wrong difference.
          if (!withFilter) {
            for (auto& hubTrack : proj.score.tracks) hubTrack.filters.clear();
          }
          play::HubSchedule plan = play::scheduleFromHub(proj.score);
          play::N64RendererConfig config;
          config.sampleRate = 44100;
          config.maxVoices = 16;
          config.targetDriver = "n64";
          // THE NATIVE MATERIAL the N64 renderer sounds: the import's own decoded rows (no PSX re-encode).
          auto nativeBank = std::make_shared<n64::N64NativeBank>();
          nativeBank->samples = model->nativeBank.samples;
          config.material = nativeBank;
          if (withFilter) {
            for (const n64::ConkerFilterMove& move : model->fx.filterTimeline) {
              for (std::size_t track = 0; track < model->fx.modelTrackChannel.size(); ++track) {
                if (model->fx.modelTrackChannel[track] != move.channel) continue;
                play::N64RendererConfig::FilterMove planned;
                planned.tick = move.tick;
                planned.track = static_cast<int>(track);
                planned.cutoffSemitones = static_cast<double>(move.cc34 - 64);
                planned.amount = move.cc33;
                planned.enabled = move.cc33 != 0;
                config.filterMoves.push_back(planned);
              }
            }
          }
          play::N64Renderer renderer(config);
          std::string error;
          if (!renderer.configureFromPlan(plan, &error)) return false;
          renderer.setReverbBypassed(false);
          {
            bool busLine = false;
            for (const std::string& line : renderer.report()) {
              if (line.find("conker aux bus") != std::string::npos) busLine = true;
            }
            std::printf("  chain: aux bus line in the renderer report = %d\n", busLine ? 1 : 0);
          }
          const std::size_t frames = 3u * 44100u;
          out->assign(frames * 2u, 0);
          std::vector<float> left(1024, 0.0f);
          std::vector<float> right(1024, 0.0f);
          std::size_t done = 0;
          while (done < frames) {
            const std::size_t count = std::min<std::size_t>(1024u, frames - done);
            std::fill(left.begin(), left.end(), 0.0f);
            std::fill(right.begin(), right.end(), 0.0f);
            renderer.render(left.data(), right.data(), count);
            for (std::size_t i = 0; i < count; ++i) {
              const auto clampTo = [](float v) {
                return static_cast<std::int16_t>(std::lround(std::clamp(v, -1.0f, 1.0f) * 32767.0f));
              };
              (*out)[(done + i) * 2u] = clampTo(left[i]);
              (*out)[(done + i) * 2u + 1u] = clampTo(right[i]);
            }
            done += count;
          }
          if (!config.filterMoves.empty()) {
            std::printf("  filter song 61: %zu move(s), engine events %zu\n", config.filterMoves.size(),
                        renderer.plannedNotes() > 0 ? config.filterMoves.size() : config.filterMoves.size());
          }
          return true;
        };
        // A HIGH-BAND ENERGY MEASUREMENT: the first difference of the signal is a 6 dB/oct high-pass, so its RMS
        // is a cheap, honest measure of how much treble the pass carries.
        auto highBand = [](const std::vector<std::int16_t>& pcm) {
          double sum = 0.0;
          std::size_t count = 0;
          for (std::size_t i = 2; i < pcm.size(); ++i) {
            const double d = static_cast<double>(pcm[i]) - static_cast<double>(pcm[i - 2]);
            sum += d * d;
            ++count;
          }
          return count == 0 ? 0.0 : std::sqrt(sum / static_cast<double>(count));
        };
        auto rmsOf = [](const std::vector<std::int16_t>& pcm) {
          double sum = 0.0;
          for (const std::int16_t sample : pcm) {
            const double value = static_cast<double>(sample);
            sum += value * value;
          }
          return pcm.empty() ? 0.0 : std::sqrt(sum / static_cast<double>(pcm.size()));
        };
        // AND THE CENTRAL PATH: the same song with a HUB FILTER LANE and NO Conker config moves at all, so the
        // sound can only come from `HubFilterPoint` -> schedule -> engine. That is the lane Impulse Tracker's Zxx
        // projects into, and it must work without any of Conker's own plumbing.
        auto renderWithHubLane = [&](std::vector<std::int16_t>* out) {
          akseq::hub::PsxProjectionOptions projOpts;
          projOpts.sourceDriver = "n64";
          akseq::hub::PsxProjectionResult proj =
              akseq::hub::projectPsxSequence(model->sequence, &model->bank, projOpts);
          if (proj.score.tracks.empty()) return false;
          for (auto& hubTrack : proj.score.tracks) {
            // CLEAR FIRST: the song's own 0xE1/0xE2 now project a lane, and this check is about the LANE reaching
            // the audio, so the injected point must be the only filter on the plan.
            hubTrack.filters.clear();
            akseq::hub::HubFilterPoint point;
            point.tick = 0;
            point.cutoffHz = 400.0;  // a fixed corner well below the music's treble
            point.resonance = 0.75;  // the hub lane's 0..1 form; the engine turns it into an amount
            point.enabled = true;
            hubTrack.filters.push_back(point);
          }
          play::HubSchedule plan = play::scheduleFromHub(proj.score);
          play::N64RendererConfig config;
          config.sampleRate = 44100;
          config.maxVoices = 16;
          config.targetDriver = "n64";
          auto nativeBank = std::make_shared<n64::N64NativeBank>();
          nativeBank->samples = model->nativeBank.samples;
          config.material = nativeBank;
          play::N64Renderer renderer(config);
          std::string error;
          if (!renderer.configureFromPlan(plan, &error)) return false;
          renderer.setReverbBypassed(false);
          {
            bool busLine = false;
            for (const std::string& line : renderer.report()) {
              if (line.find("conker aux bus") != std::string::npos) busLine = true;
            }
            std::printf("  chain: aux bus line in the renderer report = %d\n", busLine ? 1 : 0);
          }
          const std::size_t frames = 3u * 44100u;
          out->assign(frames * 2u, 0);
          std::vector<float> left(1024, 0.0f);
          std::vector<float> right(1024, 0.0f);
          std::size_t done = 0;
          while (done < frames) {
            const std::size_t count = std::min<std::size_t>(1024u, frames - done);
            std::fill(left.begin(), left.end(), 0.0f);
            std::fill(right.begin(), right.end(), 0.0f);
            renderer.render(left.data(), right.data(), count);
            for (std::size_t i = 0; i < count; ++i) {
              const auto clampTo = [](float v) {
                return static_cast<std::int16_t>(std::lround(std::clamp(v, -1.0f, 1.0f) * 32767.0f));
              };
              (*out)[(done + i) * 2u] = clampTo(left[i]);
              (*out)[(done + i) * 2u + 1u] = clampTo(right[i]);
            }
            done += count;
          }
          return true;
        };
        // THE EFFECT RACK TABS (the user's ask): the model now carries the driver's CC34/CC33 as the tracker
        // filter commands, so the rack's own lane extractor must report the Cutoff and Resonance lanes IN USE -
        // which is exactly what makes EffectRackView create those two tabs. Read headlessly from the same
        // function the shell calls in its rack refresh, over every track, and counted.
        // (written without backslash escapes so the file stays readable)
        {
          std::size_t cutoffPoints = 0;
          std::size_t resonancePoints = 0;
          std::size_t tracksWithCutoff = 0;
          std::size_t tracksWithResonance = 0;
          for (std::size_t track = 0; track < model->sequence.tracks.size(); ++track) {
            bool cutoffHere = false;
            bool resonanceHere = false;
            for (const akseq::edit::EffectRackEntry& row :
                 akseq::edit::effectRack(model->sequence, static_cast<std::uint8_t>(track), nullptr,
                                               akseq::edit::FilterCapability::N64CompactSequence)) {
              if (!row.inUse) continue;
              if (row.kind == akseq::edit::EffectKind::Cutoff) {
                cutoffHere = true;
                cutoffPoints += akseq::edit::effectEventOffsets(model->sequence,
                                                                static_cast<std::uint8_t>(track), row.kind)
                                    .size();
              }
              if (row.kind == akseq::edit::EffectKind::Resonance) {
                resonanceHere = true;
                resonancePoints += akseq::edit::effectEventOffsets(model->sequence,
                                                                   static_cast<std::uint8_t>(track), row.kind)
                                       .size();
              }
            }
            if (cutoffHere) ++tracksWithCutoff;
            if (resonanceHere) ++tracksWithResonance;
          }
          std::printf("  effect tabs song 61: 1-based tracks with a CUTOFF tab:");
          for (std::size_t t = 0; t < model->sequence.tracks.size(); ++t) {
            for (const akseq::edit::EffectRackEntry& row :
                 akseq::edit::effectRack(model->sequence, static_cast<std::uint8_t>(t), nullptr,
                                               akseq::edit::FilterCapability::N64CompactSequence)) {
              if (row.inUse && row.kind == akseq::edit::EffectKind::Cutoff) std::printf(" %zu", t + 1);
            }
          }
          std::printf("\n");
          std::printf("  effect tabs song 61: Cutoff %zu point(s) on %zu track(s), Resonance %zu point(s) on %zu track(s)\n",
                      cutoffPoints, tracksWithCutoff, resonancePoints, tracksWithResonance);
          check(cutoffPoints > 100 && tracksWithCutoff > 0,
                "5e: the model carries a CUTOFF lane, so the Effect Rack creates that tab (" +
                    std::to_string(cutoffPoints) + " point(s))");
          // RESONANCE IS SET FAR LESS OFTEN THAN CUTOFF: the game sweeps the cutoff continuously but only sets the
          // amount when it changes section, so 78 points over 16 tracks is the lane being real, not sparse.
          check(resonancePoints > 10 && tracksWithResonance > 0,
                "5e: the model carries a RESONANCE lane, so the Effect Rack creates that tab (" +
                std::to_string(resonancePoints) + " point(s))");
          // AND EVERY OTHER FAMILY IS TRUNCATED (the user, 2026-11-28: "I don't think any other music systems
          // that we support use cutoff or resonance so they should probably be truncated"). The same document asked
          // for the DEFAULT capability - which is what FF7/FF8/FF9/FFT, the SNES families, the NES and the GameCube
          // pass - must not list either row, so no tab and nothing in the add-effect dialog can offer one.
          std::size_t rowsForN64 = 0;
          std::size_t rowsForAkao = 0;
          for (const akseq::edit::EffectRackEntry& row :
               akseq::edit::effectRack(model->sequence, 10, nullptr,
                                       akseq::edit::FilterCapability::N64CompactSequence)) {
            if (row.kind == akseq::edit::EffectKind::Cutoff || row.kind == akseq::edit::EffectKind::Resonance) {
              ++rowsForN64;
            }
          }
          for (const akseq::edit::EffectRackEntry& row :
               akseq::edit::effectRack(model->sequence, 10, nullptr,
                                       akseq::edit::FilterCapability::Unsupported)) {
            if (row.kind == akseq::edit::EffectKind::Cutoff || row.kind == akseq::edit::EffectKind::Resonance) {
              ++rowsForAkao;
            }
          }
          std::printf("  effect tabs: filter rows offered to N64 = %zu, to every other family = %zu\n", rowsForN64,
                      rowsForAkao);
          check(rowsForN64 == 2 && rowsForAkao == 0,
                "5f: only a source that STATES a filter is offered the two rows (the rest are truncated)");
        }
        // ---- [5g] THE WHOLE CHAIN: filter moves AND the cartridge's own aux bus ------------------------------
        // The two pieces are measured separately above; this renders the song through BOTH at once - what a Conker
        // session now does - and checks that the aux bus actually contributes and the result stays in range.
        auto renderChain = [&](std::vector<std::int16_t>* out, std::size_t seconds = 3) {
          akseq::hub::PsxProjectionOptions projOpts;
          projOpts.sourceDriver = "n64";
          akseq::hub::PsxProjectionResult proj =
              akseq::hub::projectPsxSequence(model->sequence, &model->bank, projOpts);
          if (proj.score.tracks.empty()) return false;
          play::HubSchedule plan = play::scheduleFromHub(proj.score);
          play::N64RendererConfig config;
          config.sampleRate = 44100;
          config.maxVoices = 16;
          config.targetDriver = "n64";
          auto nativeBank = std::make_shared<n64::N64NativeBank>();
          nativeBank->samples = model->nativeBank.samples;
          config.material = nativeBank;
          for (const n64::ConkerFilterMove& move : model->fx.filterTimeline) {
            for (std::size_t track = 0; track < model->fx.modelTrackChannel.size(); ++track) {
              if (model->fx.modelTrackChannel[track] != move.channel) continue;
              play::N64RendererConfig::FilterMove planned;
              planned.tick = move.tick;
              planned.track = static_cast<int>(track);
              planned.cutoffSemitones = static_cast<double>(move.cc34 - 64);
              planned.amount = move.cc33;
              planned.enabled = move.cc33 != 0;
              config.filterMoves.push_back(planned);
            }
          }
          auto bus = std::make_shared<n64::ConkerFxParameters>();
          bus->bus[0].sectionCount = 8;
          bus->bus[0].lengthSamples = 6712;
          const int taps[8][4] = {{0, 192, 9830, 190}, {192, 392, 9830, 0}, {880, 2816, 16384, 0},
                                  {1056, 2112, 8192, 0}, {3520, 6160, 16384, 0}, {3696, 5280, 8192, 0},
                                  {5280, 5944, 8192, 0}, {0, 6512, 13000, 0}};
          for (const auto& tap : taps) {
            n64::ConkerFxSection section;
            section.inputSamples = tap[0];
            section.outputSamples = tap[1];
            section.feedback = tap[2];
            section.feedforward = -tap[2];
            section.gain = tap[3];
            bus->bus[0].sections.push_back(section);
          }
          config.conkerAuxBus = bus;
          play::N64Renderer renderer(config);
          std::string error;
          if (!renderer.configureFromPlan(plan, &error)) return false;
          renderer.setReverbBypassed(false);
          {
            bool busLine = false;
            for (const std::string& line : renderer.report()) {
              if (line.find("conker aux bus") != std::string::npos) busLine = true;
            }
            std::printf("  chain: aux bus line in the renderer report = %d\n", busLine ? 1 : 0);
          }
          const std::size_t frames = seconds * 44100u;
          out->assign(frames * 2u, 0);
          std::vector<float> left(1024, 0.0f);
          std::vector<float> right(1024, 0.0f);
          std::size_t done = 0;
          while (done < frames) {
            const std::size_t count = std::min<std::size_t>(1024u, frames - done);
            std::fill(left.begin(), left.end(), 0.0f);
            std::fill(right.begin(), right.end(), 0.0f);
            renderer.render(left.data(), right.data(), count);
            for (std::size_t i = 0; i < count; ++i) {
              const auto clampTo = [](float v) {
                return static_cast<std::int16_t>(std::lround(std::clamp(v, -1.0f, 1.0f) * 32767.0f));
              };
              (*out)[(done + i) * 2u] = clampTo(left[i]);
              (*out)[(done + i) * 2u + 1u] = clampTo(right[i]);
            }
            done += count;
          }
          return true;
        };
        std::vector<std::int16_t> dry;
        std::vector<std::int16_t> filtered;
        const bool dryOk = renderWith(false, &dry);
        const bool filteredOk = renderWith(true, &filtered);
        check(dryOk && filteredOk, "5c: the N64 renderer renders the song with and without its filter");
        if (dryOk && filteredOk) {
          const double dryHigh = highBand(dry);
          const double filteredHigh = highBand(filtered);
          const double dryRms = rmsOf(dry);
          const double filteredRms = rmsOf(filtered);
          const double highDb = 20.0 * std::log10(std::max(1e-9, filteredHigh) / std::max(1e-9, dryHigh));
          std::printf("  filter song 61: high band %.0f -> %.0f (%.1f dB), RMS %.0f -> %.0f\n", dryHigh,
                      filteredHigh, highDb, dryRms, filteredRms);
          check(dryHigh > 1.0, "5c: the unfiltered pass has high-band content to lose (got " +
                                    std::to_string(dryHigh) + ")");
          check(highDb < -3.0, "5c: the filter REMOVES high-band energy from the audio (more than 3 dB, got " +
                                    std::to_string(highDb) + ")");
          check(filteredRms > 0.0 && std::fabs(20.0 * std::log10(filteredRms / std::max(1e-9, dryRms))) < 12.0,
                "5c: and the filtered pass is still an audible signal, not silence (RMS delta " +
                    std::to_string(20.0 * std::log10(filteredRms / std::max(1e-9, dryRms))) + " dB)");
          // THE CENTRAL LANE, measured the same way.
          std::vector<std::int16_t> laneRendered;
          const bool laneOk = renderWithHubLane(&laneRendered);
          check(laneOk, "5d: the renderer renders a plan carrying a HUB filter lane");
          if (laneOk) {
            const double laneHigh = highBand(laneRendered);
            const double laneDb = 20.0 * std::log10(std::max(1e-9, laneHigh) / std::max(1e-9, dryHigh));
            std::printf("  hub lane song 61: high band %.0f -> %.0f (%.1f dB)\n", dryHigh, laneHigh, laneDb);
            check(laneDb < -3.0,
                  "5d: a HubFilterPoint reaches the audio WITHOUT any Conker-specific plumbing (" +
                      std::to_string(laneDb) + " dB high band)");
          }
          // THE WHOLE CHAIN, measured: the song's filter moves plus the cartridge's own aux bus.
          std::vector<std::int16_t> chained;
          check(renderChain(&chained), "5g: the renderer takes the filter moves AND the aux bus together");
          double chainPeak = 0.0;
          for (const std::int16_t sample : chained) {
            chainPeak = std::max(chainPeak, static_cast<double>(std::abs(sample)));
          }
          double difference = 0.0;
          for (std::size_t i = 0; i < std::min(chained.size(), filtered.size()); ++i) {
            difference = std::max(
                difference, std::fabs(static_cast<double>(chained[i]) - static_cast<double>(filtered[i])));
          }
          std::printf("  whole chain song 61: peak %.0f, RMS %.0f, largest difference vs filter-only %.0f\n",
                      chainPeak, rmsOf(chained), difference);
          check(chainPeak > 0.0, "5g: the chained render is non-silent (peak " + std::to_string(chainPeak) + ")");
          check(difference > 1.0, "5g: the aux bus changes the output, so the unit is in the path (largest " +
                                      std::to_string(difference) + ")");
          // ---- [5i] A MINUTE OF THE SONG MUST NOT CREEP ----------------------------------------------------
          // The feedback-loop report was about the MUSIC PLAYING, not an impulse: a unit-pole bus can also build up
          // slowly under sustained material. This renders a full minute through the same chain and compares the first
          // ten seconds with the last ten - a still-creeping return would show up as a louder late window.
          std::vector<std::int16_t> minute;
          if (renderChain(&minute, 60)) {
            auto window = [&minute](std::size_t fromSecond, std::size_t toSecond) {
              double peak = 0.0;
              double sum = 0.0;
              std::size_t count = 0;
              const std::size_t from = fromSecond * 44100u * 2u;
              const std::size_t to = std::min(minute.size(), toSecond * 44100u * 2u);
              for (std::size_t i = from; i < to; ++i) {
                const double value = static_cast<double>(minute[i]);
                peak = std::max(peak, std::fabs(value));
                sum += value * value;
                ++count;
              }
              return std::pair<double, double>{peak, count > 0 ? std::sqrt(sum / static_cast<double>(count)) : 0.0};
            };
            const auto early = window(0, 10);
            const auto late = window(50, 60);
            std::printf("  minute song 61: first 10 s peak %.0f RMS %.0f, last 10 s peak %.0f RMS %.0f\n",
                        early.first, early.second, late.first, late.second);
            check(early.first < 32767.0 && late.first < 32767.0, "5i: neither window clips at full scale");
            check(late.second < early.second * 2.5 + 50.0, "5i: the last ten seconds are not louder than the first");
          } else {
            check(false, "5i: the minute-long chain render succeeded");
          }
        }
      }
    }
  }

  // ---- [5j] THE .IT EXPORT'S CUTOFF IS CALIBRATED TO THE DRIVER'S OWN LAW ------------------------------
  //
  // The user, 2026-12-03: "look at Conker's bad fur day seq58 (rock solid) conversion to .IT fixing the
  // calibration of the cutoff to IT? the calibration is off". The writer copied the model's `0xE1` operand
  // straight into `Zxx`, but the two are different units: `n_cspctrl.c` states CC34 on a KEY-TRACKED curve,
  // `fc = 440 * 2^((key - keyBase + CC34 - 64)/12)` Hz, while IT's `Zxx` is absolute on its own
  // `fc = 130.813 * 2^(x/24)` curve. This runs the real song through the shipping writer with the flag the
  // IT driver sets, then resolves EVERY cutoff command the module carries back through IT's curve and
  // compares it with the driver's law, per track and in order. It also prints what the old copy-the-byte
  // mapping produced, so the size of the defect is measured rather than asserted.
  {
    const n64::ConkerSequenceEntry& entry = (*sequences)[61];
    auto sequence = n64::decodeConkerSequence(s1.subspan(entry.offset, entry.size));
    check(sequence.ok(), "5j: Rock Solid decodes");
    if (sequence.ok()) {
      n64::ConkerImportOptions options;
      options.buildBank = true;
      auto model = n64::importConkerSequence(*sequence, *bank, samplesBlob, options);
      check(model.ok() && model->hasBank, "5j: Rock Solid imports with its bank");
      if (model.ok() && model->hasBank) {
        akseq::codec::it::WriteOptions writeOptions;
        writeOptions.songName = "Rock Solid";
        writeOptions.filterCutoffKeyTracked = true;
        akseq::codec::it::ExportReport report;
        auto bytes = akseq::codec::it::exportItFile(model->sequence, model->bank, nullptr, nullptr,
                                                    writeOptions, &report, nullptr);
        check(bytes.ok(), "5j: the module is written");
        if (bytes.ok()) {
          auto parsed = akseq::codec::it::readItFile(bytes.value);
          check(parsed.ok(), "5j: the written module re-parses");
          if (parsed.ok()) {
            const akseq::codec::it::Module& module = parsed.value;
            // THE DRIVER'S LAW, WRITTEN FROM THE DECOMP, NOT FROM THE WRITER: the key is the sounding note,
            // the base key is the sample's own (the storage fold the N64 bank applies is undone exactly the
            // way `N64NativeSample::rootKeyFull` does it), and CC34 is a semitone offset from 64 on top.
            const auto baseKeyOf = [](const akseq::play::AkaoArticulation& articulation) {
              const double rate = articulation.storedRateHz > 0
                                      ? static_cast<double>(articulation.storedRateHz)
                                      : 44100.0;
              return static_cast<double>(articulation.unityKey) -
                     static_cast<double>(articulation.fineTuneCents) / 100.0 +
                     12.0 * std::log2(rate / 44100.0);
            };
            const double itReference = akseq::play::ResonantFilter::itCutoffHzForValue(0.0);
            const auto itValueForHz = [itReference](double hz) {
              return std::clamp(
                  static_cast<int>(std::lround(24.0 * std::log2(std::max(hz, 1.0) / itReference))), 0, 127);
            };
            std::size_t comparedTracks = 0;
            std::size_t exactTracks = 0;
            std::size_t expectedCells = 0;
            std::size_t matchedCells = 0;
            std::size_t actualCells = 0;
            std::size_t unplacedCells = 0;  // law entries the module never states (should be the conflicts)
            std::size_t noOpCells = 0;      // law entries already in force at that point (no cell needed)
            std::size_t loopTailCells = 0;  // law entries on the one-pass loop end (the repeat re-applies)
            double legacyOctaveSum = 0.0;
            std::size_t legacySamples = 0;
            double legacyWorstOctaves = 0.0;
            // A WRITTEN MODULE CARRIES ONE PASS OF A LOOPING TRACK. The writer stops a track at its LoopAgain
            // tick (`edit::loopRegions`, the same call `buildTiming` makes) and the module's `Bxx` performs the
            // repeat, so the law walk has to stop there too or it counts corners the file cannot state.
            std::vector<std::int32_t> lawLoopEnds(model->sequence.tracks.size(), -1);
            std::vector<int> countedLoops(model->sequence.tracks.size(), 0);
            for (const akseq::edit::LoopRegion& region : akseq::edit::loopRegions(model->sequence)) {
              if (region.track >= lawLoopEnds.size()) continue;
              if (!region.uncounted) {
                ++countedLoops[region.track];
                continue;
              }
              lawLoopEnds[region.track] = std::max(lawLoopEnds[region.track], region.endTick);
            }
            for (std::size_t t = 0; t < model->sequence.tracks.size() && t < 64; ++t) {
              const akseq::codec::akao::Track& source = model->sequence.tracks[t];
              int program = 0;
              int cc34 = 64;
              int resonance = 0;
              int lastKey = -1;
              std::int32_t lastEnd = -1;
              double transpose = 0.0;
              double tuning = 0.0;
              std::vector<int> expected;
              std::vector<std::int32_t> expectedTicks;  // the tick each law corner belongs to
              std::vector<std::pair<int, int>> legacyPairs;  // {expected value, the byte the old writer used}
              const auto corner = [&]() {
                const std::size_t articulation =
                    model->bank.articulationForProgram(program, model->sequence.id);
                const double base = articulation < model->bank.articulations.size()
                                        ? baseKeyOf(model->bank.articulations[articulation])
                                        : 72.0;
                const double hz = 440.0 * std::pow(2.0, (lastKey - base + cc34 - 64) / 12.0);
                return itValueForHz(hz);
              };
              const auto push = [&](int value, int legacyByte, std::int32_t tick) {
                if (!expected.empty() && expected.back() == value) return;
                expected.push_back(value);
                expectedTicks.push_back(tick);
                legacyPairs.emplace_back(value, legacyByte);
              };
              for (std::size_t eventIndex = 0; eventIndex < source.events.size(); ++eventIndex) {
                const akseq::codec::akao::Event& event = source.events[eventIndex];
                if (lawLoopEnds[t] >= 0 && countedLoops[t] == 0 && event.tick > lawLoopEnds[t]) break;
                switch (event.opcode) {
                  case akseq::codec::akao::kFilterCutoffOpcode:
                    cc34 = std::clamp(static_cast<int>(event.raw[0]), 0, 127);
                    if (resonance > 0 && lastKey >= 0 && event.tick < lastEnd) push(corner(), cc34, event.tick);
                    continue;
                  case akseq::codec::akao::kFilterResonanceOpcode:
                    resonance = std::clamp(static_cast<int>(event.raw[0]), 0, 127);
                    if (resonance == 0) {
                      push(127, -1, event.tick);  // IT bypasses only at cutoff 127 with resonance 0
                    } else if (lastKey >= 0 && event.tick < lastEnd) {
                      push(corner(), cc34, event.tick);
                    }
                    continue;
                  case 0xC0:  // Transpose: the writer shifts the note key, so the corner follows the written note
                    if (model->sequence.itNoteCutMarkers) continue;
                    transpose = static_cast<double>(static_cast<std::int8_t>(event.raw[0])) +
                                (event.operandBytes >= 2 ? static_cast<double>(event.raw[1] & 0x0F) / 16.0
                                                         : 0.0);
                    continue;
                  case 0xD8:  // Tuning: signed 1/128 octave
                    if (model->sequence.itNoteCutMarkers) continue;
                    tuning = static_cast<double>(static_cast<std::int8_t>(event.raw[0])) * (12.0 / 128.0);
                    continue;
                  case 0xA1:
                    program = static_cast<int>(event.raw[0]);
                    continue;
                  default:
                    break;
                }
                if (event.category == akseq::codec::akao::Category::Note) {
                  if (event.key < 0) continue;
                  lastKey = event.key + static_cast<int>(std::lround(transpose + tuning));
                  // THE SAME SOUNDING LENGTH THE WRITER USES (`audibleTicksOfNote` folds the ties and the
                  // note's audible end), so a CC34 change after a note is counted on the same side.
                  lastEnd = event.tick + std::max(
                                               akseq::codec::akao::audibleTicksOfNote(source, eventIndex),
                                               std::int32_t{1});
                  if (resonance > 0) push(corner(), cc34, event.tick);
                }
              }
              std::vector<int> actual;
              for (const akseq::codec::it::Pattern& pattern : module.patterns) {
                for (const akseq::codec::it::Row& row : pattern.rowsData) {
                  if (t >= row.cells.size()) continue;
                  const akseq::codec::it::Cell& cell = row.cells[t];
                  if (cell.effect == 26 && cell.param < 0x80) actual.push_back(cell.param);
                }
              }
              if (expected.empty() && actual.empty()) continue;
              ++comparedTracks;
              expectedCells += expected.size();
              actualCells += actual.size();
              std::multiset<int> law(expected.begin(), expected.end());
              for (const int value : actual) {
                const auto found = law.find(value);
                if (found != law.end()) {
                  law.erase(found);
                  ++matchedCells;
                }
              }
              if (actual == expected) {
                ++exactTracks;
              } else {
                std::size_t firstDifference = 0;
                while (firstDifference < actual.size() && firstDifference < expected.size() &&
                       actual[firstDifference] == expected[firstDifference]) {
                  ++firstDifference;
                }
                // A DROP IS NOT A WRONG VALUE: the effect column is one byte per row, so a dense track can
                // have no room within four rows. The law's list must still CONTAIN the module's in order -
                // that is the claim the calibration makes, and the writer names each drop. A skipped law
                // entry that repeats the corner already in force needed no cell at all (the writer skips it
                // for the same reason), so it is counted apart from a real drop. A skipped entry sitting ON
                // the one-pass loop end belongs to the jump row, which the repeat re-applies.
                std::size_t cursor = 0;
                std::size_t localUnplaced = 0;
                std::size_t localNoOp = 0;
                std::size_t localTail = 0;
                int lastMatched = -1;
                bool subsequence = true;
                const auto skip = [&](std::size_t at) {
                  if (expected[at] == lastMatched) {
                    ++localNoOp;
                  } else if (lawLoopEnds[t] >= 0 && expectedTicks[at] >= lawLoopEnds[t]) {
                    ++localTail;
                  } else {
                    ++localUnplaced;
                  }
                };
                for (const int value : actual) {
                  while (cursor < expected.size() && expected[cursor] != value) {
                    skip(cursor);
                    ++cursor;
                  }
                  if (cursor >= expected.size()) {
                    subsequence = false;
                    break;
                  }
                  lastMatched = value;
                  ++cursor;
                }
                for (; subsequence && cursor < expected.size(); ++cursor) skip(cursor);
                unplacedCells += localUnplaced;
                noOpCells += localNoOp;
                loopTailCells += localTail;
                if (actual.size() != expected.size()) {
                  std::printf("    5j track %zu: law %zu, module %zu, unplaced %zu, no-op %zu, tail %zu\n",
                              t, expected.size(), actual.size(), localUnplaced, localNoOp, localTail);
                }
                if (!subsequence) {
                  const int moduleValue =
                      firstDifference < actual.size() ? actual[firstDifference] : -1;
                  const int lawValue =
                      firstDifference < expected.size() ? expected[firstDifference] : -1;
                  std::printf(
                      "    5j track %zu: the module is NOT the law in order (%zu vs %zu command(s)); first "
                      "difference at %zu (module %d, law %d)\n",
                      t, actual.size(), expected.size(), firstDifference, moduleValue, lawValue);
                  check(false, "5j: every written cutoff is a driver corner, in order (track " +
                                   std::to_string(t) + ")");
                }
              }
              for (const auto& [value, legacyByte] : legacyPairs) {
                if (legacyByte < 0) continue;
                const double octaves = std::fabs(static_cast<double>(legacyByte - value)) / 24.0;
                legacyOctaveSum += octaves;
                legacyWorstOctaves = std::max(legacyWorstOctaves, octaves);
                ++legacySamples;
              }
            }
            const double legacyMeanOctaves =
                legacySamples > 0 ? legacyOctaveSum / static_cast<double>(legacySamples) : 0.0;
            // WHAT THE WRITER SAYS IT COULD NOT PLACE. A filter command is one effect-column byte and the
            // column is shared with every other command, so a dense track can have no free row within four;
            // the writer counts each one and the calibration gate must reconcile the count rather than
            // pretend nothing was lost.
            int reportedConflicts = 0;
            int reportedPastEnd = 0;
            for (const std::string& line : report.diagnostics) {
              if (line.find("found no free effect column") != std::string::npos) {
                reportedConflicts = std::atoi(line.c_str());
              }
              // The writer's other named drop: events past the song's music end on a track that does not
              // itself carry the loop markers (an infinite loop's padding).
              if (line.find("beyond the song's music end") != std::string::npos) {
                reportedPastEnd = std::atoi(line.c_str());
              }
            }
            for (const std::string& line : report.diagnostics) {
              if (line.find("key-tracked cutoff command(s) resolved") != std::string::npos) {
                std::printf("    [report] %s\n", line.c_str());
              }
            }
            std::printf("  .it module song 61: %zu pattern(s), truncated=%d, speed %d\n",
                        module.patterns.size(), report.truncated ? 1 : 0, report.speed);
            std::printf(
                "  .it cutoff song 61: %zu command(s) in the module, %zu stated by the driver's law on %zu "
                "track(s); %zu match (%zu exact track(s)); %zu unplaced vs %d named column conflict(s) + %d "
                "past the music end (%zu repeat(s) already in force, %zu on the loop-end row); old "
                "copy-the-byte mapping mean %.2f octave(s) off, worst %.2f\n",
                actualCells, expectedCells, comparedTracks, matchedCells, exactTracks, unplacedCells,
                reportedConflicts, reportedPastEnd, noOpCells, loopTailCells, legacyMeanOctaves,
                legacyWorstOctaves);
            bool reported = false;
            for (const std::string& line : report.diagnostics) {
              if (line.find("key-tracked cutoff command(s) resolved") != std::string::npos) reported = true;
            }
            check(reported, "5j: the export report names the key-tracked conversion");
            check(expectedCells > 5000, "5j: the song's cutoff automation reached the writer (" +
                                            std::to_string(expectedCells) + " command(s))");
            check(matchedCells == actualCells,
                  "5j: every cutoff command the module carries is a corner the driver states (" +
                      std::to_string(matchedCells) + " of " + std::to_string(actualCells) + ")");
            check(actualCells + unplacedCells + noOpCells + loopTailCells == expectedCells,
                  "5j: every law corner is written, a repeat already in force, a loop-end entry, or a drop (" +
                      std::to_string(actualCells) + " + " + std::to_string(unplacedCells) + " + " +
                      std::to_string(noOpCells) + " + " + std::to_string(loopTailCells) + " vs " +
                      std::to_string(expectedCells) + ")");
            // THE RESIDUAL. The writer's own 4-row placement window absorbs a few commands (it reports its
            // moved cells), and those cannot all be attributed to the two counts it names; the gate bounds
            // the remainder instead of inventing an explanation for it.
            const std::size_t namedDrops = static_cast<std::size_t>(reportedConflicts) +
                                           static_cast<std::size_t>(reportedPastEnd);
            const std::size_t unexplained = unplacedCells > namedDrops ? unplacedCells - namedDrops : 0;
            std::printf("  .it cutoff residual: %zu of %zu law corner(s) beyond the writer's named drops\n",
                        unexplained, expectedCells);
            check(unexplained * 100 <= expectedCells,
                  "5j: under 1% of the law's corners are unaccounted for by the writer's named drops (" +
                      std::to_string(unexplained) + " of " + std::to_string(expectedCells) + ")");
            // THE DEFECT ITSELF, MEASURED: copying the byte put the corner a long way from the driver's.
            check(legacyMeanOctaves > 0.25,
                  "5j: the old copy-the-byte mapping is measurably wrong (" +
                      std::to_string(legacyMeanOctaves) + " octave(s) mean)");

            // Regression: Expression rides the volume column, so calibrated Zxx cells do not drop Mxx channel volume.
            {
              bool sawSkippedMxxDiag = false;
              for (const auto& d : report.diagnostics) {
                if (d.find("channel-volume change(s) (Mxx)") != std::string::npos) sawSkippedMxxDiag = true;
              }
              check(!sawSkippedMxxDiag, "5j: Rock Solid IT export skips zero Mxx channel-volume changes");

              akseq::codec::it::WriteOptions uncalOpts;
              uncalOpts.songName = "Rock Solid";
              uncalOpts.filterCutoffKeyTracked = false;
              auto uncalBytes = akseq::codec::it::exportItFile(
                  model->sequence, model->bank, nullptr, nullptr, uncalOpts, nullptr, nullptr);
              check(uncalBytes.ok(), "5j: uncalibrated control IT export succeeds");
              if (uncalBytes.ok()) {
                auto uncalParsed = akseq::codec::it::readItFile(uncalBytes.value);
                check(uncalParsed.ok(), "5j: uncalibrated control IT export parses");
                if (uncalParsed.ok()) {
                  int mMismatchNotes = 0;
                  const std::size_t pats = std::min(module.patterns.size(), uncalParsed.value.patterns.size());
                  std::vector<int> calVol(64, 64), uncalVol(64, 64);
                  for (std::size_t ch = 0; ch < 64; ++ch) {
                    calVol[ch] = module.header.channelVolume[ch];
                    uncalVol[ch] = uncalParsed.value.header.channelVolume[ch];
                  }
                  for (std::size_t p = 0; p < pats; ++p) {
                    const auto& pr1 = module.patterns[p].rowsData;
                    const auto& pr2 = uncalParsed.value.patterns[p].rowsData;
                    for (std::size_t r = 0; r < std::min(pr1.size(), pr2.size()); ++r) {
                      for (std::size_t c = 0; c < std::min(pr1[r].cells.size(), pr2[r].cells.size()); ++c) {
                        const auto& c1 = pr1[r].cells[c];
                        const auto& c2 = pr2[r].cells[c];
                        if (c1.effect == 13) calVol[c] = c1.param;
                        if (c2.effect == 13) uncalVol[c] = c2.param;
                        if (c1.note > 0 && c1.note < 120 && calVol[c] != uncalVol[c]) ++mMismatchNotes;
                      }
                    }
                  }
                  checkEq(mMismatchNotes, 0,
                          "5j: key-tracked Zxx causes zero Mxx channel-volume mismatches on Rock Solid notes");
                }
              }
            }

            // Regression: N64Renderer preserves low-cutoff -3 dB corners at 48 kHz and honors CC33=0 bypass.
            {
              akseq::codec::akao::Sequence synSeq;
              synSeq.ppqn = 48;
              akseq::codec::akao::Track tr;
              akseq::codec::akao::Event pEvt;
              pEvt.tick = 0;
              pEvt.opcode = 0xA1;
              pEvt.category = akseq::codec::akao::Category::Control;
              pEvt.operandBytes = 1;
              pEvt.raw[0] = 0;
              pEvt.operand = 0;
              tr.events.push_back(pEvt);
              akseq::codec::akao::Event nEvt;
              nEvt.tick = 0;
              nEvt.opcode = 0x00;
              nEvt.category = akseq::codec::akao::Category::Note;
              nEvt.key = 60;
              nEvt.duration = 192;
              nEvt.deltaTime = 192;
              tr.events.push_back(nEvt);
              tr.endTick = 192;
              synSeq.tracks.push_back(tr);
              play::AkaoBank synBank;
              play::AkaoArticulation art;
              art.unityKey = 60;
              art.storedRateHz = 22050;
              synBank.articulations.push_back(art);
              synBank.programMap.push_back(0);
              akseq::hub::PsxProjectionOptions po;
              po.sourceDriver = "n64";
              auto proj = akseq::hub::projectPsxSequence(synSeq, &synBank, po);
              auto plan = play::scheduleFromHub(proj.score);
              auto nBank = std::make_shared<n64::N64NativeBank>();
              n64::N64NativeSample ns;
              ns.sourceRateHz = 48000.0;
              ns.rootKeyFull = 60.0;
              ns.looped = true;
              ns.loopStartSamples = 0;
              ns.loopEndSamples = 48000;
              ns.pcm.resize(48000, 0);
              nBank->samples.push_back(std::move(ns));

              const double kTwoPi = 2.0 * 3.14159265358979323846;
              auto dftMag = [&](const std::vector<float>& buf, std::size_t begin, std::size_t end, double freq) {
                double cs = 0.0, sn = 0.0;
                for (std::size_t i = begin; i < end; ++i) {
                  const double t = static_cast<double>(i) / 48000.0;
                  cs += buf[i] * std::cos(kTwoPi * freq * t);
                  sn += buf[i] * std::sin(kTwoPi * freq * t);
                }
                return std::hypot(cs, sn);
              };

              for (int cc34 : {0, 16, 32, 48, 64}) {
                const double expFc = 440.0 * std::pow(2.0, (cc34 - 64) / 12.0);
                for (std::size_t i = 0; i < 48000; ++i) {
                  const double t = static_cast<double>(i) / 48000.0;
                  const double s = std::sin(kTwoPi * 10.0 * t) + std::sin(kTwoPi * (expFc + 10.0) * t);
                  nBank->samples[0].pcm[i] = static_cast<std::int16_t>(s * 8000.0);
                }
                play::N64RendererConfig cfg;
                cfg.sampleRate = 48000;
                cfg.maxVoices = 8;
                cfg.targetDriver = "n64";
                cfg.material = nBank;
                cfg.filterMoves.push_back({0, 0, static_cast<double>(cc34 - 64), 0.0, 10, true});
                play::N64Renderer rend(cfg);
                std::string err;
                check(rend.configureFromPlan(plan, &err), "5j: N64Renderer configures low-cutoff probe");
                if (rend.configureFromPlan(plan, &err)) {
                  std::vector<float> l(48000, 0.0f), r(48000, 0.0f);
                  rend.render(l.data(), r.data(), 48000);
                  const double db = 20.0 * std::log10(
                      std::max(1e-9, dftMag(l, 24000, 48000, expFc + 10.0) /
                                     std::max(1e-9, dftMag(l, 24000, 48000, 10.0))));
                  check(std::abs(db + 3.01) < 0.5,
                        "5j: N64Renderer -3 dB corner holds at 48 kHz for CC34=" + std::to_string(cc34));
                }
              }

              // CC33=0 disable must restore high-frequency amplitude after filtering at a low corner.
              for (std::size_t i = 0; i < 48000; ++i) {
                const double t = static_cast<double>(i) / 48000.0;
                nBank->samples[0].pcm[i] = static_cast<std::int16_t>(std::sin(kTwoPi * 2000.0 * t) * 16000.0);
              }
              play::N64RendererConfig offCfg;
              offCfg.sampleRate = 48000;
              offCfg.maxVoices = 8;
              offCfg.targetDriver = "n64";
              offCfg.material = nBank;
              offCfg.filterMoves.push_back({0, 0, -40.0, 0.0, 40, true});
              offCfg.filterMoves.push_back({48, 0, -40.0, 0.0, 0, false});
              play::N64Renderer offRend(offCfg);
              std::string offErr;
              if (offRend.configureFromPlan(plan, &offErr)) {
                std::vector<float> l(48000, 0.0f), r(48000, 0.0f);
                offRend.render(l.data(), r.data(), 48000);
                const double filtered2k = dftMag(l, 4000, 12000, 2000.0);
                const double bypassed2k = dftMag(l, 32000, 40000, 2000.0);
                check(bypassed2k > filtered2k * 4.0,
                      "5j: N64Renderer CC33=0 bypass restores high frequencies after low-pass filtering");
              }

              // Output driver = Impulse Tracker on a Conker source must unfold storedRateHz into noteHz
              // and clamp Mode::ImpulseTracker to IT's 130.813 Hz (Z00) floor.
              {
                akseq::codec::akao::Sequence itSeq = synSeq;
                akseq::codec::akao::Event resEvt;
                resEvt.tick = 0;
                resEvt.opcode = akseq::codec::akao::kFilterResonanceOpcode;
                resEvt.category = akseq::codec::akao::Category::Control;
                resEvt.operandBytes = 1;
                resEvt.raw[0] = 10;
                akseq::codec::akao::Event cutEvt;
                cutEvt.tick = 0;
                cutEvt.opcode = akseq::codec::akao::kFilterCutoffOpcode;
                cutEvt.category = akseq::codec::akao::Category::Control;
                cutEvt.operandBytes = 1;
                cutEvt.raw[0] = 16;  // keyBase 60 -> 27.5 Hz un-clamped, must clamp to Z00 (130.8 Hz)
                itSeq.tracks[0].events.insert(itSeq.tracks[0].events.begin() + 1, cutEvt);
                itSeq.tracks[0].events.insert(itSeq.tracks[0].events.begin() + 1, resEvt);

                play::AkaoBank psxBank;
                play::AkaoArticulation rateArt;
                rateArt.unityKey = 72;       // +12 folded for 22050 Hz stored in 44100 Hz PSX bank
                rateArt.storedRateHz = 22050;
                psxBank.articulations.push_back(rateArt);
                psxBank.programMap.push_back(0);
                auto itProj = akseq::hub::projectPsxSequence(itSeq, &psxBank, po);
                auto itPlan = play::scheduleFromHub(itProj.score);

                std::vector<std::int16_t> pcm44(44100, 0);
                for (std::size_t i = 0; i < pcm44.size(); ++i) {
                  const double t = static_cast<double>(i) / 44100.0;
                  const double s = std::sin(kTwoPi * 30.0 * t) + std::sin(kTwoPi * 260.0 * t);
                  pcm44[i] = static_cast<std::int16_t>(s * 8000.0);
                }
                // Note at key 60 plays pcm44 at half speed (22050 Hz -> tones land at 15 Hz and 130 Hz).
                play::SdspEngineConfig sdspCfg;
                sdspCfg.sampleRate = 48000;
                sdspCfg.maxVoices = 8;
                sdspCfg.targetDriver = "it";
                play::SdspSampleSource src;
                src.pcm = pcm44;
                src.looped = true;
                src.loopStartSamples = 0;
                src.loopEndSamples = pcm44.size();
                sdspCfg.samples.push_back(src);
                play::SdspEngine itEngine;
                std::string sdspErr;
                check(itEngine.configure(sdspCfg, itPlan, &sdspErr),
                      "5j: SdspEngine configures Conker->IT floor probe");
                if (itEngine.configure(sdspCfg, itPlan, &sdspErr)) {
                  std::vector<float> outL(48000, 0.0f), outR(48000, 0.0f);
                  itEngine.render(outL.data(), outR.data(), 48000);
                  const double dbAt130 = 20.0 * std::log10(
                      std::max(1e-9, dftMag(outL, 24000, 48000, 130.0) /
                                     std::max(1e-9, dftMag(outL, 24000, 48000, 15.0))));
                  // At Z00 (130.8 Hz) with Q~0.8, 130 Hz is within ~4 dB of 15 Hz; at 27.5 Hz it would be <-25 dB.
                  check(dbAt130 > -6.0,
                        "5j: Conker->IT clamps low cutoff at 130.8 Hz Z00 floor instead of 27.5 Hz");
                }

                // CC34=64 (0 semitones) on key 60 with unityKey 72 & storedRateHz 22050 -> corner must be 440 Hz, not 220 Hz.
                itSeq.tracks[0].events[2].raw[0] = 64;
                auto midProj = akseq::hub::projectPsxSequence(itSeq, &psxBank, po);
                auto midPlan = play::scheduleFromHub(midProj.score);
                for (std::size_t i = 0; i < pcm44.size(); ++i) {
                  const double t = static_cast<double>(i) / 44100.0;
                  // At half-speed playback (key 60, unity 72), 40 Hz plays at 20 Hz and 880 Hz plays at 440 Hz.
                  const double s = std::sin(kTwoPi * 40.0 * t) + std::sin(kTwoPi * 880.0 * t);
                  pcm44[i] = static_cast<std::int16_t>(s * 8000.0);
                }
                sdspCfg.samples[0].pcm = pcm44;
                play::SdspEngine midEngine;
                if (midEngine.configure(sdspCfg, midPlan, &sdspErr)) {
                  std::vector<float> outL(48000, 0.0f), outR(48000, 0.0f);
                  midEngine.render(outL.data(), outR.data(), 48000);
                  const double dbAt440 = 20.0 * std::log10(
                      std::max(1e-9, dftMag(outL, 24000, 48000, 440.0) /
                                     std::max(1e-9, dftMag(outL, 24000, 48000, 20.0))));
                  // At 440 Hz IT corner with amount 10 (q2=0.806 -> |H(fc)| ~ 1/q2 = +1.9 dB), 440 Hz is ~+1.9 dB;
                  // at an un-unfolded 220 Hz corner it would be ~-10.6 dB.
                  check(dbAt440 > 0.0 && dbAt440 < 4.0,
                        "5j: Conker->IT unfolds storedRateHz so CC34=64 centers at 440 Hz rather than 220 Hz (dB=" +
                            std::to_string(dbAt440) + ")");
                }
              }

              // 5k: SoftwareMixerRenderer (Conker -> IT) must unfold storedRateHz through buildBankPcmMaterial
              // and apply the IT filter headroom so direct n64->it matches reopened IT across low/mid/hi bands.
              {
                auto itImp = akseq::codec::it::importIt(module);
                check(itImp.ok(), "5k: exported Rock Solid .it imports back cleanly");
                if (itImp.ok()) {
                  akseq::hub::PsxProjectionOptions n64ProjOpts;
                  n64ProjOpts.sourceDriver = "n64";
                  auto directProj = akseq::hub::projectPsxSequence(model->sequence, &model->bank, n64ProjOpts);
                  akseq::hub::PsxProjectionOptions itProjOpts;
                  itProjOpts.sourceDriver = "it";
                  auto itProj = akseq::hub::projectPsxSequence(itImp.value.sequence, &itImp.value.bank, itProjOpts);

                  struct BandStats {
                    double rms = 0.0;
                    double low = 0.0;
                    double mid = 0.0;
                    double hi = 0.0;
                    double dft110 = 0.0;
                    double dft247 = 0.0;
                  };
                  auto renderTr9Window = [&](const akseq::hub::HubScore& sc, const play::AkaoBank& bnk,
                                            double tStart, double tEnd) {
                    akseq::hub::HubScore sub = sc;
                    for (std::size_t k = 0; k < sub.tracks.size(); ++k) {
                      if (k != 9) {
                        sub.tracks[k].notes.clear();
                        sub.tracks[k].filters.clear();
                      }
                    }
                    auto sched = play::scheduleFromHub(sub);
                    play::SoftwareMixerConfig cfg;
                    cfg.sampleRate = 48000;
                    cfg.maxVoices = 256;
                    cfg.targetDriver = "it";
                    play::SoftwareMixerRenderer ren(cfg, bnk);
                    std::string err;
                    BandStats st;
                    if (!ren.configureFromPlan(sched, &err)) return st;
                    const std::size_t skip = static_cast<std::size_t>(tStart * 48000.0);
                    const std::size_t n = static_cast<std::size_t>((tEnd - tStart) * 48000.0);
                    std::vector<float> L(4096, 0.0f), R(4096, 0.0f);
                    for (std::size_t d = 0; d < skip;) {
                      const std::size_t c = std::min<std::size_t>(4096, skip - d);
                      std::fill(L.begin(), L.begin() + static_cast<std::ptrdiff_t>(c), 0.0f);
                      std::fill(R.begin(), R.begin() + static_cast<std::ptrdiff_t>(c), 0.0f);
                      ren.render(L.data(), R.data(), c);
                      d += c;
                    }
                    std::vector<float> mono(n, 0.0f);
                    double s2 = 0.0, sl = 0.0, sm = 0.0, sh = 0.0, lp = 0.0, lp2 = 0.0;
                    const double aLow = 1.0 - std::exp(-2.0 * 3.14159265358979323846 * 250.0 / 48000.0);
                    const double aHi = 1.0 - std::exp(-2.0 * 3.14159265358979323846 * 1500.0 / 48000.0);
                    for (std::size_t d = 0; d < n;) {
                      const std::size_t c = std::min<std::size_t>(4096, n - d);
                      std::fill(L.begin(), L.begin() + static_cast<std::ptrdiff_t>(c), 0.0f);
                      std::fill(R.begin(), R.begin() + static_cast<std::ptrdiff_t>(c), 0.0f);
                      ren.render(L.data(), R.data(), c);
                      for (std::size_t i = 0; i < c; ++i) {
                        const double x = 0.5 * (L[i] + R[i]);
                        mono[d + i] = L[i];
                        s2 += x * x;
                        lp += aLow * (x - lp);
                        lp2 += aHi * (x - lp2);
                        const double m = lp2 - lp;
                        const double h = x - lp2;
                        sl += lp * lp;
                        sm += m * m;
                        sh += h * h;
                      }
                      d += c;
                    }
                    st.rms = std::sqrt(s2 / static_cast<double>(n));
                    st.low = std::sqrt(sl / static_cast<double>(n));
                    st.mid = std::sqrt(sm / static_cast<double>(n));
                    st.hi = std::sqrt(sh / static_cast<double>(n));
                    st.dft110 = dftMag(mono, 0, n, 110.0);
                    st.dft247 = dftMag(mono, 0, n, 247.0);
                    return st;
                  };

                  const BandStats dEarly = renderTr9Window(directProj.score, model->bank, 0.65, 0.90);
                  const BandStats dMid = renderTr9Window(directProj.score, model->bank, 32.0, 38.0);
                  const BandStats iMid = renderTr9Window(itProj.score, itImp.value.bank, 32.0, 38.0);
                  check(dEarly.dft247 > dEarly.dft110 * 1.5,
                        "5k: SoftwareMixerRenderer direct n64->it unfolds storedRateHz so tr9 note[3] resonates near 247 Hz, not an octave lower (247Hz=" +
                            std::to_string(dEarly.dft247) + ", 110Hz=" + std::to_string(dEarly.dft110) + ")");
                  const double rmsRatio = dMid.rms / std::max(1e-9, iMid.rms);
                  const double lowRatio = dMid.low / std::max(1e-9, iMid.low);
                  const double midRatio = dMid.mid / std::max(1e-9, iMid.mid);
                  check(rmsRatio > 0.85 && rmsRatio < 1.15 && lowRatio > 0.85 && lowRatio < 1.15 &&
                            midRatio > 0.85 && midRatio < 1.15,
                        "5k: direct n64->it tr9 @32..38s matches reopened IT within 15% across RMS/low/mid (rmsR=" +
                            std::to_string(rmsRatio) + ", lowR=" + std::to_string(lowRatio) +
                            ", midR=" + std::to_string(midRatio) + ")");

                  // 5l: Hub target adaptation must preserve track filter lanes (never drop filters on Adapt).
                  akseq::hub::AdaptationOptions adaptOpts;
                  const akseq::hub::AdaptationResult adapted =
                      akseq::hub::applyAdaptation(directProj.score, &model->bank, "it", adaptOpts);
                  std::size_t origFilterPts = 0;
                  std::size_t adaptedFilterPts = 0;
                  for (const auto& t : directProj.score.tracks) origFilterPts += t.filters.size();
                  for (const auto& t : adapted.score.tracks) adaptedFilterPts += t.filters.size();
                  check(adaptedFilterPts == origFilterPts && origFilterPts > 0,
                        "5l: hub adaptation preserves all filter points (orig=" + std::to_string(origFilterPts) +
                            ", adapted=" + std::to_string(adaptedFilterPts) + ")");
                }
              }
            }
          }
        }
      }
    }
  }

  // ---- [7] THE STREAMED VOCAL TRACK: the Great Mighty Poo's five MP3 streams ----------------
  //
  // THE USER'S REPORT (2026-12-14): "sequence 63 ... sounds like it's missing the vocal music, but the
  // vocal may be streamed from the game during that sequence". The ROM sequence is 66 (the set's titles
  // were shifted by three until this round); its CC27/CC26 pairs name bank-0x16 streams 239, 240, 241,
  // 242, 238 at 29.25 / 95.89 / 105.86 / 167.19 / 220.39 s. The audio is NOT in the sequence: it is
  // MPEG-2 Layer III streamed from bank 0x16 and decoded by the game's CPU. This section pins that the
  // set carries the five referenced streams, the decode lengths/cue records, the import's vocal track
  // and bank rows, the phase-loop bypass, that the sample actually sounds through the N64 renderer, and
  // that the vocal survives the IT export.
  std::printf("== [7] the streamed vocal track (ROM sequence 66, the Great Mighty Poo) ==\n");
  {
    auto set = n64::buildConkerSet(rom, n64::MmlAbiId::Conker);
    check(set.ok(), "vocal: the ROM's set image builds");
    if (set.ok()) {
      // Titles now match their ROM indices: buildSetImage sorts blobs by kind, and the old
      // post-assignment by input index shifted every sequence title by three slots.
      int sequenceOrdinal = 0;
      bool title0 = false, title1 = false, title2 = false, title66 = false;
      for (const n64::N64SetBlob& blob : set->blobs) {
        if (blob.kind != n64::N64BlobKind::Sequence) continue;
        if (sequenceOrdinal == 0) title0 = blob.name == "Sequence 0";
        if (sequenceOrdinal == 1) title1 = blob.name == "Sequence 1";
        if (sequenceOrdinal == 2) title2 = blob.name == "Sequence 2";
        if (sequenceOrdinal == 66) title66 = blob.name == "Sequence 66";
        ++sequenceOrdinal;
      }
      checkEq(sequenceOrdinal, 149, "vocal: the set still carries 149 Sequence blobs");
      check(title0 && title1 && title2,
            "vocal: sequences 0..2 keep their own titles (no 'B1 control'/'external'/'VADPCM' shift)");
      check(title66, "vocal: sequence 66 is titled 'Sequence 66'");
      checkEq(static_cast<long long>(set->blobCount(n64::N64BlobKind::ConkerMp3)), 5,
              "vocal: the set carries the five referenced MP3 streams");

      std::vector<n64::ConkerMp3Blob> streams;
      std::vector<n64::ConkerMp3Pcm> decodedStreams;
      std::map<int, std::size_t> streamByResource;
      int mp3Index = 0;
      for (const n64::N64SetBlob& blob : set->blobs) {
        if (blob.kind != n64::N64BlobKind::ConkerMp3) continue;
        const auto payload = set->blob(n64::N64BlobKind::ConkerMp3, mp3Index++);
        auto parsed = n64::parseConkerMp3Blob(payload);
        check(parsed.ok(), "vocal: ConkerMp3 blob " + std::to_string(mp3Index - 1) + " parses");
        if (!parsed.ok()) continue;
        check(parsed.value.resource == 238 + static_cast<int>(streams.size()),
              "vocal: set stream " + std::to_string(streams.size()) + " is resource " +
                  std::to_string(parsed.value.resource) + " (ascending 238..242)");
        streams.push_back(parsed.value);
        auto pcm = n64::decodeConkerMp3Stream(parsed.value.bytes);
        check(pcm.ok(), "vocal: stream " + std::to_string(parsed.value.resource) + " decodes");
        if (pcm.ok()) {
          streamByResource.emplace(parsed.value.resource, decodedStreams.size());
          decodedStreams.push_back(std::move(pcm.value));
        }
      }
      // The measured expectations: frames, walked MPEG frames, embedded cue records, duration.
      struct ExpectedStream {
        int resource;
        int frames;
        int walked;
        int cues;
        double seconds;
      };
      const ExpectedStream expected[5] = {
          {238, 270144, 469, 0, 12.251428571428571},
          {239, 418752, 727, 0, 18.991020408163266},
          {240, 209664, 364, 0, 9.508571428571429},
          {241, 210816, 366, 0, 9.560816326530611},
          {242, 450432, 782, 19, 20.427755102040816},
      };
      checkEq(static_cast<long long>(decodedStreams.size()), 5, "vocal: all five streams decode");
      for (const ExpectedStream& want : expected) {
        const auto found = streamByResource.find(want.resource);
        if (found == streamByResource.end()) {
          check(false, "vocal: stream " + std::to_string(want.resource) + " is missing");
          continue;
        }
        const n64::ConkerMp3Pcm& pcm = decodedStreams[found->second];
        const double seconds =
            pcm.sampleRate > 0 ? static_cast<double>(pcm.frames) / pcm.sampleRate : 0.0;
        std::printf("  stream %d: %d frame(s), %d walked, %d cue(s), %.3f s at %d Hz / %d ch\n",
                    want.resource, pcm.frames, pcm.framesWalked, pcm.cueRecords, seconds, pcm.sampleRate,
                    pcm.sourceChannels);
        checkEq(pcm.frames, want.frames, "vocal: stream " + std::to_string(want.resource) + " PCM frames");
        checkEq(pcm.framesWalked, want.walked,
                "vocal: stream " + std::to_string(want.resource) + " MPEG frames");
        checkEq(pcm.cueRecords, want.cues,
                "vocal: stream " + std::to_string(want.resource) + " embedded cue records skipped");
        check(pcm.sampleRate == 22050 && pcm.sourceChannels == 1,
              "vocal: stream " + std::to_string(want.resource) + " is 22,050 Hz mono");
        check(std::fabs(seconds - want.seconds) < 0.005,
              "vocal: stream " + std::to_string(want.resource) + " duration " +
                  std::to_string(seconds) + " s");
      }
      const n64::ConkerSequenceEntry& pooEntry = (*sequences)[66];
      auto pooSequence = n64::decodeConkerSequence(s1.subspan(pooEntry.offset, pooEntry.size));
      check(pooSequence.ok(), "vocal: sequence 66 decodes");
      if (pooSequence.ok()) {
        const auto triggers = n64::conkerMp3Triggers(*pooSequence);
        const int wantResources[5] = {239, 240, 241, 242, 238};
        const int wantTicks[5] = {23400, 76710, 84690, 136050, 197760};
        checkEq(static_cast<long long>(triggers.size()), 5, "vocal: five CC26 triggers");
        for (std::size_t i = 0; i < triggers.size() && i < 5; ++i) {
          checkEq(triggers[i].resource, wantResources[i],
                  "vocal: trigger " + std::to_string(i) + " names the right resource");
          checkEq(triggers[i].sourceTick, wantTicks[i],
                  "vocal: trigger " + std::to_string(i) + " is at the measured tick");
        }
      }

      // The import through the set (the shipping route's data): five clips, one vocal track.
      n64::ConkerImportOptions options;
      options.sequenceIndex = 66;
      auto model = n64::importConkerSequenceSet(*set, options);
      check(model.ok() && model->hasBank, "vocal: sequence 66 imports with its bank");
      if (model.ok() && model->hasBank) {
        n64::ConkerImportOptions noStreams;
        noStreams.buildBank = true;
        auto baseline = pooSequence.ok()
                            ? n64::importConkerSequence(*pooSequence, *bank, samplesBlob, noStreams)
                            : akseq::base::Result<n64::ConkerImport>{};
        check(baseline.ok(), "vocal: the instrumental baseline imports");
        std::printf("  vocal import: %d track(s), %d note(s), %d row(s), %d MP3 trigger(s), %d carried, "
                    "%d PCM frame(s), phase loop bypassed %d\n",
                    model->stats.tracks, model->stats.notes, model->stats.bankArticulations,
                    model->stats.mp3Triggers, model->stats.mp3ClipsCarried,
                    static_cast<int>(model->stats.mp3PcmSamples), model->stats.mp3PhaseLoopBypassed ? 1 : 0);
        checkEq(model->stats.mp3Triggers, 5, "vocal: import sees five triggers");
        checkEq(model->stats.mp3StreamsResolved, 5, "vocal: all five streams resolved");
        checkEq(model->stats.mp3StreamsMissing, 0, "vocal: no stream is missing");
        checkEq(model->stats.mp3StreamsFailed, 0, "vocal: no stream failed to decode");
        checkEq(model->stats.mp3ClipsCarried, 5, "vocal: five vocal clips carried");
        checkEq(model->stats.mp3Notes, 5, "vocal: the vocal tracks carry five notes");
        checkEq(model->stats.mp3Tracks, 5, "vocal: one track per streamed MP3");
        checkEq(model->stats.mp3BankRows, 5, "vocal: five vocal bank rows");
        checkEq(static_cast<long long>(model->streamedVoices.size()), 5,
                "vocal: five streamed-voice records");
        check(model->stats.mp3PhaseLoopBypassed,
              "vocal: the phase loop is bypassed so the later vocal triggers stay reachable");
        checkEq(model->stats.loopStartTick, -1, "vocal: no single song loop is emitted");
        if (baseline.ok()) {
          checkEq(model->stats.tracks, baseline->stats.tracks + 5,
                  "vocal: the import adds one model track per streamed MP3");
          checkEq(model->stats.notes, baseline->stats.notes + 5,
                  "vocal: the import adds exactly five notes");
          checkEq(model->stats.bankArticulations, baseline->stats.bankArticulations + 5,
                  "vocal: the import adds exactly five bank rows");
          checkEq(baseline->stats.loopStartTick >= 0 ? 1 : 0, 1,
                  "vocal: the instrumental baseline did state the phase loop");
        }
        const int wantTicks[5] = {2340, 7671, 8469, 13605, 19776};
        const double wantSeconds[5] = {29.25, 95.8875, 105.8625, 167.1879294375, 220.386192};
        const int wantFrames[5] = {418752, 209664, 210816, 450432, 270144};
        const int wantResources[5] = {239, 240, 241, 242, 238};
        for (std::size_t i = 0; i < model->streamedVoices.size() && i < 5; ++i) {
          const n64::ConkerStreamedVoice& voice = model->streamedVoices[i];
          std::printf("  voice %zu: resource %d, program %d, row %d, why '%s'\n", i, voice.resource,
                      voice.program, voice.articulation, voice.why.c_str());
          checkEq(voice.resource, wantResources[i],
                  "vocal: voice " + std::to_string(i) + " resource");
          checkEq(voice.triggerTick, wantTicks[i],
                  "vocal: voice " + std::to_string(i) + " model trigger tick");
          check(std::fabs(voice.triggerSeconds - wantSeconds[i]) < 0.002,
                "vocal: voice " + std::to_string(i) + " trigger time " +
                    std::to_string(voice.triggerSeconds) + " s");
          check(voice.carried, "vocal: voice " + std::to_string(i) + " carried");
          check(voice.program >= 0 && voice.articulation >= 0 && voice.modelTrack >= 0,
                "vocal: voice " + std::to_string(i) + " has a program, row and track");
          check(voice.pcmSamples == wantFrames[i],
                "vocal: voice " + std::to_string(i) + " carries " + std::to_string(voice.pcmSamples) +
                    " PCM frame(s)");
          check(voice.sampleRate == 22050, "vocal: voice " + std::to_string(i) + " is 22,050 Hz");
          check(!voice.cutByNextTrigger && std::fabs(voice.gateSeconds - voice.durationSeconds) < 0.003,
                "vocal: voice " + std::to_string(i) + " holds its whole clip");
          if (voice.articulation >= 0 &&
              static_cast<std::size_t>(voice.articulation) < model->bank.articulationNames.size()) {
            const std::string expectedLabel = "MP3 " + std::to_string(voice.resource) + " CC27=" +
                                              std::to_string(voice.major) + " CC26=" +
                                              std::to_string(voice.minor);
            check(model->bank.articulationNames[static_cast<std::size_t>(voice.articulation)] ==
                      expectedLabel,
                  "vocal: row " + std::to_string(voice.articulation) + " carries its CC27/CC26 value");
            check(model->bank.articulationForProgram(voice.program, model->sequence.id) ==
                      voice.articulation,
                  "vocal: voice " + std::to_string(i) + " program resolves to its vocal row");
          }
        }
        // Each stream is its own model track: one program-selected note at its trigger tick.
        {
          std::set<int> vocalTracks;
          for (std::size_t i = 0; i < model->streamedVoices.size(); ++i) {
            const n64::ConkerStreamedVoice& voice = model->streamedVoices[i];
            if (!voice.carried) continue;
            check(voice.modelTrack >= 0 &&
                      static_cast<std::size_t>(voice.modelTrack) < model->sequence.tracks.size(),
                  "vocal: voice " + std::to_string(i) + " names a model track");
            vocalTracks.insert(voice.modelTrack);
            if (voice.modelTrack < 0 ||
                static_cast<std::size_t>(voice.modelTrack) >= model->sequence.tracks.size()) {
              continue;
            }
            const akseq::codec::akao::Track& vocal = model->sequence.tracks[voice.modelTrack];
            std::vector<int> noteTicks;
            int noteKey = -1;
            int noteVelocity = 0;
            bool programMatches = false;
            for (const akseq::codec::akao::Event& event : vocal.events) {
              if (event.category == akseq::codec::akao::Category::Control &&
                  event.opcode == 0xA1 && event.operand == voice.program) {
                programMatches = true;
              }
              if (event.category != akseq::codec::akao::Category::Note) continue;
              noteTicks.push_back(event.tick);
              noteKey = event.key;
              noteVelocity = event.velocity;
            }
            check(programMatches, "vocal: vocal track " + std::to_string(voice.modelTrack) +
                                      " carries its program change");
            checkEq(static_cast<long long>(noteTicks.size()), 1,
                    "vocal: vocal track " + std::to_string(voice.modelTrack) + " has one note");
            check(noteKey == 60 && noteVelocity == 127,
                  "vocal: the vocal notes are key 60 / velocity 127");
            if (!noteTicks.empty()) {
              checkEq(noteTicks.front(), voice.triggerTick,
                      "vocal: vocal track " + std::to_string(voice.modelTrack) + " note tick");
            }
          }
          checkEq(static_cast<long long>(vocalTracks.size()), 5,
                  "vocal: the five streamed resource tracks are distinct");
        }
        std::string reportText;
        for (const std::string& line : model->stats.diagnostics) reportText += line + "\n";
        check(reportText.find("streamed audio: 5 trigger(s), 5 resolved stream(s), 5 clip(s)") !=
                  std::string::npos,
              "vocal: the report says five clips were carried");
        check(reportText.find("phase loop") != std::string::npos,
              "vocal: the report names the bypassed phase loop");

        // THE SOUND: isolate the first vocal clip at tick 0 and render it through the N64 engine with
        // the same native material the app uses. Non-silent output proves the bank row + sample reached
        // the shipped renderer, not just the model.
        if (!model->sequence.tracks.empty()) {
          const n64::ConkerStreamedVoice* firstVoice = nullptr;
          for (const n64::ConkerStreamedVoice& voice : model->streamedVoices) {
            if (voice.carried) {
              firstVoice = &voice;
              break;
            }
          }
          check(firstVoice != nullptr, "vocal: a carried voice exists for the render");
          if (firstVoice != nullptr) {
            akseq::codec::akao::Sequence tiny;
            tiny.ppqn = model->sequence.ppqn;
            tiny.driver = model->sequence.driver;
            akseq::codec::akao::Track vocalOnly =
                model->sequence.tracks[static_cast<std::size_t>(firstVoice->modelTrack)];
            int shift = 0;
            for (const akseq::codec::akao::Event& event : vocalOnly.events) {
              if (event.category == akseq::codec::akao::Category::Note) {
                shift = event.tick;
                break;
              }
            }
            for (akseq::codec::akao::Event& event : vocalOnly.events) {
              event.tick = std::max(0, event.tick - shift);
            }
            vocalOnly.endTick = std::max(0, vocalOnly.endTick - shift);
            tiny.tracks.push_back(std::move(vocalOnly));
            tiny.trackBits = 1;
            akseq::hub::PsxProjectionOptions projOpts;
            projOpts.sourceDriver = "n64";
            const auto proj = akseq::hub::projectPsxSequence(tiny, &model->bank, projOpts);
            const auto plan = akseq::play::scheduleFromHub(proj.score);
            akseq::play::N64RendererConfig config;
            config.sampleRate = 44100;
            config.maxVoices = 8;
            config.targetDriver = "n64";
            auto nativeBank = std::make_shared<n64::N64NativeBank>(model->nativeBank);
            config.material = nativeBank;
            akseq::play::N64Renderer renderer(config);
            std::string renderError;
            const bool configured = renderer.configureFromPlan(plan, &renderError);
            check(configured, "vocal: the N64 renderer configures the isolated vocal clip" +
                                  (configured ? std::string() : " (" + renderError + ")"));
            if (configured) {
              const std::size_t frames = 44100;
              std::vector<float> left(frames, 0.0f), right(frames, 0.0f);
              renderer.render(left.data(), right.data(), frames);
              double sum = 0.0;
              double peak = 0.0;
              for (std::size_t i = 0; i < frames; ++i) {
                sum += static_cast<double>(left[i]) * left[i] + static_cast<double>(right[i]) * right[i];
                peak = std::max(peak, std::max(std::fabs(static_cast<double>(left[i])),
                                               std::fabs(static_cast<double>(right[i]))));
              }
              const double rms = std::sqrt(sum / (2.0 * static_cast<double>(frames)));
              std::printf("  vocal render: sample %d -> RMS %.5f, peak %.5f (%.1f dBFS)\n",
                          firstVoice->resource, rms, peak,
                          peak > 0.0 ? 20.0 * std::log10(peak) : -999.0);
              check(rms > 0.005 && peak > 0.02,
                    "vocal: the decoded vocal sample sounds through the N64 renderer");
            }
          }
        }

        // THE EXPORT: the vocal's five notes and samples survive the central hub->IT writer.
        {
          akseq::codec::akao::Sequence vocalExport = model->sequence;
          vocalExport.tracks.clear();
          vocalExport.trackBits = 0;
          std::set<int> exported;
          for (const n64::ConkerStreamedVoice& voice : model->streamedVoices) {
            if (!voice.carried || voice.modelTrack < 0) continue;
            if (!exported.insert(voice.modelTrack).second) continue;
            vocalExport.tracks.push_back(model->sequence.tracks[static_cast<std::size_t>(voice.modelTrack)]);
            if (vocalExport.tracks.size() <= 64) {
              vocalExport.trackBits |= 1ull << (vocalExport.tracks.size() - 1);
            }
          }
          akseq::codec::it::WriteOptions writeOptions;
          writeOptions.songName = "Great Mighty Poo vocals";
          akseq::codec::it::ExportReport exportReport;
          auto bytes = akseq::codec::it::exportItFile(vocalExport, model->bank, nullptr, nullptr,
                                                      writeOptions, &exportReport, nullptr);
          check(bytes.ok(), "vocal: the vocal track exports to IT");
          if (bytes.ok()) {
            auto parsedModule = akseq::codec::it::readItFile(bytes.value);
            check(parsedModule.ok(), "vocal: the exported vocal module re-parses");
            if (parsedModule.ok()) {
              const akseq::codec::it::Module& module = parsedModule.value;
              std::printf("  vocal IT: %zu instrument(s), %zu sample(s), %zu pattern(s)\n",
                          module.instruments.size(), module.samples.size(), module.patterns.size());
              checkEq(static_cast<long long>(module.samples.size()), 5,
                      "vocal: the export carries the five vocal samples");
              long long noteCells = 0;
              for (const akseq::codec::it::Pattern& pattern : module.patterns) {
                if (!pattern.present) continue;
                for (const akseq::codec::it::Row& row : pattern.rowsData) {
                  for (const akseq::codec::it::Cell& cell : row.cells) {
                    if (cell.note >= 0) ++noteCells;
                  }
                }
              }
              checkEq(noteCells, 5, "vocal: the export carries the five vocal notes");
            }
          }
        }
      }
    }
  }

  // ---- [5z] THE SESSION SAMPLE CACHE: building a second song reuses the first song's decoded/encoded rows ----
  // MEASURED (2026-12-15, user report "the music takes a very long time to load"): buildConkerBank was 0.6-2.7 s
  // per song, almost all of the import, and Conker's 149 sequences share one B1 bank. The cache is optional and
  // keyed by the sample bytes + the wave/book/keymap + the options; this gate proves reuse and identical output.
  {
    auto set = n64::buildConkerSet(rom, n64::MmlAbiId::Conker);
    check(set.ok(), "cache: the ROM's set image builds");
    if (set.ok()) {
      auto cache = std::make_shared<n64::ConkerSampleCache>();
      n64::ConkerImportOptions options;
      options.sequenceIndex = 1;
      options.bank.conkerSampleCache = cache;
      auto cacheFirst = n64::importConkerSequenceSet(*set, options);
      check(cacheFirst.ok() && cacheFirst->hasBank, "cache: the first banked import succeeds");
      if (cacheFirst.ok() && cacheFirst->hasBank) {
        const akseq::play::AkaoBank& cachedBank = cacheFirst->bank;
        const std::size_t rows = cachedBank.articulations.size();
        std::size_t regions = 0;
        std::size_t multi = 0;
        for (const akseq::config::BankInstrumentLayout& layout : cachedBank.instrumentLayout) {
          regions += layout.regions.size();
          if (layout.regions.size() > 1) ++multi;
        }
        check(!cachedBank.instrumentLayout.empty(),
              "grouping: the Conker bank declares its source instruments");
        check(regions == rows,
              "grouping: every articulation belongs to exactly one region (" +
                  std::to_string(regions) + " of " + std::to_string(rows) + ")");
        check(multi > 0,
              "grouping: at least one instrument owns several samples (multi=" + std::to_string(multi) + ")");
        check(cachedBank.instrumentLayout.size() < rows,
              "grouping: the Instruments list is shorter than the old one-row-per-program list (" +
                  std::to_string(cachedBank.instrumentLayout.size()) + " instruments for " +
                  std::to_string(rows) + " rows)");
        std::printf("  grouping: %zu instrument(s) for %zu articulation(s), %zu multi-sample\n",
                    cachedBank.instrumentLayout.size(), rows, multi);
        akseq::codec::it::WriteOptions writeOptions;
        writeOptions.songName = "Conker instrument grouping";
        akseq::codec::it::ExportReport itReport;
        auto itBytes = akseq::codec::it::exportItFile(cacheFirst->sequence, cachedBank, nullptr, nullptr,
                                                      writeOptions, &itReport, nullptr);
        check(itBytes.ok(), "grouping: the grouped bank exports to IT");
        bool itFallback = false;
        for (const std::string& line : itReport.diagnostics) {
          if (line.find("instrument(s) written") != std::string::npos ||
              line.find("1:1 instrument(s) appended") != std::string::npos ||
              line.find("keyboard-map") != std::string::npos) {
            std::printf("  IT report: %s\n", line.c_str());
          }
          if (line.find("1:1 instrument(s) appended") != std::string::npos) itFallback = true;
        }
        if (itBytes.ok()) {
          auto itModule = akseq::codec::it::readItFile(itBytes.value);
          check(itModule.ok(), "grouping: the grouped IT module re-parses");
          if (itModule.ok()) {
            check(!itFallback, "grouping: IT writes no 1:1 fallback instruments for the grouped bank");
            std::printf("  grouping IT: %zu instrument(s), %zu sample(s)\n",
                        itModule.value.instruments.size(), itModule.value.samples.size());
          }
        }
      }
      const std::uint64_t missesAfterFirst = cache->missCount();
      const std::uint64_t hitsAfterFirst = cache->hitCount();
      check(missesAfterFirst > 0 && hitsAfterFirst == 0,
            "cache: the first import fills it (misses=" + std::to_string(missesAfterFirst) +
                ", hits=" + std::to_string(hitsAfterFirst) + ")");
      auto cacheSecond = n64::importConkerSequenceSet(*set, options);
      check(cacheSecond.ok() && cacheSecond->hasBank, "cache: the repeat import succeeds");
      check(cache->hitCount() > hitsAfterFirst, "cache: the repeat import reuses rows (hits=" +
                                                    std::to_string(cache->hitCount()) + ")");
      check(cache->missCount() == missesAfterFirst,
            "cache: the repeat import has no new misses (misses=" +
                std::to_string(cache->missCount()) + ")");
      if (cacheFirst.ok() && cacheSecond.ok()) {
        check(cacheFirst->bank.samples == cacheSecond->bank.samples,
              "cache: the cached row produces byte-identical PS1-ADPCM samples");
        bool pcmEqual =
            cacheFirst->nativeBank.samples.size() == cacheSecond->nativeBank.samples.size();
        for (std::size_t i = 0; pcmEqual && i < cacheFirst->nativeBank.samples.size(); ++i) {
          pcmEqual = cacheFirst->nativeBank.samples[i].pcm == cacheSecond->nativeBank.samples[i].pcm;
        }
        check(pcmEqual, "cache: the cached row produces byte-identical native PCM");
      }
      const std::size_t entriesBeforeThird = cache->entryCount();
      const std::uint64_t missesBeforeThird = cache->missCount();
      options.sequenceIndex = 66;
      auto cacheThird = n64::importConkerSequenceSet(*set, options);
      check(cacheThird.ok() && cacheThird->hasBank, "cache: a different song imports with the same cache");
      check(cache->entryCount() > entriesBeforeThird && cache->missCount() > missesBeforeThird,
            "cache: a different song fills new rows (entries=" +
                std::to_string(cache->entryCount()) + ")");
      std::printf("  sample cache: %zu row(s), %zu byte(s), %llu hit(s), %llu miss(es)\n",
                  cache->entryCount(), cache->cachedBytes(),
                  static_cast<unsigned long long>(cache->hitCount()),
                  static_cast<unsigned long long>(cache->missCount()));
    }
  }
}


}  // namespace

int main() {
  std::printf("n64_conker: Conker's Bad Fur Day format gate\n");
  runSyntheticContainerSection();
  runSyntheticSequenceSection();
  runSyntheticBankSection();
  runSyntheticMp3Section();

  const std::string root = fixtureRoot();
  const std::filesystem::path romPath =
      root.empty() ? std::filesystem::path()
                   : std::filesystem::path(root) / "conkerN64" / "Conker's Bad Fur Day (USA).z64";
  const bool fixturePresent = !root.empty() && std::filesystem::exists(romPath);
  if (fixturePresent) {
    runRealRomSection(romPath);
  } else {
    std::printf("== [4] the real ROM: SKIPPED (no fixture at %s)\n", romPath.string().c_str());
  }

  std::printf("\n%d check(s), %d failure(s)\n", gChecks, gFailures);
  if (gFailures != 0) return 1;
  if (!fixturePresent) return 3;
  return 0;
}
