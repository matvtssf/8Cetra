// Akao Sequencer - Radical Dreamers (SNES, 1996) read FROM THE CARTRIDGE. See the header for the layout
// and for what is deliberately not claimed; this file is the measurement turned into code.
//
// The numbers are NOT typed here: they come from `rd_rom_songs_generated.h`, which
// `tools/make_rd_rom_songs.py` derives from the cartridge and cross-checks against the 24 `RDSNES/`
// snapshots. Every read below goes back to the same file offsets the generator measured, so a check that
// fails on a modified image fails by name rather than by misreading bytes.
#include "akseq/codec/snes/akao_snes_rd_rom.h"

#include "akseq/codec/snes/akao_snes_v1.h"      // kSpcAramOffset / kSpcDspOffset / kSpcDspSize
#include "akseq/codec/snes/ff6_spc_encode.h"    // decodeFf6AramSongToFf7: the one V4/BSGAME walk

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace akseq::codec::snes {
namespace {

constexpr std::size_t kAramBytes = 0x10000;
// A complete .spc: 0x100 header + 64 KiB ARAM + 0x80 DSP registers. `loadSpc` accepts exactly this.
constexpr std::size_t kRdSpcTotalBytes = kSpcDspOffset + kSpcDspSize;

// The two fields a fabricated SFX header carries. They are synthetic on purpose: the BSGAME decoder
// resolves a track as `$2424 + ((pointer - base) & 0xFFFF)`, so base == pointer == $2424 makes the stream
// the first track of a one-track song, and end == base + length makes every other pointer NULL.
constexpr std::uint16_t kRdFabricatedRegion = kRdRomTrackRegionAramBase;

[[nodiscard]] std::uint16_t readU16(std::span<const std::uint8_t> bytes, std::size_t at) noexcept {
  return static_cast<std::uint16_t>(bytes[at] | (static_cast<std::uint16_t>(bytes[at + 1]) << 8));
}

void putU16(std::span<std::uint8_t> bytes, std::size_t at, std::uint16_t value) noexcept {
  bytes[at] = static_cast<std::uint8_t>(value & 0xFF);
  bytes[at + 1] = static_cast<std::uint8_t>(value >> 8);
}

std::string hexValue(std::uint32_t value, int digits) {
  char buffer[16];
  std::snprintf(buffer, sizeof buffer, "0x%0*X", digits, static_cast<unsigned>(value));
  return std::string(buffer);
}

std::string hexAram(std::uint16_t value) {
  char buffer[8];
  std::snprintf(buffer, sizeof buffer, "$%04X", static_cast<unsigned>(value));
  return std::string(buffer);
}

// THE COPIER-HEADER RULE, the same one the FF4/FF5/FF6 paths apply: a 512-byte copier header makes the
// file size 512 mod 1024, and every measured offset assumes a headerless image.
[[nodiscard]] std::span<const std::uint8_t> cleanImage(std::span<const std::uint8_t> rom) noexcept {
  if (rom.size() % 1024 == 512 && rom.size() > 512) return rom.subspan(512);
  return rom;
}

// Every occurrence of `needle`, so a probe can REQUIRE exactly one: a fingerprint that occurs twice is not
// a fingerprint.
[[nodiscard]] std::vector<std::size_t> findOccurrences(std::span<const std::uint8_t> hay,
                                                       std::span<const std::uint8_t> needle) {
  std::vector<std::size_t> hits;
  if (needle.empty() || hay.size() < needle.size()) return hits;
  std::size_t at = 0;
  while (at + needle.size() <= hay.size()) {
    const auto found = std::search(hay.begin() + static_cast<std::ptrdiff_t>(at), hay.end(),
                                   needle.begin(), needle.end());
    if (found == hay.end()) break;
    const std::size_t offset = static_cast<std::size_t>(found - hay.begin());
    hits.push_back(offset);
    at = offset + 1;
  }
  return hits;
}

template <std::size_t N>
[[nodiscard]] std::vector<std::size_t> findOccurrences(std::span<const std::uint8_t> hay,
                                                       const std::array<std::uint8_t, N>& needle) {
  return findOccurrences(hay, std::span<const std::uint8_t>(needle.data(), needle.size()));
}

// WHAT ONE RECORD IS, read from the image and validated by the format's own arithmetic.
struct Record {
  std::uint32_t start = 0;      // the u16 length word
  std::uint16_t length = 0;     // 0x24 + span
  std::uint16_t romBase = 0;    // the header's first field (D)
  std::uint16_t endAddr = 0;    // the header's second field (E)
  std::array<std::uint16_t, 8> trackPointers{};
};

// Returns an empty string when `start` holds a valid record, otherwise one sentence saying what is wrong.
[[nodiscard]] std::string readRecord(std::span<const std::uint8_t> rom, std::uint32_t start,
                                     Record* out) {
  constexpr std::uint32_t kHeaderBytes = kRdRomSongRecordHeaderBytes;
  constexpr std::uint32_t kLengthBytes = kRdRomSongRecordLengthBytes;
  if (start + kLengthBytes + kHeaderBytes > rom.size()) {
    return "the record at ROM " + hexValue(start, 6) + " runs past the end of the image";
  }
  const std::uint16_t length = readU16(rom, start);
  if (length < kHeaderBytes || length > 0x8000) {
    return "the record at ROM " + hexValue(start, 6) + " has a length word of " +
           hexValue(length, 4) + ", which is not 0x24 + span";
  }
  const std::uint32_t header = start + kLengthBytes;
  const std::uint16_t romBase = readU16(rom, header);
  const std::uint16_t endAddr = readU16(rom, header + 2);
  if (endAddr <= romBase) {
    return "the record at ROM " + hexValue(start, 6) + " has E <= D (" + hexAram(romBase) + ", " +
           hexAram(endAddr) + ")";
  }
  const std::uint32_t span = static_cast<std::uint32_t>(endAddr) - romBase;
  if (span != static_cast<std::uint32_t>(length) - kHeaderBytes) {
    return "the record at ROM " + hexValue(start, 6) + " says length " + hexValue(length, 4) +
           " but its header says span " + hexValue(span, 4);
  }
  std::array<std::uint16_t, 8> pointers{};
  for (std::size_t t = 0; t < pointers.size(); ++t) {
    pointers[t] = readU16(rom, header + 4 + 2 * t);
    if (pointers[t] < romBase || pointers[t] > endAddr) {
      return "track " + std::to_string(t) + " of the record at ROM " + hexValue(start, 6) +
             " points outside its own region (" + hexAram(pointers[t]) + ")";
    }
  }
  if (pointers[0] != romBase) {
    return "the record at ROM " + hexValue(start, 6) +
           ": the first track pointer is not the region base (the format's own invariant)";
  }
  const std::uint32_t region = header + kHeaderBytes;
  if (region != kRdRomSongBankRomBase + static_cast<std::uint32_t>(romBase)) {
    return "the record at ROM " + hexValue(start, 6) + ": its region is not bank $CF + romBase";
  }
  if (region + span > rom.size()) {
    return "the record at ROM " + hexValue(start, 6) + " runs past the end of the image";
  }
  if (out != nullptr) {
    out->start = start;
    out->length = length;
    out->romBase = romBase;
    out->endAddr = endAddr;
    out->trackPointers = pointers;
  }
  return {};
}

// The record a game song id names, or 0 when the table entry is unusable. Kept separate so the song list,
// the synthesis and the SFX path all resolve a song id the same way.
[[nodiscard]] std::uint32_t recordStartFor(std::span<const std::uint8_t> rom, std::size_t songTableRom,
                                           int recordIndex) {
  if (recordIndex < 0 || static_cast<std::size_t>(recordIndex) >= kRdRomSongCount) return 0;
  const std::size_t entry =
      songTableRom + static_cast<std::size_t>(recordIndex) * kRdRomSongTableEntryBytes;
  if (entry + kRdRomSongTableEntryBytes > rom.size()) return 0;
  const std::uint16_t offset = readU16(rom, entry);
  if (rom[entry + 2] != kRdRomSongTableBank) return 0;
  return kRdRomSongBankRomBase + offset;
}

// THE INTERNAL TITLE, read as a FACT about the image. It is the Demiforce patch's title, so the probe must
// never test it - documented here because a reader will wonder why it is read at all.
[[nodiscard]] std::string internalTitle(std::span<const std::uint8_t> rom) {
  constexpr std::size_t kHiRomHeader = 0xFFC0;
  constexpr std::size_t kTitleBytes = 21;
  if (rom.size() < kHiRomHeader + kTitleBytes) return {};
  std::string title;
  for (std::size_t i = 0; i < kTitleBytes; ++i) {
    const std::uint8_t c = rom[kHiRomHeader + i];
    if (c == 0) break;
    title.push_back(c >= 32 && c < 127 ? static_cast<char>(c) : ' ');
  }
  while (!title.empty() && title.back() == ' ') title.pop_back();
  return title;
}

// --- the sound-effect bank ----------------------------------------------------------------------

struct SfxSlot {
  bool present = false;
  std::uint16_t streamAram = 0;
  std::uint32_t streamRom = 0;
};

[[nodiscard]] bool inSfxBank(std::uint16_t address) noexcept {
  return address >= kRdRomSfxBankAram &&
         static_cast<std::uint32_t>(address) <
             static_cast<std::uint32_t>(kRdRomSfxBankAram) + kRdRomSfxBankBytes;
}

// WHAT THE SFX BANK'S OWN LENGTH WORD AND POINTER TABLE SAY, read from the cartridge. The bank is resident
// (uploaded at boot), so this is ROM data and needs no snapshot.
struct SfxBank {
  bool valid = false;
  std::vector<SfxSlot> slots;
  std::string reason;
};

[[nodiscard]] SfxBank readSfxBank(std::span<const std::uint8_t> rom) {
  SfxBank bank;
  if (rom.size() < kRdRomSfxBankRom + kRdRomSfxBankBytes ||
      rom.size() < kRdRomSfxTableRom + 2 * kRdRomSfxSlots) {
    bank.reason = "the image is too small to hold the resident SFX bank";
    return bank;
  }
  const std::uint16_t length = readU16(rom, kRdRomSfxLengthRom);
  if (length != kRdRomSfxBankBytes) {
    bank.reason = "the resident SFX bank's length word at ROM " + hexValue(kRdRomSfxLengthRom, 6) +
                  " is " + hexValue(length, 4) + ", not " + hexValue(kRdRomSfxBankBytes, 4);
    return bank;
  }
  bank.valid = true;
  bank.slots.resize(kRdRomSfxSlots);
  for (std::size_t i = 0; i < kRdRomSfxSlots; ++i) {
    const std::uint16_t pointer = readU16(rom, kRdRomSfxTableRom + 2 * i);
    if (pointer == 0) continue;  // an absent slot is not an effect
    if (!inSfxBank(pointer)) continue;
    bank.slots[i].present = true;
    bank.slots[i].streamAram = pointer;
    bank.slots[i].streamRom = kRdRomSfxBankRom + (pointer - kRdRomSfxBankAram);
  }
  return bank;
}

// ONE COMMAND STREAM, walked with the driver's own operand-width table. `terminated` is what separates an
// effect this build can reproduce from bytes that merely sit in the bank.
struct StreamWalk {
  bool terminated = false;
  std::size_t bytes = 0;
};

[[nodiscard]] StreamWalk walkStream(std::span<const std::uint8_t> rom, std::uint16_t startAram) {
  StreamWalk walk;
  std::uint32_t at = startAram;
  for (int guard = 0; guard < 20000; ++guard) {
    if (!inSfxBank(static_cast<std::uint16_t>(at))) return walk;
    const std::uint32_t offset = kRdRomSfxBankRom + (at - kRdRomSfxBankAram);
    if (offset >= rom.size()) return walk;
    const std::uint8_t opcode = rom[offset];
    if (opcode < kRdRomFirstCommand) {  // a note; one byte, no operands
      ++at;
      continue;
    }
    if (std::find(kRdRomEndOpcodes.begin(), kRdRomEndOpcodes.end(), opcode) !=
        kRdRomEndOpcodes.end()) {
      walk.terminated = true;
      walk.bytes = static_cast<std::size_t>(at - startAram) + 1;
      return walk;
    }
    const std::size_t index = static_cast<std::size_t>(opcode) - kRdRomFirstCommand;
    if (index >= kRdRomVcmdLengths.size()) return walk;
    at += 1 + kRdRomVcmdLengths[index];
  }
  return walk;
}

// --- the pieces both synthesis routes share -----------------------------------------------------

// Writes the driver image and the four resident blocks into an ARAM image. Returns an empty string on
// success or a sentence naming what did not fit.
[[nodiscard]] std::string copyResident(std::span<const std::uint8_t> rom, std::uint32_t driverRomBase,
                                       std::span<std::uint8_t> aram) {
  if (driverRomBase + kRdRomDriverImageBytes > rom.size()) {
    return "the driver image runs past the end of the image";
  }
  std::memcpy(aram.data() + kRdRomDriverAramBase, rom.data() + driverRomBase,
              kRdRomDriverImageBytes);
  for (const RdRomRomBlock& block : kRdRomResidentBlocks) {
    if (block.rom + block.bytes > rom.size() ||
        static_cast<std::uint32_t>(block.aram) + block.bytes > aram.size()) {
      return "the resident block at ROM " + hexValue(block.rom, 6) + " does not fit";
    }
    std::memcpy(aram.data() + block.aram, rom.data() + block.rom, block.bytes);
  }
  return {};
}

// The paragraph a caller shows for a synthesised image: what was copied, from where, and what is NOT in it.
[[nodiscard]] std::string synthesisDetail(const std::string& songLine, std::size_t recordBytes) {
  std::string detail = "RD ROM synthesis: " + songLine + "; driver image " +
                       std::to_string(kRdRomDriverImageBytes) + " B from ROM " +
                       hexValue(kRdRomDriverRomBase, 6) + " to ARAM " + hexAram(kRdRomDriverAramBase) +
                       "; record " + std::to_string(recordBytes) + " B at ARAM " +
                       hexAram(kRdRomSongHeaderAram);
  for (const RdRomRomBlock& block : kRdRomResidentBlocks) {
    detail += "; resident " + std::to_string(block.bytes) + " B at ARAM " + hexAram(block.aram);
  }
  detail += "; S-DSP registers = the boot profile measured identical in all 24 snapshots (" +
            std::to_string(kRdRomDspConstants.size()) + " registers), per-voice runtime state zeroed";
  detail += "; SAMPLES: the 7 resident BRR samples (S-DSP DIR slots 0-6) only - the per-song sample "
            "packets are NOT reconstructed [U], so a ROM song's own samples are absent from playback";
  return detail;
}

// Wraps an assembled ARAM image in a complete .spc so the ONE snapshot path can read it. `PC` stays 0:
// the project's provenance marker for a synthesised image (a real dump always has a non-zero PC).
[[nodiscard]] base::Result<std::vector<std::uint8_t>> wrapAsSpc(std::span<const std::uint8_t> aram,
                                                               const std::string& title) {
  if (aram.size() != kAramBytes) {
    return {std::vector<std::uint8_t>{},
            base::Error{base::Code::TooSmall, "the ARAM image must be exactly 65536 bytes"}};
  }
  std::vector<std::uint8_t> spc(kRdSpcTotalBytes, 0);
  std::memcpy(spc.data(), kRdRomSpcHeaderPrefix.data(), kRdRomSpcHeaderPrefix.size());
  // The title, bounded by the container's 32-byte field; a longer title is truncated rather than split.
  const std::size_t titleBytes = std::min<std::size_t>(title.size(), kSpcTitleSize - 1);
  std::memcpy(spc.data() + kSpcTitleOffset, title.data(), titleBytes);
  std::memcpy(spc.data() + kSpcAramOffset, aram.data(), kAramBytes);
  for (const RdRomDspConstant& constant : kRdRomDspConstants) {
    if (constant.reg < kSpcDspSize) spc[kSpcDspOffset + constant.reg] = constant.value;
  }
  return {spc, base::Error{}};
}

[[nodiscard]] const RdRomGeneratedSong* generatedSongForRecord(int recordIndex) {
  for (const RdRomGeneratedSong& song : kRdRomSongs) {
    if (song.recordIndex == recordIndex) return &song;
  }
  return nullptr;
}

[[nodiscard]] std::string sfxTitle(int slot) {
  char buffer[32];
  std::snprintf(buffer, sizeof buffer, "Sound Effect %02X", static_cast<unsigned>(slot));
  return std::string(buffer);
}

[[nodiscard]] std::string songTitleForSpc(int recordIndex) {
  const RdRomGeneratedSong* generated = generatedSongForRecord(recordIndex);
  if (generated != nullptr) return "RD " + std::string(generated->title);
  return "RD song " + std::to_string(recordIndex);
}

// The ARAM image for one SFX id: driver + resident blocks + the fabricated one-track header at $2400 and
// the effect's stream copied to $2424. Shared by the .spc route and the decoder-level route so both walk
// exactly the same bytes.
base::Result<std::vector<std::uint8_t>> buildSfxAramImage(std::span<const std::uint8_t> rom,
                                                          int effectSlot, std::string* detail) {
  const RdRomProbe probe = probeRdRom(rom);
  if (!probe.isRdRom) {
    return {std::vector<std::uint8_t>{},
            base::Error{base::Code::BadSignature, "not a Radical Dreamers ROM: " + probe.reason}};
  }
  const std::span<const std::uint8_t> image = cleanImage(rom);
  if (effectSlot < 0 || static_cast<std::size_t>(effectSlot) >= kRdRomSfxSlots) {
    return {std::vector<std::uint8_t>{},
            base::Error{base::Code::TrackOutOfRange,
                        "sound effect slot " + std::to_string(effectSlot) + " is outside 0.." +
                            std::to_string(kRdRomSfxSlots - 1)}};
  }
  const SfxBank bank = readSfxBank(image);
  if (!bank.valid) {
    return {std::vector<std::uint8_t>{}, base::Error{base::Code::BadSignature, bank.reason}};
  }
  const SfxSlot& slot = bank.slots[static_cast<std::size_t>(effectSlot)];
  if (!slot.present) {
    return {std::vector<std::uint8_t>{},
            base::Error{base::Code::NoSequence,
                        "sound effect slot " + std::to_string(effectSlot) +
                            " has no stream pointer in this image"}};
  }
  const StreamWalk walk = walkStream(image, slot.streamAram);
  if (!walk.terminated) {
    return {std::vector<std::uint8_t>{},
            base::Error{base::Code::CorruptHeader,
                        "the stream for sound effect slot " + std::to_string(effectSlot) +
                            " does not reach an End opcode inside the resident bank"}};
  }
  std::vector<std::uint8_t> aram(kAramBytes, 0);
  const std::string copyProblem = copyResident(image, probe.driverRomBase, aram);
  if (!copyProblem.empty()) {
    return {std::vector<std::uint8_t>{}, base::Error{base::Code::TooSmall, copyProblem}};
  }
  // THE FABRICATED HEADER. base = end-of-region arithmetic = pointer = $2424, so track 0 is the stream at
  // offset 0 and every other track is NULL (pointer == end).
  const std::uint16_t streamBytes = static_cast<std::uint16_t>(walk.bytes);
  std::span<std::uint8_t> header(aram.data() + kRdRomSongHeaderAram, kRdRomSongRecordHeaderBytes);
  putU16(header, 0, kRdFabricatedRegion);
  putU16(header, 2, static_cast<std::uint16_t>(kRdFabricatedRegion + streamBytes));
  for (std::size_t t = 0; t < 8; ++t) {
    const std::uint16_t pointer =
        t == 0 ? kRdFabricatedRegion
               : static_cast<std::uint16_t>(kRdFabricatedRegion + streamBytes);
    putU16(header, 4 + 2 * t, pointer);
    putU16(header, 20 + 2 * t, pointer);  // the cartridge's records repeat the first set here
  }
  std::memcpy(aram.data() + kRdRomTrackRegionAramBase, image.data() + slot.streamRom, walk.bytes);
  if (detail != nullptr) {
    *detail = synthesisDetail("sound effect slot " + std::to_string(effectSlot) + " (" +
                                  sfxTitle(effectSlot) + "), stream ROM " + hexValue(slot.streamRom, 6) +
                                  ", " + std::to_string(walk.bytes) + " B",
                              walk.bytes + kRdRomSongRecordHeaderBytes);
    *detail += "; the effect's id-to-game mapping is NOT traced [U] - rows are the driver's table order";
  }
  return {aram, base::Error{}};
}

}  // namespace

// --- the probe -----------------------------------------------------------------------------------

RdRomProbe probeRdRom(std::span<const std::uint8_t> rom) {
  RdRomProbe probe;
  if (rom.empty()) {
    probe.reason = "the image is empty";
    return probe;
  }
  const std::span<const std::uint8_t> image = cleanImage(rom);
  if (image.size() != kRdRomFileBytes) {
    probe.reason = "this image is " + std::to_string(image.size()) +
                   " bytes; the RD cartridge is a headerless " + std::to_string(kRdRomFileBytes) +
                   "-byte image";
    return probe;
  }
  probe.title = internalTitle(image);

  // 1. THE DRIVER, BY ITS OWN COMMAND-LENGTH TABLE. This is the identity test: no header, no title, no
  //    filename. A table that occurs more than once is not a fingerprint and is refused, not guessed at.
  const std::vector<std::size_t> vcmdHits = findOccurrences(image, kRdRomVcmdLengths);
  if (vcmdHits.size() != 1) {
    probe.reason = "the BSGAME 60-byte command-length table occurs " +
                   std::to_string(vcmdHits.size()) + " times in this image; it must occur exactly once";
    return probe;
  }
  const std::uint32_t driverRomBase =
      static_cast<std::uint32_t>(vcmdHits[0]) - (kRdRomVcmdLengthsAram - kRdRomDriverAramBase);
  // 2. THE DRIVER'S OTHER TWO STATIC TABLES, at the base the first table gave. A coincidence that matched
  //    60 bytes cannot match the ladder and the pitch table as well.
  const std::uint32_t ladderRom = driverRomBase + (kRdRomNoteLadderAram - kRdRomDriverAramBase);
  const std::uint32_t pitchRom = driverRomBase + (kRdRomPitchTableAram - kRdRomDriverAramBase);
  if (ladderRom + kRdRomNoteLadder.size() > image.size() ||
      !std::equal(kRdRomNoteLadder.begin(), kRdRomNoteLadder.end(), image.begin() + ladderRom)) {
    probe.reason =
        "the driver's note ladder is not at driver+0x1E3B for the base the command table gave (ROM " +
        hexValue(ladderRom, 6) + ")";
    return probe;
  }
  if (pitchRom + 2 * kRdRomPitchTable.size() > image.size()) {
    probe.reason = "the driver's pitch table would run past the end of the image";
    return probe;
  }
  for (std::size_t i = 0; i < kRdRomPitchTable.size(); ++i) {
    if (readU16(image, pitchRom + 2 * i) != kRdRomPitchTable[i]) {
      probe.reason =
          "the driver's pitch table is not at driver+0x1DF5 for the base the command table gave (ROM " +
          hexValue(pitchRom, 6) + ")";
      return probe;
    }
  }
  probe.driverRomBase = driverRomBase;

  // 3. THE SONG TABLE, by its own 24 x 3 bytes. A single occurrence is what makes its address a fact.
  const std::vector<std::size_t> tableHits = findOccurrences(image, kRdRomSongTable);
  if (tableHits.size() != 1) {
    probe.reason = "the 24 x 3-byte song table occurs " + std::to_string(tableHits.size()) +
                   " times in this image; it must occur exactly once";
    return probe;
  }
  probe.songTableRom = static_cast<std::uint32_t>(tableHits[0]);

  // 4. EVERY SONG ID MUST RESOLVE. A table that is present but points at bytes that are not records is not
  //    a song table, and the count is then 0 rather than an invented 24.
  std::size_t songCount = 0;
  std::uint32_t firstRecord = 0;
  for (std::size_t id = 0; id < kRdRomSongCount; ++id) {
    const std::uint32_t start = recordStartFor(image, probe.songTableRom, static_cast<int>(id));
    Record record;
    const std::string problem =
        start == 0 ? std::string("the entry does not resolve") : readRecord(image, start, &record);
    if (!problem.empty()) {
      probe.reason = "song table entry " + std::to_string(id) + " does not resolve to a V4 record (" +
                     problem + ")";
      probe.songTableRom = 0;
      return probe;
    }
    if (id == 0) firstRecord = start;
    ++songCount;
  }
  probe.songsBlockRom = firstRecord;
  probe.songCount = songCount;
  probe.isRdRom = true;
  return probe;
}

// --- the music list ------------------------------------------------------------------------------

std::vector<RdRomSong> rdSongsForImage(std::span<const std::uint8_t> rom) {
  std::vector<RdRomSong> songs;
  const RdRomProbe probe = probeRdRom(rom);
  if (!probe.isRdRom || probe.songTableRom == 0) return songs;
  const std::span<const std::uint8_t> image = cleanImage(rom);
  songs.reserve(kRdRomSongCount);
  for (const RdRomGeneratedSong& generated : kRdRomSongs) {
    RdRomSong song;
    song.fixtureNumber = generated.fixtureNumber;
    song.recordIndex = generated.recordIndex;
    song.title = std::string(generated.title);
    song.titleSource = std::string(generated.titleSource);
    song.fixtureName = std::string(generated.fixtureName);
    song.recordRom = generated.recordRom;
    song.headerRom = generated.headerRom;
    song.regionRom = generated.regionRom;
    song.span = generated.span;
    song.romBase = generated.romBase;
    song.endAddr = generated.endAddr;
    song.trackPointers = generated.trackPointers;
    // VERIFY THE IMAGE, not the table: a modified cartridge is still listed (with the caveat) rather than
    // hidden, and a row is only `verified` when the ROM's own bytes are the record the table describes.
    const std::uint32_t start = recordStartFor(image, probe.songTableRom, generated.recordIndex);
    Record record;
    const std::string problem =
        start == 0 ? std::string("the song table entry does not resolve") : readRecord(image, start, &record);
    if (!problem.empty()) {
      song.verified = false;
      song.caveat = problem;
    } else {
      song.recordRom = start;
      song.headerRom = start + kRdRomSongRecordLengthBytes;
      song.regionRom = record.start + kRdRomSongRecordLengthBytes + kRdRomSongRecordHeaderBytes;
      song.romBase = record.romBase;
      song.endAddr = record.endAddr;
      song.trackPointers = record.trackPointers;
      if (song.span != static_cast<std::uint32_t>(record.endAddr) - record.romBase) {
        song.verified = false;
        song.caveat = "the image's span differs from the generated table";
      }
    }
    songs.push_back(std::move(song));
  }
  return songs;
}

bool rdRomSongAt(std::span<const std::uint8_t> rom, std::size_t row, RdRomSong* out) {
  const std::vector<RdRomSong> songs = rdSongsForImage(rom);
  if (row >= songs.size()) return false;
  if (out != nullptr) *out = songs[row];
  return true;
}

// --- the synthesised snapshot --------------------------------------------------------------------

base::Result<std::vector<std::uint8_t>> buildRdRomAramImage(std::span<const std::uint8_t> rom,
                                                            int recordIndex, std::string* detail) {
  const RdRomProbe probe = probeRdRom(rom);
  if (!probe.isRdRom) {
    return {std::vector<std::uint8_t>{},
            base::Error{base::Code::BadSignature, "not a Radical Dreamers ROM: " + probe.reason}};
  }
  const std::span<const std::uint8_t> image = cleanImage(rom);
  const std::uint32_t start = recordStartFor(image, probe.songTableRom, recordIndex);
  Record record;
  const std::string problem = start == 0 ? std::string("the game song id is not in the table")
                                         : readRecord(image, start, &record);
  if (!problem.empty()) {
    return {std::vector<std::uint8_t>{}, base::Error{base::Code::TrackOutOfRange, problem}};
  }
  std::vector<std::uint8_t> aram(kAramBytes, 0);
  const std::string copyProblem = copyResident(image, probe.driverRomBase, aram);
  if (!copyProblem.empty()) {
    return {std::vector<std::uint8_t>{}, base::Error{base::Code::TooSmall, copyProblem}};
  }
  // THE RECORD AT ARAM $2400: the header lands at $2400 and the track region at $2424, which is exactly
  // what the game's own copy does, so the eight pointers inside the header stay valid.
  const std::uint32_t recordBytes = kRdRomSongRecordLengthBytes + record.length;
  if (kRdRomSongHeaderAram + recordBytes > kAramBytes) {
    return {std::vector<std::uint8_t>{},
            base::Error{base::Code::TrackOutOfRange, "the record would run past the end of ARAM"}};
  }
  std::memcpy(aram.data() + kRdRomSongHeaderAram, image.data() + start + kRdRomSongRecordLengthBytes,
              record.length);
  if (detail != nullptr) {
    *detail = synthesisDetail("game song id " + std::to_string(recordIndex) + " (" +
                                  songTitleForSpc(recordIndex) + "), record ROM " + hexValue(start, 6) +
                                  ", header ROM " + hexValue(start + kRdRomSongRecordLengthBytes, 6),
                              recordBytes);
  }
  return {aram, base::Error{}};
}

base::Result<std::vector<std::uint8_t>> buildRdSpcFromRom(std::span<const std::uint8_t> rom,
                                                          int recordIndex, std::string* detail) {
  base::Result<std::vector<std::uint8_t>> aram = buildRdRomAramImage(rom, recordIndex, detail);
  if (!aram.ok()) return aram;
  return wrapAsSpc(aram.value, songTitleForSpc(recordIndex));
}

base::Result<std::vector<std::uint8_t>> buildRdSfxSpcFromRom(std::span<const std::uint8_t> rom,
                                                             int effectRow, std::string* detail) {
  base::Result<std::vector<std::uint8_t>> aram = buildSfxAramImage(rom, effectRow, detail);
  if (!aram.ok()) return aram;
  return wrapAsSpc(aram.value, "RD " + sfxTitle(effectRow));
}

// --- the sound effects ---------------------------------------------------------------------------

std::vector<SnesImportSong> listRdSoundEffects(std::span<const std::uint8_t> rom) {
  std::vector<SnesImportSong> rows;
  const RdRomProbe probe = probeRdRom(rom);
  if (!probe.isRdRom) return rows;
  const std::span<const std::uint8_t> image = cleanImage(rom);
  const SfxBank bank = readSfxBank(image);
  if (!bank.valid) return rows;
  rows.reserve(kRdRomSfxListedRows);
  for (std::size_t slot = 0; slot < bank.slots.size(); ++slot) {
    if (!bank.slots[slot].present) continue;
    const StreamWalk walk = walkStream(image, bank.slots[slot].streamAram);
    SnesImportSong row;
    row.index = static_cast<int>(slot);
    row.title = sfxTitle(static_cast<int>(slot));
    row.driverId = "rd";
    row.verified = walk.terminated;
    row.address = bank.slots[slot].streamRom;
    row.length = walk.bytes;
    row.addressIsAram = false;
    rows.push_back(std::move(row));
  }
  return rows;
}

base::Result<akseq::codec::akao::Sequence> decodeRdRomSoundEffect(
    std::span<const std::uint8_t> rom, int sfxIndex, const SnesImportOptions& options) {
  base::Result<std::vector<std::uint8_t>> aram = buildSfxAramImage(rom, sfxIndex, nullptr);
  if (!aram.ok()) return {akseq::codec::akao::Sequence{}, aram.error};
  Ff6ConvertOptions convert;
  // A SOUND EFFECT HAD NO MAPPING MODAL, so it keeps the cartridge's own program numbers unless the
  // caller deliberately supplied a mapping - the same rule the FF4/5/6 effect paths use (docs/127).
  convert.replaceSoundbank = options.instrumentMapping.empty() ? true : options.replaceSoundbank;
  for (const auto& entry : options.instrumentMapping) {
    convert.instrumentMapping[entry.first] = entry.second;
  }
  for (const auto& entry : options.transpose) {
    convert.instrumentTransposeSemitones[entry.first] = entry.second;
  }
  convert.arrange = options.arrange;
  convert.convertSwellsToExpressionFade = options.convertSwellsToExpressionFade;
  return decodeFf6AramSongToFf7(aram.value, convert);
}

base::Result<akseq::codec::akao::Sequence> decodeRdRomSongToFf7(std::span<const std::uint8_t> rom,
                                                               int recordIndex) {
  base::Result<std::vector<std::uint8_t>> aram = buildRdRomAramImage(rom, recordIndex, nullptr);
  if (!aram.ok()) return {akseq::codec::akao::Sequence{}, aram.error};
  const Ff6ConvertOptions convert;
  return decodeFf6AramSongToFf7(aram.value, convert);
}

}  // namespace akseq::codec::snes
