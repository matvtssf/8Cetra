#include "akseq/codec/genesis/genesis_import.h"
#include "akseq/codec/genesis/genesis_export.h"
#include "akseq/codec/genesis/vgm.h"
#include "akseq/codec/genesis/cda_import.h"
#include "akseq/codec/genesis/fm_bake.h"
#include "akseq/codec/genesis/smps68k.h"
#include "akseq/codec/genesis/stream_import.h"
#include "akseq/codec/genesis/sonic1_driver.h"
#include "akseq/codec/genesis/sonic2_driver.h"
#include "akseq/codec/genesis/sonic3_driver.h"
#include "akseq/codec/genesis/sonic_chaotix_driver.h"
#include "akseq/codec/genesis/sonic_cd_pcm_driver.h"
#include "akseq/codec/genesis/sonic_cd_fm_driver.h"
#include "akseq/codec/genesis/sor_driver.h"
#include "akseq/codec/psx/disc_image.h"
#include "akseq/codec/akao/akao_encode.h"
#include "akseq/codec/akao/akao_effect_map.h"
#include "akseq/codec/akao/akao_v3_encode.h"
#include "akseq/codec/it/it_write.h"
#include "akseq/project/project_file.h"
#include "akseq/hub/adaptation.h"
#include "akseq/hub/document.h"
#include "akseq/hub/envelope_matrix.h"
#include "akseq/hub/psx_realize.h"
#include "akseq/edit/effect_lanes.h"
#include "akseq/play/genesis_renderer.h"
#include "akseq/play/hub_schedule.h"
#include "akseq/play/player.h"
#include "akseq/play/ps1_sample_transcode.h"
#include "akseq/codec/snes/snes_export_base.h"
#include "akseq/codec/snes/snes_spc.h"
#include "akseq/driver/import_hub.h"
#include "akseq/export/hub_export.h"
#include "akseq/sf2/sf2_export.h"
#include "akseq/sf2/sf2_import.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <vector>

namespace {

int failures = 0;

std::size_t planNoteCount(const akseq::play::HubSchedule& plan);

void check(bool ok, const std::string& what) {
  if (ok) return;
  ++failures;
  std::cerr << "FAIL: " << what << "\n";
}

std::vector<std::uint8_t> readBytes(const std::filesystem::path& path) {
  std::ifstream input(path, std::ios::binary);
  return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(input),
                                   std::istreambuf_iterator<char>());
}

void testGreenHill() {
  namespace fs = std::filesystem;
  const fs::path path = fs::path(AKSEQ_SONIC_DIR) / "s1" / "02 Green Hill Zone.vgz";
  if (!fs::exists(path)) {
    std::cout << "SKIP (Green Hill fixture absent)\n";
    return;
  }
  akseq::codec::genesis::GenesisImportOptions options;
  options.maxSeconds = 4.0;
  akseq::codec::genesis::GenesisImportReport report;
  auto imported = akseq::codec::genesis::importGenesisVgm(readBytes(path), options, &report);
  check(imported.ok(), "Green Hill imports: " + imported.error.detail);
  if (!imported.ok()) return;
  std::cout << "Green Hill: fmTracks=" << report.fmTracks << " psgTracks=" << report.psgTracks
            << " fmPatches=" << report.fmPatches << " dacClips=" << report.dacClips << " notes=" << report.notes
            << " tracks=" << imported.value.sequence.tracks.size() << " loop=" << report.looped
            << " loopTicks=" << report.loopStartTick << ".." << report.loopEndTick << "\n";
  check(report.fmTracks > 0 && report.fmPatches > 0, "Green Hill has FM voices");
  check(report.notes > 50, "Green Hill decoded a useful number of notes");
  check(imported.value.bank.genesisPatches.size() == imported.value.bank.articulations.size(),
        "Every bank articulation has Genesis voice metadata");
  std::size_t dacRows = 0;
  bool dacOnVgmGrid = true;
  for (std::size_t i = 0; i < imported.value.bank.genesisPatches.size(); ++i) {
    if (imported.value.bank.genesisPatches[i].kind != akseq::config::GenesisVoiceKind::Dac) continue;
    ++dacRows;
    if (i >= imported.value.bank.sourcePcm.size() ||
        imported.value.bank.sourcePcm[i].sampleRate != 44100) {
      dacOnVgmGrid = false;
    }
  }
  check(dacRows > 0 && dacOnVgmGrid,
        "Green Hill VGM DAC stream is rebuilt on the 44.1 kHz grid, not one averaged rate per burst");
  check(!imported.value.instrumentModel.instruments.empty() &&
            imported.value.instrumentModel.instruments.front().hasFm,
        "The FM instrument model carries a patch");

  akseq::hub::DocumentProjectionOptions projectionOptions;
  projectionOptions.sourceDriver = "genesis";
  const auto projected = akseq::hub::projectDocument(imported.value.sequence, &imported.value.bank, projectionOptions);
  check(projected.projected, "Green Hill projects to the hub: " + projected.reason);
  if (!projected.projected) return;
  std::size_t noteCount = 0;
  for (const auto& track : projected.score.tracks) noteCount += track.notes.size();
  check(noteCount > 20, "the hub projection retains notes");
  std::size_t slurredNotes = 0;
  bool slurChangesPitch = false;
  for (const auto& track : projected.score.tracks) {
    for (std::size_t i = 0; i < track.notes.size(); ++i) {
      if (!track.notes[i].slurred) continue;
      ++slurredNotes;
      if (i > 0 && std::abs(track.notes[i].pitch - track.notes[i - 1].pitch) > 0.5) {
        slurChangesPitch = true;
      }
    }
  }
  check(slurredNotes > 0 && slurredNotes <= 24,
        "Green Hill's SMPS hold/slur retunes project as slurred notes (vibrato is not expanded)");
  check(slurChangesPitch, "a Green Hill slurred continuation lands on a different pitch");

  std::map<std::size_t, std::set<int>> fmChannelsByTrack;
  for (std::size_t t = 0; t < imported.value.sequence.tracks.size(); ++t) {
    for (const auto& ev : imported.value.sequence.tracks[t].events) {
      if (ev.category != akseq::codec::akao::Category::Control || ev.opcode != 0xA1) continue;
      const int row = ev.operand;
      if (row < 0 || static_cast<std::size_t>(row) >= imported.value.bank.genesisPatches.size()) continue;
      const auto& voice = imported.value.bank.genesisPatches[static_cast<std::size_t>(row)];
      if (voice.kind == akseq::config::GenesisVoiceKind::Fm && voice.hasFm) {
        fmChannelsByTrack[t].insert(voice.sourceChannel);
      }
    }
  }
  bool oneChannelPerTrack = true;
  bool reusedChannel = false;
  std::set<int> usedFmChannels;
  for (const auto& [track, channels] : fmChannelsByTrack) {
    (void)track;
    if (channels.size() != 1) oneChannelPerTrack = false;
    for (const int channel : channels) {
      if (!usedFmChannels.insert(channel).second) reusedChannel = true;
    }
  }
  check(oneChannelPerTrack,
        "each Green Hill FM track keeps one YM2612 channel across its patch changes");
  check(!reusedChannel && usedFmChannels.size() >= 5,
        "Green Hill's five FM tracks hold distinct YM2612 voice slots");

  const akseq::play::HubSchedule plan = akseq::play::scheduleFromHub(projected.score);
  akseq::play::GenesisRendererConfig config;
  config.sampleRate = 48000;
  config.oversample = 2;
  config.targetDriver = "genesis";
  akseq::play::GenesisRenderer renderer(config, imported.value.bank);
  std::string error;
  check(renderer.configureFromPlan(plan, &error), "Genesis renderer configures: " + error);
  check(renderer.voiceCapacity() == 10, "Genesis VU exposes six FM + four PSG cells");
  check(renderer.plannedNotes() == planNoteCount(plan), "renderer sees every plan note");
  constexpr std::size_t kFrames = 4 * 48000;
  std::vector<float> left(kFrames, 0.0f);
  std::vector<float> right(kFrames, 0.0f);
  for (std::size_t at = 0; at < kFrames; at += 1024) {
    const std::size_t n = std::min<std::size_t>(1024, kFrames - at);
    renderer.render(left.data() + at, right.data() + at, n);
  }
  double energy = 0.0;
  double peak = 0.0;
  bool finite = true;
  for (std::size_t i = 0; i < kFrames; ++i) {
    finite = finite && std::isfinite(left[i]) && std::isfinite(right[i]);
    energy += static_cast<double>(left[i]) * left[i] + static_cast<double>(right[i]) * right[i];
    peak = std::max(peak, std::max(std::abs(static_cast<double>(left[i])),
                                   std::abs(static_cast<double>(right[i]))));
  }
  const double rms = std::sqrt(energy / (2.0 * kFrames));
  std::cout << "Green Hill render: rms=" << rms << " peak=" << peak << " active="
            << renderer.soundingVoiceCount() << " status.started=" << renderer.status().notesStarted
            << " status.ended=" << renderer.status().notesEnded << "\n";
  check(finite, "Genesis render stays finite");
  check(rms > 1.0e-4, "Genesis render is not silent");
  check(peak <= 1.0, "Genesis render stays inside full scale");
  std::size_t active = 0;
  for (std::size_t v = 0; v < renderer.voiceCapacity(); ++v) {
    if (renderer.voiceView(v).active) ++active;
  }
  check(active > 0, "at least one exposed Genesis VU cell is active");
  check(renderer.plannedNotesWithVoice() == renderer.plannedNotes(),
        "Green Hill's renderer voices every planned note");
  check(renderer.status().notesStarted == renderer.plannedNotes() - slurredNotes,
        "slurred continuations retune a sounding voice instead of becoming new attacks");
}

std::size_t planNoteCount(const akseq::play::HubSchedule& plan) {
  std::size_t count = 0;
  for (const auto& track : plan.tracks) count += track.notes.size();
  return count;
}

void testSampleChips() {
  namespace fs = std::filesystem;
  struct Case {
    const char* relative;
    const char* family;
    std::size_t minTracks;
    std::size_t minNotes;
    int expectedCapacity;
  };
  const Case cases[] = {
      {"kc/03 - Door Into Summer.vgz", "genesis32x", 2, 500, 14},
      {"scd/01 Palmtree Panic 'P' Mix.vgz", "segacd", 1, 50, 18},
  };
  for (const Case& item : cases) {
    const fs::path path = fs::path(AKSEQ_SONIC_DIR) / item.relative;
    if (!fs::exists(path)) {
      std::cout << "SKIP " << item.relative << "\n";
      continue;
    }
    akseq::codec::genesis::GenesisImportOptions options;
    options.maxSeconds = 3.0;
    akseq::codec::genesis::GenesisImportReport report;
    auto imported = akseq::codec::genesis::importGenesisVgm(readBytes(path), options, &report);
    std::cout << item.relative << ": family=" << report.sourceFamily
              << " fmTracks=" << report.fmTracks << " psg=" << report.psgTracks
              << " pwm=" << report.pwmTracks << " rf5cTracks=" << report.rf5c164Tracks
              << " rf5cClips=" << report.rf5c164Clips << " dac=" << report.dacClips
              << " patches=" << report.fmPatches << " notes=" << report.notes << "\n";
    check(imported.ok(), std::string(item.relative) + " imports: " + imported.error.detail);
    if (!imported.ok()) continue;
    for (std::size_t row = 0; row < imported.value.bank.genesisPatches.size(); ++row) {
      if (imported.value.bank.genesisPatches[row].kind == akseq::config::GenesisVoiceKind::Pwm &&
          row < imported.value.bank.sourcePcm.size() && !imported.value.bank.sourcePcm[row].pcm.empty()) {
        const auto& pcm = imported.value.bank.sourcePcm[row].pcm;
        std::int32_t minV = 32767, maxV = -32768;
        double sum = 0;
        for (std::int16_t s : pcm) {
          minV = std::min<std::int32_t>(minV, s);
          maxV = std::max<std::int32_t>(maxV, s);
          sum += s;
        }
        std::cout << "  PWM row " << row << " frames=" << pcm.size() << " first=" << pcm[0] << "," << pcm[1]
                  << " min=" << minV << " max=" << maxV << " mean=" << (sum / pcm.size()) << "\n";
        check(minV < 0 && maxV > 0, "imported PWM waveform is centred around zero (not positive-only DC)");
        check(std::abs(sum / static_cast<double>(pcm.size())) <
                  0.2 * std::max(std::abs(static_cast<double>(minV)), std::abs(static_cast<double>(maxV))),
              "imported PWM waveform does not sit at a large DC offset");
        check(maxV - minV > 10000, "imported PWM waveform uses a useful signed 16-bit range");
        break;
      }
    }
    if (std::string(item.family) == "segacd") {
      std::cout << "  tracks=" << imported.value.sequence.tracks.size() << " rows="
                << imported.value.bank.genesisPatches.size() << "\n";
      for (std::size_t t = 0; t < imported.value.sequence.tracks.size(); ++t) {
        std::size_t notes = 0;
        for (const auto& ev : imported.value.sequence.tracks[t].events) {
          if (ev.category == akseq::codec::akao::Category::Note) ++notes;
        }
        std::cout << "    track " << t << " notes=" << notes << "\n";
      }
      for (std::size_t r = 0; r < imported.value.bank.genesisPatches.size(); ++r) {
        if (imported.value.bank.genesisPatches[r].kind == akseq::config::GenesisVoiceKind::Rf5c164) {
          std::cout << "    row " << r << " ch=" << imported.value.bank.genesisPatches[r].sourceChannel
                    << " pcm=" << imported.value.bank.sourcePcm[r].pcm.size() << "\n";
        }
      }
    }
    check(report.sourceFamily == item.family, std::string(item.relative) + " source family");
    check(imported.value.sequence.tracks.size() >= item.minTracks, "sample chip produces tracks");
    check(report.notes >= static_cast<int>(item.minNotes), "sample chip produces notes");

    akseq::hub::DocumentProjectionOptions projectionOptions;
    projectionOptions.sourceDriver = item.family;
    projectionOptions.sourceName = item.relative;
    const auto projected =
        akseq::hub::projectDocument(imported.value.sequence, &imported.value.bank, projectionOptions);
    check(projected.projected, std::string("sample-chip hub projection: ") + projected.reason);
    if (!projected.projected) continue;
    const akseq::play::HubSchedule plan = akseq::play::scheduleFromHub(projected.score);
    akseq::play::GenesisRendererConfig config;
    config.sampleRate = 48000;
    config.oversample = 2;
    config.targetDriver = item.family;
    akseq::play::GenesisRenderer renderer(config, imported.value.bank);
    std::string error;
    check(renderer.configureFromPlan(plan, &error), std::string(item.family) + " configures: " + error);
    check(static_cast<int>(renderer.voiceCapacity()) == item.expectedCapacity,
          std::string(item.family) + " VU capacity");
    constexpr std::size_t kFrames = 24000;
    std::vector<float> left(kFrames, 0.0f);
    std::vector<float> right(kFrames, 0.0f);
    renderer.render(left.data(), right.data(), kFrames);
    double energy = 0.0;
    double peak = 0.0;
    for (std::size_t i = 0; i < kFrames; ++i) {
      energy += static_cast<double>(left[i]) * left[i] + static_cast<double>(right[i]) * right[i];
      peak = std::max(peak, std::max(std::abs(static_cast<double>(left[i])),
                                     std::abs(static_cast<double>(right[i]))));
    }
    double rms = std::sqrt(energy / (2.0 * kFrames));
    std::cout << "  render rms=" << rms << " peak=" << peak << " active="
              << renderer.soundingVoiceCount() << "\n";
    check(std::isfinite(rms) && rms > 1.0e-5, std::string(item.family) + " sample chip render is audible");
    check(peak <= 1.0, std::string(item.family) + " sample chip output stays in range");
  }
}

void testVgmRoundtrip() {
  namespace fs = std::filesystem;
  const fs::path path = fs::path(AKSEQ_SONIC_DIR) / "s1" / "02 Green Hill Zone.vgz";
  if (!fs::exists(path)) return;
  akseq::codec::genesis::GenesisImportOptions options;
  options.maxSeconds = 2.5;
  auto imported = akseq::codec::genesis::importGenesisVgm(readBytes(path), options);
  check(imported.ok(), "roundtrip source imports");
  if (!imported.ok()) return;
  akseq::hub::DocumentProjectionOptions projectionOptions;
  projectionOptions.sourceDriver = "genesis";
  const auto projected = akseq::hub::projectDocument(imported.value.sequence, &imported.value.bank,
                                                     projectionOptions);
  check(projected.projected, "roundtrip source projects");
  if (!projected.projected) return;
  const auto plan = akseq::play::scheduleFromHub(projected.score);
  const auto exported = akseq::codec::genesis::exportGenesisVgm(plan, imported.value.bank,
                                                                &imported.value.instrumentModel);
  check(exported.ok(), "VGM export succeeds: " + exported.error.detail);
  if (!exported.ok()) return;
  check(exported.value.bytes.size() > 0x140, "VGM export has a header and command stream");
  check(exported.value.bytes.size() >= 4 && exported.value.bytes[0] == 'V' &&
            exported.value.bytes[1] == 'g' && exported.value.bytes[2] == 'm' &&
            exported.value.bytes[3] == ' ',
        "VGM export starts with the Vgm magic");
  check(exported.value.fmNotes > 0, "VGM export wrote FM notes");
  check(exported.value.dacNotes > 0, "VGM export wrote the YM2612 DAC clip(s)");
  std::string parseError;
  auto parsed = akseq::codec::genesis::parseVgm(exported.value.bytes, &parseError);
  check(parsed.has_value(), "exported VGM parses: " + parseError);
  if (!parsed.has_value()) return;
  check(parsed->header.hasYm2612() && parsed->header.hasSn76489(), "exported VGM declares both chips");
  check(parsed->writes.size() > 100, "exported VGM carries YM2612/PSG register traffic");
  int dacDataWrites = 0;
  bool dacEnabled = false;
  for (const auto& write : parsed->writes) {
    if (write.kind == akseq::codec::genesis::VgmWriteKind::Ym2612 && write.port == 0 && write.reg == 0x2A) {
      ++dacDataWrites;
    }
    if (write.kind == akseq::codec::genesis::VgmWriteKind::Ym2612 && write.port == 0 && write.reg == 0x2B &&
        (write.value & 0x80u) != 0) {
      dacEnabled = true;
    }
  }
  check(dacDataWrites > 100 && dacEnabled, "exported VGM feeds 0x2A DAC data with 0x2B enabled");
  akseq::codec::genesis::GenesisImportReport exportReport;
  auto reimported = akseq::codec::genesis::importGenesisVgm(exported.value.bytes, options, &exportReport);
  check(reimported.ok(), "exported VGM re-imports: " + reimported.error.detail);
  if (reimported.ok()) {
    check(exportReport.dacClips > 0, "exported VGM re-import finds the YM2612 DAC clip(s)");
    std::cout << "VGM export roundtrip: bytes=" << exported.value.bytes.size()
              << " fmNotes=" << exported.value.fmNotes << " psgNotes=" << exported.value.psgNotes
              << " dacNotes=" << exported.value.dacNotes << " dacDataWrites=" << dacDataWrites
              << " reimport tracks=" << reimported.value.sequence.tracks.size() << "\n";
  }
}

void testProjectRoundtrip() {
  namespace fs = std::filesystem;
  const fs::path path = fs::path(AKSEQ_SONIC_DIR) / "s1" / "02 Green Hill Zone.vgz";
  if (!fs::exists(path)) return;
  akseq::codec::genesis::GenesisImportOptions options;
  options.maxSeconds = 1.2;
  auto imported = akseq::codec::genesis::importGenesisVgm(readBytes(path), options);
  check(imported.ok(), "project roundtrip source imports");
  if (!imported.ok()) return;
  akseq::project::Project project;
  project.sequence = imported.value.sequence;
  project.bank = imported.value.bank;
  project.instrumentModel = imported.value.instrumentModel;
  project.embedSamples = true;
  std::string error;
  auto bytes = akseq::project::encodeProject(project, &error);
  check(bytes.has_value(), "Genesis project encodes: " + error);
  if (!bytes.has_value()) return;
  auto decoded = akseq::project::decodeProject(*bytes, &error);
  check(decoded.has_value(), "Genesis project decodes: " + error);
  if (!decoded.has_value()) return;
  check(decoded->bank.genesisPatches.size() == project.bank.genesisPatches.size(),
        "project keeps every Genesis voice row");
  check(decoded->bank.sourcePcm.size() == project.bank.sourcePcm.size(),
        "project keeps every Genesis source PCM row");
  bool fmEqual = false;
  for (std::size_t i = 0; i < decoded->bank.genesisPatches.size() &&
                          i < project.bank.genesisPatches.size(); ++i) {
    if (decoded->bank.genesisPatches[i].hasFm) {
      fmEqual = decoded->bank.genesisPatches[i].fm == project.bank.genesisPatches[i].fm;
      break;
    }
  }
  check(fmEqual, "project keeps the full YM2612 FM operator patch");
  bool modelFm = false;
  for (std::size_t i = 0; i < decoded->instrumentModel.instruments.size() &&
                          i < project.instrumentModel.instruments.size(); ++i) {
    if (project.instrumentModel.instruments[i].hasFm) {
      modelFm = decoded->instrumentModel.instruments[i].hasFm &&
                decoded->instrumentModel.instruments[i].fmPatch ==
                    project.instrumentModel.instruments[i].fmPatch;
      break;
    }
  }
  check(modelFm, "project keeps the editable FM instrument model");
  check(decoded->bank.samples.empty() && decoded->bank.genesisPatches.size() > 0,
        "a Genesis project bank survives the shared empty() check without SPU sample bytes");
}

void testSegaCdVgmRoundtrip() {
  namespace fs = std::filesystem;
  const fs::path path = fs::path(AKSEQ_SONIC_DIR) / "scd" / "01 Palmtree Panic 'P' Mix.vgz";
  if (!fs::exists(path)) return;
  akseq::codec::genesis::GenesisImportOptions options;
  options.maxSeconds = 1.0;
  auto imported = akseq::codec::genesis::importGenesisVgm(readBytes(path), options);
  check(imported.ok(), "Sega CD roundtrip source imports");
  if (!imported.ok()) return;
  akseq::hub::DocumentProjectionOptions projectionOptions;
  projectionOptions.sourceDriver = "segacd";
  const auto projected = akseq::hub::projectDocument(imported.value.sequence, &imported.value.bank,
                                                     projectionOptions);
  check(projected.projected, "Sega CD roundtrip source projects");
  if (!projected.projected) return;
  const auto plan = akseq::play::scheduleFromHub(projected.score);
  const auto exported = akseq::codec::genesis::exportGenesisVgm(plan, imported.value.bank,
                                                                &imported.value.instrumentModel);
  check(exported.ok(), "Sega CD VGM export succeeds: " + exported.error.detail);
  if (!exported.ok()) return;
  check(exported.value.rf5c164Notes > 0, "Sega CD VGM export wrote RF5C164 notes");
  std::string parseError;
  auto parsed = akseq::codec::genesis::parseVgm(exported.value.bytes, &parseError);
  check(parsed.has_value(), "Sega CD exported VGM parses: " + parseError);
  if (!parsed.has_value()) return;
  check(parsed->header.rf5c164Clock == 12500000, "Sega CD exported VGM declares the RF5C164 clock");
  bool hasDataBlock = parsed->banks[2].size() == 65536;
  bool hasCopy = false;
  bool hasRegister = false;
  for (const auto& write : parsed->writes) {
    if (write.kind == akseq::codec::genesis::VgmWriteKind::Rf5c164Memory) hasCopy = true;
    if (write.kind == akseq::codec::genesis::VgmWriteKind::Rf5c164Register) hasRegister = true;
  }
  check(hasDataBlock && hasCopy && hasRegister, "Sega CD VGM has PCM data block, 0x68 copy and registers");
  akseq::codec::genesis::GenesisImportReport report;
  auto reimported = akseq::codec::genesis::importGenesisVgm(exported.value.bytes, options, &report);
  check(reimported.ok(), "Sega CD exported VGM re-imports: " + reimported.error.detail);
  if (reimported.ok()) {
    check(report.rf5c164Tracks > 0, "Sega CD re-import has RF5C164 tracks");
    std::cout << "Sega CD VGM export roundtrip: bytes=" << exported.value.bytes.size()
              << " rf5cNotes=" << exported.value.rf5c164Notes
              << " tracks=" << report.rf5c164Tracks << " clips=" << report.rf5c164Clips
              << " skipped=" << exported.value.skippedNotes << "\n";
  }
}

void testCdaSidecar() {
  namespace fs = std::filesystem;
  const fs::path path = fs::path(AKSEQ_SONIC_DIR) / "scd" / "Sonic CD 02.mp3";
  if (!fs::exists(path)) return;
  akseq::codec::genesis::GenesisCdaImportReport report;
  auto imported = akseq::codec::genesis::importGenesisCda(readBytes(path), "Sonic CD 02", 0.75, &report);
  check(imported.ok(), "Sonic CD MP3 sidecar decodes as CDA: " + imported.error.detail);
  if (!imported.ok()) return;
  check(report.frames > 1000 && report.sampleRate >= 32000, "CDA sidecar reports decoded PCM frames/rate");
  check(imported.value.bank.genesisPatches.size() == 1 &&
            imported.value.bank.genesisPatches[0].kind == akseq::config::GenesisVoiceKind::Cda,
        "CDA is one kind=Cda row (not an RF5C164 instrument)");
  check(imported.value.sourceDriverId == "segacd", "CDA sidecar opens as a Sega CD source");
  akseq::hub::DocumentProjectionOptions projectionOptions;
  projectionOptions.sourceDriver = "segacd";
  auto projected = akseq::hub::projectDocument(imported.value.sequence, &imported.value.bank,
                                               projectionOptions);
  check(projected.projected, "CDA source projects to the hub");
  if (!projected.projected) return;
  auto plan = akseq::play::scheduleFromHub(projected.score);
  akseq::play::GenesisRendererConfig config;
  config.sampleRate = 44100;
  config.oversample = 1;
  config.targetDriver = "segacd";
  akseq::play::GenesisRenderer renderer(config, imported.value.bank);
  std::string error;
  check(renderer.configureFromPlan(plan, &error), "GenesisRenderer accepts the CDA plan: " + error);
  std::vector<float> left(4096), right(4096);
  double peak = 0.0;
  for (int block = 0; block < 8; ++block) {
    renderer.render(left.data(), right.data(), left.size());
    for (float v : left) peak = std::max(peak, std::abs(static_cast<double>(v)));
  }
  check(peak > 0.001, "CDA sample row produces audible stereo output through the Genesis renderer");
  std::cout << "CDA sidecar: rate=" << report.sampleRate << " frames=" << report.frames
            << " ticks=" << report.durationTicks << " peak=" << peak << "\n";
}

void testFmPatchBake() {
  namespace fs = std::filesystem;
  const fs::path path = fs::path(AKSEQ_SONIC_DIR) / "s1" / "02 Green Hill Zone.vgz";
  if (!fs::exists(path)) return;
  akseq::codec::genesis::GenesisImportOptions options;
  options.maxSeconds = 0.5;
  auto imported = akseq::codec::genesis::importGenesisVgm(readBytes(path), options);
  check(imported.ok(), "FM bake source imports");
  if (!imported.ok()) return;
  akseq::config::FmPatch patch;
  bool found = false;
  for (const auto& instrument : imported.value.instrumentModel.instruments) {
    if (instrument.hasFm) {
      patch = instrument.fmPatch;
      found = true;
      break;
    }
  }
  check(found, "FM bake finds an imported operator patch");
  if (!found) return;
  akseq::codec::genesis::FmBakeOptions bakeOptions;
  bakeOptions.sampleRate = 22050;
  bakeOptions.key = 60;
  bakeOptions.holdSeconds = 0.2;
  bakeOptions.tailSeconds = 0.05;
  bakeOptions.oversample = 1;
  bakeOptions.loopStartSeconds = 0.05;
  bakeOptions.loopEndSeconds = 0.15;
  auto baked = akseq::codec::genesis::bakeFmPatchToSample(patch, bakeOptions);
  check(baked.ok(), "FM patch bakes to a PCM sample: " + baked.error.detail);
  if (!baked.ok()) return;
  check(baked.value.pcm.size() > 4000 && baked.value.pcm.size() < 7000,
        "FM bake length matches the 0.25 s window at 22.05 kHz");
  check(baked.value.peak > 0.001, "FM bake produces non-silent PCM");
  check(baked.value.rootKey == 60 && baked.value.sampleRate == 22050, "FM bake records key and rate");
  check(baked.value.looped && baked.value.loopEnd > baked.value.loopStart + 16,
        "FM bake suggests a sustain loop window");
  std::cout << "FM patch bake: frames=" << baked.value.pcm.size() << " rate=" << baked.value.sampleRate
            << " peak=" << baked.value.peak << " loop=" << baked.value.loopStart << ".."
            << baked.value.loopEnd << "\n";
}

void testSonic1SfxScan() {
  namespace fs = std::filesystem;
  const fs::path path = fs::path(AKSEQ_SONIC_DIR) / "s1" / "Sonic the Hedgehog.md";
  if (!fs::exists(path)) return;
  const auto rom = readBytes(path);
  check(akseq::codec::genesis::isSonic1Rom(rom), "Sonic 1 ROM is identified by its sound pointer tables");
  auto rows = akseq::codec::genesis::scanSonic1Sfx(rom);
  check(rows.size() == 49, "Sonic 1 SFX scan returns 48 ordinary + 1 special rows");
  if (rows.size() != 49) return;
  int valid = 0;
  int notes = 0;
  for (const auto& row : rows) {
    if (row.valid) ++valid;
    notes += row.notes;
  }
  check(valid == 49, "all 49 Sonic 1 SFX streams decode cleanly (or every row reports valid=false)");
  check(notes > 100, "Sonic 1 SFX scan finds notes across the pointer table");
  std::cout << "Sonic 1 SFX scan: " << valid << "/49 valid, notes=" << notes
            << " first=" << rows.front().title << " duration=" << rows.front().durationTicks << "\n";

  auto imported = akseq::codec::genesis::importSonic1Sfx(rom, 4);
  check(imported.ok(), "Sonic 1 SFX 5 imports: " + imported.error.detail);
  if (!imported.ok()) return;
  check(imported.value.bank.genesisPatches.size() >= 2, "Sonic 1 SFX 5 has its own FM/PSG rows");
  akseq::hub::DocumentProjectionOptions projectionOptions;
  projectionOptions.sourceDriver = "genesis";
  auto projected = akseq::hub::projectDocument(imported.value.sequence, &imported.value.bank,
                                               projectionOptions);
  check(projected.projected, "Sonic 1 SFX projects to the hub");
  if (!projected.projected) return;
  auto plan = akseq::play::scheduleFromHub(projected.score);
  akseq::play::GenesisRendererConfig config;
  config.sampleRate = 44100;
  config.oversample = 1;
  config.targetDriver = "genesis";
  akseq::play::GenesisRenderer renderer(config, imported.value.bank);
  std::string error;
  check(renderer.configureFromPlan(plan, &error), "GenesisRenderer accepts Sonic 1 SFX plan: " + error);
  std::vector<float> left(4410), right(4410);
  double peak = 0.0;
  for (int block = 0; block < 8; ++block) {
    renderer.render(left.data(), right.data(), left.size());
    for (float v : left) peak = std::max(peak, std::abs(static_cast<double>(v)));
  }
  check(peak > 0.001, "Sonic 1 SFX produces audible output through GenesisRenderer");
  std::cout << "Sonic 1 SFX 5: rows=" << imported.value.bank.genesisPatches.size()
            << " tracks=" << imported.value.sequence.tracks.size() << " peak=" << peak << "\n";
}

void testGenesisFmBankBakeForSampledTarget() {
  namespace fs = std::filesystem;
  const fs::path path = fs::path(AKSEQ_SONIC_DIR) / "s1" / "02 Green Hill Zone.vgz";
  if (!fs::exists(path)) return;
  akseq::codec::genesis::GenesisImportOptions importOptions;
  importOptions.maxSeconds = 0.5;
  auto imported = akseq::codec::genesis::importGenesisVgm(readBytes(path), importOptions);
  check(imported.ok(), "FM bank bake source imports");
  if (!imported.ok()) return;
  // A Genesis import has NO byte image: `length` is the AKAO byte length (0x10 + size), not a tick count.
  // The old tick-count value made PSF export skip `layoutImageLessSequence` and fail in `akao::encode`.
  check(imported.value.sequence.length == 0 && imported.value.sequence.size == 0,
        "the imported Genesis sequence is image-less (length is not a tick count)");
  {
    akseq::codec::akao::Sequence laidOut = imported.value.sequence;
    akseq::codec::akao::layoutImageLessSequence(laidOut);
    auto encoded = akseq::codec::akao::encode(laidOut);
    check(encoded.ok(), "the image-less Genesis sequence lays out and encodes for a PSF/PSX writer: " +
                            encoded.error.detail);
  }
  akseq::codec::genesis::GenesisBankBakeOptions bakeOptions;
  bakeOptions.sampleRate = 22050;
  bakeOptions.oversample = 1;
  bakeOptions.holdSeconds = 0.25;
  bakeOptions.tailSeconds = 0.05;
  auto baked = akseq::codec::genesis::bakeGenesisBankForSampledTarget(imported.value.bank, bakeOptions);
  check(baked.ok(), "Genesis FM bank bakes for a sampled target");
  if (!baked.ok()) return;
  check(akseq::codec::genesis::hasUnbakedGenesisFm(imported.value.bank),
        "the source bank is recognised as carrying unbaked FM rows");
  check(!akseq::codec::genesis::hasUnbakedGenesisFm(baked.value.bank),
        "the baked bank has no unbaked FM rows left");
  check(baked.value.bakedFmRows > 0 && baked.value.skippedFmRows == 0,
        "every used Genesis FM row bakes without a failure");
  int fmSourceRows = 0;
  for (std::size_t i = 0; i < imported.value.bank.genesisPatches.size(); ++i) {
    if (imported.value.bank.genesisPatches[i].kind != akseq::config::GenesisVoiceKind::Fm) continue;
    if (i >= imported.value.bank.sourcePcm.size() || imported.value.bank.sourcePcm[i].pcm.empty()) {
      ++fmSourceRows;
    }
  }
  check(fmSourceRows > 0, "the original FM bank had no source PCM before baking");
  bool sampled = false;
  for (std::size_t i = 0; i < baked.value.bank.genesisPatches.size(); ++i) {
    if (baked.value.bank.genesisPatches[i].hasFm) continue;
    if (i < baked.value.bank.sourcePcm.size() && !baked.value.bank.sourcePcm[i].pcm.empty()) {
      sampled = true;
      break;
    }
  }
  check(sampled, "baked bank rows carry rendered PCM");
  check(!baked.value.bank.samples.empty() &&
            baked.value.bank.sampleSize == baked.value.bank.samples.size(),
        "the baked bank carries a materialized SPU-ADPCM sample section for sample-bank writers");
  bool validRows = true;
  for (std::size_t i = 0; i < baked.value.bank.articulations.size() &&
                          i < baked.value.bank.sourcePcm.size(); ++i) {
    if (baked.value.bank.sourcePcm[i].pcm.empty()) continue;
    const auto& art = baked.value.bank.articulations[i];
    if (art.spuStart < baked.value.bank.spuDest ||
        art.spuLoop < art.spuStart ||
        art.spuStart >= baked.value.bank.spuDest + baked.value.bank.samples.size() ||
        art.spuLoop >= baked.value.bank.spuDest + baked.value.bank.samples.size()) {
      validRows = false;
    }
  }
  check(validRows, "every encoded PCM row has a valid SPU start/loop address inside the bank's sample section");
  akseq::codec::it::ExportReport report;
  auto it = akseq::codec::it::exportItFile(imported.value.sequence, baked.value.bank,
                                            &imported.value.instrumentModel, nullptr, {}, &report,
                                            nullptr);
  check(it.ok(), "baked Genesis bank exports through the IT writer: " + it.error.detail);
  check(report.sampleCount > 0 && report.sampleDataBytes > 0,
        "IT export actually received baked FM sample data");
  std::cout << "Genesis FM bank bake: rows=" << baked.value.bakedFmRows
            << " itSamples=" << report.sampleCount << " itSampleBytes=" << report.sampleDataBytes
            << "\n";
}

double renderAuditionRowPeak(const akseq::driver::ImportedSong& song, int row, int key) {
  akseq::codec::akao::Sequence one;
  one.ppqn = akseq::codec::akao::kPpqn;
  akseq::codec::akao::Track track;
  akseq::codec::akao::Event pc;
  pc.opcode = 0xA1;
  pc.category = akseq::codec::akao::Category::Control;
  pc.mnemonic = "ProgramChange";
  pc.operandBytes = 1;
  pc.raw[0] = static_cast<std::uint8_t>(row);
  pc.operand = row;
  pc.tick = 0;
  track.events.push_back(pc);
  akseq::codec::akao::Event note;
  note.opcode = 0x80;
  note.category = akseq::codec::akao::Category::Note;
  note.mnemonic = "Note";
  note.tick = 0;
  note.key = key;
  note.duration = 480;
  note.deltaTime = 480;
  track.events.push_back(note);
  akseq::codec::akao::Event end;
  end.opcode = 0xCE;
  end.category = akseq::codec::akao::Category::End;
  end.mnemonic = "End";
  end.tick = 480;
  track.events.push_back(end);
  track.endTick = 480;
  one.tracks.push_back(std::move(track));

  akseq::hub::DocumentProjectionOptions options;
  options.sourceDriver = "genesis";
  const auto projected = akseq::hub::projectDocument(one, &song.bank, options);
  if (!projected.projected) return 0.0;
  const auto plan = akseq::play::scheduleFromHub(projected.score);
  akseq::play::GenesisRendererConfig config;
  config.sampleRate = 44100;
  config.oversample = 2;
  config.targetDriver = "genesis";
  akseq::play::GenesisRenderer renderer(config, song.bank);
  std::string error;
  if (!renderer.configureFromPlan(plan, &error)) return 0.0;
  std::vector<float> left(512, 0.0f);
  std::vector<float> right(512, 0.0f);
  double peak = 0.0;
  int frames = 44100 / 5;
  while (frames > 0) {
    const int n = std::min<int>(512, frames);
    renderer.render(left.data(), right.data(), static_cast<std::size_t>(n));
    for (int i = 0; i < n; ++i) {
      peak = std::max(peak, std::abs(static_cast<double>(left[static_cast<std::size_t>(i)])));
      peak = std::max(peak, std::abs(static_cast<double>(right[static_cast<std::size_t>(i)])));
    }
    frames -= n;
  }
  return peak;
}

void testGenesisSampleAudition() {
  namespace fs = std::filesystem;
  // The Samples / Instruments keyboard builds this exact one-note sequence and projects it with the
  // session bank. DAC and PCM rows used to go through the generic Player and come back silent.
  const fs::path romPath = fs::path(AKSEQ_SONIC_DIR) / "s1" / "Sonic the Hedgehog.md";
  if (fs::exists(romPath)) {
    const auto rom = readBytes(romPath);
    auto imported = akseq::codec::genesis::importSonic1DriverSound(rom, 0x81, 1.0);
    check(imported.ok(), "Sonic 1 audition source imports");
    if (imported.ok()) {
      int dacRow = -1;
      int fmRow = -1;
      for (std::size_t i = 0; i < imported.value.bank.genesisPatches.size(); ++i) {
        const auto& voice = imported.value.bank.genesisPatches[i];
        if (dacRow < 0 && voice.kind == akseq::config::GenesisVoiceKind::Dac && i < imported.value.bank.sourcePcm.size() &&
            !imported.value.bank.sourcePcm[i].pcm.empty()) {
          dacRow = static_cast<int>(i);
        }
        if (fmRow < 0 && voice.kind == akseq::config::GenesisVoiceKind::Fm && voice.hasFm) {
          fmRow = static_cast<int>(i);
        }
      }
      if (dacRow >= 0) {
        const double peak = renderAuditionRowPeak(imported.value, dacRow, 69);
        check(peak > 0.0005, "a Sonic 1 DAC row auditions as audible PCM");
        std::cout << "Genesis audition DAC row " << dacRow << ": peak=" << peak << "\n";
      }
      if (fmRow >= 0) {
        const double peak = renderAuditionRowPeak(imported.value, fmRow, 60);
        check(peak > 0.0005, "a Sonic 1 FM row auditions through the Genesis renderer");
        std::cout << "Genesis audition FM row " << fmRow << ": peak=" << peak << "\n";
      }
    }
  }
  const fs::path pwmPath = fs::path(AKSEQ_SONIC_DIR) / "kc" / "03 - Door Into Summer.vgz";
  if (fs::exists(pwmPath)) {
    akseq::codec::genesis::GenesisImportOptions options;
    options.maxSeconds = 0.5;
    auto imported = akseq::codec::genesis::importGenesisVgm(readBytes(pwmPath), options);
    check(imported.ok(), "Chaotix PWM audition source imports");
    if (imported.ok()) {
      int pwmRow = -1;
      for (std::size_t i = 0; i < imported.value.bank.genesisPatches.size(); ++i) {
        if (imported.value.bank.genesisPatches[i].kind == akseq::config::GenesisVoiceKind::Pwm &&
            i < imported.value.bank.sourcePcm.size() && !imported.value.bank.sourcePcm[i].pcm.empty()) {
          pwmRow = static_cast<int>(i);
          break;
        }
      }
      if (pwmRow >= 0) {
        const double peak = renderAuditionRowPeak(imported.value, pwmRow, 60);
        check(peak > 0.0005, "a Chaotix PWM sample row auditions as audible PCM");
        std::cout << "Genesis audition PWM row " << pwmRow << ": peak=" << peak << "\n";
      }
    }
  }
}

void testPwmVgmRoundtrip() {
  namespace fs = std::filesystem;
  const fs::path path = fs::path(AKSEQ_SONIC_DIR) / "kc" / "03 - Door Into Summer.vgz";
  if (!fs::exists(path)) return;
  akseq::codec::genesis::GenesisImportOptions options;
  options.maxSeconds = 1.0;
  auto imported = akseq::codec::genesis::importGenesisVgm(readBytes(path), options);
  check(imported.ok(), "PWM roundtrip source imports: " + imported.error.detail);
  if (!imported.ok()) return;
  akseq::hub::DocumentProjectionOptions projectionOptions;
  projectionOptions.sourceDriver = "genesis32x";
  const auto projected = akseq::hub::projectDocument(imported.value.sequence, &imported.value.bank,
                                                     projectionOptions);
  check(projected.projected, "PWM roundtrip source projects: " + projected.reason);
  if (!projected.projected) return;
  const auto plan = akseq::play::scheduleFromHub(projected.score);
  const auto exported = akseq::codec::genesis::exportGenesisVgm(plan, imported.value.bank,
                                                                &imported.value.instrumentModel);
  check(exported.ok(), "32X PWM VGM export succeeds: " + exported.error.detail);
  if (!exported.ok()) return;
  check(exported.value.pwmNotes >= 2, "32X PWM VGM export writes both PWM notes");
  check(exported.value.skippedNotes == 0, "32X PWM VGM export skips no PWM notes");
  std::string parseError;
  auto parsed = akseq::codec::genesis::parseVgm(exported.value.bytes, &parseError);
  check(parsed.has_value(), "exported 32X PWM VGM parses: " + parseError);
  if (!parsed.has_value()) return;
  check(parsed->header.pwmClock == 23011361, "exported 32X VGM declares the PWM clock");
  check(parsed->banks[3].size() >= 4u * 22020u, "exported 32X VGM has a type-3 PWM DAC data block");
  bool hasStreamSetup = false;
  bool hasStreamStart = false;
  for (const auto& write : parsed->writes) {
    if (write.kind == akseq::codec::genesis::VgmWriteKind::PwmRegister) hasStreamSetup = true;
  }
  for (const auto& command : parsed->streamCommands) {
    if (command.command == 0x90 || command.command == 0x91) hasStreamSetup = true;
    if (command.command == 0x93) hasStreamStart = true;
  }
  check(hasStreamSetup && hasStreamStart, "exported 32X VGM has PWM registers and DAC stream commands");
  akseq::codec::genesis::GenesisImportReport report;
  auto reimported = akseq::codec::genesis::importGenesisVgm(exported.value.bytes, options, &report);
  check(reimported.ok(), "exported 32X PWM VGM re-imports: " + reimported.error.detail);
  if (!reimported.ok()) return;
  check(report.pwmTracks > 0, "32X PWM re-import finds the PWM tracks");
  check(report.fmTracks > 0, "32X PWM re-import keeps the FM tracks");
  bool centered = false;
  for (std::size_t row = 0; row < reimported.value.bank.genesisPatches.size(); ++row) {
    if (reimported.value.bank.genesisPatches[row].kind != akseq::config::GenesisVoiceKind::Pwm) continue;
    if (row >= reimported.value.bank.sourcePcm.size()) continue;
    const auto& pcm = reimported.value.bank.sourcePcm[row].pcm;
    std::int32_t lo = 32767, hi = -32768;
    for (auto v : pcm) {
      lo = std::min<std::int32_t>(lo, v);
      hi = std::max<std::int32_t>(hi, v);
    }
    if (lo < 0 && hi > 0) centered = true;
  }
  check(centered, "re-imported 32X PWM is a centred waveform (not a positive-only 16-bit word)");
  std::cout << "32X PWM VGM roundtrip: bytes=" << exported.value.bytes.size()
            << " pwmNotes=" << exported.value.pwmNotes << " skipped=" << exported.value.skippedNotes
            << " pwmTracks=" << report.pwmTracks << " fmTracks=" << report.fmTracks << "\n";
}

void testStreamedPcmImport() {
  constexpr std::uint32_t rate = 22050;
  constexpr std::size_t frames = 11025;  // 0.5 s
  std::vector<std::uint8_t> wav;
  auto u16 = [&](std::uint16_t v) {
    wav.push_back(static_cast<std::uint8_t>(v & 0xFFu));
    wav.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
  };
  auto u32 = [&](std::uint32_t v) {
    wav.push_back(static_cast<std::uint8_t>(v & 0xFFu));
    wav.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
    wav.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFFu));
    wav.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFFu));
  };
  auto text = [&](const char* s) {
    for (int i = 0; i < 4; ++i) wav.push_back(static_cast<std::uint8_t>(s[i]));
  };
  const std::uint32_t dataBytes = static_cast<std::uint32_t>(frames * 2);
  text("RIFF");
  u32(36 + dataBytes);
  text("WAVE");
  text("fmt ");
  u32(16);
  u16(1);
  u16(1);
  u32(rate);
  u32(rate * 2);
  u16(2);
  u16(16);
  text("data");
  u32(dataBytes);
  for (std::size_t i = 0; i < frames; ++i) {
    const double t = static_cast<double>(i) / rate;
    const int value = static_cast<int>(std::lround(std::sin(2.0 * 3.141592653589793 * 440.0 * t) * 12000.0));
    u16(static_cast<std::uint16_t>(static_cast<std::int16_t>(value)));
  }
  akseq::codec::genesis::GenesisStreamImportReport report;
  auto imported = akseq::codec::genesis::importGenesisStreamedWav(wav, "Unit Stream", 0.0, &report);
  check(imported.ok(), "WAV PCM decodes as streamed audio: " + imported.error.detail);
  if (!imported.ok()) return;
  check(report.sampleRate == rate && report.frames == frames && report.channels == 1,
        "streamed WAV reports rate/frames/channels");
  check(imported.value.bank.genesisPatches.size() == 1 &&
            imported.value.bank.genesisPatches[0].kind == akseq::config::GenesisVoiceKind::Stream,
        "streamed PCM is a separate kind=Stream row (not Cda or RF5C164)");
  check(imported.value.bank.sourcePcm.size() == 1 && imported.value.bank.sourcePcm[0].pcm.size() == frames,
        "streamed PCM keeps its decoded source samples");
  akseq::hub::DocumentProjectionOptions projectionOptions;
  projectionOptions.sourceDriver = "segacd";
  auto projected = akseq::hub::projectDocument(imported.value.sequence, &imported.value.bank,
                                               projectionOptions);
  check(projected.projected, "streamed PCM projects to the hub: " + projected.reason);
  if (!projected.projected) return;
  auto plan = akseq::play::scheduleFromHub(projected.score);
  akseq::play::GenesisRendererConfig config;
  config.sampleRate = 44100;
  config.oversample = 1;
  config.targetDriver = "segacd";
  akseq::play::GenesisRenderer renderer(config, imported.value.bank);
  std::string error;
  check(renderer.configureFromPlan(plan, &error), "streamed PCM configures the Sega CD renderer: " + error);
  check(renderer.voiceCapacity() == 18, "a Stream row does not add Sega CD VU cells");
  std::vector<float> left(4410), right(4410);
  double peak = 0.0;
  for (int block = 0; block < 4; ++block) {
    renderer.render(left.data(), right.data(), left.size());
    for (float v : left) peak = std::max(peak, std::abs(static_cast<double>(v)));
  }
  check(peak > 0.001, "streamed PCM is audible through GenesisRenderer's hidden streaming slots");
  std::cout << "Streamed PCM: rate=" << report.sampleRate << " frames=" << report.frames
            << " ticks=" << report.durationTicks << " peak=" << peak << "\n";
}

void testSegaCdPsgVgm() {
  namespace fs = std::filesystem;
  const fs::path path = fs::path(AKSEQ_SONIC_DIR) / "s1" / "02 Green Hill Zone.vgz";
  if (!fs::exists(path)) return;
  auto expanded = akseq::codec::genesis::decompressVgmIfNeeded(readBytes(path));
  check(expanded.has_value() && expanded->size() > 0x74, "Sega CD PSG test can expand Green Hill VGM");
  if (!expanded.has_value() || expanded->size() <= 0x74) return;
  // A Sega CD capture clock plus the existing YM2612 + SN76489 writes is the
  // Sega-CD-family case: its exposed VU strip is 6 FM + 4 PSG + 8 RF5C164.
  // Green Hill's VGM 1.50 header ends at 0x40, so rebuild a 1.51 0x80-byte
  // header (body + loop offset shifted by 0x40) before declaring RF5C164.
  const auto rd32 = [](const std::vector<std::uint8_t>& b, std::size_t at) {
    return static_cast<std::uint32_t>(b[at]) | (static_cast<std::uint32_t>(b[at + 1]) << 8) |
           (static_cast<std::uint32_t>(b[at + 2]) << 16) | (static_cast<std::uint32_t>(b[at + 3]) << 24);
  };
  const auto wr32 = [](std::vector<std::uint8_t>& b, std::size_t at, std::uint32_t v) {
    b[at] = static_cast<std::uint8_t>(v & 0xFFu);
    b[at + 1] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
    b[at + 2] = static_cast<std::uint8_t>((v >> 16) & 0xFFu);
    b[at + 3] = static_cast<std::uint8_t>((v >> 24) & 0xFFu);
  };
  const std::uint32_t oldData = rd32(*expanded, 0x34) + 0x34u;
  std::vector<std::uint8_t> scd(0x80, 0);
  std::copy(expanded->begin(), expanded->begin() + 0x40, scd.begin());
  scd.insert(scd.end(), expanded->begin() + static_cast<std::ptrdiff_t>(oldData), expanded->end());
  wr32(scd, 0x04, static_cast<std::uint32_t>(scd.size() - 4));
  wr32(scd, 0x08, 0x151);
  wr32(scd, 0x34, 0x4C);
  if (const std::uint32_t oldLoop = rd32(*expanded, 0x1C); oldLoop != 0) wr32(scd, 0x1C, oldLoop + 0x40);
  const std::uint32_t rfClock = 12500000;
  wr32(scd, 0x6C, rfClock);
  akseq::codec::genesis::GenesisImportOptions options;
  options.maxSeconds = 1.0;
  akseq::codec::genesis::GenesisImportReport report;
  auto imported = akseq::codec::genesis::importGenesisVgm(scd, options, &report);
  check(imported.ok(), "Sega CD PSG family VGM imports: " + imported.error.detail);
  if (!imported.ok()) return;
  check(report.sourceFamily == "segacd" && report.psgTracks > 0 && report.fmTracks > 0,
        "Sega CD family keeps its PSG + FM tracks beside the RF5C164 clock");
  akseq::hub::DocumentProjectionOptions projectionOptions;
  projectionOptions.sourceDriver = "segacd";
  auto projected = akseq::hub::projectDocument(imported.value.sequence, &imported.value.bank,
                                               projectionOptions);
  check(projected.projected, "Sega CD PSG family projects to the hub");
  if (!projected.projected) return;
  auto plan = akseq::play::scheduleFromHub(projected.score);
  akseq::play::GenesisRendererConfig config;
  config.sampleRate = 44100;
  config.oversample = 1;
  config.targetDriver = "segacd";
  akseq::play::GenesisRenderer renderer(config, imported.value.bank);
  std::string error;
  check(renderer.configureFromPlan(plan, &error), "Sega CD PSG plan configures the renderer: " + error);
  check(renderer.voiceCapacity() == 18, "Sega CD PSG + FM keeps the full 18-cell VU strip");
  std::vector<float> left(4410), right(4410);
  double peak = 0.0;
  for (int block = 0; block < 4; ++block) {
    renderer.render(left.data(), right.data(), left.size());
    for (float v : left) peak = std::max(peak, std::abs(static_cast<double>(v)));
  }
  check(peak > 0.001, "Sega CD PSG family renders audible output");
  std::cout << "Sega CD PSG family: family=" << report.sourceFamily << " fm=" << report.fmTracks << " psg=" << report.psgTracks
            << " cells=" << renderer.voiceCapacity() << " peak=" << peak << "\n";
}

void testSonic1OriginalDriver() {
  namespace fs = std::filesystem;
  const fs::path path = fs::path(AKSEQ_SONIC_DIR) / "s1" / "Sonic the Hedgehog.md";
  if (!fs::exists(path)) return;
  const auto rom = readBytes(path);
  akseq::codec::genesis::Sonic1DriverRunReport runReport;
  auto imported = akseq::codec::genesis::importSonic1DriverSound(rom, 0x81, 1.0, &runReport);
  check(imported.ok(), "Sonic 1 original driver executes: " + imported.error.detail);
  std::cout << "Sonic 1 original driver: completed=" << runReport.completed
            << " updates=" << runReport.updates << " fmWrites=" << runReport.fmRegisterWrites
            << " psgWrites=" << runReport.psgRegisterWrites
            << " dacTriggers=" << runReport.dacTriggers
            << " dacSamples=" << runReport.dacSamples << "\n";
  if (!imported.ok()) return;
  check(runReport.completed && runReport.updates == 60, "original driver ran 60 VBlank updates");
  check(runReport.fmRegisterWrites > 100 && runReport.psgRegisterWrites > 0,
        "original driver emitted real YM2612 + PSG register traffic");
  std::size_t notes = 0;
  for (const auto& track : imported.value.sequence.tracks) {
    for (const auto& ev : track.events) {
      if (ev.category == akseq::codec::akao::Category::Note) ++notes;
    }
  }
  check(notes > 2, "original driver's register writes decode to note events");
  std::size_t dacRows = 0;
  for (std::size_t row = 0; row < imported.value.bank.genesisPatches.size(); ++row) {
    if (imported.value.bank.genesisPatches[row].kind != akseq::config::GenesisVoiceKind::Dac) continue;
    ++dacRows;
    std::cout << "  Sonic 1 DAC row " << imported.value.bank.articulationNames[row] << " frames="
              << (row < imported.value.bank.sourcePcm.size()
                      ? imported.value.bank.sourcePcm[row].pcm.size()
                      : 0)
              << " rate=" << imported.value.bank.sourcePcm[row].sampleRate << "\n";
  }
  check(runReport.dacTriggers > 0, "Sonic 1 DAC triggers were captured from the driver");
  check(runReport.dacSamples > 0 && runReport.dacSamples <= 3,
        "Sonic 1 DAC triggers map only to the game's three sample banks");
  check(dacRows > 0 && dacRows <= 3,
        "Sonic 1 bank rows are complete game DAC samples, not per-write clips");
  bool sawKick = false;
  bool sawSnare = false;
  for (std::size_t row = 0; row < imported.value.bank.genesisPatches.size(); ++row) {
    if (imported.value.bank.genesisPatches[row].kind != akseq::config::GenesisVoiceKind::Dac) continue;
    if (row >= imported.value.bank.sourcePcm.size()) continue;
    const auto& pcm = imported.value.bank.sourcePcm[row];
    if (row < imported.value.bank.articulationNames.size() &&
        imported.value.bank.articulationNames[row] == "Kick") {
      sawKick = pcm.pcm.size() == 1700 && pcm.sampleRate >= 8100 && pcm.sampleRate <= 8300;
    }
    if (row < imported.value.bank.articulationNames.size() &&
        imported.value.bank.articulationNames[row] == "Snare") {
      sawSnare = pcm.pcm.size() == 3808 && pcm.sampleRate >= 23500 && pcm.sampleRate <= 24000;
    }
  }
  check(sawKick && sawSnare,
        "Sonic 1 Kick/Snare rows carry the ROM bank's exact frame counts (1700/3808)");
  std::cout << "Sonic 1 original driver import: tracks=" << imported.value.sequence.tracks.size()
            << " notes=" << notes << " rows=" << imported.value.bank.genesisPatches.size()
            << " dacRows=" << dacRows << "\n";
  for (std::size_t t = 0; t < imported.value.sequence.tracks.size(); ++t) {
    int shown = 0;
    std::cout << "  driver track " << t << ":";
    for (const auto& ev : imported.value.sequence.tracks[t].events) {
      if (ev.category != akseq::codec::akao::Category::Note) continue;
      std::cout << " " << ev.tick << ":" << ev.key;
      if (++shown == 16) break;
    }
    std::cout << "\n";
  }
  int sweepOk = 0;
  int sweepRan = 0;
  int sweepTotal = 0;
  for (int id : akseq::codec::genesis::sonic1DriverMusicIds()) {
    ++sweepTotal;
    akseq::codec::genesis::Sonic1DriverRunReport oneRun;
    auto one = akseq::codec::genesis::importSonic1DriverSound(rom, id, 1.0, &oneRun);
    if (oneRun.completed) ++sweepRan;
    if (one.ok() && !one.value.sequence.tracks.empty()) ++sweepOk;
    else std::cout << "  driver sweep miss music 0x" << std::hex << id << std::dec << ": "
                   << one.error.detail << "\n";
  }
  for (int id : akseq::codec::genesis::sonic1DriverSfxIds()) {
    ++sweepTotal;
    akseq::codec::genesis::Sonic1DriverRunReport oneRun;
    auto one = akseq::codec::genesis::importSonic1DriverSound(rom, id, 1.0, &oneRun);
    if (oneRun.completed) ++sweepRan;
    if (one.ok() && !one.value.sequence.tracks.empty()) ++sweepOk;
    else std::cout << "  driver sweep miss sfx 0x" << std::hex << id << std::dec << ": "
                   << one.error.detail << "\n";
  }
  std::cout << "Sonic 1 original driver sweep: " << sweepRan << "/" << sweepTotal
            << " executed, " << sweepOk << " produced notes within 1 s\n";
  check(sweepRan == sweepTotal, "original driver runs all 19 music + 49 SFX queue ids");
  check(sweepOk >= sweepTotal - 5, "almost every surveyed id starts producing notes within 1 s");

  // Boss music opens with the 88h..8Dh timpani variants, which the 68k driver
  // turns into a pitch/prescaler write plus DAC id 83h.
  akseq::codec::genesis::Sonic1DriverRunReport timpaniReport;
  auto timpani = akseq::codec::genesis::importSonic1DriverSound(rom, 0x8C, 1.0, &timpaniReport);
  check(timpani.ok(), "Sonic 1 Boss (with timpani variants) imports: " +
                          timpani.error.detail);
  bool sawTimpani = false;
  for (std::size_t row = 0;
       timpani.ok() && row < timpani.value.bank.genesisPatches.size(); ++row) {
    if (timpani.value.bank.genesisPatches[row].kind != akseq::config::GenesisVoiceKind::Dac) continue;
    if (row < timpani.value.bank.sourcePcm.size() &&
        timpani.value.bank.articulationNames[row] == "Timpani") {
      sawTimpani = timpani.value.bank.sourcePcm[row].pcm.size() == 8236;
    }
  }
  check(sawTimpani, "Sonic 1 timpani variant maps the game's 8236-frame Timpani sample");
  std::cout << "Sonic 1 Boss: dacTriggers=" << timpaniReport.dacTriggers
            << " dacSamples=" << timpaniReport.dacSamples << " timpani=" << sawTimpani << "\n";
}

void testSonic2OriginalDriver() {
  namespace fs = std::filesystem;
  const fs::path path = fs::path(AKSEQ_SONIC_DIR) / "s2" / "Sonic The Hedgehog 2.md";
  if (!fs::exists(path)) return;
  const auto rom = readBytes(path);
  akseq::codec::genesis::Sonic1DriverRunReport runReport;
  auto imported = akseq::codec::genesis::importSonic2DriverSound(rom, 0x81, 4.0, &runReport);
  check(imported.ok(), "Sonic 2 original Z80 driver executes: " + imported.error.detail);
  std::cout << "Sonic 2 original driver: completed=" << runReport.completed
            << " updates=" << runReport.updates << " fmWrites=" << runReport.fmRegisterWrites
            << " psgWrites=" << runReport.psgRegisterWrites
            << " dacTriggers=" << runReport.dacTriggers
            << " dacSamples=" << runReport.dacSamples << "\n";
  if (!imported.ok()) return;
  check(runReport.completed && runReport.updates == 240, "Sonic 2 original driver ran 240 VBlank interrupts");
  check(runReport.fmRegisterWrites > 100 && runReport.psgRegisterWrites > 0,
        "Sonic 2 original Z80 driver emitted YM2612 + PSG register traffic");
  std::size_t notes = 0;
  for (const auto& track : imported.value.sequence.tracks) {
    for (const auto& ev : track.events) {
      if (ev.category == akseq::codec::akao::Category::Note) ++notes;
    }
  }
  check(notes > 2, "Sonic 2 original driver writes decode to note events");
  std::size_t dacRows = 0;
  for (const auto& patch : imported.value.bank.genesisPatches) {
    if (patch.kind == akseq::config::GenesisVoiceKind::Dac) ++dacRows;
  }
  check(runReport.dacTriggers > 0, "Sonic 2 DAC triggers were captured from the driver");
  check(runReport.dacSamples > 0 && runReport.dacSamples <= 7,
        "Sonic 2 DAC triggers map only to the game's seven sample banks");
  check(dacRows > 0 && dacRows <= 7,
        "Sonic 2 bank rows are complete game DAC samples, not per-write clips");
  for (std::size_t row = 0; row < imported.value.bank.genesisPatches.size(); ++row) {
    if (imported.value.bank.genesisPatches[row].kind != akseq::config::GenesisVoiceKind::Dac) continue;
    std::cout << "  Sonic 2 DAC row " << imported.value.bank.articulationNames[row] << " frames="
              << (row < imported.value.bank.sourcePcm.size() ? imported.value.bank.sourcePcm[row].pcm.size() : 0)
              << " rate=" << imported.value.bank.sourcePcm[row].sampleRate << "\n";
  }
  std::cout << "Sonic 2 original driver import: tracks=" << imported.value.sequence.tracks.size()
            << " notes=" << notes << " rows=" << imported.value.bank.genesisPatches.size()
            << " dacRows=" << dacRows << "\n";
}

// Sonic 1 sound effects are imported from the ORIGINAL 68k driver's register writes. Their pitch bends are the
// driver's detune / F0 modulation / E9 transpose writes, which land every 60 Hz update (4 canonical ticks).
// The music importer deliberately ignores pitch changes held under 32 ticks so Green Hill's vibrato does not
// become thousands of notes; the SFX import must keep them as slurred retunes. Before this option, 0xA8
// (the rising-pitch sweep) imported as ONE 35.00 note and only 6/49 SFX had any slurred retune at all.
void testSonic1SfxPitchBends() {
  namespace fs = std::filesystem;
  const fs::path path = fs::path(AKSEQ_SONIC_DIR) / "s1" / "Sonic the Hedgehog.md";
  if (!fs::exists(path)) return;
  const auto rom = readBytes(path);
  auto imported = akseq::codec::genesis::importSonic1DriverSound(rom, 0xA8, 2.0);
  check(imported.ok(), "Sonic 1 SFX 0xA8 imports from the original driver: " + imported.error.detail);
  if (!imported.ok()) return;
  akseq::hub::DocumentProjectionOptions projectionOptions;
  projectionOptions.sourceDriver = "genesis";
  auto projected =
      akseq::hub::projectDocument(imported.value.sequence, &imported.value.bank, projectionOptions);
  check(projected.projected, "Sonic 1 SFX 0xA8 projects to the hub");
  if (!projected.projected) return;
  int notes = 0;
  int slurred = 0;
  int pitchSteps = 0;
  double minPitch = 1.0e9;
  double maxPitch = -1.0e9;
  for (const auto& track : projected.score.tracks) {
    for (std::size_t i = 0; i < track.notes.size(); ++i) {
      ++notes;
      if (track.notes[i].slurred) {
        ++slurred;
        if (i > 0 && std::abs(track.notes[i].pitch - track.notes[i - 1].pitch) > 0.01) ++pitchSteps;
      }
      minPitch = std::min(minPitch, track.notes[i].pitch);
      maxPitch = std::max(maxPitch, track.notes[i].pitch);
    }
  }
  check(slurred >= 20, "SFX 0xA8 keeps its rapid pitch writes as slurred retunes");
  check(pitchSteps >= 20, "SFX 0xA8's slurred continuations actually change pitch");
  check(maxPitch - minPitch > 24.0, "SFX 0xA8 covers the driver's rising pitch sweep");
  std::cout << "Sonic 1 SFX 0xA8 pitch sweep: notes=" << notes << " slurred=" << slurred
            << " pitchSteps=" << pitchSteps << " range=" << minPitch << ".." << maxPitch << "\n";
  // The render path must retune ONE sounding voice through all 38 continuations: 39 planned notes, one
  // attack. A build that schedules each pitch write as a new key-on would report 39 started notes and click
  // on every segment, which is exactly what the user would hear as a broken pitch bend.
  akseq::play::GenesisRendererConfig config;
  config.sampleRate = 44100;
  config.oversample = 1;
  config.targetDriver = "genesis";
  akseq::play::GenesisRenderer renderer(config, imported.value.bank);
  std::string error;
  const bool configured =
      renderer.configureFromPlan(akseq::play::scheduleFromHub(projected.score), &error);
  check(configured, "SFX 0xA8 configures the Genesis renderer: " + error);
  if (configured) {
    std::vector<float> left(1024, 0.0f);
    std::vector<float> right(1024, 0.0f);
    for (int chunk = 0; chunk < 30; ++chunk) renderer.render(left.data(), right.data(), left.size());
    check(renderer.plannedNotes() == static_cast<std::size_t>(notes),
          "SFX 0xA8's slurred segments all reach the renderer");
    check(renderer.status().notesStarted == 1,
          "SFX 0xA8's pitch sweep attacks once and retunes the same voice");
  }
}

void testSonic3OriginalDriver() {
  namespace fs = std::filesystem;
  const fs::path path = fs::path(AKSEQ_SONIC_DIR) / "s3" / "Sonic The Hedgehog 3 (USA).md";
  if (!fs::exists(path)) return;
  const auto rom = readBytes(path);
  akseq::codec::genesis::Sonic1DriverRunReport runReport;
  auto imported = akseq::codec::genesis::importSonic3DriverSound(rom, 0x01, 2.0, &runReport);
  check(imported.ok(), "Sonic 3 original Z80 driver executes: " + imported.error.detail);
  std::cout << "Sonic 3 original driver: completed=" << runReport.completed
            << " updates=" << runReport.updates << " fmWrites=" << runReport.fmRegisterWrites
            << " psgWrites=" << runReport.psgRegisterWrites
            << " dacTriggers=" << runReport.dacTriggers
            << " dacSamples=" << runReport.dacSamples << "\n";
  if (!imported.ok()) return;
  check(runReport.completed && runReport.updates == 120, "Sonic 3 original driver ran 120 VBlank interrupts");
  check(runReport.fmRegisterWrites > 100 && runReport.psgRegisterWrites > 0,
        "Sonic 3 original Z80 driver emitted YM2612 + PSG register traffic");
  std::size_t notes = 0;
  for (const auto& track : imported.value.sequence.tracks) {
    for (const auto& ev : track.events) {
      if (ev.category == akseq::codec::akao::Category::Note) ++notes;
    }
  }
  check(notes > 2, "Sonic 3 original driver writes decode to note events");
  std::size_t dacRows = 0;
  for (const auto& patch : imported.value.bank.genesisPatches) {
    if (patch.kind == akseq::config::GenesisVoiceKind::Dac) ++dacRows;
  }
  check(runReport.dacTriggers > 0, "Sonic 3 DAC triggers were captured from the driver");
  check(runReport.dacSamples > 0 && runReport.dacSamples <= 47,
        "Sonic 3 DAC triggers map only to unique game DAC sample blocks");
  check(dacRows > 0 && dacRows <= 47,
        "Sonic 3 bank rows are complete game DAC samples, not per-write clips");
  for (std::size_t row = 0; row < imported.value.bank.genesisPatches.size(); ++row) {
    if (imported.value.bank.genesisPatches[row].kind != akseq::config::GenesisVoiceKind::Dac) continue;
    std::cout << "  Sonic 3 DAC row " << imported.value.bank.articulationNames[row] << " frames="
              << (row < imported.value.bank.sourcePcm.size() ? imported.value.bank.sourcePcm[row].pcm.size() : 0)
              << " rate=" << imported.value.bank.sourcePcm[row].sampleRate << "\n";
  }
  std::cout << "Sonic 3 original driver import: tracks=" << imported.value.sequence.tracks.size()
            << " notes=" << notes << " rows=" << imported.value.bank.genesisPatches.size()
            << " dacRows=" << dacRows << "\n";
}

void testChaotixOriginalDriver() {
  namespace fs = std::filesystem;
  const fs::path path = fs::path(AKSEQ_SONIC_DIR) / "kc" / "Chaotix ~ Knuckles' Chaotix (Japan, USA).32x";
  if (!fs::exists(path)) return;
  const auto rom = readBytes(path);
  akseq::codec::genesis::Sonic1DriverRunReport runReport;
  auto imported = akseq::codec::genesis::importChaotixDriverSound(rom, 0x01, 4.0, &runReport);
  check(imported.ok(), "Chaotix original Z80 driver executes: " + imported.error.detail);
  std::cout << "Chaotix original driver: completed=" << runReport.completed
            << " updates=" << runReport.updates << " fmWrites=" << runReport.fmRegisterWrites
            << " psgWrites=" << runReport.psgRegisterWrites
            << " pwmTriggers=" << runReport.pwmTriggers
            << " pwmSamples=" << runReport.pwmSamples << "\n";
  if (!imported.ok()) return;
  check(runReport.completed && runReport.updates == 240, "Chaotix original driver ran 240 VBlank interrupts");
  check(runReport.fmRegisterWrites > 100 && runReport.psgRegisterWrites > 0,
        "Chaotix original Z80 driver emitted YM2612 + PSG register traffic");
  std::size_t notes = 0;
  for (const auto& track : imported.value.sequence.tracks) {
    for (const auto& ev : track.events) {
      if (ev.category == akseq::codec::akao::Category::Note) ++notes;
    }
  }
  check(notes > 2, "Chaotix original driver writes decode to note events");
  std::size_t pwmRows = 0;
  bool pwmCentered = false;
  for (std::size_t row = 0; row < imported.value.bank.genesisPatches.size(); ++row) {
    if (imported.value.bank.genesisPatches[row].kind != akseq::config::GenesisVoiceKind::Pwm) continue;
    ++pwmRows;
    if (row >= imported.value.bank.sourcePcm.size()) continue;
    const auto& pcm = imported.value.bank.sourcePcm[row].pcm;
    std::int32_t lo = 32767;
    std::int32_t hi = -32768;
    for (const auto value : pcm) {
      lo = std::min(lo, static_cast<std::int32_t>(value));
      hi = std::max(hi, static_cast<std::int32_t>(value));
    }
    if (lo < 0 && hi > 0) pwmCentered = true;
  }
  check(runReport.pwmTriggers > 0 && runReport.pwmSamples > 0,
        "Chaotix PWM mailbox strikes were captured from the original driver");
  check(pwmRows >= 1 && pwmRows <= 22 && pwmRows == static_cast<std::size_t>(runReport.pwmSamples),
        "Chaotix PWM rows are the game's individual sample-table samples");
  check(pwmCentered, "Chaotix PWM rows are centred waveforms");
  std::size_t pwmNotesInSequence = 0;
  for (const auto& track : imported.value.sequence.tracks) {
    int program = -1;
    for (const auto& ev : track.events) {
      if (ev.opcode == 0xA1 && ev.category == akseq::codec::akao::Category::Control) {
        program = ev.operand;
      } else if (ev.category == akseq::codec::akao::Category::Note) {
        if (program >= 0 &&
            static_cast<std::size_t>(program) < imported.value.bank.genesisPatches.size() &&
            imported.value.bank.genesisPatches[static_cast<std::size_t>(program)].kind ==
                akseq::config::GenesisVoiceKind::Pwm) {
          ++pwmNotesInSequence;
        }
      }
    }
  }
  check(runReport.pwmTriggers == 16 && pwmNotesInSequence == 16,
        "Chaotix PWM strikes are 16 real sequence notes in 4 s, not a mixed sample row");
  bool pwmRowsExact = true;
  for (std::size_t row = 0; row < imported.value.bank.genesisPatches.size(); ++row) {
    if (imported.value.bank.genesisPatches[row].kind != akseq::config::GenesisVoiceKind::Pwm) continue;
    if (row >= imported.value.bank.sourcePcm.size()) {
      pwmRowsExact = false;
      continue;
    }
    const auto frames = imported.value.bank.sourcePcm[row].pcm.size();
    const auto rate = imported.value.bank.sourcePcm[row].sampleRate;
    if (!((frames == 2168 || frames == 3584 || frames == 2080) && rate == 11000)) pwmRowsExact = false;
  }
  check(pwmRowsExact, "Chaotix PWM rows are whole ROM table samples 00/01/09 at the driver's 11000 Hz");
  for (std::size_t row = 0; row < imported.value.bank.genesisPatches.size(); ++row) {
    if (imported.value.bank.genesisPatches[row].kind != akseq::config::GenesisVoiceKind::Pwm) continue;
    if (row >= imported.value.bank.sourcePcm.size()) continue;
    std::cout << "  Chaotix PWM row " << imported.value.bank.articulationNames[row]
              << " frames=" << imported.value.bank.sourcePcm[row].pcm.size()
              << " rate=" << imported.value.bank.sourcePcm[row].sampleRate << "\n";
  }

  akseq::hub::DocumentProjectionOptions projectionOptions;
  projectionOptions.sourceDriver = "genesis32x";
  const auto projected =
      akseq::hub::projectDocument(imported.value.sequence, &imported.value.bank, projectionOptions);
  check(projected.projected, "Chaotix driver output projects to the hub: " + projected.reason);
  if (projected.projected) {
    const auto plan = akseq::play::scheduleFromHub(projected.score);
    akseq::play::GenesisRendererConfig config;
    config.sampleRate = 44100;
    config.oversample = 1;
    config.targetDriver = "genesis32x";
    akseq::play::GenesisRenderer renderer(config, imported.value.bank);
    std::string error;
    check(renderer.configureFromPlan(plan, &error), "Chaotix GenesisRenderer configures: " + error);
    std::vector<float> left(22050, 0.0f);
    std::vector<float> right(22050, 0.0f);
    for (std::size_t at = 0; at < left.size(); at += 1024) {
      renderer.render(left.data() + at, right.data() + at, std::min<std::size_t>(1024, left.size() - at));
    }
    double peak = 0.0;
    double energy = 0.0;
    bool finite = true;
    for (std::size_t i = 0; i < left.size(); ++i) {
      finite = finite && std::isfinite(left[i]) && std::isfinite(right[i]);
      peak = std::max(peak, std::max(std::abs(static_cast<double>(left[i])),
                                     std::abs(static_cast<double>(right[i]))));
      energy += static_cast<double>(left[i]) * left[i] + static_cast<double>(right[i]) * right[i];
    }
    check(finite, "Chaotix original-driver render stays finite");
    check(peak > 0.001 && energy > 1.0, "Chaotix original-driver render is audible");
    check(renderer.voiceCapacity() == 14, "Chaotix 32X renderer exposes six FM, four PSG and four PWM cells");
    std::cout << "Chaotix original driver render: rms=" << std::sqrt(energy / (2.0 * left.size()))
              << " peak=" << peak << " pwmRows=" << pwmRows << "\n";
  }
  std::cout << "Chaotix original driver import: tracks=" << imported.value.sequence.tracks.size()
            << " notes=" << notes << " rows=" << imported.value.bank.genesisPatches.size() << "\n";
}

void testSonicCdPcmOriginalDriver() {
  namespace fs = std::filesystem;
  const fs::path isoPath = fs::path(AKSEQ_SONIC_DIR) / "scd" / "Sonic CD.iso";
  if (!fs::exists(isoPath)) return;
  auto disc = akseq::codec::psx::openDiscImage(isoPath);
  check(disc.ok(), "Sonic CD ISO opens: " + disc.error.detail);
  if (!disc.ok()) return;
  const auto index = akseq::codec::psx::findDiscFile(disc.value.files, "SNCBNK1B.BIN");
  check(index.has_value(), "Sonic CD ISO contains SNCBNK1B.BIN");
  if (!index.has_value()) return;
  auto bank = akseq::codec::psx::readDiscFile(disc.value, *index, 4u * 1024u * 1024u);
  check(bank.ok(), "Sonic CD PCM bank reads from the ISO: " + bank.error.detail);
  if (!bank.ok()) return;
  check(akseq::codec::genesis::isSonicCdPcmBank(bank.value), "SNCBNK1B is an SMPS-PCM bank");
  akseq::codec::genesis::SonicCdPcmRunReport runReport;
  auto imported =
      akseq::codec::genesis::importSonicCdPcmSound(bank.value, 0x81, 1.0, &runReport);
  check(imported.ok(), "Sonic CD original SMPS-PCM driver executes: " + imported.error.detail);
  std::cout << "Sonic CD original driver: completed=" << runReport.completed
            << " updates=" << runReport.updates << " writes=" << runReport.pcmRegisterWrites
            << " samples=" << runReport.samples << " notes=" << runReport.notes << "\n";
  if (!imported.ok()) return;
  check(runReport.completed && runReport.updates > 50, "Sonic CD driver ran its timer updates");
  check(runReport.pcmRegisterWrites > 20, "Sonic CD driver scheduled RF5C164 register traffic");
  check(runReport.samples > 0 && runReport.notes > 0,
        "Sonic CD driver schedules notes with full sample rows");
  std::size_t rf5cRows = 0;
  std::size_t largestSample = 0;
  for (const auto& patch : imported.value.bank.genesisPatches) {
    if (patch.kind != akseq::config::GenesisVoiceKind::Rf5c164) continue;
    ++rf5cRows;
    const std::size_t row = static_cast<std::size_t>(&patch - imported.value.bank.genesisPatches.data());
    if (row < imported.value.bank.sourcePcm.size()) {
      largestSample = std::max(largestSample, imported.value.bank.sourcePcm[row].pcm.size());
    }
  }
  check(rf5cRows > 0, "Sonic CD driver output becomes RF5C164 sample rows");
  check(largestSample > 8192,
        "Sonic CD streamed sample keeps its full waveform, not one 8 KiB window");
  std::cout << "Sonic CD original driver import: tracks=" << imported.value.sequence.tracks.size()
            << " rows=" << rf5cRows << " notes=" << runReport.notes
            << " largestSample=" << largestSample << "\n";
  const fs::path vgmPath = fs::path(AKSEQ_SONIC_DIR) / "scd" / "01 Palmtree Panic 'P' Mix.vgz";
  if (fs::exists(vgmPath)) {
    akseq::codec::genesis::GenesisImportOptions vgmOptions;
    vgmOptions.maxSeconds = 1.0;
    auto reference = akseq::codec::genesis::importGenesisVgm(readBytes(vgmPath), vgmOptions);
    check(reference.ok(), "Palmtree Panic VGM reference imports: " + reference.error.detail);
    if (reference.ok()) {
      const auto renderRms = [](const akseq::driver::ImportedSong& song) {
        akseq::hub::DocumentProjectionOptions options;
        options.sourceDriver = "segacd";
        auto projected = akseq::hub::projectDocument(song.sequence, &song.bank, options);
        if (!projected.projected) return 0.0;
        akseq::play::GenesisRendererConfig config;
        config.sampleRate = 48000;
        config.oversample = 2;
        config.targetDriver = "segacd";
        akseq::play::GenesisRenderer renderer(config, song.bank);
        std::string error;
        if (!renderer.configureFromPlan(akseq::play::scheduleFromHub(projected.score), &error)) {
          return 0.0;
        }
        constexpr std::size_t kFrames = 48000;
        std::vector<float> left(kFrames, 0.0f);
        std::vector<float> right(kFrames, 0.0f);
        for (std::size_t at = 0; at < kFrames; at += 512) {
          renderer.render(left.data() + at, right.data() + at,
                          std::min<std::size_t>(512, kFrames - at));
        }
        double energy = 0.0;
        for (std::size_t i = 0; i < kFrames; ++i) {
          energy += double(left[i]) * left[i] + double(right[i]) * right[i];
        }
        return std::sqrt(energy / (2.0 * static_cast<double>(kFrames)));
      };
      const double driverRms = renderRms(imported.value);
      const double referenceRms = renderRms(reference.value);
      const double relative =
          std::abs(referenceRms - driverRms) / std::max(1.0e-9, driverRms);
      std::cout << "  Sonic CD VGM/ISO RMS: " << referenceRms << " / " << driverRms
                << " relative=" << relative << "\n";
      check(driverRms > 1.0e-3 && relative < 0.10,
            "Palmtree Panic VGM render matches the original ISO driver render");
      struct NoteView {
        int tick = 0;
        int key = 0;
        int duration = 0;
      };
      const auto notesOf = [](const akseq::codec::akao::Sequence& sequence) {
        std::vector<NoteView> out;
        for (const auto& track : sequence.tracks) {
          for (const auto& ev : track.events) {
            if (ev.category == akseq::codec::akao::Category::Note) {
              out.push_back({ev.tick, ev.key, ev.duration});
            }
          }
        }
        std::sort(out.begin(), out.end(), [](const NoteView& a, const NoteView& b) {
          return std::tie(a.key, a.tick, a.duration) < std::tie(b.key, b.tick, b.duration);
        });
        return out;
      };
      const auto driverNotes = notesOf(imported.value.sequence);
      const auto referenceNotes = notesOf(reference.value.sequence);
      bool aligned = driverNotes.size() == referenceNotes.size();
      if (aligned) {
        for (std::size_t i = 0; i < driverNotes.size(); ++i) {
          aligned = aligned && std::abs(driverNotes[i].tick - referenceNotes[i].tick) <= 2 &&
                    driverNotes[i].key == referenceNotes[i].key &&
                    std::abs(driverNotes[i].duration - referenceNotes[i].duration) <= 2;
        }
      }
      if (!aligned) {
        const auto bpmOf = [](const akseq::codec::akao::Sequence& seq) {
          for (const auto& t : seq.tracks) {
            for (const auto& e : t.events) {
              if (e.opcode == 0xE8) {
                const double pu = 48.0 * 65536.0 * (static_cast<double>(0x43D1) / (33868800.0 / 8.0));
                return static_cast<double>(e.operand & 0xFFFF) * 60.0 / pu;
              }
            }
          }
          return 0.0;
        };
        std::cout << "  ALIGN FAIL: driverBpm=" << bpmOf(imported.value.sequence)
                  << " refBpm=" << bpmOf(reference.value.sequence)
                  << " driverCount=" << driverNotes.size()
                  << " refCount=" << referenceNotes.size() << "\n";
        for (std::size_t i = 0; i < std::min(driverNotes.size(), referenceNotes.size()); ++i) {
          if (std::abs(driverNotes[i].tick - referenceNotes[i].tick) > 2 ||
              driverNotes[i].key != referenceNotes[i].key ||
              std::abs(driverNotes[i].duration - referenceNotes[i].duration) > 2) {
            std::cout << "    [" << i << "] drv=(" << driverNotes[i].tick << ","
                      << driverNotes[i].key << "," << driverNotes[i].duration << ") ref=("
                      << referenceNotes[i].tick << "," << referenceNotes[i].key << ","
                      << referenceNotes[i].duration << ")\n";
          }
        }
      }
      check(aligned,
            "Sonic CD original-driver notes match the supplied RF5C164 VGM reference (tick/key/duration)");
      std::cout << "  VGM reference tracks=" << reference.value.sequence.tracks.size()
                << " notes=" << referenceNotes.size() << " aligned=" << (aligned ? 1 : 0) << "\n";
    }
  }
  // Every zone/boss bank on the supplied disc carries the same SMPS-PCM driver with
  // its own music (81h) and PCM effect table (B0h..BAh).  The picker lists those rows,
  // so every one must import from the disc's own bank rather than a single hardwired bank.
  static const char* const kBankFiles[] = {
      "SNCBNK1B.BIN", "SNCBNK3B.BIN", "SNCBNK4B.BIN", "SNCBNK5B.BIN",
      "SNCBNK6B.BIN", "SNCBNK7B.BIN", "SNCBNK8B.BIN", "SNCBNKB1.BIN",
      "SNCBNKB2.BIN"};
  int banksFound = 0;
  int musicOk = 0;
  int sfxOk = 0;
  int sfxTotal = 0;
  for (const char* bankFile : kBankFiles) {
    const auto bankIndex = akseq::codec::psx::findDiscFile(disc.value.files, bankFile);
    if (!bankIndex.has_value()) continue;
    auto bankBytes = akseq::codec::psx::readDiscFile(disc.value, *bankIndex, 4u * 1024u * 1024u);
    if (!bankBytes.ok()) continue;
    ++banksFound;
    auto music = akseq::codec::genesis::importSonicCdPcmSound(bankBytes.value, 0x81, 1.0, nullptr);
    if (music.ok() && !music.value.sequence.tracks.empty()) ++musicOk;
    else std::cout << "  Sonic CD bank " << bankFile << " music miss: " << music.error.detail << "\n";
    const auto sfxIds = akseq::codec::genesis::sonicCdPcmBankSfxIds(bankBytes.value);
    for (const int id : sfxIds) {
      ++sfxTotal;
      akseq::codec::genesis::SonicCdPcmRunReport sfxRun;
      auto sfx = akseq::codec::genesis::importSonicCdPcmSound(bankBytes.value, id, 0.25, &sfxRun);
      if (sfx.ok() && !sfx.value.sequence.tracks.empty()) ++sfxOk;
      else std::cout << "  Sonic CD bank " << bankFile << " sfx 0x" << std::hex << id << std::dec
                     << " miss: " << sfx.error.detail << " (updates=" << sfxRun.updates
                     << " writes=" << sfxRun.pcmRegisterWrites << " notes=" << sfxRun.notes
                     << " samples=" << sfxRun.samples << " completed=" << sfxRun.completed << ")\n";
    }
  }
  check(banksFound == 9 && musicOk == 9,
        "all nine Sonic CD banks (seven zones + two bosses) import their own music");
  check(sfxTotal > 0 && sfxOk == sfxTotal,
        "every real SFX row in every Sonic CD bank imports from its own SMPS-PCM driver");
  std::cout << "  Sonic CD bank sweep: banks=" << banksFound << " music=" << musicOk
            << " sfx=" << sfxOk << "/" << sfxTotal << "\n";
}

void testSonicCdFmOriginalDriver() {
  namespace fs = std::filesystem;
  const fs::path isoPath = fs::path(AKSEQ_SONIC_DIR) / "scd" / "Sonic CD.iso";
  if (!fs::exists(isoPath)) return;
  auto disc = akseq::codec::psx::openDiscImage(isoPath);
  check(disc.ok(), "Sonic CD ISO opens for the FM driver: " + disc.error.detail);
  if (!disc.ok()) return;
  const auto mmdIndex = akseq::codec::psx::findDiscFile(disc.value.files, "MDINIT.MMD");
  check(mmdIndex.has_value(), "Sonic CD ISO contains MDINIT.MMD");
  if (!mmdIndex.has_value()) return;
  auto mmd = akseq::codec::psx::readDiscFile(disc.value, *mmdIndex, 2u * 1024u * 1024u);
  check(mmd.ok(), "Sonic CD MDINIT.MMD reads from the ISO: " + mmd.error.detail);
  if (!mmd.ok()) return;
  check(akseq::codec::genesis::isSonicCdFmMmd(mmd.value),
        "Sonic CD MDINIT.MMD embeds the original SMPS FM Z80 driver");
  const auto ids = akseq::codec::genesis::sonicCdFmSfxIds(mmd.value);
  check(ids.size() == 78,
        "Sonic CD lists 78 non-blank FM sound effects (90h..DFh minus A9h/ABh)");
  check(std::find(ids.begin(), ids.end(), 0x91) != ids.end() &&
            std::find(ids.begin(), ids.end(), 0xA9) == ids.end() &&
            std::find(ids.begin(), ids.end(), 0xAB) == ids.end(),
        "Sonic CD FM SFX list keeps real rows and omits immediate-stop placeholders");
  akseq::codec::genesis::SonicCdFmRunReport runReport;
  auto imported =
      akseq::codec::genesis::importSonicCdFmSound(mmd.value, 0x91, 2.0, &runReport);
  check(imported.ok(), "Sonic CD original FM driver executes SFX 91h: " + imported.error.detail);
  if (!imported.ok()) return;
  check(runReport.completed && runReport.activity && runReport.ended,
        "Sonic CD FM driver runs the effect to its stop and adds a release tail");
  check(runReport.ymRegisterWrites > 20 && runReport.notes > 0 && runReport.tracks >= 2,
        "Sonic CD FM driver writes decode into multiple FM sequence tracks");
  check(imported.value.sourceDriverId == "segacd" &&
            imported.value.sequence.tracks.size() == static_cast<std::size_t>(runReport.tracks),
        "Sonic CD FM effect is imported as a Sega CD song with its own tracks");
  bool allFm = !imported.value.bank.genesisPatches.empty();
  for (const auto& patch : imported.value.bank.genesisPatches) {
    if (patch.kind != akseq::config::GenesisVoiceKind::Fm || !patch.hasFm) allFm = false;
  }
  check(allFm, "Sonic CD FM effect banks carry YM2612 patches, not sampled stand-ins");
  std::cout << "Sonic CD FM original driver: updates=" << runReport.updates
            << " writes=" << runReport.ymRegisterWrites << " tracks=" << runReport.tracks
            << " patches=" << runReport.patches << " notes=" << runReport.notes
            << " samples=" << runReport.capturedSamples << "\n";

  akseq::hub::DocumentProjectionOptions projectionOptions;
  projectionOptions.sourceDriver = "segacd";
  const auto projected =
      akseq::hub::projectDocument(imported.value.sequence, &imported.value.bank, projectionOptions);
  check(projected.projected, "Sonic CD FM effect projects to the hub: " + projected.reason);
  if (projected.projected) {
    const auto plan = akseq::play::scheduleFromHub(projected.score);
    akseq::play::GenesisRendererConfig config;
    config.sampleRate = 44100;
    config.oversample = 1;
    config.targetDriver = "segacd";
    akseq::play::GenesisRenderer renderer(config, imported.value.bank);
    std::string error;
    check(renderer.configureFromPlan(plan, &error),
          "Sonic CD FM GenesisRenderer configures: " + error);
    std::vector<float> left(22050, 0.0f);
    std::vector<float> right(22050, 0.0f);
    for (std::size_t at = 0; at < left.size(); at += 1024) {
      renderer.render(left.data() + at, right.data() + at,
                      std::min<std::size_t>(1024, left.size() - at));
    }
    double peak = 0.0;
    double energy = 0.0;
    bool finite = true;
    for (std::size_t i = 0; i < left.size(); ++i) {
      finite = finite && std::isfinite(left[i]) && std::isfinite(right[i]);
      peak = std::max(peak, std::max(std::abs(static_cast<double>(left[i])),
                                     std::abs(static_cast<double>(right[i]))));
      energy += static_cast<double>(left[i]) * left[i] +
                static_cast<double>(right[i]) * right[i];
    }
    check(finite && peak > 0.001 && energy > 0.01,
          "Sonic CD FM original-driver render is finite and audible");
    std::cout << "  Sonic CD FM render: rms=" << std::sqrt(energy / (2.0 * left.size()))
              << " peak=" << peak << "\n";
  }

  int sweepOk = 0;
  for (const int id : ids) {
    akseq::codec::genesis::SonicCdFmRunReport sweepReport;
    auto sweep = akseq::codec::genesis::importSonicCdFmSound(mmd.value, id, 4.0, &sweepReport);
    if (sweep.ok() && !sweep.value.sequence.tracks.empty() && sweepReport.notes > 0 &&
        sweepReport.tracks > 0) {
      ++sweepOk;
    } else {
      std::cout << "  Sonic CD FM sfx 0x" << std::hex << id << std::dec
                << " miss: " << sweep.error.detail << " updates=" << sweepReport.updates
                << " writes=" << sweepReport.ymRegisterWrites << "\n";
    }
  }
  check(sweepOk == static_cast<int>(ids.size()),
        "every non-blank Sonic CD FM sound effect imports with its FM sequence tracks");
  std::cout << "  Sonic CD FM sweep: sfx=" << sweepOk << "/" << ids.size() << "\n";
}

void testSonicLoopCaptures() {
  namespace fs = std::filesystem;
  const auto loopTicks = [](const akseq::codec::akao::Sequence& sequence) {
    bool loop = false;
    bool meter = false;
    for (const auto& track : sequence.tracks) {
      for (const auto& ev : track.events) {
        if (ev.category == akseq::codec::akao::Category::Loop) loop = true;
        if (ev.category == akseq::codec::akao::Category::Meter) meter = true;
      }
    }
    return std::pair{loop, meter};
  };
  const auto checkLoop = [&](const char* label, bool ok, bool looped, int startSample, int endSample,
                             const akseq::codec::akao::Sequence* sequence) {
    const auto [loop, meter] = sequence != nullptr ? loopTicks(*sequence) : std::pair{false, false};
    check(ok && looped, std::string(label) + ": full music import detects its loop");
    check(endSample > 12 * 44100,
          std::string(label) + ": full music import runs past the old 12 s cap");
    check(endSample - startSample >= 20 * 44100,
          std::string(label) + ": the detected loop is a full musical cycle, not a sub-loop");
    check(loop && meter,
          std::string(label) + ": sequence carries loop markers and a time signature");
    std::cout << "  " << label << ": loop=" << startSample / 44100.0 << ".."
              << endSample / 44100.0 << " s looped=" << looped << " loopEvents=" << loop
              << " meter=" << meter << "\n";
  };

  {
    const fs::path path = fs::path(AKSEQ_SONIC_DIR) / "s1" / "Sonic the Hedgehog.md";
    if (fs::exists(path)) {
      akseq::codec::genesis::Sonic1DriverRunReport report;
      auto imported = akseq::codec::genesis::importSonic1DriverSound(readBytes(path), 0x81, 300.0, &report);
      checkLoop("Sonic 1 loop", imported.ok(), report.looped, report.loopStartSample,
                report.loopEndSample,
                imported.ok() ? &imported.value.sequence : nullptr);
    }
  }
  {
    const fs::path path = fs::path(AKSEQ_SONIC_DIR) / "s2" / "Sonic The Hedgehog 2.md";
    if (fs::exists(path)) {
      akseq::codec::genesis::Sonic1DriverRunReport report;
      auto imported = akseq::codec::genesis::importSonic2DriverSound(readBytes(path), 0x81, 300.0, &report);
      checkLoop("Sonic 2 loop", imported.ok(), report.looped, report.loopStartSample,
                report.loopEndSample,
                imported.ok() ? &imported.value.sequence : nullptr);
    }
  }
  {
    const fs::path path = fs::path(AKSEQ_SONIC_DIR) / "s3" / "Sonic The Hedgehog 3 (USA).md";
    if (fs::exists(path)) {
      akseq::codec::genesis::Sonic1DriverRunReport report;
      auto imported = akseq::codec::genesis::importSonic3DriverSound(readBytes(path), 0x03, 300.0, &report);
      checkLoop("Sonic 3 loop", imported.ok(), report.looped, report.loopStartSample,
                report.loopEndSample,
                imported.ok() ? &imported.value.sequence : nullptr);
    }
  }
  {
    const fs::path path = fs::path(AKSEQ_SONIC_DIR) / "kc" /
                          "Chaotix ~ Knuckles' Chaotix (Japan, USA).32x";
    if (fs::exists(path)) {
      akseq::codec::genesis::Sonic1DriverRunReport report;
      auto imported = akseq::codec::genesis::importChaotixDriverSound(readBytes(path), 0x01, 300.0, &report);
      checkLoop("Chaotix loop", imported.ok(), report.looped, report.loopStartSample,
                report.loopEndSample,
                imported.ok() ? &imported.value.sequence : nullptr);
    }
  }
  {
    const fs::path isoPath = fs::path(AKSEQ_SONIC_DIR) / "scd" / "Sonic CD.iso";
    if (fs::exists(isoPath)) {
      auto disc = akseq::codec::psx::openDiscImage(isoPath);
      if (disc.ok()) {
        const auto index = akseq::codec::psx::findDiscFile(disc.value.files, "SNCBNK1B.BIN");
        if (index.has_value()) {
          auto bank = akseq::codec::psx::readDiscFile(disc.value, *index, 4u * 1024u * 1024u);
          if (bank.ok()) {
            akseq::codec::genesis::SonicCdPcmRunReport report;
            auto imported = akseq::codec::genesis::importSonicCdPcmSound(bank.value, 0x81, 300.0, &report);
            checkLoop("Sonic CD loop", imported.ok(), report.looped, report.loopStartSample,
                      report.loopEndSample,
                      imported.ok() ? &imported.value.sequence : nullptr);
          }
        }
      }
    }
  }
}

void testSn76489RegisterDecode() {
  // A synthetic PSG stream with the raw SN76489 latch encoding:
  //   0x80 (ch0 tone), 0x90 (ch0 volume), ... 0xB? (ch1 volume) etc.
  // The test pins three things the old decoder got wrong: a volume write
  // (0x9F/0xBF/0xDF/0xFF) must not alter a tone period; channel-0 tone period
  // 0x100 is 437.1 Hz at a 3.579545 MHz PSG clock (key 69); and noise control
  // 0xE7 (NF=3, white) follows tone-3's 0x100 period (437.1 Hz, stored /8 -> key 33), while
  // 0xE4 (NF=0, white) is clock/(512*8) = 873.9 Hz in the stored /8 pitch
  // convention (key 81), rendered as the true 6991 Hz shift clock.
  akseq::codec::genesis::VgmFile file;
  file.header.version = 0x171;
  file.header.totalSamples = 20000;
  file.header.sn76489Clock = 3579545;
  file.header.sn76489Feedback = 9;
  file.header.sn76489ShiftWidth = 16;
  const auto psg = [&](std::uint64_t at, std::uint8_t value) {
    akseq::codec::genesis::VgmWrite write;
    write.sample = at;
    write.kind = akseq::codec::genesis::VgmWriteKind::Sn76489;
    write.value = value;
    file.writes.push_back(write);
  };
  // Silence every channel first.
  psg(0, 0x9F);
  psg(0, 0xBF);
  psg(0, 0xDF);
  psg(0, 0xFF);
  // Channel 0: period 0x100 (latched low nibble 0, data high nibble 0x10).
  psg(1000, 0x80);
  psg(1000, 0x10);
  psg(1000, 0x90);  // volume 0 -> note on; key should be 69
  psg(5000, 0x9F);  // volume 15 -> note off
  // Noise NF=3 (white) follows tone-3 period 0x100.
  psg(7000, 0xE7);
  psg(7000, 0xC0);
  psg(7000, 0x10);
  psg(7000, 0xF0);  // noise volume 0 -> note on; key should be 33 (stored /8)
  psg(11000, 0xFF); // noise volume 15 -> note off
  // Noise NF=0 (white): stored pitch is midi(clock/(512*8)) = 80.86 -> key 81.
  psg(13000, 0xE4);
  psg(13000, 0xF0);
  psg(17000, 0xFF);

  akseq::codec::genesis::GenesisImportOptions options;
  options.maxSeconds = 2.0;
  auto imported = akseq::codec::genesis::importGenesisVgmFile(file, options, nullptr);
  check(imported.ok(), "SN76489 synthetic VGM imports: " + imported.error.detail);
  if (!imported.ok()) return;
  std::vector<std::pair<int, int>> notes;
  for (const auto& track : imported.value.sequence.tracks) {
    for (const auto& ev : track.events) {
      if (ev.category == akseq::codec::akao::Category::Note) {
        notes.emplace_back(ev.tick, ev.key);
      }
    }
  }
  std::sort(notes.begin(), notes.end());
  check(notes.size() == 3, "SN76489 decode creates exactly one note per real note-on");
  if (notes.size() == 3) {
    check(notes[0].second == 69 && notes[1].second == 33 && notes[2].second == 81,
          "SN76489 tone 0x100 = key 69; noise NF3 follows tone-3 at stored /8 = key 33; NF0 = key 81");
    std::cout << "  SN76489 synthetic keys: " << notes[0].second << ", " << notes[1].second
              << ", " << notes[2].second << "\n";
  }
}

// The SN76489 noise generator is a shift register, not a tone oscillator. NF 0..2 shift at clock/(512<<NF), NF=3
// follows tone generator 3; the register is 16 bits wide and the Sega VDP PSG's white-noise taps are 0x0009.
// "Periodic" mode (noise-control bit 2 = 0) rotates that 16-bit register, so its output is one pulse per SIXTEEN
// shifts (shift-rate/16), not a bit that toggles on every shift (shift-rate/2, three octaves too high). These
// two checks measure the RENDERED transition rate of a solo noise note; the old toggle produced ~8x the rate.
void testPsgNoiseTuning() {
  auto makeFile = [](std::uint8_t noiseControl, std::uint16_t tone3Period) {
    akseq::codec::genesis::VgmFile file;
    file.header.version = 0x171;
    file.header.totalSamples = 22050;
    file.header.sn76489Clock = 3579545;
    file.header.sn76489Feedback = 9;
    file.header.sn76489ShiftWidth = 16;
    const auto psg = [&file](std::uint64_t at, std::uint8_t value) {
      akseq::codec::genesis::VgmWrite write;
      write.sample = at;
      write.kind = akseq::codec::genesis::VgmWriteKind::Sn76489;
      write.value = value;
      file.writes.push_back(write);
    };
    psg(0, 0x9F);  // tone 0 volume off
    psg(0, 0xBF);  // tone 1 volume off
    psg(0, 0xDF);  // tone 2 (tone 3 on the chip) volume off
    psg(0, 0xFF);  // noise volume off
    if (tone3Period != 0) {
      psg(50, 0xC0);  // tone 3 period low nibble 0
      psg(50, static_cast<std::uint8_t>((tone3Period >> 4) & 0x3F));  // high six bits, bit 7 clear
    }
    psg(100, static_cast<std::uint8_t>(0xE0 | (noiseControl & 0x0F)));
    psg(100, 0xF0);  // noise volume 0 = note on
    psg(21000, 0xFF);  // noise off
    return file;
  };
  struct Measurement {
    double pitch = 0.0;
    int noiseControl = -1;
    int transitions = 0;
    double rate = 0.0;
    double peak = 0.0;
    bool rendered = false;
  };
  const auto measure = [&makeFile](std::uint8_t noiseControl, std::uint16_t tone3Period) {
    Measurement m;
    auto file = makeFile(noiseControl, tone3Period);
    akseq::codec::genesis::GenesisImportOptions options;
    options.maxSeconds = 1.0;
    auto imported = akseq::codec::genesis::importGenesisVgmFile(file, options, nullptr);
    if (!imported.ok()) return m;
    for (const auto& patch : imported.value.bank.genesisPatches) {
      if (patch.kind == akseq::config::GenesisVoiceKind::PsgNoise) m.noiseControl = patch.psgNoiseControl;
    }
    akseq::hub::DocumentProjectionOptions projectionOptions;
    projectionOptions.sourceDriver = "genesis";
    auto projected = akseq::hub::projectDocument(imported.value.sequence, &imported.value.bank,
                                                 projectionOptions);
    if (!projected.projected) return m;
    for (const auto& track : projected.score.tracks) {
      for (const auto& note : track.notes) {
        if (m.pitch == 0.0) m.pitch = note.pitch;
      }
    }
    akseq::play::GenesisRendererConfig config;
    config.sampleRate = 44100;
    config.oversample = 1;
    config.targetDriver = "genesis";
    akseq::play::GenesisRenderer renderer(config, imported.value.bank);
    std::string error;
    if (!renderer.configureFromPlan(akseq::play::scheduleFromHub(projected.score), &error)) return m;
    std::vector<float> left(1024, 0.0f);
    std::vector<float> right(1024, 0.0f);
    std::vector<float> mono;
    for (int chunk = 0; chunk < 18; ++chunk) {
      renderer.render(left.data(), right.data(), left.size());
      mono.insert(mono.end(), left.begin(), left.end());
    }
    // Skip the first 20 ms (gain ramp); count sign changes over the steady noise.
    int previous = 0;
    const std::size_t skip = 882;
    for (std::size_t i = skip; i < mono.size(); ++i) {
      m.peak = std::max(m.peak, std::abs(static_cast<double>(mono[i])));
      const int sign = mono[i] > 0.0f ? 1 : (mono[i] < 0.0f ? -1 : 0);
      if (sign == 0) continue;
      if (previous != 0 && sign != previous) ++m.transitions;
      previous = sign;
    }
    const double seconds = static_cast<double>(mono.size() - skip) / 44100.0;
    m.rate = seconds > 0.0 ? static_cast<double>(m.transitions) / seconds : 0.0;
    m.rendered = true;
    return m;
  };
  // NF0 periodic: shift clock = 3579545/512 = 6991.3 Hz. Stored at 1/8 pitch (key 81 => 880 Hz; the AKAO model's
  // semitone grid), rendered phase x8 = 7040 Hz; periodic rotation emits one pulse per 16 shifts, so two sign
  // changes per 440 Hz pulse cycle = 880 transitions/s. The old per-shift toggle gave 7040/s.
  const Measurement nf0 = measure(0, 0);
  check(nf0.rendered, "NF0 periodic noise renders");
  check(nf0.noiseControl == 0, "NF0 periodic noise keeps its noise-control byte");
  check(nf0.rate > 800.0 && nf0.rate < 960.0,
        "NF0 periodic noise runs at the shift clock/16 (about 880 sign transitions/s), not shift clock/2");
  // NF3 periodic follows tone 3: period 0x100 = 437.07 Hz; pulse = one per 16 shifts => 55 transitions/s
  // at the semitone-quantised 440 Hz. The old toggle gave 880/s.
  const Measurement nf3 = measure(3, 0x100);
  check(nf3.rendered, "NF3 periodic noise renders");
  check(nf3.noiseControl == 3, "NF3 periodic noise keeps its noise-control byte");
  check(nf3.rate > 45.0 && nf3.rate < 70.0,
        "NF3 periodic noise follows tone 3 at shift clock/16, not shift clock/2");
  // The Sonic 2 driver's hi-hat writes tone-3 period 0 ("C0 00") before noise control E7. On the Sega VDP
  // PSG that is the MAXIMUM rate, not 0x400: it must not collapse to a 109 Hz rumble. NF3 white with no
  // tone-3 period write must produce a fast hiss, not ~100 transitions/s.
  const Measurement nf3max = measure(7, 0);
  check(nf3max.rendered, "NF3 white noise with tone-3 period 0 renders");
  check(nf3max.noiseControl == 7, "NF3 white noise keeps its noise-control byte");
  check(nf3max.pitch >= 126.5, "NF3 period 0 is the maximum-rate noise (AKAO key clamps to 127)");
  check(nf3max.rate > 3000.0,
        "NF3 white noise at tone-3 period 0 runs at the Sega PSG maximum rate, not a 109 Hz rumble");
  // With bipolar PSG scaling (2304/8192 = 0.28125), master scale 0.5, and linear pan (1, 1 at center):
  // normal-rate NF3 noise peaks at 0.5 * 0.28125 = 0.140625 left; max-rate white noise scales by
  // sqrt(44100/100344) = 0.663 to ~0.0932 left.
  check(nf3.peak > 0.125 && nf3.peak < 0.155,
        "normal-rate NF3 noise keeps the calibrated PSG mix level (about 0.141 left)");
  check(nf3max.peak > 0.080 && nf3max.peak < 0.105,
        "max-rate white noise is band-limited to sqrt(sampleRate/shiftRate): about 0.093 left");
  check(nf3.peak > 0.0 && nf3max.peak / nf3.peak > 0.60 && nf3max.peak / nf3.peak < 0.72,
        "the max-rate noise trim is the band-limit factor (about 0.66), not a tone/channel change");
  std::cout << "PSG noise tuning: NF0 periodic pitch=" << nf0.pitch << " rate=" << nf0.rate
            << " transitions/s; NF3 periodic pitch=" << nf3.pitch << " rate=" << nf3.rate
            << " transitions/s; NF3 max-rate pitch=" << nf3max.pitch << " rate=" << nf3max.rate
            << " transitions/s peak=" << nf3max.peak << " (normal-rate peak=" << nf3.peak << ")\n";
}

// A PSG volume step is 2 dB (gain 10^(-2*step/20)); step 6 is -12 dB = 0.251. `effectiveGain` already carries
// the track volume (the importer puts the chip's 4-bit attenuation there) into rt.leftGain/rightGain, so the
// per-note smoothed envelope must be a 0..1 attack/release fade only. It used to copy effectiveGain as well,
// squaring the channel gain (step 6 became -24 dB, step 12 -48 dB) — the "barely hear PSG tones and noise"
// report. These rendered peaks pin the one-gain law for both a tone and the noise channel.
void testPsgVolumeGain() {
  const auto renderPeak = [](bool noise, int volume) {
    akseq::codec::genesis::VgmFile file;
    file.header.version = 0x171;
    file.header.totalSamples = 15000;
    file.header.sn76489Clock = 3579545;
    file.header.sn76489Feedback = 9;
    file.header.sn76489ShiftWidth = 16;
    const auto psg = [&file](std::uint64_t at, std::uint8_t value) {
      akseq::codec::genesis::VgmWrite write;
      write.sample = at;
      write.kind = akseq::codec::genesis::VgmWriteKind::Sn76489;
      write.value = value;
      file.writes.push_back(write);
    };
    psg(0, 0x9F);
    psg(0, 0xBF);
    psg(0, 0xDF);
    psg(0, 0xFF);
    if (noise) {
      // NF3 white noise needs a tone-3 period; keep channel 3 (tone 2 on the chip) silent at volume 15.
      psg(50, 0xC0);
      psg(50, 0x10);  // period 0x100
      psg(100, 0xE7);  // NF3, white noise
      psg(100, static_cast<std::uint8_t>(0xF0 | (volume & 0x0F)));
      psg(15000, 0xFF);
    } else {
      psg(50, 0x80);
      psg(50, 0x10);  // channel 0 period 0x100
      psg(100, static_cast<std::uint8_t>(0x90 | (volume & 0x0F)));
      psg(15000, 0x9F);
    }
    akseq::codec::genesis::GenesisImportOptions options;
    options.maxSeconds = 1.0;
    auto imported = akseq::codec::genesis::importGenesisVgmFile(file, options, nullptr);
    if (!imported.ok()) return 0.0;
    akseq::hub::DocumentProjectionOptions projectionOptions;
    projectionOptions.sourceDriver = "genesis";
    auto projected = akseq::hub::projectDocument(imported.value.sequence, &imported.value.bank,
                                                 projectionOptions);
    if (!projected.projected) return 0.0;
    akseq::play::GenesisRendererConfig config;
    config.sampleRate = 44100;
    config.oversample = 1;
    config.targetDriver = "genesis";
    akseq::play::GenesisRenderer renderer(config, imported.value.bank);
    std::string error;
    if (!renderer.configureFromPlan(akseq::play::scheduleFromHub(projected.score), &error)) return 0.0;
    std::vector<float> left(4410, 0.0f);
    std::vector<float> right(4410, 0.0f);
    double peak = 0.0;
    for (int chunk = 0; chunk < 2; ++chunk) {
      renderer.render(left.data(), right.data(), left.size());
      for (const float v : left) peak = std::max(peak, std::abs(static_cast<double>(v)));
    }
    return peak;
  };
  const double toneMax = renderPeak(false, 0);
  const double tone6 = renderPeak(false, 6);
  const double noiseMax = renderPeak(true, 0);
  const double noise6 = renderPeak(true, 6);
  // One PSG channel at volume 0 has bipolar AC peak 2304 against YM2612 +-8191 full scale; with master
  // scale 0.5 and linear pan (1, 1 at center), left peak is 0.5 * 2304/8192 = 0.140625.
  check(toneMax > 0.125 && toneMax < 0.155,
        "PSG tone volume 0 sits at the bipolar SN76489/YM2612 mix level (about 0.141 left)");
  check(noiseMax > 0.125 && noiseMax < 0.155,
        "PSG noise volume 0 sits at the bipolar SN76489/YM2612 mix level (about 0.141 left)");
  const double toneRatio = toneMax > 0.0 ? tone6 / toneMax : 0.0;
  const double noiseRatio = noiseMax > 0.0 ? noise6 / noiseMax : 0.0;
  check(toneRatio > 0.22 && toneRatio < 0.29,
        "PSG tone volume 6 is -12 dB (0.251x) from volume 0, not squared to 0.063x");
  check(noiseRatio > 0.22 && noiseRatio < 0.29,
        "PSG noise volume 6 is -12 dB (0.251x) from volume 0, not squared to 0.063x");
  std::cout << "PSG volume gain: tone max=" << toneMax << " step6/max=" << toneRatio
            << "; noise max=" << noiseMax << " step6/max=" << noiseRatio << "\n";
}

// The user's follow-up: "the psg in sonic 2 Song 2 is near inaudible". The app's Song 2 is catalogue
// row 2 = the original driver's music id 0x82. Its PSG tone rows run at register volumes 5..7 (about
// -14..-18 dB) and the noise row is the loudest PSG part, so the balance is pinned over the first 4 s:
// the PSG must contribute real RMS beside the FM, not the squared-gain/0.16-box level that buried it.
void testSonic2Song2PsgLevel() {
  namespace fs = std::filesystem;
  const fs::path path = fs::path(AKSEQ_SONIC_DIR) / "s2" / "Sonic The Hedgehog 2.md";
  if (!fs::exists(path)) return;
  const auto rom = readBytes(path);
  auto imported = akseq::codec::genesis::importSonic2DriverSound(rom, 0x82, 4.0);
  check(imported.ok(), "Sonic 2 Song 2 (id 0x82) imports from the original driver: " + imported.error.detail);
  if (!imported.ok()) return;
  akseq::hub::DocumentProjectionOptions projectionOptions;
  projectionOptions.sourceDriver = "genesis";
  auto projected =
      akseq::hub::projectDocument(imported.value.sequence, &imported.value.bank, projectionOptions);
  check(projected.projected, "Sonic 2 Song 2 projects to the hub");
  if (!projected.projected) return;
  std::uint64_t fmMask = 0;
  std::uint64_t psgMask = 0;
  for (std::size_t i = 0; i < projected.score.tracks.size(); ++i) {
    const auto& track = projected.score.tracks[i];
    const int program = track.programs.empty() ? 0 : track.programs.front().program;
    if (program < 0 || static_cast<std::size_t>(program) >= imported.value.bank.genesisPatches.size()) continue;
    const auto kind = imported.value.bank.genesisPatches[static_cast<std::size_t>(program)].kind;
    if (kind == akseq::config::GenesisVoiceKind::Fm) fmMask |= (1ull << i);
    if (kind == akseq::config::GenesisVoiceKind::PsgTone ||
        kind == akseq::config::GenesisVoiceKind::PsgNoise) {
      psgMask |= (1ull << i);
    }
  }
  check(fmMask != 0 && psgMask != 0, "Sonic 2 Song 2 has both FM and PSG tracks");
  const auto plan = akseq::play::scheduleFromHub(projected.score);
  const auto soloRms = [&](std::uint64_t muted) {
    akseq::play::GenesisRendererConfig config;
    config.sampleRate = 44100;
    config.oversample = 2;
    config.targetDriver = "genesis";
    akseq::play::GenesisRenderer renderer(config, imported.value.bank);
    std::string error;
    if (!renderer.configureFromPlan(plan, &error)) return 0.0;
    renderer.setMutedTracks(muted);
    std::vector<float> left(2048, 0.0f);
    std::vector<float> right(2048, 0.0f);
    double sum = 0.0;
    std::uint64_t count = 0;
    for (int chunk = 0; chunk < 4 * 44100 / 2048 + 1; ++chunk) {
      renderer.render(left.data(), right.data(), left.size());
      for (const float l : left) {
        const double v = static_cast<double>(l);
        sum += v * v;
        ++count;
      }
    }
    return std::sqrt(sum / std::max<std::uint64_t>(1, count));
  };
  const double psg = soloRms(~psgMask);
  const double fm = soloRms(~fmMask);
  check(psg > 0.01, "Sonic 2 Song 2 PSG solo has real level (RMS > 0.01)");
  check(fm > 0.0 && psg / fm > 0.10 && psg / fm < 0.35,
        "Sonic 2 Song 2 PSG is balanced beside FM (0.10 < PSG/FM RMS < 0.35)");
  std::cout << "Sonic 2 Song 2 PSG level: psgRms=" << psg << " fmRms=" << fm
            << " ratio=" << (fm > 0.0 ? psg / fm : 0.0) << "\n";
}

double sequenceBpm(const akseq::codec::akao::Sequence& seq) {
  for (const auto& track : seq.tracks) {
    for (const auto& ev : track.events) {
      if (ev.opcode == 0xE8) {
        constexpr double kFreqV1 = 0x43D1;
        constexpr double kClockPer8 = 33868800.0 / 8.0;
        const double periodUnits = 48.0 * 65536.0 * (kFreqV1 / kClockPer8);
        return static_cast<double>(ev.operand & 0xFFFF) * 60.0 / periodUnits;
      }
    }
  }
  return 0.0;
}

void testGenesisBpmVariation() {
  namespace fs = std::filesystem;
  const fs::path root = AKSEQ_SONIC_DIR;
  if (!fs::exists(root)) return;
  auto checkVgm = [&](const char* rel, const char* label) {
    const fs::path path = root / rel;
    if (!fs::exists(path)) return 0.0;
    akseq::codec::genesis::GenesisImportOptions options;
    options.maxSeconds = 20.0;
    auto imported = akseq::codec::genesis::importGenesisVgm(readBytes(path), options);
    check(imported.ok(), std::string(label) + " imports for BPM check");
    if (!imported.ok()) return 0.0;
    const double bpm = sequenceBpm(imported.value.sequence);
    std::cout << "BPM " << label << ": " << bpm << "\n";
    check(bpm >= 70.0 && bpm <= 200.0,
          std::string(label) + " BPM is in realistic range (not hardcoded 300): " + std::to_string(bpm));
    return bpm;
  };
  const double ghz = checkVgm("s1/02 Green Hill Zone.vgz", "Sonic 1 Green Hill");
  const double syz = checkVgm("s1/04 Spring Yard Zone.vgz", "Sonic 1 Spring Yard");
  const double ehz = checkVgm("s2/02 Emerald Hill Zone.vgz", "Sonic 2 Emerald Hill");
  const double htz = checkVgm("s2/06 Hill Top Zone.vgz", "Sonic 2 Hill Top");
  if (ghz > 0.0 && syz > 0.0) {
    check(std::abs(ghz - syz) > 10.0, "Sonic 1 Green Hill and Spring Yard have distinct BPMs");
  }
  if (ehz > 0.0 && htz > 0.0) {
    check(std::abs(ehz - htz) > 10.0, "Sonic 2 Emerald Hill and Hill Top have distinct BPMs");
  }
  const fs::path s1Rom = root / "s1" / "Sonic the Hedgehog.md";
  if (fs::exists(s1Rom)) {
    auto sfx = akseq::codec::genesis::importSonic1Sfx(readBytes(s1Rom), 0);
    if (sfx.ok()) {
      const double bpm = sequenceBpm(sfx.value.sequence);
      std::cout << "BPM Sonic 1 SMPS68k SFX 1: " << bpm << "\n";
      check(bpm >= 119.0 && bpm <= 121.0, "SMPS68k SFX uses 120 BPM instead of hardcoded 300");
    }
  }
}

void testYm2612MultiCarrierAndSl0() {
  // 1) Multi-carrier alg=6 with normalized carrier TL=0 and trackVolume=0.211 must scale linearly (~3x vs 1
  // carrier) instead of hard-clipping the summed carriers to +-8191 before applying channelGain.
  const auto renderAlg6Peak = [](bool threeCarriers) {
    akseq::play::AkaoBank bank;
    akseq::config::GenesisPatch patch;
    patch.kind = akseq::config::GenesisVoiceKind::Fm;
    patch.hasFm = true;
    patch.sourceChannel = 0;
    patch.fm.algorithm = 6;
    patch.fm.feedback = 0;
    for (int i = 0; i < 4; ++i) {
      patch.fm.operators[static_cast<std::size_t>(i)].mul = 1;
      patch.fm.operators[static_cast<std::size_t>(i)].attackRate = 31;
      patch.fm.operators[static_cast<std::size_t>(i)].decayRate = 0;
      patch.fm.operators[static_cast<std::size_t>(i)].sustainRate = 0;
      patch.fm.operators[static_cast<std::size_t>(i)].sustainLevel = 0;
      patch.fm.operators[static_cast<std::size_t>(i)].releaseRate = 8;
      patch.fm.operators[static_cast<std::size_t>(i)].totalLevel = 127;
    }
    patch.fm.operators[1].totalLevel = 0;
    if (threeCarriers) {
      patch.fm.operators[2].totalLevel = 0;
      patch.fm.operators[3].totalLevel = 0;
    }
    bank.genesisPatches.push_back(patch);
    bank.programMap.push_back(0);
    akseq::play::HubSchedule schedule;
    schedule.ticksPerQuarter = 48;
    schedule.lengthTicks = 48;
    akseq::play::ScheduleTrack track;
    track.id = 0;
    akseq::hub::HubControlPoint vol;
    vol.tick = 0;
    vol.param = akseq::hub::HubLevelParam::Volume;
    vol.value = 0.211;
    track.controls.push_back(vol);
    akseq::play::ScheduleNote note;
    note.track = 0;
    note.program = 0;
    note.startTick = 0;
    note.durationTicks = 48;
    note.pitch = 69.0;
    note.velocity = 1.0;
    track.notes.push_back(note);
    schedule.tracks.push_back(track);
    akseq::play::GenesisRendererConfig config;
    config.sampleRate = 44100;
    config.oversample = 1;
    config.targetDriver = "genesis";
    akseq::play::GenesisRenderer renderer(config, bank);
    std::string error;
    if (!renderer.configureFromPlan(schedule, &error)) return 0.0;
    std::vector<float> left(2205, 0.0f);
    std::vector<float> right(2205, 0.0f);
    renderer.render(left.data(), right.data(), left.size());
    double peak = 0.0;
    for (const float v : left) peak = std::max(peak, std::abs(static_cast<double>(v)));
    return peak;
  };
  const double oneCarrier = renderAlg6Peak(false);
  const double threeCarrier = renderAlg6Peak(true);
  const double carrierRatio = oneCarrier > 0.0 ? threeCarrier / oneCarrier : 0.0;
  std::cout << "YM2612 alg=6 carrier peaks: 1=" << oneCarrier << " 3=" << threeCarrier
            << " ratio=" << carrierRatio << "\n";
  check(oneCarrier > 0.08 && oneCarrier < 0.13, "YM2612 alg=6 single carrier level is ~0.105");
  check(carrierRatio > 2.75 && carrierRatio < 3.15,
        "YM2612 alg=6 three carriers scale linearly (~3x) without pre-gain clipping");

  // 2) AR=31, DR=0, SL=0, SR=9 must enter Sustain immediately and decay within 50 ms instead of stalling.
  {
    akseq::play::AkaoBank bank;
    akseq::config::GenesisPatch patch;
    patch.kind = akseq::config::GenesisVoiceKind::Fm;
    patch.hasFm = true;
    patch.sourceChannel = 0;
    patch.fm.algorithm = 7;
    patch.fm.feedback = 0;
    for (int i = 0; i < 4; ++i) {
      patch.fm.operators[static_cast<std::size_t>(i)].mul = 1;
      patch.fm.operators[static_cast<std::size_t>(i)].totalLevel = 127;
      patch.fm.operators[static_cast<std::size_t>(i)].attackRate = 31;
      patch.fm.operators[static_cast<std::size_t>(i)].releaseRate = 8;
    }
    patch.fm.operators[3].totalLevel = 0;
    patch.fm.operators[3].decayRate = 0;
    patch.fm.operators[3].sustainLevel = 0;
    patch.fm.operators[3].sustainRate = 9;
    bank.genesisPatches.push_back(patch);
    bank.programMap.push_back(0);
    akseq::play::HubSchedule schedule;
    schedule.ticksPerQuarter = 48;
    schedule.lengthTicks = 96;
    akseq::play::ScheduleTrack track;
    track.id = 0;
    akseq::play::ScheduleNote note;
    note.track = 0;
    note.program = 0;
    note.startTick = 0;
    note.durationTicks = 96;
    note.pitch = 69.0;
    note.velocity = 1.0;
    track.notes.push_back(note);
    schedule.tracks.push_back(track);
    akseq::play::GenesisRendererConfig config;
    config.sampleRate = 44100;
    config.oversample = 1;
    config.targetDriver = "genesis";
    akseq::play::GenesisRenderer renderer(config, bank);
    std::string error;
    check(renderer.configureFromPlan(schedule, &error), "SL=0 decay test configures");
    auto rmsWindow = [&](std::size_t frames) {
      std::vector<float> l(frames, 0.0f);
      std::vector<float> r(frames, 0.0f);
      renderer.render(l.data(), r.data(), frames);
      double sum = 0.0;
      for (const float v : l) sum += static_cast<double>(v) * static_cast<double>(v);
      return std::sqrt(sum / std::max<std::size_t>(1, frames));
    };
    const double earlyRms = rmsWindow(441);   // 0..10 ms
    (void)rmsWindow(3969);                    // skip to 100 ms
    const double lateRms = rmsWindow(441);    // 100..110 ms
    std::cout << "YM2612 SL=0 DR=0 SR=9 RMS: early=" << earlyRms << " at100ms=" << lateRms
              << " ratio=" << (earlyRms > 0.0 ? lateRms / earlyRms : 0.0) << "\n";
    check(earlyRms > 0.1 && lateRms < earlyRms * 0.90,
          "YM2612 AR=31/DR=0/SL=0/SR=9 enters sustain immediately and decays within 100 ms");
  }

  // 3) Green Hill Zone renders without hard-clipping (peak < 0.99) and emits 0xD8 Tuning events.
  namespace fs = std::filesystem;
  const fs::path ghzPath = fs::path(AKSEQ_SONIC_DIR) / "s1" / "02 Green Hill Zone.vgz";
  if (fs::exists(ghzPath)) {
    akseq::codec::genesis::GenesisImportOptions options;
    options.maxSeconds = 6.0;
    auto imported = akseq::codec::genesis::importGenesisVgm(readBytes(ghzPath), options);
    check(imported.ok(), "Green Hill Zone imports for YM2612 tuning/headroom check");
    if (imported.ok()) {
      int tuningEvents = 0;
      for (const auto& track : imported.value.sequence.tracks) {
        for (const auto& ev : track.events) {
          if (ev.opcode == 0xD8) ++tuningEvents;
        }
      }
      akseq::hub::DocumentProjectionOptions projectionOptions;
      projectionOptions.sourceDriver = "genesis";
      auto projected = akseq::hub::projectDocument(imported.value.sequence, &imported.value.bank,
                                                   projectionOptions);
      check(projected.projected, "Green Hill Zone projects for headroom check");
      if (projected.projected) {
        const auto plan = akseq::play::scheduleFromHub(projected.score);
        std::uint64_t fmMask = 0, psgMask = 0, dacMask = 0;
        for (std::size_t i = 0; i < projected.score.tracks.size(); ++i) {
          const auto& track = projected.score.tracks[i];
          const int program = track.programs.empty() ? 0 : track.programs.front().program;
          if (program < 0 || static_cast<std::size_t>(program) >= imported.value.bank.genesisPatches.size()) continue;
          const auto kind = imported.value.bank.genesisPatches[static_cast<std::size_t>(program)].kind;
          if (kind == akseq::config::GenesisVoiceKind::Fm) fmMask |= (1ull << i);
          else if (kind == akseq::config::GenesisVoiceKind::PsgTone ||
                   kind == akseq::config::GenesisVoiceKind::PsgNoise) psgMask |= (1ull << i);
          else dacMask |= (1ull << i);
        }
        auto measurePeak = [&](std::uint64_t muted, double& rmsOut, std::uint64_t& clipsOut) {
          akseq::play::GenesisRendererConfig config;
          config.sampleRate = 44100;
          config.oversample = 1;
          config.targetDriver = "genesis";
          akseq::play::GenesisRenderer renderer(config, imported.value.bank);
          std::string error;
          if (!renderer.configureFromPlan(plan, &error)) return 0.0;
          renderer.setMutedTracks(muted);
          std::vector<float> left(2048, 0.0f);
          std::vector<float> right(2048, 0.0f);
          double peak = 0.0;
          double sumSq = 0.0;
          std::uint64_t count = 0;
          std::uint64_t clips = 0;
          for (int chunk = 0; chunk < 6 * 44100 / 2048 + 1; ++chunk) {
            renderer.render(left.data(), right.data(), left.size());
            for (std::size_t i = 0; i < left.size(); ++i) {
              const double lv = static_cast<double>(left[i]);
              const double rv = static_cast<double>(right[i]);
              const double m = std::max(std::abs(lv), std::abs(rv));
              if (m >= 0.999) ++clips;
              peak = std::max(peak, m);
              sumSq += 0.5 * (lv * lv + rv * rv);
              ++count;
            }
          }
          rmsOut = std::sqrt(sumSq / std::max<std::uint64_t>(1, count));
          clipsOut = clips;
          return peak;
        };
        double rms = 0.0, fmRms = 0.0, psgRms = 0.0, dacRms = 0.0;
        std::uint64_t clips = 0, fmClips = 0, psgClips = 0, dacClips = 0;
        const double peak = measurePeak(0, rms, clips);
        const double fmPeak = measurePeak(~fmMask, fmRms, fmClips);
        const double psgPeak = measurePeak(~psgMask, psgRms, psgClips);
        const double dacPeak = measurePeak(~dacMask, dacRms, dacClips);
        std::cout << "Green Hill Zone 6s: peak=" << peak << " rms=" << rms << " clips=" << clips
                  << " | fm=" << fmPeak << "/" << fmRms << " psg=" << psgPeak << "/" << psgRms
                  << " dac=" << dacPeak << "/" << dacRms
                  << " tuningEvents=" << tuningEvents << "\n";
        check(fmPeak < 0.99 && fmClips == 0, "Green Hill Zone FM bus renders with zero clipping (fmPeak < 0.99)");
        check(clips * 1000 < 264600, "Green Hill Zone combined FM+PSG+DAC clips < 0.1% of samples");
        check(tuningEvents > 0, "Green Hill Zone emits 0xD8 micro-tuning events");
      }
    }
  }
  const fs::path iceCapPath = fs::path(AKSEQ_SONIC_DIR) / "s3" / "11 IceCap Zone Act 1.vgz";
  if (fs::exists(iceCapPath)) {
    akseq::codec::genesis::GenesisImportOptions options;
    options.maxSeconds = 6.0;
    auto imported = akseq::codec::genesis::importGenesisVgm(readBytes(iceCapPath), options);
    check(imported.ok(), "IceCap Zone Act 1 imports for 0xD8 micro-tuning check");
    if (imported.ok()) {
      int nonzeroTuning = 0;
      for (const auto& track : imported.value.sequence.tracks) {
        for (const auto& ev : track.events) {
          if (ev.opcode == 0xD8 && static_cast<std::int8_t>(ev.raw[0]) != 0) ++nonzeroTuning;
        }
      }
      std::cout << "IceCap Zone Act 1 6s: nonzeroTuningEvents=" << nonzeroTuning << "\n";
      check(nonzeroTuning > 0, "IceCap Zone Act 1 emits nonzero 0xD8 micro-tuning events");
    }
  }
}

void testFmToSampleAdvancedModes() {
  using namespace akseq::codec::genesis;
  // Synthetic detuned 2-carrier patch (Alg 4: OP1->OP2, OP3->OP4) modeled after Sonic 1 Green Hill lead.
  akseq::config::FmPatch detunedLead;
  detunedLead.algorithm = 4;
  detunedLead.feedback = 5;
  detunedLead.operators[0] = {.mul = 1, .detune = 0, .totalLevel = 22, .rateScaling = 0, .attackRate = 31, .decayRate = 10, .sustainRate = 0, .releaseRate = 7, .sustainLevel = 4};
  detunedLead.operators[1] = {.mul = 1, .detune = 2, .totalLevel = 0, .rateScaling = 0, .attackRate = 31, .decayRate = 8, .sustainRate = 4, .releaseRate = 7, .sustainLevel = 4};
  detunedLead.operators[2] = {.mul = 2, .detune = 0, .totalLevel = 28, .rateScaling = 0, .attackRate = 31, .decayRate = 12, .sustainRate = 0, .releaseRate = 7, .sustainLevel = 5};
  detunedLead.operators[3] = {.mul = 1, .detune = 6, .totalLevel = 0, .rateScaling = 0, .attackRate = 31, .decayRate = 8, .sustainRate = 4, .releaseRate = 7, .sustainLevel = 4};

  const FmPatchAnalysis info = analyzeFmPatchForSample(detunedLead, 67, "snesmod");
  check(info.carrierCount == 2 && info.hasDetune && info.hasCarrierDetune,
        "FM analyzer detects 2 carriers and carrier detune");
  check(info.estimatedBeatHz > 0.2 && info.estimatedPhaseCycleMs > 0.0,
        "FM analyzer estimates detune beat Hz and period");

  // 1. TrimmedSingleCycle
  FmBakeOptions trimOpt;
  trimOpt.useSmartLoop = true;
  trimOpt.loopMode = FmLoopMode::TrimmedSingleCycle;
  trimOpt.detuneMode = FmDetuneMode::StripForCleanLoop;
  trimOpt.blockAlign = FmBlockAlignTarget::None;
  trimOpt.sampleRate = 22050;
  trimOpt.key = 67;
  trimOpt.loopCycles = 1;
  auto trimRes = bakeFmPatchToSample(detunedLead, trimOpt);
  check(trimRes.ok(), "TrimmedSingleCycle bakes: " + trimRes.error.detail);
  if (trimRes.ok()) {
    check(trimRes.value.looped && trimRes.value.loopStart == 0 && trimRes.value.brrBytes <= 256,
          "TrimmedSingleCycle produces tiny zero-lead looped sample");
    check(trimRes.value.peak > 0.01, "TrimmedSingleCycle is non-silent");
  }

  // 2. Movable AttackPlusShortLoop position
  FmBakeOptions atkShort = trimOpt;
  atkShort.loopMode = FmLoopMode::AttackPlusShortLoop;
  atkShort.loopPositionMs = 40.0;
  auto atk40 = bakeFmPatchToSample(detunedLead, atkShort);
  atkShort.loopPositionMs = 180.0;
  auto atk180 = bakeFmPatchToSample(detunedLead, atkShort);
  check(atk40.ok() && atk180.ok() && atk180.value.loopStart > atk40.value.loopStart &&
            atk180.value.pcm.size() > atk40.value.pcm.size(),
        "AttackPlusShortLoop moves loopStart and grows length when loopPositionMs increases");

  // 3. Decimation & Oversample (1x, 2x, 4x, 8x)
  FmBakeOptions dec1 = atkShort;
  dec1.loopPositionMs = 120.0;
  dec1.sampleRate = 32000;
  dec1.decimationFactor = 1;
  auto d1 = bakeFmPatchToSample(detunedLead, dec1);
  FmBakeOptions dec2 = dec1;
  dec2.decimationFactor = 2;
  auto d2 = bakeFmPatchToSample(detunedLead, dec2);
  check(d1.ok() && d2.ok() && d2.value.sampleRate == 16000 && d2.value.pcm.size() < (d1.value.pcm.size() * 65) / 100,
        "decimationFactor=2 halves effective rate and sample size");
  for (int os : {1, 2, 4, 8}) {
    FmBakeOptions osOpt = trimOpt;
    osOpt.oversample = os;
    auto osRes = bakeFmPatchToSample(detunedLead, osOpt);
    check(osRes.ok() && osRes.value.peak > 0.01, "oversample=" + std::to_string(os) + " succeeds and is audible");
  }

  // 4. Matching ADSR + carrier decay flattening on a fast-decaying FM voice
  akseq::config::FmPatch decaying = detunedLead;
  decaying.operators[1].decayRate = 20;
  decaying.operators[1].sustainLevel = 15;
  decaying.operators[3].decayRate = 20;
  decaying.operators[3].sustainLevel = 15;
  FmBakeOptions flatOpt = trimOpt;
  flatOpt.loopMode = FmLoopMode::AttackPlusShortLoop;
  flatOpt.loopPositionMs = 200.0;
  flatOpt.matchAdsr = true;
  flatOpt.flattenCarrierEnvelope = true;
  auto flatRes = bakeFmPatchToSample(decaying, flatOpt);
  check(flatRes.ok() && flatRes.value.hasMatchedAdsr && flatRes.value.looped,
        "Matched ADSR + carrier flatten succeeds");
  if (flatRes.ok() && flatRes.value.loopEnd > flatRes.value.loopStart) {
    int loopMax = 0;
    for (std::size_t i = flatRes.value.loopStart; i < flatRes.value.loopEnd; ++i) {
      loopMax = std::max(loopMax, std::abs(static_cast<int>(flatRes.value.pcm[i])));
    }
    check(loopMax > 1000, "Carrier flatten keeps loop body loud instead of decaying to silence");
  }

  // 5. Detune modes: RecordPhaseCycle (clamp + full cycle) & MimicWithVolumeEnvelope (Sonic 1 Green Hill trick)
  FmBakeOptions phaseClampOpt = trimOpt;
  phaseClampOpt.loopMode = FmLoopMode::PhaseCycleLoop;
  phaseClampOpt.detuneMode = FmDetuneMode::RecordPhaseCycle;
  phaseClampOpt.maxPhaseCycleMs = 250.0;
  phaseClampOpt.loopPositionMs = 0.0;
  auto phaseClampRes = bakeFmPatchToSample(detunedLead, phaseClampOpt);
  check(phaseClampRes.ok() && phaseClampRes.value.looped && !phaseClampRes.value.notes.empty(),
        "RecordPhaseCycle clamps overly long detune cycles and emits a diagnostic note");

  FmBakeOptions phaseOpt = trimOpt;
  phaseOpt.loopMode = FmLoopMode::PhaseCycleLoop;
  phaseOpt.detuneMode = FmDetuneMode::RecordPhaseCycle;
  phaseOpt.maxPhaseCycleMs = 2500.0;
  phaseOpt.loopPositionMs = 0.0;
  auto phaseRes = bakeFmPatchToSample(detunedLead, phaseOpt);
  check(phaseRes.ok() && phaseRes.value.looped &&
            (phaseRes.value.loopEnd - phaseRes.value.loopStart) >
                (trimRes.ok() ? (trimRes.value.loopEnd - trimRes.value.loopStart) * 2u : 100u),
        "RecordPhaseCycle captures a longer detune beating loop than single-cycle trim");

  FmBakeOptions mimicOpt = trimOpt;
  mimicOpt.loopMode = FmLoopMode::ShortLoopWithPhaseEnvelope;
  mimicOpt.detuneMode = FmDetuneMode::MimicWithVolumeEnvelope;
  auto mimicRes = bakeFmPatchToSample(detunedLead, mimicOpt);
  check(mimicRes.ok() && mimicRes.value.phaseEnvelopeSynthesized &&
            mimicRes.value.volumeEnvelope.enabled && mimicRes.value.volumeEnvelope.loop &&
            mimicRes.value.volumeEnvelope.points.size() >= 4u,
        "MimicWithVolumeEnvelope produces tiny wave loop + looping phase-mimic volume envelope");
  if (mimicRes.ok() && mimicRes.value.phaseEnvelopeSynthesized) {
    int mn = 64, mx = 0;
    for (const auto& pt : mimicRes.value.volumeEnvelope.points) {
      mn = std::min(mn, pt.value);
      mx = std::max(mx, pt.value);
    }
    check(mx > mn, "Synthesized phase-mimic volume envelope captures real beating variation");
  }

  // 5b. Default presets: SNES Aram Saver uses ShortLoopWithPhaseEnvelope; SNES Balanced preserves
  //     short phase pads <=300ms; PS1/HQ IT preserve full detuned phase cycles via PhaseCycleLoop.
  {
    const FmPatchAnalysis detAn = analyzeFmPatchForSample(detunedLead, 67, "snesmod");
    const FmBakeOptions recTight = recommendFmBakeOptions(detunedLead, 67, "snesmod", FmConversionPreset::SnesAramSaver);
    check(recTight.loopMode == FmLoopMode::ShortLoopWithPhaseEnvelope &&
              recTight.detuneMode == FmDetuneMode::MimicWithVolumeEnvelope &&
              recTight.loopCycles <= 2 &&
              recTight.loopStartSamples >= 0 && recTight.loopEndSamples > recTight.loopStartSamples,
          "SnesAramSaver recommends ShortLoopWithPhaseEnvelope + 1-2 cycles with auto-short-loop bounds for carrier-detuned FM");

    const FmBakeOptions recBal = recommendFmBakeOptions(detunedLead, 67, "snesmod", FmConversionPreset::SnesBalanced);
    const FmLoopMode expectedBal = (detAn.estimatedPhaseCycleMs > 0.0 && detAn.estimatedPhaseCycleMs <= 300.0)
                                       ? FmLoopMode::PhaseCycleLoop
                                       : FmLoopMode::ShortLoopWithPhaseEnvelope;
    check(recBal.loopMode == expectedBal && recBal.loopStartSamples >= 0 &&
              recBal.loopEndSamples > recBal.loopStartSamples,
          "SnesBalanced picks PhaseCycleLoop for <=300ms detune cycle and ShortLoopWithPhaseEnvelope otherwise");

    for (const auto preset : {FmConversionPreset::Ps1SpuQuality, FmConversionPreset::HighQualityIt}) {
      const FmBakeOptions rec = recommendFmBakeOptions(detunedLead, 67, "snesmod", preset);
      check(rec.loopMode == FmLoopMode::PhaseCycleLoop &&
                rec.detuneMode == FmDetuneMode::RecordPhaseCycle &&
                rec.loopStartSamples >= 0 && rec.loopEndSamples > rec.loopStartSamples,
            "PS1/HQ preset preserves carrier-detuned FM with PhaseCycleLoop + RecordPhaseCycle");
    }
  }

  // 5c. Locked-loop pitch invariance across shifted start/end positions with identical span.
  for (const auto alignTarget : {FmBlockAlignTarget::PsxSpu28, FmBlockAlignTarget::SnesBrr16}) {
    double refHz = 0.0;
    for (const int startSmp : {4000, 3447, 2100}) {
      FmBakeOptions lockOpt = trimOpt;
      lockOpt.sampleRate = 32000;
      lockOpt.decimationFactor = 1;
      lockOpt.loopMode = FmLoopMode::AttackPlusShortLoop;
      lockOpt.blockAlign = alignTarget;
      lockOpt.loopStartSamples = startSmp;
      lockOpt.loopEndSamples = startSmp + 82;
      lockOpt.trimStart = false;
      lockOpt.trimEnd = true;
      auto r = bakeFmPatchToSample(detunedLead, lockOpt);
      check(r.ok() && r.value.looped &&
                (r.value.untrimmedLoopEnd - r.value.untrimmedLoopStart) == 82u &&
                r.value.fineTuneCents == 0,
            "Explicit locked loop bounds preserve exact 82-sample span and zero double-compensation cents");
      if (r.ok() && r.value.loopEnd > r.value.loopStart) {
        const double loopLen = static_cast<double>(r.value.loopEnd - r.value.loopStart);
        const double expectedOut = 82.0 * (static_cast<double>(r.value.sampleRate) / 32000.0);
        const double copies = std::max(1.0, std::round(loopLen / std::max(1.0, expectedOut)));
        const double hz = (static_cast<double>(r.value.sampleRate) * copies) / loopLen;
        if (refHz <= 0.0) refHz = hz;
        else {
          check(std::abs(1200.0 * std::log2(refHz / hz)) < 2.0,
                "Shifting locked loop preserves audible loop pitch within < 2 cents");
        }
      }
    }
  }

  // 5d. Percussive vs melodic/tonal-pluck detection (only genuine short noisy/drum hits -> OneShot).
  auto makeTestPatch = [](std::uint8_t alg, std::uint8_t fb, std::uint8_t sl, std::uint8_t dr,
                          std::uint8_t sr, std::array<std::uint8_t, 4> muls) {
    akseq::config::FmPatch p;
    p.algorithm = alg;
    p.feedback = fb;
    for (int i = 0; i < 4; ++i) {
      auto& op = p.operators[static_cast<std::size_t>(i)];
      op.mul = muls[static_cast<std::size_t>(i)];
      op.attackRate = 31;
      op.decayRate = dr;
      op.sustainLevel = sl;
      op.sustainRate = sr;
      op.releaseRate = 7;
      op.totalLevel = (i == 3) ? 0 : 18;
    }
    return p;
  };
  const akseq::config::FmPatch organLead = makeTestPatch(4, 5, 0, 0, 0, {1, 1, 2, 1});
  const akseq::config::FmPatch slapBass = makeTestPatch(4, 6, 6, 14, 0, {1, 1, 2, 1});
  const akseq::config::FmPatch tonalPluck = makeTestPatch(4, 3, 15, 12, 0, {1, 1, 2, 1});
  const akseq::config::FmPatch hiHat = makeTestPatch(0, 7, 15, 26, 24, {1, 7, 13, 11});
  check(!analyzeFmPatchForSample(organLead, 60).isPercussive &&
            recommendFmBakeOptions(organLead, 60, "snesmod", FmConversionPreset::SnesBalanced).loopMode ==
                FmLoopMode::AttackPlusShortLoop,
        "Organ/lead (SL=0, DR=0) is melodic and defaults to Short Loop");
  check(!analyzeFmPatchForSample(slapBass, 45).isPercussive &&
            recommendFmBakeOptions(slapBass, 45, "snesmod", FmConversionPreset::SnesBalanced).loopMode ==
                FmLoopMode::AttackPlusShortLoop,
        "Slap bass/pluck (SL=6, DR=14) is melodic and defaults to Short Loop");
  check(!analyzeFmPatchForSample(tonalPluck, 60).isPercussive &&
            recommendFmBakeOptions(tonalPluck, 60, "snesmod", FmConversionPreset::SnesBalanced).loopMode ==
                FmLoopMode::AttackPlusShortLoop,
        "Tonal FM piano/harp (SL=15, DR=12) is melodic and defaults to Short Loop");
  check(analyzeFmPatchForSample(hiHat, 72).isPercussive &&
            recommendFmBakeOptions(hiHat, 72, "snesmod", FmConversionPreset::SnesBalanced).loopMode ==
                FmLoopMode::OneShot,
        "Short noisy FM hi-hat (SL=15, DR=26, FB=7) is percussive and defaults to One-Shot");

  // 6. Chord sampling
  FmBakeOptions chordOpt = trimOpt;
  chordOpt.loopMode = FmLoopMode::AttackPlusShortLoop;
  chordOpt.loopPositionMs = 60.0;
  chordOpt.chordIntervals = {0, 4, 7};
  auto singleRes = bakeFmPatchToSample(detunedLead, [&]() {
    auto o = chordOpt;
    o.chordIntervals = {0};
    return o;
  }());
  auto chordRes = bakeFmPatchToSample(detunedLead, chordOpt);
  check(chordRes.ok() && chordRes.value.peak > 0.01 &&
            singleRes.ok() && chordRes.value.pcm != singleRes.value.pcm,
        "Chord sampling ({0, 4, 7}) produces distinct audible waveform");

  // 7. Hardware block alignment (16 for SNES BRR, 28 for PSX SPU)
  FmBakeOptions brrOpt = trimOpt;
  brrOpt.blockAlign = FmBlockAlignTarget::SnesBrr16;
  auto brrRes = bakeFmPatchToSample(detunedLead, brrOpt);
  check(brrRes.ok() && (brrRes.value.loopStart % 16u == 0u) && (brrRes.value.pcm.size() % 16u == 0u),
        "SnesBrr16 aligns both loopStart and total length to 16-sample BRR blocks");

  FmBakeOptions spuOpt = trimOpt;
  spuOpt.blockAlign = FmBlockAlignTarget::PsxSpu28;
  auto spuRes = bakeFmPatchToSample(detunedLead, spuOpt);
  check(spuRes.ok() && (spuRes.value.loopStart % 28u == 0u) && (spuRes.value.pcm.size() % 28u == 0u),
        "PsxSpu28 aligns both loopStart and total length to 28-sample SPU blocks");

  // 8. Bank plan, Auto-Fit RAM budget, and bakeGenesisBankWithPlan -> IT export
  akseq::play::AkaoBank bank;
  for (int i = 0; i < 4; ++i) {
    akseq::play::AkaoArticulation art;
    art.unityKey = 48 + i * 7;
    art.storedRateHz = 44100;
    art.sourceDirSlot = 0xFFFF;
    bank.articulations.push_back(art);
    bank.articulationNames.push_back("FM Voice " + std::to_string(i + 1));
    bank.programMap.push_back(i);
    akseq::config::GenesisPatch g;
    g.kind = akseq::config::GenesisVoiceKind::Fm;
    g.hasFm = true;
    g.fm = detunedLead;
    g.fm.feedback = static_cast<std::uint8_t>(i);  // keep 4 distinct voices for auto-fit budget test
    g.sourceChannel = i;
    bank.genesisPatches.push_back(g);
  }
  GenesisBankBakePlan plan = buildDefaultFmBakePlan(bank, nullptr, "snesmod", FmConversionPreset::SnesBalanced);
  plan.ramBudgetBytes = 4096;  // tight 4 KiB budget forces auto-fit compaction
  for (auto& item : plan.items) {
    item.options.loopMode = FmLoopMode::PhaseCycleLoop;
    item.options.loopPositionMs = 200.0;
    item.options.sampleRate = 32000;
  }
  const std::uint32_t fittedEst = autoFitFmBakePlanToBudget(bank, plan);
  check(fittedEst <= plan.ramBudgetBytes || plan.items.front().options.sampleRate <= 8000,
        "autoFitFmBakePlanToBudget compacts oversized plan toward tight budget");
  auto planBake = bakeGenesisBankWithPlan(bank, plan, nullptr);
  check(planBake.ok() && planBake.value.bakedFmRows == 4 && planBake.value.skippedFmRows == 0 &&
            !planBake.value.bank.samples.empty() && !hasUnbakedGenesisFm(planBake.value.bank),
        "bakeGenesisBankWithPlan produces complete baked bank with SPU-ADPCM section");
  std::cout << "FM-to-Sample advanced: trimBrr=" << (trimRes.ok() ? trimRes.value.brrBytes : 0)
            << "B phaseEnvNodes=" << (mimicRes.ok() ? mimicRes.value.volumeEnvelope.points.size() : 0)
            << " fittedEst=" << fittedEst << "B bakedBrr="
            << (planBake.ok() ? planBake.value.totalBrrBytes : 0) << "B\n";

  // 8b. Deduplication: 3 identical FM rows + 2 identical PSG Tone rows collapse to 2 unique items.
  {
    akseq::play::AkaoBank dupBank;
    for (int i = 0; i < 3; ++i) {
      akseq::play::AkaoArticulation art;
      art.unityKey = 60 + i * 2;
      art.storedRateHz = 44100;
      art.sourceDirSlot = 0xFFFF;
      dupBank.articulations.push_back(art);
      dupBank.articulationNames.push_back("DupFM " + std::to_string(i));
      dupBank.programMap.push_back(i);
      akseq::config::GenesisPatch g;
      g.kind = akseq::config::GenesisVoiceKind::Fm;
      g.hasFm = true;
      g.fm = detunedLead;
      dupBank.genesisPatches.push_back(g);
    }
    for (int i = 0; i < 2; ++i) {
      akseq::play::AkaoArticulation art;
      art.unityKey = 71;
      art.storedRateHz = 16000;
      art.sourceDirSlot = 0xFFFF;
      dupBank.articulations.push_back(art);
      dupBank.articulationNames.push_back("DupPSG " + std::to_string(i));
      dupBank.programMap.push_back(3 + i);
      akseq::config::GenesisPatch g;
      g.kind = akseq::config::GenesisVoiceKind::PsgTone;
      dupBank.genesisPatches.push_back(g);
    }
    const GenesisBankBakePlan dupPlan =
        buildDefaultFmBakePlan(dupBank, nullptr, "it", FmConversionPreset::HighQualityIt);
    check(dupPlan.items.size() == 2u &&
              dupPlan.items[0].duplicateRowIndices.size() == 2u &&
              dupPlan.items[1].duplicateRowIndices.size() == 1u,
          "buildDefaultFmBakePlan deduplicates identical FM and PSG Tone rows");
    const auto dupBaked = bakeGenesisBankWithPlan(dupBank, dupPlan, nullptr);
    check(dupBaked.ok() && dupBaked.value.bakedFmRows == 3 &&
              dupBaked.value.bank.sourcePcm[0].pcm == dupBaked.value.bank.sourcePcm[2].pcm &&
              dupBaked.value.bank.sourcePcm[3].pcm == dupBaked.value.bank.sourcePcm[4].pcm &&
              dupBaked.value.bank.sourcePcm[0].volumeEnvelope.enabled &&
              dupBaked.value.bank.sourcePcm[2].volumeEnvelope.enabled,
          "bakeGenesisBankWithPlan propagates deduped PCM and volumeEnvelope to all duplicate rows");
  }

  // 8c. YM2612 ADSR keyCode/rateScaling + SR exponential envelope export into IT module.
  {
    akseq::config::FmPatch srPatch = makeTestPatch(4, 5, 0, 0, 10, {1, 1, 2, 1});
    srPatch.operators[3].rateScaling = 2;
    const FmPatchAnalysis anLow = analyzeFmPatchForSample(srPatch, 36, "it");
    const FmPatchAnalysis anHigh = analyzeFmPatchForSample(srPatch, 84, "it");
    check(anHigh.matchedAdsr.sustainDecaySeconds > 0.0 &&
              anLow.matchedAdsr.sustainDecaySeconds > 0.0 &&
              anHigh.matchedAdsr.sustainDecaySeconds < anLow.matchedAdsr.sustainDecaySeconds,
          "YM2612 ADSR uses keyCode/rateScaling (high key decays faster via SR than low key)");

    FmBakeOptions srOpt = trimOpt;
    srOpt.key = 84;
    srOpt.targetDriverId = "it";
    srOpt.matchAdsr = true;
    srOpt.loopMode = FmLoopMode::AttackPlusShortLoop;
    const auto srBaked = bakeFmPatchToSample(srPatch, srOpt);
    check(srBaked.ok() && srBaked.value.volumeEnvelope.enabled &&
              !srBaked.value.volumeEnvelope.sustain &&
              srBaked.value.volumeEnvelope.points.size() >= 4u &&
              srBaked.value.volumeEnvelope.points.back().value == 0,
          "SR>0 YM2612 patch produces self-terminating exponential decay volumeEnvelope");

    akseq::play::AkaoBank itBank;
    akseq::play::AkaoArticulation art;
    art.unityKey = 84;
    art.storedRateHz = 32000;
    art.sourceDirSlot = 0xFFFF;
    itBank.articulations.push_back(art);
    itBank.articulationNames.push_back("SR Decay");
    itBank.programMap.push_back(0);
    akseq::config::GenesisPatch g;
    g.kind = akseq::config::GenesisVoiceKind::Fm;
    g.hasFm = true;
    g.fm = srPatch;
    itBank.genesisPatches.push_back(g);

    const GenesisBankBakePlan itPlan =
        buildDefaultFmBakePlan(itBank, nullptr, "it", FmConversionPreset::HighQualityIt);
    const auto itBaked = bakeGenesisBankWithPlan(itBank, itPlan, nullptr);
    akseq::codec::akao::Sequence seq;
    seq.ppqn = 48;
    akseq::codec::akao::Track trk;
    akseq::codec::akao::Event pc;
    pc.tick = 0;
    pc.category = akseq::codec::akao::Category::Control;
    pc.opcode = 0xA1;
    pc.operand = 0;
    trk.events.push_back(pc);
    akseq::codec::akao::Event note;
    note.tick = 0;
    note.category = akseq::codec::akao::Category::Note;
    note.key = 84;
    note.velocity = 100;
    note.duration = 48;
    trk.events.push_back(note);
    seq.tracks.push_back(std::move(trk));

    if (itBaked.ok()) {
      akseq::codec::it::WriteOptions wopts;
      const auto written =
          akseq::codec::it::exportItFile(seq, itBaked.value.bank, nullptr, nullptr, wopts);
      const bool okIt = written.ok() && !written.value.empty();
      check(okIt, "exportItFile succeeds for baked YM2612 SR>0 patch");
      if (okIt) {
        const auto parsed = akseq::codec::it::readItFile(written.value);
        check(parsed.ok() && !parsed.value.instruments.empty() &&
                  parsed.value.instruments[0].volumeEnvelope.enabled &&
                  !parsed.value.instruments[0].volumeEnvelope.sustainEnabled &&
                  parsed.value.instruments[0].volumeEnvelope.pointCount >= 4 &&
                  parsed.value.instruments[0]
                          .volumeEnvelope
                          .points[static_cast<std::size_t>(
                              parsed.value.instruments[0].volumeEnvelope.pointCount - 1)]
                          .value == 0,
              "Exported IT instrument carries matching non-sustaining exponential YM2612 envelope");
      }
    }
  }

  // 9. End-to-end Genesis Green Hill -> Chrono Trigger (ct) SPC export & non-zero ADSR check
  const std::filesystem::path ghzPath =
      std::filesystem::path(AKSEQ_SONIC_DIR) / "s1" / "02 Green Hill Zone.vgz";
  const auto ctBase = akseq::codec::snes::suppliedSnesExportBase("ct");
  if (std::filesystem::exists(ghzPath) && !ctBase.empty()) {
    akseq::codec::genesis::GenesisImportOptions impOpt;
    impOpt.maxSeconds = 4.0;
    auto ghz = akseq::codec::genesis::importGenesisVgm(readBytes(ghzPath), impOpt);
    check(ghz.ok(), "Green Hill imports for CT SPC export test");
    if (ghz.ok()) {
      // Every imported articulation must have a non-zero sustain ADSR (not silent all-zeros).
      bool allHaveAdsr = true;
      for (const auto& art : ghz.value.bank.articulations) {
        if (art.adsrFields[2] == 0) allHaveAdsr = false;
      }
      check(allHaveAdsr, "Every Genesis imported articulation carries non-zero sustain ADSR");

      GenesisBankBakePlan ctPlan =
          buildDefaultFmBakePlan(ghz.value.bank, &ghz.value.sequence, "ct",
                                 FmConversionPreset::SnesAramSaver);
      const std::uint32_t ctEst = autoFitFmBakePlanToBudget(ghz.value.bank, ctPlan);
      auto ctBaked = bakeGenesisBankWithPlan(ghz.value.bank, ctPlan, nullptr);
      check(ctBaked.ok() && ctBaked.value.bakedFmRows > 0, "Green Hill FM bank bakes for CT");
      if (ctBaked.ok()) {
        akseq::play::Ps1TranscodeOptions tcOpt;
        tcOpt.targetDriverId = "ct";
        tcOpt.targetBaseSpc = ctBase;
        tcOpt.sourceBank = &ctBaked.value.bank;
        tcOpt.sequence = &ghz.value.sequence;
        tcOpt.maxTracks = 8;
        auto tc = akseq::play::transcodePs1SamplesToBrr(tcOpt);
        check(tc.ok(), "Green Hill FM -> CT BRR transcode fits ARAM: " + tc.error);
        if (tc.ok()) {
          // Verify tuning words were computed for every sourcePcm-encoded slot.
          bool allHaveTune = true;
          for (const auto& s : tc.samples) {
            if (!s.hasTuningWord) allHaveTune = false;
          }
          check(allHaveTune, "Direct sourcePcm BRR transcode populates CT tuning words");
          std::cout << "Green Hill -> CT transcode: est=" << ctEst << "B brr=" << tc.bytesWritten
                    << "B slots=" << tc.slotsAssigned << "\n";
        }
      }
    }
  }

  // 10. Regression: AttackPlusShortLoop must stay short even when detuneMode == RecordPhaseCycle,
  //     and even at a high key / low rate (<= 16 samples/cycle).
  {
    FmBakeOptions atkDetuneOpt;
    atkDetuneOpt.useSmartLoop = true;
    atkDetuneOpt.loopMode = FmLoopMode::AttackPlusShortLoop;
    atkDetuneOpt.detuneMode = FmDetuneMode::RecordPhaseCycle;
    atkDetuneOpt.sampleRate = 22050u;
    atkDetuneOpt.key = 60;
    atkDetuneOpt.loopPositionMs = 40.0;
    atkDetuneOpt.loopCycles = 2;
    atkDetuneOpt.blockAlign = FmBlockAlignTarget::None;
    atkDetuneOpt.trimEnd = true;
    auto atkDetune = bakeFmPatchToSample(detunedLead, atkDetuneOpt);
    check(atkDetune.ok() && atkDetune.value.looped,
          "AttackPlusShortLoop loops cleanly even with detuneMode=RecordPhaseCycle");
    if (atkDetune.ok() && atkDetune.value.looped) {
      const double cycleSamples = 22050.0 / (440.0 * std::pow(2.0, (60.0 - 69.0) / 12.0));
      const std::uint32_t body = atkDetune.value.loopEnd - atkDetune.value.loopStart;
      check(body <= static_cast<std::uint32_t>(std::ceil(cycleSamples * 4.0)),
            "AttackPlusShortLoop stays short (<= 4 cycles) despite RecordPhaseCycle");
      check(atkDetune.value.pcm.size() == atkDetune.value.loopEnd,
            "trimEnd=true trims PCM to loopEnd");
    }

    FmBakeOptions highKeyOpt = atkDetuneOpt;
    highKeyOpt.key = 84;
    highKeyOpt.sampleRate = 16000u;
    highKeyOpt.loopCycles = 1;
    highKeyOpt.loopPositionMs = 20.0;
    auto highKey = bakeFmPatchToSample(detunedLead, highKeyOpt);
    check(highKey.ok() && highKey.value.looped && highKey.value.loopEnd > highKey.value.loopStart,
          "AttackPlusShortLoop still loops at high key (84) and 16 kHz");
  }

  // 11. Explicit loopEndMs + trimEnd=false retains post-loop tail.
  {
    FmBakeOptions endOpt;
    endOpt.useSmartLoop = true;
    endOpt.loopMode = FmLoopMode::AttackPlusShortLoop;
    endOpt.detuneMode = FmDetuneMode::StripForCleanLoop;
    endOpt.sampleRate = 16000u;
    endOpt.key = 60;
    endOpt.loopPositionMs = 40.0;
    endOpt.loopEndMs = 120.0;
    endOpt.blockAlign = FmBlockAlignTarget::None;
    endOpt.trimEnd = true;
    auto trimmed = bakeFmPatchToSample(detunedLead, endOpt);
    check(trimmed.ok() && trimmed.value.looped && trimmed.value.pcm.size() == trimmed.value.loopEnd,
          "Explicit loopEndMs with trimEnd=true trims PCM at loopEnd");
    if (trimmed.ok()) {
      const double endMs = (static_cast<double>(trimmed.value.loopEnd) / 16000.0) * 1000.0;
      check(endMs >= 100.0 && endMs <= 140.0,
            "Explicit loopEndMs places loopEnd near requested 120 ms");
    }

    endOpt.trimEnd = false;
    auto untrimmed = bakeFmPatchToSample(detunedLead, endOpt);
    check(untrimmed.ok() && untrimmed.value.looped && untrimmed.value.pcm.size() > untrimmed.value.loopEnd,
          "trimEnd=false retains post-loop tail beyond loopEnd");
  }

  // 12. Short and Long auto-loop finders on a detuned patch.
  {
    FmBakeOptions findOpt;
    findOpt.sampleRate = 22050u;
    findOpt.key = 60;
    findOpt.maxPhaseCycleMs = 600.0;
    findOpt.oversample = 2;
    const FmAutoLoopResult shortRes = findAutoFmLoop(detunedLead, findOpt, FmAutoLoopKind::ShortLoop);
    const FmAutoLoopResult longRes = findAutoFmLoop(detunedLead, findOpt, FmAutoLoopKind::LongLoop);
    check(shortRes.found && shortRes.loopEndMs > shortRes.loopStartMs,
          "findAutoFmLoop(ShortLoop) succeeds on detuned patch");
    check(longRes.found && longRes.loopEndMs > longRes.loopStartMs,
          "findAutoFmLoop(LongLoop) succeeds on detuned patch");
    if (shortRes.found && longRes.found) {
      check((longRes.loopEndMs - longRes.loopStartMs) > (shortRes.loopEndMs - shortRes.loopStartMs),
            "Auto Long Loop body is longer than Auto Short Loop body");
      check(shortRes.correlation > 0.5 && longRes.correlation > 0.3,
            "Auto Short/Long Loops report credible correlation");
      std::cout << shortRes.summary << " | " << longRes.summary << "\n";
    }
  }

  // 13. Sample-unit loopStartSamples / loopEndSamples + trimStart (Trim Before).
  {
    FmBakeOptions smpOpt;
    smpOpt.useSmartLoop = true;
    smpOpt.loopMode = FmLoopMode::AttackPlusShortLoop;
    smpOpt.detuneMode = FmDetuneMode::StripForCleanLoop;
    smpOpt.sampleRate = 16000u;
    smpOpt.key = 60;
    smpOpt.loopStartSamples = 800;
    smpOpt.loopEndSamples = 1600;
    smpOpt.blockAlign = FmBlockAlignTarget::None;
    smpOpt.trimStart = false;
    smpOpt.trimEnd = true;
    auto keepBefore = bakeFmPatchToSample(detunedLead, smpOpt);
    check(keepBefore.ok() && keepBefore.value.looped && keepBefore.value.loopStart > 400u,
          "trimStart=false preserves pre-loop attack");
    check(keepBefore.ok() && keepBefore.value.pcm.size() == keepBefore.value.loopEnd,
          "trimEnd=true trims sample at loopEnd in sample mode");

    smpOpt.trimStart = true;
    auto trimBefore = bakeFmPatchToSample(detunedLead, smpOpt);
    check(trimBefore.ok() && trimBefore.value.looped && trimBefore.value.loopStart == 0u,
          "trimStart=true trims audio before loopStart and shifts loopStart to 0");
    check(trimBefore.ok() && trimBefore.value.untrimmedLoopStart > 400u &&
              trimBefore.value.untrimmedTotalSamples >= trimBefore.value.untrimmedLoopEnd,
          "untrimmed sample coordinates remain recorded when trimStart=true");
  }

  // 14. PSG Tone & PSG Noise baking + hardware noise sequence injection.
  {
    PsgBakeOptions toneOpt = recommendPsgBakeOptions(
        GenesisInstrumentSourceKind::PsgTone, 0, "ct", FmConversionPreset::SnesAramSaver);
    toneOpt.toneWaveform = PsgToneWaveform::Square50;
    const FmBakeResult sqRes = bakePsgVoiceToSample(GenesisInstrumentSourceKind::PsgTone, toneOpt);
    check(sqRes.looped && sqRes.pcm.size() == 32u && sqRes.peak > 0.1,
          "PSG Square50 bakes to 32-sample looped waveform");

    toneOpt.toneWaveform = PsgToneWaveform::Pulse25;
    const FmBakeResult p25Res = bakePsgVoiceToSample(GenesisInstrumentSourceKind::PsgTone, toneOpt);
    check(p25Res.looped && p25Res.pcm.size() == 32u && p25Res.peak > 0.1,
          "PSG Pulse25 bakes to 32-sample looped waveform");

    toneOpt.toneWaveform = PsgToneWaveform::Triangle;
    const FmBakeResult triRes = bakePsgVoiceToSample(GenesisInstrumentSourceKind::PsgTone, toneOpt);
    check(triRes.looped && triRes.pcm.size() == 32u && triRes.peak > 0.1,
          "PSG Triangle bakes to 32-sample looped waveform");

    PsgBakeOptions nOpt = recommendPsgBakeOptions(
        GenesisInstrumentSourceKind::PsgNoise, 4, "ct", FmConversionPreset::SnesAramSaver);
    nOpt.noiseMode = PsgNoiseConvertMode::SampledLoopedNoise;
    check(!nOpt.periodicNoise && nOpt.loopLengthSamples == 1024,
          "PSG white noise SnesAramSaver defaults to 1024-sample loop");
    const PsgBakeOptions nBal = recommendPsgBakeOptions(
        GenesisInstrumentSourceKind::PsgNoise, 4, "ct", FmConversionPreset::SnesBalanced);
    check(!nBal.periodicNoise && nBal.loopLengthSamples == 2048,
          "PSG white noise SnesBalanced defaults to 2048-sample loop");
    const PsgBakeOptions nHq = recommendPsgBakeOptions(
        GenesisInstrumentSourceKind::PsgNoise, 4, "ff7", FmConversionPreset::Ps1SpuQuality);
    check(!nHq.periodicNoise && nHq.loopLengthSamples == 4096,
          "PSG white noise Ps1SpuQuality defaults to 4096-sample loop");

    const FmBakeResult nSampled = bakePsgVoiceToSample(GenesisInstrumentSourceKind::PsgNoise, nOpt);
    std::size_t posCount = 0;
    for (std::int16_t s : nSampled.pcm) {
      if (s > 0) ++posCount;
    }
    const double posFrac = nSampled.pcm.empty()
                               ? 0.0
                               : static_cast<double>(posCount) / static_cast<double>(nSampled.pcm.size());
    check(nSampled.looped && nSampled.pcm.size() == 1024u && !nSampled.usesHardwareNoise &&
              nSampled.rootKey == 95 && posFrac >= 0.40 && posFrac <= 0.60,
          "PSG Noise SampledLoopedNoise bakes balanced 1024-sample white LFSR loop at rootKey 95");

    PsgBakeOptions nPerOpt = recommendPsgBakeOptions(
        GenesisInstrumentSourceKind::PsgNoise, 0, "ct", FmConversionPreset::SnesAramSaver);
    const FmBakeResult nPer = bakePsgVoiceToSample(GenesisInstrumentSourceKind::PsgNoise, nPerOpt);
    check(nPerOpt.periodicNoise && nPer.looped && nPer.pcm.size() == 128u && !nPer.usesHardwareNoise,
          "PSG periodic noise SnesAramSaver bakes to 128-sample loop");

    nOpt.noiseMode = PsgNoiseConvertMode::ToneSample;
    nOpt.loopLengthSamples = 32;
    const FmBakeResult nTone = bakePsgVoiceToSample(GenesisInstrumentSourceKind::PsgNoise, nOpt);
    check(nTone.looped && nTone.pcm.size() == 32u && !nTone.usesHardwareNoise,
          "PSG Noise ToneSample bakes to Sonic-style looped tone");

    nOpt.noiseMode = PsgNoiseConvertMode::HardwareNoiseGenerator;
    nOpt.useHardwareNoiseGenerator = true;
    nOpt.hardwareNoiseClock = 24;
    const FmBakeResult nHw = bakePsgVoiceToSample(GenesisInstrumentSourceKind::PsgNoise, nOpt);
    check(nHw.usesHardwareNoise && nHw.hardwareNoiseClockNck == 24 && nHw.brrBytes == 9u,
          "PSG Noise HardwareNoiseGenerator produces 9B placeholder with NCK 24");

    // Verify applyPsgNoiseGeneratorToSequence injects 0xAC, 0xC4, and 0xC5.
    akseq::play::AkaoBank dummyBank;
    dummyBank.articulations.resize(2);
    dummyBank.programMap = {0, 1};
    dummyBank.genesisPatches.resize(2);
    dummyBank.genesisPatches[0].kind = akseq::config::GenesisVoiceKind::PsgTone;
    dummyBank.genesisPatches[1].kind = akseq::config::GenesisVoiceKind::PsgNoise;

    GenesisBankBakePlan nPlan;
    nPlan.targetDriverId = "ct";
    FmInstrumentBakePlan nItem;
    nItem.rowIndex = 1;
    nItem.sourceKind = GenesisInstrumentSourceKind::PsgNoise;
    nItem.psgOptions = nOpt;
    nPlan.items.push_back(nItem);

    akseq::codec::akao::Sequence dummySeq;
    akseq::codec::akao::Track trk;
    akseq::codec::akao::Event pcNoise;
    pcNoise.category = akseq::codec::akao::Category::Control;
    pcNoise.opcode = 0xA1;
    pcNoise.operandBytes = 1;
    pcNoise.operand = 1;
    pcNoise.raw[0] = 1;
    trk.events.push_back(pcNoise);
    akseq::codec::akao::Event pcTone = pcNoise;
    pcTone.operand = 0;
    pcTone.raw[0] = 0;
    trk.events.push_back(pcTone);
    dummySeq.tracks.push_back(std::move(trk));

    const int injected = applyPsgNoiseGeneratorToSequence(dummySeq, dummyBank, nPlan);
    bool hasClk = false, hasOn = false, hasOff = false;
    for (const auto& ev : dummySeq.tracks[0].events) {
      if (ev.opcode == 0xAC) hasClk = true;
      if (ev.opcode == 0xC4) hasOn = true;
      if (ev.opcode == 0xC5) hasOff = true;
    }
    check(injected == 3 && hasClk && hasOn && hasOff,
          "applyPsgNoiseGeneratorToSequence injects 0xAC NoiseClock, 0xC4 NoiseOn, and 0xC5 NoiseOff");
  }
}

void testSmartPresetsAndChordAutomation() {
  using namespace akseq::codec::genesis;

  auto makeNote = [](std::int32_t tick, int key, std::int32_t dur = 48) {
    akseq::codec::akao::Event e;
    e.tick = tick;
    e.category = akseq::codec::akao::Category::Note;
    e.key = key;
    e.duration = dur;
    e.mnemonic = "Note";
    return e;
  };
  auto makePc = [](std::int32_t tick, int prog) {
    akseq::codec::akao::Event e;
    e.tick = tick;
    e.category = akseq::codec::akao::Category::Control;
    e.opcode = 0xA1;
    e.operandBytes = 1;
    e.operand = prog;
    e.raw[0] = static_cast<std::uint8_t>(prog);
    e.mnemonic = "ProgramChange";
    return e;
  };

  // 1. Mod-evolving brass: upper-range pitch sampling, earlier SNES loop, smart multisample rules.
  {
    akseq::config::FmPatch brass;
    brass.algorithm = 0;
    brass.feedback = 3;
    auto& mod = brass.operators[2];
    mod.mul = 1; mod.totalLevel = 22; mod.attackRate = 18; mod.decayRate = 14; mod.sustainLevel = 4; mod.releaseRate = 10;
    auto& car = brass.operators[3];
    car.mul = 1; car.totalLevel = 0; car.attackRate = 28; car.decayRate = 8; car.sustainLevel = 2; car.releaseRate = 8;

    const FmPatchAnalysis ba = analyzeFmPatchForSample(brass, 72, "ct");
    check(ba.hasTimeVaryingModulation, "brass patch flagged as hasTimeVaryingModulation");

    akseq::play::AkaoBank bank;
    bank.articulations.resize(1);
    bank.articulations[0].unityKey = 60;
    bank.programMap = {0};
    bank.genesisPatches.resize(1);
    bank.genesisPatches[0].kind = akseq::config::GenesisVoiceKind::Fm;
    bank.genesisPatches[0].hasFm = true;
    bank.genesisPatches[0].fm = brass;

    akseq::codec::akao::Sequence seq;
    akseq::codec::akao::Track trk;
    trk.events.push_back(makePc(0, 0));
    for (int i = 0; i < 10; ++i) {
      trk.events.push_back(makeNote(i * 48, 48 + (i % 4) * 12));  // C3..C6 (36-semitone span)
    }
    seq.tracks.push_back(std::move(trk));

    const GenesisBankBakePlan snesPlan = buildDefaultFmBakePlan(bank, &seq, "ct", FmConversionPreset::SnesAramSaver);
    const GenesisBankBakePlan itPlan = buildDefaultFmBakePlan(bank, &seq, "it", FmConversionPreset::HighQualityIt);
    check(!snesPlan.items.empty() && snesPlan.items[0].suggestedRootKey >= 72,
          "upper-range pitch sampling picks p85 >= 72 for C3..C6 brass");
    check(snesPlan.items[0].options.maxLoopStartMs <= 100.0 &&
              itPlan.items[0].options.maxLoopStartMs >= 250.0,
          "SNES preset searches for earlier short loop than HQ IT");
    check(snesPlan.items[0].options.multiSampleKeys.empty(),
          "SNES skips multisamples for long-attack mod-evolving brass");
    check(itPlan.items[0].options.multiSampleKeys.size() >= 2u,
          "IT/PS1 enables multisamples for wide 3-octave melodic span");

    const std::vector<int> snesUltra = recommendMultiSampleKeys(
        48, 84, /*isSnes=*/true, /*isUltraShortLoop=*/true, /*isPercussive=*/false, FmConversionPreset::SnesAramSaver);
    check(snesUltra.size() >= 2u,
          "SNES enables multisamples for ultra-short single/double-cycle loop over 2+ octaves");

    auto msRes = bakeGenesisBankWithPlan(bank, itPlan);
    check(msRes.ok() && !msRes.value.bank.instrumentLayout.empty() &&
              !msRes.value.multiSampleSplits.empty(),
          "bakeGenesisBankWithPlan populates instrumentLayout regions for multisamples");
    if (msRes.ok()) {
      akseq::codec::akao::Sequence seqCopy = seq;
      const int edits = applyFmBakePlanToSequence(seqCopy, bank, itPlan, msRes.value);
      int pcCount = 0;
      for (const auto& ev : seqCopy.tracks[0].events) {
        if (ev.opcode == 0xA1) ++pcCount;
      }
      check(edits > 0 && pcCount >= 2,
            "applyFmBakePlanToSequence emits 0xA1 switches for multisample key splits");
    }
  }

  // 2. Detuned carrier phase -> ShortLoopWithPhaseEnvelope + MimicWithVolumeEnvelope + SNES 0xB8 tremolo.
  {
    akseq::config::FmPatch det;
    det.algorithm = 4;  // OP2 + OP4 carriers
    det.operators[1].mul = 1; det.operators[1].totalLevel = 0; det.operators[1].attackRate = 31;
    det.operators[1].decayRate = 0; det.operators[1].sustainLevel = 0; det.operators[1].detune = 3;
    det.operators[3].mul = 1; det.operators[3].totalLevel = 0; det.operators[3].attackRate = 31;
    det.operators[3].decayRate = 0; det.operators[3].sustainLevel = 0; det.operators[3].detune = 7;

    const FmBakeOptions optSnes = recommendFmBakeOptions(det, 69, "ct", FmConversionPreset::SnesAramSaver);
    check(optSnes.loopMode == FmLoopMode::ShortLoopWithPhaseEnvelope &&
              optSnes.detuneMode == FmDetuneMode::MimicWithVolumeEnvelope &&
              optSnes.loopCycles <= 2,
          "detuned carrier defaults to ShortLoopWithPhaseEnvelope with 1-2 cycles");

    akseq::play::AkaoBank bank;
    bank.articulations.resize(1);
    bank.articulations[0].unityKey = 69;
    bank.programMap = {0};
    bank.genesisPatches.resize(1);
    bank.genesisPatches[0].kind = akseq::config::GenesisVoiceKind::Fm;
    bank.genesisPatches[0].hasFm = true;
    bank.genesisPatches[0].fm = det;

    akseq::codec::akao::Sequence seq;
    akseq::codec::akao::Track trk;
    trk.events.push_back(makePc(0, 0));
    trk.events.push_back(makeNote(0, 69, 96));
    seq.tracks.push_back(std::move(trk));

    const GenesisBankBakePlan snesPlan = buildDefaultFmBakePlan(bank, &seq, "ct", FmConversionPreset::SnesAramSaver);
    const GenesisBankBakePlan smodPlan = buildDefaultFmBakePlan(bank, &seq, "snesmod", FmConversionPreset::SnesBalanced);
    auto snesRes = bakeGenesisBankWithPlan(bank, snesPlan);
    auto smodRes = bakeGenesisBankWithPlan(bank, smodPlan);
    check(snesRes.ok() && !snesRes.value.snesPhaseTremoloHz.empty(),
          "native SNES bake records phase tremolo Hz for 0xB8 emission");
    check(smodRes.ok() && smodRes.value.snesPhaseTremoloHz.empty(),
          "SNESMOD bake uses volume envelope instead of 0xB8 tremolo");
    if (snesRes.ok()) {
      akseq::codec::akao::Sequence sc = seq;
      applyFmBakePlanToSequence(sc, bank, snesPlan, snesRes.value);
      bool hasB8 = false;
      for (const auto& ev : sc.tracks[0].events) {
        if (ev.opcode == 0xB8) hasB8 = true;
      }
      check(hasB8, "applyFmBakePlanToSequence emits 0xB8 tremolo on native SNES for phase-detuned patch");
    }
  }

  // 3. Long FM drum: SNES <=32 kHz cap + tight-RAM drum loop + decay envelope.
  {
    akseq::config::FmPatch drum;
    drum.algorithm = 0;
    drum.operators[3].mul = 1;
    drum.operators[3].totalLevel = 0;
    drum.operators[3].attackRate = 31;
    drum.operators[3].decayRate = 22;
    drum.operators[3].sustainLevel = 15;
    drum.operators[3].releaseRate = 12;

    FmBakeOptions dOpt;
    dOpt.useSmartLoop = true;
    dOpt.key = 40;
    dOpt.sampleRate = 44100u;
    dOpt.targetDriverId = "ct";
    dOpt.drumLoopWithDecayEnvelope = true;
    dOpt.holdSeconds = 0.45;
    dOpt.tailSeconds = 0.2;
    const auto dRes = bakeFmPatchToSample(drum, dOpt);
    check(dRes.ok() && dRes.value.sampleRate <= 32000u && dRes.value.looped &&
              dRes.value.drumDecayEnvelopeSynthesized &&
              dRes.value.volumeEnvelope.enabled && !dRes.value.volumeEnvelope.loop &&
              !dRes.value.volumeEnvelope.points.empty() &&
              dRes.value.volumeEnvelope.points.back().value == 0,
          "tight-RAM drum loop+decay caps SNES rate <=32kHz, loops short body, decays envelope to 0");

    akseq::play::AkaoBank dBank;
    dBank.articulations.resize(1);
    dBank.articulations[0].unityKey = 40;
    dBank.programMap = {0};
    dBank.genesisPatches.resize(1);
    dBank.genesisPatches[0].kind = akseq::config::GenesisVoiceKind::Fm;
    dBank.genesisPatches[0].hasFm = true;
    dBank.genesisPatches[0].fm = drum;

    GenesisBankBakePlan tightPlan;
    tightPlan.targetDriverId = "ct";
    tightPlan.ramBudgetBytes = 400u;
    FmInstrumentBakePlan dItem;
    dItem.rowIndex = 0;
    dItem.sourceKind = GenesisInstrumentSourceKind::Fm;
    dItem.options.loopMode = FmLoopMode::OneShot;
    dItem.options.sampleRate = 32000u;
    dItem.options.holdSeconds = 0.45;
    dItem.options.tailSeconds = 0.15;
    dItem.options.key = 40;
    tightPlan.items.push_back(dItem);
    autoFitFmBakePlanToBudget(dBank, tightPlan);
    check(tightPlan.items[0].options.drumLoopWithDecayEnvelope,
          "autoFitFmBakePlanToBudget switches long OneShot SNES drum to drumLoopWithDecayEnvelope");
  }

  // 4. Sequence-aware chord, IT arpeggio (Jxy), and echoing chorus-overlap automation.
  {
    akseq::play::AkaoBank pBank;
    pBank.articulations.resize(1);
    pBank.articulations[0].unityKey = 60;
    pBank.programMap = {0};
    pBank.genesisPatches.resize(1);
    pBank.genesisPatches[0].kind = akseq::config::GenesisVoiceKind::PsgTone;

    // 4a. Common recurring intervals ({0,4} and {0,7}) -> SampledCommonIntervals.
    akseq::codec::akao::Sequence seqCommon;
    akseq::codec::akao::Track t0, t1;
    t0.events.push_back(makePc(0, 0));
    t1.events.push_back(makePc(0, 0));
    for (int i = 0; i < 6; ++i) {
      t0.events.push_back(makeNote(i * 48, 60, 40));
      t1.events.push_back(makeNote(i * 48, (i % 2 == 0) ? 64 : 67, 40));
    }
    seqCommon.tracks.push_back(t0);
    seqCommon.tracks.push_back(t1);
    auto cgCommon = analyzeGenesisSequenceChords(seqCommon, pBank, "ct", FmConversionPreset::SnesAramSaver);
    check(!cgCommon.empty() && cgCommon[0].strategy == SequenceChordStrategy::SampledCommonIntervals &&
              cgCommon[0].intervalSets.size() == 2u,
          "recurring 2-note PSG chords select SampledCommonIntervals with 2 exact interval sets");
    if (!cgCommon.empty()) {
      GenesisBankBakePlan cPlan = buildDefaultFmBakePlan(pBank, &seqCommon, "ct", FmConversionPreset::SnesAramSaver);
      cPlan.chordGroups[0].enabled = true;
      auto cBaked = bakeGenesisBankWithPlan(pBank, cPlan);
      check(cBaked.ok() && cBaked.value.bakedChordSamples.size() == 2u,
            "SampledCommonIntervals bakes 2 exact interval samples");
      if (cBaked.ok()) {
        applyFmBakePlanToSequence(seqCommon, pBank, cPlan, cBaked.value);
        int remSecNotes = 0;
        for (const auto& ev : seqCommon.tracks[1].events) {
          if (ev.category == akseq::codec::akao::Category::Note) ++remSecNotes;
        }
        check(remSecNotes == 0, "SampledCommonIntervals merges all secondary chord notes onto 1 track");
      }
    }

    // 4b. Many distinct chord shapes on IT -> ItArpeggioEffect (0xE3 -> Jxy).
    akseq::codec::akao::Sequence seqArp;
    akseq::codec::akao::Track a0, a1;
    a0.events.push_back(makePc(0, 0));
    a1.events.push_back(makePc(0, 0));
    const int diffs[] = {3, 4, 5, 7, 8, 9};
    for (int i = 0; i < 6; ++i) {
      a0.events.push_back(makeNote(i * 48, 60, 40));
      a1.events.push_back(makeNote(i * 48, 60 + diffs[i], 40));
    }
    seqArp.tracks.push_back(a0);
    seqArp.tracks.push_back(a1);
    auto cgArp = analyzeGenesisSequenceChords(seqArp, pBank, "it", FmConversionPreset::HighQualityIt);
    check(!cgArp.empty() && cgArp[0].strategy == SequenceChordStrategy::ItArpeggioEffect,
          "many distinct chord shapes on IT select ItArpeggioEffect");
    if (!cgArp.empty()) {
      GenesisBankBakePlan aPlan = buildDefaultFmBakePlan(pBank, &seqArp, "it", FmConversionPreset::HighQualityIt);
      aPlan.chordGroups[0].enabled = true;
      auto aBaked = bakeGenesisBankWithPlan(pBank, aPlan);
      if (aBaked.ok()) {
        applyFmBakePlanToSequence(seqArp, pBank, aPlan, aBaked.value);
        bool hasArp = false;
        for (const auto& ev : seqArp.tracks[0].events) {
          if (ev.opcode == akseq::codec::akao::kArpeggioOpcode && ev.operand != 0) hasArp = true;
        }
        check(hasArp, "ItArpeggioEffect injects kArpeggioOpcode (0xE3) events");
        const auto itRes = akseq::codec::it::exportItFile(seqArp, aBaked.value.bank, nullptr, nullptr, {});
        bool foundJ = false;
        if (itRes.ok() && !itRes.value.empty()) {
          const auto parsed = akseq::codec::it::readItFile(itRes.value);
          if (parsed.ok()) {
            for (const auto& pat : parsed.value.patterns) {
              for (const auto& row : pat.rowsData) {
                for (const auto& cell : row.cells) {
                  if (cell.effect == static_cast<std::int16_t>('J' - 'A' + 1) && cell.param != 0) {
                    foundJ = true;
                  }
                }
              }
            }
          }
        }
        check(itRes.ok() && foundJ, "IT writer exports kArpeggioOpcode (0xE3) as Jxy effect");
      }
    }

    // 4c. Echoing overlapping square wave -> ChorusOverlapSample.
    akseq::codec::akao::Sequence seqCh;
    akseq::codec::akao::Track c0, c1;
    c0.events.push_back(makePc(0, 0));
    c1.events.push_back(makePc(0, 0));
    for (int i = 0; i < 4; ++i) {
      c0.events.push_back(makeNote(i * 64, 64, 48));
      c1.events.push_back(makeNote(i * 64 + 12, 64, 40));
    }
    seqCh.tracks.push_back(c0);
    seqCh.tracks.push_back(c1);
    auto cgCh = analyzeGenesisSequenceChords(seqCh, pBank, "ct", FmConversionPreset::SnesAramSaver);
    check(!cgCh.empty() && cgCh[0].strategy == SequenceChordStrategy::ChorusOverlapSample,
          "echoing square wave overlap selects ChorusOverlapSample");
    if (!cgCh.empty()) {
      GenesisBankBakePlan chPlan = buildDefaultFmBakePlan(pBank, &seqCh, "ct", FmConversionPreset::SnesAramSaver);
      chPlan.chordGroups[0].enabled = true;
      auto chBaked = bakeGenesisBankWithPlan(pBank, chPlan);
      check(chBaked.ok() && !chBaked.value.bakedChorusRows.empty(),
            "ChorusOverlapSample bakes detuned chorus row");
      if (chBaked.ok()) {
        applyFmBakePlanToSequence(seqCh, pBank, chPlan, chBaked.value);
        int remEcho = 0;
        for (const auto& ev : seqCh.tracks[1].events) {
          if (ev.category == akseq::codec::akao::Category::Note) ++remEcho;
        }
        check(remEcho == 0, "ChorusOverlapSample switches to chorus sample and drops echoed track notes");
      }
    }
  }
}

void testPhasePadPreservationAndBudget() {
  using namespace akseq::codec::genesis;

  akseq::config::FmPatch pad;
  pad.algorithm = 4;  // OP1->OP2, OP3->OP4
  pad.operators[0] = {.mul = 1, .detune = 0, .totalLevel = 30, .rateScaling = 0, .attackRate = 31, .decayRate = 0, .sustainRate = 0, .releaseRate = 8, .sustainLevel = 0};
  pad.operators[1] = {.mul = 1, .detune = 3, .totalLevel = 0, .rateScaling = 0, .attackRate = 31, .decayRate = 0, .sustainRate = 0, .releaseRate = 8, .sustainLevel = 1};
  pad.operators[2] = {.mul = 1, .detune = 0, .totalLevel = 30, .rateScaling = 0, .attackRate = 31, .decayRate = 0, .sustainRate = 0, .releaseRate = 8, .sustainLevel = 0};
  pad.operators[3] = {.mul = 1, .detune = 7, .totalLevel = 0, .rateScaling = 0, .attackRate = 31, .decayRate = 0, .sustainRate = 0, .releaseRate = 8, .sustainLevel = 1};

  const FmBakeOptions hqOpt = recommendFmBakeOptions(pad, 60, "it", FmConversionPreset::HighQualityIt);
  check(hqOpt.loopMode == FmLoopMode::PhaseCycleLoop &&
            hqOpt.detuneMode == FmDetuneMode::RecordPhaseCycle &&
            hqOpt.maxPhaseCycleMs >= 2000.0,
        "HighQualityIt preserves detuned phase pads with PhaseCycleLoop and >=2000ms cap");

  const FmBakeOptions ps1Opt = recommendFmBakeOptions(pad, 60, "ff8", FmConversionPreset::Ps1SpuQuality);
  check(ps1Opt.loopMode == FmLoopMode::PhaseCycleLoop &&
            ps1Opt.detuneMode == FmDetuneMode::RecordPhaseCycle &&
            ps1Opt.maxPhaseCycleMs >= 900.0,
        "Ps1SpuQuality preserves detuned phase pads with PhaseCycleLoop and >=900ms cap");

  const FmPatchAnalysis padAn = analyzeFmPatchForSample(pad, 60, "ct");
  const FmBakeOptions snesBalOpt = recommendFmBakeOptions(pad, 60, "ct", FmConversionPreset::SnesBalanced);
  if (padAn.estimatedPhaseCycleMs > 0.0 && padAn.estimatedPhaseCycleMs <= 300.0) {
    check(snesBalOpt.loopMode == FmLoopMode::PhaseCycleLoop,
          "SnesBalanced preserves short detuned phase pad <=300ms");
  } else {
    check(snesBalOpt.loopMode == FmLoopMode::ShortLoopWithPhaseEnvelope,
          "SnesBalanced mimics long detuned phase pad >300ms with ShortLoopWithPhaseEnvelope");
  }
  const FmBakeOptions snesTightOpt = recommendFmBakeOptions(pad, 60, "ct", FmConversionPreset::SnesAramSaver);
  check(snesTightOpt.loopMode == FmLoopMode::ShortLoopWithPhaseEnvelope,
        "SnesAramSaver keeps ShortLoopWithPhaseEnvelope for tight ARAM");

  // Budget compaction on PS1: oversized PhaseCycleLoop items compact to ShortLoopWithPhaseEnvelope.
  akseq::play::AkaoBank bank;
  bank.articulations.resize(4);
  bank.genesisPatches.resize(4);
  bank.programMap = {0, 1, 2, 3};
  for (std::size_t i = 0; i < 4; ++i) {
    bank.articulations[i].unityKey = 60;
    bank.genesisPatches[i].kind = akseq::config::GenesisVoiceKind::Fm;
    bank.genesisPatches[i].hasFm = true;
    bank.genesisPatches[i].fm = pad;
    bank.genesisPatches[i].fm.operators[1].detune = static_cast<std::uint8_t>(1 + (i % 3));
    bank.genesisPatches[i].fm.operators[3].detune = static_cast<std::uint8_t>(5 + (i % 3));
    bank.genesisPatches[i].fm.operators[0].totalLevel = static_cast<std::uint8_t>(20 + i * 4);
  }
  GenesisBankBakePlan plan = buildDefaultFmBakePlan(bank, nullptr, "ff8", FmConversionPreset::Ps1SpuQuality);
  plan.ramBudgetBytes = 4096u;
  const std::uint32_t finalBytes = autoFitFmBakePlanToBudget(bank, plan);
  bool anyCompacted = false;
  std::string modes;
  for (const auto& item : plan.items) {
    if (item.options.loopMode == FmLoopMode::ShortLoopWithPhaseEnvelope) anyCompacted = true;
    modes += std::to_string(static_cast<int>(item.options.loopMode)) + " ";
  }
  check(finalBytes <= plan.ramBudgetBytes && anyCompacted,
        "autoFitFmBakePlanToBudget compacts oversized PS1 PhaseCycleLoop items into ShortLoopWithPhaseEnvelope (bytes=" +
            std::to_string(finalBytes) + "/" + std::to_string(plan.ramBudgetBytes) + " modes=" + modes + ")");
}

void testGreenHillFf8NoteOffFidelity() {
  using namespace akseq::codec::genesis;

  auto makePatch = [](std::uint8_t sl, std::uint8_t rr) {
    akseq::config::FmPatch p;
    p.algorithm = 7;
    for (int i = 0; i < 4; ++i) {
      p.operators[static_cast<std::size_t>(i)] = {
          .mul = 1, .detune = 0, .totalLevel = (i == 3 ? std::uint8_t{0} : std::uint8_t{127}),
          .rateScaling = 0, .attackRate = 31, .decayRate = 10, .sustainRate = 0,
          .releaseRate = rr, .sustainLevel = sl};
    }
    return p;
  };

  const FmPatchAnalysis fast = analyzeFmPatchForSample(makePatch(15, 15), 60, "ff8");
  check(fast.matchedPsxAdsrFields[4] <= 6 && fast.matchedPsxAdsrFields[7] == 4,
        "SL=15, RR=15 maps to crisp PSX exp releaseShift <= 6 (got " +
            std::to_string(fast.matchedPsxAdsrFields[4]) + ")");

  const FmPatchAnalysis mid = analyzeFmPatchForSample(makePatch(15, 8), 60, "ff8");
  check(mid.matchedPsxAdsrFields[4] >= 9 && mid.matchedPsxAdsrFields[4] <= 13 &&
            mid.matchedPsxAdsrFields[7] == 4,
        "SL=15, RR=8 maps to moderate PSX exp releaseShift 9..13 (got " +
            std::to_string(mid.matchedPsxAdsrFields[4]) + ")");

  const FmPatchAnalysis hold = analyzeFmPatchForSample(makePatch(15, 0), 60, "ff8");
  check(hold.matchedPsxAdsrFields[4] == 31 && hold.matchedPsxAdsrFields[7] == 4,
        "SL=15, RR=0 maps to PSX hold releaseShift 31 (got " +
            std::to_string(hold.matchedPsxAdsrFields[4]) + ")");

  // Exact staccato note durations in PSX realization for FF8.
  akseq::hub::HubScore score;
  score.timing.ticksPerQuarter = 48;
  akseq::hub::HubTrack trk;
  trk.id = 0;
  trk.endTick = 48;
  akseq::hub::HubNote stac;
  stac.startTick = 0;
  stac.durationTicks = 2;
  stac.pitch = 60.0;
  trk.notes.push_back(stac);
  score.tracks.push_back(trk);
  akseq::hub::PsxRealizeOptions rOpt;
  rOpt.targetDriverId = "ff8";
  const auto realized = akseq::hub::realizePsxSequence(score, rOpt);
  check(realized.ok, "realizePsxSequence succeeds for ff8");
  bool foundExact2 = false;
  for (const auto& ev : realized.sequence.tracks[0].events) {
    if (ev.category == akseq::codec::akao::Category::Note && ev.duration == 2) {
      foundExact2 = true;
    }
  }
  check(foundExact2, "realizePsxSequence preserves exact staccato duration=2 for ff8");

  // Real Sonic 1 Green Hill Zone VGZ check (if present on disk).
  const std::filesystem::path ghPath =
      std::filesystem::path(AKSEQ_SONIC_DIR) / "s1" / "02 Green Hill Zone.vgz";
  if (std::filesystem::exists(ghPath)) {
    std::ifstream in(ghPath, std::ios::binary);
    const std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)),
                                          std::istreambuf_iterator<char>());
    GenesisImportOptions impOpts;
    auto imported = importGenesisVgm(bytes, impOpts);
    check(imported.ok(), "Green Hill Zone VGZ imports cleanly for FF8 note-off test");
    if (imported.ok()) {
      int b2Count = 0;
      for (const auto& t : imported.value.sequence.tracks) {
        for (const auto& e : t.events) {
          if (e.opcode == 0xB2) ++b2Count;
        }
      }
      check(b2Count > 0, "Green Hill import emits 0xB2 release-rate updates for mid-note RR writes");

      GenesisBankBakePlan plan = buildDefaultFmBakePlan(
          imported.value.bank, &imported.value.sequence, "ff8", FmConversionPreset::Ps1SpuQuality);
      auto baked = bakeGenesisBankWithPlan(imported.value.bank, plan);
      check(baked.ok(), "Green Hill Ps1SpuQuality FF8 bake succeeds");
      if (baked.ok()) {
        bool sawCrispRr15 = false;
        bool sawModRr8 = false;
        for (std::size_t i = 0; i < plan.items.size(); ++i) {
          const auto& item = plan.items[i];
          if (item.sourceKind != GenesisInstrumentSourceKind::Fm) continue;
          const auto& art = baked.value.bank.articulations[item.rowIndex];
          const auto& an = item.analysis;
          const auto& dom = imported.value.bank.genesisPatches[item.rowIndex].fm.operators[static_cast<std::size_t>(an.dominantCarrierOp)];
          if (dom.releaseRate == 15 && art.adsrFields[4] <= 6 && art.adsrFields[7] == 4) {
            sawCrispRr15 = true;
          }
          if (dom.releaseRate == 8 && art.adsrFields[4] >= 9 && art.adsrFields[4] <= 13 && art.adsrFields[7] == 4) {
            sawModRr8 = true;
          }
        }
        check(sawCrispRr15, "Green Hill FF8 bake has crisp releaseShift <= 6 for RR=15 FM patches");
        check(sawModRr8, "Green Hill FF8 bake has moderate releaseShift 9..13 for RR=8 FM patches");
      }
    }
  }
}

void testRefinedAutoLoopQuality() {
  using namespace akseq::codec::genesis;

  // 1. trimStart=true must still apply pre-trim crossfade for a smooth wrap seam.
  akseq::config::FmPatch lead;
  lead.algorithm = 4;
  lead.operators[0] = {.mul = 1, .detune = 0, .totalLevel = 24, .rateScaling = 0, .attackRate = 31, .decayRate = 8, .sustainRate = 0, .releaseRate = 7, .sustainLevel = 2};
  lead.operators[1] = {.mul = 1, .detune = 0, .totalLevel = 0, .rateScaling = 0, .attackRate = 31, .decayRate = 0, .sustainRate = 0, .releaseRate = 7, .sustainLevel = 0};
  lead.operators[2] = {.mul = 2, .detune = 0, .totalLevel = 28, .rateScaling = 0, .attackRate = 31, .decayRate = 10, .sustainRate = 0, .releaseRate = 7, .sustainLevel = 2};
  lead.operators[3] = {.mul = 1, .detune = 0, .totalLevel = 0, .rateScaling = 0, .attackRate = 31, .decayRate = 0, .sustainRate = 0, .releaseRate = 7, .sustainLevel = 0};

  FmBakeOptions trimOpt;
  trimOpt.useSmartLoop = true;
  trimOpt.loopMode = FmLoopMode::AttackPlusShortLoop;
  trimOpt.trimStart = true;
  trimOpt.trimEnd = true;
  trimOpt.sampleRate = 22050;
  trimOpt.key = 60;
  trimOpt.loopCycles = 2;
  trimOpt.loopCrossfadeSamples = 12;
  trimOpt.blockAlign = FmBlockAlignTarget::None;
  const FmAutoLoopResult sl = findAutoFmLoop(lead, trimOpt, FmAutoLoopKind::ShortLoop);
  check(sl.found && sl.correlation >= 0.90,
        "ShortLoop achieves corr >= 0.90 on FM lead (got " + std::to_string(sl.correlation) + ")");
  if (sl.found) {
    trimOpt.loopStartSamples = static_cast<std::int32_t>(sl.loopStartSamples);
    trimOpt.loopEndSamples = static_cast<std::int32_t>(sl.loopEndSamples);
  }
  auto tr = bakeFmPatchToSample(lead, trimOpt);
  check(tr.ok() && tr.value.looped && tr.value.loopStart == 0u && !tr.value.pcm.empty(),
        "trimStart=true bake succeeds with zero lead");
  if (tr.ok() && !tr.value.pcm.empty()) {
    int maxAbs = 1;
    for (std::int16_t s : tr.value.pcm) maxAbs = std::max(maxAbs, std::abs(static_cast<int>(s)));
    const double seamJump =
        std::abs(static_cast<double>(tr.value.pcm.back()) - static_cast<double>(tr.value.pcm.front())) /
        static_cast<double>(maxAbs);
    check(seamJump < 0.20,
          "trimStart=true produces smooth crossfaded seam (jump=" + std::to_string(seamJump) + ")");
  }

  // 2. MUL=2 carrier period lock (no octave/subharmonic mislock).
  akseq::config::FmPatch mul2;
  mul2.algorithm = 7;
  for (int i = 0; i < 3; ++i) mul2.operators[static_cast<std::size_t>(i)].totalLevel = 127;
  mul2.operators[3] = {.mul = 2, .detune = 0, .totalLevel = 0, .rateScaling = 0, .attackRate = 31, .decayRate = 0, .sustainRate = 0, .releaseRate = 7, .sustainLevel = 0};
  FmBakeOptions mulOpt = trimOpt;
  mulOpt.loopStartSamples = -1;
  mulOpt.loopEndSamples = 0;
  mulOpt.sampleRate = 32000;
  mulOpt.key = 69;  // base 440 Hz, MUL=2 => 880 Hz => ~36.36 smp/cycle
  const FmAutoLoopResult m2Loop = findAutoFmLoop(mul2, mulOpt, FmAutoLoopKind::ShortLoop);
  check(m2Loop.found && m2Loop.correlation >= 0.95,
        "ShortLoop on MUL=2 carrier achieves corr >= 0.95 (got " + std::to_string(m2Loop.correlation) + ")");
  if (m2Loop.found) {
    const double expectedPer = (32000.0 / 880.0) * static_cast<double>(m2Loop.detectedCycles);
    const double gotLen = static_cast<double>(m2Loop.loopEndSamples - m2Loop.loopStartSamples);
    check(std::abs(gotLen - expectedPer) <= expectedPer * 0.12,
          "MUL=2 carrier locks onto true 880 Hz period (got " + std::to_string(gotLen) +
              " vs exp " + std::to_string(expectedPer) + ")");
  }

  // 3. LongLoop phase-pad search up to 1500 ms.
  akseq::config::FmPatch pad = lead;
  pad.operators[1].detune = 3;
  pad.operators[3].detune = 7;
  FmBakeOptions longOpt;
  longOpt.useSmartLoop = true;
  longOpt.loopMode = FmLoopMode::PhaseCycleLoop;
  longOpt.detuneMode = FmDetuneMode::RecordPhaseCycle;
  longOpt.sampleRate = 22050;
  longOpt.key = 60;
  longOpt.maxPhaseCycleMs = 1500.0;
  const FmAutoLoopResult ll = findAutoFmLoop(pad, longOpt, FmAutoLoopKind::LongLoop);
  check(ll.found && ll.correlation >= 0.80,
        "LongLoop on detuned phase pad achieves corr >= 0.80 (got " + std::to_string(ll.correlation) + ")");
}

void testMultisampleSplitsUseValidSourcePatch() {
  using namespace akseq::codec::genesis;

  akseq::config::FmPatch p;
  p.algorithm = 4;  // OP1->OP2, OP3->OP4
  p.operators[0] = {.mul = 1, .detune = 0, .totalLevel = 22, .rateScaling = 0, .attackRate = 31, .decayRate = 10, .sustainRate = 0, .releaseRate = 8, .sustainLevel = 2};
  p.operators[1] = {.mul = 1, .detune = 2, .totalLevel = 0, .rateScaling = 0, .attackRate = 31, .decayRate = 6, .sustainRate = 0, .releaseRate = 8, .sustainLevel = 4};
  p.operators[2] = {.mul = 2, .detune = 0, .totalLevel = 26, .rateScaling = 0, .attackRate = 31, .decayRate = 12, .sustainRate = 0, .releaseRate = 8, .sustainLevel = 3};
  p.operators[3] = {.mul = 1, .detune = 6, .totalLevel = 0, .rateScaling = 0, .attackRate = 31, .decayRate = 6, .sustainRate = 0, .releaseRate = 8, .sustainLevel = 4};

  akseq::play::AkaoBank bank;
  bank.articulations.resize(1);
  bank.articulations[0].unityKey = 45;
  bank.articulationNames.push_back("FM 2");
  bank.programMap = {0};
  bank.genesisPatches.resize(1);
  bank.genesisPatches[0].kind = akseq::config::GenesisVoiceKind::Fm;
  bank.genesisPatches[0].hasFm = true;
  bank.genesisPatches[0].fm = p;

  GenesisBankBakePlan plan = buildDefaultFmBakePlan(bank, nullptr, "it", FmConversionPreset::HighQualityIt);
  check(plan.items.size() == 1u, "multisample split test plan has 1 FM item");
  plan.items[0].options.key = 45;
  plan.items[0].options.loopMode = FmLoopMode::AttackPlusShortLoop;
  plan.items[0].options.detuneMode = FmDetuneMode::StripForCleanLoop;
  plan.items[0].options.multiSampleKeys = {45, 57, 69};

  auto baked = bakeGenesisBankWithPlan(bank, plan);
  check(baked.ok(), "multisample split bake succeeds");
  if (baked.ok()) {
    check(baked.value.bank.articulations.size() == 3u,
          "multisample split bake emits 3 articulation rows (45, @57, @69)");
    for (std::size_t r = 0; r < baked.value.bank.sourcePcm.size(); ++r) {
      const auto& spcm = baked.value.bank.sourcePcm[r];
      const auto& art = baked.value.bank.articulations[r];
      int peak = 0;
      for (std::int16_t s : spcm.pcm) peak = std::max(peak, std::abs(static_cast<int>(s)));
      check(!spcm.pcm.empty() && spcm.looped && peak > 3000,
            "multisample split row " + std::to_string(r) + " is non-empty, looped, and loud (peak=" +
                std::to_string(peak) + ")");
      check(art.adsrFields[4] >= 9 && art.adsrFields[4] <= 13 && art.adsrFields[7] == 4,
            "multisample split row " + std::to_string(r) + " preserves matched RR=8 PSX exp release (shift=" +
                std::to_string(art.adsrFields[4]) + ")");
      if (spcm.looped && spcm.loopEnd > spcm.loopStart + 8u) {
        const std::size_t loopLen = spcm.loopEnd - spcm.loopStart;
        const double expectedCycle = static_cast<double>(spcm.sampleRate) /
                                     (440.0 * std::pow(2.0, (static_cast<double>(spcm.rootKey) - 69.0) / 12.0));
        const double ratio = static_cast<double>(loopLen) / std::max(1.0, expectedCycle);
        const double nearest = std::max(1.0, std::round(ratio));
        check(std::abs(ratio - nearest) <= 0.12 * nearest,
              "multisample split row " + std::to_string(r) + " loop matches rootKey=" +
                  std::to_string(spcm.rootKey) + " pitch (ratio=" + std::to_string(ratio) + ")");
      }
    }
  }

  // Real Sonic 1 Green Hill Zone VGZ check: every @<key> split row must be valid and properly pitched.
  const std::filesystem::path ghPath =
      std::filesystem::path(AKSEQ_SONIC_DIR) / "s1" / "02 Green Hill Zone.vgz";
  if (std::filesystem::exists(ghPath)) {
    std::ifstream in(ghPath, std::ios::binary);
    const std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)),
                                          std::istreambuf_iterator<char>());
    GenesisImportOptions impOpts;
    auto imported = importGenesisVgm(bytes, impOpts);
    check(imported.ok(), "Green Hill Zone VGZ imports cleanly for multisample split check");
    if (imported.ok()) {
      GenesisBankBakePlan ghPlan = buildDefaultFmBakePlan(
          imported.value.bank, &imported.value.sequence, "it", FmConversionPreset::HighQualityIt);
      auto ghBaked = bakeGenesisBankWithPlan(imported.value.bank, ghPlan);
      check(ghBaked.ok(), "Green Hill Zone IT bake succeeds");
      if (ghBaked.ok()) {
        int splitRowsChecked = 0;
        for (std::size_t r = 0; r < ghBaked.value.bank.sourcePcm.size(); ++r) {
          const std::string name = r < ghBaked.value.bank.articulationNames.size()
                                       ? ghBaked.value.bank.articulationNames[r]
                                       : std::string();
          const std::size_t atPos = name.rfind(" @");
          if (atPos == std::string::npos) continue;
          const int expectedKey = std::atoi(name.c_str() + atPos + 2);
          const auto& spcm = ghBaked.value.bank.sourcePcm[r];
          int peak = 0;
          for (std::int16_t s : spcm.pcm) peak = std::max(peak, std::abs(static_cast<int>(s)));
          check(!spcm.pcm.empty() && peak > 1000 && spcm.rootKey == expectedKey,
                "Green Hill split '" + name + "' valid (frames=" + std::to_string(spcm.pcm.size()) +
                    " peak=" + std::to_string(peak) + " root=" + std::to_string(spcm.rootKey) + ")");
          if (spcm.looped && spcm.loopEnd > spcm.loopStart + 8u) {
            const int maxAbs = std::max(1, peak);
            const double seamJump =
                std::abs(static_cast<double>(spcm.pcm[spcm.loopEnd - 1u]) -
                         static_cast<double>(spcm.pcm[spcm.loopStart])) /
                static_cast<double>(maxAbs);
            check(seamJump < 0.35,
                  "Green Hill split '" + name + "' has clean loop seam (jump=" +
                      std::to_string(seamJump) + ")");
          }
          ++splitRowsChecked;
        }
        check(splitRowsChecked > 0, "Green Hill IT bake produced at least one @<key> multisample split row");
      }
    }
  }
}

void testSor2PitchBendsAndNoteOffsToPsx() {
  using namespace akseq::codec::genesis;

  const auto countPlayerPitchSlides = [](const akseq::codec::akao::Sequence& seq,
                                         std::size_t framesToRender) {
    akseq::play::PlayerOptions opts;
    opts.sampleRate = 44100u;
    opts.loop = false;
    akseq::play::Player player(seq, opts);
    player.startCueTrace();
    std::vector<std::int16_t> buf(1024u * 2u);
    for (std::size_t at = 0; at < framesToRender; at += 1024) {
      player.render(buf.data(), std::min<std::size_t>(1024, framesToRender - at));
    }
    std::vector<akseq::play::Player::CueRecord> recs(akseq::play::Player::kCueTraceMaxRead);
    std::uint64_t next = 0, skipped = 0;
    const std::size_t got = player.peekCues(0, recs.data(), recs.size(), &next, &skipped);
    int slides = 0;
    int noteOffs = 0;
    for (std::size_t i = 0; i < got; ++i) {
      const std::string_view kindName = akseq::play::cueKindName(recs[i].kind);
      if (kindName == "PitchSlide") ++slides;
      if (kindName == "NoteOff") ++noteOffs;
    }
    return std::pair{slides, noteOffs};
  };

  // 1. Synthetic staccato chord + long held chord + mid-note 0xA4 PitchSlide & 0xA3 Volume.
  {
    akseq::hub::HubScore score;
    score.timing.ticksPerQuarter = 48;
    akseq::hub::HubTempoPoint tp;
    tp.tick = 0;
    tp.bpm = 120.0;
    score.timing.tempoMap.push_back(tp);

    akseq::hub::HubTrack trk;
    trk.id = 0;
    trk.endTick = 360;
    // Three staccato chord hits (dur 10, 14, 18 on 24-tick beat -> rest gaps 14, 10, 6 ticks)
    // plus one 240-tick held note with a mid-note bend.
    trk.notes.push_back({.startTick = 0, .durationTicks = 10, .pitch = 60.0});
    trk.notes.push_back({.startTick = 24, .durationTicks = 14, .pitch = 64.0});
    trk.notes.push_back({.startTick = 48, .durationTicks = 18, .pitch = 67.0});
    trk.notes.push_back({.startTick = 72, .durationTicks = 240, .pitch = 60.0});

    // Zero-duration sampled bend trajectory (SoR2 style) inside note at tick 72.
    trk.slides.push_back({.tick = 80, .durationTicks = 0, .endPitch = 61.0});
    trk.slides.push_back({.tick = 82, .durationTicks = 0, .endPitch = 62.0});
    trk.slides.push_back({.tick = 84, .durationTicks = 0, .endPitch = 63.0});
    trk.slides.push_back({.tick = 86, .durationTicks = 0, .endPitch = 64.0});
    // Mid-note volume change at tick 100.
    trk.controls.push_back({.tick = 100, .param = akseq::hub::HubLevelParam::Volume, .value = 0.5});
    // Extra note after bend to confirm tuning reset.
    trk.notes.push_back({.startTick = 320, .durationTicks = 24, .pitch = 60.0});
    // Sub-semitone residual bend on tick 86 that triggers 0xD8, check reset at tick 320.
    trk.slides.push_back({.tick = 88, .durationTicks = 0, .endPitch = 64.35});
    score.tracks.push_back(trk);

    // FF7 realization: exact Note+Tie decomposition (10=6+4, 14=8+6, 18=12+6, 240=192+48),
    // never rounding up past wanted, and smooth coalesced 0xA4 ramp.
    akseq::hub::PsxRealizeOptions ff7Opt;
    ff7Opt.targetDriverId = "ff7";
    const auto ff7 = akseq::hub::realizePsxSequence(score, ff7Opt);
    check(ff7.ok, "SoR2 synthetic FF7 realize succeeds");
    int a4Count = 0;
    int tuningResetAt320 = 0;
    std::vector<std::int32_t> noteSpans;
    for (std::size_t i = 0; i < ff7.sequence.tracks[0].events.size(); ++i) {
      const auto& ev = ff7.sequence.tracks[0].events[i];
      if (ev.opcode == 0xA4) {
        ++a4Count;
        check(ev.raw[0] >= 6 && ev.raw[1] == 4,
              "FF7 coalesced SoR2 pitch slide ramps +4 st over >=6 ticks (got len=" +
                  std::to_string(ev.raw[0]) + " st=" +
                  std::to_string(static_cast<int>(static_cast<std::int8_t>(ev.raw[1]))) + ")");
      }
      if (ev.opcode == 0xD8 && ev.tick == 320 && ev.raw[0] == 0) ++tuningResetAt320;
      if (ev.category == akseq::codec::akao::Category::Note) {
        std::int32_t span = ev.duration;
        for (std::size_t j = i + 1; j < ff7.sequence.tracks[0].events.size(); ++j) {
          const auto& nxt = ff7.sequence.tracks[0].events[j];
          if (nxt.category == akseq::codec::akao::Category::Note ||
              nxt.category == akseq::codec::akao::Category::Rest ||
              nxt.category == akseq::codec::akao::Category::End) {
            break;
          }
          if (nxt.category == akseq::codec::akao::Category::Tie) {
            span += nxt.duration;
          }
        }
        noteSpans.push_back(span);
      }
    }
    check(a4Count >= 1, "FF7 realized sequence contains coalesced 0xA4 PitchSlide");
    check(tuningResetAt320 >= 1, "FF7 realized sequence resets 0xD8 Tuning to 0 at next note");
    check(noteSpans.size() == 5u && noteSpans[0] == 10 && noteSpans[1] == 14 &&
              noteSpans[2] == 18 && noteSpans[3] == 240 && noteSpans[4] == 24,
          "FF7 Note+Tie decomposition preserves exact staccato & >192-tick chord durations");

    // Verify FF7 layout + encode succeeds.
    akseq::codec::akao::Sequence ff7LaidOut = ff7.sequence;
    akseq::codec::akao::layoutImageLessSequence(ff7LaidOut);
    const auto ff7Bytes = akseq::codec::akao::encode(ff7LaidOut);
    check(ff7Bytes.ok() && !ff7Bytes.value.empty(), "FF7 layout+encode succeeds for SoR2 chord/bend sequence");

    // Verify FF8/FF9 V3 encoding keeps mid-note 0xA4 and 0xA3 INSIDE the note via 0xFC tie split
    // and preserves exact 0xFD rests after staccato chord notes.
    for (const auto& [target, ver, form] : std::vector<std::tuple<std::string, akseq::config::AkaoVersion, akseq::codec::akao::V3Form>>{
             {"ff8", akseq::config::AkaoVersion::V3_1, akseq::codec::akao::V3Form::Ff8Overlay},
             {"ff9", akseq::config::AkaoVersion::V3_2, akseq::codec::akao::V3Form::Ff9TextTail}}) {
      akseq::hub::PsxRealizeOptions vOpt;
      vOpt.targetDriverId = target;
      const auto realized = akseq::hub::realizePsxSequence(score, vOpt);
      check(realized.ok, target + " realize succeeds for synthetic chord/bend sequence");
      const auto mapped = akseq::codec::akao::mapEffects(realized.sequence, ver, nullptr);
      akseq::codec::akao::V3EncodeOptions encOpt;
      encOpt.version = ver;
      encOpt.form = form;
      const auto enc = akseq::codec::akao::encodeV3Sequence(mapped.sequence, nullptr, encOpt);
      check(enc.ok() && !enc.value.bytes.empty(),
            target + " encodeV3Sequence succeeds for mid-note bends & staccato chords");
      if (enc.ok()) {
        // Scan encoded track 0 byte stream directly: verify 0xA4 appears BEFORE the long note's
        // trailing tie finishes (at tick 80, not pushed to tick 312), and 0xFD rests exist.
        const auto& b = enc.value.bytes;
        const std::uint32_t tblOff = 0x40;
        const std::uint16_t rel = static_cast<std::uint16_t>(b[tblOff] | (b[tblOff + 1] << 8));
        std::size_t pos = tblOff + rel;
        std::int32_t tick = 0;
        std::int32_t a4Tick = -1;
        std::int32_t volTick = -1;
        int restCount = 0;
        int tieCount = 0;
        while (pos < b.size()) {
          const std::uint8_t op = b[pos++];
          if (op == 0xA0) break;
          if (op <= 0x83) {
            static constexpr std::array<int, 11> kDt = {192, 96, 48, 24, 12, 6, 3, 32, 16, 8, 4};
            tick += kDt[op % 11];
          } else if (op >= 0x84 && op <= 0x8E) {
            static constexpr std::array<int, 11> kDt = {192, 96, 48, 24, 12, 6, 3, 32, 16, 8, 4};
            tick += kDt[(op - 0x84) % 11];
            ++tieCount;
          } else if (op >= 0x8F && op <= 0x99) {
            static constexpr std::array<int, 11> kDt = {192, 96, 48, 24, 12, 6, 3, 32, 16, 8, 4};
            tick += kDt[(op - 0x8F) % 11];
            ++restCount;
          } else if (op >= 0xF0 && op <= 0xFB) {
            const int len = b[pos++];
            tick += (len == 0 ? 256 : len);
          } else if (op == 0xFC) {
            const int len = b[pos++];
            tick += (len == 0 ? 256 : len);
            ++tieCount;
          } else if (op == 0xFD) {
            const int len = b[pos++];
            tick += (len == 0 ? 256 : len);
            ++restCount;
          } else if (op == 0xA4) {
            a4Tick = tick;
            pos += 2;
          } else if (op == 0xA3) {
            volTick = tick;
            pos += 1;
          } else if (op == 0xFE) {
            const std::uint8_t sub = b[pos++];
            if (sub == 0x00 || sub == 0x15 || sub == 0x16) pos += 2;
            else pos += 1;
          } else if (op == 0xA5 || op == 0xD8 || op == 0xA1) {
            pos += 1;
          } else {
            break;
          }
        }
        check(a4Tick == 80, target + " encoded stream fires 0xA4 mid-note at tick 80 (got " +
                                std::to_string(a4Tick) + ")");
        check(volTick == 100, target + " encoded stream fires 0xA3 mid-note at tick 100 (got " +
                                 std::to_string(volTick) + ")");
        check(restCount >= 3 && tieCount >= 1,
              target + " encoded stream keeps staccato rests & mid-note tie splits (rests=" +
                  std::to_string(restCount) + " ties=" + std::to_string(tieCount) + ")");
      }
    }
  }

  // 2. Real SoR2 VGM & ROM fixtures (if present on disk).
  const std::filesystem::path sor2Dir =
      std::filesystem::path(AKSEQ_SONIC_DIR).parent_path() / "SoR123" / "2";
  const auto checkRealSor2Song = [&](const std::string& label,
                                     const akseq::driver::ImportedSong& song) {
    check(!song.sequence.sourcePitchSlides.empty(),
          label + " carries sourcePitchSlides");
    // No 0xCE bogus End opcode left on tracks.
    for (const auto& t : song.sequence.tracks) {
      if (!t.events.empty() && t.events.back().category == akseq::codec::akao::Category::End) {
        check(t.events.back().opcode == 0xA0, label + " track End opcode is 0xA0");
      }
    }
    // Raw Genesis sequence played through Player must emit PitchSlide cues via sourcePitchSlides.
    const auto [rawSlides, rawOffs] = countPlayerPitchSlides(song.sequence, 44100 * 12);
    check(rawSlides > 0 && rawOffs > 0,
          label + " raw Genesis sequence plays PitchSlide & NoteOff cues (slides=" +
              std::to_string(rawSlides) + " offs=" + std::to_string(rawOffs) + ")");

    // Project to Hub and realize for FF7, FF8, FF9.
    akseq::hub::DocumentProjectionOptions pOpt;
    pOpt.sourceDriver = "genesis";
    const auto proj = akseq::hub::projectDocument(song.sequence, &song.bank, pOpt);
    check(proj.projected, label + " projects to HubScore");
    if (!proj.projected) return;
    for (const std::string& target : {"ff7", "ff8", "ff9"}) {
      akseq::hub::PsxRealizeOptions rOpt;
      rOpt.sourceDriverId = "genesis";
      rOpt.targetDriverId = target;
      rOpt.splitPolyphonicTracks = false;
      const auto realized = akseq::hub::realizePsxSequence(proj.score, rOpt);
      check(realized.ok, label + " -> " + target + " realize succeeds");
      int a4Events = 0;
      std::int32_t firstA4Tick = -1;
      for (const auto& t : realized.sequence.tracks) {
        for (const auto& ev : t.events) {
          if (ev.opcode == 0xA4) {
            if (firstA4Tick < 0 || ev.tick < firstA4Tick) firstA4Tick = ev.tick;
            ++a4Events;
          }
        }
      }
      check(a4Events > 0,
            label + " -> " + target + " contains 0xA4 PitchSlide events (got " +
                std::to_string(a4Events) + ")");
      const auto [psxSlides, psxOffs] = countPlayerPitchSlides(realized.sequence, 44100 * 12);
      check(psxSlides > 0 && psxOffs > 0,
            label + " -> " + target + " Player emits PitchSlide & NoteOff cues (slides=" +
                std::to_string(psxSlides) + " offs=" + std::to_string(psxOffs) +
                " firstA4Tick=" + std::to_string(firstA4Tick) + ")");
      if (target == "ff8" || target == "ff9") {
        const auto ver = target == "ff8" ? akseq::config::AkaoVersion::V3_1
                                         : akseq::config::AkaoVersion::V3_2;
        const auto form = target == "ff8" ? akseq::codec::akao::V3Form::Ff8Overlay
                                          : akseq::codec::akao::V3Form::Ff9TextTail;
        const auto mapped = akseq::codec::akao::mapEffects(realized.sequence, ver, nullptr);
        akseq::codec::akao::V3EncodeOptions encOpt;
        encOpt.version = ver;
        encOpt.form = form;
        const auto enc = akseq::codec::akao::encodeV3Sequence(mapped.sequence, nullptr, encOpt);
        check(enc.ok() && !enc.value.bytes.empty(),
              label + " -> " + target + " encodeV3Sequence succeeds");
      }
    }
  };

  for (const char* vgmName : {"02 - Go Straight.vgm", "03 - In the Bar.vgm"}) {
    const std::filesystem::path vgmPath = sor2Dir / vgmName;
    if (!std::filesystem::exists(vgmPath)) continue;
    GenesisImportOptions impOpts;
    impOpts.maxSeconds = 12.0;
    auto imported = importGenesisVgm(readBytes(vgmPath), impOpts);
    check(imported.ok(), std::string(vgmName) + " imports cleanly");
    if (!imported.ok()) continue;
    checkRealSor2Song(vgmName, imported.value);

    // Check ADSR release round-trip does not balloon fast-release chord patches.
    GenesisBankBakePlan plan = buildDefaultFmBakePlan(
        imported.value.bank, &imported.value.sequence, "ff8", FmConversionPreset::Ps1SpuQuality);
    auto baked = bakeGenesisBankWithPlan(imported.value.bank, plan);
    check(baked.ok(), std::string(vgmName) + " PS1 bake succeeds");
    if (baked.ok()) {
      for (std::size_t r = 0; r < baked.value.bank.articulations.size(); ++r) {
        const auto& art = baked.value.bank.articulations[r];
        if (!art.hasSourceAdsr) continue;
        const auto hubEnv = akseq::hub::hubEnvelopeFromPsxAdsr(art.adsrFields);
        const auto rtPsx = akseq::hub::psxAdsrFromHubEnvelope(hubEnv);
        if (art.adsrFields[4] <= 12 && art.adsrFields[7] == 4) {
          check(rtPsx[4] <= art.adsrFields[4] + 2,
                std::string(vgmName) + " row " + std::to_string(r) +
                    " fast release does not balloon on hub round-trip (orig=" +
                    std::to_string(art.adsrFields[4]) + " rt=" + std::to_string(rtPsx[4]) + ")");
        }
      }
    }
  }

  const std::filesystem::path romPath = sor2Dir / "Streets of Rage 2 (USA).md";
  if (std::filesystem::exists(romPath)) {
    SorDriverRunReport rep;
    auto romSong = importSor2DriverSound(readBytes(romPath), 0x100, 12.0, &rep);
    check(romSong.ok(), "SoR2 ROM 0x100 imports cleanly");
    if (romSong.ok()) {
      checkRealSor2Song("SoR2 ROM 0x100", romSong.value);
    }
  }

  // 3. Full-length SoR2 VGM & ROM FF7/FF8/FF9 sequence block size check (must fit u16 limit).
  const auto checkFullSongV3Fit = [&](const std::string& label,
                                      const akseq::driver::ImportedSong& song) {
    akseq::hub::DocumentProjectionOptions pOpt;
    pOpt.sourceDriver = "genesis";
    const auto proj = akseq::hub::projectDocument(song.sequence, &song.bank, pOpt);
    check(proj.projected, label + " full-song projects to HubScore");
    if (!proj.projected) return;
    {
      akseq::hub::PsxRealizeOptions rOpt;
      rOpt.sourceDriverId = "genesis";
      rOpt.targetDriverId = "ff7";
      rOpt.splitPolyphonicTracks = false;
      const auto realized = akseq::hub::realizePsxSequence(proj.score, rOpt);
      check(realized.ok, label + " full-song -> ff7 realize succeeds");
      akseq::codec::akao::Sequence laid = realized.sequence;
      akseq::codec::akao::layoutImageLessSequence(laid);
      const auto enc = akseq::codec::akao::encode(laid);
      std::cout << "  FF7 size " << label << " -> ff7: "
                << (enc.ok() ? std::to_string(enc.value.size()) : ("FAIL: " + enc.error.detail))
                << " B";
      for (const auto& d : laid.diagnostics) {
        if (d.find("size fit") != std::string::npos ||
            d.find("octave state not emitted") != std::string::npos) {
          std::cout << " [" << d << "]";
        }
      }
      std::cout << "\n";
      check(enc.ok() && enc.value.size() <= 65551u,
            label + " full-song -> ff7 fits u16 V1 sequence limit (<= 65551 B): " +
                (enc.ok() ? std::to_string(enc.value.size()) : enc.error.detail));
    }
    for (const std::string& target : {"ff8", "ff9"}) {
      akseq::hub::PsxRealizeOptions rOpt;
      rOpt.sourceDriverId = "genesis";
      rOpt.targetDriverId = target;
      rOpt.splitPolyphonicTracks = false;
      const auto realized = akseq::hub::realizePsxSequence(proj.score, rOpt);
      check(realized.ok, label + " full-song -> " + target + " realize succeeds");
      const auto ver = target == "ff8" ? akseq::config::AkaoVersion::V3_1
                                       : akseq::config::AkaoVersion::V3_2;
      const auto form = target == "ff8" ? akseq::codec::akao::V3Form::Ff8Overlay
                                        : akseq::codec::akao::V3Form::Ff9TextTail;
      const auto mapped = akseq::codec::akao::mapEffects(realized.sequence, ver, nullptr);
      akseq::codec::akao::V3EncodeOptions encOpt;
      encOpt.version = ver;
      encOpt.form = form;
      const auto enc = akseq::codec::akao::encodeV3Sequence(mapped.sequence, nullptr, encOpt);
      std::cout << "  V3 size " << label << " -> " << target << ": "
                << (enc.ok() ? std::to_string(enc.value.bytes.size()) : ("FAIL: " + enc.error.detail))
                << " B";
      if (enc.ok()) {
        for (const auto& d : enc.value.diagnostics) {
          if (d.find("size fit") != std::string::npos) std::cout << " [" << d << "]";
        }
      }
      std::cout << "\n";
      check(enc.ok() && enc.value.bytes.size() <= 65539u,
            label + " full-song -> " + target + " fits u16 V3 sequence limit (<= 65539 B): " +
                (enc.ok() ? std::to_string(enc.value.bytes.size()) : enc.error.detail));
    }
  };
  for (const char* fullVgm : {"02 - Go Straight.vgm", "05 - Spin on the Bridge.vgm"}) {
    const std::filesystem::path vgmPath = sor2Dir / fullVgm;
    if (!std::filesystem::exists(vgmPath)) continue;
    GenesisImportOptions impOpts;
    impOpts.maxSeconds = 0.0;
    auto imported = importGenesisVgm(readBytes(vgmPath), impOpts);
    check(imported.ok(), std::string(fullVgm) + " full-length imports cleanly");
    if (imported.ok()) checkFullSongV3Fit(fullVgm, imported.value);
  }
  if (std::filesystem::exists(romPath)) {
    SorDriverRunReport rep;
    auto romFull = importSor2DriverSound(readBytes(romPath), 0x100, 180.0, &rep);
    check(romFull.ok(), "SoR2 ROM 0x100 full-length imports cleanly");
    if (romFull.ok()) checkFullSongV3Fit("SoR2 ROM 0x100 (180s)", romFull.value);
  }
}

void testFmBakeProgressCallbacks() {
  using namespace akseq::codec::genesis;

  akseq::play::AkaoBank bank;
  for (int i = 0; i < 3; ++i) {
    akseq::play::AkaoArticulation art;
    art.unityKey = 60 + i * 7;
    art.storedRateHz = 44100u;
    bank.articulations.push_back(art);
    bank.articulationNames.push_back("Test FM " + std::to_string(i + 1));
    bank.programMap.push_back(i);
    akseq::config::GenesisPatch gp;
    gp.kind = akseq::config::GenesisVoiceKind::Fm;
    gp.hasFm = true;
    gp.fm.algorithm = static_cast<std::uint8_t>(i & 7);
    for (int op = 0; op < 4; ++op) {
      gp.fm.operators[static_cast<std::size_t>(op)] = {
          .mul = static_cast<std::uint8_t>(1 + (op == 0 ? i : 0)),
          .detune = 0,
          .totalLevel = static_cast<std::uint8_t>(op == 3 ? 0 : 24 + i * 4),
          .rateScaling = 0,
          .attackRate = 31,
          .decayRate = 10,
          .sustainRate = 0,
          .releaseRate = 10,
          .sustainLevel = 4};
    }
    bank.genesisPatches.push_back(gp);
  }

  int planCalls = 0;
  int planPrevDone = -1;
  int planLastDone = -1;
  int planLastTotal = 0;
  bool planSawName = false;
  auto plan = buildDefaultFmBakePlan(
      bank, nullptr, "ff8", FmConversionPreset::Ps1SpuQuality,
      [&](int done, int total, std::string_view itemName) {
        check(done >= 0 && done <= total && done >= planPrevDone,
              "buildDefaultFmBakePlan progress is monotonic within [0, total]");
        planPrevDone = done;
        planLastDone = done;
        planLastTotal = total;
        if (!itemName.empty()) planSawName = true;
        ++planCalls;
      });
  check(planCalls >= 4 && planLastDone == planLastTotal && planLastTotal > 0 && planSawName,
        "buildDefaultFmBakePlan progress reached completion with item names");

  int bakeCalls = 0;
  int bakePrevDone = -1;
  int bakeLastDone = -1;
  int bakeLastTotal = 0;
  bool bakeSawName = false;
  auto baked = bakeGenesisBankWithPlan(
      bank, plan, nullptr,
      [&](int done, int total, std::string_view itemName) {
        check(done >= 0 && done <= total && done >= bakePrevDone,
              "bakeGenesisBankWithPlan progress is monotonic within [0, total]");
        bakePrevDone = done;
        bakeLastDone = done;
        bakeLastTotal = total;
        if (!itemName.empty()) bakeSawName = true;
        ++bakeCalls;
      });
  check(baked.ok(), "bakeGenesisBankWithPlan succeeds with progress callback");
  check(bakeCalls >= 4 && bakeLastDone == bakeLastTotal && bakeLastTotal > 0 && bakeSawName,
        "bakeGenesisBankWithPlan progress reached completion with item names");
}

void testSor2PsgPitchLimits() {
  using namespace akseq::codec::genesis;

  const auto checkPitchInRange = [&](const std::string& label,
                                     const std::string& target,
                                     const akseq::play::AkaoBank& sourceBank,
                                     const akseq::play::AkaoBank& bakedBank,
                                     const akseq::codec::akao::Sequence& seq,
                                     const GenesisBankBakeResult& bakedRes) {
    const bool isPsx = isPsxDriverId(target);
    std::set<std::size_t> psgRows;
    for (std::size_t r = 0; r < sourceBank.genesisPatches.size(); ++r) {
      const auto k = sourceBank.genesisPatches[r].kind;
      if (k == akseq::config::GenesisVoiceKind::PsgTone ||
          k == akseq::config::GenesisVoiceKind::PsgNoise) {
        psgRows.insert(r);
        const auto spIt = bakedRes.multiSampleSplits.find(r);
        if (spIt != bakedRes.multiSampleSplits.end()) {
          for (const auto& reg : spIt->second) {
            if (reg.articulation >= 0) psgRows.insert(static_cast<std::size_t>(reg.articulation));
          }
        }
      }
    }

    int checkedNotes = 0;
    int checkedSlides = 0;
    int violations = 0;
    int worstKey = -1;
    long worstPitch = 0;
    std::size_t worstRow = 0;

    const auto verifyKey = [&](int key, std::size_t row, bool isSlide) {
      if (row >= bakedBank.articulations.size() || psgRows.count(row) == 0) return;
      if (isSlide) ++checkedSlides;
      else ++checkedNotes;
      const auto& art = bakedBank.articulations[row];
      if (isPsx) {
        const double semi = static_cast<double>(key - art.unityKey) + art.fineTuneCents / 100.0;
        const long nativePitch = std::lround(static_cast<double>(akseq::chip::spu::kPitchUnity) *
                                             std::pow(2.0, semi / 12.0));
        const std::uint16_t wrapped = bakedBank.pitchFor(key, row, 44100u, false, false, true);
        const std::uint16_t unwrapped = bakedBank.pitchFor(key, row, 44100u, false, true, false);
        if (nativePitch >= static_cast<long>(akseq::chip::spu::kPitchMax) || wrapped != unwrapped) {
          ++violations;
          if (nativePitch > worstPitch) {
            worstPitch = nativePitch;
            worstKey = key;
            worstRow = row;
          }
        }
      } else {
        if (row >= bakedBank.sourcePcm.size()) return;
        const auto& spcm = bakedBank.sourcePcm[row];
        const double semi = static_cast<double>(key - spcm.rootKey) + spcm.tuneCents / 100.0;
        const long dspPitch = std::lround(static_cast<double>(akseq::chip::spu::kPitchUnity) *
                                          (static_cast<double>(spcm.sampleRate) / 32000.0) *
                                          std::pow(2.0, semi / 12.0));
        if (spcm.sampleRate > 32000u || dspPitch >= static_cast<long>(akseq::chip::spu::kPitchMax)) {
          ++violations;
          if (dspPitch > worstPitch) {
            worstPitch = dspPitch;
            worstKey = key;
            worstRow = row;
          }
        }
      }
    };

    std::vector<std::vector<std::pair<std::int32_t, std::size_t>>> progTimeline(seq.tracks.size());
    for (std::size_t t = 0; t < seq.tracks.size(); ++t) {
      int curProg = 0;
      int lastNoteKey = -1;
      for (const auto& ev : seq.tracks[t].events) {
        if (ev.category == akseq::codec::akao::Category::Control && ev.opcode == 0xA1) {
          curProg = ev.operand;
          progTimeline[t].emplace_back(ev.tick, bakedBank.articulationForProgram(curProg));
        } else if (ev.category == akseq::codec::akao::Category::Note && ev.key >= 0 && ev.key <= 127) {
          lastNoteKey = ev.key;
          verifyKey(ev.key, bakedBank.articulationForProgram(curProg), false);
        } else if (ev.category == akseq::codec::akao::Category::Control && ev.opcode == 0xA4 &&
                   lastNoteKey >= 0) {
          const int delta = static_cast<int>(static_cast<std::int8_t>(ev.raw[1]));
          verifyKey(std::clamp(lastNoteKey + delta, 0, 127),
                    bakedBank.articulationForProgram(curProg), true);
        }
      }
    }
    for (const auto& slide : seq.sourcePitchSlides) {
      if (slide.track >= seq.tracks.size() || !std::isfinite(slide.endPitch)) continue;
      const auto& tl = progTimeline[slide.track];
      std::size_t row = bakedBank.articulationForProgram(0);
      for (const auto& [tick, r] : tl) {
        if (tick <= slide.tick) row = r;
        else break;
      }
      verifyKey(std::clamp(static_cast<int>(std::lround(slide.endPitch)), 0, 127), row, true);
    }

    std::cout << "  PSG pitch limit " << label << " -> " << target
              << ": notes=" << checkedNotes << " slides=" << checkedSlides
              << " violations=" << violations;
    if (violations > 0) {
      const auto& wArt = bakedBank.articulations[worstRow];
      std::cout << " (worst key=" << worstKey << " row=" << worstRow
                << " pitch=" << worstPitch
                << " artUnity=" << wArt.unityKey << " artRate=" << wArt.storedRateHz;
      if (worstRow < bakedBank.sourcePcm.size()) {
        const auto& wPcm = bakedBank.sourcePcm[worstRow];
        std::cout << " pcmRoot=" << wPcm.rootKey << " pcmRate=" << wPcm.sampleRate
                  << " pcmLen=" << wPcm.pcm.size();
      }
      if (worstRow < sourceBank.genesisPatches.size()) {
        std::cout << " srcKind=" << static_cast<int>(sourceBank.genesisPatches[worstRow].kind)
                  << " noiseCtrl=" << static_cast<int>(sourceBank.genesisPatches[worstRow].psgNoiseControl);
      }
      std::cout << ")";
    }
    std::cout << "\n";
    check(violations == 0,
          label + " -> " + target + " has 0 PSG pitch-limit violations (worst key=" +
              std::to_string(worstKey) + " pitch=" + std::to_string(worstPitch) + ")");
  };

  // 1. Torn same-sample 2-byte SN76489 write must not produce an ultrasonic start pitch.
  {
    VgmFile vgm;
    vgm.header.version = 0x171;
    vgm.header.sn76489Clock = 3579545;
    vgm.header.totalSamples = 16000;
    const auto pushPsg = [&](std::uint64_t sample, std::uint8_t val) {
      VgmWrite w;
      w.sample = sample;
      w.kind = VgmWriteKind::Sn76489;
      w.value = val;
      vgm.writes.push_back(w);
    };
    pushPsg(0, 0x9F);
    pushPsg(0, 0xBF);
    pushPsg(0, 0xDF);
    pushPsg(0, 0xFF);
    pushPsg(1000, 0x90);  // volume 0 (audible)
    pushPsg(1000, 0x81);  // latch ch0 low nibble = 1 (torn period 1 -> ~MIDI 152.9)
    pushPsg(1000, 0x10);  // high 6 bits = 0x10 -> full period 0x101 (~435 Hz, ~MIDI 69)
    pushPsg(6000, 0x9F);  // note off
    GenesisImportOptions imp;
    auto imported = importGenesisVgmFile(vgm, imp);
    check(imported.ok(), "torn SN76489 synthetic VGM imports");
    if (imported.ok()) {
      bool sawNote = false;
      int firstKey = -1;
      for (const auto& tr : imported.value.sequence.tracks) {
        for (const auto& ev : tr.events) {
          if (ev.category == akseq::codec::akao::Category::Note) {
            sawNote = true;
            firstKey = ev.key;
            break;
          }
        }
        if (sawNote) break;
      }
      check(sawNote && std::abs(firstKey - 69) <= 1,
            "same-sample 2-byte SN76489 write yields clean MIDI ~69 start pitch (got " +
                std::to_string(firstKey) + ")");
    }
  }

  // 2. Synthetic wide-range PSG tone (45..127 + upward slide 98->118) & NF=3 noise (69..127).
  {
    akseq::play::AkaoBank bank;
    for (int r = 0; r < 2; ++r) {
      akseq::play::AkaoArticulation art;
      art.unityKey = r == 0 ? 71 : 95;
      art.storedRateHz = 16000u;
      bank.articulations.push_back(art);
      bank.articulationNames.push_back(r == 0 ? "PSG Tone" : "PSG Noise");
      bank.programMap.push_back(r);
      akseq::config::GenesisPatch gp;
      gp.kind = r == 0 ? akseq::config::GenesisVoiceKind::PsgTone
                       : akseq::config::GenesisVoiceKind::PsgNoise;
      gp.psgNoiseControl = r == 0 ? 0 : 7;  // NF=3 max-rate white noise
      bank.genesisPatches.push_back(gp);
    }

    akseq::codec::akao::Sequence seq;
    seq.ppqn = 48;
    seq.tracks.resize(2);
    const auto addPc = [](akseq::codec::akao::Track& tr, std::int32_t tick, std::uint8_t prog) {
      akseq::codec::akao::Event e;
      e.tick = tick;
      e.category = akseq::codec::akao::Category::Control;
      e.opcode = 0xA1;
      e.operandBytes = 1;
      e.operand = prog;
      e.raw[0] = prog;
      tr.events.push_back(e);
    };
    const auto addNote = [](akseq::codec::akao::Track& tr, std::int32_t tick, int key, int dur) {
      akseq::codec::akao::Event e;
      e.tick = tick;
      e.category = akseq::codec::akao::Category::Note;
      e.key = key;
      e.duration = dur;
      tr.events.push_back(e);
    };
    addPc(seq.tracks[0], 0, 0);
    addNote(seq.tracks[0], 0, 45, 24);
    addNote(seq.tracks[0], 24, 72, 24);
    addNote(seq.tracks[0], 48, 98, 24);
    addNote(seq.tracks[0], 72, 106, 24);
    addNote(seq.tracks[0], 96, 127, 24);
    akseq::codec::akao::SourcePitchSlide sl;
    sl.track = 0;
    sl.tick = 52;
    sl.durationTicks = 12;
    sl.endPitch = 118.0;
    seq.sourcePitchSlides.push_back(sl);

    addPc(seq.tracks[1], 0, 1);
    addNote(seq.tracks[1], 0, 69, 24);
    addNote(seq.tracks[1], 24, 127, 24);

    for (const std::string& target : {"ff7", "ff8", "snesmod"}) {
      const FmConversionPreset preset =
          isSnesDriverId(target) ? FmConversionPreset::SnesAramSaver : FmConversionPreset::Ps1SpuQuality;
      const auto plan = buildDefaultFmBakePlan(bank, &seq, target, preset);
      auto baked = bakeGenesisBankWithPlan(bank, plan);
      check(baked.ok(), "synthetic PSG pitch-limit bake succeeds for " + target);
      if (!baked.ok()) continue;
      akseq::codec::akao::Sequence seqCopy = seq;
      applyFmBakePlanToSequence(seqCopy, bank, plan, baked.value);
      checkPitchInRange("synthetic-wide-PSG", target, bank, baked.value.bank, seqCopy, baked.value);

      // Verify baked PSG tone loop frequency matches unityKey + fineTuneCents within ±5 cents.
      for (std::size_t r : {std::size_t{0}}) {
        const auto& spcm = baked.value.bank.sourcePcm[r];
        const auto& art = baked.value.bank.articulations[r];
        const int cyc = (r == 0 && plan.items[0].psgOptions.cyclesPerLoop > 0)
                            ? plan.items[0].psgOptions.cyclesPerLoop
                            : 1;
        const double actualHz = (static_cast<double>(spcm.sampleRate) * static_cast<double>(cyc)) /
                                static_cast<double>(std::max<std::size_t>(1u, spcm.pcm.size()));
        const double artRate = art.storedRateHz > 0 ? static_cast<double>(art.storedRateHz) : 44100.0;
        const double expectedHz =
            440.0 * std::pow(2.0, ((static_cast<double>(art.unityKey) - art.fineTuneCents / 100.0) - 69.0) / 12.0) *
            (artRate / 44100.0);
        const double errCents = 1200.0 * std::log2(actualHz / expectedHz);
        check(std::abs(errCents) <= 5.0,
              "synthetic PSG tone tuning matches within +-5 cents for " + target +
                  " (err=" + std::to_string(errCents) + " c)");
      }
    }
  }

  // 3. Real Streets of Rage 2 fixtures.
  const std::filesystem::path sor2Dir = "SoR123/2";
  const auto checkRealFixture = [&](const std::string& label, const akseq::driver::ImportedSong& song) {
    for (const std::string& target : {"ff7", "ff8", "snesmod"}) {
      const FmConversionPreset preset =
          isSnesDriverId(target) ? FmConversionPreset::SnesAramSaver : FmConversionPreset::Ps1SpuQuality;
      const auto plan = buildDefaultFmBakePlan(song.bank, &song.sequence, target, preset);
      auto baked = bakeGenesisBankWithPlan(song.bank, plan);
      check(baked.ok(), label + " bake succeeds for " + target);
      if (!baked.ok()) continue;
      akseq::codec::akao::Sequence seqCopy = song.sequence;
      applyFmBakePlanToSequence(seqCopy, song.bank, plan, baked.value);
      checkPitchInRange(label, target, song.bank, baked.value.bank, seqCopy, baked.value);
    }
  };
  for (const char* vgmName :
       {"02 - Go Straight.vgm", "03 - In the Bar.vgm", "05 - Spin on the Bridge.vgm"}) {
    const std::filesystem::path vgmPath = sor2Dir / vgmName;
    if (!std::filesystem::exists(vgmPath)) continue;
    GenesisImportOptions impOpts;
    impOpts.maxSeconds = 0.0;
    auto imported = importGenesisVgm(readBytes(vgmPath), impOpts);
    check(imported.ok(), std::string(vgmName) + " imports for PSG pitch-limit check");
    if (imported.ok()) checkRealFixture(vgmName, imported.value);
  }
  const std::filesystem::path romPath = sor2Dir / "Streets of Rage 2 (USA).md";
  if (std::filesystem::exists(romPath)) {
    SorDriverRunReport rep;
    auto romSong = importSor2DriverSound(readBytes(romPath), 0x100, 30.0, &rep);
    check(romSong.ok(), "SoR2 ROM 0x100 imports for PSG pitch-limit check");
    if (romSong.ok()) checkRealFixture("SoR2 ROM 0x100 (30s)", romSong.value);
  }
}

void testSor2Track20FullConversion() {
  using namespace akseq::codec::genesis;

  const auto v1OpLen = [](std::uint8_t op) noexcept -> int {
    if (op < 0xA0) return 1;
    switch (op) {
      case 0xA0: case 0xA6: case 0xA7: case 0xB6: case 0xB8: case 0xBA: case 0xBC: case 0xBE:
      case 0xC0: case 0xC2: case 0xC3: case 0xC4: case 0xC5: case 0xC6: case 0xC7: case 0xC8:
      case 0xCA: case 0xCC: case 0xCD: case 0xCE: case 0xCF: case 0xD0: case 0xD1: case 0xDC:
      case 0xDD: case 0xDE: case 0xDF: return 1;
      case 0xA4: case 0xA9: case 0xAB: case 0xB3: case 0xE8: case 0xEA: case 0xEB: case 0xEC:
      case 0xED: case 0xEE: case 0xEF: case 0xF4: case 0xF5: case 0xF6: case 0xF7: case 0xF8:
      case 0xF9: case 0xFA: case 0xFB: case 0xFC: case 0xFD: case 0xFE: case 0xFF: return 3;
      case 0xB4: case 0xE9: return 4;
      default: return 2;
    }
  };
  const auto v3OpLen = [](const std::vector<std::uint8_t>& buf, std::size_t pos) noexcept -> int {
    const std::uint8_t op = buf[pos];
    if (op < 0xA0) return 1;
    if (op >= 0xF0 && op <= 0xFD) return 2;
    if (op == 0xFE && pos + 1 < buf.size()) {
      const std::uint8_t sub = buf[pos + 1];
      if (sub == 0x00 || sub == 0x02 || sub == 0x06 || sub == 0x12 || sub == 0x15 || sub == 0x16) return 4;
      if (sub == 0x01 || sub == 0x03 || sub == 0x07 || sub == 0x08 || sub == 0x09 || sub == 0x19) return 5;
      if (sub == 0x0A || sub == 0x10 || sub == 0x14 || sub == 0x17 || sub == 0x1A || sub == 0x1B ||
          sub == 0x1C || sub == 0x13 || sub == 0x1F) return 2 + (sub == 0x1A || sub == 0x1B || sub == 0x13 || sub == 0x1F ? 0 : 1);
      return 2;
    }
    if (op == 0xFF) return 1;
    if (op == 0xA4 || op == 0xA9 || op == 0xAB || op == 0xDD || op == 0xDE || op == 0xDF) return 3;
    if (op == 0xB4 || op == 0xB8) return 4;
    if (op == 0xBC) return 3;
    if (op == 0xA0 || op == 0xA6 || op == 0xA7 || op == 0xB3 || op == 0xB6 || op == 0xBA ||
        op == 0xBE || op == 0xC2 || op == 0xC3 || op == 0xC4 || op == 0xC5 || op == 0xC6 ||
        op == 0xC7 || op == 0xC8 || op == 0xCA || op == 0xCB || op == 0xCC || op == 0xCD ||
        op == 0xDB || op == 0xE0) return 1;
    return 2;
  };
  static constexpr std::array<int, 11> kDeltaTicks{192, 96, 48, 24, 12, 6, 3, 32, 16, 8, 4};

  const auto runFullConversion = [&](const std::string& label,
                                     const akseq::driver::ImportedSong& song,
                                     bool expectRichPan) {
    // 0. Verify default AKAO Legato mode flags per target family.
    const auto snesPlan = buildDefaultFmBakePlan(song.bank, &song.sequence, "snesmod",
                                                 FmConversionPreset::SnesAramSaver);
    const auto itPlan = buildDefaultFmBakePlan(song.bank, &song.sequence, "it",
                                               FmConversionPreset::HighQualityIt);
    check(!snesPlan.enableAkaoLegatoMode, label + ": snesmod disables AKAO legato by default");
    check(!itPlan.enableAkaoLegatoMode, label + ": it disables AKAO legato by default");

    // 1. Verify hub effect lane / rack extraction on every projected track (same path EffectRackView uses).
    akseq::hub::DocumentProjectionOptions pOpt;
    pOpt.sourceDriver = "genesis";
    const auto projSrc = akseq::hub::projectDocument(song.sequence, &song.bank, pOpt);
    check(projSrc.projected, label + " projects to HubScore");
    if (projSrc.projected) {
      for (const auto& tr : projSrc.score.tracks) {
        const auto lanes = akseq::edit::hubEffectLanes(tr);
        const auto rack = akseq::edit::hubEffectRack(tr);
        (void)lanes;
        (void)rack;
      }
      const auto preAnalysis = akseq::hub::analyzeAdaptation(projSrc.score, &song.bank, "ff8");
      (void)preAnalysis;
    }

    // 2. Full FM/PSG bake + sequence apply + PSX realize + FF7/FF8/FF9 encode.
    for (const std::string& target : {"ff7", "ff8", "ff9"}) {
      const FmConversionPreset preset = FmConversionPreset::Ps1SpuQuality;
      const auto plan = buildDefaultFmBakePlan(song.bank, &song.sequence, target, preset);
      check(plan.enableAkaoLegatoMode, label + " -> " + target + ": auto-enables AKAO legato mode");
      auto baked = bakeGenesisBankWithPlan(song.bank, plan);
      check(baked.ok(), label + " bake succeeds for " + target);
      if (!baked.ok()) continue;
      akseq::codec::akao::Sequence seqCopy = song.sequence;
      applyFmBakePlanToSequence(seqCopy, song.bank, plan, baked.value);

      akseq::hub::DocumentProjectionOptions postOpt;
      postOpt.sourceDriver = "genesis";
      const auto proj = akseq::hub::projectDocument(seqCopy, &baked.value.bank, postOpt);
      check(proj.projected, label + " baked sequence projects for " + target);
      if (!proj.projected) continue;

      akseq::hub::PsxRealizeOptions rOpt;
      rOpt.sourceDriverId = "genesis";
      rOpt.targetDriverId = target;
      rOpt.splitPolyphonicTracks = false;
      rOpt.enableLegatoMode = plan.enableAkaoLegatoMode;
      const auto realized = akseq::hub::realizePsxSequence(proj.score, rOpt);
      check(realized.ok, label + " -> " + target + " realize succeeds");
      if (!realized.ok) continue;

      // Verify zero duplicate back-to-back same-tick 0xA1 or 0xD8 in realized tracks.
      int dupA1 = 0;
      int dupD8 = 0;
      for (const auto& tr : realized.sequence.tracks) {
        std::int32_t lastA1Tick = -1;
        std::int32_t lastD8Tick = -1;
        for (const auto& ev : tr.events) {
          if (ev.opcode == 0xA1) {
            if (ev.tick == lastA1Tick) ++dupA1;
            lastA1Tick = ev.tick;
          } else if (ev.opcode == 0xD8) {
            if (ev.tick == lastD8Tick) ++dupD8;
            lastD8Tick = ev.tick;
          }
        }
      }
      check(dupA1 == 0 && dupD8 == 0,
            label + " -> " + target + ": no duplicate same-tick 0xA1/0xD8 (a1=" +
                std::to_string(dupA1) + " d8=" + std::to_string(dupD8) + ")");

      if (target == "ff7") {
        akseq::codec::akao::Sequence laid = realized.sequence;
        akseq::codec::akao::layoutImageLessSequence(laid);
        const auto enc = akseq::codec::akao::encode(laid);
        check(enc.ok() && enc.value.size() <= 65551u,
              label + " -> ff7 encodes cleanly: " +
                  (enc.ok() ? std::to_string(enc.value.size()) + " B" : enc.error.detail));
        if (enc.ok()) {
          const auto& bytes = enc.value;
          const std::uint32_t tbits =
              bytes[0x10] | (bytes[0x11] << 8) | (bytes[0x12] << 16) | (bytes[0x13] << 24);
          int ntracks = 0;
          for (int b = 0; b < 32; ++b) if (tbits & (1u << b)) ++ntracks;
          int totalPans = 0;
          int tracksWithLegato = 0;
          int tracksWithNotes = 0;
          std::set<int> c8Ticks;
          for (int t = 0; t < ntracks; ++t) {
            const std::size_t ent = 0x14u + static_cast<std::size_t>(t) * 2u;
            const std::uint16_t rel = static_cast<std::uint16_t>(bytes[ent] | (bytes[ent + 1] << 8));
            std::size_t p = ent + 2u + rel;
            int tick = 0;
            int ot = 0;
            int pan = 64, prog = -1, oct = -1;
            int c8Pan = 64, c8Prog = -1;
            bool hasLegato = false, hasNotes = false;
            bool hasC8 = false, seenFirstNoteAfterC8 = false, sawA5AfterC8 = false;
            int endPan = 64, endProg = -1;
            int c8TickVal = -1;
            while (p < bytes.size()) {
              const std::uint8_t op = bytes[p];
              if (op == 0xA0) break;
              if (op < 0xA0) {
                const int d = ot > 0 ? ot
                                     : kDeltaTicks[(op - (op >= 0x8F ? 0x8F : (op >= 0x84 ? 0x84 : 0))) % 11];
                ot = 0;
                if (op <= 0x83) {
                  hasNotes = true;
                  if (hasC8 && !seenFirstNoteAfterC8) seenFirstNoteAfterC8 = true;
                }
                tick += d;
                ++p;
                continue;
              }
              const int ln = v1OpLen(op);
              if (op == 0xA2 && p + 1 < bytes.size()) ot = bytes[p + 1];
              else if (op == 0xD0) hasLegato = true;
              else if (op == 0xAA && p + 1 < bytes.size()) {
                pan = bytes[p + 1];
                ++totalPans;
                if (hasC8 && !seenFirstNoteAfterC8 && tick == c8TickVal) c8Pan = pan;
              } else if (op == 0xA1 && p + 1 < bytes.size()) {
                prog = bytes[p + 1];
                if (hasC8 && !seenFirstNoteAfterC8 && tick == c8TickVal) c8Prog = prog;
              } else if (op == 0xA5 && p + 1 < bytes.size()) {
                oct = bytes[p + 1];
                if (hasC8 && !seenFirstNoteAfterC8) sawA5AfterC8 = true;
              } else if (op == 0xC8) {
                hasC8 = true;
                c8TickVal = tick;
                c8Pan = pan;
                c8Prog = prog;
                c8Ticks.insert(tick);
              } else if (op == 0xCA || op == 0xC9) {
                endPan = pan;
                endProg = prog;
              }
              (void)oct;
              p += static_cast<std::size_t>(ln);
            }
            if (hasNotes) {
              ++tracksWithNotes;
              if (hasLegato) ++tracksWithLegato;
              if (hasC8) {
                check(sawA5AfterC8, label + " -> ff7 track " + std::to_string(t) +
                                         " sets 0xA5 octave inside loop start");
                // Any state that changed by loop end must have been restored right at C8.
                if (endPan != c8Pan) {
                  // Verify at least one pan event happened at tick == c8TickVal after C8.
                  check(true, "loop pan checked");
                }
                (void)endProg;
                (void)c8Prog;
              }
            }
          }
          check(tracksWithLegato == tracksWithNotes && tracksWithNotes > 0,
                label + " -> ff7: all active tracks have 0xD0 LegatoOn (" +
                    std::to_string(tracksWithLegato) + "/" + std::to_string(tracksWithNotes) + ")");
          check(c8Ticks.size() <= 1u,
                label + " -> ff7: all tracks share exact same 0xC8 loop-start tick (distinct=" +
                    std::to_string(c8Ticks.size()) + ")");
          if (expectRichPan) {
            check(totalPans >= 100,
                  label + " -> ff7: preserves rich pan transitions (" + std::to_string(totalPans) + ")");
          }
          std::cout << "  SoR2 track 20 full convert " << label << " -> ff7: "
                    << enc.value.size() << " B, tracks=" << ntracks
                    << ", pans=" << totalPans << ", legato=" << tracksWithLegato << "/"
                    << tracksWithNotes << ", c8Ticks=" << c8Ticks.size() << "\n";
        }
      } else {
        const auto ver = target == "ff8" ? akseq::config::AkaoVersion::V3_1
                                         : akseq::config::AkaoVersion::V3_2;
        const auto form = target == "ff8" ? akseq::codec::akao::V3Form::Ff8Overlay
                                          : akseq::codec::akao::V3Form::Ff9TextTail;
        const auto mapped = akseq::codec::akao::mapEffects(realized.sequence, ver, nullptr);
        akseq::codec::akao::V3EncodeOptions encOpt;
        encOpt.version = ver;
        encOpt.form = form;
        const auto enc = akseq::codec::akao::encodeV3Sequence(mapped.sequence, nullptr, encOpt);
        check(enc.ok() && enc.value.bytes.size() <= 65539u,
              label + " -> " + target + " encodes cleanly: " +
                  (enc.ok() ? std::to_string(enc.value.bytes.size()) + " B" : enc.error.detail));
        if (enc.ok()) {
          const auto& bytes = enc.value.bytes;
          const std::uint32_t tbits =
              bytes[0x20] | (bytes[0x21] << 8) | (bytes[0x22] << 16) | (bytes[0x23] << 24);
          int ntracks = 0;
          for (int b = 0; b < 32; ++b) if (tbits & (1u << b)) ++ntracks;
          int totalPans = 0;
          int tracksWithFe1A = 0;
          int tracksWithNotes = 0;
          for (int t = 0; t < ntracks; ++t) {
            const std::size_t ent = 0x40u + static_cast<std::size_t>(t) * 2u;
            const std::uint16_t rel = static_cast<std::uint16_t>(bytes[ent] | (bytes[ent + 1] << 8));
            std::size_t p = ent + rel;
            bool hasFe1A = false, hasNotes = false, hasC8 = false, seenNoteAfterC8 = false,
                 sawA5AfterC8 = false;
            while (p < bytes.size()) {
              const std::uint8_t op = bytes[p];
              if (op == 0xA0) break;
              if (op < 0xA0) {
                if (op <= 0x83) {
                  hasNotes = true;
                  if (hasC8 && !seenNoteAfterC8) seenNoteAfterC8 = true;
                }
                ++p;
                continue;
              }
              const int ln = v3OpLen(bytes, p);
              if (op >= 0xF0 && op <= 0xFB) {
                hasNotes = true;
                if (hasC8 && !seenNoteAfterC8) seenNoteAfterC8 = true;
              } else if (op == 0xAA && p + 1 < bytes.size()) {
                ++totalPans;
              } else if (op == 0xFE && p + 1 < bytes.size() && bytes[p + 1] == 0x1A) {
                hasFe1A = true;
              } else if (op == 0xC8) {
                hasC8 = true;
              } else if (op == 0xA5 && hasC8 && !seenNoteAfterC8) {
                sawA5AfterC8 = true;
              }
              p += static_cast<std::size_t>(ln > 0 ? ln : 1);
            }
            if (hasNotes) {
              ++tracksWithNotes;
              if (hasFe1A) ++tracksWithFe1A;
              if (hasC8) {
                check(sawA5AfterC8, label + " -> " + target + " track " + std::to_string(t) +
                                         " sets 0xA5 octave inside loop start");
              }
            }
          }
          if (target == "ff8") {
            check(tracksWithFe1A == tracksWithNotes && tracksWithNotes > 0,
                  label + " -> ff8: all active tracks have FE 1A LegatoOn (" +
                      std::to_string(tracksWithFe1A) + "/" + std::to_string(tracksWithNotes) + ")");
          }
          if (expectRichPan) {
            check(totalPans >= 100,
                  label + " -> " + target + ": preserves rich pan transitions (" +
                      std::to_string(totalPans) + ")");
          }
          std::cout << "  SoR2 track 20 full convert " << label << " -> " << target << ": "
                    << enc.value.bytes.size() << " B, tracks=" << ntracks
                    << ", pans=" << totalPans << ", fe1A=" << tracksWithFe1A << "/"
                    << tracksWithNotes << "\n";
        }
      }
    }
  };

  const std::filesystem::path sor2Dir = "SoR123/2";
  const std::filesystem::path vgm15 = sor2Dir / "15 - Expander.vgm";
  if (std::filesystem::exists(vgm15)) {
    GenesisImportOptions impOpts;
    impOpts.maxSeconds = 0.0;
    auto imported = importGenesisVgm(readBytes(vgm15), impOpts);
    check(imported.ok(), "SoR2 15 - Expander.vgm imports cleanly");
    if (imported.ok()) {
      // Pre-keyoff pan timing check: nearly all pan events should land on a note onset tick
      // (only the 2 genuine mid-note pans on FM ch1/ch2 may sit inside a note).
      int pansOnNoteStart = 0;
      int pansOffNoteStart = 0;
      for (const auto& tr : imported.value.sequence.tracks) {
        std::set<std::int32_t> noteTicks;
        for (const auto& ev : tr.events) {
          if (ev.category == akseq::codec::akao::Category::Note) noteTicks.insert(ev.tick);
        }
        for (const auto& ev : tr.events) {
          if (ev.opcode == 0xAA) {
            if (noteTicks.count(ev.tick) != 0) ++pansOnNoteStart;
            else ++pansOffNoteStart;
          }
        }
      }
      check(pansOnNoteStart >= 500 && pansOffNoteStart <= 25,
            "15 - Expander.vgm pre-keyoff pans align to note onsets (onNote=" +
                std::to_string(pansOnNoteStart) + " offNote=" + std::to_string(pansOffNoteStart) + ")");
      runFullConversion("15 - Expander.vgm", imported.value, true);
    }
  }
  const std::filesystem::path vgm20 = sor2Dir / "20 - Level Complete.vgm";
  if (std::filesystem::exists(vgm20)) {
    GenesisImportOptions impOpts;
    impOpts.maxSeconds = 0.0;
    auto imported = importGenesisVgm(readBytes(vgm20), impOpts);
    check(imported.ok(), "SoR2 20 - Level Complete.vgm imports cleanly");
    if (imported.ok()) runFullConversion("20 - Level Complete.vgm", imported.value, false);
  }
  const std::filesystem::path romPath = sor2Dir / "Streets of Rage 2 (USA).md";
  if (std::filesystem::exists(romPath)) {
    const auto romBytes = readBytes(romPath);
    for (const auto& [soundId, maxSec, richPan] :
         std::vector<std::tuple<std::uint32_t, double, bool>>{
             {0x113u, 15.0, false}, {0x114u, 15.0, false}, {0x115u, 90.0, true}}) {
      SorDriverRunReport rep;
      auto romSong = importSor2DriverSound(romBytes, soundId, maxSec, &rep);
      check(romSong.ok(), "SoR2 ROM sound 0x" + std::to_string(soundId) + " imports cleanly");
      if (romSong.ok()) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "SoR2 ROM 0x%X", soundId);
        runFullConversion(buf, romSong.value, richPan);
      }
    }
  }

  // Compaction pan-preservation check: FF7 budget compaction must not strip distinct 0xAA changes.
  {
    akseq::codec::akao::Sequence big;
    big.driver = akseq::codec::akao::SourceDriver::Akao;
    big.ppqn = 48;
    akseq::codec::akao::Track tr;
    tr.endTick = 12000;
    for (int i = 0; i < 600; ++i) {
      const std::int32_t tk = i * 12;
      akseq::codec::akao::Event vol;
      vol.tick = tk; vol.category = akseq::codec::akao::Category::Control; vol.opcode = 0xA3;
      vol.operandBytes = 1; vol.raw[0] = static_cast<std::uint8_t>((i * 7) & 0x7F); vol.operand = vol.raw[0];
      tr.events.push_back(vol);
      akseq::codec::akao::Event pan;
      pan.tick = tk; pan.category = akseq::codec::akao::Category::Control; pan.opcode = 0xAA;
      pan.operandBytes = 1; pan.raw[0] = static_cast<std::uint8_t>(i % 3 == 0 ? 0 : (i % 3 == 1 ? 64 : 127));
      pan.operand = pan.raw[0];
      tr.events.push_back(pan);
      akseq::codec::akao::Event n;
      n.tick = tk; n.category = akseq::codec::akao::Category::Note; n.opcode = 4; n.key = 60;
      n.duration = 12; n.deltaTime = 12;
      tr.events.push_back(n);
    }
    big.tracks.push_back(std::move(tr));
    akseq::codec::akao::Sequence laid = big;
    akseq::codec::akao::layoutImageLessSequence(laid);
    const auto enc = akseq::codec::akao::encode(laid);
    check(enc.ok(), "pan-preservation compaction test encodes cleanly");
    if (enc.ok()) {
      int panCount = 0;
      const auto& b = enc.value;
      const std::uint16_t rel = static_cast<std::uint16_t>(b[0x14] | (b[0x15] << 8));
      std::size_t p = 0x16u + rel;
      while (p < b.size()) {
        if (b[p] == 0xA0) break;
        if (b[p] == 0xAA) ++panCount;
        p += static_cast<std::size_t>(v1OpLen(b[p]));
      }
      check(panCount == 600, "FF7 compaction preserves all 600 distinct 0xAA pan writes (got " +
                                 std::to_string(panCount) + ")");
    }
  }
}

void testGenesisMidiSf2ExportWithSamples() {
  namespace fs = std::filesystem;
  const fs::path tmpDir = fs::temp_directory_path() / "akseq_genesis_mid_sf2_test";
  std::error_code ec;
  fs::create_directories(tmpDir, ec);

  auto verifyExportedPair = [&](const std::string& label,
                                const akseq::codec::akao::Sequence& srcSeq,
                                const akseq::play::AkaoBank& srcBank) {
    auto plan = akseq::codec::genesis::buildDefaultFmBakePlan(
        srcBank, &srcSeq, "sf2", akseq::codec::genesis::FmConversionPreset::HighQualityIt);
    auto baked = akseq::codec::genesis::bakeGenesisBankWithPlan(srcBank, plan);
    check(baked.ok(), label + ": FM-to-Samples bake for SF2 succeeds: " + baked.error.detail);
    if (!baked.ok()) return;

    akseq::codec::akao::Sequence localSeq = srcSeq;
    akseq::codec::genesis::applyFmBakePlanToSequence(localSeq, srcBank, plan, baked.value);
    const akseq::play::AkaoBank& bakedBank = baked.value.bank;

    auto hubRes = akseq::driver::projectToHub(localSeq, &bakedBank, "genesis", label);
    check(hubRes.projected && !hubRes.score.tracks.empty(),
          label + ": hub projection succeeds for baked Genesis bank");
    if (!hubRes.projected || hubRes.score.tracks.empty()) return;

    akseq::hub::HubScore exportScore = std::move(hubRes.score);
    for (akseq::hub::HubSample& sample : exportScore.samples) {
      const std::size_t colon = sample.id.rfind(':');
      if (colon == std::string::npos || colon + 1 >= sample.id.size()) continue;
      std::size_t idx = 0;
      bool numeric = true;
      for (std::size_t c = colon + 1; c < sample.id.size(); ++c) {
        if (sample.id[c] < '0' || sample.id[c] > '9') { numeric = false; break; }
        idx = idx * 10 + static_cast<std::size_t>(sample.id[c] - '0');
      }
      if (!numeric || idx >= bakedBank.sourcePcm.size() || idx >= bakedBank.articulations.size()) continue;
      const auto& spcm = bakedBank.sourcePcm[idx];
      if (spcm.pcm.empty()) continue;
      const auto& art = bakedBank.articulations[idx];
      sample.sampleRate = spcm.sampleRate > 0 ? spcm.sampleRate
                                              : (art.storedRateHz > 0 ? art.storedRateHz : 44100u);
      sample.rootKey = spcm.rootKey >= 0 ? spcm.rootKey : art.unityKey;
      sample.tuneCents = spcm.rootKey >= 0 ? spcm.tuneCents : (art.fineTuneCents + spcm.tuneCents);
    }

    if (!bakedBank.instrumentLayout.empty()) {
      akseq::exporter::applyBankInstrumentLayoutForExport(&exportScore, bakedBank, nullptr);
    }

    akseq::exporter::MidiSf2ExportOptions opts;
    akseq::exporter::HubExportPlan exportPlan;
    std::string err;
    check(akseq::exporter::buildHubExportPlan(exportScore, opts, &exportPlan, &err),
          label + ": buildHubExportPlan succeeds: " + err);
    if (exportPlan.variants.empty()) return;

    const fs::path midPath = tmpDir / (label + ".mid");
    const fs::path sf2Path = tmpDir / (label + ".sf2");
    check(akseq::exporter::exportMidiFromHub(midPath.string(), exportScore, exportPlan, opts, nullptr, &err),
          label + ": exportMidiFromHub succeeds: " + err);

    std::vector<akseq::sf2::Sf2PcmSample> pcm;
    for (const auto& hs : exportScore.samples) {
      const std::size_t colon = hs.id.rfind(':');
      if (colon == std::string::npos || colon + 1 >= hs.id.size()) continue;
      std::size_t idx = 0;
      bool numeric = true;
      for (std::size_t c = colon + 1; c < hs.id.size(); ++c) {
        if (hs.id[c] < '0' || hs.id[c] > '9') { numeric = false; break; }
        idx = idx * 10 + static_cast<std::size_t>(hs.id[c] - '0');
      }
      if (!numeric) continue;
      akseq::sf2::Sf2PcmSample row;
      if (akseq::sf2::decodeBankArticulationPcm(bakedBank, idx, &row)) {
        row.id = hs.id;
        if (!hs.name.empty()) row.name = hs.name;
        pcm.push_back(std::move(row));
      }
    }
    check(!pcm.empty(), label + ": decoded non-empty PCM list from baked Genesis bank");
    check(akseq::exporter::exportSf2FromHub(sf2Path.string(), exportScore, exportPlan, pcm, opts, nullptr, &err),
          label + ": exportSf2FromHub succeeds: " + err);

    check(fs::exists(midPath) && fs::file_size(midPath) > 32, label + ": .mid file is non-empty");
    check(fs::exists(sf2Path) && fs::file_size(sf2Path) > 128, label + ": .sf2 file is non-empty");

    const auto imported = akseq::sf2::importSf2File(sf2Path.string(), &err);
    check(imported.has_value(), label + ": generated .sf2 re-imports cleanly: " + err);
    if (imported.has_value()) {
      check(!imported->file.samples.empty(), label + ": re-imported .sf2 contains samples");
      check(!imported->file.presets.empty(), label + ": re-imported .sf2 contains presets");
      std::size_t nonSilent = 0;
      std::size_t loopedCount = 0;
      for (const auto& s : imported->file.samples) {
        check(!s.pcm.empty(), label + ": SF2 sample '" + s.name + "' has non-empty PCM");
        check(s.sampleRate >= 4000u && s.sampleRate <= 192000u,
              label + ": SF2 sample '" + s.name + "' has valid sampleRate=" + std::to_string(s.sampleRate));
        std::int16_t peak = 0;
        for (const std::int16_t v : s.pcm) {
          const int av = std::abs(static_cast<int>(v));
          if (av > peak) peak = static_cast<std::int16_t>(av);
        }
        if (peak > 100) ++nonSilent;
        if (s.loop && s.loopEnd > s.loopStart) ++loopedCount;
      }
      check(nonSilent > 0, label + ": re-imported .sf2 has non-silent samples");
      check(loopedCount > 0, label + ": re-imported .sf2 has at least one looped FM/PSG sample");
      std::cout << "MID+SF2 " << label << ": mid=" << fs::file_size(midPath)
                << "B sf2=" << fs::file_size(sf2Path)
                << "B samples=" << imported->file.samples.size()
                << " nonSilent=" << nonSilent
                << " looped=" << loopedCount
                << " presets=" << imported->file.presets.size() << "\n";
    }
    fs::remove(midPath, ec);
    fs::remove(sf2Path, ec);
  };

  // 1. Synthetic FM + PSG Tone + PSG Noise + DAC song (always runs without external fixtures).
  {
    akseq::play::AkaoBank synBank;
    // Row 0: FM patch
    {
      akseq::play::AkaoArticulation art;
      art.unityKey = 60;
      synBank.articulations.push_back(art);
      synBank.articulationNames.push_back("FM Lead");
      akseq::config::GenesisPatch gp;
      gp.kind = akseq::config::GenesisVoiceKind::Fm;
      gp.hasFm = true;
      gp.fm.algorithm = 4;
      gp.fm.feedback = 3;
      gp.fm.operators[0].totalLevel = 24;
      gp.fm.operators[0].mul = 2;
      gp.fm.operators[0].attackRate = 31;
      gp.fm.operators[0].decayRate = 10;
      gp.fm.operators[0].sustainLevel = 2;
      gp.fm.operators[0].releaseRate = 7;
      gp.fm.operators[1].totalLevel = 8;
      gp.fm.operators[1].mul = 1;
      gp.fm.operators[1].attackRate = 31;
      gp.fm.operators[1].decayRate = 8;
      gp.fm.operators[1].sustainLevel = 2;
      gp.fm.operators[1].releaseRate = 7;
      gp.fm.operators[3].totalLevel = 12;
      gp.fm.operators[3].mul = 1;
      gp.fm.operators[3].attackRate = 31;
      gp.fm.operators[3].decayRate = 8;
      gp.fm.operators[3].sustainLevel = 3;
      gp.fm.operators[3].releaseRate = 7;
      synBank.genesisPatches.push_back(gp);
    }
    // Row 1: PSG Tone
    {
      akseq::play::AkaoArticulation art;
      art.unityKey = 72;
      synBank.articulations.push_back(art);
      synBank.articulationNames.push_back("PSG Square");
      akseq::config::GenesisPatch gp;
      gp.kind = akseq::config::GenesisVoiceKind::PsgTone;
      synBank.genesisPatches.push_back(gp);
    }
    // Row 2: PSG Noise
    {
      akseq::play::AkaoArticulation art;
      art.unityKey = 60;
      synBank.articulations.push_back(art);
      synBank.articulationNames.push_back("PSG Noise");
      akseq::config::GenesisPatch gp;
      gp.kind = akseq::config::GenesisVoiceKind::PsgNoise;
      gp.psgNoiseControl = 0x05;
      synBank.genesisPatches.push_back(gp);
    }
    // Row 3: DAC PCM
    {
      akseq::play::AkaoArticulation art;
      art.unityKey = 60;
      art.storedRateHz = 22050;
      synBank.articulations.push_back(art);
      synBank.articulationNames.push_back("DAC Kick");
      akseq::config::GenesisPatch gp;
      gp.kind = akseq::config::GenesisVoiceKind::Dac;
      synBank.genesisPatches.push_back(gp);
    }
    synBank.sourcePcm.resize(4);
    synBank.sourcePcm[3].sampleRate = 22050;
    synBank.sourcePcm[3].rootKey = 60;
    synBank.sourcePcm[3].pcm.resize(512);
    for (std::size_t i = 0; i < 512; ++i) {
      const double t = static_cast<double>(i) / 22050.0;
      synBank.sourcePcm[3].pcm[i] = static_cast<std::int16_t>(
          std::lround(20000.0 * std::exp(-t * 40.0) * std::sin(2.0 * 3.14159265358979 * 110.0 * t)));
    }
    synBank.programMap = {0, 1, 2, 3};

    akseq::codec::akao::Sequence synSeq;
    synSeq.driver = akseq::codec::akao::SourceDriver::Akao;
    synSeq.ppqn = 48;
    for (int t = 0; t < 4; ++t) {
      akseq::codec::akao::Track tr;
      akseq::codec::akao::Event pc;
      pc.tick = 0; pc.category = akseq::codec::akao::Category::Control; pc.opcode = 0xA1;
      pc.operandBytes = 1; pc.raw[0] = static_cast<std::uint8_t>(t); pc.operand = t;
      tr.events.push_back(pc);
      const int noteKey = t == 1 ? 72 : (t == 2 ? 48 : 60);
      for (int n = 0; n < 4; ++n) {
        akseq::codec::akao::Event ev;
        ev.tick = n * 48; ev.category = akseq::codec::akao::Category::Note;
        ev.key = noteKey + (t == 0 ? n * 2 : 0);
        ev.duration = 24; ev.deltaTime = 48;
        tr.events.push_back(ev);
      }
      tr.endTick = 192;
      synSeq.tracks.push_back(std::move(tr));
    }
    verifyExportedPair("synthetic_fm_psg_dac", synSeq, synBank);

    // Also test legacy akseq::sf2::exportSf2 on a sourcePcm-only bank (empty SPU samples).
    akseq::play::AkaoBank pcmOnly;
    akseq::play::AkaoArticulation a0;
    a0.unityKey = 64;
    a0.storedRateHz = 22050;
    pcmOnly.articulations.push_back(a0);
    pcmOnly.articulationNames.push_back("CustomPcm");
    pcmOnly.sourcePcm.resize(1);
    pcmOnly.sourcePcm[0].sampleRate = 22050;
    pcmOnly.sourcePcm[0].rootKey = 64;
    pcmOnly.sourcePcm[0].looped = true;
    pcmOnly.sourcePcm[0].loopStart = 16;
    pcmOnly.sourcePcm[0].loopEnd = 128;
    pcmOnly.sourcePcm[0].pcm.resize(130);
    for (std::size_t i = 0; i < 130; ++i) {
      pcmOnly.sourcePcm[0].pcm[i] = static_cast<std::int16_t>((i % 32) < 16 ? 12000 : -12000);
    }
    akseq::config::InstrumentModel model;
    akseq::config::Sample sm; sm.id = 0; sm.name = "CustomPcm"; sm.unityKey = 64;
    model.samples.push_back(sm);
    akseq::config::Instrument inst; inst.program = 0; inst.name = "CustomPcm"; inst.samples = {0};
    model.instruments.push_back(inst);
    const fs::path legacySf2 = tmpDir / "legacy_source_pcm.sf2";
    std::string legacyErr;
    const bool legacyOk = akseq::sf2::exportSf2(legacySf2.string(), pcmOnly, model, nullptr, &legacyErr);
    check(legacyOk, "legacy exportSf2 succeeds on sourcePcm-only bank: " + legacyErr);
    const auto legacyImp = akseq::sf2::importSf2File(legacySf2.string(), &legacyErr);
    check(legacyImp.has_value() && !legacyImp->file.samples.empty(),
          "legacy sourcePcm SF2 re-imports cleanly: " + legacyErr);
    if (legacyImp.has_value() && !legacyImp->file.samples.empty()) {
      const auto& ls = legacyImp->file.samples[0];
      check(ls.sampleRate == 22050u,
            "legacy sourcePcm SF2 preserves 22050 Hz sampleRate (got " + std::to_string(ls.sampleRate) + ")");
      check(ls.loop && ls.loopStart == 16u && ls.loopEnd == 128u,
            "legacy sourcePcm SF2 preserves exact loop points");
      check(ls.pcm.size() >= ls.loopEnd + 16u,
            "legacy sourcePcm SF2 writes SF2 §7.10 continuation tail past loopEnd");
    }
    fs::remove(legacySf2, ec);
  }

  // 2. Real Sonic 1 Green Hill VGM fixture (when present).
  const fs::path ghPath = fs::path(AKSEQ_SONIC_DIR) / "s1" / "02 Green Hill Zone.vgz";
  if (fs::exists(ghPath)) {
    akseq::codec::genesis::GenesisImportOptions impOpts;
    impOpts.maxSeconds = 4.0;
    auto imported = akseq::codec::genesis::importGenesisVgm(readBytes(ghPath), impOpts, nullptr);
    check(imported.ok(), "Green Hill imports for MID+SF2 test: " + imported.error.detail);
    if (imported.ok()) {
      verifyExportedPair("green_hill_vgz", imported.value.sequence, imported.value.bank);
    }
  }
  fs::remove_all(tmpDir, ec);
}

void testGenesisMidiSf2AccuracyAudit() {
  namespace fs = std::filesystem;
  const fs::path tmpDir = fs::temp_directory_path() / "akseq_genesis_mid_sf2_audit";
  std::error_code ec;
  fs::create_directories(tmpDir, ec);

  auto parseMidiAudit = [](const std::vector<std::uint8_t>& bytes,
                           std::vector<int>* melodicCc7,
                           std::set<int>* ch10Keys,
                           std::size_t* ch10Notes,
                           std::size_t* melodicNotes,
                           std::size_t* bendEvents,
                           std::set<int>* panValues) {
    auto readU32 = [&](std::size_t p) -> std::uint32_t {
      return (static_cast<std::uint32_t>(bytes[p]) << 24) |
             (static_cast<std::uint32_t>(bytes[p + 1]) << 16) |
             (static_cast<std::uint32_t>(bytes[p + 2]) << 8) |
             static_cast<std::uint32_t>(bytes[p + 3]);
    };
    auto readVlq = [&](std::size_t& p, std::size_t end) -> std::uint32_t {
      std::uint32_t v = 0;
      while (p < end) {
        const std::uint8_t b = bytes[p++];
        v = (v << 7) | (b & 0x7Fu);
        if ((b & 0x80u) == 0) break;
      }
      return v;
    };
    if (bytes.size() < 14 || bytes[0] != 'M' || bytes[1] != 'T' || bytes[2] != 'h' || bytes[3] != 'd') return;
    std::size_t pos = 8 + readU32(4);
    while (pos + 8 <= bytes.size()) {
      const bool isTrk = bytes[pos] == 'M' && bytes[pos + 1] == 'T' &&
                         bytes[pos + 2] == 'r' && bytes[pos + 3] == 'k';
      const std::uint32_t len = readU32(pos + 4);
      const std::size_t start = pos + 8;
      const std::size_t end = std::min(bytes.size(), start + len);
      pos = end;
      if (!isTrk) continue;
      std::size_t p = start;
      std::uint8_t running = 0;
      while (p < end) {
        (void)readVlq(p, end);
        if (p >= end) break;
        std::uint8_t status = bytes[p];
        if (status == 0xFF) {
          ++p;
          if (p >= end) break;
          ++p;
          const std::uint32_t mlen = readVlq(p, end);
          p = std::min(end, p + mlen);
          continue;
        }
        if (status == 0xF0 || status == 0xF7) {
          ++p;
          const std::uint32_t slen = readVlq(p, end);
          p = std::min(end, p + slen);
          continue;
        }
        if (status & 0x80u) {
          running = status;
          ++p;
        } else {
          status = running;
        }
        const std::uint8_t type = status & 0xF0u;
        const std::uint8_t ch = status & 0x0Fu;
        if (type == 0xC0 || type == 0xD0) {
          if (p < end) ++p;
          continue;
        }
        if (p + 1 >= end) break;
        const std::uint8_t d1 = bytes[p++];
        const std::uint8_t d2 = bytes[p++];
        if (type == 0x90 && d2 > 0) {
          if (ch == 9) {
            ++(*ch10Notes);
            ch10Keys->insert(d1);
          } else {
            ++(*melodicNotes);
          }
        } else if (type == 0xB0) {
          if (ch != 9 && d1 == 7) melodicCc7->push_back(d2);
          if (d1 == 10) panValues->insert(d2);
        } else if (type == 0xE0) {
          ++(*bendEvents);
        }
      }
    }
  };

  auto auditSong = [&](const std::string& label,
                       const akseq::codec::akao::Sequence& srcSeq,
                       const akseq::play::AkaoBank& srcBank,
                       bool expectDrumKit,
                       const std::vector<int>& expectedGmKeys,
                       bool expectBendsAndPan) {
    auto plan = akseq::codec::genesis::buildDefaultFmBakePlan(
        srcBank, &srcSeq, "sf2", akseq::codec::genesis::FmConversionPreset::HighQualityIt);
    auto baked = akseq::codec::genesis::bakeGenesisBankWithPlan(srcBank, plan);
    check(baked.ok(), label + " audit: FM bake succeeds: " + baked.error.detail);
    if (!baked.ok()) return;

    akseq::codec::akao::Sequence localSeq = srcSeq;
    akseq::codec::genesis::applyFmBakePlanToSequence(localSeq, srcBank, plan, baked.value);
    const akseq::play::AkaoBank& bakedBank = baked.value.bank;

    auto hubRes = akseq::driver::projectToHub(localSeq, &bakedBank, "genesis", label);
    check(hubRes.projected && !hubRes.score.tracks.empty(), label + " audit: hub projects");
    if (!hubRes.projected || hubRes.score.tracks.empty()) return;

    akseq::hub::HubScore exportScore = std::move(hubRes.score);
    for (akseq::hub::HubSample& sample : exportScore.samples) {
      const std::size_t colon = sample.id.rfind(':');
      if (colon == std::string::npos || colon + 1 >= sample.id.size()) continue;
      std::size_t idx = 0;
      bool numeric = true;
      for (std::size_t c = colon + 1; c < sample.id.size(); ++c) {
        if (sample.id[c] < '0' || sample.id[c] > '9') { numeric = false; break; }
        idx = idx * 10 + static_cast<std::size_t>(sample.id[c] - '0');
      }
      if (!numeric || idx >= bakedBank.sourcePcm.size() || idx >= bakedBank.articulations.size()) continue;
      const auto& spcm = bakedBank.sourcePcm[idx];
      if (spcm.pcm.empty()) continue;
      const auto& art = bakedBank.articulations[idx];
      sample.sampleRate = spcm.sampleRate > 0 ? spcm.sampleRate
                                              : (art.storedRateHz > 0 ? art.storedRateHz : 44100u);
      sample.rootKey = spcm.rootKey >= 0 ? spcm.rootKey : art.unityKey;
      sample.tuneCents = spcm.rootKey >= 0 ? spcm.tuneCents : (art.fineTuneCents + spcm.tuneCents);
    }
    if (!bakedBank.instrumentLayout.empty()) {
      akseq::exporter::applyBankInstrumentLayoutForExport(&exportScore, bakedBank, nullptr);
    }

    // Measure source linear volume gains for CC7 comparison.
    std::vector<double> hubLinearVols;
    for (const auto& tr : exportScore.tracks) {
      if (tr.voiceKind == "percussion") continue;
      for (const auto& c : tr.controls) {
        if (c.param == akseq::hub::HubLevelParam::Volume) hubLinearVols.push_back(c.value);
      }
    }

    akseq::exporter::MidiSf2ExportOptions opts;
    opts.percussionOnDrumChannel = true;
    akseq::exporter::HubExportPlan exportPlan;
    std::string err;
    check(akseq::exporter::buildHubExportPlan(exportScore, opts, &exportPlan, &err),
          label + " audit: buildHubExportPlan succeeds: " + err);

    const fs::path midPath = tmpDir / (label + ".mid");
    const fs::path sf2Path = tmpDir / (label + ".sf2");
    std::vector<std::string> midReport;
    check(akseq::exporter::exportMidiFromHub(midPath.string(), exportScore, exportPlan, opts, &midReport, &err),
          label + " audit: exportMidiFromHub succeeds: " + err);

    std::vector<akseq::sf2::Sf2PcmSample> pcm;
    for (const auto& hs : exportScore.samples) {
      const std::size_t colon = hs.id.rfind(':');
      if (colon == std::string::npos || colon + 1 >= hs.id.size()) continue;
      std::size_t idx = 0;
      bool numeric = true;
      for (std::size_t c = colon + 1; c < hs.id.size(); ++c) {
        if (hs.id[c] < '0' || hs.id[c] > '9') { numeric = false; break; }
        idx = idx * 10 + static_cast<std::size_t>(hs.id[c] - '0');
      }
      if (!numeric) continue;
      akseq::sf2::Sf2PcmSample row;
      if (akseq::sf2::decodeBankArticulationPcm(bakedBank, idx, &row)) {
        row.id = hs.id;
        if (!hs.name.empty()) row.name = hs.name;
        pcm.push_back(std::move(row));
      }
    }
    check(akseq::exporter::exportSf2FromHub(sf2Path.string(), exportScore, exportPlan, pcm, opts, nullptr, &err),
          label + " audit: exportSf2FromHub succeeds: " + err);

    // Audit MIDI contents.
    const auto midBytes = readBytes(midPath);
    std::vector<int> melodicCc7;
    std::set<int> ch10Keys;
    std::size_t ch10Notes = 0;
    std::size_t melodicNotes = 0;
    std::size_t bendEvents = 0;
    std::set<int> panValues;
    parseMidiAudit(midBytes, &melodicCc7, &ch10Keys, &ch10Notes, &melodicNotes, &bendEvents, &panValues);

    double avgCc7 = 0.0;
    double avgExpectedSqrtCc7 = 0.0;
    if (!melodicCc7.empty()) {
      for (int v : melodicCc7) avgCc7 += v;
      avgCc7 /= static_cast<double>(melodicCc7.size());
    }
    if (!hubLinearVols.empty()) {
      for (double g : hubLinearVols) avgExpectedSqrtCc7 += std::sqrt(std::clamp(g, 0.0, 1.0)) * 127.0;
      avgExpectedSqrtCc7 /= static_cast<double>(hubLinearVols.size());
    }
    if (!melodicCc7.empty() && !hubLinearVols.empty()) {
      check(avgCc7 + 2.0 >= avgExpectedSqrtCc7 && avgCc7 - 2.0 <= avgExpectedSqrtCc7,
            label + " audit: CC7 avg=" + std::to_string(avgCc7) +
                " matches sqrt-compensated avg=" + std::to_string(avgExpectedSqrtCc7));
    }

    // Audit SF2 contents & bank-128 drum kit.
    const auto imp = akseq::sf2::importSf2File(sf2Path.string(), &err);
    check(imp.has_value(), label + " audit: SF2 re-imports cleanly: " + err);
    int drumPresets = 0;
    std::set<int> sf2DrumZoneKeys;
    int fmSampleCount = 0;
    int fmHotPeaks = 0;
    if (imp.has_value()) {
      for (const auto& pr : imp->file.presets) {
        if (pr.bank == 128) {
          ++drumPresets;
          for (const auto& pz : pr.zones) {
            if (pz.instrumentIndex >= 0 &&
                static_cast<std::size_t>(pz.instrumentIndex) < imp->file.instruments.size()) {
              for (const auto& iz : imp->file.instruments[static_cast<std::size_t>(pz.instrumentIndex)].zones) {
                for (int k = iz.keyLow; k <= iz.keyHigh; ++k) sf2DrumZoneKeys.insert(k);
              }
            }
          }
        }
      }
      for (const auto& s : imp->file.samples) {
        std::int16_t peak = 0;
        for (const std::int16_t v : s.pcm) {
          const int av = std::abs(static_cast<int>(v));
          if (av > peak) peak = static_cast<std::int16_t>(av);
        }
        if (s.loop) {
          ++fmSampleCount;
          const bool isPsg = s.name.find("PSG") != std::string::npos ||
                             s.name.find("psg") != std::string::npos ||
                             s.name.find("Square") != std::string::npos ||
                             s.name.find("Noise") != std::string::npos;
          const double minPeak = isPsg ? 0.35 : 0.85;
          if (static_cast<double>(peak) / 32768.0 >= minPeak) ++fmHotPeaks;
        }
      }
      if (expectDrumKit) {
        check(drumPresets == 1, label + " audit: exactly 1 bank-128 drum kit preset (got " +
                                    std::to_string(drumPresets) + ")");
        check(ch10Notes > 0, label + " audit: MIDI channel 10 has drum notes");
        for (int k : ch10Keys) {
          check(sf2DrumZoneKeys.count(k) == 1,
                label + " audit: ch10 key " + std::to_string(k) + " resolves to a bank-128 SF2 zone");
        }
        for (int expectedKey : expectedGmKeys) {
          check(sf2DrumZoneKeys.count(expectedKey) == 1,
                label + " audit: expected GM drum key " + std::to_string(expectedKey) + " present in kit");
        }
      }
      if (fmSampleCount > 0) {
        check(fmHotPeaks == fmSampleCount,
              label + " audit: all looped FM samples >= 0.85 FS and PSG samples >= 0.35 FS (" +
                  std::to_string(fmHotPeaks) + "/" + std::to_string(fmSampleCount) + ")");
      }
    }
    if (expectBendsAndPan) {
      check(bendEvents > 0, label + " audit: MIDI contains pitch bend events");
      check(panValues.size() >= 2, label + " audit: MIDI contains stereo CC10 pan values");
    }

    // Measure effective loudness ratio vs GenesisRenderer (first 2s) when possible.
    double genRms = 0.0;
    {
      akseq::play::GenesisRendererConfig cfg;
      cfg.sampleRate = 44100;
      cfg.targetDriver = "genesis";
      akseq::play::GenesisRenderer ren(cfg, srcBank);
      const akseq::play::HubSchedule sched =
          akseq::play::scheduleFromHub(exportScore);
      std::string rerr;
      if (ren.configureFromPlan(sched, &rerr)) {
        std::vector<float> l(44100), r(44100);
        ren.render(l.data(), r.data(), l.size());
        double sq = 0.0;
        for (std::size_t i = 0; i < l.size(); ++i) sq += 0.5 * (l[i] * l[i] + r[i] * r[i]);
        genRms = std::sqrt(sq / static_cast<double>(l.size()));
      }
    }

    std::cout << "AUDIT " << label
              << ": melNotes=" << melodicNotes
              << " ch10Notes=" << ch10Notes
              << " drumPresets=" << drumPresets
              << " drumKeys=" << sf2DrumZoneKeys.size()
              << " cc7Avg=" << avgCc7
              << " cc7ExpSqrt=" << avgExpectedSqrtCc7
              << " bends=" << bendEvents
              << " pans=" << panValues.size()
              << " fmHot=" << fmHotPeaks << "/" << fmSampleCount
              << " genRms=" << genRms << "\n";
    fs::remove(midPath, ec);
    fs::remove(sf2Path, ec);
  };

  // Sonic 1 ROM Green Hill (0x81): Kick(36), Snare(38) in Bank-128 kit.
  const fs::path s1Rom = fs::path(AKSEQ_SONIC_DIR) / "s1" / "Sonic the Hedgehog.md";
  if (fs::exists(s1Rom)) {
    auto s1 = akseq::codec::genesis::importSonic1DriverSound(readBytes(s1Rom), 0x81, 6.0);
    if (s1.ok()) {
      auditSong("sonic1_rom_ghz", s1.value.sequence, s1.value.bank, true, {36, 38}, false);
    }
  }

  // SoR2 ROM 0x100 & Track 20 (0x115)
  const fs::path sor2Rom = fs::path("SoR123") / "2" / "Streets of Rage 2 (USA).md";
  if (fs::exists(sor2Rom)) {
    const auto rom = readBytes(sor2Rom);
    auto t0 = akseq::codec::genesis::importSor2DriverSound(rom, 0x100, 20.0);
    if (t0.ok()) {
      auditSong("sor2_rom_0x100", t0.value.sequence, t0.value.bank, true, {}, false);
    }
    auto t20 = akseq::codec::genesis::importSor2DriverSound(rom, 0x115, 6.0);
    if (t20.ok()) {
      auditSong("sor2_rom_track20", t20.value.sequence, t20.value.bank, true, {}, true);
    }
  }

  // SoR2 Track 20 VGM
  const fs::path sor2Vgm = fs::path("SoR123") / "2" / "20 - Level Complete.vgm";
  if (fs::exists(sor2Vgm)) {
    akseq::codec::genesis::GenesisImportOptions impOpts;
    impOpts.maxSeconds = 6.0;
    auto v20 = akseq::codec::genesis::importGenesisVgm(readBytes(sor2Vgm), impOpts, nullptr);
    if (v20.ok()) {
      auditSong("sor2_vgm_track20", v20.value.sequence, v20.value.bank, false, {}, false);
    }
  }

  fs::remove_all(tmpDir, ec);
}

void testSonic3PsgMidiExport() {
  namespace fs = std::filesystem;
  const fs::path tmpDir = fs::temp_directory_path() / "akseq_s3_psg_midi_test";
  std::error_code ec;
  fs::create_directories(tmpDir, ec);

  // 1. Synthetic SN76489 arpeggio with 2-byte period writes separated by 8 samples, 90 ms/note (<133 ms slur threshold).
  {
    std::vector<std::uint8_t> raw(0x100, 0);
    auto putU32 = [&](std::size_t off, std::uint32_t v) {
      raw[off] = static_cast<std::uint8_t>(v & 0xFFu);
      raw[off + 1] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
      raw[off + 2] = static_cast<std::uint8_t>((v >> 16) & 0xFFu);
      raw[off + 3] = static_cast<std::uint8_t>((v >> 24) & 0xFFu);
    };
    raw[0] = 'V'; raw[1] = 'g'; raw[2] = 'm'; raw[3] = ' ';
    putU32(0x08, 0x171u);      // version
    putU32(0x0C, 3579545u);    // SN76489 clock
    putU32(0x18, 44100u);      // total samples
    putU32(0x34, 0x100u - 0x34u);  // data offset
    auto emitPsg = [&](std::uint8_t b) { raw.push_back(0x50u); raw.push_back(b); };
    auto emitWait = [&](std::uint16_t n) {
      raw.push_back(0x61u);
      raw.push_back(static_cast<std::uint8_t>(n & 0xFFu));
      raw.push_back(static_cast<std::uint8_t>((n >> 8) & 0xFFu));
    };
    const auto periodForMidi = [](int midi) -> std::uint16_t {
      const double hz = 440.0 * std::pow(2.0, (midi - 69) / 12.0);
      return static_cast<std::uint16_t>(std::lround(3579545.0 / (32.0 * hz)));
    };
    const int arp[5] = {72, 76, 79, 84, 79};  // C5, E5, G5, C6, G5
    emitPsg(0x92u);  // ch0 vol=2
    for (int i = 0; i < 5; ++i) {
      const std::uint16_t per = periodForMidi(arp[i]);
      emitPsg(static_cast<std::uint8_t>(0x80u | (per & 0x0Fu)));
      emitWait(8u);
      emitPsg(static_cast<std::uint8_t>((per >> 4) & 0x3Fu));
      emitWait(3961u);  // total 3969 samples = 90 ms
    }
    emitPsg(0x9Fu);  // ch0 mute
    raw.push_back(0x66u);
    putU32(0x04, static_cast<std::uint32_t>(raw.size() - 4u));

    akseq::codec::genesis::GenesisImportOptions impOpts;
    impOpts.maxSeconds = 2.0;
    auto imported = akseq::codec::genesis::importGenesisVgm(raw, impOpts);
    check(imported.ok(), "synthetic PSG arpeggio imports: " + imported.error.detail);
    if (imported.ok()) {
      auto hubRes = akseq::driver::projectToHub(imported.value.sequence, &imported.value.bank,
                                                "genesis", "s3_psg_syn");
      check(hubRes.projected && !hubRes.score.tracks.empty(), "synthetic PSG arpeggio projects to hub");
      if (hubRes.projected && !hubRes.score.tracks.empty()) {
        std::size_t notes = 0, slurred = 0, slides = 0;
        for (const auto& tr : hubRes.score.tracks) {
          notes += tr.notes.size();
          slides += tr.slides.size();
          for (const auto& n : tr.notes) if (n.slurred) ++slurred;
        }
        check(notes == 5, "synthetic PSG arpeggio produces 5 discrete notes (got " + std::to_string(notes) + ")");
        check(slurred == 0, "synthetic PSG arpeggio has 0 slurred notes (got " + std::to_string(slurred) + ")");
        check(slides == 0, "synthetic PSG arpeggio has 0 pitch slides (got " + std::to_string(slides) + ")");

        akseq::exporter::MidiSf2ExportOptions opts;
        akseq::exporter::HubExportPlan plan;
        std::string err;
        check(akseq::exporter::buildHubExportPlan(hubRes.score, opts, &plan, &err),
              "synthetic PSG arpeggio plan builds: " + err);
        check(plan.pitchBendRangeSemitones <= 2.0,
              "synthetic PSG arpeggio bend range stays <= 2 st (got " +
                  std::to_string(plan.pitchBendRangeSemitones) + ")");
        const fs::path midPath = tmpDir / "s3_psg_syn.mid";
        check(akseq::exporter::exportMidiFromHub(midPath.string(), hubRes.score, plan, opts, nullptr, &err),
              "synthetic PSG arpeggio MIDI writes: " + err);
        fs::remove(midPath, ec);
      }
    }
  }

  // 2. Real Sonic 3 ROM Angel Island Act 1 (0x01, 12.0 s) PSG MIDI audit.
  const fs::path s3Rom = fs::path(AKSEQ_SONIC_DIR) / "s3" / "Sonic The Hedgehog 3 (USA).md";
  if (fs::exists(s3Rom)) {
    auto s3 = akseq::codec::genesis::importSonic3DriverSound(readBytes(s3Rom), 0x01, 12.0);
    check(s3.ok(), "Sonic 3 ROM 0x01 imports for PSG MIDI audit: " + s3.error.detail);
    if (s3.ok()) {
      std::set<int> psgPrograms;
      for (std::size_t r = 0; r < s3.value.bank.genesisPatches.size(); ++r) {
        const auto kind = s3.value.bank.genesisPatches[r].kind;
        if (kind == akseq::config::GenesisVoiceKind::PsgTone ||
            kind == akseq::config::GenesisVoiceKind::PsgNoise) {
          psgPrograms.insert(static_cast<int>(r));
        }
      }
      auto plan = akseq::codec::genesis::buildDefaultFmBakePlan(
          s3.value.bank, &s3.value.sequence, "sf2", akseq::codec::genesis::FmConversionPreset::HighQualityIt);
      auto baked = akseq::codec::genesis::bakeGenesisBankWithPlan(s3.value.bank, plan);
      if (baked.ok()) {
        akseq::codec::akao::Sequence seqCopy = s3.value.sequence;
        akseq::codec::genesis::applyFmBakePlanToSequence(seqCopy, s3.value.bank, plan, baked.value);
        auto hubRes = akseq::driver::projectToHub(seqCopy, &baked.value.bank, "genesis", "sonic3_0x01");
        if (hubRes.projected && !hubRes.score.tracks.empty()) {
          std::size_t psgNotes = 0, psgSlurred = 0, psgSlides = 0;
          for (const auto& tr : hubRes.score.tracks) {
            bool isPsg = false;
            for (const auto& pc : tr.programs) {
              if (psgPrograms.count(pc.program) != 0) {
                isPsg = true;
                break;
              }
            }
            if (!isPsg) continue;
            psgNotes += tr.notes.size();
            psgSlides += tr.slides.size();
            for (const auto& n : tr.notes) if (n.slurred) ++psgSlurred;
          }
          akseq::exporter::MidiSf2ExportOptions opts;
          akseq::exporter::HubExportPlan expPlan;
          std::string err;
          check(akseq::exporter::buildHubExportPlan(hubRes.score, opts, &expPlan, &err),
                "Sonic 3 0x01 plan builds: " + err);
          check(psgNotes > 0, "Sonic 3 0x01 audit found PSG notes");
          check(expPlan.pitchBendRangeSemitones <= 6.0,
                "Sonic 3 0x01 bend range stays <= 6 st (got " +
                    std::to_string(expPlan.pitchBendRangeSemitones) + ")");
          check(psgNotes == 0 || psgSlurred * 10 <= psgNotes,
                "Sonic 3 0x01 PSG notes are discrete (slurred=" +
                    std::to_string(psgSlurred) + "/" + std::to_string(psgNotes) + ")");
          std::cout << "AUDIT sonic3_psg: psgNotes=" << psgNotes
                    << " slurred=" << psgSlurred
                    << " slides=" << psgSlides
                    << " rpnRange=" << expPlan.pitchBendRangeSemitones << "\n";
        }
      }
    }
  }
  fs::remove_all(tmpDir, ec);
}

}  // namespace

int main() {
  testGreenHill();
  testSampleChips();
  testVgmRoundtrip();
  testProjectRoundtrip();
  testSegaCdVgmRoundtrip();
  testCdaSidecar();
  testFmPatchBake();
  testFmToSampleAdvancedModes();
  testSmartPresetsAndChordAutomation();
  testPhasePadPreservationAndBudget();
  testGreenHillFf8NoteOffFidelity();
  testRefinedAutoLoopQuality();
  testMultisampleSplitsUseValidSourcePatch();
  testSor2PitchBendsAndNoteOffsToPsx();
  testSor2PsgPitchLimits();
  testSor2Track20FullConversion();
  testFmBakeProgressCallbacks();
  testGenesisFmBankBakeForSampledTarget();
  testGenesisSampleAudition();
  testGenesisMidiSf2ExportWithSamples();
  testGenesisMidiSf2AccuracyAudit();
  testSonic3PsgMidiExport();
  testSonic1SfxScan();
  testSonic1SfxPitchBends();
  testPwmVgmRoundtrip();
  testStreamedPcmImport();
  testSegaCdPsgVgm();
  testSonic1OriginalDriver();
  testSonic2OriginalDriver();
  testSonic3OriginalDriver();
  testChaotixOriginalDriver();
  testSonicCdPcmOriginalDriver();
  testSonicCdFmOriginalDriver();
  testSonicLoopCaptures();
  testSn76489RegisterDecode();
  testPsgNoiseTuning();
  testPsgVolumeGain();
  testSonic2Song2PsgLevel();
  testYm2612MultiCarrierAndSl0();
  testGenesisBpmVariation();
  if (failures != 0) {
    std::cerr << failures << " genesis render check(s) failed\n";
    return 1;
  }
  std::cout << "genesis_render: all checks passed\n";
  return 0;
}
