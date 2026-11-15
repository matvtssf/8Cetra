// Akao Sequencer -- PlayStation disc images: detect the music / sound-effect streams of every family
// this build can recognise, anywhere on the disc, instead of requiring the disc to be one named game.
//
// WHY THIS MODULE EXISTS. The disc route used to be a two-game router (FF7 AKAO, then TOSE SNTp) and
// refused everything else with one sentence. `docs/audits/13-psx-disc-gates-2026-11-15.md` measured what
// that sentence hid: a retail Chrono Cross disc whose ISO9660 tree is two files, with 59 structurally
// valid AKAO headers (ids 2..73) in raw sectors, is exactly the AKAO family the build already imports
// from PSF -- and it was refused as "not a disc this build can read". This scanner answers the question
// the user actually has ("what streams are on this ISO?") for every signature the build knows.
//
// WHAT IT IS NOT. It does not play anything and it does not claim a bank it does not have. Each
// `DiscStream` says which family it is, where it is, and whether a later decode can supply the
// instrument bank (`playable`). The shell decides what to do with a detected-but-unplayable stream:
// list it with the reason, never hide it.
//
// THE FOUR FAMILIES, and what their signatures are:
//   AkaoV1    an `AKAO` VERSION_1_0 header whose sequence also decodes with `akao::decodeAt` (FF7's
//             engine and the PS1 AKAO family).
//   AkaoV3    an `AKAO` VERSION_3_x header (track mask at +0x20, `instrRel` at +0x30 inside the block):
//             FF8 (3.1), FF9 / Chrono Cross / SaGa / Legend of Mana (3.2). Not decoded here -- the
//             sequence's instrument collection is a separate structure (akao_ff9_import).
//   SonySeqVab a Sony PSY-Q pack: `pBAV` VAB whose tables (FF5 PSX) or declared total size (FF1
//             Origins) land on a `pQES` SEQ. The FF1 shape carries its samples and is playable; the FF5
//             shape's samples live in a separate shared bank.
//   ToseSntp  a TOSE SNTp overlay: descriptor {u32 2, u32 0x0C, u32 seq_off} + `SNTp` bank + a 0x22/0x23
//             sequence header (docs/102). The SNTp disc scanner (sntp_iso.h) is the richer reader and
//             keeps ownership of that family's catalogue; this list exists so a disc that carries an
//             overlay somewhere unexpected still reports it.
//
// SCAN SCOPE. Every file in the ISO9660 tree (up to `maxFileBytes`) AND the image's user-data space
// outside those files (`scanRawSpace`). The second half is not optional in practice: Chrono Cross's
// music is addressed by the game's own LBA table and no ISO9660 extent covers it.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "akseq/base/error.h"
#include "akseq/codec/psx/disc_image.h"

namespace akseq::codec::psx {

enum class DiscStreamFamily : std::uint8_t {
  AkaoV1 = 0,      // "AKAO" VERSION_1_0 (FF7's engine and the PS1 AKAO family)
  AkaoV3 = 1,      // "AKAO" VERSION_3_x (FF8 3.1; FF9 / Chrono Cross / SaGa / Legend of Mana 3.2)
  SonySeqVab = 2,  // Sony PSY-Q `pQES` SEQ + `pBAV` VAB pack
  ToseSntp = 3,    // TOSE "SNTp" overlay (descriptor + bank + sequence)
};

// Stable ids, for a catalogue row and for a report ("akao-v1", "akao-v3", "sony-seq", "tose-sntp").
[[nodiscard]] const char* discStreamFamilyId(DiscStreamFamily family) noexcept;
// The human name ("AKAO V1_0", "AKAO V3.x", "Sony SEQ+VAB", "TOSE SNTp").
[[nodiscard]] const char* discStreamFamilyName(DiscStreamFamily family) noexcept;

enum class DiscStreamKind : std::uint8_t { Music = 0, SoundEffect = 1 };

// One detected stream. `offset` is a byte offset in the image's 2048-byte USER-DATA space (the same
// coordinate system DiscFile::offset uses), so a caller can re-read it with readDiscRange.
struct DiscStream {
  DiscStreamFamily family = DiscStreamFamily::AkaoV1;
  DiscStreamKind kind = DiscStreamKind::Music;
  std::string carrier;       // ISO path ("FIELD/5TOWER.DAT"), or empty when outside the ISO9660 tree
  std::uint64_t offset = 0;  // user-data byte offset of the stream (Sony: of the pack window)
  std::uint32_t bytes = 0;   // sequence span, or the pack window's length
  std::uint16_t id = 0;      // the AKAO header's own id (0 when the family has none)
  std::string label;         // "AKAO id 42", "Sony SEQ+VAB pack (ff1psx)", "SNTp overlay"
  // Whether a decode path exists with its instrument bank. AKAO V1_0 sequences are `true` only for the
  // FF7 family (which supplies SOUND/INSTR.*); this scanner leaves them `false` because a foreign disc's
  // bank is not located by this module. Sony's self-contained VAB pack is `true`.
  bool playable = false;
  std::string note;  // why it is / is not playable, one short sentence
};

// The whole offer for one image, with the evidence a report prints.
struct DiscStreamScan {
  DiscImageFormat format = DiscImageFormat::Unknown;
  std::uint64_t imageBytes = 0;
  std::string volumeLabel;
  std::string bootExecutable;
  std::size_t fileCount = 0;
  std::vector<DiscStream> streams;

  // Scan evidence: what was walked and what each family contributed.
  std::size_t filesScanned = 0;
  std::size_t rawBytes = 0;   // user-data bytes outside the ISO9660 extents
  std::size_t akaoV1Count = 0;
  std::size_t akaoV3Count = 0;
  std::size_t sonyCount = 0;
  std::size_t sntpCount = 0;
  std::size_t duplicates = 0;
  std::string detail;  // one-line summary for the status bar / info column
};

struct DiscStreamOptions {
  std::size_t maxFileBytes = 64u * 1024u * 1024u;  // per-file scan cap (a crafted image must stay bounded)
  std::size_t chunkBytes = 8u * 1024u * 1024u;     // raw-space read size
  std::size_t maxStreams = 4096;                   // a crafted image must not grow the list forever
  bool scanRawSpace = true;                        // bytes outside the ISO9660 tree
  bool scanFiles = true;                           // files in the ISO9660 tree
};

// Scan an image for every known stream family. A valid ISO9660 image ALWAYS succeeds, even with zero
// streams: the result then says what was walked, which is what lets the caller refuse by name without
// pretending it could not read the disc. A malformed image (no volume descriptor, unreadable extent)
// is the same named error openDiscImage gives.
[[nodiscard]] base::Result<DiscStreamScan> scanDiscStreams(const std::filesystem::path& imagePath,
                                                           const DiscStreamOptions& options = {});

}  // namespace akseq::codec::psx
