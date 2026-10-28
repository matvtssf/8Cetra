// Sustain-decay calibration probe: render a synthetic one-note sequence per FF7 sustain rate and
// print the envelope half-life, so a converter table row can be checked against the hardware's
// measured decay without guessing through the whole effect stack. Scratch tool, 2026-10-28.
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/player.h"

#include <cmath>
#include <cstdio>
#include <cstdint>
#include <fstream>
#include <string>
#include <vector>

#ifndef AKSEQ_CT_DIR
#define AKSEQ_CT_DIR "CTSNES"
#endif

namespace {
std::vector<std::uint8_t> readAll(const char* path) {
  std::ifstream in(path, std::ios::binary);
  return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(in),
                                   std::istreambuf_iterator<char>());
}
}  // namespace

int main() {
  const std::vector<std::uint8_t> rom = readAll(AKSEQ_CT_DIR "/Chrono Trigger (USA).sfc");
  if (rom.empty()) return 1;
  std::string detail;
  auto bank = akseq::play::buildSnesResidentSfxBankForImport("ct", rom, &detail);
  if (bank == nullptr || bank->empty()) return 1;

  for (const int rate : {30, 34, 38, 43, 48, 50, 55, 58, 64, 74, 127}) {
    akseq::codec::akao::Sequence seq;
    seq.tracks.resize(1);
    auto& track = seq.tracks[0];
    auto push = [&track](int tick, std::uint8_t op, std::uint8_t a) {
      akseq::codec::akao::Event e;
      e.tick = tick;
      e.opcode = op;
      e.category = akseq::codec::akao::Category::Control;
      e.raw = {a, 0, 0};
      e.operand = a;
      track.events.push_back(e);
    };
    push(0, 0xA1, 2);   // program 2 (a resident row)
    push(0, 0xAD, 0);   // attack: rate 0 = slow? use 0x7F-style fast: byte 0 = fastest in the model
    push(0, 0xAF, 15);  // sustain level full
    push(0, 0xBB, 6);   // sustain mode: exponential decrease
    push(0, 0xB2, 6);   // release: fast (PSX RR 6)
    push(0, 0xBF, 4);   // release mode: exponential
    push(0, 0xB1, static_cast<std::uint8_t>(rate));
    akseq::codec::akao::Event note;
    note.tick = 0;
    note.opcode = 0x02;
    note.category = akseq::codec::akao::Category::Note;
    note.key = 72;
    note.duration = 400;  // longer than any decay under test
    track.events.push_back(note);

    akseq::play::PlayerOptions options;
    options.sampleRate = 44100;
    options.loop = false;
    options.bank = bank;
    options.pitchRange = akseq::play::PitchRange::WrapSnes;
    options.snesAdditivePitchSlide = true;
    options.snesPitchModulation = true;
    akseq::play::Player player(seq, options);
    const std::size_t rate_hz = 44100;
    const std::size_t chunk = rate_hz / 200;  // 5 ms
    double peak = 0.0;
    double halfTimeMs = 0.0;
    std::printf("TRAJ rate=%d level per 20ms:", rate);
    for (std::size_t c = 0; c < 200 * 4; ++c) {
      std::vector<std::int16_t> pcm(chunk * 2);
      player.render(pcm.data(), chunk);
      if (c % 4 == 0) {
        for (std::size_t v = 0; v < player.voiceCount(); ++v) {
          if (player.voiceStatus(v).engaged) {
            std::printf(" %u", player.voiceStatus(v).level);
            break;
          }
        }
      }
      double sum = 0.0;
      for (const std::int16_t s : pcm) sum += static_cast<double>(s) * s;
      const double rms = std::sqrt(sum / static_cast<double>(pcm.size()));
      if (c < 20 && rms > peak) peak = rms;  // peak over the first 100 ms
      if (halfTimeMs == 0.0 && peak > 0.0 && rms <= peak * 0.5 && c >= 20) {
        halfTimeMs = static_cast<double>(c) * 5.0;
      }
    }
    std::printf("\nTAU rate=%d halfLifeMs=%.0f peak=%.0f\n", rate, halfTimeMs, peak);
  }
  return 0;
}
