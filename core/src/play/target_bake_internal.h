// Akao Sequencer — the INTERNAL seam of the target-driver bake.
//
// `target_bake.h` is the public contract (what the shell calls and what the UI reports). This header is
// NOT installed: it is the seam between the shared skeleton (`target_bake.cpp`) and the three per-driver
// rule files (`target_bake_ff4.cpp`, `target_bake_ff5.cpp`, `target_bake_ff6.cpp`). It exists so that
//
//   * the dispatcher and the shared rules (slur span -> pitch shift, legato drop, drum mode -> sequences,
//     dropped-class accounting) are implemented ONCE, and the three drivers cannot quietly diverge on the
//     same user-facing rule, and
//   * each driver's file only fills in what is genuinely that driver's: which commands it keeps, what its
//     ADSR story is, how its instrument envelopes are written.
//
// OWNERSHIP AND LINKAGE. `target_bake.cpp` is the dispatcher's file; the per-driver entry points are
// defined in the driver's own file. The dispatcher includes the two rule files that are not this writer's
// only when CMake found them (AKSEQ_BAKE_HAVE_FF5 / AKSEQ_BAKE_HAVE_FF6), so the tree stays green while
// the three files land independently - configure again after a rule file appears.
#pragma once

#include "akseq/play/target_bake.h"

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace akseq::play::detail {

// --- the per-driver entry points --------------------------------------------------------------------
//
// Each takes the FF7-shaped model, the bank the model currently plays against, and the driver the
// document came from. The dispatcher has already validated the target id, refused unknown/non-SNES
// targets, and refused the same-driver pair; a rule may still be called directly by a test, so it checks
// the same-driver case itself and returns `unbakedResult` with a named reason.
[[nodiscard]] TargetBakeResult bakeFf4Sequence(const codec::akao::Sequence& sequence,
                                               std::shared_ptr<const AkaoBank> bank,
                                               std::string_view sourceDriverId);
[[nodiscard]] TargetBakeResult bakeFf5Sequence(const codec::akao::Sequence& sequence,
                                               std::shared_ptr<const AkaoBank> bank,
                                               std::string_view sourceDriverId);
[[nodiscard]] TargetBakeResult bakeFf6Sequence(const codec::akao::Sequence& sequence,
                                               std::shared_ptr<const AkaoBank> bank,
                                               std::string_view sourceDriverId,
                                               std::string_view targetDriverId = "ff6");

// --- results the rules start from ---------------------------------------------------------------------
//
// `unbakedResult`: the caller keeps the unbaked model; the report says why (unknown driver, non-SNES
// target, the song's own driver already being the target, or a build with no rule file linked).
[[nodiscard]] TargetBakeResult unbakedResult(const codec::akao::Sequence& sequence,
                                             std::shared_ptr<const AkaoBank> bank,
                                             std::string_view targetDriverId, std::string reason);

// `beginBakedResult`: the mutable copy a rule fills. `report.targetDriverId` is set and `baked` is true;
// the sequence is copied (the input is never mutated) and the bank is moved in.
[[nodiscard]] TargetBakeResult beginBakedResult(const codec::akao::Sequence& sequence,
                                                std::shared_ptr<const AkaoBank> bank,
                                                std::string_view targetDriverId);

// --- target-identity helpers -------------------------------------------------------------------------
[[nodiscard]] bool isSnesWriterDriverId(std::string_view id) noexcept;
// "AKAO SNES V1" / "AKAO SNES V3" / "AKAO SNES V4", for a diagnostic or the UI.
[[nodiscard]] std::string bakeDriverLabel(std::string_view id);
// True when the document's own driver is the target (the contract's "no bake is needed" case). The ids
// are the registry's stable ids, compared exactly; an empty source never matches.
[[nodiscard]] bool sourceDriverMatchesTarget(std::string_view sourceDriverId,
                                             std::string_view targetDriverId) noexcept;

// --- THE FF7 MODEL'S NOTE/TIE/LENGTH LADDER, shared with the noise-zone export bake -------------------
//
// The noise-zone export bake (streamed_sample_animation.cpp) splits a zoned noise note whose pitch slide
// crosses a zone boundary into slurred sub-notes, and those sub-notes must be legal FF7-shaped events:
// the same note-opcode packing, tie opcodes and delta-time ladder the slur rule above writes. One
// definition, two consumers.
[[nodiscard]] std::uint8_t tieOpcodeFor(const codec::akao::Event& note) noexcept;
[[nodiscard]] std::uint8_t noteOpcodeFor(int key, int lengthIndex) noexcept;
// Exact decomposition of `ticks` into the model's delta-time ladder (192..3, docs/02), largest first;
// false when the count cannot be written at all (1, 2 and 5 are the only gaps below 193).
[[nodiscard]] bool decomposeFf7Lengths(int ticks, std::vector<int>* parts);

// --- the shared rules ---------------------------------------------------------------------------------
//
// A SLUR SPAN (0xCC SlurOn .. 0xCD SlurOff) is a legato run: the first note attacks, every later note is
// a retune with no new attack. The shared rule removes the 0xCC/0xCD commands and, for every note after
// the first in the span, writes the pitch shift it produces as one 0xA4 PitchSlide (raw = length,
// signed semitones) and makes the note itself a Tie/Hold. The two SNES drivers need different note forms
// because their hardware differs:
//
//   * `KeepNotePitchSlide` (FF4/V1): V1 has NO held-note key-off suppression - every note is cut two
//     ticks before its written end (docs/24 Section 3) - so turning the note into a Tie would leave the
//     export with a key-off and no attack at all. The note is KEPT, its key rewritten to the previous
//     sounding pitch, and the 0xA4 written BEFORE it: V1's `$D6` arm is re-loaded at the note's key-on,
//     so the note attacks at the previous pitch and glides to the intended one.
//   * `HoldVoiceTie` (FF5/V3): the index-12 held note suppresses the key-off (docs/44 Section 4), so the
//     note becomes a Tie (the voice is held) preceded by the 0xA4 that ramps it to the new pitch.
//
// The A4 length is `min(note.deltaTime, 6)` clamped to 1..255: a quick transition followed by the hold,
// not a glissando across the whole note. The semitone operand is clamped to -128..127 because it is one
// signed byte. The return value counts SLUR SPANS converted (not notes), matching the report field.
enum class SlurBake {
  KeepNotePitchSlide = 0,
  HoldVoiceTie = 1,
};
[[nodiscard]] int rewriteSlurSpansAsPitchShifts(codec::akao::Sequence& baked, SlurBake mode);

// 0xD0 LegatoOn / 0xD1 LegatoOff are dropped: their effect (the note sounding its full written span) is a
// per-note timing change the target drivers either always make or cannot make, and no target command
// carries it. Returns the number of commands removed.
[[nodiscard]] int dropLegatoCommands(codec::akao::Sequence& baked);

// Remove every event whose opcode is in `opcodes`, count it per class in the report, and name the class
// once with its count. Returns the total removed.
[[nodiscard]] int dropEventsByOpcode(codec::akao::Sequence& baked, TargetBakeReport& report,
                                     std::initializer_list<std::uint8_t> opcodes);

// --- drums, baked as ordinary program-change + note pairs --------------------------------------------
//
// The model's drum mode (0xEC DrumOn .. 0xED DrumOff, sticky per track) has no target equivalent in the
// SNES family: FF4/FF5 select fixed percussion instruments with the ordinary ProgramChange, FF6 with the
// program that IS the sample. This shared rule therefore rewrites every drum hit as
//
//     ProgramChange <program that selects a percussion articulation> ; Note <articulation unity key>
//
// with the hit's own tick and deltaTime. The source kit's per-key records are NOT in the Sequence (only
// the 0xEC map offset and the notes), so the mapping cannot be exact: the target bank's percussion rows
// are found by NAME (config::inferInstrumentKindFromName, name family only) and the hit's record index
// (the model's drum keys are 24..35, `akao_seq.cpp`'s drum rule) picks one positionally. That positional
// choice is the documented approximation; an unmapped hit is removed and counted, never kept as a
// drum-mode event.
struct DrumBakeResult {
  int hitsBaked = 0;
  int hitsUnmapped = 0;
};

// One percussion row of the target bank, and the program that selects it.
struct PercussionRow {
  std::size_t articulation = 0;
  std::string name;
  int program = -1;  // lowest program whose programMap entry selects this articulation, else -1
};

[[nodiscard]] std::vector<PercussionRow> percussionRows(const AkaoBank& bank);
// The lowest program p (0..programMap.size()-1) with programMap[p] == articulation, or -1 when this bank
// has no such program (the caller then falls back to the articulation index and says so).
[[nodiscard]] int programForArticulation(const AkaoBank& bank, std::size_t articulation);

[[nodiscard]] DrumBakeResult bakeDrumModeAsSequence(codec::akao::Sequence& baked,
                                                    const AkaoBank* bank,
                                                    TargetBakeReport& report);

// --- FF4's GAIN envelopes, as the target driver's ADSR commands --------------------------------------
//
// THE REVERSE OF THE FF4-TARGET BAKE. FF4's instruments carry a GAIN envelope and its sequence has NO ADSR
// command at all, so an FF4 source model reaches an FF5/FF6 writer with no envelope information: V3/V4 would
// apply their own per-instrument tables and the exported file would not sound like the FF4 instrument. This
// rule rewrites the SOURCE BANK's measured GAIN->PSX-ADSR approximation (each articulation's `adsrFields`,
// which the FF4 bank builder calibrates from docs/45) into the target's own ADSR field commands -- attack,
// decay+sustain and sustain-rate -- immediately after every ProgramChange, so the target's command handlers
// override its table with FF4's shape. The release has no V3/V4 operand (the S-DSP's release is the fixed
// KOFF), so it is not invented; the report names that and counts what was written.
//
// Called by the FF5/FF6 rule files when `sourceDriverId == "ff4"`. Returns the number of commands written and
// fills `report.gainToAdsrEvents` / `report.gainToAdsrInstruments`. A null bank writes nothing and says so.
[[nodiscard]] int bakeFf4EnvelopesAsAdsr(codec::akao::Sequence& baked, const AkaoBank* bank,
                                         TargetBakeReport& report);

// --- diagnostics --------------------------------------------------------------------------------------
[[nodiscard]] std::string eventClassName(std::uint8_t opcode);
// report.droppedEvents += count and one diagnostic line naming the class and its count.
void countDroppedClass(TargetBakeReport& report, std::uint8_t opcode, int count);

}  // namespace akseq::play::detail
