// ff5_slur_spans_probe.cpp -- the EDITOR's slur spans for a converted FF5 song.
//
// WHY IT EXISTS. The piano roll draws from `akseq::edit::slurSpans`, which is a different walk from the
// Player's audio path and from the converter's own counter. "The slurs are not triggering" is three
// claims (the model has no span / the notation draws no arc / the voice re-attacks); this probe answers
// the first two, and `psfinfo --voice-trace` on the exported PSF answers the third (docs/67 section 2).
//
// BUILD: the same command as `ff5_song_probe.cpp`, with this file's name.
// USAGE: ff5_slur_spans_probe <spc>
// The EDITOR's slur spans for a converted FF5 song -- the same function the piano roll draws from.
#include "akseq/codec/snes/akao_snes_v3.h"
#include "akseq/codec/snes/akao_snes_v3_convert.h"
#include "akseq/edit/slur_spans.h"

#include <cstdio>
#include <fstream>
#include <iterator>
#include <vector>

namespace snes = akseq::codec::snes;

int main(int argc, char** argv) {
  if (argc < 2) return 2;
  std::ifstream in(argv[1], std::ios::binary);
  std::vector<std::uint8_t> spc((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  const auto seq = snes::decodeFf5SpcToFf7(spc, snes::Ff5ConvertOptions{});
  if (!seq.ok()) {
    std::printf("convert failed: %s\n", seq.error.detail.c_str());
    return 1;
  }
  const auto spans = akseq::edit::slurSpans(seq.value);
  std::printf("%zu slur span(s)\n", spans.size());
  for (std::size_t i = 0; i < spans.size(); ++i) {
    const auto& s = spans[i];
    std::printf("  track %u: tick %d key %d -> tick %d key %d\n", s.track, s.fromTick, s.fromKey, s.toTick,
                s.toKey);
  }
  return 0;
}
