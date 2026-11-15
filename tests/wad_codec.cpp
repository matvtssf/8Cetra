// Akao Sequencer — WiiWare WAD codec tests (docs/196).
//
// SYNTHETIC SECTION (always runs, no game data). Every fixture is built in this file:
//   * a synthetic installable WAD (header, ticket, TMD, two AES-encrypted contents, footer) whose
//     ciphertexts and SHA-1 digests were computed OUTSIDE the codec, so the AES-128-CBC and SHA-1
//     implementations are checked against known-answer vectors rather than against themselves;
//   * the named refusals: too-small span, backup WAD ('Bk'), a bad type, a TMD too small for its records,
//     an implausible content count, a content that leaves its region, a footer that leaves the file;
//   * a synthetic U8 archive with a subdirectory and two files, plus its refusals;
//   * a synthetic BRSAR (SYMB name table + INFO file table + FILE bodies) and its census;
//   * the whole chain: WAD -> plaintext content -> U8 -> BRSAR -> typed audio discovery.
//
// FIXTURE-GATED SECTION: when AKSEQ_WAD_MM9 names the user's Mega Man 9 (USA) (WiiWare).wad, the real
// header, title and 11-record content table are asserted, and (when AKSEQ_WAD_COMMON_KEY names the
// console common key as 32 hex digits) every content is decrypted, verified against the TMD SHA-1 and
// walked to `rockman9.brsar`. Without AKSEQ_WAD_MM9 the test returns 3 so CTest reports SKIPPED — never
// a vacuous PASS (docs/04 §4.5).

#include "akseq/codec/wad/wad.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace {

using akseq::base::Code;
using akseq::codec::wad::decryptWadContents;
using akseq::codec::wad::discoverAudio;
using akseq::codec::wad::discoverWadAudio;
using akseq::codec::wad::parseBrsar;
using akseq::codec::wad::parseWad;
using akseq::codec::wad::readU8;
using akseq::codec::wad::sha1;
using akseq::codec::wad::WadAudioKind;
using akseq::codec::wad::WadImage;
using akseq::codec::wad::WadKeys;

int failures = 0;

void check(bool condition, const char* what) {
  if (!condition) {
    std::printf("FAIL  %s\n", what);
    ++failures;
  }
}

// ---------------------------------------------------------------------------------------------------
// Byte builders
// ---------------------------------------------------------------------------------------------------

void put32(std::vector<std::uint8_t>& out, std::size_t at, std::uint32_t value) {
  out[at] = static_cast<std::uint8_t>((value >> 24) & 0xFFu);
  out[at + 1] = static_cast<std::uint8_t>((value >> 16) & 0xFFu);
  out[at + 2] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
  out[at + 3] = static_cast<std::uint8_t>(value & 0xFFu);
}

void put16(std::vector<std::uint8_t>& out, std::size_t at, std::uint16_t value) {
  out[at] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
  out[at + 1] = static_cast<std::uint8_t>(value & 0xFFu);
}

void put64(std::vector<std::uint8_t>& out, std::size_t at, std::uint64_t value) {
  put32(out, at, static_cast<std::uint32_t>((value >> 32) & 0xFFFFFFFFu));
  put32(out, at + 4, static_cast<std::uint32_t>(value & 0xFFFFFFFFu));
}

void putBytes(std::vector<std::uint8_t>& out, std::size_t at, std::span<const std::uint8_t> bytes) {
  std::copy(bytes.begin(), bytes.end(), out.begin() + static_cast<std::ptrdiff_t>(at));
}

void putText(std::vector<std::uint8_t>& out, std::size_t at, std::string_view text) {
  std::copy(text.begin(), text.end(), out.begin() + static_cast<std::ptrdiff_t>(at));
}

std::vector<std::uint8_t> fromHex(std::string_view hex) {
  std::vector<std::uint8_t> out;
  for (std::size_t i = 0; i + 1 < hex.size(); i += 2) {
    const auto digit = [](char c) -> int {
      if (c >= '0' && c <= '9') return c - '0';
      if (c >= 'a' && c <= 'f') return c - 'a' + 10;
      if (c >= 'A' && c <= 'F') return c - 'A' + 10;
      return -1;
    };
    const int high = digit(hex[i]);
    const int low = digit(hex[i + 1]);
    if (high < 0 || low < 0) return {};
    out.push_back(static_cast<std::uint8_t>((high << 4) | low));
  }
  return out;
}

std::array<std::uint8_t, 20> digest(std::span<const std::uint8_t> bytes) { return sha1(bytes); }

std::uint64_t alignUp(std::uint64_t value, std::uint64_t align) { return (value + align - 1) & ~(align - 1); }

// ---------------------------------------------------------------------------------------------------
// Synthetic WADs
// ---------------------------------------------------------------------------------------------------

struct SyntheticContent {
  std::uint32_t id = 0;
  std::uint16_t index = 0;
  std::uint16_t type = 0x0001;
  std::vector<std::uint8_t> stored;      // what the content region holds (ciphertext or plaintext)
  std::array<std::uint8_t, 20> sha1{};   // of the PLAINTEXT
};

// Build an installable WAD around `contents`, using the documented 0x40-byte section alignment. The
// ticket carries `titleId`/`encryptedTitleKey`; the caller decides what the bytes mean.
std::vector<std::uint8_t> buildWad(const std::vector<SyntheticContent>& contents, std::uint64_t titleId,
                                   std::span<const std::uint8_t> encryptedTitleKey,
                                   std::uint16_t bootIndex, std::string_view footer) {
  constexpr std::uint32_t kCertificateSize = 0x40;
  constexpr std::uint32_t kTicketSize = 0x2A4;
  const std::uint32_t tmdSize = static_cast<std::uint32_t>(0x1E4 + 36 * contents.size());
  std::uint64_t contentSize = 0;
  for (const auto& content : contents) contentSize += alignUp(content.stored.size(), 0x40);
  const std::uint32_t footerSize = static_cast<std::uint32_t>(footer.empty() ? 0 : 0x20);

  const std::uint64_t certificateOffset = 0x40;
  const std::uint64_t ticketOffset = alignUp(certificateOffset + kCertificateSize, 0x40);
  const std::uint64_t tmdOffset = alignUp(ticketOffset + kTicketSize, 0x40);
  const std::uint64_t contentOffset = alignUp(tmdOffset + tmdSize, 0x40);
  const std::uint64_t footerOffset = contentOffset + contentSize;
  std::vector<std::uint8_t> wad(static_cast<std::size_t>(footerOffset + footerSize), 0);

  put32(wad, 0x00, 0x20);
  putText(wad, 0x04, "Is");
  put16(wad, 0x06, 0);
  put32(wad, 0x08, kCertificateSize);
  put32(wad, 0x0C, 0);
  put32(wad, 0x10, kTicketSize);
  put32(wad, 0x14, tmdSize);
  put32(wad, 0x18, static_cast<std::uint32_t>(contentSize));
  put32(wad, 0x1C, footerSize);

  // Ticket: signature type, the encrypted title key at 0x1BF, the title id at 0x1DC (the key's IV).
  put32(wad, static_cast<std::size_t>(ticketOffset), 0x00010001u);
  putBytes(wad, static_cast<std::size_t>(ticketOffset + 0x1BF), encryptedTitleKey);
  put64(wad, static_cast<std::size_t>(ticketOffset + 0x1DC), titleId);

  // TMD.
  put32(wad, static_cast<std::size_t>(tmdOffset), 0x00010001u);
  putText(wad, static_cast<std::size_t>(tmdOffset + 0x140), "Root-CA00000001-CP00000004");
  put64(wad, static_cast<std::size_t>(tmdOffset + 0x184), 0x0000000100000025ull);
  put64(wad, static_cast<std::size_t>(tmdOffset + 0x18C), titleId);
  put32(wad, static_cast<std::size_t>(tmdOffset + 0x194), 0x00000001u);
  put16(wad, static_cast<std::size_t>(tmdOffset + 0x198), 0x3031u);
  put16(wad, static_cast<std::size_t>(tmdOffset + 0x19C), 0x0001u);
  put16(wad, static_cast<std::size_t>(tmdOffset + 0x1DC), 0x0001u);
  put16(wad, static_cast<std::size_t>(tmdOffset + 0x1DE), static_cast<std::uint16_t>(contents.size()));
  put16(wad, static_cast<std::size_t>(tmdOffset + 0x1E0), bootIndex);
  for (std::size_t i = 0; i < contents.size(); ++i) {
    const std::size_t record = static_cast<std::size_t>(tmdOffset + 0x1E4 + 36 * i);
    put32(wad, record, contents[i].id);
    put16(wad, record + 4, contents[i].index);
    put16(wad, record + 6, contents[i].type);
    put64(wad, record + 8, contents[i].stored.size());
    putBytes(wad, record + 16, contents[i].sha1);
  }

  std::uint64_t at = contentOffset;
  for (const auto& content : contents) {
    putBytes(wad, static_cast<std::size_t>(at), content.stored);
    at += alignUp(content.stored.size(), 0x40);
  }
  if (!footer.empty()) {
    putText(wad, static_cast<std::size_t>(footerOffset), footer);
  }
  return wad;
}

// The known-answer vectors use a key GENERATED AT RUNTIME (bytes 00..0F) -- no key string is stored in the tree,
// and it is not a Wii console key or usable against a retail WAD. TITLE ID = 00010001-"test", TITLE KEY = 10 11
// .. 1F, plaintext 0 = bytes 00..1F (index 0), plaintext 1 = "AKSEQWADTEST!!!!" (index 1). The three ciphertexts
// were produced outside this codec (PowerShell AES-CBC) so a wrong S-box, key schedule or IV shows up as a failed
// digest, not as a self-consistent round trip.
constexpr std::uint64_t kTestTitleId = 0x0001000174657374ull;
constexpr std::string_view kEncryptedTitleKey = "F0693FD2FDD4ED894D5DB57381476C82";
constexpr std::string_view kCipher0 = "9C54D571702CFA0F03F36215676BAB789A63A498DC7C686744FB94A9243E9409";
constexpr std::string_view kCipher1 = "ABB022B4FBF71F1D1992C2B3601488C2";

std::vector<std::uint8_t> plaintext0() {
  std::vector<std::uint8_t> bytes(32);
  for (std::size_t i = 0; i < bytes.size(); ++i) bytes[i] = static_cast<std::uint8_t>(i);
  return bytes;
}

std::vector<std::uint8_t> plaintext1() {
  const std::string text = "AKSEQWADTEST!!!!";
  return std::vector<std::uint8_t>(text.begin(), text.end());
}

std::vector<std::uint8_t> buildEncryptedTestWad() {
  SyntheticContent first;
  first.id = 0;
  first.index = 0;
  first.stored = fromHex(kCipher0);
  first.sha1 = digest(plaintext0());
  SyntheticContent second;
  second.id = 1;
  second.index = 1;
  second.stored = fromHex(kCipher1);
  second.sha1 = digest(plaintext1());
  const auto encryptedTitleKey = fromHex(kEncryptedTitleKey);
  return buildWad({first, second}, kTestTitleId, encryptedTitleKey, 1, "AKSEQ-WAD-TEST");
}

WadKeys testKeys() {
  WadKeys keys;
  // Generated here, not stored: a test AES key, not a console key.
  for (std::size_t i = 0; i < keys.commonKey.size(); ++i) {
    keys.commonKey[i] = static_cast<std::uint8_t>(i);
  }
  return keys;
}

// A WAD whose single content is the given PLAINTEXT, with the TMD record holding its real SHA-1: the
// discovery path treats it exactly like a decrypted retail WAD.
std::vector<std::uint8_t> buildPlainWad(std::span<const std::uint8_t> contentBytes) {
  SyntheticContent content;
  content.id = 0;
  content.index = 0;
  content.stored.assign(contentBytes.begin(), contentBytes.end());
  content.sha1 = digest(contentBytes);
  const std::array<std::uint8_t, 16> noKey{};
  return buildWad({content}, 0x0001000174657374ull, noKey, 0, {});
}

// ---------------------------------------------------------------------------------------------------
// Synthetic U8
// ---------------------------------------------------------------------------------------------------

std::vector<std::uint8_t> buildU8() {
  // nodes: 0 root dir (4 nodes), 1 "data" dir (child: node 2), 2 "data/a.bin", 3 "b.bin".
  constexpr std::size_t kRoot = 0x20;
  constexpr std::size_t kNodeCount = 4;
  constexpr std::size_t kStringBase = kRoot + 12 * kNodeCount;
  const std::string strings = std::string("\0data\0a.bin\0b.bin", 17);
  const std::size_t dataOffset = 0x80;
  std::vector<std::uint8_t> archive(dataOffset + 8, 0);
  put32(archive, 0x00, 0x55AA382Du);
  put32(archive, 0x04, static_cast<std::uint32_t>(kRoot));
  put32(archive, 0x08, 0x20);
  put32(archive, 0x0C, static_cast<std::uint32_t>(dataOffset));
  putText(archive, kStringBase, strings);
  // node 0: dir "", parent 0, size = total node count
  put32(archive, kRoot + 0x00, 0x01000000u | 0x000000u);
  put32(archive, kRoot + 0x04, 0);
  put32(archive, kRoot + 0x08, static_cast<std::uint32_t>(kNodeCount));
  // node 1: dir "data" (name offset 1), parent 0, end index 3 (one past its child node 2)
  put32(archive, kRoot + 12 + 0x00, 0x01000001u);
  put32(archive, kRoot + 12 + 0x04, 0);
  put32(archive, kRoot + 12 + 0x08, 3);
  // node 2: file "a.bin" (name offset 6) at 0x80, 4 bytes
  put32(archive, kRoot + 24 + 0x00, 0x00000006u);
  put32(archive, kRoot + 24 + 0x04, static_cast<std::uint32_t>(dataOffset));
  put32(archive, kRoot + 24 + 0x08, 4);
  // node 3: file "b.bin" (name offset 12) at 0x84, 3 bytes
  put32(archive, kRoot + 36 + 0x00, 0x0000000Cu);
  put32(archive, kRoot + 36 + 0x04, static_cast<std::uint32_t>(dataOffset + 4));
  put32(archive, kRoot + 36 + 0x08, 3);
  putText(archive, dataOffset, "AAAA");
  putText(archive, dataOffset + 4, "BBB");
  return archive;
}

// ---------------------------------------------------------------------------------------------------
// Synthetic BRSAR
// ---------------------------------------------------------------------------------------------------

std::vector<std::uint8_t> buildBrsar() {
  // SYMB: 8-byte header + 8-byte file-name-table reference, table at +0x1C, names after it.
  constexpr std::uint32_t kSymbOffset = 0x40;
  constexpr std::uint32_t kSymbSize = 0x40;
  constexpr std::uint32_t kInfoOffset = kSymbOffset + kSymbSize;  // 0x80
  constexpr std::uint32_t kInfoSize = 0x60;
  constexpr std::uint32_t kFileOffset = kInfoOffset + kInfoSize;  // 0xE0
  constexpr std::uint32_t kFileSize = 0xA0;                       // 0x20 header + two 0x40 bodies
  const std::uint32_t total = kFileOffset + kFileSize;

  std::vector<std::uint8_t> archive(total, 0);
  putText(archive, 0x00, "RSAR");
  put16(archive, 0x04, 0xFEFF);
  put16(archive, 0x06, 0x0104);
  put32(archive, 0x08, total);
  put16(archive, 0x0C, 0x40);
  put16(archive, 0x0E, 3);
  put32(archive, 0x10, kSymbOffset);
  put32(archive, 0x14, kSymbSize);
  put32(archive, 0x18, kInfoOffset);
  put32(archive, 0x1C, kInfoSize);
  put32(archive, 0x20, kFileOffset);
  put32(archive, 0x24, kFileSize);

  // SYMB: magic, size, name-table offset (relative to SYMB + 8) = 0x14 -> table at 0x5C.
  putText(archive, kSymbOffset, "SYMB");
  put32(archive, kSymbOffset + 0x04, kSymbSize);
  put32(archive, kSymbOffset + 0x08, 0x14);
  const std::size_t nameTable = kSymbOffset + 8 + 0x14;  // 0x5C
  put32(archive, nameTable, 2);
  put32(archive, nameTable + 4, 0x20);  // "BANK_TEST" at SYMB+8+0x20
  put32(archive, nameTable + 8, 0x2A);  // "SEQ_TEST" at SYMB+8+0x2A
  putText(archive, kSymbOffset + 8 + 0x20, "BANK_TEST");
  putText(archive, kSymbOffset + 8 + 0x2A, "SEQ_TEST");

  // INFO: magic, size, then DataRefs. The file-table reference is the one at +0x20 (type 1 = offset).
  putText(archive, kInfoOffset, "INFO");
  put32(archive, kInfoOffset + 0x04, kInfoSize);
  for (std::size_t ref = 0; ref < 6; ++ref) {
    const std::size_t at = kInfoOffset + 0x08 + 8 * ref;
    archive[at] = 1;  // reference type: offset
    put32(archive, at + 4, 0);
  }
  // The file table goes AFTER the six INFO header references (which end at +0xB8), so writing it at
  // INFO + 8 + 0x30 cannot overwrite the reference that points at it.
  put32(archive, kInfoOffset + 0x24, 0x30);
  put32(archive, kInfoOffset + 8 + 0x30, 3);

  // FILE: magic, size, 0x18 padding, then RSEQ (0x40 bytes) and RBNK (0x40 bytes) bodies.
  putText(archive, kFileOffset, "FILE");
  put32(archive, kFileOffset + 0x04, kFileSize);
  putText(archive, kFileOffset + 0x20, "RSEQ");
  put16(archive, kFileOffset + 0x24, 0xFEFF);
  put16(archive, kFileOffset + 0x26, 0x0100);
  put32(archive, kFileOffset + 0x28, 0x40);
  putText(archive, kFileOffset + 0x60, "RBNK");
  put16(archive, kFileOffset + 0x64, 0xFEFF);
  put16(archive, kFileOffset + 0x66, 0x0102);
  put32(archive, kFileOffset + 0x68, 0x40);
  return archive;
}

std::vector<std::uint8_t> buildU8WithBrsar() {
  // A one-file U8 whose member is the synthetic BRSAR, so the synthetic chain reaches audio the same
  // way a real .app content does.
  const auto brsar = buildBrsar();
  constexpr std::size_t kRoot = 0x20;
  constexpr std::size_t kNodeCount = 2;
  constexpr std::size_t kStringBase = kRoot + 12 * kNodeCount;
  const std::string strings = std::string("\0test.brsar", 11);
  const std::size_t dataOffset = 0x80;
  std::vector<std::uint8_t> archive(dataOffset + brsar.size(), 0);
  put32(archive, 0x00, 0x55AA382Du);
  put32(archive, 0x04, static_cast<std::uint32_t>(kRoot));
  put32(archive, 0x08, 0x20);
  put32(archive, 0x0C, static_cast<std::uint32_t>(dataOffset));
  putText(archive, kStringBase, strings);
  put32(archive, kRoot + 0x00, 0x01000000u);
  put32(archive, kRoot + 0x04, 0);
  put32(archive, kRoot + 0x08, static_cast<std::uint32_t>(kNodeCount));
  put32(archive, kRoot + 12 + 0x00, 0x00000001u);  // "test.brsar" at string offset 1
  put32(archive, kRoot + 12 + 0x04, static_cast<std::uint32_t>(dataOffset));
  put32(archive, kRoot + 12 + 0x08, static_cast<std::uint32_t>(brsar.size()));
  putBytes(archive, dataOffset, brsar);
  return archive;
}

// ---------------------------------------------------------------------------------------------------
// Checks
// ---------------------------------------------------------------------------------------------------

void checkSha1Vectors() {
  const std::string abc = "abc";
  const auto abcDigest = sha1(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(abc.data()), abc.size()));
  const auto expectedAbc = fromHex("A9993E364706816ABA3E25717850C26C9CD0D89D");
  check(std::equal(abcDigest.begin(), abcDigest.end(), expectedAbc.begin()),
        "SHA-1(\"abc\") equals the published digest");
  const auto emptyDigest = sha1({});
  const auto expectedEmpty = fromHex("DA39A3EE5E6B4B0D3255BFEF95601890AFD80709");
  check(std::equal(emptyDigest.begin(), emptyDigest.end(), expectedEmpty.begin()),
        "SHA-1(\"\") equals the published digest");
  // The two known ciphertext/plaintext vectors are also the AES check: their digests must be the TMD
  // records, which the decryption test below asserts.
  const auto one = digest(plaintext0());
  const auto expectedOne = fromHex("AE5BD8EFEA5322C4D9986D06680A781392F9A642");
  check(std::equal(one.begin(), one.end(), expectedOne.begin()), "plaintext 0 digest vector");
}

void checkWadSyntheticAndRefusals() {
  const auto wad = buildEncryptedTestWad();
  check(wad.size() == 0x620, "the synthetic WAD is the size the layout predicts");
  const auto parsed = parseWad(wad);
  check(parsed.ok(), "the synthetic WAD parses");
  if (parsed.ok()) {
    const auto& image = parsed.value;
    check(image.header.headerSize == 0x20 && image.header.type == "Is" && image.header.version == 0,
          "synthetic header size/type/version");
    check(image.header.certificateSize == 0x40 && image.header.ticketSize == 0x2A4 &&
              image.header.titleMetadataSize == 0x22C && image.header.contentSize == 0x80 &&
              image.header.footerSize == 0x20,
          "synthetic section sizes");
    check(image.header.certificateOffset == 0x40 && image.header.ticketOffset == 0x80 &&
              image.header.titleMetadataOffset == 0x340 && image.header.contentOffset == 0x580 &&
              image.header.footerOffset == 0x600 && image.storedEnd == 0x620,
          "synthetic sections land on the documented 0x40-byte alignment");
    check(image.title.titleId == kTestTitleId && image.title.contentCount == 2 && image.title.bootIndex == 1,
          "synthetic title id / content count / boot index");
    check(image.title.issuer == "Root-CA00000001-CP00000004", "synthetic TMD issuer");
    check(image.contents.size() == 2, "synthetic content table has two records");
    if (image.contents.size() == 2) {
      check(image.contents[0].index == 0 && image.contents[0].offset == 0x580 && image.contents[0].size == 32 &&
                !image.contents[0].bootContent,
            "synthetic content 0 offset/size");
      check(image.contents[1].index == 1 && image.contents[1].offset == 0x5C0 && image.contents[1].size == 16 &&
                image.contents[1].bootContent,
            "synthetic content 1 offset/size and boot flag");
    }
    bool footerNote = false;
    for (const auto& note : image.notes) footerNote = footerNote || note.find("AKSEQ-WAD-TEST") != std::string::npos;
    check(footerNote, "the footer build stamp is reported");
  }

  check(!parseWad({}).ok(), "an empty span is refused");
  const std::vector<std::uint8_t> tiny(0x10, 0);
  check(parseWad(tiny).error.code == Code::TooSmall, "a span shorter than the header is TooSmall");

  {
    auto backup = wad;
    backup[4] = 'B';
    backup[5] = 'k';
    const auto refused = parseWad(backup);
    check(refused.error.code == Code::UnsupportedVersion &&
              refused.error.detail.find("BACKUP") != std::string::npos,
          "a backup WAD ('Bk') is refused by name");
  }
  {
    auto other = wad;
    other[4] = 'X';
    other[5] = 'Y';
    check(parseWad(other).error.code == Code::BadSignature, "an unknown type is BadSignature");
  }
  {
    auto truncated = wad;
    truncated.resize(0x100);
    check(parseWad(truncated).error.code == Code::CorruptHeader, "a truncated WAD is CorruptHeader");
  }
  {
    auto tinyTmd = wad;
    put32(tinyTmd, 0x14, 0x100);
    check(parseWad(tinyTmd).error.code == Code::CorruptHeader, "a TMD smaller than its header is refused");
  }
  {
    auto implausible = wad;
    put16(implausible, 0x340 + 0x1DE, 0xFFFF);
    const auto refused = parseWad(implausible);
    check(refused.error.code == Code::CorruptHeader &&
              refused.error.detail.find("implausible content count") != std::string::npos,
          "an implausible content count is refused by name");
  }
  {
    auto overflow = wad;
    put64(overflow, 0x340 + 0x1E4 + 8, 0x1000);
    check(parseWad(overflow).error.code == Code::CorruptHeader, "a content that leaves its region is refused");
  }
  {
    auto footer = wad;
    put32(footer, 0x1C, 0x1000);
    const auto refused = parseWad(footer);
    check(refused.error.code == Code::CorruptHeader &&
              refused.error.detail.find("footer") != std::string::npos,
          "a footer that leaves the file is refused by name");
  }
}

void checkU8Synthetic() {
  const auto archive = buildU8();
  const auto members = readU8(archive);
  check(members.ok(), "the synthetic U8 parses");
  if (members.ok()) {
    check(members.value.size() == 2, "the synthetic U8 has two files");
    if (members.value.size() == 2) {
      check(members.value[0].path == "data/a.bin" && members.value[0].offset == 0x80 &&
                members.value[0].size == 4,
            "the subdirectory file is listed with its full path and absolute offset");
      check(members.value[1].path == "b.bin" && members.value[1].offset == 0x84 && members.value[1].size == 3,
            "the root file is listed");
    }
  }
  {
    auto bad = archive;
    put32(bad, 0, 0xDEADBEEF);
    check(readU8(bad).error.code == Code::BadSignature, "a non-U8 has BadSignature");
  }
  {
    auto bad = archive;
    put32(bad, 0x20 + 0x08, 0x7FFFFFFF);
    check(readU8(bad).error.code == Code::CorruptHeader, "an implausible node count is refused");
  }
  {
    auto bad = archive;
    put32(bad, 0x20 + 12 + 0x08, 1);  // the "data" directory's end is at/before itself: a loop
    check(readU8(bad).error.code == Code::CorruptHeader, "a directory range that does not advance is refused");
  }
  {
    auto empty = archive;
    put32(empty, 0x20 + 12 + 0x08, 2);  // an EMPTY directory (end == first child) is legal
    check(readU8(empty).ok(), "an empty subdirectory is accepted");
  }
  {
    auto bad = archive;
    put32(bad, 0x20 + 24 + 0x08, 0x1000);  // a.bin's body now leaves the archive
    check(readU8(bad).error.code == Code::CorruptHeader, "a member body that leaves the archive is refused");
  }
  {
    auto bad = archive;
    std::fill(bad.begin() + 0x50, bad.begin() + 0x80, 'Z');  // no NUL left before the data offset
    check(readU8(bad).error.code == Code::CorruptHeader, "a non-NUL-terminated name is refused");
  }
}

void checkBrsarSynthetic() {
  const auto archive = buildBrsar();
  const auto summary = parseBrsar(archive);
  check(summary.ok(), "the synthetic BRSAR parses");
  if (summary.ok()) {
    check(summary.value.version == 0x0104 && summary.value.fileSize == archive.size(),
          "BRSAR version and declared size");
    check(summary.value.nameCount == 2 && summary.value.names.size() == 2 &&
              summary.value.names[0] == "BANK_TEST" && summary.value.names[1] == "SEQ_TEST",
          "the SYMB file-name table is read in index order");
    check(summary.value.fileCount == 3, "the INFO file-table count is read");
    check(summary.value.sequenceCount == 1 && summary.value.bankCount == 1 &&
              summary.value.waveCount == 0 && summary.value.waveArchiveCount == 0,
          "the FILE census classifies the bodies");
  }
  {
    auto bad = archive;
    bad[0] = 'X';
    check(parseBrsar(bad).error.code == Code::BadSignature, "a non-RSAR has BadSignature");
  }
  {
    auto bad = archive;
    put32(bad, 0x08, 0x7FFFFFFF);
    check(parseBrsar(bad).error.code == Code::CorruptHeader, "a BRSAR whose declared size overruns is refused");
  }
  {
    auto bad = archive;
    put32(bad, 0x10, 0x7FFFFFF0);  // SYMB offset
    check(parseBrsar(bad).error.code == Code::CorruptHeader, "a section that leaves the archive is refused");
  }
}

void checkDecryptionSynthetic() {
  const auto wad = buildEncryptedTestWad();
  const auto parsed = parseWad(wad);
  check(parsed.ok(), "the encrypted synthetic WAD parses");
  if (!parsed.ok()) return;

  const auto decrypted = decryptWadContents(parsed.value, wad, testKeys());
  check(decrypted.ok(), "the synthetic WAD decrypts with the test key");
  if (decrypted.ok()) {
    check(decrypted.value.titleKeyDecrypted, "the title key is decrypted");
    check(decrypted.value.contents.size() == 2, "both contents decrypt");
    if (decrypted.value.contents.size() == 2) {
      check(decrypted.value.contents[0].sha1Verified && decrypted.value.contents[0].bytes == plaintext0(),
            "content 0 decrypts to the known plaintext and matches its TMD SHA-1");
      check(decrypted.value.contents[1].sha1Verified && decrypted.value.contents[1].bytes == plaintext1(),
            "content 1 decrypts to the known plaintext (CBC chaining across contents/IVs)");
    }
  }
  {
    WadKeys wrong;
    wrong.commonKey.fill(0xAA);
    const auto attempt = decryptWadContents(parsed.value, wad, wrong);
    check(attempt.ok(), "a wrong key is an OK result, not a corrupt file");
    if (attempt.ok()) {
      bool anyVerified = false;
      for (const auto& content : attempt.value.contents) anyVerified = anyVerified || content.sha1Verified;
      check(!anyVerified, "a wrong key verifies none of the contents against the TMD SHA-1");
    }
  }
  {
    const WadKeys none;
    check(!none.valid(), "an all-zero key is not a key");
    check(decryptWadContents(parsed.value, wad, none).error.code == Code::UnsupportedValue,
          "a missing common key is refused by name");
  }
  {
    auto damaged = wad;
    damaged[0x580] ^= 0xFF;
    const auto attempt = decryptWadContents(parsed.value, damaged, testKeys());
    check(attempt.ok() && !attempt.value.contents[0].sha1Verified,
          "a flipped ciphertext byte fails the content's SHA-1 instead of being accepted");
  }
}

void checkDiscoverySynthetic() {
  // WAD -> plaintext content -> U8 -> BRSAR -> typed discovery, with no game data.
  const auto u8 = buildU8WithBrsar();
  const auto wad = buildPlainWad(u8);
  const auto parsed = parseWad(wad);
  check(parsed.ok(), "the plaintext synthetic WAD parses");
  if (!parsed.ok()) return;
  const auto discovery = discoverWadAudio(parsed.value, wad);
  check(discovery.ok(), "discovery runs over the synthetic WAD");
  if (discovery.ok()) {
    check(!discovery.value.contentsEncrypted, "a plaintext WAD is not reported as encrypted");
    check(discovery.value.audioFound, "the synthetic chain finds audio");
    bool found = false;
    for (const auto& asset : discovery.value.assets) {
      if (asset.kind == WadAudioKind::JAudio2Archive && asset.name == "test.brsar" &&
          asset.container == "content 0/test.brsar") {
        found = true;
        check(asset.size == buildBrsar().size(), "the discovered BRSAR keeps its size");
      }
    }
    check(found, "the BRSAR inside the U8 is reported with its member name and container");
    check(!discovery.value.unsupported.empty(), "JAudio2 decoding is reported as unsupported BY NAME");
    bool censusNote = false;
    for (const auto& note : discovery.value.notes) {
      censusNote = censusNote || note.find("1 RSEQ sequences") != std::string::npos;
    }
    check(censusNote, "the BRSAR census is reported in the notes");
  }
  {
    const auto empty = discoverAudio({}, "nothing");
    check(empty.ok() && !empty.value.audioFound, "an empty blob yields an OK empty discovery");
  }
  {
    const auto direct = discoverAudio(buildBrsar(), "direct.brsar");
    check(direct.ok() && direct.value.audioFound && direct.value.assets.size() == 1,
          "a bare BRSAR blob is discovered directly");
  }
}

// ---------------------------------------------------------------------------------------------------
// Fixture-gated section
// ---------------------------------------------------------------------------------------------------

std::string readEnv(const char* name) {
#ifdef _MSC_VER
  char* buffer = nullptr;
  std::size_t size = 0;
  if (_dupenv_s(&buffer, &size, name) != 0 || buffer == nullptr) return {};
  std::string value(buffer);
  std::free(buffer);
  return value;
#else
  const char* value = std::getenv(name);
  return value == nullptr ? std::string{} : std::string(value);
#endif
}

std::vector<std::uint8_t> readFile(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return {};
  return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

struct ExpectedContent {
  std::uint16_t index;
  std::uint16_t type;
  std::uint64_t offset;
  std::uint64_t size;
};

void checkFixtureContents(const WadImage& image) {
  const ExpectedContent expected[] = {
      {0, 0x0001, 0x00001080, 0x00014F00}, {1, 0x0001, 0x00015F80, 0x00155660},
      {2, 0x0001, 0x0016B600, 0x005EA9CC}, {3, 0x8001, 0x00756000, 0x000F7E8A},
      {4, 0x0001, 0x0084DEC0, 0x00007B13}, {5, 0x8001, 0x00855A00, 0x0020E900},
      {6, 0x8001, 0x00A64300, 0x0005A8C0}, {7, 0x8001, 0x00ABEBC0, 0x0001B740},
      {8, 0x0001, 0x00ADA300, 0x0007ABB8}, {9, 0x8001, 0x00B54EC0, 0x0037ADFC},
      {10, 0x0001, 0x00ECFCC0, 0x0004C500},
  };
  check(image.contents.size() == 11, "the MM9 WAD has 11 content records");
  if (image.contents.size() != 11) return;
  bool table = true;
  for (std::size_t i = 0; i < 11; ++i) {
    table = table && image.contents[i].index == expected[i].index &&
            image.contents[i].type == expected[i].type && image.contents[i].offset == expected[i].offset &&
            image.contents[i].size == expected[i].size;
  }
  check(table, "every MM9 content record matches the measured table (index/type/offset/size)");
  check(image.contents[10].bootContent, "content 10 is the TMD's boot content");
  std::size_t shared = 0;
  for (const auto& content : image.contents) shared += content.shared ? 1u : 0u;
  check(shared == 5, "five of the 11 contents are shared (System Menu) contents");
}

int checkFixture() {
  const std::string wadPath = readEnv("AKSEQ_WAD_MM9");
  if (wadPath.empty()) {
    std::printf("SKIP  fixture-gated section (set AKSEQ_WAD_MM9 to the Mega Man 9 WAD path)\n");
    return 3;
  }
  const auto bytes = readFile(wadPath);
  check(!bytes.empty(), "the AKSEQ_WAD_MM9 fixture is readable");
  if (bytes.empty()) return 1;
  const auto parsed = parseWad(bytes);
  check(parsed.ok(), "the real MM9 WAD parses");
  if (!parsed.ok()) {
    std::printf("      refusal: %s\n", parsed.error.detail.c_str());
    return 1;
  }
  const WadImage& image = parsed.value;
  check(image.header.headerSize == 0x20 && image.header.type == "Is" && image.header.version == 0,
        "MM9 header: size 0x20, type \"Is\", version 0");
  check(image.header.certificateSize == 0xA00 && image.header.reserved == 0 &&
            image.header.ticketSize == 0x2A4 && image.header.titleMetadataSize == 0x370 &&
            image.header.contentSize == 0xF1B140 && image.header.footerSize == 0x14F00,
        "MM9 header section sizes");
  check(image.header.certificateOffset == 0x40 && image.header.ticketOffset == 0xA40 &&
            image.header.titleMetadataOffset == 0xD00 && image.header.contentOffset == 0x1080 &&
            image.header.footerOffset == 0xF1C1C0 && image.storedEnd == bytes.size(),
        "MM9 section offsets end exactly at the file size");
  check(image.title.titleId == 0x0001000157523945ull, "MM9 title id is 00010001-57523945 (\"WR9E\")");
  check(image.title.issuer == "Root-CA00000001-CP00000004", "MM9 TMD issuer");
  check(image.title.titleVersion == 1 && image.title.contentCount == 11 && image.title.bootIndex == 10,
        "MM9 title version 1, 11 contents, boot index 10");
  check(image.title.region == 1, "MM9 region 1 (USA)");
  bool footerNote = false;
  for (const auto& note : image.notes) footerNote = footerNote || note.find("rm9_080910_us_release") != std::string::npos;
  check(footerNote, "MM9 footer build stamp is reported");
  checkFixtureContents(image);

  // Without a key the stored bytes are ciphertext: discovery must say so by name, never report an
  // empty archive as if the WAD had no audio.
  const auto encryptedDiscovery = discoverWadAudio(image, bytes);
  check(encryptedDiscovery.ok(), "discovery over the encrypted MM9 WAD returns a result");
  if (encryptedDiscovery.ok()) {
    check(encryptedDiscovery.value.contentsEncrypted, "the MM9 WAD contents are reported as encrypted");
    check(!encryptedDiscovery.value.audioFound, "no audio is claimed from ciphertext");
    check(!encryptedDiscovery.value.unsupported.empty(),
          "the encrypted case names what the caller must do (supply the common key)");
  }

  const std::string keyHex = readEnv("AKSEQ_WAD_COMMON_KEY");
  if (keyHex.empty()) {
    std::printf("SKIP  keyed audio discovery (set AKSEQ_WAD_COMMON_KEY to the 32-hex-digit common key)\n");
    return failures == 0 ? 0 : 1;
  }
  const auto keyBytes = fromHex(keyHex);
  check(keyBytes.size() == 16, "AKSEQ_WAD_COMMON_KEY is 16 bytes of hex");
  if (keyBytes.size() != 16) return 1;
  WadKeys keys;
  std::copy(keyBytes.begin(), keyBytes.end(), keys.commonKey.begin());
  const auto decrypted = decryptWadContents(image, bytes, keys);
  check(decrypted.ok(), "the MM9 contents decrypt");
  if (!decrypted.ok()) {
    std::printf("      refusal: %s\n", decrypted.error.detail.c_str());
    return 1;
  }
  check(decrypted.value.contents.size() == 11, "all 11 MM9 contents decrypt");
  bool allVerified = true;
  for (const auto& content : decrypted.value.contents) allVerified = allVerified && content.sha1Verified;
  check(allVerified, "every decrypted MM9 content matches its TMD SHA-1 (the key is right)");
  if (decrypted.value.contents.size() != 11 || !allVerified) return 1;

  const auto& mainContent = decrypted.value.contents[2].bytes;
  const auto members = readU8(mainContent);
  check(members.ok(), "MM9 content 2 is a U8 archive");
  if (!members.ok()) return 1;
  std::printf("     MM9 content 2: U8 with %zu members\n", members.value.size());
  const akseq::codec::wad::U8Member* brsarMember = nullptr;
  for (const auto& member : members.value) {
    if (member.path == "rockman9.brsar") brsarMember = &member;
  }
  check(brsarMember != nullptr, "the U8 lists rockman9.brsar");
  if (brsarMember == nullptr) return 1;
  check(brsarMember->offset == 0x16CCA0 && brsarMember->size == 0x3D1AC0,
        "rockman9.brsar is at 0x16CCA0 and 0x3D1AC0 bytes long");

  const auto brsarBytes = std::span<const std::uint8_t>(mainContent)
                              .subspan(static_cast<std::size_t>(brsarMember->offset),
                                       static_cast<std::size_t>(brsarMember->size));
  const auto brsar = parseBrsar(brsarBytes);
  check(brsar.ok(), "rockman9.brsar parses as a BRSAR");
  if (!brsar.ok()) {
    std::printf("      refusal: %s\n", brsar.error.detail.c_str());
    return 1;
  }
  check(brsar.value.version == 0x0104, "BRSAR version 1.4");
  check(brsar.value.fileSize == 0x3D1AC0, "BRSAR declared size equals the member size");
  check(brsar.value.nameCount == 232, "BRSAR SYMB file-name table holds 232 symbols");
  check(brsar.value.fileCount == 138, "BRSAR INFO file table holds 138 files");
  check(brsar.value.sequenceCount == 132 && brsar.value.bankCount == 1 && brsar.value.waveCount == 5 &&
            brsar.value.waveArchiveCount == 6,
        "BRSAR FILE census: 132 RSEQ, 1 RBNK, 5 RWSD, 6 RWAR");
  bool seqName = false;
  bool bankName = false;
  std::size_t seqNames = 0;
  for (const auto& name : brsar.value.names) {
    if (name == "SEQ_STAGESELECT_S1") seqName = true;
    if (name == "BANK_BGM") bankName = true;
    if (name.rfind("SEQ_", 0) == 0) ++seqNames;
  }
  check(seqName && bankName, "the BRSAR names the first stage-select sequence and BANK_BGM");
  check(seqNames == 132, "the BRSAR names exactly the 132 sequences the FILE census counts");

  const auto discovery = discoverAudio(mainContent, "content 2");
  check(discovery.ok(), "audio discovery runs over MM9 content 2");
  if (discovery.ok()) {
    bool found = false;
    for (const auto& asset : discovery.value.assets) {
      if (asset.kind == WadAudioKind::JAudio2Archive && asset.name == "rockman9.brsar" &&
          asset.container == "content 2/rockman9.brsar") {
        found = true;
        check(asset.size == 0x3D1AC0, "the discovered archive keeps the measured size");
      }
    }
    check(found, "rockman9.brsar is discovered as a JAudio2 BRSAR inside the U8");
    check(!discovery.value.unsupported.empty(), "the JAudio2 decoder gap is named, not silent");
  }
  return failures == 0 ? 0 : 1;
}

}  // namespace

int main() {
  checkSha1Vectors();
  checkWadSyntheticAndRefusals();
  checkU8Synthetic();
  checkBrsarSynthetic();
  checkDecryptionSynthetic();
  checkDiscoverySynthetic();
  if (failures != 0) {
    std::printf("%d FAILURE(S)\n", failures);
    return 1;
  }
  const int fixture = checkFixture();
  if (failures != 0) {
    std::printf("%d FAILURE(S)\n", failures);
    return 1;
  }
  std::printf(fixture == 3 ? "all synthetic checks passed\n" : "all checks passed\n");
  return fixture;
}
