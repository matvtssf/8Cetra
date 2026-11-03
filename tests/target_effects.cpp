// Akao Sequencer — the MIDI-import target capability table (config/target_effects.h, docs/153 §153.2).
//
// WHY THIS TEST EXISTS. The MIDI import modal offers "use the driver's own effect" per family, and that
// offer must never be made for a target that would drop it. The table is data; this test is the review that
// keeps the data honest:
//   * every registered OUTPUT driver must have a row (a new writer added without a capability row would
//     otherwise silently make the modal offer nothing);
//   * every row must be filled in and cited, so a family can never be added to the enum and forgotten in
//     the rows;
//   * the cells the importer's decisions depend on are PINNED, so a careless edit to the table fails a
//     build-time test rather than shipping a wrong promise to the user.
//
// Fixture-free: the table is compile-time data.

#include "akseq/config/driver.h"
#include "akseq/config/target_effects.h"
#include "akseq/driver/registry.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", what.c_str());
  }
}

using akseq::config::EffectSupport;
using akseq::config::MidiEffectFamily;
using akseq::config::TargetEffectCapabilities;

const TargetEffectCapabilities& row(std::string_view id) {
  const TargetEffectCapabilities* capabilities = akseq::config::targetEffectCapabilities(id);
  if (capabilities == nullptr) {
    std::printf("  FAIL: no capability row for '%s'\n", std::string(id).c_str());
    ++g_checks;
    ++g_failures;
    static const TargetEffectCapabilities empty{};
    return empty;
  }
  return *capabilities;
}

EffectSupport support(std::string_view id, MidiEffectFamily family) {
  return akseq::config::supportFor(row(id), family);
}

void expectSupport(std::string_view id, MidiEffectFamily family, EffectSupport want,
                   const char* why) {
  const EffectSupport got = support(id, family);
  check(got == want, std::string(id) + " " + akseq::config::midiEffectFamilyName(family) + " = " +
                        akseq::config::effectSupportName(got) + ", want " +
                        akseq::config::effectSupportName(want) + " (" + why + ")");
}

}  // namespace

int main() {
  using namespace akseq;

  std::printf("== rows cover every registered output driver ==\n");
  int driverCount = 0;
  for (const driver::OutputDriver* output : driver::outputDrivers()) {
    ++driverCount;
    const config::TargetEffectCapabilities* capabilities =
        config::targetEffectCapabilities(output->id());
    check(capabilities != nullptr,
          std::string("capability row exists for registered output driver '") +
              std::string(output->id()) + "'");
    if (capabilities != nullptr) {
      check(capabilities->driverId == output->id(), "row id matches the registration id");
    }
  }
  check(driverCount >= 16, "the build registers the full target set (16 writers today)");

  std::printf("== every row is filled in and cited ==\n");
  for (const driver::OutputDriver* output : driver::outputDrivers()) {
    const config::TargetEffectCapabilities* capabilities =
        config::targetEffectCapabilities(output->id());
    if (capabilities == nullptr) continue;
    check(std::string_view(capabilities->citation).empty() == false,
          std::string(output->id()) + " has a citation");
    bool supportsValid = true;
    for (std::size_t i = 0; i < config::kMidiEffectFamilyCount; ++i) {
      const auto value = static_cast<std::uint8_t>(capabilities->support[i]);
      if (value > static_cast<std::uint8_t>(EffectSupport::Dropped)) supportsValid = false;
    }
    check(supportsValid, std::string(output->id()) + " support values are all valid enumerators");
  }

  std::printf("== names resolve for every family and support level ==\n");
  for (std::size_t i = 0; i < config::kMidiEffectFamilyCount; ++i) {
    const auto family = static_cast<MidiEffectFamily>(i);
    check(config::midiEffectFamilyName(family) != nullptr, "family name is non-null");
  }
  for (std::size_t i = 0; i <= static_cast<std::size_t>(EffectSupport::Dropped); ++i) {
    check(config::effectSupportName(static_cast<EffectSupport>(i)) != nullptr,
          "support name is non-null");
  }

  std::printf("== pinned cells: the PlayStations ==\n");
  expectSupport("ff7", MidiEffectFamily::Levels, EffectSupport::Native, "0xA3/0xA9 is FF7's own");
  expectSupport("ff7", MidiEffectFamily::Vibrato, EffectSupport::Native, "0xB4/0xB5 is FF7's own");
  expectSupport("ff7", MidiEffectFamily::PitchSlide, EffectSupport::Native, "0xA4 is FF7's own");
  expectSupport("ff7", MidiEffectFamily::CountedLoop, EffectSupport::Native, "0xC8/0xC9 is FF7's own");
  expectSupport("ff7", MidiEffectFamily::Velocity, EffectSupport::Baked,
                "AKAO has no velocity byte; the merged default bakes it into 0xA8");
  expectSupport("ff7", MidiEffectFamily::SustainPedal, EffectSupport::Baked,
                "the AKAO encoders bake pedal-held lengths, docs/93");
  expectSupport("ff7", MidiEffectFamily::KeySplit, EffectSupport::Baked,
                "one sample per articulation; high notes are program changes");
  expectSupport("ff7", MidiEffectFamily::Aftertouch, EffectSupport::Dropped, "no representation");
  expectSupport("ff7", MidiEffectFamily::GainEnvelope, EffectSupport::Dropped,
                "FF4's GAIN level program is not a PlayStation feature");
  expectSupport("ff8", MidiEffectFamily::KeySplit, EffectSupport::Native, "V3.x multisample");
  expectSupport("ff8", MidiEffectFamily::Legato, EffectSupport::Translated,
                "0xCC real, 0xCD a no-op (docs/63)");
  expectSupport("ff9", MidiEffectFamily::Legato, EffectSupport::Native,
                "both 0xCC and 0xCD measured real on V3_2");
  expectSupport("ff8", MidiEffectFamily::Tuning, EffectSupport::Translated,
                "the V3 tuning law differs from V1 and is recomputed");

  std::printf("== pinned cells: FFX ==\n");
  expectSupport("ffx", MidiEffectFamily::Velocity, EffectSupport::Native, "the FFX note byte");
  expectSupport("ffx", MidiEffectFamily::Vibrato, EffectSupport::Dropped,
                "the FFX writer encodes no LFO arm (docs/144 §144.7)");
  expectSupport("ffx", MidiEffectFamily::PitchSlide, EffectSupport::Baked,
                "the FFX writer only encodes instant 0xA4 (docs/144)");
  expectSupport("ffx", MidiEffectFamily::CountedLoop, EffectSupport::Dropped,
                "counted 0xC9 is not encoded by the FFX writer");
  expectSupport("ffx", MidiEffectFamily::SongLoop, EffectSupport::Native, "0x02/0x03");
  expectSupport("ffx", MidiEffectFamily::KeySplit, EffectSupport::Native, "WD key regions");
  expectSupport("ffx", MidiEffectFamily::SustainPedal, EffectSupport::Native, "0x3C per track");

  std::printf("== pinned cells: the SNES family ==\n");
  expectSupport("ff4", MidiEffectFamily::Adsr, EffectSupport::Baked,
                "FF4 has no ADSR command; the bake is GAIN (docs/87 §5)");
  expectSupport("ff4", MidiEffectFamily::GainEnvelope, EffectSupport::Native,
                "the FF4 GAIN envelope is a target-only feature");
  expectSupport("ff4", MidiEffectFamily::CountedLoop, EffectSupport::Baked,
                "the FF4 writer currently writes an infinite loop and discards the count");
  expectSupport("ff4", MidiEffectFamily::Tuning, EffectSupport::Dropped, "no standing pitch");
  check(row("ff4").vibrato.centsPerDepthUnit == 0.0,
        "FF4 vibrato is an absolute unipolar register offset, so no cents-per-unit law is claimed");
  expectSupport("ff5", MidiEffectFamily::Adsr, EffectSupport::Native, "V3 $EB-$EF");
  expectSupport("ff5", MidiEffectFamily::CountedLoop, EffectSupport::Baked,
                "the FF5 writer re-folds expanded passes and drops model brackets");
  expectSupport("ff5", MidiEffectFamily::Legato, EffectSupport::Baked, "no slur opcode");
  expectSupport("ff6", MidiEffectFamily::Adsr, EffectSupport::Native, "V4 $DD-$E1");
  expectSupport("ff6", MidiEffectFamily::CountedLoop, EffectSupport::Native, "V4 $E2/$E3");
  expectSupport("ff6", MidiEffectFamily::PanLfo, EffectSupport::Dropped, "V4 has no pan LFO");
  expectSupport("ff6", MidiEffectFamily::Tremolo, EffectSupport::Native, "V4 $CB/$CC");
  expectSupport("ct", MidiEffectFamily::CountedLoop, EffectSupport::Native, "V4-CT keeps V4 loops");

  std::printf("== pinned cells: Impulse Tracker ==\n");
  expectSupport("it", MidiEffectFamily::Velocity, EffectSupport::Native, "the per-note table");
  expectSupport("it", MidiEffectFamily::PitchSlide, EffectSupport::Dropped,
                "the IT writer drops 0xA4 slides (it_write.cpp)");
  expectSupport("it", MidiEffectFamily::CountedLoop, EffectSupport::Baked,
                "a module cannot state a repeat count; the writer expands it");
  expectSupport("it", MidiEffectFamily::SongLoop, EffectSupport::Native, "Bxx/Cxx");
  expectSupport("it", MidiEffectFamily::DrumKit, EffectSupport::Native, "keyboard map instrument");

  std::printf("== pinned cells: N-SPC targets are not MIDI destinations yet ==\n");
  for (const std::string_view id : {"actraiser", "actraiser2", "smw"}) {
    expectSupport(id, MidiEffectFamily::Vibrato, EffectSupport::Dropped,
                  "no MIDI-import bridge for N-SPC yet");
    check(std::string_view(row(id).midiImportNote).empty() == false,
          std::string(id) + " states why it cannot be a MIDI import target yet");
  }

  std::printf("== supportsNative agrees with the support level ==\n");
  check(config::supportsNative(row("ff7"), MidiEffectFamily::Vibrato), "ff7 vibrato offerable");
  check(!config::supportsNative(row("ffx"), MidiEffectFamily::Vibrato),
        "ffx vibrato is not offerable (it would be dropped)");
  check(!config::supportsNative(row("ff4"), MidiEffectFamily::Adsr),
        "ff4 ADSR is not an offerable native choice (it is baked)");
  check(config::supportsNative(row("ff4"), MidiEffectFamily::PitchSlide),
        "ff4 pitch slide is offerable through the writer's translation");

  std::printf("== target budgets come from the existing driver catalogue ==\n");
  {
    const config::TargetVoiceBudget ff7 = config::targetVoiceBudget("ff7");
    check(ff7.voices == 24 && ff7.maxTracks == 24 && ff7.oneToOne,
          "ff7: 24 voices, 24 format tracks, one-to-one");
    const config::TargetVoiceBudget snes = config::targetVoiceBudget("ff6");
    check(snes.voices == 8 && snes.maxTracks == 8 && snes.oneToOne,
          "ff6: eight S-DSP voices and eight tracks, one-to-one");
    const config::TargetVoiceBudget ps2 = config::targetVoiceBudget("ffx");
    check(ps2.voices == 48 && ps2.maxTracks == 0 && !ps2.oneToOne,
          "ffx: 48 voices, no format track ceiling, dynamic allocator");
    const config::TargetVoiceBudget it = config::targetVoiceBudget("it");
    check(it.voices == 64 && it.maxTracks == 64 && !it.oneToOne,
          "it: 64 channels/tracks, dynamic at playback");
    const config::TargetVoiceBudget unknown = config::targetVoiceBudget("no-such-driver");
    check(unknown.voices == 0 && unknown.maxTracks == 0 && unknown.oneToOne,
          "unknown id yields a zero budget, never a fabricated one");
  }

  std::printf("== unknown target ids are null, not a guessed row ==\n");
  check(config::targetEffectCapabilities("no-such-driver") == nullptr,
        "an unknown target has no capability row");
  check(config::targetEffectCapabilities("") == nullptr, "an empty target id has no row");

  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
