// Akao Sequencer — device enumeration on a platform that is not Windows.
//
// THE HONEST ANSWER HERE IS "NOTHING". This tree's audio device layer is WASAPI (and ASIO, when its
// SDK is present), and neither exists off Windows; `createAudioOutput()` returns the silent stub
// there. Listing invented devices would be exactly the placeholder the preferences pane must never
// show, so every enumeration is empty and the pane says the platform does not enumerate audio
// devices. That is a real state with a real sentence, not a failure.
//
// The file exists at all - rather than the header being Windows-only - so the UI can call the same
// functions on every platform and no caller needs an #ifdef around a chooser.

#include <akseq/audio/audio_devices.h>

namespace akseq::audio {

std::vector<unsigned> offeredSampleRates() { return {44100u, 48000u, 96000u}; }

std::vector<unsigned> offeredBufferSizes() { return {32u, 64u, 128u, 256u, 512u, 1024u, 2048u}; }

bool asioAvailable() { return false; }

std::vector<OutputDeviceInfo> enumerateOutputDevices(DriverKind /*kind*/) { return {}; }

std::vector<MidiDeviceInfo> enumerateMidiInputs() { return {}; }

std::vector<MidiDeviceInfo> enumerateMidiOutputs() { return {}; }

std::vector<unsigned> probeSampleRates(DriverKind /*kind*/, const std::string& /*deviceId*/,
                                       unsigned /*bitsPerSample*/) {
  return {};
}

AsioDriverInfo queryAsioDriver(const std::string& /*driverId*/) { return {}; }

}  // namespace akseq::audio
