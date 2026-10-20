// Akao Sequencer -- THE SONG'S DRUM KIT, AS ORDINARY BANK ARTICULATIONS.
//
// WHY THIS EXISTS. An FF7 (and every PS1 AKAO) sequence selects its percussion with `0xEC DrumOn`: the
// operand points at a kit of twelve 5-byte records that live in the SEQUENCE overlay, and each record names
// an ARTICULATION plus the drum's own pitch, attenuation and pan. The Player sounds that path directly. The
// SNES output drivers have no drum mode at all, so `play::bakeForTargetDriver` rewrites every drum hit as an
// ordinary ProgramChange + Note pair - and it does so through the TARGET BANK's percussion rows, found by
// NAME (`config::inferInstrumentKindFromName`) and addressed POSITIONALLY: `record = noteKey - 24`, and the
// record-th percussion row of the bank is the one the hit lands on.
//
// THE PROBLEM THIS SOLVES. For a PS1 -> SNES conversion the user's rule is that the converted song's own
// samples must be exported, converted from the PS1 ADPCM to BRR - not the target game's library, "no silent
// fallback". The bank that is loaded for an FF7 document is the FF7 PSF bank, and it carries no
// `articulationNames`, so the bake finds NO percussion rows and every drum hit is counted unmapped (the
// measured "drums=125 drumUnmapped=36" of docs/88 section 10.1 is the target game's bank answering; with the
// FF7 bank answering, ALL hits are unmapped). This module gives the FF7 bank the twelve percussion rows the
// bake addresses, so the drum hits are baked against the FF7 kit's OWN articulations.
//
// WHAT IT DOES. Given the source bank, the (already loaded, unbaked) FF7-shaped sequence and the flattened
// image the sequence's overlay lives in:
//
//   * parses the `0xEC` kit records with the SAME arithmetic the Player uses (`player.cpp`:
//     `target = event.offset + 3 + signedOperand16`, then `at = sequence.offset + target`; twelve 5-byte
//     records of articulation / relative unity key / attenuation u16 / pan). An all-zero record is an
//     UNUSED key, exactly as the Player reads it;
//   * returns a COPY of the bank with TWELVE articulations appended, one per kit record, each a copy of that
//     record's source articulation (same `spuStart`/`spuLoop`/ADSR/unity key - the sample bytes are the
//     source bank's own SPU-RAM section and are not duplicated, so the Player's upload still supplies them);
//   * names those twelve so `config::inferInstrumentKindFromName` classifies each one Drum (the bake's
//     row-finding rule is name-family only), in KIT RECORD ORDER;
//   * extends `programMap` with `128 + kit*12 + record -> appended articulation` so the baked model's own
//     ProgramChange operands select exactly these rows. Programs 0..127 are MATERIALISED from the original
//     articulation rule, because `AkaoBank::articulationForProgram` falls back to `program % count` and
//     appending twelve articulations would otherwise change which sample EVERY melodic program plays.
//
// THE KIT COUNT LIMIT, SAID RATHER THAN HIDDEN. A song can carry several distinct kits (`0xEC` may point at
// different tables). The bake addresses rows positionally and cannot tell which kit a hit came from, so only
// the FIRST kit found in track/event order is appended and `firstKitOnly` says so; the other kits' hits are
// baked onto the same twelve rows. That is the honest limit of a mode-less target, not a silent choice.
//
// THIS IS THE PLAYBACK/EXPORT BANK, NOT THE TARGET GAME'S BANK. `MainWindow`'s PS1 -> SNES path passes the
// returned bank as the Playback/export bank override, so the sequencer and the exported `.spc` sound the
// same samples; `play::transcodePs1SamplesToBrr` then encodes those used articulations into the target
// snapshot.
#pragma once

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/play/akao_bank.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace akseq::play {

// THE TWELVE NAMES, IN KIT RECORD ORDER. They are ordinary drum words on purpose: the bake's row finder is
// `config::inferInstrumentKindFromName` (name family only, no GM patch), so a name must contain a percussion
// family word and no melodic one. Kept in one place so the test can assert all twelve classify as Drum.
inline constexpr const char* kSongDrumRowNames[12] = {
    "Kick", "Snare", "Chh", "Ohh", "Tom Low",
    "Tom Mid", "Tom High", "Ride", "Crash", "Crash 2",
    "Rsnare", "Clap"};

struct SongDrumBankResult {
  // The source bank COPY with the twelve named drum articulations appended, or null when the kit could not
  // be built (then `error` says why). The shell passes this as the Playback/export bank override.
  std::shared_ptr<const AkaoBank> bank;
  int appendedArticulations = 0;
  int kitsFound = 0;  // distinct 0xEC kit targets in the sequence
  // True when the sequence carries more than one distinct kit: only the first was appended, because the
  // target bake addresses kit records positionally (record = note key - 24) and cannot distinguish kits.
  bool firstKitOnly = false;
  // THE TWELVE RECORDS' SOURCE ARTICULATIONS AND THE KEYS THEIR BAKED NOTES MUST CARRY, in kit-record order.
  // `recordKeys[k]` is the record's `relUnityKey` (`0` becomes the Player's 60) - the key the Player would
  // have played that drum at (player.cpp:2647), and therefore the key the target bake must emit. A check can
  // compare the baked model against this instead of re-parsing the image.
  std::array<int, 12> recordArticulations{};
  std::array<int, 12> recordKeys{};
  std::vector<std::string> diagnostics;
  // EMPTY on success. A song that needs no kit (no 0xEC anywhere) is still a success: the bank is returned
  // unchanged and the diagnostics say so.
  std::string error;
  [[nodiscard]] bool ok() const noexcept { return bank != nullptr && error.empty(); }
};

// Build the bank an FF7-shaped model with a `0xEC` kit must play and bake against. `sourceBank` is the
// source game's bank (the FF7 PSF bank for an FF7 document); `sequence` is the editing model BEFORE the
// target bake; `image` is the flattened host image whose overlay holds the kit records (`Playback`'s
// `options.image`). Returns a copy of `sourceBank` when the sequence has no drum kit.
[[nodiscard]] SongDrumBankResult buildSongDrumBank(const AkaoBank& sourceBank,
                                                   const codec::akao::Sequence& sequence,
                                                   std::span<const std::uint8_t> image);

}  // namespace akseq::play
