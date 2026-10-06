// Known-answer tests for engine-wide utilities.
//
// SHA-256 is checked against the published FIPS 180-4 vectors, so the digest primitive does not
// rest on our own reading of the algorithm. Also checks that chunked updates agree with one-shot
// updates, which is where buffering bugs actually live.
//
// Needs no fixtures. Exit codes: 0 pass, 1 failure.

#include "akseq/base/sha256.h"
#include "akseq/codec/akao/akao_seq.h"

#include <cstdio>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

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

  // ---- the AKAO decoder's DRUM KEY RULE ----------------------------------------------------------
  //
  // A drum track's note bytes do NOT select a pitch through the octave register: VGMTrans fixes them to
  // octave 2, so the key is `24 + note/11` whatever 0xA5/0xA6/0xA7 last set. Ours was unconditional
  // `octave*12 + note/11`, which put every drum note one or two octaves out. Measured against the
  // reference: 23 of the 90 FF7 files diverged, and EVERY divergence was a drum note, off by a whole 12
  // or 24. Playback survived it by accident - the player reads `key % 12` for its drum records - but the
  // piano roll, the editor and any MIDI export treat the key as absolute.
  //
  // The image below is hand-built so the rule is checkable with no fixture, and its two tracks differ
  // ONLY by the 0xEC DrumOn, so the check cannot pass for the wrong reason. Both tracks set Octave 3
  // first, which is what made the old code wrong.
  {
    std::vector<std::uint8_t> image(0x60, 0);
    image[0] = 'A';
    image[1] = 'K';
    image[2] = 'A';
    image[3] = 'O';
    image[6] = 0x50;  // size = 0x50, so the sequence is 0x60 long - the whole image
    image[0x10] = 0x03;  // two tracks
    // Track pointers are relative to one past their own slot: table at 0x14, tracks at 0x1C and 0x24.
    image[0x14] = 6;   // 0x16 + 6 = 0x1C
    image[0x16] = 12;  // 0x18 + 12 = 0x24

    // Track 1: Octave 3, note, End. No drum kit.
    image[0x1C] = 0xA5;
    image[0x1D] = 0x03;
    image[0x1E] = 0x0B;  // relative key 1
    image[0x1F] = 0xA0;

    // Track 2: Octave 3, DrumOn, note, DrumOff, note, End.
    image[0x24] = 0xA5;
    image[0x25] = 0x03;
    image[0x26] = 0xEC;
    image[0x27] = 0x00;  // the kit's relative offset; the decoder does not resolve it
    image[0x28] = 0x00;
    image[0x29] = 0x0B;
    image[0x2A] = 0xED;  // DrumOff
    image[0x2B] = 0x0B;
    image[0x2C] = 0xA0;

    const auto decoded = akseq::codec::akao::decode(image, 0);
    if (!decoded.ok()) {
      check("the synthetic AKAO image decodes", std::string(akseq::base::codeName(decoded.error.code)),
            "ok");
    } else {
      check("the synthetic AKAO image decodes", "ok", "ok");
      const auto& tracks = decoded.value.tracks;
      check("it has two tracks", std::to_string(tracks.size()), "2");
      if (tracks.size() == 2) {
        // A pitched note at octave 3 with relative key 1 is 3*12 + 1 = 37.
        const int pitched = tracks[0].events.size() >= 2 ? tracks[0].events[1].key : -1;
        check("a note on a PITCHED track uses the octave register", std::to_string(pitched), "37");
        // With a drum kit the octave register is ignored and the key is 2*12 + 1 = 25.
        const int onKit = tracks[1].events.size() >= 3 ? tracks[1].events[2].key : -1;
        check("a note on a DRUM track ignores the octave register", std::to_string(onKit), "25");
        // And 0xED DrumOff puts it back. This is the control: the same image, the same note byte.
        const int afterOff = tracks[1].events.size() >= 5 ? tracks[1].events[4].key : -1;
        check("and DrumOff returns the note to the octave register", std::to_string(afterOff), "37");
      }
    }
  }

  std::printf("\n----------------------------------------\n");
  std::printf("utility tests: %d passed, %d failed\n", g_pass, g_fail);
  return g_fail == 0 ? 0 : 1;
}
