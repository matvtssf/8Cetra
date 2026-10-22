// Akao Sequencer — the dynamic (lowest-priority) channel allocator of the Player.
//
// WHAT THIS IS. docs/83 §3 specifies the allocator FF8 and FF9 actually run: every note onset asks for a
// voice; the track's previous voice is keyed off and NOT reused; the lowest free voice is taken; when none
// is free the QUIETEST live envelope (strictly smallest priority < 0x7FFF, lowest index on ties) is
// stolen with NO key-off and fully reprogrammed; when nothing is stealable the note is dropped and
// COUNTED. The priority is the live hardware envelope level, not a musical field (docs/78 §78.2.3-78.2.7,
// docs/82 §82.2.3-82.2.6). FF9 adds the reserved-voice cursor (`FE 10`/`FE 11` and the per-track
// `FE 1D`/`FE 1E` permission, docs/82 §82.2.8). This file proves that rule end to end against the real
// Player, with synthetic sequences and a hand-built two-articulation bank, so it runs everywhere.
//
// WHY THE STAGGER MATTERS (the user's request). "the channel output will start being staggered like it
// does in the system, this should allow for more robust releases from the ADSRs". A released note keeps
// its voice while its ENVX decays; the NEXT note therefore gets a DIFFERENT voice, and the release rings
// instead of being cut. Section [2] measures exactly that, including the voice being REUSED once its
// envelope reaches 0.
//
// WHAT IS NOT PROVEN HERE, HONESTLY:
//   * The envelope model is the chip's own (core/src/chip/spu_adsr.cpp), which is a model of hardware ADSR
//     with recorded uncertainties (spu_adsr.h U-1..U-5). A steal decision at a DIFFERENT level is a
//     consequence of that model, not a claim about a real PSF.
//   * The 0xF4/0xF8 secondaries are proven not to LEAK into the primary pool here; their own sounding is
//     covered by tests/overlay_voice.cpp and tests/alternate_voice.cpp in OneToOne mode.
//   * The FF9 importer drops `FE 10/11/1D/1E` today (core/src/codec/akao/akao_ff9_import.cpp, `mapFe`), so
//     these events are SYNTHESISED here. The Player side is what this file tests.
//
// Fixture-free.

#include "akseq/play/akao_bank.h"
#include "akseq/play/player.h"

#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace {

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::Track;
using akseq::config::ChannelAllocation;

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", what.c_str());
  }
}

constexpr int kSampleRate = 44100;

// ONE TICK IS 1/96 s at the Player's defaults (120 BPM, 48 PPQN), so a tick is 459.375 frames.
std::uint64_t frameAtTick(std::int32_t tick) noexcept {
  const double seconds = static_cast<double>(tick) * 60.0 / (120.0 * 48.0);
  return static_cast<std::uint64_t>(seconds * static_cast<double>(kSampleRate) + 0.5);
}

// A control event with two operand bytes at `tick`. As in the other player tests: set both `raw[]` (which
// the cue builder reads for two-operand opcodes) and `operand` (which it reads for one-operand ones).
Event control(int opcode, int a, int b, std::int32_t tick) {
  Event e;
  e.opcode = static_cast<std::uint8_t>(opcode & 0xFF);
  e.operandBytes = 2;
  e.category = Category::Control;
  e.mnemonic = "Control";
  e.tick = tick;
  e.raw[0] = static_cast<std::uint8_t>(a & 0xFF);
  e.raw[1] = static_cast<std::uint8_t>(b & 0xFF);
  e.operand = static_cast<std::int32_t>(a);
  return e;
}

// An `FE <sub> <operand>` event: FF9's reserved-voice commands, in the shape the Player's cue builder
// reads them (`Event::raw[0]` is the sub-opcode, `raw[1]` its operand).
Event feEvent(int sub, int operand, std::int32_t tick) {
  Event e;
  e.opcode = 0xFE;
  e.operandBytes = 1;
  e.category = Category::Control;
  e.mnemonic = "ReservedVoices";
  e.tick = tick;
  e.raw[0] = static_cast<std::uint8_t>(sub & 0xFF);
  e.raw[1] = static_cast<std::uint8_t>(operand & 0xFF);
  e.operand = static_cast<std::int32_t>(operand);
  return e;
}

// One note event. The Player keys it on from `Event::key`; `duration` is the hold in ticks.
Event noteEvent(int key, std::int32_t tick, std::int32_t duration) {
  Event e;
  e.opcode = 0x0B;  // a note byte; the decoded model carries the pitch in `key`
  e.category = Category::Note;
  e.mnemonic = "Note";
  e.tick = tick;
  e.duration = duration;
  e.deltaTime = duration;
  e.key = key;
  return e;
}

Event programEvent(int program) { return control(0xA1, program, 0, 0); }

// A track at `offset`, optionally opening with a program change.
Track makeTrack(std::uint32_t offset, int program, std::vector<Event> events) {
  Track track;
  track.offset = offset;
  if (program >= 0) track.events.push_back(programEvent(program));
  for (Event& event : events) {
    event.offset = offset + static_cast<std::uint32_t>(track.events.size()) * 8u;
    track.events.push_back(event);
  }
  track.reachedEnd = true;
  return track;
}

Sequence makeSequence(std::vector<Track> tracks) {
  Sequence seq;
  seq.ppqn = 48;
  seq.length = 4096;
  seq.size = 4096 - 0x10;
  seq.tracks = std::move(tracks);
  return seq;
}

// THE BANK. Two articulations, identical except for the sustain level, both with a deliberately readable
// envelope:
//   attack  rate 0x1F -> shift 7, step 3, so the attack reaches full scale in ~12 ms;
//   decay   rate 0    -> exponential to the sustain level;
//   sustain rate 0x7F -> the "all bits set" rate, which never ticks: the level is HELD (a sustain rate
//                        that ticks would ramp the level back to full scale on this model);
//   release rate 14   -> linear, ~0.74 s from full scale (32768 samples), which is long enough that a
//                        release is still ringing when the next note arrives.
// Articulation 0 holds at full scale; articulation 1 holds at sustain level 1 (0x800..0x1000), i.e. the
// QUIET HELD NOTE that docs/78 §78.4.3 measured 203 Martial Law stealing.
akseq::play::AkaoBank makeBank() {
  constexpr std::uint8_t kMaxSustain[8] = {0x1F, 0x00, 0x0F, 0x7F, 14, 0x00, 0x00, 0x00};
  constexpr std::uint8_t kLowSustain[8] = {0x1F, 0x00, 0x01, 0x7F, 14, 0x00, 0x00, 0x00};
  akseq::play::AkaoBank bank;
  for (const std::uint8_t* fields : {kMaxSustain, kLowSustain}) {
    akseq::play::AkaoArticulation art;
    art.spuStart = 0x1000;
    art.spuLoop = 0x1010;
    art.unityKey = 60;
    art.adsr = akseq::play::adsrFromFields(fields);
    for (std::size_t i = 0; i < art.adsrFields.size(); ++i) art.adsrFields[i] = fields[i];
    bank.articulations.push_back(art);
  }
  bank.samples.resize(0x2000, 0);
  return bank;
}

akseq::play::PlayerOptions options(ChannelAllocation allocation) {
  akseq::play::PlayerOptions o;
  o.sampleRate = kSampleRate;
  o.playbackSeconds = 3.0;  // the declared window is the render length; the notes are what matter
  o.fadeSeconds = 0.0;
  o.loop = false;
  o.allocation = allocation;
  return o;
}

// The audio backend renders in 512-frame chunks and a loop is what a note's release needs to be measured
// in, so every render here is chunked like the device and advances only by whole chunks.
void run(akseq::play::Player& player, int frames) {
  constexpr int kChunk = 512;
  std::vector<std::int16_t> pcm(static_cast<std::size_t>(kChunk) * 2, 0);
  int done = 0;
  while (done < frames) {
    const int n = std::min(kChunk, frames - done);
    player.render(pcm.data(), static_cast<std::size_t>(n));
    done += n;
  }
}

std::uint64_t fnv1a(const std::vector<std::int16_t>& pcm) noexcept {
  std::uint64_t hash = 1469598103934665603ull;
  for (const std::int16_t sample : pcm) {
    const auto value = static_cast<std::uint16_t>(sample);
    hash ^= static_cast<std::uint64_t>(value & 0xFFu);
    hash *= 1099511628211ull;
    hash ^= static_cast<std::uint64_t>((value >> 8) & 0xFFu);
    hash *= 1099511628211ull;
  }
  return hash;
}

// Every voice of a dynamic session must be either granted to a track or explicitly detached; this is the
// invariant the VU strip reads, so it is checked directly rather than inferred from the audio.
bool voiceOwnershipConsistent(const akseq::play::Player& player) {
  for (std::size_t voice = 0; voice < 24; ++voice) {
    const auto status = player.voiceStatus(voice);
    if (status.track == 0xFF && status.engaged) return false;
    if (status.track != 0xFF && !status.engaged) return false;
  }
  return true;
}

bool noStealsOrDrops(const akseq::play::Player& player) {
  if (player.dynamicDrops() != 0) return false;
  for (std::size_t voice = 0; voice < 24; ++voice) {
    if (player.voiceStatus(voice).steals != 0) return false;
  }
  return true;
}

}  // namespace

int main() {
  std::printf("player_dynamic_alloc: the FF8/FF9 lowest-priority allocator, the stagger, and FF9's cursor\n");
  const akseq::play::AkaoBank bank = makeBank();
  auto sharedBank = [&bank] { return std::make_shared<const akseq::play::AkaoBank>(bank); };

  // ===========================================================================
  // [1] THE FREE LIST, AND WHAT THE VU METERS READ
  // ===========================================================================
  //
  // Eight tracks key on the same tick. The measured rule takes the lowest free voice each time, so the
  // assignment is 0,1,2..7 in track order - and every one of those grants must be published per voice,
  // because the transport's channel strip is fed from these getters (docs/83 §4) and a meter that lies is
  // worse than no meter.
  {
    std::printf("[1] eight simultaneous onsets take the lowest free voices 0..7, and publish them\n");
    std::vector<Track> tracks;
    for (int t = 0; t < 8; ++t) {
      tracks.push_back(makeTrack(0x20u + static_cast<std::uint32_t>(t) * 0x40u, 0,
                                 {noteEvent(60 + t, 2, 2000)}));
    }
    auto opts = options(ChannelAllocation::LowestPriority);
    opts.bank = sharedBank();
    akseq::play::Player player(makeSequence(std::move(tracks)), opts);
    check(player.allocationPolicy() == ChannelAllocation::LowestPriority,
          "the policy the session asked for is the one the Player runs");
    run(player, static_cast<int>(frameAtTick(20)));
    for (int t = 0; t < 8; ++t) {
      const auto status = player.voiceStatus(static_cast<std::size_t>(t));
      check(player.voiceOfTrack(static_cast<std::size_t>(t)) == t,
            "track " + std::to_string(t) + " was given the next free voice " + std::to_string(t));
      check(status.track == t, "voice " + std::to_string(t) + " publishes track " + std::to_string(t));
      check(status.engaged, "voice " + std::to_string(t) + " is engaged");
      check(status.level == player.voiceLevel(static_cast<std::size_t>(t)),
            "voiceStatus().level is the published envelope level, not a second measurement");
      check(status.level > 0, "voice " + std::to_string(t) + " is sounding");
      check(status.steals == 0, "no voice was stolen in a song with free voices");
    }
    check(player.dynamicDrops() == 0, "nothing was dropped");
    check(voiceOwnershipConsistent(player), "every voice's engaged flag agrees with its published track");
    check(std::popcount(player.soundingVoices()) == 8, "eight voices are audible");

    // AND A REWIND PUTS THE ALLOCATION BACK TO THE START. The grants are positional state; a rewind that
    // left the old ones behind would allocate against a table the song no longer occupies.
    player.rewind();
    run(player, static_cast<int>(frameAtTick(20)));
    check(player.voiceOfTrack(0) == 0 && player.voiceOfTrack(7) == 7,
          "after a rewind the notes are allocated from the beginning again");
    check(noStealsOrDrops(player), "a rewind does not invent steals or drops");
  }

  // ===========================================================================
  // [2] THE STAGGER: a release keeps its voice, so the next note gets a different one
  // ===========================================================================
  //
  // This is the user's request made measurable. Note A is released at tick 12 and its ~0.74 s release is
  // still ringing when note B starts at tick 18, so B must take a voice OTHER than A's - and A's voice must
  // stay sounding (that is the "more robust release"). Note C starts at tick 160, after A's and B's
  // envelopes have both reached 0, and must take A's voice back (the lowest free one).
  {
    std::printf("[2] a release rings on its own voice, then the voice is reused once its level hits 0\n");
    std::vector<Track> tracks;
    tracks.push_back(makeTrack(0x20, 0, {noteEvent(60, 2, 10),  // A: off at tick 12
                                         noteEvent(62, 18, 10),  // B: while A's release rings
                                         noteEvent(64, 160, 2000)}));  // C: after both envelopes reach 0
    auto opts = options(ChannelAllocation::LowestPriority);
    opts.bank = sharedBank();
    akseq::play::Player player(makeSequence(std::move(tracks)), opts);

    run(player, static_cast<int>(frameAtTick(14)));
    check(player.voiceOfTrack(0) == 0, "the first note takes voice 0");

    run(player, static_cast<int>(frameAtTick(20)) - static_cast<int>(frameAtTick(14)));
    const auto oldVoice = player.voiceStatus(0);
    check(player.voiceOfTrack(0) == 1, "the next note takes a DIFFERENT voice while the release rings");
    check(oldVoice.level > 0, "the released note is still sounding on its old voice");
    check(oldVoice.track == 0xFF, "the tail is detached from the track that released it");
    check(!oldVoice.engaged, "a detached tail is not reported as an engaged dynamic channel");

    run(player, static_cast<int>(frameAtTick(160)) - static_cast<int>(frameAtTick(20)) + 4096);
    check(player.voiceOfTrack(0) == 0, "the released voice is reused once its envelope reaches 0");
    check(player.voiceStatus(1).track == 0xFF, "the second voice, finished, was reclaimed");
    check(noStealsOrDrops(player), "nothing was stolen or dropped - there was always a free voice");
  }

  // ===========================================================================
  // [3] THE STEAL: the strictly quietest voice, the lowest index on an exact tie
  // ===========================================================================
  //
  // 24 tracks fill the 24 voices. Tracks 21 and 22 hold art 1, a quiet sustained note (level 0x1000-ish);
  // everything else holds art 0 at full scale, which is exactly the measured "a voice at 0x7FFF is
  // unstealable by the strict comparison". Track 23 keys a second note at tick 60: no voice is free, so
  // the victim must be the strictly smallest priority - 21 or 22, which are EQUAL - and the tie goes to
  // the lower index (21). The victim's old track is detached, its note-off later cannot key the thief's
  // voice off, and the voice is reprogrammed (pitch of the NEW note), i.e. a hard cut, not a release.
  {
    std::printf("[3] the steal takes the quietest voice, lowest index on a tie, with no KOFF\n");
    std::vector<Track> tracks;
    for (int t = 0; t < 21; ++t) {
      tracks.push_back(makeTrack(0x20u + static_cast<std::uint32_t>(t) * 0x40u, 0,
                                 {noteEvent(57, 2, 2000)}));
    }
    tracks.push_back(makeTrack(0x20u + 21u * 0x40u, 1, {noteEvent(48, 2, 78)}));  // quiet, off at tick 80
    tracks.push_back(makeTrack(0x20u + 22u * 0x40u, 1, {noteEvent(50, 2, 78)}));  // quiet, same envelope
    tracks.push_back(makeTrack(0x20u + 23u * 0x40u, 0, {noteEvent(60, 2, 2000),
                                                        noteEvent(72, 60, 2000)}));  // the thief
    auto opts = options(ChannelAllocation::LowestPriority);
    opts.bank = sharedBank();
    akseq::play::Player player(makeSequence(std::move(tracks)), opts);

    run(player, static_cast<int>(frameAtTick(40)));
    for (int t = 0; t < 24; ++t) {
      check(player.voiceOfTrack(static_cast<std::size_t>(t)) == t,
            "track " + std::to_string(t) + " owns voice " + std::to_string(t) + " before the steal");
    }
    const auto quietA = player.voiceLevel(21);
    const auto quietB = player.voiceLevel(22);
    const auto loud = player.voiceLevel(0);
    check(quietA > 0 && quietA < loud, "the quiet held note is quieter than a full-scale voice");
    check(quietA == quietB, "the two quiet tracks are holding exactly the same level (an exact tie)");
    check(player.dynamicDrops() == 0, "no drop before the steal");

    run(player, static_cast<int>(frameAtTick(70)) - static_cast<int>(frameAtTick(40)));
    check(player.voiceOfTrack(23) == 21, "the steal chose the lowest-index voice of the equal minimum");
    check(player.voiceOfTrack(21) == 0xFF, "the victim's old track was detached from the voice");
    check(player.voiceStatus(21).track == 23, "the stolen voice now serves the thief's track");
    check(player.voiceStatus(21).steals == 1, "the steal was counted against the voice");
    check(player.voiceStatus(22).steals == 0, "the other equal voice was not touched");
    check(player.dynamicDrops() == 0, "a steal is not a drop");
    check(player.voicePitch(21) == bank.pitchFor(72, 0, kSampleRate),
          "the voice was reprogrammed from the thief's cached state (its pitch), not left as the victim's");

    // THE VICTIM'S OLD TRACK CANNOT KOFF IT. Track 21's own note-off arrives at tick 80; under the
    // measured rule its release pass has no mapping any more, so the thief's voice keeps sounding.
    run(player, static_cast<int>(frameAtTick(90)) - static_cast<int>(frameAtTick(70)));
    check(player.voiceStatus(21).track == 23, "the voice still belongs to the thief after the victim's off");
    check(player.voiceLevel(21) > 30000, "the victim's old note-off did not release the thief's voice");
    check(player.voicePitch(21) == bank.pitchFor(72, 0, kSampleRate),
          "the stolen voice is still playing the thief's pitch");
  }

  // ===========================================================================
  // [4] THE DROP: nothing free and nothing stealable
  // ===========================================================================
  //
  // Twenty-five onsets in ONE cue pass: each flush leaves a voice granted in this same pass, so all 24 are
  // held with an envelope level of 0 (the driver's transient 0x7FFF stamp), and 0x7FFF is not stealable by
  // the strict comparison. The 25th note must be DROPPED and COUNTED - not keyed on voice 0, which is
  // free only if the held mask is ignored.
  {
    std::printf("[4] nothing stealable -> the note is dropped and the drop is counted\n");
    std::vector<Event> notes;
    for (int n = 0; n < 25; ++n) notes.push_back(noteEvent(60, 2, 2000));
    std::vector<Track> tracks;
    tracks.push_back(makeTrack(0x20, 0, notes));
    auto opts = options(ChannelAllocation::LowestPriority);
    opts.bank = sharedBank();
    akseq::play::Player player(makeSequence(std::move(tracks)), opts);
    run(player, static_cast<int>(frameAtTick(5)));
    check(player.dynamicDrops() == 1, "the 25th note was dropped");
    check(player.notesTriggered() == 24, "exactly 24 notes were keyed on");
    check(player.voiceOfTrack(0) == 0xFF, "the dropped note left the track sounding nothing new");
    check(noStealsOrDrops(player) == false, "the drop counter is the only non-zero allocator counter");
    for (std::size_t voice = 0; voice < 24; ++voice) {
      check(player.voiceStatus(voice).steals == 0, "nothing was stolen in the drop case");
    }
  }

  // =========================================================================
  // [PS2] THE 48-VOICE PROFILE GRANTS WHAT THE 24-VOICE SESSION REFUSES.
  //
  // plan 122 §122.2.1 / the P1 exit "a PS2 session can play ... at 48 voices": thirty PARTS —
  // one note per track, the shape thirty simultaneous notes actually have (a track sounds one
  // voice; [4]'s same-track pile-up is the allocator-stress case and stays at 24) — with
  // `hardwareVoices = 48` (kPs2Profile.voices). Nothing drops, all thirty voices sound, and
  // voices 24..29 — impossible in a PS1 session — carry the overflow. [4] with unset
  // hardwareVoices stays at 24 (the unset-means-PS1 fix), so the pair is the whole capacity
  // contract in two blocks.
  // =========================================================================
  {
    std::printf("[ps2] hardwareVoices=48 keys 30 parts, voices 24+ included\n");
    std::vector<Track> tracks;
    for (int t = 0; t < 30; ++t) {
      tracks.push_back(makeTrack(0x20, 0, {noteEvent(48 + t, 2, 2000)}));
    }
    auto opts = options(ChannelAllocation::LowestPriority);
    opts.bank = sharedBank();
    opts.hardwareVoices = akseq::config::kPs2Profile.voices;  // 48
    akseq::play::Player player(makeSequence(std::move(tracks)), opts);
    run(player, static_cast<int>(frameAtTick(5)));
    check(player.dynamicDrops() == 0, "thirty parts fit in the 48-voice profile");
    check(player.notesTriggered() == 30, "exactly 30 notes were keyed on");
    const std::uint64_t mask = player.soundingVoices();
    std::printf("        sounding mask=0x%llx popcount=%d\n",
                static_cast<unsigned long long>(mask), static_cast<int>(std::popcount(mask)));
    check(std::popcount(mask) == 30, "all 30 parts are audible at once");
    check(std::popcount(mask) > 24, "more voices sound than a PS1 session can hold");
    check((mask >> 24) != 0, "voices in the second core's half (24..47) are carrying notes");
    for (std::size_t voice = 24; voice < 30; ++voice) {
      check(player.voiceStatus(voice).engaged, "voice " + std::to_string(voice) + " serves a part");
      check(player.voiceLevel(voice) > 0, "voice " + std::to_string(voice) + " has level");
    }
    for (std::size_t track = 0; track < 30; ++track) {
      check(player.voiceOfTrack(track) != 0xFF, "part " + std::to_string(track) + " published a voice");
    }
  }

  // =========================================================================
  // [PS2] THE PROFILE CONSTANTS THEMSELVES — the numbers every later phase reads
  // (ARAM budget, VU 8/24/48 views, two cores) stop drifting silently if they are asserted.
  // =========================================================================
  {
    std::printf("[ps2] HardwareProfile constants (docs/122 §122.2.1)\n");
    const auto& p1 = akseq::config::kPs1Profile;
    const auto& p2 = akseq::config::kPs2Profile;
    check(std::string(p1.id) == "ps1" && p1.voices == 24 && p1.cores == 1, "PS1 profile is the 24/1 SPU");
    check(p1.aramBytes == 512u * 1024u && p1.dacRate == 44100, "PS1 budget 512 KiB at 44.1k");
    check(p1.vuViewCount == 0, "PS1 offers no VU view triplet (the 12/24 width rule stands)");
    check(std::string(p2.id) == "ps2" && p2.voices == 48 && p2.cores == 2, "PS2 profile is 48 voices / 2 cores");
    check(p2.aramBytes == 2u * 1024u * 1024u, "PS2 sample RAM is 2 MB (the oracle's own constant)");
    check(p2.dacRate == 48000, "PS2 DAC rate is 48k (mix stays at the session rate — see driver.h)");
    check(p2.vuViewCount == 3 && p2.vuViews[0] == 8 && p2.vuViews[1] == 24 && p2.vuViews[2] == 48,
          "PS2 VU views are the user's 8 / 24 / 48 button triplet");
    akseq::chip::spu::ChipState chip;
    check(chip.ram.size() == akseq::chip::spu::kRamBytes,
          "the chip's RAM vector is the wide (2 MB) one");
    check(akseq::chip::spu::kVoiceCount == 48 && akseq::chip::spu::kVoicesPerCore == 24,
          "the chip carries two cores of 24");
  }

  // ===========================================================================
  // [5] FF9's RESERVED-VOICE CURSOR AND PERMISSION (docs/82 §82.2.8)
  // ===========================================================================
  //
  // `FE 10 2` reserves voices 0 and 1: an ordinary track scans from voice 2, and a track the sequence
  // marked with `FE 1D` scans from 0. `FE 11` clears the cursor and `FE 1E` the permission.
  {
    std::printf("[5a] FE 10 N: a permitted track scans from 0, every other from the cursor\n");
    std::vector<Track> tracks;
    std::vector<Event> permitted;
    permitted.push_back(feEvent(0x10, 2, 0));  // set the cursor to 2
    permitted.push_back(feEvent(0x1D, 0, 0));  // and let THIS track use the reserved block
    permitted.push_back(noteEvent(60, 10, 2000));
    tracks.push_back(makeTrack(0x20, 0, permitted));
    for (int t = 1; t < 23; ++t) {
      tracks.push_back(makeTrack(0x20u + static_cast<std::uint32_t>(t) * 0x40u, 0,
                                 {noteEvent(60, 10, 2000)}));
    }
    auto opts = options(ChannelAllocation::LowestPriority);
    opts.bank = sharedBank();
    opts.reservedVoiceCursor = true;
    akseq::play::Player player(makeSequence(std::move(tracks)), opts);
    run(player, static_cast<int>(frameAtTick(20)));
    check(player.voiceOfTrack(0) == 0, "the permitted track scanned from 0 and took the reserved voice");
    for (int t = 1; t < 23; ++t) {
      check(player.voiceOfTrack(static_cast<std::size_t>(t)) ==
                static_cast<std::uint8_t>(t + 1),
            "ordinary track " + std::to_string(t) + " scanned from the cursor (voice " +
                std::to_string(t + 1) + ")");
    }
    check(player.voiceStatus(1).track == 0xFF, "the second reserved voice was not used by an ordinary track");
    check(player.dynamicDrops() == 0, "everything fits: one permitted voice plus 22 ordinary ones");
  }
  {
    std::printf("[5b] an ordinary track can neither allocate from nor STEAL the reserved block\n");
    // 23 tracks so the ordinary part exactly fills voices 2..23 at the opening chord. Tracks 0 and 1 have
    // short first notes so their tails are the two quietest voices in the table at tick 60: voice 0 is in
    // the reserved block and voice 2 is not, and they are equal. Track 2's second note must steal voice 2
    // - if the scan started at 0, the tie would go to voice 0 instead.
    std::vector<Track> tracks;
    std::vector<Event> permitted;
    permitted.push_back(feEvent(0x10, 2, 0));
    permitted.push_back(feEvent(0x1D, 0, 0));
    permitted.push_back(noteEvent(60, 10, 10));  // off at tick 20; its tail is voice 0
    permitted.push_back(noteEvent(66, 80, 2000));
    tracks.push_back(makeTrack(0x20, 0, permitted));
    tracks.push_back(makeTrack(0x60, 0, {noteEvent(60, 10, 10)}));  // off at tick 20; its tail is voice 2
    tracks.push_back(makeTrack(0xA0, 0, {noteEvent(60, 10, 2000), noteEvent(64, 60, 2000)}));
    for (int t = 3; t < 23; ++t) {
      tracks.push_back(makeTrack(0xE0u + static_cast<std::uint32_t>(t) * 0x40u, 0,
                                 {noteEvent(60, 10, 2000)}));
    }
    auto opts = options(ChannelAllocation::LowestPriority);
    opts.bank = sharedBank();
    opts.reservedVoiceCursor = true;
    akseq::play::Player player(makeSequence(std::move(tracks)), opts);

    run(player, static_cast<int>(frameAtTick(40)));
    check(player.voiceOfTrack(0) == 0, "the permitted track holds the first reserved voice");
    check(player.voiceOfTrack(1) == 2, "the first ordinary track holds voice 2");
    check(player.voiceLevel(0) == player.voiceLevel(2),
          "the reserved-block tail and the ordinary tail are at exactly the same level (an exact tie)");
    check(player.voiceLevel(0) > 0, "both tails are still ringing");

    run(player, static_cast<int>(frameAtTick(70)) - static_cast<int>(frameAtTick(40)));
    check(player.voiceStatus(0).steals == 0, "the reserved voice was NOT stolen by an ordinary track");
    check(player.voiceStatus(2).steals == 1, "the steal took the equal-priority voice INSIDE the scan range");
    check(player.voiceOfTrack(2) == 2, "track 2's second note stole its own old tail's voice");
    check(player.voiceOfTrack(1) == 0xFF, "the ordinary track whose tail was taken was detached");

    // AND THE PERMITTED TRACK MAY USE THE RESERVED BLOCK. Its second note scans from 0; voice 0 is still
    // ringing its own first tail, so the lowest FREE one in the reserved block is voice 1.
    run(player, static_cast<int>(frameAtTick(90)) - static_cast<int>(frameAtTick(70)));
    check(player.voiceOfTrack(0) == 1,
          "the permitted track allocated the second reserved voice for its second note");
    check(player.dynamicDrops() == 0, "nothing was dropped");
  }
  {
    std::printf("[5c] FE 11 clears the cursor and FE 1E clears the permission; the option gates it\n");
    // A cursor set and then cleared before the note: an ordinary track scans from 0 again.
    std::vector<Track> tracks;
    tracks.push_back(makeTrack(0x20, 0, {feEvent(0x10, 2, 0), feEvent(0x11, 0, 1),
                                         noteEvent(60, 2, 2000)}));
    auto opts = options(ChannelAllocation::LowestPriority);
    opts.bank = sharedBank();
    opts.reservedVoiceCursor = true;
    {
      akseq::play::Player player(makeSequence(tracks), opts);
      run(player, static_cast<int>(frameAtTick(10)));
      check(player.voiceOfTrack(0) == 0, "FE 11 cleared the cursor, so the scan starts at voice 0");
    }
    // The same sequence with the option off (an FF8 session, where the bytes do not mean this): voice 0.
    {
      auto noCursor = opts;
      noCursor.reservedVoiceCursor = false;
      akseq::play::Player player(makeSequence(tracks), noCursor);
      run(player, static_cast<int>(frameAtTick(10)));
      check(player.voiceOfTrack(0) == 0,
            "without PlayerOptions::reservedVoiceCursor the FF9 commands are not built at all");
    }
    // Permission granted and then cleared on the same track: it scans from the cursor.
    std::vector<Track> permissionTracks;
    permissionTracks.push_back(makeTrack(0x20, 0, {feEvent(0x10, 2, 0), feEvent(0x1D, 0, 0),
                                                   feEvent(0x1E, 0, 1), noteEvent(60, 2, 2000)}));
    akseq::play::Player player(makeSequence(std::move(permissionTracks)), opts);
    run(player, static_cast<int>(frameAtTick(10)));
    check(player.voiceOfTrack(0) == 2, "FE 1E cleared the permission, so the track scans from the cursor");
  }

  // ===========================================================================
  // [6] THE SECONDARIES DO NOT LEAK INTO THE PRIMARY POOL
  // ===========================================================================
  //
  // 0xF4 opens a second chip voice per track and 0xF8 alternates onto a reserved one. In LowestPriority
  // mode the primary allocator must never take either: the layer's voice would be reprogrammed under the
  // layer, and the alternate's would disappear from the track that owns it. Both are allocated by their own
  // mechanisms and excluded from the free scan AND the steal scan.
  {
    std::printf("[6a] a 0xF4 overlay layer's voice is not taken by the primary allocator\n");
    std::vector<Track> tracks;
    std::vector<Event> layered;
    layered.push_back(control(0xF4, 0, 1, 0));  // primary art 0, secondary art 1
    layered.push_back(noteEvent(60, 2, 2000));
    tracks.push_back(makeTrack(0x20, 0, layered));
    for (int t = 1; t < 4; ++t) {
      tracks.push_back(makeTrack(0x20u + static_cast<std::uint32_t>(t) * 0x40u, 0,
                                 {noteEvent(60 + t, 2, 2000)}));
    }
    auto opts = options(ChannelAllocation::LowestPriority);
    opts.bank = sharedBank();
    akseq::play::Player player(makeSequence(std::move(tracks)), opts);
    run(player, static_cast<int>(frameAtTick(20)));
    check(player.overlayLayersOpen() == 1, "the overlay layer opened in dynamic mode");
    const std::uint8_t layer = player.overlayVoiceOf(0);
    check(layer < 24, "the layer got a voice");
    for (std::size_t t = 0; t < 4; ++t) {
      check(player.voiceOfTrack(t) != layer,
            "track " + std::to_string(t) + "'s primary note did not land on the layer's voice");
    }
    check(player.dynamicDrops() == 0, "the four primaries plus one layer fit within 24 voices");
  }
  {
    std::printf("[6b] a 0xF8 alternate voice is reserved out of the primary pool\n");
    std::vector<Track> tracks;
    std::vector<Event> alternating;
    alternating.push_back(control(0xF8, 14, 0, 0));  // alternate-voice release rate
    alternating.push_back(noteEvent(60, 2, 10));
    alternating.push_back(noteEvent(62, 30, 10));
    alternating.push_back(noteEvent(64, 60, 10));
    tracks.push_back(makeTrack(0x20, 0, alternating));
    for (int t = 1; t < 3; ++t) {
      tracks.push_back(makeTrack(0x20u + static_cast<std::uint32_t>(t) * 0x40u, 0,
                                 {noteEvent(60, 2, 2000)}));
    }
    auto opts = options(ChannelAllocation::LowestPriority);
    opts.bank = sharedBank();
    akseq::play::Player player(makeSequence(std::move(tracks)), opts);
    const std::uint8_t alternate = player.alternateVoiceOf(0);
    check(alternate < 24, "the 0xF8 track has its alternate voice reserved");
    run(player, static_cast<int>(frameAtTick(20)));
    check(player.voiceOfTrack(0) != alternate, "the first note did not use the alternate voice");
    run(player, static_cast<int>(frameAtTick(70)) - static_cast<int>(frameAtTick(20)));
    check(player.voiceOfTrack(0) != alternate, "the next note did not use the alternate voice either");
    check(player.voiceStatus(alternate).track == 0xFF,
          "the alternate voice was never granted by the primary allocator");
    check(player.notesTriggered() == 5, "the alternating track's three notes and two others all keyed");
  }

  // ===========================================================================
  // [7] DRUM NOTES STILL WORK IN DYNAMIC MODE
  // ===========================================================================
  //
  // A drum note is not a pitch: 0xEC selects a kit from the sequence overlay and the note selects a
  // record, which names its own articulation and its own unity key. The allocator runs first (at the note
  // onset), then the existing drum path programs the granted voice - so a drum track is allocated and
  // pitched like any other, from the record's relUnityKey rather than the played key.
  {
    std::printf("[7] a drum note is allocated and programmed from its kit record\n");
    std::vector<std::uint8_t> image(0x400, 0);
    // Record 0 at image[0x200]: articulation 1, relUnityKey 60, attenuation 0 (none), pan 64.
    image[0x200] = 1;
    image[0x201] = 60;
    image[0x202] = 0;
    image[0x203] = 0;
    image[0x204] = 64;
    // The 0xEC operand is a relative offset from the byte AFTER its two operands; the constructor adds
    // `sequence.offset` (0 here), so the event at offset 0x100 names the kit at 0x200.
    Event program = programEvent(0);
    program.offset = 0x0F0;
    Event drum = control(0xEC, 0, 0, 0);
    drum.offset = 0x100;
    drum.raw[0] = static_cast<std::uint8_t>((0x200 - 0x103) & 0xFF);
    drum.raw[1] = static_cast<std::uint8_t>(((0x200 - 0x103) >> 8) & 0xFF);
    Event drumNote = noteEvent(24, 2, 2000);  // drum key 24 -> record 0
    drumNote.offset = 0x110;
    Track drumTrack;
    drumTrack.offset = 0x0F0;
    drumTrack.events.push_back(program);
    drumTrack.events.push_back(drum);
    drumTrack.events.push_back(drumNote);
    drumTrack.reachedEnd = true;
    std::vector<Track> tracks;
    tracks.push_back(std::move(drumTrack));
    auto opts = options(ChannelAllocation::LowestPriority);
    opts.bank = sharedBank();
    opts.image = std::span<const std::uint8_t>(image);
    akseq::play::Player player(makeSequence(std::move(tracks)), opts);
    run(player, static_cast<int>(frameAtTick(20)));
    check(player.drumKitsFound() == 1, "the synthetic sequence overlay's drum kit was read");
    check(player.drumNotesTriggered() == 1, "the drum note was played as a drum");
    check(player.voiceOfTrack(0) == 0, "the drum note was granted a voice by the allocator");
    check(player.voiceLevel(0) > 0, "the drum voice is sounding");
    check(player.voicePitch(0) == bank.pitchFor(60, 1, kSampleRate),
          "the drum voice was pitched from the record's relUnityKey and articulation");
    check(player.dynamicDrops() == 0, "nothing was dropped");
  }

  // ===========================================================================
  // [8] ONETOONE IS UNCHANGED
  // ===========================================================================
  //
  // FF7's policy must keep the fixed track->voice mapping with no steals and no drops, and the whole
  // render must be independent of the new field: the same options with `allocation` left at its default
  // and set explicitly to OneToOne render byte-identically. The stronger "unchanged against HEAD" evidence
  // is the rest of this suite: the pinned render tests are the bar the tree already holds.
  {
    std::printf("[8] OneToOne keeps the fixed mapping, steals nothing, drops nothing\n");
    std::vector<Track> make = [&] {
      std::vector<Track> tracks;
      for (int t = 0; t < 6; ++t) {
        tracks.push_back(makeTrack(0x20u + static_cast<std::uint32_t>(t) * 0x40u, 0,
                                   {noteEvent(60 + t, 2, 2000)}));
      }
      return tracks;
    }();

    auto explicitOptions = options(ChannelAllocation::OneToOne);
    explicitOptions.bank = sharedBank();
    akseq::play::Player player(makeSequence(make), explicitOptions);
    run(player, static_cast<int>(frameAtTick(40)));
    check(player.allocationPolicy() == ChannelAllocation::OneToOne, "the policy is stored");
    for (int t = 0; t < 6; ++t) {
      check(player.voiceOfTrack(static_cast<std::size_t>(t)) == t,
            "OneToOne: track " + std::to_string(t) + " always sounds on voice " + std::to_string(t));
      check(player.voiceStatus(static_cast<std::size_t>(t)).track == t,
            "OneToOne: voiceStatus reports the fixed mapping");
      check(player.voiceStatus(static_cast<std::size_t>(t)).engaged,
            "OneToOne: the sounding voice is engaged");
    }
    check(noStealsOrDrops(player), "OneToOne never steals and never drops");

    // The render bytes under the explicit OneToOne policy vs the DEFAULT one: both must be identical.
    auto renderWindow = [](const Sequence& sequence, const akseq::play::PlayerOptions& playerOptions) {
      akseq::play::Player p(sequence, playerOptions);
      const auto frames = static_cast<std::size_t>(frameAtTick(40));
      std::vector<std::int16_t> pcm(frames * 2, 0);
      p.render(pcm.data(), frames);
      return pcm;
    };
    const Sequence sequence = makeSequence(make);
    akseq::play::PlayerOptions defaultOptions;
    defaultOptions.sampleRate = kSampleRate;
    defaultOptions.playbackSeconds = 3.0;
    defaultOptions.fadeSeconds = 0.0;
    defaultOptions.loop = false;
    defaultOptions.bank = sharedBank();
    const auto defaultPcm = renderWindow(sequence, defaultOptions);
    const auto explicitPcm = renderWindow(sequence, explicitOptions);
    std::printf("    OneToOne render digest = 0x%016llX (%zu frames)\n",
                static_cast<unsigned long long>(fnv1a(defaultPcm)), defaultPcm.size() / 2);
    check(defaultPcm == explicitPcm,
          "leaving PlayerOptions::allocation at its default renders the same bytes as OneToOne");
    check(fnv1a(defaultPcm) != 0, "the render is not silence (the digest is of real audio)");
  }

  // ===========================================================================
  // [9] KEEPING THE TRACKS: 32 parts run over the same 24 voices
  // ===========================================================================
  //
  // THE USER'S RULE, 2026-10-18: "If FF8 or 9's output driver is used, we need to ensure that we use the
  // dynamic channel priority in the hardware VU meter, keeping the tracks." The FF8/FF9 format carries up
  // to 32 tracks (`akao_seq.h` `kMaxModelTracks`) over 24 voices; a dynamic session must therefore run
  // every part, with the allocator placing each note. A OneToOne (FF7) session must keep clamping to 24,
  // because that driver sounds one static channel per track — the old behaviour, and the reason the clamp
  // is now conditional rather than removed.
  //
  // The notes are spaced 10 ticks apart and short: a voice's release (rate 14, ~71 ticks) is over well
  // before the pressure could build, so every onset finds a free voice and NOTHING should be stolen or
  // dropped. What the check proves is that tracks 25..32 exist and sound at all.
  {
    std::printf("[9] a 32-track model: dynamic keeps every track, OneToOne still clamps to 24\n");
    constexpr int kParts = 32;
    std::vector<Track> tracks;
    tracks.reserve(kParts);
    for (int t = 0; t < kParts; ++t) {
      // Track t's single note is at tick 2 + t*10, key 60, held 8 ticks.
      tracks.push_back(makeTrack(0x20u + static_cast<std::uint32_t>(t) * 0x40u, 0,
                                 {noteEvent(60, 2 + t * 10, 8)}));
    }
    akseq::play::PlayerOptions dynamicOptions = options(ChannelAllocation::LowestPriority);
    dynamicOptions.bank = sharedBank();
    dynamicOptions.playbackSeconds = 9.0;  // 32 notes x 10 ticks = 310 ticks = 3.5 s at 96 ticks/s
    akseq::play::Player dynamic(makeSequence(tracks), dynamicOptions);
    check(dynamic.voiceCount() == static_cast<std::size_t>(kParts),
          "the dynamic player holds all 32 tracks (a clamped player would hold 24)");
    for (int t = 0; t < kParts; ++t) {
      // Render up to the onset, then read the track's voice back: each part must have been given one.
      run(dynamic, static_cast<int>(frameAtTick(4 + t * 10)) - static_cast<int>(dynamic.positionFrames()));
      check(dynamic.voiceOfTrack(static_cast<std::size_t>(t)) != 0xFF,
            "track " + std::to_string(t + 1) + " (beyond the 24 voices) was granted a voice");
    }
    check(dynamic.notesTriggered() == static_cast<std::uint64_t>(kParts),
          "every one of the 32 parts keyed its note");
    check(dynamic.dynamicDrops() == 0, "spaced notes never needed a drop");
    check(voiceOwnershipConsistent(dynamic), "the published per-voice track map is consistent");

    // THE SAME SEQUENCE UNDER FF7's POLICY. One static channel per track, so the extra eight parts are
    // outside what that driver can sound: the old clamp must still hold, and (critically) it must not
    // walk the 24-entry tables with a 32-track index.
    akseq::play::PlayerOptions oneToOneOptions = options(ChannelAllocation::OneToOne);
    oneToOneOptions.bank = sharedBank();
    oneToOneOptions.playbackSeconds = 9.0;
    akseq::play::Player oneToOne(makeSequence(tracks), oneToOneOptions);
    check(oneToOne.voiceCount() == 24, "OneToOne still clamps a 32-track model to the 24 voices");
    run(oneToOne, static_cast<int>(frameAtTick(4 + (kParts - 1) * 10)));
    check(oneToOne.notesTriggered() == 24,
          "OneToOne plays the 24 tracks it has channels for and nothing beyond them");
    check(oneToOne.dynamicDrops() == 0, "OneToOne reports no drops (it has no allocator)");
  }

  std::printf("player_dynamic_alloc: %d checks, %d failures\n", g_checks, g_failures);
  if (g_failures != 0) {
    std::printf("player_dynamic_alloc: FAIL\n");
    return 1;
  }
  std::printf("player_dynamic_alloc: PASS\n");
  return 0;
}
