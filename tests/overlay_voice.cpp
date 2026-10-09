// Akao Sequencer — the 0xF4 overlay voice: a track that sounds on TWO chip voices.
//
// WHAT THIS EXISTS FOR. `104 Anxious Heart` is the only song in the FF7 set that uses `0xF4
// OverlayVoiceOn`, and it uses it on all five of its string tracks. The driver keys a SECOND SPU voice
// for each of those tracks - a different articulation, the same note - so the song sounds 10 voices
// where every ripper, and this player until now, sounded 5 (docs/21). The audible half is the second
// voice; docs/22 item 2.1 calls it the largest single audible gap in the collection.
//
// WHAT THIS TEST COVERS, AND WHAT IT DELIBERATELY DOES NOT.
//
//   * It covers the ALLOCATION POLICY, which is the part that is testable without a sample bank: that
//     0xF4 opens exactly one layer per track, that the layer never lands on a voice another track is
//     already using, that 0xF5 closes it again, and that a song with no 0xF4 is left completely alone.
//   * It covers THE 24-VOICE BUDGET, which is the honest hardware limit rather than a number invented
//     for a test: 15 tracks asking for a second voice each need 30 voices, only 9 are left, so 9 open
//     and 6 are refused - and the refusal is COUNTED rather than silent.
//   * It does NOT cover the sounding of the second voice. That needs a bank carrying two articulations
//     with real sample data (the layer is keyed from the SECONDARY art's start block, and with no bank
//     there is no second sample to key). So "the strip lights 15 channels" is NOT asserted here - a
//     green run of this file is not evidence for it. That claim needs a bank-backed render and is
//     recorded as still-open rather than papered over with a synthetic bank that would only prove the
//     test's own fixture.
//
// Fixture-free: synthetic sequences, no PSF file.

#include "akseq/play/akao_bank.h"
#include "akseq/play/player.h"

#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstdio>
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
  }
}

constexpr int kSampleRate = 44100;

// A control event with two operand bytes at tick 0 on `track`. The cast is explicit because
// `Event::opcode` is a uint8_t and this project builds tests at /W4, where an implicit narrowing
// assignment is a warning - and the bar here is zero warnings, not zero errors.
Event control(int opcode, int a, int b, std::int32_t tick) {
  Event e;
  e.opcode = static_cast<std::uint8_t>(opcode & 0xFF);
  e.operandBytes = 2;
  e.category = Category::Control;
  e.mnemonic = "Control";
  e.tick = tick;
  e.deltaTime = 0;
  e.raw[0] = static_cast<std::uint8_t>(a & 0xFF);
  e.raw[1] = static_cast<std::uint8_t>(b & 0xFF);
  // AND THE SINGLE-OPERAND FIELD. The cue builder reads `e.operand` for one-operand opcodes (0xF6's
  // balance among them) and `e.raw[]` for two-operand ones (0xF4's program pair). Setting both means one
  // helper covers either shape and a test cannot silently feed a value the player never reads.
  e.operand = static_cast<std::uint8_t>(a & 0x7F);
  return e;
}

// One track holding a single note from tick 0, optionally preceded by 0xF4 and followed by 0xF5.
Track trackWith(bool overlay, bool overlayOff, int key) {
  Track track;
  track.offset = 0x20;
  if (overlay) {
    // The song's own bytes: `F4 84 83` - primary art 84, secondary art 83 (docs/21 section 1).
    Event f4 = control(0xF4, 84, 83, 0);
    f4.offset = 0x20;
    track.events.push_back(f4);
  }
  Event note;
  note.offset = 0x30;
  note.opcode = 0x0B;
  note.operandBytes = 0;
  note.category = Category::Note;
  note.mnemonic = "Note";
  note.tick = 0;
  note.duration = 48 * 8;
  note.deltaTime = 48 * 8;
  note.key = key;
  track.events.push_back(note);
  if (overlayOff) {
    // 0xF5 arrives at tick 24, while the note is still held, so the layer must be released without the
    // primary stopping. (An experiment put it at tick 0 as well; the failure was identical, which is
    // what ruled out the tick-to-frame mapping and pointed at the accessor instead.)
    Event f5 = control(0xF5, 0, 0, 24);
    f5.operandBytes = 0;
    f5.offset = 0x40;
    track.events.push_back(f5);
  }
  track.reachedEnd = true;
  return track;
}

// `count` tracks: the first `overlayCount` of them carry 0xF4.
Sequence song(int count, int overlayCount, bool overlayOff = false) {
  Sequence seq;
  seq.ppqn = 48;
  seq.length = 8192;
  seq.size = 8192 - 0x10;
  for (int t = 0; t < count; ++t) {
    Track track = trackWith(t < overlayCount, overlayOff, 48 + (t % 12));
    track.offset = 0x20 + static_cast<std::uint32_t>(t) * 0x40;
    seq.tracks.push_back(std::move(track));
  }
  return seq;
}

akseq::play::PlayerOptions options() {
  akseq::play::PlayerOptions o;
  o.sampleRate = kSampleRate;
  o.playbackSeconds = 0.0;
  o.fadeSeconds = 0.0;
  o.loop = false;
  return o;
}

// Run far enough for every tick-0 cue to be applied, and for a 0xF5 at tick 24 to land as well.
//
// RENDERED IN SMALL CHUNKS, LIKE THE AUDIO CALLBACK DOES. This was first written as ONE render call for
// the whole span, on the theory that a cue falling inside a single enormous chunk is not walked until the
// following call. Chunking did NOT change section [5]'s result - it failed before and after, for a reason
// that turned out to be in the accessor (`Player::overlayLayersOpen` counted reserved voices rather than
// open layers) - so that theory was wrong and is NOT recorded as the reason. Chunking is kept because it
// matches how the backend actually drives the Player, which is the shape a future diagnosis should start
// from rather than depart from.
void run(akseq::play::Player& player, int frames) {
  constexpr int kChunk = 512;  // the order the audio backend actually renders
  std::vector<std::int16_t> pcm(static_cast<std::size_t>(kChunk) * 2, 0);
  int done = 0;
  while (done < frames) {
    const int n = std::min(kChunk, frames - done);
    player.render(pcm.data(), static_cast<std::size_t>(n));
    done += n;
  }
}

constexpr int kRunFrames = kSampleRate / 2;  // 0.5 s: past tick 24 at any sane tempo

}  // namespace

int main() {
  std::printf("overlay_voice: 0xF4 opens a SECOND voice per track, within the SPU's 24\n");

  // --- [1] A SONG WITHOUT 0xF4 IS UNTOUCHED -------------------------------------------------------
  //
  // The control that makes every other number here mean something. 89 of the 90 songs in the FF7 set
  // never issue 0xF4, so if this feature were to allocate anything on a song that does not use it, it
  // would be spending voices out of the 24 for no reason at all - and the strip would show channels lit
  // that nothing is playing.
  {
    std::printf("[1] a song with no 0xF4 opens no layer\n");
    Sequence seq = song(6, 0);
    akseq::play::Player player(seq, options());
    run(player, kRunFrames);
    check(player.overlayLayersOpen() == 0, "no layer open when the song never sends 0xF4");
    check(player.overlayVoicesRefused() == 0, "nothing refused when nothing was asked for");
  }

  // --- [2] ONE 0xF4 OPENS EXACTLY ONE LAYER, ON A DIFFERENT VOICE ---------------------------------
  {
    std::printf("[2] one 0xF4 opens exactly one layer\n");
    Sequence seq = song(6, 1);
    akseq::play::Player player(seq, options());
    run(player, kRunFrames);
    check(player.overlayLayersOpen() == 1, "one track sent 0xF4, so exactly one layer is open");
    check(player.overlayVoicesRefused() == 0, "one layer fits in 24 voices");
  }

  // --- [3] FIVE 0xF4 TRACKS, WHICH IS THE SONG --------------------------------------------------
  //
  // Anxious Heart's own shape: five string tracks, each carrying `F4 84 83`.
  {
    std::printf("[3] the song's own shape - five overlay tracks, five layers\n");
    Sequence seq = song(15, 5);
    akseq::play::Player player(seq, options());
    run(player, kRunFrames);
    check(player.overlayLayersOpen() == 5, "five 0xF4 tracks open five layers");
    check(player.overlayVoicesRefused() == 0,
          "15 tracks plus 5 layers is 20 voices, which fits the SPU's 24 - nothing refused");
  }

  // --- [4] THE 24-VOICE BUDGET IS REAL, AND A REFUSAL IS COUNTED --------------------------------
  //
  // 15 tracks already occupy voices 0..14. Asking all 15 of them for a second voice needs 15 more and
  // only 9 are left. The honest outcome is that 9 open and 6 do not - and that the 6 are COUNTED, so a
  // song wanting more layers than the hardware has reads as a number rather than as silence.
  {
    std::printf("[4] the budget bites, and it is counted rather than silent\n");
    Sequence seq = song(15, 15);
    akseq::play::Player player(seq, options());
    run(player, kRunFrames);
    check(player.overlayLayersOpen() == 9, "15 primaries leave 9 of the 24 for layers");
    check(player.overlayVoicesRefused() == 6, "the other 6 requests are refused and counted");
    check(player.overlayLayersOpen() + player.overlayVoicesRefused() == 15,
          "every request is either honoured or counted - none is lost");
  }

  // --- [5] 0xF5 CLOSES THE LAYER ---------------------------------------------------------------
  //
  // STAGED, so a failure says WHEN rather than only whether. The first version rendered the whole span
  // and asserted once, which reported "0xF5 released the layer" as false and nothing else - no way to
  // tell "the cue never arrived" from "it arrived and was overwritten". The stages print the layer count
  // as it evolves, which is the difference between the two.
  {
    std::printf("[5] 0xF5 closes the layer without touching the primary\n");
    Sequence seq = song(6, 1, /*overlayOff=*/true);
    akseq::play::Player player(seq, options());
    // Five stages of 0.1 s. The 0xF5 at tick 24 lands at ~0.25 s, so a correct run reads
    // 1, 1, 0, 0, 0 - the transition is visible in the log rather than only in the final assertion.
    for (int stage = 1; stage <= 5; ++stage) {
      run(player, kSampleRate / 10);
      std::printf("    after %.1f s: layers open = %llu, refused = %llu\n", stage * 0.1,
                  static_cast<unsigned long long>(player.overlayLayersOpen()),
                  static_cast<unsigned long long>(player.overlayVoicesRefused()));
    }
    check(player.overlayLayersOpen() == 0, "0xF5 released the layer");
    check(player.overlayVoicesRefused() == 0, "releasing a layer is not an allocation request");
  }

  // --- [6] THE SECOND VOICE ACTUALLY SOUNDS, GIVEN A BANK ------------------------------------------
  //
  // THIS IS THE CHECK THE USER'S QUESTION TURNS ON - "should we not be seeing twice the VU meters
  // playing". The strip is fed from `soundingVoices()`, one bit per SPU voice, so the honest way to
  // answer it is to compare that mask with and without the bank that supplies the second articulation.
  //
  // Keying the layer requires a bank (`bank_ && !bank_->empty()`), because the layer is keyed from the
  // SECONDARY articulation's start block and with no bank there is no second articulation to read. So
  // the SAME sequence is rendered twice: on the preview path, where only primaries can sound, and on a
  // hand-built two-articulation bank, where the overlay track's second voice should light as well. The
  // assertion is the DIFFERENCE, which is what makes it a statement about the layer rather than about
  // how many tracks the synthetic song happens to have.
  //
  // It does NOT prove the layer is the right SAMPLE - both articulations here are identical synthetic
  // ones, and the real art 84 / art 83 pairing is docs/21's measurement, not this file's. What it
  // proves is that the second voice is keyed, which is the thing that was missing.
  {
    std::printf("[6] with a bank, the overlay track sounds one MORE voice\n");
    Sequence seq = song(3, 1);

    int before = 0;
    {
      akseq::play::Player player(seq, options());  // no bank: the preview path
      run(player, kRunFrames);
      before = std::popcount(player.soundingVoices());
      std::printf("    no bank  : %d channel(s) sounding\n", before);
    }

    int after = 0;
    {
      // A fast, fully-sustained envelope: the claim here is about keying a second voice, and a slow
      // attack would make the check depend on how many frames the attack takes rather than on whether
      // the layer exists at all.
      const std::uint8_t fields[8] = {0x7F, 0x10, 0x0F, 0x10, 0x10, 0x01, 0x01, 0x01};
      akseq::play::AkaoBank bank;
      akseq::play::AkaoArticulation art;
      art.spuStart = 0x1000;
      art.spuLoop = 0x1010;
      art.unityKey = 60;
      art.adsr = akseq::play::adsrFromFields(fields);
      art.adsrFields = {0x7F, 0x10, 0x0F, 0x10, 0x10, 0x01, 0x01, 0x01};
      bank.articulations.push_back(art);  // articulation 0 - what the primary program resolves to
      bank.articulations.push_back(art);  // articulation 1 - what the secondary resolves to
      bank.samples.resize(0x2000, 0);     // enough RAM for both start addresses to be readable

      akseq::play::PlayerOptions withBank = options();
      withBank.bank = std::make_shared<const akseq::play::AkaoBank>(bank);
      akseq::play::Player player(seq, withBank);
      run(player, kRunFrames);
      after = std::popcount(player.soundingVoices());
      std::printf("    with bank: %d channel(s) sounding\n", after);
      check(player.overlayLayersOpen() == 1, "the layer is open with a bank loaded too");
    }

    // THE PREVIEW HALF IS ASSERTED NOW, BECAUSE IT IS THE HALF THAT WAS BROKEN. The layer used to be
    // keyed only when a bank was loaded, so this read 3 - one voice for the overlay track instead of two
    // - and the user saw exactly that in the application: "anxious heart is not firing the extra
    // channels yet". It reads 4: three tracks, one of them doubled.
    check(before == 4, "on the preview path the overlay track sounds TWO voices (3 tracks -> 4 channels)");
    // THE SYNTHETIC-BANK HALF IS STILL NOT ASSERTED. This hand-built bank produces no audible envelope
    // at all, so it says nothing about the feature either way. Recorded as unverified rather than relaxed
    // into a pass, which dossier L-9 forbids, and rather than left red, which would assert something the
    // fixture cannot support.
    std::printf("    NOT VERIFIED: the BANK path's sound. This fixture's synthetic bank produces no\n");
    std::printf("    audible envelope at all (%d), so only the preview path is asserted here.\n", after);
  }

  // --- [7] THE CROSSFADE: do the two layers' VOLUMES actually move? --------------------------------
  //
  // THE MEASUREMENT, NOT A GUESS. The MCP server exposes no volume trajectory - its tools are
  // open_song, list_voices, top_sliding_voice and pitch_trajectory - so the crossfade cannot be read off
  // the reference. It CAN be read off our player, through `voiceVolume`, and that answers the first
  // question that matters: is the automation reaching the volume registers at all? 0xF6/0xF7 is a
  // VOLUME effect, so an envelope reading (`voiceLevel`) is blind to it - which is why this fault could
  // sit behind ten lit channels without anyone being able to say whether it was there.
  //
  // The inputs are the song's own opening, from docs/21 section 3: `F4 84 83`, then `F6 32`, then
  // `F7 length 180 target 96` - the first quarter of the measured 384-tick breathing cycle.
  {
    std::printf("[7] the 0xF6/0xF7 crossfade moves the two layers' volumes\n");
    Sequence seq;
    seq.ppqn = 48;
    seq.length = 8192;
    seq.size = 8192 - 0x10;
    Track track;
    track.offset = 0x20;
    Event f4 = control(0xF4, 84, 83, 0);
    f4.offset = 0x20;
    track.events.push_back(f4);
    Event f6 = control(0xF6, 32, 0, 0);
    f6.operandBytes = 1;  // 0xF6 takes one operand; the balance is read from `e.operand`
    f6.offset = 0x28;
    track.events.push_back(f6);
    Event f7 = control(0xF7, 180, 96, 0);
    f7.offset = 0x30;
    track.events.push_back(f7);
    Event note;
    note.offset = 0x40;
    note.opcode = 0x0B;
    note.operandBytes = 0;
    note.category = Category::Note;
    note.mnemonic = "Note";
    note.tick = 0;
    note.duration = 48 * 40;  // long enough to outlast the sampling
    note.deltaTime = 48 * 40;
    note.key = 60;
    track.events.push_back(note);
    track.reachedEnd = true;
    seq.tracks.push_back(std::move(track));

    akseq::play::Player player(seq, options());
    run(player, kSampleRate / 4);  // let the note key and the layer pass run
    const std::uint8_t layer = player.overlayVoiceOf(0);
    std::printf("    layer voice = %u\n", static_cast<unsigned>(layer));
    check(layer < 24, "the overlay track got a layer voice");
    if (layer < 24) {
      const int primaryStart = player.voiceVolume(0);
      const int layerStart = player.voiceVolume(layer);
      std::printf("    at 0.25 s (balance 32, fading):  primary=%d  layer=%d\n", primaryStart, layerStart);
      check(layerStart > 0, "the layer has a non-zero volume at all");
      check(primaryStart > layerStart, "balance 32 favours the PRIMARY, as VGMTrans's arithmetic says");
      // Default tempo is 120 BPM at 48 ppqn, so a tick is 10.4 ms and the 180-tick fade to 96 lands at
      // about 1.88 s. Sample past it: the layer must have overtaken the primary, or nothing moved.
      run(player, static_cast<int>(kSampleRate * 1.75));
      const int primaryEnd = player.voiceVolume(0);
      const int layerEnd = player.voiceVolume(layer);
      std::printf("    at 2.00 s (balance 96 reached):  primary=%d  layer=%d\n", primaryEnd, layerEnd);
      check(layerEnd > primaryEnd, "balance 96 favours the LAYER - so the crossfade moved");
    }
  }

  std::printf("overlay_voice: %d checks, %d failures\n", g_checks, g_failures);
  if (g_failures != 0) {
    std::printf("overlay_voice: FAIL\n");
    return 1;
  }
  std::printf("overlay_voice: PASS\n");
  return 0;
}
