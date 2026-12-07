// Known-answer tests for engine-wide utilities.
//
// SHA-256 is checked against the published FIPS 180-4 vectors, so the digest primitive does not
// rest on our own reading of the algorithm. Also checks that chunked updates agree with one-shot
// updates, which is where buffering bugs actually live.
//
// Needs no fixtures. Exit codes: 0 pass, 1 failure.

#include "akseq/base/sha256.h"
#include "akseq/chip/nes_apu.h"
#include "akseq/hub/hub_score.h"
#include "akseq/hub/psx_projection.h"
#include "akseq/hub/psx_realize.h"
#include "akseq/play/hub_schedule.h"
#include "akseq/play/nes_apu_renderer.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/bank_pcm_material.h"
#include "akseq/play/software_mixer_renderer.h"
#include "akseq/play/spu2_renderer.h"
#include "akseq/hub/source_byte_projection.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/play/player.h"

#include <cmath>
#include <cstdio>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

using akseq::base::Sha256;

namespace {

int g_pass = 0;
int g_fail = 0;

void check(const std::string& what, const std::string& got, const std::string& want) {
  if (got == want) {
    ++g_pass;
    std::printf("  [ ok ] %s\n", what.c_str());
  } else {
    ++g_fail;
    std::printf("  [FAIL] %s\n         got  %s\n         want %s\n", what.c_str(), got.c_str(),
                want.c_str());
  }
}

}  // namespace

int main() {
  std::printf("utility known-answer tests\n\n");

  // Published SHA-256 test vectors.
  check("SHA-256 of the empty string", Sha256::hexOf(std::string_view{}),
        "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
  check("SHA-256 of \"abc\"", Sha256::hexOf(std::string_view{"abc"}),
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  check("SHA-256 of the 56-byte two-block vector",
        Sha256::hexOf(std::string_view{"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"}),
        "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
  check("SHA-256 of 64 x 'a' (exactly one block)",
        Sha256::hexOf(std::string(64, 'a')),
        "ffe054fe7ae0cb6dc65c3af9b61d5209f439851db43d0ba5997337df154668eb");
  check("SHA-256 of one million x 'a'",
        Sha256::hexOf(std::string(1000000, 'a')),
        "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");

  // Chunked updates must agree with one-shot updates: this exercises the block buffering,
  // including the boundary cases where a chunk ends mid-block.
  {
    const std::string text = "Akao Sequencer content digest boundary test - 0123456789";
    const std::string oneShot = Sha256::hexOf(text);
    bool allAgree = true;
    for (std::size_t chunk : {std::size_t{1}, std::size_t{7}, std::size_t{55}, std::size_t{56},
                             std::size_t{57}, std::size_t{63}, std::size_t{64}, std::size_t{65}}) {
      Sha256 hasher;
      for (std::size_t i = 0; i < text.size(); i += chunk) {
        hasher.update(std::string_view(text).substr(i, chunk));
      }
      if (hasher.hex() != oneShot) allAgree = false;
    }
    check("chunked updates match the one-shot digest", allAgree ? "agree" : "disagree", "agree");
  }

  // Raw-byte overload must agree with the text overload.
  {
    const std::string text = "bytes";
    const auto bytes = std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(text.data()), text.size());
    check("byte-span and string overloads agree", Sha256::hexOf(bytes), Sha256::hexOf(text));
  }

  // ---- the AKAO decoder's DRUM KEY RULE ----------------------------------------------------------
  //
  // A drum track's note bytes do NOT select a pitch through the octave register: VGMTrans fixes them to
  // octave 2, so the key is `24 + note/11` whatever 0xA5/0xA6/0xA7 last set. Ours was unconditional
  // `octave*12 + note/11`, which put every drum note one or two octaves out. Measured against the
  // reference: 23 of the 90 FF7 files diverged, and EVERY divergence was a drum note, off by a whole 12
  // or 24. Playback survived it by accident - the player reads `key % 12` for its drum records - but the
  // piano roll, the editor and any MIDI export treat the key as absolute.
  //
  // The image below is hand-built so the rule is checkable with no fixture, and its two tracks differ
  // ONLY by the 0xEC DrumOn, so the check cannot pass for the wrong reason. Both tracks set Octave 3
  // first, which is what made the old code wrong.
  {
    std::vector<std::uint8_t> image(0x60, 0);
    image[0] = 'A';
    image[1] = 'K';
    image[2] = 'A';
    image[3] = 'O';
    image[6] = 0x50;  // size = 0x50, so the sequence is 0x60 long - the whole image
    image[0x10] = 0x03;  // two tracks
    // Track pointers are relative to one past their own slot: table at 0x14, tracks at 0x1C and 0x24.
    image[0x14] = 6;   // 0x16 + 6 = 0x1C
    image[0x16] = 12;  // 0x18 + 12 = 0x24

    // Track 1: Octave 3, note, End. No drum kit.
    image[0x1C] = 0xA5;
    image[0x1D] = 0x03;
    image[0x1E] = 0x0B;  // relative key 1
    image[0x1F] = 0xA0;

    // Track 2: Octave 3, DrumOn, note, DrumOff, note, End.
    image[0x24] = 0xA5;
    image[0x25] = 0x03;
    image[0x26] = 0xEC;
    image[0x27] = 0x00;  // the kit's relative offset; the decoder does not resolve it
    image[0x28] = 0x00;
    image[0x29] = 0x0B;
    image[0x2A] = 0xED;  // DrumOff
    image[0x2B] = 0x0B;
    image[0x2C] = 0xA0;

    const auto decoded = akseq::codec::akao::decode(image, 0);
    if (!decoded.ok()) {
      check("the synthetic AKAO image decodes", std::string(akseq::base::codeName(decoded.error.code)),
            "ok");
    } else {
      check("the synthetic AKAO image decodes", "ok", "ok");
      const auto& tracks = decoded.value.tracks;
      check("it has two tracks", std::to_string(tracks.size()), "2");
      if (tracks.size() == 2) {
        // A pitched note at octave 3 with relative key 1 is 3*12 + 1 = 37.
        const int pitched = tracks[0].events.size() >= 2 ? tracks[0].events[1].key : -1;
        check("a note on a PITCHED track uses the octave register", std::to_string(pitched), "37");
        // With a drum kit the octave register is ignored and the key is 2*12 + 1 = 25.
        const int onKit = tracks[1].events.size() >= 3 ? tracks[1].events[2].key : -1;
        check("a note on a DRUM track ignores the octave register", std::to_string(onKit), "25");
        // And 0xED DrumOff puts it back. This is the control: the same image, the same note byte.
        const int afterOff = tracks[1].events.size() >= 5 ? tracks[1].events[4].key : -1;
        check("and DrumOff returns the note to the octave register", std::to_string(afterOff), "37");
      }
    }
  }

  // ---- THE NES APU CORE (docs/189 P5 groundwork): the documented 2A03 laws, pinned without an oracle ----
  {
    akseq::chip::NesApu apu;
    apu.writeRegister(0x4015, 0x0F);  // enable all four music channels
    // PULSE: f = CPU / (16 * (timer + 1)); timer = 253 -> ~440.4 Hz.
    apu.writeRegister(0x4002, 0xFD);
    apu.writeRegister(0x4003, 0x08);  // timer high 0, length index 1
    const double pulse = apu.pulseFrequencyHz(0);
    check("NES APU: pulse frequency follows CPU / (16*(timer+1))",
          std::to_string(pulse), std::to_string(akseq::chip::NesApu::kCpuHz / (16.0 * 254.0)));
    // TRIANGLE: f = CPU / (32 * (timer + 1)); timer = 255.
    apu.writeRegister(0x400A, 0xFF);
    apu.writeRegister(0x400B, 0x00);
    const double triangle = apu.triangleFrequencyHz();
    check("NES APU: triangle frequency follows CPU / (32*(timer+1))",
          std::to_string(triangle), std::to_string(akseq::chip::NesApu::kCpuHz / (32.0 * 256.0)));
    // NOISE: the NTSC period table's first entry is 4 CPU cycles.
    apu.writeRegister(0x400E, 0x00);
    const double noise = apu.noiseFrequencyHz();
    check("NES APU: noise frequency comes from the NTSC period table",
          std::to_string(noise), std::to_string(akseq::chip::NesApu::kCpuHz / 4.0));
    // ENVELOPE: quarter-frame decay (240 Hz). 50 ms = 12 quarter frames -> decay 15 -> 3.
    akseq::chip::NesApu envApu;
    envApu.writeRegister(0x4000, 0x00);  // pulse 1: envelope, divider 0, decay starts at 15
    envApu.writeRegister(0x4015, 0x01);
    envApu.writeRegister(0x4002, 0xFD);
    envApu.writeRegister(0x4003, 0x08);
    const std::uint8_t before = envApu.pulseVolume(0);
    std::vector<float> left(2205, 0.0F), right(2205, 0.0F);  // 50 ms at 44.1 kHz
    envApu.render(left.data(), right.data(), left.size());
    const std::uint8_t after = envApu.pulseVolume(0);
    const int quarterFrames = static_cast<int>(before) - static_cast<int>(after);
    // 50 ms at 240 Hz is 12 quarter frames; a sample boundary can land on either side of the last one, so accept 11 or 12
    // decrements (the rate law, not a frame-exact sample count, is what this pins).
    const bool decayRateCorrect = quarterFrames == 11 || quarterFrames == 12;
    check("NES APU: the 240 Hz quarter frame decays the envelope (" + std::to_string(quarterFrames) +
              " quarter frame(s) in 50 ms)",
          decayRateCorrect ? "ok" : "wrong rate", "ok");
    bool audible = false;
    bool inRange = true;
    for (float sample : left) {
      if (sample > 0.0F) audible = true;
      if (sample < -1.0F || sample > 1.0F) inRange = false;
    }
    check("NES APU: an enabled pulse channel produces sound", audible ? "audible" : "silent", "audible");
    check("NES APU: the mix stays inside the float bus range", inRange ? "in-range" : "out-of-range", "in-range");
    // SILENCE: disabling everything must render a silent (zero) bus, not a DC offset.
    akseq::chip::NesApu silent;
    silent.writeRegister(0x4015, 0x00);
    std::vector<float> zero(128, 1.0F);
    silent.render(zero.data(), zero.data(), zero.size());
    bool allZero = true;
    for (float sample : zero) {
      if (sample != 0.0F) allZero = false;
    }
    check("NES APU: disabled channels render exactly silence", allZero ? "silent" : "not silent", "silent");
    check("NES APU: a disabled channel is reported inactive",
          silent.channelActive(0) ? "active" : "inactive", "inactive");
    // FRAME MODE: the 5-step sequencer is selectable through $4017 bit 7.
    akseq::chip::NesApu mode;
    mode.writeRegister(0x4017, 0x80);
    check("NES APU: $4017 bit 7 selects the 5-step frame mode", mode.frameCounterMode5() ? "mode5" : "mode4",
          "mode5");
  }

  // ---- THE NES APU RENDERER BEHIND play::Renderer (docs/189 P5): a synthetic hub plan must configure, sound and report
  // its own voice-map limits. Fixture-free: the plan is built from a hand-written HubScore.
  {
    using namespace akseq;
    hub::HubScore score;
    score.timing.ticksPerQuarter = 48;
    score.timing.lengthTicks = 96;
    score.timing.tempoMap.push_back({0, 120.0});
    hub::HubTrack melody;
    melody.id = 0;
    melody.voiceKind = "melodic";
    melody.notes.push_back({0, 24, 64.0, 1.0});
    melody.notes.push_back({48, 24, 67.0, 1.0});
    score.tracks.push_back(melody);
    hub::HubTrack bass;
    bass.id = 1;
    bass.voiceKind = "melodic";
    bass.notes.push_back({0, 96, 45.0, 1.0});
    score.tracks.push_back(bass);
    for (int i = 0; i < 3; ++i) {  // the 2A03 has three melodic voices: these are the reported drops
      hub::HubTrack extra;
      extra.id = 2 + i;
      extra.voiceKind = "melodic";
      extra.notes.push_back({0, 12, 60.0, 0.5});
      score.tracks.push_back(extra);
    }
    const play::HubSchedule plan = play::scheduleFromHub(score);
    play::NesApuRenderer renderer;
    std::string error;
    const bool configured = renderer.configureFromPlan(plan, &error);
    check("NES renderer: a valid synthetic plan configures", configured ? "ok" : error, "ok");
    check("NES renderer: lengthTicks follows the plan", std::to_string(renderer.lengthTicks()), "96");
    check("NES renderer: frameAtTick(0) is zero", std::to_string(renderer.frameAtTick(0)), "0");
    const std::uint64_t frame48 = renderer.frameAtTick(48);
    check("NES renderer: tick <-> frame round-trip at bar 1",
          std::to_string(renderer.tickAtFrame(frame48)), "48");
    std::vector<float> left(4410, 0.0F), right(4410, 0.0F);
    renderer.render(left.data(), right.data(), left.size());
    const play::RendererStatus after = renderer.status();
    check("NES renderer: notes actually start", after.notesStarted > 0 ? "started" : "none", "started");
    check("NES renderer: extra tracks are counted as dropped",
          after.notesStolen > 0 ? "dropped" : "none", "dropped");
    check("NES renderer: the voice map is named in the report",
          renderer.report().empty() ? "empty" : "named", "named");
    bool audible = false;
    bool bounded = true;
    bool sounding = renderer.soundingVoiceCount() > 0;
    for (float sample : left) {
      if (std::abs(sample) > 1e-4F) audible = true;
      if (sample < -1.0F || sample > 1.0F) bounded = false;
    }
    check("NES renderer: an assigned note renders audio", audible ? "audible" : "silent", "audible");
    check("NES renderer: the transport bus stays bounded", bounded ? "bounded" : "clipped", "bounded");
    check("NES renderer: soundingVoiceCount reports the active voices", sounding ? "voices" : "none", "voices");
    check("NES renderer: voiceView names the plan track",
          renderer.voiceView(0).track == 0 ? "track0" : "wrong", "track0");
    renderer.releaseAll();
    // The DC blocker has a ~200-sample time constant: ring-out means the LAST sample of a long-enough tail has settled,
    // not that the whole tail integrates to zero.
    std::vector<float> tail(8192, 0.0F);
    renderer.render(tail.data(), tail.data(), tail.size());
    const float settled = std::abs(tail.back());
    check("NES renderer: releaseAll rings out (the DC blocker settles)",
          settled < 1e-3F ? "settled" : "still ringing", "settled");
  }

  // ---- THE NES INSTRUMENT TIMELINE REACHES THE 2A03 (user report 2026-11-15) ------------------------------
  //
  // The report: "the tones are no longer perfect 12.5/25/50/75 % square waves ... tones aren't mapped correctly,
  // the NES kick dpcm is not working, noise doesn't sound correct anymore". The cause was structural: the NES
  // projection carried NO instrument identity, so the renderer assigned its four voices by PLAN ORDER and wrote a
  // hard-coded 50 % duty on both pulses; FF3's noise track overflowed the three melodic voices and was dropped, and
  // the kick took the noise channel.
  //
  // These checks read the RENDERER'S OWN REGISTER WRITES (the observer the Mesen 2 MCP A/B uses), so they fail on
  // any build that loses the voice/duty/period/DAC identity again - the laws are the 2A03's, not this code's.
  {
    using namespace akseq;
    hub::HubScore score;
    score.timing.ticksPerQuarter = 48;
    score.timing.lengthTicks = 192;
    score.timing.tempoMap.push_back({0, 120.0});
    // One track per 2A03 voice, each naming its voice through the program contract (program = voice * 16 + index).
    const auto addTrack = [&score](int id, const char* kind, int program, double pitch,
                                   int durationTicks) {
      hub::HubTrack track;
      track.id = id;
      track.voiceKind = kind;
      track.programs.push_back({0, program, "nes:art:0"});
      track.notes.push_back({0, durationTicks, pitch, 1.0});
      score.tracks.push_back(track);
    };
    addTrack(0, "melodic", 1 * 16, 60.0, 96);      // 25 % pulse
    addTrack(1, "melodic", 0 * 16, 67.0, 96);      // 12.5 % pulse
    addTrack(2, "melodic", 4 * 16, 48.0, 96);      // triangle
    addTrack(3, "melodic", 5 * 16 + 3, 30.0, 96);  // white noise, period code 3
    addTrack(4, "percussion", 6 * 16, 36.0, 24);   // the kick: the DMC's direct DAC
    const play::HubSchedule plan = play::scheduleFromHub(score);
    play::NesApuRenderer renderer;
    std::vector<std::pair<std::uint16_t, std::uint8_t>> writes;
    renderer.setRegisterObserver([&writes](std::uint64_t, std::uint16_t address, std::uint8_t value) {
      writes.push_back({address, value});
    });
    std::string error;
    check("NES voices: a five-voice plan configures",
          renderer.configureFromPlan(plan, &error) ? "ok" : error, "ok");
    std::vector<float> left(8192, 0.0F), right(8192, 0.0F);
    renderer.render(left.data(), right.data(), left.size());
    const auto lastWrite = [&writes](std::uint16_t address) {
      for (auto it = writes.rbegin(); it != writes.rend(); ++it) {
        if (it->first == address) return static_cast<int>(it->second);
      }
      return -1;
    };
    const int pulse1 = lastWrite(0x4000);
    const int pulse2 = lastWrite(0x4004);
    check("NES voices: pulse 1 is written at the 25 % duty its program names (not 50 %)",
          pulse1 >= 0 ? std::to_string((pulse1 >> 6) & 0x03) : std::string("no write"), "1");
    check("NES voices: pulse 2 is written at the 12.5 % duty its program names",
          pulse2 >= 0 ? std::to_string((pulse2 >> 6) & 0x03) : std::string("no write"), "0");
    const int noisePeriod = lastWrite(0x400E);
    check("NES voices: the noise channel gets the source's own period code",
          noisePeriod >= 0 ? std::to_string(noisePeriod & 0x0F) : std::string("no write"), "3");
    const int noisePeriodRegister = lastWrite(0x400C);
    check("NES voices: the noise channel is sounded (constant volume) even though a kick track exists",
          noisePeriodRegister >= 0 && (noisePeriodRegister & 0x10) != 0 ? "sounding" : "silent", "sounding");
    bool dmcHigh = false;
    bool dmcFell = false;
    for (const auto& write : writes) {
      if (write.first != 0x4011) continue;
      if (write.second == akseq::chip::NesApu::kDmcMaxLevel) dmcHigh = true;
      else if (dmcHigh && write.second == 0) dmcFell = true;
    }
    check("NES voices: the kick writes the full-scale $4011 hit (127 then 0)", dmcHigh ? "high" : "none", "high");
    check("NES voices: the kick's DAC level falls inside the render (it is a rectangle, not a held level)",
          dmcFell ? "fell" : "stuck", "fell");
    bool named = false;
    for (const std::string& line : renderer.report()) {
      if (line.find("take their voice, pulse duty and noise code") != std::string::npos) named = true;
    }
    check("NES voices: the report says the notes are instrument-driven", named ? "named" : "missing", "named");
    const play::RendererStatus status = renderer.status();
    check("NES voices: no track is dropped when the plan names five voices",
          status.notesStolen == 0 ? "none" : std::to_string(status.notesStolen), "none");
  }

  // ---- THE 2A03'S DMC TERM AND THE TRIANGLE'S CLOCK LAW (audit of the same report) -------------------------
  {
    // THE DMC'S DIRECT DAC IS PART OF THE MIXER. $4011 = 127 with every other channel silent must land on the
    // documented TND level (159.79/(22638/127+100) = 0.574), and $4011 = 0 must be exact silence.
    akseq::chip::NesApu apu;
    apu.writeRegister(0x4015, 0x0F);
    apu.writeRegister(0x4011, 0x7F);
    std::vector<float> left(64, 0.0F), right(64, 0.0F);
    apu.render(left.data(), right.data(), left.size());
    const float level = left.back();
    check("NES APU: the DMC's direct DAC reaches the mixer at the documented level (0.574)",
          std::to_string(level), std::to_string(159.79F / (22638.0F / 127.0F + 100.0F)));
    apu.writeRegister(0x4011, 0x00);
    apu.render(left.data(), right.data(), left.size());
    check("NES APU: $4011 = 0 returns the DMC's DAC to silence", std::to_string(left.back()), "0.000000");
    // THE TRIANGLE'S ACTUAL PITCH, measured from the rendered audio rather than from the law function: the timer is
    // in CPU cycles (one step each), so f = CPU/(32*(t+1)). The generator used to step every other cycle, an octave
    // low, while `triangleFrequencyHz()` reported the right law - a check on the law could never see it.
    akseq::chip::NesApu triangle;
    triangle.writeRegister(0x4015, 0x04);
    triangle.writeRegister(0x400A, 0xFD);
    triangle.writeRegister(0x400B, 0x08);
    const std::uint32_t rate = 44100;
    std::vector<float> buffer(rate, 0.0F);
    std::vector<float> other(rate, 0.0F);
    triangle.render(buffer.data(), other.data(), buffer.size());
    int crossings = 0;
    // The bus is UNIPOLAR (0 = silence, ~0.5 at a full triangle), so the comparator's level is the buffer's own
    // midpoint rather than a fixed 0.5 (which sits above a triangle's whole swing).
    float low = buffer[0];
    float high = buffer[0];
    for (float sample : buffer) {
      low = std::min(low, sample);
      high = std::max(high, sample);
    }
    const float mid = 0.5F * (low + high);
    for (std::size_t i = 1; i < buffer.size(); ++i) {
      if ((buffer[i - 1] < mid) != (buffer[i] < mid)) ++crossings;
    }
    const double measuredHz = static_cast<double>(crossings) / 2.0;  // one second of audio, two crossings a cycle
    const double expectedHz = akseq::chip::NesApu::kCpuHz / (32.0 * 254.0);
    const double errorCents = 1200.0 * std::log2(measuredHz / expectedHz);
    check("NES APU: the rendered triangle is at the law's pitch, not an octave low (" +
              std::to_string(static_cast<int>(std::lround(errorCents))) + " cents)",
          std::abs(errorCents) < 50.0 ? "in tune" : "wrong octave", "in tune");
  }

  // ---- THE SOFTWARE-MIXER RENDERER BEHIND play::Renderer (docs/189 P5, the IT target's own engine): a synthetic bank
  // (one PSX-ADPCM sample encoded by the tree's own encoder) plus a synthetic hub plan must configure, sound, saturate
  // and be deterministic twice. Fixture-free.
  {
    using namespace akseq;
    std::vector<std::int16_t> sourcePcm(2048);
    for (std::size_t i = 0; i < sourcePcm.size(); ++i) {
      // A WHOLE NUMBER OF PERIODS IN THE SAMPLE: the loop seam is continuous, so this exercises a sustained voice
      // rather than the `loopStart == 0` hard-seam workaround (which the renderer still applies to a real click).
      const double phase = 2.0 * 3.14159265358979323846 * static_cast<double>(i % 64) / 64.0;
      sourcePcm[i] = static_cast<std::int16_t>(12000.0 * std::sin(phase));
    }
    const play::AdpcmStream encoded = play::encodeSpuAdpcm(sourcePcm, 0);  // LOOPED: the voice must sustain
    play::AkaoBank bank;
    bank.spuDest = 0x1000;
    bank.samples = encoded.blocks;
    play::AkaoSampleCollection collection;
    collection.spuDest = 0x1000;
    collection.samples = encoded.blocks;
    play::AkaoArticulation articulation;
    articulation.spuStart = 0x1000;
    articulation.spuLoop = 0x1000;  // one-shot: the loop address equals the start
    articulation.storedRateHz = 44100;
    articulation.unityKey = 60;
    collection.articulations.push_back(articulation);
    bank.collections.push_back(collection);
    bank.articulations.push_back(articulation);

    play::HubSchedule plan;
    plan.ticksPerQuarter = 48;
    plan.lengthTicks = 96;
    plan.tempoMap.push_back(hub::HubTempoPoint{0, 120.0});
    play::ScheduleTrack track;
    track.id = 0;
    track.endTick = 96;
    play::ScheduleNote note;
    note.track = 0;
    note.startTick = 0;
    note.durationTicks = 24;
    note.pitch = 64.0;
    note.velocity = 1.0;
    note.instrumentId = "psx:art:0";
    track.notes.push_back(note);
    note.startTick = 48;
    note.pitch = 67.0;
    track.notes.push_back(note);
    plan.tracks.push_back(track);
    hub::HubInstrument instrument;
    instrument.id = "psx:art:0";
    hub::HubRegion region;
    region.sample = "psx:smp:0";
    instrument.regions.push_back(region);
    plan.instruments.push_back(instrument);
    hub::HubSample sample;
    sample.id = "psx:smp:0";
    sample.encoding = "psx_adpcm";
    sample.sampleRate = 44100;
    sample.rootKey = 60;
    plan.samples.push_back(sample);
    std::string planError;
    check("software mixer: the synthetic plan is valid",
          play::validateHubSchedule(plan, &planError) ? "ok" : planError, "ok");

    play::SoftwareMixerConfig config;
    play::SoftwareMixerRenderer renderer(config, bank);
    std::string error;
    const bool configured = renderer.configureFromPlan(plan, &error);
    check("software mixer: a synthetic bank+plan configures", configured ? "ok" : error, "ok");
    check("software mixer: the bank row decoded to a sample", std::to_string(renderer.decodedSamples()), "1");
    check("software mixer: both planned notes resolve to a sample",
          std::to_string(renderer.plannedNotes()) + "/" +
              std::to_string(renderer.plannedNotesWithSample()),
          "2/2");
    std::vector<float> left(4410, 0.0F), right(4410, 0.0F);
    renderer.render(left.data(), right.data(), left.size());
    const play::RendererStatus after = renderer.status();
    check("software mixer: notes actually start", after.notesStarted > 0 ? "started" : "none", "started");
    check("software mixer: no sample is missing", std::to_string(after.missingSamples), "0");
    bool audible = false;
    bool bounded = true;
    for (float value : left) {
      if (std::abs(value) > 1e-4F) audible = true;
      if (value < -1.0F || value > 1.0F) bounded = false;
    }
    check("software mixer: an assigned note renders audio", audible ? "audible" : "silent", "audible");
    check("software mixer: the transport bus stays bounded", bounded ? "bounded" : "clipped", "bounded");
    check("software mixer: soundingVoiceCount reports the voice",
          renderer.soundingVoiceCount() > 0
              ? "voices"
              : ("none(sounding=" + std::to_string(renderer.soundingVoiceCount()) + ",active=" +
                 std::to_string(after.activeVoices) + ",ended=" + std::to_string(after.notesEnded) + ",started=" +
                 std::to_string(after.notesStarted) + ")"),
          "voices");
    check("software mixer: voiceView names the plan track", renderer.voiceView(0).track == 0 ? "track0" : "wrong",
          "track0");
    // DETERMINISM: the same bank+plan twice must be bit-identical.
    play::SoftwareMixerRenderer twin(config, bank);
    std::string twinError;
    const bool twinConfigured = twin.configureFromPlan(plan, &twinError);
    std::vector<float> twinLeft(4410, 0.0F), twinRight(4410, 0.0F);
    twin.render(twinLeft.data(), twinRight.data(), twinLeft.size());
    bool identical = twinConfigured && twinLeft.size() == left.size();
    for (std::size_t i = 0; identical && i < left.size(); ++i) {
      if (twinLeft[i] != left[i] || twinRight[i] != right[i]) identical = false;
    }
    check("software mixer: the render is deterministic twice", identical ? "identical" : "differs", "identical");
  }
  // ---- THE S-DSP SAMPLE FACTS THE NATIVE ENGINE SOUNDS (regression, user report 2026-11-15): the source-byte projection
  // must declare the material the S-DSP engine actually plays - BRR at the row's SOURCE rate - not the PS1 44.1 kHz
  // transcode. Declaring 44100 made every N-SPC/Suzuki note ~5.7 semitones sharp; a 32000 row that becomes 44100 again
  // fails this check.
  {
    using namespace akseq;
    play::AkaoBank bank;
    bank.spuDest = 0x1000;
    bank.samples.assign(128, 0);
    const auto addRow = [&bank](std::uint32_t rate, int unity) {
      play::AkaoArticulation articulation;
      articulation.spuStart = 0x1000;
      articulation.spuLoop = 0x1000;
      articulation.storedRateHz = rate;
      articulation.unityKey = unity;
      bank.articulations.push_back(articulation);
    };
    addRow(32000, 60);  // an S-DSP row states its source rate
    addRow(0, 48);      // a row that states none falls back to the S-DSP's own 32 kHz clock
    codec::akao::Sequence sequence;
    sequence.driver = codec::akao::SourceDriver::NinSnes;
    sequence.ppqn = 48;
    codec::akao::Track track;
    codec::akao::Event program;
    program.category = codec::akao::Category::Control;
    program.mnemonic = "ProgramChange";
    program.opcode = 0xE7;
    program.raw = {0, 0, 0};
    track.events.push_back(program);
    codec::akao::Event note;
    note.category = codec::akao::Category::Note;
    note.key = 60;
    note.duration = 10;
    note.tick = 0;
    note.raw = {10, 10, 100};
    track.events.push_back(note);
    track.endTick = 10;
    sequence.tracks.push_back(track);
    hub::SourceByteProjectionOptions options;
    options.sourceDriver = "actraiser";
    const hub::SourceByteProjectionResult result = hub::projectSourceByteSequence(sequence, &bank, options);
    const std::string first = result.score.samples.size() > 0
                                  ? result.score.samples[0].encoding + "@" +
                                        std::to_string(result.score.samples[0].sampleRate)
                                  : "none";
    const std::string second = result.score.samples.size() > 1
                                   ? result.score.samples[1].encoding + "@" +
                                         std::to_string(result.score.samples[1].sampleRate)
                                   : "none";
    check("source-byte projection: an S-DSP row is BRR at its source rate", first, "brr@32000");
    check("source-byte projection: a row stating no rate uses the S-DSP clock", second, "brr@32000");
  }
  // ---- THE SPU2 RENDERER BEHIND play::Renderer (docs/189 P5): a synthetic bank + plan must configure, sound through the
  // measured SPU2 reverb unit, saturate and be deterministic twice. Fixture-free.
  {
    using namespace akseq;
    std::vector<std::int16_t> sourcePcm(2048);
    for (std::size_t i = 0; i < sourcePcm.size(); ++i) {
      const double phase = 2.0 * 3.14159265358979323846 * 440.0 * static_cast<double>(i) / 44100.0;
      sourcePcm[i] = static_cast<std::int16_t>(12000.0 * std::sin(phase));
    }
    const play::AdpcmStream encoded = play::encodeSpuAdpcm(sourcePcm, 0);
    play::AkaoBank bank;
    bank.spuDest = 0x1000;
    bank.samples = encoded.blocks;
    play::AkaoArticulation articulation;
    articulation.spuStart = 0x1000;
    articulation.spuLoop = 0x1000;
    articulation.storedRateHz = 44100;
    articulation.unityKey = 60;
    bank.articulations.push_back(articulation);

    play::HubSchedule plan;
    plan.ticksPerQuarter = 48;
    plan.lengthTicks = 96;
    plan.tempoMap.push_back(hub::HubTempoPoint{0, 120.0});
    play::ScheduleTrack track;
    track.id = 0;
    track.endTick = 96;
    play::ScheduleNote note;
    note.track = 0;
    note.startTick = 0;
    note.durationTicks = 24;
    note.pitch = 64.0;
    note.velocity = 1.0;
    note.instrumentId = "psx:art:0";
    track.notes.push_back(note);
    note.startTick = 48;
    note.pitch = 67.0;
    track.notes.push_back(note);
    plan.tracks.push_back(track);
    hub::HubInstrument instrument;
    instrument.id = "psx:art:0";
    hub::HubRegion region;
    region.sample = "psx:smp:0";
    instrument.regions.push_back(region);
    plan.instruments.push_back(instrument);
    hub::HubSample sample;
    sample.id = "psx:smp:0";
    sample.encoding = "psx_adpcm";
    sample.sampleRate = 44100;
    sample.rootKey = 60;
    plan.samples.push_back(sample);

    play::Spu2RendererConfig config;
    config.bank = bank;
    config.reverbPreset = 3;  // Studio Large, the driver's startup default
    play::Spu2Renderer renderer(config);
    std::string error;
    const bool configured = renderer.configureFromPlan(plan, &error);
    check("spu2 mixer: a synthetic bank+plan configures", configured ? "ok" : error, "ok");
    check("spu2 mixer: the bank row decoded to a sample", std::to_string(renderer.nativeSamples()), "1");
    check("spu2 mixer: both planned notes resolve",
          std::to_string(renderer.plannedNotes()) + "/" + std::to_string(renderer.plannedNotesWithSample()), "2/2");
    const bool named = [&renderer] {
      for (const std::string& line : renderer.report()) {
        if (line.find("measured SPU2 unit") != std::string::npos && line.find("core 0") != std::string::npos) return true;
      }
      return false;
    }();
    check("spu2 mixer: the measured SPU2 reverb core is named in the report", named ? "named" : "missing", "named");
    std::vector<float> left(4410, 0.0F), right(4410, 0.0F);
    renderer.render(left.data(), right.data(), left.size());
    const play::RendererStatus after = renderer.status();
    bool audible = false;
    bool bounded = true;
    for (float value : left) {
      if (std::abs(value) > 1e-4F) audible = true;
      if (value < -1.0F || value > 1.0F) bounded = false;
    }
    check("spu2 mixer: notes actually start", after.notesStarted > 0 ? "started" : "none", "started");
    check("spu2 mixer: an assigned note renders audio", audible ? "audible" : "silent", "audible");
    check("spu2 mixer: the transport bus stays bounded", bounded ? "bounded" : "clipped", "bounded");
    check("spu2 mixer: the measured SPU2 reverb unit actually emitted wet energy",
          renderer.reverbWetEnergy() > 0.0 ? "wet" : "dry", "wet");
    play::Spu2Renderer twin(config);
    std::string twinError;
    const bool twinConfigured = twin.configureFromPlan(plan, &twinError);
    std::vector<float> twinLeft(4410, 0.0F), twinRight(4410, 0.0F);
    twin.render(twinLeft.data(), twinRight.data(), twinLeft.size());
    bool identical = twinConfigured;
    for (std::size_t i = 0; identical && i < left.size(); ++i) {
      if (twinLeft[i] != left[i] || twinRight[i] != right[i]) identical = false;
    }
    check("spu2 mixer: the render is deterministic twice", identical ? "identical" : "differs", "identical");
  }
  // ---- THE ENGINE APPLIES A DECAY ENVELOPE (the mechanism FF4's GAIN decay now uses, docs/189 189.21): a synthetic plan
  // with one long note and an envelope lane (instant attack, decay to 10% over 0.4 s) must render a strongly falling RMS.
  // A whole-song RMS cannot prove this (new notes raise it), which is why this is the deterministic pin.
  {
    using namespace akseq;
    play::HubSchedule plan;
    plan.ticksPerQuarter = 48;
    plan.lengthTicks = 48;
    plan.tempoMap.push_back(hub::HubTempoPoint{0, 120.0});  // 48 ticks = 0.5 s
    play::ScheduleTrack track;
    track.id = 0;
    track.endTick = 48;
    play::ScheduleNote note;
    note.track = 0;
    note.startTick = 0;
    note.durationTicks = 48;
    note.pitch = 60.0;
    note.velocity = 1.0;
    note.instrumentId = "psx:art:0";
    track.notes.push_back(note);
    hub::HubAdsrLane lane;
    lane.tick = 0;
    lane.attackSeconds = 0.0;
    lane.decaySeconds = 0.4;
    lane.sustainLevel = 0.1;
    lane.releaseSeconds = 0.008;
    track.envelopes.push_back(lane);
    plan.tracks.push_back(track);
    hub::HubInstrument instrument;
    instrument.id = "psx:art:0";
    hub::HubRegion region;
    region.sample = "psx:smp:0";
    instrument.regions.push_back(region);
    plan.instruments.push_back(instrument);
    hub::HubSample sample;
    sample.id = "psx:smp:0";
    sample.encoding = "brr";
    sample.sampleRate = 32000;
    sample.rootKey = 60;
    plan.samples.push_back(sample);
    std::vector<std::int16_t> pcm(1024);
    for (std::size_t i = 0; i < pcm.size(); ++i) {
      const double phase = 2.0 * 3.14159265358979323846 * 220.0 * static_cast<double>(i) / 32000.0;
      pcm[i] = static_cast<std::int16_t>(12000.0 * std::sin(phase));
    }
    // THE S-DSP ENGINE'S MATERIAL IS BRR (not PSX ADPCM - a wrong-codec source decodes to near-silence, which this test
    // itself caught on its first run).
    const play::BrrEncodeResult stream = play::encodeBrr(pcm, 0, true);
    const std::vector<std::uint8_t> blocks = stream.blocks;
    play::SdspSampleSource source;
    source.brr = std::span<const std::uint8_t>(blocks);
    source.looped = stream.looped;
    source.loopBlock = stream.loopBlock;
    play::SdspEngineConfig config;
    config.sampleRate = 44100;
    config.maxVoices = 8;
    config.masterVolume = 1.0;
    config.samples.push_back(source);
    play::SdspEngine engine;
    std::string error;
    const bool configured = engine.configure(config, plan, &error);
    std::vector<float> left(19845, 0.0F), right(19845, 0.0F);  // 0.45 s
    engine.render(left.data(), right.data(), left.size());
    const auto rms = [&left](std::size_t from, std::size_t to) {
      double sum = 0.0;
      for (std::size_t i = from; i < to; ++i) sum += static_cast<double>(left[i]) * left[i];
      return std::sqrt(sum / static_cast<double>(to - from));
    };
    const double early = rms(0, 4410);
    const double late = rms(left.size() - 4410, left.size());
    check("engine envelope: a decay lane configures", configured ? "ok" : error, "ok");
    check("engine envelope: the 0.4 s decay is audible in the PCM",
          early > 0.01 && late < early * 0.5
              ? "decayed"
              : ("flat(" + std::to_string(early) + "/" + std::to_string(late) + ")"),
          "decayed");
  }

  // ---- buildBankPcmMaterial: stop at each sample's own ADPCM loopEnd / next articulation boundary
  {
    akseq::play::AkaoBank bank;
    bank.spuDest = 0x1000;
    // Two concatenated samples in one SPU buffer:
    //   Sample 0 (2 blocks = 32 bytes): one-shot (`flags & 0x01` on block 1, no loopRepeat)
    //   Sample 1 (2 blocks = 32 bytes): looped (`flags & 0x04` on block 0, `0x03` loopEnd+loopRepeat on block 1)
    bank.samples.assign(64, 0);
    bank.samples[16 + 1] = 0x01;  // Sample 0 block 1: loopEnd, no repeat
    bank.samples[32 + 1] = 0x04;  // Sample 1 block 0: loopStart
    bank.samples[48 + 1] = 0x03;  // Sample 1 block 1: loopEnd | loopRepeat

    akseq::play::AkaoArticulation a0;
    a0.spuStart = 0x1000;
    a0.spuLoop = 0x1000;
    akseq::play::AkaoArticulation a1;
    a1.spuStart = 0x1020;
    a1.spuLoop = 0x1020;
    bank.articulations.push_back(a0);
    bank.articulations.push_back(a1);

    const akseq::play::BankPcmMaterial material = akseq::play::buildBankPcmMaterial(bank);
    check("bank_pcm_material: decodes both samples", std::to_string(material.decodedSamples), "2");
    check("bank_pcm_material: sample 0 stops at its end block (56 samples, not entire bank)",
          std::to_string(material.pcm[0].size()), "56");
    check("bank_pcm_material: sample 0 does not inherit sample 1's loop flag",
          material.sources[0].looped ? "looped" : "one-shot", "one-shot");
    check("bank_pcm_material: sample 1 decodes 56 samples and preserves loop",
          std::to_string(material.pcm[1].size()) + "/" + (material.sources[1].looped ? "looped" : "one-shot"),
          "56/looped");
  }

  // ---- Increment 1: renderer timing/mute/reset parity & schedule validation -------------------------------
  {
    using namespace akseq;
    // 1. validateHubSchedule validates tempoMap[0].bpm
    play::HubSchedule badSchedule;
    badSchedule.ticksPerQuarter = 48;
    badSchedule.lengthTicks = 96;
    badSchedule.tempoMap.push_back({0, 0.0});
    std::string scheduleErr;
    check("validateHubSchedule: rejects zero BPM at tempoMap[0]",
          play::validateHubSchedule(badSchedule, &scheduleErr) ? "accepted" : "rejected", "rejected");
    badSchedule.tempoMap[0].bpm = 120.0;
    check("validateHubSchedule: accepts positive finite BPM at tempoMap[0]",
          play::validateHubSchedule(badSchedule, &scheduleErr) ? "ok" : scheduleErr, "ok");

    // 2. NesApuRenderer timing, setMutedTracks, and pause/resume after releaseAll()
    hub::HubScore score;
    score.timing.ticksPerQuarter = 48;
    score.timing.lengthTicks = 192;
    score.timing.tempoMap.push_back({0, 120.0});
    hub::HubTrack t0;
    t0.id = 0;
    t0.voiceKind = "melodic";
    t0.programs.push_back({0, 2 * 16, "nes:art:0"});
    t0.notes.push_back({0, 48, 60.0, 1.0});
    t0.notes.push_back({96, 48, 64.0, 1.0});
    score.tracks.push_back(t0);
    play::NesApuRenderer nes;
    std::string err;
    check("NES renderer timing: configures", nes.configureFromPlan(play::scheduleFromHub(score), &err) ? "ok" : err,
          "ok");
    check("NES renderer timing: secondsAtTick(192) at 120 BPM == 2.0 s",
          std::to_string(static_cast<int>(std::llround(nes.secondsAtTick(192) * 1000.0))), "2000");
    check("NES renderer timing: bpmAtTick(0) == 120",
          std::to_string(static_cast<int>(std::llround(nes.bpmAtTick(0)))), "120");
    check("NES renderer timing: tickAtFrameF(frameAtTick(96)) ~= 96",
          std::abs(nes.tickAtFrameF(static_cast<double>(nes.frameAtTick(96))) - 96.0) < 0.05 ? "aligned" : "off",
          "aligned");

    // Mute track 0: no note starts on muted track
    nes.setMutedTracks(1ULL);
    std::vector<float> bufL(4096, 0.0F), bufR(4096, 0.0F);
    nes.render(bufL.data(), bufR.data(), bufL.size());
    check("NES mute: muted track starts 0 notes", std::to_string(nes.status().notesStarted), "0");

    // Unmute, reset, render past note 0, call releaseAll() (pause), resume past note 1 (tick 96)
    nes.setMutedTracks(0ULL);
    nes.reset();
    nes.render(bufL.data(), bufR.data(), bufL.size());
    const std::size_t notesBeforePause = nes.status().notesStarted;
    nes.releaseAll();
    // Advance frames past tick 96 cleanly: $4015 must re-arm when note 1 starts after releaseAll()
    const std::uint64_t f96 = nes.frameAtTick(96);
    std::vector<float> resumeL(static_cast<std::size_t>(f96), 0.0F);
    std::vector<float> resumeR(static_cast<std::size_t>(f96), 0.0F);
    nes.render(resumeL.data(), resumeR.data(), resumeL.size());
    double peak = 0.0;
    for (float s : resumeL) peak = std::max(peak, std::abs(static_cast<double>(s)));
    check("NES releaseAll resume: second note starts after pause/releaseAll",
          nes.status().notesStarted > notesBeforePause && peak > 0.01 ? "sounded" : "silent", "sounded");

    // 3. SdspEngine::reset() resets trackPitchDelta_ and nextPitchSlide_ across seek/loop
    std::vector<std::int16_t> pcmData(4096);
    for (std::size_t i = 0; i < pcmData.size(); ++i) {
      pcmData[i] = static_cast<std::int16_t>(10000.0 * std::sin(2.0 * 3.14159265 * 440.0 * i / 44100.0));
    }
    const play::BrrEncodeResult brr = play::encodeBrr(pcmData, 0, true);
    const std::vector<std::uint8_t> brrBlocks = brr.blocks;
    play::SdspSampleSource sample;
    sample.brr = std::span<const std::uint8_t>(brrBlocks);
    sample.looped = brr.looped;
    sample.loopBlock = brr.loopBlock;

    play::HubSchedule slidePlan;
    slidePlan.ticksPerQuarter = 48;
    slidePlan.lengthTicks = 96;
    slidePlan.tempoMap.push_back({0, 120.0});
    hub::HubInstrument inst;
    inst.id = "psx:art:0";
    hub::HubRegion reg;
    reg.sample = "psx:smp:0";
    inst.regions.push_back(reg);
    slidePlan.instruments.push_back(inst);
    hub::HubSample hs;
    hs.id = "psx:smp:0";
    hs.encoding = "brr";
    hs.sampleRate = 32000;
    hs.rootKey = 60;
    slidePlan.samples.push_back(hs);

    play::ScheduleTrack st;
    st.id = 0;
    st.notes.push_back({0, 0, 24, 60.0, 1.0, 0, "psx:art:0", false});
    st.slides.push_back({48, 24, 72.0});  // +12 semitones starting at tick 48
    slidePlan.tracks.push_back(st);
    play::SdspEngineConfig engCfg;
    engCfg.sampleRate = 44100;
    engCfg.samples.push_back(sample);
    play::SdspEngine eng;
    check("SdspEngine reset pitchSlide: configures",
          eng.configure(engCfg, slidePlan, &err) ? "ok" : err, "ok");
    const std::uint64_t quarterFrames = eng.frameAtTick(24);
    const std::uint64_t endFrames = eng.frameAtTick(96);
    std::vector<float> pass1(static_cast<std::size_t>(quarterFrames), 0.0F);
    std::vector<float> pass1R(static_cast<std::size_t>(quarterFrames), 0.0F);
    eng.render(pass1.data(), pass1R.data(), pass1.size());
    // Render through slide at tick 48..96
    std::vector<float> rest(static_cast<std::size_t>(endFrames - quarterFrames), 0.0F);
    std::vector<float> restR(rest.size(), 0.0F);
    eng.render(rest.data(), restR.data(), rest.size());
    // Now reset() and re-render first quarter: must match pass1 sample-for-sample (no leftover +12 semitone delta!)
    eng.reset();
    std::vector<float> pass2(pass1.size(), 0.0F);
    std::vector<float> pass2R(pass1.size(), 0.0F);
    eng.render(pass2.data(), pass2R.data(), pass2.size());
    float maxDiff = 0.0F;
    for (std::size_t i = 0; i < pass1.size(); ++i) maxDiff = std::max(maxDiff, std::abs(pass1[i] - pass2[i]));
    check("SdspEngine reset pitchSlide: post-slide reset matches initial note cleanly",
          maxDiff < 1e-6F ? "exact" : std::to_string(maxDiff), "exact");
  }

  // ---- Increment 3/4: hub JSON 255-program & sustainDecaySeconds, psx_realize, akao/source_byte projection ---
  {
    using namespace akseq;
    // 1. HubScore JSON round-trip preserves program=240 and sustainDecaySeconds=0.75
    hub::HubScore src;
    src.timing.ticksPerQuarter = 48;
    src.timing.lengthTicks = 96;
    src.timing.tempoMap.push_back({0, 120.0});
    hub::HubTrack ht;
    ht.id = 0;
    ht.endTick = 96;
    ht.programs.push_back({0, 240, "gc:art:240"});
    hub::HubAdsrLane env;
    env.tick = 0;
    env.attackSeconds = 0.01;
    env.decaySeconds = 0.2;
    env.sustainLevel = 0.5;
    env.sustainDecaySeconds = 0.75;
    env.releaseSeconds = 0.1;
    ht.envelopes.push_back(env);
    ht.notes.push_back({0, 48, 60.0, 0.5});
    src.tracks.push_back(ht);
    std::string jsonErr;
    const auto json = hub::hubScoreToJson(src, &jsonErr);
    check("hubScore JSON: serializes 240-prog score", json.has_value() ? "ok" : jsonErr, "ok");
    const auto parsed = json.has_value() ? hub::hubScoreFromJson(*json, &jsonErr) : std::nullopt;
    check("hubScore JSON: parses program=240 (>128)", parsed.has_value() ? "ok" : jsonErr, "ok");
    if (parsed.has_value()) {
      check("hubScore JSON: preserves program=240", std::to_string(parsed->tracks[0].programs[0].program), "240");
      check("hubScore JSON: preserves sustainDecaySeconds=0.75",
            std::to_string(static_cast<int>(std::llround(parsed->tracks[0].envelopes[0].sustainDecaySeconds * 100.0))),
            "75");
    }

    // 2. psx_realize: non-:art: program preserved, per-slide pitch ref, 0xA0 End, disabled echo omitted
    hub::HubScore psxSrc = src;
    psxSrc.tracks[0].programs[0] = {0, 42, "midi:prog:42"};
    psxSrc.tracks[0].notes.push_back({48, 48, 72.0, 1.0});
    psxSrc.tracks[0].slides.push_back({48, 12, 74.0});  // +2 above note at tick 48 (pitch 72), NOT +14 above pitch 60
    hub::HubEchoState offEcho;
    offEcho.enabled = false;
    offEcho.delayUnits16Ms = 4;
    offEcho.volume = 0.5;
    psxSrc.echo = offEcho;
    const hub::PsxRealizeResult rel = hub::realizePsxSequence(psxSrc);
    check("psx_realize: succeeds", rel.ok ? "ok" : "fail", "ok");
    int progVal = -1;
    int slideDelta = 0;
    bool hasEndA0 = false;
    bool hasReverbEA = false;
    for (const codec::akao::Event& ev : rel.sequence.tracks[0].events) {
      if (ev.opcode == 0xA1) progVal = ev.operand;
      if (ev.opcode == 0xA4) slideDelta = static_cast<int>(static_cast<std::int8_t>(ev.raw[1]));
      if (ev.category == codec::akao::Category::End && ev.opcode == 0xA0) hasEndA0 = true;
      if (ev.opcode == 0xEA) hasReverbEA = true;
    }
    check("psx_realize: keeps non-:art: change.program=42", std::to_string(progVal), "42");
    check("psx_realize: slide uses preceding note at tick 48 (+2 not +14)", std::to_string(slideDelta), "2");
    check("psx_realize: emits 0xA0 End opcode", hasEndA0 ? "0xA0" : "other", "0xA0");
    check("psx_realize: omits PS1 reverb when echo.enabled is false", !hasReverbEA ? "omitted" : "emitted", "omitted");

    // 3. akao_projection: preserves note.velocity from operandBytes==1, keeps same-tick ADSR, merges B5+B4
    codec::akao::Sequence akaoSeq;
    akaoSeq.driver = codec::akao::SourceDriver::Akao;
    akaoSeq.ppqn = 48;
    codec::akao::Track tr;
    tr.endTick = 96;
    {
      codec::akao::Event e;
      e.tick = 0;
      e.category = codec::akao::Category::Control;
      e.opcode = 0xAF;
      e.mnemonic = "AdsrSustainLevel";
      e.operandBytes = 1;
      e.raw[0] = 5;
      tr.events.push_back(e);
    }
    {
      codec::akao::Event e;
      e.tick = 0;
      e.category = codec::akao::Category::Control;
      e.opcode = 0xA1;
      e.mnemonic = "ProgramChange";
      e.operandBytes = 1;
      e.raw[0] = 0;
      tr.events.push_back(e);
    }
    {
      codec::akao::Event e;
      e.tick = 0;
      e.category = codec::akao::Category::Control;
      e.opcode = 0xB5;
      e.mnemonic = "VibratoDepth";
      e.operandBytes = 1;
      e.raw[0] = 80;
      tr.events.push_back(e);
    }
    {
      codec::akao::Event e;
      e.tick = 0;
      e.category = codec::akao::Category::Control;
      e.opcode = 0xB4;
      e.mnemonic = "Vibrato";
      e.operandBytes = 3;
      e.raw = {4, 20, 9};
      tr.events.push_back(e);
    }
    {
      codec::akao::Event n;
      n.tick = 0;
      n.duration = 48;
      n.deltaTime = 48;
      n.key = 60;
      n.category = codec::akao::Category::Note;
      n.opcode = 0x02;
      n.operandBytes = 1;
      n.operand = 64;
      tr.events.push_back(n);
    }
    akaoSeq.tracks.push_back(tr);
    play::AkaoBank akaoBank;
    play::AkaoArticulation art0;
    art0.adsrFields[2] = 0x0F;
    akaoBank.articulations.push_back(art0);
    const hub::PsxProjectionResult aproj = hub::projectPsxSequence(akaoSeq, &akaoBank, {});
    check("akao_projection: preserves note operand velocity ~= 64/127",
          std::to_string(static_cast<int>(std::llround(aproj.score.tracks[0].notes[0].velocity * 127.0))), "64");
    check("akao_projection: B5+B4 at same tick merges into 1 vibrato keeping depth=80",
          aproj.score.tracks[0].vibratos.size() == 1 &&
                  static_cast<int>(std::llround(aproj.score.tracks[0].vibratos[0].depthCents)) == 80
              ? "merged"
              : "clobbered",
          "merged");
  }

  // ---- fitBankToSampleBudget & Player multi-region instrumentLayout + unboundedPitch --------------------
  {
    using namespace akseq;
    std::vector<std::int16_t> pcmLow(280);
    std::vector<std::int16_t> pcmHigh(280);
    for (std::size_t i = 0; i < pcmLow.size(); ++i) {
      pcmLow[i] = static_cast<std::int16_t>(12000.0 * std::sin(2.0 * 3.14159265358979323846 * static_cast<double>(i % 28) / 28.0));
      pcmHigh[i] = static_cast<std::int16_t>(12000.0 * std::sin(2.0 * 3.14159265358979323846 * static_cast<double>(i % 14) / 14.0));
    }
    const play::AdpcmStream encLow = play::encodeSpuAdpcm(pcmLow, 0);
    const play::AdpcmStream encHigh = play::encodeSpuAdpcm(pcmHigh, 0);

    play::AkaoBank bank;
    bank.spuDest = 0x1000;
    const std::uint32_t art0Start = bank.spuDest;
    bank.samples.insert(bank.samples.end(), encLow.blocks.begin(), encLow.blocks.end());
    const std::uint32_t art1Start = bank.spuDest + static_cast<std::uint32_t>(bank.samples.size());
    bank.samples.insert(bank.samples.end(), encHigh.blocks.begin(), encHigh.blocks.end());
    const std::uint32_t art2Start = bank.spuDest + static_cast<std::uint32_t>(bank.samples.size());
    bank.samples.insert(bank.samples.end(), encLow.blocks.begin(), encLow.blocks.end());  // unused art 2

    auto makeArt = [](std::uint32_t start, int unityKey) {
      play::AkaoArticulation art;
      art.spuStart = start;
      art.spuLoop = start;
      art.unityKey = unityKey;
      art.storedRateHz = 32000;
      art.adsrFields = {0, 15, 15, 127, 8, 0, 3, 4};
      art.adsr = play::adsrFromFields(art.adsrFields.data());
      return art;
    };
    bank.articulations.push_back(makeArt(art0Start, 53));
    bank.articulations.push_back(makeArt(art1Start, 72));
    bank.articulations.push_back(makeArt(art2Start, 96));
    bank.programMap.push_back(0);
    config::BankInstrumentLayout layout;
    layout.regions.push_back(config::BankRegionLayout{0, 0, 56});
    layout.regions.push_back(config::BankRegionLayout{1, 57, 127});
    layout.regions.push_back(config::BankRegionLayout{2, 120, 127});  // unplayed
    bank.instrumentLayout.push_back(layout);

    codec::akao::Sequence seq;
    seq.ppqn = 48;
    seq.length = 8192;
    seq.size = 8192;
    codec::akao::Track tr;
    tr.endTick = 96;
    tr.reachedEnd = true;
    std::uint32_t nextOff = 0x20;
    auto pushEv = [&](std::uint8_t op, codec::akao::Category cat, std::int32_t tick, std::int32_t key,
                      std::int32_t dur, std::uint16_t rawVal) {
      codec::akao::Event e;
      e.offset = nextOff++;
      e.opcode = op;
      e.category = cat;
      e.tick = tick;
      e.key = key;
      e.duration = dur;
      e.deltaTime = dur;
      e.operandBytes = (op == 0xE8) ? 2 : (cat == codec::akao::Category::Note ? 0 : 1);
      e.operand = rawVal;
      e.raw[0] = static_cast<std::uint8_t>(rawVal & 0xFFu);
      e.raw[1] = static_cast<std::uint8_t>((rawVal >> 8) & 0xFFu);
      tr.events.push_back(e);
    };
    pushEv(0xE8, codec::akao::Category::Tempo, 0, 0, 0, 26000);
    pushEv(0xA3, codec::akao::Category::Control, 0, 0, 0, 127);
    pushEv(0xA1, codec::akao::Category::Control, 0, 0, 0, 0);
    pushEv(0x00, codec::akao::Category::Note, 0, 48, 24, 0);   // selects region 0 (art 0)
    pushEv(0x00, codec::akao::Category::Note, 48, 96, 24, 0);  // selects region 1 (art 1), > +24 st over root 53!
    seq.tracks.push_back(tr);

    play::BankFitReport fitReport;
    const play::AkaoBank fitted = play::fitBankToSampleBudget(bank, seq, 4096, &fitReport);
    check("fitBankToSampleBudget preserves multi-region instrumentLayout entries used by sequence keys",
          fitted.articulations.size() == 2 && fitted.instrumentLayout.size() == 1 &&
                  fitted.instrumentLayout[0].regions.size() >= 2
              ? "ok"
              : "dropped",
          "ok");

    // Verify unboundedPitch avoids clamping a 32 kHz-stored sample above snesStepLimit.
    const std::uint16_t clamped = fitted.pitchFor(96, 0, 48000, false, false);
    const std::uint16_t unbounded = fitted.pitchFor(96, 0, 48000, false, true);
    check("AkaoBank::pitchFor: unboundedPitch bypasses SNES step ceiling on extreme upward transposes",
          unbounded > clamped && unbounded > 0x4000u ? "unbounded" : "clamped", "unbounded");

    play::PlayerOptions opts;
    opts.sampleRate = 48000;
    opts.playbackSeconds = 0.0;
    opts.fadeSeconds = 0.0;
    opts.loop = false;
    opts.unboundedPitch = true;
    opts.bank = std::make_shared<const play::AkaoBank>(fitted);
    play::Player player(seq, opts);
    std::vector<std::int16_t> pcm(48000 * 2, 0);
    player.render(pcm.data(), 48000);
    std::int32_t peak = 0;
    for (std::int16_t s : pcm) peak = std::max(peak, std::abs(static_cast<std::int32_t>(s)));
    check("Player renders audible output across multi-region notes", peak > 10 ? "audible" : "silent", "audible");
  }

  std::printf("\n----------------------------------------\n");
  std::printf("utility tests: %d passed, %d failed\n", g_pass, g_fail);
  return g_fail == 0 ? 0 : 1;
}
