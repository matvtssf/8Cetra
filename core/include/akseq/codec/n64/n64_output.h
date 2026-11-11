// Akao Sequencer — the Nintendo 64 "Audioseq"/MML OUTPUT DRIVER (O1 native-anchor passthrough + O2 writer).
//
// WHAT THIS IS. The output-side adapter for the N64 input family (docs/167 §167.10, docs/168 §168.11.4).
// It exposes the two export paths that family has, behind the plugin contract in driver.h:
//
//   1. O1 — NATIVE ANCHOR PASSTHROUGH (`encodeN64NativeAnchor`): the ONLY byte-exact export promise. An
//      unedited document keeps the source's own sequence bytes as its native anchor; the caller offers them
//      in `OutputRequest::driverBase`, the driver VERIFIES them (non-empty, size-bounded, a legal
//      first command for the ABI, and a stream that actually decodes to a complete sequence) and returns
//      them verbatim. It never re-encodes, and a document with a hub edit is the CALLER's to mark stale
//      (`HubDocumentState::canExportNativeByteExact`, docs/120 §120.4.3): the contract carries no "edited"
//      flag, so the rule is "offer driverBase only while the native path is valid".
//
//   2. O2 — MML WRITER (`encodeN64FromModel`): compile the canonical model into a NEW valid MML stream for
//      the document's ABI (`n64_seq_write.h`). Byte identity is NOT claimed for this path and must never be
//      promised to the user; its acceptance is write -> decode -> model comparison (tests/n64_write.cpp).
//      Every construct the writer cannot express is counted by class in the OutputReport, and named in the
//      diagnostics by `n64OutputReport`.
//
// ONE DRIVER OR TWO? One. The two paths are not two targets: they are the two ways to write the SAME
// document to the SAME target, chosen by whether the caller can still offer the native anchor. Registering
// two catalogue rows ("n64" and "n64-anchor") would let a caller export an EDITED document through the
// anchor id, which is exactly the byte-identity dishonesty docs/167 §167.10 forbids. So a single
// `N64OutputDriver` (id "n64", docs/167 §167.3.8's row) takes `driverBase` as an OPTIONAL native anchor:
// offered -> passthrough path, absent -> writer path. The two free functions are still public so the
// behaviour of each path is directly testable and a future UI can present "export native bytes" and
// "export re-encoded" as separate buttons without a second registry entry.
//
// WHAT THE LEAD MUST WIRE (this module deliberately does not touch those files):
//   * `driver.h` / `config/driver.h`: DONE for this round — `OutputForm::SequenceFile = 6` and
//     `config::AkaoVersion::N64Mml` are in the tree, and the two constants below name them.
//   * `builtin_outputs.cpp`: register `builtinN64OutputDriver()` (same pattern as the built-in input drivers)
//     and add the "n64" output id to the target selection/UI export route. The driver needs no bank and no
//     driver base; it writes a standalone sequence file the caller writes verbatim (the bank is the user's
//     own, docs/167 §167.10).
//
// This module is a pure function of the request: no file I/O, no UI, no globals (docs/83 §2).

#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/n64/mml_abi.h"
#include "akseq/codec/n64/n64_seq_write.h"
#include "akseq/driver/driver.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace akseq::codec::n64 {

// =============================================================================
// The identifiers and the two contract values the Lead flips when the catalogue row lands.
// =============================================================================
inline constexpr std::string_view kN64OutputDriverId = "n64";

// The catalogue value this target reports (docs/167 §167.3.8's row): `config::AkaoVersion::N64Mml`.
inline constexpr config::AkaoVersion kN64OutputVersion = config::AkaoVersion::N64Mml;
// The contract form this target reports: a complete standalone sequence file — the bytes ARE the file and the
// caller writes them verbatim, but the file is not self-contained (it plays only with the target game's own
// bank/set, docs/167 §167.10). That is `OutputForm::SequenceFile`, added for this family.
inline constexpr driver::OutputForm kN64SequenceOutputForm = driver::OutputForm::SequenceFile;

// THE SOURCE-DRIVER IDS THIS TARGET OWNS, as the string mapping used by `resolveN64OutputAbi`:
// "n64"/"n64sm64"/"sm64" -> Sm64, "n64oot"/"oot" -> Oot, "n64mm"/"mm" -> Mm. Empty is the documented
// default (Sm64, the first ABI row) and is reported in the diagnostics; any OTHER non-empty id is refused by
// name rather than silently re-encoded for the wrong ABI.
[[nodiscard]] std::optional<MmlAbiId> resolveN64OutputAbi(std::string_view sourceDriverId) noexcept;

// =============================================================================
// The report: N64WriteStats -> the contract's five counters, with every dropped class named.
// =============================================================================
//
// The mapping is stated once, here, so the export dialog's summary and the writer's own diagnostics cannot
// disagree (the it_drivers.cpp precedent). Counters never double-count an event:
//   identity     = notes + rests  (written with the model's own musical content)
//   relocated    = tempo + program + volume + expression + pan + reverb + vibrato + legato + looppairs
//                  (carried through the target's own commands)
//   converted    = tiesFolded + velocityFromExpression + bendEvents + clampedGates + clampedTempo +
//                  clampedLoopCounts  (rescaled or re-formed; the bend's ramp TIME is lost and is named in
//                  an extra diagnostic line)
//   approximated = droppedOverlappingNotes  (representable only shortened)
//   dropped      = the sum of every `dropped*` class in N64WriteStats  (each one also produces its own
//                  diagnostic sentence, so "dropped" is never a bare number)
[[nodiscard]] driver::OutputReport n64OutputReport(const N64WriteStats& stats, std::string_view abiName);

// =============================================================================
// The two export paths
// =============================================================================
//
// O1: verify `request.driverBase` as the document's native anchor and return it verbatim.
//   Refusals: empty base (UnsupportedValue); an id that is not an N64 family id (UnsupportedValue); a span
//   above the size limit, or one whose first byte is not a legal sequence-context command for the ABI
//   (UnsupportedValue from passthroughAnchor); an anchor that does not decode to a complete sequence —
//   i.e. a truncated/corrupt one — is CorruptHeader naming the decoder's reason.
//   Success: `form = kN64SequenceOutputForm`, `bytes` byte-identical to the anchor, `report.identity = 1`
//   (one object written byte-exactly) and one diagnostic sentence stating the byte count; the caller MUST
//   write the bytes verbatim.
//   NOTE the honest limit: without a recorded digest in the contract this path cannot detect a byte edit
//   that still decodes as a valid stream; `passthroughAnchor` supports an expected FNV-1a 64 digest and the
//   import records one, so a future `OutputRequest` digest field (or the caller's own staleness check) is
//   what closes that gap.
[[nodiscard]] base::Result<driver::OutputResult> encodeN64NativeAnchor(const driver::OutputRequest& request);

// O2: compile the request's sequence into a new MML stream for its ABI.
//   Refusals: null sequence; unknown non-empty source id; every named writer refusal (missing ABI row,
//   too many tracks, stream beyond the 16-bit address space).
//   Success: `form = kN64SequenceOutputForm`, bytes from the writer, report from `n64OutputReport`, and a
//   leading "target: N64 MML (<abi>)" diagnostic line followed by the writer's deterministic diagnostics.
//   `request.programMap` is applied to the model's program-change operand before writing (a mapped-import
//   document must export the programs the song actually plays, the SNES writers' rule).
[[nodiscard]] base::Result<driver::OutputResult> encodeN64FromModel(const driver::OutputRequest& request);

// =============================================================================
// The registered driver
// =============================================================================
//
// The single id the catalogue row and the registry use. `wantsDriverBase()` is FALSE because the writer path
// needs no base and the anchor is OPTIONAL (offered only while the native path is valid); `allocation()` is
// `OneToOne` (the model's tracks are channels, docs/167 §167.3.8's row); `canEncode` answers "could either
// path encode this request" without encoding anything.
class N64OutputDriver final : public driver::OutputDriver {
 public:
  [[nodiscard]] std::string_view id() const noexcept override { return kN64OutputDriverId; }
  [[nodiscard]] config::AkaoVersion version() const noexcept override { return kN64OutputVersion; }
  [[nodiscard]] config::ChannelAllocation allocation() const noexcept override {
    return config::ChannelAllocation::LowestPriority;
  }
  // Optional, not required: an absent base means the caller wants a re-encode.
  [[nodiscard]] bool wantsDriverBase() const noexcept override { return false; }
  [[nodiscard]] bool canEncode(const driver::OutputRequest& request) const noexcept override;
  [[nodiscard]] base::Result<driver::OutputResult> encode(
      const driver::OutputRequest& request) const override;
};

// The built-in instance for `builtin_outputs.cpp` (the builtinItOutputDriver pattern). Never null; static
// storage for the process lifetime.
[[nodiscard]] const driver::OutputDriver* builtinN64OutputDriver() noexcept;

}  // namespace akseq::codec::n64
