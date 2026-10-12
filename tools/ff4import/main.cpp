// ff4import - convert a Final Fantasy IV (SNES) song into a Final Fantasy VII PSF.
//
// WHY THIS IS A SEPARATE TOOL RATHER THAN A psfinfo FLAG. psfinfo is a *diagnostic* tool: every mode
// answers a question about a file that already exists. This one produces a new artifact by combining
// two different sources - a Super Famicom snapshot and a PlayStation container - and the combination
// is the whole point of the FF4 import feature. Keeping it separate means psfinfo stays a read-only
// probe, and the conversion has one obvious entry point that a script can call.
//
// THE TWO SOURCES, AND WHY BOTH
//
//   --spc   the music. A .spc is a 64 KiB ARAM snapshot plus the DSP's registers, so the sequence and
//           the driver's own tables are read at the addresses the hardware used. docs/24 explains why
//           this replaced the old ROM-parsing decoder.
//
//   --host  the container. A PSF is a PlayStation executable; the FF7 AKAO driver, the SPU setup and
//           the sample bank all live in the FF7 side. This tool does not synthesise a PSF - it takes a
//           real FF7 song, decodes it to learn the container's geometry, and then asks
//           `edit::exportSong` to write the CONVERTED sequence into that same container. So the result
//           is a genuine FF7 PSF whose driver plays FF4 music with the FF7 sample bank: the user's
//           "sample bank replace method" as heard through the FF7 instruments.
//
//   The alternative - a synthetic container - was rejected. The recon established that a .minipsf
//   cannot carry its own bank unless the `_lib` tag is dropped AND the whole library image is merged
//   inline (scratch/psfmcp-recon/build_selfcontained.py), which is a container trick, not a driver
//   result, and it would have hidden whether the CONVERSION was right behind whether the CONTAINER was
//   right. Reusing a real song's container tests exactly one new thing.
//
// WHAT IT REFUSES TO DO
//   * It will not write a sequence that does not fit the host's container. The converted song is
//     larger than the FF7 original (FF4 songs are longer and denser), and silently overrunning the
//     region would overwrite driver code with note data. If it does not fit, it says by how much and
//     exits non-zero without writing anything.
//   * It will not claim success on the conversion alone. It reports the note counts on both sides and
//     the resulting file size, so a caller can see whether the conversion produced music or noise.
//
// Usage:
//   ff4import --spc <song.spc> --host <ff7 song.minipsf> --out <converted.minipsf>
//             [--map <ff4sampleId=ff7program> ...] [--quiet]
// Exit: 0 written | 2 bad arguments | 3 input unreadable or undecodable | 4 does not fit | 5 export failed

#include "akseq/codec/akao/akao_encode.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/akao_snes_v1.h"
// NAMED DIRECTLY. This file uses `akseq::play::AkaoBank` and `buildFf4BankForImport` but was reaching the
// header that declares them only THROUGH `akao_snes_v1.h`. When an include was added to the bank module the
// transitive path stopped providing it and this tool failed with "'play': the symbol to the left of a '::'
// must be a type" -- an error that points at the USE and not at the missing include, which is what makes an
// unspecified dependency worth naming even when it happens to compile.
#include "akseq/play/akao_bank.h"
#include "akseq/edit/song_edit.h"
#include "akseq/psf/psf_file.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

int fail(int code, const std::string& message) {
  std::fprintf(stderr, "ff4import: %s\n", message.c_str());
  return code;
}

std::vector<std::uint8_t> readFile(const fs::path& p, bool* ok) {
  std::ifstream f(p, std::ios::binary);
  if (!f) {
    *ok = false;
    return {};
  }
  // The extra parentheses around the first iterator are load-bearing: without them this is the
  // most-vexing-parse and `bytes` is declared as a function returning a vector.
  std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  *ok = !bytes.empty();
  return bytes;
}

std::size_t countNotes(const akseq::codec::akao::Sequence& seq) {
  std::size_t n = 0;
  for (const auto& t : seq.tracks) {
    for (const auto& e : t.events) {
      if (e.category == akseq::codec::akao::Category::Note) ++n;
    }
  }
  return n;
}

void usage() {
  std::printf(
      "usage: ff4import --rom <ff4.sfc> --song <index> --host <ff7.minipsf> --out <converted.minipsf>\n"
      "                  [--map <ff4SampleId=ff7Program>]... [--replace-bank] [--quiet]\n"
      "\n"
      "  --rom   a Final Fantasy IV / FF2us ROM: the song catalog and the per-song sample manifest\n"
      "  --song  the ROM song index to convert (see psfinfo --coverage or the app's song list)\n"
      "  --host  a Final Fantasy VII .minipsf whose container and driver will play the result\n"
      "  --out   where to write the converted .minipsf\n"
      "  --map   override one instrument: the FF4 sample id and the FF7 program to use instead\n"
      "  --replace-bank  replace host sample bank with transcoded FF4 samples and calibrated ADSR\n");
}

}  // namespace

int main(int argc, char** argv) {
  fs::path srcPath;
  fs::path hostPath;
  fs::path outPath;
  int songIndex = -1;
  bool quiet = false;
  akseq::codec::snes::SnesConvertOptions options{};

  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    const auto next = [&](const char* what) -> const char* {
      if (i + 1 >= argc) {
        std::fprintf(stderr, "ff4import: %s needs a value\n", what);
        std::exit(2);
      }
      return argv[++i];
    };
    if (a == "--rom") {
      srcPath = next("--rom");
    } else if (a == "--song") {
      songIndex = std::atoi(next("--song"));
    } else if (a == "--host") {
      hostPath = next("--host");
    } else if (a == "--out") {
      outPath = next("--out");
    } else if (a == "--quiet") {
      quiet = true;
    } else if (a == "--replace-bank") {
      options.replaceSoundbank = true;
    } else if (a == "--map") {
      const std::string spec = next("--map");
      const auto eq = spec.find('=');
      if (eq == std::string::npos) return fail(2, "--map wants <ff4SampleId>=<ff7Program>, got " + spec);
      options.instrumentMapping[std::atoi(spec.substr(0, eq).c_str())] = std::atoi(spec.substr(eq + 1).c_str());
    } else if (a == "--help" || a == "-h") {
      usage();
      return 0;
    } else {
      return fail(2, "unknown argument: " + a);
    }
  }

  if (srcPath.empty() || hostPath.empty() || outPath.empty() || songIndex < 0) {
    usage();
    return 2;
  }

  // ---- 1. the host container, and the sequence it already holds --------------------------------
  auto chain = akseq::psf::loadChain(hostPath);
  if (!chain.ok()) return fail(3, "cannot read host container: " + chain.error.detail);
  auto flat = akseq::psf::flatten(chain.value);
  if (!flat.ok()) return fail(3, "cannot flatten host container: " + flat.error.detail);
  const auto& image = flat.value.image;

  auto hostSeq = akseq::codec::akao::decode(image, flat.value.loadVma);
  if (!hostSeq.ok()) return fail(3, "host holds no decodable AKAO sequence: " + hostSeq.error.detail);

  const std::uint32_t hostVma = hostSeq.value.vma;
  const std::size_t hostNotes = countNotes(hostSeq.value);

  // How much room is there? The sequence runs from its own offset to the end of the host's program
  // text. That is the region a longer sequence may grow into before it starts overwriting something
  // else the driver needs.
  const std::size_t hostTextEnd = flat.value.endVma > flat.value.loadVma
                                      ? static_cast<std::size_t>(flat.value.endVma - flat.value.loadVma)
                                      : image.size();
  const std::size_t hostRoom = hostTextEnd > hostSeq.value.offset ? hostTextEnd - hostSeq.value.offset : 0;

  // ---- 2. the FF4 song, converted ---------------------------------------------------------------
  // NOTE ON THE SOURCE. docs/24 records why the .spc is the right input and the ROM is not: the
  // snapshot carries the driver's own tables at the addresses the hardware used, so nothing has to be
  // reconstructed. `decodeSpcToFf7` is the SPC entry point and is the one this tool is meant to use.
  //
  // While that entry point is still being implemented in core/src/codec/snes/akao_snes_v1.cpp, this
  // tool reads the ROM instead. That is NOT a retreat from the SPC decision - it is the same decoder
  // walking the same bytes (scratch/snes-decoder/rom_spc_crosscheck.py shows the two agree note-for-note
  // on all three ROMs on this machine), and the ROM additionally carries the per-song sample manifest
  // that a snapshot does not. Switch to `--spc` when loadSpc/decodeSpcToFf7 link.
  bool srcOk = false;
  const auto srcBytes = readFile(srcPath, &srcOk);
  if (!srcOk) return fail(3, "cannot read source: " + srcPath.string());

  auto converted = akseq::codec::snes::decodeSnesSongToFf7(srcBytes, songIndex, options);
  if (!converted.ok()) return fail(3, "FF4 conversion failed: " + converted.error.detail);

  // ---- 3. place it in the host's own slot -------------------------------------------------------
  // The container's geometry is fixed: the driver jumps to a known address. Putting the converted
  // sequence anywhere else would produce a file that runs the FF7 song instead.
  converted.value.vma = hostVma;
  converted.value.offset = hostVma - flat.value.loadVma;
  converted.value.reverbType = hostSeq.value.reverbType;

  const std::size_t convertedNotes = countNotes(converted.value);
  const std::string songTitle = akseq::codec::snes::defaultTitleForFf4Song(songIndex);

  // ---- 4. does it fit? --------------------------------------------------------------------------
  // Encode BEFORE exporting, so an overrun is caught with a number rather than discovered as corrupted
  // audio. `encode` is pure - it writes nothing.
  auto encoded = akseq::codec::akao::encode(converted.value);
  if (!encoded.ok()) return fail(5, "the converted sequence will not encode: " + encoded.error.detail);

  const std::size_t needed = encoded.value.size();
  if (!quiet) {
    std::printf("ff4import: source     %s song %d (%s)\n", srcPath.filename().string().c_str(), songIndex,
                songTitle.c_str());
    std::printf("ff4import:   notes    %zu across %zu track(s)\n", convertedNotes,
                converted.value.tracks.size());
    std::printf("ff4import: host       %s\n", hostPath.filename().string().c_str());
    std::printf("ff4import:   notes    %zu, sequence at vma 0x%08X\n", hostNotes, hostVma);
    std::printf("ff4import:   room     %zu byte(s) from the sequence offset to the end of the program\n",
                hostRoom);
    std::printf("ff4import: room       converted sequence is %zu byte(s) (host's own was %u)\n", needed,
                hostSeq.value.length);
  }

  if (needed > hostRoom) {
    return fail(4, "the converted sequence needs " + std::to_string(needed) +
                       " byte(s) but the host container has only " + std::to_string(hostRoom) +
                       " from the sequence offset to the end of its program. Writing it would overwrite "
                       "the driver. Choose a shorter FF4 song, or a host whose program is larger.");
  }

  // ---- 5. write ---------------------------------------------------------------------------------
  akseq::edit::ImageRewrite rewrite;
  std::shared_ptr<const akseq::play::AkaoBank> bank;
  if (options.replaceSoundbank) {
    bank = akseq::play::buildFf4BankForImport(srcBytes, {});
    if (bank) {
      rewrite = [bank](std::vector<std::uint8_t>& img, std::string* err) {
        akseq::play::BankSplice splice;
        return akseq::play::replaceBankInImage(img, *bank, &splice, err);
      };
    }
  } else if (!options.instrumentMapping.empty()) {
    const auto mapping = options.instrumentMapping;
    rewrite = [mapping](std::vector<std::uint8_t>& img, std::string* /*err*/) {
      const auto host = akseq::play::AkaoBank::find(img);
      if (!host) return true;
      const std::size_t tableAt = host->articulationTableOffsetInImage;
      if (tableAt == 0 || tableAt + 64u > img.size()) return true;
      for (const auto& [sampleId, ff7Prog] : mapping) {
        if (ff7Prog < 0 || ff7Prog >= 128) continue;
        const std::size_t recAt = tableAt + static_cast<std::size_t>(ff7Prog) * 64u;
        if (recAt + 16u > img.size()) continue;
        const auto fields = akseq::play::ff4InstrumentAdsrFields(sampleId);
        std::memcpy(img.data() + recAt + 8, fields.data(), fields.size());
      }
      return true;
    };
  }

  auto report = akseq::edit::exportSong(hostPath, converted.value, image, outPath, {}, rewrite);
  if (!report.ok()) return fail(5, "export failed: " + report.error.detail);

  if (!quiet) {
    std::error_code ec;
    const auto written = fs::file_size(outPath, ec);
    std::printf("ff4import: wrote      %s (%llu byte(s))\n", outPath.string().c_str(),
                static_cast<unsigned long long>(ec ? 0 : written));
    for (const auto& line : converted.value.diagnostics) {
      std::printf("ff4import: note       %s\n", line.c_str());
    }
  }
  return 0;
}
