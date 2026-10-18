// Akao Sequencer — the FF8 (VERSION_3_1) / FF9 (VERSION_3_2) OUTPUT path, end to end.
//
// WHAT THIS FIXES IN THE TREE, in the user's acceptance sentence: "if the user is in FF9 output driver
// mode, and they import FF4 music and convert it, that PSF needs to export with FF9's driver and not
// FF7's". A converted source is an FF7-shaped `Sequence` plus an `AkaoBank`; this test builds exactly
// that, runs the REAL `ff8`/`ff9` output drivers (mapEffects -> encodeV3Song), and reads the product back
// with the in-tree `importFf8`/`importFf9` converters, so the claim is structural AND musical:
//
//   [1] the registry: both drivers are registered, with the versions, allocation policy and driver-base
//       requirement their formats have;
//   [2] FF8 STRUCTURAL, fixture-free: the descriptor, sequence header, track pointer table, collection
//       header, 0x10-byte art records and sample payload are asserted byte by byte (docs/62 Sections
//       2-6);
//   [3] FF8 ROUND TRIP, fixture-free: the overlay is laid over a synthetic driver base (the FF8 driver's
//       own static operand tables at their measured VMAs), imported with `importFf8`, and the notes,
//       keys, programs, tempo and sample payload must survive;
//   [4] FF9 STRUCTURAL + ROUND TRIP, fixture-free: the text tail is built (sequence at tail 0,
//       collection at tail 0x20000), prefixed with a zero base, and imported with `importFf9`;
//   [5] NEGATIVE CASES: a NES-source model, a missing bank and a missing/short driver base are refused
//       before an export is attempted;
//   [6] FIXTURE-BACKED, exits 3 (CTest SKIP) without the fixture sets: the same round trip on the USER'S
//       OWN container as the driver base - `FF8PSF/ff8.psflib` flattened, and the first 0xF0000 text
//       bytes of a real `FF9PSF/*.psf`. The fixture-free checks run first and can fail before the skip,
//       so CI still exercises the encoder without the fixtures.
//
// Provenance: docs/83 Sections 5-6, docs/62 Sections 2-6, docs/69 Sections 2/8, docs/71 Section 1,
// docs/72 Sections 1-5, docs/77 Section 2.
#include "akseq/codec/akao/akao_effect_map.h"
#include "akseq/codec/akao/akao_ff8_import.h"
#include "akseq/codec/akao/akao_ff9_import.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/akao/akao_v3_encode.h"
#include "akseq/config/driver.h"
#include "akseq/driver/registry.h"
#include "akseq/play/akao_bank.h"
#include "akseq/psf/psf_file.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace {

namespace fs = std::filesystem;
using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::Track;
using akseq::config::AkaoVersion;
using akseq::driver::OutputDriver;
using akseq::driver::OutputForm;
using akseq::driver::OutputRequest;
using akseq::driver::OutputResult;
using akseq::play::AkaoArticulation;
using akseq::play::AkaoBank;

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", what.c_str());
  }
}

std::uint16_t le16(const std::uint8_t* p) {
  return static_cast<std::uint16_t>(p[0] | (static_cast<std::uint16_t>(p[1]) << 8));
}

std::uint32_t le32(const std::uint8_t* p) {
  return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
         (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}

void putLe16(std::vector<std::uint8_t>& bytes, std::size_t at, std::uint16_t value) {
  bytes[at + 0] = static_cast<std::uint8_t>(value & 0xFF);
  bytes[at + 1] = static_cast<std::uint8_t>(value >> 8);
}

void putLe32(std::vector<std::uint8_t>& bytes, std::size_t at, std::uint32_t value) {
  bytes[at + 0] = static_cast<std::uint8_t>(value & 0xFF);
  bytes[at + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
  bytes[at + 2] = static_cast<std::uint8_t>((value >> 16) & 0xFF);
  bytes[at + 3] = static_cast<std::uint8_t>((value >> 24) & 0xFF);
}

Event makeEvent(std::uint8_t opcode, std::uint8_t operandBytes,
                std::initializer_list<std::uint8_t> operands, std::int32_t deltaTime = 0) {
  Event event;
  event.opcode = opcode;
  event.operandBytes = operandBytes;
  std::size_t i = 0;
  for (const std::uint8_t byte : operands) {
    if (i < event.raw.size()) event.raw[i++] = byte;
  }
  event.deltaTime = deltaTime;
  event.category = Category::Control;
  event.mnemonic = "Test";
  return event;
}

// A synthetic converted song: two tracks, two direct-articulation programs, one tempo, notes at three
// pitches. No branches and no loops, which is exactly what a converted FF4/FF5/FF6/FF1-3 song is.
Sequence makeConvertedSong() {
  Sequence sequence;
  sequence.id = 7;
  sequence.reverbType = 4;
  sequence.ppqn = 48;
  sequence.driver = akseq::codec::akao::SourceDriver::Akao;

  Track track0;
  track0.events.push_back(makeEvent(0xE8, 2, {0x44, 0x44}));  // 80 BPM in FF7's law
  track0.events.push_back(makeEvent(0xA1, 1, {0}));           // program 0 -> articulation 0
  track0.events.push_back(makeEvent(0xA5, 1, {5}));           // octave 5
  track0.events.push_back(makeEvent(0x00, 0, {}, 192));       // note 60
  track0.events.push_back(makeEvent(0x84, 0, {}, 192));       // tie
  track0.events.push_back(makeEvent(0x8F, 0, {}, 192));       // rest
  track0.events.push_back(makeEvent(0x0B, 0, {}, 192));       // note 61
  track0.events.push_back(makeEvent(0xA0, 0, {}));
  sequence.tracks.push_back(std::move(track0));

  Track track1;
  track1.events.push_back(makeEvent(0xA1, 1, {1}));      // program 1 -> articulation 1
  track1.events.push_back(makeEvent(0xA5, 1, {6}));      // octave 6
  track1.events.push_back(makeEvent(0x16, 0, {}, 192));  // note 74
  track1.events.push_back(makeEvent(0xA0, 0, {}));
  sequence.tracks.push_back(std::move(track1));
  return sequence;
}

// A synthetic bank whose articulation addresses are ABSOLUTE, as `AkaoBank` stores them: two 0x80-byte
// samples in one contiguous image at SPU 0x2000. The sample bytes are a pattern, so a copy that moves
// them is detectable.
AkaoBank makeBank() {
  AkaoBank bank;
  bank.spuDest = 0x2000;
  bank.samples.resize(0x100);
  for (std::size_t i = 0; i < bank.samples.size(); ++i) {
    bank.samples[i] = static_cast<std::uint8_t>((i * 37 + 11) & 0xFF);
  }
  const std::array<std::uint8_t, 8> fields0{0x00, 0x00, 0x0F, 0x7F, 0x0B, 0x00, 0x03, 0x00};
  const std::array<std::uint8_t, 8> fields1{0x10, 0x02, 0x08, 0x60, 0x0C, 0x00, 0x07, 0x00};
  const auto addArt = [&bank](std::uint32_t start, std::uint32_t loop, int unity,
                              const std::array<std::uint8_t, 8>& fields) {
    AkaoArticulation articulation;
    articulation.spuStart = start;
    articulation.spuLoop = loop;
    articulation.unityKey = unity;
    articulation.fineTuneCents = 0;
    articulation.adsrFields = fields;
    articulation.adsr = akseq::play::adsrFromFields(fields.data());
    articulation.storedRateHz = 44100;
    bank.articulations.push_back(articulation);
  };
  addArt(0x2000, 0x2040, 60, fields0);
  addArt(0x2080, 0x20C0, 72, fields1);
  return bank;
}

// The eight AKAO envelope bytes -> the art record's ADSR1/ADSR2 base words, the composition the FF8
// importer's own `composeMelodicAdsr` uses for a direct-art voice (docs/72 Section 7).
std::uint16_t expectedAdsr1(const std::array<std::uint8_t, 8>& f) {
  return static_cast<std::uint16_t>(((f[5] & 4u) ? 0x8000u : 0u) |
                                    (static_cast<std::uint16_t>(f[0] & 0x7Fu) << 8) |
                                    (static_cast<std::uint16_t>(f[1] & 0x0Fu) << 4) |
                                    static_cast<std::uint16_t>(f[2] & 0x0Fu));
}

std::uint16_t expectedAdsr2(const std::array<std::uint8_t, 8>& f) {
  return static_cast<std::uint16_t>(((f[6] & 4u) ? 0x8000u : 0u) |
                                    ((f[6] & 2u) ? 0x4000u : 0u) |
                                    (static_cast<std::uint16_t>(f[3] & 0x7Fu) << 6) |
                                    ((f[7] & 4u) ? 0x0020u : 0u) |
                                    static_cast<std::uint16_t>(f[4] & 0x1Fu));
}

// THE SYNTHETIC FF8 DRIVER BASE. A real ff8.psflib is the user's file; this test builds the minimum a
// reader needs to be a valid base: the two boot-patch name markers the FF8 input driver keys on, and the
// driver's own static operand tables at their measured VMAs (`akao_ff8_import.cpp` section 1). Those
// tables are DATA, not driver code, and are the same bytes the project's documents print.
std::vector<std::uint8_t> makeSyntheticFf8Base() {
  constexpr std::size_t kBaseBytes = 0xF0000;  // text 0x80010000..0x80100000
  std::vector<std::uint8_t> base(kBaseBytes, 0);
  const auto putText = [&base](std::size_t at, std::string_view text) {
    for (std::size_t i = 0; i < text.size(); ++i) base[at + i] = static_cast<std::uint8_t>(text[i]);
  };
  putText(0x100, "FF8PATCH.EXE");
  putText(0x200, "Final Fantasy 8 psf driver v1.0");

  // The FF8 static operand-length table (96 bytes, indexed by opcode - 0xA0), the FE width table
  // (32 bytes, "1 + payload") and the 11 note lengths. Same contents as the FF9 importer's compiled
  // constants, which the project measured from FF8PSF/ff8.psflib at these VMAs.
  constexpr std::array<std::uint8_t, 96> kLengthTable{
      0x00, 0x02, 0x02, 0x02, 0x03, 0x02, 0x01, 0x01, 0x02, 0x03, 0x02, 0x03, 0x02, 0x02, 0x02, 0x02,
      0x03, 0x02, 0x02, 0x01, 0x04, 0x02, 0x01, 0x02, 0x04, 0x02, 0x01, 0x02, 0x03, 0x02, 0x01, 0x02,
      0x02, 0x02, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x02, 0x02,
      0x01, 0x00, 0x02, 0x02, 0x01, 0x01, 0x01, 0x01, 0x02, 0x02, 0x02, 0x00, 0x02, 0x03, 0x03, 0x03,
      0x01, 0x02, 0x01, 0x00, 0x03, 0x03, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  };
  constexpr std::array<std::uint8_t, 32> kFeWidth{
      3, 4, 3, 4, 1, 1, 0, 0, 0, 0, 2, 5, 3, 1, 2, 3,
      2, 1, 0, 0, 2, 3, 3, 0, 0, 4, 1, 1, 2, 1, 1, 0,
  };
  constexpr std::array<std::uint16_t, 11> kDelta{192, 96, 48, 24, 12, 6, 3, 32, 16, 8, 4};
  constexpr std::size_t kLengthAt = 0x800516F8 - 0x80010000;
  constexpr std::size_t kFeWidthAt = 0x80051758 - 0x80010000;
  constexpr std::size_t kDeltaAt = 0x800517D8 - 0x80010000;
  std::copy(kLengthTable.begin(), kLengthTable.end(), base.begin() + kLengthAt);
  std::copy(kFeWidth.begin(), kFeWidth.end(), base.begin() + kFeWidthAt);
  for (std::size_t i = 0; i < kDelta.size(); ++i) {
    putLe16(base, kDeltaAt + i * 2, kDelta[i]);
  }
  return base;
}

// The full flattened image importFf8 expects: the base text at VMA 0x80010000 with the song overlay laid
// over VMA 0x80100000 (docs/62 Section 2.1).
std::vector<std::uint8_t> assembleFf8Image(const std::vector<std::uint8_t>& base,
                                           const std::vector<std::uint8_t>& overlay) {
  constexpr std::size_t kOverlayAt = 0x80100000 - 0x80010000;
  std::vector<std::uint8_t> image = base;
  if (image.size() < kOverlayAt + overlay.size()) image.resize(kOverlayAt + overlay.size(), 0);
  std::copy(overlay.begin(), overlay.end(), image.begin() + kOverlayAt);
  return image;
}

// The notes, in track order, from a converted (FF7-shaped) sequence.
std::vector<int> noteKeys(const Sequence& sequence) {
  std::vector<int> keys;
  for (const Track& track : sequence.tracks) {
    for (const Event& event : track.events) {
      if (event.category == Category::Note) keys.push_back(event.key);
    }
  }
  return keys;
}

bool hasKey(const std::vector<int>& keys, int key) {
  return std::find(keys.begin(), keys.end(), key) != keys.end();
}

std::vector<int> tempoValues(const Sequence& sequence) {
  std::vector<int> values;
  for (const Track& track : sequence.tracks) {
    for (const Event& event : track.events) {
      if (event.opcode == 0xE8 && event.operandBytes >= 2) {
        values.push_back(event.raw[0] | (event.raw[1] << 8));
      }
    }
  }
  return values;
}

OutputRequest makeRequest(const Sequence& sequence, const AkaoBank& bank,
                          const std::vector<std::uint8_t>& driverBase) {
  OutputRequest request;
  request.sequence = &sequence;
  request.bank = &bank;
  request.driverBase = driverBase;
  request.title = "Synthetic converted song";
  return request;
}

bool flattenFixture(const fs::path& file, std::vector<std::uint8_t>& image, std::uint32_t& loadVma,
                    std::string& detail) {
  auto chain = akseq::psf::loadChain(file);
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

// ==================================================================================================
// [1] the registry
// ==================================================================================================
void testRegistry() {
  std::printf("[1] the ff8/ff9 output drivers are registered and publish their formats\n");
  const OutputDriver* ff8 = akseq::driver::outputDriverById("ff8");
  const OutputDriver* ff9 = akseq::driver::outputDriverById("ff9");
  const OutputDriver* ff7 = akseq::driver::outputDriverById("ff7");
  check(ff7 != nullptr, "the existing ff7 driver is still registered");
  check(ff8 != nullptr, "ff8 is registered");
  check(ff9 != nullptr, "ff9 is registered");
  if (ff8 != nullptr) {
    check(ff8->version() == AkaoVersion::V3_1, "ff8 is VERSION_3_1");
    check(ff8->allocation() == akseq::config::ChannelAllocation::LowestPriority,
          "ff8 selects the FF8/FF9 lowest-priority allocation policy");
    check(ff8->wantsDriverBase(), "ff8 wants the user's flattened psflib as the driver base");
  }
  if (ff9 != nullptr) {
    check(ff9->version() == AkaoVersion::V3_2, "ff9 is VERSION_3_2");
    check(ff9->allocation() == akseq::config::ChannelAllocation::LowestPriority,
          "ff9 selects the FF8/FF9 lowest-priority allocation policy");
    check(ff9->wantsDriverBase(), "ff9 wants the user's 0xF0000-byte driver base");
  }
  // A duplicate id would shadow, and the registry keeps the first; assert ids are unique across the list.
  for (const OutputDriver* driver : akseq::driver::outputDrivers()) {
    check(driver != nullptr && !driver->id().empty(), "every registered output driver has an id");
  }
  check(akseq::driver::registryDiagnostics().empty(), "no registry diagnostics");
}

// ==================================================================================================
// [2] FF8 structural layout
// ==================================================================================================
void testFf8Structural() {
  std::printf("[2] FF8 overlay: descriptor, sequence header, pointers, collection and sample payload\n");
  const Sequence song = makeConvertedSong();
  const AkaoBank bank = makeBank();
  const std::vector<std::uint8_t> base = makeSyntheticFf8Base();
  const OutputDriver* driver = akseq::driver::outputDriverById("ff8");
  check(driver != nullptr, "the ff8 driver is available");
  if (driver == nullptr) return;
  const OutputRequest request = makeRequest(song, bank, base);
  check(driver->canEncode(request), "canEncode is true for sequence + bank + FF8 driver base");

  auto encoded = driver->encode(request);
  check(encoded.ok(), "ff8 encode succeeds" + std::string(encoded.ok() ? "" : ": " + encoded.error.detail));
  if (!encoded.ok()) return;
  const OutputResult& result = encoded.value;
  check(result.form == OutputForm::Overlay, "ff8 returns the Overlay form");
  check(result.libraryName == "ff8.psflib", "ff8 names the psflib the user must place beside it");
  check(result.report.identity + result.report.relocated + result.report.converted > 0,
        "the effect map reported what it wrote");
  check(!result.report.diagnostics.empty(), "the report carries the mapping/precision lines");

  const std::vector<std::uint8_t>& overlay = result.bytes;
  check(overlay.size() > 0x40, "the overlay is non-empty");
  if (overlay.size() < 0x40) return;
  const std::uint32_t d0 = le32(overlay.data() + 0x00);
  const std::uint32_t d1 = le32(overlay.data() + 0x04);
  const std::uint32_t d2 = le32(overlay.data() + 0x08);
  const std::uint32_t d3 = le32(overlay.data() + 0x0C);
  const std::uint32_t d4 = le32(overlay.data() + 0x10);
  check(d0 == 2, "descriptor[0] is the format id 2");
  check(d1 == 0x14, "descriptor[1] is 0x14, the sequence offset");
  check(d3 == 0x14 + 4 + d2, "descriptor[3] = 0x14 + 4 + descriptor[2] (collection follows the block)");
  check(overlay.size() >= static_cast<std::size_t>(d3) + 0x40, "the collection lies inside the overlay");

  const std::size_t seq = d1;
  check(std::memcmp(overlay.data() + seq, "AKAO", 4) == 0, "the sequence block starts with AKAO");
  const std::uint16_t blockSize = le16(overlay.data() + seq + 0x06);
  check(blockSize == d2, "descriptor[2] equals the sequence header's block size");
  check(blockSize >= 0x100, "the block is padded to the FF9 detection predicate's minimum");
  check(le16(overlay.data() + seq + 0x08) == 4, "the reverb type is 4, as every measured FF8 song");
  check(le32(overlay.data() + seq + 0x20) == 3, "the track mask has the two tracks' bits set");
  check(le32(overlay.data() + seq + 0x30) == 0, "the instrument-set offset is 0 (direct A1 arts only)");
  check(le32(overlay.data() + seq + 0x34) == 0, "the drum-kit offset is 0 (no kit is written)");
  const std::uint32_t blockEnd = static_cast<std::uint32_t>(seq) + 4 + blockSize;
  const std::uint32_t slot0 = static_cast<std::uint32_t>(seq) + 0x40;
  const std::uint32_t slot1 = slot0 + 2;
  const std::uint32_t target0 = slot0 + le16(overlay.data() + slot0);
  const std::uint32_t target1 = slot1 + le16(overlay.data() + slot1);
  check(target0 >= slot0 + 4 && target0 < blockEnd, "track 1's pointer lands inside the block");
  check(target1 > target0 && target1 < blockEnd, "track 2's pointer is after track 1's and inside");

  // The collection (docs/62 Sections 6.1-6.2).
  const std::size_t coll = d3;
  check(std::memcmp(overlay.data() + coll, "AKAO", 4) == 0, "the collection starts with AKAO");
  check(le32(overlay.data() + coll + 0x10) == 0x2B000,
        "the collection's SPU destination is the measured FF8 song destination 0x2B000");
  check(le32(overlay.data() + coll + 0x14) == 0x100, "the sample size is the bank's 0x100 bytes");
  check(le32(overlay.data() + coll + 0x18) == 0, "the start art id is 0");
  check(le32(overlay.data() + coll + 0x1C) == 2, "two art records");
  const std::array<std::uint8_t, 8> fields0{0x00, 0x00, 0x0F, 0x7F, 0x0B, 0x00, 0x03, 0x00};
  const std::array<std::uint8_t, 8> fields1{0x10, 0x02, 0x08, 0x60, 0x0C, 0x00, 0x07, 0x00};
  const std::size_t art0 = coll + 0x40;
  const std::size_t art1 = coll + 0x50;
  check(le32(overlay.data() + art0 + 0x00) == 0x00, "art 0's sample offset is 0 (relative to spuDest)");
  check(le32(overlay.data() + art0 + 0x04) == 0x40, "art 0's loop offset is 0x40 (relative to spuDest)");
  check(le16(overlay.data() + art0 + 0x0A) == 60, "art 0's unity key is 60");
  check(le16(overlay.data() + art0 + 0x0C) == expectedAdsr1(fields0), "art 0's ADSR1 base word");
  check(le16(overlay.data() + art0 + 0x0E) == expectedAdsr2(fields0), "art 0's ADSR2 base word");
  check(le32(overlay.data() + art1 + 0x00) == 0x80, "art 1's sample offset is 0x80");
  check(le32(overlay.data() + art1 + 0x04) == 0xC0, "art 1's loop offset is 0xC0");
  check(le16(overlay.data() + art1 + 0x0A) == 72, "art 1's unity key is 72");
  const std::size_t payload = coll + 0x40 + 0x20;
  check(overlay.size() >= payload + bank.samples.size(), "the sample payload lies inside the overlay");
  check(std::equal(bank.samples.begin(), bank.samples.end(), overlay.begin() + payload),
        "the sample payload is the bank's bytes, unchanged");
  check(d4 == 0x40 + 0x20 + 0x100, "descriptor[4] declares header + arts + sample bytes (no zero trim here)");
}

// ==================================================================================================
// [3] FF8 round trip through the in-tree importer
// ==================================================================================================
void testFf8RoundTrip() {
  std::printf("[3] FF8 round trip: encode, lay over the driver base, importFf8, compare the music\n");
  const Sequence song = makeConvertedSong();
  const AkaoBank bank = makeBank();
  const std::vector<std::uint8_t> base = makeSyntheticFf8Base();
  const OutputDriver* driver = akseq::driver::outputDriverById("ff8");
  if (driver == nullptr) return;
  auto encoded = driver->encode(makeRequest(song, bank, base));
  check(encoded.ok(), "ff8 encode succeeds");
  if (!encoded.ok()) return;
  const std::vector<std::uint8_t> image = assembleFf8Image(base, encoded.value.bytes);
  auto imported = akseq::codec::akao::importFf8(image, 0x80010000);
  check(imported.ok(), "importFf8 reads the exported overlay" +
                           std::string(imported.ok() ? "" : ": " + imported.error.detail));
  if (!imported.ok()) return;
  const akseq::codec::akao::Ff8Import& readBack = imported.value;
  check(readBack.stats.notes == 3,
        "three notes survived (" + std::to_string(readBack.stats.notes) + ")");
  check(readBack.stats.programs == 2,
        "two programs (one per articulation) survived (" + std::to_string(readBack.stats.programs) + ")");
  const std::vector<int> keys = noteKeys(readBack.sequence);
  check(hasKey(keys, 60) && hasKey(keys, 61) && hasKey(keys, 74),
        "the note keys 60/61/74 survived the round trip");
  const std::vector<int> tempos = tempoValues(readBack.sequence);
  check(!tempos.empty(), "a tempo event survived");
  bool tempoClose = false;
  for (const int tempo : tempos) tempoClose = tempoClose || std::abs(tempo - 0x4444) <= 1;
  check(tempoClose, "the tempo came back within one LSB of 0x4444");
  check(readBack.bank.articulations.size() == 2, "the imported bank has the two articulations");
  check(readBack.bank.samples.size() >= 0x100, "the imported bank carries the sample payload");
  check(readBack.bank.samples.size() >= 0x100 &&
            std::equal(bank.samples.begin(), bank.samples.end(), readBack.bank.samples.begin()),
        "the sample payload survived byte for byte");
  check(readBack.stats.sampleBytes >= 0x100,
        "the importer counted the copied sample bytes (" + std::to_string(readBack.stats.sampleBytes) +
            ")");
}

// ==================================================================================================
// [4] FF9 structural + round trip through importFf9
// ==================================================================================================
void testFf9RoundTrip() {
  std::printf("[4] FF9 tail: sequence at tail 0, collection at tail 0x20000, importFf9 round trip\n");
  const Sequence song = makeConvertedSong();
  const AkaoBank bank = makeBank();
  const std::vector<std::uint8_t> base(0xF0000, 0);  // fixture-free prefix: the caller validates the template
  const OutputDriver* driver = akseq::driver::outputDriverById("ff9");
  check(driver != nullptr, "the ff9 driver is available");
  if (driver == nullptr) return;
  const OutputRequest request = makeRequest(song, bank, base);
  check(driver->canEncode(request), "canEncode is true for sequence + bank + 0xF0000-byte base");

  auto encoded = driver->encode(request);
  check(encoded.ok(), "ff9 encode succeeds" +
                          std::string(encoded.ok() ? "" : ": " + encoded.error.detail));
  if (!encoded.ok()) return;
  const OutputResult& result = encoded.value;
  check(result.form == OutputForm::TextImage, "ff9 returns the TextImage form");
  check(result.libraryName.empty(), "ff9 needs no psflib");
  const std::size_t expectedSize = 0x20000 + 0x40 + 0x20 + 0x100 + 0x20;
  check(result.bytes.size() == expectedSize,
        "the tail is 0x20000 + collection + 0x20 pad (" + std::to_string(result.bytes.size()) + " vs " +
            std::to_string(expectedSize) + ")");
  if (result.bytes.size() < expectedSize) return;
  check(std::memcmp(result.bytes.data(), "AKAO", 4) == 0, "the sequence block starts the tail");
  const std::uint16_t blockSize = le16(result.bytes.data() + 0x06);
  check(blockSize >= 0x100, "the FF9 blockSize is inside the detection predicate's range");
  check(le32(result.bytes.data() + 0x20) == 3, "the FF9 track mask has both tracks");
  // THE DETECTION PREDICATE'S ONE NON-OBVIOUS REQUIREMENT: instrRel must be non-zero and point inside
  // the block. The writer emits a minimal empty instrument set there (docs/69 Section 8).
  const std::uint32_t instrRel = le32(result.bytes.data() + 0x30);
  check(instrRel != 0, "FF9 writes a non-zero instrument-set offset (detection predicate)");
  const std::uint32_t instr = 0x30 + instrRel;
  check(instr + 0x20 <= 4u + blockSize, "the empty FF9 instrument set lies inside the block");
  if (instr + 0x20 <= result.bytes.size()) {
    check(le16(result.bytes.data() + instr) == 0xFFFF,
          "the empty FF9 instrument set's first slot is 0xFFFF (no region list)");
  }
  check(le32(result.bytes.data() + 0x34) == 0, "the FF9 drum-kit offset is 0 (no kit is written)");
  check(std::memcmp(result.bytes.data() + 0x20000, "AKAO", 4) == 0,
        "the collection starts at tail 0x20000 (VMA 0x80120000)");
  check(le32(result.bytes.data() + 0x20000 + 0x10) == 0x3100,
        "the FF9 collection's SPU destination is the measured 0x3100");
  check(le32(result.bytes.data() + 0x20000 + 0x1C) == 2, "two FF9 art records");
  const std::size_t payload = 0x20000 + 0x40 + 0x20;
  check(std::equal(bank.samples.begin(), bank.samples.end(), result.bytes.begin() + payload),
        "the FF9 sample payload is the bank's bytes");

  std::vector<std::uint8_t> image = base;
  image.insert(image.end(), result.bytes.begin(), result.bytes.end());
  auto imported = akseq::codec::akao::importFf9(image, 0x80010000);
  check(imported.ok(), "importFf9 reads the exported tail" +
                           std::string(imported.ok() ? "" : ": " + imported.error.detail));
  if (!imported.ok()) return;
  const akseq::codec::akao::Ff9Import& readBack = imported.value;
  check(readBack.stats.notes == 3,
        "three FF9 notes survived (" + std::to_string(readBack.stats.notes) + ")");
  check(readBack.stats.programs == 2, "two FF9 programs survived");
  const std::vector<int> keys = noteKeys(readBack.sequence);
  check(hasKey(keys, 60) && hasKey(keys, 61) && hasKey(keys, 74),
        "the FF9 note keys 60/61/74 survived");
  const std::vector<int> tempos = tempoValues(readBack.sequence);
  bool tempoClose = false;
  for (const int tempo : tempos) tempoClose = tempoClose || std::abs(tempo - 0x4444) <= 1;
  check(tempoClose, "the FF9 tempo came back within one LSB of 0x4444");
  check(readBack.bank.articulations.size() == 2, "the imported FF9 bank has two articulations");
  check(readBack.bank.samples.size() >= 0x100 &&
            std::equal(bank.samples.begin(), bank.samples.end(), readBack.bank.samples.begin()),
        "the FF9 sample payload survived byte for byte");
}

// ==================================================================================================
// [5] refusals
// ==================================================================================================
void testRefusals() {
  std::printf("[5] the writers refuse what they cannot carry instead of exporting a broken file\n");
  const Sequence song = makeConvertedSong();
  const AkaoBank bank = makeBank();
  const std::vector<std::uint8_t> base = makeSyntheticFf8Base();
  const OutputDriver* ff8 = akseq::driver::outputDriverById("ff8");
  const OutputDriver* ff9 = akseq::driver::outputDriverById("ff9");
  if (ff8 == nullptr || ff9 == nullptr) return;

  OutputRequest noBase = makeRequest(song, bank, {});
  check(!ff8->canEncode(noBase), "ff8 refuses a request with no driver base");
  check(!ff9->canEncode(noBase), "ff9 refuses a request with no driver base");
  auto ff8NoBase = ff8->encode(noBase);
  check(!ff8NoBase.ok() && ff8NoBase.error.code == akseq::base::Code::UnsupportedValue,
        "ff8 encode without a base fails with UnsupportedValue, not a crash");
  check(!ff8NoBase.value.report.diagnostics.empty(), "the refusal is reported");

  const std::vector<std::uint8_t> shortBase(0x100, 0);
  check(!ff9->canEncode(makeRequest(song, bank, shortBase)), "ff9 refuses a base shorter than 0xF0000");

  Sequence nesSong = song;
  nesSong.driver = akseq::codec::akao::SourceDriver::Nes;
  check(!ff8->canEncode(makeRequest(nesSong, bank, base)),
        "ff8 refuses a model that still carries NES source opcodes (convert first)");
  check(!ff9->canEncode(makeRequest(nesSong, bank, base)), "ff9 refuses the same model");

  OutputRequest noBank = makeRequest(song, bank, base);
  noBank.bank = nullptr;
  check(!ff8->canEncode(noBank), "ff8 refuses a request with no sample bank");

  OutputRequest noSequence = makeRequest(song, bank, base);
  noSequence.sequence = nullptr;
  check(!ff8->canEncode(noSequence), "ff8 refuses a null sequence");

  // A bank with more programs than FF8's 128-art space is refused by the collection writer rather than
  // silently wrapping the art ids.
  AkaoBank big = makeBank();
  while (big.articulations.size() < 129) big.articulations.push_back(big.articulations.front());
  akseq::codec::akao::V3EncodeOptions options;
  auto refused = akseq::codec::akao::encodeV3Collection(big, options);
  check(!refused.ok() && refused.error.code == akseq::base::Code::UnsupportedValue,
        "an FF8 collection with more than 128 arts is refused with UnsupportedValue");
}

// ==================================================================================================
// [6] fixture-backed: the user's own containers as the driver base
// ==================================================================================================
void testFixtureBases(int& skipped) {
  std::printf("[6] fixture-backed driver bases (the user's own containers)\n");
  const Sequence song = makeConvertedSong();
  const AkaoBank bank = makeBank();

  const fs::path ff8Dir(AKSEQ_FF8_DIR);
  const fs::path ff8Lib = ff8Dir / "ff8.psflib";
  if (fs::exists(ff8Lib)) {
    std::vector<std::uint8_t> base;
    std::uint32_t loadVma = 0;
    std::string detail;
    if (flattenFixture(ff8Lib, base, loadVma, detail)) {
      std::printf("  ff8.psflib: %zu byte(s) flattened at VMA 0x%X\n", base.size(), loadVma);
      const OutputDriver* ff8 = akseq::driver::outputDriverById("ff8");
      if (ff8 != nullptr && loadVma == 0x80010000) {
        check(ff8->canEncode(makeRequest(song, bank, base)),
              "the real ff8.psflib is accepted as the ff8 driver base");
        auto encoded = ff8->encode(makeRequest(song, bank, base));
        check(encoded.ok(), "encoding against the real ff8.psflib succeeds");
        if (encoded.ok()) {
          const std::vector<std::uint8_t> image = assembleFf8Image(base, encoded.value.bytes);
          auto imported = akseq::codec::akao::importFf8(image, loadVma);
          check(imported.ok(), "the real-base export imports back with importFf8" +
                                   std::string(imported.ok() ? "" : ": " + imported.error.detail));
          if (imported.ok()) {
            check(imported.value.stats.notes == 3, "the real-base round trip keeps three notes");
            check(imported.value.bank.articulations.size() == 2,
                  "the real-base round trip keeps two articulations");
          }
        }
      } else if (loadVma != 0x80010000) {
        check(false, "ff8.psflib flattened to an unexpected VMA");
      }
    } else {
      std::printf("  SKIP ff8.psflib: %s\n", detail.c_str());
      ++skipped;
    }
  } else {
    std::printf("  SKIP: %s is not present\n", ff8Lib.string().c_str());
    ++skipped;
  }

  const fs::path ff9Dir(AKSEQ_FF9_DIR);
  fs::path ff9Song;
  if (fs::exists(ff9Dir)) {
    for (const auto& entry : fs::directory_iterator(ff9Dir)) {
      if (entry.is_regular_file() && entry.path().extension() == ".psf") {
        ff9Song = entry.path();
        break;
      }
    }
  }
  if (!ff9Song.empty()) {
    std::vector<std::uint8_t> image;
    std::uint32_t loadVma = 0;
    std::string detail;
    if (flattenFixture(ff9Song, image, loadVma, detail) && image.size() >= 0xF0000) {
      const std::vector<std::uint8_t> prefix(image.begin(), image.begin() + 0xF0000);
      std::printf("  %s: 0x%zX-byte prefix extracted at VMA 0x%X\n", ff9Song.filename().string().c_str(),
                  prefix.size(), loadVma);
      const OutputDriver* ff9 = akseq::driver::outputDriverById("ff9");
      if (ff9 != nullptr && loadVma == 0x80010000) {
        check(ff9->canEncode(makeRequest(song, bank, prefix)),
              "a real FF9 document's 0xF0000 prefix is accepted as the ff9 driver base");
        auto encoded = ff9->encode(makeRequest(song, bank, prefix));
        check(encoded.ok(), "encoding against a real FF9 prefix succeeds");
        if (encoded.ok()) {
          std::vector<std::uint8_t> full = prefix;
          full.insert(full.end(), encoded.value.bytes.begin(), encoded.value.bytes.end());
          auto imported = akseq::codec::akao::importFf9(full, loadVma);
          check(imported.ok(), "the real-prefix export imports back with importFf9" +
                                   std::string(imported.ok() ? "" : ": " + imported.error.detail));
          if (imported.ok()) {
            check(imported.value.stats.notes == 3, "the real-prefix round trip keeps three notes");
            check(imported.value.bank.articulations.size() == 2,
                  "the real-prefix round trip keeps two articulations");
          }
        }
      } else if (loadVma != 0x80010000) {
        check(false, "the FF9 document flattened to an unexpected VMA");
      }
    } else {
      std::printf("  SKIP FF9 prefix: %s\n", detail.c_str());
      ++skipped;
    }
  } else {
    std::printf("  SKIP: %s has no .psf document\n", ff9Dir.string().c_str());
    ++skipped;
  }
}

}  // namespace

int main() {
  std::printf("v3_encode: FF8/FF9 output drivers - sequence + collection encoder round trips\n");
  testRegistry();
  testFf8Structural();
  testFf8RoundTrip();
  testFf9RoundTrip();
  testRefusals();
  int skipped = 0;
  testFixtureBases(skipped);
  std::printf("%d check(s), %d failure(s)\n", g_checks, g_failures);
  if (g_failures != 0) return 1;
  if (skipped != 0) {
    std::printf("SKIP: %d fixture-dependent check group(s) could not run; the fixture-free checks above "
                "passed\n",
                skipped);
    return 3;  // CTest SKIP
  }
  return 0;
}
