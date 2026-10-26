// Akao Sequencer — the canonical EFFECT -> SCORE projection (docs/149 §5).
//
// THE ONE JOB OF THIS FILE. Turn the app's already-canonical, driver-aware effect model into the facts a
// score page can draw, without ever reading an opcode to decide a symbol. The inputs are the same ones the
// effect rack and the automation lanes use:
//
//   edit::effectLanes(seq, track)        per-track curves/switch commands (driver-aware)
//   edit::effectNodes(seq, track, kind)  typed nodes with NodeLaw and the canonical opcode
//   edit::modulationSpans(seq)           vibrato/tremolo spans and their settings
//   edit::loopRegions(seq)               repeat barlines and counts
//   edit::findTempo / the 0xE8 events    tempo marks
//
// If a fact is missing, it goes in the canonical model, not here. `$D8` is the standing proof of why: it is
// VibratoOn in FF4, vibrato-off in FF5, Octave down in FF6 and fine tuning in FF7 (docs/77). A projection
// that switched on the byte would put four different marks on four songs that mean the same word in this
// table. The opcode is kept as the inspector's citation only.
//
// WHAT IS DELIBERATELY DROPPED FROM THE STAFF (and why) is in docs/149 §5.7: PMOD, echo/reverb, ADSR,
// octave/transpose state, voice allocation and sample offset get a custom chip or a header line, never a
// faked standard symbol.

#ifndef AKSEQ_VIEW_SCORE_EFFECTS_H
#define AKSEQ_VIEW_SCORE_EFFECTS_H

#include <cstdint>
#include <string>
#include <vector>

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/edit/effect_lanes.h"
#include "akseq/edit/effect_nodes.h"
#include "akseq/view/score.h"

namespace akseq::view {

using codec::akao::Sequence;

// One track's annotations, in tick order. Driver-aware through `effectLanes`/`effectNodes`; an N-SPC or
// Suzuki document therefore gets its own six effects and never FF7's Crossfade/Slur/PMOD, exactly as the
// rack does.
//
// `programNames` is only used to name a program change in a direction ("to Strings"); pass empty for the
// generic "Program N".
[[nodiscard]] std::vector<ScoreAnnotation> scoreAnnotations(const Sequence& sequence, std::uint8_t track,
                                                            bool includeProduction = true);

// The song-level facts for the page's header block: tempo, meter state, reverb/echo configuration, master
// volume. These are NOT repeated on every staff — their scope is the song (docs/149 §5.6).
[[nodiscard]] std::vector<ScoreAnnotation> scoreSystemStateAnnotations(const Sequence& sequence);

// Tempo marks, from the same tempo facts the transport uses. `findTempo` handles the N-SPC family's own
// units; the 0xE8 events give every later change on the AKAO/PSX path.
[[nodiscard]] std::vector<ScoreTempoMark> scoreTempoMarks(const Sequence& sequence);

// Loop marks from `edit::loopRegions`, per track. The layout collapses tracks that share a region.
[[nodiscard]] std::vector<ScoreLoopMark> scoreLoopMarks(const Sequence& sequence);

// The locale key for an effect kind's name (the same key family the rack uses), so the page, the legend and
// the inspector cannot word one effect three ways.
[[nodiscard]] const char* scoreEffectNameKey(edit::EffectKind kind) noexcept;

}  // namespace akseq::view

#endif  // AKSEQ_VIEW_SCORE_EFFECTS_H
