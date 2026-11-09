// Akao Sequencer — Nintendo 64 sound-effect enumeration (N7a): the catalogue half of SFX import.
//
// WHAT THIS IS. A user-visible SFX tab needs rows before any decode happens. This module turns an
// `N64SetImage` (n64_set.h) into the catalogue of sound effects that can be enumerated honestly from the
// set's own bytes:
//
//   (a) FontSfxList   — Zelda64/MM only: each soundfont's SFX list entry (`SoundEffect` = one `TunedSample`,
//                       8 bytes; docs/166 §7.2, docs/167 §167.7 shape (a)). The record counts come from the
//                       `gSoundFontTable` descriptor rows (`shortData3 = numSfx`, docs/166 §3.2), which the
//                       set carries in its AudioTables descriptor payload (n64_set.h's `.8CT` tables).
//   (b) EngineScript  — SM64 only: sequence 0 (`00_sound_player`) is the SFX program, and its eight
//                       `soundref` dynamic tables hold 624 u16 sequence offsets indexed by sound id
//                       (112+56+64+128+40+128+32+64; docs/165 §3.2/§12). Each table entry is one row; the
//                       row carries the block, the entry index and the raw script offset so N7b can decode
//                       the entry through the ordinary importer.
//   (c) EngineIoUnenumerable — the honest class: sounds triggered only through engine I/O slots, `runseq`
//                       or game-state branches are not statically enumerable, and the games' sound-ID
//                       *name* tables (SM64 `SOUND_*`, Zelda64 `NA_SE_*`) live in the game's headers, not in
//                       an extracted set. This class contributes **zero fabricated rows** and exactly one
//                       explanatory summary row + the catalogue's one-line report (docs/167 §167.7 shape
//                       (c), docs/124 D3: a row must decode to a real document, never a placeholder).
//
// WHAT IT IS NOT. No decode (N7b), no bank transcode, no UI, no file I/O: pure bytes in, rows out. The
// row's payload fields are exactly what a later one-document decode needs (`fontId` + `sfxListIndex` +
// resolved `sampleIndex`, or `soundrefBlock`/`soundrefEntry`/`scriptOffset`). Every offered SFX row is
// expected to decode to the same `N64Import` result type as a song (docs/167 §167.7 rule 2), so the shell
// needs no special case.
//
// MEASURED CATALOGUE SIZE (docs/170 §8.2/§9, [M]): retail OoT carries 177 font SFX entries (fonts 0 and 1,
// 136 + 41) and 1,263 `NA_SE_*` engine ids in 7 banks; retail SM64 carries 624 seq-0 script entries and 483
// `SOUND_*` engine ids. The two engine-id totals are NOT enumerable from an extracted set — this module
// lists the enumable rows and reports that class once, with no invented ids.

#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/n64/mml_abi.h"
#include "akseq/codec/n64/n64_set.h"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::n64 {

using base::Code;
using base::Error;

template <class T>
using Result = base::Result<T>;

// The three enumerable shapes of docs/167 §167.7. EngineIoUnenumerable is a class marker: it appears in the
// catalogue exactly once (when the caller keeps the summary row), never once per fabricated effect.
enum class N64SfxKind : std::uint8_t {
  FontSfxList = 0,         // (a) one soundfont SFX-list entry (TunedSample)
  EngineScript = 1,        // (b) one SM64 seq-0 soundref table entry (u16 channel-script offset)
  EngineIoUnenumerable = 2 // (c) the non-enumerable class: one summary row, no invented ids
};

[[nodiscard]] const char* n64SfxKindName(N64SfxKind kind) noexcept;

// One catalogue row. `id` is a stable, honest catalogue key, not a fabricated game name: `FONT_SFX_<font>_<n>`
// for shape (a) and `SOUNDREF_<block>_<n>` for shape (b); `displayName` is empty because an extracted set
// carries no sound-ID name table (the games' `NA_SE_*`/`SOUND_*` names live in their headers). `note` carries
// the source sentence (or the diagnostic for the summary row). `sourceKind`/`blobIndex` identify the set blob
// the row's bytes live in; the remaining fields are the decode handle for N7b.
struct N64SfxRow {
  N64SfxKind kind = N64SfxKind::FontSfxList;
  N64BlobKind sourceKind = N64BlobKind::Soundfont;
  int blobIndex = -1;
  std::string id;
  std::string displayName;
  std::string note;

  // Shape (a): gSoundFontTable row + index into the parsed Soundfont::soundEffects vector, and the
  // resolved sample index (into Soundfont::samples; -1 = none).
  int fontId = -1;
  int sfxListIndex = -1;
  int sampleIndex = -1;

  // Shape (b): seq-0 soundref block (0..7) + entry inside it + the u16 sequence offset stored there.
  int soundrefBlock = -1;
  int soundrefEntry = -1;
  std::uint32_t scriptOffset = 0;
};

// The catalogue and its report. `reportLine` is the ONE explanatory line for the non-enumerable class and the
// per-model counts (docs/167 §167.7 acceptance: a tab with fabricated rows is a defect; zero rows + one line
// is a pass). `diagnostics` carries per-blob parse failures / pairing mismatches, never invented rows.
struct N64SfxCatalogue {
  std::vector<N64SfxRow> rows;
  std::string reportLine;
  std::vector<std::string> diagnostics;
};

struct N64SfxOptions {
  // Keep the single EngineIoUnenumerable summary row + the report line (default true; the row is not an SFX).
  bool includeEngineIoRow = true;

  // Optional pre-parsed AudioTables payload tables (n64_set.h's `.8CT` descriptor blob). When null the
  // module parses the set's AudioTables blob itself; when supplied it must describe the same set.
  const std::vector<N64DescriptorTable>* descriptorTables = nullptr;

  // SM64: which Sequence blob is sequence 0 (the SFX program). Extracted sets are built in canonical order,
  // so 0 is the documented default (docs/165 §3.2); a caller with a reordered set can name another.
  int sm64SoundPlayerBlobIndex = 0;
};

// Enumerate the set's sound effects. Total, pure, deterministic. Refusals by name:
//   TooSmall          the set image has no bytes/blobs
//   UnsupportedValue  the set's abiHint is MmlAbiId::Unknown (no SFX model can be chosen)
//   CorruptHeader     SM64 without a Sequence blob (or a bad sound-player blob index); Zelda64 without an
//                     AudioTables blob, without a SoundfontTable descriptor, or without a Soundfont blob;
//                     an AudioTables payload that does not parse (its detail is propagated)
// Degenerate-but-readable cases are not refusals: a seq-0 blob shorter than the documented US soundref
// layout yields zero EngineScript rows + the one honest unenumerable row + a diagnostic (never fabricated
// offsets), and a soundfont that fails to parse is skipped with a diagnostic.
[[nodiscard]] Result<N64SfxCatalogue> enumerateN64SoundEffects(const N64SetImage& set,
                                                               const N64SfxOptions& options = {});

// Convenience wrapper for callers that only need the rows: the same enumeration, returning an empty vector
// on a refusal (use enumerateN64SoundEffects when the named refusal matters).
[[nodiscard]] std::vector<N64SfxRow> listN64SoundEffects(const N64SetImage& set,
                                                         const N64SfxOptions& options = {});

// The row's user-facing label: `displayName` when the source carries one, else the honest `id`.
[[nodiscard]] std::string n64SfxRowLabel(const N64SfxRow& row);

}  // namespace akseq::codec::n64
