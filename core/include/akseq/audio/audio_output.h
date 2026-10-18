// Akao Sequencer — audio output interface (portable).
//
// The core is portable, so this is only the contract. Platform implementations live outside
// `core/` (see `app/audio/` for the Windows WASAPI one) and are reached through
// `createAudioOutput()`.
//
// THREADING RULES (dossier docs/03 section 3.5) — these are not suggestions, and a backend that
// breaks them produces the intermittent, hard-to-reproduce crackle that makes an audio engine
// untrustworthy:
//
//   * `RenderFn` is called on the DEVICE thread. It must not allocate, must not lock, must not
//     touch a container that can reallocate, and must not call anything that can block. Read from
//     preallocated state; if there is nothing ready, write silence and return.
//   * `RenderFn` must always write exactly `frames * channels` samples, even when idle. A short
//     write is a dropout, because the device has already been told how much it is getting.
//   * `start`/`stop` are called from the UI thread and may allocate.
//
// The ring buffer exists so the producer can run ahead of the device without either side waiting
// on the other.

#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace akseq::audio {

// Fills `interleaved` with exactly `frames * channels` signed 16-bit samples.
//
// Called on the device thread. Must not allocate or lock (see the rules above).
using RenderFn = void (*)(void* user, std::int16_t* interleaved, std::size_t frames);

// THE TWO QUALITY MODES THE PREFERENCES OFFER, and what each one actually changes in the backend.
//
//   * Normal — the shipped behaviour before this setting existed: SHARED mode, the endpoint's own
//     clock, the OS converter when the device will not take our rate (and the status says so), and
//     the engine's default period. It is safe in every session, including one where another
//     application is playing.
//   * High — the best the device will give: EXCLUSIVE mode first (the device's own clock, our exact
//     format, no operating-system resampling anywhere), and the smallest period the driver accepts,
//     with the larger ring that a short period needs. It falls back to the Normal path, and reports
//     that it did, when another application holds the device or the endpoint refuses exclusive mode.
//
// The mode is a REQUEST. `AudioOutput::lastError()` and the backend's own status line say what was
// actually negotiated, because on Windows exclusive mode is a request the OS may refuse.
enum class AudioQuality : int {
  Normal = 0,
  High = 1,
};

// WHICH STREAMING BACKEND. It lives HERE rather than in `audio_devices.h` because the dispatcher has
// to choose a backend before any device list exists, and because the desc is the one struct both
// halves share. `audio_devices.h` re-exports it, so a UI that only enumerates devices does not have
// to include the streaming header to name the thing it enumerated.
enum class DriverKind : int {
  Wasapi = 0,
  Asio = 1,
};

struct AudioOutputDesc {
  DriverKind driver = DriverKind::Wasapi;
  unsigned sampleRate = 44100;  // the SPU's native rate; do not resample unless forced
  unsigned channels = 2;
  // 16 or 24. THE SOURCE IS 16-BIT: the SPU mixer produces signed 16-bit samples and the ring holds
  // them as such, so a 24-bit request widens what reaches the device rather than inventing resolution
  // the format does not have. It is offered because the endpoint format is a real property of the
  // device stream (a 24-bit endpoint genuinely runs in 24-bit words), and asking for it is how a user
  // matches the app to the rest of their chain. Anything other than 16 or 24 is clamped to 16.
  unsigned bitsPerSample = 16;
  // The device period the user asked for, in frames. 0 means "let the backend choose the default".
  // The backend clamps this to what the endpoint actually accepts and reports the result.
  unsigned bufferFrames = 0;
  AudioQuality quality = AudioQuality::Normal;
  std::size_t ringFrames = 8192;  // producer slack; larger tolerates a slower producer
  // WHICH ENDPOINT. Empty means the system default output, which is what every caller before the
  // preferences pane existed relied on. Otherwise it is an id from `enumerateOutputDevices()`.
  std::string deviceId;
  // A PLATFORM HANDLE THE DEVICE MAY WANT, as an opaque pointer. On Windows ASIO uses it to parent
  // the driver's own dialogs; WASAPI ignores it entirely. It is `void*` rather than `HWND` because
  // this header is portable, and null is legal — a backend that needs one falls back to a documented
  // default rather than refusing to start.
  void* windowHandle = nullptr;
};

class AudioOutput {
 public:
  virtual ~AudioOutput() = default;

  // Begin playback. Returns false if no device is available, so the caller can degrade to a
  // silent/visual mode rather than failing to start. `user` is passed back to `render` unchanged.
  virtual bool start(const AudioOutputDesc& desc, RenderFn render, void* user) = 0;

  virtual void stop() = 0;
  [[nodiscard]] virtual bool isRunning() const = 0;

  // Why start() failed, for a status line. Empty when it did not.
  [[nodiscard]] virtual std::string lastError() const = 0;
};

// The platform backend: WASAPI on Windows, a silent stub elsewhere. Never returns null — a
// machine with no audio device still gets an object whose start() returns false.
[[nodiscard]] std::unique_ptr<AudioOutput> createAudioOutput();

}  // namespace akseq::audio
