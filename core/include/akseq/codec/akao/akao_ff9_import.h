// Akao Sequencer — FF9 (AKAO VERSION_3_2) INPUT DRIVER.
//
// WHAT THIS IS. The FF9 input path in this build. It reads the song out of a flattened PS-X EXE PSF
// image (a `.minipsf` plus its psflib, or a self-contained `.psf`, which flatten to the same image) and
// converts it into the model the existing player already speaks: an FF7-shaped `Sequence` plus a
// hand-built `AkaoBank`. There is no FF9 player and no dynamic channel allocator on this path: the
// tracks are laid out one per hardware channel exactly as FF7's own driver does it, which is the user's
// instruction ("treat it like a conversion from FF9 to FF7, no dynamic channels").
//
// THE FF9 DOCUMENT, measured over all 108 documents (docs/69):
//   * the sequence block is at VMA 0x80100000 and the sample collection at VMA 0x80120000 — two fixed
//     places inside the text, found by the boot patch's own call sequence;
//   * the collection's art ids are ABSOLUTE in a 256-entry space: the header's `startArt`/`nArts`
//     declare the window, and 106 documents start at 0 with 96 arts while `209` starts at 96 and `119`
//     at 192 with 32 arts each (docs/72 §2);
//   * there is exactly one collection per song — no shared/global sample bank (docs/72 §6);
//   * the length / FE-width / delta tables are COMPILED IN, because the image's own copies are
//     per-document runtime state pruned to the opcodes that song used (docs/69 §5, docs/71 §3).
//
// THE TWO CONVERSION DECISIONS THAT MAKE IT SOUND (the FF8 round's, carried over):
//
//   1. KEY-SPLIT REGIONS ARE BAKED INTO THE SEQUENCE, NOT MODELLED AS INSTRUMENTS. Every distinct
//      (articulation, composed envelope) the song actually uses becomes one FF7 program, and the
//      converter emits an `0xA1 ProgramChange` before a note whenever the key moves into a different
//      region of the current instrument — or whenever the track selects a different `A1`/`FE 14`
//      program. The user's words: "the different sample regions should be baked into the sequence, not
//      as instruments".
//
//   2. THE SAMPLE BANK IS SYNTHESIZED, NOT REPLACED PER SONG. The song collection is repacked into one
//      contiguous SPU image (the ADPCM blocks are copied verbatim and only the arithmetic addresses
//      change), and the articulation records are expressed as FF7 0x40-byte-style in-memory records:
//      absolute start/loop addresses, the composed ADSR register, the unity key and a cents fine tune.
//      No sample catalogue and no names: cataloguing is a later job (docs/75).
//
// WHAT IT DELIBERATELY DOES NOT DO YET (all counted in `Ff9ImportStats` and reported):
//   * the song loop is unrolled into one intro + two loop passes and then left linear, so playback ends
//     where the container's `length` tag says rather than looping for ever;
//   * more than 24 source tracks cannot sound on 24 channels; the overflow is dropped (alias tracks
//     first) or merged with handoff resets when the merge option is on (default);
//   * `FE 07` CPU-conditional jumps are consumed and fallen through, counted (`conditionalJumps`);
//   * the FF9 commands with no FF7 equivalent are not mapped; they are counted.
//
// WHAT IT BAKES RATHER THAN DROPS (docs/79 section 79.7.2 option A). The FF7 model has no instrument-level
// home for an FF8/FF9 drum record's attenuation, pan and reverb-on, nor for a melodic region's volume, so
// those values are written into the converted stream as the FF7 driver's own control events immediately
// before each note (`bakedVolumeEvents` / `bakedPanEvents` / `bakedReverbEvents`). The envelope fields are
// already composed into the baked program's articulation and are not duplicated.
//
// The output is proven by `tests/ff9_import.cpp`: a synthetic in-memory FF9 image checks the parser and
// the converter field by field, and the fixture-backed section opens every song in FF9PSF/ when present
// and asserts each one produces a playable sequence and bank.
#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/akao/akao_source_instruments.h"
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
struct Ff9ImportStats {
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
  int sourceCollections = 0;  // 0 or 1 (FF9 has one collection per song)
  int artStart = 0;        // the collection's absolute start art id (docs/72 §2)
  int artCount = 0;        // its art count

  int melodicRegionNotes = 0;  // notes whose pitch came from an instrument region
  int directArtNotes = 0;      // notes played by an A1/FE 0A direct articulation
  int drumNotes = 0;
  int programSwitches = 0;     // baked A1 events emitted
  int regionMisses = 0;        // a key that matched no region of the current instrument

  // TRACK CONSOLIDATION (the FF8 round's algorithm, re-verified on 14 FF9 songs over 24 tracks).
  int mergedTracks = 0;
  int mergedLanes = 0;
  int droppedEmptyTracks = 0;
  bool mergeFailed = false;

  int droppedCommandEvents = 0;  // FF9 commands with no FF7 player equivalent
  int droppedDrumControl = 0;    // FE 04/05, baked into the notes instead
  // THE INSTRUMENT DEFAULTS THE CONVERSION BAKED INTO THE STREAM (docs/79 section 79.7.2 option A):
  // per drum record its attenuation, pan and reverb-on, and per melodic region its volume. De-duplicated
  // per track, so a constant pan is one event rather than one per hit.
  int bakedVolumeEvents = 0;
  int bakedPanEvents = 0;
  int bakedReverbEvents = 0;
  int conditionalJumps = 0;      // FE 07 events consumed and fallen through (docs/71 §5)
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

// ONE ROW OF THE FF9 MAPPING MODAL: an INSTRUMENT, not a sample.
//
// FF9's instruments are the sixteen bank slots (each a key-split multisample), the direct-articulation
// arts an `A1`/`FE 0A` can name, and the drum kit. The mapping modal lists these, because that is the
// thing a user maps onto an FF7 instrument; a per-sample list would be the wrong granularity (and the
// user said so: "we need it to only play INSTRUMENTs and not samples").
struct Ff9InstrumentRow {
  int id = 0;             // 0..15 = slot, 100+art = direct articulation, 300 = drum kit
  int program = -1;       // the bank program a press on the row's play button auditions
  std::string label;      // "Instrument slot 0", "Direct art 192", "Drum kit"
};

struct Ff9Import {
  Sequence sequence;
  play::AkaoBank bank;
  Ff9ImportStats stats;
  // The source articulation each baked program came from, parallel to the bank's articulations. The
  // mapping modal shows it so a row can say which FF9 art/instrument it is; nothing in the player
  // reads it.
  std::vector<int> programArtIds;
  // The instrument rows the mapping modal should offer, and the row each bank program belongs to
  // (parallel to `bank.articulations`). An arranged import redirects a whole row onto the chosen FF7
  // instrument, which is why the mapping is per row and not per program.
  std::vector<Ff9InstrumentRow> instrumentRows;
  std::vector<int> programRow;
  // THE SONG'S OWN INSTRUMENTS, byte for byte: the sixteen key-split slots with their regions, the
  // direct-articulation rows, and - the only exposure of it on this path - the drum-kit records. The
  // art ids are FF9's ABSOLUTE ids (docs/72 §2), so a direct-art row's `directArt` is the operand the
  // sequence actually writes. `instrumentRows` is this same data PROJECTED onto the synthesized bank;
  // `akao_source_instruments.h` states why both exist.
  SourceInstrumentSet sourceInstruments;
};

// Is this flattened PSF image an FF9 image? There is no string marker in an FF9 image (docs/69 §8), so
// this is structural: an AKAO sequence at VMA 0x80100000 and an AKAO collection at VMA 0x80120000, both
// with headers that bound themselves inside the image. The predicate is false for FF7 and FF8 images
// (their sequence/collection addresses differ), and the FF9 branch runs after the FF8 one in the app.
[[nodiscard]] bool looksLikeFf9Image(std::span<const std::uint8_t> image) noexcept;

// ARRANGE: play a converted FF9 song through an FF7 bank instead of its own samples.
//
// `programRow[p]` is the mapping-modal instrument row of bank program `p` (exposed by `Ff9Import`), and
// `mapping` is the user's row -> FF7 program choice. The result is a COPY of `host` whose `programMap`
// redirects every FF9 program to the chosen FF7 articulation, so the sequence does not have to be
// rewritten: its baked A1 program numbers keep working. A row the user left unmapped falls back to the
// host's own mapping of the same program number.
[[nodiscard]] std::shared_ptr<const play::AkaoBank> arrangeFf9BankOnFf7(
    const play::AkaoBank& host, const std::vector<int>& programRow,
    const std::map<int, int>& mapping);

struct Ff9ImportOptions {
  // CONSOLIDATE TRACKS THAT ARE NOT PLAYING AT THE SAME TIME. FF9 supports more tracks than the PS1 has
  // voices because its driver allocates them dynamically; a static conversion (one channel per track)
  // has to either drop tracks or share a channel between parts that never overlap. On by default, which
  // is the user's request: "merge tracks with empty parts together to fit all tracks". At every handoff
  // the channel's volume/expression/pan/pitch/ADSR/LFO/noise/slur/portamento state is reset, because
  // those are sticky hardware registers and the next part must not inherit the previous part's effect.
  bool mergeEmptyTracks = true;

  // THE CONTAINER'S PLAYBACK WINDOW, in seconds (`length` tag), when the caller has it. FF9's sequences
  // repeat counted sections many times, so the execution-order walk can produce a converted timeline
  // much longer than the PSF's own `length` (measured: 17/108 documents match the tag within 3 %, the
  // median is 1.7x, and one document is 32x — docs/76 §5). The tag is what the set intends a listener to
  // hear, so when it is supplied the converted span is CLAMPED to it; without it the sequence keeps its
  // own control-flow length. 0 = no clamp.
  double maxSeconds = 0.0;
};

// Convert one FF9 image. `imageVma` is the flattened image's load address (`Program::loadVma`, normally
// 0x80010000). The image must contain both structures: a `.minipsf` whose psflib did not resolve has
// no sequence and is refused with `Code::NoSequence` rather than guessed at.
[[nodiscard]] Result<Ff9Import> importFf9(std::span<const std::uint8_t> image, std::uint32_t imageVma,
                                          const Ff9ImportOptions& options = {});

// ---------------------------------------------------------------------------------------------------
// THE SOUND-LIBRARY CENSUS (docs/75). This is the headless half of the "so many samples" design: it
// reports what one document carries and gives every sample payload a STABLE CONTENT HASH, so a caller
// that walks a corpus can dedupe by content (never by offset) and print the resident-vs-library numbers.
//
// It deliberately does not build a bank: a census must not depend on what a conversion happened to use,
// and it must not cost the 25 MiB of bank memory the corpus-wide figure implies.
// ---------------------------------------------------------------------------------------------------
struct Ff9SampleCensus {
  int artStart = 0;
  int artCount = 0;
  int regions = 0;
  int drumRecords = 0;
  int sampleStarts = 0;       // distinct sample offsets in this document's collection
  std::uint64_t sampleBytes = 0;  // the collection's declared sample-data size
  // One entry per distinct sample start: (content hash of the payload bytes, payload length). The hash
  // is the first 64 bits of SHA-256 of the decoded payload, which is all the census needs to dedupe; it
  // is not a cryptographic identity.
  std::vector<std::pair<std::uint64_t, std::uint32_t>> samples;
};

[[nodiscard]] Result<Ff9SampleCensus> censusFf9Document(std::span<const std::uint8_t> image,
                                                        std::uint32_t imageVma);

}  // namespace akseq::codec::akao
