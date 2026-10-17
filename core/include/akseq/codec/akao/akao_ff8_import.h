// Akao Sequencer — FF8 (AKAO VERSION_3_1) INPUT DRIVER.
//
// WHAT THIS IS. The first FF8 input path in this build. It reads the song out of a flattened PS-X EXE
// PSF image (a `.minipsf` plus its `ff8.psflib`, which is what the PSF loader hands every caller) and
// converts it into the model the existing player already speaks: an FF7-shaped `Sequence` plus a
// hand-built `AkaoBank`. There is no FF8 player and no dynamic channel allocator on this path: the
// tracks are laid out one per hardware channel exactly as FF7's own driver does it, which is the
// user's instruction ("treat it like a conversion from FF8 to FF7, no dynamic channels").
//
// THE TWO CONVERSION DECISIONS THAT MAKE IT SOUND:
//
//   1. KEY-SPLIT REGIONS ARE BAKED INTO THE SEQUENCE, NOT MODELLED AS INSTRUMENTS. FF8 instruments are
//      16 slots of key-split regions; FF7 instruments are one articulation per program. Every distinct
//      (articulation, composed envelope) the song actually uses becomes one FF7 program, and the
//      converter emits an `0xA1 ProgramChange` before a note whenever the key moves into a different
//      region of the current instrument. The user's words: "the different sample regions should be
//      baked into the sequence, not as instruments".
//
//   2. THE SAMPLE BANK IS SYNTHESIZED, NOT REPLACED PER SONG. FF8's song collection and the two shared
//      collections are repacked into one contiguous SPU image (the ADPCM blocks are copied verbatim and
//      only the arithmetic addresses change), and the articulation records are expressed as FF7
//      0x40-byte-style in-memory records: absolute start/loop addresses, the composed ADSR register,
//      the unity key and a cents fine tune. No sample catalogue and no names: cataloguing is a later job.
//
// WHAT IT DELIBERATELY DOES NOT DO YET (all counted in `Ff8ImportStats` and reported):
//   * the song loop is unrolled into one intro + two loop passes and then left linear, so playback ends
//     where the container's `length` tag says rather than looping for ever;
//   * more than 24 source tracks cannot sound on 24 channels; the overflow is dropped (alias tracks —
//     the doubling tracks FF8 uses instead of FF7's 0xF4 overlay — are dropped first, because they
//     duplicate a part that another track already plays);
//   * region volume, drum attenuation/pan, and the unused FF8 commands are not mapped; they are counted.
//
// The output is proven by `tests/ff8_import.cpp`: a synthetic in-memory FF8 image checks the parser and
// the converter field by field, and the fixture-backed section opens every song in FF8PSF/ when present
// and asserts each one produces a playable sequence and bank.
#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/play/akao_bank.h"

#include <cstdint>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::akao {

using base::Code;
using base::Error;

template <class T>
using Result = base::Result<T>;

// The tally of what the conversion did. Every field that can be non-zero for a real song is here so a
// test can assert it and the UI can tell the user what was lost — a conversion that silently drops a
// track or an effect is indistinguishable from one that decoded it.
struct Ff8ImportStats {
  int sourceTracks = 0;
  int keptTracks = 0;
  int droppedTracks = 0;
  int droppedAliasTracks = 0;

  int sourceEvents = 0;   // events walked, all passes
  int notes = 0;
  int ties = 0;
  int rests = 0;
  int emittedEvents = 0;

  int programs = 0;        // distinct (articulation, envelope) programs in the bank
  int articulations = 0;   // always == programs on this path
  int samples = 0;         // distinct source sample starts copied
  int sampleBytes = 0;     // bytes copied into the synthesized bank
  int sourceCollections = 0;

  int melodicRegionNotes = 0;  // notes whose pitch came from an instrument region
  int directArtNotes = 0;      // notes played by an A1/FE 0A direct articulation
  int drumNotes = 0;
  int programSwitches = 0;     // baked A1 events emitted
  int regionMisses = 0;        // a key that matched no region of the current instrument

  // TRACK CONSOLIDATION. FF8 songs can have more tracks than the 24 PS1 voices because its driver
  // allocates voices dynamically; a static one-channel-per-track conversion has to merge parts that do
  // not overlap in time. `mergedTracks` counts the parts that live in a shared channel beyond one per
  // lane, `mergedLanes` is how many channels those parts occupy, and `mergeFailed` says the overlap was
  // too dense and the old drop-to-24 fallback was used instead.
  int mergedTracks = 0;
  int mergedLanes = 0;
  int droppedEmptyTracks = 0;
  bool mergeFailed = false;

  int droppedCommandEvents = 0;  // FF8 commands with no FF7 player equivalent
  int droppedDrumControl = 0;    // FE 04/05, baked into the notes instead
  int loopPasses = 0;
  int aliasJumps = 0;            // backward jumps into another track's stream (inlined)
  int malformedRegions = 0;

  int reverbType = 0;
  int tempoEvents = 0;
  int maxTrackIndexSeen = 0;

  double sequenceSeconds = 0.0;  // the converted sequence's length at its own tempo map

  std::vector<std::string> diagnostics;

  void note(std::string text);
};

// ONE ROW OF THE FF8 MAPPING MODAL: an INSTRUMENT, not a sample.
//
// FF8's instruments are the sixteen bank slots (each a key-split multisample), the direct-articulation
// arts an `A1`/`FE 0A` can name, and the drum kit. The mapping modal lists these, because that is the
// thing a user maps onto an FF7 instrument; a per-sample list would be the wrong granularity (and the
// user said so: "we need it to only play INSTRUMENTs and not samples").
struct Ff8InstrumentRow {
  int id = 0;             // 0..15 = slot, 100+art = direct articulation, 300 = drum kit
  int program = -1;       // the bank program a press on the row's play button auditions
  std::string label;      // "Instrument slot 0", "Direct art 80", "Drum kit"
};

struct Ff8Import {
  Sequence sequence;
  play::AkaoBank bank;
  Ff8ImportStats stats;
  // The source articulation each baked program came from, parallel to the bank's articulations. The
  // mapping modal shows it so a row can say which FF8 sample/instrument it is; nothing in the player
  // reads it.
  std::vector<int> programArtIds;
  // The instrument rows the mapping modal should offer, and the row each bank program belongs to
  // (parallel to `bank.articulations`). An arranged import redirects a whole row onto the chosen FF7
  // instrument, which is why the mapping is per row and not per program.
  std::vector<Ff8InstrumentRow> instrumentRows;
  std::vector<int> programRow;
};

// Is this flattened PSF image an FF8 image? The FF8 PSF boot patch leaves its own name in the base
// image ("FF8PATCH.EXE" and "Final Fantasy 8 psf driver v1.0"), and that is checked rather than the
// PS-X EXE text size: the four merged Celebration documents carry the same program under a different
// container, and a size test would reject them while this finds them.
[[nodiscard]] bool looksLikeFf8Image(std::span<const std::uint8_t> image) noexcept;

// ARRANGE: play a converted FF8 song through an FF7 bank instead of its own samples.
//
// `programRow[p]` is the mapping-modal instrument row of bank program `p` (exposed by `Ff8Import`), and
// `mapping` is the user's row -> FF7 program choice. The result is a COPY of `host` whose `programMap`
// redirects every FF8 program to the chosen FF7 articulation, so the sequence does not have to be
// rewritten: its baked A1 program numbers keep working. A row the user left unmapped falls back to the
// host's own mapping of the same program number.
[[nodiscard]] std::shared_ptr<const play::AkaoBank> arrangeFf8BankOnFf7(
    const play::AkaoBank& host, const std::vector<int>& programRow,
    const std::map<int, int>& mapping);

struct Ff8ImportOptions {
  // CONSOLIDATE TRACKS THAT ARE NOT PLAYING AT THE SAME TIME. FF8 supports more tracks than the PS1 has
  // voices because its driver allocates them dynamically; a static conversion (one channel per track)
  // has to either drop tracks or share a channel between parts that never overlap. On by default, which
  // is the user's request: "merge tracks with empty parts together to fit all tracks". At every handoff
  // the channel's volume/expression/pan/pitch/ADSR/LFO/noise/slur/portamento state is reset, because
  // those are sticky hardware registers and the next part must not inherit the previous part's effect.
  bool mergeEmptyTracks = true;
};

// Convert one FF8 image. `imageVma` is the flattened image's load address (`Program::loadVma`, normally
// 0x80010000). The image must contain the base program (the psflib) as well as the song overlay, because
// the driver's own length tables are read from it — a `.psf` whose `_lib` did not resolve has no tables
// and is refused with `Code::NoSequence` rather than guessed at.
[[nodiscard]] Result<Ff8Import> importFf8(std::span<const std::uint8_t> image, std::uint32_t imageVma,
                                          const Ff8ImportOptions& options = {});

}  // namespace akseq::codec::akao
