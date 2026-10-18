// Akao Sequencer — the built-in INPUT drivers (FF7 native, FF8 V3_1, FF9 V3_2).
//
// Each adapter is a thin translation of an existing, already-tested importer into the plugin contract:
// the point of this file is the INTERFACE, not new decoding. A third-party input driver can be written
// against the same contract with no access to this file (docs/84).
#include "akseq/driver/registry.h"

#include "akseq/codec/akao/akao_ff8_import.h"
#include "akseq/codec/akao/akao_ff9_import.h"

namespace akseq::driver {
namespace {

// ---- FF7 (VERSION_1_0) -------------------------------------------------------------------------
//
// FF7 has no imported sample bank: its samples travel in the host image the PSF was flattened from,
// so an FF7 session plays through the host bank it already carries. The adapter therefore produces an
// empty bank and a label that says so, instead of inventing one from the host image (the host image is
// not an import input; it belongs to the session).
class Ff7InputDriver final : public InputDriver {
 public:
  [[nodiscard]] std::string_view id() const noexcept override { return "ff7"; }
  [[nodiscard]] config::AkaoVersion version() const noexcept override {
    return config::AkaoVersion::V1_0;
  }
  [[nodiscard]] InputKind kind() const noexcept override { return InputKind::PsfImage; }

  [[nodiscard]] bool canRead(const InputBytes& bytes) const noexcept override {
    if (bytes.kind != InputKind::PsfImage || bytes.image.size() < 0x20) return false;
    if (codec::akao::looksLikeFf8Image(bytes.image) || codec::akao::looksLikeFf9Image(bytes.image)) {
      return false;
    }
    // The FF7 test is the decoder's own: a V1_0 header at a plausible offset with a walkable track
    // table. It is the most expensive predicate of the three, which is why it runs last.
    return codec::akao::decode(bytes.image, bytes.loadVma).ok();
  }

  [[nodiscard]] base::Result<ImportedSong> read(const InputBytes& bytes,
                                                const ImportOptions&) const override {
    ImportedSong song;
    auto decoded = codec::akao::decode(bytes.image, bytes.loadVma);
    if (!decoded.ok()) return {.value = std::move(song), .error = decoded.error};
    song.sequence = std::move(decoded.value);
    song.bankLabel = "FF7 host image bank";
    song.sourceDriverId = std::string(id());
    song.report = song.sequence.diagnostics;
    return {.value = std::move(song), .error = {}};
  }
};

// ---- FF8 (VERSION_3_1) -------------------------------------------------------------------------
class Ff8InputDriver final : public InputDriver {
 public:
  [[nodiscard]] std::string_view id() const noexcept override { return "ff8"; }
  [[nodiscard]] config::AkaoVersion version() const noexcept override {
    return config::AkaoVersion::V3_1;
  }
  [[nodiscard]] InputKind kind() const noexcept override { return InputKind::PsfImage; }

  [[nodiscard]] bool canRead(const InputBytes& bytes) const noexcept override {
    return bytes.kind == InputKind::PsfImage && codec::akao::looksLikeFf8Image(bytes.image);
  }

  [[nodiscard]] base::Result<ImportedSong> read(const InputBytes& bytes,
                                                const ImportOptions& options) const override {
    codec::akao::Ff8ImportOptions importOptions;
    importOptions.mergeEmptyTracks = options.mergeEmptyTracks;
    // FF8's importer has no length clamp: its execution-order walk does not overrun the tag the way
    // FF9's does (docs/76 Section 5 measured only FF9), so the option is unused on this path.
    (void)options.maxSeconds;
    auto imported = codec::akao::importFf8(bytes.image, bytes.loadVma, importOptions);
    ImportedSong song;
    if (!imported.ok()) return {.value = std::move(song), .error = imported.error};
    song.sequence = std::move(imported.value.sequence);
    song.bank = std::move(imported.value.bank);
    song.bankLabel = "FF8 sample bank";
    song.sourceDriverId = std::string(id());
    song.report = song.sequence.diagnostics;
    return {.value = std::move(song), .error = {}};
  }
};

// ---- FF9 (VERSION_3_2) -------------------------------------------------------------------------
class Ff9InputDriver final : public InputDriver {
 public:
  [[nodiscard]] std::string_view id() const noexcept override { return "ff9"; }
  [[nodiscard]] config::AkaoVersion version() const noexcept override {
    return config::AkaoVersion::V3_2;
  }
  [[nodiscard]] InputKind kind() const noexcept override { return InputKind::PsfImage; }

  [[nodiscard]] bool canRead(const InputBytes& bytes) const noexcept override {
    return bytes.kind == InputKind::PsfImage && codec::akao::looksLikeFf9Image(bytes.image);
  }

  [[nodiscard]] base::Result<ImportedSong> read(const InputBytes& bytes,
                                                const ImportOptions& options) const override {
    codec::akao::Ff9ImportOptions importOptions;
    importOptions.mergeEmptyTracks = options.mergeEmptyTracks;
    importOptions.maxSeconds = options.maxSeconds;
    auto imported = codec::akao::importFf9(bytes.image, bytes.loadVma, importOptions);
    ImportedSong song;
    if (!imported.ok()) return {.value = std::move(song), .error = imported.error};
    song.sequence = std::move(imported.value.sequence);
    song.bank = std::move(imported.value.bank);
    song.bankLabel = "FF9 sample bank";
    song.sourceDriverId = std::string(id());
    song.report = song.sequence.diagnostics;
    return {.value = std::move(song), .error = {}};
  }
};

const Ff7InputDriver kFf7;
const Ff8InputDriver kFf8;
const Ff9InputDriver kFf9;

}  // namespace

std::span<const InputDriver* const> builtinInputDrivers() noexcept {
  // Order is detection order: structural PSF predicates before the FF7 decoder's general one, so the
  // FF7 predicate is never able to claim an FF8/FF9 image (it would be a wrong import, not a slow one).
  static const InputDriver* const kInputs[] = {&kFf8, &kFf9, &kFf7};
  return kInputs;
}

}  // namespace akseq::driver
