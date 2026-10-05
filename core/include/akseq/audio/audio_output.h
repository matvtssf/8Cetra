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

struct AudioOutputDesc {
  unsigned sampleRate = 44100;  // the SPU's native rate; do not resample unless forced
  unsigned channels = 2;
  std::size_t ringFrames = 8192;  // producer slack; larger tolerates a slower producer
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
