// Akao Sequencer — JAI v1 (Wind Waker) bank + sequence -> the hub schedule the GC engine sounds.
//
// The bank provides the samples (waves decoded from the `.aw` files) and the instruments (INST melodic regions with
// key spans and velocity entries; PER2 percussion keys); the sequence provides the tracks, notes (pitch, velocity,
// duration), bank/program assignments and track controls. The output is the same pair the JAS2 import produces:
// a `HubSchedule` and the native material whose samples it references.
#pragma once

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/gc/gc_jai.h"
#include "akseq/codec/gc/gc_jai_seq.h"
#include "akseq/hub/hub_score.h"
#include "akseq/play/gc_material.h"
#include "akseq/play/hub_schedule.h"

#include <functional>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::gc {

struct JaiSong {
  hub::HubScore score;
  play::HubSchedule schedule;
  play::GcNativeMaterial material;
  // The editor's display model (canonical AKAO events); JAI has no AKAO source stream, so it is synthesized from
  // the hub tracks exactly as the JAS2 import's display/fallback model is. Playback never reads it.
  codec::akao::Sequence displaySequence;
  std::vector<std::string> report;
};

// Supplies the bytes of a named `.aw` file (the WaveInfo::awFile name). The returned span must stay valid while the
// builder runs (a cache of file contents is the intended use).
using JaiAwProvider = std::function<Result<std::span<const std::uint8_t>>(const std::string& awFile)>;

// Build the hub song for one sequence against its bank. Notes whose bank/program/region/wave cannot be resolved are
// reported and left with no instrument (the engine skips them) rather than inventing a sample.
[[nodiscard]] Result<JaiSong> buildJaiSong(const JaiAaf& aaf, const JaiSequence& sequence,
                                           const JaiAwProvider& awProvider);

}  // namespace akseq::codec::gc
