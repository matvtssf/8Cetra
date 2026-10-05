// Known-answer tests for engine-wide utilities.
//
// SHA-256 is checked against the published FIPS 180-4 vectors, so the digest primitive does not
// rest on our own reading of the algorithm. Also checks that chunked updates agree with one-shot
// updates, which is where buffering bugs actually live.
//
// Needs no fixtures. Exit codes: 0 pass, 1 failure.

#include "akseq/base/sha256.h"

#include <cstdio>
#include <string>

using akseq::base::Sha256;

namespace {

int g_pass = 0;
int g_fail = 0;

void check(const std::string& what, const std::string& got, const std::string& want) {
  if (got == want) {
    ++g_pass;
    std::printf("  [ ok ] %s\n", what.c_str());
  } else {
    ++g_fail;
    std::printf("  [FAIL] %s\n         got  %s\n         want %s\n", what.c_str(), got.c_str(),
                want.c_str());
  }
}

}  // namespace

int main() {
  std::printf("utility known-answer tests\n\n");

  // Published SHA-256 test vectors.
  check("SHA-256 of the empty string", Sha256::hexOf(std::string_view{}),
        "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
  check("SHA-256 of \"abc\"", Sha256::hexOf(std::string_view{"abc"}),
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  check("SHA-256 of the 56-byte two-block vector",
        Sha256::hexOf(std::string_view{"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"}),
        "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
  check("SHA-256 of 64 x 'a' (exactly one block)",
        Sha256::hexOf(std::string(64, 'a')),
        "ffe054fe7ae0cb6dc65c3af9b61d5209f439851db43d0ba5997337df154668eb");
  check("SHA-256 of one million x 'a'",
        Sha256::hexOf(std::string(1000000, 'a')),
        "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");

  // Chunked updates must agree with one-shot updates: this exercises the block buffering,
  // including the boundary cases where a chunk ends mid-block.
  {
    const std::string text = "Akao Sequencer content digest boundary test - 0123456789";
    const std::string oneShot = Sha256::hexOf(text);
    bool allAgree = true;
    for (std::size_t chunk : {std::size_t{1}, std::size_t{7}, std::size_t{55}, std::size_t{56},
                             std::size_t{57}, std::size_t{63}, std::size_t{64}, std::size_t{65}}) {
      Sha256 hasher;
      for (std::size_t i = 0; i < text.size(); i += chunk) {
        hasher.update(std::string_view(text).substr(i, chunk));
      }
      if (hasher.hex() != oneShot) allAgree = false;
    }
    check("chunked updates match the one-shot digest", allAgree ? "agree" : "disagree", "agree");
  }

  // Raw-byte overload must agree with the text overload.
  {
    const std::string text = "bytes";
    const auto bytes = std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(text.data()), text.size());
    check("byte-span and string overloads agree", Sha256::hexOf(bytes), Sha256::hexOf(text));
  }

  std::printf("\n----------------------------------------\n");
  std::printf("utility tests: %d passed, %d failed\n", g_pass, g_fail);
  return g_fail == 0 ? 0 : 1;
}
