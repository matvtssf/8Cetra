// Unit test for the SNES AKAO V1 decoder and the FF4 -> FF7 converter.
//
// WHAT THIS ASSERTS, and why each part is here:
//
//  1. THE NOTES. For every snapshot in scratch/rom-probe/spc_to_song.json the decoded note stream
//     (per-track note counts and an FNV-1a digest over every (tick, key, duration)) must equal the
//     values in `kExpectations` below. Those values were produced by scratch/snes-decoder/
//     gen_expectations.py, which walks the same semantics AND proves, for every track of every
//     snapshot, that the note list is an exact prefix of the independent ROM-side reference
//     scratch/rom-probe/ff4ref.py's stream. Zero prefix failures over all 63 files.
//
//     Every FF4 song loops forever, so no reference reaches F1 on any track: "matches the
//     reference" can only mean "matches up to the first wrap", and the bounded walk is what makes
//     a finite, musically meaningful stream out of it.
//
//  2. THE CONVERSION ROUND-TRIPS. For every one of those songs: the converted Sequence passes
//     akai::encode() with nothing preserved and nothing ambiguous (so every byte of the event
//     region is claimed by exactly one decoded event), and re-decoding the encoded bytes with
//     akao::decode() gives back the SAME event list - same offsets, same opcodes - and the same
//     per-track note counts. That check is not decoration: it caught 0xEA ReverbDepth being
//     emitted with one operand where the format defines two, which shifted every later event by
//     one byte and added a phantom note at tick 0.
//
//  3. THE TIMELINE. Note onsets are compared one for one: same key in the same order, and the FF7
//     tick within kMaxTimelineDrift of the FF4 tick. FF4 has fifteen note lengths and FF7 eleven,
//     so the timeline is expressed as the nearest FF7 length with the residual carried forward;
//     the drift is therefore bounded rather than zero, and the bound is asserted rather than
//     assumed.
//
//  4. NO DESYNC. Every track either reaches F1 or stops at a recorded loop point, no track
//     exhausts the event budget, and every event offset is inside the sequence.
//
//  5. THE ROM PATH agrees with the SPC path note for note, and encodes to the same bytes.
#include "akseq/codec/akao/akao_encode.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/akao_snes_v1.h"
#include "akseq/codec/snes/snes_cart_header.h"  // the cartridge's own internal title (2026-11-16)

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

namespace {

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::snes::Ff4Song;
using akseq::codec::snes::Ff4Track;
using akseq::codec::snes::SnesConvertOptions;

int g_checks = 0;
int g_failures = 0;
int g_skips = 0;
int g_maxTimelineDrift = 0;

void check(bool condition, const std::string& message) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", message.c_str());
  }
}

// FF4's fifteen lengths are each expressed EXACTLY as one or two FF7 lengths, so the converted
// timeline is not merely bounded - it is identical to the FF4 source's, tick for tick. This bound is
// therefore zero: anything above it is a defect, not a tolerance. It was 48 when the converter used
// nearest-with-a-running-remainder, which is the scheme the VGMTrans cross-check refuted (Prelude
// track 5: an FF4 144 became a 192, the -48 remainder turned the next 48-tick note into a 3-tick
// note with duration 1, and every later onset sat three ticks late).
constexpr int kMaxTimelineDrift = 0;

// The VGMTrans export of Prelude track 5 (scratch/vgmtrans-recon/out/The Prelude.notes.csv), which
// is the independent implementation this defect was found with. Columns: start tick, key, duration.
// VGMTrans MERGES a tie into the note before it, so its duration is the span - our note's own
// duration plus the deltas of the ties that follow it - and the comparison below uses that same
// quantity on both sides.
struct VgmTransNote {
  std::int32_t tick;
  std::int32_t key;
  std::int32_t span;
};

const std::vector<VgmTransNote>& vgmTransPreludeTrack5() {
  static const std::vector<VgmTransNote> kRows = {
      {3072, 72, 190}, {3264, 71, 94},  {3360, 74, 94},  {3456, 72, 382}, {3840, 72, 190},
      {4032, 71, 94},  {4128, 74, 94},  {4224, 72, 190}, {4416, 76, 46},  {4464, 74, 46},
      {4512, 72, 46},  {4560, 71, 46},  {4608, 69, 190}, {4800, 67, 94},  {4896, 69, 94},
      {4992, 71, 142}, {5136, 72, 46},  {5184, 74, 94},  {5280, 71, 94},  {5376, 72, 190},
      {5568, 75, 46},  {5616, 74, 46},  {5664, 72, 46},  {5712, 75, 46},  {5760, 74, 142},
      {5904, 75, 46},  {5952, 77, 94},  {6048, 74, 94},
  };
  return kRows;
}

// The stream a listener hears: one entry per note onset, with the span being the note's duration
// plus every tie that follows it (VGMTrans' convention - a tie holds the previous note), and a count
// of the ties merged in, so the span can be checked against the FF4 note EXACTLY rather than within a
// tolerance: the FF4 reference adds `length - 2` per tie while a tie's FF7 delta is the full `length`,
// so each merged tie accounts for exactly two ticks of difference and nothing else may.
struct NoteSpan {
  std::int32_t tick;
  std::int32_t key;
  std::int32_t span;
  int ties;
};

std::vector<NoteSpan> noteSpans(const akseq::codec::akao::Track& track) {
  std::vector<NoteSpan> out;
  for (const Event& event : track.events) {
    if (event.category == Category::Note) {
      out.push_back(NoteSpan{event.tick, event.key, event.duration, 0});
    } else if (event.category == Category::Tie && !out.empty()) {
      out.back().span += event.deltaTime;
      ++out.back().ties;
    }
  }
  return out;
}

// How many FF4 TIE events each FF4 note is extended by, in stream order, taken from the FF4 event
// list rather than from the converted one: the converted stream also contains the ties that SPLIT an
// FF4 length FF7 does not have (144 = 96 + 48), and those are part of the note's own length, not an
// extension of it. Only the FF4 ties account for the two-tick difference the identity checks.
std::vector<int> ff4TiesPerNote(const Ff4Track& track) {
  std::vector<int> ties;
  for (const auto& event : track.events) {
    if (event.opcode > 0xD1) continue;  // a command, not a note / rest / tie
    const int noteIndex = event.opcode / 15;
    if (noteIndex < 12) {
      ties.push_back(0);
    } else if (noteIndex == 13 && !ties.empty()) {
      ++ties.back();
    }
  }
  return ties;
}
constexpr std::int32_t kWindowTicks = 20000;

std::vector<std::uint8_t> loadFile(const std::filesystem::path& path) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return {};
  return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

std::string hex2(unsigned value) {
  char buf[8];
  std::snprintf(buf, sizeof(buf), "%02X", value & 0xFF);
  return buf;
}

std::uint64_t fnvWord(std::uint64_t hash, std::int32_t value) {
  const std::uint32_t word = static_cast<std::uint32_t>(value);
  for (int i = 0; i < 4; ++i) {
    hash ^= (word >> (8 * i)) & 0xFFu;
    hash *= 0x100000001B3ULL;
  }
  return hash;
}

// The canonical note stream: for each track in order, its index, its note count, then every
// (tick, key, duration). Identical in form to gen_expectations.py's note_digest().
std::uint64_t noteDigest(const std::vector<Ff4Track>& tracks) {
  std::uint64_t hash = 0xCBF29CE484222325ULL;
  for (const Ff4Track& track : tracks) {
    hash = fnvWord(hash, static_cast<std::int32_t>(track.index));
    hash = fnvWord(hash, static_cast<std::int32_t>(track.notes.size()));
    for (const auto& note : track.notes) {
      hash = fnvWord(hash, note.tick);
      hash = fnvWord(hash, note.key);
      hash = fnvWord(hash, note.duration);
    }
  }
  return hash;
}

struct Expectation {
  const char* spc;
  int song;
  int tracks;
  std::size_t notes;
  std::uint64_t digest;
  std::vector<int> counts;
  bool ends;
};

const std::vector<Expectation>& expectations() {
  // Generated by scratch/snes-decoder/gen_expectations.py from the bounded walk, with every track's
  // stream validated as a prefix of ff4ref.py's (the ROM-side reference) before being written here.
  static const std::vector<Expectation> kRows = {
      {"01 The Prelude.spc", 21, 8, 873, 0x509A7013998E5AF8ULL, {256, 21, 22, 26, 8, 28, 256, 256}, false},
      {"02 Red Wings.spc", 44, 8, 1129, 0x30B8EEE7D75BBDD5ULL, {81, 111, 79, 131, 131, 229, 341, 26}, false},
      {"03 Kingdom Baron.spc", 20, 7, 502, 0xE05474F0D79AF6FBULL, {84, 14, 90, 82, 74, 74, 84}, false},
      {"04 Theme of Love.spc", 19, 6, 419, 0x1713488D02C2B70CULL, {96, 230, 35, 10, 28, 20}, false},
      {"05 Prologue.spc", 1, 8, 627, 0x44B72A96917475D6ULL, {119, 84, 110, 91, 98, 63, 11, 51}, false},
      {"06 Welcome to Our Town!.spc", 9, 7, 232, 0xDF7DB2CADCB47BBCULL, {62, 27, 68, 20, 17, 19, 19}, false},
      {"07a Main Theme.spc", 13, 8, 1227, 0xBDBA507103E7D1EBULL, {94, 736, 122, 59, 45, 34, 134, 3}, false},
      {"07b Main Theme (Ocean).spc", 13, 8, 1227, 0xBDBA507103E7D1EBULL, {94, 736, 122, 59, 45, 34, 134, 3}, false},
      {"08 Fight 1.spc", 39, 8, 1032, 0x02D02687E3A1C154ULL, {118, 118, 76, 76, 209, 190, 9, 236}, false},
      {"09 Fanfare.spc", 8, 6, 243, 0x91E65FE0AE1CC25EULL, {48, 41, 41, 73, 39, 1}, false},
      {"10 Hello! Big Chocobo!.spc", 48, 4, 106, 0xFCEF0CF9F3AB8086ULL, {41, 22, 22, 21}, false},
      {"11 Chocobo ~ Chocobo.spc", 4, 7, 612, 0xBE44757EEA4D20CBULL, {177, 109, 55, 86, 97, 87, 1}, false},
      {"12 Into the Darkness.spc", 37, 7, 767, 0x164BE34A25DB9759ULL, {61, 312, 102, 75, 68, 53, 96}, false},
      {"13 Fight 2.spc", 26, 8, 1516, 0xFAF329631A7E1866ULL, {115, 117, 135, 169, 338, 222, 404, 16}, false},
      {"14 Ring of Bomb.spc", 29, 8, 309, 0x5C3841326E811ED4ULL, {25, 25, 16, 1, 84, 122, 18, 18}, false},
      {"15 Rydia.spc", 10, 7, 226, 0x4881FBFDADFBECD5ULL, {69, 21, 28, 38, 29, 20, 21}, false},
      {"16 Castle Damcyan.spc", 40, 8, 403, 0x877540AF0748C070ULL, {96, 96, 22, 16, 15, 43, 112, 3}, false},
      {"17 Cry in Sorrow (part 1).spc", 42, 7, 26, 0x0E528D0A2A6A65D0ULL, {11, 4, 1, 1, 1, 5, 3}, true},
      {"17 Cry in Sorrow (part 2).spc", 15, 2, 200, 0x3FB6F258CF66B56BULL, {40, 160}, false},
      {"18a Melody of Lute.spc", 18, 3, 188, 0x62E4B3B31AC6806DULL, {64, 62, 62}, false},
      {"18b Melody of Lute (Night).spc", 18, 3, 188, 0x62E4B3B31AC6806DULL, {64, 62, 62}, false},
      {"19 Mt. Ordeals.spc", 12, 7, 966, 0xF1B6BD0118A73A13ULL, {86, 218, 15, 86, 387, 88, 86}, false},
      {"20 Fabul.spc", 46, 8, 375, 0x099FDA64A0CAD1C6ULL, {37, 37, 12, 139, 24, 78, 24, 24}, false},
      {"21 Run!!!.spc", 35, 8, 285, 0x34B996B23129DEA1ULL, {64, 9, 9, 9, 45, 126, 3, 20}, false},
      {"22 Suspicion.spc", 45, 6, 44, 0x4B33B2AAC1530F4EULL, {2, 20, 2, 2, 16, 2}, false},
      {"23 Golbez, Clad in Dark.spc", 17, 8, 376, 0x6A91A1404EAC9A52ULL, {102, 38, 38, 40, 42, 38, 38, 40}, false},
      {"24 Hey, Cid!.spc", 36, 6, 627, 0xBFAE174F02791243ULL, {71, 74, 112, 80, 80, 210}, false},
      {"25 Mystic Mysidia.spc", 51, 8, 759, 0xEA45CCC818B9C91AULL, {87, 165, 165, 68, 122, 128, 12, 12}, false},
      {"26 Long Way to Go.spc", 2, 5, 107, 0x5E0C05490229123FULL, {68, 12, 12, 12, 3}, false},
      {"27 Palom and Porom.spc", 33, 7, 341, 0xDF03FA3E86BBF37EULL, {104, 47, 4, 4, 41, 51, 90}, false},
      {"28 The Dreadful Fight.spc", 11, 8, 2010, 0xD1C20B4AF60D69B7ULL, {208, 221, 218, 391, 319, 301, 34, 318}, false},
      {"29 The Airship.spc", 24, 8, 576, 0x1B4C9E8542DA903EULL, {32, 34, 33, 96, 120, 44, 41, 176}, false},
      {"30 Toroian Beauty.spc", 50, 7, 558, 0x03647275F9B52086ULL, {264, 65, 57, 45, 77, 47, 3}, false},
      {"31 Samba de Chocobo!.spc", 5, 8, 624, 0x3854B7CBA02C8B67ULL, {91, 6, 97, 97, 32, 115, 9, 177}, false},
      {"32 The Tower of Babel.spc", 23, 8, 1118, 0x4642CC7760975024ULL, {174, 128, 101, 101, 54, 264, 32, 264}, false},
      {"33 Somewhere in the World.spc", 22, 7, 134, 0xA947311CD32628BEULL, {20, 20, 20, 4, 48, 16, 6}, false},
      {"34 Land of Dwarves.spc", 6, 7, 522, 0xE81FA9CE28FD7BDFULL, {96, 83, 84, 48, 26, 84, 101}, false},
      {"35 Giott, the Great King.spc", 32, 6, 279, 0x4B9AE6BD628B60E5ULL, {88, 69, 69, 29, 6, 18}, false},
      {"36 Dancing Calcobrina.spc", 34, 6, 261, 0x9BF0555B64614AB0ULL, {86, 8, 8, 12, 51, 96}, false},
      {"37 Tower of Zot.spc", 25, 8, 735, 0xF2F44015F4E8EE8EULL, {124, 79, 79, 101, 89, 89, 161, 13}, false},
      {"38 Illusionary World.spc", 28, 7, 302, 0x0891FBC89077CDF5ULL, {56, 163, 27, 16, 12, 16, 12}, false},
      {"39 The Big Whale.spc", 14, 7, 824, 0xA713662A53F81B51ULL, {212, 212, 160, 38, 28, 39, 135}, false},
      {"40 Another Moon.spc", 49, 8, 229, 0xB6EA641A84648F59ULL, {38, 14, 11, 1, 160, 2, 2, 1}, false},
      {"41 The Lunarians.spc", 30, 5, 514, 0x1F26DBC40A3BC36BULL, {160, 32, 1, 320, 1}, false},
      {"42 Within the Giant.spc", 27, 8, 1401, 0x49BCB2007B5DB67FULL, {608, 35, 31, 21, 70, 608, 17, 11}, false},
      {"43 The Final Battle.spc", 7, 8, 1897, 0x8EA48C2EAA190854ULL, {216, 199, 154, 154, 448, 367, 18, 341}, false},
      {"44 Epilogue (part 1).spc", 53, 8, 10482, 0xCF6776902760DB42ULL, {1786, 411, 2959, 1218, 2416, 217, 799, 676}, true},
      {"44 Epilogue (part 2).spc", 54, 8, 2556, 0x14B5A3B45D48F65BULL, {288, 395, 230, 151, 196, 549, 148, 599}, true},
      {"44 Epilogue (part 3).spc", 55, 8, 4325, 0xF4F623022909CF15ULL, {372, 600, 496, 520, 1180, 81, 462, 614}, true},
      {"99 Chocobo Forest.spc", 43, 4, 54, 0x2EA387894F3EBABAULL, {13, 6, 23, 12}, false},
      {"99 Dancing Girls.spc", 38, 8, 361, 0x8AA0A4C18030DDABULL, {75, 75, 27, 50, 32, 31, 31, 40}, true},
      {"99 Down the Well.spc", 67, 1, 1, 0x5398EC02DB85CABFULL, {1}, true},
      {"99 Good Night.spc", 16, 6, 33, 0xE2022FC0246EF90DULL, {8, 5, 5, 5, 5, 5}, true},
      {"99 Gysahl's Whistle.spc", 9, 7, 232, 0xDF7DB2CADCB47BBCULL, {62, 27, 68, 20, 17, 19, 19}, false},
      {"99 Hummingway's Tune.spc", 16, 6, 33, 0xE2022FC0246EF90DULL, {8, 5, 5, 5, 5, 5}, true},
      {"99 Join the Party!.spc", 41, 6, 31, 0x3A35821AB61B073DULL, {11, 3, 4, 5, 5, 3}, true},
      {"99 Lunar Subterrane.spc", 52, 8, 1001, 0x78E131F7E1930BDFULL, {81, 111, 79, 26, 101, 199, 303, 101}, false},
      {"99 Serpent Road.spc", 51, 8, 759, 0xEA45CCC818B9C91AULL, {87, 165, 165, 68, 122, 128, 12, 12}, false},
      {"99 Ship Ahoy.spc", 63, 5, 12, 0x24394910B48DFEB1ULL, {3, 3, 2, 2, 2}, true},
      {"99 Surprise.spc", 31, 8, 74, 0xB38541104845D255ULL, {4, 4, 4, 4, 18, 4, 1, 35}, true},
      {"99 The Paladin.spc", 47, 8, 294, 0x0F544FD14FDA6A44ULL, {28, 5, 7, 5, 7, 192, 45, 5}, true},
      {"99 The Porno Magazine!.spc", 3, 6, 64, 0x78ABB1DA5D8F255AULL, {18, 14, 11, 11, 9, 1}, true},
      {"99 Tranquil Beach.spc", 29, 8, 309, 0x5C3841326E811ED4ULL, {25, 25, 16, 1, 84, 122, 18, 18}, false},
  };
  return kRows;
}

// A tiny slice of FF7PSF/instruments.json: program -> name, enough for the name-matching checks.
const std::map<int, std::string>& ff7Names() {
  static const std::map<int, std::string> kNames = {
      {18, "epiano"},  {36, "Rsnare"},  {42, "strings"},   {44, "choir"},  {45, "timpani"},
      {46, "flute"},   {47, "harp"},    {49, "trumpet"},   {52, "piano"},  {55, "Kbass"},
      {64, "kick"},    {65, "crash"},   {66, "snare"},     {74, "organ"},  {82, "maracas"},
  };
  return kNames;
}

// Everything about a converted sequence that must hold for every song.
void checkConversion(const std::string& label, const Ff4Song& song, const Sequence& seq) {
  check(seq.length == 0x10u + seq.size, label + ": length is not 0x10 + size");
  const std::uint32_t eventFirst =
      0x14u + static_cast<std::uint32_t>(seq.tracks.size()) * 2u;
  check(seq.trackBits == ((1u << seq.tracks.size()) - 1u),
        label + ": trackBits does not match the track count");
  check(seq.tracks.size() == song.tracks.size(), label + ": converted track count differs");
  check(seq.length <= 0xFFFFu, label + ": sequence exceeds the FF7 16-bit size field");

  akseq::codec::akao::EncodeReport report{};
  const auto encoded = akseq::codec::akao::encode(seq, &report);
  if (!encoded.ok()) {
    check(false, label + ": encode failed: " + encoded.error.detail);
    return;
  }
  check(report.preservedBytes == 0,
        label + ": encode preserved " + std::to_string(report.preservedBytes) + " byte(s)");
  check(report.ambiguousBytes == 0,
        label + ": encode found " + std::to_string(report.ambiguousBytes) + " ambiguous byte(s)");
  check(report.eventBytes == seq.length - eventFirst,
        label + ": encode does not claim every event-region byte");

  // Offsets tile [eventFirst, length) exactly.
  std::uint32_t cursor = eventFirst;
  for (const auto& track : seq.tracks) {
    if (track.offset != cursor) {
      check(false, label + ": a track does not start where the previous one ended");
      break;
    }
    for (const Event& event : track.events) {
      if (event.offset != cursor) {
        check(false, label + ": events are not contiguous at 0x" + hex2(event.offset & 0xFF));
        break;
      }
      cursor += 1u + event.operandBytes;
    }
  }
  check(cursor == seq.length, label + ": the events do not tile the whole sequence");

  // The encoded bytes must re-decode to the same event list, byte for byte and opcode for opcode.
  const auto back = akseq::codec::akao::decode(encoded.value, 0);
  if (!back.ok()) {
    check(false, label + ": re-decode failed: " + back.error.detail);
    return;
  }
  check(back.value.tracks.size() == seq.tracks.size(), label + ": re-decode track count differs");
  for (std::size_t t = 0; t < seq.tracks.size() && t < back.value.tracks.size(); ++t) {
    const auto& mine = seq.tracks[t].events;
    const auto& theirs = back.value.tracks[t].events;
    if (mine.size() != theirs.size()) {
      check(false, label + ": track " + std::to_string(t + 1) + ": model has " +
                       std::to_string(mine.size()) + " event(s), re-decode has " +
                       std::to_string(theirs.size()));
      continue;
    }
    for (std::size_t k = 0; k < mine.size(); ++k) {
      if (mine[k].offset != theirs[k].offset || mine[k].opcode != theirs[k].opcode) {
        check(false, label + ": track " + std::to_string(t + 1) + ": event " +
                         std::to_string(k) + " differs: model op=0x" + hex2(mine[k].opcode) +
                         " at 0x" + hex2(mine[k].offset & 0xFF) + ", re-decode op=0x" +
                         hex2(theirs[k].opcode) + " at 0x" + hex2(theirs[k].offset & 0xFF));
        break;
      }
    }
  }

  // The timeline: onset for onset, same key in the same order, and now EXACTLY the same tick.
  check(seq.tracks.size() == song.tracks.size(), label + ": track count differs from the FF4 side");
  for (std::size_t t = 0; t < seq.tracks.size() && t < song.tracks.size(); ++t) {
    const std::vector<NoteSpan> spans = noteSpans(seq.tracks[t]);
    const std::vector<int> ff4Ties = ff4TiesPerNote(song.tracks[t]);
    const auto& ff4Notes = song.tracks[t].notes;
    if (spans.size() != ff4Notes.size()) {
      check(false, label + ": track " + std::to_string(t + 1) + ": " +
                       std::to_string(ff4Notes.size()) + " FF4 note(s) but " +
                       std::to_string(spans.size()) + " FF7 note event(s)");
      continue;
    }
    for (std::size_t k = 0; k < spans.size(); ++k) {
      if (spans[k].key != ff4Notes[k].key) {
        check(false, label + ": track " + std::to_string(t + 1) + ": note " + std::to_string(k) +
                         " key " + std::to_string(spans[k].key) + " != FF4 key " +
                         std::to_string(ff4Notes[k].key));
        break;
      }
      const int drift = spans[k].tick - ff4Notes[k].tick;
      const int magnitude = drift < 0 ? -drift : drift;
      if (magnitude > g_maxTimelineDrift) g_maxTimelineDrift = magnitude;
      if (magnitude > kMaxTimelineDrift) {
        check(false, label + ": track " + std::to_string(t + 1) + ": note " + std::to_string(k) +
                         " onset differs by " + std::to_string(magnitude) + " tick(s)");
        break;
      }
      // The span is the note's duration plus its ties, and it must equal the FF4 note's duration plus
      // exactly two ticks per FF4 tie that extended it. That identity holds because every FF7 length
      // split is exact; a wrong split shifts the span by tens of ticks and is caught here.
      const int expectedSpan =
          ff4Notes[k].duration + 2 * (k < ff4Ties.size() ? ff4Ties[k] : 0);
      if (spans[k].span != expectedSpan) {
        check(false, label + ": track " + std::to_string(t + 1) + ": note " + std::to_string(k) +
                         " spans " + std::to_string(spans[k].span) + " tick(s) over " +
                         std::to_string(k < ff4Ties.size() ? ff4Ties[k] : 0) +
                         " FF4 tie(s), but the FF4 note implies " + std::to_string(expectedSpan));
        break;
      }
    }
  }

  // A note may never precede the octave that gives it its pitch class.
  for (std::size_t t = 0; t < seq.tracks.size(); ++t) {
    bool sawOctave = false;
    for (const Event& event : seq.tracks[t].events) {
      if (event.opcode == 0xA5) sawOctave = true;
      if (event.category == Category::Note && !sawOctave) {
        check(false, label + ": track " + std::to_string(t + 1) +
                         " has a note before its first Octave event");
        break;
      }
    }
    check(seq.tracks[t].notesBeforeOctave == 0,
          label + ": track " + std::to_string(t + 1) + " records notes before an Octave event");
  }

  // The FF7 meter pair, which is what lets a tool recognise the sequence as an AKAO driver.
  bool sawSignature = false;
  bool sawMeasure = false;
  if (!seq.tracks.empty()) {
    for (const Event& event : seq.tracks.front().events) {
      if (event.opcode == 0xFD) {
        sawSignature = true;
        check(event.raw[0] == 48 && event.raw[1] == 4,
              label + ": TimeSignature is not 48 ticks per beat / 4 beats per measure");
      }
      if (event.opcode == 0xFE) sawMeasure = true;
    }
  }
  check(sawSignature, label + ": no 0xFD TimeSignature on the first track");
  check(sawMeasure, label + ": no 0xFE Measure on the first track");
}

}  // namespace

int main() {
  std::printf("test_akao_snes: SNES AKAO V1 decoder and FF4 -> FF7 converter\n");

  // ---- THE CARTRIDGE'S OWN NAME (snes_cart_header.h, 2026-11-16) --------------------------------
  //
  // The Song List's GAME row is the SOURCE's own name, and a cartridge's is its internal header title.
  // The user's report: every SNES ROM opened after an FF4 image still showed "Final Fantasy 4", because
  // nothing ever read the other cartridges' names. Synthetic images, so this part needs no fixtures: each
  // carries exactly one valid header window (map-mode byte + a complement/checksum pair summing to 0xFFFF)
  // and the reader must find THAT one - plus the three states that must NOT become a name.
  {
    const auto makeImage = [](std::size_t size, std::size_t headerAt, const char* title,
                              std::uint8_t mapMode) {
      std::vector<std::uint8_t> image(size, 0);
      std::memcpy(image.data() + headerAt, title, std::strlen(title));
      image[headerAt + 0x15] = mapMode;
      // Any pair that sums to 0xFFFF satisfies a real header's checksum/complement rule.
      const std::uint16_t complement = 0x1234;
      const std::uint16_t checksum = static_cast<std::uint16_t>(0xFFFF - complement);
      image[headerAt + 0x1C] = static_cast<std::uint8_t>(complement & 0xFF);
      image[headerAt + 0x1D] = static_cast<std::uint8_t>(complement >> 8);
      image[headerAt + 0x1E] = static_cast<std::uint8_t>(checksum & 0xFF);
      image[headerAt + 0x1F] = static_cast<std::uint8_t>(checksum >> 8);
      return image;
    };
    const auto title = [](const std::vector<std::uint8_t>& image) {
      return akseq::codec::snes::snesCartridgeTitle(image);
    };

    const auto loRom = makeImage(0x80000, 0x7FC0, "TEST LOROM GAME", 0x20);
    check(title(loRom) == "TEST LOROM GAME",
          "a valid LoROM header names the cartridge, got '" + title(loRom) + "'");

    const auto hiRom = makeImage(0x100000, 0xFFC0, "TEST HIROM GAME", 0x21);
    check(title(hiRom) == "TEST HIROM GAME",
          "a valid HiROM header names the cartridge, got '" + title(hiRom) + "'");

    // A 512-byte copier header moves the whole window: this is the image shape `cleanRom` also strips.
    std::vector<std::uint8_t> headered(0x80000 + 512, 0);
    const std::vector<std::uint8_t> inner = makeImage(0x80000, 0x7FC0, "PAD", 0x20);
    std::memcpy(headered.data() + 512, inner.data(), inner.size());
    check(headered.size() % 1024 == 512, "the synthetic copier-headered image has the headered size shape");
    check(title(headered) == "PAD",
          "a 512-byte copier header is skipped before the header is read, got '" + title(headered) + "'");

    check(title(std::vector<std::uint8_t>(0x80000, 0)).empty(),
          "an image whose checksum window does not validate has no name to report");

    const auto padded = makeImage(0x80000, 0x7FC0, "TRIM   ", 0x20);
    check(title(padded) == "TRIM",
          "the name field's space padding is trimmed, got '" + title(padded) + "'");

    // A checksum-valid header can still carry bytes that are not text (a patched image's Shift-JIS or code);
    // printing those as a game's name would be the defect, so the reader answers empty.
    std::vector<std::uint8_t> nonText = makeImage(0x80000, 0x7FC0, "x", 0x20);
    nonText[0x7FC0] = 0x81;
    nonText[0x7FC1] = 0x40;
    check(title(nonText).empty(), "a non-ASCII name field is refused rather than printed as a title");
  }

  const std::filesystem::path spcDir = "I:/music work/spc/ff4";
  const std::filesystem::path romCandidates[] = {
      "I:/Emulators/SNES/ROMs/Final Fantasy IV (Japan).sfc",
      "I:/Emulators/SNES/ROMs/Final Fantasy II (USA).sfc",
      spcDir / "Final Fantasy II (USA).sfc",
  };
  const SnesConvertOptions options{};

  // --- 1. Rejection of things that are not inputs -------------------------------------------------
  {
    const std::vector<std::uint8_t> dummy(1024, 0);
    check(!akseq::codec::snes::probeSnesRom(dummy).valid, "a zero buffer is not a valid ROM");
    check(akseq::codec::snes::listSnesSongs(dummy).empty(), "a zero buffer lists no songs");
    const auto tooSmall = akseq::codec::snes::loadSpc(dummy);
    check(!tooSmall.ok(), "a 1 KiB buffer is not an SPC");
    const std::vector<std::uint8_t> bigButNotSpc(0x20000, 0xAA);
    const auto wrongMagic = akseq::codec::snes::loadSpc(bigButNotSpc);
    check(!wrongMagic.ok(), "a large buffer without the SPC signature is rejected");
  }

  // --- 2. Tempo: FF4 bpm -> FF7 period and back ---------------------------------------------------
  {
    const int tempoBytes[] = {26, 40, 55, 74, 90, 120, 150, 180, 220, 255};
    for (int tempo : tempoBytes) {
      const double bpm = akseq::codec::snes::ff4TempoToBpm(tempo);
      const std::uint16_t period = akseq::codec::snes::ff7PeriodForBpm(bpm);
      const double back = akseq::codec::snes::ff7BpmForPeriod(period);
      const double error = (back > bpm) ? (back - bpm) : (bpm - back);
      check(error / bpm < 0.005,
            "tempo " + std::to_string(tempo) + ": " + std::to_string(bpm) + " bpm round-trips to " +
                std::to_string(back) + " bpm, more than 0.5% away");
    }
    // The brief's own formula is not the inverse of the player's: it would put 120 BPM at period
    // 10416, which the player reads back as 48.4 BPM. Assert the correct period explicitly.
    check(akseq::codec::snes::ff7PeriodForBpm(120.0) == 25800,
          "120 BPM must encode as period 25800, not 10416");
  }

  // --- 3. Every FF4 length is expressed EXACTLY by one or two FF7 lengths -------------------------
  {
    const auto table = akseq::codec::akao::deltaTimeTable();
    const int documented[] = {192, 144, 96, 72, 64, 48, 36, 32, 24, 16, 12, 8, 6, 4, 3};
    int twoPart = 0;
    for (int length : documented) {
      const auto split = akseq::codec::snes::splitFf4NoteLength(length);
      check(split.parts >= 1 && split.parts <= 2,
            "FF4 length " + std::to_string(length) + " split into " + std::to_string(split.parts) +
                " part(s)");
      check(split.totalTicks() == length,
            "FF4 length " + std::to_string(length) + " split into " +
                std::to_string(split.totalTicks()) + " ticks, which is not exact");
      for (int part = 0; part < split.parts; ++part) {
        bool member = false;
        for (std::uint16_t value : table) {
          if (value == split.ticks[part]) member = true;
        }
        check(member, "FF4 length " + std::to_string(length) + " part " +
                          std::to_string(split.ticks[part]) + " is not an FF7 length");
      }
      if (split.parts == 2) ++twoPart;
    }
    // Exactly the four lengths FF7 lacks need two parts: 144, 72, 64 and 36.
    check(twoPart == 4, "expected exactly four FF4 lengths to need two FF7 parts, got " +
                            std::to_string(twoPart));
  }

  // --- 4. Name-based instrument matching ----------------------------------------------------------
  {
    const auto& names = ff7Names();
    check(akseq::codec::snes::closestFf7ProgramForName(names, "strings") == 42, "strings -> 42");
    check(akseq::codec::snes::closestFf7ProgramForName(names, "harp") == 47, "harp -> 47");
    check(akseq::codec::snes::closestFf7ProgramForName(names, "piano") == 52, "piano -> 52");
    check(akseq::codec::snes::closestFf7ProgramForName(names, "timpani") == 45, "timpani -> 45");
    check(akseq::codec::snes::closestFf7ProgramForName(names, "flute") == 46, "flute -> 46");
    check(akseq::codec::snes::closestFf7ProgramForName(names, "trumpet") == 49, "trumpet -> 49");
    check(akseq::codec::snes::closestFf7ProgramForName(names, "organ") == 74, "organ -> 74");
    check(akseq::codec::snes::closestFf7ProgramForName(names, "maracas") == 82, "maracas -> 82");
    check(akseq::codec::snes::closestFf7ProgramForName(names, "kick") == 64, "kick -> 64");
    check(akseq::codec::snes::closestFf7ProgramForName(names, "crash") == 65, "crash -> 65");
    check(akseq::codec::snes::closestFf7ProgramForName(names, "cuica") == -1,
          "an unmatchable name must return -1 rather than a random program");
  }

  // --- 5. The verified ROM index -> title table ---------------------------------------------------
  {
    const std::pair<int, const char*> expected[] = {
        {1, "Prologue"},        {7, "The Final Battle"},  {13, "Main Theme"},
        {18, "Melody of Lute"}, {19, "Theme of Love"},    {20, "Kingdom Baron"},
        {21, "The Prelude"},    {39, "Fight 1"},          {43, "Chocobo Forest"},
        {44, "Red Wings"},      {50, "Toroian Beauty"},   {51, "Mystic Mysidia"},
    };
    for (const auto& row : expected) {
      const std::string title = akseq::codec::snes::defaultTitleForFf4Song(row.first);
      check(title == row.second, "song " + std::to_string(row.first) + " is '" + title +
                                     "', expected '" + row.second + "'");
    }
    for (int index = 0; index < 70; ++index) {
      check(!akseq::codec::snes::defaultTitleForFf4Song(index).empty(),
            "song " + std::to_string(index) + " has no title");
    }
    // Index 0 is the catalog's empty entry: its script is 16 zero bytes and every track pointer is
    // 0x0000, so it must be labelled as empty AND refused by the converter rather than turned into a
    // sequence with no tracks.
    check(akseq::codec::snes::defaultTitleForFf4Song(0) == "Empty / Unused",
          "song 0 is the catalog's empty entry and must say so");
  }

  // --- 6. The SPC snapshots: notes, conversion, round trip ----------------------------------------
  std::size_t spcChecked = 0;
  std::vector<std::uint8_t> preludeSpc;
  for (const Expectation& row : expectations()) {
    const std::filesystem::path path = spcDir / row.spc;
    if (!std::filesystem::exists(path)) {
      ++g_skips;
      continue;
    }
    const std::vector<std::uint8_t> bytes = loadFile(path);
    if (bytes.empty()) {
      ++g_skips;
      continue;
    }
    if (std::string(row.spc) == "01 The Prelude.spc") preludeSpc = bytes;
    ++spcChecked;

    const std::string label = row.spc;
    const auto song = akseq::codec::snes::decodeSpcSong(bytes);
    if (!song.ok()) {
      check(false, label + ": decode failed: " + song.error.detail);
      continue;
    }
    check(song.value.tracks.size() == static_cast<std::size_t>(row.tracks),
          label + ": " + std::to_string(song.value.tracks.size()) + " track(s), expected " +
              std::to_string(row.tracks));
    check(song.value.noteCount == row.notes,
          label + ": " + std::to_string(song.value.noteCount) + " note(s), expected " +
              std::to_string(row.notes));
    check(noteDigest(song.value.tracks) == row.digest,
          label + ": the note stream digest differs from the validated reference");
    for (std::size_t t = 0; t < song.value.tracks.size() && t < row.counts.size(); ++t) {
      check(song.value.tracks[t].notes.size() == static_cast<std::size_t>(row.counts[t]),
            label + ": track " + std::to_string(t + 1) + " has " +
                std::to_string(song.value.tracks[t].notes.size()) + " note(s), expected " +
                std::to_string(row.counts[t]));
    }
    bool allEnded = true;
    for (const Ff4Track& track : song.value.tracks) {
      allEnded = allEnded && track.reachedEnd;
      check(!track.budgetExhausted, label + ": a track exhausted the event budget");
      check(track.reachedEnd || track.loopsForever,
            label + ": a track neither reached F1 nor recorded a loop point (desync)");
      for (const auto& event : track.events) {
        check(event.address >= 0x2000, label + ": an event address is below the song header");
        check(static_cast<std::size_t>(event.address) < 0x10000,
              label + ": an event address left ARAM");
      }
    }
    check(allEnded == row.ends, label + ": the 'every track ends' flag differs from the reference");

    // The converter, and the whole battery that must hold for its output.
    const auto seq = akseq::codec::snes::decodeSpcToFf7(bytes, options);
    if (!seq.ok()) {
      check(false, label + ": conversion failed: " + seq.error.detail);
      continue;
    }
    checkConversion(label, song.value, seq.value);

    // Every dropped or folded command is reported, so nothing is lost silently.
    check(!seq.value.diagnostics.empty(), label + ": the conversion produced no diagnostics");
    {
      // Commands that produce no FF7 event of their own. If the song contains one, the conversion
      // must say so by name and count in Sequence::diagnostics - silence here is a defect, not a
      // cosmetic gap, because it is the only record that the music lost something.
      const int mustBeReported[] = {0xD3, 0xDA, 0xDC, 0xDE, 0xE1, 0xE2, 0xE3, 0xE4, 0xE5, 0xE6,
                                    0xE0, 0xF0, 0xF4, 0xF5};
      for (int opcode : mustBeReported) {
        if (song.value.commandCounts.count(opcode) == 0) continue;
        const std::string prefix = "FF4 " + hex2(static_cast<unsigned>(opcode));
        bool reported = false;
        for (const std::string& line : seq.value.diagnostics) {
          if (line.rfind(prefix, 0) == 0) reported = true;
        }
        check(reported, label + ": command 0x" + hex2(static_cast<unsigned>(opcode)) +
                            " occurs " +
                            std::to_string(song.value.commandCounts.at(opcode)) +
                            " time(s) but is not reported in diagnostics");
      }
    }
  }

  if (spcChecked == 0) {
    std::printf("  *** SPC CHECKS SKIPPED: no snapshot found under %s ***\n", spcDir.string().c_str());
    std::printf("  *** This run did NOT validate the note stream. A skip is not a pass. ***\n");
  } else {
    std::printf("  SPC snapshots checked: %zu of %zu\n", spcChecked, expectations().size());
  }

  // --- 7. The four songs docs/24 section 6 names, note for note ------------------------------------
  if (!preludeSpc.empty()) {
    const auto prelude = akseq::codec::snes::decodeSpcSong(preludeSpc);
    if (prelude.ok() && prelude.value.tracks.size() == 8) {
      // docs/24 section 6: "track 0 begins 36 38 40 43 48 50 52 55 60 62 64 67" and
      // "track 1 begins 60 62 60 59 62 60 64 62 60 59", both matched against an independent MIDI
      // conversion. The arpeggio is eight ticks apart in tracks 6 and 7 (layers offset by 8 and 16).
      const int arpeggio[] = {36, 38, 40, 43, 48, 50, 52, 55, 60, 62, 64, 67};
      const auto& tr0 = prelude.value.tracks[0].notes;
      check(tr0.size() == 256, "Prelude track 1 has 256 notes");
      for (std::size_t i = 0; i < 12 && i < tr0.size(); ++i) {
        check(tr0[i].key == arpeggio[i],
              "Prelude track 1 note " + std::to_string(i) + " key " + std::to_string(tr0[i].key) +
                  " != " + std::to_string(arpeggio[i]));
        check(tr0[i].tick == static_cast<std::int32_t>(i) * 12,
              "Prelude track 1 note " + std::to_string(i) + " is not 12 ticks after the previous");
      }
      const int upper[] = {60, 62, 60, 59, 62, 60, 64, 62, 60, 59};
      const auto& tr1 = prelude.value.tracks[1].notes;
      for (std::size_t i = 0; i < 10 && i < tr1.size(); ++i) {
        check(tr1[i].key == upper[i],
              "Prelude track 2 note " + std::to_string(i) + " key " + std::to_string(tr1[i].key) +
                  " != " + std::to_string(upper[i]));
      }
      const auto& tr6 = prelude.value.tracks[6].notes;
      const auto& tr7 = prelude.value.tracks[7].notes;
      check(!tr6.empty() && tr6[0].tick == 8, "Prelude track 7 starts 8 ticks in");
      check(!tr7.empty() && tr7[0].tick == 16, "Prelude track 8 starts 16 ticks in");
      check(!tr6.empty() && tr6[0].key == 36, "Prelude track 7 starts on the same C");
      check(!tr7.empty() && tr7[0].key == 36, "Prelude track 8 starts on the same C");

      // TRACK 5 (our index 5, ARAM $227C), pinned note for note against VGMTrans. This is the track
      // the task-7 defect was found on: the FF4 stream contains two 144-tick notes ($22AC and $22B8,
      // durIndex 1) which FF7 cannot express as one length, and the old nearest-with-a-remainder
      // mapping turned the 48-tick note after the first of them into a three-tick note and left every
      // later onset three ticks late. Every row below is (onset, key, span) with the span including
      // the ties that hold the note, which is VGMTrans' own convention.
      const auto preludeSeq = akseq::codec::snes::decodeSpcToFf7(preludeSpc, options);
      if (preludeSeq.ok() && preludeSeq.value.tracks.size() == 8) {
        const std::vector<NoteSpan> ours = noteSpans(preludeSeq.value.tracks[5]);
        const auto& theirs = vgmTransPreludeTrack5();
        check(ours.size() == theirs.size(),
              "Prelude track 6: " + std::to_string(ours.size()) + " note(s), VGMTrans has " +
                  std::to_string(theirs.size()));
        for (std::size_t k = 0; k < ours.size() && k < theirs.size(); ++k) {
          check(ours[k].tick == theirs[k].tick && ours[k].key == theirs[k].key &&
                    ours[k].span == theirs[k].span,
                "Prelude track 6 note " + std::to_string(k) + ": ours (tick " +
                    std::to_string(ours[k].tick) + ", key " + std::to_string(ours[k].key) +
                    ", span " + std::to_string(ours[k].span) + "), VGMTrans (tick " +
                    std::to_string(theirs[k].tick) + ", key " + std::to_string(theirs[k].key) +
                    ", span " + std::to_string(theirs[k].span) + ")");
        }
      } else {
        check(false, "the Prelude did not convert to eight tracks for the track-6 pin");
      }
      // The tempo: FF4 D2 00 00 5A = 90 -> 97.66 BPM -> period 20996 under the player's own formula.
      const double bpm = akseq::codec::snes::ff4TempoToBpm(90);
      const std::uint16_t period = akseq::codec::snes::ff7PeriodForBpm(bpm);
      check(period == 20996, "the Prelude's FF4 tempo 90 is period 20996, got " +
                                 std::to_string(period));
    } else {
      check(false, "the Prelude did not decode to eight tracks");
    }
  }

  // --- 8. The ROM path: the same notes, and the same bytes, as the SPC path ------------------------
  //
  // EVERY candidate ROM present is probed, not just the first. The one-ROM version of this test is
  // exactly why `probeSnesRom` could reject the FF2 USA image ("FINAL FANTASY II", Roman numerals)
  // while the suite stayed green: it only ever loaded the Japan ROM. The USA ROM is the one this
  // machine's snapshot set was decoded from, so a rejection there breaks the whole import path.
  std::vector<std::uint8_t> romBytes;
  std::filesystem::path romPath;
  int romsSeen = 0;
  for (const auto& candidate : romCandidates) {
    if (!std::filesystem::exists(candidate)) continue;
    const std::vector<std::uint8_t> bytes = loadFile(candidate);
    if (bytes.empty()) continue;
    ++romsSeen;
    const auto info = akseq::codec::snes::probeSnesRom(bytes);
    const std::string label = candidate.filename().string();
    std::printf("  ROM: %-34s title '%s' crc %08X -> %s\n", label.c_str(), info.title.c_str(),
                info.crc32, info.valid ? "accepted" : "REJECTED");
    check(info.valid, label + " is identified as FF4/FF2 (title '" + info.title + "')");
    check(info.title.size() == 21, label + ": the title is the 21 raw bytes at 0x7FC0");
    check(info.songCount == 70, label + ": the song catalog measures 70 usable songs");
    check(info.sampleCount == 22, label + ": the BRR pointer table enumerates 22 instruments");
    const auto songs = akseq::codec::snes::listSnesSongs(bytes);
    check(songs.size() == 70, label + ": listSnesSongs returns 70 entries");
    for (const auto& song : songs) {
      check(song.length > 0, label + ": song " + std::to_string(song.index) + " has no length");
      check(!song.title.empty(),
            label + ": song " + std::to_string(song.index) + " has no title");
    }
    // The Roman-numeral title specifically: this is the case that regressed.
    if (info.title.find("FANTASY II") != std::string::npos) {
      check(info.valid, label + ": the Roman-numeral title 'FINAL FANTASY II' must be accepted");
      check(info.crc32 == 0x65D0A825, label + ": measured CRC-32 for this image");
    }
    if (info.title.find("FANTASY 4") != std::string::npos) {
      check(info.crc32 == 0x21027C5D, label + ": measured CRC-32 for this image");
    }
    if (romBytes.empty()) {
      romBytes = bytes;
      romPath = candidate;
    }
  }
  check(romsSeen > 0 || romCandidates[0].empty(), "at least one ROM candidate was probed");
  if (romsSeen < 2) {
    std::printf("  NOTE: only %d ROM image(s) present; the both-ROM regression check needs two.\n",
                romsSeen);
  }

  // ---- THE DRIVER IS THE IDENTITY, NOT THE GAME'S NAME OR ITS CRC --------------------------------
  //
  // The probe used to accept an image only when its title read FINAL FANTASY 4/IV/2/II or its CRC-32 was
  // one of four numbers. Both halves are GAME IDENTITY, and this check is the refutation of both at once:
  // it renames the image AND (because a CRC covers the whole image) changes its CRC, then requires the
  // probe to accept it anyway, on the strength of the V1 driver's own VCmdExec fingerprint plus a song
  // catalog that resolves. If the old gate were still in place, this image would be REJECTED.
  if (!romBytes.empty()) {
    auto renamed = romBytes;
    // The title sits at 0x7FC0 of the image AFTER `cleanRom` strips a 512-byte copier header, so the raw
    // offset depends on whether this candidate carried one.
    const std::size_t titleAt = (renamed.size() % 1024 == 512) ? 0x7FC0 + 512 : 0x7FC0;
    const char* replacement = "NOT FINAL FANTASY 4";
    if (titleAt + 21 <= renamed.size()) {
      for (std::size_t i = 0; i < 21; ++i) renamed[titleAt + i] = ' ';
      std::memcpy(renamed.data() + titleAt, replacement, std::strlen(replacement));
      const auto renamedInfo = akseq::codec::snes::probeSnesRom(renamed);
      std::printf("  renamed image: title '%s' crc %08X -> %s\n", renamedInfo.title.c_str(),
                  renamedInfo.crc32, renamedInfo.valid ? "accepted" : "REJECTED");
      check(renamedInfo.valid,
            "a renamed FF4 image is accepted, because the DRIVER is the identity, not the title or CRC");
      check(renamedInfo.songCount == 70, "and its song catalog still measures 70");
      check(akseq::codec::snes::listSnesSongs(renamed).size() == 70,
            "and the renamed image still lists all 70 songs");
    }
  }

  if (romBytes.empty()) {
    std::printf("  *** ROM CHECKS SKIPPED: no FF4 ROM found ***\n");
  } else {
    const auto songs = akseq::codec::snes::listSnesSongs(romBytes);

    // Song 0 is the empty catalog entry: 16 zero bytes, all eight track pointers 0x0000. It must be
    // REFUSED rather than converted into a sequence with no tracks - an empty sequence would fail
    // encode() later, and a caller cannot tell the two apart from a note count alone.
    {
      const auto empty = akseq::codec::snes::decodeSnesSongToFf7(romBytes, 0, options);
      check(!empty.ok(), "the empty catalog entry (song 0) must not convert");
      if (!empty.ok()) {
        check(empty.error.code == akseq::base::Code::NoSequence,
              "the empty catalog entry fails with NoSequence, not " +
                  std::string(akseq::base::codeName(empty.error.code)));
      }
    }

    for (const Expectation& row : expectations()) {
      if (row.song != 21 && row.song != 1 && row.song != 7 && row.song != 39) continue;
      // THE ECHO POLICY IS HELD CONSTANT ACROSS THE TWO PATHS, deliberately. An .spc carries the DSP
      // registers and a ROM does not, so `decodeSpcToFf7` can take the song's own echo delay from EDL
      // ($7D) while the ROM path has only the default - and that delay selects the REVERB PRESET, which
      // is written into the sequence HEADER (`seq.reverbType`, bytes 0x08-0x09) and so IS part of the
      // bytes compared below. With the policy on, an .spc whose EDL differed from the default would
      // carry a different header type than the ROM path for a reason that is not a defect. The 0xEA
      // reverb DEPTH is not affected either way: it is `round(volume * 10240 / 127)`, a function of the
      // FF4 echo volume alone.
      SnesConvertOptions crossPath{};
      crossPath.deriveReverbFromEcho = false;
      const auto romSeq = akseq::codec::snes::decodeSnesSongToFf7(romBytes, row.song, crossPath);
      if (!romSeq.ok()) {
        check(false, std::string("ROM song ") + std::to_string(row.song) +
                         ": conversion failed: " + romSeq.error.detail);
        continue;
      }
      const std::filesystem::path spcPath = spcDir / row.spc;
      if (!std::filesystem::exists(spcPath)) continue;
      // The snapshot does not carry the per-song sample manifest (docs/24 section 4), so the SPC
      // path only produces the same instrument programs as the ROM path when the caller supplies
      // it. A caller that does not gets the raw FF4 operand and a diagnostic saying so.
      SnesConvertOptions spcOptions = crossPath;
      spcOptions.songId = static_cast<std::uint16_t>(row.song);  // the ROM path writes the index
      // THE SLOT-POSITIONAL MANIFEST, because `songSampleIds` is indexed by the `0xDB 0x40+k` operand
      // while `sampleIds` has the zeros removed (docs/17 17.9.63). On this ROM no song has a gap before a
      // used slot, so the two agree here; the contract is what is being honoured, not a live fix.
      for (const auto& entry : songs) {
        if (entry.index == row.song) spcOptions.songSampleIds = entry.sampleSlots;
      }
      check(!spcOptions.songSampleIds.empty(),
            std::string("ROM song ") + std::to_string(row.song) + ": no sample manifest");
      const auto spcSeq = akseq::codec::snes::decodeSpcToFf7(loadFile(spcPath), spcOptions);
      if (!spcSeq.ok()) {
        check(false, std::string(row.spc) + ": SPC conversion failed");
        continue;
      }
      check(romSeq.value.noteCount == row.notes,
            std::string("ROM song ") + std::to_string(row.song) + ": " +
                std::to_string(romSeq.value.noteCount) + " note(s), expected " +
                std::to_string(row.notes));
      const auto romEncoded = akseq::codec::akao::encode(romSeq.value);
      const auto spcEncoded = akseq::codec::akao::encode(spcSeq.value);
      check(romEncoded.ok() && spcEncoded.ok(),
            std::string("ROM song ") + std::to_string(row.song) + ": encode failed");
      if (romEncoded.ok() && spcEncoded.ok()) {
        check(romEncoded.value == spcEncoded.value,
              std::string("ROM song ") + std::to_string(row.song) +
                  ": the ROM and SPC paths encode to different bytes");
      }
    }
  }

  // --- 9. The VGMTrans cross-check ---------------------------------------------------------------
  //
  // The defect this task exists for was found by comparing against VGMTrans' own per-track note
  // export, so the comparison is part of the suite now. The CSVs are produced by
  //     scratch\vgmtrans-recon\build-cli\src\ui\cli\Release\vgmtrans-cli.exe -o <outdir> "<song>.spc"
  // and are read from scratch/ when present; the Prelude's track 5 is pinned by constants above so
  // the regression is caught even without them.
  //
  // COMPARISON RULE. Our stream must be a PREFIX of VGMTrans' for every track: same onset tick, same
  // key, same span (our note duration plus the deltas of the ties that follow it, which is VGMTrans'
  // own merge convention). VGMTrans unrolls an infinite loop one extra iteration in the arpeggio
  // tracks (512 notes where we emit 256), so its stream can be LONGER; it must never differ, and ours
  // must never be the longer one.
  //
  // That "one extra iteration" is VGMTrans' own loop expansion, NOT the converter's: the converted
  // FF7 stream now closes the track's infinite FF4 loop with `0xC9` operand 1 - ONE pass, the song as
  // written - because operand 0 means 256 passes there and made a 2-minute Prelude 3h15m long (see
  // tests/ff4_import.cpp section [3]). The FF4 side of this file is unaffected: it never expands.
  {
    std::printf("  \n");
    const std::filesystem::path csvDirs[] = {"scratch/vgmtrans-recon/out",
                                             "../scratch/vgmtrans-recon/out"};
    const char* const kSongs[] = {"The Prelude", "Red Wings", "Fight 1"};
    int songsCompared = 0;
    for (const char* songName : kSongs) {
      std::filesystem::path csvPath;
      for (const auto& dir : csvDirs) {
        const std::filesystem::path candidate = dir / (std::string(songName) + ".notes.csv");
        if (std::filesystem::exists(candidate)) {
          csvPath = candidate;
          break;
        }
      }
      if (csvPath.empty()) continue;

      std::filesystem::path spcPath;
      std::error_code ec;
      for (const auto& entry : std::filesystem::directory_iterator(spcDir, ec)) {
        const std::string name = entry.path().filename().string();
        if (name.find(songName) != std::string::npos && name.size() > 4 &&
            name.compare(name.size() - 4, 4, ".spc") == 0) {
          spcPath = entry.path();
          break;
        }
      }
      if (spcPath.empty()) continue;

      std::map<int, std::vector<VgmTransNote>> byTrack;
      {
        std::ifstream in(csvPath);
        std::string line;
        std::getline(in, line);  // header: track,index,start_tick,end_tick,duration_ticks,...
        while (std::getline(in, line)) {
          std::vector<std::string> fields;
          std::string field;
          for (char c : line) {
            if (c == ',') {
              fields.push_back(field);
              field.clear();
            } else {
              field.push_back(c);
            }
          }
          fields.push_back(field);
          if (fields.size() < 7) continue;
          byTrack[std::stoi(fields[0])].push_back(VgmTransNote{
              std::stoi(fields[2]), std::stoi(fields[6]), std::stoi(fields[4])});
        }
      }
      if (byTrack.empty()) continue;

      const std::vector<std::uint8_t> bytes = loadFile(spcPath);
      const auto song = akseq::codec::snes::decodeSpcSong(bytes);
      const auto seq = akseq::codec::snes::decodeSpcToFf7(bytes, options);
      if (!song.ok() || !seq.ok()) {
        check(false, std::string(songName) + ": decode failed for the VGMTrans comparison");
        continue;
      }
      ++songsCompared;
      std::printf("  VGMTrans %s (%s)\n", songName, spcPath.filename().string().c_str());
      for (std::size_t t = 0; t < seq.value.tracks.size() && t < song.value.tracks.size(); ++t) {
        const int ff4Index = song.value.tracks[t].index;
        const auto found = byTrack.find(ff4Index);
        if (found == byTrack.end()) {
          check(false, std::string(songName) + " track " + std::to_string(ff4Index) +
                           ": VGMTrans exported no notes for it");
          continue;
        }
        const auto& theirs = found->second;
        const std::vector<NoteSpan> ours = noteSpans(seq.value.tracks[t]);
        check(ours.size() <= theirs.size(),
              std::string(songName) + " track " + std::to_string(ff4Index) + ": we emit " +
                  std::to_string(ours.size()) + " note(s) where VGMTrans has " +
                  std::to_string(theirs.size()));
        std::printf("    track %d: ours %zu, vgmtrans %zu%s\n", ff4Index, ours.size(), theirs.size(),
                    theirs.size() > ours.size() ? " (VGMTrans unrolls one extra loop iteration)" : "");
        const std::size_t common = std::min(ours.size(), theirs.size());
        for (std::size_t k = 0; k < common; ++k) {
          if (ours[k].tick != theirs[k].tick || ours[k].key != theirs[k].key ||
              ours[k].span != theirs[k].span) {
            check(false, std::string(songName) + " track " + std::to_string(ff4Index) + ": note " +
                             std::to_string(k) + " is (tick " + std::to_string(ours[k].tick) +
                             ", key " + std::to_string(ours[k].key) + ", span " +
                             std::to_string(ours[k].span) + ") and VGMTrans has (tick " +
                             std::to_string(theirs[k].tick) + ", key " +
                             std::to_string(theirs[k].key) + ", span " +
                             std::to_string(theirs[k].span) + ")");
            break;
          }
        }
      }
    }
    if (songsCompared == 0) {
      std::printf("  *** VGMTrans CSV CHECKS SKIPPED: no export found under "
                  "scratch/vgmtrans-recon/out ***\n");
      std::printf("  *** The Prelude track 5 pin still ran; the other songs did not. ***\n");
    } else {
      std::printf("  VGMTrans songs compared note for note: %d\n", songsCompared);
    }
  }

  std::printf("  max timeline drift observed: %d tick(s) (bound %d)\n", g_maxTimelineDrift,
              kMaxTimelineDrift);
  std::printf("checks: %d passed, %d failed, %d file(s) skipped\n", g_checks - g_failures,
              g_failures, g_skips);
  if (spcChecked == 0) {
    // "A skipped test is never a pass": with no snapshot present the acceptance check - the note
    // stream against the validated reference - could not run at all, so this exits with its own
    // code rather than reporting success for having verified nothing.
    std::printf("  RESULT: NOT RUN (exit 3): the FF4 .spc set is absent.\n");
    return 3;
  }
  if (g_skips != 0) {
    std::printf("  NOTE: %d snapshot(s) were absent and skipped; the rest were validated.\n",
                g_skips);
  }
  return g_failures == 0 ? 0 : 1;
}
