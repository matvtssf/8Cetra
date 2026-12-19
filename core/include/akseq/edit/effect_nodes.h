// Akao Sequencer — TYPED NODES for the effect rack's modulation tabs (docs/93).
//
// docs/91 did this for the Volume tab: one node per lane point, typed by CANONICAL opcode, with a core
// registry of locale KEYS (never words), so the Qt view and the tests cannot disagree about what a node is.
// This header is the same idea for the modulation family, grouped by DRIVER SINK rather than by opcode:
//
//   Pan     0xAA set / 0xAB ramp / 0xDF pan-LFO depth slide
//   PanLfo  0xBC arm / 0xBD depth / 0xBE off      (panbrello)
//   Tremolo 0xB8 arm / 0xB9 depth / 0xDE slide / 0xBA off
//   Vibrato 0xB4 arm / 0xB5 depth / 0xDD slide / 0xB6 off
//   Pitch   0xA4 slide / 0xDA-0xDB portamento / 0xD8-0xD9 tune / 0xC0-0xC1 transpose / 0xA5-0xA7 octave
//           (the tune/transpose pair is the PERSISTENT state the XG pitch bend converts into, docs/118 §7.4)
//
// ONE SHAPE VOCABULARY: `NodeShape` lives in node_shape.h and is shared with the Volume page (LevelNodeShape
// is an alias of it). The glyph painter, the legend and the left pane are shared, so this is a second
// CONSUMER of one taxonomy rather than a second taxonomy (the rule in docs/93 §2).
//
// LAW STATUS. Every kind carries the status of its numbers, from docs/32 §2.1 (FF4) and §2.2 (PS1):
// MEASURED where a measurement exists (FF7 vibrato rate 6.53/code and depth; FF4 vibrato rate 214/r), INFERRED
// where the law is a code reading or a documented wrong-as-coded path (FF7 tremolo/pan-LFO rate treated as
// literal Hz by the Player, FF4 pan-LFO rate [U]), and UNMEASURED where nothing establishes the law. The pane
// prints the badge and a citation; the UI never hides an approximation behind a confident-looking curve.
//
// INTERRUPTED RAMPS. A finite ramp records its start and landing; an event of the SAME sink arriving before
// the landing tick truncates it into a read-only CUT node at the interrupting tick, with the interpolated
// value and the aim preserved. `effect_lanes.cpp` records the same cut in the drawn lane (`EffectPoint::cut`),
// so the node list and the curve are the same story. A destination that never happened is never drawn.
//
// Core-only: this header includes the codec's Sequence and knows nothing about Qt, locales as values, or the
// running driver. The UI resolves the keys and maps the driver family onto an export family.

#ifndef AKSEQ_EDIT_EFFECT_NODES_H
#define AKSEQ_EDIT_EFFECT_NODES_H

#include <cstdint>
#include <span>
#include <vector>

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/edit/effect_lanes.h"
#include "akseq/edit/level_nodes.h"  // LevelTargetFamily / LevelExportOutcome: the shared export sentence
#include "akseq/edit/node_shape.h"

namespace akseq::edit {

using akseq::codec::akao::Sequence;

// WHICH DRIVER SINK a node writes to. The user's "do the same thing" is grouping by sink, not by opcode.
enum class EffectNodeSink : std::uint8_t {
  Pan,       // 0xAA / 0xAB
  PanLfo,    // 0xBC / 0xBD / 0xBE (the pan LFO is drawn on the PAN tab; this sink groups its opcodes)
  Tremolo,   // 0xB8 / 0xB9 / 0xDE / 0xBA
  Vibrato,   // 0xB4 / 0xB5 / 0xDD / 0xB6
  Pitch,     // 0xA4, 0xDA/DB, 0xD8/9, 0xC0/1, 0xA5-7
  Adsr,      // 0xAD-0xB3 field edits, 0xB7/BB/BF modes: the articulation's envelope
  Crossfade, // 0xF4/0xF5 overlay on/off, 0xF6 balance set, 0xF7 balance fade
};

// HOW SOLID THE NUMBERS ON A KIND ARE (docs/93 §3; docs/32 §2.1/§2.2 are the register). The pane prints this
// next to the kind so a user can tell a measured law from a guess the interface is showing honestly.
enum class NodeLaw : std::uint8_t {
  Measured,    // a measurement exists for this number
  Inferred,    // a code reading / documented inference; may be wrong, and the pane says why
  Unmeasured,  // nothing establishes the law; drawn neutral
};

enum class EffectNodeKind : std::uint8_t {
  PanSet,        // 0xAA Pan
  PanRamp,       // 0xAB PanFade; rampEnd distinguishes the start from its landing/cut node
  PanLfoArm,     // 0xBC PanLfo: switches the modulator on (rate, form)
  PanLfoDepth,   // 0xBD PanLfoDepth: a Step inside the armed region
  PanLfoOff,     // 0xBE PanLfoOff
  // THE DEPTH ENVELOPE'S OWN SLIDE (2026-10-21, docs/118 §12.3). The pan LFO's depth has a fade command of
  // its own (0xDF, length + target); a Xenogears import may write a chain of them to carry the source's
  // per-frame depth envelope, and no node read it before this round.
  PanLfoSlide,   // 0xDF PanLfoFade (pan-LFO depth slide)
  TremoloArm,    // 0xB8 Tremolo arm: delay, rate, form; the region runs to its Off
  TremoloDepth,  // 0xB9 TremoloDepth: a Set of the depth in force
  TremoloSlide,  // 0xDE TremoloDepthFade: length + target; rampEnd distinguishes start from landing/cut
  TremoloOff,    // 0xBA Tremolo off
  VibratoArm,    // 0xB4 Vibrato arm: delay, rate, form
  VibratoDepth,  // 0xB5 VibratoDepth: the depth plus bit 7's wide/narrow cents range
  VibratoSlide,  // 0xDD VibratoDepthFade: length + target; rampEnd distinguishes start from landing/cut
  VibratoOff,    // 0xB6 Vibrato off
  PitchSlide,    // 0xA4 PitchSlide: delay/length + signed semitones; the one-shot pitch glide
  PitchReset,    // derived: a note-on clears the accumulated slide offset (read-only)
  // THE PERSISTENT PITCH STATE (2026-10-21, docs/118 §12.3). These four commands write the driver's standing
  // transpose/tuning registers; nothing read them before this round (docs/114 rank-2 MISS). They are state,
  // not a gesture: the value applies from the next note on and stays until changed.
  TransposeSet,  // 0xC0 Transpose: signed semitones
  TransposeAdd,  // 0xC1 TransposeRel: adds to the transpose in force
  TuningSet,     // 0xD8 Tuning: playback-rate multiplier (amount/128, not cents)
  TuningAdd,     // 0xD9 TuningRel: adds to the multiplier in force
  PortamentoArm, // 0xDA portamento on, speed (0 means 0x100)
  PortamentoOff, // 0xDB portamento off
  // THE ADSR COMMAND RAIL (2026-10-20). The sequence's eight envelope fields are independent registers with
  // different ranges, so each command is its own kind with its own range in the registry (`valueMax`):
  // rates are 0..127, decay rate / sustain level are 0..15, and the three mode selectors are 0..7.
  AdsrAttackRate,      // 0xAD: attack rate 0..127
  AdsrDecayRate,       // 0xAE: decay rate 0..15
  AdsrSustainLevel,    // 0xAF: sustain level 0..15
  AdsrDecayAndSustain, // 0xB0: decay rate in the low byte, sustain level in the high byte
  AdsrSustainRate,     // 0xB1: sustain rate 0..127
  AdsrReleaseRate,     // 0xB2: release rate 0..127
  AdsrReset,           // 0xB3: back to the articulation's own envelope (no operand)
  AdsrAttackMode,      // 0xB7: attack mode selector
  AdsrSustainMode,     // 0xBB: sustain mode selector
  AdsrReleaseMode,     // 0xBF: release mode selector
  // THE CROSSFADE / OVERLAY LAYER (2026-10-20 follow-up). 0xF4 opens a SECOND chip voice for the track, carrying
  // TWO PROGRAM NUMBERS - the primary voice's articulation and the overlay voice's: that is "the sample the
  // repeated notes in the hardware channels are supposed to play". 0xF5 closes the overlay; 0xF6 sets the balance
  // between the two voices; 0xF7 is a balance FADE (length + target), so its start and landing are one pair.
  CrossfadeArm,        // 0xF4: primary program + overlay program
  CrossfadeOff,        // 0xF5: close the overlay voice
  CrossfadeBalance,    // 0xF6: the balance between the voices, 0..127
  CrossfadeBalanceFade,// 0xF7: a balance ramp; rampEnd distinguishes the landing/cut
  Count
};

// The settings an ARM node carries. -1 means "this event does not carry that field" - e.g. the PS1 pan LFO
// has no delay operand at all, so a pane must not print a delay of 0 as though the song chose one.
struct EffectNodeSettings {
  int delay = -1;
  int rate = -1;
  int form = -1;   // the driver's LFO table index (0..15), NOT a frequency
  int depth = -1;  // 0..127 in the model's units
  int depthRange = -1;  // 0xB5 bit 7: 0 = the narrow cents range, 1 = the wide one; -1 when no such field
  int fadeCs = -1;  // optional 0xBD raw[1]: per-note linear LFO fade-in in 10 ms units (-1 = instant)
};

// ONE TYPED NODE on a modulation tab.
struct EffectNode {
  EffectNodeKind kind = EffectNodeKind::PanSet;
  EffectNodeSink sink = EffectNodeSink::Pan;
  NodeShape shape = NodeShape::Set;
  std::int32_t tick = 0;
  // The lane unit this node belongs to: pan 0..127 (64 centre), a depth value 0..127, a pitch slide's
  // semitone amount. The UI maps it through the same y function the lane uses.
  int value = 0;
  // A ramp/slide's aim and length; 0 for a set/arm/off node.
  int target = 0;
  std::int32_t lengthTicks = 0;
  // A SECOND operand for a command that packs two fields into one event: only 0xB0 AdsrDecayAndSustain uses
  // it (decay rate in the low byte, sustain level in the high byte). -1 means "this command carries one
  // field"; the pane must not print a second number that the format did not write.
  int secondValue = -1;
  // TRUE on the second node of a ramp (the landing, or the read-only CUT where it was interrupted).
  bool rampEnd = false;
  // The byte offset of the source event, or 0xFFFFFFFF for a derived node (a cut, or a tick-0 default).
  // For a ramp start it names the ramp; for its landing it names the same event (editing there edits the
  // target) - the same convention docs/91 uses for level nodes.
  std::uint32_t offset = 0xFFFFFFFFu;
  bool readOnly = false;
  // ARM nodes only: the region the modulator runs over, closed by its Off or by the end of the track.
  // regionEndTick == -1 means "no region" (not an arm node).
  std::int32_t regionEndTick = -1;
  bool regionStillOn = false;
  EffectNodeSettings settings;
};

// ONE REGISTRY ROW PER KIND. It holds locale KEYS (en and ja live in the catalogues), the law status, the
// citation (an untranslated docs reference, like the format identifiers elsewhere), and the canonical opcode
// the kind reads. The UI renders the words; nobody re-types them in a paint function.
struct EffectNodeInfo {
  EffectNodeKind kind = EffectNodeKind::PanSet;
  EffectNodeSink sink = EffectNodeSink::Pan;
  const char* nameKey = "";
  const char* explainKey = "";
  NodeLaw law = NodeLaw::Measured;
  const char* citation = "";
  std::uint8_t opcode = 0;
  const char* opcodeName = "";
  bool readOnly = false;
  // THE FIELD'S OWN RANGE for a lane node whose value is a raw operand: 127 for the PS1 rate fields, 15 for
  // decay rate / sustain level, 7 for the mode selectors, 1 for a bare "consumed" selector. The pane prints
  // "value N (0..max)" so a decay rate of 3 cannot be read as an attack rate of 3.
  int valueMax = 127;
};

[[nodiscard]] std::span<const EffectNodeInfo> effectNodeInfos() noexcept;
// Never null; out-of-range yields the PanSet row (honest and read-only-looking rather than a blank pane).
[[nodiscard]] const EffectNodeInfo& effectNodeInfo(EffectNodeKind kind) noexcept;
// The localized badge key for a law status ("effect.node.law.measured" etc.).
[[nodiscard]] const char* nodeLawKey(NodeLaw law) noexcept;

// THE CLASSIFICATION for one tab. `tabKind` is the rack's EffectKind (Pan now; TremoloDepth, VibratoDepth
// and PitchWheel are added by the increments that follow, docs/93 §7). The nodes are tick-ordered; a ramp is
// TWO nodes (start + landing/cut), so a caller drawing them gets the handles the user needs.
[[nodiscard]] std::vector<EffectNode> effectNodes(const Sequence& sequence, std::uint8_t track,
                                                  EffectKind tabKind);

// What the canonical event behind `kind` becomes when the session exports to `family`. Reuses the docs/91
// outcome enum and the same export sentence keys, because the question is the same one.
[[nodiscard]] LevelExportOutcome effectNodeExportOutcome(EffectNodeKind kind,
                                                         LevelTargetFamily family) noexcept;

// True for a tab kind that has typed nodes (the callers' guard against drawing the layer on an unrelated tab).
[[nodiscard]] bool tabHasEffectNodes(EffectKind kind) noexcept;

}  // namespace akseq::edit

#endif  // AKSEQ_EDIT_EFFECT_NODES_H
