// Akao Sequencer — PSF1 container (read/write).
//
// Implements Neill Corlett's PSF specification v1.4 for version byte 0x01 (PlayStation).
// See docs/02-formats-psf-akao.md in this repository; section numbers in comments below
// refer to that document.
//
// Deliberate design points:
//   * The container never transcodes text. Tag values are raw bytes end to end, so an
//     untouched file re-emits byte-for-byte. Code-page conversion (e.g. CP932) belongs to
//     the localization layer, not here.  [dossier L-8]
//   * The CRC-32 covers the *compressed* program bytes, not the decompressed ones.
//     Verified against VGMTrans PSFFile.cpp and against the FF7 fixture set (90/90).
//   * Errors are structured codes, not exceptions, so callers and tests can assert on the
//     code rather than on a localized message.  [dossier L-9]

#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace akseq::psf {

// ---------------------------------------------------------------------------
// Error handling
// ---------------------------------------------------------------------------

enum class Code : std::uint8_t {
  Ok = 0,
  TooSmall,            // fewer bytes than a PSF header
  BadSignature,        // first three bytes are not "PSF"
  UnsupportedVersion,  // version byte is not 0x01 (PSF2/SSF/DSF are out of scope)
  CorruptHeader,       // size fields are inconsistent with the actual length
  CrcMismatch,         // stored CRC-32 does not match the compressed program
  Inflate,             // zlib could not decompress the program
  BadPsxExe,           // decompressed program is not a PS-X EXE image
  Io,                  // file could not be read
  LibMissing,          // a _lib / _libN tag names a file that cannot be loaded
  LibDepthExceeded,    // _lib recursion exceeded the spec's limit
};

[[nodiscard]] const char* codeName(Code code) noexcept;

struct Error {
  Code code = Code::Ok;
  std::string detail;
  std::uint64_t offset = 0;

  [[nodiscard]] bool ok() const noexcept { return code == Code::Ok; }
  explicit operator bool() const noexcept { return ok(); }
};

template <class T>
struct Result {
  T value{};
  Error error{};

  [[nodiscard]] bool ok() const noexcept { return error.ok(); }
  [[nodiscard]] const T& operator*() const noexcept { return value; }
  [[nodiscard]] T& operator*() noexcept { return value; }
  [[nodiscard]] const T* operator->() const noexcept { return &value; }
  [[nodiscard]] T* operator->() noexcept { return &value; }
};

// ---------------------------------------------------------------------------
// Tags
// ---------------------------------------------------------------------------

// Tag values stay as raw bytes. `declaresUtf8` records the non-standard `utf8=1` tag that
// PSF rips use to signal UTF-8 tag text; it was present in all 90 FF7 fixture files.
struct Tags {
  std::vector<std::pair<std::string, std::string>> items;
  bool declaresUtf8 = false;

  [[nodiscard]] std::optional<std::string> find(std::string_view name) const;
  void set(std::string name, std::string value);
  [[nodiscard]] bool empty() const noexcept { return items.empty(); }
};

// ---------------------------------------------------------------------------
// Container
// ---------------------------------------------------------------------------

struct Header {
  std::uint8_t version = 0;
  std::uint32_t reservedSize = 0;  // R
  std::uint32_t programSize = 0;   // N, size after compression
  std::uint32_t crc32 = 0;         // CRC-32 of the compressed program
};

struct Psf {
  Header header{};
  std::vector<std::uint8_t> reserved;  // R bytes, preserved verbatim
  std::vector<std::uint8_t> program;   // N compressed bytes, exactly as stored
  std::vector<std::uint8_t> exe;       // decompressed program (a PS-X EXE image)
  Tags tags;

  // Everything from the end of the program onwards, verbatim. Carrying this is what makes
  // a byte-exact re-emit possible without re-deriving tag formatting.
  std::vector<std::uint8_t> tagSection;
  bool hasTagSection = false;
};

// PS-X EXE header fields that matter to us. [dossier 2.3]
struct PsxExe {
  std::uint32_t initialPc = 0;   // 0x10
  std::uint32_t textVma = 0;     // 0x18
  std::uint32_t textSize = 0;    // 0x1C
  std::uint32_t initialSp = 0;   // 0x30
  std::string region;            // 0x4C: determines NTSC 60Hz vs PAL 50Hz
  std::span<const std::uint8_t> text{};
};

inline constexpr std::size_t kHeaderSize = 16;
inline constexpr std::uint8_t kPsf1Version = 0x01;
inline constexpr std::uint32_t kMaxProgramSize = 2033664;  // PSF spec v1.4
inline constexpr int kMaxLibDepth = 10;                    // PSF spec v1.4
inline constexpr std::size_t kTagSignatureSize = 5;        // "[TAG]"

[[nodiscard]] std::uint32_t crc32(std::span<const std::uint8_t> data);

// Parse a whole PSF file image. Performs the CRC check.
[[nodiscard]] Result<Psf> parse(std::span<const std::uint8_t> fileBytes);
[[nodiscard]] Result<Psf> parseFile(const std::filesystem::path& path);

// Parse a decompressed PS-X EXE image.
[[nodiscard]] Result<PsxExe> parseExe(std::span<const std::uint8_t> exe);

struct WriteOptions {
  // When true and the program is unchanged, the stored compressed bytes and CRC are copied
  // verbatim. Re-deflating does not generally reproduce the original compressed stream, so
  // this is what makes an unmodified file byte-identical to its source. [dossier 3.3, G1]
  bool preserveOriginalProgram = true;
  int compressionLevel = 6;  // zlib level, used only when re-compressing
};

[[nodiscard]] Result<std::vector<std::uint8_t>> serialize(const Psf& psf,
                                                          const WriteOptions& options = {});

// ---------------------------------------------------------------------------
// `_lib` chain and overlay flattening
// ---------------------------------------------------------------------------

// Resolve the `_lib` / `_lib2`... chain, depth-first, deepest library first — the ordering
// documented by psflib: for a.psf with _lib=b.psf and _lib2=c.psf, where b.psf has
// _lib=d.psf, the order is d, b, a, c.
[[nodiscard]] Result<std::vector<Psf>> loadChain(const std::filesystem::path& psfPath,
                                                 int maxDepth = kMaxLibDepth);

// The executable image a player would build: the deepest library's text as the base, with
// each subsequent member's text superimposed at its own text start address. Initial PC and
// SP come from the deepest library. [dossier 2.4]
struct Program {
  std::uint32_t initialPc = 0;
  std::uint32_t initialSp = 0;
  std::uint32_t loadVma = 0;
  std::uint32_t endVma = 0;
  std::vector<std::uint8_t> image;
};

[[nodiscard]] Result<Program> flatten(const std::vector<Psf>& chainDeepestFirst);

}  // namespace akseq::psf
