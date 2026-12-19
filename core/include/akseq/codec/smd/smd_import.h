// Akao Sequencer — Square SMD/WDS input driver (Xenogears, the engine VGMTrans calls "FFT").
//
// WHAT THE IMAGE LOOKS LIKE (docs/118 is the reference; measured over the 46-file XGPSX corpus):
//
//   flattened PSF text at 0x80010000 (a PS-X EXE whose text section this is)
//     +0xF0000  "smds" sequence bank: little-endian header, track-pointer table, track bytecode
//     +0xA0000  "wds " shared sample bank (bank 38, byte-identical in every file that carries it)
//     +0x170000 "wds " the song's own sample bank (its id = the SMD header's associated bank id)
//     +0x40940  "wds " a driver-internal template header (bank 251) that must NOT be decoded as a bank
//
// The sequence language is a 128-entry dispatch table at VMA 0x80050624 (index status-0x80): note
// bytes `< 0x80` are velocity + a packed (key index, duration index) byte, and every command's operand
// width is a property of its handler (62 opcodes take none, 39 one, 12 two, 15 three). The source is
// converted into the canonical FF7-shaped model with the measured effect laws of docs/118 §7; the
// WDS banks are copied verbatim into a synthesised `AkaoBank` (PSX ADPCM on both sides) through the
// shared PlayStation bank builder.
//
// This module is a pure function of its bytes: no file I/O, no UI, no globals (docs/83 §2).
#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/psx/psx_common.h"
#include "akseq/play/akao_bank.h"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::smd {

// Structural, cheap detection. Accepts a flattened PlayStation image when it carries a valid `smds`
// bank at the measured place (or a validated one elsewhere) AND at least one valid `wds ` bank.
[[nodiscard]] bool looksLikeXgImage(std::span<const std::uint8_t> image, std::uint32_t imageVma) noexcept;

// "xgpsx" when the image is a Xenogears SMD/WDS document, otherwise "" (docs/118 §10.1).
[[nodiscard]] std::string xgGameId(std::span<const std::uint8_t> image,
                                   std::uint32_t imageVma) noexcept;

// The SMD/WDS family's game identity: "fftpsx" when the image carries Final Fantasy Tactics' `dwds`
// sample bank, "xgpsx" when it carries Xenogears' `wds ` one, otherwise "" (the structural predicate).
[[nodiscard]] std::string smdGameId(std::span<const std::uint8_t> image,
                                    std::uint32_t imageVma) noexcept;

// The tally of a conversion: what the source carried, what the model got, and what was approximated or
// dropped. Tests assert these counts against the docs/118 §8 census.
struct XgImportStats {
  int sourceTracks = 0;
  int keptTracks = 0;
  int droppedTracks = 0;

  int sourceEvents = 0;   // events walked (notes + controls), before conversion
  int notes = 0;          // note events emitted into the model
  int rests = 0;
  int ties = 0;
  int emittedEvents = 0;  // total model events written across tracks

  int programs = 0;   // synth-bank articulations (one per used (bank, program))
  int samples = 0;    // distinct sample bodies copied
  int sampleBytes = 0;
  int banksDecoded = 0;
  int sharedBankUsed = 0;
  int instrumentsPerBank = 0;

  int programSwitches = 0;  // baked 0xA1 program changes
  int bankSwitches = 0;     // 0xFE/0xFC bank selections folded into programs
  int tempoEvents = 0;
  int tempoSlides = 0;
  int timesigEvents = 0;
  int loops = 0;  // infinite loop marks emitted
  int unrolledRepeats = 0;
  int unrolledEvents = 0;

  int volumeEvents = 0;
  int volumeSlides = 0;
  int panEvents = 0;
  int panSlides = 0;
  int expressionEvents = 0;
  int reverbEvents = 0;
  int adsrEvents = 0;
  int slurEvents = 0;
  int pitchSlides = 0;
  int pitchBends = 0;
  int vibratoCommands = 0;
  int tremoloCommands = 0;
  int panLfoCommands = 0;
  int percussionNotes = 0;
  // THE KIT's SELECTOR IS THE RECORD'S NOTE BYTE, MATCHED TO THE NOTE'S KEY — NOT THE RECORD'S POSITION IN
  // THE TABLE (driver loader 0x8003B0AC / percussion note-on 0x8003CC84; docs/118 §6.3). `percussionPrograms`
  // is how many DISTINCT baked programs those notes selected, and `percussionUnmatched` counts notes whose
  // KEY has no kit record (the driver's table reads a zeroed slot: bank program 0 / pitch 0 / pan 0 with
  // the note's status velocity, named in the report rather than clamped onto the last record). On 119
  // Stage of Death the kit is notes 50/52/53/55 -> bank 38
  // instruments 7/9/6/10, so a correct import uses 4 programs; the old position-indexed code used 1 for
  // every drum (the user's 2026-11-13 "bank 38 program 10 is playing for all the drums").
  int percussionPrograms = 0;
  int percussionUnmatched = 0;

  int droppedEvents = 0;
  int unknownCommands = 0;
  int unknownOpcodes = 0;
  int clampedKeys = 0;
  int unrepresentablePitch = 0;

  double sequenceSeconds = 0.0;

  std::vector<std::string> diagnostics;
  void note(std::string text);
};

// Identity of one copied WDS sample: the source bank/program, and where the synth bank put it.
// THE DRIVER-WIDE REVERB PROFILE (docs/119 §"Reverb").
//
// The XG driver's init writes a full 32-word SPU reverb preset block (plus MAINVOL 0x3FFF and a
// REVERB_VOL of 0x3C00/0x3C00) that is identical in all 46 corpus images. The block is the standard
// PSX preset table's **Studio Large** entry, which is the same bytes as AKAO's template index 3 — so
// the model can carry the *template*, while the driver-wide return level and the block itself stay
// container-side (AKAO's opcode vocabulary can only switch the per-track send on and off).
//
// The probe is structural: the image is searched for each of the seven standard preset blocks
// (`chip::spu_reverb.h` kReverbPresets) and the match names the AKAO template. It is a public helper
// so the tests can assert the mapping on every corpus file, and so a future Square driver with a
// different block gets its own answer instead of silently inheriting Hall.
struct XgReverbProfile {
  int akaoType = 0;        // AKAO template 1..6; 0 when no standard preset block was found
  std::string presetName;  // the standard preset's name, empty when none matched
  bool found = false;
};
[[nodiscard]] XgReverbProfile xgReverbProfile(std::span<const std::uint8_t> image) noexcept;

// THE WALK'S NOTE KEYS, in track/execution order.
//
// The walk is where the driver's octave state lives (`0x94`/`0x95`/`0x96`, and the loop record's saved
// octave that `0x98` stores and `0x99` restores on every loop-back). The imported MODEL's keys are not a
// faithful probe of it — the conversion bakes percussion kit keys and transposes — so the regression
// test hashes the walk itself. `tests/xg_import` asserts the corpus digest of this sequence against the
// value `scratch/smdwds/scan_octave_repeat_bug.py` emits from the round's reference walk.
[[nodiscard]] std::vector<int> xgSourceNoteKeys(std::span<const std::uint8_t> image,
                                                std::uint32_t imageVma);

struct XgSampleOrigin {
  int bankId = 0;
  int program = -1;
  int sampleIndex = -1;
  std::uint32_t sourceOffset = 0;  // relative to the bank's sample-collection start
  std::uint32_t bytes = 0;
  std::uint32_t loopOffset = 0;
  bool loops = false;
  int unityKey = 60;
  double fineTuneCents = 0.0;
  std::uint16_t adsr1 = 0;
  std::uint16_t adsr2 = 0;
};

// One row the instrument pane / mapping modal lists (the FF8/FF9 importers' row shape).
struct XgInstrumentRow {
  int id = 0;
  int bankId = 0;
  int program = -1;
  std::string label;
};

struct XgImport {
  codec::akao::Sequence sequence;
  play::AkaoBank bank;
  XgImportStats stats;

  std::vector<XgSampleOrigin> samples;
  std::vector<XgInstrumentRow> instrumentRows;
  codec::akao::SourceInstrumentSet sourceInstruments;
  // Parallel to `bank.articulations`: the source (bank, program) each model program was built
  // from. For this engine the model program IS the articulation index, so it is the identity, but
  // the shell/mapping code reads a table rather than assuming.
  std::vector<int> programArtIds;

  std::string game;       // "xgpsx" | "fftpsx"
  std::string family;     // "square-smd"
  std::string bankLabel;  // English diagnostic text
  bool hasBank = false;
};

struct XgImportOptions {
  bool mergeEmptyTracks = true;
  int maxModelTracks = codec::akao::kMaxModelTracks;
  double maxSeconds = 0.0;  // unused: the converted timeline is the song's own control flow
};

[[nodiscard]] base::Result<XgImport> importXg(std::span<const std::uint8_t> image,
                                              std::uint32_t imageVma,
                                              const XgImportOptions& options = {});

// The SMD bank's own short title (e.g. "balto"); empty when the header does not carry one. Exposed so
// the shell can use it as a fallback display name for a PSF whose tags are missing.
[[nodiscard]] std::string xgInternalTitle(std::span<const std::uint8_t> image,
                                          std::uint32_t imageVma) noexcept;

}  // namespace akseq::codec::smd
