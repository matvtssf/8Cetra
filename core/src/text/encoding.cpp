#include "akseq/text/encoding.h"

namespace akseq::text {
namespace {

SystemCodePageDecoder g_decoder = nullptr;

}  // namespace

bool isAscii(std::string_view bytes) noexcept {
  for (const char c : bytes) {
    if (static_cast<unsigned char>(c) >= 0x80) return false;
  }
  return true;
}

bool isValidUtf8(std::string_view bytes) noexcept {
  std::size_t i = 0;
  const std::size_t n = bytes.size();
  while (i < n) {
    const auto lead = static_cast<unsigned char>(bytes[i]);

    std::size_t extra = 0;
    std::uint32_t codePoint = 0;
    if (lead < 0x80) {
      ++i;
      continue;
    } else if ((lead & 0xE0) == 0xC0) {
      extra = 1;
      codePoint = lead & 0x1Fu;
    } else if ((lead & 0xF0) == 0xE0) {
      extra = 2;
      codePoint = lead & 0x0Fu;
    } else if ((lead & 0xF8) == 0xF0) {
      extra = 3;
      codePoint = lead & 0x07u;
    } else {
      return false;  // 0x80..0xBF as a lead, or 0xF8..0xFF
    }

    if (i + extra >= n) return false;  // truncated
    for (std::size_t k = 1; k <= extra; ++k) {
      const auto continuation = static_cast<unsigned char>(bytes[i + k]);
      if ((continuation & 0xC0) != 0x80) return false;
      codePoint = (codePoint << 6) | (continuation & 0x3Fu);
    }

    // Overlong: the shortest form for this code point must have been used.
    if (extra == 1 && codePoint < 0x80) return false;
    if (extra == 2 && codePoint < 0x800) return false;
    if (extra == 3 && codePoint < 0x10000) return false;
    // Surrogates are not valid UTF-8, even though CESU-8 encodes them.
    if (codePoint >= 0xD800 && codePoint <= 0xDFFF) return false;
    // Beyond U+10FFFF.
    if (codePoint > 0x10FFFF) return false;

    i += extra + 1;
  }
  return true;
}

TagEncoding tagEncoding(bool declaresUtf8) noexcept {
  return declaresUtf8 ? TagEncoding::Utf8 : TagEncoding::SystemCodePage;
}

void setSystemCodePageDecoder(SystemCodePageDecoder decoder) noexcept { g_decoder = decoder; }

SystemCodePageDecoder systemCodePageDecoder() noexcept { return g_decoder; }

std::string toUtf8(std::string_view bytes, TagEncoding encoding) {
  // ASCII is every encoding at once, so nothing needs converting and nothing can be got wrong.
  if (bytes.empty() || isAscii(bytes)) return std::string(bytes);

  if (encoding == TagEncoding::Utf8 && isValidUtf8(bytes)) return std::string(bytes);

  if (g_decoder != nullptr) {
    std::string converted = g_decoder(bytes);
    if (!converted.empty() || bytes.empty()) return converted;
  }

  // No decoder, or it could not convert: hand the bytes back unchanged rather than substituting
  // replacement characters. A caller can then say "this text could not be decoded" honestly, and a
  // re-encode of what it was given is still the original file.
  return std::string(bytes);
}

}  // namespace akseq::text
