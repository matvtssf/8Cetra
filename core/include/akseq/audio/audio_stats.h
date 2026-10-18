// Akao Sequencer — device-layer statistics (backend-optional, UI-readable).
//
// WHY THIS EXISTS, AND WHY IT IS NOT IN `akseq/audio/audio_output.h`.
//
// The frozen interface deliberately has no statistics call: it is the minimum a caller needs to
// start, stop and ask why. But an underrun the app cannot see is exactly the "dropout that only
// shows up as crackle" the threading rules warn about, so the counts have to be reachable from the
// transport bar. The choice was between adding a virtual to the frozen interface and publishing the
// counts beside it. This is the second: a small, stable plugin that needs no downcast, no RTTI and
// no header edit, and that the Windows backend, the portable stub and any future backend can answer.
// If the Lead would rather have a virtual on `AudioOutput`, `refreshAudioStats` is the single place
// to forward from.
//
// IT LIVES IN THE PUBLIC TREE because the UI is a consumer: the transport's warning about dropouts
// ("the system cannot keep up") is exactly these counters, and keeping them inside `app/audio` would
// have left the one surface that has to report a stutter unable to read it. The header stays
// separate from `audio_output.h` so the frozen interface is untouched.
//
// HOW TO USE IT (the app's side, once, after createAudioOutput()):
//
//     auto out = akseq::audio::createAudioOutput();
//     akseq::audio::AudioStats stats{};
//     akseq::audio::setAudioStatsSink(out.get(), [](void* user, const AudioStats& s) {
//       *static_cast<AudioStats*>(user) = s;      // or copy straight into the status line
//     }, &stats);
//     ...
//     akseq::audio::refreshAudioStats(out.get(), sameSink, &stats);   // re-read any time
//
// THREADING. The sink is called on whichever thread invokes `refreshAudioStats`, which is the UI
// thread. It is never called from the device thread: the counts live in atomics the audio path only
// ever writes, and the callback reads them. Nothing here allocates or blocks.

#pragma once

#include <cstdint>

#include <akseq/audio/audio_output.h>

namespace akseq::audio {

// A snapshot of the counters. Sampling is monotonic, so a UI may keep the previous copy and show
// deltas.
struct AudioStats {
  std::uint64_t underruns = 0;       // device periods that found no audio ready  <-- the audible one
  std::uint64_t underrunFrames = 0;  // samples of silence the device had to be given
  std::uint64_t overruns = 0;        // producer pushes that did not fit
  std::uint64_t overrunFrames = 0;   // samples the producer had to discard
  std::uint64_t renderedFrames = 0;  // frames the backend has produced in total
  std::uint64_t ringFrames = 0;      // current ring capacity in frames
  unsigned sampleRate = 0;           // the negotiated rate (0 when the backend cannot say)
  unsigned channels = 0;             // the negotiated channel count
  unsigned deviceBufferFrames = 0;   // endpoint buffer length (0 when unknown)
  unsigned lastPeriodFrames = 0;     // frames the last device period asked for
  unsigned lastPaddingFrames = 0;    // frames still queued when that period began
  bool available = false;            // false when this backend cannot measure at all
  bool running = false;              // mirrors AudioOutput::isRunning()
  bool resampled = false;            // true when the OS converter is in the path
};

using AudioStatsFn = void (*)(void* user, const AudioStats& stats);

// Asks `output` for a fresh snapshot; `sink` (when non-null) is invoked immediately on the calling
// thread. Returns false only when the backend cannot report anything at all.
//
// READ `available`, NOT THE RETURN VALUE. A backend that opened no device (the portable stub, or a
// Windows machine with no endpoint) reports `available = false` and every count zero -- and that is
// a legitimate, successful answer, not a failure. Treating "no device" as "zero dropouts" would be
// exactly the invisible-dropout bug this whole file exists to prevent.
[[nodiscard]] bool refreshAudioStats(AudioOutput* output, AudioStatsFn sink, void* user);

// Install the sink once. Same call, named for the setup site rather than the poll site.
inline void setAudioStatsSink(AudioOutput* output, AudioStatsFn sink, void* user) {
  (void)refreshAudioStats(output, sink, user);
}

}  // namespace akseq::audio
