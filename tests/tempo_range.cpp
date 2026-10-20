// Akao Sequencer — the BPM range each OUTPUT driver can actually encode (docs/92).
//
// The Tempo tab now shows the running driver's supported tempo range, minimum to maximum, and the maximum
// is DRIVER-SPECIFIC because each family encodes tempo in its own units. This test pins every row against
// the law function it summarizes, so a display line cannot drift from the arithmetic it claims to report:
//
//   ff7  VERSION_1_0   0xE8 period u16  -> 65535 / 214.998204        = 304.82 BPM
//   ff8/ff9 VERSION_3_x FE 00 tempo u16 -> 65535 / 218.453333        = 299.98 BPM
//   ff4  SNES V1       tempo operand 255 -> ff4TempoToBpm(255)      = 276.72 BPM
//   ff5  SNES V3       tempo operand 255 -> ff5BpmForTempoOperand(255)= 276.72 BPM
//   ff6  SNES V4       tempo operand 255 -> ff6BpmForTempoOperand(255)= 255.41 BPM
//
// The FLOOR is the editor/player's 20 BPM musical floor for every driver: `setTempo` refuses outside
// 20..400 and the Player's tempo map skips a tempo event below 20. The test asserts that too, so the UI
// cannot silently start reporting the raw field minimum (~0.005 BPM) as "supported".

#include "akseq/edit/tempo_range.h"

#include "akseq/codec/akao/akao_effect_map.h"       // kFf7TempoDivisor / kV3TempoDivisor
#include "akseq/codec/snes/akao_snes_v1.h"          // ff4TempoToBpm
#include "akseq/codec/snes/akao_snes_v3_convert.h"  // ff5BpmForTempoOperand
#include "akseq/codec/snes/akao_snes_v4_convert.h"  // ff6BpmForTempoOperand
#include "akseq/config/driver.h"
#include "akseq/edit/song_edit.h"                   // bpmForPeriod: the reader's own law

#include <cmath>
#include <cstdio>
#include <string>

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

bool near(double a, double b, double tolerance = 0.01) { return std::fabs(a - b) <= tolerance; }

using akseq::config::AkaoVersion;
using akseq::edit::tempoRangeForDriver;
using akseq::edit::tempoRangeForVersion;

}  // namespace

int main() {
  std::printf("driver tempo range: the minimum to the maximum a driver can encode\n");

  // The floor is the editor/player floor, not the field's raw minimum.
  for (const AkaoVersion version :
       {AkaoVersion::V1_0, AkaoVersion::V1_2, AkaoVersion::V2, AkaoVersion::V3_0, AkaoVersion::V3_1,
        AkaoVersion::V3_2, AkaoVersion::SnesV1, AkaoVersion::SnesV2, AkaoVersion::SnesV3,
        AkaoVersion::SnesV4, AkaoVersion::Nes2A03, AkaoVersion::Unknown}) {
    const auto range = tempoRangeForVersion(version);
    check(near(range.minBpm, akseq::edit::kEditorMinTempoBpm),
          "every driver reports the editor's 20 BPM floor as its minimum");
    check(range.maxBpm > range.minBpm, "and a ceiling above that floor");
  }

  // ff7: the ceiling IS the player's own law at the field maximum, so the tab and the audio cannot disagree.
  {
    const auto ff7 = tempoRangeForVersion(AkaoVersion::V1_0);
    const double readerAtMax = akseq::edit::bpmForPeriod(65535, 48);
    check(near(ff7.maxBpm, 65535.0 / akseq::codec::akao::kFf7TempoDivisor),
          "ff7's ceiling is the 16-bit period maximum through 214.998204");
    check(near(ff7.maxBpm, readerAtMax),
          "which is exactly what the Player's own bpmForPeriod reports for period 65535");
    check(near(ff7.maxBpm, 304.82), "measured: 304.82 BPM");
  }

  // ff8/ff9: the V3.x law's field maximum.
  for (const AkaoVersion version : {AkaoVersion::V3_1, AkaoVersion::V3_2}) {
    const auto range = tempoRangeForVersion(version);
    check(near(range.maxBpm, 65535.0 / akseq::codec::akao::kV3TempoDivisor),
          "ff8/ff9's ceiling is the 16-bit tempo maximum through 218.453333");
    check(near(range.maxBpm, 299.9954), "measured: 299.9954 BPM (65535 / 218.453333)");
  }

  // The SNES rows are their encoders' own operand law at operand 255 - not a rescaled PS1 number.
  {
    const auto ff4 = tempoRangeForVersion(AkaoVersion::SnesV1);
    check(near(ff4.maxBpm, akseq::codec::snes::ff4TempoToBpm(255)),
          "ff4's ceiling is its own tempo-operand law at 255");
    check(near(ff4.maxBpm, 276.6927), "measured: 276.6927 BPM");
    const auto ff5 = tempoRangeForVersion(AkaoVersion::SnesV3);
    check(near(ff5.maxBpm, akseq::codec::snes::ff5BpmForTempoOperand(255)),
          "ff5's ceiling is its own tempo-operand law at 255");
    check(near(ff5.maxBpm, 276.6927), "measured: 276.6927 BPM (the V1-V3 timer target is the same)");
    const auto ff6 = tempoRangeForVersion(AkaoVersion::SnesV4);
    check(near(ff6.maxBpm, akseq::codec::snes::ff6BpmForTempoOperand(255)),
          "ff6's ceiling is its own tempo-operand law at 255");
    check(near(ff6.maxBpm, 255.4087), "measured: 255.4087 BPM (the V4 timer target differs)");
  }

  // THE ORDER IS THE POINT: a song at 300 BPM is expressible on ff7, out of range for ff8/9, and well out of
  // range for the SNES writers. If a future law change flattens these into one number, this fails.
  {
    const double ff7 = tempoRangeForVersion(AkaoVersion::V1_0).maxBpm;
    const double ps2 = tempoRangeForVersion(AkaoVersion::V3_2).maxBpm;
    const double snesV1V3 = tempoRangeForVersion(AkaoVersion::SnesV1).maxBpm;
    const double snesV4 = tempoRangeForVersion(AkaoVersion::SnesV4).maxBpm;
    check(ff7 > ps2 && ps2 > snesV1V3 && snesV1V3 > snesV4,
          "the ceilings are ordered ff7 > ff8/ff9 > ff4/ff5 > ff6");
  }

  // And through the registry the view actually calls: the resolved Current rows answer as their families do.
  {
    const struct {
      const char* id;
      double maxBpm;
    } rows[] = {{"ff7", 304.8165}, {"ff8", 299.9954}, {"ff9", 299.9954}, {"ff4", 276.6927}, {"ff5", 276.6927},
                {"ff6", 255.4087}};
    for (const auto& row : rows) {
      const akseq::config::MusicSystemDriver* driver = akseq::config::driverById(row.id);
      check(driver != nullptr, std::string("the registry resolves the ") + row.id + " row");
      if (driver == nullptr) continue;
      const auto range = tempoRangeForDriver(*driver);
      check(near(range.maxBpm, row.maxBpm),
            std::string("the ") + row.id + " driver's displayed ceiling is " + std::to_string(row.maxBpm) +
                " BPM (got " + std::to_string(range.maxBpm) + ")");
      check(near(range.minBpm, 20.0), std::string("and its floor is 20 BPM (") + row.id + ")");
    }
  }

  std::printf("checks: %d passed, %d failed\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
