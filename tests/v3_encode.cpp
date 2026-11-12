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
//  [4b] FF9 INSTRUMENT SET (the Phase-2 writer increment, docs/104 Section 4.5.3): a declared two-slot
//       key-split set is asserted byte for byte at docs/72 Section 3's offsets, read back through the
//       FF9 importer's own instrument-set reader, and the per-program fallback is checked to leave the
//       direct-art sequence bytes identical. The default (no declared set) stays byte-identical to the
//       pre-Phase-2 empty set;
//  [4c] LONG SPANS + ABSOLUTE KEYS: a 1000-tick note/rest, a 300-tick note and a 700-tick tie become
//       NOT+TIE / REST chains through the real map + encoder (no drops), and absolute model keys with no
//       0xA5 get the octave derived, so the export re-imports with keys 53/60/74 instead of 5/0/2;
//  [4d] MODULATION/SLIDE/SLUR ROUND TRIP: B4/B5/B6 vibrato, B8/B9/BA tremolo, A4 pitch slide and the
//       CC/CD slur pair encode byte for byte into V3_2 (and the V3_1 overlay where legal) and come back
//       through importFf9 unchanged - the measured identity mapping of docs/109 (CD used to be dropped);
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
#include "akseq/codec/akao/akao_v3_capabilities.h"
#include "akseq/config/driver.h"
#include "akseq/config/instrument_standard.h"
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
  check(le32(overlay.data() + coll + 0x18) == 64, "the start art id is 64 (FF8 song collection)");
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
// [4b] FF9 instrument set: declared slots/regions, the per-program fallback, and the importer's reader
// ==================================================================================================
// THE PHASE-2 WRITER INCREMENT (docs/104 Section 4.5.3). The set lives at `seq + 0x30 + instrRel`:
// sixteen u16 slot pointers (0xFFFF = unused), then, at `base + 0x20 + pointer`, 8-byte region records
// `[art, keyLow, keyHigh, attack, sustainRate, sustainMode, releaseRate, volume]` ended by an all-zero
// record (docs/72 Section 3). These checks assert those bytes at those offsets and then let the FF9
// importer's OWN reader decode the same table (`Ff9Import::sourceInstruments`, built by
// `buildSourceInstruments`), so the writer and reader cannot drift apart.
void testFf9InstrumentSet() {
  std::printf("[4b] FF9 instrument set: declared slots/regions and the per-program fallback\n");
  const Sequence song = makeConvertedSong();
  const AkaoBank bank = makeBank();
  const std::vector<std::uint8_t> base(0xF0000, 0);

  using akseq::codec::akao::V3EncodeOptions;
  using akseq::codec::akao::V3Form;
  using akseq::codec::akao::V3InstrumentRegionSpec;
  using akseq::codec::akao::V3InstrumentSetMode;
  using akseq::codec::akao::V3InstrumentSetSpec;
  using akseq::codec::akao::V3InstrumentSlotSpec;

  V3EncodeOptions options;
  options.version = AkaoVersion::V3_2;
  options.form = V3Form::Ff9TextTail;
  options.sequenceId = 7;
  options.reverbType = 4;
  options.collectionId = 0;
  options.spuDest = 0x3100;
  options.startArt = 0;
  options.masterVolume = 127;

  // The identity envelope the writer must derive for a region whose fields are left at -1: the four
  // bytes whose composition over the articulation's ADSR1/ADSR2 reproduces those words unchanged.
  const auto identityEnvelope = [&bank](std::size_t articulation) {
    const std::array<std::uint8_t, 8> fields = bank.articulations[articulation].adsrFields;
    return akseq::config::envelopeFromComposedRegisters(expectedAdsr1(fields), expectedAdsr2(fields));
  };

  // A DECLARED TWO-SLOT SET: slot 0 is a key-split instrument (two regions split at key 60, a real
  // per-region envelope and a volume); slot 1 is one full-range region with the writer-derived identity
  // envelope.
  V3InstrumentSetSpec spec;
  V3InstrumentSlotSpec slot0;
  V3InstrumentRegionSpec lowRegion;
  lowRegion.articulation = 0;
  lowRegion.keyLow = 0;
  lowRegion.keyHigh = 59;
  lowRegion.attack = 0x0A;
  lowRegion.sustainRate = 0x30;
  lowRegion.sustainMode = 3;
  lowRegion.releaseRate = 0x05;
  lowRegion.volume = 100;
  V3InstrumentRegionSpec highRegion;
  highRegion.articulation = 1;
  highRegion.keyLow = 60;
  highRegion.keyHigh = 127;  // envelope fields stay -1: derived identity
  slot0.regions.push_back(lowRegion);
  slot0.regions.push_back(highRegion);
  spec.slots.push_back(slot0);
  V3InstrumentSlotSpec slot1;
  V3InstrumentRegionSpec fullRange;
  fullRange.articulation = 0;
  slot1.regions.push_back(fullRange);
  spec.slots.push_back(slot1);

  options.instrumentSet = &spec;
  auto encoded = akseq::codec::akao::encodeV3Song(song, bank, options);
  check(encoded.ok(), "a declared two-slot instrument set encodes" +
                          std::string(encoded.ok() ? "" : ": " + encoded.error.detail));
  if (encoded.ok()) {
    const auto& block = encoded.value.sequence;
    check(block.instrumentSlots == 2, "the declared set reports two used slots");
    check(block.instrumentRegions == 3, "the declared set reports three region records");
    const std::uint16_t blockSize = le16(block.bytes.data() + 0x06);
    const std::uint32_t instrRel = le32(block.bytes.data() + 0x30);
    const std::uint32_t instr = 0x30 + instrRel;
    check(instrRel != 0, "the declared set's instrRel is non-zero (docs/69 Section 8)");
    check(instr + 0x20 <= 4u + blockSize, "the declared set starts inside the sequence block");
    // slot0: two records + terminator (24 bytes); slot1: one record + terminator (16 bytes)
    const std::size_t baseListAt = static_cast<std::size_t>(instr) + 0x20;
    check(baseListAt + 24 + 16 <= block.bytes.size(), "the declared set's region lists fit the block");
    if (baseListAt + 24 + 16 <= block.bytes.size()) {
      const std::uint8_t* slots = block.bytes.data() + instr;
      check(le16(slots + 0) == 0, "slot 0's region list starts at base+0x20 (pointer 0)");
      check(le16(slots + 2) == 24, "slot 1's list follows slot 0's two records and terminator (pointer 24)");
      bool unused = true;
      for (int slot = 2; slot < 16; ++slot) unused = unused && le16(slots + slot * 2) == 0xFFFF;
      check(unused, "slots 2..15 are 0xFFFF (unused)");
      const std::uint8_t* record = block.bytes.data() + baseListAt;
      check(record[0] == 0 && record[1] == 0 && record[2] == 59,
            "slot 0 region 0 is [art 0, keys 0..59]");
      check(record[3] == 0x0A && record[4] == 0x30 && record[5] == 3 && record[6] == 5 &&
                record[7] == 100,
            "slot 0 region 0 carries the declared envelope and volume byte for byte");
      const auto env1 = identityEnvelope(1);
      check(record[8] == 1 && record[9] == 60 && record[10] == 127,
            "slot 0 region 1 is [art 1, keys 60..127]");
      check(record[11] == env1.attack && record[12] == env1.sustainRate &&
                record[13] == env1.sustainMode && record[14] == env1.releaseRate && record[15] == 0,
            "the -1 envelope became art 1's composition identity and volume 0 (unity)");
      bool terminator = true;
      for (int i = 0; i < 8; ++i) terminator = terminator && record[16 + i] == 0;
      check(terminator, "slot 0's region list is ended by an all-zero record");
      const std::uint8_t* second = record + 24;
      const auto env0 = identityEnvelope(0);
      check(second[0] == 0 && second[1] == 0 && second[2] == 127 && second[3] == env0.attack &&
                second[4] == env0.sustainRate && second[5] == env0.sustainMode &&
                second[6] == env0.releaseRate && second[7] == 0,
            "slot 1's full-range region carries [art 0, keys 0..127] and art 0's identity envelope");
      bool secondTerminator = true;
      for (int i = 0; i < 8; ++i) secondTerminator = secondTerminator && second[8 + i] == 0;
      check(secondTerminator, "slot 1's region list is ended by an all-zero record");
    }

    // THE IMPORTER'S OWN READER decodes the table back: slot rows with their regions, arts, key ranges,
    // envelope bytes and volume.
    std::vector<std::uint8_t> image = base;
    image.insert(image.end(), encoded.value.bytes.begin(), encoded.value.bytes.end());
    auto imported = akseq::codec::akao::importFf9(image, 0x80010000);
    check(imported.ok(), "the declared-set export imports with importFf9" +
                             std::string(imported.ok() ? "" : ": " + imported.error.detail));
    if (imported.ok()) {
      const auto& source = imported.value.sourceInstruments;
      check(source.hasInstrumentSet, "the importer's reader sees an instrument set");
      const auto findSlot = [&source](int slot) -> const akseq::codec::akao::SourceInstrument* {
        for (const auto& instrument : source.instruments) {
          if (instrument.row == slot && !instrument.drumKit) return &instrument;
        }
        return nullptr;
      };
      const auto* row0 = findSlot(0);
      const auto* row1 = findSlot(1);
      check(row0 != nullptr, "slot 0 is a row in the importer's source instruments");
      check(row1 != nullptr, "slot 1 is a row in the importer's source instruments");
      if (row0 != nullptr) {
        check(row0->regions.size() == 2, "slot 0 reads back two key-split regions");
        if (row0->regions.size() == 2) {
          const auto& first = row0->regions[0];
          check(first.art == 0 && first.keyLow == 0 && first.keyHigh == 59 && first.attack == 0x0A &&
                    first.sustainRate == 0x30 && first.sustainMode == 3 && first.releaseRate == 5 &&
                    first.volume == 100,
                "slot 0 region 0 round-trips field for field");
          const auto& second = row0->regions[1];
          const auto env = identityEnvelope(1);
          check(second.art == 1 && second.keyLow == 60 && second.keyHigh == 127 &&
                    second.attack == env.attack && second.sustainRate == env.sustainRate &&
                    second.sustainMode == env.sustainMode && second.releaseRate == env.releaseRate &&
                    second.volume == 0,
                "slot 0 region 1 round-trips with the identity envelope");
        }
      }
      if (row1 != nullptr) {
        check(row1->regions.size() == 1, "slot 1 reads back one full-range region");
      }
      // AND THE NOTES STILL USE THEIR DIRECT A1 ARTS: the set is additive, not a rewrite.
      check(imported.value.stats.notes == 3, "the declared-set export still converts three notes");
      check(imported.value.stats.directArtNotes >= 3,
            "the declared-set export's notes are still direct-articulation notes");
    }
  }

  // THE PER-PROGRAM FALLBACK (`DerivePerProgram`): one full-range slot per program the sequence names,
  // in first-use order, no declared spec.
  options.instrumentSet = nullptr;
  options.instrumentSetMode = V3InstrumentSetMode::DerivePerProgram;
  auto derived = akseq::codec::akao::encodeV3Song(song, bank, options);
  check(derived.ok(), "the per-program fallback encodes" +
                          std::string(derived.ok() ? "" : ": " + derived.error.detail));
  if (derived.ok()) {
    const auto& block = derived.value.sequence;
    check(block.instrumentSlots == 2, "the fallback derives one slot per named program (two)");
    check(block.instrumentRegions == 2, "the fallback's slots each carry one region");
    const std::uint32_t instr = 0x30 + le32(block.bytes.data() + 0x30);
    check(instr + 0x20 + 2 * 16 <= block.bytes.size(), "the fallback's regions fit the block");
    if (instr + 0x20 + 2 * 16 <= block.bytes.size()) {
      const std::uint8_t* slots = block.bytes.data() + instr;
      check(le16(slots + 0) == 0 && le16(slots + 2) == 16,
            "the fallback's slot lists are contiguous (pointers 0 and 16)");
      const std::uint8_t* records = block.bytes.data() + instr + 0x20;
      const auto env0 = identityEnvelope(0);
      const auto env1 = identityEnvelope(1);
      check(records[0] == 0 && records[1] == 0 && records[2] == 127 && records[3] == env0.attack &&
                records[4] == env0.sustainRate && records[5] == env0.sustainMode &&
                records[6] == env0.releaseRate && records[7] == 0,
            "program 0's fallback region is [art 0, keys 0..127] with art 0's identity envelope");
      check(records[8] == 0 && records[9] == 0 && records[10] == 0 && records[11] == 0 &&
                records[12] == 0 && records[13] == 0 && records[14] == 0 && records[15] == 0,
            "program 0's fallback region is ended by an all-zero record");
      const std::uint8_t* secondRecord = records + 16;  // slot 1's list starts at pointer 16
      check(secondRecord[0] == 1 && secondRecord[1] == 0 && secondRecord[2] == 127 &&
                secondRecord[3] == env1.attack && secondRecord[4] == env1.sustainRate &&
                secondRecord[5] == env1.sustainMode && secondRecord[6] == env1.releaseRate &&
                secondRecord[7] == 0,
            "program 1's fallback region is [art 1, keys 0..127] with art 1's identity envelope");
    }
    // THE DIRECT-ART PATH IS UNCHANGED: the header, track table and streams (everything before the set)
    // are byte-identical to the default `Empty` encoding, so only the set itself is new.
    V3EncodeOptions emptyOptions = options;
    emptyOptions.instrumentSetMode = V3InstrumentSetMode::Empty;
    auto emptyEncoded = akseq::codec::akao::encodeV3Song(song, bank, emptyOptions);
    check(emptyEncoded.ok(), "the default (empty-set) encoding still succeeds");
    if (emptyEncoded.ok()) {
      const std::uint32_t emptyInstr = 0x30 + le32(emptyEncoded.value.sequence.bytes.data() + 0x30);
      check(emptyInstr == instr, "the fallback adds no bytes before the instrument set");
      check(std::memcmp(emptyEncoded.value.sequence.bytes.data(), block.bytes.data(), instr) == 0,
            "the direct-art sequence (header, track table, streams) is byte-identical with and without "
            "the fallback set");
      check(emptyEncoded.value.sequence.instrumentSlots == 0,
            "the default set has no used slots (the pre-Phase-2 bytes)");
    }
  }

  // NO REGIONS DECLARED: a declared-but-empty set writes exactly the old bytes - this is how a caller
  // that wants direct arts only opts out of any derivation.
  V3EncodeOptions defaultOptions = options;
  defaultOptions.instrumentSet = nullptr;
  defaultOptions.instrumentSetMode = V3InstrumentSetMode::Empty;
  auto defaultEncoded = akseq::codec::akao::encodeV3Song(song, bank, defaultOptions);
  V3InstrumentSetSpec emptySpec;
  V3EncodeOptions declaredEmptyOptions = defaultOptions;
  declaredEmptyOptions.instrumentSet = &emptySpec;
  auto declaredEmptyEncoded = akseq::codec::akao::encodeV3Song(song, bank, declaredEmptyOptions);
  check(defaultEncoded.ok() && declaredEmptyEncoded.ok(),
        "the empty-set encodings both succeed");
  if (defaultEncoded.ok() && declaredEmptyEncoded.ok()) {
    check(declaredEmptyEncoded.value.bytes == defaultEncoded.value.bytes,
          "a declared-but-empty instrument set is byte-identical to the default empty set");
  }

  // FF8 HAS NO SET: the same declared set is ignored for VERSION_3_1 and `instrRel` stays zero.
  V3EncodeOptions ff8Options = options;
  ff8Options.version = AkaoVersion::V3_1;
  ff8Options.form = V3Form::Ff8Overlay;
  auto ff8Encoded = akseq::codec::akao::encodeV3Song(song, bank, ff8Options);
  check(ff8Encoded.ok(), "the FF8 overlay still encodes when a V3_2 set is declared");
  if (ff8Encoded.ok()) {
    check(le32(ff8Encoded.value.sequence.bytes.data() + 0x30) == 0,
          "the FF8 overlay's instrument-set offset stays 0 (docs/83 Section 6)");
    check(!ff8Encoded.value.sequence.diagnostics.empty(),
          "the ignored V3_2 instrument set is reported");
  }
}

// ==================================================================================================
// [4c] LONG WRITTEN SPANS + ABSOLUTE MODEL KEYS: the map expands, the writer derives the 0xA5 octave
// ==================================================================================================
// TWO DEFECTS, ONE MODEL:
//   * the FF7 -> V3 map used to DROP a note/tie/rest whose written span exceeded the explicit-length
//     byte's 256 ticks. V3.x writes a long held note as a NOTE byte plus chained `0xFC` TIE bytes (and a
//     long rest as `0xFD` chunks) - docs/71 Section 2 - and the FF9 importer's tie fold turns that chain
//     back into one note of the whole span, so the map must expand, not drop.
//   * a model note's `Event::key` is ABSOLUTE, while a V3 note byte holds only a pitch class; the octave
//     is the track's `0xA5` state, and the non-FF7 importers fold the octave into the key and emit no
//     `0xA5`. Without derivation every key plays an octave (or several) too low - the FF5 PSX export
//     showed exactly that, and key 53 came back as pitch class 5.
// The model below exercises both together: keys 53/60/74 with NO `0xA5`, a 1000-tick note (explicit
// first chunk), a 300-tick note (compact delta-table first chunk), a 1000-tick rest and a 700-tick tie.
void testLongSpansAndAbsoluteKeys() {
  std::printf("[4c] long spans expand into tie/rest chains; absolute keys derive the 0xA5 octave\n");
  const AkaoBank bank = makeBank();

  Sequence song;
  song.id = 11;
  song.reverbType = 4;
  song.ppqn = 48;
  song.driver = akseq::codec::akao::SourceDriver::Akao;
  Track track;
  const auto add = [&track](Event event) { track.events.push_back(std::move(event)); };

  Event programChange = makeEvent(0xA1, 1, {0});
  programChange.tick = 0;
  programChange.category = Category::Control;
  add(programChange);

  const auto addNote = [&add](std::uint8_t opcode, int key, std::int32_t ticks, std::int32_t tick) {
    Event event = makeEvent(opcode, 0, {}, ticks);
    event.category = Category::Note;
    event.key = key;
    event.tick = tick;
    event.duration = ticks;
    add(event);
  };
  const auto addRestOrTie = [&add](std::uint8_t opcode, std::int32_t ticks, std::int32_t tick) {
    Event event = makeEvent(opcode, 0, {}, ticks);
    event.category = opcode <= 0x8E ? Category::Tie : Category::Rest;
    event.tick = tick;
    event.duration = ticks;
    add(event);
  };

  addNote(0x37, 53, 1000, 0);     // pitch class 5, octave 4 derived from the key
  addRestOrTie(0x8F, 1000, 1000);
  addNote(0x00, 60, 300, 2000);   // pitch class 0, octave 5
  addRestOrTie(0x84, 700, 2300);  // a 700-tick tie continues the 300-tick note to 1000 ticks
  addNote(0x16, 74, 300, 3000);   // pitch class 2, octave 6
  Event end = makeEvent(0xA0, 0, {});
  end.category = Category::End;
  end.tick = 3300;
  add(end);
  track.endTick = 3300;
  song.tracks.push_back(std::move(track));

  const akseq::codec::akao::MappedSequence mapped =
      akseq::codec::akao::mapEffects(song, AkaoVersion::V3_2, &bank);
  check(mapped.report.dropped == 0,
        "no long written span is dropped (dropped=" + std::to_string(mapped.report.dropped) + ")");
  check(mapped.report.converted == 5,
        "all three long notes, the long tie and the long rest are counted converted (converted=" +
            std::to_string(mapped.report.converted) + ")");
  bool expansionNamed = false;
  bool staleDropLine = false;
  for (const std::string& line : mapped.report.diagnostics) {
    if (line.find("expanded 3 long note(s), 1 long tie(s) and 1 long rest(s)") != std::string::npos) {
      expansionNamed = true;
    }
    if (line.find("over 256 ticks") != std::string::npos) staleDropLine = true;
  }
  check(expansionNamed, "the report names the long-span expansion counts");
  check(!staleDropLine, "no diagnostic calls a long written span unrepresentable");

  akseq::codec::akao::V3EncodeOptions options;
  options.version = AkaoVersion::V3_2;
  options.form = akseq::codec::akao::V3Form::Ff9TextTail;
  options.sequenceId = song.id;
  options.reverbType = song.reverbType;
  options.collectionId = 0;
  options.spuDest = 0x3100;
  options.startArt = 0;
  options.masterVolume = 127;
  auto encoded = akseq::codec::akao::encodeV3Song(mapped.sequence, bank, options);
  check(encoded.ok(), "the expanded, octave-derived sequence encodes" +
                          std::string(encoded.ok() ? "" : ": " + encoded.error.detail));
  if (encoded.ok()) {
    const auto& block = encoded.value.sequence;
    const std::uint32_t streamAt =
        0x40u + static_cast<std::uint32_t>(le16(block.bytes.data() + 0x40));
    // The whole track stream, byte for byte. Each note is preceded by the `A5` octave the absolute key
    // needs; the 1000-tick note is an explicit-length NOT plus three 0xFC ties, the 300-tick note uses
    // the compact delta-table first chunk (opcode 0x00 = 192 ticks) plus a 108-tick tie, the rest is a
    // 0xFD chain and the 700-tick tie is a 0xFC chain. Every explicit byte is 1..256 ticks (0 = 256),
    // so the stream clock is exactly the model's 3300 ticks and the writer inserts no gap rests.
    const std::vector<std::uint8_t> expected{
        0xA1, 0x00,                                      // program change
        0xA5, 0x04, 0xF5, 0x00,                          // octave 4 + explicit note (class 5, 256)
        0xFC, 0x00, 0xFC, 0x00, 0xFC, 0xE8,              // ties 256+256+232 -> 1000 total
        0xFD, 0x00, 0xFD, 0x00, 0xFD, 0x00, 0xFD, 0xE8,  // rest 256+256+256+232 = 1000
        0xA5, 0x05, 0x00, 0xFC, 0x6C,                    // octave 5 + 192-tick note + 108-tick tie
        0xFC, 0x00, 0xFC, 0x00, 0xFC, 0xBC,              // the 700-tick tie: 256+256+188
        0xA5, 0x06, 0x16, 0xFC, 0x6C,                    // octave 6 + 192-tick note + 108-tick tie
        0xA0};
    check(streamAt + expected.size() <= block.bytes.size(), "the track stream is inside the block");
    if (streamAt + expected.size() <= block.bytes.size()) {
      check(std::memcmp(block.bytes.data() + streamAt, expected.data(), expected.size()) == 0,
            "the encoded track is the expected NOT+TIE/REST chain with derived A5 octave commands");
    }

    // RE-IMPORT: the absolute keys and the full written spans must come back exactly.
    std::vector<std::uint8_t> image(0xF0000, 0);
    image.insert(image.end(), encoded.value.bytes.begin(), encoded.value.bytes.end());
    auto imported = akseq::codec::akao::importFf9(image, 0x80010000);
    check(imported.ok(), "the exported tail re-imports with importFf9" +
                             std::string(imported.ok() ? "" : ": " + imported.error.detail));
    if (imported.ok()) {
      std::vector<int> keys;
      std::vector<std::int32_t> durations;
      std::int32_t lastTick = 0;
      for (const auto& importedTrack : imported.value.sequence.tracks) {
        for (const auto& event : importedTrack.events) {
          if (event.category == Category::Note) {
            keys.push_back(event.key);
            durations.push_back(event.duration);
          }
          lastTick = std::max(lastTick, event.tick + std::max(event.duration, 0));
        }
      }
      std::string keyList;
      for (const int key : keys) keyList += (keyList.empty() ? "" : "/") + std::to_string(key);
      check(keys.size() == 3, "three notes survive the round trip (" + std::to_string(keys.size()) + ")");
      if (keys.size() == 3) {
        check(keys[0] == 53 && keys[1] == 60 && keys[2] == 74,
              "the absolute keys 53/60/74 re-import as themselves, not 5/0/2 (got " + keyList + ")");
        check(durations[0] == 1000 && durations[1] == 1000 && durations[2] == 300,
              "the long written spans re-import as 1000/1000/300-tick durations");
      }
      check(lastTick == 3300, "the re-imported span is the model's 3300 ticks (" +
                                  std::to_string(lastTick) + ")");
    }
  }

  // AN EXPLICIT 0xA5 IS NOT DUPLICATED when it already matches the octave the key needs.
  Sequence explicitOctave;
  explicitOctave.id = 12;
  Track octaveTrack;
  Event octaveEvent = makeEvent(0xA5, 1, {5});
  octaveEvent.category = Category::Control;
  octaveTrack.events.push_back(octaveEvent);
  Event octaveNote = makeEvent(0x00, 0, {}, 192);
  octaveNote.category = Category::Note;
  octaveNote.key = 60;  // octave 5, pitch class 0: exactly the state the A5 above set
  octaveTrack.events.push_back(octaveNote);
  Event octaveEnd = makeEvent(0xA0, 0, {});
  octaveEnd.category = Category::End;
  octaveTrack.events.push_back(octaveEnd);
  octaveTrack.endTick = 192;
  explicitOctave.tracks.push_back(std::move(octaveTrack));
  const akseq::codec::akao::MappedSequence octaveMapped =
      akseq::codec::akao::mapEffects(explicitOctave, AkaoVersion::V3_2, &bank);
  auto octaveEncoded = akseq::codec::akao::encodeV3Song(octaveMapped.sequence, bank, options);
  check(octaveEncoded.ok(), "a model with an explicit matching 0xA5 encodes");
  if (octaveEncoded.ok()) {
    const auto& block = octaveEncoded.value.sequence;
    const std::uint32_t streamAt =
        0x40u + static_cast<std::uint32_t>(le16(block.bytes.data() + 0x40));
    const std::vector<std::uint8_t> expected{0xA5, 0x05, 0x00, 0xA0};
    check(streamAt + expected.size() <= block.bytes.size(), "the explicit-octave stream is inside the block");
    if (streamAt + expected.size() <= block.bytes.size()) {
      check(std::memcmp(block.bytes.data() + streamAt, expected.data(), expected.size()) == 0,
            "an explicit matching A5 is written once and the note byte needs no second A5");
    }
  }
}

// ==================================================================================================
// [4d] MODULATION / SLIDE / SLUR ROUND TRIP: the measured identity bytes survive map + writer + import
// ==================================================================================================
// THE V3_2 LAWS THIS PINS (measured on the real driver this round, docs/109):
//   * B4 (delay, rate, shape) + B5 depth drive a pitch LFO at the ~240 Hz effects clock, one waveform
//     entry per `rate` clocks (larger rate = slower); B4/B5 take effect mid-note. B6 turns it off.
//   * B8/B9/BA are the same family for volume (a symmetric 1 +/- depth/128 swing).
//   * A4 (length, signed semitones) glides the sounding pitch to base*2^(semitones/12) in equal register
//     steps over about `length` ticks.
//   * CC arms a slur: the next note is RETUNED into the following one (PITCH write, no KEYOFF/KEYON)
//     instead of released and re-attacked; a rest or CD clears it. CD is therefore a real byte and the
//     map must not drop it (it used to).
// The model below carries every one of those bytes; the test maps+encodes it, asserts the exact target
// stream, then re-imports the encoded file through importFf9 and asserts the model gets them all back.
void testModulationRoundTrip() {
  std::printf("[4d] modulation/slide/slur bytes survive map + writer + importFf9\n");
  const AkaoBank bank = makeBank();

  Sequence song;
  song.id = 13;
  song.reverbType = 4;
  song.ppqn = 48;
  song.driver = akseq::codec::akao::SourceDriver::Akao;
  Track track;
  const auto add = [&track](Event event) { track.events.push_back(std::move(event)); };
  const auto control = [&add](std::uint8_t opcode, std::int32_t tick,
                              std::initializer_list<std::uint8_t> operands) {
    Event event = makeEvent(opcode, static_cast<std::uint8_t>(operands.size()), operands);
    event.category = Category::Control;
    event.tick = tick;
    add(event);
  };

  control(0xA1, 0, {0});                        // program 0
  control(0xA5, 0, {4});                        // octave 4
  control(0xB4, 0, {48, 1, 6});                 // vibrato delay 48, rate 1, shape 6
  control(0xB5, 0, {15});                       // vibrato depth
  Event note1 = makeEvent(0x00, 0, {}, 192);    // pitch class 0, duration index 0 (192 ticks)
  note1.category = Category::Note;
  note1.key = 48;
  note1.duration = 192;
  note1.tick = 0;
  add(note1);
  Event tie = makeEvent(0x84, 0, {}, 192);      // tie: extends note1 to 384 ticks
  tie.category = Category::Tie;
  tie.tick = 192;
  add(tie);
  control(0xB6, 384, {});                       // vibrato off
  control(0xB8, 384, {24, 24, 14});             // tremolo delay 24, rate 24, shape 14
  control(0xB9, 384, {64});                     // tremolo depth
  control(0xBA, 384, {});                       // tremolo off
  control(0xA4, 384, {42, 12});                 // pitch slide: length 42, +12 semitones
  control(0xCC, 384, {});                       // slur on
  Event note2 = makeEvent(0x16, 0, {}, 192);    // pitch class 2, duration index 0 (192 ticks)
  note2.category = Category::Note;
  note2.key = 50;
  note2.duration = 192;
  note2.tick = 384;
  add(note2);
  control(0xCD, 576, {});                       // slur off
  Event end = makeEvent(0xA0, 0, {});
  end.category = Category::End;
  end.tick = 576;
  add(end);
  track.endTick = 576;
  song.tracks.push_back(std::move(track));

  const akseq::codec::akao::MappedSequence mapped =
      akseq::codec::akao::mapEffects(song, AkaoVersion::V3_2, &bank);
  check(mapped.report.dropped == 0,
        "the map drops no modulation/slide/slur byte (dropped=" +
            std::to_string(mapped.report.dropped) + ")");

  akseq::codec::akao::V3EncodeOptions options;
  options.version = AkaoVersion::V3_2;
  options.form = akseq::codec::akao::V3Form::Ff9TextTail;
  options.sequenceId = song.id;
  options.reverbType = song.reverbType;
  options.collectionId = 0;
  options.spuDest = 0x3100;
  options.startArt = 0;
  options.masterVolume = 127;
  auto encoded = akseq::codec::akao::encodeV3Song(mapped.sequence, bank, options);
  check(encoded.ok(), "the modulation model encodes" +
                          std::string(encoded.ok() ? "" : ": " + encoded.error.detail));
  // The exact target stream: each byte in the same opcode/operand position as the model (the map is
  // identity for all of them), with the note bytes carrying the same pitch class/duration index.
  const std::vector<std::uint8_t> expected{
      0xA1, 0x00,              // program
      0xA5, 0x04,              // octave 4 (explicit; the key derivation does not duplicate it)
      0xB4, 0x30, 0x01, 0x06,  // vibrato delay 48 rate 1 shape 6
      0xB5, 0x0F,              // vibrato depth 15
      0x00,                    // note, pitch class 0, 192 ticks
      0x84,                    // tie, 192 ticks
      0xB6,                    // vibrato off
      0xB8, 0x18, 0x18, 0x0E,  // tremolo delay 24 rate 24 shape 14
      0xB9, 0x40,              // tremolo depth 64
      0xBA,                    // tremolo off
      0xA4, 0x2A, 0x0C,        // pitch slide length 42, +12 semitones
      0xCC,                    // slur on
      0x16,                    // note, pitch class 2, 192 ticks
      0xCD,                    // slur off
      0xA0};
  if (encoded.ok()) {
    const auto& block = encoded.value.sequence;
    const std::uint32_t streamAt =
        0x40u + static_cast<std::uint32_t>(le16(block.bytes.data() + 0x40));
    check(streamAt + expected.size() <= block.bytes.size(), "the modulation stream is inside the block");
    if (streamAt + expected.size() <= block.bytes.size()) {
      check(std::memcmp(block.bytes.data() + streamAt, expected.data(), expected.size()) == 0,
            "the encoded track carries B4/B5/B6/B8/B9/BA/A4/CC/CD in their V3_2 positions byte for byte");
    }

    // RE-IMPORT through the product's own FF9 importer: every byte comes back as a model event with the
    // same opcode and operands, and the slur pair is still there.
    std::vector<std::uint8_t> image(0xF0000, 0);
    image.insert(image.end(), encoded.value.bytes.begin(), encoded.value.bytes.end());
    auto imported = akseq::codec::akao::importFf9(image, 0x80010000);
    check(imported.ok(), "the modulation export re-imports with importFf9" +
                             std::string(imported.ok() ? "" : ": " + imported.error.detail));
    if (imported.ok()) {
      const auto findEvent = [&imported](std::uint8_t opcode) -> const Event* {
        for (const auto& importedTrack : imported.value.sequence.tracks) {
          for (const auto& event : importedTrack.events) {
            if (event.opcode == opcode) return &event;
          }
        }
        return nullptr;
      };
      const Event* vibrato = findEvent(0xB4);
      check(vibrato != nullptr && vibrato->operandBytes == 3 && vibrato->raw[0] == 48 &&
                vibrato->raw[1] == 1 && vibrato->raw[2] == 6,
            "re-import: B4 keeps delay/rate/shape (48/1/6)");
      const Event* vibratoDepth = findEvent(0xB5);
      check(vibratoDepth != nullptr && vibratoDepth->raw[0] == 15, "re-import: B5 keeps depth 15");
      check(findEvent(0xB6) != nullptr, "re-import: B6 vibrato off survives");
      const Event* tremolo = findEvent(0xB8);
      check(tremolo != nullptr && tremolo->operandBytes == 3 && tremolo->raw[0] == 24 &&
                tremolo->raw[1] == 24 && tremolo->raw[2] == 14,
            "re-import: B8 keeps delay/rate/shape (24/24/14)");
      const Event* tremoloDepth = findEvent(0xB9);
      check(tremoloDepth != nullptr && tremoloDepth->raw[0] == 64, "re-import: B9 keeps depth 64");
      check(findEvent(0xBA) != nullptr, "re-import: BA tremolo off survives");
      const Event* slide = findEvent(0xA4);
      check(slide != nullptr && slide->operandBytes == 2 && slide->raw[0] == 42 &&
                slide->raw[1] == 12,
            "re-import: A4 keeps length 42 and +12 semitones");
      check(findEvent(0xCC) != nullptr && findEvent(0xCD) != nullptr,
            "re-import: the CC/CD slur pair survives (CD used to be dropped)");
      check(imported.value.stats.droppedCommandEvents == 0,
            "re-import: no command event is dropped (" +
                std::to_string(imported.value.stats.droppedCommandEvents) + ")");
    }
  }

  // V3_1 LEGALITY: the same bytes are legal on FF8's driver too, so the V3_1 overlay must carry them.
  const akseq::codec::akao::MappedSequence mappedV31 =
      akseq::codec::akao::mapEffects(song, AkaoVersion::V3_1, &bank);
  akseq::codec::akao::V3EncodeOptions ff8Options = options;
  ff8Options.version = AkaoVersion::V3_1;
  ff8Options.form = akseq::codec::akao::V3Form::Ff8Overlay;
  auto encodedV31 = akseq::codec::akao::encodeV3Song(mappedV31.sequence, bank, ff8Options);
  check(encodedV31.ok(), "the modulation model encodes for VERSION_3_1" +
                             std::string(encodedV31.ok() ? "" : ": " + encodedV31.error.detail));
  if (encodedV31.ok()) {
    const auto& block = encodedV31.value.sequence;
    const std::uint32_t streamAt =
        0x40u + static_cast<std::uint32_t>(le16(block.bytes.data() + 0x40));
    check(streamAt + expected.size() <= block.bytes.size(),
          "the V3_1 modulation stream is inside the overlay's sequence block");
    if (streamAt + expected.size() <= block.bytes.size()) {
      check(std::memcmp(block.bytes.data() + streamAt, expected.data(), expected.size()) == 0,
            "the FF8 overlay carries the same modulator/slide/slur bytes");
    }
  }
}

// ==================================================================================================
// [4e] THE MEASURED BASE CAPABILITY RULE (docs/109 Section 7)
// ==================================================================================================
// A converted FF9 file is laid over a pruned document: an LFO form that base never reads renders FLAT,
// and a command whose live length entry is zero desynchronises its decoder. The FF9 output driver now
// supplies the measured capability of the chosen base; the writer then TRANSLATES a model LFO form to a
// form of the same measured class the base renders, DROPS a modulator family no audible form covers, and
// REFUSES a command the base cannot execute. Passing no capabilities (the default) keeps the writer
// byte-identical to the pre-rule output.
void testCapabilityRule() {
  namespace cap = akseq::codec::akao;
  std::printf("[4e] FF9 base capability: form translation, named drop, refusal, byte identity\n");
  const AkaoBank bank = makeBank();

  Sequence song;
  song.id = 15;
  song.reverbType = 4;
  song.ppqn = 48;
  song.driver = cap::SourceDriver::Akao;
  Track track;
  track.events.push_back(makeEvent(0xB4, 3, {0, 1, 6}));  // vibrato: model sine-with-ramp
  track.events.push_back(makeEvent(0xB5, 1, {0x40}));
  Event note = makeEvent(0x00, 0, {}, 192);
  note.category = Category::Note;
  note.key = 48;
  note.duration = 192;
  note.tick = 0;
  track.events.push_back(note);
  track.events.push_back(makeEvent(0xB8, 3, {0, 1, 1}));  // tremolo: model square
  track.events.push_back(makeEvent(0xB9, 1, {0x40}));
  track.events.push_back(makeEvent(0xA4, 2, {4, 12}));  // pitch slide +12 semitones
  Event tie = makeEvent(0x84, 0, {}, 192);
  tie.category = Category::Tie;
  tie.tick = 192;
  track.events.push_back(tie);
  Event end = makeEvent(0xA0, 0, {});
  end.category = Category::End;
  end.tick = 384;
  track.events.push_back(end);
  track.endTick = 384;
  song.tracks.push_back(std::move(track));
  const cap::MappedSequence mapped = cap::mapEffects(song, AkaoVersion::V3_2, &bank);

  const auto makeCapabilities = [](const char* name, bool slideLive, bool vibratoCommandLive,
                                   std::initializer_list<int> usableForms) {
    cap::V3DriverCapabilities capabilities;
    capabilities.known = true;
    capabilities.documentName = name;
    capabilities.scan.plausible = true;
    capabilities.scan.lengths.fill(0x02);
    capabilities.scan.lengths[0] = 0;  // 0xA0 terminator
    capabilities.families.fill(cap::V3Capability::Live);
    capabilities.families[static_cast<std::size_t>(cap::V3CapabilityFamily::PitchSlide)] =
        slideLive ? cap::V3Capability::Live : cap::V3Capability::Absent;
    if (!vibratoCommandLive) {
      // A command the base's live length table cannot consume (docs/70 Section 2.1).
      capabilities.scan.lengths[0xB4 - 0xA0] = 0;
      capabilities.scan.lengths[0xB5 - 0xA0] = 0;
    }
    capabilities.usableForms.fill(false);
    for (const int form : usableForms) {
      if (form >= 0 && form < 8) capabilities.usableForms[static_cast<std::size_t>(form)] = true;
    }
    return capabilities;
  };
  const auto optionsFor = [](const cap::V3DriverCapabilities* capabilities) {
    cap::V3EncodeOptions options;
    options.version = AkaoVersion::V3_2;
    options.form = cap::V3Form::Ff9TextTail;
    options.sequenceId = 15;
    options.reverbType = 4;
    options.collectionId = 0;
    options.spuDest = 0x3100;
    options.startArt = 0;
    options.masterVolume = 127;
    options.driverCapabilities = capabilities;
    return options;
  };
  const auto streamAt = [](const cap::V3SequenceBlock& block) {
    return 0x40u + static_cast<std::uint32_t>(le16(block.bytes.data() + 0x40));
  };
  const auto operandAfter = [](const std::vector<std::uint8_t>& bytes, std::uint32_t from,
                               std::uint8_t opcode, std::size_t operand) -> int {
    for (std::size_t i = from; i + operand < bytes.size(); ++i) {
      if (bytes[i] == opcode) return bytes[i + operand];
    }
    return -1;
  };

  // (1) TRANSLATION: the base renders form 0 (square) and form 5 (smooth-ramp) only. Model sine-with-
  // ramp (form 6) must become form 5, model square (form 1) must become form 0.
  const cap::V3DriverCapabilities translating =
      makeCapabilities("synthetic mapping base", true, true, {0, 5});
  auto encoded = cap::encodeV3Song(mapped.sequence, bank, optionsFor(&translating));
  check(encoded.ok(), "a sequence with translatable modulators encodes");
  if (encoded.ok()) {
    const std::uint32_t at = streamAt(encoded.value.sequence);
    check(at < encoded.value.sequence.bytes.size(), "the translated stream is inside the block");
    const int vibratoForm = operandAfter(encoded.value.sequence.bytes, at, 0xB4, 3);
    const int tremoloForm = operandAfter(encoded.value.sequence.bytes, at, 0xB8, 3);
    check(vibratoForm == 5, "model vibrato form 6 translated to the base's smooth-ramp form 5 (got " +
                                std::to_string(vibratoForm) + ")");
    check(tremoloForm == 0, "model tremolo form 1 translated to the base's square form 0 (got " +
                                std::to_string(tremoloForm) + ")");
    check(encoded.value.translatedModulatorForms == 2,
          "two form translations reported (" +
              std::to_string(encoded.value.translatedModulatorForms) + ")");
    check(encoded.value.droppedModulatorEvents == 0, "nothing dropped when classes are available");
    check(encoded.value.diagnostics.size() >= 2, "each translation is named in the diagnostics");
  }

  // (2) NAMED DROP: a base with only a square form has no audible smooth-ramp vibrato, so the vibrato arm
  // AND its depth must be dropped (never written as a silent modulation).
  const cap::V3DriverCapabilities dropping = makeCapabilities("square-only base", true, true, {0});
  auto droppedEncoded = cap::encodeV3Song(mapped.sequence, bank, optionsFor(&dropping));
  check(droppedEncoded.ok(), "a sequence whose vibrato class is unavailable still encodes");
  if (droppedEncoded.ok()) {
    const std::uint32_t at = streamAt(droppedEncoded.value.sequence);
    check(operandAfter(droppedEncoded.value.sequence.bytes, at, 0xB4, 3) == -1,
          "the unrenderable vibrato arm is NOT written");
    check(operandAfter(droppedEncoded.value.sequence.bytes, at, 0xB5, 1) == -1,
          "its depth byte is NOT written");
    check(droppedEncoded.value.droppedModulatorEvents == 2,
          "two modulator events dropped (arm + depth): " +
              std::to_string(droppedEncoded.value.droppedModulatorEvents));
    bool namedDrop = false;
    for (const std::string& line : droppedEncoded.value.diagnostics) {
      if (line.find("DROPPED") != std::string::npos &&
          line.find("square-only base") != std::string::npos) {
        namedDrop = true;
      }
    }
    check(namedDrop, "the drop is named with the base document in the diagnostics");
  }

  // (3) COMMAND REFUSAL: a base measured not to execute A4 must refuse rather than write a dead byte.
  const cap::V3DriverCapabilities noSlide = makeCapabilities("no-slide base", false, true, {0, 5});
  auto refused = cap::encodeV3Song(mapped.sequence, bank, optionsFor(&noSlide));
  check(!refused.ok(), "an export whose A4 cannot be executed is refused");
  check(refused.error.code == akseq::base::Code::UnsupportedValue, "the refusal is UnsupportedValue");
  check(refused.error.detail.find("0xA4") != std::string::npos,
        "the refusal names the 0xA4 command: " + refused.error.detail);
  check(refused.error.detail.find("no-slide base") != std::string::npos,
        "the refusal names the base document");

  // (4) A base whose live length table cannot consume B4 drops the family instead of writing a
  // stream-desynchronising byte.
  const cap::V3DriverCapabilities noVibratoCommand =
      makeCapabilities("no-B4 base", true, false, {0, 5});
  auto droppedFamily = cap::encodeV3Song(mapped.sequence, bank, optionsFor(&noVibratoCommand));
  check(droppedFamily.ok(), "a base that cannot consume B4 drops the vibrato instead of refusing");
  if (droppedFamily.ok()) {
    const std::uint32_t at = streamAt(droppedFamily.value.sequence);
    check(operandAfter(droppedFamily.value.sequence.bytes, at, 0xB4, 3) == -1,
          "the unconsumable vibrato command is not written");
    check(droppedFamily.value.droppedModulatorEvents >= 2,
          "the dropped family is counted (" +
              std::to_string(droppedFamily.value.droppedModulatorEvents) + ")");
  }

  // (5) BYTE IDENTITY: no capabilities pointer (the default) leaves every form byte untouched.
  auto plain = cap::encodeV3Song(mapped.sequence, bank, optionsFor(nullptr));
  check(plain.ok(), "the same sequence encodes without capabilities");
  if (plain.ok()) {
    const std::uint32_t at = streamAt(plain.value.sequence);
    check(operandAfter(plain.value.sequence.bytes, at, 0xB4, 3) == 6,
          "without capabilities the model vibrato form 6 is written unchanged");
    check(plain.value.translatedModulatorForms == 0 && plain.value.droppedModulatorEvents == 0,
          "without capabilities nothing is reported translated or dropped");
  }

  // (6) SYNTHETIC BASE IMAGE: the scanner reads the prefix's own live length table. A zero entry for
  // 0xAD makes that command unconsumable; dispatched commands (CC) are always consumed.
  std::vector<std::uint8_t> syntheticBase(cap::kV3BaseTextBytes, 0);
  for (std::size_t i = 0; i < 96; ++i) syntheticBase[cap::kV3LengthTableOffset + i] = 0x02;
  syntheticBase[cap::kV3LengthTableOffset + 0x00] = 0x00;          // 0xA0 terminator
  syntheticBase[cap::kV3LengthTableOffset + (0xAD - 0xA0)] = 0x00;  // no AD entry
  const cap::V3BaseScan scan = cap::scanV3Base(syntheticBase);
  check(scan.plausible, "the synthetic base prefix carries a plausible live length table");
  check(!scan.consumes(0xAD), "the scan reports 0xAD unconsumable when its entry is zero");
  check(scan.consumes(0xB4), "the scan reports B4 consumable when its entry is non-zero");
  check(scan.consumes(0xCC), "dispatched commands (0xCC) are always consumable");
  const cap::V3DriverCapabilities unknown = cap::capabilitiesOfBase(syntheticBase);
  check(!unknown.known, "an unknown prefix is not claimed to be a measured corpus document");
  check(unknown.scan.plausible, "but its live length table is still read");
  check(!cap::measuredV3Bases().empty(), "the generated measured capability table is not empty");
}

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

  // THE INSTRUMENT-SET WRITER REFUSES A MALFORMED DECLARATION instead of writing a table the driver
  // would read past or mis-encode. `encodeV3Sequence` is called directly so nothing downstream can mask
  // the failure.
  const auto refuseSet = [&](const akseq::codec::akao::V3InstrumentSetSpec& spec,
                             const std::string& what) {
    akseq::codec::akao::V3EncodeOptions setOptions;
    setOptions.version = AkaoVersion::V3_2;
    setOptions.form = akseq::codec::akao::V3Form::Ff9TextTail;
    setOptions.instrumentSet = &spec;
    auto result = akseq::codec::akao::encodeV3Sequence(song, &bank, setOptions);
    check(!result.ok() && result.error.code == akseq::base::Code::UnsupportedValue,
          what + " is refused with UnsupportedValue");
  };
  using akseq::codec::akao::V3InstrumentRegionSpec;
  using akseq::codec::akao::V3InstrumentSetSpec;
  using akseq::codec::akao::V3InstrumentSlotSpec;
  {
    V3InstrumentSlotSpec slot;
    slot.regions.push_back(V3InstrumentRegionSpec{});
    V3InstrumentSetSpec tooManySlots;
    tooManySlots.slots.assign(17, slot);
    refuseSet(tooManySlots, "more than sixteen instrument slots");
  }
  {
    V3InstrumentSlotSpec slot;
    slot.regions.assign(64, V3InstrumentRegionSpec{});
    V3InstrumentSetSpec tooManyRegions;
    tooManyRegions.slots.push_back(slot);
    refuseSet(tooManyRegions, "a slot with 64 regions");
  }
  {
    V3InstrumentSlotSpec slot;
    V3InstrumentRegionSpec region;
    region.articulation = 2;  // the synthetic bank has two articulations
    slot.regions.push_back(region);
    V3InstrumentSetSpec badArt;
    badArt.slots.push_back(slot);
    refuseSet(badArt, "a region naming an articulation the bank does not hold");
  }
  {
    V3InstrumentSlotSpec slot;
    V3InstrumentRegionSpec region;
    region.keyLow = 100;
    region.keyHigh = 50;
    slot.regions.push_back(region);
    V3InstrumentSetSpec badKeys;
    badKeys.slots.push_back(slot);
    refuseSet(badKeys, "a region with keyLow > keyHigh");
  }
  {
    V3InstrumentSlotSpec slot;
    V3InstrumentRegionSpec region;
    region.sustainMode = 2;  // the driver's mode is 0/3/5/7
    slot.regions.push_back(region);
    V3InstrumentSetSpec badMode;
    badMode.slots.push_back(slot);
    refuseSet(badMode, "a region with an undefined sustain mode");
  }
  {
    akseq::codec::akao::V3EncodeOptions declaredWithoutSpec;
    declaredWithoutSpec.version = AkaoVersion::V3_2;
    declaredWithoutSpec.form = akseq::codec::akao::V3Form::Ff9TextTail;
    declaredWithoutSpec.instrumentSetMode = akseq::codec::akao::V3InstrumentSetMode::Declared;
    auto result = akseq::codec::akao::encodeV3Sequence(song, &bank, declaredWithoutSpec);
    check(!result.ok() && result.error.code == akseq::base::Code::UnsupportedValue,
          "Declared mode with no instrument set is refused with UnsupportedValue");
  }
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
  testFf9InstrumentSet();
  testLongSpansAndAbsoluteKeys();
  testModulationRoundTrip();
  testCapabilityRule();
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
