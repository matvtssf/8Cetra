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

#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::wii {

inline constexpr std::uint8_t kWiiSetMagic[4] = {'W', 'J', '2', 'S'};
// VERSION 2 (2026-12-07) carries the sound archive's OWN name beside its bytes. The name is what identifies
// whose set this is - the BRSAR's 232 symbol names carry no game name at all (measured) - and keeping it in the
// envelope means the answer travels WITH the bytes: a session that loads another source cannot keep the
// previous source's identity, which is how a Mega Man set used to answer for an unrelated list.
inline constexpr std::uint32_t kWiiSetVersion = 2;
inline constexpr std::uint32_t kWiiSetOldestVersion = 1;  // v1 carries no name; it still opens, with ""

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
  // THE BANK'S OWN PSX ADSR FIELDS, BY PROGRAM (docs/197 §197.13). Filled from the same hub envelope lanes the
  // import projects, so the fallback bake carries the measured envelope instead of the transparent default. A
  // caller that RE-BAKES a merged score (`importBrsarGroup`) needs the map, which is why it is on the result
  // rather than a local of the single-document import.
  std::map<int, std::array<std::uint8_t, 8>> programAdsrFields;
};

// ---------------------------------------------------------------------------------------------------------
// THE 2A03 CHANNEL GROUP (the user, 2026-12-06): "all music in MM9 has 4 sequences denoted by _S1 / _S2 / _TR
// / _NO (S1=Square 1, S2=Square 2, TR=Triangle, NO=Noise) ... the original composer did it that way so that
// real time sound effects could mimic the channel limitations of the 2A03 NES".
//
// One SONG is therefore FOUR documents in the BRSAR, and opening one of them plays one 2A03 channel. A group
// open imports every member and CONSOLIDATES them onto new tracks of ONE document, in the composer's own
// channel order (S1, S2, TR, NO), so the whole song plays back together.
// ---------------------------------------------------------------------------------------------------------

// The channel parts a group is looked up by, in the order the consolidated document lays its tracks out.
inline constexpr std::array<std::string_view, 4> kWiiChannelParts = {"S1", "S2", "TR", "NO"};

struct WiiGroupMember {
  int index = -1;      // the BRSAR sequence index, i.e. what `importBrsarSong` takes
  std::string name;    // the document's own BRSAR name (`SEQ_STAGESELECT_S1`)
  std::string part;    // the channel part the name carries ("S1" / "S2" / "TR" / "NO")
};

// The documents that make up the song `sequenceIndex` belongs to, in channel order. Named refusals: the index
// is outside the BRSAR, the document's name carries no channel suffix, or it has no sibling (a group needs at
// least two documents — one document is an ordinary single-document open).
[[nodiscard]] Result<std::vector<WiiGroupMember>> listBrsarGroup(std::span<const std::uint8_t> brsar,
                                                                  int sequenceIndex);

// Import every member of `sequenceIndex`'s channel group and merge them into ONE `WiiImportResult`: the hub
// score carries every member's tracks renumbered onto new ids in channel order, the samples/instruments are
// the union by id, and the display model, the per-note velocities and the baked bank follow the merged score.
// A member that refuses to import refuses the group, naming the member.
[[nodiscard]] Result<WiiImportResult> importBrsarGroup(std::span<const std::uint8_t> brsar, int sequenceIndex);

// The BRSAR's own sequence list, in FILE order. Named refusals for a non-BRSAR/truncated table.
[[nodiscard]] Result<std::vector<WiiSequenceInfo>> listBrsarSequences(std::span<const std::uint8_t> brsar);

// Import one RSEQ document from a BRSAR. Named refusals: not a BRSAR, no RSEQ/RBNK/RWAR, a bad sequence
// index, an RSEQ decode refusal, a bank/archive that does not parse, or a document with no notes.
[[nodiscard]] Result<WiiImportResult> importBrsarSong(std::span<const std::uint8_t> brsar, int sequenceIndex);

// Build the WJ2S envelope from a ShowMiiWads extracted folder (`.app` contents, plaintext). Finds the U8
// archive and the `.brsar` member inside it, and records that member's own path in the envelope. Pure I/O
// helper for the open route; no key is involved.
[[nodiscard]] Result<std::vector<std::uint8_t>> buildWiiSetFromExtractedFolder(
    const std::filesystem::path& folder, std::string* error = nullptr);


// The WJ2S envelope: magic/version/BRSAR bytes. `parseWiiSet` returns the BRSAR span;
// `wiiSetBrsarName` returns the archive's own name the envelope carries ("" for a v1 envelope or a name-less
// one), which is the only positive way to tell whose set this is.
[[nodiscard]] bool looksLikeWiiSet(std::span<const std::uint8_t> bytes) noexcept;
[[nodiscard]] Result<std::span<const std::uint8_t>> parseWiiSet(std::span<const std::uint8_t> bytes);
[[nodiscard]] std::string wiiSetBrsarName(std::span<const std::uint8_t> bytes);

}  // namespace akseq::codec::wii
