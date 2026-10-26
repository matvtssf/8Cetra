// Akao Sequencer -- TOSE "SNTp" songs on a PlayStation disc image, end to end (codec/psx/sntp_iso.h).
//
// WHAT THIS PINS, against the user's own Chrono Trigger PSX disc image (a gitignored fixture):
//   [1] the cheap probe claims the disc as SNTp / ctpsx;
//   [2] the full scan finds every overlay, dedupes by sequence content, names the 75 PSF-table sequences,
//       identifies SND/CHRONO.VB as the sample payload by content, and finds the embedded SNES cartridge
//       only on a complete cartridge header (title / map mode / checksum complement / ROM size / reset);
//   [3] decoding a titled song re-assembles the flattened image the ordinary importer reads and produces
//       the same PsxImport a PSF song does -- including the user's sample-body names from
//       instruments/ctpsx.sample_names.json (102 Chrono Trigger's first record is "tsax");
//   [4] untitled overlays still decode, and a second titled song is a different sequence.
//
// Fixture-dependent: exits 3 (CTest SKIP) when CTPSX/iso is absent.
// `AKSEQ_CTPSX_ISO_DIR` overrides the compiled-in fixture directory.
#include "akseq/codec/psx/sntp_iso.h"

#include "akseq/base/path_text.h"

#include "akseq/codec/psx/psx_sample_names.h"
#include "akseq/play/akao_bank.h"  // buildSnesRomSlotBankForImport: the embedded cartridge's slot map
#include "akseq/config/instrument_catalog.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

#ifndef AKSEQ_CTPSX_ISO_DIR
#define AKSEQ_CTPSX_ISO_DIR ""
#endif

namespace fs = std::filesystem;
using akseq::codec::psx::SntpIsoDecodedSong;
using akseq::codec::psx::SntpIsoScan;

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool ok, const std::string& what, const std::string& detail = "") {
  ++g_checks;
  std::printf("  %s  %s%s\n", ok ? "PASS" : "FAIL", what.c_str(),
              (!ok && !detail.empty()) ? ("  [" + detail + "]").c_str() : "");
  if (!ok) ++g_failures;
}

std::string envOrCompiled(const char* name, const char* compiled) {
  const char* value = std::getenv(name);
  if (value != nullptr && *value != '\0') return value;
  return compiled;
}

fs::path findImage(const fs::path& directory) {
  std::error_code error;
  const fs::path cue = directory / "Chrono Trigger (Japan).cue";
  if (fs::is_regular_file(cue, error)) return cue;
  for (const auto& entry : fs::directory_iterator(directory, error)) {
    if (!entry.is_regular_file()) continue;
    const std::string name = entry.path().filename().string();
    const std::string ext = akseq::base::pathText(entry.path().extension());
    if (ext == ".cue") return entry.path();
    if (name == "Chrono Trigger (Japan).bin") return entry.path();
  }
  return {};
}

}  // namespace

int main() {
  std::printf("SNTp disc image (CT PSX)\n");
  const fs::path directory = envOrCompiled("AKSEQ_CTPSX_ISO_DIR", AKSEQ_CTPSX_ISO_DIR);
  std::error_code error;
  if (directory.empty() || !fs::is_directory(directory, error)) {
    std::printf("SKIP: no CT PSX disc fixture at '%s' (gitignored)\n", directory.string().c_str());
    return 3;
  }
  const fs::path image = findImage(directory);
  if (image.empty()) {
    std::printf("SKIP: no .cue/.bin under '%s'\n", directory.string().c_str());
    return 3;
  }
  std::printf("image: %s\n", image.string().c_str());

  // [1] the cheap probe.
  {
    auto probe = akseq::codec::psx::probeSntpDisc(image);
    check(probe.ok(), "the probe opens the disc image",
          probe.ok() ? "" : probe.error.detail);
    if (probe.ok()) {
      check(probe.value.isSntp, "the probe claims the disc as SNTp");
      check(probe.value.game == "ctpsx", "the probe identifies Chrono Trigger PSX", probe.value.game);
      check(!probe.value.songs.empty(), "the probe found at least one overlay");
      check(probe.value.detail.find("SNTp") != std::string::npos ||
                probe.value.detail.find("overlay") != std::string::npos,
            "the probe carries an evidence line", probe.value.detail);
    }
  }

  // [2] the full scan.
  auto scanned = akseq::codec::psx::scanSntpDisc(image);
  check(scanned.ok(), "the full scan succeeds", scanned.ok() ? "" : scanned.error.detail);
  if (!scanned.ok()) {
    std::printf("sntp_iso: %d check(s), %d failure(s)\n", g_checks, g_failures);
    return 1;
  }
  const SntpIsoScan& scan = scanned.value;
  check(scan.isSntp, "the scan is an SNTp disc");
  check(scan.game == "ctpsx", "the scan identifies ctpsx", scan.game);
  check(scan.files.size() >= 70, "the ISO9660 walk found the disc's files (" +
                                     std::to_string(scan.files.size()) + ")");
  check(scan.songs.size() == 158, "158 unique sequences (199 overlays minus 41 duplicate blocks)",
        std::to_string(scan.songs.size()));
  check(scan.titledSongs == 75, "75 sequences carry a PSF-table title",
        std::to_string(scan.titledSongs));
  check(scan.duplicateSequences == 41, "41 duplicate overlay block(s) dropped",
        std::to_string(scan.duplicateSequences));
  check(scan.filesWithOverlays == 2, "two carrier files (CROBGM + OMKBGM)",
        std::to_string(scan.filesWithOverlays));
  check(scan.songsNeedingGlobalTable == 0,
        "no song needs the shared library sample table", std::to_string(scan.songsNeedingGlobalTable));
  check(scan.payloadPath == "SND/CHRONO.VB", "the sample payload is identified by content",
        scan.payloadPath);
  check(scan.payloadBytes == 407584u, "the payload is the measured 407,584 bytes",
        std::to_string(scan.payloadBytes));
  check(scan.cartridges.size() == 1, "exactly one embedded cartridge image",
        std::to_string(scan.cartridges.size()));
  if (scan.cartridges.size() == 1) {
    const auto& cartridge = scan.cartridges.front();
    check(cartridge.title == "CHRONO TRIGGER", "the embedded cartridge's own title", cartridge.title);
    check(cartridge.path == "ROM.BIN", "the cartridge lives in ROM.BIN", cartridge.path);
    check(cartridge.size == 4194304u, "the cartridge is 4,194,304 bytes",
          std::to_string(cartridge.size));
    check(cartridge.mapMode == 0x31, "the cartridge is HiROM+FastROM (map 0x31)");
    check(cartridge.region == 0x00, "the cartridge is the Japan build (region 0x00)");
    check(cartridge.headerOffset == 0xFFC0, "the header is at 0xFFC0 (HiROM)");
  }
  bool verifiedRows = true;
  for (const auto& song : scan.songs) {
    if (!song.row.verified) verifiedRows = false;
  }
  check(verifiedRows, "every row is verified (payload + own sample table)");

  // [2c] THE EMBEDDED JAPAN CARTRIDGE'S RECORDED SLOT MAP (2026-10-26, the user: the SFC versions "are
  // playing wrong samples"). The Japan ROM matches the US song headers and track spans, but one recorded
  // slot of song 1 decodes to 16 frames -- below the import floor. The builder must SKIP that one slot and
  // keep the rest of the recorded map, instead of refusing the whole map and falling back to the
  // address-ordered auto bank, where every program selects the WRONG sample.
  if (const auto opened = akseq::codec::psx::openDiscImage(image); opened.ok()) {
    const auto romIndex = akseq::codec::psx::findDiscFile(opened.value.files, "ROM.BIN");
    check(romIndex.has_value(), "ROM.BIN is in the disc's ISO9660 tree");
    if (romIndex.has_value()) {
      auto romBytes =
          akseq::codec::psx::readDiscFile(opened.value, *romIndex, 8u * 1024u * 1024u);
      check(romBytes.ok(), "the embedded cartridge bytes are readable",
            romBytes.ok() ? "" : romBytes.error.detail);
      if (romBytes.ok()) {
        std::string slotDetail;
        const auto slotBank =
            akseq::play::buildSnesRomSlotBankForImport(romBytes.value, 1, &slotDetail);
        check(slotBank != nullptr,
              "the Japan cartridge's recorded slot bank builds for song 1: " + slotDetail);
        check(slotDetail.find("SKIPPED") != std::string::npos,
              "the one slot this image cannot supply is skipped and reported, not fatal: " +
                  slotDetail);
      }
    }
  } else {
    check(false, "the disc reopens for the cartridge bytes: " + opened.error.detail);
  }

  // [2b] the user's sample-body manifest resolves in this process (the decode below joins on it).
  check(!akseq::codec::psx::psxSampleNames("ctpsx").empty(),
        "the ctpsx sample-name manifest resolves (" +
            std::to_string(akseq::codec::psx::psxSampleNames("ctpsx").size()) + " names; path '" +
            akseq::config::instrumentCatalogPath("ctpsx", "sample_names").string() + "')");

  // [3] decode a titled song end to end.
  const auto findTitle = [&scan](const std::string& title) -> int {
    for (std::size_t i = 0; i < scan.songs.size(); ++i) {
      if (scan.songs[i].titled && scan.songs[i].row.title == title) return static_cast<int>(i);
    }
    return -1;
  };
  const int chronoIndex = findTitle("Chrono Trigger");
  check(chronoIndex >= 0, "the catalogue titles a row 'Chrono Trigger'");
  if (chronoIndex >= 0) {
    auto decoded = akseq::codec::psx::decodeSntpDiscSong(image, scan,
                                                         static_cast<std::size_t>(chronoIndex));
    check(decoded.ok(), "the titled song decodes", decoded.ok() ? "" : decoded.error.detail);
    if (decoded.ok()) {
      const SntpIsoDecodedSong& song = decoded.value;
      check(song.program.loadVma == 0x80170000u, "the assembled image loads at the CT overlay VMA");
      check(song.program.image.size() > 500000u, "the image carries overlay + payload + library bank",
            std::to_string(song.program.image.size()));
      check(song.import.game == "ctpsx", "the importer detects ctpsx", song.import.game);
      check(!song.import.sequence.tracks.empty(), "the import carries tracks");
      check(song.import.stats.programs > 0, "the import carries bank records");
      check(!song.import.bank.articulationNames.empty() &&
                song.import.bank.articulationNames.front() == "tsax",
            "the import's first record carries the user's name 'tsax'",
            song.import.bank.articulationNames.empty() ? std::string()
                                                       : song.import.bank.articulationNames.front());
    }
  }

  // [4] a second titled song is a different sequence, and an untitled overlay still decodes.
  const int ruinedIndex = findTitle("Ruined World");
  check(ruinedIndex >= 0, "the catalogue titles a row 'Ruined World'");
  if (ruinedIndex >= 0 && chronoIndex >= 0) {
    check(scan.songs[ruinedIndex].sha256 != scan.songs[chronoIndex].sha256,
          "two titles are two different sequences");
    auto decoded = akseq::codec::psx::decodeSntpDiscSong(image, scan,
                                                         static_cast<std::size_t>(ruinedIndex));
    check(decoded.ok(), "the second titled song decodes", decoded.ok() ? "" : decoded.error.detail);
  }
  int untitled = -1;
  for (std::size_t i = 0; i < scan.songs.size(); ++i) {
    if (!scan.songs[i].titled) {
      untitled = static_cast<int>(i);
      break;
    }
  }
  check(untitled >= 0, "the scan lists untitled overlays too");
  if (untitled >= 0) {
    auto decoded = akseq::codec::psx::decodeSntpDiscSong(image, scan,
                                                         static_cast<std::size_t>(untitled));
    check(decoded.ok(), "an untitled overlay decodes as well",
          decoded.ok() ? "" : decoded.error.detail);
  }

  std::printf("sntp_iso: %d check(s), %d failure(s)\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
