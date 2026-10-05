// Akao Sequencer — text encoding (docs/07 §7.1, the format/encoding bridge).
//
// PSF tags are in the system code page unless the file declares `utf8=1`, and historical PSF files
// are Shift-JIS. The app read every tag as UTF-8, so a Japanese tag became mojibake.
//
// MEASURED FIRST, because it changes what this is: all 90 files in the FF7 fixture set have ZERO bytes
// >= 0x80 in their tags. So this is not a fix for the user's current data - it is insurance for files
// they might obtain later, and the test says so rather than implying a bug was repaired.
//
// The strictness of the validator is the point of most of these checks. A permissive UTF-8 check
// accepts overlong forms, CESU-8 surrogates and truncated sequences, and a decoder that accepts those
// hands its caller a string that cannot be re-encoded.
//
// Fixture-free: bytes in, decision out.

#include "akseq/text/encoding.h"

#include <cstdio>
#include <string>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", what.c_str());
  }
}

// Bytes as a string, spelled out so the test shows what it is testing.
std::string bytes(std::initializer_list<int> values) {
  std::string out;
  for (const int v : values) out.push_back(static_cast<char>(static_cast<unsigned char>(v)));
  return out;
}

// A stand-in for the host's system-code-page decoder: maps one known Shift-JIS sequence so the seam
// can be exercised without a platform. It is deliberately trivial - what is under test is that the
// seam is consulted at the right times, not that Shift-JIS works.
std::string fakeDecoder(std::string_view input) {
  // "テスト" in Shift-JIS is 83 65 83 58 83 67.
  if (input == bytes({0x83, 0x65, 0x83, 0x58, 0x83, 0x67})) {
    return "\xE3\x83\x86\xE3\x82\xB9\xE3\x83\x88";  // U+30C6 U+30B9 U+30C8
  }
  return {};
}

}  // namespace

int main() {
  std::printf("encoding: the PSF tag code-page bridge\n");
  using namespace akseq::text;

  std::printf("[1] ASCII is recognised, and is every encoding at once\n");
  check(isAscii("The Prelude"), "a plain name is ASCII");
  check(isAscii(""), "the empty string is ASCII");
  check(!isAscii(bytes({0x80})), "a single high byte is not ASCII");
  check(!isAscii(std::string("a") + bytes({0xC3, 0xA9})), "UTF-8 e-acute is not ASCII");

  std::printf("[2] valid UTF-8 is accepted\n");
  check(isValidUtf8(""), "the empty string is valid");
  check(isValidUtf8("plain ascii"), "ASCII is valid");
  check(isValidUtf8(bytes({0xC3, 0xA9})), "2-byte: e-acute");
  check(isValidUtf8(bytes({0xE3, 0x83, 0x86})), "3-byte: katakana te");
  check(isValidUtf8(bytes({0xF0, 0x9F, 0x98, 0x80})), "4-byte: an emoji");
  check(isValidUtf8(bytes({0xF4, 0x8F, 0xBF, 0xBF})), "4-byte: U+10FFFF, the last code point");
  check(isValidUtf8(bytes({0x7F})), "0x7F is the last single-byte code point");

  std::printf("[3] invalid UTF-8 is REJECTED, which is the whole point\n");
  check(!isValidUtf8(bytes({0x80})), "a lone continuation byte");
  check(!isValidUtf8(bytes({0xBF})), "a lone continuation byte at the top of the range");
  check(!isValidUtf8(bytes({0xC0, 0x80})), "overlong NUL (2-byte form of U+0000)");
  check(!isValidUtf8(bytes({0xC1, 0xBF})), "overlong 2-byte form of U+007F");
  check(!isValidUtf8(bytes({0xE0, 0x80, 0x80})), "overlong 3-byte form");
  check(!isValidUtf8(bytes({0xF0, 0x80, 0x80, 0x80})), "overlong 4-byte form");
  check(!isValidUtf8(bytes({0xED, 0xA0, 0x80})), "CESU-8 surrogate U+D800 is not UTF-8");
  check(!isValidUtf8(bytes({0xED, 0xBF, 0xBF})), "CESU-8 surrogate U+DFFF is not UTF-8");
  check(!isValidUtf8(bytes({0xF4, 0x90, 0x80, 0x80})), "U+110000, past the last code point");
  check(!isValidUtf8(bytes({0xF5, 0x80, 0x80, 0x80})), "a lead byte above 0xF4");
  check(!isValidUtf8(bytes({0xFF})), "0xFF is never valid");
  check(!isValidUtf8(bytes({0xFE})), "0xFE is never valid");
  check(!isValidUtf8(bytes({0xC3})), "a truncated 2-byte sequence");
  check(!isValidUtf8(bytes({0xE3, 0x83})), "a truncated 3-byte sequence");
  check(!isValidUtf8(bytes({0xF0, 0x9F, 0x98})), "a truncated 4-byte sequence");
  check(!isValidUtf8(bytes({0xC3, 0x28})), "a 2-byte lead followed by an ASCII byte");
  check(!isValidUtf8(bytes({0xE3, 0x83, 0x28})), "a 3-byte sequence with a bad third byte");
  check(!isValidUtf8(std::string("good") + bytes({0x80}) + "then"), "valid text with a bad byte in it");

  std::printf("[4] the encoding rule is the spec's, not a guess\n");
  check(tagEncoding(true) == TagEncoding::Utf8, "utf8=1 means UTF-8");
  check(tagEncoding(false) == TagEncoding::SystemCodePage,
        "without the flag, the system code page - which is what historical PSF files are in");

  std::printf("[5] ASCII short-circuits every encoding\n");
  check(toUtf8("The Prelude", TagEncoding::Utf8) == "The Prelude", "ASCII passes through as UTF-8");
  check(toUtf8("The Prelude", TagEncoding::SystemCodePage) == "The Prelude",
        "ASCII passes through as the code page too, with no decoder installed");

  std::printf("[6] the host decoder is consulted only when it should be\n");
  // With no decoder installed, a non-ASCII code-page string must come back UNCHANGED rather than
  // mangled: substituting replacement characters would lose the ability to write it back.
  const std::string sjis = bytes({0x83, 0x65, 0x83, 0x58, 0x83, 0x67});
  check(systemCodePageDecoder() == nullptr, "no decoder is installed by default");
  check(toUtf8(sjis, TagEncoding::SystemCodePage) == sjis,
        "with no decoder, code-page bytes are returned unchanged, not mangled");
  check(toUtf8(sjis, TagEncoding::Utf8) == sjis,
        "bytes declared UTF-8 that are NOT valid UTF-8 fall back rather than being passed as text");

  setSystemCodePageDecoder(&fakeDecoder);
  check(systemCodePageDecoder() == &fakeDecoder, "the decoder can be installed");
  const std::string decoded = toUtf8(sjis, TagEncoding::SystemCodePage);
  check(decoded != sjis, "with a decoder, code-page bytes are converted");
  check(isValidUtf8(decoded), "and the result is valid UTF-8");
  check(decoded.size() == 9, "three 3-byte characters");
  // A valid UTF-8 string must NOT be sent through the code-page decoder even when one is installed.
  const std::string utf8 = bytes({0xE3, 0x83, 0x86});
  check(toUtf8(utf8, TagEncoding::Utf8) == utf8, "valid UTF-8 is passed through, not re-decoded");
  setSystemCodePageDecoder(nullptr);

  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
