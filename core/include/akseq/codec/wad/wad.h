// Akao Sequencer — Nintendo WiiWare WAD: the container, its contents, and audio discovery.
//
// WHAT THIS IS. A WiiWare title ships as one WAD: a signed container around a ticket, a TMD (title
// metadata, whose content records name every file it holds) and the content files themselves. The
// user's Mega Man 9 (USA) (WiiWare).wad is the measured fixture for this module (docs/196).
//
// THE LAYOUT IS DOCUMENTED AND MEASURED, NOT ASSUMED:
//   WiiBrew "WAD files" (installable WADs) — header, section order, 0x40-byte alignment:
//     0x00 u32 headerSize (0x20)
//     0x04 u16 WAD type ('Is' installable, 'ib' boot2)
//     0x06 u16 WAD version (0)
//     0x08 u32 certificate chain size
//     0x0C u32 reserved (0)
//     0x10 u32 ticket size
//     0x14 u32 TMD size
//     0x18 u32 encrypted content data size
//     0x1C u32 footer size
//     0x20..0x40 alignment padding
//     then, each section aligned to 0x40: certificate chain, ticket, TMD, content data, optional footer.
//     The footer is an unencrypted build stamp (usually the first decrypted bytes of the first content).
//   WiiBrew "Title metadata" (TMD):
//     0x000 signature type (0x00010001 RSA-2048), 0x004 signature (0x100), 0x104 padding to 0x140
//     0x140 issuer (0x40), 0x180 version/ca_crl/signer_crl/vwii (4 bytes)
//     0x184 system version (u64), 0x18C title id (u64), 0x194 title type (u32),
//     0x198 group id (u16), 0x19A zero, 0x19C region (u16), 0x19E ratings (16), 0x1AE reserved (12),
//     0x1BA IPC mask (12), 0x1C6 reserved (18), 0x1D8 access rights (u32),
//     0x1DC title version (u16), 0x1DE content count (u16), 0x1E0 boot index (u16), 0x1E2 filler
//     0x1E4 content records: u32 content id, u16 index, u16 type (0x0001 normal, 0x4001 DLC,
//          0x8001 shared), u64 size, 20-byte SHA-1 of the plaintext content.
//   WiiBrew "Ticket": the title key is the 16 bytes at 0x1BF, AES-128-CBC encrypted with the console's
//     common key, IV = the 8-byte title id followed by eight zero bytes; each content is AES-128-CBC
//     with the title key, IV = the content index (u16 big-endian) followed by fourteen zero bytes.
//     THE COMMON KEY IS NOT COMPILED IN: retail WADs are encrypted and this module takes the key from
//     the caller (`WadKeys`), so a build carries no console secret (docs/196 §196.5).
//
// WHAT A WiiWare WAD HOLDS. Measured on Mega Man 9: 11 contents — a banner, the main data archive, the
// DOL (the TMD's boot index 10) and seven System-Menu shared contents. Ten of them are U8 ("arc")
// archives (the U8 reader below walks them) and the game's audio is `rockman9.brsar` INSIDE the main
// data content: a Wii JAudio2 BRSAR (RSAR) holding 132 RSEQ sequences, 1 RBNK bank, 5 RWSD wave files
// and 6 RWAR wave archives (docs/196 §196.4). That is NOT the GameCube `.baa`/BMS/WSYS family the GC
// import path reads: the JAudio2 decoders do not exist yet, so audio discovery reports it by name
// (`WadAudioKind::JAudio2Archive` + the counts) and the doc states exactly what the next increment
// must add. Nothing here fabricates a GameCube set image from a BRSAR.
//
// This module is a pure function of its bytes (docs/83 §2): no file I/O, no UI, no globals. The caller
// owns the bytes and the key. Big-endian throughout, as the format is.

#pragma once

#include "akseq/base/error.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace akseq::codec::wad {

using base::Code;
using base::Error;

template <class T>
using Result = base::Result<T>;

// ---------------------------------------------------------------------------------------------------
// The container (docs/196 §196.2)
// ---------------------------------------------------------------------------------------------------

struct WadHeader {
  std::uint32_t headerSize = 0;
  std::string type;  // "Is" (installable) or "ib" (boot2)
  std::uint16_t version = 0;
  std::uint32_t certificateSize = 0;
  std::uint32_t reserved = 0;
  std::uint32_t ticketSize = 0;
  std::uint32_t titleMetadataSize = 0;
  std::uint32_t contentSize = 0;  // the whole content-data region, padding included
  std::uint32_t footerSize = 0;
  std::uint64_t certificateOffset = 0;
  std::uint64_t ticketOffset = 0;
  std::uint64_t titleMetadataOffset = 0;
  std::uint64_t contentOffset = 0;
  std::uint64_t footerOffset = 0;
};

// One TMD content record plus where it lands. `offset` is absolute in the WAD; `size` is the plaintext
// size (the stored ciphertext is padded up to the next 16-byte block inside the 0x40-aligned slot).
struct WadContent {
  std::uint32_t id = 0;
  std::uint16_t index = 0;
  std::uint16_t type = 0;  // raw TMD type: 0x0001 normal, 0x4001 DLC, 0x8001 shared
  std::uint64_t offset = 0;
  std::uint64_t size = 0;
  std::array<std::uint8_t, 20> sha1{};  // of the PLAINTEXT content; see decryptWadContents
  bool bootContent = false;             // the TMD's boot index names this content (the DOL)
  bool shared = false;                  // type 0x8001: a /shared1 content (System Menu assets here)
};

struct WadTitle {
  std::string issuer;  // "Root-CA00000001-CP00000004"
  std::uint8_t version = 0;
  std::uint8_t caCrlVersion = 0;
  std::uint8_t signerCrlVersion = 0;
  std::uint8_t vwii = 0;
  std::uint64_t systemVersion = 0;
  std::uint64_t titleId = 0;  // 0x0001000157523945 = 00010001-"WR9E"
  std::uint32_t titleType = 0;
  std::uint16_t groupId = 0;
  std::uint16_t region = 0;  // 0 Japan, 1 USA, 2 Europe, 3 region free, 4 Korea
  std::uint32_t accessRights = 0;
  std::uint16_t titleVersion = 0;
  std::uint16_t contentCount = 0;
  std::uint16_t bootIndex = 0;
};

struct WadImage {
  WadHeader header;
  WadTitle title;
  std::vector<WadContent> contents;  // TMD order === stored order
  std::uint64_t storedEnd = 0;       // footer offset + footer size (the WAD's own end)
  std::vector<std::string> notes;    // what the parse observed but does not act on
};

// Parse an installable WAD. Named refusals (never a partial read): a span shorter than the header
// (TooSmall), a backup WAD or another magic (BadSignature/UnsupportedVersion with the bytes named), a
// section offset/size that leaves the file, a TMD too small for the content count it declares, an
// implausible content count, a content that overruns the content region, and a footer that leaves the
// file (all CorruptHeader with the offending offset in Error::offset).
[[nodiscard]] Result<WadImage> parseWad(std::span<const std::uint8_t> bytes);

// ---------------------------------------------------------------------------------------------------
// U8 ("arc"): how a WiiWare .app content stores its files (docs/196 §196.3)
// ---------------------------------------------------------------------------------------------------
//
// MEASURED LAYOUT (the same one the public U8 description gives; docs/196 §196.3):
//   0x00 "U8" magic 0x55AA382D; 0x04 u32 root node offset (0x20); 0x08 u32 header size; 0x0C u32 data
//   offset; nodes at `root`, 12 bytes: u32 (type in the TOP byte, 0x01 directory / 0x00 file; name
//   offset in the low 24 bits, relative to the string table), u32 (file: absolute body offset in the
//   archive / directory: parent node index), u32 (file: body size / directory: index one past its last
//   descendant). Node 0 is the root and its size field is the TOTAL NODE COUNT. The string table starts
//   at root + 12 * nodeCount. A directory's "." entry repeats its parent's range and is skipped.
struct U8Member {
  std::string path;
  std::uint64_t offset = 0;  // absolute in the archive
  std::uint32_t size = 0;
};

[[nodiscard]] Result<std::vector<U8Member>> readU8(std::span<const std::uint8_t> bytes,
                                                   std::size_t maxMembers = 65536);

// ---------------------------------------------------------------------------------------------------
// BRSAR (Wii JAudio2, "RSAR"): the archive Mega Man 9's music is in (docs/196 §196.4)
// ---------------------------------------------------------------------------------------------------
//
// MEASURED against the mm9 fixture and the public BRSAR description (mkwiiki "BRSAR (File Format)"):
//   0x00 "RSAR"; 0x04 u16 BOM 0xFEFF; 0x06 u16 version (0x0104 here); 0x08 u32 file size;
//   0x0C u16 header size (0x40); 0x0E u16 section count (3); 0x10..0x28 SYMB/INFO/FILE offset+size.
//   SYMB: 0x08 u32 offset to the file name table (relative to the section + 8): u32 count then u32
//     name offsets; a name lives at section + 8 + offset. The other trees (sound/player/group/bank)
//     are the BRSAR index the file-name table feeds; this increment reads only the names.
//   INFO: DataRefs at 0x08..0x30 (sound data, soundbank, player, file table, group, sound count); a
//     DataRef is 8 bytes: u8 type (1 = offset), u8 data type, u16 reserved, u32 value, and the target
//     lives at section + 8 + value. The file table begins with u32 N (the number of embedded files).
//   FILE: 0x00 "FILE"; 0x04 u32 size; 0x08..0x20 padding; then the file bodies, each 0x20-aligned,
//     in file-table order. The bodies carry their own magics: RSEQ (sequence), RBNK (bank),
//     RWSD (wave file), RWAR (wave archive); each states its size at +0x08.
struct BrsarSummary {
  std::uint16_t version = 0;
  std::uint32_t fileSize = 0;
  std::uint16_t headerSize = 0;
  std::uint16_t sectionCount = 0;
  std::uint32_t nameCount = 0;
  std::vector<std::string> names;  // the SYMB file name table, in index order
  std::uint32_t fileCount = 0;     // INFO file-table entry count (the embedded files)
  std::uint32_t sequenceCount = 0;     // RSEQ bodies in FILE (0x20-aligned)
  std::uint32_t bankCount = 0;         // RBNK
  std::uint32_t waveArchiveCount = 0;  // RWAR
  std::uint32_t waveCount = 0;         // RWSD
};

[[nodiscard]] Result<BrsarSummary> parseBrsar(std::span<const std::uint8_t> bytes,
                                              std::size_t maxNames = 65536);

// ---------------------------------------------------------------------------------------------------
// Typed audio discovery (docs/196 §196.4)
// ---------------------------------------------------------------------------------------------------

enum class WadAudioKind : std::uint8_t {
  JAudio2Archive,     // a BRSAR (RSAR): Wii JAudio2, the family Mega Man 9 uses
  JAudio2Sequence,    // RSEQ
  JAudio2Bank,        // RBNK
  JAudio2WaveArchive, // RWAR
  JAudio2Wave,        // RWSD
  StreamedAudio,      // FSTM/RSTM (a streamed BRSTM)
};

[[nodiscard]] const char* audioKindName(WadAudioKind kind) noexcept;

struct WadAudioAsset {
  WadAudioKind kind = WadAudioKind::JAudio2Archive;
  std::string name;       // the member name when the container names it ("rockman9.brsar"), else ""
  std::string container;  // where it was found ("content 2", "content 2/rockman9.brsar", "")
  std::uint64_t offset = 0;  // offset inside the blob that was scanned
  std::uint64_t size = 0;    // declared size when the asset states one, else 0
  // A WAD's shared contents (TMD type 0x8001) are System Menu assets that travel in the container,
  // not the title's own data: Mega Man 9's WAD carries the Home Menu button sounds this way, and a
  // picker must be able to hide them (docs/196 §196.4).
  bool sharedContent = false;
};

struct WadAudioDiscovery {
  std::vector<WadAudioAsset> assets;
  std::vector<std::string> notes;        // what was measured (counts, names, versions)
  std::vector<std::string> unsupported;  // named reasons a discovered format is not decoded yet
  bool contentsEncrypted = false;        // true when the stored bytes fail their TMD SHA-1
  bool audioFound = false;               // any asset at all was recognised
};

// Discover audio in ONE blob (a decrypted content, a U8 member, or a bare archive). Handles a U8
// archive (walking its members, including nested archives), a BRSAR (header + name table + file
// census), and a bare asset (RSEQ/RBNK/RWAR/RWSD/FSTM/ADX) by its magic. Named refusals only for a
// malformed container; a blob with no audio is an OK empty result with a note.
[[nodiscard]] Result<WadAudioDiscovery> discoverAudio(std::span<const std::uint8_t> blob,
                                                     std::string_view nameHint = {});

// Discover audio across a parsed WAD's contents. Verifies each content against its TMD SHA-1: when the
// stored bytes do not match, the WAD is encrypted (retail) and the result says so BY NAME instead of
// reporting an empty archive (docs/196 §196.5). With plaintext contents (a decrypted WAD built by
// decryptWadContents, or a homebrew WAD) it walks the U8 contents to the BRSAR inside.
[[nodiscard]] Result<WadAudioDiscovery> discoverWadAudio(const WadImage& wad,
                                                        std::span<const std::uint8_t> bytes);

// ---------------------------------------------------------------------------------------------------
// Decryption (retail WADs) — the key is the CALLER's, never compiled in (docs/196 §196.5)
// ---------------------------------------------------------------------------------------------------

struct WadKeys {
  std::array<std::uint8_t, 16> commonKey{};  // the console common key, supplied by the caller
  [[nodiscard]] bool valid() const noexcept;
};

struct WadDecryptedContent {
  std::uint16_t index = 0;
  std::vector<std::uint8_t> bytes;  // exactly the TMD size
  bool sha1Verified = false;        // SHA-1(bytes) equals the TMD record: the key was right
};

struct WadDecryption {
  bool titleKeyDecrypted = false;
  std::vector<WadDecryptedContent> contents;
  std::vector<std::string> notes;
};

// Decrypt the ticket's title key with the common key and then every content with the title key. A
// wrong key is not a corrupt file: the result is OK with `sha1Verified == false` on the affected
// contents and a note saying so, so the caller can report "this key does not open this WAD".
[[nodiscard]] Result<WadDecryption> decryptWadContents(const WadImage& wad,
                                                      std::span<const std::uint8_t> bytes,
                                                      const WadKeys& keys);

// SHA-1 (the TMD's content digest). Public because the caller needs it to say "these bytes ARE the
// content the ticket signs" without reimplementing it.
[[nodiscard]] std::array<std::uint8_t, 20> sha1(std::span<const std::uint8_t> bytes) noexcept;

}  // namespace akseq::codec::wad
