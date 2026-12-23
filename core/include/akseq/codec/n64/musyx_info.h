// Akao Sequencer — Factor 5 MusyX (Rogue Squadron N64) effect measurements.
//
// These are the engine facts the Effects rack and Song Info need but the neutral score lanes cannot state:
// oscillator periods in the engine's own tick units, the two sawtooth rate ramps, the controller-record
// sources, the reverb preset's delay/taps/FIR, and counts of every DSP stage in the selected song.
// They are read from the sound data (pool/proj/_SNG), not inferred from the song title.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace akseq::codec::n64 {

enum class MusyxLfoKind : std::uint8_t {
  PitchVibratoSine = 0,   // macro opcode 0x1C
  PitchRampA = 1,         // macro opcode 0x1D
  PitchRampB = 2,         // macro opcode 0x1E
  GeneralSineA = 3,       // macro opcode 0x50, table entry 0
  GeneralSineB = 4,       // macro opcode 0x50, table entry 1
  ModWheelLane = 5,       // _SNG region modulation lane (CC1, 14-bit accumulator)
};

[[nodiscard]] const char* musyxLfoKindName(MusyxLfoKind kind) noexcept;

struct MusyxLfoMeasurement {
  MusyxLfoKind kind = MusyxLfoKind::PitchVibratoSine;
  int macroId = -1;       // -1 for a sequence lane
  int track = -1;         // -1 for a macro
  int opIndex = -1;       // command number in the macro, or use-site index in the lane
  int periodTicks = 0;    // tick-domain period; 0 when the source clause is milliseconds
  double periodMs = 0.0;  // exact period in milliseconds before the song tempo resolves it
  double rateHz = 0.0;    // 0 when ticks-only and no tempo was supplied
  double depthSemitones = 0.0; // peak excursion for the sine vibrato
  double depthCentsPp = 0.0;   // peak-to-peak cents (2 * peak)
  int fineCents = 0;      // VIBRATO b1: cents added to the key-step depth (manual Appendix 1)
  double stepHz = 0.0;    // LFO1/LFO2 macro operand: rate delta per tick, in Hz
  double peakRate = 0.0;  // controller sine LFO peak, in the engine's 12-bit sine units
  bool wheelScaled = false; // vibrato depth scales with mod wheel (op 0x1C flag)
  bool startsHalfCycle = false; // negative depth byte: phase starts at half period
  std::string target;     // "pitch", "controller record 0 (volume)", ...
  std::string shape;      // "sine", "rising sawtooth units"
  std::string evidence;   // measured law, from the recomp reference and docs/reference
};

struct MusyxReverbState {
  bool present = false;
  std::string presetName;
  int songId = -1;
  int lengthMs = 0;
  int tapCount = 0;
  int delayMs = 0;
  int tapGainQ15 = 0;
  int firGainQ15 = 0;
  std::array<int, 4> fir{};
  bool filterEnabled = false;
  std::string path;
};

struct MusyxEffects {
  std::vector<MusyxLfoMeasurement> lfos;
  MusyxReverbState reverb;
  int macrosScanned = 0;
  int vibratoOps = 0;
  int pitchRampOps = 0;
  int controllerSineOps = 0;
  int controllerPushOps = 0;
  int panSweepOps = 0;
  int volumeRampOps = 0;
  int adsrOps = 0;
  int portamentoOps = 0;
  int pitchTargetOps = 0;
  int randomNoteOps = 0;
  int bendEvents = 0;
  int modWheelEvents = 0;
  int ccEvents = 0;
  int unresolvedOps = 0;
  std::vector<std::string> notes;
};

}  // namespace akseq::codec::n64
