// Akao Sequencer — audio device and MIDI device enumeration.
//
// WHY THIS IS SEPARATE FROM `audio_output.h`. That header is the frozen streaming contract: it says
// how to make a sound, not which sound card exists. The preferences pane asks a different question —
// "what is on this machine?" — and the answer has to be a REAL list: the user's own devices, with
// the names Windows shows them under, not a table of guesses.
//
// EVERY ENTRY HERE COMES FROM THE OPERATING SYSTEM AT CALL TIME:
//   * WASAPI devices are the active render endpoints from `IMMDeviceEnumerator`.
//   * ASIO devices are the drivers registered under `HKLM\SOFTWARE\ASIO` (and the WOW6432Node
//     mirror), which is exactly how an ASIO host finds them.
//   * MIDI devices are the WinMM driver list (`midiGetNumDevs` / `midiOutGetDevs`).
//
// A machine with none of them gets an EMPTY VECTOR, never a placeholder. The pane then says so,
// which is the honest answer, and it is the one a test can assert against: a hard-coded "Default"
// row would pass any check and lie to the user about what their machine has.
//
// THE IDs ARE STABLE AND OPAQUE. A caller stores the id, not the index: the index shifts when a
// device is unplugged, and a settings file that held an index would silently select a different
// device after a reboot. For WASAPI the id is the endpoint string; for ASIO it is the registry key
// name (the driver's name, which is what ASIO itself uses as its identity).

#pragma once

#include <string>
#include <vector>

#include "akseq/audio/audio_output.h"

namespace akseq::audio {

// `DriverKind` is declared beside the desc in `audio_output.h` (the dispatcher needs it before any
// device list exists), and this header re-exports it so a caller that only enumerates does not have
// to think about the streaming header.

// One output device, as the OS describes it.
struct OutputDeviceInfo {
  std::string id;    // stable, opaque; empty is never returned
  std::string name;  // the friendly name the operating system shows
  std::string detail;  // the driver/vendor behind it, for a second line or a tooltip
  bool isDefault = false;  // this is the system default OUTPUT device right now
  int channels = 0;        // output channels the device reports (0 = the backend does not say)
  // The sample rates this device actually accepts, ascending, from the device itself. For WASAPI
  // these are probed through `IAudioClient::IsFormatSupported`, so a rate that appears here is a
  // rate the endpoint said yes to. For ASIO they come from `canSampleRate`.
  std::vector<unsigned> sampleRates;
};

// One MIDI port, from WinMM. `index` is the WinMM device index the port is addressed by, and `name`
// is the driver's own name (`midiInGetDevCaps` / `midiOutGetDevCaps`), so the list reads the same as
// the one Windows shows in its own sound settings.
struct MidiDeviceInfo {
  int index = 0;
  std::string name;
};

// The rates the preferences offer. Kept here rather than in the UI so the backend and the pane agree
// about what "a rate this device supports" means.
[[nodiscard]] std::vector<unsigned> offeredSampleRates();

// The buffer sizes the preferences offer, in frames, ascending. The user sees every one of them; a
// device that cannot take a value is reported by the backend rather than hidden here, because the
// engine's minimum period is a property of the endpoint and the shared-mode mix, not of the list.
[[nodiscard]] std::vector<unsigned> offeredBufferSizes();

// True when this build carries the ASIO SDK and can stream through ASIO. Never a guess about the
// machine: it is a compile-time capability plus, per call, whether any driver is installed.
[[nodiscard]] bool asioAvailable();

// Enumerate the output devices of one backend. Returns an empty vector when there are none, when the
// platform cannot enumerate (this build is not Windows), or when the driver kind is not compiled in.
[[nodiscard]] std::vector<OutputDeviceInfo> enumerateOutputDevices(DriverKind kind);

// Enumerate WinMM MIDI ports. Empty when the machine has none.
[[nodiscard]] std::vector<MidiDeviceInfo> enumerateMidiInputs();
[[nodiscard]] std::vector<MidiDeviceInfo> enumerateMidiOutputs();

// Probe ONE endpoint for the rates it accepts, so the sample-rate list can follow the device choice.
// `deviceId` empty means the system default. Returns an empty vector when the device cannot be
// opened, which the pane renders as "the device did not report any" rather than as a supported set.
[[nodiscard]] std::vector<unsigned> probeSampleRates(DriverKind kind, const std::string& deviceId,
                                                     unsigned bitsPerSample);

// What an ASIO driver says about itself WITHOUT opening a stream, so the pane can show its channel
// count and the rates it accepts. Opening and closing the driver is a real operation — an ASIO
// driver is an exclusive resource and its own control panel may visibly initialise — so this is
// called on demand (when the driver row is selected), never in a tight loop.
struct AsioDriverInfo {
  bool ok = false;
  std::string name;              // the driver's own name, from `getDriverName`
  int inputChannels = 0;
  int outputChannels = 0;
  int minBuffer = 0;
  int maxBuffer = 0;
  int preferredBuffer = 0;
  int granularity = 0;
  std::vector<unsigned> sampleRates;  // the offered rates this driver answered ASE_OK for
  std::string error;                  // why it could not be opened, when ok is false
};

[[nodiscard]] AsioDriverInfo queryAsioDriver(const std::string& driverId);

}  // namespace akseq::audio
