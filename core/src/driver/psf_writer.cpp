// Akao Sequencer — the PSF container writer for output drivers (docs/83 §6).
#include "akseq/driver/psf_writer.h"
#include "akseq/base/path_text.h"  // pathText: UTF-8 text for a native path

#include "akseq/codec/akao/akao_ff8_import.h"
#include "akseq/play/streamed_sample_animation.h"
#include "akseq/psf/psf_file.h"

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace akseq::driver {
namespace {

using base::Code;
using base::Error;
using base::Result;

constexpr std::size_t kPsxExeHeaderSize = 0x800;  // NOT psf::kHeaderSize (that is the 16-byte container)
constexpr std::size_t kFf9DriverBaseBytes = 0xF0000;

base::Result<PsfWriteResult> fail(Code code, std::string detail) {
  return Result<PsfWriteResult>{PsfWriteResult{}, Error{code, std::move(detail), 0}};
}

void putLe32(std::vector<std::uint8_t>& bytes, std::size_t at, std::uint32_t value) {
  bytes[at + 0] = static_cast<std::uint8_t>(value & 0xFF);
  bytes[at + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
  bytes[at + 2] = static_cast<std::uint8_t>((value >> 16) & 0xFF);
  bytes[at + 3] = static_cast<std::uint8_t>((value >> 24) & 0xFF);
}

// A PS-X EXE image whose text is the overlay at VMA 0x80100000.
//
// In standard FF8 MiniPSF files (e.g. converted by CaitSith2 / Neill Corlett), the PS-X EXE header
// explicitly points initial PC to the PSY-Q entry point in ff8.psflib (0x80011534) and initial SP to
// 0x801FFFF0. The text VMA is 0x80100000 and the standard allocated overlay text size is 0x70800
// (total decompressed EXE size: 0x800 header + 0x70800 = 462,848 bytes).
//
// Setting PC=0x80011534 and SP=0x801FFFF0 is load-bearing: standalone PSF players (Highly Experimental,
// SexyPSF, Foobar foo_psf, PSF-SPU-Player) read PC/SP directly from the primary MiniPSF header rather
// than inheriting them from _lib. If PC pointed to the overlay data at 0x80100000, the CPU would jump
// directly into the AKAO descriptor bytes and crash before the driver ever executed.
std::vector<std::uint8_t> makeOverlayExe(std::span<const std::uint8_t> overlay) {
  constexpr std::uint32_t kFf8OverlayStandardTextSize = 0x70800u;
  const std::uint32_t textSize = std::max<std::uint32_t>(kFf8OverlayStandardTextSize,
                                                         static_cast<std::uint32_t>(overlay.size()));
  std::vector<std::uint8_t> exe(kPsxExeHeaderSize + static_cast<std::size_t>(textSize), 0);
  const char magic[] = "PS-X EXE";
  std::copy_n(magic, 8, exe.begin());
  putLe32(exe, 0x10, 0x80011534u);                    // initial PC (PSY-Q crt0 entry in ff8.psflib)
  putLe32(exe, 0x18, 0x80100000u);                    // text VMA: the FF8 overlay address
  putLe32(exe, 0x1C, textSize);                       // text size (standard FF8 0x70800)
  putLe32(exe, 0x30, 0x801FFFF0u);                    // initial SP
  const std::string region = "Sony Computer Entertainment Inc. for North America area";
  std::copy(region.begin(), region.end(), exe.begin() + 0x4C);
  std::copy(overlay.begin(), overlay.end(), exe.begin() + static_cast<std::ptrdiff_t>(kPsxExeHeaderSize));
  return exe;
}

// Apply the caller's tag overrides on top of whatever container the form produced. `set` replaces an
// existing key and appends a missing one.
void applyTags(psf::Psf& psf, const std::map<std::string, std::string>& tags) {
  if (tags.empty()) return;
  // _lib IS NOT A COSMETIC TAG: it names the companion that supplies the driver, and the DRIVER owns that
  // fact (OutputResult::libraryName). A caller-supplied _lib is ignored rather than allowed to point the
  // file at the wrong library -- the export dialog's tags are title/artist/comment/length/fade only.
  std::optional<std::string> library;
  if (auto existing = psf.tags.find("_lib")) library = *existing;
  for (const auto& [name, value] : tags) {
    if (name == "_lib") continue;
    psf.tags.set(name, value);
  }
  if (library) psf.tags.set("_lib", *library);
  psf::rebuildTagSection(psf);
}

Result<std::vector<std::uint8_t>> serialise(psf::Psf& psf) {
  psf::WriteOptions options;
  // The program changed, so it must be recompressed and the CRC recomputed.
  options.preserveOriginalProgram = false;
  return psf::serialize(psf, options);
}

}  // namespace

base::Result<PsfWriteResult> writePsf(const PsfWriteRequest& request) {
  if (request.driver == nullptr) return fail(Code::UnsupportedValue, "writePsf: no output driver");
  if (request.outputPath.empty()) return fail(Code::Io, "writePsf: no output path");
  if (request.song.sequence == nullptr) return fail(Code::UnsupportedValue, "writePsf: no song");

  // =============================================================================================
  // THE ff9 TARGET'S USABLE SAMPLE PROFILE (plan 122 §122.2.8; P4's bank trim)
  // =============================================================================================
  //
  // The plan's downsize row says an FFX -> ff9 export "trims the bank to the target's 448 KB profile
  // where necessary, and emits a loss ledger". Measured before this existed: 24 of the 92 FFX songs
  // carry a WD bank over 448 KiB (max 980 KiB), and the V3_2 collection writer carries every byte it is
  // handed, so those exports needed more sample RAM than the target has -- and 10 of them could not even
  // be re-read because the PSF1 program outgrew this project's decompressor bound. This is that trim,
  // applied only to the ff9 target (ffx/PSF2 has 2 MB and every other target is untouched): a local copy
  // of the bank is fitted to the profile, the SONG model is read (never rewritten) so the fitted bank can
  // re-point the programs whose articulation was dropped, and the fit's ledger lines travel to the
  // export report.
  //
  // The target-aware streamed sample is part of the same budget: the ff9 driver adds the real looping
  // backup-noise sample INSIDE `encode()` (docs/94 6D4), after this fit, so its bytes are reserved out of
  // the 448 KiB before the bank is fitted.
  OutputRequest effective = request.song;
  play::AkaoBank fittedBank;
  std::vector<std::string> fitLines;
  // THE NOISE KEY ZONES, BEFORE THE BANK FIT (docs/172 section 6): a bank whose streamed-noise row
  // carries the plan's three pitch zones names them with `0xA1` ProgramChanges -- the FF7-family
  // record table IS the multi-zone mechanism -- and the ff9 fit's usage walk below must see those
  // programs as used, or a trim could drop a zone row the baked sequence names. The pass is
  // idempotent (a second run emits nothing), so the FF7 driver's own hook does not double-write when
  // both fire. The report lines travel with the fit's ledger.
  codec::akao::Sequence zonedSequence;
  if (effective.bank != nullptr && !effective.bank->noiseKeySplits.empty()) {
    zonedSequence = play::bakeNoiseKeyZonesIntoSequence(*effective.sequence, *effective.bank, &fitLines);
    effective.sequence = &zonedSequence;
  }
  const std::string_view drvId = request.driver->id();
  if ((drvId == "ff9" || drvId == "ff8") && effective.bank != nullptr) {
    const play::AkaoBank& sourceBank = *effective.bank;
    constexpr std::size_t kFf8UsableSampleBudgetBytes = 320u * 1024u;
    constexpr std::size_t kFf8MaxSongArticulations = 64u;
    constexpr std::size_t kFf9MaxSongArticulations = 256u;
    std::size_t budget =
        drvId == "ff8" ? kFf8UsableSampleBudgetBytes : play::kFf9UsableSampleBudgetBytes;
    const std::size_t maxArts =
        drvId == "ff8" ? kFf8MaxSongArticulations : kFf9MaxSongArticulations;
    if (!sourceBank.streamedSamples.empty()) {
      const play::StreamedSampleExportPlan plan = play::buildStreamedSampleExportPlan(
          sourceBank, play::StreamedSampleExportTarget::PlayStation1);
      budget = plan.cost.addedSampleBytes >= budget ? 0 : budget - plan.cost.addedSampleBytes;
      if (plan.cost.addedSampleBytes > 0) {
        fitLines.push_back("bank fit: reserved " + std::to_string(plan.cost.addedSampleBytes) +
                           " B of the " +
                           std::to_string(drvId == "ff8" ? kFf8UsableSampleBudgetBytes
                                                         : play::kFf9UsableSampleBudgetBytes) +
                           "-byte " + std::string(drvId) +
                           " profile for the target-aware streamed sample");
      }
    }
    if (sourceBank.samples.size() > budget || sourceBank.articulations.size() > maxArts) {
      play::BankFitReport fit;
      fittedBank = play::fitBankToSampleBudget(sourceBank, *effective.sequence, budget, &fit);
      effective.bank = &fittedBank;
      fitLines.insert(fitLines.begin(), fit.diagnostics.begin(), fit.diagnostics.end());
      if (!fit.fits() || fittedBank.articulations.size() > maxArts) {
        // A FIT THAT STILL DOES NOT FIT MUST FAIL THE EXPORT, not hand the user a file the target cannot
        // load -- the same precedent as the PS1->SNES transcode ("a transcode that cannot be done FAILS
        // the export with its reason"). The ledger lines and the size that blocks it travel with the
        // error, so the dialog can say which sample is the problem.
        PsfWriteResult refused;
        refused.report.diagnostics = fitLines;
        const std::string reason =
            std::string(drvId) + " bank fit: this song's samples cannot fit the target's " +
            std::to_string(budget) + "-byte / " + std::to_string(maxArts) +
            "-art usable profile: the fitted bank still needs " +
            std::to_string(fit.sampleBytesAfter) + " B and " +
            std::to_string(fittedBank.articulations.size()) +
            " articulation(s) (largest kept " + std::to_string(fit.largestKeptSampleBytes) +
            " B); the export was NOT written because it could not load on the target";
        refused.report.diagnostics.push_back(reason);
        return Result<PsfWriteResult>{std::move(refused),
                                      Error{Code::UnsupportedValue, reason}};
      }
    }
  }

  auto encoded = request.driver->encode(effective);
  if (!encoded.ok()) return Result<PsfWriteResult>{PsfWriteResult{}, encoded.error};
  OutputResult& output = encoded.value;
  // THE FIT LEDGER IS PART OF THE EXPORT REPORT, not a log: the export dialog shows what the target made
  // the song give up (plan 122 §122.4 P4's "per-song ledgers").
  output.report.diagnostics.insert(output.report.diagnostics.end(), fitLines.begin(), fitLines.end());
  if (output.bytes.empty()) {
    return fail(Code::CorruptHeader, "writePsf: the driver produced no bytes");
  }

  psf::Psf container;
  switch (output.form) {
    case OutputForm::SequenceBlock:
      // The FF7 host-image path is `edit::exportSong`: it patches a container the user already has, and
      // this request carries no host image. Refusing is the honest answer; a second FF7 writer would be
      // exactly the drift the plugin contract exists to prevent.
      return fail(Code::UnsupportedValue,
                  "writePsf: a SequenceBlock output is written by the host-image export path, not here");

    case OutputForm::Overlay: {
      if (output.libraryName.empty()) {
        return fail(Code::CorruptHeader,
                    "writePsf: an Overlay output names no library; the file could not play");
      }
      const bool makeSelf = request.selfContained || request.outputPath.extension() == ".psf";
      if (makeSelf && !request.templatePath.empty()) {
        auto chain = psf::loadChain(request.templatePath);
        if (chain.ok()) {
          auto flat = psf::flatten(chain.value);
          if (flat.ok() && flat.value.loadVma <= 0x80100000u) {
            const std::size_t overlayOffset = static_cast<std::size_t>(0x80100000u - flat.value.loadVma);
            std::vector<std::uint8_t> fullImage = flat.value.image;
            if (fullImage.size() < overlayOffset + output.bytes.size()) {
              fullImage.resize(overlayOffset + output.bytes.size(), 0);
            }
            std::copy(output.bytes.begin(), output.bytes.end(),
                      fullImage.begin() + static_cast<std::ptrdiff_t>(overlayOffset));
            psf::Psf miniPsf;
            miniPsf.header.version = psf::kPsf1Version;
            miniPsf.exe = makeOverlayExe(output.bytes);
            auto made = psf::makeSelfContained(miniPsf, chain.value.front(), flat.value, fullImage);
            if (made.ok()) {
              container = std::move(made.value);
              output.form = OutputForm::TextImage;
              break;
            }
          }
        }
      }
      container.header.version = psf::kPsf1Version;
      container.exe = makeOverlayExe(output.bytes);
      container.tags.set("_lib", output.libraryName);
      if (!container.tags.find("title")) container.tags.set("title", "exported song");
      psf::rebuildTagSection(container);
      break;
    }

    case OutputForm::TextImage: {
      if (request.templatePath.empty()) {
        return fail(Code::UnsupportedValue,
                    "writePsf: a self-contained output needs the user's own document as the driver base");
      }
      auto chain = psf::loadChain(request.templatePath);
      if (!chain.ok()) return Result<PsfWriteResult>{PsfWriteResult{}, chain.error};
      auto flat = psf::flatten(chain.value);
      if (!flat.ok()) return Result<PsfWriteResult>{PsfWriteResult{}, flat.error};
      if (flat.value.image.size() < kFf9DriverBaseBytes) {
        return fail(Code::CorruptHeader,
                    "writePsf: the template is shorter than the 0xF0000-byte driver base");
      }
      std::vector<std::uint8_t> image(flat.value.image.begin(),
                                     flat.value.image.begin() +
                                         static_cast<std::ptrdiff_t>(kFf9DriverBaseBytes));
      image.insert(image.end(), output.bytes.begin(), output.bytes.end());
      auto made = psf::makeSelfContained(chain.value.back(), chain.value.front(), flat.value, image);
      if (!made.ok()) return Result<PsfWriteResult>{PsfWriteResult{}, made.error};
      container = std::move(made.value);
      break;
    }

    case OutputForm::SpcSnapshot:
      // A `.spc` is not a PSF container and must never be wrapped in one: the SPC writer path is the
      // shell's own file write (`exportSpcWithOutputDriver`), because the bytes already ARE the file. The
      // refusal here keeps a caller from silently writing a PSF with .spc bytes inside it, which would
      // look like a valid file right up to the first emulator refusing it.
      return fail(Code::UnsupportedValue,
                  "writePsf: an SpcSnapshot output is written by the SPC export path, not as a PSF");

    case OutputForm::ModuleFile:
      // A standalone module (.it) is not a PSF either: the bytes ARE the file (docs/138), and the shell's
      // module-export path writes them verbatim. Same refusal as SpcSnapshot, for the same reason — a
      // PSF header around module bytes is a file that looks valid and plays nothing.
      return fail(Code::UnsupportedValue,
                  "writePsf: a ModuleFile output is written by the module export path, not as a PSF");

    case OutputForm::SequenceFile:
      // A standalone cartridge sequence script (N64 MML `.m64`/`.aseq`, docs/167 §167.10): the bytes are
      // the whole file and the caller writes them verbatim; it is not a PSF container, so this writer
      // refuses it by name exactly as it refuses ModuleFile.
      return fail(Code::UnsupportedValue,
                  "writePsf: a SequenceFile output is written verbatim by the cartridge export path, not as a PSF");

    case OutputForm::VgmFile:
      return fail(Code::UnsupportedValue,
                  "writePsf: a VgmFile output is written by the VGM export path, not as a PSF");

    case OutputForm::Psf2Container: {
      // The ffx writer's bytes already ARE the complete .minipsf2 (docs/122 §122.2.8): a PSF2
      // header + reserved-area filesystem + tags. Same pass-through contract as SpcSnapshot,
      // but this form is a PSF file, so it comes through writePsf; no PSF1 wrapping applies
      // (a PSF2 has no program section — psf::serialize would refuse the version byte anyway).
      if (output.libraryName.empty()) {
        return fail(Code::CorruptHeader,
                    "writePsf: a Psf2Container output names no library; the file could not play");
      }
      if (output.bytes.size() < 16 || output.bytes[0] != 'P' || output.bytes[1] != 'S' ||
          output.bytes[2] != 'F' || output.bytes[3] != 0x02) {
        return fail(Code::CorruptHeader,
                    "writePsf: a Psf2Container output does not start with a PSF2 header");
      }
      std::ofstream out(request.outputPath, std::ios::binary | std::ios::trunc);
      if (!out) return fail(Code::Io, "writePsf: cannot open " + akseq::base::pathText(request.outputPath));
      out.write(reinterpret_cast<const char*>(output.bytes.data()),
                static_cast<std::streamsize>(output.bytes.size()));
      if (!out) return fail(Code::Io, "writePsf: writing " + akseq::base::pathText(request.outputPath) + " failed");
      PsfWriteResult written;
      written.outputPath = request.outputPath;
      written.form = OutputForm::Psf2Container;
      written.report = output.report;
      written.report.diagnostics.push_back("writePsf: PSF2 container (" +
                                           std::to_string(output.bytes.size()) +
                                           " bytes); place it beside your " + output.libraryName);
      return Result<PsfWriteResult>{std::move(written), Error{}};
    }
  }

  applyTags(container, request.tags);
  if (output.form != OutputForm::TextImage) {
    // Overlay: the container was built here and its tag section rebuilt above; serialise() carries the
    // section verbatim, so a mismatch would silently write the old text.
    psf::rebuildTagSection(container);
  }

  auto bytes = serialise(container);
  if (!bytes.ok()) return Result<PsfWriteResult>{PsfWriteResult{}, bytes.error};

  std::ofstream out(request.outputPath, std::ios::binary | std::ios::trunc);
  if (!out) return fail(Code::Io, "writePsf: cannot open " + akseq::base::pathText(request.outputPath));
  out.write(reinterpret_cast<const char*>(bytes.value.data()),
            static_cast<std::streamsize>(bytes.value.size()));
  if (!out) return fail(Code::Io, "writePsf: write failed for " + akseq::base::pathText(request.outputPath));

  PsfWriteResult result;
  result.outputPath = request.outputPath;
  result.form = output.form;
  // THE LIBRARY NAME TRAVELS WITH THE RESULT, but only when the file really is library-dependent: a
  // request whose Overlay was composed into a self-contained image above flipped `output.form` to
  // TextImage, and a self-contained file names no `_lib`.
  if (output.form == OutputForm::Overlay) result.libraryName = output.libraryName;
  result.report = std::move(output.report);
  return Result<PsfWriteResult>{std::move(result), Error{}};
}

}  // namespace akseq::driver
