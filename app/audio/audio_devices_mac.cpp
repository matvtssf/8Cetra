// Akao Sequencer — macOS CoreAudio device enumeration (`akseq_audio`).

#include <akseq/audio/audio_devices.h>

#include <CoreAudio/CoreAudio.h>
#include <CoreFoundation/CoreFoundation.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>
#include <vector>

#if !defined(__APPLE__)
#error "audio_devices_mac.cpp is for macOS only"
#endif

namespace akseq::audio {
namespace {

std::string cfStringToUtf8(CFStringRef ref) {
  if (ref == nullptr) return {};
  const CFIndex len = CFStringGetLength(ref);
  const CFIndex maxBytes = CFStringGetMaximumSizeForEncoding(len, kCFStringEncodingUTF8) + 1;
  std::string out(static_cast<std::size_t>(maxBytes), '\0');
  if (CFStringGetCString(ref, out.data(), maxBytes, kCFStringEncodingUTF8)) {
    out.resize(std::strlen(out.c_str()));
    return out;
  }
  return {};
}

std::string getDeviceStringProp(AudioDeviceID id, AudioObjectPropertySelector sel) {
  CFStringRef str = nullptr;
  UInt32 size = sizeof(str);
  AudioObjectPropertyAddress addr{sel, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
  if (AudioObjectGetPropertyData(id, &addr, 0, nullptr, &size, &str) != noErr || str == nullptr) {
    return {};
  }
  std::string result = cfStringToUtf8(str);
  CFRelease(str);
  return result;
}

int getOutputChannelCount(AudioDeviceID id) {
  AudioObjectPropertyAddress addr{
      kAudioDevicePropertyStreamConfiguration,
      kAudioDevicePropertyScopeOutput,
      kAudioObjectPropertyElementMain,
  };
  UInt32 size = 0;
  if (AudioObjectGetPropertyDataSize(id, &addr, 0, nullptr, &size) != noErr || size == 0) return 0;
  std::vector<std::uint8_t> buf(size);
  auto* list = reinterpret_cast<AudioBufferList*>(buf.data());
  if (AudioObjectGetPropertyData(id, &addr, 0, nullptr, &size, list) != noErr) return 0;
  int total = 0;
  for (UInt32 i = 0; i < list->mNumberBuffers; ++i) {
    total += static_cast<int>(list->mBuffers[i].mNumberChannels);
  }
  return total;
}

std::vector<unsigned> getDeviceSampleRates(AudioDeviceID id) {
  AudioObjectPropertyAddress addr{
      kAudioDevicePropertyAvailableNominalSampleRates,
      kAudioObjectPropertyScopeGlobal,
      kAudioObjectPropertyElementMain,
  };
  UInt32 size = 0;
  if (AudioObjectGetPropertyDataSize(id, &addr, 0, nullptr, &size) != noErr || size == 0) return {};
  const std::size_t count = size / sizeof(AudioValueRange);
  std::vector<AudioValueRange> ranges(count);
  if (AudioObjectGetPropertyData(id, &addr, 0, nullptr, &size, ranges.data()) != noErr) return {};

  std::vector<unsigned> out;
  for (unsigned candidate : offeredSampleRates()) {
    for (const AudioValueRange& r : ranges) {
      if (candidate >= static_cast<unsigned>(std::floor(r.mMinimum)) &&
          candidate <= static_cast<unsigned>(std::ceil(r.mMaximum))) {
        out.push_back(candidate);
        break;
      }
    }
  }
  return out;
}

AudioDeviceID defaultOutputDeviceId() {
  AudioDeviceID id = kAudioObjectUnknown;
  UInt32 size = sizeof(id);
  AudioObjectPropertyAddress addr{
      kAudioHardwarePropertyDefaultOutputDevice,
      kAudioObjectPropertyScopeGlobal,
      kAudioObjectPropertyElementMain,
  };
  AudioObjectGetPropertyData(kAudioObjectSystemObject, &addr, 0, nullptr, &size, &id);
  return id;
}

}  // namespace

std::vector<unsigned> offeredSampleRates() { return {44100u, 48000u, 96000u}; }

std::vector<unsigned> offeredBufferSizes() { return {32u, 64u, 128u, 256u, 512u, 1024u, 2048u}; }

bool asioAvailable() { return false; }

std::vector<OutputDeviceInfo> enumerateOutputDevices(DriverKind kind) {
  if (kind != DriverKind::Wasapi) return {};  // DriverKind::Wasapi is the default OS backend slot

  AudioObjectPropertyAddress addr{
      kAudioHardwarePropertyDevices,
      kAudioObjectPropertyScopeGlobal,
      kAudioObjectPropertyElementMain,
  };
  UInt32 size = 0;
  if (AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &addr, 0, nullptr, &size) != noErr ||
      size == 0) {
    return {};
  }
  std::vector<AudioDeviceID> ids(size / sizeof(AudioDeviceID));
  if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &addr, 0, nullptr, &size, ids.data()) !=
      noErr) {
    return {};
  }

  const AudioDeviceID defId = defaultOutputDeviceId();
  std::vector<OutputDeviceInfo> out;
  for (AudioDeviceID id : ids) {
    const int ch = getOutputChannelCount(id);
    if (ch <= 0) continue;
    OutputDeviceInfo info;
    info.id = std::to_string(static_cast<unsigned long>(id));
    info.name = getDeviceStringProp(id, kAudioDevicePropertyDeviceNameCFString);
    info.detail = getDeviceStringProp(id, kAudioDevicePropertyDeviceManufacturerCFString);
    info.isDefault = (id == defId);
    info.channels = ch;
    info.sampleRates = getDeviceSampleRates(id);
    out.push_back(std::move(info));
  }
  return out;
}

std::vector<MidiDeviceInfo> enumerateMidiInputs() { return {}; }

std::vector<MidiDeviceInfo> enumerateMidiOutputs() { return {}; }

std::vector<unsigned> probeSampleRates(DriverKind kind, const std::string& deviceId,
                                       unsigned /*bitsPerSample*/) {
  if (kind != DriverKind::Wasapi) return {};
  AudioDeviceID id = deviceId.empty()
                         ? defaultOutputDeviceId()
                         : static_cast<AudioDeviceID>(std::strtoul(deviceId.c_str(), nullptr, 10));
  if (id == kAudioObjectUnknown || id == 0) return {};
  return getDeviceSampleRates(id);
}

AsioDriverInfo queryAsioDriver(const std::string& /*driverId*/) { return {}; }

}  // namespace akseq::audio
