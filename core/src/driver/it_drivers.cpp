// Akao Sequencer — the Impulse Tracker (.it) driver adapters. See it_drivers.h for why this is one file.
//
// THE INPUT SIDE is the plugin contract's ordinary shape: `canRead` is the container's structural
// predicate, `read` calls `codec::it::importIt` and copies the result into `ImportedSong`. The two model
// extensions the user asked for (docs/138 requirements 6 and 7) travel through `ImportedSong`'s
// `instrumentModel` and `velocities` fields, which is why the adapter needs no shell special case to
// carry them: whoever reads the driver result sees the instrument list and the velocity table.
//
// THE OUTPUT SIDE is the first driver in this build whose bytes ARE the file (`OutputForm::ModuleFile`).
// The shell writes them verbatim, exactly as it already does for a `.spc` (`SpcSnapshot`); put through
// `writePsf` they are refused by name, because a module is not a PSF container.
//
// WHAT THE OUTPUT ADAPTER IS RESPONSIBLE FOR: turning `ExportReport` (the codec's own accounting) into
// `OutputReport` (the plugin contract's five numbers + diagnostics). The mapping is stated in
// `encode()` rather than left to the shell, so the export dialog's sentence and the driver's diagnostics
// cannot disagree about what a conversion lost.

#include "it_drivers.h"

#include "akseq/codec/it/it_import.h"
#include "akseq/codec/it/it_module.h"
#include "akseq/codec/it/it_write.h"
#include "akseq/driver/driver.h"

#include <cstdint>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace akseq::driver {
namespace {

namespace it = akseq::codec::it;

// ---- THE INPUT DRIVER -----------------------------------------------------------------------------
class ItInputDriver final : public InputDriver {
 public:
  [[nodiscard]] std::string_view id() const noexcept override { return "it"; }
  [[nodiscard]] config::AkaoVersion version() const noexcept override {
    return config::AkaoVersion::ImpulseTracker;
  }
  // A standalone module: no container, no overlay, no library. `canRead` is asked only for this kind,
  // so an `.it` can never shadow a PSF/SPC/ROM family (and those can never be read as a module).
  [[nodiscard]] InputKind kind() const noexcept override { return InputKind::ModuleFile; }

  [[nodiscard]] bool canRead(const InputBytes& bytes) const noexcept override {
    if (bytes.kind != InputKind::ModuleFile) return false;
    return it::looksLikeItFile(bytes.image);
  }

  [[nodiscard]] base::Result<ImportedSong> read(const InputBytes& bytes,
                                                const ImportOptions& options) const override {
    ImportedSong song;
    if (bytes.kind != InputKind::ModuleFile) {
      return {.value = std::move(song),
              .error = {base::Code::UnsupportedValue, "the it driver reads a standalone module file"}};
    }
    // THE CONTAINER FIRST, THEN THE IMPORT. `readItFile` fails only for bytes that are not a walkable IT
    // module at all; a malformed-but-readable file lands in `Module::diagnostics` and still imports.
    auto module = it::readItFile(bytes.image);
    if (!module.ok()) return {.value = std::move(song), .error = module.error};

    it::ItImportOptions importOptions;
    // The user's model ceiling and the behaviours the import exposes. The options struct owns the
    // defaults; this adapter passes through the one number the model's own ceiling fixes.
    importOptions.maxModelTracks = codec::akao::kMaxModelTracks;
    (void)options.mergeEmptyTracks;  // IT has no empty-track merge: every sounding channel is a real track
    (void)options.maxSeconds;        // and no length tag exists to clamp a module's orders by
    auto imported = it::importIt(module.value, importOptions);
    if (!imported.ok()) return {.value = std::move(song), .error = imported.error};

    song.sequence = std::move(imported.value.sequence);
    song.bank = std::move(imported.value.bank);
    song.instrumentModel = std::move(imported.value.instrumentModel);
    song.velocities = std::move(imported.value.velocities);
    song.versionText = std::move(imported.value.versionText);
    song.songName = std::move(imported.value.songName);
    song.bankLabel = imported.value.bankLabel.empty()
                         ? ("Impulse Tracker sample bank (" +
                            std::to_string(song.bank.articulationCount()) + " articulation" +
                            (song.bank.articulationCount() == 1 ? "" : "s") + ")")
                         : std::move(imported.value.bankLabel);
    song.sourceDriverId = std::string(id());
    // THE PARSER'S DIAGNOSTICS FIRST, THEN THE IMPORT'S: the order is the order they were found in, and
    // the import's own list already names every dropped effect class in its deterministic order.
    song.report = module.value.diagnostics;
    song.report.insert(song.report.end(), imported.value.diagnostics.begin(),
                       imported.value.diagnostics.end());
    return {.value = std::move(song), .error = {}};
  }
};

// ---- THE OUTPUT DRIVER ----------------------------------------------------------------------------
class ItOutputDriver final : public OutputDriver {
 public:
  [[nodiscard]] std::string_view id() const noexcept override { return "it"; }
  [[nodiscard]] config::AkaoVersion version() const noexcept override {
    return config::AkaoVersion::ImpulseTracker;
  }
  // 64 tracks written over the emulated hardware's voices: the same dynamic-allocation answer the PS2
  // rows give, and the reason the `it` registry row publishes LowestPriority.
  [[nodiscard]] config::ChannelAllocation allocation() const noexcept override {
    return config::ChannelAllocation::LowestPriority;
  }
  // A module is self-contained; it needs no driver base (unlike an FF8 MiniPSF or an SPC snapshot).
  [[nodiscard]] bool wantsDriverBase() const noexcept override { return false; }

  [[nodiscard]] bool canEncode(const OutputRequest& request) const noexcept override {
    if (request.sequence == nullptr) return false;
    // The sample bank IS the module's sample section: without it there is nothing to write into it.
    if (request.bank == nullptr) return false;
    return true;
  }

  [[nodiscard]] base::Result<OutputResult> encode(const OutputRequest& request) const override {
    OutputResult result;
    result.form = OutputForm::ModuleFile;
    if (!canEncode(request)) {
      return {.value = std::move(result),
              .error = {base::Code::UnsupportedValue,
                        "the it writer needs a sequence and the song's sample bank"}};
    }
    it::WriteOptions options;
    // THE N64 FAMILY STATS ITS CUTOFF AS A KEY-TRACKED OFFSET, NOT A TRACKER VALUE (docs/220 §6d). Conker
    // BFD's compact-sequence driver is the family's only filter source: `n_cspctrl.c` computes
    // `440 * 2^((key - keyBase + CC34 - 64)/12)` Hz from the note's own key, while IT's `Zxx` is absolute.
    // The model carries both through `0xE1`, so the driver tells the writer which unit this document holds.
    options.filterCutoffKeyTracked = request.sourceDriverId == "n64";
    // The title a module carries is its own song name: the caller's resolved title is the only name the
    // model has, and an empty one keeps the writer's stable default rather than writing an empty 26 bytes.
    if (!request.title.empty()) options.songName = request.title;
    it::ExportReport report;
    auto exported = it::exportItFile(*request.sequence, *request.bank, request.instrumentModel,
                                     request.velocities, options, &report, request.hub);
    if (!exported.ok()) return {.value = std::move(result), .error = exported.error};

    result.bytes = std::move(exported.value);
    // THE LEDGER. The codec's report is more detailed than the contract's five numbers; the contract's
    // numbers are filled from it so the export dialog's sentence is a summary of the SAME accounting:
    //   * identity    - cells written with the same effect/operand class the model held (notes + offs +
    //                   volume/pan/effect cells that needed no unit conversion);
    //   * converted   - cells whose units or form changed (Txx from the model's period law, Axx speed);
    //   * approximated- the quantisation (events moved to the nearest row) and a rounded tempo;
    //   * dropped     - nothing is silently dropped: every class the writer cannot carry arrives in the
    //                   report's diagnostics, and `dropped` counts those diagnostic LINES that say so
    //                   (the writer's own convention: one line per class).
    // Detailed English sentences stay in `diagnostics`, which is what the dialog shows.
    result.report.identity = static_cast<int>(report.noteCells + report.noteOffCells);
    result.report.converted = report.tempoChanges;
    result.report.approximated = (report.quantiseErrorTicks > 0 ? 1 : 0) +
                                 (report.tickScale > 1 ? 1 : 0);
    result.report.dropped = static_cast<int>(report.diagnostics.size());
    result.report.diagnostics = std::move(report.diagnostics);
    return {.value = std::move(result), .error = {}};
  }
};

const ItInputDriver kItInput;
const ItOutputDriver kItOutput;

}  // namespace

const InputDriver* builtinItInputDriver() noexcept { return &kItInput; }
const OutputDriver* builtinItOutputDriver() noexcept { return &kItOutput; }

}  // namespace akseq::driver
