// Akao Sequencer — the MEASURED capability of a VERSION_3_2 (FF9) driver base.
//
// WHY THIS EXISTS. An FF9 PSF document is pruned to the code paths and data its own song uses
// (docs/79 §79.14, docs/70 §2.1). That pruning bites a converted song in two ways, both measured on the
// real driver this round (docs/109 §7):
//
//   * a COMMAND whose live length-table entry is zero in that document cannot be consumed by its own
//     decoder (docs/70 §2.1: `0xA0..0xEF` with entry 0 has no dispatch slot below 0xC9), so the stream
//     desynchronises after it. Some handlers are absent for the same reason;
//   * an LFO FORM whose waveform data the document never reads renders FLAT (or near-flat) even though
//     `B4`/`B8` are accepted - measured: 119 renders only shape 6, 118 only 4, 105 only 5 (and 105's
//     copy comes out at ~1 register unit), 416's unpruned image renders most. FF9 also has EIGHT LFO
//     forms, not FF7's sixteen: ids 8..15 alias 0..7 (measured, docs/109 §2).
//
// So exporting a converted FF7-vocabulary song over an arbitrary FF9 base can silently produce a file
// whose vibrato is inaudible. This module holds the per-document answer measured on the real driver
// (generated table, `akako_v3_capability_table.inc`), reads the base's own pruned length table, and
// applies a named rule in `applyDriverCapabilities`:
//
//   1. a model LFO form is TRANSLATED to a base form id of the same measured waveform class; when the
//      exact id already renders a waveform the byte is left alone; when the base has no form of that
//      class the modulator family is DROPPED with a named diagnostic (never written as a silent byte);
//   2. a non-modulator command the base cannot execute (`A4` pitch slide, `CC`/`CD` slur, `AD`/`B1`/`B2`/
//      `B7`/`BB` ADSR setters, `A3` volume) REFUSES the export, naming the command and the base and
//      suggesting a corpus document that carries it, instead of writing a byte the base ignores;
//   3. a base that is not in the measured table is left byte-identical with a named warning, except that
//      its own live length table is used to refuse commands that would desynchronise it.
//
// The rule is applied only when a caller passes `V3EncodeOptions::driverCapabilities`; a null pointer
// (the default, and what every writer test uses) keeps the writer byte-for-byte as it was, so the Empty
// instrument-set guarantee and the existing export bytes are untouched.
#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/akao/akao_seq.h"

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::akao {

// The base text the capability scanner needs: the driver prefix of an FF9 document.
inline constexpr std::size_t kV3BaseTextBytes = 0xF0000;
// Text offset of the pruned live command-length table (docs/70 §2, VMA 0x8006F374).
inline constexpr std::size_t kV3LengthTableOffset = 0x5F374;

enum class V3Capability : std::uint8_t {
  Unknown = 0,  // the base is not in the measured table
  Absent = 1,   // measured: the base does not render/execute it
  Live = 2,     // measured: the base renders/executes it
};

// The command families a converted sequence can carry that a base may not execute.
enum class V3CapabilityFamily : std::uint8_t {
  PitchSlide = 0,  // 0xA4
  Vibrato = 1,     // B4/B5/B6
  Tremolo = 2,     // B8/B9/BA
  PanLfo = 3,      // BC/BD/BE
  Slur = 4,        // CC/CD
  AdsrAttack = 5,  // AD
  AdsrSustainRate = 6,  // B1
  AdsrReleaseRate = 7,  // B2
  AdsrAttackMode = 8,   // B7
  AdsrSustainMode = 9,  // BB
  Volume = 10,          // A3
  Count = 11,
};
inline constexpr std::size_t kV3CapabilityFamilyCount =
    static_cast<std::size_t>(V3CapabilityFamily::Count);

// FF9 has eight LFO form ids; ids 8..15 are aliases of 0..7 (measured, docs/109 §2).
inline constexpr int kV3BaseFormCount = 8;

// The measured waveform class of a form. Distinguishing sine from triangle is not possible at the
// FF9 driver's 4-samples-per-sub-cycle resolution, so both are `Smooth` (docs/109 §2.1).
enum class V3FormClass : std::uint8_t {
  Square = 0,
  SquareRamp = 1,
  Smooth = 2,
  SmoothRamp = 3,
  Noise = 4,
};

// The class of a MODEL (FF7/FF8 vocabular) form id, from docs/82 §1.2's measured table.
[[nodiscard]] V3FormClass modelFormClass(int modelFormId) noexcept;
// The class of an FF9 base form id, from the same-key measurement on the unpruned 416 image (docs/109).
[[nodiscard]] V3FormClass baseFormClass(int baseFormId) noexcept;

// One row of the measured capability table (generated from the real-driver probes).
struct V3MeasuredBase {
  std::uint32_t fingerprint = 0;  // CRC-32 of the first kV3BaseTextBytes bytes of the document's text
  std::string documentName;
  std::array<V3Capability, kV3CapabilityFamilyCount> families{};
  std::array<bool, kV3BaseFormCount> usableForms{};
};

// The measured corpus table (108 documents, docs/109 §7).
[[nodiscard]] std::span<const V3MeasuredBase> measuredV3Bases() noexcept;

// The base's own pruned command-length table (docs/70 §2.1). A `0xA0..0xC8` command with a zero entry
// cannot be consumed by that document's decoder; `0xC9..0xFE` are dispatched regardless.
struct V3BaseScan {
  bool plausible = false;
  std::array<std::uint8_t, 96> lengths{};  // indexed by opcode - 0xA0
  [[nodiscard]] bool consumes(int opcode) const noexcept;
};

// The capability rule's view of one base prefix.
struct V3DriverCapabilities {
  bool known = false;  // false: not in the measured corpus table
  std::string documentName;
  std::array<V3Capability, kV3CapabilityFamilyCount> families{};
  std::array<bool, kV3BaseFormCount> usableForms{};
  V3BaseScan scan;  // the prefix's own live length table, used for the data-driven refusals
  [[nodiscard]] V3Capability family(V3CapabilityFamily f) const noexcept;
  // Handles the 8..15 alias.
  [[nodiscard]] bool formUsable(int formId) const noexcept;
};

[[nodiscard]] V3BaseScan scanV3Base(std::span<const std::uint8_t> baseText) noexcept;
[[nodiscard]] V3DriverCapabilities capabilitiesOfBase(std::span<const std::uint8_t> baseText) noexcept;

// What the capability pass did to a mapped sequence.
struct V3CapabilityReport {
  int translatedForms = 0;
  int droppedModulatorEvents = 0;
  bool refused = false;
  std::string refusal;
  std::vector<std::string> diagnostics;
  [[nodiscard]] bool anyAdjustment() const noexcept {
    return translatedForms != 0 || droppedModulatorEvents != 0 || refused;
  }
};

// Apply the measured base rule to a mapped sequence. On refusal the Result carries `UnsupportedValue`
// with the same text as `report.refusal`.
[[nodiscard]] base::Result<Sequence> applyDriverCapabilities(const Sequence& sequence,
                                                       const V3DriverCapabilities& capabilities,
                                                       V3CapabilityReport& report);

// A corpus document measured to execute `family`, for a refusal's "use a base that carries it" hint.
[[nodiscard]] std::string suggestedBaseFor(V3CapabilityFamily family,
                                           std::string_view avoidDocument = {});

}  // namespace akseq::codec::akao
