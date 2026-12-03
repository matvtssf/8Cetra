// Akao Sequencer — PSX (FF7/FF8/FF9) projection into the neutral hub (docs/156 increment 4).
//
// The H2a adapter: a decoded `codec::akao::Sequence` plus its `play::AkaoBank` are projected into the hub
// schema, with every field the source really has and nothing invented. What is NOT projected yet is named in
// the result's report (controls, vibrato/pitch lanes, bank ADSR, per-articulation sample extents), because a
// later H2/H3 increment owns each of those and a silent zero would be a fabricated value.
//
// The projection is NOT a byte-faithful replacement for the native document: docs/154 D-hub-5 keeps the native
// anchor bytes beside the hub for that, and the existing codec/export tests remain the byte-identity check.
// This adapter's acceptance is that the hub sees the same music: tempo/meter/loop, every note's tick, pitch
// and audible length (ties included), the track/voice kinds, and the bank's instrument identities.

#ifndef AKSEQ_HUB_PSX_PROJECTION_H
#define AKSEQ_HUB_PSX_PROJECTION_H

#include "akseq/hub/hub_score.h"

#include <string>
#include <vector>

namespace akseq::codec::akao {
struct Sequence;
}

namespace akseq::play {
struct AkaoBank;
}

namespace akseq::edit {
class NoteVelocities;
}

namespace akseq::hub {

struct PsxProjectionOptions {
  std::string sourceDriver;     // "ff7", "ff8", "ff9", ... (provenance only)
  std::string sourceName;
  std::string sourceContainer;
  std::string decodedAt;        // ISO-8601, caller-supplied so the projection stays deterministic
  bool nativeAnchor = true;     // the caller has byte-faithful native bytes for this document
  // THE INPUT DRIVER'S PER-NOTE VELOCITY SIDE TABLE, when it has one (IT/MIDI/N64/NDS). It is keyed by
  // (track, the note event's byte offset), which is why the walk applies it while it still has the source
  // events: a note is a `HubNote` after that loop and its offset is gone. Null means the source states no
  // per-note velocity, and every note keeps the hub's default.
  const akseq::edit::NoteVelocities* velocities = nullptr;
};

struct PsxProjectionResult {
  HubScore score;
  std::vector<std::string> report;  // English lines: what was projected, and what was not (named)
};

[[nodiscard]] PsxProjectionResult projectPsxSequence(const codec::akao::Sequence& sequence,
                                                     const play::AkaoBank* bank,
                                                     const PsxProjectionOptions& options = {});

}  // namespace akseq::hub

#endif  // AKSEQ_HUB_PSX_PROJECTION_H
