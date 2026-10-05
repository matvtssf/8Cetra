// Akao Sequencer — portable audio output stub.
//
// Used when `_WIN32` is not defined, so the tree still links on any platform without audio. It
// implements the frozen contract in `akseq/audio/audio_output.h` and nothing else: `start()`
// returns false with a clear reason, exactly as a headless Windows machine does. The caller's
// degradation path ("no sound, keep the playhead") is therefore the same code on every platform,
// and no `#ifdef` leaks out of `app/audio/`.
//
// Deliberately NOT a "pretend it worked" sink: a stub that returns true and discards samples would
// make every caller's error handling untested, and would make a silent CI run look like a
// successful playback test.

#include <akseq/audio/audio_output.h>

#include <memory>
#include <string>

#if defined(_WIN32)
#error "null_output.cpp is the non-Windows backend; build wasapi_output.cpp on Windows instead"
#endif

namespace akseq::audio {
namespace {

class NullOutput final : public AudioOutput {
 public:
  bool start(const AudioOutputDesc& desc, RenderFn render, void* user) override {
    (void)desc;
    (void)render;
    (void)user;
    // Say *why*, so the app's status line is useful rather than a shrug.
    error_ = "audio output is not implemented on this platform (the Windows build uses WASAPI)";
    return false;
  }

  void stop() override {}

  [[nodiscard]] bool isRunning() const override { return false; }

  [[nodiscard]] std::string lastError() const override { return error_; }

 private:
  std::string error_;
};

}  // namespace

std::unique_ptr<AudioOutput> createAudioOutput() { return std::make_unique<NullOutput>(); }

}  // namespace akseq::audio
