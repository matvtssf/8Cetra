// GENERATED FILE -- do not edit by hand. Regenerate with
// GENERATED-PROVENANCE generator-sha256=6bc00ebe99b766d60a4b6a4faf38e7ca4d158157e4b5376a9baac4875441ebf5 generators=tools/make_ct_rom_slot_map.py
//     python tools/make_ct_rom_slot_map.py
// (fixtures gitignored: CTSNES/Chrono Trigger (USA).sfc and the 92 CTSNES/*.spc snapshots; the evidence,
// including the 90 (song, snapshot) pairs, is in scratch/ct/ct_slot_map_report.txt).
//
// WHERE THIS DATA COMES FROM. The cartridge holds a song's BYTES, but not the live S-DSP state: which
// sample sat in which S-DSP directory slot when the loader ran, where each loop was, and how each slot
// was tuned. The 92 SPC snapshots are the oracle for that state -- each was captured while the game
// played one song -- and the cartridge is the destination. This table joins the two: for every matched
// ROM song it lists the slots the song's programs can name, and for each slot the BRR payload's byte
// range in the cartridge image, its loop point in BRR bytes, and the raw per-slot tuning word.
//
// THE MATCHING EVIDENCE. The ROM scan finds 95 V4 song headers (the `v4HeaderAt` predicate). Headers
// 1..82 are the game's real songs; header 0 (a stray 2977-byte candidate) and headers 83..94 (near-64-KiB
// garbage spans) are false positives kept as placeholders so an index means the same thing here and in
// the ROM probe. 82 songs match a snapshot for 90 (song, snapshot) pairs: 89 snapshots carry a
// byte-identical track region, and one pair -- song 50 with "314 Last Battle.spc" -- differs in exactly
// 8 relocated 2-byte absolute pointers (16 changing bytes), every one the ROM word plus the same
// constant delta 0x8015. The 13 unmatched headers are 0 and 83..94; the two snapshot files that match no
// ROM song are "999 Ozzie Laugh.spc" and "999 Unknown Fanfare.spc" (special captures, not songs).
//
// THE PER-SONG PLAN. Each matched song takes ONE canonical snapshot, chosen deterministically from its
// captures. The rule, in order: exclude titles containing "(Looped)" (case-insensitive); prefer a title
// with NO parentheses at all, so the plain base capture wins over a ripper-annotated "(Extended)" /
// "(Variant N)" / "(No Water)" / "(Faster)" take; then prefer a filename without the "999" prefix; then
// the smallest filename. If every surviving capture is annotated, the "no parentheses" preference is
// skipped and the filename ordering decides, so a family is never unresolvable. Song 24 picks
// "102 Chrono Trigger.spc", never the "(Looped)" variant; songs 13/45/47/52 pick the plain captures
// "205 Lavos' Theme.spc", "204 People Without Hope.spc", "216 Underground Sewer.spc" and
// "999 Lavos Stirs.spc"; the only baked titles that keep parentheses are the "Blackbird (Inside)" /
// "Blackbird (Outside)" rips, whose parentheses are part of the track name. The plan is
// the canonical snapshot's longest packed DSP-directory chain, read under the same rules as the C++
// import path: DIR page from register $5D, 9-byte BRR walks to the END block, echo-ring ($6D) entries
// rejected, one row per distinct start. Rows are in ascending slot order because in this driver the
// sequence's $DC ProgramChange operand IS the S-DSP slot.
//
// UNMATCHED SONGS HAVE NO PLAN. For them `matched == 0`, `firstSlot == 0`, `slotCount == 0`,
// `omitted == 0` and `skippedShort == 0`; a consumer keeps its positional placeholder and must not
// invent samples.
//
// TWO KINDS OF NO-ROW, AND THEY ARE NOT THE SAME GAP. `omitted` is a chain row whose exact BRR payload
// appears NOWHERE in the cartridge image, so no ROM route can serve it. Exactly two such payloads exist,
// the 18-byte sha256 ef288a580a039be5346ef74b9dd53156a74785a26922672be31fe131030007f7 (songs 1, 17, 75)
// and the 9-byte sha256 475b01d45a623f372d4d617cc0c310fed36136242ec8fb5aa0ed6b3d82cad0be (songs 11, 21,
// 23, 39): one-BRR-block edge samples the S-DSP built at run time, not cartridge data.
//
// `skippedShort` IS THE SHARED IMPORT FLOOR. The C++ `.spc` slot bank is built on
// `buildSnesAutoBankForImport`, which skips any sample that decodes to fewer than
// `kAutoMinPcmSamples` (32) PCM frames; S-DSP BRR blocks are 16 frames each, so a single 9-byte block is
// below the floor and never becomes an articulation. The snapshots still list those stale DIR chain
// entries, so this plan drops them too and counts them here instead of transcribing rows the `.spc`
// route would not have: 9 rows in songs 4, 14 (two rows), 22, 34, 41, 44, 65 and 70, all resident
// single-block entries. Chain rows = rows + omitted + skippedShort. After the floor every plan row is at
// least 18 bytes (two BRR blocks, 32 decoded frames), so a song's rows + omitted equal the `.spc` slot
// bank's articulation count for that snapshot and the two routes can be compared row for row.
//
// LOOP OFFSETS ARE BRR BYTE OFFSETS. `loopOffsetBytes` is the snapshot directory's loop ARAM address
// minus the sample's start, i.e. a byte offset into the row's `brrBytes` payload (the S-DSP loop point
// in BRR-byte units) -- NOT an ARAM address and NOT an absolute ROM address. `kCtRomNoLoop` means the
// directory's loop is not inside the stream or the END block's LOOP flag is clear; play it one-shot.
//
// `resident` ROWS ARE CARTRIDGE DATA OUTSIDE THE PACKED BANK. The cartridge's 62 packed
// length-prefixed BRR records (region 0x7730D..0xA8ACC, 202563 payload bytes) are the main sample bank.
// Some samples the snapshots load are not in that chain: the driver's resident SFX run at 0x740B6 and a
// few tiny blocks whose bytes recur elsewhere in the image. `resident == 1` means exactly that -- the
// bytes ARE in the cartridge and are byte-identical at `romOffset`, but the row is not one of the 62
// packed records. Both kinds are playable from the ROM by content.
//
// `trackSpan` is the ROM song header's own track-region span, (end - region) & 0xFFFF exactly as the
// probe computes it (0 for an unmatched plan). A consumer should compare its own discovered span with
// this field before applying the plan, so a different or patched cartridge dump cannot silently read
// wrong ROM offsets.
//
// `tuningWord` is the RAW 16-bit word the CT driver's per-slot tuning table holds for the slot. The
// driver's instrument loader names the table (ARAM 0x1F00 in all 92 snapshots; the loader itself is at
// ARAM 0x1AD2 in 91 snapshots and at 0x1ABA in "314 Last Battle.spc", whose driver image sits 0x18
// lower, and it still names table page 0x1F00), and tuningWord = u16le[table + 2*slot].
// `kCtRomNoTuning` is the driver's own "no entry" sentinel; the app keeps the bank's default pitch for
// such a slot. This is a raw word, not a key: apply the AKAO SNES tuning law where a pitch is needed.
//
// The data below is plain constexpr aggregate data: no runtime construction, no allocations, and the
// header is expected to compile warning-free as C++20.

#pragma once

#include <cstddef>
#include <cstdint>

namespace akseq::codec::snes {

// The ROM probe's song count: every V4 header, real song or placeholder.
inline constexpr std::size_t kCtRomSongCount = 95;

// loopOffsetBytes sentinel: the slot does not loop (play the row one-shot).
inline constexpr std::uint16_t kCtRomNoLoop = 0xFFFF;

// tuningWord sentinel: the snapshot's tuning table has no entry for this slot.
inline constexpr std::uint16_t kCtRomNoTuning = 0xFFFF;

struct CtRomSlotSample {
  std::uint16_t slot = 0;                        // the $DC ProgramChange operand /
                                                 // S-DSP DIR slot
  std::uint16_t loopOffsetBytes = kCtRomNoLoop;  // loop start, BRR BYTE offset into
                                                 // the payload; kCtRomNoLoop = no loop
  std::uint16_t tuningWord = kCtRomNoTuning;     // raw per-slot tuning word from the
                                                 // snapshot's table
  std::uint32_t romOffset = 0;                   // BRR payload's file offset in the
                                                 // cartridge image
  std::uint32_t brrBytes = 0;                    // payload length (multiple of 9)
  std::uint8_t looped = 0;                       // 1 = loop at loopOffsetBytes
  std::uint8_t resident = 0;                     // 1 = not one of the 62 packed
                                                 // records; bytes located elsewhere
                                                 // in the ROM (still byte-identical)
};

struct CtRomSongPlan {
  std::uint16_t firstSlot = 0;  // index into kCtRomSlotSamples
  std::uint16_t slotCount = 0;  // rows for this song, ascending slot order
  std::uint8_t matched = 0;     // 0 = no snapshot matched this ROM header
  std::uint8_t pwm = 0;         // 1 = the driver-resident slot-16 PWM row applies
  std::uint16_t omitted = 0;    // chain rows the cartridge does not hold
  std::uint16_t skippedShort = 0;  // chain rows below the shared import floor
                                   // (<32 decoded PCM frames: one 9-byte BRR
                                   // block), which the .spc slot bank drops too
  std::uint16_t trackSpan = 0;  // the ROM header's own track-region span (0 =
                                // unmatched); compare before applying the plan
};

// One row per (song, slot), grouped by song and ascending slot within a song. The comment
// on each row is: slot, the ROM payload location, and the loop point in BRR bytes.
inline constexpr CtRomSlotSample kCtRomSlotSamples[] = {
    // song 1, snapshot 105 Memories of Green.spc, span 1179
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x001Bu, 0xF0E9u, 0x0009BBF9u, 0x00001D25u, 1u, 0u},  // slot 32: ROM 0x9BBF9, loop 0x001B
    {33u, 0x0F5Du, 0x9C52u, 0x0008467Du, 0x00000FFFu, 1u, 0u},  // slot 33: ROM 0x8467D, loop 0x0F5D
    {34u, 0x07BCu, 0x00FFu, 0x00087D66u, 0x00000BF4u, 1u, 0u},  // slot 34: ROM 0x87D66, loop 0x07BC
    // song 2, snapshot 109 Wind Scene.spc, span 1141
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x001Bu, 0xF0E9u, 0x0009BBF9u, 0x00001D25u, 1u, 0u},  // slot 32: ROM 0x9BBF9, loop 0x001B
    {33u, 0xFFFFu, 0x0000u, 0x00085A67u, 0x00001356u, 0u, 0u},  // slot 33: ROM 0x85A67, one-shot
    {34u, 0xFFFFu, 0x0000u, 0x0007DF96u, 0x00000414u, 0u, 0u},  // slot 34: ROM 0x7DF96, one-shot
    {35u, 0x084Cu, 0x00AFu, 0x0009595Bu, 0x000010AAu, 1u, 0u},  // slot 35: ROM 0x9595B, loop 0x084C
    {36u, 0xFFFFu, 0x0078u, 0x00078B84u, 0x00000FE4u, 0u, 0u},  // slot 36: ROM 0x78B84, one-shot
    {37u, 0x07BCu, 0x00FFu, 0x00087D66u, 0x00000BF4u, 1u, 0u},  // slot 37: ROM 0x87D66, loop 0x07BC
    {38u, 0x0BACu, 0x00B6u, 0x00089698u, 0x00000C21u, 1u, 0u},  // slot 38: ROM 0x89698, loop 0x0BAC
    // song 3, snapshot 304 Corridors of Time.spc, span 1605
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x0A83u, 0x00FEu, 0x0009ED64u, 0x00000AD4u, 1u, 0u},  // slot 32: ROM 0x9ED64, loop 0x0A83
    {33u, 0x0507u, 0x003Cu, 0x000A6124u, 0x00001B75u, 1u, 0u},  // slot 33: ROM 0xA6124, loop 0x0507
    {34u, 0x0A9Eu, 0x74E1u, 0x0009D920u, 0x00000B76u, 1u, 0u},  // slot 34: ROM 0x9D920, loop 0x0A9E
    {35u, 0x0BACu, 0x00B6u, 0x00089698u, 0x00000C21u, 1u, 0u},  // slot 35: ROM 0x89698, loop 0x0BAC
    {36u, 0xFFFFu, 0x0000u, 0x0007F542u, 0x00000E8Eu, 0u, 0u},  // slot 36: ROM 0x7F542, one-shot
    {37u, 0xFFFFu, 0x00C1u, 0x000803D2u, 0x00000759u, 0u, 0u},  // slot 37: ROM 0x803D2, one-shot
    {38u, 0xFFFFu, 0x00C0u, 0x00080B2Du, 0x00000870u, 0u, 0u},  // slot 38: ROM 0x80B2D, one-shot
    {39u, 0xFFFFu, 0x0000u, 0x00081CE9u, 0x0000114Cu, 0u, 0u},  // slot 39: ROM 0x81CE9, one-shot
    {40u, 0xFFFFu, 0x0078u, 0x00078B84u, 0x00000FE4u, 0u, 0u},  // slot 40: ROM 0x78B84, one-shot
    // song 4, snapshot 220 Rhythm of Wind, Sky and Earth.spc, span 678
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0xFFFFu, 0x00C8u, 0x0008E1C3u, 0x00000AF8u, 0u, 0u},  // slot 32: ROM 0x8E1C3, one-shot
    {33u, 0xFFFFu, 0x00A0u, 0x00078954u, 0x0000022Eu, 0u, 0u},  // slot 33: ROM 0x78954, one-shot
    {34u, 0xFFFFu, 0x00C1u, 0x000803D2u, 0x00000759u, 0u, 0u},  // slot 34: ROM 0x803D2, one-shot
    {35u, 0xFFFFu, 0x0000u, 0x0007F542u, 0x00000E8Eu, 0u, 0u},  // slot 35: ROM 0x7F542, one-shot
    {36u, 0xFFFFu, 0x0000u, 0x00081CE9u, 0x0000114Cu, 0u, 0u},  // slot 36: ROM 0x81CE9, one-shot
    {37u, 0xFFFFu, 0x00C0u, 0x00080B2Du, 0x00000870u, 0u, 0u},  // slot 37: ROM 0x80B2D, one-shot
    {38u, 0xFFFFu, 0x0078u, 0x00078B84u, 0x00000FE4u, 0u, 0u},  // slot 38: ROM 0x78B84, one-shot
    {39u, 0xFFFFu, 0x0000u, 0x0007DF96u, 0x00000414u, 0u, 0u},  // slot 39: ROM 0x7DF96, one-shot
    {40u, 0xFFFFu, 0x0040u, 0x000A3D40u, 0x0000057Cu, 0u, 0u},  // slot 40: ROM 0xA3D40, one-shot
    {41u, 0xFFFFu, 0x0043u, 0x0009B255u, 0x000009A2u, 0u, 0u},  // slot 41: ROM 0x9B255, one-shot
    {154u, 0xFFFFu, 0x78C4u, 0x00075ACFu, 0x00000012u, 0u, 1u},  // slot 154: ROM 0x75ACF, resident, one-shot
    // song 5, snapshot 201 Ruined World.spc, span 280
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x001Bu, 0x0054u, 0x00091B3Du, 0x00001E7Bu, 1u, 0u},  // slot 32: ROM 0x91B3D, loop 0x001B
    {33u, 0x037Bu, 0x0052u, 0x0008567Eu, 0x000003E7u, 1u, 0u},  // slot 33: ROM 0x8567E, loop 0x037B
    {34u, 0x0024u, 0x0000u, 0x000977ADu, 0x00002E32u, 1u, 0u},  // slot 34: ROM 0x977AD, loop 0x0024
    // song 6, snapshot 106 Guardia Millennial Fair.spc, span 3009
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x0264u, 0x00EEu, 0x000A16F8u, 0x00000ADDu, 1u, 0u},  // slot 32: ROM 0xA16F8, loop 0x0264
    {33u, 0x0477u, 0x7FA0u, 0x0008C64Au, 0x00000E6Au, 1u, 0u},  // slot 33: ROM 0x8C64A, loop 0x0477
    {34u, 0x13D4u, 0x74BBu, 0x0008B21Au, 0x0000142Eu, 1u, 0u},  // slot 34: ROM 0x8B21A, loop 0x13D4
    {35u, 0x0BACu, 0x00B6u, 0x00089698u, 0x00000C21u, 1u, 0u},  // slot 35: ROM 0x89698, loop 0x0BAC
    {36u, 0xFFFFu, 0x0020u, 0x000781B1u, 0x000007A1u, 0u, 0u},  // slot 36: ROM 0x781B1, one-shot
    {37u, 0xFFFFu, 0x00A0u, 0x00078954u, 0x0000022Eu, 0u, 0u},  // slot 37: ROM 0x78954, one-shot
    {38u, 0xFFFFu, 0x0078u, 0x00078B84u, 0x00000FE4u, 0u, 0u},  // slot 38: ROM 0x78B84, one-shot
    {39u, 0xFFFFu, 0x00C8u, 0x0008E1C3u, 0x00000AF8u, 0u, 0u},  // slot 39: ROM 0x8E1C3, one-shot
    {40u, 0xFFFFu, 0x0000u, 0x0007730Fu, 0x00000EA0u, 0u, 0u},  // slot 40: ROM 0x7730F, one-shot
    {41u, 0xFFFFu, 0x0000u, 0x0008A2BBu, 0x00000F5Du, 0u, 0u},  // slot 41: ROM 0x8A2BB, one-shot
    {237u, 0xFFFFu, 0x6B5Du, 0x00075ACFu, 0x00000012u, 0u, 1u},  // slot 237: ROM 0x75ACF, resident, one-shot
    // song 7, snapshot 309 Far Off Promise.spc, span 292
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x0F6Fu, 0xA4D7u, 0x0008FBB0u, 0x00001287u, 1u, 0u},  // slot 32: ROM 0x8FBB0, loop 0x0F6F
    {217u, 0xFFFFu, 0x03E2u, 0x0009CEB7u, 0x0000001Bu, 0u, 1u},  // slot 217: ROM 0x9CEB7, resident, one-shot
    // song 8, snapshot 111 Secret of the Forest.spc, span 1432
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x07BCu, 0x00FFu, 0x00087D66u, 0x00000BF4u, 1u, 0u},  // slot 32: ROM 0x87D66, loop 0x07BC
    {33u, 0x001Bu, 0xF0E9u, 0x0009BBF9u, 0x00001D25u, 1u, 0u},  // slot 33: ROM 0x9BBF9, loop 0x001B
    {34u, 0x0507u, 0x003Cu, 0x000A6124u, 0x00001B75u, 1u, 0u},  // slot 34: ROM 0xA6124, loop 0x0507
    {35u, 0x0642u, 0xFCADu, 0x00088F07u, 0x0000078Fu, 1u, 0u},  // slot 35: ROM 0x88F07, loop 0x0642
    {36u, 0x0573u, 0x9C52u, 0x0008895Cu, 0x000005A9u, 1u, 0u},  // slot 36: ROM 0x8895C, loop 0x0573
    {37u, 0x0F5Du, 0x9C52u, 0x0008467Du, 0x00000FFFu, 1u, 0u},  // slot 37: ROM 0x8467D, loop 0x0F5D
    {38u, 0xFFFFu, 0x0020u, 0x000781B1u, 0x000007A1u, 0u, 0u},  // slot 38: ROM 0x781B1, one-shot
    {39u, 0xFFFFu, 0x0000u, 0x0007F542u, 0x00000E8Eu, 0u, 0u},  // slot 39: ROM 0x7F542, one-shot
    {40u, 0xFFFFu, 0x0078u, 0x00078B84u, 0x00000FE4u, 0u, 0u},  // slot 40: ROM 0x78B84, one-shot
    {170u, 0xFFFFu, 0x40C6u, 0x00075ACFu, 0x00000012u, 0u, 1u},  // slot 170: ROM 0x75ACF, resident, one-shot
    // song 9, snapshot 305 Zeal Palace.spc, span 842
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x001Bu, 0xF0E9u, 0x0009BBF9u, 0x00001D25u, 1u, 0u},  // slot 32: ROM 0x9BBF9, loop 0x001B
    {33u, 0x0507u, 0x003Cu, 0x000A6124u, 0x00001B75u, 1u, 0u},  // slot 33: ROM 0xA6124, loop 0x0507
    {34u, 0x0F5Du, 0x9C52u, 0x0008467Du, 0x00000FFFu, 1u, 0u},  // slot 34: ROM 0x8467D, loop 0x0F5D
    {35u, 0xFFFFu, 0x0078u, 0x00078B84u, 0x00000FE4u, 0u, 0u},  // slot 35: ROM 0x78B84, one-shot
    {36u, 0xFFFFu, 0x0000u, 0x0007DF96u, 0x00000414u, 0u, 0u},  // slot 36: ROM 0x7DF96, one-shot
    {37u, 0xFFFFu, 0x0043u, 0x0007CBDBu, 0x000013B9u, 0u, 0u},  // slot 37: ROM 0x7CBDB, one-shot
    {38u, 0xFFFFu, 0x00C8u, 0x0008E1C3u, 0x00000AF8u, 0u, 0u},  // slot 38: ROM 0x8E1C3, one-shot
    {39u, 0x069Cu, 0x6CE1u, 0x000939BAu, 0x000006C0u, 1u, 0u},  // slot 39: ROM 0x939BA, loop 0x069C
    {40u, 0x037Bu, 0x0052u, 0x0008567Eu, 0x000003E7u, 1u, 0u},  // slot 40: ROM 0x8567E, loop 0x037B
    // song 10, snapshot 210 Remains of the Factory.spc, span 1029
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0xFFFFu, 0x0043u, 0x0009B255u, 0x000009A2u, 0u, 0u},  // slot 32: ROM 0x9B255, one-shot
    {33u, 0x0642u, 0xFCADu, 0x00088F07u, 0x0000078Fu, 1u, 0u},  // slot 33: ROM 0x88F07, loop 0x0642
    {34u, 0x001Bu, 0x0054u, 0x00091B3Du, 0x00001E7Bu, 1u, 0u},  // slot 34: ROM 0x91B3D, loop 0x001B
    {35u, 0xFFFFu, 0x00FEu, 0x00082E37u, 0x000009C6u, 0u, 0u},  // slot 35: ROM 0x82E37, one-shot
    {36u, 0xFFFFu, 0x0000u, 0x00079B6Au, 0x000007AAu, 0u, 0u},  // slot 36: ROM 0x79B6A, one-shot
    {37u, 0xFFFFu, 0x0000u, 0x0007A316u, 0x00001194u, 0u, 0u},  // slot 37: ROM 0x7A316, one-shot
    {38u, 0xFFFFu, 0x0020u, 0x000781B1u, 0x000007A1u, 0u, 0u},  // slot 38: ROM 0x781B1, one-shot
    {39u, 0xFFFFu, 0x00A0u, 0x00078954u, 0x0000022Eu, 0u, 0u},  // slot 39: ROM 0x78954, one-shot
    {40u, 0xFFFFu, 0x0000u, 0x0007B4ACu, 0x000009FCu, 0u, 0u},  // slot 40: ROM 0x7B4AC, one-shot
    {41u, 0x0A3Bu, 0x0000u, 0x0008ECBDu, 0x00000EF1u, 1u, 0u},  // slot 41: ROM 0x8ECBD, loop 0x0A3B
    // song 11, snapshot 219 Ayla's Theme.spc, span 705
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x001Bu, 0xF0E9u, 0x0009BBF9u, 0x00001D25u, 1u, 0u},  // slot 32: ROM 0x9BBF9, loop 0x001B
    {33u, 0x069Cu, 0x6CE1u, 0x000939BAu, 0x000006C0u, 1u, 0u},  // slot 33: ROM 0x939BA, loop 0x069C
    {34u, 0xFFFFu, 0x0043u, 0x0007CBDBu, 0x000013B9u, 0u, 0u},  // slot 34: ROM 0x7CBDB, one-shot
    {35u, 0xFFFFu, 0x007Cu, 0x0009407Cu, 0x00000E46u, 0u, 0u},  // slot 35: ROM 0x9407C, one-shot
    {36u, 0xFFFFu, 0x0000u, 0x0007E3ACu, 0x00001194u, 0u, 0u},  // slot 36: ROM 0x7E3AC, one-shot
    {37u, 0x084Cu, 0x00AFu, 0x0009595Bu, 0x000010AAu, 1u, 0u},  // slot 37: ROM 0x9595B, loop 0x084C
    {38u, 0x0A71u, 0x00E1u, 0x00094EC4u, 0x00000A95u, 1u, 0u},  // slot 38: ROM 0x94EC4, loop 0x0A71
    // song 12, snapshot 113 Courage and Pride.spc, span 1268
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x07BCu, 0x00FFu, 0x00087D66u, 0x00000BF4u, 1u, 0u},  // slot 32: ROM 0x87D66, loop 0x07BC
    {33u, 0x001Bu, 0xF0E9u, 0x0009BBF9u, 0x00001D25u, 1u, 0u},  // slot 33: ROM 0x9BBF9, loop 0x001B
    {34u, 0x069Cu, 0x6CE1u, 0x000939BAu, 0x000006C0u, 1u, 0u},  // slot 34: ROM 0x939BA, loop 0x069C
    {35u, 0xFFFFu, 0x0043u, 0x0007CBDBu, 0x000013B9u, 0u, 0u},  // slot 35: ROM 0x7CBDB, one-shot
    {36u, 0xFFFFu, 0x007Cu, 0x0009407Cu, 0x00000E46u, 0u, 0u},  // slot 36: ROM 0x9407C, one-shot
    {37u, 0x084Cu, 0x00AFu, 0x0009595Bu, 0x000010AAu, 1u, 0u},  // slot 37: ROM 0x9595B, loop 0x084C
    // song 13, snapshot 205 Lavos' Theme.spc, span 1286
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x001Bu, 0xF0E9u, 0x0009BBF9u, 0x00001D25u, 1u, 0u},  // slot 32: ROM 0x9BBF9, loop 0x001B
    {33u, 0x037Bu, 0x0052u, 0x0008567Eu, 0x000003E7u, 1u, 0u},  // slot 33: ROM 0x8567E, loop 0x037B
    {34u, 0x0573u, 0x9C52u, 0x0008895Cu, 0x000005A9u, 1u, 0u},  // slot 34: ROM 0x8895C, loop 0x0573
    {35u, 0x0507u, 0x003Cu, 0x000A6124u, 0x00001B75u, 1u, 0u},  // slot 35: ROM 0xA6124, loop 0x0507
    {36u, 0x084Cu, 0x00AFu, 0x0009595Bu, 0x000010AAu, 1u, 0u},  // slot 36: ROM 0x9595B, loop 0x084C
    {37u, 0xFFFFu, 0x0043u, 0x0007CBDBu, 0x000013B9u, 0u, 0u},  // slot 37: ROM 0x7CBDB, one-shot
    {38u, 0x0F6Fu, 0x27A9u, 0x00086DBFu, 0x00000FA5u, 1u, 0u},  // slot 38: ROM 0x86DBF, loop 0x0F6F
    // song 14, snapshot 103 Morning Sunlight.spc, span 544
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x001Bu, 0xF0E9u, 0x0009BBF9u, 0x00001D25u, 1u, 0u},  // slot 32: ROM 0x9BBF9, loop 0x001B
    {33u, 0x0573u, 0x9C52u, 0x0008895Cu, 0x000005A9u, 1u, 0u},  // slot 33: ROM 0x8895C, loop 0x0573
    {34u, 0x0A5Fu, 0xEC51u, 0x00090E39u, 0x00000D02u, 1u, 0u},  // slot 34: ROM 0x90E39, loop 0x0A5F
    {251u, 0xFFFFu, 0xA1E3u, 0x00075ACFu, 0x00000012u, 0u, 1u},  // slot 251: ROM 0x75ACF, resident, one-shot
    // song 15, snapshot 209 Robo's Theme.spc, span 2054
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x0DF5u, 0x00D3u, 0x000837FFu, 0x00000E7Cu, 1u, 0u},  // slot 32: ROM 0x837FF, loop 0x0DF5
    {33u, 0x0573u, 0xC851u, 0x000A42BEu, 0x000005A9u, 1u, 0u},  // slot 33: ROM 0xA42BE, loop 0x0573
    {34u, 0xFFFFu, 0x00FEu, 0x00082E37u, 0x000009C6u, 0u, 0u},  // slot 34: ROM 0x82E37, one-shot
    {35u, 0x0642u, 0xFCADu, 0x00088F07u, 0x0000078Fu, 1u, 0u},  // slot 35: ROM 0x88F07, loop 0x0642
    {36u, 0xFFFFu, 0x0000u, 0x0007A316u, 0x00001194u, 0u, 0u},  // slot 36: ROM 0x7A316, one-shot
    {37u, 0xFFFFu, 0x0000u, 0x0007B4ACu, 0x000009FCu, 0u, 0u},  // slot 37: ROM 0x7B4AC, one-shot
    {38u, 0xFFFFu, 0x0000u, 0x0007BEAAu, 0x00000D2Fu, 0u, 0u},  // slot 38: ROM 0x7BEAA, one-shot
    {39u, 0x001Bu, 0xF0E9u, 0x0009BBF9u, 0x00001D25u, 1u, 0u},  // slot 39: ROM 0x9BBF9, loop 0x001B
    // song 16, snapshot 115 Manoria Cathedral.spc, span 257
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x0507u, 0x003Cu, 0x000A6124u, 0x00001B75u, 1u, 0u},  // slot 32: ROM 0xA6124, loop 0x0507
    {33u, 0x0F5Du, 0x9C52u, 0x0008467Du, 0x00000FFFu, 1u, 0u},  // slot 33: ROM 0x8467D, loop 0x0F5D
    // song 17, snapshot 999 Quiet Beach.spc, span 284
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0xFFFFu, 0x0000u, 0x0009A5E1u, 0x00000C72u, 0u, 0u},  // slot 32: ROM 0x9A5E1, one-shot
    {33u, 0xFFFFu, 0x0000u, 0x0009E498u, 0x000008CAu, 0u, 0u},  // slot 33: ROM 0x9E498, one-shot
    // song 18, snapshot 999 Leene's Bell.spc, span 51
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x0678u, 0x00C9u, 0x00096A07u, 0x00000DA4u, 1u, 0u},  // slot 32: ROM 0x96A07, loop 0x0678
    // song 19, snapshot 310 Wings That Cross Time.spc, span 2477
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x0DF5u, 0x00D3u, 0x000837FFu, 0x00000E7Cu, 1u, 0u},  // slot 32: ROM 0x837FF, loop 0x0DF5
    {33u, 0x13D4u, 0x74BBu, 0x0008B21Au, 0x0000142Eu, 1u, 0u},  // slot 33: ROM 0x8B21A, loop 0x13D4
    {34u, 0xFFFFu, 0x00FEu, 0x00082E37u, 0x000009C6u, 0u, 0u},  // slot 34: ROM 0x82E37, one-shot
    {35u, 0x0747u, 0x00A9u, 0x000A21D7u, 0x0000081Fu, 1u, 0u},  // slot 35: ROM 0xA21D7, loop 0x0747
    {36u, 0xFFFFu, 0x0000u, 0x0007BEAAu, 0x00000D2Fu, 0u, 0u},  // slot 36: ROM 0x7BEAA, one-shot
    {37u, 0xFFFFu, 0x0000u, 0x0007B4ACu, 0x000009FCu, 0u, 0u},  // slot 37: ROM 0x7B4AC, one-shot
    {38u, 0xFFFFu, 0x0000u, 0x0007A316u, 0x00001194u, 0u, 0u},  // slot 38: ROM 0x7A316, one-shot
    {39u, 0xFFFFu, 0x0000u, 0x00079B6Au, 0x000007AAu, 0u, 0u},  // slot 39: ROM 0x79B6A, one-shot
    // song 20, snapshot 306 Schala's Theme.spc, span 845
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0xFFFFu, 0x0023u, 0x000A300Fu, 0x00000D2Fu, 0u, 0u},  // slot 32: ROM 0xA300F, one-shot
    {33u, 0x0A5Fu, 0xEC51u, 0x00090E39u, 0x00000D02u, 1u, 0u},  // slot 33: ROM 0x90E39, loop 0x0A5F
    {34u, 0x001Bu, 0xF0E9u, 0x0009BBF9u, 0x00001D25u, 1u, 0u},  // slot 34: ROM 0x9BBF9, loop 0x001B
    {35u, 0x0573u, 0x9C52u, 0x0008895Cu, 0x000005A9u, 1u, 0u},  // slot 35: ROM 0x8895C, loop 0x0573
    {36u, 0xFFFFu, 0x0000u, 0x0007F542u, 0x00000E8Eu, 0u, 0u},  // slot 36: ROM 0x7F542, one-shot
    {37u, 0xFFFFu, 0x0000u, 0x00081CE9u, 0x0000114Cu, 0u, 0u},  // slot 37: ROM 0x81CE9, one-shot
    {38u, 0xFFFFu, 0x00C1u, 0x000803D2u, 0x00000759u, 0u, 0u},  // slot 38: ROM 0x803D2, one-shot
    {39u, 0xFFFFu, 0x00C0u, 0x00080B2Du, 0x00000870u, 0u, 0u},  // slot 39: ROM 0x80B2D, one-shot
    {40u, 0xFFFFu, 0x0078u, 0x00078B84u, 0x00000FE4u, 0u, 0u},  // slot 40: ROM 0x78B84, one-shot
    // song 21, snapshot 214 Delightful Spekkio.spc, span 1475
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x0264u, 0x00EEu, 0x000A16F8u, 0x00000ADDu, 1u, 0u},  // slot 32: ROM 0xA16F8, loop 0x0264
    {33u, 0x0BACu, 0x00B6u, 0x00089698u, 0x00000C21u, 1u, 0u},  // slot 33: ROM 0x89698, loop 0x0BAC
    {34u, 0x13D4u, 0x74BBu, 0x0008B21Au, 0x0000142Eu, 1u, 0u},  // slot 34: ROM 0x8B21A, loop 0x13D4
    {35u, 0xFFFFu, 0x0043u, 0x0009B255u, 0x000009A2u, 0u, 0u},  // slot 35: ROM 0x9B255, one-shot
    {36u, 0xFFFFu, 0x0000u, 0x0007F542u, 0x00000E8Eu, 0u, 0u},  // slot 36: ROM 0x7F542, one-shot
    {37u, 0xFFFFu, 0x0020u, 0x000781B1u, 0x000007A1u, 0u, 0u},  // slot 37: ROM 0x781B1, one-shot
    {38u, 0xFFFFu, 0x00A0u, 0x00078954u, 0x0000022Eu, 0u, 0u},  // slot 38: ROM 0x78954, one-shot
    {39u, 0xFFFFu, 0x00C8u, 0x0008E1C3u, 0x00000AF8u, 0u, 0u},  // slot 39: ROM 0x8E1C3, one-shot
    {40u, 0xFFFFu, 0x0078u, 0x00078B84u, 0x00000FE4u, 0u, 0u},  // slot 40: ROM 0x78B84, one-shot
    {41u, 0xFFFFu, 0x0000u, 0x0007DF96u, 0x00000414u, 0u, 0u},  // slot 41: ROM 0x7DF96, one-shot
    // song 22, snapshot 123 A Shot of Crisis.spc, span 1617
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x001Bu, 0xF0E9u, 0x0009BBF9u, 0x00001D25u, 1u, 0u},  // slot 32: ROM 0x9BBF9, loop 0x001B
    {33u, 0x0747u, 0x00A9u, 0x000A21D7u, 0x0000081Fu, 1u, 0u},  // slot 33: ROM 0xA21D7, loop 0x0747
    {34u, 0x05FAu, 0x00A9u, 0x000A29F8u, 0x00000615u, 1u, 0u},  // slot 34: ROM 0xA29F8, loop 0x05FA
    {35u, 0xFFFFu, 0x0000u, 0x00079B6Au, 0x000007AAu, 0u, 0u},  // slot 35: ROM 0x79B6A, one-shot
    {36u, 0xFFFFu, 0x0000u, 0x0007A316u, 0x00001194u, 0u, 0u},  // slot 36: ROM 0x7A316, one-shot
    {37u, 0xFFFFu, 0x0000u, 0x0007BEAAu, 0x00000D2Fu, 0u, 0u},  // slot 37: ROM 0x7BEAA, one-shot
    {38u, 0xFFFFu, 0x0000u, 0x0007B4ACu, 0x000009FCu, 0u, 0u},  // slot 38: ROM 0x7B4AC, one-shot
    {39u, 0x084Cu, 0x00AFu, 0x0009595Bu, 0x000010AAu, 1u, 0u},  // slot 39: ROM 0x9595B, loop 0x084C
    {40u, 0xFFFFu, 0x0020u, 0x000781B1u, 0x000007A1u, 0u, 0u},  // slot 40: ROM 0x781B1, one-shot
    {41u, 0xFFFFu, 0x00A0u, 0x00078954u, 0x0000022Eu, 0u, 0u},  // slot 41: ROM 0x78954, one-shot
    // song 23, snapshot 121 Kingdom Trial.spc, span 2179
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x07BCu, 0x00FFu, 0x00087D66u, 0x00000BF4u, 1u, 0u},  // slot 32: ROM 0x87D66, loop 0x07BC
    {33u, 0x13D4u, 0x74BBu, 0x0008B21Au, 0x0000142Eu, 1u, 0u},  // slot 33: ROM 0x8B21A, loop 0x13D4
    {34u, 0x001Bu, 0xF0E9u, 0x0009BBF9u, 0x00001D25u, 1u, 0u},  // slot 34: ROM 0x9BBF9, loop 0x001B
    {35u, 0x037Bu, 0x0052u, 0x0008567Eu, 0x000003E7u, 1u, 0u},  // slot 35: ROM 0x8567E, loop 0x037B
    {36u, 0xFFFFu, 0x0000u, 0x00085A67u, 0x00001356u, 0u, 0u},  // slot 36: ROM 0x85A67, one-shot
    {37u, 0xFFFFu, 0x0078u, 0x00078B84u, 0x00000FE4u, 0u, 0u},  // slot 37: ROM 0x78B84, one-shot
    {38u, 0xFFFFu, 0x0000u, 0x000A7C9Bu, 0x0000033Cu, 0u, 0u},  // slot 38: ROM 0xA7C9B, one-shot
    // song 24, snapshot 102 Chrono Trigger.spc, span 2793
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x0DF5u, 0x00D3u, 0x000837FFu, 0x00000E7Cu, 1u, 0u},  // slot 32: ROM 0x837FF, loop 0x0DF5
    {33u, 0x001Bu, 0xF0E9u, 0x0009BBF9u, 0x00001D25u, 1u, 0u},  // slot 33: ROM 0x9BBF9, loop 0x001B
    {34u, 0x0642u, 0xFCADu, 0x00088F07u, 0x0000078Fu, 1u, 0u},  // slot 34: ROM 0x88F07, loop 0x0642
    {35u, 0x0573u, 0x9C52u, 0x0008895Cu, 0x000005A9u, 1u, 0u},  // slot 35: ROM 0x8895C, loop 0x0573
    {36u, 0xFFFFu, 0x0043u, 0x0007CBDBu, 0x000013B9u, 0u, 0u},  // slot 36: ROM 0x7CBDB, one-shot
    {37u, 0xFFFFu, 0x007Cu, 0x0009407Cu, 0x00000E46u, 0u, 0u},  // slot 37: ROM 0x9407C, one-shot
    {38u, 0x084Cu, 0x00AFu, 0x0009595Bu, 0x000010AAu, 1u, 0u},  // slot 38: ROM 0x9595B, loop 0x084C
    {39u, 0xFFFFu, 0x00C8u, 0x0008E1C3u, 0x00000AF8u, 0u, 0u},  // slot 39: ROM 0x8E1C3, one-shot
    // song 25, snapshot 999 Blackbird (Inside).spc, span 98
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0xFFFFu, 0x0078u, 0x00078B84u, 0x00000FE4u, 0u, 0u},  // slot 32: ROM 0x78B84, one-shot
    // song 26, snapshot 999 Blackbird (Outside).spc, span 103
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0xFFFFu, 0x0502u, 0x00079B6Au, 0x000007AAu, 0u, 0u},  // slot 32: ROM 0x79B6A, one-shot
    {33u, 0xFFFFu, 0x0502u, 0x0007A316u, 0x00001194u, 0u, 0u},  // slot 33: ROM 0x7A316, one-shot
    {34u, 0xFFFFu, 0x0502u, 0x0007B4ACu, 0x000009FCu, 0u, 0u},  // slot 34: ROM 0x7B4AC, one-shot
    {35u, 0xFFFFu, 0x0502u, 0x0007BEAAu, 0x00000D2Fu, 0u, 0u},  // slot 35: ROM 0x7BEAA, one-shot
    {36u, 0x084Cu, 0x0502u, 0x0009595Bu, 0x000010AAu, 1u, 0u},  // slot 36: ROM 0x9595B, loop 0x084C
    {37u, 0xFFFFu, 0x0502u, 0x0007E3ACu, 0x00001194u, 0u, 0u},  // slot 37: ROM 0x7E3AC, one-shot
    {38u, 0x0642u, 0x0502u, 0x00088F07u, 0x0000078Fu, 1u, 0u},  // slot 38: ROM 0x88F07, loop 0x0642
    {39u, 0x0507u, 0x0502u, 0x000A6124u, 0x00001B75u, 1u, 0u},  // slot 39: ROM 0xA6124, loop 0x0507
    {40u, 0xFFFFu, 0x0502u, 0x0009B255u, 0x000009A2u, 0u, 0u},  // slot 40: ROM 0x9B255, one-shot
    // song 27, snapshot 120 Fanfare 1.spc, span 924
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x069Cu, 0x6CE1u, 0x000939BAu, 0x000006C0u, 1u, 0u},  // slot 32: ROM 0x939BA, loop 0x069C
    {33u, 0x001Bu, 0xF0E9u, 0x0009BBF9u, 0x00001D25u, 1u, 0u},  // slot 33: ROM 0x9BBF9, loop 0x001B
    {34u, 0x0642u, 0xFCADu, 0x00088F07u, 0x0000078Fu, 1u, 0u},  // slot 34: ROM 0x88F07, loop 0x0642
    {35u, 0x05FAu, 0x00A9u, 0x000A29F8u, 0x00000615u, 1u, 0u},  // slot 35: ROM 0xA29F8, loop 0x05FA
    {36u, 0xFFFFu, 0x0000u, 0x00079B6Au, 0x000007AAu, 0u, 0u},  // slot 36: ROM 0x79B6A, one-shot
    {37u, 0xFFFFu, 0x007Cu, 0x0009407Cu, 0x00000E46u, 0u, 0u},  // slot 37: ROM 0x9407C, one-shot
    {38u, 0xFFFFu, 0x0000u, 0x0007B4ACu, 0x000009FCu, 0u, 0u},  // slot 38: ROM 0x7B4AC, one-shot
    {39u, 0xFFFFu, 0x0000u, 0x0007BEAAu, 0x00000D2Fu, 0u, 0u},  // slot 39: ROM 0x7BEAA, one-shot
    // song 28, snapshot 212 Fanfare 2.spc, span 383
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x069Cu, 0x6CE1u, 0x000939BAu, 0x000006C0u, 1u, 0u},  // slot 32: ROM 0x939BA, loop 0x069C
    {33u, 0x001Bu, 0xF0E9u, 0x0009BBF9u, 0x00001D25u, 1u, 0u},  // slot 33: ROM 0x9BBF9, loop 0x001B
    {34u, 0x0642u, 0xFCADu, 0x00088F07u, 0x0000078Fu, 1u, 0u},  // slot 34: ROM 0x88F07, loop 0x0642
    {35u, 0xFFFFu, 0x007Cu, 0x0009407Cu, 0x00000E46u, 0u, 0u},  // slot 35: ROM 0x9407C, one-shot
    {36u, 0x084Cu, 0x00AFu, 0x0009595Bu, 0x000010AAu, 1u, 0u},  // slot 36: ROM 0x9595B, loop 0x084C
    // song 29, snapshot 303 At the Bottom of Night.spc, span 900
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x0573u, 0xC851u, 0x000A42BEu, 0x000005A9u, 1u, 0u},  // slot 32: ROM 0xA42BE, loop 0x0573
    {33u, 0x001Bu, 0xF0E9u, 0x0009BBF9u, 0x00001D25u, 1u, 0u},  // slot 33: ROM 0x9BBF9, loop 0x001B
    {34u, 0x0642u, 0xFCADu, 0x00088F07u, 0x0000078Fu, 1u, 0u},  // slot 34: ROM 0x88F07, loop 0x0642
    {35u, 0x0573u, 0x9C52u, 0x0008895Cu, 0x000005A9u, 1u, 0u},  // slot 35: ROM 0x8895C, loop 0x0573
    {36u, 0x07BCu, 0x00FFu, 0x00087D66u, 0x00000BF4u, 1u, 0u},  // slot 36: ROM 0x87D66, loop 0x07BC
    // song 30, snapshot 104 Peaceful Days.spc, span 1436
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x001Bu, 0xF0E9u, 0x0009BBF9u, 0x00001D25u, 1u, 0u},  // slot 32: ROM 0x9BBF9, loop 0x001B
    {33u, 0x0573u, 0x9C52u, 0x0008895Cu, 0x000005A9u, 1u, 0u},  // slot 33: ROM 0x8895C, loop 0x0573
    {34u, 0x07BCu, 0x00FFu, 0x00087D66u, 0x00000BF4u, 1u, 0u},  // slot 34: ROM 0x87D66, loop 0x07BC
    {35u, 0x0A0Eu, 0x00E1u, 0x000A4869u, 0x00000A56u, 1u, 0u},  // slot 35: ROM 0xA4869, loop 0x0A0E
    // song 31, snapshot 108 A Strange Happening.spc, span 728
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x001Bu, 0xF0E9u, 0x0009BBF9u, 0x00001D25u, 1u, 0u},  // slot 32: ROM 0x9BBF9, loop 0x001B
    {33u, 0xFFFFu, 0x0000u, 0x00085A67u, 0x00001356u, 0u, 0u},  // slot 33: ROM 0x85A67, one-shot
    {34u, 0x0F5Du, 0x9C52u, 0x0008467Du, 0x00000FFFu, 1u, 0u},  // slot 34: ROM 0x8467D, loop 0x0F5D
    {35u, 0x037Bu, 0x0052u, 0x0008567Eu, 0x000003E7u, 1u, 0u},  // slot 35: ROM 0x8567E, loop 0x037B
    {36u, 0xFFFFu, 0x0043u, 0x0009B255u, 0x000009A2u, 0u, 0u},  // slot 36: ROM 0x9B255, one-shot
    {37u, 0xFFFFu, 0x0000u, 0x000A0799u, 0x00000F5Du, 0u, 0u},  // slot 37: ROM 0xA0799, one-shot
    {38u, 0xFFFFu, 0x00C8u, 0x0008E1C3u, 0x00000AF8u, 0u, 0u},  // slot 38: ROM 0x8E1C3, one-shot
    {39u, 0xFFFFu, 0x0078u, 0x00078B84u, 0x00000FE4u, 0u, 0u},  // slot 39: ROM 0x78B84, one-shot
    {40u, 0x0BACu, 0x00B6u, 0x00089698u, 0x00000C21u, 1u, 0u},  // slot 40: ROM 0x89698, loop 0x0BAC
    {237u, 0xFFFFu, 0xD779u, 0x00075ACFu, 0x00000012u, 0u, 1u},  // slot 237: ROM 0x75ACF, resident, one-shot
    // song 32, snapshot 999 Prison Tower.spc, span 62
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0xFFFFu, 0x0000u, 0x0009E498u, 0x000008CAu, 0u, 0u},  // slot 32: ROM 0x9E498, one-shot
    {33u, 0xFFFFu, 0x0000u, 0x0007BEAAu, 0x00000D2Fu, 0u, 0u},  // slot 33: ROM 0x7BEAA, one-shot
    {34u, 0xFFFFu, 0x0000u, 0x000A7C9Bu, 0x0000033Cu, 0u, 0u},  // slot 34: ROM 0xA7C9B, one-shot
    {237u, 0xFFFFu, 0x6B5Du, 0x00075ACFu, 0x00000012u, 0u, 1u},  // slot 237: ROM 0x75ACF, resident, one-shot
    // song 33, snapshot 999 Truce Canyon.spc, span 90
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0xFFFFu, 0x0000u, 0x0009E498u, 0x000008CAu, 0u, 0u},  // slot 32: ROM 0x9E498, one-shot
    {33u, 0x001Bu, 0x00E1u, 0x000A52C1u, 0x00000E61u, 1u, 0u},  // slot 33: ROM 0xA52C1, loop 0x001B
    // song 34, snapshot 999 Strong Wind.spc, span 112
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x069Cu, 0x0502u, 0x000939BAu, 0x000006C0u, 1u, 0u},  // slot 32: ROM 0x939BA, loop 0x069C
    {33u, 0x05FAu, 0x0502u, 0x000A29F8u, 0x00000615u, 1u, 0u},  // slot 33: ROM 0xA29F8, loop 0x05FA
    {34u, 0x0546u, 0x0502u, 0x0008D4B6u, 0x00000D0Bu, 1u, 0u},  // slot 34: ROM 0x8D4B6, loop 0x0546
    {35u, 0x0747u, 0x0502u, 0x000A21D7u, 0x0000081Fu, 1u, 0u},  // slot 35: ROM 0xA21D7, loop 0x0747
    {36u, 0xFFFFu, 0x0502u, 0x0007B4ACu, 0x000009FCu, 0u, 0u},  // slot 36: ROM 0x7B4AC, one-shot
    {37u, 0xFFFFu, 0x0502u, 0x0007BEAAu, 0x00000D2Fu, 0u, 0u},  // slot 37: ROM 0x7BEAA, one-shot
    {38u, 0x084Cu, 0x0502u, 0x0009595Bu, 0x000010AAu, 1u, 0u},  // slot 38: ROM 0x9595B, loop 0x084C
    {39u, 0xFFFFu, 0x0502u, 0x00079B6Au, 0x000007AAu, 0u, 0u},  // slot 39: ROM 0x79B6A, one-shot
    {40u, 0xFFFFu, 0x0502u, 0x0007A316u, 0x00001194u, 0u, 0u},  // slot 40: ROM 0x7A316, one-shot
    {41u, 0xFFFFu, 0x0502u, 0x0007E3ACu, 0x00001194u, 0u, 0u},  // slot 41: ROM 0x7E3AC, one-shot
    // song 35, snapshot 122 The Hidden Truth.spc, span 1183
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x001Bu, 0xF0E9u, 0x0009BBF9u, 0x00001D25u, 1u, 0u},  // slot 32: ROM 0x9BBF9, loop 0x001B
    {33u, 0x0F5Du, 0x9C52u, 0x0008467Du, 0x00000FFFu, 1u, 0u},  // slot 33: ROM 0x8467D, loop 0x0F5D
    {34u, 0x037Bu, 0x0052u, 0x0008567Eu, 0x000003E7u, 1u, 0u},  // slot 34: ROM 0x8567E, loop 0x037B
    {35u, 0x07BCu, 0x00FFu, 0x00087D66u, 0x00000BF4u, 1u, 0u},  // slot 35: ROM 0x87D66, loop 0x07BC
    {36u, 0xFFFFu, 0x0043u, 0x0007CBDBu, 0x000013B9u, 0u, 0u},  // slot 36: ROM 0x7CBDB, one-shot
    {37u, 0x084Cu, 0x00AFu, 0x0009595Bu, 0x000010AAu, 1u, 0u},  // slot 37: ROM 0x9595B, loop 0x084C
    // song 36, snapshot 116 A Prayer to the Road that Leads.spc, span 155
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x0F6Fu, 0x27A9u, 0x00086DBFu, 0x00000FA5u, 1u, 0u},  // slot 32: ROM 0x86DBF, loop 0x0F6F
    // song 37, snapshot 114 Huh_!.spc, span 254
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x05FAu, 0x00A9u, 0x000A29F8u, 0x00000615u, 1u, 0u},  // slot 32: ROM 0xA29F8, loop 0x05FA
    {33u, 0x07BCu, 0x00FFu, 0x00087D66u, 0x00000BF4u, 1u, 0u},  // slot 33: ROM 0x87D66, loop 0x07BC
    {34u, 0x001Bu, 0xF0E9u, 0x0009BBF9u, 0x00001D25u, 1u, 0u},  // slot 34: ROM 0x9BBF9, loop 0x001B
    // song 38, snapshot 206 The Day the World Revived.spc, span 285
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x0573u, 0xC851u, 0x000A42BEu, 0x000005A9u, 1u, 0u},  // slot 32: ROM 0xA42BE, loop 0x0573
    // song 39, snapshot 207 Robo Gang Johnny.spc, span 1378
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x069Cu, 0x6CE1u, 0x000939BAu, 0x000006C0u, 1u, 0u},  // slot 32: ROM 0x939BA, loop 0x069C
    {33u, 0x13D4u, 0x74BBu, 0x0008B21Au, 0x0000142Eu, 1u, 0u},  // slot 33: ROM 0x8B21A, loop 0x13D4
    {34u, 0x05FAu, 0x00A9u, 0x000A29F8u, 0x00000615u, 1u, 0u},  // slot 34: ROM 0xA29F8, loop 0x05FA
    {35u, 0x0BACu, 0x00B6u, 0x00089698u, 0x00000C21u, 1u, 0u},  // slot 35: ROM 0x89698, loop 0x0BAC
    {36u, 0xFFFFu, 0x0000u, 0x00079B6Au, 0x000007AAu, 0u, 0u},  // slot 36: ROM 0x79B6A, one-shot
    {37u, 0xFFFFu, 0x007Cu, 0x0009407Cu, 0x00000E46u, 0u, 0u},  // slot 37: ROM 0x9407C, one-shot
    {38u, 0xFFFFu, 0x0040u, 0x000A3D40u, 0x0000057Cu, 0u, 0u},  // slot 38: ROM 0xA3D40, one-shot
    {39u, 0xFFFFu, 0x0000u, 0x0007E3ACu, 0x00001194u, 0u, 0u},  // slot 39: ROM 0x7E3AC, one-shot
    {40u, 0xFFFFu, 0x0000u, 0x0007B4ACu, 0x000009FCu, 0u, 0u},  // slot 40: ROM 0x7B4AC, one-shot
    {41u, 0xFFFFu, 0x0000u, 0x0007BEAAu, 0x00000D2Fu, 0u, 0u},  // slot 41: ROM 0x7BEAA, one-shot
    {42u, 0xFFFFu, 0x0000u, 0x0007730Fu, 0x00000EA0u, 0u, 0u},  // slot 42: ROM 0x7730F, one-shot
    // song 40, snapshot 224 Battle with Magus.spc, span 2303
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x001Bu, 0xF0E9u, 0x0009BBF9u, 0x00001D25u, 1u, 0u},  // slot 32: ROM 0x9BBF9, loop 0x001B
    {33u, 0x0264u, 0x00EEu, 0x000A16F8u, 0x00000ADDu, 1u, 0u},  // slot 33: ROM 0xA16F8, loop 0x0264
    {34u, 0x069Cu, 0x6CE1u, 0x000939BAu, 0x000006C0u, 1u, 0u},  // slot 34: ROM 0x939BA, loop 0x069C
    {35u, 0x0A71u, 0x00E1u, 0x00094EC4u, 0x00000A95u, 1u, 0u},  // slot 35: ROM 0x94EC4, loop 0x0A71
    {36u, 0x0642u, 0xFCADu, 0x00088F07u, 0x0000078Fu, 1u, 0u},  // slot 36: ROM 0x88F07, loop 0x0642
    {37u, 0xFFFFu, 0x0043u, 0x0007CBDBu, 0x000013B9u, 0u, 0u},  // slot 37: ROM 0x7CBDB, one-shot
    {38u, 0x084Cu, 0x00AFu, 0x0009595Bu, 0x000010AAu, 1u, 0u},  // slot 38: ROM 0x9595B, loop 0x084C
    {39u, 0xFFFFu, 0x0078u, 0x00078B84u, 0x00000FE4u, 0u, 0u},  // slot 39: ROM 0x78B84, one-shot
    {40u, 0xFFFFu, 0x0000u, 0x0009F83Au, 0x00000F5Du, 0u, 0u},  // slot 40: ROM 0x9F83A, one-shot
    // song 41, snapshot 118 Boss Battle 1.spc, span 2019
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x069Cu, 0x6CE1u, 0x000939BAu, 0x000006C0u, 1u, 0u},  // slot 32: ROM 0x939BA, loop 0x069C
    {33u, 0x05FAu, 0x00A9u, 0x000A29F8u, 0x00000615u, 1u, 0u},  // slot 33: ROM 0xA29F8, loop 0x05FA
    {34u, 0x0546u, 0xCC9Fu, 0x0008D4B6u, 0x00000D0Bu, 1u, 0u},  // slot 34: ROM 0x8D4B6, loop 0x0546
    {35u, 0x0747u, 0x00A9u, 0x000A21D7u, 0x0000081Fu, 1u, 0u},  // slot 35: ROM 0xA21D7, loop 0x0747
    {36u, 0xFFFFu, 0x0000u, 0x0007B4ACu, 0x000009FCu, 0u, 0u},  // slot 36: ROM 0x7B4AC, one-shot
    {37u, 0xFFFFu, 0x0000u, 0x0007BEAAu, 0x00000D2Fu, 0u, 0u},  // slot 37: ROM 0x7BEAA, one-shot
    {38u, 0x084Cu, 0x00AFu, 0x0009595Bu, 0x000010AAu, 1u, 0u},  // slot 38: ROM 0x9595B, loop 0x084C
    {39u, 0xFFFFu, 0x0000u, 0x00079B6Au, 0x000007AAu, 0u, 0u},  // slot 39: ROM 0x79B6A, one-shot
    {40u, 0xFFFFu, 0x0000u, 0x0007A316u, 0x00001194u, 0u, 0u},  // slot 40: ROM 0x7A316, one-shot
    {41u, 0xFFFFu, 0x0000u, 0x0007E3ACu, 0x00001194u, 0u, 0u},  // slot 41: ROM 0x7E3AC, one-shot
    // song 42, snapshot 119 Frog's Theme.spc, span 1539
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x069Cu, 0x6CE1u, 0x000939BAu, 0x000006C0u, 1u, 0u},  // slot 32: ROM 0x939BA, loop 0x069C
    {33u, 0x001Bu, 0xF0E9u, 0x0009BBF9u, 0x00001D25u, 1u, 0u},  // slot 33: ROM 0x9BBF9, loop 0x001B
    {34u, 0x07BCu, 0x00FFu, 0x00087D66u, 0x00000BF4u, 1u, 0u},  // slot 34: ROM 0x87D66, loop 0x07BC
    {35u, 0xFFFFu, 0x0043u, 0x0007CBDBu, 0x000013B9u, 0u, 0u},  // slot 35: ROM 0x7CBDB, one-shot
    {36u, 0xFFFFu, 0x007Cu, 0x0009407Cu, 0x00000E46u, 0u, 0u},  // slot 36: ROM 0x9407C, one-shot
    {37u, 0x084Cu, 0x00AFu, 0x0009595Bu, 0x000010AAu, 1u, 0u},  // slot 37: ROM 0x9595B, loop 0x084C
    // song 43, snapshot 110 Goodnight.spc, span 173
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x0573u, 0xC851u, 0x000A42BEu, 0x000005A9u, 1u, 0u},  // slot 32: ROM 0xA42BE, loop 0x0573
    {155u, 0xFFFFu, 0xD640u, 0x00075ACFu, 0x00000012u, 0u, 1u},  // slot 155: ROM 0x75ACF, resident, one-shot
    // song 44, snapshot 208 Bike Chase.spc, span 757
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x0747u, 0x00A9u, 0x000A21D7u, 0x0000081Fu, 1u, 0u},  // slot 32: ROM 0xA21D7, loop 0x0747
    {33u, 0x0546u, 0xCC9Fu, 0x0008D4B6u, 0x00000D0Bu, 1u, 0u},  // slot 33: ROM 0x8D4B6, loop 0x0546
    {34u, 0x05FAu, 0x00A9u, 0x000A29F8u, 0x00000615u, 1u, 0u},  // slot 34: ROM 0xA29F8, loop 0x05FA
    {35u, 0xFFFFu, 0x0000u, 0x00079B6Au, 0x000007AAu, 0u, 0u},  // slot 35: ROM 0x79B6A, one-shot
    {36u, 0xFFFFu, 0x0000u, 0x0007A316u, 0x00001194u, 0u, 0u},  // slot 36: ROM 0x7A316, one-shot
    {37u, 0xFFFFu, 0x0000u, 0x0007B4ACu, 0x000009FCu, 0u, 0u},  // slot 37: ROM 0x7B4AC, one-shot
    {38u, 0xFFFFu, 0x0000u, 0x0007BEAAu, 0x00000D2Fu, 0u, 0u},  // slot 38: ROM 0x7BEAA, one-shot
    {39u, 0x084Cu, 0x00AFu, 0x0009595Bu, 0x000010AAu, 1u, 0u},  // slot 39: ROM 0x9595B, loop 0x084C
    // song 45, snapshot 204 People Without Hope.spc, span 1065
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x0573u, 0xC851u, 0x000A42BEu, 0x000005A9u, 1u, 0u},  // slot 32: ROM 0xA42BE, loop 0x0573
    {33u, 0x0BACu, 0x00B6u, 0x00089698u, 0x00000C21u, 1u, 0u},  // slot 33: ROM 0x89698, loop 0x0BAC
    {34u, 0x0DF5u, 0x00D3u, 0x000837FFu, 0x00000E7Cu, 1u, 0u},  // slot 34: ROM 0x837FF, loop 0x0DF5
    {35u, 0x0507u, 0x003Cu, 0x000A6124u, 0x00001B75u, 1u, 0u},  // slot 35: ROM 0xA6124, loop 0x0507
    {36u, 0x0A3Bu, 0x0000u, 0x0008ECBDu, 0x00000EF1u, 1u, 0u},  // slot 36: ROM 0x8ECBD, loop 0x0A3B
    {37u, 0x0A83u, 0x00FEu, 0x0009ED64u, 0x00000AD4u, 1u, 0u},  // slot 37: ROM 0x9ED64, loop 0x0A83
    // song 46, snapshot 202 Mystery of the Past.spc, span 115
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x0573u, 0x9C52u, 0x0008895Cu, 0x000005A9u, 1u, 0u},  // slot 32: ROM 0x8895C, loop 0x0573
    {33u, 0x0F5Du, 0x9C52u, 0x0008467Du, 0x00000FFFu, 1u, 0u},  // slot 33: ROM 0x8467D, loop 0x0F5D
    {34u, 0x001Bu, 0xF0E9u, 0x0009BBF9u, 0x00001D25u, 1u, 0u},  // slot 34: ROM 0x9BBF9, loop 0x001B
    {35u, 0xFFFFu, 0x0000u, 0x00085A67u, 0x00001356u, 0u, 0u},  // slot 35: ROM 0x85A67, one-shot
    {36u, 0x07BCu, 0x00FFu, 0x00087D66u, 0x00000BF4u, 1u, 0u},  // slot 36: ROM 0x87D66, loop 0x07BC
    {37u, 0x0507u, 0x003Cu, 0x000A6124u, 0x00001B75u, 1u, 0u},  // slot 37: ROM 0xA6124, loop 0x0507
    // song 47, snapshot 216 Underground Sewer.spc, span 1122
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x001Bu, 0x00E1u, 0x000A52C1u, 0x00000E61u, 1u, 0u},  // slot 32: ROM 0xA52C1, loop 0x001B
    {33u, 0x13D4u, 0x74BBu, 0x0008B21Au, 0x0000142Eu, 1u, 0u},  // slot 33: ROM 0x8B21A, loop 0x13D4
    {34u, 0xFFFFu, 0x0000u, 0x00085A67u, 0x00001356u, 0u, 0u},  // slot 34: ROM 0x85A67, one-shot
    {35u, 0x001Bu, 0xF0E9u, 0x0009BBF9u, 0x00001D25u, 1u, 0u},  // slot 35: ROM 0x9BBF9, loop 0x001B
    {36u, 0x0264u, 0x00EEu, 0x000A16F8u, 0x00000ADDu, 1u, 0u},  // slot 36: ROM 0xA16F8, loop 0x0264
    {37u, 0x0A5Fu, 0xEC51u, 0x00090E39u, 0x00000D02u, 1u, 0u},  // slot 37: ROM 0x90E39, loop 0x0A5F
    // song 48, snapshot 101 Presentiment.spc, span 615
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x001Bu, 0xF0E9u, 0x0009BBF9u, 0x00001D25u, 1u, 0u},  // slot 32: ROM 0x9BBF9, loop 0x001B
    {33u, 0x0F5Du, 0x9C52u, 0x0008467Du, 0x00000FFFu, 1u, 0u},  // slot 33: ROM 0x8467D, loop 0x0F5D
    {34u, 0x0507u, 0x003Cu, 0x000A6124u, 0x00001B75u, 1u, 0u},  // slot 34: ROM 0xA6124, loop 0x0507
    {35u, 0xFFFFu, 0x0043u, 0x0007CBDBu, 0x000013B9u, 0u, 0u},  // slot 35: ROM 0x7CBDB, one-shot
    {36u, 0x084Cu, 0x00AFu, 0x0009595Bu, 0x000010AAu, 1u, 0u},  // slot 36: ROM 0x9595B, loop 0x084C
    {37u, 0xFFFFu, 0x0000u, 0x000A7C9Bu, 0x0000033Cu, 0u, 0u},  // slot 37: ROM 0xA7C9B, one-shot
    // song 49, snapshot 308 Undersea Palace.spc, span 1221
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x001Bu, 0xF0E9u, 0x0009BBF9u, 0x00001D25u, 1u, 0u},  // slot 32: ROM 0x9BBF9, loop 0x001B
    {33u, 0x0A0Eu, 0x00E1u, 0x000A4869u, 0x00000A56u, 1u, 0u},  // slot 33: ROM 0xA4869, loop 0x0A0E
    {34u, 0x069Cu, 0x6CE1u, 0x000939BAu, 0x000006C0u, 1u, 0u},  // slot 34: ROM 0x939BA, loop 0x069C
    {35u, 0x0A71u, 0x00E1u, 0x00094EC4u, 0x00000A95u, 1u, 0u},  // slot 35: ROM 0x94EC4, loop 0x0A71
    {36u, 0x037Bu, 0x0052u, 0x0008567Eu, 0x000003E7u, 1u, 0u},  // slot 36: ROM 0x8567E, loop 0x037B
    {37u, 0xFFFFu, 0x0043u, 0x0007CBDBu, 0x000013B9u, 0u, 0u},  // slot 37: ROM 0x7CBDB, one-shot
    {38u, 0xFFFFu, 0x00C8u, 0x0008E1C3u, 0x00000AF8u, 0u, 0u},  // slot 38: ROM 0x8E1C3, one-shot
    {39u, 0xFFFFu, 0x0078u, 0x00078B84u, 0x00000FE4u, 0u, 0u},  // slot 39: ROM 0x78B84, one-shot
    {40u, 0x084Cu, 0x00AFu, 0x0009595Bu, 0x000010AAu, 1u, 0u},  // slot 40: ROM 0x9595B, loop 0x084C
    // song 50, snapshot 314 Last Battle.spc, span 2870
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x0507u, 0x003Cu, 0x000A6124u, 0x00001B75u, 1u, 0u},  // slot 32: ROM 0xA6124, loop 0x0507
    {33u, 0x05FAu, 0x00A9u, 0x000A29F8u, 0x00000615u, 1u, 0u},  // slot 33: ROM 0xA29F8, loop 0x05FA
    {34u, 0x0546u, 0xCC9Fu, 0x0008D4B6u, 0x00000D0Bu, 1u, 0u},  // slot 34: ROM 0x8D4B6, loop 0x0546
    {35u, 0xFFFFu, 0x0000u, 0x00079B6Au, 0x000007AAu, 0u, 0u},  // slot 35: ROM 0x79B6A, one-shot
    {36u, 0xFFFFu, 0x0000u, 0x0007A316u, 0x00001194u, 0u, 0u},  // slot 36: ROM 0x7A316, one-shot
    {37u, 0xFFFFu, 0x0000u, 0x0007B4ACu, 0x000009FCu, 0u, 0u},  // slot 37: ROM 0x7B4AC, one-shot
    {38u, 0xFFFFu, 0x0000u, 0x0007BEAAu, 0x00000D2Fu, 0u, 0u},  // slot 38: ROM 0x7BEAA, one-shot
    {39u, 0xFFFFu, 0x0000u, 0x0007E3ACu, 0x00001194u, 0u, 0u},  // slot 39: ROM 0x7E3AC, one-shot
    {40u, 0x084Cu, 0x00AFu, 0x0009595Bu, 0x000010AAu, 1u, 0u},  // slot 40: ROM 0x9595B, loop 0x084C
    {200u, 0xFFFFu, 0x09E2u, 0x00075ACFu, 0x00000012u, 0u, 1u},  // slot 200: ROM 0x75ACF, resident, one-shot
    // song 51, snapshot 203 Lab 16's Ruin.spc, span 1569
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x001Bu, 0x0054u, 0x00091B3Du, 0x00001E7Bu, 1u, 0u},  // slot 32: ROM 0x91B3D, loop 0x001B
    {33u, 0x0642u, 0xFCADu, 0x00088F07u, 0x0000078Fu, 1u, 0u},  // slot 33: ROM 0x88F07, loop 0x0642
    {34u, 0xFFFFu, 0x0000u, 0x00079B6Au, 0x000007AAu, 0u, 0u},  // slot 34: ROM 0x79B6A, one-shot
    {35u, 0xFFFFu, 0x0000u, 0x0007A316u, 0x00001194u, 0u, 0u},  // slot 35: ROM 0x7A316, one-shot
    {36u, 0xFFFFu, 0x0000u, 0x0007B4ACu, 0x000009FCu, 0u, 0u},  // slot 36: ROM 0x7B4AC, one-shot
    {37u, 0xFFFFu, 0x0000u, 0x0007BEAAu, 0x00000D2Fu, 0u, 0u},  // slot 37: ROM 0x7BEAA, one-shot
    {38u, 0xFFFFu, 0x0000u, 0x0007E3ACu, 0x00001194u, 0u, 0u},  // slot 38: ROM 0x7E3AC, one-shot
    {39u, 0x084Cu, 0x00AFu, 0x0009595Bu, 0x000010AAu, 1u, 0u},  // slot 39: ROM 0x9595B, loop 0x084C
    {40u, 0xFFFFu, 0x0000u, 0x0007730Fu, 0x00000EA0u, 0u, 0u},  // slot 40: ROM 0x7730F, one-shot
    // song 52, snapshot 999 Lavos Stirs.spc, span 104
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0xFFFFu, 0x0000u, 0x0008A2BBu, 0x00000F5Du, 0u, 0u},  // slot 32: ROM 0x8A2BB, one-shot
    {33u, 0xFFFFu, 0x0000u, 0x0009F83Au, 0x00000F5Du, 0u, 0u},  // slot 33: ROM 0x9F83A, one-shot
    // song 53, snapshot 999 Earthquake.spc, span 150
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x0507u, 0x0502u, 0x000A6124u, 0x00001B75u, 1u, 0u},  // slot 32: ROM 0xA6124, loop 0x0507
    {33u, 0x0F5Du, 0x0502u, 0x0008467Du, 0x00000FFFu, 1u, 0u},  // slot 33: ROM 0x8467D, loop 0x0F5D
    // song 54, snapshot 221 Burn! Bobonga!.spc, span 873
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0xFFFFu, 0x001Eu, 0x0008139Fu, 0x00000948u, 0u, 0u},  // slot 32: ROM 0x8139F, one-shot
    {33u, 0xFFFFu, 0x0043u, 0x0007CBDBu, 0x000013B9u, 0u, 0u},  // slot 33: ROM 0x7CBDB, one-shot
    {34u, 0x0642u, 0xFCADu, 0x00088F07u, 0x0000078Fu, 1u, 0u},  // slot 34: ROM 0x88F07, loop 0x0642
    {35u, 0xFFFFu, 0x0000u, 0x0007E3ACu, 0x00001194u, 0u, 0u},  // slot 35: ROM 0x7E3AC, one-shot
    {36u, 0xFFFFu, 0x0020u, 0x000781B1u, 0x000007A1u, 0u, 0u},  // slot 36: ROM 0x781B1, one-shot
    {37u, 0xFFFFu, 0x0000u, 0x00081CE9u, 0x0000114Cu, 0u, 0u},  // slot 37: ROM 0x81CE9, one-shot
    {38u, 0xFFFFu, 0x0000u, 0x0007F542u, 0x00000E8Eu, 0u, 0u},  // slot 38: ROM 0x7F542, one-shot
    // song 55, snapshot 999 Time Vortex.spc, span 119
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x0507u, 0x003Cu, 0x000A6124u, 0x00001B75u, 1u, 0u},  // slot 32: ROM 0xA6124, loop 0x0507
    {33u, 0x001Bu, 0x0054u, 0x00091B3Du, 0x00001E7Bu, 1u, 0u},  // slot 33: ROM 0x91B3D, loop 0x001B
    {142u, 0xFFFFu, 0x6604u, 0x00075ADFu, 0x00000012u, 0u, 1u},  // slot 142: ROM 0x75ADF, resident, one-shot
    // song 56, snapshot 218 Primitive Mountain.spc, span 2265
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x0DF5u, 0x00D3u, 0x000837FFu, 0x00000E7Cu, 1u, 0u},  // slot 32: ROM 0x837FF, loop 0x0DF5
    {33u, 0x001Bu, 0xF0E9u, 0x0009BBF9u, 0x00001D25u, 1u, 0u},  // slot 33: ROM 0x9BBF9, loop 0x001B
    {34u, 0x13D4u, 0x74BBu, 0x0008B21Au, 0x0000142Eu, 1u, 0u},  // slot 34: ROM 0x8B21A, loop 0x13D4
    {35u, 0x05FAu, 0x00A9u, 0x000A29F8u, 0x00000615u, 1u, 0u},  // slot 35: ROM 0xA29F8, loop 0x05FA
    {36u, 0x0F5Du, 0x9C52u, 0x0008467Du, 0x00000FFFu, 1u, 0u},  // slot 36: ROM 0x8467D, loop 0x0F5D
    {37u, 0x0747u, 0x00A9u, 0x000A21D7u, 0x0000081Fu, 1u, 0u},  // slot 37: ROM 0xA21D7, loop 0x0747
    {38u, 0xFFFFu, 0x00C8u, 0x0008E1C3u, 0x00000AF8u, 0u, 0u},  // slot 38: ROM 0x8E1C3, one-shot
    {39u, 0xFFFFu, 0x0000u, 0x0007730Fu, 0x00000EA0u, 0u, 0u},  // slot 39: ROM 0x7730F, one-shot
    {40u, 0xFFFFu, 0x0000u, 0x0007E3ACu, 0x00001194u, 0u, 0u},  // slot 40: ROM 0x7E3AC, one-shot
    // song 57, snapshot 313 World Revolution.spc, span 3332
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x07BCu, 0x00FFu, 0x00087D66u, 0x00000BF4u, 1u, 0u},  // slot 32: ROM 0x87D66, loop 0x07BC
    {33u, 0x001Bu, 0xF0E9u, 0x0009BBF9u, 0x00001D25u, 1u, 0u},  // slot 33: ROM 0x9BBF9, loop 0x001B
    {34u, 0x0F6Fu, 0x27A9u, 0x00086DBFu, 0x00000FA5u, 1u, 0u},  // slot 34: ROM 0x86DBF, loop 0x0F6F
    {35u, 0x069Cu, 0x6CE1u, 0x000939BAu, 0x000006C0u, 1u, 0u},  // slot 35: ROM 0x939BA, loop 0x069C
    {36u, 0x0A71u, 0x00E1u, 0x00094EC4u, 0x00000A95u, 1u, 0u},  // slot 36: ROM 0x94EC4, loop 0x0A71
    {37u, 0xFFFFu, 0x0043u, 0x0007CBDBu, 0x000013B9u, 0u, 0u},  // slot 37: ROM 0x7CBDB, one-shot
    {38u, 0xFFFFu, 0x007Cu, 0x0009407Cu, 0x00000E46u, 0u, 0u},  // slot 38: ROM 0x9407C, one-shot
    {39u, 0x084Cu, 0x00AFu, 0x0009595Bu, 0x000010AAu, 1u, 0u},  // slot 39: ROM 0x9595B, loop 0x084C
    {40u, 0xFFFFu, 0x0078u, 0x00078B84u, 0x00000FE4u, 0u, 0u},  // slot 40: ROM 0x78B84, one-shot
    {223u, 0xFFFFu, 0x2550u, 0x00075ACFu, 0x00000012u, 0u, 1u},  // slot 223: ROM 0x75ACF, resident, one-shot
    // song 58, snapshot 999 Voice of Lavos.spc, span 225
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0xFFFFu, 0x0000u, 0x0008A2BBu, 0x00000F5Du, 0u, 0u},  // slot 32: ROM 0x8A2BB, one-shot
    {33u, 0x0507u, 0x003Cu, 0x000A6124u, 0x00001B75u, 1u, 0u},  // slot 33: ROM 0xA6124, loop 0x0507
    // song 59, snapshot 307 Sealed Door.spc, span 1668
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x0F5Du, 0x9C52u, 0x0008467Du, 0x00000FFFu, 1u, 0u},  // slot 32: ROM 0x8467D, loop 0x0F5D
    {33u, 0x0573u, 0x9C52u, 0x0008895Cu, 0x000005A9u, 1u, 0u},  // slot 33: ROM 0x8895C, loop 0x0573
    {34u, 0x001Bu, 0xF0E9u, 0x0009BBF9u, 0x00001D25u, 1u, 0u},  // slot 34: ROM 0x9BBF9, loop 0x001B
    {35u, 0x084Cu, 0x00AFu, 0x0009595Bu, 0x000010AAu, 1u, 0u},  // slot 35: ROM 0x9595B, loop 0x084C
    {36u, 0x037Bu, 0x0052u, 0x0008567Eu, 0x000003E7u, 1u, 0u},  // slot 36: ROM 0x8567E, loop 0x037B
    {37u, 0x0477u, 0x7FA0u, 0x0008C64Au, 0x00000E6Au, 1u, 0u},  // slot 37: ROM 0x8C64A, loop 0x0477
    {38u, 0xFFFFu, 0x0043u, 0x0007CBDBu, 0x000013B9u, 0u, 0u},  // slot 38: ROM 0x7CBDB, one-shot
    {39u, 0xFFFFu, 0x0000u, 0x00085A67u, 0x00001356u, 0u, 0u},  // slot 39: ROM 0x85A67, one-shot
    // song 60, snapshot 117 Silent Light.spc, span 1833
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x13D4u, 0x74BBu, 0x0008B21Au, 0x0000142Eu, 1u, 0u},  // slot 32: ROM 0x8B21A, loop 0x13D4
    {33u, 0x0F5Du, 0x9C52u, 0x0008467Du, 0x00000FFFu, 1u, 0u},  // slot 33: ROM 0x8467D, loop 0x0F5D
    {34u, 0x0507u, 0x003Cu, 0x000A6124u, 0x00001B75u, 1u, 0u},  // slot 34: ROM 0xA6124, loop 0x0507
    {35u, 0x0264u, 0x00EEu, 0x000A16F8u, 0x00000ADDu, 1u, 0u},  // slot 35: ROM 0xA16F8, loop 0x0264
    {36u, 0x001Bu, 0xF0E9u, 0x0009BBF9u, 0x00001D25u, 1u, 0u},  // slot 36: ROM 0x9BBF9, loop 0x001B
    {37u, 0x0642u, 0xFCADu, 0x00088F07u, 0x0000078Fu, 1u, 0u},  // slot 37: ROM 0x88F07, loop 0x0642
    // song 61, snapshot 215 Fanfare 3.spc, span 235
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x069Cu, 0x6CE1u, 0x000939BAu, 0x000006C0u, 1u, 0u},  // slot 32: ROM 0x939BA, loop 0x069C
    {33u, 0x001Bu, 0xF0E9u, 0x0009BBF9u, 0x00001D25u, 1u, 0u},  // slot 33: ROM 0x9BBF9, loop 0x001B
    {34u, 0xFFFFu, 0x0043u, 0x0007CBDBu, 0x000013B9u, 0u, 0u},  // slot 34: ROM 0x7CBDB, one-shot
    {35u, 0xFFFFu, 0x007Cu, 0x0009407Cu, 0x00000E46u, 0u, 0u},  // slot 35: ROM 0x9407C, one-shot
    {36u, 0x084Cu, 0x00AFu, 0x0009595Bu, 0x000010AAu, 1u, 0u},  // slot 36: ROM 0x9595B, loop 0x084C
    // song 62, snapshot 213 Brink of Time.spc, span 989
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x001Bu, 0xF0E9u, 0x0009BBF9u, 0x00001D25u, 1u, 0u},  // slot 32: ROM 0x9BBF9, loop 0x001B
    {33u, 0x0573u, 0x9C52u, 0x0008895Cu, 0x000005A9u, 1u, 0u},  // slot 33: ROM 0x8895C, loop 0x0573
    {34u, 0x0F6Fu, 0xA4D7u, 0x0008FBB0u, 0x00001287u, 1u, 0u},  // slot 34: ROM 0x8FBB0, loop 0x0F6F
    {35u, 0xFFFFu, 0x0000u, 0x00085A67u, 0x00001356u, 0u, 0u},  // slot 35: ROM 0x85A67, one-shot
    {36u, 0x0F5Du, 0x9C52u, 0x0008467Du, 0x00000FFFu, 1u, 0u},  // slot 36: ROM 0x8467D, loop 0x0F5D
    {37u, 0x037Bu, 0x0052u, 0x0008567Eu, 0x000003E7u, 1u, 0u},  // slot 37: ROM 0x8567E, loop 0x037B
    {184u, 0xFFFFu, 0x1F66u, 0x00075ACFu, 0x00000012u, 0u, 1u},  // slot 184: ROM 0x75ACF, resident, one-shot
    // song 63, snapshot 317 To Far Away Times.spc, span 4782
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x001Bu, 0xF0E9u, 0x0009BBF9u, 0x00001D25u, 1u, 0u},  // slot 32: ROM 0x9BBF9, loop 0x001B
    {33u, 0x07BCu, 0x00FFu, 0x00087D66u, 0x00000BF4u, 1u, 0u},  // slot 33: ROM 0x87D66, loop 0x07BC
    {34u, 0x0F5Du, 0x9C52u, 0x0008467Du, 0x00000FFFu, 1u, 0u},  // slot 34: ROM 0x8467D, loop 0x0F5D
    {35u, 0x0573u, 0x9C52u, 0x0008895Cu, 0x000005A9u, 1u, 0u},  // slot 35: ROM 0x8895C, loop 0x0573
    {36u, 0x0642u, 0xFCADu, 0x00088F07u, 0x0000078Fu, 1u, 0u},  // slot 36: ROM 0x88F07, loop 0x0642
    {37u, 0x0A71u, 0x00E1u, 0x00094EC4u, 0x00000A95u, 1u, 0u},  // slot 37: ROM 0x94EC4, loop 0x0A71
    {38u, 0xFFFFu, 0x00C8u, 0x0008E1C3u, 0x00000AF8u, 0u, 0u},  // slot 38: ROM 0x8E1C3, one-shot
    {39u, 0xFFFFu, 0x0000u, 0x000A7C9Bu, 0x0000033Cu, 0u, 0u},  // slot 39: ROM 0xA7C9B, one-shot
    {40u, 0x0507u, 0x003Cu, 0x000A6124u, 0x00001B75u, 1u, 0u},  // slot 40: ROM 0xA6124, loop 0x0507
    // song 64, snapshot 223 Confusing Melody.spc, span 246
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x001Bu, 0xF0E9u, 0x0009BBF9u, 0x00001D25u, 1u, 0u},  // slot 32: ROM 0x9BBF9, loop 0x001B
    {33u, 0xFFFFu, 0x0000u, 0x0009F83Au, 0x00000F5Du, 0u, 0u},  // slot 33: ROM 0x9F83A, one-shot
    // song 65, snapshot 999 Mystic Chanting.spc, span 241
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x0507u, 0x003Cu, 0x000A6124u, 0x00001B75u, 1u, 0u},  // slot 32: ROM 0xA6124, loop 0x0507
    {33u, 0xFFFFu, 0x0000u, 0x000A7FD9u, 0x00000345u, 0u, 0u},  // slot 33: ROM 0xA7FD9, one-shot
    {34u, 0xFFFFu, 0x0000u, 0x000A8320u, 0x00000345u, 0u, 0u},  // slot 34: ROM 0xA8320, one-shot
    {212u, 0xFFFFu, 0x34E8u, 0x0008B950u, 0x0000001Bu, 0u, 1u},  // slot 212: ROM 0x8B950, resident, one-shot
    {215u, 0xFFFFu, 0xBFF6u, 0x0008B8F8u, 0x0000002Du, 0u, 1u},  // slot 215: ROM 0x8B8F8, resident, one-shot
    // song 66, snapshot 107 Gato's Song.spc, span 316
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x069Cu, 0x6CE1u, 0x000939BAu, 0x000006C0u, 1u, 0u},  // slot 32: ROM 0x939BA, loop 0x069C
    {33u, 0x0477u, 0x7FA0u, 0x0008C64Au, 0x00000E6Au, 1u, 0u},  // slot 33: ROM 0x8C64A, loop 0x0477
    {34u, 0x0BACu, 0x00B6u, 0x00089698u, 0x00000C21u, 1u, 0u},  // slot 34: ROM 0x89698, loop 0x0BAC
    {35u, 0xFFFFu, 0x0043u, 0x0007CBDBu, 0x000013B9u, 0u, 0u},  // slot 35: ROM 0x7CBDB, one-shot
    {36u, 0xFFFFu, 0x0000u, 0x00079B6Au, 0x000007AAu, 0u, 0u},  // slot 36: ROM 0x79B6A, one-shot
    {37u, 0xFFFFu, 0x0000u, 0x0007730Fu, 0x00000EA0u, 0u, 0u},  // slot 37: ROM 0x7730F, one-shot
    {38u, 0xFFFFu, 0x00C8u, 0x0008E1C3u, 0x00000AF8u, 0u, 0u},  // slot 38: ROM 0x8E1C3, one-shot
    {237u, 0xFFFFu, 0x6BBDu, 0x00075ACFu, 0x00000012u, 0u, 1u},  // slot 237: ROM 0x75ACF, resident, one-shot
    // song 67, snapshot 999 Rain and Flowing Water.spc, span 54
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x001Bu, 0x0502u, 0x0009BBF9u, 0x00001D25u, 1u, 0u},  // slot 32: ROM 0x9BBF9, loop 0x001B
    {33u, 0x0F5Du, 0x0502u, 0x0008467Du, 0x00000FFFu, 1u, 0u},  // slot 33: ROM 0x8467D, loop 0x0F5D
    {34u, 0x07BCu, 0x0502u, 0x00087D66u, 0x00000BF4u, 1u, 0u},  // slot 34: ROM 0x87D66, loop 0x07BC
    // song 68, snapshot 311 Black Omen.spc, span 2132
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x0507u, 0x003Cu, 0x000A6124u, 0x00001B75u, 1u, 0u},  // slot 32: ROM 0xA6124, loop 0x0507
    {33u, 0x0573u, 0x9C52u, 0x0008895Cu, 0x000005A9u, 1u, 0u},  // slot 33: ROM 0x8895C, loop 0x0573
    {34u, 0x0F5Du, 0x9C52u, 0x0008467Du, 0x00000FFFu, 1u, 0u},  // slot 34: ROM 0x8467D, loop 0x0F5D
    {35u, 0x0642u, 0xFCADu, 0x00088F07u, 0x0000078Fu, 1u, 0u},  // slot 35: ROM 0x88F07, loop 0x0642
    {36u, 0xFFFFu, 0x0043u, 0x0007CBDBu, 0x000013B9u, 0u, 0u},  // slot 36: ROM 0x7CBDB, one-shot
    {37u, 0xFFFFu, 0x0000u, 0x00079B6Au, 0x000007AAu, 0u, 0u},  // slot 37: ROM 0x79B6A, one-shot
    {38u, 0xFFFFu, 0x0000u, 0x0007A316u, 0x00001194u, 0u, 0u},  // slot 38: ROM 0x7A316, one-shot
    {39u, 0xFFFFu, 0x0000u, 0x0007B4ACu, 0x000009FCu, 0u, 0u},  // slot 39: ROM 0x7B4AC, one-shot
    {40u, 0xFFFFu, 0x0000u, 0x0007BEAAu, 0x00000D2Fu, 0u, 0u},  // slot 40: ROM 0x7BEAA, one-shot
    // song 69, snapshot 112 Battle 1.spc, span 1596
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0xFFFFu, 0x0000u, 0x00079B6Au, 0x000007AAu, 0u, 0u},  // slot 32: ROM 0x79B6A, one-shot
    {33u, 0xFFFFu, 0x0000u, 0x0007A316u, 0x00001194u, 0u, 0u},  // slot 33: ROM 0x7A316, one-shot
    {34u, 0xFFFFu, 0x0000u, 0x0007B4ACu, 0x000009FCu, 0u, 0u},  // slot 34: ROM 0x7B4AC, one-shot
    {35u, 0xFFFFu, 0x0000u, 0x0007BEAAu, 0x00000D2Fu, 0u, 0u},  // slot 35: ROM 0x7BEAA, one-shot
    {36u, 0x084Cu, 0x00AFu, 0x0009595Bu, 0x000010AAu, 1u, 0u},  // slot 36: ROM 0x9595B, loop 0x084C
    {37u, 0xFFFFu, 0x0000u, 0x0007E3ACu, 0x00001194u, 0u, 0u},  // slot 37: ROM 0x7E3AC, one-shot
    {38u, 0x0642u, 0xFCADu, 0x00088F07u, 0x0000078Fu, 1u, 0u},  // slot 38: ROM 0x88F07, loop 0x0642
    {39u, 0x0507u, 0x003Cu, 0x000A6124u, 0x00001B75u, 1u, 0u},  // slot 39: ROM 0xA6124, loop 0x0507
    {40u, 0xFFFFu, 0x0043u, 0x0009B255u, 0x000009A2u, 0u, 0u},  // slot 40: ROM 0x9B255, one-shot
    {41u, 0x05FAu, 0x00A9u, 0x000A29F8u, 0x00000615u, 1u, 0u},  // slot 41: ROM 0xA29F8, loop 0x05FA
    // song 70, snapshot 302 Tyran Castle.spc, span 2475
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x001Bu, 0xF0E9u, 0x0009BBF9u, 0x00001D25u, 1u, 0u},  // slot 32: ROM 0x9BBF9, loop 0x001B
    {33u, 0x069Cu, 0x6CE1u, 0x000939BAu, 0x000006C0u, 1u, 0u},  // slot 33: ROM 0x939BA, loop 0x069C
    {34u, 0x0546u, 0xCC9Fu, 0x0008D4B6u, 0x00000D0Bu, 1u, 0u},  // slot 34: ROM 0x8D4B6, loop 0x0546
    {35u, 0x0642u, 0xFCADu, 0x00088F07u, 0x0000078Fu, 1u, 0u},  // slot 35: ROM 0x88F07, loop 0x0642
    {36u, 0x084Cu, 0x00AFu, 0x0009595Bu, 0x000010AAu, 1u, 0u},  // slot 36: ROM 0x9595B, loop 0x084C
    {37u, 0xFFFFu, 0x0000u, 0x0007B4ACu, 0x000009FCu, 0u, 0u},  // slot 37: ROM 0x7B4AC, one-shot
    {38u, 0xFFFFu, 0x0000u, 0x0007BEAAu, 0x00000D2Fu, 0u, 0u},  // slot 38: ROM 0x7BEAA, one-shot
    {39u, 0xFFFFu, 0x0000u, 0x0007A316u, 0x00001194u, 0u, 0u},  // slot 39: ROM 0x7A316, one-shot
    {40u, 0xFFFFu, 0x0000u, 0x00079B6Au, 0x000007AAu, 0u, 0u},  // slot 40: ROM 0x79B6A, one-shot
    {41u, 0x0573u, 0xC851u, 0x000A42BEu, 0x000005A9u, 1u, 0u},  // slot 41: ROM 0xA42BE, loop 0x0573
    // song 71, snapshot 999 Tsunami.spc, span 394
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x001Bu, 0x0502u, 0x0009BBF9u, 0x00001D25u, 1u, 0u},  // slot 32: ROM 0x9BBF9, loop 0x001B
    {33u, 0x037Bu, 0x0502u, 0x0008567Eu, 0x000003E7u, 1u, 0u},  // slot 33: ROM 0x8567E, loop 0x037B
    {34u, 0x0573u, 0x0502u, 0x0008895Cu, 0x000005A9u, 1u, 0u},  // slot 34: ROM 0x8895C, loop 0x0573
    {35u, 0x0507u, 0x0502u, 0x000A6124u, 0x00001B75u, 1u, 0u},  // slot 35: ROM 0xA6124, loop 0x0507
    {36u, 0x084Cu, 0x0502u, 0x0009595Bu, 0x000010AAu, 1u, 0u},  // slot 36: ROM 0x9595B, loop 0x084C
    // song 72, snapshot 222 Magus' Castle.spc, span 333
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x001Bu, 0xF0E9u, 0x0009BBF9u, 0x00001D25u, 1u, 0u},  // slot 32: ROM 0x9BBF9, loop 0x001B
    {33u, 0x0507u, 0x003Cu, 0x000A6124u, 0x00001B75u, 1u, 0u},  // slot 33: ROM 0xA6124, loop 0x0507
    {34u, 0x0A71u, 0x00E1u, 0x00094EC4u, 0x00000A95u, 1u, 0u},  // slot 34: ROM 0x94EC4, loop 0x0A71
    {35u, 0xFFFFu, 0x0043u, 0x0007CBDBu, 0x000013B9u, 0u, 0u},  // slot 35: ROM 0x7CBDB, one-shot
    {36u, 0xFFFFu, 0x0000u, 0x0009F83Au, 0x00000F5Du, 0u, 0u},  // slot 36: ROM 0x9F83A, one-shot
    // song 73, snapshot 315 First Festival of Stars.spc, span 2356
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x0264u, 0x00EEu, 0x000A16F8u, 0x00000ADDu, 1u, 0u},  // slot 32: ROM 0xA16F8, loop 0x0264
    {33u, 0x0477u, 0x7FA0u, 0x0008C64Au, 0x00000E6Au, 1u, 0u},  // slot 33: ROM 0x8C64A, loop 0x0477
    {34u, 0x0BACu, 0x00B6u, 0x00089698u, 0x00000C21u, 1u, 0u},  // slot 34: ROM 0x89698, loop 0x0BAC
    {35u, 0x13D4u, 0x74BBu, 0x0008B21Au, 0x0000142Eu, 1u, 0u},  // slot 35: ROM 0x8B21A, loop 0x13D4
    {36u, 0xFFFFu, 0x0043u, 0x0009B255u, 0x000009A2u, 0u, 0u},  // slot 36: ROM 0x9B255, one-shot
    {37u, 0xFFFFu, 0x0000u, 0x00079B6Au, 0x000007AAu, 0u, 0u},  // slot 37: ROM 0x79B6A, one-shot
    {38u, 0xFFFFu, 0x007Cu, 0x0009407Cu, 0x00000E46u, 0u, 0u},  // slot 38: ROM 0x9407C, one-shot
    {39u, 0xFFFFu, 0x0078u, 0x00078B84u, 0x00000FE4u, 0u, 0u},  // slot 39: ROM 0x78B84, one-shot
    {40u, 0xFFFFu, 0x0000u, 0x0008A2BBu, 0x00000F5Du, 0u, 0u},  // slot 40: ROM 0x8A2BB, one-shot
    {146u, 0xFFFFu, 0x78F0u, 0x000C0651u, 0x00000024u, 0u, 1u},  // slot 146: ROM 0xC0651, resident, one-shot
    // song 74, snapshot 999 Fall of Zeal.spc, span 211
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x001Bu, 0x0502u, 0x0009BBF9u, 0x00001D25u, 1u, 0u},  // slot 32: ROM 0x9BBF9, loop 0x001B
    {33u, 0x037Bu, 0x0502u, 0x0008567Eu, 0x000003E7u, 1u, 0u},  // slot 33: ROM 0x8567E, loop 0x037B
    {34u, 0x0573u, 0x0502u, 0x0008895Cu, 0x000005A9u, 1u, 0u},  // slot 34: ROM 0x8895C, loop 0x0573
    {35u, 0x0507u, 0x0502u, 0x000A6124u, 0x00001B75u, 1u, 0u},  // slot 35: ROM 0xA6124, loop 0x0507
    {36u, 0x084Cu, 0x0502u, 0x0009595Bu, 0x000010AAu, 1u, 0u},  // slot 36: ROM 0x9595B, loop 0x084C
    // song 75, snapshot 999 Ocean Waves.spc, span 75
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x001Bu, 0x0502u, 0x0009BBF9u, 0x00001D25u, 1u, 0u},  // slot 32: ROM 0x9BBF9, loop 0x001B
    {33u, 0x037Bu, 0x0502u, 0x0008567Eu, 0x000003E7u, 1u, 0u},  // slot 33: ROM 0x8567E, loop 0x037B
    {34u, 0x0573u, 0x0502u, 0x0008895Cu, 0x000005A9u, 1u, 0u},  // slot 34: ROM 0x8895C, loop 0x0573
    {35u, 0x0507u, 0x0502u, 0x000A6124u, 0x00001B75u, 1u, 0u},  // slot 35: ROM 0xA6124, loop 0x0507
    {36u, 0x084Cu, 0x0502u, 0x0009595Bu, 0x000010AAu, 1u, 0u},  // slot 36: ROM 0x9595B, loop 0x084C
    {37u, 0xFFFFu, 0x0502u, 0x0007CBDBu, 0x000013B9u, 0u, 0u},  // slot 37: ROM 0x7CBDB, one-shot
    // song 76, snapshot 999 Breath of Lavos.spc, span 80
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x0507u, 0x003Cu, 0x000A6124u, 0x00001B75u, 1u, 0u},  // slot 32: ROM 0xA6124, loop 0x0507
    {33u, 0xFFFFu, 0x0000u, 0x0008A2BBu, 0x00000F5Du, 0u, 0u},  // slot 33: ROM 0x8A2BB, one-shot
    {34u, 0xFFFFu, 0x0000u, 0x000A8667u, 0x00000465u, 0u, 0u},  // slot 34: ROM 0xA8667, one-shot
    {237u, 0xFFFFu, 0x6B5Du, 0x00075ACFu, 0x00000012u, 0u, 1u},  // slot 237: ROM 0x75ACF, resident, one-shot
    // song 77, snapshot 316 Epilogue ~ To Good Friends.spc, span 1212
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x0F6Fu, 0xA4D7u, 0x0008FBB0u, 0x00001287u, 1u, 0u},  // slot 32: ROM 0x8FBB0, loop 0x0F6F
    {33u, 0x001Bu, 0xF0E9u, 0x0009BBF9u, 0x00001D25u, 1u, 0u},  // slot 33: ROM 0x9BBF9, loop 0x001B
    {34u, 0x07BCu, 0x00FFu, 0x00087D66u, 0x00000BF4u, 1u, 0u},  // slot 34: ROM 0x87D66, loop 0x07BC
    {35u, 0x0573u, 0x9C52u, 0x0008895Cu, 0x000005A9u, 1u, 0u},  // slot 35: ROM 0x8895C, loop 0x0573
    {36u, 0x0F5Du, 0x9C52u, 0x0008467Du, 0x00000FFFu, 1u, 0u},  // slot 36: ROM 0x8467D, loop 0x0F5D
    {37u, 0x0573u, 0xC851u, 0x000A42BEu, 0x000005A9u, 1u, 0u},  // slot 37: ROM 0xA42BE, loop 0x0573
    // song 78, snapshot 217 Boss Battle 2.spc, span 3333
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x05FAu, 0x00A9u, 0x000A29F8u, 0x00000615u, 1u, 0u},  // slot 32: ROM 0xA29F8, loop 0x05FA
    {33u, 0x069Cu, 0x6CE1u, 0x000939BAu, 0x000006C0u, 1u, 0u},  // slot 33: ROM 0x939BA, loop 0x069C
    {34u, 0x0A71u, 0x00E1u, 0x00094EC4u, 0x00000A95u, 1u, 0u},  // slot 34: ROM 0x94EC4, loop 0x0A71
    {35u, 0x0642u, 0xFCADu, 0x00088F07u, 0x0000078Fu, 1u, 0u},  // slot 35: ROM 0x88F07, loop 0x0642
    {36u, 0xFFFFu, 0x0043u, 0x0007CBDBu, 0x000013B9u, 0u, 0u},  // slot 36: ROM 0x7CBDB, one-shot
    {37u, 0xFFFFu, 0x007Cu, 0x0009407Cu, 0x00000E46u, 0u, 0u},  // slot 37: ROM 0x9407C, one-shot
    {38u, 0x084Cu, 0x00AFu, 0x0009595Bu, 0x000010AAu, 1u, 0u},  // slot 38: ROM 0x9595B, loop 0x084C
    // song 79, snapshot 999 Rat-a-Tat-Tat It's... Mitsuda.spc, span 216
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x069Cu, 0x6CE1u, 0x000939BAu, 0x000006C0u, 1u, 0u},  // slot 32: ROM 0x939BA, loop 0x069C
    {33u, 0x07BCu, 0x00FFu, 0x00087D66u, 0x00000BF4u, 1u, 0u},  // slot 33: ROM 0x87D66, loop 0x07BC
    {34u, 0x0A71u, 0x00E1u, 0x00094EC4u, 0x00000A95u, 1u, 0u},  // slot 34: ROM 0x94EC4, loop 0x0A71
    {35u, 0x001Bu, 0xF0E9u, 0x0009BBF9u, 0x00001D25u, 1u, 0u},  // slot 35: ROM 0x9BBF9, loop 0x001B
    {36u, 0xFFFFu, 0x0043u, 0x0007CBDBu, 0x000013B9u, 0u, 0u},  // slot 36: ROM 0x7CBDB, one-shot
    {37u, 0x084Cu, 0x00AFu, 0x0009595Bu, 0x000010AAu, 1u, 0u},  // slot 37: ROM 0x9595B, loop 0x084C
    // song 80, snapshot 312 Determination.spc, span 1835
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x0DF5u, 0x00D3u, 0x000837FFu, 0x00000E7Cu, 1u, 0u},  // slot 32: ROM 0x837FF, loop 0x0DF5
    {33u, 0x001Bu, 0xF0E9u, 0x0009BBF9u, 0x00001D25u, 1u, 0u},  // slot 33: ROM 0x9BBF9, loop 0x001B
    {34u, 0x0642u, 0xFCADu, 0x00088F07u, 0x0000078Fu, 1u, 0u},  // slot 34: ROM 0x88F07, loop 0x0642
    {35u, 0x0573u, 0x9C52u, 0x0008895Cu, 0x000005A9u, 1u, 0u},  // slot 35: ROM 0x8895C, loop 0x0573
    {36u, 0xFFFFu, 0x0043u, 0x0007CBDBu, 0x000013B9u, 0u, 0u},  // slot 36: ROM 0x7CBDB, one-shot
    {37u, 0xFFFFu, 0x007Cu, 0x0009407Cu, 0x00000E46u, 0u, 0u},  // slot 37: ROM 0x9407C, one-shot
    {38u, 0x084Cu, 0x00AFu, 0x0009595Bu, 0x000010AAu, 1u, 0u},  // slot 38: ROM 0x9595B, loop 0x084C
    // song 81, snapshot 211 Battle 2.spc, span 1388
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0xFFFFu, 0x0000u, 0x00079B6Au, 0x000007AAu, 0u, 0u},  // slot 32: ROM 0x79B6A, one-shot
    {33u, 0xFFFFu, 0x0000u, 0x0007A316u, 0x00001194u, 0u, 0u},  // slot 33: ROM 0x7A316, one-shot
    {34u, 0xFFFFu, 0x0000u, 0x0007B4ACu, 0x000009FCu, 0u, 0u},  // slot 34: ROM 0x7B4AC, one-shot
    {35u, 0x084Cu, 0x00AFu, 0x0009595Bu, 0x000010AAu, 1u, 0u},  // slot 35: ROM 0x9595B, loop 0x084C
    {36u, 0x069Cu, 0x6CE1u, 0x000939BAu, 0x000006C0u, 1u, 0u},  // slot 36: ROM 0x939BA, loop 0x069C
    {37u, 0x001Bu, 0xF0E9u, 0x0009BBF9u, 0x00001D25u, 1u, 0u},  // slot 37: ROM 0x9BBF9, loop 0x001B
    {38u, 0xFFFFu, 0x0043u, 0x0009B255u, 0x000009A2u, 0u, 0u},  // slot 38: ROM 0x9B255, one-shot
    {39u, 0x0747u, 0x00A9u, 0x000A21D7u, 0x0000081Fu, 1u, 0u},  // slot 39: ROM 0xA21D7, loop 0x0747
    // song 82, snapshot 301 Singing Mountain.spc, span 797
    {0u, 0xFFFFu, 0x00E1u, 0x000740B6u, 0x00000024u, 0u, 1u},  // slot 0: ROM 0x740B6, resident, one-shot
    {1u, 0x001Bu, 0xC8C4u, 0x000740DAu, 0x0000005Au, 1u, 1u},  // slot 1: ROM 0x740DA, resident, loop 0x001B
    {2u, 0x001Bu, 0x00E1u, 0x00074134u, 0x0000002Du, 1u, 1u},  // slot 2: ROM 0x74134, resident, loop 0x001B
    {3u, 0x001Bu, 0x00E1u, 0x00074161u, 0x0000003Fu, 1u, 1u},  // slot 3: ROM 0x74161, resident, loop 0x001B
    {4u, 0x001Bu, 0x0000u, 0x000741A0u, 0x0000002Du, 1u, 1u},  // slot 4: ROM 0x741A0, resident, loop 0x001B
    {5u, 0xFFFFu, 0x007Au, 0x000741CDu, 0x00000012u, 0u, 1u},  // slot 5: ROM 0x741CD, resident, one-shot
    {6u, 0x001Bu, 0x0019u, 0x000741DFu, 0x0000002Du, 1u, 1u},  // slot 6: ROM 0x741DF, resident, loop 0x001B
    {7u, 0x001Bu, 0x0000u, 0x0007420Cu, 0x0000005Au, 1u, 1u},  // slot 7: ROM 0x7420C, resident, loop 0x001B
    {8u, 0x001Bu, 0x005Au, 0x00074266u, 0x00000051u, 1u, 1u},  // slot 8: ROM 0x74266, resident, loop 0x001B
    {32u, 0x0507u, 0x003Cu, 0x000A6124u, 0x00001B75u, 1u, 0u},  // slot 32: ROM 0xA6124, loop 0x0507
    {33u, 0x0573u, 0x9C52u, 0x0008895Cu, 0x000005A9u, 1u, 0u},  // slot 33: ROM 0x8895C, loop 0x0573
    {34u, 0x0F5Du, 0x9C52u, 0x0008467Du, 0x00000FFFu, 1u, 0u},  // slot 34: ROM 0x8467D, loop 0x0F5D
    {207u, 0xFFFFu, 0x7F93u, 0x00075ACFu, 0x00000012u, 0u, 1u},  // slot 207: ROM 0x75ACF, resident, one-shot
};

// One plan per ROM header, in ROM offset order (the probe's index). Unmatched headers
// carry all zeros; their comment says so instead of naming a song.
inline constexpr CtRomSongPlan kCtRomSongPlans[kCtRomSongCount] = {
    {0u, 0u, 0u, 0u, 0u, 0u, 0u},  // song 0, unmatched (no snapshot), span 0
    {0u, 11u, 1u, 1u, 1u, 0u, 1179u},  // song 1, snapshot 105 Memories of Green.spc, span 1179
    {11u, 16u, 1u, 1u, 0u, 0u, 1141u},  // song 2, snapshot 109 Wind Scene.spc, span 1141
    {27u, 18u, 1u, 1u, 0u, 0u, 1605u},  // song 3, snapshot 304 Corridors of Time.spc, span 1605
    {45u, 20u, 1u, 1u, 0u, 1u, 678u},  // song 4, snapshot 220 Rhythm of Wind, Sky and Earth.spc, span 678
    {65u, 12u, 1u, 1u, 0u, 0u, 280u},  // song 5, snapshot 201 Ruined World.spc, span 280
    {77u, 20u, 1u, 1u, 0u, 0u, 3009u},  // song 6, snapshot 106 Guardia Millennial Fair.spc, span 3009
    {97u, 11u, 1u, 1u, 0u, 0u, 292u},  // song 7, snapshot 309 Far Off Promise.spc, span 292
    {108u, 19u, 1u, 1u, 0u, 0u, 1432u},  // song 8, snapshot 111 Secret of the Forest.spc, span 1432
    {127u, 18u, 1u, 1u, 0u, 0u, 842u},  // song 9, snapshot 305 Zeal Palace.spc, span 842
    {145u, 19u, 1u, 1u, 0u, 0u, 1029u},  // song 10, snapshot 210 Remains of the Factory.spc, span 1029
    {164u, 15u, 1u, 1u, 1u, 0u, 705u},  // song 11, snapshot 219 Ayla's Theme.spc, span 705
    {179u, 15u, 1u, 1u, 0u, 0u, 1268u},  // song 12, snapshot 113 Courage and Pride.spc, span 1268
    {194u, 16u, 1u, 1u, 0u, 0u, 1286u},  // song 13, snapshot 205 Lavos' Theme.spc, span 1286
    {210u, 13u, 1u, 1u, 0u, 2u, 544u},  // song 14, snapshot 103 Morning Sunlight.spc, span 544
    {223u, 17u, 1u, 1u, 0u, 0u, 2054u},  // song 15, snapshot 209 Robo's Theme.spc, span 2054
    {240u, 11u, 1u, 1u, 0u, 0u, 257u},  // song 16, snapshot 115 Manoria Cathedral.spc, span 257
    {251u, 10u, 1u, 1u, 1u, 0u, 284u},  // song 17, snapshot 999 Quiet Beach.spc, span 284
    {261u, 10u, 1u, 1u, 0u, 0u, 51u},  // song 18, snapshot 999 Leene's Bell.spc, span 51
    {271u, 17u, 1u, 1u, 0u, 0u, 2477u},  // song 19, snapshot 310 Wings That Cross Time.spc, span 2477
    {288u, 18u, 1u, 1u, 0u, 0u, 845u},  // song 20, snapshot 306 Schala's Theme.spc, span 845
    {306u, 18u, 1u, 1u, 1u, 0u, 1475u},  // song 21, snapshot 214 Delightful Spekkio.spc, span 1475
    {324u, 19u, 1u, 1u, 0u, 1u, 1617u},  // song 22, snapshot 123 A Shot of Crisis.spc, span 1617
    {343u, 15u, 1u, 1u, 1u, 0u, 2179u},  // song 23, snapshot 121 Kingdom Trial.spc, span 2179
    {358u, 17u, 1u, 1u, 0u, 0u, 2793u},  // song 24, snapshot 102 Chrono Trigger.spc, span 2793
    {375u, 10u, 1u, 1u, 0u, 0u, 98u},  // song 25, snapshot 999 Blackbird (Inside).spc, span 98
    {385u, 18u, 1u, 1u, 0u, 0u, 103u},  // song 26, snapshot 999 Blackbird (Outside).spc, span 103
    {403u, 17u, 1u, 1u, 0u, 0u, 924u},  // song 27, snapshot 120 Fanfare 1.spc, span 924
    {420u, 14u, 1u, 1u, 0u, 0u, 383u},  // song 28, snapshot 212 Fanfare 2.spc, span 383
    {434u, 14u, 1u, 1u, 0u, 0u, 900u},  // song 29, snapshot 303 At the Bottom of Night.spc, span 900
    {448u, 13u, 1u, 1u, 0u, 0u, 1436u},  // song 30, snapshot 104 Peaceful Days.spc, span 1436
    {461u, 19u, 1u, 1u, 0u, 0u, 728u},  // song 31, snapshot 108 A Strange Happening.spc, span 728
    {480u, 13u, 1u, 1u, 0u, 0u, 62u},  // song 32, snapshot 999 Prison Tower.spc, span 62
    {493u, 11u, 1u, 1u, 0u, 0u, 90u},  // song 33, snapshot 999 Truce Canyon.spc, span 90
    {504u, 19u, 1u, 1u, 0u, 1u, 112u},  // song 34, snapshot 999 Strong Wind.spc, span 112
    {523u, 15u, 1u, 1u, 0u, 0u, 1183u},  // song 35, snapshot 122 The Hidden Truth.spc, span 1183
    {538u, 10u, 1u, 1u, 0u, 0u, 155u},  // song 36, snapshot 116 A Prayer to the Road that Leads.spc, span 155
    {548u, 12u, 1u, 1u, 0u, 0u, 254u},  // song 37, snapshot 114 Huh_!.spc, span 254
    {560u, 10u, 1u, 1u, 0u, 0u, 285u},  // song 38, snapshot 206 The Day the World Revived.spc, span 285
    {570u, 19u, 1u, 1u, 1u, 0u, 1378u},  // song 39, snapshot 207 Robo Gang Johnny.spc, span 1378
    {589u, 18u, 1u, 1u, 0u, 0u, 2303u},  // song 40, snapshot 224 Battle with Magus.spc, span 2303
    {607u, 19u, 1u, 1u, 0u, 1u, 2019u},  // song 41, snapshot 118 Boss Battle 1.spc, span 2019
    {626u, 15u, 1u, 1u, 0u, 0u, 1539u},  // song 42, snapshot 119 Frog's Theme.spc, span 1539
    {641u, 11u, 1u, 1u, 0u, 0u, 173u},  // song 43, snapshot 110 Goodnight.spc, span 173
    {652u, 17u, 1u, 1u, 0u, 1u, 757u},  // song 44, snapshot 208 Bike Chase.spc, span 757
    {669u, 15u, 1u, 1u, 0u, 0u, 1065u},  // song 45, snapshot 204 People Without Hope.spc, span 1065
    {684u, 15u, 1u, 1u, 0u, 0u, 115u},  // song 46, snapshot 202 Mystery of the Past.spc, span 115
    {699u, 15u, 1u, 1u, 0u, 0u, 1122u},  // song 47, snapshot 216 Underground Sewer.spc, span 1122
    {714u, 15u, 1u, 1u, 0u, 0u, 615u},  // song 48, snapshot 101 Presentiment.spc, span 615
    {729u, 18u, 1u, 1u, 0u, 0u, 1221u},  // song 49, snapshot 308 Undersea Palace.spc, span 1221
    {747u, 19u, 1u, 1u, 0u, 0u, 2870u},  // song 50, snapshot 314 Last Battle.spc, span 2870
    {766u, 18u, 1u, 1u, 0u, 0u, 1569u},  // song 51, snapshot 203 Lab 16's Ruin.spc, span 1569
    {784u, 11u, 1u, 1u, 0u, 0u, 104u},  // song 52, snapshot 999 Lavos Stirs.spc, span 104
    {795u, 11u, 1u, 1u, 0u, 0u, 150u},  // song 53, snapshot 999 Earthquake.spc, span 150
    {806u, 16u, 1u, 1u, 0u, 0u, 873u},  // song 54, snapshot 221 Burn! Bobonga!.spc, span 873
    {822u, 12u, 1u, 1u, 0u, 0u, 119u},  // song 55, snapshot 999 Time Vortex.spc, span 119
    {834u, 18u, 1u, 1u, 0u, 0u, 2265u},  // song 56, snapshot 218 Primitive Mountain.spc, span 2265
    {852u, 19u, 1u, 1u, 0u, 0u, 3332u},  // song 57, snapshot 313 World Revolution.spc, span 3332
    {871u, 11u, 1u, 1u, 0u, 0u, 225u},  // song 58, snapshot 999 Voice of Lavos.spc, span 225
    {882u, 17u, 1u, 1u, 0u, 0u, 1668u},  // song 59, snapshot 307 Sealed Door.spc, span 1668
    {899u, 15u, 1u, 1u, 0u, 0u, 1833u},  // song 60, snapshot 117 Silent Light.spc, span 1833
    {914u, 14u, 1u, 1u, 0u, 0u, 235u},  // song 61, snapshot 215 Fanfare 3.spc, span 235
    {928u, 16u, 1u, 1u, 0u, 0u, 989u},  // song 62, snapshot 213 Brink of Time.spc, span 989
    {944u, 18u, 1u, 1u, 0u, 0u, 4782u},  // song 63, snapshot 317 To Far Away Times.spc, span 4782
    {962u, 11u, 1u, 1u, 0u, 0u, 246u},  // song 64, snapshot 223 Confusing Melody.spc, span 246
    {973u, 14u, 1u, 1u, 0u, 1u, 241u},  // song 65, snapshot 999 Mystic Chanting.spc, span 241
    {987u, 17u, 1u, 1u, 0u, 0u, 316u},  // song 66, snapshot 107 Gato's Song.spc, span 316
    {1004u, 12u, 1u, 1u, 0u, 0u, 54u},  // song 67, snapshot 999 Rain and Flowing Water.spc, span 54
    {1016u, 18u, 1u, 1u, 0u, 0u, 2132u},  // song 68, snapshot 311 Black Omen.spc, span 2132
    {1034u, 19u, 1u, 1u, 0u, 0u, 1596u},  // song 69, snapshot 112 Battle 1.spc, span 1596
    {1053u, 19u, 1u, 1u, 0u, 1u, 2475u},  // song 70, snapshot 302 Tyran Castle.spc, span 2475
    {1072u, 14u, 1u, 1u, 0u, 0u, 394u},  // song 71, snapshot 999 Tsunami.spc, span 394
    {1086u, 14u, 1u, 1u, 0u, 0u, 333u},  // song 72, snapshot 222 Magus' Castle.spc, span 333
    {1100u, 19u, 1u, 1u, 0u, 0u, 2356u},  // song 73, snapshot 315 First Festival of Stars.spc, span 2356
    {1119u, 14u, 1u, 1u, 0u, 0u, 211u},  // song 74, snapshot 999 Fall of Zeal.spc, span 211
    {1133u, 14u, 1u, 1u, 1u, 0u, 75u},  // song 75, snapshot 999 Ocean Waves.spc, span 75
    {1147u, 13u, 1u, 1u, 0u, 0u, 80u},  // song 76, snapshot 999 Breath of Lavos.spc, span 80
    {1160u, 15u, 1u, 1u, 0u, 0u, 1212u},  // song 77, snapshot 316 Epilogue ~ To Good Friends.spc, span 1212
    {1175u, 16u, 1u, 1u, 0u, 0u, 3333u},  // song 78, snapshot 217 Boss Battle 2.spc, span 3333
    {1191u, 15u, 1u, 1u, 0u, 0u, 216u},  // song 79, snapshot 999 Rat-a-Tat-Tat It's... Mitsuda.spc, span 216
    {1206u, 16u, 1u, 1u, 0u, 0u, 1835u},  // song 80, snapshot 312 Determination.spc, span 1835
    {1222u, 17u, 1u, 1u, 0u, 0u, 1388u},  // song 81, snapshot 211 Battle 2.spc, span 1388
    {1239u, 13u, 1u, 1u, 0u, 0u, 797u},  // song 82, snapshot 301 Singing Mountain.spc, span 797
    {0u, 0u, 0u, 0u, 0u, 0u, 0u},  // song 83, unmatched (no snapshot), span 0
    {0u, 0u, 0u, 0u, 0u, 0u, 0u},  // song 84, unmatched (no snapshot), span 0
    {0u, 0u, 0u, 0u, 0u, 0u, 0u},  // song 85, unmatched (no snapshot), span 0
    {0u, 0u, 0u, 0u, 0u, 0u, 0u},  // song 86, unmatched (no snapshot), span 0
    {0u, 0u, 0u, 0u, 0u, 0u, 0u},  // song 87, unmatched (no snapshot), span 0
    {0u, 0u, 0u, 0u, 0u, 0u, 0u},  // song 88, unmatched (no snapshot), span 0
    {0u, 0u, 0u, 0u, 0u, 0u, 0u},  // song 89, unmatched (no snapshot), span 0
    {0u, 0u, 0u, 0u, 0u, 0u, 0u},  // song 90, unmatched (no snapshot), span 0
    {0u, 0u, 0u, 0u, 0u, 0u, 0u},  // song 91, unmatched (no snapshot), span 0
    {0u, 0u, 0u, 0u, 0u, 0u, 0u},  // song 92, unmatched (no snapshot), span 0
    {0u, 0u, 0u, 0u, 0u, 0u, 0u},  // song 93, unmatched (no snapshot), span 0
    {0u, 0u, 0u, 0u, 0u, 0u, 0u},  // song 94, unmatched (no snapshot), span 0
};

// The plan for a ROM probe song index, or nullptr when the index is outside the table.
[[nodiscard]] constexpr const CtRomSongPlan* ctRomSongPlan(int songIndex) noexcept {
  if (songIndex < 0 || static_cast<std::size_t>(songIndex) >= kCtRomSongCount) {
    return nullptr;
  }
  return &kCtRomSongPlans[static_cast<std::size_t>(songIndex)];
}

}  // namespace akseq::codec::snes
