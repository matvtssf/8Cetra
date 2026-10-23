// Akao Sequencer -- ONE IMPORT-DRIVER SCHEMA, so every SNES input driver is reached the same way.
//
// WHY THIS EXISTS. FF4 and FF5 were built as two parallel paths with differently-named entry points, and by
// the time FF5 worked the divergence had already cost real defects that nothing caught:
//
//   * the driver IDENTITY was never set for an FF5 ROM, because the shared song-list call hard-coded
//     `driverId_ = "ff4"`, so an FF5 song reported the PlayStation's hardware and a 512 KiB budget;
//   * the mapping modal's names resolved through a different join per game, and FF5's was wrong in five
//     separate ways;
//   * the tempo LAW diverged enough that a correct BPM was encoded as a period the reader misread.
//
// Each of those was a place where the two games SHOULD have been doing the same thing and were instead
// doing two things. This header is the contract that makes them one thing.
//
// WHAT IT IS NOT. It is not an abstraction over the music formats -- FF4's AKAO V1 and FF5's AKAO V3 really
// are different, and flattening them would lose the evidence docs/44 is built on. It abstracts the
// QUESTIONS the application asks of any SNES driver:
//
//     can you read this image?  |  which songs does it hold?  |  decode one  |  what does it use?
//
// A driver answers those and nothing else. `ff4ImportDriver()` and `ff5ImportDriver()` are the two that
// exist. A third party adding FF6, a romhack, or another game's AKAO variant implements this interface and
// adds one registry entry -- and then gets the Open modal, the mapping modal, the bank replacement, the
// export path and the Song Info surfaces without touching any of them.
//
// HOW A DRIVER IS CHOSEN: BY PROBE, never by file extension. `.spc` is a container that holds any SNES
// game's music and `.sfc` holds whichever game it is, so `akaoSnesDriverForRom` and `akaoSnesDriverForSpc`
// ask each registered driver in turn and take the first that claims the image.
//
// WHAT THE SCHEMA DELIBERATELY DOES NOT COVER YET, because guessing the shape would be worse than leaving
// it out: the mapping modal's NAMES and the BANK BUILDER are still per-driver, because their inputs are the
// parts that genuinely differ (FF4's names are keyed by sample id from `names.json`, FF5's by library index
// through the recorded slot table; FF4's bank resamples and re-encodes while FF5's copies the cartridge
// verbatim). Moving them under this interface is the next step and is NOT claimed here.
#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/akao/akao_seq.h"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace akseq::codec::snes {

// ONE SONG A DRIVER OFFERS, in the shape the application consumes rather than in the driver's own.
//
// `index` is the driver's OWN handle for the song -- what its `decodeRomSong` takes back. FF4's is an index
// into its ROM table and FF5's into its generated table, and the application must not care which.
struct SnesImportSong {
  int index = 0;
  std::string title;
  // THE DRIVER'S OWN ID, carried on the song so a caller that holds one can say where it came from without
  // also holding the driver. This is what the Song Info pane needed and did not have, and its absence is
  // exactly why an FF5 song displayed "PS1 SPU".
  std::string driverId;
  // False when the driver can OFFER the song but cannot yet reproduce it faithfully. The application shows
  // this rather than hiding the song: a song that opens with a stated caveat is more useful than one that
  // is withheld, and hiding it is how a wrong decode stays invisible.
  bool verified = true;

  // =============================================================================================
  // WHERE THIS SONG'S BYTES LIVE — in the only terms that are TRUE for this driver
  // =============================================================================================
  //
  // The Song List shows an address and a byte count, and until this field existed the shell filled them
  // with `0`/`0` for FF5 and FF6 ("a table entry, not a ROM address"), so the dialog printed `0x0` and
  // `0` for every song of two whole games. That is worse than showing nothing: a wrong address reads as
  // a fact.
  //
  // THE ADDRESS IS NOT ALWAYS A ROM OFFSET, which is why `addressIsAram` exists rather than three
  // near-identical fields:
  //   * FF4 — a real ROM file offset (`SnesSongEntry::romOffset`), because FF4's song catalog IS in the
  //     cartridge and `listSnesSongs` reads it there.
  //   * FF6 — a real ROM file offset: `Ff6RomSong::romHeader`, the 36-byte V4 header, which
  //     `ff6_rom_songs_generated.h` records from the verified image.
  //   * FF5 — **NO ROM OFFSET EXISTS.** `ff5_rom_songs_generated.h`'s own provenance note: the ROM has
  //     no song table at all (tested at both byte alignments), and what plays a song is ARAM state that
  //     the SNES CPU placed there. `akao_snes_v3_rom.cpp:102` is the authority —
  //     `memcpy(aram + song.aramBase, kFf5SongData + song.dataOffset, song.dataLength)` — so the song's
  //     bytes occupy ARAM `[aramBase, aramBase + dataLength)` and the honest address is the ARAM base.
  //     Printing a ROM offset here would be inventing one.
  //
  // `length` is the byte count of the song's own data (FF5's `dataLength`, FF6's header + track region),
  // not the span to the next song: a caller that wants extents computes them from the table it holds.
  std::uint32_t address = 0;
  std::size_t length = 0;
  bool addressIsAram = false;
};

// WHAT A DRIVER NEEDS TO KNOW BEFORE IT CAN DECODE. Driver-neutral on purpose: the application fills these
// and the driver takes everything else from the image.
struct SnesImportOptions {
  // Sample id -> FF7 program, from the mapping modal. Empty means "the driver's own default", which is what
  // a scripted import uses.
  std::vector<std::pair<int, int>> instrumentMapping;
  // Per-sample transposition in semitones, from the modal's TRANSPOSE column. Kept beside the mapping
  // rather than inside it because the two are edited independently.
  std::vector<std::pair<int, int>> transpose;
  int reverbType = 7;
  bool deriveReverbFromEcho = true;
  bool convertSwellsToExpressionFade = true;

  // ARRANGE RATHER THAN CONVERT, for a driver whose source has an LFO to give up. The user described the
  // difference: Convert translates the source's music system into the target's INCLUDING its LFO, while
  // Arrange keeps the TARGET's default vibrato and re-maps the song onto the target's own samples, "as if
  // you were listening to the song in [the target] itself".
  //
  // IT IS FALSE BY DEFAULT AND THAT IS THE HONEST DEFAULT: Convert is the literal translation, and a
  // caller that has not thought about it wants the source's own performance rather than a restyling.
  //
  // A DRIVER THAT HAS NO LFO CONCEPT IGNORES IT. FF4's and FF5's converters do not read it, so turning it
  // on for them changes nothing — which is a fact about their sources rather than a silent failure, and
  // this comment is where a reader learns it instead of inferring it from an unused parameter.
  bool arrange = false;

  // Whether the soundbank was replaced with the source game's native sample bank (from the mapping modal's
  // "Convert Original" / "Replace Soundbank" choice). When true, the sequence keeps the source sample IDs
  // as its program numbers because the replaced soundbank maps those sample IDs to its articulations.
  // When false (Arrange to Driver / map to FF7), instrumentMapping translates sample IDs to FF7 programs.
  bool replaceSoundbank = false;

  // Which CPU-controlled branch to take for drivers with dynamic phase jumps (e.g. FF6 $FC)
  int cpuJumpBranch = 0;
};

// THE CONTRACT. Every method is pure with respect to the application: the same bytes and options must give
// the same result, because the import path is not allowed to depend on hidden state.
//
// A NULL MEMBER MEANS "this driver cannot do that", and a caller must treat it as such rather than calling
// it: a driver that reads only ROMs leaves `decodeSpc` null, and that is a fact about the driver rather
// than an error for the caller to interpret.
struct SnesImportDriver {
  // THE DRIVER'S STABLE ID, matching `config::driverById` ("ff4", "ff5"). Never a display name.
  const char* id = "";
  // A human-readable name for the source, for a pane that must say which game a song came from.
  const char* displayName = "";

  // CAN YOU READ THIS IMAGE? A ROM or a snapshot; the driver decides which it was given.
  bool (*probeRom)(std::span<const std::uint8_t> rom) = nullptr;
  bool (*probeSpc)(std::span<const std::uint8_t> spc) = nullptr;

  // WHICH SONGS? From a ROM only: a `.spc` snapshot holds exactly one song and cannot be enumerated.
  std::vector<SnesImportSong> (*listSongs)(std::span<const std::uint8_t> rom) = nullptr;

  // DECODE ONE. Two entry points because the two containers genuinely differ: a ROM holds many songs and
  // needs an index; a snapshot holds one and needs none.
  base::Result<akseq::codec::akao::Sequence> (*decodeRomSong)(
      std::span<const std::uint8_t> rom, int songIndex, const SnesImportOptions& options) = nullptr;
  base::Result<akseq::codec::akao::Sequence> (*decodeSpc)(
      std::span<const std::uint8_t> spc, const SnesImportOptions& options) = nullptr;

  // WHICH INSTRUMENT ROWS THIS SONG WOULD ASK THE USER TO MAP.
  //
  // This is the question the mapping modal's row count answers, and it is here because its ABSENCE forced a
  // caller to guess. `--selftest-snes-modal` decided whether a song would open the modal by testing
  // `snesSongs_[i].sampleIds.empty()`, which is the FF4 per-song SAMPLE MANIFEST -- a field FF5 songs do not
  // have at all. Every FF5 song was therefore skipped, `considered` stayed 0, and the check reported
  // "FAIL - fewer than two ROM songs completed an import": a gate failing for a reason unrelated to what it
  // measures. The honest fix is to let the DRIVER answer, since only the driver knows where its rows come
  // from -- FF4's are the song's manifest, FF5's are the programs its sequence selects.
  //
  // Returns the rows in the order the modal should show them. May be empty, which means the song would not
  // ask and is a legitimate answer rather than an error.
  std::vector<int> (*mappingRows)(std::span<const std::uint8_t> image, int songIndex) = nullptr;

  // WHAT TO CALL ONE OF THOSE ROWS.
  //
  // Here for the same reason as `mappingRows`, and learned the same way: the two games key their names
  // differently -- FF4's by SAMPLE ID out of `FF4SNES/names.json`, FF5's by the LIBRARY's index over unique
  // samples, reached through the recorded slot table -- and the caller resolving FF5's itself is what
  // produced a block of code in `ui/shell.cpp` whose comments record FIVE separate faults (a length gate
  // that could never pass, a ROM search matching low-ROM padding, restricting it to real addresses and
  // finding nothing, ARAM compared against ROM offsets, and a name read bounded by the wrong brace).
  //
  // A DRIVER RETURNS AN EMPTY STRING when it has no name, and the caller falls back to its own placeholder
  // label. Empty is a legitimate answer, not an error.
  //
  // Takes RELATIVE paths, so a driver reads its data from the working directory exactly as the rest of the
  // application does. A shipped build carries no FF5SNES/ or FF4SNES/ directory and every driver simply
  // returns empty there, which is why the box does not go blank in a distribution.
  std::string (*nameForRow)(std::span<const std::uint8_t> image, int songIndex, int row) = nullptr;

  // =============================================================================================
  // THE SOUND-EFFECT LIST (docs/124 §124.1 D3) - the second tab a ROM's Song List offers
  // =============================================================================================
  //
  // The user's request, 2026-10-22: a ROM lists its music and, on its own tab, its sound effects; an effect
  // opens in the sequencer exactly as a song does. `listSongs` above stays the MUSIC list and its indexes stay
  // the music indexes - a driver's song numbering must not shift because effects were found.
  //
  // A NULL MEMBER MEANS "this driver cannot do that", the same contract as `decodeSpc` above: a game whose
  // effects this build has not located answers empty, and the UI says "no sound effects detected" rather than
  // inventing rows. A driver that fills these must keep `SnesImportSong::index` an SFX index space of its own:
  // `decodeRomSoundEffect` takes that index back, and it is never passed to `decodeRomSong`.
  //
  // A VARIANT IS NOT A DRIVER. Chrono Trigger's V4-CT is a variant of the FF6 V4 driver
  // (`Ff6Variant`; docs/94, docs/130), so the `ff6` registry entry answers a CT image's effects too and
  // the variant inside the driver decides the bank, the command widths, the end opcodes and the decode
  // layout. A caller sees effects either way; it never branches on the game.
  //
  // The effect's rows are `SnesImportSong` rather than a new type on purpose: the second tab shows the same
  // columns as the first, and the shell's info/report path then needs no second shape. A driver MAY fill in
  // `title` (CT does, from a documented research source - docs/130 section 6); when it leaves the title empty
  // the caller labels the row by id ("Sound Effect NN"), which is all a cartridge that names no effects knows.
  std::vector<SnesImportSong> (*listSoundEffects)(std::span<const std::uint8_t> rom) = nullptr;
  base::Result<akseq::codec::akao::Sequence> (*decodeRomSoundEffect)(
      std::span<const std::uint8_t> rom, int sfxIndex, const SnesImportOptions& options) = nullptr;
};

// WHERE THE BANK BUILDER LIVES, and why it is NOT a member of the struct above.
//
// A driver's bank answers "give me a playable bank for this song", and both games answer it -- so it looks
// like a member here. It cannot be one: the bank type is `akseq::play::AkaoBank`, and `play` already depends
// on `codec`, so naming it in this header would make the dependency mutual to save one branch.
//
// It lives instead in `play/akao_bank.h` as `akaoSnesBankForImport(driverId, ...)`, keyed by the same driver
// id this registry assigns. The caller makes ONE call and does not branch on the game -- which is the point
// the member would have served, obtained without inverting a layer.

// --- the registry ------------------------------------------------------------------------------------

// Every registered driver, in probe order. A third party adds one by adding an entry to the registry, which
// is the whole point of the schema: no `if (game == ...)` chain to edit.
[[nodiscard]] std::span<const SnesImportDriver> snesImportDrivers() noexcept;

// THE DRIVER FOR THIS IMAGE, by probe. Null when no driver claims it, which the caller must handle by
// telling the user rather than by guessing a driver.
[[nodiscard]] const SnesImportDriver* akaoSnesDriverForRom(std::span<const std::uint8_t> rom) noexcept;
[[nodiscard]] const SnesImportDriver* akaoSnesDriverForSpc(std::span<const std::uint8_t> spc) noexcept;

// The driver with this id, or null. For a caller that already knows which game it holds.
[[nodiscard]] const SnesImportDriver* akaoSnesDriverById(std::string_view id) noexcept;

}  // namespace akseq::codec::snes
