// Standalone tests for core/src/update/zip_reader.cpp. The Lead's update-test binary calls
// runZipReaderTests(); this file builds ZIPs in memory (local headers + raw deflate +
// central directory + EOCD) so every rejection path can be exercised without fixtures.
#include "akseq/update/zip_reader.h"

#include <zlib.h>

#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

namespace fs = std::filesystem;

using akseq::update::ZipEntry;
using akseq::update::ZipError;
using akseq::update::ZipListing;
using akseq::update::ZipResult;

int g_failures = 0;

const char* errorName(ZipError error) {
  switch (error) {
    case ZipError::Ok:
      return "Ok";
    case ZipError::Io:
      return "Io";
    case ZipError::Format:
      return "Format";
    case ZipError::Unsupported:
      return "Unsupported";
    case ZipError::TooLarge:
      return "TooLarge";
    case ZipError::UnsafePath:
      return "UnsafePath";
    case ZipError::CrcMismatch:
      return "CrcMismatch";
    case ZipError::DecompressFailed:
      return "DecompressFailed";
  }
  return "unknown";
}

void report(bool passed, std::string_view what, std::string detail = {}) {
  if (passed) {
    std::cout << "zip: PASS - " << what << '\n';
    return;
  }
  ++g_failures;
  std::cout << "zip: FAIL - " << what;
  if (!detail.empty()) {
    std::cout << " (" << detail << ")";
  }
  std::cout << '\n';
}

void expect(bool condition, std::string_view what, std::string detail = {}) {
  report(condition, what, std::move(detail));
}

void expectOk(const ZipResult& result, std::string_view what) {
  expect(result.error == ZipError::Ok, what, result.detail);
}

void expectError(const ZipResult& result, ZipError expected, std::string_view what) {
  if (result.error == expected) {
    report(true, what);
    return;
  }
  report(false, what, "expected " + std::string(errorName(expected)) + ", got " +
                          std::string(errorName(result.error)) + ": " + result.detail);
}

// ---------------------------------------------------------------------------
// Tiny ZIP writer used to produce valid and deliberately invalid archives
// ---------------------------------------------------------------------------

void appendU16(std::vector<std::uint8_t>& bytes, std::uint16_t value) {
  bytes.push_back(static_cast<std::uint8_t>(value & 0xFFu));
  bytes.push_back(static_cast<std::uint8_t>((value >> 8u) & 0xFFu));
}

void appendU32(std::vector<std::uint8_t>& bytes, std::uint32_t value) {
  for (unsigned shift = 0; shift < 32; shift += 8) {
    bytes.push_back(static_cast<std::uint8_t>((value >> shift) & 0xFFu));
  }
}

void appendBytes(std::vector<std::uint8_t>& bytes, std::string_view text) {
  for (const char character : text) {
    bytes.push_back(static_cast<std::uint8_t>(static_cast<unsigned char>(character)));
  }
}

std::string deflateRaw(std::string_view input) {
  z_stream stream{};
  if (deflateInit2(&stream, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -MAX_WBITS, 8,
                   Z_DEFAULT_STRATEGY) != Z_OK) {
    return {};
  }
  std::string output;
  std::array<char, 16384> buffer{};
  stream.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(input.data()));
  stream.avail_in = static_cast<uInt>(input.size());
  for (;;) {
    stream.next_out = reinterpret_cast<Bytef*>(buffer.data());
    stream.avail_out = static_cast<uInt>(buffer.size());
    const int status = deflate(&stream, Z_FINISH);
    const std::size_t produced = buffer.size() - static_cast<std::size_t>(stream.avail_out);
    output.append(buffer.data(), produced);
    if (status == Z_STREAM_END) {
      break;
    }
    if (status != Z_OK) {
      output.clear();
      break;
    }
  }
  deflateEnd(&stream);
  return output;
}

std::uint32_t crcOf(std::string_view data) {
  uLong crc = crc32(0L, Z_NULL, 0);
  if (!data.empty()) {
    crc = crc32(crc, reinterpret_cast<const Bytef*>(data.data()),
                static_cast<uInt>(data.size()));
  }
  return static_cast<std::uint32_t>(crc);
}

struct EntrySpec {
  std::string name;
  std::string data;
  bool deflate = false;
  std::uint16_t flags = 0;
  std::uint16_t method = 0;  // 0 derives from `deflate`; any other value is written as-is
  bool encrypted = false;
  bool dataDescriptor = false;
  bool zip64Marker = false;
  bool zip64Extra = false;
  bool symlink = false;
  bool declareOversized = false;  // central uncompressed size = 512 MiB + 1
};

struct BuiltZip {
  std::vector<std::uint8_t> bytes;
  std::size_t firstDataOffset = 0;
};

struct CentralRecord {
  std::string name;
  std::uint16_t flags = 0;
  std::uint16_t method = 0;
  std::uint32_t crc = 0;
  std::uint32_t compressed = 0;
  std::uint32_t uncompressed = 0;
  std::uint32_t localOffset = 0;
  std::uint16_t extraLength = 0;
  bool zip64Extra = false;
  bool symlink = false;
  bool declareOversized = false;
};

BuiltZip buildZip(const std::vector<EntrySpec>& specs) {
  BuiltZip zip;
  std::vector<CentralRecord> records;
  bool firstEntry = true;

  for (const EntrySpec& spec : specs) {
    const std::uint16_t method = spec.method != 0 ? spec.method : (spec.deflate ? 8 : 0);
    const std::string payload = method == 8 ? deflateRaw(spec.data) : spec.data;

    std::uint16_t flags = spec.flags;
    if (spec.encrypted) {
      flags |= 0x0001u;
    }
    if (spec.dataDescriptor) {
      flags |= 0x0008u;
    }

    const std::uint32_t crc = crcOf(spec.data);
    const std::uint32_t compressed =
        spec.zip64Marker ? 0xFFFFFFFFu : static_cast<std::uint32_t>(payload.size());
    const std::uint32_t uncompressed =
        spec.zip64Marker ? 0xFFFFFFFFu : static_cast<std::uint32_t>(spec.data.size());
    const std::uint16_t extraLength =
        spec.zip64Extra ? static_cast<std::uint16_t>(4) : static_cast<std::uint16_t>(0);

    CentralRecord record;
    record.name = spec.name;
    record.flags = flags;
    record.method = method;
    record.crc = crc;
    record.compressed = compressed;
    record.uncompressed = uncompressed;
    record.localOffset = static_cast<std::uint32_t>(zip.bytes.size());
    record.extraLength = extraLength;
    record.zip64Extra = spec.zip64Extra;
    record.symlink = spec.symlink;
    record.declareOversized = spec.declareOversized;

    std::uint32_t localCrc = crc;
    std::uint32_t localCompressed = compressed;
    std::uint32_t localUncompressed = uncompressed;
    if (spec.dataDescriptor) {
      localCrc = 0;
      localCompressed = 0;
      localUncompressed = 0;
    }

    appendU32(zip.bytes, 0x04034b50u);
    appendU16(zip.bytes, 20);
    appendU16(zip.bytes, flags);
    appendU16(zip.bytes, method);
    appendU16(zip.bytes, 0);
    appendU16(zip.bytes, 0);
    appendU32(zip.bytes, localCrc);
    appendU32(zip.bytes, localCompressed);
    appendU32(zip.bytes, localUncompressed);
    appendU16(zip.bytes, static_cast<std::uint16_t>(spec.name.size()));
    appendU16(zip.bytes, extraLength);
    appendBytes(zip.bytes, spec.name);
    if (spec.zip64Extra) {
      appendU16(zip.bytes, 0x0001u);
      appendU16(zip.bytes, 0);
    }
    if (firstEntry) {
      zip.firstDataOffset = zip.bytes.size();
      firstEntry = false;
    }
    appendBytes(zip.bytes, payload);
    if (spec.dataDescriptor) {
      appendU32(zip.bytes, 0x08074b50u);
      appendU32(zip.bytes, crc);
      appendU32(zip.bytes, compressed);
      appendU32(zip.bytes, uncompressed);
    }
    records.push_back(record);
  }

  const std::size_t directoryOffset = zip.bytes.size();
  for (const CentralRecord& record : records) {
    appendU32(zip.bytes, 0x02014b50u);
    appendU16(zip.bytes, 20);
    appendU16(zip.bytes, 20);
    appendU16(zip.bytes, record.flags);
    appendU16(zip.bytes, record.method);
    appendU16(zip.bytes, 0);
    appendU16(zip.bytes, 0);
    appendU32(zip.bytes, record.crc);
    appendU32(zip.bytes, record.compressed);
    appendU32(zip.bytes, record.declareOversized ? (512u * 1024u * 1024u + 1u)
                                                 : record.uncompressed);
    appendU16(zip.bytes, static_cast<std::uint16_t>(record.name.size()));
    appendU16(zip.bytes, record.extraLength);
    appendU16(zip.bytes, 0);
    appendU16(zip.bytes, 0);
    appendU16(zip.bytes, 0);
    appendU32(zip.bytes, record.symlink ? 0xA1FF0000u : 0u);
    appendU32(zip.bytes, record.localOffset);
    appendBytes(zip.bytes, record.name);
    if (record.zip64Extra) {
      appendU16(zip.bytes, 0x0001u);
      appendU16(zip.bytes, 0);
    }
  }
  const std::size_t directorySize = zip.bytes.size() - directoryOffset;

  appendU32(zip.bytes, 0x06054b50u);
  appendU16(zip.bytes, 0);
  appendU16(zip.bytes, 0);
  appendU16(zip.bytes, static_cast<std::uint16_t>(records.size()));
  appendU16(zip.bytes, static_cast<std::uint16_t>(records.size()));
  appendU32(zip.bytes, static_cast<std::uint32_t>(directorySize));
  appendU32(zip.bytes, static_cast<std::uint32_t>(directoryOffset));
  appendU16(zip.bytes, 0);
  return zip;
}

// ---------------------------------------------------------------------------
// Filesystem and listing helpers
// ---------------------------------------------------------------------------

const ZipEntry* findEntry(const ZipListing& listing, std::string_view path) {
  for (const ZipEntry& entry : listing.entries) {
    if (entry.path == path) {
      return &entry;
    }
  }
  return nullptr;
}

bool readFileBytes(const fs::path& path, std::string& out) {
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    return false;
  }
  out.assign(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
  return true;
}

bool writeFileBytes(const fs::path& path, const std::vector<std::uint8_t>& bytes) {
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  if (!output) {
    return false;
  }
  if (!bytes.empty()) {
    output.write(reinterpret_cast<const char*>(bytes.data()),
                 static_cast<std::streamsize>(bytes.size()));
  }
  return static_cast<bool>(output);
}

// ctest may run this binary with the build tree as its working directory. Walk up from there
// to the checkout so temporary extraction targets stay under scratch/update/zip/ rather than
// being created inside a generated build directory.
fs::path repositoryRoot() {
  std::error_code error;
  const fs::path start = fs::current_path(error);
  if (error) {
    return {};
  }
  for (fs::path probe = start;; probe = probe.parent_path()) {
    if (fs::exists(probe / "core" / "include" / "akseq" / "update" / "zip_reader.h", error)) {
      return probe;
    }
    const fs::path parent = probe.parent_path();
    if (parent.empty() || parent == probe) {
      break;
    }
  }
  return start;
}

fs::path testRoot() {
  const fs::path root = repositoryRoot();
  if (root.empty()) {
    return fs::current_path() / "scratch" / "update" / "zip" / "tests";
  }
  return root / "scratch" / "update" / "zip" / "tests";
}

fs::path freshDirectory(std::string_view name) {
  const fs::path directory = testRoot() / std::string(name);
  std::error_code error;
  fs::remove_all(directory, error);
  fs::create_directories(directory, error);
  return directory;
}

bool listingsEqual(const ZipListing& left, const ZipListing& right) {
  if (left.totalUncompressedBytes != right.totalUncompressedBytes ||
      left.entries.size() != right.entries.size()) {
    return false;
  }
  for (std::size_t index = 0; index < left.entries.size(); ++index) {
    const ZipEntry& a = left.entries[index];
    const ZipEntry& b = right.entries[index];
    if (a.path != b.path || a.compressedBytes != b.compressedBytes ||
        a.uncompressedBytes != b.uncompressedBytes || a.crc32 != b.crc32) {
      return false;
    }
  }
  return true;
}

EntrySpec namedEntry(std::string name, std::string data, bool deflate = false) {
  EntrySpec spec;
  spec.name = std::move(name);
  spec.data = std::move(data);
  spec.deflate = deflate;
  return spec;
}

// ---------------------------------------------------------------------------
// Cases
// ---------------------------------------------------------------------------

void testStoredSingleFile() {
  const std::string content = "Hello, ZIP!\n";
  const BuiltZip zip = buildZip({namedEntry("hello.txt", content)});

  ZipListing listing;
  const ZipResult listed = akseq::update::listArchive(zip.bytes, &listing);
  expectOk(listed, "stored: list succeeds");
  expect(listing.entries.size() == 1, "stored: one entry");
  if (listing.entries.size() == 1) {
    const ZipEntry& entry = listing.entries[0];
    expect(entry.path == "hello.txt", "stored: entry path");
    expect(entry.compressedBytes == content.size(), "stored: compressed size");
    expect(entry.uncompressedBytes == content.size(), "stored: uncompressed size");
    expect(entry.crc32 == crcOf(content), "stored: crc32");
    expect(listing.totalUncompressedBytes == content.size(), "stored: total uncompressed bytes");
  }

  const fs::path dir = freshDirectory("stored");
  const ZipResult extracted = akseq::update::extractArchive(zip.bytes, dir);
  expectOk(extracted, "stored: extract succeeds");
  std::string actual;
  const bool read = readFileBytes(dir / "hello.txt", actual);
  expect(read, "stored: extracted file exists");
  expect(actual == content, "stored: extracted content matches");
}

void testDeflateSingleFile() {
  std::string content;
  for (int index = 0; index < 500; ++index) {
    content += "deflate payload line ";
  }
  const BuiltZip zip = buildZip({namedEntry("deflate.txt", content, true)});

  ZipListing listing;
  expectOk(akseq::update::listArchive(zip.bytes, &listing), "deflate: list succeeds");
  if (!listing.entries.empty()) {
    const ZipEntry& entry = listing.entries[0];
    expect(entry.uncompressedBytes == content.size(), "deflate: uncompressed size from central directory");
    expect(entry.compressedBytes < entry.uncompressedBytes, "deflate: data is actually compressed");
    expect(entry.crc32 == crcOf(content), "deflate: crc32");
  }

  const fs::path dir = freshDirectory("deflate");
  expectOk(akseq::update::extractArchive(zip.bytes, dir), "deflate: extract succeeds");
  std::string actual;
  expect(readFileBytes(dir / "deflate.txt", actual), "deflate: extracted file exists");
  expect(actual == content, "deflate: round-tripped content matches");
}

void testNestedPath() {
  const BuiltZip zip = buildZip({namedEntry("a/b/c.txt", "nested content")});
  const fs::path dir = freshDirectory("nested");
  const ZipResult extracted = akseq::update::extractArchive(zip.bytes, dir);
  expectOk(extracted, "nested: extract succeeds");
  std::string actual;
  expect(readFileBytes(dir / "a" / "b" / "c.txt", actual), "nested: a/b/c.txt created");
  expect(actual == "nested content", "nested: content matches");
}

void testTwoFiles() {
  std::string binary;
  binary.push_back('\0');
  binary.push_back('\x01');
  binary.push_back('\x7F');
  binary.push_back(static_cast<char>(0xFF));
  const BuiltZip zip = buildZip(
      {namedEntry("one.txt", "first file"), namedEntry("two.bin", binary, true)});

  const fs::path dir = freshDirectory("two-files");
  expectOk(akseq::update::extractArchive(zip.bytes, dir), "two files: extract succeeds");
  std::string first;
  std::string second;
  expect(readFileBytes(dir / "one.txt", first), "two files: one.txt exists");
  expect(readFileBytes(dir / "two.bin", second), "two files: two.bin exists");
  expect(first == "first file", "two files: one.txt content");
  expect(second == binary, "two files: two.bin binary content");
}

void expectUnsafePath(const std::string& name, const std::string& label) {
  const BuiltZip zip = buildZip({namedEntry(name, "payload")});

  ZipListing listing;
  expectError(akseq::update::listArchive(zip.bytes, &listing), ZipError::UnsafePath,
              label + ": listing rejected");
  const fs::path dir = freshDirectory("unsafe");
  expectError(akseq::update::extractArchive(zip.bytes, dir), ZipError::UnsafePath,
              label + ": extraction rejected");
  expect(!fs::exists(testRoot() / "evil.txt"), label + ": nothing written outside the destination");
  expect(!fs::exists(dir / "evil.txt"), label + ": nothing written inside the destination");
}

void testUnsafePaths() {
  expectUnsafePath("../evil.txt", "path: parent-directory component");
  expectUnsafePath("/evil.txt", "path: absolute path");
  expectUnsafePath("C:/evil.txt", "path: drive-letter path");
  expectUnsafePath("C:\\evil.txt", "path: drive-letter path with backslash");
  expectUnsafePath("..\\evil.txt", "path: backslash parent-directory component");
  expectUnsafePath("a//b.txt", "path: empty component");
  expectUnsafePath(std::string(), "path: empty name");
  expectUnsafePath(".", "path: dot-only name");
  expectUnsafePath("bad<.txt", "path: character illegal on Windows");
  expectUnsafePath("bad?.txt", "path: question mark illegal on Windows");
  expectUnsafePath("CON.txt", "path: reserved device name");
  expectUnsafePath("com1", "path: reserved device name without extension");
  expectUnsafePath("dir /file.txt", "path: component ending in a space");
  expectUnsafePath("file./x.txt", "path: component ending in a dot");

  std::string controlName;
  controlName.push_back(static_cast<char>(0x01));
  controlName += "bad.txt";
  expectUnsafePath(controlName, "path: control character");

  EntrySpec link = namedEntry("link.txt", "target");
  link.symlink = true;
  const BuiltZip zip = buildZip({link});
  ZipListing listing;
  expectError(akseq::update::listArchive(zip.bytes, &listing), ZipError::UnsafePath,
              "path: symlink entry rejected");
}

void testDuplicatePaths() {
  const BuiltZip caseFold =
      buildZip({namedEntry("A.txt", "one"), namedEntry("a.txt", "two")});
  ZipListing listing;
  expectError(akseq::update::listArchive(caseFold.bytes, &listing), ZipError::UnsafePath,
              "duplicate: case-insensitive duplicate rejected");

  const BuiltZip exact =
      buildZip({namedEntry("same.txt", "one"), namedEntry("same.txt", "two")});
  expectError(akseq::update::listArchive(exact.bytes, &listing), ZipError::UnsafePath,
              "duplicate: identical duplicate rejected");
}

void testCorruptData() {
  const std::string content = "corrupt me, please";
  BuiltZip zip = buildZip({namedEntry("corrupt.txt", content)});
  zip.bytes[zip.firstDataOffset] =
      static_cast<std::uint8_t>(zip.bytes[zip.firstDataOffset] ^ 0xFFu);

  ZipListing listing;
  expectOk(akseq::update::listArchive(zip.bytes, &listing),
           "corrupt: listing succeeds (central directory is intact)");
  const fs::path dir = freshDirectory("corrupt");
  const ZipResult extracted = akseq::update::extractArchive(zip.bytes, dir);
  expect(extracted.error == ZipError::CrcMismatch ||
             extracted.error == ZipError::DecompressFailed,
         "corrupt: reports CrcMismatch or DecompressFailed",
         std::string(errorName(extracted.error)) + ": " + extracted.detail);
  expect(!fs::exists(dir / "corrupt.txt"), "corrupt: no wrong file left at the destination");
  std::error_code error;
  expect(!error && fs::is_empty(dir, error), "corrupt: no temporary file left behind");
}

void testTruncatedArchive() {
  BuiltZip zip = buildZip({namedEntry("a.txt", "abc")});
  zip.bytes.resize(zip.bytes.size() - 10);
  ZipListing listing;
  expectError(akseq::update::listArchive(zip.bytes, &listing), ZipError::Format,
              "truncated: missing end-of-central-directory reported as Format");

  BuiltZip tiny = buildZip({});
  tiny.bytes.resize(10);
  expectError(akseq::update::listArchive(tiny.bytes, &listing), ZipError::Format,
              "truncated: shorter than an EOCD reported as Format");
}

void testEmptyArchive() {
  const BuiltZip zip = buildZip({});
  ZipListing listing;
  expectOk(akseq::update::listArchive(zip.bytes, &listing), "empty: listing succeeds");
  expect(listing.entries.empty(), "empty: zero entries");
  expect(listing.totalUncompressedBytes == 0, "empty: zero total uncompressed bytes");

  const fs::path dir = testRoot() / "empty-target";
  std::error_code error;
  fs::remove_all(dir, error);
  expectOk(akseq::update::extractArchive(zip.bytes, dir), "empty: extraction succeeds");
  expect(fs::is_directory(dir), "empty: destination directory created");
}

void testZip64Rejected() {
  EntrySpec sizeMarker = namedEntry("zip64.txt", "x");
  sizeMarker.zip64Marker = true;
  ZipListing listing;
  expectError(akseq::update::listArchive(buildZip({sizeMarker}).bytes, &listing),
              ZipError::Unsupported, "zip64: 0xFFFFFFFF size marker rejected");

  EntrySpec extra = namedEntry("zip64-extra.txt", "x");
  extra.zip64Extra = true;
  expectError(akseq::update::listArchive(buildZip({extra}).bytes, &listing),
              ZipError::Unsupported, "zip64: extra field 0x0001 rejected");
}

void testEncryptedRejected() {
  EntrySpec encrypted = namedEntry("secret.txt", "x");
  encrypted.encrypted = true;
  ZipListing listing;
  expectError(akseq::update::listArchive(buildZip({encrypted}).bytes, &listing),
              ZipError::Unsupported, "encrypted: general-purpose bit 0 rejected");
}

void testUnsupportedMethod() {
  EntrySpec bzip = namedEntry("bzip.txt", "x");
  bzip.method = 12;
  ZipListing listing;
  expectError(akseq::update::listArchive(buildZip({bzip}).bytes, &listing),
              ZipError::Unsupported, "method 12: unsupported compression rejected");
}

void testOversizedEntry() {
  EntrySpec oversized = namedEntry("big.bin", "x");
  oversized.declareOversized = true;
  ZipListing listing;
  expectError(akseq::update::listArchive(buildZip({oversized}).bytes, &listing),
              ZipError::TooLarge, "too large: 512 MiB + 1 declared entry rejected before reading");
}

void testMissingDestinationCreated() {
  const BuiltZip zip = buildZip({namedEntry("made.txt", "made")});
  const fs::path dir = testRoot() / "missing-dest" / "deep" / "target";
  std::error_code error;
  fs::remove_all(testRoot() / "missing-dest", error);
  expect(!fs::exists(dir), "destination: target does not exist before extraction");
  expectOk(akseq::update::extractArchive(zip.bytes, dir),
           "destination: extraction into a nonexistent directory succeeds");
  std::string actual;
  expect(readFileBytes(dir / "made.txt", actual), "destination: parent directories created");
  expect(actual == "made", "destination: extracted content matches");
}

void testDataDescriptor() {
  EntrySpec descriptor = namedEntry("descriptor.txt", "data descriptor payload", true);
  descriptor.dataDescriptor = true;
  const BuiltZip zip = buildZip({descriptor});

  ZipListing listing;
  expectOk(akseq::update::listArchive(zip.bytes, &listing),
           "descriptor: listing uses central sizes");
  if (!listing.entries.empty()) {
    expect(listing.entries[0].uncompressedBytes == 23,
           "descriptor: central uncompressed size wins over zeroed local fields");
    expect(listing.entries[0].crc32 == crcOf("data descriptor payload"), "descriptor: crc from central");
  }
  const fs::path dir = freshDirectory("descriptor");
  expectOk(akseq::update::extractArchive(zip.bytes, dir), "descriptor: extraction succeeds");
  std::string actual;
  expect(readFileBytes(dir / "descriptor.txt", actual), "descriptor: extracted file exists");
  expect(actual == "data descriptor payload", "descriptor: content matches");
}

void testDirectoryEntries() {
  const BuiltZip zip =
      buildZip({namedEntry("dir/", ""), namedEntry("dir/file.txt", "inside")});
  ZipListing listing;
  expectOk(akseq::update::listArchive(zip.bytes, &listing), "directory: listing succeeds");
  expect(findEntry(listing, "dir") != nullptr, "directory: trailing slash stripped from path");
  expect(findEntry(listing, "dir/file.txt") != nullptr, "directory: file entry listed");

  const fs::path dir = freshDirectory("directory-entry");
  expectOk(akseq::update::extractArchive(zip.bytes, dir), "directory: extraction succeeds");
  expect(fs::is_directory(dir / "dir"), "directory: directory entry created");
  std::string actual;
  expect(readFileBytes(dir / "dir" / "file.txt", actual), "directory: nested file created");
  expect(actual == "inside", "directory: nested file content matches");
}

void testBackslashPath() {
  EntrySpec spec = namedEntry("sub\\file.txt", "backslash");
  const BuiltZip zip = buildZip({spec});
  ZipListing listing;
  expectOk(akseq::update::listArchive(zip.bytes, &listing), "backslash: listing succeeds");
  expect(findEntry(listing, "sub/file.txt") != nullptr, "backslash: normalised to forward slash");

  const fs::path dir = freshDirectory("backslash");
  expectOk(akseq::update::extractArchive(zip.bytes, dir), "backslash: extraction succeeds");
  std::string actual;
  expect(readFileBytes(dir / "sub" / "file.txt", actual), "backslash: extracted as nested path");
  expect(actual == "backslash", "backslash: content matches");
}

void testEmptyFile() {
  const BuiltZip zip = buildZip({namedEntry("empty.bin", "")});
  ZipListing listing;
  expectOk(akseq::update::listArchive(zip.bytes, &listing), "empty file: listing succeeds");
  if (!listing.entries.empty()) {
    expect(listing.entries[0].uncompressedBytes == 0, "empty file: zero uncompressed size");
    expect(listing.entries[0].crc32 == 0, "empty file: zero crc32");
  }
  const fs::path dir = freshDirectory("empty-file");
  expectOk(akseq::update::extractArchive(zip.bytes, dir), "empty file: extraction succeeds");
  std::error_code error;
  expect(fs::is_regular_file(dir / "empty.bin", error) && !error,
         "empty file: zero-byte file created");
}

void testFileVariants() {
  const BuiltZip zip = buildZip({namedEntry("file.txt", "file contents", true)});
  const fs::path dir = freshDirectory("file-variants");
  const fs::path archivePath = dir / "sample.zip";
  expect(writeFileBytes(archivePath, zip.bytes), "file: temp archive written");

  ZipListing fromSpan;
  expectOk(akseq::update::listArchive(zip.bytes, &fromSpan), "file: span listing");

  ZipListing fromFile;
  expectOk(akseq::update::listArchiveFile(archivePath, &fromFile), "file: listArchiveFile succeeds");
  expect(listingsEqual(fromSpan, fromFile), "file: file listing matches span listing");

  const fs::path extractedDir = dir / "extracted";
  expectOk(akseq::update::extractArchiveFile(archivePath, extractedDir),
           "file: extractArchiveFile succeeds");
  std::string actual;
  expect(readFileBytes(extractedDir / "file.txt", actual), "file: extractArchiveFile wrote file");
  expect(actual == "file contents", "file: extractArchiveFile content matches");

  std::error_code error;
  fs::remove(archivePath, error);
  expect(!fs::exists(archivePath), "file: temp archive deleted");

  ZipListing missingListing;
  const ZipResult missing =
      akseq::update::listArchiveFile(dir / "does-not-exist.zip", &missingListing);
  expect(missing.error == ZipError::Io, "file: missing archive reports Io", missing.detail);
}

}  // namespace

int runZipReaderTests() {
  g_failures = 0;
  std::error_code error;
  fs::create_directories(testRoot(), error);

  testStoredSingleFile();
  testDeflateSingleFile();
  testNestedPath();
  testTwoFiles();
  testUnsafePaths();
  testDuplicatePaths();
  testCorruptData();
  testTruncatedArchive();
  testEmptyArchive();
  testZip64Rejected();
  testEncryptedRejected();
  testUnsupportedMethod();
  testOversizedEntry();
  testMissingDestinationCreated();
  testDataDescriptor();
  testDirectoryEntries();
  testBackslashPath();
  testEmptyFile();
  testFileVariants();

  fs::remove_all(testRoot(), error);
  std::cout << "zip: " << (g_failures == 0
                               ? std::string("summary: all checks passed")
                               : std::to_string(g_failures) + " check(s) FAILED")
            << '\n';
  return g_failures;
}
