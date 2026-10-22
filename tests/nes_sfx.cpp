// The NES engines' SOUND EFFECTS (docs/124 W2, docs/126).
//
// WHAT THIS PINS, and why each check could fail if the implementation were wrong:
//   * FF1 lists its ad-hoc effect ROUTINES (kind EngineCode, verified = false) at their real bank/file
//     addresses, and DECODING any of them is a named refusal — the header's honest answer for code that
//     has no stream. A fabricated sequence would pass a "decodes" check but fail this one.
//   * FF2 lists BOTH families: the five sound effects that are ordinary music-track-table entries
//     (EngineSequenced) and the bank-$05 raw-register scripts (RegisterScript), counted separately, with
//     per-script note/rest/slide totals pinned against an independent walk of the same bytes. The five
//     music rows are ALSO decoded through `decodeNesRomSong`, and the two decoded results must agree —
//     that is what "the music list and the effects list mean the same thing" is.
//   * FF3 lists all 97 table entries of bank $36's SFX table, decodes every one of them to a terminating
//     AKAO sequence with notes, and pins the notes-per-entry totals, the per-entry address and the count
//     of entries that carry a noise channel.
//   * an image that is not FF1/2/3 returns no rows and a named error; out-of-range indexes are named.
//   * the MUSIC path is untouched: a song from each game still decodes (the sibling functions share the
//     decoders, so a regression would show here rather than only in the music tests).
//
// Fixtures are the gitignored FF123NES/ set; without it the check SKIPS (exit 3), per docs/124's bar.

#include "akseq/codec/nes/nes_sfx.h"

#include "akseq/base/debug_env.h"
#include "akseq/codec/nes/nes_rom.h"

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

#ifndef AKSEQ_FF123NES_DIR
#define AKSEQ_FF123NES_DIR "FF123NES"
#endif

namespace {

using akseq::codec::nes::decodeNesRomSong;
using akseq::codec::nes::decodeNesRomSoundEffect;
using akseq::codec::nes::listNesSoundEffects;
using akseq::codec::nes::NesGame;
using akseq::codec::nes::NesRomSong;
using akseq::codec::nes::NesSfxEntry;
using akseq::codec::nes::NesSfxKind;

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& message) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", message.c_str());
  }
}

void checkEq(long long actual, long long expected, const std::string& message) {
  ++g_checks;
  if (actual != expected) {
    ++g_failures;
    std::printf("  FAIL: %s (actual %lld, expected %lld)\n", message.c_str(), actual, expected);
  }
}

std::vector<std::uint8_t> readFile(const std::string& path, bool& present) {
  std::ifstream file(path, std::ios::binary);
  present = static_cast<bool>(file);
  if (!present) return {};
  return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(file)),
                                   std::istreambuf_iterator<char>());
}

std::string fixturePath(const char* name) {
  return std::string(AKSEQ_FF123NES_DIR) + "/" + name;
}

// An iNES image with enough PRG for a registry offset, but no engine signature: identification must say
// "not one of the three" and the effects list must be empty rather than invented.
std::vector<std::uint8_t> makeUnknownRom() {
  std::vector<std::uint8_t> rom(0x40000, 0x00);
  rom[0] = 'N';
  rom[1] = 'E';
  rom[2] = 'S';
  rom[3] = 0x1A;
  rom[4] = 16;  // 16 x 16 KB PRG
  return rom;
}

const NesSfxEntry* findTitle(const std::vector<NesSfxEntry>& rows, const char* title) {
  for (const NesSfxEntry& row : rows) {
    if (row.row.title == title) return &row;
  }
  return nullptr;
}

long long countKind(const std::vector<NesSfxEntry>& rows, NesSfxKind kind) {
  long long count = 0;
  for (const NesSfxEntry& row : rows) {
    if (row.kind == kind) ++count;
  }
  return count;
}

long long countSequenceNotes(const NesRomSong& song) {
  long long notes = 0;
  for (const auto& track : song.sequence.tracks) {
    for (const auto& event : track.events) {
      if (event.category == akseq::codec::akao::Category::Note) ++notes;
    }
  }
  return notes;
}

// THE SEQUENCE'S OWN TEMPO, read the way the player reads it (`0xE8`'s 16-bit period through the player's
// BPM law), so "is the effect on the grid it claims" is a measurement rather than a field we set. Without a
// tempo event the player falls back to 120 BPM and a sound effect plays at the wrong speed.
bool hasTempoNear(const NesRomSong& song, double targetBpm) {
  for (const auto& track : song.sequence.tracks) {
    for (const auto& event : track.events) {
      if (event.opcode != 0xE8) continue;
      const int period = event.raw[0] | (event.raw[1] << 8);
      if (period <= 0) continue;
      const double bpm = 60.0 / (48.0 * (65536.0 / period) * (0x43D1 / (33868800.0 / 8.0)));
      if (bpm > targetBpm - 1.0 && bpm < targetBpm + 1.0) return true;
    }
  }
  return false;
}

// =============================================================================================
// FF1 — the ad-hoc effect routines (docs/126 §1)
// =============================================================================================
void ff1Tests(const std::vector<std::uint8_t>& rom) {
  std::printf(" FF1\n");
  const std::vector<NesSfxEntry> rows = listNesSoundEffects(rom);
  checkEq(static_cast<long long>(rows.size()), 9,
          "FF1 lists its nine detected ad-hoc effect routines");
  checkEq(countKind(rows, NesSfxKind::EngineCode), 9, "every FF1 row is EngineCode");
  checkEq(countKind(rows, NesSfxKind::EngineSequenced), 0, "FF1 has no sequenced effects");
  for (const NesSfxEntry& row : rows) {
    check(!row.row.verified, "an FF1 code-only effect is listed with verified = false");
    check(row.row.kind == akseq::collection::SongKind::SoundEffect, "and as a SoundEffect row");
    check(!row.evidence.empty(), "and every row carries its evidence");
  }

  // The addresses are the routines' own (docs/126 §1's table): the fixed bank $0F is at
  // file 0x3C010 + cpu - $C000, and bank $0B at file 0x2C010 + cpu - $8000.
  struct Pinned {
    const char* title;
    long long fileOffset;
  };
  const Pinned pinned[] = {
      {"Door", 0x3CF2E},             {"Damage tile", 0x3C7EE},   {"Poisoned", 0x3C80B},
      {"Chaos death rumble", 0x2E04D}, {"Battle transition", 0x3D8DD},
      {"Airship transition", 0x3E1F1}, {"Overworld vehicle noise", 0x3C129},
      {"Screen wipe", 0x3D7AD},      {"Altar beam", 0x3DA5E},
  };
  for (const Pinned& expected : pinned) {
    const NesSfxEntry* row = findTitle(rows, expected.title);
    check(row != nullptr, std::string("FF1 lists '") + expected.title + "'");
    if (row == nullptr) continue;
    checkEq(static_cast<long long>(row->fileOffset), expected.fileOffset,
            std::string("FF1 '") + expected.title + "' file offset");
    checkEq(static_cast<long long>(row->row.address), expected.fileOffset,
            std::string("FF1 '") + expected.title + "' row address is its file offset");
    check(row->cpuAddress >= 0x8000, "FF1 cpuAddress is a real bank address");
  }

  // DECODING IS REFUSED, with the reason named. A code-only effect has no stream to lift, and the
  // header's contract is a structured error rather than a fabricated sequence.
  for (const NesSfxEntry& row : rows) {
    const NesRomSong song = decodeNesRomSoundEffect(rom, row.row.sourceIndex);
    check(!song.ok, "an FF1 code-only effect does not decode to a song");
    check(song.error.find("ad-hoc") != std::string::npos,
          "and the refusal says it is ad-hoc 6502 code");
    check(song.error.find("docs/126") != std::string::npos, "and points at the evidence document");
  }
}

// =============================================================================================
// FF2 — the five music-table tracks and the bank-$05 register scripts (docs/126 §2)
// =============================================================================================
void ff2Tests(const std::vector<std::uint8_t>& rom) {
  std::printf(" FF2\n");
  const std::vector<NesSfxEntry> rows = listNesSoundEffects(rom);
  checkEq(static_cast<long long>(rows.size()), 34,
          "FF2 lists 5 music-table effects + 29 register scripts");
  checkEq(countKind(rows, NesSfxKind::EngineSequenced), 5, "the five music-table SFX tracks");
  checkEq(countKind(rows, NesSfxKind::RegisterScript), 29, "the 29 bank-$05 register scripts");
  checkEq(countKind(rows, NesSfxKind::EngineCode), 0, "FF2 has no code-only rows");

  // The five EngineSequenced rows are the music table's rows 2, 8, 9, $14 and $1E (docs/37 §1.1), and
  // their titles are the game's own names from `nes_song_names.h`.
  const char* const musicTitles[] = {"Sound Effect 1", "Sound Effect 2", "Sound Effect 3",
                                     "Sound Effect 4", "Sound Effect 5"};
  const long long musicHeaders[] = {
      0x34010 + (0x9F62 - 0x8000),  // track 2 header $9F62
      0x34010 + (0xA1C4 - 0x8000),  // track 8
      0x34010 + (0xA20D - 0x8000),  // track 9
      0x34010 + (0xB510 - 0x8000),  // track $14
      0x34010 + (0xBCE2 - 0x8000),  // track $1E
  };
  for (int i = 0; i < 5; ++i) {
    const NesSfxEntry* row = findTitle(rows, musicTitles[i]);
    check(row != nullptr, std::string("FF2 lists '") + musicTitles[i] + "'");
    if (row == nullptr) continue;
    check(row->kind == NesSfxKind::EngineSequenced, "as an EngineSequenced row");
    check(row->row.verified, "and verified: the music decoder reproduces it");
    checkEq(static_cast<long long>(row->fileOffset), musicHeaders[i],
            std::string("FF2 '") + musicTitles[i] + "' header file offset");
  }

  // The register scripts: the table has 33 ids, four of which are null ($12, $1A, $1B, $1E); the nulls
  // are a real hole in the game's id space and are NOT invented as rows. Script $00's header is at
  // 05:BBA1 = file 0x17BB1.
  const NesSfxEntry* script0 = findTitle(rows, "SFX Script 00");
  check(script0 != nullptr, "FF2 lists bank-$05 script $00");
  if (script0 != nullptr) {
    checkEq(static_cast<long long>(script0->fileOffset), 0x17BB1, "script $00 header file offset");
    checkEq(static_cast<long long>(script0->cpuAddress), 0xBBA1, "script $00 header CPU address");
    check(script0->evidence.find("33-entry table") != std::string::npos,
          "its evidence names the 33-entry table");
  }
  // The null ids are absent: their ids exist in the table but point at nothing.
  for (const char* absent : {"SFX Script 12", "SFX Script 1A", "SFX Script 1B", "SFX Script 1E"}) {
    check(findTitle(rows, absent) == nullptr, std::string("null id '") + absent + "' is not listed");
  }

  // ===== THE DECODES =====
  long long registerNotes = 0;
  long long registerSlides = 0;
  long long registerRests = 0;
  long long registerTargetNotes = 0;
  long long registerRestTargetNotes = 0;
  for (const NesSfxEntry& row : rows) {
    const NesRomSong song = decodeNesRomSoundEffect(rom, row.row.sourceIndex);
    check(song.ok, "FF2 effect '" + row.row.title + "' decodes");
    if (!song.ok) {
      std::printf("    decode error: %s\n", song.error.c_str());
      continue;
    }
    check(song.game == NesGame::Ff2, "and carries its game");
    check(song.sequence.driver == akseq::codec::akao::SourceDriver::Akao,
          "the result is the AKAO form the player reads, not the NES source form");
    check(song.sequence.noteCount > 0 || row.kind == NesSfxKind::EngineSequenced,
          "a register script produces at least one note");
    checkEq(static_cast<long long>(song.sequence.tracks.size()),
            row.kind == NesSfxKind::EngineSequenced ? 3 : 2,
            "the track count is the family's (music path 3, register script 2)");
    check(song.detail == row.evidence, "the decode carries the row's evidence");
    if (row.kind == NesSfxKind::RegisterScript) {
      registerNotes += song.hubTally.notes;
      registerRests += song.hubTally.rests;
      registerSlides += song.targetTally.pitchSlides;
      registerTargetNotes += song.targetTally.notes;
      registerRestTargetNotes += song.targetTally.rests;
      // EVERY REGISTER SCRIPT HAS A TEMPO ON THE DOUBLED GRID - including the noise-only script $00, whose
      // absence of a square-2 track is exactly how a sequence ends up with no tempo event at all.
      check(hasTempoNear(song, 300.0),
            "FF2 script '" + row.row.title + "' carries its 300 BPM doubled-grid tempo");
    }
  }
  // The independent walk (docs/126 §2.6, scratch/nes/probe_ff2_sfx_counts.py) says the 29 scripts carry
  // 201 register events: 195 of them are sounding events and 6 are a period-0 (inaudible) square state
  // that lands as a rest; 98 of the square events carry an enabled $4005 sweep and land as glides.
  checkEq(registerNotes, 195, "the 29 register scripts decode to 195 notes (independent walk)");
  checkEq(registerRests, 6, "and 6 rests (the $4006/$4007 = 0 silent square states)");
  checkEq(registerSlides, 98, "and 98 $4005 sweeps land as 0xA4 glides");
  // THE GRID FIX IS MEASURABLE: every hub note and rest reaches the target. On the music path's 2-tick
  // grid the 1- and 5-frame events would be unrepresentable and dropped here.
  checkEq(registerTargetNotes, 195, "and every one of them reaches the AKAO target (doubled grid)");
  check(registerRestTargetNotes >= registerRests, "and every rest reaches it too (long rests split)");
  std::printf("    FF2 register scripts: %lld notes, %lld rests, %lld glides\n", registerNotes,
              registerRests, registerSlides);

  // A specific script, pinned end to end: script $0C (header 05:BD54) unrolls a counted loop (3 plays
  // of a 2-frame event) after a 19-frame silent state, a 5-frame note and a 2-frame note.
  if (const NesSfxEntry* scriptC = findTitle(rows, "SFX Script 0C"); scriptC != nullptr) {
    const NesRomSong song = decodeNesRomSoundEffect(rom, scriptC->row.sourceIndex);
    check(song.ok, "script $0C decodes");
    if (song.ok) {
      checkEq(song.hubTally.notes, 9, "script $0C's square+noise notes");
      checkEq(song.hubTally.rests, 1, "script $0C's one silent square event");
      // The square channel: 1 silent event + 1 note + 3 loop plays = 3 square notes; the noise channel
      // carries 6 notes. 9 total is the independent walk's count.
      checkEq(static_cast<long long>(song.targetTally.pitchSlides), 4,
              "script $0C's four swept square events land as glides");
    }
  }

  // SCRIPT $00 IS NOISE-ONLY (its header's square-2 word is $FFFF). It traps the one way a register landing
  // can lose its time base: with no square-2 track to carry the tempo event, the sequence would fall back to
  // the player's default 120 BPM. The loop above already checks every register row's tempo; this pins the
  // noise-only row's own notes so the family's smallest script is a named witness.
  if (const NesSfxEntry* script0 = findTitle(rows, "SFX Script 00"); script0 != nullptr) {
    const NesRomSong song = decodeNesRomSoundEffect(rom, script0->row.sourceIndex);
    check(song.ok, "noise-only script $00 decodes");
    if (song.ok) {
      checkEq(song.hubTally.notes, 2, "script $00's two noise notes");
      checkEq(static_cast<long long>(song.sequence.tracks.size()), 2,
              "script $00 keeps the two-track layout (square 2 empty, noise playing)");
    }
  }

  // THE SAME DATA, TWO DOORS: the music table's entry 2 decoded as a song and as an effect must agree.
  const NesRomSong music = decodeNesRomSong(rom, 2);
  const NesSfxEntry* effect = nullptr;
  for (const NesSfxEntry& row : rows) {
    if (row.kind == NesSfxKind::EngineSequenced && row.row.sourceIndex >= 0 &&
        row.row.title == "Sound Effect 1") {
      effect = &row;
      break;
    }
  }
  check(music.ok, "FF2 music song 2 decodes through the music path");
  check(effect != nullptr, "and the same track is offered as an effect");
  if (music.ok && effect != nullptr) {
    const NesRomSong sfx = decodeNesRomSoundEffect(rom, effect->row.sourceIndex);
    check(sfx.ok, "the effect path decodes it");
    checkEq(static_cast<long long>(sfx.sequence.noteCount),
            static_cast<long long>(music.sequence.noteCount),
            "the effect path and the music path decode the same track to the same note count");
    checkEq(static_cast<long long>(sfx.sequence.tracks.size()),
            static_cast<long long>(music.sequence.tracks.size()),
            "with the same track layout");
  }

  // Out-of-range is named, never clamped to song 0.
  const NesRomSong low = decodeNesRomSoundEffect(rom, -1);
  check(!low.ok, "index -1 is refused");
  check(low.error.find("outside") != std::string::npos, "and the error says it is outside the list");
  const NesRomSong high = decodeNesRomSoundEffect(rom, static_cast<int>(rows.size()));
  check(!high.ok, "index == list size is refused");
}

// =============================================================================================
// FF3 — the 97-entry bank-$36 SFX table (docs/126 §3)
// =============================================================================================
void ff3Tests(const std::vector<std::uint8_t>& rom) {
  std::printf(" FF3\n");
  const std::vector<NesSfxEntry> rows = listNesSoundEffects(rom);
  checkEq(static_cast<long long>(rows.size()), 97, "FF3 lists all 97 SFX table entries");
  checkEq(countKind(rows, NesSfxKind::EngineSequenced), 97, "all are EngineSequenced");
  checkEq(countKind(rows, NesSfxKind::RegisterScript), 0, "FF3 has no register scripts");
  for (const NesSfxEntry& row : rows) {
    check(row.row.verified, "an FF3 SFX row is verified: the music decoder reproduces it");
  }
  // Entry 0's header is 36:9387 = file 0x6D397 (bank $36's $8000 window starts at file 0x6C010).
  const NesSfxEntry* first = findTitle(rows, "Sound Effect 00");
  check(first != nullptr, "FF3 lists 'Sound Effect 00'");
  if (first != nullptr) {
    checkEq(static_cast<long long>(first->fileOffset), 0x6D397, "entry 0 header file offset");
    checkEq(static_cast<long long>(first->cpuAddress), 0x9387, "entry 0 header CPU address");
    check(first->evidence.find("36") != std::string::npos, "its evidence names bank $36");
  }
  const NesSfxEntry* last = findTitle(rows, "Sound Effect 96");
  check(last != nullptr, "FF3 lists 'Sound Effect 96' (the id is $60)");
  if (last != nullptr) {
    checkEq(static_cast<long long>(last->fileOffset), 0x6DA76, "entry 96 header file offset");
    checkEq(static_cast<long long>(last->cpuAddress), 0x9A66, "entry 96 header CPU address");
  }

  // ===== THE DECODES: every entry, pinned by totals. =====
  long long totalSequenceNotes = 0;
  long long withNoise = 0;
  long long withSquare2 = 0;
  int failures = 0;
  for (const NesSfxEntry& row : rows) {
    const NesRomSong song = decodeNesRomSoundEffect(rom, row.row.sourceIndex);
    if (!song.ok) {
      ++failures;
      if (failures <= 5) {
        std::printf("    decode error on '%s': %s\n", row.row.title.c_str(), song.error.c_str());
      }
      check(false, "FF3 effect '" + row.row.title + "' decodes");
      continue;
    }
    const long long notes = countSequenceNotes(song);
    if (notes <= 0) {
      std::printf("    FF3 effect '%s' decodes to no notes\n", row.row.title.c_str());
      check(false, "FF3 effect '" + row.row.title + "' has notes");
    }
    // Per-entry counts, printed on request so a doubtful landing can be measured rather than assumed:
    // `AKSEQ_NES_SFX_DEBUG=1 build-verify/tests/nes_sfx.exe`.
    if (akseq::base::debugEnvSet("AKSEQ_NES_SFX_DEBUG")) {
      std::printf("    %s: %lld notes\n", row.row.title.c_str(), notes);
    }
    totalSequenceNotes += notes;
    // ff3ToHub always lands five tracks: sq1, sq2, tri, noise, kick. The SFX format uses sq2 + noise.
    const bool square2 = song.sequence.tracks.size() > 1 && !song.sequence.tracks[1].events.empty();
    const bool noise = song.sequence.tracks.size() > 3 && !song.sequence.tracks[3].events.empty();
    if (square2) ++withSquare2;
    if (noise) ++withNoise;
    check(song.game == NesGame::Ff3, "and carries its game");
    check(song.sequence.driver == akseq::codec::akao::SourceDriver::Akao,
          "the result is the AKAO form the player reads");
    // THE DOUBLED GRID: a one-NES-tick note is 4 master ticks here, and the tempo is 300 BPM, so the
    // sequence's wall clock is the hardware's. Without the doubling AKAO's 3-tick minimum note would drop
    // every length-code-F event (entry 06 is made of nothing else and would decode to silence).
    check(hasTempoNear(song, 300.0), "FF3 effect '" + row.row.title + "' is on the doubled (300 BPM) grid");
  }
  std::printf("    FF3: %lld notes over 97 effects, %lld with square 2, %lld with noise\n",
              totalSequenceNotes, withSquare2, withNoise);
  // The table's 97 WORDS point at 95 unique headers: three ids alias entry 0's header, so among the 97
  // ROWS 40 carry both channels, 24 only square 2 and 33 only noise (the alias is a two-channel header).
  checkEq(withSquare2, 64, "64 table entries carry a square-2 channel (40 both + 24 square-only)");
  checkEq(withNoise, 73, "73 carry a noise channel (40 both + 33 noise-only)");
  checkEq(totalSequenceNotes, 436, "the 97 effects decode to 436 notes (pinned, docs/126 §3.3)");

  // THE GRID'S WITNESS, end to end. Entry $06 (header 36:93EC, square-2 $93F0) is six counted loop plays
  // of two one-NES-tick notes; on the music path's 2-tick grid every one of them is unrepresentable and the
  // entry decodes to SILENCE. Twelve notes is therefore the number that says the doubled grid is in force.
  if (const NesSfxEntry* entrySix = findTitle(rows, "Sound Effect 06"); entrySix != nullptr) {
    const NesRomSong song = decodeNesRomSoundEffect(rom, entrySix->row.sourceIndex);
    check(song.ok, "FF3 entry $06 decodes");
    checkEq(countSequenceNotes(song), 12, "entry $06's six loop plays of two notes = 12 notes");
  }
  if (const NesSfxEntry* entryZero = findTitle(rows, "Sound Effect 00"); entryZero != nullptr) {
    const NesRomSong song = decodeNesRomSoundEffect(rom, entryZero->row.sourceIndex);
    check(song.ok, "FF3 entry $00 decodes");
    checkEq(countSequenceNotes(song), 2, "entry $00's two notes");
  }
  if (const NesSfxEntry* lastRow = findTitle(rows, "Sound Effect 96"); lastRow != nullptr) {
    const NesRomSong song = decodeNesRomSoundEffect(rom, lastRow->row.sourceIndex);
    check(song.ok, "FF3 entry $60 decodes");
    checkEq(countSequenceNotes(song), 6, "entry $60's six notes");
  }

  // THE THREE ALIAS IDS. The table's words for ids $00, $2E and $3A are all $9387: the engine lists one
  // effect three times for three game events. Each row keeps its OWN table id and the three decode the same
  // bytes — the address-matching round trip an earlier draft used would have collapsed them onto id 0.
  {
    long long aliasNotes = -1;
    for (const int id : {0, 46, 58}) {
      char title[32];
      std::snprintf(title, sizeof(title), "Sound Effect %02d", id);
      const NesSfxEntry* row = findTitle(rows, title);
      check(row != nullptr, std::string("FF3 lists alias id '") + title + "'");
      if (row == nullptr) continue;
      const NesRomSong song = decodeNesRomSoundEffect(rom, row->row.sourceIndex);
      check(song.ok, std::string("alias '") + title + "' decodes");
      if (!song.ok) continue;
      checkEq(song.songNumber, id, std::string("alias '") + title + "' keeps its own table id");
      const long long notes = countSequenceNotes(song);
      if (aliasNotes < 0) {
        aliasNotes = notes;
      } else {
        checkEq(notes, aliasNotes, "the alias ids decode the same bytes (one shared header)");
      }
    }
  }

  // Out-of-range.
  const NesRomSong high = decodeNesRomSoundEffect(rom, static_cast<int>(rows.size()));
  check(!high.ok, "an index past FF3's 97 entries is refused");
}

// =============================================================================================
// The music path is unchanged (the SFX functions share its decoders and landings).
// =============================================================================================
void musicPathTests(const std::vector<std::uint8_t>& ff1, const std::vector<std::uint8_t>& ff2,
                    const std::vector<std::uint8_t>& ff3) {
  std::printf(" music path\n");
  const NesRomSong song1 = decodeNesRomSong(ff1, 0);
  check(song1.ok, "FF1's Prelude still decodes through the music path");
  const NesRomSong song2 = decodeNesRomSong(ff2, 18);
  check(song2.ok, "FF2's Battle Theme still decodes through the music path");
  check(song2.sequence.noteCount > 0, "with notes");
  const NesRomSong song3 = decodeNesRomSong(ff3, 42);
  check(song3.ok, "FF3's Battle 2 still decodes through the music path");
  check(song3.sequence.noteCount > 0, "with notes");
  std::printf("    music notes: FF1 %zu, FF2 %zu, FF3 %zu\n", song1.sequence.noteCount,
              song2.sequence.noteCount, song3.sequence.noteCount);
}

void unknownImageTests() {
  std::printf(" unknown image\n");
  const std::vector<std::uint8_t> rom = makeUnknownRom();
  check(listNesSoundEffects(rom).empty(), "a non-FF image lists no sound effects");
  const NesRomSong song = decodeNesRomSoundEffect(rom, 0);
  check(!song.ok, "and decoding from it is refused");
  check(song.error.find("not one of the three") != std::string::npos,
        "with the probe's own reason");
}

}  // namespace

int main() {
  std::printf("nes_sfx: the NES sound-effect collections (docs/124 W2, docs/126)\n");

  unknownImageTests();

  bool present1 = false;
  bool present2 = false;
  bool present3 = false;
  const std::vector<std::uint8_t> ff1 = readFile(fixturePath("Final Fantasy (USA).nes"), present1);
  const std::vector<std::uint8_t> ff2 =
      readFile(fixturePath("Final Fantasy II (USA) (Proto).nes"), present2);
  const std::vector<std::uint8_t> ff3 = readFile(fixturePath("Final Fantasy III (Japan).nes"), present3);
  if (!present1 || !present2 || !present3) {
    std::printf(
        "nes_sfx: SKIPPED - the FF123NES/ fixture set is not present (a ROM is fixture data and is\n"
        "nes_sfx: gitignored, D9). Copy the three .nes images there to run the pinned checks.\n");
    return 3;
  }

  ff1Tests(ff1);
  ff2Tests(ff2);
  ff3Tests(ff3);
  musicPathTests(ff1, ff2, ff3);

  std::printf("nes_sfx: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
