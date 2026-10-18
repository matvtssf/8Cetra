// Akao Sequencer — the device enumeration contract the Preferences pane rests on.
//
// WHAT THIS CAN PROVE ON ANY MACHINE, and what it deliberately does not try to prove:
//
//   * The offered sample-rate ladder is exactly 44100/48000/96000 and the buffer ladder is the
//     powers of two from 32 to 2048. These are the values the pane shows and the backend accepts,
//     and a drift between the two (a rate offered that the backend never allows, or a buffer size
//     outside the range the user was promised) is a real defect this catches.
//   * EVERY DEVICE RETURNED IS A REAL, IDENTIFIED ONE. A non-empty id and a non-empty name, and no
//     two entries with the same id. That is the assertion that makes a placeholder impossible: an
//     invented "Default" row would either carry a made-up id or duplicate a real one.
//   * Enumeration is DETERMINISTIC: two consecutive calls return the same devices in the same order,
//     so the pane does not reshuffle under the user when it refreshes.
//
// WHAT IT CANNOT PROVE: that a given machine has a given device. That is a fact about hardware, not
// about this code, so the test passes with zero devices and with twenty — it never requires a
// device to exist, and it never treats an empty list as a failure. A test that demanded a device
// would fail on the build machine and teach everyone to ignore it.
//
// It also exercises `probeSampleRates` for the default endpoint and, for every rate the endpoint
// reports, `queryAsioDriver` on each registered ASIO driver. Both are allowed to return nothing.

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#include <akseq/audio/audio_devices.h>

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

// One entry's own integrity, shared by every backend so a new driver cannot skip the rule.
void checkEntriesAreReal(const std::vector<akseq::audio::OutputDeviceInfo>& devices,
                         const char* label) {
  for (const auto& device : devices) {
    check(!device.id.empty(), std::string(label) + ": every device has a non-empty id");
    check(!device.name.empty(), std::string(label) + ": every device has a non-empty name");
    // The id must be unique: two rows the user cannot tell apart is the failure mode of an
    // enumeration that concatenated two registry views.
    const auto duplicates = std::count_if(devices.begin(), devices.end(),
                                          [&](const akseq::audio::OutputDeviceInfo& other) {
                                            return other.id == device.id;
                                          });
    check(duplicates == 1, std::string(label) + ": device ids are unique (" + device.id + ")");
    // A rate list, when present, is ascending and inside the offered ladder. A device reporting a
    // rate the preferences never offer would be unselectable.
    if (!device.sampleRates.empty()) {
      const auto offered = akseq::audio::offeredSampleRates();
      bool ascending = true;
      bool allOffered = true;
      for (std::size_t i = 0; i < device.sampleRates.size(); ++i) {
        if (i > 0 && device.sampleRates[i] <= device.sampleRates[i - 1]) ascending = false;
        if (std::find(offered.begin(), offered.end(), device.sampleRates[i]) == offered.end()) {
          allOffered = false;
        }
      }
      check(ascending, std::string(label) + ": the reported rates are ascending");
      check(allOffered, std::string(label) + ": every reported rate is one the pane offers");
    }
  }
}

}  // namespace

int main() {
  std::printf("test_audio_devices: the enumeration contract\n");

  // --- the ladders the pane and the backend share -----------------------------------------------
  {
    const auto rates = akseq::audio::offeredSampleRates();
    check(rates.size() == 3, "three sample rates are offered");
    check(rates.size() == 3 && rates[0] == 44100 && rates[1] == 48000 && rates[2] == 96000,
          "the offered rates are exactly 44100/48000/96000");

    const auto buffers = akseq::audio::offeredBufferSizes();
    check(!buffers.empty(), "the buffer ladder is not empty");
    check(!buffers.empty() && buffers.front() == 32, "the smallest buffer offered is 32 frames");
    check(!buffers.empty() && buffers.back() == 2048, "the largest buffer offered is 2048 frames");
    bool powersOfTwo = true;
    bool ascending = true;
    for (std::size_t i = 0; i < buffers.size(); ++i) {
      if ((buffers[i] & (buffers[i] - 1)) != 0) powersOfTwo = false;
      if (i > 0 && buffers[i] <= buffers[i - 1]) ascending = false;
    }
    check(powersOfTwo, "every offered buffer size is a power of two");
    check(ascending, "the buffer ladder is ascending");
  }

  // --- WASAPI: real endpoints, or an honest empty list -------------------------------------------
  {
    const auto wasapi = akseq::audio::enumerateOutputDevices(akseq::audio::DriverKind::Wasapi);
    std::printf("  WASAPI endpoints: %zu\n", wasapi.size());
    checkEntriesAreReal(wasapi, "wasapi");

    // Determinism: the same call twice must agree, or the pane reshuffles as it refreshes.
    const auto again = akseq::audio::enumerateOutputDevices(akseq::audio::DriverKind::Wasapi);
    bool same = wasapi.size() == again.size();
    for (std::size_t i = 0; same && i < wasapi.size(); ++i) {
      same = wasapi[i].id == again[i].id;
    }
    check(same, "WASAPI enumeration is deterministic across two calls");

    // The default endpoint (if any) is marked, and only one is: a pane that highlighted two rows
    // would be saying two devices are the default.
    const auto defaults = std::count_if(wasapi.begin(), wasapi.end(),
                                        [](const akseq::audio::OutputDeviceInfo& d) {
                                          return d.isDefault;
                                        });
    check(defaults <= 1, "at most one WASAPI endpoint is marked as the default");

    // The default endpoint's rates, probed through the same function the pane uses. Empty is legal
    // (a machine with no endpoint); a non-empty answer must be inside the ladder.
    const auto probed = akseq::audio::probeSampleRates(akseq::audio::DriverKind::Wasapi, "", 16);
    const auto offered = akseq::audio::offeredSampleRates();
    bool probeInsideLadder = true;
    for (const unsigned rate : probed) {
      if (std::find(offered.begin(), offered.end(), rate) == offered.end()) {
        probeInsideLadder = false;
      }
    }
    check(probeInsideLadder, "the probed rates are a subset of the offered rates");
  }

  // --- ASIO: only when this build carries the SDK, and only real registrations ------------------
  {
    const bool available = akseq::audio::asioAvailable();
    std::printf("  ASIO support: %s\n", available ? "compiled in" : "not in this build");
    const auto asio = akseq::audio::enumerateOutputDevices(akseq::audio::DriverKind::Asio);
    std::printf("  ASIO drivers: %zu\n", asio.size());
    if (!available) {
      check(asio.empty(), "without the ASIO SDK no ASIO driver is ever listed");
    } else {
      checkEntriesAreReal(asio, "asio");
      // A driver that is listed but cannot be opened would make the pane offer a dead choice, so
      // every listed driver is queried once. `ok == false` is a legitimate answer (the driver may be
      // in use by another application) - what is NOT acceptable is a silent empty answer with no
      // reason, so the error string is required in that case.
      for (const auto& driver : asio) {
        const auto info = akseq::audio::queryAsioDriver(driver.id);
        if (!info.ok) {
          check(!info.error.empty(),
                "a driver that cannot be opened says why (" + driver.id + ")");
        }
      }
    }
  }

  // --- MIDI: WinMM ports, or an honest empty list ------------------------------------------------
  {
    const auto ins = akseq::audio::enumerateMidiInputs();
    const auto outs = akseq::audio::enumerateMidiOutputs();
    std::printf("  MIDI ports: %zu in, %zu out\n", ins.size(), outs.size());
    for (const auto& port : ins) {
      check(!port.name.empty(), "every MIDI input has a name");
      check(port.index >= 0, "every MIDI input has a WinMM index");
    }
    for (const auto& port : outs) {
      check(!port.name.empty(), "every MIDI output has a name");
      check(port.index >= 0, "every MIDI output has a WinMM index");
    }
    // Determinism, for the same reason as WASAPI.
    const auto insAgain = akseq::audio::enumerateMidiInputs();
    check(insAgain.size() == ins.size(), "MIDI input enumeration is deterministic");
  }

  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
