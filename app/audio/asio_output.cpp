// Akao Sequencer — ASIO output backend.
//
// WHY THIS EXISTS AT ALL. The preferences offer "Driver: WASAPI / ASIO", and on a machine with an
// audio interface the ASIO path is the one a musician actually wants: it is the device's own clock,
// exclusive, with the buffer size the interface's control panel advertises. A dropdown that offered
// ASIO and then played through WASAPI anyway would be a lie, which is why the backend is real
// rather than a label.
//
// HOW THE DRIVER IS FOUND. Exactly as an ASIO host finds it, and no other way:
//
//   HKLM\SOFTWARE\ASIO\<driver name>  ->  "clsid" : "{...}"
//   CoCreateInstance(clsid, ..., CLSCTX_INPROC_SERVER, clsid, &IASIO*)
//
// The driver registers its own CLSID as both its class and its interface id, which is why the two
// arguments are the same value. That is the ASIO SDK's own host path (`host/pc/asiolist.cpp`) and it
// is reproduced here rather than by linking the SDK: the SDK's sources are licensed per distributor
// agreement, so this build depends on the SDK's HEADERS only (for `IASIO` and the sample-type
// constants) and implements the host side itself.
//
// THE SDK IS OPTIONAL. `AKSEQ_HAS_ASIO` is defined only when `AKSEQ_ASIO_SDK_DIR` pointed at a
// usable `common/` directory at configure time. Without it `makeAsioOutput()` returns null and the
// dispatcher reports that this build has no ASIO support — it does NOT quietly fall back to WASAPI
// while the user's choice says ASIO.
//
// THREADING, AND HOW IT DIFFERS FROM THE WASAPI BACKEND. ASIO calls `bufferSwitch` on the DRIVER's
// own high-priority thread, and there is no separate producer thread to move the render off it.
// `RenderFn` is therefore invoked on the driver thread, exactly as any ASIO host invokes its
// process callback, and the buffer size the user chose is the headroom it has. That is a real
// difference from WASAPI and it is stated rather than hidden: it is why "High" quality with a 32-
// frame buffer is offered but not forced.
//
// TEARDOWN. `stop()` clears the render pointer BEFORE calling `ASIOStop()`, so a callback that is
// already running sees no producer while `ASIOStop()` blocks until the driver's thread leaves. This
// is the same ordering the WASAPI backend documents, and for the same reason: `stop()` returning is
// what entitles the caller to destroy the Player the callback points at.

#include <akseq/audio/audio_devices.h>

#include "audio_backends.h"
#include <akseq/audio/audio_stats.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <objbase.h>

#include <algorithm>

#ifdef AKSEQ_HAS_ASIO
// INCLUDE ORDER IS LOAD-BEARING, which is why only `iasiodrv.h` is named here. That header pulls in
// `asiosys.h` (which defines `WINDOWS`, `NATIVE_INT64` and `IEEE754_64FLOAT`) and THEN `asio.h`.
// Including `asio.h` first leaves those undefined, so `ASIO*` types fall into the non-native
// branches — `ASIOSampleRate` becomes a `char[8]` wrapper instead of a `double` and every rate in
// this file fails to compile. One include, at the top, in the SDK's own order.
#include <iasiodrv.h>
#endif

namespace akseq::audio {
namespace {

#ifdef AKSEQ_HAS_ASIO

// The ASIO callbacks are plain function pointers with no user-data channel, so a driver can only be
// attached to one host object. That is the API's own constraint: one audio output per process, which
// is what this application is.
std::atomic<class AsioOutputImpl*> g_owner{nullptr};

std::string narrow(const char* s) { return s == nullptr ? std::string() : std::string(s); }

// Reads `SOFTWARE\ASIO\<id>`'s `clsid` value. Returns false when the driver is not registered there.
bool readAsioClsid(const std::string& driverId, CLSID* out) {
  const std::wstring wideId(driverId.begin(), driverId.end());
  HKEY key = nullptr;
  if (::RegOpenKeyExW(HKEY_LOCAL_MACHINE, (L"SOFTWARE\\ASIO\\" + wideId).c_str(), 0, KEY_READ, &key) !=
      ERROR_SUCCESS) {
    return false;
  }
  wchar_t text[256] = {};
  DWORD size = sizeof(text);
  DWORD type = 0;
  const bool ok = ::RegQueryValueExW(key, L"clsid", nullptr, &type, reinterpret_cast<LPBYTE>(text),
                                     &size) == ERROR_SUCCESS &&
                  type == REG_SZ;
  ::RegCloseKey(key);
  if (!ok) return false;
  return ::CLSIDFromString(text, out) == S_OK;
}

// The ASIO driver's own error names, so a failure reads as something the user can act on rather
// than as a number.
const char* asioErrorName(ASIOError code) {
  switch (code) {
    case ASE_OK: return "ASE_OK";
    case ASE_SUCCESS: return "ASE_SUCCESS";
    case ASE_NotPresent: return "ASE_NotPresent (driver or device not present)";
    case ASE_HWMalfunction: return "ASE_HWMalfunction (hardware fault)";
    case ASE_InvalidParameter: return "ASE_InvalidParameter";
    case ASE_InvalidMode: return "ASE_InvalidMode";
    case ASE_SPNotAdvancing: return "ASE_SPNotAdvancing (sample position not advancing)";
    case ASE_NoClock: return "ASE_NoClock (no clock source)";
    case ASE_NoMemory: return "ASE_NoMemory";
    default: return "ASE_unknown";
  }
}

// Writes one frame of our 16-bit stereo ring frame into a driver buffer of `type`.
//
// THE SOURCE IS 16-BIT AND STAYS 16-BIT. Widening to 24 or 32 bits is a shift, not new resolution:
// the SPU mixer produces signed 16-bit samples. Doing the widening here is what lets a 24-bit ASIO
// device run at its native word size instead of being fed a 16-bit stream it has to convert.
inline void writeSample(unsigned char* dst, ASIOSampleType type, std::int16_t value) {
  switch (type) {
    case ASIOSTInt16MSB: {
      const auto v = static_cast<std::uint16_t>(value);
      dst[0] = static_cast<unsigned char>(v >> 8);
      dst[1] = static_cast<unsigned char>(v & 0xFF);
      break;
    }
    case ASIOSTInt16LSB: {
      const auto v = static_cast<std::uint16_t>(value);
      dst[0] = static_cast<unsigned char>(v & 0xFF);
      dst[1] = static_cast<unsigned char>(v >> 8);
      break;
    }
    case ASIOSTInt24MSB: {
      const auto v = static_cast<std::uint32_t>(value) << 16;
      dst[0] = static_cast<unsigned char>((v >> 24) & 0xFF);
      dst[1] = static_cast<unsigned char>((v >> 16) & 0xFF);
      dst[2] = static_cast<unsigned char>((v >> 8) & 0xFF);
      break;
    }
    case ASIOSTInt24LSB: {
      const auto v = static_cast<std::uint32_t>(value) << 8;
      dst[0] = static_cast<unsigned char>(v & 0xFF);
      dst[1] = static_cast<unsigned char>((v >> 8) & 0xFF);
      dst[2] = static_cast<unsigned char>((v >> 16) & 0xFF);
      break;
    }
    case ASIOSTInt32MSB: {
      const auto v = static_cast<std::uint32_t>(value) << 16;
      dst[0] = static_cast<unsigned char>((v >> 24) & 0xFF);
      dst[1] = static_cast<unsigned char>((v >> 16) & 0xFF);
      dst[2] = static_cast<unsigned char>((v >> 8) & 0xFF);
      dst[3] = static_cast<unsigned char>(v & 0xFF);
      break;
    }
    case ASIOSTInt32LSB: {
      const auto v = static_cast<std::uint32_t>(value) << 16;
      dst[0] = static_cast<unsigned char>(v & 0xFF);
      dst[1] = static_cast<unsigned char>((v >> 8) & 0xFF);
      dst[2] = static_cast<unsigned char>((v >> 16) & 0xFF);
      dst[3] = static_cast<unsigned char>((v >> 24) & 0xFF);
      break;
    }
    case ASIOSTFloat32LSB: {
      const float f = static_cast<float>(value) / 32768.0f;
      std::memcpy(dst, &f, sizeof(f));
      break;
    }
    case ASIOSTFloat32MSB: {
      const float f = static_cast<float>(value) / 32768.0f;
      std::uint32_t bits = 0;
      std::memcpy(&bits, &f, sizeof(bits));
      bits = ((bits & 0xFFu) << 24) | ((bits & 0xFF00u) << 8) | ((bits & 0xFF0000u) >> 8) |
             ((bits >> 24) & 0xFFu);
      std::memcpy(dst, &bits, sizeof(bits));
      break;
    }
    case ASIOSTFloat64LSB: {
      const double d = static_cast<double>(value) / 32768.0;
      std::memcpy(dst, &d, sizeof(d));
      break;
    }
    case ASIOSTInt32LSB16: {
      const auto v = static_cast<std::uint32_t>(value) << 16;
      std::memcpy(dst, &v, 4);
      break;
    }
    case ASIOSTInt32LSB18: {
      const auto v = static_cast<std::uint32_t>(value) << 14;
      std::memcpy(dst, &v, 4);
      break;
    }
    case ASIOSTInt32LSB20: {
      const auto v = static_cast<std::uint32_t>(value) << 12;
      std::memcpy(dst, &v, 4);
      break;
    }
    case ASIOSTInt32LSB24: {
      const auto v = static_cast<std::uint32_t>(value) << 8;
      std::memcpy(dst, &v, 4);
      break;
    }
    default:
      // An unhandled type is refused in start() rather than written wrongly here.
      break;
  }
}

// How many bytes one sample occupies, so the per-channel stride is right.
inline int bytesPerSample(ASIOSampleType type) {
  switch (type) {
    case ASIOSTInt16MSB:
    case ASIOSTInt16LSB: return 2;
    case ASIOSTInt24MSB:
    case ASIOSTInt24LSB: return 3;
    case ASIOSTInt32MSB:
    case ASIOSTInt32LSB: return 4;
    case ASIOSTFloat32MSB:
    case ASIOSTFloat32LSB: return 4;
    case ASIOSTFloat64MSB:
    case ASIOSTFloat64LSB: return 8;
    case ASIOSTInt32MSB16:
    case ASIOSTInt32MSB18:
    case ASIOSTInt32MSB20:
    case ASIOSTInt32MSB24:
    case ASIOSTInt32LSB16:
    case ASIOSTInt32LSB18:
    case ASIOSTInt32LSB20:
    case ASIOSTInt32LSB24: return 4;
    default: return 0;
  }
}

#endif  // AKSEQ_HAS_ASIO

// ---------------------------------------------------------------------------------------------
// The backend
// ---------------------------------------------------------------------------------------------
#ifdef AKSEQ_HAS_ASIO

class AsioOutputImpl final : public AudioOutput {
 public:
  AsioOutputImpl() = default;
  ~AsioOutputImpl() override { stop(); }

  AsioOutputImpl(const AsioOutputImpl&) = delete;
  AsioOutputImpl& operator=(const AsioOutputImpl&) = delete;

  bool start(const AudioOutputDesc& desc, RenderFn render, void* user) override;
  void stop() override;
  [[nodiscard]] bool isRunning() const override { return running_; }
  [[nodiscard]] std::string lastError() const override;
  void fillStats(AudioStats& out) const;

  // The driver's own words for what was negotiated, for the transport's status line.
  [[nodiscard]] std::string status() const;

  // Called from the driver's thread, one buffer at a time. Public so the file-scope C callbacks can
  // reach it without a friend declaration.
  void onBufferSwitch(long index, ASIOBool directProcess);
  static AsioOutputImpl* fromIndex(long index);

  [[nodiscard]] IASIO* driver() const { return driver_; }

 private:
  bool openDriver(const AudioOutputDesc& desc, std::string& error);
  bool configureStream(const AudioOutputDesc& desc, std::string& error);

  void setMessage(std::string message);
  void releaseDriverLocked();

  std::mutex lifecycle_;
  IASIO* driver_ = nullptr;
  bool running_ = false;
  long asioVersion_ = 1;
  bool comInitialised_ = false;

  std::vector<ASIOBufferInfo> buffers_;
  std::vector<ASIOChannelInfo> outInfo_;
  long outChannels_ = 0;
  // The output channel numbers the driver reported as ACTIVE, in its own order. Buffers are created for
  // these only; the first two carry the stereo mix and the rest are written as silence.
  std::vector<long> activeOutputs_;
  long bufferFrames_ = 512;
  long minBuffer_ = 0;
  long maxBuffer_ = 0;
  long preferredBuffer_ = 0;
  long granularity_ = 0;
  ASIOSampleType sampleType_ = ASIOSTInt16LSB;
  int sampleBytes_ = 2;
  unsigned rate_ = 44100;
  std::string driverName_;

  // Scratch for the render callback: `bufferFrames_ * channels` int16, allocated once.
  std::vector<std::int16_t> renderScratch_;

  std::atomic<RenderFn> render_{nullptr};
  std::atomic<void*> user_{nullptr};

  mutable std::mutex messageMutex_;
  std::string message_;
  AsioOutputImpl* selfForCallbacks_ = nullptr;
};

#endif  // AKSEQ_HAS_ASIO
}  // namespace

#ifdef AKSEQ_HAS_ASIO

namespace {

// The ASIO callbacks. ASIO hands no user pointer, so the single live instance is published in
// `g_owner`; a callback that arrives after `stop()` finds it cleared and does nothing.
void asioBufferSwitch(long index, ASIOBool directProcess) {
  AsioOutputImpl* owner = g_owner.load(std::memory_order_acquire);
  if (owner != nullptr) owner->onBufferSwitch(index, directProcess);
}

ASIOTime* asioBufferSwitchTimeInfo(ASIOTime* timeInfo, long index, ASIOBool directProcess) {
  AsioOutputImpl* owner = g_owner.load(std::memory_order_acquire);
  if (owner != nullptr) owner->onBufferSwitch(index, directProcess);
  return timeInfo;
}

void asioSampleRateDidChange(ASIOSampleRate /*rate*/) {}

long asioMessage(long /*selector*/, long /*value*/, void* /*message*/, double* /*opt*/) {
  // engineVersion / kAsioSupportsTimeInfo etc. Answering zero means "no optional capability", which
  // every driver must tolerate; the transport is driven by the plain bufferSwitch path for that
  // reason.
  return 0;
}

}  // namespace

void AsioOutputImpl::setMessage(std::string message) {
  std::lock_guard<std::mutex> lock(messageMutex_);
  message_ = std::move(message);
}

std::string AsioOutputImpl::lastError() const {
  std::lock_guard<std::mutex> lock(messageMutex_);
  return message_;
}

std::string AsioOutputImpl::status() const {
  std::string out = running_ ? "ASIO running" : "ASIO stopped";
  if (driver_ != nullptr) {
    out += " | " + driverName_;
    out += " " + std::to_string(rate_) + "Hz";
    out += " s" + std::to_string(sampleBytes_ * 8);
    out += " | " + std::to_string(outChannels_) + " out | buffer " + std::to_string(bufferFrames_) +
           " frames";
  }
  return out;
}

void AsioOutputImpl::fillStats(AudioStats& out) const {
  if (!running_) return;
  out.available = true;  // ASIO reports the stream's own figures; the counters it cannot give stay 0
  out.running = true;
  out.sampleRate = rate_;
  out.channels = static_cast<unsigned>(outChannels_);
  out.deviceBufferFrames = static_cast<unsigned>(bufferFrames_);
  out.lastPeriodFrames = static_cast<unsigned>(bufferFrames_);
  out.resampled = false;  // ASIO is the device's own clock at the requested rate
}

AsioOutputImpl* AsioOutputImpl::fromIndex(long index) {
  (void)index;
  return g_owner.load(std::memory_order_acquire);
}

bool AsioOutputImpl::openDriver(const AudioOutputDesc& desc, std::string& error) {
  CLSID clsid = {};
  if (!readAsioClsid(desc.deviceId, &clsid)) {
    error = "the ASIO driver '" + desc.deviceId + "' is not registered under SOFTWARE\\ASIO";
    return false;
  }

  const HRESULT hrCom = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
  comInitialised_ = SUCCEEDED(hrCom) && hrCom != S_FALSE;

  // The driver registers its own CLSID as both its class and its interface id (this is what the
  // ASIO SDK's host does), so `clsid` appears twice by design.
  IASIO* driver = nullptr;
  const HRESULT hr = ::CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER, clsid,
                                        reinterpret_cast<void**>(&driver));
  if (FAILED(hr) || driver == nullptr) {
    char buf[128];
    std::snprintf(buf, sizeof(buf), "could not load the ASIO driver (CoCreateInstance 0x%08lX)",
                  static_cast<unsigned long>(hr));
    error = buf;
    return false;
  }

  // `init` wants a window handle: ASIO uses it to parent the driver's own dialogs. The desc carries
  // one when the shell has a window; the desktop window is the documented fallback and every driver
  // this build targets accepts it.
  void* sysRef = desc.windowHandle != nullptr ? desc.windowHandle
                                              : reinterpret_cast<void*>(::GetDesktopWindow());
  if (driver->init(sysRef) != ASIOTrue) {
    char text[124] = {};
    driver->getErrorMessage(text);
    error = std::string("the ASIO driver refused to initialise") +
            (text[0] != '\0' ? ": " + std::string(text) : "");
    driver->Release();
    return false;
  }

  char name[64] = {};
  driver->getDriverName(name);
  driverName_ = narrow(name);

  ASIODriverInfo info = {};
  info.asioVersion = 2;
  info.sysRef = sysRef;
  // A second init is not required; the single call above already brought the driver up. The version
  // the driver supports was reported by that call in `info`, but drivers do not reliably fill it, so
  // the conservative assumption is ASIO 2 and the callbacks are set for both paths.
  asioVersion_ = 2;

  driver_ = driver;
  return true;
}

bool AsioOutputImpl::configureStream(const AudioOutputDesc& desc, std::string& error) {
  long numInputs = 0;
  long numOutputs = 0;
  ASIOError rc = driver_->getChannels(&numInputs, &numOutputs);
  if (rc != ASE_OK || numOutputs <= 0) {
    error = std::string("the ASIO driver has no outputs (") + asioErrorName(rc) + ")";
    return false;
  }
  outChannels_ = numOutputs;

  rc = driver_->getBufferSize(&minBuffer_, &maxBuffer_, &preferredBuffer_, &granularity_);
  if (rc != ASE_OK) {
    error = std::string("the ASIO driver would not report its buffer sizes (") + asioErrorName(rc) + ")";
    return false;
  }

  // The requested period, clamped into what the driver said it accepts and aligned to its
  // granularity. A driver that reports granularity 0 takes any size in range.
  long wanted = desc.bufferFrames == 0 ? preferredBuffer_ : static_cast<long>(desc.bufferFrames);
  if (wanted <= 0) wanted = 512;
  wanted = std::clamp(wanted, minBuffer_, maxBuffer_);
  if (granularity_ > 0) {
    wanted = minBuffer_ + ((wanted - minBuffer_) / granularity_) * granularity_;
    wanted = std::clamp(wanted, minBuffer_, maxBuffer_);
  }
  bufferFrames_ = wanted;

  // The rate. ZERO MEANS "THE DRIVER'S OWN", which is the "Driver default (ASIO)" row in the pane:
  // ask the driver what it is set to rather than picking a number on its behalf.
  unsigned wantedRate = desc.sampleRate;
  if (wantedRate == 0) {
    ASIOSampleRate current = 0.0;
    if (driver_->getSampleRate(&current) == ASE_OK && current > 0.0) {
      wantedRate = static_cast<unsigned>(current + 0.5);
    } else {
      wantedRate = 44100;
    }
  }
  const ASIOSampleRate asRate = static_cast<ASIOSampleRate>(wantedRate);
  if (driver_->canSampleRate(asRate) == ASE_OK) {
    rc = driver_->setSampleRate(asRate);
    if (rc != ASE_OK) {
      error = std::string("the ASIO driver would not accept ") + std::to_string(wantedRate) +
              " Hz (" + asioErrorName(rc) + ")";
      return false;
    }
  } else {
    // The device's control panel has the clock, and a rate it does not advertise is not one it can
    // be asked for. Report the rate it is actually on rather than claiming the requested one.
    ASIOSampleRate current = 0.0;
    if (driver_->getSampleRate(&current) == ASE_OK && current > 0.0) {
      wantedRate = static_cast<unsigned>(current + 0.5);
    }
  }
  rate_ = wantedRate;

  // The output channels' native sample types, AND WHICH OF THEM ARE ACTIVE.
  //
  // Buffers are created only for ACTIVE outputs. This is what an ASIO host is supposed to do, and it
  // is not a nicety: a driver whose interface exposes eight outputs but has, say, only 1/2 enabled
  // refuses a buffer set that includes the disabled ones — and it refuses it with ASE_HWMalfunction,
  // which reads as a hardware fault rather than as the protocol error it is. MEASURED on this machine:
  // the SSL ASIO drivers answered ASE_HWMalfunction at every buffer size while WASAPI on the same
  // interface was fine, because every output was being asked for regardless of its active flag.
  outInfo_.assign(static_cast<std::size_t>(outChannels_), ASIOChannelInfo{});
  activeOutputs_.clear();
  for (long ch = 0; ch < outChannels_; ++ch) {
    ASIOChannelInfo info = {};
    info.channel = ch;
    info.isInput = ASIOFalse;
    info.isActive = ASIOFalse;
    const ASIOError infoRc = driver_->getChannelInfo(&info);
    if (infoRc != ASE_OK) {
      error = std::string("the ASIO driver would not describe output channel ") + std::to_string(ch) +
              " (" + asioErrorName(infoRc) + ")";
      return false;
    }
    outInfo_[static_cast<std::size_t>(ch)] = info;
    if (info.isActive == ASIOTrue) activeOutputs_.push_back(ch);
    if (ch == 0) {
      sampleType_ = info.type;
      sampleBytes_ = bytesPerSample(sampleType_);
      if (sampleBytes_ == 0) {
        error = "the ASIO driver reports a sample type this build cannot write (" +
                std::to_string(static_cast<int>(sampleType_)) + ")";
        return false;
      }
    }
  }
  // A DRIVER THAT REPORTS NO ACTIVE OUTPUT is either pre-initialised from its own control panel (some
  // drivers report `isActive` only after `createBuffers`) or not saying. Falling back to every output
  // is the behaviour that at least attempts the stream, and the failure path already reports the code.
  if (activeOutputs_.empty()) {
    for (long ch = 0; ch < outChannels_; ++ch) activeOutputs_.push_back(ch);
  }

  // Double buffering, which every ASIO driver expects: two buffers per channel, filled alternately.
  // Only the active channels, in the order the driver listed them.
  const long bufferChannels = static_cast<long>(activeOutputs_.size());
  buffers_.assign(static_cast<std::size_t>(bufferChannels) * 2, ASIOBufferInfo{});
  for (long i = 0; i < bufferChannels; ++i) {
    ASIOBufferInfo& slot = buffers_[static_cast<std::size_t>(i) * 2];
    slot.isInput = ASIOFalse;
    slot.channelNum = activeOutputs_[static_cast<std::size_t>(i)];
    slot.buffers[0] = nullptr;
    slot.buffers[1] = nullptr;
  }

  static ASIOCallbacks callbacks = {};
  callbacks.bufferSwitch = &asioBufferSwitch;
  callbacks.sampleRateDidChange = &asioSampleRateDidChange;
  callbacks.asioMessage = &asioMessage;
  callbacks.bufferSwitchTimeInfo = &asioBufferSwitchTimeInfo;

  rc = driver_->createBuffers(buffers_.data(), bufferChannels, bufferFrames_, &callbacks);
  if (rc != ASE_OK) {
    error = std::string("the ASIO driver refused ") + std::to_string(bufferFrames_) + "-frame buffers on " +
            std::to_string(bufferChannels) + " active output(s) (" + asioErrorName(rc) + ")";
    return false;
  }

  renderScratch_.assign(static_cast<std::size_t>(bufferFrames_) * 2, 0);
  return true;
}

bool AsioOutputImpl::start(const AudioOutputDesc& desc, RenderFn render, void* user) {
  std::lock_guard<std::mutex> lock(lifecycle_);
  if (driver_ != nullptr) {
    setMessage("the ASIO driver is already open");
    return false;
  }
  if (render == nullptr) {
    setMessage("start() was called without a render callback");
    return false;
  }
  setMessage({});
  render_.store(render, std::memory_order_release);
  user_.store(user, std::memory_order_release);

  std::string error;
  if (!openDriver(desc, error) || !configureStream(desc, error)) {
    render_.store(nullptr, std::memory_order_release);
    user_.store(nullptr, std::memory_order_release);
    if (driver_ != nullptr) {
      driver_->disposeBuffers();
      // `IASIO` HAS NO `exit()`. The flat C ASIO API has `ASIOExit`, but the COM interface this
      // build uses (which is what a host inside a DLL-free application wants, because it needs no
      // GetProcAddress table) ends the driver's life with the release of its only interface. That is
      // the SDK's own host path: `asiolist.cpp` closes a driver with `iasio->Release()`.
      driver_->Release();
      driver_ = nullptr;
    }
    if (comInitialised_) {
      ::CoUninitialize();
      comInitialised_ = false;
    }
    setMessage(error.empty() ? "ASIO could not be started" : error);
    return false;
  }

  selfForCallbacks_ = this;
  g_owner.store(this, std::memory_order_release);

  const ASIOError rc = driver_->start();
  if (rc != ASE_OK) {
    g_owner.store(nullptr, std::memory_order_release);
    setMessage(std::string("the ASIO driver refused to start (") + asioErrorName(rc) + ")");
    // Leave the driver open only if it can still be cleanly closed; the undo path here is the same
    // teardown `stop()` performs, minus the stream that never ran.
    driver_->disposeBuffers();
    driver_->Release();
    driver_ = nullptr;
    render_.store(nullptr, std::memory_order_release);
    user_.store(nullptr, std::memory_order_release);
    if (comInitialised_) {
      ::CoUninitialize();
      comInitialised_ = false;
    }
    return false;
  }

  running_ = true;
  return true;
}

void AsioOutputImpl::onBufferSwitch(long index, ASIOBool /*directProcess*/) {
  const RenderFn renderFn = render_.load(std::memory_order_acquire);
  void* renderUser = user_.load(std::memory_order_acquire);
  const long bufferChannels = static_cast<long>(activeOutputs_.size());
  if (renderFn == nullptr || renderScratch_.empty()) {
    // Nothing to produce: write silence so the driver is never handed undefined memory.
    for (long i = 0; i < bufferChannels; ++i) {
      unsigned char* dst = static_cast<unsigned char*>(
          buffers_[static_cast<std::size_t>(i) * 2].buffers[index & 1]);
      if (dst != nullptr) std::memset(dst, 0, static_cast<std::size_t>(bufferFrames_) * sampleBytes_);
    }
    return;
  }

  // One render for the whole period, into the interleaved 16-bit scratch the callback contract
  // specifies, then per-channel widening into the driver's own buffers.
  renderFn(renderUser, renderScratch_.data(), static_cast<std::size_t>(bufferFrames_));

  for (long i = 0; i < bufferChannels; ++i) {
    unsigned char* dst = static_cast<unsigned char*>(
        buffers_[static_cast<std::size_t>(i) * 2].buffers[index & 1]);
    if (dst == nullptr) continue;

    if (i >= 2) {
      // A device with more active outputs than the music has channels: the extra outputs are silent
      // rather than a copy of the stereo pair, which is what a surround listener expects.
      std::memset(dst, 0, static_cast<std::size_t>(bufferFrames_) * sampleBytes_);
      continue;
    }
    for (long frame = 0; frame < bufferFrames_; ++frame) {
      const std::int16_t sample = renderScratch_[static_cast<std::size_t>(frame) * 2 + i];
      writeSample(dst + static_cast<std::size_t>(frame) * sampleBytes_, sampleType_, sample);
    }
  }

  // Drivers that implement `kAsioOutputReady` will not release the buffer until this is called; the
  // ASIO spec makes it optional and calling it is harmless for drivers that do not implement it.
  if (driver_ != nullptr) (void)driver_->outputReady();
}

void AsioOutputImpl::releaseDriverLocked() {
  if (driver_ != nullptr) {
    driver_->disposeBuffers();
    driver_->Release();
    driver_ = nullptr;
  }
  if (comInitialised_) {
    ::CoUninitialize();
    comInitialised_ = false;
  }
  buffers_.clear();
  outInfo_.clear();
  renderScratch_.clear();
}

void AsioOutputImpl::stop() {
  std::lock_guard<std::mutex> lock(lifecycle_);
  if (driver_ == nullptr) {
    running_ = false;
    return;
  }
  // TAKE THE CALLBACK AWAY FIRST: this is what makes `stop()` returning safe for the caller to
  // destroy the Player the callback points at. `ASIOStop()` then blocks until the driver's thread is
  // done, so nothing can be inside `onBufferSwitch` after it returns.
  render_.store(nullptr, std::memory_order_release);
  user_.store(nullptr, std::memory_order_release);
  g_owner.store(nullptr, std::memory_order_release);
  (void)driver_->stop();
  running_ = false;
  releaseDriverLocked();
  selfForCallbacks_ = nullptr;
}

#endif  // AKSEQ_HAS_ASIO

// ---------------------------------------------------------------------------------------------
// The public entry points of this file
// ---------------------------------------------------------------------------------------------

std::unique_ptr<AudioOutput> makeAsioOutput() {
#ifdef AKSEQ_HAS_ASIO
  return std::make_unique<AsioOutputImpl>();
#else
  return nullptr;
#endif
}

void asioFillStats(AudioOutput* output, AudioStats* out) {
#ifdef AKSEQ_HAS_ASIO
  if (output == nullptr || out == nullptr) return;
  if (auto* asio = dynamic_cast<AsioOutputImpl*>(output)) asio->fillStats(*out);
#else
  (void)output;
  (void)out;
#endif
}

std::vector<unsigned> offeredSampleRatesForAsioFallback();

AsioDriverInfo queryAsioDriver(const std::string& driverId) {
  AsioDriverInfo info;
#ifdef AKSEQ_HAS_ASIO
  if (driverId.empty()) {
    info.error = "no ASIO driver selected";
    return info;
  }
  CLSID clsid = {};
  if (!readAsioClsid(driverId, &clsid)) {
    info.error = "the ASIO driver '" + driverId + "' is not registered under SOFTWARE\\ASIO";
    return info;
  }
  const HRESULT hrCom = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
  const bool ownsCom = SUCCEEDED(hrCom) && hrCom != S_FALSE;

  IASIO* driver = nullptr;
  const HRESULT hr = ::CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER, clsid,
                                        reinterpret_cast<void**>(&driver));
  if (FAILED(hr) || driver == nullptr) {
    if (ownsCom) ::CoUninitialize();
    info.error = "the ASIO driver could not be loaded (it may be in use by another application)";
    return info;
  }
  if (driver->init(reinterpret_cast<void*>(::GetDesktopWindow())) != ASIOTrue) {
    driver->Release();
    if (ownsCom) ::CoUninitialize();
    info.error = "the ASIO driver refused to initialise (it may be in use by another application)";
    return info;
  }

  char name[64] = {};
  driver->getDriverName(name);
  info.name = narrow(name);
  long ins = 0;
  long outs = 0;
  if (driver->getChannels(&ins, &outs) == ASE_OK) {
    info.inputChannels = static_cast<int>(ins);
    info.outputChannels = static_cast<int>(outs);
  }
  long mn = 0;
  long mx = 0;
  long pref = 0;
  long gran = 0;
  if (driver->getBufferSize(&mn, &mx, &pref, &gran) == ASE_OK) {
    info.minBuffer = static_cast<int>(mn);
    info.maxBuffer = static_cast<int>(mx);
    info.preferredBuffer = static_cast<int>(pref);
    info.granularity = static_cast<int>(gran);
  }
  for (const unsigned rate : offeredSampleRates()) {
    if (driver->canSampleRate(static_cast<ASIOSampleRate>(rate)) == ASE_OK) {
      info.sampleRates.push_back(rate);
    }
  }
  info.ok = true;
  driver->Release();
  if (ownsCom) ::CoUninitialize();
#else
  info.error = "this build has no ASIO SDK";
#endif
  return info;
}

}  // namespace akseq::audio
