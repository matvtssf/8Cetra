// Tests for hub ADSR-seconds -> PSX ADSR fields (docs/156 increment 8).
//
// Pinned: a lane measured from a known AKAO envelope inverts back to that envelope's fields with zero reported
// error; a physical lane gets the closest grid point and the residual is REPORTED rather than hidden; the
// sustain level quantizes only to its 16 legal steps; non-PSX targets are refused by name; and the result is
// deterministic and consists of legal field bytes.

#include "akseq/hub/envelope_projection.h"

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

akseq::hub::HubAdsrLane laneOf(double attack, double decay, double sustain, double release) {
  akseq::hub::HubAdsrLane lane;
  lane.attackSeconds = attack;
  lane.decaySeconds = decay;
  lane.sustainLevel = sustain;
  lane.releaseSeconds = release;
  return lane;
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  using namespace akseq::hub;

  std::printf("== envelope projection: a known target envelope inverts back to itself ==\n");
  {
    // Rate 57 = shift 14 / step 1, exponential attack (the documented CT pad's attack half); decay shift 3,
    // sustain index 5, release shift 7. Measure it through the shipping model, then invert the measurements.
    std::array<std::uint8_t, 8> fields{};
    fields[0] = 57;
    fields[1] = 3;
    fields[2] = 5;
    fields[4] = 7;
    fields[5] = 4;  // attack exponential
    const akseq::play::PsxEnvelopeTimes measured = akseq::play::measurePsxEnvelope(fields);
    const HubAdsrLane lane = laneOf(measured.attackSeconds, measured.decaySeconds,
                                    measured.sustainLevel, measured.releaseSeconds);
    std::string reason;
    const auto projection = projectEnvelopeToPsx(lane, &reason);
    check(projection.has_value(), "round-trip: the measured lane projects: " + reason);
    if (projection.has_value()) {
      check(projection->fields[1] == fields[1] && projection->fields[2] == fields[2] &&
                projection->fields[4] == fields[4],
            "round-trip: decay shift, sustain index and release shift are recovered");
      check(projection->attackErrorSeconds < 1e-9 && projection->decayErrorSeconds < 1e-9 &&
                projection->releaseErrorSeconds < 1e-9,
            "round-trip: the measured segments are reproduced with zero reported error");
      check(projection->sustainLevelError < 1e-9, "round-trip: the sustain level is exact");
    }
  }

  std::printf("== envelope projection: a physical lane gets the closest grid point and reports error ==\n");
  {
    const HubAdsrLane lane = laneOf(0.5, 0.2, 0.3, 0.4);
    std::string reason;
    const auto projection = projectEnvelopeToPsx(lane, &reason);
    check(projection.has_value(), "physical: the lane projects: " + reason);
    if (projection.has_value()) {
      check(projection->measured.attackSeconds > 0.0, "physical: the measured attack is positive");
      check(projection->attackErrorSeconds < 0.2,
            "physical: the attack residual is small enough to state (" +
                std::to_string(projection->attackErrorSeconds) + " s)");
      check(projection->decayErrorSeconds < 0.05,
            "physical: the decay residual is small (" +
                std::to_string(projection->decayErrorSeconds) + " s)");
      // The release grid is coarse (32 shifts on one step size): the nearest point to 0.4 s is ~0.07 s away.
      // The point of the check is that the residual is REPORTED and bounded, not that the grid is fine.
      check(projection->releaseErrorSeconds < 0.1,
            "physical: the release residual is bounded and reported (" +
                std::to_string(projection->releaseErrorSeconds) + " s for a 0.4 s target)");
      check(projection->sustainLevelError <= 0.04,
            "physical: the sustain level quantizes only to its 16 legal steps (" +
                std::to_string(projection->sustainLevelError) + ")");
      check(projection->fields[0] <= 0x7F && projection->fields[4] <= 0x1F,
            "physical: the emitted fields are legal field bytes");
    }
  }

  std::printf("== envelope projection: refusals, determinism and edge lanes ==\n");
  {
    const HubAdsrLane lane = laneOf(0.05, 0.05, 0.5, 0.05);
    std::string reason;
    check(!projectEnvelopeToTarget(lane, "ff6", &reason).has_value(),
          "target: a non-PSX target is refused");
    check(reason.find("SNES/IT") != std::string::npos || reason.find("H3c") != std::string::npos,
          "target: the refusal names the SNES/IT step (" + reason + ")");
    check(projectEnvelopeToTarget(lane, "ff8").has_value(), "target: ff8 is a PSX envelope target");

    HubAdsrLane invalid = lane;
    invalid.attackSeconds = -1.0;
    check(!projectEnvelopeToPsx(invalid, &reason).has_value(),
          "refusal: a lane with no measured display time is refused");

    const auto a = projectEnvelopeToPsx(lane);
    const auto b = projectEnvelopeToPsx(lane);
    check(a.has_value() && b.has_value() && a->fields == b->fields,
          "determinism: the same lane projects to the same fields");

    const HubAdsrLane silent = laneOf(0.0, 0.0, 1.0, 0.0);
    const auto edge = projectEnvelopeToPsx(silent, &reason);
    check(edge.has_value(), "edge: a zero/instants lane projects: " + reason);
    if (edge.has_value()) {
      check(edge->measured.sustainLevel == 1.0, "edge: sustain 1.0 maps to the maximum level");
      check(edge->measured.decaySeconds == 0.0, "edge: sustain at maximum makes decay instantaneous");
    }
  }

  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
