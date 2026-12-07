// Akao Sequencer — PARASITE EVE (AKAO PS1 VERSION_2) INPUT DRIVER.
//
// WHAT THIS IS. The first Parasite Eve input path in this build. It reads the song out of a flattened
// PS-X EXE PSF image (the `.psf` rips are self-contained: driver + sequence + sample collection in one
// program section) and converts it into the model the existing player already speaks: an FF7-shaped
// `Sequence` plus an `AkaoBank` whose rows are the song's own articulations.
//
// WHY IT IS A SEPARATE IMPORTER RATHER THAN A VERSION FLAG ON THE FF7 DECODER. VERSION_2 differs from
// VERSION_1_0 in four structural places, all measured on the 38-song rip set (docs/235):
//
//   * the sequence header is 0x20 bytes and the track-pointer table starts at 0x20 (FF7: 0x14);
//   * the control opcodes 0xE8..0xFF are not opcodes at all — 0xFC carries a SUB-OPCODE byte, and
//     tempo / reverb depth / drum on-off / jumps / loops / time signature live behind it;
//   * a drum kit record is SIX bytes (FF7: five) — the sixth is a reverb flag;
//   * instruments are not a bank table: a `0xFC 0x14` names a KEY-SPLIT instrument in the overlay
//     (8-byte regions), and the collection's articulations carry the envelopes.
//
// THE MEASURED TRUTHS THIS FILE IS WRITTEN AGAINST (docs/235, all from the real driver's register
// trace through the PSF-SPU oracle, not from a reading of the reference implementation):
//
//   * the envelope a voice is keyed with is `play::adsrFromFields` of the ARTICULATION's eight fields,
//     with a key-split region's own attack rate / sustain rate / sustain mode / release rate overriding
//     them (measured on art 51: art record 0x80FF/0x5FC8, region override 0x80FF/0x4F08, driver 0x4F08);
//   * the pitch is the VGMTrans unity-key fold of the articulation's base pitch for C
//     (`unityKey = 72 - coarse`, `fineTune = residual cents`), which reproduces every PITCH register the
//     driver wrote in the sampled songs to within a cent;
//   * a drum note plays at the RECORD's `relUnityKey`, not at the note's key, and the record's
//     attenuation and pan are applied per hit — which is exactly what the Player's `0xEC` path already
//     does, so the kits stay `0xEC` events and the record stride is the only thing that changed.
//
// WHAT IT DELIBERATELY DOES NOT DO (counted in `PeImportStats` and reported, never silently):
//   * a program change naming an articulation the collection does not carry is skipped (the driver has
//     no row for it either — the sampled songs write no voice at a non-collection address);
//   * a key-split region's own VOLUME byte is read but not applied: every region in the rip set states 0,
//     which the reference reads as unity, so there is no measured law for a non-zero value;
//   * a `0xFC 0x12` volume fade is expanded into `0xA3` steps, because the FF7-shaped model has no
//     volume-fade opcode of its own.
#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/play/akao_bank.h"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::akao {

using base::Code;
using base::Error;

template <class T>
using Result = base::Result<T>;

// The tally of what the import did. Every field that can be non-zero for a real song is here so a test
// can assert it and the UI can tell the user what was lost.
struct PeImportStats {
  int sourceTracks = 0;
  int keptTracks = 0;
  int notes = 0;
  int ties = 0;
  int rests = 0;
  int programChanges = 0;          // 0xA1 / 0xFC 0A emitted as the model's own program changes
  int keySplitInstruments = 0;     // distinct `0xFC 0x14` instrument tables
  int keySplitRegions = 0;         // their regions, one appended bank row each
  int keySplitProgramChanges = 0;  // per-note 0xA1 emitted while a key-split instrument is active
  int regionMisses = 0;            // a note whose key fell in no region of the current instrument
  int drumKits = 0;                // distinct `0xFC 0x04` kit tables
  int drumOnEvents = 0;
  int tempoEvents = 0;
  int volumeFades = 0;             // `0xFC 0x12`, expanded into 0xA3 steps
  int conditionalJumps = 0;        // `0xFC 0x07`, never taken on this pass
  int unresolvedArts = 0;          // a program change naming an articulation the collection lacks
  int unknownOpcodes = 0;          // tracks stopped at a byte with no established meaning
  int truncatedTracks = 0;
  int arts = 0;                    // articulations the collection carries
  int sampleStarts = 0;            // distinct sample start addresses
  int bankRows = 0;
  int reverbType = 0;
  int loopingTracks = 0;           // tracks whose body jumps back to itself
  double sequenceSeconds = 0.0;    // how much of the song the unrolled events cover
  std::vector<std::string> diagnostics;

  void note(std::string text);
};

struct PeImport {
  Sequence sequence;
  play::AkaoBank bank;
  PeImportStats stats;
};

struct PeImportOptions {
  // How many tracks the converted model may carry. VERSION_2's mask is 24 bits and the rip set's
  // largest song is 24 tracks, so the FF7 default (24) never truncates anything; a caller that wants
  // the model's own ceiling passes `kMaxModelTracks`.
  int maxModelTracks = 24;
  // THE CONTAINER'S `length` TAG IN SECONDS — how much of the song to unroll. Parasite Eve writes each
  // track as a setup followed by a body that jumps back to ITSELF, and every track's body starts at a
  // different tick, so the Player's single song-level loop range cannot express the song: it takes the
  // latest track's body start, which for the earlier tracks is past their material, and they fall silent
  // on every repeat. The importer therefore walks each track in EXECUTION ORDER, repeating its body the
  // way the driver does, until this window is covered. 0 = no window, so the pass cap alone ends it.
  double maxSeconds = 0.0;
};

// Is this flattened PSF image a Parasite Eve image? STRUCTURAL, and cheap enough to run before the
// FF7 decoder's general predicate: the sequence header must satisfy the VERSION_2 shape (0x20 header,
// 24-bit track mask at 0x10, pointer table at 0x20 with every pointer inside the declared length) AND
// the image must carry a VERSION_2 sample collection (`AKAO` with a zero size field).
[[nodiscard]] bool looksLikePeImage(std::span<const std::uint8_t> image) noexcept;

// Convert one Parasite Eve image. `imageVma` is the flattened image's load address.
[[nodiscard]] Result<PeImport> importPe(std::span<const std::uint8_t> image, std::uint32_t imageVma,
                                        const PeImportOptions& options = {});

}  // namespace akseq::codec::akao
