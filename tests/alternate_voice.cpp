// Akao Sequencer — the 0xF8 alternate voice: a track that alternates successive notes
// between its primary voice and an alternate voice so release tails can ring out.
//
// In FF7, 18 songs use 0xF8 AlternateVoiceOn. Tifa's Theme is the canonical instance:
// Track 0 (the flute, Track 1 in the UI) has 0xF8 with operand 12 (release rate).
// The sequence declares 13 tracks, occupying primary voices 0..12.
// The driver assigns alternate voice 13 to Track 0, and alternate voice 14 to Track 3.
// As the flute plays notes, it alternates: Note 1 on Voice 13, Note 2 on Voice 0,
// Note 3 on Voice 13, Note 4 on Voice 0, etc.

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/play/player.h"
#include "akseq/psf/psf_file.h"

#include <bit>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace {

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::Track;

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", what.c_str());
  } else {
    std::printf("  PASS: %s\n", what.c_str());
  }
}

constexpr unsigned kSampleRate = 44100;

akseq::play::PlayerOptions options() {
  akseq::play::PlayerOptions opts;
  opts.sampleRate = kSampleRate;
  opts.defaultBpm = 120.0;
  opts.loop = false;
  return opts;
}

Event makeControl(std::uint8_t opcode, std::int32_t operand) {
  Event e;
  e.opcode = opcode;
  e.operand = operand;
  e.operandBytes = 1;
  e.category = Category::Control;
  e.tick = 0;
  return e;
}

// 0xD8 Tuning with raw byte 255 (-1 unit = -1/8 semitone). The raw byte is what the player's 0xD8
// case reads, and a non-zero tuning holds the pitch-modulation gate open from the first modulation
// pass - which is exactly the situation the Prelude's track 12 creates (0xF8 + 0xD8 255 together).
Event makeTuning() {
  Event e = makeControl(0xD8, 255);
  e.raw[0] = 255;
  return e;
}

Event makeNote(std::int32_t tick, std::int32_t duration, std::int32_t delta, std::uint8_t key) {
  Event e;
  e.opcode = 0x01;
  e.operandBytes = 0;
  e.category = Category::Note;
  e.mnemonic = "Note";
  e.tick = tick;
  e.duration = duration;
  e.deltaTime = delta;
  e.key = key;
  return e;
}

void run(akseq::play::Player& player, std::size_t frames) {
  std::vector<std::int16_t> pcm(frames * 2, 0);
  player.render(pcm.data(), frames);
}

}  // namespace

int main() {
  std::printf("alternate_voice: 0xF8 alternates voices for release tails\n");

  // --- [1] SYNTHETIC 13-TRACK SEQUENCE MATCHING TIFA'S THEME SHAPE --------------------------
  {
    std::printf("[1] synthetic 13-track sequence allocating alternate voices 13 and 14\n");
    Sequence seq;
    seq.ppqn = 48;
    seq.length = 8192;
    seq.size = 8192 - 0x10;

    for (int t = 0; t < 13; ++t) {
      Track track;
      track.offset = 0x20 + t * 0x100;
      if (t == 0) {
        // Track 0 has 0xF8 operand 12 (release rate 12)
        track.events.push_back(makeControl(0xF8, 12));
        // Notes spaced 48 ticks apart, duration 44 ticks (2 ticks release before next note)
        track.events.push_back(makeNote(0, 44, 48, 60));    // Note 1
        track.events.push_back(makeNote(48, 44, 48, 62));   // Note 2
        track.events.push_back(makeNote(96, 44, 48, 64));   // Note 3
        track.events.push_back(makeNote(144, 44, 48, 65));  // Note 4
      } else if (t == 3) {
        // Track 3 also has 0xF8 operand 12
        track.events.push_back(makeControl(0xF8, 12));
      }
      track.reachedEnd = true;
      seq.tracks.push_back(std::move(track));
    }

    akseq::play::Player player(seq, options());

    // Check voice assignments
    check(player.primaryVoiceOf(0) == 0, "Track 0 primary voice is Voice 0 (Channel 1)");
    check(player.alternateVoiceOf(0) == 13, "Track 0 alternate voice is Voice 13 (Channel 14)");
    check(player.primaryVoiceOf(3) == 3, "Track 3 primary voice is Voice 3 (Channel 4)");
    check(player.alternateVoiceOf(3) == 14, "Track 3 alternate voice is Voice 14 (Channel 15)");
    check(player.primaryVoiceOf(1) == 1, "Track 1 primary voice is Voice 1");
    check(player.alternateVoiceOf(1) == akseq::play::Player::kNoAlternateVoice,
          "Track 1 has no alternate voice");

    // Default BPM = 120, PPQN = 48 -> 1 tick = 10.416 ms.
    // 48 ticks = 500 ms (22050 frames).
    // Note 1 (tick 0..44): rendered on alternate voice (Voice 13).
    // Run 50 ms (2205 frames): Note 1 is sounding on Voice 13.
    run(player, 2205);
    check((player.soundingVoices() & (1u << 13)) != 0, "Note 1 sounds on Voice 13 (alternate)");
    check((player.soundingVoices() & (1u << 0)) == 0, "Voice 0 is silent during Note 1");
    check((player.soundingVoices() & (1u << 10)) == 0, "Channel 11 (Voice 10) is NOT sounding");

    // Run until Note 2 (at tick 48, 500 ms):
    // Run up to 550 ms (total 24255 frames, so +22050 frames). Note 2 is now sounding on Voice 0!
    run(player, 22050);
    check((player.soundingVoices() & (1u << 0)) != 0, "Note 2 sounds on Voice 0 (primary)");
    check(player.voiceLevel(13) > 0, "Voice 13 is still ringing out its release tail during Note 2");
    check((player.soundingVoices() & (1u << 10)) == 0, "Channel 11 (Voice 10) remains silent");

    // Run until Note 3 (at tick 96, 1000 ms):
    // Note 3 should sound on Voice 13 again!
    run(player, 22050);
    check((player.soundingVoices() & (1u << 13)) != 0, "Note 3 sounds on Voice 13 (alternate again)");
    check(player.voiceLevel(0) > 0, "Voice 0 is ringing out its release tail during Note 3");
  }

  // --- [2] 0xF9 ALTERNATEVOICEOFF RELEASES ALTERNATE VOICE ---------------------------------
  {
    std::printf("[2] 0xF9 AlternateVoiceOff closes alternate voice\n");
    Sequence seq;
    seq.ppqn = 48;
    seq.length = 8192;
    seq.size = 8192 - 0x10;

    Track track;
    track.offset = 0x20;
    track.events.push_back(makeControl(0xF8, 12));
    track.events.push_back(makeNote(0, 44, 48, 60));
    Event f9 = makeControl(0xF9, 0);
    f9.tick = 48;
    track.events.push_back(f9);
    track.reachedEnd = true;
    seq.tracks.push_back(std::move(track));

    akseq::play::Player player(seq, options());
    check(player.alternateVoiceOf(0) == 1, "Single track with 0xF8 gets alternate voice 1");
    run(player, 2205);
    check(player.isAlternateOn(0), "Alternate voice is active initially");
    run(player, 22050); // after tick 48 (0xF9)
    check(!player.isAlternateOn(0), "0xF9 disarms alternate voice");
  }

  // --- [3] REGRESSION: MODULATION BENDS EACH VOICE FROM ITS OWN NOTE (the Prelude doubling) --
  // The Prelude (101) arms 0xF8 on its three harp tracks and 0xB4/0xB5 vibrato beside it; track 12
  // adds 0xD8 Tuning 255. The modulation pass used to (a) recompute the PRIMARY voice's pitch from
  // a base that the ALTERNATE's key-on had just overwritten and (b) copy that absolute pitch onto
  // the alternate, so both voices collapsed onto whichever note keyed last and every note sounded
  // twice: the sequence's C-D-E-G came out C-C-E-E. Each voice must instead bend from the base of
  // the note IT keyed on. The expected registers come from reference players that carry the same
  // tuning and ONE note each, so no pitch formula is duplicated here.
  {
    std::printf("[3] modulation bends each voice from its own note (Prelude arpeggio regression)\n");
    // One tick = 44100/96 = 459.375 frames at 120 BPM, ppqn 48. Note slots are 12 ticks = 5512.5
    // frames; note 4 keys at tick 36 = 16537.5 frames, so a read at 14000 frames sees notes 1-3
    // and a read at 22050 sees all four.
    auto referencePitch = [](std::uint8_t key) {
      Sequence ref;
      ref.ppqn = 48;
      ref.length = 8192;
      ref.size = 8192 - 0x10;
      Track rt;
      rt.offset = 0x20;
      rt.events.push_back(makeTuning());
      rt.events.push_back(makeNote(0, 44, 48, key));
      rt.reachedEnd = true;
      ref.tracks.push_back(std::move(rt));
      akseq::play::Player rp(ref, options());
      run(rp, 22050);
      return rp.voicePitch(0);
    };
    const std::uint16_t tuned62 = referencePitch(62);
    const std::uint16_t tuned64 = referencePitch(64);
    const std::uint16_t tuned65 = referencePitch(65);
    check(tuned62 != tuned64 && tuned64 != tuned65,
          "reference pitches for keys 62/64/65 are distinct (test is self-calibrating)");

    Sequence seq;
    seq.ppqn = 48;
    seq.length = 8192;
    seq.size = 8192 - 0x10;
    Track track;
    track.offset = 0x20;
    track.events.push_back(makeControl(0xF8, 12));
    track.events.push_back(makeTuning());
    // The Prelude's own opening arpeggio shape: C-D-E-G, a note every 12 ticks, dur 10 of 12.
    track.events.push_back(makeNote(0, 10, 12, 60));
    track.events.push_back(makeNote(12, 10, 12, 62));
    track.events.push_back(makeNote(24, 10, 12, 64));
    track.events.push_back(makeNote(36, 10, 12, 65));
    track.reachedEnd = true;
    seq.tracks.push_back(std::move(track));

    akseq::play::Player player(seq, options());
    check(player.alternateVoiceOf(0) == 1, "single 0xF8 track gets alternate voice 1");

    // After note 3 (tick 24) and before note 4 (tick 36): the primary last keyed note 2 (62), the
    // alternate last keyed note 3 (64). The old bug held base = 64 for the whole track, so the
    // primary was retuned onto 64 - heard as the D slot repeating the C/E around it.
    run(player, 14000);
    check(player.voicePitch(0) == tuned62,
          "primary bends from its own note 62, not the alternate's 64 (at 14000 frames)");
    check(player.voicePitch(1) == tuned64,
          "alternate bends from its own note 64 (at 14000 frames)");

    // After note 4 (tick 36): the primary last keyed note 4 (65), the alternate still carries
    // note 3 (64). The old bug copied the primary's absolute pitch onto the alternate, retuning
    // the E to G - heard as the G slot doubling.
    run(player, 8050);  // 14000 + 8050 = 22050
    check(player.voicePitch(0) == tuned65,
          "primary bends from its own note 65, not the alternate's 64 (at 22050 frames)");
    check(player.voicePitch(1) == tuned64,
          "alternate keeps its own note 64 while the primary plays 65 (at 22050 frames)");
  }

  std::printf("alternate_voice: %d checks, %d failures\n", g_checks, g_failures);
  if (g_failures != 0) {
    std::printf("alternate_voice: FAIL\n");
    return 1;
  }
  std::printf("alternate_voice: PASS\n");
  return 0;
}
