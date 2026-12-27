#include "akseq/codec/genesis/vgm.h"

#include <algorithm>
#include <cstring>
#include <limits>
#include <zlib.h>

namespace akseq::codec::genesis {
namespace {

constexpr std::size_t kMaxVgmBytes = 512u * 1024u * 1024u;

std::uint16_t readLe16(const std::uint8_t* p) noexcept {
  return static_cast<std::uint16_t>(p[0]) |
         static_cast<std::uint16_t>(static_cast<std::uint16_t>(p[1]) << 8);
}

std::uint32_t readLe32(const std::uint8_t* p) noexcept {
  return static_cast<std::uint32_t>(p[0]) |
         (static_cast<std::uint32_t>(p[1]) << 8) |
         (static_cast<std::uint32_t>(p[2]) << 16) |
         (static_cast<std::uint32_t>(p[3]) << 24);
}

std::uint32_t readLe24(const std::uint8_t* p) noexcept {
  return static_cast<std::uint32_t>(p[0]) |
         (static_cast<std::uint32_t>(p[1]) << 8) |
         (static_cast<std::uint32_t>(p[2]) << 16);
}

std::string failure(std::string* error, std::string message) {
  if (error != nullptr) *error = std::move(message);
  return {};
}

struct BitReader {
  const std::uint8_t* data = nullptr;
  std::size_t size = 0;
  std::size_t byte = 0;
  int used = 0;  // bits already consumed from data[byte], MSB first

  bool read(int bits, std::uint32_t& out) noexcept {
    if (bits <= 0 || bits > 24) return false;
    std::uint32_t value = 0;
    for (int i = 0; i < bits; ++i) {
      if (byte >= size) return false;
      const std::uint32_t bit = (data[byte] >> (7 - used)) & 1u;
      value = (value << 1) | bit;
      if (++used == 8) {
        used = 0;
        ++byte;
      }
    }
    out = value;
    return true;
  }
};

// VGM's compressed stream block: the first ten bytes are the compression
// description, followed by the bit-packed payload.  Types 0x40..0x7E carry
// types 0x00..0x3E; type 0x43 is therefore compressed PWM data.
std::optional<std::vector<std::uint8_t>> decompressDataBlock(const std::uint8_t* data,
                                                            std::size_t size,
                                                            std::string* error) {
  if (size < 10) {
    failure(error, "compressed VGM data block is shorter than its 10-byte header");
    return std::nullopt;
  }
  const std::uint8_t compression = data[0];
  const std::uint32_t outputSize = readLe32(data + 1);
  const int bitDec = data[5];
  const int bitCmp = data[6];
  const int subType = data[7];
  const std::uint16_t add = readLe16(data + 8);
  if (compression != 0) {
    failure(error, "unsupported VGM data-block compression (only n-bit is read)");
    return std::nullopt;
  }
  if (bitDec <= 0 || bitDec > 16 || bitCmp <= 0 || bitCmp > 16 || bitCmp > bitDec) {
    failure(error, "VGM n-bit data block has invalid bit widths");
    return std::nullopt;
  }
  if (subType < 0 || subType > 1) {
    failure(error, "VGM n-bit data block uses a table compression this build does not read");
    return std::nullopt;
  }
  if (outputSize > kMaxVgmBytes) {
    failure(error, "VGM data block expands past the 512 MiB safety ceiling");
    return std::nullopt;
  }
  const std::size_t valueSize = static_cast<std::size_t>((bitDec + 7) / 8);
  const std::size_t outputValues = outputSize / valueSize;
  std::vector<std::uint8_t> out(outputValues * valueSize, 0);
  BitReader reader{data + 10, size - 10, 0, 0};
  const int shift = bitDec - bitCmp;
  const std::uint32_t mask = (1u << bitDec) - 1u;
  for (std::size_t i = 0; i < outputValues; ++i) {
    std::uint32_t value = 0;
    if (!reader.read(bitCmp, value)) {
      failure(error, "VGM compressed data block ended before its declared size");
      return std::nullopt;
    }
    if (subType == 1) value <<= shift;
    value = (value + add) & mask;
    for (std::size_t b = 0; b < valueSize; ++b) {
      out[i * valueSize + b] = static_cast<std::uint8_t>((value >> (8 * b)) & 0xFFu);
    }
  }
  return out;
}

void appendBlock(VgmFile& out, std::uint8_t type, std::vector<std::uint8_t> bytes) {
  const std::uint8_t baseType = static_cast<std::uint8_t>(type & 0x3Fu);
  if (baseType >= out.banks.size()) return;
  VgmPcmBlock block;
  block.type = baseType;
  block.offset = static_cast<std::uint32_t>(out.banks[baseType].size());
  block.size = static_cast<std::uint32_t>(bytes.size());
  out.blocks.push_back(block);
  auto& bank = out.banks[baseType];
  bank.insert(bank.end(), bytes.begin(), bytes.end());
}

}  // namespace

std::optional<std::vector<std::uint8_t>> decompressVgmIfNeeded(
    std::span<const std::uint8_t> bytes, std::string* error) {
  if (error != nullptr) error->clear();
  if (bytes.size() >= 2 && bytes[0] == 0x1F && bytes[1] == 0x8B) {
    z_stream stream{};
    if (inflateInit2(&stream, 16 + MAX_WBITS) != Z_OK) {
      failure(error, "gzip initialisation failed for the VGZ stream");
      return std::nullopt;
    }
    stream.next_in = const_cast<Bytef*>(reinterpret_cast<const Bytef*>(bytes.data()));
    stream.avail_in = static_cast<uInt>(std::min<std::size_t>(
        bytes.size(), static_cast<std::size_t>(std::numeric_limits<uInt>::max())));
    std::vector<std::uint8_t> out;
    std::array<std::uint8_t, 64 * 1024> chunk{};
    int status = Z_OK;
    while (status == Z_OK) {
      stream.next_out = chunk.data();
      stream.avail_out = static_cast<uInt>(chunk.size());
      status = inflate(&stream, Z_NO_FLUSH);
      const std::size_t produced = chunk.size() - stream.avail_out;
      if (out.size() + produced > kMaxVgmBytes) {
        inflateEnd(&stream);
        failure(error, "VGZ expands past the 512 MiB safety ceiling");
        return std::nullopt;
      }
      out.insert(out.end(), chunk.begin(), chunk.begin() + static_cast<std::ptrdiff_t>(produced));
    }
    inflateEnd(&stream);
    if (status != Z_STREAM_END) {
      failure(error, "VGZ gzip stream is truncated or corrupt");
      return std::nullopt;
    }
    return out;
  }
  return std::vector<std::uint8_t>(bytes.begin(), bytes.end());
}

std::optional<VgmFile> parseVgm(std::span<const std::uint8_t> bytes, std::string* error) {
  if (error != nullptr) error->clear();
  auto expanded = decompressVgmIfNeeded(bytes, error);
  if (!expanded.has_value()) return std::nullopt;
  const std::vector<std::uint8_t>& file = *expanded;
  if (file.size() < 64 || std::memcmp(file.data(), "Vgm ", 4) != 0) {
    failure(error, "not a VGM stream (missing the 'Vgm ' header)");
    return std::nullopt;
  }
  const std::uint32_t version = readLe32(file.data() + 0x08);
  if (version < 0x100 || version > 0x171) {
    failure(error, "unsupported VGM version (expected 1.00 through 1.71)");
    return std::nullopt;
  }
  const std::uint32_t eofField = readLe32(file.data() + 0x04);
  const std::size_t end = std::min<std::size_t>(
      file.size(), eofField == 0 ? file.size() : static_cast<std::size_t>(eofField) + 4u);
  if (end < 64 || end > file.size()) {
    failure(error, "VGM end-of-file offset falls outside the file");
    return std::nullopt;
  }
  const std::uint32_t dataField = readLe32(file.data() + 0x34);
  const std::size_t start = version >= 0x150 && dataField != 0
                                ? static_cast<std::size_t>(dataField) + 0x34u
                                : 0x40u;
  if (start < 0x40 || start >= end) {
    failure(error, "VGM data offset falls outside the command stream");
    return std::nullopt;
  }

  VgmFile out;
  VgmHeader& h = out.header;
  h.version = version;
  h.sn76489Clock = readLe32(file.data() + 0x0C);
  h.totalSamples = readLe32(file.data() + 0x18);
  const std::uint32_t loopField = readLe32(file.data() + 0x1C);
  h.loopOffset = loopField == 0 ? 0 : loopField + 0x1Cu;
  h.loopSamples = readLe32(file.data() + 0x20);
  h.sn76489Feedback = readLe16(file.data() + 0x28) & 0xFFu;
  h.sn76489ShiftWidth = file[0x2A] == 0 ? 16 : file[0x2A];
  h.sn76489Flags = file[0x2B];
  h.ym2612Clock = readLe32(file.data() + 0x2C);
  h.isYm2612Dac = (h.ym2612Clock & 0x80000000u) != 0;
  h.ym2612Clock &= 0x7FFFFFFFu;
  if (version >= 0x151 && start >= 0x70) {
    h.rf5c164Clock = readLe32(file.data() + 0x6C);
    h.pwmClock = readLe32(file.data() + 0x70);
  }
  if (h.loopOffset != 0 && (h.loopOffset < start || h.loopOffset >= end)) {
    failure(error, "VGM loop offset falls outside the command stream");
    return std::nullopt;
  }

  std::size_t pc = start;
  std::uint64_t sample = 0;
  std::uint64_t dacSeek = 0;
  bool ended = false;
  auto need = [&](std::size_t count) noexcept { return pc + count <= end; };
  while (pc < end) {
    const std::uint8_t op = file[pc++];
    if (op == 0x00) continue;
    if (op == 0x50) {
      if (!need(1)) { failure(error, "truncated VGM PSG write"); return std::nullopt; }
      VgmWrite w; w.sample = sample; w.kind = VgmWriteKind::Sn76489;
      w.value = file[pc++];
      out.writes.push_back(std::move(w));
      continue;
    }
    if (op >= 0x51 && op <= 0x5F) {
      if (!need(2)) { failure(error, "truncated VGM chip register write"); return std::nullopt; }
      const std::uint8_t reg = file[pc++];
      const std::uint8_t value = file[pc++];
      if (op == 0x52 || op == 0x53) {
        VgmWrite w; w.sample = sample; w.kind = VgmWriteKind::Ym2612;
        w.port = static_cast<std::uint8_t>(op - 0x52);
        w.reg = reg; w.value = value;
        out.writes.push_back(std::move(w));
      } else {
        out.diagnostics.push_back("VGM: skipped an unsupported chip register write (command " +
                                  std::to_string(op) + ")");
      }
      continue;
    }
    if (op == 0x61) {
      if (!need(2)) { failure(error, "truncated VGM wait"); return std::nullopt; }
      sample += readLe16(file.data() + pc); pc += 2; continue;
    }
    if (op == 0x62) { sample += 735; continue; }
    if (op == 0x63) { sample += 882; continue; }
    if (op >= 0x70 && op <= 0x7F) { sample += static_cast<unsigned>(op & 15) + 1; continue; }
    if (op >= 0x80 && op <= 0x8F) {
      const auto& bank = out.banks[0];
      if (dacSeek >= bank.size()) {
        failure(error, "VGM DAC write seeks past the YM2612 PCM data bank");
        return std::nullopt;
      }
      VgmWrite w; w.sample = sample; w.kind = VgmWriteKind::Ym2612;
      w.port = 0; w.reg = 0x2A; w.value = bank[dacSeek++];
      out.writes.push_back(std::move(w));
      sample += static_cast<unsigned>(op & 15);
      continue;
    }
    if (op == 0x66) { ended = true; break; }
    if (op == 0x67) {
      if (!need(6)) { failure(error, "truncated VGM data block header"); return std::nullopt; }
      const std::uint8_t compat = file[pc++];
      const std::uint8_t type = file[pc++];
      const std::uint32_t size = readLe32(file.data() + pc); pc += 4;
      if (compat != 0x66 || !need(size)) {
        failure(error, "malformed or truncated VGM data block");
        return std::nullopt;
      }
      const std::uint8_t* payload = file.data() + pc;
      pc += size;
      const std::uint8_t baseType = static_cast<std::uint8_t>(type & 0x3Fu);
      if (type == 0x7F) {
        out.diagnostics.push_back("VGM: skipped a decompression-table data block");
        continue;
      }
      if (baseType >= 4 || type >= 0x80) {
        out.diagnostics.push_back("VGM: skipped a non-Genesis PCM/ROM data block (type " +
                                  std::to_string(type) + ")");
        continue;
      }
      if ((type & 0x40u) != 0) {
        std::string blockError;
        auto decoded = decompressDataBlock(payload, size, &blockError);
        if (!decoded.has_value()) {
          failure(error, "VGM compressed data block: " + blockError);
          return std::nullopt;
        }
        appendBlock(out, type, std::move(*decoded));
      } else {
        appendBlock(out, type, std::vector<std::uint8_t>(payload, payload + size));
      }
      continue;
    }
    if (op == 0x68) {
      if (!need(12)) { failure(error, "truncated VGM PCM RAM write"); return std::nullopt; }
      const std::uint8_t chip = file[pc + 1];
      const std::uint32_t sourceOffset = readLe24(file.data() + pc + 2);
      const std::uint32_t dest = readLe24(file.data() + pc + 5);
      const std::uint32_t count = readLe24(file.data() + pc + 8);
      pc += 11;  // compatibility byte + chip + 3+3+3 operand bytes
      const std::uint8_t baseType = static_cast<std::uint8_t>(chip & 0x3Fu);
      if (baseType == 2 && baseType < out.banks.size()) {
        const auto& bank = out.banks[2];
        if (static_cast<std::uint64_t>(sourceOffset) + count > bank.size() ||
            static_cast<std::uint64_t>(dest) + count > 0x10000u) {
          failure(error, "VGM PCM RAM copy is outside its source bank or the RF5C164 RAM");
          return std::nullopt;
        }
        VgmWrite w; w.sample = sample; w.kind = VgmWriteKind::Rf5c164Memory;
        w.address = static_cast<std::uint16_t>(dest & 0xFFFFu);
        w.bytes.assign(bank.begin() + sourceOffset, bank.begin() + sourceOffset + count);
        out.writes.push_back(std::move(w));
      }
      continue;
    }
    if (op == 0xE0) {
      if (!need(4)) { failure(error, "truncated VGM DAC seek"); return std::nullopt; }
      dacSeek = readLe32(file.data() + pc); pc += 4; continue;
    }
    if (op == 0xB1) {
      if (!need(2)) { failure(error, "truncated VGM RF5C164 register write"); return std::nullopt; }
      VgmWrite w; w.sample = sample; w.kind = VgmWriteKind::Rf5c164Register;
      w.reg = file[pc++]; w.value = file[pc++];
      out.writes.push_back(std::move(w));
      continue;
    }
    if (op == 0xB2) {
      if (!need(2)) { failure(error, "truncated VGM PWM register write"); return std::nullopt; }
      const std::uint8_t high = file[pc++];
      const std::uint8_t low = file[pc++];
      VgmWrite w; w.sample = sample; w.kind = VgmWriteKind::PwmRegister;
      w.port = static_cast<std::uint8_t>((high >> 4) & 0x0Fu);
      w.value = static_cast<std::uint16_t>(((high & 0x0Fu) << 8) | low);
      out.writes.push_back(std::move(w));
      continue;
    }
    if (op == 0xC2) {
      if (!need(3)) { failure(error, "truncated VGM RF5C164 memory write"); return std::nullopt; }
      VgmWrite w; w.sample = sample; w.kind = VgmWriteKind::Rf5c164Memory;
      w.address = readLe16(file.data() + pc); pc += 2;
      w.bytes.push_back(file[pc++]);
      out.writes.push_back(std::move(w));
      continue;
    }
    if (op >= 0x90 && op <= 0x95) {
      const std::uint8_t operandCount = op == 0x90 || op == 0x91 ? 4
                                      : op == 0x92 ? 5
                                      : op == 0x95 ? 4
                                      : op == 0x93 ? 10
                                      : 1;
      if (!need(operandCount)) {
        failure(error, "truncated VGM DAC stream control command");
        return std::nullopt;
      }
      VgmStreamCommand c; c.sample = sample; c.command = op; c.size = operandCount;
      std::copy_n(file.begin() + static_cast<std::ptrdiff_t>(pc), operandCount, c.data.begin());
      pc += operandCount;
      out.streamCommands.push_back(std::move(c));
      continue;
    }

    // Remaining VGM commands have a fixed operand length.  Skipping them is
    // deliberate: a chip this build does not sound must not desynchronise the
    // wait stream.
    std::size_t operands = 0;
    if (op >= 0x30 && op <= 0x3E) operands = 1;
    else if (op >= 0x40 && op <= 0x4E) operands = 2;
    else if (op == 0x4F) operands = 1;
    else if (op >= 0xB0 && op <= 0xBF) operands = 2;
    else if (op >= 0xC0 && op <= 0xC8) operands = 3;
    else if (op >= 0xC9 && op <= 0xCF) operands = 3;
    else if (op >= 0xD0 && op <= 0xD5) operands = 3;
    else if (op == 0xD6) operands = 4;
    else if (op >= 0xD7 && op <= 0xDF) operands = 3;
    else if (op >= 0xE1) operands = 4;
    else {
      failure(error, "unsupported VGM command 0x" +
                         std::to_string(static_cast<unsigned>(op)) + " at byte " + std::to_string(pc - 1));
      return std::nullopt;
    }
    if (!need(operands)) { failure(error, "truncated VGM command operands"); return std::nullopt; }
    pc += operands;
  }
  if (!ended && pc >= end) {
    // Many trimmed rips omit the 0x66 terminator; reaching EOF is a valid end.
    ended = true;
  }
  if (!ended) {
    failure(error, "VGM command stream has no end marker");
    return std::nullopt;
  }
  if (out.header.totalSamples == 0) out.header.totalSamples = static_cast<std::uint32_t>(std::min<std::uint64_t>(sample, 0xFFFFFFFFu));
  return out;
}

}  // namespace akseq::codec::genesis
