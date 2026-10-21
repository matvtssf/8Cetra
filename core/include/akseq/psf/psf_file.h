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

#include "akseq/base/error.h"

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
//
// The codes, Error and Result live in akseq::base so that every module shares one vocabulary.
// They are brought in here so existing call sites read as psf::Code / psf::Result.
// ---------------------------------------------------------------------------

using base::Code;
using base::codeName;
using base::Error;

template <class T>
using Result = base::Result<T>;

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

// Regenerate `psf.tagSection` FROM `psf.tags`. Call this after editing the tags and before `serialize`.
//
// WHY IT IS NEEDED AT ALL: `serialize` writes `tagSection` VERBATIM and never reads `tags`, so the two can
// disagree and the file then carries the OLD text. That is not hypothetical -- the first version of the FF5
// export's tag override edited `tags` and the exported file kept the host container's `title`/`length`/`fade`
// unchanged, because nothing rebuilt the section. `makeSelfContained` had the same block inline; it now calls
// this, so there is one place that knows the section's shape.
void rebuildTagSection(Psf& psf);

// ---------------------------------------------------------------------------
// `_lib` chain and overlay flattening
// ---------------------------------------------------------------------------

// Resolve the `_lib` / `_lib2`... chain, depth-first, deepest library first — the ordering
// documented by psflib: for a.psf with _lib=b.psf and _lib2=c.psf, where b.psf has
// _lib=d.psf, the order is d, b, a, c.
//
// STRICT: a `_lib`/`_libN` naming a sibling that does not exist fails the whole load with Code::LibMissing.
// For the tolerant form an individual PSF needs when its companion is absent, see below.
//
// WHERE A LIBRARY IS LOOKED FOR (2026-10-20). The spec's sibling rule is the first answer and the normal
// case. When the sibling is absent, the same RELATIVE name is also searched, bounded and by exact name,
// in the song's parent directory, the song directory's own subdirectories (two levels) and the song's
// grandparent — so a set unpacked one level deeper, or whose shared `.psflib` was kept one level above a
// `songs/` subfolder, still resolves. SIBLING folders are deliberately NOT searched (taking a library from
// a directory beside the song's parent attached one set's `ff8.psflib` to an unrelated file); this is what
// lets a Chrono Trigger PSF set find `ct.psflib` one level up from its songs. A reference containing `..`
// is still refused, and only the exact relative name is accepted, so the search cannot read an arbitrary
// file.
[[nodiscard]] Result<std::vector<Psf>> loadChain(const std::filesystem::path& psfPath,
                                                 int maxDepth = kMaxLibDepth);

// Result of a TOLERANT chain load. `missingLibraries` holds the tag values that named a sibling file
// that does not exist, in the order they were encountered; empty on a fully resolved chain.
struct ChainLoadReport {
  std::vector<std::string> missingLibraries;
};

// Like loadChain, but a `_lib`/`_libN` whose sibling file is absent is SKIPPED and reported instead of
// failing the whole load. A corrupt/malformed library file, a reference that leaves the directory, or
// depth overflow still fails. When nothing is missing the behaviour and order are exactly loadChain's.
//
// WHAT THE TOLERANT ORDER IS, AND WHY. Strict loadChain places `self` immediately after the chain of the
// FIRST reference that resolved, and any remaining numbered libraries follow it. The tolerant form keeps
// that shape over the references that remain: with `_lib` missing but `_lib2` present the chain is
// [lib2's chain, self], so the surviving library is still the BASE image (its entry point drives, its
// samples load) and the file's own overlay is superimposed on top of it. With nothing resolvable beside
// it, the chain is [self] -- the individual-PSF case this exists for: the file's own enclosed data is
// what plays.
//
// `report` may be null. When it is non-null its list is CLEARED first, so it always describes this call
// (and it can be reused across loads). On failure the report is left with whatever was skipped before the
// failing member and must not be read as a complete answer.
[[nodiscard]] Result<std::vector<Psf>> loadChainAllowMissingLibraries(
    const std::filesystem::path& psfPath, ChainLoadReport* report = nullptr,
    int maxDepth = kMaxLibDepth);

// A PSF `length` or `fade` value as seconds.
//
// The convention allows "ss", "ss.xxx", "mm:ss" and "mm:ss.xxx". Anything else is NOT a duration and is
// reported as absent rather than guessed at - a tag the player cannot read must not silently become
// zero, because zero is a meaningful answer ("no fade") and would then be a lie.
[[nodiscard]] std::optional<double> parseTagSeconds(std::string_view value) noexcept;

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

// A SELF-CONTAINED PSF1, built from a flattened chain and an image.
//
// WHY THIS IS NOT JUST "SERIALIZE THE CHAIN". A `.minipsf` is an overlay: it carries its sequence and
// names its driver and sample bank through `_lib`, so it only plays beside the `.psflib` it came from.
// Merging the chain's texts into ONE program (and dropping every `_lib` tag) makes a file that carries
// its driver AND its bank, which is what an export has to do the moment the bank is not the one the
// library holds - the FF4 import's replaced bank is exactly that case.
//
// `song` supplies what belongs to the song's own container (version, reserved bytes, tags);
// `library` supplies the PS-X EXE header fields, because the entry point lives in the base member, not
// the overlay; `image` is the flattened (and, by the caller, possibly rewritten) program text, loaded
// at `flat.loadVma`. Every `_lib` tag is removed and `_selfcontained=1` added, which is what
// `psf_selfcontained.py` does on disk and what the player's own loader skips a library for.
[[nodiscard]] Result<Psf> makeSelfContained(const Psf& song, const Psf& library, const Program& flat,
                                            const std::vector<std::uint8_t>& image);

}  // namespace akseq::psf
