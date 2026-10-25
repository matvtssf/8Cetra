// Impulse Tracker (.it) FOLDER ROWS: the two reads the song list needs (docs/140, docs/141, docs/148).
//
// WHY THIS FILE EXISTS. A `.it` module is a STANDALONE FILE, not a PSF/SPC/ROM container (docs/138): the
// folder list can list it, but everything the list does with a row — describe it in the info column,
// audition it on a click, open it on accept — would otherwise need the module import written out again in
// `shell.cpp`, `song_list_dialog.cpp` and `song_list_pane.cpp`. Both functions here call the driver
// registry, which is the one place that knows what a module is, so the preview and the open path cannot
// disagree about which driver reads a file or what it produced.
//
// ONE IMPORT ROUTE, TWO LATENCIES.
//   * `importItModuleFile` is the FULL import, the one accepting a row runs: the module is parsed and its
//     samples are transcoded into a PSX-ADPCM bank, which is what the Player needs. A preview uses this.
//   * `describeItModuleFile` is the CHEAP read for the info column: the container's own name/version and the
//     import's track count and first tempo, with the bank switched off. The user moves the selection with
//     the arrow keys, and every move must not transcode a module's whole sample section; the open path and
//     the dialog's columns still agree because the no-bank import builds the SAME timeline (its notes just
//     keep program 0).
//
// HEADER-ONLY, like `song_list_filter.h` and `song_list_tabs.h`: these are pure functions with no state,
// and the three callers already link against the core's codec and registry.

#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/it/it_import.h"
#include "akseq/codec/it/it_module.h"
#include "akseq/config/driver.h"
#include "akseq/driver/driver.h"
#include "akseq/driver/registry.h"  // detectInputDriver: the registry's detection order, not a codec call
#include "akseq/edit/song_edit.h"  // findTempo: the row's tempo, the same function the other rows use
#include "akseq/play/akao_bank.h"  // readFileBytes
#include "io_dialogs.h"            // pathUtf8: a native path as the UTF-8 a core API takes

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace akseq::ui {

// THE DRIVERED IMPORT, from bytes already read. This is the exact route `MainWindow::openItModule` runs:
// hand the bytes to `detectInputDriver` as an `InputKind::ModuleFile`, let the registered `it` driver claim
// them through its own structural predicate, and read the song through the plugin contract. Written once so
// the preview, the info column and the open path all use the driver registry rather than a codec call that
// a future module driver would bypass.
[[nodiscard]] inline akseq::base::Result<akseq::driver::ImportedSong> importItModuleBytes(
    std::span<const std::uint8_t> bytes, const std::string& path) {
  akseq::driver::InputBytes input;
  input.kind = akseq::driver::InputKind::ModuleFile;
  input.image = bytes;
  input.loadVma = 0;
  input.path = path;
  const akseq::driver::InputDriver* driver = akseq::driver::detectInputDriver(input);
  if (driver == nullptr) {
    akseq::base::Result<akseq::driver::ImportedSong> answer;
    answer.error = {akseq::base::Code::UnsupportedValue, "no input driver claims this file"};
    return answer;
  }
  return driver->read(input, akseq::driver::ImportOptions{});
}

// The same import straight from a path, for a row the user clicked. The file is read once here and the
// bytes own the data for the duration of the import; `ImportedSong` holds no views into them.
[[nodiscard]] inline akseq::base::Result<akseq::driver::ImportedSong> importItModuleFile(
    const std::filesystem::path& path) {
  std::vector<std::uint8_t> bytes;
  if (!akseq::play::readFileBytes(path, bytes) || bytes.empty()) {
    akseq::base::Result<akseq::driver::ImportedSong> answer;
    answer.error = {akseq::base::Code::Io, "cannot read " + akseq::ui::pathUtf8(path)};
    return answer;
  }
  return importItModuleBytes(std::span<const std::uint8_t>(bytes), akseq::ui::pathUtf8(path));
}

// WHAT THE SONG LIST'S INFO COLUMN SAYS ABOUT A `.it` ROW before it is opened.
struct ItModuleInfo {
  // The module's own 26-byte song name. Empty when the file carries none, in which case the row keeps the
  // file-name stem the folder list already shows.
  std::string title;
  // "IT 2.15" / "OpenMPT 1.29" — the SOURCE's version text, untranslated like every format identifier.
  std::string versionText;
  int tracks = 0;
  int patterns = 0;
  int instruments = 0;
  int samples = 0;
  bool tempoFound = false;
  double bpm = 0.0;
};

// THE CHEAP READ. The container parse gives the name, version and counts; the no-bank import gives the
// model's track count and the tempo the Player would start at. A file the reader cannot walk answers its
// own error and the caller leaves the column alone (the open path will report the same sentence).
[[nodiscard]] inline akseq::base::Result<ItModuleInfo> describeItModuleFile(
    const std::filesystem::path& path) {
  std::vector<std::uint8_t> bytes;
  if (!akseq::play::readFileBytes(path, bytes) || bytes.empty()) {
    akseq::base::Result<ItModuleInfo> answer;
    answer.error = {akseq::base::Code::Io, "cannot read " + akseq::ui::pathUtf8(path)};
    return answer;
  }
  auto module = akseq::codec::it::readItFile(bytes);
  if (!module.ok()) {
    akseq::base::Result<ItModuleInfo> answer;
    answer.error = module.error;
    return answer;
  }
  ItModuleInfo info;
  info.title = module.value.header.songName;
  info.versionText = akseq::codec::it::itVersionText(module.value);
  info.patterns = static_cast<int>(module.value.patterns.size());
  info.instruments = static_cast<int>(module.value.instruments.size());
  info.samples = static_cast<int>(module.value.samples.size());
  // THE TIMELINE, WITHOUT THE BANK: `buildBank = false` keeps the sample section raw instead of
  // transcoding it to PSX ADPCM, and the automation bake is not needed to count tracks or find the first
  // tempo. The resulting sequence is still the open path's timeline as far as those two numbers go.
  akseq::codec::it::ItImportOptions options;
  options.buildBank = false;
  options.bakeAutomation = false;
  options.finePitchBaking = false;
  auto imported = akseq::codec::it::importIt(module.value, options);
  if (!imported.ok()) {
    akseq::base::Result<ItModuleInfo> answer;
    answer.value = std::move(info);
    answer.error = imported.error;
    return answer;
  }
  info.tracks = static_cast<int>(imported.value.sequence.tracks.size());
  std::uint16_t period = 0;
  if (akseq::edit::findTempo(imported.value.sequence, &period, &info.bpm)) {
    info.tempoFound = true;
  }
  // The import copies the header's own name/version; prefer its copy when present so the column shows what
  // the OPEN will show (`openItModule` sets the display title from `ImportedSong::songName`).
  if (!imported.value.songName.empty()) info.title = imported.value.songName;
  if (!imported.value.versionText.empty()) info.versionText = imported.value.versionText;
  return {.value = std::move(info), .error = {}};
}

}  // namespace akseq::ui
