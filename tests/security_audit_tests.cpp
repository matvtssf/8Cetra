// Regression tests for the 2026-12-25 security audit remediations.
// All inputs are synthesized in memory or under a temporary directory under scratch/ (no fixtures needed).

#include "akseq/codec/gc/gc_container.h"
#include "akseq/codec/gc/gc_disc_image.h"
#include "akseq/codec/n64/n64_usf.h"
#include "akseq/codec/psx/disc_image.h"
#include "akseq/codec/wad/wad.h"
#include "akseq/emu/machine.h"
#include "akseq/project/project_file.h"
#include "akseq/sf2/sf2_import.h"

#include <zlib.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

namespace fs = std::filesystem;

int g_checks = 0;
int g_failures = 0;

void check(bool condition, std::string_view name, std::string_view detail = {}) {
  ++g_checks;
  if (condition) {
    std::printf("security_audit: PASS - %.*s\n", static_cast<int>(name.size()), name.data());
  } else {
    ++g_failures;
    std::printf("security_audit: FAIL - %.*s%s%.*s\n",
                static_cast<int>(name.size()), name.data(),
                detail.empty() ? "" : ": ",
                static_cast<int>(detail.size()), detail.data());
  }
}

void putLe16(std::vector<std::uint8_t>& buf, std::size_t off, std::uint16_t v) {
  buf[off + 0] = static_cast<std::uint8_t>(v & 0xFFu);
  buf[off + 1] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
}

void putLe32(std::vector<std::uint8_t>& buf, std::size_t off, std::uint32_t v) {
  buf[off + 0] = static_cast<std::uint8_t>(v & 0xFFu);
  buf[off + 1] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
  buf[off + 2] = static_cast<std::uint8_t>((v >> 16) & 0xFFu);
  buf[off + 3] = static_cast<std::uint8_t>((v >> 24) & 0xFFu);
}

void putBe16(std::vector<std::uint8_t>& buf, std::size_t off, std::uint16_t v) {
  buf[off + 0] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
  buf[off + 1] = static_cast<std::uint8_t>(v & 0xFFu);
}

void putBe32(std::vector<std::uint8_t>& buf, std::size_t off, std::uint32_t v) {
  buf[off + 0] = static_cast<std::uint8_t>((v >> 24) & 0xFFu);
  buf[off + 1] = static_cast<std::uint8_t>((v >> 16) & 0xFFu);
  buf[off + 2] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
  buf[off + 3] = static_cast<std::uint8_t>(v & 0xFFu);
}

void putBe64(std::vector<std::uint8_t>& buf, std::size_t off, std::uint64_t v) {
  putBe32(buf, off, static_cast<std::uint32_t>(v >> 32));
  putBe32(buf, off + 4, static_cast<std::uint32_t>(v & 0xFFFFFFFFu));
}

fs::path makeTempDir(std::string_view tag) {
  const fs::path base = fs::temp_directory_path() /
                        ("8cetra-sec-" + std::to_string(std::time(nullptr)) + "-" +
                         std::to_string(std::rand()) + "-" + std::string(tag));
  std::error_code ec;
  fs::remove_all(base, ec);
  fs::create_directories(base, ec);
  return base;
}

void testBrsarShortSymb() {
  // Craft a minimal BRSAR where INFO (0x28) and FILE (0x20) are valid sizes, but SYMB is only 4 bytes at EOF.
  // Before the fix, parseBrsar read symbOffset + 8 (8 bytes past the end of the buffer).
  const std::uint32_t infoOff = 0x40;
  const std::uint32_t infoSize = 0x28;
  const std::uint32_t fileOff = infoOff + infoSize;
  const std::uint32_t fileSize = 0x20;
  const std::uint32_t symbOff = fileOff + fileSize;
  const std::uint32_t symbSize = 4;
  const std::uint32_t total = symbOff + symbSize;

  std::vector<std::uint8_t> buf(total, 0);
  std::memcpy(buf.data(), "RSAR", 4);
  putBe16(buf, 4, 0xFEFFu);
  putBe16(buf, 6, 0x0104u);
  putBe32(buf, 8, total);
  putBe16(buf, 0x0C, 0x40u);
  putBe16(buf, 0x0E, 3u);
  putBe32(buf, 0x10, symbOff);
  putBe32(buf, 0x14, symbSize);
  putBe32(buf, 0x18, infoOff);
  putBe32(buf, 0x1C, infoSize);
  putBe32(buf, 0x20, fileOff);
  putBe32(buf, 0x24, fileSize);
  std::memcpy(buf.data() + infoOff, "INFO", 4);
  std::memcpy(buf.data() + fileOff, "FILE", 4);
  std::memcpy(buf.data() + symbOff, "SYMB", 4);

  auto res = akseq::codec::wad::parseBrsar(buf);
  check(!res.ok(), "wad::parseBrsar rejects 4-byte SYMB section without OOB read", res.error.detail);
}

void testCuePathTraversal() {
  const fs::path dir = makeTempDir("cue");
  const fs::path secret = dir.parent_path() / "secret.bin";
  {
    std::ofstream s(secret, std::ios::binary);
    s << "dummy";
  }
  const fs::path traversalCue = dir / "traversal.cue";
  {
    std::ofstream c(traversalCue, std::ios::binary);
    c << "FILE \"../secret.bin\" BINARY\n  TRACK 01 MODE1/2352\n    INDEX 01 00:00:00\n";
  }
  const fs::path uncCue = dir / "unc.cue";
  {
    std::ofstream c(uncCue, std::ios::binary);
    c << "FILE \"\\\\127.0.0.1\\share\\evil.bin\" BINARY\n  TRACK 01 MODE1/2352\n    INDEX 01 00:00:00\n";
  }
  auto r1 = akseq::codec::psx::openDiscImage(traversalCue);
  check(!r1.ok() && r1.error.detail.find("unsafe FILE") != std::string::npos,
        "psx::openDiscImage rejects ../ in .cue FILE", r1.error.detail);
  auto r2 = akseq::codec::psx::openDiscImage(uncCue);
  check(!r2.ok() && r2.error.detail.find("unsafe FILE") != std::string::npos,
        "psx::openDiscImage rejects UNC path in .cue FILE", r2.error.detail);

  std::error_code ec;
  fs::remove(secret, ec);
  fs::remove_all(dir, ec);
}

void testUsfDriveRelativeLib() {
  const fs::path dir = makeTempDir("usf");
  const fs::path usfPath = dir / "evil.miniusf";
  std::vector<std::uint8_t> file;
  file.resize(16, 0);
  file[0] = 'P';
  file[1] = 'S';
  file[2] = 'F';
  file[3] = 0x21;  // USF
  const std::string tag = "[TAG]\n_lib=C:other.usflib\n";
  file.insert(file.end(), tag.begin(), tag.end());
  {
    std::ofstream out(usfPath, std::ios::binary);
    out.write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
  }
  auto res = akseq::codec::n64::inspectUsfSong(usfPath);
  check(!res.ok(), "n64::inspectUsfSong rejects drive-relative _lib=C:other.usflib", res.error.detail);
  std::error_code ec;
  fs::remove_all(dir, ec);
}

void testRarcCyclicDirectory() {
  // Craft an RARC with 1 directory whose child is a directory pointing back to dir index 0.
  // Before the fix, readRarc recursed infinitely and overflowed the stack.
  std::vector<std::uint8_t> buf(0x40 + 0x10 + 0x14 + 0x10, 0);
  std::memcpy(buf.data(), "RARC", 4);
  putBe32(buf, 0x04, static_cast<std::uint32_t>(buf.size()));
  putBe32(buf, 0x10, 0);  // dataSize
  putBe32(buf, 0x20, 1);  // numDirs
  putBe32(buf, 0x24, 0x20);  // dirTableOffset rel 0x20 -> 0x40
  putBe32(buf, 0x28, 1);  // numFiles
  putBe32(buf, 0x2C, 0x30);  // fileTableOffset rel 0x20 -> 0x50
  putBe32(buf, 0x30, 0x10);  // stringSize
  putBe32(buf, 0x34, 0x44);  // stringOffset rel 0x20 -> 0x64
  // dir[0]: nameOff=1, entries=1, first=0
  putBe32(buf, 0x44, 1);
  putBe16(buf, 0x4A, 1);
  putBe32(buf, 0x4C, 0);
  // file[0]: flags=0x0200 (dir), nameOff=1 ("loop"), offset=0 (back to dir[0])
  putBe16(buf, 0x54, 0x0200);
  putBe16(buf, 0x56, 1);
  putBe32(buf, 0x58, 0);
  // strings: "\0loop\0"
  std::memcpy(buf.data() + 0x65, "loop", 4);

  auto res = akseq::codec::gc::readRarc(buf);
  check(res.ok() && res.value.empty(), "gc::readRarc terminates cleanly on cyclic directory");
}

void testRvzHugePackedSize() {
  const fs::path dir = makeTempDir("rvz");
  const fs::path rvzPath = dir / "huge.rvz";
  // Minimal uncompressed RVZ with 1 raw range and 1 group whose packedSize = 0xFFFFFFFF and compressed bit set.
  const std::uint32_t headerSize = 0x48;
  const std::uint32_t discInfoSize = 0xDC;
  const std::uint32_t groupTableOff = headerSize + discInfoSize;
  const std::uint32_t groupTableSize = 12;
  const std::uint32_t rawTableOff = groupTableOff + groupTableSize;
  const std::uint32_t rawTableSize = 24;
  const std::uint32_t chunkOff = rawTableOff + rawTableSize;
  const std::uint32_t chunkBytes = 16;  // tiny stored payload (rounded up to 4)
  std::vector<std::uint8_t> buf(chunkOff + chunkBytes, 0);
  std::memcpy(buf.data(), "RVZ\x01", 4);
  putBe32(buf, 0x0C, discInfoSize);
  putBe64(buf, 0x24, 0x10000u);  // isoSize
  // discInfo
  putBe32(buf, headerSize + 0x00, 1u);          // GameCube
  putBe32(buf, headerSize + 0x04, 0u);          // compression = none (table uncompressed)
  putBe32(buf, headerSize + 0x0C, 0x8000u);     // chunkSize
  putBe32(buf, headerSize + 0xB4, 1u);          // rawCount
  putBe64(buf, headerSize + 0xB8, rawTableOff);
  putBe32(buf, headerSize + 0xC0, rawTableSize);
  putBe32(buf, headerSize + 0xC4, 1u);          // groupCount
  putBe64(buf, headerSize + 0xC8, groupTableOff);
  putBe32(buf, headerSize + 0xD0, groupTableSize);
  // group[0]: offset = chunkOff/4, dataSize = 0x80000000 | chunkBytes, packedSize = 0xFFFFFFFF
  putBe32(buf, groupTableOff + 0, chunkOff / 4u);
  putBe32(buf, groupTableOff + 4, 0x80000000u | chunkBytes);
  putBe32(buf, groupTableOff + 8, 0xFFFFFFFFu);
  // raw[0]: offset=0, size=0x8000, groupIndex=0, groupCount=1
  putBe64(buf, rawTableOff + 0, 0);
  putBe64(buf, rawTableOff + 8, 0x8000u);
  putBe32(buf, rawTableOff + 16, 0);
  putBe32(buf, rawTableOff + 20, 1);

  {
    std::ofstream out(rvzPath, std::ios::binary);
    out.write(reinterpret_cast<const char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
  }
  auto img = akseq::codec::gc::openGcDiscImage(rvzPath);
  if (img.ok()) {
    std::vector<std::uint8_t> out(0x100, 0);
    const bool readOk = img.value->read(0, out);
    check(!readOk, "gc::RvzDiscImage rejects huge packedSize without OOM");
  } else {
    check(true, "gc::openGcDiscImage rejected crafted RVZ cleanly");
  }
  std::error_code ec;
  fs::remove_all(dir, ec);
}

void testProjectTinyOomClaim() {
  // Craft a valid-CRC .8CT with a tiny SEQ0 chunk that claims 10,000,000 events.
  // Before the fix, readSequence called track.events.resize(10'000'000) before checking remaining bytes.
  auto makeChunk = [](std::vector<std::uint8_t>& out, const char id[4], const std::vector<std::uint8_t>& data) {
    out.insert(out.end(), id, id + 4);
    const std::size_t szPos = out.size();
    out.resize(szPos + 4);
    putLe32(out, szPos, static_cast<std::uint32_t>(data.size()));
    out.insert(out.end(), data.begin(), data.end());
    if (data.size() & 1u) out.push_back(0);
  };
  auto crcOf = [](const std::vector<std::uint8_t>& d) -> std::uint32_t {
    return static_cast<std::uint32_t>(
        ::crc32(::crc32(0L, Z_NULL, 0), reinterpret_cast<const Bytef*>(d.data()),
                static_cast<uInt>(d.size())));
  };

  // Minimal SEQ0 claiming 1 track with 10,000,000 events.
  std::vector<std::uint8_t> seq;
  seq.resize(4 + 4 + 2 + 2 + 2 + 8 + 8 + 4 + 4 + 1 + 4 + 4 + 4 + 4 + 8 + 1 + 1 + 4 /*empty str*/
                 + 4 /*0 slides*/ + 4 /*0 decays*/ + 1 + 1 + 1 + 1 /*hasHeadTempo*/ + 2 + 4 /*0 map*/
                 + 4 /*1 track*/ + 4 + 4 + 1 + 1 + 1 + 4 + 4 + 8 + 4 /*eventCount*/,
             0);
  // Set trackCount = 1 near end (offset = seq.size() - 31 - 4).
  const std::size_t trackCountOff = seq.size() - 31 - 4;
  putLe32(seq, trackCountOff, 1);
  putLe32(seq, seq.size() - 4, 10000000u);  // eventCount

  std::vector<std::uint8_t> bank(1, 0);
  std::vector<std::uint8_t> imod(1, 0);

  // MANF with 3 data chunks + MANF + END
  std::vector<std::uint8_t> manf;
  manf.resize(8 + 5 * 4 + 4, 0);
  putLe32(manf, 0, 3);  // version 3
  putLe32(manf, 8 + 5 * 4, 3);  // 3 chunk entries
  auto addManfEntry = [&](const char id[4], const std::vector<std::uint8_t>& d) {
    manf.insert(manf.end(), id, id + 4);
    const std::size_t p = manf.size();
    manf.resize(p + 12, 0);
    putLe32(manf, p + 4, static_cast<std::uint32_t>(d.size()));
    putLe32(manf, p + 8, crcOf(d));
  };
  addManfEntry("SEQ0", seq);
  addManfEntry("BANK", bank);
  addManfEntry("IMOD", imod);

  std::vector<std::uint8_t> body = {'8', 'C', 'T', ' '};
  makeChunk(body, "MANF", manf);
  makeChunk(body, "SEQ0", seq);
  makeChunk(body, "BANK", bank);
  makeChunk(body, "IMOD", imod);
  makeChunk(body, "END ", {});

  std::vector<std::uint8_t> file = {'R', 'I', 'F', 'F', 0, 0, 0, 0};
  putLe32(file, 4, static_cast<std::uint32_t>(body.size()));
  file.insert(file.end(), body.begin(), body.end());

  std::string err;
  auto proj = akseq::project::decodeProject(file, &err);
  check(!proj.has_value(), "project::decodeProject rejects implausible eventCount without OOM", err);
}

void testSf2OverlappingAmplification() {
  // Craft a minimal SF2 with 1 MiB of smpl data and 300 shdr records all spanning that 1 MiB (> 512 MiB total).
  const std::uint32_t smplBytes = 1024u * 1024u;
  const std::uint32_t smplFrames = smplBytes / 2u;
  const std::uint32_t sampleCount = 600u;  // 600 * 1 MiB = 600 MiB > 512 MiB cap

  auto makeSubChunk = [](std::vector<std::uint8_t>& out, const char tag[4], const std::vector<std::uint8_t>& d) {
    out.insert(out.end(), tag, tag + 4);
    const std::size_t p = out.size();
    out.resize(p + 4);
    putLe32(out, p, static_cast<std::uint32_t>(d.size()));
    out.insert(out.end(), d.begin(), d.end());
    if (d.size() & 1u) out.push_back(0);
  };
  auto makeList = [](std::vector<std::uint8_t>& out, const char type[4], const std::vector<std::uint8_t>& body) {
    out.insert(out.end(), {'L', 'I', 'S', 'T'});
    const std::size_t p = out.size();
    out.resize(p + 4);
    putLe32(out, p, static_cast<std::uint32_t>(4 + body.size()));
    out.insert(out.end(), type, type + 4);
    out.insert(out.end(), body.begin(), body.end());
  };

  std::vector<std::uint8_t> sdta;
  makeSubChunk(sdta, "smpl", std::vector<std::uint8_t>(smplBytes, 0));

  std::vector<std::uint8_t> shdr((sampleCount + 1) * 46, 0);
  for (std::uint32_t i = 0; i < sampleCount; ++i) {
    const std::size_t rec = static_cast<std::size_t>(i) * 46;
    shdr[rec] = 'S';
    putLe32(shdr, rec + 20, 0);
    putLe32(shdr, rec + 24, smplFrames);
    putLe32(shdr, rec + 36, 44100);
    putLe16(shdr, rec + 44, 1);  // mono
  }
  std::memcpy(shdr.data() + sampleCount * 46, "EOS", 3);

  std::vector<std::uint8_t> pdta;
  makeSubChunk(pdta, "phdr", std::vector<std::uint8_t>(38, 0));
  makeSubChunk(pdta, "pbag", std::vector<std::uint8_t>(4, 0));
  makeSubChunk(pdta, "pgen", std::vector<std::uint8_t>(4, 0));
  makeSubChunk(pdta, "inst", std::vector<std::uint8_t>(22, 0));
  makeSubChunk(pdta, "ibag", std::vector<std::uint8_t>(4, 0));
  makeSubChunk(pdta, "igen", std::vector<std::uint8_t>(4, 0));
  makeSubChunk(pdta, "shdr", shdr);

  std::vector<std::uint8_t> body = {'s', 'f', 'b', 'k'};
  makeList(body, "sdta", sdta);
  makeList(body, "pdta", pdta);

  std::vector<std::uint8_t> file = {'R', 'I', 'F', 'F', 0, 0, 0, 0};
  putLe32(file, 4, static_cast<std::uint32_t>(body.size()));
  file.insert(file.end(), body.begin(), body.end());

  std::string err;
  auto res = akseq::sf2::parseSf2Bytes(file, &err);
  check(!res.has_value() && err.find("512 MiB") != std::string::npos,
        "sf2::parseSf2Bytes rejects overlapping shdr amplification past 512 MiB", err);
}

void testPsxMachineHleBounds() {
  akseq::emu::Machine m;
  // Fill RAM with non-NUL bytes and invoke BIOS A0:1B (strlen) and A0:2A (memcpy 0xFFFFFFFF).
  // Before the fix, strlen looped forever and memcpy spun for 4 billion iterations.
  std::vector<std::uint8_t> ones(akseq::emu::Machine::kRamSize, 0x41);
  m.loadImage(ones, 0x80000000u);
  // Test program at 0x80010000:
  //   0x00: addiu $a0, $zero, 0x0000   ; src = 0x80000000 (wait: use lui/ori via regs)
  // Simpler: execute:
  //   lui   $a0, 0x8000     (0x3C048000)
  //   addiu $t1, $zero, 0x1B (0x2409001B)  ; strlen
  //   jal   0xA0            (0x0C000028)
  //   nop                   (0x00000000)
  //   lui   $a0, 0x8000     (0x3C048000)
  //   lui   $a1, 0x8000     (0x3C058000)
  //   addiu $a2, $zero, -1  (0x2406FFFF)   ; 0xFFFFFFFF
  //   addiu $t1, $zero, 0x2A (0x2409002A)  ; memcpy
  //   jal   0xA0            (0x0C000028)
  //   nop                   (0x00000000)
  //   beq   $zero, $zero, -1 (0x1000FFFF)
  //   nop                   (0x00000000)
  // On PS1 the BIOS vector is at physical 0x000000A0, so call via `addiu $t0,$zero,0xA0; jalr $ra,$t0`.
  const std::uint32_t code[] = {
      0x3C048000u,  // lui   $a0, 0x8000
      0x2409001Bu,  // addiu $t1, $zero, 0x1B (strlen)
      0x240800A0u,  // addiu $t0, $zero, 0xA0
      0x0100F809u,  // jalr  $ra, $t0
      0x00000000u,  // nop
      0x3C048000u,  // lui   $a0, 0x8000
      0x3C058000u,  // lui   $a1, 0x8000
      0x2406FFFFu,  // addiu $a2, $zero, -1 (0xFFFFFFFF)
      0x2409002Au,  // addiu $t1, $zero, 0x2A (memcpy)
      0x240800A0u,  // addiu $t0, $zero, 0xA0
      0x0100F809u,  // jalr  $ra, $t0
      0x00000000u,  // nop
      0x1000FFFFu,  // beq   $zero, $zero, -1
      0x00000000u,  // nop
  };
  std::vector<std::uint8_t> codeBytes(sizeof(code));
  for (std::size_t i = 0; i < sizeof(code) / sizeof(code[0]); ++i) {
    putLe32(codeBytes, i * 4, code[i]);
  }
  m.loadImage(codeBytes, 0x80010000u);
  m.setEntry(0x80010000u, 0x801FFFF0u);
  m.run(100);
  check(m.hleCalls().size() >= 2, "emu::Machine HLE strlen/memcpy complete within bounded step budget");
}

}  // namespace

int main() {
  testBrsarShortSymb();
  testCuePathTraversal();
  testUsfDriveRelativeLib();
  testRarcCyclicDirectory();
  testRvzHugePackedSize();
  testProjectTinyOomClaim();
  testSf2OverlappingAmplification();
  testPsxMachineHleBounds();

  std::printf("\n");
  if (g_failures == 0) {
    std::printf("security_audit_tests: PASS (%d checks)\n", g_checks);
    return 0;
  }
  std::printf("security_audit_tests: FAIL (%d of %d checks failed)\n", g_failures, g_checks);
  return 1;
}
