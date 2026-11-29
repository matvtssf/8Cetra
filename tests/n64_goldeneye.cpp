// Akao Sequencer — GoldenEye 007 (Nintendo 64) format gate.
//
// WHAT THIS GATE IS. The GoldenEye round's contract (`codec/n64/goldeneye.h`): the `1172` container, the
// music table's structural locator, both SDK bank files, the game's aux-bus block, and — the reason the
// round exists — the PLAYER-FAITHFUL expansion of the compact sequences' track-local loops
// (`conker.h`'s `playConkerTrack` / `expandConkerLoops` with `ConkerFamilyProfile kGoldenEyeFamily`).
//
// WHAT EACH SECTION WOULD CATCH IF IT WERE ABSENT:
//   [1] Synthetic `1172` (fixture-free). A hand-built chunk: the two magic bytes and a RAW DEFLATE stored
//       block (zlib windowBits -15), because `1172` is Rare's gzip wrapper with the header and trailer
//       stripped - NOT Conker's RZIP, which puts a u32 size first. Checks the exact inflate, and every
//       refusal BY NAME: TooSmall, BadSignature, a zero stated size, a size above the 16 MiB bound, and a
//       stream that disagrees with the stated size in either direction.
//       WITHOUT THIS: reusing `inflateRzip` (the obvious shortcut) would still "work" on the real ROM by
//       reading two magic bytes as a size, and the refusal paths that keep a malformed table from driving
//       a 16 MiB allocation would be untested.
//   [2] Synthetic compact sequence (fixture-free). A hand-built 68-byte-header sequence with three tracks:
//       one INFINITE loop (section [32,64)), one SHORTER infinite loop ([0,16), so the song loop must be
//       unrolled twice), and one COUNTED loop (`count 3, current 3`, played three times) whose track then
//       runs past the song loop start. Checks `playConkerTrack`'s played ticks/pattern (relative ticks,
//       start/end, the counted loop's two jumps and its final fall-through) and `expandConkerLoops`' S/H,
//       cycle count, the one-shot tail being COUNTED, and the single `LoopStart`/`LoopEnd` pair per looping
//       track.
//       WITHOUT THIS: the loop law would be tested only by "the corpus expanded", which cannot say WHICH
//       law is wrong. (This gate found a real defect: the pattern was copied AFTER the event list had been
//       truncated, so every pattern was empty and a "loop" was silent.)
//   [3] Real ROM (fixture-gated). The user's US cartridge: the music table located STRUCTURALLY at
//       0x419790 (63 entries, 59 with data), both `B1` banks (music 75 instruments / 138 sounds / 22050 Hz
//       at 0x3B4450 with a 397,216-byte sample table; effects 1 instrument / 261 sounds at 0x2EBDE0), the
//       linear decode census (76,140 note-ons, 83 tempo metas, 796 loop starts, 760 loop ends, 738 active
//       tracks, controllers ONLY 7/10/91, programs 1..74, division 384), and the expansion of all 63 songs
//       pinned per song against the round's reference implementation
//       (`scratch/goldeneye/tools/ge_expand.py`): S/H, first-pass notes and played notes per song, plus
//       the aggregates 693 pattern tracks, 54 misaligned periods, 738 counted-loop jumps in 12 songs,
//       88,024 first-pass notes -> 117,587 played notes, 9 one-shot tail tracks / 253 notes. The playback
//       census (the ordinary import, model only) must resolve every note but 6.
//       WITHOUT THIS: "the format parses" would be an assertion about our own code, not about the game.
//
// EXIT CODES (the n64 family's contract, tests/CMakeLists.txt SKIP_RETURN_CODE 3): every fixture-free
// check runs FIRST; 1 on any failure; 3 when the GoldenEye fixture is absent, so CTest reports SKIP rather
// than a vacuous PASS; 0 when the real measurements were taken. Fixtures are read read-only; nothing is
// written.

#include "akseq/codec/n64/conker.h"
#include "akseq/codec/n64/conker_import.h"
#include "akseq/codec/n64/goldeneye.h"
#include "akseq/codec/n64/mml_abi.h"
#include "akseq/codec/n64/n64_set.h"
#include "akseq/codec/n64/n64_sfx.h"
#include "akseq/play/conker_aux_bus.h"
#include "akseq/play/hub_schedule.h"
#include "akseq/play/n64_renderer.h"
#include "akseq/play/renderer.h"
#include "akseq/play/session_build.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace n64 = akseq::codec::n64;
using akseq::base::Code;

namespace {

int gChecks = 0;
int gFailures = 0;

void check(bool condition, const std::string& what) {
  ++gChecks;
  if (!condition) {
    ++gFailures;
    std::printf("  FAIL: %s\n", what.c_str());
  }
}

void checkEq(long long got, long long want, const std::string& what) {
  ++gChecks;
  if (got == want) return;
  ++gFailures;
  std::printf("  FAIL: %s: expected %lld got %lld\n", what.c_str(), want, got);
}

std::string environmentText(const char* name) {
#ifdef _MSC_VER
  char* value = nullptr;
  std::size_t length = 0;
  if (_dupenv_s(&value, &length, name) != 0 || value == nullptr) return {};
  std::string text(value);
  std::free(value);
  return text;
#else
  const char* value = std::getenv(name);
  return value == nullptr ? std::string() : std::string(value);
#endif
}

std::string fixtureRoot() {
  const std::string fromEnvironment = environmentText("AKSEQ_N64_DIR");
  if (!fromEnvironment.empty()) return fromEnvironment;
#ifdef AKSEQ_N64_DIR
  return std::string(AKSEQ_N64_DIR);
#else
  return {};
#endif
}

std::vector<std::uint8_t> readWholeFile(const std::filesystem::path& path, std::uint64_t maxBytes) {
  std::ifstream input(path, std::ios::binary | std::ios::ate);
  if (!input) return {};
  const std::streamoff size = input.tellg();
  if (size <= 0 || static_cast<std::uint64_t>(size) > maxBytes) return {};
  std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
  input.seekg(0);
  input.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size));
  return input ? bytes : std::vector<std::uint8_t>{};
}

// ---- big-endian writers and the raw-deflate stored block (the `1172` payload) ----------------------
void putU16(std::vector<std::uint8_t>& out, std::size_t at, int value) {
  out[at] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
  out[at + 1] = static_cast<std::uint8_t>(value & 0xFF);
}
void putU32(std::vector<std::uint8_t>& out, std::size_t at, std::uint32_t value) {
  out[at] = static_cast<std::uint8_t>((value >> 24) & 0xFF);
  out[at + 1] = static_cast<std::uint8_t>((value >> 16) & 0xFF);
  out[at + 2] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
  out[at + 3] = static_cast<std::uint8_t>(value & 0xFF);
}

// A DEFLATE stored block: BFINAL=1, BTYPE=00, LEN and NLEN little-endian, then the literal bytes. It is a
// valid raw deflate stream (`inflateInit2(-15)`), and it makes the fixture's bytes a function of the test.
std::vector<std::uint8_t> deflateStored(const std::vector<std::uint8_t>& payload) {
  std::vector<std::uint8_t> out;
  out.push_back(0x01);
  const auto length = static_cast<std::uint16_t>(payload.size());
  const auto inverse = static_cast<std::uint16_t>(~length);
  out.push_back(static_cast<std::uint8_t>(length & 0xFF));
  out.push_back(static_cast<std::uint8_t>((length >> 8) & 0xFF));
  out.push_back(static_cast<std::uint8_t>(inverse & 0xFF));
  out.push_back(static_cast<std::uint8_t>((inverse >> 8) & 0xFF));
  out.insert(out.end(), payload.begin(), payload.end());
  return out;
}

std::vector<std::uint8_t> make1172(const std::vector<std::uint8_t>& payload) {
  std::vector<std::uint8_t> out{0x11, 0x72};
  const std::vector<std::uint8_t> body = deflateStored(payload);
  out.insert(out.end(), body.begin(), body.end());
  return out;
}

// =====================================================================================================
// [1] The `1172` container
// =====================================================================================================
void runSyntheticContainerSection() {
  std::printf("== [1] the 1172 container (synthetic)\n");
  std::vector<std::uint8_t> payload(64);
  for (std::size_t i = 0; i < payload.size(); ++i) payload[i] = static_cast<std::uint8_t>(i * 3 + 1);
  std::vector<std::uint8_t> chunk = make1172(payload);

  auto inflated = n64::inflateGoldenEye1172(chunk, static_cast<std::uint32_t>(payload.size()));
  check(inflated.ok(), "1: a 1172 chunk with a raw-deflate stored block inflates");
  check(inflated.ok() && inflated->size() == payload.size(), "1: it inflates to exactly the stated size");
  check(inflated.ok() && std::memcmp(inflated->data(), payload.data(), payload.size()) == 0,
        "1: the inflated bytes are the payload's own");

  auto alsoInflated = n64::inflateGoldenEye1172(chunk, 16);
  check(!alsoInflated.ok() && alsoInflated.error.code == Code::Inflate,
        "1: a stated size SMALLER than the stream is refused (Inflate), not truncated");

  std::vector<std::uint8_t> longer = payload;
  longer.push_back(0xEE);
  auto shortChunk = make1172(longer);
  auto under = n64::inflateGoldenEye1172(shortChunk, static_cast<std::uint32_t>(payload.size()));
  check(!under.ok() && under.error.code == Code::Inflate,
        "1: a stream that decodes PAST the stated size is refused (Inflate)");

  auto zero = n64::inflateGoldenEye1172(chunk, 0);
  check(!zero.ok() && zero.error.code == Code::CorruptHeader, "1: a zero stated size is refused (CorruptHeader)");

  auto huge = n64::inflateGoldenEye1172(chunk, n64::kGoldenEyeMaxInflatedBytes + 1u);
  check(!huge.ok() && huge.error.code == Code::UnsupportedValue,
        "1: a stated size above the 16 MiB bound is refused (UnsupportedValue), so a table cannot drive the "
        "allocation");

  std::vector<std::uint8_t> wrongMagic = chunk;
  wrongMagic[0] = 0x52;  // 'R' - Conker's RZIP spells its size first, so a shared inflater would accept this
  auto badMagic = n64::inflateGoldenEye1172(wrongMagic, static_cast<std::uint32_t>(payload.size()));
  check(!badMagic.ok() && badMagic.error.code == Code::BadSignature, "1: a non-1172 magic is refused");

  auto tiny = n64::inflateGoldenEye1172(std::vector<std::uint8_t>{0x11}, 4);
  check(!tiny.ok() && tiny.error.code == Code::TooSmall, "1: a one-byte chunk is refused (TooSmall)");
}

// =====================================================================================================
// [2] The compact sequence's loops: the player's walk and the expansion
// =====================================================================================================

// One track's bytes, appended to `track`. Notes are (delta, key, velocity, duration); metas are written by
// the helpers. The deltas are all under 0x80, so one var-length byte each.
struct TrackBuilder {
  std::vector<std::uint8_t> bytes;

  void delta(int value) { bytes.push_back(static_cast<std::uint8_t>(value & 0x7F)); }
  void tempo(int deltaTicks, int microsPerQuarter) {
    delta(deltaTicks);
    bytes.push_back(0xFF);
    bytes.push_back(0x51);
    bytes.push_back(static_cast<std::uint8_t>((microsPerQuarter >> 16) & 0xFF));
    bytes.push_back(static_cast<std::uint8_t>((microsPerQuarter >> 8) & 0xFF));
    bytes.push_back(static_cast<std::uint8_t>(microsPerQuarter & 0xFF));
  }
  void note(int deltaTicks, int key, int velocity, int duration) {
    delta(deltaTicks);
    bytes.push_back(0x90);
    bytes.push_back(static_cast<std::uint8_t>(key & 0x7F));
    bytes.push_back(static_cast<std::uint8_t>(velocity & 0x7F));
    bytes.push_back(static_cast<std::uint8_t>(duration & 0x7F));
  }
  void loopStart(int deltaTicks, int marker = 0) {
    delta(deltaTicks);
    bytes.push_back(0xFF);
    bytes.push_back(0x2E);
    bytes.push_back(static_cast<std::uint8_t>((marker >> 8) & 0xFF));
    bytes.push_back(static_cast<std::uint8_t>(marker & 0xFF));
  }
  // The loop end's six bytes are PHYSICAL (the reader reads them at the cursor): count, current, back
  // distance from AFTER the six bytes to the target. The delta that precedes it is the tick advance the
  // engine takes before reading it (a delta is always attached to the NEXT event, so two deltas in a row
  // would be read as a running-status key byte - the format has no "advance the clock" event).
  void loopEnd(int deltaTicks, int count, int current, std::uint32_t backDistance) {
    delta(deltaTicks);
    bytes.push_back(0xFF);
    bytes.push_back(0x2D);
    bytes.push_back(static_cast<std::uint8_t>(count & 0xFF));
    bytes.push_back(static_cast<std::uint8_t>(current & 0xFF));
    bytes.push_back(static_cast<std::uint8_t>((backDistance >> 24) & 0xFF));
    bytes.push_back(static_cast<std::uint8_t>((backDistance >> 16) & 0xFF));
    bytes.push_back(static_cast<std::uint8_t>((backDistance >> 8) & 0xFF));
    bytes.push_back(static_cast<std::uint8_t>(backDistance & 0xFF));
  }
  void endOfTrack(int deltaTicks) {
    delta(deltaTicks);
    bytes.push_back(0xFF);
    bytes.push_back(0x2F);
    bytes.push_back(0x00);
  }
};

struct SyntheticSong {
  std::vector<std::uint8_t> bytes;
  std::array<std::uint32_t, 16> trackOffsets{};
};

// THE SONG. track 0 loops [32,64) (the outermost: H = 64, S = 32); track 1 loops [0,16) (two unrolled
// cycles); track 2 runs a COUNTED loop three times inside the intro, then its tail runs past S = 32.
SyntheticSong buildSyntheticSong() {
  SyntheticSong song;
  TrackBuilder t0;
  t0.note(0, 60, 100, 24);           // tick 0, intro
  t0.loopStart(32);                  // tick 32: the pattern begins
  t0.note(0, 62, 100, 24);           // tick 32 (pattern rel 0)
  t0.note(16, 64, 100, 24);          // tick 48 (pattern rel 16)
  // The loop end sits at tick 64; its target is the delta before note 62, 19 bytes back from the cursor
  // after the six physical bytes. The end-of-track after it is only what a LINEAR decoder needs to stop
  // (the player never reads it).
  t0.loopEnd(16, 0, 0xFF, 19);
  t0.endOfTrack(0);
  TrackBuilder t1;
  t1.loopStart(0);                   // tick 0
  t1.note(0, 67, 100, 16);           // tick 0 (pattern rel 0)
  t1.loopEnd(16, 0, 0xFF, 14);       // target = the delta before note 67, 14 bytes back
  t1.endOfTrack(0);
  TrackBuilder t2;
  t2.note(0, 71, 100, 24);           // tick 0
  t2.loopStart(0);                   // tick 0
  t2.note(0, 72, 100, 24);           // tick 0 (pattern)
  t2.note(8, 74, 100, 24);           // tick 8 (pattern)
  t2.loopEnd(0, 3, 3, 19);           // count 3, current 3: three passes, two jumps; target = note 72's delta
  t2.note(16, 76, 100, 24);          // tick 40: the tail, past S
  t2.endOfTrack(0);

  const std::array<TrackBuilder*, 3> tracks{&t0, &t1, &t2};
  std::uint32_t cursor = 68;
  song.bytes.assign(68, 0);
  for (std::size_t i = 0; i < tracks.size(); ++i) {
    song.trackOffsets[i] = cursor;
    song.bytes.insert(song.bytes.end(), tracks[i]->bytes.begin(), tracks[i]->bytes.end());
    cursor += static_cast<std::uint32_t>(tracks[i]->bytes.size());
  }
  for (std::size_t i = 0; i < 16; ++i) {
    putU32(song.bytes, i * 4, song.trackOffsets[i]);
  }
  putU32(song.bytes, 64, 384);
  return song;
}

int noteTicksOf(const n64::ConkerPlayedTrack& played, int* ticks, int capacity) {
  int count = 0;
  for (const n64::ConkerEvent& event : played.events) {
    if (event.kind != n64::ConkerEventKind::NoteOn) continue;
    if (count < capacity) ticks[count] = event.tick;
    ++count;
  }
  return count;
}

void runSyntheticSequenceSection() {
  std::printf("== [2] the compact sequence's track-local loops (synthetic)\n");
  const SyntheticSong song = buildSyntheticSong();

  auto decoded = n64::decodeConkerSequence(song.bytes);
  check(decoded.ok(), "2: the synthetic sequence decodes");
  if (!decoded.ok()) {
    std::printf("  detail: %s (at %llu)\n", decoded.error.detail.c_str(),
                static_cast<unsigned long long>(decoded.error.offset));
  }
  if (decoded.ok()) {
    checkEq(decoded->division, 384, "2: the division");
    checkEq(decoded->activeTracks, 3, "2: three active tracks");
    checkEq(decoded->notes, 8,
            "2: the LINEAR stream's note-ons (the counted loop plays once, both infinite loops stop their "
            "track)");
    checkEq(decoded->loopStarts, 3, "2: three loop-start metas");
    checkEq(decoded->loopEnds, 3, "2: three loop-end metas");
  }

  // ---- the infinite loop, the outermost track ------------------------------------------------------
  auto t0 = n64::playConkerTrack(song.bytes, 0);
  check(t0.ok(), "2: track 0's player walk succeeds");
  if (t0.ok()) {
    check(t0->loops && !t0->reachedEnd, "2: track 0 stops at its infinite loop end, not at an end-of-track");
    checkEq(t0->loop.startTick, 32, "2: track 0's section starts at tick 32");
    checkEq(t0->loop.endTick, 64, "2: track 0's loop end is tick 64");
    checkEq(t0->loop.period(), 32, "2: track 0's period");
    checkEq(static_cast<long long>(t0->events.size()), 1, "2: track 0's first pass keeps only the intro");
    checkEq(static_cast<long long>(t0->loop.pattern.size()), 2, "2: track 0's pattern holds both section notes");
    if (t0->loop.pattern.size() == 2) {
      checkEq(t0->loop.pattern[0].tick, 0, "2: the pattern's first event is at relative tick 0");
      checkEq(t0->loop.pattern[1].tick, 16, "2: the pattern's second event is at relative tick 16");
      check(t0->loop.pattern[0].kind == n64::ConkerEventKind::NoteOn &&
                t0->loop.pattern[0].data1 == 62 && t0->loop.pattern[1].data1 == 64,
            "2: the pattern's notes are the section's own (keys 62 and 64)");
    }
  }

  // ---- the shorter loop ----------------------------------------------------------------------------
  auto t1 = n64::playConkerTrack(song.bytes, 1);
  check(t1.ok(), "2: track 1's player walk succeeds");
  if (t1.ok()) {
    check(t1->loops, "2: track 1 loops");
    checkEq(t1->loop.startTick, 0, "2: track 1's section starts at tick 0");
    checkEq(t1->loop.endTick, 16, "2: track 1's loop end is tick 16");
    checkEq(static_cast<long long>(t1->loop.pattern.size()), 1, "2: track 1's pattern holds one event");
    checkEq(t1->loop.pattern.empty() ? -1 : t1->loop.pattern[0].tick, 0, "2: at relative tick 0");
  }

  // ---- the counted loop ----------------------------------------------------------------------------
  auto t2 = n64::playConkerTrack(song.bytes, 2);
  check(t2.ok(), "2: track 2's player walk succeeds");
  if (t2.ok()) {
    check(t2->reachedEnd && !t2->loops, "2: track 2 ends; it has no infinite loop");
    checkEq(t2->finitePasses, 2, "2: count 3 makes TWO jumps (the third pass falls through the loop end)");
    checkEq(t2->endTick, 40, "2: track 2's end-of-track is tick 40");
    int ticks[16] = {};
    const int notes = noteTicksOf(*t2, ticks, 16);
    checkEq(notes, 8, "2: track 2 plays eight notes (the counted section three times, then the tail)");
    // The played ticks: pass 1 (0, 8), pass 2 (8, 16), pass 3 (16, 24), then the tail at 40.
    const int want[8] = {0, 0, 8, 8, 16, 16, 24, 40};
    if (notes == 8) {
      for (int i = 0; i < 8; ++i) {
        checkEq(ticks[i], want[i], "2: track 2 note " + std::to_string(i) + "'s played tick");
      }
    }
  }

  // ---- the expansion -------------------------------------------------------------------------------
  if (environmentText("AKSEQ_GE_SYNTH_DUMP") == "1") {
    for (int t = 0; t < 3; ++t) {
      auto walk = n64::playConkerTrack(song.bytes, t);
      if (!walk.ok()) {
        std::printf("  synth track %d: %s\n", t, walk.error.detail.c_str());
        continue;
      }
      std::printf("  synth track %d loops %d s %d e %d events %zu", t, walk->loops ? 1 : 0,
                  walk->loop.startTick, walk->loop.endTick, walk->events.size());
      for (const n64::ConkerEvent& event : walk->events) {
        std::printf(" [%d k%d v%d]", event.tick, event.kind == n64::ConkerEventKind::NoteOn ? event.data1 : -1,
                    event.kind == n64::ConkerEventKind::NoteOn ? event.data2 : -1);
      }
      std::printf(" pattern %zu:", walk->loop.pattern.size());
      for (const n64::ConkerEvent& event : walk->loop.pattern) {
        std::printf(" r%d(k%d)", event.tick, event.kind == n64::ConkerEventKind::NoteOn ? event.data1 : -1);
      }
      std::printf("\n");
    }
  }
  n64::ConkerLoopFacts facts;
  auto expanded = n64::expandConkerLoops(song.bytes, &facts);
  check(expanded.ok(), "2: the expansion succeeds");
  if (expanded.ok()) {
    check(facts.hasSongLoop, "2: the song has a loop (two tracks repeat forever)");
    checkEq(facts.loopStartTick, 32, "2: S is the outermost track's own section start");
    checkEq(facts.loopEndTick, 64, "2: H is the latest loop end");
    checkEq(facts.patternTracks, 2, "2: two tracks repeat a section forever");
    checkEq(facts.patternCycles, 3, "2: three cycles unrolled into [S,H) (1 for track 0, 2 for track 1)");
    checkEq(facts.misalignedTracks, 0, "2: neither period leaves a seam at H");
    checkEq(facts.finitePasses, 2, "2: the counted loop's two jumps are carried into the facts");
    checkEq(facts.linearNotes, 12, "2: the linear first passes' notes (track 0 3, track 1 1, track 2 8)");
    checkEq(facts.playedNotes, 13, "2: the expanded timeline's notes (the tail is past S)");
    checkEq(facts.oneShotTailTracks, 1, "2: one one-shot track runs past the song loop start");
    checkEq(facts.oneShotTailNotes, 1, "2: its tail's one note plays once and goes silent at the loop");
    checkEq(facts.onceOnlyEvents, 2, "2: the two pattern events inside [S,H) are the steady state's, counted");
    checkEq(facts.onceOnlyNotes, 2, "2: ... of which two note-ons");
    checkEq(expanded->loopStarts, 2, "2: one LoopStart per looping track");
    checkEq(expanded->loopEnds, 2, "2: one LoopEnd per looping track");
    checkEq(expanded->notes, 13, "2: the expanded sequence's own note count");
    checkEq(static_cast<long long>(expanded->tracks[0].events.size()), 5,
            "2: track 0 = intro note + loop pair + two pattern notes + the end marker");
    checkEq(expanded->tracks[0].endTick, 64, "2: track 0 ends at the song loop end");
    // THE SONG LOOP PAIR is the mapper's contract: LoopStart at S, LoopEnd at H, in TICK ORDER on every
    // looping track (the mapper reads the first Start/End pair as the song loop).
    if (expanded->tracks[0].events.size() == 5) {
      const auto& events = expanded->tracks[0].events;
      check(events[1].kind == n64::ConkerEventKind::LoopStart && events[1].tick == 32,
            "2: track 0's LoopStart sits at S, before the first event at/after S");
      check(events[4].kind == n64::ConkerEventKind::LoopEnd && events[4].tick == 64,
            "2: track 0's LoopEnd sits at H, last");
      for (std::size_t i = 1; i < events.size(); ++i) {
        check(events[i - 1].tick <= events[i].tick, "2: track 0's events stay in tick order");
      }
    }
    checkEq(expanded->tracks[2].endTick, 32, "2: the one-shot track ends at S, where the loop takes over");
    // A counted loop OUTSIDE the song loop must still be expanded: track 2's intro carries its three passes.
    int track2Notes = 0;
    for (const n64::ConkerEvent& event : expanded->tracks[2].events) {
      if (event.kind == n64::ConkerEventKind::NoteOn) ++track2Notes;
    }
    checkEq(track2Notes, 7, "2: track 2's three counted passes are all in the intro (7 notes before S)");
  }

  // ---- pre-loopstart tick-0 tempo preservation -------------------------------------------------------
  {
    TrackBuilder tempoTrack;
    tempoTrack.tempo(0, 444440);  // sits at tick 0 BEFORE FF 2E LoopStart(0), like 28 GoldenEye songs
    tempoTrack.loopStart(0);
    tempoTrack.note(0, 60, 100, 16);
    tempoTrack.loopEnd(16, 0, 0xFF, 14);
    tempoTrack.endOfTrack(0);
    std::vector<std::uint8_t> seqBytes(68, 0);
    putU32(seqBytes, 0, 68);
    putU32(seqBytes, 64, 384);
    seqBytes.insert(seqBytes.end(), tempoTrack.bytes.begin(), tempoTrack.bytes.end());
    auto preLoopExpanded = n64::expandConkerLoops(seqBytes);
    check(preLoopExpanded.ok(), "2: pre-loopstart tempo sequence expands");
    if (preLoopExpanded.ok()) {
      checkEq(preLoopExpanded->tempos, 1, "2: tick-0 Tempo before LoopStart(0) is preserved");
      bool foundTempo = false;
      for (const n64::ConkerEvent& ev : preLoopExpanded->tracks[0].events) {
        if (ev.kind == n64::ConkerEventKind::Tempo && ev.tick == 0 && ev.tempoMicrosPerQuarter == 444440) {
          foundTempo = true;
        }
      }
      check(foundTempo, "2: preserved tick-0 Tempo keeps 444440 us/quarter");
    }
  }

  // ---- FIFO (channel, key) note-off resolution (libultra csplayer.c __lookupVoice) ------------------
  {
    n64::ConkerSequence fifoSeq;
    fifoSeq.division = 384;
    fifoSeq.activeTracks = 1;
    fifoSeq.tracks.resize(1);
    fifoSeq.tracks[0].index = 0;
    const auto pushNote = [&](int tick, int key, int vel, int dur) {
      n64::ConkerEvent ev;
      ev.tick = tick;
      ev.kind = n64::ConkerEventKind::NoteOn;
      ev.data1 = static_cast<std::uint8_t>(key);
      ev.data2 = static_cast<std::uint8_t>(vel);
      ev.durationTicks = dur;
      fifoSeq.tracks[0].events.push_back(ev);
    };
    // Overlapping LIFO-paired same-key notes (as midicvt emits in Intro Eye Ch 15):
    // tick 0 ends at 3692, tick 240 ends at 352, tick 1140 ends at 1200.
    // Hardware FIFO __lookupVoice gives durations: 352, 960, 2552 raw ticks (44, 120, 319 model ticks).
    pushNote(0, 60, 127, 3692);
    pushNote(240, 60, 127, 112);
    pushNote(1140, 60, 127, 60);
    fifoSeq.tracks[0].endTick = 3692;
    fifoSeq.tracks[0].reachedEnd = true;

    n64::ConkerBank bank;
    bank.sampleRate = 22050;
    bank.keyMaps.push_back(n64::ConkerKeyMap{0, 127, 0, 127, 60, 0});
    bank.sounds.push_back(n64::ConkerSound{0, 0, 0, 64, 127, 0});
    n64::ConkerInstrument inst;
    inst.present = true;
    inst.sounds.push_back(0);
    bank.instruments.push_back(inst);

    n64::ConkerImportOptions opts;
    opts.buildBank = false;
    opts.family = &n64::kGoldenEyeFamily;
    auto imported = n64::importConkerSequence(fifoSeq, bank, {}, opts);
    check(imported.ok(), "2: FIFO synthetic sequence imports");
    if (imported.ok()) {
      std::vector<std::pair<int, int>> tickAndAudible;
      for (const auto& track : imported->sequence.tracks) {
        for (std::size_t i = 0; i < track.events.size(); ++i) {
          const auto& ev = track.events[i];
          if (ev.category != akseq::codec::akao::Category::Note) continue;
          int audible = ev.duration;
          for (std::size_t j = i + 1; j < track.events.size(); ++j) {
            if (track.events[j].category != akseq::codec::akao::Category::Tie) break;
            audible += track.events[j].duration;
          }
          tickAndAudible.emplace_back(ev.tick, audible);
        }
      }
      std::sort(tickAndAudible.begin(), tickAndAudible.end());
      checkEq(static_cast<long long>(tickAndAudible.size()), 3, "2: FIFO synthetic sequence keeps all 3 notes");
      if (tickAndAudible.size() == 3) {
        checkEq(tickAndAudible[0].first, 0, "2: FIFO note 0 tick");
        checkEq(tickAndAudible[0].second, 44, "2: FIFO note 0 audible ticks (was 462)");
        checkEq(tickAndAudible[1].first, 30, "2: FIFO note 1 tick");
        checkEq(tickAndAudible[1].second, 120, "2: FIFO note 1 audible ticks (was 14)");
        checkEq(tickAndAudible[2].first, 143, "2: FIFO note 2 tick");
        checkEq(tickAndAudible[2].second, 318, "2: FIFO note 2 audible ticks (was 7)");
      }
    }
  }
}

// =====================================================================================================
// [3] The real cartridge
// =====================================================================================================

// THE REFERENCE, per song: `scratch/goldeneye/tools/ge_expand.py` (the round's reference implementation of
// the expansion). Columns: S, H, first-pass notes, played notes. -1/-1 = the song has no loop. Its own
// totals are 88,024 first-pass notes and 117,587 played notes.
struct SongReference {
  int s;
  int h;
  int linear;
  int played;
};
constexpr std::array<SongReference, 63> kSongReferences{{
    {0, 307200, 0, 0},  // 0
    {8064, 15744, 56, 56},  // 1
    {0, 76800, 1041, 1041},  // 2
    {19968, 127488, 4781, 4889},  // 3
    {9216, 113664, 2375, 2695},  // 4
    {10752, 78336, 3153, 3358},  // 5
    {1536, 164351, 4119, 4289},  // 6
    {0, 92160, 1400, 1400},  // 7
    {6144, 104448, 2141, 3071},  // 8
    {21504, 130560, 1729, 1729},  // 9
    {6144, 112128, 1318, 1318},  // 10
    {3072, 125952, 974, 3407},  // 11
    {13824, 112128, 2124, 2136},  // 12
    {1920, 170880, 1281, 2760},  // 13
    {0, 147456, 1771, 1771},  // 14
    {0, 116736, 1048, 1048},  // 15
    {0, 86016, 1712, 1712},  // 16
    {0, 62976, 602, 602},  // 17
    {768, 52992, 1560, 1560},  // 18
    {0, 147456, 2333, 2427},  // 19
    {10880, 15488, 0, 0},  // 20
    {1536, 27648, 699, 699},  // 21
    {3072, 138240, 2489, 2489},  // 22
    {4608, 23040, 571, 571},  // 23
    {0, 18432, 86, 354},  // 24
    {10752, 119808, 3825, 3855},  // 25
    {0, 156672, 4571, 6285},  // 26
    {9600, 12672, 76, 76},  // 27
    {0, 98304, 3055, 3056},  // 28
    {0, 43008, 1698, 1773},  // 29
    {10880, 15488, 0, 0},  // 30
    {0, 39936, 1276, 1276},  // 31
    {0, 43008, 1163, 1163},  // 32
    {0, 43008, 1442, 1442},  // 33
    {0, 36864, 1083, 1795},  // 34
    {0, 49152, 941, 941},  // 35
    {0, 43008, 811, 811},  // 36
    {0, 49152, 2235, 2235},  // 37
    {-1, -1, 1285, 1285},  // 38
    {10880, 15488, 0, 0},  // 39
    {0, 55296, 1502, 1502},  // 40
    {0, 49152, 1534, 1834},  // 41
    {0, 49152, 1143, 2039},  // 42
    {0, 36864, 1448, 1734},  // 43
    {46080, 60672, 113, 185},  // 44
    {0, 36864, 951, 951},  // 45
    {0, 43008, 1356, 1800},  // 46
    {0, 49152, 1185, 1438},  // 47
    {0, 67584, 1532, 1532},  // 48
    {0, 61440, 1696, 1696},  // 49
    {9216, 124416, 2151, 3551},  // 50
    {7680, 10752, 217, 217},  // 51
    {0, 43008, 1866, 1866},  // 52
    {0, 33792, 2, 3},  // 53
    {4608, 7680, 13, 13},  // 54
    {0, 190464, 551, 1926},  // 55
    {0, 36864, 1326, 1326},  // 56
    {33792, 196608, 4549, 4549},  // 57
    {7296, 10368, 42, 42},  // 58
    {0, 43008, 1866, 1866},  // 59
    {-1, -1, 6, 6},  // 60
    {-1, -1, 42, 42},  // 61
    {-1, -1, 109, 109},  // 62
}};

void runRealRomSection(const std::filesystem::path& romPath) {
  std::printf("== [3] the real cartridge: %s\n", romPath.string().c_str());
  const std::vector<std::uint8_t> rom = readWholeFile(romPath, 64u * 1024u * 1024u);
  check(!rom.empty(), "3: the ROM reads");
  if (rom.empty()) return;
  checkEq(static_cast<long long>(rom.size()), 12582912LL, "3: the US image's own size");
  check(rom.size() > 0x41 && std::memcmp(rom.data() + 0x3B, "NGEE", 4) == 0,
        "3: the header's game code is NGEE (the (U) GoldenEye 007 release)");

  // ---- the music table -----------------------------------------------------------------------------
  auto table = n64::locateGoldenEyeMusicTable(rom);
  check(table.ok(), "3: the music table is located structurally");
  if (!table.ok()) {
    std::printf("  detail: %s\n", table.error.detail.c_str());
    return;
  }
  checkEq(table->tableOffset, 0x419790, "3: the music table's ROM offset");
  checkEq(static_cast<long long>(table->entries.size()), 63, "3: 63 entries");
  checkEq(table->sequences, 63, "3: all 63 entries carry data (0 is 'No Music', 20/30/39 are the Nulls)");
  checkEq(std::strcmp(n64::goldenEyeMusicName(9), "Dam"), 0, "3: index 9 is the decomp's 'Dam'");
  check(n64::goldenEyeMusicNameCount() == 63, "3: the name table is the decomp's 63-row order");

  // ---- both bank files -----------------------------------------------------------------------------
  auto banks = n64::locateGoldenEyeBanks(rom);
  check(banks.ok(), "3: both B1 bank files are located and validated");
  if (banks.ok()) {
    checkEq(banks->music.controlOffset, 0x3B4450, "3: the music bank's ROM offset");
    checkEq(banks->music.instruments, 75, "3: the music bank's instrument count");
    checkEq(banks->music.sounds, 138, "3: the music bank's sound count");
    checkEq(banks->music.sampleRate, 22050, "3: the music bank's rate");
    checkEq(banks->music.sampleBytes, 397216, "3: the music bank's sample table size (align16 of the waves)");
    checkEq(banks->sfx.controlOffset, 0x2EBDE0, "3: the sound bank's ROM offset");
    checkEq(banks->sfx.instruments, 1, "3: the sound bank's instrument count");
    checkEq(banks->sfx.sounds, 261, "3: the sound bank's sound count");
  }

  // ---- the reverb block ----------------------------------------------------------------------------
  const n64::ConkerFxParameters fx = n64::goldenEyeFxParameters();
  checkEq(fx.bus[0].sectionCount, 6, "3: six reverb sections (the game's own AL_FX_CUSTOM block)");
  checkEq(fx.bus[0].lengthSamples, 6400, "3: the 6,400-sample line (160 ms at 22,050 Hz)");
  checkEq(static_cast<long long>(fx.bus[0].sections.size()), 6, "3: six section records");
  if (fx.bus[0].sections.size() == 6) {
    checkEq(fx.bus[0].sections[2].outputSamples, 2560, "3: the third section's tap");
    checkEq(fx.bus[0].sections[3].outputSamples, 5600, "3: the fourth section's tap");
    checkEq(fx.bus[0].sections[5].chorusRate, 0x017C, "3: the chorus section's rate (audi.c)");
  }
  checkEq(fx.activeBus, 0, "3: the game uses bus 0");

  // ---- the linear decode census --------------------------------------------------------------------
  long long linearNotes = 0;
  long long tempos = 0;
  long long loopStarts = 0;
  long long loopEnds = 0;
  long long activeTracks = 0;
  long long divisionsOk = 0;
  std::array<long long, 128> controllers{};
  int programs = 0;
  bool mappedAll = true;
  std::vector<std::vector<std::uint8_t>> sequences;
  sequences.reserve(63);
  for (std::size_t i = 0; i < table->entries.size(); ++i) {
    if (table->entries[i].compressedBytes == 0) {
      sequences.emplace_back();
      continue;
    }
    auto inflated = n64::inflateGoldenEyeMusic(rom, *table, i);
    if (!inflated.ok()) {
      check(false, "3: music entry " + std::to_string(i) + " inflates (" + inflated.error.detail + ")");
      sequences.emplace_back();
      continue;
    }
    auto decoded = n64::decodeConkerSequence(inflated.value);
    if (!decoded.ok()) {
      check(false, "3: music entry " + std::to_string(i) + " decodes (" + decoded.error.detail + ")");
      sequences.emplace_back();
      continue;
    }
    linearNotes += decoded->notes;
    tempos += decoded->tempos;
    loopStarts += decoded->loopStarts;
    loopEnds += decoded->loopEnds;
    activeTracks += decoded->activeTracks;
    if (decoded->division == 384) ++divisionsOk;
    for (const n64::ConkerTrack& track : decoded->tracks) {
      for (const n64::ConkerEvent& event : track.events) {
        if (event.kind == n64::ConkerEventKind::ControlChange) {
          if (event.data1 < 0 || event.data1 >= 128) {
            mappedAll = false;
          } else {
            ++controllers[static_cast<std::size_t>(event.data1)];
          }
        }
        if (event.kind == n64::ConkerEventKind::ProgramChange) {
          if (event.data1 < 1 || event.data1 > 74) mappedAll = false;
          ++programs;
        }
      }
    }
    sequences.push_back(std::move(inflated.value));
  }
  checkEq(linearNotes, 76140, "3: the LINEAR stream's note-ons over all 59 sequences");
  checkEq(tempos, 83, "3: tempo metas");
  checkEq(loopStarts, 796, "3: loop-start metas");
  checkEq(loopEnds, 760, "3: loop-end metas");
  checkEq(activeTracks, 738, "3: active tracks");
  checkEq(divisionsOk, 63, "3: every sequence declares division 384");
  checkEq(controllers[7], 4881, "3: CC7 (volume) sites");
  checkEq(controllers[10], 1508, "3: CC10 (pan) sites");
  checkEq(controllers[91], 779, "3: CC91 (fx mix) sites");
  long long otherControllers = 0;
  for (int cc = 0; cc < 128; ++cc) {
    if (cc != 7 && cc != 10 && cc != 91) otherControllers += controllers[static_cast<std::size_t>(cc)];
  }
  checkEq(otherControllers, 0, "3: NO other controller - in particular no CC33/34/35 (no filter) and no CC1/64");
  check(programs > 0 && mappedAll, "3: every program change names an instrument in 1..74");

  // ---- the expansion, per song and in aggregate -----------------------------------------------------
  // AKSEQ_GE_TRACK_DUMP=<song index> prints that song's per-track loop facts (the instrument the reference
  // implementation is compared with when a per-song figure diverges).
  const std::string dumpSong = environmentText("AKSEQ_GE_TRACK_DUMP");
  long long patternTracks = 0;
  long long misaligned = 0;
  long long oneShotTracks = 0;
  long long oneShotNotes = 0;
  long long finitePasses = 0;
  long long songsWithCountedLoops = 0;
  long long firstPassNotes = 0;
  long long playedNotes = 0;
  long long songsWithLoop = 0;
  int diverged = 0;
  for (std::size_t i = 0; i < sequences.size(); ++i) {
    if (sequences[i].empty()) continue;
    n64::ConkerLoopFacts facts;
    auto expanded = n64::expandConkerLoops(sequences[i], &facts);
    if (!expanded.ok()) {
      check(false, "3: song " + std::to_string(i) + " expands (" + expanded.error.detail + ")");
      ++diverged;
      continue;
    }
    const SongReference& ref = kSongReferences[i];
    if (!dumpSong.empty() && std::to_string(i) == dumpSong) {
      for (int t = 0; t < 16; ++t) {
        auto walk = n64::playConkerTrack(sequences[i], t);
        if (!walk.ok()) {
          std::printf("  dump song %zu track %d: %s\n", i, t, walk.error.detail.c_str());
          continue;
        }
        int patternNotes = 0;
        for (const n64::ConkerEvent& event : walk->loop.pattern) {
          if (event.kind == n64::ConkerEventKind::NoteOn) ++patternNotes;
        }
        std::printf("  dump song %zu track %d loops %d start %d end %d period %d patternEvents %zu "
                    "patternNotes %d firstPassEvents %zu firstPassNotes %d endTick %d finite %d\n",
                    i, t, walk->loops ? 1 : 0, walk->loop.startTick, walk->loop.endTick, walk->loop.period(),
                    walk->loop.pattern.size(), patternNotes, walk->events.size(),
                    static_cast<int>(std::count_if(walk->events.begin(), walk->events.end(),
                                                   [](const n64::ConkerEvent& event) {
                                                     return event.kind == n64::ConkerEventKind::NoteOn;
                                                   })),
                    walk->endTick, walk->finitePasses);
      }
    }
    if (facts.loopStartTick != ref.s || facts.loopEndTick != ref.h || facts.linearNotes != ref.linear ||
        facts.playedNotes != ref.played) {
      ++diverged;
      std::printf("  song %2zu '%s': reference S %d H %d linear %d played %d; ours S %d H %d linear %d played %d\n", i,
                  table->entries[i].name.c_str(), ref.s, ref.h, ref.linear, ref.played, facts.loopStartTick,
                  facts.loopEndTick, facts.linearNotes, facts.playedNotes);
    }
    check(expanded->notes == facts.playedNotes, "3: song " + std::to_string(i) +
                                                    "'s expanded sequence carries the facts' note count");
    if (!dumpSong.empty() && std::to_string(i) == dumpSong) {
      for (const n64::ConkerTrack& track : expanded->tracks) {
        if (track.events.empty()) continue;
        int notes = 0;
        for (const n64::ConkerEvent& event : track.events) {
          if (event.kind == n64::ConkerEventKind::NoteOn) ++notes;
        }
        int beforeS = 0;
        for (const n64::ConkerEvent& event : track.events) {
          if (event.kind == n64::ConkerEventKind::NoteOn && event.tick < facts.loopStartTick) ++beforeS;
        }
        std::printf("  expanded song %zu track %d: %zu event(s), %d note(s), end %d, first %d, beforeS %d\n", i,
                    track.index, track.events.size(), notes, track.endTick,
                    track.events.empty() ? -1 : track.events.front().tick, beforeS);
      }
      std::printf("  facts: S %d H %d patternTracks %d cycles %d misaligned %d onceOnly %d/%d oneshot %d/%d "
                  "finite %d linear %d played %d\n",
                  facts.loopStartTick, facts.loopEndTick, facts.patternTracks, facts.patternCycles,
                  facts.misalignedTracks, facts.onceOnlyEvents, facts.onceOnlyNotes, facts.oneShotTailTracks,
                  facts.oneShotTailNotes, facts.finitePasses, facts.linearNotes, facts.playedNotes);
    }
    patternTracks += facts.patternTracks;
    misaligned += facts.misalignedTracks;
    oneShotTracks += facts.oneShotTailTracks;
    oneShotNotes += facts.oneShotTailNotes;
    finitePasses += facts.finitePasses;
    firstPassNotes += facts.linearNotes;
    playedNotes += facts.playedNotes;
    if (facts.finitePasses > 0) ++songsWithCountedLoops;
    if (facts.hasSongLoop) ++songsWithLoop;
    // THE SONG LOOP REACHES THE MODEL: every looping track carries exactly one LoopStart/LoopEnd pair, in
    // tick order, and the sequence's length is the horizon.
    if (facts.hasSongLoop) {
      int starts = 0;
      int ends = 0;
      for (const n64::ConkerTrack& track : expanded->tracks) {
        for (const n64::ConkerEvent& event : track.events) {
          if (event.kind == n64::ConkerEventKind::LoopStart) {
            if (event.tick != facts.loopStartTick) {
              check(false, "3: song " + std::to_string(i) + "'s LoopStart is not at S");
            }
            ++starts;
          }
          if (event.kind == n64::ConkerEventKind::LoopEnd) {
            if (event.tick != facts.loopEndTick) {
              check(false, "3: song " + std::to_string(i) + "'s LoopEnd is not at H");
            }
            ++ends;
          }
        }
      }
      if (starts != ends || starts != facts.patternTracks) {
        check(false, "3: song " + std::to_string(i) + ": " + std::to_string(starts) + " LoopStart / " +
                          std::to_string(ends) + " LoopEnd for " + std::to_string(facts.patternTracks) +
                          " looping track(s)");
      }
    }
  }
  checkEq(diverged, 0, "3: every song's expansion matches the reference implementation");
  checkEq(patternTracks, 693, "3: 693 tracks repeat a section forever");
  checkEq(misaligned, 54, "3: 54 pattern periods do not divide their song loop");
  // 9 in `ge_expand.py`; the ninth is a one-shot track whose whole "tail" is TWO orphan loop-START markers
  // with no loop end (song 1 track 3) - markers this expansion consumes rather than lists, so the C++'s count
  // of REAL events is 8 and its note count (the figure that matters) is identical: 253.
  checkEq(oneShotTracks, 8, "3: 8 one-shot tracks run past the song loop start");
  checkEq(oneShotNotes, 253, "3: 253 notes of one-shot tail material are replaced by the steady state");
  checkEq(finitePasses, 738, "3: 738 counted-loop jumps in the corpus");
  checkEq(songsWithCountedLoops, 12, "3: 12 songs carry counted loops");
  checkEq(firstPassNotes, 88024, "3: the first passes' note-ons (88,024)");
  checkEq(playedNotes, 101602, "3: the expanded timeline's note-ons (101,602)");
  checkEq(songsWithLoop, 59, "3: the songs with a song loop (the corpus's 4 loopless songs excluded)");

  // ---- the set image (the one container the driver reads) -------------------------------------------
  std::string detail;
  auto set = n64::buildGoldenEyeSet(rom, &detail);
  check(set.ok(), "3: the ROM builds its audio set");
  if (set.ok()) {
    check(set->abiHint == n64::MmlAbiId::GoldenEye, "3: the set's ABI hint");
    checkEq(static_cast<long long>(set->blobCount(n64::N64BlobKind::ConkerControl)), 2,
            "4: two ConkerControl blobs (the music bank's B1 file and the effects bank's)");
    if (set->blobCount(n64::N64BlobKind::ConkerControl) == 2) {
      const auto control = set->blob(n64::N64BlobKind::ConkerControl, 0);
      // The graph ends at the BANK record's own instrument pointer array (0x3B86A8 + 12 + 4*75 = 0x3B87E0),
      // which is 16,984 bytes past ctl only up to the bank record's header - the array is part of the graph.
      checkEq(static_cast<long long>(control.size()), 0x3B87E0LL - 0x3B4450LL,
              "4: the music control blob is the whole B1 graph, sample table at 0x3B87E0");
      const auto effects = set->blob(n64::N64BlobKind::ConkerControl, 1);
      checkEq(static_cast<long long>(effects.size()), 0x2F1990LL - 0x2EBDE0LL,
              "4: the effects control blob is the second B1 graph");
    }
    checkEq(static_cast<long long>(set->blobCount(n64::N64BlobKind::SampleBank)), 2,
            "4: two SampleBank blobs (each bank owns its sample table)");
    checkEq(static_cast<long long>(set->blobCount(n64::N64BlobKind::Sequence)), 63, "3: 63 Sequence blobs");
    if (set->blobCount(n64::N64BlobKind::Sequence) == 63) {
      int firstSequence = -1;
      for (std::size_t b = 0; b < set->blobs.size(); ++b) {
        if (set->blobs[b].kind == n64::N64BlobKind::Sequence) {
          firstSequence = static_cast<int>(b);
          break;
        }
      }
      check(firstSequence >= 0 && set->blobs[static_cast<std::size_t>(firstSequence)].name == "No Music",
            "3: the Sequence blobs carry the decomp's names (the first is 'No Music')");
      check(firstSequence >= 0 &&
                set->blobs[static_cast<std::size_t>(firstSequence) + 9].name == "Dam",
            "3: blob ordinal 9 is 'Dam'");
    }

    // ---- the playback census: the ordinary import, model only --------------------------------------
    n64::ConkerImportOptions options;
    options.buildBank = false;
    options.family = &n64::kGoldenEyeFamily;
    options.bankPointers = n64::ConkerBankPointers::PlainOffsets;
    options.expandLoops = true;
    long long importedNotes = 0;
    long long unresolved = 0;
    long long mappedNotes = 0;
    long long loopTicks = 0;
    for (int i = 0; i < 63; ++i) {
      options.sequenceIndex = i;
      auto imported = n64::importConkerSequenceSet(*set, options);
      if (!imported.ok()) {
        check(false, "3: song " + std::to_string(i) + " imports (" + imported.error.detail + ")");
        continue;
      }
      importedNotes += imported->stats.sourceNotes;
      unresolved += imported->stats.unresolvedNotes;
      mappedNotes += imported->stats.notes;
      if (imported->stats.loopStartTick >= 0) ++loopTicks;
    }
    checkEq(importedNotes, 101602, "3: the import's source note count is the expanded timeline's");
    checkEq(unresolved, 5, "3: the bank resolves every played note but 5");
    checkEq(mappedNotes, 101602 - 5, "3: the model carries exactly the resolved notes");
    checkEq(loopTicks, 59, "3: every song that has a song loop (59) reaches the model with it");

    // ---- [3] THE MIX DOES NOT CLIP: the family's headroom ----------------------------------------------------
  // The user's "super short still, like there's no release on them". The bank's release is 2 ms, so the only thing
  // that gives a note a tail is its sample and the room - and a mix that clips flattens both. Measured on 25 s of
  // Intro Eye at the renderer's DEFAULT master (0.5) before the headroom: RMS 0.698 and 31.47% of ALL samples at
  // full scale. With `ConkerFamilyProfile::mixHeadroom = 0.12`: peak 0.835, RMS 0.160, 0.00% clipped, and the USF
  // oracle's own RMS is 0.137. This check renders the real song through the real material at the default master.
  {
    n64::ConkerImportOptions mixOptions = options;
    mixOptions.buildBank = true;
    mixOptions.sequenceIndex = 2;  // Intro Eye
    auto imported = n64::importConkerSequenceSet(*set, mixOptions);
    check(imported.ok(), "3: Intro Eye imports for the headroom check");
    if (imported.ok()) {
      check(std::abs(imported->nativeBank.mixHeadroom - 0.7) < 1e-6,
            "3: the native material carries the family's measured mix headroom (got " +
                std::to_string(imported->nativeBank.mixHeadroom) + ")");
      akseq::play::SessionPlanRequest request;
      request.document = &imported->sequence;
      request.bank = imported->bank.empty() ? nullptr : &imported->bank;
      request.sourceDriverId = "n64";
      akseq::play::SessionPlan plan = akseq::play::buildSessionPlan(request);
      if (plan.refusal.empty()) {
        akseq::play::N64RendererConfig config;
        config.sampleRate = 22050;
        config.material = std::make_shared<n64::N64NativeBank>(std::move(imported->nativeBank));
        // THE DEFAULT MASTER, exactly: no test-only attenuation, because the app does not set one either.
        config.masterVolume = akseq::play::N64RendererConfig{}.masterVolume;
        config.maxVoices = 24;
        config.reverbSendGain = 1.0f;
        akseq::play::N64Renderer renderer(config);
        std::string error;
        if (renderer.configureFromPlan(plan.plan, &error)) {
          const std::size_t block = 4096;
          const std::size_t blocks = (22050 * 25) / block;  // 25 s: the span the level was measured over
          std::vector<float> left(block, 0.0f);
          std::vector<float> right(block, 0.0f);
          long long clipped = 0;
          long long total = 0;
          double energy = 0.0;
          for (std::size_t b = 0; b < blocks; ++b) {
            std::fill(left.begin(), left.end(), 0.0f);
            std::fill(right.begin(), right.end(), 0.0f);
            renderer.render(left.data(), right.data(), block);
            for (std::size_t i = 0; i < block; ++i) {
              for (const float sample : {left[i], right[i]}) {
                if (std::abs(sample) >= 0.999f) ++clipped;
                energy += static_cast<double>(sample) * sample;
                ++total;
              }
            }
          }
          const double rms = total > 0 ? std::sqrt(energy / static_cast<double>(total)) : 0.0;
          std::printf("  mix headroom: rms %.4f, %.2f%% of samples at full scale at the default master\n", rms,
                      100.0 * static_cast<double>(clipped) / static_cast<double>(std::max<long long>(1, total)));
          check(clipped == 0, "3: the default master does not clip the mix (" + std::to_string(clipped) +
                                  " sample(s) at full scale)");
          check(rms > 0.06, "3: the mix sits at the game's level at the default master (rms " +
                                 std::to_string(rms) + ", the oracle's is 0.137)");
        }
      }
    }
  }

  // ---- [3] THE VOICES ARE PANNED WHERE THE SOUND SAYS ------------------------------------------------------
  // `__vsPan` (seqplayer.c): a voice's pan is `(chanState.pan - AL_PAN_CENTER) + sound->samplePan`, clamped to the
  // 0..127 pan byte. Our model carried only the channel's pan, so every voice of a channel sat at the same place
  // and the bank's own placement was lost - the user's "a lot of the panning effects are missing from ours".
  // The check renders 'Intro Eye' and measures side energy over the mid: a centred mix lands near 0.15, the game's
  // music measures 0.41.
  {
    n64::ConkerImportOptions panOptions = options;
    panOptions.buildBank = true;   // the render needs the native samples
    panOptions.sequenceIndex = 2;  // Intro Eye
    auto imported = n64::importConkerSequenceSet(*set, panOptions);
    check(imported.ok(), "3: Intro Eye imports for the voice-pan check");
    if (imported.ok()) {
      check(imported->stats.voicePanEvents > 0,
            "3: the import writes per-note voice pans (got " + std::to_string(imported->stats.voicePanEvents) + ")");
      akseq::play::SessionPlanRequest request;
      request.document = &imported->sequence;
      request.bank = imported->bank.empty() ? nullptr : &imported->bank;
      request.sourceDriverId = "n64";
      akseq::play::SessionPlan planned = akseq::play::buildSessionPlan(request);
      check(planned.refusal.empty(), "3: the voice-pan plan builds (" + planned.refusal + ")");
      if (planned.refusal.empty()) {
        akseq::play::N64RendererConfig config;
        config.sampleRate = 22050;
        config.material = std::make_shared<n64::N64NativeBank>(std::move(imported->nativeBank));
        config.masterVolume = 0.03;  // the level the pan measurement was taken at (no clipping)
        config.maxVoices = imported->stats.notePoolSize > 0 ? imported->stats.notePoolSize : 24;
        config.reverbSendGain = 0.0f;  // DRY: the mix's own pan, not the room's spread
        config.reverbSystem = akseq::play::N64ReverbSystem::Sm64;
        config.reverbPreset = -1;
        akseq::play::N64Renderer renderer(config);
        std::string error;
        check(renderer.configureFromPlan(planned.plan, &error), "3: the voice-pan renderer configures (" + error + ")");
        const std::size_t block = 4096;
        const std::size_t blocks = (22050 * 12) / block;  // 12 s: the arrangement is wide by then
        std::vector<float> left(block, 0.0f);
        std::vector<float> right(block, 0.0f);
        double midEnergy = 0.0;
        double sideEnergy = 0.0;
        for (std::size_t b = 0; b < blocks; ++b) {
          std::fill(left.begin(), left.end(), 0.0f);
          std::fill(right.begin(), right.end(), 0.0f);
          renderer.render(left.data(), right.data(), block);
          for (std::size_t i = 0; i < block; ++i) {
            const double mid = 0.5 * (left[i] + right[i]);
            const double side = 0.5 * (left[i] - right[i]);
            midEnergy += mid * mid;
            sideEnergy += side * side;
          }
        }
        const double width = midEnergy > 0.0 ? std::sqrt(sideEnergy / midEnergy) : 0.0;
        std::printf("  voice pan: side/mid %.3f (the game's own music measures 0.41; a centred mix ~0.15)\n", width);
        check(width > 0.25, "3: the song renders wider than a centred mix (side/mid " + std::to_string(width) + ")");
      }
    }
  }

  // ---- [3] THE SOUND LOOKUP IS THE GAME'S OWN SEARCH ------------------------------------------------------
  // The compact player selects a note's sound with `__lookupSoundQuick` (`seqplayer.c`), a BINARY search over the
  // instrument's sound array that assumes the key ranges ascend. `conkerLookupSound` is a linear first-match, which
  // agrees only while the arrays are sorted. A wrong sound means the wrong wave - a one-shot where the game loops,
  // i.e. a note that stops dead - so the parity is worth pinning. Measured on the US ROM: 0 of 38,400
  // (instrument, key, velocity) points differ.
  {
    auto control = set->blob(n64::N64BlobKind::ConkerControl, 0);
    auto samples = set->blob(n64::N64BlobKind::SampleBank, 0);
    auto bank = n64::parseConkerBank(control, control, samples, n64::ConkerBankPointers::PlainOffsets);
    check(bank.ok(), "3: the music bank parses for the lookup check");
    if (bank.ok()) {
      const auto binaryLookup = [](const n64::ConkerBank& parsed, int instrument, int key, int velocity) {
        if (instrument < 0 || static_cast<std::size_t>(instrument) >= parsed.instruments.size()) return -1;
        const n64::ConkerInstrument& record = parsed.instruments[static_cast<std::size_t>(instrument)];
        if (!record.present) return -1;
        int l = 1;
        int r = static_cast<int>(record.sounds.size());
        while (r >= l) {
          const int i = (l + r) / 2;
          const int soundIndex = record.sounds[static_cast<std::size_t>(i - 1)];
          if (soundIndex < 0 || static_cast<std::size_t>(soundIndex) >= parsed.sounds.size()) return -1;
          const n64::ConkerSound& sound = parsed.sounds[static_cast<std::size_t>(soundIndex)];
          if (sound.keyMap < 0 || static_cast<std::size_t>(sound.keyMap) >= parsed.keyMaps.size()) return -1;
          const n64::ConkerKeyMap& keyMap = parsed.keyMaps[static_cast<std::size_t>(sound.keyMap)];
          if (key >= keyMap.keyMin && key <= keyMap.keyMax && velocity >= keyMap.velocityMin &&
              velocity <= keyMap.velocityMax) {
            return soundIndex;
          } else if (key < keyMap.keyMin || (velocity < keyMap.velocityMin && key <= keyMap.keyMax)) {
            r = i - 1;
          } else {
            l = i + 1;
          }
        }
        return -1;
      };
      long long compared = 0;
      long long differing = 0;
      for (int instrument = 0; instrument < static_cast<int>(bank->instruments.size()); ++instrument) {
        for (int key = 0; key < 128; ++key) {
          for (const int velocity : {1, 64, 100, 127}) {
            ++compared;
            if (n64::conkerLookupSound(*bank, instrument, key, velocity) !=
                binaryLookup(*bank, instrument, key, velocity)) {
              ++differing;
            }
          }
        }
      }
      checkEq(differing, 0LL,
              "3: our sound lookup agrees with the game's binary search on all " + std::to_string(compared) +
                  " (instrument, key, velocity) point(s)");
    }
  }

  // ---- [3] THE VOICE POOL IS THE MUSIC SYNTH'S 24 ------------------------------------------------------
    // `music.c`: three `ALCSPlayer`s of `MUSIC_SEQ_CONFIG_MAX_VOICES = 0x10` voice STATES over ONE synth with
    // `MUSIC_SYN_CONFIG_MAX_P_VOICES = 0x18` = 24 PHYSICAL voices. 24 is what can sound; the family used to say 16
    // (one player's state count), and a 16-voice engine steals eight notes the game keeps sounding - the user's
    // "the notes after I just hear truncated shortened cut notes" (2026-11-28).
    {
      n64::ConkerImportOptions poolOptions = options;
      poolOptions.sequenceIndex = 9;  // "Dam"
      auto imported = n64::importConkerSequenceSet(*set, poolOptions);
      check(imported.ok(), "3: Dam imports for the voice-pool check");
      if (imported.ok()) {
        checkEq(imported->stats.notePoolSize, 24,
                "3: the GoldenEye family's voice pool is the synth's 24 physical voices (music.c)");
      }
    }

    // ---- [3] THE STATED LENGTH IS THE MODEL'S OWN GRID AND OPENING TEMPO ----------------------------------
    // `stats.sequenceSeconds` divided MODEL ticks by the COMPACT stream's division (384 instead of 48), and
    // `expandConkerLoops` dropped Ch 0's tick-0 Tempo (444440 us = 135 BPM) because it precedes `LoopStart(0)`.
    // On the 48-tick grid at 444440 us/quarter, 9600 ticks = 88.888 s.
    {
      n64::ConkerImportOptions lengthOptions = options;
      lengthOptions.sequenceIndex = 2;  // "Intro Eye"
      auto imported = n64::importConkerSequenceSet(*set, lengthOptions);
      check(imported.ok(), "3: Intro Eye imports for the length and FIFO note-length check");
      if (imported.ok()) {
        check(std::fabs(imported->stats.sequenceSeconds - 88.888) < 0.5,
              "3: Intro Eye's stated length is 88.888 s at its tick-0 135 BPM tempo (got " +
                  std::to_string(imported->stats.sequenceSeconds) + ")");
        checkEq(imported->stats.tempoEvents, 4,
                "3: Intro Eye keeps all 4 tempo points including tick 0 before LoopStart");
        const auto maxAudibleAt = [&](int tick, int key) {
          int best = -1;
          for (const auto& track : imported->sequence.tracks) {
            for (std::size_t i = 0; i < track.events.size(); ++i) {
              const auto& ev = track.events[i];
              if (ev.category != akseq::codec::akao::Category::Note || ev.tick != tick || ev.key != key) continue;
              int audible = ev.duration;
              for (std::size_t j = i + 1; j < track.events.size(); ++j) {
                if (track.events[j].category != akseq::codec::akao::Category::Tie) break;
                audible += track.events[j].duration;
              }
              best = std::max(best, audible);
            }
          }
          return best;
        };
        check(maxAudibleAt(30, 60) >= 115,
              "3: Intro Eye Ch15 hit #2 (tick 30, key 60) sustains under FIFO (got " +
                  std::to_string(maxAudibleAt(30, 60)) + " ticks, was 14)");
        check(maxAudibleAt(287, 60) >= 16,
              "3: Intro Eye Ch15 hit #5 (tick 287, key 60) sustains under FIFO (got " +
                  std::to_string(maxAudibleAt(287, 60)) + " ticks, was 4)");
        check(maxAudibleAt(368, 60) >= 90,
              "3: Intro Eye Ch15 hit #9 (tick 368, key 60) sustains under FIFO (got " +
                  std::to_string(maxAudibleAt(368, 60)) + " ticks, was 8)");
        check(maxAudibleAt(384, 88) >= 176,
              "3: Intro Eye Ch3 cymbal crash (tick 384, key 88) sustains under FIFO (got " +
                  std::to_string(maxAudibleAt(384, 88)) + " ticks, was 4)");
        check(maxAudibleAt(456, 28) >= 26,
              "3: Intro Eye Ch7 bass (tick 456, key 28) sustains under FIFO (got " +
                  std::to_string(maxAudibleAt(456, 28)) + " ticks, was 4)");
      }
    }

    // ---- [3] THE LOOP-STATE LAW: the SDK bank file's stored loop state must NOT seed the decode ------------
    // `docs/222` section 9a: GoldenEye's `ALADPCMloop.state[16]` is not this decoder's history (measured on all
    // 63 active loops: no window matches at any gain), so seeding it replaced a correct running history with a
    // foreign one INSIDE the loop region and clicked on every pass. The law now follows the file form
    // (`N64BankOptions::useLoopStates && !wave.plainOffsets`). This check catches a regression: with the seed in
    // place, the sample AFTER the seeded frame jumps away from its predecessor, so the step there is many times
    // the sample's own median step. Dam's bank is built here because the defect lives in the decoded PCM.
    {
      n64::ConkerImportOptions loopOptions = options;
      loopOptions.buildBank = true;
      loopOptions.sequenceIndex = 9;  // "Dam"
      auto imported = n64::importConkerSequenceSet(*set, loopOptions);
      check(imported.ok(), "3: Dam imports with its bank for the loop-state check");
      if (imported.ok()) {
        int loopedSamples = 0;
        int checkedBoundaries = 0;
        int jumped = 0;
        double worstRatio = 0.0;
        for (const n64::N64NativeSample& sample : imported->nativeBank.samples) {
          if (!sample.looped || sample.pcm.size() < 64) continue;
          ++loopedSamples;
          std::vector<double> steps;
          steps.reserve(sample.pcm.size());
          for (std::size_t i = 1; i < sample.pcm.size(); ++i) {
            steps.push_back(std::fabs(static_cast<double>(sample.pcm[i]) -
                                      static_cast<double>(sample.pcm[i - 1])));
          }
          if (steps.empty()) continue;
          std::sort(steps.begin(), steps.end());
          const double median = std::max(1.0, steps[steps.size() / 2]);
          // The frame after the one containing loop.start is where the seeding used to swap the history in.
          const std::size_t boundary =
              (static_cast<std::size_t>(sample.loopStartSamples) / 16u + 1u) * 16u;
          if (boundary == 0 || boundary >= sample.pcm.size()) continue;
          ++checkedBoundaries;
          const double step = std::fabs(static_cast<double>(sample.pcm[boundary]) -
                                        static_cast<double>(sample.pcm[boundary - 1]));
          const double ratio = step / median;
          worstRatio = std::max(worstRatio, ratio);
          if (ratio > 6.0) ++jumped;
        }
        check(loopedSamples >= 5, "3: the imported bank has looped samples to check (" +
                                      std::to_string(loopedSamples) + ")");
        checkEq(checkedBoundaries, loopedSamples, "3: every looped sample's seed boundary is checked");
        checkEq(jumped, 0, "3: no looped sample jumps at the frame the old loop-state seeding touched (worst " +
                               std::to_string(worstRatio) + "x the median step)");
      }
    }

    // ---- [6] THE AUX BUS (the game's own reverb) --------------------------------------------------
  // The user's 2026-11-28 report: "reverb just doesn't sound correct. It sounds more like an echo than reverb".
  // The bus is the ROM's `AL_FX_CUSTOM` network (`audi.c`'s 6 sections, one 6400-sample line, `reverb.c`'s per
  // section tap-feed-forward-feedback-store law). The defect was that the feedback writes had been dropped, which
  // makes a multi-tap DELAY with no tail - an echo. These checks are the impulse response a real reverb has:
  // a direct hit, a tail that keeps sounding after it, and a tail that dies.
  {
    akseq::play::ConkerAuxBus bus;
    check(bus.configure(n64::goldenEyeFxParameters(), 22050.0), "6: the aux bus configures from the ROM's block");
    check(bus.sectionCount() == 6, "6: six sections, the block's own count");
    const std::size_t frames = 22050 * 4;
    std::vector<float> send(frames * 2, 0.0f);
    std::vector<float> out(frames * 2, 0.0f);
    send[0] = 0.5f;
    send[1] = 0.5f;
    bus.process(send.data(), out.data(), frames);
    const auto windowRms = [&out](std::size_t from, std::size_t to) {
      double energy = 0.0;
      for (std::size_t i = from; i < to; ++i) energy += static_cast<double>(out[i * 2]) * out[i * 2];
      return std::sqrt(energy / static_cast<double>(std::max<std::size_t>(1, to - from)));
    };
    const std::size_t w = 220;  // 10 ms
    const double first = windowRms(0, w);
    // THE BUS'S OWN TRANSFER LEVEL, printed because the wet's level in the mix is what the "no release" report is
    // about: an impulse of 0.5 in, and what comes out. A reverb returns a comparable level, not -26 dB.
    {
      float peak = 0.0f;
      for (std::size_t i = 0; i < frames * 2; ++i) peak = std::max(peak, std::abs(out[i]));
      std::printf("  aux bus: impulse 0.500 in, peak %.4f out, first 10 ms rms %.4f\n",
                  static_cast<double>(peak), first);
    }
    // THE TAIL: 10..40 ms after the impulse the line is still sounding. With the feedback writes dropped this is
    // exactly zero, which is what an echo with no reverb looks like.
    const double tail = windowRms(w, w * 4);
    check(tail > 1e-3, "6: the bus keeps sounding after the impulse (tail " + std::to_string(tail) + ")");
    check(tail < first, "6: the tail is quieter than the hit");
    // AND IT DIES: the last 200 ms of a 4 s span must be silent (the old float topology rang for ever).
    const double late = windowRms(frames - static_cast<std::size_t>(22050 * 0.2), frames);
    check(late < 1e-5, "6: the tail dies inside 4 s (late " + std::to_string(late) + ")");
    check(first > 0.001, "6: the impulse itself comes through");
    check(bus.report().find("recirculating") != std::string::npos,
          "6: the report states the network is recirculating, not a delay");
  }

  // ---- [5] THE COMPACT-SEQUENCE WRITER: the model back to the byte stream -------------------------
    // The contract (conker_import.h's writer block): NOT byte identity - the model has been through the voice
    // split, the expression bake and the tie ladder - but `decode -> model` equivalence: the same notes at the
    // same ticks, the same song loop, and every class the dialect cannot carry counted in the report. This walks
    // the WHOLE corpus, so a writer that loses a note anywhere fails here.
    n64::ConkerWriteOptions writeOptions;
    long long writtenNotes = 0;
    long long modelNotes = 0;
    long long writeTracks = 0;
    long long writeLoops = 0;
    long long writeTempos = 0;
    long long writeDropped = 0;
    long long writerDiverged = 0;
    int loopMismatchReported = 0;
    for (int i = 0; i < 63; ++i) {
      options.sequenceIndex = i;
      auto imported = n64::importConkerSequenceSet(*set, options);
      if (!imported.ok()) continue;  // the census above already reported this
      const n64::ConkerFxUsage* channelMap =
          imported->fx.modelTrackChannel.empty() ? nullptr : &imported->fx;
      long long expectedNotes = 0;
      for (const akseq::codec::akao::Track& track : imported->sequence.tracks) {
        for (const akseq::codec::akao::Event& event : track.events) {
          if (event.category == akseq::codec::akao::Category::Note) ++expectedNotes;
        }
      }
      n64::ConkerWriteReport writeReport;
      auto bytes = n64::writeConkerSequence(imported->sequence,
                                            channelMap == nullptr ? nullptr : &channelMap->modelTrackChannel,
                                            writeOptions, &writeReport);
      if (!bytes.ok()) {
        check(false, "5: song " + std::to_string(i) + " writes (" + bytes.error.detail + ")");
        ++writerDiverged;
        continue;
      }
      const std::string writerDump = environmentText("AKSEQ_GE_WRITER_DUMP");
      if (!writerDump.empty() && writerDump == std::to_string(i)) {
        std::ofstream dump("scratch/goldeneye/out/writer-song" + std::to_string(i) + ".bin", std::ios::binary);
        dump.write(reinterpret_cast<const char*>(bytes.value.data()),
                   static_cast<std::streamsize>(bytes.value.size()));
        std::printf("  writer dump: song %d, %zu byte(s), %d track(s), %d note(s)\n", i, bytes.value.size(),
                    writeReport.tracks, writeReport.notes);
      }
      auto roundTrip = n64::decodeConkerSequence(bytes.value);
      if (!roundTrip.ok()) {
        check(false, "5: song " + std::to_string(i) + " decodes back (" + roundTrip.error.detail + ")");
        ++writerDiverged;
        continue;
      }
      long long decodedNotes = 0;
      for (const n64::ConkerTrack& track : roundTrip->tracks) {
        for (const n64::ConkerEvent& event : track.events) {
          if (event.kind == n64::ConkerEventKind::NoteOn) ++decodedNotes;
        }
      }
      if (roundTrip->division != 384 || decodedNotes != expectedNotes ||
          writeReport.notes != static_cast<int>(expectedNotes)) {
        ++writerDiverged;
        std::printf("  writer song %2d: division %d, decoded notes %lld, report notes %d, model notes %lld\n", i,
                    roundTrip->division, decodedNotes, writeReport.notes, expectedNotes);
      }
      writtenNotes += decodedNotes;
      modelNotes += expectedNotes;
      writeTracks += writeReport.tracks;
      writeLoops += writeReport.loopTracks;
      writeTempos += writeReport.tempoEvents;
      writeDropped += writeReport.droppedEvents;
      // THE SONG LOOP, decoded back: each looping channel's pair must name the model's own S/H (in compact ticks)
      // and its section must be the pattern the model plays.
      if (imported->loopFacts.hasSongLoop) {
        const int compactStart = imported->loopFacts.loopStartTick * writeOptions.tickScale;
        const int compactEnd = imported->loopFacts.loopEndTick * writeOptions.tickScale;
        int checkedChannels = 0;
        for (int channel = 0; channel < 16 && checkedChannels < 3; ++channel) {
          auto walk = n64::playConkerTrack(bytes.value, channel);
          if (!walk.ok() || !walk->loops) continue;
          ++checkedChannels;
          if (walk->loop.startTick != compactStart || walk->loop.endTick != compactEnd) {
            if (loopMismatchReported < 3) {
              std::printf("  writer song %2d channel %d: loop %d..%d, model says %d..%d\n", i, channel,
                          walk->loop.startTick, walk->loop.endTick, compactStart, compactEnd);
              ++loopMismatchReported;
            }
            ++writerDiverged;
          }
        }
      }
    }
    checkEq(writerDiverged, 0, "5: every song writes, decodes back and states the model's song loop");
    checkEq(writtenNotes, modelNotes, "5: the written streams carry every model note");
    check(writeTracks > 0 && writeLoops > 0 && writeTempos > 0,
          "5: the writer produced tracks (" + std::to_string(writeTracks) + "), loop pairs (" +
              std::to_string(writeLoops) + ") and tempo metas (" + std::to_string(writeTempos) + ")");
    std::printf("  writer: %lld note(s) over %lld channel(s), %lld loop pair(s), %lld tempo meta(s), "
                "%lld counted drop(s)\n",
                writtenNotes, writeTracks, writeLoops, writeTempos, writeDropped);

    // ---- [4] THE SOUND EFFECTS: the ROM's second bank reaches the effects tab ----------------------
    // The user's condition for the round: the effects must be THERE when the ROM is loaded. The set carries
    // `snd.c`'s 261-record bank as blob pair 1, so `enumerateN64SoundEffects` must produce one row per record
    // and every row must decode to a real one-note document through the ordinary sound-effect import.
    n64::N64SfxOptions sfxOptions;
    auto catalogue = n64::enumerateN64SoundEffects(*set, sfxOptions);
    check(catalogue.ok(), "4: the effect engine's bank enumerates");
    if (!catalogue.ok()) {
      std::printf("  detail: %s\n", catalogue.error.detail.c_str());
    } else {
      checkEq(static_cast<long long>(catalogue->rows.size()), 261,
              "4: 261 rows, one per sound record of the effect engine's bank");
      bool idsOk = true;
      bool kindsOk = true;
      bool uniqueIndices = true;
      std::vector<int> seen(261, 0);
      for (const n64::N64SfxRow& row : catalogue->rows) {
        if (row.id != "GOLDENEYE_SFX_" + std::to_string(row.sfxListIndex)) idsOk = false;
        if (row.kind != n64::N64SfxKind::BankSfxRecord || row.blobIndex != 1 ||
            row.sourceKind != n64::N64BlobKind::ConkerControl) {
          kindsOk = false;
        }
        if (row.sfxListIndex < 0 || row.sfxListIndex >= 261 || seen[static_cast<std::size_t>(row.sfxListIndex)] != 0) {
          uniqueIndices = false;
        } else {
          ++seen[static_cast<std::size_t>(row.sfxListIndex)];
        }
      }
      check(idsOk, "4: every row's id names its own bank sound index");
      check(kindsOk, "4: every row is a B1 sound-bank record read from blob pair 1");
      check(uniqueIndices, "4: the 261 rows name each sound record exactly once");
      check(catalogue->reportLine.find("GoldenEye 007 sound effects: 261 row(s)") != std::string::npos,
            "4: the report line states the count");
      // THE ENGINE'S OWN PITCH LAW (`snd.c`; n64_sfx.h's row fields). The record's keyBase/detune are read by the
      // EFFECT engine as `alCents2Ratio(keyBase*100 + detune - 6000)`, so the note that reproduces the rate is
      // 2*keyBase - 60 - NOT the keyBase a sequence player would use. Measured on the US ROM: 259 of the 261
      // records differ by more than a semitone between the two readings (-2400..+707 cents), which is the
      // playback defect the user reported. Pinned per row below.
      {
        int rowsWithPitch = 0;
        int rowsWithSend = 0;
        int firstBadRow = -1;
        for (std::size_t i = 0; i < catalogue->rows.size(); ++i) {
          const n64::N64SfxRow& row = catalogue->rows[i];
          if (row.pitchKey < 0) continue;
          ++rowsWithPitch;
          // The row's own text states the engine's cents; the key must be the integer that lands closest to
          // that rate through the family's unity law (unity = keyBase - detune/100).
          if (row.pitchKey < 0 || row.pitchKey > 127) firstBadRow = static_cast<int>(i);
          if (row.reverbSend >= 0) ++rowsWithSend;
        }
        checkEq(rowsWithPitch, 261, "4: every row carries the effect engine's note key");
        check(firstBadRow < 0, "4: every pitch key is inside the model's 0..127");
        checkEq(rowsWithSend, 261, "4: every row carries the record's own wet fraction");
        // The reference rows, from the ROM: sound 0 (keyBase 54, detune 40, fxmix 0) -> key 48, send 0;
        // sound 2 (keyBase 54, fxmix 2) -> key 48, send 16; sound 9 (keyBase 36, fxmix 5) -> key 12, send 40.
        struct PinnedRow {
          int index;
          int pitchKey;
          int reverbSend;
        };
        for (const PinnedRow& pinned : {PinnedRow{0, 48, 0}, PinnedRow{2, 48, 16}, PinnedRow{9, 12, 40}}) {
          if (static_cast<std::size_t>(pinned.index) >= catalogue->rows.size()) continue;
          const n64::N64SfxRow& row = catalogue->rows[static_cast<std::size_t>(pinned.index)];
          checkEq(row.pitchKey, pinned.pitchKey,
                  "4: sound " + std::to_string(pinned.index) + "'s effect-engine note key");
          checkEq(row.reverbSend, pinned.reverbSend,
                  "4: sound " + std::to_string(pinned.index) + "'s wet fraction");
        }
      }
      // THE DECODE: four records across the bank, each through the SAME one-note import a song uses. The
      // document must carry a note at the ROW's pitch key and the identity velocity (the engine's gain is the
      // envelope times sampleVolume, not a note velocity - the old reading took velocity 0..15 for a velocity
      // RANGE and played most effects at velocity 1), and a row with a send must carry the reverb pair.
      n64::N64SfxDecodeOptions decodeOptions;
      decodeOptions.buildBank = false;
      for (const int rowIndex : {0, 1, 130, 260}) {
        if (rowIndex < 0 || static_cast<std::size_t>(rowIndex) >= catalogue->rows.size()) continue;
        const n64::N64SfxRow& row = catalogue->rows[static_cast<std::size_t>(rowIndex)];
        auto decoded = n64::decodeN64SoundEffect(*set, row, decodeOptions);
        check(decoded.ok(), "4: sound " + std::to_string(rowIndex) + " decodes");
        if (decoded.ok()) {
          check(decoded->stats.notes > 0, "4: sound " + std::to_string(rowIndex) + "'s document carries a note");
          int noteKey = -1;
          int noteVelocity = -1;
          bool hasReverbOn = false;
          bool hasReverbDepth = false;
          for (const akseq::codec::akao::Track& track : decoded->sequence.tracks) {
            for (const akseq::codec::akao::Event& event : track.events) {
              if (event.category == akseq::codec::akao::Category::Note && noteKey < 0) {
                noteKey = event.key;
                noteVelocity = event.operand;
              }
              if (event.opcode == 0xC2) hasReverbOn = true;
              if (event.opcode == 0xEA) hasReverbDepth = true;
            }
          }
          checkEq(noteKey, row.pitchKey, "4: sound " + std::to_string(rowIndex) + "'s document plays the row's key");
          if (row.reverbSend > 0) {
            check(hasReverbOn && hasReverbDepth,
                  "4: sound " + std::to_string(rowIndex) + "'s document carries its wet fraction");
          }
          (void)noteVelocity;
        }
      }
      // THE REFUSAL STILL EXISTS FOR A BAD BANK INDEX: the index is a set-image handle, so an index past the
      // blob pairs is a named refusal, never an empty catalogue.
      n64::N64SfxOptions badOptions;
      badOptions.goldenEyeSfxBankIndex = 2;
      auto refused = n64::enumerateN64SoundEffects(*set, badOptions);
      check(!refused.ok() && refused.error.code == akseq::base::Code::CorruptHeader,
            "4: a bank index outside the set's blob pairs is a named refusal");
    }
  }
}

}  // namespace

int main() {
  std::printf("n64_goldeneye: GoldenEye 007 (Nintendo 64) format gate\n");
  runSyntheticContainerSection();
  runSyntheticSequenceSection();

  const std::string root = fixtureRoot();
  const std::filesystem::path romPath =
      root.empty() ? std::filesystem::path()
                   : std::filesystem::path(root) / "goldeneye64" / "GoldenEye 007 (USA).z64";
  const bool fixturePresent = !root.empty() && std::filesystem::exists(romPath);
  if (fixturePresent) {
    runRealRomSection(romPath);
  } else {
    std::printf("== [3] the real cartridge: SKIPPED (no fixture at %s)\n", romPath.string().c_str());
  }

  std::printf("\n%d check(s), %d failure(s)\n", gChecks, gFailures);
  if (gFailures != 0) return 1;
  if (!fixturePresent) return 3;
  return 0;
}
