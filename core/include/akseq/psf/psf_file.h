// Akao Sequencer — PSF-family container (read/write).
//
// Implements Neill Corlett's PSF specification v1.4 for version byte 0x01 (PlayStation), the
// 0x24 "2SF" variant (Nintendo DS), and — since the PS2/FFX round (docs/122/123) — version
// byte 0x02 (PSF2). See docs/02-formats-psf-akao.md; section numbers in comments below
// refer to that document. The 2SF half is documented in docs/121, the PSF2 half in
// docs/123 §123.1.
//
// THE PSF2 VARIANT (version 0x02). The header is byte-identical to PSF1 (reserved size @4,
// compressed program size @8, CRC-32 @12, "[TAG]" tail), but the CONTENT layout inverts:
//
//   * The compressed PROGRAM section is EMPTY (N = 0) — "PSF2 can't have a program section"
//     (the oracle's own loader, eng_psf2.cc), and parse() refuses a non-zero one.
//   * The RESERVED area is not padding: it is a FILESYSTEM. `u32 count` at 0, then `count`
//     48-byte dirents (`name[36] NUL-padded`, `u32 offs@36`, `u32 uncomp@40`, `u32 bsize@44`).
//     `uncomp == 0 && bsize == 0` marks a SUBDIRECTORY whose block lives at `offs`; a FILE's
//     data at `offs` is `X = ceil(uncomp/bsize)` u32 little-endian zlib-block sizes followed by
//     the blocks themselves. ALL offsets are relative to the FS ROOT — the reference loader's
//     recursive drill never rebases (eng_psf2.cc `load_file_ex`), and the round-trip proof in
//     docs/123 rebuilt `109 Battle` with recomputed offsets to a byte-identical 8694-line
//     oracle trace.
//
//   A `.minipsf2` holds `music/data/musicNNN.bgm`, `wave/waveNNNN.wd`, `psf2.ini` (its last
//   line, `ffx.irx NNN`, names the music number to play) and `_lib=ffx.psf2lib` in its tags;
//   the library is another PSF2 whose FS carries the seven IOP IRX modules. The FFX INPUT
//   driver needs only the song member's own BGM and WD — the IRX images are driver code this
//   project never runs or emits (dossier D9; the P4 writer takes `ffx.psf2lib` from the
//   user's fixture set, docs/122 §122.2.8).
//
// Deliberate design points:
//   * The container never transcodes text. Tag values are raw bytes end to end, so an
//     untouched file re-emits byte-for-byte. Code-page conversion (e.g. CP932) belongs to
//     the localization layer, not here.  [dossier L-8]
//   * The CRC-32 covers the *compressed* program bytes, not the decompressed ones — and is
//     only meaningful when N > 0 (Corlett: filling it in is mandatory for a program; a PSF2
//     has none, so parse() checks it only when the program is non-empty). Verified against
//     VGMTrans PSFFile.cpp and against the FF7 fixture set (90/90).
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

// The versions this container understands. PSF1 (0x01) is the PlayStation program layout the FF7/FF8/
// FF9 paths write; 0x24 is Nintendo DS 2SF (see the header comment above); 0x02 is PSF2 (PS2 — the
// reserved area is the filesystem, see the header comment and docs/123 §123.1). Every other PSF-family
// version (SSF 0x11, GSF 0x22, SNSF 0x23, NCSF 0x25) is deliberately out of scope and is refused with
// Code::UnsupportedVersion, because none of them is a program image this project can hand to an
// importer.
inline constexpr std::uint8_t kPsf1Version = 0x01;
inline constexpr std::uint8_t kPsf2Version = 0x02;
inline constexpr std::uint8_t kNds2sfVersion = 0x24;

// PSF2 BOUNDS (crafted files must not ask for unbounded memory). The reserved area IS the
// filesystem for 0x02: measured FFX minipsf2 reserved areas run 171 KB..~1.06 MB (BGM + WD + ini);
// 16 MB leaves room for larger future titles. Per-file uncompressed bound matches the 2SF program
// bound's order of magnitude — the largest legitimate file is a ~1 MB WD bank (IRX modules are
// tens of KB).
inline constexpr std::uint32_t kMaxPsf2ReservedSize = 16u * 1024u * 1024u;
inline constexpr std::uint32_t kMaxPsf2FileSize = 64u * 1024u * 1024u;
// Directory nesting bound: FFX uses exactly one level (music/, wave/); 8 refuses a crafted
// cycle's deep recursion long before the visited-set would matter.
inline constexpr int kPsf2MaxDirDepth = 8;

// The 2SF program prefix: `u32 loadAddress, u32 dataSize` before the payload.
inline constexpr std::size_t kProgramPrefixSize = 8;

// THE 2SF PROGRAM BOUND. PSF1's spec limit (kMaxProgramSize, 2,033,664 bytes) is the size of a PS-X
// EXE image; a 2SF program is a DS ARM7 firmware image plus its SDAT archive, measured at
// 20,439,940 bytes for the Chrono Trigger DS library (15,109,328 compressed), 17,060,036 for FF3 and
// 16,074,852 for FF4. A bound has to exist (a crafted file must not ask for unbounded memory) but it
// has to be the largest thing a DS ARM7 image can be, not the PlayStation limit.
inline constexpr std::uint32_t kMax2sfProgramSize = 64u * 1024u * 1024u;
inline constexpr std::uint32_t kMax2sfImageSize = 128u * 1024u * 1024u;  // merged overlay result

struct Psf {
  Header header{};
  std::vector<std::uint8_t> reserved;  // R bytes, preserved verbatim
  std::vector<std::uint8_t> program;   // N compressed bytes, exactly as stored
  std::vector<std::uint8_t> exe;       // decompressed program (a PS-X EXE image, or a 2SF program)
  Tags tags;

  // ---- THE PSF2 (PS2) FILESYSTEM, version 0x02 only --------------------------------------------
  //
  // `parse()` walks the reserved area into these (path -> decompressed bytes), in FS order. For
  // PSF1/2SF they stay empty/false, so every existing caller is untouched — same contract as the
  // 2SF fields above. Paths use '/' separators exactly as the dirents name them ("music/data/
  // music016.bgm"). A mini's chain resolves via the same `_lib` tags as any PSF; the FFX input
  // driver reads the SONG member's own files and does not need the library's IRX images at all.
  bool isPsf2 = false;
  std::vector<std::pair<std::string, std::vector<std::uint8_t>>> psf2Files;

  // The bytes of one PSF2 filesystem member, or an empty span when the file is not PSF2 or the
  // path is absent. Linear scan: a mini has three members, a library seven.
  [[nodiscard]] std::span<const std::uint8_t> psf2File(std::string_view path) const noexcept;

  // ---- THE 2SF (NDS) PROGRAM HEADER, version 0x24 only ---------------------------------------
  //
  // `parse()` fills these for a 2SF member: the program's own `u32 loadAddress, u32 dataSize`
  // prefix, already validated against `exe`. For PSF1 they stay false/zero, so every existing
  // caller is untouched. `overlayData()` is the bytes this member contributes to the merged image.
  bool isNds2sf = false;
  std::uint32_t psfLoadAddress = 0;
  std::uint32_t psfDataSize = 0;

  // The bytes this member contributes to the flattened image: `exe[8 : 8 + psfDataSize]` for a 2SF
  // member, empty for a PSF1 one (whose contribution is its PS-X EXE text, read by `flatten`).
  [[nodiscard]] std::span<const std::uint8_t> overlayData() const noexcept {
    if (!isNds2sf || exe.size() < kProgramPrefixSize) return {};
    const std::size_t size = std::min<std::size_t>(psfDataSize, exe.size() - kProgramPrefixSize);
    return std::span<const std::uint8_t>(exe).subspan(kProgramPrefixSize, size);
  }

  // TRUE for the file the USER OPENED, false for a member that is this file's library. Only
  // `loadChain` sets it (a library is another file's "self" when its own chain is walked, so the flag
  // is cleared on everything a recursive walk brings in). It exists because a 2SF song's identity IS
  // its own overlay, and in a resolved chain the song is not always the last member: `loadChain`
  // places `self` after the FIRST reference that resolves, and numbered libraries follow it.
  bool isSongMember = false;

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
inline constexpr std::uint32_t kMaxProgramSize = 2033664;  // PSF spec v1.4 (PSF1 program only)
inline constexpr int kMaxLibDepth = 10;                    // PSF spec v1.4
inline constexpr std::size_t kTagSignatureSize = 5;        // "[TAG]"

[[nodiscard]] std::uint32_t crc32(std::span<const std::uint8_t> data);

// Parse a whole PSF-family file image (PSF1 or 2SF). Performs the CRC check.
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

// Write a PSF1 container back out. WRITING A 2SF IS DELIBERATELY NOT SUPPORTED: this round reads DS
// 2SF sets and exports them to the PlayStation FF9 target, so a 2SF `Psf` handed here is refused with
// Code::UnsupportedVersion rather than written with a PSF1 version byte and an unplayable body.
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
//
// FOR A 2SF CHAIN (version 0x24) the same merge is done in the 2SF memory layout instead: each
// member's `u8 data[dataSize]` is copied to its own `u32 loadAddress`, deepest first, so the song's
// two-byte patch lands on the library's ARM7 image. `initialPc`/`initialSp` are 0 (a 2SF program has
// no entry-point fields and this project does not emulate the ARM7), and the overlay that says WHICH
// song the file plays is carried out separately, because two bytes in a 20 MB image are not a
// decodable header:
struct Program {
  std::uint32_t initialPc = 0;
  std::uint32_t initialSp = 0;
  std::uint32_t loadVma = 0;
  std::uint32_t endVma = 0;
  std::vector<std::uint8_t> image;

  // 2SF ONLY: the SONG member's own overlay — the bytes that were patched into the image — and the
  // address they were patched at. For every .mini2sf in the three DS fixture sets this is address
  // 0x000D0FC0 and two bytes: the u16 SDAT sequence id (little-endian). Empty for a PSF1 program.
  // The bytes are also present inside `image` at `overlayVma - loadVma`; carrying them separately is
  // what lets a driver read the song selection without knowing a per-game stub address.
  std::uint32_t overlayVma = 0;
  std::vector<std::uint8_t> overlay;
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
//
// A 2SF member is refused (Code::UnsupportedVersion): there is no PS-X EXE header to carry, and the
// NDS round's export target is FF9. The function is PSF1-only by contract, like `serialize`.
[[nodiscard]] Result<Psf> makeSelfContained(const Psf& song, const Psf& library, const Program& flat,
                                            const std::vector<std::uint8_t>& image);

}  // namespace akseq::psf
