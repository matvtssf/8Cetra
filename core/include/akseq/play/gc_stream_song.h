// Akao Sequencer — a streamed AST as a hub song the existing GC engine can play.
//
// A stream is audio, not notes, so the adapter presents it as two mono samples (left/right) played by two tracks
// with one long note each and hard pan, over the stream's own loop points. This lets the app's existing Player,
// timeline and loop machinery sound a stream without a second audio path.
#pragma once

#include "akseq/codec/gc/gc_stream.h"
#include "akseq/play/gc_material.h"
#include "akseq/play/hub_schedule.h"

#include <string>

namespace akseq::play {

struct GcStreamSong {
  GcNativeMaterial material;
  HubSchedule schedule;
};

// Build the pseudo-song from a decoded stream. `name` is the file name for the report and track names.
[[nodiscard]] GcStreamSong buildGcStreamSong(const codec::gc::GcStream& stream, std::string name);

}  // namespace akseq::play
