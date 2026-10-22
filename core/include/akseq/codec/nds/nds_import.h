// Akao Sequencer — Nintendo DS "Nitro" sound: the INPUT DRIVER (SDAT/SSEQ/SBNK -> the FF7-shaped model).
//
// WHAT THIS IS. The third non-AKAO input family (after Sony/TOSE PlayStation and Xenogears' SMD/WDS): a
// `.mini2sf` song names one SDAT sequence; this module decodes that sequence, transcodes the instruments
// it uses into a PlayStation-ADPCM bank, and writes the song into the canonical model + Player, exactly
// like the SNES/NES imports. The output target is the FF9 writer by default (`config::kSourceOutputTargets`).
//
// WHERE THE RESEARCH IS. `docs/121-nds-nitro-2sf-format.md` is the format reference: §1 the 2SF container,
// §2 song selection, §3 SDAT/SBNK/SWAR (with the transcode law), §4 the SSEQ command table with a
// [M]/[C]/[U] tag per row and its corpus census, §5 channels/target mapping, §6 the effect-lane/typed-node
// plan this import must satisfy, §7 the implementation plan and §8 the verification record. The SDK-level
// command semantics it cites are the Nitro SDK's SND functions and GBATEK. The mapping decisions (which
// model opcode each source command becomes, and what is reported instead of modelled) are recorded there;
// this header only states the contract.
//
// THE TWO-LAYER SPLIT, and why it exists: `nds_seq.h` decodes SOURCE commands into a neutral linearised
// event list, `nds_bank.h` decodes the SOURCE instruments; this file is the only place that knows the
// TARGET model. That keeps the decoder testable against the VGMTrans MIDI oracle without a bank, and
// keeps the model mapping in one file when the FF9 target's vocabulary changes.
//
// This module is a pure function of its bytes: no file I/O, no UI, no globals (docs/83 §2).

#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/akao/akao_source_instruments.h"
#include "akseq/codec/nds/nds_bank.h"
#include "akseq/codec/nds/nds_sdat.h"
#include "akseq/codec/nds/nds_seq.h"
#include "akseq/play/akao_bank.h"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::nds {

using base::Code;
using base::Error;

template <class T>
using Result = base::Result<T>;

// Where a `.mini2sf`'s song selection is: the container flattens the song's two-byte overlay into the
// library image, and the PSF loader hands the overlay out separately (`psf::Program::overlayVma` /
// `Program::overlay`). The u16 is the SDAT INFO/SEQ record index (docs/121 §2). A `.2sf` that carries a
// whole program instead of a two-byte patch has no overlay; such a file cannot say which song it is and
// the import reports that rather than guessing record 0.
struct NdsSongSelection {
  std::uint32_t overlayVma = 0;              // absolute load address of the overlay patch
  std::span<const std::uint8_t> overlay{};   // the patch bytes (2 for a .mini2sf)
  // An override for a caller that already knows the record (the headless report's `--nds-song N`).
  // -1 means "read it from the overlay".
  int sequenceRecord = -1;
};

struct NdsImportOptions {
  bool mergeEmptyTracks = true;
  int maxModelTracks = codec::akao::kMaxModelTracks;
  double maxSeconds = 0.0;  // the container's `length` tag, when known; 0 = no clamp (not used: the DS
                            // timeline is the song's own control flow, like XG)
  // The bank builder's options (SPU base, resample choice, bounds).
  NdsBankOptions bank{};
};

// The tally of an import: what the source carried, what the model got, and what was approximated or
// dropped. The corpus test asserts these counts against docs/121 §9.
struct NdsImportStats {
  int sourceTracks = 0;
  int keptTracks = 0;
  int droppedTracks = 0;

  int sourceEvents = 0;   // decoded source commands, one playback pass
  int notes = 0;          // model note events emitted
  int ties = 0;           // model tie events emitted (a DS gate longer than the note ladder needs them)
  int emittedEvents = 0;  // total model events written across tracks

  int programs = 0;       // bank articulations
  int samples = 0;        // distinct sample bodies transcoded
  int sampleBytes = 0;    // source bytes the transcoded samples came from
  int encodedSampleBytes = 0;
  int bankRecordsUsed = 0;
  int drumHits = 0;       // notes played on a drumset instrument
  int keySplitRegions = 0;
  int psgInstruments = 0;

  int programSwitches = 0;  // baked 0xA1 changes (one per note when a drum kit selects per key)
  int tempoEvents = 0;
  int loops = 0;            // loop pairs emitted
  int callExpansions = 0;   // CALL subroutines inlined
  int jumpsInlined = 0;

  // The effect classes, counted as CARRIED (not as seen): a command the import cannot represent is in
  // `droppedEvents` and named in the diagnostics instead.
  int volumeEvents = 0;
  int expressionEvents = 0;
  int panEvents = 0;
  int transposeEvents = 0;
  int pitchBendEvents = 0;
  int bendRangeEvents = 0;    // consumed by the bend conversion, reported in the diagnostics
  int modulationEvents = 0;   // depth/speed/type/range/delay sites converted
  int modulationTypeSites = 0;
  int vibratoArms = 0;        // model 0xB4 arms written
  int tremoloArms = 0;        // model 0xB8 arms written
  int panLfoArms = 0;         // model 0xBC arms written
  int portamentoEvents = 0;
  int sweepPitchEvents = 0;
  int adsrEvents = 0;
  int adsrSaturated = 0;      // track envelopes whose DS decay is slower than any PS1 decay field
  int adsrRepushes = 0;       // track-envelope re-statements after a program change (see nds_import.cpp)
  int tieEvents = 0;
  int priorityEvents = 0;
  int playerVolumeEvents = 0;
  int noteWaitEvents = 0;
  int masterVolumeEvents = 0;

  int droppedEvents = 0;
  int undefinedCommands = 0;   // bytes the decoder could not classify (a hard failure in the corpus test)
  int velocityBakedNotes = 0;

  double sequenceSeconds = 0.0;
  int sourceRateHz = 0;  // the DS mixer rate, for the report (32768)

  std::vector<std::string> diagnostics;
  void note(std::string text);
};

struct NdsImport {
  codec::akao::Sequence sequence;
  play::AkaoBank bank;
  NdsImportStats stats;

  std::vector<NdsTranscodedSample> samples;
  std::vector<NdsInstrumentRow> instrumentRows;
  std::vector<int> programArtIds;   // parallel to bank.articulations: the source use index
  codec::akao::SourceInstrumentSet sourceInstruments;

  std::string game;       // "ctds" / "ff3ds" / "ff4ds", empty when the archive's names match none
  std::string bankLabel;  // English diagnostic text ("NDS sample bank (2 banks, 40 articulations)")
  bool hasBank = false;

  // What the container said the song is, for the shell's display: the SDAT record name (SYMB) and the
  // sequence record index the overlay selected.
  std::string sequenceName;
  int sequenceRecord = -1;
};

// THE IMPORT. `image`/`imageVma` is the flattened 2SF program (the PSF loader's `Program::image`), and
// `selection` carries the song overlay. The functions fails (with a named error) only when the archive or
// the selected sequence cannot be decoded at all; everything the model cannot represent is counted and
// reported, never silently dropped.
[[nodiscard]] Result<NdsImport> importNds(std::span<const std::uint8_t> image, std::uint32_t imageVma,
                                          const NdsSongSelection& selection,
                                          const NdsImportOptions& options = {});

// A song selection from a `.2sf` overlay's bytes, without touching the container: the u16 little-endian
// SDAT record index. -1 when the overlay is not the two-byte mini form.
[[nodiscard]] int ndsSequenceRecordFromOverlay(std::span<const std::uint8_t> overlay) noexcept;

// Structural detection for a driver's `canRead`: a VALIDATED SDAT in the image (docs/121 §3). Cheap: it
// does not decode a sequence or a bank.
[[nodiscard]] bool looksLikeNdsImage(std::span<const std::uint8_t> image) noexcept;

// The game id an image resolves to ("ctds"/"ff3ds"/"ff4ds"), empty when unmatched. Structural: the
// archive's own SYMB sequence names (docs/121 §3.4).
[[nodiscard]] std::string ndsGameId(std::span<const std::uint8_t> image) noexcept;

// The same for the general Nitro row: "nds" when the image is a validated SDAT whose game is not one of
// the three identified sets; empty when it is not an SDAT at all. The three game rows answer their own id
// only, so a driver cannot claim a sibling's set.
[[nodiscard]] std::string ndsGenericGameId(std::span<const std::uint8_t> image) noexcept;

}  // namespace akseq::codec::nds
