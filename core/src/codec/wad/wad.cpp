// Akao Sequencer — Nintendo WiiWare WAD: implementation (docs/196).
//
// Everything here is a pure function of the bytes it is given: no file I/O, no UI, no globals
// (docs/83 §2). The only stateful code is the AES-128 key schedule, which is a local object.

#include "akseq/codec/wad/wad.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace akseq::codec::wad {
namespace {

// --------------------------------------------------------------------------------------------------
// Bounds-checked big-endian readers. Every caller validates the range first; these never read out of
// bounds because the range check is part of the same function (`u32` asserts via the caller's check).
// --------------------------------------------------------------------------------------------------

constexpr std::uint64_t kSectionAlign = 0x40;
constexpr std::size_t kMaxContents = 4096;
constexpr std::size_t kMaxAssets = 4096;
constexpr std::size_t kMaxU8Depth = 32;
constexpr std::size_t kMaxNameBytes = 0x1000;

[[nodiscard]] bool inRange(std::uint64_t offset, std::uint64_t length, std::uint64_t size) noexcept {
  return offset <= size && length <= size - offset;
}

[[nodiscard]] std::uint64_t alignUp(std::uint64_t value, std::uint64_t align) noexcept {
  return (value + align - 1) & ~(align - 1);
}

[[nodiscard]] std::uint16_t u16(std::span<const std::uint8_t> bytes, std::uint64_t at) noexcept {
  return static_cast<std::uint16_t>((static_cast<std::uint16_t>(bytes[at]) << 8) |
                                    static_cast<std::uint16_t>(bytes[at + 1]));
}

[[nodiscard]] std::uint32_t u32(std::span<const std::uint8_t> bytes, std::uint64_t at) noexcept {
  return (static_cast<std::uint32_t>(bytes[at]) << 24) |
         (static_cast<std::uint32_t>(bytes[at + 1]) << 16) |
         (static_cast<std::uint32_t>(bytes[at + 2]) << 8) |
         static_cast<std::uint32_t>(bytes[at + 3]);
}

[[nodiscard]] std::uint64_t u64(std::span<const std::uint8_t> bytes, std::uint64_t at) noexcept {
  return (static_cast<std::uint64_t>(u32(bytes, at)) << 32) | static_cast<std::uint64_t>(u32(bytes, at + 4));
}

[[nodiscard]] Error refuse(Code code, std::string detail, std::uint64_t offset = 0) {
  Error error;
  error.code = code;
  error.detail = std::move(detail);
  error.offset = offset;
  return error;
}

template <class T>
[[nodiscard]] Result<T> failed(Error error) {
  return Result<T>{.error = std::move(error)};
}

[[nodiscard]] std::string hexBytes(std::span<const std::uint8_t> bytes) {
  static constexpr char kHex[] = "0123456789ABCDEF";
  std::string out;
  out.reserve(bytes.size() * 3);
  for (const auto byte : bytes) {
    if (!out.empty()) out.push_back(' ');
    out.push_back(kHex[byte >> 4]);
    out.push_back(kHex[byte & 0x0F]);
  }
  return out;
}

// A NUL-terminated ASCII string inside a validated range. Non-printable bytes become '?', because
// container names/issuers in the wild are usually ASCII and a diagnostic must stay printable.
[[nodiscard]] std::string ascii(std::span<const std::uint8_t> bytes, std::uint64_t offset, std::uint64_t length) {
  std::string out;
  for (std::uint64_t i = 0; i < length; ++i) {
    const auto byte = bytes[offset + i];
    if (byte == 0) break;
    out.push_back(byte >= 0x20 && byte < 0x7F ? static_cast<char>(byte) : '?');
  }
  return out;
}

// --------------------------------------------------------------------------------------------------
// SHA-1 (FIPS 180-1). Small and dependency-free; the TMD's content records ARE SHA-1 digests, so the
// codec must be able to say "these bytes are (not) the content the ticket signs" without a library.
// --------------------------------------------------------------------------------------------------

constexpr std::uint32_t rotl32(std::uint32_t value, int bits) noexcept {
  return (value << bits) | (value >> (32 - bits));
}

void sha1Block(std::uint32_t state[5], const std::uint8_t block[64]) noexcept {
  std::uint32_t w[80];
  for (int i = 0; i < 16; ++i) {
    w[i] = (static_cast<std::uint32_t>(block[4 * i]) << 24) |
           (static_cast<std::uint32_t>(block[4 * i + 1]) << 16) |
           (static_cast<std::uint32_t>(block[4 * i + 2]) << 8) |
           static_cast<std::uint32_t>(block[4 * i + 3]);
  }
  for (int i = 16; i < 80; ++i) w[i] = rotl32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);

  std::uint32_t a = state[0];
  std::uint32_t b = state[1];
  std::uint32_t c = state[2];
  std::uint32_t d = state[3];
  std::uint32_t e = state[4];
  for (int i = 0; i < 80; ++i) {
    std::uint32_t f = 0;
    std::uint32_t k = 0;
    if (i < 20) {
      f = (b & c) | (~b & d);
      k = 0x5A827999;
    } else if (i < 40) {
      f = b ^ c ^ d;
      k = 0x6ED9EBA1;
    } else if (i < 60) {
      f = (b & c) | (b & d) | (c & d);
      k = 0x8F1BBCDC;
    } else {
      f = b ^ c ^ d;
      k = 0xCA62C1D6;
    }
    const std::uint32_t temp = rotl32(a, 5) + f + e + k + w[i];
    e = d;
    d = c;
    c = rotl32(b, 30);
    b = a;
    a = temp;
  }
  state[0] += a;
  state[1] += b;
  state[2] += c;
  state[3] += d;
  state[4] += e;
}

// --------------------------------------------------------------------------------------------------
// AES-128 decryption (FIPS 197), CBC mode. Used for the ticket's title key and for the content data.
// The S-box is COMPUTED in constexpr code rather than transcribed: a table typo is invisible until a
// real WAD decrypts to garbage, and the TMD SHA-1 is the only thing that would catch it.
// --------------------------------------------------------------------------------------------------

constexpr std::uint8_t gfMul(std::uint8_t a, std::uint8_t b) noexcept {
  std::uint8_t product = 0;
  for (int bit = 0; bit < 8; ++bit) {
    if ((b & 1u) != 0) product ^= a;
    const bool high = (a & 0x80u) != 0;
    a = static_cast<std::uint8_t>(static_cast<unsigned>(a) << 1);
    if (high) a ^= 0x1Bu;
    b = static_cast<std::uint8_t>(static_cast<unsigned>(b) >> 1);
  }
  return product;
}

constexpr std::uint8_t rotl8(std::uint8_t value, int bits) noexcept {
  return static_cast<std::uint8_t>((static_cast<unsigned>(value) << bits) |
                                   (static_cast<unsigned>(value) >> (8 - bits)));
}

constexpr std::array<std::uint8_t, 256> makeSbox() noexcept {
  std::array<std::uint8_t, 256> box{};
  for (int value = 0; value < 256; ++value) {
    std::uint8_t inverse = 0;
    if (value != 0) {
      for (int candidate = 1; candidate < 256; ++candidate) {
        if (gfMul(static_cast<std::uint8_t>(value), static_cast<std::uint8_t>(candidate)) == 1) {
          inverse = static_cast<std::uint8_t>(candidate);
          break;
        }
      }
    }
    std::uint8_t mixed = inverse;
    std::uint8_t rotated = inverse;
    for (int i = 0; i < 4; ++i) {
      rotated = rotl8(rotated, 1);
      mixed ^= rotated;
    }
    box[static_cast<std::size_t>(value)] = static_cast<std::uint8_t>(mixed ^ 0x63);
  }
  return box;
}

constexpr std::array<std::uint8_t, 256> makeInvSbox(const std::array<std::uint8_t, 256>& sbox) noexcept {
  std::array<std::uint8_t, 256> inverse{};
  for (int value = 0; value < 256; ++value) {
    inverse[sbox[static_cast<std::size_t>(value)]] = static_cast<std::uint8_t>(value);
  }
  return inverse;
}

// The S-box is COMPUTED rather than transcribed (a table typo is invisible until a real WAD decrypts to
// garbage, and only the TMD SHA-1 would catch it). The computation is a function-local static because the
// constexpr step budget cannot afford the 256x256 inverse search; it runs once and is immutable after.
const std::array<std::uint8_t, 256>& sbox() {
  static const std::array<std::uint8_t, 256> table = makeSbox();
  return table;
}

const std::array<std::uint8_t, 256>& invSbox() {
  static const std::array<std::uint8_t, 256> table = makeInvSbox(sbox());
  return table;
}

class Aes128Decryptor {
 public:
  explicit Aes128Decryptor(std::span<const std::uint8_t> key) noexcept { expand(key); }

  void decryptBlock(const std::uint8_t in[16], std::uint8_t out[16]) const noexcept {
    std::uint8_t state[16];
    for (int i = 0; i < 16; ++i) state[i] = in[i];
    addRoundKey(state, 10);
    for (int round = 9; round >= 1; --round) {
      invShiftRows(state);
      invSubBytes(state);
      addRoundKey(state, round);
      invMixColumns(state);
    }
    invShiftRows(state);
    invSubBytes(state);
    addRoundKey(state, 0);
    for (int i = 0; i < 16; ++i) out[i] = state[i];
  }

 private:
  void expand(std::span<const std::uint8_t> key) noexcept {
    for (int i = 0; i < 16; ++i) roundKeys_[static_cast<std::size_t>(i)] = key[static_cast<std::size_t>(i)];
    std::uint8_t rcon = 1;
    for (int word = 4; word < 44; ++word) {
      std::uint8_t temp[4];
      for (int i = 0; i < 4; ++i) temp[i] = roundKeys_[static_cast<std::size_t>((word - 1) * 4 + i)];
      if (word % 4 == 0) {
        const std::uint8_t first = temp[0];
        temp[0] = static_cast<std::uint8_t>(sbox()[temp[1]] ^ rcon);
        temp[1] = sbox()[temp[2]];
        temp[2] = sbox()[temp[3]];
        temp[3] = sbox()[first];
        rcon = gfMul(rcon, 2);
      }
      for (int i = 0; i < 4; ++i) {
        roundKeys_[static_cast<std::size_t>(word * 4 + i)] =
            static_cast<std::uint8_t>(roundKeys_[static_cast<std::size_t>((word - 4) * 4 + i)] ^ temp[i]);
      }
    }
  }

  void addRoundKey(std::uint8_t state[16], int round) const noexcept {
    for (int i = 0; i < 16; ++i) {
      state[i] = static_cast<std::uint8_t>(state[i] ^ roundKeys_[static_cast<std::size_t>(round * 16 + i)]);
    }
  }

  static void invSubBytes(std::uint8_t state[16]) noexcept {
    for (int i = 0; i < 16; ++i) state[i] = invSbox()[state[i]];
  }

  static void invShiftRows(std::uint8_t state[16]) noexcept {
    for (int row = 1; row < 4; ++row) {
      std::uint8_t rowBytes[4];
      for (int column = 0; column < 4; ++column) {
        rowBytes[static_cast<std::size_t>((column + row) % 4)] = state[static_cast<std::size_t>(row + 4 * column)];
      }
      for (int column = 0; column < 4; ++column) {
        state[static_cast<std::size_t>(row + 4 * column)] = rowBytes[static_cast<std::size_t>(column)];
      }
    }
  }

  static void invMixColumns(std::uint8_t state[16]) noexcept {
    for (int column = 0; column < 4; ++column) {
      const std::uint8_t a0 = state[static_cast<std::size_t>(4 * column)];
      const std::uint8_t a1 = state[static_cast<std::size_t>(4 * column + 1)];
      const std::uint8_t a2 = state[static_cast<std::size_t>(4 * column + 2)];
      const std::uint8_t a3 = state[static_cast<std::size_t>(4 * column + 3)];
      state[static_cast<std::size_t>(4 * column)] = static_cast<std::uint8_t>(
          gfMul(a0, 14) ^ gfMul(a1, 11) ^ gfMul(a2, 13) ^ gfMul(a3, 9));
      state[static_cast<std::size_t>(4 * column + 1)] = static_cast<std::uint8_t>(
          gfMul(a0, 9) ^ gfMul(a1, 14) ^ gfMul(a2, 11) ^ gfMul(a3, 13));
      state[static_cast<std::size_t>(4 * column + 2)] = static_cast<std::uint8_t>(
          gfMul(a0, 13) ^ gfMul(a1, 9) ^ gfMul(a2, 14) ^ gfMul(a3, 11));
      state[static_cast<std::size_t>(4 * column + 3)] = static_cast<std::uint8_t>(
          gfMul(a0, 11) ^ gfMul(a1, 13) ^ gfMul(a2, 9) ^ gfMul(a3, 14));
    }
  }

  std::array<std::uint8_t, 176> roundKeys_{};
};

// AES-128-CBC decrypt of a whole buffer whose length is a multiple of 16.
[[nodiscard]] std::vector<std::uint8_t> aes128CbcDecrypt(std::span<const std::uint8_t> cipher,
                                                        std::span<const std::uint8_t> key,
                                                        const std::array<std::uint8_t, 16>& iv) {
  const Aes128Decryptor aes(key);
  std::vector<std::uint8_t> plain(cipher.size());
  std::array<std::uint8_t, 16> previous = iv;
  for (std::size_t at = 0; at + 16 <= cipher.size(); at += 16) {
    std::uint8_t block[16];
    aes.decryptBlock(cipher.data() + at, block);
    for (int i = 0; i < 16; ++i) {
      plain[at + static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(block[i] ^ previous[static_cast<std::size_t>(i)]);
    }
    for (int i = 0; i < 16; ++i) previous[static_cast<std::size_t>(i)] = cipher[at + static_cast<std::size_t>(i)];
  }
  return plain;
}

// --------------------------------------------------------------------------------------------------
// Magic numbers
// --------------------------------------------------------------------------------------------------

constexpr std::uint32_t kU8Magic = 0x55AA382DU;
constexpr std::uint32_t kBrsarMagic = 0x52534152U;  // "RSAR"
constexpr std::uint32_t kRseqMagic = 0x52534551U;   // "RSEQ"
constexpr std::uint32_t kRbnkMagic = 0x52424E4BU;   // "RBNK"
constexpr std::uint32_t kRwarMagic = 0x52574152U;   // "RWAR"
constexpr std::uint32_t krwsdMagic = 0x52575344U;   // "RWSD"
constexpr std::uint32_t kFstmMagic = 0x4653544DU;   // "FSTM"
constexpr std::uint32_t krstmMagic = 0x5253544DU;   // "RSTM"

// --------------------------------------------------------------------------------------------------
// U8 walking
// --------------------------------------------------------------------------------------------------

struct U8Node {
  std::uint8_t type = 0;
  std::uint32_t nameOffset = 0;
  std::uint32_t value = 0;  // file: absolute body offset; directory: parent index
  std::uint32_t size = 0;   // file: body size; directory: index one past its last descendant
};

class U8Walker {
 public:
  U8Walker(std::span<const std::uint8_t> bytes, std::vector<U8Node> nodes, std::uint64_t stringBase,
           std::uint64_t stringEnd, std::size_t maxMembers)
      : bytes_(bytes), nodes_(std::move(nodes)), stringBase_(stringBase), stringEnd_(stringEnd),
        maxMembers_(maxMembers) {}

  [[nodiscard]] bool walk(std::vector<U8Member>* members, Error* error) {
    members_ = members;
    error_ = error;
    walkDirectory(0, nodes_[0].size, "", 0);
    return error_->ok();
  }

 private:
  [[nodiscard]] std::string nameAt(std::uint32_t offset) {
    if (error_ != nullptr && !error_->ok()) return {};
    const std::uint64_t start = stringBase_ + offset;
    if (start >= stringEnd_) {
      setError("U8 node name offset " + std::to_string(offset) + " leaves the string table");
      return {};
    }
    std::uint64_t end = start;
    while (end < stringEnd_ && bytes_[end] != 0) ++end;
    if (end >= stringEnd_) {
      setError("U8 name at string offset " + std::to_string(offset) + " is not NUL-terminated");
      return {};
    }
    if (end - start > kMaxNameBytes) {
      setError("U8 name at string offset " + std::to_string(offset) + " is implausibly long");
      return {};
    }
    return std::string(reinterpret_cast<const char*>(bytes_.data() + start), static_cast<std::size_t>(end - start));
  }

  void setError(std::string detail) {
    if (error_ != nullptr && error_->ok()) {
      *error_ = refuse(Code::CorruptHeader, std::move(detail));
    }
  }

  void walkDirectory(std::size_t index, std::uint64_t end, const std::string& prefix, std::size_t depth) {
    if (error_ == nullptr || !error_->ok()) return;
    if (depth > kMaxU8Depth) {
      setError("U8 nesting exceeds " + std::to_string(kMaxU8Depth) + " levels");
      return;
    }
    std::uint64_t child = static_cast<std::uint64_t>(index) + 1;
    while (child < end) {
      if (child >= nodes_.size()) {
        setError("U8 directory range leaves the node table");
        return;
      }
      const U8Node& node = nodes_[static_cast<std::size_t>(child)];
      const std::string name = nameAt(node.nameOffset);
      if (!error_->ok()) return;
      if (node.type == 0) {
        if (name != "." && name != "..") {
          if (members_->size() >= maxMembers_) {
            setError("U8 holds more than " + std::to_string(maxMembers_) + " members");
            return;
          }
          if (!inRange(node.value, node.size, bytes_.size())) {
            setError("U8 member \"" + prefix + name + "\" body at " + std::to_string(node.value) + " + " +
                     std::to_string(node.size) + " leaves the archive");
            return;
          }
          members_->push_back(U8Member{prefix + name, node.value, node.size});
        }
        ++child;
        continue;
      }
      if (node.type != 1) {
        setError("U8 node type " + std::to_string(node.type) + " is neither a file nor a directory");
        return;
      }
      if (name == "." || name == "..") {
        ++child;  // a dot entry repeats the parent's range; it is not a child container
        continue;
      }
      // A directory's 0x08 field is the index one past its last descendant. An EMPTY directory is legal
      // when it equals child + 1; a value at or before the directory's own index would make the parent
      // walk stand still (the measured hang this guard exists for).
      if (node.size <= child || static_cast<std::uint64_t>(node.size) > nodes_.size()) {
        setError("U8 directory \"" + prefix + name + "\" range does not advance (end " +
                 std::to_string(node.size) + ")");
        return;
      }
      walkDirectory(static_cast<std::size_t>(child), node.size, prefix + name + "/", depth + 1);
      child = node.size;
    }
  }

  std::span<const std::uint8_t> bytes_;
  std::vector<U8Node> nodes_;
  std::uint64_t stringBase_ = 0;
  std::uint64_t stringEnd_ = 0;
  std::size_t maxMembers_ = 0;
  std::vector<U8Member>* members_ = nullptr;
  Error* error_ = nullptr;
};

// --------------------------------------------------------------------------------------------------
// Discovery helpers
// --------------------------------------------------------------------------------------------------

[[nodiscard]] bool hasMagic(std::span<const std::uint8_t> bytes, std::uint64_t at, std::uint32_t magic) noexcept {
  return inRange(at, 4, bytes.size()) && u32(bytes, at) == magic;
}

[[nodiscard]] WadAudioKind kindOfMagic(std::uint32_t magic, bool* known) noexcept {
  switch (magic) {
    case kRseqMagic: *known = true; return WadAudioKind::JAudio2Sequence;
    case kRbnkMagic: *known = true; return WadAudioKind::JAudio2Bank;
    case kRwarMagic: *known = true; return WadAudioKind::JAudio2WaveArchive;
    case krwsdMagic: *known = true; return WadAudioKind::JAudio2Wave;
    case kFstmMagic:
    case krstmMagic: *known = true; return WadAudioKind::StreamedAudio;
    default: *known = false; return WadAudioKind::JAudio2Archive;
  }
}

// A declared file size at +0x08, accepted only when it is plausible for this body.
[[nodiscard]] std::uint64_t declaredBodySize(std::span<const std::uint8_t> bytes, std::uint64_t at) noexcept {
  if (!inRange(at + 0x0C, 4, bytes.size())) return 0;
  const std::uint64_t declared = u32(bytes, at + 0x08);
  if (declared < 0x20 || !inRange(at, declared, bytes.size())) return 0;
  return declared;
}

[[nodiscard]] std::string summariseBrsar(const std::string& name, const BrsarSummary& summary) {
  std::string line = "BRSAR";
  if (!name.empty()) line += " \"" + name + "\"";
  line += ": version " + std::to_string(summary.version >> 8) + "." + std::to_string(summary.version & 0xFF);
  line += ", " + std::to_string(summary.fileSize) + " bytes, " + std::to_string(summary.fileCount) +
          " embedded files (" + std::to_string(summary.sequenceCount) + " RSEQ sequences, " +
          std::to_string(summary.bankCount) + " RBNK banks, " + std::to_string(summary.waveCount) +
          " RWSD wave files, " + std::to_string(summary.waveArchiveCount) + " RWAR wave archives), " +
          std::to_string(summary.nameCount) + " symbols";
  return line;
}

void appendBrsar(WadAudioDiscovery* discovery, const std::string& name, const std::string& container,
                 std::uint64_t offset, const BrsarSummary& summary, bool sharedContent) {
  WadAudioAsset asset;
  asset.kind = WadAudioKind::JAudio2Archive;
  asset.name = name;
  asset.container = container;
  asset.offset = offset;
  asset.size = summary.fileSize;
  asset.sharedContent = sharedContent;
  discovery->assets.push_back(std::move(asset));
  discovery->notes.push_back(summariseBrsar(name, summary));
  discovery->audioFound = true;
}

// --------------------------------------------------------------------------------------------------
// parseWad
// --------------------------------------------------------------------------------------------------

}  // namespace

const char* audioKindName(WadAudioKind kind) noexcept {
  switch (kind) {
    case WadAudioKind::JAudio2Archive: return "BRSAR (Wii JAudio2 archive)";
    case WadAudioKind::JAudio2Sequence: return "RSEQ (Wii JAudio2 sequence)";
    case WadAudioKind::JAudio2Bank: return "RBNK (Wii JAudio2 bank)";
    case WadAudioKind::JAudio2WaveArchive: return "RWAR (Wii JAudio2 wave archive)";
    case WadAudioKind::JAudio2Wave: return "RWSD (Wii JAudio2 wave file)";
    case WadAudioKind::StreamedAudio: return "streamed audio (BRSTM)";
  }
  return "unknown";
}

std::array<std::uint8_t, 20> sha1(std::span<const std::uint8_t> bytes) noexcept {
  std::uint32_t state[5] = {0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u};
  std::size_t at = 0;
  for (; at + 64 <= bytes.size(); at += 64) sha1Block(state, bytes.data() + at);

  std::uint8_t tail[128] = {};
  const std::size_t remaining = bytes.size() - at;
  for (std::size_t i = 0; i < remaining; ++i) tail[i] = bytes[at + i];
  tail[remaining] = 0x80;
  const std::size_t tailLength = remaining + 1 + 8 <= 64 ? 64 : 128;
  const std::uint64_t bits = static_cast<std::uint64_t>(bytes.size()) * 8u;
  for (int i = 0; i < 8; ++i) {
    tail[tailLength - 1 - static_cast<std::size_t>(i)] =
        static_cast<std::uint8_t>((bits >> (8 * i)) & 0xFFu);
  }
  sha1Block(state, tail);
  if (tailLength == 128) sha1Block(state, tail + 64);

  std::array<std::uint8_t, 20> digest{};
  for (int word = 0; word < 5; ++word) {
    digest[static_cast<std::size_t>(word * 4)] = static_cast<std::uint8_t>((state[word] >> 24) & 0xFFu);
    digest[static_cast<std::size_t>(word * 4 + 1)] = static_cast<std::uint8_t>((state[word] >> 16) & 0xFFu);
    digest[static_cast<std::size_t>(word * 4 + 2)] = static_cast<std::uint8_t>((state[word] >> 8) & 0xFFu);
    digest[static_cast<std::size_t>(word * 4 + 3)] = static_cast<std::uint8_t>(state[word] & 0xFFu);
  }
  return digest;
}

Result<WadImage> parseWad(std::span<const std::uint8_t> bytes) {
  if (bytes.size() < 0x20) {
    return failed<WadImage>(refuse(Code::TooSmall,
                                   "a WAD header is 0x20 bytes; the input is " + std::to_string(bytes.size()),
                                   0));
  }
  const std::uint64_t fileSize = bytes.size();
  WadImage image;
  image.header.headerSize = u32(bytes, 0x00);
  image.header.type = std::string(reinterpret_cast<const char*>(bytes.data() + 0x04), 2);
  image.header.version = u16(bytes, 0x06);
  image.header.certificateSize = u32(bytes, 0x08);
  image.header.reserved = u32(bytes, 0x0C);
  image.header.ticketSize = u32(bytes, 0x10);
  image.header.titleMetadataSize = u32(bytes, 0x14);
  image.header.contentSize = u32(bytes, 0x18);
  image.header.footerSize = u32(bytes, 0x1C);

  if (image.header.headerSize != 0x20) {
    return failed<WadImage>(refuse(Code::CorruptHeader,
                                   "WAD header size is " + std::to_string(image.header.headerSize) +
                                       "; every installable WAD states 0x20",
                                   0));
  }
  if (image.header.type == "Bk") {
    return failed<WadImage>(refuse(
        Code::UnsupportedVersion,
        "this is a BACKUP WAD (type \"Bk\": a content.bin / savegame container), not an installable "
        "title; this reader handles the 'Is'/'ib' installable layout",
        0x04));
  }
  if (image.header.type != "Is" && image.header.type != "ib") {
    return failed<WadImage>(refuse(Code::BadSignature,
                                   "not a WAD: the type field at 0x04 is \"" + image.header.type +
                                       "\"; installable WADs begin 00 00 00 20 49 73 00 00 (type \"Is\")",
                                   0x04));
  }

  const std::uint64_t certificateOffset = alignUp(image.header.headerSize, kSectionAlign);
  const std::uint64_t ticketOffset = alignUp(certificateOffset + image.header.certificateSize, kSectionAlign);
  const std::uint64_t titleMetadataOffset = alignUp(ticketOffset + image.header.ticketSize, kSectionAlign);
  const std::uint64_t contentOffset = alignUp(titleMetadataOffset + image.header.titleMetadataSize, kSectionAlign);
  const std::uint64_t footerOffset = contentOffset + image.header.contentSize;
  image.header.certificateOffset = certificateOffset;
  image.header.ticketOffset = ticketOffset;
  image.header.titleMetadataOffset = titleMetadataOffset;
  image.header.contentOffset = contentOffset;
  image.header.footerOffset = footerOffset;
  image.storedEnd = footerOffset + image.header.footerSize;

  const auto sectionFits = [fileSize](std::uint64_t offset, std::uint64_t length, const char* what) -> Error {
    if (offset > fileSize || length > fileSize - offset) {
      return refuse(Code::CorruptHeader,
                    std::string("the ") + what + " at 0x" + std::to_string(offset) + " + 0x" +
                        std::to_string(length) + " leaves the file (" + std::to_string(fileSize) + " bytes)",
                    offset);
    }
    return {};
  };
  if (Error error = sectionFits(certificateOffset, image.header.certificateSize, "certificate chain");
      !error.ok()) {
    return failed<WadImage>(std::move(error));
  }
  if (Error error = sectionFits(ticketOffset, image.header.ticketSize, "ticket"); !error.ok()) {
    return failed<WadImage>(std::move(error));
  }
  if (Error error = sectionFits(titleMetadataOffset, image.header.titleMetadataSize, "TMD"); !error.ok()) {
    return failed<WadImage>(std::move(error));
  }
  if (Error error = sectionFits(contentOffset, image.header.contentSize, "content data"); !error.ok()) {
    return failed<WadImage>(std::move(error));
  }
  if (image.storedEnd > fileSize) {
    return failed<WadImage>(refuse(Code::CorruptHeader,
                                   "the footer at 0x" + std::to_string(footerOffset) + " + 0x" +
                                       std::to_string(image.header.footerSize) + " leaves the file (" +
                                       std::to_string(fileSize) + " bytes)",
                                   footerOffset));
  }
  if (image.header.titleMetadataSize < 0x1E4) {
    return failed<WadImage>(refuse(Code::CorruptHeader,
                                   "the TMD is " + std::to_string(image.header.titleMetadataSize) +
                                       " bytes; its main header alone is 0x1E4",
                                   titleMetadataOffset));
  }
  if (image.header.ticketSize < 0x1E4) {
    return failed<WadImage>(refuse(Code::CorruptHeader,
                                   "the ticket is " + std::to_string(image.header.ticketSize) +
                                       " bytes; the title id lives at 0x1DC and needs 0x1E4",
                                   ticketOffset));
  }

  // --- TMD ---
  const std::uint32_t signatureType = u32(bytes, titleMetadataOffset);
  if (signatureType != 0x00010001U) {
    return failed<WadImage>(refuse(Code::UnsupportedVersion,
                                   "the TMD signature type is 0x" + hexBytes(std::span<const std::uint8_t>(
                                       bytes.data() + titleMetadataOffset, 4)) +
                                       "; this reader handles RSA-2048 (0x00010001)",
                                   titleMetadataOffset));
  }
  WadTitle& title = image.title;
  title.issuer = ascii(bytes, titleMetadataOffset + 0x140, 0x40);
  title.version = bytes[titleMetadataOffset + 0x180];
  title.caCrlVersion = bytes[titleMetadataOffset + 0x181];
  title.signerCrlVersion = bytes[titleMetadataOffset + 0x182];
  title.vwii = bytes[titleMetadataOffset + 0x183];
  title.systemVersion = u64(bytes, titleMetadataOffset + 0x184);
  title.titleId = u64(bytes, titleMetadataOffset + 0x18C);
  title.titleType = u32(bytes, titleMetadataOffset + 0x194);
  title.groupId = u16(bytes, titleMetadataOffset + 0x198);
  title.region = u16(bytes, titleMetadataOffset + 0x19C);
  title.accessRights = u32(bytes, titleMetadataOffset + 0x1D8);
  title.titleVersion = u16(bytes, titleMetadataOffset + 0x1DC);
  title.contentCount = u16(bytes, titleMetadataOffset + 0x1DE);
  title.bootIndex = u16(bytes, titleMetadataOffset + 0x1E0);

  if (title.contentCount == 0) {
    return failed<WadImage>(refuse(Code::CorruptHeader, "the TMD declares no contents", titleMetadataOffset + 0x1DE));
  }
  if (title.contentCount > kMaxContents) {
    return failed<WadImage>(refuse(Code::CorruptHeader,
                                   "implausible content count " + std::to_string(title.contentCount) +
                                       " (this reader stops at " + std::to_string(kMaxContents) + ")",
                                   titleMetadataOffset + 0x1DE));
  }
  const std::uint64_t recordsEnd =
      static_cast<std::uint64_t>(titleMetadataOffset) + 0x1E4 + 36ull * title.contentCount;
  if (recordsEnd > static_cast<std::uint64_t>(titleMetadataOffset) + image.header.titleMetadataSize) {
    return failed<WadImage>(refuse(Code::CorruptHeader,
                                   "the TMD is " + std::to_string(image.header.titleMetadataSize) +
                                       " bytes but " + std::to_string(title.contentCount) +
                                       " content records need " + std::to_string(recordsEnd - titleMetadataOffset),
                                   titleMetadataOffset));
  }

  // --- contents ---
  const std::uint64_t regionEnd = static_cast<std::uint64_t>(contentOffset) + image.header.contentSize;
  std::uint64_t at = contentOffset;
  std::size_t normalCount = 0;
  std::size_t sharedCount = 0;
  for (std::size_t i = 0; i < title.contentCount; ++i) {
    const std::uint64_t recordOffset = titleMetadataOffset + 0x1E4 + 36ull * i;
    WadContent content;
    content.id = u32(bytes, recordOffset);
    content.index = u16(bytes, recordOffset + 4);
    content.type = u16(bytes, recordOffset + 6);
    content.size = u64(bytes, recordOffset + 8);
    for (std::size_t byte = 0; byte < content.sha1.size(); ++byte) {
      content.sha1[byte] = bytes[recordOffset + 16 + byte];
    }
    content.offset = at;
    content.bootContent = content.index == title.bootIndex;
    if (content.type == 0x8001) {
      content.shared = true;
      ++sharedCount;
    } else {
      ++normalCount;
    }
    if (content.size == 0) {
      image.notes.push_back("content " + std::to_string(content.index) + " declares size 0");
    }
    if (!inRange(at, content.size, fileSize)) {
      return failed<WadImage>(refuse(Code::CorruptHeader,
                                     "content " + std::to_string(content.index) + " at 0x" + std::to_string(at) +
                                         " + " + std::to_string(content.size) + " leaves the file",
                                     at));
    }
    if (at + content.size > regionEnd) {
      return failed<WadImage>(refuse(Code::CorruptHeader,
                                     "content " + std::to_string(content.index) + " at 0x" + std::to_string(at) +
                                         " + " + std::to_string(content.size) +
                                         " leaves the content region (ends 0x" + std::to_string(regionEnd) + ")",
                                     at));
    }
    content.shared = content.type == 0x8001;  // counted above
    image.contents.push_back(content);
    at = alignUp(at + content.size, kSectionAlign);
  }

  if (title.bootIndex >= title.contentCount) {
    image.notes.push_back("the TMD boot index " + std::to_string(title.bootIndex) +
                          " is not one of the " + std::to_string(title.contentCount) + " contents");
  }
  if (image.header.footerSize > 0) {
    const std::string stamp = ascii(bytes, footerOffset, std::min<std::uint64_t>(image.header.footerSize, 0x40));
    if (!stamp.empty()) image.notes.push_back("footer: \"" + stamp + "\"");
  }
  if (image.header.reserved != 0) {
    image.notes.push_back("header field 0x0C (documented as reserved/zero) is " +
                          std::to_string(image.header.reserved));
  }
  if (image.header.version != 0) {
    image.notes.push_back("WAD version is " + std::to_string(image.header.version) + " (usually 0)");
  }
  image.notes.push_back("contents: " + std::to_string(image.contents.size()) + " (" +
                        std::to_string(normalCount) + " normal, " + std::to_string(sharedCount) + " shared)" +
                        ", boot index " + std::to_string(title.bootIndex));
  return {.value = std::move(image)};
}

Result<std::vector<U8Member>> readU8(std::span<const std::uint8_t> bytes, std::size_t maxMembers) {
  if (bytes.size() < 0x20) {
    return failed<std::vector<U8Member>>(refuse(
        Code::TooSmall, "a U8 header is 0x20 bytes; the input is " + std::to_string(bytes.size()), 0));
  }
  if (u32(bytes, 0) != kU8Magic) {
    return failed<std::vector<U8Member>>(refuse(
        Code::BadSignature,
        "not a U8 archive: the magic is " + hexBytes(std::span<const std::uint8_t>(bytes.data(), 4)) +
            " (U8 is 55 AA 38 2D)",
        0));
  }
  const std::uint64_t root = u32(bytes, 4);
  const std::uint64_t dataOffset = u32(bytes, 12);
  if (root < 0x20 || !inRange(root, 12, bytes.size())) {
    return failed<std::vector<U8Member>>(
        refuse(Code::CorruptHeader, "U8 root node offset " + std::to_string(root) + " leaves the archive", root));
  }
  const std::uint32_t nodeCount = u32(bytes, root + 8);
  if (nodeCount == 0 || nodeCount > maxMembers) {
    return failed<std::vector<U8Member>>(refuse(
        Code::CorruptHeader,
        "implausible U8 node count " + std::to_string(nodeCount) + " (this reader stops at " +
            std::to_string(maxMembers) + ")",
        root + 8));
  }
  const std::uint64_t nodeTableEnd = root + 12ull * nodeCount;
  if (nodeTableEnd > dataOffset || dataOffset > bytes.size() || dataOffset < 0x20) {
    return failed<std::vector<U8Member>>(refuse(
        Code::CorruptHeader,
        "the U8 node/string table ends at 0x" + std::to_string(nodeTableEnd) + " but the data offset is 0x" +
            std::to_string(dataOffset),
        root));
  }
  std::vector<U8Node> nodes;
  nodes.reserve(nodeCount);
  for (std::size_t i = 0; i < nodeCount; ++i) {
    const std::uint64_t at = root + 12ull * i;
    const std::uint32_t raw = u32(bytes, at);
    U8Node node;
    node.type = static_cast<std::uint8_t>(raw >> 24);
    node.nameOffset = raw & 0x00FFFFFFu;
    node.value = u32(bytes, at + 4);
    node.size = u32(bytes, at + 8);
    nodes.push_back(node);
  }
  if (nodes[0].type != 1) {
    return failed<std::vector<U8Member>>(
        refuse(Code::CorruptHeader, "the U8 root node is not a directory", root));
  }
  std::vector<U8Member> members;
  Error error;
  U8Walker walker(bytes, std::move(nodes), nodeTableEnd, dataOffset, maxMembers);
  if (!walker.walk(&members, &error)) {
    return failed<std::vector<U8Member>>(std::move(error));
  }
  return {.value = std::move(members)};
}

Result<BrsarSummary> parseBrsar(std::span<const std::uint8_t> bytes, std::size_t maxNames) {
  if (bytes.size() < 0x40) {
    return failed<BrsarSummary>(refuse(
        Code::TooSmall, "a BRSAR header is 0x40 bytes; the input is " + std::to_string(bytes.size()), 0));
  }
  if (u32(bytes, 0) != kBrsarMagic) {
    return failed<BrsarSummary>(refuse(
        Code::BadSignature,
        "not a BRSAR: the magic is " + hexBytes(std::span<const std::uint8_t>(bytes.data(), 4)) + " (RSAR)",
        0));
  }
  if (u16(bytes, 4) != 0xFEFF) {
    return failed<BrsarSummary>(refuse(Code::UnsupportedVersion,
                                       "the BRSAR is little-endian or not a Revolution sound archive "
                                       "(BOM 0x" + hexBytes(std::span<const std::uint8_t>(bytes.data() + 4, 2)) +
                                           "); this reader handles the 0xFEFF big-endian layout",
                                       4));
  }
  BrsarSummary summary;
  summary.version = u16(bytes, 6);
  summary.fileSize = u32(bytes, 8);
  summary.headerSize = u16(bytes, 0x0C);
  summary.sectionCount = u16(bytes, 0x0E);
  if (summary.fileSize > bytes.size() || summary.fileSize < 0x40) {
    return failed<BrsarSummary>(refuse(Code::CorruptHeader,
                                       "the BRSAR declares " + std::to_string(summary.fileSize) +
                                           " bytes but " + std::to_string(bytes.size()) + " are present",
                                       8));
  }
  if (summary.headerSize != 0x40) {
    return failed<BrsarSummary>(refuse(Code::CorruptHeader,
                                       "BRSAR header size is " + std::to_string(summary.headerSize) +
                                           "; the documented value is 0x40",
                                       0x0C));
  }
  if (summary.sectionCount != 3) {
    return failed<BrsarSummary>(refuse(Code::UnsupportedVersion,
                                       "BRSAR declares " + std::to_string(summary.sectionCount) +
                                           " sections; this reader handles the 3-section SYMB/INFO/FILE layout",
                                       0x0E));
  }
  const std::uint64_t symbOffset = u32(bytes, 0x10);
  const std::uint64_t symbSize = u32(bytes, 0x14);
  const std::uint64_t infoOffset = u32(bytes, 0x18);
  const std::uint64_t infoSize = u32(bytes, 0x1C);
  const std::uint64_t fileOffset = u32(bytes, 0x20);
  const std::uint64_t fileSectionSize = u32(bytes, 0x24);
  const std::uint64_t declaredEnd = summary.fileSize;
  if (!inRange(symbOffset, symbSize, declaredEnd) || !inRange(infoOffset, infoSize, declaredEnd) ||
      !inRange(fileOffset, fileSectionSize, declaredEnd)) {
    return failed<BrsarSummary>(refuse(Code::CorruptHeader,
                                       "a BRSAR section leaves the archive (SYMB 0x" + std::to_string(symbOffset) +
                                           "+0x" + std::to_string(symbSize) + ", INFO 0x" +
                                           std::to_string(infoOffset) + "+0x" + std::to_string(infoSize) +
                                           ", FILE 0x" + std::to_string(fileOffset) + "+0x" +
                                           std::to_string(fileSectionSize) + ", file 0x" +
                                           std::to_string(declaredEnd) + ")",
                                       symbOffset));
  }
  if (!hasMagic(bytes, symbOffset, 0x53594D42U /*SYMB*/) || !hasMagic(bytes, infoOffset, 0x494E464FU /*INFO*/) ||
      !hasMagic(bytes, fileOffset, 0x46494C45U /*FILE*/)) {
    return failed<BrsarSummary>(refuse(Code::CorruptHeader,
                                       "the BRSAR section table does not name SYMB/INFO/FILE where it points",
                                       symbOffset));
  }
  if (symbSize < 12 || infoSize < 0x28 || fileSectionSize < 0x20) {
    return failed<BrsarSummary>(refuse(Code::CorruptHeader, "a BRSAR section is smaller than its header",
                                       infoOffset));
  }

  // --- SYMB file name table ---
  const std::uint64_t nameTable = symbOffset + 8 + u32(bytes, symbOffset + 8);
  if (!inRange(nameTable, 4, symbOffset + symbSize)) {
    return failed<BrsarSummary>(
        refuse(Code::CorruptHeader, "the BRSAR file name table leaves the SYMB section", nameTable));
  }
  const std::uint32_t nameCount = u32(bytes, nameTable);
  if (nameCount > maxNames) {
    return failed<BrsarSummary>(refuse(Code::CorruptHeader,
                                       "implausible BRSAR name count " + std::to_string(nameCount) +
                                           " (this reader stops at " + std::to_string(maxNames) + ")",
                                       nameTable));
  }
  if (!inRange(nameTable + 4, 4ull * nameCount, symbOffset + symbSize)) {
    return failed<BrsarSummary>(
        refuse(Code::CorruptHeader, "the BRSAR name offsets leave the SYMB section", nameTable));
  }
  summary.nameCount = nameCount;
  summary.names.reserve(nameCount);
  for (std::size_t i = 0; i < nameCount; ++i) {
    const std::uint64_t start = symbOffset + 8 + u32(bytes, nameTable + 4 + 4ull * i);
    if (start >= symbOffset + symbSize) {
      return failed<BrsarSummary>(
          refuse(Code::CorruptHeader, "a BRSAR name offset leaves the SYMB section", start));
    }
    std::uint64_t end = start;
    while (end < symbOffset + symbSize && bytes[end] != 0) ++end;
    if (end >= symbOffset + symbSize) {
      return failed<BrsarSummary>(
          refuse(Code::CorruptHeader, "a BRSAR symbol is not NUL-terminated inside SYMB", start));
    }
    if (end - start > kMaxNameBytes) {
      return failed<BrsarSummary>(refuse(Code::CorruptHeader, "a BRSAR symbol is implausibly long", start));
    }
    summary.names.emplace_back(reinterpret_cast<const char*>(bytes.data() + start), static_cast<std::size_t>(end - start));
  }

  // --- INFO file table ---
  const std::uint8_t fileTableType = bytes[infoOffset + 0x20];
  if (fileTableType != 1) {
    return failed<BrsarSummary>(refuse(Code::UnsupportedVersion,
                                       "the INFO file-table reference is an address (type " +
                                           std::to_string(fileTableType) + "), not an offset",
                                       infoOffset + 0x20));
  }
  const std::uint64_t fileTable = infoOffset + 8 + u32(bytes, infoOffset + 0x24);
  if (!inRange(fileTable, 4, infoOffset + infoSize)) {
    return failed<BrsarSummary>(
        refuse(Code::CorruptHeader, "the BRSAR file table leaves the INFO section", fileTable));
  }
  summary.fileCount = u32(bytes, fileTable);
  if (static_cast<std::uint64_t>(summary.fileCount) > maxNames * 16ull) {
    return failed<BrsarSummary>(refuse(Code::CorruptHeader,
                                       "implausible BRSAR file count " + std::to_string(summary.fileCount),
                                       fileTable));
  }

  // --- FILE census (the file table does not repeat the sizes; the bodies state their own) ---
  const std::uint64_t fileEnd = fileOffset + fileSectionSize;
  std::uint64_t at = fileOffset + 0x20;
  while (at + 0x20 <= fileEnd) {
    bool known = false;
    const WadAudioKind kind = kindOfMagic(u32(bytes, at), &known);
    const std::uint64_t size = declaredBodySize(bytes, at);
    if (known && size != 0 && at + size <= fileEnd) {
      switch (kind) {
        case WadAudioKind::JAudio2Sequence: ++summary.sequenceCount; break;
        case WadAudioKind::JAudio2Bank: ++summary.bankCount; break;
        case WadAudioKind::JAudio2WaveArchive: ++summary.waveArchiveCount; break;
        case WadAudioKind::JAudio2Wave: ++summary.waveCount; break;
        default: break;
      }
      at = alignUp(at + size, 0x20);
      continue;
    }
    at += 0x20;
  }
  return {.value = std::move(summary)};
}

Result<WadAudioDiscovery> discoverAudio(std::span<const std::uint8_t> blob, std::string_view nameHint) {
  WadAudioDiscovery discovery;
  const std::string container(nameHint);
  if (blob.size() < 4) {
    discovery.notes.push_back("no audio: the blob is " + std::to_string(blob.size()) + " bytes");
    return {.value = std::move(discovery)};
  }
  if (u32(blob, 0) == kU8Magic) {
    auto members = readU8(blob);
    if (!members.ok()) {
      return failed<WadAudioDiscovery>(std::move(members.error));
    }
    discovery.notes.push_back("U8 archive" + (container.empty() ? std::string() : " " + container) + ": " +
                              std::to_string(members.value.size()) + " members");
    bool brsarUnsupportedNoted = false;
    for (const auto& member : members.value) {
      const auto body = blob.subspan(static_cast<std::size_t>(member.offset), member.size);
      const std::string memberContainer = container.empty() ? member.path : container + "/" + member.path;
      if (body.size() >= 4 && u32(body, 0) == kBrsarMagic) {
        auto summary = parseBrsar(body);
        if (!summary.ok()) {
          discovery.notes.push_back("member \"" + member.path + "\" is a BRSAR this reader refused: " +
                                    summary.error.detail);
          continue;
        }
        appendBrsar(&discovery, member.path, memberContainer, member.offset, summary.value, false);
        if (!brsarUnsupportedNoted) {
          discovery.unsupported.push_back(
              "Wii JAudio2 (BRSAR) decoding is NOT implemented yet: the archive and its member census are "
              "identified, but RSEQ sequences, RBNK banks and RWSD waves are a different family from the "
              "GameCube BMS/BAA that the GC import path reads (docs/196 section 196.6)");
          brsarUnsupportedNoted = true;
        }
      }
    }
    if (!discovery.audioFound) {
      discovery.notes.push_back("no JAudio2/streamed audio signature in the U8 members");
    }
    return {.value = std::move(discovery)};
  }
  if (u32(blob, 0) == kBrsarMagic) {
    auto summary = parseBrsar(blob);
    if (!summary.ok()) return failed<WadAudioDiscovery>(std::move(summary.error));
    appendBrsar(&discovery, container, container, 0, summary.value, false);
    discovery.unsupported.push_back(
        "Wii JAudio2 (BRSAR) decoding is NOT implemented yet: the archive and its member census are "
        "identified, but RSEQ sequences, RBNK banks and RWSD waves are a different family from the "
        "GameCube BMS/BAA that the GC import path reads (docs/196 section 196.6)");
    return {.value = std::move(discovery)};
  }
  // A bare asset or a blob that embeds one: scan on 0x20 boundaries, where BRSAR bodies are placed.
  bool capped = false;
  for (std::uint64_t at = 0; at + 0x20 <= blob.size(); at += 0x20) {
    bool known = false;
    const WadAudioKind kind = kindOfMagic(u32(blob, at), &known);
    if (!known) continue;
    if (discovery.assets.size() >= kMaxAssets) {
      capped = true;
      break;
    }
    WadAudioAsset asset;
    asset.kind = kind;
    asset.container = container;
    asset.offset = at;
    asset.size = declaredBodySize(blob, at);
    discovery.assets.push_back(std::move(asset));
  }
  discovery.audioFound = !discovery.assets.empty();
  if (!discovery.audioFound) {
    discovery.notes.push_back("no JAudio2/streamed audio signature in " + std::to_string(blob.size()) + " bytes");
  } else if (capped) {
    discovery.notes.push_back("the asset scan stopped at " + std::to_string(kMaxAssets) + " entries");
  }
  return {.value = std::move(discovery)};
}

Result<WadAudioDiscovery> discoverWadAudio(const WadImage& wad, std::span<const std::uint8_t> bytes) {
  WadAudioDiscovery discovery;
  if (wad.contents.empty()) {
    discovery.notes.push_back("the WAD has no contents");
    return {.value = std::move(discovery)};
  }
  std::size_t matching = 0;
  std::size_t mismatching = 0;
  for (const auto& content : wad.contents) {
    if (!inRange(content.offset, content.size, bytes.size())) {
      return failed<WadAudioDiscovery>(refuse(Code::CorruptHeader,
                                              "content " + std::to_string(content.index) +
                                                  " is outside the bytes handed to discovery",
                                              content.offset));
    }
    const auto body = bytes.subspan(static_cast<std::size_t>(content.offset), static_cast<std::size_t>(content.size));
    if (sha1(body) == content.sha1) {
      ++matching;
    } else {
      ++mismatching;
    }
  }
  if (matching == 0) {
    discovery.contentsEncrypted = true;
    discovery.notes.push_back("content data is AES-128-CBC encrypted: 0 of " + std::to_string(mismatching) +
                              " contents match their TMD SHA-1, so no audio is visible in the stored bytes");
    discovery.unsupported.push_back(
        "retail WAD contents are encrypted with the ticket's title key: call decryptWadContents with the "
        "console common key first, then discoverWadAudio on the decrypted contents (docs/196 section 196.5)");
    return {.value = std::move(discovery)};
  }
  if (mismatching > 0) {
    discovery.notes.push_back(std::to_string(mismatching) + " of " + std::to_string(wad.contents.size()) +
                              " contents do NOT match their TMD SHA-1 (mixed plaintext/encrypted WAD)");
  }
  for (const auto& content : wad.contents) {
    const auto body = bytes.subspan(static_cast<std::size_t>(content.offset), static_cast<std::size_t>(content.size));
    const std::string contentName = "content " + std::to_string(content.index);
    auto inner = discoverAudio(body, contentName);
    if (!inner.ok()) {
      discovery.notes.push_back(contentName + ": " + inner.error.detail);
      continue;
    }
    for (auto& asset : inner.value.assets) {
      asset.sharedContent = content.shared;
      discovery.assets.push_back(std::move(asset));
    }
    discovery.notes.insert(discovery.notes.end(), inner.value.notes.begin(), inner.value.notes.end());
    discovery.unsupported.insert(discovery.unsupported.end(), inner.value.unsupported.begin(),
                                 inner.value.unsupported.end());
    discovery.audioFound = discovery.audioFound || inner.value.audioFound;
  }
  return {.value = std::move(discovery)};
}

bool WadKeys::valid() const noexcept {
  for (const auto byte : commonKey) {
    if (byte != 0) return true;
  }
  return false;
}

Result<WadDecryption> decryptWadContents(const WadImage& wad, std::span<const std::uint8_t> bytes,
                                         const WadKeys& keys) {
  if (!keys.valid()) {
    return failed<WadDecryption>(refuse(
        Code::UnsupportedValue,
        "no Wii common key was supplied: retail WAD contents are AES-128-CBC encrypted and the key is the "
        "caller's to provide (this build compiles none in)",
        0));
  }
  const std::uint64_t ticketOffset = wad.header.ticketOffset;
  if (!inRange(ticketOffset + 0x1BF, 16, bytes.size()) || !inRange(ticketOffset + 0x1DC, 8, bytes.size())) {
    return failed<WadDecryption>(
        refuse(Code::CorruptHeader, "the ticket is too small for its encrypted title key / title id", ticketOffset));
  }
  // The IV for the title key is the 8-byte title id followed by eight zero bytes (WiiBrew "Ticket").
  std::array<std::uint8_t, 16> titleKeyIv{};
  for (std::size_t i = 0; i < 8; ++i) titleKeyIv[i] = bytes[ticketOffset + 0x1DC + i];
  std::array<std::uint8_t, 16> encryptedTitleKey{};
  for (std::size_t i = 0; i < 16; ++i) encryptedTitleKey[i] = bytes[ticketOffset + 0x1BF + i];
  const auto titleKey = aes128CbcDecrypt(encryptedTitleKey, keys.commonKey, titleKeyIv);

  WadDecryption decryption;
  decryption.titleKeyDecrypted = true;
  decryption.notes.push_back("title key decrypted from the ticket with the supplied common key");

  std::size_t verified = 0;
  for (const auto& content : wad.contents) {
    // The stored ciphertext is the plaintext rounded up to a whole AES block; the extra bytes live in
    // the content's 0x40-aligned slot.
    const std::uint64_t cipherSize = alignUp(content.size, 16);
    if (!inRange(content.offset, cipherSize, bytes.size())) {
      return failed<WadDecryption>(refuse(Code::CorruptHeader,
                                          "content " + std::to_string(content.index) +
                                              " ciphertext leaves the file",
                                          content.offset));
    }
    std::array<std::uint8_t, 16> iv{};
    iv[0] = static_cast<std::uint8_t>((content.index >> 8) & 0xFFu);
    iv[1] = static_cast<std::uint8_t>(content.index & 0xFFu);
    const auto body = bytes.subspan(static_cast<std::size_t>(content.offset), static_cast<std::size_t>(cipherSize));
    const auto plain = aes128CbcDecrypt(body, titleKey, iv);

    WadDecryptedContent entry;
    entry.index = content.index;
    entry.bytes.assign(plain.begin(), plain.begin() + static_cast<std::ptrdiff_t>(content.size));
    entry.sha1Verified = sha1(entry.bytes) == content.sha1;
    if (entry.sha1Verified) ++verified;
    decryption.contents.push_back(std::move(entry));
  }
  if (verified == decryption.contents.size()) {
    decryption.notes.push_back("all " + std::to_string(verified) +
                               " contents verified against their TMD SHA-1: the supplied key is right");
  } else {
    decryption.notes.push_back(std::to_string(verified) + " of " + std::to_string(decryption.contents.size()) +
                               " contents match their TMD SHA-1: the supplied common key does NOT open this WAD");
  }
  return {.value = std::move(decryption)};
}

}  // namespace akseq::codec::wad
