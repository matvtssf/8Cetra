// Akao Sequencer — the internal seam between the device layer's backends and the dispatcher.
//
// NOT PUBLIC. `akseq/audio/audio_output.h` is the frozen contract every caller sees, and it has no
// mention of WASAPI, ASIO or statistics. This header is what the pieces of `app/audio/` say to each
// other, and it is PRIVATE to this directory on purpose: making it public would put two backends'
// names on every consumer's include path and invite a caller to depend on one of them.
//
// THE DISPATCHER IS ONE `AudioOutput`. `Playback` holds a single pointer and calls `start(desc)`;
// which backend actually opens a device is decided by `desc.driver`, so a driver change is an
// ordinary stop/start with a different desc rather than a second object graph in the UI. That is
// also why the statistics bridge lives here: `refreshAudioStats` is handed the dispatcher and has to
// reach through it to whichever backend is streaming.

#pragma once

#include <memory>

#include <akseq/audio/audio_devices.h>
#include <akseq/audio/audio_output.h>

#include <akseq/audio/audio_stats.h>

namespace akseq::audio {

// One backend per platform family. Each returns a live object even when the platform cannot stream
// (`start()` then fails with a reason), so the caller never has to distinguish "no object" from
// "no device". `makeAsioOutput` returns null when this build carries no ASIO SDK — which the
// dispatcher turns into a stated failure rather than a silent fall back to WASAPI, because a user who
// chose ASIO must be told that ASIO is not in this build.
std::unique_ptr<AudioOutput> makeWasapiOutput();
std::unique_ptr<AudioOutput> makeAsioOutput();

// Fill `out` from whichever backend `output` is (unwrapping the dispatcher when it is the thing that
// was handed in). Leaves `out` untouched — so `available` stays false — for a backend that cannot
// measure. This is the implementation behind `akseq::audio::refreshAudioStats`, and it is a plain
// C++ function rather than a C-linkage one because every caller is in this directory.
void fillAudioStatsFrom(AudioOutput* output, AudioStats* out);

// The per-backend statistics readers, called by `fillAudioStatsFrom`. Declared here rather than
// being reachable through the class because each backend's concrete type is private to its own
// translation unit, and `dynamic_cast` to a private type has to happen where that type is visible.
void wasapiFillStats(AudioOutput* output, AudioStats* out);
void asioFillStats(AudioOutput* output, AudioStats* out);

// Unwrap one dispatcher layer, or return `output` unchanged when it is already a backend.
AudioOutput* unwrapBackend(AudioOutput* output);

}  // namespace akseq::audio
