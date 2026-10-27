// Akao Sequencer — an ADSR register write must reach a note that is ALREADY SOUNDING.
//
// THE DEFECT THIS PINS (2026-10-27, the user: "the beach issue is more ADSR than samples ... the ADSR is not
// playing correctly on SC 02"). Chrono Trigger's per-song envelope page `$1F80` is the NEUTRAL pair for every
// program in `999 Quiet Beach`, so that song's real envelopes exist only as sequence commands -- and on its
// slot-2 tracks the sustain-rate command arrives 12 ticks AFTER the note-on (measured with
// tools/ff6_spc_dump: track 0 note at tick 64, `$E0` sustain rate at tick 76). `Player` stored such an edit
// and only reconfigured the voice at the NEXT note-on, on the assumption that writing an envelope mid-note
// "would restart its attack". On the S-DSP a register write changes the RATE of the current segment; thelevel
// and phase continue, so the hardware applies it to the sounding note. Quiet Beach therefore played its notes
// on the neutral envelope and never on the shaped one.
//
// THIS TEST IS THE DISCRIMINATOR. One note is held with sustain rate 127 (hold). Half-way through, a
// `0xB1 AdsrSustainRate 0` (fastest decay) arrives. The envelope level must fall after it; before the fix it
// stayed at full scale. A retrigger would be visible as a level that RESETS to 0 and climbs again, which the
// second check rules out.
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/play/player.h"

#include <cstdint>
#include <cstdio>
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
// ppqn 48 at PlayerOptions' 120 BPM default: 1 tick = 60 / (120 * 48) s, so 96 ticks = 1.0 s.
constexpr std::int32_t kEditTick = 120;  // 1.25 s

std::uint32_t g_offset = 0x20;

Event control(std::uint8_t opcode, std::int32_t tick, int a, int b = 0, int c = 0) {
  Event e;
  e.offset = g_offset++;
  e.opcode = opcode;
  e.operandBytes = 3;
  e.category = Category::Control;
  e.mnemonic = "Control";
  e.tick = tick;
  e.raw[0] = static_cast<std::uint8_t>(a);
  e.raw[1] = static_cast<std::uint8_t>(b);
  e.raw[2] = static_cast<std::uint8_t>(c);
  return e;
}

Event note(std::int32_t tick, std::int32_t duration, int key) {
  Event e;
  e.offset = g_offset++;
  e.opcode = 0x0B;
  e.operandBytes = 0;
  e.category = Category::Note;
  e.mnemonic = "Note";
  e.tick = tick;
  e.duration = duration;
  e.deltaTime = duration;
  e.key = key;
  return e;
}

// One track, one long note. The envelope is written FIRST (attack fastest, sustain level full, sustain rate
// hold), the note starts, and the sustain-rate edit arrives while it sounds.
Sequence heldNoteWithLateSustainEdit() {
  Sequence seq;
  seq.ppqn = 48;
  seq.length = 8192;
  seq.size = 8192 - 0x10;
  Track track;
  track.offset = 0x20;
  track.events.push_back(control(0xAD, 0, 0));   // AdsrAttackRate: fastest
  track.events.push_back(control(0xAE, 0, 1));   // AdsrDecayRate: slow, so the sustain segment is reached
  track.events.push_back(control(0xAF, 0, 15));  // AdsrSustainLevel: full scale
  track.events.push_back(control(0xB1, 0, 127)); // AdsrSustainRate: hold
  // Sustain mode 6 = bit 2 exponential | bit 1 DECREASE, the pair the SNES converter emits (`0xBB` = 6 in
  // every converted CT slot envelope). Without the decrease bit a sustain RATE of 0 increases to full scale,
  // which is a different envelope and would pass for the wrong reason.
  track.events.push_back(control(0xBB, 0, 6));
  track.events.push_back(note(4, 480, 72));
  track.events.push_back(control(0xB1, kEditTick, 0));  // fastest decay, mid-note
  track.reachedEnd = true;
  seq.tracks.push_back(std::move(track));
  return seq;
}

}  // namespace

int main() {
  std::printf("adsr_sounding_note: an ADSR edit reaches a note that is already sounding\n");
  const Sequence seq = heldNoteWithLateSustainEdit();
  akseq::play::PlayerOptions options;
  options.sampleRate = kSampleRate;
  options.playbackSeconds = 0.0;
  options.fadeSeconds = 0.0;
  options.loop = false;
  akseq::play::Player player(seq, options);
  std::vector<std::int16_t> pcm(static_cast<std::size_t>(kSampleRate) * 2, 0);
  auto renderChunk = [&](double seconds) {
    const std::size_t frames = static_cast<std::size_t>(seconds * kSampleRate);
    player.render(pcm.data(), frames);
  };

  renderChunk(0.5);
  const std::uint16_t before = player.voiceLevel(0);
  renderChunk(0.6);  // t = 1.1 s, still before the edit at 1.25 s
  const std::uint16_t stillHeld = player.voiceLevel(0);
  renderChunk(1.0);  // t = 2.1 s, well after the edit
  const std::uint16_t after = player.voiceLevel(0);

  std::printf("  voice 0 level: 0.5 s = %u, 1.1 s = %u, 2.1 s = %u (edit at 1.25 s)\n", before, stillHeld,
              after);
  check(before > 20000, "the held note reaches full scale under a sustain-rate 127 hold");
  check(stillHeld > 20000, "it is still at full scale just before the sustain-rate edit");
  // THE FIX: the edit applies to the sounding note, so the fastest sustain rate has decayed it to silence.
  // Before the fix this was ~32767 (the edit was stored and waited for the next note-on, which never came).
  check(after < 2000, "the mid-note sustain-rate edit decays the SOUNDING note (was ~32767 before the fix)");
  if (g_failures == 0) {
    std::printf("adsr_sounding_note: %d check(s), 0 failures\n", g_checks);
  } else {
    std::printf("adsr_sounding_note: %d check(s), %d failure(s)\n", g_checks, g_failures);
  }
  return g_failures == 0 ? 0 : 1;
}
