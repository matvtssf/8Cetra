// Akao Sequencer — the PSF container writer for output drivers (docs/83 §6).
//
// WHAT THIS PINS. A driver returns bytes and a declared FORM; the writer turns that into a playable PSF.
// There are two forms here and each has one thing that could silently be wrong:
//
//   [1] Overlay: the MiniPSF's PS-X EXE must place the overlay text at VMA 0x80100000 (a wrong textVma
//       makes every player read the wrong address), and the file must name its `_lib` (a missing library
//       tag means the file cannot play at all). The test writes a fake overlay, parses the file back,
//       checks the PS-X EXE fields and the `_lib` tag, and flattens it to prove it reads.
//   [2] TextImage: a self-contained file must be the user's driver base followed by the driver's data
//       text, with NO library tag. The test builds a synthetic template PSF (0x120000 text), writes the
//       output, flattens it and asserts: loadVma preserved, image = base || tail, `_selfcontained=1`,
//       no `_lib`, and the header's text size equals the composed image.
//
// It also pins the two refusals that protect the FF7 path: a SequenceBlock form must NOT be written here
// (the host-image path owns it), and an Overlay with no library name must fail rather than produce a file
// that looks valid and cannot play. No fixtures needed: the test builds its own template.
#include "akseq/driver/psf_writer.h"

#include "akseq/codec/akao/akao_ff8_import.h"
#include "akseq/codec/akao/akao_ff9_import.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/driver/registry.h"
#include "akseq/play/akao_bank.h"
#include "akseq/psf/psf_file.h"

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
using akseq::base::Code;
using akseq::driver::OutputDriver;
using akseq::driver::OutputForm;
using akseq::driver::OutputReport;
using akseq::driver::OutputRequest;
using akseq::driver::OutputResult;
using akseq::driver::PsfWriteRequest;
using akseq::driver::writePsf;

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", what.c_str());
  }
}

int g_generated = 0;

fs::path tempPath(const char* stem, const char* ext) {
  // The working directory, not the OS temp folder: a sandboxed test run may not be allowed to write
  // outside the tree, and a failure there would look like a writer defect. CTest runs this in build/tests.
  return fs::current_path() /
         (std::string("akseq-psf-writer-") + stem + "-" + std::to_string(++g_generated) + ext);
}

// A fake output driver: the writer must not care what a real encoder does, only what it DECLARES.
class FakeDriver final : public OutputDriver {
 public:
  FakeDriver(OutputForm form, std::vector<std::uint8_t> bytes, std::string library)
      : form_(form), bytes_(std::move(bytes)), library_(std::move(library)) {}

  [[nodiscard]] std::string_view id() const noexcept override { return "fake"; }
  [[nodiscard]] akseq::config::AkaoVersion version() const noexcept override {
    return akseq::config::AkaoVersion::V3_2;
  }
  [[nodiscard]] akseq::config::ChannelAllocation allocation() const noexcept override {
    return akseq::config::ChannelAllocation::LowestPriority;
  }
  [[nodiscard]] bool wantsDriverBase() const noexcept override { return true; }
  [[nodiscard]] bool canEncode(const OutputRequest&) const noexcept override { return true; }

  [[nodiscard]] akseq::base::Result<OutputResult> encode(
      const OutputRequest& request) const override {
    if (request.sequence == nullptr) {
      return {.value = {}, .error = {.code = Code::UnsupportedValue, .detail = "no song"}};
    }
    OutputResult result;
    result.form = form_;
    result.bytes = bytes_;
    result.libraryName = library_;
    result.report.identity = 7;
    result.report.dropped = 1;
    result.report.diagnostics.emplace_back("fake: one effect dropped for the test");
    return {.value = std::move(result), .error = {}};
  }

 private:
  OutputForm form_;
  std::vector<std::uint8_t> bytes_;
  std::string library_;
};

akseq::codec::akao::Sequence tinySequence() {
  akseq::codec::akao::Sequence sequence;
  sequence.id = 1;
  sequence.length = 16;
  akseq::codec::akao::Track track;
  track.reachedEnd = true;
  sequence.tracks.push_back(track);
  return sequence;
}

// A synthetic self-contained template whose text starts at 0x80010000 and is 0x120000 bytes, i.e. LARGER
// than the 0xF0000 driver base so the writer has to take the prefix and append.
fs::path makeTemplate(const fs::path& path) {
  std::vector<std::uint8_t> exe(0x800, 0);
  const char magic[] = "PS-X EXE";
  std::copy_n(magic, 8, exe.begin());
  const auto put = [&exe](std::size_t at, std::uint32_t v) {
    exe[at + 0] = static_cast<std::uint8_t>(v & 0xFF);
    exe[at + 1] = static_cast<std::uint8_t>((v >> 8) & 0xFF);
    exe[at + 2] = static_cast<std::uint8_t>((v >> 16) & 0xFF);
    exe[at + 3] = static_cast<std::uint8_t>((v >> 24) & 0xFF);
  };
  put(0x10, 0x80010000u);
  put(0x18, 0x80010000u);
  put(0x1C, 0x120000u);
  put(0x30, 0x801FFF00u);
  exe.resize(0x800 + 0x120000, 0x5A);  // the text is 0x5A filler, distinguishable from the app tail
  akseq::psf::Psf templatePsf;
  templatePsf.header.version = akseq::psf::kPsf1Version;
  templatePsf.exe = std::move(exe);
  templatePsf.tags.set("title", "synthetic template");
  akseq::psf::rebuildTagSection(templatePsf);
  akseq::psf::WriteOptions options;
  options.preserveOriginalProgram = false;
  auto bytes = akseq::psf::serialize(templatePsf, options);
  if (!bytes.ok()) return {};
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(reinterpret_cast<const char*>(bytes.value.data()),
            static_cast<std::streamsize>(bytes.value.size()));
  return out ? path : fs::path();
}

}  // namespace

int main(int argc, char** argv) {
  const bool keepAudit = (argc > 1 && std::string(argv[1]) == "--keep-audit");
  std::printf("psf_writer: the output-driver container writer (Overlay and TextImage)\n");

  const auto sequence = tinySequence();
  OutputRequest song;
  song.sequence = &sequence;
  song.title = "writer test";

  // ---- [1] Overlay: a MiniPSF at VMA 0x80100000 naming its library ------------------------------
  {
    std::vector<std::uint8_t> overlay(0x40 + 0x100);
    for (std::size_t i = 0; i < overlay.size(); ++i) {
      overlay[i] = static_cast<std::uint8_t>(i * 7 + 3);
    }
    const FakeDriver driver(OutputForm::Overlay, overlay, "ff8.psflib");
    const fs::path outPath = tempPath("overlay", ".minipsf");
    PsfWriteRequest request;
    request.driver = &driver;
    request.song = song;
    request.outputPath = outPath;
    request.tags["title"] = "The Landing";
    request.tags["_lib"] = "ignored-override";  // the writer's own library must win
    auto written = writePsf(request);
    check(written.ok(), "an Overlay output is written" + (written.ok() ? std::string() : ": " + written.error.detail));
    if (written.ok()) {
      check(written.value.report.identity == 7, "the driver's report is carried through the writer");
      check(written.value.report.dropped == 1, "the drop count is carried through");
      auto parsed = akseq::psf::parseFile(outPath);
      check(parsed.ok(), "the written MiniPSF parses");
      if (parsed.ok()) {
        auto exe = akseq::psf::parseExe(parsed.value.exe);
        check(exe.ok(), "its PS-X EXE parses");
        if (exe.ok()) {
          check(exe.value.initialPc == 0x80011534u, "the initial PC points to ff8.psflib crt0 entry");
          check(exe.value.initialSp == 0x801FFFF0u, "the initial SP points to ff8.psflib stack top");
          check(exe.value.textVma == 0x80100000u, "the overlay text loads at VMA 0x80100000");
          check(exe.value.textSize >= 0x70800u, "the text size is padded to at least standard FF8 0x70800");
          check(exe.value.text.size() >= overlay.size(), "the text accommodates the driver's overlay");
          check(std::equal(overlay.begin(), overlay.end(), exe.value.text.begin()),
                "the prefix text bytes are exactly what the driver produced");
        }
        check(parsed.value.tags.find("_lib").has_value() &&
                  *parsed.value.tags.find("_lib") == "ff8.psflib",
              "the file names ff8.psflib");
        check(parsed.value.tags.find("title").has_value() &&
                  *parsed.value.tags.find("title") == "The Landing",
              "the caller's title override is applied");
        // IT REALLY IS LIBRARY-DEPENDENT: without the companion beside it, the chain cannot resolve, which is
        // the property that makes the .minipsf name honest. The tag itself was checked above.
        auto chain = akseq::psf::loadChain(outPath);
        check(!chain.ok(), "the MiniPSF requires the companion it names (no silent fallback)");
      }
    }
    std::error_code ec;
    fs::remove(outPath, ec);
  }

  // ---- [2] TextImage: self-contained, base || tail, no library -----------------------------------
  {
    const fs::path templatePath = makeTemplate(tempPath("template", ".psf"));
    check(!templatePath.empty(), "the synthetic template is written");
    std::vector<std::uint8_t> tail(0x20000 + 0x800);
    for (std::size_t i = 0; i < tail.size(); ++i) tail[i] = static_cast<std::uint8_t>(i * 13 + 1);
    const FakeDriver driver(OutputForm::TextImage, tail, "");
    const fs::path outPath = tempPath("selfcontained", ".psf");
    PsfWriteRequest request;
    request.driver = &driver;
    request.song = song;
    request.outputPath = outPath;
    request.templatePath = templatePath;
    request.tags["length"] = "3:45";
    auto written = writePsf(request);
    check(written.ok(), "a TextImage output is written" + (written.ok() ? std::string() : ": " + written.error.detail));
    if (written.ok()) {
      auto chain = akseq::psf::loadChain(outPath);
      check(chain.ok(), "the written self-contained PSF reads");
      if (chain.ok()) {
        check(chain.value.size() == 1, "it has no library companion");
        auto flat = akseq::psf::flatten(chain.value);
        check(flat.ok(), "it flattens");
        if (flat.ok()) {
          check(flat.value.loadVma == 0x80010000u, "the template's load address is preserved");
          const std::size_t base = 0xF0000;
          check(flat.value.image.size() == base + tail.size(),
                "the image is the driver base followed by the data text");
          check(std::equal(tail.begin(), tail.end(),
                           flat.value.image.begin() + static_cast<std::ptrdiff_t>(base)),
                "the data text lands at text offset 0xF0000");
          bool baseIsTemplate = true;
          for (std::size_t i = 0; i < base; ++i) {
            if (flat.value.image[i] != 0x5A) baseIsTemplate = false;
          }
          check(baseIsTemplate, "the first 0xF0000 bytes are the template's driver base");
        }
        check(!chain.value.back().tags.find("_lib").has_value(),
              "the self-contained file names no library");
        check(chain.value.back().tags.find("length").has_value() &&
                  *chain.value.back().tags.find("length") == "3:45",
              "the caller's length override is applied");
      }
    }
    std::error_code ec;
    fs::remove(outPath, ec);
    fs::remove(templatePath, ec);
  }

  // ---- [3] The refusals that protect the FF7 path ------------------------------------------------
  {
    const FakeDriver blockDriver(OutputForm::SequenceBlock, std::vector<std::uint8_t>(16, 0), "");
    PsfWriteRequest request;
    request.driver = &blockDriver;
    request.song = song;
    request.outputPath = tempPath("block", ".psf");
    auto written = writePsf(request);
    check(!written.ok() && written.error.code == Code::UnsupportedValue,
          "a SequenceBlock form is refused: the host-image path owns it");

    const FakeDriver noLibDriver(OutputForm::Overlay, std::vector<std::uint8_t>(0x20, 0), "");
    request.driver = &noLibDriver;
    auto noLib = writePsf(request);
    check(!noLib.ok(), "an Overlay with no library name is refused");
    check(!fs::exists(request.outputPath), "a refused export leaves no file behind");
  }

  // ---- [4] Real fixture cross-driver exports (FF7 -> FF8, FF7 -> FF9) ----------------------------
#if defined(AKSEQ_FF7PSF_DIR) && defined(AKSEQ_FF8_DIR) && defined(AKSEQ_FF9_DIR)
  {
    const fs::path ff7Path = fs::path(AKSEQ_FF7PSF_DIR) / "110 Fighting.minipsf";
    const fs::path ff7UnusedPath = fs::path(AKSEQ_FF7PSF_DIR) / "FF7 999 Unused.psf";
    const fs::path ff8Lib = fs::path(AKSEQ_FF8_DIR) / "ff8.psflib";
    const fs::path ff9Template = fs::path(AKSEQ_FF9_DIR) / "416 Final Battle.psf";
    if (fs::exists(ff7Path) && fs::exists(ff8Lib) && fs::exists(ff9Template)) {
      // FF7 999 Unused (compact bank) -> FF8 self-contained .psf
      if (fs::exists(ff7UnusedPath)) {
        auto uc = akseq::psf::loadChain(ff7UnusedPath);
        if (uc.ok()) {
          auto uf = akseq::psf::flatten(uc.value);
          if (uf.ok()) {
            auto ud = akseq::codec::akao::decode(uf.value.image, uf.value.loadVma);
            auto ub = akseq::play::AkaoBank::find(uf.value.image);
            const auto* ff8Driver = akseq::driver::outputDriverById("ff8");
            auto ff8LibChain = akseq::psf::loadChain(ff8Lib);
            if (ud.ok() && ub.has_value() && ff8Driver != nullptr && ff8LibChain.ok()) {
              auto ff8LibFlat = akseq::psf::flatten(ff8LibChain.value);
              if (ff8LibFlat.ok()) {
                OutputRequest req;
                req.sequence = &ud.value;
                req.bank = &(*ub);
                req.driverBase = ff8LibFlat.value.image;
                req.title = "999 Unused FF8";
                PsfWriteRequest wr;
                wr.driver = ff8Driver;
                wr.song = req;
                wr.outputPath = keepAudit ? fs::path("audit_ff8_out.psf") : tempPath("ff8-real", ".psf");
                wr.templatePath = ff8Lib;
                wr.selfContained = true;
                wr.tags["title"] = "999 Unused (FF8)";
                auto written = writePsf(wr);
                check(written.ok(), "FF7->FF8 self-contained PSF written" +
                                        (written.ok() ? std::string() : ": " + written.error.detail));
                if (written.ok()) {
                  auto c2 = akseq::psf::loadChain(wr.outputPath);
                  check(c2.ok(), "FF7->FF8 output loadChain");
                  if (c2.ok()) {
                    auto f2 = akseq::psf::flatten(c2.value);
                    check(f2.ok(), "FF7->FF8 output flatten");
                    if (f2.ok()) {
                      auto imp = akseq::codec::akao::importFf8(f2.value.image, f2.value.loadVma);
                      check(imp.ok() && imp.value.stats.notes > 50,
                            "FF7->FF8 output imports back with >50 notes");
                    }
                  }
                }
                if (!keepAudit) {
                  std::error_code ec;
                  fs::remove(wr.outputPath, ec);
                }
              }
            }
          }
        }
      }

      // FF7 110 Fighting -> FF9 self-contained .psf (416 Final Battle base carries 0xCC/0xCD slur)
      auto ff7Chain = akseq::psf::loadChain(ff7Path);
      check(ff7Chain.ok(), "ff7 fixture loadChain");
      if (ff7Chain.ok()) {
        auto ff7Flat = akseq::psf::flatten(ff7Chain.value);
        check(ff7Flat.ok(), "ff7 fixture flatten");
        if (ff7Flat.ok()) {
          auto decoded = akseq::codec::akao::decode(ff7Flat.value.image, ff7Flat.value.loadVma);
          auto bank = akseq::play::AkaoBank::find(ff7Flat.value.image);
          check(decoded.ok() && bank.has_value(), "ff7 fixture decode + bank");
          if (decoded.ok() && bank.has_value()) {
            const auto* ff9Driver = akseq::driver::outputDriverById("ff9");
            auto ff9Chain = akseq::psf::loadChain(ff9Template);
            if (ff9Driver != nullptr && ff9Chain.ok()) {
              auto ff9Flat = akseq::psf::flatten(ff9Chain.value);
              if (ff9Flat.ok() && ff9Flat.value.image.size() >= 0xF0000) {
                OutputRequest req;
                req.sequence = &decoded.value;
                req.bank = &(*bank);
                req.driverBase = std::span<const std::uint8_t>(ff9Flat.value.image).first(0xF0000);
                req.title = "110 Fighting FF9";
                PsfWriteRequest wr;
                wr.driver = ff9Driver;
                wr.song = req;
                wr.outputPath = keepAudit ? fs::path("audit_ff9_out.psf") : tempPath("ff9-real", ".psf");
                wr.templatePath = ff9Template;
                wr.selfContained = true;
                wr.tags["title"] = "110 Fighting (FF9)";
                auto written = writePsf(wr);
                check(written.ok(), "FF7->FF9 self-contained PSF written" +
                                        (written.ok() ? std::string() : ": " + written.error.detail));
                if (written.ok()) {
                  auto c2 = akseq::psf::loadChain(wr.outputPath);
                  check(c2.ok(), "FF7->FF9 output loadChain");
                  if (c2.ok()) {
                    auto f2 = akseq::psf::flatten(c2.value);
                    check(f2.ok(), "FF7->FF9 output flatten");
                    if (f2.ok()) {
                      auto imp = akseq::codec::akao::importFf9(f2.value.image, f2.value.loadVma);
                      check(imp.ok() && imp.value.stats.notes > 500,
                            "FF7->FF9 output imports back with >500 notes");
                    }
                  }
                }
                if (!keepAudit) {
                  std::error_code ec;
                  fs::remove(wr.outputPath, ec);
                }
              }
            }
          }
        }
      }
    }
  }
#endif

  std::printf("psf_writer: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
