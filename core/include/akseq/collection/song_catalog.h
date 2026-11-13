// The song lists' catalogue model: WHAT each list can offer, in terms every family shares.
//
// WHY THIS EXISTS. The two Song List surfaces (the modal `SongListDialog` and the sidebar `SongListPane`)
// used to hold one list per source: a folder's PSF paths, a SNES ROM's `SnesSongEntry` table, an NES image's
// titles. The user's request of 2026-10-22 adds a SECOND list to every ROM/ISO source — sound effects — and a
// new source family (ISO disc images). If each surface kept a bespoke vector per family, "switch tab" would
// mean "four columns of code that must agree", and the shell would have to know what an index means.
//
// So a collection is TWO vectors of ONE row type. A row carries only what a list and its info column show,
// plus `sourceIndex`: the family's own handle, passed straight back to that family's `decode*` function. The
// UI never interprets it. Which is exactly the precedent `SnesImportSong` set (its comment: "the application
// must not care which" index space a driver's handle comes from).
//
// WHAT THIS HEADER IS NOT: it does not read anything, and it has no I/O and no Qt. A family's `list*` function
// builds a catalogue from its own image; the shell renders it. Keep it that way — the moment this type learns
// to load a file, every test that wants a catalogue has to build a fixture first.
//
// KIND IS PART OF THE ROW, not of the vector's type, because a decode call returns ONE result and the row is
// what the caller hands it. `SongCatalog` still keeps music and effects in separate vectors: the two tabs are
// two lists, and "the Nth effect" must never be confused with "the Nth song".

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace akseq::collection {

// Which tab a row belongs to.
enum class SongKind : std::uint8_t {
  Music = 0,
  SoundEffect = 1,
};

[[nodiscard]] constexpr const char* songKindId(SongKind kind) noexcept {
  switch (kind) {
    case SongKind::Music: return "music";
    case SongKind::SoundEffect: return "sound-effect";
  }
  return "music";
}

// ONE LIST ROW. Everything here is either displayed or handed back; nothing is inferred from a title.
struct CatalogSong {
  SongKind kind = SongKind::Music;
  // What the list shows. ROM titles come from the game's own table, the generated research tables, or a
  // family's naming rule; an untitled entry still gets a stable, honest label from its family ("Sound Effect
  // 03"), never an empty row.
  std::string title;
  // The family's own handle for `decode*`. Never displayed, never compared across families.
  int sourceIndex = -1;

  // ============================================================================
  // WHERE THE DATA IS, in the terms the info column already uses for songs.
  // ============================================================================
  // 0 / 0 means "this family has no address to report" and the row is hidden rather than filled with a
  // fabricated `0x0` (the FF5/FF6 Song List defect docs/124 §124.1 records). `addressIsAram` distinguishes a
  // cartridge offset from an ARAM address, exactly as `SnesImportSong` does.
  std::uint32_t address = 0;
  std::size_t length = 0;
  bool addressIsAram = false;
  // False when the family can OFFER the row but cannot yet reproduce it faithfully; shown, not hidden (the
  // FF5 "a song that opens with a stated caveat is more useful than one that is withheld" rule).
  bool verified = true;
  // THE ROW'S OWN SOURCE DRIVER when a catalogue MIXES families (the CT PSX paired list: its SFC/SNES rows
  // come from the embedded cartridge, its PSX rows from the disc). Empty means "use the catalogue's
  // `driverId`". The driver column and the suggested output target resolve through this, so an SFC row in a
  // PlayStation disc's list cannot claim the disc's PSX driver or suggest FF9 as its target.
  std::string sourceDriverId;
};

// One source's complete offer: the music tab's rows and the sound-effect tab's rows.
struct SongCatalog {
  // The family's driver id ("ff1"…"ff7", "ffx"…): what the info column's DRIVER row and the output-target
  // suggestion resolve through. Empty means the caller has not identified the source.
  std::string driverId;
  // The source's own name for the info column's GAME row ("Final Fantasy V", "Final Fantasy VII disc 1").
  std::string sourceName;
  std::vector<CatalogSong> music;
  std::vector<CatalogSong> soundEffects;
  // WHAT THE CATALOGUE WANTS THE USER TO KNOW: why a family's effects could not be enumerated, which
  // rows are caveated, what was skipped. Driver-authored, English, deterministic order — the same
  // discipline as an import report (standards S-06); an empty report is the normal case. The UI may
  // show it or log it, but it must never be the place a row is silently dropped.
  std::vector<std::string> report;

  [[nodiscard]] bool empty() const noexcept { return music.empty() && soundEffects.empty(); }
  [[nodiscard]] std::size_t size() const noexcept { return music.size() + soundEffects.size(); }
  [[nodiscard]] const std::vector<CatalogSong>& rows(SongKind kind) const noexcept {
    return kind == SongKind::SoundEffect ? soundEffects : music;
  }
  [[nodiscard]] std::vector<CatalogSong>& rows(SongKind kind) noexcept {
    return kind == SongKind::SoundEffect ? soundEffects : music;
  }
  [[nodiscard]] bool has(SongKind kind) const noexcept { return !rows(kind).empty(); }
};

}  // namespace akseq::collection
