// Akao Sequencer — N64 ROM container tests (N5a): byte order, header probe, Yaz0.
//
// Synthetic only: no game ROM, no fixture, CI-runnable. Each check states what a deliberate break does to it
// (AGENTS §5): a probe that trusts file names fails the v64/n64 cases; a normaliser with the two swap arms
// exchanged fails the cross-order checks; a Yaz0 decoder that forgets the extended-length rule fails the
// >0x11-length back-reference case; an over-read shows up as a refusal with the wrong code.

#include "akseq/codec/n64/n64_rom.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <span>
#include <string>
#include <vector>

namespace {

int gFailures = 0;

void check(bool ok, const std::string& what) {
  if (ok) {
    std::printf("PASS %s\n", what.c_str());
  } else {
    std::printf("FAIL %s\n", what.c_str());
    ++gFailures;
  }
}

std::vector<std::uint8_t> toOrder(std::vector<std::uint8_t> canonical, akseq::codec::n64::N64RomOrder order) {
  switch (order) {
    case akseq::codec::n64::N64RomOrder::V64:
      for (std::size_t i = 0; i + 1 < canonical.size(); i += 2) std::swap(canonical[i], canonical[i + 1]);
      break;
    case akseq::codec::n64::N64RomOrder::N64:
      for (std::size_t i = 0; i + 3 < canonical.size(); i += 4) {
        std::swap(canonical[i], canonical[i + 3]);
        std::swap(canonical[i + 1], canonical[i + 2]);
      }
      break;
    case akseq::codec::n64::N64RomOrder::Z64:
    case akseq::codec::n64::N64RomOrder::Unknown:
      break;
  }
  return canonical;
}

// Build a canonical .z64 header (big-endian fields), then convert it to the requested dump order. The real
// fixture is exactly such a header byte-swapped, so the probe and normaliser are tested against the same law
// they implement rather than a hand-permuted variant.
std::vector<std::uint8_t> makeHeader(const char* title, const char* gameCode, std::uint8_t version,
                                     akseq::codec::n64::N64RomOrder order) {
  std::vector<std::uint8_t> canonical(0x40, 0);
  canonical[0x00] = 0x80; canonical[0x01] = 0x37; canonical[0x02] = 0x12; canonical[0x03] = 0x40;
  canonical[0x04] = 0x00; canonical[0x05] = 0x00; canonical[0x06] = 0x00; canonical[0x07] = 0x0F;
  canonical[0x08] = 0x80; canonical[0x09] = 0x00; canonical[0x0A] = 0x10; canonical[0x0B] = 0x00;
  std::memcpy(canonical.data() + 0x20, title, std::strlen(title));
  std::memcpy(canonical.data() + 0x3B, gameCode, 4);
  canonical[0x3F] = version;
  return toOrder(std::move(canonical), order);
}

// A deliberately simple Yaz0 encoder used only by the test: emits literals / back-references from a plan.
struct Token {
  enum class Kind { Literal, Copy } kind;
  std::uint8_t byte = 0;  // Literal
  int distance = 0;       // Copy
  int length = 0;         // Copy
};

std::vector<std::uint8_t> encodeYaz0(const std::vector<std::uint8_t>& plain,
                                     const std::vector<Token>& tokens) {
  std::vector<std::uint8_t> out;
  out.insert(out.end(), {'Y', 'a', 'z', '0'});
  out.push_back(static_cast<std::uint8_t>(plain.size() >> 24));
  out.push_back(static_cast<std::uint8_t>(plain.size() >> 16));
  out.push_back(static_cast<std::uint8_t>(plain.size() >> 8));
  out.push_back(static_cast<std::uint8_t>(plain.size()));
  for (int i = 0; i < 8; ++i) out.push_back(0);
  std::size_t emitted = 0;
  for (std::size_t first = 0; first < tokens.size(); first += 8) {
    const std::size_t count = (tokens.size() - first < 8) ? tokens.size() - first : 8;
    const std::size_t controlPos = out.size();
    out.push_back(0);
    std::uint8_t control = 0;
    for (std::size_t k = 0; k < count; ++k) {
      const Token& token = tokens[first + k];
      if (token.kind == Token::Kind::Literal) {
        control |= static_cast<std::uint8_t>(0x80u >> k);
        out.push_back(token.byte);
        ++emitted;
      } else {
        const int length = token.length;
        const int distance = token.distance;
        if (length >= 0x12) {
          out.push_back(static_cast<std::uint8_t>((distance - 1) >> 8));
          out.push_back(static_cast<std::uint8_t>((distance - 1) & 0xFF));
          out.push_back(static_cast<std::uint8_t>(length - 0x12));
        } else {
          out.push_back(static_cast<std::uint8_t>(((length - 2) << 4) | ((distance - 1) >> 8)));
          out.push_back(static_cast<std::uint8_t>((distance - 1) & 0xFF));
        }
        emitted += static_cast<std::size_t>(length);
      }
    }
    out[controlPos] = control;
  }
  (void)emitted;
  return out;
}

std::vector<Token> literals(std::span<const std::uint8_t> bytes) {
  std::vector<Token> out;
  for (const std::uint8_t b : bytes) out.push_back(Token{Token::Kind::Literal, b, 0, 0});
  return out;
}

}  // namespace

int main() {
  // ---- probe: all three documented orders, from the bytes alone ----
  {
    const auto z = makeHeader("SUPER MARIO 64", "NSME", 0, akseq::codec::n64::N64RomOrder::Z64);
    const auto v = makeHeader("THE LEGEND OF ZELDA", "CZLE", 1, akseq::codec::n64::N64RomOrder::V64);
    const auto n = makeHeader("TEST", "ABCD", 0, akseq::codec::n64::N64RomOrder::N64);
    const auto pz = akseq::codec::n64::probeN64Rom(z);
    const auto pv = akseq::codec::n64::probeN64Rom(v);
    const auto pn = akseq::codec::n64::probeN64Rom(n);
    check(pz.order == akseq::codec::n64::N64RomOrder::Z64 &&
              pv.order == akseq::codec::n64::N64RomOrder::V64 &&
              pn.order == akseq::codec::n64::N64RomOrder::N64,
          "probe: z64/v64/n64 identified from the magic bytes (a name-trusting probe fails here)");
    check(pz.gameCode == "NSME" && pv.gameCode == "CZLE", "probe: game code read in the console's order");
    check(pz.title == "SUPER MARIO 64" && pv.title == "THE LEGEND OF ZELDA", "probe: title trimmed");
    check(pz.clockRate == 0x0000000F && pz.entryPoint == 0x80001000,
          "probe: clock rate and entry point big-endian");
    check(pv.version == 1, "probe: version byte 0x3F");
    std::vector<std::uint8_t> bad{0x00, 0x01, 0x02, 0x03};
    check(akseq::codec::n64::probeN64Rom(bad).order == akseq::codec::n64::N64RomOrder::Unknown,
          "probe: unrecognised magic refuses");
  }

  // ---- normalise: v64 -> z64 and n64 -> z64 produce the SAME canonical header ----
  {
    const auto canonical =
        makeHeader("THE LEGEND OF ZELDA", "CZLE", 1, akseq::codec::n64::N64RomOrder::Z64);
    const auto v = toOrder(canonical, akseq::codec::n64::N64RomOrder::V64);
    const auto n = toOrder(canonical, akseq::codec::n64::N64RomOrder::N64);
    const auto fromV = akseq::codec::n64::normaliseN64Rom(v, akseq::codec::n64::N64RomOrder::V64);
    const auto fromN = akseq::codec::n64::normaliseN64Rom(n, akseq::codec::n64::N64RomOrder::N64);
    check(fromV == canonical, "normalise: v64 swaps to the console order");
    check(fromN == canonical, "normalise: n64 word-swap reverses to the console order");
    check(akseq::codec::n64::normaliseN64Rom(canonical, akseq::codec::n64::N64RomOrder::Z64) == canonical,
          "normalise: z64 is a copy");
  }

  // ---- Yaz0: literals only, an overlapping short copy, and the extended-length back-reference ----
  {
    const std::vector<std::uint8_t> plain{'A', 'B', 'C', 'A', 'B', 'C', 'A', 'B', 'C'};
    auto tokens = literals(std::span<const std::uint8_t>(plain.data(), 3));
    tokens.push_back(Token{Token::Kind::Copy, 0, 3, 6});
    const auto blob = encodeYaz0(plain, tokens);
    akseq::codec::n64::Yaz0Stats stats;
    const auto decoded = akseq::codec::n64::yaz0Decompress(blob, &stats);
    check(decoded.ok() && decoded.value == plain, "yaz0: literal + back-reference decodes exactly");
    check(stats.copies == 1 && stats.literals == 3 && stats.decompressedBytes == plain.size(),
          "yaz0: statistics (1 copy, 3 literals)");
  }
  {
    const std::vector<std::uint8_t> plain(24, 'A');
    auto tokens = literals(std::span<const std::uint8_t>(plain.data(), 1));
    tokens.push_back(Token{Token::Kind::Copy, 0, 1, 23});  // overlapping distance-1 copy (RLE)
    const auto blob = encodeYaz0(plain, tokens);
    const auto decoded = akseq::codec::n64::yaz0Decompress(blob);
    check(decoded.ok() && decoded.value == plain, "yaz0: overlapping copy is legal and required (RLE case)");
  }
  {
    // A literal run followed by a copy with length 0x12 (the extended form): a decoder that ignores
    // (b1>>4)==0 reads length 2 and produces the wrong bytes.
    std::vector<std::uint8_t> plain(4 + 0x12, 0x5A);
    auto tokens = literals(std::span<const std::uint8_t>(plain.data(), 4));
    tokens.push_back(Token{Token::Kind::Copy, 0, 4, 0x12});
    const auto blob = encodeYaz0(plain, tokens);
    const auto decoded = akseq::codec::n64::yaz0Decompress(blob);
    check(decoded.ok() && decoded.value == plain, "yaz0: extended-length back-reference (0x12)");
  }

  // ---- Yaz0 refusals, all named ----
  {
    auto tooSmall = std::vector<std::uint8_t>{'Y', 'a', 'z', '0', 0, 0};
    const auto r1 = akseq::codec::n64::yaz0Decompress(tooSmall);
    const std::vector<std::uint8_t> badMagic(0x10, 0);
    const auto r2 = akseq::codec::n64::yaz0Decompress(badMagic);
    const std::vector<std::uint8_t> plain{'A'};
    auto truncated = encodeYaz0(plain, literals(std::span<const std::uint8_t>(plain.data(), 1)));
    truncated.resize(truncated.size() - 1);
    const auto r3 = akseq::codec::n64::yaz0Decompress(truncated);
    auto overrun = encodeYaz0(plain, literals(std::span<const std::uint8_t>(plain.data(), 1)));
    overrun[4] = 0;
    overrun[5] = 0;
    overrun[6] = 0;
    overrun[7] = 2;
    const auto r4 = akseq::codec::n64::yaz0Decompress(overrun);
    std::vector<std::uint8_t> bomb(0x10, 0);
    std::memcpy(bomb.data(), "Yaz0", 4);
    bomb[4] = 0x7F;
    const auto r5 = akseq::codec::n64::yaz0Decompress(bomb);
    check(!r1.ok() && r1.error.code == akseq::base::Code::TooSmall, "yaz0: short header -> TooSmall");
    check(!r2.ok() && r2.error.code == akseq::base::Code::BadSignature, "yaz0: bad magic -> BadSignature");
    check(!r3.ok() && r3.error.code == akseq::base::Code::CorruptHeader, "yaz0: truncated stream -> CorruptHeader");
    check(!r4.ok() && r4.error.code == akseq::base::Code::CorruptHeader,
          "yaz0: output overrun -> CorruptHeader");
    check(!r5.ok() && r5.error.code == akseq::base::Code::CorruptHeader,
          "yaz0: declared size beyond the limit -> CorruptHeader");
  }

  if (gFailures == 0) {
    std::printf("n64_rom: PASS (all checks)\n");
    return 0;
  }
  std::printf("n64_rom: FAIL (%d checks)\n", gFailures);
  return 1;
}
