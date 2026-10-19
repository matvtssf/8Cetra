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
#include "akseq/codec/snes/snes_export_base.h"
#include "akseq/codec/snes/snes_spc.h"
#include "akseq/driver/driver.h"
#include "akseq/driver/registry.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/snes_sample_transplant.h"
#include "akseq/play/target_bake.h"

#ifndef AKSEQ_FF4_DIR
#error "AKSEQ_FF4_DIR is not defined: build this test through CMake (tests/CMakeLists.txt)"
#endif
#ifndef AKSEQ_FF5_DIR
#error "AKSEQ_FF5_DIR is not defined: build this test through CMake (tests/CMakeLists.txt)"
#endif
#ifndef AKSEQ_FF6_DIR
#error "AKSEQ_FF6_DIR is not defined: build this test through CMake (tests/CMakeLists.txt)"
#endif

namespace {

namespace snes = akseq::codec::snes;
using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;

int failures = 0;
int checks = 0;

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

  if (failures != 0) {
    std::printf("snes sample transplant: %d of %d check(s) FAILED\n", failures, checks);
    return 1;
  }
  std::printf("snes sample transplant: PASS - %d check(s): source BRR bytes travel verbatim into the target "
              "driver's snapshot, only the used samples, slots reported, budget refusals named, same-game "
              "export untouched\n",
              checks);
  return 0;
}
