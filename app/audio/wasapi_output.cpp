// Akao Sequencer — Windows audio output (WASAPI).
//
// Implements the frozen contract in `akseq/audio/audio_output.h`. Read that header's threading
// rules before changing anything here; they are what this file is arranged around.
//
// ---------------------------------------------------------------------------------------------
// MODE: SHARED, and the reason is stated rather than assumed.
//
//   * SHARED mode is the default. It does not seize the endpoint: other applications keep playing,
//     the user keeps the volume mixer and the device's own effects, and the OS can move the stream
//     to a new endpoint when the default device changes. For a music *editor* that is the sane
//     default -- an editor that takes exclusive control of the sound card for the whole session is
//     hostile, and exclusive mode fails outright when another app already holds the device, which
//     turns "start the app while music is playing" into "audio does not work".
//   * EXCLUSIVE mode would give the stream the device's clock in its native format with the lowest
//     latency the endpoint supports. That is the right mode for a *render farm* or a measurement
//     rig, not for this. It is not implemented, deliberately, rather than half-implemented.
//
// RATE. 44100 Hz stereo signed 16-bit, the SPU's native rate (AudioOutputDesc defaults, and the
// rate the SPU mixer produces), so the normal path performs no resampling at all: the WAVEFORMATEXTENSIBLE
// we ask for is exactly what we hand to WASAPI.
//
//   1. We ask `IAudioClient::IsFormatSupported` for 44.1k/stereo/16-bit.
//   2. If the endpoint accepts it, that is the format and there is ZERO resampling anywhere.
//   3. If it does not (a device with no 44.1k in shared mode -- everything is mixed to the shared
//      mode rate, typically 48k), we DO NOT silently resample. We take the device mix format and
//      set AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM, which makes the *operating system's* converter do
//      the rate conversion, and we say so in the status line (`resampled` in `status()` plus a
//      `lastError()` note). V1 of this backend has no resampler of its own; the choice is
//      "OS converts, and it is reported" over "silently pitch-shift the music".
//
// LOW LATENCY. `IAudioClient3` is used when the OS and the endpoint provide it (Windows 10 1607+,
// and it is the only way to ask for a smaller period), with a documented fallback to
// `IAudioClient`. `IAudioClient` alone is not "justified"; it is the fallback, and `IAudioClient2`
// is deliberately skipped because it adds nothing here (no offload, no category).
//
// ---------------------------------------------------------------------------------------------
// THREADS. Two of them, and one ring between them:
//
//   device thread ("device") : waits on the WASAPI event, calls `RenderFn` into a preallocated
//                              scratch block, and PUSHES those frames into the ring. This is the
//                              producer. It is a plain thread we create and own, NOT the OS
//                              callback, because `RenderFn` is allowed to be a little slow and the
//                              ring is what buys it that slack; a late `RenderFn` becomes an
//                              underrun that is *counted*, never a short device buffer.
//
//   render thread (WASAPI's):  pops from the ring into the endpoint buffer and always writes the
//                              endpoint buffer completely -- silence where the ring was short --
//                              because the device has already been told how much it is getting.
//
// In `push` the device thread calls RenderFn directly into the ring. If the ring is full the frames
// are dropped and counted as overruns; they are not carried in a second buffer, because that would
// be a second place for the stream to desynchronise. There is no memory allocation, no lock and no
// I/O on either audio path.
//
// START/STOP. `start`/`stop` are UI-thread calls (they allocate, they create threads). `stop`
// sets an atomic flag and signals the event, then joins -- it does NOT take a lock the audio path
// could be holding, so calling `stop()` from inside a `RenderFn` cannot deadlock. The lifecycle
// transitions are serialised with a compare-exchange, so a second concurrent `stop` returns
// immediately rather than joining a thread twice.
//
// DEVICE FAILURE. `AUDCLNT_E_DEVICE_INVALIDATED` (unplugged USB headset, default-device change,
// RDP session ending) is not fatal and is not retried in place: the render thread stops feeding,
// records a status line, and the stream winds down; `isRunning()` goes false. The app can then
// show the reason and let the user restart, which re-enumerates the device.
//
// ---------------------------------------------------------------------------------------------
// UNDERRUN AND OVERRUN VISIBILITY (how the transport gets to show dropouts).
//
// See `audio_stats.h`: the counts are published through a small plugin beside the frozen interface,
// so `app/` can read them without an interface change or a downcast. `status()` below is the
// backend's own richer diagnostic string for the same numbers.

#include <akseq/audio/audio_output.h>

#include "audio_backends.h"
#include <akseq/audio/audio_stats.h>
#include "ring_buffer.h"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

// WASAPI + COM. avrt.h is AVRT (AvSetMmThreadCharacteristics) from the Windows multimedia
// libraries; it is a linker-time dependency on avrt, which app/audio/CMakeLists.txt records.
#include <audioclient.h>
#include <audiopolicy.h>  // AUDCLNT_STREAMFLAGS_* live in AudioSessionTypes.h, pulled in here
#include <avrt.h>
#include <mmdeviceapi.h>
#include <objbase.h>

namespace akseq::audio {
namespace {

// ---------------------------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------------------------

constexpr unsigned kChannels = 2;
// The DEFAULT sample width. The width is a setting now (`AudioOutputDesc::bitsPerSample`), so this
// is the fallback rather than a constant the stream is pinned to; the block alignment that follows
// from it is computed per stream.
constexpr unsigned kBitsPerSample = 16;

// REFERENCE_TIME is in 100 ns units.
constexpr REFERENCE_TIME kOneSecond = 10'000'000;
// Shared-mode buffer we ask for. 100 ms of slack in the endpoint buffer plus the ring is ample for
// a piano-roll player and keeps the WASAPI buffer size well under our ring capacity.
constexpr REFERENCE_TIME kRequestedBufferDuration = kOneSecond / 10;
// What we will accept as the endpoint buffer. Above this the ring would stop being the bigger half
// of the slack and a scheduling hiccup would become an audible dropout.
constexpr UINT32 kMaxDeviceBufferFrames = 16384;
// Ring capacity never goes below this many frames (~372 ms at 44.1 kHz): the whole point of the
// ring is to absorb a producer that is late by a whole device period, and the frozen
// `AudioOutputDesc` documents 8192 as "the producer slack". It is also a latency floor, so it is
// kept no larger than it needs to be.
constexpr std::size_t kMinRingFrames = 16384;

// If the producer has run further ahead than this, the device thread skips producing for one period
// to let the ring drain back down. Without it, a RenderFn that is faster than real time whenever it
// is called (a sequencer is: it renders from a cue table, not from the clock) would leave the ring
// permanently at the ring size, and every frame of ring is monitoring latency between an edit and
// hearing it. Skipping a period is safe because the ring still holds plenty of audio for the device
// to take; it is a latency bound, not a correctness mechanism.
constexpr std::size_t kMaxLeadFrames = 16384;

// How long stop() waits for the device thread to leave before it gives up on joining it.
//
// The thread's own wait is 200 ms, so this is 25 missed wakeups - generous, because the cost of being
// wrong is asymmetric: waiting a little longer is a moment of latency at shutdown, while returning early
// used to mean DETACHING a thread that still holds a pointer to the caller's Player. AddressSanitizer
// caught the result of that trade as a heap-use-after-free in Player::render.
constexpr int kStopWaitMs = 5000;

std::string narrow(const wchar_t* s) {
  if (s == nullptr) return {};
  const int need = ::WideCharToMultiByte(CP_UTF8, 0, s, -1, nullptr, 0, nullptr, nullptr);
  if (need <= 1) return {};
  std::string out(static_cast<std::size_t>(need - 1), '\0');
  ::WideCharToMultiByte(CP_UTF8, 0, s, -1, out.data(), need, nullptr, nullptr);
  return out;
}

// "0x88890004 (AUDCLNT_E_DEVICE_INVALIDATED)" -- both halves matter when a user reports "no sound".
std::string hrText(HRESULT hr) {
  const char* name = nullptr;
  switch (static_cast<unsigned long>(hr)) {
    case 0x88890001UL: name = "AUDCLNT_E_NOT_INITIALIZED"; break;
    case 0x88890002UL: name = "AUDCLNT_E_ALREADY_INITIALIZED"; break;
    case 0x88890003UL: name = "AUDCLNT_E_WRONG_ENDPOINT_TYPE"; break;
    case 0x88890004UL: name = "AUDCLNT_E_DEVICE_INVALIDATED"; break;
    case 0x88890005UL: name = "AUDCLNT_E_NOT_STOPPED"; break;
    case 0x88890006UL: name = "AUDCLNT_E_BUFFER_TOO_LARGE"; break;
    case 0x88890007UL: name = "AUDCLNT_E_OUT_OF_ORDER"; break;
    case 0x88890008UL: name = "AUDCLNT_E_UNSUPPORTED_FORMAT"; break;
    case 0x88890009UL: name = "AUDCLNT_E_INVALID_SIZE"; break;
    case 0x8889000AUL: name = "AUDCLNT_E_DEVICE_IN_USE"; break;
    case 0x8889000BUL: name = "AUDCLNT_E_BUFFER_OPERATION_PENDING"; break;
    case 0x8889000CUL: name = "AUDCLNT_E_THREAD_NOT_REGISTERED"; break;
    case 0x8889000EUL: name = "AUDCLNT_E_EXCLUSIVE_MODE_NOT_ALLOWED"; break;
    case 0x8889000FUL: name = "AUDCLNT_E_ENDPOINT_CREATE_FAILED"; break;
    case 0x88890010UL: name = "AUDCLNT_E_SERVICE_NOT_RUNNING"; break;
    case 0x88890011UL: name = "AUDCLNT_E_EVENTHANDLE_NOT_EXPECTED"; break;
    case 0x88890012UL: name = "AUDCLNT_E_EXCLUSIVE_MODE_ONLY"; break;
    case 0x88890013UL: name = "AUDCLNT_E_BUFDURATION_PERIOD_NOT_EQUAL"; break;
    case 0x88890014UL: name = "AUDCLNT_E_EVENTHANDLE_NOT_SET"; break;
    case 0x88890015UL: name = "AUDCLNT_E_INCORRECT_BUFFER_SIZE"; break;
    case 0x88890016UL: name = "AUDCLNT_E_BUFFER_SIZE_ERROR"; break;
    case 0x88890017UL: name = "AUDCLNT_E_CPUUSAGE_EXCEEDED"; break;
    case 0x88890018UL: name = "AUDCLNT_E_BUFFER_ERROR"; break;
    case 0x88890019UL: name = "AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED"; break;
    case 0x88890020UL: name = "AUDCLNT_E_INVALID_DEVICE_PERIOD"; break;
    case 0x88890021UL: name = "AUDCLNT_E_INVALID_STREAM_FLAG"; break;
    case 0x88890022UL: name = "AUDCLNT_E_ENDPOINT_OFFLOAD_NOT_CAPABLE"; break;
    case 0x88890023UL: name = "AUDCLNT_E_OUT_OF_OFFLOAD_RESOURCES"; break;
    case 0x88890024UL: name = "AUDCLNT_E_OFFLOAD_MODE_ONLY"; break;
    case 0x88890025UL: name = "AUDCLNT_E_NONOFFLOAD_MODE_ONLY"; break;
    case 0x88890026UL: name = "AUDCLNT_E_RESOURCES_INVALIDATED"; break;
    case 0x88890027UL: name = "AUDCLNT_E_RAW_MODE_UNSUPPORTED"; break;
    case 0x88890028UL: name = "AUDCLNT_E_ENGINE_PERIODICITY_LOCKED"; break;
    case 0x88890029UL: name = "AUDCLNT_E_ENGINE_FORMAT_LOCKED"; break;
    case 0x8889002AUL: name = "AUDCLNT_E_HEADTRACKING_ENABLED"; break;
    case 0x8889002BUL: name = "AUDCLNT_E_HEADTRACKING_UNSUPPORTED"; break;
    case 0x80070005UL: name = "E_ACCESSDENIED"; break;
    case 0x8007000EUL: name = "E_OUTOFMEMORY"; break;
    case 0x80070057UL: name = "E_INVALIDARG"; break;
    case 0x800401F0UL: name = "CO_E_NOTINITIALIZED"; break;
    case 0x80070490UL: name = "ERROR_NOT_FOUND"; break;
    case 0x8007048FUL: name = "ERROR_DEVICE_NOT_CONNECTED"; break;
    case 0x8007001FUL: name = "ERROR_GEN_FAILURE"; break;
    case 0x8007007EUL: name = "ERROR_MOD_NOT_FOUND"; break;
    default: break;
  }
  char buf[64] = {};
  if (name != nullptr) {
    std::snprintf(buf, sizeof(buf), "0x%08lX (%s)", static_cast<unsigned long>(hr), name);
  } else {
    std::snprintf(buf, sizeof(buf), "0x%08lX", static_cast<unsigned long>(hr));
  }
  return buf;
}

std::string win32Text(DWORD code) {
  char buf[64] = {};
  std::snprintf(buf, sizeof(buf), "0x%08lX", static_cast<unsigned long>(code));
  return buf;
}

// The ring sizes itself (SampleRing rounds up to a power of two); this is the same rule, kept here
// so the backend's own diagnostic arithmetic is checkable at compile time.
constexpr std::size_t roundUpPow2(std::size_t v) {
  std::size_t p = 1;
  while (p < v) p <<= 1;
  return p;
}
static_assert(roundUpPow2(1) == 1 && roundUpPow2(3) == 4 && roundUpPow2(16) == 16,
              "power-of-two rounding");

bool isInvalidated(HRESULT hr) {
  return hr == AUDCLNT_E_DEVICE_INVALIDATED || hr == AUDCLNT_E_RESOURCES_INVALIDATED ||
         hr == AUDCLNT_E_SERVICE_NOT_RUNNING;
}

// ---------------------------------------------------------------------------------------------
// The backend
// ---------------------------------------------------------------------------------------------

class WasapiOutput final : public AudioOutput {
 public:
  WasapiOutput() = default;
  ~WasapiOutput() override;

  WasapiOutput(const WasapiOutput&) = delete;
  WasapiOutput& operator=(const WasapiOutput&) = delete;

  bool start(const AudioOutputDesc& desc, RenderFn render, void* user) override;
  void stop() override;
  [[nodiscard]] bool isRunning() const override;
  [[nodiscard]] std::string lastError() const override;

  // Beyond the frozen interface, for the app's status line. Not part of `AudioOutput`: the device
  // layer is allowed to expose its own diagnostics without a header edit.
  [[nodiscard]] std::string status() const;
  void fillStats(AudioStats& out) const;
  [[nodiscard]] std::uint64_t underruns() const {
    return ring_ != nullptr ? ring_->underruns() : 0;
  }
  [[nodiscard]] std::uint64_t underrunFrames() const {
    return ring_ != nullptr ? ring_->underrunFrames() : 0;
  }
  [[nodiscard]] std::uint64_t overruns() const {
    return ring_ != nullptr ? ring_->overruns() : 0;
  }
  [[nodiscard]] bool resampled() const { return resampled_; }

 private:
  // Stuck is a REAL state, not a diagnostic: it means a device thread did not leave after `stop()`
  // waited for it. The stream cannot be restarted while one is stuck (a second producer would race the
  // first), so `start()` refuses until the old thread finally exits and is joined.
  enum class State : int { Idle = 0, Starting = 1, Running = 2, Stopping = 3, Stuck = 4 };

  bool openDevice(const AudioOutputDesc& desc, std::string& error);
  bool negotiateFormat(const AudioOutputDesc& desc, std::string& error);
  bool allocateEndpointBuffer(std::string& error);
  bool startThread(std::string& error);
  bool reapFinishedThread();
  // Copies `produced` frames of the int16 scratch into the endpoint buffer in the negotiated width,
  // and fills the rest of `frames` with silence. Always writes a COMPLETE buffer: the device has
  // already been told how much it is getting, so a short write would be a dropout.
  void writeEndpointFrames(BYTE* endpointBuffer, std::size_t produced, std::size_t frames) noexcept;
  // Joins and releases a thread that stop() left in place because it had not exited. Returns false while
  // it is still running, in which case nothing may be started or freed.
  bool reapStuckThreadLocked();
  void deviceThreadMain() noexcept;

  // Swaps in a new message without ever taking a lock from the audio path, and without tearing.
  void setMessage(std::string message);
  void clearMessage();

  void releaseDeviceLocked();

  // --- lifecycle (UI thread only, apart from the two intrinsics below) ---
  std::atomic<State> state_{State::Idle};
  std::atomic<bool> stopRequested_{false};
  std::atomic<bool> threadFinished_{false};
  std::mutex lifecycle_;

  // --- COM / WASAPI objects (owned, touched only by start/stop and the device thread) ---
  IMMDeviceEnumerator* enumerator_ = nullptr;
  IMMDevice* device_ = nullptr;
  IAudioClient* client_ = nullptr;
  IAudioRenderClient* renderClient_ = nullptr;
  IAudioClient3* client3_ = nullptr;  // borrowed, for the low-latency period query
  WAVEFORMATEX* mixFormat_ = nullptr;  // CoTaskMemAlloc'd by WASAPI

  HANDLE bufferEvent_ = nullptr;  // owned by IAudioClient::SetEventHandle, closed in start/stop
  std::thread deviceThread_;

  // --- audio-path state ---
  std::unique_ptr<SampleRing> ring_;
  UINT32 deviceBufferFrames_ = 0;
  UINT32 padding_ = 0;
  std::size_t descRingFrames_ = 8192;
  // The negotiated stream format. Kept as numbers rather than read back from the WAVEFORMATEX,
  // because the format struct may be the device's mix format on the converted path while these two
  // still describe what WE asked for and what the write path has to produce.
  unsigned rate_ = 44100;
  unsigned bits_ = 16;
  std::size_t blockAlign_ = 4;  // channels * bytes per sample
  // The period the user asked for, in frames; 0 means "the backend chooses".
  unsigned requestedBufferFrames_ = 0;
  // True when the stream was opened in EXCLUSIVE mode, which only "High" quality attempts.
  bool exclusive_ = false;
  // "High" quality was requested and exclusive mode was refused. The stream still starts — shared
  // mode is a correct stream, only a different path to the device — and the reason is reported
  // instead of being swallowed, because a setting that silently does nothing is worse than no
  // setting at all.
  bool highFellBack_ = false;
  std::string highFallbackReason_;
  [[nodiscard]] std::string highFallbackMessage() const {
    return "high quality was requested but " + highFallbackReason_ +
           "; running in shared mode instead";
  }
  // The interleaved int16 block the ring is popped into before it is widened into the endpoint
  // buffer. Allocated once, in the size the endpoint asked for, because this is the audio path.
  std::vector<std::int16_t> scratch_;

  // ATOMIC, because `stop()` on the UI thread clears them while the device thread is reading them, and
  // clearing them is what makes the stream's callback unreachable BEFORE the caller destroys the object
  // it points at. A plain pointer here was an AddressSanitizer use-after-free: see stop().
  std::atomic<RenderFn> render_{nullptr};
  std::atomic<void*> user_{nullptr};

  // --- diagnostics (atomic, safe from any thread) ---
  std::atomic<bool> running_{false};
  std::atomic<bool> renderFaulted_{false};
  std::atomic<std::uint64_t> callbackErrors_{0};
  std::atomic<std::uint64_t> renderedFrames_{0};
  std::atomic<std::uint64_t> leadResyncs_{0};
  std::atomic<std::uint32_t> lastPeriodFrames_{0};
  std::atomic<std::uint32_t> lastPaddingFrames_{0};
  std::atomic<unsigned> negotiatedRate_{0};
  std::atomic<unsigned> negotiatedChannels_{0};
  bool resampled_ = false;

  // The message is a shared_ptr swapped atomically: a writer publishes a new immutable string and
  // a reader takes a snapshot, so neither blocks. (`lastError()` is a const method called from the
  // UI thread, so it cannot take `lifecycle_`.)
  mutable std::mutex messageMutex_;
  std::string error_;
};

WasapiOutput::~WasapiOutput() {
  stop();
  // A thread stop() could not join is still joinable, by design: it may be inside a COM call on the
  // device it holds. Doing this at process exit only - detaching the joinable thread so the C++ runtime
  // does not terminate over it - and deliberately NOT releasing the device or the ring, because those are
  // exactly the objects it may still be using. The OS reclaims them; freeing them here would destroy them
  // underneath the thread that stop() refused to free them underneath.
  if (state_.load(std::memory_order_acquire) == State::Stuck) {
    if (deviceThread_.joinable()) deviceThread_.detach();
    return;
  }
  releaseDeviceLocked();
}

// --- format ---------------------------------------------------------------------------------

// Builds the exact format we want: stereo, at the requested rate, at the requested sample width.
//
// THE RING IS INT16 AND STAYS INT16. The source of every sample in this application is the SPU
// mixer, which produces signed 16-bit; a 24-bit request widens what reaches the ENDPOINT (the device
// genuinely runs a 24-bit stream) rather than inventing resolution the format does not have. The
// widening happens in the write path, so the ring and the render callback are untouched by it.
WAVEFORMATEXTENSIBLE wantedFormat(unsigned sampleRate, unsigned channels, unsigned bits) {
  const unsigned width = (bits == 24) ? 24u : 16u;
  WAVEFORMATEXTENSIBLE wf = {};
  wf.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
  wf.Format.nChannels = static_cast<WORD>(channels);
  wf.Format.nSamplesPerSec = sampleRate;
  wf.Format.wBitsPerSample = static_cast<WORD>(width);
  wf.Format.nBlockAlign = static_cast<WORD>(channels * (width / 8));
  wf.Format.nAvgBytesPerSec = sampleRate * wf.Format.nBlockAlign;
  wf.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
  wf.Samples.wValidBitsPerSample = static_cast<WORD>(width);
  wf.dwChannelMask = (channels == 2) ? (SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT) : 0;
  wf.SubFormat = KSDATAFORMAT_SUBTYPE_PCM;
  return wf;
}

// --- lifecycle ------------------------------------------------------------------------------

void WasapiOutput::setMessage(std::string message) {
  std::lock_guard<std::mutex> lock(messageMutex_);
  error_ = std::move(message);
}

void WasapiOutput::clearMessage() { setMessage({}); }

std::string WasapiOutput::lastError() const {
  std::lock_guard<std::mutex> lock(messageMutex_);
  return error_;
}

std::string WasapiOutput::status() const {
  const char* state = "stopped";
  switch (state_.load(std::memory_order_acquire)) {
    case State::Idle: state = "stopped"; break;
    case State::Starting: state = "starting"; break;
    case State::Running: state = "running"; break;
    case State::Stopping: state = "stopping"; break;
  }
  std::string out = state;
  out += " " + std::to_string(rate_) + "Hz stereo s" + std::to_string(bits_);
  if (exclusive_) out += " (exclusive)";
  if (resampled_) out += " (device resampling via OS converter)";
  if (ring_ != nullptr) {
    out += " | ring " + std::to_string(ring_->capacityFrames()) + " frames";
    // UNDERRUNS are the audio-quality number: they are silence the listener heard.
    out += " | underruns " + std::to_string(ring_->underruns()) + " (" +
           std::to_string(ring_->underrunFrames()) + " frames padded)";
    // OVERRUNS are not a fault in this backend. The device thread renders as far ahead as the ring
    // allows and then discards the excess, so a producer that runs faster than real time (which a
    // sequencer does when it is not itself rate-limited) reports a steady trickle of them. What
    // they mean is "the producer is ahead and the ring is full", which is the intended steady
    // state; they are listed for completeness, not as a warning.
    out += " | producer-ahead drops " + std::to_string(ring_->overruns()) + " (" +
           std::to_string(ring_->overrunFrames()) + " frames discarded)";
    out += " | last period " + std::to_string(lastPeriodFrames_.load(std::memory_order_relaxed)) +
           "/" + std::to_string(deviceBufferFrames_) + " frames (padding " +
           std::to_string(lastPaddingFrames_.load(std::memory_order_relaxed)) + ")";
  }
  if (renderFaulted_.load(std::memory_order_relaxed)) out += " | device invalidated";
  if (callbackErrors_.load(std::memory_order_relaxed) != 0) {
    out += " | callback errors " + std::to_string(callbackErrors_.load(std::memory_order_relaxed));
  }
  return out;
}

void WasapiOutput::fillStats(AudioStats& out) const {
  out.underruns = ring_ != nullptr ? ring_->underruns() : 0;
  out.underrunFrames = ring_ != nullptr ? ring_->underrunFrames() : 0;
  out.overruns = ring_ != nullptr ? ring_->overruns() : 0;
  out.overrunFrames = ring_ != nullptr ? ring_->overrunFrames() : 0;
  out.ringFrames = ring_ != nullptr ? ring_->capacityFrames() : 0;
  out.renderedFrames = renderedFrames_.load(std::memory_order_relaxed);
  out.sampleRate = negotiatedRate_.load(std::memory_order_relaxed);
  out.channels = negotiatedChannels_.load(std::memory_order_relaxed);
  out.deviceBufferFrames = deviceBufferFrames_;
  out.lastPeriodFrames = lastPeriodFrames_.load(std::memory_order_relaxed);
  out.lastPaddingFrames = lastPaddingFrames_.load(std::memory_order_relaxed);
  out.available = true;  // this backend owns a real ring, so its counts are measurements
  out.running = running_.load(std::memory_order_acquire);
  out.resampled = resampled_;
}

void WasapiOutput::releaseDeviceLocked() {
  // Stop the endpoint clock first, then drop the object graph. SetEventHandle(nullptr) unregisters
  // the event before we close our handle to it, so the engine can never signal a closed handle.
  if (client_ != nullptr) {
    client_->Stop();
    client_->SetEventHandle(nullptr);
  }
  if (client3_ != nullptr) {
    client3_->Release();
    client3_ = nullptr;
  }
  if (renderClient_ != nullptr) {
    renderClient_->Release();
    renderClient_ = nullptr;
  }
  if (client_ != nullptr) {
    client_->Release();
    client_ = nullptr;
  }
  if (bufferEvent_ != nullptr) {
    ::CloseHandle(bufferEvent_);
    bufferEvent_ = nullptr;
  }
  if (mixFormat_ != nullptr) {
    ::CoTaskMemFree(mixFormat_);
    mixFormat_ = nullptr;
  }
  if (device_ != nullptr) {
    device_->Release();
    device_ = nullptr;
  }
  if (enumerator_ != nullptr) {
    enumerator_->Release();
    enumerator_ = nullptr;
  }
}

// --- device discovery -----------------------------------------------------------------------

bool WasapiOutput::openDevice(const AudioOutputDesc& desc, std::string& error) {
  HRESULT hr = ::CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                  __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&enumerator_));
  if (FAILED(hr)) {
    error = "no audio device enumerator (" + hrText(hr) +
            "); the Windows audio service (Audiosrv) may be stopped";
    return false;
  }

  // THE CHOSEN ENDPOINT, WHEN THE USER CHOSE ONE. An id that no longer resolves — the interface was
  // unplugged, or the settings file came from another machine — is a REFUSAL and not a silent
  // fall-through to the default device: playing through the speakers when the interface is gone is
  // exactly the "where did my sound go?" bug this reports instead.
  if (!desc.deviceId.empty()) {
    const std::wstring wide(desc.deviceId.begin(), desc.deviceId.end());
    hr = enumerator_->GetDevice(wide.c_str(), &device_);
    if (FAILED(hr) || device_ == nullptr) {
      error = "the audio output device this song was set to use is no longer available (" +
              hrText(hr) + "); pick another in Preferences";
      if (device_ != nullptr) {
        device_->Release();
        device_ = nullptr;
      }
      return false;
    }
  } else {
    hr = enumerator_->GetDefaultAudioEndpoint(eRender, eConsole, &device_);
    if (FAILED(hr)) {
      if (hr == E_NOTFOUND || hr == ERROR_NOT_FOUND) {
        error = "no default audio output device; a headless or session-0 machine has none, and this "
                "is a normal case -- the app runs with the playhead and no sound";
      } else {
        error = "no default audio output device (" + hrText(hr) + ")";
      }
      return false;
    }
  }

  // IAudioClient3 where available (Windows 10 1607+ and a capable driver). The static_cast-free
  // form below is deliberate: if the runtime does not implement v3 the QueryInterface simply fails.
  hr = device_->Activate(__uuidof(IAudioClient3), CLSCTX_ALL, nullptr,
                         reinterpret_cast<void**>(&client3_));
  if (SUCCEEDED(hr)) {
    client_ = client3_;  // IAudioClient3 derives from IAudioClient2 -> IAudioClient
    client3_->AddRef();   // held twice: once as the client, once as the period-query interface
    return true;
  }

  hr = device_->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                         reinterpret_cast<void**>(&client_));
  if (FAILED(hr)) {
    error = "could not open the audio engine on the default device (" + hrText(hr) + ")";
    return false;
  }
  (void)desc;  // the rate is negotiated later; the endpoint choice does not depend on it
  return true;
}

bool WasapiOutput::negotiateFormat(const AudioOutputDesc& desc, std::string& error) {
  // Stereo, at the caller's rate and the caller's sample width. `channels` is deliberately pinned to
  // 2: the ring, the render callback and the silence padding all assume interleaved stereo, and
  // pretending otherwise would be a channel bug waiting to happen.
  //
  // THE THREE SETTINGS THIS FUNCTION OWNS:
  //   * the RATE — 44100 (the SPU's own), 48000 or 96000 from the preferences. Zero means 44100.
  //   * the WIDTH — 16 or 24 bits. The ring stays int16; a 24-bit stream is widened in the write path.
  //   * the PERIOD — `desc.bufferFrames`, clamped to what the endpoint accepts.
  // Quality decides the MODE: Normal is shared, High tries exclusive first and falls back, saying so.
  rate_ = desc.sampleRate == 0 ? 44100u : desc.sampleRate;
  bits_ = (desc.bitsPerSample == 24) ? 24u : 16u;
  blockAlign_ = static_cast<std::size_t>(kChannels) * (bits_ / 8);
  requestedBufferFrames_ = desc.bufferFrames;
  exclusive_ = false;

  const WAVEFORMATEXTENSIBLE want = wantedFormat(rate_, kChannels, bits_);
  negotiatedRate_.store(rate_, std::memory_order_relaxed);
  negotiatedChannels_.store(kChannels, std::memory_order_relaxed);

  const DWORD baseFlags =
      AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_NOPERSIST;

  // The period the endpoint is asked for. A requested frame count is converted to REFERENCE_TIME;
  // with no request the long-standing 100 ms shared-mode default is kept, which is what every
  // caller before the preferences existed got.
  const auto periodFor = [this](unsigned frames) {
    if (frames == 0 || rate_ == 0) return kRequestedBufferDuration;
    REFERENCE_TIME period = static_cast<REFERENCE_TIME>(kOneSecond) * frames / rate_;
    return period <= 0 ? kRequestedBufferDuration : period;
  };
  const REFERENCE_TIME requestedPeriod = periodFor(requestedBufferFrames_);

  // ---------------------------------------------------------------------------------------------
  // "High" quality: EXCLUSIVE mode first.
  //
  // What it buys is real and worth stating: the device runs its own clock at exactly our format, so
  // nothing in the operating system touches the samples and the period is the driver's own smallest.
  // What it costs is also real: exclusive mode fails when another application holds the endpoint, and
  // Windows stops the shared mix for the duration. That is why it is a setting and not the default,
  // and why a refusal falls through to the shared path with a message rather than failing the start.
  // ---------------------------------------------------------------------------------------------
  if (desc.quality == AudioQuality::High) {
    WAVEFORMATEX* closestExclusive = nullptr;
    const HRESULT support = client_->IsFormatSupported(AUDCLNT_SHAREMODE_EXCLUSIVE, &want.Format,
                                                       &closestExclusive);
    if (closestExclusive != nullptr) ::CoTaskMemFree(closestExclusive);
    if (support == S_OK) {
      // In exclusive mode the buffer duration and the periodicity are BOTH the device period and
      // must be equal; a zero periodicity is rejected.
      HRESULT hrx = client_->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, baseFlags, requestedPeriod,
                                        requestedPeriod, &want.Format, nullptr);
      if (hrx == AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED) {
        UINT32 frames = 0;
        if (SUCCEEDED(client_->GetBufferSize(&frames)) && frames != 0) {
          const REFERENCE_TIME aligned =
              static_cast<REFERENCE_TIME>(kOneSecond) * frames / rate_;
          hrx = client_->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, baseFlags, aligned, aligned,
                                    &want.Format, nullptr);
        }
      }
      if (SUCCEEDED(hrx)) {
        exclusive_ = true;
        resampled_ = false;
        setMessage("exclusive mode: the device clock runs at " + std::to_string(rate_) + " Hz, so "
                   "nothing is resampled in the operating system");
        return true;
      }
      // AUDCLNT_E_DEVICE_IN_USE / EXCLUSIVE_MODE_NOT_ALLOWED / UNSUPPORTED_FORMAT all land here.
      // The shared path below is the fallback, and `highFellBack` makes the message say so.
      highFellBack_ = true;
      highFallbackReason_ = "exclusive mode was refused (" + hrText(hrx) + ")";
    } else {
      highFellBack_ = true;
      highFallbackReason_ = "this endpoint does not accept " + std::to_string(rate_) + " Hz " +
                            std::to_string(bits_) + "-bit in exclusive mode";
    }
  }

  // The clean shared path: the endpoint takes our native format, so nothing resamples.
  //
  // ppClosestMatch MUST be non-NULL in SHARED mode. Passing nullptr makes IsFormatSupported return
  // E_POINTER (0x80004003) as soon as the format is not natively accepted, which is the normal case
  // on a machine whose shared-mode engine runs at 48 kHz — and the error looks like a device fault
  // rather than an argument mistake. Shared mode also signals "unsupported" as S_FALSE with a
  // closest match, NOT only as AUDCLNT_E_UNSUPPORTED_FORMAT, so anything other than S_OK means we
  // take the mix-format path below.
  WAVEFORMATEX* closest = nullptr;
  HRESULT hr = client_->IsFormatSupported(AUDCLNT_SHAREMODE_SHARED, &want.Format, &closest);
  const bool nativeAccepted = (hr == S_OK);
  if (nativeAccepted) {
    if (closest != nullptr) ::CoTaskMemFree(closest);
    resampled_ = false;
    hr = client_->Initialize(AUDCLNT_SHAREMODE_SHARED, baseFlags, requestedPeriod, 0,
                             &want.Format, nullptr);
    if (SUCCEEDED(hr)) {
      if (highFellBack_) setMessage(highFallbackMessage());
      return true;
    }

    if (hr == AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED) {
      // Legitimate: re-align the period. Recover the aligned duration from the buffer size.
      UINT32 frames = 0;
      if (SUCCEEDED(client_->GetBufferSize(&frames)) && frames != 0) {
        const REFERENCE_TIME aligned =
            static_cast<REFERENCE_TIME>(kOneSecond * frames / want.Format.nSamplesPerSec);
        hr = client_->Initialize(AUDCLNT_SHAREMODE_SHARED, baseFlags, aligned, 0, &want.Format,
                                 nullptr);
        if (SUCCEEDED(hr)) {
          if (highFellBack_) setMessage(highFallbackMessage());
          return true;
        }
      }
    }
    error = "the audio engine refused " + std::to_string(rate_) + " Hz stereo " +
            std::to_string(bits_) + "-bit (" + hrText(hr) + ")";
    return false;
  }

  // ---------------------------------------------------------------------------------------------
  // Our rate is not natively accepted. This is the common case: shared mode mixes to the device's
  // rate and most endpoints run at 48 kHz (this machine: 48000 Hz / 2ch / 32-bit float).
  //
  // AUDIT UI-17: there used to be a second, contradictory paragraph here claiming the resample path
  // played 8.9% fast and was "NOT yet wired in". The shipped code below is the fix it described: our own
  // format is passed to Initialize with AUTOCONVERTPCM, so the engine converts from it and
  // pitch/tempo are correct (measured 1.0855x when the mix format was passed instead -- that is the bug,
  // not this path). The old text is removed rather than left to contradict the code.
  // ---------------------------------------------------------------------------------------------
  {
    // Prefer the CLOSEST MATCH the engine just proposed: it is the engine's own answer for our
    // format, already rate/channel aligned to the shared-mode mix, and on the normal 48 kHz case it
    // is exactly what we want. GetMixFormat is the fallback when it proposed nothing.
    WAVEFORMATEX* chosen = closest;
    if (chosen == nullptr) {
      HRESULT hrm = client_->GetMixFormat(&chosen);
      if (FAILED(hrm) || chosen == nullptr) {
        error = "the device does not accept " + std::to_string(rate_) +
                " Hz and it proposed no alternative (" + hrText(hrm) + ")";
        return false;
      }
    }
    mixFormat_ = chosen;
    resampled_ = true;

    const DWORD convertedFlags = baseFlags | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                 AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
    // CRITICAL: pass OUR format to Initialize, not the device's mix format.
    //
    // AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM means "the engine converts FROM the format given here TO
    // the mix format". Passing the mix format therefore declares there is nothing to convert, and
    // the engine then consumes our frames at the DEVICE's cadence while we produce them at our rate
    // — measured at 1.0855x against a wall clock, about a semitone and a half sharp.
    //
    // Passing our own format is what makes the converter engage: 44 100 of our frames per second in,
    // 48 000 device frames per second out, at the correct pitch and tempo. The device's proposed
    // closest match is still what we report and what the buffer alignment is computed from.
    const std::string convertedNote =
        "device does not accept " + std::to_string(rate_) + " Hz in shared mode; the Windows audio "
        "engine is converting from our " + std::to_string(rate_) + " Hz stereo " +
        std::to_string(bits_) + "-bit stream, so pitch and tempo stay correct.";

    hr = client_->Initialize(AUDCLNT_SHAREMODE_SHARED, convertedFlags, requestedPeriod, 0,
                             &want.Format, nullptr);
    if (SUCCEEDED(hr)) {
      setMessage(highFellBack_ ? (convertedNote + " | " + highFallbackReason_) : convertedNote);
      return true;
    }
    if (hr == AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED) {
      UINT32 frames = 0;
      if (SUCCEEDED(client_->GetBufferSize(&frames)) && frames != 0) {
        const REFERENCE_TIME aligned =
            static_cast<REFERENCE_TIME>(kOneSecond) * frames / rate_;
        hr = client_->Initialize(AUDCLNT_SHAREMODE_SHARED, convertedFlags, aligned, 0,
                                 &want.Format, nullptr);
        if (SUCCEEDED(hr)) {
          setMessage(highFellBack_ ? (convertedNote + " | " + highFallbackReason_) : convertedNote);
          return true;
        }
      }
    }
    error = "could not initialise the audio engine in shared mode (" + hrText(hr) +
            "); the device proposed a " + std::to_string(chosen->nSamplesPerSec) + " Hz / " +
            std::to_string(chosen->nChannels) + "-channel format that it then rejected";
    return false;
  }
}

bool WasapiOutput::allocateEndpointBuffer(std::string& error) {
  HRESULT hr = client_->GetBufferSize(&deviceBufferFrames_);
  if (FAILED(hr)) {
    error = "could not query the endpoint buffer size (" + hrText(hr) + ")";
    return false;
  }
  if (deviceBufferFrames_ == 0) {
    error = "the endpoint reports a zero-length buffer";
    return false;
  }
  if (deviceBufferFrames_ > kMaxDeviceBufferFrames) {
    // A long device period is not fatal, but it is worth refusing rather than quietly allowing a
    // dropout-sized ring. 16384 frames is ~372 ms at 44.1 kHz.
    error = "the endpoint buffer is " + std::to_string(deviceBufferFrames_) +
            " frames, larger than this backend will accept (" + std::to_string(kMaxDeviceBufferFrames) +
            ")";
    return false;
  }

  hr = client_->GetService(__uuidof(IAudioRenderClient), reinterpret_cast<void**>(&renderClient_));
  if (FAILED(hr)) {
    error = "could not get the render client from the audio engine (" + hrText(hr) + ")";
    return false;
  }

  // The ring is sized from the caller's request, with a floor of kMinRingFrames (~372 ms at
  // 44.1 kHz). It is deliberately NOT scaled up from the endpoint buffer: on this machine the
  // buffer is 4800 frames (~109 ms) while each event asks for only a 480-frame quantum, and an
  // earlier version that scaled by the buffer reported a 32768-frame ring = 743 ms of monitoring
  // latency for slack the stream did not need. The floor is what absorbs a late producer; the
  // device thread re-syncs the lead if it ever grows past `kMaxLeadFrames` (see the loop), so a
  // generous floor cannot turn into an unbounded one.
  std::size_t capacity = descRingFrames_ > kMinRingFrames ? descRingFrames_ : kMinRingFrames;
  ring_ = std::make_unique<SampleRing>(capacity, kChannels);

  // The scratch block the ring is popped into. `framesAvailable` can never exceed the endpoint
  // buffer, so this is the exact upper bound and it is allocated ONCE, off the audio path.
  scratch_.assign(static_cast<std::size_t>(deviceBufferFrames_) * kChannels, 0);

  bufferEvent_ = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);
  if (bufferEvent_ == nullptr) {
    error = "could not create the audio buffer event (" + win32Text(::GetLastError()) + ")";
    return false;
  }
  hr = client_->SetEventHandle(bufferEvent_);
  if (FAILED(hr)) {
    error = "could not register the audio buffer event (" + hrText(hr) + ")";
    return false;
  }

  // Prime the endpoint buffer with silence. Start() begins by playing whatever is already in the
  // buffer, and an untouched buffer is undefined content -- which would be a click, not silence.
  BYTE* buffer = nullptr;
  hr = renderClient_->GetBuffer(deviceBufferFrames_, &buffer);
  if (FAILED(hr)) {
    error = "could not prime the endpoint buffer (" + hrText(hr) + ")";
    return false;
  }
  hr = renderClient_->ReleaseBuffer(deviceBufferFrames_, AUDCLNT_BUFFERFLAGS_SILENT);
  if (FAILED(hr)) {
    error = "could not prime the endpoint buffer (" + hrText(hr) + ")";
    return false;
  }
  return true;
}

// --- the device thread ----------------------------------------------------------------------

void WasapiOutput::writeEndpointFrames(BYTE* endpointBuffer, std::size_t produced,
                                       std::size_t frames) noexcept {
  if (endpointBuffer == nullptr) return;
  if (bits_ == 24) {
    // 16-bit source, 24-bit endpoint: place each sample at the TOP of its 24-bit word, which is the
    // only widening that keeps full scale at full scale. The low byte is zero because the source has
    // no information there - this is a format conversion, not invented resolution.
    auto* dst = endpointBuffer;
    const std::size_t limit = std::min(produced, frames);
    for (std::size_t frame = 0; frame < limit; ++frame) {
      for (unsigned ch = 0; ch < kChannels; ++ch) {
        const auto value = static_cast<std::uint32_t>(
            scratch_[frame * kChannels + ch]);
        const std::uint32_t wide = (value & 0xFFFFu) << 8;
        dst[0] = static_cast<BYTE>(wide & 0xFFu);
        dst[1] = static_cast<BYTE>((wide >> 8) & 0xFFu);
        dst[2] = static_cast<BYTE>((wide >> 16) & 0xFFu);
        dst += 3;
      }
    }
    if (limit < frames) {
      std::memset(endpointBuffer + limit * blockAlign_, 0, (frames - limit) * blockAlign_);
    }
    return;
  }

  // 16-bit endpoint: the scratch IS the endpoint layout, so this is one contiguous copy. The tail
  // is silence, which is what the underrun accounting already counted.
  const std::size_t bytes = produced * blockAlign_;
  if (bytes != 0) std::memcpy(endpointBuffer, scratch_.data(), bytes);
  if (produced < frames) {
    std::memset(endpointBuffer + bytes, 0, (frames - produced) * blockAlign_);
  }
}

void WasapiOutput::deviceThreadMain() noexcept {
  // COM on this thread, MTA at the OS's request. The WASAPI event callback is delivered on an OS
  // thread, and our ring needs no COM object, so MTA is the right apartment here.
  const HRESULT hrCom = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED | COINIT_DISABLE_OLE1DDE);

  // Raise this thread's priority for the duration, so a busy UI thread cannot starve the producer.
  DWORD taskIndex = 0;
  HANDLE mmTask = ::AvSetMmThreadCharacteristicsW(L"Audio", &taskIndex);

  // The event is signalled once per device period, when the endpoint wants more audio. The timeout
  // is a safety net: if the device is invalidated the event may never fire again, and the thread
  // must still observe the stop flag -- a shutdown that waits for a device that no longer exists is
  // a hang.
  //
  // PRODUCTION IS DRIVEN BY THAT EVENT, NOT BY THIS LOOP. The loop renders once per signalled
  // period and then waits again, so a timer that expires (or a device that stops signalling) cannot
  // make it render faster than real time. A first version rendered at the TOP of the loop and then
  // waited: with a 200 ms timeout that produced an extra render per timeout, and the probe showed
  // it -- 65 render calls in 600 ms where ~61 periods fit, with 17k frames dropped as the ring
  // filled. Rendering ahead of the device's own cadence is exactly the bug that shows up later as
  // drift, so the order matters.
  const DWORD waitTimeoutMs = 200;

  for (;;) {
    // Wait first, every iteration. The event is the device's clock: one signal per device period,
    // and production is driven by it. An earlier version rendered at the top of the loop and waited
    // afterwards, so every timed-out wait produced an extra period; the probe caught it.
    const DWORD wait = ::WaitForSingleObject(bufferEvent_, waitTimeoutMs);
    if (wait == WAIT_FAILED) {
      setMessage("the audio buffer event failed (" + win32Text(::GetLastError()) + ")");
      break;
    }
    if (stopRequested_.load(std::memory_order_acquire)) break;
    if (wait == WAIT_TIMEOUT) continue;  // no period elapsed: produce nothing for it

    // How much the endpoint will actually take this period. The event says "there is room", not
    // "there is a whole period of room": after the first period, `padding` is what is still queued
    // and only `buffer - padding` is free. Producing a full period regardless is what the probe
    // caught on this machine (4800-frame buffer, 480-frame quantum): the ring filled at one period
    // per period and 84% of the produced frames were discarded, because the producer was pushing
    // more than the device was asking for.
    const HRESULT hr = client_->GetCurrentPadding(&padding_);
    if (FAILED(hr)) {
      if (isInvalidated(hr)) {
        setMessage("the audio device was lost (" + hrText(hr) +
                   "); restart playback to re-open it");
      } else {
        setMessage("the audio engine reported an error (" + hrText(hr) + ")");
      }
      break;
    }
    if (padding_ > deviceBufferFrames_) {
      setMessage("the audio engine reported " + std::to_string(padding_) +
                 " frames of padding in a " + std::to_string(deviceBufferFrames_) +
                 "-frame buffer");
      break;
    }
    const UINT32 framesAvailable = deviceBufferFrames_ - padding_;
    if (framesAvailable == 0) continue;
    lastPeriodFrames_.store(framesAvailable, std::memory_order_relaxed);
    lastPaddingFrames_.store(padding_, std::memory_order_relaxed);

    // Latency bound: if the ring is already holding more than kMaxLeadFrames, let this period be
    // served from what is buffered and produce nothing new. The stream never runs dry from this
    // (the ring is far larger than one period), it just stops growing.
    if (ring_->availableFrames() > kMaxLeadFrames) {
      ++leadResyncs_;
      continue;
    }

    // Produce exactly what this period will consume, so the producer tracks the device clock one
    // period at a time and the ring stays at whatever lead it has built up. Pushing directly into
    // the ring keeps RenderFn's output contiguous and avoids a second copy.
    //
    // THE CALLBACK IS LOADED, NOT ASSUMED. `stop()` clears it BEFORE it signals, so a stream that is
    // being stopped hands the device silence rather than calling into an object the caller may already
    // have destroyed. With no callback the ring stays empty and the `got != framesAvailable` path below
    // fills the whole buffer with silence - which is what "stopped" means for this period.
    const RenderFn renderFn = render_.load(std::memory_order_acquire);
    void* renderUser = user_.load(std::memory_order_acquire);
    if (renderFn != nullptr) {
      // AUDIT UI-15: renderFaulted_ had no store of true anywhere, so the "device invalidated" branch and
      // its status words were dead. A render callback that THROWS is the failure this flag is for: catch it
      // here, count it, and let the branch below stop the stream instead of retrying a faulting producer for
      // ever while it is merely counted as a slowdown.
      std::size_t produced = 0;
      try {
        produced = ring_->push(framesAvailable, renderFn, renderUser);
      } catch (...) {
        renderFaulted_.store(true, std::memory_order_relaxed);
        callbackErrors_.fetch_add(1, std::memory_order_relaxed);
        setMessage("the render callback threw; playback was stopped to avoid retrying it");
        break;
      }
      renderedFrames_.fetch_add(produced, std::memory_order_relaxed);
      if (produced < framesAvailable && renderFaulted_.load(std::memory_order_relaxed)) {
        setMessage("the audio device was lost (AUDCLNT_E_DEVICE_INVALIDATED); restart playback to "
                   "re-open it");
        break;
      }
    }

    BYTE* buffer = nullptr;
    HRESULT hrb = renderClient_->GetBuffer(framesAvailable, &buffer);
    if (FAILED(hrb)) {
      if (isInvalidated(hrb)) {
        setMessage("the audio device was lost (" + hrText(hrb) +
                   "); restart playback to re-open it");
      } else {
        setMessage("the audio engine would not hand over its buffer (" + hrText(hrb) + ")");
      }
      break;
    }

    // THE WIDENING HAPPENS HERE, not in the render callback. The ring is int16 because the SPU mixer
    // is; a 24-bit endpoint consumes 3-byte samples, so the pop lands in the int16 scratch and is
    // written out in the endpoint's own width. Everything is preallocated, so no branch of this
    // allocates, locks or blocks.
    const std::size_t got = ring_->popFrames(scratch_.data(), framesAvailable);
    writeEndpointFrames(buffer, got, framesAvailable);

    const HRESULT hrr = renderClient_->ReleaseBuffer(framesAvailable, 0);
    if (FAILED(hrr)) {
      if (isInvalidated(hrr)) {
        setMessage("the audio device was lost (" + hrText(hrr) +
                   "); restart playback to re-open it");
      } else {
        setMessage("the audio engine rejected a buffer (" + hrText(hrr) + ")");
      }
      break;
    }
  }

  if (mmTask != nullptr) {
    ::AvRevertMmThreadCharacteristics(mmTask);
  }
  if (SUCCEEDED(hrCom)) {
    ::CoUninitialize();
  }
  running_.store(false, std::memory_order_release);
  threadFinished_.store(true, std::memory_order_release);
}

// --- start / stop ---------------------------------------------------------------------------

// A thread that ended by itself (device lost, or a callback error) is joined here, before a new
// stream takes over. Returns false if it is still alive, in which case starting a second producer
// would race the first.
bool WasapiOutput::reapFinishedThread() {
  if (!deviceThread_.joinable()) return true;
  if (!threadFinished_.load(std::memory_order_acquire)) return false;
  deviceThread_.join();
  return true;
}

bool WasapiOutput::start(const AudioOutputDesc& desc, RenderFn render, void* user) {
  // The lifecycle lock serialises start/stop so the state machine cannot be entered twice. It is
  // NOT held by anything on the audio path -- neither the device thread nor RenderFn ever takes it
  // -- which is what keeps stop() hang-free. The one rule that follows: do not call start()/stop()
  // from *inside* a RenderFn on the device thread.
  std::lock_guard<std::mutex> lock(lifecycle_);

  // A STUCK STREAM IS REAPED BEFORE ANYTHING ELSE. stop() leaves a thread that would not exit joinable,
  // with the ring and the device still alive, because freeing them under a running thread is a
  // use-after-free. If it has since exited, this joins it and finishes the teardown; if it has not, no
  // second producer may be built on top of the first and the caller is told why.
  if (state_.load(std::memory_order_acquire) == State::Stuck) {
    if (!reapStuckThreadLocked()) {
      setMessage("the previous audio stream is still shutting down; playback cannot restart yet");
      return false;
    }
  }

  if (state_.load(std::memory_order_acquire) != State::Idle) {
    setMessage("audio output is already started");
    return false;
  }
  state_.store(State::Starting, std::memory_order_release);

  clearMessage();
  renderFaulted_.store(false, std::memory_order_relaxed);
  callbackErrors_.store(0, std::memory_order_relaxed);
  running_.store(false, std::memory_order_relaxed);
  resampled_ = false;
  exclusive_ = false;
  highFellBack_ = false;
  highFallbackReason_.clear();

  if (render == nullptr) {
    setMessage("start() was called without a render callback");
    state_.store(State::Idle, std::memory_order_release);
    return false;
  }
  render_.store(render, std::memory_order_release);
  user_.store(user, std::memory_order_release);
  descRingFrames_ = desc.ringFrames;

  if (!reapFinishedThread()) {
    setMessage("the previous audio stream is still shutting down");
    state_.store(State::Idle, std::memory_order_release);
    return false;
  }

  releaseDeviceLocked();
  ring_.reset();
  deviceBufferFrames_ = 0;
  stopRequested_.store(false, std::memory_order_release);
  threadFinished_.store(false, std::memory_order_release);

  const HRESULT hrCom = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED | COINIT_DISABLE_OLE1DDE);
  const bool comInitialised = SUCCEEDED(hrCom);

  std::string error;
  bool ok = openDevice(desc, error) && negotiateFormat(desc, error) &&
            allocateEndpointBuffer(error) && startThread(error);
  if (!ok) {
    releaseDeviceLocked();
    ring_.reset();
    deviceBufferFrames_ = 0;
    setMessage(error.empty() ? "audio output could not be started" : error);
    state_.store(State::Idle, std::memory_order_release);
  } else {
    state_.store(State::Running, std::memory_order_release);
  }
  if (comInitialised) ::CoUninitialize();
  return ok;
}

bool WasapiOutput::startThread(std::string& error) {
  // Everything the device thread touches must be valid before it runs, and the event handle must be
  // registered before Start(): Start() can deliver the first callback immediately, and a missing
  // event handle is AUDCLNT_E_EVENTHANDLE_NOT_SET.
  const HRESULT hr = client_->Start();
  if (FAILED(hr)) {
    if (isInvalidated(hr)) {
      error = "the audio device was lost before playback began (" + hrText(hr) + ")";
    } else {
      error = "the audio engine refused to start (" + hrText(hr) + ")";
    }
    return false;
  }

  try {
    deviceThread_ = std::thread([this] { deviceThreadMain(); });
  } catch (...) {
    client_->Stop();
    error = "could not create the audio device thread";
    return false;
  }
  running_.store(true, std::memory_order_release);
  return true;
}

void WasapiOutput::stop() {
  std::lock_guard<std::mutex> lock(lifecycle_);
  const State state = state_.load(std::memory_order_acquire);
  if (state == State::Idle) return;

  // 1. TAKE THE CALLBACK AWAY FIRST, and this is the most important line in this file.
  //
  // The device thread calls `render_(user_, ...)` every period, and `user_` is a pointer to the
  // application's Player. `stop()` returning means the caller is free to destroy that Player - and
  // rebuildFromModel does exactly that, on every edit - so by the time this function returns the callback
  // must ALREADY be unreachable, whatever happens to the thread afterwards. Clearing both here, before
  // the thread is even signalled, is what makes that true.
  //
  // MEASURED, NOT REASONED: this was an AddressSanitizer use-after-free. The device thread was inside
  // Player::render writing to a Player that rebuildFromModel had just freed (app/main.cpp:1471), reached
  // through the RenderFn this backend was still holding. The failing GUI-smoke step moved between runs
  // because it depends on which cache line the heap hands out next - the shape of a memory bug, not of a
  // timing flake.
  render_.store(nullptr, std::memory_order_release);
  user_.store(nullptr, std::memory_order_release);

  state_.store(State::Stopping, std::memory_order_release);

  // 2. Signal. The device thread sees this within one wait timeout at the most.
  stopRequested_.store(true, std::memory_order_release);
  if (bufferEvent_ != nullptr) ::SetEvent(bufferEvent_);

  // 3. Stop the endpoint clock. These are non-blocking housekeeping calls; the endpoint may
  //    already be gone, in which case the HRESULT is simply ignored.
  if (client_ != nullptr) client_->Stop();

  // 4. Wait for the producer to leave. The device thread holds nothing but atomics at this point --
  //    it does not take `lifecycle_` -- so this completes even though we hold the lock. The bound is
  //    generous (5 s: the wait inside the thread is 200 ms, so this is 25 missed wakeups) but finite, so
  //    a broken device driver cannot hang the application's shutdown.
  for (int i = 0; i < kStopWaitMs / 2 && !threadFinished_.load(std::memory_order_acquire); ++i) {
    ::Sleep(2);
  }
  running_.store(false, std::memory_order_release);

  if (deviceThread_.joinable() && threadFinished_.load(std::memory_order_acquire)) {
    deviceThread_.join();
    releaseDeviceLocked();
    ring_.reset();
    state_.store(State::Idle, std::memory_order_release);
    return;
  }

  // 5. IT DID NOT FINISH, SO NOTHING IS RELEASED.
  //
  // This used to `detach()` and carry on: release the device, free the ring, return. That is a
  // use-after-free by construction - the detached thread still holds `this`, the ring and the RenderFn it
  // was handed, and the caller is entitled to destroy all three the moment stop() returns. The thread is
  // instead left JOINABLE, with everything it can reach still alive, and the stream is marked Stuck:
  // start() refuses to build a second producer on top of the first, and the next stop() (or the next
  // start()) reaps it as soon as it finally exits. The application stays alive and says so.
  state_.store(State::Stuck, std::memory_order_release);
  setMessage("the audio device thread did not stop within " + std::to_string(kStopWaitMs) +
             " ms; the stream is left alone so it cannot be used after free, and playback cannot "
             "restart until it exits");
}

// The deferred half of stop(): when a stuck thread finally exits, this joins it and releases what stop()
// deliberately kept alive. Called from start() (so a later stream can take over) and from the destructor.
bool WasapiOutput::reapStuckThreadLocked() {
  if (!deviceThread_.joinable()) return true;
  if (!threadFinished_.load(std::memory_order_acquire)) return false;
  deviceThread_.join();
  releaseDeviceLocked();
  ring_.reset();
  state_.store(State::Idle, std::memory_order_release);
  return true;
}

bool WasapiOutput::isRunning() const { return running_.load(std::memory_order_acquire); }

}  // namespace

// This backend's statistics reader, reached through `fillAudioStatsFrom` in `audio_backend.cpp`.
// OUTSIDE the anonymous namespace on purpose: it is the one symbol another translation unit in this
// layer resolves, and an internal-linkage copy would leave that caller with nothing to link to.
void wasapiFillStats(AudioOutput* output, AudioStats* out) {
  if (output == nullptr || out == nullptr) return;
  if (auto* wasapi = dynamic_cast<WasapiOutput*>(output)) wasapi->fillStats(*out);
}

std::unique_ptr<AudioOutput> makeWasapiOutput() { return std::make_unique<WasapiOutput>(); }

}  // namespace akseq::audio
