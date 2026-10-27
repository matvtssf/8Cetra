// ff6_spc_dump — the decoded events of an FF6 .spc, with ticks and durations.
//
// Built for the FF6 LFO round: the emulator's wall-clock speed is unknown (the headless fork may run
// faster than 60 fps), so the only trustworthy time base is the song's own note lengths. This prints
// what the sequence says (ticks) so a DSP trace's wall times can be divided by them.
//
// Usage: ff6_spc_dump <song.spc> [track] [count]
//        ff6_spc_dump <song.spc> --source [track] [count]   (the DECODER's own events, pre-conversion,
//                                                           so a tick can be compared with the model's)
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "akseq/codec/snes/ff6_spc_encode.h"
#include "akseq/codec/snes/snes_spc.h"

namespace {

void dumpModel(akseq::codec::snes::SpcSnapshot& snapshot, int track, int count) {
  auto model = akseq::codec::snes::decodeFf6SpcToFf7(snapshot);
  if (!model.ok()) {
    std::printf("decode failed: %s\n", model.error.detail.c_str());
    std::exit(2);
  }
  if (track < 0 || static_cast<std::size_t>(track) >= model.value.tracks.size()) {
    std::printf("track %d out of range (%zu tracks)\n", track, model.value.tracks.size());
    std::exit(2);
  }
  const auto& events = model.value.tracks[static_cast<std::size_t>(track)].events;
  std::printf("track %d: %zu event(s)\n", track, events.size());
  int shown = 0;
  for (const auto& e : events) {
    if (shown++ >= count) break;
    std::printf("  tick %6d  op %02X %-16s delta %4d dur %4d key %3d operand %d\n", e.tick, e.opcode,
                e.mnemonic, e.deltaTime, e.duration, e.key, static_cast<int>(e.operand));
  }
}

void dumpSlides(akseq::codec::snes::SpcSnapshot& snapshot) {
  auto model = akseq::codec::snes::decodeFf6SpcToFf7(snapshot);
  if (!model.ok()) {
    std::printf("decode failed: %s\n", model.error.detail.c_str());
    std::exit(2);
  }
  for (const auto& slide : model.value.driverPitchSlides) {
    std::printf("SLIDE track %u tick %d len %u p0 %u from %u to %u\n",
                static_cast<unsigned>(slide.track), slide.tick, static_cast<unsigned>(slide.length),
                static_cast<unsigned>(slide.base), static_cast<unsigned>(slide.from),
                static_cast<unsigned>(slide.to));
  }
}

void dumpSource(akseq::codec::snes::SpcSnapshot& snapshot, int track, int count) {
  auto song = akseq::codec::snes::decodeFf6SpcSong(snapshot);
  if (!song.ok()) {
    std::printf("decode failed: %s\n", song.error.detail.c_str());
    std::exit(2);
  }
  if (track < 0 || static_cast<std::size_t>(track) >= song.value.tracks.size()) {
    std::printf("track %d out of range (%zu tracks)\n", track, song.value.tracks.size());
    std::exit(2);
  }
  const auto& events = song.value.tracks[static_cast<std::size_t>(track)].events;
  std::printf("track %d (SOURCE): %zu event(s)\n", track, events.size());
  int shown = 0;
  for (const auto& e : events) {
    if (shown++ >= count) break;
    std::printf("  tick %6d  op %02X %-16s raw %02X %02X %02X\n", e.tick, e.opcode, e.mnemonic,
                e.raw[0], e.raw[1], e.raw[2]);
  }
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::printf("usage: ff6_spc_dump <song.spc> [--source] [track=0] [count=40]\n");
    return 2;
  }
  std::ifstream in(argv[1], std::ios::binary);
  if (!in) {
    std::printf("cannot read %s\n", argv[1]);
    return 3;
  }
  const std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)),
                                        std::istreambuf_iterator<char>());
  auto snapshot = akseq::codec::snes::SpcSnapshot::fromBytes(bytes);
  if (!snapshot.ok()) {
    std::printf("not an SPC: %s\n", snapshot.error.detail.c_str());
    return 2;
  }
  if (argc > 2 && std::strcmp(argv[2], "--slides") == 0) {
    dumpSlides(snapshot.value);
    return 0;
  }
  const bool source = argc > 2 && std::strcmp(argv[2], "--source") == 0;
  const int track = argc > (source ? 3 : 2) ? std::atoi(argv[source ? 3 : 2]) : 0;
  const int count = argc > (source ? 4 : 3) ? std::atoi(argv[source ? 4 : 3]) : 40;
  if (source) {
    dumpSource(snapshot.value, track, count);
  } else {
    dumpModel(snapshot.value, track, count);
  }
  return 0;
}
