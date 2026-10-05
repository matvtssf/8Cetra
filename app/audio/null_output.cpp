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
//
// It also answers the statistics plugin (`audio_stats.h`) with a zeroed snapshot, so the app's
// transport code has one shape to read on every platform: no device, no fail, all zeros. If it did
// not, the portability path would be the one that crashes.

#include <akseq/audio/audio_output.h>

#include "audio_stats.h"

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

  void fillStats(AudioStats& out) const {
    // Every count stays zero and `available` stays false: this backend never plays, so it has no
    // measurements. Reporting `available = true` (or `running = true`) would be the one lie that
    // matters, because the app would show "0 dropouts" for a stream that is not running at all.
    out.available = false;
    out.running = false;
  }

 private:
  std::string error_;
};

// The same plugin entry point as the Windows backend defines; see audio_stats.h. Kept in the
// anonymous namespace because `akseq_audio` is a static library, so internal linkage is enough and
// the frozen interface gains nothing to keep stable.
extern "C" void akseq_audio_fill_stats(void* output, AudioStats* out) {
  if (output == nullptr || out == nullptr) return;
  auto* nullOut = dynamic_cast<NullOutput*>(static_cast<AudioOutput*>(output));
  if (nullOut != nullptr) nullOut->fillStats(*out);
}

}  // namespace

std::unique_ptr<AudioOutput> createAudioOutput() { return std::make_unique<NullOutput>(); }

bool refreshAudioStats(AudioOutput* output, AudioStatsFn sink, void* user) {
  AudioStats stats;
  akseq_audio_fill_stats(output, &stats);
  if (sink != nullptr) sink(user, stats);
  return true;  // "no device" is a successful report of no measurements; see `available`
}

}  // namespace akseq::audio
