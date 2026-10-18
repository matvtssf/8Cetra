// Akao Sequencer — the device-layer dispatcher.
//
// ONE `AudioOutput` FOR THE APPLICATION, WHICHEVER DRIVER IT IS ON. `Playback` holds a single
// pointer, and `createAudioOutput()` hands it this object. `start(desc)` reads `desc.driver` and
// opens the matching backend, so:
//
//   * a preferences change is an ordinary stop/start with a different desc, not a second object
//     graph in the UI and not a rebuild of the playback layer;
//   * a driver the machine cannot run fails with a sentence about THAT driver rather than silently
//     producing sound through another one — the failure mode that makes a user think a setting
//     "worked" when it did not;
//   * the statistics plugin has one place to unwrap (see `fillAudioStatsFrom`).
//
// WHY THE BACKENDS ARE CREATED PER START rather than once at construction. A WASAPI endpoint and an
// ASIO driver hold completely different resources, and the ASIO path takes the device exclusively.
// Keeping a stale object alive across a driver change would keep the old device open, which on ASIO
// means the new stream cannot open at all. So the dispatcher swaps the object.

#include "audio_backends.h"

#include <cstdio>
#include <string>

#include <akseq/audio/audio_devices.h>
#include <akseq/audio/audio_output.h>

namespace akseq::audio {
namespace {

class BackendOutput final : public AudioOutput {
 public:
  BackendOutput() = default;
  ~BackendOutput() override { stop(); }

  BackendOutput(const BackendOutput&) = delete;
  BackendOutput& operator=(const BackendOutput&) = delete;

  bool start(const AudioOutputDesc& desc, RenderFn render, void* user) override {
    // A driver change has to release the old device BEFORE the new one is opened: the ASIO path is
    // exclusive, and a stale WASAPI stream would keep the endpoint warm under it.
    if (active_ != nullptr) {
      active_->stop();
      active_.reset();
    }
    lastError_.clear();

    if (desc.driver == DriverKind::Asio) {
      active_ = makeAsioOutput();
      if (active_ == nullptr) {
        // THIS IS A REFUSAL, NOT A FALL-BACK. The user asked for ASIO; producing sound through
        // WASAPI while the pane says ASIO is the lie this branch exists to prevent.
        lastError_ = "this build was compiled without ASIO support (the ASIO SDK was not found at "
                     "configure time); choose WASAPI in Preferences";
        return false;
      }
      if (!active_->start(desc, render, user)) {
        // ASIO CAN REFUSE, AND THE USER SHOULD STILL HEAR THE SONG. A driver that is in use by another
        // application, or an interface that has gone away, fails at buffer creation -- correctness then
        // means saying so AND falling back, not leaving the transport silent. The fallback is stated in
        // the status line rather than hidden, which is the difference between "a sensible default" and
        // "the setting was ignored".
        const std::string asioError = active_->lastError();
        active_.reset();
        active_ = makeWasapiOutput();
        AudioOutputDesc fallback = desc;
        fallback.driver = DriverKind::Wasapi;
        // THE DEVICE ID NAMESPACES ARE DIFFERENT. An ASIO driver's id ("SSL ASIO Driver 1") is a
        // registry key name; a WASAPI device id is an endpoint string, and handing the first to the
        // second fails with E_INVALIDARG — measured. Empty means "the system default endpoint", which
        // is the right device to fall back to.
        fallback.deviceId.clear();
        if (active_ != nullptr && active_->start(fallback, render, user)) {
          lastError_ = "ASIO could not start (" + asioError + "); playing through WASAPI instead";
          return true;
        }
        lastError_ = "ASIO could not start (" + asioError + "), and WASAPI could not either" +
                     (active_ != nullptr && !active_->lastError().empty()
                          ? ": " + active_->lastError()
                          : std::string());
        return false;
      }
      return true;
    }
    active_ = makeWasapiOutput();
    if (active_ == nullptr) {
      lastError_ = "this platform has no audio output backend";
      return false;
    }

    if (!active_->start(desc, render, user)) {
      lastError_ = active_->lastError();
      // Keep the object so `lastError()` still answers and a later start can retry cleanly; the
      // backend's own start() has already put itself back into an idle state.
      return false;
    }
    return true;
  }

  void stop() override {
    if (active_ != nullptr) active_->stop();
  }

  [[nodiscard]] bool isRunning() const override {
    return active_ != nullptr && active_->isRunning();
  }

  [[nodiscard]] std::string lastError() const override {
    if (active_ != nullptr) {
      const std::string fromBackend = active_->lastError();
      if (!fromBackend.empty()) return fromBackend;
    }
    return lastError_;
  }

  [[nodiscard]] AudioOutput* current() const { return active_.get(); }

 private:
  std::unique_ptr<AudioOutput> active_;
  std::string lastError_;
};

}  // namespace

std::unique_ptr<AudioOutput> createAudioOutput() { return std::make_unique<BackendOutput>(); }

AudioOutput* unwrapBackend(AudioOutput* output) {
  if (output == nullptr) return nullptr;
  if (auto* dispatcher = dynamic_cast<BackendOutput*>(output)) {
    AudioOutput* inner = dispatcher->current();
    // One level is enough by construction (a dispatcher holds a backend), but recursing costs
    // nothing and keeps a future backend-of-a-backend from silently losing its statistics.
    return inner == output ? inner : unwrapBackend(inner);
  }
  return output;
}

void fillAudioStatsFrom(AudioOutput* output, AudioStats* out) {
  if (output == nullptr || out == nullptr) return;
  AudioOutput* backend = unwrapBackend(output);
  if (backend == nullptr) return;
  wasapiFillStats(backend, out);
  asioFillStats(backend, out);
}

bool refreshAudioStats(AudioOutput* output, AudioStatsFn sink, void* user) {
  AudioStats stats;
  fillAudioStatsFrom(output, &stats);
  if (sink != nullptr) sink(user, stats);
  return true;
}

}  // namespace akseq::audio
