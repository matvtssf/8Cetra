// psfinfo — inspect PSF1 files and verify the M1 acceptance gate (G1).
//
//   psfinfo <file>            dump header, PS-X EXE fields, tags, `_lib` chain, flattened layout
//   psfinfo --verify <dir>    run gate G1 over every .minipsf/.psflib in a directory
//
// Gate G1 (docs/04-verification-and-testing.md 4.2):
//   * an unmodified file re-emits byte-for-byte
//   * a re-compressed file re-parses to the same program image and the same tags
//   * the `_lib` chain resolves, and the flattened image takes PC/SP from the deepest library
//     with every overlay landing inside the library's address range
//
// Exit codes: 0 pass, 1 gate failure, 2 usage/IO error, 3 fixtures absent (skipped, never "pass").

#include "akseq/psf/psf_file.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace akseq::psf;

namespace {

int g_pass = 0;
int g_fail = 0;

void pass(const std::string& what) {
  ++g_pass;
  std::printf("  [ ok ] %s\n", what.c_str());
}

void fail(const std::string& what, const std::string& why) {
  ++g_fail;
  std::printf("  [FAIL] %s -- %s\n", what.c_str(), why.c_str());
}

bool readAll(const fs::path& path, std::vector<std::uint8_t>& out) {
  std::ifstream in(path, std::ios::binary | std::ios::ate);
  if (!in) return false;
  const std::streamoff size = in.tellg();
  if (size < 0) return false;
  in.seekg(0);
  out.resize(static_cast<std::size_t>(size));
  if (size > 0) {
    in.read(reinterpret_cast<char*>(out.data()), size);
    if (in.gcount() != size) return false;
  }
  return true;
}

std::string lowered(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return s;
}

std::string hex32(std::uint32_t v) {
  char buf[16];
  std::snprintf(buf, sizeof(buf), "0x%08X", v);
  return buf;
}

void printTags(const Tags& tags) {
  std::printf("  tags        : %zu%s\n", tags.items.size(),
              tags.declaresUtf8 ? "  (utf8=1 declared)" : "  (no utf8 tag; raw bytes preserved)");
  for (const auto& [name, value] : tags.items) {
    std::printf("      %-12s = %s\n", name.c_str(), value.c_str());
  }
}

void printExe(const PsxExe& exe) {
  std::printf("      initial PC  : %s\n", hex32(exe.initialPc).c_str());
  std::printf("      text VMA    : %s\n", hex32(exe.textVma).c_str());
  std::printf("      text size   : %s%s\n", hex32(exe.textSize).c_str(),
              (exe.textSize % 2048 == 0) ? "  (multiple of 2048)" : "  (NOT a multiple of 2048)");
  std::printf("      initial SP  : %s\n", hex32(exe.initialSp).c_str());
  std::printf("      region      : %s\n", exe.region.empty() ? "(none)" : exe.region.c_str());
}

int info(const fs::path& path) {
  std::vector<std::uint8_t> bytes;
  if (!readAll(path, bytes)) {
    std::printf("error: cannot read %s\n", path.string().c_str());
    return 2;
  }

  auto parsed = parse(bytes);
  if (!parsed.ok()) {
    std::printf("error: %s: %s\n", codeName(parsed.error.code), parsed.error.detail.c_str());
    return 1;
  }
  const Psf& psf = parsed.value;

  std::printf("file        : %s\n", path.filename().string().c_str());
  std::printf("size        : %zu bytes\n", bytes.size());
  std::printf("version     : 0x%02X%s\n", psf.header.version, psf.header.version == 1 ? " (PSF1)" : "");
  std::printf("reserved    : %u bytes\n", psf.header.reservedSize);
  std::printf("program     : %u compressed bytes\n", psf.header.programSize);
  std::printf("crc32       : %s (verified over the compressed program)\n", hex32(psf.header.crc32).c_str());
  std::printf("program out : %zu bytes decompressed\n", psf.exe.size());
  std::printf("tag section : %s\n", psf.hasTagSection ? "present" : "absent");

  auto exe = parseExe(psf.exe);
  if (exe.ok()) {
    std::printf("PS-X EXE    :\n");
    printExe(exe.value);
  } else {
    std::printf("PS-X EXE    : %s -- %s\n", codeName(exe.error.code), exe.error.detail.c_str());
  }

  printTags(psf.tags);

  auto chain = loadChain(path);
  if (!chain.ok()) {
    std::printf("`_lib` chain: %s -- %s\n", codeName(chain.error.code), chain.error.detail.c_str());
    return 1;
  }

  std::printf("`_lib` chain: %zu member(s), deepest first\n", chain.value.size());
  for (std::size_t i = 0; i < chain.value.size(); ++i) {
    auto memberExe = parseExe(chain.value[i].exe);
    std::printf("    [%zu] %s  program=%zu", i, i == 0 ? "(base)" : "(overlay)",
                chain.value[i].exe.size());
    if (memberExe.ok()) {
      std::printf("  vma=%s size=%s", hex32(memberExe.value.textVma).c_str(),
                  hex32(memberExe.value.textSize).c_str());
    }
    std::printf("\n");
  }

  auto program = flatten(chain.value);
  if (!program.ok()) {
    std::printf("flattened   : %s -- %s\n", codeName(program.error.code), program.error.detail.c_str());
    return 1;
  }
  std::printf("flattened   : %zu bytes, %s .. %s\n", program.value.image.size(),
              hex32(program.value.loadVma).c_str(), hex32(program.value.endVma).c_str());
  std::printf("              initial PC %s, initial SP %s (from the deepest library)\n",
              hex32(program.value.initialPc).c_str(), hex32(program.value.initialSp).c_str());
  return 0;
}

int verify(const fs::path& dir) {
  if (!fs::is_directory(dir)) {
    std::printf("SKIP: fixture directory does not exist: %s\n", dir.string().c_str());
    std::printf("      Fixtures are user-supplied and never committed (dossier D9).\n");
    std::printf("      Point the build at them with -DAKSEQ_FIXTURE_DIR=<dir>.\n");
    std::printf("      A skipped gate is not a passing gate.\n");
    return 3;
  }

  std::vector<fs::path> files;
  for (const auto& entry : fs::directory_iterator(dir)) {
    if (!entry.is_regular_file()) continue;
    const std::string ext = lowered(entry.path().extension().string());
    if (ext == ".minipsf" || ext == ".psflib") files.push_back(entry.path());
  }
  std::sort(files.begin(), files.end());

  if (files.empty()) {
    std::printf("SKIP: no .minipsf or .psflib fixtures in %s\n", dir.string().c_str());
    std::printf("      Fixtures are user-supplied and never committed (dossier D9).\n");
    std::printf("      A skipped gate is not a passing gate.\n");
    return 3;
  }

  std::printf("gate G1 over %zu file(s) in %s\n\n", files.size(), dir.string().c_str());

  for (const auto& file : files) {
    const std::string name = file.filename().string();
    const std::string ext = lowered(file.extension().string());
    std::printf("%s\n", name.c_str());

    std::vector<std::uint8_t> bytes;
    if (!readAll(file, bytes)) {
      fail(name, "cannot read file");
      continue;
    }

    auto parsed = parse(bytes);
    if (!parsed.ok()) {
      fail(name, std::string(codeName(parsed.error.code)) + ": " + parsed.error.detail);
      continue;
    }
    const Psf& psf = parsed.value;

    // --- G1a: an unmodified file re-emits byte-for-byte -------------------
    auto reemitted = serialize(psf, WriteOptions{true, 6});
    if (!reemitted.ok()) {
      fail(name, std::string("re-emit failed: ") + reemitted.error.detail);
    } else if (reemitted.value == bytes) {
      pass(name + ": byte-exact re-emit (" + std::to_string(bytes.size()) + " bytes)");
    } else {
      fail(name, "re-emit is " + std::to_string(reemitted.value.size()) + " bytes vs " +
                     std::to_string(bytes.size()) + " -- not byte-identical");
    }

    // --- G1b: re-compression preserves the program and the tags ----------
    auto recompressed = serialize(psf, WriteOptions{false, 6});
    if (!recompressed.ok()) {
      fail(name, std::string("re-compress failed: ") + recompressed.error.detail);
    } else {
      auto reparsed = parse(recompressed.value);
      if (!reparsed.ok()) {
        fail(name, std::string("re-compressed file does not re-parse: ") + reparsed.error.detail);
      } else if (reparsed.value.exe != psf.exe) {
        fail(name, "program image differs after re-compression");
      } else if (reparsed.value.tags.items != psf.tags.items) {
        fail(name, "tags differ after re-compression");
      } else {
        pass(name + ": re-compress round-trip (" + std::to_string(psf.program.size()) + " -> " +
             std::to_string(recompressed.value.size() - 16 - psf.reserved.size() -
                            psf.tagSection.size()) +
             " bytes)");
      }
    }

    if (ext != ".minipsf") continue;

    // --- G1c: `_lib` chain resolves and flattens correctly ---------------
    auto chain = loadChain(file);
    if (!chain.ok()) {
      fail(name, std::string("chain: ") + codeName(chain.error.code) + ": " + chain.error.detail);
      continue;
    }
    if (chain.value.size() < 2) {
      fail(name, "chain has " + std::to_string(chain.value.size()) +
                     " member(s); a MiniPSF needs at least its library");
      continue;
    }

    auto libExe = parseExe(chain.value.front().exe);
    auto program = flatten(chain.value);
    if (!program.ok()) {
      fail(name, std::string("flatten: ") + program.error.detail);
      continue;
    }

    const std::uint64_t libStart = libExe.value.textVma;
    const std::uint64_t libEnd = static_cast<std::uint64_t>(libExe.value.textVma) + libExe.value.textSize;
    auto overlayExe = parseExe(chain.value.back().exe);

    if (program.value.initialPc != libExe.value.initialPc ||
        program.value.initialSp != libExe.value.initialSp) {
      fail(name, "flattened PC/SP did not come from the deepest library");
    } else if (!overlayExe.ok()) {
      fail(name, std::string("overlay EXE: ") + overlayExe.error.detail);
    } else if (overlayExe.value.textVma < libStart ||
               static_cast<std::uint64_t>(overlayExe.value.textVma) + overlayExe.value.textSize > libEnd) {
      fail(name, "overlay " + hex32(overlayExe.value.textVma) + "+" + hex32(overlayExe.value.textSize) +
                     " falls outside the library range " + hex32(static_cast<std::uint32_t>(libStart)) +
                     ".." + hex32(static_cast<std::uint32_t>(libEnd)));
    } else {
      pass(name + ": chain=" + std::to_string(chain.value.size()) + ", image=" +
           std::to_string(program.value.image.size()) + " bytes, PC=" +
           hex32(program.value.initialPc) + ", overlay inside library range");
    }
  }

  std::printf("\n----------------------------------------\n");
  std::printf("G1: %d passed, %d failed\n", g_pass, g_fail);
  if (g_fail == 0) std::printf("G1 GREEN\n");
  return g_fail == 0 ? 0 : 1;
}

void usage() {
  std::printf(
      "psfinfo -- inspect PSF1 files\n\n"
      "  psfinfo <file>           dump header, PS-X EXE fields, tags, `_lib` chain, flattened layout\n"
      "  psfinfo --verify <dir>   run acceptance gate G1 over every .minipsf/.psflib in <dir>\n"
      "  psfinfo --help           this text\n\n"
      "Exit codes: 0 pass, 1 gate failure, 2 usage/IO error, 3 fixtures absent (skipped)\n");
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    usage();
    return 2;
  }

  const std::string arg1 = argv[1];
  if (arg1 == "--help" || arg1 == "-h") {
    usage();
    return 0;
  }
  if (arg1 == "--verify") {
    if (argc < 3) {
      std::printf("error: --verify needs a directory\n");
      return 2;
    }
    return verify(fs::path(argv[2]));
  }
  return info(fs::path(arg1));
}
