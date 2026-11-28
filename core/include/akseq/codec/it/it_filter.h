// Akao Sequencer — Impulse Tracker (.it): the MIDI macro evaluator for the resonant filter (docs/221).
//
// =============================================================================
// WHY THIS FILE EXISTS
// =============================================================================
//
// IT's `Zxx` is not a filter command: it is the "MIDI macro" command. What it DOES is decided by the
// module's own MIDI macro configuration (see `MidiMacroConfig` in it_module.h):
//
//   * `Z00`-`Z7F` run the parametered macro the channel has selected with `SFx` (SF0 by default), with
//     the macro's `z` variable set to the Zxx parameter;
//   * `Z80`-`ZFF` run fixed macro number `xx-0x80` (Z80-Z8F by default: resonance in 16 steps);
//   * `SF0`-`SFF` select which parametered macro `Z00`-`Z7F` will run.
//
// The commands that matter here are the INTERNAL filter messages (OpenMPT's "resonant filter control"):
//
//   F0 F0 00 xx   set cutoff 0..127        F0 F0 01 xx   set resonance 0..127
//   FA / FC / FF  reset the filter to cutoff 127, resonance 0
//
// Everything else a macro can carry (MIDI CCs, program changes, plugin parameters) is external and is
// not the sequencer's to execute. This evaluator returns ONLY the filter commands, plus a reason when a
// macro could not be resolved (a variable other than `z`, a truncated stream).
//
// IT'S DEFAULT CONFIGURATION (when a module embeds no block) makes `Z00`-`Z7F` cutoff and `Z80`-`Z8F`
// resonance, which is why a corpus of ordinary modules uses Z for filter sweeps with no SFx cells at all.
//
// =============================================================================
// THE VALUE RANGES
// =============================================================================
//
// Cutoff and resonance are the tracker's own 0..127. The model's filter events (`akao_seq.h`) carry the
// same numbers, so the lane, the file and the exported module cannot disagree about the unit.

#ifndef AKSEQ_CODEC_IT_IT_FILTER_H
#define AKSEQ_CODEC_IT_IT_FILTER_H

#include "akseq/codec/it/it_module.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace akseq::codec::it {

// One internal filter message a macro ran.
enum class FilterCommandKind : std::uint8_t {
  Cutoff = 0,
  Resonance = 1,
  Reset = 2,
};

struct FilterCommand {
  FilterCommandKind kind = FilterCommandKind::Cutoff;
  int value = 0;  // 0..127 for Cutoff/Resonance; 0 for Reset (both values are implied)
};

// What one Zxx command did.
struct FilterMacroResult {
  std::vector<FilterCommand> commands;  // in execution order; empty when the macro has no filter message
  bool ran = false;                     // the macro string was non-empty and well-formed enough to run
  bool filterMessage = false;           // at least one internal filter message was found
  bool unresolved = false;              // a variable other than `z` (or a truncated message) stopped it
  std::string reason;                   // why it was unresolved, English (diagnostics, not UI text)
};

// Execute one macro string with `zValue` substituted for the `z` variable. `F0F0` internal messages are
// recognised by scanning the expanded bytes (they are invalid SysEx, so there is no ambiguity), and
// FA/FC/FF reset the filter. External messages are skipped, not interpreted.
[[nodiscard]] FilterMacroResult executeFilterMacro(const std::string& macroText, int zValue);

// Resolve one Zxx cell through a module's configuration. `commandParameter` is the raw operand byte:
// 0x00..0x7F runs `parametered[activeParameteredMacro]` with z = the operand; 0x80..0xFF runs
// `fixed[operand - 0x80]` with z = the raw operand (the de-facto IT behaviour, SwiftIT §6.11).
[[nodiscard]] FilterMacroResult resolveZCommand(const MidiMacroConfig& config,
                                                int activeParameteredMacro, int commandParameter);

// Whether a macro field is the one IT uses for cutoff/resonance. Exposed for the report and the writer:
// the exporter writes SF0 = `F0F000z` and Z80-ZFF = `F0F001xx`, and a test can assert the evaluator reads
// those back. Never null.
[[nodiscard]] const char* filterCommandName(FilterCommandKind kind) noexcept;

}  // namespace akseq::codec::it

#endif  // AKSEQ_CODEC_IT_IT_FILTER_H
