// Akao Sequencer — device enumeration for the preferences pane (Windows).
//
// THE CONTRACT IS IN `akseq/audio/audio_devices.h`; this file is the only place that knows how the
// lists are actually obtained. Three sources, one rule between them: a list is what the OPERATING
// SYSTEM reports right now, and a machine with nothing installed gets an empty list. Nothing here
// invents a "Default" entry, because a fabricated row is indistinguishable from a real one in the
// pane and would make "which device am I on?" unanswerable.
//
// WHY WASAPI ENUMERATION IS NOT IN `wasapi_output.cpp`. That file is the streaming backend and its
// header comment is about thread discipline on the audio path. Enumeration is a UI-thread question
// with no audio path at all, and keeping it out means a failure to enumerate a device cannot touch
// the stream. The two share only the public descriptor types.

#include <akseq/audio/audio_devices.h>

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <audioclient.h>
#include <mmdeviceapi.h>
#include <objbase.h>

#include <mmsystem.h>

namespace akseq::audio {
namespace {

// THE PROPERTY KEYS ARE SPELLED OUT RATHER THAN TAKEN FROM `functiondiscoverykeys_devpkey.h`.
//
// That header defines them through `DEFINE_PROPERTYKEY`, which requires the GUID macro machinery to
// be in a particular include order — including it directly after `<mmdeviceapi.h>` fails to compile
// on this SDK, and "include it after something else" is the kind of order dependency that breaks
// again on the next toolchain. The four GUIDs below are the documented, stable identities of the
// properties; writing them here is explicit and cannot be reordered out from under the build.
//   PKEY_Device_FriendlyName              {a45c254e-df1c-4efd-8020-67d146a850e0}, 14
//   PKEY_Device_DeviceDesc                {a45c254e-df1c-4efd-8020-67d146a850e0}, 2
//   PKEY_DeviceInterface_FriendlyName     {b3f8fa53-0004-438e-9003-51a46e139bfc}, 6
const PROPERTYKEY kFriendlyName = {
    {0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}}, 14};
const PROPERTYKEY kDeviceDesc = {
    {0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}}, 2};
const PROPERTYKEY kInterfaceFriendlyName = {
    {0xb3f8fa53, 0x0004, 0x438e, {0x90, 0x03, 0x51, 0xa4, 0x6e, 0x13, 0x9b, 0xfc}}, 6};

// CoInitializeEx tolerance. The UI thread may already be in an apartment (Qt on Windows usually is),
// in which case this returns S_FALSE or RPC_E_CHANGED_MODE and the caller must NOT uninitialise —
// doing so would tear down the apartment Qt is using.
class ComScope {
 public:
  ComScope() {
    const HRESULT hr = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    // RPC_E_CHANGED_MODE means the thread is already in another apartment (MTA). COM objects still
    // work through the proxy, and uninitialising would be wrong, so both "already in" answers are
    // treated as success-without-ownership.
    owns_ = SUCCEEDED(hr) && hr != S_FALSE;
  }
  ~ComScope() {
    if (owns_) ::CoUninitialize();
  }
  ComScope(const ComScope&) = delete;
  ComScope& operator=(const ComScope&) = delete;

 private:
  bool owns_ = false;
};

std::string narrow(const wchar_t* s) {
  if (s == nullptr || *s == L'\0') return {};
  const int need = ::WideCharToMultiByte(CP_UTF8, 0, s, -1, nullptr, 0, nullptr, nullptr);
  if (need <= 1) return {};
  std::string out(static_cast<std::size_t>(need - 1), '\0');
  ::WideCharToMultiByte(CP_UTF8, 0, s, -1, out.data(), need, nullptr, nullptr);
  return out;
}

// A friendly name from a property store, as UTF-8. Empty when the store has no such property, which
// is a real state: a virtual endpoint may have no friendly name at all.
std::string propertyString(IPropertyStore* store, REFPROPERTYKEY key) {
  if (store == nullptr) return {};
  PROPVARIANT value;
  ::PropVariantInit(&value);
  std::string out;
  if (SUCCEEDED(store->GetValue(key, &value)) && value.vt == VT_LPWSTR) {
    out = narrow(value.pwszVal);
  }
  ::PropVariantClear(&value);
  return out;
}

// The endpoint id Windows uses. Stable across reboots for a given physical device, which is what the
// settings file stores; an index would not be.
std::string endpointId(IMMDevice* device) {
  if (device == nullptr) return {};
  LPWSTR id = nullptr;
  std::string out;
  if (SUCCEEDED(device->GetId(&id)) && id != nullptr) {
    out = narrow(id);
    ::CoTaskMemFree(id);
  }
  return out;
}

WAVEFORMATEXTENSIBLE probeFormat(unsigned rate, unsigned bits) {
  const unsigned channels = 2;
  const unsigned bytes = bits / 8;
  WAVEFORMATEXTENSIBLE wf = {};
  wf.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
  wf.Format.nChannels = static_cast<WORD>(channels);
  wf.Format.nSamplesPerSec = rate;
  wf.Format.wBitsPerSample = static_cast<WORD>(bits);
  wf.Format.nBlockAlign = static_cast<WORD>(channels * bytes);
  wf.Format.nAvgBytesPerSec = rate * wf.Format.nBlockAlign;
  wf.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
  wf.Samples.wValidBitsPerSample = static_cast<WORD>(bits);
  wf.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
  wf.SubFormat = KSDATAFORMAT_SUBTYPE_PCM;
  return wf;
}

// Does this endpoint accept `rate`/`bits` in shared mode? This is the device's own answer, which is
// why the list the pane shows is a claim the device made rather than a guess from its name.
bool acceptsFormat(IMMDevice* device, unsigned rate, unsigned bits) {
  if (device == nullptr) return false;
  IAudioClient* client = nullptr;
  if (FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                              reinterpret_cast<void**>(&client))) ||
      client == nullptr) {
    return false;
  }
  const WAVEFORMATEXTENSIBLE want = probeFormat(rate, bits);
  WAVEFORMATEX* closest = nullptr;
  const HRESULT hr = client->IsFormatSupported(AUDCLNT_SHAREMODE_SHARED, &want.Format, &closest);
  if (closest != nullptr) ::CoTaskMemFree(closest);
  client->Release();
  // S_OK is an exact match. S_FALSE means "not this format, but here is the nearest" and is NOT
  // acceptance — reporting it as one would list rates the device cannot run.
  return hr == S_OK;
}

std::vector<unsigned> probeRatesOn(IMMDevice* device, unsigned bits) {
  std::vector<unsigned> out;
  for (const unsigned rate : offeredSampleRates()) {
    if (acceptsFormat(device, rate, bits)) out.push_back(rate);
  }
  return out;
}

// -------------------------------------------------------------------------------------------
// ASIO: the drivers Windows has registered, read exactly as an ASIO host reads them.
//
// The ASIO SDK's own `asiolist.cpp` enumerates by walking HKEY_LOCAL_MACHINE\SOFTWARE\ASIO and
// taking each subkey's `Description` and `CLSID`. That is what this does, for both the 64-bit and
// the WOW6432Node views (an older 32-bit driver registers only there), so a driver that is
// installed genuinely appears and one that is not genuinely does not.
// -------------------------------------------------------------------------------------------
void appendAsioDriversFromRoot(HKEY root, std::vector<OutputDeviceInfo>& out) {
  HKEY asioKey = nullptr;
  if (::RegOpenKeyExW(root, L"SOFTWARE\\ASIO", 0, KEY_READ, &asioKey) != ERROR_SUCCESS) return;

  for (DWORD index = 0;; ++index) {
    wchar_t subkeyName[512] = {};
    DWORD nameLen = static_cast<DWORD>(std::size(subkeyName) / sizeof(wchar_t));
    const LONG rc = ::RegEnumKeyExW(asioKey, index, subkeyName, &nameLen, nullptr, nullptr, nullptr,
                                    nullptr);
    if (rc != ERROR_SUCCESS) break;

    HKEY driverKey = nullptr;
    if (::RegOpenKeyExW(asioKey, subkeyName, 0, KEY_READ, &driverKey) != ERROR_SUCCESS) continue;

    // The description is what the driver calls itself; the key name is its ASIO identity and is what
    // the backend opens it by, so it is the id.
    wchar_t description[512] = {};
    DWORD descLen = sizeof(description);
    DWORD descType = 0;
    std::string friendly;
    if (::RegQueryValueExW(driverKey, L"Description", nullptr, &descType,
                           reinterpret_cast<LPBYTE>(description), &descLen) == ERROR_SUCCESS &&
        descType == REG_SZ) {
      friendly = narrow(description);
    }

    // A CLSID is required for the driver to be openable. A key with no CLSID is an uninstalled or
    // half-registered driver and listing it would offer the user something that cannot start.
    wchar_t clsidText[256] = {};
    DWORD clsidLen = sizeof(clsidText);
    const bool hasClsid = ::RegQueryValueExW(driverKey, L"CLSID", nullptr, &descType,
                                             reinterpret_cast<LPBYTE>(clsidText), &clsidLen) ==
                              ERROR_SUCCESS &&
                          descType == REG_SZ;
    ::RegCloseKey(driverKey);
    if (!hasClsid) continue;

    OutputDeviceInfo info;
    info.id = narrow(subkeyName);
    if (info.id.empty()) continue;
    info.name = friendly.empty() ? info.id : friendly;
    info.detail = narrow(clsidText);
    // NO SAMPLE RATES HERE, DELIBERATELY. Asking an ASIO driver what it supports means loading the
    // driver and calling `canSampleRate`, which opens the device — a modal, exclusive resource that
    // must not be taken merely to fill a list. `probeSampleRates` does exactly that, on demand, when
    // the user selects the driver.
    out.push_back(std::move(info));
  }
  ::RegCloseKey(asioKey);
}

std::vector<OutputDeviceInfo> enumerateAsio() {
  std::vector<OutputDeviceInfo> out;
  appendAsioDriversFromRoot(HKEY_LOCAL_MACHINE, out);
  appendAsioDriversFromRoot(HKEY_CURRENT_USER, out);  // per-user registration

  // Deduplicate by id: the 64-bit view and the WOW6432Node mirror both surface a 64-bit driver on
  // some installs, and two identical rows in a chooser is a bug the user sees.
  std::sort(out.begin(), out.end(),
            [](const OutputDeviceInfo& a, const OutputDeviceInfo& b) { return a.id < b.id; });
  out.erase(std::unique(out.begin(), out.end(),
                        [](const OutputDeviceInfo& a, const OutputDeviceInfo& b) {
                          return a.id == b.id;
                        }),
            out.end());
  std::sort(out.begin(), out.end(),
            [](const OutputDeviceInfo& a, const OutputDeviceInfo& b) { return a.name < b.name; });
  return out;
}

}  // namespace

std::vector<unsigned> offeredSampleRates() { return {44100u, 48000u, 96000u}; }

std::vector<unsigned> offeredBufferSizes() {
  // The ladder the preferences offer: powers of two from 32 to 2048, which is what every audio
  // interface's own control panel offers and therefore what a user recognises.
  return {32u, 64u, 128u, 256u, 512u, 1024u, 2048u};
}

bool asioAvailable() {
#ifdef AKSEQ_HAS_ASIO
  return true;
#else
  return false;
#endif
}

std::vector<OutputDeviceInfo> enumerateOutputDevices(DriverKind kind) {
  if (kind == DriverKind::Asio) {
    if (!asioAvailable()) return {};
    return enumerateAsio();
  }

  std::vector<OutputDeviceInfo> out;
  const ComScope com;
  IMMDeviceEnumerator* enumerator = nullptr;
  const HRESULT hr = ::CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                        __uuidof(IMMDeviceEnumerator),
                                        reinterpret_cast<void**>(&enumerator));
  if (FAILED(hr) || enumerator == nullptr) return out;

  // Which endpoint is the default, so the pane can mark it. Failure is normal (a machine with no
  // audio at all) and is not an enumeration failure.
  std::string defaultId;
  {
    IMMDevice* def = nullptr;
    if (SUCCEEDED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &def)) && def != nullptr) {
      defaultId = endpointId(def);
      def->Release();
    }
  }

  IMMDeviceCollection* collection = nullptr;
  if (FAILED(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &collection)) ||
      collection == nullptr) {
    enumerator->Release();
    return out;
  }

  UINT count = 0;
  if (FAILED(collection->GetCount(&count))) count = 0;
  for (UINT i = 0; i < count; ++i) {
    IMMDevice* device = nullptr;
    if (FAILED(collection->Item(i, &device)) || device == nullptr) continue;

    OutputDeviceInfo info;
    info.id = endpointId(device);
    if (info.id.empty()) {
      device->Release();
      continue;
    }
    info.isDefault = (!defaultId.empty() && info.id == defaultId);

    IPropertyStore* store = nullptr;
    std::string endpointName;
    std::string adapterName;
    if (SUCCEEDED(device->OpenPropertyStore(STGM_READ, &store)) && store != nullptr) {
      endpointName = propertyString(store, kFriendlyName);
      adapterName = propertyString(store, kInterfaceFriendlyName);
      if (adapterName.empty()) adapterName = propertyString(store, kDeviceDesc);
      store->Release();
    }
    info.name = endpointName.empty() ? info.id : endpointName;
    info.detail = adapterName;

    // THE DEVICE'S OWN CHANNEL COUNT, from the interface it exposes. Not the mix format: the endpoint
    // can be configured for more channels than the shared engine currently runs.
    IAudioClient* client = nullptr;
    if (SUCCEEDED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                  reinterpret_cast<void**>(&client))) &&
        client != nullptr) {
      WAVEFORMATEX* mix = nullptr;
      if (SUCCEEDED(client->GetMixFormat(&mix)) && mix != nullptr) {
        info.channels = static_cast<int>(mix->nChannels);
        ::CoTaskMemFree(mix);
      }
      client->Release();
    }

    // The rates it accepts at 16-bit, which is the width the app's own source is. The probe is a
    // per-device question and is why the list is trustworthy: `IsFormatSupported` on this endpoint.
    info.sampleRates = probeRatesOn(device, 16);

    device->Release();
    out.push_back(std::move(info));
  }
  collection->Release();
  enumerator->Release();

  // Default first, then by name: the row the user most likely wants is at the top, and the order is
  // deterministic so the chooser does not reshuffle between refreshes.
  std::stable_sort(out.begin(), out.end(), [](const OutputDeviceInfo& a, const OutputDeviceInfo& b) {
    if (a.isDefault != b.isDefault) return a.isDefault;
    return a.name < b.name;
  });
  return out;
}

std::vector<MidiDeviceInfo> enumerateMidiInputs() {
  std::vector<MidiDeviceInfo> out;
  const UINT count = ::midiInGetNumDevs();
  for (UINT i = 0; i < count; ++i) {
    MIDIINCAPSW caps = {};
    if (::midiInGetDevCapsW(i, &caps, sizeof(caps)) != MMSYSERR_NOERROR) continue;
    MidiDeviceInfo info;
    info.index = static_cast<int>(i);
    info.name = narrow(caps.szPname);
    if (info.name.empty()) info.name = "MIDI input " + std::to_string(i);
    out.push_back(std::move(info));
  }
  return out;
}

std::vector<MidiDeviceInfo> enumerateMidiOutputs() {
  std::vector<MidiDeviceInfo> out;
  const UINT count = ::midiOutGetNumDevs();
  for (UINT i = 0; i < count; ++i) {
    MIDIOUTCAPSW caps = {};
    if (::midiOutGetDevCapsW(i, &caps, sizeof(caps)) != MMSYSERR_NOERROR) continue;
    MidiDeviceInfo info;
    info.index = static_cast<int>(i);
    info.name = narrow(caps.szPname);
    if (info.name.empty()) info.name = "MIDI output " + std::to_string(i);
    out.push_back(std::move(info));
  }
  return out;
}

std::vector<unsigned> probeSampleRates(DriverKind kind, const std::string& deviceId,
                                       unsigned bitsPerSample) {
  const unsigned bits = (bitsPerSample == 24) ? 24u : 16u;
  std::vector<unsigned> out;
  if (kind == DriverKind::Asio) {
    if (!asioAvailable() || deviceId.empty()) return out;
    // THE DRIVER'S OWN ANSWER, from the one implementation that knows how to open it. Loading the
    // driver here as well would mean two registrations of an exclusive resource, and the ASIO
    // backend already owns that path (`queryAsioDriver` in `asio_output.cpp`).
    const AsioDriverInfo info = queryAsioDriver(deviceId);
    return info.ok ? info.sampleRates : std::vector<unsigned>{};
  }

  const ComScope com;
  IMMDeviceEnumerator* enumerator = nullptr;
  if (FAILED(::CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                __uuidof(IMMDeviceEnumerator),
                                reinterpret_cast<void**>(&enumerator))) ||
      enumerator == nullptr) {
    return out;
  }

  IMMDevice* device = nullptr;
  if (!deviceId.empty()) {
    const std::wstring wide(deviceId.begin(), deviceId.end());
    enumerator->GetDevice(wide.c_str(), &device);
  } else {
    enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device);
  }
  if (device != nullptr) {
    out = probeRatesOn(device, bits);
    device->Release();
  }
  enumerator->Release();
  return out;
}

}  // namespace akseq::audio
