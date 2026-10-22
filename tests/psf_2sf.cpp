// Akao Sequencer -- the PSF-family 2SF container (version 0x24, Nintendo DS), and WHY EACH CHECK EXISTS.
//
// THE FILE FORMAT THIS PINS (measured on the three DS fixture sets, docs/121):
//   * the first four bytes are "PSF$" because the version byte at offset 3 is 0x24;
//   * the 16-byte header is the PSF1 header (reserved @4, compressed size @8, CRC-32 @12);
//   * the decompressed program is `u32 loadAddress, u32 dataSize, data[dataSize]` -- NOT a PS-X EXE;
//   * a `.2sflib` is the DS ARM7 firmware image carrying the SDAT archive (load address 0, ~16-20 MB);
//   * a `.mini2sf` is TEN BYTES: load address 0x000D0FC0, dataSize 2, payload = the u16 sequence id.
//     Its whole contribution to the merged image is those two bytes patched over the library.
//
// WHAT EACH CHECK WOULD DO IF THE CONTAINER EXTENSION WERE ABSENT OR WRONG:
//   [1] a `.mini2sf` parses at all. Before the round `parse` refused 0x24 with UnsupportedVersion, so
//       this is the check the whole NDS input path stands on.
//   [2] the program prefix is read correctly. If `parse` treated the program as a PS-X EXE (or ignored
//       the prefix) `psfLoadAddress`/`psfDataSize` would be 0 and the overlay test below would pass on
//       two zero bytes -- so the values are asserted, not just the size.
//   [3] `_lib` resolution finds the `.2sflib` beside the song and puts it DEEPEST FIRST. If the chain
//       order flipped, flatten would overlay the 20 MB library on top of the song's two bytes.
//   [4] flatten merges in the 2SF memory layout: the image is the library's payload (a PS-X-EXE
//       flatten would refuse the program, and a wrong layout would produce a different length).
//   [5] THE SONG SELECTION IS READABLE. The overlay is carried on `Program` because the flattened image
//       alone cannot say which of the file's bytes were the song's patch; this check proves the
//       carried bytes are the ones actually present in the image.
//   [6] THE ARCHIVE IS WHERE THE MEASURED LAYOUT SAYS. All three libraries carry
//       `SDAT\xFF\xFE\x00\x01` at ARM7 offset 0xE91A0 (image offset 0xE91A4 with the 4-byte load
//       address in front), and the SDAT's own size word matches the round's measurement. This is the
//       address the NDS input driver locates the archive by.
//   [7] every file of all three sets, not just the first: 71 + 59 + 56 = 186 mini2sf files. A fix that
//       worked on one rip and not the others is exactly the class of bug this project has paid for.
//   [8] the refusals. A PSF2 (0x02) header is no longer UnsupportedVersion (0x02 gained PSF2
//       filesystem support, docs/123 — see tests/psf2_container); a bare one with no reserved area
//       must still fail rather than parse as a PSF1. Writing a 2SF back out must be
//       refused rather than written with a PSF1 version byte, and a chain that mixes PSF1 and 2SF
//       members must be refused instead of flattened into nonsense.
//
// Fixture-gated: exits 3 (CTest SKIP) when DS/ is absent, like ff8_import/ff9_import/ct_snes.

#include "akseq/psf/psf_file.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace akseq::psf;

namespace {

int g_passed = 0;
int g_failed = 0;

void check(bool condition, const std::string& what) {
  if (condition) {
    ++g_passed;
    std::printf("  PASS: %s\n", what.c_str());
  } else {
    ++g_failed;
    std::printf("  FAIL: %s\n", what.c_str());
  }
}

void checkCode(const std::string& what, Code want, const Error& error) {
  if (error.ok()) {
    check(false, what + " -- expected " + codeName(want) + ", got success");
    return;
  }
  check(error.code == want, what + " -- expected " + codeName(want) + ", got " + codeName(error.code) +
                                " (" + error.detail + ")");
}

std::vector<std::uint8_t> readFile(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return {};
  in.seekg(0, std::ios::end);
  const std::streamoff size = in.tellg();
  in.seekg(0, std::ios::beg);
  std::vector<std::uint8_t> bytes(static_cast<std::size_t>(std::max<std::streamoff>(size, 0)));
  in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  return bytes;
}

void put32(std::vector<std::uint8_t>& b, std::size_t off, std::uint32_t v) {
  b[off + 0] = static_cast<std::uint8_t>(v & 0xFF);
  b[off + 1] = static_cast<std::uint8_t>((v >> 8) & 0xFF);
  b[off + 2] = static_cast<std::uint8_t>((v >> 16) & 0xFF);
  b[off + 3] = static_cast<std::uint8_t>((v >> 24) & 0xFF);
}

// The three sets and their measured library payload sizes. These are contracts, not guesses: they are
// the numbers docs/121 records for the three `.2sflib` files, so a change in the flatten rule that
// alters the merged image length fails here by name.
struct GameSet {
  const char* folder;
  const char* library;
  std::uint32_t libraryDataBytes;
  int miniFiles;
  std::uint32_t sdatSizeWord;  // the SDAT header's own size word (program offset 0xE91AC)
};

constexpr GameSet kSets[] = {
    {"CT", "NTR-YQUJ-JPN.2sflib", 20439932u, 71, 0x12951E0u},
    {"FF3", "NTR-AFFE-USA.2sflib", 17060028u, 59, 0xF5BF20u},
    {"FF4", "NTR-YF4E-USA.2sflib", 16074844u, 56, 0xE6B6C0u},
};

// The measured layout constants (docs/121):
//   * the mini overlay address: every `.mini2sf` program is `u32 0x000D0FC0, u32 2, u16 sequenceId`;
//   * the SDAT signature's offset inside the DECOMPRESSED PROGRAM (`0xE91A4`). The payload the
//     container overlays starts 8 bytes later (after the load-address word and the data-size word), so
//     the signature lands at FLATTENED-IMAGE offset 0xE919C. The round's brief quoted "image offset
//     0xE91A0", which counts from the program's 4-byte load-address word and therefore omits the
//     4-byte data-size word that follows it: 0xE91A0 + 4 = 0xE91A4. Both statements describe the same
//     byte; docs/121 records the reconciliation.
constexpr std::uint32_t kMiniOverlayVma = 0x000D0FC0u;
constexpr std::uint32_t kSdatProgramOffset = 0x000E91A4u;
constexpr std::size_t kPayloadPrefix = 8;  // u32 loadAddress + u32 dataSize
constexpr std::uint32_t kSdatImageOffset = kSdatProgramOffset - static_cast<std::uint32_t>(kPayloadPrefix);

const std::uint8_t kSdatSignature[8] = {'S', 'D', 'A', 'T', 0xFF, 0xFE, 0x00, 0x01};

std::string hex32(std::uint32_t v) {
  char buf[16];
  std::snprintf(buf, sizeof(buf), "0x%08X", v);
  return buf;
}

}  // namespace

int main() {
  const fs::path dir(AKSEQ_DS_DIR);
  if (!fs::exists(dir)) {
    std::printf("psf_2sf: SKIP (no %s)\n", dir.string().c_str());
    return 3;
  }

  std::printf("== 2SF container: version 0x24, program prefix, _lib chain, 2SF flatten, SDAT location\n");

  for (const GameSet& set : kSets) {
    const fs::path gameDir = dir / set.folder;
    if (!fs::exists(gameDir)) {
      std::printf("  SKIP: %s is not present\n", gameDir.string().c_str());
      continue;
    }
    std::printf("-- %s\n", set.folder);

    // ---- [1]/[2] the song member parses, and its program prefix is the measured one --------------
    std::vector<fs::path> minis;
    for (const auto& entry : fs::directory_iterator(gameDir)) {
      if (entry.is_regular_file() && entry.path().extension() == ".mini2sf") minis.push_back(entry.path());
    }
    std::sort(minis.begin(), minis.end());
    check(static_cast<int>(minis.size()) == set.miniFiles,
          std::string(set.folder) + ": " + std::to_string(minis.size()) + " .mini2sf files (expected " +
              std::to_string(set.miniFiles) + ")");
    if (minis.empty()) continue;

    auto parsedSong = parseFile(minis.front());
    if (!parsedSong.ok()) {
      check(false, std::string(set.folder) + ": mini2sf parses (" + parsedSong.error.detail + ")");
      continue;
    }
    const Psf& song = parsedSong.value;
    check(song.header.version == kNds2sfVersion && song.isNds2sf,
          std::string(set.folder) + ": version byte is 0x24 and the program is 2SF");
    check(song.psfLoadAddress == kMiniOverlayVma && song.psfDataSize == 2 &&
              song.overlayData().size() == 2,
          std::string(set.folder) + ": song program is load address " + hex32(kMiniOverlayVma) +
              ", dataSize 2, 2 payload bytes");

    // ---- [3] the `_lib` chain resolves, deepest first ------------------------------------------
    auto chain = loadChain(minis.front());
    if (!chain.ok()) {
      check(false, std::string(set.folder) + ": chain loads (" + chain.error.detail + ")");
      continue;
    }
    check(chain.value.size() == 2, std::string(set.folder) + ": chain has 2 members (library, song)");
    if (chain.value.size() != 2) continue;
    const Psf& library = chain.value.front();
    const Psf& songMember = chain.value.back();
    check(songMember.isSongMember && !library.isSongMember,
          std::string(set.folder) + ": the user's file is marked as the song member, not the library");
    check(library.isNds2sf && library.psfLoadAddress == 0 &&
              library.psfDataSize == set.libraryDataBytes,
          std::string(set.folder) + ": library is a 2SF program at load address 0 with +" +
              std::to_string(set.libraryDataBytes) + " payload bytes");
    check(songMember.tags.find("_lib") && *songMember.tags.find("_lib") == set.library,
          std::string(set.folder) + ": the song's `_lib` tag names the library");
    check(songMember.tags.find("title") != std::nullopt,
          std::string(set.folder) + ": the song carries a tag title");

    // ---- [4]/[5]/[6] the merged image, the carried overlay, and the SDAT ------------------------
    auto flat = flatten(chain.value);
    if (!flat.ok()) {
      check(false, std::string(set.folder) + ": 2SF flatten succeeds (" + flat.error.detail + ")");
      continue;
    }
    check(flat.value.loadVma == 0 && flat.value.image.size() == set.libraryDataBytes,
          std::string(set.folder) + ": flattened image is the library payload, " +
              std::to_string(flat.value.image.size()) + " bytes at load address 0");
    check(flat.value.overlayVma == kMiniOverlayVma && flat.value.overlay.size() == 2,
          std::string(set.folder) + ": the song overlay is carried (address " + hex32(kMiniOverlayVma) +
              ", 2 bytes)");
    if (flat.value.overlayVma == kMiniOverlayVma && flat.value.overlay.size() == 2 &&
        flat.value.image.size() > kMiniOverlayVma + 2) {
      const std::size_t at = static_cast<std::size_t>(flat.value.overlayVma - flat.value.loadVma);
      check(flat.value.image[at] == flat.value.overlay[0] &&
                flat.value.image[at + 1] == flat.value.overlay[1],
            std::string(set.folder) + ": the overlay bytes are the ones patched into the image");
    }
    const std::size_t sdatAt = static_cast<std::size_t>(kSdatImageOffset);
    check(flat.value.image.size() > sdatAt + 12 && std::equal(std::begin(kSdatSignature),
                                                              std::end(kSdatSignature),
                                                              flat.value.image.begin() +
                                                                  static_cast<std::ptrdiff_t>(sdatAt)),
          std::string(set.folder) + ": SDAT signature at flattened-image offset " +
              hex32(kSdatImageOffset) + " (program " + hex32(kSdatProgramOffset) + ")");
    if (flat.value.image.size() > sdatAt + 12) {
      const std::uint8_t* p = flat.value.image.data() + sdatAt + 8;
      const std::uint32_t sizeWord = static_cast<std::uint32_t>(p[0]) |
                                     (static_cast<std::uint32_t>(p[1]) << 8) |
                                     (static_cast<std::uint32_t>(p[2]) << 16) |
                                     (static_cast<std::uint32_t>(p[3]) << 24);
      check(sizeWord == set.sdatSizeWord,
            std::string(set.folder) + ": SDAT size word is the measured value");
    }

    // ---- [7] every song file: the same container, the measured overlay address ------------------
    int parsedAll = 0;
    int overlaysMatch = 0;
    int bad = 0;
    std::string firstBad;
    for (const fs::path& mini : minis) {
      auto one = parseFile(mini);
      if (!one.ok()) {
        ++bad;
        if (firstBad.empty()) firstBad = mini.filename().string() + ": " + one.error.detail;
        continue;
      }
      ++parsedAll;
      if (one.value.isNds2sf && one.value.psfLoadAddress == kMiniOverlayVma &&
          one.value.psfDataSize == 2) {
        ++overlaysMatch;
      } else {
        ++bad;
        if (firstBad.empty()) firstBad = mini.filename().string() + ": unexpected program prefix";
      }
    }
    check(bad == 0 && parsedAll == set.miniFiles && overlaysMatch == set.miniFiles,
          std::string(set.folder) + ": all " + std::to_string(parsedAll) + " songs parse with the measured "
          "overlay prefix" + (bad == 0 ? "" : " -- " + firstBad));

    // A chain load of EVERY song resolves its library; the CT set has 71 files and the shared library
    // is one file, so a resolver that walked the directory once per file must still agree.
    int chainsOk = 0;
    for (const fs::path& mini : minis) {
      auto one = loadChain(mini);
      if (one.ok() && one.value.size() == 2) ++chainsOk;
    }
    check(chainsOk == set.miniFiles,
          std::string(set.folder) + ": " + std::to_string(chainsOk) + "/" +
              std::to_string(set.miniFiles) + " songs resolve their `_lib` library");
  }

  // ---- [8] the refusals -------------------------------------------------------------------------
  std::printf("-- refusals\n");
  {
    // A PSF2 header parses as the FILESYSTEM container now (docs/123 — the 0x02 support moved to
    // tests/psf2_container); a bare 0x02 with NO reserved area has no filesystem at all, so it
    // fails there — with CorruptHeader, not as a PSF1/2SF program image. What must NOT happen is
    // this header parsing as a PSF1 (empty program + CRC 0 is a valid-shaped PSF1).
    std::vector<std::uint8_t> psf2(16, 0);
    std::memcpy(psf2.data(), "PSF", 3);
    psf2[3] = 0x02;
    put32(psf2, 8, 0);
    const auto refused = parse(psf2);
    checkCode("a PSF2 (0x02) header with no filesystem is refused", Code::CorruptHeader,
              refused.error);
  }
  {
    // A 2SF program whose declared payload is larger than the bytes it actually carries is corrupt. The
    // container-level check runs in `parse`; the flatten-level check runs on a hand-built `Psf`, which is
    // how a caller that assembles a chain itself is protected. Both are asserted here because a fix to
    // one of them must not leave the other accepting nonsense.
    Psf lying;
    lying.header.version = kNds2sfVersion;
    lying.isNds2sf = true;
    lying.psfLoadAddress = kMiniOverlayVma;
    lying.psfDataSize = 0xFFFF;  // declares 65535 payload bytes ...
    lying.exe = {0xC0, 0x0F, 0x0D, 0x00, 0xFF, 0xFF, 0x00, 0x00};  // ... and carries none
    const auto refused = flatten(std::vector<Psf>{lying});
    checkCode("a 2SF program whose declared payload exceeds it is refused", Code::CorruptHeader,
              refused.error);
  }
  {
    // A hand-built chain with NO library still flattens to the song overlay alone. This is the
    // individual-file case (the DS equivalent of "the psflib is missing"): the container must not
    // crash, and the overlay must still be carried so a caller can name what the file selects.
    Psf song;
    song.header.version = kNds2sfVersion;
    song.isNds2sf = true;
    song.isSongMember = true;
    song.psfLoadAddress = kMiniOverlayVma;
    song.psfDataSize = 2;
    song.exe = {0xC0, 0x0F, 0x0D, 0x00, 0x02, 0x00, 0x00, 0x00, 0x34, 0x12};
    const auto flat = flatten(std::vector<Psf>{song});
    check(flat.ok() && flat.value.image.size() == 2 && flat.value.loadVma == kMiniOverlayVma &&
              flat.value.overlayVma == kMiniOverlayVma && flat.value.overlay.size() == 2 &&
              flat.value.overlay[0] == 0x34 && flat.value.overlay[1] == 0x12,
          "a song-only 2SF chain flattens to its overlay and carries it");
  }
  {
    // Writing a 2SF container is out of scope; it must be a named refusal, not a PSF1 file carrying a
    // 2SF body.
    Psf two;
    two.header.version = kNds2sfVersion;
    two.exe = {0x01, 0x02};
    const auto refused = serialize(two);
    checkCode("serializing a 2SF container is refused", Code::UnsupportedVersion, refused.error);
  }
  {
    // A chain that mixes the two layouts does not describe one program image.
    Psf psx;
    psx.header.version = kPsf1Version;
    std::vector<std::uint8_t> mixed(0x800 + 16, 0);
    std::memcpy(mixed.data(), "PS-X EXE", 8);
    psx.exe = mixed;
    Psf twosf;
    twosf.header.version = kNds2sfVersion;
    twosf.isNds2sf = true;
    twosf.psfLoadAddress = kMiniOverlayVma;
    twosf.psfDataSize = 2;
    twosf.exe = {0xC0, 0x0F, 0x0D, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00};
    std::vector<Psf> chain;
    chain.push_back(std::move(psx));
    chain.push_back(std::move(twosf));
    const auto refused = flatten(chain);
    checkCode("a chain mixing PSF1 and 2SF members is refused", Code::UnsupportedVersion, refused.error);
  }

  std::printf("psf_2sf: %d passed, %d failed\n", g_passed, g_failed);
  return g_failed == 0 ? 0 : 1;
}
