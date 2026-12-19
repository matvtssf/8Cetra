// Akao Sequencer — the Xenogears SMD/WDS input driver's tests.
//
// Three layers, in the order a regression would break them:
//
//   1. FIXTURE-FREE: a synthetic SMD+WDS image built in memory. It pins the container assumptions, the
//      little-endian header, the dispatch widths, the note encoding, the loop pair (C8/CA), the WDS
//      record/ADSR composition, the program bake and the effect-op emission without needing a fixture.
//   2. CORPUS: all 46 XGPSX PSFs decode, and their note/track totals match the docs/118 §8 census
//      (71,956 notes, 892 tracks; the named songs pin the per-file numbers). Skipped with exit 3 when
//      the fixture directory is absent, like the other fixture-backed suites.
//   3. LAWS: the measured conversions docs/118 §7/§11 asserts as constants (tempo 1.2236·operand,
//      volume→A3, velocity→A8, pan→AA, bend baked into keys, ADSR field re-encode), plus a render so
//      "the converted model makes sound" is measured and not assumed.
#include "akseq/codec/smd/smd_import.h"

#include "akseq/codec/akao/akao_effect_map.h"  // kFf7TempoDivisor
#include "akseq/config/driver.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/player.h"
#include "akseq/psf/psf_file.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using akseq::codec::akao::Category;
using akseq::codec::smd::XgImport;
using akseq::codec::smd::XgImportOptions;

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL %s\n", what.c_str());
  }
}

void put16(std::vector<std::uint8_t>& image, std::size_t at, std::uint16_t value) {
  image[at] = static_cast<std::uint8_t>(value & 0xFF);
  image[at + 1] = static_cast<std::uint8_t>(value >> 8);
}

void put32(std::vector<std::uint8_t>& image, std::size_t at, std::uint32_t value) {
  for (int i = 0; i < 4; ++i) image[at + static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(value >> (8 * i));
}

// A minimal flattened text image at 0x80010000: one SMD bank at text 0xF0000 and one real WDS bank at
// text 0x170000 (plus the driver's own template header at 0x40940, which the importer must ignore).
//
// FOUR tracks and a THREE-record percussion kit. The kit is what pins the driver's kit law: the runtime
// table is indexed by the record's own first byte (the MIDI note the drum answers to), and a percussion
// note's KEY selects it — NOT its status/velocity byte, and never the record's POSITION in the table
// (docs/118 §6.3; the note-on at 0x8003CC84 indexes `runtime_table + key*4`). The three records point at
// three DIFFERENT programs (bank 7 instrument 0/1/2) so a positional or velocity-keyed lookup cannot
// produce the expected four-note art/keys sequence below.
std::vector<std::uint8_t> syntheticImage() {
  constexpr std::size_t kText = 0x180000;
  std::vector<std::uint8_t> image(kText, 0);
  constexpr std::size_t kSmd = 0xF0000;
  constexpr std::size_t kWds = 0x170000;
  constexpr std::size_t kTemplate = 0x40940;
  // The driver template: bank 251 with one empty record and a 0x30-byte zero sample section.
  const char* wds = "wds ";
  std::memcpy(image.data() + kTemplate, wds, 4);
  put32(image, kTemplate + 0x08, 0x40);
  put32(image, kTemplate + 0x10, 0x40);
  put32(image, kTemplate + 0x14, 0x30);
  put32(image, kTemplate + 0x18, 0x40);
  put32(image, kTemplate + 0x1C, 0);
  put32(image, kTemplate + 0x20, 251);
  put32(image, kTemplate + 0x28, 0x12000);

  // ---- the SMD bank: 4 tracks + a 3-record percussion kit. Track 0: conductor (tempo 0x44, 4/4) then
  // end. Track 1: loop point, one note, rest, end. Track 2: the OCTAVE-IN-REPEAT regression. Track 3: the
  // PERCUSSION regression (0xAE on; keys 48/50/52 select kit records, key 51 has none). ----
  const std::size_t headerBytes = 0x22 + 4 * 2;  // pointer table for 4 tracks
  const std::size_t titlePtr = headerBytes + 2;
  const char* title = "test";
  const std::size_t titleBytes = 5;
  const std::size_t percPtr = titlePtr + titleBytes;
  const std::size_t kitBytes = 3 * 5;
  const std::size_t track0 = percPtr + kitBytes;
  const std::uint8_t track0Bytes[] = {0xA0, 0x44, 0x97, 0x04, 0x04, 0xE0, 0x80, 0x90};
  const std::size_t track1 = track0 + sizeof(track0Bytes);
  const std::uint8_t track1Bytes[] = {
      0x91,              // loop point
      0x94, 0x04,        // octave 4
      0x64, 0x00, 0x0C,  // note: velocity 100, data 0 -> key 48, duration table[0]=0, explicit 12
      0x80, 0x0C,        // rest 12
      // THE VOLUME LANE: E0 39 sets channel volume 39; E2 16-frame slide to 36; F8 16-frame ramp 10 -> 20.
      // The note's velocity (A8) stays 100: these map to tick-stepped 0xA3 Volume events, never 0xA9.
      0xE0, 0x27,
      0xE2, 0x10, 0x24,
      0x80, 0x20,        // rest 32: lets the E2 slide finish before the next volume event
      0xF8, 0x0A, 0x10, 0x14,
      0x80, 0x20,        // rest 32: lets the F8 ramp finish
      0x90,              // end (infinite loop because 0x91 was set)
  };
  // THE DRIVER'S LOOP RECORD SAVES THE OCTAVE BASE, so a `0x95 OCTUP` inside a counted repeat must be
  // undone on every loop-back: the three body passes all produce the SAME key, and the post-loop note
  // keeps the octave the last pass left (the driver's exit path does not restore it). A walker that
  // carries the octave across repeats produces 48, 60, 72 and 84 here — the user's "octaves either
  // progressively get higher or lower" bug — so this fixture is the regression test for it.
  const std::size_t track2 = track1 + sizeof(track1Bytes);
  const std::uint8_t track2Bytes[] = {
      0x98, 0x03,        // repeat the body 3 times
      0x95,              // octave UP inside the body (must be undone by the repeat)
      0x64, 0x00, 0x0C,  // note: octave 4 -> key 48, duration 12
      0x99,              // repeat end
      0x64, 0x00, 0x0C,  // post-loop note: octave 4 in force -> key 48
      0x90,              // end
  };
  // THE PERCUSSION TRACK. The kit's records are notes 48/50/52 (below) with different programs; the four
  // notes' velocities are deliberately unrelated to the kit notes (100/60/127/50) so a status-byte lookup
  // selects nothing a key lookup selects. Data byte d -> key = octave*12 + d/19: d = 0/38/76 give 48/50/52,
  // d = 57 gives 51 (no record: the driver reads the zeroed slot = bank program 0, pitch key 0, pan 0).
  const std::size_t track3 = track2 + sizeof(track2Bytes);
  const std::uint8_t track3Bytes[] = {
      0x94, 0x04,        // octave 4
      0xAE,              // percussion mode on
      0x64, 0x00, 0x0C,  // velocity 100, key 48 -> record 0 (bank 7 program 1, pitch 60, vol 74)
      0x3C, 0x26, 0x0C,  // velocity 60,  key 50 -> record 1 (bank 7 program 2, pitch 60, vol 64)
      0x7F, 0x4C, 0x0C,  // velocity 127, key 52 -> record 2 (bank 7 program 1, pitch 57, vol 50)
      0x32, 0x39, 0x0C,  // velocity 50,  key 51 -> NO record (zeroed slot: program 0, pan 0)
      0x90,              // end
  };
  const std::size_t length = track3 + sizeof(track3Bytes);
  std::memcpy(image.data() + kSmd, "smds", 4);
  put16(image, kSmd + 0x04, 0x1234);
  put16(image, kSmd + 0x08, static_cast<std::uint16_t>(length));
  put16(image, kSmd + 0x0A, 0);
  put16(image, kSmd + 0x0C, 0x0101);
  put16(image, kSmd + 0x10, 0);
  put16(image, kSmd + 0x12, 0x0102);
  image[kSmd + 0x14] = 4;  // tracks
  image[kSmd + 0x15] = 3;  // percussion record count
  put16(image, kSmd + 0x16, 7);  // associated bank id
  put16(image, kSmd + 0x1E, static_cast<std::uint16_t>(titlePtr));
  put16(image, kSmd + 0x20, static_cast<std::uint16_t>(percPtr));
  put16(image, kSmd + 0x22, static_cast<std::uint16_t>(track0));
  put16(image, kSmd + 0x24, static_cast<std::uint16_t>(track1));
  put16(image, kSmd + 0x26, static_cast<std::uint16_t>(track2));
  put16(image, kSmd + 0x28, static_cast<std::uint16_t>(track3));
  // Title sits after the pointer table (two pad bytes first, as the real files do).
  std::memcpy(image.data() + kSmd + titlePtr, title, titleBytes);
  // The percussion kit: [note, instrument, pitch key, level byte (unread), pan]. Record order is NOT note
  // order, which is exactly the shape the driver's table-indexed loader allows (docs/118 §6.3).
  const std::uint8_t kitBytesArr[] = {
      48, 1, 60, 120, 74,  // record 0: note 48 -> bank 7 program 1
      50, 2, 60, 120, 64,  // record 1: note 50 -> bank 7 program 2
      52, 1, 57, 120, 50,  // record 2: note 52 -> bank 7 program 1, written pitch 57
  };
  std::memcpy(image.data() + kSmd + percPtr, kitBytesArr, sizeof(kitBytesArr));
  std::memcpy(image.data() + kSmd + track0, track0Bytes, sizeof(track0Bytes));
  std::memcpy(image.data() + kSmd + track1, track1Bytes, sizeof(track1Bytes));
  std::memcpy(image.data() + kSmd + track2, track2Bytes, sizeof(track2Bytes));
  std::memcpy(image.data() + kSmd + track3, track3Bytes, sizeof(track3Bytes));

  // ---- the WDS bank: id 7, last instrument 2, three 16-byte records, three 0x30-byte sample bodies.
  // Three instruments (not one) so the kit's three records resolve to distinct model programs, which is
  // what makes the percussion regression able to fail on a positional/velocity-keyed lookup. ----
  std::memcpy(image.data() + kWds, wds, 4);
  put32(image, kWds + 0x08, 0x60);
  put32(image, kWds + 0x10, 0x60);
  put32(image, kWds + 0x14, 0x90);
  put32(image, kWds + 0x18, 0x60);
  put32(image, kWds + 0x1C, 2);
  put32(image, kWds + 0x20, 7);
  put32(image, kWds + 0x28, 0x18000);
  // Instrument 0 (the original record, measured ADSR pinned below).
  std::size_t rec = kWds + 0x30;
  put32(image, rec + 0x00, 0);       // ptBody -> body at 0x60
  put16(image, rec + 0x04, 2);       // ptLoop -> byte 16 (the second block)
  image[rec + 0x06] = 0x80;          // fine tune
  image[rec + 0x07] = 0xF8;          // semitone -8 -> unity key 68
  put32(image, rec + 0x08, 0x0A7FFF00u);  // Ar 0, Dr 15, Sl 15, Sr 127, Rr 10
  put16(image, rec + 0x0C, 0x0731);       // Am 1, Sm 3, Rm 7
  image[rec + 0x0E] = 0x7F;
  image[rec + 0x0F] = 0x00;
  // Instrument 1 (ptBody 6 -> body at 0x90) and instrument 2 (ptBody 12 -> body at 0xC0).
  for (std::size_t i = 1; i <= 2; ++i) {
    rec = kWds + 0x30 + i * 0x10;
    put32(image, rec + 0x00, static_cast<std::uint32_t>(6 * i));
    put16(image, rec + 0x04, 2);
    put32(image, rec + 0x08, 0x0A7FFF00u);
    put16(image, rec + 0x0C, 0x0731);
    image[rec + 0x0E] = 0x7F;
    image[rec + 0x0F] = 0x00;
  }
  // Sample bodies: 16 zero marker bytes, then two ADPCM blocks; block 1 sets LOOP START (0x04).
  for (std::size_t i = 0; i < 3; ++i) {
    const std::size_t body = kWds + 0x60 + i * 0x30;
    image[body + 16 + 1] = 0x04;
    image[body + 32 + 1] = 0x03;
  }
  return image;
}

// The model's tempo word -> BPM (docs/77 §2's FF7 law), for the measured-law assertion.
double bpmOfWord(std::uint16_t word) {
  return static_cast<double>(word) / akseq::codec::akao::kFf7TempoDivisor;
}

const akseq::codec::akao::Event* firstEvent(const akseq::codec::akao::Sequence& seq, std::uint8_t opcode) {
  for (const auto& track : seq.tracks) {
    for (const auto& event : track.events) {
      if (event.opcode == opcode) return &event;
    }
  }
  return nullptr;
}

int countEvents(const akseq::codec::akao::Sequence& seq, std::uint8_t opcode) {
  int count = 0;
  for (const auto& track : seq.tracks) {
    for (const auto& event : track.events) {
      if (event.opcode == opcode) ++count;
    }
  }
  return count;
}

// THE CORPUS KEY DIGEST. The round's Python walk implements the driver's octave save/restore (it is the
// reference that produced the corpus census); this is the same FNV-1a 64 over every note key in track
// order, so a walker that drifts the octave inside a repeat cannot pass the corpus check again. The
// expected constant was produced by `scratch/smdwds/scan_octave_repeat_bug.py`.
std::uint64_t noteKeyDigest(const akseq::codec::akao::Sequence& seq) {
  std::uint64_t hash = 0xCBF29CE484222325ull;
  for (const auto& track : seq.tracks) {
    for (const auto& event : track.events) {
      if (event.category != Category::Note) continue;
      const int key = event.key;
      hash ^= static_cast<std::uint64_t>(key & 0xFF);
      hash *= 0x100000001B3ull;
      hash ^= static_cast<std::uint64_t>((key >> 8) & 0xFF);
      hash *= 0x100000001B3ull;
    }
  }
  return hash;
}

int countNotes(const akseq::codec::akao::Sequence& seq) {
  int count = 0;
  for (const auto& track : seq.tracks) {
    for (const auto& event : track.events) {
      if (event.category == Category::Note) ++count;
    }
  }
  return count;
}

void fixtureFree() {
  std::printf("== fixture-free synthetic image ==\n");
  const auto image = syntheticImage();
  constexpr std::uint32_t kLoadVma = 0x80010000;
  check(akseq::codec::smd::looksLikeXgImage(image, kLoadVma), "detection accepts the synthetic SMD/WDS image");
  check(akseq::codec::smd::xgGameId(image, kLoadVma) == "xgpsx", "the game id is xgpsx");
  check(akseq::codec::smd::xgInternalTitle(image, kLoadVma) == "test", "the internal SMD title is read");
  check(!akseq::codec::smd::looksLikeXgImage(std::span<const std::uint8_t>(), kLoadVma),
        "detection rejects an empty image");
  {
    // A template-only image must NOT be claimed: this is the bank-251 trap docs/118 §5 records.
    std::vector<std::uint8_t> templateOnly = image;
    for (std::size_t i = 0x170000; i < templateOnly.size(); ++i) templateOnly[i] = 0;
    check(!akseq::codec::smd::looksLikeXgImage(templateOnly, kLoadVma),
          "detection rejects a WDS template without a real song bank");
  }
  XgImportOptions options;
  auto imported = akseq::codec::smd::importXg(image, kLoadVma, options);
  check(imported.ok(), "the synthetic image imports");
  if (!imported.ok()) return;
  const XgImport& song = imported.value;
  check(song.stats.sourceTracks == 4, "four source tracks");
  check(song.sequence.tracks.size() == 4, "four model tracks");
  check(countNotes(song.sequence) == 9,
        "nine notes (one looper, three repeated, one post-loop, four percussion)");
  check(song.stats.loops == 1, "one infinite loop pair");
  check(song.sequence.reverbType == akseq::codec::psx::kPsxAkaoDefaultReverbType,
        "the synthetic image has no preset block, so the model takes the AKAO default template");
  {
    const auto profile = akseq::codec::smd::xgReverbProfile(image);
    check(!profile.found, "the preset probe reports no match for the synthetic image");
  }
  check(song.hasBank && song.bank.articulations.size() == 3,
        "three synthesised articulations (the song program plus the kit's two instruments)");
  check(song.samples.size() == 3 && song.samples.front().bytes == 0x30,
        "the three sample bodies are copied");
  check(song.samples.front().loops && song.samples.front().loopOffset == 16,
        "ptLoop is an 8-byte-unit offset from the sample start");
  check(song.samples.front().unityKey == 68 && song.samples.front().adsr1 == 0x00FF &&
            song.samples.front().adsr2 == 0x5FEA,
        "the WDS ADSR words compose exactly as the driver packs them");
  for (const auto& articulation : song.bank.articulations) {
    check(articulation.adsrFields[4] == 6 && articulation.adsrFields[7] == 0,
          "key-off forces ADSR2 release Rr=6 linear on every articulation (0x8003EB5C)");
  }
  // The measured tempo law: BPM = 1.2236 * operand; the model stores word = BPM * 214.998204.
  const akseq::codec::akao::Event* tempo = firstEvent(song.sequence, 0xE8);
  check(tempo != nullptr, "the tempo command became 0xE8");
  if (tempo != nullptr) {
    check(std::abs(bpmOfWord(static_cast<std::uint16_t>(tempo->operand)) - 1.21923 * 0x44) < 0.05,
          "the tempo word follows the oracle-measured 1.21923*operand BPM law (C=45212.5)");
  }
  const akseq::codec::akao::Event* loop = firstEvent(song.sequence, 0xC8);
  check(loop != nullptr, "the loop start is a 0xC8");
  check(countEvents(song.sequence, 0xCA) == 1, "the loop end is a 0xCA");
  check(countEvents(song.sequence, 0xA0) == 4, "all four tracks end with 0xA0");
  {
    // E0 0x80 is 128 (signed high halfword negative) -> silence, not a clamp to 127.
    bool zeroed = false;
    for (const auto& event : song.sequence.tracks[0].events) {
      if (event.opcode == 0xA3 && event.operand == 0) zeroed = true;
    }
    check(zeroed, "volume operand >= 0x80 becomes silence (0xA3 0), not 127");
  }

  // ---- the octave-in-repeat regression: all three body passes and the post-loop note are key 48 ----
  {
    std::vector<int> octaveKeys;
    for (const auto& event : song.sequence.tracks[2].events) {
      if (event.category == Category::Note) octaveKeys.push_back(event.key);
    }
    check(octaveKeys.size() == 4, "the repeat body's three passes and the post-loop note are modelled");
    check(octaveKeys == std::vector<int>({48, 48, 48, 48}),
          "0x95 inside a counted repeat is undone on every loop-back (no progressive octave drift)");
  }
  // The note's velocity is baked as A8 and the key as a note event (octave 4 + data 0).
  const akseq::codec::akao::Event* expression = firstEvent(song.sequence, 0xA8);
  check(expression != nullptr && expression->operand == 100, "velocity 100 becomes an A8 expression");
  {
    // Volume slides/ramps must stay on the Volume lane: E2 16 frames 39->36 and F8 16 frames 10->20
    // become A3 steps ending at 36 and 20, with the track's A8 still 100 and no ExpressionFade.
    bool has39 = false, has36 = false, has20 = false;
    int expressionsOnTrack1 = 0;
    for (const auto& event : song.sequence.tracks[1].events) {
      if (event.opcode == 0xA3) {
        has39 = has39 || event.operand == 39;
        has36 = has36 || event.operand == 36;
        has20 = has20 || event.operand == 20;
      }
      if (event.opcode == 0xA8) ++expressionsOnTrack1;
    }
    check(has39 && has36 && has20, "channel volume slide/ramp emit A3 steps on the Volume lane");
    check(expressionsOnTrack1 == 1 && countEvents(song.sequence, 0xA9) == 0,
          "a volume slide/ramp does not become an ExpressionFade or change the note velocity");
  }
  {
    const akseq::codec::akao::Event* note = nullptr;
    for (const auto& event : song.sequence.tracks[1].events) {
      if (event.category == Category::Note) note = &event;
    }
    check(note != nullptr && note->key == 48, "the melodic note key is octave*12 + data/19");
  }

  // ---- THE PERCUSSION KIT: KEYED BY NOTE, NOT BY POSITION OR VELOCITY --------------------------------
  // The driver loads the 5-byte records into a runtime table indexed by the record's own note byte and the
  // percussion note-on reads `table + key*4` (0x8003CC84). The kit here is [48->instr 1, 50->instr 2,
  // 52->instr 1], and the track plays keys 48/50/52 plus one key (51) with no record. The velocities
  // (100/60/127/50) deliberately equal neither the note numbers nor the record positions: the shipped
  // bug (`min(velocity, count-1)`) would select the LAST record for all four notes — one program, written
  // pitch 57 on every hit — so these pins fail on that build.
  {
    const std::vector<akseq::codec::akao::SourceDrumRecord>& kit = song.sourceInstruments.drums;
    check(song.sourceInstruments.hasDrumKit, "the synthetic kit is exposed in the source instrument set");
    check(kit.size() == 3, "the three kit records are exposed");
    if (kit.size() == 3) {
      check(kit[0].key == 48 && kit[1].key == 50 && kit[2].key == 52,
            "SourceDrumRecord.key is the record's NOTE byte, not its table position");
      check(kit[0].relUnity == 60 && kit[1].relUnity == 60 && kit[2].relUnity == 57,
            "the kit's written pitch bytes are carried per record");
      check(kit[0].attenuation == 0 && kit[1].attenuation == 0 && kit[2].attenuation == 0,
            "the driver never reads record+3, so there is no per-record attenuation");
      check(kit[0].panReverb == 74 && kit[1].panReverb == 64 && kit[2].panReverb == 50,
            "record+4 is the per-record pan the driver writes to T+0x74");
      // Program order: the looper's (7, 0) is art 0; the kit's instruments add (7, 1) = art 1 and
      // (7, 2) = art 2. Records 0 and 2 share instrument 1.
      check(kit[0].art == 1 && kit[1].art == 2 && kit[2].art == 1,
            "each kit record's art is the model program of its (bank, program) pair");
    }
    // Distinct model programs the MATCHED kit records select: (7,1) and (7,2) = 2, not 1.
    check(song.stats.percussionNotes == 4, "all four percussion-mode notes are counted");
    check(song.stats.percussionUnmatched == 1, "the key with no kit record is counted, not folded onto one");
    check(song.stats.percussionPrograms == 2, "the matched kit records select two distinct programs");
    check(song.stats.programs == 3, "the model program map holds the song program and the kit's two");
    std::vector<int> drumKeys;
    std::vector<int> drumExpressions;
    std::vector<int> drumPans;
    int drumProgramChanges = 0;
    for (const auto& event : song.sequence.tracks[3].events) {
      if (event.category == Category::Note) drumKeys.push_back(event.key);
      if (event.opcode == 0xA8) drumExpressions.push_back(event.operand);
      if (event.opcode == 0xAA) drumPans.push_back(event.operand);
      if (event.opcode == 0xA1) ++drumProgramChanges;
    }
    check(drumKeys == std::vector<int>({60, 60, 57, 0}),
          "a matched drum note plays its record's pitch byte; the unrecorded key uses the zeroed slot's 0");
    check(drumExpressions == std::vector<int>({100, 60, 127, 50}),
          "a drum note keeps its status-byte velocity; record+4 is pan, not velocity");
    check(drumPans == std::vector<int>({74, 64, 50, 0}),
          "each drum hit writes record+4 as pan; the unrecorded key uses the zeroed slot's pan 0");
    check(drumProgramChanges == 4,
          "A1 switches 1 -> 2 -> 1 -> 0 (the unrecorded key selects bank program 0)");
  }
}

struct CorpusCase {
  const char* file;
  int tracks;
  int notes;
};

const CorpusCase kCorpus[] = {
    {"103 Bonds of Sea and Fire.psf", 21, 1038},
    {"104 My Village is Number One.psf", 21, 3088},
    {"115a Leftovers from the Dreams of the Strong.psf", 22, 5067},
    {"119 Stage of Death.psf", 21, 2974},
    {"209 Flight.psf", 21, 4922},
    {"901 Nature.psf", 9, 162},
    {"903 Sewer.psf", 17, 319},
    {"904 Strong Wind.psf", 11, 10},
};

void corpus() {
  const fs::path dir = AKSEQ_XGPSX_DIR;
  if (!fs::exists(dir)) {
    std::printf("SKIP corpus: %s is absent\n", dir.string().c_str());
    std::exit(3);
  }
  std::printf("== corpus: %s ==\n", dir.string().c_str());
  int files = 0;
  int totalNotes = 0;
  int totalTracks = 0;
  int silentBanks = 0;
  int percussionSongs = 0;
  int totalDrumRecords = 0;
  int totalPercussionNotes = 0;
  int totalPercussionUnmatched = 0;
  int totalPercussionPrograms = 0;
  std::vector<int> corpusWalkKeys;
  std::vector<fs::path> filesToCheck;
  for (const fs::directory_entry& entry : fs::directory_iterator(dir)) {
    if (entry.path().extension() == ".psf") filesToCheck.push_back(entry.path());
  }
  std::sort(filesToCheck.begin(), filesToCheck.end());  // the digest is order-sensitive
  for (const fs::path& file : filesToCheck) {
    auto chain = akseq::psf::loadChain(file);
    check(chain.ok(), "chain resolves: " + file.filename().string());
    if (!chain.ok()) continue;
    auto program = akseq::psf::flatten(chain.value);
    check(program.ok(), "flatten: " + file.filename().string());
    if (!program.ok()) continue;
    ++files;
    check(akseq::codec::smd::looksLikeXgImage(program.value.image, program.value.loadVma),
          "detection accepts " + file.filename().string());
    auto imported = akseq::codec::smd::importXg(program.value.image, program.value.loadVma);
    check(imported.ok(), "import: " + file.filename().string());
    if (!imported.ok()) continue;
    const XgImport& song = imported.value;
    check(song.sequence.reverbType == 3,
          "the driver-wide preset maps to AKAO Studio Large (type 3): " + file.filename().string());
    {
      // THE WALK ITSELF, not the converted model: the octave state is a walk property, and the model's
      // keys are changed by the percussion bake and transposition.
      const std::vector<int> keys =
          akseq::codec::smd::xgSourceNoteKeys(program.value.image, program.value.loadVma);
      corpusWalkKeys.insert(corpusWalkKeys.end(), keys.begin(), keys.end());
    }
    totalNotes += countNotes(song.sequence);
    totalTracks += static_cast<int>(song.sequence.tracks.size());
    if (song.bank.articulations.empty()) ++silentBanks;
    totalPercussionNotes += song.stats.percussionNotes;
    totalPercussionUnmatched += song.stats.percussionUnmatched;
    totalPercussionPrograms += song.stats.percussionPrograms;
    if (song.sourceInstruments.hasDrumKit) {
      ++percussionSongs;
      totalDrumRecords += static_cast<int>(song.sourceInstruments.drums.size());
    }
    if (song.sequence.tracks.empty()) check(false, "tracks exist: " + file.filename().string());
  }
  check(files == 46, "46 files decoded");
  check(totalNotes == 71956, "census total: 71,956 notes");
  check(totalTracks == 892, "census total: 892 tracks");
  check(silentBanks == 0, "no song has an empty synthesized bank");
  // THE PERCUSSION CENSUS, and the user report it answers (2026-11-13: "drums are not playing ...
  // #6 bank 38 program 10 is playing for all the drums"). Before the fix the importer read the
  // status/velocity byte as an ORDINAL into the kit, so every hit in every song clamped onto that song's
  // LAST record. The measured totals below are the shipping importer's after the fix (the kit-index law
  // is exactly the driver's `runtime_table + key*4`).
  check(percussionSongs == 23, "23 corpus songs carry a non-empty percussion kit");
  check(totalDrumRecords == 147, "the corpus kit census is 147 five-byte records (docs/118 §6.3)");
  check(totalPercussionNotes == 19425, "census total: 19,425 percussion-mode notes");
  check(totalPercussionUnmatched == 2,
        "exactly two percussion notes have no kit record (one each in 108a/108b)");
  check(totalPercussionPrograms > 0, "the kits select baked programs, not silence");
  std::printf("  percussion: %d song(s), %d record(s), %d note(s), %d unmatched, %d program use(s)\n",
              percussionSongs, totalDrumRecords, totalPercussionNotes, totalPercussionUnmatched,
              totalPercussionPrograms);
  // THE OCTAVE-IN-REPEAT REGRESSION, across the whole corpus. 38 of the 46 songs step the octave inside
  // a counted repeat, so a walker that carries the octave across repeats changes thousands of note keys;
  // this digest is the driver-faithful key sequence (octave saved at 0x98, restored on every 0x99
  // loop-back) and is what `scratch/smdwds/scan_octave_repeat_bug.py` emits from the round's reference
  // walk.
  check(corpusWalkKeys.size() == static_cast<std::size_t>(totalNotes),
        "the digest input is exactly the corpus note count");
  {
    std::uint64_t digest = 0xCBF29CE484222325ull;
    for (const int key : corpusWalkKeys) {
      digest ^= static_cast<std::uint64_t>(key & 0xFF);
      digest *= 0x100000001B3ull;
      digest ^= static_cast<std::uint64_t>((key >> 8) & 0xFF);
      digest *= 0x100000001B3ull;
    }
    constexpr std::uint64_t kDriverFaithfulDigest = 0x5383B6155B6071DAull;
    check(digest == kDriverFaithfulDigest,
          "the corpus note-key digest is the driver-faithful one (no octave drift across repeats)");
  }
  for (const CorpusCase& expected : kCorpus) {
    auto chain = akseq::psf::loadChain(dir / expected.file);
    if (!chain.ok()) {
      check(false, std::string("named song chain: ") + expected.file);
      continue;
    }
    auto program = akseq::psf::flatten(chain.value);
    auto imported = akseq::codec::smd::importXg(program.value.image, program.value.loadVma);
    check(imported.ok(), std::string("named song imports: ") + expected.file);
    if (!imported.ok()) continue;
    check(static_cast<int>(imported.value.sequence.tracks.size()) == expected.tracks,
          std::string("track count: ") + expected.file);
    check(countNotes(imported.value.sequence) == expected.notes,
          std::string("note count: ") + expected.file);
  }

  // ---- THE PERCUSSION REGRESSION ON THE REAL SONGS (user report, 2026-11-13) --------------------------
  // "It sounds like drums are not playing ... #6 bank 38 program 10 is playing for all the drums". The
  // shipped bug read the status/velocity byte as an ORDINAL into the kit; XGPSX/119's kit is notes
  // 50/52/53/55 -> bank 38 instruments 7/9/6/10, so every one of its 749 drum notes sounded bank 38
  // program 10 (the kit's last record) instead of the four the kit names. The per-song numbers below were
  // measured through the shipping importer after the fix.
  {
    struct DrumCase {
      const char* file;
      int percussionNotes;
      int percussionUnmatched;
      int percussionPrograms;
      int programs;  // -1 = not pinned for this song
    };
    const DrumCase kDrumCases[] = {
        {"119 Stage of Death.psf", 749, 0, 4, 11},
        {"104 My Village is Number One.psf", 931, 0, 6, -1},
        {"209 Flight.psf", 1373, 0, 4, -1},
        {"125 The Blue Traveler.psf", 1459, 0, 5, -1},
        {"216 Awakening.psf", 2307, 0, 9, -1},
        {"108a Forest of the Black Moon.psf", 382, 1, 3, -1},
        {"108b Forest of the Black Moon (No Ambience).psf", 382, 1, 3, -1},
    };
    for (const DrumCase& expected : kDrumCases) {
      auto chain = akseq::psf::loadChain(dir / expected.file);
      check(chain.ok(), std::string("drum case chain: ") + expected.file);
      if (!chain.ok()) continue;
      auto program = akseq::psf::flatten(chain.value);
      auto imported = akseq::codec::smd::importXg(program.value.image, program.value.loadVma);
      check(imported.ok(), std::string("drum case imports: ") + expected.file);
      if (!imported.ok()) continue;
      const XgImport& song = imported.value;
      const std::string name = expected.file;
      check(song.stats.percussionNotes == expected.percussionNotes,
            "percussion note count: " + name);
      check(song.stats.percussionUnmatched == expected.percussionUnmatched,
            "percussion notes with no kit record: " + name);
      check(song.stats.percussionPrograms == expected.percussionPrograms,
            "distinct kit-record programs (not one for every drum): " + name);
      if (expected.programs >= 0) {
        check(song.stats.programs == expected.programs, "model program count: " + name);
      }
    }
    // 119's kit in full: the record note bytes, and the (bank 38, program) row each record resolves to.
    // The model programs are named "bank <id> program <n>" by the WSD bank builder, so this is a pinned
    // identity rather than an index that a program-order change could silently renumber.
    auto chain = akseq::psf::loadChain(dir / "119 Stage of Death.psf");
    if (chain.ok()) {
      auto program = akseq::psf::flatten(chain.value);
      auto imported = akseq::codec::smd::importXg(program.value.image, program.value.loadVma);
      if (imported.ok()) {
        const XgImport& song = imported.value;
        check(song.stats.programs == 11 && song.stats.samples == 11 &&
                  song.stats.sampleBytes == 149008,
              "119's synthesized bank is the measured 11-program / 149,008-byte bank");
        const auto& kit = song.sourceInstruments.drums;
        check(kit.size() == 4, "119's source instrument set exposes its four kit records");
        if (kit.size() == 4) {
          check(kit[0].key == 50 && kit[1].key == 52 && kit[2].key == 53 && kit[3].key == 55,
                "119's kit keys are the records' note bytes (50/52/53/55), not table positions");
          const char* const expectedRows[4] = {"bank 38 program 7", "bank 38 program 9",
                                               "bank 38 program 6", "bank 38 program 10"};
          const std::vector<std::string>& names = song.bank.articulationNames;
          bool rowsAgree = true;
          for (std::size_t i = 0; i < 4; ++i) {
            if (kit[i].art < 0 || static_cast<std::size_t>(kit[i].art) >= names.size() ||
                names[static_cast<std::size_t>(kit[i].art)] != expectedRows[i]) {
              rowsAgree = false;
            }
          }
          check(rowsAgree, "119's four kit records resolve to bank 38 programs 7/9/6/10");
          check(kit[0].relUnity == 60 && kit[1].relUnity == 60 && kit[2].relUnity == 60 &&
                    kit[3].relUnity == 60,
                "119's per-record written pitch bytes are carried");
          check(kit[0].attenuation == 0 && kit[1].attenuation == 0 && kit[2].attenuation == 0 &&
                    kit[3].attenuation == 0,
                "119's kit records carry no per-record attenuation (record+3 is unread)");
        }
        // The report line the fix adds: the old import could not name a kit selection at all.
        std::string diagnostics;
        for (const std::string& line : song.stats.diagnostics) diagnostics += line + "\n";
        check(diagnostics.find("keyed by note [50->7, 52->9, 53->6, 55->10]") != std::string::npos,
              "119's report names the kit keyed by note");
        check(diagnostics.find("749 note(s) selected 4 distinct baked program(s)") != std::string::npos,
              "119's report says its 749 drum notes selected four programs");
      }
    }
  }

  // ---- 216 Awakening: the driver's shared-bank fallback (0xFE 00 -> shared bank 38) ---------------
  {
    auto chain = akseq::psf::loadChain(dir / "216 Awakening.psf");
    if (chain.ok()) {
      auto program = akseq::psf::flatten(chain.value);
      if (program.ok()) {
        auto imported = akseq::codec::smd::importXg(program.value.image, program.value.loadVma);
        check(imported.ok(), "216 Awakening imports");
        if (imported.ok()) {
          const XgImport& song = imported.value;
          int art68prog2 = -1, art68prog15 = -1, artSquare = -1;
          for (std::size_t i = 0; i < song.bank.articulationNames.size(); ++i) {
            const std::string& name = song.bank.articulationNames[i];
            if (name == "bank 68 program 2") art68prog2 = static_cast<int>(i);
            if (name == "bank 68 program 15") art68prog15 = static_cast<int>(i);
            if (name == "bank 251 program 0") artSquare = static_cast<int>(i);
          }
          check(artSquare >= 0,
                "216's FE 00 AC 02 resolves to the resident 50%-duty square wave (bank 251 prog 0 == retail bank 0 prog 2)");
          check(art68prog15 >= 0 && artSquare >= 0 && art68prog2 >= 0 &&
                    song.bank.articulations[static_cast<std::size_t>(artSquare)].spuStart !=
                        song.bank.articulations[static_cast<std::size_t>(art68prog15)].spuStart &&
                    song.bank.articulations[static_cast<std::size_t>(artSquare)].spuStart !=
                        song.bank.articulations[static_cast<std::size_t>(art68prog2)].spuStart &&
                    song.bank.articulations[static_cast<std::size_t>(artSquare)].unityKey == 80,
                "square wave has its own sample (not bank 68 prog 2 or prog 15) and unityKey 80");
          if (artSquare >= 0) {
            const auto sqIdx = static_cast<std::size_t>(artSquare);
            // With unityKey=80, fine=238 (~+93 cents), even key 95 is well below 0x3FFF (10287).
            const auto p95Clamp = song.bank.pitchFor(95, sqIdx, 44100, false, false, false);
            const auto p95Wrap = song.bank.pitchFor(95, sqIdx, 44100, false, false, true);
            check(p95Clamp == p95Wrap && p95Wrap < 0x3FFF,
                  "216 track 13 key 95 plays cleanly below 0x3FFF on the square wave (no wrap)");
          }
          int artAtSwitch = -1;
          int keySlideTranspose = -1;
          int keySlideLength = -1;
          int keySlideDelta = 0;
          bool keySlideReset = false;
          for (const auto& event : song.sequence.tracks[13].events) {
            if (event.opcode == 0xA1 && event.tick == 5856) artAtSwitch = event.operand;
            if (event.tick == 5856 && event.opcode == 0xC0) {
              keySlideTranspose = static_cast<std::int8_t>(event.raw[0]);
            }
            if (event.tick == 5856 && event.opcode == 0xA4) {
              keySlideLength = event.raw[0];
              keySlideDelta = static_cast<std::int8_t>(event.raw[1]);
            }
            if (event.tick == 6240 && event.opcode == 0xC0 && event.raw[0] == 0) {
              keySlideReset = true;
            }
          }
          check(artAtSwitch == artSquare,
                "track 13's measure-31 switch selects the square wave (sample changes)");
          // The source's `D6 02` at 5856 is SLIDETOKEY: every note in the fast line starts at the
          // previous source key and glides to the new key over 2 ticks (oracle PITCH key53 -> key40).
          // The first note is key 40 after source key 53, so the model offset is +13 (key 53).
          check(keySlideTranspose == 13 && keySlideLength == 2 && keySlideDelta == -13,
                "D6 02 becomes a 13-semitone, 2-tick glide from source key 53 to key 40");
          check(keySlideReset,
                "D6 00 at 6240 clears the per-note transpose so later notes do not inherit it");
          for (const auto& articulation : song.bank.articulations) {
            check(articulation.adsrFields[4] == 6 && articulation.adsrFields[7] == 0,
                  "216 keeps every articulation's key-off release at Rr=6 linear");
          }
          bool tempoFound = false;
          for (const auto& event : song.sequence.tracks[0].events) {
            if (event.opcode == 0xE8) {
              tempoFound = true;
              check(std::abs(bpmOfWord(static_cast<std::uint16_t>(event.operand)) - 168.254) < 0.05,
                    "216's tempo word is the oracle-measured 168.254 BPM");
            }
          }
          check(tempoFound, "216 carries its tempo event");
          // Model track 7 (UI track 8, bank 68 program 12) executes `EC 18 3A 00 EB 48` (PanLfo
          // before PanLfoDepth). Previously `0xBD` was emitted as 0 and `0xEB` never emitted depth.
          int panLfoRate = 0;
          int panLfoForm = 0;
          int panLfoDepth = 0;
          int panLfoFade = 0;
          for (const auto& event : song.sequence.tracks[7].events) {
            if (event.opcode == 0xBC && event.raw.size() >= 2) {
              panLfoRate = event.raw[0];
              panLfoForm = event.raw[1];
            }
            if (event.opcode == 0xBD && !event.raw.empty()) {
              panLfoDepth = event.raw[0];
              if (event.raw.size() >= 2) panLfoFade = event.raw[1];
            }
          }
          check(panLfoRate == 3 && panLfoForm == 7 && panLfoDepth == 116 && panLfoFade == 142,
                "216 model track 7 (UI track 8, bank 68 program 12) pan LFO emits sine form 7, rate 3, depth 116, fade 1.42s");
        }
      }
    }
  }

  // ---- laws on a real song (103): every measured family must leave model events ----
  auto chain = akseq::psf::loadChain(dir / "103 Bonds of Sea and Fire.psf");
  auto program = akseq::psf::flatten(chain.value);
  auto imported = akseq::codec::smd::importXg(program.value.image, program.value.loadVma);
  if (imported.ok()) {
    const XgImport& song = imported.value;
    check(song.sequence.reverbType == 3, "103's reverb is Studio Large (AKAO type 3)");
    // THE LOOP ON THE MEASURE HEADER (and Markers tab): the SMD 0x91..0x90 loop is published as the
    // Loop Start / Loop End marker pair at the model's C8/CA ticks, the same contract the SNES readers
    // and the MIDI importer use. Without it Xenogears showed the loop only as `#loop` in the row blocks.
    int loopStartMarkerTick = -1;
    int loopEndMarkerTick = -1;
    for (const auto& marker : song.sequence.markers) {
      if (marker.name == "Loop Start") loopStartMarkerTick = marker.tick;
      if (marker.name == "Loop End") loopEndMarkerTick = marker.tick;
    }
    bool hasLoopStartEvent = false;
    bool hasLoopEndEvent = false;
    for (const auto& track : song.sequence.tracks) {
      for (const auto& event : track.events) {
        if (event.opcode == 0xC8 && event.tick == loopStartMarkerTick) hasLoopStartEvent = true;
        if (event.opcode == 0xCA && event.tick == loopEndMarkerTick) hasLoopEndEvent = true;
      }
    }
    check(loopStartMarkerTick >= 0 && loopEndMarkerTick > loopStartMarkerTick &&
              hasLoopStartEvent && hasLoopEndEvent,
          "103 publishes its loop as Loop Start / Loop End markers at the C8/CA ticks");
    {
      const auto profile = akseq::codec::smd::xgReverbProfile(program.value.image);
      check(profile.found && profile.presetName == "Studio Large",
            "103's preset block is identified as the standard Studio Large preset");
      check(profile.akaoType == 3, "and it maps to AKAO template 3");
    }
    std::printf("  laws 103: vol=%d pan=%d adsr=%d reverb=%d bend=%d vibrato=%d programs=%d\n",
                song.stats.volumeEvents, song.stats.panEvents, song.stats.adsrEvents,
                song.stats.reverbEvents, song.stats.pitchBends, song.stats.vibratoCommands,
                song.stats.programSwitches);
    check(song.stats.volumeEvents > 0 && countEvents(song.sequence, 0xA3) > 0, "volume -> 0xA3");
    check(song.stats.panEvents > 0 && countEvents(song.sequence, 0xAA) > 0, "pan -> 0xAA");
    check(song.stats.adsrEvents > 0, "ADSR overrides are carried");
    check(song.stats.reverbEvents > 0 && countEvents(song.sequence, 0xC2) > 0, "reverb send -> 0xC2");
    check(song.stats.programSwitches > 0 && countEvents(song.sequence, 0xA1) > 0,
          "program changes are baked as 0xA1");
    check(song.stats.notes == 1038, "the exercised song's note count");
#ifndef AKSEQ_NO_CHIP
    akseq::play::PlayerOptions renderOptions;
    renderOptions.sampleRate = 44100;
    renderOptions.bank = std::make_shared<const akseq::play::AkaoBank>(song.bank);
    renderOptions.playbackSeconds = 2.0;
    renderOptions.loop = false;
    akseq::play::Player player(song.sequence, renderOptions);
    std::vector<std::int16_t> stereo(static_cast<std::size_t>(44100) * 2 * 2, 0);
    player.render(stereo.data(), 44100 * 2 / 2);
    std::int32_t peak = 0;
    for (const auto sample : stereo) peak = std::max(peak, std::abs(static_cast<std::int32_t>(sample)));
    std::printf("  render 103 peak=%d\n", peak);
    check(peak > 100, "the converted model renders sound (2 s, peak > 100)");
#endif
  }

  // ---- FFT: the SAME engine's `dwds` bank variant (two named songs, the user's test scope) ----------
  //
  // The sequence side is the XG grammar unchanged; only the sample bank differs (dwds: byte-offset
  // ptBody/ptLoop, six per-byte ADSR fields). These two files pin that the variant is detected as
  // "fftpsx" (not Xenogears) and that the bank is built with samples and programs.
  const fs::path fftDir = dir.parent_path() / "FFTPSX";
  if (fs::exists(fftDir)) {
    struct FftCase {
      const char* file;
      int tracks;
      int notes;
    };
    // Counts measured by this import on 2026-11-30 (one pass, finite repeats unrolled):
    // 105 578 notes / 21 tracks, 128 2931 notes / 17 tracks.
    const FftCase fftCases[] = {{"105 Character Making.psf", 21, 578},
                                {"128 Decisive Battle.psf", 17, 2931}};
    std::printf("== FFT dwds variant: %s ==\n", fftDir.string().c_str());
    for (const FftCase& fftCase : fftCases) {
      const std::string name = fftCase.file;
      auto fftChain = akseq::psf::loadChain(fftDir / fftCase.file);
      check(fftChain.ok(), "FFT chain resolves: " + name);
      if (!fftChain.ok()) continue;
      auto fftProgram = akseq::psf::flatten(fftChain.value);
      check(fftProgram.ok(), "FFT flatten: " + name);
      if (!fftProgram.ok()) continue;
      check(akseq::codec::smd::smdGameId(fftProgram.value.image, fftProgram.value.loadVma) == "fftpsx",
            "FFT game id is fftpsx: " + name);
      auto fftSong = akseq::codec::smd::importXg(fftProgram.value.image, fftProgram.value.loadVma);
      check(fftSong.ok(), "FFT import: " + name);
      if (!fftSong.ok()) continue;
      const XgImport& song = fftSong.value;
      std::printf("  FFT %s: tracks=%d notes=%d programs=%d samples=%d bytes=%d\n", fftCase.file,
                  song.stats.sourceTracks, song.stats.notes, song.stats.programs, song.stats.samples,
                  song.stats.sampleBytes);
      check(song.game == "fftpsx", "import reports fftpsx: " + name);
      check(song.stats.sourceTracks == fftCase.tracks, "FFT track count: " + name);
      check(song.stats.notes == fftCase.notes, "FFT note count: " + name);
      check(song.stats.programs > 0 && !song.bank.articulations.empty(), "FFT bank built: " + name);
      check(song.stats.samples > 0 && song.stats.sampleBytes > 0, "FFT samples copied: " + name);
    }
  }
}

void psxPitchWrap() {
  akseq::play::AkaoBank bank;
  akseq::play::AkaoArticulation art;
  art.unityKey = 60;
  art.fineTuneCents = 0;
  bank.articulations.push_back(art);

  // Oracle-confirmed XG driver mask (`andi v0, 0x3FFF` at 0x8003EE04 in 216 Awakening):
  //   key 88: 4096 * 2^(28/12) = 20642.53 -> 20643 mod 16384 = 4259 (oracle 4258)
  //   key 90: 4096 * 2^(30/12) = 23170.47 -> 23170 mod 16384 = 6786 (oracle 6786)
  //   key 95: 4096 * 2^(35/12) = 30928.88 -> 30929 mod 16384 = 14545 (oracle 14544)
  const auto p88 = bank.pitchFor(88, 0, 44100, false, false, true);
  const auto p90 = bank.pitchFor(90, 0, 44100, false, false, true);
  const auto p95 = bank.pitchFor(95, 0, 44100, false, false, true);
  check(p88 == 4258 || p88 == 4259, "WrapPsx key 88 wraps 20643 mod 16384 -> 4258/4259");
  check(p90 == 6786, "WrapPsx key 90 wraps 23170 mod 16384 -> 6786");
  check(p95 == 14544 || p95 == 14545, "WrapPsx key 95 wraps 30929 mod 16384 -> 14544/14545");

  // Default Clamp policy stays byte-identical.
  check(bank.pitchFor(88, 0, 44100, false, false, false) == 0x3FFF,
        "Clamp policy pins key 88 at 0x3FFF");
  check(bank.pitchFor(90, 0, 44100, false, false, false) == 0x3FFF,
        "Clamp policy pins key 90 at 0x3FFF");

  // Notes below the 4x ceiling are unchanged.
  check(bank.pitchFor(60, 0, 44100, false, false, true) == 4096,
        "WrapPsx key 60 (unity) is unchanged (4096)");
  check(bank.pitchFor(72, 0, 44100, false, false, true) == 8192,
        "WrapPsx key 72 (+1 oct) is unchanged (8192)");
  check(bank.pitchFor(83, 0, 44100, false, false, true) ==
            bank.pitchFor(83, 0, 44100, false, false, false),
        "WrapPsx key 83 below ceiling matches Clamp");

  // At 48 kHz output rate, wrapping MUST happen in native 44100 Hz register units before scaling.
  const auto p88_48k = bank.pitchFor(88, 0, 48000, false, false, true);
  const auto expected48k = static_cast<std::uint16_t>(std::lround(p88 * 44100.0 / 48000.0));
  check(p88_48k == expected48k, "WrapPsx wraps in native 44.1 kHz units before 48 kHz scaling");

  // Driver predicate matches verified Square PSX drivers only.
  using akseq::config::AkaoVersion;
  check(akseq::config::wrapsPsxPitchRegister(AkaoVersion::SquareSmdWds), "XG/FFT wrap 0x3FFF");
  check(akseq::config::wrapsPsxPitchRegister(AkaoVersion::V1_0), "FF7 wraps 0x3FFF");
  check(akseq::config::wrapsPsxPitchRegister(AkaoVersion::V2), "FF8/PE wrap 0x3FFF");
  check(akseq::config::wrapsPsxPitchRegister(AkaoVersion::V3_0), "FF9/CC wrap 0x3FFF");
  check(!akseq::config::wrapsPsxPitchRegister(AkaoVersion::ToseSntp), "TOSE does not mask 0x3FFF");
  check(!akseq::config::wrapsPsxPitchRegister(AkaoVersion::SonySeqVab), "Sony excluded until verified");
  check(!akseq::config::wrapsPsxPitchRegister(AkaoVersion::SnesV4), "SNES uses WrapSnes, not WrapPsx");

  // Regression: a 0xC0 + 0xA4 slide returning to 0.0 (no vibrato/tuning) must restore base pitch,
  // not freeze voice.pitch at the penultimate step (216 Awakening track 13's D6 02 fast line).
#ifndef AKSEQ_NO_CHIP
  akseq::codec::akao::Sequence seq;
  seq.tracks.resize(1);
  akseq::codec::akao::Event c0;
  c0.tick = 0;
  c0.opcode = 0xC0;
  c0.category = Category::Control;
  c0.operandBytes = 1;
  c0.raw = {static_cast<std::uint8_t>(-4 & 0xFF)};
  akseq::codec::akao::Event a4;
  a4.tick = 0;
  a4.opcode = 0xA4;
  a4.category = Category::Control;
  a4.operandBytes = 2;
  a4.raw = {2, 4};  // glide +4 semitones back to 0.0 over 2 ticks
  akseq::codec::akao::Event note;
  note.tick = 0;
  note.opcode = 0x00;
  note.category = Category::Note;
  note.key = 95;
  note.duration = 8;
  seq.tracks[0].events = {c0, a4, note};

  akseq::play::AkaoBank sqBank;
  sqBank.spuDest = 0x1000;
  sqBank.samples.resize(32, 0);
  akseq::play::AkaoArticulation sqArt;
  sqArt.spuStart = 0x1000;
  sqArt.spuLoop = 0x1000;
  sqArt.unityKey = 80;
  sqArt.fineTuneCents = 93;
  sqBank.articulations.push_back(sqArt);

  akseq::play::PlayerOptions opts;
  opts.sampleRate = 44100;
  opts.bank = std::make_shared<const akseq::play::AkaoBank>(sqBank);
  opts.pitchRange = akseq::play::PitchRange::WrapPsx;
  opts.playbackSeconds = 1.0;
  opts.loop = false;
  akseq::play::Player pl(seq, opts);
  std::vector<std::int16_t> buf(4096 * 2, 0);
  pl.render(buf.data(), 2048);  // ~46 ms, well past the 2-tick glide at 120 BPM (~21 ms)
  const std::uint16_t expectedBase = sqBank.pitchFor(95, 0, 44100, false, false, true);
  check(pl.voicePitch(0) == expectedBase,
        "PitchSlide returning to 0.0 restores base pitch instead of sticking halfway");
#endif
}

}  // namespace

int main() {
  // Unbuffered: a crash must not swallow the progress line that localises it.
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  std::printf("xg_import: start\n");
  psxPitchWrap();
  std::printf("xg_import: psxPitchWrap done\n");
  fixtureFree();
  std::printf("xg_import: fixture-free done\n");
  corpus();
  std::printf("xg_import: %d checks, %d failure(s)\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
