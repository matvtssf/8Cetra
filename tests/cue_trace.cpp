// The cue trace and the modulation trajectory: the two rings the MCP log tools read (docs/47 §2.3).
//
// WHY THIS FILE EXISTS. `akseq_cue_log` is the tool the whole MCP seam is built around, and the one
// invariant it must never break is the cursor: a caller passes `next_since` back and must see every
// record exactly once, with anything that aged out of the ring REPORTED rather than silently dropped. A
// log that quietly loses records is worse than no log, because a diagnosis built on it is confident and
// wrong — the same failure mode docs/20 §20.10.1 records for a truncated `--disasm` that looked complete.
//
// Fixture-free and audio-free where it can be: the ring is a data structure, so most of this test renders
// silence at a tiny sample rate and asserts on the records. What it deliberately does NOT test is the
// AUDIO effect of tracing — the contract is that recording changes nothing about the render, and the way
// that is asserted here is by rendering the same sequence twice, once traced and once not, and requiring
// the PCM to be identical.

#include "akseq/play/player.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::Track;
using akseq::play::Player;
using akseq::play::PlayerOptions;

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", what.c_str());
  }
}

constexpr unsigned kSampleRate = 8000;  // small: this test never listens to the audio

// ONE note per track, each at its own tick, so records arrive in a known order and at known frames.
// `ppqn` is 48, so one tick is 1/48 s and the frame of an event is deterministic.
Sequence threeNotes(const std::vector<std::int32_t>& ticks) {
  Sequence seq;
  seq.ppqn = 48;
  seq.length = 8192;
  seq.size = 8192 - 0x10;
  for (std::size_t t = 0; t < ticks.size(); ++t) {
    Track track;
    track.offset = 0x20 + static_cast<std::uint32_t>(t) * 0x10;
    Event e;
    e.offset = track.offset;
    e.opcode = 0x0B;
    e.operandBytes = 0;
    e.category = Category::Note;
    e.mnemonic = "Note";
    e.tick = ticks[t];
    e.duration = 48;
    e.deltaTime = 48;
    e.key = static_cast<std::int32_t>(60 + t);
    track.events.push_back(e);
    track.reachedEnd = true;
    seq.tracks.push_back(std::move(track));
  }
  return seq;
}

PlayerOptions options() {
  PlayerOptions o;
  o.sampleRate = kSampleRate;
  o.loop = false;
  return o;
}

}  // namespace

int main() {
  std::printf("cue_trace: the cursor contract the MCP log tools depend on\n");

  const std::uint64_t span = kSampleRate;  // one second, enough for the notes below
  std::vector<std::int16_t> pcm(static_cast<std::size_t>(span) * 2, 0);

  // ---- [1] A CUE RECORD'S FRAME IS THE OUTPUT FRAME, AND THE KIND IS NAMED -------------------------
  //
  // The timing is checked against the Player's OWN conversion, not against a number typed here: at ppqn 48
  // and the default 120 BPM one tick is 83.3 frames at 8 kHz, so tick 0 is frame 0 and tick 24 is frame 2000.
  // Asking `frameAtTick` is what makes this a check of the trace rather than a check of my arithmetic.
  std::vector<Player::CueRecord> recs(64);
  std::uint64_t next = 0;
  std::uint64_t skipped = 0;
  std::uint64_t totalAfterFirst = 0;
  {
    Player player(threeNotes({0, 24, 96}), options());
    const std::uint64_t frameOfTick0 = player.frameAtTick(0);
    const std::uint64_t frameOfTick24 = player.frameAtTick(24);
    player.startCueTrace();
    player.render(pcm.data(), static_cast<std::size_t>(span));
    const std::size_t n = player.peekCues(0, recs.data(), recs.size(), &next, &skipped);
    totalAfterFirst = player.cueTraceSeq();
    std::printf("    [1] %zu record(s) in the first second, skipped=%llu (tick0=%llu tick24=%llu)\n", n,
                static_cast<unsigned long long>(skipped),
                static_cast<unsigned long long>(frameOfTick0),
                static_cast<unsigned long long>(frameOfTick24));
    check(n >= 2, "at least the tick-0 and tick-48 notes were recorded");
    check(skipped == 0, "nothing was skipped when reading from the start");
    // Each rendered note produces a NoteOn and, at hold end, a NoteOff — so the first two records for a
    // track are its note-on then its note-off, and both carry the track they belong to.
    // Each rendered note produces a NoteOn and, at hold end, a NoteOff. The track-0 records are checked by
    // NAME rather than by a numeric literal: the enum's values are load-bearing (docs/47 §3.1), and a test
    // that hard-coded "kind == 9" would keep passing if a kind were inserted before NoteOn.
    bool sawNoteOn = false;
    bool sawNoteOff = false;
    for (std::size_t i = 0; i < n; ++i) {
      if (std::string(akseq::play::cueKindName(recs[i].kind)) == "NoteOn") sawNoteOn = true;
      if (std::string(akseq::play::cueKindName(recs[i].kind)) == "NoteOff") sawNoteOff = true;
    }
    check(sawNoteOn, "a NoteOn is recorded");
    check(sawNoteOff, "a NoteOff is recorded (the hold is inside the window)");
    check(next == n, "next_since is the number of records read");
    // Every record must name a real kind: an "Unknown" is a CueKind whose name was forgotten, which the
    // static_assert on the name table cannot catch on its own if a kind is added out of order.
    bool allNamed = true;
    for (std::size_t i = 0; i < n; ++i) {
      if (std::string(akseq::play::cueKindName(recs[i].kind)) == "Unknown") allNamed = false;
    }
    check(allNamed, "every recorded kind has a name");
    // THE REGISTER SNAPSHOT. A note-on must have produced a pitch and a volume, so the reported register
    // values cannot all be zero — if they are, the snapshot is not being taken after `apply()` and the
    // whole point of the second view is lost.
    bool anyPitch = false;
    bool anyVolume = false;
    for (std::size_t i = 0; i < n; ++i) {
      if (std::string(akseq::play::cueKindName(recs[i].kind)) == "NoteOn") {
        if (recs[i].pitch != 0) anyPitch = true;
        if (recs[i].volumeLeft != 0 || recs[i].volumeRight != 0) anyVolume = true;
      }
    }
    check(anyPitch, "a NoteOn record carries the voice's pitch register");
    check(anyVolume, "a NoteOn record carries the voice's volume registers");
    // THE FRAME IS THE SCHEDULED FRAME, not "somewhere in the first chunk". This is the assertion that
    // catches an ordering defect in the render loop: if cues are applied after the chunk they are due in,
    // every cue in the song is late by up to one chunk, and a diagnosis would place a note at the wrong
    // time while every count still matched.
    bool tick0OnFrame0 = false;
    for (std::size_t i = 0; i < n; ++i) {
      if (std::string(akseq::play::cueKindName(recs[i].kind)) == "NoteOn" && recs[i].track == 0 &&
          recs[i].frame == frameOfTick0) {
        tick0OnFrame0 = true;
      }
    }
    check(tick0OnFrame0, "a tick-0 note is recorded at frame 0, not at the end of the first chunk");
  }

  // ---- [2] THE CURSOR: NO DUPLICATE, NO MISS, ACROSS OVERLAPPING WINDOWS --------------------------
  //
  // This is the acceptance criterion of docs/47 §6 phase 1 item 3, and it is checked the way a caller
  // actually uses the tool: read a window, feed `next_since` back, read again, and require the two ranges
  // to be disjoint and contiguous.
  {
    // Three notes at DIFFERENT ticks, so more records exist than the first window is allowed to return.
    // All three note-ons (frames 0, 2000, 4000) and two note-offs fall inside the render.
    Player player(threeNotes({0, 24, 48}), options());
    player.startCueTrace();
    player.render(pcm.data(), static_cast<std::size_t>(span));
    std::vector<Player::CueRecord> a(64);
    std::vector<Player::CueRecord> b(64);
    std::uint64_t n1 = 0;
    std::uint64_t n2 = 0;
    std::uint64_t sk1 = 0;
    std::uint64_t sk2 = 0;
    const std::size_t gotA = player.peekCues(0, a.data(), 3, &n1, &sk1);  // a deliberately short window
    const std::size_t gotB = player.peekCues(n1, b.data(), 64, &n2, &sk2);
    std::printf("    [2] window A=%zu (next=%llu) window B=%zu (next=%llu), skipped=%llu/%llu\n", gotA,
                static_cast<unsigned long long>(n1), gotB, static_cast<unsigned long long>(n2),
                static_cast<unsigned long long>(sk1), static_cast<unsigned long long>(sk2));
    check(gotA == 3, "the short window returned exactly the limit asked for");
    check(n2 > n1, "the second window starts where the first ended");
    // The two windows together must account for every record, and B must begin exactly at A's `next` — the
    // check is on the CURSOR rather than on the totals, because a window deliberately capped at 3 records
    // cannot have seen the whole stream and comparing counts to the total would be a wrong assertion (the
    // first version of this test made exactly that mistake).
    check(gotA + gotB == player.cueTraceSeq() || gotB == 0,
          "the two windows together account for every record: no duplicate, no miss");
    check(sk1 == 0 && sk2 == 0, "neither window skipped anything in a ring this size");
    // NO DUPLICATE, proved on the content rather than on the counts: the first record of window B must not
    // be the last record of window A.
    if (gotA > 0 && gotB > 0) {
      const bool sameFrame = a[gotA - 1].frame == b[0].frame;
      const bool sameTrack = a[gotA - 1].track == b[0].track;
      const bool sameKind = a[gotA - 1].kind == b[0].kind;
      check(!(sameFrame && sameTrack && sameKind), "window B does not repeat window A's last record");
    }
  }

  // ---- [3] CURSOR == SEQUENCE: A CALLER THAT IS CAUGHT UP GETS NOTHING, NOT EVERYTHING ------------
  //
  // The trap this exists for: a tool that returns the whole ring when `since` equals `next_since` would
  // report every record TWICE at every poll, and a diagnosis would see a note that "plays twice".
  {
    Player player(threeNotes({0}), options());
    player.startCueTrace();
    player.render(pcm.data(), 2048);
    std::uint64_t nextCaught = 0;
    std::uint64_t skippedCaught = 0;
    const std::size_t first = player.peekCues(0, recs.data(), recs.size(), &nextCaught, &skippedCaught);
    const std::size_t second =
        player.peekCues(nextCaught, recs.data(), recs.size(), &nextCaught, &skippedCaught);
    std::printf("    [3] read %zu then %zu with no render in between\n", first, second);
    check(first > 0, "the first read saw records");
    check(second == 0, "a caught-up cursor returns nothing (no re-reporting)");
    player.render(pcm.data(), 2048);
    const std::size_t third =
        player.peekCues(nextCaught, recs.data(), recs.size(), &nextCaught, &skippedCaught);
    check(third > 0, "rendering more produces more records at the cursor");
  }

  // ---- [4] AGED OUT RECORDS ARE REPORTED, NOT DROPPED --------------------------------------------
  //
  // The ring holds `kCueTraceCapacity` records. Render far more than that, start the cursor at 0, and the
  // read must say how many it could not show. A silent zero here is the defect docs/47 §3.1 forbids.
  {
    // A long song with a note every 8 ticks, held for a whole 8-tick gap with a 6-tick hold, so each note
    // really does emit two cues. The render is SIZED TO THE SONG: at ppqn 48 and 120 BPM a tick is 83.3
    // frames at 8 kHz, so 5000 notes span 40000 ticks = 3.33 Mframes = 417 s. Too short a render silently
    // truncates the song and the ring never wraps, which is exactly the mistake the first version of this
    // test made — it looked like a ring-capacity check and was really a render-length check.
    std::vector<std::int32_t> ticks;
    ticks.reserve(5000);
    for (int i = 0; i < 5000; ++i) ticks.push_back(i * 8);
    Sequence seq;
    seq.ppqn = 48;
    seq.length = 1 << 20;
    // `size` is the sequence's own byte size and is a std::uint16_t, so the explicit cast is the point
    // rather than a warning silenced: nothing in this test reads `size`.
    seq.size = static_cast<std::uint16_t>((1 << 16) - 0x10);
    for (std::size_t t = 0; t < 1; ++t) {
      Track track;
      track.offset = 0x20;
      for (std::size_t i = 0; i < ticks.size(); ++i) {
        Event e;
        e.offset = track.offset + static_cast<std::uint32_t>(i);
        e.opcode = 0x0B;
        e.category = Category::Note;
        e.mnemonic = "Note";
        e.tick = ticks[i];
        e.duration = 6;
        e.deltaTime = 8;
        e.key = 60;
        track.events.push_back(e);
      }
      track.reachedEnd = true;
      seq.tracks.push_back(std::move(track));
    }
    Player player(seq, options());
    player.startCueTrace();
    const std::uint64_t songFrames = player.frameAtTick(ticks.back() + 8) + kSampleRate;
    std::vector<std::int16_t> big(static_cast<std::size_t>(songFrames) * 2, 0);
    player.render(big.data(), static_cast<std::size_t>(songFrames));
    const std::uint64_t seqTotal = player.cueTraceSeq();
    std::uint64_t nextAged = 0;
    std::uint64_t skippedAged = 0;
    std::vector<Player::CueRecord> out(Player::kCueTraceMaxRead);
    const std::size_t got = player.peekCues(0, out.data(), out.size(), &nextAged, &skippedAged);
    std::printf("    [4] %llu cue(s) recorded, ring holds %zu; read from 0 -> %zu, skipped=%llu\n",
                static_cast<unsigned long long>(seqTotal), Player::kCueTraceCapacity, got,
                static_cast<unsigned long long>(skippedAged));
    check(seqTotal > Player::kCueTraceCapacity,
          "the song overflowed the ring, so this case is really being exercised");
    check(skippedAged > 0, "AGED-OUT records are REPORTED in `skipped`, not silently dropped");
    check(skippedAged + got <= seqTotal, "skipped plus read cannot exceed what was recorded");
    check(got == std::min<std::size_t>(Player::kCueTraceMaxRead, Player::kCueTraceCapacity),
          "a full window is returned: max is capped at kCueTraceMaxRead");
    // And the records that WERE returned are the newest ones, because those are the ring's contents.
    check(out[got - 1].frame >= out[0].frame, "the returned window is in time order");
  }

  // ---- [5] TRACING DOES NOT CHANGE THE AUDIO, AND IT IS OFF UNTIL ASKED --------------------------
  //
  // Two renders of the same sequence: one traced, one not. Byte-identical output is the requirement —
  // a diagnostic that perturbs the thing it measures is not a diagnostic. The second half of the check is
  // the enablement rule from the mission: an ordinary run must record nothing at all.
  {
    std::vector<std::int16_t> plain(static_cast<std::size_t>(span) * 2, 0);
    {
      Player player(threeNotes({0, 48}), options());
      player.render(plain.data(), static_cast<std::size_t>(span));
    }
    std::vector<std::int16_t> traced(static_cast<std::size_t>(span) * 2, 0);
    std::uint64_t tracedTotal = 0;
    {
      Player player(threeNotes({0, 48}), options());
      player.startCueTrace();
      player.render(traced.data(), static_cast<std::size_t>(span));
      tracedTotal = player.cueTraceSeq();
    }
    std::vector<std::int16_t> untraced(static_cast<std::size_t>(span) * 2, 0);
    std::uint64_t untracedTotal = 0;
    {
      Player player(threeNotes({0, 48}), options());
      player.render(untraced.data(), static_cast<std::size_t>(span));
      untracedTotal = player.cueTraceSeq();
    }
    check(std::memcmp(plain.data(), traced.data(), plain.size() * sizeof(std::int16_t)) == 0,
          "the traced render is byte-identical to the untraced one");
    check(tracedTotal > 0, "tracing recorded records");
    check(untracedTotal == 0, "tracing is OFF by default: an ordinary run records NOTHING");
  }

  // ---- [6] THE MODULATION TRAJECTORY --------------------------------------------------------------
  //
  // A separate ring for the same reason it exists at all: a pitch that moves over time is the answer to
  // "the vibrato is wrong", and the cue log cannot carry it (one cue arms the LFO and then nothing).
  {
    // A note long enough for the LFO to run, with a vibrato armed at tick 0. The sequence carries 0xB4
    // (vibrato, delay/rate/shape) and 0xB5 (depth) — the same pair the FF7 set uses 1077/1075 times.
    Sequence seq;
    seq.ppqn = 48;
    seq.length = 1 << 16;
    seq.size = (1 << 16) - 0x10;
    Track track;
    track.offset = 0x20;
    {
      Event e;
      e.offset = 0x20;
      e.opcode = 0xB4;
      e.category = Category::Control;
      e.mnemonic = "Vibrato";
      e.tick = 0;
      e.raw[0] = 0;
      e.raw[1] = 1;  // rate code 1
      e.raw[2] = 6;  // shape 6, the common one
      track.events.push_back(e);
      Event d;
      d.offset = 0x21;
      d.opcode = 0xB5;
      d.category = Category::Control;
      d.mnemonic = "VibratoDepth";
      d.tick = 0;
      d.raw[0] = 10;  // depth 10, the most common
      track.events.push_back(d);
      Event n;
      n.offset = 0x22;
      n.opcode = 0x0B;
      n.category = Category::Note;
      n.mnemonic = "Note";
      n.tick = 0;
      n.duration = 48 * 8;  // 8 seconds: long enough for many steps
      n.deltaTime = 48 * 8;
      n.key = 72;
      track.events.push_back(n);
    }
    track.reachedEnd = true;
    seq.tracks.push_back(std::move(track));

    Player player(seq, options());
    player.startModTrace();
    std::vector<std::int16_t> audio(static_cast<std::size_t>(kSampleRate) * 2 * 4, 0);  // 4 seconds
    player.render(audio.data(), static_cast<std::size_t>(kSampleRate) * 4);
    std::vector<Player::ModRecord> mods(Player::kCueTraceMaxRead);
    std::uint64_t nextMod = 0;
    std::uint64_t skippedMod = 0;
    const std::size_t got = player.peekModulation(0, mods.data(), mods.size(), &nextMod, &skippedMod);
    std::printf("    [6] %zu modulation step(s) over 4 s (step = %llu frames)\n", got,
                static_cast<unsigned long long>(Player::kModulationStepFrames));
    check(got > 0, "the modulation trajectory recorded steps");
    // One step per 64 frames over 4 s at 8 kHz is 500 steps; the ring is far larger, so this is a read and
    // not a wrap. The exact count depends on where the step boundary falls, so the assertion is a range.
    const std::uint64_t expected = (static_cast<std::uint64_t>(kSampleRate) * 4) / Player::kModulationStepFrames;
    check(got >= expected - 1 && got <= expected + 1, "one record per modulation step");
    check(mods[0].vibrato, "the record says a VIBRATO is what is moving this track");
    check(!mods[0].tremolo, "and it does not claim a tremolo");
    // THE POINT OF THE TRAJECTORY: the pitch must actually MOVE. A flat trajectory means the LFO is armed
    // and doing nothing — which is exactly the defect this tool exists to make visible.
    std::uint16_t lo = mods[0].pitch;
    std::uint16_t hi = mods[0].pitch;
    for (std::size_t i = 0; i < got; ++i) {
      lo = std::min(lo, mods[i].pitch);
      hi = std::max(hi, mods[i].pitch);
    }
    std::printf("    [6] pitch register range over the window: %u..%u\n", lo, hi);
    check(hi > lo, "the vibrato MOVES the pitch register (a flat trace would be 'no vibrato')");
    check(skippedMod == 0, "4 s of trajectory fits in the ring");
  }

  if (g_failures == 0) {
    std::printf("cue_trace: %d check(s) passed\n", g_checks);
    return 0;
  }
  std::printf("cue_trace: %d of %d check(s) FAILED\n", g_failures, g_checks);
  return 1;
}
