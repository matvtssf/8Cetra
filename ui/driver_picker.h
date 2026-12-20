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
#include "akseq/config/output_driver_voices.h"  // virtualVoicesForDriver: the engine's simultaneous-voice fact
#include "akseq/driver/driver_repository.h"
#include "akseq/driver/registry.h"
#include "akseq/hub/adaptation.h"
#include "akseq/loc/loc.h"

#include <QString>
#include <QStringLiteral>

#include <string>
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

// THE NOTE UNDER A DRIVER PICKER, FROM ONE PLACE. Both the open-preview modal and the New Song dialog put a
// sentence under their driver list; they were two copies of the same template logic, and when the playable
// keys split into `.hw`/`.sw` (2026-11-12, docs/187) only one copy was updated — the New Song dialog kept
// calling the removed bare key `newsong.driver.playable` and rendered a missing-key placeholder instead of a
// sentence. That is the drift this function ends (the same defect class docs/177 measured for driver lists).
//
// It composes, in one place:
//   * playable vs roadmap, from the row's status;
//   * the channel word from the driver's channel model — console rows count hardware voices, the N64 and
//     Impulse Tracker rows are software mixers over a stereo pair (`driverChannelsAreSoftware`);
//   * how many sounds the software engine can have SOUNDING AT ONCE, from the measured facts in
//     `config/output_driver_voices.h` (N64 note pool 16 SM64 / 24 OoT+MM; IT up to 256 virtual voices);
//   * the version string that already carries its own family name (`akaoVersionDisplayName`), so no caller can
//     prepend "AKAO" and print "AKAO N64 MML (AUDIOSEQ)" again.
[[nodiscard]] inline QString driverPlayableNote(const akseq::config::MusicSystemDriver& driver) {
  const int channels = driver.budget.channels;
  if (driver.status != akseq::config::DriverStatus::Current) {
    return QString::fromStdString(
        akseq::loc::tr("newsong.driver.roadmap", {{"channels", std::to_string(channels)}}));
  }
  const std::string version(akseq::config::akaoVersionDisplayName(driver.akaoVersion));
  const bool softwareChannels = akseq::config::driverChannelsAreSoftware(driver);
  std::string voices;
  if (softwareChannels) {
    const akseq::config::VirtualVoiceFacts facts =
        akseq::config::virtualVoicesForDriver(std::string(driver.id));
    if (facts.simultaneousNotesMax > 0) {
      voices = akseq::loc::tr(driver.id == "it" ? "newsong.driver.virtualVoices.it"
                                                : "newsong.driver.virtualVoices.n64",
                              {{"min", std::to_string(facts.simultaneousNotesMin)},
                               {"max", std::to_string(facts.simultaneousNotesMax)}});
    } else {
      voices = akseq::loc::tr("newsong.driver.virtualVoices.unknown");
    }
  }
  return QString::fromStdString(akseq::loc::tr(
      softwareChannels ? "newsong.driver.playable.sw" : "newsong.driver.playable.hw",
      {{"channels", std::to_string(channels)},
       {"outputs", std::to_string(akseq::config::driverHardwareOutputChannels(driver))},
       {"voices", voices},
       {"version", version}}));
}

// The one sentence every driver-info surface adds when the target is READ-ONLY / playback-only: there
// is no native writer in this build, so the Export dialog offers no native PSF/SPC/IT tab for it.
// Separate from the capability lines so the Song List tooltip and the New Song note can add it once.
[[nodiscard]] inline QString driverReadOnlyNote(std::string_view driverId) {
  if (!akseq::driver::driverIsReadOnly(driverId)) return {};
  return QString::fromStdString(akseq::loc::tr("driver.readonly.note"));
}

[[nodiscard]] inline QString driverCapabilitySummary(std::string_view driverId) {
  const akseq::hub::AdaptationTargetLimits lim = akseq::hub::targetLimitsForDriver(driverId);
  const akseq::config::MusicSystemDriver* drv = akseq::config::driverById(driverId);

  const std::string tracksStr =
      lim.maxTracks > 0 ? std::to_string(lim.maxTracks) : akseq::loc::tr("adaptation.summary.unlimited");
  std::string voicesStr =
      lim.maxVoices > 0 ? std::to_string(lim.maxVoices) : akseq::loc::tr("adaptation.summary.unlimited");

  // THE SOFTWARE MIXERS' VOICE NUMBER IS THE MEASURED NOTE POOL, not the source's channel count. The
  // adaptation limit takes max(budget.channels, playback.voices); for N64 both are 16 while the engine's
  // measured pool is the per-game note pool (SM64 16, OoT/MM 24), so the old line said "16 voices" for a
  // machine that sounds up to 24 simultaneous notes (the same fact driverPlayableNote states). IT's 256
  // virtual voices already come from the playback profile and stay as they are.
  const bool softwareChannels = drv != nullptr && akseq::config::driverChannelsAreSoftware(*drv);
  if (softwareChannels) {
    const akseq::config::VirtualVoiceFacts facts = akseq::config::virtualVoicesForDriver(driverId);
    if (facts.simultaneousNotesMax > 0 && facts.simultaneousNotesMin < facts.simultaneousNotesMax &&
        lim.maxVoices < facts.simultaneousNotesMax) {
      voicesStr = akseq::loc::tr("driver.cap.voices.range",
                                 {{"min", std::to_string(facts.simultaneousNotesMin)},
                                  {"max", std::to_string(facts.simultaneousNotesMax)}});
    }
  }

  // A ZERO TRACK LIMIT IS NOT A SOFTWARE MIXER. FFX has no architectural track ceiling (maxTracks 0)
  // over 48 SPU2 voices: the old shared test (`softwareChannels || maxTracks == 0`) printed
  // "Software mixer (Unlimited tracks / 48 voices)" for it, calling the PS2 SPU2 a host mixer. Use a
  // separate no-track-ceiling phrasing that keeps the actual engine/allocation word.
  const char* allocKey = "driver.cap.alloc.oneToOne";
  if (softwareChannels) {
    allocKey = "driver.cap.alloc.unlimited";
  } else if (!lim.oneToOneVoiceMap) {
    allocKey = lim.maxTracks == 0 ? "driver.cap.alloc.dynamicUnlimited" : "driver.cap.alloc.dynamic";
  } else if (lim.maxTracks == 0) {
    allocKey = "driver.cap.alloc.oneToOneUnlimited";
  }
  const QString allocLine = QString::fromStdString(
      akseq::loc::tr(allocKey, {{"tracks", tracksStr}, {"voices", voicesStr}}));

  const QString polyLine = QString::fromStdString(akseq::loc::tr(
      driverId == "ff9" ? "driver.cap.ff9Note"
                        : (lim.monophonicTracks ? "driver.cap.monoNoArp" : "driver.cap.polyTracks")));

  QString sampleLine = QString::fromStdString(
      akseq::loc::tr(lim.supportsMultisample ? "driver.cap.multisample.yes"
                                             : "driver.cap.multisample.no"));
  if (lim.totalSampleRamBytes > 0) {
    const auto formatRam = [](std::uint64_t bytes) -> std::string {
      if (bytes >= 1024u * 1024u && (bytes % (1024u * 1024u)) == 0) {
        return std::to_string(bytes / (1024u * 1024u)) + " MiB";
      }
      if (bytes >= 1024u) {
        return std::to_string((bytes + 512u) / 1024u) + " KiB";
      }
      return std::to_string(bytes) + " B";
    };
    const std::string encoding =
        lim.sampleEncoding.empty() ? std::string("pcm") : lim.sampleEncoding;
    const std::string ramText = akseq::loc::tr(
        "driver.cap.ramLine",
        {{"usable", formatRam(lim.usableSampleRamBytes)},
         {"total", formatRam(lim.totalSampleRamBytes)},
         {"encoding", encoding},
         {"block", std::to_string(lim.loopBlockSamples)}});
    sampleLine += QStringLiteral(" \u00B7 ") + QString::fromStdString(ramText);
  }

  QString summary = allocLine + QStringLiteral("\n") + polyLine + QStringLiteral("\n") + sampleLine;
  const QString readOnly = driverReadOnlyNote(driverId);
  if (!readOnly.isEmpty()) summary += QStringLiteral("\n") + readOnly;
  return summary;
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
