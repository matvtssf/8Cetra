// Akao Sequencer — Wii JAudio2 input->hub import (Mega Man 9), docs/197.
//
// WHAT THIS IS. The user's decrypted ShowMiiWads contents hold a BRSAR (Wii JAudio2) with 132 RSEQ sequences,
// one RBNK bank (`BANK_BGM`), its 72-wave RWAR archive and five SE RWSD/RWAR pairs. This module turns one RSEQ
// document plus the bank into a `hub::HubScore` and the PCM material the GC DSP engine sounds. It does NOT
// decode WAD encryption and it never embeds a Wii key: the caller supplies already-decrypted bytes.
//
// The set envelope (`WJ2S`) carries the BRSAR bytes. `GcInputDriver` treats it as another SetImage: the same
// catalogue/read contract as GCJ1, with the Wii importer behind it. The BRSAR's own FILE section is scanned for
// RSEQ/RBNK/RWAR bodies; the sequence names come from SYMB's `SEQ_*` table in file order (measured 132/132).
//
// WHAT IS PROJECTED: notes (tick, track, pitch, velocity/127, gate ticks), program changes, tempo, ticks per
// quarter, the loop back-edge, the bank's instruments/regions and its 72 source-encoded waves (PCM8/ADPCM4).
// WHAT IS NOT: RSEQ parameter commands (C0/C1/C4/C5/C7/CA/D5, named in the report), bank LFO/graph-envelope/
// randomizer tables, velocity layers beyond the first, and waveDataLocationType 1/2.

#pragma once

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/wii/rseq.h"
#include "akseq/edit/effect_lanes.h"
#include "akseq/hub/hub_score.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/gc_material.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::wii {

inline constexpr std::uint8_t kWiiSetMagic[4] = {'W', 'J', '2', 'S'};
inline constexpr std::uint32_t kWiiSetVersion = 1;

struct WiiSequenceInfo {
  std::string name;      // the BRSAR SYMB `SEQ_*` name
  std::uint32_t offset = 0;  // file offset of the RSEQ body in the BRSAR
  std::uint32_t size = 0;
};

struct WiiImportResult {
  hub::HubScore score;  // AUTHORITATIVE for playback
  codec::akao::Sequence sequence;  // display-only canonical model (notes + A1 + E8)
  play::AkaoBank bank;  // PSX-ADPCM conversion bank for Convert Original & cross-driver Arrange
  std::shared_ptr<const play::GcNativeMaterial> nativeMaterial;  // decoded PCM for the GC DSP engine
  std::vector<std::string> report;
  // Per-note velocity (the RSEQ velocity byte), keyed by the display note's byte offset.
  edit::NoteVelocities velocities;
  std::string title;
  std::string versionText;
  std::string bankLabel;
  std::size_t noteCount = 0;
  std::size_t trackCount = 0;
};

// The BRSAR's own sequence list, in FILE order. Named refusals for a non-BRSAR/truncated table.
[[nodiscard]] Result<std::vector<WiiSequenceInfo>> listBrsarSequences(std::span<const std::uint8_t> brsar);

// Import one RSEQ document from a BRSAR. Named refusals: not a BRSAR, no RSEQ/RBNK/RWAR, a bad sequence
// index, an RSEQ decode refusal, a bank/archive that does not parse, or a document with no notes.
[[nodiscard]] Result<WiiImportResult> importBrsarSong(std::span<const std::uint8_t> brsar, int sequenceIndex);

// Build the WJ2S envelope from a ShowMiiWads extracted folder (`.app` contents, plaintext). Finds the U8
// archive and the `.brsar` member inside it. Pure I/O helper for the open route; no key is involved.
[[nodiscard]] Result<std::vector<std::uint8_t>> buildWiiSetFromExtractedFolder(
    const std::filesystem::path& folder, std::string* error = nullptr);


// The WJ2S envelope: magic/version/BRSAR bytes. `parseWiiSet` returns the BRSAR span.
[[nodiscard]] bool looksLikeWiiSet(std::span<const std::uint8_t> bytes) noexcept;
[[nodiscard]] Result<std::span<const std::uint8_t>> parseWiiSet(std::span<const std::uint8_t> bytes);

}  // namespace akseq::codec::wii
