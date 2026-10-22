// The NES engines' SOUND EFFECTS, as a listable, decodable collection.
//
// WHY A SEPARATE FILE FROM `nes_rom.h`. `nes_rom.h` answers "which game is this and what does song N look
// like"; its song table is the MUSIC table the engines play. The user's request (2026-10-22) adds a second
// list per ROM — sound effects — and the three engines store those in genuinely different places (docs/124
// §124.3): FF2's five SFX tracks ride in the music track table and its raw-register one-shot scripts live in
// bank `$05` (33 table ids, of which 29 are real scripts — docs/126 §2.2); FF3 has an SFX table beside the
// music tables and a stream format "nearly identical to the music stream" on square 2 + noise; FF1's effects
// are ad-hoc code outside the engine. Keeping the detection here means `nes_rom.h`'s song numbering keeps
// meaning exactly what it meant.
//
// THE CONTRACT IS THE ONE THE MUSIC PATH USES: a list of `collection::CatalogSong` rows (`kind` =
// SoundEffect, `sourceIndex` = what `decodeNesRomSoundEffect` takes back), and a decode that lands in the SAME
// `NesRomSong` the music import returns — sequence, hub/target tallies, per-voice ADSR. That sameness is what
// makes a sound effect openable, playable and editable exactly like a song: the shell's open path cannot tell
// them apart after this call, which is the user's "treated the same way as a music sequence".
//
// AN EMPTY LIST IS A REAL ANSWER, and the UI says "no sound effects detected" rather than inventing rows. A
// row may also be `verified = false` when the engine can play it but this build cannot reproduce it
// faithfully yet; it is still listed, with the caveat shown.

#pragma once

#include "akseq/codec/nes/nes_rom.h"
#include "akseq/collection/song_catalog.h"

#include <cstdint>
#include <span>
#include <vector>

namespace akseq::codec::nes {

// WHAT A SOUND EFFECT IS, as the three engines' own vocabulary names it. The kind is carried so an info
// column can explain where the row came from without re-running detection, and so a test can pin the count
// per family per engine rather than only a total.
enum class NesSfxKind : std::uint8_t {
  Unknown = 0,
  // The engine's own SFX stream/table entry (FF3's bank-$36 table; FF2's five non-looping music-table tracks).
  EngineSequenced = 1,
  // Raw-register one-shot scripts (FF2's bank-$05 mini-driver): code that writes APU registers, not a music
  // stream. Landing one as a sequence is a documented translation (notes, volume and noise from the writes),
  // and `CatalogSong::verified` says whether the translation was measured.
  RegisterScript = 2,
  // Code outside the music engine (FF1's bank `$0F`/`$0B` effects). Listed only when the routine's own bytes
  // are found at its documented address; decode is refused because there is no stream (docs/126 §1).
  EngineCode = 3,
};

struct NesSfxEntry {
  collection::CatalogSong row;
  NesSfxKind kind = NesSfxKind::Unknown;
  // The bank/CPU address the effect's data was found at, for the evidence line and for tests. `fileOffset` is
  // the ROM-file offset of the same bytes, `0` when the effect is generated rather than read from the image.
  std::uint32_t cpuAddress = 0;
  std::uint32_t fileOffset = 0;
  // A one-line description of the evidence ("FF3 bank $36 SFX table entry 12", "FF2 bank $05 script 03").
  std::string evidence;
};

// THE WHOLE OFFER, with the evidence. The shell builds a `SongCatalog` from `entries`; tests pin kinds,
// counts and addresses. Returns empty when the image is not one of the three games (the caller has already
// probed, so an empty answer here is "nothing detected", not "wrong format").
//
// WHAT EACH ENGINE ACTUALLY OFFERS (docs/126 has the offsets and counts):
//   * FF1 lists its ad-hoc 6502 SFX routines as `EngineCode` with `verified = false` and a decode refusal
//     — there is no stream.
//   * FF2 lists five music-track-table sound effects (`EngineSequenced`, decoded by the music decoder) and
//     29 bank-$05 raw-register scripts (`RegisterScript`, a documented raw-write translation).
//   * FF3 lists all 97 entries of the bank-$36 SFX table (`EngineSequenced`, decoded by the music decoder).
[[nodiscard]] std::vector<NesSfxEntry> listNesSoundEffects(std::span<const std::uint8_t> rom);

// DECODE ONE. `index` is the `sourceIndex` a row from `listNesSoundEffects` carries. The result is the music
// import's own type, so `NesRomSong::sequence` is opened by the shell exactly as a song is.
//
// A failure is a structured error naming the reason; the caller reports it, it does not fall back to song 0.
// An FF1 row always fails this way (its effect is code, not a stream), and its error names the routine.
[[nodiscard]] NesRomSong decodeNesRomSoundEffect(std::span<const std::uint8_t> rom, int index,
                                                 const NesTargetOptions& options = NesTargetOptions{});

}  // namespace akseq::codec::nes
