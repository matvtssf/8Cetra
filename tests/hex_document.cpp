// THE HEX VIEWER'S DATA MODEL, end to end at the byte level (core/include/akseq/hexdoc).
//
// FIXTURE-FREE, deliberately: every input is built inside this test — a hand-assembled AKAO
// VERSION_1_0 image decoded by the project's own decoder, a PSF serialized and parsed by the
// project's own container, synthetic .spc/iNES/SNES images — so the test runs on a machine with no
// FF7PSF/FF5SNES and cannot silently skip. What it protects is the user's actual request: clicking
// a hex number must produce an explanation ("what effect/function/note/etc" it is). The checks are
// written so a deliberately broken builder fails them:
//
//   * a note's opcode explanation must carry the decoder's track and tick, so using the
//     SEQUENCE-relative offset as if it were an image offset shifts every click by seq.offset;
//   * a track pointer's stored value must be measured from the END of its slot, so the destination
//     assertion fails for the common "from the table start" reading;
//   * a note byte must name the decoder's key and delta, not a re-derived guess;
//   * EVERY byte of the image must explain with a non-empty title, which is the whole point of the
//     pane, and an out-of-range click must say so rather than crash;
//   * unmapped bytes must exist exactly where the decoder could not reach, not everywhere.

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/nes/nes_rom.h"
#include "akseq/codec/snes/akao_snes_v1.h"
#include "akseq/hexdoc/hex_document.h"
#include "akseq/loc/loc.h"  // setLocale(Locale): the explanation page is localized (docs/07)
#include "akseq/psf/psf_file.h"

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what, const std::string& got, const std::string& want,
           const char* file, int line) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("FAIL %s:%d  %s\n     got  %s\n     want %s\n", file, line, what.c_str(),
                got.c_str(), want.c_str());
  }
}

#define CHECK(cond, what, got, want) check((cond), (what), (got), (want), __FILE__, __LINE__)

bool contains(const std::string& text, const std::string& needle) {
  return text.find(needle) != std::string::npos;
}

std::string dec(long long value) { return std::to_string(value); }

std::string hex(std::uint64_t value) {
  char buffer[24] = {};
  std::snprintf(buffer, sizeof(buffer), "0x%llX", static_cast<unsigned long long>(value));
  return buffer;
}

// The value of a named ExplanationField, or "" — so an assertion names the field it read rather
// than searching the whole title text for a number that also appears elsewhere.
std::string fieldOf(const akseq::hexdoc::ByteExplanation& explanation, const std::string& name) {
  for (const akseq::hexdoc::ExplanationField& field : explanation.fields) {
    if (field.name == name) return field.value;
  }
  return std::string();
}

void checkContains(const std::string& got, const std::string& needle, const std::string& what,
                   const char* file, int line) {
  check(contains(got, needle), what, got, "text containing \"" + needle + "\"", file, line);
}

#define CHECK_CONTAINS(actual, needle, what) checkContains((actual), (needle), (what), __FILE__, __LINE__)

// A whole-document property: every byte answers with a title and a detail, and the count is the
// document's size. Returns the number of bytes checked so a section can assert it.
std::size_t checkEveryByteExplains(const akseq::hexdoc::HexDocument& document,
                                   const std::string& what, const char* file, int line) {
  std::string firstFailure;
  for (std::size_t offset = 0; offset < document.bytes().size(); ++offset) {
    const akseq::hexdoc::ByteExplanation explanation = document.explain(offset);
    if (explanation.title.empty()) {
      if (firstFailure.empty()) firstFailure = "no title at " + hex(offset);
    } else if (explanation.detail.empty()) {
      if (firstFailure.empty()) firstFailure = "no detail at " + hex(offset);
    }
  }
  check(firstFailure.empty(), what + ": every byte has a title and a detail",
        firstFailure.empty() ? dec(static_cast<long long>(document.bytes().size())) + " bytes"
                             : firstFailure,
        "a non-empty title and detail at every offset", file, line);
  return document.bytes().size();
}

#define CHECK_EVERY_BYTE(document, what) \
  checkEveryByteExplains((document), (what), __FILE__, __LINE__)

// =============================================================================
// Input builders
// =============================================================================

void writeLe16(std::vector<std::uint8_t>& bytes, std::size_t at, std::uint32_t value) {
  bytes[at] = static_cast<std::uint8_t>(value & 0xFF);
  bytes[at + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
}

void writeLe32(std::vector<std::uint8_t>& bytes, std::size_t at, std::uint32_t value) {
  bytes[at] = static_cast<std::uint8_t>(value & 0xFF);
  bytes[at + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
  bytes[at + 2] = static_cast<std::uint8_t>((value >> 16) & 0xFF);
  bytes[at + 3] = static_cast<std::uint8_t>((value >> 24) & 0xFF);
}

void writeAscii(std::vector<std::uint8_t>& bytes, std::size_t at, const char* text,
                std::size_t width) {
  for (std::size_t i = 0; i < width; ++i) bytes[at + i] = static_cast<std::uint8_t>(' ');
  const std::size_t length = std::strlen(text);
  for (std::size_t i = 0; i < width && i < length; ++i) {
    bytes[at + i] = static_cast<std::uint8_t>(text[i]);
  }
}

// An AKAO VERSION_1_0 image with the header at 0x100 (so the non-zero seq.offset path is
// exercised), two tracks, and two deliberately unreached gaps:
//
//   seq-relative:
//     0x00..0x13  header
//     0x14..0x17  track pointer table (2 entries)
//     0x18..0x19  GAP (2 unused bytes)
//     0x1A        track 1: note, tie, rest, Octave, Volume, LoopStart, note, LoopUntil, Jump
//     0x28..0x29  GAP (2 unused bytes)
//     0x2A        track 2: ProgramChange, note, rest, End
//     0x2E        end of the sequence (length 0x2F)
//
// Track 1's Jump targets its own LoopStart (already decoded), so the single-path walk stops with
// `loops = true` and the track's last event is the jump; track 2 terminates at End.
constexpr std::uint32_t kAkaoImageVma = 0x80010000;
constexpr std::size_t kAkaoSequenceOffset = 0x100;

std::vector<std::uint8_t> makeAkaoImage() {
  std::vector<std::uint8_t> image(0x200, 0x00);
  const std::size_t base = kAkaoSequenceOffset;
  std::memcpy(image.data() + base, "AKAO", 4);
  writeLe16(image, base + 0x04, 7);      // id
  writeLe16(image, base + 0x06, 0x1F);   // size: length 0x2F - 0x10
  writeLe16(image, base + 0x08, 5);      // reverb type
  // BCD timestamp 1996-12-18 22:46:34
  const std::array<std::uint8_t, 6> stamp = {0x96, 0x12, 0x18, 0x22, 0x46, 0x34};
  for (std::size_t i = 0; i < stamp.size(); ++i) image[base + 0x0A + i] = stamp[i];
  writeLe32(image, base + 0x10, 0x000003);  // track bits: tracks 0 and 1
  writeLe16(image, base + 0x14, 4);         // track 1: 0x14 + 2 + 4 = 0x1A
  writeLe16(image, base + 0x16, 0x12);      // track 2: 0x16 + 2 + 0x12 = 0x2A

  std::size_t at = base + 0x1A;
  image[at++] = 0x30;  // note: pitch class 4 (E), length index 4 (12 ticks)
  image[at++] = 0x84;  // tie: class 12, length index 0 (192 ticks)
  image[at++] = 0x8F;  // rest: class 13, length index 0 (192 ticks)
  image[at++] = 0xA5;
  image[at++] = 0x03;  // Octave 3
  image[at++] = 0xA3;
  image[at++] = 0x50;  // Volume 80
  image[at++] = 0xC8;  // LoopStart
  image[at++] = 0x3D;  // note: pitch class 5 (F), length index 6 (3 ticks), key 41
  image[at++] = 0xC9;
  image[at++] = 0x02;  // LoopUntil 2
  image[at++] = 0xEE;
  const std::int32_t after = static_cast<std::int32_t>(0x28);
  const std::int16_t relative = static_cast<std::int16_t>(0x21 - after);  // back to LoopStart
  writeLe16(image, at, static_cast<std::uint16_t>(relative));
  at += 2;

  std::size_t second = base + 0x2A;
  image[second++] = 0xA1;
  image[second++] = 0x05;  // ProgramChange 5
  image[second++] = 0x30;  // note at tick 0
  image[second++] = 0x8F;  // rest
  image[second++] = 0xA0;  // End
  return image;
}

// A PSF1 built by the project's own serializer: 0x20 reserved bytes, a deflated program (the
// serializer compresses `exe` because `program` is empty), and a tag section with title/artist/
// length/fade plus the non-standard utf8 tag.
std::vector<std::uint8_t> makePsfFile(akseq::psf::Psf& parsedOut) {
  akseq::psf::Psf psf;
  psf.header.version = akseq::psf::kPsf1Version;
  psf.reserved.assign(0x20, 0x00);
  for (std::size_t i = 0; i < psf.reserved.size(); ++i) {
    psf.reserved[i] = static_cast<std::uint8_t>(0x11 + i);
  }
  psf.exe.assign(0x800 + 0x40, 0x00);
  std::memcpy(psf.exe.data(), "PS-X EXE", 8);
  psf.exe[0x800] = 0xAB;  // one byte of "text"
  psf.tags.declaresUtf8 = true;
  psf.tags.set("title", "Synthetic Prelude");
  psf.tags.set("artist", "8Cetra test");
  psf.tags.set("length", "1:23");
  psf.tags.set("fade", "0:05");
  akseq::psf::rebuildTagSection(psf);

  const akseq::psf::Result<std::vector<std::uint8_t>> serialized = akseq::psf::serialize(psf);
  CHECK(serialized.ok(), "the test's PSF serializes",
        serialized.ok() ? "ok" : std::string(akseq::base::codeName(serialized.error.code)),
        "Ok");
  if (!serialized.ok()) return {};

  const akseq::psf::Result<akseq::psf::Psf> parsed = akseq::psf::parse(serialized.value);
  CHECK(parsed.ok(), "the test's PSF parses back",
        parsed.ok() ? "ok" : std::string(akseq::base::codeName(parsed.error.code)), "Ok");
  if (!parsed.ok()) return {};
  parsedOut = parsed.value;
  return serialized.value;
}

// A canonical-looking 0x10200-byte snapshot: signature, ID666 version + CPU registers, title, and
// the S-DSP register block with known values (MVOLL/MVOLR/EFB/EON/DIR/ESA/EDL and voice 0).
std::vector<std::uint8_t> makeSpcFile() {
  std::vector<std::uint8_t> spc(0x10200, 0x00);
  const char* signature = "SNES-SPC700 Sound File Data";
  std::memcpy(spc.data(), signature, std::strlen(signature));
  spc[0x1B] = 0x1A;
  spc[0x1C] = 0x1A;
  spc[0x1D] = static_cast<std::uint8_t>('0');
  spc[0x1E] = static_cast<std::uint8_t>('.');
  spc[0x1F] = static_cast<std::uint8_t>('3');
  spc[0x20] = static_cast<std::uint8_t>('0');
  spc[0x21] = 0x1A;
  spc[0x22] = 0x1A;
  spc[0x23] = 0x1A;
  spc[0x24] = 0x1E;
  writeLe16(spc, 0x25, 0x02A1);  // PC
  spc[0x27] = 0x12;              // A
  spc[0x28] = 0x34;              // X
  spc[0x29] = 0x56;              // Y
  spc[0x2A] = 0x02;              // PSW
  spc[0x2B] = 0xEF;              // SP
  std::memcpy(spc.data() + 0x2E, "Synthetic SPC", std::strlen("Synthetic SPC"));
  std::memcpy(spc.data() + 0x4E, "Synthetic Game", std::strlen("Synthetic Game"));

  const auto setDsp = [&spc](std::size_t reg, std::uint8_t value) {
    spc[0x10100 + reg] = value;
  };
  setDsp(0x00, 0x40);  // voice 0 VOL L
  setDsp(0x01, 0x40);  // voice 0 VOL R
  setDsp(0x03, 0x10);  // voice 0 PITCH H
  setDsp(0x04, 0x20);  // voice 0 SRCN
  setDsp(0x05, 0xEF);  // voice 0 ADSR1
  setDsp(0x06, 0xF0);  // voice 0 ADSR2
  setDsp(0x07, 0x80);  // voice 0 GAIN
  setDsp(0x08, 0x7F);  // voice 0 ENVX
  setDsp(0x09, 0x00);  // voice 0 OUTX
  setDsp(0x0C, 0x7F);  // MVOLL
  setDsp(0x1C, 0x7F);  // MVOLR
  setDsp(0x2C, 0x19);  // EVOLL
  setDsp(0x3C, 0x19);  // EVOLR
  setDsp(0x4C, 0x03);  // KON
  setDsp(0x5C, 0x00);  // KOFF
  setDsp(0x6C, 0x30);  // FLG
  setDsp(0x7C, 0x00);  // ENDX
  setDsp(0x0D, 0x64);  // EFB
  setDsp(0x4D, 0xFF);  // EON
  setDsp(0x5D, 0x1B);  // DIR
  setDsp(0x6D, 0xD2);  // ESA
  setDsp(0x7D, 0x05);  // EDL
  setDsp(0x0F, 0x12);  // FIR tap 0
  setDsp(0x1F, 0x34);  // FIR tap 1
  setDsp(0x15, 0xAB);  // voice 1 ADSR1
  setDsp(0x29, 0xCD);  // voice 2 OUTX
  return spc;
}

// A synthetic iNES image: 2 PRG banks, 1 CHR bank, vertical mirroring, battery, a 512-byte
// trainer, and PRG/CHR bytes that are not a real game (so the probe reports an unknown engine).
std::vector<std::uint8_t> makeNesRom() {
  const std::size_t prgBytes = 2 * 16384;
  const std::size_t chrBytes = 1 * 8192;
  std::vector<std::uint8_t> rom(16 + 512 + prgBytes + chrBytes, 0x00);
  rom[0] = 'N';
  rom[1] = 'E';
  rom[2] = 'S';
  rom[3] = 0x1A;
  rom[4] = 2;                              // PRG banks
  rom[5] = 1;                              // CHR banks
  rom[6] = 0x01 | 0x02 | 0x04;             // vertical + battery + trainer
  rom[7] = 0x00;                           // mapper high nibble 0, iNES 1.0
  for (std::size_t i = 0; i < 512; ++i) rom[16 + i] = static_cast<std::uint8_t>(i & 0x7F);
  for (std::size_t i = 0; i < prgBytes; ++i) {
    rom[16 + 512 + i] = static_cast<std::uint8_t>((i * 7 + 3) & 0xFF);
  }
  for (std::size_t i = 0; i < chrBytes; ++i) {
    rom[16 + 512 + prgBytes + i] = static_cast<std::uint8_t>((i * 13 + 1) & 0xFF);
  }
  return rom;
}

// A synthetic SNES cartridge with a valid internal header at `headerAt`: the map-mode byte is one
// the hardware defines and checksum + complement = 0xFFFF, which is exactly the validation the
// builder does. The rest of the ROM is a deterministic pattern, not a game.
std::vector<std::uint8_t> makeSnesRom(std::size_t size, std::size_t headerAt) {
  std::vector<std::uint8_t> rom(size, 0x00);
  for (std::size_t i = 0; i < size; ++i) rom[i] = static_cast<std::uint8_t>((i * 13 + 5) & 0xFF);
  writeAscii(rom, headerAt, "SYNTHETIC TEST GAME", 21);
  rom[headerAt + 0x15] = 0x20;  // LoROM map mode
  rom[headerAt + 0x16] = 0x00;  // ROM only
  rom[headerAt + 0x17] = 0x08;  // ROM size code
  rom[headerAt + 0x18] = 0x03;  // SRAM size code
  rom[headerAt + 0x19] = 0x01;  // USA
  rom[headerAt + 0x1A] = 0x33;  // developer
  rom[headerAt + 0x1B] = 0x01;  // version
  const std::uint16_t checksum = 0x1234;
  const std::uint16_t complement = static_cast<std::uint16_t>(0xFFFFu - checksum);
  rom[headerAt + 0x1C] = static_cast<std::uint8_t>(complement & 0xFF);
  rom[headerAt + 0x1D] = static_cast<std::uint8_t>(complement >> 8);
  rom[headerAt + 0x1E] = static_cast<std::uint8_t>(checksum & 0xFF);
  rom[headerAt + 0x1F] = static_cast<std::uint8_t>(checksum >> 8);
  rom[headerAt + 0x3C] = 0x00;
  rom[headerAt + 0x3D] = 0x80;  // RESET 0x8000
  rom[headerAt + 0x3E] = 0x23;
  rom[headerAt + 0x3F] = 0x81;  // IRQ/BRK 0x8123
  return rom;
}

// =============================================================================
// 1. AKAO sequence image
// =============================================================================

void testSequenceImage() {
  std::printf("\n[1] AKAO VERSION_1_0 image: header, pointers, every event, unmapped bytes\n");
  const std::vector<std::uint8_t> image = makeAkaoImage();
  const akseq::codec::akao::Result<akseq::codec::akao::Sequence> decoded =
      akseq::codec::akao::decode(image, kAkaoImageVma);
  CHECK(decoded.ok(), "the hand-built AKAO image decodes",
        decoded.ok() ? "ok" : std::string(akseq::base::codeName(decoded.error.code)), "Ok");
  if (!decoded.ok()) return;
  const akseq::codec::akao::Sequence& sequence = decoded.value;
  CHECK(sequence.tracks.size() == 2, "two tracks decoded",
        dec(static_cast<long long>(sequence.tracks.size())), "2");
  CHECK(sequence.noteCount == 3, "three note events decoded", dec(static_cast<long long>(sequence.noteCount)),
        "3");

  const akseq::hexdoc::HexDocument document =
      akseq::hexdoc::HexDocument::sequenceImage(sequence, image, "synthetic.minipsf",
                                                "hand-built AKAO image");
  CHECK(!document.empty(), "the document is not empty", document.empty() ? "empty" : "has bytes",
        "bytes");
  CHECK(document.bytes().size() == image.size(), "the document holds the whole image",
        dec(static_cast<long long>(document.bytes().size())),
        dec(static_cast<long long>(image.size())));
  CHECK(document.info().kind == "sequence-image", "the kind says sequence-image", document.info().kind,
        "sequence-image");
  CHECK(document.baseAddress() == kAkaoImageVma, "baseAddress = seq.vma - seq.offset, i.e. the image VMA",
        hex(document.baseAddress()), hex(kAkaoImageVma));
  CHECK(document.info().addressDigits == 8, "a PSX VMA needs 8 address digits",
        dec(document.info().addressDigits), "8");
  CHECK(document.info().hasTimeline, "the document has a timeline",
        document.info().hasTimeline ? "yes" : "no", "yes");
  CHECK(sequence.vma == kAkaoImageVma + kAkaoSequenceOffset, "seq.vma is the image VMA + seq.offset",
        hex(sequence.vma), hex(kAkaoImageVma + kAkaoSequenceOffset));

  // --- header fields, byte by byte ---------------------------------------------------------
  CHECK(document.regionAt(kAkaoSequenceOffset) != nullptr &&
            document.regionAt(kAkaoSequenceOffset)->name == "AKAO sequence header",
        "the header is its own region", document.regionAt(kAkaoSequenceOffset) != nullptr
                                            ? document.regionAt(kAkaoSequenceOffset)->name
                                            : "(none)",
        "AKAO sequence header");
  CHECK(document.roleAt(kAkaoSequenceOffset) == akseq::hexdoc::ByteRole::Header,
        "the signature byte has role Header", "not Header", "Header");
  CHECK_CONTAINS(document.explain(kAkaoSequenceOffset).title, "AKAO", "the signature explains itself");
  CHECK_CONTAINS(document.explain(kAkaoSequenceOffset + 0x04).title, "id 7", "the id field explains");
  CHECK_CONTAINS(document.explain(kAkaoSequenceOffset + 0x06).title, "length 0x2F",
                 "the size field explains the declared length");
  CHECK_CONTAINS(document.explain(kAkaoSequenceOffset + 0x08).title, "Reverb",
                 "the reverb type explains");
  CHECK_CONTAINS(document.explain(kAkaoSequenceOffset + 0x0A).detail, "1996-12-18 22:46:34",
                 "the BCD timestamp decodes in the explanation");
  CHECK_CONTAINS(document.explain(kAkaoSequenceOffset + 0x10).detail, "2 track(s)",
                 "the track mask says how many tracks it selects");
  CHECK_CONTAINS(document.explain(kAkaoSequenceOffset + 0x12).title, "Track allocation bits",
                 "the track mask's meaningful bytes are named");

  // --- pointer table: value measured from the END of the slot ------------------------------
  CHECK(document.roleAt(kAkaoSequenceOffset + 0x14) == akseq::hexdoc::ByteRole::PointerTable,
        "a pointer byte has role PointerTable", "not PointerTable", "PointerTable");
  CHECK_CONTAINS(document.explain(kAkaoSequenceOffset + 0x14).title, "0x1A",
                 "track 1's pointer destination is sequence +0x1A");
  CHECK_CONTAINS(document.explain(kAkaoSequenceOffset + 0x16).title, "0x2A",
                 "track 2's pointer destination is sequence +0x2A");
  CHECK(fieldOf(document.explain(kAkaoSequenceOffset + 0x14), "Track") == "1",
        "the pointer note names its track", fieldOf(document.explain(kAkaoSequenceOffset + 0x14), "Track"),
        "1");

  // --- every decoded event: opcode role, track/tick, mnemonic ------------------------------
  std::size_t eventBytes = 0;
  for (std::size_t trackIndex = 0; trackIndex < sequence.tracks.size(); ++trackIndex) {
    const akseq::codec::akao::Track& track = sequence.tracks[trackIndex];
    for (const akseq::codec::akao::Event& event : track.events) {
      const std::size_t offset = kAkaoSequenceOffset + event.offset;
      const akseq::hexdoc::ByteExplanation explanation = document.explain(offset);
      ++eventBytes;
      CHECK(explanation.role == akseq::hexdoc::ByteRole::Opcode,
            "event opcode byte has role Opcode", "other role", "Opcode");
      CHECK(explanation.track == static_cast<int>(trackIndex),
            "event opcode explanation carries the decoder's track",
            dec(explanation.track), dec(static_cast<long long>(trackIndex)));
      CHECK(explanation.tick == event.tick, "event opcode explanation carries the decoder's tick",
            dec(explanation.tick), dec(event.tick));
      CHECK(explanation.address == sequence.vma + event.offset,
            "event opcode explanation gives the PSX address (vma + sequence offset)",
            hex(explanation.address), hex(sequence.vma + event.offset));
      if (event.category == akseq::codec::akao::Category::Note) {
        CHECK_CONTAINS(explanation.title, "note ", "a note byte's title says it is a note");
      } else if (event.category == akseq::codec::akao::Category::Tie) {
        CHECK_CONTAINS(explanation.title, "tie ", "a tie byte's title says it is a tie");
      } else if (event.category == akseq::codec::akao::Category::Rest) {
        CHECK_CONTAINS(explanation.title, "rest ", "a rest byte's title says it is a rest");
      } else {
        CHECK_CONTAINS(explanation.title, event.mnemonic,
                       std::string("a ") + event.mnemonic + " byte's title names the opcode");
      }
      for (std::uint8_t operand = 0; operand < event.operandBytes; ++operand) {
        const akseq::hexdoc::ByteExplanation operandExplanation =
            document.explain(offset + 1u + operand);
        CHECK(operandExplanation.role == akseq::hexdoc::ByteRole::Operand,
              "an operand byte has role Operand", "other role", "Operand");
        CHECK(operandExplanation.track == static_cast<int>(trackIndex),
              "an operand explanation carries the decoder's track", dec(operandExplanation.track),
              dec(static_cast<long long>(trackIndex)));
      }
    }
  }
  CHECK(eventBytes == 13, "all 13 decoded events were checked", dec(static_cast<long long>(eventBytes)),
        "13");

  // --- a note's key / duration / delta, exactly as the decoder filled them ------------------
  const akseq::hexdoc::ByteExplanation firstNote =
      document.explain(kAkaoSequenceOffset + 0x1A);
  // KEY 4 = E, and the piano roll's convention (`"C" + (key / 12 - 1)`) makes that octave -1. The SPELLING
  // is pinned here on purpose: a note named an octave away from the piano roll was a real defect.
  CHECK_CONTAINS(firstNote.title, "Track 1, tick 0: note E-1",
                 "the first note names its track, tick and pitch");
  CHECK_CONTAINS(firstNote.title, "E-1",
                 "a key below 12 spells a negative octave with ONE hyphen (the piano roll's own spelling)");
  CHECK_CONTAINS(firstNote.detail, "delta-time table",
                 "a note byte's detail explains the pitch-and-length rule rather than falling back");
  CHECK_CONTAINS(firstNote.detail, "pitch class * 11",
                 "a note byte's detail states the byte layout");
  CHECK(fieldOf(firstNote, "Key") == "4", "the note's key is the decoder's key",
        fieldOf(firstNote, "Key"), "4");
  CHECK(fieldOf(firstNote, "Length") == "16th, 12 ticks", "the note's written length",
        fieldOf(firstNote, "Length"), "16th, 12 ticks");
  CHECK(fieldOf(firstNote, "Sounding ticks") == "10", "the note's sounding length (delta - 2)",
        fieldOf(firstNote, "Sounding ticks"), "10");
  CHECK_CONTAINS(document.explain(kAkaoSequenceOffset + 0x1B).title, "tie",
                 "the tie byte says tie");
  CHECK_CONTAINS(document.explain(kAkaoSequenceOffset + 0x1C).title, "rest",
                 "the rest byte says rest");

  // --- operand of a known Volume event -----------------------------------------------------
  const std::size_t volumeOpcode = kAkaoSequenceOffset + 0x1F;
  CHECK(document.roleAt(volumeOpcode) == akseq::hexdoc::ByteRole::Opcode,
        "the Volume opcode has role Opcode", "other", "Opcode");
  CHECK(document.roleAt(volumeOpcode + 1) == akseq::hexdoc::ByteRole::Operand,
        "the Volume operand has role Operand", "other", "Operand");
  CHECK_CONTAINS(document.explain(volumeOpcode).title, "Volume",
                 "the Volume opcode is named");
  CHECK_CONTAINS(document.explain(volumeOpcode + 1).title, "80",
                 "the Volume operand is 80");
  CHECK_CONTAINS(document.explain(volumeOpcode + 1).detail, "Volume",
                 "the Volume operand's detail says what it belongs to");

  // --- Jump: the destination is the signed offset from the byte after the instruction -------
  const std::size_t jumpOpcode = kAkaoSequenceOffset + 0x25;
  CHECK_CONTAINS(document.explain(jumpOpcode).title, "Jump",
                 "the Jump opcode is named");
  CHECK_CONTAINS(document.explain(jumpOpcode).title, "0x21",
                 "the Jump's destination is sequence +0x21");
  CHECK_CONTAINS(document.explain(jumpOpcode + 1).detail, "SIGNED 16-bit offset",
                 "a branch operand explains the signed-offset rule");
  CHECK_CONTAINS(document.explain(jumpOpcode + 1).detail, "0x21",
                 "the branch operand detail computes the same destination");

  // --- unmapped bytes exist exactly where the decoder could not reach ----------------------
  bool expectedGapsOnly = true;
  for (std::size_t offset = 0; offset < sequence.length; ++offset) {
    const std::size_t imageOffset = kAkaoSequenceOffset + offset;
    const bool expected = offset == 0x18 || offset == 0x19 || offset == 0x28 || offset == 0x29;
    const bool unmapped = document.roleAt(imageOffset) == akseq::hexdoc::ByteRole::Unmapped;
    if (unmapped != expected) expectedGapsOnly = false;
  }
  CHECK(expectedGapsOnly, "Unmapped is exactly the two gaps the decoder did not reach",
        expectedGapsOnly ? "exact" : "a byte is Unmapped where it should not be, or vice versa",
        "only sequence offsets 0x18,0x19,0x28,0x29");
  CHECK_CONTAINS(document.explain(kAkaoSequenceOffset + 0x18).title, "Not reached",
                 "an unreached gap explains why it is unreached");
  CHECK(document.regionAt(kAkaoSequenceOffset + 0x18) != nullptr &&
            contains(document.regionAt(kAkaoSequenceOffset + 0x18)->name, "unreached"),
        "an unreached gap has its own region",
        document.regionAt(kAkaoSequenceOffset + 0x18) != nullptr
            ? document.regionAt(kAkaoSequenceOffset + 0x18)->name
            : "(none)",
        "name containing \"unreached\"");

  // --- bytes outside the sequence are honest, not invented --------------------------------
  CHECK(document.roleAt(0x10) == akseq::hexdoc::ByteRole::Unknown,
        "a byte before the sequence has role Unknown", "not Unknown", "Unknown");
  CHECK_CONTAINS(document.explain(0x10).title, "program image",
                 "a byte outside the sequence still explains its region");
  CHECK_CONTAINS(document.explain(0x1FF).title, "program image",
                 "the last image byte still explains its region");

  // --- EVERY byte explains -----------------------------------------------------------------
  CHECK_EVERY_BYTE(document, "AKAO image");
  CHECK(document.noteCount() > 20, "the document has per-byte notes",
        dec(static_cast<long long>(document.noteCount())), "> 20");

  // --- live spans at ticks -----------------------------------------------------------------
  const std::vector<akseq::hexdoc::LiveSpan> atZero = document.spansAtTick(0);
  CHECK(atZero.size() == 2, "at tick 0 both tracks are executing an event",
        dec(static_cast<long long>(atZero.size())), "2");
  bool trackZeroAtZero = false;
  bool trackOneAtZero = false;
  for (const akseq::hexdoc::LiveSpan& span : atZero) {
    if (span.track == 0 && span.begin == kAkaoSequenceOffset + 0x1A && span.end == span.begin + 1) {
      trackZeroAtZero = true;
    }
    if (span.track == 1 && span.begin == kAkaoSequenceOffset + 0x2C && span.end == span.begin + 1) {
      trackOneAtZero = true;
    }
  }
  CHECK(trackZeroAtZero, "at tick 0 track 1's span is its first event (the note at +0x1A)",
        trackZeroAtZero ? "found" : "missing", "span 0x11A..0x11B on track 0");
  CHECK(trackOneAtZero, "at tick 0 track 2's span is its last tick-0 event (the note at +0x2C)",
        trackOneAtZero ? "found" : "missing", "span 0x12C..0x12D on track 1");

  const std::vector<akseq::hexdoc::LiveSpan> atTwelve = document.spansAtTick(12);
  bool tieFound = false;
  for (const akseq::hexdoc::LiveSpan& span : atTwelve) {
    if (span.track == 0 && span.begin == kAkaoSequenceOffset + 0x1B) tieFound = true;
  }
  CHECK(tieFound, "at tick 12 track 1 is executing the tie at +0x1B", tieFound ? "found" : "missing",
        "the tie's byte range");

  const std::vector<akseq::hexdoc::LiveSpan> at396 = document.spansAtTick(396);
  bool lateNoteFound = false;
  for (const akseq::hexdoc::LiveSpan& span : at396) {
    if (span.track == 0 && span.begin == kAkaoSequenceOffset + 0x22) lateNoteFound = true;
  }
  CHECK(lateNoteFound, "at tick 396 track 1 is executing the note at +0x22 (the last event at 396)",
        lateNoteFound ? "found" : "missing", "span 0x122..0x123");

  const std::vector<akseq::hexdoc::LiveSpan> late = document.spansAtTick(100000);
  bool jumpFound = false;
  for (const akseq::hexdoc::LiveSpan& span : late) {
    if (span.track == 0 && span.begin == kAkaoSequenceOffset + 0x25 &&
        span.end == span.begin + 3) {
      jumpFound = true;
    }
  }
  CHECK(jumpFound, "far past the end, track 1's span is its last event (the 3-byte Jump)",
        jumpFound ? "found" : "missing", "span 0x125..0x128");
  CHECK(document.spansAtTick(-1).empty(), "before the song, no track has a span",
        dec(static_cast<long long>(document.spansAtTick(-1).size())), "0");

  // --- read-only semantics: copy/move leave the data intact --------------------------------
  const akseq::hexdoc::HexDocument copy = document;
  CHECK(copy.bytes().size() == document.bytes().size(), "a copy holds the same bytes",
        dec(static_cast<long long>(copy.bytes().size())),
        dec(static_cast<long long>(document.bytes().size())));
  CHECK(copy.noteCount() == document.noteCount(), "a copy holds the same notes",
        dec(static_cast<long long>(copy.noteCount())),
        dec(static_cast<long long>(document.noteCount())));
  CHECK(copy.explain(kAkaoSequenceOffset + 0x1A).title ==
            document.explain(kAkaoSequenceOffset + 0x1A).title,
        "a copy explains the same byte the same way", "differs", "identical");
  akseq::hexdoc::HexDocument moved = std::move(copy);
  CHECK(moved.bytes().size() == image.size(), "a moved-from document keeps the bytes",
        dec(static_cast<long long>(moved.bytes().size())),
        dec(static_cast<long long>(image.size())));
  CHECK(moved.roleAt(kAkaoSequenceOffset + 0x20) == akseq::hexdoc::ByteRole::Operand,
        "a moved document still answers roleAt", "other", "Operand");
  CHECK(moved.spansAtTick(0).size() == 2, "a moved document still answers spansAtTick",
        dec(static_cast<long long>(moved.spansAtTick(0).size())), "2");
  CHECK(document.bytes().size() == image.size(), "the original is untouched after copy and move",
        dec(static_cast<long long>(document.bytes().size())),
        dec(static_cast<long long>(image.size())));
}

// =============================================================================
// 2. PSF container
// =============================================================================

void testPsfContainer() {
  std::printf("\n[2] PSF container: header fields, reserved bytes, zlib program, tag lines\n");
  akseq::psf::Psf parsed;
  const std::vector<std::uint8_t> file = makePsfFile(parsed);
  CHECK(!file.empty(), "the test's PSF file exists", file.empty() ? "empty" : "bytes", "bytes");
  if (file.empty()) return;
  CHECK(parsed.header.reservedSize == 0x20, "the parsed reserved size is 0x20",
        dec(parsed.header.reservedSize), dec(0x20));
  CHECK(file.size() == 16 + parsed.header.reservedSize + parsed.header.programSize +
                           parsed.tagSection.size(),
        "the file length is header + reserved + program + tags",
        dec(static_cast<long long>(file.size())),
        dec(static_cast<long long>(16 + parsed.header.reservedSize + parsed.header.programSize +
                                   parsed.tagSection.size())));

  const akseq::hexdoc::HexDocument document =
      akseq::hexdoc::HexDocument::psfContainer(file, parsed, "synthetic.minipsf");
  CHECK(!document.empty(), "the PSF document is not empty", "empty", "bytes");
  CHECK(document.info().kind == "psf", "the kind says psf", document.info().kind, "psf");
  CHECK(document.bytes().size() == file.size(), "the document holds the whole file",
        dec(static_cast<long long>(document.bytes().size())),
        dec(static_cast<long long>(file.size())));
  CHECK(!document.info().hasTimeline, "a PSF container has no timeline",
        document.info().hasTimeline ? "yes" : "no", "no");

  CHECK(document.roleAt(0) == akseq::hexdoc::ByteRole::Container,
        "the PSF header has role Container", "other", "Container");
  CHECK_CONTAINS(document.explain(0).title, "PSF", "the PSF signature explains itself");
  CHECK(document.explain(3).title.find("Version") != std::string::npos ||
            document.explain(3).title.find("version") != std::string::npos,
        "the version byte explains itself", document.explain(3).title, "a version explanation");
  CHECK_CONTAINS(document.explain(3).title, "0x01", "the version is PSF1");
  CHECK_CONTAINS(document.explain(4).title, "Reserved size",
                 "the reserved-size field explains itself");
  CHECK_CONTAINS(document.explain(8).title, "Program size",
                 "the program-size field explains itself");
  CHECK_CONTAINS(document.explain(12).title, "CRC", "the CRC field explains itself");
  CHECK(fieldOf(document.explain(12), "CRC-32") == hex(parsed.header.crc32),
        "the CRC explanation carries the parsed CRC", fieldOf(document.explain(12), "CRC-32"),
        hex(parsed.header.crc32));

  // The program payload: the serializer deflates `exe`, so the stored bytes are a zlib stream and
  // the explanation must say how large the decompressed program is.
  const std::size_t programStart = 16 + parsed.header.reservedSize;
  CHECK(document.roleAt(programStart) == akseq::hexdoc::ByteRole::ContainerData,
        "the stored program has role ContainerData", "other", "ContainerData");
  CHECK_CONTAINS(document.explain(programStart).detail, "zlib",
                 "the stored program is described as a zlib stream");
  CHECK_CONTAINS(document.explain(programStart).detail,
                 dec(static_cast<long long>(parsed.exe.size())),
                 "the program explanation says how many bytes it decompresses to");
  CHECK_CONTAINS(document.explain(16).title, "Reserved",
                 "a reserved byte falls back to its region's explanation");

  // The tag section: [TAG], then one line per tag. `rebuildTagSection` writes the signature with
  // the first tag on the same line, exactly as the FF7 fixtures do.
  const std::size_t tagStart = programStart + parsed.header.programSize;
  CHECK(document.roleAt(tagStart) == akseq::hexdoc::ByteRole::Container,
        "the tag section has role Container", "other", "Container");
  CHECK_CONTAINS(document.explain(tagStart).title, "[TAG]",
                 "the tag section's signature explains itself");
  CHECK(contains(document.info().subtitle, "tag"), "the subtitle counts the tags",
        document.info().subtitle, "a subtitle naming the tags");

  for (const auto& item : parsed.tags.items) {
    const std::string line = item.first + "=";
    const std::size_t lineAt = parsed.tagSection.empty()
                                   ? std::string::npos
                                   : std::string(reinterpret_cast<const char*>(
                                                     parsed.tagSection.data()),
                                                 parsed.tagSection.size())
                                         .find(line);
    CHECK(lineAt != std::string::npos, "the tag line for " + item.first + " is in the raw section",
          lineAt == std::string::npos ? "not found" : dec(static_cast<long long>(lineAt)),
          "an offset");
    if (lineAt == std::string::npos) continue;
    const akseq::hexdoc::ByteExplanation explanation = document.explain(tagStart + lineAt);
    CHECK_CONTAINS(explanation.title, item.first, "the tag line names its key");
    CHECK_CONTAINS(explanation.title, item.second, "the tag line carries its value");
    CHECK(fieldOf(explanation, "Key") == item.first, "the tag field is the tag's key",
          fieldOf(explanation, "Key"), item.first);
  }
  CHECK_CONTAINS(document.explain(tagStart + parsed.tagSection.size() - 2).title, "tag",
                 "the last tag byte resolves to a tag explanation");

  CHECK_EVERY_BYTE(document, "PSF container");
  CHECK(document.noteCount() >= 16 + 1 + parsed.tags.items.size(),
        "header, tag signature and one note per tag line at least",
        dec(static_cast<long long>(document.noteCount())), "> 20");
  CHECK(document.spansAtTick(0).empty(), "a PSF container has no live spans",
        dec(static_cast<long long>(document.spansAtTick(0).size())), "0");
}

// =============================================================================
// 3. SPC snapshot
// =============================================================================

void testSpcContainer() {
  std::printf("\n[3] SPC snapshot: signature, ID666/CPU header, ARAM addressing, DSP names\n");
  const std::vector<std::uint8_t> spc = makeSpcFile();
  const akseq::base::Result<akseq::codec::snes::SpcFile> loaded =
      akseq::codec::snes::loadSpc(spc);
  CHECK(loaded.ok(), "the synthetic .spc loads with the project's own loader",
        loaded.ok() ? "ok" : std::string(akseq::base::codeName(loaded.error.code)),
        "Ok");
  const akseq::hexdoc::HexDocument document =
      akseq::hexdoc::HexDocument::spcContainer(spc, "synthetic.spc");
  CHECK(!document.empty(), "the SPC document is not empty", "empty", "bytes");
  CHECK(document.info().kind == "spc", "the kind says spc", document.info().kind, "spc");
  CHECK(document.bytes().size() == spc.size(), "the document holds the whole snapshot",
        dec(static_cast<long long>(document.bytes().size())),
        dec(static_cast<long long>(spc.size())));
  CHECK(!document.info().hasTimeline, "a driver-less .spc has no timeline",
        document.info().hasTimeline ? "yes" : "no", "no");

  // --- header -----------------------------------------------------------------------------
  CHECK_CONTAINS(document.explain(0).title, "SNES-SPC700 Sound File Data",
                 "the SPC signature explains itself");
  CHECK(document.roleAt(0) == akseq::hexdoc::ByteRole::Header, "the header has role Header", "other",
        "Header");
  CHECK_CONTAINS(document.explain(0x1D).title, "0.30",
                 "the ID666 tag-format version is decoded as text");
  CHECK_CONTAINS(document.explain(0x24).title, "0x1E", "the version-minor byte is named");
  CHECK_CONTAINS(document.explain(0x25).title, "program counter",
                 "the PC field explains itself (at the offset loadSpc reads)");
  CHECK_CONTAINS(document.explain(0x25).title, "0x2A1", "the PC value is the file's");
  CHECK_CONTAINS(document.explain(0x27).title, "Register A", "register A is named");
  CHECK_CONTAINS(document.explain(0x2A).title, "Program status", "the PSW is named");
  CHECK_CONTAINS(document.explain(0x2B).title, "Stack pointer", "the stack pointer is named");
  CHECK_CONTAINS(document.explain(0x2E).title, "Synthetic SPC", "the ID666 title is decoded");
  CHECK_CONTAINS(document.explain(0x4E).title, "Synthetic Game", "the ID666 game title is decoded");

  // --- ARAM: file offset 0x100 + ARAM address ---------------------------------------------
  CHECK(document.roleAt(0x100 + 0x123) == akseq::hexdoc::ByteRole::Ram,
        "an ARAM byte has role Ram", "other", "Ram");
  CHECK(document.addressAt(0x100 + 0x123) == 0x123,
        "addressAt maps file offset 0x100+n to ARAM address n",
        hex(document.addressAt(0x100 + 0x123)), hex(0x123));
  CHECK_CONTAINS(document.explain(0x100).title, "ARAM",
                 "the start of ARAM explains itself");

  // --- S-DSP registers, by name -----------------------------------------------------------
  const std::size_t dsp = 0x10100;
  CHECK(document.roleAt(dsp + 0x0C) == akseq::hexdoc::ByteRole::Dsp,
        "a DSP register has role Dsp", "other", "Dsp");
  CHECK_CONTAINS(document.explain(dsp + 0x0C).title, "MVOLL", "DSP 0x0C is MVOLL");
  CHECK_CONTAINS(document.explain(dsp + 0x0C).title, "0x7F", "MVOLL carries the file's value");
  CHECK_CONTAINS(document.explain(dsp + 0x1C).title, "MVOLR", "DSP 0x1C is MVOLR");
  CHECK_CONTAINS(document.explain(dsp + 0x2C).title, "EVOLL", "DSP 0x2C is EVOLL");
  CHECK_CONTAINS(document.explain(dsp + 0x3C).title, "EVOLR", "DSP 0x3C is EVOLR");
  CHECK_CONTAINS(document.explain(dsp + 0x4C).title, "KON", "DSP 0x4C is KON");
  CHECK_CONTAINS(document.explain(dsp + 0x5C).title, "KOFF", "DSP 0x5C is KOFF");
  CHECK_CONTAINS(document.explain(dsp + 0x6C).title, "FLG", "DSP 0x6C is FLG");
  CHECK_CONTAINS(document.explain(dsp + 0x7C).title, "ENDX", "DSP 0x7C is ENDX");
  CHECK_CONTAINS(document.explain(dsp + 0x0D).title, "EFB", "DSP 0x0D is EFB");
  CHECK_CONTAINS(document.explain(dsp + 0x4D).title, "EON", "DSP 0x4D is EON");
  CHECK_CONTAINS(document.explain(dsp + 0x4D).title, "0xFF", "EON carries the file's mask");
  CHECK_CONTAINS(document.explain(dsp + 0x5D).title, "DIR", "DSP 0x5D is DIR");
  CHECK_CONTAINS(document.explain(dsp + 0x6D).title, "ESA", "DSP 0x6D is ESA");
  CHECK_CONTAINS(document.explain(dsp + 0x7D).title, "EDL", "DSP 0x7D is EDL");
  CHECK_CONTAINS(document.explain(dsp + 0x0F).title, "FIR", "DSP 0x0F is a FIR tap");
  CHECK_CONTAINS(document.explain(dsp + 0x04).title, "SRCN", "DSP 0x04 is SRCN");
  CHECK_CONTAINS(document.explain(dsp + 0x04).title, "voice 0", "voice 0's SRCN names its voice");
  CHECK_CONTAINS(document.explain(dsp + 0x15).title, "ADSR1", "DSP 0x15 is voice 1's ADSR1");
  CHECK_CONTAINS(document.explain(dsp + 0x29).title, "OUTX", "DSP 0x29 is voice 2's OUTX");

  // --- generic path: honest subtitle, no invented song annotations -------------------------
  CHECK_CONTAINS(document.info().subtitle, "not recognised",
                 "the subtitle says the driver was not recognised");
  CHECK(document.regionAt(0x100 + 0x123) != nullptr &&
            contains(document.regionAt(0x100 + 0x123)->name, "ARAM"),
        "an ARAM byte resolves to the ARAM region",
        document.regionAt(0x100 + 0x123) != nullptr
            ? document.regionAt(0x100 + 0x123)->name
            : "(none)",
        "a region named ARAM");
  CHECK_EVERY_BYTE(document, "SPC snapshot");

  // --- malformed input degrades, never crashes --------------------------------------------
  const std::vector<std::uint8_t> shortFile(0x40, 0x00);
  const akseq::hexdoc::HexDocument shortDocument =
      akseq::hexdoc::HexDocument::spcContainer(shortFile, "short.spc");
  CHECK(shortDocument.empty(), "a short file gives an empty document", "not empty", "empty");
  CHECK(!shortDocument.info().subtitle.empty(), "a short file's subtitle says why",
        "empty subtitle", "a reason");
  CHECK_CONTAINS(shortDocument.info().subtitle, "0x100", "the short-file reason names the header size");
  CHECK(!shortDocument.explain(0).title.empty(), "explaining a byte of an empty document still answers",
        "empty title", "a sentence");

  const std::vector<std::uint8_t> wrongSignature(0x10200, 0x00);
  const akseq::hexdoc::HexDocument wrong =
      akseq::hexdoc::HexDocument::spcContainer(wrongSignature, "wrong.spc");
  CHECK(wrong.empty(), "a file without the signature gives an empty document", "not empty", "empty");
  CHECK_CONTAINS(wrong.info().subtitle, "signature", "the missing-signature reason is named");
}

// =============================================================================
// 4. NES iNES image
// =============================================================================

void testNesRom() {
  std::printf("\n[4] iNES image: header fields, trainer, PRG/CHR, engine bank\n");
  const std::vector<std::uint8_t> rom = makeNesRom();
  const akseq::codec::nes::NesRomProbe probe = akseq::codec::nes::probeNesRom(rom);
  CHECK(probe.header.valid, "the synthetic iNES header is valid", "invalid", "valid");
  const akseq::hexdoc::HexDocument document =
      akseq::hexdoc::HexDocument::nesRom(rom, probe, "synthetic.nes");
  CHECK(!document.empty(), "the NES document is not empty", "empty", "bytes");
  CHECK(document.info().kind == "nes-rom", "the kind says nes-rom", document.info().kind, "nes-rom");
  CHECK(document.bytes().size() == rom.size(), "the document holds the whole ROM",
        dec(static_cast<long long>(document.bytes().size())),
        dec(static_cast<long long>(rom.size())));

  CHECK(document.roleAt(0) == akseq::hexdoc::ByteRole::RomHeader,
        "the iNES header has role RomHeader", "other", "RomHeader");
  CHECK_CONTAINS(document.explain(0).title, "NES", "the iNES signature explains itself");
  CHECK_CONTAINS(document.explain(4).title, "2", "the PRG bank count is the file's");
  CHECK_CONTAINS(document.explain(5).title, "CHR", "the CHR bank count explains itself");
  CHECK_CONTAINS(document.explain(6).title, "battery", "flags6 names the battery bit");
  CHECK_CONTAINS(document.explain(6).title, "trainer", "flags6 names the trainer bit");
  CHECK_CONTAINS(document.explain(6).title, "mirroring", "flags6 names the mirroring bit");
  CHECK_CONTAINS(document.explain(7).title, "mapper", "flags7 names the mapper nibble");
  CHECK_CONTAINS(document.explain(8).title, "header byte 8", "the remaining header bytes are named");

  const std::size_t trainer = 16;
  const std::size_t prgStart = trainer + 512;
  const std::size_t chrStart = prgStart + 2 * 16384;
  CHECK(document.roleAt(trainer) == akseq::hexdoc::ByteRole::RomData,
        "the trainer has role RomData", "other", "RomData");
  CHECK_CONTAINS(document.explain(trainer).title, "Trainer", "the trainer explains itself");
  CHECK_CONTAINS(document.explain(prgStart).title, "PRG",
                 "the PRG ROM region explains itself");
  CHECK_CONTAINS(document.explain(chrStart).title, "CHR",
                 "the CHR ROM region explains itself");
  CHECK_CONTAINS(document.info().subtitle, "engine bank",
                 "the subtitle names the probe's engine bank");
  CHECK_CONTAINS(document.info().subtitle, probe.detail,
                 "the subtitle carries the probe's own evidence text");

  // An engine bank region only exists when the probe identified one. The synthetic PRG is not a
  // real game, so the region is exercised by handing the builder a probe that names a bank — the
  // point is that the BUILDER uses the probe's identification rather than re-deriving it.
  akseq::codec::nes::NesRomProbe identified = probe;
  identified.game = akseq::codec::nes::NesGame::Ff1;
  identified.engineBankFileOffset = static_cast<std::uint32_t>(prgStart);
  const akseq::hexdoc::HexDocument identifiedDocument =
      akseq::hexdoc::HexDocument::nesRom(rom, identified, "synthetic.nes");
  CHECK(identifiedDocument.regionAt(prgStart) != nullptr &&
            contains(identifiedDocument.regionAt(prgStart)->name, "engine bank"),
        "the probe's engine bank becomes its own region",
        identifiedDocument.regionAt(prgStart) != nullptr
            ? identifiedDocument.regionAt(prgStart)->name
            : "(none)",
        "a region named engine bank");
  CHECK_CONTAINS(identifiedDocument.explain(prgStart).title, "ff1",
                 "the engine bank region names the game the probe identified");
  CHECK_CONTAINS(identifiedDocument.info().subtitle, "ff1",
                 "the subtitle names the identified game");

  CHECK_EVERY_BYTE(document, "iNES image");

  const std::vector<std::uint8_t> shortFile(8, 0x00);
  const akseq::hexdoc::HexDocument shortDocument =
      akseq::hexdoc::HexDocument::nesRom(shortFile, akseq::codec::nes::NesRomProbe{}, "short.nes");
  CHECK(shortDocument.empty(), "a short file gives an empty NES document", "not empty", "empty");
  CHECK_CONTAINS(shortDocument.info().subtitle, "16",
                 "the short-file reason names the header size");

  std::vector<std::uint8_t> wrongSignature(16, 0x00);
  const akseq::hexdoc::HexDocument wrong =
      akseq::hexdoc::HexDocument::nesRom(wrongSignature, akseq::codec::nes::NesRomProbe{},
                                         "wrong.nes");
  CHECK(wrong.empty(), "a file without the NES signature gives an empty document", "not empty",
        "empty");
  CHECK_CONTAINS(wrong.info().subtitle, "signature", "the missing-signature reason is named");
}

// =============================================================================
// 5. SNES cartridge image
// =============================================================================

void testSnesRom() {
  std::printf("\n[5] SNES cartridge: internal header at 0x7FC0/0xFFC0, checksums, vectors\n");
  const std::vector<std::uint8_t> lorom = makeSnesRom(0x8000, 0x7FC0);
  const akseq::hexdoc::HexDocument document =
      akseq::hexdoc::HexDocument::snesRom(lorom, "synthetic.sfc");
  CHECK(!document.empty(), "the SNES document is not empty", "empty", "bytes");
  CHECK(document.info().kind == "snes-rom", "the kind says snes-rom", document.info().kind,
        "snes-rom");
  CHECK_CONTAINS(document.info().subtitle, "LoROM", "the subtitle names the detected layout");
  CHECK_CONTAINS(document.info().subtitle, "SYNTHETIC TEST GAME",
                 "the subtitle carries the cartridge title");
  CHECK_CONTAINS(document.info().subtitle, "does not retain",
                 "the subtitle states the per-note ROM-address limit honestly");

  const std::size_t header = 0x7FC0;
  CHECK(document.roleAt(header) == akseq::hexdoc::ByteRole::RomHeader,
        "the internal header has role RomHeader", "other", "RomHeader");
  CHECK(document.roleAt(0x100) == akseq::hexdoc::ByteRole::RomData,
        "ordinary cartridge data has role RomData", "other", "RomData");
  CHECK(document.regionAt(0x100) != nullptr &&
            contains(document.regionAt(0x100)->name, "cartridge"),
        "ordinary cartridge data resolves to the cartridge region",
        document.regionAt(0x100) != nullptr ? document.regionAt(0x100)->name : "(none)",
        "a region named cartridge image");
  CHECK_CONTAINS(document.explain(header).title, "SYNTHETIC TEST GAME",
                 "the title field explains itself");
  CHECK_CONTAINS(document.explain(header + 0x15).title, "Map mode",
                 "the map mode explains itself");
  CHECK_CONTAINS(document.explain(header + 0x15).title, "0x20", "the map mode value is the file's");
  CHECK_CONTAINS(document.explain(header + 0x16).title, "Cartridge type",
                 "the cartridge type explains itself");
  CHECK_CONTAINS(document.explain(header + 0x17).title, "ROM size", "the ROM size explains itself");
  CHECK_CONTAINS(document.explain(header + 0x18).title, "SRAM", "the SRAM size explains itself");
  CHECK_CONTAINS(document.explain(header + 0x19).title, "Region", "the region byte explains itself");
  CHECK_CONTAINS(document.explain(header + 0x1A).title, "Developer",
                 "the developer id explains itself");
  CHECK_CONTAINS(document.explain(header + 0x1B).title, "version", "the mask ROM version explains");
  CHECK(fieldOf(document.explain(header + 0x1C), "Complement") == "0xEDCB",
        "the checksum complement is the file's value",
        fieldOf(document.explain(header + 0x1C), "Complement"), "0xEDCB");
  CHECK(fieldOf(document.explain(header + 0x1E), "Checksum") == "0x1234",
        "the checksum is the file's value",
        fieldOf(document.explain(header + 0x1E), "Checksum"), "0x1234");
  CHECK_CONTAINS(document.explain(header + 0x3C).title, "RESET",
                 "the reset vector explains itself");
  CHECK_CONTAINS(document.explain(header + 0x3C).title, "0x8000",
                 "the reset vector is the file's value");
  CHECK_CONTAINS(document.explain(header + 0x3E).title, "IRQ",
                 "the IRQ/BRK vector explains itself");
  CHECK_CONTAINS(document.explain(header + 0x3E).title, "0x8123",
                 "the IRQ vector is the file's value");
  CHECK_EVERY_BYTE(document, "SNES LoROM");

  // HiROM: same header content at 0xFFC0 in a 64 KiB image.
  const std::vector<std::uint8_t> hirom = makeSnesRom(0x10000, 0xFFC0);
  const akseq::hexdoc::HexDocument hiromDocument =
      akseq::hexdoc::HexDocument::snesRom(hirom, "synthetic-hi.sfc");
  CHECK_CONTAINS(hiromDocument.info().subtitle, "HiROM",
                 "the HiROM header is found at 0xFFC0");
  CHECK_CONTAINS(hiromDocument.explain(0xFFC0).title, "SYNTHETIC TEST GAME",
                 "the HiROM header is annotated");

  // A 512-byte copier header moves every cartridge offset by 0x200.
  std::vector<std::uint8_t> copier(512 + 0x8000, 0x00);
  for (std::size_t i = 0; i < copier.size(); ++i) {
    copier[i] = static_cast<std::uint8_t>((i * 11 + 7) & 0xFF);
  }
  writeAscii(copier, 512 + 0x7FC0, "COPIER HEADER GAME", 21);
  copier[512 + 0x7FC0 + 0x15] = 0x20;
  copier[512 + 0x7FC0 + 0x1C] = 0xCB;
  copier[512 + 0x7FC0 + 0x1D] = 0xED;  // complement 0xEDCB
  copier[512 + 0x7FC0 + 0x1E] = 0x34;
  copier[512 + 0x7FC0 + 0x1F] = 0x12;  // checksum 0x1234
  const akseq::hexdoc::HexDocument copierDocument =
      akseq::hexdoc::HexDocument::snesRom(copier, "synthetic-copier.sfc");
  CHECK_CONTAINS(copierDocument.info().subtitle, "copier",
                 "a 512-byte copier header is detected and named");
  CHECK_CONTAINS(copierDocument.info().subtitle, "COPIER HEADER GAME",
                 "the header after the copier block is annotated");
  CHECK_CONTAINS(copierDocument.explain(512 + 0x7FC0).title, "COPIER HEADER GAME",
                 "the internal header's offset accounts for the copier bytes");
  CHECK(copierDocument.regionAt(0) != nullptr &&
            contains(copierDocument.regionAt(0)->name, "copier"),
        "the copier header is its own region",
        copierDocument.regionAt(0) != nullptr ? copierDocument.regionAt(0)->name : "(none)",
        "a region named copier header");

  // No header at all: one honest RomData document, not invented fields.
  std::vector<std::uint8_t> garbage(0x8000, 0x00);
  for (std::size_t i = 0; i < garbage.size(); ++i) {
    garbage[i] = static_cast<std::uint8_t>((i * 3 + 1) & 0x7F);
  }
  const akseq::hexdoc::HexDocument noHeader =
      akseq::hexdoc::HexDocument::snesRom(garbage, "garbage.sfc");
  CHECK(!noHeader.empty(), "a headerless cartridge still produces a document", "empty", "bytes");
  CHECK_CONTAINS(noHeader.info().subtitle, "No valid SNES internal header",
                 "the headerless subtitle says the header test failed");
  CHECK_CONTAINS(noHeader.info().subtitle, "does not retain",
                 "the headerless subtitle still states the per-note limit");
  CHECK(noHeader.roleAt(0) == akseq::hexdoc::ByteRole::RomData,
        "a headerless cartridge's bytes are RomData", "other", "RomData");
  CHECK(!noHeader.explain(0x7FC0).title.empty(),
        "a byte at the failed header position still explains its region", "empty title", "a sentence");
  CHECK_EVERY_BYTE(noHeader, "headerless SNES");

  const akseq::hexdoc::HexDocument empty = akseq::hexdoc::HexDocument::snesRom({}, "empty.sfc");
  CHECK(empty.empty(), "an empty cartridge input gives an empty document", "not empty", "empty");
  CHECK_CONTAINS(empty.info().subtitle, "Empty", "the empty-input reason is named");
}

// =============================================================================
// 6. Degenerate and out-of-range answers
// =============================================================================

void testDegenerateInputs() {
  std::printf("\n[6] out-of-range clicks and empty documents\n");
  const akseq::codec::akao::Sequence noSequence;
  const akseq::hexdoc::HexDocument noImage =
      akseq::hexdoc::HexDocument::sequenceImage(noSequence, {}, "empty", "no image");
  CHECK(noImage.empty(), "an empty image gives an empty sequence document", "not empty", "empty");
  CHECK(noImage.info().kind == "sequence-image", "the empty document keeps its kind",
        noImage.info().kind, "sequence-image");
  CHECK(!noImage.info().subtitle.empty(), "the empty document's subtitle says why",
        "empty subtitle", "a reason");
  CHECK(noImage.regionAt(0) == nullptr, "an empty document has no regions",
        noImage.regionAt(0) != nullptr ? noImage.regionAt(0)->name : "none", "nullptr");
  CHECK(noImage.roleAt(0) == akseq::hexdoc::ByteRole::Unknown,
        "an empty document's role is Unknown", "not Unknown", "Unknown");
  CHECK(!noImage.explain(0).title.empty(), "explaining byte 0 of an empty document still answers",
        "empty title", "a sentence");
  CHECK(noImage.noteCount() == 0, "an empty document has no notes",
        dec(static_cast<long long>(noImage.noteCount())), "0");
  CHECK(noImage.spansAtTick(0).empty(), "an empty document has no spans",
        dec(static_cast<long long>(noImage.spansAtTick(0).size())), "0");

  const std::vector<std::uint8_t> image = makeAkaoImage();
  akseq::codec::akao::Sequence pastEnd;
  pastEnd.offset = static_cast<std::uint32_t>(image.size() + 0x100);
  const akseq::hexdoc::HexDocument outOfRangeSequence =
      akseq::hexdoc::HexDocument::sequenceImage(pastEnd, image, "past", "past the end");
  CHECK(outOfRangeSequence.empty(), "a sequence past the image end gives an empty document",
        "not empty", "empty");
  CHECK_CONTAINS(outOfRangeSequence.info().subtitle, "past the end",
                 "the past-the-end reason is named");

  akseq::psf::Psf emptyPsf;
  const akseq::hexdoc::HexDocument emptyPsfDocument =
      akseq::hexdoc::HexDocument::psfContainer({}, emptyPsf, "empty.psf");
  CHECK(emptyPsfDocument.empty(), "an empty PSF buffer gives an empty document", "not empty",
        "empty");
  CHECK_CONTAINS(emptyPsfDocument.info().subtitle, "16",
                 "the empty-PSF reason names the header size");

  const std::vector<std::uint8_t> shortPsf(16, 0x00);
  akseq::psf::Psf inconsistent;
  inconsistent.header.programSize = 100;
  const akseq::hexdoc::HexDocument inconsistentDocument =
      akseq::hexdoc::HexDocument::psfContainer(shortPsf, inconsistent, "bad.psf");
  CHECK(inconsistentDocument.empty(),
        "a parsed PSF that disagrees with its buffer gives an empty document", "not empty", "empty");
  CHECK_CONTAINS(inconsistentDocument.info().subtitle, "Inconsistent",
                 "the disagreement is named honestly");

  // Out-of-range clicks on a real document: an explanation, never a crash or an empty title.
  const akseq::hexdoc::HexDocument document = akseq::hexdoc::HexDocument::snesRom(makeSnesRom(0x8000, 0x7FC0), "range.sfc");
  const akseq::hexdoc::HexDocument& real = document;
  const akseq::hexdoc::ByteExplanation past = real.explain(real.bytes().size());
  CHECK_CONTAINS(past.title, "outside", "clicking one past the end says the offset is outside");
  CHECK(past.role == akseq::hexdoc::ByteRole::Unknown, "an out-of-range click is Unknown", "other",
        "Unknown");
  const akseq::hexdoc::ByteExplanation far = real.explain(0xFFFFFFFFFFFFull);
  CHECK(!far.title.empty(), "a wildly out-of-range click still answers", "empty title", "a sentence");
  CHECK(real.regionAt(0xFFFFFFFFFFFFull) == nullptr, "an out-of-range region lookup is null",
        "non-null", "nullptr");
  CHECK(real.addressAt(0xFFFFFFFFFFFFull) != 0u || real.baseAddress() == 0u,
        "an out-of-range address lookup does not crash", "crash", "a value");
}

// =============================================================================
// 7. The explanation page in Japanese (the user's "please don't forget the jp locale")
// =============================================================================

void testJapaneseExplanations() {
  std::printf("\n[7] the explanation page is localized in Japanese\n");
  const std::vector<std::uint8_t> image = makeAkaoImage();
  const akseq::codec::akao::Result<akseq::codec::akao::Sequence> decoded =
      akseq::codec::akao::decode(image, kAkaoImageVma);
  CHECK(decoded.ok(), "the hand-built AKAO image decodes",
        decoded.ok() ? "ok" : std::string(akseq::base::codeName(decoded.error.code)), "Ok");
  if (!decoded.ok()) return;

  // THE DOCUMENT IS BUILT UNDER THE LOCALE IT WILL BE READ IN. The shell rebuilds the hex sources
  // after a language change (`refreshHexView`), which is exactly this: build once per locale, then
  // explain. The English document stays byte-identical — the earlier sections and the 322-check
  // gate prove that — so here the SAME input must come out Japanese.
  akseq::loc::setLocale(akseq::loc::Locale::Japanese);
  const akseq::hexdoc::HexDocument japanese =
      akseq::hexdoc::HexDocument::sequenceImage(decoded.value, image, "synthetic.minipsf", "ja");
  const akseq::hexdoc::ByteExplanation note = japanese.explain(kAkaoSequenceOffset + 0x1A);
  CHECK_CONTAINS(note.title, "トラック1", "the ja title names the track in Japanese");
  CHECK_CONTAINS(note.title, "ティック0", "the ja title names the tick in Japanese");
  CHECK_CONTAINS(note.title, "音符 E-1",
                 "the ja title says 音符 and keeps the note name as an identifier");
  CHECK(note.title.find("Track") == std::string::npos,
        "the ja title contains no English 'Track'", note.title, "Japanese title text only");
  CHECK_CONTAINS(note.detail, "音階クラス", "the ja note rule is translated");
  CHECK(fieldOf(note, "キー") == "4",
        "the KEY field name is Japanese while its value is the identifier",
        fieldOf(note, "キー"), "4");
  CHECK(fieldOf(note, "カテゴリ") == "音符", "the CATEGORY field value is localized",
        fieldOf(note, "カテゴリ"), "音符");
  CHECK(fieldOf(note, "ティック") == "0", "the TICK field name is Japanese",
        fieldOf(note, "ティック"), "0");

  // A REGION FALLBACK is localized too: a byte outside the sequence explains the region it is in.
  const akseq::hexdoc::ByteExplanation regionByte = japanese.explain(0x10);
  CHECK_CONTAINS(regionByte.title, "プログラムイメージ", "the ja region fallback is translated");
  CHECK(regionByte.title.find("program image") == std::string::npos,
        "no English region name is left in ja", regionByte.title, "Japanese only");
  CHECK_CONTAINS(regionByte.detail, "フォーマット構造",
                 "the ja region detail is translated as well");

  // A header field title is Japanese but keeps the hex identifier.
  const akseq::hexdoc::ByteExplanation header = japanese.explain(kAkaoSequenceOffset + 0x04);
  CHECK_CONTAINS(header.title, "シーケンス ID", "the ja header field title is translated");
  CHECK_CONTAINS(header.title, "0x07", "hex spellings stay identifiers in ja");

  // An opcode mnemonic is an IDENTIFIER and stays as written.
  const akseq::hexdoc::ByteExplanation command = japanese.explain(kAkaoSequenceOffset + 0x2A);
  CHECK_CONTAINS(command.title, "ProgramChange", "the mnemonic stays an identifier in ja");
  CHECK_CONTAINS(command.title, "トラック2", "the ja command title names the track");
  CHECK_CONTAINS(command.detail, "オペランド", "the ja command detail is translated");

  // The click fallbacks are translated at CALL time, not baked into the document.
  const akseq::hexdoc::ByteExplanation outside = japanese.explain(image.size());
  CHECK_CONTAINS(outside.title, "範囲外", "the ja out-of-range title is translated");

  // The SPC/DSP side is Japanese too: the register NAME stays an identifier while the sentence
  // about it is translated.
  const std::vector<std::uint8_t> spc = makeSpcFile();
  const akseq::hexdoc::HexDocument spcJapanese =
      akseq::hexdoc::HexDocument::spcContainer(spc, "synthetic.spc");
  const akseq::hexdoc::ByteExplanation eon = spcJapanese.explain(0x10100 + 0x4D);
  CHECK_CONTAINS(eon.title, "S-DSP レジスタ", "the ja DSP register title is translated");
  CHECK_CONTAINS(eon.title, "EON", "the register name stays an identifier in ja");
  CHECK_CONTAINS(eon.detail, "エコー有効マスク", "the ja DSP register detail is translated");

  // BACK TO ENGLISH: the same input must produce the English wording again, so a language change
  // (which rebuilds the views) round-trips instead of leaving stale Japanese on screen.
  akseq::loc::setLocale(akseq::loc::Locale::English);
  const akseq::hexdoc::HexDocument english =
      akseq::hexdoc::HexDocument::sequenceImage(decoded.value, image, "synthetic.minipsf", "en");
  const akseq::hexdoc::ByteExplanation englishNote = english.explain(kAkaoSequenceOffset + 0x1A);
  CHECK_CONTAINS(englishNote.title, "Track 1, tick 0: note E-1",
                 "the English title comes back after restoring the locale");
  CHECK(fieldOf(englishNote, "Key") == "4", "the English field name comes back",
        fieldOf(englishNote, "Key"), "4");
  CHECK_CONTAINS(english.explain(image.size()).title, "outside",
                 "the English out-of-range fallback comes back");
}

}  // namespace

int main() {
  std::printf("hex_document: the hex viewer's data model, fixture-free\n");
  int failuresBefore = g_failures;
  testSequenceImage();
  std::printf("%s [1] AKAO sequence image\n", g_failures == failuresBefore ? "PASS" : "FAIL");
  failuresBefore = g_failures;
  testPsfContainer();
  std::printf("%s [2] PSF container\n", g_failures == failuresBefore ? "PASS" : "FAIL");
  failuresBefore = g_failures;
  testSpcContainer();
  std::printf("%s [3] SPC snapshot\n", g_failures == failuresBefore ? "PASS" : "FAIL");
  failuresBefore = g_failures;
  testNesRom();
  std::printf("%s [4] iNES image\n", g_failures == failuresBefore ? "PASS" : "FAIL");
  failuresBefore = g_failures;
  testSnesRom();
  std::printf("%s [5] SNES cartridge\n", g_failures == failuresBefore ? "PASS" : "FAIL");
  failuresBefore = g_failures;
  testDegenerateInputs();
  std::printf("%s [6] degenerate inputs\n", g_failures == failuresBefore ? "PASS" : "FAIL");
  failuresBefore = g_failures;
  testJapaneseExplanations();
  std::printf("%s [7] Japanese explanations\n", g_failures == failuresBefore ? "PASS" : "FAIL");

  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
