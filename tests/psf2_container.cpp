//
// THE FILE FORMAT THIS PINS (docs/123 §123.1; layout proven by scratch/ps2/psf2tool.py and the
// oracle round-trip: rebuilding 109 Battle unmodified reproduced a byte-identical 8694-line trace):
//   * version byte 0x02 ("PSF2"); header byte-identical to PSF1 (reserved @4, N @8, CRC @12);
//   * the compressed PROGRAM is empty (N = 0) — "PSF2 can't have a program section";
//   * the RESERVED area is the filesystem: u32 count + 48-byte dirents (name[36], offs@36,
//     uncomp@40, bsize@44); uncomp==0 && bsize==0 = subdirectory, ALL offsets root-relative;
//     file data = X = ceil(uncomp/bsize) u32 zlib sizes, then the blocks;
//   * tags are the shared [TAG] tail (`_lib=ffx.psf2lib` on every FFX mini).
//
// WHAT EACH CHECK WOULD DO IF THE PSF2 EXTENSION WERE ABSENT OR WRONG:
//   [1] every mini parses: before the extension parse() refused 0x02 with UnsupportedVersion —
//       the whole FFX input path stands on this, exactly as psf_2sf [1] does for 0x24.
//   [2] N==0 with a (meaningless) CRC field parses: the CRC check must be conditional on a
//       non-empty program, or every real PSF2 fails CrcMismatch against its stored word.
//   [3] the three members of 109 Battle have the measured paths AND sizes (docs/123: 16384 /
//       491520 / 77) — a walker that inflated into the wrong buffer or mis-applied the
//       root-relative offsets yields different bytes, not different sizes only.
//   [4] corpus laws (92/92): BGM "BGM " magic, ntracks in 2..37, WD "WD" magic, and the
//       association BGM+4 == BGM+6 == WD+2 (the identity the input driver pairs on).
//   [5] the library: seven IRX members by exact name, ffxpatch.irx at its measured 141425 bytes,
//       every member an ELF — proves the walker on the FLAT lib FS too.
//   [6] `_lib` chain: loadChain resolves ffx.psf2lib beside the song (deepest first), and
//       flatten()/serialize() REFUSE a PSF2 (no program image to build / no PSF2 writer yet —
//       the P4 writer lands in its own round).
//   [S1..] synthetic refusals, fixture-free: program section present (UnsupportedVersion),
//       SSF still out of scope (regression), PSF1 CRC still enforced for N>0 (regression —
//       the conditional check must not weaken PSF1), entry-count overflow, path-separator and
//       ".." names, directory depth past kPsf2MaxDirDepth, directory cycles, corrupt zlib
//       blocks — plus a HAPPY synthetic FS (the embedded 9-byte zlib stream for "a") so the
//       walker's success path and psf2File() are proven without any fixture present.
//
// Fixture-gated for the [1]-[6] half: exits 3 (CTest SKIP) when FFXPS2/ is absent, like
// psf_2sf/ff8_import/ct_snes. The synthetic half runs first; a synthetic failure outranks a
// fixture skip (exit 1 before the gate).

#include "akseq/psf/psf_file.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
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
  check(error.code == want,
        what + " -- expected " + codeName(want) + ", got " + codeName(error.code) + " (" +
            error.detail + ")");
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

// A 16-byte PSF2 header (version 0x02) with the given reserved size / N / CRC.
std::vector<std::uint8_t> psf2Header(std::uint32_t reserved, std::uint32_t n, std::uint32_t crc) {
  std::vector<std::uint8_t> h(16, 0);
  std::memcpy(h.data(), "PSF", 3);
  h[3] = kPsf2Version;
  put32(h, 4, reserved);
  put32(h, 8, n);
  put32(h, 12, crc);
  return h;
}

// One 48-byte dirent: NUL-padded name, offs/uncomp/bsize.
void dirent(std::vector<std::uint8_t>& b, std::size_t off, const std::string& name,
            std::uint32_t offs, std::uint32_t uncomp, std::uint32_t bsize) {
  for (std::size_t i = 0; i < 36; ++i) b[off + i] = 0;
  std::memcpy(b.data() + off, name.data(), std::min<std::size_t>(name.size(), 35));
  put32(b, off + 36, offs);
  put32(b, off + 40, uncomp);
  put32(b, off + 44, bsize);
}

// zlib stream that inflates to exactly one byte 'a' (measured with python zlib.compress(b'a', 9)).
constexpr std::uint8_t kZlibA[] = {0x78, 0xDA, 0x4B, 0x04, 0x00, 0x00, 0x62, 0x00, 0x62};

// ---------------------------------------------------------------------------
// Synthetic suite (no fixtures): refusals + one happy filesystem.
// ---------------------------------------------------------------------------
void syntheticSuite() {
  std::printf("-- synthetic refusals and the fixture-free happy path\n");

  {
    // [S1] PSF2 with a program section: the engine's own loader calls this impossible
    // ("PSF2 can't have a program section"), so parse() must refuse it by name.
    auto h = psf2Header(0, 4, 0);
    const auto r = parse(h);
    checkCode("a PSF2 declaring a program section is refused", Code::UnsupportedVersion, r.error);
  }
  {
    // [S2] SSF stays out of scope (regression: accepting 0x02 must not open the family).
    std::vector<std::uint8_t> ssf(16, 0);
    std::memcpy(ssf.data(), "PSF", 3);
    ssf[3] = 0x11;
    const auto r = parse(ssf);
    checkCode("SSF (0x11) stays unsupported", Code::UnsupportedVersion, r.error);
  }
  {
    // [S3] PSF1 CRC enforcement survives the conditional check: N>0 still verifies, and a
    // mismatch is CrcMismatch — not silently skipped because "some versions skip the CRC".
    std::vector<std::uint8_t> psf1(16, 0);
    std::memcpy(psf1.data(), "PSF", 3);
    psf1[3] = kPsf1Version;
    put32(psf1, 8, 4);   // N = 4
    put32(psf1, 12, 1);  // stored CRC = 1 (cannot be crc32 of the appended bytes)
    const std::uint8_t prog[4] = {'a', 'b', 'c', 'd'};
    psf1.insert(psf1.end(), prog, prog + 4);
    const auto r = parse(psf1);
    checkCode("a PSF1 with a wrong program CRC is CrcMismatch", Code::CrcMismatch, r.error);
  }
  {
    // [S4] entry-count overflow: count*48 must be computed in 64 bits against the FS size.
    std::vector<std::uint8_t> fs(8, 0);
    put32(fs, 0, 0x10000000u);
    auto h = psf2Header(static_cast<std::uint32_t>(fs.size()), 0, 0);
    h.insert(h.end(), fs.begin(), fs.end());
    const auto r = parse(h);
    checkCode("a directory count that runs past the FS end is CorruptHeader", Code::CorruptHeader,
              r.error);
  }
  {
    // [S5] a path separator in a dirent name must be refused (the name is a COMPONENT).
    std::vector<std::uint8_t> fs(4 + 48, 0);
    put32(fs, 0, 1);
    dirent(fs, 4, "music/x", 0, 0, 0);
    auto h = psf2Header(static_cast<std::uint32_t>(fs.size()), 0, 0);
    h.insert(h.end(), fs.begin(), fs.end());
    const auto r = parse(h);
    checkCode("a dirent name carrying '/' is CorruptHeader", Code::CorruptHeader, r.error);
  }
  {
    // [S6] ".." must never be a walkable component.
    std::vector<std::uint8_t> fs(4 + 48, 0);
    put32(fs, 0, 1);
    dirent(fs, 4, "..", 0, 0, 0);
    auto h = psf2Header(static_cast<std::uint32_t>(fs.size()), 0, 0);
    h.insert(h.end(), fs.begin(), fs.end());
    const auto r = parse(h);
    checkCode("a '..' dirent name is CorruptHeader", Code::CorruptHeader, r.error);
  }
  {
    // [S7] depth: ten nested single-entry directories walk past kPsf2MaxDirDepth (8). Each
    // block is 4 + 48 = 52 bytes; block k points at block k+1; the last has count 0.
    constexpr int kLevels = 10;
    std::vector<std::uint8_t> fs(52 * kLevels, 0);
    for (int lvl = 0; lvl < kLevels; ++lvl) {
      const std::size_t base = static_cast<std::size_t>(lvl) * 52;
      put32(fs, base, lvl + 1 < kLevels ? 1u : 0u);
      if (lvl + 1 < kLevels) {
        dirent(fs, base + 4, "d", static_cast<std::uint32_t>(base + 52), 0, 0);
      }
    }
    auto h = psf2Header(static_cast<std::uint32_t>(fs.size()), 0, 0);
    h.insert(h.end(), fs.begin(), fs.end());
    const auto r = parse(h);
    checkCode("directory nesting past the depth bound is CorruptHeader", Code::CorruptHeader,
              r.error);
  }
  {
    // [S8] a self-referential directory is a cycle: the visited set stops it instead of
    // walking the same block until the stack overflows.
    std::vector<std::uint8_t> fs(4 + 48, 0);
    put32(fs, 0, 1);
    dirent(fs, 4, "loop", 0, 0, 0);  // subdirectory at offset 0 = itself
    auto h = psf2Header(static_cast<std::uint32_t>(fs.size()), 0, 0);
    h.insert(h.end(), fs.begin(), fs.end());
    const auto r = parse(h);
    checkCode("a directory cycle is CorruptHeader", Code::CorruptHeader, r.error);
  }
  {
    // [S9] a block whose bytes are not zlib is Inflate (the corrupt-stream path), with the
    // member name in the detail.
    std::vector<std::uint8_t> fs(4 + 48 + 4 + 4, 0);
    put32(fs, 0, 1);
    dirent(fs, 4, "junk.bin", 4 + 48, 4, 4);  // uncomp=4, bsize=4, one block
    put32(fs, 4 + 48, 4);                     // compressed size 4
    // four junk bytes already zero — not a zlib stream
    auto h = psf2Header(static_cast<std::uint32_t>(fs.size()), 0, 0);
    h.insert(h.end(), fs.begin(), fs.end());
    const auto r = parse(h);
    checkCode("a corrupt zlib block is Inflate", Code::Inflate, r.error);
    if (r.error.ok() || r.error.detail.find("junk.bin") == std::string::npos) {
      check(false, "the Inflate detail names the failing member (junk.bin)");
    } else {
      check(true, "the Inflate detail names the failing member (junk.bin)");
    }
  }
  {
    // [S10] THE HAPPY PATH, fixture-free: root count 1, a file entry whose single block
    // inflates to 'a' (declared 1 byte). parse succeeds, isPsf2 is set, psf2File() returns
    // exactly the one byte, and an absent path returns empty.
    std::vector<std::uint8_t> fs(4 + 48 + 4 + sizeof(kZlibA), 0);
    put32(fs, 0, 1);
    dirent(fs, 4, "hi.txt", 4 + 48, 1, 1);
    put32(fs, 4 + 48, static_cast<std::uint32_t>(sizeof(kZlibA)));
    std::memcpy(fs.data() + 4 + 48 + 4, kZlibA, sizeof(kZlibA));
    auto h = psf2Header(static_cast<std::uint32_t>(fs.size()), 0, 0);
    h.insert(h.end(), fs.begin(), fs.end());
    const auto r = parse(h);
    check(r.ok(), std::string("a minimal PSF2 filesystem parses (") +
                      (r.ok() ? std::string("ok")
                              : std::string(codeName(r.error.code)) + ": " + r.error.detail) +
                      ")");
    if (r.ok()) {
      check(r.value.isPsf2, "the container is marked isPsf2");
      check(r.value.header.version == kPsf2Version, "the version byte round-trips as 0x02");
      check(r.value.psf2Files.size() == 1, "exactly one file was walked");
      const auto bytes = r.value.psf2File("hi.txt");
      check(bytes.size() == 1 && !bytes.empty() && bytes[0] == 'a',
            "psf2File(\"hi.txt\") is the inflated byte 'a'");
      check(r.value.psf2File("missing.bin").empty(), "an absent path yields an empty span");
      check(r.value.exe.empty(), "a PSF2 has no program image");
      // flatten must refuse: there is no PS-X EXE to build (the FFX driver reads psf2Files).
      const auto flat = flatten(std::vector<Psf>{r.value});
      checkCode("flatten() refuses a PSF2 member", Code::UnsupportedVersion, flat.error);
      // serialize must refuse: this build writes PSF1 only (the P4 writer comes later).
      const auto out = serialize(r.value);
      checkCode("serialize() refuses a PSF2 container", Code::UnsupportedVersion, out.error);
    }
  }
}

// ---------------------------------------------------------------------------
// Fixture suite (FFXPS2/): the measured corpus laws.
// ---------------------------------------------------------------------------
int fixtureSuite() {
  const fs::path dir(AKSEQ_FFXPS2_DIR);
  if (!fs::is_directory(dir)) {
    std::printf("psf2_container: SKIP (no %s)\n", dir.string().c_str());
    return g_failed > 0 ? 1 : 3;
  }
  std::printf("-- fixtures (%s)\n", dir.string().c_str());

  std::vector<fs::path> minis;
  for (const fs::directory_entry& entry : fs::directory_iterator(dir)) {
    if (entry.is_regular_file() && entry.path().extension() == ".minipsf2") {
      minis.push_back(entry.path());
    }
  }
  check(minis.size() == 92, "the fixture set holds 92 .minipsf2 files (got " +
                                std::to_string(minis.size()) + ")");

  int parsedCount = 0;
  std::size_t totalTracksMin = 999;
  std::size_t totalTracksMax = 0;
  for (const fs::path& mini : minis) {
    const auto r = parseFile(mini);
    if (!r.ok()) {
      check(false, mini.filename().string() + " parses (" + codeName(r.error.code) + ": " +
                       r.error.detail + ")");
      continue;
    }
    ++parsedCount;
    const Psf& psf = r.value;
    if (!psf.isPsf2 || psf.header.version != kPsf2Version || psf.header.programSize != 0) {
      check(false, mini.filename().string() + " is a N=0 PSF2 with isPsf2 set");
      continue;
    }
    if (psf.psf2Files.size() != 3) {
      check(false, mini.filename().string() + " carries exactly three members (got " +
                       std::to_string(psf.psf2Files.size()) + ")");
      continue;
    }
    const auto lib = psf.tags.find("_lib");
    if (!lib || *lib != "ffx.psf2lib") {
      check(false, mini.filename().string() + " tags _lib=ffx.psf2lib");
      continue;
    }
    // The three members by measured layout: BGM under music/data/, WD under wave/, plus psf2.ini.
    const std::span<const std::uint8_t> bgm = psf.psf2File([&] {
      for (const auto& [name, bytes] : psf.psf2Files) {
        if (name.starts_with("music/") && name.ends_with(".bgm")) return name;
      }
      return std::string{};
    }());
    const std::span<const std::uint8_t> wd = psf.psf2File([&] {
      for (const auto& [name, bytes] : psf.psf2Files) {
        if (name.starts_with("wave/") && name.ends_with(".wd")) return name;
      }
      return std::string{};
    }());
    if (bgm.empty() || wd.empty()) {
      check(false, mini.filename().string() + " holds a music/*.bgm and a wave/*.wd");
      continue;
    }
    if (bgm.size() < 16 || std::memcmp(bgm.data(), "BGM ", 4) != 0) {
      check(false, mini.filename().string() + ": the BGM starts with \"BGM \"");
      continue;
    }
    if (wd.size() < 4 || std::memcmp(wd.data(), "WD", 2) != 0) {
      check(false, mini.filename().string() + ": the WD starts with \"WD\"");
      continue;
    }
    const std::size_t ntracks = bgm[8];
    totalTracksMin = std::min(totalTracksMin, ntracks);
    totalTracksMax = std::max(totalTracksMax, ntracks);
    if (ntracks < 2 || ntracks > 37) {
      check(false, mini.filename().string() + ": ntracks " + std::to_string(ntracks) +
                       " is inside the measured corpus range 2..37");
      continue;
    }
    // The association law: BGM+4 == BGM+6 == WD+2 (docs/123 §123.2, 92/92).
    const std::uint16_t id = static_cast<std::uint16_t>(bgm[4] | (bgm[5] << 8));
    const std::uint16_t assoc = static_cast<std::uint16_t>(bgm[6] | (bgm[7] << 8));
    const std::uint16_t wdId = static_cast<std::uint16_t>(wd[2] | (wd[3] << 8));
    if (id != assoc || assoc != wdId) {
      check(false, mini.filename().string() + ": BGM+4/BGM+6/WD+2 association (" +
                       std::to_string(id) + "/" + std::to_string(assoc) + "/" +
                       std::to_string(wdId) + ")");
      continue;
    }
  }
  check(parsedCount == 92, "all 92 minipsf2 parse with three members and the _lib tag (got " +
                               std::to_string(parsedCount) + ")");
  if (parsedCount == 92) {
    check(totalTracksMin == 2 && totalTracksMax == 37,
          "corpus ntracks spans the measured 2..37 (got " + std::to_string(totalTracksMin) + ".." +
              std::to_string(totalTracksMax) + ")");
  }

  {
    // [3] 109 Battle's measured member sizes (docs/123 §123.1/§123.2).
    const auto r = parseFile(dir / "109 Battle.minipsf2");
    check(r.ok(), "109 Battle.minipsf2 parses");
    if (r.ok()) {
      check(r.value.psf2File("music/data/music016.bgm").size() == 16384,
            "music/data/music016.bgm is 16384 bytes");
      check(r.value.psf2File("wave/wave0016.wd").size() == 491520,
            "wave/wave0016.wd is 491520 bytes");
      check(r.value.psf2File("psf2.ini").size() == 77, "psf2.ini is 77 bytes");
      const auto ini = r.value.psf2File("psf2.ini");
      const std::string iniText(reinterpret_cast<const char*>(ini.data()), ini.size());
      check(iniText.find("ffx.irx 016") != std::string::npos,
            "psf2.ini ends with the music number line 'ffx.irx 016'");
    }
  }

  {
    // [5] the library: seven ELF IRX members, ffxpatch.irx at its measured size.
    const auto r = parseFile(dir / "ffx.psf2lib");
    check(r.ok(), "ffx.psf2lib parses");
    if (r.ok()) {
      check(r.value.isPsf2 && r.value.psf2Files.size() == 7,
            "the library carries seven filesystem members (got " +
                std::to_string(r.value.psf2Files.size()) + ")");
      for (const char* name : {"cdvdnul.irx", "fakesif.irx", "ffx.irx", "ffxpatch.irx", "libsd.irx",
                               "myhost.irx", "psf2.irx"}) {
        const auto bytes = r.value.psf2File(name);
        check(!bytes.empty(), std::string("library member present: ") + name);
        check(bytes.size() >= 4 && bytes[0] == 0x7F && bytes[1] == 'E' && bytes[2] == 'L' &&
                  bytes[3] == 'F',
              std::string("library member is ELF: ") + name);
      }
      check(r.value.psf2File("ffxpatch.irx").size() == 141425,
            "ffxpatch.irx is the measured 141425 bytes");
    }
  }

  {
    // [6] the `_lib` chain resolves beside the song, deepest = the library.
    const fs::path song = dir / "109 Battle.minipsf2";
    const auto chain = loadChainAllowMissingLibraries(song, nullptr);
    check(chain.ok(), "loadChain resolves 109 Battle with its library");
    if (chain.ok()) {
      check(chain.value.size() == 2, "the chain is [psf2lib, song] (got " +
                                         std::to_string(chain.value.size()) + " members)");
      if (chain.value.size() == 2) {
        check(chain.value.front().isPsf2 && chain.value.front().psf2Files.size() == 7,
              "the deepest member is the seven-file PSF2 library");
        check(chain.value.back().isSongMember, "the song member is flagged isSongMember");
      }
    }
  }

  return g_failed > 0 ? 1 : 0;
}

}  // namespace

int main() {
  syntheticSuite();
  return fixtureSuite();
}
