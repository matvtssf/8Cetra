// Akao Sequencer - Radical Dreamers (headerless SNES ROM): the verified music and sound-effect
// facts, GENERATED from the cartridge and cross-checked against the 24 RDSNES `.spc` rips.
//
// DO NOT EDIT. Regenerate with `python tools/make_rd_rom_songs.py` (add --check to only verify).
//
// ROM this was measured on (headerless, 2 MiB, no copier header):
//     RDSNES/BS Radical Dreamers - Le Tresor Interdit (Japan) [T-En by Demiforce v1.4] [n].sfc
//     sha256 83bb5839ed560c05cb98df5bdbcf0ff9f613c5083fa0a097b8536498f47ae48a
//
// WHAT IS GENERATED AND WHAT IS READ AT RUN TIME. Every byte of music and every sound effect is
// read from the user's own ROM at run time; this header carries only STRUCTURAL metadata that
// cannot be recovered after a fresh checkout (the fixtures are gitignored). The 24 titles come
// from the fixture naming convention because the cartridge has NO title table [M: no ASCII or
// 16-bit name table for any of the 24 songs exists; the ID666 text in the rips is research).
//
// EVIDENCE TAGS: [M] measured by tools/make_rd_rom_songs.py; [C] read from the game's 65C816 code;
//                 [U] not established, named rather than guessed.
//
// THE LAYOUT, all [M] unless tagged otherwise:
//   * the driver image: ROM 0x0D0BFC == ARAM $0200, 8128 bytes (ARAM $0200-$21C0). Its 60-byte
//     command-length table is at ARAM $1864 and occurs EXACTLY ONCE in the ROM (0x0D2260), which is
//     how the probe identifies the cartridge WITHOUT reading a header and without the filename.
//   * the song table: ROM 0x0D4208, 24 entries x 3 bytes = (u16 offset, bank $CF), in GAME SONG ID
//     order. [C] the game indexes it as `id*3` at ROM 0x0D04D7 (REP/ASL/ADC/TAX, then
//     LDA $CD4208,X / $CD4209,X / $CD420A,X) and streams the record to ARAM $2400.
//   * each record: u16 length (= 0x24 + span), the 0x24-byte header, then the track region. The
//     records are ONE CONTIGUOUS BLOCK at ROM 0x0FB192..0x0FFB2B followed by 0xFFFF fill.
//   * the header: u16 romBase, u16 endAddr, 8 x u16 track pointers (window-relative to the song
//     bank at ROM 0x0F0000 = HiROM bank $CF), then 16 bytes = a second pointer set (all 24 records
//     repeat the first set; its MEANING IS NOT ESTABLISHED [U], same standing as V4's).
//     Region file offset = 0x0F0000 + romBase; ARAM = file offset - (recordStart - $2400).
//   * the resident SFX bank: length u16 at ROM 0x0D348B (= 0x0C00), payload at ROM 0x0D348D,
//     loaded to ARAM $3300. ARAM $3304 holds 112 u16 slots; a slot is ABSENT when 0. The populated
//     slots are the cartridge's sound effects: 109 listed, 109 walk to an End opcode ($EB/$EC-$EF/$FF)
//     inside the bank, 0 do not [M - reported as partial, never dropped]. Slots 0..111 are populated.
//   * resident blocks (identical in all 24 snapshots, so boot-uploaded) are listed in
//     kRdRomResidentBlocks. The 7 resident BRR samples are DIR slots 0-6.
//
// WHAT IS NOT CLAIMED:
//   * NO SONG OR EFFECT NAMES come from the cartridge. Song titles are the fixture convention;
//     effect titles are positional (`Sound Effect NN`), exactly as the FF4/5/6 SFX bank does.
//   * the per-song SAMPLE packets and the DIR entries the game builds for them in WRAM from the
//     tables at ROM 0x0D408E / 0x0D4250 are NOT reconstructed [U]: the synthesised `.spc` carries
//     the resident blocks and the static DIR prefix, so its bank covers DIR slots 0-6 only.
//   * the effect-id numbering is the driver's table order; the game's own id-to-effect mapping
//     through the APU port protocol is NOT traced [U].

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace akseq::codec::snes {

// --- identity -------------------------------------------------------------------------------

inline constexpr char kRdRomSha256[] = "83bb5839ed560c05cb98df5bdbcf0ff9f613c5083fa0a097b8536498f47ae48a";
inline constexpr std::uint32_t kRdRomFileBytes = 0x200000;

// --- the driver block -----------------------------------------------------------------------

inline constexpr std::uint32_t kRdRomDriverRomBase = 0x0D0BFC;
inline constexpr std::uint16_t kRdRomDriverAramBase = 0x0200;
inline constexpr std::uint32_t kRdRomDriverImageBytes = 0x1FC0;
inline constexpr std::uint32_t kRdRomDriverRomAramDelta = 0x0D09FC;
inline constexpr std::uint16_t kRdRomVcmdLengthsAram = 0x1864;   // driver+0x1664
inline constexpr std::uint16_t kRdRomNoteLadderAram = 0x203B;    // driver+0x1E3B
inline constexpr std::uint16_t kRdRomPitchTableAram = 0x1FF5;    // driver+0x1DF5

// The 60-byte command-length table ($C4..$FF), copied because the probe SEARCHES for it: it is
// the cartridge's structural fingerprint and occurs exactly once.
inline constexpr std::array<std::uint8_t, 60> kRdRomVcmdLengths = {{
    0x01, 0x02, 0x01, 0x02, 0x02, 0x03, 0x00, 0x03, 0x00, 0x02, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x01, 0x00, 0x00, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00, 0x01, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x01, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x01, 0x02, 0x01, 0x02,
    0x01, 0x03, 0x02, 0x01, 0x01, 0x01, 0x03, 0x00, 0x00, 0x01, 0x00, 0x00,
}};

// The 14-byte note ladder and the 12-word pitch table, verified at driver+0x1E3B / +0x1DF5.
inline constexpr std::array<std::uint8_t, 14> kRdRomNoteLadder = {{
    0xC0, 0x60, 0x40, 0x48, 0x30, 0x20, 0x24, 0x18, 0x10, 0x0C, 0x08, 0x06, 0x04, 0x03,
}};
inline constexpr std::array<std::uint16_t, 12> kRdRomPitchTable = {{
    0x0879, 0x08FA, 0x0983, 0x0A14, 0x0AAD, 0x0B50, 0x0BFC, 0x0CB2, 0x0D74, 0x0E41, 0x0F1A, 0x1000,
}};
inline constexpr std::uint8_t kRdRomFirstCommand = 0xC4;
inline constexpr std::array<std::uint8_t, 6> kRdRomEndOpcodes = {{0xEB, 0xEC, 0xED, 0xEE, 0xEF, 0xFF}};

// --- the music ------------------------------------------------------------------------------

inline constexpr std::uint32_t kRdRomSongTableRom = 0x0D4208;
inline constexpr std::size_t kRdRomSongCount = 24;
inline constexpr std::size_t kRdRomSongTableEntryBytes = 3;
inline constexpr std::uint8_t kRdRomSongTableBank = 0xCF;
inline constexpr std::uint32_t kRdRomSongBankRomBase = 0x0F0000;
inline constexpr std::uint32_t kRdRomSongsBlockRom = 0x0FB192;
inline constexpr std::uint32_t kRdRomSongRecordLengthBytes = 2;
inline constexpr std::uint32_t kRdRomSongRecordHeaderBytes = 0x24;
inline constexpr std::uint16_t kRdRomSongHeaderAram = 0x2400;
inline constexpr std::uint16_t kRdRomTrackRegionAramBase = 0x2424;

// The 24 x 3-byte game song table, kept so the probe can find it by content.
inline constexpr std::array<std::uint8_t, 72> kRdRomSongTable = {{
    0x92, 0xB1, 0xCF, 0xBF, 0xB1, 0xCF, 0xF8, 0xB7, 0xCF, 0xA0, 0xB9, 0xCF, 0x5C, 0xBB, 0xCF, 0x21,
    0xBF, 0xCF, 0x81, 0xC2, 0xCF, 0xFE, 0xC6, 0xCF, 0x82, 0xCC, 0xCF, 0xD2, 0xCF, 0xCF, 0x58, 0xD0,
    0xCF, 0x3D, 0xD1, 0xCF, 0x58, 0xD2, 0xCF, 0xF0, 0xD2, 0xCF, 0x93, 0xD3, 0xCF, 0x79, 0xDA, 0xCF,
    0xEF, 0xDB, 0xCF, 0x79, 0xDC, 0xCF, 0x4F, 0xE0, 0xCF, 0x28, 0xE2, 0xCF, 0xA5, 0xE5, 0xCF, 0x64,
    0xEA, 0xCF, 0xE9, 0xF9, 0xCF, 0xC5, 0xFA, 0xCF,
}};

// --- one generated song entry ---------------------------------------------------------------

struct RdRomGeneratedSong {
  // THE FIXTURE NUMBER is the soundtrack order the rips are named in (01..24); the list the
  // application shows is in THIS order so the first row is song 01 and the last is song 24.
  int fixtureNumber = 0;
  // THE GAME'S OWN SONG ID: the index into the 24x3 table at kRdRomSongTableRom.
  int recordIndex = 0;
  std::string_view title;
  std::string_view titleSource;
  std::string_view fixtureName;
  // The record's length word (u16 = 0x24 + span) and the header that follows it.
  std::uint32_t recordRom = 0;
  std::uint32_t headerRom = 0;
  std::uint32_t regionRom = 0;
  std::uint32_t span = 0;
  std::uint16_t romBase = 0;
  std::uint16_t endAddr = 0;
  std::array<std::uint16_t, 8> trackPointers{};
  // The snapshot that matched this record byte for byte, by content hash.
  std::string_view matchedFixtureSha256;
};

// FIXTURE ORDER (01..24). Verified: every record is reproduced EXACTLY by its fixture's ARAM $2400
// block, and the 24 matches are a bijection onto the 24 records.
inline constexpr std::array<RdRomGeneratedSong, 24> kRdRomSongs = {{
    {1, 1, "01 Summer Day", "fixture naming convention (RDSNES/): 01 Summer Day.spc; ID666 text: \"Day of Summer\"", "01 Summer Day.spc",
     0x0FB1BF, 0x0FB1C1, 0x0FB1E5, 0x0613, 0xB1E5, 0xB7F8,
     {0xB1E5, 0xB37A, 0xB489, 0xB589, 0xB643, 0xB6F2, 0xB78E, 0xB7F8},
     "f28ad84a0e68d09d6951fc766c76d820038349383399634f0937e5cb8c7549e3"},
    {2, 6, "02 Under the Moonlight", "fixture naming convention (RDSNES/): 02 Under the Moonlight.spc; ID666 text: \"Under the Moonlight\"", "02 Under the Moonlight.spc",
     0x0FC281, 0x0FC283, 0x0FC2A7, 0x0457, 0xC2A7, 0xC6FE,
     {0xC2A7, 0xC2C5, 0xC2DB, 0xC3CF, 0xC43D, 0xC552, 0xC690, 0xC6A9},
     "93cf237fcb4d14d4eaf2ca8d19a98d8f53ffd0bd65841f642295c06c370e9ebe"},
    {3, 18, "03 Strange Presentiment", "fixture naming convention (RDSNES/): 03 Strange Presentiment.spc; ID666 text: \"Strange Presentiment\"", "03 Strange Presentiment.spc",
     0x0FE04F, 0x0FE051, 0x0FE075, 0x01B3, 0xE075, 0xE228,
     {0xE075, 0xE0AC, 0xE0DB, 0xE10D, 0xE12F, 0xE19E, 0xE1E7, 0xE20A},
     "d0fd9576d0cb2a5363db30a313a2071f4d7cdcb74c1edc03f89e641796f4818a"},
    {4, 15, "04 Sneaking Around", "fixture naming convention (RDSNES/): 04 Sneaking Around.spc; ID666 text: \"Sneaking Around\"", "04 Sneaking Around.spc",
     0x0FDA79, 0x0FDA7B, 0x0FDA9F, 0x0150, 0xDA9F, 0xDBEF,
     {0xDA9F, 0xDADD, 0xDB05, 0xDB58, 0xDBEF, 0xDBEF, 0xDBEF, 0xDBEF},
     "0122f43a2ca80ada08731aa692e1eb17085a555e1aad0f12b2f81c5eb8950ded"},
    {5, 5, "05 Gale", "fixture naming convention (RDSNES/): 05 Gale.spc; ID666 text: \"Gale\"", "05 Gale.spc",
     0x0FBF21, 0x0FBF23, 0x0FBF47, 0x033A, 0xBF47, 0xC281,
     {0xBF47, 0xBFCE, 0xC002, 0xC1E2, 0xC1CA, 0xC244, 0xC118, 0xC256},
     "61c3737aedeaca07f8d2b770065a460212d1de9d67ec494b5b1b1d00b19b66e5"},
    {6, 17, "06 Viper Mansion", "fixture naming convention (RDSNES/): 06 Viper Mansion.spc; ID666 text: \"Snakebone Mansion\"", "06 Viper Mansion.spc",
     0x0FDC79, 0x0FDC7B, 0x0FDC9F, 0x03B0, 0xDC9F, 0xE04F,
     {0xDC9F, 0xDD38, 0xDDE2, 0xDE9E, 0xE00B, 0xDF8B, 0xDF45, 0xE02A},
     "cc0b37f3d347e2ed4901d9c051fb85f0c179c3e5c75a1a72867406e3b040644a"},
    {7, 4, "07 The Girl Who Stole the Stars", "fixture naming convention (RDSNES/): 07 The Girl Who Stole the Stars.spc; ID666 text: \"The Girl Who Stole the Star\"", "07 The Girl Who Stole the Stars.spc",
     0x0FBB5C, 0x0FBB5E, 0x0FBB82, 0x039F, 0xBB82, 0xBF21,
     {0xBB82, 0xBC02, 0xBC72, 0xBD3D, 0xBDDF, 0xBE6B, 0xBEAD, 0xBEF1},
     "a613a76ae92c5a2a0b6af0285c3b246b42faa160747aae7d0b0c9a7b4c9793b3"},
    {8, 2, "08 Far Promise ~ Dream Shore", "fixture naming convention (RDSNES/): 08 Far Promise ~ Dream Shore.spc; ID666 text: \"Far Promise ~ Dream Shore (1)\"", "08 Far Promise ~ Dream Shore.spc",
     0x0FB7F8, 0x0FB7FA, 0x0FB81E, 0x0182, 0xB81E, 0xB9A0,
     {0xB81E, 0xB85A, 0xB88E, 0xB8B6, 0xB8EE, 0xB920, 0xB94C, 0xB97F},
     "67be2cd47cf41e27bd648753f00a3ee0486dd74c2634e8e4c0cd202421455353"},
    {9, 3, "09 Requiem ~ Dream Shore", "fixture naming convention (RDSNES/): 09 Requiem ~ Dream Shore.spc; ID666 text: \"Requiem ~ Dream Shore (2)\"", "09 Requiem ~ Dream Shore.spc",
     0x0FB9A0, 0x0FB9A2, 0x0FB9C6, 0x0196, 0xB9C6, 0xBB5C,
     {0xB9C6, 0xBA2B, 0xBA63, 0xBA8A, 0xBAB7, 0xBAE6, 0xBB0F, 0xBB3B},
     "b4eea9d3bd5405556531d1e8baf4c8e87c71767ad2d780095353d41268072e1e"},
    {10, 7, "10 Frozen Flame", "fixture naming convention (RDSNES/): 10 Frozen Flame.spc; ID666 text: \"Frozen Flame\"", "10 Frozen Flame.spc",
     0x0FC6FE, 0x0FC700, 0x0FC724, 0x055E, 0xC724, 0xCC82,
     {0xC724, 0xC7DC, 0xC8AF, 0xC9A6, 0xCA48, 0xCAB4, 0xCB1D, 0xCBDF},
     "46cbb09609fb3f97467f8a34772a34ba30469d11780d7977b5966730bfe378d0"},
    {11, 8, "11 Portal to Open Grounds", "fixture naming convention (RDSNES/): 11 Portal to Open Grounds.spc; ID666 text: \"Portal to Open Grounds\"", "11 Portal to Open Grounds.spc",
     0x0FCC82, 0x0FCC84, 0x0FCCA8, 0x032A, 0xCCA8, 0xCFD2,
     {0xCCA8, 0xCDDF, 0xCE5A, 0xCED5, 0xCF3E, 0xCFAD, 0xCFD2, 0xCFD2},
     "e37f0e8daddfecd114525686d2577044bc5d0281a65846e409c61f8b48a8b367"},
    {12, 19, "12 Facing", "fixture naming convention (RDSNES/): 12 Facing.spc; ID666 text: \"Facing\"", "12 Facing.spc",
     0x0FE228, 0x0FE22A, 0x0FE24E, 0x0357, 0xE24E, 0xE5A5,
     {0xE24E, 0xE2CC, 0xE354, 0xE3CA, 0xE43E, 0xE4A3, 0xE4F8, 0xE565},
     "ab67aa33d6b0372f9648ba787d8be36f59d0135c30e3cb1efcd7667cd756cee3"},
    {13, 14, "13 Final Confrontation", "fixture naming convention (RDSNES/): 13 Final Confrontation.spc; ID666 text: \"Final Confrontation\"", "13 Final Confrontation.spc",
     0x0FD393, 0x0FD395, 0x0FD3B9, 0x06C0, 0xD3B9, 0xDA79,
     {0xD3B9, 0xD446, 0xD523, 0xD66A, 0xD9EA, 0xDA33, 0xD4EE, 0xD6BE},
     "46f0b9238b3279dd0bade2bc8d3fb44d860ef21abb8ae818795fe94f63222b4f"},
    {14, 20, "14 Epilogue ~ Dream Shore", "fixture naming convention (RDSNES/): 14 Epilogue ~ Dream Shore.spc; ID666 text: \"Epilogue ~ Dream Shore (3)\"", "14 Epilogue ~ Dream Shore.spc",
     0x0FE5A5, 0x0FE5A7, 0x0FE5CB, 0x0499, 0xE5CB, 0xEA64,
     {0xE5CB, 0xE620, 0xE66D, 0xE6B6, 0xE720, 0xE77F, 0xE7DC, 0xE93D},
     "41f91ed4a40c684fe98acc7d8cc1a784b6c6381ba33037764b2b02628af76d48"},
    {15, 21, "15 Ending ~ Le Tresor Interdit", "fixture naming convention (RDSNES/): 15 Ending ~ Le Tresor Interdit.spc; ID666 text: \"Ending ~ Le Tresor Interdit\"", "15 Ending ~ Le Tresor Interdit.spc",
     0x0FEA64, 0x0FEA66, 0x0FEA8A, 0x0F5F, 0xEA8A, 0xF9E9,
     {0xEA8A, 0xEC01, 0xED89, 0xF017, 0xF2E1, 0xF638, 0xF889, 0xF93D},
     "0defa921a5c23e2fd9113c72a7dd9e145d10402d9894effb6f04d2fc678e4258"},
    {16, 11, "16 Dungeon Ambience", "fixture naming convention (RDSNES/): 16 Dungeon Ambience.spc; no ID666 text", "16 Dungeon Ambience.spc",
     0x0FD13D, 0x0FD13F, 0x0FD163, 0x00F5, 0xD163, 0xD258,
     {0xD163, 0xD182, 0xD192, 0xD1A2, 0xD1A3, 0xD1DB, 0xD213, 0xD258},
     "117418c3c85aa0fe0875597d1370b16e79c8c3abc4b41b0375d20c0cf65bff3c"},
    {17, 12, "17 Footsteps Ambience", "fixture naming convention (RDSNES/): 17 Footsteps Ambience.spc; no ID666 text", "17 Footsteps Ambience.spc",
     0x0FD258, 0x0FD25A, 0x0FD27E, 0x0072, 0xD27E, 0xD2F0,
     {0xD27E, 0xD29E, 0xD2B8, 0xD2D0, 0xD2E0, 0xD2F0, 0xD2F0, 0xD2F0},
     "1ff31d0560ad7242ab877b7e71f4dfa41168fa4eec26cd240861bb3d4932fd44"},
    {18, 13, "18 Forest Ambience", "fixture naming convention (RDSNES/): 18 Forest Ambience.spc; ID666 text: \"Voices\"", "18 Forest Ambience.spc",
     0x0FD2F0, 0x0FD2F2, 0x0FD316, 0x007D, 0xD316, 0xD393,
     {0xD316, 0xD334, 0xD34E, 0xD393, 0xD393, 0xD393, 0xD393, 0xD393},
     "50e1a3ed509609b69ee0ebeb127ab8324b2bd5607434e5eaf1b7fd998e50cfec"},
    {19, 22, "19 Industrial Ambience", "fixture naming convention (RDSNES/): 19 Industrial Ambience.spc; no ID666 text", "19 Industrial Ambience.spc",
     0x0FF9E9, 0x0FF9EB, 0x0FFA0F, 0x00B6, 0xFA0F, 0xFAC5,
     {0xFA0F, 0xFA23, 0xFA3D, 0xFA6D, 0xFA88, 0xFA8A, 0xFA9F, 0xFAAC},
     "703be34fed1271c8d7001613e978c3042482a507976159261a5f8feb835085d5"},
    {20, 23, "20 Poltergeist Ambience", "fixture naming convention (RDSNES/): 20 Poltergeist Ambience.spc; no ID666 text", "20 Poltergeist Ambience.spc",
     0x0FFAC5, 0x0FFAC7, 0x0FFAEB, 0x0040, 0xFAEB, 0xFB2B,
     {0xFAEB, 0xFB13, 0xFB2B, 0xFB2B, 0xFB2B, 0xFB2B, 0xFB2B, 0xFB2B},
     "65991fef85dd6b37a5bb2ff77a70c106a2498ff3192174921d6d8214e85ecf2a"},
    {21, 10, "21 Ratchet Ambience", "fixture naming convention (RDSNES/): 21 Ratchet Ambience.spc; no ID666 text", "21 Ratchet Ambience.spc",
     0x0FD058, 0x0FD05A, 0x0FD07E, 0x00BF, 0xD07E, 0xD13D,
     {0xD07E, 0xD0B3, 0xD0C4, 0xD0DA, 0xD0F5, 0xD106, 0xD13D, 0xD13D},
     "0e20991e73ea1a80a0044ed90b3af662ba4527d0d44835505329228bc0748603"},
    {22, 16, "22 River Ambience", "fixture naming convention (RDSNES/): 22 River Ambience.spc; no ID666 text", "22 River Ambience.spc",
     0x0FDBEF, 0x0FDBF1, 0x0FDC15, 0x0064, 0xDC15, 0xDC79,
     {0xDC15, 0xDC2B, 0xDC3A, 0xDC4A, 0xDC79, 0xDC79, 0xDC79, 0xDC79},
     "2e64acba42a5534816a8dcc19a949d22de1e7249329c4762155592d85ee7766b"},
    {23, 9, "23 Wind Ambience", "fixture naming convention (RDSNES/): 23 Wind Ambience.spc; no ID666 text", "23 Wind Ambience.spc",
     0x0FCFD2, 0x0FCFD4, 0x0FCFF8, 0x0060, 0xCFF8, 0xD058,
     {0xCFF8, 0xD01A, 0xD038, 0xD048, 0xD058, 0xD058, 0xD058, 0xD058},
     "014e75dd8e3a03c3502b7502f1ab557303eca68b3d603658f952ba6de46311d7"},
    {24, 0, "24 Huh", "fixture naming convention (RDSNES/): 24 Huh.spc; ID666 text: \"Huh?\"", "24 Huh.spc",
     0x0FB192, 0x0FB194, 0x0FB1B8, 0x0007, 0xB1B8, 0xB1BF,
     {0xB1B8, 0xB1BF, 0xB1BF, 0xB1BF, 0xB1BF, 0xB1BF, 0xB1BF, 0xB1BF},
     "72ba47bf9772ff10d60c49adee9dbb617187cff55fd97675482e04e46dab1d5c"},
}};

// --- the resident blocks and the SFX bank ---------------------------------------------------

struct RdRomRomBlock {
  std::uint32_t rom = 0;
  std::uint16_t aram = 0;
  std::uint32_t bytes = 0;
};

// Every block here is byte-identical across all 24 snapshots, i.e. uploaded at boot [M].
inline constexpr std::array<RdRomRomBlock, 3> kRdRomResidentBlocks = {{
    {0x0D348D, 0x3300, 0x0C00},  // the resident SFX bank (112-slot table + command streams)
    {0x0D2BEF, 0x3F00, 0x085E},  // the seven resident BRR samples (S-DSP DIR slots 0-6)
    {0x0D344F, 0x2200, 0x003C},  // the static sample-directory prefix (15 entries)
}};

inline constexpr std::uint32_t kRdRomSfxLengthRom = 0x0D348B;  // u16 = 0x0C00
inline constexpr std::uint32_t kRdRomSfxBankRom = 0x0D348D;
inline constexpr std::uint16_t kRdRomSfxBankAram = 0x3300;
inline constexpr std::uint32_t kRdRomSfxBankBytes = 0x0C00;
inline constexpr std::uint32_t kRdRomSfxTableRom = 0x0D3491;
inline constexpr std::uint16_t kRdRomSfxTableAram = 0x3304;
inline constexpr std::size_t kRdRomSfxSlots = 112;
inline constexpr std::uint32_t kRdRomSfxRomAramDelta = 0x0D018D;
// Measured: 109 populated slots, 109 terminate, 0 do not (listed with a caveat).
inline constexpr std::size_t kRdRomSfxListedRows = 109;
inline constexpr std::size_t kRdRomSfxVerifiedRows = 109;
inline constexpr int kRdRomSfxFirstId = 0;
inline constexpr int kRdRomSfxLastId = 111;

// --- the synthesised .spc container ---------------------------------------------------------

// The .spc header bytes every fixture agrees on (the signature block through 0x23). A synthesised
// image is a real .spc so the ONE snapshot loader/decoder path can read it.
inline constexpr std::array<std::uint8_t, 0x24> kRdRomSpcHeaderPrefix = {{
    0x53, 0x4E, 0x45, 0x53, 0x2D, 0x53, 0x50, 0x43, 0x37, 0x30, 0x30, 0x20, 0x53, 0x6F, 0x75, 0x6E,
    0x64, 0x20, 0x46, 0x69, 0x6C, 0x65, 0x20, 0x44, 0x61, 0x74, 0x61, 0x20, 0x76, 0x30, 0x2E, 0x33,
    0x30, 0x1A, 0x1A, 0x1A,
}};

struct RdRomDspConstant {
  std::uint8_t reg = 0;
  std::uint8_t value = 0;
};

// The S-DSP registers that are IDENTICAL in all 24 snapshots - the driver's boot-written profile.
// Everything else is per-song runtime state and is left zero in a synthesised image. DIR ($5D) is
// here, which is the register that makes a sample directory readable at all.
inline constexpr std::array<RdRomDspConstant, 57> kRdRomDspConstants = {{
    {0x07, 0xA0},
    {0x09, 0x00},
    {0x0A, 0x00},
    {0x0B, 0x00},
    {0x0E, 0x00},
    {0x17, 0xA0},
    {0x18, 0x00},
    {0x19, 0x00},
    {0x1A, 0x00},
    {0x1B, 0x00},
    {0x1D, 0x00},
    {0x1E, 0x00},
    {0x1F, 0x00},
    {0x27, 0xA0},
    {0x28, 0x00},
    {0x29, 0x00},
    {0x2A, 0x00},
    {0x2B, 0x00},
    {0x2E, 0x00},
    {0x2F, 0x00},
    {0x37, 0xA0},
    {0x38, 0x00},
    {0x39, 0x00},
    {0x3A, 0x00},
    {0x3B, 0x00},
    {0x3E, 0x00},
    {0x3F, 0x00},
    {0x47, 0xA0},
    {0x48, 0x00},
    {0x49, 0x00},
    {0x4A, 0x00},
    {0x4B, 0x00},
    {0x4E, 0x00},
    {0x4F, 0x00},
    {0x57, 0xA0},
    {0x58, 0x00},
    {0x59, 0x00},
    {0x5A, 0x00},
    {0x5B, 0x00},
    {0x5C, 0x00},
    {0x5D, 0x22},
    {0x5E, 0x00},
    {0x5F, 0x00},
    {0x67, 0xA0},
    {0x68, 0x00},
    {0x69, 0x00},
    {0x6A, 0x00},
    {0x6B, 0x00},
    {0x6E, 0x00},
    {0x6F, 0x00},
    {0x77, 0xA0},
    {0x78, 0x00},
    {0x79, 0x00},
    {0x7A, 0x00},
    {0x7B, 0x00},
    {0x7E, 0x00},
    {0x7F, 0x00},
}};
// Measured as VARYING across the snapshots (per-song echo/voice state), named for the record:
// $00, $01, $02, $03, $04, $05, $06, $08, $0C, $0D, $0F, $10, $11, $12, $13, $14, $15, $16, $1C, $20, $21, $22, $23, $24, $25, $26, $2C, $2D, $30, $31, $32, $33, $34, $35, $36, $3C, $3D, $40, $41, $42, $43, $44, $45, $46, $4C, $4D, $50, $51, $52, $53, $54, $55, $56, $60, $61, $62, $63, $64, $65, $66, $6C, $6D, $70, $71, $72, $73, $74, $75, $76, $7C, $7D

}  // namespace akseq::codec::snes

