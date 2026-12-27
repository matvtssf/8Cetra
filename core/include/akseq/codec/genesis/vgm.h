#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::genesis {

// The subset of the VGM 1.71 header the Genesis family needs.  Offsets and
// clocks are kept in the file's own units; the importer turns samples into
// ticks rather than storing seconds in the model.
struct VgmHeader {
  std::uint32_t version = 0;
  std::uint32_t totalSamples = 0;
  std::uint32_t loopOffset = 0;   // absolute file offset, 0 = no loop
  std::uint32_t loopSamples = 0;
  std::uint32_t sn76489Clock = 0;
  std::uint32_t ym2612Clock = 0;
  std::uint32_t rf5c164Clock = 0;
  std::uint32_t pwmClock = 0;
  std::uint8_t sn76489Feedback = 0;
  std::uint8_t sn76489ShiftWidth = 16;
  std::uint8_t sn76489Flags = 0;
  bool isYm2612Dac = false;

  [[nodiscard]] bool hasYm2612() const noexcept { return ym2612Clock != 0; }
  [[nodiscard]] bool hasSn76489() const noexcept { return sn76489Clock != 0; }
  [[nodiscard]] bool hasRf5c164() const noexcept { return rf5c164Clock != 0; }
  [[nodiscard]] bool hasPwm() const noexcept { return pwmClock != 0; }
};

enum class VgmWriteKind : std::uint8_t {
  Ym2612 = 0,          // a register write (port 0/1), including 0x2A DAC data
  Sn76489 = 1,         // one PSG byte
  Rf5c164Register = 2, // 0xB1
  Rf5c164Memory = 3,   // 0xC2 or 0x68 (bytes holds the payload)
  PwmRegister = 4,     // 0xB2: port=register, value=12-bit value
};

struct VgmWrite {
  std::uint64_t sample = 0;  // absolute 44.1 kHz sample position at dispatch
  VgmWriteKind kind = VgmWriteKind::Ym2612;
  std::uint8_t port = 0;
  std::uint8_t reg = 0;
  std::uint16_t value = 0;    // 12-bit PWM value, or byte value
  std::uint16_t address = 0;  // RF5C164 memory offset
  std::vector<std::uint8_t> bytes;  // RF5C164 memory write payload
};

// DAC stream control commands (VGM commands 0x90..0x95).  Kept in file order
// so the importer can follow PWM streams without the parser interpreting the
// chip-specific meaning.
struct VgmStreamCommand {
  std::uint64_t sample = 0;
  std::uint8_t command = 0;
  std::array<std::uint8_t, 10> data{};
  std::uint8_t size = 0;
};

struct VgmPcmBlock {
  std::uint8_t type = 0;       // base data type 0/1/2/3
  std::uint32_t offset = 0;    // bank offset
  std::uint32_t size = 0;
};

struct VgmFile {
  VgmHeader header;
  std::array<std::vector<std::uint8_t>, 4> banks;  // YM2612 DAC, RF5C68, RF5C164, PWM
  std::vector<VgmPcmBlock> blocks;
  std::vector<VgmWrite> writes;
  std::vector<VgmStreamCommand> streamCommands;
  std::vector<std::string> diagnostics;

  [[nodiscard]] std::uint32_t loopStartTick() const noexcept { return 0; }  // unused sentinel
};

// Accepts raw VGM or gzip-compressed VGZ bytes.  The result is deterministic
// and pure: the same bytes always produce the same flattened write list.
[[nodiscard]] std::optional<VgmFile> parseVgm(std::span<const std::uint8_t> bytes,
                                              std::string* error = nullptr);

// Gzip decompressor exposed for the driver's canRead and for tests.  Rejects
// non-gzip input, bad streams and output over 512 MiB.
[[nodiscard]] std::optional<std::vector<std::uint8_t>> decompressVgmIfNeeded(
    std::span<const std::uint8_t> bytes, std::string* error = nullptr);

}  // namespace akseq::codec::genesis
