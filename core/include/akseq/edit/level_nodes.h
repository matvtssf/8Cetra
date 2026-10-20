// Akao Sequencer — LEVEL NODES: the typed breakdown of the volume lane.
//
// WHY THIS EXISTS. The Volume tab draws ONE effective curve — 0xA3 Volume times 0xA8 Expression / 127 —
// but the canonical format has THREE different native level events with different meanings, different edit
// rules and different export outcomes:
//
//   0xA3 Volume          set the track's own channel level
//   0xA8 Expression      set the expression that multiplies it
//   0xA9 ExpressionFade  ramp expression to a target over a length: the ONLY native ramp
//
// On top of those the lane DERIVES two points that are not settings at all: the driver's tick-0 state
// (127 x 127, no operand) and the cut point where a later event interrupted a fade in flight (arithmetic on
// the cancelled fade, no operand). The user, 2026-10-19: "each node should have a shaped node for the
// different kinds of volume settings in that tab, and we can have information on the left pane explaining
// what kind of node it is (fade up volume ramp or fade up expression ramp or whatever). Currently the
// volume tab in our project seems to put everything in one tab which is probably not a good thing."
// This file is that classification, in core, so the Qt view and the tests cannot disagree about a node and
// the words a user reads are a registry rather than prose buried in a paint function.
//
// THE PROVENANCE DECISION — v1, recorded in docs/91.
//
// Typing here is CANONICAL: it is derived from the opcodes the sequence actually contains. It is NOT
// provenance. AKAO PS1 has no volume-ramp opcode at all, so a SNES import's volume fade was BAKED into an
// 0xA9 by the importer (FF4 `$F2`/`$DC`, FF5/FF6 swells — docs/77 §1) and appears here as an ExpressionRamp,
// which is exactly what the canonical model stores and what an export target can receive. Tagging baked
// events with their source driver/opcode is a MODEL EXTENSION (v2): it would change every import result
// structure, and the export bytes must not change for it. It is deliberately not part of this type; instead
// the Volume page states the semantics ("on a Super Famicom import a volume fade is stored as an expression
// fade") rather than inventing a distinction the bytes do not carry. `LevelNode::sink` names the DRIVER SINK
// (channel volume vs expression), which is what the format can actually address.
//
// This header is core-only and includes the codec's Sequence; it does not know about Qt, locales as values,
// or the running driver. The UI resolves the locale keys and maps the driver family onto an export family.

#ifndef AKSEQ_EDIT_LEVEL_NODES_H
#define AKSEQ_EDIT_LEVEL_NODES_H

#include <cstdint>
#include <span>
#include <vector>

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/edit/node_shape.h"

namespace akseq::edit {

using akseq::codec::akao::Sequence;

// WHICH DRIVER SINK a node writes to. Grouping by SINK rather than by opcode is what survives a conversion:
// the canonical model has two level sinks, and docs/77 §1 records that every driver family carries them in
// some form (see docs/91 for the table).
enum class LevelSink : std::uint8_t {
  ChannelVolume,  // 0xA3: the track's own level
  Expression,     // 0xA8 set / 0xA9 ramp: the multiplier on top of it
  Derived         // computed by the lane: no operand behind the node
};

// THE SHAPE VOCABULARY IS SHARED WITH THE MODULATION TABS (docs/93): it lives in node_shape.h so the
// Volume page, the Pan/Panbrello page, the Tremolo page, the Vibrato page and the Pitch page are drawn from
// ONE enum rather than each growing a taxonomy of its own. `LevelNodeShape` is kept as an alias because this
// header and the docs/91 tests name it; the values it may use here are the six level ones (Set, the three
// ramp directions, Default, Cut) - the modulation shapes (Arm, OneShot, Off, Step) are never produced for a
// level node. A shape states the KIND; a ramp's direction is derived from target vs level in force, not
// written into the kind.
using LevelNodeShape = NodeShape;

enum class LevelNodeKind : std::uint8_t {
  VolumeSet,       // 0xA3 Volume
  ExpressionSet,   // 0xA8 Expression
  ExpressionRamp,  // 0xA9 ExpressionFade: a start node and its landing/cut node are ONE ramp
  DefaultLevel,    // tick-0 driver default (both 127): no operand
  FadeCut,         // interrupted fade's cut point: no operand
  Count
};

// ONE NODE ON THE VOLUME LANE, in the same order as `volumeLane()`'s points (node i describes point i), so
// a caller holding the drawn lane can pair them by index. `levelNodes()` below is the only producer.
struct LevelNode {
  LevelNodeKind kind = LevelNodeKind::DefaultLevel;
  LevelSink sink = LevelSink::Derived;
  LevelNodeShape shape = LevelNodeShape::Default;
  std::int32_t tick = 0;
  // THE EFFECTIVE LEVEL at this tick: volume x expression / 127, the same number the lane draws. For a set
  // it is the value that holds from the tick; for a ramp start it is the level the ramp begins at; for a
  // landing or cut it is the level reached.
  int effective = 127;
  // The two operands IN FORCE at the node (after it for a set/landing; interpolated for a cut).
  int volume = 127;
  int expression = 127;
  // THE RAMP'S OWN NUMBERS. For a ramp start: the target the 0xA9 names and the length it runs over. For its
  // landing: the target it reached and the same length. For a cut: the target it was AIMING at (the lane
  // interpolates the cut value, so the target is otherwise unrecoverable) and the length it was given.
  // All 0 for a non-ramp node.
  int targetExpression = 0;
  int lengthTicks = 0;
  // WHICH EVENT PRODUCED IT: a byte offset, or 0xFFFFFFFF for a derived node (default / cut) — the honest
  // "no operand is behind this point". For a ramp start the offset is the 0xA9, and editing the START is
  // editing its LENGTH; the landing carries the same offset and editing it is editing the TARGET.
  std::uint32_t offset = 0xFFFFFFFFu;
  // True on the landing/cut node that CLOSES a ramp (the second node of the pair).
  bool rampEnd = false;
  // READ-ONLY: the semantic default (tick-0 state), a fade cut, and anything derived. The UI must not offer
  // an edit for these, because there is no operand to write back to.
  bool readOnly = false;
  // WHICH CONSECUTIVE-RAMP PROGRAM THIS NODE BELONGS TO. SNES imports bake FF4's `$DC` software level
  // program (and FF5/FF6 volume fades) into a CHAIN of back-to-back 0xA9s (docs/77 §1, docs/27): drawn one
  // glyph per event, the Volume tab is unreadable for those songs. A run of >= 3 ramps whose landings meet
  // the next start's tick is ONE "level program": 0 = not in a program, otherwise a 1-based id, with
  // `programLength` the number of ramps in it. The curve still uses every node; only the GLYPHS collapse.
  int program = 0;
  int programLength = 0;
};

// WHICH OUTPUT TARGET A NODE IS BEING EXPORTED TO. The three SNES generations are SEPARATE because their
// writers convert the level family differently (measured in the SPC encoders; docs/91 §4 records the table):
//   ff4: 0xA3 and 0xA8 both become `$F2` (the volume/expression DISTINCTION IS LOST), and an 0xA9 fade can
//        only be written when its tick is "now" - otherwise it is DROPPED and counted;
//   ff5: `$F8` / `$D2` / `$D3`, one cell each;
//   ff6: `$F4` / `$C4` / `$C5`.
// Kept as a small local enum rather than pulling the driver registry into this core header; the UI maps
// `runningDriver()`'s AKAO version onto it.
enum class LevelTargetFamily : std::uint8_t {
  PlayStation,  // ff7/ff8/ff9: the three events are native
  SnesV1,       // ff4
  SnesV3,       // ff5
  SnesV4,       // ff6
  Nes           // no NES writer in this build: the level events would be dropped
};

// WHAT THE ONE CANONICAL EVENT BEHIND A KIND BECOMES FOR AN EXPORT TARGET. Derived kinds have no event.
enum class LevelExportOutcome : std::uint8_t {
  Native,         // written/kept as the PS1 event it is
  Baked,          // the target writer converts it to the target's own command (docs/77 §1)
  BakedOrDropped, // converted when the target can place it, dropped and counted otherwise (ff4's 0xA9 rule)
  Dropped,        // the target cannot express it
  DerivedOnly     // no event: the node is arithmetic over events that DO export
};

// ONE REGISTRY ROW PER NODE KIND: the locale KEYS the left pane resolves (en and ja live in the catalogues,
// so core holds no words of its own), the format fact the kind rests on, and whether it is editable.
struct LevelNodeInfo {
  LevelNodeKind kind = LevelNodeKind::DefaultLevel;
  LevelSink sink = LevelSink::Derived;
  // The one-word name ("Channel volume set", "Expression fade (up/down is derived at the node)").
  const char* nameKey = "";
  // What this kind IS, in one or two sentences: the left pane's explanation.
  const char* explainKey = "";
  // What a user can change here, or why the node is read-only.
  const char* editKey = "";
  // The canonical opcode this kind reads, 0 for a derived kind.
  std::uint8_t opcode = 0;
  // The opcode's mnemonic as the decoder names it ("Volume", "Expression", "ExpressionFade"); empty for
  // derived kinds. Untranslated, like every format identifier in this project.
  const char* opcodeName = "";
  bool readOnly = false;
};

// The registry, in a stable order (the order the legend lists the kinds).
[[nodiscard]] std::span<const LevelNodeInfo> levelNodeInfos() noexcept;
// Never null; an out-of-range kind yields the DefaultLevel row (which is read-only and honest).
[[nodiscard]] const LevelNodeInfo& levelNodeInfo(LevelNodeKind kind) noexcept;

// THE CLASSIFICATION. One node per `volumeLane()` point, in the same order; a 0xA3 and a 0xA8 arriving on the
// SAME tick therefore become TWO nodes, never one merged point. The tick-0 state is `DefaultLevel` and the
// cut point of an interrupted fade is `FadeCut`, both read-only. The sequence's own events are the only
// input: a source driver's identity is NOT recoverable here (v1 decision above), which is why a baked volume
// fade is honestly an ExpressionRamp.
[[nodiscard]] std::vector<LevelNode> levelNodes(const Sequence& sequence, std::uint8_t track);

// The direction word is derived, not part of the kind: compare the level a ramp starts from with the target.
[[nodiscard]] LevelNodeShape levelRampShape(int fromExpression, int targetExpression) noexcept;

// What the canonical event behind `kind` becomes when the session exports to `family`.
[[nodiscard]] LevelExportOutcome levelExportOutcome(LevelNodeKind kind,
                                                    LevelTargetFamily family) noexcept;

// A track-level fact the Volume page states next to the nodes: the model is FF7-shaped, but this sequence
// came from a Super Famicom driver (its S-DSP echo state is present), where the level family is expressed by
// other commands. True iff the model carries `Sequence::snesEcho.present` — the only provenance this build
// keeps. NOT a per-node tag (see the v1/v2 decision at the top).
[[nodiscard]] bool sequenceCameFromSnesDriver(const Sequence& sequence) noexcept;

}  // namespace akseq::edit

#endif  // AKSEQ_EDIT_LEVEL_NODES_H
