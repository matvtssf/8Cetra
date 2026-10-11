// The model → target codec for an imported NES song — docs/40 §3's second hub commitment:
// "playback goes model → existing player, and any target emission is a separate model→target codec
// with tallies".
//
// =============================================================================
// WHY A CODEC AND NOT A PLAYER CHANGE
// =============================================================================
//
// A landed NES sequence (`nes_hub.h`) carries the 2A03's SOURCE bytes in `Event::opcode` and is
// marked `SourceDriver::Nes`, because the model's first commitment is that an import never lands in
// target opcodes. The player, the editor and the encoder all read AKAO opcodes. So the bridge is
// this: turn the landed model into an AKAO sequence, once, explicitly, with every fact that could
// not cross written into a tally — instead of teaching the player a second opcode set.
//
// The AKAO side is the real VERSION_1_0 vocabulary (`akao_seq.cpp`'s own table):
//
//   * notes are bytes 0x00-0x83 = `pitchClass * 11 + deltaIndex`, ties 0x84-0x8E and rests
//     0x8F-0x99 share the same 11-entry delta table
//     (`kDeltaTimeTable = {192, 96, 48, 24, 12, 6, 3, 32, 16, 8, 4}`);
//   * `0xA0` End, `0xA1` ProgramChange, `0xA3` Volume, `0xA5` Octave, `0xA8` Expression,
//     `0xAC` NoiseClock, `0xC4`/`0xC5` NoiseOn/Off, `0xC8` LoopStart, `0xC9` LoopUntil (operand 0
//     means 256 passes), `0xE8` Tempo (2 operands), `0xEE` Jump.
//
// A NES note sounds its WHOLE written span (there is no driver-side cut), so the conversion emits
// `0xCC SlurOn` once per track and gives every note its full duration; the AKAO per-note "delta - 2"
// cut would otherwise notch every note in the song.
//
// WHAT THE TALLY SAYS, and why it is not an apology: what the two engines cannot share — the odd-pass
// `LoopBreak` (docs/39 §6.3: "FF3's `FD` odd-break has no AKAO counterpart"), a resolved branch (an
// AKAO Jump names an ENCODED offset the encoder, not this codec, produces), the percussion record,
// the per-instrument program numbers, the noise clock's 14 codes against the SPU's 5 rates, and any
// span the delta table cannot sum to exactly.

#pragma once

#include "akseq/codec/akao/akao_seq.h"

#include <array>
#include <string>
#include <vector>

namespace akseq::codec::nes {

// WHICH KEY EACH NOISE VOICE HAS TO GO OUT ON, as data rather than as a bank pointer: this header must
// not include the bank (the bank header includes this one), and the answer is a per-code key anyway.
// `AkaoBank::driverKeyFor` computes it from the record's own base-pitch table.
//
// `noiseKey[code]` is the key whose FF7-driver pitch is unity for that code's voice, or -1 to use the
// measured fallback rule (`kNesDrumKey + 12 + code`). The kick needs no entry: its key is the single
// constant `kNesDrumPlayKey` (nes_bank.h).
struct NesNoiseKeys {
  std::array<int, 16> noiseKey{};
  NesNoiseKeys() { noiseKey.fill(-1); }
};

struct NesTargetTally {
  int tracks = 0;
  int notes = 0;
  int rests = 0;
  int ties = 0;                 // extra tie bytes, because the span exceeded one delta entry
  int octaveChanges = 0;
  int tempoEvents = 0;
  int volumeEvents = 0;
  int programChanges = 0;
  int noiseOn = 0;
  int noiseOff = 0;
  int noiseClockNarrowed = 0;   // period codes that had to share one of the SPU's five rates
  // THE PITCH MODULATION (FF2's `$F6` envelope, FF3's `$F5-$F7` third operand). `vibratoArms` is how
  // many `0xB4` events were emitted at all — the number that is ZERO when the vibrato is dropped, and
  // the one to read first. A one-shot NES pitch envelope (a period-linear slide) is NOT armed: AKAO's
  // `0xB4` free-runs a square where the hardware slid once, so the slide is counted instead.
  int vibratoArms = 0;
  int vibratoSlidesTallied = 0;
  int vibratoOffs = 0;          // 0xB6 events: an instrument change with no pitch envelope after one
                                // that had it, because the player's vibrato is cleared only there
  // The LARGEST rate error of any armed vibrato, in percent: AKAO's rate operand is an integer
  // divisor on 6.53 Hz (docs/32 3.3) so a 5.008 Hz NES vibrato lands on 6.53 (+30.4%) and a 7.5 Hz
  // one on the same code (-12.9%). There is no operand that removes it; this is the size of it.
  double vibratoRateErrorPercent = 0.0;
  int loopStarts = 0;
  int loopUntils = 0;
  int infiniteLoopsAs256 = 0;   // an unbounded NES loop becomes 0xC9 with operand 0 (256 passes)
  int percussionNotes = 0;
  int foldedStateEvents = 0;    // NES writes whose effect the articulation/bank absorbs
  int ticksNotRepresentable = 0;
  std::vector<std::string> losses;

  [[nodiscard]] int totalLosses() const { return static_cast<int>(losses.size()); }
};

struct NesTargetSong {
  akseq::codec::akao::Sequence sequence;  // driver = Akao: this one the player understands
  NesTargetTally tally;
};

// Convert a landed NES sequence (driver = Nes) into the AKAO sequence the existing player,
// encoder and editor already consume. A sequence that is not `SourceDriver::Nes` is returned with a
// diagnostic and unchanged events, so a caller cannot accidentally double-convert.
//
// `keys` carries the per-code noise keys measured off the bank this sequence will play through
// (`NesNoiseKeys` above); the default uses the measured fallback rule.
[[nodiscard]] NesTargetSong nesToAkao(const akseq::codec::akao::Sequence& nesSequence,
                                      const NesNoiseKeys& keys = NesNoiseKeys{});

// THE NOISE CALIBRATION, exposed so it can be tested without a song in the way. `nesNoiseHz` is the
// 2A03's LFSR rate for a period code, `spuNoiseClockFor` the SPUCNT clock (bits 8..13) whose rate is
// nearest in log frequency - the SPU's sixteen rates are an OCTAVE apart, so this is as close as the
// shared generator can come - and `spuNoiseErrorCents` is the residual that remains.
[[nodiscard]] double nesNoiseHz(int periodCode);
[[nodiscard]] std::uint8_t spuNoiseClockFor(int periodCode);
[[nodiscard]] double spuNoiseErrorCents(int periodCode);

}  // namespace akseq::codec::nes
