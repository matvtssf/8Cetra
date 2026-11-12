// Akao Sequencer — how a driver is NAMED IN A PICKER, and in what order the pickers list one.
//
// The user, 2026-11-08: "please reorder the output driver dropdown lists to match their release orders
// (you don't need to put the years in them but it would be nice to have their system name before.. ie:
// SFC/SNES - Final Fantasy IV, SFC/SNES - Final Fantasy V, SFC/SNES - Final Fantasy VI ... or
// PSX - Final Fantasy VII ...)". Every list that offers a music system / output driver composes its item
// text through `driverPickerLabel`, so the five pickers cannot disagree about either half of the label:
//
//   * the SYSTEM comes from `config::driverSystemName` (a fact about the platform the GAME shipped on),
//   * the GAME comes from the catalogue's `driver.title.*` key, translated as everywhere else.
//
// The `" - "` separator is punctuation rather than a catalogue sentence: both halves are already
// translated, and a locale that wanted different punctuation would be translating punctuation.
//
// ONE ORDER TOO. `outputWritersInCatalogueOrder` is what a picker that offers "the registered output
// drivers" iterates: the plugin registry answers WHICH ids have a writer, but the ORDER comes from
// `config::drivers()` (release order), never from registration order — registration order is the
// "lowest target" fallback rule (ff7 first), a different fact that must not leak into the UI.
#pragma once

#include "akseq/config/driver.h"
#include "akseq/driver/driver_repository.h"
#include "akseq/driver/registry.h"
#include "akseq/loc/loc.h"

#include <QString>
#include <QStringLiteral>

#include <string_view>
#include <vector>

namespace akseq::ui {

// "SFC/SNES - FINAL FANTASY IV". A row whose format names no platform falls back to the title alone
// (the registry's own static_assert makes that state unreachable today, but a picker must never print a
// dangling " - ").
[[nodiscard]] inline QString driverPickerLabel(const akseq::config::MusicSystemDriver& driver) {
  const std::string_view system = akseq::config::driverSystemName(driver);
  const QString title = QString::fromStdString(akseq::loc::tr(driver.title));
  if (system.empty()) return title;
  return QString::fromLatin1(system.data(), static_cast<int>(system.size())) + QStringLiteral(" - ") +
         title;
}

[[nodiscard]] inline QString driverPickerLabelWithStatus(const akseq::config::MusicSystemDriver& driver) {
  QString label = driverPickerLabel(driver);
  if (!akseq::driver::isDriverUnlocked(driver.id)) {
    label += QStringLiteral(" (Locked)");
  }
  return label;
}

// THE REGISTERED OUTPUT WRITERS, IN CATALOGUE (RELEASE) ORDER. Only `Current` rows are offered: a
// `Future` row has no writer by definition. The New Song dialog is the one list that shows those too,
// with their status word, because it is naming a music system rather than choosing a writer.
[[nodiscard]] inline std::vector<const akseq::driver::OutputDriver*> outputWritersInCatalogueOrder() {
  std::vector<const akseq::driver::OutputDriver*> writers;
  for (const akseq::config::MusicSystemDriver& driver : akseq::config::drivers()) {
    if (driver.status != akseq::config::DriverStatus::Current) continue;
    if (const akseq::driver::OutputDriver* writer = akseq::driver::outputDriverById(driver.id);
        writer != nullptr) {
      writers.push_back(writer);
    }
  }
  return writers;
}

}  // namespace akseq::ui
