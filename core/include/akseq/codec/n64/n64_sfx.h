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
#include "akseq/codec/n64/n64_import.h"
#include "akseq/codec/n64/n64_set.h"
#include "akseq/collection/song_catalog.h"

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

// ============================================================================================================
// N7b — THE ONE-DOCUMENT DECODE AND THE CATALOGUE-ROW CONVERSION (docs/167 §167.7 rule 2, docs/168 §168.10)
// ============================================================================================================
//
// Every offered SFX row decodes to an `N64Import` — the SAME result type a song import returns — so the shell
// has no SFX special case: the open path, the track view, the bank/Instrument pane and the report all read the
// row exactly as they read a song (docs/167 §167.7 rule 2). A row never becomes a placeholder document: a row
// that cannot be decoded is a NAMED `base::Result` refusal, never an empty model offered as an effect.
//
// SHAPE (a) FontSfxList. The row's one `SoundEffect` (a `TunedSample`: a sample index + a frequency factor,
// docs/166 §7.2) becomes a minimal neutral `MmlSequence`: one channel whose `program` is the ABI's SFX-list
// operand (0x7E on OoT/MM) and whose `soundfont` is the row's font id, one layer, one note. The note's model
// key is 60 (the target bank's unity key: `buildN64Bank` encodes the sample at its own rate with unity key 60,
// so the one-shot plays at its recorded pitch). The `SoundEffect` record carries NO timing and NO velocity, so
// `N64SfxDecodeOptions` states the document's defaults (default-tempo 120 BPM — the ABI's own default,
// docs/166 §4.3 — one beat = 48 ticks of gate, and velocity 127); the report line says they are stated
// defaults, not source facts. The neutral document then goes through the ordinary
// `importN64SequenceOnly` mapper.
//
// The BANK path for shape (a) builds the set's Zelda64 bank model for exactly one `N64ProgramUse`
// (`kind = SfxList`, `operand = 0x7E`, `key = the row's SFX-list index`) through `buildN64Bank`, so the result
// has `hasBank == true` and one articulation: `bank.articulations.size() == 1`, `samples.size() == 1`,
// `programArtIds.size() == 1`. When the set cannot supply the sample (no SampleBank blob, no sample-bank
// descriptor, the font blob does not parse, the `TunedSample` selects no sample, the transcode refuses) the
// result is an EMPTY bank with a NAMED `bank:` report line naming the reason — never a silent empty bank.
//
// SHAPE (b) EngineScript. The row is one entry of sequence 0's eight soundref dispatch tables (docs/165
// §3.2/§12): a u16 offset to a CHANNEL script. The decode walks that channel script (and the layer scripts it
// starts) with the MML walker by patching the sequence blob's own sequence-script bytes (offsets 0..3, which
// the real game's channel/layer scripts never reference) into a 4-byte wrapper — `seq_startchannel <the block's
// channel>, <the row's offset>; end` — and running `decodeMmlSequence` on the patched copy. All real scripts
// and every absolute offset inside them are left byte-for-byte untouched, so the document is the set's own
// code, not a re-encoding. The resulting neutral channel is mapped through the same `importN64SequenceOnly`.
// The bank path uses the set's SM64 `.ctl`/`.tbl` path when the set carries both blobs AND the AudioTables
// payload's `gBankSetsData` aux (which resolves the channel's `setbank` operand); otherwise the result is an
// empty bank with a NAMED `bank:` report line saying which ingredient is absent.
//
// THE REPORT. Decoding appends its own lines to `N64Import::stats.diagnostics` after the mapper's report:
// `sfx:` lines name the row id, the source handle (font/SFX-list/sample/tuning or soundref block/entry/script
// offset) and the document's timing/velocity defaults; `bank:` lines state whether the bank was built (and
// from what) or why it is empty. The shared sequence-only mapper's two mode lines — `bank: EMPTY
// (sequence-only; ...)` and `program: ... the N64 bank is not built in this increment ...` — describe the
// MAPPER's mode, not this result's, so the decode removes them: with a bank attached the `program:` line
// becomes the full-set import's own "the bank is built and the program uses are resolved, but the 0xA1 bake
// is N3" sentence, and with an empty bank it becomes the "bank path could not be built (see the bank lines
// below)" sentence. No report line therefore contradicts `hasBank`, and no 0xA1 ProgramChange is emitted by any
// mapper path (that bake is docs/168 §168.6 N3's increment).
//
// REFUSALS (a named `base::Result` error; nothing half-imported):
//   * the row is the EngineIoUnenumerable class marker        -> UnsupportedValue (it has no document at all)
//   * the set/image is empty                                  -> TooSmall
//   * the set's ABI hint is Unknown                           -> UnsupportedValue (no walker/sample model)
//   * a FontSfxList row whose font/list index/tuning handle does not resolve in this set (no AudioTables, no
//     SoundfontTable, the font blob does not parse, the SFX-list index is past the parsed list) -> CorruptHeader
//     / UnsupportedValue, each naming the handle
//   * an EngineScript row on a non-SM64 set, a bad sound-player blob index, an offset outside the blob, or a
//     channel script the walker refuses (a branch target outside the stream) -> UnsupportedValue/CorruptHeader/
//     the walker's own code, with the row id and offset in the detail
//   * an EngineScript row whose channel script carries no note (an IO/envelope-only effect: the engine plays
//     silence without a document) -> UnsupportedValue naming the offset
//   * the row decodes but the mapper's model has no note event (e.g. every key suppressed) -> UnsupportedValue
//     (an offered row must decode to a real, non-empty document)
// A shape-(a) bank refusal is NOT a decode refusal (`hasBank == false` + named line) unless
// `N64SfxDecodeOptions::requireBank` asks for it, in which case the row is refused by name instead of degraded.
struct N64SfxDecodeOptions {
  // The options handed to the SAME canonical mapper a song import uses (docs/167 §167.7 rule 2). A one-shot
  // effect states no loop, so its loop fields are left at their defaults and no loop pair is emitted.
  N64ImportOptions import{};
  // The bank builder's options (`N64BankOptions`, n64_bank.h).
  N64BankOptions bank{};
  // Build the row's one-articulation bank. False gives a sequence-only document (`hasBank == false`) with a
  // named report line saying the caller asked for no bank.
  bool buildBank = true;
  // Turn a bank-path failure into a named refusal instead of a degraded value.
  bool requireBank = false;
  // SHAPE (a) DOCUMENT DEFAULTS (the SoundEffect record states neither): the tempo the neutral document
  // states (the ABI's documented default is 120 BPM, docs/166 §4.3), the note gate in ticks (48 ticks = one
  // beat on the model's 48-PPQN grid) and the note velocity (127 = the identity; no per-note velocity exists in
  // a SoundEffect record).
  int defaultTempoBpm = 120;
  int defaultGateTicks = 48;
  int defaultVelocity = 127;
  // SHAPE (b): which Sequence blob is sequence 0 (the SFX program), the same meaning as
  // `N64SfxOptions::sm64SoundPlayerBlobIndex`.
  int sm64SoundPlayerBlobIndex = 0;
};

// DECODE ONE OFFERED SOUND EFFECT INTO THE SAME DOCUMENT TYPE AS A SONG. See the block comment above for the
// per-shape design, the report lines and the complete refusal list. `row` is a row from
// `enumerateN64SoundEffects`/`listN64SoundEffects` for THIS set; a row whose handles do not resolve in the set
// is refused by name rather than decoded against guessed bytes.
[[nodiscard]] Result<N64Import> decodeN64SoundEffect(const N64SetImage& set, const N64SfxRow& row,
                                                     const N64SfxDecodeOptions& options = {});

// THE SFX TAB'S ROWS, from an enumerated catalogue (or straight from a set). The conversion keeps the honest
// row identity: `title = n64SfxRowLabel(row)`, `sourceIndex` = the row's index in `N64SfxCatalogue::rows`
// (what `decodeN64SoundEffect` takes back), `kind = SongKind::SoundEffect` for every row, and the
// EngineIoUnenumerable summary row marked `verified = false` because it does not decode to a document. No id
// is invented here: the rows ARE the enumeration (docs/167 §167.7's zero-fabrication rule).
//
// BY CONTRACT THE MUSIC VECTOR IS EMPTY. The music tab's rows come from the set's Sequence blobs, which is the
// Song List code's job (each blob is one song, docs/167 §167.2.8); duplicating that here would give two
// sources of truth for the same rows. A caller that wants both tabs converts the SFX rows and appends its own
// music rows.
//
// `driverId` is the project's N64 driver id ("n64"); `sourceName` is the set's own provenance name
// (`N64SetImage::sourceName`) when it carries one, else the honest "N64 set" (never an invented game title).
[[nodiscard]] collection::SongCatalog catalogueFromN64SoundEffects(const N64SfxCatalogue& catalogue,
                                                                  std::string sourceName,
                                                                  std::string driverId = "n64");

// The same conversion over a set: enumerate (`N64SfxOptions` as given), then convert. The enumeration's named
// refusal is propagated unchanged; the catalogue itself carries no fabricated rows.
[[nodiscard]] Result<collection::SongCatalog> catalogueN64SoundEffects(const N64SetImage& set,
                                                                      const N64SfxOptions& options = {});

}  // namespace akseq::codec::n64
