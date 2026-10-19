// Akao Sequencer -- the FF4 "out of memory" export regression: a song longer than the base's own song region
// must re-export by placing its track streams in free ARAM, leaving every sample byte untouched.
//
// THE USER, 2026-10-19: "I imported the final battle and changed a few notes around and re-exported and it's
// telling me I'm out of memory, when in reality all it really should have done was just modified the sequence,
// it shouldn't have touched the samples." The supplied FF4 base snapshot holds 4080 bytes of song region; an
// edited/imported song can need more. The fix is not to move samples and not to refuse: the writer walks the
// base's own DSP directory to find the ARAM spans no sample occupies (including the gap between the sample
// bank and the echo ring), places the track streams there, and changes only the eight pointers at $2000.
//
// This test is fixture-free: the supplied base is compiled in and the long song is synthesised, so the gate
// runs on any machine. It asserts (1) the long song exports instead of failing, (2) the fallback is what
// happened (the diagnostic and pointers above the sample bank), (3) the exported snapshot still decodes, and
// (4) THE SAMPLES ARE BYTE-IDENTICAL - every directory sample's BRR bytes, the driver image and the DSP
// registers compare equal to the base.

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/akao_snes_v1.h"
#include "akseq/codec/snes/snes_export_base.h"
#include "akseq/codec/snes/snes_spc.h"

namespace {

using akseq::codec::akao::Sequence;

int failures = 0;

void check(bool condition, const std::string& what) {
  if (condition) return;
  ++failures;
  std::printf("FAIL: %s\n", what.c_str());
}

int ff7LengthIndexFor(int ticks) {
  const auto table = akseq::codec::akao::deltaTimeTable();
  for (std::size_t i = 0; i < table.size(); ++i) {
    if (static_cast<int>(table[i]) == ticks) return static_cast<int>(i);
  }
  return -1;
}

void addNote(akseq::codec::akao::Track& track, std::int32_t tick, int key, int ticks) {
  const int index = ff7LengthIndexFor(ticks);
  akseq::codec::akao::Event event;
  event.opcode = static_cast<std::uint8_t>((key % 12) * 11 + (index < 0 ? 0 : index));
  event.category = akseq::codec::akao::Category::Note;
  event.mnemonic = "Note";
  event.tick = tick;
  event.deltaTime = ticks;
  event.duration = std::max(ticks - 2, 0);
  event.key = key;
  track.events.push_back(event);
  track.endTick = tick + ticks;
}

// A song far longer than the supplied base's 4080-byte song region: eight tracks of dense notes, the shape
// the FF4 ladder encodes largest (each note is a stream byte plus its length byte).
Sequence makeLongSequence() {
  constexpr int kTracks = 8;
  constexpr int kNotes = 180;
  Sequence sequence;
  sequence.ppqn = 48;
  sequence.tracks.resize(kTracks);
  for (int track = 0; track < kTracks; ++track) {
    static constexpr int kLengths[4] = {12, 24, 36, 48};
    std::int32_t tick = 0;
    for (int note = 0; note < kNotes; ++note) {
      const int key = 36 + ((note * 7 + track * 13) % 60);
      const int ticks = kLengths[note % 4];
      // A DIFFERENT EXPRESSION BYTE BEFORE EVERY NOTE, so the stream cannot compress by repetition: the test
      // needs a literal model larger than the base's song region, which is what the fallback exists for.
      akseq::codec::akao::Event expression;
      expression.opcode = 0xA8;
      expression.category = akseq::codec::akao::Category::Control;
      expression.mnemonic = "Expression";
      expression.tick = tick;
      expression.operandBytes = 1;
      expression.raw[0] = static_cast<std::uint8_t>((note * 37 + track * 11) & 0x7F);
      sequence.tracks[static_cast<std::size_t>(track)].events.push_back(expression);
      addNote(sequence.tracks[static_cast<std::size_t>(track)], tick, key, ticks);
      tick += ticks;
    }
    akseq::codec::akao::Event end;
    end.opcode = 0xA0;
    end.category = akseq::codec::akao::Category::End;
    end.mnemonic = "End";
    end.tick = tick;
    sequence.tracks[static_cast<std::size_t>(track)].events.push_back(end);
    sequence.tracks[static_cast<std::size_t>(track)].endTick = tick;
  }
  sequence.noteCount = kTracks * kNotes;
  return sequence;
}

std::span<const std::uint8_t> aramOf(const akseq::codec::snes::SpcSnapshot& snapshot) {
  return snapshot.aram();
}

// Every BRR block of one sample, walked from its directory start to the END flag.
std::vector<std::uint8_t> sampleBytes(std::span<const std::uint8_t> aram, std::uint16_t start) {
  std::vector<std::uint8_t> bytes;
  std::uint32_t pos = start;
  while (pos + 9 <= aram.size()) {
    bytes.insert(bytes.end(), aram.begin() + static_cast<std::ptrdiff_t>(pos),
                 aram.begin() + static_cast<std::ptrdiff_t>(pos + 9));
    const std::uint8_t header = aram[pos];
    pos += 9;
    if ((header & 0x01u) != 0) break;  // END
  }
  return bytes;
}

}  // namespace

int main() {
  using namespace akseq;
  const auto baseBytes = codec::snes::suppliedSnesExportBase("ff4");
  check(!baseBytes.empty(), "the supplied FF4 export base is missing from this build");
  if (baseBytes.empty()) return 1;
  auto base = codec::snes::SpcSnapshot::fromBytes(baseBytes);
  check(base.ok(), "the supplied FF4 base is not a valid .spc");
  if (!base.ok()) return 1;

  const Sequence song = makeLongSequence();
  codec::snes::SpcExportOptions options;
  options.title = "ff4 free-space regression";
  auto exported = codec::snes::exportSnesSpc("ff4", song, baseBytes, options);
  check(exported.ok(), std::string("the long song was refused instead of using free ARAM") +
                          (exported.ok() ? std::string() : ": " + exported.error.detail));
  if (!exported.ok()) {
    std::printf("ff4 free space: %d check(s) FAILED\n", failures);
    return 1;
  }
  check(exported.value.tracksWritten == 8, "the long song did not write eight tracks");
  bool usedFreeSpans = false;
  for (const std::string& line : exported.value.diagnostics) {
    if (line.find("FREE ARAM SPANS") != std::string::npos) usedFreeSpans = true;
  }
  check(usedFreeSpans, "the export did not report the free-ARAM fallback; the test song was not long enough");

  // (3) THE EXPORTED SNAPSHOT READS BACK.
  auto decoded = codec::snes::decodeSpcToFf7(exported.value.spc);
  check(decoded.ok(), std::string("the exported snapshot does not re-decode: ") +
                          (decoded.ok() ? std::string() : decoded.error.detail));
  int decodedNotes = 0;
  if (decoded.ok()) {
    for (const auto& track : decoded.value.tracks) {
      for (const auto& event : track.events) {
        if (event.category == codec::akao::Category::Note) ++decodedNotes;
      }
    }
  }
  check(decodedNotes > 0, "the re-decoded snapshot has no notes");
  check(decodedNotes >= exported.value.notesWritten / 2,
        "the re-decoded snapshot lost most of the written notes (" + std::to_string(decodedNotes) + "/" +
            std::to_string(exported.value.notesWritten) + ")");

  // (2) THE POINTERS MOVED ABOVE THE SAMPLE BANK, which is what the fallback means: the first sample of the
  // supplied base starts at $3000 (its header comment records the value; read it from the directory instead).
  auto out = codec::snes::SpcSnapshot::fromBytes(exported.value.spc);
  check(out.ok(), "the exported .spc is not a valid snapshot");
  if (!out.ok()) return 1;
  const std::uint32_t dirPage = static_cast<std::uint32_t>(out.value.dsp()[0x5Du]) << 8;
  std::uint32_t firstSample = 0x10000u;
  for (int slot = 0; slot < 80; ++slot) {
    const std::uint32_t at = dirPage + 4u * static_cast<std::uint32_t>(slot);
    const std::uint16_t start = static_cast<std::uint16_t>(
        out.value.aram()[at] | (static_cast<std::uint16_t>(out.value.aram()[at + 1u]) << 8));
    if (start == 0 || start == 0xFFFFu) continue;
    firstSample = std::min<std::uint32_t>(firstSample, start);
  }
  bool anyAbove = false;
  for (int track = 0; track < 8; ++track) {
    const std::uint16_t pointer = static_cast<std::uint16_t>(
        out.value.aram()[0x2000 + 2 * track] |
        (static_cast<std::uint16_t>(out.value.aram()[0x2000 + 2 * track + 1]) << 8));
    if (pointer >= firstSample) anyAbove = true;
  }
  check(anyAbove, "every track pointer stayed below the first sample: the free-ARAM fallback was not used");

  // (4) THE SAMPLES, THE DRIVER IMAGE AND THE DSP REGISTERS ARE BYTE-IDENTICAL.
  const auto baseAram = aramOf(base.value);
  const auto outAram = aramOf(out.value);
  int samplesCompared = 0;
  for (int slot = 0; slot < 80; ++slot) {
    const std::uint32_t at = dirPage + 4u * static_cast<std::uint32_t>(slot);
    const std::uint16_t start = static_cast<std::uint16_t>(
        baseAram[at] | (static_cast<std::uint16_t>(baseAram[at + 1u]) << 8));
    if (start == 0 || start == 0xFFFFu) continue;
    const std::vector<std::uint8_t> expected = sampleBytes(baseAram, start);
    if (expected.empty()) continue;
    const std::vector<std::uint8_t> actual = sampleBytes(outAram, start);
    check(actual == expected, "sample at ARAM " + std::to_string(start) +
                                  " was modified by the export (BRR bytes differ)");
    ++samplesCompared;
  }
  check(samplesCompared > 0, "no sample was compared; the directory read found nothing");
  // The base's own song region (below the first sample, at/after its first track pointer) IS replaced - that
  // is the whole point. Everything BELOW that region is the driver image, its tables and the zero page, and
  // it must be byte-identical except for the eight track pointers at $2000.
  std::uint32_t baseSongBase = firstSample;
  for (int track = 0; track < 8; ++track) {
    const std::uint16_t pointer = static_cast<std::uint16_t>(
        baseAram[0x2000 + 2 * track] |
        (static_cast<std::uint16_t>(baseAram[0x2000 + 2 * track + 1]) << 8));
    if (pointer != 0) baseSongBase = std::min(baseSongBase, static_cast<std::uint32_t>(pointer));
  }
  bool driverSame = true;
  for (std::uint32_t address = 0; address < baseSongBase; ++address) {
    if (address >= 0x2000u && address < 0x2010u) continue;  // the eight track pointers are the update
    if (baseAram[address] != outAram[address]) {
      driverSame = false;
      break;
    }
  }
  check(driverSame, "the driver image / tables / zero page below the base song region were modified");
  check(std::memcmp(base.value.dsp().data(), out.value.dsp().data(), 128) == 0,
        "the DSP registers were modified (the model carried no echo, so the base's must be kept)");

  if (failures != 0) {
    std::printf("ff4 free space: %d check(s) FAILED\n", failures);
    return 1;
  }
  std::printf("ff4 free space: PASS - long song written into the base song region and free ARAM with "
              "%d sample(s) byte-identical, %d note(s) re-decoded\n",
              samplesCompared, decodedNotes);
  return 0;
}
