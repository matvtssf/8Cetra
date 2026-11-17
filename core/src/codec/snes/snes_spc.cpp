// Akao Sequencer — the .spc snapshot value type and the SNES output-driver entry point.
//
// See `akseq/codec/snes/snes_spc.h` for the design (follow the user's unedited driver; replace the
// song's bytes only). This file is deliberately small: the container and the dispatch live here, and the
// per-driver encoders live in `ff4_spc_encode.cpp`, `ff5_spc_encode.cpp`, `ff6_spc_encode.cpp` (the
// shared variant-aware V4 writer that also serves `ct`/`rd`) and `rd_spc_encode.cpp` (the `rd` entry
// point and its RD base probe), so each can be reviewed against its own reference document.
#include "akseq/codec/snes/snes_spc.h"

#include "akseq/codec/snes/akao_snes_v1.h"  // kSpc* layout constants and loadSpc's rules

#include <algorithm>
#include <cstring>
#include <string>

namespace akseq::codec::snes {
namespace {

// The layout, taken from `akao_snes_v1.h` rather than typed again: these constants are what `loadSpc`
// validates, and a writer that disagreed with the reader by one byte would produce a file the project
// itself could not load.
static_assert(kSpcAramOffset == 0x100, "the .spc header is 0x100 bytes");
static_assert(kSpcAramSize == 0x10000, "the SPC700 has 64 KiB of ARAM");
static_assert(kSpcDspOffset == kSpcAramOffset + kSpcAramSize, "DSP registers follow ARAM");
static_assert(kSpcDspSize == 0x80, "the S-DSP register file is 128 bytes");
static_assert(kSpcSnapshotSize == kSpcDspOffset + kSpcDspSize, "the snapshot is exactly header+ARAM+DSP");
// The ID666 song title, from the reader's own layout constants: PCs at 0x25, title at 0x2E. A real FF4
// fixture confirms both (`FF4SNES/01 The Prelude.spc`: PC = 0x10ED, "The Prelude" at 0x2E).
static_assert(kSpcTitleOffset == 0x2E, "the reader expects the ID666 title at 0x2E");
static_assert(kSpcTitleSize == 32, "the ID666 song title is 32 bytes");

constexpr std::size_t kPcOffset = 0x25;
constexpr std::size_t kRegAOffset = 0x27;
constexpr std::size_t kRegXOffset = 0x28;
constexpr std::size_t kRegYOffset = 0x29;
constexpr std::size_t kRegPOffset = 0x2A;
constexpr std::size_t kRegSpOffset = 0x2B;
constexpr std::size_t kGameTitleOffset = 0x4E;
constexpr std::size_t kGameTitleSize = 32;

// The signature `loadSpc` checks, and the bytes a real dump carries at 0x22/0x23. Only the signature is
// load-bearing; the rest is what a file an emulator also accepts looks like, so a written file says what
// it is in the same way a dump does.
constexpr char kSignature[] = "SNES-SPC700 Sound File Data";

}  // namespace

// --- SpcSnapshot ------------------------------------------------------------------------------------

base::Result<SpcSnapshot> SpcSnapshot::fromBytes(std::span<const std::uint8_t> bytes) {
  if (bytes.size() < kSpcSnapshotSize) {
    return {SpcSnapshot{}, base::Error{base::Code::TooSmall,
                                       "a .spc needs " + std::to_string(kSpcSnapshotSize) +
                                           " byte(s); this file has " + std::to_string(bytes.size())}};
  }
  if (std::memcmp(bytes.data(), kSignature, sizeof(kSignature) - 1) != 0) {
    return {SpcSnapshot{}, base::Error{base::Code::BadSignature,
                                       "not an SPC snapshot: the signature is missing"}};
  }
  SpcSnapshot snapshot;
  std::memcpy(snapshot.bytes_.data(), bytes.data(), kSpcSnapshotSize);
  return {std::move(snapshot), {}};
}

std::span<std::uint8_t> SpcSnapshot::aram() noexcept {
  if (bytes_.size() < kSpcSnapshotSize) return {};
  return {bytes_.data() + kSpcAramOffset, kSpcAramSize};
}
std::span<const std::uint8_t> SpcSnapshot::aram() const noexcept {
  if (bytes_.size() < kSpcSnapshotSize) return {};
  return {bytes_.data() + kSpcAramOffset, kSpcAramSize};
}
std::span<std::uint8_t> SpcSnapshot::dsp() noexcept {
  if (bytes_.size() < kSpcSnapshotSize) return {};
  return {bytes_.data() + kSpcDspOffset, kSpcDspSize};
}
std::span<const std::uint8_t> SpcSnapshot::dsp() const noexcept {
  if (bytes_.size() < kSpcSnapshotSize) return {};
  return {bytes_.data() + kSpcDspOffset, kSpcDspSize};
}

std::uint16_t SpcSnapshot::pc() const noexcept {
  if (bytes_.size() < kSpcSnapshotSize) return 0;
  return static_cast<std::uint16_t>(bytes_[kPcOffset] | (bytes_[kPcOffset + 1] << 8));
}
void SpcSnapshot::setPc(std::uint16_t pc) noexcept {
  if (bytes_.size() < kSpcSnapshotSize) bytes_.assign(kSpcSnapshotSize, 0);
  bytes_[kPcOffset] = static_cast<std::uint8_t>(pc & 0xFF);
  bytes_[kPcOffset + 1] = static_cast<std::uint8_t>(pc >> 8);
}
void SpcSnapshot::setRegisters(std::uint8_t a, std::uint8_t x, std::uint8_t y, std::uint8_t p,
                               std::uint8_t sp) noexcept {
  if (bytes_.size() < kSpcSnapshotSize) bytes_.assign(kSpcSnapshotSize, 0);
  bytes_[kRegAOffset] = a;
  bytes_[kRegXOffset] = x;
  bytes_[kRegYOffset] = y;
  bytes_[kRegPOffset] = p;
  bytes_[kRegSpOffset] = sp;
}

std::string SpcSnapshot::title() const {
  if (bytes_.size() < kSpcSnapshotSize) return {};
  const char* text = reinterpret_cast<const char*>(bytes_.data() + kSpcTitleOffset);
  std::size_t length = 0;
  while (length < kSpcTitleSize && text[length] != '\0') ++length;
  return std::string(text, length);
}

void SpcSnapshot::setTitle(std::string_view title) {
  if (bytes_.size() < kSpcSnapshotSize) bytes_.assign(kSpcSnapshotSize, 0);
  std::uint8_t* field = bytes_.data() + kSpcTitleOffset;
  std::memset(field, 0, kSpcTitleSize);
  const std::size_t count = std::min(title.size(), kSpcTitleSize - 1);  // keep room for a NUL
  std::memcpy(field, title.data(), count);
}

std::uint8_t SpcSnapshot::readAram(std::uint16_t address) const noexcept {
  if (bytes_.size() < kSpcSnapshotSize) return 0;
  return bytes_[kSpcAramOffset + address];
}
void SpcSnapshot::writeAram(std::uint16_t address, std::uint8_t value) noexcept {
  if (bytes_.size() < kSpcSnapshotSize) bytes_.assign(kSpcSnapshotSize, 0);
  bytes_[kSpcAramOffset + address] = value;
}
void SpcSnapshot::writeAramWord(std::uint16_t address, std::uint16_t value) noexcept {
  writeAram(address, static_cast<std::uint8_t>(value & 0xFF));
  writeAram(static_cast<std::uint16_t>(address + 1), static_cast<std::uint8_t>(value >> 8));
}

bool SpcSnapshot::writeAramBlock(std::uint16_t address, std::span<const std::uint8_t> block) noexcept {
  const std::size_t start = address;
  if (start + block.size() > kSpcAramSize) return false;
  if (bytes_.size() < kSpcSnapshotSize) bytes_.assign(kSpcSnapshotSize, 0);
  std::memcpy(bytes_.data() + kSpcAramOffset + start, block.data(), block.size());
  return true;
}

void SpcSnapshot::setDsp(std::uint8_t reg, std::uint8_t value) noexcept {
  if (bytes_.size() < kSpcSnapshotSize) bytes_.assign(kSpcSnapshotSize, 0);
  bytes_[kSpcDspOffset + (reg & 0x7F)] = value;
}
std::uint8_t SpcSnapshot::dspReg(std::uint8_t reg) const noexcept {
  if (bytes_.size() < kSpcSnapshotSize) return 0;
  return bytes_[kSpcDspOffset + (reg & 0x7F)];
}

std::vector<std::uint8_t> SpcSnapshot::toBytes() const {
  // The ID666 game title field is copied by the base and left alone; the only field this writer owns is
  // the song title. A file with no game title is normal and loads fine.
  std::vector<std::uint8_t> out(kSpcSnapshotSize, 0);
  if (bytes_.size() >= kSpcSnapshotSize) {
    std::memcpy(out.data(), bytes_.data(), kSpcSnapshotSize);
  }
  return out;
}

// --- shared report wording ---------------------------------------------------------------------------

std::string droppedTracksLine(int dropped) {
  if (dropped <= 0) return {};
  return std::to_string(dropped) +
         " track(s) dropped: the SNES S-DSP has eight voices and this song has more.";
}

std::string droppedEventsLine(int dropped) {
  if (dropped <= 0) return {};
  return std::to_string(dropped) +
         " event(s) dropped: the target driver has no command that can carry them (named per class "
         "above).";
}

// --- the dispatch ------------------------------------------------------------------------------------

base::Result<SpcExportResult> exportSnesSpc(std::string_view driverId,
                                            const codec::akao::Sequence& sequence,
                                            std::span<const std::uint8_t> baseSpc,
                                            const SpcExportOptions& options) {
  if (baseSpc.empty()) {
    return {SpcExportResult{},
            base::Error{base::Code::LibMissing,
                        std::string("the ") + std::string(driverId) +
                            " output driver follows the user's own unedited snapshot: no .spc base was "
                            "supplied (the loaded song, or a file the user chose, is the driver)"}};
  }
  auto base = SpcSnapshot::fromBytes(baseSpc);
  if (!base.ok()) return {SpcExportResult{}, base.error};

  if (driverId == "ff4") return exportFf4Spc(sequence, base.value, options);
  if (driverId == "ff5") return exportFf5Spc(sequence, base.value, options);
  if (driverId == "ff6") return exportFf6Spc(sequence, base.value, options);
  // CHRONO TRIGGER'S DRIVER IS THE SAME V4 WRITER, PARAMETERISED BY THE BASE'S VARIANT. The `ct` id is a
  // distinct OUTPUT target (so a CT song defaults to its own driver and the Song List names it), but the
  // encoder is the variant-aware `exportFf6Spc`: it probes this base and selects CT's command lengths, its
  // `$0C08` song-reload start path and its start flags. A `ct` export therefore runs CT's unmodified driver.
  // THE VARIANT IS REQUIRED HERE: a base that is not CT's own snapshot would silently boot another game's
  // driver and misread CT's `$F9-$FD`, so the writer refuses it by name instead.
  if (driverId == "ct") {
    SpcExportOptions ctOptions = options;
    ctOptions.requireVariant = true;
    ctOptions.expectedVariant = Ff6Variant::ChronoTrigger;
    return exportFf6Spc(sequence, base.value, ctOptions);
  }
  // RADICAL DREAMERS IS THE FIFTH SNES WRITER, the same ct-shaped route with its own base identity:
  // `exportRdSpc` (rd_spc_encode.cpp) structurally validates the base as RD's V4-BSGAME snapshot, binds
  // the shared V4 encoder to `Ff6Variant::BsGame` and appends the RD-specific report lines. The
  // variant guard is inside that entry point because the RD capacity/probe facts live beside it.
  if (driverId == "rd") return exportRdSpc(sequence, base.value, options);
  return {SpcExportResult{},
          base::Error{base::Code::UnsupportedValue,
                      "no SPC encoder for output driver '" + std::string(driverId) + "'"}};
}

}  // namespace akseq::codec::snes
