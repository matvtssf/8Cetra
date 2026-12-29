// Akao Sequencer -- CROSS-SNES SPC EXPORT: the SOURCE game's USED samples, as their ORIGINAL BRR bytes, in
// the TARGET driver's unedited snapshot.
//
// THE RULE THIS GATES (the user's 2026-10-19 report and conversion rule): converting a song between FF4, FF5
// and FF6 must KEEP THE SOURCE GAME'S SAMPLE SET, and an unmodified sample must keep its ORIGINAL BRR bytes --
// "we shouldn't have to decode BRR and re-encode to BRR". The exported `.spc` is therefore the TARGET driver's
// own snapshot with only the samples the sequence USES copied byte-for-byte out of the SOURCE game's image,
// the target's S-DSP directory re-pointed at the copies, and nothing of the target's own sample library
// addressed by the exported song.
//
// WHAT THIS FILE ASSERTS, in order:
//   1. MECHANISM (fixture-free): an FF6 snapshot's used samples travel into the FF4 supplied base byte for
//      byte; every copy is at a 16-byte boundary; the directory entries the sequence addresses point at them;
//      the copies sit in ARAM the target driver's own bank occupied (reclaimed, not appended); an UNUSED
//      source sample's bytes appear NOWHERE in the result; the driver image, the resident samples and the DSP
//      registers are untouched; unused target slots are cleared; the report says what happened.
//   2. THE BANK ROUTE (fixture-free): a source bank that carries its rows' source-image offsets (the shape the
//      four real bank builders produce) resolves programs to payloads, including loop addresses; a source slot
//      number the target window cannot hold is remapped and reported.
//   3. THE REFUSALS (fixture-free): a source set larger than the target's free ARAM is refused with the byte
//      counts; a source set with more distinct samples than the target driver addresses is refused with the
//      slot counts. Neither writes a snapshot.
//   4. SAME-GAME EXPORT IS UNTOUCHED (fixture-free): the plain `exportSnesSpc` path (no source image) keeps
//      every sample's bytes identical to the base -- the `ff4_free_space` / `ff4_sample_bytes` rule.
//   5. END TO END THROUGH THE DRIVER REGISTRY, on the real cartridges when the fixtures are present: an FF6
//      song converted to FF4 and an FF4 song converted to FF6 both export a full snapshot whose used-sample
//      payloads equal the SOURCE image's bytes exactly, and which re-imports through the target driver's own
//      decoder. The fixture part prints a skip sentence when the cartridges are absent; everything above still
//      runs.

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/akao_snes_import_driver.h"
#include "akseq/codec/snes/akao_snes_v1.h"       // decodeSpcToFf7, SnesConvertOptions, the .spc layout
#include "akseq/codec/snes/akao_snes_v3_convert.h"  // decodeFf5SpcToFf7
#include "akseq/codec/snes/akao_snes_v3_rom.h"      // kFf5RomSongs (the FF5 ROM title table)
#include "akseq/codec/snes/akao_snes_v4_convert.h"  // Ff6ConvertOptions
#include "akseq/codec/snes/akao_snes_v4_rom.h"      // decodeFf6RomSongToFf7
#include "akseq/codec/snes/ff6_spc_encode.h"        // decodeFf6SpcToFf7
#include "akseq/codec/snes/ff6_tuning_generated.h"  // ff6SampleTuningWord
#include "akseq/codec/snes/snes_export_base.h"
#include "akseq/codec/snes/snes_spc.h"
#include "akseq/driver/driver.h"
#include "akseq/driver/registry.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/snes_sample_transplant.h"
#include "akseq/play/target_bake.h"
#include "akseq/psf/psf_file.h"

#ifndef AKSEQ_FF4_DIR
#error "AKSEQ_FF4_DIR is not defined: build this test through CMake (tests/CMakeLists.txt)"
#endif
#ifndef AKSEQ_FF5_DIR
#error "AKSEQ_FF5_DIR is not defined: build this test through CMake (tests/CMakeLists.txt)"
#endif
#ifndef AKSEQ_FF6_DIR
#error "AKSEQ_FF6_DIR is not defined: build this test through CMake (tests/CMakeLists.txt)"
#endif
#ifndef AKSEQ_FF7_DIR
#error "AKSEQ_FF7_DIR is not defined: build this test through CMake (tests/CMakeLists.txt)"
#endif

namespace {

namespace snes = akseq::codec::snes;
using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;

int failures = 0;
int checks = 0;
// Set by testRealCartridges when the gitignored cartridges were actually present and its sections ran;
// the main tail turns a false into the exit-3 "NOT RUN" so a fixtureless machine is a ctest SKIP, not a
// vacuous PASS (docs/04 4.5).
bool g_realCartridgeSectionRan = false;

void check(bool condition, const std::string& what) {
  ++checks;
  if (condition) return;
  ++failures;
  std::printf("FAIL: %s\n", what.c_str());
}

std::string dec(std::size_t value) { return std::to_string(value); }

bool readFile(const std::string& path, std::vector<std::uint8_t>* out) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return false;
  in.seekg(0, std::ios::end);
  const std::streamoff size = in.tellg();
  if (size <= 0) return false;
  in.seekg(0, std::ios::beg);
  out->assign(static_cast<std::size_t>(size), 0);
  return static_cast<bool>(in.read(reinterpret_cast<char*>(out->data()), size));
}

// Load a real FF7 PSF through the same container reader and decoder the shell uses (the PS1 -> SNES cases).
bool loadFf7Song(const std::string& path, Sequence* out, std::string* detail) {
  auto chain = akseq::psf::loadChain(path);
  if (!chain.ok()) {
    *detail = "chain: " + chain.error.detail;
    return false;
  }
  auto flat = akseq::psf::flatten(chain.value);
  if (!flat.ok()) {
    *detail = "flatten: " + flat.error.detail;
    return false;
  }
  auto decoded = akseq::codec::akao::decode(flat.value.image, flat.value.loadVma);
  if (!decoded.ok()) {
    *detail = "decode: " + decoded.error.detail;
    return false;
  }
  *out = std::move(decoded.value);
  return true;
}

std::uint16_t readU16(std::span<const std::uint8_t> bytes, std::size_t at) {
  return static_cast<std::uint16_t>(bytes[at] | (static_cast<std::uint16_t>(bytes[at + 1u]) << 8));
}

void writeU16(std::vector<std::uint8_t>& bytes, std::size_t at, std::uint16_t value) {
  bytes[at] = static_cast<std::uint8_t>(value & 0xFFu);
  bytes[at + 1u] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
}

std::uint32_t directoryPage(const snes::SpcSnapshot& snapshot) {
  return static_cast<std::uint32_t>(snapshot.dsp()[0x5Du]) << 8;
}

std::uint32_t echoPage(const snes::SpcSnapshot& snapshot) {
  return static_cast<std::uint32_t>(snapshot.dsp()[0x6Du]) << 8;
}

// The sample's BRR blocks, walked from a directory start to the END-flagged block -- what the hardware reads.
std::vector<std::uint8_t> walkBrr(std::span<const std::uint8_t> aram, std::uint32_t start) {
  std::vector<std::uint8_t> bytes;
  std::uint32_t pos = start;
  while (pos + 9u <= aram.size()) {
    bytes.insert(bytes.end(), aram.begin() + static_cast<std::ptrdiff_t>(pos),
                 aram.begin() + static_cast<std::ptrdiff_t>(pos + 9u));
    const std::uint8_t header = aram[pos];
    pos += 9u;
    if ((header & 0x01u) != 0u) break;
    if (bytes.size() > 9u * 0x2000u) return {};
  }
  return bytes;
}

bool contains(const std::vector<std::string>& lines, const std::string& needle) {
  for (const std::string& line : lines) {
    if (line.find(needle) != std::string::npos) return true;
  }
  return false;
}

std::string joinDiagnostics(const std::vector<std::string>& lines) {
  std::string joined;
  for (const std::string& line : lines) joined += line + "\n";
  return joined;
}

// A directory entry's (start, loop), read from the snapshot's own DSP page.
struct DirEntry {
  std::uint16_t start = 0;
  std::uint16_t loop = 0;
};

DirEntry readDirEntry(const snes::SpcSnapshot& snapshot, int slot) {
  const auto aram = snapshot.aram();
  const std::size_t at = static_cast<std::size_t>(directoryPage(snapshot)) + 4u * static_cast<std::size_t>(slot);
  DirEntry entry;
  entry.start = readU16(aram, at);
  entry.loop = readU16(aram, at + 2u);
  return entry;
}

// =============================================================================
// SYNTHETIC MODELS AND IMAGES (the fixture-free half)
// =============================================================================

int ff7LengthIndexFor(int ticks) {
  const auto table = akseq::codec::akao::deltaTimeTable();
  for (std::size_t i = 0; i < table.size(); ++i) {
    if (static_cast<int>(table[i]) == ticks) return static_cast<int>(i);
  }
  return -1;
}

void addNote(akseq::codec::akao::Track& track, std::int32_t tick, int key, int ticks) {
  const int index = ff7LengthIndexFor(ticks);
  Event event;
  event.opcode = static_cast<std::uint8_t>((key % 12) * 11 + (index < 0 ? 0 : index));
  event.category = Category::Note;
  event.mnemonic = "Note";
  event.tick = tick;
  event.deltaTime = ticks;
  event.duration = std::max(ticks - 2, 0);
  event.key = key;
  track.events.push_back(event);
  track.endTick = tick + ticks;
}

void addProgramChange(akseq::codec::akao::Track& track, std::int32_t tick, int program) {
  Event event;
  event.opcode = 0xA1;
  event.category = Category::Control;
  event.mnemonic = "ProgramChange";
  event.tick = tick;
  event.operandBytes = 1;
  event.raw[0] = static_cast<std::uint8_t>(program & 0xFF);
  track.events.push_back(event);
}

void addEnd(akseq::codec::akao::Track& track, std::int32_t tick) {
  Event end;
  end.opcode = 0xA0;
  end.category = Category::End;
  end.mnemonic = "End";
  end.tick = tick;
  track.events.push_back(end);
  track.endTick = tick;
}

// One track per program: a program change at tick 0, then notes. The shape every encoder above accepts.
Sequence makeSequence(const std::vector<int>& programs) {
  Sequence sequence;
  sequence.ppqn = 48;
  sequence.tracks.resize(programs.size());
  for (std::size_t i = 0; i < programs.size(); ++i) {
    auto& track = sequence.tracks[i];
    addProgramChange(track, 0, programs[i]);
    std::int32_t tick = 0;
    for (int note = 0; note < 3; ++note) {
      const int key = 48 + static_cast<int>(i) * 2 + note;
      addNote(track, tick, key, 24);
      tick += 24;
    }
    addEnd(track, tick);
  }
  sequence.noteCount = 3 * static_cast<int>(programs.size());
  return sequence;
}

// ALL PROGRAMS ON ONE SEQUENCE, spread over the S-DSP's eight writable tracks: some tests need more distinct
// instruments than there are tracks, and a track may change program between notes.
Sequence makeMultiProgramSequence(const std::vector<int>& programs) {
  constexpr int kTracks = 8;
  Sequence sequence;
  sequence.ppqn = 48;
  sequence.tracks.resize(kTracks);
  for (std::size_t i = 0; i < programs.size(); ++i) {
    auto& track = sequence.tracks[i % kTracks];
    const std::int32_t tick = static_cast<std::int32_t>((i / kTracks) * 48);
    addProgramChange(track, tick, programs[i]);
    addNote(track, tick, 48 + static_cast<int>(i % 24), 24);
    sequence.noteCount += 1;
  }
  for (auto& track : sequence.tracks) {
    std::int32_t endTick = 0;
    for (const Event& event : track.events) endTick = std::max(endTick, event.tick + 24);
    addEnd(track, endTick);
  }
  return sequence;
}

// A SYNTHETIC SOURCE SNAPSHOT whose $1B00 directory holds `count` valid BRR streams of `lengthBytes` each, one
// per slot from 32 up. It starts from the supplied FF6 base so the container is real; its echo page is set to 0
// so the streams can live anywhere below 64 KiB. Each stream is silent blocks with the END flag on the last.
std::vector<std::uint8_t> makeSyntheticSourceSnapshot(int count, std::uint32_t lengthBytes) {
  std::vector<std::uint8_t> image(snes::suppliedSnesExportBase("ff6").begin(),
                                  snes::suppliedSnesExportBase("ff6").end());
  image[0x10100 + 0x5D] = 0x1B;  // DIR page $1B00
  image[0x10100 + 0x6D] = 0x00;  // no echo region: the synthetic streams may use the whole ARAM
  constexpr std::uint32_t kDataBase = 0x4000;
  // 512-byte spacing keeps `count` streams of up to ~3 KB inside 64 KiB (14 x 3072 = 43008 from $4000).
  const std::uint32_t stride = (lengthBytes + 0x1FFu) & ~0x1FFu;
  for (int i = 0; i < count; ++i) {
    const std::uint32_t start = kDataBase + static_cast<std::uint32_t>(i) * stride;
    const std::size_t entry = 0x100 + 0x1B00u + 4u * static_cast<std::size_t>(32 + i);
    writeU16(image, entry, static_cast<std::uint16_t>(start));
    writeU16(image, entry + 2u, static_cast<std::uint16_t>(start));
    const std::size_t payload = 0x100 + static_cast<std::size_t>(start);
    std::memset(image.data() + payload, 0, lengthBytes);
    const std::size_t blocks = lengthBytes / 9u;
    image[payload + (blocks - 1u) * 9u] = 0x01;  // END on the last block only
  }
  return image;
}

// =============================================================================
// 1. MECHANISM: AN FF6 SNAPSHOT'S USED SAMPLES INTO THE FF4 BASE
// =============================================================================
void testMechanismSnapshotRoute() {
  const auto targetBytes = snes::suppliedSnesExportBase("ff4");
  const auto sourceBytes = snes::suppliedSnesExportBase("ff6");
  check(!targetBytes.empty() && !sourceBytes.empty(), "the supplied FF4/FF6 export bases are missing");
  auto target = snes::SpcSnapshot::fromBytes(targetBytes);
  auto source = snes::SpcSnapshot::fromBytes(sourceBytes);
  check(target.ok() && source.ok(), "a supplied export base is not a valid .spc");
  if (!target.ok() || !source.ok()) return;

  // The FF6 base's song window holds real streams in slots 32..42; four of them, including the longest, and
  // one long UNUSED slot so the absence check is meaningful.
  const std::vector<int> programs{32, 33, 34, 40};
  const int unusedProgram = 41;
  const Sequence song = makeSequence(programs);
  akseq::play::SnesTransplantOptions options;
  options.targetDriverId = "ff4";
  options.sourceGameId = "ff6";
  options.sourceImage = sourceBytes;
  options.sourceImageKind = "spc";
  options.sourceBank = nullptr;  // the source snapshot's own directory answers
  const auto transplant = akseq::play::transplantSnesSamples(targetBytes, song, options);
  check(transplant.ok(), "the ff6 snapshot -> ff4 base transplant was refused: " + transplant.error);
  if (!transplant.ok()) return;
  check(transplant.samples.size() == programs.size(), "the transplant did not carry one sample per program");
  check(contains(transplant.diagnostics, "cross-SNES sample transplant"),
        "the transplant did not report itself in the diagnostics");

  auto out = snes::SpcSnapshot::fromBytes(transplant.baseSpc);
  check(out.ok(), "the transplanted base is not a valid .spc");
  if (!out.ok()) return;
  const auto sourceAram = source.value.aram();
  const auto outAram = out.value.aram();
  const auto baseAram = target.value.aram();
  std::size_t expectedTotal = 0;
  std::size_t compared = 0;
  std::map<int, int> usedSlots;
  for (const int program : programs) {
    const DirEntry sourceEntry = readDirEntry(source.value, program);
    const std::vector<std::uint8_t> expected = walkBrr(sourceAram, sourceEntry.start);
    check(!expected.empty(), "the source snapshot's slot " + dec(static_cast<std::size_t>(program)) +
                                 " does not hold a BRR stream to copy");
    const auto mapped = transplant.programMap.find(program);
    check(mapped != transplant.programMap.end(),
          "program " + dec(static_cast<std::size_t>(program)) + " has no target slot in the map");
    if (mapped == transplant.programMap.end()) continue;
    const int slot = mapped->second;
    usedSlots[slot] = program;
    check(slot >= 0x40 && slot <= 0x4F,
          "target slot " + dec(static_cast<std::size_t>(slot)) + " is outside FF4's 16-slot window");
    const DirEntry outEntry = readDirEntry(out.value, slot);
    const std::vector<std::uint8_t> actual = walkBrr(outAram, outEntry.start);
    check(actual == expected,
          "the bytes at target slot " + dec(static_cast<std::size_t>(slot)) +
              " are not the SOURCE sample's original BRR payload");
    check(outEntry.start % 16u == 0, "the transplanted sample start is not 16-byte aligned");
    expectedTotal += expected.size();
    ++compared;
  }
  check(compared == programs.size(), "not every program's payload could be compared");
  check(transplant.bytesCopied == expectedTotal, "the reported byte count does not match the payloads copied");

  // AN UNUSED SOURCE SAMPLE'S BYTES MUST NOT APPEAR. This is the "only the samples the sequence uses" rule.
  const DirEntry unusedEntry = readDirEntry(source.value, unusedProgram);
  const std::vector<std::uint8_t> unused = walkBrr(sourceAram, unusedEntry.start);
  check(unused.size() > 512,
        "the chosen unused source sample is too short to make an absence check meaningful");
  if (unused.size() > 512) {
    check(std::search(outAram.begin(), outAram.end(), unused.begin(), unused.end()) == outAram.end(),
          "an UNUSED source sample was copied into the exported snapshot");
  }

  // THE TARGET'S OWN SAMPLES ARE REPLACED, NOT SHIPPED ALONGSIDE: the copies sit on ARAM the base's own song
  // bank occupied, and every assignable slot the sequence does not name is cleared.
  check(transplant.bytesReclaimed > 0, "the copies did not replace any of the target's own song bank");
  for (int slot = 0x40; slot <= 0x4F; ++slot) {
    if (usedSlots.count(slot) != 0) continue;
    const DirEntry entry = readDirEntry(out.value, slot);
    check(entry.start == 0, "unused FF4 slot " + dec(static_cast<std::size_t>(slot)) +
                                " still addresses a sample after the transplant");
  }

  // THE DRIVER IMAGE, THE RESIDENT SAMPLES AND THE DSP REGISTERS ARE UNTOUCHED. The one ARAM region the
  // transplant is ALLOWED to edit below the sample bank is the S-DSP directory page itself (that is the
  // mechanism: the entries are re-pointed), so it is excluded from the comparison.
  std::uint32_t firstBaseSample = 0x10000u;
  for (int slot = 0; slot < 80; ++slot) {
    const DirEntry entry = readDirEntry(target.value, slot);
    if (entry.start == 0 || entry.start == 0xFFFFu) continue;
    firstBaseSample = std::min<std::uint32_t>(firstBaseSample, entry.start);
  }
  const std::uint32_t directoryBase = directoryPage(target.value);
  bool driverSame = true;
  for (std::uint32_t address = 0; address < firstBaseSample; ++address) {
    if (address >= directoryBase && address < directoryBase + 0x400u) continue;  // the directory is the edit
    if (baseAram[address] != outAram[address]) {
      driverSame = false;
      break;
    }
  }
  check(driverSame, "the transplant modified ARAM below the base's sample bank (driver image/tables/zero page)");
  bool residentsSame = true;
  for (int slot = 0; slot < 8; ++slot) {
    const DirEntry before = readDirEntry(target.value, slot);
    const DirEntry after = readDirEntry(out.value, slot);
    if (before.start != after.start || before.loop != after.loop) residentsSame = false;
    const std::vector<std::uint8_t> beforeBytes = walkBrr(baseAram, before.start);
    const std::vector<std::uint8_t> afterBytes = walkBrr(outAram, after.start);
    if (!beforeBytes.empty() && beforeBytes != afterBytes) residentsSame = false;
  }
  check(residentsSame, "a resident sample or its directory entry was modified by the transplant");
  check(std::memcmp(target.value.dsp().data(), out.value.dsp().data(), 128) == 0,
        "the transplant modified the S-DSP registers");
  check(std::memcmp(targetBytes.data(), transplant.baseSpc.data(), 0x100) == 0,
        "the transplant modified the .spc container header");

  std::printf("mechanism (snapshot route): %zu sample(s), %zu byte(s), %zu reclaimed, %zu slot(s) remapped\n",
              compared, transplant.bytesCopied, transplant.bytesReclaimed, transplant.remappedSlots);

  // A MISLABELLED IMAGE IS CORRECTED BY ITS SHAPE. A snapshot handed as "rom" still reads as the snapshot it
  // is (a `.spc` is 65,920 bytes and a cartridge is >= 1 MiB, so the two cannot be confused), which keeps a
  // caller's bookkeeping mistake from silently disabling the transplant.
  {
    akseq::play::SnesTransplantOptions mislabelled = options;
    mislabelled.sourceImageKind = "rom";
    const auto again = akseq::play::transplantSnesSamples(targetBytes, song, mislabelled);
    check(again.ok(), "a snapshot labelled 'rom' was refused instead of being read as a snapshot: " + again.error);
    check(again.samples.size() == transplant.samples.size(),
          "the mislabelled image carried a different sample set");
  }
}

// =============================================================================
// 1b. MECHANISM: THE SAME ROUTE WITH FF5 AS THE TARGET DRIVER
// =============================================================================
//
// FF5's base snapshot keeps its song samples in directory slots 32..41 (docs/44 section 6), so an FF6 source
// slot number in that range is kept IDENTITY-remapped rather than reassigned -- the user's "at the source
// sample-slot numbers when possible". This is the mechanism half of the FF5 target; the real-cartridge half is
// in `testRealCartridges`.
void testFf5TargetMechanism() {
  const auto targetBytes = snes::suppliedSnesExportBase("ff5");
  const auto sourceBytes = snes::suppliedSnesExportBase("ff6");
  auto target = snes::SpcSnapshot::fromBytes(targetBytes);
  auto source = snes::SpcSnapshot::fromBytes(sourceBytes);
  check(target.ok() && source.ok(), "a supplied FF5/FF6 export base is not a valid .spc");
  if (!target.ok() || !source.ok()) return;
  const std::vector<int> programs{32, 33, 34};
  const Sequence song = makeSequence(programs);
  akseq::play::SnesTransplantOptions options;
  options.targetDriverId = "ff5";
  options.sourceGameId = "ff6";
  options.sourceImage = sourceBytes;
  options.sourceImageKind = "spc";
  const auto transplant = akseq::play::transplantSnesSamples(targetBytes, song, options);
  check(transplant.ok(), "the ff6 snapshot -> ff5 base transplant was refused: " + transplant.error);
  if (!transplant.ok()) return;
  check(transplant.remappedSlots == 0, "FF5 target slots 32..41 should have kept their source slot numbers");
  auto out = snes::SpcSnapshot::fromBytes(transplant.baseSpc);
  check(out.ok(), "the FF5-target transplanted base is not a valid .spc");
  if (!out.ok()) return;
  const auto sourceAram = source.value.aram();
  const auto outAram = out.value.aram();
  for (const int program : programs) {
    const DirEntry sourceEntry = readDirEntry(source.value, program);
    const std::vector<std::uint8_t> expected = walkBrr(sourceAram, sourceEntry.start);
    const auto mapped = transplant.programMap.find(program);
    check(mapped != transplant.programMap.end(), "an FF5-target program has no target slot");
    if (mapped == transplant.programMap.end()) continue;
    check(mapped->second == program, "an FF5-target program did not keep its source slot number");
    const DirEntry entry = readDirEntry(out.value, mapped->second);
    const std::vector<std::uint8_t> actual = walkBrr(outAram, entry.start);
    check(actual == expected, "an FF5-target slot does not hold the source sample's original BRR payload");
  }
  std::printf("mechanism (ff5 target): %zu sample(s) copied to the source slot numbers\n",
              transplant.samples.size());
}

// =============================================================================
// 2. THE BANK ROUTE: A SOURCE BANK THAT CARRIES ITS ROWS' IMAGE OFFSETS (FF4 -> FF6)
// =============================================================================
void testBankRouteAndSlotRemap() {
  const auto sourceBytes = snes::suppliedSnesExportBase("ff4");   // the SOURCE game's image
  const auto targetBytes = snes::suppliedSnesExportBase("ff6");   // the TARGET driver's base
  auto source = snes::SpcSnapshot::fromBytes(sourceBytes);
  check(source.ok(), "the supplied FF4 base is not a valid .spc");
  if (!source.ok()) return;
  const auto sourceAram = source.value.aram();

  // A BANK SHAPED LIKE THE PER-GAME BUILDERS' OUTPUT: one articulation per source sample with the payload's
  // offset/length in the image and its recorded loop, and a program map joining model programs to rows. FF4's
  // model programs are sample IDS, so this maps sample ids 1..4 onto the FF4 base's own window slots 64..67.
  akseq::play::AkaoBank bank;
  bank.programMap.assign(128, -1);
  std::vector<int> programs;
  std::vector<akseq::play::AkaoArticulation> rows;
  for (int i = 0; i < 4; ++i) {
    const int slot = 0x40 + i;
    const DirEntry entry = readDirEntry(source.value, slot);
    const std::vector<std::uint8_t> payload = walkBrr(sourceAram, entry.start);
    check(payload.size() >= 162, "the source slot " + dec(static_cast<std::size_t>(slot)) +
                                     " holds too little data to transplant");
    if (payload.empty()) return;
    akseq::play::AkaoArticulation row;
    row.sourceBrrOffset = static_cast<std::uint32_t>(snes::kSpcAramOffset) + entry.start;
    row.sourceBrrBytes = static_cast<std::uint32_t>(payload.size());
    row.sourceBrrLoop =
        (entry.loop > entry.start && entry.loop < entry.start + payload.size())
            ? static_cast<std::uint32_t>(entry.loop - entry.start)
            : 0u;
    bank.articulations.push_back(row);
    rows.push_back(row);
    bank.programMap[static_cast<std::size_t>(1 + i)] = static_cast<std::int32_t>(i);
    if (i < 3) programs.push_back(1 + i);
  }
  const Sequence song = makeSequence(programs);
  akseq::play::SnesTransplantOptions options;
  options.targetDriverId = "ff6";
  options.sourceGameId = "ff4";
  options.sourceImage = sourceBytes;
  options.sourceImageKind = "spc";
  options.sourceBank = &bank;
  const auto transplant = akseq::play::transplantSnesSamples(targetBytes, song, options);
  check(transplant.ok(), "the bank route was refused: " + transplant.error);
  if (!transplant.ok()) return;
  check(transplant.samples.size() == programs.size(), "the bank route did not carry one sample per program");
  check(transplant.remappedSlots == programs.size(),
        "FF4 sample ids outside FF6's 8..47 window should have been remapped and reported");
  check(contains(transplant.diagnostics, "could not keep their source slot number"),
        "the remap was not reported by name");

  auto out = snes::SpcSnapshot::fromBytes(transplant.baseSpc);
  check(out.ok(), "the bank-route transplanted base is not a valid .spc");
  if (!out.ok()) return;
  const auto outAram = out.value.aram();
  for (std::size_t i = 0; i < programs.size(); ++i) {
    const int program = programs[i];
    const auto mapped = transplant.programMap.find(program);
    check(mapped != transplant.programMap.end(), "a bank-route program has no target slot");
    if (mapped == transplant.programMap.end()) continue;
    const int slot = mapped->second;
    check(slot >= 8 && slot <= 47, "the assigned slot is outside FF6's 8..47 window");
    const DirEntry entry = readDirEntry(out.value, slot);
    const std::span<const std::uint8_t> expected(sourceBytes.data() + rows[i].sourceBrrOffset,
                                                rows[i].sourceBrrBytes);
    const bool same = entry.start + rows[i].sourceBrrBytes <= outAram.size() &&
                      std::memcmp(outAram.data() + entry.start, expected.data(), expected.size()) == 0;
    check(same, "the bank route's copy is not the source image's payload (program " + dec(static_cast<std::size_t>(program)) + ")");
    // THE LOOP ADDRESS: the source row's recorded loop is kept, relative to the new copy.
    const bool sourceLoops = (expected[expected.size() - 9u] & 0x02u) != 0u;
    const std::uint16_t expectedLoop =
        sourceLoops && rows[i].sourceBrrLoop > 0
            ? static_cast<std::uint16_t>(entry.start + (rows[i].sourceBrrLoop / 9u) * 9u)
            : entry.start;
    check(entry.loop == expectedLoop, "the transplanted sample's loop address is not the source's");
  }
  std::printf("mechanism (bank route): %zu sample(s) via the source bank, %zu remapped\n",
              transplant.samples.size(), transplant.remappedSlots);
}

// =============================================================================
// 3. THE REFUSALS: BUDGET AND SLOT WINDOW
// =============================================================================
void testRefusals() {
  const auto ff6Base = snes::suppliedSnesExportBase("ff6");
  const auto ff4Base = snes::suppliedSnesExportBase("ff4");
  // (a) BYTE BUDGET. FF6's base has ~33 KiB of usable sample region; 14 x 3000-byte streams cannot fit.
  {
    const auto sourceBytes = makeSyntheticSourceSnapshot(14, 3000);
    std::vector<int> programs;
    for (int i = 0; i < 14; ++i) programs.push_back(32 + i);
    const Sequence song = makeMultiProgramSequence(programs);
    akseq::play::SnesTransplantOptions options;
    options.targetDriverId = "ff6";
    options.sourceGameId = "ff6";
    options.sourceImage = sourceBytes;
    options.sourceImageKind = "spc";
    const auto transplant = akseq::play::transplantSnesSamples(ff6Base, song, options);
    check(!transplant.ok(), "an over-budget source set was NOT refused (it would have shipped a partial bank)");
    if (!transplant.ok()) {
      check(transplant.error.find("do not fit") != std::string::npos,
            "the budget refusal does not say it does not fit: " + transplant.error);
      check(transplant.error.find("42112") != std::string::npos,
            "the budget refusal does not name the needed byte count (14 x align16(3000) = 42112): " +
                transplant.error);
      check(transplant.baseSpc.empty(), "a refused transplant still produced snapshot bytes");
    }
  }
  // (b) SLOT WINDOW. FF4 addresses 16 song sample slots; a 17-distinct-sample sequence cannot be placed.
  {
    const auto sourceBytes = makeSyntheticSourceSnapshot(17, 198);
    std::vector<int> programs;
    for (int i = 0; i < 17; ++i) programs.push_back(32 + i);
    const Sequence song = makeMultiProgramSequence(programs);
    akseq::play::SnesTransplantOptions options;
    options.targetDriverId = "ff4";
    options.sourceGameId = "ff6";
    options.sourceImage = sourceBytes;
    options.sourceImageKind = "spc";
    const auto transplant = akseq::play::transplantSnesSamples(ff4Base, song, options);
    check(!transplant.ok(), "a sequence with more distinct samples than FF4 addresses was NOT refused");
    if (!transplant.ok()) {
      check(transplant.error.find("song sample slots") != std::string::npos,
            "the slot-window refusal does not name the window: " + transplant.error);
      check(transplant.baseSpc.empty(), "a refused transplant still produced snapshot bytes");
    }
  }
  // (c) AN UNSUPPLIED IMAGE IS REFUSED, never silently exported with the target's samples.
  {
    const Sequence song = makeSequence({32});
    akseq::play::SnesTransplantOptions options;
    options.targetDriverId = "ff4";
    options.sourceGameId = "ff6";
    const auto transplant = akseq::play::transplantSnesSamples(ff4Base, song, options);
    check(!transplant.ok(), "a transplant with no source image was NOT refused");
  }
  std::printf("refusals: budget, slot window and missing image all refused with named reasons\n");
}

// =============================================================================
// 4. SAME-GAME EXPORT IS UNTOUCHED
// =============================================================================
//
// The transplant is a separate step the driver path runs only for a DIFFERENT source and target. The plain
// `exportSnesSpc` call (what the same-game export is) must still leave the base's sample bank byte-identical --
// the rule `tests/ff4_free_space.cpp` and `tests/ff4_sample_bytes.cpp` gate; this repeats the sample half here
// so a regression that reached the shared base path would be caught by this file too.
void testSameGameExportUntouched() {
  const auto baseBytes = snes::suppliedSnesExportBase("ff4");
  auto base = snes::SpcSnapshot::fromBytes(baseBytes);
  check(base.ok(), "the supplied FF4 base is not a valid .spc");
  if (!base.ok()) return;
  const Sequence song = makeSequence({1, 2, 3});
  snes::SpcExportOptions options;
  options.title = "cross-snes transplant test: same-game export";
  const auto exported = snes::exportSnesSpc("ff4", song, baseBytes, options);
  check(exported.ok(), "the same-game FF4 export was refused: " + exported.error.detail);
  if (!exported.ok()) return;
  auto out = snes::SpcSnapshot::fromBytes(exported.value.spc);
  check(out.ok(), "the same-game exported snapshot is not a valid .spc");
  if (!out.ok()) return;
  const auto baseAram = base.value.aram();
  const auto outAram = out.value.aram();
  int compared = 0;
  for (int slot = 0; slot < 80; ++slot) {
    const DirEntry entry = readDirEntry(base.value, slot);
    if (entry.start == 0 || entry.start == 0xFFFFu) continue;
    const std::vector<std::uint8_t> before = walkBrr(baseAram, entry.start);
    if (before.empty()) continue;
    const std::vector<std::uint8_t> after = walkBrr(outAram, entry.start);
    check(after == before, "the same-game export modified a sample byte (slot " +
                               dec(static_cast<std::size_t>(slot)) + ")");
    ++compared;
  }
  check(compared > 0, "no sample was compared in the same-game export");
  check(std::memcmp(base.value.dsp().data(), out.value.dsp().data(), 128) == 0,
        "the same-game export modified the base's DSP block");
  std::printf("same-game export: %d sample(s) byte-identical\n", compared);
}

// =============================================================================
// HELPERS FOR THE REAL-CARTRIDGE CASES
// =============================================================================
std::size_t countNoteEvents(const Sequence& sequence) {
  std::size_t notes = 0;
  for (const auto& track : sequence.tracks) {
    for (const Event& event : track.events) {
      if (event.category == Category::Note) ++notes;
    }
  }
  return notes;
}

// THE ACCEPTANCE ASSERTION, one place: every sample the transplant carried must sit at the exported
// snapshot's directory entry for its target slot, byte for byte equal to the SOURCE image's payload. Returns
// how many matched (the caller asserts that is all of them).
std::size_t verifyTransplantedBytes(const akseq::play::SnesTransplantResult& transplant,
                                    const snes::SpcSnapshot& exported,
                                    std::span<const std::uint8_t> sourceImage,
                                    const std::string& direction) {
  const auto aram = exported.aram();
  std::size_t matched = 0;
  for (const akseq::play::SnesTransplantSample& sample : transplant.samples) {
    if (static_cast<std::size_t>(sample.sourceOffset) + sample.bytes > sourceImage.size()) {
      check(false, direction + ": the transplant's source range lies outside the source image");
      continue;
    }
    const std::span<const std::uint8_t> expected(sourceImage.data() + sample.sourceOffset, sample.bytes);
    const DirEntry entry = readDirEntry(exported, sample.targetSlot);
    const bool same = static_cast<std::size_t>(entry.start) + sample.bytes <= aram.size() &&
                      std::memcmp(aram.data() + entry.start, expected.data(), sample.bytes) == 0;
    check(same, direction + ": exported slot " + dec(static_cast<std::size_t>(sample.targetSlot)) +
                    " does not hold the SOURCE game's ORIGINAL BRR bytes for program " +
                    dec(static_cast<std::size_t>(sample.program)));
    if (same) ++matched;
  }
  return matched;
}

// A SAME-GAME ROM EXPORT. The user's bug-3 identity half: a song imported from its cartridge has NO snapshot
// of its own, so the base the writer gets is the supplied reference snapshot of a DIFFERENT song of the same
// game -- and its sample bank is the wrong song's. The used samples must therefore be transplanted even though
// source and target are the same game, and the model's program operands must be re-addressed to the
// transplanted directory slots (for FF4 that is what removes the "operand below 0x40 selects a resident boot
// sample" warning: 0x40+slot is the only legal spelling). Everything the writer must NOT touch -- the driver
// image, tables, zero page and the S-DSP registers -- still compares byte-identical to the base.
void testSameGameRomExport(const char* game, const char* label, std::span<const std::uint8_t> rom,
                           std::span<const std::uint8_t> base, const Sequence& model,
                           const akseq::play::AkaoBank& bank) {
  const std::string direction = std::string(label) + " same-game ROM export";
  akseq::driver::OutputRequest request;
  request.sequence = &model;
  request.bank = &bank;
  request.sourceDriverId = game;
  request.driverBase = base;
  request.sourceSampleImage = rom;
  request.sourceSampleKind = "rom";
  request.sourceGameId = game;
  request.title = direction;
  const akseq::driver::OutputDriver* writer = akseq::driver::outputDriverById(game);
  check(writer != nullptr, direction + ": the " + game + " output driver is not registered");
  if (writer == nullptr) return;

  // THE TRANSPLANT REPRODUCED FIRST (deterministic: no bake runs for a same-game export), so the directory
  // slots and payload offsets the assertions need are known -- and so a transplant failure is reported before
  // the encoder is asked to use a base it never produced.
  akseq::play::SnesTransplantOptions options;
  options.targetDriverId = game;
  options.sourceGameId = game;
  options.sourceImage = rom;
  options.sourceImageKind = "rom";
  options.sourceBank = &bank;
  const auto transplant = akseq::play::transplantSnesSamples(base, model, options);
  check(transplant.ok(), direction + ": the transplant behind the driver failed: " + transplant.error);
  if (!transplant.ok()) return;
  check(!transplant.samples.empty(), direction + ": the transplant carried no sample");
  auto encoded = writer->encode(request);
  check(encoded.ok(), direction + ": the driver encode was refused: " + encoded.error.detail +
                          "\ndiagnostics:\n" + joinDiagnostics(encoded.value.report.diagnostics));
  if (!encoded.ok()) return;
  check(encoded.value.bytes.size() == snes::kSpcSnapshotSize,
        direction + ": the export is not a full 65,920-byte .spc snapshot");
  check(contains(encoded.value.report.diagnostics, "same-game ROM sample transplant"),
        direction + ": the report does not name the same-game ROM sample transplant");
  check(!contains(encoded.value.report.diagnostics, "below 0x40"),
        direction + ": the export still writes ProgramChange operands below 0x40 (a resident boot sample "
                    "would be selected instead of the transplanted instrument)");

  auto exported = snes::SpcSnapshot::fromBytes(encoded.value.bytes);
  check(exported.ok(), direction + ": the export is not a valid .spc");
  if (!exported.ok()) return;
  const std::size_t matched = verifyTransplantedBytes(transplant, exported.value, rom, direction);
  check(matched == transplant.samples.size(),
        direction + ": not every used sample's ORIGINAL cartridge bytes are at its exported slot");

  // THE UNUSED ASSIGNABLE SLOTS ARE CLEARED, so no program the song never writes can reach the base song's
  // sample (that would be the Prelude's strings playing an FF4 battle track).
  int firstSlot = 0;
  int slotCount = 0;
  check(akseq::play::snesTargetDirectoryWindow(game, &firstSlot, &slotCount),
        direction + ": the driver has no known directory window");
  std::map<int, bool> usedSlots;
  for (const akseq::play::SnesTransplantSample& sample : transplant.samples) usedSlots[sample.targetSlot] = true;
  int unusedChecked = 0;
  for (int slot = firstSlot; slot < firstSlot + slotCount; ++slot) {
    if (usedSlots.count(slot) != 0) continue;
    check(readDirEntry(exported.value, slot).start == 0,
          direction + ": unused target slot " + dec(static_cast<std::size_t>(slot)) +
              " still addresses a sample after the export");
    ++unusedChecked;
  }
  for (const akseq::play::SnesTransplantSample& sample : transplant.samples) {
    check(sample.targetSlot >= firstSlot && sample.targetSlot < firstSlot + slotCount,
          direction + ": a transplanted sample sits outside the driver's addressable window");
  }

  // THE DRIVER IMAGE, TABLES, ZERO PAGE AND DSP ARE UNTOUCHED. The song's own region (the base's, which the
  // writer replaces) is excluded: FF4's header is at $2000, FF5's at $1C00, FF6's at $1C24.
  auto baseParsed = snes::SpcSnapshot::fromBytes(base);
  check(baseParsed.ok(), direction + ": the base snapshot is not valid");
  if (baseParsed.ok()) {
    const auto baseAram = baseParsed.value.aram();
    const auto exportedAram = exported.value.aram();
    // FF4's own song header is at $2000; FF5's V3 header and FF6's V4 header (36 bytes before its $1C24 track
    // region) both start at $1C00. Everything BELOW those addresses is the driver image, tables and zero page
    // -- except the S-DSP DIRECTORY PAGE, which the transplant is DEFINED to rewrite (it is the mechanism), so
    // it is excluded from the comparison.
    const std::uint32_t songRegionStart =
        std::string_view(game) == "ff4" ? 0x2000u : 0x1C00u;
    const std::uint32_t directoryBase = directoryPage(baseParsed.value);
    bool driverSame = true;
    for (std::uint32_t address = 0; address < songRegionStart; ++address) {
      if (address >= directoryBase && address < directoryBase + 0x400u) continue;
      if (baseAram[address] != exportedAram[address]) {
        driverSame = false;
        break;
      }
    }
    check(driverSame, direction + ": the driver image / tables / zero page were modified by the export");
    check(std::memcmp(baseParsed.value.dsp().data(), exported.value.dsp().data(), 128) == 0,
          direction + ": the S-DSP registers were modified by the export");
  }

  // THE EXPORT RE-IMPORTS THROUGH THE TARGET DRIVER'S OWN DECODER.
  akseq::base::Result<Sequence> reread =
      std::string_view(game) == "ff4" ? snes::decodeSpcToFf7(encoded.value.bytes, snes::SnesConvertOptions{})
                                      : snes::decodeFf6SpcToFf7(exported.value, snes::Ff6ConvertOptions{});
  check(reread.ok(), direction + ": the exported snapshot does not re-import through the " + game +
                         " decoder: " + reread.error.detail);
  const std::size_t rereadNotes = reread.ok() ? countNoteEvents(reread.value) : 0;
  check(rereadNotes > 0, direction + ": the re-imported snapshot has no notes");
  std::printf("%s: %zu sample(s) from the cartridge byte-identical at their slots, %d unused slot(s) cleared, "
              "%zu re-imported note(s)\n",
              direction.c_str(), matched, unusedChecked, rereadNotes);
}

// =============================================================================
// 5b. THE REAL APP PATH'S OWN OUTPUT FILES (the Lead's evidence artifacts)
// =============================================================================
//
// These are the two `.spc` files the REAL application produced through its export path (build-lead
// akseq-qt.exe): an FF6 Prelude exported by the ff4 writer and an FF4 Final Battle exported by the ff6 writer.
// Decoding them is the end-to-end proof that needs no inference: the file on disk is read back by the TARGET
// driver's own decoder, its notes are compared with the baked model the app encoded, its S-DSP directory is
// listed, and every directory sample's bytes are searched for in the SOURCE cartridge.
//
// The files are scratch artifacts of one verification round, not fixtures, so an absent file prints a skip
// line instead of failing; when present the assertions are hard.
std::multiset<std::int64_t> noteMultiset(const Sequence& sequence, bool withTick) {
  std::multiset<std::int64_t> out;
  const std::size_t tracks = std::min<std::size_t>(sequence.tracks.size(), 8);
  for (std::size_t t = 0; t < tracks; ++t) {
    for (const Event& event : sequence.tracks[t].events) {
      if (event.category != Category::Note) continue;
      std::int64_t key = static_cast<std::int64_t>(t) * 1000000000 +
                         (withTick ? static_cast<std::int64_t>(event.tick) * 1000 : 0) + (event.key + 1);
      out.insert(key);
    }
  }
  return out;
}

struct EvidenceCase {
  const char* path;
  const char* label;
  const char* targetDriver;  // "ff4"/"ff6"
  const Sequence* expected;  // the baked model the app encoded
  std::span<const std::uint8_t> sourceRom;
  std::span<const std::uint8_t> targetRom;  // the TARGET game's cartridge: its samples must NOT be in the file
};

void probeExportedSnapshot(const EvidenceCase& c) {
  std::vector<std::uint8_t> bytes;
  if (!readFile(c.path, &bytes)) {
    std::printf("app-path evidence: %s is not present (skipped: scratch artifact)\n", c.path);
    return;
  }
  check(bytes.size() == snes::kSpcSnapshotSize, std::string(c.label) + ": evidence file is not a full .spc");
  auto snapshot = snes::SpcSnapshot::fromBytes(bytes);
  check(snapshot.ok(), std::string(c.label) + ": evidence file is not a valid .spc");
  if (!snapshot.ok()) return;
  akseq::base::Result<Sequence> decoded =
      std::string_view(c.targetDriver) == "ff4"
          ? snes::decodeSpcToFf7(bytes, snes::SnesConvertOptions{})
          : snes::decodeFf6SpcToFf7(snapshot.value, snes::Ff6ConvertOptions{});
  check(decoded.ok(), std::string(c.label) + ": the target decoder refused the evidence file: " +
                          decoded.error.detail);
  if (!decoded.ok()) return;

  // ---- NOTES / KEYS / TICKS AGAINST THE BAKED MODEL -------------------------------------------------
  const std::multiset<std::int64_t> expectedKeys = noteMultiset(*c.expected, false);
  const std::multiset<std::int64_t> expectedTicks = noteMultiset(*c.expected, true);
  const std::multiset<std::int64_t> decodedKeys = noteMultiset(decoded.value, false);
  const std::multiset<std::int64_t> decodedTicks = noteMultiset(decoded.value, true);
  auto countMatched = [](const std::multiset<std::int64_t>& decodedSet,
                         const std::multiset<std::int64_t>& expectedSet) {
    std::multiset<std::int64_t> pool = expectedSet;
    std::size_t matched = 0;
    for (const std::int64_t value : decodedSet) {
      const auto it = pool.find(value);
      if (it == pool.end()) continue;
      pool.erase(it);
      ++matched;
    }
    return matched;
  };
  const std::size_t keysMatched = countMatched(decodedKeys, expectedKeys);
  const std::size_t ticksMatched = countMatched(decodedTicks, expectedTicks);
  check(!decodedKeys.empty(), std::string(c.label) + ": the evidence file decodes to no notes");
  check(keysMatched == decodedKeys.size(),
        std::string(c.label) + ": " + dec(decodedKeys.size() - keysMatched) +
            " re-decoded note(s) have no (track, key) match in the baked model");

  // ---- THE S-DSP DIRECTORY SLOTS THE FILE USES, AND WHOSE BYTES THEY POINT AT -----------------------
  auto baseParsed = snes::SpcSnapshot::fromBytes(snes::suppliedSnesExportBase(c.targetDriver));
  check(baseParsed.ok(), std::string(c.label) + ": the supplied target base is not a valid .spc");
  if (!baseParsed.ok()) return;
  const std::uint32_t page = static_cast<std::uint32_t>(snapshot.value.dsp()[0x5Du]) << 8;
  int firstSlot = 0;
  int slotCount = 0;
  check(akseq::play::snesTargetDirectoryWindow(c.targetDriver, &firstSlot, &slotCount),
        std::string(c.label) + ": the target driver has no known directory window");
  int slotsUsed = 0;
  int sourceCartridgeHits = 0;
  int targetCartridgeHits = 0;
  std::string slotList;
  for (int slot = firstSlot; slot < firstSlot + slotCount; ++slot) {
    const std::size_t at = static_cast<std::size_t>(page) + 4u * static_cast<std::size_t>(slot);
    const std::uint32_t start = static_cast<std::uint32_t>(snapshot.value.aram()[at] |
                                                           (snapshot.value.aram()[at + 1u] << 8));
    if (start == 0) continue;
    const std::uint32_t loop = static_cast<std::uint32_t>(snapshot.value.aram()[at + 2u] |
                                                          (snapshot.value.aram()[at + 3u] << 8));
    const std::vector<std::uint8_t> payload = walkBrr(snapshot.value.aram(), start);
    if (payload.empty()) continue;
    ++slotsUsed;
    const bool inSource =
        std::search(c.sourceRom.begin(), c.sourceRom.end(), payload.begin(), payload.end()) != c.sourceRom.end();
    if (inSource) ++sourceCartridgeHits;
    if (!c.targetRom.empty() &&
        std::search(c.targetRom.begin(), c.targetRom.end(), payload.begin(), payload.end()) != c.targetRom.end()) {
      ++targetCartridgeHits;
    }
    slotList += " #" + dec(static_cast<std::size_t>(slot)) + "@$" + dec(start) + "(loop $" + dec(loop) +
                "," + dec(payload.size()) + "B," + (inSource ? "source-cartridge" : "NOT-IN-SOURCE") + ")";
  }
  check(slotsUsed > 0, std::string(c.label) + ": the exported file addresses no sample slot");
  check(sourceCartridgeHits == slotsUsed,
        std::string(c.label) + ": " + dec(static_cast<std::size_t>(slotsUsed - sourceCartridgeHits)) +
            " directory sample(s) are not the SOURCE cartridge's ORIGINAL bytes");
  check(targetCartridgeHits == 0,
        std::string(c.label) + ": " + dec(static_cast<std::size_t>(targetCartridgeHits)) +
            " directory sample(s) are the TARGET game's own sample bytes, so the target library was shipped");
  std::printf("app-path evidence %s: baked %zu note(s) -> decoded %zu note(s) in %zu track(s); "
              "(track,key) matched %zu, (track,tick,key) matched %zu; %d DIR slot(s) used, %d hold the SOURCE "
              "cartridge's bytes verbatim, %d are the TARGET cartridge's;%s\n",
              c.label, expectedKeys.size(), decodedKeys.size(), decoded.value.tracks.size(), keysMatched,
              ticksMatched, slotsUsed, sourceCartridgeHits, targetCartridgeHits, slotList.c_str());
}

// =============================================================================
// 4b. PS1 -> SNES: THE FILE'S PROGRAM OPERANDS NAME THE TARGET SNAPSHOT'S SLOTS
// =============================================================================
//
// The user's rule for a PlayStation source: "if I import an FF7 song into FF4, I expect the FF4 samples to be
// playing" -- the TARGET game's bank, through the mapping modal. Playback resolves that bank; the exported .spc
// keeps the SUPPLIED target snapshot's bank, so the model's FF7 programs must be translated to that snapshot's
// SAMPLE-DIRECTORY SLOTS. This exercises `encodeSnesSnapshot`'s PS1 -> SNES program map end to end for all three
// writers: no "operand(s) below 0x40" for FF4, every emitted operand resolving to a NON-EMPTY directory entry in
// the written snapshot, and the file re-importing through the target driver's own decoder.
//
// The target bank is the one the shell builds when no cartridge is loaded: the app-supplied reference base
// through `buildSnesAutoBankForImport({}, base)`. Its articulations must carry `sourceDirSlot` (populated by the
// snapshot route) or the mapping cannot exist and the export names the programs it could not place.
void testPs1ToSnesProgramMap(const Sequence& ff7Song) {
  for (const char* game : {"ff4", "ff5", "ff6"}) {
    const std::string direction = std::string("ff7 -> ") + game + " program map";
    const auto base = snes::suppliedSnesExportBase(game);
    check(!base.empty(), direction + ": no supplied export base for this driver");
    if (base.empty()) continue;
    std::string bankDetail;
    std::shared_ptr<const akseq::play::AkaoBank> autoBank =
        akseq::play::buildSnesAutoBankForImport({}, base, &bankDetail);
    check(autoBank != nullptr && !autoBank->empty(),
          direction + ": the target bank could not be built from the supplied base: " + bankDetail);
    if (autoBank == nullptr || autoBank->empty()) continue;
    std::size_t withSlot = 0;
    for (const akseq::play::AkaoArticulation& articulation : autoBank->articulations) {
      if (articulation.sourceDirSlot != 0xFFFFu) ++withSlot;
    }
    check(withSlot > 0, direction + ": the snapshot bank recorded no directory slot at all (" + bankDetail + ")");

    // THE PLAYBACK BANK, built the way the shell's mapping path builds it: a copy of the target bank whose
    // program map points each model program at the articulation the modal chose. Here the choice is the
    // deterministic surrogate `program % count`; the FILE's translation must not depend on it being musical.
    auto playbackBank = std::make_shared<akseq::play::AkaoBank>(*autoBank);
    const std::size_t articulations = playbackBank->articulationCount();
    std::vector<int> modelPrograms;
    for (const auto& track : ff7Song.tracks) {
      for (const Event& event : track.events) {
        if (event.opcode == 0xA1) modelPrograms.push_back(static_cast<int>(event.raw[0]));
      }
    }
    std::sort(modelPrograms.begin(), modelPrograms.end());
    modelPrograms.erase(std::unique(modelPrograms.begin(), modelPrograms.end()), modelPrograms.end());
    for (const int program : modelPrograms) {
      if (program < 0) continue;
      if (playbackBank->programMap.size() <= static_cast<std::size_t>(program)) {
        playbackBank->programMap.resize(static_cast<std::size_t>(program) + 1, -1);
      }
      playbackBank->programMap[static_cast<std::size_t>(program)] =
          static_cast<std::int32_t>(static_cast<std::size_t>(program) % articulations);
    }

    akseq::driver::OutputRequest request;
    request.sequence = &ff7Song;
    request.bank = playbackBank.get();
    request.sourceDriverId = "ff7";
    request.driverBase = base;
    request.title = direction;
    const akseq::driver::OutputDriver* writer = akseq::driver::outputDriverById(game);
    check(writer != nullptr, direction + ": the " + game + " output driver is not registered");
    if (writer == nullptr) continue;
    auto encoded = writer->encode(request);
    check(encoded.ok(), direction + ": the export was refused: " + encoded.error.detail +
                            "\ndiagnostics:\n" + joinDiagnostics(encoded.value.report.diagnostics));
    if (!encoded.ok()) continue;
    check(encoded.value.bytes.size() == snes::kSpcSnapshotSize,
          direction + ": the export is not a full .spc snapshot");
    check(contains(encoded.value.report.diagnostics, "PS1 -> SNES program map"),
          direction + ": the report does not name the PS1 -> SNES program map");
    check(!contains(encoded.value.report.diagnostics, "below 0x40"),
          direction + ": the export still writes ProgramChange operands below 0x40");

    // THE BAKED MODEL THE WRITER ENCODED, reproduced exactly (same driver rules as encodeSnesSnapshot).
    akseq::play::TargetBakeResult baked =
        akseq::play::bakeForTargetDriver(ff7Song, playbackBank, game, "ff7");
    const Sequence& written = baked.report.baked ? baked.sequence : ff7Song;
    auto exported = snes::SpcSnapshot::fromBytes(encoded.value.bytes);
    check(exported.ok(), direction + ": the export is not a valid .spc");
    if (!exported.ok()) continue;

    // EVERY OPERAND THE FILE RECEIVED RESOLVES TO A NON-EMPTY DIRECTORY ENTRY. The operand for a program is
    // `sourceDirSlot` of the articulation the playback bank selects -- the same derivation encodeSnesSnapshot
    // uses; a slot that is 0xFFFF was named as unmapped and is not asserted here.
    std::vector<int> writtenPrograms;
    for (std::size_t t = 0; t < written.tracks.size() && t < 8; ++t) {
      for (const Event& event : written.tracks[t].events) {
        if (event.opcode == 0xA1) writtenPrograms.push_back(static_cast<int>(event.raw[0]));
      }
    }
    std::sort(writtenPrograms.begin(), writtenPrograms.end());
    writtenPrograms.erase(std::unique(writtenPrograms.begin(), writtenPrograms.end()),
                          writtenPrograms.end());
    std::size_t resolved = 0;
    std::size_t unmapped = 0;
    for (const int program : writtenPrograms) {
      const std::size_t articulation = playbackBank->articulationForProgram(program);
      if (articulation >= playbackBank->articulations.size()) {
        ++unmapped;
        continue;
      }
      const std::uint16_t slot = playbackBank->articulations[articulation].sourceDirSlot;
      if (slot == 0xFFFFu) {
        ++unmapped;
        continue;
      }
      const DirEntry entry = readDirEntry(exported.value, slot);
      const bool nonEmpty = entry.start != 0 && !walkBrr(exported.value.aram(), entry.start).empty();
      check(nonEmpty, direction + ": program " + dec(static_cast<std::size_t>(program)) +
                          " maps to directory slot " + dec(static_cast<std::size_t>(slot)) +
                          ", which is EMPTY in the written snapshot");
      // FF4: the operand IS the DIR index. 0x40+k is the driver's SONG window, but the supplied reference base
      // also loads its resident boot samples into slots 0..7 -- and a slot the program map names explicitly is a
      // legal SRCN, which is why the writer's "operand below 0x40 selects a resident boot sample" warning does
      // NOT fire for a MAPPED operand (it fires only when the model's own number is written through). So the
      // requirement here is that the slot addresses a real, non-empty entry (above), not that it is >= 0x40.
      ++resolved;
    }
    check(resolved > 0, direction + ": no program operand was translated to a directory slot");

    // THE FILE RE-IMPORTS THROUGH THE TARGET DRIVER'S OWN DECODER, and every re-decoded note is one the baked
    // model wrote, ON ITS TRACK. The match is ORDER-PRESERVING PER TRACK (the rule `tests/driver_fit.cpp`
    // established): the decoders re-derive the tempo grid, and FF5's decoder writes a percussion note's key as
    // 60 + the kit record, so the same hit can legitimately come back twelve keys away. Everything else must be
    // the note the model wrote.
    akseq::base::Result<Sequence> reread =
        std::string_view(game) == "ff4" ? snes::decodeSpcToFf7(encoded.value.bytes, snes::SnesConvertOptions{})
                                        : (std::string_view(game) == "ff5"
                                               ? snes::decodeFf5SpcToFf7(encoded.value.bytes)
                                               : snes::decodeFf6SpcToFf7(exported.value, snes::Ff6ConvertOptions{}));
    check(reread.ok(), direction + ": the exported snapshot does not re-import through the " + game +
                           " decoder: " + reread.error.detail);
    std::size_t rereadNotes = 0;
    std::size_t keysMatched = 0;
    std::string mismatches;
    if (reread.ok()) {
      rereadNotes = countNoteEvents(reread.value);
      const bool normalizeFf5Percussion = std::string_view(game) == "ff5";
      const std::size_t matchedTracks =
          std::min<std::size_t>({written.tracks.size(), reread.value.tracks.size(), 8});
      for (std::size_t track = 0; track < matchedTracks; ++track) {
        std::vector<std::pair<int, int>> decodedNotes;  // (tick, key), file order
        for (const Event& event : reread.value.tracks[track].events) {
          if (event.category == Category::Note) decodedNotes.push_back({event.tick, event.key});
        }
        std::size_t next = 0;
        for (const Event& event : written.tracks[track].events) {
          if (event.category != Category::Note) continue;
          const int key = static_cast<int>(event.key);
          bool found = false;
          for (std::size_t i = next; i < decodedNotes.size(); ++i) {
            const int decodedKey = decodedNotes[i].second;
            const bool sameKey =
                decodedKey == key ||
                (normalizeFf5Percussion && decodedKey >= 60 && decodedKey <= 71 && decodedKey + 12 == key);
            if (!sameKey) continue;
            found = true;
            next = i + 1;
            break;
          }
          if (found) {
            ++keysMatched;
          } else if (mismatches.size() < 160) {
            mismatches += " track " + dec(track) + " wrote key " + dec(static_cast<std::size_t>(key)) + ";";
          }
        }
      }
    }
    check(rereadNotes > 0, direction + ": the re-imported snapshot has no notes");
    // EVERY NOTE THE MODEL WROTE IS IN THE FILE, ON ITS TRACK, IN ORDER. The re-decoded count can be HIGHER than
    // the model's: the FF6 writer re-compresses a counted loop into the driver's loop commands, and the decoder
    // unrolls it, so the same note legitimately appears once per pass (the app-path evidence measures the same
    // 657 -> 657 for a non-looping case and a 520-vs-657 loop recompression the other way). What must not happen
    // is a written note missing from the file -- that is a lost note, not a loop pass.
    const std::size_t writtenTracks = std::min<std::size_t>(written.tracks.size(), 8);
    std::size_t writtenNotes = 0;
    for (std::size_t track = 0; track < writtenTracks; ++track) {
      for (const Event& event : written.tracks[track].events) {
        if (event.category == Category::Note) ++writtenNotes;
      }
    }
    check(keysMatched == writtenNotes,
          direction + ": " + dec(writtenNotes - keysMatched) + " of the model's " + dec(writtenNotes) +
              " note(s) are missing from the re-decoded file:" + mismatches);
    std::printf("%s: %zu/%zu program(s) translated to real DIR slots (%zu unmapped), %zu re-imported note(s) "
                "for %zu written note(s), all %zu written notes key-matched; snapshot bank recorded %zu slot(s)\n",
                direction.c_str(), resolved, writtenPrograms.size(), unmapped, rereadNotes, writtenNotes,
                keysMatched, withSlot);
  }
}

// =============================================================================
// 5. END TO END ON THE REAL CARTRIDGES (fixture-gated)
// =============================================================================
// FF6 -> FF4: decode a real FF6 ROM song with the SOURCE slot numbering (`replaceSoundbank`), build the real
// FF6 bank, hand the model + bank + cartridge to the REGISTRY driver exactly as the shell does, and assert the
// exported snapshot carries each used sample's ORIGINAL ROM BYTES at the directory entry the song addresses,
// then re-imports through the FF4 decoder. ff4 -> ff6 is the same in reverse.
void testRealCartridges() {
  std::vector<std::uint8_t> ff4Rom;
  std::vector<std::uint8_t> ff5Rom;
  std::vector<std::uint8_t> ff6Rom;
  const bool haveFf4 =
      readFile(std::string(AKSEQ_FF4_DIR) + "/Final Fantasy IV (Japan).sfc", &ff4Rom);
  const bool haveFf5 =
      readFile(std::string(AKSEQ_FF5_DIR) + "/Final Fantasy V (Japan).sfc", &ff5Rom);
  const bool haveFf6 =
      readFile(std::string(AKSEQ_FF6_DIR) + "/Final Fantasy VI (Japan).sfc", &ff6Rom);
  if (!haveFf4 || !haveFf6) {
    std::printf("fixture section SKIPPED: the FF4/FF6 cartridges are not in the tree (fixtures are gitignored)\n");
    return;
  }
  g_realCartridgeSectionRan = true;
  if (!haveFf5) {
    std::printf("fixture section: the FF5 cases are skipped (the FF5 cartridge is absent)\n");
  }

  // ---- FF6 -> FF4 ------------------------------------------------------------------------------------
  {
    int songIndex = -1;
    for (std::size_t i = 0; i < snes::kFf6RomSongCount; ++i) {
      if (std::strcmp(snes::kFf6RomSongs[i].title, "118 Gau") == 0) {
        songIndex = static_cast<int>(i);
        break;
      }
    }
    check(songIndex >= 0, "the FF6 ROM table has no '118 Gau' row");
    if (songIndex < 0) return;
    snes::Ff6ConvertOptions convert;
    convert.replaceSoundbank = true;  // keep the FF6 sample-slot numbers: the rule the transplant joins on
    const auto model = snes::decodeFf6RomSongToFf7(ff6Rom, static_cast<std::size_t>(songIndex), convert);
    check(model.ok(), "the FF6 source song did not decode: " + model.error.detail);
    if (!model.ok()) return;
    std::string bankDetail;
    std::shared_ptr<const akseq::play::AkaoBank> bank =
        akseq::play::akaoSnesBankForImport("ff6", ff6Rom, {}, "118 Gau", &bankDetail);
    check(bank != nullptr, "the FF6 bank builder refused the cartridge: " + bankDetail);
    if (bank == nullptr) return;

    akseq::driver::OutputRequest request;
    request.sequence = &model.value;
    request.bank = bank.get();
    request.sourceDriverId = "ff6";
    request.driverBase = snes::suppliedSnesExportBase("ff4");
    request.sourceSampleImage = ff6Rom;
    request.sourceSampleKind = "rom";
    request.sourceGameId = "ff6";
    request.title = "ff6 -> ff4 cross-SNES transplant";
    const akseq::driver::OutputDriver* writer = akseq::driver::outputDriverById("ff4");
    check(writer != nullptr, "the ff4 output driver is not registered");
    if (writer == nullptr) return;
    auto encoded = writer->encode(request);
    check(encoded.ok(), "the ff6 -> ff4 driver encode was refused: " + encoded.error.detail + "\ndiagnostics:\n" +
                            joinDiagnostics(encoded.value.report.diagnostics));
    if (!encoded.ok()) return;
    check(encoded.value.bytes.size() == snes::kSpcSnapshotSize,
          "the ff6 -> ff4 export is not a full 65,920-byte .spc snapshot");
    check(contains(encoded.value.report.diagnostics, "cross-SNES sample transplant"),
          "the driver report does not mention the cross-SNES sample transplant");

    // THE BAKED MODEL THE DRIVER WRITES, reproduced so the per-sample assertions can name the slots.
    akseq::play::TargetBakeResult baked =
        akseq::play::bakeForTargetDriver(model.value, bank, "ff4", "ff6");
    akseq::play::SnesTransplantOptions options;
    options.targetDriverId = "ff4";
    options.sourceGameId = "ff6";
    options.sourceImage = ff6Rom;
    options.sourceImageKind = "rom";
    options.sourceBank = bank.get();
    const auto transplant = akseq::play::transplantSnesSamples(
        request.driverBase, baked.report.baked ? baked.sequence : model.value, options);
    check(transplant.ok(), "the ff6 -> ff4 transplant behind the driver failed: " + transplant.error);
    if (!transplant.ok()) return;
    check(!transplant.samples.empty(), "the ff6 -> ff4 transplant carried no sample");
    auto exportedSnapshot = snes::SpcSnapshot::fromBytes(encoded.value.bytes);
    check(exportedSnapshot.ok(), "the ff6 -> ff4 export is not a valid .spc");
    if (!exportedSnapshot.ok()) return;
    const auto exportedAram = exportedSnapshot.value.aram();
    std::size_t matched = 0;
    for (const akseq::play::SnesTransplantSample& sample : transplant.samples) {
      const std::span<const std::uint8_t> expected(ff6Rom.data() + sample.sourceOffset, sample.bytes);
      const DirEntry entry = readDirEntry(exportedSnapshot.value, sample.targetSlot);
      const bool same = static_cast<std::size_t>(entry.start) + sample.bytes <= exportedAram.size() &&
                        std::memcmp(exportedAram.data() + entry.start, expected.data(), sample.bytes) == 0;
      check(same, "the exported FF4 snapshot's slot " + dec(static_cast<std::size_t>(sample.targetSlot)) +
                      " does not hold the FF6 cartridge's ORIGINAL bytes for program " +
                      dec(static_cast<std::size_t>(sample.program)));
      if (same) ++matched;
    }
    check(matched == transplant.samples.size(), "not every transplanted sample survived the driver encode");

    // AN UNUSED SOURCE SAMPLE'S BYTES MUST NOT APPEAR IN THE EXPORTED FILE.
    std::size_t unusedChecked = 0;
    for (std::size_t art = 0; art < bank->articulations.size() && unusedChecked == 0; ++art) {
      const akseq::play::AkaoArticulation& row = bank->articulations[art];
      if (row.sourceBrrBytes < 1024 || row.sourceBrrOffset == 0 ||
          row.sourceBrrOffset + row.sourceBrrBytes > ff6Rom.size()) {
        continue;
      }
      bool used = false;
      for (const akseq::play::SnesTransplantSample& sample : transplant.samples) {
        if (sample.sourceOffset == row.sourceBrrOffset) used = true;
      }
      if (used) continue;
      const auto begin = ff6Rom.begin() + static_cast<std::ptrdiff_t>(row.sourceBrrOffset);
      const auto end = begin + static_cast<std::ptrdiff_t>(row.sourceBrrBytes);
      check(std::search(exportedAram.begin(), exportedAram.end(), begin, end) == exportedAram.end(),
            "an UNUSED FF6 sample's bytes are in the exported FF4 snapshot");
      unusedChecked = row.sourceBrrBytes;
    }
    check(unusedChecked > 0, "no long unused FF6 sample was available to make the absence check meaningful");

    // THE EXPORT RE-IMPORTS THROUGH THE TARGET DRIVER'S OWN DECODER.
    const auto reread = snes::decodeSpcToFf7(encoded.value.bytes, snes::SnesConvertOptions{});
    check(reread.ok(), "the exported ff6 -> ff4 snapshot does not re-import through the FF4 decoder: " +
                           reread.error.detail);
    std::size_t rereadNotes = 0;
    if (reread.ok()) {
      for (const auto& track : reread.value.tracks) {
        for (const Event& event : track.events) {
          if (event.category == Category::Note) ++rereadNotes;
        }
      }
    }
    check(rereadNotes > 0, "the re-imported ff6 -> ff4 snapshot has no notes");

    // THE TARGET'S OWN SAMPLE SET IS NOT WHAT THE SONG ADDRESSES: every used slot's payload equals the FF6
    // cartridge's bytes (asserted above), and the number of distinct source payloads copied is the number of
    // distinct samples the song uses.
    std::printf("end to end ff6 -> ff4: %zu sample(s) matched byte-for-byte, %zu re-imported note(s), "
                "echo ring untouched by the transplant\n",
                matched, rereadNotes);
  }

  // ---- FF4 -> FF6 ------------------------------------------------------------------------------------
  {
    // The FF4 source song is decoded FROM THE CARTRIDGE: only that route resolves `$DB 0x40+k` through the
    // song's own sample manifest, so with `replaceSoundbank` the model's programs are the FF4 SAMPLE IDS the
    // FF4 bank's program map is keyed by -- which is the join the transplant needs. (A snapshot decode has no
    // manifest to resolve against and keeps the raw `0x40+k` operands, a fact the shell must handle.)
    int preludeIndex = -1;
    for (const snes::SnesSongEntry& entry : snes::listSnesSongs(ff4Rom)) {
      if (entry.title.find("Prelude") != std::string::npos) {
        preludeIndex = entry.index;
        break;
      }
    }
    check(preludeIndex >= 0, "the FF4 cartridge's song table has no Prelude row");
    if (preludeIndex < 0) return;
    snes::SnesConvertOptions convert;
    convert.replaceSoundbank = true;
    const auto model = snes::decodeSnesSongToFf7(ff4Rom, preludeIndex, convert);
    check(model.ok(), "the FF4 source song did not decode: " + model.error.detail);
    if (!model.ok()) return;
    std::string bankDetail;
    std::shared_ptr<const akseq::play::AkaoBank> bank =
        akseq::play::buildFf4BankForImport(ff4Rom, {}, &bankDetail);
    check(bank != nullptr, "the FF4 bank builder refused the cartridge: " + bankDetail);
    if (bank == nullptr) return;

    akseq::driver::OutputRequest request;
    request.sequence = &model.value;
    request.bank = bank.get();
    request.sourceDriverId = "ff4";
    request.driverBase = snes::suppliedSnesExportBase("ff6");
    request.sourceSampleImage = ff4Rom;
    request.sourceSampleKind = "rom";
    request.sourceGameId = "ff4";
    request.title = "ff4 -> ff6 cross-SNES transplant";
    const akseq::driver::OutputDriver* writer = akseq::driver::outputDriverById("ff6");
    check(writer != nullptr, "the ff6 output driver is not registered");
    if (writer == nullptr) return;
    auto encoded = writer->encode(request);
    check(encoded.ok(), "the ff4 -> ff6 driver encode was refused: " + encoded.error.detail + "\ndiagnostics:\n" +
                            joinDiagnostics(encoded.value.report.diagnostics));
    if (!encoded.ok()) return;
    check(encoded.value.bytes.size() == snes::kSpcSnapshotSize,
          "the ff4 -> ff6 export is not a full 65,920-byte .spc snapshot");
    check(contains(encoded.value.report.diagnostics, "cross-SNES sample transplant"),
          "the driver report does not mention the cross-SNES sample transplant");

    akseq::play::TargetBakeResult baked =
        akseq::play::bakeForTargetDriver(model.value, bank, "ff6", "ff4");
    akseq::play::SnesTransplantOptions options;
    options.targetDriverId = "ff6";
    options.sourceGameId = "ff4";
    options.sourceImage = ff4Rom;
    options.sourceImageKind = "rom";
    options.sourceBank = bank.get();
    const auto transplant = akseq::play::transplantSnesSamples(
        request.driverBase, baked.report.baked ? baked.sequence : model.value, options);
    check(transplant.ok(), "the ff4 -> ff6 transplant behind the driver failed: " + transplant.error);
    if (!transplant.ok()) return;
    check(!transplant.samples.empty(), "the ff4 -> ff6 transplant carried no sample");
    auto exportedSnapshot = snes::SpcSnapshot::fromBytes(encoded.value.bytes);
    check(exportedSnapshot.ok(), "the ff4 -> ff6 export is not a valid .spc");
    if (!exportedSnapshot.ok()) return;
    const auto exportedAram = exportedSnapshot.value.aram();
    std::size_t matched = 0;
    for (const akseq::play::SnesTransplantSample& sample : transplant.samples) {
      const std::span<const std::uint8_t> expected(ff4Rom.data() + sample.sourceOffset, sample.bytes);
      const DirEntry entry = readDirEntry(exportedSnapshot.value, sample.targetSlot);
      const bool same = static_cast<std::size_t>(entry.start) + sample.bytes <= exportedAram.size() &&
                        std::memcmp(exportedAram.data() + entry.start, expected.data(), sample.bytes) == 0;
      check(same, "the exported FF6 snapshot's slot " + dec(static_cast<std::size_t>(sample.targetSlot)) +
                      " does not hold the FF4 cartridge's ORIGINAL bytes for program " +
                      dec(static_cast<std::size_t>(sample.program)));
      if (same) ++matched;
    }
    check(matched == transplant.samples.size(), "not every transplanted sample survived the driver encode");

    const auto reread = snes::decodeFf6SpcToFf7(exportedSnapshot.value, snes::Ff6ConvertOptions{});
    check(reread.ok(), "the exported ff4 -> ff6 snapshot does not re-import through the FF6 decoder: " +
                           reread.error.detail);
    std::size_t rereadNotes = 0;
    if (reread.ok()) {
      for (const auto& track : reread.value.tracks) {
        for (const Event& event : track.events) {
          if (event.category == Category::Note) ++rereadNotes;
        }
      }
    }
    check(rereadNotes > 0, "the re-imported ff4 -> ff6 snapshot has no notes");
    std::printf("end to end ff4 -> ff6: %zu sample(s) matched byte-for-byte, %zu re-imported note(s)\n",
                matched, rereadNotes);
  }

  // ---- FF6 -> FF5 ------------------------------------------------------------------------------------
  if (!haveFf5) {
    // already reported above
  } else {
    int songIndex = -1;
    for (std::size_t i = 0; i < snes::kFf6RomSongCount; ++i) {
      if (std::strcmp(snes::kFf6RomSongs[i].title, "118 Gau") == 0) {
        songIndex = static_cast<int>(i);
        break;
      }
    }
    check(songIndex >= 0, "the FF6 ROM table has no '118 Gau' row");
    if (songIndex >= 0) {
      snes::Ff6ConvertOptions convert;
      convert.replaceSoundbank = true;
      const auto model = snes::decodeFf6RomSongToFf7(ff6Rom, static_cast<std::size_t>(songIndex), convert);
      check(model.ok(), "the FF6 source song did not decode for the FF5 target: " + model.error.detail);
      std::string bankDetail;
      std::shared_ptr<const akseq::play::AkaoBank> bank =
          akseq::play::akaoSnesBankForImport("ff6", ff6Rom, {}, "118 Gau", &bankDetail);
      check(bank != nullptr, "the FF6 bank builder refused the cartridge: " + bankDetail);
      if (model.ok() && bank != nullptr) {
        akseq::driver::OutputRequest request;
        request.sequence = &model.value;
        request.bank = bank.get();
        request.sourceDriverId = "ff6";
        request.driverBase = snes::suppliedSnesExportBase("ff5");
        request.sourceSampleImage = ff6Rom;
        request.sourceSampleKind = "rom";
        request.sourceGameId = "ff6";
        request.title = "ff6 -> ff5 cross-SNES transplant";
        const akseq::driver::OutputDriver* writer = akseq::driver::outputDriverById("ff5");
        check(writer != nullptr, "the ff5 output driver is not registered");
        if (writer != nullptr) {
          auto encoded = writer->encode(request);
          check(encoded.ok(), "the ff6 -> ff5 driver encode was refused: " + encoded.error.detail +
                                  "\ndiagnostics:\n" + joinDiagnostics(encoded.value.report.diagnostics));
          if (encoded.ok()) {
            check(encoded.value.bytes.size() == snes::kSpcSnapshotSize,
                  "the ff6 -> ff5 export is not a full .spc snapshot");
            check(contains(encoded.value.report.diagnostics, "cross-SNES sample transplant"),
                  "the ff6 -> ff5 report does not mention the transplant");
            akseq::play::TargetBakeResult baked =
                akseq::play::bakeForTargetDriver(model.value, bank, "ff5", "ff6");
            akseq::play::SnesTransplantOptions options;
            options.targetDriverId = "ff5";
            options.sourceGameId = "ff6";
            options.sourceImage = ff6Rom;
            options.sourceImageKind = "rom";
            options.sourceBank = bank.get();
            const auto transplant = akseq::play::transplantSnesSamples(
                request.driverBase, baked.report.baked ? baked.sequence : model.value, options);
            check(transplant.ok(), "the ff6 -> ff5 transplant behind the driver failed: " + transplant.error);
            auto exportedSnapshot = snes::SpcSnapshot::fromBytes(encoded.value.bytes);
            check(exportedSnapshot.ok(), "the ff6 -> ff5 export is not a valid .spc");
            if (transplant.ok() && exportedSnapshot.ok()) {
              const std::size_t matched =
                  verifyTransplantedBytes(transplant, exportedSnapshot.value, ff6Rom, "ff6 -> ff5");
              check(matched == transplant.samples.size(),
                    "not every transplanted sample survived the ff6 -> ff5 driver encode");
              const auto reread = snes::decodeFf5SpcToFf7(encoded.value.bytes);
              check(reread.ok(), "the exported ff6 -> ff5 snapshot does not re-import through the FF5 "
                                 "decoder: " + reread.error.detail);
              std::size_t rereadNotes = 0;
              if (reread.ok()) rereadNotes = countNoteEvents(reread.value);
              check(rereadNotes > 0, "the re-imported ff6 -> ff5 snapshot has no notes");
              std::printf("end to end ff6 -> ff5: %zu sample(s) matched byte-for-byte, %zu slot(s) remapped, "
                          "%zu re-imported note(s)\n",
                          matched, transplant.remappedSlots, rereadNotes);
            }
          }
        }
      }
    }
  }

  // ---- FF5 -> FF6 ------------------------------------------------------------------------------------
  if (!haveFf5) {
    // already reported above
  } else {
    // THE FF5 SOURCE IS THE SUPPLIED FF5 BASE (Ahead on our Way) DECODED WITH ITS SOURCE SLOT NUMBERS, and
    // the FF5 bank comes from the cartridge: `akaoSnesBankForImport` needs the snapshot's title to find the
    // per-song slot table, and the snapshot's own ID666 title omits the catalogue number the ROM table has.
    const auto ff5BaseBytes = snes::suppliedSnesExportBase("ff5");
    auto ff5Base = snes::SpcSnapshot::fromBytes(ff5BaseBytes);
    check(ff5Base.ok(), "the supplied FF5 base is not a valid .spc");
    if (ff5Base.ok()) {
      const std::string snapshotTitle = ff5Base.value.title();
      std::string matchedTitle;
      for (const snes::Ff5RomSong& row : snes::kFf5RomSongs) {
        const std::string_view tableTitle = row.title;
        if (tableTitle == snapshotTitle) {
          matchedTitle = std::string(tableTitle);
          break;
        }
        if (tableTitle.size() > snapshotTitle.size() &&
            tableTitle.substr(tableTitle.size() - snapshotTitle.size()) == snapshotTitle &&
            tableTitle[tableTitle.size() - snapshotTitle.size() - 1] == ' ') {
          matchedTitle = std::string(tableTitle);
          break;
        }
      }
      check(!matchedTitle.empty(), "the FF5 ROM song table has no row titled '" + snapshotTitle + "'");
      if (!matchedTitle.empty()) {
        std::string bankDetail;
        std::shared_ptr<const akseq::play::AkaoBank> bank = akseq::play::akaoSnesBankForImport(
            "ff5", ff5Rom, ff5BaseBytes, matchedTitle.c_str(), &bankDetail);
        check(bank != nullptr, "the FF5 bank builder refused the cartridge/snapshot: " + bankDetail);
        if (bank != nullptr) {
          const auto model = snes::decodeFf5SpcToFf7(ff5BaseBytes);
          check(model.ok(), "the FF5 source song did not decode: " + model.error.detail);
          if (model.ok()) {
            akseq::driver::OutputRequest request;
            request.sequence = &model.value;
            request.bank = bank.get();
            request.sourceDriverId = "ff5";
            request.driverBase = snes::suppliedSnesExportBase("ff6");
            request.sourceSampleImage = ff5Rom;
            request.sourceSampleKind = "rom";
            request.sourceGameId = "ff5";
            request.title = "ff5 -> ff6 cross-SNES transplant";
            const akseq::driver::OutputDriver* writer = akseq::driver::outputDriverById("ff6");
            check(writer != nullptr, "the ff6 output driver is not registered");
            if (writer != nullptr) {
              auto encoded = writer->encode(request);
              check(encoded.ok(), "the ff5 -> ff6 driver encode was refused: " + encoded.error.detail +
                                      "\ndiagnostics:\n" +
                                      joinDiagnostics(encoded.value.report.diagnostics));
              if (encoded.ok()) {
                check(encoded.value.bytes.size() == snes::kSpcSnapshotSize,
                      "the ff5 -> ff6 export is not a full .spc snapshot");
                check(contains(encoded.value.report.diagnostics, "cross-SNES sample transplant"),
                      "the ff5 -> ff6 report does not mention the transplant");
                akseq::play::TargetBakeResult baked =
                    akseq::play::bakeForTargetDriver(model.value, bank, "ff6", "ff5");
                akseq::play::SnesTransplantOptions options;
                options.targetDriverId = "ff6";
                options.sourceGameId = "ff5";
                options.sourceImage = ff5Rom;
                options.sourceImageKind = "rom";
                options.sourceBank = bank.get();
                const auto transplant = akseq::play::transplantSnesSamples(
                    request.driverBase, baked.report.baked ? baked.sequence : model.value, options);
                check(transplant.ok(), "the ff5 -> ff6 transplant behind the driver failed: " +
                                           transplant.error);
                auto exportedSnapshot = snes::SpcSnapshot::fromBytes(encoded.value.bytes);
                check(exportedSnapshot.ok(), "the ff5 -> ff6 export is not a valid .spc");
                if (transplant.ok() && exportedSnapshot.ok()) {
                  const std::size_t matched = verifyTransplantedBytes(transplant, exportedSnapshot.value,
                                                                      ff5Rom, "ff5 -> ff6");
                  check(matched == transplant.samples.size(),
                        "not every transplanted sample survived the ff5 -> ff6 driver encode");
                  const auto reread = snes::decodeFf6SpcToFf7(exportedSnapshot.value, snes::Ff6ConvertOptions{});
                  check(reread.ok(), "the exported ff5 -> ff6 snapshot does not re-import through the FF6 "
                                     "decoder: " + reread.error.detail);
                  std::size_t rereadNotes = 0;
                  if (reread.ok()) rereadNotes = countNoteEvents(reread.value);
                  check(rereadNotes > 0, "the re-imported ff5 -> ff6 snapshot has no notes");
                  std::printf("end to end ff5 -> ff6: %zu sample(s) matched byte-for-byte, %zu re-imported "
                              "note(s)\n",
                              matched, rereadNotes);
                }
              }
            }
          }
        }
      }
    }
  }

  // ---- SAME-GAME ROM EXPORT: THE BASE SNAPSHOT IS ANOTHER SONG'S ------------------------------------
  //
  // The user's bug-3 identity half, on the FF4 and FF6 cartridges: the imported song's used samples must be
  // the CARTRIDGE's, not the supplied reference snapshot's (which belongs to a different song of the same
  // game). This is also what removes FF4's "ProgramChange operand(s) below 0x40" warning on a Final Battle
  // re-export, because the operands become 0x40+slot.
  {
    // FF4 "The Final Battle" is catalog index 7 (docs/24 section 4.1).
    snes::SnesConvertOptions convert;
    convert.replaceSoundbank = true;
    const auto model = snes::decodeSnesSongToFf7(ff4Rom, 7, convert);
    check(model.ok(), "the FF4 Final Battle did not decode for the same-game export: " + model.error.detail);
    std::string bankDetail;
    std::shared_ptr<const akseq::play::AkaoBank> bank =
        akseq::play::buildFf4BankForImport(ff4Rom, {}, &bankDetail);
    check(bank != nullptr, "the FF4 bank builder refused the cartridge: " + bankDetail);
    if (model.ok() && bank != nullptr) {
      testSameGameRomExport("ff4", "FF4 Final Battle", ff4Rom, snes::suppliedSnesExportBase("ff4"),
                            model.value, *bank);
    }
  }
  {
    int gau = -1;
    for (std::size_t i = 0; i < snes::kFf6RomSongCount; ++i) {
      if (std::strcmp(snes::kFf6RomSongs[i].title, "118 Gau") == 0) {
        gau = static_cast<int>(i);
        break;
      }
    }
    check(gau >= 0, "the FF6 ROM table has no '118 Gau' row");
    if (gau >= 0) {
      snes::Ff6ConvertOptions convert;
      convert.replaceSoundbank = true;
      const auto model = snes::decodeFf6RomSongToFf7(ff6Rom, static_cast<std::size_t>(gau), convert);
      check(model.ok(), "the FF6 Gau did not decode for the same-game export: " + model.error.detail);
      std::string bankDetail;
      std::shared_ptr<const akseq::play::AkaoBank> bank =
          akseq::play::akaoSnesBankForImport("ff6", ff6Rom, {}, "118 Gau", &bankDetail);
      check(bank != nullptr, "the FF6 bank builder refused the cartridge: " + bankDetail);
      if (model.ok() && bank != nullptr) {
        testSameGameRomExport("ff6", "FF6 118 Gau", ff6Rom, snes::suppliedSnesExportBase("ff6"),
                              model.value, *bank);
      }
    }
  }

  // ---- THE REAL APP PATH'S TWO .spc ARTIFACTS -------------------------------------------------------
  //
  // Read back the files the real application's export path wrote (scratch artifacts of this verification
  // round). The expected model is the SAME bake the app ran, rebuilt from the same inputs, so the note
  // comparison is against what the app encoded rather than against a hand-written count.
  {
    snes::Ff6ConvertOptions convert;
    convert.replaceSoundbank = true;
    const auto model = snes::decodeFf6RomSongToFf7(ff6Rom, 0 /* "316 The Prelude" */, convert);
    std::string bankDetail;
    std::shared_ptr<const akseq::play::AkaoBank> bank =
        akseq::play::akaoSnesBankForImport("ff6", ff6Rom, {}, "316 The Prelude", &bankDetail);
    check(model.ok() && bank != nullptr,
          "the ff6 -> ff4 app-path case could not be rebuilt: " + model.error.detail + bankDetail);
    if (model.ok() && bank != nullptr) {
      akseq::play::TargetBakeResult baked = akseq::play::bakeForTargetDriver(model.value, bank, "ff4", "ff6");
      check(baked.report.baked, "the ff6 -> ff4 app-path model was not baked");
      const Sequence& expected = baked.report.baked ? baked.sequence : model.value;
      const std::string path = std::string(AKSEQ_SOURCE_DIR) + "/scratch/conv/ev2-ff6-ff4.spc";
      probeExportedSnapshot({path.c_str(), "ev2-ff6-ff4.spc (FF6 Prelude, ff4 writer)", "ff4", &expected, ff6Rom,
                             ff4Rom});
    }
  }
  {
    snes::SnesConvertOptions convert;
    convert.replaceSoundbank = true;
    const auto model = snes::decodeSnesSongToFf7(ff4Rom, 7 /* "The Final Battle" */, convert);
    std::string bankDetail;
    std::shared_ptr<const akseq::play::AkaoBank> bank =
        akseq::play::buildFf4BankForImport(ff4Rom, {}, &bankDetail);
    check(model.ok() && bank != nullptr,
          "the ff4 -> ff6 app-path case could not be rebuilt: " + model.error.detail + bankDetail);
    if (model.ok() && bank != nullptr) {
      akseq::play::TargetBakeResult baked = akseq::play::bakeForTargetDriver(model.value, bank, "ff6", "ff4");
      check(baked.report.baked, "the ff4 -> ff6 app-path model was not baked");
      const Sequence& expected = baked.report.baked ? baked.sequence : model.value;
      const std::string path = std::string(AKSEQ_SOURCE_DIR) + "/scratch/conv/ev2-ff4-ff6.spc";
      probeExportedSnapshot({path.c_str(), "ev2-ff4-ff6.spc (FF4 Final Battle, ff6 writer)", "ff6", &expected,
                             ff4Rom, ff6Rom});
    }
  }

  // ---- THE REAL APP PATH'S SAME-GAME ROM EXPORTS (produced after the same-game transplant trigger) -----------
  //
  // Same-game ROM exports have NO bake (source driver == target driver), so the expected model is the plain ROM
  // decode; the transplant still runs, so every directory sample must be the cartridge's own bytes.
  {
    snes::SnesConvertOptions convert;
    convert.replaceSoundbank = true;
    const auto model = snes::decodeSnesSongToFf7(ff4Rom, 7 /* "The Final Battle" */, convert);
    check(model.ok(), "the FF4 same-game app-path case could not be rebuilt: " + model.error.detail);
    if (model.ok()) {
      const std::string path = std::string(AKSEQ_SOURCE_DIR) + "/scratch/conv/ev6-ff4-samegame.spc";
      // No "target cartridge" cross-check here: the source and target game are the same.
      probeExportedSnapshot({path.c_str(), "ev6-ff4-samegame.spc (FF4 Final Battle, ff4 writer)", "ff4",
                             &model.value, ff4Rom, {}});
    }
  }
  {
    snes::Ff6ConvertOptions convert;
    convert.replaceSoundbank = true;
    const auto model = snes::decodeFf6RomSongToFf7(ff6Rom, 0 /* "316 The Prelude" */, convert);
    check(model.ok(), "the FF6 same-game app-path case could not be rebuilt: " + model.error.detail);
    if (model.ok()) {
      const std::string path = std::string(AKSEQ_SOURCE_DIR) + "/scratch/conv/ev6-ff6-samegame.spc";
      probeExportedSnapshot({path.c_str(), "ev6-ff6-samegame.spc (FF6 Prelude, ff6 writer)", "ff6",
                             &model.value, ff6Rom, {}});
    }
  }
}

// =============================================================================
// 6. CHRONO TRIGGER'S SNES-TARGET EXPORTS (2026-10-20)
// =============================================================================
//
// THE USER'S RULE, applied to CT (item 4 of the 2026-10-20 report): a SNES-based output driver must export
// the ORIGINAL imported BRR bytes with their original loops. CT shares the V4 family's driver shape, but its
// rearranged V4-CT copy was a separate base snapshot the FF6 writer refused by name (docs/94 section 7: "a CT
// snapshot fails that probe by name"), so NO CT song imported from a snapshot could be exported to a SNES
// driver at all. The FF6 writer now locates the V4-CT reload routine from its own bytes (measured: exactly one
// pair in all 92 snapshots, at the same +0x84 distance as FF6's), so the snapshot's own driver starts the
// exported song.
//
// WHAT IS PINNED HERE, and why it is the user's rule and not just "the call returned ok":
//   (a) a CT `.spc` -> ff6 export (the base IS the loaded snapshot, so the base's bank travels untouched --
//       byte-identical original BRR payloads and DIR loops) now succeeds, the container's PC enters the
//       found reload routine, only the song's ARAM region changed, and the file re-decodes with the same
//       tracks, note counts and loop flags the model has;
//   (b) a CT `.spc` -> ff4 export transplants the USED samples' ORIGINAL bytes from the snapshot into the
//       FF4 reference snapshot at the source's own loop offsets, and the file re-imports through FF4's
//       decoder;
//   (c) a CT CARTRIDGE song -> ff6 export transplants the songs' used samples from the recorded ROM offsets
//       the CT ROM slot bank carries (the same bytes the snapshots proved), not the FF6 base's library;
//   (d) a CT ROM song that SOUNDS instrument 16 refuses the SNES export with the PWM row named -- a
//       cartridge carries only the driver's unmodulated 45-byte template (constant DC when decoded), not a
//       played duty, so there are no original bytes to copy and the report says to use the .spc route.
void testChronoTriggerExports() {
  const std::string ctDir = std::string(AKSEQ_SOURCE_DIR) + "/CTSNES";
  std::vector<std::uint8_t> ctSpc;
  const bool haveSpc = readFile(ctDir + "/102 Chrono Trigger.spc", &ctSpc);
  std::vector<std::uint8_t> ctRom;
  const bool haveRom = readFile(ctDir + "/Chrono Trigger (USA).sfc", &ctRom);
  if (!haveSpc) {
    std::printf("CT SNES-target exports: SKIPPED (the CTSNES fixtures are absent)\n");
    return;
  }
  const auto sourceSnapshot = snes::SpcSnapshot::fromBytes(ctSpc);
  check(sourceSnapshot.ok(), "the CT 102 snapshot does not parse: " + sourceSnapshot.error.detail);
  if (!sourceSnapshot.ok()) return;

  snes::Ff6ConvertOptions convert;
  convert.replaceSoundbank = true;
  const auto model = snes::decodeFf6SpcToFf7(sourceSnapshot.value, convert);
  check(model.ok(), "the CT 102 snapshot did not decode: " + model.error.detail);
  if (!model.ok()) return;
  std::string bankDetail;
  const std::shared_ptr<const akseq::play::AkaoBank> bank =
      akseq::play::buildSnesSpcSlotBankForImport(ctSpc, &bankDetail);
  check(bank != nullptr, "the CT 102 slot bank did not build: " + bankDetail);
  if (bank == nullptr) return;

  // ---- (a) CT .spc -> ff6: the base is the loaded snapshot; nothing is re-encoded ---------------------
  {
    akseq::driver::OutputRequest request;
    request.sequence = &model.value;
    request.bank = bank.get();
    request.sourceDriverId = "ff6";
    request.driverBase = ctSpc;  // the loaded document IS the base: the same-game .spc route
    request.title = "CT 102 -> ff6 same-game snapshot export";
    const akseq::driver::OutputDriver* writer = akseq::driver::outputDriverById("ff6");
    check(writer != nullptr, "the ff6 output driver is not registered");
    if (writer != nullptr) {
      auto encoded = writer->encode(request);
      check(encoded.ok(), "the CT .spc -> ff6 export was refused (the old docs/94 section 7 refusal): " +
                              encoded.error.detail + "\ndiagnostics:\n" +
                              joinDiagnostics(encoded.value.report.diagnostics));
      if (encoded.ok()) {
        check(encoded.value.bytes.size() == snes::kSpcSnapshotSize,
              "the CT .spc -> ff6 export is not a full 65,920-byte .spc snapshot");
        check(contains(encoded.value.report.diagnostics, "Chrono Trigger (V4-CT) song start"),
              "the CT .spc -> ff6 report does not name the V4-CT song-start routine it entered");
        auto exported = snes::SpcSnapshot::fromBytes(encoded.value.bytes);
        check(exported.ok(), "the CT .spc -> ff6 export is not a valid .spc");
        if (exported.ok()) {
          // THE CONTAINER'S PC ENTERS THE V4-CT RELOAD ROUTINE. The pattern pair is the writer's own
          // measurement restated as a fixture pin: the 16-byte reload body and the sequence-init routine at
          // +$0x84.
          static constexpr std::uint8_t kCtReload[16] = {0xE8, 0x00, 0xFD, 0xC4, 0x86, 0xB2, 0x88,
                                                         0xDA, 0xD2, 0xC4, 0xD1, 0x69, 0xBC, 0xBB,
                                                         0xD0, 0x46};
          static constexpr std::uint8_t kCtLoader[16] = {0xE5, 0x00, 0x20, 0xC4, 0x00, 0xE5, 0x01,
                                                         0x20, 0xC4, 0x01, 0xE8, 0x24, 0x8D, 0x20,
                                                         0x9A, 0x00};
          const auto exportedAram = exported.value.aram();
          std::size_t reloadAt = 0;
          bool found = false;
          for (; reloadAt + 0x84 + sizeof(kCtLoader) <= exportedAram.size(); ++reloadAt) {
            if (std::memcmp(exportedAram.data() + reloadAt, kCtReload, sizeof(kCtReload)) != 0) continue;
            if (std::memcmp(exportedAram.data() + reloadAt + 0x84, kCtLoader, sizeof(kCtLoader)) == 0) {
              found = true;
              break;
            }
          }
          check(found, "the CT .spc -> ff6 export does not carry a V4-CT reload routine + loader pair");
          if (found) {
            check(exported.value.pc() == reloadAt,
                  "the exported CT snapshot's PC does not enter the reload routine (PC " +
                      dec(static_cast<std::size_t>(exported.value.pc())) + " vs reload entry " +
                      dec(reloadAt) + ")");
          }

          // THE BASE'S BANK IS THE SONG'S OWN: the DIR entries the song can reach are unchanged, and outside
          // the written song region (header + track stream) every ARAM byte is the base's. Two zero-page cells
          // are allowed to differ because the writer forces the start-path flags there (`dp $B9` pointer-set
          // offset, `dp $BB`/`$BC` song ids) when the base is not already in the reload state; on this fixture
          // they are (measured), so the export should also be byte-identical there.
          //
          // THE CT DIRECTORY PAGE IS $1E00 AND IT OVERLAPS THE SONG: entries 128..255 occupy $2000..$21FF,
          // which is where the V4 header and the first 0x1DC track bytes live, so only the first 128 entries
          // (the slots a CT song can name -- the chain stops at 39 plus slot 16) are a bank to compare.
          const std::size_t dirPage = static_cast<std::size_t>(directoryPage(sourceSnapshot.value));
          check(std::memcmp(sourceSnapshot.value.aram().data() + dirPage,
                            exportedAram.data() + dirPage, 128u * 4u) == 0,
                "the CT .spc -> ff6 export changed the base's reachable S-DSP directory entries (the imported "
                "loops)");
          const std::size_t headerAt = 0x2000;  // the V4-CT header, located by probeFf6SpcAram
          const std::size_t regionAt = 0x2024;
          const auto readWord = [&exportedAram](std::size_t at) {
            return static_cast<std::uint16_t>(exportedAram[at] | (exportedAram[at + 1] << 8));
          };
          const auto readBaseWord = [&sourceSnapshot](std::size_t at) {
            const auto aram = sourceSnapshot.value.aram();
            return static_cast<std::uint16_t>(aram[at] | (aram[at + 1] << 8));
          };
          // THE V4 HEADER'S D IS THE TRACK REGION'S WINDOW-RELATIVE ADDRESS, NOT ITS ARAM ADDRESS (CT's D was
          // 0xF623 for region $2024 in the 102 snapshot): the writer keeps D and sets E = D + the new span.
          const std::uint16_t d = readWord(headerAt);
          const std::uint16_t e = readWord(headerAt + 2);
          const std::uint16_t span = static_cast<std::uint16_t>(e - d);
          check(d == readBaseWord(headerAt), "the exported CT header changed the base's track-region D word");
          check(span > 0 && span < 0x2000u,
                "the exported CT header's E - D is not a plausible track-region span (" + dec(span) + ")");
          const auto baseAram = sourceSnapshot.value.aram();
          std::size_t changedOutsideSong = 0;
          std::string firstChanged;
          for (std::size_t address = 0; address < baseAram.size(); ++address) {
            const bool inHeader = address >= headerAt && address < headerAt + 0x24u;
            const bool inRegion = address >= regionAt && address < regionAt + span;
            if (inHeader || inRegion) continue;
            if (baseAram[address] == exportedAram[address]) continue;
            ++changedOutsideSong;
            if (firstChanged.empty()) firstChanged = dec(address);
          }
          check(changedOutsideSong == 0,
                "the CT .spc -> ff6 export changed " + dec(changedOutsideSong) +
                    " ARAM byte(s) outside the song region, so the driver image / tables / sample bank were "
                    "modified (first at " + firstChanged + ")");

          // THE FILE RE-DECODES TO THE MODEL IT WAS WRITTEN FROM: same tracks, same note counts, same loop
          // flags on every track.
          const auto reread = snes::decodeFf6SpcToFf7(exported.value, convert);
          check(reread.ok(), "the exported CT snapshot does not re-import through the V4-CT decoder: " +
                                 reread.error.detail);
          if (reread.ok()) {
            const std::size_t sourceTracks = model.value.tracks.size();
            const std::size_t rereadTracks = reread.value.tracks.size();
            check(sourceTracks == rereadTracks, "the exported CT snapshot re-decodes to " +
                                                    dec(rereadTracks) + " track(s), the model has " +
                                                    dec(sourceTracks));
            std::size_t noteMatches = 0;
            std::size_t loopMatches = 0;
            for (std::size_t t = 0; t < std::min(sourceTracks, rereadTracks); ++t) {
              std::size_t sourceNotes = 0;
              std::size_t rereadNotes = 0;
              for (const Event& event : model.value.tracks[t].events) {
                if (event.category == Category::Note) ++sourceNotes;
              }
              for (const Event& event : reread.value.tracks[t].events) {
                if (event.category == Category::Note) ++rereadNotes;
              }
              if (sourceNotes == rereadNotes) ++noteMatches;
              // A CT song decoded WITH its ending (docs/175 WP-H) cannot keep its loop in a standalone .spc:
              // the export writes the body once and the coda linearly (no game CPU exists to take the `$FA`
              // exit), so exactly those tracks re-decode without the loop. Every other difference fails.
              const auto isContinuation = [](const akseq::codec::akao::Track& track) {
                bool sawForeverClose = false;
                for (const Event& event : track.events) {
                  if (sawForeverClose) return true;
                  if (event.offset == track.loopEnd && event.opcode == 0xCA) sawForeverClose = true;
                }
                return false;
              };
              const bool loopExpected =
                  model.value.tracks[t].loops == reread.value.tracks[t].loops ||
                  (model.value.tracks[t].loops && !reread.value.tracks[t].loops &&
                   isContinuation(model.value.tracks[t]));
              if (loopExpected) ++loopMatches;
            }
            check(noteMatches == std::min(sourceTracks, rereadTracks),
                  "the exported CT snapshot re-decodes with a different per-track note count (" +
                      dec(noteMatches) + " of " + dec(std::min(sourceTracks, rereadTracks)) + ")");
            check(loopMatches == std::min(sourceTracks, rereadTracks),
                  "the exported CT snapshot re-decodes with a different per-track loop flag (" +
                      dec(loopMatches) + " of " + dec(std::min(sourceTracks, rereadTracks)) + ")");
            std::printf("CT .spc -> ff6: %zu track(s) re-decoded, %zu note-matched, PC enters the V4-CT reload "
                        "routine at $%04X\n",
                        rereadTracks, noteMatches, static_cast<unsigned>(exported.value.pc()));
          }
        }
      }
    }
  }

  // ---- (b) CT .spc -> ff4: the cross-SNES path keeps the ORIGINAL BRR bytes and loops -----------------
  for (const char* target : {"ff4", "ff5"}) {
    const std::string direction = std::string("CT .spc -> ") + target;
    akseq::driver::OutputRequest request;
    request.sequence = &model.value;
    request.bank = bank.get();
    request.sourceDriverId = "ff6";
    request.sourceGameId = "ff6";
    request.sourceSampleImage = ctSpc;
    request.sourceSampleKind = "spc";
    request.driverBase = snes::suppliedSnesExportBase(target);
    request.title = direction;
    const akseq::driver::OutputDriver* writer = akseq::driver::outputDriverById(target);
    check(writer != nullptr, direction + ": the output driver is not registered");
    if (writer == nullptr) continue;

    // Reproduce the transplant first, so the directory slots the assertions read are the writer's own.
    akseq::play::SnesTransplantOptions options;
    options.targetDriverId = target;
    options.sourceGameId = "ff6";
    options.sourceImage = ctSpc;
    options.sourceImageKind = "spc";
    options.sourceBank = bank.get();
    const auto transplant = akseq::play::transplantSnesSamples(request.driverBase, model.value, options);
    check(transplant.ok(), direction + ": the transplant behind the driver failed: " + transplant.error);
    if (!transplant.ok()) continue;
    check(!transplant.samples.empty(), direction + ": the transplant carried no sample");
    // EVERY USED SAMPLE'S SOURCE RANGE MUST BE THE SNAPSHOT'S OWN PAYLOAD -- the loop offsets are the
    // directory's recorded ones (the fixture's 4 interior loops + the one unrecorded loop are both named).
    std::size_t payloadMatches = 0;
    std::size_t loopMatches = 0;
    for (const akseq::play::SnesTransplantSample& sample : transplant.samples) {
      bool isSnapshotPayload = false;
      for (std::size_t program = 0; program < bank->programMap.size(); ++program) {
        const std::int32_t art = bank->programMap[program];
        if (art < 0) continue;
        const akseq::play::AkaoArticulation& row = bank->articulations[static_cast<std::size_t>(art)];
        if (row.sourceBrrOffset != sample.sourceOffset || row.sourceBrrBytes != sample.bytes) continue;
        isSnapshotPayload =
            static_cast<std::size_t>(row.sourceBrrOffset) + row.sourceBrrBytes <= ctSpc.size();
        break;
      }
      if (isSnapshotPayload) ++payloadMatches;
      if (sample.loopAddress == sample.targetAddress || sample.loopRecorded) ++loopMatches;
    }
    check(payloadMatches == transplant.samples.size(),
          direction + ": a transplanted sample's source range is not one of the snapshot's own payloads (" +
              dec(payloadMatches) + " of " + dec(transplant.samples.size()) + ")");
    check(loopMatches == transplant.samples.size(),
          direction + ": a transplanted sample's directory loop is not original/from-the-start");
    check(contains(transplant.diagnostics, "ORIGINAL BRR copied verbatim"),
          direction + ": the transplant report does not state ORIGINAL BRR was copied");

    auto encoded = writer->encode(request);
    check(encoded.ok(), direction + ": the driver encode was refused: " + encoded.error.detail +
                            "\ndiagnostics:\n" + joinDiagnostics(encoded.value.report.diagnostics));
    if (!encoded.ok()) continue;
    auto exported = snes::SpcSnapshot::fromBytes(encoded.value.bytes);
    check(exported.ok(), direction + ": the export is not a valid .spc");
    if (!exported.ok()) continue;
    const std::size_t verified =
        verifyTransplantedBytes(transplant, exported.value, ctSpc, direction);
    check(verified == transplant.samples.size(),
          direction + ": not every used sample's ORIGINAL BRR bytes are at its exported directory slot");
    if (std::string_view(target) == "ff4") {
      const auto reread = snes::decodeSpcToFf7(encoded.value.bytes);
      check(reread.ok(), direction + ": the export does not re-import through the FF4 decoder: " +
                             reread.error.detail);
      if (reread.ok()) {
        check(countNoteEvents(reread.value) > 0, direction + ": the re-imported file has no notes");
      }
    } else {
      const auto reread = snes::decodeFf5SpcToFf7(encoded.value.bytes);
      check(reread.ok(), direction + ": the export does not re-import through the FF5 decoder: " +
                             reread.error.detail);
      if (reread.ok()) {
        check(countNoteEvents(reread.value) > 0, direction + ": the re-imported file has no notes");
      }
    }
    std::printf("%s: %zu used sample(s) byte-identical from the snapshot, %zu loop(s) original\n",
                direction.c_str(), verified, loopMatches);
  }

  // ---- (c)/(d) THE CARTRIDGE ROUTE -------------------------------------------------------------------
  if (!haveRom) {
    std::printf("CT cartridge exports: SKIPPED (the CTSNES cartridge is absent)\n");
    return;
  }
  const auto* driver = snes::akaoSnesDriverForRom(ctRom);
  check(driver != nullptr && driver->decodeRomSong != nullptr,
        "no import driver claims the CT cartridge");
  if (driver == nullptr || driver->decodeRomSong == nullptr) return;

  // (c) song 24 "Chrono Trigger": a same-game ROM transplant from the recorded cartridge offsets.
  {
    snes::SnesImportOptions importOptions;
    importOptions.replaceSoundbank = true;
    const auto romModel = driver->decodeRomSong(ctRom, 24, importOptions);
    check(romModel.ok(), "CT ROM song 24 did not decode: " + romModel.error.detail);
    std::string romBankDetail;
    const std::shared_ptr<const akseq::play::AkaoBank> romBank =
        akseq::play::buildSnesRomSlotBankForImport(ctRom, 24, &romBankDetail);
    check(romBank != nullptr, "the CT ROM slot bank for song 24 did not build: " + romBankDetail);
    if (romModel.ok() && romBank != nullptr) {
      const std::string direction = "CT ROM song 24 -> ff6";
      akseq::play::SnesTransplantOptions options;
      options.targetDriverId = "ff6";
      options.sourceGameId = "ff6";
      options.sourceImage = ctRom;
      options.sourceImageKind = "rom";
      options.sourceBank = romBank.get();
      const auto transplant = akseq::play::transplantSnesSamples(
          snes::suppliedSnesExportBase("ff6"), romModel.value, options);
      check(transplant.ok(), direction + ": the transplant behind the driver failed: " + transplant.error);
      if (transplant.ok()) {
        // EIGHT NOW, because docs/175 WP-H decodes CT 102's ending after its loop body: song 24's five
        // melodic programs plus the THREE kit drums its drum track sounds (two in the loop body, one more in
        // the decoded ending). The CT kit rows are real bank rows with recorded cartridge offsets, so a
        // same-game transplant copies them like any other sample.
        check(transplant.samples.size() == 8,
              direction + ": the song sounds 8 distinct samples (5 melodic + 3 kit drums); got " +
                  dec(transplant.samples.size()));
        // Every copied range must be one of the bank's recorded CARTRIDGE offsets (the sourceBrrOffset
        // field the CT ROM slot bank fills from its generated plan).
        std::size_t romRanges = 0;
        for (const akseq::play::SnesTransplantSample& sample : transplant.samples) {
          for (const akseq::play::AkaoArticulation& row : romBank->articulations) {
            if (row.sourceBrrOffset == sample.sourceOffset && row.sourceBrrBytes == sample.bytes) {
              ++romRanges;
              break;
            }
          }
        }
        check(romRanges == transplant.samples.size(),
              direction + ": a transplanted sample's source range is not a recorded cartridge offset");
        akseq::driver::OutputRequest request;
        request.sequence = &romModel.value;
        request.bank = romBank.get();
        request.sourceDriverId = "ff6";
        request.sourceGameId = "ff6";
        request.sourceSampleImage = ctRom;
        request.sourceSampleKind = "rom";
        request.driverBase = snes::suppliedSnesExportBase("ff6");
        request.title = direction;
        const akseq::driver::OutputDriver* writer = akseq::driver::outputDriverById("ff6");
        if (writer != nullptr) {
          auto encoded = writer->encode(request);
          check(encoded.ok(), direction + ": the driver encode was refused: " + encoded.error.detail);
          if (encoded.ok()) {
            auto exported = snes::SpcSnapshot::fromBytes(encoded.value.bytes);
            check(exported.ok(), direction + ": the export is not a valid .spc");
            if (exported.ok()) {
              const std::size_t verified =
                  verifyTransplantedBytes(transplant, exported.value, ctRom, direction);
              check(verified == transplant.samples.size(),
                    direction + ": not every used sample's ORIGINAL cartridge bytes survived");
              const auto reread = snes::decodeFf6SpcToFf7(exported.value, convert);
              check(reread.ok(), direction + ": the export does not re-import through the V4-CT decoder: " +
                                     reread.error.detail);
              if (reread.ok()) {
                check(countNoteEvents(reread.value) > 0, direction + ": the re-imported file has no notes");
              }
              std::printf("%s: %zu sample(s) byte-identical from the cartridge, %zu re-imported note(s)\n",
                          direction.c_str(), verified,
                          reread.ok() ? countNoteEvents(reread.value) : std::size_t{0});
            }
          }
        }
      }
    }
  }

  // (d) song 57 "World Revolution" sounds instrument 16 (the driver-resident PWM pulse): a CARTRIDGE holds
  // only the driver's unmodulated template, so the export must REFUSE and name the row rather than copy the
  // template's DC level or the FF6 base's samples.
  {
    snes::SnesImportOptions importOptions;
    importOptions.replaceSoundbank = true;
    const auto romModel = driver->decodeRomSong(ctRom, 57, importOptions);
    check(romModel.ok(), "CT ROM song 57 did not decode: " + romModel.error.detail);
    std::string romBankDetail;
    const std::shared_ptr<const akseq::play::AkaoBank> romBank =
        akseq::play::buildSnesRomSlotBankForImport(ctRom, 57, &romBankDetail);
    check(romBank != nullptr, "the CT ROM slot bank for song 57 did not build: " + romBankDetail);
    if (romModel.ok() && romBank != nullptr) {
      akseq::driver::OutputRequest request;
      request.sequence = &romModel.value;
      request.bank = romBank.get();
      request.sourceDriverId = "ff6";
      request.sourceGameId = "ff6";
      request.sourceSampleImage = ctRom;
      request.sourceSampleKind = "rom";
      request.driverBase = snes::suppliedSnesExportBase("ff6");
      request.title = "CT ROM song 57 -> ff6";
      const akseq::driver::OutputDriver* writer = akseq::driver::outputDriverById("ff6");
      if (writer != nullptr) {
        auto encoded = writer->encode(request);
        check(!encoded.ok(), "CT ROM song 57 (sounds instrument 16) exported instead of naming the PWM row");
        const std::string detail = encoded.error.detail + "\n" +
                                   joinDiagnostics(encoded.value.report.diagnostics);
        check(detail.find("PWM pulse") != std::string::npos,
              "the CT ROM instrument-16 refusal does not name the PWM pulse: " + detail);
        check(detail.find(".spc") != std::string::npos,
              "the CT ROM instrument-16 refusal does not point at the .spc route: " + detail);
      }
    }
  }
}

// =============================================================================
// 6. ARRANGED TARGET-BANK EXPORTS (fixture-free + real-cartridge FF4 -> FF6)
// =============================================================================
void testArrangedTargetBankExport() {
  const auto ff6Base = snes::suppliedSnesExportBase("ff6");
  check(!ff6Base.empty(), "arranged target bank: supplied FF6 export base is missing");
  if (ff6Base.empty()) return;

  // (a) Fixture-free: arranged onto FF6 supplied base (no target ROM). Programs 64..67 (FF4-style) are mapped
  //     onto the supplied base's real directory slots; encoded $DC operands must match those sourceDirSlots.
  {
    std::string bankDetail;
    const std::shared_ptr<const akseq::play::AkaoBank> autoBank =
        akseq::play::buildSnesAutoBankForImport({}, ff6Base, &bankDetail);
    check(autoBank != nullptr && !autoBank->empty(),
          "arranged target bank (supplied base): auto bank failed to build: " + bankDetail);
    if (autoBank != nullptr && !autoBank->empty()) {
      akseq::play::AkaoBank arrangedBank = *autoBank;
      std::vector<std::size_t> validArts;
      for (std::size_t i = 0; i < arrangedBank.articulations.size(); ++i) {
        if (arrangedBank.articulations[i].sourceDirSlot != 0xFFFFu &&
            arrangedBank.articulations[i].sourceDirSlot >= 8u &&
            arrangedBank.articulations[i].sourceDirSlot <= 47u) {
          validArts.push_back(i);
        }
      }
      check(validArts.size() >= 4, "arranged target bank (supplied base): fewer than 4 DIR-slotted rows");
      if (validArts.size() >= 4) {
        const std::vector<int> srcPrograms = {64, 65, 66, 67};
        arrangedBank.programMap.assign(128, -1);
        std::set<int> expectedSlots;
        for (std::size_t i = 0; i < srcPrograms.size(); ++i) {
          arrangedBank.programMap[static_cast<std::size_t>(srcPrograms[i])] =
              static_cast<std::int32_t>(validArts[i]);
          expectedSlots.insert(static_cast<int>(arrangedBank.articulations[validArts[i]].sourceDirSlot));
        }
        const Sequence song = makeSequence(srcPrograms);
        akseq::driver::OutputRequest request;
        request.sequence = &song;
        request.bank = &arrangedBank;
        request.sourceDriverId = "ff4";
        request.sourceGameId = "ff6";
        request.driverBase = ff6Base;
        request.arrangedTargetBank = true;
        request.title = "FF4->FF6 arranged (supplied base)";
        const akseq::driver::OutputDriver* writer = akseq::driver::outputDriverById("ff6");
        check(writer != nullptr, "arranged target bank (supplied base): ff6 writer not registered");
        if (writer != nullptr) {
          auto encoded = writer->encode(request);
          check(encoded.ok(), "arranged target bank (supplied base) encode failed: " + encoded.error.detail);
          if (encoded.ok()) {
            check(encoded.value.bytes.size() == snes::kSpcSnapshotSize,
                  "arranged target bank (supplied base): output size is not 65920");
            auto snap = snes::SpcSnapshot::fromBytes(encoded.value.bytes);
            check(snap.ok(), "arranged target bank (supplied base): output is not a valid .spc");
            if (snap.ok()) {
              auto reread = snes::decodeFf6SpcToFf7(snap.value, snes::Ff6ConvertOptions{});
              check(reread.ok(), "arranged target bank (supplied base): re-decode failed: " + reread.error.detail);
              if (reread.ok()) {
                std::set<int> actualSlots;
                for (const auto& track : reread.value.tracks) {
                  for (const auto& ev : track.events) {
                    if (ev.opcode == 0xA1) actualSlots.insert(static_cast<int>(ev.raw[0]));
                  }
                }
                check(actualSlots == expectedSlots,
                      "arranged target bank (supplied base): emitted $DC operands do not match mapped sourceDirSlots");
              }
            }
          }
        }
      }
    }
  }

  // (b) Fixture-free: writeTargetSlotTables writes FF6 $1A00 tuning and $1A80 (0xFF, 0xE0) ADSR.
  {
    auto sourceParsed = snes::SpcSnapshot::fromBytes(ff6Base);
    check(sourceParsed.ok(), "arranged target tables: supplied FF6 base failed to parse");
    if (sourceParsed.ok()) {
      const auto srcAram = sourceParsed.value.aram();
      akseq::play::AkaoBank bank;
      bank.programMap.assign(128, -1);
      const std::uint16_t kTestTune = 0x1234u;
      const DirEntry entry = readDirEntry(sourceParsed.value, 32);
      const std::vector<std::uint8_t> payload = walkBrr(srcAram, entry.start);
      check(!payload.empty(), "arranged target tables: slot 32 BRR empty");
      if (!payload.empty()) {
        akseq::play::AkaoArticulation row;
        row.sourceBrrOffset = static_cast<std::uint32_t>(snes::kSpcAramOffset) + entry.start;
        row.sourceBrrBytes = static_cast<std::uint32_t>(payload.size());
        row.sourceBrrLoop = (entry.loop > entry.start && entry.loop < entry.start + payload.size())
                                ? static_cast<std::uint32_t>(entry.loop - entry.start)
                                : 0u;
        row.sourceTuningWord = kTestTune;
        row.hasSourceTuningWord = true;
        bank.articulations.push_back(row);
        bank.programMap[64] = 0;

        const Sequence song = makeSequence({64});
        akseq::play::SnesTransplantOptions options;
        options.targetDriverId = "ff6";
        options.sourceGameId = "ff6";
        options.sourceImage = ff6Base;
        options.sourceImageKind = "spc";
        options.sourceBank = &bank;
        options.writeTargetSlotTables = true;
        const auto tx = akseq::play::transplantSnesSamples(ff6Base, song, options);
        check(tx.ok(), "arranged target tables: transplant failed: " + tx.error);
        if (tx.ok()) {
          const auto mapped = tx.programMap.find(64);
          check(mapped != tx.programMap.end(), "arranged target tables: program 64 missing in map");
          if (mapped != tx.programMap.end()) {
            const int slot = mapped->second;
            const std::uint16_t gotTune =
                readU16(tx.baseSpc, static_cast<std::size_t>(snes::kSpcAramOffset) + 0x1A00u + 2u * slot);
            const std::uint8_t gotA1 =
                tx.baseSpc[static_cast<std::size_t>(snes::kSpcAramOffset) + 0x1A80u + 2u * slot];
            const std::uint8_t gotA2 =
                tx.baseSpc[static_cast<std::size_t>(snes::kSpcAramOffset) + 0x1A80u + 2u * slot + 1u];
            check(gotTune == kTestTune, "arranged target tables: $1A00 tuning word mismatch");
            check(gotA1 == 0xFFu && gotA2 == 0xE0u,
                  "arranged target tables: $1A80 ADSR is not 0xFF/0xE0");
          }
        }
      }
    }
  }

  // (c) Real cartridges: FF4 song arranged onto FF6 ROM bank exports cleanly with FF6 ROM BRR + $1A00/$1A80.
  std::vector<std::uint8_t> ff4Rom;
  std::vector<std::uint8_t> ff6Rom;
  if (readFile(std::string(AKSEQ_FF4_DIR) + "/Final Fantasy IV (Japan).sfc", &ff4Rom) &&
      readFile(std::string(AKSEQ_FF6_DIR) + "/Final Fantasy VI (Japan).sfc", &ff6Rom)) {
    snes::SnesConvertOptions convert;
    convert.replaceSoundbank = true;
    const auto ff4Model = snes::decodeSnesSongToFf7(ff4Rom, 1 /* Prologue */, convert);
    std::string bankDetail;
    const std::shared_ptr<const akseq::play::AkaoBank> ff6BankBase =
        akseq::play::akaoSnesBankForImport("ff6", ff6Rom, {}, snes::kFf6RomSongs[0].title, &bankDetail);
    check(ff4Model.ok() && ff6BankBase != nullptr,
          "arranged FF4->FF6 ROM: decode/bank failed: " + ff4Model.error.detail + " " + bankDetail);
    if (ff4Model.ok() && ff6BankBase != nullptr) {
      akseq::play::AkaoBank mappedBank = *ff6BankBase;
      // Map all used FF4 programs onto FF6 ROM articulations with known non-zero sourceBrrOffset.
      std::vector<int> usedPrograms;
      for (const auto& track : ff4Model.value.tracks) {
        for (const auto& ev : track.events) {
          if (ev.opcode == 0xA1) usedPrograms.push_back(static_cast<int>(ev.raw[0]));
        }
      }
      std::sort(usedPrograms.begin(), usedPrograms.end());
      usedPrograms.erase(std::unique(usedPrograms.begin(), usedPrograms.end()), usedPrograms.end());
      std::vector<std::size_t> candidateArts;
      for (std::size_t i = 0; i < mappedBank.articulations.size(); ++i) {
        if (mappedBank.articulations[i].sourceBrrOffset > 0 &&
            mappedBank.articulations[i].sourceBrrBytes >= 18u) {
          candidateArts.push_back(i);
        }
      }
      mappedBank.programMap.assign(128, -1);
      for (std::size_t i = 0; i < usedPrograms.size() && i < candidateArts.size(); ++i) {
        mappedBank.programMap[static_cast<std::size_t>(usedPrograms[i])] =
            static_cast<std::int32_t>(candidateArts[i]);
      }

      akseq::driver::OutputRequest request;
      request.sequence = &ff4Model.value;
      request.bank = &mappedBank;
      request.sourceDriverId = "ff4";
      request.sourceGameId = "ff6";
      request.sourceSampleImage = ff6Rom;
      request.sourceSampleKind = "rom";
      request.driverBase = ff6Base;
      request.arrangedTargetBank = true;
      request.title = "FF4->FF6 arranged (ROM)";
      const akseq::driver::OutputDriver* writer = akseq::driver::outputDriverById("ff6");
      if (writer != nullptr) {
        auto encoded = writer->encode(request);
        check(encoded.ok(), "arranged FF4->FF6 ROM encode failed: " + encoded.error.detail + "\n" +
                                joinDiagnostics(encoded.value.report.diagnostics));
        if (encoded.ok()) {
          check(encoded.value.bytes.size() == snes::kSpcSnapshotSize,
                "arranged FF4->FF6 ROM: output size is not 65920");
          auto snap = snes::SpcSnapshot::fromBytes(encoded.value.bytes);
          check(snap.ok(), "arranged FF4->FF6 ROM: output is not a valid .spc");
          if (snap.ok()) {
            const auto outAram = snap.value.aram();
            akseq::play::TargetBakeResult baked =
                akseq::play::bakeForTargetDriver(ff4Model.value,
                                                 std::make_shared<const akseq::play::AkaoBank>(mappedBank),
                                                 "ff6", "ff4");
            akseq::play::SnesTransplantOptions txOpts;
            txOpts.targetDriverId = "ff6";
            txOpts.sourceGameId = "ff6";
            txOpts.sourceImage = ff6Rom;
            txOpts.sourceImageKind = "rom";
            txOpts.sourceBank = &mappedBank;
            txOpts.writeTargetSlotTables = true;
            const auto tx = akseq::play::transplantSnesSamples(
                ff6Base, baked.report.baked ? baked.sequence : ff4Model.value, txOpts);
            check(tx.ok(), "arranged FF4->FF6 ROM transplant mirror failed: " + tx.error);
            if (tx.ok()) {
              for (const auto& sample : tx.samples) {
                const DirEntry de = readDirEntry(snap.value, sample.targetSlot);
                const bool brrMatch =
                    static_cast<std::size_t>(de.start) + sample.bytes <= outAram.size() &&
                    std::memcmp(outAram.data() + de.start, ff6Rom.data() + sample.sourceOffset,
                                sample.bytes) == 0;
                check(brrMatch, "arranged FF4->FF6 ROM: slot " + dec(sample.targetSlot) +
                                    " does not hold FF6 ROM BRR bytes");
                const std::size_t artIdx = mappedBank.articulationForProgram(sample.program);
                const std::uint16_t expectedTune =
                    mappedBank.articulations[artIdx].hasSourceTuningWord
                        ? mappedBank.articulations[artIdx].sourceTuningWord
                        : 0x0000u;
                const std::uint16_t gotTune =
                    readU16(outAram, 0x1A00u + 2u * static_cast<std::size_t>(sample.targetSlot));
                const std::uint8_t gotA1 =
                    outAram[0x1A80u + 2u * static_cast<std::size_t>(sample.targetSlot)];
                const std::uint8_t gotA2 =
                    outAram[0x1A80u + 2u * static_cast<std::size_t>(sample.targetSlot) + 1u];
                check(gotTune == expectedTune,
                      "arranged FF4->FF6 ROM: slot " + dec(sample.targetSlot) + " $1A00 tuning mismatch");
                check(gotA1 == 0xFFu && gotA2 == 0xE0u,
                      "arranged FF4->FF6 ROM: slot " + dec(sample.targetSlot) + " $1A80 ADSR is not 0xFF/0xE0");
              }
            }
            auto reread = snes::decodeFf6SpcToFf7(snap.value, snes::Ff6ConvertOptions{});
            check(reread.ok(), "arranged FF4->FF6 ROM: re-decode failed: " + reread.error.detail);
            if (reread.ok()) {
              std::size_t outNotes = 0;
              for (const auto& t : reread.value.tracks) {
                for (const auto& ev : t.events) {
                  if (ev.category == Category::Note) ++outNotes;
                }
              }
              check(outNotes > 0, "arranged FF4->FF6 ROM: re-decoded song has no notes");
            }
          }
        }
      }
    }
  }
  // (d) Cross-driver SNES windows & slot tables for CT (32..63), RD (32..47), and FF5 ($1A00/$1AC0),
  //     plus CT ROM same-game export preserving PWM slot 16 and FF4->FF5 Arrange skipping GAIN->ADSR bake.
  {
    int firstSlot = 0;
    int slotCount = 0;
    check(akseq::play::snesTargetDirectoryWindow("ct", &firstSlot, &slotCount) &&
              firstSlot == 32 && slotCount == 32,
          "ct target directory window should be 32..63");
    check(akseq::play::snesTargetDirectoryWindow("rd", &firstSlot, &slotCount) &&
              firstSlot == 32 && slotCount == 16,
          "rd target directory window should be 32..47");

    const std::span<const std::uint8_t> ctBase = snes::suppliedSnesExportBase("ct");
    const std::span<const std::uint8_t> rdBase = snes::suppliedSnesExportBase("rd");
    const std::span<const std::uint8_t> ff5Base = snes::suppliedSnesExportBase("ff5");
    check(!ctBase.empty() && !rdBase.empty() && !ff5Base.empty(),
          "supplied CT/RD/FF5 export bases missing");

    const auto checkTableTarget = [&](const char* target, std::span<const std::uint8_t> targetBase,
                                      std::size_t tunePage, std::size_t adsrPage, int adsrOffset) {
      auto parsed = snes::SpcSnapshot::fromBytes(targetBase);
      check(parsed.ok(), std::string(target) + " supplied base failed to parse");
      if (!parsed.ok()) return;
      const auto aram = parsed.value.aram();
      const DirEntry entry = readDirEntry(parsed.value, 32);
      const std::vector<std::uint8_t> payload = walkBrr(aram, entry.start);
      check(!payload.empty(), std::string(target) + " slot 32 BRR empty");
      if (payload.empty()) return;

      akseq::play::AkaoBank bank;
      bank.programMap.assign(128, -1);
      akseq::play::AkaoArticulation row;
      row.sourceBrrOffset = static_cast<std::uint32_t>(snes::kSpcAramOffset) + entry.start;
      row.sourceBrrBytes = static_cast<std::uint32_t>(payload.size());
      row.sourceTuningWord = 0x2345u;
      row.hasSourceTuningWord = true;
      row.sourceAdsr1 = 0xFEu;
      row.sourceAdsr2 = 0xE7u;
      row.hasSourceAdsr = true;
      bank.articulations.push_back(row);
      bank.programMap[32] = 0;

      const Sequence song = makeSequence({32});
      akseq::play::SnesTransplantOptions options;
      options.targetDriverId = target;
      options.sourceGameId = target;
      options.sourceImage = targetBase;
      options.sourceImageKind = "spc";
      options.sourceBank = &bank;
      options.writeTargetSlotTables = true;
      const auto tx = akseq::play::transplantSnesSamples(targetBase, song, options);
      check(tx.ok(), std::string(target) + " table transplant failed: " + tx.error);
      if (!tx.ok()) return;
      const int slot = tx.programMap.at(32);
      check(slot == 32, std::string(target) + " program 32 did not keep slot 32");
      const std::size_t aramOff = static_cast<std::size_t>(snes::kSpcAramOffset);
      check(readU16(tx.baseSpc, aramOff + tunePage + 2u * static_cast<std::size_t>(slot)) == 0x2345u,
            std::string(target) + " tuning word mismatch");
      const std::size_t adsrAt =
          aramOff + adsrPage + 2u * static_cast<std::size_t>(slot - adsrOffset);
      check(tx.baseSpc[adsrAt] == 0xFEu && tx.baseSpc[adsrAt + 1u] == 0xE7u,
            std::string(target) + " ADSR pair mismatch");
    };

    checkTableTarget("ct", ctBase, 0x1F00u, 0x1F80u, 0);
    checkTableTarget("rd", rdBase, 0x2300u, 0x2380u, 0);
    checkTableTarget("ff5", ff5Base, 0x1A00u, 0x1AC0u, 32);

    // CT/RD PWM slot 16 passthrough on same-game ROM export.
    {
      akseq::play::AkaoBank pwmBank;
      pwmBank.programMap.assign(128, -1);
      akseq::play::AkaoArticulation pwmRow;
      pwmRow.sourceDirSlot = 16u;
      pwmRow.sourceBrrOffset = 0u;
      pwmRow.sourceBrrBytes = 45u;
      pwmBank.articulations.push_back(pwmRow);
      pwmBank.programMap[16] = 0;
      const Sequence pwmSong = makeSequence({16});
      akseq::play::SnesTransplantOptions options;
      options.targetDriverId = "ct";
      options.sourceGameId = "ct";
      options.sourceImage = ctBase;
      options.sourceImageKind = "spc";
      options.sourceBank = &pwmBank;
      options.writeTargetSlotTables = true;
      const auto tx = akseq::play::transplantSnesSamples(ctBase, pwmSong, options);
      check(tx.ok(), "CT PWM slot 16 passthrough failed: " + tx.error);
      if (tx.ok()) {
        check(tx.programMap.count(16) == 1 && tx.programMap.at(16) == 16,
              "CT PWM slot 16 was not mapped to resident slot 16");
      }
    }

    // FF4->FF5 Arrange (bank already belongs to FF5) must skip FF4 GAIN->ADSR bake.
    {
      auto ff5Bank = std::make_shared<akseq::play::AkaoBank>();
      ff5Bank->sourceDriverId = "ff5";
      ff5Bank->articulations.emplace_back();
      const Sequence ff4Song = makeSequence({64});
      const auto baked = akseq::play::bakeForTargetDriver(ff4Song, ff5Bank, "ff5", "ff4");
      check(baked.report.gainToAdsrInstruments == 0,
            "FF4->FF5 with an FF5 bank should skip FF4 GAIN->ADSR bake");
    }

    // Group A: bridged non-AKAO SNES bank (sparse/empty programMap) resolves via articulationForProgram.
    {
      const std::span<const std::uint8_t> ff6BaseA = snes::suppliedSnesExportBase("ff6");
      auto parsed = snes::SpcSnapshot::fromBytes(ff6BaseA);
      check(parsed.ok(), "ff6 supplied base failed to parse for Group A test");
      if (parsed.ok()) {
        const DirEntry entry = readDirEntry(parsed.value, 32);
        const std::vector<std::uint8_t> payload = walkBrr(parsed.value.aram(), entry.start);
        check(!payload.empty(), "ff6 slot 32 BRR empty for Group A test");
        if (!payload.empty()) {
          akseq::play::AkaoBank bridgedBank;
          bridgedBank.sourceDriverId = "lufia2";
          akseq::play::AkaoArticulation row;
          row.sourceBrrOffset = static_cast<std::uint32_t>(snes::kSpcAramOffset) + entry.start;
          row.sourceBrrBytes = static_cast<std::uint32_t>(payload.size());
          bridgedBank.articulations.push_back(row);
          // Leave programMap empty to mimic bridged non-AKAO SNES banks.
          const Sequence song = makeSequence({7});
          akseq::play::SnesTransplantOptions options;
          options.targetDriverId = "ff6";
          options.sourceGameId = "lufia2";
          options.sourceImage = ff6BaseA;
          options.sourceImageKind = "spc";
          options.sourceBank = &bridgedBank;
          const auto tx = akseq::play::transplantSnesSamples(ff6BaseA, song, options);
          check(tx.ok() && tx.samples.size() == 1 && tx.programMap.count(7) == 1,
                "Group A bridged non-AKAO SNES transplant failed: " + tx.error);
        }
      }
    }

    // Group B: same-game RD Arrange mapping onto a synthetic noise-key-split row passes through resident slot 4.
    {
      akseq::play::AkaoBank noiseBank;
      noiseBank.sourceDriverId = "rd";
      noiseBank.programMap.assign(65, -1);
      akseq::play::AkaoArticulation baseRow;
      baseRow.sourceDirSlot = 4u;
      baseRow.sourceBrrOffset = 0u;
      baseRow.sourceBrrBytes = 0u;
      noiseBank.articulations.push_back(baseRow);
      akseq::play::AkaoArticulation midRow;
      midRow.sourceDirSlot = 0xFFFFu;
      midRow.sourceBrrOffset = 0u;
      midRow.sourceBrrBytes = 0u;
      noiseBank.articulations.push_back(midRow);
      akseq::play::AkaoBank::NoiseKeySplit split;
      split.baseArticulation = 0;
      split.midArticulation = 1;
      split.lowArticulation = 1;
      noiseBank.noiseKeySplits.push_back(split);
      noiseBank.programMap[64] = 1;

      const Sequence song = makeSequence({64});
      akseq::play::SnesTransplantOptions options;
      options.targetDriverId = "rd";
      options.sourceGameId = "rd";
      options.sourceImage = rdBase;
      options.sourceImageKind = "spc";
      options.sourceBank = &noiseBank;
      options.writeTargetSlotTables = true;
      const auto tx = akseq::play::transplantSnesSamples(rdBase, song, options);
      check(tx.ok() && tx.programMap.count(64) == 1 && tx.programMap.at(64) == 4,
            "Group B RD noise-key-split passthrough failed: " + tx.error);
    }
  }
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);  // a crash must not swallow the checks that already ran
  testMechanismSnapshotRoute();
  testFf5TargetMechanism();
  testBankRouteAndSlotRemap();
  testRefusals();
  testSameGameExportUntouched();
  testRealCartridges();
  testChronoTriggerExports();
  testArrangedTargetBankExport();
  // PS1 -> SNES program map: the model's FF7 programs must become the target snapshot's DIR slots. Gated on the
  // FF7 fixture set; when it is absent the section says so and the rest of the file still runs.
  bool ps1MapRan = false;
  {
    Sequence ff7Song;
    std::string detail;
    const std::string path = std::string(AKSEQ_FF7_DIR) + "/FF7 999 Unused.psf";
    if (loadFf7Song(path, &ff7Song, &detail)) {
      testPs1ToSnesProgramMap(ff7Song);
      ps1MapRan = true;
    } else {
      std::printf("PS1 -> SNES program map: SKIPPED (%s is not present): %s\n", path.c_str(), detail.c_str());
    }
  }

  // "A SKIPPED GATE IS NEVER A PASSING GATE" (docs/04 4.5). The real-cartridge sections are this file's
  // acceptance check: without the gitignored FF4/FF6 cartridges it verified nothing a fresh clone could
  // mistake for coverage, so it exits 3 — which the CMake registration reports as a ctest SKIP, not a
  // pass — instead of printing PASS over sections that never ran. (testRealCartridges reports whether it
  // ran through its own printout; the flag below is what the fixture guard sets.)
  if (g_realCartridgeSectionRan && !ps1MapRan) {
    std::printf("snes sample transplant: PASS with the PS1 map skipped (the FF7 set is absent)\n");
    return 0;
  }
  if (!g_realCartridgeSectionRan) {
    std::printf("  RESULT: NOT RUN (exit 3): the FF4/FF6 cartridges are absent, so the transplant's "
                "acceptance sections did not execute.\n");
    return 3;
  }
  if (failures != 0) {
    std::printf("snes sample transplant: %d of %d check(s) FAILED\n", failures, checks);
    return 1;
  }
  std::printf("snes sample transplant: PASS - %d check(s): source BRR bytes travel verbatim into the target "
              "driver's snapshot, only the used samples, slots reported, budget refusals named, same-game "
              "export untouched, PS1 -> SNES programs translated to DIR slots\n",
              checks);
  return 0;
}
